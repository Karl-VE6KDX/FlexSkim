// SPDX-License-Identifier: GPL-3.0-or-later
/// @file outfeed.c
/// @brief PSKReporter upload, CW Skimmer-style telnet spot port and WSJT-X-style UDP output. See outfeed.h.
#include "outfeed.h"

#include "platform.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#endif

#ifndef OCTOSKIM_VERSION
#define OCTOSKIM_VERSION "0"
#endif

static void sleep_ms(int ms) {
#ifdef _WIN32
    Sleep((DWORD) ms);
#else
    usleep((useconds_t) ms * 1000);
#endif
}

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static struct outfeed_cfg cfg;
static atomic_bool running, stop_req;
static pthread_t thr;
static char ranges[256] = "";

static double now_mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double) ts.tv_sec + ts.tv_nsec / 1e9;
}

static void set_nonblock(int fd) {
#ifdef _WIN32
    u_long on = 1;
    ioctlsocket((SOCKET) fd, FIONBIO, &on);
#else
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#endif
}

static int resolve_udp(const char *host, int port, struct sockaddr_storage *sa, socklen_t *salen) {
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    if (getaddrinfo(host, ps, &hints, &res) != 0 || !res) return -1;
    memcpy(sa, res->ai_addr, res->ai_addrlen);
    *salen = (socklen_t) res->ai_addrlen;
    freeaddrinfo(res);
    return 0;
}

// ****************************************
// PSKReporter (https://pskreporter.info/pskdev.html)
// ****************************************

#define PSK_HOST "report.pskreporter.info"
#define PSK_PORT 4739
#define PSK_MAXQ 400
#define PSK_REPEAT_S 1800 // same call/band/mode at most every 30 minutes (the page asks for 5 min at least, ideally 1 h)

static struct psk_rec {
    char call[16], grid[8], mode[8];
    uint32_t hz;
    int8_t snr;
    uint32_t t;
} pskq[PSK_MAXQ];
static int pskq_n;
static struct { char key[28]; int64_t t; } psk_seen[1024];
static uint64_t psk_sent, psk_packets, psk_dropped;
static int psk_fail_run; // sends that failed in a row (0 = last one worked)
static int64_t psk_last_ok; // unix time of the last good send
static uint32_t psk_seq, psk_obs;
static int psk_fd = -1;
static double psk_next, psk_tmpl_at;
static int psk_tmpl_left = 3;

static const char *band_of(double mhz) {
    static const struct { double lo, hi; const char *b; } t[] = {
        {0.135, 0.138, "2200"}, {0.472, 0.479, "630"}, {1.8, 2.0, "160"}, {3.5, 4.0, "80"},   {5.25, 5.45, "60"}, {7.0, 7.3, "40"},   {10.1, 10.15, "30"},
        {14.0, 14.35, "20"}, {18.068, 18.168, "17"}, {21.0, 21.45, "15"}, {24.89, 24.99, "12"}, {28.0, 29.7, "10"},
        {50.0, 54.0, "6"}};
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); ++i)
        if (mhz >= t[i].lo && mhz <= t[i].hi) return t[i].b;
    return "?";
}

/// Queues a report unless the same call/band/mode went out in the last PSK_REPEAT_S. Caller holds lk.
static void psk_queue(const char *call, const char *grid, const char *mode, double mhz, int snr, int64_t t) {
    if (!cfg.psk || !call[0]) return;
    char key[28];
    snprintf(key, sizeof(key), "%s/%s/%s", call, band_of(mhz), mode);
    int free_i = -1, old_i = 0, hit = -1;
    for (int i = 0; i < 1024; ++i) {
        if (!psk_seen[i].key[0]) { if (free_i < 0) free_i = i; continue; }
        if (!strcmp(psk_seen[i].key, key)) { hit = i; break; }
        if (psk_seen[i].t < psk_seen[old_i].t) old_i = i;
    }
    if (hit >= 0 && t - psk_seen[hit].t < PSK_REPEAT_S) return;
    const int k = hit >= 0 ? hit : free_i >= 0 ? free_i : old_i;
    snprintf(psk_seen[k].key, sizeof(psk_seen[k].key), "%s", key);
    psk_seen[k].t = t;
    if (pskq_n >= PSK_MAXQ) { psk_dropped++; return; }
    struct psk_rec *r = &pskq[pskq_n++];
    snprintf(r->call, sizeof(r->call), "%s", call);
    snprintf(r->grid, sizeof(r->grid), "%s", grid ? grid : "");
    snprintf(r->mode, sizeof(r->mode), "%s", mode);
    r->hz = (uint32_t) (mhz * 1e6 + 0.5);
    r->snr = (int8_t) (snr < -128 ? -128 : snr > 127 ? 127 : snr);
    r->t = (uint32_t) t;
}

struct wbuf { uint8_t b[1500]; size_t n; };
static void w8(struct wbuf *w, unsigned v) { if (w->n < sizeof(w->b)) w->b[w->n++] = (uint8_t) v; }
static void w16(struct wbuf *w, unsigned v) { w8(w, v >> 8); w8(w, v); }
static void w32(struct wbuf *w, uint32_t v) { w16(w, v >> 16); w16(w, v & 0xFFFF); }
static void wstr(struct wbuf *w, const char *s) {
    size_t l = strlen(s);
    if (l > 254) l = 254;
    w8(w, (unsigned) l);
    for (size_t i = 0; i < l; ++i) w8(w, (uint8_t) s[i]);
}
static void wpad_set(struct wbuf *w, size_t set_start) {
    while ((w->n - set_start) % 4) w8(w, 0);
    const size_t len = w->n - set_start;
    w->b[set_start + 2] = (uint8_t) (len >> 8);
    w->b[set_start + 3] = (uint8_t) len;
}
static void wfield(struct wbuf *w, unsigned id, unsigned len) { // enterprise 30351 field spec
    w16(w, 0x8000 | id);
    w16(w, len);
    w32(w, 30351);
}

/// Builds one datagram from up to `max` queued records; returns how many it took.
static int psk_build(struct wbuf *w, bool templates, int max) {
    w->n = 0;
    w16(w, 0x000A);
    w16(w, 0); // length, set below
    w32(w, (uint32_t) time(NULL));
    w32(w, psk_seq);
    w32(w, psk_obs);
    if (templates) {
        size_t s = w->n; // receiver: options template set
        w16(w, 3); w16(w, 0);
        w16(w, 0x9992); w16(w, 3); w16(w, 0);
        wfield(w, 2, 0xFFFF); // receiverCallsign
        wfield(w, 4, 0xFFFF); // receiverLocator
        wfield(w, 8, 0xFFFF); // decoderSoftware
        wpad_set(w, s);
        s = w->n; // sender: template set
        w16(w, 2); w16(w, 0);
        w16(w, 0x9993); w16(w, 7);
        wfield(w, 1, 0xFFFF); // senderCallsign
        wfield(w, 5, 4);      // frequency (Hz)
        wfield(w, 6, 1);      // sNR
        wfield(w, 10, 0xFFFF); // mode
        wfield(w, 3, 0xFFFF); // senderLocator
        wfield(w, 11, 1);     // informationSource
        w16(w, 150); w16(w, 4); // flowStartSeconds
        wpad_set(w, s);
    }
    size_t s = w->n;
    w16(w, 0x9992); w16(w, 0);
    char sw[48];
    snprintf(sw, sizeof(sw), "OctoSkim %s", OCTOSKIM_VERSION);
    wstr(w, cfg.call);
    wstr(w, cfg.grid);
    wstr(w, sw);
    wpad_set(w, s);
    s = w->n;
    w16(w, 0x9993); w16(w, 0);
    int k = 0;
    for (; k < max && k < pskq_n; ++k) {
        const struct psk_rec *r = &pskq[k];
        if (w->n + 48 > 1400) break;
        wstr(w, r->call);
        w32(w, r->hz);
        w8(w, (uint8_t) r->snr);
        wstr(w, r->mode);
        wstr(w, r->grid);
        w8(w, 1);
        w32(w, r->t);
    }
    wpad_set(w, s);
    w->b[2] = (uint8_t) (w->n >> 8);
    w->b[3] = (uint8_t) w->n;
    return k;
}

/// Sends what's queued (called from the feed thread with lk held). Returns records sent.
static int psk_flush(void) {
    if (!pskq_n || !cfg.call[0] || strlen(cfg.grid) < 4) return 0;
    // The name lookup can take a long time (no internet, slow DNS), so it's done without holding lk: everything else
    // (decoders queueing spots, the radio session, the web page) takes lk too. The address is kept for an hour.
    static struct sockaddr_storage sa;
    static socklen_t salen;
    static double resolved_at = -1e9;
    if (now_mono() - resolved_at > 3600) {
        struct sockaddr_storage nsa;
        socklen_t nlen;
        pthread_mutex_unlock(&lk);
        const int rc = resolve_udp(getenv("OCTOSKIM_PSK_HOST") ? getenv("OCTOSKIM_PSK_HOST") : PSK_HOST,
                                   getenv("OCTOSKIM_PSK_PORT") ? atoi(getenv("OCTOSKIM_PSK_PORT")) : PSK_PORT, &nsa, &nlen);
        pthread_mutex_lock(&lk);
        if (rc == 0) {
            sa = nsa;
            salen = nlen;
            resolved_at = now_mono();
        } else if (resolved_at < 0) { // never resolved: nothing to send to yet
            fprintf(stderr, "[psk] can't look up %s; %d reports kept for the next try\n", PSK_HOST, pskq_n);
            psk_fail_run++;
            return 0;
        } // else keep using the last address
    }
    if (!pskq_n) return 0;
    if (psk_fd < 0) {
        psk_fd = (int) socket(AF_INET, SOCK_DGRAM, 0); // one socket = the same source port for every datagram
        if (!sock_valid(psk_fd)) { psk_fd = -1; return 0; }
    }
    int total = 0;
    while (pskq_n > 0) {
        const double nm = now_mono();
        const bool tmpl = psk_tmpl_left > 0 || nm - psk_tmpl_at > 3600;
        struct wbuf w;
        const int k = psk_build(&w, tmpl, 200);
        if (k <= 0) break;
        if (sendto(psk_fd, (const char *) w.b, (int) w.n, 0, (struct sockaddr *) &sa, salen) < 0) {
            fprintf(stderr, "[psk] send failed; %d reports kept for the next try\n", pskq_n);
            psk_fail_run++;
            break;
        }
        psk_fail_run = 0;
        psk_last_ok = (int64_t) time(NULL);
        if (tmpl) { psk_tmpl_at = nm; if (psk_tmpl_left > 0) psk_tmpl_left--; }
        psk_seq += (uint32_t) k;
        psk_sent += (uint64_t) k;
        psk_packets++;
        total += k;
        memmove(pskq, pskq + k, (size_t) (pskq_n - k) * sizeof(pskq[0]));
        pskq_n -= k;
    }
    return total;
}

// ****************************************
// Telnet spot port (CW Skimmer style)
// ****************************************

#define TN_MAX 16
static int tn_listen = -1;
static struct tn_client { int fd; bool logged; char in[256]; size_t inn; char call[16]; int iac; bool agg; double sett_wait; } tn[TN_MAX];

static void tn_send(struct tn_client *c, const char *s) {
    if (c->fd < 0) return;
    const size_t l = strlen(s);
    const long r = (long) send(c->fd, s, (int) l, MSG_NOSIGNAL);
    if (r != (long) l) { // can't keep up (or gone): drop it rather than block the decoders
        sock_close(c->fd);
        c->fd = -1;
    }
}

static void spotter(char *out, size_t n) { snprintf(out, n, "%s-#:", cfg.call[0] ? cfg.call : "OCTOSKIM"); }

/// "DX de VE6KDX-#:  14025.6  K1TOO        CW    41 dB  27 WPM  CQ      2004Z". RBN Aggregator (a client that asked
/// SKIMMER/SETT) gets CW and RTTY only, as Skimmer Server writes them: SNR first, no mode ("  41 dB  27 WPM  CQ").
/// `agg_comment` NULL = not for Aggregator (FT8/FT4 go to it over WSJT-X UDP instead).
static void tn_broadcast_spot(double mhz, const char *call, const char *comment, const char *agg_comment, int64_t t) {
    if (tn_listen < 0) return;
    char sp[24], line[160], aline[160], hhmm[8];
    spotter(sp, sizeof(sp));
    const time_t tt = (time_t) t;
    strftime(hhmm, sizeof(hhmm), "%H%M", gmtime(&tt));
    snprintf(line, sizeof(line), "DX de %-9s %8.1f  %-12s %-30s %sZ\r\n", sp, mhz * 1000.0, call, comment, hhmm);
    if (agg_comment)
        snprintf(aline, sizeof(aline), "DX de %-9s %8.1f  %-12s %-30s %sZ\r\n", sp, mhz * 1000.0, call, agg_comment, hhmm);
    for (int i = 0; i < TN_MAX; ++i) {
        if (tn[i].fd < 0 || !tn[i].logged) continue;
        if (!tn[i].agg) tn_send(&tn[i], line);
        else if (agg_comment) tn_send(&tn[i], aline);
    }
}

/// Skimmer Server's prompt, which RBN Aggregator expects after sign-in and after each command.
static void tn_prompt(struct tn_client *c) {
    char b[96], d[24];
    const time_t now = time(NULL);
    strftime(d, sizeof(d), "%Y-%m-%d %H:%MZ", gmtime(&now));
    snprintf(b, sizeof(b), "%s de SKIMMER %s CwSkimmer >\r\n", c->logged ? c->call : "OM", d);
    tn_send(c, b);
}

/// Sends the SETT answer (and the prompt once signed in).
static void tn_sett_reply(struct tn_client *c) {
    char buf[320];
    c->sett_wait = 0;
    snprintf(buf, sizeof(buf), "SETT: vlNormal %s\r\n", ranges);
    tn_send(c, buf);
    if (c->logged) tn_prompt(c);
    fprintf(stderr, "[telnet] SETT answered%s%s: \"%s\"\n", c->logged ? " to " : "", c->logged ? c->call : "", ranges);
}

static void tn_line(struct tn_client *c, char *line) {
    while (*line == ' ') line++;
    char *e = line + strlen(line);
    while (e > line && (e[-1] == ' ' || e[-1] == '\r')) *--e = 0;
    char up[256];
    size_t i = 0;
    for (; line[i] && i < sizeof(up) - 1; ++i) up[i] = (char) toupper((unsigned char) line[i]);
    up[i] = 0;
    char buf[512];
    // RBN Aggregator asks SKIMMER/SETT, sometimes before it signs in, and forwards nothing from a skimmer that doesn't
    // answer it: never take it for a callsign.
    const bool sett = !strcmp(up, "SETT") || !strcmp(up, "SET/SETT") || !strncmp(up, "SKIMMER/SETT", 12);
    if (sett) {
        c->agg = true;
        // Aggregator asks once, right after it connects, and an empty answer leaves it with no bands to forward. Before
        // the CW/RTTY decoders have started there's nothing to tell yet: hold the answer until they have (90 s at most).
        if (ranges[0]) tn_sett_reply(c);
        else if (!c->sett_wait) {
            c->sett_wait = now_mono() + 90;
            fprintf(stderr, "[telnet] SETT asked: answer held until the CW/RTTY bands start\n");
        }
        return;
    }
    if (!c->logged) {
        if (!up[0]) { tn_send(c, "Please enter your callsign: "); return; }
        snprintf(c->call, sizeof(c->call), "%.15s", up);
        c->logged = true;
        snprintf(buf, sizeof(buf), "\r\nHello %s, this is the OctoSkim %s skimmer of %s.\r\n", c->call, OCTOSKIM_VERSION,
                 cfg.call[0] ? cfg.call : "?");
        tn_send(c, buf);
        tn_prompt(c);
        fprintf(stderr, "[telnet] %s logged in\n", c->call);
        return;
    }
    if (!strcmp(up, "BYE") || !strcmp(up, "QUIT") || !strcmp(up, "EXIT")) {
        tn_send(c, "CU AGN!\r\n");
        if (c->fd >= 0) { sock_close(c->fd); c->fd = -1; }
    } else if (up[0]) {
        tn_prompt(c); // other commands (SET/..., SH/DX, SKIMMER/...) are accepted and ignored
    }
}

static int tn_open(int port) {
    int fd = (int) socket(AF_INET, SOCK_STREAM, 0);
    if (!sock_valid(fd)) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const char *) &one, sizeof(one));
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t) port);
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *) &a, sizeof(a)) != 0 || listen(fd, 8) != 0) {
        sock_close(fd);
        return -1;
    }
    set_nonblock(fd);
    return fd;
}

// ****************************************
// WSJT-X-style UDP (NetworkMessage.hpp: QDataStream, big-endian, schema 2)
// ****************************************

static int wx_fd = -1;
static struct sockaddr_storage wx_sa;
static socklen_t wx_salen;
static bool wx_ok;
static struct wx_inst { char id[32]; char mode[8]; uint64_t dial_hz; } wx[16];
static int wx_n;

static void q32(struct wbuf *w, uint32_t v) { w32(w, v); }
static void q64(struct wbuf *w, uint64_t v) { w32(w, (uint32_t) (v >> 32)); w32(w, (uint32_t) v); }
static void qstr(struct wbuf *w, const char *s) {
    const size_t l = strlen(s);
    q32(w, (uint32_t) l);
    for (size_t i = 0; i < l; ++i) w8(w, (uint8_t) s[i]);
}
static void qhdr(struct wbuf *w, uint32_t type, const char *id) {
    w->n = 0;
    q32(w, 0xADBCCBDA);
    q32(w, 2);
    q32(w, type);
    qstr(w, id);
}
static void wx_send(const struct wbuf *w) {
    if (wx_ok && wx_fd >= 0) sendto(wx_fd, (const char *) w->b, (int) w->n, 0, (struct sockaddr *) &wx_sa, wx_salen);
}
static void wx_heartbeat_status(const struct wx_inst *x) {
    struct wbuf w;
    qhdr(&w, 0, x->id); // Heartbeat
    q32(&w, 3);
    qstr(&w, "OctoSkim");
    qstr(&w, OCTOSKIM_VERSION);
    wx_send(&w);
    qhdr(&w, 1, x->id); // Status
    q64(&w, x->dial_hz);
    qstr(&w, x->mode);
    qstr(&w, ""); // DX call
    qstr(&w, ""); // report
    qstr(&w, x->mode); // TX mode
    w8(&w, 0); w8(&w, 0); w8(&w, 1); // TX enabled, transmitting, decoding
    q32(&w, 1500); q32(&w, 1500); // RX DF, TX DF
    qstr(&w, cfg.call);
    qstr(&w, cfg.grid);
    qstr(&w, ""); // DX grid
    w8(&w, 0); // TX watchdog
    qstr(&w, ""); // sub-mode
    w8(&w, 0); // fast mode
    w8(&w, 0); // special operation mode
    q32(&w, 0xFFFFFFFFu); // frequency tolerance
    q32(&w, !strcmp(x->mode, "FT4") ? 7 : !strcmp(x->mode, "FST4") ? 60 : 15); // T/R period
    qstr(&w, "OctoSkim"); // configuration name
    qstr(&w, ""); // TX message
    wx_send(&w);
}

// ****************************************
// Thread and public API
// ****************************************

static void *feed_main(void *arg) {
    (void) arg;
    double next_hb = 0, next_log = now_mono() + 600;
    while (!atomic_load(&stop_req)) {
        struct pollfd pf[TN_MAX + 1];
        int np = 0;
        pthread_mutex_lock(&lk);
        if (tn_listen >= 0) pf[np++] = (struct pollfd){.fd = tn_listen, .events = POLLIN};
        int idx[TN_MAX];
        for (int i = 0; i < TN_MAX; ++i)
            if (tn[i].fd >= 0) { idx[np - (tn_listen >= 0)] = i; pf[np++] = (struct pollfd){.fd = tn[i].fd, .events = POLLIN}; }
        pthread_mutex_unlock(&lk);
        if (np) poll(pf, (unsigned) np, 200);
        else sleep_ms(200);
        pthread_mutex_lock(&lk);
        int p = 0;
        if (tn_listen >= 0) {
            if (pf[0].revents & POLLIN) {
                struct sockaddr_in a;
                socklen_t al = sizeof(a);
                const int fd = (int) accept(tn_listen, (struct sockaddr *) &a, &al);
                if (sock_valid(fd)) {
                    int slot = -1;
                    for (int i = 0; i < TN_MAX; ++i) if (tn[i].fd < 0) { slot = i; break; }
                    if (slot < 0) sock_close(fd);
                    else {
                        set_nonblock(fd);
                        tn[slot] = (struct tn_client){.fd = fd};
                        char ip[32];
                        inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
                        fprintf(stderr, "[telnet] connection from %s\n", ip);
                        // RBN Aggregator 6.x reads this greeting line by line and accepts only CW Skimmer 1.71+ or
                        // Skimmer Server 1.3+: it takes the program and version from the 2nd line, the operator's
                        // callsign as that line's last word and the grid from the brackets on the 3rd. So it follows
                        // Skimmer Server's layout, names the protocol version it is compatible with, and says what
                        // really runs (OctoSkim and its version) in the operator-name field. No blank lines.
                        char b[256];
                        snprintf(b, sizeof(b), "Welcome to the Skimmer Server Telnet cluster port!\r\n"
                                 "Skimmer Server v.1.6.0.145 is operated by OctoSkim %s, %s\r\nin %s (%s)\r\nPlease enter your callsign: ",
                                 OCTOSKIM_VERSION, cfg.call[0] ? cfg.call : "NOCALL", cfg.grid[0] ? cfg.grid : "Unknown", cfg.grid);
                        tn_send(&tn[slot], b);
                    }
                }
            }
            p = 1;
        }
        for (; p < np; ++p) {
            struct tn_client *c = &tn[idx[p - (tn_listen >= 0)]];
            if (c->fd < 0 || !(pf[p].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[256];
            const long r = (long) recv(c->fd, buf, sizeof(buf), 0);
            if (r <= 0) { sock_close(c->fd); c->fd = -1; continue; }
            for (long i = 0; i < r && c->fd >= 0; ++i) {
                const char ch = buf[i];
                // telnet commands (IAC WILL/WONT/DO/DONT option, or IAC + one byte): skip them whole
                if (c->iac) { c->iac = (c->iac == 1 && (unsigned char) ch >= 251 && (unsigned char) ch <= 254) ? 2 : 0; continue; }
                if ((unsigned char) ch == 255) { c->iac = 1; continue; }
                if (ch == '\n' || ch == '\r') {
                    if (ch == '\n' || c->inn) { c->in[c->inn] = 0; tn_line(c, c->in); c->inn = 0; }
                } else if (c->inn < sizeof(c->in) - 1 && (unsigned char) ch >= 32) c->in[c->inn++] = ch;
            }
        }
        const double nm = now_mono();
        for (int i = 0; i < TN_MAX; ++i)
            if (tn[i].fd >= 0 && tn[i].sett_wait && nm >= tn[i].sett_wait) tn_sett_reply(&tn[i]);
        if (cfg.psk && (nm >= psk_next || pskq_n >= 80)) {
            psk_flush();
            psk_next = nm + (getenv("OCTOSKIM_PSK_HOST") ? 20.0 : 300.0 + (double) (rand() % 60)); // every 5 min, not tied to the clock
        }
        if (wx_ok && nm >= next_hb) {
            for (int i = 0; i < wx_n; ++i) wx_heartbeat_status(&wx[i]);
            next_hb = nm + 15.0;
        }
        if (nm >= next_log) {
            int ncl = 0;
            for (int i = 0; i < TN_MAX; ++i) ncl += tn[i].fd >= 0;
            if (cfg.psk || tn_listen >= 0)
                fprintf(stderr, "[feeds] PSKReporter: %llu reports in %llu packets so far, %d waiting; telnet: %d client(s)\n",
                        (unsigned long long) psk_sent, (unsigned long long) psk_packets, pskq_n, ncl);
            next_log = nm + 600;
        }
        pthread_mutex_unlock(&lk);
    }
    // Last reports out before stopping.
    pthread_mutex_lock(&lk);
    if (cfg.psk) psk_flush();
    pthread_mutex_unlock(&lk);
    return NULL;
}

void outfeed_stop(void) {
    if (!atomic_load(&running)) return;
    atomic_store(&stop_req, true);
    pthread_join(thr, NULL);
    atomic_store(&running, false);
    pthread_mutex_lock(&lk);
    for (int i = 0; i < TN_MAX; ++i) if (tn[i].fd >= 0) { sock_close(tn[i].fd); tn[i].fd = -1; }
    if (tn_listen >= 0) { sock_close(tn_listen); tn_listen = -1; }
    if (wx_fd >= 0) { sock_close(wx_fd); wx_fd = -1; }
    wx_ok = false;
    wx_n = 0;
    pthread_mutex_unlock(&lk);
}

void outfeed_start(const struct outfeed_cfg *c) {
    outfeed_stop();
    pthread_mutex_lock(&lk);
    cfg = *c;
    for (int i = 0; i < TN_MAX; ++i) tn[i].fd = -1;
    if (!psk_obs) {
        srand((unsigned) time(NULL) ^ (unsigned) (uintptr_t) &cfg);
        psk_obs = ((uint32_t) rand() << 16) ^ (uint32_t) rand();
    }
    psk_next = now_mono() + (getenv("OCTOSKIM_PSK_HOST") ? 20.0 : 60.0 + (double) (rand() % 60)); // first batch a minute or two in (test: 20 s)
    if (cfg.psk) {
        if (!cfg.call[0] || strlen(cfg.grid) < 4) {
            fprintf(stderr, "[psk] PSKReporter upload needs your callsign and grid (Settings > Reporting)\n");
            cfg.psk = false;
        } else fprintf(stderr, "[psk] reporting CW, FT8 and FT4 spots to PSKReporter as %s %s\n", cfg.call, cfg.grid);
    }
    if (cfg.telnet_port > 0) {
        tn_listen = tn_open(cfg.telnet_port);
        if (tn_listen < 0)
            fprintf(stderr, "[telnet] can't open port %d (in use by another program?)\n", cfg.telnet_port);
        else fprintf(stderr, "[telnet] spot port %d open (log in with any callsign)\n", cfg.telnet_port);
    }
    if (cfg.wsjtx[0]) {
        char host[64];
        snprintf(host, sizeof(host), "%s", cfg.wsjtx);
        char *colon = strrchr(host, ':');
        int port = 2237;
        if (colon) { *colon = 0; port = atoi(colon + 1); }
        wx_fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
        if (sock_valid(wx_fd) && port > 0 && resolve_udp(host[0] ? host : "127.0.0.1", port, &wx_sa, &wx_salen) == 0) {
            wx_ok = true;
            fprintf(stderr, "[wsjtx] sending FT8/FT4 decodes WSJT-X style to %s:%d\n", host[0] ? host : "127.0.0.1", port);
        } else {
            fprintf(stderr, "[wsjtx] can't send to \"%s\"\n", cfg.wsjtx);
            if (sock_valid(wx_fd)) sock_close(wx_fd);
            wx_fd = -1;
        }
    }
    const bool any = cfg.psk || tn_listen >= 0 || wx_ok;
    pthread_mutex_unlock(&lk);
    if (!any) return;
    atomic_store(&stop_req, false);
    if (pthread_create(&thr, NULL, feed_main, NULL) == 0) atomic_store(&running, true);
}

void outfeed_set_ranges(const char *r) {
    pthread_mutex_lock(&lk);
    snprintf(ranges, sizeof(ranges), "%s", r);
    for (int i = 0; i < TN_MAX; ++i)
        if (tn[i].fd >= 0 && tn[i].sett_wait && ranges[0]) tn_sett_reply(&tn[i]);
    pthread_mutex_unlock(&lk);
}

void outfeed_cw(const char *band, double mhz, const char *call, int snr, int wpm, bool cq, int64_t t) {
    (void) band;
    if (!atomic_load(&running)) return;
    char comment[48], agg[48];
    snprintf(comment, sizeof(comment), "CW %4d dB %3d WPM  %s", snr, wpm, cq ? "CQ" : "DE");
    snprintf(agg, sizeof(agg), "%4d dB  %2d WPM  %s", snr, wpm, cq ? "CQ" : "DE");
    pthread_mutex_lock(&lk);
    tn_broadcast_spot(mhz, call, comment, agg, t);
    psk_queue(call, "", "CW", mhz, snr, t);
    pthread_mutex_unlock(&lk);
}

void outfeed_rtty(const char *band, double mhz, const char *call, int snr, bool cq, int64_t t) {
    (void) band;
    if (!atomic_load(&running)) return;
    char comment[48], agg[48];
    snprintf(comment, sizeof(comment), "RTTY %3d dB  45 BPS  %s", snr, cq ? "CQ" : "DE");
    snprintf(agg, sizeof(agg), "%4d dB  45 BPS  %s", snr, cq ? "CQ" : "DE");
    pthread_mutex_lock(&lk);
    tn_broadcast_spot(mhz, call, comment, agg, t);
    psk_queue(call, "", "RTTY", mhz, snr, t);
    pthread_mutex_unlock(&lk);
}

void outfeed_ftx_spot(const char *mode, double mhz, const char *call, int snr, bool cq, int64_t t) {
    if (!atomic_load(&running)) return;
    char comment[48];
    snprintf(comment, sizeof(comment), "%-3s %4d dB        %s", mode, snr, cq ? "CQ" : "DE");
    pthread_mutex_lock(&lk);
    tn_broadcast_spot(mhz, call, comment, NULL, t);
    pthread_mutex_unlock(&lk);
}

void outfeed_ftx_decode(const char *band, const char *mode, int64_t slot, double mhz, int audio_hz, int snr, double dt,
                        const char *text, const char *call, const char *grid) {
    if (!atomic_load(&running)) return;
    pthread_mutex_lock(&lk);
    if (call && call[0]) psk_queue(call, grid, mode, mhz, snr, slot);
    if (wx_ok) {
        char id[32];
        snprintf(id, sizeof(id), "OctoSkim %sm %s", band, mode);
        int i = 0;
        while (i < wx_n && strcmp(wx[i].id, id)) ++i;
        const uint64_t dial = (uint64_t) (mhz * 1e6 + 0.5) - (uint64_t) audio_hz;
        if (i == wx_n && wx_n < 16) {
            snprintf(wx[i].id, sizeof(wx[i].id), "%s", id);
            snprintf(wx[i].mode, sizeof(wx[i].mode), "%s", mode);
            wx[i].dial_hz = (dial + 50) / 100 * 100; // FT8/FT4 dials are whole 100 Hz (7.0475 MHz)
            wx_n++;
            wx_heartbeat_status(&wx[i]);
        }
        if (i < wx_n) {
            struct wbuf w;
            qhdr(&w, 2, id); // Decode
            w8(&w, 1);       // new
            const time_t tt = (time_t) slot;
            q32(&w, (uint32_t) ((tt % 86400) * 1000)); // QTime: ms since midnight UTC
            q32(&w, (uint32_t) (int32_t) snr);
            union { double d; uint64_t u; } u = {.d = dt};
            q64(&w, u.u);
            q32(&w, (uint32_t) ((int64_t) (mhz * 1e6 + 0.5) - (int64_t) wx[i].dial_hz));
            qstr(&w, !strcmp(mode, "FT4") ? "+" : !strcmp(mode, "FST4") ? "`" : "~"); // WSJT-X mode characters
            qstr(&w, text);
            w8(&w, 0); // low confidence
            w8(&w, 0); // off air
            wx_send(&w);
        }
    }
    pthread_mutex_unlock(&lk);
}

void outfeed_stats(struct outfeed_stats *st) {
    pthread_mutex_lock(&lk);
    memset(st, 0, sizeof(*st));
    st->psk_on = cfg.psk && atomic_load(&running);
    st->psk_sent = psk_sent;
    st->psk_waiting = pskq_n;
    st->psk_fail_run = psk_fail_run;
    st->psk_last_ok = psk_last_ok;
    st->telnet_on = tn_listen >= 0;
    st->telnet_port = cfg.telnet_port;
    for (int i = 0; i < TN_MAX; ++i) st->telnet_clients += tn[i].fd >= 0 && tn[i].logged;
    pthread_mutex_unlock(&lk);
}

void outfeed_describe(char *out, int len) {
    pthread_mutex_lock(&lk);
    int ncl = 0;
    for (int i = 0; i < TN_MAX; ++i) ncl += tn[i].fd >= 0 && tn[i].logged;
    snprintf(out, (size_t) len, "PSKReporter: %s%llu sent, %d waiting; telnet: %s%d client(s); WSJT-X UDP: %s",
             cfg.psk && atomic_load(&running) ? "" : "off, ", (unsigned long long) psk_sent, pskq_n,
             tn_listen >= 0 ? "" : "off, ", ncl, wx_ok ? cfg.wsjtx : "off");
    pthread_mutex_unlock(&lk);
}
