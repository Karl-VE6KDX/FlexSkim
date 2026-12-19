// SPDX-License-Identifier: GPL-3.0-or-later
/// End-to-end decoder test: synthesise a WSPR transmission as 12 kHz audio (the format the skimmer captures),
/// add white noise, and check that decoder_run() recovers the message, audio frequency and roughly the SNR.
#undef NDEBUG // these are checks, keep them in Release builds
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decoder.h"
#include "wsprd.h"
#include "wsprsim_utils.h"

static double gauss(void) {
    const double u1 = (rand() + 1.0) / (RAND_MAX + 2.0), u2 = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

/// snr_db is in WSJT-X's convention: signal power vs noise power in 2500 Hz.
static float *make_slot(const char *msg, double audio_hz, double snr_db, double start_s, size_t *n_out) {
    const size_t n = 114 * 12000;
    float *a = calloc(n, sizeof(float));
    unsigned char sym[162];
    static char hashtab[32768 * 13], loctab[32768 * 5]; // WSJT-X wsprd table sizes
    char m[32];
    snprintf(m, sizeof(m), "%s", msg);
    const int ok = get_wspr_channel_symbols(m, hashtab, loctab, sym);
    assert(ok == 1);

    // Noise: unit variance over the 6 kHz audio band -> power in 2500 Hz = 2500/6000.
    const double noise_sigma = 1.0;
    const double noise_2500 = noise_sigma * noise_sigma * 2500.0 / 6000.0;
    const double amp = sqrt(2.0 * noise_2500 * pow(10.0, snr_db / 10.0));
    const double df = 12000.0 / 8192.0;
    double ph = 0.0;
    for (int s = 0; s < 162; ++s) {
        const double f = audio_hz + (sym[s] - 1.5) * df;
        for (int k = 0; k < 8192; ++k) {
            const size_t idx = (size_t) (start_s * 12000) + (size_t) s * 8192 + k;
            if (idx < n) a[idx] += (float) (amp * cos(ph));
            ph += 2.0 * M_PI * f / 12000.0;
        }
    }
    for (size_t i = 0; i < n; ++i) a[i] += (float) (noise_sigma * gauss());
    *n_out = n;
    return a;
}

static void check(const char *msg, const char *call, const char *grid, int pwr, double hz, double snr) {
    size_t n;
    float *a = make_slot(msg, hz, snr, 1.0, &n);
    struct decode_result r[16];
    const int got = decoder_run(MODE_WSPR, a, n, r, 16);
    printf("%-14s at %.0f Hz, %+.0f dB -> %d decode(s)", msg, hz, snr, got);
    for (int i = 0; i < got; ++i)
        printf(" [%s %s %d dBm, %+d dB, %.1f Hz, dt %.1f]", r[i].callsign, r[i].grid, r[i].power_dbm, r[i].snr_db,
               r[i].audio_freq_hz, r[i].dt_s);
    printf("\n");
    assert(got >= 1);
    assert(strcmp(r[0].callsign, call) == 0 && strcmp(r[0].grid, grid) == 0 && r[0].power_dbm == pwr);
    assert(fabs(r[0].audio_freq_hz - hz) < 3.0);
    assert(abs(r[0].snr_db - (int) snr) <= 4);
    free(a);
}

int main(void) {
    srand(1234);
    check("K1JT FN20 30", "K1JT", "FN20", 30, 1500.0, -15.0);
    check("VE6KDX DO21 23", "VE6KDX", "DO21", 23, 1430.0, -24.0); // near the bottom of the window, weak
    check("G4ABC IO91 37", "G4ABC", "IO91", 37, 1580.0, -20.0);

    // Pure noise must not produce decodes.
    size_t n = 114 * 12000;
    float *a = calloc(n, sizeof(float));
    for (size_t i = 0; i < n; ++i) a[i] = (float) gauss();
    struct decode_result r[16];
    assert(decoder_run(MODE_WSPR, a, n, r, 16) == 0);
    free(a);
    puts("wspr decoder ok");
    return 0;
}
