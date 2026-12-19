// SPDX-License-Identifier: GPL-3.0-or-later
/// FST4 and FST4W decoding (2200 m and 630 m): WSJT-X 3.0.1's own decoder (third_party/fst4, Fortran).
#ifndef OCTOSKIM_DECODER_FST4_H
#define OCTOSKIM_DECODER_FST4_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct fst4_result {
    char msg[40];    ///< the message as WSJT-X shows it, trimmed ("CQ K1JT FN20", "K1JT FN20 30")
    int snr_db;
    double dt_s;
    double audio_hz; ///< offset from the dial
    int nap;         ///< 0, or the a-priori decoding pass that found it
};

/// True when this build has the FST4 decoder (it needs a Fortran compiler).
bool fst4_available(void);
/// Folder for the decoder's files (fst4w_calls.txt), and our callsign (FST4 a-priori decoding uses it).
void fst4_config(const char *dir, const char *mycall);
/// Decodes one T/R period of 12 kHz audio that starts at the period boundary. period_s 60/120 (FST4) or
/// 120/300/900/1800 (FST4W). Calls are serialised (the decoder isn't reentrant). Returns the number of results.
int fst4_decode(const float *audio, size_t n, int period_s, bool fst4w, int64_t slot, struct fst4_result *out, int max);

#endif
