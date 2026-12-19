// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dxlog.c
/// @brief See dxlog.h.
#include "dxlog.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include "dxcc.h"
#include "platform.h"

// ---------- bands and modes ----------
static const struct { const char *name; double lo, hi; } bands[] = {
    {"2200m", 0.1357, 0.1378}, {"630m", 0.472, 0.479}, {"160m", 1.8, 2.0},   {"80m", 3.5, 4.0},   {"60m", 5.06, 5.45},
    {"40m", 7.0, 7.3},         {"30m", 10.1, 10.15},  {"20m", 14.0, 14.35}, {"17m", 18.068, 18.168},
    {"15m", 21.0, 21.45},      {"12m", 24.89, 24.99}, {"10m", 28.0, 29.7},  {"6m", 50.0, 54.0},  {"4m", 70.0, 71.0},
    {"2m", 144.0, 148.0},
};
#define NB ((int) (sizeof(bands) / sizeof(bands[0])))

int dx_band_of(double mhz) {
    for (int i = 0; i < NB; ++i)
        if (mhz >= bands[i].lo - 0.001 && mhz <= bands[i].hi + 0.001) return i;
    return -1;
}
const char *dx_band_name(int b) { return b >= 0 && b < NB ? bands[b].name : ""; }

static int band_by_name(const char *s) {
    char l[12];
    size_t n = 0;
    for (; s[n] && n + 1 < sizeof(l); ++n) l[n] = (char) tolower((unsigned char) s[n]);
    l[n] = '\0';
    for (int i = 0; i < NB; ++i)
        if (!strcmp(l, bands[i].name)) return i;
    return -1;
}

enum dx_mclass dx_mclass_of(const char *m) {
    if (!strcasecmp(m, "CW")) return MC_CW;
    static const char *ph[] = {"SSB", "USB", "LSB", "AM", "FM", "PHONE", "PH", "DIGITALVOICE", "C4FM", "DSTAR", "DMR", "FREEDV", NULL};
    for (int i = 0; ph[i]; ++i)
        if (!strcasecmp(m, ph[i])) return MC_PH;
    return MC_DG;
}

const char *dx_need_word(enum dx_need n) {
    switch (n) {
    case NEED_NEW: return "new";
    case NEED_BAND: return "band";
    case NEED_MODE: return "mode";
    case NEED_SLOT: return "slot";
    case NEED_UNCONF: return "unconf";
    case NEED_UNKNOWN: return "?";
    default: return "";
    }
}

// ---------- log ----------
struct qso {
    char call[16];
    signed char band;
    unsigned char mc;
    bool conf;
};
enum { SRC_ADIF, SRC_LOTW, SRC_LIVE, NSRC };
struct qlist {
    struct qso *q;
    size_t n, cap;
    bool has_qsl; ///< the file has QSL_RCVD / LOTW_QSL_RCVD fields (else a LoTW file counts as all confirmed)
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct qlist lists[NSRC];
static struct dxlog_cfg cfg;
static char dir_[600], live_path[700];
static time_t mtime[2];
static long long fsize[2];
static char st_adif[160] = "", st_lotw[160] = "", st_n1mm[160] = "";
static bool dirty = true, any_loaded;
static unsigned built_gen;
static uint32_t (*wk)[3], (*cf)[3]; ///< per entity, per mode class: band bit masks worked / confirmed
static int nent_built;
static long n_ent_worked, n_ent_conf, n_qsos, n_conf;
static _Atomic bool started;

static void ql_add(struct qlist *l, const struct qso *q) {
    if (l->n == l->cap) {
        const size_t nc = l->cap ? l->cap * 2 : 4096;
        struct qso *nq = realloc(l->q, nc * sizeof(*nq));
        if (!nq) return;
        l->q = nq;
        l->cap = nc;
    }
    l->q[l->n++] = *q;
}

/// Parses ADIF text into list l. Returns records added.
static long parse_adif(const char *t, struct qlist *l, bool lotw) {
    long recs = 0;
    struct qso q;
    memset(&q, 0, sizeof(q));
    q.band = -1;
    char mode[16] = "", submode[16] = "";
    double freq = 0;
    bool have = false;
    const char *s = t;
    // a file without <EOH> has no header; with one, skip to after it
    const char *eoh = NULL;
    for (const char *p = t; *p; ++p)
        if (*p == '<' && !strncasecmp(p, "<eoh>", 5)) { eoh = p + 5; break; }
    if (eoh) s = eoh;
    else if (*t != '<') { // header text before the first field: skip it
        const char *p = strchr(t, '<');
        s = p ? p : t + strlen(t);
    }
    while ((s = strchr(s, '<')) != NULL) {
        ++s;
        char name[32];
        size_t n = 0;
        while (*s && *s != ':' && *s != '>' && n + 1 < sizeof(name)) name[n++] = (char) toupper((unsigned char) *s++);
        name[n] = '\0';
        long len = 0;
        if (*s == ':') {
            len = strtol(s + 1, (char **) &s, 10);
            while (*s && *s != '>') ++s; // optional :type
        }
        if (*s != '>') continue;
        ++s;
        if (!strcmp(name, "EOR")) {
            if (have && q.call[0]) {
                if (q.band < 0 && freq > 0) q.band = (signed char) dx_band_of(freq);
                const char *m = mode[0] ? mode : submode;
                q.mc = (unsigned char) dx_mclass_of(m);
                if (q.band >= 0) {
                    ql_add(l, &q);
                    recs++;
                }
            }
            memset(&q, 0, sizeof(q));
            q.band = -1;
            mode[0] = submode[0] = '\0';
            freq = 0;
            have = false;
            continue;
        }
        if (len <= 0) continue;
        const size_t avail = strnlen(s, (size_t) len);
        char v[64];
        snprintf(v, sizeof(v), "%.*s", (int) (avail < sizeof(v) - 1 ? avail : sizeof(v) - 1), s);
        s += avail;
        if (!strcmp(name, "CALL")) {
            size_t k = 0;
            for (const char *c = v; *c && k + 1 < sizeof(q.call); ++c)
                if (!isspace((unsigned char) *c)) q.call[k++] = (char) toupper((unsigned char) *c);
            q.call[k] = '\0';
            have = true;
        } else if (!strcmp(name, "BAND")) q.band = (signed char) band_by_name(v);
        else if (!strcmp(name, "FREQ")) freq = atof(v);
        else if (!strcmp(name, "MODE")) snprintf(mode, sizeof(mode), "%.15s", v);
        else if (!strcmp(name, "SUBMODE")) snprintf(submode, sizeof(submode), "%.15s", v);
        else if (!strcmp(name, "QSL_RCVD") || !strcmp(name, "LOTW_QSL_RCVD")) {
            l->has_qsl = true;
            if (toupper((unsigned char) v[0]) == 'Y' || toupper((unsigned char) v[0]) == 'V') q.conf = true;
        }
        (void) lotw;
    }
    return recs;
}

long dxlog_add_adif_text(const char *txt, bool lotw) {
    pthread_mutex_lock(&lock);
    const long n = parse_adif(txt, &lists[lotw ? SRC_LOTW : SRC_ADIF], lotw);
    dirty = true;
    any_loaded = true;
    pthread_mutex_unlock(&lock);
    return n;
}

static char *read_all(const char *fn, long *len) {
    FILE *f = fopen(fn, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 400L * 1024 * 1024) { fclose(f); return NULL; }
    char *b = malloc((size_t) sz + 1);
    if (b && fread(b, 1, (size_t) sz, f) != (size_t) sz) { free(b); b = NULL; }
    fclose(f);
    if (b) b[sz] = '\0';
    if (len) *len = sz;
    return b;
}

/// Re-reads file k (0 = ADIF log, 1 = LoTW) if it changed.
static void check_file(int k) {
    char fn[400];
    pthread_mutex_lock(&lock);
    snprintf(fn, sizeof(fn), "%s", k ? cfg.lotw : cfg.adif);
    pthread_mutex_unlock(&lock);
    char *st = k ? st_lotw : st_adif;
    if (!fn[0]) {
        pthread_mutex_lock(&lock);
        if (lists[k].n || mtime[k]) { lists[k].n = 0; dirty = true; }
        mtime[k] = 0;
        fsize[k] = -1;
        st[0] = '\0';
        pthread_mutex_unlock(&lock);
        return;
    }
    struct stat sb;
    if (stat(fn, &sb) != 0) {
        pthread_mutex_lock(&lock);
        snprintf(st, 160, "file not found");
        mtime[k] = 0;
        pthread_mutex_unlock(&lock);
        return;
    }
    if (sb.st_mtime == mtime[k] && (long long) sb.st_size == fsize[k]) return;
    long len = 0;
    char *txt = read_all(fn, &len);
    if (!txt) {
        snprintf(st, 160, "can't read the file");
        return;
    }
    struct qlist nl = {0};
    const long n = parse_adif(txt, &nl, k == 1);
    free(txt);
    long nc = 0;
    for (size_t i = 0; i < nl.n; ++i) nc += nl.q[i].conf || (k == 1 && !nl.has_qsl);
    pthread_mutex_lock(&lock);
    free(lists[k].q);
    lists[k] = nl;
    mtime[k] = sb.st_mtime;
    fsize[k] = (long long) sb.st_size;
    dirty = true;
    any_loaded = true;
    char when[24];
    const time_t now = time(NULL);
    strftime(when, sizeof(when), "%H:%MZ", gmtime(&now));
    snprintf(st, 160, "%ld contacts, %ld confirmed (read %s)", n, nc, when);
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "[log] %s: %ld contacts, %ld confirmed\n", fn, n, nc);
}

/// Rebuilds the per-entity tables (lock held).
static void rebuild_locked(void) {
    const unsigned g = dxcc_generation();
    if (!dirty && g == built_gen) return;
    const int ne = dxcc_count();
    free(wk);
    free(cf);
    wk = calloc((size_t) (ne > 0 ? ne : 1), sizeof(*wk));
    cf = calloc((size_t) (ne > 0 ? ne : 1), sizeof(*cf));
    nent_built = wk && cf ? ne : 0;
    n_qsos = n_conf = 0;
    for (int s = 0; s < NSRC; ++s)
        for (size_t i = 0; i < lists[s].n; ++i) {
            const struct qso *q = &lists[s].q[i];
            n_qsos++;
            // LoTW "all QSOs" downloads mark each QSO Y or N; trust the flag when the file has one (VE6KDX, 14-Dec)
            const bool conf = q->conf || (s == SRC_LOTW && !lists[s].has_qsl);
            n_conf += conf;
            struct dxcc_info d;
            if (!nent_built || !dxcc_lookup(q->call, &d) || d.idx >= nent_built) continue;
            wk[d.idx][q->mc] |= 1u << q->band;
            if (conf) cf[d.idx][q->mc] |= 1u << q->band;
        }
    n_ent_worked = n_ent_conf = 0;
    for (int e = 0; e < nent_built; ++e) {
        n_ent_worked += (wk[e][0] | wk[e][1] | wk[e][2]) != 0;
        n_ent_conf += (cf[e][0] | cf[e][1] | cf[e][2]) != 0;
    }
    dirty = false;
    built_gen = g;
}

enum dx_need dxlog_need(const char *call, double mhz, const char *mode) {
    struct dxcc_info d;
    if (!dxcc_lookup(call, &d)) return dxcc_count() ? NEED_UNKNOWN : NEED_NONE;
    const int b = dx_band_of(mhz);
    const int mc = dx_mclass_of(mode ? mode : "");
    pthread_mutex_lock(&lock);
    enum dx_need r = NEED_NONE;
    if (any_loaded && b >= 0) {
        rebuild_locked();
        if (d.idx < nent_built) {
            const uint32_t *w = wk[d.idx], *c = cf[d.idx];
            const uint32_t bit = 1u << b, all = w[0] | w[1] | w[2];
            if (!all) r = NEED_NEW;
            else if (!(all & bit)) r = NEED_BAND;
            else if (!w[mc]) r = NEED_MODE;
            else if (!(w[mc] & bit)) r = NEED_SLOT;
            else if (!(c[mc] & bit)) r = NEED_UNCONF;
        }
    }
    pthread_mutex_unlock(&lock);
    return r;
}

bool dxlog_loaded(void) {
    pthread_mutex_lock(&lock);
    const bool r = any_loaded;
    pthread_mutex_unlock(&lock);
    return r;
}

// ---------- N1MM contact broadcasts ----------
static long n1mm_count;

/// Text of <tag>...</tag> in xml, "" if missing.
static void xml_tag(const char *xml, const char *tag, char *out, size_t len) {
    char open[40], close[40];
    snprintf(open, sizeof(open), "<%s>", tag);
    snprintf(close, sizeof(close), "</%s>", tag);
    out[0] = '\0';
    const char *a = strstr(xml, open);
    if (!a) return;
    a += strlen(open);
    const char *b = strstr(a, close);
    if (!b) return;
    snprintf(out, len, "%.*s", (int) (b - a < (long) len - 1 ? b - a : (long) len - 1), a);
}

static void on_n1mm(const char *xml) {
    if (!strstr(xml, "<contactinfo") && !strstr(xml, "<contactreplace")) return;
    char call[32], mode[16], rxf[24], band[16];
    xml_tag(xml, "call", call, sizeof(call));
    xml_tag(xml, "mode", mode, sizeof(mode));
    xml_tag(xml, "rxfreq", rxf, sizeof(rxf));
    xml_tag(xml, "band", band, sizeof(band));
    if (!call[0]) return;
    double mhz = atof(rxf) / 1e5; // N1MM sends 10 Hz units
    if (dx_band_of(mhz) < 0) mhz = atof(band);
    const int b = dx_band_of(mhz);
    if (b < 0) return;
    struct qso q;
    memset(&q, 0, sizeof(q));
    size_t k = 0;
    for (const char *c = call; *c && k + 1 < sizeof(q.call); ++c)
        if (!isspace((unsigned char) *c)) q.call[k++] = (char) toupper((unsigned char) *c);
    q.band = (signed char) b;
    q.mc = (unsigned char) dx_mclass_of(mode);
    pthread_mutex_lock(&lock);
    ql_add(&lists[SRC_LIVE], &q);
    dirty = true;
    any_loaded = true;
    n1mm_count++;
    snprintf(st_n1mm, sizeof(st_n1mm), "%ld contacts received, last %s on %s %s", n1mm_count, q.call,
             dx_band_name(b), mode);
    pthread_mutex_unlock(&lock);
    FILE *f = fopen(live_path, "ab"); // kept, so contacts made since the last ADIF export survive a restart
    if (f) {
        fprintf(f, "<CALL:%zu>%s <BAND:%zu>%s <MODE:%zu>%s <EOR>\n", strlen(q.call), q.call, strlen(dx_band_name(b)),
                dx_band_name(b), strlen(mode), mode);
        fclose(f);
    }
    fprintf(stderr, "[log] N1MM contact %s %s %s\n", q.call, dx_band_name(b), mode);
}

static void *n1mm_main(void *arg) {
    (void) arg;
    int fd = -1, port = 0;
    for (;;) {
        pthread_mutex_lock(&lock);
        const int want = cfg.n1mm_port;
        pthread_mutex_unlock(&lock);
        if (want != port) {
            if (fd >= 0) sock_close(fd);
            fd = -1;
            port = want;
            if (port > 0) {
                fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
                const int one = 1;
                setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
                struct sockaddr_in a = {0};
                a.sin_family = AF_INET;
                a.sin_port = htons((uint16_t) port);
                a.sin_addr.s_addr = htonl(INADDR_ANY);
                if (!sock_valid(fd) || bind(fd, (struct sockaddr *) &a, sizeof(a)) != 0) {
                    pthread_mutex_lock(&lock);
                    snprintf(st_n1mm, sizeof(st_n1mm), "can't listen on UDP port %d (in use?)", port);
                    pthread_mutex_unlock(&lock);
                    fprintf(stderr, "[log] %s\n", st_n1mm);
                    if (sock_valid(fd)) sock_close(fd);
                    fd = -1;
                } else {
                    sock_set_rcvtimeo(fd, 1000);
                    pthread_mutex_lock(&lock);
                    if (n1mm_count) snprintf(st_n1mm, sizeof(st_n1mm), "listening on UDP port %d, %ld contacts kept", port, n1mm_count);
                    else snprintf(st_n1mm, sizeof(st_n1mm), "listening on UDP port %d, no contacts yet", port);
                    pthread_mutex_unlock(&lock);
                    fprintf(stderr, "[log] listening for N1MM contacts on UDP port %d\n", port);
                }
            } else {
                pthread_mutex_lock(&lock);
                st_n1mm[0] = '\0';
                pthread_mutex_unlock(&lock);
            }
        }
        if (fd < 0) {
            const struct timespec ts = {1, 0};
            nanosleep(&ts, NULL);
            continue;
        }
        char buf[8192];
        const long n = (long) recv(fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) continue;
        buf[n] = '\0';
        on_n1mm(buf);
    }
    return NULL;
}

static void *watch_main(void *arg) {
    (void) arg;
    for (;;) {
        check_file(0);
        check_file(1);
        for (int i = 0; i < 150; ++i) { // every 15 s, sooner after a settings change
            const struct timespec ts = {0, 100 * 1000000L};
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&lock);
            const bool re = mtime[0] == -1 || mtime[1] == -1;
            pthread_mutex_unlock(&lock);
            if (re) break;
        }
    }
    return NULL;
}

void dxlog_start(const char *dir, const struct dxlog_cfg *c) {
    pthread_mutex_lock(&lock);
    if (strcmp(cfg.adif, c->adif)) mtime[0] = -1, fsize[0] = -1;
    if (strcmp(cfg.lotw, c->lotw)) mtime[1] = -1, fsize[1] = -1;
    cfg = *c;
    pthread_mutex_unlock(&lock);
    if (atomic_exchange(&started, true)) return;
    snprintf(dir_, sizeof(dir_), "%s", dir);
    snprintf(live_path, sizeof(live_path), "%s/n1mm_contacts.adi", dir);
    long len = 0;
    char *txt = read_all(live_path, &len);
    if (txt) {
        pthread_mutex_lock(&lock);
        const long n = parse_adif(txt, &lists[SRC_LIVE], false);
        if (n > 0) any_loaded = true;
        n1mm_count = n;
        pthread_mutex_unlock(&lock);
        free(txt);
    }
    pthread_t t1, t2;
    if (pthread_create(&t1, NULL, watch_main, NULL) == 0) pthread_detach(t1);
    if (pthread_create(&t2, NULL, n1mm_main, NULL) == 0) pthread_detach(t2);
}

void dxlog_json(struct jbuf *j) {
    jbuf_key(j, "log");
    jbuf_raw(j, "{");
    pthread_mutex_lock(&lock);
    rebuild_locked();
    jbuf_kv_bool(j, "loaded", any_loaded);
    jbuf_kv_int(j, "qsos", n_qsos);
    jbuf_kv_int(j, "confirmed", n_conf);
    jbuf_kv_int(j, "entities_worked", n_ent_worked);
    jbuf_kv_int(j, "entities_confirmed", n_ent_conf);
    jbuf_kv_str(j, "adif", cfg.adif[0] ? st_adif : "off");
    jbuf_kv_str(j, "lotw", cfg.lotw[0] ? st_lotw : "off");
    jbuf_kv_str(j, "n1mm", cfg.n1mm_port ? st_n1mm : "off");
    pthread_mutex_unlock(&lock);
    jbuf_raw(j, "}");
}
