// SPDX-License-Identifier: GPL-3.0-or-later
/// @file decoder.h
/// @brief Decoder interface. The WSPR / FST4 engines plug in behind this.
///
/// WSPR: src/decoder_wspr.c, using WSJT-X's wsprd in third_party/wsprd (needs libfftw3f).
/// src/decoder_stub.c is used instead when FFTW is missing. FST4/FST4W are not integrated yet (WSJT-X's
/// implementation is Fortran).
#ifndef FLEXSKIM_DECODER_H
#define FLEXSKIM_DECODER_H

#include <stddef.h>
#include <stdint.h>

#include "slot_timer.h"

struct decode_result {
    char callsign[16];
    char grid[8];
    int power_dbm;          ///< INT32_MIN when the mode has no power field
    int snr_db;
    double dt_s;
    double audio_freq_hz;   ///< Offset from the slice dial frequency
    int drift_hz;
};

/// Decodes one slot of 12 kHz mono audio.
/// @return number of results written (<= max_results), or -1 on error
int decoder_run(enum wspr_mode mode, const float *audio, size_t n, struct decode_result *results, int max_results);

/// WSPR depth (0 = WSJT-X Normal, 1 = Deep) and the folder for wsprd's hashtable.txt (NULL = keep).
void decoder_wspr_config(int deep, const char *dir);

#endif // FLEXSKIM_DECODER_H
