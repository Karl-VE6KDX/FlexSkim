// SPDX-License-Identifier: GPL-3.0-or-later
#include "slot_timer.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// WSPR: 114 s matches WSJT-X / wsprd (npts = 114 * 12000).
// FST4/FST4W capture lengths are ASSUMPTIONS (period minus a small margin) and must be checked against the
// WSJT-X sources (lib/fst4_decode.f90, and the npts each T/R period uses) before integrating the decoder.
static const struct mode_timing timings[MODE_COUNT] = {
    [MODE_WSPR] = {"WSPR", 120, 114.0},
    [MODE_FST4_15] = {"FST4-15", 15, 14.0},
    [MODE_FST4_30] = {"FST4-30", 30, 29.0},
    [MODE_FST4_60] = {"FST4-60", 60, 59.0},
    [MODE_FST4_120] = {"FST4-120", 120, 118.0},
    [MODE_FST4W_120] = {"FST4W-120", 120, 118.0},
    [MODE_FT8] = {"FT8", 15, 14.8},
    [MODE_FT4] = {"FT4", 15, 14.9},
};

const struct mode_timing *mode_timing_get(enum wspr_mode mode) {
    if (mode < 0 || mode >= MODE_COUNT) return NULL;
    return &timings[mode];
}

int64_t slot_start_for(int64_t t_sec, int period_s) {
    int64_t r = t_sec % period_s;
    if (r < 0) r += period_s;
    return t_sec - r;
}

int slot_assembler_init(struct slot_assembler *sa, enum wspr_mode mode, double min_fill, slot_complete_cb cb,
                        void *user) {
    memset(sa, 0, sizeof(*sa));
    const struct mode_timing *mt = mode_timing_get(mode);
    if (!mt) return -1;
    sa->period_s = mt->period_s;
    sa->capture_n = (size_t) llround(mt->capture_s * SLOT_SAMPLE_RATE);
    sa->buf = calloc(sa->capture_n, sizeof(float));
    if (!sa->buf) return -1;
    sa->slot_start = -1;
    sa->min_fill = min_fill;
    sa->cb = cb;
    sa->user = user;
    return 0;
}

int slot_assembler_init_period(struct slot_assembler *sa, int period_s, double capture_s, double min_fill,
                               slot_complete_cb cb, void *user) {
    memset(sa, 0, sizeof(*sa));
    if (period_s <= 0 || capture_s <= 0) return -1;
    sa->period_s = period_s;
    sa->capture_n = (size_t) llround(capture_s * SLOT_SAMPLE_RATE);
    sa->buf = calloc(sa->capture_n, sizeof(float));
    if (!sa->buf) return -1;
    sa->slot_start = -1;
    sa->min_fill = min_fill;
    sa->cb = cb;
    sa->user = user;
    return 0;
}

void slot_assembler_free(struct slot_assembler *sa) {
    free(sa->buf);
    sa->buf = NULL;
}

static void open_slot(struct slot_assembler *sa, int64_t start) {
    sa->slot_start = start;
    sa->samples_written = 0;
    sa->dispatched = false;
    memset(sa->buf, 0, sa->capture_n * sizeof(float));
}

static void maybe_dispatch(struct slot_assembler *sa) {
    if (sa->dispatched || sa->slot_start < 0) return;
    sa->dispatched = true;
    const double fill = (double) sa->samples_written / (double) sa->capture_n;
    if (fill >= sa->min_fill && sa->cb) sa->cb(sa->slot_start, sa->buf, sa->capture_n, fill, sa->user);
}

void slot_assembler_feed(struct slot_assembler *sa, int64_t t0_sec, double t0_frac, const float *s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        // Absolute time of this sample, split to keep precision.
        const double off = t0_frac + (double) i / SLOT_SAMPLE_RATE;
        const int64_t whole = t0_sec + (int64_t) floor(off);
        const double frac = off - floor(off);

        const int64_t start = slot_start_for(whole, sa->period_s);
        if (start != sa->slot_start) {
            maybe_dispatch(sa); // previous slot ended without reaching capture_n (gap at the end)
            open_slot(sa, start);
        }
        if (sa->dispatched) continue; // past the capture window, waiting for the next slot

        const double t_in_slot = (double) (whole - start) + frac;
        const size_t idx = (size_t) llround(t_in_slot * SLOT_SAMPLE_RATE);
        if (idx < sa->capture_n) {
            sa->buf[idx] = s[i];
            sa->samples_written++;
        }
        if (idx + 1 >= sa->capture_n) maybe_dispatch(sa);
    }
}
