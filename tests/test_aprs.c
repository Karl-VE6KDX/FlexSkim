// SPDX-License-Identifier: GPL-3.0-or-later
/// @file test_aprs.c
/// @brief APRS tests: parser examples from the APRS spec, the APRS-IS passcode, and the AFSK 1200 demodulator on
/// synthetic packets (with noise, pre-emphasis / de-emphasis tilt and a clock offset).
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "aprs.h"
#include "sched.h"

static int fails;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fails++;                                                                                                   \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                \
            printf(__VA_ARGS__);                                                                                       \
            printf("\n");                                                                                              \
        }                                                                                                              \
    } while (0)

static uint16_t crc16(const uint8_t *p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b) c = (c & 1) ? (uint16_t) ((c >> 1) ^ 0x8408) : (uint16_t) (c >> 1);
    }
    return (uint16_t) (c ^ 0xFFFF);
}

static size_t addr(uint8_t *o, const char *call, int ssid, bool last, bool h) {
    for (int i = 0; i < 6; ++i) o[i] = (uint8_t) ((i < (int) strlen(call) ? call[i] : ' ') << 1);
    o[6] = (uint8_t) (0x60 | (ssid << 1) | (last ? 1 : 0) | (h ? 0x80 : 0));
    return 7;
}

/// AX.25 UI frame with FCS.
static size_t frame(uint8_t *o, const char *src, int sssid, const char *dst, const char *digi, bool used, const char *info) {
    size_t n = 0;
    n += addr(o + n, dst, 0, false, false);
    n += addr(o + n, src, sssid, !digi, false);
    if (digi) n += addr(o + n, digi, 1, true, used);
    o[n++] = 0x03, o[n++] = 0xF0;
    memcpy(o + n, info, strlen(info)), n += strlen(info);
    const uint16_t c = crc16(o, n);
    o[n++] = (uint8_t) (c & 0xFF), o[n++] = (uint8_t) (c >> 8);
    return n;
}

/// Bits on air: flags, stuffed data, flags; NRZI; AFSK at 12 kHz with a baud-rate error.
static size_t modulate_t(const uint8_t *f, size_t n, float *out, size_t cap, double tilt_db, double baud, double *phase,
                         double mark, double space) {
    int bits[8192], nb = 0;
    for (int k = 0; k < 30; ++k) for (int b = 0; b < 8; ++b) bits[nb++] = (0x7E >> b) & 1;
    int ones = 0;
    for (size_t i = 0; i < n; ++i)
        for (int b = 0; b < 8; ++b) {
            const int bit = (f[i] >> b) & 1;
            bits[nb++] = bit;
            ones = bit ? ones + 1 : 0;
            if (ones == 5) bits[nb++] = 0, ones = 0;
        }
    for (int k = 0; k < 4; ++k) for (int b = 0; b < 8; ++b) bits[nb++] = (0x7E >> b) & 1;
    int tone = 1; // NRZI: 0 = change tone
    size_t m = 0;
    const double spb = 12000.0 / baud;
    const double sg = pow(10.0, tilt_db / 20.0);
    double t = 0;
    for (int i = 0; i < nb; ++i) {
        if (!bits[i]) tone = !tone;
        t += spb;
        while (m < (size_t) t && m < cap) {
            const double fq = tone ? mark : space;
            *phase += 2 * M_PI * fq / 12000.0;
            out[m++] = (float) (0.3 * (tone ? 1.0 : sg) * sin(*phase));
        }
    }
    return m;
}

static size_t modulate(const uint8_t *f, size_t n, float *out, size_t cap, double tilt_db, double baud, double *phase) {
    return modulate_t(f, n, out, cap, tilt_db, baud, phase, 1200.0, 2200.0);
}

static double gauss(void) {
    const double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u)) * cos(2 * M_PI * v);
}

int main(void) {
    struct aprs_info a;
    { // station position box (0.29.1)
        double la = 0, lo = 0;
        CHECK(parse_latlon("45.4215, -75.6972", &la, &lo) == 0 && fabs(la - 45.4215) < 1e-6 && fabs(lo + 75.6972) < 1e-6, "latlon decimal");
        CHECK(parse_latlon("45\xc2\xb0 25' 17\" N - 75\xc2\xb0 41' 50\" W", &la, &lo) == 0 && fabs(la - 45.421389) < 1e-5 && fabs(lo + 75.697222) < 1e-5, "latlon dms");
        CHECK(parse_latlon("45 25.29 N 75 41.83 W", &la, &lo) == 0 && fabs(la - 45.4215) < 1e-4 && fabs(lo + 75.69717) < 1e-4, "latlon dm");
        CHECK(parse_latlon("45.4215 -75.6972", &la, &lo) == 0 && lo < 0, "latlon no comma");
        CHECK(parse_latlon("33.9 S 18.4 E", &la, &lo) == 0 && la < 0 && lo > 0, "latlon south east");
        CHECK(parse_latlon("95, 10", &la, &lo) != 0 && parse_latlon("hello", &la, &lo) != 0 && parse_latlon("112 W 54 N", &la, &lo) != 0, "latlon bad");
    }
    // APRS 1.0.1 spec examples
    CHECK(aprs_parse("APRS", "!4903.50N/07201.75W-Test 001234", 31, &a) == 0 && a.has_pos, "uncompressed");
    CHECK(fabs(a.lat - 49.058333) < 1e-4 && fabs(a.lon + 72.029167) < 1e-4, "lat/lon %f %f", a.lat, a.lon);
    CHECK(a.sym_table == '/' && a.sym_code == '-' && !strcmp(a.comment, "Test 001234"), "sym/comment %c%c '%s'",
          a.sym_table, a.sym_code, a.comment);
    CHECK(aprs_parse("APRS", "=/5L!!<*e7>7P[", 14, &a) == 0 && a.has_pos, "compressed");
    CHECK(fabs(a.lat - 49.5) < 1e-3 && fabs(a.lon + 72.75) < 1e-3, "compressed lat/lon %f %f", a.lat, a.lon);
    CHECK(a.sym_code == '>' && a.course == 88 && abs(a.speed - 67) <= 1, "compressed sym/crs/spd %c %d %d", a.sym_code,
          a.course, a.speed);
    CHECK(aprs_parse("APRS", "@092345z4903.50N/07201.75W>088/036", 34, &a) == 0 && a.has_pos && a.course == 88 &&
              a.speed == 67,
          "timestamped + course/speed %d %d", a.course, a.speed);
    CHECK(aprs_parse("APRS", ";LEADER   *092345z4903.50N/07201.75W>088/036", 44, &a) == 0 && !strcmp(a.name, "LEADER") &&
              a.has_pos && !a.killed,
          "object '%s'", a.name);
    CHECK(aprs_parse("APRS", ")AID #2!4903.50N/07201.75WA", 27, &a) == 0 && !strcmp(a.name, "AID #2") && a.has_pos,
          "item '%s'", a.name);
    CHECK(aprs_parse("S32U6T", "`(_fn\"Oj/", 9, &a) == 0 && a.has_pos, "mic-e");
    CHECK(fabs(a.lat - (33 + 25.64 / 60)) < 1e-3 && a.lon < 0, "mic-e lat/lon %f %f", a.lat, a.lon);
    CHECK(aprs_parse("APRS", "!4903.50N/07201.75W-/A=001234", 29, &a) == 0 && a.alt_m == 376, "altitude %d", a.alt_m);
    CHECK(aprs_parse("APRS", ":WU2Z     :Testing{003", 22, &a) == 0 && !strcmp(a.msg_to, "WU2Z") && !strcmp(a.type, "message"),
          "message to '%s'", a.msg_to);
    CHECK(aprs_parse("APRS", "$GPRMC,063909,A,3349.4302,N,11700.3721,W,43.022,89.3,291099,13.6,E*52", 70, &a) == 0 &&
              fabs(a.lat - 33.82384) < 1e-3 && fabs(a.lon + 117.00620) < 1e-3,
          "nmea %f %f", a.lat, a.lon);
    CHECK(aprs_passcode("N0CALL") == 13023, "passcode %d", aprs_passcode("N0CALL"));
    CHECK(aprs_passcode("n0call-10") == 13023, "passcode with ssid");

    // AX.25 to TNC2
    uint8_t f[512];
    size_t n = frame(f, "VE6KDX", 9, "APRS", "WIDE1", true, "!4903.50N/07201.75W>test");
    char tnc2[300], via[16];
    bool direct;
    CHECK(aprs_ax25_to_tnc2(f, n - 2, tnc2, sizeof(tnc2), &direct, via, sizeof(via)) == 0 &&
              !strcmp(tnc2, "VE6KDX-9>APRS,WIDE1-1*:!4903.50N/07201.75W>test") && !direct,
          "tnc2 '%s'", tnc2);

    // Demodulator: 40 packets with noise, tilt (+-6 dB) and baud error (+-1%).
    aprs_reset();
    aprs_set_home(51.85, -114.25, true);
    const size_t cap = 12000 * 4;
    float *au = calloc(cap, sizeof(float));
    int sent = 0;
    double ph = 0;
    srand(1);
    for (int k = 0; k < 40; ++k) {
        char info[80], call[8];
        snprintf(call, sizeof(call), "VE6T%c", 'A' + k % 26);
        snprintf(info, sizeof(info), "!51%02d.%02dN/114%02d.00W>packet %d", 10 + k % 40, k, k % 50, k);
        n = frame(f, call, k % 16, "APZTST", k % 3 ? "WIDE2" : NULL, k % 2, info);
        const double tilt = (k % 5 - 2) * 3.0, baud = 1200.0 * (1.0 + (k % 3 - 1) * 0.01);
        size_t m = modulate(f, n, au + 1000, cap - 3000, tilt, baud, &ph);
        for (size_t i = 0; i < m + 3000; ++i) au[i] += (float) ((getenv("NOISE") ? atof(getenv("NOISE")) : 0.03) * gauss()); // SNR around 20 dB
        aprs_feed(au, m + 3000);
        memset(au, 0, cap * sizeof(float));
        sent++;
    }
    static char js[1 << 20];
    struct jbuf j;
    jbuf_init(&j, js, sizeof(js));
    jbuf_raw(&j, "{");
    aprs_json(&j, 0, 0);
    jbuf_raw(&j, "}");
    jbuf_done(&j);
    const char *fr = strstr(js, "\"frames\":");
    const int got = fr ? atoi(fr + 9) : -1;
    printf("demodulated %d of %d packets\n", got, sent);
    for (int k = 0; k < sent; ++k) {
        char pat[32];
        snprintf(pat, sizeof(pat), "packet %d\"", k);
        if (!strstr(js, pat)) printf("  missed packet %d (tilt %+.0f dB, baud %+d%%, %s)\n", k, (k % 5 - 2) * 3.0, k % 3 - 1, k % 3 ? "via digi" : "direct");
    }
    CHECK(got >= 38, "only %d of %d packets decoded", got, sent);
    CHECK(strstr(js, "\"call\":\"VE6TA\"") && strstr(js, "packet 0"), "station list");

    // HF APRS (0.30.0): 300 baud, 1600/1800 Hz, the station off frequency by up to +-75 Hz, more noise.
    aprs_set_hf(10.1476, "30m", "test");
    int hf_sent = 0;
    for (int k = 0; k < 15; ++k) {
        char info[80], call[8];
        snprintf(call, sizeof(call), "VE7H%c", 'A' + k);
        snprintf(info, sizeof(info), "!49%02d.00N/123%02d.00W-hf packet %d", 10 + k, k, k);
        n = frame(f, call, 0, "APZTST", NULL, false, info);
        const double off = (k % 7 - 3) * 25.0, baud = 300.0 * (1.0 + (k % 3 - 1) * 0.005);
        size_t m = modulate_t(f, n, au + 1000, cap - 3000, 0, baud, &ph, 1600.0 + off, 1800.0 + off);
        for (size_t i = 0; i < m + 3000; ++i) au[i] += (float) (0.06 * gauss());
        aprs_feed_hf(au, m + 3000);
        memset(au, 0, cap * sizeof(float));
        hf_sent++;
    }
    jbuf_init(&j, js, sizeof(js));
    jbuf_raw(&j, "{");
    aprs_json(&j, 0, 0);
    jbuf_raw(&j, "}");
    jbuf_done(&j);
    const char *hf = strstr(js, "\"hf\":{");
    const char *hfr = hf ? strstr(hf, "\"frames\":") : NULL;
    const int hgot = hfr ? atoi(hfr + 9) : -1;
    printf("HF: demodulated %d of %d packets\n", hgot, hf_sent);
    for (int k = 0; k < hf_sent; ++k) {
        char pat[32];
        snprintf(pat, sizeof(pat), "hf packet %d\"", k);
        if (!strstr(js, pat)) printf("  missed HF packet %d (off %+.0f Hz)\n", k, (k % 7 - 3) * 25.0);
    }
    CHECK(hgot >= 14, "HF: only %d of %d packets decoded", hgot, hf_sent);
    CHECK(strstr(js, "\"call\":\"VE7HA\"") && strstr(js, "\"band\":\"30m\""), "HF station tagged 30m");
    free(au);
    if (fails) printf("%d failure(s)\n", fails);
    else printf("all APRS tests passed\n");
    return fails ? 1 : 0;
}
