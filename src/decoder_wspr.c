// SPDX-License-Identifier: GPL-3.0-or-later
/// WSPR decoder: 12 kHz real audio of one slot -> WSJT-X's wsprd (third_party/wsprd, from WSJT-X 2.7.0 / 3.0.1).
/// "Normal" runs it as WSJT-X Normal does (-C 500 -o 4: three passes with subtraction, block demodulation, OSD),
/// "Deep" as WSJT-X Deep (adds -d, more candidates; about 3x the CPU).
#include "decoder.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wsprd.h"

static pthread_mutex_t cfg_lock = PTHREAD_MUTEX_INITIALIZER; // data_dir; wsprd itself is thread-safe (one band per thread)
static atomic_int wspr_deep = 1;
static char data_dir[512] = ".";

void decoder_wspr_config(int deep, const char *dir) {
    atomic_store(&wspr_deep, deep ? 1 : 0);
    if (dir && dir[0]) {
        pthread_mutex_lock(&cfg_lock);
        snprintf(data_dir, sizeof(data_dir), "%s", dir);
        pthread_mutex_unlock(&cfg_lock);
    }
}

/// Splits wsprd's message text into call / grid / power: type 1 "K1ABC FN42 37", type 2 "PJ4/K1ABC 37",
/// type 3 "<PJ4/K1ABC> FK52UD 37" (or "<...> FK52UD 37" when the call isn't in the hash table yet).
static void parse_message(const char *msg, struct decode_result *r) {
    char buf[32], *save = NULL, *tok[4];
    int n = 0;
    snprintf(buf, sizeof(buf), "%s", msg);
    for (char *t = strtok_r(buf, " ", &save); t && n < 4; t = strtok_r(NULL, " ", &save)) tok[n++] = t;
    r->power_dbm = INT32_MIN;
    if (n < 2) return;
    const char *call = tok[0];
    size_t len = strlen(call);
    if (len > 2 && call[0] == '<' && call[len - 1] == '>' && strcmp(call, "<...>") != 0) {
        call++; // "<VE6KDX>": resolved from the hash table, report the plain callsign
        len -= 2;
    }
    snprintf(r->callsign, sizeof(r->callsign), "%.*s", (int) len, call);
    if (n >= 3) snprintf(r->grid, sizeof(r->grid), "%s", tok[1]);
    r->power_dbm = atoi(tok[n - 1]);
}

int decoder_run(enum wspr_mode mode, const float *audio, size_t n, struct decode_result *results, int max_results) {
    if (mode != MODE_WSPR) return 0; // FST4/FST4W not integrated yet

    // wsprd reads 16-bit WAV samples / 32768. Its decode doesn't depend on the level, but keep the input in the
    // same range (peak 0.885, as the "Save WSPR slot audio" files) so live and file decodes match exactly.
    float *a = malloc(n * sizeof(float));
    struct wsprd_result *dec = calloc(WSPRD_MAX_RESULTS, sizeof(*dec));
    if (!a || !dec) {
        free(a);
        free(dec);
        return -1;
    }
    float peak = 1e-12f;
    for (size_t i = 0; i < n; ++i) peak = fmaxf(peak, fabsf(audio[i]));
    const float k = 29000.0f / peak;
    for (size_t i = 0; i < n; ++i) a[i] = (float) lrintf(audio[i] * k) / 32768.0f; // the WAV's 16-bit rounding

    char dir[sizeof(data_dir)];
    pthread_mutex_lock(&cfg_lock);
    memcpy(dir, data_dir, sizeof(dir));
    pthread_mutex_unlock(&cfg_lock);
    const struct wsprd_opts opt = {
        .maxcycles = 500, .osd_depth = 4, .deep = atomic_load(&wspr_deep), .data_dir = dir,
    };
    const int nres = wsprd_run(a, n, &opt, dec, WSPRD_MAX_RESULTS); // several bands run this at once

    int out = 0;
    for (int i = 0; i < nres && out < max_results; ++i) {
        struct decode_result *r = &results[out++];
        memset(r, 0, sizeof(*r));
        parse_message(dec[i].message, r);
        r->snr_db = (int) lroundf(dec[i].snr);
        r->dt_s = dec[i].dt; // the audio starts at the slot boundary, as a WSJT-X .wav does
        r->audio_freq_hz = dec[i].freq_hz;
        r->drift_hz = (int) dec[i].drift; // truncated, as WSJT-X prints it (0.5 Hz shows as 0)
    }
    free(a);
    free(dec);
    return out;
}
