// SPDX-License-Identifier: GPL-3.0-or-later
/// spot_inject: send one test spot to a radio's Panadapter.
///   spot_inject <radio-ip> <MHz> <CALL> [GRID] [dBm] [SNR]
/// Example: spot_inject 192.168.1.50 14.097100 TEST1 DO21 23 -18
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "flex_api.h"
#include "spots.h"

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <radio-ip> <MHz> <CALL> [GRID] [dBm] [SNR]\n", argv[0]);
        return 1;
    }
    struct flex_api api;
    if (flex_api_connect(&api, argv[1], NULL, NULL) != 0) return 1;

    const struct spot sp = {
        .rx_freq_mhz = strtod(argv[2], NULL),
        .callsign = argv[3],
        .grid = argc > 4 ? argv[4] : NULL,
        .power_dbm = argc > 5 ? atoi(argv[5]) : INT32_MIN,
        .snr_db = argc > 6 ? atoi(argv[6]) : 0,
        .mode = "WSPR",
        .timestamp = (int64_t) time(NULL),
        .lifetime_s = 600,
    };
    char cmd[1024];
    spot_format_add(cmd, sizeof(cmd), &sp);
    printf("Sending: %s\n", cmd);
    uint32_t code = 1;
    char msg[128] = "";
    if (flex_api_call(&api, &code, msg, sizeof(msg), 3000, "%s", cmd) != 0) return 1;
    if (code == 0) printf("OK, spot index %s\n", msg);
    else printf("Radio refused it: 0x%08X %s\n", code, msg);
    flex_api_close(&api);
    return code == 0 ? 0 : 1;
}
