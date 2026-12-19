// SPDX-License-Identifier: GPL-3.0-or-later
/// @file httpd.h
/// @brief Minimal HTTP/1.0 server for the web GUI. One thread, one request per connection, LAN use only.
#ifndef FLEXSKIM_HTTPD_H
#define FLEXSKIM_HTTPD_H

#include <stdbool.h>
#include <stddef.h>

struct http_request {
    char method[8];
    char path[256];     ///< Without the query string
    char query[512];    ///< After '?', may be empty
    const char *body;   ///< NUL-terminated, may be empty
    size_t body_len;
    bool local;         ///< From this computer (loopback, or its own address)
    char token[72];     ///< X-FlexSkim-Token header (optional password, 0.28.0), "" if none
};

struct http_response {
    int status;
    const char *content_type;
    const char *extra_headers; ///< e.g. Content-Disposition; may be NULL
    const char *body;
    size_t body_len;
    void (*free_body)(void *); ///< Called after sending if non-NULL
};

typedef void (*http_handler)(const struct http_request *req, struct http_response *resp);

int httpd_start(int port, http_handler handler);
void httpd_stop(void);

/// Finds key in a query string or form body ("a=1&b=2"), URL-decodes it into out. Returns 0 if found.
int http_param(const char *qs, const char *key, char *out, size_t len);

#endif // FLEXSKIM_HTTPD_H
