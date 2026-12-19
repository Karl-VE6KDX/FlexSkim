// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dxcc.c
/// @brief See dxcc.h. cty.dat: "Name: CQ: ITU: Cont: Lat: Lon(W+): TZ: Pfx:" then prefixes, comma separated, to ';'.
/// "=CALL" is an exact call; (cq) [itu] <lat/lon> {cont} ~tz~ overrides follow a prefix.
#include "dxcc.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "dl.h"

#define CTY_URL "https://www.country-files.com/cty/cty.dat"
#define MAX_AGE_S (7 * 24 * 3600)
#define KEY_LEN 20

struct ent {
    char name[40], pfx[12], cont[4];
    int cq, itu;
    float lat, lon;
};
struct pfx {
    char key[KEY_LEN]; ///< "=" first for an exact call
    int ent;
    short cq, itu;     ///< overrides, 0 = entity's
    char cont[4];
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct ent *ents;
static int nents;
static struct pfx *pfxs;
static size_t npfx;
static int maxlen;
static _Atomic unsigned gen;
static time_t file_time;
static char path[600], status[160] = "not loaded";
static _Atomic bool started;

static int cmp_pfx(const void *a, const void *b) { return strcmp(((const struct pfx *) a)->key, ((const struct pfx *) b)->key); }

static char *trim(char *s) {
    while (isspace((unsigned char) *s)) ++s;
    size_t l = strlen(s);
    while (l && isspace((unsigned char) s[l - 1])) s[--l] = '\0';
    return s;
}

long dxcc_load_file(const char *fn) {
    FILE *f = fopen(fn, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { fclose(f); return -1; }
    char *txt = malloc((size_t) sz + 1);
    if (!txt || fread(txt, 1, (size_t) sz, f) != (size_t) sz) { fclose(f); free(txt); return -1; }
    fclose(f);
    txt[sz] = '\0';

    size_t ecap = 512, pcap = 32768, np = 0;
    int ne = 0;
    struct ent *e = malloc(ecap * sizeof(*e));
    struct pfx *p = malloc(pcap * sizeof(*p));
    int ml = 0;
    char *s = txt;
    bool ok = e && p;
    while (ok && *s) {
        // header: 8 fields ending in ':'
        char *fld[8];
        int k = 0;
        while (k < 8 && *s) {
            char *c = strchr(s, ':');
            if (!c) break;
            *c = '\0';
            fld[k++] = trim(s);
            s = c + 1;
        }
        if (k < 8) break;
        char *end = strchr(s, ';');
        if (!end) break;
        *end = '\0';
        char *list = s;
        s = end + 1;
        const bool wae = fld[7][0] == '*';
        int ei = -1;
        if (!wae) {
            if ((size_t) ne == ecap) {
                struct ent *n2 = realloc(e, ecap * 2 * sizeof(*e));
                if (!n2) { ok = false; break; }
                e = n2;
                ecap *= 2;
            }
            struct ent *x = &e[ne];
            memset(x, 0, sizeof(*x));
            snprintf(x->name, sizeof(x->name), "%s", fld[0]);
            x->cq = atoi(fld[1]);
            x->itu = atoi(fld[2]);
            snprintf(x->cont, sizeof(x->cont), "%s", fld[3]);
            x->lat = (float) atof(fld[4]);
            x->lon = (float) -atof(fld[5]);
            snprintf(x->pfx, sizeof(x->pfx), "%s", fld[7]);
            ei = ne++;
        }
        // prefixes
        char *save = NULL;
        for (char *t = strtok_r(list, ",", &save); t; t = strtok_r(NULL, ",", &save)) {
            t = trim(t);
            if (!*t || ei < 0) continue;
            struct pfx q;
            memset(&q, 0, sizeof(q));
            q.ent = ei;
            size_t kl = 0;
            for (char *c = t; *c;) {
                if (*c == '(') { q.cq = (short) atoi(c + 1); c = strchr(c, ')'); if (!c) break; ++c; continue; }
                if (*c == '[') { q.itu = (short) atoi(c + 1); c = strchr(c, ']'); if (!c) break; ++c; continue; }
                if (*c == '{') { snprintf(q.cont, sizeof(q.cont), "%.2s", c + 1); c = strchr(c, '}'); if (!c) break; ++c; continue; }
                if (*c == '<') { c = strchr(c, '>'); if (!c) break; ++c; continue; }
                if (*c == '~') { c = strchr(c + 1, '~'); if (!c) break; ++c; continue; }
                if (kl + 1 < KEY_LEN) q.key[kl++] = (char) toupper((unsigned char) *c);
                ++c;
            }
            q.key[kl] = '\0';
            if (!kl) continue;
            if (np == pcap) {
                struct pfx *n2 = realloc(p, pcap * 2 * sizeof(*p));
                if (!n2) { ok = false; break; }
                p = n2;
                pcap *= 2;
            }
            p[np++] = q;
            if (q.key[0] != '=' && (int) kl > ml) ml = (int) kl;
        }
    }
    free(txt);
    if (!ok || ne < 100) {
        free(e);
        free(p);
        return -1;
    }
    qsort(p, np, sizeof(*p), cmp_pfx);
    struct stat st;
    pthread_mutex_lock(&lock);
    free(ents);
    free(pfxs);
    ents = e;
    nents = ne;
    pfxs = p;
    npfx = np;
    maxlen = ml;
    file_time = stat(fn, &st) == 0 ? st.st_mtime : 0;
    atomic_fetch_add(&gen, 1);
    pthread_mutex_unlock(&lock);
    return ne;
}

static const struct pfx *find_locked(const char *key) {
    struct pfx k;
    snprintf(k.key, sizeof(k.key), "%s", key);
    return bsearch(&k, pfxs, npfx, sizeof(*pfxs), cmp_pfx);
}

/// True if any prefix or exact call in the table starts with these characters (sorted table: one lower-bound search).
static bool starts_locked(const char *two) {
    const size_t n = strlen(two);
    size_t lo = 0, hi = npfx;
    while (lo < hi) { const size_t m = (lo + hi) / 2; if (strcmp(pfxs[m].key, two) < 0) lo = m + 1; else hi = m; }
    return lo < npfx && !strncmp(pfxs[lo].key, two, n);
}

bool dxcc_series_known(const char *call) {
    if (!call || strlen(call) < 2) return false;
    char two[3] = {(char) toupper((unsigned char) call[0]), (char) toupper((unsigned char) call[1]), 0}, ex[4] = {'=', two[0], two[1], 0};
    pthread_mutex_lock(&lock);
    const bool ok = npfx == 0 || starts_locked(two) || starts_locked(ex);
    pthread_mutex_unlock(&lock);
    return ok;
}

/// Longest prefix of s in the table.
static const struct pfx *longest_locked(const char *s) {
    char buf[KEY_LEN];
    int l = (int) strlen(s);
    if (l > maxlen) l = maxlen;
    for (; l > 0; --l) {
        snprintf(buf, sizeof(buf), "%.*s", l, s);
        const struct pfx *q = find_locked(buf);
        if (q) return q;
    }
    return NULL;
}

static bool is_suffix_word(const char *s) {
    static const char *w[] = {"P", "M", "QRP", "QRPP", "R", "A", "B", "J", "LH", "LGT", "AG", "SAT", "N", "T", "E", "X", NULL};
    for (int i = 0; w[i]; ++i)
        if (!strcmp(s, w[i])) return true;
    return false;
}

bool dxcc_lookup(const char *call_in, struct dxcc_info *out) {
    char call[KEY_LEN];
    size_t n = 0;
    for (const char *c = call_in; *c && n + 1 < sizeof(call); ++c)
        if (!isspace((unsigned char) *c)) call[n++] = (char) toupper((unsigned char) *c);
    call[n] = '\0';
    if (n < 2) return false;
    pthread_mutex_lock(&lock);
    const struct pfx *q = NULL;
    if (npfx) {
        char ex[KEY_LEN + 1];
        snprintf(ex, sizeof(ex), "=%s", call);
        q = find_locked(ex);
        if (!q) {
            // split on '/': drop operating suffixes; the shorter remaining part is the prefix
            char parts[4][KEY_LEN];
            int np = 0;
            char tmp[KEY_LEN];
            snprintf(tmp, sizeof(tmp), "%s", call);
            char *save = NULL;
            bool mm = false;
            for (char *t = strtok_r(tmp, "/", &save); t && np < 4; t = strtok_r(NULL, "/", &save)) {
                if (!strcmp(t, "MM") || !strcmp(t, "AM")) mm = true;
                if (is_suffix_word(t) || !strcmp(t, "MM") || !strcmp(t, "AM")) continue;
                if (strlen(t) == 1 && isdigit((unsigned char) t[0])) continue; // W1AW/6: same country
                snprintf(parts[np++], KEY_LEN, "%s", t);
            }
            if (mm) q = NULL;
            else if (np == 1) q = longest_locked(parts[0]);
            else if (np >= 2) {
                const char *a = parts[0], *b = parts[1];
                const char *pre = strlen(b) < strlen(a) ? b : a;
                const char *home = pre == a ? b : a;
                q = find_locked(pre); // a prefix written as such (EA8/DL1ABC)
                if (!q) q = longest_locked(pre);
                if (!q) q = longest_locked(home);
            }
        }
    }
    bool ok = q != NULL;
    if (ok && out) {
        const struct ent *e = &ents[q->ent];
        out->idx = q->ent;
        snprintf(out->name, sizeof(out->name), "%s", e->name);
        snprintf(out->pfx, sizeof(out->pfx), "%s", e->pfx);
        snprintf(out->cont, sizeof(out->cont), "%s", q->cont[0] ? q->cont : e->cont);
        out->cq = q->cq ? q->cq : e->cq;
        out->itu = q->itu ? q->itu : e->itu;
        out->lat = e->lat;
        out->lon = e->lon;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

int dxcc_count(void) {
    pthread_mutex_lock(&lock);
    const int n = nents;
    pthread_mutex_unlock(&lock);
    return n;
}

unsigned dxcc_generation(void) { return atomic_load(&gen); }

static void *dxcc_main(void *arg) {
    (void) arg;
    for (;;) {
        struct stat st;
        const bool have = stat(path, &st) == 0;
        if (!have || time(NULL) - st.st_mtime > MAX_AGE_S) {
            fprintf(stderr, "[cty] downloading %s\n", CTY_URL);
            char err[160];
            if (dl_file(CTY_URL, path, err, sizeof(err)) == 0) {
                const long ne = dxcc_load_file(path);
                if (ne > 0) {
                    snprintf(status, sizeof(status), "downloaded");
                    fprintf(stderr, "[cty] %ld DXCC entities\n", ne);
                } else snprintf(status, sizeof(status), "downloaded file isn't a country file");
            } else {
                snprintf(status, sizeof(status), "%s", err);
                fprintf(stderr, "[cty] %s\n", err);
                const struct timespec ts = {6 * 3600, 0}; // try again in 6 hours
                nanosleep(&ts, NULL);
                continue;
            }
        }
        const struct timespec ts = {3600, 0};
        nanosleep(&ts, NULL);
    }
    return NULL;
}

void dxcc_init(const char *dir) {
    if (atomic_exchange(&started, true)) return;
    snprintf(path, sizeof(path), "%s/cty.dat", dir);
    const long n = dxcc_load_file(path);
    if (n > 0) {
        snprintf(status, sizeof(status), "loaded");
        fprintf(stderr, "[cty] %ld DXCC entities from %s\n", n, path);
    }
    pthread_t thr;
    if (pthread_create(&thr, NULL, dxcc_main, NULL) == 0) pthread_detach(thr);
}

void dxcc_json(struct jbuf *j) {
    jbuf_key(j, "cty");
    jbuf_raw(j, "{");
    pthread_mutex_lock(&lock);
    jbuf_kv_int(j, "entities", nents);
    char d[16] = "";
    if (file_time) strftime(d, sizeof(d), "%Y-%m-%d", gmtime(&file_time));
    jbuf_kv_str(j, "date", d);
    jbuf_kv_str(j, "status", status);
    pthread_mutex_unlock(&lock);
    jbuf_raw(j, "}");
}
