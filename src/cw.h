// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cw.h
/// @brief CW skimmer: finds and decodes every CW signal in a band's DAX IQ stream and reports callsigns.
///
/// Per band (one thread each):
///   IQ -> one FFT every 15 ms over 80 ms (Hann), 12.5 Hz bins: the same time/frequency grid as the DeepCW model's
///   3200 Hz / 256-point / 48-hop spectrogram, so every 3-bin strip of the wide FFT is a model input
///   -> every second: find keyed narrow signals in the band's CW segment
///   -> every 3 s: run the model on each signal's last 12 s, stitch the overlapping windows (posterior averaging,
///      ported from deepcw-engine's decode_morse.py, MIT), append the new characters to that signal's text
///   -> pick out callsigns (CQ / DE / TEST context, a call must be copied twice) and report spots.
#ifndef OCTOSKIM_CW_H
#define OCTOSKIM_CW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

struct cw_spot {
    char call[16];
    char band[8];
    double freq_mhz;   ///< carrier frequency
    int snr_db;        ///< signal over the noise in a 12.5 Hz bin
    int wpm;
    bool cq;           ///< heard calling CQ / TEST
    bool known;        ///< in the Super Check Partial list
    int64_t t;         ///< UNIX seconds
    char text[72];     ///< what was copied around the call
};

typedef void (*cw_spot_cb)(const struct cw_spot *sp, void *user);

struct cw_band;

/// CW segment (MHz) OctoSkim decodes on a band, e.g. "20" -> 14.000..14.070. Returns false if unknown.
bool cw_band_segment(const char *band, double *lo, double *hi);

/// Starts a band's decoder thread. rate: IQ samples/s (24000..192000). Returns NULL on failure.
struct cw_band *cw_band_start(const char *band, double centre_mhz, int rate, cw_spot_cb cb, void *user);
/// UDP thread: IQ samples (interleaved I,Q, scaled to +-1). Drops them if the decoder falls behind.
void cw_band_push(struct cw_band *b, const float *iq, size_t frames);
/// Room left in the IQ ring (frames); for the replay tool, which pushes faster than real time.
size_t cw_band_space(struct cw_band *b);
/// Prints every signal's copied text (replay tool).
void cw_band_dump(struct cw_band *b);
/// Stops and frees (also removes it from the web view).
void cw_band_stop(struct cw_band *b);

/// "cw":{...} for /api/cw: decoder state, signals per band with their latest text, recent spots.
void cw_json(struct jbuf *j, int max_spots);
/// Forget the spot history (web "Clear").
void cw_clear_spots(void);

// Exposed for tests.
bool cw_is_callsign(const char *s);

#endif // OCTOSKIM_CW_H
