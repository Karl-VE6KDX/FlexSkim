// SPDX-License-Identifier: GPL-3.0-or-later
/// Placeholder decoder: computes the slot's RMS level so you can see real audio arriving, and returns no decodes.
/// Replace this file with the wsprd / FST4 integration.
#include "decoder.h"

#include <math.h>
#include <stdio.h>

int decoder_run(enum wspr_mode mode, const float *audio, size_t n, struct decode_result *results, int max_results) {
    (void) results;
    (void) max_results;
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i) acc += (double) audio[i] * audio[i];
    const double rms = n ? sqrt(acc / n) : 0.0;
    fprintf(stderr, "[decoder] %s stub: %zu samples, RMS %.1f dBFS, no decoder linked yet\n",
            mode_timing_get(mode)->name, n, rms > 0 ? 20.0 * log10(rms) : -200.0);
    return 0;
}
void decoder_wspr_config(int deep, const char *dir) { (void) deep; (void) dir; }
