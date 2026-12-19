// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dxlog.h
/// @brief The operator's log, for "needed" DXCC: an ADIF export (N1MM Logger+), the LoTW confirmations ADIF and the
/// contacts N1MM broadcasts as they are logged (UDP, <contactinfo>). Files are re-read when they change.
#ifndef OCTOSKIM_DXLOG_H
#define OCTOSKIM_DXLOG_H

#include <stdbool.h>

#include "json.h"

enum dx_need {
    NEED_NONE = 0,   ///< worked and confirmed on this band and mode (or no log loaded)
    NEED_UNCONF,     ///< worked on this band and mode, not confirmed (yellow)
    NEED_SLOT,       ///< band and mode both worked, but not together (orange)
    NEED_MODE,       ///< never worked in this mode (orange)
    NEED_BAND,       ///< never worked on this band (orange)
    NEED_NEW,        ///< entity never worked (red)
    NEED_UNKNOWN,    ///< call not in the country file
};

enum dx_mclass { MC_CW = 0, MC_PH = 1, MC_DG = 2 };

/// Band index (0..DX_NBANDS-1) for a frequency in MHz, -1 if none.
int dx_band_of(double mhz);
/// Band name ("20m") for an index, "" if none.
const char *dx_band_name(int b);
/// Mode class for an ADIF/spot mode (CW; SSB/USB/LSB/AM/FM = phone; others digital).
enum dx_mclass dx_mclass_of(const char *mode);
/// Short words for a need: "new", "band", "mode", "slot", "unconf", "", "?".
const char *dx_need_word(enum dx_need n);

struct dxlog_cfg {
    char adif[400];   ///< ADIF log export ("" = none)
    char lotw[400];   ///< LoTW ADIF ("" = none)
    int n1mm_port;    ///< UDP port for N1MM contact broadcasts, 0 = off
};

/// Starts (or reconfigures) the log watcher. dir = settings folder (N1MM contacts are kept in n1mm_contacts.adi there).
void dxlog_start(const char *dir, const struct dxlog_cfg *c);
/// Need for a call on a band and mode. NEED_NONE if no log is loaded.
enum dx_need dxlog_need(const char *call, double mhz, const char *mode);
/// True once a log (or LoTW file, or N1MM contact) has been read.
bool dxlog_loaded(void);
/// "log":{qsos,confirmed,entities_worked,entities_confirmed,adif,lotw,n1mm,status...}
void dxlog_json(struct jbuf *j);
/// Parses ADIF text into the log (tests). Returns records.
long dxlog_add_adif_text(const char *txt, bool lotw);

#endif
