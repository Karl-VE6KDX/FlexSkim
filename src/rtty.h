// SPDX-License-Identifier: GPL-3.0-or-later
/// @file rtty.h
/// @brief RTTY skimmer (0.38.0): finds and decodes every amateur RTTY signal (45.45 baud, 170 Hz shift) in a band's
/// DAX IQ stream and reports the callsigns it copies.
///
/// Per band (one thread each, fed from the same IQ stream as the CW skimmer):
///   IQ -> every ~43 ms an FFT of the last ~85 ms (bins of 11.72 Hz, 50% overlap)
///   -> Hann-windowed copy, power averaged over ~2 s: look for pairs of tones 170 Hz apart with a dip between them
///   -> rectangular copy: each signal's 750 Hz around its centre is cut out (overlap-save fast convolution) and
///      turned into 750 samples/s of baseband IQ
///   -> mark/space filters one bit long, fldigi-style "optimal" automatic threshold (Kok Chen W7AY) for selective
///      fading, a start/5 data/stop bit UART, ITA2/US-TTY letters and figures with unshift on space
///   -> callsigns from CQ / TEST / DE context, copied twice (once more outside CQ / DE), Super Check Partial helps.
/// Spots carry the MARK frequency (the higher tone), as RTTY loggers and other skimmers report it.
#ifndef OCTOSKIM_RTTY_H
#define OCTOSKIM_RTTY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

struct rtty_spot {
    char call[16];
    char band[8];
    double freq_mhz; ///< mark frequency
    int snr_db;      ///< per 11.7 Hz bin, mark and space tones together over the band's noise
    bool cq;         ///< heard calling CQ / TEST
    bool known;      ///< in the Super Check Partial list
    bool reversed;   ///< copied with mark and space swapped
    int64_t t;       ///< UNIX seconds
    char text[72];   ///< what was copied around the call
};

typedef void (*rtty_spot_cb)(const struct rtty_spot *sp, void *user);

struct rtty_band;

/// RTTY sub-band (MHz) OctoSkim decodes on a band, e.g. "20" -> 14.075..14.150. Returns false if none.
bool rtty_band_segment(const char *band, double *lo, double *hi);

/// Starts a band's decoder thread. rate: IQ samples/s (24000..192000). Returns NULL if the stream doesn't cover
/// the band's RTTY sub-band or on failure.
struct rtty_band *rtty_band_start(const char *band, double centre_mhz, int rate, rtty_spot_cb cb, void *user);
/// UDP thread: IQ samples (interleaved I,Q, scaled to +-1). Drops them if the decoder falls behind.
void rtty_band_push(struct rtty_band *b, const float *iq, size_t frames);
/// Room left in the IQ ring (frames) and frames not yet processed (replay tool and tests push faster than real time).
size_t rtty_band_space(struct rtty_band *b);
size_t rtty_band_pending(struct rtty_band *b);
/// Prints every signal's copied text (replay tool).
void rtty_band_dump(struct rtty_band *b);
/// Stops and frees (also removes it from the web view).
void rtty_band_stop(struct rtty_band *b);

/// "rtty":{...} for /api/rtty: bands, signals with their latest text, recent spots.
void rtty_json(struct jbuf *j, int max_spots);
/// Forget the spot history (web "Clear").
void rtty_clear_spots(void);
/// Spots made since start (Status page).
uint64_t rtty_spot_count(void);

// Exposed for tests.
/// Decodes one 5-bit ITA2 code with the shift state (*figs). Returns the character, or 0 for shifts/NUL.
char rtty_baudot(int code, bool *figs);
/// Encodes one character to ITA2 (letters or figures); returns -1 if it has no code. *figs tells which case it needs.
int rtty_baudot_encode(char c, bool *figs);

#endif // OCTOSKIM_RTTY_H
