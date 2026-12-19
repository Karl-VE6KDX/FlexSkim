// SPDX-License-Identifier: GPL-3.0-or-later
/// @file scp.h
/// @brief Super Check Partial known-calls list (MASTER.SCP, www.supercheckpartial.com) for the CW skimmer.
///
/// FlexSkim doesn't ship the list: it downloads MASTER.SCP to the settings folder on the user's PC, again when the copy
/// is older than 7 days, and reads it into a sorted table. A copy placed there by hand is used too.
#ifndef FLEXSKIM_SCP_H
#define FLEXSKIM_SCP_H

#include <stdbool.h>

#include "json.h"

/// Loads <dir>/MASTER.SCP if present and starts the weekly download thread (if enabled). Call once.
void scp_init(const char *dir, bool enabled);
/// Turns use (and downloading) of the list on or off.
void scp_set_enabled(bool on);
/// True if the list is on and loaded.
bool scp_ready(void);
/// True if the call (or the home call of a portable call, EA8/DL1ABC -> DL1ABC) is in the list.
bool scp_known(const char *call);
/// "scp":{...}: on, calls, file date, last download result.
void scp_json(struct jbuf *j);

#endif // FLEXSKIM_SCP_H
