// SPDX-License-Identifier: GPL-3.0-or-later
/// @file compare.h
/// @brief Antenna comparison (0.37.0): WSPR stations heard per band and antenna over the last hour, so two antennas on
/// the same band (side by side, or taking turns between band sets) can be compared on the same stations.
#ifndef OCTOSKIM_COMPARE_H
#define OCTOSKIM_COMPARE_H

#include <stdint.h>

#include "json.h"

/// One reported WSPR decode: its slot, band ("20"), the antenna it was heard on, the call and SNR.
void compare_add(int64_t slot, const char *band, const char *ant, const char *call, int snr);
/// "compare":[{band, a, b, both, diff, only_a, only_b, same_slot, same_diff, stations_a, stations_b, snr_a, snr_b}]
/// for every band heard on two antennas in the last hour.
void compare_json(struct jbuf *j, int64_t now);

#endif // OCTOSKIM_COMPARE_H
