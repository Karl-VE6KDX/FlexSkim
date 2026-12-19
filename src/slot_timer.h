// SPDX-License-Identifier: GPL-3.0-or-later
/// @file slot_timer.h
/// @brief UTC T/R slot alignment and capture for WSPR / FST4 / FST4W.
///
/// Time comes from the VITA-49 packet timestamps (integer = UNIX seconds, fractional = sample count since the top of
/// the second, per the libwaveform docs), so the capture window is aligned to the radio's clock, not the host's.
/// If the radio's clock is not GPS/NTP disciplined, the decoder's DT will show the error.
///
/// A slot starts when (epoch_seconds % period == 0). Samples are written at the index implied by their timestamp, so
/// dropped packets become zero-filled gaps instead of shifting the rest of the slot.
#ifndef OCTOSKIM_SLOT_TIMER_H
#define OCTOSKIM_SLOT_TIMER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SLOT_SAMPLE_RATE 12000

enum wspr_mode {
    MODE_WSPR,      ///< 120 s period, wsprd reads 114 s of 12 kHz audio
    MODE_FST4_15,
    MODE_FST4_30,
    MODE_FST4_60,
    MODE_FST4_120,
    MODE_FST4W_120,
    MODE_FT8,       ///< 15 s period (ft8_lib decodes it)
    MODE_FT4,       ///< 7.5 s period, captured as 15 s (two slots)
    MODE_COUNT
};

struct mode_timing {
    const char *name;
    int period_s;     ///< T/R period, slot starts at epoch % period == 0
    double capture_s; ///< Seconds of audio handed to the decoder
};

const struct mode_timing *mode_timing_get(enum wspr_mode mode);

/// UTC second at which the slot containing t starts.
int64_t slot_start_for(int64_t t_sec, int period_s);

/// Called when a slot's capture window is full. buf is owned by the assembler and is only valid during the call;
/// copy it if decoding happens elsewhere (it should: see main.c).
typedef void (*slot_complete_cb)(int64_t slot_start, const float *buf, size_t n, double fill_ratio, void *user);

struct slot_assembler {
    int period_s;
    size_t capture_n;       ///< capture_s * 12000
    float *buf;
    int64_t slot_start;     ///< -1 when no slot is open
    size_t samples_written; ///< Count of real samples placed in buf (for fill ratio)
    bool dispatched;        ///< Callback already fired for this slot
    double min_fill;        ///< Slots less full than this are discarded (e.g. we started mid-slot)
    slot_complete_cb cb;
    void *user;
};

int slot_assembler_init(struct slot_assembler *sa, enum wspr_mode mode, double min_fill, slot_complete_cb cb,
                        void *user);
/// Same with any period and capture length (FST4 / FST4W: up to 1800 s).
int slot_assembler_init_period(struct slot_assembler *sa, int period_s, double capture_s, double min_fill,
                               slot_complete_cb cb, void *user);
void slot_assembler_free(struct slot_assembler *sa);

/// Feed a block of 12 kHz mono samples whose first sample is at t0_sec + t0_frac.
void slot_assembler_feed(struct slot_assembler *sa, int64_t t0_sec, double t0_frac, const float *s, size_t n);

#endif // OCTOSKIM_SLOT_TIMER_H
