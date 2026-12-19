// SPDX-License-Identifier: GPL-3.0-or-later
/// @file aprs.h
/// @brief APRS on 2 m (0.29.0): AFSK 1200 demodulator, AX.25/HDLC framing, APRS position parsing, the station list
/// behind the APRS page, and an optional receive-only iGate to APRS-IS.
///
/// Audio is the APRS slice's DAX audio after FlexSkim's decimator (12 kHz mono, 10 samples per 1200 baud bit). Several
/// demodulators with different mark/space weighting run side by side (FM transmitters differ in pre-emphasis) and a
/// frame is kept once if any of them gets a good FCS.
#ifndef FLEXSKIM_APRS_H
#define FLEXSKIM_APRS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define APRS_RATE 12000
#define APRS_SRC_2M 0 ///< 2 m AFSK 1200
#define APRS_SRC_HF 1 ///< HF AFSK 300 (1600/1800 Hz on a USB dial)
#define APRS_HF_LOW_HZ 1400 ///< HF APRS audio window: dial + 1.4 .. 2.0 kHz
#define APRS_HF_HIGH_HZ 2000

/// What an APRS information field says (only the parts the map and lists use).
struct aprs_info {
    char type[16];       ///< "position", "mic-e", "object", "item", "status", "message", "weather", "telemetry", ...
    bool has_pos;
    double lat, lon;
    char sym_table, sym_code;
    char name[12];       ///< object / item name ("" for a station's own position)
    bool killed;         ///< object or item deleted
    int course, speed;   ///< degrees, km/h (-1 = unknown)
    int alt_m;           ///< metres, -100000 = unknown
    char comment[128];
    char msg_to[12];     ///< message addressee
};

/// Parses an APRS information field. dest is the AX.25 destination call (Mic-E keeps the latitude there).
/// Returns 0 if anything was recognised.
int aprs_parse(const char *dest, const char *info, size_t n, struct aprs_info *out);

/// Decodes one AX.25 frame (FCS already removed and checked) into TNC2 text "SRC>DEST,PATH:info".
/// *direct is set when no digipeater has repeated it; via gets the last digipeater that did. Returns 0 if valid.
int aprs_ax25_to_tnc2(const uint8_t *f, size_t n, char *out, size_t len, bool *direct, char *via, size_t vlen);

/// APRS-IS passcode for a call (the SSID is ignored).
int aprs_passcode(const char *call);

/// Clears the station list and packet log and resets the demodulators (each radio session calls it).
void aprs_reset(void);
/// Home position for distances (from the grid), or none.
void aprs_set_home(double lat, double lon, bool have);
/// Marks APRS as running on a slice at mhz (0 = not running) for the page. slice = the radio's slice index (its meters).
void aprs_set_running(double mhz, const char *ant, char letter, int slice);
/// Feeds 12 kHz audio from the APRS slice.
void aprs_feed(const float *s, size_t n);
/// Feeds 12 kHz audio from HF APRS (a USB slice or IQ stream at the HF APRS dial: tones at 1600/1800 Hz).
void aprs_feed_hf(const float *s, size_t n);
/// HF APRS running at dial mhz on band ("30m"), decoded from ("slice F", "IQ 30m"); mhz 0 = off.
void aprs_set_hf(double mhz, const char *band, const char *from);
/// Handles one received frame (with FCS bytes): checks the FCS, logs it, updates the stations and the iGate.
/// Returns true if the FCS was good and the frame new.
bool aprs_frame(const uint8_t *f, size_t n);
/// Handles a packet already in TNC2 text form (tests and the fake radio's injector).
void aprs_packet_text(const char *tnc2, bool direct, const char *via);

/// GET /api/aprs: the station list (changed since t_since, UNIX s) and the packets after seq_since.
void aprs_json(struct jbuf *j, int64_t t_since, int64_t seq_since);

/// iGate settings: on/off, call with SSID, server "host:port", beacon its own position with a comment.
void aprs_igate_config(bool on, const char *call, const char *server, bool beacon, double lat, double lon,
                       const char *comment);

/// Status page line for the iGate ("VE6KDX-10, gated 12 (connected ...)"); false when the iGate is off.
bool aprs_igate_describe(char *out, size_t len);

#endif // FLEXSKIM_APRS_H
