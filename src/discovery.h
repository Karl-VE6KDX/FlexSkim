// SPDX-License-Identifier: GPL-3.0-or-later
/// @file discovery.h
/// @brief Finds FlexRadios on the local network.
///
/// Each radio broadcasts a VITA-49 extension packet about once a second to UDP port 4992 (OUI 0x001C2D, packet
/// class 0xFFFF). The payload is text: "model=FLEX-6700 serial=... nickname=... callsign=... ip=192.168.1.50
/// port=4992 version=... status=Available inuse_host=..." (spaces inside values sent as 0x7F). This is how SmartSDR
/// lists radios. The port is shared (SO_REUSEADDR), so SmartSDR on the same PC still hears them too.
#ifndef OCTOSKIM_DISCOVERY_H
#define OCTOSKIM_DISCOVERY_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"

/// Starts listening in the background (no-op if already listening). OctoSkim listens only while it is stopped, so
/// it never holds port 4992 while SmartSDR, DAX or CAT on the same PC may need it.
void discovery_start(void);
/// Stops listening (no-op if not listening). Radios already heard are kept.
void discovery_stop(void);
/// True while listening.
bool discovery_listening(void);

/// Feeds one datagram (exposed for tests). Returns true if it was a radio announcement.
bool discovery_feed(const uint8_t *buf, size_t len);

/// Radios heard in the last 10 s as a JSON array value (caller wrote the key).
void discovery_json(struct jbuf *j);

/// If exactly one radio has been heard recently, copies its IP and a description ("FLEX-6700 VE6KDX") and returns
/// true.
bool discovery_single(char *ip, size_t ip_len, char *desc, size_t desc_len);

/// Serial number of the radio at ip (heard earlier). Returns true if known.
bool discovery_serial(const char *ip, char *out, size_t len);

#endif // OCTOSKIM_DISCOVERY_H
