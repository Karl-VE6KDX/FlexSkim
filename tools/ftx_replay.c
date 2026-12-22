// SPDX-License-Identifier: GPL-3.0-or-later
/// @file ftx_replay.c
/// @brief Runs an IQ recording from OctoSkim's "Record 60 s" (float WAV, I left, Q right) through the FT8/FT4
/// decoder. Usage: ftx_replay <file.wav> <band> <centre MHz> <UTC start, e.g. 2026-12-12T21:47:22> [offset s]
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ftx.h"

static int ndec;
static void on_dec(const struct ftx_decode *d, void *user) {
    (void) user;
    char hms[16];
    const time_t t = (time_t) d->slot;
    strftime(hms, sizeof(hms), "%H%M%S", gmtime(&t));
    printf("%s %s %s %4d %5.1f %11.6f %-22s call=%s grid=%s%s\n", hms, d->band, d->mode, d->snr_db, d->dt_s, d->freq_mhz,
           d->text, d->call, d->grid, d->cq ? " CQ" : "");
    ++ndec;
}

static void nap(long ms) {
    const struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: %s <file.wav> <band> <centre MHz> <UTC start YYYY-MM-DDTHH:MM:SS> [offset s]\n", argv[0]);
        return 2;
    }
    FILE *f = fopen(argv[1], "rb");
    if (!f) return perror(argv[1]), 1;
    unsigned char h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4)) return fprintf(stderr, "not a WAV\n"), 1;
    uint32_t rate = 0;
    for (;;) {
        unsigned char c[8];
        if (fread(c, 1, 8, f) != 8) return fprintf(stderr, "no data\n"), 1;
        const uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t) c[7] << 24;
        if (!memcmp(c, "fmt ", 4)) {
            unsigned char b[40] = {0};
            if (fread(b, 1, len < 40 ? len : 40, f) == 0) return 1;
            if (len > 40) fseek(f, len - 40, SEEK_CUR);
            rate = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t) b[7] << 24;
        } else if (!memcmp(c, "data", 4)) break;
        else fseek(f, len + (len & 1), SEEK_CUR);
    }
    struct tm tm = {0};
    if (sscanf(argv[4], "%d-%d-%dT%d:%d:%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday, &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 6)
        return fprintf(stderr, "bad start time\n"), 1;
    tm.tm_year -= 1900;
    tm.tm_mon -= 1;
    double t0 = (double) timegm(&tm) + (argc > 5 ? atof(argv[5]) : 0.0);
    struct ftx_band *b = ftx_band_start(argv[2], atof(argv[3]), (int) rate, on_dec, NULL);
    if (!b) return fprintf(stderr, "band not covered\n"), 1;
    printf("%u samples/s, decoding %s\n", rate, ftx_band_describe(b));
    static float buf[2 * 96000];
    const size_t chunk = rate / 2 > 96000 ? 96000 : rate / 2;
    size_t n, total = 0;
    while ((n = fread(buf, 2 * sizeof(float), chunk, f)) > 0) {
        ftx_band_push_timed(b, buf, n, t0 + (double) total / rate);
        total += n;
        nap(80);
    }
    nap(1500);
    ftx_queue_drain();
    ftx_band_stop(b);
    printf("%d decodes\n", ndec);
    return 0;
}
