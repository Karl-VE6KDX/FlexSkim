// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dxcc.h
/// @brief Callsign -> DXCC entity, from the AD1C country file cty.dat (www.country-files.com).
///
/// OctoSkim downloads cty.dat to the settings folder and again when the copy is older than 7 days; a copy placed there
/// by hand is used too. WAE-only entries (prefix starting with '*') are skipped, so those calls count for their DXCC
/// entity.
#ifndef OCTOSKIM_DXCC_H
#define OCTOSKIM_DXCC_H

#include <stdbool.h>

#include "json.h"

struct dxcc_info {
    int idx;          ///< entity number in the loaded file (changes when the file is reloaded; see dxcc_generation)
    char name[40];
    char pfx[12];     ///< primary prefix, e.g. "VE", "K", "3B8"
    char cont[4];     ///< AF AN AS EU NA OC SA
    int cq, itu;
    float lat, lon;   ///< degrees, east positive
};

/// Loads <dir>/cty.dat if present and starts the weekly download thread. Call once.
void dxcc_init(const char *dir);
/// Loads a file directly (tests). Returns entities or -1.
long dxcc_load_file(const char *path);
/// Looks a call up. Returns false if unknown, maritime/aeronautical mobile, or no file loaded.
bool dxcc_lookup(const char *call, struct dxcc_info *out);
/// True if any prefix or listed call in the file starts with the call's first two characters (e.g. "TX" for TX5S,
/// a DXpedition the file may not list yet). True when no file is loaded.
bool dxcc_series_known(const char *call);
/// Number of entities loaded.
int dxcc_count(void);
/// Bumped on every (re)load, so users of entity numbers can rebuild.
unsigned dxcc_generation(void);
/// "cty":{entities,date,status}
void dxcc_json(struct jbuf *j);

#endif
