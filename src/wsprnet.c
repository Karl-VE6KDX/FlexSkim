// SPDX-License-Identifier: GPL-3.0-or-later
#include "wsprnet.h"

#include <stdio.h>

#if !defined(HAVE_CURL) && !defined(_WIN32)

bool wsprnet_available(void) { return false; }
int wsprnet_start(const char *base_url, const char *rcall, const char *rgrid) {
    (void) base_url;
    (void) rcall;
    (void) rgrid;
    fprintf(stderr, "[wsprnet] this build has no libcurl; install libcurl4-openssl-dev and rebuild to upload\n");
    return -1;
}
void wsprnet_stop(void) {}
unsigned long wsprnet_merged(void) { return 0; }
void wsprnet_stats(unsigned long *sent, unsigned long *failed, int *queued) {
    *sent = *failed = 0;
    *queued = 0;
}
void wsprnet_report(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n) {
    wsprnet_report_mode(slot_start, dial_hz, r, n, 2);
}
void wsprnet_report_mode(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n, int mode) {
    (void) mode;
    (void) slot_start;
    (void) dial_hz;
    (void) r;
    (void) n;
}

#else

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <windows.h>
#include <wininet.h>
#else
#include <curl/curl.h>
#endif

#define QUEUE_LEN 1024
#define URL_LEN 640
#ifndef OCTOSKIM_VERSION
#define OCTOSKIM_VERSION "dev"
#endif
#define APP_VERSION "OctoSkim-" OCTOSKIM_VERSION
/* WSPRnet's spot list shows only ~10 characters of the version field, so send just the name there. */
// WSPRnet's Version column shows about 10 characters ("OctoSkim-0.13.0" came out as "OctoSkim-0"), so the release
// goes in as "OctoSkim" + the middle number of the version (0.22.x -> "OctoSkim22"), VE6KDX's choice 15-Dec.
static const char *wsprnet_version(void) {
    static char v[16];
    if (!v[0]) {
        const char *dot = strchr(OCTOSKIM_VERSION, '.');
        snprintf(v, sizeof(v), "OctoSkim%d", dot ? atoi(dot + 1) : 0);
    }
    return v;
}
#define WSPRNET_VERSION wsprnet_version()

static char queue[QUEUE_LEN][URL_LEN];
static int q_stage[QUEUE_LEN]; // how many delayed retries this report has had
static int q_head, q_tail, q_count;
// Reports that failed their quick retries wait here and go back in the queue 2, 5 and 10 minutes later, after the
// even-minute rush at WSPRnet (VE6KDX saw WinINet 12002 timeouts on about 0.3% of spots).
#define LATER_LEN 256
static const int later_delay_s[] = {120, 300, 600};
#define LATER_STAGES ((int) (sizeof(later_delay_s) / sizeof(later_delay_s[0])))
static struct { char url[URL_LEN]; int stage; time_t due; } later[LATER_LEN];
static int n_later;
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_cond = PTHREAD_COND_INITIALIZER;
#define WORKERS 4 // parallel uploads: WSPRnet often takes seconds per spot, and a busy slot brings 50-100 spots
static pthread_t workers[WORKERS];
static int nworkers;
static bool running;
static char base[256], rcall_esc[64], rgrid_esc[32];
static unsigned long sent, failed;

bool wsprnet_available(void) { return true; }

// ---- HTTP GET backend: libcurl on Linux, WinINet on Windows ----
#ifdef _WIN32
static HINTERNET inet;
static int http_init(void) {
    // WinINet allows only 2 connections per server by default (HTTP/1.1); let all upload threads work at once.
    DWORD conns = 8;
    InternetSetOptionA(NULL, INTERNET_OPTION_MAX_CONNS_PER_SERVER, &conns, sizeof(conns));
    InternetSetOptionA(NULL, INTERNET_OPTION_MAX_CONNS_PER_1_0_SERVER, &conns, sizeof(conns));
    inet = InternetOpenA(APP_VERSION, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    return inet ? 0 : -1;
}
static void http_cleanup(void) {
    if (inet) InternetCloseHandle(inet);
    inet = NULL;
}
static void http_thread_done(void) {} // the WinINet session handle is shared and thread-safe
/// Returns true on HTTP 2xx. *code gets the HTTP status (0 if none); err a short reason on failure.
static bool http_get(const char *url, long *code, char *err, size_t errlen) {
    *code = 0;
    const DWORD timeout = 20000;
    InternetSetOptionA(inet, INTERNET_OPTION_CONNECT_TIMEOUT, (LPVOID) &timeout, sizeof(timeout));
    InternetSetOptionA(inet, INTERNET_OPTION_RECEIVE_TIMEOUT, (LPVOID) &timeout, sizeof(timeout));
    HINTERNET h = InternetOpenUrlA(inet, url, NULL, 0,
                                   INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_UI, 0);
    if (!h) {
        snprintf(err, errlen, "WinINet error %lu", (unsigned long) GetLastError());
        return false;
    }
    DWORD status = 0, len = sizeof(status);
    if (HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &len, NULL)) *code = (long) status;
    char sink[1024];
    DWORD r = 0;
    while (InternetReadFile(h, sink, sizeof(sink), &r) && r > 0) {}
    InternetCloseHandle(h);
    snprintf(err, errlen, "OK");
    return *code >= 200 && *code < 300;
}
#else
static _Thread_local CURL *curl; // one handle (and kept-alive connection) per upload thread
static size_t discard(char *ptr, size_t size, size_t nmemb, void *user) {
    (void) ptr;
    (void) user;
    return size * nmemb;
}
static int http_init(void) { return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? 0 : -1; }
static void http_thread_done(void) {
    if (curl) curl_easy_cleanup(curl);
    curl = NULL;
}
static void http_cleanup(void) { curl_global_cleanup(); }
static bool http_get(const char *url, long *code, char *err, size_t errlen) {
    *code = 0;
    if (!curl) curl = curl_easy_init(); // used by the worker thread only
    if (!curl) {
        snprintf(err, errlen, "curl init failed");
        return false;
    }
    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, APP_VERSION);
    const CURLcode rc = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, code);
    snprintf(err, errlen, "%s", curl_easy_strerror(rc));
    return rc == CURLE_OK && *code >= 200 && *code < 300;
}
#endif

/// Percent-encodes everything but unreserved characters (RFC 3986).
static void url_escape(const char *in, char *out, size_t len) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *) in; *p && o + 4 < len; ++p) {
        if ((*p >= 'A' && *p <= 'Z') || (*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-' ||
            *p == '_' || *p == '.' || *p == '~') {
            out[o++] = (char) *p;
        } else {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        }
    }
    out[o] = '\0';
}

// A band skimmed on two antennas at once (side by side, 0.37.0) decodes each station twice in the same slot. Spots wait
// here for a few seconds so only the better copy of each one goes to WSPRnet.
#define PEND_LEN 600
#define PEND_HOLD_S 30
static struct pend {
    char key[64];      // slot/call/band/mode, "" = free
    int64_t slot, dial;
    struct decode_result r;
    int mode;
    time_t due;
} pend[PEND_LEN];
static unsigned long merged; // second copies left out

static void spot_url(char *url, size_t len, int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int mode) {
    const time_t t = (time_t) slot_start;
    struct tm tm;
    gmtime_r(&t, &tm);
    char call[64], grid[32];
    url_escape(r->callsign, call, sizeof(call));
    url_escape(r->grid, grid, sizeof(grid));
    char dbm[16] = "";
    if (r->power_dbm != INT32_MIN) snprintf(dbm, sizeof(dbm), "%d", r->power_dbm);
    snprintf(url, len,
             "%s?function=wspr&rcall=%s&rgrid=%s&rqrg=%.6f&date=%02d%02d%02d&time=%02d%02d&sig=%d&dt=%.1f"
             "&drift=%d&tqrg=%.6f&tcall=%s&tgrid=%s&dbm=%s&version=%s&mode=%d",
             base, rcall_esc, rgrid_esc, dial_hz / 1e6, tm.tm_year % 100, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, r->snr_db, r->dt_s, r->drift_hz, (dial_hz + r->audio_freq_hz) / 1e6, call, grid, dbm,
             WSPRNET_VERSION, mode);
}

/// Moves held spots whose time has come (all when stopping) into the queue. Caller holds q_lock.
static void pend_flush(time_t now, bool all) {
    for (int i = 0; i < PEND_LEN && q_count < QUEUE_LEN; ++i) {
        if (!pend[i].key[0] || (!all && pend[i].due > now)) continue;
        spot_url(queue[q_tail], URL_LEN, pend[i].slot, pend[i].dial, &pend[i].r, pend[i].mode);
        q_stage[q_tail] = 0;
        q_tail = (q_tail + 1) % QUEUE_LEN;
        q_count++;
        pend[i].key[0] = 0;
    }
}

static bool pend_any(void) { // caller holds q_lock
    for (int k = 0; k < PEND_LEN; ++k)
        if (pend[k].key[0]) return true;
    return false;
}

static void *worker_main(void *arg) {
    (void) arg;
    char url[URL_LEN];
    pthread_mutex_lock(&q_lock);
    while (running || q_count > 0 || n_later > 0 || pend_any()) {
        // Put waiting reports whose time has come back in the queue (all of them when stopping).
        const time_t now = time(NULL);
        pend_flush(now, !running);
        for (int i = 0; i < n_later && q_count < QUEUE_LEN;) {
            if (running && later[i].due > now) {
                ++i;
                continue;
            }
            snprintf(queue[q_tail], URL_LEN, "%s", later[i].url);
            q_stage[q_tail] = running ? later[i].stage : LATER_STAGES; // when stopping: one last try
            q_tail = (q_tail + 1) % QUEUE_LEN;
            q_count++;
            later[i] = later[--n_later];
        }
        if (q_count == 0) {
            if (!running && n_later == 0) break;
            struct timespec ts;
            clock_gettime(CLOCK_REALTIME, &ts);
            ts.tv_sec += 1; // look at the waiting reports again in a second
            pthread_cond_timedwait(&q_cond, &q_lock, &ts);
            continue;
        }
        memcpy(url, queue[q_head], URL_LEN);
        const int stage = q_stage[q_head];
        q_head = (q_head + 1) % QUEUE_LEN;
        q_count--;
        pthread_mutex_unlock(&q_lock);

        bool ok = false;
        long code = 0;
        char err[96];
        for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
            if (attempt) sleep(5 * attempt);
            ok = http_get(url, &code, err, sizeof(err));
            if (!ok)
                fprintf(stderr, "[wsprnet] upload failed (%s, HTTP %ld)%s\n", err, code,
                        attempt < 2 ? ", retrying" : stage < LATER_STAGES ? ", will try again later" : ", giving up on this report");
        }
        pthread_mutex_lock(&q_lock);
        if (ok) {
            sent++;
            if (stage > 0) fprintf(stderr, "[wsprnet] a delayed report went through on retry %d\n", stage);
        } else if (stage < LATER_STAGES && n_later < LATER_LEN && (code == 0 || code >= 500)) {
            // Timeouts and server errors are worth another go; a 4xx means WSPRnet rejected the report itself.
            snprintf(later[n_later].url, URL_LEN, "%s", url);
            later[n_later].stage = stage + 1;
            later[n_later].due = time(NULL) + later_delay_s[stage];
            n_later++;
        } else
            failed++;
    }
    pthread_mutex_unlock(&q_lock);
    http_thread_done();
    return NULL;
}

int wsprnet_start(const char *base_url, const char *rcall, const char *rgrid) {
    if (http_init() != 0) return -1;
    url_escape(rcall, rcall_esc, sizeof(rcall_esc));
    url_escape(rgrid, rgrid_esc, sizeof(rgrid_esc));
    snprintf(base, sizeof(base), "%s", base_url);
    running = true;
    nworkers = 0;
    for (int i = 0; i < WORKERS; ++i)
        if (pthread_create(&workers[i], NULL, worker_main, NULL) == 0) nworkers++;
    if (nworkers == 0) {
        running = false;
        return -1;
    }
    fprintf(stderr, "[wsprnet] uploading as %s %s to %s\n", rcall, rgrid, base);
    return 0;
}

static void enqueue(const char *url) {
    pthread_mutex_lock(&q_lock);
    if (q_count == QUEUE_LEN) {
        failed++;
        pthread_mutex_unlock(&q_lock);
        fprintf(stderr, "[wsprnet] upload queue full, dropping a report\n");
        return;
    }
    snprintf(queue[q_tail], URL_LEN, "%s", url);
    q_stage[q_tail] = 0;
    q_tail = (q_tail + 1) % QUEUE_LEN;
    q_count++;
    pthread_cond_signal(&q_cond);
    pthread_mutex_unlock(&q_lock);
}

void wsprnet_report(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n) {
    wsprnet_report_mode(slot_start, dial_hz, r, n, 2);
}

/// mode as WSJT-X sends it: 2 = WSPR, FST4W = minutes of the period (3 for FST4W-120, to tell it from WSPR; 5, 15, 30).
void wsprnet_report_mode(int64_t slot_start, int64_t dial_hz, const struct decode_result *r, int n, int mode) {
    if (!running || dial_hz <= 0) return;
    char url[URL_LEN];
    const double dial_mhz = dial_hz / 1e6;

    if (n <= 0) {
        snprintf(url, sizeof(url),
                 "%s?function=wsprstat&rcall=%s&rgrid=%s&rqrg=%.6f&tpct=0&tqrg=%.6f&dbm=0&version=%s&mode=%d", base,
                 rcall_esc, rgrid_esc, dial_mhz, dial_mhz, WSPRNET_VERSION, mode);
        enqueue(url);
        return;
    }

    pthread_mutex_lock(&q_lock);
    const time_t now = time(NULL);
    for (int i = 0; i < n; ++i) {
        char key[64];
        snprintf(key, sizeof(key), "%lld/%s/%lld/%d", (long long) slot_start, r[i].callsign, (long long) (dial_hz / 100000), mode);
        int hit = -1, free_i = -1;
        for (int k = 0; k < PEND_LEN && hit < 0; ++k) {
            if (!pend[k].key[0]) {
                if (free_i < 0) free_i = k;
                continue;
            }
            if (!strcmp(pend[k].key, key)) hit = k;
        }
        if (hit >= 0) { // the same station in the same slot on the same band, from the other antenna: keep the better
            merged++;
            if (r[i].snr_db > pend[hit].r.snr_db) pend[hit].r = r[i], pend[hit].dial = dial_hz;
            continue;
        }
        if (free_i < 0) { // full: send what is held now to make room
            pend_flush(now, true);
            for (int k = 0; k < PEND_LEN && free_i < 0; ++k)
                if (!pend[k].key[0]) free_i = k;
            if (free_i < 0) {
                failed++;
                continue;
            }
        }
        struct pend *e = &pend[free_i];
        snprintf(e->key, sizeof(e->key), "%s", key);
        e->slot = slot_start, e->dial = dial_hz, e->r = r[i], e->mode = mode;
        e->due = now + PEND_HOLD_S;
    }
    pthread_cond_signal(&q_cond);
    pthread_mutex_unlock(&q_lock);
}

unsigned long wsprnet_merged(void) {
    pthread_mutex_lock(&q_lock);
    const unsigned long m = merged;
    pthread_mutex_unlock(&q_lock);
    return m;
}

void wsprnet_stats(unsigned long *s, unsigned long *f, int *q) {
    pthread_mutex_lock(&q_lock);
    *s = sent;
    *f = failed;
    *q = q_count + n_later;
    for (int k = 0; k < PEND_LEN; ++k) *q += pend[k].key[0] != 0;
    pthread_mutex_unlock(&q_lock);
}

void wsprnet_stop(void) {
    if (!running) return;
    pthread_mutex_lock(&q_lock);
    running = false;
    const int pending = q_count + n_later + (pend_any() ? 1 : 0);
    pthread_cond_broadcast(&q_cond);
    pthread_mutex_unlock(&q_lock);
    if (pending) fprintf(stderr, "[wsprnet] sending %d queued report(s) before exit\n", pending);
    for (int i = 0; i < nworkers; ++i) pthread_join(workers[i], NULL);
    fprintf(stderr, "[wsprnet] %lu report(s) sent, %lu failed\n", sent, failed);
    http_cleanup();
}

#endif
