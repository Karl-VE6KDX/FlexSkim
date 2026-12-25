// SPDX-License-Identifier: GPL-3.0-or-later
/// @file outfeed.h
/// @brief Sends OctoSkim's spots to other programs and services:
///  - PSKReporter (IPFIX over UDP to report.pskreporter.info:4739): CW, FT8 and FT4
///  - a CW Skimmer-style telnet spot port ("DX de VE6KDX-#: ..."), for RBN Aggregator, loggers and cluster nodes
///  - WSJT-X-style UDP messages (heartbeat, status, decode) for FT8/FT4, for RBN Aggregator's FT# tab and the like
#ifndef OCTOSKIM_OUTFEED_H
#define OCTOSKIM_OUTFEED_H

#include <stdbool.h>
#include <stdint.h>

struct outfeed_cfg {
    char call[16], grid[8];
    bool psk;            ///< upload to PSKReporter
    int telnet_port;     ///< 0 = off
    char wsjtx[64];      ///< "host:port" for WSJT-X-style UDP, "" = off
};

/// Starts (or restarts with new settings) the feeds. Safe to call again at any time.
void outfeed_start(const struct outfeed_cfg *c);
void outfeed_stop(void);

/// A CW spot (already through OctoSkim's spot rules).
void outfeed_cw(const char *band, double freq_mhz, const char *call, int snr_db, int wpm, bool cq, int64_t t);
/// An RTTY spot (0.38.0): telnet "RTTY nn dB 45 BPS CQ" line and PSKReporter mode RTTY.
void outfeed_rtty(const char *band, double freq_mhz, const char *call, int snr_db, bool cq, int64_t t);
/// Every FT8/FT4 decode (WSJT-X UDP gets them all; PSKReporter de-duplicates per call/band/mode).
void outfeed_ftx_decode(const char *band, const char *mode, int64_t slot, double freq_mhz, int audio_hz, int snr_db,
                        double dt_s, const char *text, const char *call, const char *grid);
/// An FT8/FT4 station that was spotted on the panadapter (at most every 10 min per call/band/mode): telnet line.
void outfeed_ftx_spot(const char *mode, double freq_mhz, const char *call, int snr_db, bool cq, int64_t t);
/// CW bands' ranges for the telnet SKIMMER/SETT reply, e.g. "14000.0-14070.0,18068.0-18095.0".
void outfeed_set_ranges(const char *ranges_khz);

struct outfeed_stats {
    bool psk_on, telnet_on;
    uint64_t psk_sent;
    int psk_waiting, psk_fail_run, telnet_port, telnet_clients;
    int64_t psk_last_ok;
};
/// Counters for the header pills.
void outfeed_stats(struct outfeed_stats *st);

/// One-line state for the Status page / log, e.g. "PSKReporter: 42 sent; telnet: 1 client; WSJT-X UDP: 127.0.0.1:2237".
void outfeed_describe(char *out, int len);

#endif // OCTOSKIM_OUTFEED_H
