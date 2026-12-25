// SPDX-License-Identifier: GPL-3.0-or-later
/// @file iq.h
/// @brief DAX IQ streams for the CW skimmer (step 1: open them, measure them, record them to a WAV file).
///
/// The FLEX-6700 has 4 DAX IQ channels, each up to 192 kHz wide and centred on the panadapter it is assigned to.
/// OctoSkim puts one on a panadapter per CW band, counts what arrives, and can record a stretch to an IQ WAV file
/// (2 channels: I left, Q right, 32-bit float) for offline decoder tests or for SDR programs such as HDSDR.
#ifndef OCTOSKIM_IQ_H
#define OCTOSKIM_IQ_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#include "json.h"
#include "vita49.h"

#define IQ_MAX 4
#define IQ_FULL_SCALE 32768.0f ///< DAX IQ floats run to +-32768 (SparkGap: DAXIQ_FULL_SCALE); scaled to +-1

/// Panadapter centre (MHz) OctoSkim uses for a CW band, e.g. "20" -> 14.075; 0 if the band isn't known.
/// The centre puts the CW segment and the band's WSPR frequency inside the middle 170 kHz of a 192 kHz stream.
double iq_band_centre(const char *band);
/// Bottom edge of the band (MHz), 0 if unknown.
double iq_band_low(const char *band);

struct cw_band;
struct ftx_band;
struct rtty_band;

struct iq_stream {
    char band[8];              ///< "20" (meters)
    double centre_mhz;
    int channel;               ///< DAX IQ channel 1..4
    uint32_t pan;
    uint32_t stream_id;
    int rate_set;              ///< Rate asked for, Hz
    char note[160];            ///< Why it isn't running, or what the radio refused

    // UDP thread
    int last_count;
    bool le;                   ///< payload is little-endian (decided on the first packet)
    bool endian_known;
    _Atomic uint64_t packets, samples, lost_packets, gaps;
    _Atomic uint32_t packet_class;
    _Atomic int spp;           ///< IQ samples per packet
    double pwr_sum;            ///< sum of I^2+Q^2 since the last tick (UDP thread), read by the tick
    _Atomic int64_t pwr_n;
    _Atomic uint64_t pwr_bits; ///< power sum published for the tick (double bits)
    double peak;

    // Measured by iq_tick() over the last ~10 s
    _Atomic int64_t meas_rate;     ///< IQ samples/s
    _Atomic int64_t meas_pps;      ///< packets/s
    _Atomic int64_t meas_lost_pm;  ///< packets the counter says were lost, per minute
    _Atomic int32_t meas_level_cdb;///< mean power, centi-dBFS
    uint64_t prev_samples, prev_packets, prev_lost;
    double prev_t;
    double first_tick;         ///< when iq_tick first saw the stream running without data
    bool warned;

    // What this stream is for (set by main before it starts)
    bool want_cw;               ///< a CW band (Settings > CW skimmer)
    bool want8, want4, want_wspr; ///< digital modes ticked on this band (iq_auto)
    char ant[8];                ///< antenna for its panadapter ("" = default)
    char ant_radio[12];         ///< antenna the radio reports for that panadapter (session thread)
    void *_Atomic tap_user;     ///< receives the stream's IQ through the tap set with iq_set_tap (WSPR from IQ)
    void *_Atomic tap_user2;    ///< a second tap user (HF APRS from IQ, 0.30.0)
    bool want_aprs;             ///< HF APRS is decoded from this stream

    bool ftx_tried;             ///< FT8/FT4 decoder start was tried
    bool cw_failed;             ///< cw_band_start refused (no CW segment in the stream)
    struct cw_band *_Atomic cw; ///< CW decoder fed from the UDP thread (started by main once the rate is right)
    struct ftx_band *_Atomic ftx; ///< FT8/FT4 decoder fed the same way
    bool rtty_failed;           ///< rtty_band_start refused (the stream doesn't cover the RTTY sub-band)
    struct rtty_band *_Atomic rtty; ///< RTTY decoder (0.38.0), fed the same way
};

/// Called on the IQ UDP thread with each packet's IQ (iq = NULL: `frames` lost, give silence), once tap_user is set.
typedef void (*iq_tap_fn)(void *user, const float *iq, size_t frames);
void iq_set_tap(iq_tap_fn fn);
/// Band name ("20") for a frequency in MHz that iq_band_centre knows, else NULL.
const char *iq_band_of(double mhz);

/// Sets *f8 / *f4 if a running IQ stream decodes FT8 / FT4.
void iq_ft_modes(bool *f8, bool *f4);

/// Clears the stream list (start of a session).
void iq_reset(void);
/// Adds a stream for a band. Returns it, or NULL if 4 are already listed.
struct iq_stream *iq_add(const char *band, double centre_mhz, int channel, int rate);
int iq_count(void);
struct iq_stream *iq_get(int i);
struct iq_stream *iq_by_stream(uint32_t id);
/// UDP thread: one IQ packet.
void iq_on_packet(struct iq_stream *s, const struct vita_packet *p);
/// Every few seconds from the session loop: updates the measured rates.
void iq_tick(double now);
/// Session ended: a recording still running is written as it is.
void iq_session_end(void);

/// Folder recordings go to (the settings folder).
void iq_set_dir(const char *dir);
/// Starts recording `seconds` of stream i. Returns 0, or -1 with a reason in err.
int iq_record(int i, int seconds, char *err, size_t errlen);

/// "iq":[...] items plus the recording state.
void iq_json(struct jbuf *j);

/// True for the VITA packet classes of DAX IQ (24/48/96/192 kHz).
bool iq_is_iq_class(uint16_t packet_class);
/// Rate a DAX IQ packet class stands for, Hz (0 if unknown).
int iq_class_rate(uint16_t packet_class);

#endif // OCTOSKIM_IQ_H
