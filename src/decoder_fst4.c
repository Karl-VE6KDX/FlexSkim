// SPDX-License-Identifier: GPL-3.0-or-later
/// FST4 / FST4W: hands one period of audio to WSJT-X's decoder (third_party/fst4/fst4_octoskim.f90), run with
/// WSJT-X's defaults: depth 3 (Deep), noise blanker 0. FST4W searches 1500 +-100 Hz (WSJT-X's FST4W Rx 1500, F Tol
/// 100); FST4 searches 200-2900 Hz (WSJT-X's default is 600-1400; OctoSkim looks at the whole passband).
#include "decoder_fst4.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

int fs_fst4_decode(const short *audio, int npts, int nutc, int ntrperiod, int iwspr, int nfa, int nfb, int nfqso,
                   int ntol, int ndepth, int nb, const char *mycall, const char *datadir);
void fs_fst4_result(int i, int *snr, float *dt, float *freq, float *sync, int *nap, char *msg);

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static char dir[480] = ".", call[16] = "";

bool fst4_available(void) { return true; }

void fst4_config(const char *d, const char *mycall) {
    pthread_mutex_lock(&lk);
    if (d && d[0]) snprintf(dir, sizeof(dir), "%s", d);
    if (mycall) snprintf(call, sizeof(call), "%s", mycall);
    pthread_mutex_unlock(&lk);
}

int fst4_decode(const float *audio, size_t n, int period_s, bool fst4w, int64_t slot, struct fst4_result *out, int max) {
    if (!audio || !n) return 0;
    const size_t cap = (size_t) 1800 * 12000;
    if (n > cap) n = cap;
    short *s = malloc(n * sizeof(short));
    if (!s) return -1;
    // 16-bit like a sound card / .wav, peak at 29000 as the WSPR path
    float peak = 1e-12f;
    for (size_t i = 0; i < n; ++i) peak = fmaxf(peak, fabsf(audio[i]));
    const float k = 29000.0f / peak;
    for (size_t i = 0; i < n; ++i) s[i] = (short) lrintf(audio[i] * k);
    const time_t t = (time_t) slot;
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    const int nutc = tm.tm_hour * 100 + tm.tm_min;
    pthread_mutex_lock(&lk);
    const int nres = fs_fst4_decode(s, (int) n, nutc, period_s, fst4w ? 1 : 0, fst4w ? 1400 : 200, fst4w ? 1600 : 2900,
                                    1500, fst4w ? 100 : 20, 3, 0, "", dir); // no own call: OctoSkim never transmits, and "VE6KDX ..." AP hints only made false "?" decodes (CQ hints stay)
    int m = 0;
    for (int i = 1; i <= nres && m < max; ++i) {
        int snr, nap;
        float dt, fr, sy;
        char msg[40] = "";
        fs_fst4_result(i, &snr, &dt, &fr, &sy, &nap, msg);
        msg[37] = 0;
        for (int j = 36; j >= 0 && (msg[j] == ' ' || msg[j] == 0); --j) msg[j] = 0;
        struct fst4_result *r = &out[m++];
        snprintf(r->msg, sizeof(r->msg), "%s", msg);
        r->snr_db = snr, r->dt_s = dt, r->audio_hz = fr, r->nap = nap;
    }
    pthread_mutex_unlock(&lk);
    free(s);
    return m;
}

// ---------- FT8 / FT4 (0.34.0): WSJT-X 3.0.1's decoders, third_party/fst4/ft8_octoskim.f90 ----------
//
// Run as WSJT-X runs them with "Enable AP" on: 200-3000 Hz, Rx frequency 1500 Hz, our call for a-priori decoding.
// One decoder for every band (it isn't reentrant and shares the Fortran library with FST4), so bands queue on lk.

#include <stdatomic.h>

int fs_ft8_decode(const short *audio, int ctx, int nutc, int nfa, int nfb, int nfqso, int ndepth, int apon,
                  const char *mycall, const char *hiscall);
int fs_ft4_decode(const short *audio, int nfa, int nfb, int nfqso, int ndepth, int apon, const char *mycall,
                  const char *hiscall);
void fs_ftx_result(int i, int *snr, float *dt, float *freq, int *nap, float *qual, char *msg);

static atomic_int ftx_depth = 3;
static atomic_int ftx_ctx_next = 0;

void wsjtx_ftx_config(int depth) { atomic_store(&ftx_depth, depth < 1 ? 1 : depth > 3 ? 3 : depth); }
int wsjtx_ftx_ctx_new(void) { return atomic_fetch_add(&ftx_ctx_next, 1) % 40 + 1; }

/// 16-bit audio as a sound card would give it: noise RMS about 200 (WSJT-X's input meter near 46 dB), clipped.
static void to_short(const float *audio, size_t n, short *s, size_t cap) {
    double e = 0;
    for (size_t i = 0; i < n; ++i) e += (double) audio[i] * audio[i];
    const double rms = n ? sqrt(e / (double) n) : 0;
    const float k = rms > 1e-12 ? (float) (200.0 / rms) : 0.0f;
    for (size_t i = 0; i < cap; ++i) {
        const float v = i < n ? audio[i] * k : 0.0f;
        s[i] = (short) lrintf(v > 32767.0f ? 32767.0f : v < -32767.0f ? -32767.0f : v);
    }
}

static double wall_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double) ts.tv_sec + ts.tv_nsec / 1e9;
}

/// The depth to use when the decode starts `late` seconds after its period ended: keep up rather than fall behind.
static int depth_for(double late, double period) {
    int d = atomic_load(&ftx_depth);
    if (late > 60.0) return d; // a recording being replayed, not a live band falling behind
    if (late > period * 0.6 && d > 1) d = 1;
    else if (late > period * 0.3 && d > 2) d = 2;
    return d;
}

static int collect(int nres, struct wsjtx_ftx_result *out, int max) {
    int m = 0;
    for (int i = 1; i <= nres && m < max; ++i) {
        int snr, nap;
        float dt, fr, q;
        char msg[40] = "";
        fs_ftx_result(i, &snr, &dt, &fr, &nap, &q, msg);
        msg[37] = 0;
        for (int j = 36; j >= 0 && (msg[j] == ' ' || msg[j] == 0); --j) msg[j] = 0;
        if (!msg[0]) continue;
        struct wsjtx_ftx_result *r = &out[m++];
        snprintf(r->msg, sizeof(r->msg), "%s", msg);
        r->snr_db = snr, r->dt_s = dt, r->audio_hz = fr, r->nap = nap, r->qual = q;
    }
    return m;
}

int wsjtx_ft8_decode(const float *audio, size_t n, int ctx, int64_t slot, struct wsjtx_ftx_result *out, int max) {
    enum { NPTS = 180000 };
    if (!audio || !n) return 0;
    short *s = malloc(NPTS * sizeof(short));
    if (!s) return -1;
    to_short(audio, n, s, NPTS);
    const time_t t = (time_t) slot;
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    const int nutc = tm.tm_hour * 10000 + tm.tm_min * 100 + tm.tm_sec;
    pthread_mutex_lock(&lk);
    const int depth = depth_for(wall_now() - (double) (slot + 15), 15.0);
    if (depth < atomic_load(&ftx_depth) && getenv("FTX_DEBUG"))
        fprintf(stderr, "[ft8] decoder busy: depth %d for slot %lld\n", depth, (long long) slot);
    const int nres = fs_ft8_decode(s, ctx, nutc, 200, 3000, 1500, depth, call[0] ? 1 : 0, call, "");
    const int m = collect(nres, out, max);
    pthread_mutex_unlock(&lk);
    free(s);
    return m;
}

int wsjtx_ft4_decode(const float *audio, size_t n, int64_t slot, struct wsjtx_ftx_result *out, int max) {
    enum { NPTS = 72576 };
    if (!audio || !n) return 0;
    short *s = malloc(NPTS * sizeof(short));
    if (!s) return -1;
    // the level from the whole 7.5 s, then the first 6.048 s (what WSJT-X decodes)
    to_short(audio, n, s, NPTS);
    pthread_mutex_lock(&lk);
    const int depth = depth_for(wall_now() - ((double) slot + 7.5), 7.5);
    const int nres = fs_ft4_decode(s, 200, 3000, 1500, depth, call[0] ? 1 : 0, call, "");
    const int m = collect(nres, out, max);
    pthread_mutex_unlock(&lk);
    free(s);
    return m;
}
