// SPDX-License-Identifier: GPL-3.0-or-later
/// @file sched.h
/// @brief Band-plan scheduler: which saved plan should be running now, by UTC time or sunrise/sunset at the
/// station's grid square.
#ifndef OCTOSKIM_SCHED_H
#define OCTOSKIM_SCHED_H

#include <stdbool.h>
#include <stdint.h>

#include "config.h"

/// Sunrise and sunset (unix seconds, UTC) of the solar day around local noon of the UTC date that contains `day_t`.
/// Returns 0, or -1 if the sun doesn't rise or set that day (polar day/night) or the grid is invalid.
int sun_times(const char *grid, int64_t day_t, int64_t *rise, int64_t *set);

struct sched_state {
    int active;        ///< index into cfg->plans of the band set that should be running now, -1 = none
    int next;          ///< plan of the next change, -1 = none
    int64_t active_t;  ///< when the active entry started
    int64_t next_t;    ///< when the next change happens
    char active_when[24], next_when[24]; ///< the schedule entries' "when" text, e.g. "sunset-60"
    // Time slots with two band sets taking turns (0.37.0)
    int slot_set[2];   ///< the active slot's band sets (plan indexes); [1] = -1 when it has only one
    int swap_min;      ///< minutes per turn, 0 = no swap
    int set;           ///< which of the two runs now (0 or 1)
    int64_t swap_t;    ///< when the turn now running started (= active_t without a swap)
    int64_t swap_next; ///< when the next turn starts, 0 = none
    int slot_index;    ///< position of the active entry in the schedule text, -1 = none
    char amp_band[8];  ///< the active slot's amplifier band ("40"), "" = leave the amp as it is (0.38.0)
};

/// Start of turn k of a slot that began at t0 with turns of `swap_min` minutes: turns line up with even UTC minutes.
int64_t sched_turn_start(int64_t t0, int swap_min, int64_t k);

/// Works out the active and next plan at time `now`. Entries are "when>Set1[|Set2|minutes[|amp band]]".
/// Works out the active and next plan at time `now`. Entries naming a plan that doesn't exist are ignored.
void sched_eval(const struct config *cfg, int64_t now, struct sched_state *st);

/// Index of the plan called `name`, -1 if none.
int sched_find_plan(const struct config *cfg, const char *name);
/// Centre of a 4- or 6-character Maidenhead locator. Returns 0, or -1 if it isn't one.
int grid_latlon(const char *g, double *lat, double *lon);
/// "45.4215, -75.6972", "45.4215 N 75.6972 W" or "45° 25' 17\" N 75° 41' 50\" W" -> degrees (S and W negative).
/// Returns 0, or -1 when it can't be read or is out of range.
int parse_latlon(const char *s, double *lat, double *lon);

#endif // OCTOSKIM_SCHED_H
