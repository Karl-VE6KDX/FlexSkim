// SPDX-License-Identifier: GPL-3.0-or-later
/// @file spotlist.c
/// @brief See spotlist.h.
#include "spotlist.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <time.h>

#include "dxcc.h"
#include "dxlog.h"

#define KEEP 20000 // a Reverse Beacon Network feed alone brings a few thousand an hour

struct sl {
    char call[16], mode[8], spotter[16], comment[48], grid[8];
    int band;
    double mhz;
    int64_t t_first, t_last;
    unsigned src;
    int snr, n;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct sl *list; // KEEP entries, allocated on first use

static bool ensure_locked(void) {
    if (!list) list = calloc(KEEP, sizeof(*list));
    return list != NULL;
}

void spotlist_add(unsigned src, const char *call, double mhz, const char *mode, int snr, const char *spotter,
                  const char *comment, const char *grid, int64_t t) {
    if (!call || !call[0]) return;
    const int band = dx_band_of(mhz);
    pthread_mutex_lock(&lock);
    if (!ensure_locked()) {
        pthread_mutex_unlock(&lock);
        return;
    }
    int hit = -1, empty = -1, oldest = -1;
    for (int i = 0; i < KEEP; ++i) {
        if (!list[i].call[0]) { if (empty < 0) empty = i; continue; }
        if (list[i].band == band && !strcmp(list[i].call, call) && !strcmp(list[i].mode, mode)) { hit = i; break; }
        if (oldest < 0 || list[i].t_last < list[oldest].t_last) oldest = i;
    }
    struct sl *s = &list[hit >= 0 ? hit : empty >= 0 ? empty : oldest];
    if (hit < 0) {
        memset(s, 0, sizeof(*s));
        snprintf(s->call, sizeof(s->call), "%s", call);
        snprintf(s->mode, sizeof(s->mode), "%s", mode);
        s->band = band;
        s->t_first = t;
        s->snr = INT32_MIN;
    }
    s->mhz = mhz;
    if (t > s->t_last) s->t_last = t;
    s->src |= src;
    s->n++;
    if (snr != INT32_MIN && src != SL_CLUSTER) s->snr = snr;
    if (spotter && spotter[0]) snprintf(s->spotter, sizeof(s->spotter), "%s", spotter);
    if (comment && comment[0]) snprintf(s->comment, sizeof(s->comment), "%s", comment);
    if (grid && grid[0]) snprintf(s->grid, sizeof(s->grid), "%s", grid);
    pthread_mutex_unlock(&lock);
}

void spotlist_clear(void) {
    pthread_mutex_lock(&lock);
    if (list) memset(list, 0, KEEP * sizeof(*list));
    pthread_mutex_unlock(&lock);
}

static int cmp_t(const void *a, const void *b) {
    const struct sl *x = a, *y = b;
    return x->t_last < y->t_last ? 1 : x->t_last > y->t_last ? -1 : 0;
}

static bool has_word(const char *list_, const char *w) {
    if (!w[0]) return false;
    const size_t n = strlen(w);
    for (const char *p = list_; (p = strstr(p, w)) != NULL; p += n)
        if ((p == list_ || p[-1] == ',') && (p[n] == ',' || p[n] == '\0')) return true;
    return false;
}

static bool contains_ci(const char *h, const char *n) {
    const size_t l = strlen(n);
    for (; *h; ++h) {
        size_t i = 0;
        while (i < l && toupper((unsigned char) h[i]) == n[i]) ++i;
        if (i == l) return true;
    }
    return false;
}

void spotlist_json(struct jbuf *j, const struct spot_filter *f) {
    const int64_t now = (int64_t) time(NULL);
    int n = 0, total = 0;
    pthread_mutex_lock(&lock);
    struct sl *v = list ? malloc(KEEP * sizeof(*v)) : NULL;
    for (int i = 0; v && i < KEEP; ++i) {
        const struct sl *s = &list[i];
        if (!s->call[0] || now - s->t_last > f->max_age_s) continue;
        total++;
        if (f->band[0] && strcmp(dx_band_name(s->band), f->band)) continue;
        if (f->mode[0]) {
            const bool cls = !strcmp(f->mode, "CW") || !strcmp(f->mode, "DIG") || !strcmp(f->mode, "PH");
            if (cls) {
                const enum dx_mclass m = dx_mclass_of(s->mode);
                if ((m == MC_CW) != !strcmp(f->mode, "CW") || (m == MC_PH) != !strcmp(f->mode, "PH")) continue;
            } else if (strcmp(s->mode, f->mode)) continue;
        }
        if (!strcmp(f->src, "here") && !(s->src & (SL_CW | SL_FT | SL_WSPR))) continue;
        if (!strcmp(f->src, "cluster") && !(s->src & SL_CLUSTER)) continue;
        v[n++] = *s;
    }
    pthread_mutex_unlock(&lock);
    if (v) qsort(v, (size_t) n, sizeof(*v), cmp_t);
    jbuf_kv_int(j, "total", total);
    jbuf_key(j, "spots");
    jbuf_raw(j, "[");
    int sent = 0, matched = 0;
    for (int i = 0; i < n; ++i) {
        const struct sl *s = &v[i];
        struct dxcc_info d;
        const bool known = dxcc_lookup(s->call, &d);
        if (f->cont[0] && (!known || strcmp(d.cont, f->cont))) continue;
        if (f->q[0] && !strstr(s->call, f->q) && !(known && (contains_ci(d.name, f->q) || !strcmp(d.pfx, f->q)))) continue;
        const char *need = dx_need_word(dxlog_need(s->call, s->mhz, s->mode));
        if (f->need[0] && !has_word(f->need, need)) continue;
        matched++;
        if (sent >= f->limit) continue;
        sent++;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "call", s->call);
        jbuf_kv_num(j, "mhz", s->mhz, 4);
        jbuf_kv_str(j, "band", dx_band_name(s->band));
        jbuf_kv_str(j, "mode", s->mode);
        jbuf_kv_int(j, "t", s->t_last);
        jbuf_kv_int(j, "t0", s->t_first);
        jbuf_kv_int(j, "n", s->n);
        jbuf_kv_int(j, "src", s->src);
        if (s->snr != INT32_MIN) jbuf_kv_int(j, "snr", s->snr);
        jbuf_kv_str(j, "spotter", s->spotter);
        jbuf_kv_str(j, "comment", s->comment);
        jbuf_kv_str(j, "grid", s->grid);
        jbuf_kv_str(j, "entity", known ? d.name : "");
        jbuf_kv_str(j, "pfx", known ? d.pfx : "");
        jbuf_kv_str(j, "cont", known ? d.cont : "");
        jbuf_kv_str(j, "need", need);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_kv_int(j, "matched", matched);
    free(v);
}
