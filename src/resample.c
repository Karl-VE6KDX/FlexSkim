// SPDX-License-Identifier: GPL-3.0-or-later
#include "resample.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

int decimator_init(struct decimator *d, int in_rate) {
    memset(d, 0, sizeof(*d));
    if (in_rate < RS_OUT_RATE || in_rate % RS_OUT_RATE != 0) return -1;
    d->factor = in_rate / RS_OUT_RATE;

    if (d->factor == 1) {
        d->ntaps = 1;
        d->taps[0] = 1.0f;
        return 0;
    }

    // Windowed-sinc low-pass, cutoff a bit under the new Nyquist (6 kHz). WSPR/FST4 live below ~3 kHz audio,
    // so we have lots of transition band to play with.
    d->ntaps = 32 * d->factor + 1;
    if (d->ntaps > RS_MAX_TAPS) d->ntaps = RS_MAX_TAPS | 1;
    const double fc = 0.45 / d->factor; // normalised to input rate
    const int mid = d->ntaps / 2;
    double sum = 0.0;
    for (int i = 0; i < d->ntaps; ++i) {
        const int k = i - mid;
        const double sinc = (k == 0) ? 2.0 * fc : sin(2.0 * M_PI * fc * k) / (M_PI * k);
        const double w = 0.42 - 0.5 * cos(2.0 * M_PI * i / (d->ntaps - 1)) +
                         0.08 * cos(4.0 * M_PI * i / (d->ntaps - 1)); // Blackman
        d->taps[i] = (float) (sinc * w);
        sum += d->taps[i];
    }
    for (int i = 0; i < d->ntaps; ++i) d->taps[i] = (float) (d->taps[i] / sum);
    return 0;
}

size_t decimator_process(struct decimator *d, const float *in, size_t n, float *out) {
    size_t nout = 0;
    for (size_t i = 0; i < n; ++i) {
        d->hist[d->pos] = in[i];
        d->pos = (d->pos + 1) % d->ntaps;
        if (++d->phase < d->factor) continue;
        d->phase = 0;
        float acc = 0.0f;
        int idx = d->pos; // oldest sample
        for (int t = 0; t < d->ntaps; ++t) {
            acc += d->taps[t] * d->hist[idx];
            idx = (idx + 1) % d->ntaps;
        }
        out[nout++] = acc;
    }
    return nout;
}
