// SPDX-License-Identifier: GPL-3.0-or-later
/// @file test_rtty.c
/// @brief RTTY skimmer tests on synthetic IQ: clean, weak, selective fading, drift, reversed shift, crowded band,
/// and no false spots from noise, carriers, CW or FT8-like signals. Usage: test_rtty [--wav out.wav case]
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "rtty.h"

#define BAUD 45.45

static int fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fails++;                                                                                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

// ---- random numbers (own generator so every run is the same) ----
static uint64_t rng = 88172645463325252ULL;
static double urand(void) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (double) (rng >> 11) / 9007199254740992.0;
}
static double grand(void) {
    double u = urand(), v = urand();
    if (u < 1e-300) u = 1e-300;
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

// ---- transmitter ----
struct tx {
    double mark_hz;     // mark tone, relative to the stream centre
    double snr_db;      // in 2500 Hz
    double drift_hz_s;
    bool fading;        // independent slow Rayleigh fading on mark and space (selective fading)
    bool reversed;
    const char *msg;    // repeated, with a little idle between
    double start_s;
    // state
    int *bits;          // levels (1 = mark) at BAUD/2 resolution: half bits, so the 1.5-bit stop fits
    int nbits;
    double ph, amp;
    double fm_r, fm_i, fs_r, fs_i, gm_r, gm_i, gs_r, gs_i; // fading filter states and targets
};

static void tx_build(struct tx *t) {
    // idle mark 1 s, then the message (start, 5 data, 1.5 stop), LTRS first, figures shifts as needed
    int cap = 200000, n = 0;
    t->bits = malloc(sizeof(int) * (size_t) cap);
    for (int i = 0; i < 90; ++i) t->bits[n++] = 1;
    bool figs = false;
    int codes[512], nc = 0;
    codes[nc++] = 31; // LTRS
    for (const char *p = t->msg; *p && nc < 500; ++p) {
        bool need = figs;
        const int c = rtty_baudot_encode(*p, &need);
        if (c < 0) continue;
        if (c != 4 && c != 2 && c != 8 && need != figs) {
            codes[nc++] = need ? 27 : 31;
            figs = need;
        }
        codes[nc++] = c;
        if (c == 4) figs = false; // unshift on space
    }
    for (int k = 0; k < nc; ++k) {
        t->bits[n++] = 0, t->bits[n++] = 0;
        for (int b = 0; b < 5; ++b) {
            const int v = (codes[k] >> b) & 1;
            t->bits[n++] = v, t->bits[n++] = v;
        }
        t->bits[n++] = 1, t->bits[n++] = 1, t->bits[n++] = 1;
    }
    for (int i = 0; i < 60; ++i) t->bits[n++] = 1;
    t->nbits = n;
}

/// Adds this transmitter's sample at time ts (s) to out (re, im).
static void tx_sample(struct tx *t, double ts, int rate, double noise_pw, float *re, float *im) {
    if (ts < t->start_s) return;
    const double tt = ts - t->start_s;
    const long hb = (long) (tt * BAUD * 2);
    const int lvl = t->bits[hb % t->nbits] ^ (t->reversed ? 1 : 0);
    const double f = t->mark_hz + t->drift_hz_s * tt - (lvl ? 0 : 170.0);
    t->ph += 2 * M_PI * f / rate;
    if (t->ph > M_PI) t->ph -= 2 * M_PI;
    // signal power in 2500 Hz: noise_pw is the noise power over the whole stream (rate Hz)
    const double ps = noise_pw * 2500.0 / rate * pow(10, t->snr_db / 10);
    double a = sqrt(ps);
    if (t->fading) {
        // complex Gaussian gains, low-passed to about 0.3 Hz, mean power 1 (one-pole filter of white noise)
        const double k = 2 * M_PI * 0.3 / rate, w = sqrt(2 / k);
        t->fm_r += k * (w * grand() - t->fm_r), t->fm_i += k * (w * grand() - t->fm_i);
        t->fs_r += k * (w * grand() - t->fs_r), t->fs_i += k * (w * grand() - t->fs_i);
        const double g = lvl ? hypot(t->fm_r, t->fm_i) : hypot(t->fs_r, t->fs_i);
        a *= g / sqrt(2);
    }
    *re += (float) (a * cos(t->ph));
    *im += (float) (a * sin(t->ph));
}

static int nspots;
static struct rtty_spot spots[64];
static void on_spot(const struct rtty_spot *sp, void *user) {
    (void) user;
    if (nspots < 64) spots[nspots] = *sp;
    nspots++;
}

static void nap(long ms) {
    const struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/// Extra interferers for the false-spot case
enum { X_NONE, X_CARRIERS, X_CW, X_FT8 };

/// Runs secs of IQ through a band decoder. Returns the decoder's spots in spots[], count nspots.
static void run(const char *band, double centre_mhz, int rate, struct tx *txs, int ntx, double secs, int extra) {
    nspots = 0;
    struct rtty_band *b = rtty_band_start(band, centre_mhz, rate, on_spot, NULL);
    CHECK(b != NULL, "start %s", band);
    if (!b) return;
    for (int i = 0; i < ntx; ++i) tx_build(&txs[i]);
    const double noise_pw = 1e-6;
    const double sn = sqrt(noise_pw / 2);
    enum { CH = 4096 };
    float buf[2 * CH];
    const long total = (long) (secs * rate);
    double cph[6] = {0};
    for (long s0 = 0; s0 < total; s0 += CH) {
        const long n = total - s0 < CH ? total - s0 : CH;
        for (long i = 0; i < n; ++i) {
            const double ts = (double) (s0 + i) / rate;
            float re = (float) (sn * grand()), im = (float) (sn * grand());
            for (int k = 0; k < ntx; ++k) tx_sample(&txs[k], ts, rate, noise_pw, &re, &im);
            if (extra == X_CARRIERS || extra == X_CW) {
                // carriers 170 Hz apart (looks like RTTY tones in a spectrum), CW keyed at 25 WPM
                for (int k = 0; k < 6; ++k) {
                    const double f = 12000 + 170.0 * k + (k / 2) * 1000;
                    cph[k] += 2 * M_PI * f / rate;
                    double a = 3e-3;
                    if (extra == X_CW) a *= ((long) (ts * 1000 / 48) % 3) != 2 ? 1 : 0;
                    re += (float) (a * cos(cph[k])), im += (float) (a * sin(cph[k]));
                }
            } else if (extra == X_FT8) {
                // 8-FSK, 6.25 baud, 6.25 Hz spacing, several stations 170-ish Hz apart
                for (int k = 0; k < 6; ++k) {
                    const int sym = (int) ((ts * 6.25) + k * 3) % 8;
                    const double f = 16000 + 171.0 * k + 6.25 * ((sym * 5 + k) % 8);
                    cph[k] += 2 * M_PI * f / rate;
                    re += (float) (2e-3 * cos(cph[k])), im += (float) (2e-3 * sin(cph[k]));
                }
            }
            buf[2 * i] = re, buf[2 * i + 1] = im;
        }
        while (rtty_band_space(b) < (size_t) n) nap(1);
        rtty_band_push(b, buf, (size_t) n);
    }
    while (rtty_band_pending(b)) nap(2);
    nap(20);
    if (getenv("RTTY_DUMP")) rtty_band_dump(b);
    rtty_band_stop(b);
    for (int i = 0; i < ntx; ++i) free(txs[i].bits);
}

static bool spotted(const char *call, double mark_mhz, double tol_hz) {
    for (int i = 0; i < nspots && i < 64; ++i)
        if (!strcmp(spots[i].call, call) && fabs(spots[i].freq_mhz - mark_mhz) * 1e6 <= tol_hz) return true;
    return false;
}

int main(void) {
    // ITA2 round trip
    {
        bool f = false;
        const char *s = "CQ TEST VE6KDX 599 05";
        char out[64] = "";
        size_t o = 0;
        bool df = false;
        for (const char *p = s; *p; ++p) {
            bool need = f;
            const int c = rtty_baudot_encode(*p, &need);
            CHECK(c >= 0, "encode %c", *p);
            if (c != 4 && need != f) {
                char x = rtty_baudot(need ? 27 : 31, &df);
                CHECK(x == 0, "shift gives no char");
                f = need;
            }
            const char ch = rtty_baudot(c, &df);
            if (c == 4) f = false;
            if (ch) out[o++] = ch;
        }
        out[o] = 0;
        CHECK(!strcmp(out, s), "baudot round trip: '%s'", out);
    }

    const double C = 14.075; // 20 m stream centre
    // 1. three clean CQs at +10 dB, 192 kHz stream
    {
        struct tx t[3] = {
            {.mark_hz = 10200, .snr_db = 10, .msg = "CQ TEST VE6KDX VE6KDX CQ TEST VE6KDX VE6KDX ", .start_s = 0.3},
            {.mark_hz = 12450, .snr_db = 12, .msg = "CQ RU K1ABC K1ABC TEST ", .start_s = 1.1},
            {.mark_hz = 31300, .snr_db = 8, .msg = "CQ CQ DE DL2XYZ DL2XYZ PSE K ", .start_s = 2.0},
        };
        run("20", C, 192000, t, 3, 40, X_NONE);
        CHECK(spotted("VE6KDX", C + 0.0102, 6), "clean: VE6KDX at 14085.20 (%d spots)", nspots);
        CHECK(spotted("K1ABC", C + 0.01245, 6), "clean: K1ABC at 14087.45");
        CHECK(spotted("DL2XYZ", C + 0.0313, 6), "clean: DL2XYZ at 14106.30");
        CHECK(nspots == 3, "clean: exactly 3 spots, got %d", nspots);
        printf("clean 192k: %d spots\n", nspots);
    }
    // 2. weak signals, 48 kHz stream (centre 14.075 covers 14.0534..14.0966)
    {
        struct tx t[2] = {
            {.mark_hz = 9000, .snr_db = 0, .msg = "CQ TEST W7WEAK W7WEAK ", .start_s = 0.5},
            {.mark_hz = 15500, .snr_db = -3, .msg = "CQ TEST N0LOW N0LOW ", .start_s = 0.2},
        };
        run("20", C, 48000, t, 2, 60, X_NONE);
        CHECK(spotted("W7WEAK", C + 0.009, 6), "weak 0 dB: W7WEAK (%d spots)", nspots);
        printf("weak 48k: %d spots (0 dB %s, -3 dB %s)\n", nspots, spotted("W7WEAK", C + 0.009, 6) ? "yes" : "no",
               spotted("N0LOW", C + 0.0155, 6) ? "yes" : "no");
    }
    // 3. selective fading, drift, reversed shift (40 m, 192 kHz centred on 7.075)
    {
        const double C40 = 7.075;
        struct tx t[3] = {
            {.mark_hz = -30000, .snr_db = 12, .fading = true, .msg = "CQ TEST VA3FADE VA3FADE ", .start_s = 0.4},
            {.mark_hz = -20000, .snr_db = 10, .drift_hz_s = 0.5, .msg = "CQ TEST EA8DRF EA8DRF ", .start_s = 0.1},
            {.mark_hz = -10000, .snr_db = 10, .reversed = true, .msg = "CQ TEST JA1REV JA1REV ", .start_s = 0.7},
        };
        run("40", C40, 192000, t, 3, 60, X_NONE);
        CHECK(spotted("VA3FADE", C40 - 0.030, 8), "fading: VA3FADE (%d spots)", nspots);
        CHECK(spotted("EA8DRF", C40 - 0.020, 40), "drift: EA8DRF");
        bool rev = false;
        for (int i = 0; i < nspots && i < 64; ++i) rev |= !strcmp(spots[i].call, "JA1REV") && spots[i].reversed;
        CHECK(rev, "reversed: JA1REV spotted as reversed");
        printf("fading/drift/reversed: %d spots\n", nspots);
    }
    // 4. crowded: 12 signals 250 Hz apart
    {
        static char msgs[12][64];
        struct tx t[12];
        memset(t, 0, sizeof(t));
        for (int i = 0; i < 12; ++i) {
            snprintf(msgs[i], sizeof(msgs[i]), "CQ TEST W%dCR%c W%dCR%c ", i % 10, 'A' + i, i % 10, 'A' + i);
            t[i].mark_hz = 20000 + 250.0 * i;
            t[i].snr_db = 8 + (i % 4) * 3;
            t[i].msg = msgs[i];
            t[i].start_s = 0.13 * i;
        }
        run("20", C, 192000, t, 12, 40, X_NONE);
        int got = 0;
        for (int i = 0; i < 12; ++i) {
            char call[16];
            snprintf(call, sizeof(call), "W%dCR%c", i % 10, 'A' + i);
            got += spotted(call, C + (20000 + 250.0 * i) / 1e6, 8);
        }
        CHECK(got >= 11, "crowded: %d of 12 spotted", got);
        CHECK(nspots == got, "crowded: no extra spots (%d spots, %d right)", nspots, got);
        printf("crowded: %d of 12\n", got);
    }
    // 5. no false spots: noise, carriers 170 Hz apart, CW, FT8-like signals, several seeds
    {
        int falses = 0;
        const int kinds[] = {X_NONE, X_CARRIERS, X_CW, X_FT8};
        for (int k = 0; k < 4; ++k) {
            rng = 1234567ULL * (k + 1);
            run("20", C, k == 0 ? 192000 : 48000, NULL, 0, 120, kinds[k]);
            falses += nspots;
            for (int i = 0; i < nspots && i < 64; ++i) printf("  false: %s %.2f\n", spots[i].call, spots[i].freq_mhz * 1e3);
        }
        CHECK(falses == 0, "false spots: %d", falses);
        printf("false-spot runs: %d spots\n", falses);
    }
    printf("%s\n", fails ? "RTTY TESTS FAILED" : "rtty: all passed");
    return fails ? 1 : 0;
}
