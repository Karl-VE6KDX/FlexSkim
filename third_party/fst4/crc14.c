// SPDX-License-Identifier: GPL-3.0-or-later
// CRC-14 (poly 0x2757) for WSJT-X's FT8/FT4 code: the same result as boost::augmented_crc<14, 0x2757> that
// WSJT-X's lib/crc14.cpp returns (the data already ends in 14 zero bits; no initial value, no final XOR).
#include <stdbool.h>

static unsigned short aug_crc14(const unsigned char *data, int length) {
    unsigned reg = 0;
    for (int i = 0; i < length; ++i)
        for (int b = 7; b >= 0; --b) {
            const unsigned top = (reg >> 13) & 1u;
            reg = ((reg << 1) | ((data[i] >> b) & 1u)) & 0x3FFFu;
            if (top) reg ^= 0x2757u;
        }
    return (unsigned short) reg;
}
short crc14(const unsigned char *data, int length) { return (short) aug_crc14(data, length); }
bool crc14_check(const unsigned char *data, int length) { return aug_crc14(data, length) == 0; }
