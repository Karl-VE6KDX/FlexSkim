// SPDX-License-Identifier: GPL-3.0-or-later
/// @file ftxlog.c
/// @brief FT8/FT4/FST4 message log for the FT8/FT4 page, activity history, panadapter spots and feeds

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

#include "prio.h"
#include "config.h"
#ifdef HAVE_CW
#include "cw.h"
#include "ftx.h"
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
#include "compare.h"


#ifdef HAVE_CW
// ---------- FT8 / FT4 (from the same IQ streams) ----------
#define FTX_KEEP 600 // the page only shows the last 2 cycles per band and mode (VE6KDX, 13-Dec)
static struct ftx_rec {
    int64_t slot;
    char band[6], mode[8];
    double mhz;
    int snr;
    double dt;
    char text[40], call[16], grid[8];
    bool cq;
} ftx_log[FTX_KEEP];
static int ftx_head, ftx_n;
// FST4 (630/2200 m) comes once a minute or slower: its own list, so FT8 traffic can't push it out (0.28.0; with 4 FT8
// bands the shared list turned over in about 3 minutes).
#define FST_KEEP 300
static struct ftx_rec fst_log[FST_KEEP];
static int fst_head, fst_n;
/// Both lists, newest first (each list is in arrival order; merged by slot time). Returns the count.
static int ftx_merged(const struct ftx_rec **out) {
    int a = 0, b = 0, n = 0;
    while (a < ftx_n || b < fst_n) {
        const struct ftx_rec *x = a < ftx_n ? &ftx_log[(ftx_head - 1 - a + 2 * FTX_KEEP) % FTX_KEEP] : NULL;
        const struct ftx_rec *y = b < fst_n ? &fst_log[(fst_head - 1 - b + 2 * FST_KEEP) % FST_KEEP] : NULL;
        if (y && (!x || y->slot >= x->slot)) { out[n++] = y; b++; }
        else { out[n++] = x; a++; }
    }
    return n;
}
static uint64_t ftx_total;
static struct { char key[24]; int64_t t; } ftx_spotted[512]; // call+band+mode last spotted
// Activity per band and mode for the FT8/FT4 cards (VE6KDX, 15-Dec): decodes per 2-minute bucket over the last hour, and
// the calls heard in the last hour.
#define FTH_BUCKETS 30
#define FTH_CALLS 1024
static struct ftx_hist {
    char band[6], mode[8];
    int64_t bucket[FTH_BUCKETS]; // bucket number (time / 120) each count belongs to
    int count[FTH_BUCKETS];
    struct { char call[14]; int64_t t; } calls[FTH_CALLS];
} *ftx_hist;
static int ftx_nhist;
#define FTH_MAX 24

static void ftx_hist_add(const char *band, const char *mode, int64_t t, const char *call) {
    if (!ftx_hist) ftx_hist = calloc(FTH_MAX, sizeof(*ftx_hist));
    if (!ftx_hist) return;
    int k = 0;
    while (k < ftx_nhist && (strcmp(ftx_hist[k].band, band) || strcmp(ftx_hist[k].mode, mode))) ++k;
    if (k == ftx_nhist) {
        if (ftx_nhist >= FTH_MAX) return;
        snprintf(ftx_hist[k].band, sizeof(ftx_hist[k].band), "%s", band);
        snprintf(ftx_hist[k].mode, sizeof(ftx_hist[k].mode), "%s", mode);
        ftx_nhist++;
    }
    struct ftx_hist *h = &ftx_hist[k];
    const int64_t b = t / 120;
    const int i = (int) (b % FTH_BUCKETS);
    if (h->bucket[i] != b) h->bucket[i] = b, h->count[i] = 0;
    h->count[i]++;
    if (!call || !call[0]) return;
    // open addressing on the call; an entry older than an hour may be reused
    unsigned hsh = 5381;
    for (const char *q = call; *q; ++q) hsh = hsh * 33 + (unsigned char) *q;
    int reuse = -1;
    for (int n = 0; n < 64; ++n) {
        const int j = (int) ((hsh + (unsigned) n) % FTH_CALLS);
        if (!strcmp(h->calls[j].call, call)) { h->calls[j].t = t; return; }
        if (reuse < 0 && (!h->calls[j].call[0] || t - h->calls[j].t > 3600)) reuse = j;
        if (!h->calls[j].call[0]) break;
    }
    if (reuse >= 0) {
        snprintf(h->calls[reuse].call, sizeof(h->calls[reuse].call), "%s", call);
        h->calls[reuse].t = t;
    }
}
static pthread_mutex_t ftx_lock = PTHREAD_MUTEX_INITIALIZER;

bool call_plausible(const char *call);

/// True for a word in a decoded message that should be a callsign: letters and a digit, 3-11 characters, not a grid,
/// a report or a CQ modifier. Hashed calls ("<...>") aren't checked.
static bool ftx_call_word(const char *w) {
    const size_t n = strlen(w);
    if (n < 3 || n > 11 || w[0] == '<') return false;
    bool dig = false, alpha = false;
    for (size_t i = 0; i < n; ++i) {
        const char c = w[i];
        if (isdigit((unsigned char) c)) dig = true;
        else if (isupper((unsigned char) c)) alpha = true;
        else if (c != '/') return false;
    }
    if (!dig || !alpha) return false;
    if (n == 4 && w[0] >= 'A' && w[0] <= 'R' && w[1] >= 'A' && w[1] <= 'R' && isdigit((unsigned char) w[2]) && isdigit((unsigned char) w[3])) return false; // grid
    if (!strcmp(w, "RR73")) return false;
    return true;
}

/// A decode that can't be real (0.28.2; VE6KDX 18-Dec: "TU; J10BEN RC6LWP R 599 7280" on 630 m FST4-60). The deep FST4
/// and FT8 searches now and then turn noise into a message that passes the CRC. Dropped when a callsign in it has no
/// country (no ITU prefix: special-event calls and DXpeditions always use a real one, and cty.dat lists them), or when
/// an FST4 message is a contest exchange (RTTY Roundup "TU; ..." or "R 5x9"). Needs the country file; without it
/// nothing is dropped. Returns the reason, or NULL to keep.
static const char *ftx_suspect(const struct ftx_decode *d, char *why, size_t len) {
    const bool fst4 = !strncmp(d->mode, "FST4", 4);
    bool rst = false; // a contest report "5x9" as its own word
    for (const char *q = strstr(d->text, " 5"); q && !rst; q = strstr(q + 1, " 5"))
        rst = isdigit((unsigned char) q[2]) && q[3] == '9' && (q[4] == ' ' || !q[4]);
    if (fst4 && (!strncmp(d->text, "TU;", 3) || rst))
        return snprintf(why, len, "contest exchange on FST4"), why;
    if (dxcc_count() <= 0) return NULL;
    char t[64];
    snprintf(t, sizeof(t), "%s", d->text);
    char *sv = NULL;
    for (char *w = strtok_r(t, " ", &sv); w; w = strtok_r(NULL, " ", &sv)) {
        if (!ftx_call_word(w)) continue;
        const size_t n = strlen(w);
        if (n > 3 && (!strcmp(w + n - 3, "/MM") || !strcmp(w + n - 3, "/AM"))) continue; // no country, but real
        struct dxcc_info di;
        // Unknown to the file AND no prefix or listed call even starts like it (J1...): a new DXpedition or special
        // call (TX5S, 8J1RL) still shares its first two characters with something in the file.
        if (!dxcc_lookup(w, &di) && !dxcc_series_known(w)) return snprintf(why, len, "%s has no country", w), why;
    }
    return NULL;
}

void on_ftx_decode(const struct ftx_decode *d, void *user) {
    (void) user;
    {
        char why[48];
        if (ftx_suspect(d, why, sizeof(why))) {
            printf("[ftx] dropped %s %sm %+d dB \"%s\": %s (likely a false decode)\n", d->mode, d->band, d->snr_db, d->text, why);
            return;
        }
    }
    char hms[16];
    const time_t t = (time_t) d->slot;
    strftime(hms, sizeof(hms), "%H%M%S", gmtime(&t));
    printf("%s %s %-3s %4d %4.1f %11.6f %s\n", hms, d->mode, d->band, d->snr_db, d->dt_s, d->freq_mhz, d->text);
    bool spot = false;
    pthread_mutex_lock(&ftx_lock);
    struct ftx_rec *r;
    if (!strncmp(d->mode, "FST4", 4)) {
        r = &fst_log[fst_head];
        fst_head = (fst_head + 1) % FST_KEEP;
        if (fst_n < FST_KEEP) fst_n++;
    } else {
        r = &ftx_log[ftx_head];
        ftx_head = (ftx_head + 1) % FTX_KEEP;
        if (ftx_n < FTX_KEEP) ftx_n++;
    }
    ftx_total++;
    r->slot = d->slot;
    snprintf(r->band, sizeof(r->band), "%s", d->band);
    snprintf(r->mode, sizeof(r->mode), "%s", d->mode);
    r->mhz = d->freq_mhz;
    r->snr = d->snr_db;
    r->dt = d->dt_s;
    snprintf(r->text, sizeof(r->text), "%s", d->text);
    snprintf(r->call, sizeof(r->call), "%s", d->call);
    snprintf(r->grid, sizeof(r->grid), "%s", d->grid);
    r->cq = d->cq;
    ftx_hist_add(d->band, d->mode, d->slot, call_plausible(d->call) ? d->call : "");
    // A panadapter spot per station, at most every 10 minutes per band and mode (FT8 alone gives 40 a slot).
    if (d->call[0] && call_plausible(d->call)) {
        char key[24];
        snprintf(key, sizeof(key), "%s/%s/%s", d->call, d->band, d->mode);
        int free_i = -1, old_i = 0, hit = -1;
        for (int i = 0; i < 512; ++i) {
            if (!ftx_spotted[i].key[0]) { if (free_i < 0) free_i = i; continue; }
            if (strcmp(ftx_spotted[i].key, key) == 0) hit = i;
            if (ftx_spotted[i].t < ftx_spotted[old_i].t) old_i = i;
        }
        if (hit >= 0 && d->slot - ftx_spotted[hit].t < 600) spot = false;
        else {
            const int k = hit >= 0 ? hit : free_i >= 0 ? free_i : old_i;
            snprintf(ftx_spotted[k].key, sizeof(ftx_spotted[k].key), "%s", key);
            ftx_spotted[k].t = d->slot;
            spot = true;
        }
    }
    pthread_mutex_unlock(&ftx_lock);
    fflush(stdout);
    if (d->call[0] && call_plausible(d->call))
        spotlist_add(SL_FT, d->call, d->freq_mhz, d->mode, d->snr_db, NULL, d->cq ? "CQ" : "", d->grid, d->slot);
    if (d->call[0] && call_plausible(d->call))
        outfeed_ftx_decode(d->band, d->mode, d->slot, d->freq_mhz, d->audio_hz, d->snr_db, d->dt_s, d->text, d->call, d->grid);
    else
        outfeed_ftx_decode(d->band, d->mode, d->slot, d->freq_mhz, d->audio_hz, d->snr_db, d->dt_s, d->text, "", "");
    if (spot) outfeed_ftx_spot(d->mode, d->freq_mhz, d->call, d->snr_db, d->cq, d->slot);
    if (spot) {
        char info[24];
        snprintf(info, sizeof(info), "%s%s%s", d->grid[0] ? d->grid : "", d->grid[0] && d->cq ? " " : "", d->cq ? "CQ" : "");
        const struct spot sp = {
            .rx_freq_mhz = d->freq_mhz,
            .callsign = d->call,
            .grid = info,
            .power_dbm = INT32_MIN,
            .snr_db = d->snr_db,
            .mode = d->mode,
            .timestamp = d->slot,
            .lifetime_s = SPOT_LIFETIME_S,
        };
        post_spot(&sp);
    }
}

void ftx_json(struct jbuf *j, int max) {
    pthread_mutex_lock(&ftx_lock);
    jbuf_kv_bool(j, "enabled", g.run_cfg.ftx);
    jbuf_kv_int(j, "total", (long long) ftx_total);
    jbuf_key(j, "bands");
    jbuf_raw(j, "[");
    for (int i = 0; i < iq_count(); ++i) {
        struct ftx_band *f = atomic_load(&iq_get(i)->ftx);
        if (!f) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", iq_get(i)->band);
        jbuf_kv_str(j, "modes", ftx_band_describe(f));
        jbuf_kv_str(j, "source", "iq");
        jbuf_item_end(j);
    }
    for (int i = 0; i < atomic_load(&g.nch); ++i) { // FST4 on 630/2200 m slices (0.26.0)
        const struct channel *c = &g.ch[i];
        if (!c->lf[0].period) continue;
        const int64_t dial = atomic_load(&c->dial_hz);
        char d[64];
        snprintf(d, sizeof(d), "Slice %c, %.4f MHz, FST4-%d", c->letter, dial / 1e6, c->lf[0].period);
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", dial < 300000 ? "2200" : "630");
        jbuf_kv_str(j, "modes", d);
        jbuf_kv_str(j, "source", "lf");
        jbuf_item_end(j);
    }
    for (int i = 0; i < atomic_load(&g.nch); ++i) { // FT8/FT4 slices
        const struct channel *c = &g.ch[i];
        if (!c->ftx_mode) continue;
        char d[48];
        snprintf(d, sizeof(d), "%s %.4f (slice %c)", c->ftx_mode == 8 ? "FT8" : "FT4", atomic_load(&c->dial_hz) / 1e6,
                 c->letter);
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", c->ftx_bandname);
        jbuf_kv_str(j, "modes", d);
        jbuf_kv_str(j, "source", "slice");
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_key(j, "decodes");
    jbuf_raw(j, "[");
    // Only the last two decode cycles of each band and mode: the newest slot, and the one before it.
    struct { char band[6], mode[8]; int64_t newest; } last[16];
    int nlast = 0;
    static const struct ftx_rec *all[FTX_KEEP + FST_KEEP]; // under ftx_lock
    const int nall = ftx_merged(all);
    for (int k = 0; k < nall; ++k) {
        const struct ftx_rec *r = all[k];
        int i = 0;
        while (i < nlast && (strcmp(last[i].band, r->band) || strcmp(last[i].mode, r->mode))) ++i;
        if (i == nlast && nlast < 16) {
            memcpy(last[i].band, r->band, sizeof(r->band));
            memcpy(last[i].mode, r->mode, sizeof(r->mode));
            last[i].newest = r->slot;
            nlast++;
        } else if (i < nlast && r->slot > last[i].newest) last[i].newest = r->slot;
    }
    for (int k = 0, shown = 0; k < nall && shown < max; ++k) { // newest first
        const struct ftx_rec *r = all[k];
        int i = 0;
        while (i < nlast && (strcmp(last[i].band, r->band) || strcmp(last[i].mode, r->mode))) ++i;
        // FST4 periods are long and few: keep its decodes for an hour
        const int64_t cycle = !strncmp(r->mode, "FST4", 4) ? 3600 : strcmp(r->mode, "FT4") == 0 ? 8 : 15;
        if (i < nlast && r->slot < last[i].newest - cycle) continue;
        shown++;
        jbuf_item_begin(j);
        jbuf_kv_int(j, "t", r->slot);
        jbuf_kv_str(j, "band", r->band);
        jbuf_kv_str(j, "mode", r->mode);
        jbuf_kv_num(j, "mhz", r->mhz, 6);
        jbuf_kv_int(j, "snr", r->snr);
        jbuf_kv_num(j, "dt", r->dt, 1);
        jbuf_kv_str(j, "text", r->text);
        jbuf_kv_str(j, "call", r->call);
        jbuf_kv_str(j, "grid", r->grid);
        jbuf_kv_bool(j, "cq", r->cq);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    // activity per band and mode: 30 two-minute buckets, oldest first, ending with the current one
    const int64_t now = (int64_t) time(NULL), bnow = now / 120;
    jbuf_kv_int(j, "hist_t0", (bnow - FTH_BUCKETS + 1) * 120);
    jbuf_key(j, "hist");
    jbuf_raw(j, "[");
    for (int k = 0; k < ftx_nhist; ++k) {
        const struct ftx_hist *h = &ftx_hist[k];
        char arr[FTH_BUCKETS * 6 + 4] = "[";
        long total = 0;
        for (int b = 0; b < FTH_BUCKETS; ++b) {
            const int64_t want = bnow - FTH_BUCKETS + 1 + b;
            const int i = (int) (want % FTH_BUCKETS), n = h->bucket[i] == want ? h->count[i] : 0;
            total += n;
            const size_t l = strlen(arr);
            snprintf(arr + l, sizeof(arr) - l, "%s%d", b ? "," : "", n);
        }
        strcat(arr, "]");
        int calls = 0;
        for (int c = 0; c < FTH_CALLS; ++c)
            if (h->calls[c].call[0] && now - h->calls[c].t <= 3600) calls++;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "band", h->band);
        jbuf_kv_str(j, "mode", h->mode);
        jbuf_kv_int(j, "decodes_hour", total);
        jbuf_kv_int(j, "calls_hour", calls);
        jbuf_key(j, "counts");
        jbuf_raw(j, arr);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&ftx_lock);
}

void ftx_clear(void) {
    pthread_mutex_lock(&ftx_lock);
    ftx_head = ftx_n = 0;
    fst_head = fst_n = 0;
    pthread_mutex_unlock(&ftx_lock);
}
#endif

/// Could this be a real callsign? WSPR's 50-bit check lets random noise through now and then, and those decodes come
/// out as calls no country issues. Checks the shape only: the base call (the longest part between slashes) is a
/// prefix of 1-3 characters with a letter in it that doesn't start with Q or 0, then a digit, then a 1-4 character
/// suffix ending in a letter. /P, /7, /B style additions and portable prefixes (EA8/G4XYZ) are allowed.
bool call_plausible(const char *call) {
    char buf[24];
    snprintf(buf, sizeof(buf), "%s", call);
    const char *base = NULL;
    size_t blen = 0;
    for (char *save = NULL, *t = strtok_r(buf, "/", &save); t; t = strtok_r(NULL, "/", &save))
        if (strlen(t) > blen) base = t, blen = strlen(t);
    if (!base || blen < 3 || blen > 7) return false;
    if (base[0] == 'Q' || base[0] == '0') return false;
    for (size_t i = 0; i < blen; ++i)
        if (!isupper((unsigned char) base[i]) && !isdigit((unsigned char) base[i])) return false;
    size_t d = blen; // just past the last digit: the call area
    while (d > 0 && !isdigit((unsigned char) base[d - 1])) --d;
    if (d == 0) return false;
    const size_t suffix = blen - d, prefix = d - 1;
    if (suffix < 1 || suffix > 4 || prefix < 1 || prefix > 3) return false;
    bool letter = false;
    for (size_t i = 0; i < prefix; ++i) letter |= isupper((unsigned char) base[i]) != 0;
    return letter;
}


/// "Save WSPR slot audio": writes one WSPR slot's 12 kHz audio as a 16-bit mono WAV, named like WSJT-X does
/// (YYMMDD_HHMM.wav), into <settings folder>/wspr_slots/<band>/, so the same slot can be decoded by WSJT-X's wsprd
/// and OctoSkim side by side. Keeps the newest WSPR_SLOTS_KEEP files per band (about 2.8 MB each).
#define WSPR_SLOTS_KEEP 180
/// One slot's audio as a WAV (WSJT-X naming) under wspr_slots/<band>[/<sub>]. sub: "" for WSPR, "FST4W-120" etc.
/// Keeps the newest WSPR_SLOTS_KEEP for 2-minute slots; longer slots keep the same 6 hours (at least 12 files).
void save_slot_audio(int64_t dial, int64_t slot, const float *audio, size_t naudio, const char *sub, int period) {
    char want[8];
    pthread_mutex_lock(&g.cfg_lock);
    snprintf(want, sizeof(want), "%s", g.cfg.save_wspr);
    pthread_mutex_unlock(&g.cfg_lock);
    if (!want[0] || dial <= 0 || naudio == 0) return;
    const char *band = dx_band_name(dx_band_of(dial / 1e6));
    if (strcasecmp(band, want)) return;
    size_t keep = WSPR_SLOTS_KEEP;
    if (period < 120) keep = 60; // APRS: 1-minute files, one hour kept
    if (period > 120) keep = (size_t) (WSPR_SLOTS_KEEP * 120 / period) < 12 ? 12 : (size_t) (WSPR_SLOTS_KEEP * 120 / period);
    char dir[700], path[760];
    snprintf(dir, sizeof(dir), "%s/wspr_slots", g_dir);
#ifdef _WIN32
    mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    snprintf(dir, sizeof(dir), "%s/wspr_slots/%s", g_dir, band);
#ifdef _WIN32
    mkdir(dir);
#else
    mkdir(dir, 0755);
#endif
    if (sub && sub[0]) {
        snprintf(dir, sizeof(dir), "%s/wspr_slots/%s/%s", g_dir, band, sub);
#ifdef _WIN32
        mkdir(dir);
#else
        mkdir(dir, 0755);
#endif
    }
    const time_t st = (time_t) slot;
    char name[32];
    strftime(name, sizeof(name), "%y%m%d_%H%M.wav", gmtime(&st));
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    float peak = 1e-12f;
    for (size_t i = 0; i < naudio; ++i) peak = fmaxf(peak, fabsf(audio[i]));
    const float k = 29000.0f / peak;
    const uint32_t n = (uint32_t) naudio, data = n * 2, rate = 12000;
    FILE *f = fopen(path, "wb");
    if (!f) {
        printf("[wav] can't write %s\n", path);
        return;
    }
    unsigned char h[44];
    memcpy(h, "RIFF", 4);
    const uint32_t v[] = {36 + data, 16, rate, rate * 2, data};
    #define PUT32(o, x) (h[o] = (x) & 255, h[o + 1] = ((x) >> 8) & 255, h[o + 2] = ((x) >> 16) & 255, h[o + 3] = (x) >> 24)
    PUT32(4, v[0]);
    memcpy(h + 8, "WAVEfmt ", 8);
    PUT32(16, v[1]);
    h[20] = 1, h[21] = 0, h[22] = 1, h[23] = 0; // PCM, mono
    PUT32(24, v[2]);
    PUT32(28, v[3]);
    h[32] = 2, h[33] = 0, h[34] = 16, h[35] = 0;
    memcpy(h + 36, "data", 4);
    PUT32(40, v[4]);
    #undef PUT32
    fwrite(h, 1, 44, f);
    int16_t buf[4096];
    for (size_t i = 0; i < naudio;) {
        size_t m = 0;
        for (; m < 4096 && i < naudio; ++m, ++i) buf[m] = (int16_t) lrintf(audio[i] * k);
        fwrite(buf, 2, m, f);
    }
    fclose(f);
    printf("[wav] saved %s %s slot audio to %s\n", band, sub && sub[0] ? sub : "WSPR", path);
    // keep the newest files: names sort by time
    DIR *d = opendir(dir);
    if (!d) return;
    char (*names)[32] = NULL;
    size_t nn = 0, cap = 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (strlen(e->d_name) != 15 || strcmp(e->d_name + 11, ".wav")) continue;
        if (nn == cap) {
            cap = cap ? cap * 2 : 256;
            void *p = realloc(names, cap * 32);
            if (!p) break;
            names = p;
        }
        snprintf(names[nn++], 32, "%s", e->d_name);
    }
    closedir(d);
    if (nn > keep) {
        qsort(names, nn, 32, (int (*)(const void *, const void *)) strcmp);
        for (size_t i = 0; i + keep < nn; ++i) {
            snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
            remove(path);
        }
    }
    free(names);
}

/// Number of WSPR decoder threads: the setting, or with 0 (auto) one less than the PC's CPU threads, 1 to 8. Each
/// thread decodes one band's slot; all WSPR slots end together, so with 6 bands and 6 threads they finish together.
int wspr_threads_for(const struct config *cfg) {
    if (cfg->wspr_threads > 0) return cfg->wspr_threads > 16 ? 16 : cfg->wspr_threads;
    int n = 1;
#ifdef _WIN32
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    n = (int) si.dwNumberOfProcessors;
#else
    n = (int) sysconf(_SC_NPROCESSORS_ONLN);
#endif
    // Half the CPU threads (0.34.1, was all but one): on a PC that also runs SmartSDR, every core busy decoding at the
    // even minute broke up SmartSDR's audio. Even 8 Deep WSPR bands on 4 threads finish well inside the 2 minutes.
    n /= 2;
    return n < 1 ? 1 : n > 8 ? 8 : n;
}

/// WSPR decoder threads (arg NULL) and the one FT8/FT4 worker (arg non-NULL): FT8 slots come every 15 s and must not
/// wait behind WSPR decodes, which can take many seconds each.
void *decoder_main(void *arg) {
    decoder_thread_priority();
    const bool ftx_worker = arg != NULL;
    struct decode_result results[MAX_DECODES];
    struct decode_result good[MAX_DECODES];
    pthread_mutex_lock(&g.job_lock);
    while (atomic_load(&g.running)) {
        struct channel *c = NULL;
        const int nch = atomic_load(&g.nch);
        for (int i = 0; i < nch && !c; ++i)
            if (g.ch[i].job_ready && (g.ch[i].ftx_mode != 0) == ftx_worker) c = &g.ch[i];
        if (!c) {
            pthread_cond_wait(&g.job_cond, &g.job_lock);
            continue;
        }
        c->job_ready = false;
        c->job_busy = true;
        // The job as it was handed over: a turn (0.37.0) may retune this channel while its WSPR slot decodes, and then
        // gives it a new job_buf, leaving this one in job_orphan for us to free.
        float *const jobbuf = c->job_buf;
        const size_t jn = c->job_n;
        const int64_t jslot = c->job_slot;
        const bool jftx = c->ftx_mode != 0;
        char jant[sizeof(c->iq_ant)];
        snprintf(jant, sizeof(jant), "%s", c->slice_idx >= 0 ? g.want_ant[c->slice_idx] : c->iq_ant);
        pthread_mutex_unlock(&g.job_lock);

        const int64_t dial = c->job_dial_hz;
#ifdef HAVE_CW
        if (jftx) { // FT8/FT4 slice: decodes go to the FT8/FT4 tab, spots and feeds via on_ftx_decode
            if (getenv("FTX_DUMP")) { // tests: the captured 12 kHz audio, one file per slice
                char fn[64];
                snprintf(fn, sizeof(fn), "%s-%c.f32", getenv("FTX_DUMP"), c->letter);
                FILE *df = fopen(fn, "ab");
                if (df) { fwrite(c->job_buf, sizeof(float), c->job_n, df); fclose(df); }
            }
            const int k = dial > 0 ? ftx_audio_decode(c->ftxa, c->job_buf, c->job_n, c->job_slot, dial / 1e6) : 0;
            state_slice_slot((int) (c - g.ch), c->job_slot, k, -1.0);
            pthread_mutex_lock(&g.job_lock);
            c->job_busy = false;
            continue;
        }
#endif
        save_slot_audio(dial, jslot, jobbuf, jn, "", 120);
        const int nres = decoder_run(MODE_WSPR, jobbuf, jn, results, MAX_DECODES);
        int ngood = 0, nbogus = 0;
        char hhmm[8];
        const time_t st = (time_t) jslot;
        strftime(hhmm, sizeof(hhmm), "%H%M", gmtime(&st));
        for (int i = 0; i < nres && dial > 0; ++i) {
            const struct decode_result *r = &results[i];
            // An empty or "<...>" callsign is a hashed (type 2/3) message whose callsign we haven't learned yet.
            // Print it, but don't spot or upload it: the radio rejects an empty callsign and it tells WSPRnet nothing.
            const bool reportable = r->callsign[0] && r->callsign[0] != '<';
            const double rf = (dial + r->audio_freq_hz) / 1e6;
            if (reportable && !call_plausible(r->callsign)) {
                // Noise that passed WSPR's check (another station, 13-Dec: 0X4PEI, 014AJJ, Q66VFY, Q76CFU). It would show as a
                // record "furthest" or "km per watt", so it goes nowhere but this line.
                printf("%s %c %4d %5.1f %11.6f %3d  %-10s %-6s  (not a possible callsign, ignored)\n", hhmm, c->letter,
                       r->snr_db, r->dt_s, rf, r->drift_hz, r->callsign, r->grid);
                nbogus++;
                continue;
            }
            if (reportable) {
                good[ngood++] = *r;
                const struct spot sp = {
                    .rx_freq_mhz = rf,
                    .callsign = r->callsign,
                    .grid = r->grid,
                    .power_dbm = r->power_dbm,
                    .snr_db = r->snr_db,
                    .mode = "WSPR",
                    .timestamp = jslot,
                    .lifetime_s = SPOT_LIFETIME_S,
                };
                post_spot(&sp);
                char pw[16] = "";
                if (r->power_dbm != INT32_MIN) snprintf(pw, sizeof(pw), "%ddBm", r->power_dbm);
                spotlist_add(SL_WSPR, r->callsign, rf, "WSPR", r->snr_db, NULL, pw, r->grid, jslot);
                { // antenna comparison (0.37.0): the band and antenna it was heard on
                    const char *b = iq_band_of(dial / 1e6);
                    const char *ant = jant;
                    char lb[8] = "";
                    if (!b && dial > 400000 && dial < 500000) b = "630";
                    if (!b && dial > 130000 && dial < 140000) b = "2200";
                    snprintf(lb, sizeof(lb), "%s", b ? b : "");
                    compare_add(jslot, lb, ant, r->callsign, r->snr_db);
                }
            }
            struct decode_entry e = {
                .slot = jslot, .letter = c->letter, .dial_hz = dial, .freq_mhz = rf, .snr = r->snr_db,
                .dt = r->dt_s, .drift = r->drift_hz, .dbm = r->power_dbm, .reported = reportable,
            };
            snprintf(e.call, sizeof(e.call), "%.15s", r->callsign[0] ? r->callsign : "?");
            snprintf(e.grid, sizeof(e.grid), "%s", r->grid);
            state_add_decode(&e);

            char pwr[16] = "";
            if (r->power_dbm != INT32_MIN) snprintf(pwr, sizeof(pwr), "%d", r->power_dbm);
            // One line per decode on stdout, WSJT-X style: UTC slice SNR DT Freq(MHz) Drift Call Grid dBm
            printf("%s %c %4d %5.1f %11.6f %3d  %-10s %-6s %s%s\n", hhmm, c->letter, r->snr_db, r->dt_s, rf,
                   r->drift_hz, e.call, r->grid, pwr, reportable ? "" : "  (hashed call, not reported)");
        }
        fflush(stdout);
        if (g.run_cfg.upload && nres >= 0) wsprnet_report(jslot, dial, good, ngood);
        const int nkept = nres < 0 ? 0 : nres - nbogus;
        state_slice_slot((int) (c - g.ch), jslot, nkept, -1.0);
        fprintf(stderr, "[%s] %d decode(s) at %.6f MHz\n", chan_name(c), nkept, dial / 1e6);

        if (g.test_call && dial > 0) {
            const struct spot sp = {
                .rx_freq_mhz = (dial + 1500.0) / 1e6, // centre of the WSPR audio window
                .callsign = g.test_call,
                .grid = "AA00",
                .power_dbm = 23,
                .snr_db = -20,
                .mode = "WSPR",
                .timestamp = jslot,
                .lifetime_s = 600,
            };
            post_spot(&sp);
        }

        pthread_mutex_lock(&g.job_lock);
        if (c->job_orphan == jobbuf) free(jobbuf), c->job_orphan = NULL;
        c->job_busy = false;
    }
    pthread_mutex_unlock(&g.job_lock);
    return NULL;
}

