// SPDX-License-Identifier: GPL-3.0-or-later
#include "sched.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double dms(const double *n, int k, bool neg) {
    double v = fabs(n[0]) + (k > 1 ? n[1] / 60 : 0) + (k > 2 ? n[2] / 3600 : 0);
    return neg || n[0] < 0 ? -v : v;
}
int parse_latlon(const char *s, double *lat, double *lon) {
    double out[2], n[6];
    int no = 0, nn = 0, start = 0; // start: index in n where the current coordinate's numbers begin
    bool letters = false;
    for (const char *p = s; p && *p && no < 2;) {
        const char ch = (char) toupper((unsigned char) *p);
        if (isdigit((unsigned char) *p) || ((*p == '-' || *p == '.') && (isdigit((unsigned char) p[1]) || p[1] == '.'))) {
            char *e;
            const double v = strtod(p, &e);
            if (e == p) return -1;
            if (nn >= 6) return -1;
            n[nn++] = v;
            p = e;
            continue;
        }
        if (ch == 'N' || ch == 'S' || ch == 'E' || ch == 'W') {
            if (nn == start || nn - start > 3) return -1;
            if ((no == 0) != (ch == 'N' || ch == 'S')) return -1; // latitude first
            out[no++] = dms(n + start, nn - start, ch == 'S' || ch == 'W');
            start = nn, letters = true;
        } else if ((ch == ',' || ch == ';') && nn > start) {
            if (nn - start > 3) return -1;
            out[no++] = dms(n + start, nn - start, false);
            start = nn;
        }
        ++p;
    }
    if (no < 2 && nn > start) {
        const int k = nn - start;
        if (no == 1 && k <= 3) out[no++] = dms(n + start, k, false);
        else if (no == 0 && !letters && (k == 2 || k == 4 || k == 6)) {
            out[0] = dms(n + start, k / 2, false), out[1] = dms(n + start + k / 2, k / 2, false), no = 2;
        }
    }
    if (no != 2 || !(out[0] >= -90 && out[0] <= 90 && out[1] >= -180 && out[1] <= 180)) return -1;
    *lat = out[0], *lon = out[1];
    return 0;
}

int grid_latlon(const char *g, double *lat, double *lon) {
    if (!g || strlen(g) < 4) return -1;
    const int a = toupper((unsigned char) g[0]) - 'A', b = toupper((unsigned char) g[1]) - 'A';
    const int c = g[2] - '0', d = g[3] - '0';
    if (a < 0 || a > 17 || b < 0 || b > 17 || c < 0 || c > 9 || d < 0 || d > 9) return -1;
    *lon = -180.0 + a * 20 + c * 2 + 1.0;
    *lat = -90.0 + b * 10 + d * 1 + 0.5;
    if (strlen(g) >= 6) {
        const int e = tolower((unsigned char) g[4]) - 'a', f = tolower((unsigned char) g[5]) - 'a';
        if (e >= 0 && e < 24 && f >= 0 && f < 24) {
            *lon = -180.0 + a * 20 + c * 2 + e * (2.0 / 24) + 1.0 / 24;
            *lat = -90.0 + b * 10 + d * 1 + f * (1.0 / 24) + 0.5 / 24;
        }
    }
    return 0;
}

/// Sun's declination (rad) and equation of time (minutes) at unix time t (NOAA's fractional-year formulas,
/// good to a minute or two).
static void sun_pos(int64_t t, double *decl, double *eqtime) {
    const double days = (double) t / 86400.0;                   // days since 1970-01-01
    const double jd = days + 2440587.5, jc = (jd - 2451545.0) / 36525.0;
    const double l0 = fmod(280.46646 + jc * (36000.76983 + jc * 0.0003032), 360.0);
    const double m = 357.52911 + jc * (35999.05029 - 0.0001537 * jc);
    const double e = 0.016708634 - jc * (0.000042037 + 0.0000001267 * jc);
    const double mr = m * M_PI / 180;
    const double ctr = sin(mr) * (1.914602 - jc * (0.004817 + 0.000014 * jc)) + sin(2 * mr) * (0.019993 - 0.000101 * jc) +
                       sin(3 * mr) * 0.000289;
    const double tl = l0 + ctr;
    const double om = 125.04 - 1934.136 * jc;
    const double lam = tl - 0.00569 - 0.00478 * sin(om * M_PI / 180);
    const double eps0 = 23 + (26 + (21.448 - jc * (46.815 + jc * (0.00059 - jc * 0.001813))) / 60) / 60;
    const double eps = eps0 + 0.00256 * cos(om * M_PI / 180);
    *decl = asin(sin(eps * M_PI / 180) * sin(lam * M_PI / 180));
    const double y = tan(eps * M_PI / 360) * tan(eps * M_PI / 360);
    const double l0r = l0 * M_PI / 180;
    const double eq = y * sin(2 * l0r) - 2 * e * sin(mr) + 4 * e * y * sin(mr) * cos(2 * l0r) -
                      0.5 * y * y * sin(4 * l0r) - 1.25 * e * e * sin(2 * mr);
    *eqtime = 4 * eq * 180 / M_PI;
}

int sun_times(const char *grid, int64_t day_t, int64_t *rise, int64_t *set) {
    double lat, lon;
    if (grid_latlon(grid, &lat, &lon)) return -1;
    const int64_t midnight = day_t - ((day_t % 86400) + 86400) % 86400;
    // Local solar noon of that date, then the hour angle of the sun at -0.833 deg (refraction + the sun's radius).
    int64_t noon = midnight + 43200 - (int64_t) (lon * 240.0);
    double decl, eqt;
    for (int it = 0; it < 2; ++it) { // refine noon with the equation of time at noon
        sun_pos(noon, &decl, &eqt);
        noon = midnight + 43200 - (int64_t) (lon * 240.0) - (int64_t) (eqt * 60.0);
    }
    const double latr = lat * M_PI / 180;
    const double cosha = (cos(90.833 * M_PI / 180) - sin(latr) * sin(decl)) / (cos(latr) * cos(decl));
    if (cosha <= -1.0 || cosha >= 1.0) return -1;
    const double ha_s = acos(cosha) * 180 / M_PI * 240.0; // degrees -> seconds of time
    *rise = noon - (int64_t) ha_s;
    *set = noon + (int64_t) ha_s;
    return 0;
}

int sched_find_plan(const struct config *cfg, const char *name) {
    for (int i = 0; i < cfg->nplans; ++i)
        if (cfg->plans[i].name[0] && !strcmp(cfg->plans[i].name, name)) return i;
    return -1;
}

/// Time of schedule entry `when` on the UTC date containing day_t; -1 if it doesn't happen that day.
static int64_t entry_time(const char *when, const char *grid, int64_t day_t) {
    const int64_t midnight = day_t - ((day_t % 86400) + 86400) % 86400;
    int hh, mm;
    if (sscanf(when, "%d:%d", &hh, &mm) == 2) return midnight + hh * 3600 + mm * 60;
    const bool sr = !strncmp(when, "sunrise", 7), ss = !strncmp(when, "sunset", 6);
    if (!sr && !ss) return -1;
    int off = 0;
    const char *rest = when + (sr ? 7 : 6);
    if (*rest == '+' || *rest == '-') off = atoi(rest + 1) * (*rest == '-' ? -1 : 1);
    int64_t r, s;
    if (sun_times(grid, day_t, &r, &s)) return -1;
    return (sr ? r : s) + off * 60;
}

int64_t sched_turn_start(int64_t t0, int swap_min, int64_t k) {
    const int64_t even = (t0 + 119) / 120 * 120; // first even minute at or after the slot's start
    return k == 0 ? t0 : even + k * (int64_t) swap_min * 60;
}

void sched_eval(const struct config *cfg, int64_t now, struct sched_state *st) {
    memset(st, 0, sizeof(*st));
    st->active = st->next = -1;
    st->slot_set[0] = st->slot_set[1] = -1;
    st->slot_index = -1;
    int64_t best_past = INT64_MIN, best_next = INT64_MAX;
    char tmp[sizeof(cfg->sched)];
    snprintf(tmp, sizeof(tmp), "%s", cfg->sched);
    int idx = -1;
    for (char *save = NULL, *e = strtok_r(tmp, ",", &save); e; e = strtok_r(NULL, ",", &save)) {
        ++idx;
        char *gt = strchr(e, '>');
        if (!gt || *e == '!') continue; // "!" = the time slot is switched off: the slot before it carries on
        *gt = '\0';
        char *p1 = gt + 1, *p2 = strchr(p1, '|'), *mins = NULL, *amp = NULL;
        if (p2) {
            *p2++ = '\0';
            mins = strchr(p2, '|');
            if (mins) *mins++ = '\0';
            if (mins && (amp = strchr(mins, '|')) != NULL) *amp++ = '\0';
        }
        const int p = sched_find_plan(cfg, p1);
        if (p < 0) continue;
        const int q = p2 && mins ? sched_find_plan(cfg, p2) : -1;
        const int sm = q >= 0 ? atoi(mins) : 0;
        for (int d = -2; d <= 2; ++d) { // events from the days around today (sunset can fall on the next UTC date)
            const int64_t t = entry_time(e, cfg->grid, now + d * 86400);
            if (t < 0) continue;
            if (t <= now && t > best_past) {
                best_past = t, st->active = p, st->active_t = t;
                st->slot_set[0] = p, st->slot_set[1] = q, st->swap_min = q >= 0 ? sm : 0, st->slot_index = idx;
                snprintf(st->amp_band, sizeof(st->amp_band), "%s", amp ? amp : "");
                snprintf(st->active_when, sizeof(st->active_when), "%s", e);
            }
            if (t > now && t < best_next) best_next = t, st->next = p, st->next_t = t,
                                          snprintf(st->next_when, sizeof(st->next_when), "%s", e);
        }
    }
    st->swap_t = st->active_t;
    if (st->active >= 0 && st->swap_min > 0) {
        // Turn k runs from sched_turn_start(k) to sched_turn_start(k+1); turn 0 is set 1 from the slot's own start.
        int64_t k = 0;
        if (now >= sched_turn_start(st->active_t, st->swap_min, 1)) {
            const int64_t even = (st->active_t + 119) / 120 * 120;
            k = (now - even) / ((int64_t) st->swap_min * 60);
            if (k < 1) k = 1;
        }
        st->set = (int) (k % 2);
        st->active = st->slot_set[st->set];
        st->swap_t = sched_turn_start(st->active_t, st->swap_min, k);
        const int64_t nx = sched_turn_start(st->active_t, st->swap_min, k + 1);
        st->swap_next = st->next >= 0 && nx >= st->next_t ? 0 : nx;
    }
}
