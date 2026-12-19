// SPDX-License-Identifier: GPL-3.0-or-later
/// @file wf.c
/// @brief Live waterfall for the Console page: windowed FFT of the viewed slice's audio or IQ stream, max-pooled into
/// at most WF_COLS columns of 0.67 dB steps (one byte each), kept in a ring of WF_LINES lines.
#include "wf.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define WF_LINES 600
#define WF_NMAX 65536
#define DB_FLOOR (-170.0)
#define DB_STEP 1.5 // bytes per dB

#define WF_ENG 4 // views at once (the PC and an iPad can look at different slices)

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int any_slice, any_iq; // bit per channel / stream being viewed
static uint64_t gen_next;
struct eng {
    int kind, idx;
    int rate, real, N, hop, cols, b0, nb;
    double base_mhz, lo_hz, hi_hz, lps;
    float *in;          // last N samples (complex, interleaved), circular
    int wpos;           // next write position in in[]
    long fill;          // samples received since the view started
    int since_line;     // samples since the last line
    int since_frame, sub; // samples since the last FFT; FFT every sub samples (several per line when slow)
    float acc[WF_COLS]; // power per column summed over the FFTs since the last line
    int nacc;
    float *wr, *wi, *win, *twr, *twi; // FFT work, window, twiddles
    int *rev;
    uint64_t gen, seq, seq0; // seq0: last line of the previous view
    double last_req;
    uint8_t *ring;      // WF_LINES * WF_COLS
    double t[WF_LINES];
    uint64_t s[WF_LINES];
};
static struct eng E[WF_ENG];
static struct eng *wp; // engine being worked on (lk held)
#define w (*wp)

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void fft_setup(int N) {
    free(w.wr), free(w.wi), free(w.win), free(w.twr), free(w.twi), free(w.rev), free(w.in);
    w.wr = malloc(sizeof(float) * N), w.wi = malloc(sizeof(float) * N), w.win = malloc(sizeof(float) * N);
    w.twr = malloc(sizeof(float) * N / 2), w.twi = malloc(sizeof(float) * N / 2), w.rev = malloc(sizeof(int) * N);
    w.in = calloc((size_t) N * 2, sizeof(float));
    int bits = 0;
    while ((1 << bits) < N) bits++;
    for (int i = 0; i < N; ++i) {
        int r = 0;
        for (int b = 0; b < bits; ++b) r |= ((i >> b) & 1) << (bits - 1 - b);
        w.rev[i] = r;
        w.win[i] = (float) (0.5 - 0.5 * cos(2 * M_PI * i / N));
    }
    for (int i = 0; i < N / 2; ++i) w.twr[i] = (float) cos(-2 * M_PI * i / N), w.twi[i] = (float) sin(-2 * M_PI * i / N);
}

static void fft(int N) {
    for (int len = 2; len <= N; len <<= 1) {
        const int half = len >> 1, step = N / len;
        for (int i = 0; i < N; i += len)
            for (int k = 0; k < half; ++k) {
                const float cr = w.twr[k * step], ci = w.twi[k * step];
                const int a = i + k, b = a + half;
                const float xr = w.wr[b] * cr - w.wi[b] * ci, xi = w.wr[b] * ci + w.wi[b] * cr;
                w.wr[b] = w.wr[a] - xr, w.wi[b] = w.wi[a] - xi;
                w.wr[a] += xr, w.wi[a] += xi;
            }
    }
}

static int pow2_at_least(double x) {
    int n = 1;
    while (n < x && n < WF_NMAX) n <<= 1;
    return n;
}

/// Engine showing this view, or the one asked for least recently (taken over). Returns its number.
int wf_select(int kind, int idx, int rate, int real, double base_mhz, double lo_hz, double hi_hz, double lps) {
    pthread_mutex_lock(&lk);
    const double now = now_s();
    if (rate <= 0 || hi_hz <= lo_hz) kind = WF_OFF;
    int e = -1, old = 0;
    for (int i = 0; i < WF_ENG; ++i) {
        const struct eng *x = &E[i];
        if (x->kind == kind && x->idx == idx && x->rate == rate && x->real == real && fabs(x->base_mhz - base_mhz) < 1e-7 &&
            x->lo_hz == lo_hz && x->hi_hz == hi_hz && x->lps == lps && kind != WF_OFF) e = i;
        if (E[i].last_req < E[old].last_req) old = i;
    }
    if (e < 0 && kind == WF_OFF) {
        pthread_mutex_unlock(&lk);
        return -1;
    }
    if (e < 0) {
        e = old;
        wp = &E[e];
        w.kind = WF_OFF;
        const double span = hi_hz - lo_hz;
        int N = pow2_at_least((real ? 1500.0 : 4000.0) * rate / (span > 1 ? span : 1));
        if (N < 1024) N = 1024;
        if (real && N > 16384) N = 16384;
        if (N != w.N || !w.in) fft_setup(N);
        w.N = N, w.rate = rate, w.real = real, w.base_mhz = base_mhz, w.lo_hz = lo_hz, w.hi_hz = hi_hz, w.lps = lps;
        w.hop = (int) (rate / (lps > 0 ? lps : 10));
        if (w.hop < 1) w.hop = 1;
        // bins in range: audio bin k = k*rate/N (0..N/2); IQ offset bin (k - N/2)*rate/N after the shift
        const double bw = (double) rate / N;
        int b0 = (int) floor(lo_hz / bw), b1 = (int) ceil(hi_hz / bw);
        if (real) {
            if (b0 < 0) b0 = 0;
            if (b1 > N / 2) b1 = N / 2;
        } else {
            b0 += N / 2, b1 += N / 2;
            if (b0 < 0) b0 = 0;
            if (b1 > N) b1 = N;
        }
        w.b0 = b0, w.nb = b1 - b0 > 1 ? b1 - b0 : 1;
        w.cols = w.nb < WF_COLS ? w.nb : WF_COLS;
        if (!w.ring) w.ring = calloc((size_t) WF_LINES * WF_COLS, 1);
        memset(w.in, 0, sizeof(float) * 2 * N);
        w.wpos = 0, w.fill = 0, w.since_line = 0, w.since_frame = 0, w.nacc = 0;
        w.sub = w.hop < N / 2 ? w.hop : N / 2; // slow lines: average FFTs half a window apart so short keying shows
        memset(w.acc, 0, sizeof(w.acc));
        w.gen = ++gen_next;
        w.seq0 = w.seq;
        w.idx = idx;
        w.kind = kind;
    }
    E[e].last_req = now;
    int ms = 0, mi = 0;
    for (int i = 0; i < WF_ENG; ++i) {
        if (E[i].kind == WF_SLICE && E[i].idx >= 0 && E[i].idx < 31) ms |= 1 << E[i].idx;
        if (E[i].kind == WF_IQ && E[i].idx >= 0 && E[i].idx < 31) mi |= 1 << E[i].idx;
    }
    atomic_store(&any_slice, ms);
    atomic_store(&any_iq, mi);
    pthread_mutex_unlock(&lk);
    return e;
}


/// One FFT of the last N samples, max-pooled into columns and added to acc (lk held).
static void frame(void) {
    const int N = w.N;
    for (int i = 0; i < N; ++i) {
        const int p = (w.wpos + i) % N, r = w.rev[i];
        w.wr[r] = w.in[2 * p] * w.win[i];
        w.wi[r] = w.in[2 * p + 1] * w.win[i];
    }
    fft(N);
    // |X|^2 / (sum of window)^2 = power of a full-scale tone as 1 (0 dBFS); real input loses half (+6 dB back)
    const double norm = 1.0 / ((N / 2.0) * (N / 2.0)) * (w.real ? 4.0 : 1.0);
    for (int c = 0; c < w.cols; ++c) {
        const int a = w.b0 + (int) ((long) c * w.nb / w.cols), b = w.b0 + (int) ((long) (c + 1) * w.nb / w.cols);
        float m = 0;
        for (int k = a; k < (b > a ? b : a + 1); ++k) {
            const int kk = w.real ? k : (k + N / 2) % N; // IQ: shift so offset bin 0 is the stream's bottom edge
            const float p = w.wr[kk] * w.wr[kk] + w.wi[kk] * w.wi[kk];
            if (p > m) m = p;
        }
        w.acc[c] += (float) (m * norm);
    }
    w.nacc++;
}

/// One waterfall line: the average of the FFTs since the last one (lk held).
static void make_line(void) {
    if (!w.nacc) frame();
    const uint64_t seq = ++w.seq;
    const int slot = (int) (seq % WF_LINES);
    uint8_t *out = w.ring + (size_t) slot * WF_COLS;
    for (int c = 0; c < w.cols; ++c) {
        const double db = 10.0 * log10(w.acc[c] / w.nacc + 1e-30);
        const double v = (db - DB_FLOOR) * DB_STEP;
        out[c] = (uint8_t) (v < 0 ? 0 : v > 255 ? 255 : v);
        w.acc[c] = 0;
    }
    w.nacc = 0;
    w.t[slot] = now_s();
    w.s[slot] = seq;
}

static void push(const float *x, size_t n, bool complex_in) {
    for (size_t i = 0; i < n; ++i) {
        w.in[2 * w.wpos] = complex_in ? x[2 * i] : x[i];
        w.in[2 * w.wpos + 1] = complex_in ? x[2 * i + 1] : 0.0f;
        w.wpos = (w.wpos + 1) % w.N;
        w.fill++;
        if (++w.since_frame >= w.sub) {
            w.since_frame = 0;
            if (w.fill >= w.N / 2) frame();
        }
        if (++w.since_line >= w.hop) {
            w.since_line = 0;
            if (w.fill >= w.N / 2) make_line();
        }
    }
}

static void feed(int kind, int idx, const float *x, size_t n) {
    pthread_mutex_lock(&lk);
    for (int i = 0; i < WF_ENG; ++i)
        if (E[i].kind == kind && E[i].idx == idx) {
            wp = &E[i];
            push(x, n, kind == WF_IQ);
        }
    pthread_mutex_unlock(&lk);
}
void wf_feed_audio(int ch, const float *s, size_t n) {
    if (!s || ch < 0 || ch > 30 || !(atomic_load(&any_slice) & (1 << ch))) return;
    feed(WF_SLICE, ch, s, n);
}
void wf_feed_iq(int idx, const float *iq, size_t frames) {
    if (!iq || idx < 0 || idx > 30 || !(atomic_load(&any_iq) & (1 << idx))) return;
    feed(WF_IQ, idx, iq, frames);
}

void wf_tick(double now) {
    pthread_mutex_lock(&lk);
    int ms = 0, mi = 0;
    for (int i = 0; i < WF_ENG; ++i) {
        if (E[i].kind != WF_OFF && now - E[i].last_req > 15.0) E[i].kind = WF_OFF; // nobody looking
        if (E[i].kind == WF_SLICE && E[i].idx >= 0 && E[i].idx < 31) ms |= 1 << E[i].idx;
        if (E[i].kind == WF_IQ && E[i].idx >= 0 && E[i].idx < 31) mi |= 1 << E[i].idx;
    }
    atomic_store(&any_slice, ms);
    atomic_store(&any_iq, mi);
    pthread_mutex_unlock(&lk);
}

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

void wf_json(struct jbuf *j, int e, uint64_t since, int max_lines) {
    pthread_mutex_lock(&lk);
    jbuf_key(j, "wf");
    jbuf_raw(j, "{");
    if (e < 0 || e >= WF_ENG || E[e].kind == WF_OFF) {
        jbuf_kv_int(j, "on", 0);
        jbuf_kv_int(j, "gen", 0);
        jbuf_kv_int(j, "seq", 0);
        jbuf_raw(j, ",\"lines\":[]}");
        pthread_mutex_unlock(&lk);
        return;
    }
    wp = &E[e];
    jbuf_kv_int(j, "on", 1);
    jbuf_kv_int(j, "gen", (long long) w.gen);
    jbuf_kv_int(j, "seq", (long long) w.seq);
    jbuf_kv_int(j, "cols", w.cols);
    jbuf_kv_int(j, "fft", w.N);
    jbuf_kv_num(j, "lps", w.lps, 2);
    jbuf_kv_num(j, "bin_hz", w.N ? (double) w.rate / w.N : 0, 3);
    // frequency of the first and last column edges (MHz)
    const double bw = w.N ? (double) w.rate / w.N : 0;
    const double off0 = w.real ? w.b0 * bw : (w.b0 - w.N / 2) * bw;
    jbuf_kv_num(j, "lo_mhz", w.base_mhz + off0 / 1e6, 7);
    jbuf_kv_num(j, "hi_mhz", w.base_mhz + (off0 + w.nb * bw) / 1e6, 7);
    jbuf_kv_num(j, "db_floor", DB_FLOOR, 1);
    jbuf_kv_num(j, "db_step", DB_STEP, 2);
    jbuf_key(j, "lines");
    jbuf_raw(j, "[");
    uint64_t first = since + 1;
    if (w.seq >= (uint64_t) max_lines && first < w.seq - (uint64_t) max_lines + 1) first = w.seq - (uint64_t) max_lines + 1;
    if (w.seq >= WF_LINES && first < w.seq - WF_LINES + 1) first = w.seq - WF_LINES + 1;
    if (first <= w.seq0) first = w.seq0 + 1;
    char *enc = malloc(WF_COLS / 3 * 4 + 8);
    bool firstout = true;
    for (uint64_t q = first; enc && q <= w.seq; ++q) {
        const int slot = (int) (q % WF_LINES);
        if (w.s[slot] != q) continue;
        const uint8_t *in = w.ring + (size_t) slot * WF_COLS;
        int o = 0;
        for (int i = 0; i < w.cols; i += 3) {
            const unsigned a = in[i], b = i + 1 < w.cols ? in[i + 1] : 0, c = i + 2 < w.cols ? in[i + 2] : 0;
            const unsigned v = a << 16 | b << 8 | c;
            enc[o++] = B64[v >> 18 & 63], enc[o++] = B64[v >> 12 & 63];
            enc[o++] = i + 1 < w.cols ? B64[v >> 6 & 63] : '=';
            enc[o++] = i + 2 < w.cols ? B64[v & 63] : '=';
        }
        enc[o] = 0;
        char head[64];
        snprintf(head, sizeof(head), "%s[%llu,%.2f,\"", firstout ? "" : ",", (unsigned long long) q, w.t[slot]);
        firstout = false;
        jbuf_raw(j, head);
        jbuf_raw(j, enc);
        jbuf_raw(j, "\"]");
    }
    free(enc);
    jbuf_raw(j, "]}");
    pthread_mutex_unlock(&lk);
}
