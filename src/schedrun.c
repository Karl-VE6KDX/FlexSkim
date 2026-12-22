// SPDX-License-Identifier: GPL-3.0-or-later
/// @file schedrun.c
/// @brief Band-plan scheduler thread: switches plans at even minutes

#include <getopt.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#ifndef OCTOSKIM_VERSION
#define OCTOSKIM_VERSION "dev"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/timex.h>
#endif
#include <time.h>
#include <unistd.h>

#include "config.h"
#ifdef HAVE_CW
#include "cw.h"
#include "ftx.h"
#include "outfeed.h"
#include "sched.h"
#endif
#include "decoder.h"
#include "decoder_fst4.h"
#include "flex_api.h"
#include "httpd.h"
#include "iq.h"
#include "scp.h"
#include "json.h"
#include "platform.h"
#include "radio_status.h"
#include "discovery.h"
#include "resample.h"
#include "wf.h"
#include "logring.h"
#include "ring_buffer.h"
#include "slot_timer.h"
#include "spots.h"
#include "spotlist.h"
#include "cluster.h"
#include "dxcc.h"
#include "dxlog.h"
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include "state.h"
#include "vita49.h"
#include "web_assets.h"
#include "wsprnet.h"

#include "app.h"


// ---------- band-plan scheduler ----------
// Once the active plan by the schedule differs from the one applied last, switch to it just after an even UTC minute
// (a WSPR slot has just ended, so at most the slot then starting is lost) or straight away while stopped.
pthread_t sched_thr;

/// Copies plan p into a copy of cfg as the slices to open. Returns the new config.
struct config config_with_plan(const struct config *cfg, const struct plan *p) {
    struct config c = *cfg;
    c.manage_slices = true;
    c.nfreqs = p->nfreqs;
    memcpy(c.freqs, p->freqs, sizeof(c.freqs));
    c.nants = p->nants;
    memcpy(c.ants, p->ants, sizeof(c.ants));
    snprintf(c.cw_bands, sizeof(c.cw_bands), "%s", p->cw_bands);
    if (p->iq_rate) c.iq_rate = p->iq_rate;
    if (p->has_lf) {
        snprintf(c.lf630, sizeof(c.lf630), "%s", p->lf630);
        snprintf(c.lf2200, sizeof(c.lf2200), "%s", p->lf2200);
    }
    snprintf(c.sched_plan, sizeof(c.sched_plan), "%s", p->name);
    return c;
}

void *sched_main(void *arg) {
    (void) arg;
    while (!atomic_load(&g.quit)) {
        sleep_ms(2000);
        pthread_mutex_lock(&g.cfg_lock);
        const struct config cur = g.cfg;
        pthread_mutex_unlock(&g.cfg_lock);
        if (!cur.sched_on || !cur.manage_slices || !cur.sched[0] || !config_module_on(&cur, "sched")) continue;
        const int64_t now = (int64_t) time(NULL);
        struct sched_state st;
        sched_eval(&cur, now, &st);
        if (st.active < 0 || !strcmp(cur.plans[st.active].name, cur.sched_plan)) continue;
        const bool running = atomic_load(&g.want_run);
        if (running && !(now % 120 >= 2 && now % 120 < 40)) continue; // wait for the start of an even minute
        const struct config c = config_with_plan(&cur, &cur.plans[st.active]);
        fprintf(stderr, "[sched] %s (%s): switching to plan \"%s\" (%d slice%s%s%s)\n", st.active_when,
                st.active_when[0] == 's' ? "by the sun at your grid" : "UTC", c.sched_plan, c.nfreqs,
                c.nfreqs == 1 ? "" : "s", c.cw_bands[0] ? ", CW " : "", c.cw_bands);
        config_save(&c, g.cfg_path);
        apply_settings(&c);
    }
    return NULL;
}

/// "sched":{...} for /api/state: on, plan in use, next change.
void sched_state_json(char *out, size_t len) {
    pthread_mutex_lock(&g.cfg_lock);
    const struct config cur = g.cfg;
    pthread_mutex_unlock(&g.cfg_lock);
    struct sched_state st;
    const int64_t now = (int64_t) time(NULL);
    sched_eval(&cur, now, &st);
    int64_t rise = 0, set = 0;
    sun_times(cur.grid, now, &rise, &set);
    char plan[48], next[48];
    snprintf(plan, sizeof(plan), "%s", cur.sched_plan);
    snprintf(next, sizeof(next), "%s", st.next >= 0 ? cur.plans[st.next].name : "");
    for (char *q = plan; *q; ++q) if (*q == '"' || *q == '\\') *q = '?';
    for (char *q = next; *q; ++q) if (*q == '"' || *q == '\\') *q = '?';
    snprintf(out, len,
             "\"sched\":{\"on\":%s,\"plan\":\"%s\",\"due\":\"%s\",\"next\":\"%s\",\"next_t\":%lld,\"next_when\":\"%s\","
             "\"sunrise\":%lld,\"sunset\":%lld}",
             cur.sched_on && cur.manage_slices ? "true" : "false", plan,
             st.active >= 0 ? cur.plans[st.active].name : "", next, (long long) st.next_t, st.next_when,
             (long long) rise, (long long) set);
}


