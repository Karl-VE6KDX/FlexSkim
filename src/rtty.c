// SPDX-License-Identifier: GPL-3.0-or-later
/// @file rtty.c
/// @brief RTTY skimmer engine (see rtty.h).
///
/// The automatic threshold follows fldigi's "optimal ATC" (rtty.cxx, GPL-3.0-or-later, after Kok Chen W7AY's
/// "Improved Automatic Threshold Correction Methods for FSK"); the rest is OctoSkim's own.
#include "prio.h"
#include "rtty.h"

#include <ctype.h>
#include <fftw3.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cw.h"    // cw_is_callsign
#include "scp.h"
#include "wsprd.h" // wsprd_fftw_lock

#define BIN_HZ 11.71875        // 192000/16384, 48000/4096 ...: every IQ rate OctoSkim uses
#define CH_BINS 64             // bins cut out per signal: 750 Hz, so 750 baseband samples/s
#define BAUD 45.45
#define SHIFT_HZ 170.0
#define AVG_S 2.0              // power average for detection
#define DETECT_S 1.0           // look for signals every second
#define TONE_DB 6.0            // each tone over the band's noise (per bin, after averaging)
#define MAX_SIGS 40
#define SIG_DROP_S 30          // forget a signal its tones haven't been seen for this long
#define SIG_SHOW_S 20
#define TEXT_LEN 512
#define MAX_CALLS 12
#define CALL_WINDOW_S 600
#define RESPOT_S 600
#define GOOD_Q 0.82            // framing quality above which a signal's copy is believed

// RTTY sub-bands (where the contest and DX RTTY is), with the FT8/FT4 windows inside them left out.
static const struct {
    const char *band;
    double lo, hi;
    double skip[3]; // FT8/FT4 dial frequencies: dial .. dial+3.2 kHz is left out
} segments[] = {
    {"160", 1.800, 1.850, {1.840, 0, 0}},
    {"80", 3.570, 3.650, {3.573, 3.575, 0}},
    {"40", 7.025, 7.100, {7.0475, 7.074, 0}},
    {"30", 10.130, 10.150, {10.136, 10.140, 0}},
    {"20", 14.0775, 14.150, {14.080, 0, 0}},
    {"17", 18.095, 18.110, {18.100, 18.104, 0}},
    {"15", 21.075, 21.150, {21.140, 0, 0}},
    {"12", 24.910, 24.930, {24.915, 24.919, 0}},
    {"10", 28.0775, 28.150, {0, 0, 0}},
};

static int seg_index(const char *band) {
    char b[8];
    snprintf(b, sizeof(b), "%s", band);
    const size_t l = strlen(b);
    if (l && (b[l - 1] == 'm' || b[l - 1] == 'M')) b[l - 1] = '\0';
    for (size_t i = 0; i < sizeof(segments) / sizeof(segments[0]); ++i)
        if (!strcmp(segments[i].band, b)) return (int) i;
    return -1;
}

bool rtty_band_segment(const char *band, double *lo, double *hi) {
    const int i = seg_index(band);
    if (i < 0) return false;
    *lo = segments[i].lo;
    *hi = segments[i].hi;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// ITA2 / US-TTY

static const char ltrs[32] = {0,   'E', ' ', 'A', ' ', 'S', 'I', 'U', ' ', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
                              'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', 0,   'M', 'X', 'V', 0};
static const char figs_t[32] = {0,   '3', ' ', '-', ' ', '\'', '8', '7', ' ', '$', '4', '\'', ',', '!', ':', '(',
                                '5', '"', ')', '2', '#', '6',  '0', '1', '9', '?', '&', 0,    '.', '/', ';', 0};
#define B_FIGS 27
#define B_LTRS 31
#define B_SPACE 4

char rtty_baudot(int code, bool *figs) {
    code &= 31;
    if (code == B_FIGS) {
        *figs = true;
        return 0;
    }
    if (code == B_LTRS) {
        *figs = false;
        return 0;
    }
    if (code == B_SPACE) *figs = false; // unshift on space (what nearly every RTTY program sends and expects)
    if (code == 5 && *figs) return 0;   // BELL
    return *figs ? figs_t[code] : ltrs[code];
}

int rtty_baudot_encode(char c, bool *figs) {
    c = (char) toupper((unsigned char) c);
    if (c == ' ') return B_SPACE;
    if (c == '\r') return 8;
    if (c == '\n') return 2;
    for (int i = 0; i < 32; ++i)
        if (ltrs[i] == c && isalpha((unsigned char) c)) {
            *figs = false;
            return i;
        }
    for (int i = 0; i < 32; ++i)
        if (figs_t[i] == c && i != 2 && i != 4 && i != 8) {
            *figs = true;
            return i;
        }
    return -1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Structures

struct call_seen {
    char call[16];
    int count;
    int64_t first_t, last_t;
    bool cq, de, known;
};

struct uart {
    int state;          // 0 idle, 1 in a character
    double cnt;         // samples since the start edge
    int bit;            // next bit to sample: 0 start, 1-5 data, 6 stop
    int code;
    bool figs;
    float prev;
    float q;            // framing quality (moving average of stop-bit success)
    uint64_t chars, errors;
    char text[TEXT_LEN];
    size_t text_len;
    uint64_t text_total, scanned_upto;
};

struct signal {
    bool used;
    double fc_hz;            // centre (between mark and space) relative to the stream centre
    int64_t first_seen, last_seen;
    float snr_db;
    double ph_d, ph_t;       // fine-tune and tone oscillator phases
    float mre[24], mim[24], sre[24], sim[24];
    int rpos;
    float menv, mnoise, senv, snoise;
    bool atc_init;
    struct uart u[2];        // normal and reversed shift
    struct call_seen calls[MAX_CALLS];
    char last_call[16];
};

struct rtty_band {
    char band[8];
    double centre_mhz;
    int rate, N, hop;
    int k0, nk;              // detection bins kept: shifted index k0 .. k0+nk-1 (shifted: 0 = -rate/2)
    double fs;               // baseband rate after cutting out (750)
    int Lb;                  // samples per bit at fs
    double lo_hz, hi_hz;     // segment edges relative to the centre
    double skip_hz[3];
    rtty_spot_cb cb;
    void *user;

    float *ring;
    size_t ring_frames;
    _Atomic size_t wr, rd;
    _Atomic uint64_t dropped;
    _Atomic bool busy;       // processing a chunk (rtty_band_pending counts it)

    pthread_t thr;
    _Atomic bool run;

    fftwf_complex *fin, *fout, *rin, *rout, *cin, *cout;
    fftwf_plan plan_win, plan_rect, plan_ch;
    float *win, H[CH_BINS];
    float *buf;
    size_t buf_fill, buf_pos, since;
    uint64_t blocks;
    float *avg;              // averaged power per kept bin
    float noise;
    int hops_per_detect;

    pthread_mutex_t lock;    // signals, for the web view
    struct signal sigs[MAX_SIGS];
    _Atomic int nactive;
};

static pthread_mutex_t plan_lock = PTHREAD_MUTEX_INITIALIZER;
// Lock order as in cw.c: reg_lock before a band's lock; spot_lock is taken with a band's lock held.
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t spot_lock = PTHREAD_MUTEX_INITIALIZER;
static struct rtty_band *bands[8];

#define SPOT_HIST 300
static struct rtty_spot spot_hist[SPOT_HIST];
static int spot_pos, spot_n;
static _Atomic uint64_t spot_total;
static struct {
    char call[16];
    char band[8];
    double freq;
    int64_t t;
} recent[256];
static int recent_pos;

static int64_t now_unix(void) { return (int64_t) time(NULL); }

// ---------------------------------------------------------------------------------------------------------------------
// Callsigns

static bool is_cq_word(const char *w) {
    static const char *q[] = {"CQ",    "CQCQ", "TEST", "CQTEST", "RU",   "RTTY", "WW",  "WPX", "NAQP", "SPRINT",
                              "BARTG", "JARTS", "SCC", "DX",     "POTA", "SOTA", "QRZ", "ARRL", "RAC", "CQRU",
                              "EU",    "NA",   "OK",   "RDXC",   "AA",   "UBA",  "IARU", "VOLTA", NULL};
    for (int i = 0; q[i]; ++i)
        if (!strcmp(w, q[i])) return true;
    return false;
}

static int edit_distance(const char *a, const char *b) {
    const size_t la = strlen(a), lb = strlen(b);
    if (la > 15 || lb > 15) return 99;
    int d[16][16];
    for (size_t i = 0; i <= la; ++i) d[i][0] = (int) i;
    for (size_t j = 0; j <= lb; ++j) d[0][j] = (int) j;
    for (size_t i = 1; i <= la; ++i)
        for (size_t j = 1; j <= lb; ++j) {
            int v = d[i - 1][j - 1] + (a[i - 1] != b[j - 1]);
            if (d[i - 1][j] + 1 < v) v = d[i - 1][j] + 1;
            if (d[i][j - 1] + 1 < v) v = d[i][j - 1] + 1;
            d[i][j] = v;
        }
    return d[la][lb];
}

static bool similar_call(const char *a, const char *b, int max_ed) {
    if (!strcmp(a, b)) return false;
    if (strstr(a, b) || strstr(b, a)) return true;
    return edit_distance(a, b) <= max_ed;
}

static bool recently_spotted(const char *call, const char *band, double f, int64_t t) {
    bool seen = false;
    pthread_mutex_lock(&spot_lock);
    for (int i = 0; i < 256 && !seen; ++i)
        if (recent[i].t && t - recent[i].t < RESPOT_S && !strcmp(recent[i].band, band) &&
            ((!strcmp(recent[i].call, call) && fabs(recent[i].freq - f) < 0.001) ||
             (similar_call(recent[i].call, call, 1) && fabs(recent[i].freq - f) < 0.0003)))
            seen = true;
    if (!seen) {
        snprintf(recent[recent_pos].call, sizeof(recent[0].call), "%s", call);
        snprintf(recent[recent_pos].band, sizeof(recent[0].band), "%s", band);
        recent[recent_pos].freq = f;
        recent[recent_pos].t = t;
        recent_pos = (recent_pos + 1) % 256;
    }
    pthread_mutex_unlock(&spot_lock);
    return seen;
}

static void note_call(struct rtty_band *b, struct signal *sg, int pol, const char *call, bool cq, bool de,
                      const char *context) {
    const int64_t t = now_unix();
    const bool known = scp_ready() && scp_known(call);
    struct call_seen *cs = NULL;
    for (int i = 0; i < MAX_CALLS && !cs; ++i)
        if (sg->calls[i].count && !strcmp(sg->calls[i].call, call)) cs = &sg->calls[i];
    if (cs && t - cs->first_t > CALL_WINDOW_S) cs->count = 0;
    if (!cs || !cs->count) {
        if (!cs) {
            int oldest = 0;
            for (int i = 1; i < MAX_CALLS; ++i)
                if (sg->calls[i].last_t < sg->calls[oldest].last_t) oldest = i;
            cs = &sg->calls[oldest];
        }
        memset(cs, 0, sizeof(*cs));
        snprintf(cs->call, sizeof(cs->call), "%s", call);
        cs->first_t = t;
    }
    cs->count++;
    cs->last_t = t;
    cs->cq |= cq;
    cs->de |= de || cq;
    cs->known = known;
    snprintf(sg->last_call, sizeof(sg->last_call), "%s", call);
    // Copies needed: after CQ/TEST/DE twice, elsewhere three times; one fewer for a call in the Super Check Partial
    // list. Unusual shapes (3 characters, 4-letter suffix) need 4 unless the list knows them.
    int need = (cs->de ? 2 : 3) - (known ? 1 : 0);
    if (!known) {
        const char *d = call + strlen(call);
        while (d > call && !isdigit((unsigned char) d[-1])) --d;
        if (strlen(call) <= 3 || strlen(d) >= 4) need = 4;
    }
    if (cs->count < need) return;
    for (int i = 0; i < MAX_CALLS; ++i) // a busted copy of a call this signal sends more often
        if (sg->calls[i].count > cs->count && t - sg->calls[i].last_t < CALL_WINDOW_S &&
            similar_call(sg->calls[i].call, call, 1))
            return;
    const double mark_mhz = b->centre_mhz + (sg->fc_hz + (pol ? -SHIFT_HZ / 2 : SHIFT_HZ / 2)) / 1e6;
    if (recently_spotted(call, b->band, mark_mhz, t)) return;
    struct rtty_spot sp = {0};
    snprintf(sp.call, sizeof(sp.call), "%s", call);
    snprintf(sp.band, sizeof(sp.band), "%s", b->band);
    sp.freq_mhz = mark_mhz;
    sp.snr_db = (int) lroundf(sg->snr_db);
    sp.cq = cs->cq;
    sp.known = known;
    sp.reversed = pol != 0;
    sp.t = t;
    snprintf(sp.text, sizeof(sp.text), "%s", context);
    pthread_mutex_lock(&spot_lock);
    spot_hist[spot_pos] = sp;
    spot_pos = (spot_pos + 1) % SPOT_HIST;
    if (spot_n < SPOT_HIST) spot_n++;
    pthread_mutex_unlock(&spot_lock);
    atomic_fetch_add(&spot_total, 1);
    fprintf(stderr, "[rtty %sm] %.2f kHz %s%s %d dB%s: %s\n", b->band, sp.freq_mhz * 1000, call, sp.cq ? " (CQ)" : "",
            sp.snr_db, sp.reversed ? " reversed" : "", context);
    if (b->cb) b->cb(&sp, b->user);
}

/// Looks for callsigns in the words finished since the last scan (the last word waits for a space after it).
static void scan_calls(struct rtty_band *b, struct signal *sg, int pol) {
    struct uart *u = &sg->u[pol];
    char words[64][16];
    uint64_t wend[64];
    int nw = 0;
    const uint64_t base = u->text_total - u->text_len;
    size_t i = 0;
    while (i < u->text_len && nw < 64) {
        while (i < u->text_len && u->text[i] == ' ') ++i;
        const size_t s0 = i;
        while (i < u->text_len && u->text[i] != ' ') ++i;
        if (i == s0 || i == u->text_len) break;
        const size_t l = i - s0 < 15 ? i - s0 : 15;
        memcpy(words[nw], u->text + s0, l);
        words[nw][l] = '\0';
        wend[nw++] = base + i;
    }
    for (int w = 0; w < nw; ++w) {
        if (wend[w] <= u->scanned_upto) continue;
        // punctuation glued to a call ("VE6KDX," "K1ABC?") is dropped
        char cand[16];
        snprintf(cand, sizeof(cand), "%s", words[w]);
        size_t l = strlen(cand);
        while (l && !isalnum((unsigned char) cand[l - 1])) cand[--l] = '\0';
        if (!cw_is_callsign(cand)) continue;
        bool cq = false;
        for (int p = w - 1; p >= 0 && p >= w - 4 && !cq; --p) {
            if (cw_is_callsign(words[p]) && strcmp(words[p], cand)) break; // answering, not calling
            cq = is_cq_word(words[p]);
        }
        const bool de = w > 0 && !strcmp(words[w - 1], "DE");
        char ctx[72] = "";
        size_t o = 0;
        for (int p = w - 3 < 0 ? 0 : w - 3; p <= w + 2 && p < nw && o < sizeof(ctx) - 17; ++p)
            o += (size_t) snprintf(ctx + o, sizeof(ctx) - o, "%s%s", o ? " " : "", words[p]);
        note_call(b, sg, pol, cand, cq, de, ctx);
    }
    if (nw) u->scanned_upto = wend[nw - 1];
}

static void put_char(struct uart *u, char c) {
    if (c == '\r' || c == '\n') c = ' ';
    if (c == ' ' && (u->text_len == 0 || u->text[u->text_len - 1] == ' ')) return;
    if (u->text_len + 1 >= TEXT_LEN) {
        const size_t drop = TEXT_LEN / 4;
        memmove(u->text, u->text + drop, u->text_len - drop);
        u->text_len -= drop;
    }
    u->text[u->text_len++] = c;
    u->text[u->text_len] = '\0';
    u->text_total++;
}

// ---------------------------------------------------------------------------------------------------------------------
// Demodulator

static inline float decayavg(float avg, float v, float w) { return avg + (v - avg) / w; }

/// One decision sample v (>0 mark) into a UART. Returns true when a character finished (good or bad).
static void uart_step(struct rtty_band *b, struct signal *sg, int pol, float v) {
    struct uart *u = &sg->u[pol];
    const double L = b->fs / BAUD;
    if (u->state == 0) {
        if (u->prev > 0 && v <= 0) { // mark -> space: a start bit begins
            u->state = 1;
            u->cnt = 0;
            u->bit = 0;
            u->code = 0;
        }
        u->prev = v;
        return;
    }
    u->prev = v;
    u->cnt += 1.0;
    // The bit filter is one bit long, so its output is the whole of bit k at (k + 0.5) bits after the edge it shows.
    if (u->cnt < (u->bit + 0.5) * L) return;
    if (u->bit == 0) {
        if (v > 0) u->state = 0; // a glitch, not a start bit
        else u->bit = 1;
        return;
    }
    if (u->bit <= 5) {
        if (v > 0) u->code |= 1 << (u->bit - 1);
        u->bit++;
        return;
    }
    // stop bit
    u->state = 0;
    const bool ok = v > 0;
    u->q = u->q * 0.92f + (ok ? 0.08f : 0.0f);
    if (!ok) {
        u->errors++;
        return;
    }
    u->chars++;
    const char c = rtty_baudot(u->code, &u->figs);
    if (c) put_char(u, c);
}

static void demod(struct rtty_band *b, struct signal *sg, const fftwf_complex *y, int n) {
    const double dd = 2 * M_PI * (sg->fc_hz - lround(sg->fc_hz / BIN_HZ) * BIN_HZ) / b->fs;
    const double dt = 2 * M_PI * (SHIFT_HZ / 2) / b->fs;
    const int L = b->Lb;
    for (int i = 0; i < n; ++i) {
        // fine tune to the centre
        const float cr = (float) cos(sg->ph_d), ci = (float) -sin(sg->ph_d);
        sg->ph_d += dd;
        if (sg->ph_d > M_PI) sg->ph_d -= 2 * M_PI;
        if (sg->ph_d < -M_PI) sg->ph_d += 2 * M_PI;
        const float zr = y[i][0] * cr - y[i][1] * ci, zi = y[i][0] * ci + y[i][1] * cr;
        // mark is +85 Hz (higher frequency), space -85 Hz
        const float tr = (float) cos(sg->ph_t), ti = (float) sin(sg->ph_t);
        sg->ph_t += dt;
        if (sg->ph_t > M_PI) sg->ph_t -= 2 * M_PI;
        const int p = sg->rpos;
        sg->mre[p] = zr * tr + zi * ti, sg->mim[p] = zi * tr - zr * ti; // z * e^-j
        sg->sre[p] = zr * tr - zi * ti, sg->sim[p] = zi * tr + zr * ti; // z * e^+j
        sg->rpos = (p + 1) % L;
        float a = 0, c = 0, d = 0, e = 0;
        for (int k = 0; k < L; ++k) a += sg->mre[k], c += sg->mim[k], d += sg->sre[k], e += sg->sim[k];
        const float mk = sqrtf(a * a + c * c), sp = sqrtf(d * d + e * e);
        if (!sg->atc_init) {
            sg->menv = sg->senv = fmaxf(mk, sp);
            sg->mnoise = sg->snoise = fminf(mk, sp);
            sg->atc_init = true;
        }
        sg->menv = decayavg(sg->menv, mk, mk > sg->menv ? L / 4.0f : L * 16.0f);
        sg->mnoise = decayavg(sg->mnoise, mk, mk < sg->mnoise ? L / 4.0f : L * 48.0f);
        sg->senv = decayavg(sg->senv, sp, sp > sg->senv ? L / 4.0f : L * 16.0f);
        sg->snoise = decayavg(sg->snoise, sp, sp < sg->snoise ? L / 4.0f : L * 48.0f);
        const float mc = fminf(fmaxf(mk, sg->mnoise), sg->menv), sc = fminf(fmaxf(sp, sg->snoise), sg->senv);
        const float me = sg->menv - sg->mnoise, se = sg->senv - sg->snoise;
        const float v = (mc - sg->mnoise) * me - (sc - sg->snoise) * se - 0.25f * (me * me - se * se);
        uart_step(b, sg, 0, v);
        uart_step(b, sg, 1, -v);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Detection

static int cmp_float(const void *a, const void *c) {
    const float x = *(const float *) a, y = *(const float *) c;
    return x < y ? -1 : x > y;
}

static bool skipped(const struct rtty_band *b, double f_hz) {
    if (f_hz < b->lo_hz || f_hz > b->hi_hz) return true;
    for (int i = 0; i < 3; ++i)
        if (b->skip_hz[i] != 0 && f_hz > b->skip_hz[i] - 100 && f_hz < b->skip_hz[i] + 3300) return true;
    return false;
}

static double bin_hz(const struct rtty_band *b, double k) { return (b->k0 + k - b->N / 2) * BIN_HZ; }

/// Peak position (fractional bin) by a parabola through three bins.
static double interp(const float *v, int k) {
    const double a = v[k - 1], c = v[k], d = v[k + 1];
    const double den = a - 2 * c + d;
    return den < 0 ? k + 0.5 * (a - d) / den : k;
}

static void detect(struct rtty_band *b) {
    const int nk = b->nk;
    float *tmp = malloc(sizeof(float) * (size_t) nk);
    if (!tmp) return;
    memcpy(tmp, b->avg, sizeof(float) * (size_t) nk);
    qsort(tmp, (size_t) nk, sizeof(float), cmp_float);
    b->noise = tmp[nk * 3 / 10];
    free(tmp);
    if (b->noise <= 0) return;
    const float thr = b->noise * powf(10.0f, TONE_DB / 10);
    const int64_t t = now_unix();
    const int s = (int) lround(SHIFT_HZ / BIN_HZ); // 15 (14.5)
    pthread_mutex_lock(&b->lock);
    for (int p = s + 3; p < nk - 3; ++p) {
        const float *A = b->avg;
        if (A[p] < thr || A[p] < A[p - 1] || A[p] < A[p + 1]) continue; // mark: a peak
        int q = -1;
        for (int k = p - s - 2; k <= p - s + 1; ++k)
            if (A[k] >= thr && A[k] >= A[k - 1] && A[k] >= A[k + 1] && (q < 0 || A[k] > A[q])) q = k;
        if (q < 0) continue;
        const float lo = fminf(A[p], A[q]), hi = fmaxf(A[p], A[q]);
        if (hi > lo * 32) continue; // more than 15 dB apart: not one signal (selective fading stays well inside)
        float dip = A[(p + q) / 2];
        for (int k = (p + q) / 2 - 2; k <= (p + q) / 2 + 2; ++k) dip = fminf(dip, A[k]);
        if (dip > lo * 0.5f) continue; // no dip between the tones: a wide signal, not FSK
        const double fm = bin_hz(b, interp(A, p)), fsp = bin_hz(b, interp(A, q));
        if (fabs(fm - fsp - SHIFT_HZ) > 14) continue;
        const double fc = (fm + fsp) / 2;
        if (skipped(b, fc - SHIFT_HZ / 2) || skipped(b, fc + SHIFT_HZ / 2)) continue;
        const float snr = 10 * log10f((A[p] + A[q]) / b->noise);
        struct signal *hit = NULL;
        for (int i = 0; i < MAX_SIGS && !hit; ++i)
            if (b->sigs[i].used && fabs(b->sigs[i].fc_hz - fc) < 50) hit = &b->sigs[i];
        if (hit) {
            hit->fc_hz += 0.3 * (fc - hit->fc_hz); // follow drift
            hit->last_seen = t;
            hit->snr_db = snr;
            continue;
        }
        // keying sidebands of a much stronger signal close by are not a signal of their own
        bool shadow = false;
        for (int i = 0; i < MAX_SIGS && !shadow; ++i)
            shadow = b->sigs[i].used && fabs(b->sigs[i].fc_hz - fc) < 800 && b->sigs[i].snr_db > snr + 20;
        if (shadow) continue;
        int slot = -1;
        for (int i = 0; i < MAX_SIGS && slot < 0; ++i)
            if (!b->sigs[i].used) slot = i;
        if (slot < 0) continue;
        struct signal *sg = &b->sigs[slot];
        memset(sg, 0, sizeof(*sg));
        sg->used = true;
        sg->fc_hz = fc;
        sg->first_seen = sg->last_seen = t;
        sg->snr_db = snr;
        sg->u[0].q = sg->u[1].q = 0.5f;
        if (getenv("RTTY_DEBUG"))
            fprintf(stderr, "  new signal %.2f kHz %.0f dB\n", (b->centre_mhz * 1e6 + fc + SHIFT_HZ / 2) / 1000, snr);
    }
    int n = 0;
    for (int i = 0; i < MAX_SIGS; ++i) {
        if (b->sigs[i].used && t - b->sigs[i].last_seen > SIG_DROP_S) b->sigs[i].used = false;
        n += b->sigs[i].used;
    }
    atomic_store(&b->nactive, n);
    pthread_mutex_unlock(&b->lock);
}

// ---------------------------------------------------------------------------------------------------------------------
// Band thread

static void block(struct rtty_band *b) {
    const size_t N = (size_t) b->N;
    for (size_t q = 0, p = b->buf_pos; q < N; ++q, p = p + 1 == N ? 0 : p + 1) {
        const float re = b->buf[2 * p], im = b->buf[2 * p + 1];
        b->fin[q][0] = re * b->win[q], b->fin[q][1] = im * b->win[q];
        b->rin[q][0] = re, b->rin[q][1] = im;
    }
    fftwf_execute(b->plan_win);
    fftwf_execute(b->plan_rect);
    // average over AVG_S; at the start a plain mean of the blocks so far (one block alone is far too noisy)
    float alpha = (float) ((double) b->hop / b->rate / AVG_S);
    if (alpha < 1.0f / (float) (b->blocks + 1)) alpha = 1.0f / (float) (b->blocks + 1);
    for (int k = 0; k < b->nk; ++k) {
        const size_t fi = ((size_t) (b->k0 + k) + N / 2) % N;
        const float pw = b->fout[fi][0] * b->fout[fi][0] + b->fout[fi][1] * b->fout[fi][1];
        b->avg[k] += alpha * (pw - b->avg[k]);
    }
    // Each signal: cut out its 64 bins, filter, back to time (overlap-save, the middle half of each block is kept).
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MAX_SIGS; ++i) {
        struct signal *sg = &b->sigs[i];
        if (!sg->used) continue;
        const long c = lround(sg->fc_hz / BIN_HZ);
        for (int k = -CH_BINS / 2; k < CH_BINS / 2; ++k) {
            const size_t fi = (size_t) (((c + k) % (long) N + (long) N) % (long) N);
            const float h = b->H[k + CH_BINS / 2];
            b->cin[(k + CH_BINS) % CH_BINS][0] = b->rout[fi][0] * h;
            b->cin[(k + CH_BINS) % CH_BINS][1] = b->rout[fi][1] * h;
        }
        fftwf_execute(b->plan_ch);
        // Bin c moved to 0 Hz relative to this block's first sample; blocks start N/2 apart: (-1)^(c * block)
        const float sgn = ((labs(c) * (long) (b->blocks & 1)) & 1) ? -1.0f : 1.0f;
        fftwf_complex y[CH_BINS / 2];
        for (int m = 0; m < CH_BINS / 2; ++m) {
            y[m][0] = b->cout[CH_BINS / 4 + m][0] * sgn;
            y[m][1] = b->cout[CH_BINS / 4 + m][1] * sgn;
        }
        demod(b, sg, (const fftwf_complex *) y, CH_BINS / 2);
        for (int pol = 0; pol < 2; ++pol)
            if (sg->u[pol].q >= GOOD_Q && sg->u[pol].q >= sg->u[1 - pol].q) scan_calls(b, sg, pol);
            else sg->u[pol].scanned_upto = sg->u[pol].text_total > 16 ? sg->u[pol].text_total - 16 : 0;
    }
    pthread_mutex_unlock(&b->lock);
    b->blocks++;
    if (b->blocks % (uint64_t) b->hops_per_detect == 0 && b->blocks >= (uint64_t) (2 * b->hops_per_detect)) detect(b);
}

static void *band_main(void *arg) {
    decoder_thread_priority();
    struct rtty_band *b = arg;
    const size_t N = (size_t) b->N, hop = (size_t) b->hop;
    float tmp[2 * 1024];
    while (atomic_load(&b->run)) {
        const size_t wr = atomic_load(&b->wr), rd = atomic_load(&b->rd);
        if (wr == rd) {
            const struct timespec ts = {0, 5 * 1000000L};
            nanosleep(&ts, NULL);
            continue;
        }
        atomic_store(&b->busy, true);
        size_t avail = wr - rd;
        if (avail > 1024) avail = 1024;
        for (size_t i = 0; i < avail; ++i) {
            const size_t p = (rd + i) % b->ring_frames;
            tmp[2 * i] = b->ring[2 * p];
            tmp[2 * i + 1] = b->ring[2 * p + 1];
        }
        atomic_store(&b->rd, rd + avail);
        for (size_t i = 0; i < avail; ++i) {
            b->buf[2 * b->buf_pos] = tmp[2 * i];
            b->buf[2 * b->buf_pos + 1] = tmp[2 * i + 1];
            if (++b->buf_pos == N) b->buf_pos = 0;
            if (b->buf_fill < N) b->buf_fill++;
            if (b->buf_fill < N || ++b->since < hop) continue;
            b->since = 0;
            block(b);
        }
        atomic_store(&b->busy, false);
    }
    return NULL;
}

static void free_band(struct rtty_band *b) {
    if (b->plan_win) fftwf_destroy_plan(b->plan_win);
    if (b->plan_rect) fftwf_destroy_plan(b->plan_rect);
    if (b->plan_ch) fftwf_destroy_plan(b->plan_ch);
    fftwf_complex *arr[] = {b->fin, b->fout, b->rin, b->rout, b->cin, b->cout};
    for (size_t i = 0; i < 6; ++i)
        if (arr[i]) fftwf_free(arr[i]);
    free(b->ring);
    free(b->buf);
    free(b->win);
    free(b->avg);
    free(b);
}

struct rtty_band *rtty_band_start(const char *band, double centre_mhz, int rate, rtty_spot_cb cb, void *user) {
    const int si = seg_index(band);
    if (si < 0 || rate < 24000) return NULL;
    double lo = segments[si].lo, hi = segments[si].hi;
    const double half = rate / 2e6 * 0.9;
    if (lo < centre_mhz - half) lo = centre_mhz - half;
    if (hi > centre_mhz + half) hi = centre_mhz + half;
    if (hi - lo < 0.001) {
        fprintf(stderr, "[rtty %sm] the IQ stream (%.3f MHz +-%.0f kHz) doesn't cover the RTTY sub-band\n", band,
                centre_mhz, half * 1000);
        return NULL;
    }
    struct rtty_band *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    snprintf(b->band, sizeof(b->band), "%s", band);
    b->centre_mhz = centre_mhz;
    b->rate = rate;
    b->N = (int) lround(rate / BIN_HZ);
    b->hop = b->N / 2;
    b->fs = CH_BINS * (double) rate / b->N;
    b->Lb = (int) (b->fs / BAUD);
    if (b->Lb > 24) b->Lb = 24;
    b->hops_per_detect = (int) lround(DETECT_S * rate / b->hop);
    if (b->hops_per_detect < 1) b->hops_per_detect = 1;
    b->lo_hz = (lo - centre_mhz) * 1e6;
    b->hi_hz = (hi - centre_mhz) * 1e6;
    for (int i = 0; i < 3; ++i)
        b->skip_hz[i] = segments[si].skip[i] != 0 ? (segments[si].skip[i] - centre_mhz) * 1e6 : 0;
    b->cb = cb;
    b->user = user;
    const int s0 = (int) floor((b->lo_hz - SHIFT_HZ) / BIN_HZ) - 20, s1 = (int) ceil((b->hi_hz + SHIFT_HZ) / BIN_HZ) + 20;
    b->k0 = s0 + b->N / 2;
    b->nk = s1 - s0 + 1;
    if (b->k0 < 0) b->nk += b->k0, b->k0 = 0;
    if (b->k0 + b->nk > b->N) b->nk = b->N - b->k0;
    b->ring_frames = (size_t) rate * 4;
    b->ring = malloc(b->ring_frames * 2 * sizeof(float));
    b->buf = malloc((size_t) b->N * 2 * sizeof(float));
    b->win = malloc((size_t) b->N * sizeof(float));
    b->avg = calloc((size_t) b->nk, sizeof(float));
    b->fin = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    b->fout = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    b->rin = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    b->rout = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    b->cin = fftwf_malloc(sizeof(fftwf_complex) * CH_BINS);
    b->cout = fftwf_malloc(sizeof(fftwf_complex) * CH_BINS);
    if (!b->ring || !b->buf || !b->win || !b->avg || !b->fin || !b->fout || !b->rin || !b->rout || !b->cin || !b->cout) {
        fprintf(stderr, "[rtty %sm] out of memory\n", band);
        free_band(b);
        return NULL;
    }
    for (int i = 0; i < b->N; ++i) b->win[i] = (float) (0.5 - 0.5 * cos(2 * M_PI * i / b->N));
    // Channel filter: flat to 200 Hz from the centre, raised-cosine to nothing at 330 Hz (tones are at +-85 Hz).
    for (int k = -CH_BINS / 2; k < CH_BINS / 2; ++k) {
        const double f = fabs(k * BIN_HZ);
        b->H[k + CH_BINS / 2] = f <= 200 ? 1.0f : f >= 330 ? 0.0f : (float) (0.5 + 0.5 * cos(M_PI * (f - 200) / 130));
    }
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock();
    b->plan_win = fftwf_plan_dft_1d(b->N, b->fin, b->fout, FFTW_FORWARD, FFTW_ESTIMATE);
    b->plan_rect = fftwf_plan_dft_1d(b->N, b->rin, b->rout, FFTW_FORWARD, FFTW_ESTIMATE);
    b->plan_ch = fftwf_plan_dft_1d(CH_BINS, b->cin, b->cout, FFTW_BACKWARD, FFTW_ESTIMATE);
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    if (!b->plan_win || !b->plan_rect || !b->plan_ch) {
        free_band(b);
        return NULL;
    }
    pthread_mutex_init(&b->lock, NULL);
    atomic_store(&b->run, true);
    if (pthread_create(&b->thr, NULL, band_main, b) != 0) {
        pthread_mutex_destroy(&b->lock);
        free_band(b);
        return NULL;
    }
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 8; ++i)
        if (!bands[i]) {
            bands[i] = b;
            break;
        }
    pthread_mutex_unlock(&reg_lock);
    fprintf(stderr, "[rtty %sm] decoding %.4f-%.4f MHz (45.45 baud, 170 Hz shift, FFT %d)\n", band, lo, hi, b->N);
    return b;
}

void rtty_band_push(struct rtty_band *b, const float *iq, size_t frames) {
    if (!b) return;
    const size_t wr = atomic_load(&b->wr), rd = atomic_load(&b->rd);
    if (wr - rd + frames > b->ring_frames) {
        atomic_fetch_add(&b->dropped, frames);
        return;
    }
    for (size_t i = 0; i < frames; ++i) {
        const size_t p = (wr + i) % b->ring_frames;
        b->ring[2 * p] = iq[2 * i];
        b->ring[2 * p + 1] = iq[2 * i + 1];
    }
    atomic_store(&b->wr, wr + frames);
}

size_t rtty_band_space(struct rtty_band *b) {
    return b->ring_frames - (atomic_load(&b->wr) - atomic_load(&b->rd));
}

size_t rtty_band_pending(struct rtty_band *b) {
    return atomic_load(&b->wr) - atomic_load(&b->rd) + (atomic_load(&b->busy) ? 1 : 0);
}

void rtty_band_dump(struct rtty_band *b) {
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MAX_SIGS; ++i) {
        const struct signal *sg = &b->sigs[i];
        if (!sg->used) continue;
        const int pol = sg->u[1].q > sg->u[0].q;
        printf("%10.2f kHz %3.0f dB q %.2f/%.2f%s | %s\n", (b->centre_mhz * 1e6 + sg->fc_hz + SHIFT_HZ / 2) / 1000,
               sg->snr_db, sg->u[0].q, sg->u[1].q, pol ? " rev" : "", sg->u[pol].text);
    }
    pthread_mutex_unlock(&b->lock);
}

void rtty_band_stop(struct rtty_band *b) {
    if (!b) return;
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 8; ++i)
        if (bands[i] == b) bands[i] = NULL;
    pthread_mutex_unlock(&reg_lock);
    atomic_store(&b->run, false);
    pthread_join(b->thr, NULL);
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock();
    fftwf_destroy_plan(b->plan_win);
    fftwf_destroy_plan(b->plan_rect);
    fftwf_destroy_plan(b->plan_ch);
    b->plan_win = b->plan_rect = b->plan_ch = NULL;
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    pthread_mutex_destroy(&b->lock);
    free_band(b);
}

void rtty_clear_spots(void) {
    pthread_mutex_lock(&spot_lock);
    spot_n = spot_pos = 0;
    pthread_mutex_unlock(&spot_lock);
}

uint64_t rtty_spot_count(void) { return atomic_load(&spot_total); }

static int cmp_sig(const void *a, const void *c) {
    const struct signal *x = *(struct signal *const *) a, *y = *(struct signal *const *) c;
    return x->fc_hz < y->fc_hz ? -1 : x->fc_hz > y->fc_hz;
}

void rtty_json(struct jbuf *j, int max_spots) {
    jbuf_key(j, "rtty");
    jbuf_raw(j, "{");
    jbuf_kv_int(j, "total", (long long) atomic_load(&spot_total));
    jbuf_key(j, "bands");
    jbuf_raw(j, "[");
    pthread_mutex_lock(&reg_lock);
    const int64_t t = now_unix();
    for (int bi = 0; bi < 8; ++bi) {
        struct rtty_band *b = bands[bi];
        if (!b) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", b->band);
        jbuf_kv_num(j, "lo_khz", (b->centre_mhz * 1e6 + b->lo_hz) / 1000, 1);
        jbuf_kv_num(j, "hi_khz", (b->centre_mhz * 1e6 + b->hi_hz) / 1000, 1);
        jbuf_kv_int(j, "dropped", (long long) atomic_load(&b->dropped));
        jbuf_key(j, "signals");
        jbuf_raw(j, "[");
        pthread_mutex_lock(&b->lock);
        struct signal *list[MAX_SIGS];
        int n = 0;
        for (int i = 0; i < MAX_SIGS; ++i)
            if (b->sigs[i].used && t - b->sigs[i].last_seen <= SIG_SHOW_S) list[n++] = &b->sigs[i];
        qsort(list, (size_t) n, sizeof(list[0]), cmp_sig);
        for (int i = 0; i < n; ++i) {
            const struct signal *sg = list[i];
            const int pol = sg->u[1].q > sg->u[0].q;
            jbuf_item_begin(j);
            jbuf_kv_num(j, "khz", (b->centre_mhz * 1e6 + sg->fc_hz + (pol ? -1 : 1) * SHIFT_HZ / 2) / 1000, 2);
            jbuf_kv_int(j, "snr", lroundf(sg->snr_db));
            jbuf_kv_int(j, "q", lroundf(sg->u[pol].q * 100));
            jbuf_kv_bool(j, "rev", pol);
            const struct uart *u = &sg->u[pol];
            jbuf_kv_str(j, "text", u->text_len > 90 ? u->text + u->text_len - 90 : u->text);
            jbuf_kv_str(j, "call", sg->last_call);
            jbuf_item_end(j);
        }
        pthread_mutex_unlock(&b->lock);
        jbuf_raw(j, "]");
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&reg_lock);
    jbuf_key(j, "spots");
    pthread_mutex_lock(&spot_lock);
    jbuf_raw(j, "[");
    for (int i = 0; i < spot_n && i < max_spots; ++i) {
        const struct rtty_spot *sp = &spot_hist[(spot_pos - 1 - i + SPOT_HIST) % SPOT_HIST];
        jbuf_item_begin(j);
        jbuf_kv_int(j, "t", sp->t);
        jbuf_kv_str(j, "band", sp->band);
        jbuf_kv_num(j, "khz", sp->freq_mhz * 1000, 2);
        jbuf_kv_str(j, "call", sp->call);
        jbuf_kv_int(j, "snr", sp->snr_db);
        jbuf_kv_bool(j, "cq", sp->cq);
        jbuf_kv_bool(j, "known", sp->known);
        jbuf_kv_bool(j, "rev", sp->reversed);
        jbuf_kv_str(j, "text", sp->text);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&spot_lock);
    jbuf_raw(j, "}");
}
