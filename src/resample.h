// SPDX-License-Identifier: GPL-3.0-or-later
/// @file resample.h
/// @brief Mono float -> mono 12 kHz, integer-factor FIR decimator (windowed-sinc low-pass, M = in_rate / 12000).
/// DAX reduced-bandwidth audio arrives at 24 kHz, so M = 2.
#ifndef FLEXSKIM_RESAMPLE_H
#define FLEXSKIM_RESAMPLE_H

#include <stddef.h>

#define RS_OUT_RATE 12000
#define RS_MAX_TAPS 127

struct decimator {
    int factor;                 ///< M
    int ntaps;
    float taps[RS_MAX_TAPS];
    float hist[RS_MAX_TAPS];    ///< Circular history of input samples
    int pos;
    int phase;                  ///< Counts input samples modulo M
};

/// @return 0 on success, -1 if in_rate is not an integer multiple of 12000.
int decimator_init(struct decimator *d, int in_rate);

/// @param in  Mono input samples at in_rate
/// @param n   Number of input samples
/// @param out Output buffer, must hold at least n/factor + 1 samples
/// @return number of 12 kHz samples written
size_t decimator_process(struct decimator *d, const float *in, size_t n, float *out);

#endif // FLEXSKIM_RESAMPLE_H
