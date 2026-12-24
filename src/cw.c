// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cw.c
/// @brief CW skimmer engine (see cw.h).
#include "prio.h"
#include "cw.h"

#include <ctype.h>
#include <fftw3.h>

#include "wsprd.h" // wsprd_fftw_lock
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cw_model.h"
#include "platform.h"
#include "scp.h"

// ---- the model's time/frequency grid ---------------------------------------------------------------------------
#define BIN_HZ 12.5             // 3200 Hz / 256
#define FRAME_S 0.015           // 48 samples at 3200 Hz
#define OUT_FPS (3200.0 / 96.0) // model output frames per second (stride 2)
#define HIST_FRAMES 800         // 12 s of spectrum kept (the model's longest window)
#define WIN_OUT 400             // 12 s in output frames
#define STEP_FRAMES 200         // decode every 3 s
#define DETECT_FRAMES 66        // look for signals every ~1 s
#define DETECT_SPAN 200         // ... over the last 3 s
#define MAX_SIGS 96

// ---- stitching (deepcw-engine decode_morse.py PosteriorStitcher, MIT) ------------------------------------------
#define LEFT_CONTEXT_OUT 133    // 4 s
#define FREEZE_GUARD_OUT 67     // 2 s
#define LEFT_RAMP_S 2.0
#define RIGHT_RAMP_S 1.0
#define WORD_BOUNDARY_OUT 67    // ceil(134 hops / 2)
#define MIN_VIEW_WEIGHT 1e-3f
#define UNCOVERED_LOG_PROB -30.0f
#define ROWS 640
#define NCLS CW_MODEL_CLASSES
#define BLANK CW_MODEL_BLANK
#define SPACE 40

// ---- signals and calls ------------------------------------------------------------------------------------------
#define TEXT_LEN 512
#define MAX_CALLS 12
#define CALL_WINDOW_S 600       // a call must be copied twice within 10 minutes
#define RESPOT_S 600            // the same call on the same band and frequency is spotted again after 10 minutes
#define SIG_DROP_S 45           // forget a signal not seen for this long
#define SIG_DECODE_S 20         // decode a signal seen within this long
#define DETECT_SNR_DB 10.0      // keyed peak over the band's noise, per 12.5 Hz bin
#define KEYING_DB 8.0           // peak over its own quiet moments (keyed, not a steady carrier)

static const struct {
    const char *band;
    double lo, hi;
} segments[] = {
    {"2200", 0.1357, 0.1378}, {"630", 0.472, 0.479},
    {"160", 1.800, 1.840}, {"80", 3.500, 3.570}, {"40", 7.000, 7.045},   {"30", 10.100, 10.130},
    {"20", 14.000, 14.070}, {"17", 18.068, 18.095}, {"15", 21.000, 21.070}, {"12", 24.890, 24.915},
    {"10", 28.000, 28.070}, {"6", 50.000, 50.100},
};

bool cw_band_segment(const char *band, double *lo, double *hi) {
    char b[8];
    snprintf(b, sizeof(b), "%s", band);
    const size_t l = strlen(b);
    if (l && (b[l - 1] == 'm' || b[l - 1] == 'M')) b[l - 1] = '\0';
    for (size_t i = 0; i < sizeof(segments) / sizeof(segments[0]); ++i)
        if (!strcmp(segments[i].band, b)) {
            *lo = segments[i].lo;
            *hi = segments[i].hi;
            return true;
        }
    return false;
}

struct stitch {
    int row_base, nrows;
    float sums[ROWS][NCLS];
    float weights[ROWS];
    int covered_end, frozen_end, committed_end;
    int prev_symbol; // 0 none, 1 char, 2 space
    int blank_frames;
    bool has_committed;
};

struct call_seen {
    char call[16];
    int count;
    int64_t first_t, last_t;
    bool cq, de, known;
};

struct signal {
    bool used;
    int k;              // bin index within the band's kept range
    double freq_mhz;
    int64_t first_seen, last_seen;
    float snr_db;
    int wpm;
    struct stitch st;
    char text[TEXT_LEN]; // recent committed text
    size_t text_len;
    uint64_t text_total;   // characters ever committed (positions for the call scan)
    uint64_t scanned_upto; // text_total value up to which tokens were scanned
    struct call_seen calls[MAX_CALLS];
    char last_call[16];
};

struct cw_band {
    char band[8];
    double centre_mhz;
    int rate, N, hop;
    int k0, nk;           // FFT bins kept: shifted index k0 .. k0+nk-1 (shifted: 0 = -rate/2)
    cw_spot_cb cb;
    void *user;

    // IQ ring (UDP thread writes, decoder reads)
    float *ring;          // interleaved I,Q
    size_t ring_frames;
    _Atomic size_t wr, rd;
    _Atomic uint64_t dropped;

    pthread_t thr;
    _Atomic bool run;

    // decoder thread
    fftwf_complex *fin, *fout;
    fftwf_plan plan;
    float *win;
    float *buf;           // last N IQ samples (interleaved)
    size_t buf_fill, buf_pos;
    size_t since_frame;
    float *hist;          // HIST_FRAMES x nk magnitudes, ring
    uint64_t frames;      // spectrum frames made
    float noise;          // band noise power per bin (25th percentile)

    pthread_mutex_t lock; // signals, for the web view
    struct signal sigs[MAX_SIGS];
    _Atomic int64_t decode_us; // time the last decode round took
    _Atomic int nactive;
};

static pthread_mutex_t plan_lock = PTHREAD_MUTEX_INITIALIZER; // FFTW's planner isn't thread-safe
// Lock order: reg_lock (band list) before a band's lock. spot_lock (spot history, respot memory) is taken with a band's
// lock held, so never take a band's lock while holding spot_lock. (0.16.0 used reg_lock for both: the web page's
// /api/cw and a decoding band deadlocked, which froze CW and the web page overnight.)
static pthread_mutex_t reg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t spot_lock = PTHREAD_MUTEX_INITIALIZER;
static struct cw_band *bands[8];

#define SPOT_HIST 300
static struct cw_spot spot_hist[SPOT_HIST];
static int spot_pos, spot_n;
static struct {
    char call[16];
    char band[8];
    double freq;
    int64_t t;
} recent[256];
static int recent_pos;

static int64_t now_unix(void) { return (int64_t) time(NULL); }

// ---------------------------------------------------------------------------------------------------------------------
// Stitching

static void log_softmax(float *v, int n) {
    float mx = v[0];
    for (int i = 1; i < n; ++i) mx = v[i] > mx ? v[i] : mx;
    double s = 0;
    for (int i = 0; i < n; ++i) s += exp((double) v[i] - mx);
    const float l = mx + (float) log(s);
    for (int i = 0; i < n; ++i) v[i] -= l;
}

static float smoothstep(double x) {
    if (x <= 0) return 0.0f;
    if (x >= 1 || isinf(x)) return 1.0f;
    return (float) (x * x * (3.0 - 2.0 * x));
}

static void stitch_reset(struct stitch *s) { memset(s, 0, sizeof(*s)); }

static void stitch_drop_before(struct stitch *s, int frame) {
    int d = frame - s->row_base;
    if (d <= 0) return;
    if (d >= s->nrows) {
        s->row_base = frame;
        s->nrows = 0;
        return;
    }
    memmove(s->sums, s->sums[d], (size_t) (s->nrows - d) * sizeof(s->sums[0]));
    memmove(s->weights, s->weights + d, (size_t) (s->nrows - d) * sizeof(float));
    s->nrows -= d;
    s->row_base = frame;
}

/// logits: T x NCLS for output frames start..start+T-1.
static void stitch_add(struct stitch *s, int start, const float *logits, int T) {
    if (T <= 0) return;
    const int end = start + T;
    if (s->nrows == 0 && s->row_base < start && s->committed_end <= start) s->row_base = s->committed_end > 0 ? s->committed_end : 0;
    if (end - s->row_base > ROWS) { // shouldn't happen; lose the oldest rows rather than overflow
        const int nb = end - ROWS;
        stitch_drop_before(s, nb);
        if (s->committed_end < nb) s->committed_end = nb;
        if (s->frozen_end < nb) s->frozen_end = nb;
    }
    if (s->row_base > start && s->nrows == 0) s->row_base = start;
    while (s->row_base + s->nrows < end) {
        memset(s->sums[s->nrows], 0, sizeof(s->sums[0]));
        s->weights[s->nrows] = 0;
        s->nrows++;
    }
    // log-softmax, dilate the character classes by one frame (keeps short elements from being missed between
    // windows), log-softmax again.
    static _Thread_local float lp[WIN_OUT + 8][NCLS], dl[WIN_OUT + 8][NCLS];
    if (T > WIN_OUT + 8) T = WIN_OUT + 8;
    for (int t = 0; t < T; ++t) {
        memcpy(lp[t], logits + (size_t) t * NCLS, sizeof(lp[t]));
        log_softmax(lp[t], NCLS);
    }
    for (int t = 0; t < T; ++t) {
        for (int c = 0; c < NCLS; ++c) {
            float m = lp[t][c];
            if (c != BLANK) {
                if (t > 0 && lp[t - 1][c] > m) m = lp[t - 1][c];
                if (t + 1 < T && lp[t + 1][c] > m) m = lp[t + 1][c];
            }
            dl[t][c] = m;
        }
        log_softmax(dl[t], NCLS);
    }
    const int f0 = s->frozen_end - start > 0 ? s->frozen_end - start : 0;
    for (int f = f0; f < T; ++f) {
        const double left = start == 0 ? INFINITY : f / OUT_FPS;
        const double right = (T - 1 - f) / OUT_FPS;
        float w = smoothstep(left / LEFT_RAMP_S) * smoothstep(right / RIGHT_RAMP_S);
        if (w < MIN_VIEW_WEIGHT) w = MIN_VIEW_WEIGHT;
        const int row = start + f - s->row_base;
        if (row < 0 || row >= s->nrows) continue;
        for (int c = 0; c < NCLS; ++c) s->sums[row][c] += w * dl[f][c];
        s->weights[row] += w;
    }
    if (end > s->covered_end) s->covered_end = end;
    if (end - FREEZE_GUARD_OUT > s->frozen_end) s->frozen_end = end - FREEZE_GUARD_OUT;
}

struct span {
    int ch, start, end;
};

/// Commits what no later window can change. Appends the new text to out (with a leading space if a word starts).
static size_t stitch_take(struct stitch *s, char *out, size_t outlen) {
    out[0] = '\0';
    const int start = s->committed_end;
    const int n = s->covered_end - start;
    if (n <= 0) return 0;
    static _Thread_local int am[ROWS], idx[ROWS];
    static _Thread_local struct span spans[ROWS];
    for (int i = 0; i < n && i < ROWS; ++i) {
        const int row = start + i - s->row_base;
        int best = BLANK;
        if (row >= 0 && row < s->nrows && s->weights[row] > 0) {
            float bv = -1e30f;
            for (int c = 0; c < NCLS; ++c) {
                const float v = s->sums[row][c] / s->weights[row];
                if (v > bv) bv = v, best = c;
            }
        }
        am[i] = idx[i] = best;
    }
    const int nn = n < ROWS ? n : ROWS;
    // A long run of blanks between two characters is a word space.
    int prev = s->prev_symbol == 1 ? -2 : s->prev_symbol == 2 ? SPACE : -1;
    for (int f = 0; f < nn;) {
        if (idx[f] != BLANK) {
            prev = idx[f++];
            continue;
        }
        const int rs = f;
        while (f < nn && idx[f] == BLANK) ++f;
        const int following = f < nn ? idx[f] : -1;
        const int run = f - rs + (rs == 0 ? s->blank_frames : 0);
        if (run >= WORD_BOUNDARY_OUT && prev != -1 && prev != SPACE && following >= 0 && following != SPACE)
            for (int q = rs; q < f; ++q) idx[q] = SPACE;
    }
    int ns = 0, pi = -1;
    for (int f = 0; f < nn; ++f) {
        const int c = idx[f];
        if (c == BLANK) {
            pi = -1;
            continue;
        }
        if (c == pi) {
            spans[ns - 1].end = start + f;
            continue;
        }
        pi = c;
        spans[ns++] = (struct span){c, start + f, start + f};
    }
    int cc = 0;
    for (int i = 0; i < ns; ++i) {
        if (spans[i].end + 1 >= s->frozen_end) break;
        if (spans[i].ch != SPACE) cc = i + 1;
    }
    size_t o = 0;
    if (cc > 0) {
        bool lead = !s->has_committed || s->prev_symbol == 2, pending = false, any = false;
        for (int i = 0; i < cc; ++i) {
            if (spans[i].ch == SPACE) {
                if (!any) lead = true;
                else pending = true;
                continue;
            }
            if (!any && lead && o + 1 < outlen) out[o++] = ' ';
            if (pending && o + 1 < outlen) out[o++] = ' ';
            pending = false;
            any = true;
            if (o + 1 < outlen && spans[i].ch < 41) out[o++] = cw_model_chars[spans[i].ch];
        }
        out[o] = '\0';
        s->has_committed = true;
        s->committed_end = spans[cc - 1].end + 1;
        s->prev_symbol = 1;
        s->blank_frames = 0;
    }
    int next_char = -1;
    for (int i = cc; i < ns; ++i)
        if (spans[i].ch != SPACE) {
            next_char = spans[i].start;
            break;
        }
    int release_end = s->frozen_end;
    if (next_char >= 0 && next_char < release_end) release_end = next_char;
    release_end -= 1;
    int ps = s->prev_symbol, bf = s->blank_frames;
    for (int f = s->committed_end; f < release_end; ++f) {
        const int i = f - start;
        if (i >= 0 && i < nn && am[i] == SPACE) ps = 2, bf = 0;
        else ++bf;
    }
    if (release_end > s->committed_end) {
        s->prev_symbol = ps;
        s->blank_frames = bf;
        s->committed_end = release_end;
    }
    stitch_drop_before(s, s->committed_end);
    return o;
}

// ---------------------------------------------------------------------------------------------------------------------
// Callsigns

bool cw_is_callsign(const char *s) {
    // [prefix]digit[suffix], optionally /P etc.: K0BUF, VE6KDX, 4X1AB, 9A2XY, JM7OLW, EA8/DL1ABC, W1AW/P
    char base[16];
    const size_t len = strlen(s);
    if (len < 3 || len > 12) return false;
    snprintf(base, sizeof(base), "%s", s);
    char *sl = strchr(base, '/');
    if (sl) {
        // keep the longer part as the call (EA8/DL1ABC -> DL1ABC, W1AW/P -> W1AW)
        *sl = '\0';
        const char *a = base, *b = sl + 1;
        if (strchr(b, '/')) return false;
        if (strlen(b) > strlen(a)) memmove(base, b, strlen(b) + 1);
    }
    const size_t n = strlen(base);
    if (n < 3 || n > 7) return false;
    for (size_t i = 0; i < n; ++i)
        if (!isupper((unsigned char) base[i]) && !isdigit((unsigned char) base[i])) return false;
    // find the area digit: last digit that has letters after it
    int d = -1;
    for (int i = (int) n - 1; i >= 0; --i)
        if (isdigit((unsigned char) base[i])) {
            d = i;
            break;
        }
    if (d < 1 || d > 3 || d == (int) n - 1) return false;
    for (size_t i = (size_t) d + 1; i < n; ++i)
        if (!isupper((unsigned char) base[i])) return false; // suffix: letters only
    if (n - (size_t) d - 1 > 4) return false;
    // prefix (before the digit): 1-3 chars, at least one letter
    bool letter = false;
    for (int i = 0; i < d; ++i) letter |= isupper((unsigned char) base[i]) != 0;
    if (!letter) return false;
    // common words and Q-codes that look like calls
    static const char *not_calls[] = {"5NN", "599", "TU", NULL};
    if (strstr(base, "5NN") || strstr(base, "599")) return false; // a report run into something
    for (int i = 0; not_calls[i]; ++i)
        if (!strcmp(base, not_calls[i])) return false;
    return true;
}

/// Words of a QSO that a split callsign is never made of ("UR 5NN" is not UR5NN).
static bool is_qso_word(const char *w) {
    static const char *q[] = {"UR", "ES", "TU", "RST", "NR", "5NN", "599", "559", "579", "73", "BK", "FB", "GM", "GA",
                              "GE", "HW", "OP", "CQ", "DE", "K", "R", "TNX", "TKS", "QTH", "WX", "NAME", "AGN", NULL};
    for (int i = 0; q[i]; ++i)
        if (!strcmp(w, q[i])) return true;
    return false;
}

static bool is_cq_word(const char *w) {
    // CQ, and what follows it in activity and contest CQs (N1MM's contest list; "CQ WES" = SKCC Weekend Sprintathon)
    static const char *q[] = {"CQ",   "CQCQ", "TEST", "CQTEST", "POTA", "SOTA", "WWFF", "IOTA", "WES", "SKCC", "CWT",
                              "SST",  "MST",  "NS",   "FOC",    "BUG",  "FD",   "SS",   "NAQP", "QRP", "QRPTTF", "WAE",
                              "CWO",  "RTTY", "DX",   "NA",     "EU",   "JA",   "BCC",  "AWT",  "ARRL", "RAC", "ID",
                              "LIDS", "SPRINT", NULL};
    for (int i = 0; q[i]; ++i)
        if (!strcmp(w, q[i])) return true;
    return false;
}

static void spot_store(const struct cw_spot *sp) {
    pthread_mutex_lock(&spot_lock);
    spot_hist[spot_pos] = *sp;
    spot_pos = (spot_pos + 1) % SPOT_HIST;
    if (spot_n < SPOT_HIST) spot_n++;
    pthread_mutex_unlock(&spot_lock);
}

/// Edit distance (insert, delete, change one character) between two short strings.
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

/// Busted copies of one call: one contains the other (K4SW / K4SWL, NZ0T / NZ0TU) or they are at most max_ed
/// edits apart.
static bool similar_call(const char *a, const char *b, int max_ed) {
    if (!strcmp(a, b)) return false;
    if (strstr(a, b) || strstr(b, a)) return true;
    return edit_distance(a, b) <= max_ed;
}

/// True if this call was spotted on this band near this frequency in the last RESPOT_S (and notes it if not).
/// A different but similar call spotted close by counts too: that's the same station, copied wrong.
static bool recently_spotted(const char *call, const char *band, double f, int64_t t) {
    bool seen = false;
    pthread_mutex_lock(&spot_lock);
    for (int i = 0; i < 256 && !seen; ++i)
        if (recent[i].t && t - recent[i].t < RESPOT_S && !strcmp(recent[i].band, band) &&
            ((!strcmp(recent[i].call, call) && fabs(recent[i].freq - f) < 0.001) ||
             (similar_call(recent[i].call, call, 1) && fabs(recent[i].freq - f) < 0.0005) ||
             // on the very same frequency, two letters off (KA8HDT / KQ8HDE, W8EO / AE8EO) is the same station
             (strlen(call) >= 4 && similar_call(recent[i].call, call, 2) && fabs(recent[i].freq - f) < 0.00005)))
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

static void note_call(struct cw_band *b, struct signal *sg, const char *call_in, bool cq, bool de, const char *context) {
    const int64_t t = now_unix();
    const bool list = scp_ready();
    bool known = list && scp_known(call_in);
    char call[16];
    snprintf(call, sizeof(call), "%s", call_in);
    if (list && !known) {
        // One letter off a known call this signal has sent (KQ8HDT -> KA8HDT): count it as that call.
        for (int i = 0; i < MAX_CALLS; ++i)
            if (sg->calls[i].count && sg->calls[i].known && t - sg->calls[i].last_t < CALL_WINDOW_S &&
                similar_call(sg->calls[i].call, call_in, 1)) {
                snprintf(call, sizeof(call), "%s", sg->calls[i].call);
                known = true;
                break;
            }
    }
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
    if (getenv("CW_DEBUG")) fprintf(stderr, "  note %s count %d cq %d de %d @%.2f\n", call, cs->count, cq, de, sg->freq_mhz * 1000);
    cs->cq |= cq;
    cs->de |= de || cq;
    cs->known = known;
    snprintf(sg->last_call, sizeof(sg->last_call), "%s", call);
    // Copies needed: after CQ/TEST/DE twice, elsewhere in a QSO three times; one fewer for a call in the Super Check
    // Partial list.
    // Unusual shapes are mostly busts unless the list knows them: 3 characters (N2Y, M7A) or a 4-letter suffix
    // (WA7AMTM). Those need 4 copies.
    int need = (cs->de ? 2 : 3) - (known ? 1 : 0);
    if (!known) {
        const char *d = call + strlen(call);
        while (d > call && !isdigit((unsigned char) d[-1])) --d;
        if (strlen(call) <= 3 || strlen(d) >= 4) need = 4;
    }
    if (cs->count < need) return;
    // A busted copy of a call this signal sends more often isn't spotted.
    for (int i = 0; i < MAX_CALLS; ++i)
        if (sg->calls[i].count > cs->count && t - sg->calls[i].last_t < CALL_WINDOW_S &&
            similar_call(sg->calls[i].call, call, 1))
            return;
    if (recently_spotted(call, b->band, sg->freq_mhz, t)) return;
    struct cw_spot sp = {0};
    snprintf(sp.call, sizeof(sp.call), "%s", call);
    snprintf(sp.band, sizeof(sp.band), "%s", b->band);
    sp.freq_mhz = sg->freq_mhz;
    sp.snr_db = (int) lroundf(sg->snr_db);
    sp.wpm = sg->wpm;
    sp.cq = cs->cq;
    sp.known = known;
    sp.t = t;
    snprintf(sp.text, sizeof(sp.text), "%s", context);
    spot_store(&sp);
    fprintf(stderr, "[cw %sm] %.2f kHz %s%s %d dB %d WPM: %s\n", b->band, sp.freq_mhz * 1000, call, sp.cq ? " (CQ)" : "",
            sp.snr_db, sp.wpm, context);
    if (b->cb) b->cb(&sp, b->user);
}

/// Looks for callsigns in the words committed since the last scan. The last word is left until a space follows it.
static void scan_calls(struct cw_band *b, struct signal *sg) {
    // Words of the kept text with their absolute end positions.
    char words[64][16];
    uint64_t wend[64];
    int nw = 0;
    const uint64_t base = sg->text_total - sg->text_len;
    size_t i = 0;
    while (i < sg->text_len && nw < 64) {
        while (i < sg->text_len && sg->text[i] == ' ') ++i;
        const size_t s0 = i;
        while (i < sg->text_len && sg->text[i] != ' ') ++i;
        if (i == s0) break;
        if (i == sg->text_len) break; // unfinished word
        const size_t l = i - s0 < 15 ? i - s0 : 15;
        memcpy(words[nw], sg->text + s0, l);
        words[nw][l] = '\0';
        wend[nw++] = base + i;
    }
    for (int w = 0; w < nw; ++w) {
        if (wend[w] <= sg->scanned_upto) continue;
        char cand[32];
        bool joined = false;
        bool glued_de = false;
        snprintf(cand, sizeof(cand), "%s", words[w]);
        // "DEW0BZ", "73DEKA8HDT": DE run into the call (the gap after DE was too short)
        const char *dp = strstr(cand, "DE");
        if (dp && (dp == cand || !strncmp(cand, "73DE", 4)) && cw_is_callsign(dp + 2)) {
            memmove(cand, dp + 2, strlen(dp + 2) + 1);
            glued_de = true;
        }
        if (!glued_de && !cw_is_callsign(cand) && w + 1 < nw && !cw_is_callsign(words[w + 1]) &&
            !is_qso_word(words[w]) && !is_qso_word(words[w + 1])) {
            // "KF 0VZY", "WA5 ZEG": a call split by a gap (but not "UR 5NN")
            snprintf(cand, sizeof(cand), "%s%s", words[w], words[w + 1]);
            if (strlen(cand) > 12 || !cw_is_callsign(cand)) continue;
            joined = true;
        } else if (!cw_is_callsign(cand)) continue;
        bool cq = false;
        for (int p = w - 1; p >= 0 && p >= w - 4 && !cq; --p) {
            if (cw_is_callsign(words[p])) break; // "CQ DE W4TRA K AA0LZ": AA0LZ is answering, not calling CQ
            cq = is_cq_word(words[p]);
        }
        // "DE K0BUF", "73DE K0BUF"
        const size_t pl = w > 0 ? strlen(words[w - 1]) : 0;
        const bool de = glued_de || (pl >= 2 && !strcmp(words[w - 1] + pl - 2, "DE"));
        char ctx[72] = "";
        size_t o = 0;
        for (int p = w - 3 < 0 ? 0 : w - 3; p <= w + 2 && p < nw && o < sizeof(ctx) - 17; ++p)
            o += (size_t) snprintf(ctx + o, sizeof(ctx) - o, "%s%s", o ? " " : "", words[p]);
        note_call(b, sg, cand, cq, de, ctx);
        if (joined) ++w;
    }
    if (nw) sg->scanned_upto = wend[nw - 1];
}

static void append_text(struct signal *sg, const char *t, size_t n) {
    if (!n) return;
    if (n >= TEXT_LEN / 2) n = TEXT_LEN / 2;
    if (sg->text_len + n >= TEXT_LEN) {
        const size_t drop = sg->text_len + n - (TEXT_LEN - 1);
        memmove(sg->text, sg->text + drop, sg->text_len - drop);
        sg->text_len -= drop;
    }
    memcpy(sg->text + sg->text_len, t, n);
    sg->text_len += n;
    sg->text[sg->text_len] = '\0';
    sg->text_total += n;
}

// ---------------------------------------------------------------------------------------------------------------------
// Spectrum, detection, decoding

static inline float *hist_row(struct cw_band *b, uint64_t frame) { return b->hist + (size_t) (frame % HIST_FRAMES) * b->nk; }

static int cmp_float(const void *a, const void *c) {
    const float x = *(const float *) a, y = *(const float *) c;
    return x < y ? -1 : x > y;
}

/// Keyed CW goes up and down within every ~0.4 s, a carrier doesn't: a carrier that fades slowly (QSB) or sits
/// a little above the noise can still pass the whole-span peak/quiet test, which is how a comb of steady
/// carriers came up as "signals" on 80 m behind a low-pass filter. Count the 0.4 s windows whose loudest and
/// quietest 3-frame averages are KEYING_DB apart; keyed signals (and their gaps) pass in most windows.
#define KEY_WIN 27
static bool keyed_often(struct cw_band *b, uint64_t F, int span, int k, float key) {
    int wins = 0, keyed = 0;
    for (int w0 = 0; w0 + KEY_WIN <= span; w0 += KEY_WIN) {
        float hi = 0, lo = 1e30f, s3 = 0, p3[3] = {0};
        for (int f = 0; f < KEY_WIN; ++f) {
            const float m = hist_row(b, F - (uint64_t) span + (uint64_t) (w0 + f))[k], p = m * m;
            s3 += p - p3[f % 3];
            p3[f % 3] = p;
            if (f < 2) continue;
            if (s3 > hi) hi = s3;
            if (s3 < lo) lo = s3;
        }
        ++wins;
        if (lo * key < hi) ++keyed;
    }
    return wins == 0 || keyed * 2 >= wins;
}

static void detect(struct cw_band *b) {
    const uint64_t F = b->frames;
    const int span = F < DETECT_SPAN ? (int) F : DETECT_SPAN;
    if (span < 30) return;
    const int nk = b->nk;
    float *mean = calloc((size_t) nk, sizeof(float)), *peak = calloc((size_t) nk, sizeof(float)),
          *quiet = malloc((size_t) nk * sizeof(float)), *tmp = malloc((size_t) nk * sizeof(float));
    if (!mean || !peak || !quiet || !tmp) goto out;
    for (int k = 0; k < nk; ++k) quiet[k] = 1e30f;
    // Power per bin: mean, loudest 3-frame average (key down), quietest 4-frame average (key up).
    float p3[3] = {0}, p4[4] = {0};
    for (int k = 0; k < nk; ++k) {
        float s3 = 0, s4 = 0, sum = 0;
        for (int f = 0; f < span; ++f) {
            const float m = hist_row(b, F - (uint64_t) span + (uint64_t) f)[k];
            const float p = m * m;
            sum += p;
            s3 += p - p3[f % 3];
            p3[f % 3] = p;
            s4 += p - p4[f % 4];
            p4[f % 4] = p;
            if (f >= 2 && s3 / 3 > peak[k]) peak[k] = s3 / 3;
            if (f >= 3 && s4 / 4 < quiet[k]) quiet[k] = s4 / 4;
        }
        memset(p3, 0, sizeof(p3));
        memset(p4, 0, sizeof(p4));
        mean[k] = sum / span;
    }
    memcpy(tmp, mean, (size_t) nk * sizeof(float));
    qsort(tmp, (size_t) nk, sizeof(float), cmp_float);
    const float noise = tmp[nk / 4] > 0 ? tmp[nk / 4] : 1e-20f;
    b->noise = noise;
    const float thr = noise * powf(10.0f, DETECT_SNR_DB / 10.0f), key = powf(10.0f, KEYING_DB / 10.0f);
    const int64_t t = now_unix();
    pthread_mutex_lock(&b->lock);
    for (int k = 3; k < nk - 3; ++k) {
        const float pk = peak[k];
        if (pk < thr) continue;
        if (pk < peak[k - 1] || pk < peak[k + 1] || pk < peak[k - 2] || pk < peak[k + 2]) continue;
        if (quiet[k] * key > pk) continue;                                  // steady carrier (birdie)
        if (!keyed_often(b, F, span, k, key)) continue;                    // carrier that fades or wobbles
        if (k >= 5 && k < nk - 5 && (peak[k - 5] * 8 > pk || peak[k + 5] * 8 > pk)) continue; // wide signal
        // Known signal within a bin? Follow it. Otherwise a new one.
        struct signal *sg = NULL;
        for (int i = 0; i < MAX_SIGS && !sg; ++i)
            if (b->sigs[i].used && abs(b->sigs[i].k - k) <= 1) sg = &b->sigs[i];
        if (!sg) {
            int slot = -1;
            for (int i = 0; i < MAX_SIGS && slot < 0; ++i)
                if (!b->sigs[i].used) slot = i;
            if (slot < 0) { // full: replace the one heard least recently, if it's stale
                int old = 0;
                for (int i = 1; i < MAX_SIGS; ++i)
                    if (b->sigs[i].last_seen < b->sigs[old].last_seen) old = i;
                if (t - b->sigs[old].last_seen < 10) continue;
                slot = old;
            }
            sg = &b->sigs[slot];
            memset(sg, 0, sizeof(*sg));
            sg->used = true;
            sg->first_seen = t;
            stitch_reset(&sg->st);
            // start its stitching at the oldest frame we still have
            const uint64_t first = F > HIST_FRAMES ? F - HIST_FRAMES : 0;
            sg->st.row_base = sg->st.committed_end = sg->st.frozen_end = sg->st.covered_end = (int) ((first + 1) / 2);
        }
        sg->k = k;
        // carrier frequency: parabolic peak of the mean power
        const double a = mean[k - 1], c = mean[k], d = mean[k + 1];
        const double den = a - 2 * c + d;
        const double off = den < 0 ? 0.5 * (a - d) / den : 0.0;
        const double hz = ((double) (b->k0 + k) - b->N / 2 + (fabs(off) < 1 ? off : 0)) * BIN_HZ;
        sg->freq_mhz = b->centre_mhz + hz / 1e6;
        sg->snr_db = 10.0f * log10f(pk / noise);
        sg->last_seen = t;
    }
    int act = 0;
    for (int i = 0; i < MAX_SIGS; ++i)
        if (b->sigs[i].used) {
            if (t - b->sigs[i].last_seen > SIG_DROP_S) b->sigs[i].used = false;
            else act++;
        }
    atomic_store(&b->nactive, act);
    pthread_mutex_unlock(&b->lock);
out:
    free(mean);
    free(peak);
    free(quiet);
    free(tmp);
}

/// Words per minute from the key-down lengths in the centre bin over the window.
static int estimate_wpm(const float *strip, int T) {
    float *p = malloc((size_t) T * sizeof(float)), *s = malloc((size_t) T * sizeof(float));
    if (!p || !s) {
        free(p);
        free(s);
        return 0;
    }
    for (int t = 0; t < T; ++t) p[t] = s[t] = strip[t * 3 + 1];
    qsort(s, (size_t) T, sizeof(float), cmp_float);
    const float lo = s[T / 5], hi = s[T * 9 / 10], thr = (lo + hi) / 2;
    int runs[256], nr = 0, run = 0;
    for (int t = 0; t < T; ++t) {
        if (p[t] > thr) ++run;
        else {
            if (run && nr < 256) runs[nr++] = run;
            run = 0;
        }
    }
    free(p);
    free(s);
    if (nr < 4) return 0;
    // dots: the shorter third of the key-down runs
    for (int i = 1; i < nr; ++i)
        for (int j = i; j > 0 && runs[j] < runs[j - 1]; --j) {
            const int x = runs[j];
            runs[j] = runs[j - 1];
            runs[j - 1] = x;
        }
    const double dot_s = runs[nr / 4] * FRAME_S;
    int wpm = (int) lround(1.2 / dot_s);
    return wpm < 5 ? 5 : wpm > 60 ? 60 : wpm;
}

/// Normalises a strip in place like deepcw-engine (noise = 90th percentile / Rayleigh factor; log1p).
static void normalise(float *v, int n) {
    float *s = malloc((size_t) n * sizeof(float));
    if (!s) return;
    memcpy(s, v, (size_t) n * sizeof(float));
    qsort(s, (size_t) n, sizeof(float), cmp_float);
    const double rayleigh = sqrt(-2.0 * log(1.0 - 0.9));
    double nl = s[(size_t) floor(0.9 * (n - 1))] / rayleigh;
    if (s[n - 1] * 1e-3 > nl) nl = s[n - 1] * 1e-3;
    if (nl < 1e-5) nl = 1e-5;
    free(s);
    for (int i = 0; i < n; ++i) v[i] = (float) log1p(v[i] / nl);
}

static void decode_round(struct cw_band *b) {
    const uint64_t F = b->frames;
    uint64_t first = F > HIST_FRAMES ? F - HIST_FRAMES : 0;
    if (first & 1) ++first;                      // windows start on an even input frame (output stride 2)
    const int T = (int) (F - first);
    if (T < 134) return;                         // 2 s at least
    const int start_out = (int) (first / 2), To = cw_model_out_len(T);
    const int64_t t = now_unix();
    int idx[MAX_SIGS], n = 0;
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MAX_SIGS; ++i)
        if (b->sigs[i].used && t - b->sigs[i].last_seen <= SIG_DECODE_S && b->sigs[i].k >= 1 && b->sigs[i].k < b->nk - 1)
            idx[n++] = i;
    pthread_mutex_unlock(&b->lock);
    if (!n) return;
    float *in = malloc((size_t) n * T * 3 * sizeof(float)), *out = malloc((size_t) n * To * NCLS * sizeof(float));
    if (!in || !out) goto done;
    for (int j = 0; j < n; ++j) {
        const int k = b->sigs[idx[j]].k;
        float *v = in + (size_t) j * T * 3;
        for (int f = 0; f < T; ++f) {
            const float *row = hist_row(b, first + (uint64_t) f);
            v[f * 3] = row[k - 1];
            v[f * 3 + 1] = row[k];
            v[f * 3 + 2] = row[k + 1];
        }
        b->sigs[idx[j]].wpm = estimate_wpm(v, T);
        normalise(v, T * 3);
    }
    // Batches of up to 16 signals.
    for (int j0 = 0; j0 < n; j0 += 16) {
        const int nb = n - j0 < 16 ? n - j0 : 16;
        if (cw_model_run(in + (size_t) j0 * T * 3, nb, T, out + (size_t) j0 * To * NCLS) != 0) goto done;
    }
    pthread_mutex_lock(&b->lock);
    for (int j = 0; j < n; ++j) {
        struct signal *sg = &b->sigs[idx[j]];
        if (!sg->used) continue;
        stitch_add(&sg->st, start_out, out + (size_t) j * To * NCLS, To);
        char txt[ROWS + 8];
        const size_t m = stitch_take(&sg->st, txt, sizeof(txt));
        if (m) {
            append_text(sg, txt, m);
            scan_calls(b, sg);
        }
    }
    pthread_mutex_unlock(&b->lock);
done:
    free(in);
    free(out);
}

static void *band_main(void *arg) {
    decoder_thread_priority();
    struct cw_band *b = arg;
    const size_t N = (size_t) b->N, hop = (size_t) b->hop;
    float tmp[2 * 512];
    while (atomic_load(&b->run)) {
        const size_t wr = atomic_load(&b->wr), rd = atomic_load(&b->rd);
        if (wr == rd) {
            const struct timespec ts = {0, 5 * 1000000L};
            nanosleep(&ts, NULL);
            continue;
        }
        size_t avail = wr - rd;
        if (avail > 512) avail = 512;
        for (size_t i = 0; i < avail; ++i) {
            const size_t p = (rd + i) % b->ring_frames;
            tmp[2 * i] = b->ring[2 * p];
            tmp[2 * i + 1] = b->ring[2 * p + 1];
        }
        atomic_store(&b->rd, rd + avail);
        for (size_t i = 0; i < avail; ++i) {
            // keep the last N samples (ring, buf_pos = oldest); make a spectrum frame every hop samples
            b->buf[2 * b->buf_pos] = tmp[2 * i];
            b->buf[2 * b->buf_pos + 1] = tmp[2 * i + 1];
            if (++b->buf_pos == N) b->buf_pos = 0;
            if (b->buf_fill < N) b->buf_fill++;
            if (b->buf_fill < N || ++b->since_frame < hop) continue;
            b->since_frame = 0;
            for (size_t q = 0, p = b->buf_pos; q < N; ++q, p = p + 1 == N ? 0 : p + 1) {
                b->fin[q][0] = b->buf[2 * p] * b->win[q];
                b->fin[q][1] = b->buf[2 * p + 1] * b->win[q];
            }
            fftwf_execute(b->plan);
            float *row = hist_row(b, b->frames);
            for (int k = 0; k < b->nk; ++k) {
                // shifted index s -> FFT index (s + N/2) mod N
                const size_t fi = ((size_t) (b->k0 + k) + N / 2) % N;
                row[k] = hypotf(b->fout[fi][0], b->fout[fi][1]);
            }
            b->frames++;
            if (b->frames % DETECT_FRAMES == 0) detect(b);
            if (b->frames % STEP_FRAMES == 0 && cw_model_ready()) {
                struct timespec t0, t1;
                clock_gettime(CLOCK_MONOTONIC, &t0);
                decode_round(b);
                clock_gettime(CLOCK_MONOTONIC, &t1);
                atomic_store(&b->decode_us, (t1.tv_sec - t0.tv_sec) * 1000000LL + (t1.tv_nsec - t0.tv_nsec) / 1000);
            }
        }
    }
    return NULL;
}

struct cw_band *cw_band_start(const char *band, double centre_mhz, int rate, cw_spot_cb cb, void *user) {
    double lo, hi;
    if (!cw_band_segment(band, &lo, &hi) || rate < 24000) return NULL;
    cw_model_init();
    struct cw_band *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    snprintf(b->band, sizeof(b->band), "%s", band);
    b->centre_mhz = centre_mhz;
    b->rate = rate;
    b->N = (int) lround(rate / BIN_HZ);
    b->hop = (int) lround(rate * FRAME_S);
    b->cb = cb;
    b->user = user;
    // Keep the bins of the CW segment that the stream covers (90% of its width), plus 3 bins each side.
    const double half = rate / 2e6 * 0.9;
    if (lo < centre_mhz - half) lo = centre_mhz - half;
    if (hi > centre_mhz + half) hi = centre_mhz + half;
    if (hi <= lo) {
        fprintf(stderr, "[cw %sm] the IQ stream (%.3f MHz +-%.0f kHz) doesn't cover the CW segment\n", band, centre_mhz,
                half * 1000);
        free(b);
        return NULL;
    }
    const int s0 = (int) floor((lo - centre_mhz) * 1e6 / BIN_HZ) - 3, s1 = (int) ceil((hi - centre_mhz) * 1e6 / BIN_HZ) + 3;
    b->k0 = s0 + b->N / 2;
    b->nk = s1 - s0 + 1;
    b->ring_frames = (size_t) rate * 4;
    b->ring = malloc(b->ring_frames * 2 * sizeof(float));
    b->buf = malloc((size_t) b->N * 2 * sizeof(float));
    b->win = malloc((size_t) b->N * sizeof(float));
    b->hist = calloc((size_t) HIST_FRAMES * b->nk, sizeof(float));
    b->fin = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    b->fout = fftwf_malloc(sizeof(fftwf_complex) * (size_t) b->N);
    if (!b->ring || !b->buf || !b->win || !b->hist || !b->fin || !b->fout) goto fail;
    for (int i = 0; i < b->N; ++i) b->win[i] = (float) (0.5 - 0.5 * cos(2 * M_PI * i / b->N)); // periodic Hann
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock(); // FFTW's planner isn't thread-safe and WSPR bands now decode in parallel
    b->plan = fftwf_plan_dft_1d(b->N, b->fin, b->fout, FFTW_FORWARD, FFTW_ESTIMATE);
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    if (!b->plan) goto fail;
    pthread_mutex_init(&b->lock, NULL);
    atomic_store(&b->run, true);
    if (pthread_create(&b->thr, NULL, band_main, b) != 0) goto fail;
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 8; ++i)
        if (!bands[i]) {
            bands[i] = b;
            break;
        }
    pthread_mutex_unlock(&reg_lock);
    fprintf(stderr, "[cw %sm] decoding %.3f-%.3f MHz (%d bins of 12.5 Hz, FFT %d, %s)\n", band, lo, hi, b->nk - 6, b->N,
            cw_model_ready() ? "model ready" : cw_model_error());
    return b;
fail:
    fprintf(stderr, "[cw %sm] out of memory\n", band);
    free(b->ring);
    free(b->buf);
    free(b->win);
    free(b->hist);
    if (b->fin) fftwf_free(b->fin);
    if (b->fout) fftwf_free(b->fout);
    free(b);
    return NULL;
}

void cw_band_push(struct cw_band *b, const float *iq, size_t frames) {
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

size_t cw_band_space(struct cw_band *b) {
    return b->ring_frames - (atomic_load(&b->wr) - atomic_load(&b->rd));
}

void cw_band_dump(struct cw_band *b) {
    pthread_mutex_lock(&b->lock);
    for (int i = 0; i < MAX_SIGS; ++i)
        if (b->sigs[i].used || b->sigs[i].text_len)
            printf("%10.2f kHz %3.0f dB %2d WPM | %s\n", b->sigs[i].freq_mhz * 1000, b->sigs[i].snr_db, b->sigs[i].wpm,
                   b->sigs[i].text);
    pthread_mutex_unlock(&b->lock);
}

void cw_band_stop(struct cw_band *b) {
    if (!b) return;
    pthread_mutex_lock(&reg_lock);
    for (int i = 0; i < 8; ++i)
        if (bands[i] == b) bands[i] = NULL;
    pthread_mutex_unlock(&reg_lock);
    atomic_store(&b->run, false);
    pthread_join(b->thr, NULL);
    pthread_mutex_lock(&plan_lock);
    wsprd_fftw_lock();
    fftwf_destroy_plan(b->plan);
    wsprd_fftw_unlock();
    pthread_mutex_unlock(&plan_lock);
    fftwf_free(b->fin);
    fftwf_free(b->fout);
    free(b->ring);
    free(b->buf);
    free(b->win);
    free(b->hist);
    pthread_mutex_destroy(&b->lock);
    free(b);
}

void cw_clear_spots(void) {
    pthread_mutex_lock(&spot_lock);
    spot_n = spot_pos = 0;
    pthread_mutex_unlock(&spot_lock);
}

static int cmp_sig_freq(const void *a, const void *c) {
    const struct signal *x = *(struct signal *const *) a, *y = *(struct signal *const *) c;
    return x->freq_mhz < y->freq_mhz ? -1 : x->freq_mhz > y->freq_mhz;
}

void cw_json(struct jbuf *j, int max_spots) {
    jbuf_key(j, "cw");
    jbuf_raw(j, "{");
    jbuf_kv_bool(j, "ready", cw_model_ready());
    jbuf_kv_str(j, "error", cw_model_ready() ? "" : cw_model_error());
    jbuf_kv_str(j, "ort", cw_model_ort_version());
    scp_json(j);
    jbuf_key(j, "bands");
    jbuf_raw(j, "[");
    pthread_mutex_lock(&reg_lock);
    const int64_t t = now_unix();
    for (int bi = 0; bi < 8; ++bi) {
        struct cw_band *b = bands[bi];
        if (!b) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", b->band);
        jbuf_kv_num(j, "centre_mhz", b->centre_mhz, 6);
        jbuf_kv_int(j, "decode_ms", atomic_load(&b->decode_us) / 1000);
        jbuf_kv_int(j, "dropped", (long long) atomic_load(&b->dropped));
        jbuf_kv_num(j, "noise_db", b->noise > 0 ? 10 * log10(b->noise) : 0, 1);
        jbuf_key(j, "signals");
        jbuf_raw(j, "[");
        pthread_mutex_lock(&b->lock);
        struct signal *list[MAX_SIGS];
        int n = 0;
        for (int i = 0; i < MAX_SIGS; ++i)
            if (b->sigs[i].used && t - b->sigs[i].last_seen <= SIG_DECODE_S) list[n++] = &b->sigs[i];
        qsort(list, (size_t) n, sizeof(list[0]), cmp_sig_freq);
        for (int i = 0; i < n; ++i) {
            const struct signal *sg = list[i];
            jbuf_item_begin(j);
            jbuf_kv_num(j, "khz", sg->freq_mhz * 1000, 2);
            jbuf_kv_int(j, "snr", lroundf(sg->snr_db));
            jbuf_kv_int(j, "wpm", sg->wpm);
            const char *tx = sg->text_len > 90 ? sg->text + sg->text_len - 90 : sg->text;
            jbuf_kv_str(j, "text", tx);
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
        const struct cw_spot *sp = &spot_hist[(spot_pos - 1 - i + SPOT_HIST) % SPOT_HIST];
        jbuf_item_begin(j);
        jbuf_kv_int(j, "t", sp->t);
        jbuf_kv_str(j, "band", sp->band);
        jbuf_kv_num(j, "khz", sp->freq_mhz * 1000, 2);
        jbuf_kv_str(j, "call", sp->call);
        jbuf_kv_int(j, "snr", sp->snr_db);
        jbuf_kv_int(j, "wpm", sp->wpm);
        jbuf_kv_bool(j, "cq", sp->cq);
        jbuf_kv_bool(j, "known", sp->known);
        jbuf_kv_str(j, "text", sp->text);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&spot_lock);
    jbuf_raw(j, "}");
}
