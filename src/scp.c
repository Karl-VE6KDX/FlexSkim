// SPDX-License-Identifier: GPL-3.0-or-later
/// @file scp.c
/// @brief Super Check Partial list (see scp.h).
#include "scp.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "platform.h"

#ifdef _WIN32
#include <wininet.h>
#elif defined(HAVE_CURL)
#include <curl/curl.h>
#endif

#define SCP_URL "https://www.supercheckpartial.com/MASTER.SCP"
#define MAX_AGE_S (7 * 24 * 3600)
#define CALL_LEN 16

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char (*calls)[CALL_LEN];
static size_t ncalls;
static time_t file_time;
static char path[600], status[160] = "not loaded";
static _Atomic bool enabled, started;
static pthread_t thr;

static int cmp_call(const void *a, const void *b) { return strcmp((const char *) a, (const char *) b); }

/// Reads MASTER.SCP: one call per line, '#' lines are comments. Returns the number of calls or -1.
static long load(void) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t cap = 65536, n = 0;
    char (*v)[CALL_LEN] = malloc(cap * CALL_LEN);
    char line[128];
    while (v && fgets(line, sizeof(line), f)) {
        if (line[0] == '#') continue;
        size_t l = 0;
        while (line[l] && !isspace((unsigned char) line[l])) ++l;
        if (l < 3 || l >= CALL_LEN) continue;
        if (n == cap) {
            char (*nv)[CALL_LEN] = realloc(v, cap * 2 * CALL_LEN);
            if (!nv) break;
            v = nv;
            cap *= 2;
        }
        for (size_t i = 0; i < l; ++i) v[n][i] = (char) toupper((unsigned char) line[i]);
        v[n][l] = '\0';
        ++n;
    }
    fclose(f);
    if (!v || n < 1000) { // not a call list (an error page, an empty file)
        free(v);
        return -1;
    }
    qsort(v, n, CALL_LEN, cmp_call);
    struct stat st;
    pthread_mutex_lock(&lock);
    free(calls);
    calls = v;
    ncalls = n;
    file_time = stat(path, &st) == 0 ? st.st_mtime : 0;
    pthread_mutex_unlock(&lock);
    return (long) n;
}

/// Downloads SCP_URL to path (through a .tmp file). Returns 0 or -1 with status set.
static int download(void) {
    char tmp[620];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        snprintf(status, sizeof(status), "can't write %s", tmp);
        return -1;
    }
    int rc = -1;
#ifdef _WIN32
    HINTERNET inet = InternetOpenA("OctoSkim/" OCTOSKIM_VERSION, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    HINTERNET h = inet ? InternetOpenUrlA(inet, SCP_URL, NULL, 0,
                                          INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_UI, 0)
                       : NULL;
    DWORD code = 0, len = sizeof(code);
    if (h) HttpQueryInfoA(h, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &len, NULL);
    if (h && code == 200) {
        char buf[8192];
        DWORD r = 0;
        rc = 0;
        while (InternetReadFile(h, buf, sizeof(buf), &r) && r > 0)
            if (fwrite(buf, 1, r, f) != r) rc = -1;
    } else snprintf(status, sizeof(status), "download failed (%s %lu)", h ? "HTTP" : "WinINet error",
                    h ? (unsigned long) code : (unsigned long) GetLastError());
    if (h) InternetCloseHandle(h);
    if (inet) InternetCloseHandle(inet);
#elif defined(HAVE_CURL)
    CURL *c = curl_easy_init();
    if (c) {
        curl_easy_setopt(c, CURLOPT_URL, SCP_URL);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "OctoSkim/" OCTOSKIM_VERSION);
        const CURLcode r = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        if (r == CURLE_OK && code == 200) rc = 0;
        else snprintf(status, sizeof(status), "download failed (%s, HTTP %ld)", curl_easy_strerror(r), code);
        curl_easy_cleanup(c);
    }
#else
    snprintf(status, sizeof(status), "this build can't download (no libcurl); put MASTER.SCP in %s by hand", path);
#endif
    if (fclose(f) != 0) rc = -1;
    if (rc == 0) {
        remove(path); // Windows rename doesn't replace
        if (rename(tmp, path) != 0) rc = -1;
    }
    if (rc != 0) remove(tmp);
    return rc;
}

static void nap_s(int s) {
    for (int i = 0; i < s * 10 && atomic_load(&enabled); ++i) {
        const struct timespec ts = {0, 100 * 1000000L};
        nanosleep(&ts, NULL);
    }
}

static void *scp_main(void *arg) {
    (void) arg;
    for (;;) {
        if (atomic_load(&enabled)) {
            struct stat st;
            const bool have = stat(path, &st) == 0;
            if (!have || time(NULL) - st.st_mtime > MAX_AGE_S) {
                fprintf(stderr, "[scp] downloading %s\n", SCP_URL);
                if (download() == 0) {
                    const long n = load();
                    if (n > 0) {
                        snprintf(status, sizeof(status), "downloaded");
                        fprintf(stderr, "[scp] %ld known calls\n", n);
                    } else snprintf(status, sizeof(status), "downloaded file isn't a call list");
                } else {
                    fprintf(stderr, "[scp] %s\n", status);
                    nap_s(6 * 3600); // try again in 6 hours
                    continue;
                }
            }
        }
        // check once an hour (and soon after being switched on)
        for (int i = 0; i < 3600 * 10; ++i) {
            const bool was = atomic_load(&enabled);
            const struct timespec ts = {0, 100 * 1000000L};
            nanosleep(&ts, NULL);
            if (!was && atomic_load(&enabled)) break;
        }
    }
    return NULL;
}

void scp_init(const char *dir, bool on) {
    if (atomic_exchange(&started, true)) return;
    snprintf(path, sizeof(path), "%s/MASTER.SCP", dir);
    atomic_store(&enabled, on);
    const long n = load();
    if (n > 0) {
        snprintf(status, sizeof(status), "loaded");
        fprintf(stderr, "[scp] %ld known calls from %s\n", n, path);
    }
    if (pthread_create(&thr, NULL, scp_main, NULL) == 0) pthread_detach(thr);
}

void scp_set_enabled(bool on) { atomic_store(&enabled, on); }

bool scp_ready(void) {
    pthread_mutex_lock(&lock);
    const bool r = atomic_load(&enabled) && ncalls > 0;
    pthread_mutex_unlock(&lock);
    return r;
}

bool scp_known(const char *call) {
    char key[CALL_LEN];
    snprintf(key, sizeof(key), "%s", call);
    bool found = false;
    pthread_mutex_lock(&lock);
    if (ncalls) {
        found = bsearch(key, calls, ncalls, CALL_LEN, cmp_call) != NULL;
        const char *sl = strchr(call, '/');
        if (!found && sl) { // portable: try the longer part
            const char *a = call, *b = sl + 1;
            const size_t la = (size_t) (sl - call), lb = strlen(b);
            if (lb >= la) snprintf(key, sizeof(key), "%s", b);
            else snprintf(key, sizeof(key), "%.*s", (int) la, a);
            found = bsearch(key, calls, ncalls, CALL_LEN, cmp_call) != NULL;
        }
    }
    pthread_mutex_unlock(&lock);
    return found;
}

void scp_json(struct jbuf *j) {
    jbuf_key(j, "scp");
    jbuf_raw(j, "{");
    pthread_mutex_lock(&lock);
    jbuf_kv_bool(j, "on", atomic_load(&enabled));
    jbuf_kv_int(j, "calls", (long long) ncalls);
    char d[16] = "";
    if (file_time) strftime(d, sizeof(d), "%Y-%m-%d", gmtime(&file_time));
    jbuf_kv_str(j, "date", d);
    jbuf_kv_str(j, "status", status);
    pthread_mutex_unlock(&lock);
    jbuf_raw(j, "}");
}
