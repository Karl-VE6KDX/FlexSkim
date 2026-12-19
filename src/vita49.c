// SPDX-License-Identifier: GPL-3.0-or-later
#include "vita49.h"

#include <string.h>

static uint32_t be32(const uint8_t *p) {
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) | ((uint32_t) p[2] << 8) | p[3];
}

int vita_parse(const uint8_t *buf, size_t len, struct vita_packet *out) {
    memset(out, 0, sizeof(*out));
    if (len < 8) return -1;
    const uint32_t h = be32(buf);
    out->type = (h >> 28) & 0xF;
    const int has_class = (h >> 27) & 1;
    const int has_trailer = (h >> 26) & 1;
    out->tsi = (h >> 22) & 3;
    out->tsf = (h >> 20) & 3;
    out->count = (h >> 16) & 0xF;
    const size_t words = h & 0xFFFF;
    if (out->type != 1 && out->type != 3) return -1; // we only want packets that carry a stream ID
    if (words * 4 > len || words < 2) return -1;

    size_t w = 1;
    out->stream_id = be32(buf + 4 * w++);
    if (has_class) {
        if (w + 2 > words) return -1;
        out->oui = be32(buf + 4 * w) & 0x00FFFFFF;
        const uint32_t c2 = be32(buf + 4 * (w + 1));
        out->info_class = c2 >> 16;
        out->packet_class = c2 & 0xFFFF;
        w += 2;
    }
    if (out->tsi) {
        if (w + 1 > words) return -1;
        out->ts_int = be32(buf + 4 * w++);
    }
    if (out->tsf) {
        if (w + 2 > words) return -1;
        out->ts_frac = ((uint64_t) be32(buf + 4 * w) << 32) | be32(buf + 4 * (w + 1));
        w += 2;
    }
    const size_t end = words - (has_trailer ? 1 : 0);
    if (end < w) return -1;
    out->payload = buf + 4 * w;
    out->payload_len = 4 * (end - w);
    return 0;
}

size_t vita_payload_s16be(const struct vita_packet *p, float *out, size_t max_out) {
    size_t n = p->payload_len / 2;
    if (n > max_out) n = max_out;
    for (size_t i = 0; i < n; ++i) {
        const int16_t v = (int16_t) (((uint16_t) p->payload[2 * i] << 8) | p->payload[2 * i + 1]);
        out[i] = v / 32768.0f;
    }
    return n;
}

size_t vita_payload_f32be(const struct vita_packet *p, float *out, size_t max_out, int stride) {
    const size_t total = p->payload_len / 4;
    size_t n = 0;
    for (size_t i = 0; i < total && n < max_out; i += (size_t) stride) {
        const uint32_t u = be32(p->payload + 4 * i);
        float f;
        memcpy(&f, &u, sizeof(f));
        out[n++] = f;
    }
    return n;
}
