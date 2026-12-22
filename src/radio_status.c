// SPDX-License-Identifier: GPL-3.0-or-later
#include "radio_status.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define MAX_METERS 1024 // meter ids are small numbers; index directly
#define MAX_GROUPS 8
#define MAX_KV 80

struct meter {
    bool used;
    char src[8];
    int num;
    char nam[24];
    char unit[12];
    char desc[96];
    double low, hi;
    double value;
    int64_t updated; // UNIX seconds, 0 = no value yet
};

struct kv {
    char k[32];
    char v[96];
};

struct group {
    char name[16];
    int n;
    struct kv kv[MAX_KV];
    int64_t updated;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct meter meters[MAX_METERS];
static struct group groups[MAX_GROUPS];
static long long uptime_s = -1;
static int64_t uptime_at;
static uint64_t meter_packets;

static int64_t now_s(void) { return (int64_t) time(NULL); }

void rs_reset(void) {
    pthread_mutex_lock(&lock);
    memset(meters, 0, sizeof(meters));
    memset(groups, 0, sizeof(groups));
    uptime_s = -1;
    meter_packets = 0;
    pthread_mutex_unlock(&lock);
}

double rs_scale(const char *unit, int16_t raw) {
    if (!strncasecmp(unit, "db", 2) || !strcasecmp(unit, "swr")) return raw / 128.0;     // dB, dBm, dBFS, SWR
    if (!strcasecmp(unit, "volts") || !strcasecmp(unit, "amps")) return raw / 256.0;
    if (!strncasecmp(unit, "deg", 3) || !strncasecmp(unit, "temp", 4)) return raw / 64.0; // degC, degF
    return raw;
}

// Caller holds lock.
static struct group *group_get(const char *name) {
    struct group *free_g = NULL;
    for (int i = 0; i < MAX_GROUPS; ++i) {
        if (groups[i].name[0] && !strcmp(groups[i].name, name)) return &groups[i];
        if (!groups[i].name[0] && !free_g) free_g = &groups[i];
    }
    if (free_g) snprintf(free_g->name, sizeof(free_g->name), "%s", name);
    return free_g;
}

// Caller holds lock.
static void group_put(struct group *g, const char *k, const char *v) {
    if (!g || !k[0]) return;
    char val[96];
    snprintf(val, sizeof(val), "%s", v);
    const size_t l = strlen(val);
    if (l >= 2 && val[0] == '"' && val[l - 1] == '"') { // strip quotes
        memmove(val, val + 1, l - 2);
        val[l - 2] = '\0';
    }
    g->updated = now_s();
    for (int i = 0; i < g->n; ++i)
        if (!strcmp(g->kv[i].k, k)) {
            snprintf(g->kv[i].v, sizeof(g->kv[i].v), "%s", val);
            return;
        }
    if (g->n >= MAX_KV) return;
    snprintf(g->kv[g->n].k, sizeof(g->kv[g->n].k), "%s", k);
    snprintf(g->kv[g->n].v, sizeof(g->kv[g->n].v), "%s", val);
    g->n++;
}

// Splits "a=1<sep>b=2..." into the group. Caller holds lock. Modifies text.
static void group_parse(struct group *g, char *text, char sep, const char *prefix) {
    char *save = NULL;
    const char seps[2] = {sep, '\0'};
    for (char *t = strtok_r(text, seps, &save); t; t = strtok_r(NULL, seps, &save)) {
        while (*t == ' ') ++t;
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = '\0';
        char key[32];
        snprintf(key, sizeof(key), "%s%s", prefix ? prefix : "", t);
        group_put(g, key, eq + 1);
    }
}

void rs_set_group(const char *group, const char *text, char sep) {
    char *copy = strdup(text ? text : "");
    if (!copy) return;
    for (char *q = copy; *q; ++q)
        if (*q == '\x7f') *q = ' '; // the radio sends spaces inside values as 0x7F
    pthread_mutex_lock(&lock);
    group_parse(group_get(group), copy, sep, NULL);
    pthread_mutex_unlock(&lock);
    free(copy);
}

void rs_set_uptime(long long secs) {
    pthread_mutex_lock(&lock);
    uptime_s = secs;
    uptime_at = now_s();
    pthread_mutex_unlock(&lock);
}

// "meter 13.src=RAD#13.num=208#13.nam=+13.8A#..." (one or many meters per line). Caller holds lock.
static void parse_meter_line(char *body) {
    char *save = NULL;
    for (char *t = strtok_r(body, "#", &save); t; t = strtok_r(NULL, "#", &save)) {
        while (*t == ' ') ++t;
        char *dot = strchr(t, '.');
        char *eq = strchr(t, '=');
        if (!dot || !eq || eq < dot) continue;
        const int id = atoi(t);
        if (id < 0 || id >= MAX_METERS) continue;
        struct meter *m = &meters[id];
        m->used = true;
        *eq = '\0';
        const char *field = dot + 1, *v = eq + 1;
        if (!strcmp(field, "src")) snprintf(m->src, sizeof(m->src), "%s", v);
        else if (!strcmp(field, "num")) m->num = atoi(v);
        else if (!strcmp(field, "nam")) snprintf(m->nam, sizeof(m->nam), "%s", v);
        else if (!strcmp(field, "unit")) snprintf(m->unit, sizeof(m->unit), "%s", v);
        else if (!strcmp(field, "desc")) snprintf(m->desc, sizeof(m->desc), "%s", v);
        else if (!strcmp(field, "low")) m->low = atof(v);
        else if (!strcmp(field, "hi")) m->hi = atof(v);
    }
}

bool rs_on_status(int ntok, char **tok) {
    if (ntok < 2) return false;
    const char *obj = tok[0];
    // Rejoin the rest: values may hold spaces, and meter/gps lines use '#' as the separator.
    char body[4096];
    size_t o = 0;
    body[0] = '\0';
    for (int i = 1; i < ntok && o < sizeof(body) - 2; ++i)
        o += (size_t) snprintf(body + o, sizeof(body) - o, "%s%s", i > 1 ? " " : "", tok[i]);

    if (!strcmp(obj, "meter")) {
        pthread_mutex_lock(&lock);
        if (ntok >= 3 && !strcmp(tok[2], "removed")) {
            const int id = atoi(tok[1]);
            if (id >= 0 && id < MAX_METERS) memset(&meters[id], 0, sizeof(meters[id]));
        } else {
            parse_meter_line(body);
        }
        pthread_mutex_unlock(&lock);
        return true;
    }
    if (!strcmp(obj, "gps")) {
        pthread_mutex_lock(&lock);
        group_parse(group_get("gps"), body, '#', NULL);
        pthread_mutex_unlock(&lock);
        return true;
    }
    if (!strcmp(obj, "radio") || !strcmp(obj, "interlock") || !strcmp(obj, "atu")) {
        // "radio slices=4 panadapters=4 ..." is kept; sub-objects ("radio filter_sharpness VOICE level=2",
        // "radio oscillator state=gps ...") are kept with their name as a prefix.
        char prefix[40] = "";
        int first = 1;
        if (!strchr(tok[1], '=')) {
            snprintf(prefix, sizeof(prefix), "%s.", tok[1]);
            first = 2;
            if (ntok > 2 && !strchr(tok[2], '=')) {
                snprintf(prefix, sizeof(prefix), "%s.%s.", tok[1], tok[2]);
                first = 3;
            }
        }
        pthread_mutex_lock(&lock);
        struct group *g = group_get(obj);
        for (int i = first; i < ntok; ++i) {
            char kvs[160];
            snprintf(kvs, sizeof(kvs), "%s", tok[i]);
            group_parse(g, kvs, '\x01', prefix);
        }
        pthread_mutex_unlock(&lock);
        return true;
    }
    return false;
}

void rs_on_meter_packet(const uint8_t *p, size_t len) {
    const int64_t t = now_s();
    pthread_mutex_lock(&lock);
    meter_packets++;
    for (size_t i = 0; i + 4 <= len; i += 4) {
        const uint16_t id = (uint16_t) ((p[i] << 8) | p[i + 1]);
        const int16_t raw = (int16_t) ((p[i + 2] << 8) | p[i + 3]);
        if (id >= MAX_METERS) continue;
        struct meter *m = &meters[id];
        if (!m->used) continue; // value before its description: wait for the meter list
        m->value = rs_scale(m->unit, raw);
        m->updated = t;
    }
    pthread_mutex_unlock(&lock);
}

bool rs_slice_meter(int slice, const char *name, double *value) {
    bool found = false;
    const int64_t t = now_s();
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_METERS && !found; ++i) {
        const struct meter *m = &meters[i];
        if (!m->used || !m->updated || t - m->updated > 10 || m->num != slice || strcmp(m->src, "SLC") != 0 ||
            strcasecmp(m->nam, name) != 0)
            continue;
        *value = m->value;
        found = true;
    }
    pthread_mutex_unlock(&lock);
    return found;
}

static bool is_temp(const struct meter *m) {
    return !strncasecmp(m->unit, "deg", 3) || !strncasecmp(m->unit, "temp", 4);
}

static double to_c(const struct meter *m) {
    return (!strcasecmp(m->unit, "degF") || !strcasecmp(m->unit, "tempF")) ? (m->value - 32.0) * 5.0 / 9.0 : m->value;
}

bool rs_get(const char *group, const char *key, char *out, size_t n) {
    bool found = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_GROUPS && !found; ++i) {
        if (strcmp(groups[i].name, group) != 0) continue;
        for (int k = 0; k < groups[i].n && !found; ++k)
            if (!strcmp(groups[i].kv[k].k, key)) {
                snprintf(out, n, "%s", groups[i].kv[k].v);
                found = true;
            }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

bool rs_temperature(double *deg_c, char *name, size_t name_len) {
    bool found = false;
    double best = -1e9;
    const int64_t t = now_s();
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_METERS; ++i) {
        const struct meter *m = &meters[i];
        if (!m->used || !m->updated || t - m->updated > 120 || !is_temp(m)) continue;
        const double c = to_c(m);
        if (!found || c > best) {
            best = c;
            found = true;
            if (name) snprintf(name, name_len, "%s", m->nam);
        }
    }
    pthread_mutex_unlock(&lock);
    if (found && deg_c) *deg_c = best;
    return found;
}

void rs_json(struct jbuf *j) {
    const int64_t t = now_s();
    pthread_mutex_lock(&lock);
    jbuf_raw(j, "{");
    jbuf_kv_int(j, "meter_packets", (long long) meter_packets);
    if (uptime_s >= 0) jbuf_kv_int(j, "uptime", uptime_s + (t - uptime_at));
    for (int gi = 0; gi < MAX_GROUPS; ++gi) {
        const struct group *g = &groups[gi];
        if (!g->name[0]) continue;
        jbuf_key(j, g->name);
        jbuf_raw(j, "{");
        for (int i = 0; i < g->n; ++i) jbuf_kv_str(j, g->kv[i].k, g->kv[i].v);
        jbuf_raw(j, "}");
    }
    jbuf_key(j, "meters");
    jbuf_raw(j, "[");
    for (int i = 0; i < MAX_METERS; ++i) {
        const struct meter *m = &meters[i];
        if (!m->used || !m->nam[0]) continue;
        jbuf_item_begin(j);
        jbuf_kv_int(j, "id", i);
        jbuf_kv_str(j, "src", m->src);
        jbuf_kv_int(j, "num", m->num);
        jbuf_kv_str(j, "nam", m->nam);
        jbuf_kv_str(j, "unit", m->unit);
        jbuf_kv_str(j, "desc", m->desc);
        jbuf_kv_num(j, "low", m->low, 1);
        jbuf_kv_num(j, "hi", m->hi, 1);
        if (m->updated) {
            jbuf_kv_num(j, "value", m->value, 2);
            jbuf_kv_int(j, "age", t - m->updated);
        }
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_raw(j, "}");
    pthread_mutex_unlock(&lock);
}
