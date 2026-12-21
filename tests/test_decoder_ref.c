// SPDX-License-Identifier: GPL-3.0-or-later
/// @file test_decoder_ref.c
/// @brief Regression test for OctoSkim's decoders on real and simulated recordings (0.27.0).
///
///   test_decoder_ref wspr <slot.wav> <slot.ref> <dial MHz>
///       Decodes one recorded 2-minute WSPR slot (Deep, as OctoSkim runs it) with an empty callsign hash table and
///       checks every decode against <slot.ref>: the output of WSJT-X 2.7.0/3.0.1 wsprd -C 500 -o 4 -d on the same
///       file (WSJT-X's "Deep"). SNR, DT, frequency, drift and message must all match, line for line.
///   test_decoder_ref fst4 <period> <W|Q> <file.wav> <expected message | @file.ref>
///       Decodes a WSJT-X fst4sim signal (W = FST4W, Q = FST4) and checks that the sent message is found, or decodes
///       an on-air recording and checks every decode against file.ref (SNR, DT, audio Hz, message), both ways.
///   test_decoder_ref ft8|ft4 <file.wav> <expected message | @file.ref>
///       The same for FT8 / FT4 with WSJT-X's decoders (0.34.0), Deep, AP for VE6KDX. The FT8 references are WSJT-X
///       3.0.2's own decodes of VE6KDX's 20 m recordings (21-Dec).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "decoder.h"
#ifdef HAVE_FST4
#include "decoder_fst4.h"
#endif

static float *read_wav(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    if (!f) { fprintf(stderr, "cannot open %s\n", path); exit(2); }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f) - 44;
    fseek(f, 44, SEEK_SET);
    *n = (size_t) sz / 2;
    int16_t *s = malloc((size_t) sz);
    float *x = malloc(*n * sizeof(float));
    if (!s || !x || fread(s, 2, *n, f) != *n) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    fclose(f);
    for (size_t k = 0; k < *n; ++k) x[k] = s[k] / 32768.0f;
    free(s);
    return x;
}

/// Collapses runs of spaces, trims the ends.
static void squash(char *s) {
    char *o = s;
    bool sp = true;
    for (const char *p = s; *p; ++p) {
        if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
            if (!sp) *o++ = ' ';
            sp = true;
        } else *o++ = *p, sp = false;
    }
    if (o > s && o[-1] == ' ') o--;
    *o = 0;
    char *z; // "-0.0" and "0.0" are the same DT
    while ((z = strstr(s, " -0.0 "))) memmove(z + 1, z + 2, strlen(z + 2) + 1);
}

static int test_wspr(const char *wav, const char *ref, double dial) {
    char dir[] = "/tmp/fsrefXXXXXX"; // empty settings folder: no callsign hash table from earlier slots
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    decoder_wspr_config(1, dir);
    size_t n;
    float *x = read_wav(wav, &n);
    struct decode_result r[200];
    const int k = decoder_run(MODE_WSPR, x, n, r, 200);
    free(x);
    char got[200][160];
    for (int i = 0; i < k; ++i) {
        snprintf(got[i], sizeof(got[i]), "%d %.1f %.6f %d %.40s %.8s %d", r[i].snr_db, r[i].dt_s, dial + r[i].audio_freq_hz / 1e6,
                 r[i].drift_hz, r[i].callsign, r[i].grid, r[i].power_dbm);
        squash(got[i]);
    }
    FILE *f = fopen(ref, "r");
    if (!f) { fprintf(stderr, "cannot open %s\n", ref); return 2; }
    char line[256], want[200][160];
    int m = 0;
    while (m < 200 && fgets(line, sizeof(line), f)) {
        char *p = strchr(line, ' '); // drop the HHMM column
        if (!p) continue;
        snprintf(want[m], sizeof(want[m]), "%s", p);
        squash(want[m]);
        if (want[m][0]) m++;
    }
    fclose(f);
    int bad = 0;
    for (int i = 0; i < m; ++i) {
        bool hit = false;
        for (int j = 0; j < k && !hit; ++j) hit = !strcmp(want[i], got[j]);
        if (!hit) { printf("MISSING  %s\n", want[i]); bad++; }
    }
    for (int j = 0; j < k; ++j) {
        bool hit = false;
        for (int i = 0; i < m && !hit; ++i) hit = !strcmp(want[i], got[j]);
        if (!hit) { printf("EXTRA    %s\n", got[j]); bad++; }
    }
    printf("%s: %d decodes, WSJT-X %d, %d differences\n", wav, k, m, bad);
    return bad ? 1 : 0;
}

static int test_fst4(int period, bool w, const char *wav, const char *expect) {
#ifdef HAVE_FST4
    char dir[] = "/tmp/fsrefXXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    fst4_config(dir, "VE6KDX");
    size_t n;
    float *x = read_wav(wav, &n);
    struct fst4_result r[50];
    const int k = fst4_decode(x, n, period, w, 0, r, 50);
    free(x);
    char got[50][160];
    for (int i = 0; i < k; ++i) {
        snprintf(got[i], sizeof(got[i]), "%d %.1f %.0f %.40s", r[i].snr_db, r[i].dt_s, r[i].audio_hz, r[i].msg);
        squash(got[i]);
        printf("  %4d %5.1f %6.0f  %s\n", r[i].snr_db, r[i].dt_s, r[i].audio_hz, r[i].msg);
    }
    if (expect[0] == '@') { // a recording: every decode must match the reference list (snr dt Hz message), both ways
        FILE *f = fopen(expect + 1, "r");
        if (!f) { fprintf(stderr, "cannot open %s\n", expect + 1); return 2; }
        char want[50][200], line[160];
        int m = 0, bad = 0;
        while (m < 50 && fgets(line, sizeof(line), f)) {
            snprintf(want[m], sizeof(want[m]), "%s", line);
            squash(want[m]);
            if (want[m][0]) m++;
        }
        fclose(f);
        for (int i = 0; i < m; ++i) {
            bool hit = false;
            for (int j = 0; j < k && !hit; ++j) hit = !strcmp(want[i], got[j]);
            if (!hit) { printf("MISSING  %s\n", want[i]); bad++; }
        }
        for (int j = 0; j < k; ++j) {
            bool hit = false;
            for (int i = 0; i < m && !hit; ++i) hit = !strcmp(want[i], got[j]);
            if (!hit) { printf("EXTRA    %s\n", got[j]); bad++; }
        }
        printf("%s: %d decodes, reference %d, %d differences\n", wav, k, m, bad);
        return bad ? 1 : 0;
    }
    int found = 0;
    for (int i = 0; i < k; ++i) found |= !strcmp(r[i].msg, expect);
    printf("%s: %d decode(s), \"%s\" %s\n", wav, k, expect, found ? "found" : "NOT FOUND");
    return found ? 0 : 1;
#else
    (void) period, (void) w, (void) wav, (void) expect;
    printf("built without FST4: skipped\n");
    return 77;
#endif
}

static int test_ftx(int mode, const char *wav, const char *expect) {
#ifdef HAVE_FST4
    fst4_config(NULL, "VE6KDX");
    wsjtx_ftx_config(3);
    size_t n;
    float *x = read_wav(wav, &n);
    static struct wsjtx_ftx_result r[200];
    const int k0 = mode == 8 ? wsjtx_ft8_decode(x, n, wsjtx_ftx_ctx_new(), 0, r, 200) : wsjtx_ft4_decode(x, n, 0, r, 200);
    free(x);
    char got[200][160];
    int k = 0;
    for (int i = 0; i < k0; ++i) {
        if (r[i].nap != 0 && r[i].qual < 0.17f) continue; // "?" decodes: OctoSkim doesn't report them
        snprintf(got[k], sizeof(got[k]), "%d %.1f %.0f %.40s", r[i].snr_db, r[i].dt_s, r[i].audio_hz, r[i].msg);
        squash(got[k]);
        printf("  %4d %5.1f %6.0f  %s\n", r[i].snr_db, r[i].dt_s, r[i].audio_hz, r[i].msg);
        k++;
    }
    if (expect[0] == '@') {
        FILE *f = fopen(expect + 1, "r");
        if (!f) { fprintf(stderr, "cannot open %s\n", expect + 1); return 2; }
        char want[200][160], line[160];
        int m = 0, bad = 0;
        while (m < 200 && fgets(line, sizeof(line), f)) {
            snprintf(want[m], sizeof(want[m]), "%s", line);
            squash(want[m]);
            if (want[m][0]) m++;
        }
        fclose(f);
        for (int i = 0; i < m; ++i) {
            bool hit = false;
            for (int j = 0; j < k && !hit; ++j) hit = !strcmp(want[i], got[j]);
            if (!hit) { printf("MISSING  %s\n", want[i]); bad++; }
        }
        for (int j = 0; j < k; ++j) {
            bool hit = false;
            for (int i = 0; i < m && !hit; ++i) hit = !strcmp(want[i], got[j]);
            if (!hit) { printf("EXTRA    %s\n", got[j]); bad++; }
        }
        printf("%s: %d decodes, WSJT-X %d, %d differences\n", wav, k, m, bad);
        return bad ? 1 : 0;
    }
    int found = 0;
    for (int i = 0; i < k0; ++i) found |= !strcmp(r[i].msg, expect);
    printf("%s: %d decode(s), \"%s\" %s\n", wav, k0, expect, found ? "found" : "NOT FOUND");
    return found ? 0 : 1;
#else
    (void) mode, (void) wav, (void) expect;
    printf("built without the WSJT-X decoders: skipped\n");
    return 77;
#endif
}

int main(int argc, char **argv) {
    if (argc == 4 && !strcmp(argv[1], "ft8")) return test_ftx(8, argv[2], argv[3]);
    if (argc == 4 && !strcmp(argv[1], "ft4")) return test_ftx(4, argv[2], argv[3]);
    if (argc == 5 && !strcmp(argv[1], "wspr")) return test_wspr(argv[2], argv[3], atof(argv[4]));
    if (argc == 6 && !strcmp(argv[1], "fst4")) return test_fst4(atoi(argv[2]), argv[3][0] == 'W', argv[4], argv[5]);
    fprintf(stderr, "usage: %s wspr <wav> <ref> <dial MHz> | fst4 <period> <W|Q> <wav> <message> | ft8|ft4 <wav> <message>\n", argv[0]);
    return 2;
}
