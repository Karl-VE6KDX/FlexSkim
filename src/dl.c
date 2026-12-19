// SPDX-License-Identifier: GPL-3.0-or-later
/// @file dl.c
/// @brief See dl.h.
#include "dl.h"

#include <stdio.h>

#include "platform.h"

#ifdef _WIN32
#include <wininet.h>
#elif defined(HAVE_CURL)
#include <curl/curl.h>
#endif

int dl_file(const char *url, const char *path, char *err, size_t errlen) {
    char tmp[700];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) {
        snprintf(err, errlen, "can't write %s", tmp);
        return -1;
    }
    int rc = -1;
#ifdef _WIN32
    HINTERNET inet = InternetOpenA("OctoSkim/" OCTOSKIM_VERSION, INTERNET_OPEN_TYPE_PRECONFIG, NULL, NULL, 0);
    HINTERNET h = inet ? InternetOpenUrlA(inet, url, NULL, 0,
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
    } else snprintf(err, errlen, "download failed (%s %lu)", h ? "HTTP" : "WinINet error",
                    h ? (unsigned long) code : (unsigned long) GetLastError());
    if (h) InternetCloseHandle(h);
    if (inet) InternetCloseHandle(inet);
#elif defined(HAVE_CURL)
    CURL *c = curl_easy_init();
    if (c) {
        curl_easy_setopt(c, CURLOPT_URL, url);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, f);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 60L);
        curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "OctoSkim/" OCTOSKIM_VERSION);
        const CURLcode r = curl_easy_perform(c);
        long code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
        if (r == CURLE_OK && code == 200) rc = 0;
        else snprintf(err, errlen, "download failed (%s, HTTP %ld)", curl_easy_strerror(r), code);
        curl_easy_cleanup(c);
    }
#else
    snprintf(err, errlen, "this build can't download (no libcurl)");
#endif
    if (fclose(f) != 0) rc = -1;
    if (rc == 0) {
        remove(path); // Windows rename doesn't replace
        if (rename(tmp, path) != 0) rc = -1;
    }
    if (rc != 0) remove(tmp);
    return rc;
}
