// SPDX-License-Identifier: GPL-3.0-or-later
/// @file json.h
/// @brief Tiny JSON writer into a fixed buffer (enough for FlexSkim's API).
#ifndef FLEXSKIM_JSON_H
#define FLEXSKIM_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct jbuf {
    char *buf;
    size_t len, pos;
    bool overflow;
    bool need_comma;
};

void jbuf_init(struct jbuf *j, char *buf, size_t len);
void jbuf_raw(struct jbuf *j, const char *s);       ///< Appends s verbatim and resets the comma state after { or [
void jbuf_str(struct jbuf *j, const char *s);       ///< Appends a quoted, escaped string
void jbuf_key(struct jbuf *j, const char *k);       ///< Appends ,"k": as needed
void jbuf_kv_str(struct jbuf *j, const char *k, const char *v);
void jbuf_kv_int(struct jbuf *j, const char *k, long long v);
void jbuf_kv_num(struct jbuf *j, const char *k, double v, int decimals);
void jbuf_kv_bool(struct jbuf *j, const char *k, bool v);
void jbuf_item_begin(struct jbuf *j);               ///< Starts an array element: , then {
void jbuf_item_end(struct jbuf *j);                 ///< }
/// Returns length written, or -1 if the buffer overflowed.
int jbuf_done(struct jbuf *j);

#endif // FLEXSKIM_JSON_H
