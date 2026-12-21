// SPDX-License-Identifier: GPL-3.0-or-later
#include "discovery.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform.h"
#include "vita49.h"

#define DISCOVERY_PORT 4992
#define MAX_RADIOS 8
#define FRESH_S 10

struct radio {
    char serial[48];
    char model[32];
    char nickname[48];
    char callsign[24];
    char ip[48];
    char version[32];
    char status[32];
    char inuse_host[64];
    int64_t last_seen;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct radio radios[MAX_RADIOS];
static pthread_t thr;
static _Atomic bool running;
static bool started;

static int64_t now_s(void) { return (int64_t) time(NULL); }

static void copy_val(char *dst, size_t len, const char *v) {
    snprintf(dst, len, "%s", v);
    for (char *p = dst; *p; ++p)
        if (*p == '\x7f') *p = ' ';
}

bool discovery_feed(const uint8_t *buf, size_t len) {
    struct vita_packet p;
    if (vita_parse(buf, len, &p) != 0 || p.oui != 0x001C2D || p.packet_class != 0xFFFF) return false;
    char text[1500];
    size_t n = p.payload_len < sizeof(text) - 1 ? p.payload_len : sizeof(text) - 1;
    memcpy(text, p.payload, n);
    text[n] = '\0';
    struct radio r;
    memset(&r, 0, sizeof(r));
    char *save = NULL;
    for (char *t = strtok_r(text, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        char *eq = strchr(t, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = t, *v = eq + 1;
        if (!strcmp(k, "serial")) copy_val(r.serial, sizeof(r.serial), v);
        else if (!strcmp(k, "model")) copy_val(r.model, sizeof(r.model), v);
        else if (!strcmp(k, "nickname")) copy_val(r.nickname, sizeof(r.nickname), v);
        else if (!strcmp(k, "callsign")) copy_val(r.callsign, sizeof(r.callsign), v);
        else if (!strcmp(k, "ip")) copy_val(r.ip, sizeof(r.ip), v);
        else if (!strcmp(k, "version")) copy_val(r.version, sizeof(r.version), v);
        else if (!strcmp(k, "status")) copy_val(r.status, sizeof(r.status), v);
        else if (!strcmp(k, "inuse_host")) copy_val(r.inuse_host, sizeof(r.inuse_host), v);
    }
    if (!r.ip[0]) return false;
    if (!r.serial[0]) snprintf(r.serial, sizeof(r.serial), "%s", r.ip);
    r.last_seen = now_s();
    pthread_mutex_lock(&lock);
    int slot = -1, oldest = 0;
    for (int i = 0; i < MAX_RADIOS; ++i) {
        if (radios[i].serial[0] && !strcmp(radios[i].serial, r.serial)) {
            slot = i;
            break;
        }
        if (!radios[i].serial[0] && slot < 0) slot = i;
        if (radios[i].last_seen < radios[oldest].last_seen) oldest = i;
    }
    if (slot < 0) slot = oldest;
    radios[slot] = r;
    pthread_mutex_unlock(&lock);
    return true;
}

static void *listen_main(void *arg) {
    (void) arg;
    bool warned = false;
    while (atomic_load(&running)) {
        int fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
        if (!sock_valid(fd)) return NULL;
        const int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, (const void *) &one, sizeof(one));
#ifdef SO_REUSEPORT
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, (const void *) &one, sizeof(one));
#endif
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, (const void *) &one, sizeof(one));
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT), .sin_addr.s_addr = INADDR_ANY};
        if (bind(fd, (struct sockaddr *) &a, sizeof(a)) != 0) {
            if (!warned)
                fprintf(stderr, "[discovery] can't listen on UDP %d (another program has it?); type the radio IP "
                                "in Settings. Retrying every 30 s.\n", DISCOVERY_PORT);
            warned = true;
            sock_close(fd);
            for (int i = 0; i < 300 && atomic_load(&running); ++i) {
                struct timespec ts = {0, 100000000};
                nanosleep(&ts, NULL);
            }
            continue;
        }
        if (warned) fprintf(stderr, "[discovery] listening for radios on UDP %d\n", DISCOVERY_PORT);
        sock_set_rcvtimeo(fd, 500);
        uint8_t buf[2048];
        while (atomic_load(&running)) {
            const int len = (int) recv(fd, (void *) buf, sizeof(buf), 0);
            if (len > 0) discovery_feed(buf, (size_t) len);
        }
        sock_close(fd);
    }
    return NULL;
}

void discovery_start(void) {
    if (started) return;
    atomic_store(&running, true);
    started = pthread_create(&thr, NULL, listen_main, NULL) == 0;
}

void discovery_stop(void) {
    if (!started) return;
    atomic_store(&running, false);
    pthread_join(thr, NULL);
    started = false;
}

bool discovery_listening(void) { return started; }

void discovery_json(struct jbuf *j) {
    const int64_t t = now_s();
    pthread_mutex_lock(&lock);
    jbuf_raw(j, "[");
    for (int i = 0; i < MAX_RADIOS; ++i) {
        const struct radio *r = &radios[i];
        if (!r->serial[0] || t - r->last_seen > FRESH_S) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "model", r->model);
        jbuf_kv_str(j, "serial", r->serial);
        jbuf_kv_str(j, "nickname", r->nickname);
        jbuf_kv_str(j, "callsign", r->callsign);
        jbuf_kv_str(j, "ip", r->ip);
        jbuf_kv_str(j, "version", r->version);
        jbuf_kv_str(j, "status", r->status);
        jbuf_kv_str(j, "inuse_host", r->inuse_host);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&lock);
}

bool discovery_single(char *ip, size_t ip_len, char *desc, size_t desc_len) {
    const int64_t t = now_s();
    int found = 0, which = -1;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_RADIOS; ++i)
        if (radios[i].serial[0] && t - radios[i].last_seen <= FRESH_S) {
            found++;
            which = i;
        }
    if (found == 1) {
        snprintf(ip, ip_len, "%s", radios[which].ip);
        snprintf(desc, desc_len, "%s%s%s", radios[which].model, radios[which].callsign[0] ? " " : "",
                 radios[which].callsign);
    }
    pthread_mutex_unlock(&lock);
    return found == 1;
}

bool discovery_serial(const char *ip, char *out, size_t len) {
    bool ok = false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < MAX_RADIOS && !ok; ++i)
        if (radios[i].serial[0] && ip && ip[0] && !strcmp(radios[i].ip, ip)) {
            snprintf(out, len, "%s", radios[i].serial);
            ok = true;
        }
    pthread_mutex_unlock(&lock);
    return ok;
}
