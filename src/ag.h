// SPDX-License-Identifier: GPL-3.0-or-later
/// @file ag.h
/// @brief 4O3A Antenna Genius control (0.33.0): picks the AG antenna for the bands OctoSkim skims on each radio input.
///
/// The AG (8x2) routes 8 antennas to 2 radio ports, A and B. In its Flex settings each port is bound to a radio
/// (serial number) and one of its antenna inputs (ANT1, ANT2). OctoSkim takes the ports bound to its own radio, works
/// out which bands its slices and IQ streams use on that input, and sets the port to that band (one band: the AG picks
/// its own antenna for it) or to an antenna whose RX bands cover all of them. It sets only the band and the RX antenna,
/// never the TX antenna, and leaves a port alone while it transmits. When someone else has a slice on that input
/// (SmartSDR), when OctoSkim stops, or when it is switched off, the port goes back to the band source it had (FLEX,
/// AUTO...), so the AG follows the radio again.
///
/// Protocol (4O3A genius-api-docs): UDP 9007 broadcasts "AG ip=... port=9007 v=... serial=... name=... ports=2";
/// TCP 9007, prologue "V4.0.22 AG", commands "C<seq>|<cmd>\r", replies "R<seq>|<hex>|<text>", status "S0|<text>".
#ifndef OCTOSKIM_AG_H
#define OCTOSKIM_AG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define AG_MAX_BANDS 16
#define AG_MAX_ANTS 16
#define AG_MAX_FREQS 24

struct ag_band { int id; char name[24]; double lo, hi; };
struct ag_ant { int id; char name[32]; uint16_t rx, tx; };

/// What OctoSkim uses on one radio antenna input (filled by the session, see ag_usage_fn).
struct ag_input {
    char input[8];                 ///< "ANT1", "ANT2", "XVTR"
    double mhz[AG_MAX_FREQS];      ///< dial / centre frequencies of OctoSkim's slices and IQ streams on it
    int n;
    bool foreign;                  ///< a slice that isn't OctoSkim's (SmartSDR) also listens on this input
};

/// Fills up to max inputs; returns how many. Called from the AG thread every couple of seconds. *serial gets the
/// connected radio's serial number ("" when unknown); returns -1 while no radio session runs.
typedef int (*ag_usage_fn)(struct ag_input *in, int max, char *serial, size_t serial_len);

/// Starts (or reconfigures) the AG client. on = 0: hand every port back and disconnect. host "" = find the AG on the
/// LAN. map: ports to use when the AG has no Flex binding for them, "A=ANT1,B=ANT2" ("" = only bound ports).
void ag_start(bool on, const char *host, const char *map, const char *dir, ag_usage_fn usage);
/// Hands every port OctoSkim set back to its own band source and waits a moment (program exit).
void ag_stop(void);
/// "ag":{...} for the Status page.
void ag_json(struct jbuf *j);

/// The choice itself (tests): bands and antennas from the AG, frequencies on one input, busy = antennas the other port
/// uses (bit per antenna id). Writes the AG band to set and the RX antenna (0 = let the AG pick for that band).
/// Returns how many of the n frequencies the choice covers (0 = none of them is in an AG band).
int ag_pick(const struct ag_band *b, int nb, const struct ag_ant *a, int na, const double *mhz, int n, uint32_t busy,
            int *band, int *ant, char *why, size_t why_len);
/// Parses "key=value key=value" fields of an AG line (tests). Returns the value of key or NULL (static buffer).
const char *ag_field(const char *line, const char *key);

#endif
