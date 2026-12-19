// SPDX-License-Identifier: GPL-3.0-or-later
/// @file wf.h
/// @brief Live spectrum and waterfall lines for the Console page (0.23.0). OctoSkim computes them from the audio or
/// IQ it already receives, for the one slice or IQ stream a browser is looking at; the radio's own panadapters are not
/// used (big, fast pans made the 6700 drop DAX audio, 0.6.3).
#ifndef OCTOSKIM_WF_H
#define OCTOSKIM_WF_H

#include <stddef.h>
#include <stdint.h>
#include "json.h"

enum { WF_OFF = 0, WF_SLICE = 1, WF_IQ = 2 };
#define WF_COLS 768 ///< most columns per line

/// 12 kHz real audio of channel ch (UDP thread). Cheap when that channel isn't being viewed.
void wf_feed_audio(int ch, const float *s, size_t n);
/// Complex IQ (interleaved I,Q) of IQ stream idx at its set rate (IQ UDP thread).
void wf_feed_iq(int idx, const float *iq, size_t frames);

/// Chooses what to draw: kind/idx, input rate, real (audio) or complex (IQ), base_mhz (dial or stream centre), the
/// range lo..hi in Hz (audio Hz, or offset from the centre), and lines per second. Returns the engine showing it (-1 = none); the same view keeps its engine and its lines.
int wf_select(int kind, int idx, int rate, int real, double base_mhz, double lo_hz, double hi_hz, double lps);
/// Appends "wf":{...} with the lines newer than since (0 = the last few hundred).
void wf_json(struct jbuf *j, int engine, uint64_t since, int max_lines);
/// Stops drawing when no browser asked for lines for a while (called once a second).
void wf_tick(double now);

#endif
