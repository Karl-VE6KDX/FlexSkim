// SPDX-License-Identifier: GPL-3.0-or-later
#include "compare.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define CMP_LEN 8192   // decodes kept (an hour of 8 busy bands)
#define CMP_SPAN 3600  // seconds compared

static struct rec {
    int64_t slot;
    char band[8], ant[8], call[16];
    int snr;
} ring[CMP_LEN];
static int pos, count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

void compare_add(int64_t slot, const char *band, const char *ant, const char *call, int snr) {
    if (!band || !band[0] || !ant || !ant[0] || !call || !call[0]) return;
    pthread_mutex_lock(&lock);
    struct rec *r = &ring[pos];
    r->slot = slot, r->snr = snr;
    snprintf(r->band, sizeof(r->band), "%s", band);
    snprintf(r->ant, sizeof(r->ant), "%s", ant);
    snprintf(r->call, sizeof(r->call), "%s", call);
    pos = (pos + 1) % CMP_LEN;
    if (count < CMP_LEN) count++;
    pthread_mutex_unlock(&lock);
}

/// Per station on one band: SNR sum and count on antennas a and b, and slots heard on both at once.
struct st {
    char call[16];
    int na, nb;
    double sa, sb;
};

void compare_json(struct jbuf *j, int64_t now) {
    static struct rec snap[CMP_LEN];
    static struct st sts[2048];
    pthread_mutex_lock(&lock);
    int n = 0;
    for (int i = 0; i < count; ++i) {
        const struct rec *r = &ring[(pos - 1 - i + CMP_LEN) % CMP_LEN];
        if (now - r->slot > CMP_SPAN) break;
        snap[n++] = *r;
    }
    pthread_mutex_unlock(&lock);
    jbuf_key(j, "compare");
    jbuf_raw(j, "[");
    char bands[16][8];
    int nbands = 0;
    for (int i = 0; i < n; ++i) {
        bool seen = false;
        for (int k = 0; k < nbands && !seen; ++k) seen = !strcmp(bands[k], snap[i].band);
        if (!seen && nbands < 16) snprintf(bands[nbands++], 8, "%s", snap[i].band);
    }
    for (int bi = 0; bi < nbands; ++bi) {
        // The band's two busiest antennas.
        char ants[4][8];
        int acount[4] = {0}, na = 0;
        for (int i = 0; i < n; ++i) {
            if (strcmp(snap[i].band, bands[bi])) continue;
            int k = 0;
            while (k < na && strcmp(ants[k], snap[i].ant)) ++k;
            if (k == na) {
                if (na == 4) continue;
                snprintf(ants[na++], 8, "%s", snap[i].ant);
            }
            acount[k]++;
        }
        if (na < 2) continue;
        int a = 0, b = 1;
        for (int k = 0; k < na; ++k) if (acount[k] > acount[a]) a = k;
        b = a == 0 ? 1 : 0;
        for (int k = 0; k < na; ++k) if (k != a && acount[k] > acount[b]) b = k;
        int nst = 0, same = 0;
        double same_sum = 0;
        for (int i = 0; i < n; ++i) {
            const struct rec *r = &snap[i];
            if (strcmp(r->band, bands[bi])) continue;
            const bool on_a = !strcmp(r->ant, ants[a]), on_b = !strcmp(r->ant, ants[b]);
            if (!on_a && !on_b) continue;
            int k = 0;
            while (k < nst && strcmp(sts[k].call, r->call)) ++k;
            if (k == nst) {
                if (nst == (int) (sizeof(sts) / sizeof(sts[0]))) continue;
                memset(&sts[nst], 0, sizeof(sts[nst]));
                snprintf(sts[nst++].call, sizeof(sts[0].call), "%s", r->call);
            }
            if (on_a) sts[k].na++, sts[k].sa += r->snr;
            else sts[k].nb++, sts[k].sb += r->snr;
            if (on_a) // the same station in the same slot on the other antenna: side by side
                for (int q = 0; q < n; ++q)
                    if (snap[q].slot == r->slot && !strcmp(snap[q].band, r->band) && !strcmp(snap[q].ant, ants[b]) &&
                        !strcmp(snap[q].call, r->call)) {
                        same++, same_sum += r->snr - snap[q].snr;
                        break;
                    }
        }
        int both = 0, only_a = 0, only_b = 0, sta = 0, stb = 0;
        double diff = 0, ta = 0, tb = 0;
        for (int k = 0; k < nst; ++k) {
            const struct st *s = &sts[k];
            if (s->na) sta++, ta += s->sa / s->na;
            if (s->nb) stb++, tb += s->sb / s->nb;
            if (s->na && s->nb) both++, diff += s->sa / s->na - s->sb / s->nb;
            else if (s->na) only_a++;
            else only_b++;
        }
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", bands[bi]);
        jbuf_kv_str(j, "a", ants[a]);
        jbuf_kv_str(j, "b", ants[b]);
        jbuf_kv_int(j, "stations_a", sta);
        jbuf_kv_int(j, "stations_b", stb);
        jbuf_kv_int(j, "both", both);
        jbuf_kv_int(j, "only_a", only_a);
        jbuf_kv_int(j, "only_b", only_b);
        jbuf_kv_num(j, "diff", both ? diff / both : 0, 1);
        jbuf_kv_num(j, "snr_a", sta ? ta / sta : 0, 1);
        jbuf_kv_num(j, "snr_b", stb ? tb / stb : 0, 1);
        jbuf_kv_int(j, "same_slot", same);
        jbuf_kv_num(j, "same_diff", same ? same_sum / same : 0, 1);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
}
