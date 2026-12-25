// SPDX-License-Identifier: GPL-3.0-or-later
/// @file iq.c
/// @brief DAX IQ streams: packet handling, measurements and WAV recording (see iq.h).
#include "iq.h"
#include "wf.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform.h"
#ifdef HAVE_CW
#include "cw.h"
#include "ftx.h"
#include "rtty.h"
#endif

// Centre of a 192 kHz stream per band: CW segment + WSPR frequency inside the middle ~170 kHz.
static const struct {
    const char *band;
    double centre;
    double low;      // bottom of the band (where the CW is busiest)
} centres[] = {
    {"2200", 0.13675, 0.1357}, // 0.36.0, CW only (VE6KDX): 24 kHz centred on the band (135.7-137.8 kHz) and its WSPR slice
    {"630", 0.4755, 0.472},    // 0.36.0, CW only: 24 kHz centred on the band (472-479 kHz) and its WSPR slice
    {"160", 1.880, 1.800},  // 1.795-1.965: CW 1.800-1.840, WSPR 1.8366
    {"80", 3.575, 3.500},   // 3.490-3.660: CW 3.500-3.600, WSPR 3.5686
    {"60", 5.360, 5.3515},  // 0.28.0: digital modes only (WSPR 5.3647 / 5.2872, FT8 5.357); no CW skimming on 60 m
    {"40", 7.075, 7.000},   // 6.990-7.160: CW 7.000-7.060, WSPR 7.0386
    {"30", 10.125, 10.100}, // whole band 10.100-10.150
    {"20", 14.075, 14.000}, // 13.990-14.160: CW 14.000-14.070, WSPR 14.0956
    {"17", 18.100, 18.068}, // 18.015-18.185: whole band 18.068-18.168
    {"15", 21.075, 21.000}, // 20.990-21.160: CW 21.000-21.150, WSPR 21.0946
    {"12", 24.940, 24.890}, // 24.855-25.025: whole band 24.890-24.990
    {"10", 28.075, 28.000}, // 27.990-28.160: CW 28.000-28.150, WSPR 28.1246
    {"6", 50.075, 50.000},  // 49.990-50.160: CW 50.000-50.100, WSPR 50.293 is outside
};

static int band_index(const char *band) {
    char b[8];
    snprintf(b, sizeof(b), "%s", band);
    const size_t l = strlen(b);
    if (l && (b[l - 1] == 'm' || b[l - 1] == 'M')) b[l - 1] = '\0';
    for (size_t i = 0; i < sizeof(centres) / sizeof(centres[0]); ++i)
        if (!strcmp(centres[i].band, b)) return (int) i;
    return -1;
}

double iq_band_centre(const char *band) {
    const int i = band_index(band);
    return i >= 0 ? centres[i].centre : 0.0;
}

double iq_band_low(const char *band) {
    const int i = band_index(band);
    return i >= 0 ? centres[i].low : 0.0;
}

bool iq_is_iq_class(uint16_t c) { return c >= 0x02E3 && c <= 0x02E6; }

int iq_class_rate(uint16_t c) {
    switch (c) {
        case 0x02E3: return 24000;
        case 0x02E4: return 48000;
        case 0x02E5: return 96000;
        case 0x02E6: return 192000;
        default: return 0;
    }
}

static const struct { const char *band; double lo, hi; } edges[] = {
    {"160", 1.8, 2.0}, {"80", 3.5, 4.0}, {"60", 5.25, 5.45}, {"40", 7.0, 7.3}, {"30", 10.1, 10.15}, {"20", 14.0, 14.35},
    {"17", 18.068, 18.168}, {"15", 21.0, 21.45}, {"12", 24.89, 24.99}, {"10", 28.0, 29.7}, {"6", 50.0, 54.0},
};

const char *iq_band_of(double mhz) {
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); ++i)
        if (mhz >= edges[i].lo && mhz <= edges[i].hi) return edges[i].band;
    return NULL;
}

static iq_tap_fn tap_fn;
void iq_set_tap(iq_tap_fn fn) { tap_fn = fn; }

static struct iq_stream streams[IQ_MAX];
static _Atomic int nstreams;

// One recording at a time.
enum { REC_IDLE, REC_RUNNING, REC_WRITING, REC_DONE, REC_FAILED };
static struct {
    pthread_mutex_t lock;
    _Atomic int state;
    _Atomic int stream;          // index into streams
    float *buf;                  // interleaved I,Q
    size_t cap;                  // frames
    _Atomic size_t n;            // frames recorded
    _Atomic size_t zero_frames;  // frames filled with zeros for lost packets
    int rate;
    int seconds;
    char band[8];
    char path[512];
    char err[160];
    time_t started;
    double size_mb;
} rec = {.lock = PTHREAD_MUTEX_INITIALIZER};
static char rec_dir[512] = ".";

void iq_set_dir(const char *dir) { snprintf(rec_dir, sizeof(rec_dir), "%s", dir && dir[0] ? dir : "."); }

void iq_reset(void) {
    atomic_store(&nstreams, 0);
    memset(streams, 0, sizeof(streams));
}

struct iq_stream *iq_add(const char *band, double centre_mhz, int channel, int rate) {
    const int n = atomic_load(&nstreams);
    if (n >= IQ_MAX) return NULL;
    struct iq_stream *s = &streams[n];
    memset(s, 0, sizeof(*s));
    snprintf(s->band, sizeof(s->band), "%s", band);
    s->centre_mhz = centre_mhz;
    s->channel = channel;
    s->rate_set = rate;
    s->last_count = -1;
    atomic_store(&s->meas_rate, -1);
    atomic_store(&s->meas_pps, -1);
    atomic_store(&s->meas_lost_pm, -1);
    atomic_store(&s->meas_level_cdb, INT32_MIN);
    atomic_store(&nstreams, n + 1);
    return s;
}

int iq_count(void) { return atomic_load(&nstreams); }
struct iq_stream *iq_get(int i) { return i >= 0 && i < atomic_load(&nstreams) ? &streams[i] : NULL; }

struct iq_stream *iq_by_stream(uint32_t id) {
    const int n = atomic_load(&nstreams);
    for (int i = 0; i < n; ++i)
        if (streams[i].stream_id && streams[i].stream_id == id) return &streams[i];
    return NULL;
}

static float rd_f32(const uint8_t *b, bool le) {
    const uint32_t u = le ? ((uint32_t) b[3] << 24 | (uint32_t) b[2] << 16 | (uint32_t) b[1] << 8 | b[0])
                          : ((uint32_t) b[0] << 24 | (uint32_t) b[1] << 16 | (uint32_t) b[2] << 8 | b[3]);
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

/// Largest |value| in the payload read one way; huge, NaN or denormal-only means the wrong byte order.
static double payload_score(const struct vita_packet *p, bool le) {
    const size_t n = p->payload_len / 4;
    double mx = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const float f = rd_f32(p->payload + 4 * i, le);
        if (!isfinite(f)) return INFINITY;
        if (fabsf(f) > mx) mx = fabsf(f);
    }
    return mx;
}

static void *writer_main(void *arg);

static void rec_append(const float *iq, size_t frames) {
    size_t n = atomic_load(&rec.n);
    if (n >= rec.cap) return;
    if (frames > rec.cap - n) frames = rec.cap - n;
    if (iq) memcpy(rec.buf + 2 * n, iq, frames * 2 * sizeof(float));
    else memset(rec.buf + 2 * n, 0, frames * 2 * sizeof(float));
    atomic_store(&rec.n, n + frames);
    if (n + frames >= rec.cap) {
        atomic_store(&rec.state, REC_WRITING);
        pthread_t t;
        if (pthread_create(&t, NULL, writer_main, NULL) == 0) pthread_detach(t);
        else {
            snprintf(rec.err, sizeof(rec.err), "could not start the file writer");
            atomic_store(&rec.state, REC_FAILED);
        }
    }
}

void iq_on_packet(struct iq_stream *s, const struct vita_packet *p) {
    const size_t nf = p->payload_len / 4;
    if (nf < 2) return;
    if (!s->endian_known) {
        // VE6KDX's 6700 sends DAX IQ as little-endian floats on a +-32768 scale (also SparkGap's flex_iq.py); read
        // big-endian they came out near 1e-80 (-803 dBFS, 0.14.4). Pick the order whose values look like samples.
        const double be = payload_score(p, false), le = payload_score(p, true);
        const bool le_ok = isfinite(le) && le > 1e-3 && le < 1e7, be_ok = isfinite(be) && be > 1e-3 && be < 1e7;
        if (!le_ok && !be_ok) return; // silence or garbage: decide on a later packet
        s->le = le_ok || !be_ok;
        s->endian_known = true;
        fprintf(stderr, "[iq %sm] IQ arriving: class 0x%04X, %zu samples/packet, %s floats\n", s->band,
                p->packet_class, nf / 2, s->le ? "little-endian" : "big-endian");
    }
    const size_t frames = nf / 2;
    if (s->last_count >= 0) {
        const unsigned gap = ((unsigned) p->count - (unsigned) s->last_count - 1u) & 0xFu;
        if (gap) {
            atomic_fetch_add(&s->lost_packets, gap);
            atomic_fetch_add(&s->gaps, 1);
            if (atomic_load(&rec.state) == REC_RUNNING && &streams[atomic_load(&rec.stream)] == s &&
                atomic_load(&rec.n) > 0) {
                // Keep the recording's timing right: put silence where the lost packets were.
                atomic_fetch_add(&rec.zero_frames, gap * frames);
                rec_append(NULL, gap * frames);
            }
#ifdef HAVE_CW
            struct cw_band *cwb = atomic_load(&s->cw);
            if (cwb && iq_class_rate(p->packet_class) == s->rate_set) {
                // keep the decoder's timing: silence for what was lost
                static const float zeros[2 * 512];
                for (unsigned q = 0; q < gap; ++q) cw_band_push(cwb, zeros, frames < 512 ? frames : 512);
            }
            struct ftx_band *fb = atomic_load(&s->ftx);
            if (fb && iq_class_rate(p->packet_class) == s->rate_set) {
                static const float zeros[2 * 512];
                for (unsigned q = 0; q < gap; ++q) ftx_band_push(fb, zeros, frames < 512 ? frames : 512);
            }
            struct rtty_band *rb = atomic_load(&s->rtty);
            if (rb && iq_class_rate(p->packet_class) == s->rate_set) {
                static const float zeros[2 * 512];
                for (unsigned q = 0; q < gap; ++q) rtty_band_push(rb, zeros, frames < 512 ? frames : 512);
            }
#endif
            void *tu = atomic_load(&s->tap_user);
            if (tu && tap_fn && iq_class_rate(p->packet_class) == s->rate_set) tap_fn(tu, NULL, gap * frames);
            tu = atomic_load(&s->tap_user2);
            if (tu && tap_fn && iq_class_rate(p->packet_class) == s->rate_set) tap_fn(tu, NULL, gap * frames);
        }
    }
    s->last_count = p->count;
    atomic_store(&s->packet_class, p->packet_class);
    atomic_store(&s->spp, (int) frames);

    float iq[2 * 1024];
    const size_t m = nf > 2048 ? 2048 : nf;
    double pw = 0.0;
    for (size_t i = 0; i < m; ++i) {
        iq[i] = rd_f32(p->payload + 4 * i, s->le) * (1.0f / IQ_FULL_SCALE);
        pw += (double) iq[i] * iq[i];
        if (fabsf(iq[i]) > s->peak) s->peak = fabsf(iq[i]);
    }
    s->pwr_sum += pw;
    atomic_fetch_add(&s->pwr_n, (int64_t) (m / 2));
    uint64_t bits;
    memcpy(&bits, &s->pwr_sum, sizeof(bits));
    atomic_store(&s->pwr_bits, bits);
    atomic_fetch_add(&s->samples, m / 2);
    atomic_fetch_add(&s->packets, 1);

    if (atomic_load(&rec.state) == REC_RUNNING && &streams[atomic_load(&rec.stream)] == s) rec_append(iq, m / 2);
#ifdef HAVE_CW
    struct cw_band *cwb = atomic_load(&s->cw);
    if (cwb && iq_class_rate(p->packet_class) == s->rate_set) cw_band_push(cwb, iq, m / 2);
    struct ftx_band *fb = atomic_load(&s->ftx);
    if (fb && iq_class_rate(p->packet_class) == s->rate_set) ftx_band_push(fb, iq, m / 2);
    struct rtty_band *rb = atomic_load(&s->rtty);
    if (rb && iq_class_rate(p->packet_class) == s->rate_set) rtty_band_push(rb, iq, m / 2);
#endif
    void *tu = atomic_load(&s->tap_user);
    if (tu && tap_fn && iq_class_rate(p->packet_class) == s->rate_set) tap_fn(tu, iq, m / 2);
    tu = atomic_load(&s->tap_user2);
    if (tu && tap_fn && iq_class_rate(p->packet_class) == s->rate_set) tap_fn(tu, iq, m / 2);
    if (iq_class_rate(p->packet_class) == s->rate_set) wf_feed_iq((int) (s - streams), iq, m / 2); // Console waterfall
}

void iq_tick(double now) {
    const int n = atomic_load(&nstreams);
    for (int i = 0; i < n; ++i) {
        struct iq_stream *s = &streams[i];
        const uint64_t smp = atomic_load(&s->samples), pk = atomic_load(&s->packets), lost = atomic_load(&s->lost_packets);
        if (s->stream_id && !s->warned && smp == 0) {
            if (s->first_tick == 0) s->first_tick = now;
            else if (now - s->first_tick > 6.0) {
                s->warned = true;
                fprintf(stderr, "[iq %sm] no IQ has arrived on stream 0x%08X after 6 s\n", s->band, s->stream_id);
                snprintf(s->note, sizeof(s->note), "The radio accepted the stream but no IQ has arrived on it.");
            }
        }
        if (smp > 0 && s->warned) {
            s->warned = false;
            s->note[0] = '\0';
        }
        if (s->prev_t > 0 && now - s->prev_t >= 1.0) {
            const double dt = now - s->prev_t;
            atomic_store(&s->meas_rate, llround((double) (smp - s->prev_samples) / dt));
            atomic_store(&s->meas_pps, llround((double) (pk - s->prev_packets) / dt));
            atomic_store(&s->meas_lost_pm, llround((double) (lost - s->prev_lost) * 60.0 / dt));
            // Mean power since the last tick. The UDP thread keeps adding; take the published sum and count.
            const uint64_t bits = atomic_load(&s->pwr_bits);
            double sum;
            memcpy(&sum, &bits, sizeof(sum));
            const int64_t cnt = atomic_exchange(&s->pwr_n, 0);
            if (cnt > 0 && sum > 0) atomic_store(&s->meas_level_cdb, (int32_t) llround(1000.0 * log10(sum / (double) cnt)));
            s->pwr_sum = 0.0; // racy by at most a packet; only a level display
        } else if (s->prev_t > 0) {
            continue;
        }
        s->prev_t = now;
        s->prev_samples = smp;
        s->prev_packets = pk;
        s->prev_lost = lost;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Recording

static void put_u32(FILE *f, uint32_t v) {
    const uint8_t b[4] = {(uint8_t) v, (uint8_t) (v >> 8), (uint8_t) (v >> 16), (uint8_t) (v >> 24)};
    fwrite(b, 1, 4, f);
}
static void put_u16(FILE *f, uint16_t v) {
    const uint8_t b[2] = {(uint8_t) v, (uint8_t) (v >> 8)};
    fwrite(b, 1, 2, f);
}

static void *writer_main(void *arg) {
    (void) arg;
    pthread_mutex_lock(&rec.lock);
    const size_t n = atomic_load(&rec.n);
    FILE *f = fopen(rec.path, "wb");
    bool ok = f != NULL;
    if (ok) {
        const uint32_t data = (uint32_t) (n * 8);
        fwrite("RIFF", 1, 4, f);
        put_u32(f, 4 + 26 + 12 + 8 + data);
        fwrite("WAVE", 1, 4, f);
        fwrite("fmt ", 1, 4, f);
        put_u32(f, 18);
        put_u16(f, 3);                       // IEEE float
        put_u16(f, 2);                       // I, Q
        put_u32(f, (uint32_t) rec.rate);
        put_u32(f, (uint32_t) rec.rate * 8); // bytes/s
        put_u16(f, 8);                       // block align
        put_u16(f, 32);
        put_u16(f, 0);                       // cbSize
        fwrite("fact", 1, 4, f);
        put_u32(f, 4);
        put_u32(f, (uint32_t) n);
        fwrite("data", 1, 4, f);
        put_u32(f, data);
        // WAV is little-endian; so are x86 and ARM PCs.
        ok = fwrite(rec.buf, sizeof(float) * 2, n, f) == n;
        ok = (fclose(f) == 0) && ok;
    }
    rec.size_mb = n * 8 / 1e6;
    free(rec.buf);
    rec.buf = NULL;
    if (ok) {
        fprintf(stderr, "[iq] saved %.1f s of %sm IQ (%.0f MB) to %s\n", (double) n / rec.rate, rec.band, rec.size_mb,
                rec.path);
        atomic_store(&rec.state, REC_DONE);
    } else {
        snprintf(rec.err, sizeof(rec.err), "could not write %s", rec.path);
        fprintf(stderr, "[iq] %s\n", rec.err);
        atomic_store(&rec.state, REC_FAILED);
    }
    pthread_mutex_unlock(&rec.lock);
    return NULL;
}

int iq_record(int i, int seconds, char *err, size_t errlen) {
    struct iq_stream *s = iq_get(i);
    if (!s || !s->stream_id) return snprintf(err, errlen, "That IQ stream isn't running"), -1;
    const int st = atomic_load(&rec.state);
    if (st == REC_RUNNING || st == REC_WRITING) return snprintf(err, errlen, "A recording is already running"), -1;
    if (seconds < 5) seconds = 5;
    if (seconds > 120) seconds = 120;
    int rate = (int) atomic_load(&s->meas_rate);
    const int cr = iq_class_rate((uint16_t) atomic_load(&s->packet_class));
    if (cr) rate = cr;
    if (rate <= 0) rate = s->rate_set;
    if (rate <= 0 || atomic_load(&s->packets) == 0) return snprintf(err, errlen, "No IQ has arrived on that stream yet"), -1;

    pthread_mutex_lock(&rec.lock);
    free(rec.buf);
    rec.cap = (size_t) rate * (size_t) seconds;
    rec.buf = malloc(rec.cap * 2 * sizeof(float));
    if (!rec.buf) {
        pthread_mutex_unlock(&rec.lock);
        return snprintf(err, errlen, "Not enough memory for %d s of IQ", seconds), -1;
    }
    rec.rate = rate;
    rec.seconds = seconds;
    snprintf(rec.band, sizeof(rec.band), "%s", s->band);
    rec.started = time(NULL);
    struct tm tm;
#ifdef _WIN32
    gmtime_s(&tm, &rec.started);
#else
    gmtime_r(&rec.started, &tm);
#endif
    snprintf(rec.path, sizeof(rec.path), "%s%cOctoSkim-IQ-%sm-%.3fMHz-%dk-%04d%02d%02d-%02d%02d%02dZ.wav", rec_dir,
             OCTOSKIM_PATH_SEP, s->band, s->centre_mhz, rate / 1000, tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    rec.err[0] = '\0';
    atomic_store(&rec.n, 0);
    atomic_store(&rec.zero_frames, 0);
    atomic_store(&rec.stream, i);
    atomic_store(&rec.state, REC_RUNNING);
    pthread_mutex_unlock(&rec.lock);
    fprintf(stderr, "[iq] recording %d s of %sm IQ to %s\n", seconds, s->band, rec.path);
    return 0;
}

void iq_session_end(void) {
    // The UDP thread has stopped. Write what was recorded so far.
    if (atomic_load(&rec.state) != REC_RUNNING) return;
    if (atomic_load(&rec.n) == 0) {
        snprintf(rec.err, sizeof(rec.err), "stopped before any IQ was recorded");
        atomic_store(&rec.state, REC_FAILED);
        return;
    }
    atomic_store(&rec.state, REC_WRITING);
    pthread_t t;
    if (pthread_create(&t, NULL, writer_main, NULL) == 0) pthread_detach(t);
    else atomic_store(&rec.state, REC_FAILED);
}

void iq_json(struct jbuf *j) {
    jbuf_key(j, "iq");
    jbuf_raw(j, "[");
    const int n = atomic_load(&nstreams);
    for (int i = 0; i < n; ++i) {
        const struct iq_stream *s = &streams[i];
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", s->band);
        jbuf_kv_num(j, "centre_mhz", s->centre_mhz, 6);
        jbuf_kv_int(j, "channel", s->channel);
        char id[16];
        snprintf(id, sizeof(id), "0x%08X", s->pan);
        jbuf_kv_str(j, "pan", s->pan ? id : "");
        snprintf(id, sizeof(id), "0x%08X", s->stream_id);
        jbuf_kv_str(j, "stream", s->stream_id ? id : "");
        jbuf_kv_int(j, "rate_set", s->rate_set);
        jbuf_kv_int(j, "rate_class", iq_class_rate((uint16_t) atomic_load(&s->packet_class)));
        jbuf_kv_int(j, "rate_measured", atomic_load(&s->meas_rate));
        jbuf_kv_int(j, "packets", (long long) atomic_load(&s->packets));
        jbuf_kv_int(j, "packets_per_s", atomic_load(&s->meas_pps));
        jbuf_kv_int(j, "samples_per_packet", atomic_load(&s->spp));
        jbuf_kv_int(j, "lost_total", (long long) atomic_load(&s->lost_packets));
        jbuf_kv_int(j, "lost_per_min", atomic_load(&s->meas_lost_pm));
        const int32_t cdb = atomic_load(&s->meas_level_cdb);
        if (cdb != INT32_MIN) jbuf_kv_num(j, "level_dbfs", cdb / 100.0, 1);
        jbuf_kv_str(j, "ant", s->ant);
        jbuf_kv_str(j, "ant_radio", s->ant_radio);
        jbuf_kv_str(j, "note", s->note);
        // What is decoded from this stream right now (CW skimmer and/or the band's ticked modes).
        char modes[48] = "";
#ifdef HAVE_CW
        const char *fd = ftx_band_describe(atomic_load(&streams[i].ftx));
        snprintf(modes, sizeof(modes), "%s%s%s%s%s", atomic_load(&streams[i].cw) ? "CW " : "",
                 atomic_load(&streams[i].rtty) ? "RTTY " : "", atomic_load(&streams[i].tap_user) ? "WSPR " : "",
                 strstr(fd, "FT8") ? "FT8 " : "", strstr(fd, "FT4") ? "FT4 " : "");
#endif
        if (modes[0]) modes[strlen(modes) - 1] = 0;
        jbuf_kv_str(j, "modes", modes);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");

    static const char *names[] = {"idle", "recording", "saving", "done", "failed"};
    const int st = atomic_load(&rec.state);
    jbuf_key(j, "iq_rec");
    jbuf_raw(j, "{");
    jbuf_kv_str(j, "state", names[st]);
    if (st != REC_IDLE) {
        const int si = atomic_load(&rec.stream);
        jbuf_kv_int(j, "stream", si);
        jbuf_kv_str(j, "band", rec.band);
        jbuf_kv_int(j, "seconds", rec.seconds);
        jbuf_kv_num(j, "done_s", rec.rate ? (double) atomic_load(&rec.n) / rec.rate : 0, 1);
        jbuf_kv_num(j, "zero_s", rec.rate ? (double) atomic_load(&rec.zero_frames) / rec.rate : 0, 2);
        jbuf_kv_str(j, "path", rec.path);
        if (st == REC_DONE) jbuf_kv_num(j, "size_mb", rec.size_mb, 0);
        jbuf_kv_str(j, "error", rec.err);
    }
    jbuf_raw(j, "}");
}

/// Whether any running IQ stream decodes FT8 / FT4 now (for the page's countdowns).
void iq_ft_modes(bool *f8, bool *f4) {
#ifdef HAVE_CW
    for (int i = 0; i < iq_count(); ++i) {
        if (!streams[i].stream_id) continue;
        const char *fd = ftx_band_describe(atomic_load(&streams[i].ftx));
        if (strstr(fd, "FT8")) *f8 = true;
        if (strstr(fd, "FT4")) *f4 = true;
    }
#else
    (void) f8;
    (void) f4;
#endif
}
