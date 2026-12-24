// SPDX-License-Identifier: GPL-3.0-or-later
/// @file wsprnet.h
/// @brief Optional WSPRnet reporting, done on its own thread so a slow or dead network never delays decoding.
///
/// Uses WSPRnet's HTTP "post" interface, the same one rtlsdr-wsprd and WSJT-X use:
///   function=wspr     one request per decode (rcall, rgrid, rqrg=dial MHz, date=YYMMDD, time=HHMM, sig, dt,
///                     drift, tqrg=signal MHz, tcall, tgrid, dbm, version, mode=2)
///   function=wsprstat one request per slice per slot with no decodes, so WSPRnet knows we were listening
#ifndef OCTOSKIM_WSPRNET_H
#define OCTOSKIM_WSPRNET_H

#include <stdbool.h>
#include <stdint.h>

#include "decoder.h"

/// @param base_url  e.g. "https://wsprnet.org/post"
/// @return 0 on success, -1 if uploads are unavailable (built without libcurl) or init failed
int wsprnet_start(const char *base_url, const char *rcall, const char *rgrid);
void wsprnet_stop(void);
/// Second copies of a spot (a band on two antennas at once) left out of the uploads so far.
unsigned long wsprnet_merged(void);
bool wsprnet_available(void);

/// Queue reports for one slice's slot. dial_hz is the slice dial frequency, slot_start the UTC slot start.
void wsprnet_stats(unsigned long *sent, unsigned long *failed, int *queued);
void wsprnet_report(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n);
/// The same for FST4W: mode = WSJT-X's code (3 = FST4W-120, 5, 15, 30 = the period in minutes).
void wsprnet_report_mode(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n, int mode);

#endif // OCTOSKIM_WSPRNET_H
