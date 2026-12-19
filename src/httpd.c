// SPDX-License-Identifier: GPL-3.0-or-later
#include "httpd.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "platform.h"

#define MAX_REQUEST (64 * 1024)

static int listen_fd = -1;
static pthread_t thr;
static _Atomic int running;
static http_handler handler_fn;

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    c = tolower(c);
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int http_param(const char *qs, const char *key, char *out, size_t len) {
    const size_t klen = strlen(key);
    for (const char *p = qs; p && *p;) {
        const char *amp = strchr(p, '&');
        const char *end = amp ? amp : p + strlen(p);
        if ((size_t) (end - p) > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            size_t j = 0;
            for (const char *v = p + klen + 1; v < end && j + 1 < len; ++v) {
                if (*v == '+') out[j++] = ' ';
                else if (*v == '%' && v + 2 < end && hexval(v[1]) >= 0 && hexval(v[2]) >= 0) {
                    out[j++] = (char) (hexval(v[1]) * 16 + hexval(v[2]));
                    v += 2;
                } else out[j++] = *v;
            }
            out[j] = '\0';
            return 0;
        }
        p = amp ? amp + 1 : NULL;
    }
    return -1;
}

static const char *status_text(int s) {
    switch (s) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 413: return "Payload Too Large";
        default: return "Internal Server Error";
    }
}

static void send_all(int fd, const char *b, size_t n) {
    while (n > 0) {
        const ssize_t w = send(fd, b, (int) n, MSG_NOSIGNAL);
        if (w <= 0) return;
        b += w;
        n -= (size_t) w;
    }
}

static void handle_conn(int fd, bool local) {
    static char buf[MAX_REQUEST + 1];
    size_t got = 0;
    char *hdr_end = NULL;
    struct pollfd pfd = {.fd = fd, .events = POLLIN};

    while (got < MAX_REQUEST) {
        if (poll(&pfd, 1, 5000) <= 0) return;
        const ssize_t r = recv(fd, buf + got, (int) (MAX_REQUEST - got), 0);
        if (r <= 0) return;
        got += (size_t) r;
        buf[got] = '\0';
        if ((hdr_end = strstr(buf, "\r\n\r\n"))) break;
    }
    if (!hdr_end) return;

    struct http_request req;
    memset(&req, 0, sizeof(req));
    req.local = local;
    char target[800] = "";
    if (sscanf(buf, "%7s %799s", req.method, target) != 2) return;
    char *q = strchr(target, '?');
    if (q) {
        *q = '\0';
        snprintf(req.query, sizeof(req.query), "%s", q + 1);
    }
    snprintf(req.path, sizeof(req.path), "%.255s", target);

    size_t clen = 0;
    for (char *h = strstr(buf, "\r\n"); h && h < hdr_end; h = strstr(h + 2, "\r\n"))
    {
        if (strncasecmp(h + 2, "Content-Length:", 15) == 0) clen = strtoul(h + 17, NULL, 10);
        if (strncasecmp(h + 2, "X-FlexSkim-Token:", 17) == 0) {
            const char *v = h + 19;
            while (*v == ' ') ++v;
            size_t k = 0;
            while (k + 1 < sizeof(req.token) && v[k] && v[k] != '\r') { req.token[k] = v[k]; ++k; }
            req.token[k] = '\0';
        }
    }

    struct http_response resp = {.status = 200, .content_type = "text/plain"};
    char *body = hdr_end + 4;
    const size_t have = got - (size_t) (body - buf);
    if (clen > MAX_REQUEST - (size_t) (body - buf)) {
        resp.status = 413;
        resp.body = "too large";
        resp.body_len = 9;
    } else {
        size_t blen = have;
        while (blen < clen) {
            if (poll(&pfd, 1, 5000) <= 0) return;
            const ssize_t r = recv(fd, body + blen, (int) (clen - blen), 0);
            if (r <= 0) return;
            blen += (size_t) r;
        }
        body[clen] = '\0';
        req.body = body;
        req.body_len = clen;
        handler_fn(&req, &resp);
    }

    char head[512];
    const int hn = snprintf(head, sizeof(head),
                            "HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                            "%sConnection: close\r\n\r\n",
                            resp.status, status_text(resp.status), resp.content_type, resp.body_len,
                            resp.extra_headers ? resp.extra_headers : "");
    send_all(fd, head, (size_t) hn);
    if (strcmp(req.method, "HEAD") != 0 && resp.body) send_all(fd, resp.body, resp.body_len);
    if (resp.free_body) resp.free_body((void *) resp.body);
}

static void *server_main(void *arg) {
    (void) arg;
    struct pollfd pfd = {.fd = listen_fd, .events = POLLIN};
    while (atomic_load(&running)) {
        if (poll(&pfd, 1, 250) <= 0) continue;
        struct sockaddr_in peer, me;
        socklen_t pl = sizeof(peer), ml = sizeof(me);
        const int fd = accept(listen_fd, (struct sockaddr *) &peer, &pl);
        if (!sock_valid(fd)) continue;
        // From this computer: loopback, or the same address on both ends (browser on this PC using its LAN address).
        bool local = false;
        if (peer.sin_family == AF_INET) {
            const uint32_t p = ntohl(peer.sin_addr.s_addr);
            local = (p >> 24) == 127;
            // tests: with FLEXSKIM_TEST_REMOTE set, 127.0.0.2 counts as another device on the network
            if (p == 0x7F000002 && getenv("FLEXSKIM_TEST_REMOTE")) local = false;
            if (!local && getsockname(fd, (struct sockaddr *) &me, &ml) == 0 && me.sin_family == AF_INET)
                local = me.sin_addr.s_addr == peer.sin_addr.s_addr;
        }
        handle_conn(fd, local);
        shutdown(fd, SHUT_WR);
        sock_close(fd);
    }
    return NULL;
}

int httpd_start(int port, http_handler handler) {
    handler_fn = handler;
    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (!sock_valid(listen_fd)) return -1;
    const int one = 1;
#ifdef _WIN32
    setsockopt(listen_fd, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const void *) &one, sizeof(one)); // one FlexSkim per port
#else
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#endif
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t) port), .sin_addr.s_addr = INADDR_ANY};
    if (bind(listen_fd, (struct sockaddr *) &a, sizeof(a)) != 0 || listen(listen_fd, 16) != 0) {
        fprintf(stderr, "[web] cannot listen on port %d (%s). Is another FlexSkim (or another program) already running on it? Close it in Task Manager / with kill, or change http_port.\n", port, strerror(errno));
        sock_close(listen_fd);
        listen_fd = -1;
        return -1;
    }
    atomic_store(&running, 1);
    if (pthread_create(&thr, NULL, server_main, NULL) != 0) return -1;
    fprintf(stderr, "[web] GUI at http://<this-computer's-IP>:%d/\n", port);
    return 0;
}

void httpd_stop(void) {
    if (listen_fd < 0) return;
    atomic_store(&running, 0);
    pthread_join(thr, NULL);
    sock_close(listen_fd);
    listen_fd = -1;
}
