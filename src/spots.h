// SPDX-License-Identifier: GPL-3.0-or-later
/// @file spots.h
/// @brief Formats SmartSDR "spot add" commands (wiki page TCPIP-spot, needs SmartSDR v2.3+).
/// Spaces inside a field are sent as byte 0x7F, per the wiki.
#ifndef OCTOSKIM_SPOTS_H
#define OCTOSKIM_SPOTS_H

#include <stddef.h>
#include <stdint.h>

struct spot {
    double rx_freq_mhz;     ///< Slice dial frequency + audio offset
    const char *callsign;
    const char *grid;       ///< May be NULL
    int power_dbm;          ///< INT32_MIN if unknown (FST4 messages carry no power)
    int snr_db;
    const char *mode;       ///< "WSPR", "FST4", "FST4W"
    int64_t timestamp;      ///< UNIX seconds of the slot start
    int lifetime_s;         ///< 0 = never expire
    const char *color;      ///< "#AARRGGBB" text colour, NULL = SmartSDR's default
    const char *source;     ///< NULL = the mode
    const char *comment;    ///< tooltip text; NULL = "<grid> <power>dBm <snr>dB"
};

/// Writes the command body ("spot add ...", without "C<seq>|"). snprintf return semantics.
int spot_format_add(char *out, size_t outlen, const struct spot *sp);

#endif // OCTOSKIM_SPOTS_H
