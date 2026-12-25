// SPDX-License-Identifier: GPL-3.0-or-later
/// @file webapi.c
/// @brief Web API: /api/* handlers, settings changes, support report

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
#include "compare.h"
#endif
#include "decoder.h"
#include "decoder_fst4.h"
#include "flex_api.h"
#include "httpd.h"
#include "iq.h"
#include "scp.h"
#include "json.h"
#include "sha256.h"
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

// ****************************************
// Web API
// ****************************************

static void free_wrapper(void *p) { free(p); }

#ifndef _WIN32
/// Reads the first line of a small /proc or /sys file. Returns false if it can't.
static bool read_line_file(const char *path, char *out, size_t len) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    const bool ok = fgets(out, (int) len, f) != NULL;
    fclose(f);
    if (ok) out[strcspn(out, "\n")] = '\0';
    return ok;
}
#endif

/// OctoSkim's own CPU use (share of the whole PC, since the last call) and memory.
static void process_json(struct jbuf *j) {
    static double prev_cpu_s = -1, prev_wall = 0;
    double cpu_s = -1, mem_mb = -1;
    int ncpu = 1;
#ifdef _WIN32
    FILETIME c, e, k, u;
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u))
        cpu_s = ((((ULONGLONG) k.dwHighDateTime << 32) | k.dwLowDateTime) +
                 (((ULONGLONG) u.dwHighDateTime << 32) | u.dwLowDateTime)) / 1e7;
    PROCESS_MEMORY_COUNTERS pmc = {.cb = sizeof(pmc)};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc))) mem_mb = pmc.WorkingSetSize / 1048576.0;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    ncpu = (int) si.dwNumberOfProcessors;
#else
    FILE *f = fopen("/proc/self/stat", "r");
    if (f) {
        char buf[1024];
        if (fgets(buf, sizeof(buf), f)) {
            const char *p = strrchr(buf, ')'); // fields after the command name
            unsigned long ut = 0, st = 0;
            if (p && sscanf(p + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) == 2)
                cpu_s = (double) (ut + st) / (double) sysconf(_SC_CLK_TCK);
        }
        fclose(f);
    }
    f = fopen("/proc/self/status", "r");
    if (f) {
        char line[256];
        long kb;
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "VmRSS: %ld kB", &kb) == 1) mem_mb = kb / 1024.0;
        fclose(f);
    }
    ncpu = (int) sysconf(_SC_NPROCESSORS_ONLN);
#endif
    const double wall = now_s();
    // Measured over at least 3 s, and the last figure is always sent: two pages asking within a moment of each other
    // used to get no figure (the Status bar vanished), and Windows counts CPU time in coarse steps (0.28.1).
    static double last_pct = -1;
    if (cpu_s >= 0 && prev_cpu_s >= 0 && wall - prev_wall >= 3.0 && ncpu > 0) {
        last_pct = 100.0 * (cpu_s - prev_cpu_s) / (wall - prev_wall) / ncpu;
        if (last_pct < 0) last_pct = 0;
    }
    if (last_pct >= 0) jbuf_kv_num(j, "proc_cpu_pct", last_pct, 1);
    if (cpu_s >= 0) jbuf_kv_num(j, "proc_cpu_total_s", cpu_s, 0);
    if (cpu_s >= 0 && (prev_cpu_s < 0 || wall - prev_wall >= 3.0)) {
        prev_cpu_s = cpu_s;
        prev_wall = wall;
    }
    if (mem_mb >= 0) jbuf_kv_num(j, "proc_mem_mb", mem_mb, 0);
}

/// The PC OctoSkim runs on: load, memory, CPU temperature, clock sync, uptime.
static void host_json(struct jbuf *j) {
    char line[256];
    jbuf_raw(j, "{");
#ifdef _WIN32
    if (gethostname(line, sizeof(line)) == 0) jbuf_kv_str(j, "hostname", line);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    jbuf_kv_int(j, "cpus", si.dwNumberOfProcessors);
    jbuf_kv_int(j, "uptime", (long long) (GetTickCount64() / 1000));
    MEMORYSTATUSEX ms = {.dwLength = sizeof(ms)};
    if (GlobalMemoryStatusEx(&ms)) {
        jbuf_kv_int(j, "mem_total_mb", (long long) (ms.ullTotalPhys / (1024 * 1024)));
        jbuf_kv_int(j, "mem_avail_mb", (long long) (ms.ullAvailPhys / (1024 * 1024)));
    }
    static ULONGLONG prev_idle, prev_total;
    FILETIME fi, fk, fu;
    if (GetSystemTimes(&fi, &fk, &fu)) { // CPU use since the last look (the page asks every few seconds)
        const ULONGLONG idle = ((ULONGLONG) fi.dwHighDateTime << 32) | fi.dwLowDateTime;
        const ULONGLONG total = (((ULONGLONG) fk.dwHighDateTime << 32) | fk.dwLowDateTime) +
                                (((ULONGLONG) fu.dwHighDateTime << 32) | fu.dwLowDateTime);
        if (prev_total && total > prev_total)
            jbuf_kv_num(j, "cpu_pct", 100.0 * (1.0 - (double) (idle - prev_idle) / (double) (total - prev_total)), 0);
        prev_idle = idle;
        prev_total = total;
    }
    jbuf_kv_str(j, "os", "Windows");
    process_json(j);
    jbuf_raw(j, "}");
#else
    if (gethostname(line, sizeof(line)) == 0) jbuf_kv_str(j, "hostname", line);
    if (read_line_file("/proc/loadavg", line, sizeof(line))) {
        double l1 = 0, l5 = 0, l15 = 0;
        if (sscanf(line, "%lf %lf %lf", &l1, &l5, &l15) == 3) {
            jbuf_kv_num(j, "load1", l1, 2);
            jbuf_kv_num(j, "load5", l5, 2);
            jbuf_kv_num(j, "load15", l15, 2);
        }
    }
    jbuf_kv_int(j, "cpus", sysconf(_SC_NPROCESSORS_ONLN));
    if (read_line_file("/proc/stat", line, sizeof(line))) { // whole-PC CPU use since the last look
        static unsigned long long prev_idle, prev_total;
        unsigned long long v[8] = {0};
        if (sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6],
                   &v[7]) >= 4) {
            unsigned long long total = 0;
            for (int i = 0; i < 8; ++i) total += v[i];
            const unsigned long long idle = v[3] + v[4];
            if (prev_total && total > prev_total)
                jbuf_kv_num(j, "cpu_pct", 100.0 * (1.0 - (double) (idle - prev_idle) / (double) (total - prev_total)), 1);
            prev_idle = idle;
            prev_total = total;
        }
    }
    if (read_line_file("/proc/uptime", line, sizeof(line))) jbuf_kv_int(j, "uptime", (long long) atof(line));
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        long long total = -1, avail = -1;
        while (fgets(line, sizeof(line), f)) {
            sscanf(line, "MemTotal: %lld kB", &total);
            sscanf(line, "MemAvailable: %lld kB", &avail);
        }
        fclose(f);
        if (total > 0) jbuf_kv_int(j, "mem_total_mb", total / 1024);
        if (avail >= 0) jbuf_kv_int(j, "mem_avail_mb", avail / 1024);
    }
    // Hottest thermal zone (CPU on most PCs and the Pi).
    double hottest = -1000;
    for (int z = 0; z < 16; ++z) {
        char path[64];
        snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/temp", z);
        if (!read_line_file(path, line, sizeof(line))) continue;
        const double c = atof(line) / 1000.0;
        if (c > hottest && c > -50 && c < 150) hottest = c;
    }
    for (int h = 0; h < 8 && hottest < -999; ++h) { // older PCs: coretemp via hwmon
        char path[64];
        snprintf(path, sizeof(path), "/sys/class/hwmon/hwmon%d/temp1_input", h);
        if (!read_line_file(path, line, sizeof(line))) continue;
        const double c = atof(line) / 1000.0;
        if (c > hottest && c > -50 && c < 150) hottest = c;
    }
    if (hottest > -999) jbuf_kv_num(j, "cpu_temp_c", hottest, 1);
    struct timex tx = {0};
    const int st = adjtimex(&tx);
    if (st >= 0) {
        jbuf_kv_bool(j, "clock_synced", st != TIME_ERROR && !(tx.status & STA_UNSYNC));
        jbuf_kv_num(j, "clock_error_ms", tx.esterror / 1000.0, 1);
    }
    jbuf_kv_int(j, "udp_rcvbuf_errors", udp_rcvbuf_errors());
    jbuf_kv_str(j, "os", "Linux");
    process_json(j);
    jbuf_raw(j, "}");
#endif
}

static int n_active_streams(void) {
    int k = 0;
    const int n = atomic_load(&g.nch);
    for (int i = 0; i < n; ++i) k += g.ch[i].packets > 0 && g.ch[i].clk_off_set;
    return k;
}

static void respond_json(struct http_response *r, char *buf, int n) {
    r->content_type = "application/json";
    if (n < 0) {
        free(buf);
        r->status = 500;
        r->body = "{\"error\":\"response too large\"}";
        r->body_len = strlen(r->body);
        return;
    }
    r->body = buf;
    r->body_len = (size_t) n;
    r->free_body = free_wrapper;
}

static void respond_text(struct http_response *r, int status, const char *ctype, const char *text) {
    r->status = status;
    r->content_type = ctype;
    r->body = text;
    r->body_len = strlen(text);
}

void feeds_start(const struct config *c) {
    struct outfeed_cfg o = {0};
    snprintf(o.call, sizeof(o.call), "%s", c->call);
    snprintf(o.grid, sizeof(o.grid), "%s", c->grid);
    o.psk = c->psk;
    o.telnet_port = c->telnet_port;
    snprintf(o.wsjtx, sizeof(o.wsjtx), "%s", c->wsjtx_udp);
    outfeed_start(&o);
}

/// APRS home position (for distances) and the iGate, from the settings. Neither touches the radio session.
void aprs_apply(const struct config *c) {
    double lat = 0, lon = 0;
    const bool have = (c->position[0] && parse_latlon(c->position, &lat, &lon) == 0) || grid_latlon(c->grid, &lat, &lon) == 0;
    aprs_set_home(lat, lon, have);
    char call[16];
    if (c->igate_call[0]) snprintf(call, sizeof(call), "%s", c->igate_call);
    else if (c->call[0]) snprintf(call, sizeof(call), "%.12s-10", c->call);
    else call[0] = 0;
    for (char *q = call; *q; ++q) *q = (char) toupper((unsigned char) *q);
    aprs_igate_config(c->igate && (c->aprs || c->aprs_hf > 0) && call[0], call, c->igate_server, c->igate_beacon && have, lat, lon,
                      c->igate_comment);
}

char g_dir[512] = ".";
bool cli_verbose; ///< -v on the command line (the log_detail setting turns the same detail on)

/// A DX cluster spot (cluster thread): into the Spots list, and on the panadapters if wanted.
static void on_cluster_spot(const struct cluster_spot *s) {
    // Skimmers on the cluster/RBN pass on their own bad decodes (e.g. "1A9VO3QEV" from an FT4 skimmer): drop calls no
    // country could issue, as for OctoSkim's own WSPR decodes.
    if (!call_plausible(s->call)) return;
    spotlist_add(SL_CLUSTER, s->call, s->mhz, s->mode, INT32_MIN, s->spotter, s->comment, NULL, s->t);
    const int mode = g.cfg.cluster_pan;
    if (!mode || !atomic_load(&g.running)) return;
    const enum dx_need need = dxlog_need(s->call, s->mhz, s->mode);
    if (mode == 1 && (need == NEED_NONE || need == NEED_UNKNOWN)) return;
    // the same call on the same band at most every 10 minutes
    static struct { char key[24]; int64_t t; } seen[256];
    static pthread_mutex_t seen_lock = PTHREAD_MUTEX_INITIALIZER;
    char key[24];
    snprintf(key, sizeof(key), "%.15s/%d", s->call, dx_band_of(s->mhz));
    bool post = true;
    pthread_mutex_lock(&seen_lock);
    int k = -1, old = 0;
    for (int i = 0; i < 256; ++i) {
        if (!strcmp(seen[i].key, key)) { k = i; break; }
        if (seen[i].t < seen[old].t) old = i;
    }
    if (k >= 0 && s->t - seen[k].t < 600) post = false;
    else {
        if (k < 0) k = old;
        snprintf(seen[k].key, sizeof(seen[k].key), "%s", key);
        seen[k].t = s->t;
    }
    pthread_mutex_unlock(&seen_lock);
    if (!post) return;
    char cm[80];
    snprintf(cm, sizeof(cm), "%s%sde %s", s->comment, s->comment[0] ? " " : "", s->spotter);
    const struct spot sp = {
        .rx_freq_mhz = s->mhz,
        .callsign = s->call,
        .power_dbm = INT32_MIN,
        .mode = s->mode[0] ? s->mode : "DX",
        .timestamp = s->t,
        .lifetime_s = SPOT_LIFETIME_S,
        .source = "Cluster",
        .comment = cm,
    };
    post_spot(&sp);
}

void dx_start(const struct config *c) {
    struct dxlog_cfg d = {0};
    snprintf(d.adif, sizeof(d.adif), "%s", c->adif_path);
    snprintf(d.lotw, sizeof(d.lotw), "%s", c->lotw_path);
    d.n1mm_port = c->n1mm_port;
    dxlog_start(g_dir, &d);
    cluster_start(c->cluster, c->cluster_call[0] ? c->cluster_call : c->call, on_cluster_spot);
    ag_start(c->ag, c->ag_host, c->ag_map, g_dir, ag_usage);
}

int apply_settings(const struct config *saved) {
    pthread_mutex_lock(&g.cfg_lock);
    const struct config old_saved = g.cfg;
    g.cfg = *saved;
    pthread_mutex_unlock(&g.cfg_lock);
    // Services and the restart check go by what actually runs: switched-off modules taken out.
    const struct config old = config_effective(&old_saved), eff = config_effective(saved);
    const struct config *newcfg = &eff;

    // Uploads: restart the uploader if anything about it changed.
    if (old.upload != newcfg->upload || strcmp(old.call, newcfg->call) || strcmp(old.grid, newcfg->grid) ||
        strcmp(old.upload_url, newcfg->upload_url)) {
        wsprnet_stop();
        if (newcfg->upload && newcfg->call[0] && newcfg->grid[0])
            wsprnet_start(newcfg->upload_url, newcfg->call, newcfg->grid);
    }
    scp_set_enabled(newcfg->scp);
    dx_start(newcfg);
    g.verbose = cli_verbose || newcfg->log_detail;
    decoder_wspr_config(newcfg->wspr_deep, NULL);
    wsjtx_ftx_config(newcfg->ftx_depth);
    fst4_config(NULL, newcfg->call);
    g.api.log_status = g.verbose;
    aprs_apply(newcfg);
    if (old.psk != newcfg->psk || old.telnet_port != newcfg->telnet_port || strcmp(old.wsjtx_udp, newcfg->wsjtx_udp) ||
        strcmp(old.call, newcfg->call) || strcmp(old.grid, newcfg->grid))
        feeds_start(newcfg);
    // Only the known-calls switch or the spot feeds changed: no need to restart the radio session.
    struct config a = old, b = *newcfg;
    a.scp = b.scp = false;
    // the log, the cluster and spot colours don't touch the radio session either
    memset(a.adif_path, 0, sizeof(a.adif_path)), memset(b.adif_path, 0, sizeof(b.adif_path));
    memset(a.lotw_path, 0, sizeof(a.lotw_path)), memset(b.lotw_path, 0, sizeof(b.lotw_path));
    memset(a.cluster, 0, sizeof(a.cluster)), memset(b.cluster, 0, sizeof(b.cluster));
    memset(a.cluster_call, 0, sizeof(a.cluster_call)), memset(b.cluster_call, 0, sizeof(b.cluster_call));
    a.n1mm_port = b.n1mm_port = 0;
    a.cluster_pan = b.cluster_pan = 0;
    a.spot_color = b.spot_color = false;
    a.log_detail = b.log_detail = false;
    memset(a.save_wspr, 0, sizeof(a.save_wspr)), memset(b.save_wspr, 0, sizeof(b.save_wspr));
    a.wspr_deep = b.wspr_deep = false;
    a.ftx_depth = b.ftx_depth = 0;
    a.psk = b.psk = false;
    a.telnet_port = b.telnet_port = 0;
    a.wsjtx_udp[0] = b.wsjtx_udp[0] = 0;
    memset(a.wsjtx_udp, 0, sizeof(a.wsjtx_udp));
    memset(b.wsjtx_udp, 0, sizeof(b.wsjtx_udp));
    // Plans and the schedule are only read by the scheduler.
    a.nplans = b.nplans = 0;
    memset(a.plans, 0, sizeof(a.plans));
    memset(b.plans, 0, sizeof(b.plans));
    a.sched_on = b.sched_on = false;
    memset(a.sched, 0, sizeof(a.sched));
    memset(b.sched, 0, sizeof(b.sched));
    memset(a.sched_plan, 0, sizeof(a.sched_plan));
    memset(b.sched_plan, 0, sizeof(b.sched_plan));
    // the iGate runs on its own
    a.igate = b.igate = a.igate_beacon = b.igate_beacon = false;
    memset(a.igate_call, 0, sizeof(a.igate_call)), memset(b.igate_call, 0, sizeof(b.igate_call));
    memset(a.igate_server, 0, sizeof(a.igate_server)), memset(b.igate_server, 0, sizeof(b.igate_server));
    memset(a.igate_comment, 0, sizeof(a.igate_comment)), memset(b.igate_comment, 0, sizeof(b.igate_comment));
    memset(a.position, 0, sizeof(a.position)), memset(b.position, 0, sizeof(b.position));
    // the Antenna Genius runs on its own too
    a.ag = b.ag = false;
    memset(a.ag_host, 0, sizeof(a.ag_host)), memset(b.ag_host, 0, sizeof(b.ag_host));
    memset(a.ag_map, 0, sizeof(a.ag_map)), memset(b.ag_map, 0, sizeof(b.ag_map));
    // the module list itself: what it changes in the run is compared above
    memset(a.modules, 0, sizeof(a.modules)), memset(b.modules, 0, sizeof(b.modules));
    a.setup_done = b.setup_done = false;
    if (!memcmp(&a, &b, sizeof(a))) return 0; // nothing that the radio session uses changed
    // Changes the running session can make in place, as SmartSDR does (0.35.0): a band's antenna, the slices' AGC,
    // noise tools, WNB, preamp, mute and filter, and the panadapter zoom. Everything else sets up again.
    if (atomic_load(&g.running) && a.nfreqs == b.nfreqs && !memcmp(a.freqs, b.freqs, sizeof(a.freqs))) {
        struct config la = a, lb = b;
        la.nants = lb.nants = 0;
        memset(la.ants, 0, sizeof(la.ants)), memset(lb.ants, 0, sizeof(lb.ants));
        memset(la.slice_agc, 0, sizeof(la.slice_agc)), memset(lb.slice_agc, 0, sizeof(lb.slice_agc));
        memset(la.rfgain, 0, sizeof(la.rfgain)), memset(lb.rfgain, 0, sizeof(lb.rfgain));
        la.dsp_off = lb.dsp_off = la.wnb = lb.wnb = la.mute_slices = lb.mute_slices = false;
        la.narrow_filter = lb.narrow_filter = false;
        la.pan_zoom_khz = lb.pan_zoom_khz = 0;
        if (!memcmp(&la, &lb, sizeof(la))) {
            pthread_mutex_lock(&g.cfg_lock);
            g.live_cfg = eff;
            g.live_old = old;
            pthread_mutex_unlock(&g.cfg_lock);
            atomic_store(&g.live_change, true);
            return 1;
        }
    }
    atomic_store(&g.restart, true);
    return atomic_load(&g.running) ? 2 : 0;
}
/// Blanks a JSON string value ("key":"...") down to its last path part, or entirely if mask is set.
static void report_redact(char *json, const char *key, bool mask) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    char *v = strstr(json, pat);
    if (!v) return;
    v += strlen(pat);
    char *end = v;
    while (*end && !(*end == '"' && end[-1] != '\\')) ++end;
    if (!*end) return;
    const char *keep = end;
    if (!mask)
        for (char *q = v; q < end; ++q)
            if (*q == '/' || (*q == '\\' && q[1] == '\\')) keep = q + (*q == '/' ? 1 : 2);
    if (mask || keep == end) keep = end;
    const char *label = mask ? "(hidden)" : "";
    char tail[256];
    snprintf(tail, sizeof(tail), "%s%.*s", label, (int) (end - keep), keep);
    if (!mask && keep == end) return; // no folder in it
    memmove(v + strlen(tail), end, strlen(end) + 1);
    memcpy(v, tail, strlen(tail));
}

/// GET /api/report: one text file with what's needed to help with a problem on someone else's radio: versions, the
/// radio's model and replies, the settings (log file paths cut to their names), what is running, and the recent log.
static void support_report(struct http_response *resp) {
    size_t cap = 1024 * 1024, o = 0;
    char *out = malloc(cap);
    if (!out) {
        respond_json(resp, NULL, -1);
        return;
    }
    const time_t now = time(NULL);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%SZ", gmtime(&now));
#ifdef _WIN32
    const char *os = "Windows";
#elif defined(__aarch64__)
    const char *os = "Linux arm64";
#else
    const char *os = "Linux";
#endif
    o += (size_t) snprintf(out + o, cap - o,
                           "OctoSkim support report\n=======================\nOctoSkim %s (%s), made %s\n"
                           "Settings file: %s\n\nPlease send this file as it is. It holds your call, grid, radio and PC "
                           "details and the recent log; no passwords.\n",
                           OCTOSKIM_VERSION, os, ts, g.cfg_path);
    static const char *const parts[][2] = {
        {"/api/state", "What is running (/api/state)"},
        {"/api/status", "Radio, PC, slices and IQ streams (/api/status)"},
        {"/api/config", "Settings (/api/config)"},
        {"/api/ftx", "FT8/FT4 bands (/api/ftx)"},
        {"/api/compare", "Antenna comparison (/api/compare)"},
        {"/api/aprs?t=0&seq=0", "APRS (/api/aprs)"},
    };
    for (size_t k = 0; k < sizeof(parts) / sizeof(parts[0]); ++k) {
        struct http_request rq;
        memset(&rq, 0, sizeof(rq));
        snprintf(rq.method, sizeof(rq.method), "GET");
        snprintf(rq.path, sizeof(rq.path), "%s", parts[k][0]);
        rq.body = "";
        rq.local = true;
        struct http_response rp;
        memset(&rp, 0, sizeof(rp));
        rp.status = 200;
        web_handler(&rq, &rp);
        char *body = rp.body && rp.body_len ? malloc(rp.body_len + 1) : NULL;
        if (body) memcpy(body, rp.body, rp.body_len), body[rp.body_len] = 0;
        if (rp.free_body && rp.body) rp.free_body((void *) rp.body);
        if (body && k == 2) {
            report_redact(body, "adif_path", false);
            report_redact(body, "lotw_path", false);
            report_redact(body, "gui_client_id", true);
        }
        o += (size_t) snprintf(out + o, cap - o, "\n== %s ==\n%s\n", parts[k][1], body ? body : "(none)");
        free(body);
        if (o >= cap) o = cap - 1;
    }
    size_t ll = 0;
    char *log = logring_copy(&ll);
    const size_t room = cap - o > 256 ? cap - o - 256 : 0;
    const char *lp = log ? log : "";
    if (ll > room) lp += ll - room, ll = room;
    o += (size_t) snprintf(out + o, cap - o, "\n== Recent log (%zu bytes) ==\n", ll);
    if (o + ll < cap) memcpy(out + o, lp, ll), o += ll;
    free(log);
    static char disp[160];
    char fn[40];
    strftime(fn, sizeof(fn), "%Y%m%d-%H%MZ", gmtime(&now));
    snprintf(disp, sizeof(disp), "Content-Disposition: attachment; filename=\"OctoSkim-report-%s.txt\"\r\n", fn);
    resp->content_type = "text/plain; charset=utf-8";
    resp->extra_headers = disp;
    resp->body = out;
    resp->body_len = o;
    resp->free_body = free_wrapper;
}

void web_handler(const struct http_request *req, struct http_response *resp) {
    const bool get = !strcmp(req->method, "GET") || !strcmp(req->method, "HEAD");
    const bool post = !strcmp(req->method, "POST");

    if (get && (!strcmp(req->path, "/") || !strcmp(req->path, "/index.html"))) {
        resp->content_type = "text/html; charset=utf-8";
        resp->body = (const char *) web_index_html;
        resp->body_len = web_index_html_len;
        return;
    }
    if (get && (!strcmp(req->path, "/apple-touch-icon.png") || !strcmp(req->path, "/apple-touch-icon-precomposed.png"))) {
        resp->content_type = "image/png";
        resp->body = (const char *) web_touch_icon_png;
        resp->body_len = web_touch_icon_png_len;
        return;
    }
    if (get && (!strcmp(req->path, "/help") || !strcmp(req->path, "/help.html"))) {
        resp->content_type = "text/html; charset=utf-8";
        resp->body = (const char *) web_help_html;
        resp->body_len = web_help_html_len;
        return;
    }
    if (get && !strcmp(req->path, "/api/state")) {
        unsigned long sent = 0, failed = 0;
        int queued = 0;
        wsprnet_stats(&sent, &failed, &queued);
        pthread_mutex_lock(&g.cfg_lock);
        const bool upload = g.cfg.upload;
        char model[24];
        snprintf(model, sizeof(model), "%s", g.cfg.radio_model);
        const int max_slices = g.cfg.max_slices;
        pthread_mutex_unlock(&g.cfg_lock);
        char profs[1024];
        pthread_mutex_lock(&g.disc_lock);
        snprintf(profs, sizeof(profs), "%s", g.profiles);
        pthread_mutex_unlock(&g.disc_lock);
        for (char *q = profs; *q; ++q)
            if (*q == '"' || *q == '\\' || (unsigned char) *q < 0x20) *q = '?';
        for (char *q = model; *q; ++q)
            if (*q == '"' || *q == '\\' || (unsigned char) *q < 0x20) *q = '?';
        double temp_c = 0;
        char temp_name[24] = "";
        char temp_json[96] = "\"radio_temp\":null";
        if (rs_temperature(&temp_c, temp_name, sizeof(temp_name))) {
            for (char *q = temp_name; *q; ++q)
                if (*q == '"' || *q == '\\' || (unsigned char) *q < 0x20) *q = '?';
            snprintf(temp_json, sizeof(temp_json), "\"radio_temp\":{\"c\":%.1f,\"name\":\"%s\"}", temp_c, temp_name);
        }
        char extra[4400];
        snprintf(extra, sizeof(extra),
                 "%s,\"version\":\"" OCTOSKIM_VERSION "\",\"profiles\":\"%s\",\"want_run\":%s,\"radio_model\":\"%s\",\"max_slices\":%d,"
                 "\"upload\":{\"enabled\":%s,\"available\":%s,\"sent\":%lu,\"failed\":%lu,\"queued\":%d}",
                 temp_json, profs, atomic_load(&g.want_run) ? "true" : "false", model, max_slices, upload ? "true" : "false",
                 wsprnet_available() ? "true" : "false", sent, failed, queued);
        {
            struct outfeed_stats fs;
            outfeed_stats(&fs);
            int nw = 0;
            bool f8 = false, f4 = false;
            const int n = atomic_load(&g.nch);
            char lf[96] = ""; // FST4/FST4W periods running, for the header countdown: "FST4-60,FST4W-120"
            for (int i = 0; i < n; ++i) {
                nw += !g.ch[i].ftx_mode && !g.ch[i].no_wspr, f8 |= g.ch[i].ftx_mode == 8, f4 |= g.ch[i].ftx_mode == 4;
                for (int k = 0; k < 2; ++k) {
                    if (!g.ch[i].lf[k].period) continue;
                    char nm[16];
                    lf_name(&g.ch[i].lf[k], nm, sizeof(nm));
                    if (strstr(lf, nm)) continue;
                    const size_t l = strlen(lf);
                    snprintf(lf + l, sizeof(lf) - l, "%s%s", l ? "," : "", nm);
                }
            }
            iq_ft_modes(&f8, &f4);
            const size_t el0 = strlen(extra);
            snprintf(extra + el0, sizeof(extra) - el0, ",\"lf_modes\":\"%s\"", atomic_load(&g.running) ? lf : "");
            { // preamp (rfgain, dB) per antenna of OctoSkim's own panadapters (0.28.1), for Settings
                char pg[160] = "";
                pthread_mutex_lock(&g.disc_lock);
                for (int k = 0; k < 32; ++k) {
                    const __typeof__(g.radio_pans[0]) *p = &g.radio_pans[k];
                    if (!p->alive || !p->ant[0] || !p->has_rfgain || !p->handle) continue;
                    if (p->handle != g.api.handle && p->handle != g.gui_handle && !(g.iq_api_open && p->handle == g.iq_api.handle)) continue;
                    char key[20];
                    snprintf(key, sizeof(key), "\"%s\":", p->ant);
                    if (strstr(pg, key)) continue;
                    const size_t l = strlen(pg);
                    snprintf(pg + l, sizeof(pg) - l, "%s%s%d", l ? "," : "", key, p->rfgain);
                }
                pthread_mutex_unlock(&g.disc_lock);
                const size_t l = strlen(extra);
                snprintf(extra + l, sizeof(extra) - l, ",\"preamp\":{%s},\"preamp_range\":[%d,%d,%d]", atomic_load(&g.running) ? pg : "",
                         g.rfg_lo, g.rfg_hi, g.rfg_step > 0 ? g.rfg_step : 0);
            }
            { // the operator's own slices that OctoSkim leaves alone (0.34.1), for Status and the Console rail
                char ys[700] = "";
                const int nch = atomic_load(&g.nch);
                pthread_mutex_lock(&g.disc_lock);
                if (atomic_load(&g.running) && !g.run_cfg.standalone)
                    for (int k = 0; k < 16; ++k) {
                        const struct slice_info *si = &g.slices[k];
                        if (!si->seen || !si->in_use || g.created[k] || !si->letter || k == g.aprs_idx) continue;
                        if (g.own_station) { // sharing as a second station: SmartSDR's slices are the other station's
                            if (!si->client_handle || si->client_handle == g.api.handle) continue;
                        } else if (g.gui_handle && si->client_handle && si->client_handle != g.gui_handle) continue;
                        bool ours = false;
                        for (int i = 0; i < nch && !ours; ++i) ours = g.ch[i].slice_idx == k;
                        if (ours) continue;
                        char md[16], an[16];
                        snprintf(md, sizeof(md), "%s", si->mode);
                        snprintf(an, sizeof(an), "%s", si->rxant);
                        for (char *q = md; *q; ++q) if (*q == '"' || *q == '\\' || (unsigned char) *q < 0x20) *q = '?';
                        for (char *q = an; *q; ++q) if (*q == '"' || *q == '\\' || (unsigned char) *q < 0x20) *q = '?';
                        const size_t l = strlen(ys);
                        snprintf(ys + l, sizeof(ys) - l, "%s{\"letter\":\"%c\",\"mhz\":%.6f,\"mode\":\"%s\",\"ant\":\"%s\",\"dax\":%d,\"tx\":%s,\"kept\":%s}",
                                 l ? "," : "", si->letter, si->dial_hz / 1e6, md, an, si->dax, si->tx ? "true" : "false",
                                 g.run_cfg.manage_slices && (g.own_station || strchr(g.run_cfg.keep_slice, si->letter)) ? "true" : "false");
                    }
                pthread_mutex_unlock(&g.disc_lock);
                const size_t l = strlen(extra);
                snprintf(extra + l, sizeof(extra) - l, ",\"yours\":[%s],\"keep_slice\":\"%s\",\"mflex\":%d", ys, g.run_cfg.keep_slice,
                         !atomic_load(&g.running) ? 0 : (g.own_station && !g.run_cfg.standalone) ? 1 : g.share_bound ? 2 : 0);
            }
            const size_t el = strlen(extra);
            snprintf(extra + el, sizeof(extra) - el,
                     ",\"ft8_on\":%s,\"ft4_on\":%s,\"wspr_slices\":%d,\"psk\":{\"enabled\":%s,\"sent\":%llu,\"waiting\":%d,\"fail_run\":%d,\"last_ok\":%lld},"
                     "\"telnet\":{\"enabled\":%s,\"port\":%d,\"clients\":%d}",
                     f8 && atomic_load(&g.running) ? "true" : "false", f4 && atomic_load(&g.running) ? "true" : "false",
                     atomic_load(&g.running) ? nw : -1, fs.psk_on ? "true" : "false", (unsigned long long) fs.psk_sent,
                     fs.psk_waiting, fs.psk_fail_run, (long long) fs.psk_last_ok, fs.telnet_on ? "true" : "false",
                     fs.telnet_port, fs.telnet_clients);
            const size_t el2 = strlen(extra);
            extra[el2] = ',';
            sched_state_json(extra + el2 + 1, sizeof(extra) - el2 - 1);
            const size_t el3 = strlen(extra);
            extra[el3] = ',';
            amp_state_json(extra + el3 + 1, sizeof(extra) - el3 - 1);
        }
        char *buf = malloc(16384);
        respond_json(resp, buf, buf ? state_json(buf, 16384, extra) : -1);
        return;
    }
    if (get && !strcmp(req->path, "/api/report")) {
        support_report(resp);
        return;
    }
    if (get && !strcmp(req->path, "/api/status")) {
        const size_t cap = 96 * 1024;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
        jbuf_kv_str(&j, "version", OCTOSKIM_VERSION);
        ag_json(&j);
        if (n_active_streams() > 0) jbuf_kv_num(&j, "radio_clock_offset_s", atomic_load(&g.radio_clock_off_us) / 1e6, 3);
        {
            int worst = -1, mins = 0;
            for (int k = 0; k < 60; ++k) {
                const int v = atomic_load(&g.load_hist[k]);
                if (v < 0) continue;
                ++mins;
                if (worst < 0 || v < worst) worst = v;
            }
            if (mins && n_active_streams() > 0) {
                jbuf_kv_num(&j, "worst_audio_pct_hour", worst / 10.0, 1);
                jbuf_kv_int(&j, "worst_audio_minutes", mins);
            }
        }
        {
            char fd[200], fd2[420];
            outfeed_describe(fd, sizeof(fd));
            // WSPRnet first (its own uploader, wsprnet.c), then PSKReporter / telnet / WSJT-X UDP (VE6KDX 17-Dec)
            unsigned long w_sent = 0, w_failed = 0;
            int w_queued = 0;
            wsprnet_stats(&w_sent, &w_failed, &w_queued);
            pthread_mutex_lock(&g.cfg_lock);
            const bool w_on = g.cfg.upload;
            pthread_mutex_unlock(&g.cfg_lock);
            char wn[80] = "off";
            if (w_on) {
                snprintf(wn, sizeof(wn), "%lu sent, %d waiting", w_sent, w_queued);
                if (w_failed) snprintf(wn + strlen(wn), sizeof(wn) - strlen(wn), ", %lu failed", w_failed);
            }
            char ig[200];
            if (aprs_igate_describe(ig, sizeof(ig))) {
                for (char *q = ig; *q; ++q) if (*q == ';') *q = ','; // "; " separates the feeds
                snprintf(fd2, sizeof(fd2), "WSPRnet: %s; %s; APRS iGate: %.150s", wn, fd, ig);
            } else snprintf(fd2, sizeof(fd2), "WSPRnet: %s; %s", wn, fd);
            jbuf_kv_str(&j, "feeds", fd2);
        }
        jbuf_key(&j, "radio");
        rs_json(&j);
        jbuf_key(&j, "host");
        host_json(&j);
        jbuf_key(&j, "audio");
        jbuf_raw(&j, "[");
        const int n = atomic_load(&g.nch);
        for (int i = 0; i < n; ++i) {
            const struct channel *c = &g.ch[i];
            const char l[2] = {c->letter, '\0'};
            jbuf_item_begin(&j);
            jbuf_kv_str(&j, "letter", l);
            jbuf_kv_int(&j, "slice", c->slice_idx);
            jbuf_kv_int(&j, "dax", c->dax_ch);
            pthread_mutex_lock(&g.disc_lock);
            char ant[16];
            snprintf(ant, sizeof(ant), "%s", c->slice_idx >= 0 ? g.slices[c->slice_idx].rxant : c->iq_ant);
            const bool tx = c->slice_idx >= 0 && g.slices[c->slice_idx].tx;
            pthread_mutex_unlock(&g.disc_lock);
            jbuf_kv_str(&j, "ant", ant);
            jbuf_kv_bool(&j, "tx", tx);
            jbuf_kv_num(&j, "dial_mhz", (double) atomic_load(&c->dial_hz) / 1e6, 6);
            jbuf_kv_str(&j, "mode", c->aprs == 2 ? "APRS HF" : c->aprs ? "APRS" : c->ftx_mode == 8 ? "FT8" : c->ftx_mode == 4 ? "FT4" : "WSPR");
            if (c->iq_idx >= 0) {
                char src[16];
                snprintf(src, sizeof(src), "IQ %sm", iqp[c->iq_idx].band);
                jbuf_kv_str(&j, "src", src);
            }
            jbuf_kv_int(&j, "packets", (long long) c->packets);
            jbuf_kv_int(&j, "per_min", atomic_load(&c->pk_last_min));
            jbuf_kv_int(&j, "lost_per_min", atomic_load(&c->lost_last_min));
            jbuf_kv_int(&j, "expected_per_min", (long long) (DAX_RATE * 60 / 128));
            jbuf_item_end(&j);
        }
        jbuf_raw(&j, "]");
        iq_json(&j);
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/discovery")) {
        char *buf = malloc(8192);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, 8192);
        jbuf_raw(&j, "{");
        jbuf_kv_bool(&j, "listening", discovery_listening());
        jbuf_key(&j, "radios");
        discovery_json(&j);
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/decodes")) {
        char v[32];
        uint64_t since = 0;
        int limit = 2000;
        if (http_param(req->query, "since", v, sizeof(v)) == 0) since = strtoull(v, NULL, 10);
        if (http_param(req->query, "limit", v, sizeof(v)) == 0) limit = atoi(v);
        if (limit < 1 || limit > 5000) limit = 2000;
        const size_t cap = 4096 + (size_t) limit * 320;
        char *buf = malloc(cap);
        respond_json(resp, buf, buf ? state_decodes_json(buf, cap, since, limit) : -1);
        return;
    }
    if (get && !strcmp(req->path, "/api/decodes.csv")) {
        size_t n = 0;
        char *csv = state_decodes_csv(&n);
        resp->content_type = "text/csv";
        resp->extra_headers = "Content-Disposition: attachment; filename=\"octoskim-decodes.csv\"\r\n";
        resp->body = csv ? csv : "";
        resp->body_len = csv ? n : 0;
        resp->free_body = csv ? free_wrapper : NULL;
        return;
    }
    if (get && !strcmp(req->path, "/api/config")) {
        char *buf = malloc(16384);
        pthread_mutex_lock(&g.cfg_lock);
        const int n = buf ? config_to_json(&g.cfg, buf, 16384) : -1;
        pthread_mutex_unlock(&g.cfg_lock);
        respond_json(resp, buf, n);
        return;
    }
    pthread_mutex_lock(&g.cfg_lock);
    const bool can_control = req->local || g.cfg.remote_control;
    char pw_salt[33], pw_hash[65];
    snprintf(pw_salt, sizeof(pw_salt), "%s", g.cfg.pw_salt);
    snprintf(pw_hash, sizeof(pw_hash), "%s", g.cfg.pw_hash);
    pthread_mutex_unlock(&g.cfg_lock);
    // Optional password for other devices (0.28.0). The PC running OctoSkim never needs it; other devices log in once and
    // keep a token (derived from the stored hash, so it survives restarts and changes when the password does).
    char pw_token[65] = "";
    if (pw_hash[0]) {
        char tmp[96];
        snprintf(tmp, sizeof(tmp), "%s:flexskim-token", pw_hash);
        sha256_hex(tmp, strlen(tmp), pw_token);
    }
    const bool authed = req->local || !pw_hash[0] || !strcmp(req->token, pw_token);
    if (get && !strcmp(req->path, "/api/whoami")) {
        respond_text(resp, 200, "application/json",
                     !can_control ? "{\"can_control\":false,\"local\":false}"
                     : req->local ? (pw_hash[0] ? "{\"can_control\":true,\"local\":true,\"password\":true,\"authed\":true}"
                                                : "{\"can_control\":true,\"local\":true,\"password\":false,\"authed\":true}")
                     : !pw_hash[0] ? "{\"can_control\":true,\"local\":false,\"password\":false,\"authed\":true}"
                     : authed ? "{\"can_control\":true,\"local\":false,\"password\":true,\"authed\":true}"
                              : "{\"can_control\":true,\"local\":false,\"password\":true,\"authed\":false}");
        return;
    }
    if (post && !can_control) {
        respond_text(resp, 403, "application/json",
                     "{\"ok\":false,\"error\":\"View only: changes can only be made on the computer running OctoSkim\"}");
        return;
    }
    if (post && !strcmp(req->path, "/api/login")) {
        // a few wrong guesses in a row lock logins for a minute
        static int fails;
        static time_t locked_until;
        const time_t now = time(NULL);
        if (!pw_hash[0]) {
            respond_text(resp, 200, "application/json", "{\"ok\":true,\"token\":\"\"}");
            return;
        }
        if (now < locked_until) {
            respond_text(resp, 429, "application/json", "{\"ok\":false,\"error\":\"Too many wrong passwords. Try again in a minute.\"}");
            return;
        }
        char pw[128] = "", tmp[200], h[65];
        http_param(req->body, "pw", pw, sizeof(pw));
        snprintf(tmp, sizeof(tmp), "%s%s", pw_salt, pw);
        sha256_hex(tmp, strlen(tmp), h);
        if (strcmp(h, pw_hash)) {
            if (++fails >= 5) locked_until = now + 60, fails = 0;
            fprintf(stderr, "[web] wrong password from another device\n");
            respond_text(resp, 401, "application/json", "{\"ok\":false,\"error\":\"Wrong password\"}");
            return;
        }
        fails = 0;
        static char out[128];
        snprintf(out, sizeof(out), "{\"ok\":true,\"token\":\"%s\"}", pw_token);
        respond_text(resp, 200, "application/json", out);
        return;
    }
    if (post && !authed) {
        respond_text(resp, 401, "application/json", "{\"ok\":false,\"error\":\"Password needed\"}");
        return;
    }
    if (post && !strcmp(req->path, "/api/password")) { // set or clear: only on the PC running OctoSkim
        if (!req->local) {
            respond_text(resp, 403, "application/json",
                         "{\"ok\":false,\"error\":\"The password can only be set on the computer running OctoSkim\"}");
            return;
        }
        char pw[128] = "";
        http_param(req->body, "pw", pw, sizeof(pw));
        pthread_mutex_lock(&g.cfg_lock);
        if (!pw[0]) {
            g.cfg.pw_salt[0] = g.cfg.pw_hash[0] = '\0';
        } else {
            char seed[160], tmp[200];
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            snprintf(seed, sizeof(seed), "%lld.%ld %p %d %u", (long long) ts.tv_sec, ts.tv_nsec, (void *) &seed, rand(),
                     (unsigned) clock());
            sha256_hex(seed, strlen(seed), tmp);
            snprintf(g.cfg.pw_salt, sizeof(g.cfg.pw_salt), "%.32s", tmp);
            snprintf(tmp, sizeof(tmp), "%s%s", g.cfg.pw_salt, pw);
            sha256_hex(tmp, strlen(tmp), g.cfg.pw_hash);
        }
        const struct config c = g.cfg;
        pthread_mutex_unlock(&g.cfg_lock);
        const bool saved = config_save(&c, g.cfg_path) == 0;
        fprintf(stderr, "[web] password for other devices %s\n", pw[0] ? "set" : "removed");
        respond_text(resp, 200, "application/json", saved ? "{\"ok\":true}" : "{\"ok\":true,\"warning\":\"Set, but the settings file could not be saved\"}");
        return;
    }
    if (post && !strcmp(req->path, "/api/config")) {
        static const char *keys[] = {"host",   "station",       "slices", "first_dax", "gain",
                                     "decoders", "wspr_threads", "call",        "grid",   "upload",    "manage_slices",
                                     "freqs",  "antenna",       "autostart", "keep_slice", "multiflex", "standalone", "ants", "stop_profile", "narrow_filter", "mute_slices", "slice_agc", "dsp_off", "wnb", "rfgain", "light_display", "pan_zoom_khz", "amp_mhz", "remote_control", "cw_bands", "iq_rate", "iq_auto", "scp", "ftx", "psk", "telnet_port", "wsjtx_udp", "plan1", "plan2", "plan3", "plan4", "plan5", "plan6", "plan7", "plan8", "plan9", "plan10", "plan11", "plan12", "plan13", "plan14", "plan15", "plan16", "sched_on", "sched", "sched_plan", "adif_path", "lotw_path", "n1mm_port", "cluster", "cluster_call", "cluster_pan", "spot_color", "log_detail", "save_wspr", "wspr_deep", "ftx_depth", "wspr60", "lf630", "lf2200", "aprs", "aprs_mhz", "aprs_ant", "aprs_hf", "igate", "igate_call", "igate_server", "igate_beacon", "igate_comment", "position", "ag", "ag_host", "ag_map", "ant_info", "modules", "setup_done"};
        pthread_mutex_lock(&g.cfg_lock);
        struct config c = g.cfg;
        pthread_mutex_unlock(&g.cfg_lock);
        static char err[256];
        for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
            char v[640];
            if (http_param(req->body, keys[i], v, sizeof(v)) != 0) continue;
            if (!req->local && !strcmp(keys[i], "remote_control")) continue; // only the PC running OctoSkim decides
            if (config_set(&c, keys[i], v) != 0) {
                snprintf(err, sizeof(err), "{\"ok\":false,\"error\":\"Invalid value for %s\"}", keys[i]);
                respond_text(resp, 400, "application/json", err);
                return;
            }
        }
        if (c.upload && (!c.call[0] || strlen(c.grid) < 4)) {
            respond_text(resp, 400, "application/json",
                         "{\"ok\":false,\"error\":\"WSPRnet upload needs your callsign and grid\"}");
            return;
        }
        // 60m WSPR frequency changed (setting or grid): the page sent the ticked 60m chip at the old dial; move it,
        // and the plans' 60m slices too.
        config_move_60m(&c, config_wspr60(&g.cfg), config_wspr60(&c));
        if (c.igate && (c.aprs || c.aprs_hf > 0) && !c.igate_call[0] && !c.call[0]) {
            respond_text(resp, 400, "application/json", "{\"ok\":false,\"error\":\"The iGate needs your callsign\"}");
            return;
        }
        // CW streams or APRS alone are fine; so is nothing yet while finishing the first-start setup
        if (c.manage_slices && c.nfreqs == 0 && !c.cw_bands[0] && !c.aprs && c.aprs_hf <= 0 && g.cfg.setup_done) {
            respond_text(resp, 400, "application/json", "{\"ok\":false,\"error\":\"Pick at least one band\"}");
            return;
        }
        const bool saved = config_save(&c, g.cfg_path) == 0;
        const int how = apply_settings(&c);
        char body[160];
        snprintf(body, sizeof(body), "{\"ok\":true,\"applied\":\"%s\"%s}", how == 1 ? "live" : how == 2 ? "restart" : "",
                 saved ? "" : ",\"warning\":\"Applied, but the settings file could not be saved\"");
        respond_text(resp, 200, "application/json", body);
        return;
    }
    // Schedule tab "Run this plan now": the plan's bands become the running slices. With sched_off=1 the schedule is
    // turned off too, or it would switch straight back to the plan it has due.
    if (post && !strcmp(req->path, "/api/plan/run")) {
        char name[64] = "", off[8] = "";
        http_param(req->body, "name", name, sizeof(name));
        http_param(req->body, "sched_off", off, sizeof(off));
        pthread_mutex_lock(&g.cfg_lock);
        const struct config cur = g.cfg;
        pthread_mutex_unlock(&g.cfg_lock);
        int k = -1;
        for (int i = 0; i < cur.nplans; ++i)
            if (cur.plans[i].name[0] && !strcmp(cur.plans[i].name, name)) k = i;
        if (k < 0 || (cur.plans[k].nfreqs == 0 && !cur.plans[k].cw_bands[0])) {
            respond_text(resp, 400, "application/json", "{\"ok\":false,\"error\":\"No such plan, or it has no bands\"}");
            return;
        }
        struct config c = config_with_plan(&cur, &cur.plans[k]);
        if (atoi(off) == 1) c.sched_on = false;
        fprintf(stderr, "[sched] plan \"%s\" started from the Schedule page%s\n", c.sched_plan,
                cur.sched_on && !c.sched_on ? " (schedule turned off)" : "");
        const bool saved = config_save(&c, g.cfg_path) == 0;
        apply_settings(&c);
        respond_text(resp, 200, "application/json",
                     saved ? "{\"ok\":true}" : "{\"ok\":true,\"warning\":\"Applied, but the settings file could not be saved\"}");
        return;
    }
    if (post && !strcmp(req->path, "/api/iq/record")) {
        char v[16] = "", secs[16] = "";
        http_param(req->body, "stream", v, sizeof(v));
        http_param(req->body, "seconds", secs, sizeof(secs));
        static char err[256];
        char why[160];
        if (iq_record(atoi(v), secs[0] ? atoi(secs) : 60, why, sizeof(why)) != 0) {
            snprintf(err, sizeof(err), "{\"ok\":false,\"error\":\"%s\"}", why);
            respond_text(resp, 400, "application/json", err);
            return;
        }
        respond_text(resp, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (post && !strcmp(req->path, "/api/start")) {
        atomic_store(&g.want_run, true);
        atomic_store(&g.restart, true);
        respond_text(resp, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (post && !strcmp(req->path, "/api/stop")) {
        atomic_store(&g.want_run, false);
        respond_text(resp, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (get && !strcmp(req->path, "/api/wf")) {
        // Console page (0.23.0): the live waterfall of one slice (k=s, i=channel) or IQ stream (k=i, i=stream), plus
        // what can be viewed. lo/hi (Hz) narrow the range: audio Hz for a slice, offset from the centre for IQ.
        char v[32];
        int kind = WF_OFF, idx = -1, eng = -1;
        uint64_t since = 0;
        double lo = NAN, hi = NAN;
        if (http_param(req->query, "k", v, sizeof(v)) == 0) kind = v[0] == 's' ? WF_SLICE : v[0] == 'i' ? WF_IQ : WF_OFF;
        if (http_param(req->query, "i", v, sizeof(v)) == 0) idx = atoi(v);
        if (http_param(req->query, "since", v, sizeof(v)) == 0) since = strtoull(v, NULL, 10);
        if (http_param(req->query, "lo", v, sizeof(v)) == 0 && v[0]) lo = atof(v);
        if (http_param(req->query, "hi", v, sizeof(v)) == 0 && v[0]) hi = atof(v);
        // waterfall speed (Console, 0.23.1): f = fast, n = normal, s = slow (about 3 minutes on screen)
        int sp = 1;
        if (http_param(req->query, "sp", v, sizeof(v)) == 0) sp = v[0] == 'f' ? 2 : v[0] == 's' ? 0 : 1;
        static const double lps_wspr[] = {1, 2, 4}, lps_ft[] = {3, 8, 12}, lps_iq[] = {2.5, 12, 20};
        const int nch = atomic_load(&g.nch);
        if (kind == WF_SLICE && idx >= 0 && idx < nch && g.ch[idx].slice_idx >= 0) {
            const struct channel *c = &g.ch[idx];
            const bool ft = c->ftx_mode != 0 || c->aprs; // APRS: the whole 0-3.2 kHz like FT8
            if (!(lo == lo)) lo = ft ? 0 : 1350;
            if (!(hi == hi)) hi = ft ? 3200 : 1650;
            if (lo < 0) lo = 0;
            if (hi > 6000) hi = 6000;
            eng = wf_select(WF_SLICE, idx, 12000, 1, (double) atomic_load(&c->dial_hz) / 1e6, lo, hi, ft ? lps_ft[sp] : lps_wspr[sp]);
        } else if (kind == WF_IQ && idx >= 0 && idx < iq_count() && iq_get(idx)->rate_set > 0) {
            const struct iq_stream *q = iq_get(idx);
            const double half = q->rate_set * 0.46;
            if (!(lo == lo) || lo < -half) lo = -half;
            if (!(hi == hi) || hi > half) hi = half;
            eng = wf_select(WF_IQ, idx, q->rate_set, 0, q->centre_mhz, lo, hi, lps_iq[sp]);
        }
        const size_t cap = 1200000;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
        jbuf_key(&j, "ch");
        jbuf_raw(&j, "[");
        for (int i = 0; i < nch; ++i) {
            const struct channel *c = &g.ch[i];
            if (c->slice_idx < 0) continue; // WSPR taken from an IQ stream: shown under its stream
            jbuf_item_begin(&j);
            jbuf_kv_int(&j, "i", i);
            const char l[2] = {c->letter, 0};
            jbuf_kv_str(&j, "letter", l);
            jbuf_kv_num(&j, "dial_mhz", (double) atomic_load(&c->dial_hz) / 1e6, 6);
            jbuf_kv_str(&j, "mode", c->aprs == 2 ? "APRS HF" : c->aprs ? "APRS" : c->ftx_mode == 8 ? "FT8" : c->ftx_mode == 4 ? "FT4" : "WSPR");
            jbuf_item_end(&j);
        }
        jbuf_raw(&j, "]");
        iq_json(&j);
        wf_json(&j, eng, since, since ? 200 : 400);
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/cw")) {
        const size_t cap = 262144;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
#ifdef HAVE_CW
        cw_json(&j, 200);
#else
        jbuf_key(&j, "cw");
        jbuf_raw(&j, "{");
        jbuf_kv_bool(&j, "ready", false);
        jbuf_kv_str(&j, "error", "this build has no CW decoder (FFTW missing)");
        jbuf_raw(&j, "}");
#endif
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/rtty")) {
        const size_t cap = 262144;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
#ifdef HAVE_CW
        rtty_json(&j, 200);
#else
        jbuf_key(&j, "rtty");
        jbuf_raw(&j, "{\"bands\":[],\"spots\":[]}");
#endif
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/aprs")) { // ?t=<stations changed since, UNIX s>&seq=<packets after>
        char v[32];
        int64_t t = 0, sq = 0;
        if (http_param(req->query, "t", v, sizeof(v)) == 0) t = strtoll(v, NULL, 10);
        if (http_param(req->query, "seq", v, sizeof(v)) == 0) sq = strtoll(v, NULL, 10);
        const size_t cap = 2500000;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
        jbuf_kv_bool(&j, "enabled", g.cfg.aprs);
        aprs_json(&j, t, sq);
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/compare")) { // antenna comparison, last hour (0.37.0)
        const size_t cap = 16000;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
        compare_json(&j, (int64_t) time(NULL));
        jbuf_kv_int(&j, "merged", (long long) wsprnet_merged());
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/ftx")) {
        const size_t cap = 400000;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
#ifdef HAVE_CW
        ftx_json(&j, 1000);
#else
        jbuf_kv_bool(&j, "enabled", false);
#endif
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (get && !strcmp(req->path, "/api/spots")) {
        const size_t cap = 900000;
        char *buf = malloc(cap);
        if (!buf) {
            respond_json(resp, NULL, -1);
            return;
        }
        char age[16] = "", lim[16] = "";
        struct spot_filter f;
        memset(&f, 0, sizeof(f));
        http_param(req->query, "age", age, sizeof(age));
        f.max_age_s = atoi(age) > 0 ? atoi(age) * 60 : 3600;
        if (f.max_age_s > 24 * 3600) f.max_age_s = 24 * 3600;
        http_param(req->query, "band", f.band, sizeof(f.band));
        http_param(req->query, "mode", f.mode, sizeof(f.mode));
        http_param(req->query, "src", f.src, sizeof(f.src));
        http_param(req->query, "cont", f.cont, sizeof(f.cont));
        http_param(req->query, "need", f.need, sizeof(f.need));
        http_param(req->query, "q", f.q, sizeof(f.q));
        for (char *c = f.q; *c; ++c) *c = (char) toupper((unsigned char) *c);
        http_param(req->query, "limit", lim, sizeof(lim));
        f.limit = atoi(lim) > 0 && atoi(lim) <= 2000 ? atoi(lim) : 500;
        struct jbuf j;
        jbuf_init(&j, buf, cap);
        jbuf_raw(&j, "{");
        dxcc_json(&j);
        dxlog_json(&j);
        cluster_json(&j);
        spotlist_json(&j, &f);
        jbuf_raw(&j, "}");
        respond_json(resp, buf, jbuf_done(&j));
        return;
    }
    if (post && !strcmp(req->path, "/api/spots/clear")) {
        spotlist_clear();
        respond_text(resp, 200, "application/json", "{\"ok\":true}");
        return;
    }
    if (post && !strcmp(req->path, "/api/clear")) {
        state_clear_history();
#ifdef HAVE_CW
        cw_clear_spots();
        rtty_clear_spots();
        ftx_clear();
#endif
        respond_text(resp, 200, "application/json", "{\"ok\":true}");
        return;
    }
    respond_text(resp, (get || post) ? 404 : 405, "text/plain", "not found");
}

