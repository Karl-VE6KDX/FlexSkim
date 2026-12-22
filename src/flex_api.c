// SPDX-License-Identifier: GPL-3.0-or-later
#include "flex_api.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <time.h>
#ifndef _WIN32
#include <fcntl.h>
#endif

#include "platform.h"

#define FLEX_API_PORT "4992"
#define MAX_TOKENS 128

const char *flex_kv(int ntok, char **tokens, const char *key) {
    const size_t klen = strlen(key);
    for (int i = 0; i < ntok; ++i)
        if (strncmp(tokens[i], key, klen) == 0 && tokens[i][klen] == '=') return tokens[i] + klen + 1;
    return NULL;
}

static int read_line(int fd, char *buf, size_t len) {
    size_t i = 0;
    for (;;) {
        char c;
        const ssize_t r = recv(fd, &c, 1, 0);
        if (r <= 0) return -1;
        if (c == '\n') break;
        if (c != '\r' && i + 1 < len) buf[i++] = c;
    }
    buf[i] = '\0';
    return (int) i;
}

static void handle_response(struct flex_api *api, char *line) {
    // R<seq>|<hex>|<message>
    char *p1 = strchr(line, '|');
    if (!p1) return;
    *p1 = '\0';
    const uint32_t seq = (uint32_t) strtoul(line + 1, NULL, 10);
    char *p2 = strchr(p1 + 1, '|');
    if (p2) *p2 = '\0';
    const uint32_t code = (uint32_t) strtoul(p1 + 1, NULL, 16);
    const char *msg = p2 ? p2 + 1 : "";

    bool waited = false;
    pthread_mutex_lock(&api->lock);
    for (int i = 0; i < FLEX_MAX_PENDING; ++i) {
        struct flex_pending *p = &api->pending[i];
        if (p->used && p->seq == seq) {
            p->code = code;
            snprintf(p->msg, sizeof(p->msg), "%s", msg);
            p->done = true;
            waited = true;
            pthread_cond_broadcast(&api->cond);
            break;
        }
    }
    pthread_mutex_unlock(&api->lock);
    if (!waited && code != 0) fprintf(stderr, "[api] command %u failed: 0x%08X %s\n", seq, code, msg);
}

static void handle_status(struct flex_api *api, char *line) {
    // S<handle>|<object> k=v ...
    char *bar = strchr(line, '|');
    if (!bar) return;
    *bar = '\0';
    const uint32_t from = (uint32_t) strtoul(line + 1, NULL, 16);
    char *body = bar + 1;
    if (api->log_status) fprintf(stderr, "[status] %s\n", body);

    char *tokens[MAX_TOKENS];
    int ntok = 0;
    char *save = NULL;
    for (char *t = strtok_r(body, " ", &save); t && ntok < MAX_TOKENS; t = strtok_r(NULL, " ", &save)) {
        for (char *c = t; *c; ++c)
            if (*c == '\x7f') *c = ' ';
        tokens[ntok++] = t;
    }
    if (ntok > 0 && api->status_cb) api->status_cb(from, ntok, tokens, api->user);
}

static void *reader_main(void *arg) {
    struct flex_api *api = arg;
    char line[8192];
    while (read_line(api->fd, line, sizeof(line)) >= 0) {
        switch (line[0]) {
            case 'R': handle_response(api, line); break;
            case 'S': handle_status(api, line); break;
            case 'M': // "Client connected from IP ..." comes for each of OctoSkim's own connections: detail only
                if (api->log_status || !strstr(line, "Client connected from IP")) fprintf(stderr, "[radio] %s\n", line + 1);
                break;
            default: break;
        }
    }
    if (!atomic_load(&api->closed)) fprintf(stderr, "[api] connection to %s lost\n", api->host);
    atomic_store(&api->closed, true);
    pthread_mutex_lock(&api->lock);
    pthread_cond_broadcast(&api->cond);
    pthread_mutex_unlock(&api->lock);
    return NULL;
}

int flex_api_connect(struct flex_api *api, const char *host, flex_status_cb cb, void *user) {
    memset(api, 0, sizeof(*api));
    api->fd = -1;
    api->status_cb = cb;
    api->user = user;
    snprintf(api->host, sizeof(api->host), "%s", host);
    pthread_mutex_init(&api->lock, NULL);
    pthread_cond_init(&api->cond, NULL);
    atomic_init(&api->seq, 1);
    atomic_init(&api->closed, false);

    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    const int rc = getaddrinfo(host, FLEX_API_PORT, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "[api] lookup %s: %s\n", host, gai_strerror(rc));
        return -1;
    }
    api->fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    // Connect with a 5 s limit (VE6KDX 14-Dec: the first start of a new version sometimes stalled here for good, likely
    // while a firewall or antivirus looked at the new program); then OctoSkim simply tries again.
    fprintf(stderr, "[api] connecting to %s port %s...\n", host, FLEX_API_PORT);
    bool ok = sock_valid(api->fd);
    if (ok) {
#ifdef _WIN32
        u_long nb = 1;
        ioctlsocket((SOCKET) api->fd, FIONBIO, &nb);
#else
        fcntl(api->fd, F_SETFL, fcntl(api->fd, F_GETFL, 0) | O_NONBLOCK);
#endif
        int rc = connect(api->fd, res->ai_addr, (int) res->ai_addrlen);
        if (rc != 0) {
            struct pollfd pfd = {.fd = api->fd, .events = POLLOUT};
            rc = poll(&pfd, 1, 5000);
            int err = 0;
            socklen_t el = sizeof(err);
            if (rc == 1) getsockopt(api->fd, SOL_SOCKET, SO_ERROR, (char *) &err, &el);
            if (rc != 1 || err) {
                fprintf(stderr, "[api] could not connect to %s port %s within 5 s (%s)\n", host, FLEX_API_PORT,
                        rc == 0 ? "no answer" : err ? strerror(err) : "error");
                ok = false;
            }
        }
#ifdef _WIN32
        nb = 0;
        ioctlsocket((SOCKET) api->fd, FIONBIO, &nb);
#else
        fcntl(api->fd, F_SETFL, fcntl(api->fd, F_GETFL, 0) & ~O_NONBLOCK);
#endif
    }
    freeaddrinfo(res);
    if (!ok) {
        if (sock_valid(api->fd)) sock_close(api->fd);
        api->fd = -1;
        return -1;
    }
    fprintf(stderr, "[api] connected, waiting for the radio's greeting\n");

    char line[256];
    // The radio greets with V<version> and H<handle> at once. VE6KDX 14-Dec: a 6700 still holding an old session took
    // the connection but sent nothing, and OctoSkim waited forever at "Connecting". Give it 10 s.
    sock_set_rcvtimeo(api->fd, 10000);
    for (int got = 0; got < 2;) {
        if (read_line(api->fd, line, sizeof(line)) < 0) {
            fprintf(stderr, "[api] the radio accepted the connection but sent no greeting within 10 s (still busy with an "
                            "old session? power-cycling the radio clears it). Trying again.\n");
            sock_close(api->fd);
            api->fd = -1;
            return -1;
        }
        if (line[0] == 'V') {
            snprintf(api->version, sizeof(api->version), "%.31s", line + 1);
            got++;
        } else if (line[0] == 'H') {
            api->handle = (uint32_t) strtoul(line + 1, NULL, 16);
            got++;
        }
    }
    sock_set_rcvtimeo(api->fd, 0); // the reader waits as long as it takes
    if (pthread_create(&api->reader, NULL, reader_main, api) == 0) api->reader_running = true;
    fprintf(stderr, "[api] connected to %s, API %s, our handle 0x%08X\n", host, api->version, api->handle);
    return 0;
}

static int send_locked(struct flex_api *api, uint32_t seq, const char *cmd) {
    char line[2048];
    const int n = snprintf(line, sizeof(line), "C%u|%s\n", seq, cmd);
    if (n <= 0 || (size_t) n >= sizeof(line)) return -1;
    for (ssize_t off = 0; off < n;) {
        const ssize_t w = send(api->fd, line + off, n - off, MSG_NOSIGNAL);
        if (w <= 0) return -1;
        off += w;
    }
    return 0;
}

int flex_api_send(struct flex_api *api, const char *fmt, ...) {
    if (api->fd < 0 || atomic_load(&api->closed)) return -1;
    char cmd[1800];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    const uint32_t seq = atomic_fetch_add(&api->seq, 1);
    pthread_mutex_lock(&api->lock);
    const int rc = send_locked(api, seq, cmd);
    pthread_mutex_unlock(&api->lock);
    return rc == 0 ? (int) seq : -1;
}

int flex_api_call(struct flex_api *api, uint32_t *code, char *msg, size_t msglen, int timeout_ms, const char *fmt, ...) {
    if (api->fd < 0 || atomic_load(&api->closed)) return -1;
    char cmd[1800];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);

    const uint32_t seq = atomic_fetch_add(&api->seq, 1);
    pthread_mutex_lock(&api->lock);
    struct flex_pending *slot = NULL;
    for (int i = 0; i < FLEX_MAX_PENDING && !slot; ++i)
        if (!api->pending[i].used) slot = &api->pending[i];
    if (!slot) {
        pthread_mutex_unlock(&api->lock);
        return -1;
    }
    *slot = (struct flex_pending){.seq = seq, .used = true};
    if (send_locked(api, seq, cmd) != 0) {
        slot->used = false;
        pthread_mutex_unlock(&api->lock);
        return -1;
    }

    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += timeout_ms / 1000;
    deadline.tv_nsec += (long) (timeout_ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) {
        deadline.tv_sec++;
        deadline.tv_nsec -= 1000000000L;
    }
    while (!slot->done && !atomic_load(&api->closed))
        if (pthread_cond_timedwait(&api->cond, &api->lock, &deadline) == ETIMEDOUT) break;

    const bool ok = slot->done;
    if (ok) {
        if (code) *code = slot->code;
        if (msg && msglen) snprintf(msg, msglen, "%s", slot->msg);
    }
    slot->used = false;
    pthread_mutex_unlock(&api->lock);
    if (!ok) fprintf(stderr, "[api] no response to \"%s\"\n", cmd);
    return ok ? 0 : -1;
}

void flex_api_close(struct flex_api *api) {
    atomic_store(&api->closed, true);
    if (api->fd >= 0) {
        shutdown(api->fd, SHUT_RDWR);
#ifdef _WIN32
        // Closing the socket is what reliably ends a recv() blocked in another thread on Windows; under Wine the
        // shutdown alone left the reader waiting and Stop never finished (found by the walk-through test, 22-Dec).
        sock_close(api->fd);
        if (api->reader_running) pthread_join(api->reader, NULL);
#else
        if (api->reader_running) pthread_join(api->reader, NULL);
        sock_close(api->fd);
#endif
        api->fd = -1;
    }
}
