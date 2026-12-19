// SPDX-License-Identifier: GPL-3.0-or-later
#include "spots.h"

#include <stdio.h>

#define SPOT_SPACE '\x7f'

// Copies src into dst, replacing spaces with 0x7F and dropping characters that would break the line protocol.
static void encode_field(char *dst, size_t dstlen, const char *src) {
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 1 < dstlen; ++i) {
        const char c = src[i];
        if (c == '\r' || c == '\n' || c == '|' || c == '=') continue;
        dst[j++] = (c == ' ') ? SPOT_SPACE : c;
    }
    dst[j] = '\0';
}

int spot_format_add(char *out, size_t outlen, const struct spot *sp) {
    char call[32], mode[16], comment[96], raw[96], source[32], color[16] = "";
    encode_field(call, sizeof(call), sp->callsign);
    encode_field(mode, sizeof(mode), sp->mode ? sp->mode : "WSPR");

    // Tooltip text: "<GRID> <POWER>dBm <SNR>dB"
    int n = 0;
    raw[0] = '\0';
    if (sp->grid && sp->grid[0]) n += snprintf(raw + n, sizeof(raw) - n, "%s ", sp->grid);
    if (sp->power_dbm != INT32_MIN) n += snprintf(raw + n, sizeof(raw) - n, "%ddBm ", sp->power_dbm);
    snprintf(raw + n, sizeof(raw) - n, "%+ddB", sp->snr_db);
    encode_field(comment, sizeof(comment), sp->comment ? sp->comment : raw);
    encode_field(source, sizeof(source), sp->source ? sp->source : mode);
    if (sp->color) encode_field(color, sizeof(color), sp->color);

    return snprintf(out, outlen,
                    "spot add rx_freq=%.6f callsign=%s mode=%s source=%s timestamp=%lld lifetime_seconds=%d "
                    "comment=%s%s%s",
                    sp->rx_freq_mhz, call, mode, source, (long long) sp->timestamp, sp->lifetime_s, comment,
                    color[0] ? " color=" : "", color);
}
