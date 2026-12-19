// SPDX-License-Identifier: GPL-3.0-or-later
/// @file vita49.h
/// @brief Parses the VITA-49 header of the radio's UDP stream packets.
///
/// FlexRadio packet class codes, as used by kc2g-flex-tools/nDAX and flexclient (not in FlexRadio's public wiki):
///   0x0123  DAX audio, reduced bandwidth: 24 kHz mono int16 big-endian (nDAX's default, "send_reduced_bw_dax")
///   0x03E3  IF narrow float32 big-endian (remote audio / high-bandwidth DAX)
#ifndef OCTOSKIM_VITA49_H
#define OCTOSKIM_VITA49_H

#include <stddef.h>
#include <stdint.h>

#define FLEX_OUI 0x001C2DU
#define FLEX_CLASS_DAX_REDUCED 0x0123U
#define FLEX_CLASS_IF_NARROW 0x03E3U

struct vita_packet {
    uint8_t type;            ///< VITA packet type (1 = IF data with stream ID, 3 = extension data with stream ID)
    uint8_t count;           ///< 4-bit packet counter
    uint32_t stream_id;
    uint32_t oui;
    uint16_t info_class;
    uint16_t packet_class;
    uint8_t tsi;             ///< 0 none, 1 UTC, 2 GPS, 3 other
    uint8_t tsf;             ///< 0 none, 1 sample count, 2 real time (ps), 3 free running
    uint32_t ts_int;
    uint64_t ts_frac;
    const uint8_t *payload;
    size_t payload_len;      ///< Bytes
};

/// @return 0 on success, -1 if the datagram is not a well-formed VITA-49 packet with a stream ID.
int vita_parse(const uint8_t *buf, size_t len, struct vita_packet *out);

/// Converts payload samples to float in [-1, 1). Returns number of samples written (at most max_out).
size_t vita_payload_s16be(const struct vita_packet *p, float *out, size_t max_out);
size_t vita_payload_f32be(const struct vita_packet *p, float *out, size_t max_out, int stride);

#endif // OCTOSKIM_VITA49_H
