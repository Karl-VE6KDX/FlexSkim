// SPDX-License-Identifier: GPL-3.0-or-later
/// @file aprs.c
/// @brief See aprs.h.
#include "aprs.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "platform.h"
#include "radio_status.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---------------------------------------------------------------------------------------------------------------
// Demodulators. Two modems on 12 kHz audio:
//   2 m:  AFSK 1200 baud, 1200/2200 Hz, 10 samples per bit; six tone weightings (FM pre-/de-emphasis differs).
//   HF:   AFSK 300 baud, 1600/1800 Hz (USB dial, 0.30.0), 40 samples per bit; seven tone offsets (-60..+60 Hz),
//         since an HF station can be off frequency by tens of Hz.
// Each variant: mark and space energy over one bit (sliding DFT), a digital PLL for the bit clock (the Dire Wolf
// method), NRZI, HDLC flags and bit stuffing, CRC-16 (FCS). A frame is kept once if any variant gets a good FCS.
// ---------------------------------------------------------------------------------------------------------------

#define NDEM 7
#define MAXSPB 40
#define MAXFRAME 400
#define BPN 63 // band-pass taps ahead of the tone filters: keeps the noise outside the AFSK band out

struct demod {
    float space_gain;   // weight of the space tone (de-emphasised or pre-emphasised audio)
    bool norm;          // normalise each tone by its own recent peak
    float mpk, spk;     // tone peaks (norm)
    // Sliding DFT at this variant's tones, over one bit.
    double rm_r, rm_i, rs_r, rs_i; // tone phasors
    double dm_r, dm_i, ds_r, ds_i; // their steps
    float cm[MAXSPB], sm[MAXSPB], cs[MAXSPB], ss[MAXSPB];
    float smi, smq, ssi, ssq;
    int32_t pll;
    bool last_sym;      // demodulated level of the previous sample (> 0 = mark)
    bool last_bit_sym;  // symbol at the previous bit sample (NRZI)
    uint8_t pat;        // last 8 bits (HDLC flag / stuffing detection)
    bool in_frame;
    uint8_t acc;
    int nacc;
    uint8_t buf[MAXFRAME];
    int nbuf;
};

struct modem {
    int src;               // APRS_SRC_2M or APRS_SRC_HF
    int spb, ndem;
    uint32_t pll_step;
    float bp[BPN];         // band-pass coefficients
    float bph[BPN * 2];    // its input history (doubled, so the newest BPN are contiguous)
    int bpp;
    int pos;
    unsigned renorm;
    struct demod d[NDEM];
    double lvl_sum;        // audio level (mean square) over the last second
    long lvl_n;
    float lvl_db;
    long tried;            // frames ended by a flag with 17+ bytes, any variant, good checksum or not (health counter)
    long frames;           // good, new packets
    int64_t last_tried_t;  // when tried last went up (UNIX s), for the 2 m "may be deaf" warning
};

static struct modem dm[2];

static pthread_mutex_t lk = PTHREAD_MUTEX_INITIALIZER;
static bool frame_src(const uint8_t *f, size_t n, int src);

static uint16_t crc16(const uint8_t *p, size_t n) {
    uint16_t c = 0xFFFF;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int b = 0; b < 8; ++b) c = (c & 1) ? (uint16_t) ((c >> 1) ^ 0x8408) : (uint16_t) (c >> 1);
    }
    return (uint16_t) (c ^ 0xFFFF);
}

static void modem_init(struct modem *m, int src, int baud, double mark, double space, const float *gains,
                       const double *offs, int ndem, double lo, double hi) {
    memset(m, 0, sizeof(*m));
    m->src = src;
    m->spb = APRS_RATE / baud;
    m->ndem = ndem;
    m->pll_step = (uint32_t) (4294967296.0 / m->spb + 0.5);
    m->lvl_db = -200.0f;
    for (int k = 0; k < ndem; ++k) {
        struct demod *d = &m->d[k];
        d->space_gain = gains[k];
        d->norm = gains[k] < 0;
        if (d->norm) d->space_gain = 1.0f;
        const double wm = 2.0 * M_PI * (mark + offs[k]) / APRS_RATE, ws = 2.0 * M_PI * (space + offs[k]) / APRS_RATE;
        d->rm_r = d->rs_r = 1;
        d->dm_r = cos(wm), d->dm_i = sin(wm), d->ds_r = cos(ws), d->ds_i = sin(ws);
    }
    double sum = 0;
    const double centre = (mark + space) / 2;
    for (int i = 0; i < BPN; ++i) {
        const double t = i - (BPN - 1) / 2.0, w = 0.54 - 0.46 * cos(2 * M_PI * i / (BPN - 1));
        const double f1 = lo / APRS_RATE, f2 = hi / APRS_RATE;
        const double h = t == 0 ? 2 * (f2 - f1) : (sin(2 * M_PI * f2 * t) - sin(2 * M_PI * f1 * t)) / (M_PI * t);
        m->bp[i] = (float) (h * w);
        sum += h * w * cos(2 * M_PI * centre / APRS_RATE * t);
    }
    for (int i = 0; i < BPN; ++i) m->bp[i] = (float) (m->bp[i] / sum);
}

static void demod_init(void) {
    // 2 m: same tones, different space weighting (last one normalises each tone by its own peak).
    const float g2[6] = {1.0f, 0.5f, 2.0f, 0.3f, 3.2f, -1.0f};
    const double o2[6] = {0, 0, 0, 0, 0, 0};
    modem_init(&dm[APRS_SRC_2M], APRS_SRC_2M, 1200, 1200.0, 2200.0, g2, o2, 6, 900.0, 2500.0);
    // HF: flat audio from an SSB receiver, but the station may be off frequency.
    const float gh[NDEM] = {1, 1, 1, 1, 1, 1, -1};
    const double oh[NDEM] = {0, -30, 30, -60, 60, -90, 0};
    modem_init(&dm[APRS_SRC_HF], APRS_SRC_HF, 300, 1600.0, 1800.0, gh, oh, NDEM, 1350.0, 2050.0);
}

static void hdlc_bit(struct modem *m, struct demod *d, int bit) {
    d->pat = (uint8_t) ((d->pat >> 1) | (bit << 7));
    if (d->pat == 0x7E) { // flag: end of a frame and/or start of the next
        // The flag's first 7 bits went in as data.
        if (d->in_frame && d->nacc == 7 && d->nbuf >= 17) {
            m->tried++;
            m->last_tried_t = (int64_t) time(NULL);
            frame_src(d->buf, (size_t) d->nbuf, m->src);
        }
        d->in_frame = true;
        d->nbuf = 0;
        d->nacc = 0;
        d->acc = 0;
        return;
    }
    if (d->pat == 0xFE) { // seven ones: abort / idle
        d->in_frame = false;
        return;
    }
    if ((d->pat & 0xFC) == 0x7C) return; // a 0 after five 1s: stuffed bit
    if (!d->in_frame) return;
    d->acc = (uint8_t) ((d->acc >> 1) | (bit << 7));
    if (++d->nacc == 8) {
        if (d->nbuf < MAXFRAME) d->buf[d->nbuf++] = d->acc;
        else d->in_frame = false;
        d->nacc = 0;
    }
}

static void demod_sample(struct modem *m, struct demod *d, float x) {
    // Sliding DFT: products of this sample with the tone phasors, summed over the last bit.
    const int p = m->pos;
    d->smi -= d->cm[p], d->smq -= d->sm[p], d->ssi -= d->cs[p], d->ssq -= d->ss[p];
    d->cm[p] = x * (float) d->rm_r, d->sm[p] = x * (float) d->rm_i;
    d->cs[p] = x * (float) d->rs_r, d->ss[p] = x * (float) d->rs_i;
    d->smi += d->cm[p], d->smq += d->sm[p], d->ssi += d->cs[p], d->ssq += d->ss[p];
    double t = d->rm_r * d->dm_r - d->rm_i * d->dm_i;
    d->rm_i = d->rm_r * d->dm_i + d->rm_i * d->dm_r, d->rm_r = t;
    t = d->rs_r * d->ds_r - d->rs_i * d->ds_i;
    d->rs_i = d->rs_r * d->ds_i + d->rs_i * d->ds_r, d->rs_r = t;
    float mk = sqrtf(d->smi * d->smi + d->smq * d->smq), sp = sqrtf(d->ssi * d->ssi + d->ssq * d->ssq);
    if (d->norm) {
        d->mpk = mk > d->mpk ? mk : d->mpk * 0.9995f;
        d->spk = sp > d->spk ? sp : d->spk * 0.9995f;
        mk /= d->mpk + 1e-9f;
        sp /= d->spk + 1e-9f;
    }
    const bool sym = mk > sp * d->space_gain;
    // PLL: one bit every 2^32/spb steps. A symbol change should come half way between two bit samples, i.e. when
    // the counter is near 0: pull it towards 0 at every change.
    const int32_t prev = d->pll;
    d->pll = (int32_t) ((uint32_t) d->pll + m->pll_step);
    if (prev > 0 && d->pll < 0) { // wrapped: sample this bit
        const int bit = sym == d->last_bit_sym; // NRZI: no change = 1
        d->last_bit_sym = sym;
        hdlc_bit(m, d, bit);
    }
    if (sym != d->last_sym) d->pll = (int32_t) ((double) d->pll * (d->in_frame ? 0.75 : 0.5));
    d->last_sym = sym;
}

static void modem_feed(struct modem *m, const float *s, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const float xin = s[i];
        m->lvl_sum += (double) xin * xin;
        m->bph[m->bpp] = m->bph[m->bpp + BPN] = xin;
        m->bpp = (m->bpp + 1) % BPN;
        const float *hist = m->bph + m->bpp; // oldest first
        float x = 0;
        for (int k = 0; k < BPN; ++k) x += hist[k] * m->bp[k];
        if (++m->lvl_n >= APRS_RATE) {
            const double ms = m->lvl_sum / (double) m->lvl_n;
            m->lvl_db = ms > 1e-20 ? (float) (10.0 * log10(ms)) : -200.0f;
            m->lvl_sum = 0;
            m->lvl_n = 0;
        }
        for (int k = 0; k < m->ndem; ++k) demod_sample(m, &m->d[k], x);
        m->pos = (m->pos + 1) % m->spb;
    }
    if (++m->renorm % 64 == 0) // keep the tone phasors on the unit circle
        for (int k = 0; k < m->ndem; ++k) {
            struct demod *d = &m->d[k];
            double a = hypot(d->rm_r, d->rm_i), b = hypot(d->rs_r, d->rs_i);
            d->rm_r /= a, d->rm_i /= a, d->rs_r /= b, d->rs_i /= b;
        }
}

static void rf_poll(void);

void aprs_feed(const float *s, size_t n) {
    rf_poll();
    modem_feed(&dm[APRS_SRC_2M], s, n);
}

void aprs_feed_hf(const float *s, size_t n) { modem_feed(&dm[APRS_SRC_HF], s, n); }

// ---------------------------------------------------------------------------------------------------------------
// AX.25
// ---------------------------------------------------------------------------------------------------------------

static bool ax25_addr(const uint8_t *a, char *out, size_t len, bool *hbit, bool *last) {
    char c[7];
    int k = 0;
    for (int i = 0; i < 6; ++i) {
        const char ch = (char) (a[i] >> 1);
        if (ch == ' ') continue;
        if (!isupper((unsigned char) ch) && !isdigit((unsigned char) ch)) return false;
        c[k++] = ch;
    }
    if (k == 0) return false;
    c[k] = 0;
    const int ssid = (a[6] >> 1) & 0x0F;
    if (ssid) snprintf(out, len, "%s-%d", c, ssid);
    else snprintf(out, len, "%s", c);
    *hbit = (a[6] & 0x80) != 0;
    *last = (a[6] & 1) != 0;
    return true;
}

int aprs_ax25_to_tnc2(const uint8_t *f, size_t n, char *out, size_t len, bool *direct, char *via, size_t vlen) {
    char dst[12], src[12], digi[8][12];
    bool h, last, used[8];
    int nd = 0;
    if (n < 16) return -1;
    if (!ax25_addr(f, dst, sizeof(dst), &h, &last) || last) return -1;
    if (!ax25_addr(f + 7, src, sizeof(src), &h, &last)) return -1;
    size_t p = 14;
    while (!last) {
        if (nd >= 8 || p + 7 > n) return -1;
        if (!ax25_addr(f + p, digi[nd], sizeof(digi[nd]), &used[nd], &last)) return -1;
        nd++;
        p += 7;
    }
    if (p + 2 > n || f[p] != 0x03 || f[p + 1] != 0xF0) return -1; // UI frame, no layer 3: APRS
    p += 2;
    int lastused = -1;
    for (int i = 0; i < nd; ++i)
        if (used[i]) lastused = i;
    // "TCPIP*" / "TCPXX*" on RF is not a digipeater: an iGate keyed up its internet path on the air (WA5LUY-11 on
    // 30 m, 18-Dec). Heard direct. (Still never gated: not_gateable() refuses TCPIP paths.)
    int realused = -1;
    for (int i = 0; i < nd; ++i)
        if (used[i] && strncmp(digi[i], "TCP", 3)) realused = i;
    size_t o = (size_t) snprintf(out, len, "%s>%s", src, dst);
    for (int i = 0; i < nd && o < len; ++i)
        o += (size_t) snprintf(out + o, len - o, ",%s%s", digi[i], i == lastused ? "*" : "");
    if (o + 2 >= len) return -1;
    out[o++] = ':';
    for (; p < n && o + 1 < len; ++p) {
        const uint8_t ch = f[p];
        if (ch == '\r' || ch == '\n') break;
        out[o++] = ch ? (char) ch : ' ';
    }
    out[o] = 0;
    *direct = realused < 0;
    via[0] = 0;
    // The station that repeated it: the last used digipeater, unless that's a WIDEn-N alias (the call is unknown).
    // (A digipeater that inserts its own call marks it used as well: "VE6RYC-1,WIDE2*".)
    for (int i = realused; i >= 0 && !via[0]; --i)
        if (used[i] && strncmp(digi[i], "WIDE", 4) && strncmp(digi[i], "RELAY", 5) && strncmp(digi[i], "TRACE", 5))
            snprintf(via, vlen, "%s", digi[i]);
    if (realused >= 0 && !via[0]) snprintf(via, vlen, "digi");
    return 0;
}

// ---------------------------------------------------------------------------------------------------------------
// APRS information field
// ---------------------------------------------------------------------------------------------------------------

static bool parse_uncompressed(const char *p, size_t n, struct aprs_info *a) {
    if (n < 19) return false;
    char la[9], lo[10];
    memcpy(la, p, 8), la[8] = 0;
    memcpy(lo, p + 9, 9), lo[9] = 0;
    for (int i = 0; i < 8; ++i) if (la[i] == ' ') la[i] = i < 2 ? '0' : '5'; // position ambiguity: middle of the box
    for (int i = 0; i < 9; ++i) if (lo[i] == ' ') lo[i] = i < 3 ? '0' : '5';
    if (la[4] != '.' || lo[5] != '.') return false;
    if (la[7] != 'N' && la[7] != 'S') return false;
    if (lo[8] != 'E' && lo[8] != 'W') return false;
    for (int i = 0; i < 7; ++i) if (i != 4 && !isdigit((unsigned char) la[i])) return false;
    for (int i = 0; i < 8; ++i) if (i != 5 && !isdigit((unsigned char) lo[i])) return false;
    const double lat = (la[0] - '0') * 10 + (la[1] - '0') + atof(la + 2) / 60.0;
    const double lon = (lo[0] - '0') * 100 + (lo[1] - '0') * 10 + (lo[2] - '0') + atof(lo + 3) / 60.0;
    if (lat > 90 || lon > 180) return false;
    a->lat = la[7] == 'S' ? -lat : lat;
    a->lon = lo[8] == 'W' ? -lon : lon;
    a->sym_table = p[8];
    a->sym_code = p[18];
    a->has_pos = true;
    const char *c = p + 19;
    size_t cn = n - 19;
    // Course/speed "ccc/sss" (knots)
    if (cn >= 7 && isdigit((unsigned char) c[0]) && isdigit((unsigned char) c[1]) && isdigit((unsigned char) c[2]) &&
        c[3] == '/' && isdigit((unsigned char) c[4]) && isdigit((unsigned char) c[5]) && isdigit((unsigned char) c[6]) &&
        a->sym_code != '_') {
        a->course = atoi(c) % 360;
        a->speed = (int) lround(atoi(c + 4) * 1.852);
        c += 7, cn -= 7;
    }
    snprintf(a->comment, sizeof(a->comment), "%.*s", (int) cn, c);
    return true;
}

static int b91(const char *p, int n) {
    int v = 0;
    for (int i = 0; i < n; ++i) {
        if (p[i] < 33 || p[i] > 123) return -1;
        v = v * 91 + (p[i] - 33);
    }
    return v;
}

static bool parse_compressed(const char *p, size_t n, struct aprs_info *a) {
    if (n < 13) return false;
    const char t = p[0];
    if (!(t == '/' || t == '\\' || (t >= 'A' && t <= 'Z') || (t >= 'a' && t <= 'j'))) return false;
    const int y = b91(p + 1, 4), x = b91(p + 5, 4);
    if (y < 0 || x < 0) return false;
    a->lat = 90.0 - y / 380926.0;
    a->lon = -180.0 + x / 190463.0;
    if (fabs(a->lat) > 90 || fabs(a->lon) > 180) return false;
    a->sym_table = t >= 'a' && t <= 'j' ? (char) ('0' + (t - 'a')) : t;
    a->sym_code = p[9];
    a->has_pos = true;
    const char c = p[10], s = p[11], T = p[12];
    if (c != ' ' && ((T - 33) & 0x18) != 0x10) {
        if (c >= '!' && c <= 'z') {
            a->course = ((c - 33) * 4) % 360;
            a->speed = (int) lround((pow(1.08, s - 33) - 1.0) * 1.852);
        } else if (c == '{') {
            ; // radio range: not shown
        }
    } else if (c != ' ' && ((T - 33) & 0x18) == 0x10) {
        const int cs = (c - 33) * 91 + (s - 33);
        a->alt_m = (int) lround(pow(1.002, cs) * 0.3048);
    }
    snprintf(a->comment, sizeof(a->comment), "%.*s", (int) (n - 13), p + 13);
    return true;
}

static bool parse_pos(const char *p, size_t n, struct aprs_info *a) {
    if (n >= 1 && isdigit((unsigned char) p[0])) return parse_uncompressed(p, n, a);
    return parse_compressed(p, n, a) || parse_uncompressed(p, n, a);
}

static bool parse_mice(const char *dest, const char *info, size_t n, struct aprs_info *a) {
    if (n < 9 || strlen(dest) < 6) return false;
    int dig[6];
    for (int i = 0; i < 6; ++i) {
        const char c = dest[i];
        if (c >= '0' && c <= '9') dig[i] = c - '0';
        else if (c >= 'A' && c <= 'J') dig[i] = c - 'A';
        else if (c >= 'P' && c <= 'Y') dig[i] = c - 'P';
        else if (c == 'K' || c == 'L' || c == 'Z') dig[i] = 0;
        else return false;
    }
    double lat = dig[0] * 10 + dig[1] + (dig[2] * 10 + dig[3] + (dig[4] * 10 + dig[5]) / 100.0) / 60.0;
    const bool north = dest[3] >= 'P' && dest[3] <= 'Z';
    const bool off100 = dest[4] >= 'P' && dest[4] <= 'Z';
    const bool west = dest[5] >= 'P' && dest[5] <= 'Z';
    int d = (unsigned char) info[1] - 28;
    if (off100) d += 100;
    if (d >= 180 && d <= 189) d -= 80;
    else if (d >= 190 && d <= 199) d -= 190;
    int m = (unsigned char) info[2] - 28;
    if (m >= 60) m -= 60;
    const int h = (unsigned char) info[3] - 28;
    double lon = d + (m + h / 100.0) / 60.0;
    if (lat > 90 || lon > 180 || m < 0 || h < 0 || d < 0) return false;
    a->lat = north ? lat : -lat;
    a->lon = west ? -lon : lon;
    const int sp = (unsigned char) info[4] - 28, dc = (unsigned char) info[5] - 28, se = (unsigned char) info[6] - 28;
    int speed = sp * 10 + dc / 10, course = (dc % 10) * 100 + se;
    if (speed >= 800) speed -= 800;
    if (course >= 400) course -= 400;
    a->speed = (int) lround(speed * 1.852);
    a->course = course > 0 && course <= 360 ? course % 360 : -1;
    a->sym_code = info[7];
    a->sym_table = info[8];
    a->has_pos = true;
    const char *c = info + 9;
    size_t cn = n - 9;
    if (cn >= 4 && c[3] == '}') { // altitude, base 91 metres above -10 km
        const int v = b91(c, 3);
        if (v >= 0) a->alt_m = v - 10000;
        c += 4, cn -= 4;
    } else if (cn >= 5 && (c[0] == '>' || c[0] == ']' || c[0] == '`' || c[0] == '\'') && c[4] == '}') {
        const int v = b91(c + 1, 3);
        if (v >= 0) a->alt_m = v - 10000;
        c += 5, cn -= 5;
    }
    snprintf(a->comment, sizeof(a->comment), "%.*s", (int) cn, c);
    snprintf(a->type, sizeof(a->type), "mic-e");
    return true;
}

static void find_altitude(struct aprs_info *a) {
    const char *p = strstr(a->comment, "/A=");
    if (p && strlen(p) >= 9) {
        bool ok = true;
        for (int i = 3; i < 9; ++i) ok &= isdigit((unsigned char) p[i]) || (i == 3 && p[i] == '-');
        if (ok) {
            a->alt_m = (int) lround(atoi(p + 3) * 0.3048);
            memmove((char *) p, p + 9, strlen(p + 9) + 1);
        }
    }
}

static double nmea_deg(const char *v, const char *hemi, int dd) {
    if (!v[0]) return NAN;
    const double raw = atof(v);
    const double deg = floor(raw / 100.0);
    double r = deg + (raw - deg * 100.0) / 60.0;
    (void) dd;
    if (hemi[0] == 'S' || hemi[0] == 'W') r = -r;
    return r;
}

static bool parse_nmea(const char *info, size_t n, struct aprs_info *a) {
    char b[200], *f[16];
    snprintf(b, sizeof(b), "%.*s", (int) n, info);
    int nf = 0;
    for (char *p = b; nf < 16;) {
        f[nf++] = p;
        char *c = strchr(p, ',');
        if (!c) break;
        *c = 0, p = c + 1;
    }
    if (!strncmp(b, "$GPRMC", 6) || !strncmp(b, "$GNRMC", 6)) {
        if (nf < 9 || f[2][0] != 'A') return false;
        a->lat = nmea_deg(f[3], f[4], 2), a->lon = nmea_deg(f[5], f[6], 3);
        a->speed = (int) lround(atof(f[7]) * 1.852), a->course = f[8][0] ? (int) atof(f[8]) % 360 : -1;
    } else if (!strncmp(b, "$GPGGA", 6) || !strncmp(b, "$GNGGA", 6)) {
        if (nf < 10 || atoi(f[6]) == 0) return false;
        a->lat = nmea_deg(f[2], f[3], 2), a->lon = nmea_deg(f[4], f[5], 3);
        a->alt_m = (int) lround(atof(f[9]));
    } else return false;
    if (isnan(a->lat) || isnan(a->lon)) return false;
    a->has_pos = true;
    a->sym_table = '/', a->sym_code = '>';
    return true;
}

int aprs_parse(const char *dest, const char *info, size_t n, struct aprs_info *a) {
    memset(a, 0, sizeof(*a));
    a->course = a->speed = -1;
    a->alt_m = -100000;
    if (n == 0) return -1;
    const char t = info[0];
    bool ok = false;
    switch (t) {
    case '!':
    case '=':
        snprintf(a->type, sizeof(a->type), "position");
        ok = parse_pos(info + 1, n - 1, a);
        break;
    case '/':
    case '@':
        snprintf(a->type, sizeof(a->type), "position");
        ok = n > 8 && parse_pos(info + 8, n - 8, a);
        break;
    case '`':
    case '\'':
    case 0x1c:
    case 0x1d:
        ok = parse_mice(dest, info, n, a);
        break;
    case ';':
        snprintf(a->type, sizeof(a->type), "object");
        if (n >= 18) {
            snprintf(a->name, sizeof(a->name), "%.9s", info + 1);
            for (int k = (int) strlen(a->name) - 1; k >= 0 && a->name[k] == ' '; --k) a->name[k] = 0;
            a->killed = info[10] == '_';
            ok = parse_pos(info + 18, n - 18, a) || a->name[0];
        }
        break;
    case ')': {
        snprintf(a->type, sizeof(a->type), "item");
        size_t k = 1;
        while (k < n && k < 11 && info[k] != '!' && info[k] != '_') ++k;
        if (k < n && k >= 4) {
            snprintf(a->name, sizeof(a->name), "%.*s", (int) (k - 1), info + 1);
            a->killed = info[k] == '_';
            ok = parse_pos(info + k + 1, n - k - 1, a) || a->name[0];
        }
        break;
    }
    case '>':
        snprintf(a->type, sizeof(a->type), "status");
        snprintf(a->comment, sizeof(a->comment), "%.*s", (int) (n - 1), info + 1);
        ok = true;
        break;
    case ':':
        if (n >= 11 && info[10] == ':') {
            snprintf(a->msg_to, sizeof(a->msg_to), "%.9s", info + 1);
            for (int k = (int) strlen(a->msg_to) - 1; k >= 0 && a->msg_to[k] == ' '; --k) a->msg_to[k] = 0;
            snprintf(a->type, sizeof(a->type), !strncmp(info + 11, "PARM.", 5) || !strncmp(info + 11, "UNIT.", 5) ||
                                                       !strncmp(info + 11, "EQNS.", 5) || !strncmp(info + 11, "BITS.", 5)
                                                   ? "telemetry"
                                                   : "message");
            snprintf(a->comment, sizeof(a->comment), "%.*s", (int) (n - 11), info + 11);
            ok = true;
        }
        break;
    case '_':
        snprintf(a->type, sizeof(a->type), "weather");
        snprintf(a->comment, sizeof(a->comment), "%.*s", (int) (n - 1), info + 1);
        ok = true;
        break;
    case 'T':
        snprintf(a->type, sizeof(a->type), "telemetry");
        snprintf(a->comment, sizeof(a->comment), "%.*s", (int) (n - 1), info + 1);
        ok = true;
        break;
    case '$':
        snprintf(a->type, sizeof(a->type), "position");
        ok = parse_nmea(info, n, a);
        break;
    case '<':
        snprintf(a->type, sizeof(a->type), "capabilities");
        ok = true;
        break;
    case '?':
        snprintf(a->type, sizeof(a->type), "query");
        ok = true;
        break;
    case '}':
        snprintf(a->type, sizeof(a->type), "third-party");
        ok = true;
        break;
    default:
        snprintf(a->type, sizeof(a->type), "other");
        snprintf(a->comment, sizeof(a->comment), "%.*s", (int) n, info);
        break;
    }
    if (a->has_pos && a->sym_code == '_' && !strcmp(a->type, "position")) snprintf(a->type, sizeof(a->type), "weather");
    find_altitude(a);
    // Comments end up in the page (escaped there); keep them printable.
    for (char *q = a->comment; *q; ++q)
        if ((unsigned char) *q < 32 || (unsigned char) *q > 126) *q = ' ';
    return ok ? 0 : -1;
}

int aprs_passcode(const char *call) {
    int h = 0x73E2;
    char c[16];
    size_t k = 0;
    for (; call[k] && call[k] != '-' && k < 10; ++k) c[k] = (char) toupper((unsigned char) call[k]);
    c[k] = 0;
    for (size_t i = 0; i < k; i += 2) {
        h ^= c[i] << 8;
        if (i + 1 < k) h ^= c[i + 1];
    }
    return h & 0x7FFF;
}

// ---------------------------------------------------------------------------------------------------------------
// Stations and packets
// ---------------------------------------------------------------------------------------------------------------

#define MAXST 1500
#define MAXPK 500
#define TRACK 24

struct station {
    char call[12];
    bool has_pos;
    double lat, lon;
    char tab, code;
    char comment[128];
    char status[80];
    char type[16];
    bool object, killed;
    char owner[12];   // object/item: who sent it
    int course, speed, alt;
    int64_t first, last, changed, last_direct;
    int n;
    char via[12];
    char band[6];     // where it was last heard: "2m", "30m"...
    float tlat[TRACK], tlon[TRACK];
    int ntr;
};

static struct station *st;
static int nst;
static struct pk {
    int64_t seq, t;
    char raw[300];
    char src[12];
    bool direct;
    char via[12];
    char band[6];
    char gate[12]; ///< iGate: "" (off), "sent", or why not ("TCPIP", "NOGATE", "internet", "query")
} pks[MAXPK];
static int64_t seq;
static long ndup;
static struct { uint16_t crc; double t; } recent[32];
static int nrecent;
static double home_lat, home_lon;
static bool have_home;
static double run_mhz;
static char run_ant[8], run_letter;
static int run_slice = -1;
static int64_t run_since;  // when the 2 m slice started (for the "may be deaf" warning)
// HF APRS (0.30.0): where it is decoded from
static double hf_mhz;
static char hf_band[6], hf_from[16];
// 2 m signal from the radio's own meter for the APRS slice (0.29.3): shows whether the slice hears anything at all.
static double rf_now = -200, rf_peak = -200, rf_peak_min = -200;
static int64_t rf_last_poll_ms, rf_min_start;

// iGate
static void igate_queue(const char *line);
static bool ig_on;
static char ig_call[16];
static long ig_sent;

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

void aprs_reset(void) {
    pthread_mutex_lock(&lk);
    demod_init();
    nrecent = 0;
    pthread_mutex_unlock(&lk);
}

void aprs_set_home(double lat, double lon, bool have) {
    pthread_mutex_lock(&lk);
    home_lat = lat, home_lon = lon, have_home = have;
    pthread_mutex_unlock(&lk);
}

/// Samples the APRS slice's signal meter twice a second; logs the minute's peak so a deaf slice shows in the log.
static void rf_poll(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    const int64_t ms = (int64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    if (ms - rf_last_poll_ms < 500) return;
    rf_last_poll_ms = ms;
    pthread_mutex_lock(&lk);
    const int sl = run_slice;
    pthread_mutex_unlock(&lk);
    double v;
    // "24kHz" (broadband around the slice): on VE6KDX's 6700 the DFM slice's LEVEL meter stayed at -100 dBm while it
    // decoded his IC-705 (0.29.3), so the in-filter level says nothing for FM.
    if (sl < 0 || (!rs_slice_meter(sl, "24kHz", &v) && !rs_slice_meter(sl, "LEVEL", &v))) return;
    pthread_mutex_lock(&lk);
    rf_now = v;
    if (v > rf_peak) rf_peak = v;
    const int64_t minute = ts.tv_sec / 60;
    bool log = false;
    double pk = 0;
    if (rf_min_start == 0) rf_min_start = minute;
    else if (minute != rf_min_start) {
        rf_peak_min = pk = rf_peak, rf_peak = v, rf_min_start = minute, log = true;
    }
    const long tried = dm[APRS_SRC_2M].tried, frames = dm[APRS_SRC_2M].frames;
    pthread_mutex_unlock(&lk);
    if (log)
        fprintf(stderr, "[aprs] 2 m signal on slice %c: now %.0f dBm, strongest in the last minute %.0f dBm (S9 = -73, S9+40 = "
                        "-33); %ld frames tried, %ld packets\n", run_letter, v, pk, tried, frames);
}

void aprs_set_running(double mhz, const char *ant, char letter, int slice) {
    pthread_mutex_lock(&lk);
    run_mhz = mhz;
    run_slice = slice;
    run_since = mhz > 0 ? (int64_t) time(NULL) : 0;
    rf_now = rf_peak = rf_peak_min = -200;
    rf_min_start = 0;
    snprintf(run_ant, sizeof(run_ant), "%s", ant ? ant : "");
    run_letter = letter;
    pthread_mutex_unlock(&lk);
}

void aprs_set_hf(double mhz, const char *band, const char *from) {
    pthread_mutex_lock(&lk);
    hf_mhz = mhz;
    // iq_band_of() names bands without the "m" ("30"); the page shows "30m"
    snprintf(hf_band, sizeof(hf_band), "%.4s%s", band ? band : "", band && band[0] && band[strlen(band) - 1] != 'm' ? "m" : "");
    snprintf(hf_from, sizeof(hf_from), "%s", from ? from : "");
    pthread_mutex_unlock(&lk);
}

static struct station *station_get(const char *call, int64_t now) {
    for (int i = 0; i < nst; ++i)
        if (!strcmp(st[i].call, call)) return &st[i];
    if (!st && !(st = calloc(MAXST, sizeof(*st)))) return NULL;
    int k = nst;
    if (nst >= MAXST) { // forget the station heard longest ago
        k = 0;
        for (int i = 1; i < nst; ++i)
            if (st[i].last < st[k].last) k = i;
    } else nst++;
    memset(&st[k], 0, sizeof(st[k]));
    snprintf(st[k].call, sizeof(st[k].call), "%s", call);
    st[k].first = now;
    st[k].course = st[k].speed = -1;
    st[k].alt = -100000;
    return &st[k];
}

/// Should this packet go to APRS-IS? Not if it came from there or the sender asks not to. Returns NULL if it should,
/// else the reason it isn't (shown in the packet list).
static const char *not_gateable(const char *tnc2) {
    const char *colon = strchr(tnc2, ':');
    if (!colon) return "bad";
    const size_t hl = (size_t) (colon - tnc2);
    char hdr[200];
    snprintf(hdr, sizeof(hdr), "%.*s", (int) (hl < sizeof(hdr) - 1 ? hl : sizeof(hdr) - 1), tnc2);
    if (strstr(hdr, "TCPIP") || strstr(hdr, "TCPXX")) return "TCPIP";
    if (strstr(hdr, "NOGATE")) return "NOGATE";
    if (strstr(hdr, "RFONLY")) return "RFONLY";
    if (colon[1] == '}') return "internet"; // third-party: came from the internet
    if (colon[1] == '?' || !colon[1]) return "query";
    return NULL;
}

static void packet_locked(const char *tnc2, bool direct, const char *via, int64_t now, const char *band) {
    const char *gt = strchr(tnc2, '>'), *colon = strchr(tnc2, ':');
    if (!gt || !colon || colon < gt) return;
    char src[12], dest[12];
    snprintf(src, sizeof(src), "%.*s", (int) (gt - tnc2 < 11 ? gt - tnc2 : 11), tnc2);
    const char *de = gt + 1;
    size_t dl = strcspn(de, ",:");
    snprintf(dest, sizeof(dest), "%.*s", (int) (dl < 11 ? dl : 11), de);
    char *dash = strchr(dest, '-');
    if (dash) *dash = 0;
    const char *info = colon + 1;

    struct pk *p = &pks[seq % MAXPK];
    p->seq = ++seq;
    p->t = now;
    snprintf(p->raw, sizeof(p->raw), "%s", tnc2);
    snprintf(p->src, sizeof(p->src), "%s", src);
    p->direct = direct;
    snprintf(p->via, sizeof(p->via), "%s", via ? via : "");
    snprintf(p->band, sizeof(p->band), "%s", band);
    p->gate[0] = 0;

    struct aprs_info a;
    aprs_parse(dest, info, strlen(info), &a);
    if (info[0] == '}') { // third-party: the inner packet is the station
        const char *in = info + 1, *g2 = strchr(in, '>'), *c2 = strchr(in, ':');
        if (g2 && c2 && g2 < c2 && g2 - in < 11) {
            char isrc[12], idst[12];
            snprintf(isrc, sizeof(isrc), "%.*s", (int) (g2 - in), in);
            size_t l2 = strcspn(g2 + 1, ",:");
            snprintf(idst, sizeof(idst), "%.*s", (int) (l2 < 11 ? l2 : 11), g2 + 1);
            char *d2 = strchr(idst, '-');
            if (d2) *d2 = 0;
            struct aprs_info b;
            if (aprs_parse(idst, c2 + 1, strlen(c2 + 1), &b) == 0 && b.has_pos) {
                a = b;
                snprintf(src, sizeof(src), "%s", isrc);
            }
        }
    }
    const bool obj = a.name[0] != 0;
    struct station *s = station_get(obj ? a.name : src, now);
    if (!s) return;
    s->n++;
    s->last = s->changed = now;
    if (direct) s->last_direct = now;
    snprintf(s->band, sizeof(s->band), "%s", band);
    snprintf(s->via, sizeof(s->via), "%s", direct ? "" : (via ? via : ""));
    s->object = obj;
    if (obj) snprintf(s->owner, sizeof(s->owner), "%s", src), s->killed = a.killed;
    if (!strcmp(a.type, "status")) snprintf(s->status, sizeof(s->status), "%.79s", a.comment);
    else if (a.type[0] && strcmp(a.type, "message") && strcmp(a.type, "telemetry") && strcmp(a.type, "query") &&
             strcmp(a.type, "capabilities") && strcmp(a.type, "third-party")) {
        snprintf(s->type, sizeof(s->type), "%s", a.type);
        if (a.comment[0] || a.has_pos) snprintf(s->comment, sizeof(s->comment), "%s", a.comment);
    } else if (!s->type[0]) snprintf(s->type, sizeof(s->type), "%s", a.type);
    if (a.has_pos) {
        const bool moved = !s->has_pos || fabs(s->lat - a.lat) > 0.0002 || fabs(s->lon - a.lon) > 0.0002;
        if (moved) {
            if (s->ntr == TRACK) {
                memmove(s->tlat, s->tlat + 1, (TRACK - 1) * sizeof(float));
                memmove(s->tlon, s->tlon + 1, (TRACK - 1) * sizeof(float));
                s->ntr--;
            }
            s->tlat[s->ntr] = (float) a.lat, s->tlon[s->ntr] = (float) a.lon, s->ntr++;
        }
        s->has_pos = true;
        s->lat = a.lat, s->lon = a.lon;
        s->tab = a.sym_table, s->code = a.sym_code;
        s->course = a.course, s->speed = a.speed;
        if (a.alt_m > -100000) s->alt = a.alt_m;
    }
    const char *why = ig_on ? not_gateable(tnc2) : "";
    if (ig_on) snprintf(p->gate, sizeof(p->gate), "%s", why ? why : "sent");
    if (ig_on && !why) {
        // "SRC>DEST,PATH,qAR,IGATE:info": the path without the used-digi asterisks is fine; keep it as heard.
        char line[400];
        snprintf(line, sizeof(line), "%.*s,qAR,%s%s", (int) (colon - tnc2), tnc2, ig_call, colon);
        igate_queue(line);
    }
}

void aprs_packet_text(const char *tnc2, bool direct, const char *via) {
    pthread_mutex_lock(&lk);
    packet_locked(tnc2, direct, via, (int64_t) time(NULL), "2m");
    pthread_mutex_unlock(&lk);
}

bool aprs_frame(const uint8_t *f, size_t n) { return frame_src(f, n, APRS_SRC_2M); }

static bool frame_src(const uint8_t *f, size_t n, int src) {
    if (n < 17) return false;
    const uint16_t fcs = (uint16_t) (f[n - 2] | (f[n - 1] << 8));
    if (crc16(f, n - 2) != fcs) return false;
    const double t = now_s();
    pthread_mutex_lock(&lk);
    // The same frame from several demodulators (or a digipeater's identical copy within a second): keep one.
    for (int i = 0; i < nrecent; ++i)
        if (recent[i].crc == fcs && t - recent[i].t < 1.5) {
            ndup++;
            pthread_mutex_unlock(&lk);
            return false;
        }
    static int rpos;
    const int ri = nrecent < 32 ? nrecent++ : rpos++ % 32;
    recent[ri].crc = fcs, recent[ri].t = t;
    char tnc2[300], via[12];
    bool direct;
    if (aprs_ax25_to_tnc2(f, n - 2, tnc2, sizeof(tnc2), &direct, via, sizeof(via)) != 0) {
        pthread_mutex_unlock(&lk);
        return false;
    }
    dm[src].frames++;
    packet_locked(tnc2, direct, via, (int64_t) t, src == APRS_SRC_HF ? (hf_band[0] ? hf_band : "HF") : "2m");
    pthread_mutex_unlock(&lk);
    return true;
}

static double dist_km(double la1, double lo1, double la2, double lo2, double *brg) {
    const double r = M_PI / 180.0;
    const double dl = (lo2 - lo1) * r;
    const double a = sin((la2 - la1) * r / 2) * sin((la2 - la1) * r / 2) +
                     cos(la1 * r) * cos(la2 * r) * sin(dl / 2) * sin(dl / 2);
    const double y = sin(dl) * cos(la2 * r), x = cos(la1 * r) * sin(la2 * r) - sin(la1 * r) * cos(la2 * r) * cos(dl);
    *brg = fmod(atan2(y, x) / r + 360.0, 360.0);
    return 6371.0 * 2 * atan2(sqrt(a), sqrt(1 - a));
}

// iGate state (below) read by aprs_json
static char ig_state[160];
static pthread_mutex_t ig_lk = PTHREAD_MUTEX_INITIALIZER;

void aprs_json(struct jbuf *j, int64_t t_since, int64_t seq_since) {
    pthread_mutex_lock(&lk);
    jbuf_kv_bool(j, "running", run_mhz > 0);
    jbuf_kv_num(j, "mhz", run_mhz, 6);
    jbuf_kv_str(j, "ant", run_ant);
    {
        char L[2] = {run_letter, 0};
        jbuf_kv_str(j, "slice", L);
    }
    jbuf_kv_num(j, "level_db", dm[APRS_SRC_2M].lvl_db, 1);
    jbuf_kv_int(j, "frames", dm[APRS_SRC_2M].frames);
    jbuf_kv_int(j, "tried", dm[APRS_SRC_2M].tried);
    if (run_mhz > 0 && run_since) { // minutes without a single 2 m frame (heard or tried) since the slice started
        const int64_t last = dm[APRS_SRC_2M].last_tried_t > run_since ? dm[APRS_SRC_2M].last_tried_t : run_since;
        jbuf_kv_int(j, "quiet_min", ((int64_t) time(NULL) - last) / 60);
        jbuf_kv_bool(j, "ever_tried", dm[APRS_SRC_2M].last_tried_t >= run_since);
    }
    if (hf_mhz > 0) {
        jbuf_key(j, "hf");
        jbuf_raw(j, "{");
        jbuf_kv_num(j, "mhz", hf_mhz, 4);
        jbuf_kv_str(j, "band", hf_band);
        jbuf_kv_str(j, "from", hf_from);
        jbuf_kv_num(j, "level_db", dm[APRS_SRC_HF].lvl_db, 1);
        jbuf_kv_int(j, "frames", dm[APRS_SRC_HF].frames);
        jbuf_kv_int(j, "tried", dm[APRS_SRC_HF].tried);
        jbuf_raw(j, "}");
    }
    if (rf_now > -199) jbuf_kv_num(j, "rf_dbm", rf_now, 1);
    if (rf_peak_min > -199) jbuf_kv_num(j, "rf_peak_dbm", rf_peak_min, 1);
    jbuf_kv_int(j, "seq", seq);
    jbuf_kv_int(j, "now", (long long) time(NULL));
    if (have_home) {
        jbuf_kv_num(j, "home_lat", home_lat, 5);
        jbuf_kv_num(j, "home_lon", home_lon, 5);
    }
    jbuf_key(j, "stations");
    jbuf_raw(j, "[");
    for (int i = 0; i < nst; ++i) {
        const struct station *s = &st[i];
        if (s->changed < t_since) continue;
        jbuf_item_begin(j);
        jbuf_kv_str(j, "call", s->call);
        if (s->has_pos) {
            jbuf_kv_num(j, "lat", s->lat, 5);
            jbuf_kv_num(j, "lon", s->lon, 5);
            const char sym[3] = {s->tab ? s->tab : '/', s->code ? s->code : '.', 0};
            jbuf_kv_str(j, "sym", sym);
            if (have_home) {
                double b;
                const double km = dist_km(home_lat, home_lon, s->lat, s->lon, &b);
                jbuf_kv_num(j, "km", km, 1);
                jbuf_kv_int(j, "brg", lround(b));
            }
            if (s->ntr > 1) {
                jbuf_key(j, "track");
                jbuf_raw(j, "[");
                for (int k = 0; k < s->ntr; ++k) {
                    char b[48];
                    snprintf(b, sizeof(b), "%s[%.5f,%.5f]", k ? "," : "", s->tlat[k], s->tlon[k]);
                    jbuf_raw(j, b);
                }
                jbuf_raw(j, "]");
            }
        }
        if (s->course >= 0) jbuf_kv_int(j, "crs", s->course);
        if (s->speed >= 0) jbuf_kv_int(j, "kmh", s->speed);
        if (s->alt > -100000) jbuf_kv_int(j, "alt", s->alt);
        jbuf_kv_str(j, "type", s->type);
        jbuf_kv_str(j, "cmt", s->comment);
        if (s->status[0]) jbuf_kv_str(j, "status", s->status);
        if (s->object) {
            jbuf_kv_str(j, "owner", s->owner);
            jbuf_kv_bool(j, "killed", s->killed);
        }
        jbuf_kv_int(j, "first", s->first);
        jbuf_kv_int(j, "last", s->last);
        jbuf_kv_int(j, "last_direct", s->last_direct);
        jbuf_kv_int(j, "n", s->n);
        jbuf_kv_str(j, "via", s->via);
        jbuf_kv_str(j, "band", s->band);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    jbuf_key(j, "packets");
    jbuf_raw(j, "[");
    const int64_t from = seq - MAXPK + 1 > seq_since + 1 ? seq - MAXPK + 1 : seq_since + 1;
    for (int64_t q = from < 1 ? 1 : from; q <= seq; ++q) {
        const struct pk *p = &pks[(q - 1) % MAXPK];
        if (p->seq != q) continue;
        jbuf_item_begin(j);
        jbuf_kv_int(j, "seq", p->seq);
        jbuf_kv_int(j, "t", p->t);
        jbuf_kv_str(j, "src", p->src);
        char clean[300];
        size_t k = 0;
        for (; p->raw[k] && k + 1 < sizeof(clean); ++k) {
            const unsigned char ch = (unsigned char) p->raw[k];
            clean[k] = ch < 32 || ch > 126 ? '.' : (char) ch; // Mic-E carries binary bytes
        }
        clean[k] = 0;
        jbuf_kv_str(j, "raw", clean);
        jbuf_kv_bool(j, "direct", p->direct);
        jbuf_kv_str(j, "via", p->via);
        jbuf_kv_str(j, "band", p->band);
        if (p->gate[0]) jbuf_kv_str(j, "gate", p->gate);
        jbuf_item_end(j);
    }
    jbuf_raw(j, "]");
    pthread_mutex_unlock(&lk);
    pthread_mutex_lock(&ig_lk);
    jbuf_kv_bool(j, "igate", ig_on);
    jbuf_kv_str(j, "igate_call", ig_call);
    jbuf_kv_str(j, "igate_state", ig_state);
    jbuf_kv_int(j, "igate_sent", ig_sent);
    pthread_mutex_unlock(&ig_lk);
}

bool aprs_igate_describe(char *out, size_t len) {
    pthread_mutex_lock(&ig_lk);
    const bool on = ig_on;
    if (on) snprintf(out, len, "%s, gated %ld (%s)", ig_call, ig_sent, ig_state[0] ? ig_state : "starting");
    pthread_mutex_unlock(&ig_lk);
    return on;
}

// ---------------------------------------------------------------------------------------------------------------
// iGate (receive only): packets heard on RF go to APRS-IS. Nothing is ever sent from APRS-IS to RF.
// ---------------------------------------------------------------------------------------------------------------

#define IGQ 128
static char igq[IGQ][400];
static int igq_head, igq_tail;
static struct { char line[400]; double t; } ig_recent[64];
static int ig_nrecent;
static char ig_server[96], ig_comment[64];
static bool ig_beacon;
static double ig_lat, ig_lon;
static _Atomic unsigned ig_gen;
static bool ig_started;

static void ig_set_state(const char *s) {
    pthread_mutex_lock(&ig_lk);
    snprintf(ig_state, sizeof(ig_state), "%s", s);
    pthread_mutex_unlock(&ig_lk);
}

static void igate_queue(const char *line) {
    // Called with lk held. The same packet heard twice in 30 s (direct and via a digipeater) goes up once.
    const double t = now_s();
    const char *colon = strchr(line, ':');
    const char *gt = strchr(line, '>');
    char key[400];
    snprintf(key, sizeof(key), "%.*s%s", gt ? (int) (gt - line) : 0, line, colon ? colon : "");
    for (int i = 0; i < ig_nrecent; ++i)
        if (t - ig_recent[i].t < 30 && !strcmp(ig_recent[i].line, key)) return;
    const int k = ig_nrecent < 64 ? ig_nrecent++ : (int) ((long) t % 64);
    snprintf(ig_recent[k].line, sizeof(ig_recent[k].line), "%s", key);
    ig_recent[k].t = t;
    pthread_mutex_lock(&ig_lk);
    const int nt = (igq_tail + 1) % IGQ;
    if (nt != igq_head) {
        snprintf(igq[igq_tail], sizeof(igq[igq_tail]), "%s", line);
        igq_tail = nt;
    }
    pthread_mutex_unlock(&ig_lk);
}

static int ig_connect(const char *h, int port) {
    struct addrinfo hints = {0}, *res = NULL;
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    char ps[8];
    snprintf(ps, sizeof(ps), "%d", port);
    if (getaddrinfo(h, ps, &hints, &res) != 0 || !res) return -1;
    int fd = -1;
    for (struct addrinfo *r = res; r && fd < 0; r = r->ai_next) {
        fd = (int) socket(r->ai_family, r->ai_socktype, r->ai_protocol);
        if (!sock_valid(fd)) { fd = -1; continue; }
        if (connect(fd, r->ai_addr, (socklen_t) r->ai_addrlen) != 0) {
            sock_close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(res);
    return fd;
}

static bool send_all(int fd, const char *s) {
    size_t n = strlen(s);
    while (n) {
        const long k = (long) send(fd, s, n, MSG_NOSIGNAL);
        if (k <= 0) return false;
        s += k, n -= (size_t) k;
    }
    return true;
}

static void pos_text(double lat, double lon, char tab, char code, char *out, size_t len) {
    const double la = fabs(lat), lo = fabs(lon);
    const int lad = (int) la, lod = (int) lo;
    snprintf(out, len, "%02d%05.2f%c%c%03d%05.2f%c%c", lad, (la - lad) * 60.0, lat >= 0 ? 'N' : 'S', tab, lod,
             (lo - lod) * 60.0, lon >= 0 ? 'E' : 'W', code);
}

static void *igate_main(void *arg) {
    (void) arg;
    int backoff = 10;
    for (;;) {
        const unsigned gen = atomic_load(&ig_gen);
        pthread_mutex_lock(&ig_lk);
        const bool on = ig_on;
        char call[16], server[96], comment[64];
        snprintf(call, sizeof(call), "%s", ig_call);
        snprintf(server, sizeof(server), "%s", ig_server);
        snprintf(comment, sizeof(comment), "%s", ig_comment);
        const bool beacon = ig_beacon;
        const double blat = ig_lat, blon = ig_lon;
        pthread_mutex_unlock(&ig_lk);
        if (!on) {
            ig_set_state("off");
            while (atomic_load(&ig_gen) == gen) {
                const struct timespec ts = {0, 200000000L};
                nanosleep(&ts, NULL);
            }
            continue;
        }
        char host[96];
        int port = 14580;
        snprintf(host, sizeof(host), "%s", server);
        char *c = strrchr(host, ':');
        if (c) *c = 0, port = atoi(c + 1);
        char msg[160];
        snprintf(msg, sizeof(msg), "connecting to %s port %d", host, port);
        ig_set_state(msg);
        const int fd = ig_connect(host, port);
        if (fd < 0) {
            snprintf(msg, sizeof(msg), "can't connect to %s, retry in %d s", host, backoff);
            ig_set_state(msg);
            fprintf(stderr, "[igate] %s\n", msg);
            for (int i = 0; i < backoff * 5 && atomic_load(&ig_gen) == gen; ++i) {
                const struct timespec ts = {0, 200000000L};
                nanosleep(&ts, NULL);
            }
            backoff = backoff < 300 ? backoff * 2 : 300;
            continue;
        }
        sock_set_rcvtimeo(fd, 200);
        char login[200];
        snprintf(login, sizeof(login), "user %s pass %d vers FlexSkim %s\r\n", call, aprs_passcode(call),
#ifdef FLEXSKIM_VERSION
                 FLEXSKIM_VERSION
#else
                 "dev"
#endif
        );
        bool ok = send_all(fd, login);
        fprintf(stderr, "[igate] connected to %s:%d as %s\n", host, port, call);
        snprintf(msg, sizeof(msg), "connected to %s as %s", host, call);
        ig_set_state(msg);
        double last_rx = now_s(), next_beacon = now_s() + 10;
        char rbuf[1024];
        size_t rn = 0;
        while (ok && atomic_load(&ig_gen) == gen) {
            const long k = (long) recv(fd, rbuf + rn, sizeof(rbuf) - 1 - rn, 0);
            if (k == 0) break;
            if (k > 0) {
                last_rx = now_s();
                rn += (size_t) k;
                rbuf[rn] = 0;
                char *nl;
                while ((nl = strchr(rbuf, '\n'))) {
                    *nl = 0;
                    if (strstr(rbuf, "# logresp")) {
                        const bool ver = strstr(rbuf, " verified") != NULL;
                        snprintf(msg, sizeof(msg), "%s to %s as %s", ver ? "connected" : "connected, NOT verified (check the call)",
                                 host, call);
                        ig_set_state(msg);
                        fprintf(stderr, "[igate] %s\n", rbuf);
                    }
                    const size_t used = (size_t) (nl - rbuf) + 1;
                    memmove(rbuf, nl + 1, rn - used + 1);
                    rn -= used;
                }
                if (rn > 900) rn = 0;
            }
            if (now_s() - last_rx > 120) { // servers send a "#" line every 20 s
                fprintf(stderr, "[igate] nothing from the server for 2 minutes, reconnecting\n");
                break;
            }
            if (beacon && now_s() >= next_beacon) {
                char pos[40], line[200];
                pos_text(blat, blon, 'R', '&', pos, sizeof(pos)); // R& = receive-only iGate
                snprintf(line, sizeof(line), "%s>APZFSK,TCPIP*:!%s%s\r\n", call, pos, comment);
                ok = send_all(fd, line);
                next_beacon = now_s() + 30 * 60;
            }
            for (;;) {
                char line[410];
                pthread_mutex_lock(&ig_lk);
                const bool have = igq_head != igq_tail;
                if (have) {
                    snprintf(line, sizeof(line), "%s\r\n", igq[igq_head]);
                    igq_head = (igq_head + 1) % IGQ;
                }
                pthread_mutex_unlock(&ig_lk);
                if (!have || !ok) break;
                ok = send_all(fd, line);
                if (ok) {
                    pthread_mutex_lock(&ig_lk);
                    ig_sent++;
                    pthread_mutex_unlock(&ig_lk);
                }
            }
        }
        sock_close(fd);
        if (atomic_load(&ig_gen) == gen) {
            snprintf(msg, sizeof(msg), "%s closed the connection, retry in %d s", host, backoff);
            ig_set_state(msg);
            fprintf(stderr, "[igate] %s\n", msg);
            for (int i = 0; i < backoff * 5 && atomic_load(&ig_gen) == gen; ++i) {
                const struct timespec ts = {0, 200000000L};
                nanosleep(&ts, NULL);
            }
            backoff = backoff < 300 ? backoff * 2 : 300;
        } else backoff = 10;
    }
    return NULL;
}

void aprs_igate_config(bool on, const char *call, const char *server, bool beacon, double lat, double lon,
                       const char *comment) {
    pthread_mutex_lock(&lk);
    pthread_mutex_lock(&ig_lk);
    const bool same = ig_on == on && !strcmp(ig_call, call) && !strcmp(ig_server, server) && ig_beacon == beacon &&
                      ig_lat == lat && ig_lon == lon && !strcmp(ig_comment, comment);
    ig_on = on && call[0] && server[0];
    snprintf(ig_call, sizeof(ig_call), "%s", call);
    snprintf(ig_server, sizeof(ig_server), "%s", server);
    snprintf(ig_comment, sizeof(ig_comment), "%s", comment);
    ig_beacon = beacon;
    ig_lat = lat, ig_lon = lon;
    pthread_mutex_unlock(&ig_lk);
    pthread_mutex_unlock(&lk);
    if (same && ig_started) return;
    atomic_fetch_add(&ig_gen, 1);
    if (!ig_started) {
        pthread_t t;
        if (pthread_create(&t, NULL, igate_main, NULL) == 0) {
            pthread_detach(t);
            ig_started = true;
        }
    }
}
