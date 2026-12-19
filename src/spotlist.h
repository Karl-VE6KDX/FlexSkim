// SPDX-License-Identifier: GPL-3.0-or-later
/// @file spotlist.h
/// @brief The Spots tab: FlexSkim's own skimmer spots and DX cluster spots in one list, one row per call, band and
/// mode, with the DXCC entity and whether it is needed (dxlog).
#ifndef FLEXSKIM_SPOTLIST_H
#define FLEXSKIM_SPOTLIST_H

#include <stdint.h>

#include "json.h"

enum { SL_CW = 1, SL_FT = 2, SL_WSPR = 4, SL_CLUSTER = 8 };

/// Adds or refreshes a spot. snr = INT32_MIN if unknown; spotter/comment/grid may be NULL.
void spotlist_add(unsigned src, const char *call, double mhz, const char *mode, int snr, const char *spotter,
                  const char *comment, const char *grid, int64_t t);
struct spot_filter {
    int max_age_s;
    char band[8];   ///< "20m", "" = all
    char mode[8];   ///< "CW" / "DIG" / "PH" = mode class, else exact ("FT8"), "" = all
    char src[8];    ///< "here", "cluster", "" = all
    char cont[4];   ///< "" = all
    char need[48];  ///< comma list of need words ("new,band"), "" = all
    char q[24];     ///< call, prefix or country text (upper case)
    int limit;      ///< most rows to send
};
/// "spots":[...] newest first, filtered; also "total" (all spots in the age window) and "matched".
void spotlist_json(struct jbuf *j, const struct spot_filter *f);
/// Removes every spot.
void spotlist_clear(void);

#endif
