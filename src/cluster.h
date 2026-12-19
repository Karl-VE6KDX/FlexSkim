// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cluster.h
/// @brief DX cluster client (telnet, DX Spider / AR-Cluster / CC Cluster): logs in with the operator's call and reads
/// "DX de" lines into the spot list.
#ifndef FLEXSKIM_CLUSTER_H
#define FLEXSKIM_CLUSTER_H

#include <stdint.h>

#include "json.h"

struct cluster_spot {
    char spotter[16], call[16], comment[48], mode[8];
    double mhz;
    int64_t t;
};
typedef void (*cluster_fn)(const struct cluster_spot *s);

/// Connects to up to 4 "host:port" entries (comma separated, port 23 if missing) as call; "" = off. Callable again.
void cluster_start(const char *hostport, const char *call, cluster_fn on_spot);
/// Parses one "DX de" line (tests). Returns 0 if it was a spot.
int cluster_parse(const char *line, struct cluster_spot *s);
/// Mode for a spot: from the comment (FT8, CW, SSB...) or the band plan.
const char *cluster_mode_guess(double mhz, const char *comment);
/// "cluster":{host,state,spots,last}
void cluster_json(struct jbuf *j);

#endif
