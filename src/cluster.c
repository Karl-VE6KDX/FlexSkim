// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cluster.c
/// @brief See cluster.h.
#include "cluster.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "platform.h"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
// Up to CL_MAX connections at once (VE6KDX 15-Dec: for example the Reverse Beacon Network plus a DX Spider node).
#define CL_MAX 4
static struct cl {
    char host[128], state[160], last[96];
    long nspots;
    _Atomic unsigned gen;
} cls[CL_MAX];
static char login[16];
static cluster_fn cb;
static _Atomic bool started;

/// Case-blind strstr (MinGW has no strcasestr).
static const char *ci_strstr(const char *h, const char *n) {
    const size_t l = strlen(n);
    for (; *h; ++h)
        if (!strncasecmp(h, n, l)) return h;
    return NULL;
}

// ---------- parsing ----------
int cluster_parse(const char *line, struct cluster_spot *s) {
    while (*line == '\a' || *line == '\r' || *line == ' ') ++line;
    if (strncasecmp(line, "DX de ", 6)) return -1;
    memset(s, 0, sizeof(*s));
    const char *p = line + 6;
    while (*p == ' ') ++p;
    size_t k = 0;
    while (*p && *p != ':' && *p != ' ' && k + 1 < sizeof(s->spotter)) s->spotter[k++] = *p++;
    s->spotter[k] = '\0';
    while (*p && *p != ':') ++p;
    if (*p != ':') return -1;
    ++p;
    char *e;
    const double khz = strtod(p, &e);
    if (e == p || khz < 100 || khz > 1.0e7) return -1;
    s->mhz = khz / 1000.0;
    p = e;
    while (*p == ' ') ++p;
    k = 0;
    while (*p && *p != ' ' && k + 1 < sizeof(s->call)) s->call[k++] = (char) toupper((unsigned char) *p++);
    s->call[k] = '\0';
    if (k < 3) return -1;
    while (*p == ' ') ++p;
    // the rest: comment, then HHMMZ (and sometimes a locator)
    char rest[160];
    snprintf(rest, sizeof(rest), "%s", p);
    size_t l = strlen(rest);
    while (l && isspace((unsigned char) rest[l - 1])) rest[--l] = '\0';
    char *z = NULL;
    for (char *q = rest; *q; ++q)
        if (isdigit((unsigned char) q[0]) && isdigit((unsigned char) q[1]) && isdigit((unsigned char) q[2]) &&
            isdigit((unsigned char) q[3]) && (q[4] == 'Z' || q[4] == 'z') && (q == rest || q[-1] == ' '))
            z = q;
    const time_t now = time(NULL);
    s->t = (int64_t) now;
    if (z) {
        const int hh = (z[0] - '0') * 10 + (z[1] - '0'), mm = (z[2] - '0') * 10 + (z[3] - '0');
        struct tm tm;
        gmtime_r(&now, &tm);
        const int nowm = tm.tm_hour * 60 + tm.tm_min, sm = hh * 60 + mm;
        int d = nowm - sm;
        if (d < -720) d += 1440; // spot time before midnight, now after
        if (d >= 0 && d < 120) s->t = (int64_t) now - d * 60 - tm.tm_sec;
        *z = '\0';
    }
    l = strlen(rest);
    while (l && isspace((unsigned char) rest[l - 1])) rest[--l] = '\0';
    snprintf(s->comment, sizeof(s->comment), "%.47s", rest);
    snprintf(s->mode, sizeof(s->mode), "%s", cluster_mode_guess(s->mhz, s->comment));
    return 0;
}

static bool has_word(const char *text, const char *w) {
    const size_t n = strlen(w);
    for (const char *p = text; (p = ci_strstr(p, w)) != NULL; p += n) {
        const bool a = p == text || !isalnum((unsigned char) p[-1]);
        const bool b = !isalnum((unsigned char) p[n]);
        if (a && b) return true;
    }
    return false;
}

const char *cluster_mode_guess(double mhz, const char *comment) {
    static const char *words[] = {"FT8", "FT4", "CW", "RTTY", "SSB", "USB", "LSB", "AM", "FM", "PSK31", "PSK", "JT65",
                                  "JS8", "WSPR", "FST4", "Q65", "MSK144", "SSTV", NULL};
    for (int i = 0; words[i]; ++i)
        if (comment && has_word(comment, words[i])) {
            if (!strcmp(words[i], "USB") || !strcmp(words[i], "LSB")) return "SSB";
            if (!strcmp(words[i], "PSK31")) return "PSK";
            return words[i];
        }
    static const double ft8[] = {1.840, 3.573, 5.357, 7.074, 10.136, 14.074, 18.100, 21.074, 24.915, 28.074, 50.313, 0};
    static const double ft4[] = {3.575, 7.0475, 10.140, 14.080, 18.104, 21.140, 24.919, 28.180, 50.318, 0};
    for (int i = 0; ft8[i] > 0; ++i)
        if (mhz >= ft8[i] - 0.0002 && mhz <= ft8[i] + 0.0032) return "FT8";
    for (int i = 0; ft4[i] > 0; ++i)
        if (mhz >= ft4[i] - 0.0002 && mhz <= ft4[i] + 0.0032) return "FT4";
    // CW below these (IARU region 2 practice), phone above; 30 m has no phone
    static const struct { double lo, cw_top, hi; } plan[] = {
        {1.8, 1.843, 2.0},     {3.5, 3.600, 4.0},     {5.3, 5.3545, 5.45},  {7.0, 7.040, 7.3},     {10.1, 10.15, 10.15},
        {14.0, 14.070, 14.35}, {18.068, 18.095, 18.168}, {21.0, 21.070, 21.45}, {24.89, 24.915, 24.99},
        {28.0, 28.070, 29.7},  {50.0, 50.100, 54.0},
    };
    for (size_t i = 0; i < sizeof(plan) / sizeof(plan[0]); ++i)
        if (mhz >= plan[i].lo && mhz <= plan[i].hi) {
            if (mhz < plan[i].cw_top) return "CW";
            if (plan[i].hi - plan[i].cw_top < 0.001) return "CW";
            if (mhz < plan[i].cw_top + 0.030 && mhz < 28.3) return "DIGI"; // RTTY/PSK area
            return "SSB";
        }
    return "";
}

// ---------- connection ----------
static void set_state(struct cl *X, const char *s) {
    pthread_mutex_lock(&lock);
    snprintf(X->state, sizeof(X->state), "%s", s);
    pthread_mutex_unlock(&lock);
}

static int tcp_connect(const char *h, int port) {
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    if (getaddrinfo(h, ps, &hints, &res) != 0 || !res) return -1;
    int fd = (int) socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (!sock_valid(fd)) { freeaddrinfo(res); return -1; }
    if (connect(fd, res->ai_addr, (socklen_t) res->ai_addrlen) != 0) {
        sock_close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static void sleep_gen(struct cl *X, int s, unsigned g) {
    for (int i = 0; i < s * 10 && atomic_load(&X->gen) == g; ++i) {
        const struct timespec ts = {0, 100 * 1000000L};
        nanosleep(&ts, NULL);
    }
}

static void *cluster_main(void *arg) {
    struct cl *X = arg;
    int backoff = 15;
    for (;;) {
        const unsigned g = atomic_load(&X->gen);
        char h[128], call[16];
        pthread_mutex_lock(&lock);
        snprintf(h, sizeof(h), "%s", X->host);
        snprintf(call, sizeof(call), "%s", login);
        pthread_mutex_unlock(&lock);
        if (!h[0] || !call[0]) {
            set_state(X, h[0] ? "needs your callsign (Settings > Reporting)" : "off");
            sleep_gen(X, 3600, g);
            continue;
        }
        int port = 23;
        char *c = strrchr(h, ':');
        if (c) { port = atoi(c + 1); *c = '\0'; }
        char msg[200];
        snprintf(msg, sizeof(msg), "connecting to %s port %d", h, port);
        set_state(X, msg);
        const int fd = tcp_connect(h, port);
        if (fd < 0) {
            snprintf(msg, sizeof(msg), "can't connect to %s port %d, retry in %d s", h, port, backoff);
            set_state(X, msg);
            fprintf(stderr, "[cluster] %s\n", msg);
            sleep_gen(X, backoff, g);
            if (backoff < 300) backoff *= 2;
            continue;
        }
        fprintf(stderr, "[cluster] connected to %s:%d\n", h, port);
        sock_set_rcvtimeo(fd, 1000);
        char line[512];
        size_t ll = 0;
        bool sent_login = false;
        const time_t t0 = time(NULL);
        time_t last_rx = t0;
        long got = 0;
        while (atomic_load(&X->gen) == g) {
            unsigned char buf[2048];
            const long n = (long) recv(fd, (char *) buf, sizeof(buf), 0);
            const time_t now = time(NULL);
            if (n == 0) break;
            if (n < 0) {
#ifdef _WIN32
                const int e = WSAGetLastError();
                if (e != WSAETIMEDOUT && e != WSAEWOULDBLOCK) break;
#else
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
#endif
                // no prompt seen: send the call anyway after 5 s; keep the link alive every 10 minutes
                if (!sent_login && now - t0 >= 5) {
                    char out[32];
                    const int k = snprintf(out, sizeof(out), "%s\r\n", call);
                    send(fd, out, k, MSG_NOSIGNAL);
                    sent_login = true;
                }
                if (now - last_rx > 600) {
                    send(fd, "\r\n", 2, MSG_NOSIGNAL);
                    last_rx = now;
                }
                if (now - last_rx > 1800) break;
                continue;
            }
            last_rx = now;
            for (long i = 0; i < n; ++i) {
                unsigned char ch = buf[i];
                if (ch == 255 && i + 2 < n) { // telnet option: refuse it
                    const unsigned char cmd = buf[i + 1], opt = buf[i + 2];
                    if (cmd == 251 || cmd == 253) {
                        const unsigned char r[3] = {255, (unsigned char) (cmd == 251 ? 254 : 252), opt};
                        send(fd, (const char *) r, 3, MSG_NOSIGNAL);
                    }
                    i += 2;
                    continue;
                }
                if (ch == '\r') continue;
                if (ch == '\n' || ll + 1 >= sizeof(line)) {
                    line[ll] = '\0';
                    ll = 0;
                    struct cluster_spot s;
                    if (cluster_parse(line, &s) == 0) {
                        got++;
                        pthread_mutex_lock(&lock);
                        X->nspots++;
                        snprintf(X->last, sizeof(X->last), "%s %.1f by %s", s.call, s.mhz * 1000.0, s.spotter);
                        cluster_fn f = cb;
                        pthread_mutex_unlock(&lock);
                        if (f) f(&s);
                    }
                    if (ch != '\n') line[ll++] = (char) ch;
                    continue;
                }
                line[ll++] = (char) ch;
            }
            // login prompt (no newline after it)
            line[ll] = '\0';
            if (!sent_login && (ci_strstr(line, "login") || ci_strstr(line, "call") || ci_strstr(line, "enter"))) {
                char out[32];
                const int k = snprintf(out, sizeof(out), "%s\r\n", call);
                send(fd, out, k, MSG_NOSIGNAL);
                sent_login = true;
                fprintf(stderr, "[cluster] logged in as %s\n", call);
            }
            if (got > 0) {
                backoff = 15;
                snprintf(msg, sizeof(msg), "connected to %s as %s", h, call);
                set_state(X, msg);
            } else if (sent_login) {
                snprintf(msg, sizeof(msg), "connected to %s as %s, waiting for spots", h, call);
                set_state(X, msg);
            }
        }
        sock_close(fd);
        if (atomic_load(&X->gen) != g) continue;
        snprintf(msg, sizeof(msg), "%s closed the connection, retry in %d s", h, backoff);
        set_state(X, msg);
        fprintf(stderr, "[cluster] %s\n", msg);
        sleep_gen(X, backoff, g);
        if (backoff < 300) backoff *= 2;
    }
    return NULL;
}

void cluster_start(const char *hostlist, const char *call, cluster_fn on_spot) {
    char hs[CL_MAX][128] = {{0}};
    char tmp[400];
    snprintf(tmp, sizeof(tmp), "%s", hostlist);
    int n = 0;
    for (char *save = NULL, *t = strtok_r(tmp, ", ;", &save); t && n < CL_MAX; t = strtok_r(NULL, ", ;", &save))
        snprintf(hs[n++], sizeof(hs[0]), "%s", t);
    pthread_mutex_lock(&lock);
    const bool new_login = strcmp(login, call) != 0;
    snprintf(login, sizeof(login), "%s", call);
    cb = on_spot;
    // A host that is already connected keeps its connection (and its slot); new hosts take the slots left over.
    char want[CL_MAX][128] = {{0}};
    bool taken[CL_MAX] = {false}, placed[CL_MAX] = {false};
    for (int k = 0; k < n; ++k)
        for (int i = 0; i < CL_MAX; ++i)
            if (!taken[i] && !strcmp(cls[i].host, hs[k])) {
                snprintf(want[i], sizeof(want[i]), "%s", hs[k]);
                taken[i] = placed[k] = true;
                break;
            }
    for (int k = 0; k < n; ++k) {
        if (placed[k]) continue;
        for (int i = 0; i < CL_MAX; ++i)
            if (!taken[i]) {
                snprintf(want[i], sizeof(want[i]), "%s", hs[k]);
                taken[i] = true;
                break;
            }
    }
    for (int i = 0; i < CL_MAX; ++i) {
        if (new_login || strcmp(cls[i].host, want[i])) {
            if (strcmp(cls[i].host, want[i])) { cls[i].nspots = 0; cls[i].last[0] = '\0'; }
            snprintf(cls[i].host, sizeof(cls[i].host), "%s", want[i]);
            if (!want[i][0]) snprintf(cls[i].state, sizeof(cls[i].state), "off");
            atomic_fetch_add(&cls[i].gen, 1);
        }
    }
    pthread_mutex_unlock(&lock);
    if (atomic_exchange(&started, true)) return;
    for (int i = 0; i < CL_MAX; ++i) {
        pthread_t t;
        if (pthread_create(&t, NULL, cluster_main, &cls[i]) == 0) pthread_detach(t);
    }
}

void cluster_json(struct jbuf *j) {
    jbuf_key(j, "cluster");
    jbuf_raw(j, "{");
    pthread_mutex_lock(&lock);
    char hosts[600] = "", states[600] = "", last[96] = "";
    long total = 0;
    for (int i = 0; i < CL_MAX; ++i) {
        if (!cls[i].host[0]) continue;
        size_t l = strlen(hosts);
        snprintf(hosts + l, sizeof(hosts) - l, "%s%s", l ? ", " : "", cls[i].host);
        l = strlen(states);
        snprintf(states + l, sizeof(states) - l, "%s%s (%ld spots)", l ? "; " : "", cls[i].state, cls[i].nspots);
        total += cls[i].nspots;
        if (cls[i].last[0]) snprintf(last, sizeof(last), "%s", cls[i].last);
    }
    jbuf_kv_str(j, "host", hosts);
    jbuf_kv_str(j, "state", states);
    jbuf_kv_int(j, "spots", total);
    jbuf_kv_str(j, "last", last);
    jbuf_key(j, "list");
    jbuf_raw(j, "[");
    for (int i = 0; i < CL_MAX; ++i) {
        if (!cls[i].host[0]) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "host", cls[i].host);
        jbuf_kv_str(j, "state", cls[i].state);
        jbuf_kv_int(j, "spots", cls[i].nspots);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&lock);
    jbuf_raw(j, "}");
}
