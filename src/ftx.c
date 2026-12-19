// FT8 / FT4 decoding from a DAX IQ stream. See ftx.h.
//
// The UDP thread only copies IQ into a ring and keeps the PC time of the ring's sample 0 (smallest arrival delay,
// like the WSPR audio). The band's thread waits for each 7.5 s slot to be complete, takes one FFT of the slot's IQ,
// moves the 6 kHz above each mode's dial frequency down to 0 Hz and inverse-transforms it to 12 kHz real USB audio
// (a brick-wall filter in the frequency domain), then runs ft8_lib on it: FT4 on every 7.5 s slot, FT8 on every 15 s.
#include "ftx.h"

#include <fftw3.h>

#include "wsprd.h" // wsprd_fftw_lock
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


#include <common/monitor.h>
#include <ft8/decode.h>
#include <ft8/message.h>

#define AUDIO_RATE 12000
#define RING_SECONDS 12
#define MAX_CAND 140
#define MAX_DECODED 60
#define LDPC_ITER 25
#define MIN_SCORE 10

static const struct {
    const char *band;
    double ft8, ft4; // dial MHz, 0 = none
} dials[] = {
    {"160", 1.840, 0},     {"80", 3.573, 3.575},  {"60", 5.357, 0},       {"40", 7.074, 7.0475},
    {"30", 10.136, 10.140}, {"20", 14.074, 14.080}, {"17", 18.100, 18.104}, {"15", 21.074, 21.140},
    {"12", 24.915, 24.919}, {"10", 28.074, 28.180}, {"6", 50.313, 50.318},
};

// ---------- callsign hash table (one per mode and band; ft8_lib's interface has no user pointer) ----------
#define HT_SIZE 256
struct hashtab {
    char call[HT_SIZE][12];
    uint32_t hash[HT_SIZE]; // 8 MSBs age, 22 LSBs hash
};
static _Thread_local struct hashtab *cur_ht;

static void ht_age(struct hashtab *h) {
    for (int i = 0; i < HT_SIZE; ++i) {
        if (!h->call[i][0]) continue;
        const uint32_t age = h->hash[i] >> 24;
        if (age > 40) h->call[i][0] = 0, h->hash[i] = 0;
        else h->hash[i] = ((age + 1) << 24) | (h->hash[i] & 0x3FFFFFu);
    }
}
static void ht_add(const char *call, uint32_t hash) {
    struct hashtab *h = cur_ht;
    if (!h) return;
    int idx = (int) ((((hash >> 12) & 0x3FFu) * 23) % HT_SIZE);
    for (int n = 0; n < HT_SIZE && h->call[idx][0]; ++n) {
        if ((h->hash[idx] & 0x3FFFFFu) == hash && strcmp(h->call[idx], call) == 0) {
            h->hash[idx] &= 0x3FFFFFu; // seen again: age 0
            return;
        }
        idx = (idx + 1) % HT_SIZE;
    }
    snprintf(h->call[idx], sizeof(h->call[idx]), "%s", call);
    h->hash[idx] = hash & 0x3FFFFFu;
}
static bool ht_lookup(ftx_callsign_hash_type_t type, uint32_t hash, char *call) {
    struct hashtab *h = cur_ht;
    call[0] = 0;
    if (!h) return false;
    const int shift = type == FTX_CALLSIGN_HASH_10_BITS ? 12 : type == FTX_CALLSIGN_HASH_12_BITS ? 10 : 0;
    int idx = (int) ((((hash << shift) >> 12 & 0x3FFu) * 23) % HT_SIZE);
    for (int n = 0; n < HT_SIZE && h->call[idx][0]; ++n) {
        if (((h->hash[idx] & 0x3FFFFFu) >> shift) == hash) {
            strcpy(call, h->call[idx]);
            return true;
        }
        idx = (idx + 1) % HT_SIZE;
    }
    return false;
}
static ftx_callsign_hash_interface_t hash_if = {.lookup_hash = ht_lookup, .save_hash = ht_add};

// ---------- band ----------
struct ftx_mode {
    bool on;
    ftx_protocol_t proto;
    const char *name;
    double dial_mhz;
    struct hashtab ht;
    monitor_t mon;
};

struct ftx_band {
    char band[8];
    double centre_mhz;
    int rate;
    ftx_decode_cb cb;
    void *user;
    char desc[64];
    struct ftx_mode mode[2]; // FT8, FT4

    // ring of interleaved IQ, indexed by absolute frame number
    float *ring;
    size_t ring_frames;
    _Atomic uint64_t wr;
    _Atomic uint64_t off_bits; // double: PC time of frame 0 (UDP thread writes)
    double off;                // UDP thread's copy
    bool off_set;

    // worker
    pthread_t thr;
    _Atomic bool run;
    size_t L;            // IQ frames in 7.5 s
    fftwf_complex *slot; // 2 x 7.5 s of IQ
    fftwf_complex *spec;
    fftwf_plan fwd4, fwd8;
    float *audio;          // up to 15 s of 12 kHz audio
    fftwf_complex *aspec;  // its half spectrum
    fftwf_plan inv4, inv8;
};

static pthread_mutex_t plan_lock = PTHREAD_MUTEX_INITIALIZER; // FFTW planning isn't thread-safe

static void nap_ms(int ms) {
    struct timespec ts = {ms / 1000, (long) (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double) ts.tv_sec + ts.tv_nsec / 1e9;
}

static void push_at(struct ftx_band *b, const float *iq, size_t frames, double t_first);

void ftx_band_push(struct ftx_band *b, const float *iq, size_t frames) { push_at(b, iq, frames, -1.0); }
void ftx_band_push_timed(struct ftx_band *b, const float *iq, size_t frames, double t_first) {
    push_at(b, iq, frames, t_first);
}

static void push_at(struct ftx_band *b, const float *iq, size_t frames, double t_first) {
    if (!b || frames == 0) return;
    const uint64_t wr = atomic_load(&b->wr);
    for (size_t i = 0; i < frames; ++i) {
        const size_t p = (size_t) ((wr + i) % b->ring_frames);
        b->ring[2 * p] = iq[2 * i];
        b->ring[2 * p + 1] = iq[2 * i + 1];
    }
    const uint64_t end = wr + frames;
    // PC time of frame 0: arrival time minus the frames before it. Follow the smallest (least network delay),
    // creeping up 1 ms per second so clock drift between radio and PC is followed; restart on a big jump.
    const double d = t_first >= 0 ? t_first - (double) wr / b->rate : now_s() - (double) end / b->rate;
    if (!b->off_set || fabs(d - b->off) > 1.0) {
        b->off = d;
        b->off_set = true;
    } else {
        b->off = fmin(b->off + 0.001 * (double) frames / b->rate, d);
    }
    uint64_t bits;
    memcpy(&bits, &b->off, sizeof(bits));
    atomic_store(&b->off_bits, bits);
    atomic_store(&b->wr, end);
}

/// Rough SNR in 2500 Hz, WSJT-X style: strongest tone per symbol against the waterfall's median bin.
static int estimate_snr(const ftx_waterfall_t *wf, const ftx_candidate_t *c, int median) {
    const int nn = wf->protocol == FTX_PROTOCOL_FT4 ? FT4_NN : FT8_NN, tones = wf->protocol == FTX_PROTOCOL_FT4 ? 4 : 8;
    const int base = c->time_offset * wf->block_stride + c->time_sub * wf->freq_osr * wf->num_bins +
                     c->freq_sub * wf->num_bins + c->freq_offset;
    double sig = 0.0;
    int n = 0;
    for (int s = 0; s < nn; ++s) {
        const int blk = c->time_offset + s;
        if (blk < 0 || blk >= wf->num_blocks) continue;
        int best = 0;
        for (int k = 0; k < tones; ++k) {
            const int bin = c->freq_offset + k;
            if (bin < 0 || bin >= wf->num_bins) continue;
            const int v = WF_ELEM_MAG_INT(wf->mag[base + s * wf->block_stride + k]);
            if (v > best) best = v;
        }
        sig += pow(10.0, (best * 0.5 - 120.0) / 10.0);
        ++n;
    }
    if (n == 0) return -30;
    const double noise = pow(10.0, (median * 0.5 - 120.0) / 10.0);
    const double ratio = sig / n / noise - 1.0;
    int snr = (int) lrint(10.0 * log10(ratio > 1e-3 ? ratio : 1e-3) - 26.0); // 6.25 Hz bin -> 2500 Hz
    return snr < -30 ? -30 : snr > 40 ? 40 : snr;
}

/// Sender, grid and CQ from a decoded message, via ft8_lib's field types.
static void parse_fields(const char *text, const ftx_message_offsets_t *off, char *call, size_t calln, char *grid,
                         size_t gridn, bool *cq) {
    call[0] = grid[0] = 0;
    *cq = strncmp(text, "CQ ", 3) == 0;
    for (int i = 0; i < FTX_MAX_MESSAGE_FIELDS && off->offsets[i] >= 0; ++i) {
        const char *f = text + off->offsets[i];
        const size_t len = strcspn(f, " ");
        if (i == 1 && off->types[i] == FTX_FIELD_CALL) {
            const char *s = f;
            size_t l = len;
            if (l >= 2 && s[0] == '<' && s[l - 1] == '>') ++s, l -= 2; // a call known only by its hash
            snprintf(call, calln, "%.*s", (int) l, s);
            if (strcmp(call, "...") == 0) call[0] = 0;
        }
        if (off->types[i] == FTX_FIELD_GRID && len == 4 && strncmp(f, "RR73", 4) != 0) snprintf(grid, gridn, "%.*s", (int) len, f);
    }
}

static int decode_audio(struct ftx_band *b, struct ftx_mode *m, const float *audio, size_t n, int64_t slot) {
    monitor_reset(&m->mon);
    for (size_t pos = 0; pos + (size_t) m->mon.block_size <= n; pos += (size_t) m->mon.block_size)
        monitor_process(&m->mon, audio + pos);
    const ftx_waterfall_t *wf = &m->mon.wf;

    // median waterfall level (noise)
    int median = 0;
    {
        static _Thread_local uint32_t hist[256];
        memset(hist, 0, sizeof(hist));
        const size_t total = (size_t) wf->num_blocks * wf->block_stride;
        for (size_t i = 0; i < total; ++i) hist[WF_ELEM_MAG_INT(wf->mag[i]) & 0xFF]++;
        size_t acc = 0;
        while (median < 255 && (acc += hist[median]) < total / 2) ++median;
    }

    static _Thread_local ftx_candidate_t cand[MAX_CAND];
    const int ncand = ftx_find_candidates(wf, MAX_CAND, cand, MIN_SCORE);
    static _Thread_local ftx_message_t seen[MAX_DECODED];
    int nseen = 0;
    cur_ht = &m->ht;
    for (int i = 0; i < ncand && nseen < MAX_DECODED; ++i) {
        ftx_message_t msg;
        ftx_decode_status_t st;
        if (!ftx_decode_candidate(wf, &cand[i], LDPC_ITER, &msg, &st)) continue;
        bool dup = false;
        for (int k = 0; k < nseen && !dup; ++k) dup = memcmp(seen[k].payload, msg.payload, sizeof(msg.payload)) == 0;
        if (dup) continue;
        seen[nseen++] = msg;
        char text[FTX_MAX_MESSAGE_LENGTH];
        ftx_message_offsets_t off;
        memset(&off, 0xFF, sizeof(off));
        if (ftx_message_decode(&msg, &hash_if, text, &off) != FTX_MESSAGE_RC_OK) continue;
        const float hz = (m->mon.min_bin + cand[i].freq_offset + (float) cand[i].freq_sub / wf->freq_osr) /
                         m->mon.symbol_period;
        const float t = (cand[i].time_offset + (float) cand[i].time_sub / wf->time_osr) * m->mon.symbol_period;
        char call[16], grid[8];
        bool cq;
        parse_fields(text, &off, call, sizeof(call), grid, sizeof(grid), &cq);
        const struct ftx_decode d = {
            .band = b->band, .mode = m->name, .slot = slot, .freq_mhz = m->dial_mhz + hz / 1e6,
            .audio_hz = (int) lrintf(hz), .snr_db = estimate_snr(wf, &cand[i], median), .dt_s = t - 0.5,
            .text = text, .call = call, .grid = grid, .cq = cq,
        };
        b->cb(&d, b->user);
    }
    if (getenv("FTX_DEBUG")) {
        double rms = 0;
        for (size_t i = 0; i < n; ++i) rms += (double) audio[i] * audio[i];
        fprintf(stderr, "[ft8 %sm] %s slot %lld: %d candidates, %d decoded, audio rms %.2e, median %d\n", b->band, m->name,
                (long long) slot, ncand, nseen, sqrt(rms / (double) n), median);
    }
    ht_age(&m->ht);
    cur_ht = NULL;
    return nseen;
}

/// IQ slot spectrum (in b->spec, length Lfft) -> 12 kHz audio of the 6 kHz above dial_mhz -> decode.
static void slot_to_audio(struct ftx_band *b, struct ftx_mode *m, size_t Lfft, double secs, fftwf_plan inv,
                          int64_t slot) {
    const size_t M = (size_t) lrint(AUDIO_RATE * secs); // audio samples
    const double bin_hz = (double) b->rate / (double) Lfft;
    const long k0 = lrint((m->dial_mhz - b->centre_mhz) * 1e6 / bin_hz); // IQ bin of the dial frequency
    const float scale = 1.0f / (float) Lfft;
    for (size_t k = 0; k <= M / 2; ++k) {
        long src = k0 + (long) k;
        if (src < 0) src += (long) Lfft;
        if (src < 0 || src >= (long) Lfft) {
            b->aspec[k][0] = b->aspec[k][1] = 0;
            continue;
        }
        b->aspec[k][0] = b->spec[src][0] * scale;
        b->aspec[k][1] = b->spec[src][1] * scale;
    }
    b->aspec[0][1] = 0; // DC and Nyquist are real
    b->aspec[M / 2][1] = 0;
    fftwf_execute_dft_c2r(inv, b->aspec, b->audio);
    decode_audio(b, m, b->audio, M, slot);
}

static void *band_main(void *arg) {
    struct ftx_band *b = arg;
    const double T4 = 7.5;
    double next_t = 0; // PC time of the next 7.5 s chunk to decode (a multiple of 7.5 s)
    while (atomic_load(&b->run)) {
        nap_ms(200);
        const uint64_t wr = atomic_load(&b->wr);
        if (wr == 0) continue;
        double off;
        const uint64_t bits = atomic_load(&b->off_bits);
        memcpy(&off, &bits, sizeof(off));
        const double t_end = off + (double) wr / b->rate; // PC time of the newest frame
        if (next_t == 0) next_t = ceil((off + (double) (wr > b->ring_frames ? wr - b->ring_frames : 0) / b->rate) / T4) * T4;
        if (t_end < next_t + T4 + 0.1) continue; // the chunk isn't complete yet
        // frames of chunk [next_t, next_t + 7.5)
        const double f0 = (next_t - off) * b->rate;
        const bool ft8_end = fmod(next_t + T4, 15.0) < 0.01; // this chunk ends an FT8 slot
        const double cs = next_t;
        next_t += T4;
        if (getenv("FTX_DEBUG"))
            fprintf(stderr, "[ft8 %sm] chunk %.1f: frames %.0f..%.0f, have %llu, off %.3f\n", b->band, cs, f0,
                    f0 + (double) b->L, (unsigned long long) wr, off);
        if (f0 < 0 || (uint64_t) f0 + b->L > wr || (uint64_t) f0 + b->ring_frames < wr) continue; // fell out of the ring
        const uint64_t start = (uint64_t) llround(f0);
        // keep the previous chunk for FT8: slot holds [prev | this]
        memmove(b->slot, b->slot + b->L, b->L * sizeof(fftwf_complex));
        for (size_t i = 0; i < b->L; ++i) {
            const size_t p = (size_t) ((start + i) % b->ring_frames);
            b->slot[b->L + i][0] = b->ring[2 * p];
            b->slot[b->L + i][1] = b->ring[2 * p + 1];
        }
        if (b->mode[1].on) {
            fftwf_execute_dft(b->fwd4, b->slot + b->L, b->spec);
            slot_to_audio(b, &b->mode[1], b->L, T4, b->inv4, (int64_t) floor(cs));
        }
        if (b->mode[0].on && ft8_end) {
            fftwf_execute_dft(b->fwd8, b->slot, b->spec);
            slot_to_audio(b, &b->mode[0], 2 * b->L, 15.0, b->inv8, (int64_t) llround(cs - T4));
        }
    }
    return NULL;
}

struct ftx_band *ftx_band_start(const char *band, double centre_mhz, int rate, ftx_decode_cb cb, void *user) {
    return ftx_band_start_skip(band, centre_mhz, rate, cb, user, false, false);
}

struct ftx_band *ftx_band_start_skip(const char *band, double centre_mhz, int rate, ftx_decode_cb cb, void *user,
                                     bool skip8, bool skip4) {
    int bi = -1;
    for (size_t i = 0; i < sizeof(dials) / sizeof(dials[0]); ++i)
        if (strcmp(dials[i].band, band) == 0) bi = (int) i;
    if (bi < 0 || rate < 24000 || rate % AUDIO_RATE) return NULL;
    if (getenv("FTX_TEST_CENTRE")) centre_mhz = atof(getenv("FTX_TEST_CENTRE")); // replaying a recording (tests)
    // A mode is covered when dial .. dial + 3.2 kHz sits inside 90% of the stream.
    const double half = rate * 0.45 / 1e6;
    const double d8 = dials[bi].ft8, d4 = dials[bi].ft4;
    const bool on8 = !skip8 && d8 > 0 && d8 > centre_mhz - half && d8 + 0.0032 < centre_mhz + half;
    const bool on4 = !skip4 && d4 > 0 && d4 > centre_mhz - half && d4 + 0.0032 < centre_mhz + half;
    if (!on8 && !on4) return NULL;

    struct ftx_band *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    snprintf(b->band, sizeof(b->band), "%s", band);
    b->centre_mhz = centre_mhz;
    b->rate = rate;
    b->cb = cb;
    b->user = user;
    b->L = (size_t) (rate * 15 / 2);
    b->ring_frames = (size_t) rate * RING_SECONDS;
    b->ring = malloc(b->ring_frames * 2 * sizeof(float));
    b->slot = fftwf_alloc_complex(2 * b->L);
    b->spec = fftwf_alloc_complex(2 * b->L);
    b->audio = fftwf_alloc_real(AUDIO_RATE * 15 + 16);
    b->aspec = fftwf_alloc_complex(AUDIO_RATE * 15 / 2 + 16);
    if (!b->ring || !b->slot || !b->spec || !b->audio || !b->aspec) goto fail;
    memset(b->slot, 0, 2 * b->L * sizeof(fftwf_complex));
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock(); // FFTW's planner isn't thread-safe and WSPR bands now decode in parallel
    b->fwd4 = fftwf_plan_dft_1d((int) b->L, b->slot + b->L, b->spec, FFTW_FORWARD, FFTW_ESTIMATE);
    b->fwd8 = fftwf_plan_dft_1d((int) (2 * b->L), b->slot, b->spec, FFTW_FORWARD, FFTW_ESTIMATE);
    b->inv4 = fftwf_plan_dft_c2r_1d(AUDIO_RATE * 15 / 2, b->aspec, b->audio, FFTW_ESTIMATE);
    b->inv8 = fftwf_plan_dft_c2r_1d(AUDIO_RATE * 15, b->aspec, b->audio, FFTW_ESTIMATE);
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    if (!b->fwd4 || !b->fwd8 || !b->inv4 || !b->inv8) goto fail;

    for (int k = 0; k < 2; ++k) {
        struct ftx_mode *m = &b->mode[k];
        m->on = k == 0 ? on8 : on4;
        m->proto = k == 0 ? FTX_PROTOCOL_FT8 : FTX_PROTOCOL_FT4;
        m->name = k == 0 ? "FT8" : "FT4";
        m->dial_mhz = k == 0 ? d8 : d4;
        if (!m->on) continue;
        const monitor_config_t mc = {.f_min = 100, .f_max = 3100, .sample_rate = AUDIO_RATE, .time_osr = 2,
                                     .freq_osr = 2, .protocol = m->proto};
        monitor_init(&m->mon, &mc);
    }
    int o = 0;
    for (int k = 0; k < 2; ++k)
        if (b->mode[k].on)
            o += snprintf(b->desc + o, sizeof(b->desc) - (size_t) o, "%s%s %.4f", o ? ", " : "", b->mode[k].name,
                          b->mode[k].dial_mhz);
    atomic_store(&b->run, true);
    if (pthread_create(&b->thr, NULL, band_main, b) != 0) goto fail;
    return b;
fail:
    fprintf(stderr, "[ft8 %sm] could not start (out of memory?)\n", band);
    free(b->ring);
    free(b);
    return NULL;
}

const char *ftx_band_describe(const struct ftx_band *b) { return b ? b->desc : ""; }

void ftx_band_stop(struct ftx_band *b) {
    if (!b) return;
    atomic_store(&b->run, false);
    pthread_join(b->thr, NULL);
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock();
    fftwf_destroy_plan(b->fwd4);
    fftwf_destroy_plan(b->fwd8);
    fftwf_destroy_plan(b->inv4);
    fftwf_destroy_plan(b->inv8);
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    for (int k = 0; k < 2; ++k)
        if (b->mode[k].on) monitor_free(&b->mode[k].mon);
    fftwf_free(b->slot);
    fftwf_free(b->spec);
    fftwf_free(b->audio);
    fftwf_free(b->aspec);
    free(b->ring);
    free(b);
}

// ---------- FT8/FT4 from a slice's 12 kHz audio ----------

int ftx_mode_for_dial(double mhz, char *band, size_t bandn) {
    for (size_t i = 0; i < sizeof(dials) / sizeof(dials[0]); ++i) {
        const int m = fabs(mhz - dials[i].ft8) < 0.0002 ? 8 : dials[i].ft4 > 0 && fabs(mhz - dials[i].ft4) < 0.0002 ? 4 : 0;
        if (m) {
            if (band) snprintf(band, bandn, "%s", dials[i].band);
            return m;
        }
    }
    return 0;
}

struct ftx_band *ftx_audio_start(const char *band, int mode, ftx_decode_cb cb, void *user) {
    if (mode != 8 && mode != 4) return NULL;
    struct ftx_band *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    snprintf(b->band, sizeof(b->band), "%s", band);
    b->cb = cb;
    b->user = user;
    struct ftx_mode *m = &b->mode[mode == 8 ? 0 : 1];
    m->on = true;
    m->proto = mode == 8 ? FTX_PROTOCOL_FT8 : FTX_PROTOCOL_FT4;
    m->name = mode == 8 ? "FT8" : "FT4";
    const monitor_config_t mc = {.f_min = 100, .f_max = 3100, .sample_rate = AUDIO_RATE, .time_osr = 2, .freq_osr = 2,
                                 .protocol = m->proto};
    monitor_init(&m->mon, &mc);
    snprintf(b->desc, sizeof(b->desc), "%s", m->name);
    return b;
}

int ftx_audio_decode(struct ftx_band *b, const float *audio, size_t n, int64_t slot, double dial_mhz) {
    if (!b) return 0;
    struct ftx_mode *m = b->mode[0].on ? &b->mode[0] : &b->mode[1];
    m->dial_mhz = dial_mhz;
    if (m->proto == FTX_PROTOCOL_FT8) return decode_audio(b, m, audio, n, slot);
    // FT4: two 7.5 s slots in each 15 s capture
    const size_t half = AUDIO_RATE * 15 / 2;
    int k = decode_audio(b, m, audio, n < half ? n : half, slot);
    if (n > half) k += decode_audio(b, m, audio + half, n - half, slot + 7);
    return k;
}

void ftx_audio_stop(struct ftx_band *b) {
    if (!b) return;
    for (int k = 0; k < 2; ++k)
        if (b->mode[k].on) monitor_free(&b->mode[k].mon);
    free(b);
}
