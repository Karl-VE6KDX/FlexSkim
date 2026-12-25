// SPDX-License-Identifier: GPL-3.0-or-later
/// @file main.c
/// @brief OctoSkim: a headless SmartSDR API client that decodes WSPR on up to 8 slices at once, posts the decodes as
///        Panadapter spots, optionally reports them to WSPRnet, and serves a web GUI.
///
/// A "session" is one connection to the radio:
///   1. Connect to the radio's API on TCP 4992, open a UDP socket, send "client udpport <port>" (or, if the radio
///      refuses, send "client udp_register handle=0x<handle>" over UDP, as kc2g-flex-tools/flexclient does).
///   2. Find the SmartSDR GUI client (by station name) and "client bind client_id=<uuid>" to it.
///   3. Either open our own slices ("slice create freq=<MHz> mode=DIGU ant=<ANT>", when manage_slices is on) or use
///      the station's open slices. For each slice:
///        slice set <idx> dax=<ch>
///        dax audio set <ch> slice=<idx>
///        stream create type=dax_rx dax_channel=<ch>        -> stream ID
///        audio stream 0x<id> slice <idx> gain <g>
///   4. Receive VITA-49 audio on UDP, route by stream ID to that slice's pipeline.
///   5. On stop: remove our streams, and the slices we opened.
/// Sessions restart automatically after a lost connection, and when settings change from the web page.
///
/// Per slice: 24 kHz -> 12 kHz decimator -> lock-free ring -> UTC slot assembler (114 s, epoch % 120 == 0)
/// A decoder thread pool takes finished slots, so capture never waits on decoding.

#include <getopt.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <ctype.h>
#ifndef OCTOSKIM_VERSION
#define OCTOSKIM_VERSION "dev"
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/timex.h>
#endif
#include <time.h>
#include <unistd.h>

#include "config.h"
#ifdef HAVE_CW
#include "cw.h"
#include "ftx.h"
#include "rtty.h"
#include "outfeed.h"
#include "sched.h"
#endif
#include "decoder.h"
#include "decoder_fst4.h"
#include "flex_api.h"
#include "httpd.h"
#include "iq.h"
#include "scp.h"
#include "json.h"
#include "platform.h"
#include "radio_status.h"
#include "discovery.h"
#include "resample.h"
#include "wf.h"
#include "logring.h"
#include "ring_buffer.h"
#include "slot_timer.h"
#include "spots.h"
#include "spotlist.h"
#include "cluster.h"
#include "ag.h"
#include "dxcc.h"
#include "dxlog.h"
#include <dirent.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#endif
#include "state.h"
#include "vita49.h"
#include "web_assets.h"
#include "wsprnet.h"

#include "app.h"

struct app g;


// ****************************************
// API status handling (reader thread)
// ****************************************

void on_status(uint32_t from, int ntok, char **tok, void *user) {
    (void) from;
    (void) user;
    if (rs_on_status(ntok, tok) && strcmp(tok[0], "radio") != 0) return; // meter, gps, interlock, atu
    if (ntok >= 3 && strcmp(tok[0], "profile") == 0 && strcmp(tok[1], "global") == 0) {
        // "profile global list=Default^Contest^" / "profile global current=Default". Values may contain spaces, which
        // arrive as separate tokens after the key, so join the rest of the line.
        char val[1024] = "";
        const char *eq = strchr(tok[2], '=');
        if (!eq) return;
        snprintf(val, sizeof(val), "%s", eq + 1);
        for (int k = 3; k < ntok; ++k) {
            const size_t l = strlen(val);
            snprintf(val + l, sizeof(val) - l, " %s", tok[k]);
        }
        pthread_mutex_lock(&g.disc_lock);
        if (!strncmp(tok[2], "list=", 5)) snprintf(g.profiles, sizeof(g.profiles), "%s", val);
        else if (!strncmp(tok[2], "current=", 8)) snprintf(g.profile_now, sizeof(g.profile_now), "%s", val);
        pthread_mutex_unlock(&g.disc_lock);
        return;
    }
    if (ntok >= 2 && strcmp(tok[0], "client") == 0) {
        // "client 0x<handle> connected ... station=<name> client_id=<uuid> ..."
        const char *station = flex_kv(ntok, tok, "station");
        const char *uuid = flex_kv(ntok, tok, "client_id");
        if (!station || !uuid || !uuid[0]) return;
        pthread_mutex_lock(&g.disc_lock);
        if (!strstr(g.station_list, station)) {
            g.stations_seen++;
            const size_t len = strlen(g.station_list);
            snprintf(g.station_list + len, sizeof(g.station_list) - len, "%s\"%s\"", len ? ", " : "", station);
        }
        if (!g.gui_handle && (!g.run_cfg.station[0] || strcmp(station, g.run_cfg.station) == 0)) {
            g.gui_handle = (uint32_t) strtoul(tok[1], NULL, 16);
            snprintf(g.gui_uuid, sizeof(g.gui_uuid), "%s", uuid);
            snprintf(g.gui_station, sizeof(g.gui_station), "%s", station);
        }
        pthread_mutex_unlock(&g.disc_lock);
        return;
    }

    if (ntok >= 3 && strcmp(tok[0], "display") == 0 && strcmp(tok[1], "pan") == 0) {
        // "display pan 0x40000000 client_handle=0x5B7F7CD4 center=... " or "display pan 0x40000000 removed"
        const uint32_t id = (uint32_t) strtoul(tok[2], NULL, 16);
        if (!id) return;
        bool removed = false;
        for (int k = 3; k < ntok; ++k) removed |= !strcmp(tok[k], "removed");
        const char *ch = flex_kv(ntok, tok, "client_handle");
        pthread_mutex_lock(&g.disc_lock);
        int at = -1, free_at = -1;
        for (int k = 0; k < 32; ++k) {
            if (g.radio_pans[k].alive && g.radio_pans[k].id == id) at = k;
            if (!g.radio_pans[k].alive && free_at < 0) free_at = k;
        }
        if (removed) {
            if (at >= 0) g.radio_pans[at].alive = false;
        } else {
            if (at < 0 && free_at >= 0) {
                at = free_at;
                g.radio_pans[at].id = id;
                g.radio_pans[at].handle = 0;
                g.radio_pans[at].alive = true;
            }
            if (at >= 0 && ch) g.radio_pans[at].handle = (uint32_t) strtoul(ch, NULL, 16);
            const char *ant = flex_kv(ntok, tok, "rxant") ? flex_kv(ntok, tok, "rxant") : flex_kv(ntok, tok, "ant"), *rfg = flex_kv(ntok, tok, "rfgain");
            if (at >= 0 && ant) snprintf(g.radio_pans[at].ant, sizeof(g.radio_pans[at].ant), "%s", ant);
            if (at >= 0 && rfg) { g.radio_pans[at].rfgain = atoi(rfg); g.radio_pans[at].has_rfgain = true; }
        }
        pthread_mutex_unlock(&g.disc_lock);
        return;
    }
    if (ntok >= 2 && strcmp(tok[0], "slice") == 0) {
        const int idx = atoi(tok[1]);
        if (idx < 0 || idx >= 16) return;
        const char *freq = flex_kv(ntok, tok, "RF_frequency");
        const char *letter = flex_kv(ntok, tok, "index_letter");
        const char *owner = flex_kv(ntok, tok, "client_handle");
        const char *in_use = flex_kv(ntok, tok, "in_use");
        const char *mode = flex_kv(ntok, tok, "mode");
        const char *dax = flex_kv(ntok, tok, "dax");
        const char *pan = flex_kv(ntok, tok, "pan");
        const char *rxant = flex_kv(ntok, tok, "rxant");
        const char *tx = flex_kv(ntok, tok, "tx");

        pthread_mutex_lock(&g.disc_lock);
        struct slice_info *si = &g.slices[idx];
        si->seen = true;
        if (in_use) si->in_use = atoi(in_use) != 0;
        if (letter) si->letter = letter[0];
        if (owner) si->client_handle = (uint32_t) strtoul(owner, NULL, 16);
        if (mode) snprintf(si->mode, sizeof(si->mode), "%s", mode);
        if (dax) si->dax = atoi(dax);
        if (pan) si->pan = (uint32_t) strtoul(pan, NULL, 16);
        if (rxant) snprintf(si->rxant, sizeof(si->rxant), "%s", rxant);
        if (tx) si->tx = atoi(tx) != 0;
        if (freq) si->dial_hz = llround(strtod(freq, NULL) * 1e6);
        pthread_mutex_unlock(&g.disc_lock);

        struct channel *c = channel_by_slice(idx);
        if (c && letter) c->letter = letter[0];
        if (c && rxant) state_slice_ant((int) (c - g.ch), rxant);
        if (c && freq) {
            const int64_t hz = llround(strtod(freq, NULL) * 1e6);
            if (atomic_exchange(&c->dial_hz, hz) != hz) {
                atomic_store(&c->dial_changed_at, (int64_t) now_s());
                state_slice_update((int) (c - g.ch), c->letter, -1, hz);
                fprintf(stderr, "[slice %c] dial %.6f MHz\n", c->letter, hz / 1e6);
            }
        }
        if (c && in_use && atoi(in_use) == 0 && !g.created[idx]) fprintf(stderr, "[slice %c] closed in SmartSDR\n", c->letter);

        // OctoSkim's own slices must stay where it tuned them, in DIGU. Another station's 15 m slice (0.12.2, 13-Dec) reported
        // 21.0976 MHz although OctoSkim tuned 21.0946, so every 15 m spot was 3 kHz high. Log what the radio says
        // and put the slice back.
        const int64_t want = atomic_load(&g.want_hz[idx]);
        if (want > 0) {
            const char L = letter ? letter[0] : (c ? c->letter : (char) ('A' + idx));
            { // AGC and noise tools (0.28.1): log what the radio reports, and catch a noise tool coming back on
                static const char *const keys[] = {"agc_mode", "agc_threshold", "agc_off_level", "nb", "nr", "anf", "lms_nr",
                                                   "lms_anf", "anft", "nrf", "rnnoise", "speex_nr", "wnb"};
                static char vals[16][13][8]; // last value of each key per slice (status updates carry only changes)
                bool any = false, noisy = false;
                char d[160];
                size_t o = 0;
                d[0] = 0;
                for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); ++k) {
                    const char *v = flex_kv(ntok, tok, keys[k]);
                    if (v) { any = true; snprintf(vals[idx][k], sizeof(vals[idx][k]), "%s", v); }
                    v = vals[idx][k];
                    if (!v[0]) continue;
                    if (k >= 3 && atoi(v) != 0 && !(k == 12 && g.run_cfg.wnb)) noisy = true;
                    if ((k < 3 || atoi(v) != 0) && o < sizeof(d)) o += (size_t) snprintf(d + o, sizeof(d) - o, "%s%s=%s", o ? " " : "", keys[k], v);
                }
                if (any && strcmp(d, g.slice_dsp[idx]) != 0) {
                    snprintf(g.slice_dsp[idx], sizeof(g.slice_dsp[idx]), "%s", d);
                    fprintf(stderr, "[slice %c] radio reports %s%s\n", L, d, noisy ? " (noise tool on)" : "");
                }
                if (noisy && g.run_cfg.dsp_off) atomic_store(&g.fix_dsp[idx], true);
                if (any && idx != g.aprs_idx && g.run_cfg.slice_agc[0] && strcmp(g.run_cfg.slice_agc, "radio") != 0 && vals[idx][0][0] &&
                    strcmp(vals[idx][0], g.run_cfg.slice_agc) != 0)
                    atomic_store(&g.fix_dsp[idx], true); // AGC not (yet) what Settings asks
            }
            if (freq) {
                const int64_t hz = llround(strtod(freq, NULL) * 1e6);
                if (llabs(hz - want) > 5) atomic_store(&g.fix_freq[idx], true); // checked and logged by fix_moved_slices
            }
            if (mode && strcmp(mode, g.want_mode[idx][0] ? g.want_mode[idx] : "DIGU") != 0) atomic_store(&g.fix_mode[idx], true);
            const char *rit_on = flex_kv(ntok, tok, "rit_on"), *rit = flex_kv(ntok, tok, "rit_freq");
            const char *digu = flex_kv(ntok, tok, "digu_offset"), *xit_on = flex_kv(ntok, tok, "xit_on");
            if (rit_on || rit || digu || xit_on) {
                char extra[96];
                snprintf(extra, sizeof(extra), "rit_on=%s rit_freq=%s digu_offset=%s", rit_on ? rit_on : "?",
                         rit ? rit : "?", digu ? digu : "?");
                if (strcmp(extra, g.slice_extra[idx]) != 0) {
                    snprintf(g.slice_extra[idx], sizeof(g.slice_extra[idx]), "%s", extra);
                    if ((rit_on && atoi(rit_on)) || (digu && atoi(digu) != 0 && atoi(digu) != 1500)) // 1500 is normal
                        fprintf(stderr, "[slice %c] note: %s (these can shift what the slice hears)\n", L, extra);
                }
            }
        }
    }
}

// ****************************************
// UDP receive thread: VITA-49 -> 12 kHz blocks
// ****************************************

void udp_register(void) {
    char reg[64];
    const int n = snprintf(reg, sizeof(reg), "client udp_register handle=0x%08X\n", g.api.handle);
    sendto(g.udp_fd, reg, (size_t) n, 0, (struct sockaddr *) &g.radio_addr, sizeof(g.radio_addr));
}

/// The audio's time offset (PC clock minus sample clock) as used to place samples in a slot. The estimate moves with
/// every packet: it follows the quickest arrival and creeps up 1 ms/s between quick ones. Placing each packet with
/// it made the samples slip one place about 12 times a second (a skipped or overwritten sample each time), which
/// put copies of every strong WSPR signal 12 Hz either side, 15-20 dB down, that wsprd decoded and OctoSkim reported
/// as extra spots (VE6KDX, 22-Dec: 895 of 9440 spots on 21-Dec were such duplicates). So the samples stay in an
/// unbroken line and the offset only steps when the estimate has moved more than 20 ms away (rare; WSPR and FT8
/// don't mind 20 ms) or on the first packet.
static double hold_offset(double used, double estimate, bool have_used) {
    return (!have_used || fabs(estimate - used) > 0.020) ? estimate : used;
}

void *udp_main(void *arg) {
    (void) arg;
    uint8_t buf[2048];
    float pcm[1024];
    uint64_t unknown = 0, bad = 0, total = 0;
    double last_reg = 0.0;

    while (atomic_load(&g.running)) {
        atomic_fetch_add(&g.udp_gen, 1); // channel_pause waits for this to move
        // With udp_register, repeat the registration until the radio starts sending us anything.
        if (g.use_udp_register && total == 0 && now_s() - last_reg > 2.0) {
            udp_register();
            last_reg = now_s();
        }
        const ssize_t len = recv(g.udp_fd, (void *) buf, sizeof(buf), 0);
        if (len <= 0) continue; // timeout (SO_RCVTIMEO) or interrupted
        if (total++ == 0 && g.verbose) fprintf(stderr, "[udp] first packet from the radio (%zd bytes)\n", len);
        struct vita_packet p;
        if (vita_parse(buf, (size_t) len, &p) != 0) {
            if (++bad % 1000 == 1) fprintf(stderr, "[udp] unparseable packet (%llu so far)\n", (unsigned long long) bad);
            continue;
        }
        if (p.packet_class == FLEX_CLASS_METER) {
            rs_on_meter_packet(p.payload, p.payload_len);
            continue;
        }
        struct iq_stream *iqs = iq_by_stream(p.stream_id);
        if (iqs) {
            iq_on_packet(iqs, &p);
            continue;
        }
        struct channel *c = channel_by_stream(p.stream_id);
        if (c && atomic_load(&c->paused)) continue; // being retuned to its next band (0.37.0)
        if (!c) {
            // Log each stream OctoSkim didn't ask for once, so a stream arriving under an unexpected number shows up.
            static uint32_t seen_ids[32];
            static int nseen;
            bool seen = false;
            for (int k = 0; k < nseen && !seen; ++k) seen = seen_ids[k] == p.stream_id;
            if (!seen && nseen < 32) {
                seen_ids[nseen++] = p.stream_id;
                // Mostly the panadapter and waterfall data of OctoSkim's own panadapters: detail only (0.22.0).
                if (g.verbose) fprintf(stderr, "[udp] packets on stream 0x%08X (class 0x%04X, type %u, %zd bytes) that OctoSkim didn't ask for\n",
                        p.stream_id, p.packet_class, p.type, len);
            }
            static uint64_t iq_unknown;
            if (g.verbose && iq_is_iq_class(p.packet_class) && iq_unknown++ % 20000 == 0)
                fprintf(stderr, "[iq] IQ packets on stream 0x%08X that OctoSkim didn't ask for (class 0x%04X)\n",
                        p.stream_id, p.packet_class);
            if (g.verbose && ++unknown % 5000 == 1)
                fprintf(stderr, "[udp] ignoring stream 0x%08X class 0x%04X\n", p.stream_id, p.packet_class);
            continue;
        }

        size_t n;
        if (p.packet_class == FLEX_CLASS_DAX_REDUCED) n = vita_payload_s16be(&p, pcm, 1024);
        else if (p.packet_class == FLEX_CLASS_IF_NARROW) n = vita_payload_f32be(&p, pcm, 1024, 2); // left channel
        else continue;
        if (n == 0) continue;
        if (c->packets == 0) c->last_count = -1;
        if (c->last_count >= 0) {
            const unsigned gap = ((unsigned) p.count - (unsigned) c->last_count - 1u) & 0xFu;
            if (gap) {
                c->seq_lost += gap;
                c->seq_gaps++;
            }
            c->last_gap = gap;
        }
        c->last_count = (int) p.count;
        if (c->packets++ == 0)
            fprintf(stderr, "[slice %c] audio arriving: %zu samples/packet, class 0x%04X, tsi=%u tsf=%u\n", c->letter,
                    n, p.packet_class, p.tsi, p.tsf);
        if ((c->packets & 63) == 1) state_slice_packet((int) (c - g.ch), c->packets);

        // Time of the first sample. The radio's timestamps are smooth, but its clock can be a second or more off (a
        // 6700 without GPS, nothing setting its time: VE6KDX's read DT -1.2 s while his PC was GPS-locked, 2026-12-12).
        // So use the radio's timestamps for spacing and the PC clock for the absolute time: track the smallest
        // (PC arrival - radio time), i.e. the clock difference plus the shortest network delay, and add it.
        const double host = now_s();
        // Any timestamp counts, however far the radio's clock is off (0.16.5 and earlier fell back to the PC clock when
        // it was 30 s or more off: VE6KDX's 6700 has no GPS, and after a power cycle on 13-Dec its timestamps were far
        // from today's date). They are only used for spacing; the PC clock gives the time of day. Only the
        // radio's timestamps show where audio is missing; the PC clock just packs the packets that did arrive
        // together, which smears WSPR's 0.68 s symbols when the radio sends 86% of them (CW IQ streams on).
        // Our own sample clock for this slice: each packet advances it by what the radio's timestamps say passed
        // since the previous packet, or, when they don't move sensibly, by the VITA packet counter (VE6KDX's 6700 on
        // 13-Dec with its clock unset sent timestamps that didn't advance at all, so 0.16.7/0.16.8 stacked every
        // packet on the same instant). The PC clock gives the time of day.
        const double dur = (double) n / DAX_RATE;
        const unsigned cgap = c->packets > 1 ? c->last_gap : 0u;
        const double by_cnt = (double) (cgap + 1u) * dur;
        double adv = by_cnt;
        bool from_ts = false;
        const bool ts_ok = p.tsi == 1 && (p.tsf == 1 || p.tsf == 2);
        if (ts_ok && c->ts_have) {
            double a_int = -1.0, a_frac = -1.0;
            const double di = (double) (int64_t) ((int64_t) p.ts_int - (int64_t) c->ts_last_int);
            const double df = (double) (int64_t) (p.ts_frac - c->ts_last_frac);
            if (p.tsf == 1) {
                if (p.ts_frac < DAX_RATE && c->ts_last_frac < DAX_RATE) a_int = di + df / DAX_RATE; // frac = sample in second
                a_frac = df / DAX_RATE;                                                               // free-running sample count
            } else {
                a_int = di + df / 1e12;
            }
            // Accept an advance that matches the counter's view (within 2 samples) or shows a longer gap (up to 2 s)
            // that the 4-bit counter can't see.
            const double tol = 2.0 / DAX_RATE;
            if (a_int > 0 && (fabs(a_int - by_cnt) < tol || (a_int > by_cnt && a_int < 2.0))) { adv = a_int; from_ts = true; }
            else if (a_frac > 0 && (fabs(a_frac - by_cnt) < tol || (a_frac > by_cnt && a_frac < 2.0))) { adv = a_frac; from_ts = true; }
            if (p.tsf == 1 && p.ts_frac >= DAX_RATE) c->frac_bad++;
        }
        if (ts_ok) {
            c->ts_have = true;
            c->ts_last_int = p.ts_int;
            c->ts_last_frac = p.ts_frac;
        }
        if (!from_ts) c->by_count++;
        if (c->packets > 1) {
            const double skip = (adv - dur) * DAX_RATE;
            if (skip > 0.5) {
                c->ts_jumps++;
                c->ts_missing += (uint64_t) llround(skip);
            }
            c->stream_t += adv - dur + c->prev_dur;
        }
        c->prev_dur = dur;
        // Bursts of 16, 32... lost packets look like no loss to the 4-bit counter (and VE6KDX's 6700's timestamps
        // don't help), so the sample clock falls behind by 85 ms per run (13-Dec 0.16.9: a 0.5 s re-anchor every
        // ~20 s). Packets arriving 50 ms+ later than expected for 0.3 s means audio was lost, not a PC hiccup (a
        // stalled PC catches up within milliseconds): add the whole runs of 16 that the smallest lateness shows.
        if (c->clk_off_set) {
            const double run16 = 16.0 * dur, late = host - c->stream_t - c->clk_off;
            if (late > 0.05) {
                if (c->late_since == 0.0) { c->late_since = host; c->late_min = late; }
                else c->late_min = fmin(c->late_min, late);
                if (host - c->late_since > 0.3) {
                    const long k = lround(c->late_min / run16);
                    if (k >= 1 && k < 40) {
                        c->stream_t += (double) k * run16;
                        c->wrap_fixes += (uint64_t) k;
                        c->ts_jumps++;
                        c->ts_missing += (uint64_t) (k * 16) * n;
                    }
                    c->late_since = 0.0;
                }
            } else {
                c->late_since = 0.0;
            }
        }
        // stream_t is now this packet's start. Anchor to the PC clock: track the smallest (arrival - stream time),
        // i.e. the shortest network delay, creeping up 1 ms/s to follow drift; re-anchor on a jump of over 0.5 s.
        const double d = host - c->stream_t;
        if (!c->clk_off_set || fabs(d - c->clk_off) > 0.5) {
            if (c->clk_off_set) {
                c->clk_resets++;
                if (c->resets_logged < 3 && ++c->resets_logged)
                    fprintf(stderr, "[slice %c] audio time re-anchored to the PC clock (%+.2f s)%s\n", c->letter,
                            d - c->clk_off, c->resets_logged == 3 ? "; further ones only counted in the per-minute line" : "");
            } else if (ts_ok) {
                const double radio_now = p.ts_int + (p.tsf == 2 ? p.ts_frac / 1e12 : (p.ts_frac < DAX_RATE ? (double) p.ts_frac / DAX_RATE : 0.0));
                const double off = host - radio_now;
                if (fabs(off) > 86400.0)
                    fprintf(stderr, "[slice %c] the radio's clock isn't set (%.0f days off); time of day comes from the PC clock\n",
                            c->letter, fabs(off) / 86400.0);
                atomic_store(&g.radio_clock_off_us, c == &g.ch[0] ? (int64_t) llround(off * 1e6) : atomic_load(&g.radio_clock_off_us));
            }
            c->clk_off = d;
            c->clk_off_set = true;
        } else {
            c->clk_off = fmin(c->clk_off + 0.001 * dur, d);
        }
        if (!ts_ok) c->pc_timed++;
        c->clk_used = hold_offset(c->clk_used, c->clk_off, c->clk_used_set);
        c->clk_used_set = true;
        double t0 = c->stream_t + c->clk_used;

        struct audio_block *blk = rb_producer_slot(&c->rb);
        if (!blk) continue;
        if (n / c->dec.factor + 1 > RB_BLOCK_SAMPLES) continue;
        const int first_in = c->dec.factor - c->dec.phase - 1;
        t0 += (double) first_in / DAX_RATE;
        blk->n = (uint32_t) decimator_process(&c->dec, pcm, n, blk->s);
        wf_feed_audio((int) (c - g.ch), blk->s, blk->n); // Console waterfall (only the slice being viewed)
        blk->t0_sec = (int64_t) floor(t0);
        blk->t0_frac = t0 - floor(t0);
        rb_producer_commit(&c->rb);
    }
    return NULL;
}

// ****************************************
// Assembler and decoders
// ****************************************


void on_slot_complete(int64_t slot_start, const float *buf, size_t n, double fill, void *user) {
    struct channel *c = user;
    if (c->no_wspr) return; // FST4/FST4W-only slice
    char ts[16];
    const time_t t = (time_t) slot_start;
    strftime(ts, sizeof(ts), "%H:%MZ", gmtime(&t));

    if (fill < MIN_FILL) {
        if (slot_start >= c->first_full_slot)
            fprintf(stderr, "[%s] %s slot not decoded: only %.0f%% of the audio arrived (needs %.0f%%)\n", chan_name(c),
                    ts, fill * 100.0, MIN_FILL * 100.0);
        state_slice_slot((int) (c - g.ch), slot_start, -1, fill);
        return;
    }
    // Retuned after the slot began? A turn retunes a fraction of a second after the even minute (0.37.0), before any
    // WSPR transmission starts (1 s in), so a change in the slot's first second still leaves the whole slot.
    if (atomic_load(&c->dial_changed_at) > slot_start + (c->ftx_mode ? 0 : 1)) {
        fprintf(stderr, "[%s] %s slot skipped: retuned during the slot\n", chan_name(c), ts);
        return;
    }
    pthread_mutex_lock(&g.job_lock);
    if (c->job_busy || c->job_ready) {
        pthread_mutex_unlock(&g.job_lock);
        fprintf(stderr, "[%s] %s slot dropped: previous decode still running\n", chan_name(c), ts);
        return;
    }
    memcpy(c->job_buf, buf, n * sizeof(float));
    c->job_n = n;
    c->job_slot = slot_start;
    c->job_dial_hz = atomic_load(&c->dial_hz);
    c->job_ready = true;
    pthread_cond_broadcast(&g.job_cond); // WSPR decoders and the FT8/FT4 worker share the condition
    pthread_mutex_unlock(&g.job_lock);
    state_slice_slot((int) (c - g.ch), slot_start, -1, fill);
    if (!c->ftx_mode) // FT8/FT4 slices would print this every 15 s
        fprintf(stderr, "[%s] %s slot captured (%.1f%%), queued for decode\n", chan_name(c), ts, fill * 100.0);
}

/// "Save slot audio: 2m": the APRS slice's audio in 1-minute WAVs (for testing the decoder on real packets).
static void aprs_record(const struct channel *c, const struct audio_block *b) {
    static float buf[APRS_RATE * 61];
    static size_t n;
    static int64_t minute = -1;
    const int64_t m = b->t0_sec / 60 * 60;
    if (m != minute) {
        if (minute >= 0 && n > (size_t) APRS_RATE * 20) {
            char want[8];
            pthread_mutex_lock(&g.cfg_lock);
            snprintf(want, sizeof(want), "%s", g.cfg.save_wspr);
            pthread_mutex_unlock(&g.cfg_lock);
            if (!strcmp(want, "2m")) save_slot_audio(atomic_load(&c->dial_hz), minute, buf, n, "APRS", 60);
        }
        minute = m, n = 0;
    }
    const size_t k = b->n < sizeof(buf) / sizeof(buf[0]) - n ? b->n : sizeof(buf) / sizeof(buf[0]) - n;
    memcpy(buf + n, b->s, k * sizeof(float));
    n += k;
}

void *assembler_main(void *arg) {
    (void) arg;
    uint64_t last_drops[MAX_CHANNELS] = {0};
    while (atomic_load(&g.running)) {
        atomic_fetch_add(&g.asm_gen, 1);
        bool any = false;
        const int nch = atomic_load(&g.nch);
        for (int i = 0; i < nch; ++i) {
            struct channel *c = &g.ch[i];
            if (atomic_load(&c->paused)) continue;
            const struct audio_block *b;
            while ((b = rb_consumer_peek(&c->rb)) != NULL) {
                if (c->aprs) { // APRS: a continuous stream, no slots
                    if (c->aprs == 2) aprs_feed_hf(b->s, b->n);
                    else {
                        aprs_feed(b->s, b->n);
                        aprs_record(c, b);
                    }
                    rb_consumer_release(&c->rb);
                    any = true;
                    continue;
                }
                slot_assembler_feed(&c->sa, b->t0_sec, b->t0_frac, b->s, b->n);
                for (int k = 0; k < 2; ++k)
                    if (c->lf[k].period) slot_assembler_feed(&c->lf[k].sa, b->t0_sec, b->t0_frac, b->s, b->n);
                rb_consumer_release(&c->rb);
                any = true;
            }
            const uint64_t d = atomic_load(&c->rb.dropped);
            if (d != last_drops[i]) {
                fprintf(stderr, "[%s] ring overflow, %llu blocks dropped\n", chan_name(c), (unsigned long long) d);
                last_drops[i] = d;
            }
        }
        if (!any) sleep_ms(10);
    }
    return NULL;
}

/// Panadapter colour for a DXCC need: red = new one, orange = new band or mode, yellow = not confirmed.
static const char *need_color(enum dx_need n) {
    switch (n) {
    case NEED_NEW: return "#FFFF3030";
    case NEED_BAND:
    case NEED_MODE:
    case NEED_SLOT: return "#FFFF9900";
    case NEED_UNCONF: return "#FFFFFF00";
    default: return NULL;
    }
}

void post_spot(const struct spot *sp_in) {
    char cmd[1024];
    struct spot sp2 = *sp_in;
    const struct spot *sp = &sp2;
    if (!sp2.color && g.cfg.spot_color && dxlog_loaded())
        sp2.color = need_color(dxlog_need(sp2.callsign, sp2.rx_freq_mhz, sp2.mode));
    spot_format_add(cmd, sizeof(cmd), sp);
    flex_api_send(&g.api, "%s", cmd);
    if (g.verbose) fprintf(stderr, "[spot] %s\n", cmd);
}

// ---------- automatic IQ bands ----------
// A band with two or more digital modes ticked (or any mode on a CW band) is skimmed from one DAX IQ stream instead
// of a slice per mode (VE6KDX, 14-Dec). The radio drops blocks of DAX audio on every slice when it is loaded, but the
// IQ streams came through whole (13-Dec), and one stream saves slices. Up to 4 (the 6700's IQ channels).
struct iq_plan iqp[IQ_MAX];
int niqp;
char left_out[200]; // bands that didn't fit this radio's slices/panadapters (shown on the page)

/// The plan for `band` on antenna `ant` ("" = any antenna).
static struct iq_plan *iqp_find(struct iq_plan *list, int n, const char *band, const char *ant) {
    for (int k = 0; k < n; ++k)
        if (!strcmp(list[k].band, band) && (!ant[0] || !strcmp(list[k].ant, ant))) return &list[k];
    return NULL;
}

double aprs_hf_slice_mhz; // HF APRS on a slice of its own this session (0 = none or from an IQ stream)

/// HF APRS (0.30.0): from the band's IQ stream if this session has one, else a USB slice of its own, opened after the
/// other HF slices (so it is the one left out when the radio runs short).
static void plan_aprs_hf(struct config *cfg, struct iq_plan *list, int n, double *slice_mhz, bool quiet) {
    *slice_mhz = 0;
    const double f = cfg->aprs_hf;
    if (f <= 0) return;
    const char *band = iq_band_of(f);
    for (int k = 0; band && k < n; ++k) {
        if (strcmp(list[k].band, band) != 0) continue;
        list[k].ap = true, list[k].apmhz = f;
        if (!quiet) fprintf(stderr, "[aprs] HF APRS %.4f MHz from the %sm IQ stream\n", f, band);
        return;
    }
    if (!cfg->manage_slices) {
        if (!quiet) fprintf(stderr, "[aprs] HF APRS %.4f MHz needs a slice, and OctoSkim is not opening slices: not decoded\n", f);
        return;
    }
    if (cfg->nfreqs >= MAX_FREQS) return;
    // The antenna of a band already skimmed on the same band, else the default.
    const char *ant = "";
    for (int i = 0; band && i < cfg->nfreqs; ++i)
        if (iq_band_of(cfg->freqs[i]) && !strcmp(iq_band_of(cfg->freqs[i]), band)) ant = config_band_ant(cfg, i);
    char a[sizeof(cfg->ants[0])];
    snprintf(a, sizeof(a), "%s", ant);
    while (cfg->nants < cfg->nfreqs) cfg->ants[cfg->nants++][0] = 0;
    memcpy(cfg->ants[cfg->nfreqs], a, sizeof(a));
    cfg->freqs[cfg->nfreqs++] = f;
    cfg->nants = cfg->nfreqs;
    *slice_mhz = f;
    if (!quiet) fprintf(stderr, "[aprs] HF APRS %.4f MHz on a slice of its own\n", f);
}

static void plan_iq_inner(struct config *cfg, struct iq_plan *list, int *nlist, bool quiet);

/// Removes the tokens WSPR ("W") or FST4/FST4W ("F...") from an lf630/lf2200 value.
static void lf_strip(char *v, size_t n, bool keep_w, bool keep_f) {
    char in[64], out[64] = "";
    snprintf(in, sizeof(in), "%s", v[0] ? v : "W"); // "" means WSPR only
    for (char *save = NULL, *t = strtok_r(in, " ,+", &save); t; t = strtok_r(NULL, " ,+", &save)) {
        const bool is_w = !strcmp(t, "W");
        if ((is_w && !keep_w) || (!is_w && !keep_f)) continue;
        snprintf(out + strlen(out), sizeof(out) - strlen(out), "%s%s", out[0] ? "," : "", t);
    }
    snprintf(v, n, "%s", out[0] ? out : "-"); // "-" = nothing left on this band
}

struct config config_effective(const struct config *in) {
    struct config c = *in;
    const bool wspr = config_module_on(in, "wspr"), ft = config_module_on(in, "ft8"), fst = config_module_on(in, "fst4");
    if (!wspr) c.upload = false, c.save_wspr[0] = 0;
    if (!ft) c.ftx = false, c.wsjtx_udp[0] = 0;
    if (!wspr || !fst) {
        lf_strip(c.lf630, sizeof(c.lf630), wspr, fst);
        lf_strip(c.lf2200, sizeof(c.lf2200), wspr, fst);
    }
    if (!wspr || !ft || !fst) {
        int n = 0;
        for (int i = 0; i < c.nfreqs; ++i) {
            const double f = c.freqs[i];
            const bool lf = f < 0.5;
            bool keep;
            if (lf) keep = strcmp(f > 0.40 ? c.lf630 : c.lf2200, "-") != 0;
            else {
#ifdef HAVE_CW
                const int m = ftx_mode_for_dial(f, NULL, 0);
#else
                const int m = 0;
#endif
                keep = m ? ft : wspr;
            }
            if (!keep) continue;
            char a[sizeof(c.ants[0])];
            snprintf(a, sizeof(a), "%s", i < c.nants ? c.ants[i] : "");
            memcpy(c.ants[n], a, sizeof(a));
            c.freqs[n++] = f;
        }
        if (c.nants > n) c.nants = n;
        c.nfreqs = n;
    }
    if (!strcmp(c.lf630, "-")) c.lf630[0] = 0;
    if (!strcmp(c.lf2200, "-")) c.lf2200[0] = 0;
    // The CW bands' IQ streams carry the CW and the RTTY skimmers (0.38.0): either module keeps them.
    c.cw_decode = config_module_on(in, "cw");
    c.rtty = config_module_on(in, "rtty");
    if (!c.cw_decode && !c.rtty) c.cw_bands[0] = 0;
    if (!c.cw_decode) c.scp = c.scp && c.rtty;
    if (!config_module_on(in, "aprs")) c.aprs = false, c.aprs_hf = 0, c.igate = false;
    if (!config_module_on(in, "spots")) {
        c.cluster[0] = c.adif_path[0] = c.lotw_path[0] = 0;
        c.n1mm_port = 0, c.cluster_pan = 0, c.spot_color = false;
    }
    if (!config_module_on(in, "sched")) c.sched_on = false;
    if (!config_module_on(in, "ag")) c.ag = false;
    if (!config_module_on(in, "amp")) c.amp_mhz = 0;
    return c;
}

/// Works out the IQ bands for this session and takes their frequencies out of g.run_cfg's slices.
void plan_iq_bands(void) {
    plan_iq_inner(&g.run_cfg, iqp, &niqp, false);
    plan_aprs_hf(&g.run_cfg, iqp, niqp, &aprs_hf_slice_mhz, false);
}

void plan_receivers(struct config *cfg, struct iq_plan *list, int *nlist, double *aprs_slice_mhz) {
    plan_iq_inner(cfg, list, nlist, true);
    plan_aprs_hf(cfg, list, *nlist, aprs_slice_mhz, true);
}

static void plan_iq_inner(struct config *cfg, struct iq_plan *list, int *nlist, bool quiet) {
    int n_iq = 0;
    memset(list, 0, sizeof(struct iq_plan) * IQ_MAX);
    char tmp[sizeof(cfg->cw_bands)];
    snprintf(tmp, sizeof(tmp), "%s", cfg->cw_bands);
    for (char *save = NULL, *t = strtok_r(tmp, ",", &save); t && n_iq < IQ_MAX; t = strtok_r(NULL, ",", &save)) {
        char *sl = strchr(t, '/'); // "20/ANT2": the band's own antenna (0.37.0)
        if (sl) *sl++ = '\0';
        if (iq_band_low(t) <= 0) continue;
        struct iq_plan *p = &list[n_iq++];
        snprintf(p->band, sizeof(p->band), "%s", t);
        p->cw = true;
        snprintf(p->ant, sizeof(p->ant), "%s", sl && sl[0] ? sl : cfg->antenna[0] ? cfg->antenna : "ANT1");
        p->ant_named = sl && sl[0];
        // 630 m / 2200 m CW (0.36.0): listen on the antenna of the band's WSPR slice (often an RX-only loop), whose
        // panadapter the stream shares. Those slices stay slices: their FST4/FST4W decoders need the slice audio.
        const double lo = iq_band_low(t);
        if (lo > 0 && lo < 1.0 && !p->ant_named)
            for (int i = 0; i < cfg->nfreqs; ++i)
                if (cfg->freqs[i] >= lo - 0.003 && cfg->freqs[i] <= lo + 0.010) {
                    snprintf(p->ant, sizeof(p->ant), "%s", config_band_ant(cfg, i));
                    break;
                }
    }
    *nlist = n_iq;
    if (!cfg->iq_auto || !cfg->manage_slices) return;
    // Count the ticked modes per band and antenna (a band on two antennas is two receivers, side by side: 0.37.0).
    const char *bandof[MAX_FREQS];
    for (int i = 0; i < cfg->nfreqs; ++i) {
        const char *b = iq_band_of(cfg->freqs[i]);
        bandof[i] = b && iq_band_low(b) > 0 && iq_band_low(b) >= 1.0 ? b : NULL; // 630/2200 m slices stay slices
    }
    bool take[MAX_FREQS] = {false};
    for (int i = 0; i < cfg->nfreqs; ++i) {
        if (!bandof[i]) continue;
        const char *ant = config_band_ant(cfg, i);
        int same = 0;
        for (int k = 0; k < cfg->nfreqs; ++k)
            same += bandof[k] && !strcmp(bandof[k], bandof[i]) && !strcmp(config_band_ant(cfg, k), ant);
        // The band's CW stream: on this antenna, or (a CW band whose antenna isn't named) the band's first antenna.
        struct iq_plan *p = iqp_find(list, n_iq, bandof[i], ant);
        if (!p) {
            struct iq_plan *cw = iqp_find(list, n_iq, bandof[i], "");
            bool claimed = false; // another antenna of this band already took that CW stream
            for (int k = 0; cw && k < i; ++k) claimed |= take[k] && bandof[k] && !strcmp(bandof[k], bandof[i]);
            if (cw && !cw->ant_named && !cw->ant_set && !claimed) p = cw;
        }
        if (!p && same < 2) continue;  // one mode on a band without CW: an ordinary slice
        if (!p) {
            if (n_iq >= IQ_MAX) {
                if (!quiet)
                    fprintf(stderr, "[iq] %sm has %d modes ticked, but all %d IQ streams are in use: it gets a slice per mode\n",
                            bandof[i], same, IQ_MAX);
                continue;
            }
            p = &list[n_iq++];
            snprintf(p->band, sizeof(p->band), "%s", bandof[i]);
            snprintf(p->ant, sizeof(p->ant), "%s", ant);
            p->ant_set = true;
        }
#ifdef HAVE_CW
        const int m = ftx_mode_for_dial(cfg->freqs[i], NULL, 0);
#else
        const int m = 0;
#endif
        if (m == 8) p->f8 = true, p->f8mhz = cfg->freqs[i];
        else if (m == 4) p->f4 = true, p->f4mhz = cfg->freqs[i];
        else p->w = true, p->wmhz = cfg->freqs[i];
        if (p->cw && !p->ant_set) snprintf(p->ant, sizeof(p->ant), "%s", ant); // the band's own antenna
        p->ant_set = true;
        take[i] = true;
    }
    *nlist = n_iq;
    // The slices are what is left.
    int n = 0;
    for (int i = 0; i < cfg->nfreqs; ++i) {
        if (take[i]) continue;
        cfg->freqs[n] = cfg->freqs[i];
        // Copy through a temporary: when n == i, snprintf from a buffer into itself left it empty, so every slice
        // fell back to the default antenna (found 18-Dec, in since 0.20.0).
        char a[sizeof(cfg->ants[0])];
        snprintf(a, sizeof(a), "%s", i < cfg->nants ? cfg->ants[i] : "");
        memcpy(cfg->ants[n], a, sizeof(a));
        n++;
    }
    for (int k = 0; k < n_iq && !quiet; ++k) {
        const struct iq_plan *p = &list[k];
        if (!p->w && !p->f8 && !p->f4) continue;
        fprintf(stderr, "[iq] %sm on %s from one IQ stream:%s%s%s%s\n", p->band, p->ant, p->cw ? " CW" : "", p->w ? " WSPR" : "",
                p->f8 ? " FT8" : "", p->f4 ? " FT4" : "");
    }
    if (n != cfg->nfreqs) cfg->nants = n;
    cfg->nfreqs = n;
}

/// IQ -> 12 kHz real audio with the WSPR window at 1500 Hz, as a DIGU slice would give: mix dial+1500 Hz to 0, low-pass
/// (windowed sinc, 3 kHz), keep every D-th sample (12 kHz), mix back up by 1500 Hz and take the real part.
struct ddc {
    int rate, D, N;
    float *taps;
    float *hr, *hi; // history, 2N each (written twice so the window is contiguous)
    int pos, phase;
    double mr, mi, dr, di;   // input mixer phasor and its step
    double or_, oi, odr, odi; // output mixer
    uint64_t in_frames;
    double off;              // PC time of input frame 0: the estimate, moves with every packet
    bool off_set;
    double off_used;         // the offset the audio is placed with (see hold_offset)
    unsigned renorm;
};

static struct ddc *ddc_new(int rate, double shift_hz) {
    struct ddc *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->rate = rate;
    d->D = rate / 12000;
    d->N = 16 * d->D + 1;
    d->taps = calloc((size_t) d->N, sizeof(float));
    d->hr = calloc((size_t) (2 * d->N), sizeof(float));
    d->hi = calloc((size_t) (2 * d->N), sizeof(float));
    if (!d->taps || !d->hr || !d->hi) {
        free(d->taps), free(d->hr), free(d->hi), free(d);
        return NULL;
    }
    const double fc = 3000.0 / rate;
    const int mid = d->N / 2;
    double sum = 0;
    for (int i = 0; i < d->N; ++i) {
        const int k = i - mid;
        const double sinc = k == 0 ? 2.0 * fc : sin(2.0 * M_PI * fc * k) / (M_PI * k);
        const double w = 0.42 - 0.5 * cos(2.0 * M_PI * i / (d->N - 1)) + 0.08 * cos(4.0 * M_PI * i / (d->N - 1));
        d->taps[i] = (float) (sinc * w);
        sum += d->taps[i];
    }
    for (int i = 0; i < d->N; ++i) d->taps[i] = (float) (d->taps[i] / sum);
    d->mr = 1, d->mi = 0;
    d->dr = cos(-2.0 * M_PI * shift_hz / rate), d->di = sin(-2.0 * M_PI * shift_hz / rate);
    d->or_ = 1, d->oi = 0;
    d->odr = cos(2.0 * M_PI * 1500.0 / 12000.0), d->odi = sin(2.0 * M_PI * 1500.0 / 12000.0);
    return d;
}

void ddc_free(struct ddc *d) {
    if (!d) return;
    free(d->taps), free(d->hr), free(d->hi), free(d);
}

/// IQ UDP thread: one packet's IQ (NULL = that many frames lost) for a WSPR-from-IQ channel.
void wspr_tap(void *user, const float *iq, size_t frames) {
    struct channel *c = user;
    if (atomic_load(&c->paused)) return;
    struct ddc *d = c->ddc;
    if (!d || !frames) return;
    if (iq) {
        // PC time of frame 0: smallest arrival delay, creeping 1 ms/s to follow drift (as the FT8 rings do).
        const double t = now_s() - (double) (d->in_frames + frames) / d->rate;
        if (!d->off_set || fabs(t - d->off) > 1.0) d->off = t, d->off_set = true;
        else d->off = fmin(d->off + 0.001 * (double) frames / d->rate, t);
        d->off_used = hold_offset(d->off_used, d->off, c->clk_off_set);
        c->clk_off_set = true;
    }
    if (!d->off_set) { d->in_frames += frames; return; }
    struct audio_block *blk = NULL;
    uint64_t real_out = 0, lost_out = 0;
    for (size_t i = 0; i < frames; ++i) {
        const double xr = iq ? iq[2 * i] : 0.0, xi = iq ? iq[2 * i + 1] : 0.0;
        const double yr = xr * d->mr - xi * d->mi, yi = xr * d->mi + xi * d->mr;
        const double nr = d->mr * d->dr - d->mi * d->di;
        d->mi = d->mr * d->di + d->mi * d->dr;
        d->mr = nr;
        d->hr[d->pos] = d->hr[d->pos + d->N] = (float) yr;
        d->hi[d->pos] = d->hi[d->pos + d->N] = (float) yi;
        d->pos = (d->pos + 1) % d->N;
        if (++d->phase < d->D) continue;
        d->phase = 0;
        float ar = 0, ai = 0;
        const float *h1 = d->hr + d->pos, *h2 = d->hi + d->pos;
        for (int k = 0; k < d->N; ++k) ar += h1[k] * d->taps[k], ai += h2[k] * d->taps[k];
        const float out = (float) (ar * d->or_ - ai * d->oi);
        const double o2 = d->or_ * d->odr - d->oi * d->odi;
        d->oi = d->or_ * d->odi + d->oi * d->odr;
        d->or_ = o2;
        if (blk && blk->n >= RB_BLOCK_SAMPLES) {
            rb_producer_commit(&c->rb);
            blk = NULL;
        }
        if (!blk) {
            blk = rb_producer_slot(&c->rb);
            if (!blk) continue;
            const double t0 = d->off_used + ((double) (d->in_frames + i) - d->N / 2.0) / d->rate;
            blk->t0_sec = (int64_t) floor(t0);
            blk->t0_frac = t0 - floor(t0);
            blk->n = 0;
        }
        blk->s[blk->n++] = out;
        if (iq) real_out++;
        else lost_out++;
    }
    if (blk) rb_producer_commit(&c->rb);
    d->in_frames += frames;
    if (++d->renorm % 64 == 0) { // keep the phasors on the unit circle
        double m = hypot(d->mr, d->mi);
        d->mr /= m, d->mi /= m;
        m = hypot(d->or_, d->oi);
        d->or_ /= m, d->oi /= m;
    }
    // Count in DAX packet equivalents (64 audio samples at 12 kHz = one 128-sample DAX packet) for the audio %.
    c->iq_rem += real_out;
    const uint64_t pk = c->iq_rem / 64;
    c->iq_rem -= pk * 64;
    if (pk && c->packets == 0)
        fprintf(stderr, "[iq %sm] %s from the IQ stream: audio arriving\n", iqp[c->iq_idx].band, c->aprs ? "HF APRS" : "WSPR");
    const uint64_t before = c->packets;
    c->packets += pk;
    c->seq_lost += lost_out / 64;
    // Every 64 packet-equivalents (the radio's 512-pair IQ packets give 2-8 at a time, so test the crossing, not a value).
    if (before / 64 != c->packets / 64 || (before == 0 && pk)) state_slice_packet((int) (c - g.ch), c->packets);
}

#ifdef HAVE_CW
/// CW skimmer found a call (cw band thread): panadapter spot + a line on stdout.
static void on_cw_spot(const struct cw_spot *c, void *user) {
    (void) user;
    char info[32];
    snprintf(info, sizeof(info), "%dWPM%s", c->wpm, c->cq ? " CQ" : "");
    const struct spot sp = {
        .rx_freq_mhz = c->freq_mhz,
        .callsign = c->call,
        .grid = info,
        .power_dbm = INT32_MIN,
        .snr_db = c->snr_db,
        .mode = "CW",
        .timestamp = c->t,
        .lifetime_s = SPOT_LIFETIME_S,
    };
    post_spot(&sp);
    spotlist_add(SL_CW, c->call, c->freq_mhz, "CW", c->snr_db, NULL, info, NULL, c->t);
    outfeed_cw(c->band, c->freq_mhz, c->call, c->snr_db, c->wpm, c->cq, c->t);
    char hhmm[8];
    const time_t t = (time_t) c->t;
    strftime(hhmm, sizeof(hhmm), "%H%M", gmtime(&t));
    printf("%s CW %4d %11.6f %2d WPM %-10s %s| %s\n", hhmm, c->snr_db, c->freq_mhz, c->wpm, c->call, c->cq ? "CQ " : "",
           c->text);
    fflush(stdout);
}

/// RTTY skimmer found a call (rtty band thread): panadapter spot, Spots list, telnet/PSKReporter, stdout.
static void on_rtty_spot(const struct rtty_spot *r, void *user) {
    (void) user;
    const char *info = r->cq ? "CQ" : "";
    const struct spot sp = {
        .rx_freq_mhz = r->freq_mhz,
        .callsign = r->call,
        .grid = info,
        .power_dbm = INT32_MIN,
        .snr_db = r->snr_db,
        .mode = "RTTY",
        .timestamp = r->t,
        .lifetime_s = SPOT_LIFETIME_S,
    };
    post_spot(&sp);
    spotlist_add(SL_CW, r->call, r->freq_mhz, "RTTY", r->snr_db, NULL, r->cq ? "CQ" : "", NULL, r->t);
    outfeed_rtty(r->band, r->freq_mhz, r->call, r->snr_db, r->cq, r->t);
    char hhmm[8];
    const time_t t = (time_t) r->t;
    strftime(hhmm, sizeof(hhmm), "%H%M", gmtime(&t));
    printf("%s RTTY %4d %11.6f %-10s %s| %s\n", hhmm, r->snr_db, r->freq_mhz, r->call, r->cq ? "CQ " : "", r->text);
    fflush(stdout);
}

/// Telnet SKIMMER/SETT reply: the CW and RTTY segments being skimmed, in kHz, overlaps merged (stream `now` has just
/// started one).
static void sett_ranges(int now) {
    double seg[32][2];
    int n = 0;
    for (int k = 0; k < iq_count() && n < 30; ++k) {
        const struct iq_stream *q = iq_get(k);
        const double s_lo = q->centre_mhz - q->rate_set / 2e6, s_hi = q->centre_mhz + q->rate_set / 2e6;
        double lo, hi;
        if ((k == now || atomic_load(&q->cw)) && cw_band_segment(q->band, &lo, &hi))
            seg[n][0] = fmax(lo, s_lo), seg[n][1] = fmin(hi, s_hi), ++n;
        if ((k == now || atomic_load(&q->rtty)) && g.run_cfg.rtty && rtty_band_segment(q->band, &lo, &hi) && hi > s_lo && lo < s_hi)
            seg[n][0] = fmax(lo, s_lo), seg[n][1] = fmin(hi, s_hi), ++n;
    }
    for (int a = 1; a < n; ++a) // sort by start (few entries)
        for (int b = a; b > 0 && seg[b][0] < seg[b - 1][0]; --b) {
            const double t0 = seg[b][0], t1 = seg[b][1];
            seg[b][0] = seg[b - 1][0], seg[b][1] = seg[b - 1][1], seg[b - 1][0] = t0, seg[b - 1][1] = t1;
        }
    char r[256] = "";
    for (int a = 0; a < n;) {
        double lo = seg[a][0], hi = seg[a][1];
        int b = a + 1;
        while (b < n && seg[b][0] <= hi + 1e-6) hi = fmax(hi, seg[b][1]), ++b;
        snprintf(r + strlen(r), sizeof(r) - strlen(r), "%s%.1f-%.1f", r[0] ? "," : "", lo * 1000, hi * 1000);
        a = b;
    }
    outfeed_set_ranges(r);
}

/// Starts a CW decoder on each IQ stream once its packets come at the rate OctoSkim set.
void cw_start_streams(void) {
    for (int i = 0; i < iq_count(); ++i) {
        struct iq_stream *s = iq_get(i);
        if (!s->stream_id || atomic_load(&s->samples) == 0) continue;
        if (iq_class_rate((uint16_t) atomic_load(&s->packet_class)) != s->rate_set) continue;
        if (s->want_cw && g.run_cfg.rtty && !atomic_load(&s->rtty) && !s->rtty_failed) {
            struct rtty_band *rb = rtty_band_start(s->band, s->centre_mhz, s->rate_set, on_rtty_spot, NULL);
            if (rb) atomic_store(&s->rtty, rb), sett_ranges(i);
            else s->rtty_failed = true;
        }
        if (s->want_cw && g.run_cfg.cw_decode && !atomic_load(&s->cw) && !s->cw_failed) {
            struct cw_band *b = cw_band_start(s->band, s->centre_mhz, s->rate_set, on_cw_spot, NULL);
            if (b) {
                atomic_store(&s->cw, b);
                sett_ranges(i);
            } else s->cw_failed = true; // don't retry every tick (the stream doesn't cover a CW segment)
        }
        if (!s->ftx_tried) {
            s->ftx_tried = true;
            // The modes ticked on this band, plus (CW bands with "also FT8/FT4") whatever the stream covers; leave
            // out a mode that an FT8/FT4 slice on this band already decodes from its audio.
            const bool any = s->want_cw && g.run_cfg.ftx;
            bool skip8 = !(s->want8 || any), skip4 = !(s->want4 || any);
            for (int k = 0; k < atomic_load(&g.nch); ++k) {
                if (!g.ch[k].ftx_mode || strcmp(g.ch[k].ftx_bandname, s->band)) continue;
                if (g.ch[k].ftx_mode == 8) skip8 = true;
                else skip4 = true;
            }
            if (!skip8 || !skip4) {
                struct ftx_band *f = ftx_band_start_skip(s->band, s->centre_mhz, s->rate_set, on_ftx_decode, NULL, skip8, skip4);
                if (f) {
                    atomic_store(&s->ftx, f);
                    fprintf(stderr, "[ft8 %sm] decoding %s MHz from the IQ stream\n", s->band, ftx_band_describe(f));
                } else fprintf(stderr, "[ft8 %sm] the IQ stream covers neither FT8 nor FT4\n", s->band);
            }
        }
        if (s->want_wspr && !atomic_load(&s->tap_user)) {
            for (int k = 0; k < atomic_load(&g.nch); ++k) {
                struct channel *c = &g.ch[k];
                if (c->iq_idx != i || c->ddc || c->aprs) continue;
                c->ddc = ddc_new(s->rate_set, (double) atomic_load(&c->dial_hz) + 1500.0 - s->centre_mhz * 1e6);
                if (!c->ddc) break;
                atomic_store(&s->tap_user, c);
                fprintf(stderr, "[iq %sm] decoding WSPR %.4f MHz from the IQ stream\n", s->band,
                        (double) atomic_load(&c->dial_hz) / 1e6);
            }
        }
        if (s->want_aprs && !atomic_load(&s->tap_user2)) {
            for (int k = 0; k < atomic_load(&g.nch); ++k) {
                struct channel *c = &g.ch[k];
                if (c->iq_idx != i || c->ddc || c->aprs != 2) continue;
                c->ddc = ddc_new(s->rate_set, (double) atomic_load(&c->dial_hz) + 1500.0 - s->centre_mhz * 1e6);
                if (!c->ddc) break;
                atomic_store(&s->tap_user2, c);
                fprintf(stderr, "[iq %sm] decoding HF APRS %.4f MHz from the IQ stream\n", s->band,
                        (double) atomic_load(&c->dial_hz) / 1e6);
            }
        }
    }
}

void cw_stop_streams(void) {
    for (int i = 0; i < iq_count(); ++i) {
        struct iq_stream *s = iq_get(i);
        struct cw_band *b = atomic_exchange(&s->cw, NULL);
        if (b) cw_band_stop(b);
        struct ftx_band *f = atomic_exchange(&s->ftx, NULL);
        if (f) ftx_band_stop(f);
        struct rtty_band *r = atomic_exchange(&s->rtty, NULL);
        if (r) rtty_band_stop(r);
        atomic_store(&s->tap_user, NULL);
        atomic_store(&s->tap_user2, NULL);
    }
}
#endif // HAVE_CW
// ****************************************
// main
// ****************************************

/// Fresh install: if no radio IP is set and exactly one radio is announcing itself, use it.
static void autofill_radio(void) {
    char ip[48], desc[96];
    pthread_mutex_lock(&g.cfg_lock);
    const bool no_host = !g.cfg.host[0];
    pthread_mutex_unlock(&g.cfg_lock);
    if (!no_host || !discovery_single(ip, sizeof(ip), desc, sizeof(desc))) return;
    pthread_mutex_lock(&g.cfg_lock);
    const bool ok = !g.cfg.host[0] && config_set(&g.cfg, "host", ip) == 0;
    if (ok) config_save(&g.cfg, g.cfg_path);
    pthread_mutex_unlock(&g.cfg_lock);
    if (!ok) return;
    fprintf(stderr, "[discovery] found %s at %s and saved it as the radio\n", desc, ip);
    state_set_run(RS_STOPPED, "Found your %s at %s. Choose your bands in Settings, then press Start.", desc, ip);
}

static void on_signal(int sig) {
    (void) sig;
    atomic_store(&g.quit, true);
}

#ifdef _WIN32
static _Atomic bool main_done;
/// Closing the console window, logging off or shutting down: stop cleanly (close OctoSkim's slices) before Windows
/// ends the process. Windows allows about 5 s.
static BOOL WINAPI on_console_event(DWORD ev) {
    (void) ev;
    atomic_store(&g.quit, true);
    for (int i = 0; i < 45 && !atomic_load(&main_done); ++i) Sleep(100);
    return TRUE;
}
#endif

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n\n"
#ifdef _WIN32
            "Settings are read from %%APPDATA%%\\OctoSkim\\octoskim.conf (change them in the web page).\n"
#else
            "Settings are read from ~/.config/octoskim/octoskim.conf (change them in the web page).\n"
#endif
            "Options given here override the file for this run.\n\n"
            "  -h, --host <ip>          Radio IP\n"
            "  -s, --station <name>     SmartSDR station name to follow (default: first GUI client found)\n"
            "  -l, --slices <letters>   Skim these open slices, e.g. ABCD (default: all of the station's slices)\n"
            "  -f, --freqs <MHz,...>    Open OctoSkim's own slices on these dial frequencies instead\n"
            "  -d, --first-dax <n>      Lowest DAX channel to use (default 1)\n"
            "  -g, --gain <0-100>       DAX audio gain (default 50)\n"
            "  -u, --udp-port <port>    Local UDP port for audio (default: any free port)\n"
            "  -j, --decoders <n>       WSPR decoder threads (default 0 = auto: CPU threads - 1, max 8)\n"
            "  -p, --http-port <port>   Web GUI port (default 8080, 0 = off)\n"
            "      --upload             Report decodes to WSPRnet (needs --call and --grid)\n"
            "      --call <CALL>        Your callsign, as the reporter\n"
            "      --grid <GRID>        Your 4 or 6 character Maidenhead locator\n"
            "      --config <file>      Use this settings file\n"
            "      --no-autostart       Wait for Start in the web page\n"
            "      --no-browser         Don't open the web page on start (Windows)\n"
            "  -t, --test-spots <CALL>  Post a fake spot at dial+1500 Hz on every slice each slot\n"
            "  -v, --verbose            Log status lines and every spot command\n",
            prog);
}

int main(int argc, char **argv) {
    memset(&g, 0, sizeof(g));
    logring_start(); // keeps the recent log for the support report
    for (int k = 0; k < 60; ++k) atomic_store(&g.load_hist[k], -1);
    if (platform_init() != 0) {
        fprintf(stderr, "Cannot start networking\n");
        return 1;
    }
    pthread_mutex_init(&g.cfg_lock, NULL);
    pthread_mutex_init(&g.disc_lock, NULL);
    pthread_mutex_init(&g.job_lock, NULL);
    pthread_cond_init(&g.job_cond, NULL);
    g.udp_fd = -1;
    g.api.fd = -1;
    state_init();

    config_defaults(&g.cfg);
    config_default_path(g.cfg_path, sizeof(g.cfg_path));
    // --config has to be known before the file is loaded, so look for it first.
    for (int i = 1; i + 1 < argc; ++i)
        if (!strcmp(argv[i], "--config")) snprintf(g.cfg_path, sizeof(g.cfg_path), "%s", argv[i + 1]);
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "-V") || !strcmp(argv[i], "--version")) return printf("OctoSkim %s\nDesigned and tested by VE6KDX. Code written by Claude (Anthropic) using Claude Code\n", OCTOSKIM_VERSION), 0;
    fprintf(stderr, "OctoSkim %s - designed and tested by VE6KDX, code written by Claude (Anthropic) using Claude Code\n", OCTOSKIM_VERSION);
    config_migrate_old(g.cfg_path);
    const bool had_file = config_load(&g.cfg, g.cfg_path) == 0;
    if (!had_file) g.cfg.setup_done = false; // a new install: the page opens the setup
    const char *env = getenv("SSDR_RADIO_ADDRESS");
    if (env && !g.cfg.host[0]) config_set(&g.cfg, "host", env);

    static const struct option opts[] = {
        {"host", required_argument, NULL, 'h'},       {"station", required_argument, NULL, 's'},
        {"slices", required_argument, NULL, 'l'},     {"freqs", required_argument, NULL, 'f'},
        {"first-dax", required_argument, NULL, 'd'},  {"gain", required_argument, NULL, 'g'},
        {"udp-port", required_argument, NULL, 'u'},   {"decoders", required_argument, NULL, 'j'},
        {"http-port", required_argument, NULL, 'p'},  {"test-spots", required_argument, NULL, 't'},
        {"verbose", no_argument, NULL, 'v'},          {"upload", no_argument, NULL, 'U'},
        {"call", required_argument, NULL, 'C'},       {"grid", required_argument, NULL, 'G'},
        {"upload-url", required_argument, NULL, 'X'}, {"config", required_argument, NULL, 'K'},
        {"no-autostart", no_argument, NULL, 'N'},     {"help", no_argument, NULL, 'H'},
        {"version", no_argument, NULL, 'V'},          {"no-browser", no_argument, NULL, 'B'},
        {0},
    };
    int o;
    while ((o = getopt_long(argc, argv, "h:s:l:f:d:g:u:j:p:t:vV", opts, NULL)) != -1) {
        const char *key = NULL;
        switch (o) {
            case 'h': key = "host"; break;
            case 's': key = "station"; break;
            case 'l':
                key = "slices";
                g.cfg.manage_slices = false;
                break;
            case 'f':
                key = "freqs";
                g.cfg.manage_slices = true;
                break;
            case 'd': key = "first_dax"; break;
            case 'g': key = "gain"; break;
            case 'u': key = "udp_port"; break;
            case 'j': key = "wspr_threads"; break;
            case 'p': key = "http_port"; break;
            case 'C': key = "call"; break;
            case 'G': key = "grid"; break;
            case 'X': key = "upload_url"; break;
            case 'U': g.cfg.upload = true; break;
            case 'N': g.cfg.autostart = false; break;
            case 't': g.test_call = optarg; break;
            case 'v': g.verbose = cli_verbose = true; break;
            case 'K': break; // handled above
            case 'B': g.no_browser = true; break;
            case 'H': usage(argv[0]); return 0;
            case 'V': printf("OctoSkim %s\n", OCTOSKIM_VERSION); return 0;
            default: usage(argv[0]); return 1;
        }
        if (key && config_set(&g.cfg, key, optarg) != 0) {
            fprintf(stderr, "Invalid value for %s: %s\n", key, optarg);
            return 1;
        }
    }
    if (!had_file && config_save(&g.cfg, g.cfg_path) == 0) fprintf(stderr, "[config] created %s\n", g.cfg_path);
    fprintf(stderr, "[config] settings file: %s\n", g.cfg_path);
    {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s", g.cfg_path);
        char *sl = strrchr(dir, '/');
        char *bs = strrchr(dir, '\\');
        if (bs && (!sl || bs > sl)) sl = bs;
        if (sl) *sl = '\0';
        else snprintf(dir, sizeof(dir), ".");
        iq_set_dir(dir);
        scp_init(dir, g.cfg.scp);
        snprintf(g_dir, sizeof(g_dir), "%s", dir);
        decoder_wspr_config(g.cfg.wspr_deep, dir);
        fst4_config(dir, g.cfg.call);
        wsjtx_ftx_config(g.cfg.ftx_depth);
        if (g.cfg.log_detail) g.verbose = true;
        dxcc_init(dir);
        const struct config e = config_effective(&g.cfg);
        dx_start(&e);
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
    SetConsoleTitleA("OctoSkim " OCTOSKIM_VERSION " - close this window to stop OctoSkim");
#else
    signal(SIGPIPE, SIG_IGN);
#endif

    if (g.cfg.upload && config_module_on(&g.cfg, "wspr")) {
        if (!g.cfg.call[0] || strlen(g.cfg.grid) < 4) {
            fprintf(stderr, "WSPRnet upload needs a callsign and grid (--call, --grid or the web page)\n");
            g.cfg.upload = false;
        } else {
            wsprnet_start(g.cfg.upload_url, g.cfg.call, g.cfg.grid);
        }
    }
    {
        const struct config e = config_effective(&g.cfg);
        feeds_start(&e);
        aprs_apply(&e);
    }
    if (g.cfg.http_port > 0 && httpd_start(g.cfg.http_port, web_handler) != 0) {
        // Most likely another OctoSkim is still running (VE6KDX 14-Dec: a hung first copy kept the port, the second ran
        // without a web page and both talked to the radio). Don't run half-working beside it.
        fprintf(stderr, "[web] OctoSkim is not starting: port %d is taken, most likely by another OctoSkim that is still "
                        "running. End every OctoSkim in Task Manager (or change http_port in the settings file), then "
                        "start OctoSkim again.\n", g.cfg.http_port);
#ifdef _WIN32
        fprintf(stderr, "This window closes in 60 seconds.\n");
        Sleep(60000);
#endif
        return 1;
    }
#ifdef _WIN32
    else if (g.cfg.http_port > 0 && !g.no_browser) { // open the page, as there's no other window to look at
        char url[64];
        snprintf(url, sizeof(url), "http://localhost:%d/", g.cfg.http_port);
        ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL);
    }
#endif
    if (g.cfg.http_port <= 0 && !g.cfg.host[0]) {
        usage(argv[0]);
        return 1;
    }

    pthread_create(&sched_thr, NULL, sched_main, NULL);
    atomic_store(&g.want_run, g.cfg.autostart && g.cfg.host[0]);
    state_set_run(RS_STOPPED, g.cfg.host[0] ? "Stopped. Press Start." : "Enter the radio IP in Settings, then Start.");

    while (!atomic_load(&g.quit)) {
        if (!atomic_load(&g.want_run)) {
            pthread_mutex_lock(&g.cfg_lock);
            const bool no_host = !g.cfg.host[0];
            pthread_mutex_unlock(&g.cfg_lock);
            state_set_run(RS_STOPPED, no_host ? "Looking for radios on the network. You can also type the radio's IP "
                                                "address in Settings."
                                              : "Stopped. Press Start.");
            discovery_start();
            while (!atomic_load(&g.want_run) && !atomic_load(&g.quit)) {
                sleep_ms(250);
                autofill_radio();
            }
            continue;
        }
        discovery_stop();
        atomic_store(&g.restart, false);
        const bool retry = run_session();
        if (atomic_load(&g.quit)) break;
        if (atomic_load(&g.restart)) continue; // settings changed or Start pressed: reconnect straight away
        if (!atomic_load(&g.want_run)) continue;
        if (retry) {
            // Back off when the radio keeps refusing: each try opens and closes things, and the radio's relays click.
            static int fails;
            fails = session_ok ? 0 : fails + 1;
            session_ok = false;
            const int wait_s = fails <= 2 ? RECONNECT_S : fails <= 5 ? 60 : 300;
            if (wait_s > RECONNECT_S) fprintf(stderr, "[state] %d failed tries in a row: next try in %d s\n", fails, wait_s);
            for (int i = 0; i < wait_s * 4 && atomic_load(&g.want_run) && !atomic_load(&g.quit) &&
                            !atomic_load(&g.restart);
                 ++i)
                sleep_ms(250);
        } else {
            // An error a retry won't fix: wait for new settings or Start.
            while (atomic_load(&g.want_run) && !atomic_load(&g.quit) && !atomic_load(&g.restart)) sleep_ms(250);
        }
    }

    fprintf(stderr, "Shutting down\n");
    ag_stop(); // hand the Antenna Genius ports back to their own band source
    discovery_stop();
    httpd_stop();
    wsprnet_stop();
    outfeed_stop();
#ifdef _WIN32
    atomic_store(&main_done, true);
#endif
    return 0;
}

