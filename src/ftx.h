// FT8 / FT4 decoding from a DAX IQ stream (the CW skimmer's), using ft8_lib (MIT, Kārlis Goba).
//
// Each IQ band that covers an FT8 or FT4 dial frequency gets one channel per mode: the 3 kHz above the dial is mixed
// down and decimated to 12 kHz USB audio, cut into 15 s (FT8) or 7.5 s (FT4) slots by the PC clock, and decoded at
// the end of each slot on the band's own thread.
#ifndef OCTOSKIM_FTX_H
#define OCTOSKIM_FTX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ftx_decode {
    const char *band;  ///< "20"
    const char *mode;  ///< "FT8" or "FT4"
    int64_t slot;      ///< UNIX time of the slot start
    double freq_mhz;   ///< RF frequency of the signal (dial + audio offset)
    int audio_hz;
    int snr_db;
    double dt_s;
    const char *text;  ///< the message as WSJT-X shows it
    const char *call;  ///< the sender ("CQ K1ABC FN42" -> K1ABC; "W9XYZ K1ABC -07" -> K1ABC), "" if none
    const char *grid;  ///< 4-character grid if the message has one, else ""
    bool cq;           ///< the message is a CQ
};

typedef void (*ftx_decode_cb)(const struct ftx_decode *d, void *user);

struct ftx_band;

/// Starts FT8/FT4 decoding on an IQ stream centred on centre_mhz, sampled at rate Hz. Returns NULL if the stream
/// covers neither the FT8 nor the FT4 frequency of that band.
struct ftx_band *ftx_band_start(const char *band, double centre_mhz, int rate, ftx_decode_cb cb, void *user);
/// Feeds interleaved I/Q frames (full scale +-1). UDP thread only.
void ftx_band_push(struct ftx_band *b, const float *iq, size_t frames);
/// The same with the PC time of the first frame given (replaying a recording).
void ftx_band_push_timed(struct ftx_band *b, const float *iq, size_t frames, double t_first);
void ftx_band_stop(struct ftx_band *b);
/// Waits until every queued IQ-band decode is done (replaying a recording).
void ftx_queue_drain(void);
/// The same, leaving out FT8 and/or FT4 (a slice already decodes that mode on this band from its audio).
struct ftx_band *ftx_band_start_skip(const char *band, double centre_mhz, int rate, ftx_decode_cb cb, void *user,
                                     bool skip8, bool skip4);

/// 8 if mhz is a band's FT8 dial frequency, 4 if its FT4 one, else 0; band gets "20" etc.
int ftx_mode_for_dial(double mhz, char *band, size_t bandn);
/// FT8 or FT4 (mode 8 or 4) from a slice's 12 kHz audio (DIGU, dial = audio 0 Hz).
struct ftx_band *ftx_audio_start(const char *band, int mode, ftx_decode_cb cb, void *user);
/// One 15 s capture starting at slot (FT4: two 7.5 s slots). Not thread-safe per decoder; one caller at a time.
/// Returns the number of messages decoded.
int ftx_audio_decode(struct ftx_band *b, const float *audio, size_t n, int64_t slot, double dial_mhz);
void ftx_audio_stop(struct ftx_band *b);
/// "FT8 14.074, FT4 14.080" for the log.
const char *ftx_band_describe(const struct ftx_band *b);

#endif
