// SPDX-License-Identifier: GPL-3.0-or-later
#include "state.h"

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "json.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static enum run_state run;
static char run_msg[256];
static char radio_version[32], radio_station[64];
static struct slice_status slices[STATE_MAX_SLICES];
static struct decode_entry *hist; // ring
static size_t hist_head, hist_count;
static uint64_t next_id = 1;
static int64_t started_at;

void state_init(void) {
    hist = calloc(STATE_HISTORY, sizeof(*hist));
    started_at = (int64_t) time(NULL);
}

void state_set_run(enum run_state rs, const char *fmt, ...) {
    char m[sizeof(run_msg)];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(m, sizeof(m), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&lock);
    const bool changed = rs != run || strcmp(m, run_msg) != 0;
    run = rs;
    memcpy(run_msg, m, sizeof(run_msg));
    pthread_mutex_unlock(&lock);
    if (changed) fprintf(stderr, "[state] %s\n", m); // what the web page's message bar shows, also in the log
}

void state_set_radio(const char *version, const char *station) {
    pthread_mutex_lock(&lock);
    snprintf(radio_version, sizeof(radio_version), "%s", version ? version : "");
    snprintf(radio_station, sizeof(radio_station), "%s", station ? station : "");
    pthread_mutex_unlock(&lock);
}

void state_clear_slices(void) {
    pthread_mutex_lock(&lock);
    memset(slices, 0, sizeof(slices));
    pthread_mutex_unlock(&lock);
}

void state_slice_ant(int i, const char *ant) {
    if (i < 0 || i >= STATE_MAX_SLICES || !ant) return;
    pthread_mutex_lock(&lock);
    snprintf(slices[i].ant, sizeof(slices[i].ant), "%s", ant);
    pthread_mutex_unlock(&lock);
}

void state_slice_mode(int i, const char *mode) {
    if (i < 0 || i >= STATE_MAX_SLICES || !mode) return;
    pthread_mutex_lock(&lock);
    snprintf(slices[i].mode, sizeof(slices[i].mode), "%s", mode);
    pthread_mutex_unlock(&lock);
}

void state_slice_src(int i, const char *src) {
    if (i < 0 || i >= STATE_MAX_SLICES || !src) return;
    pthread_mutex_lock(&lock);
    snprintf(slices[i].src, sizeof(slices[i].src), "%s", src);
    pthread_mutex_unlock(&lock);
}

void state_slice_update(int i, char letter, int dax, int64_t dial_hz) {
    if (i < 0 || i >= STATE_MAX_SLICES) return;
    pthread_mutex_lock(&lock);
    slices[i].active = true;
    if (letter) slices[i].letter = letter;
    if (dax >= 0) slices[i].dax = dax;
    if (dial_hz > 0 && dial_hz != slices[i].dial_hz) { // a new frequency starts its own watch
        slices[i].dial_hz = dial_hz;
        memset(slices[i].qb_id, 0, sizeof(slices[i].qb_id));
        slices[i].last_hit = 0;
        slices[i].quiet_logged = false;
    }
    pthread_mutex_unlock(&lock);
}

void state_slice_packet(int i, uint64_t total) {
    if (i < 0 || i >= STATE_MAX_SLICES) return;
    const int64_t now = (int64_t) time(NULL);
    pthread_mutex_lock(&lock);
    slices[i].packets = total;
    slices[i].last_packet = now;
    pthread_mutex_unlock(&lock);
}

void state_slice_slot(int i, int64_t slot, int decodes, double fill) {
    if (i < 0 || i >= STATE_MAX_SLICES) return;
    pthread_mutex_lock(&lock);
    slices[i].last_slot = slot;
    if (decodes >= 0) { // negative = leave as is
        struct slice_status *s = &slices[i];
        s->last_decodes = decodes;
        const int64_t id = slot / 600;
        const int q = (int) (id % QUIET_BUCKETS);
        if (s->qb_id[q] != id) {
            s->qb_id[q] = id;
            s->qb_dec[q] = s->qb_slots[q] = 0;
        }
        s->qb_dec[q] += decodes;
        s->qb_slots[q]++;
        if (decodes > 0) {
            if (s->quiet_logged)
                fprintf(stderr, "[watch] %.4f MHz %s: decoding again\n", s->dial_hz / 1e6, s->mode);
            s->last_hit = slot;
            s->quiet_logged = false;
        } else if (!s->quiet_logged) {
            int before = 0;
            const int m = state_quiet_min(s, slot + 120, &before);
            if (m) {
                s->quiet_logged = true;
                fprintf(stderr, "[watch] %.4f MHz %s%s%s: no decodes for %d min, after %d in the hour before. Check its "
                                "antenna, preamp and amplifier band (or the band has closed)\n",
                        s->dial_hz / 1e6, s->mode, s->src[0] ? " from " : "", s->src, m, before);
            }
        }
    }
    if (fill >= 0) slices[i].last_fill = fill;
    pthread_mutex_unlock(&lock);
}

bool state_slice_get(int i, struct slice_status *out) {
    if (i < 0 || i >= STATE_MAX_SLICES) return false;
    pthread_mutex_lock(&lock);
    *out = slices[i];
    pthread_mutex_unlock(&lock);
    return out->active;
}

int state_quiet_min(const struct slice_status *s, int64_t now, int *before) {
    *before = 0;
    if (!s->last_hit || now - s->last_hit < 3600) return 0;
    const int64_t cur = now / 600;
    int heard = 0, nb = 0;
    for (int64_t id = cur - 11; id <= cur; ++id) {
        const int q = (int) (id % QUIET_BUCKETS);
        if (s->qb_id[q] != id) continue;
        if (id >= cur - 5) {
            if (s->qb_dec[q]) return 0;
            if (s->qb_slots[q]) heard++;
        } else nb += s->qb_dec[q];
    }
    // Skimmed through most of the last hour (not stopped or retuned), and it was decoding well before that.
    if (heard < 5 || nb < QUIET_BEFORE_MIN) return 0;
    *before = nb;
    return (int) ((now - s->last_hit) / 60);
}

void state_add_decode(const struct decode_entry *e) {
    if (!hist) return;
    pthread_mutex_lock(&lock);
    struct decode_entry *d = &hist[(hist_head + hist_count) % STATE_HISTORY];
    if (hist_count == STATE_HISTORY) hist_head = (hist_head + 1) % STATE_HISTORY;
    else hist_count++;
    *d = *e;
    d->id = next_id++;
    pthread_mutex_unlock(&lock);
}

void state_clear_history(void) {
    pthread_mutex_lock(&lock);
    hist_head = hist_count = 0;
    pthread_mutex_unlock(&lock);
}

static const char *run_name(enum run_state r) {
    switch (r) {
        case RS_STOPPED: return "stopped";
        case RS_CONNECTING: return "connecting";
        case RS_RUNNING: return "running";
        case RS_RECONNECTING: return "reconnecting";
        default: return "error";
    }
}

int state_json(char *out, size_t len, const char *extra) {
    struct jbuf j;
    jbuf_init(&j, out, len);
    const int64_t now = (int64_t) time(NULL);
    pthread_mutex_lock(&lock);
    jbuf_raw(&j, "{");
    jbuf_kv_str(&j, "run", run_name(run));
    jbuf_kv_str(&j, "message", run_msg);
    jbuf_kv_str(&j, "radio_version", radio_version);
    jbuf_kv_str(&j, "station", radio_station);
    jbuf_kv_int(&j, "now", now);
    jbuf_kv_int(&j, "started", started_at);
    jbuf_kv_int(&j, "last_id", (long long) (next_id - 1));
    jbuf_kv_int(&j, "history", (long long) hist_count);
    jbuf_key(&j, "slices");
    jbuf_raw(&j, "[");
    for (int i = 0; i < STATE_MAX_SLICES; ++i) {
        const struct slice_status *s = &slices[i];
        if (!s->active) continue;
        const char l[2] = {s->letter, 0};
        jbuf_item_begin(&j);
        jbuf_kv_str(&j, "letter", l);
        jbuf_kv_int(&j, "dax", s->dax);
        jbuf_kv_str(&j, "ant", s->ant);
        jbuf_kv_str(&j, "mode", s->mode);
        jbuf_kv_str(&j, "src", s->src);
        jbuf_kv_num(&j, "dial_mhz", s->dial_hz / 1e6, 6);
        jbuf_kv_int(&j, "packets", (long long) s->packets);
        jbuf_kv_bool(&j, "audio", s->last_packet && now - s->last_packet < 3);
        jbuf_kv_int(&j, "last_slot", s->last_slot);
        jbuf_kv_int(&j, "last_decodes", s->last_decodes);
        jbuf_kv_num(&j, "last_fill", s->last_fill * 100.0, 1);
        int before = 0;
        const int qm = state_quiet_min(s, now, &before);
        if (qm) {
            jbuf_kv_int(&j, "quiet_min", qm);
            jbuf_kv_int(&j, "quiet_before", before);
        }
        jbuf_item_end(&j);
    }
    jbuf_raw(&j, "]");
    pthread_mutex_unlock(&lock);
    if (extra && extra[0]) {
        jbuf_raw(&j, ",");
        jbuf_raw(&j, extra);
    }
    jbuf_raw(&j, "}");
    return jbuf_done(&j);
}

static void entry_json(struct jbuf *j, const struct decode_entry *e) {
    const char l[2] = {e->letter, 0};
    jbuf_item_begin(j);
    jbuf_kv_int(j, "id", (long long) e->id);
    jbuf_kv_int(j, "slot", e->slot);
    jbuf_kv_str(j, "slice", l);
    jbuf_kv_num(j, "dial", e->dial_hz / 1e6, 6);
    jbuf_kv_num(j, "freq", e->freq_mhz, 6);
    jbuf_kv_int(j, "snr", e->snr);
    jbuf_kv_num(j, "dt", e->dt, 1);
    jbuf_kv_int(j, "drift", e->drift);
    jbuf_kv_str(j, "call", e->call);
    jbuf_kv_str(j, "grid", e->grid);
    if (e->mode[0]) jbuf_kv_str(j, "mode", e->mode);
    if (e->dbm == INT32_MIN) {
        jbuf_key(j, "dbm");
        jbuf_raw(j, "null");
    } else {
        jbuf_kv_int(j, "dbm", e->dbm);
    }
    jbuf_kv_bool(j, "reported", e->reported);
    jbuf_item_end(j);
}

int state_decodes_json(char *out, size_t len, uint64_t since, int limit) {
    struct jbuf j;
    jbuf_init(&j, out, len);
    pthread_mutex_lock(&lock);
    // Newest `limit` entries with id > since, emitted oldest first.
    size_t start = hist_count;
    int n = 0;
    while (start > 0 && n < limit) {
        const struct decode_entry *e = &hist[(hist_head + start - 1) % STATE_HISTORY];
        if (e->id <= since) break;
        start--;
        n++;
    }
    jbuf_raw(&j, "{");
    jbuf_kv_int(&j, "last_id", (long long) (next_id - 1));
    jbuf_key(&j, "decodes");
    jbuf_raw(&j, "[");
    for (size_t i = start; i < hist_count; ++i) entry_json(&j, &hist[(hist_head + i) % STATE_HISTORY]);
    jbuf_raw(&j, "]}");
    pthread_mutex_unlock(&lock);
    return jbuf_done(&j);
}

char *state_decodes_csv(size_t *n) {
    pthread_mutex_lock(&lock);
    const size_t cap = 128 + hist_count * 128;
    char *buf = malloc(cap);
    size_t pos = 0;
    if (buf) {
        pos += (size_t) snprintf(buf, cap, "utc_date,utc_time,slice,dial_mhz,freq_mhz,snr_db,dt_s,drift_hz,call,grid,dbm,reported\n");
        for (size_t i = 0; i < hist_count && pos < cap; ++i) {
            const struct decode_entry *e = &hist[(hist_head + i) % STATE_HISTORY];
            const time_t t = (time_t) e->slot;
            struct tm tm;
            gmtime_r(&t, &tm);
            char dbm[16] = "";
            if (e->dbm != INT32_MIN) snprintf(dbm, sizeof(dbm), "%d", e->dbm);
            pos += (size_t) snprintf(buf + pos, cap - pos, "%04d-%02d-%02d,%02d:%02d,%c,%.6f,%.6f,%d,%.1f,%d,%s,%s,%s,%d\n",
                                     tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, e->letter,
                                     e->dial_hz / 1e6, e->freq_mhz, e->snr, e->dt, e->drift, e->call, e->grid, dbm,
                                     e->reported);
        }
    }
    pthread_mutex_unlock(&lock);
    *n = pos < (buf ? (size_t) -1 : 0) ? pos : 0;
    return buf;
}
