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

/// Does the running config want different bands than c (frequencies, antennas, CW bands, IQ width, 630/2200 m modes)?
static bool plan_differs(const struct config *a, const struct config *b) {
    if (a->nfreqs != b->nfreqs || strcmp(a->cw_bands, b->cw_bands) || a->iq_rate != b->iq_rate || strcmp(a->lf630, b->lf630) ||
        strcmp(a->lf2200, b->lf2200))
        return true;
    // the same frequency and antenna pairs in any order (the page writes them in band order)
    bool used[MAX_FREQS] = {0};
    for (int i = 0; i < a->nfreqs; ++i) {
        const char *x = i < a->nants ? a->ants[i] : "";
        int k = 0;
        for (; k < b->nfreqs; ++k)
            if (!used[k] && fabs(a->freqs[i] - b->freqs[k]) < 0.000001 && !strcmp(x, k < b->nants ? b->ants[k] : "")) break;
        if (k == b->nfreqs) return true;
        used[k] = true;
    }
    return false;
}
static struct plan last_edit; ///< the last edit of the set on the air that was put on the radio

void *sched_main(void *arg) {
    (void) arg;
    bool woke = false; // just woke for a turn: evaluate at once
    while (!atomic_load(&g.quit)) {
        if (!woke) sleep_ms(2000);
        woke = false;
        pthread_mutex_lock(&g.cfg_lock);
        const struct config cur = g.cfg;
        pthread_mutex_unlock(&g.cfg_lock);
        if (!cur.sched_on || !cur.manage_slices || !cur.sched[0] || !config_module_on(&cur, "sched")) continue;
        int64_t now = (int64_t) time(NULL);
        struct sched_state st;
        sched_eval(&cur, now, &st);
        // A turn between a slot's two band sets is due within the next poll: wake just after its even minute, so the
        // bands that change are retuned before the first WSPR transmission of the slot starts (1 s in).
        if (st.swap_min > 0 && st.swap_next > now && st.swap_next - now <= 2) {
            const double wait = (double) st.swap_next + 0.15 - now_s();
            if (wait > 0) sleep_ms((int) (wait * 1000));
            woke = true;
            continue;
        }
        if (st.active < 0) continue;
        // The slot's amplifier band (Amplifier module, 0.38.0): the set's slice on that band carries the band data.
        double want_amp = cur.amp_mhz;
        if (st.amp_band[0] && config_module_on(&cur, "amp")) {
            const struct plan *ap = &cur.plans[st.active];
            for (int i = 0; i < ap->nfreqs; ++i) {
                const char *b = iq_band_of(ap->freqs[i]);
                if (b && !strcmp(b, st.amp_band)) {
                    want_amp = ap->freqs[i];
                    break;
                }
            }
        }
        // The band set on the air was edited on the Schedule page (0.37.0): put the edit on the radio at the next even
        // minute, the same way as a turn. Each edit is applied once, so a value the settings file writes back a little
        // differently can't make it apply again and again.
        bool edited = false;
        if (!strcmp(cur.plans[st.active].name, cur.sched_plan)) {
            const struct plan *ap = &cur.plans[st.active];
            const struct config want = config_with_plan(&cur, ap);
            const bool amp_only = fabs(want_amp - cur.amp_mhz) > 0.000001;
            if ((!plan_differs(&cur, &want) || !memcmp(&last_edit, ap, sizeof(*ap))) && !amp_only) continue;
            edited = true;
        }
        const bool running = atomic_load(&g.want_run);
        const int other_set = st.slot_set[1 - st.set];
        const bool is_turn = st.swap_min > 0 && other_set >= 0 && !strcmp(cur.plans[other_set].name, cur.sched_plan);
        if (running && !(now % 120 >= (is_turn || edited ? 0 : 2) && now % 120 < 40)) continue; // wait for the start of an even minute
        if (edited) last_edit = cur.plans[st.active];
        struct config c = config_with_plan(&cur, &cur.plans[st.active]);
        c.amp_mhz = want_amp;
        // The other band set of the same time slot (0.37.0): retune only what changes, in place.
        const int other = st.slot_set[1 - st.set];
        const bool turn = edited || (st.swap_min > 0 && other >= 0 && !strcmp(cur.plans[other].name, cur.sched_plan));
        if (edited)
            fprintf(stderr, "[sched] band set \"%s\" was edited: putting the change on the radio (%d slice%s%s%s)\n",
                    c.sched_plan, c.nfreqs, c.nfreqs == 1 ? "" : "s", c.cw_bands[0] ? ", CW " : "", c.cw_bands);
        else if (turn)
            fprintf(stderr, "[sched] %s: set %d of the slot, \"%s\" (%d slice%s%s%s; turns every %d min)\n", st.active_when,
                    st.set + 1, c.sched_plan, c.nfreqs, c.nfreqs == 1 ? "" : "s", c.cw_bands[0] ? ", CW " : "", c.cw_bands,
                    st.swap_min);
        else
            fprintf(stderr, "[sched] %s (%s): switching to plan \"%s\" (%d slice%s%s%s)\n", st.active_when,
                    st.active_when[0] == 's' ? "by the sun at your grid" : "UTC", c.sched_plan, c.nfreqs,
                    c.nfreqs == 1 ? "" : "s", c.cw_bands[0] ? ", CW " : "", c.cw_bands);
        config_save(&c, g.cfg_path);
        if (turn && atomic_load(&g.running) && !atomic_load(&g.swap_req)) {
            pthread_mutex_lock(&g.cfg_lock);
            g.cfg = c;
            g.swap_cfg = config_effective(&c);
            pthread_mutex_unlock(&g.cfg_lock);
            atomic_store(&g.swap_req, true); // the session retunes what changed (session.c swap_in_place)
        } else apply_settings(&c);
    }
    return NULL;
}

static void json_name(char *out, size_t n, const char *in) {
    snprintf(out, n, "%s", in);
    for (char *q = out; *q; ++q) if (*q == '"' || *q == '\\') *q = '?';
}

/// "sched":{...} for /api/state: on, plan in use, next change, and the slot's band sets and turns.
void sched_state_json(char *out, size_t len) {
    pthread_mutex_lock(&g.cfg_lock);
    const struct config cur = g.cfg;
    pthread_mutex_unlock(&g.cfg_lock);
    struct sched_state st;
    const int64_t now = (int64_t) time(NULL);
    sched_eval(&cur, now, &st);
    int64_t rise = 0, set = 0;
    sun_times(cur.grid, now, &rise, &set);
    char plan[48], next[48], due[48], s1[48], s2[48];
    json_name(plan, sizeof(plan), cur.sched_plan);
    json_name(next, sizeof(next), st.next >= 0 ? cur.plans[st.next].name : "");
    json_name(due, sizeof(due), st.active >= 0 ? cur.plans[st.active].name : "");
    json_name(s1, sizeof(s1), st.slot_set[0] >= 0 ? cur.plans[st.slot_set[0]].name : "");
    json_name(s2, sizeof(s2), st.slot_set[1] >= 0 ? cur.plans[st.slot_set[1]].name : "");
    snprintf(out, len,
             "\"sched\":{\"on\":%s,\"plan\":\"%s\",\"due\":\"%s\",\"next\":\"%s\",\"next_t\":%lld,\"next_when\":\"%s\","
             "\"sunrise\":%lld,\"sunset\":%lld,\"slot\":%d,\"slot_sets\":[\"%s\",\"%s\"],\"set\":%d,\"swap_min\":%d,"
             "\"swap_t\":%lld,\"swap_next\":%lld,\"swaps\":%llu,\"swap_fallbacks\":%llu}",
             cur.sched_on && cur.manage_slices ? "true" : "false", plan, due, next, (long long) st.next_t, st.next_when,
             (long long) rise, (long long) set, st.slot_index, s1, s2, st.set, st.swap_min, (long long) st.swap_t,
             (long long) st.swap_next, (unsigned long long) atomic_load(&g.swaps_done),
             (unsigned long long) atomic_load(&g.swaps_restarted));
}
