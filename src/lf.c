// SPDX-License-Identifier: GPL-3.0-or-later
/// @file lf.c
/// @brief FST4 and FST4W on 630 m and 2200 m: period assemblers, decode worker, reporting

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

#include "prio.h"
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

// ---------- FST4 / FST4W on 630 m and 2200 m (0.26.0) ----------
// A 630/2200 m slice can decode WSPR, FST4W and FST4 from the same audio, each on its own period. FST4 decoding
// is WSJT-X's own Fortran (not reentrant), so one worker thread runs the jobs in turn.

const char *lf_name(const struct lfjob *j, char *out, size_t n) {
    snprintf(out, n, "%s-%d", j->w ? "FST4W" : "FST4", j->period);
    return out;
}

static void on_lf_complete(int64_t slot_start, const float *buf, size_t n, double fill, void *user) {
    struct lfjob *j = user;
    struct channel *c = j->c;
    char ts[16], nm[16];
    const time_t t = (time_t) slot_start;
    strftime(ts, sizeof(ts), "%H:%MZ", gmtime(&t));
    lf_name(j, nm, sizeof(nm));
    if (fill < MIN_FILL) {
        if (slot_start >= j->first_full)
            fprintf(stderr, "[%s] %s %s period not decoded: only %.0f%% of the audio arrived\n", chan_name(c), ts, nm,
                    fill * 100.0);
        return;
    }
    if (atomic_load(&c->dial_changed_at) > slot_start + 1) return; // retuned during the period (its first second is fine)
    pthread_mutex_lock(&g.job_lock);
    if (j->busy || j->ready) {
        pthread_mutex_unlock(&g.job_lock);
        fprintf(stderr, "[%s] %s %s period dropped: previous decode still running\n", chan_name(c), ts, nm);
        return;
    }
    memcpy(j->buf, buf, n * sizeof(float));
    j->n = n;
    j->slot = slot_start;
    j->dial = atomic_load(&c->dial_hz);
    j->ready = true;
    pthread_cond_broadcast(&g.job_cond);
    pthread_mutex_unlock(&g.job_lock);
    fprintf(stderr, "[%s] %s %s period captured (%.1f%%), queued for decode\n", chan_name(c), ts, nm, fill * 100.0);
}

/// "K1ABC FN42 37", "PJ4/K1ABC 37", "<PJ4/K1ABC> FK52UD 37" -> call, grid, dBm (FST4W uses WSPR's messages).
static bool parse_fst4w(const char *msg, struct decode_result *r) {
    char buf[40], *save = NULL, *tok[4];
    int n = 0;
    snprintf(buf, sizeof(buf), "%s", msg);
    for (char *t = strtok_r(buf, " ", &save); t && n < 4; t = strtok_r(NULL, " ", &save)) tok[n++] = t;
    memset(r, 0, sizeof(*r));
    r->power_dbm = INT32_MIN;
    if (n < 2 || n > 3) return false;
    char *call = tok[0];
    size_t len = strlen(call);
    if (len > 2 && call[0] == '<' && call[len - 1] == '>') call[len - 1] = 0, call++;
    if (!strcmp(call, "...")) call = "";
    snprintf(r->callsign, sizeof(r->callsign), "%s", call);
    if (n == 3) snprintf(r->grid, sizeof(r->grid), "%s", tok[1]);
    const char *p = tok[n - 1];
    for (const char *q = p; *q; ++q)
        if (!isdigit((unsigned char) *q)) return false;
    r->power_dbm = atoi(p);
    return true;
}

static bool is_grid4(const char *w) {
    return strlen(w) == 4 && w[0] >= 'A' && w[0] <= 'R' && w[1] >= 'A' && w[1] <= 'R' && isdigit((unsigned char) w[2]) &&
           isdigit((unsigned char) w[3]) && strcmp(w, "RR73") != 0;
}

/// FST4 (QSO) message -> sender, grid, CQ. "CQ K1ABC FN42", "CQ DX K1ABC FN42", "W9XYZ K1ABC -07", "W9XYZ <K1ABC> RR73"
static void parse_fst4(const char *msg, char *call, size_t calln, char *grid, size_t gridn, bool *cq) {
    char buf[40], *save = NULL, *w[6];
    int n = 0;
    snprintf(buf, sizeof(buf), "%s", msg);
    for (char *t = strtok_r(buf, " ", &save); t && n < 6; t = strtok_r(NULL, " ", &save)) w[n++] = t;
    call[0] = grid[0] = 0;
    *cq = n > 0 && !strcmp(w[0], "CQ");
    int i = 1;
    if (*cq && n >= 3) { // "CQ DX K1ABC": a 2-4 letter word without digits is the CQ modifier
        bool mod = strlen(w[1]) <= 4;
        for (const char *q = w[1]; *q; ++q)
            if (!isalpha((unsigned char) *q)) mod = false;
        if (mod && n >= 3) i = 2;
    }
    if (n <= i) return;
    char *c = w[i];
    size_t l = strlen(c);
    if (l > 2 && c[0] == '<' && c[l - 1] == '>') c[l - 1] = 0, c++;
    if (strcmp(c, "...")) snprintf(call, calln, "%s", c);
    if (n > i + 1 && is_grid4(w[i + 1])) snprintf(grid, gridn, "%s", w[i + 1]);
}

static void lf_handle(struct lfjob *j, const struct fst4_result *res, int nres) {
    struct channel *c = j->c;
    char nm[16], hhmm[8], band[8];
    lf_name(j, nm, sizeof(nm));
    const time_t st = (time_t) j->slot;
    strftime(hhmm, sizeof(hhmm), "%H%M", gmtime(&st));
    snprintf(band, sizeof(band), "%s", j->dial < 300000 ? "2200" : "630");
    struct decode_result good[64];
    int ngood = 0;
    for (int i = 0; i < nres; ++i) {
        const struct fst4_result *x = &res[i];
        const double rf = (j->dial + x->audio_hz) / 1e6;
        const bool doubtful = x->msg[0] && x->msg[strlen(x->msg) - 1] == '?'; // a-priori decode WSJT-X marks "?"
        if (j->w) {
            struct decode_result r;
            const bool ok = parse_fst4w(x->msg, &r) && !doubtful;
            r.snr_db = x->snr_db, r.dt_s = x->dt_s, r.audio_freq_hz = x->audio_hz, r.drift_hz = 0;
            const bool reportable = ok && r.callsign[0] && call_plausible(r.callsign);
            printf("%s %c %4d %5.1f %11.6f %-9s %s%s\n", hhmm, c->letter, x->snr_db, x->dt_s, rf, nm, x->msg,
                   reportable ? "" : "  (not reported)");
            struct decode_entry e = {
                .slot = j->slot, .letter = c->letter, .dial_hz = j->dial, .freq_mhz = rf, .snr = x->snr_db,
                .dt = x->dt_s, .drift = 0, .dbm = r.power_dbm, .reported = reportable,
            };
            snprintf(e.call, sizeof(e.call), "%.15s", r.callsign[0] ? r.callsign : "?");
            snprintf(e.grid, sizeof(e.grid), "%s", r.grid);
            snprintf(e.mode, sizeof(e.mode), "%s", nm);
            state_add_decode(&e);
            if (!reportable) continue;
            if (ngood < 64) good[ngood++] = r;
            const struct spot sp = {
                .rx_freq_mhz = rf, .callsign = r.callsign, .grid = r.grid, .power_dbm = r.power_dbm,
                .snr_db = r.snr_db, .mode = "FST4W", .timestamp = j->slot, .lifetime_s = SPOT_LIFETIME_S,
            };
            post_spot(&sp);
            char pw[16] = "";
            if (r.power_dbm != INT32_MIN) snprintf(pw, sizeof(pw), "%ddBm", r.power_dbm);
            spotlist_add(SL_WSPR, r.callsign, rf, "FST4W", r.snr_db, NULL, pw, r.grid, j->slot);
        } else {
            char call[16], grid[8];
            bool cq;
            parse_fst4(x->msg, call, sizeof(call), grid, sizeof(grid), &cq);
            if (doubtful) call[0] = grid[0] = 0;
            const struct ftx_decode d = {
                .band = band, .mode = "FST4", .slot = j->slot, .freq_mhz = rf, .audio_hz = (int) lround(x->audio_hz),
                .snr_db = x->snr_db, .dt_s = x->dt_s, .text = x->msg, .call = call, .grid = grid, .cq = cq,
            };
            on_ftx_decode(&d, NULL); // FT8/FT4 page, panadapter spot, PSKReporter
        }
    }
    fflush(stdout);
    if (j->w && g.run_cfg.upload) {
        const int mode = j->period / 60 == 2 ? 3 : j->period / 60; // WSJT-X: 3 = FST4W-120 (2 is WSPR), 5, 15, 30
        wsprnet_report_mode(j->slot, j->dial, good, ngood, mode);
    }
    fprintf(stderr, "[%s] %d %s decode(s) at %.6f MHz\n", chan_name(c), nres, nm, j->dial / 1e6);
}

void *fst4_main(void *arg) {
    decoder_thread_priority();
    (void) arg;
    static struct fst4_result res[100];
    pthread_mutex_lock(&g.job_lock);
    while (atomic_load(&g.running)) {
        struct lfjob *j = NULL;
        const int nch = atomic_load(&g.nch);
        for (int i = 0; i < nch && !j; ++i)
            for (int k = 0; k < 2 && !j; ++k)
                if (g.ch[i].lf[k].ready) j = &g.ch[i].lf[k];
        if (!j) {
            pthread_cond_wait(&g.job_cond, &g.job_lock);
            continue;
        }
        j->ready = false;
        j->busy = true;
        pthread_mutex_unlock(&g.job_lock);
        char nm[16];
        save_slot_audio(j->dial, j->slot, j->buf, j->n, lf_name(j, nm, sizeof(nm)), j->period);
        const int nres = j->dial > 0 ? fst4_decode(j->buf, j->n, j->period, j->w, j->slot, res, 100) : 0;
        lf_handle(j, res, nres < 0 ? 0 : nres);
        pthread_mutex_lock(&g.job_lock);
        j->busy = false;
    }
    pthread_mutex_unlock(&g.job_lock);
    return NULL;
}

/// Sets up FST4 / FST4W on a WSPR slice at 630 or 2200 m from the lf630 / lf2200 settings. Returns false if out of
/// memory. Logs what the slice decodes.
bool lf_setup(struct channel *c, int64_t dial_hz) {
    const double mhz = dial_hz / 1e6;
    const char *v = NULL, *band = NULL;
    if (mhz > 0.40 && mhz < 0.50) v = g.run_cfg.lf630, band = "630m";
    else if (mhz > 0.13 && mhz < 0.14) v = g.run_cfg.lf2200, band = "2200m";
    if (!v) return true;
    bool w;
    int f4, f4w;
    if (config_lf_parse(v, &w, &f4, &f4w) != 0) return true;
    if (!fst4_available()) f4 = f4w = 0, w = true;
    if (!w && !f4 && !f4w) w = true; // nothing ticked but the slice is open: WSPR, as before 0.26
    c->no_wspr = !w;
    const int per[2] = {f4, f4w};
    char what[64] = "";
    if (w) strcat(what, "WSPR");
    for (int k = 0; k < 2; ++k) {
        struct lfjob *j = &c->lf[k];
        memset(j, 0, sizeof(*j));
        j->c = c;
        j->w = k == 1;
        if (!per[k]) continue;
        j->period = per[k];
        // the whole period, less 0.25 s so the decode starts as the period ends (WSJT-X reads the full period)
        if (slot_assembler_init_period(&j->sa, per[k], per[k] - 0.25, 0.0, on_lf_complete, j) != 0 ||
            !(j->buf = calloc(j->sa.capture_n, sizeof(float)))) {
            slot_assembler_free(&j->sa);
            j->period = 0;
            return false;
        }
        j->first_full = ((int64_t) time(NULL) / per[k] + 1) * per[k];
        char nm[16];
        snprintf(what + strlen(what), sizeof(what) - strlen(what), "%s%s", what[0] ? ", " : "", lf_name(j, nm, sizeof(nm)));
    }
    fprintf(stderr, "[slice %c] %s (%.4f MHz): decoding %s\n", c->letter, band, mhz, what[0] ? what : "nothing");
    return true;
}

void lf_free(struct channel *c) {
    for (int k = 0; k < 2; ++k) {
        if (c->lf[k].period) slot_assembler_free(&c->lf[k].sa);
        free(c->lf[k].buf);
        memset(&c->lf[k], 0, sizeof(c->lf[k]));
    }
    c->no_wspr = false;
}

