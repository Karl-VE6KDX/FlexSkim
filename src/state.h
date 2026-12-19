// SPDX-License-Identifier: GPL-3.0-or-later
/// @file state.h
/// @brief What the GUI shows: run state, per-slice status and a history of decodes. Thread-safe.
///
/// The skimmer threads write here; the web server reads it and renders JSON. A future Qt front end would read the
/// same JSON API, so nothing here depends on how it is displayed.
#ifndef OCTOSKIM_STATE_H
#define OCTOSKIM_STATE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STATE_MAX_SLICES 12
#define STATE_HISTORY 20000

enum run_state { RS_STOPPED, RS_CONNECTING, RS_RUNNING, RS_RECONNECTING, RS_ERROR };

struct slice_status {
    bool active;
    char letter;
    int dax;
    int64_t dial_hz;
    char ant[16];          ///< Receive antenna (rxant)
    char mode[8];          ///< What OctoSkim decodes on it: WSPR, FT8 or FT4
    char src[16];          ///< "" = a slice; "IQ 20m" = WSPR taken from that band's IQ stream
    uint64_t packets;
    int64_t last_packet;   ///< UNIX seconds
    int64_t last_slot;     ///< Start of the last decoded slot
    int last_decodes;
    double last_fill;
};

struct decode_entry {
    uint64_t id;
    int64_t slot;          ///< UNIX seconds of the slot start
    char letter;
    int64_t dial_hz;
    double freq_mhz;
    int snr;
    double dt;
    int drift;
    char call[16];
    char grid[8];
    int dbm;               ///< INT32_MIN if none
    bool reported;         ///< Spotted / uploaded (false for unresolved hashed calls)
    char mode[12];         ///< "" = WSPR, else e.g. "FST4W-120"
};

void state_init(void);
void state_set_run(enum run_state rs, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void state_set_radio(const char *version, const char *station);
void state_clear_slices(void);
void state_slice_update(int i, char letter, int dax, int64_t dial_hz);
void state_slice_packet(int i, uint64_t total);
void state_slice_ant(int i, const char *ant);
void state_slice_mode(int i, const char *mode);
void state_slice_src(int i, const char *src);
void state_slice_slot(int i, int64_t slot, int decodes, double fill);
void state_add_decode(const struct decode_entry *e);
void state_clear_history(void);

/// JSON renderers for the web API. Return bytes written or -1 if the buffer was too small.
int state_json(char *out, size_t len, const char *extra_json_fields);
int state_decodes_json(char *out, size_t len, uint64_t since_id, int limit);
/// CSV of the whole history into a malloc'd buffer (caller frees). *n gets the length.
char *state_decodes_csv(size_t *n);

#endif // OCTOSKIM_STATE_H
