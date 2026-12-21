// SPDX-License-Identifier: GPL-3.0-or-later
/// @file ag.c
/// @brief 4O3A Antenna Genius control, see ag.h.
#include "ag.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "platform.h"

#define AG_PORT 9007

struct agport {
    bool have;                 // status seen
    int autom, band, rxant, txant, tx, inhibit;
    char source[12];
    bool bound;                // AG's Flex binding read
    char serial[48], input[8]; // binding: radio serial, radio antenna input
    // OctoSkim's side
    bool ours;                 // OctoSkim set this port (and must hand it back)
    int saved_auto;
    char saved_source[16];
    char use_input[8];         // the radio input this port feeds for OctoSkim ("" = not ours)
    char bands[64];            // bands OctoSkim has on that input ("20m+17m")
    char why[160];             // what OctoSkim did or why not
    time_t last_set;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    bool on;
    char host[128], map[64], dir[512];
    ag_usage_fn usage;
    _Atomic unsigned gen;
    bool started;
    // connection
    char state[200], ip[128], name[48], version[24];
    char radio_serial[48];     // the radio OctoSkim is on (from the last look)
    int nports;
    struct ag_band bands[AG_MAX_BANDS];
    int nb;
    struct ag_ant ants[AG_MAX_ANTS];
    int na;
    struct agport port[2];
    int fd;
    int seq;
    int flex_seq[2];
} A = {.fd = -1, .nports = 2};

const char *ag_field(const char *line, const char *key) {
    static _Thread_local char out[64];
    const size_t kl = strlen(key);
    for (const char *p = line; (p = strstr(p, key)); p += kl) {
        if ((p == line || p[-1] == ' ' || p[-1] == '|') && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t n = strcspn(v, " \r\n");
            if (n >= sizeof(out)) n = sizeof(out) - 1;
            memcpy(out, v, n);
            out[n] = '\0';
            return out;
        }
    }
    return NULL;
}

static int band_of(const struct ag_band *b, int nb, double mhz) {
    for (int i = 0; i < nb; ++i)
        if (b[i].id > 0 && b[i].hi > b[i].lo && mhz >= b[i].lo - 1e-6 && mhz <= b[i].hi + 1e-6) return b[i].id;
    return 0;
}

static const char *band_name(const struct ag_band *b, int nb, int id) {
    for (int i = 0; i < nb; ++i) if (b[i].id == id) return b[i].name;
    return "?";
}

int ag_pick(const struct ag_band *b, int nb, const struct ag_ant *a, int na, const double *mhz, int n, uint32_t busy,
            int *band, int *ant, char *why, size_t why_len) {
    *band = 0, *ant = 0;
    if (why_len) why[0] = '\0';
    int cnt[16] = {0};
    for (int i = 0; i < n; ++i) {
        const int id = band_of(b, nb, mhz[i]);
        if (id > 0 && id < 16) cnt[id]++;
    }
    int nbands = 0, top = 0, total = 0;
    uint16_t want = 0;
    for (int id = 1; id < 16; ++id)
        if (cnt[id]) {
            nbands++, total += cnt[id], want |= (uint16_t) (1u << id);
            if (!top || cnt[id] > cnt[top]) top = id;
        }
    if (!nbands) {
        snprintf(why, why_len, "none of its frequencies is in a band set up in the Antenna Genius");
        return 0;
    }
    if (nbands == 1) {
        *band = top;
        snprintf(why, why_len, "%s: the Antenna Genius picks its antenna for that band", band_name(b, nb, top));
        return total;
    }
    // Several bands on one input: one antenna has to serve them all, so pick the one whose RX bands cover the most
    // of OctoSkim's slices and streams (ties: the one covering fewer other bands, then the lower number).
    int best = -1, best_cov = 0, best_extra = 99;
    for (int i = 0; i < na; ++i) {
        if (a[i].id <= 0 || a[i].id > 31 || (busy & (1u << a[i].id))) continue;
        int cov = 0;
        for (int id = 1; id < 16; ++id) if (cnt[id] && (a[i].rx & (1u << id))) cov += cnt[id];
        int extra = 0;
        for (int id = 1; id < 16; ++id) if ((a[i].rx & (1u << id)) && !(want & (1u << id))) extra++;
        if (cov > best_cov || (cov == best_cov && cov > 0 && extra < best_extra)) best = i, best_cov = cov, best_extra = extra;
    }
    char list[64] = "";
    for (int id = 1; id < 16; ++id)
        if (cnt[id]) snprintf(list + strlen(list), sizeof(list) - strlen(list), "%s%s", list[0] ? "+" : "", band_name(b, nb, id));
    if (best < 0) {
        *band = top;
        snprintf(why, why_len, "%s: no free antenna receives any of them, the Antenna Genius picks one for %s", list,
                 band_name(b, nb, top));
        return cnt[top];
    }
    // the band to report to the AG: the busiest one the antenna covers
    int bt = 0;
    for (int id = 1; id < 16; ++id)
        if (cnt[id] && (a[best].rx & (1u << id)) && (!bt || cnt[id] > cnt[bt])) bt = id;
    *band = bt, *ant = a[best].id;
    if (best_cov == total) snprintf(why, why_len, "%s: %s receives all of them", list, a[best].name);
    else snprintf(why, why_len, "%s: %s receives %d of the %d (no free antenna covers all)", list, a[best].name, best_cov, total);
    return best_cov;
}

// ---------------------------------------------------------------------------------------------------------------

static void set_state(const char *s) {
    pthread_mutex_lock(&lock);
    if (strcmp(A.state, s)) fprintf(stderr, "[ag] %s\n", s);
    snprintf(A.state, sizeof(A.state), "%s", s);
    pthread_mutex_unlock(&lock);
}

static void sleep_gen(int s, unsigned g) {
    for (int i = 0; i < s * 10 && atomic_load(&A.gen) == g; ++i) {
        const struct timespec ts = {0, 100 * 1000000L};
        nanosleep(&ts, NULL);
    }
}

/// Sends one command (lock held or not: only the AG thread and ag_stop write). Returns its sequence number.
static int send_cmd(int fd, const char *cmd) {
    if (fd < 0) return -1;
    if (++A.seq > 255) A.seq = 1;
    char out[256];
    const int k = snprintf(out, sizeof(out), "C%d|%s\r\n", A.seq, cmd);
    send(fd, out, k, MSG_NOSIGNAL);
    return A.seq;
}

static void saved_path(char *out, size_t len) { snprintf(out, len, "%s%cag_saved.txt", A.dir, OCTOSKIM_PATH_SEP); }

/// Remembers the band sources OctoSkim must hand back, so a crash or power cut can't leave the AG in MANUAL.
static void save_saved(void) {
    char p[600];
    saved_path(p, sizeof(p));
    bool any = false;
    for (int i = 0; i < 2; ++i) any |= A.port[i].ours;
    if (!any) { remove(p); return; }
    FILE *f = fopen(p, "w");
    if (!f) return;
    for (int i = 0; i < 2; ++i)
        if (A.port[i].ours) fprintf(f, "%d auto=%d source=%s\n", i + 1, A.port[i].saved_auto, A.port[i].saved_source);
    fclose(f);
}

static bool saved_exists(void) {
    char p[600];
    saved_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (f) fclose(f);
    return f != NULL;
}

static void load_saved(void) {
    char p[600], line[128];
    saved_path(p, sizeof(p));
    FILE *f = fopen(p, "r");
    if (!f) return;
    while (fgets(line, sizeof(line), f)) {
        const int id = atoi(line);
        if (id < 1 || id > 2) continue;
        struct agport *P = &A.port[id - 1];
        const char *v = ag_field(line, "auto");
        P->saved_auto = v ? atoi(v) : 1;
        v = ag_field(line, "source");
        snprintf(P->saved_source, sizeof(P->saved_source), "%s", v ? v : "AUTO");
        P->ours = true; // hand it back (or keep it) on the next look
    }
    fclose(f);
    fprintf(stderr, "[ag] found band sources to hand back from the last run\n");
}

static void release(int fd, int i, const char *why) {
    struct agport *P = &A.port[i];
    if (P->ours) {
        char cmd[96];
        snprintf(cmd, sizeof(cmd), "port set %d auto=%d source=%s", i + 1, P->saved_auto,
                 P->saved_source[0] ? P->saved_source : "AUTO");
        send_cmd(fd, cmd);
        fprintf(stderr, "[ag] port %c handed back (%s): %s\n", 'A' + i, cmd + 11, why);
        P->ours = false;
        save_saved();
    }
    snprintf(P->why, sizeof(P->why), "%s", why);
}

static void parse_port(const char *body) { // "port 1 auto=1 source=AUTO band=0 rxant=0 txant=0 tx=0 inhibit=0"
    const int id = atoi(body + 5);
    if (id < 1 || id > 2) return;
    struct agport *P = &A.port[id - 1];
    const char *v;
    if ((v = ag_field(body, "auto"))) P->autom = atoi(v);
    if ((v = ag_field(body, "source"))) snprintf(P->source, sizeof(P->source), "%s", v);
    if ((v = ag_field(body, "band"))) P->band = atoi(v);
    if ((v = ag_field(body, "rxant"))) P->rxant = atoi(v);
    if ((v = ag_field(body, "txant"))) P->txant = atoi(v);
    if ((v = ag_field(body, "tx"))) P->tx = atoi(v);
    if ((v = ag_field(body, "inhibit"))) P->inhibit = atoi(v);
    P->have = true;
}

static void on_line(int fd, char *line) {
    if (line[0] != 'R' && line[0] != 'S') return;
    const int seq = atoi(line + 1);
    char *p1 = strchr(line, '|');
    if (!p1) return;
    char *body = p1 + 1;
    unsigned code = 0;
    if (line[0] == 'R') {
        code = (unsigned) strtoul(body, NULL, 16);
        char *p2 = strchr(body, '|');
        body = p2 ? p2 + 1 : body + strlen(body);
        if (code) { fprintf(stderr, "[ag] command %d refused (0x%X) %s\n", seq, code, body); return; }
    }
    pthread_mutex_lock(&lock);
    if (!strncmp(body, "antenna reload", 14)) {
        A.na = 0;
        pthread_mutex_unlock(&lock);
        send_cmd(fd, "antenna list");
        return;
    }
    if (!strncmp(body, "antenna ", 8) && isdigit((unsigned char) body[8]) && A.na < AG_MAX_ANTS) {
        const int id = atoi(body + 8);
        int k = 0;
        while (k < A.na && A.ants[k].id != id) k++;
        if (k == A.na) A.na++;
        struct ag_ant *a = &A.ants[k];
        a->id = id;
        const char *v;
        if ((v = ag_field(body, "name"))) {
            snprintf(a->name, sizeof(a->name), "%s", v);
            for (char *c = a->name; *c; ++c) if (*c == '_') *c = ' ';
        }
        if ((v = ag_field(body, "rx"))) a->rx = (uint16_t) strtoul(v, NULL, 16);
        if ((v = ag_field(body, "tx"))) a->tx = (uint16_t) strtoul(v, NULL, 16);
    } else if (!strncmp(body, "band ", 5) && isdigit((unsigned char) body[5]) && A.nb < AG_MAX_BANDS) {
        const int id = atoi(body + 5);
        int k = 0;
        while (k < A.nb && A.bands[k].id != id) k++;
        if (k == A.nb) A.nb++;
        struct ag_band *b = &A.bands[k];
        b->id = id;
        const char *v;
        if ((v = ag_field(body, "name"))) snprintf(b->name, sizeof(b->name), "%s", v);
        if ((v = ag_field(body, "freq_start"))) b->lo = atof(v);
        if ((v = ag_field(body, "freq_stop"))) b->hi = atof(v);
    } else if (!strncmp(body, "port ", 5)) {
        parse_port(body);
    } else if (line[0] == 'R' && (seq == A.flex_seq[0] || seq == A.flex_seq[1]) && ag_field(body, "serial")) {
        struct agport *P = &A.port[seq == A.flex_seq[0] ? 0 : 1];
        const char *v = ag_field(body, "serial");
        snprintf(P->serial, sizeof(P->serial), "%s", v ? v : "");
        v = ag_field(body, "ant");
        snprintf(P->input, sizeof(P->input), "%s", v ? v : "");
        if (!strcmp(P->input, "XVRT")) snprintf(P->input, sizeof(P->input), "XVTR");
        P->bound = P->serial[0] != '\0';
    }
    pthread_mutex_unlock(&lock);
}

static bool same_serial(const char *a, const char *b) {
    // the AG and the radio may write the serial with or without dashes
    while (*a && *b) {
        while (*a == '-' || *a == ' ') a++;
        while (*b == '-' || *b == ' ') b++;
        if (toupper((unsigned char) *a) != toupper((unsigned char) *b)) return false;
        if (*a) a++, b++;
    }
    while (*a == '-' || *a == ' ') a++;
    while (*b == '-' || *b == ' ') b++;
    return !*a && !*b;
}

/// The input this port feeds for OctoSkim: the AG's own Flex binding (only if it's this radio), else the map setting.
static void port_input(int i, const char *serial, char *out, size_t len, char *why, size_t wl) {
    struct agport *P = &A.port[i];
    out[0] = '\0';
    if (P->bound) {
        if (serial[0] && same_serial(P->serial, serial)) snprintf(out, len, "%s", P->input);
        else snprintf(why, wl, "bound to another radio (%s) in the Antenna Genius", P->serial);
        return;
    }
    char key[4] = {(char) ('A' + i), '=', 0};
    const char *m = strstr(A.map, key);
    if (m) {
        m += 2;
        size_t n = strcspn(m, ", ");
        if (n >= len) n = len - 1;
        memcpy(out, m, n);
        out[n] = '\0';
        if (!strcasecmp(out, "off") || !strcasecmp(out, "auto")) out[0] = '\0';
    }
    if (!out[0]) snprintf(why, wl, "not bound to a radio in the Antenna Genius (set its Flex port in the AG app, or "
                                   "pick the input in OctoSkim's Settings)");
}

static void evaluate(int fd) {
    struct ag_input in[6];
    char serial[48] = "";
    ag_usage_fn u = A.usage;
    const int ni = u ? u(in, 6, serial, sizeof(serial)) : -1;
    pthread_mutex_lock(&lock);
    snprintf(A.radio_serial, sizeof(A.radio_serial), "%s", ni >= 0 ? serial : "");
    const time_t now = time(NULL);
    for (int i = 0; i < A.nports && i < 2; ++i) {
        struct agport *P = &A.port[i];
        if (!P->have) continue;
        char input[8], why[160] = "";
        if (!A.on) {
            P->use_input[0] = P->bands[0] = '\0';
            release(fd, i, "Antenna Genius control is off");
            continue;
        }
        if (ni < 0) {
            P->use_input[0] = P->bands[0] = '\0';
            release(fd, i, "OctoSkim isn't running");
            continue;
        }
        port_input(i, serial, input, sizeof(input), why, sizeof(why));
        if (i == 1 && input[0] && !strcasecmp(A.port[0].use_input, input)) {
            // one radio input is one coax: only one AG port can feed it
            snprintf(why, sizeof(why), "port A already feeds %s; one radio input can only have one port (check the AG's "
                                       "Flex settings, or OctoSkim's Settings)", input);
            input[0] = '\0';
        }
        snprintf(P->use_input, sizeof(P->use_input), "%s", input);
        P->bands[0] = '\0';
        if (!input[0]) { release(fd, i, why); continue; }
        const struct ag_input *x = NULL;
        for (int k = 0; k < ni; ++k) if (!strcasecmp(in[k].input, input)) x = &in[k];
        if (!x || !x->n) { snprintf(why, sizeof(why), "OctoSkim has nothing on %s", input); release(fd, i, why); continue; }
        for (int k = 0; k < x->n; ++k) {
            const char *bn = band_name(A.bands, A.nb, band_of(A.bands, A.nb, x->mhz[k]));
            if (!strstr(P->bands, bn) && strlen(P->bands) + strlen(bn) + 2 < sizeof(P->bands))
                snprintf(P->bands + strlen(P->bands), sizeof(P->bands) - strlen(P->bands), "%s%s", P->bands[0] ? "+" : "", bn);
        }
        if (x->foreign) {
            snprintf(why, sizeof(why), "a SmartSDR slice also uses %s, so the Antenna Genius follows the radio", input);
            release(fd, i, why);
            continue;
        }
        if (P->tx) { snprintf(P->why, sizeof(P->why), "transmitting: left alone"); continue; }
        // antennas the other port holds can't be used here (the AG never connects one antenna to both ports)
        const struct agport *O = &A.port[1 - i];
        uint32_t busy = 0;
        if (O->have) {
            if (O->rxant > 0 && O->rxant < 32) busy |= 1u << O->rxant;
            if (O->txant > 0 && O->txant < 32) busy |= 1u << O->txant;
        }
        int band, ant;
        if (!ag_pick(A.bands, A.nb, A.ants, A.na, x->mhz, x->n, busy, &band, &ant, why, sizeof(why))) {
            release(fd, i, why);
            continue;
        }
        snprintf(P->why, sizeof(P->why), "%s", why);
        if (!P->ours) {
            P->saved_auto = P->autom;
            snprintf(P->saved_source, sizeof(P->saved_source), "%s", P->source[0] ? P->source : "AUTO");
            P->ours = true;
            save_saved();
        }
        const bool src_ok = !P->autom && !strcasecmp(P->source, "MANUAL");
        if (src_ok && P->band == band && (!ant || P->rxant == ant)) continue;
        if (now - P->last_set < 3) continue;
        char cmd[128];
        int k = snprintf(cmd, sizeof(cmd), "port set %d auto=0 source=MANUAL band=%d", i + 1, band);
        if (ant) snprintf(cmd + k, sizeof(cmd) - (size_t) k, " rxant=%d", ant);
        send_cmd(fd, cmd);
        P->last_set = now;
        // count it as done now, so the other port doesn't ask for the same antenna before the AG's status arrives
        P->autom = 0, P->band = band;
        snprintf(P->source, sizeof(P->source), "MANUAL");
        if (ant) P->rxant = ant;
        fprintf(stderr, "[ag] port %c (%s): %s\n", 'A' + i, input, why);
    }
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
    if (connect(fd, res->ai_addr, (socklen_t) res->ai_addrlen) != 0) { sock_close(fd); fd = -1; }
    freeaddrinfo(res);
    return fd;
}

/// Listens a few seconds for the AG's UDP broadcast. Returns true and the address (and name) if one was heard.
static bool discover(char *ip, size_t len, int *port) {
    int fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
    if (!sock_valid(fd)) return false;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const void *) &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons(AG_PORT);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    bool ok = false;
    if (bind(fd, (struct sockaddr *) &a, sizeof(a)) == 0) {
        sock_set_rcvtimeo(fd, 500);
        for (int k = 0; k < 8 && !ok; ++k) {
            char buf[600];
            const long n = (long) recv(fd, buf, sizeof(buf) - 1, 0);
            if (n <= 3) continue;
            buf[n] = '\0';
            if (strncmp(buf, "AG ", 3) != 0) continue;
            const char *v = ag_field(buf, "ip");
            if (!v) continue;
            snprintf(ip, len, "%s", v);
            v = ag_field(buf, "port");
            *port = v ? atoi(v) : AG_PORT;
            pthread_mutex_lock(&lock);
            if ((v = ag_field(buf, "name"))) snprintf(A.name, sizeof(A.name), "%s", v);
            if ((v = ag_field(buf, "ports"))) A.nports = atoi(v) == 1 ? 1 : 2;
            pthread_mutex_unlock(&lock);
            ok = true;
        }
    }
    sock_close(fd);
    return ok;
}

static void *ag_main(void *arg) {
    (void) arg;
    int backoff = 10;
    for (;;) {
        const unsigned g = atomic_load(&A.gen);
        pthread_mutex_lock(&lock);
        const bool on = A.on;
        char host[128];
        snprintf(host, sizeof(host), "%s", A.host);
        pthread_mutex_unlock(&lock);
        if (!on && !saved_exists()) { set_state("off"); sleep_gen(3600, g); continue; }
        int port = AG_PORT;
        char ip[128];
        if (host[0]) {
            snprintf(ip, sizeof(ip), "%s", host);
            char *c = strrchr(ip, ':');
            if (c) { port = atoi(c + 1); *c = '\0'; }
        } else {
            set_state("looking for an Antenna Genius on the network");
            if (!discover(ip, sizeof(ip), &port)) {
                set_state("no Antenna Genius heard on the network (enter its address in Settings), looking again");
                sleep_gen(20, g);
                continue;
            }
        }
        char msg[200];
        snprintf(msg, sizeof(msg), "connecting to %s", ip);
        set_state(msg);
        const int fd = tcp_connect(ip, port);
        if (fd < 0) {
            snprintf(msg, sizeof(msg), "can't connect to %s port %d, retry in %d s", ip, port, backoff);
            set_state(msg);
            sleep_gen(backoff, g);
            if (backoff < 120) backoff *= 2;
            continue;
        }
        sock_set_rcvtimeo(fd, 500);
        pthread_mutex_lock(&lock);
        snprintf(A.ip, sizeof(A.ip), "%s", ip);
        A.nb = A.na = 0;
        for (int i = 0; i < 2; ++i) {
            const bool ours = A.port[i].ours;
            const int sa = A.port[i].saved_auto;
            char ss[16];
            memcpy(ss, A.port[i].saved_source, sizeof(ss));
            memset(&A.port[i], 0, sizeof(A.port[i]));
            A.port[i].ours = ours, A.port[i].saved_auto = sa;
            memcpy(A.port[i].saved_source, ss, sizeof(ss));
        }
        A.fd = fd;
        pthread_mutex_unlock(&lock);
        load_saved();
        char line[1024];
        size_t ll = 0;
        bool hello = false, inited = false;
        time_t t0 = time(NULL), last_eval = 0, last_ping = t0, last_rx = t0;
        while (atomic_load(&A.gen) == g) {
            char buf[2048];
            const long n = (long) recv(fd, buf, sizeof(buf), 0);
            const time_t now = time(NULL);
            if (n == 0) break;
            if (n < 0) {
#ifdef _WIN32
                const int e = WSAGetLastError();
                if (e != WSAETIMEDOUT && e != WSAEWOULDBLOCK) break;
#else
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) break;
#endif
            } else {
                last_rx = now;
                for (long i = 0; i < n; ++i) {
                    const char ch = buf[i];
                    if (ch == '\r') continue;
                    if (ch != '\n' && ll + 1 < sizeof(line)) { line[ll++] = ch; continue; }
                    line[ll] = '\0';
                    ll = 0;
                    if (!hello && line[0] == 'V') {
                        hello = true;
                        pthread_mutex_lock(&lock);
                        snprintf(A.version, sizeof(A.version), "%.*s", (int) strcspn(line + 1, " "), line + 1);
                        pthread_mutex_unlock(&lock);
                        if (strstr(line, "AUTH")) break;
                        continue;
                    }
                    on_line(fd, line);
                }
                if (hello && strstr(line, "AUTH")) break;
            }
            if (!hello && now - t0 > 5) break;
            if (hello && !inited) {
                inited = true;
                backoff = 10;
                send_cmd(fd, "band list");
                send_cmd(fd, "antenna list");
                A.flex_seq[0] = send_cmd(fd, "flex get 1");
                A.flex_seq[1] = send_cmd(fd, "flex get 2");
                send_cmd(fd, "port get 1");
                send_cmd(fd, "port get 2");
                send_cmd(fd, "sub port all");
                snprintf(msg, sizeof(msg), "connected to %s at %s", A.name[0] ? A.name : "the Antenna Genius", ip);
                set_state(msg);
                last_eval = now; // give the lists a moment to arrive
            }
            if (inited && now - last_eval >= 2) {
                last_eval = now;
                evaluate(fd);
                if (!on && !saved_exists()) { // left over from a crash: handed back, now go quiet
                    const struct timespec ts = {0, 300 * 1000000L};
                    nanosleep(&ts, NULL);
                    break;
                }
            }
            if (inited && now - last_ping >= 10) { last_ping = now; send_cmd(fd, "ping"); }
            if (now - last_rx > 40) break;
        }
        const bool changed = atomic_load(&A.gen) != g;
        pthread_mutex_lock(&lock);
        const bool now_on = A.on;
        if (changed && !now_on) for (int i = 0; i < 2; ++i) release(fd, i, "Antenna Genius control switched off");
        A.fd = -1;
        pthread_mutex_unlock(&lock);
        if (changed) { const struct timespec ts = {0, 300 * 1000000L}; nanosleep(&ts, NULL); }
        sock_close(fd);
        if (changed || !on) continue;
        if (hello && strstr(line, "AUTH")) {
            set_state("the Antenna Genius asks for a password (remote connection): connect OctoSkim on its LAN instead");
            sleep_gen(300, g);
            continue;
        }
        snprintf(msg, sizeof(msg), "lost the Antenna Genius at %s, retry in %d s", ip, backoff);
        set_state(msg);
        sleep_gen(backoff, g);
        if (backoff < 120) backoff *= 2;
    }
    return NULL;
}

void ag_start(bool on, const char *host, const char *map, const char *dir, ag_usage_fn usage) {
    pthread_mutex_lock(&lock);
    const bool same = A.started && A.on == on && !strcmp(A.host, host ? host : "") && !strcmp(A.map, map ? map : "");
    A.on = on;
    snprintf(A.host, sizeof(A.host), "%s", host ? host : "");
    snprintf(A.map, sizeof(A.map), "%s", map ? map : "");
    if (dir) snprintf(A.dir, sizeof(A.dir), "%s", dir);
    A.usage = usage;
    const bool start = !A.started;
    A.started = true;
    pthread_mutex_unlock(&lock);
    if (start) {
        pthread_t t;
        if (pthread_create(&t, NULL, ag_main, NULL) == 0) pthread_detach(t);
    } else if (!same) {
        atomic_fetch_add(&A.gen, 1);
    }
}

void ag_stop(void) {
    pthread_mutex_lock(&lock);
    bool any = false;
    if (A.fd >= 0)
        for (int i = 0; i < 2; ++i) if (A.port[i].ours) { release(A.fd, i, "OctoSkim closed"); any = true; }
    pthread_mutex_unlock(&lock);
    if (any) { const struct timespec ts = {0, 400 * 1000000L}; nanosleep(&ts, NULL); }
}

void ag_json(struct jbuf *j) {
    pthread_mutex_lock(&lock);
    jbuf_key(j, "ag");
    jbuf_raw(j, "{");
    jbuf_kv_bool(j, "on", A.on);
    jbuf_kv_str(j, "state", A.state);
    jbuf_kv_str(j, "name", A.name);
    jbuf_kv_str(j, "ip", A.ip);
    jbuf_kv_str(j, "version", A.version);
    jbuf_key(j, "ports");
    jbuf_raw(j, "[");
    for (int i = 0; i < A.nports && i < 2; ++i) {
        const struct agport *P = &A.port[i];
        if (!P->have) continue;
        char nm[4] = {(char) ('A' + i), 0};
        jbuf_item_begin(j);
        jbuf_kv_str(j, "port", nm);
        jbuf_kv_bool(j, "ours", P->ours);
        jbuf_kv_str(j, "input", P->use_input);
        jbuf_kv_str(j, "bound", P->bound ? P->input : "");
        jbuf_kv_str(j, "serial", P->bound ? P->serial : "");
        jbuf_kv_bool(j, "this_radio", P->bound && A.radio_serial[0] && same_serial(P->serial, A.radio_serial));
        jbuf_kv_int(j, "autom", P->autom);
        jbuf_kv_int(j, "rxid", P->rxant);
        jbuf_kv_int(j, "txid", P->txant);
        jbuf_kv_str(j, "bands", P->bands);
        jbuf_kv_str(j, "source", P->source);
        jbuf_kv_str(j, "band", P->have ? band_name(A.bands, A.nb, P->band) : "");
        const char *rn = "", *tn = "";
        for (int k = 0; k < A.na; ++k) {
            if (A.ants[k].id == P->rxant) rn = A.ants[k].name;
            if (A.ants[k].id == P->txant) tn = A.ants[k].name;
        }
        jbuf_kv_str(j, "rxant", rn);
        jbuf_kv_str(j, "txant", tn);
        jbuf_kv_bool(j, "tx", P->tx != 0);
        jbuf_kv_str(j, "why", P->why);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_kv_str(j, "radio_serial", A.radio_serial);
    jbuf_key(j, "bands");
    jbuf_raw(j, "[");
    for (int k = 0; k < A.nb; ++k) {
        if (A.bands[k].id <= 0) continue;
        jbuf_item_begin(j);
        jbuf_kv_int(j, "id", A.bands[k].id);
        jbuf_kv_str(j, "name", A.bands[k].name);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_key(j, "ants");
    jbuf_raw(j, "[");
    for (int k = 0; k < A.na; ++k) {
        jbuf_item_begin(j);
        jbuf_kv_int(j, "id", A.ants[k].id);
        jbuf_kv_str(j, "name", A.ants[k].name);
        jbuf_kv_int(j, "rx", A.ants[k].rx);
        jbuf_kv_int(j, "tx", A.ants[k].tx);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_raw(j, "}");
    pthread_mutex_unlock(&lock);
}
