// SPDX-License-Identifier: GPL-3.0-or-later
/// @file aprs_replay.c
/// @brief Runs a WAV (OctoSkim's "Save slot audio: 2m" recordings, or any 12/24/48 kHz WAV, 16-bit or float, mono or
/// stereo = left) through the APRS decoder and prints the frame counts and packets.
/// Usage: aprs_replay [--hf] <file.wav> [more.wav ...]   (--hf: HF APRS 300 baud, tones 1600/1800 Hz)
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aprs.h"
#include "json.h"
#include "resample.h"

static float *read_wav(const char *path, size_t *n, uint32_t *rate) {
    FILE *f = fopen(path, "rb");
    if (!f) return perror(path), NULL;
    unsigned char h[12];
    if (fread(h, 1, 12, f) != 12 || memcmp(h, "RIFF", 4)) return fprintf(stderr, "%s: not a WAV\n", path), fclose(f), NULL;
    uint16_t fmt = 0, ch = 0, bits = 0;
    for (;;) {
        unsigned char c[8];
        if (fread(c, 1, 8, f) != 8) return fprintf(stderr, "%s: no data\n", path), fclose(f), NULL;
        const uint32_t len = c[4] | c[5] << 8 | c[6] << 16 | (uint32_t) c[7] << 24;
        if (!memcmp(c, "fmt ", 4)) {
            unsigned char b[40];
            if (len > sizeof(b) || fread(b, 1, len, f) != len) return fclose(f), NULL;
            fmt = (uint16_t) (b[0] | b[1] << 8), ch = (uint16_t) (b[2] | b[3] << 8);
            *rate = b[4] | b[5] << 8 | b[6] << 16 | (uint32_t) b[7] << 24;
            bits = (uint16_t) (b[14] | b[15] << 8);
            if (fmt == 0xFFFE && len >= 26) fmt = (uint16_t) (b[24] | b[25] << 8);
        } else if (!memcmp(c, "data", 4)) {
            const size_t bps = bits / 8u, nfr = len / (bps * ch);
            float *out = malloc(nfr * sizeof(float));
            unsigned char *raw = malloc(len);
            const size_t got = fread(raw, 1, len, f) / (bps * ch);
            for (size_t i = 0; i < got; ++i) {
                const unsigned char *p = raw + i * bps * ch;
                if (fmt == 3 && bits == 32) memcpy(&out[i], p, 4);
                else if (bits == 16) out[i] = (float) (int16_t) (p[0] | p[1] << 8) / 32768.0f;
                else out[i] = 0;
            }
            free(raw);
            fclose(f);
            *n = got;
            return out;
        } else fseek(f, (long) (len + (len & 1)), SEEK_CUR);
    }
}

int main(int argc, char **argv) {
    if (argc < 2) return fprintf(stderr, "usage: %s [--hf] <file.wav> ...\n", argv[0]), 2;
    aprs_reset();
    bool hf = false;
    for (int a = 1; a < argc; ++a) {
        if (!strcmp(argv[a], "--hf")) {
            hf = true;
            aprs_set_hf(10.1476, "HF", "file");
            continue;
        }
        size_t n = 0;
        uint32_t rate = 0;
        float *s = read_wav(argv[a], &n, &rate);
        if (!s) continue;
        struct decimator d;
        if (decimator_init(&d, (int) rate) != 0) {
            fprintf(stderr, "%s: rate %u is not a multiple of 12000\n", argv[a], rate);
            free(s);
            continue;
        }
        float *o = malloc((n / d.factor + 2) * sizeof(float));
        const size_t m = decimator_process(&d, s, n, o);
        if (hf) aprs_feed_hf(o, m);
        else aprs_feed(o, m);
        free(o);
        free(s);
    }
    static char buf[1 << 20];
    struct jbuf j;
    jbuf_init(&j, buf, sizeof(buf));
    jbuf_raw(&j, "{");
    aprs_json(&j, 0, 0);
    jbuf_raw(&j, "}");
    puts(buf);
    return 0;
}
