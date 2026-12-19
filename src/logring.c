// SPDX-License-Identifier: GPL-3.0-or-later
/// In-memory copy of the log for Settings > Advanced > "Save support report". See logring.h.
#include "logring.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#define p_pipe(fds) _pipe(fds, 65536, _O_BINARY)
#define p_dup _dup
#define p_dup2 _dup2
#define p_read _read
#define p_write _write
#else
#include <unistd.h>
#define p_pipe(fds) pipe(fds)
#define p_dup dup
#define p_dup2 dup2
#define p_read read
#define p_write write
#endif

#define RING (512 * 1024)
static char ring[RING];
static size_t head;  // total bytes ever written (position = head % RING)
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static int rd_fd = -1, out_fd = -1;

static void *pump(void *arg) {
    (void) arg;
    char buf[4096];
    for (;;) {
        const int n = (int) p_read(rd_fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (int o = 0; o < n;) { // to the console as before
            const int w = (int) p_write(out_fd, buf + o, (unsigned) (n - o));
            if (w <= 0) break;
            o += w;
        }
        pthread_mutex_lock(&lock);
        for (int i = 0; i < n; ++i) ring[(head + (size_t) i) % RING] = buf[i];
        head += (size_t) n;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static void flush_all(void) {
    fflush(stdout);
    fflush(stderr);
}

static void *flusher(void *arg) {
    (void) arg;
    for (;;) {
#ifdef _WIN32
        Sleep(100);
#else
        usleep(100000);
#endif
        flush_all();
    }
    return NULL;
}

void logring_start(void) {
    int fds[2];
    fflush(stdout);
    fflush(stderr);
    if (p_pipe(fds) != 0) return;
    out_fd = p_dup(1);
    if (out_fd < 0) return;
    rd_fd = fds[0];
    pthread_t t;
    if (pthread_create(&t, NULL, pump, NULL) != 0) return;
    pthread_detach(t);
    p_dup2(fds[1], 1);
    p_dup2(fds[1], 2);
    // Fully buffered, so each printf lands in the buffer whole (the stream is locked for the call) and lines from
    // different threads can't mix. 0.24.1 used no buffer: Windows then wrote a line in pieces and two threads'
    // pieces interleaved ("deco00de00(s00)"). A flusher keeps the console and the ring within 0.1 s of live.
    static char obuf[65536], ebuf[16384];
    setvbuf(stdout, obuf, _IOFBF, sizeof(obuf));
    setvbuf(stderr, ebuf, _IOFBF, sizeof(ebuf));
    atexit(flush_all);
    pthread_t f;
    if (pthread_create(&f, NULL, flusher, NULL) == 0) pthread_detach(f);
}

char *logring_copy(size_t *len) {
    pthread_mutex_lock(&lock);
    const size_t n = head < RING ? head : RING, start = head - n;
    char *out = malloc(n + 1);
    if (out)
        for (size_t i = 0; i < n; ++i) out[i] = ring[(start + i) % RING];
    pthread_mutex_unlock(&lock);
    if (!out) return NULL;
    size_t skip = 0;
    if (head > RING) // the oldest line was cut: start at the next one
        while (skip < n && out[skip] != '\n') ++skip;
    if (skip < n && head > RING) ++skip;
    memmove(out, out + skip, n - skip);
    out[n - skip] = 0;
    *len = n - skip;
    return out;
}
