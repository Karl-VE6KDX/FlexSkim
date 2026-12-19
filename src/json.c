// SPDX-License-Identifier: GPL-3.0-or-later
#include "json.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void jbuf_init(struct jbuf *j, char *buf, size_t len) {
    j->buf = buf;
    j->len = len;
    j->pos = 0;
    j->overflow = false;
    j->need_comma = false;
    if (len) buf[0] = '\0';
}

static void put(struct jbuf *j, const char *s, size_t n) {
    if (j->overflow || j->pos + n + 1 > j->len) {
        j->overflow = true;
        return;
    }
    memcpy(j->buf + j->pos, s, n);
    j->pos += n;
    j->buf[j->pos] = '\0';
}

static void putf(struct jbuf *j, const char *fmt, ...) {
    char tmp[64];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) put(j, tmp, (size_t) n < sizeof(tmp) ? (size_t) n : sizeof(tmp) - 1);
}

void jbuf_raw(struct jbuf *j, const char *s) {
    const size_t n = strlen(s);
    put(j, s, n);
    j->need_comma = !(n && (s[n - 1] == '{' || s[n - 1] == '[' || s[n - 1] == ':' || s[n - 1] == ','));
}

void jbuf_str(struct jbuf *j, const char *s) {
    put(j, "\"", 1);
    for (const unsigned char *p = (const unsigned char *) (s ? s : ""); *p; ++p) {
        if (*p == '"' || *p == '\\') {
            const char e[2] = {'\\', (char) *p};
            put(j, e, 2);
        } else if (*p < 0x20 || *p == 0x7f) {
            putf(j, "\\u%04x", *p);
        } else {
            put(j, (const char *) p, 1);
        }
    }
    put(j, "\"", 1);
    j->need_comma = true;
}

void jbuf_key(struct jbuf *j, const char *k) {
    if (j->need_comma) put(j, ",", 1);
    jbuf_str(j, k);
    put(j, ":", 1);
    j->need_comma = false;
}

void jbuf_kv_str(struct jbuf *j, const char *k, const char *v) {
    jbuf_key(j, k);
    jbuf_str(j, v);
}

void jbuf_kv_int(struct jbuf *j, const char *k, long long v) {
    jbuf_key(j, k);
    putf(j, "%lld", v);
    j->need_comma = true;
}

void jbuf_kv_num(struct jbuf *j, const char *k, double v, int decimals) {
    jbuf_key(j, k);
    if (isfinite(v)) putf(j, "%.*f", decimals, v);
    else put(j, "null", 4);
    j->need_comma = true;
}

void jbuf_kv_bool(struct jbuf *j, const char *k, bool v) {
    jbuf_key(j, k);
    put(j, v ? "true" : "false", v ? 4 : 5);
    j->need_comma = true;
}

void jbuf_item_begin(struct jbuf *j) {
    if (j->need_comma) put(j, ",", 1);
    put(j, "{", 1);
    j->need_comma = false;
}

void jbuf_item_end(struct jbuf *j) {
    put(j, "}", 1);
    j->need_comma = true;
}

int jbuf_done(struct jbuf *j) { return j->overflow ? -1 : (int) j->pos; }
