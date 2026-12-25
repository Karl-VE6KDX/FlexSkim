// SPDX-License-Identifier: GPL-3.0-or-later
/// @file app.h
/// @brief OctoSkim's shared program state (struct app g, channels) and the functions the main.c parts share.
#pragma once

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
#include "outfeed.h"
#include "sched.h"
#endif
#include "aprs.h"
#include "decoder.h"
#include "sched.h"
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


#define MAX_CHANNELS 12        // 8 slices + WSPR taken from up to 4 IQ streams
#define MAX_DECODES 64
#define DAX_RATE 24000          // reduced-bandwidth DAX (see vita49.h)
#define RING_BLOCKS 1024        // 1024 blocks x 64 samples at 12 kHz = ~5.5 s of slack per slice
#define SPOT_LIFETIME_S 900
#define RECONNECT_S 15

/// FST4 or FST4W on a 630/2200 m slice: its own period assembler and decode job (the FST4 worker thread).
struct channel;
struct lfjob {
    struct channel *c;
    int period;                 // 0 = off
    bool w;                     // FST4W (else FST4)
    struct slot_assembler sa;   // assembler thread
    int64_t first_full;         // periods before this one started before OctoSkim did
    float *buf;                 // job, guarded by g.job_lock
    size_t n;
    int64_t slot, dial;
    bool ready, busy;
};

struct channel {
    _Atomic bool paused;        // being retuned to another band (0.37.0): the threads leave it alone
    bool idle;                  // a WSPR-from-IQ channel whose stream has no WSPR in this band set
    char letter;                // Slice letter as shown in SmartSDR (A..H)
    int slice_idx;              // Radio's slice index
    int dax_ch;
    uint32_t stream_id;
    int64_t first_full_slot;    // slots before this one are partial by design (started mid-slot)
    _Atomic int64_t dial_hz;
    _Atomic int64_t dial_changed_at; // UNIX seconds of the last retune, to discard slots that span a QSY

    struct decimator dec;       // UDP thread only
    double next_t;              // Host-clock fallback time base (UDP thread only)
    double clk_off;             // PC clock minus radio clock + smallest network delay, s (UDP thread only)
    double clk_used;            // the offset the audio is placed with; steps only on a 20 ms move (UDP thread only)
    bool clk_used_set;
    bool clk_off_set;
    uint64_t packets;
    int last_count;             // VITA 4-bit packet counter of the previous packet, -1 = none yet (UDP thread)
    uint64_t seq_lost;          // packets missing according to the counter (UDP thread writes, minute log reads)
    uint64_t seq_gaps;          // how many separate gaps those were
    double ts_next;             // radio time the next packet should carry if none is missing (UDP thread)
    uint64_t ts_jumps;          // packets whose radio timestamp skipped ahead (audio missing at that point)
    uint64_t ts_missing;        // samples skipped according to the timestamps
    uint64_t clk_resets;        // times the PC/radio clock offset was reset (a jump of more than 0.5 s)
    uint64_t pc_timed;          // packets timed by the PC clock because the radio's timestamp was missing or absurd
    unsigned last_gap;          // packets missing before this one by the VITA counter
    double prev_dur;            // previous packet's length (s)
    uint64_t frac_bad;          // packets whose fractional timestamp was a second or more (unexpected unit)
    bool ts_have;               // ts_last_* valid (UDP thread)
    uint32_t ts_last_int;       // previous packet's integer timestamp
    uint64_t ts_last_frac;      // previous packet's fractional timestamp
    double stream_t;            // audio time of this packet on our own sample clock (seconds, arbitrary origin)
    uint64_t by_count;          // packets spaced by the packet counter because the timestamps didn't move sensibly
    unsigned resets_logged;     // clock-reset messages printed (capped)
    double late_since;          // PC time packets started arriving 50 ms+ later than the sample clock says (0 = not)
    double late_min;            // smallest lateness seen since then
    uint64_t wrap_fixes;        // runs of 16 lost packets added (losses the 4-bit counter can't see)
    _Atomic int64_t pk_last_min;   // packets received in the last full minute, -1 = not measured yet (Status page)
    _Atomic int64_t lost_last_min; // of those, missing according to the packet counter

    struct ring_buffer rb;
    struct slot_assembler sa;   // Assembler thread only
    bool no_wspr;               // 630/2200 m slice with WSPR unticked (FST4/FST4W only): WSPR slots aren't decoded
    struct lfjob lf[2];         // [0] FST4, [1] FST4W on a 630/2200 m slice (period 0 = off)
    int ftx_mode;               // 0 = WSPR, 8 = FT8, 4 = FT4 (from the slice's dial frequency at session start)
    uint8_t aprs;               // 1 = the 2 m APRS slice, 2 = HF APRS (slice or IQ): audio goes to the AFSK demodulator
    char ftx_bandname[8];       // "20" for an FT8/FT4 slice
    struct ftx_band *ftxa;      // FT8/FT4 decoder for this slice's audio (decoder threads, one job at a time)

    int iq_idx;                 // WSPR from IQ stream iq_idx (no slice; slice_idx = -1), else -1
    char iq_ant[8];             // that stream's antenna (Status page)
    char iq_band[8];            // its band ("20")
    struct ddc *ddc;            // IQ -> 12 kHz WSPR audio (IQ UDP thread)
    uint64_t iq_rem;            // audio samples not yet counted as a packet

    float *job_buf;             // Decode job, guarded by g.job_lock
    size_t job_n;
    int64_t job_slot;
    int64_t job_dial_hz;
    bool job_ready;
    bool job_busy;
    float *job_orphan;          // job_buf a retune left with the running WSPR decode, which frees it (0.37.0)
};

struct slice_info {
    bool seen;
    bool in_use;
    char letter;
    uint32_t client_handle;
    int64_t dial_hz;
    char mode[16];
    int dax;
    uint32_t pan;
    char rxant[16];
    bool tx;
};

struct app {
    // Settings
    pthread_mutex_t cfg_lock;
    struct config cfg;          // live settings (guarded by cfg_lock)
    struct config run_cfg;      // copy used by the current session
    char cfg_path[512];
    bool verbose;
    bool no_browser;            // --no-browser (Windows opens the page on start otherwise)
    const char *test_call;

    // Control
    _Atomic bool quit;
    _Atomic bool want_run;
    _Atomic bool restart;       // settings changed or Start pressed: end the session and start a new one
    _Atomic bool live_change;   // settings changed that the running session applies in place (0.35.0): live_cfg
    struct config live_cfg;     // the new settings (switched-off modules taken out), under cfg_lock
    // Band sets taking turns in a time slot (0.37.0): the scheduler asks the session to retune in place.
    _Atomic bool swap_req;      // swap_cfg is waiting for the session
    struct config swap_cfg;     // the new band set's settings (modules taken out), under cfg_lock
    _Atomic uint64_t swaps_done, swaps_restarted; // turns made in place / that needed a full set-up
    _Atomic uint64_t udp_gen, asm_gen, iq_gen;    // loop counters of the audio, assembler and IQ threads (channel_pause)
    struct config live_old;     // the settings they replace, the same way

    // Session
    struct flex_api api;
    int udp_fd;
    struct sockaddr_in radio_addr;
    bool use_udp_register;
    _Atomic bool running;       // session threads keep going while true

    pthread_mutex_t disc_lock;
    uint32_t gui_handle;
    char gui_uuid[64];
    char gui_station[64];
    int stations_seen;
    char station_list[512];
    struct slice_info slices[16];
    struct { uint32_t id, handle; bool alive; char ant[12]; int rfgain; bool has_rfgain; int gain_tries; int64_t gain_at; }
        radio_pans[32]; ///< panadapters the radio reported ("sub pan all"), with antenna and preamp (rfgain, dB)
    bool created[16];           // slices this session opened (and must close)
    bool muted[16];             // slices OctoSkim muted (unmuted again if left open)
    _Atomic int64_t want_hz[16]; // frequency OctoSkim tuned each of its slices to, 0 = not ours to hold
    char want_ant[16][16];      // antenna OctoSkim set on each of its slices, "" = none (session thread)
    char want_mode[16][8];      // mode OctoSkim set on each of its slices ("" = DIGU; the APRS slice is FM)
    int aprs_idx;               // radio slice index of the APRS slice, -1 = none
    bool prev_created[16];      // slices earlier sessions opened (closed again on a restart if still OctoSkim's)
    uint32_t prev_handle;       // OctoSkim's station handle in the previous session
    _Atomic bool fix_freq[16];  // the radio reported another frequency or mode: put it back (session thread)
    _Atomic bool fix_mode[16];
    int64_t fixed_at[16];       // last time OctoSkim put a slice back, UNIX s (session thread)
    int nfixes[16];
    char slice_extra[16][96];   // last logged RIT / DIGU offset text per slice (status thread)
    int rfg_lo, rfg_hi, rfg_step; // preamp range from "display pan rfgain_info" (step 0 = not asked yet)
    char slice_dsp[16][160];    // last logged AGC / noise-tool state per slice (status thread)
    _Atomic bool fix_dsp[16];   // a noise tool came back on one of OctoSkim's slices: switch it off again
    int ndspfix[16];
    _Atomic bool pinging;       // own-station mode: keep-alive pings running
    bool ping_started;
    pthread_t ping_thr;
    char profiles[1024];        // SmartSDR global profiles on the radio, '^'-separated (guarded by disc_lock)
    char profile_now[64];       // current global profile
    bool saved_layout;          // this session saved the "before" layout
    bool own_station;
    bool share_bound;           // Share the radio, but the radio refused OctoSkim a station of its own (multiFLEX off)           // this session signed in as station "OctoSkim" (standalone, or Share via multiFLEX)
    uint32_t pans[16];          // panadapters this session opened (and must close), 0 = none
    int npans;

    struct channel ch[MAX_CHANNELS];
    _Atomic int nch;
    int udp_port_now;           // the UDP port this session receives on
    struct flex_api iq_api;     // second connection, bound to the station, that owns the DAX IQ streams
    bool iq_api_open;
    int iq_udp_fd;              // its own UDP port: the radio won't give two clients the same IP/port
    pthread_t iq_udp_thr;
    bool iq_udp_started;
    _Atomic int64_t radio_clock_off_us; // PC minus radio clock (incl. shortest network delay), from slice 1's audio
    _Atomic int load_hist[60];  // worst slice's audio per minute, permille of expected, last hour; -1 = empty
    _Atomic int load_pos;

    pthread_mutex_t job_lock;
    pthread_cond_t job_cond;
};

extern struct app g;

static inline double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static inline void sleep_ms(int ms) {
    const struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (long) (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

static inline bool session_should_end(void) {
    return atomic_load(&g.quit) || !atomic_load(&g.want_run) || atomic_load(&g.restart) || atomic_load(&g.api.closed);
}

static inline struct channel *channel_by_slice(int idx) {
    const int n = atomic_load(&g.nch);
    for (int i = 0; i < n; ++i)
        if (g.ch[i].slice_idx == idx) return &g.ch[i];
    return NULL;
}

static inline struct channel *channel_by_stream(uint32_t id) {
    const int n = atomic_load(&g.nch);
    for (int i = 0; i < n; ++i)
        if (g.ch[i].stream_id == id && g.ch[i].slice_idx >= 0) return &g.ch[i];
    return NULL;
}

/// "slice A", or "IQ 20m" for WSPR taken from an IQ stream (log lines).
static inline const char *chan_name(const struct channel *c) {
    static _Thread_local char b[4][16];
    static _Thread_local int k;
    char *o = b[k++ & 3];
    if (c->iq_idx >= 0 && c->slice_idx < 0) snprintf(o, 16, "IQ %sm", c->iq_band);
    else snprintf(o, 16, "slice %c", c->letter);
    return o;
}

#define MIN_FILL 0.70 // WSPR still decodes with over a quarter of the 5 ms audio packets missing, a little weaker

struct iq_plan {
    char band[8];
    bool cw, w, f8, f4, ant_set, ap;
    bool ant_named; // CW band with its antenna named in cw_bands ("20/ANT2")
    double wmhz, f8mhz, f4mhz, apmhz; // ap: HF APRS from this stream (0.30.0)
    char ant[8];
};

// ---- shared functions (prototypes added below) ----
/// Takes new settings. Returns 1 if the running session applies them in place, 2 if it sets up again, else 0.
int apply_settings(const struct config *newcfg);
void aprs_apply(const struct config *c);
void *assembler_main(void *arg);
bool call_plausible(const char *call);
extern bool cli_verbose;
/// The settings with every switched-off module taken out (its slices, streams, uploads and connections).
struct config config_effective(const struct config *in);
struct config config_with_plan(const struct config *cfg, const struct plan *p);
void cw_start_streams(void);
void cw_stop_streams(void);
void ddc_free(struct ddc *d);
void *decoder_main(void *arg);
void dx_start(const struct config *c);
struct ag_input;
int ag_usage(struct ag_input *in, int max, char *serial, size_t serial_len);
extern char g_radio_serial[48];
void feeds_start(const struct config *c);
void *fst4_main(void *arg);
void ftx_clear(void);
void ftx_json(struct jbuf *j, int max);
extern char g_dir[512];
extern struct iq_plan iqp[IQ_MAX];
extern double aprs_hf_slice_mhz;
extern char left_out[200];
void lf_free(struct channel *c);
const char *lf_name(const struct lfjob *j, char *out, size_t n);
bool lf_setup(struct channel *c, int64_t dial_hz);
extern int niqp;
void on_ftx_decode(const struct ftx_decode *d, void *user);
void on_slot_complete(int64_t slot_start, const float *buf, size_t n, double fill, void *user);
void on_status(uint32_t from, int ntok, char **tok, void *user);
void plan_iq_bands(void);
/// The receivers a config needs, without touching the session: IQ streams into list, the rest left as cfg's slices.
void plan_receivers(struct config *cfg, struct iq_plan *list, int *nlist, double *aprs_slice_mhz);
void post_spot(const struct spot *sp_in);
bool run_session(void);
void save_slot_audio(int64_t dial, int64_t slot, const float *audio, size_t naudio, const char *sub, int period);
void *sched_main(void *arg);
void sched_state_json(char *out, size_t len);
/// "amp":{mhz, slice, note}: the amplifier band data OctoSkim set up (session.c, 0.38.0).
void amp_state_json(char *out, size_t len);
extern pthread_t sched_thr;
extern bool session_ok;
void *udp_main(void *arg);
long long udp_rcvbuf_errors(void);
void udp_register(void);
void web_handler(const struct http_request *req, struct http_response *resp);
void wspr_tap(void *user, const float *iq, size_t frames);
int wspr_threads_for(const struct config *cfg);
