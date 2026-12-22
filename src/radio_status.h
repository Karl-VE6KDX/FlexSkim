// SPDX-License-Identifier: GPL-3.0-or-later
/// @file radio_status.h
/// @brief What the radio reports about itself, for the web Status page: meters (temperatures, voltages, signal
/// levels), "info", "version", "radio", "gps", "interlock" and "atu" status, uptime.
///
/// Meters, from the smartsdr-api-docs wiki (Metering-Protocol, TCPIP-meter):
///   "sub meter all" -> status lines "meter 13.src=RAD#13.num=208#13.nam=+13.8A#13.unit=Volts#..." ("meter 21 removed")
///   values arrive on the client's UDP port as VITA extension packets, class 0x8002, payload = (uint16 id, int16 raw)*
///   scaling: dB/dBm/dBFS raw/128, Volts/Amps raw/256, degC/degF raw/64, others raw.
#ifndef OCTOSKIM_RADIO_STATUS_H
#define OCTOSKIM_RADIO_STATUS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

#define FLEX_CLASS_METER 0x8002U

/// Forgets everything (new radio session).
void rs_reset(void);

/// Feeds a status line (tokens as split by flex_api). Returns true if it was one this module keeps.
bool rs_on_status(int ntok, char **tok);

/// Feeds the payload of a meter packet (class 0x8002).
void rs_on_meter_packet(const uint8_t *payload, size_t len);

/// Stores a reply made of key=value pairs, e.g. "info" (sep ',') or "version" (sep '#'), under a group name.
void rs_set_group(const char *group, const char *text, char sep);

/// Radio uptime in seconds as reported now (from "radio uptime").
void rs_set_uptime(long long secs);

/// Copies the value of `key` in status group `group` (e.g. "radio", "mf_enable"). False if not reported yet.
bool rs_get(const char *group, const char *key, char *out, size_t n);

/// Hottest temperature meter (normally PATEMP) in deg C, with its name. False if none reported yet.
bool rs_temperature(double *deg_c, char *name, size_t name_len);

/// A slice meter's latest value (src SLC, num = slice index, nam e.g. "LEVEL" or "24kHz"), if reported in the last 10 s.
bool rs_slice_meter(int slice, const char *name, double *value);

/// Writes the whole picture as one JSON object value (caller wrote the key).
void rs_json(struct jbuf *j);

/// Parses a meter number's scaled value for its unit (exposed for tests).
double rs_scale(const char *unit, int16_t raw);

#endif // OCTOSKIM_RADIO_STATUS_H
