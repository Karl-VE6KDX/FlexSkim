// SPDX-License-Identifier: GPL-3.0-or-later
/// @file session.c
/// @brief Radio session: connect, sign in, open slices/panadapters/streams, keep them where they belong, tear down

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
#include "ag.h"
#include "resample.h"
#include "wf.h"
#include "logring.h"
#include "ring_buffer.h"
#include "slot_timer.h"
#include "spots.h"
#include "spotlist.h"
#include "cluster.h"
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

// ****************************************
// Session setup / teardown
// ****************************************

static int api_ok(const char *what, int rc, uint32_t code, const char *msg) {
    if (rc != 0) {
        fprintf(stderr, "[setup] %s: no response\n", what);
        return -1;
    }
    if (code != 0) {
        fprintf(stderr, "[setup] %s failed: 0x%08X %s\n", what, code, msg);
        return -1;
    }
    return 0;
}

static int open_udp(int port) {
    g.udp_fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
    if (!sock_valid(g.udp_fd)) {
        g.udp_fd = -1;
        return -1;
    }
    const int rcvbuf = 4 * 1024 * 1024;
    setsockopt(g.udp_fd, SOL_SOCKET, SO_RCVBUF, (const void *) &rcvbuf, sizeof(rcvbuf));
    int got = 0;
    socklen_t gl = sizeof(got);
    getsockopt(g.udp_fd, SOL_SOCKET, SO_RCVBUF, (void *) &got, &gl);
#ifndef _WIN32
    // 8 slices send ~1500 packets/s. Linux caps the buffer at net.core.rmem_max (often only 208 KB), which is too
    // small to ride out a short stall on a slow PC; the installer raises it.
    if (got < 2 * 1024 * 1024)
        fprintf(stderr, "[setup] UDP receive buffer is only %d KB; for 8 slices run: sudo sysctl -w net.core.rmem_max=8388608\n",
                got / 1024);
#endif
    sock_set_rcvtimeo(g.udp_fd, 200);
    struct sockaddr_in a = {
        .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY), .sin_port = htons((uint16_t) port)};
    if (bind(g.udp_fd, (struct sockaddr *) &a, sizeof(a)) != 0) {
        perror("[setup] bind UDP");
        sock_close(g.udp_fd);
        g.udp_fd = -1;
        return -1;
    }
    socklen_t al = sizeof(a);
    getsockname(g.udp_fd, (struct sockaddr *) &a, &al);
    return ntohs(a.sin_port);
}

// DAX channels held by slices (index = channel), filled from slice status and our own assignments.
static int dax_owner[9];

static bool dax_channel_taken(int ch, int slice_idx) {
    return ch >= 1 && ch <= 8 && dax_owner[ch] >= 0 && dax_owner[ch] != slice_idx;
}

static void mark_dax_taken(int ch, int slice_idx) {
    if (ch >= 1 && ch <= 8) dax_owner[ch] = slice_idx;
}

/// SmartSDR restores its layout (panadapters, then slices) for a while after it connects. If OctoSkim opens its
/// panadapters meanwhile, it takes the ones SmartSDR wants and SmartSDR crawls (VE6KDX 21-Dec: OctoSkim found the
/// station within its 15 s retry, while SmartSDR was still starting). So wait until the station's panadapters and
/// slices stop changing: 6 s unchanged, or 12 s with none at all; at most 90 s.
static void wait_smartsdr_settled(void) {
    int last = -1, stable = 0;
    bool told = false;
    for (int t = 0; t < 180 && !session_should_end(); ++t) {
        int n = 0;
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 16; ++k) n += g.slices[k].seen && g.slices[k].in_use && g.slices[k].client_handle == g.gui_handle;
        for (int k = 0; k < 32; ++k) n += g.radio_pans[k].alive && g.radio_pans[k].handle == g.gui_handle;
        pthread_mutex_unlock(&g.disc_lock);
        if (n == last) {
            if (++stable >= (n > 0 ? 12 : 24)) break;
        } else {
            if (last >= 0 && !told) {
                fprintf(stderr, "[setup] SmartSDR is still opening its panadapters and slices: waiting until it is done\n");
                state_set_run(RS_CONNECTING, "Waiting for SmartSDR to finish opening its panadapters and slices");
                told = true;
            }
            stable = 0;
            last = n;
        }
        sleep_ms(500);
    }
    if (told) fprintf(stderr, "[setup] SmartSDR's layout is ready (%d panadapters and slices)\n", last);
}

/// WSPR dial frequencies (MHz), all regions. 2200 m and 630 m are taken whole (WSPR, FST4W and FST4 move about).
static const double wspr_dials[] = {1.8366, 3.5686, 5.2872, 5.3647, 7.0386, 10.1387, 14.0956,
                                    18.1046, 21.0946, 24.9246, 28.1246, 50.293, 70.091, 144.489};

/// "I tune the slices, OctoSkim listens": does OctoSkim decode this slice of the followed station? Only slices in
/// DIGU or USB on a WSPR, FT8, FT4 or FST4 frequency, unless the operator listed letters under "Only these slices".
/// Anything else (an SSB, CW or monitoring slice) is the operator's and left alone (0.34.1). Call with disc_lock held.
static bool follow_wants(const struct slice_info *si, const struct config *cfg) {
    if (!si->seen || !si->in_use || si->client_handle != g.gui_handle) return false;
    if (cfg->slices[0]) return si->letter && strchr(cfg->slices, si->letter);
    if (si->mode[0] && strcmp(si->mode, "DIGU") != 0 && strcmp(si->mode, "USB") != 0) return false;
    const double mhz = si->dial_hz / 1e6;
    if ((mhz >= 0.1357 && mhz <= 0.1378) || (mhz >= 0.472 && mhz <= 0.479)) return true;
    for (size_t i = 0; i < sizeof(wspr_dials) / sizeof(wspr_dials[0]); ++i)
        if (fabs(mhz - wspr_dials[i]) < 0.0005) return true;
#ifdef HAVE_CW
    if (ftx_mode_for_dial(mhz, NULL, 0)) return true;
#endif
    return false;
}

/// Following SmartSDR: has the set of slices OctoSkim should decode changed (opened, closed, retuned)?
static bool follow_set_changed(const struct config *cfg) {
    bool want[16] = {false}, have[16] = {false};
    const int n = atomic_load(&g.nch);
    for (int i = 0; i < n; ++i)
        if (g.ch[i].slice_idx >= 0 && g.ch[i].slice_idx < 16) have[g.ch[i].slice_idx] = true;
    pthread_mutex_lock(&g.disc_lock);
    for (int k = 0; k < 16; ++k) want[k] = follow_wants(&g.slices[k], cfg);
    bool moved_mode = false; // a slice retuned from one mode's frequency to another's (FT8 -> WSPR)
#ifdef HAVE_CW
    for (int i = 0; i < n && !moved_mode; ++i) {
        const int k = g.ch[i].slice_idx;
        if (k < 0 || k >= 16 || g.ch[i].aprs || !want[k]) continue;
        moved_mode = ftx_mode_for_dial(g.slices[k].dial_hz / 1e6, NULL, 0) != g.ch[i].ftx_mode;
    }
#endif
    pthread_mutex_unlock(&g.disc_lock);
    return moved_mode || memcmp(want, have, sizeof(want)) != 0;
}

/// Share the radio: slice k is the operator's, never closed, retuned or robbed of its DAX channel. As OctoSkim's own
/// multiFLEX station that is every slice of another station; bound to SmartSDR's station, the kept letters.
/// Caller holds disc_lock.
static bool slice_is_operators(int k) {
    const struct slice_info *si = &g.slices[k];
    if (!g.run_cfg.manage_slices || g.run_cfg.standalone || !si->seen || !si->in_use || g.created[k]) return false;
    if (g.own_station) return si->client_handle && si->client_handle != g.api.handle;
    return si->letter && strchr(g.run_cfg.keep_slice, si->letter);
}

/// True when one of the slices kept for the operator uses DAX channel `ch` (never taken from them).
static bool dax_held_by_kept(int ch) {
    if (!g.run_cfg.manage_slices || g.run_cfg.standalone) return false;
    bool held = false;
    pthread_mutex_lock(&g.disc_lock);
    for (int k = 0; k < 16 && !held; ++k) held = slice_is_operators(k) && g.slices[k].dax == ch;
    pthread_mutex_unlock(&g.disc_lock);
    return held;
}

static int setup_channel(struct channel *c) {
    uint32_t code;
    char msg[256];
    char what[64];
    if (c->slice_idx < 0) return 0; // WSPR from an IQ stream: no slice, no DAX audio

    // DAX channel follows the slice letter: A = DAX 1 ... H = DAX 8.
    bool just_set = false;
    const int want = (c->letter >= 'A' && c->letter <= 'H') ? c->letter - 'A' + 1 : 0;
    if (want && c->dax_ch != want) {
        // Free the channel if another slice holds it (that slice is on the wrong channel by the same rule).
        pthread_mutex_lock(&g.disc_lock);
        int holder = -1;
        for (int k = 0; k < 16; ++k)
            if (k != c->slice_idx && g.slices[k].seen && g.slices[k].in_use && g.slices[k].dax == want) holder = k;
        // Never take it from a slice kept for the operator: their own DAX app may be listening on it.
        const char hl = holder >= 0 ? g.slices[holder].letter : 0;
        const bool holder_kept = holder >= 0 && slice_is_operators(holder);
        pthread_mutex_unlock(&g.disc_lock);
        if (holder_kept) {
            fprintf(stderr, "[slice %c] DAX %d belongs to your slice %c, using another channel\n", c->letter, want, hl);
            mark_dax_taken(want, holder);
            if (c->dax_ch > 0 && dax_channel_taken(c->dax_ch, c->slice_idx)) c->dax_ch = 0;
        } else if (holder >= 0) {
            flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice set %d dax=0", holder);
            fprintf(stderr, "[slice %c] took DAX %d from slice %d\n", c->letter, want, holder);
        }
        const int rc = holder_kept ? -1 : flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice set %d dax=%d", c->slice_idx, want);
        if (holder_kept) {
            // keep the channel it has unless that one is taken too; otherwise pick a free one below
        } else if (rc == 0 && code == 0) {
            c->dax_ch = want;
            just_set = true;
            mark_dax_taken(want, c->slice_idx);
            pthread_mutex_lock(&g.disc_lock);
            g.slices[c->slice_idx].dax = want;
            if (holder >= 0) g.slices[holder].dax = 0;
            pthread_mutex_unlock(&g.disc_lock);
        } else {
            fprintf(stderr, "[slice %c] DAX %d refused (%s0x%08X %s), using another channel\n", c->letter, want,
                    rc ? "no response, " : "", rc ? 0 : code, rc ? "" : msg);
            if (c->dax_ch > 0 && dax_channel_taken(c->dax_ch, c->slice_idx)) c->dax_ch = 0;
        }
    }
    if (c->dax_ch <= 0) {
        // Try free DAX channels (1..8) from first_dax on, skipping ones other slices already hold.
        for (int ch = g.run_cfg.first_dax; ch <= 8 && c->dax_ch <= 0; ++ch) {
            if (dax_channel_taken(ch, c->slice_idx) || dax_held_by_kept(ch)) continue;
            const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice set %d dax=%d", c->slice_idx, ch);
            if (rc == 0 && code == 0) {
                c->dax_ch = ch;
                mark_dax_taken(ch, c->slice_idx);
            } else {
                fprintf(stderr, "[slice %c] DAX channel %d refused (%s0x%08X %s), trying the next one\n", c->letter, ch,
                        rc ? "no response, " : "", rc ? 0 : code, rc ? "" : msg);
            }
        }
        if (c->dax_ch <= 0) {
            fprintf(stderr, "[slice %c] no DAX channel available, skipping this slice\n", c->letter);
            return -1;
        }
    } else if (!just_set) {
        if (g.verbose) fprintf(stderr, "[slice %c] already on DAX %d\n", c->letter, c->dax_ch);
    }

    // nDAX sends this; it is not on the public wiki. A failure here is logged but not fatal.
    if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "dax audio set %d slice=%d", c->dax_ch, c->slice_idx) ==
            0 && code != 0)
        fprintf(stderr, "[setup] dax audio set %d: 0x%08X %s (continuing)\n", c->dax_ch, code, msg);

    snprintf(what, sizeof(what), "stream create dax_rx %d", c->dax_ch);
    if (api_ok(what, flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "stream create type=dax_rx dax_channel=%d",
                                   c->dax_ch), code, msg) != 0)
        return -1;
    c->stream_id = (uint32_t) strtoul(msg, NULL, 16);

    flex_api_send(&g.api, "audio stream 0x%08X slice %d gain %d", c->stream_id, c->slice_idx, g.run_cfg.gain);
    state_slice_update((int) (c - g.ch), c->letter, c->dax_ch, atomic_load(&c->dial_hz));
    fprintf(stderr, "[slice %c] DAX %d stream 0x%08X\n", c->letter, c->dax_ch, c->stream_id);
    return 0;
}

/// Slices per model, from FlexRadio's specs. Used when "info" doesn't report a slice count.
static int slices_for_model(const char *m) {
    static const struct { const char *prefix; int n; } t[] = {
        {"FLEX-6700", 8}, {"FLEX-6600", 4}, {"FLEX-6500", 4}, {"FLEX-6400", 2}, {"FLEX-6300", 2},
        {"FLEX-8600", 4}, {"FLEX-8400", 2}, {"AU-520", 4},    {"AU-510", 2},
    };
    for (size_t i = 0; i < sizeof(t) / sizeof(t[0]); ++i)
        if (strstr(m, t[i].prefix)) return t[i].n; // "AU-520" may come as "FLEX-AU-520" or "AU-520M"
    return 0;
}

/// Finds key=value (value optionally in quotes) in a comma-separated "info" reply.
static bool info_value(const char *reply, const char *key, char *out, size_t len) {
    const size_t kl = strlen(key);
    for (const char *p = reply; (p = strstr(p, key)) != NULL; p += kl) {
        if ((p != reply && p[-1] != ',' && p[-1] != ' ') || p[kl] != '=') continue;
        const char *v = p + kl + 1;
        const bool quoted = *v == '"';
        if (quoted) ++v;
        size_t n = 0;
        while (v[n] && v[n] != (quoted ? '"' : ',') && n + 1 < len) ++n;
        snprintf(out, len, "%.*s", (int) n, v);
        return true;
    }
    return false;
}

char g_radio_serial[48];

/// What OctoSkim uses on each radio antenna input, for the Antenna Genius (AG thread, every couple of seconds).
int ag_usage(struct ag_input *in, int max, char *serial, size_t serial_len) {
    if (!atomic_load(&g.running)) return -1;
    int n = 0;
    pthread_mutex_lock(&g.disc_lock);
    snprintf(serial, serial_len, "%s", g_radio_serial);
    for (int pass = 0; pass < 2; ++pass)
        for (int k = 0; k < (pass ? iq_count() : 16); ++k) {
            const char *ant = NULL;
            double mhz = 0;
            bool ours = true;
            if (!pass) {
                const struct slice_info *s = &g.slices[k];
                if (!s->seen || !s->in_use || !s->rxant[0]) continue;
                ant = s->rxant, mhz = (double) s->dial_hz / 1e6;
                ours = g.created[k] || atomic_load(&g.want_hz[k]) != 0;
            } else {
                const struct iq_stream *st = iq_get(k);
                if (!st || !st->pan) continue;
                for (int p = 0; p < 32; ++p)
                    if (g.radio_pans[p].alive && g.radio_pans[p].id == st->pan && g.radio_pans[p].ant[0]) ant = g.radio_pans[p].ant;
                mhz = st->centre_mhz;
            }
            if (!ant) continue;
            int i = 0;
            while (i < n && strcmp(in[i].input, ant)) i++;
            if (i == n) {
                if (n == max) continue;
                memset(&in[n], 0, sizeof(in[n]));
                snprintf(in[n].input, sizeof(in[n].input), "%s", ant);
                n++;
            }
            if (!ours) in[i].foreign = true;
            else if (in[i].n < AG_MAX_FREQS && mhz > 0) in[i].mhz[in[i].n++] = mhz;
        }
    pthread_mutex_unlock(&g.disc_lock);
    if (!serial[0]) discovery_serial(g.run_cfg.host, serial, serial_len);
    return n;
}

/// Asks the radio for its model and slice count, keeps them in the settings, and logs them.
static void learn_radio_model(void) {
    uint32_t code = 0;
    char msg[1024] = "";
    if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "info") != 0 || code != 0) return;
    rs_set_group("info", msg, ',');
    char model[24] = "", nslice[8] = "";
    info_value(msg, "model", model, sizeof(model));
    { // its serial number: the Antenna Genius binds its ports to it (0.33.0)
        char ser[48] = "";
        if (!info_value(msg, "chassis_serial", ser, sizeof(ser))) info_value(msg, "serial", ser, sizeof(ser));
        if (ser[0]) {
            pthread_mutex_lock(&g.disc_lock);
            snprintf(g_radio_serial, sizeof(g_radio_serial), "%s", ser);
            pthread_mutex_unlock(&g.disc_lock);
        }
    }
    if (!info_value(msg, "slice", nslice, sizeof(nslice))) info_value(msg, "slices", nslice, sizeof(nslice));
    int n = atoi(nslice);
    if (n <= 0 || n > 8) n = slices_for_model(model);
    if (n <= 0) n = 8;
    char nscu[8] = "";
    info_value(msg, "scu", nscu, sizeof(nscu));
    int scus = atoi(nscu);
    if (scus <= 0 || scus > 4) scus = n >= 4 && strncmp(model, "FLEX-6500", 9) != 0 ? 2 : 1;
    char ants[64] = "";
    if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "ant list") == 0 && code == 0)
        snprintf(ants, sizeof(ants), "%s", msg);
    for (char *q = ants; *q; ++q)
        if (!isalnum((unsigned char) *q) && *q != '_' && *q != ',') *q = '\0';
    fprintf(stderr, "[radio] %s, %d slices, %d receiver(s), antennas %s\n", model[0] ? model : "unknown model", n, scus,
            ants[0] ? ants : "(not reported)");
    pthread_mutex_lock(&g.cfg_lock);
    if (strcmp(g.cfg.radio_model, model) != 0 || g.cfg.max_slices != n || g.cfg.scus != scus ||
        (ants[0] && strcmp(g.cfg.ant_list, ants) != 0)) {
        snprintf(g.cfg.radio_model, sizeof(g.cfg.radio_model), "%s", model);
        g.cfg.max_slices = n;
        g.cfg.scus = scus;
        if (ants[0]) snprintf(g.cfg.ant_list, sizeof(g.cfg.ant_list), "%s", ants);
        config_save(&g.cfg, g.cfg_path);
    }
    pthread_mutex_unlock(&g.cfg_lock);
    g.run_cfg.max_slices = n;
    g.run_cfg.scus = scus;
    snprintf(g.run_cfg.radio_model, sizeof(g.run_cfg.radio_model), "%s", model);
}

/// Extra radio facts for the Status page: firmware versions, uptime, meters (temperature, voltages, levels), GPS,
/// radio-wide status. Refusals are harmless (e.g. no GPS on a 6300).
static void learn_radio_status(void) {
    uint32_t code = 0;
    char msg[1024] = "";
    if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "version") == 0 && code == 0)
        rs_set_group("version", msg, '#');
    if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "radio uptime") == 0 && code == 0) {
        const char *eq = strchr(msg, '=');
        const char *num = eq ? eq + 1 : msg;
        if (isdigit((unsigned char) *num)) rs_set_uptime(atoll(num));
    }
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub radio all");
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub meter all");
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub gps all");
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub atu all");
}

static void *ping_thread(void *arg) {
    (void) arg;
    while (atomic_load(&g.pinging) && !atomic_load(&g.api.closed)) {
        flex_api_send(&g.api, "ping");
        for (int i = 0; i < 10 && atomic_load(&g.pinging); ++i) sleep_ms(100);
    }
    return NULL;
}

#define SAVED_LAYOUT_KEY "*saved*"
#define SAVED_LAYOUT "OctoSkim saved layout"

/// On Stop/exit: load the SmartSDR global profile chosen in Settings, so the radio goes back to that layout.
static void restore_profile(void) {
    const char *p = g.run_cfg.stop_profile;
    // OctoSkim's own station disappears on exit and never touched SmartSDR's layout, so nothing to restore
    if (!p[0] || g.run_cfg.standalone || g.own_station) return;
    if (!strcmp(p, SAVED_LAYOUT_KEY)) {
        if (!g.saved_layout) return;
        p = SAVED_LAYOUT;
    }
    uint32_t code = 0;
    char msg[128];
    const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 8000, "profile global load \"%s\"", p);
    if (rc == 0 && code == 0) fprintf(stderr, "[profile] loaded SmartSDR profile \"%s\"\n", p);
    else fprintf(stderr, "[profile] radio would not load profile \"%s\" (%s0x%08X %s)\n", p, rc ? "no response, " : "",
                 rc ? 0 : code, rc ? "" : msg);
}

/// WSPR sits at 1400-1600 Hz: a 1300-1700 Hz filter and slow AGC keep strong signals elsewhere in the passband
/// (FT8 next door on 30 m, for example) from pumping the AGC.
/// Panadapter width for the WSPR zoom. At 3 kHz centred on dial + 1.5 kHz the slice sat exactly on the left edge, and
/// the 6700 moves slices that sit near an edge; 4 kHz keeps it 500 Hz inside.
static void tune_slice(int idx, double mhz, const char *why);
static double zoom_bw_mhz(double khz) { return (khz < 4.0 ? 4.0 : khz) / 1000.0; }

/// The radio's noise tools and AGC on one of OctoSkim's slices (0.28.1). Band memory can bring back NR, NB or a notch
/// from someone's SSB listening; they smear weak FT8/WSPR tones, and the decoders do their own noise work. The
/// licensed ones (anft, nrf, rnnoise, speex_nr) are refused on radios without them, which is harmless.
static int slice_dsp_settings(int idx) {
    const struct config *c = &g.run_cfg;
    int sent = 0;
    // Only the tools the slice reports as on are switched off (from its status, g.slice_dsp: "nr=1 nb=1 ..."): a
    // blind "off" for every tool made the radio answer with errors for ones it lacks or that were already off
    // (VE6KDX's 0.28.1 log: 0xE2000000, "Bad field 'rnnoise=0'"; 0.28.2).
    if (c->dsp_off) {
        char d[160];
        pthread_mutex_lock(&g.disc_lock);
        snprintf(d, sizeof(d), "%s", g.slice_dsp[idx]);
        pthread_mutex_unlock(&g.disc_lock);
        for (char *sv = NULL, *t = strtok_r(d, " ", &sv); t; t = strtok_r(NULL, " ", &sv)) {
            char *eq = strchr(t, '=');
            if (!eq || !strncmp(t, "agc_", 4) || !strncmp(t, "wnb=", 4) || atoi(eq + 1) == 0) continue;
            *eq = 0;
            flex_api_send(&g.api, "slice set %d %s=0", idx, t);
            sent++;
        }
    }
    if (c->wnb != (strstr(g.slice_dsp[idx], "wnb=1") != NULL) && (c->dsp_off || c->wnb))
        flex_api_send(&g.api, "slice set %d wnb=%d", idx, c->wnb ? 1 : 0), sent++;
    // AGC: one loud station in a 3 kHz FT8 passband pulls a fast AGC down on everyone else. "off" = fixed gain.
    if (c->slice_agc[0] && strcmp(c->slice_agc, "radio") != 0) {
        char want[24];
        snprintf(want, sizeof(want), "agc_mode=%s", c->slice_agc);
        if (!strstr(g.slice_dsp[idx], want)) flex_api_send(&g.api, "slice set %d agc_mode=%s", idx, c->slice_agc), sent++;
    }
    return sent;
}

static void wspr_slice_settings(int idx, double mhz) {
    if (aprs_hf_slice_mhz > 0 && fabs(mhz - aprs_hf_slice_mhz) < 1e-6) { // HF APRS: tones at 1600/1800 Hz
        if (g.run_cfg.mute_slices && idx >= 0 && idx < 16) flex_api_send(&g.api, "slice set %d audio_mute=1", idx), g.muted[idx] = true;
        slice_dsp_settings(idx);
        flex_api_send(&g.api, "filt %d 1200 2200", idx);
        return;
    }
    // VE6KDX (17-Dec) heard the slices in his headphones; DAX audio is taken before the mute, so decoding is unaffected.
    if (g.run_cfg.mute_slices && idx >= 0 && idx < 16) {
        flex_api_send(&g.api, "slice set %d audio_mute=1", idx);
        g.muted[idx] = true;
    }
    slice_dsp_settings(idx);
#ifdef HAVE_CW
    if (ftx_mode_for_dial(mhz, NULL, 0)) { // FT8/FT4 slice: the whole 100-3100 Hz passband
        flex_api_send(&g.api, "filt %d 100 3100", idx);
        return;
    }
#else
    (void) mhz;
#endif
    { // 630/2200 m with FST4 (QSO mode) ticked: FST4 signals use 200-2900 Hz
        const char *v = mhz > 0.40 && mhz < 0.50 ? g.run_cfg.lf630 : mhz > 0.13 && mhz < 0.14 ? g.run_cfg.lf2200 : NULL;
        bool w;
        int f4 = 0, f4w = 0;
        if (v && config_lf_parse(v, &w, &f4, &f4w) == 0 && f4 && fst4_available()) {
            flex_api_send(&g.api, "filt %d 100 3000", idx);
            return;
        }
    }
    if (!g.run_cfg.narrow_filter) return;
    flex_api_send(&g.api, "filt %d 1300 1700", idx);
}

/// UDP receive errors counted by the kernel (packets dropped because our socket buffer was full).
long long udp_rcvbuf_errors(void) {
#ifdef _WIN32
    return -1; // Windows has no per-reason UDP drop counter that is easy to read
#endif
    FILE *f = fopen("/proc/net/snmp", "r");
    if (!f) return -1;
    char hdr[1024], val[1024];
    long long out = -1;
    while (fgets(hdr, sizeof(hdr), f)) {
        if (strncmp(hdr, "Udp:", 4) != 0 || !fgets(val, sizeof(val), f)) continue;
        // Header and value lines list the same fields; find RcvbufErrors' position.
        int col = 0, want = -1;
        for (char *t = strtok(hdr, " \n"); t; t = strtok(NULL, " \n"), ++col)
            if (!strcmp(t, "RcvbufErrors")) want = col;
        col = 0;
        for (char *t = strtok(val, " \n"); t; t = strtok(NULL, " \n"), ++col)
            if (col == want) out = atoll(t);
        break;
    }
    fclose(f);
    return out;
}

/// Closes open slices (and the panadapters they were on) so all receivers are free for OctoSkim's bands.
/// keep: slice letter to leave open ('\0' = none). station_only: only the followed station's slices.
static void clear_radio(const char *keep, bool station_only, const bool *only) {
    uint32_t code;
    char msg[256];
    int idxs[16], n = 0, np = 0, nkp = 0;
    uint32_t opans[16], keep_pans[16];
    if (!keep) keep = "";
    pthread_mutex_lock(&g.disc_lock);
    for (int k = 0; k < 16; ++k) {
        const struct slice_info *si = &g.slices[k];
        if (!si->seen || !si->in_use) continue;
        if (station_only && si->client_handle != g.gui_handle) continue;
        if (only && (!only[k] || !si->client_handle || si->client_handle != g.prev_handle)) continue;
        if (si->letter && strchr(keep, si->letter)) {
            if (si->pan) keep_pans[nkp++] = si->pan;
            continue;
        }
        idxs[n++] = k;
        bool dup = !si->pan;
        for (int q = 0; q < np && !dup; ++q) dup = opans[q] == si->pan;
        if (!dup) opans[np++] = si->pan;
    }
    pthread_mutex_unlock(&g.disc_lock);
    if (!n) return;
    if (keep[0]) fprintf(stderr, "[slices] closing %d slice(s) already open to free receivers (keeping your slice%s %s)\n", n, keep[1] ? "s" : "", keep);
    else fprintf(stderr, "[slices] closing %d slice(s) already open to free receivers\n", n);
    for (int k = 0; k < n; ++k) {
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice remove %d", idxs[k]);
        if (rc != 0 || code != 0)
            fprintf(stderr, "[slices] radio would not close slice %d (%s0x%08X %s)\n", idxs[k], rc ? "no response, " : "",
                    rc ? 0 : code, rc ? "" : msg);
    }
    for (int k = 0; k < np; ++k) {
        bool kept = false;
        for (int q = 0; q < nkp && !kept; ++q) kept = opans[k] == keep_pans[q];
        if (kept) continue;
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "display pan r 0x%08X", opans[k]);
        if (rc == 0 && code == 0) fprintf(stderr, "[pans] closed panadapter 0x%08X\n", opans[k]);
        else fprintf(stderr, "[pans] radio would not close panadapter 0x%08X (0x%08X %s)\n", opans[k], rc ? 0 : code, rc ? "" : msg);
    }
    sleep_ms(1000); // let the radio release the receivers
}

/// Opens a panadapter centred on the WSPR window above `dial_mhz`. Returns its stream id, or 0 if the radio refused.
/// OctoSkim's slices only listen. If one becomes the transmit slice (the radio picks one when a station opens its first
/// slice), the radio's USB/accessory band data follows that slice's band and can switch an amplifier or antenna
/// switch (VE6KDX's amp went to 160 m, 2026-12-12). Take TX off it; in follow mode the operator's own slice keeps TX.
static void no_tx(int idx) { flex_api_send(&g.api, "slice set %d tx=0", idx); }

// IQ-only panadapters OctoSkim opened are listed in iq_pans.txt next to the settings (0.28.2). If OctoSkim is killed
// (the installer updating it, a crash, Task Manager) they stay open: following SmartSDR they then show up as SmartSDR's
// own empty pans and take the room the next start needs for its IQ streams (VE6KDX 18-Dec: "radio refused 4").
static void iq_pans_note(uint32_t pan) {
    char path[600];
    snprintf(path, sizeof(path), "%s/iq_pans.txt", g_dir);
    FILE *f = fopen(path, "a");
    if (f) { fprintf(f, "0x%08X\n", pan); fclose(f); }
}
static void iq_pans_forget(void) {
    char path[600];
    snprintf(path, sizeof(path), "%s/iq_pans.txt", g_dir);
    remove(path);
}
static void close_orphan_iq_pans(void) {
    char path[600];
    snprintf(path, sizeof(path), "%s/iq_pans.txt", g_dir);
    FILE *f = fopen(path, "r");
    if (!f) return;
    uint32_t ids[32];
    int n = 0;
    char line[64];
    while (n < 32 && fgets(line, sizeof(line), f)) { const uint32_t id = (uint32_t) strtoul(line, NULL, 16); if (id) ids[n++] = id; }
    fclose(f);
    remove(path);
    uint32_t code = 0;
    char msg[128];
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub pan all");
    sleep_ms(800);
    for (int i = 0; i < n; ++i) {
        bool alive = false, has_slice = false;
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 32; ++k) alive |= g.radio_pans[k].alive && g.radio_pans[k].id == ids[i];
        for (int k = 0; k < 16; ++k) has_slice |= g.slices[k].seen && g.slices[k].in_use && g.slices[k].pan == ids[i];
        pthread_mutex_unlock(&g.disc_lock);
        if (!alive || has_slice) continue; // gone already, or someone has a slice on it now: not ours to close
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "display pan r 0x%08X", ids[i]);
        fprintf(stderr, rc == 0 && code == 0 ? "[pans] closed IQ panadapter 0x%08X left open by OctoSkim's last run\n"
                                             : "[pans] could not close IQ panadapter 0x%08X left open by OctoSkim's last run\n", ids[i]);
    }
}

static char msg_last_pan_reply[128];

static uint32_t create_pan(double dial_mhz, const char *ant) {
    // "display pan c freq=..." (API wiki form) is confirmed on the 6700. FlexLib-style "display panafall create"
    // forms are kept as fallbacks. Each refusal is logged.
    // Without SmartSDR nobody looks at the panadapters; they exist only because a slice needs one. Keep them tiny so
    // the radio spends its time on the DAX audio instead.
    const bool unseen = g.own_station; // OctoSkim's own station: SmartSDR doesn't draw them either
    const int xpix = unseen ? 64 : 1024, ypix = unseen ? 32 : 700;
    char forms[3][128];
    snprintf(forms[0], sizeof(forms[0]), "display pan c freq=%.6f ant=%s x=%d y=%d", dial_mhz + 0.0015, ant, xpix,
             ypix); // works on VE6KDX's 6700 (v4.3.16), 2026-12-11
    snprintf(forms[1], sizeof(forms[1]), "display panafall create x=%d y=%d", xpix, ypix);
    snprintf(forms[2], sizeof(forms[2]), "display pan create x=%d y=%d", xpix, ypix);
    uint32_t id = 0;
    for (size_t k = 0; k < sizeof(forms) / sizeof(forms[0]) && !id; ++k) {
        uint32_t code = 0;
        char msg[128] = "";
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "%s", forms[k]);
        if (rc != 0 || code != 0) {
            fprintf(stderr, "[pans] radio refused \"%s\" (%s0x%08X %s)\n", forms[k],
                    rc ? "no response, " : "", rc ? 0 : code, rc ? "" : msg);
            continue;
        }
        // Response: "0x40000000,0x42000000" (panadapter id, waterfall id).
        id = (uint32_t) strtoul(msg, NULL, 16);
        snprintf(msg_last_pan_reply, sizeof(msg_last_pan_reply), "%s", msg);
        if (!id) fprintf(stderr, "[pans] unexpected panadapter reply \"%s\"\n", msg);
    }
    if (!id) {
        fprintf(stderr, "[pans] the radio would not open a panadapter for %.6f MHz\n", dial_mhz);
        return 0;
    }
    g.pans[g.npans++] = id;
    if (g.run_cfg.light_display || unseen) {
        // 8 panadapters + waterfalls at full rate leave the 6700 short of time for DAX audio: on VE6KDX's radio only
        // 76% of the audio arrived, 92% at FPS 10, waterfall rate 30 (2026-12-11). Go lower than that.
        flex_api_send(&g.api, "display pan set 0x%08X fps=%d", id, unseen ? 1 : 5);
        const char *comma = strchr(msg_last_pan_reply, ',');
        const uint32_t wf = comma ? (uint32_t) strtoul(comma + 1, NULL, 16) : 0;
        if (wf) flex_api_send(&g.api, "display panafall set 0x%08X line_duration=1", wf); // SmartSDR shows this as RATE; lower = slower (VE6KDX: 100 was its fastest)
    }
    // Put it on the right band and antenna, centred on the 200 Hz WSPR window (dial + 1.4..1.6 kHz).
    flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", id, dial_mhz + 0.0015,
                  zoom_bw_mhz(g.run_cfg.pan_zoom_khz > 0 ? g.run_cfg.pan_zoom_khz : 20));
    return id;
}

/// Opens one slice per configured frequency. Returns how many were created; *last_code gets the last refusal.
static int create_slices(uint32_t *last_code) {
    int made = 0;
    bool pans_ok = true; // stop trying once the radio refuses a panadapter
    *last_code = 0;
    for (int i = 0; i < g.run_cfg.nfreqs && !session_should_end(); ++i) {
        uint32_t code = 0;
        char msg[128] = "";
        const double f = g.run_cfg.freqs[i];
        const char *ant = config_band_ant(&g.run_cfg, i);
        // Each receiver (SCU) listens on one antenna, so only as many different antennas as the radio has SCUs.
        {
            char seen[4][8];
            int ns = 0;
            bool allowed = false;
            if (g.aprs_idx >= 0 && g.want_ant[g.aprs_idx][0]) // the 2 m slice already holds a receiver
                snprintf(seen[ns++], 8, "%s", g.want_ant[g.aprs_idx]);
            for (int k = 0; k <= i; ++k) {
                const char *a = config_band_ant(&g.run_cfg, k);
                bool dup = false;
                for (int q = 0; q < ns && !dup; ++q) dup = strcmp(seen[q], a) == 0;
                if (!dup && ns < g.run_cfg.scus && ns < 4) snprintf(seen[ns++], 8, "%s", a);
            }
            for (int q = 0; q < ns; ++q) allowed |= strcmp(seen[q], ant) == 0;
            if (!allowed) {
                fprintf(stderr, "[slices] skipping %.6f MHz on %s: the radio has %d receiver(s), already used by other "
                                "antennas\n", f, ant, g.run_cfg.scus);
                const size_t o = strlen(left_out);
                snprintf(left_out + o, sizeof(left_out) - o, "%s%.4f on %s (%d receiver%s, one antenna each)", o ? ", " : "",
                         f, ant, g.run_cfg.scus, g.run_cfg.scus == 1 ? "" : "s");
                continue;
            }
        }
        const uint32_t pan = pans_ok ? create_pan(f, ant) : 0;
        if (pans_ok && !pan) {
            pans_ok = false;
            fprintf(stderr, "[pans] opening the remaining slices without their own panadapter\n");
        }
        // With no slices open, SmartSDR adds its own slice to a new panadapter. Use that one rather than open a second.
        int adopted = -1;
        for (int w = 0; pan && w < 8 && adopted < 0; ++w) {
            sleep_ms(100);
            pthread_mutex_lock(&g.disc_lock);
            for (int k = 0; k < 16; ++k)
                if (g.slices[k].seen && g.slices[k].in_use && g.slices[k].pan == pan && !g.created[k]) adopted = k;
            pthread_mutex_unlock(&g.disc_lock);
        }
        if (adopted >= 0) {
            g.created[adopted] = true;
            made++;
            atomic_store(&g.want_hz[adopted], llround(f * 1e6));
            tune_slice(adopted, f, NULL);
            flex_api_send(&g.api, "slice set %d mode=DIGU", adopted);
            flex_api_send(&g.api, "slice set %d rxant=%s", adopted, ant);
            snprintf(g.want_ant[adopted], sizeof(g.want_ant[adopted]), "%s", ant);
            no_tx(adopted);
            wspr_slice_settings(adopted, f);
            fprintf(stderr, "[slices] using slice %d that SmartSDR put on panadapter 0x%08X, tuned to %.6f MHz\n",
                    adopted, pan, f);
            continue;
        }
        int rc;
        if (pan)
            rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "slice create pan=0x%08X freq=%.6f mode=DIGU", pan,
                               f);
        else
            rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "slice create freq=%.6f mode=DIGU ant=%s", f,
                               ant);
        if (rc != 0 || code != 0) {
            fprintf(stderr, "[slices] could not open a slice at %.6f MHz (%s0x%08X %s)\n", f, rc ? "no response, " : "",
                    rc ? 0 : code, rc ? "" : msg);
            *last_code = rc ? 0xFFFFFFFFu : code;
            if (pan) {
                flex_api_call(&g.api, &code, msg, sizeof(msg), 2000, "display pan r 0x%08X", pan);
                g.npans--;
            }
            continue;
        }
        const int idx = atoi(msg);
        if (idx < 0 || idx >= 16) continue;
        g.created[idx] = true;
        made++;
        // Band persistence can restore other settings, so set the ones WSPR needs explicitly. rxant also moves the
        // slice's panadapter to that antenna (the radio may ignore ant= on "display pan c").
        atomic_store(&g.want_hz[idx], llround(f * 1e6));
        tune_slice(idx, f, NULL);
        flex_api_send(&g.api, "slice set %d mode=DIGU", idx);
        flex_api_send(&g.api, "slice set %d rxant=%s", idx, ant);
        snprintf(g.want_ant[idx], sizeof(g.want_ant[idx]), "%s", ant);
        no_tx(idx);
        wspr_slice_settings(idx, f);
        if (pan) fprintf(stderr, "[slices] opened slice %d at %.6f MHz on %s, its own panadapter 0x%08X\n", idx, f, ant, pan);
        else fprintf(stderr, "[slices] opened slice %d at %.6f MHz\n", idx, f);
    }
    return made;
}

/// The 2 m APRS slice (0.29.0): FM (DFM, the flat data mode, if the radio has it) on aprs_mhz, on its own antenna
/// (XVTR on the 6700). Returns 1 if it was opened.
static int create_aprs_slice(void) {
    const struct config *c = &g.run_cfg;
    const double f = c->aprs_mhz;
    const char *ant = c->aprs_ant[0] ? c->aprs_ant : "XVTR";
    // Each receiver (SCU) listens on one antenna: 2 m needs one of its own unless a slice already uses that antenna.
    {
        char seen[8][16];
        int ns = 0;
        bool have = false;
        // Opened before the HF slices (0.29.3), so count the antennas the HF bands are going to use.
        for (int k = 0; k < c->nfreqs; ++k) {
            const char *a = config_band_ant(c, k);
            bool dup = false;
            for (int q = 0; q < ns && !dup; ++q) dup = !strcmp(seen[q], a);
            if (!dup && ns < 8) snprintf(seen[ns++], 16, "%s", a);
            have |= !strcmp(a, ant);
        }
        if (!have && ns >= c->scus) {
            fprintf(stderr, "[aprs] not opening the APRS slice on %s: the radio's %d receiver(s) are already on %d other "
                            "antenna(s). Put the HF bands on fewer antennas, or turn APRS off.\n", ant, c->scus, ns);
            const size_t o = strlen(left_out);
            snprintf(left_out + o, sizeof(left_out) - o, "%sAPRS %.3f on %s (no receiver free for another antenna)",
                     o ? ", " : "", f, ant);
            return 0;
        }
    }
    const uint32_t pan = create_pan(f - 0.0015, ant); // create_pan centres 1.5 kHz above the dial (the WSPR window)
    uint32_t code = 0;
    char msg[128] = "";
    const char *modes[2] = {"DFM", "FM"};
    int idx = -1;
    const char *mode = NULL;
    // With no slices open, a new panadapter gets a slice of its own: use it rather than open a second one.
    for (int w = 0; pan && w < 8 && idx < 0; ++w) {
        sleep_ms(100);
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 16; ++k)
            if (g.slices[k].seen && g.slices[k].in_use && g.slices[k].pan == pan && !g.created[k]) idx = k;
        pthread_mutex_unlock(&g.disc_lock);
    }
    if (idx >= 0) {
        tune_slice(idx, f, NULL);
        for (int m = 0; m < 2 && !mode; ++m)
            if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice set %d mode=%s", idx, modes[m]) == 0 && code == 0)
                mode = modes[m];
        if (!mode) mode = "FM";
        fprintf(stderr, "[aprs] using slice %d that the radio put on the 2 m panadapter\n", idx);
    }
    for (int m = 0; m < 2 && idx < 0; ++m) {
        int rc;
        if (pan) rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "slice create pan=0x%08X freq=%.6f mode=%s", pan, f, modes[m]);
        else rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "slice create freq=%.6f mode=%s ant=%s", f, modes[m], ant);
        if (rc == 0 && code == 0) idx = atoi(msg), mode = modes[m];
        else fprintf(stderr, "[aprs] radio refused a %s slice at %.4f MHz (%s0x%08X %s)\n", modes[m], f, rc ? "no response, " : "",
                     rc ? 0 : code, rc ? "" : msg);
    }
    if (idx < 0 || idx >= 16) {
        if (pan) {
            flex_api_call(&g.api, &code, msg, sizeof(msg), 2000, "display pan r 0x%08X", pan);
            g.npans--;
        }
        const size_t o = strlen(left_out);
        snprintf(left_out + o, sizeof(left_out) - o, "%sAPRS %.3f (the radio refused the slice)", o ? ", " : "", f);
        return 0;
    }
    g.created[idx] = true;
    g.aprs_idx = idx;
    atomic_store(&g.want_hz[idx], llround(f * 1e6));
    snprintf(g.want_mode[idx], sizeof(g.want_mode[idx]), "%s", mode);
    flex_api_send(&g.api, "slice set %d rxant=%s", idx, ant);
    snprintf(g.want_ant[idx], sizeof(g.want_ant[idx]), "%s", ant);
    no_tx(idx);
    flex_api_send(&g.api, "slice set %d squelch=0", idx); // squelch would clip the start of packets
    if (g.run_cfg.mute_slices) {
        flex_api_send(&g.api, "slice set %d audio_mute=1", idx);
        g.muted[idx] = true;
    }
    if (pan) flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=0.050000", pan, f);
    fprintf(stderr, "[aprs] opened slice %d at %.4f MHz %s on %s for APRS\n", idx, f, mode, ant);
    return 1;
}

static struct flex_api *iq_ctl; // connection the IQ commands go on (the bound one, or g.api)

/// Receives the DAX IQ on its own UDP socket, apart from the WSPR audio.
static void *iq_udp_main(void *arg) {
    (void) arg;
    uint8_t buf[9000];
    uint64_t total = 0;
    while (atomic_load(&g.running)) {
        atomic_fetch_add(&g.iq_gen, 1);
        const ssize_t len = recv(g.iq_udp_fd, (void *) buf, sizeof(buf), 0);
        if (len <= 0) continue;
        if (total++ == 0 && g.verbose) fprintf(stderr, "[iq] first packet on the IQ port (%zd bytes)\n", len);
        struct vita_packet p;
        if (vita_parse(buf, (size_t) len, &p) != 0) continue;
        struct iq_stream *q = iq_by_stream(p.stream_id);
        if (q) iq_on_packet(q, &p);
        else {
            static uint32_t seen_ids[16];
            static int nseen;
            bool seen = false;
            for (int k = 0; k < nseen && !seen; ++k) seen = seen_ids[k] == p.stream_id;
            if (!seen && nseen < 16) {
                seen_ids[nseen++] = p.stream_id;
                if (g.verbose) fprintf(stderr, "[iq] packets on stream 0x%08X (class 0x%04X, %zd bytes) on the IQ port that OctoSkim "
                                "didn't ask for\n", p.stream_id, p.packet_class, len);
            }
        }
    }
    return NULL;
}

/// Opens a UDP socket on any free port with a big receive buffer. Returns the port, or -1.
static int open_iq_udp(void) {
    g.iq_udp_fd = (int) socket(AF_INET, SOCK_DGRAM, 0);
    if (!sock_valid(g.iq_udp_fd)) return g.iq_udp_fd = -1, -1;
    const int rcvbuf = 8 * 1024 * 1024; // 4 streams at 192 kHz are about 6 MB/s
    setsockopt(g.iq_udp_fd, SOL_SOCKET, SO_RCVBUF, (const void *) &rcvbuf, sizeof(rcvbuf));
    sock_set_rcvtimeo(g.iq_udp_fd, 200);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_ANY), .sin_port = 0};
    if (bind(g.iq_udp_fd, (struct sockaddr *) &a, sizeof(a)) != 0) {
        sock_close(g.iq_udp_fd);
        return g.iq_udp_fd = -1, -1;
    }
    socklen_t al = sizeof(a);
    getsockname(g.iq_udp_fd, (struct sockaddr *) &a, &al);
    return ntohs(a.sin_port);
}

static void iq_api_status(uint32_t from, int ntok, char **tok, void *user) {
    (void) from, (void) ntok, (void) tok, (void) user;
}

/// The radio sends DAX IQ only to a client bound to a station (as SmartSDR's DAX program is), not to the GUI client
/// itself (VE6KDX's 6700, 0.14.2: every command accepted, no IQ). SparkGap's flex_iq.py does the same: a second
/// connection, "client bind client_id=<station>", "client udpport", then the stream. In "follow SmartSDR" mode
/// OctoSkim's own connection is already bound, but a separate one keeps the IQ apart there too.
static struct flex_api *open_iq_connection(void) {
    const char *uuid = g.own_station ? g.run_cfg.gui_client_id : g.gui_uuid;
    if (!uuid[0]) {
        fprintf(stderr, "[iq] no station client id to bind to; IQ commands go on the main connection\n");
        return &g.api;
    }
    memset(&g.iq_api, 0, sizeof(g.iq_api));
    if (flex_api_connect(&g.iq_api, g.run_cfg.host, iq_api_status, NULL) != 0) {
        fprintf(stderr, "[iq] could not open a second connection to the radio; IQ commands go on the main one\n");
        return &g.api;
    }
    g.iq_api_open = true;
    uint32_t code = 0;
    char msg[256] = "";
    int rc = flex_api_call(&g.iq_api, &code, msg, sizeof(msg), 3000, "client program OctoSkim-IQ");
    rc = flex_api_call(&g.iq_api, &code, msg, sizeof(msg), 3000, "client bind client_id=%s", uuid);
    fprintf(stderr, "[iq] second connection (handle 0x%08X): client bind %s -> %s0x%08X %s\n", g.iq_api.handle, uuid,
            rc ? "no response, " : "", rc ? 0 : code, msg);
    // Its own UDP port: the radio refuses a second client on the same IP/port ("Port/IP pair already in use",
    // VE6KDX's 6700, 0.14.3).
    const int port = open_iq_udp();
    if (port < 0) {
        fprintf(stderr, "[iq] could not open a UDP port for IQ\n");
        return &g.iq_api;
    }
    g.iq_udp_started = pthread_create(&g.iq_udp_thr, NULL, iq_udp_main, NULL) == 0;
    rc = flex_api_call(&g.iq_api, &code, msg, sizeof(msg), 3000, "client udpport %d", port);
    if (rc != 0 || code != 0) {
        char reg[64];
        const int n = snprintf(reg, sizeof(reg), "client udp_register handle=0x%08X\n", g.iq_api.handle);
        for (int k = 0; k < 3; ++k) sendto(g.iq_udp_fd, reg, (size_t) n, 0, (struct sockaddr *) &g.radio_addr, sizeof(g.radio_addr));
        fprintf(stderr, "[iq] client udpport %d refused (%s0x%08X %s); sent udp_register from it instead\n", port,
                rc ? "no response, " : "", rc ? 0 : code, msg);
    } else fprintf(stderr, "[iq] IQ comes in on UDP %d\n", port);
    return &g.iq_api;
}

/// Sends a command, logs and returns false if the radio refused it; the refusal is appended to note.
static bool iq_cmd(struct iq_stream *s, char *reply, size_t rlen, const char *fmt, ...) {
    char cmd[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd), fmt, ap);
    va_end(ap);
    uint32_t code = 0;
    char msg[128] = "";
    const int rc = flex_api_call(iq_ctl ? iq_ctl : &g.api, &code, msg, sizeof(msg), 3000, "%s", cmd);
    if (reply) snprintf(reply, rlen, "%s", msg);
    if (rc == 0 && code == 0) {
        if (g.verbose) fprintf(stderr, "[iq %sm] %s -> OK %s\n", s->band, cmd, msg);
        return true;
    }
    fprintf(stderr, "[iq %sm] radio refused \"%s\" (%s0x%08X %s)\n", s->band, cmd, rc ? "no response, " : "",
            rc ? 0 : code, rc ? "" : msg);
    const size_t l = strlen(s->note);
    snprintf(s->note + l, sizeof(s->note) - l, "%s\"%.40s\" refused 0x%08X", l ? "; " : "", cmd, rc ? 0 : code);
    return false;
}

/// One DAX IQ stream per CW band or automatic IQ band, on the panadapter of that band's slice or a new one.
/// IQ panadapters opened ahead of the 2 m APRS slice (0.29.3), indexed like iqp[]; setup_iq takes them over.
/// VE6KDX's 6700, 18-Dec: the APRS slice heard nothing (FM hiss only) whenever an ANT1 panadapter was opened AFTER the
/// XVTR one (the IQ panadapters came last), and decoded every beacon when all the ANT1 panadapters were opened first
/// (3 or 4 HF slices, then APRS). So every panadapter on the HF antennas is opened before the 2 m one.
static uint32_t prepan[IQ_MAX];

static void preopen_iq_pans(void) {
    memset(prepan, 0, sizeof(prepan));
    for (int k = 0; k < niqp && k < IQ_MAX && !session_should_end(); ++k) {
        const struct iq_plan *pl = &iqp[k];
        if (!pl->w && !pl->f8 && !pl->f4) continue; // CW-only streams may ride on a slice's panadapter
        const double f = pl->f8 ? pl->f8mhz : pl->w ? pl->wmhz : pl->f4mhz;
        const uint32_t pan = create_pan(f, pl->ant[0] ? pl->ant : "ANT1");
        if (!pan) break;
        sleep_ms(700);
        pthread_mutex_lock(&g.disc_lock);
        int extra[16], ne = 0;
        for (int q = 0; q < 16; ++q)
            if (g.slices[q].seen && g.slices[q].in_use && g.slices[q].pan == pan && !g.created[q]) extra[ne++] = q;
        pthread_mutex_unlock(&g.disc_lock);
        for (int q = 0; q < ne; ++q) flex_api_send(&g.api, "slice remove %d", extra[q]);
        prepan[k] = pan;
        fprintf(stderr, "[iq %sm] opened panadapter 0x%08X on %s ahead of the 2 m slice\n", pl->band, pan,
                pl->ant[0] ? pl->ant : "ANT1");
    }
}

/// Width and centre of the IQ stream for plan pl (iq_rate = the CW width from Settings).
static void iq_geometry(const struct iq_plan *pl, int iq_rate, bool verbose, int *rate_out, double *half_out, double *centre_out) {
    const char *t = pl->band;
    const double low = iq_band_low(t);
    // What the digital modes need: FT8/FT4 dial .. +3.2 kHz, WSPR's audio window (dial + 0.3 .. 2.7 kHz).
    double lo = 0, hi = 0;
    if (pl->f8) lo = lo ? fmin(lo, pl->f8mhz) : pl->f8mhz, hi = fmax(hi, pl->f8mhz + 0.0032);
    if (pl->f4) lo = lo ? fmin(lo, pl->f4mhz) : pl->f4mhz, hi = fmax(hi, pl->f4mhz + 0.0032);
    if (pl->w) lo = lo ? fmin(lo, pl->wmhz + 0.0003) : pl->wmhz + 0.0003, hi = fmax(hi, pl->wmhz + 0.0027);
    if (pl->ap) lo = lo ? fmin(lo, pl->apmhz + 0.0012) : pl->apmhz + 0.0012, hi = fmax(hi, pl->apmhz + 0.0022);
#ifdef HAVE_CW
    // RTTY skimmer on (0.38.0): the CW stream reaches up over the band's RTTY sub-band too, so it gets wider
    // (192 kHz on 80, 40 and 20 m) instead of losing the bottom of the CW segment.
    double rlo, rhi;
    if (pl->cw && g.run_cfg.rtty && low >= 1.0 && rtty_band_segment(t, &rlo, &rhi)) hi = fmax(hi, rhi);
#endif
    int rate;
    double half, centre;
    if (pl->cw && low < 1.0) {
        // 630 m / 2200 m (0.36.0): the whole band fits in the narrowest stream; centre it on the band, which also
        // keeps the band's WSPR slice (whose panadapter it shares) well inside the edges.
        rate = 24000;
        half = rate * 0.45 / 1e6;
        centre = iq_band_centre(t);
    } else if (pl->cw) {
        // From the band's bottom edge (3 kHz below), where the CW is busiest, at the width set in Settings, or
        // wider if a ticked mode would fall outside.
        rate = iq_rate;
        while (hi > 0 && hi > low - 0.003 + 2 * (rate * 0.45 / 1e6) && rate < 192000) rate *= 2;
        half = rate * 0.45 / 1e6;
        centre = low + half - 0.003;
        if (hi > centre + half) {
            centre = hi - half;
            if (verbose) fprintf(stderr, "[iq %sm] moved up to reach %.4f MHz: CW below %.4f MHz is not covered\n", t, hi, centre - half);
        }
    } else {
        // Only the digital modes: the narrowest stream that holds them (VE6KDX: more headroom for the radio).
        rate = 192000;
        const int rates[] = {24000, 48000, 96000, 192000};
        for (int r = 0; r < 4; ++r)
            if (hi - lo + 0.001 <= 2 * (rates[r] * 0.45 / 1e6)) { rate = rates[r]; break; }
        half = rate * 0.45 / 1e6;
        centre = (lo + hi) / 2;
    }
    *rate_out = rate, *half_out = half, *centre_out = centre;
}

static void setup_iq(void) {
    const struct config *cfg = &g.run_cfg;
    if (!niqp) return;
    iq_ctl = open_iq_connection();
    for (int k = 0; k < niqp && !session_should_end(); ++k) {
        const struct iq_plan *pl = &iqp[k];
        const char *t = pl->band;
        const double low = iq_band_low(t);
        int rate;
        double half, centre;
        iq_geometry(pl, cfg->iq_rate, true, &rate, &half, &centre);
        struct iq_stream *s = low > 0 ? iq_add(t, centre, k + 1, rate) : NULL;
        if (!s) continue;
        s->want_cw = pl->cw;
        s->want8 = pl->f8;
        s->want4 = pl->f4;
        s->want_wspr = pl->w;
        s->want_aprs = pl->ap;
        snprintf(s->ant, sizeof(s->ant), "%s", pl->ant);
        if (!pl->cw)
            fprintf(stderr, "[iq %sm] %d kHz stream centred on %.4f MHz for%s%s%s\n", t, rate / 1000, centre,
                    pl->w ? " WSPR" : "", pl->f8 ? " FT8" : "", pl->f4 ? " FT4" : "");
        uint32_t pan = 0;
        double wspr = 0;
        int wspr_idx = -1;
        const char *pan_mode = "WSPR";
        const int n = atomic_load(&g.nch);
        pthread_mutex_lock(&g.disc_lock);
        for (int i = 0; i < n && !pan && pl->cw && !pl->w && !pl->f8 && !pl->f4; ++i) {
            const int idx = g.ch[i].slice_idx;
            const int64_t w = idx >= 0 ? atomic_load(&g.want_hz[idx]) : 0;
            const double f = (double) (w > 0 ? w : atomic_load(&g.ch[i].dial_hz)) / 1e6 + 0.0015;
            if (idx >= 0 && f > low - 0.01 && f < low + 2 * half + 0.05 && g.slices[idx].pan &&
                (!g.want_ant[idx][0] || !strcmp(g.want_ant[idx], s->ant))) // same antenna (side by side: 0.37.0)
                pan = g.slices[idx].pan, wspr = f, wspr_idx = idx,
                pan_mode = g.ch[i].ftx_mode == 8 ? "FT8" : g.ch[i].ftx_mode == 4 ? "FT4" : "WSPR";
        }
        pthread_mutex_unlock(&g.disc_lock);
        // Keep the WSPR slice at least 8 kHz inside the panadapter's edge: on VE6KDX's 6700 a 10 m slice 7 kHz from
        // the edge was moved by the radio from 28.1246 to 28.0834 MHz (0.14.6).
        const double edge = rate / 2e6;
        if (pan && wspr > centre + edge - 0.008) {
            centre = wspr - edge + 0.008;
            fprintf(stderr, "[iq %sm] keeping the WSPR window inside %.0f kHz: covering %.3f to %.3f MHz\n", s->band,
                    rate / 1000.0, centre - half, centre + half);
        }
        s->centre_mhz = centre;
        if (pan) fprintf(stderr, "[iq %sm] using the %s slice's panadapter 0x%08X\n", s->band, pan_mode, pan);
        else {
            if (k < IQ_MAX && prepan[k]) pan = prepan[k], prepan[k] = 0;
            else pan = create_pan(centre - 0.0015, s->ant[0] ? s->ant : "ANT1");
            if (!pan) {
                snprintf(s->note, sizeof(s->note),
                         "No panadapter free for %sm (the %s has %d: one per slice and one per IQ stream, including SmartSDR's). Tick fewer bands.",
                         s->band, cfg->radio_model[0] ? cfg->radio_model : "radio", cfg->max_slices);
                continue;
            }
            // If the radio put a slice on the new panadapter, close it: this band is IQ only.
            sleep_ms(700);
            pthread_mutex_lock(&g.disc_lock);
            int extra[16], ne = 0;
            for (int k = 0; k < 16; ++k)
                if (g.slices[k].seen && g.slices[k].in_use && g.slices[k].pan == pan && !g.created[k]) extra[ne++] = k;
            pthread_mutex_unlock(&g.disc_lock);
            for (int k = 0; k < ne; ++k) {
                flex_api_send(&g.api, "slice remove %d", extra[k]);
                if (g.verbose) fprintf(stderr, "[iq %sm] closed slice %d that the radio added to the IQ panadapter\n", s->band, extra[k]);
            }
            fprintf(stderr, "[iq %sm] opened panadapter 0x%08X for IQ only\n", s->band, pan);
            iq_pans_note(pan);
        }
        s->pan = pan;
        flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", pan, centre, rate / 1e6);
        if (wspr_idx >= 0) {
            // If the radio moved the WSPR slice when the panadapter moved, put it back.
            sleep_ms(300);
            flex_api_send(&g.api, "slice tune %d %.6f", wspr_idx, wspr - 0.0015);
        }
        // Order matters (SparkGap's flex_iq.py, which runs on a 6700): create the stream first, then bind the IQ
        // channel to the panadapter, then set the rate. Binding first is accepted but no IQ ever comes (VE6KDX's 6700,
        // 0.14.0/0.14.1, 2026-12-12).
        char reply[128] = "";
        if (!iq_cmd(s, reply, sizeof(reply), "stream create type=dax_iq daxiq_channel=%d", s->channel)) {
            const size_t l = strlen(s->note);
            snprintf(s->note + l, sizeof(s->note) - l, "%sThe radio would not start IQ channel %d.", l ? " " : "",
                     s->channel);
            continue;
        }
        s->stream_id = (uint32_t) strtoul(reply, NULL, 16);
        if (!s->stream_id) {
            snprintf(s->note, sizeof(s->note), "Unexpected reply to stream create: \"%.60s\"", reply);
            continue;
        }
        if (!iq_cmd(s, NULL, 0, "display pan set 0x%08X daxiq_channel=%d", pan, s->channel)) {
            // The bound connection may not be allowed to change the station's panadapter; try as the station.
            struct flex_api *was = iq_ctl;
            iq_ctl = &g.api;
            const bool ok = iq_cmd(s, NULL, 0, "display pan set 0x%08X daxiq_channel=%d", pan, s->channel);
            iq_ctl = was;
            if (!ok) continue;
        }
        iq_cmd(s, NULL, 0, "stream set 0x%08X daxiq_rate=%d", s->stream_id, rate);
        fprintf(stderr, "[iq %sm] IQ channel %d, stream 0x%08X, centre %.3f MHz, %d Hz\n", s->band, s->channel,
                s->stream_id, centre, rate);
    }
    for (int k = 0; k < IQ_MAX; ++k) // opened ahead but not used (stream refused): give them back
        if (prepan[k]) {
            uint32_t code = 0;
            char msg[64];
            flex_api_call(&g.api, &code, msg, sizeof(msg), 2000, "display pan r 0x%08X", prepan[k]);
            g.npans--;
            prepan[k] = 0;
        }
}

static void teardown(void) {
    for (int i = 0; i < iq_count(); ++i)
        if (iq_get(i)->stream_id) {
            uint32_t code;
            char msg[64];
            flex_api_call(iq_ctl ? iq_ctl : &g.api, &code, msg, sizeof(msg), 1000, "stream remove 0x%08X", iq_get(i)->stream_id);
        }
    const int nch = atomic_load(&g.nch);
    for (int i = 0; i < nch; ++i)
        if (g.ch[i].stream_id) {
            uint32_t code;
            char msg[64];
            flex_api_call(&g.api, &code, msg, sizeof(msg), 1000, "stream remove 0x%08X", g.ch[i].stream_id);
        }
    // On Stop or exit (not on a settings restart), "close all but slice A": also close the station's other slices.
    const bool final = atomic_load(&g.quit) || !atomic_load(&g.want_run);
    const char *keep = (final && g.run_cfg.manage_slices && !g.run_cfg.standalone && !g.own_station) ? g.run_cfg.keep_slice : "";
    bool remove[16] = {false};
    uint32_t keep_pans[16];
    int nkp = 0;
    uint32_t other_pans[16];
    int nother = 0;
    pthread_mutex_lock(&g.disc_lock);
    for (int idx = 0; idx < 16; ++idx) {
        const struct slice_info *si = &g.slices[idx];
        const bool live = si->seen && si->in_use;
        if (keep[0] && live && si->letter && strchr(keep, si->letter) && !g.created[idx]) {
            if (si->pan) keep_pans[nkp++] = si->pan;
            if (g.muted[idx]) flex_api_send(&g.api, "slice set %d audio_mute=0", idx); // the operator's slice again
            continue;
        }
        if (g.created[idx]) remove[idx] = true;
        else if (keep[0] && live && si->client_handle == g.gui_handle) {
            remove[idx] = true;
            if (si->pan) other_pans[nother++] = si->pan;
        }
    }
    pthread_mutex_unlock(&g.disc_lock);
    for (int idx = 0; idx < 16; ++idx)
        if (remove[idx]) {
            uint32_t code;
            char msg[64];
            flex_api_call(&g.api, &code, msg, sizeof(msg), 1000, "slice remove %d", idx);
            fprintf(stderr, "[slices] closed slice %d\n", idx);
        }
    // Close the panadapters we opened, and (on Stop/exit) the ones left empty by closing the station's slices,
    // but never the one that the kept slice sits on.
    uint32_t pans[32];
    int np = 0;
    for (int i = 0; i < g.npans; ++i) pans[np++] = g.pans[i];
    for (int i = 0; i < nother; ++i) pans[np++] = other_pans[i];
    for (int i = 0; i < np; ++i) {
        bool dup = false;
        for (int q = 0; q < nkp && !dup; ++q) dup = pans[i] == keep_pans[q];
        for (int k = 0; k < i && !dup; ++k) dup = pans[k] == pans[i];
        if (dup) continue;
        uint32_t code = 0;
        char msg[64];
        flex_api_call(&g.api, &code, msg, sizeof(msg), 1000, "display pan r 0x%08X", pans[i]);
        if (code == 0) fprintf(stderr, "[pans] closed panadapter 0x%08X\n", pans[i]);
    }
    g.npans = 0;
    iq_pans_forget(); // closed cleanly: nothing left over for the next start to clean up (0.28.2)
    if (final) restore_profile();
}

/// Tunes one of OctoSkim's slices and checks the radio's answer. Unlocks it first: a slice locked in SmartSDR (or
/// restored locked by the radio's band memory) ignores tune commands. VE6KDX's 10 m slice stayed at 28.0755 MHz
/// (13-Dec) after OctoSkim tuned it to 28.074.
static void tune_slice(int idx, double mhz, const char *why) {
    flex_api_send(&g.api, "slice unlock %d", idx);
    uint32_t code = 0;
    char msg[96] = "";
    const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice tune %d %.6f", idx, mhz);
    if (rc != 0 || code != 0)
        fprintf(stderr, "[slice %c] radio refused to tune it to %.6f MHz%s%s (%s0x%08X %s)\n", (char) ('A' + idx), mhz,
                why ? " " : "", why ? why : "", rc ? "no response, " : "", rc ? 0 : code, rc ? "" : msg);
}

/// Puts OctoSkim's own slices back on their frequency and in DIGU when the radio reports otherwise. 15 s apart for the
/// first two tries, then at most once a minute per slice, and only 5 times per session, so OctoSkim never fights someone who moves the slice on purpose.
static void fix_moved_slices(void) {
    const int64_t now = (int64_t) time(NULL);
    for (int idx = 0; idx < 16; ++idx) {
        const int64_t want = atomic_load(&g.want_hz[idx]);
        if (want <= 0) continue;
        if (atomic_exchange(&g.fix_dsp[idx], false) && g.ndspfix[idx] < 4) { // AGC / a noise tool not as Settings asks
            char was[160];
            snprintf(was, sizeof(was), "%s", g.slice_dsp[idx]);
            if (slice_dsp_settings(idx) && g.ndspfix[idx]++ > 0) // the first time is the start-up setting itself
                fprintf(stderr, "[slice %c] set AGC / noise tools again as Settings asks (radio had %s)\n", (char) ('A' + idx), was);
        }
        // Checked from the slice's last status even without a new one: a radio that ignores a tune sends none.
        if (now - g.fixed_at[idx] < (g.nfixes[idx] < 2 ? 15 : 60)) continue;
        pthread_mutex_lock(&g.disc_lock);
        const char L = g.slices[idx].letter ? g.slices[idx].letter : (char) ('A' + idx);
        const int64_t have = g.slices[idx].dial_hz;
        char mode[16], ant[16];
        snprintf(mode, sizeof(mode), "%s", g.slices[idx].mode);
        snprintf(ant, sizeof(ant), "%s", g.slices[idx].rxant);
        pthread_mutex_unlock(&g.disc_lock);
        const char *wm = g.want_mode[idx][0] ? g.want_mode[idx] : "DIGU";
        const bool bad_f = llabs(have - want) > 5, bad_m = mode[0] && strcmp(mode, wm) != 0;
        // Band memory can restore another antenna (VE6KDX 13-Dec: 630 m set to ANT1 came up on RX_A).
        const bool bad_a = g.want_ant[idx][0] && ant[0] && strcmp(ant, g.want_ant[idx]) != 0;
        atomic_store(&g.fix_freq[idx], false);
        atomic_store(&g.fix_mode[idx], false);
        if (!bad_f && !bad_m && !bad_a) continue;
        if (g.nfixes[idx] >= 5) {
            if (g.nfixes[idx]++ == 5)
                fprintf(stderr, "[slice %c] the radio keeps moving this slice (now %.6f MHz %s); OctoSkim stops putting it "
                        "back. Spots use the frequency the radio reports.\n", L, have / 1e6, mode);
            continue;
        }
        g.nfixes[idx]++;
        g.fixed_at[idx] = now;
        if (bad_m) flex_api_send(&g.api, "slice set %d mode=%s", idx, wm);
        if (bad_a) {
            flex_api_send(&g.api, "slice set %d rxant=%s", idx, g.want_ant[idx]);
            fprintf(stderr, "[slice %c] antenna put back to %s (radio had %s)\n", L, g.want_ant[idx], ant);
        }
        if (bad_f) tune_slice(idx, want / 1e6, "(putting it back)");
        if (bad_f || bad_m)
            fprintf(stderr, "[slice %c] put back to %.6f MHz %s (radio had %.6f MHz %s)\n", L, want / 1e6, wm, have / 1e6,
                    mode[0] ? mode : "?");
    }
}

/// Preamp (rfgain) per antenna from Settings, on OctoSkim's own panadapters (0.28.1). The radio sets the gain per
/// receiver (SCU), so every pan on that antenna shares it. Checked every few seconds; 3 tries per pan per session.
/// IQ-only panadapters are opened with "display pan c ... ant=", but the radio can ignore ant= and open the pan on the
/// antenna it last used for that band (band persistence). Then the stream silently listens to the wrong input: on
/// VE6KDX's 6700 80 m and 160 m heard nothing for a night (24-Dec). Compare with what the radio reports for each
/// pan and move it; 3 tries per stream per session, each logged.
static void fix_iq_pan_ant(void) {
    static uint32_t tried_pan[8];
    static int tries[8];
    for (int k = 0; k < iq_count() && k < 8; ++k) {
        struct iq_stream *s = iq_get(k);
        if (!s || !s->pan || !s->ant[0]) continue;
        if (tried_pan[k] != s->pan) tried_pan[k] = s->pan, tries[k] = 0;
        char have[12] = "";
        pthread_mutex_lock(&g.disc_lock);
        for (int i = 0; i < 32; ++i)
            if (g.radio_pans[i].alive && g.radio_pans[i].id == s->pan) snprintf(have, sizeof(have), "%s", g.radio_pans[i].ant);
        pthread_mutex_unlock(&g.disc_lock);
        snprintf(s->ant_radio, sizeof(s->ant_radio), "%s", have);
        if (!have[0] || !strcmp(have, s->ant) || tries[k] >= 3) continue;
        ++tries[k];
        fprintf(stderr, "[iq %sm] the radio has the panadapter on %s, not %s: moving it\n", s->band, have, s->ant);
        flex_api_send(&g.api, "display pan set 0x%08X rxant=%s", s->pan, s->ant);
    }
}

static void fix_pan_gain(void) {
    const uint32_t mine[3] = {g.api.handle, g.iq_api_open ? g.iq_api.handle : 0, g.gui_handle};
    if (!g.rfg_step) { // ask the radio once for its preamp range (the 6700 goes to +40 dB), for the Settings choices
        uint32_t pid = 0;
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 32 && !pid; ++k)
            if (g.radio_pans[k].alive && g.radio_pans[k].handle &&
                (g.radio_pans[k].handle == mine[0] || g.radio_pans[k].handle == mine[1] || g.radio_pans[k].handle == mine[2]))
                pid = g.radio_pans[k].id;
        pthread_mutex_unlock(&g.disc_lock);
        if (pid) {
            uint32_t code = 0;
            char msg[128] = "";
            int lo, hi, st;
            if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "display pan rfgain_info 0x%08X", pid) == 0 && !code &&
                sscanf(msg, "%d,%d,%d", &lo, &hi, &st) == 3 && st > 0 && hi > lo) {
                g.rfg_lo = lo, g.rfg_hi = hi, g.rfg_step = st;
                fprintf(stderr, "[radio] preamp range %+d to %+d dB in %d dB steps\n", lo, hi, st);
            } else g.rfg_step = -1; // not offered: the page uses its own list
        }
    }
    const char *want_list = g.run_cfg.rfgain;
    if (!want_list[0]) return;
    const int64_t now = (int64_t) time(NULL);
    pthread_mutex_lock(&g.disc_lock);
    for (int k = 0; k < 32; ++k) {
        __typeof__(g.radio_pans[0]) *p = &g.radio_pans[k];
        if (!p->alive || !p->ant[0] || !p->has_rfgain || !p->handle) continue;
        if (p->handle != mine[0] && p->handle != mine[1] && p->handle != mine[2]) continue;
        // Find "ANT:dB" for this pan's antenna.
        char key[16];
        snprintf(key, sizeof(key), "%s:", p->ant);
        const char *at = strstr(want_list, key);
        while (at && at != want_list && at[-1] != ',') at = strstr(at + 1, key);
        if (!at) continue;
        const int want = atoi(at + strlen(key));
        if (p->rfgain == want || p->gain_tries >= 3 || now - p->gain_at < 20) continue;
        p->gain_tries++;
        p->gain_at = now;
        const uint32_t id = p->id;
        const int had = p->rfgain;
        char ant[12];
        snprintf(ant, sizeof(ant), "%s", p->ant);
        pthread_mutex_unlock(&g.disc_lock);
        uint32_t code = 0;
        char msg[128] = "";
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "display pan set 0x%08X rfgain=%d", id, want);
        if (rc) fprintf(stderr, "[pan 0x%08X] %s preamp %+d -> %+d dB: no answer\n", id, ant, had, want);
        else if (code) fprintf(stderr, "[pan 0x%08X] %s preamp %+d -> %+d dB refused (0x%08X %s)\n", id, ant, had, want, code, msg);
        else fprintf(stderr, "[pan 0x%08X] %s preamp %+d -> %+d dB\n", id, ant, had, want);
        pthread_mutex_lock(&g.disc_lock);
    }
    pthread_mutex_unlock(&g.disc_lock);
}

/// Settings changed that the running session makes in place (0.35.0), the way SmartSDR changes one slice without
/// touching the others: a band's antenna (slice set rxant), the slices' AGC, noise tools, WNB, mute and filter, the
/// preamp (fix_pan_gain) and the panadapter zoom. Returns false if it can't (the caller then sets up again): an
/// antenna change on a band skimmed from an IQ stream, or more antennas than the radio has receivers.
static bool apply_live(const struct config *nw, const struct config *old) {
    // 1. Antennas. Each of OctoSkim's own HF slices takes the antenna its band now has.
    char want[16][8];
    int nslice = 0;
    // The slices the new settings want (IQ bands taken out). A band can be on two slices with two antennas (side by
    // side, 0.37.0): each slice takes the first unused entry at its frequency, its own antenna's first.
    struct config sl = *nw;
    struct iq_plan tmp_iq[IQ_MAX];
    int ntmp = 0;
    double tmp_ap = 0;
    plan_receivers(&sl, tmp_iq, &ntmp, &tmp_ap);
    bool used_e[MAX_FREQS] = {false};
    pthread_mutex_lock(&g.disc_lock);
    for (int pass = 0; pass < 2; ++pass)
        for (int idx = 0; idx < 16; ++idx) {
            if (pass == 0) want[idx][0] = 0;
            if (!g.created[idx] || idx == g.aprs_idx || want[idx][0]) continue;
            const double f = (double) atomic_load(&g.want_hz[idx]) / 1e6;
            for (int i = 0; i < sl.nfreqs && !want[idx][0]; ++i)
                if (!used_e[i] && fabs(sl.freqs[i] - f) < 1e-6 && (pass == 1 || !strcmp(config_band_ant(&sl, i), g.want_ant[idx])))
                    snprintf(want[idx], 8, "%s", config_band_ant(&sl, i)), used_e[i] = true;
        }
    for (int idx = 0; idx < 16; ++idx) nslice += want[idx][0] != 0;
    pthread_mutex_unlock(&g.disc_lock);
    // A band not on one of those slices (an IQ stream, or left out) whose antenna changed needs a new setup.
    for (int i = 0; i < nw->nfreqs; ++i) {
        if (!strcmp(config_band_ant(nw, i), config_band_ant(old, i))) continue;
        bool on_slice = false;
        for (int idx = 0; idx < 16 && !on_slice; ++idx)
            on_slice = want[idx][0] && llabs(atomic_load(&g.want_hz[idx]) - llround(nw->freqs[i] * 1e6)) < 2;
        if (!on_slice) {
            fprintf(stderr, "[live] %.6f MHz changed antenna but is not on a slice of its own: setting up again\n", nw->freqs[i]);
            return false;
        }
    }
    // Every receiver listens on one antenna: count the antennas the slices, IQ streams and 2 m slice will use.
    char used[8][8];
    int nu = 0;
    for (int idx = 0; idx < 16; ++idx) {
        const char *a = want[idx][0] ? want[idx] : (idx == g.aprs_idx && g.created[idx]) ? g.want_ant[idx] : "";
        bool dup = !a[0];
        for (int q = 0; q < nu && !dup; ++q) dup = !strcmp(used[q], a);
        if (!dup && nu < 8) snprintf(used[nu++], 8, "%s", a);
    }
    for (int k = 0; k < iq_count(); ++k) {
        const char *a = iq_get(k)->ant;
        bool dup = !a[0];
        for (int q = 0; q < nu && !dup; ++q) dup = !strcmp(used[q], a);
        if (!dup && nu < 8) snprintf(used[nu++], 8, "%s", a);
    }
    if (g.run_cfg.scus > 0 && nu > g.run_cfg.scus) {
        fprintf(stderr, "[live] %d antennas for %d receiver(s): setting up again\n", nu, g.run_cfg.scus);
        return false;
    }
    // 2. The slice settings, in the session's copy.
    struct config *rc = &g.run_cfg;
    const bool was_muted = rc->mute_slices;
    snprintf(rc->slice_agc, sizeof(rc->slice_agc), "%s", nw->slice_agc);
    snprintf(rc->rfgain, sizeof(rc->rfgain), "%s", nw->rfgain);
    rc->dsp_off = nw->dsp_off, rc->wnb = nw->wnb, rc->mute_slices = nw->mute_slices;
    rc->narrow_filter = nw->narrow_filter, rc->pan_zoom_khz = nw->pan_zoom_khz;
    for (int idx = 0; idx < 16; ++idx) {
        if (!want[idx][0]) continue;
        if (strcmp(want[idx], g.want_ant[idx]) != 0) {
            fprintf(stderr, "[live] slice %d: antenna %s -> %s\n", idx, g.want_ant[idx], want[idx]);
            snprintf(g.want_ant[idx], sizeof(g.want_ant[idx]), "%s", want[idx]);
            flex_api_send(&g.api, "slice set %d rxant=%s", idx, want[idx]);
        }
        if (was_muted && !rc->mute_slices) flex_api_send(&g.api, "slice set %d audio_mute=0", idx), g.muted[idx] = false;
        if (!rc->narrow_filter && old->narrow_filter) flex_api_send(&g.api, "filt %d 100 3100", idx);
        wspr_slice_settings(idx, (double) atomic_load(&g.want_hz[idx]) / 1e6);
    }
    if (rc->pan_zoom_khz > 0)
        for (int i = 0; i < atomic_load(&g.nch); ++i) {
            const int idx = g.ch[i].slice_idx;
            if (idx < 0 || g.ch[i].aprs) continue;
            pthread_mutex_lock(&g.disc_lock);
            const uint32_t pan = g.slices[idx].pan;
            pthread_mutex_unlock(&g.disc_lock);
            const int64_t dial = atomic_load(&g.want_hz[idx]);
            if (pan && dial > 0)
                flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", pan, (double) dial / 1e6 + 0.0015,
                              zoom_bw_mhz(rc->pan_zoom_khz));
        }
    fix_pan_gain();
    fprintf(stderr, "[live] settings applied without restarting (%d slice%s)\n", nslice, nslice == 1 ? "" : "s");
    return true;
}


// ---------- band sets taking turns (0.37.0) ----------
// A time slot can alternate between two band sets every few minutes. At each turn the receivers whose band stays
// are not touched at all; the others are retuned where they are (slice tune, panadapter centre, rxant, IQ rate),
// the way SmartSDR moves a slice to another band, and only their decoders start again. Nothing is closed or opened
// on the radio, so the radio (and SmartSDR's audio) sees no more than a few VFO moves. A turn the receivers can't make
// that way (another number of slices or IQ streams, a third antenna, APRS changes) sets up again instead.

/// Waits until the loop counter `gen` has moved on twice (the thread finished whatever it was doing), or ~1 s.
static void wait_gen(_Atomic uint64_t *gen) {
    const uint64_t g0 = atomic_load(gen);
    for (int i = 0; i < 100 && atomic_load(gen) < g0 + 2 && atomic_load(&g.running); ++i) sleep_ms(10);
}

/// Stops the threads using channel c: the audio and assembler threads skip it, and any decode of it finishes.
static void channel_pause(struct channel *c) {
    atomic_store(&c->paused, true);
    if (c->slice_idx >= 0) wait_gen(&g.udp_gen); // slice audio comes in on the DAX thread,
    else wait_gen(&g.iq_gen);                     // WSPR from IQ on the IQ thread
    wait_gen(&g.asm_gen);
    pthread_mutex_lock(&g.job_lock);
    // A WSPR slot that is decoding carries on with its own buffer (channel_free_job); an FT8/FT4 decode takes a moment,
    // so wait for it, and give a slot that is still queued a few seconds to be picked up (0.37.0: turns retune just
    // after the even minute, while the last slot's decodes are running).
    for (int i = 0; i < 1000 && ((c->job_busy && (c->ftx_mode || c->job_orphan)) || (c->job_ready && i < 150) ||
                                 c->lf[0].busy || c->lf[1].busy); ++i) {
        pthread_mutex_unlock(&g.job_lock);
        sleep_ms(20);
        pthread_mutex_lock(&g.job_lock);
    }
    if (c->job_ready) fprintf(stderr, "[%s] last slot dropped: no decoder was free before the turn\n", chan_name(c));
    c->job_ready = false;
    c->lf[0].ready = c->lf[1].ready = false;
    pthread_mutex_unlock(&g.job_lock);
    for (const struct audio_block *b; (b = rb_consumer_peek(&c->rb)) != NULL;) rb_consumer_release(&c->rb);
}

/// Frees a paused channel's job buffer, or leaves it to the WSPR decode still using it (it frees it when done).
static void channel_free_job(struct channel *c) {
    pthread_mutex_lock(&g.job_lock);
    if (c->job_busy && !c->job_orphan) c->job_orphan = c->job_buf;
    else free(c->job_buf);
    c->job_buf = NULL;
    pthread_mutex_unlock(&g.job_lock);
}

/// Sets up a paused slice channel's decoding for its new dial (the DAX stream itself carries on). Returns false if out
/// of memory.
static bool channel_retune_slice(struct channel *c, int64_t dial) {
    slot_assembler_free(&c->sa);
    lf_free(c);
#ifdef HAVE_CW
    ftx_audio_stop(c->ftxa);
    c->ftxa = NULL;
#endif
    channel_free_job(c);
    char fband[8] = "";
    c->ftx_mode = 0;
    c->ftx_bandname[0] = 0;
#ifdef HAVE_CW
    c->ftx_mode = ftx_mode_for_dial(dial / 1e6, fband, sizeof(fband));
#endif
    const int period = c->ftx_mode ? 15 : 120;
    c->first_full_slot = ((int64_t) time(NULL) / period + 1) * period;
    atomic_store(&c->dial_hz, dial);
    atomic_store(&c->dial_changed_at, (int64_t) time(NULL));
    if (slot_assembler_init(&c->sa, c->ftx_mode == 8 ? MODE_FT8 : c->ftx_mode == 4 ? MODE_FT4 : MODE_WSPR, 0.0,
                            on_slot_complete, c) != 0 ||
        !(c->job_buf = calloc(c->sa.capture_n, sizeof(float))) || (!c->ftx_mode && !lf_setup(c, dial)))
        return false;
#ifdef HAVE_CW
    if (c->ftx_mode) {
        c->ftxa = ftx_audio_start(fband, c->ftx_mode, on_ftx_decode, NULL);
        snprintf(c->ftx_bandname, sizeof(c->ftx_bandname), "%s", fband);
    }
#endif
    const int n = (int) (c - g.ch);
    state_slice_update(n, c->letter, c->dax_ch, dial);
    state_slice_mode(n, c->ftx_mode == 8 ? "FT8" : c->ftx_mode == 4 ? "FT4" : "WSPR");
    return true;
}

/// A WSPR-from-IQ channel for stream k (letter '1'+k), added while the session runs. Returns it, or NULL.
static struct channel *channel_add_iq_wspr(int k, double wmhz) {
    const int n = atomic_load(&g.nch);
    if (n >= MAX_CHANNELS) return NULL;
    struct channel *c = &g.ch[n];
    memset(c, 0, sizeof(*c));
    atomic_init(&c->paused, true);
    c->letter = (char) ('1' + k);
    c->slice_idx = -1;
    c->iq_idx = k;
    atomic_init(&c->dial_hz, llround(wmhz * 1e6));
    atomic_init(&c->dial_changed_at, 0);
    atomic_init(&c->pk_last_min, -1);
    atomic_init(&c->lost_last_min, -1);
    c->first_full_slot = ((int64_t) time(NULL) / 120 + 1) * 120;
    if (rb_init(&c->rb, RING_BLOCKS) != 0 || slot_assembler_init(&c->sa, MODE_WSPR, 0.0, on_slot_complete, c) != 0 ||
        !(c->job_buf = calloc(c->sa.capture_n, sizeof(float))))
        return NULL;
    atomic_store(&g.nch, n + 1); // the threads see it from now on (paused until it is set up)
    return c;
}

static bool same_mhz(double a, double b) { return fabs(a - b) < 2e-6; }

/// What a slice receiver decodes, so a turn prefers to move a slice to a band it decodes the same way.
static int slice_kind(double mhz) {
#ifdef HAVE_CW
    return mhz < 0.5 ? 100 : ftx_mode_for_dial(mhz, NULL, 0);
#else
    return mhz < 0.5 ? 100 : 0;
#endif
}

/// Makes the turn to band set nw_in (effective settings) in place. Returns false if it can't (the caller sets up again).
/// Which receiver (SCU) each antenna gets on a 2-SCU radio, as the radio does it: RX_A on A, RX_B on B, the others on
/// whichever is free, in order. scu[i] = 'A', 'B' or 0.
static void scu_assign(char used[][8], int n, char *scu) {
    bool a = false, b = false;
    for (int i = 0; i < n; ++i) {
        scu[i] = 0;
        if (!strcmp(used[i], "RX_A")) scu[i] = 'A', a = true;
        if (!strcmp(used[i], "RX_B")) scu[i] = 'B', b = true;
    }
    for (int i = 0; i < n; ++i)
        if (!scu[i]) {
            if (!a) scu[i] = 'A', a = true;
            else if (!b) scu[i] = 'B', b = true;
        }
}

static bool swap_in_place(const struct config *nw_in) {
    const double t_start = now_s();
    struct config nw = *nw_in;
    struct iq_plan np[IQ_MAX];
    int nnp = 0;
    double ap_mhz = 0;
    plan_receivers(&nw, np, &nnp, &ap_mhz);
    const struct config *rc = &g.run_cfg;
    if (nw.aprs != rc->aprs || !same_mhz(nw.aprs_mhz, rc->aprs_mhz) || !same_mhz(nw.aprs_hf, rc->aprs_hf) ||
        (ap_mhz > 0) != (aprs_hf_slice_mhz > 0) || nw.manage_slices != rc->manage_slices) {
        fprintf(stderr, "[turn] APRS or the radio mode differ between the band sets: setting up again\n");
        return false;
    }
    // The slices OctoSkim has now (not the 2 m slice), in the order of the channels.
    int old_idx[16], nold = 0;
    for (int i = 0; i < atomic_load(&g.nch); ++i)
        if (g.ch[i].slice_idx >= 0 && g.ch[i].aprs != 1) old_idx[nold++] = g.ch[i].slice_idx;
    if (nold != nw.nfreqs) {
        fprintf(stderr, "[turn] %d slice(s) now, %d in the next band set: setting up again\n", nold, nw.nfreqs);
        return false;
    }
    int nold_iq = iq_count();
    for (int k = 0; k < nold_iq; ++k)
        if (!iq_get(k)->stream_id) {
            fprintf(stderr, "[turn] IQ stream %d isn't running: setting up again\n", k + 1);
            return false;
        }
    if (nold_iq != nnp) {
        fprintf(stderr, "[turn] %d IQ stream(s) now, %d in the next band set: setting up again\n", nold_iq, nnp);
        return false;
    }
    // Slices: the ones already on a wanted band and antenna stay; the others take the remaining bands, preferring one
    // that decodes the same way and is on the same antenna.
    int slice_to[16]; // new band index for old slice i, -1 = not yet
    bool band_taken[MAX_FREQS] = {false};
    for (int i = 0; i < nold; ++i) {
        slice_to[i] = -1;
        const int idx = old_idx[i];
        for (int j = 0; j < nw.nfreqs && slice_to[i] < 0; ++j)
            if (!band_taken[j] && same_mhz(atomic_load(&g.want_hz[idx]) / 1e6, nw.freqs[j]) &&
                !strcmp(g.want_ant[idx], config_band_ant(&nw, j)))
                slice_to[i] = j, band_taken[j] = true;
    }
    for (int pass = 0; pass < 3; ++pass)
        for (int i = 0; i < nold; ++i) {
            if (slice_to[i] >= 0) continue;
            const int idx = old_idx[i];
            const int kind = slice_kind(atomic_load(&g.want_hz[idx]) / 1e6);
            for (int j = 0; j < nw.nfreqs && slice_to[i] < 0; ++j) {
                if (band_taken[j]) continue;
                const bool k_ok = slice_kind(nw.freqs[j]) == kind, a_ok = !strcmp(g.want_ant[idx], config_band_ant(&nw, j));
                if ((pass == 0 && k_ok && a_ok) || (pass == 1 && (k_ok || a_ok)) || pass == 2) slice_to[i] = j, band_taken[j] = true;
            }
        }
    // IQ streams: the same, by band, antenna and modes.
    int iq_to[IQ_MAX];
    bool plan_taken[IQ_MAX] = {false};
    for (int k = 0; k < nold_iq; ++k) {
        iq_to[k] = -1;
        const struct iq_plan *o = &iqp[k];
        for (int j = 0; j < nnp && iq_to[k] < 0; ++j) {
            const struct iq_plan *q = &np[j];
            if (!plan_taken[j] && !strcmp(o->band, q->band) && !strcmp(o->ant, q->ant) && o->cw == q->cw && o->w == q->w &&
                o->f8 == q->f8 && o->f4 == q->f4 && o->ap == q->ap && same_mhz(o->wmhz, q->wmhz) &&
                same_mhz(o->f8mhz, q->f8mhz) && same_mhz(o->f4mhz, q->f4mhz) && same_mhz(o->apmhz, q->apmhz))
                iq_to[k] = j, plan_taken[j] = true;
        }
    }
    for (int pass = 0; pass < 2; ++pass)
        for (int k = 0; k < nold_iq; ++k) {
            if (iq_to[k] >= 0) continue;
            for (int j = 0; j < nnp && iq_to[k] < 0; ++j)
                if (!plan_taken[j] && (pass == 1 || !strcmp(iqp[k].ant, np[j].ant))) iq_to[k] = j, plan_taken[j] = true;
        }
    // What can't move in place: HF APRS moving between streams, or a stream sharing a slice's panadapter that changes.
    for (int k = 0; k < nold_iq; ++k) {
        const struct iq_plan *o = &iqp[k], *q = &np[iq_to[k]];
        const bool changes = memcmp(o, q, sizeof(*o)) != 0;
        if (changes && (o->ap || q->ap)) {
            fprintf(stderr, "[turn] HF APRS moves to another IQ stream: setting up again\n");
            return false;
        }
        if (!changes) continue;
        const uint32_t pan = iq_get(k)->pan;
        pthread_mutex_lock(&g.disc_lock);
        bool shared = false;
        for (int i = 0; i < nold; ++i) shared |= g.slices[old_idx[i]].pan == pan;
        pthread_mutex_unlock(&g.disc_lock);
        if (shared) {
            fprintf(stderr, "[turn] the %sm IQ stream shares a slice's panadapter: setting up again\n", o->band);
            return false;
        }
    }
    for (int i = 0; i < nold; ++i) {
        const int idx = old_idx[i];
        const bool changes = !same_mhz(atomic_load(&g.want_hz[idx]) / 1e6, nw.freqs[slice_to[i]]) ||
                             strcmp(g.want_ant[idx], config_band_ant(&nw, slice_to[i]));
        if (!changes) continue;
        pthread_mutex_lock(&g.disc_lock);
        const uint32_t pan = g.slices[idx].pan;
        pthread_mutex_unlock(&g.disc_lock);
        for (int k = 0; k < nold_iq; ++k)
            if (pan && iq_get(k)->pan == pan) {
                fprintf(stderr, "[turn] slice %c carries the %sm IQ stream: setting up again\n", (char) ('A' + idx), iqp[k].band);
                return false;
            }
    }
    // One antenna per receiver (SCU): the next set's antennas, the 2 m slice's and SmartSDR's own slices'.
    {
        char used[12][8];
        int nu = 0;
        const char *list[40];
        int nl = 0;
        for (int j = 0; j < nw.nfreqs; ++j) list[nl++] = config_band_ant(&nw, j);
        for (int j = 0; j < nnp; ++j) list[nl++] = np[j].ant;
        const int nfreqs_list_start = nl;
        if (g.aprs_idx >= 0 && g.created[g.aprs_idx]) list[nl++] = g.want_ant[g.aprs_idx];
        char ops[16][8];
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 16 && nl < 40; ++k)
            if (slice_is_operators(k) && g.slices[k].rxant[0]) snprintf(ops[k], 8, "%s", g.slices[k].rxant), list[nl++] = ops[k];
        pthread_mutex_unlock(&g.disc_lock);
        for (int j = 0; j < nl; ++j) {
            bool dup = !list[j][0];
            for (int q = 0; q < nu && !dup; ++q) dup = !strcmp(used[q], list[j]);
            if (!dup && nu < 12) snprintf(used[nu++], 8, "%s", list[j]);
        }
        if (rc->scus > 0 && nu > rc->scus) {
            fprintf(stderr, "[turn] the next band set needs %d antennas (with SmartSDR's slices) and the radio has %d receivers: "
                            "setting up again\n", nu, rc->scus);
            return false;
        }
        // An antenna that stays on the air but has to change receiver: RX_A only works on SCU A and RX_B on SCU B, so
        // ANT1 going from "with RX_B" to "with RX_A" means its panadapters move from SCU A to SCU B. The radio doesn't
        // move a panadapter to the other SCU when only another one's antenna changes (VE6KDX 24-Dec: 20 m RX_B -> RX_A
        // did nothing until a restart), so set the radio up again, which opens everything on the right SCU.
        if (rc->scus >= 2) {
            const char *olist[40];
            int no = 0;
            for (int i = 0; i < nold && no < 40; ++i) olist[no++] = g.want_ant[old_idx[i]];
            for (int k = 0; k < nold_iq && no < 40; ++k) olist[no++] = iqp[k].ant;
            for (int j = nfreqs_list_start; j < nl && no < 40; ++j) olist[no++] = list[j]; // 2 m and SmartSDR's: the same
            char oscu[12], nscu[12];
            char oused[12][8];
            int nou = 0;
            for (int j = 0; j < no; ++j) {
                bool dup = !olist[j][0];
                for (int q = 0; q < nou && !dup; ++q) dup = !strcmp(oused[q], olist[j]);
                if (!dup && nou < 12) snprintf(oused[nou++], 8, "%s", olist[j]);
            }
            scu_assign(oused, nou, oscu);
            scu_assign(used, nu, nscu);
            for (int a = 0; a < nou; ++a)
                for (int b = 0; b < nu; ++b)
                    if (!strcmp(oused[a], used[b]) && oscu[a] && nscu[b] && oscu[a] != nscu[b]) {
                        fprintf(stderr, "[turn] %s moves from SCU %c to SCU %c in the next band set: setting up again\n",
                                used[b], oscu[a], nscu[b]);
                        return false;
                    }
        }
    }

    // From here on the radio is changed. The session's settings first: the decoders read them (630/2200 m modes...).
    struct config *run = &g.run_cfg;
    snprintf(run->lf630, sizeof(run->lf630), "%s", nw.lf630);
    snprintf(run->lf2200, sizeof(run->lf2200), "%s", nw.lf2200);
    snprintf(run->sched_plan, sizeof(run->sched_plan), "%s", nw.sched_plan);
    snprintf(run->cw_bands, sizeof(run->cw_bands), "%s", nw.cw_bands);
    run->iq_rate = nw.iq_rate;
    int moved = 0, kept = 0;
    char what[400] = "";
    size_t wo = 0;
    // Slices.
    for (int i = 0; i < nold; ++i) {
        const int idx = old_idx[i], j = slice_to[i];
        const double f = nw.freqs[j];
        const char *ant = config_band_ant(&nw, j);
        const bool new_f = !same_mhz(atomic_load(&g.want_hz[idx]) / 1e6, f), new_a = strcmp(g.want_ant[idx], ant) != 0;
        if (!new_f && !new_a) { kept++; continue; }
        struct channel *c = channel_by_slice(idx);
        const double was = atomic_load(&g.want_hz[idx]) / 1e6;
        if (c) channel_pause(c);
        atomic_store(&g.want_hz[idx], llround(f * 1e6));
        g.nfixes[idx] = 0;
        g.fixed_at[idx] = (int64_t) time(NULL);
        if (new_a) {
            snprintf(g.want_ant[idx], sizeof(g.want_ant[idx]), "%s", ant);
            flex_api_send(&g.api, "slice set %d rxant=%s", idx, ant);
        }
        if (new_f) tune_slice(idx, f, "(next band set)");
        pthread_mutex_lock(&g.disc_lock);
        const uint32_t pan = g.slices[idx].pan;
        pthread_mutex_unlock(&g.disc_lock);
        if (pan)
            flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", pan, f + 0.0015,
                          zoom_bw_mhz(run->pan_zoom_khz > 0 ? run->pan_zoom_khz : 20));
        wspr_slice_settings(idx, f);
        if (c) {
            if (!channel_retune_slice(c, llround(f * 1e6))) {
                fprintf(stderr, "out of memory\n");
                return false;
            }
            state_slice_ant((int) (c - g.ch), ant);
            atomic_store(&c->paused, false);
        }
        moved++;
        wo += (size_t) snprintf(what + wo, wo < sizeof(what) ? sizeof(what) - wo : 0, "%sslice %c %.4f>%.4f%s%s", wo ? ", " : "",
                                c ? c->letter : (char) ('A' + idx), was, f, new_a ? " on " : "", new_a ? ant : "");
    }
    // IQ streams.
    struct iq_plan neworder[IQ_MAX];
    for (int k = 0; k < nold_iq; ++k) {
        struct iq_stream *s = iq_get(k);
        const struct iq_plan *q = &np[iq_to[k]];
        neworder[k] = *q;
        if (!memcmp(&iqp[k], q, sizeof(*q))) { kept++; continue; }
        // Unhook the decoders from the IQ thread, then stop them.
        struct cw_band *cb = atomic_exchange(&s->cw, NULL);
        struct ftx_band *fb = atomic_exchange(&s->ftx, NULL);
        struct rtty_band *rb = atomic_exchange(&s->rtty, NULL);
        atomic_store(&s->tap_user, NULL);
        atomic_store(&s->tap_user2, NULL);
        wait_gen(&g.iq_gen);
#ifdef HAVE_CW
        if (cb) cw_band_stop(cb);
        if (fb) ftx_band_stop(fb);
        if (rb) rtty_band_stop(rb);
#else
        (void) cb, (void) fb, (void) rb;
#endif
        struct channel *wc = NULL;
        for (int i = 0; i < atomic_load(&g.nch); ++i)
            if (g.ch[i].iq_idx == k && g.ch[i].aprs == 0) wc = &g.ch[i];
        if (wc) {
            channel_pause(wc);
            ddc_free(wc->ddc);
            wc->ddc = NULL;
        }
        int rate;
        double half, centre;
        iq_geometry(q, run->iq_rate, false, &rate, &half, &centre);
        const bool new_a = strcmp(s->ant, q->ant) != 0;
        flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", s->pan, centre, rate / 1e6);
        if (new_a) flex_api_send(&g.api, "display pan set 0x%08X rxant=%s", s->pan, q->ant);
        if (rate != s->rate_set) iq_cmd(s, NULL, 0, "stream set 0x%08X daxiq_rate=%d", s->stream_id, rate);
        const char *was = iqp[k].band;
        wo += (size_t) snprintf(what + wo, wo < sizeof(what) ? sizeof(what) - wo : 0, "%sIQ %d %sm>%sm%s%s", wo ? ", " : "", k + 1,
                                was, q->band, new_a ? " on " : "", new_a ? q->ant : "");
        snprintf(s->band, sizeof(s->band), "%s", q->band);
        s->centre_mhz = centre;
        s->rate_set = rate;
        s->want_cw = q->cw, s->want8 = q->f8, s->want4 = q->f4, s->want_wspr = q->w, s->want_aprs = q->ap;
        snprintf(s->ant, sizeof(s->ant), "%s", q->ant);
        s->ftx_tried = s->cw_failed = s->rtty_failed = s->warned = false;
        s->note[0] = 0;
        s->first_tick = 0;
        iqp[k] = *q; // wspr_tap and the log name the stream by iqp[]
        if (q->w) {
            if (!wc) wc = channel_add_iq_wspr(k, q->wmhz);
            if (wc) {
                slot_assembler_free(&wc->sa);
                channel_free_job(wc);
                if (slot_assembler_init(&wc->sa, MODE_WSPR, 0.0, on_slot_complete, wc) != 0 ||
                    !(wc->job_buf = calloc(wc->sa.capture_n, sizeof(float)))) {
                    fprintf(stderr, "out of memory\n");
                    return false;
                }
                wc->first_full_slot = ((int64_t) time(NULL) / 120 + 1) * 120;
                atomic_store(&wc->dial_hz, llround(q->wmhz * 1e6));
                atomic_store(&wc->dial_changed_at, (int64_t) time(NULL));
                wc->clk_off_set = false;
                wc->idle = false;
                snprintf(wc->iq_ant, sizeof(wc->iq_ant), "%s", q->ant);
                snprintf(wc->iq_band, sizeof(wc->iq_band), "%s", q->band);
                const int n = (int) (wc - g.ch);
                char src[16];
                snprintf(src, sizeof(src), "IQ %sm", q->band);
                state_slice_update(n, wc->letter, 0, atomic_load(&wc->dial_hz));
                state_slice_ant(n, q->ant);
                state_slice_mode(n, "WSPR");
                state_slice_src(n, src);
                atomic_store(&wc->paused, false); // cw_start_streams gives it a new ddc once the stream runs at its rate
            }
        } else if (wc) {
            wc->idle = true; // stays paused until a band set has WSPR on this stream again
            const int n = (int) (wc - g.ch);
            state_slice_mode(n, "idle");
            state_slice_src(n, "this band set: no WSPR here");
        }
        moved++;
    }
    memcpy(iqp, neworder, sizeof(struct iq_plan) * (size_t) nold_iq);
    // The session's slice list as the next set has it.
    run->nfreqs = nw.nfreqs;
    memcpy(run->freqs, nw.freqs, sizeof(run->freqs));
    run->nants = nw.nants;
    memcpy(run->ants, nw.ants, sizeof(run->ants));
    run->amp_mhz = nw.amp_mhz;
    atomic_fetch_add(&g.swaps_done, 1);
    fprintf(stderr, "[turn] band set \"%s\": %d receiver(s) retuned in place in %.1f s (%.1f s after the minute), %d untouched%s%s\n",
            nw.sched_plan, moved, now_s() - t_start, fmod(now_s(), 60.0), kept, wo ? ": " : "", what);
    return true;
}

/// Amplifier band data (0.11.0; per time slot and live since 0.38.0): a CAT/BCD cable set to "TX Slice" reports the
/// TX slice's frequency, and a band-switched amp picks its band and antenna from it. OctoSkim's slices are opened with
/// tx=0; without a TX slice the radio reports some other slice (VE6KDX's amp went to 6 m, and on 24-Dec sat on 20 m
/// while 40 m on ANT1 went deaf through the amp's filters). Makes the slice nearest g.run_cfg.amp_mhz the TX slice.
/// OctoSkim never transmits.
static char amp_letter;          // slice now carrying the band data, 0 = none
static double amp_applied_mhz;   // amp_mhz it was set for
static char amp_note[96];
static pthread_mutex_t amp_lock = PTHREAD_MUTEX_INITIALIZER;

static void amp_apply(void) {
    const double want = g.run_cfg.amp_mhz;
    pthread_mutex_lock(&amp_lock);
    amp_applied_mhz = want;
    amp_letter = 0;
    amp_note[0] = 0;
    pthread_mutex_unlock(&amp_lock);
    if (want <= 0) return;
    const int n = atomic_load(&g.nch);
    int best = -1;
    int64_t best_d = 0;
    for (int i = 0; i < n; ++i) {
        if (g.ch[i].aprs || g.ch[i].slice_idx < 0) continue;
        const int64_t d = llabs(atomic_load(&g.ch[i].dial_hz) - llround(want * 1e6));
        if (best < 0 || d < best_d) best = i, best_d = d;
    }
    char note[96] = "";
    char letter = 0;
    if (best >= 0 && best_d <= 50000) {
        uint32_t code = 0;
        char msg[128] = "";
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "slice set %d tx=1", g.ch[best].slice_idx);
        if (rc == 0 && code == 0) {
            pthread_mutex_lock(&g.disc_lock);
            for (size_t k = 0; k < sizeof(g.slices) / sizeof(g.slices[0]); ++k) g.slices[k].tx = false;
            g.slices[g.ch[best].slice_idx].tx = true;
            pthread_mutex_unlock(&g.disc_lock);
            letter = g.ch[best].letter;
            static char last_letter;
            static int64_t last_hz;
            const int64_t hz = atomic_load(&g.ch[best].dial_hz);
            if (letter != last_letter || hz != last_hz) // each turn sends it again; say so only when it changes
                fprintf(stderr, "[amp] slice %c (%.4f MHz) is the TX slice, so the amplifier's band data follows it\n",
                        letter, (double) hz / 1e6);
            last_letter = letter, last_hz = hz;
        } else {
            snprintf(note, sizeof(note), "the radio refused to make slice %c the TX slice", g.ch[best].letter);
            fprintf(stderr, "[amp] radio refused to make slice %c the TX slice (%s0x%08X %s)\n", g.ch[best].letter,
                    rc ? "no response, " : "", rc ? 0 : code, rc ? "" : msg);
        }
    } else {
        snprintf(note, sizeof(note), "no slice on that band (a band in an IQ stream can't carry the band data)");
        fprintf(stderr, "[amp] amplifier band %.4f MHz has no slice of its own (bands in IQ streams can't carry the band "
                        "data); no TX slice set\n", want);
    }
    pthread_mutex_lock(&amp_lock);
    amp_letter = letter;
    snprintf(amp_note, sizeof(amp_note), "%s", note);
    pthread_mutex_unlock(&amp_lock);
}

void amp_state_json(char *out, size_t len) {
    pthread_mutex_lock(&amp_lock);
    const char l[2] = {amp_letter, 0};
    snprintf(out, len, "\"amp\":{\"mhz\":%.6f,\"slice\":\"%s\",\"note\":\"%s\"}", amp_applied_mhz, l, amp_note);
    pthread_mutex_unlock(&amp_lock);
}

/// Runs one connection to the radio until it is stopped, restarted or lost.
/// Returns true if the caller should retry automatically (connection failed or was lost).
bool session_ok; // the last session got as far as skimming (resets the retry back-off)

bool run_session(void) {
    pthread_mutex_lock(&g.cfg_lock);
    g.run_cfg = config_effective(&g.cfg);
    atomic_store(&g.live_change, false); // a fresh setup has them all
    pthread_mutex_unlock(&g.cfg_lock);
    const struct config *cfg = &g.run_cfg;

    // Reset per-session state.
    pthread_mutex_lock(&g.disc_lock);
    if (g.gui_handle) g.prev_handle = g.gui_handle;
    g.gui_handle = 0;
    g.gui_uuid[0] = g.gui_station[0] = g.station_list[0] = '\0';
    g.stations_seen = 0;
    memset(g.slices, 0, sizeof(g.slices));
    memset(g.radio_pans, 0, sizeof(g.radio_pans));
    pthread_mutex_unlock(&g.disc_lock);
    for (int k = 0; k < 16; ++k) g.prev_created[k] = g.prev_created[k] || g.created[k];
    memset(g.created, 0, sizeof(g.created));
    memset(g.muted, 0, sizeof(g.muted));
    memset(g.want_ant, 0, sizeof(g.want_ant));
    memset(g.want_mode, 0, sizeof(g.want_mode));
    g.aprs_idx = -1;
    aprs_reset();
    aprs_set_running(0, NULL, 0, -1);
    aprs_set_hf(0, NULL, NULL);
    for (int k = 0; k < 16; ++k) {
        atomic_store(&g.want_hz[k], 0);
        atomic_store(&g.fix_freq[k], false);
        atomic_store(&g.fix_mode[k], false);
        g.fixed_at[k] = (int64_t) time(NULL); // first check 15 s in, after start-up settles
        g.nfixes[k] = 0;
        g.slice_extra[k][0] = 0;
        g.slice_dsp[k][0] = 0;
        g.ndspfix[k] = 0;
        atomic_store(&g.fix_dsp[k], false);
    }
    pthread_mutex_lock(&g.disc_lock);
    for (int k = 0; k < 32; ++k) g.radio_pans[k].gain_tries = 0;
    pthread_mutex_unlock(&g.disc_lock);
    g.npans = 0;
    for (int i = 0; i < 9; ++i) dax_owner[i] = -1;
    atomic_store(&g.nch, 0);
    iq_reset();
    iq_set_tap(wspr_tap);
    g.iq_udp_fd = -1;
    g.use_udp_register = false;
    g.udp_fd = -1;
    state_clear_slices();
    state_set_radio("", "");

    if (!cfg->host[0]) {
        state_set_run(RS_ERROR, "No radio IP set. Enter it in Settings.");
        return false;
    }
    state_set_run(RS_CONNECTING, "Connecting to %s", cfg->host);
    if (flex_api_connect(&g.api, cfg->host, on_status, NULL) != 0) {
        state_set_run(RS_RECONNECTING, "Cannot reach the radio at %s. Retrying every %d s.", cfg->host, RECONNECT_S);
        return true;
    }
    g.api.log_status = g.verbose;
    bool retry = false;
    pthread_t udp_thr, asm_thr, dec_thr[18];
    int ndec = 0;
    bool threads = false;
    uint32_t code;
    char msg[256];
    int udp_port;

    {
        struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM}, *res = NULL;
        if (getaddrinfo(cfg->host, "4992", &hints, &res) != 0 || !res) goto out;
        memcpy(&g.radio_addr, res->ai_addr, sizeof(g.radio_addr));
        freeaddrinfo(res);
    }
    udp_port = open_udp(cfg->udp_port);
    if (udp_port < 0) {
        state_set_run(RS_ERROR, "Cannot open UDP port %d", cfg->udp_port);
        goto out;
    }
    {
        const int urc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "client udpport %d", udp_port);
        if (urc != 0 || code != 0) {
            fprintf(stderr, "[setup] client udpport %d refused; using udp_register instead\n", udp_port);
            g.use_udp_register = true;
            udp_register();
        }
    }
    fprintf(stderr, "[setup] receiving audio on UDP %d\n", udp_port);
    g.udp_port_now = udp_port;
    rs_reset();
    learn_radio_model();
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub profile all");
    learn_radio_status();

    g.own_station = false;
    // Share the radio (0.34.1): sign in as station "OctoSkim" next to SmartSDR (multiFLEX), so SmartSDR doesn't draw
    // OctoSkim's panadapters (VE6KDX 22-Dec: SmartSDR drawing 4 IQ panadapters made its audio choppy on his i7-4790)
    // and every SmartSDR slice stays SmartSDR's. If the radio refuses (multiFLEX off, both places taken), follow
    // SmartSDR's station as before.
    bool share_bound = false; // Share the radio, but the radio refused a station of OctoSkim's own
    g.share_bound = false;
    if (cfg->standalone && !cfg->manage_slices) {
        state_set_run(RS_ERROR, "Settings > Radio: choose how OctoSkim uses the radio again (this mix of settings is not one of the three).");
        goto out;
    }
    if (!cfg->standalone && cfg->manage_slices && !cfg->multiflex) share_bound = true; // multiFLEX switched off
    if (!cfg->standalone && cfg->manage_slices && cfg->multiflex) {
        // A second station needs multiFLEX on in the radio ("radio set mf_enable=1", FlexLib's MultiFlexEnabled; the
        // switch in SmartSDR's Settings > Radio Setup). Off by default on VE6KDX's 6700, so switch it on.
        char mf[8] = "";
        for (int i = 0; i < 20 && !rs_get("radio", "mf_enable", mf, sizeof(mf)) && !session_should_end(); ++i) sleep_ms(100);
        if (!strcmp(mf, "0")) {
            const int mrc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "radio set mf_enable=1");
            if (mrc == 0 && code == 0) {
                fprintf(stderr, "[setup] switched multiFLEX on in the radio, so OctoSkim can be a second station next to SmartSDR\n");
                sleep_ms(500);
            } else fprintf(stderr, "[setup] the radio would not switch multiFLEX on (%s0x%08X %s)\n", mrc ? "no response, " : "", mrc ? 0 : code, mrc ? "" : msg);
        }
    }
    if (cfg->manage_slices && !share_bound) {
        // Sign in as OctoSkim's own station, like SmartSDR or Maestro does. No Windows PC needed.
        // After two refusals with the saved station ID, ask for a fresh one (VE6KDX 13-Dec: the radio stopped answering
        // "client gui <id>" after an old OctoSkim was killed while signed in).
        static int gui_fails;
        const bool use_id = cfg->gui_client_id[0] && gui_fails < 2;
        int grc = use_id ? flex_api_call(&g.api, &code, msg, sizeof(msg), 10000, "client gui %s", cfg->gui_client_id)
                         : flex_api_call(&g.api, &code, msg, sizeof(msg), 10000, "client gui");
        if (grc == 0 && code == 0 && !use_id && cfg->gui_client_id[0]) {
            fprintf(stderr, "[setup] signed in with a new station ID (the old one was refused)\n");
            g.run_cfg.gui_client_id[0] = '\0'; // the new ID in msg is saved below
        }
        if ((grc != 0 || code != 0) && !cfg->standalone) {
            // Share the radio: carry on bound to SmartSDR's station (its panadapters show in SmartSDR).
            fprintf(stderr, "[setup] the radio would not take OctoSkim as a second station (%s0x%08X %s): following "
                            "SmartSDR's station instead. Turn on multiFLEX in SmartSDR (Settings > Radio Setup) so "
                            "OctoSkim's panadapters stay out of SmartSDR's window.\n",
                    grc ? "no response, " : "", grc ? 0 : code, grc ? "" : msg);
            share_bound = true;
            g.share_bound = true;
        }
        gui_fails = (grc != 0 || code != 0) ? gui_fails + 1 : 0;
        if (!share_bound && (grc != 0 || code != 0)) {
            // Usually passing: another SmartSDR (local or SmartLink) holds the radio, or the radio is still
            // dropping our old connection. Keep trying instead of stopping (VE6KDX, 13-Dec: it stopped for good).
            state_set_run(RS_RECONNECTING,
                          "The radio would not accept OctoSkim as its own station (%s0x%08X %s). Is another SmartSDR "
                          "connected? Retrying every %d s.",
                          grc ? "no response, " : "", grc ? 0 : code, grc ? "" : msg, RECONNECT_S);
            retry = true;
            goto out;
        }
    }
    if (cfg->manage_slices && !share_bound) {
        if (!cfg->gui_client_id[0]) {
            // Reply: "<client_id>" (sometimes followed by "|OK"). Keep it so the radio sees the same station next time.
            char id[48];
            snprintf(id, sizeof(id), "%.*s", (int) strcspn(msg, "| "), msg);
            pthread_mutex_lock(&g.cfg_lock);
            if (config_set(&g.cfg, "gui_client_id", id) == 0) {
                snprintf(g.run_cfg.gui_client_id, sizeof(g.run_cfg.gui_client_id), "%s", id);
                config_save(&g.cfg, g.cfg_path);
            }
            pthread_mutex_unlock(&g.cfg_lock);
        }
        flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "client program OctoSkim");
        flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "client station OctoSkim");
        // With keep-alive on, the radio drops OctoSkim (and closes its panadapters) 15 s after this PC goes away.
        if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "keepalive enable") == 0 && code == 0) {
            atomic_store(&g.pinging, true);
            g.ping_started = pthread_create(&g.ping_thr, NULL, ping_thread, NULL) == 0;
        }
        pthread_mutex_lock(&g.disc_lock);
        g.gui_handle = g.api.handle;
        snprintf(g.gui_station, sizeof(g.gui_station), "OctoSkim");
        pthread_mutex_unlock(&g.disc_lock);
        g.own_station = true;
        flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub profile all"); // again, now as a station of our own
        if (cfg->standalone) {
            fprintf(stderr, "[setup] signed in as station \"OctoSkim\" (handle 0x%08X), SmartSDR not needed\n",
                    g.gui_handle);
            state_set_radio(g.api.version, "OctoSkim (own station)");
        } else {
            fprintf(stderr, "[setup] signed in as station \"OctoSkim\" (handle 0x%08X) next to SmartSDR (multiFLEX): "
                            "SmartSDR's slices stay yours and OctoSkim's panadapters stay out of its window\n",
                    g.gui_handle);
            state_set_radio(g.api.version, "OctoSkim (own station, sharing)");
        }
        if (flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "client set send_reduced_bw_dax=true") != 0 || code)
        fprintf(stderr, "[setup] radio refused reduced-bandwidth DAX (0x%08X %s): audio comes as full-rate float\n", code, msg);
        flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub slice all");
        flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub pan all");
        sleep_ms(1000);
        // Only on OctoSkim's first start: close every slice on the radio (VE6KDX's rule). On a restart (Save, a plan
        // switch, a reconnect) close only what OctoSkim itself had open, so a SmartSDR slice opened meanwhile stays.
        static bool cleared_once;
        if (!cfg->standalone) clear_radio("", true, NULL); // Share: only slices of OctoSkim's own station
        else if (!cleared_once) clear_radio("", false, NULL);
        else clear_radio("", false, g.prev_created);
        // The radio restores the station's last layout when OctoSkim signs in, including panadapters OctoSkim had open
        // for IQ streams (VE6KDX 14-Dec: 4 such pans came back after a power cycle and left no room for 2 of his IQ
        // bands). OctoSkim has opened nothing yet on this connection, so every panadapter of its own station goes.
        {
            uint32_t mine[32];
            int nm = 0;
            pthread_mutex_lock(&g.disc_lock);
            for (int k = 0; k < 32; ++k)
                if (g.radio_pans[k].alive && g.radio_pans[k].handle == g.api.handle) mine[nm++] = g.radio_pans[k].id;
            pthread_mutex_unlock(&g.disc_lock);
            if (nm) fprintf(stderr, "[pans] closing %d panadapter(s) the radio restored from OctoSkim's last session\n", nm);
            for (int k = 0; k < nm; ++k) {
                const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "display pan r 0x%08X", mine[k]);
                if (rc == 0 && code == 0) fprintf(stderr, "[pans] closed panadapter 0x%08X\n", mine[k]);
                else fprintf(stderr, "[pans] radio would not close panadapter 0x%08X (0x%08X %s)\n", mine[k], rc ? 0 : code, rc ? "" : msg);
            }
            if (nm) sleep_ms(500);
        }
        memset(g.prev_created, 0, sizeof(g.prev_created));
        cleared_once = true;
        goto slices_ready;
    }

    // Find the SmartSDR GUI client to follow.
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub client all");
    for (int i = 0; i < 50 && !g.gui_handle && !session_should_end(); ++i) sleep_ms(100);
    if (!g.gui_handle) {
        state_set_run(RS_RECONNECTING, "No SmartSDR station%s%s is connected to the radio. Retrying every %d s.",
                      cfg->station[0] ? " named " : "", cfg->station, RECONNECT_S);
        retry = true;
        goto out;
    }
    if (!cfg->station[0] && g.stations_seen > 1)
        fprintf(stderr, "[setup] warning: several SmartSDR stations are connected (%s). Using the first.\n",
                g.station_list);
    fprintf(stderr, "[setup] following station \"%s\" (handle 0x%08X)\n", g.gui_station, g.gui_handle);
    state_set_radio(g.api.version, g.gui_station);
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "client bind client_id=%s", g.gui_uuid);
    // No "client set send_reduced_bw_dax" here (0.34.1): after the bind it may change SmartSDR's own client, whose
    // audio broke up while OctoSkim ran (VE6KDX 22-Dec, even with one IQ stream and nothing to decode). Full-rate
    // float DAX costs only network, which the PC has plenty of.
    fprintf(stderr, "[setup] following SmartSDR: DAX audio comes as full-rate float\n");
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub slice all");
    flex_api_call(&g.api, &code, msg, sizeof(msg), 3000, "sub pan all");
    sleep_ms(1000);
    wait_smartsdr_settled();
    if (session_should_end()) goto out;

    // Panadapters a killed OctoSkim left behind go first, so they are not saved into the layout below.
    close_orphan_iq_pans();
    static bool layout_saved_once;
    if (cfg->manage_slices && !strcmp(cfg->stop_profile, SAVED_LAYOUT_KEY) && !layout_saved_once) {
        // Remember the SmartSDR layout as it is now, to put it back on Stop. Only on the first Start after OctoSkim
        // opens (0.34.1): a later Start (Save, a plan switch, a reconnect) could save what an earlier run left.
        const int rc = flex_api_call(&g.api, &code, msg, sizeof(msg), 5000, "profile global save \"%s\"", SAVED_LAYOUT);
        g.saved_layout = rc == 0 && code == 0;
        layout_saved_once = g.saved_layout;
        fprintf(stderr, g.saved_layout ? "[profile] saved your layout as \"%s\"\n"
                                       : "[profile] could not save your layout as \"%s\"\n", SAVED_LAYOUT);
    }
    if (cfg->manage_slices) clear_radio(cfg->keep_slice, true, NULL);

slices_ready:
    close_orphan_iq_pans();
    plan_iq_bands();
    left_out[0] = 0;
    // Slices kept for the operator ("Share the radio with me") keep their receivers and panadapters: plan around them.
    int nkeep = (cfg->manage_slices && !cfg->standalone) ? (int) strlen(cfg->keep_slice) : 0;
    if (g.own_station && !cfg->standalone) {
        // Sharing as a second station: SmartSDR's slices are all left alone, so their receivers are taken even when
        // they are not among the kept letters.
        int others = 0;
        pthread_mutex_lock(&g.disc_lock);
        for (int k = 0; k < 16; ++k) others += slice_is_operators(k);
        pthread_mutex_unlock(&g.disc_lock);
        if (others > nkeep) nkeep = others;
    }
    int budget = g.run_cfg.max_slices - nkeep;
    if (budget < 1) budget = 1;
    if (nkeep && g.run_cfg.max_slices > 0 && g.own_station)
        fprintf(stderr, "[slices] %d of %d receivers left for SmartSDR (its open slices, or the %d kept for you); "
                        "OctoSkim plans with %d\n", nkeep, g.run_cfg.max_slices, (int) strlen(cfg->keep_slice), budget);
    else if (nkeep && g.run_cfg.max_slices > 0)
        fprintf(stderr, "[slices] %d of %d receivers kept for you (slice%s %s); OctoSkim plans with %d\n", nkeep,
                g.run_cfg.max_slices, nkeep > 1 ? "s" : "", cfg->keep_slice, budget);
    // Every slice and every IQ stream needs a panadapter, and the radio has as many panadapters as slices (2 on a
    // 6400/8400/AU-510, 4 on a 6600/8600/AU-520, 8 on a 6700). Slices come first; IQ streams get what is left.
    if (cfg->manage_slices && g.run_cfg.max_slices > 0) {
        const int want_sl = cfg->nfreqs + (cfg->aprs ? 1 : 0); // the APRS slice takes a slice and a panadapter too
        const int slices = want_sl < budget ? want_sl : budget;
        int room = budget - slices;
        // A CW-only stream rides on the panadapter of a slice in the same band (setup_iq), so it needs no new one.
        int shared = 0;
        for (int k = 0; k < niqp; ++k) {
            const struct iq_plan *p = &iqp[k];
            if (!p->cw || p->w || p->f8 || p->f4) continue;
            const double low = iq_band_low(p->band), span = 2 * (g.run_cfg.iq_rate * 0.45 / 1e6);
            for (int i = 0; i < slices; ++i)
                if (cfg->freqs[i] + 0.0015 > low - 0.01 && cfg->freqs[i] + 0.0015 < low + span + 0.05) { shared++; break; }
        }
        room += shared < niqp ? shared : niqp;
        if (niqp > room) {
            size_t o = 0;
            for (int k = room < 0 ? 0 : room; k < niqp; ++k) {
                const struct iq_plan *p = &iqp[k];
                o += (size_t) snprintf(left_out + o, sizeof(left_out) - o, "%s%sm%s%s%s%s", o ? ", " : "", p->band,
                                       p->cw ? " CW" : "", p->w ? " WSPR" : "", p->f8 ? " FT8" : "", p->f4 ? " FT4" : "");
                if (o >= sizeof(left_out)) break;
            }
            fprintf(stderr, "[iq] the %s has %d panadapters free for OctoSkim (one per slice, one per IQ stream): %d slice(s) leave room "
                            "for %d IQ stream(s); left out: %s\n",
                    g.run_cfg.radio_model[0] ? g.run_cfg.radio_model : "radio", budget, slices,
                    room < 0 ? 0 : room, left_out);
            niqp = room < 0 ? 0 : room;
        }
    }
    if (cfg->manage_slices && cfg->nfreqs == 0 && (niqp > 0 || cfg->aprs)) {
        if (niqp > 0) fprintf(stderr, "[slices] no HF slices needed: every ticked band is skimmed from an IQ stream\n");
        if (cfg->aprs) {
            preopen_iq_pans();
            create_aprs_slice();
            sleep_ms(1500);
        }
    } else if (cfg->manage_slices) {
        if (cfg->nfreqs == 0) {
            state_set_run(RS_ERROR, "No bands selected. Pick some in Settings.");
            goto out;
        }
        uint32_t refused = 0;
        const int hf_max = budget - (cfg->aprs && budget > 1 ? 1 : 0); // one kept for APRS
        if (g.run_cfg.nfreqs > hf_max) {
            fprintf(stderr, "[slices] the %s has %d slices free for OctoSkim%s; skimming the first %d of %d bands\n",
                    g.run_cfg.radio_model[0] ? g.run_cfg.radio_model : "radio", budget,
                    hf_max < budget ? " (one is for APRS)" : "", hf_max, g.run_cfg.nfreqs);
            size_t o = strlen(left_out);
            for (int i = hf_max; i < g.run_cfg.nfreqs && o + 12 < sizeof(left_out); ++i)
                o += (size_t) snprintf(left_out + o, sizeof(left_out) - o, "%s%.4f", o ? ", " : "", g.run_cfg.freqs[i]);
            g.run_cfg.nfreqs = hf_max;
        }
        fprintf(stderr, "[slices] opening %d band(s):", cfg->nfreqs);
        for (int i = 0; i < cfg->nfreqs; ++i) fprintf(stderr, " %.6f", cfg->freqs[i]);
        fprintf(stderr, " MHz\n");
        // HF slices, then the IQ panadapters, then the 2 m slice last (see preopen_iq_pans).
        int made = create_slices(&refused);
        if (cfg->aprs) {
            preopen_iq_pans();
            made += create_aprs_slice();
        }
        if (made == 0) {
            state_set_run(RS_ERROR, "The radio would not open any slices (0x%08X). Close some in SmartSDR, then Start.",
                          refused);
            goto out;
        }
        if (made < cfg->nfreqs + (cfg->aprs ? 1 : 0))
            fprintf(stderr, "[slices] opened %d of %d slices (the %s has %d in total, including any open in SmartSDR)\n",
                    made, cfg->nfreqs, cfg->radio_model[0] ? cfg->radio_model : "radio", cfg->max_slices);
        sleep_ms(1500); // let the new slices' status arrive
    }

    // Pick the slices to skim.
    {
        pthread_mutex_lock(&g.disc_lock);
        for (int idx = 0; idx < 16; ++idx)
            if (g.slices[idx].seen && g.slices[idx].in_use && g.slices[idx].dax > 0)
                mark_dax_taken(g.slices[idx].dax, idx);
        int n = 0;
        for (int idx = 0; idx < 16 && n < MAX_CHANNELS; ++idx) {
            const struct slice_info *si = &g.slices[idx];
            if (cfg->manage_slices) {
                if (!g.created[idx]) continue;
            } else {
                if (!follow_wants(si, cfg)) continue;
            }
            struct channel *c = &g.ch[n];
            memset(c, 0, sizeof(*c));
            c->letter = si->letter ? si->letter : (char) ('A' + idx);
            c->slice_idx = idx;
            c->dax_ch = si->dax;
            atomic_init(&c->dial_hz, si->dial_hz);
            atomic_init(&c->dial_changed_at, 0);
            atomic_init(&c->pk_last_min, -1);
            atomic_init(&c->lost_last_min, -1);
            for (int k = 0; k < 60; ++k) atomic_store(&g.load_hist[k], -1); // new session: new load history
            char fband[8] = "";
            c->aprs = idx == g.aprs_idx ? 1 : 0;
            if (!c->aprs && aprs_hf_slice_mhz > 0 && atomic_load(&g.want_hz[idx]) == llround(aprs_hf_slice_mhz * 1e6)) c->aprs = 2;
            if (c->aprs) c->no_wspr = true; // no WSPR slots (header countdown, WSPR counts)
#ifdef HAVE_CW
            if (!c->aprs) {
                // Mode from the frequency in the settings (what OctoSkim tuned), not the radio's first report, which
                // can still be the slice's old frequency.
                const int64_t want = atomic_load(&g.want_hz[idx]);
                c->ftx_mode = ftx_mode_for_dial((want > 0 ? want : si->dial_hz) / 1e6, fband, sizeof(fband));
            }
#endif
            const int period = c->ftx_mode ? 15 : 120;
            c->first_full_slot = ((int64_t) time(NULL) / period + 1) * period;
            if (!c->aprs && si->mode[0] && strcmp(si->mode, "DIGU") != 0 && strcmp(si->mode, "USB") != 0)
                fprintf(stderr, "[slice %c] warning: mode is %s, WSPR expects DIGU or USB\n", c->letter, si->mode);
            if (decimator_init(&c->dec, DAX_RATE) != 0 || rb_init(&c->rb, RING_BLOCKS) != 0 ||
                slot_assembler_init(&c->sa, c->ftx_mode == 8 ? MODE_FT8 : c->ftx_mode == 4 ? MODE_FT4 : MODE_WSPR, 0.0,
                                    on_slot_complete, c) != 0 ||
                !(c->job_buf = calloc(c->sa.capture_n, sizeof(float))) ||
                (!c->ftx_mode && !c->aprs && !lf_setup(c, atomic_load(&g.want_hz[idx]) > 0 ? atomic_load(&g.want_hz[idx]) : si->dial_hz))) {
                fprintf(stderr, "out of memory\n");
                break;
            }
#ifdef HAVE_CW
            if (c->ftx_mode) {
                c->ftxa = ftx_audio_start(fband, c->ftx_mode, on_ftx_decode, NULL);
                snprintf(c->ftx_bandname, sizeof(c->ftx_bandname), "%s", fband);
                fprintf(stderr, "[slice %c] %s slice (%.6f MHz): decoding %s from its audio\n", c->letter,
                        c->ftx_mode == 8 ? "FT8" : "FT4",
                        (atomic_load(&g.want_hz[idx]) > 0 ? atomic_load(&g.want_hz[idx]) : si->dial_hz) / 1e6,
                        c->ftx_mode == 8 ? "FT8" : "FT4");
            }
#endif
            state_slice_update(n, c->letter, 0, si->dial_hz);
            state_slice_ant(n, si->rxant);
            state_slice_mode(n, c->aprs == 2 ? "APRS HF" : c->aprs ? "APRS" : c->ftx_mode == 8 ? "FT8" : c->ftx_mode == 4 ? "FT4" : "WSPR");
            if (c->aprs == 2) {
                char from[16];
                snprintf(from, sizeof(from), "slice %c", c->letter);
                aprs_set_hf(aprs_hf_slice_mhz, iq_band_of(aprs_hf_slice_mhz), from);
                fprintf(stderr, "[slice %c] HF APRS slice (%.4f MHz): AFSK 300 packets from its audio\n", c->letter, aprs_hf_slice_mhz);
            } else if (c->aprs) {
                aprs_set_running(g.run_cfg.aprs_mhz, g.want_ant[idx], c->letter, idx);
                fprintf(stderr, "[slice %c] APRS slice (%.4f MHz): AFSK 1200 packets from its audio\n", c->letter, g.run_cfg.aprs_mhz);
            }
            c->iq_idx = -1;
            n++;
        }
        pthread_mutex_unlock(&g.disc_lock);
        // WSPR from the IQ streams: a channel each, fed by the stream instead of a slice's DAX audio.
        for (int k = 0; k < niqp && n < MAX_CHANNELS; ++k) {
            if (!iqp[k].w) continue;
            struct channel *c = &g.ch[n];
            memset(c, 0, sizeof(*c));
            c->letter = (char) ('1' + k);
            c->slice_idx = -1;
            c->iq_idx = k;
            snprintf(c->iq_ant, sizeof(c->iq_ant), "%s", iqp[k].ant);
            snprintf(c->iq_band, sizeof(c->iq_band), "%s", iqp[k].band);
            atomic_init(&c->dial_hz, llround(iqp[k].wmhz * 1e6));
            atomic_init(&c->dial_changed_at, 0);
            atomic_init(&c->pk_last_min, -1);
            atomic_init(&c->lost_last_min, -1);
            c->first_full_slot = ((int64_t) time(NULL) / 120 + 1) * 120;
            if (rb_init(&c->rb, RING_BLOCKS) != 0 || slot_assembler_init(&c->sa, MODE_WSPR, 0.0, on_slot_complete, c) != 0 ||
                !(c->job_buf = calloc(c->sa.capture_n, sizeof(float)))) {
                fprintf(stderr, "out of memory\n");
                break;
            }
            char src[16];
            snprintf(src, sizeof(src), "IQ %sm", iqp[k].band);
            state_slice_update(n, c->letter, 0, atomic_load(&c->dial_hz));
            state_slice_ant(n, iqp[k].ant);
            state_slice_mode(n, "WSPR");
            state_slice_src(n, src);
            n++;
        }
        // HF APRS from an IQ stream (0.30.0).
        for (int k = 0; k < niqp && n < MAX_CHANNELS; ++k) {
            if (!iqp[k].ap) continue;
            struct channel *c = &g.ch[n];
            memset(c, 0, sizeof(*c));
            c->letter = (char) ('5' + k);
            c->slice_idx = -1;
            c->iq_idx = k;
            c->aprs = 2;
            c->no_wspr = true;
            snprintf(c->iq_ant, sizeof(c->iq_ant), "%s", iqp[k].ant);
            snprintf(c->iq_band, sizeof(c->iq_band), "%s", iqp[k].band);
            atomic_init(&c->dial_hz, llround(iqp[k].apmhz * 1e6));
            atomic_init(&c->dial_changed_at, 0);
            atomic_init(&c->pk_last_min, -1);
            atomic_init(&c->lost_last_min, -1);
            c->first_full_slot = ((int64_t) time(NULL) / 120 + 1) * 120;
            if (rb_init(&c->rb, RING_BLOCKS) != 0 || slot_assembler_init(&c->sa, MODE_WSPR, 0.0, on_slot_complete, c) != 0 ||
                !(c->job_buf = calloc(c->sa.capture_n, sizeof(float)))) {
                fprintf(stderr, "out of memory\n");
                break;
            }
            char src[16];
            snprintf(src, sizeof(src), "IQ %sm", iqp[k].band);
            state_slice_update(n, c->letter, 0, atomic_load(&c->dial_hz));
            state_slice_ant(n, iqp[k].ant);
            state_slice_mode(n, "APRS HF");
            state_slice_src(n, src);
            aprs_set_hf(iqp[k].apmhz, iqp[k].band, src);
            n++;
        }
        atomic_store(&g.nch, n);
        if (n == 0 && niqp == 0) {
            if (!cfg->manage_slices) {
                // Following SmartSDR, the operator may simply not have opened the slices yet: look again (15 s, then
                // backing off like any retry) instead of stopping (VE6KDX 21-Dec: slices B-D opened after Start were only found after Stop/Start).
                state_set_run(RS_RECONNECTING,
                              "No slices to skim on station \"%s\"%s%s. Open them in SmartSDR (DIGU or USB on a WSPR, FT8 "
                              "or FT4 frequency); OctoSkim keeps looking for them.",
                              g.gui_station, cfg->slices[0] ? " among slices " : "", cfg->slices);
                retry = true;
                goto out;
            }
            state_set_run(RS_ERROR,
                          "No slices to skim on station \"%s\". Open slices in SmartSDR, or choose another way under Settings > Radio.",
                          g.gui_station);
            goto out;
        }
    }

    atomic_store(&g.running, true);
    threads = true;
    pthread_create(&udp_thr, NULL, udp_main, NULL);
    pthread_create(&asm_thr, NULL, assembler_main, NULL);
    ndec = wspr_threads_for(cfg);
    printf("[wspr] %d decoder thread(s): up to %d WSPR bands decode at the same time\n", ndec, ndec);
    for (int i = 0; i < ndec; ++i) pthread_create(&dec_thr[i], NULL, decoder_main, NULL);
    pthread_create(&dec_thr[ndec], NULL, decoder_main, (void *) 1); // FT8/FT4 slices
    pthread_create(&dec_thr[ndec + 1], NULL, fst4_main, NULL);        // FST4/FST4W on 630/2200 m slices

    {
        int ok = 0;
        const int n = atomic_load(&g.nch);
        for (int i = 0; i < n && !session_should_end(); ++i) ok += setup_channel(&g.ch[i]) == 0;
        if (ok == 0 && niqp == 0) {
            state_set_run(RS_ERROR, "Could not start any DAX audio streams.");
            goto out;
        }
        {
            int nsl = 0;
            for (int i = 0; i < n; ++i) nsl += g.ch[i].slice_idx >= 0;
            char lo[420] = "";
            const int nk = (g.run_cfg.manage_slices && !g.run_cfg.standalone) ? (int) strlen(g.run_cfg.keep_slice) : 0;
            char kp[48] = "";
            if (g.own_station && !g.run_cfg.standalone) {
                int others = 0;
                pthread_mutex_lock(&g.disc_lock);
                for (int k = 0; k < 16; ++k) others += slice_is_operators(k);
                pthread_mutex_unlock(&g.disc_lock);
                if (others) snprintf(kp, sizeof(kp), ", %d in use by SmartSDR", others);
            } else if (nk) snprintf(kp, sizeof(kp), ", %s kept for you", g.run_cfg.keep_slice);
            if (left_out[0])
                snprintf(lo, sizeof(lo), ". Left out, no room on the %s (%d slices/panadapters%s): %s",
                         g.run_cfg.radio_model[0] ? g.run_cfg.radio_model : "radio", g.run_cfg.max_slices, kp, left_out);
            if (g.share_bound) {
                const size_t l = strlen(lo);
                snprintf(lo + l, sizeof(lo) - l, ". Turn on multiFLEX in SmartSDR (Settings > Radio Setup) so OctoSkim "
                                                 "runs as its own station and SmartSDR stays light");
            }
            if (niqp)
                state_set_run(RS_RUNNING, "Skimming %d slice%s and %d IQ stream%s%s", nsl, nsl == 1 ? "" : "s", niqp,
                              niqp == 1 ? "" : "s", lo);
            else state_set_run(RS_RUNNING, "Skimming %d slice%s%s", ok, ok == 1 ? "" : "s", lo);
        }
        {
            int nw = 0, n8 = 0, n4 = 0, nv = 0, na = 0, nh = 0;
            for (int i = 0; i < n; ++i) {
                if (g.ch[i].slice_idx < 0) nv++;
                else if (g.ch[i].aprs == 2) nh++;
                else if (g.ch[i].aprs) na++;
                else if (g.ch[i].ftx_mode == 8) n8++;
                else if (g.ch[i].ftx_mode == 4) n4++;
                else nw++;
            }
            char mix[96] = "";
            size_t o = 0;
            if (nw) o += (size_t) snprintf(mix + o, sizeof(mix) - o, "%d WSPR", nw);
            if (n8) o += (size_t) snprintf(mix + o, sizeof(mix) - o, "%s%d FT8", o ? ", " : "", n8);
            if (n4) o += (size_t) snprintf(mix + o, sizeof(mix) - o, "%s%d FT4", o ? ", " : "", n4);
            if (na) o += (size_t) snprintf(mix + o, sizeof(mix) - o, "%sAPRS", o ? ", " : "");
            if (nh) o += (size_t) snprintf(mix + o, sizeof(mix) - o, "%sHF APRS", o ? ", " : "");
            char iqs[160] = "";
            for (int k = 0, o2 = 0; k < niqp; ++k) {
                const struct iq_plan *p = &iqp[k];
                o2 += snprintf(iqs + o2, sizeof(iqs) - (size_t) o2, "%s%sm (%s%s%s%s)", k ? ", " : "", p->band,
                               p->cw ? "CW " : "", p->w ? "WSPR " : "", p->f8 ? "FT8 " : "", p->f4 ? "FT4 " : "");
                if (p->ap && o2 > 1 && o2 < (int) sizeof(iqs) - 8) o2 += snprintf(iqs + o2 - 1, sizeof(iqs) - (size_t) o2 + 1, "APRS)") - 1;
            }
            for (char *q = strstr(iqs, " )"); q; q = strstr(iqs, " )")) memmove(q, q + 1, strlen(q));
            fprintf(stderr, "Skimming %d slice(s)%s%s%s%s.%s\n", n - nv, n - nv ? ": " : "", n - nv ? mix : "",
                    niqp ? "; IQ streams: " : "", iqs,
                    nw + nv ? " The first full WSPR slot starts at the next even UTC minute." : "");
        }
        session_ok = true;
        // Amplifier band data: a CAT/BCD cable set to "TX Slice" reports the TX slice's frequency, and a band-switched
        // amp (a band-switched amplifier) picks its band and antenna from it. OctoSkim's slices are opened with tx=0; without a
        // TX slice the radio reports some other slice (VE6KDX's amp went to 6 m). If the user picked a band, make that
        // slice the TX slice. OctoSkim never transmits.
        amp_apply();
        // Zoom each slice's panadapter onto the 200 Hz WSPR window (audio 1400-1600 Hz = dial + 1.5 kHz). Sent again
        // here because SmartSDR can re-centre a panadapter when it adds its own slice to it.
        if (g.run_cfg.pan_zoom_khz > 0) {
            for (int i = 0; i < n; ++i) {
                pthread_mutex_lock(&g.disc_lock);
                const uint32_t pan = g.ch[i].slice_idx >= 0 && !g.ch[i].aprs ? g.slices[g.ch[i].slice_idx].pan : 0;
                pthread_mutex_unlock(&g.disc_lock);
                // Centre on the frequency OctoSkim tuned, not on what the radio reports: right after start-up the radio
                // can still report the slice's old frequency (VE6KDX's 10 m slice, 13-Dec: 28.0755 from the previous
                // run), and a panadapter centred there drags the slice back to it.
                const int64_t want = g.ch[i].slice_idx >= 0 ? atomic_load(&g.want_hz[g.ch[i].slice_idx]) : 0;
                const int64_t dial = want > 0 ? want : atomic_load(&g.ch[i].dial_hz);
                if (pan && dial > 0)
                    flex_api_send(&g.api, "display pan set 0x%08X center=%.6f bandwidth=%.6f", pan,
                                  (double) dial / 1e6 + 0.0015, zoom_bw_mhz(g.run_cfg.pan_zoom_khz));
            }
        }
        setup_iq(); // after the zoom, so a CW band's panadapter ends up as wide as its IQ stream
        int niq_ok = 0, nsl = 0;
        for (int k = 0; k < iq_count(); ++k) niq_ok += iq_get(k)->stream_id != 0;
        for (int i = 0; i < atomic_load(&g.nch); ++i) nsl += g.ch[i].slice_idx >= 0;
        if (niqp && niq_ok < niqp)
            state_set_run(RS_RUNNING, "Skimming %d slice%s and %d of %d IQ streams (the radio refused %d: see Status)",
                          nsl, nsl == 1 ? "" : "s", niq_ok, niqp, niqp - niq_ok);
    }

    // Keep each slice on its DAX channel: if it is changed in SmartSDR, put it back.
    uint64_t last_pk = 0;
    double last_check = now_s();
    long long last_err = udp_rcvbuf_errors();
    uint64_t prev_pk[MAX_CHANNELS] = {0}, prev_lost[MAX_CHANNELS] = {0}, prev_gaps[MAX_CHANNELS] = {0};
    uint64_t prev_tsm[MAX_CHANNELS] = {0}, prev_tsj[MAX_CHANNELS] = {0}, prev_clr[MAX_CHANNELS] = {0};
    for (int tick = 0; !session_should_end(); ++tick) {
        sleep_ms(250);
        if (atomic_exchange(&g.live_change, false)) {
            pthread_mutex_lock(&g.cfg_lock);
            const struct config nw = g.live_cfg, od = g.live_old;
            pthread_mutex_unlock(&g.cfg_lock);
            if (!cfg->manage_slices || !apply_live(&nw, &od)) atomic_store(&g.restart, true);
        }
        if (atomic_exchange(&g.swap_req, false)) {
            pthread_mutex_lock(&g.cfg_lock);
            const struct config nw = g.swap_cfg;
            pthread_mutex_unlock(&g.cfg_lock);
            if (!cfg->manage_slices || !swap_in_place(&nw)) {
                atomic_fetch_add(&g.swaps_restarted, 1);
                atomic_store(&g.restart, true);
            } else amp_apply(); // the amp's band may have moved with the set, or its slice was retuned
        }
        fix_moved_slices();
        if (tick % 20 == 10) fix_pan_gain();
        if (tick % 10 == 5) fix_iq_pan_ant();
        if (!cfg->manage_slices && tick % 60 == 59 && follow_set_changed(cfg)) {
            // The operator opened, closed or retuned a slice: set up again with the new set (0.34.1)
            fprintf(stderr, "[slices] your slices changed in SmartSDR: setting up again\n");
            atomic_store(&g.restart, true);
        }
        if (tick % 240 == 239) { // once a minute: is all the audio arriving?
            const int n = atomic_load(&g.nch);
            uint64_t pk = 0;
            for (int i = 0; i < n; ++i) pk += g.ch[i].packets;
            // The loop's "minute" runs a little long (sleeps plus work), so scale by the real time that passed.
            const double t_now = now_s(), span = t_now - last_check > 1.0 ? t_now - last_check : 60.0;
            last_check = t_now;
            const double expect = n * (DAX_RATE / 128.0) * span;
            const double pct = last_pk ? 100.0 * (double) (pk - last_pk) / expect : 100.0;
            const long long err = udp_rcvbuf_errors();
            if (last_pk && pct < 97.0) {
                const long long lost = (long long) (expect - (double) (pk - last_pk));
                if (err >= 0 && last_err >= 0)
                    fprintf(stderr, "[udp] only %.0f%% of the expected audio packets arrived in the last minute: about %lld "
                                    "missing, %lld of them dropped by this PC's receive buffer\n",
                            pct, lost, err - last_err);
                else fprintf(stderr, "[udp] only %.0f%% of the expected audio packets arrived in the last minute\n", pct);
            }
            if (last_pk && pct < 97.0) {
                // Per slice: packets received and what the radio's packet counter says went missing. If the counter
                // shows (almost) no gaps, the radio is sending fewer packets, not losing them on the way.
                char line[512];
                int o = snprintf(line, sizeof(line), "[udp] per slice (got / counter-gap lost / gaps):");
                for (int i = 0; i < n && o < (int) sizeof(line) - 40; ++i) {
                    const struct channel *c = &g.ch[i];
                    o += snprintf(line + o, sizeof(line) - (size_t) o, " %c %llu/%llu/%llu", c->letter,
                                  (unsigned long long) (c->packets - prev_pk[i]),
                                  (unsigned long long) (c->seq_lost - prev_lost[i]),
                                  (unsigned long long) (c->seq_gaps - prev_gaps[i]));
                }
                fprintf(stderr, "%s (expected %.0f each)\n", line, DAX_RATE / 128.0 * span);
                // Do the radio's timestamps show where audio is missing? (ms skipped / skips / clock resets)
                o = snprintf(line, sizeof(line), "[udp] per slice spacing (ms skipped / skips / re-anchors):");
                for (int i = 0; i < n && o < (int) sizeof(line) - 40; ++i) {
                    const struct channel *c = &g.ch[i];
                    o += snprintf(line + o, sizeof(line) - (size_t) o, " %c %llu/%llu/%llu", c->letter,
                                  (unsigned long long) ((c->ts_missing - prev_tsm[i]) * 1000 / DAX_RATE),
                                  (unsigned long long) (c->ts_jumps - prev_tsj[i]),
                                  (unsigned long long) (c->clk_resets - prev_clr[i]));
                }
                fprintf(stderr, "%s | slice %c so far: %llu of %llu packets spaced by the packet counter (timestamps unusable), "
                        "%llu runs of 16 lost packets filled in, %llu without timestamps, %llu odd fractions\n", line, g.ch[0].letter,
                        (unsigned long long) g.ch[0].by_count, (unsigned long long) g.ch[0].packets,
                        (unsigned long long) g.ch[0].wrap_fixes,
                        (unsigned long long) g.ch[0].pc_timed, (unsigned long long) g.ch[0].frac_bad);
            }
            if (last_pk && n > 0) {
                // Worst slice this minute, for the Status page's "Radio load" (worst audio over the last hour).
                int worst = 1000;
                for (int i = 0; i < n; ++i) {
                    const double got = (double) (g.ch[i].packets - prev_pk[i]) * 60.0 / span;
                    int pm = (int) llround(got / (DAX_RATE * 60.0 / 128.0) * 1000.0);
                    if (pm > 1000) pm = 1000;
                    if (pm < worst) worst = pm;
                }
                const int pos = atomic_load(&g.load_pos);
                atomic_store(&g.load_hist[pos % 60], worst);
                atomic_store(&g.load_pos, (pos + 1) % 60);
            }
            for (int i = 0; i < n; ++i) {
                if (last_pk) {
                    atomic_store(&g.ch[i].pk_last_min, llround((double) (g.ch[i].packets - prev_pk[i]) * 60.0 / span));
                    atomic_store(&g.ch[i].lost_last_min, llround((double) (g.ch[i].seq_lost - prev_lost[i]) * 60.0 / span));
                }
                prev_pk[i] = g.ch[i].packets;
                prev_lost[i] = g.ch[i].seq_lost;
                prev_gaps[i] = g.ch[i].seq_gaps;
                prev_tsm[i] = g.ch[i].ts_missing;
                prev_tsj[i] = g.ch[i].ts_jumps;
                prev_clr[i] = g.ch[i].clk_resets;
            }
            last_pk = pk;
            last_err = err;
        }
        if (tick % 8) continue;
        iq_tick(now_s());
        wf_tick(now_s());
#ifdef HAVE_CW
        cw_start_streams();
#endif
        const int n = atomic_load(&g.nch);
        for (int i = 0; i < n; ++i) {
            struct channel *c = &g.ch[i];
            if (!c->stream_id || c->dax_ch <= 0) continue;
            pthread_mutex_lock(&g.disc_lock);
            const struct slice_info *si = &g.slices[c->slice_idx];
            const bool moved = si->seen && si->in_use && si->dax != c->dax_ch;
            const int now_dax = si->dax;
            pthread_mutex_unlock(&g.disc_lock);
            if (moved) {
                fprintf(stderr, "[slice %c] DAX changed to %d in SmartSDR, setting it back to DAX %d\n", c->letter,
                        now_dax, c->dax_ch);
                flex_api_send(&g.api, "slice set %d dax=%d", c->slice_idx, c->dax_ch);
                pthread_mutex_lock(&g.disc_lock);
                g.slices[c->slice_idx].dax = c->dax_ch; // don't resend until the radio reports another change
                pthread_mutex_unlock(&g.disc_lock);
            }
        }
    }

out:
    if (g.ping_started) {
        atomic_store(&g.pinging, false);
        pthread_join(g.ping_thr, NULL);
        g.ping_started = false;
    }
    if (atomic_load(&g.api.closed)) {
        retry = true;
        state_set_run(RS_RECONNECTING, "Lost the connection to the radio. Reconnecting.");
    } else {
        teardown();
    }
    if (threads) {
        atomic_store(&g.running, false);
        pthread_mutex_lock(&g.job_lock);
        pthread_cond_broadcast(&g.job_cond);
        pthread_mutex_unlock(&g.job_lock);
        pthread_join(udp_thr, NULL);
        pthread_join(asm_thr, NULL);
        for (int i = 0; i <= ndec + 1; ++i) pthread_join(dec_thr[i], NULL);
    }
    if (g.iq_udp_started) {
        atomic_store(&g.running, false);
        pthread_join(g.iq_udp_thr, NULL);
        g.iq_udp_started = false;
    }
    if (g.iq_udp_fd >= 0) sock_close(g.iq_udp_fd);
    g.iq_udp_fd = -1;
#ifdef HAVE_CW
    cw_stop_streams();
#endif
    iq_session_end();
    if (g.iq_api_open) {
        flex_api_close(&g.iq_api);
        g.iq_api_open = false;
    }
    iq_ctl = NULL;
    flex_api_close(&g.api);
    if (g.udp_fd >= 0) sock_close(g.udp_fd);
    g.udp_fd = -1;
    const int nch = atomic_load(&g.nch);
    atomic_store(&g.nch, 0);
    for (int i = 0; i < nch; ++i) {
        rb_free(&g.ch[i].rb);
        slot_assembler_free(&g.ch[i].sa);
        lf_free(&g.ch[i]);
#ifdef HAVE_CW
        ftx_audio_stop(g.ch[i].ftxa);
        g.ch[i].ftxa = NULL;
#endif
        free(g.ch[i].job_buf);
        g.ch[i].job_buf = NULL;
        free(g.ch[i].job_orphan); // decoders have stopped by now
        g.ch[i].job_orphan = NULL;
        ddc_free(g.ch[i].ddc);
        g.ch[i].ddc = NULL;
    }
    state_clear_slices();
    return retry;
}

