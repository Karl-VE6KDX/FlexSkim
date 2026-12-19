// SPDX-License-Identifier: GPL-3.0-or-later
/// @file cw_replay.c
/// @brief Runs an IQ recording from OctoSkim's "Record 60 s" (float WAV, I left, Q right) through the CW skimmer and
/// prints the spots and each signal's copy. Usage: cw_replay <file.wav> <band> <centre MHz> [MASTER.SCP folder]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cw.h"
#include "cw_model.h"
#include "scp.h"

static int spots;
static void on_spot(const struct cw_spot *sp, void *user) {
    (void) user;
    (void) sp;
    ++spots;
}

static void nap(long ms) {
    const struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s <file.wav> <band> <centre MHz> [folder with MASTER.SCP]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) {
        perror(argv[1]);
        return 1;
    }
    unsigned char h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        fprintf(stderr, "not a WAV file\n");
        return 1;
    }
    uint32_t rate = 0;
    uint16_t fmt = 0, ch = 0, bits = 0;
    for (;;) {
        unsigned char c[8];
        if (fread(c, 1, 8, f) != 8) {
            fprintf(stderr, "no data chunk\n");
            return 1;
        }
        const uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t) c[7] << 24;
        if (!memcmp(c, "fmt ", 4)) {
            unsigned char b[40] = {0};
            if (fread(b, 1, len < 40 ? len : 40, f) == 0) return 1;
            if (len > 40) fseek(f, len - 40, SEEK_CUR);
            fmt = b[0] | b[1] << 8;
            ch = b[2] | b[3] << 8;
            rate = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t) b[7] << 24;
            bits = b[14] | b[15] << 8;
        } else if (!memcmp(c, "data", 4)) break;
        else fseek(f, len + (len & 1), SEEK_CUR);
    }
    if (fmt != 3 || ch != 2 || bits != 32) {
        fprintf(stderr, "need 2-channel 32-bit float (got format %u, %u ch, %u bits)\n", fmt, ch, bits);
        return 1;
    }
    if (argc > 4) {
        scp_init(argv[4], true);
        printf("known-calls list: %s\n", scp_ready() ? "loaded" : "not loaded");
    }
    if (cw_model_init() != 0) {
        fprintf(stderr, "model: %s\n", cw_model_error());
        return 1;
    }
    printf("ONNX Runtime %s, %u samples/s\n", cw_model_ort_version(), rate);
    struct cw_band *b = cw_band_start(argv[2], atof(argv[3]), (int) rate, on_spot, NULL);
    if (!b) return 1;
    float buf[2 * 4096];
    size_t n, total = 0;
    clock_t c0 = clock();
    struct timespec w0, w1;
    clock_gettime(CLOCK_MONOTONIC, &w0);
    while ((n = fread(buf, 8, 4096, f)) > 0) {
        while (cw_band_space(b) < n) nap(2);
        cw_band_push(b, buf, n);
        total += n;
    }
    // pad 3 s of silence so the last words get committed
    memset(buf, 0, sizeof(buf));
    for (size_t pad = 0; pad < rate * 3; pad += 4096) {
        while (cw_band_space(b) < 4096) nap(2);
        cw_band_push(b, buf, 4096);
    }
    while (cw_band_space(b) < (size_t) rate * 4) nap(5);
    nap(300);
    clock_gettime(CLOCK_MONOTONIC, &w1);
    const double wall = (w1.tv_sec - w0.tv_sec) + (w1.tv_nsec - w0.tv_nsec) / 1e9;
    printf("\n%.1f s of IQ in %.1f s wall, %.1f s CPU (%.0f%% of one core in real time); %d spots\n\n",
           (double) total / rate, wall, (double) (clock() - c0) / CLOCKS_PER_SEC,
           100.0 * (double) (clock() - c0) / CLOCKS_PER_SEC / ((double) total / rate), spots);
#ifdef __linux__
    FILE *st = fopen("/proc/self/status", "r");
    char line[128];
    while (st && fgets(line, sizeof(line), st))
        if (!strncmp(line, "VmHWM", 5) || !strncmp(line, "VmRSS", 5)) printf("%s", line);
    if (st) fclose(st);
#endif
    cw_band_dump(b);
    cw_band_stop(b);
    return 0;
}
