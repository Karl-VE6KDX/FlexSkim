// SPDX-License-Identifier: GPL-3.0-or-later
/// Built without a Fortran compiler: no FST4/FST4W.
#include "decoder_fst4.h"
bool fst4_available(void) { return false; }
void fst4_config(const char *dir, const char *mycall) { (void) dir, (void) mycall; }
int fst4_decode(const float *audio, size_t n, int period_s, bool fst4w, int64_t slot, struct fst4_result *out, int max) {
    (void) audio, (void) n, (void) period_s, (void) fst4w, (void) slot, (void) out, (void) max;
    return 0;
}
