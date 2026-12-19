// SPDX-License-Identifier: GPL-3.0-or-later
/// FST4 / FST4W: hands one period of audio to WSJT-X's decoder (third_party/fst4/fst4_flexskim.f90), run with
/// WSJT-X's defaults: depth 3 (Deep), noise blanker 0. FST4W searches 1500 +-100 Hz (WSJT-X's FST4W Rx 1500, F Tol
/// 100); FST4 searches 200-2900 Hz (WSJT-X's default is 600-1400; FlexSkim looks at the whole passband).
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
                                    1500, fst4w ? 100 : 20, 3, 0, call, dir);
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
