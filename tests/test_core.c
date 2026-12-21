// SPDX-License-Identifier: GPL-3.0-or-later
/// Unit tests for the parts that don't need a radio: ring buffer, slot alignment, decimator, spot formatting.
#undef NDEBUG // these are checks, keep them in Release builds
#include "ag.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "resample.h"
#include "ring_buffer.h"
#include "slot_timer.h"
#include "spots.h"
#include "vita49.h"

static void test_ring(void) {
    struct ring_buffer rb;
    assert(rb_init(&rb, 3) == 0);
    assert(rb.capacity == 4);
    for (int i = 0; i < 4; ++i) {
        struct audio_block *b = rb_producer_slot(&rb);
        assert(b);
        b->n = i;
        rb_producer_commit(&rb);
    }
    assert(rb_producer_slot(&rb) == NULL);
    assert(rb.dropped == 1);
    for (int i = 0; i < 4; ++i) {
        const struct audio_block *b = rb_consumer_peek(&rb);
        assert(b && b->n == (uint32_t) i);
        rb_consumer_release(&rb);
    }
    assert(rb_consumer_peek(&rb) == NULL);
    rb_free(&rb);
    puts("ring buffer ok");
}

static int completions;
static int64_t last_slot;
static double last_fill;
static float last_first, last_last;

static void on_done(int64_t slot, const float *buf, size_t n, double fill, void *user) {
    (void) user;
    completions++;
    last_slot = slot;
    last_fill = fill;
    last_first = buf[0];
    last_last = buf[n - 1];
}

static void test_slots(void) {
    assert(slot_start_for(1765468800, 120) == 1765468800); // 2025-12-11 16:00:00Z, divisible by 120
    assert(slot_start_for(1765468800 + 119, 120) == 1765468800);
    assert(slot_start_for(1765468800 + 120, 120) == 1765468800 + 120);
    assert(slot_start_for(1765468800 + 14, 15) == 1765468800);

    struct slot_assembler sa;
    completions = 0;
    assert(slot_assembler_init(&sa, MODE_WSPR, 0.9, on_done, NULL) == 0);
    assert(sa.capture_n == 114 * 12000);

    // Start mid-slot (t = 60 s): that slot must be discarded (fill < 90%).
    const int64_t base = 1765468800;
    float blk[120];
    for (int i = 0; i < 120; ++i) blk[i] = 1.0f;
    for (int64_t t = base + 60; t < base + 120; ++t)
        for (int k = 0; k < 100; ++k) slot_assembler_feed(&sa, t, k * 0.01, blk, 120);
    assert(completions == 0);

    // Full next slot from exactly the boundary, with 64-sample blocks.
    float ramp[64];
    const int64_t s2 = base + 120;
    size_t total = 0;
    for (size_t pos = 0; pos < (size_t) 115 * 12000; pos += 64) {
        for (int i = 0; i < 64; ++i) ramp[i] = (float) (pos + i);
        slot_assembler_feed(&sa, s2 + (int64_t) (pos / 12000), (double) (pos % 12000) / 12000.0, ramp, 64);
        total += 64;
    }
    assert(completions == 1);
    assert(last_slot == s2);
    assert(last_fill > 0.999);
    assert(last_first == 0.0f);
    assert(last_last == (float) (114 * 12000 - 1));
    slot_assembler_free(&sa);
    puts("slot timer ok");
}

static void test_decimator(void) {
    struct decimator d;
    assert(decimator_init(&d, 11025) == -1);
    assert(decimator_init(&d, 24000) == 0 && d.factor == 2);

    // 1500 Hz tone at 24 kHz should survive at nearly unity gain; 9 kHz should be strongly attenuated.
    enum { N = 24000 };
    static float in[N], out[N];
    for (int pass = 0; pass < 2; ++pass) {
        const double f = pass == 0 ? 1500.0 : 9000.0;
        decimator_init(&d, 24000);
        for (int i = 0; i < N; ++i) in[i] = (float) sin(2 * M_PI * f * i / 24000.0);
        const size_t n = decimator_process(&d, in, N, out);
        assert(n == N / 2);
        double acc = 0;
        for (size_t i = 200; i < n; ++i) acc += out[i] * out[i];
        const double rms = sqrt(acc / (n - 200));
        if (pass == 0) assert(fabs(rms - M_SQRT1_2) < 0.01);
        else assert(rms < 0.01);
    }
    puts("decimator ok");
}

static void test_spot_format(void) {
    char buf[512];
    const struct spot sp = {
        .rx_freq_mhz = 14.0971,
        .callsign = "K1ABC",
        .grid = "FN42",
        .power_dbm = 37,
        .snr_db = -21,
        .mode = "WSPR",
        .timestamp = 1765468800,
        .lifetime_s = 600,
    };
    spot_format_add(buf, sizeof(buf), &sp);
    const char *want = "spot add rx_freq=14.097100 callsign=K1ABC mode=WSPR source=WSPR timestamp=1765468800 "
                       "lifetime_seconds=600 comment=FN42\x7f" "37dBm\x7f-21dB";
    if (strcmp(buf, want) != 0) {
        fprintf(stderr, "got:  %s\nwant: %s\n", buf, want);
        assert(0);
    }
    puts("spot format ok");
}

static void test_vita(void) {
    // IF data w/ stream ID, class present, TSI=UTC, TSF=sample count, 7 header words + 2 payload words.
    uint8_t pkt[36] = {0};
    const uint32_t words[9] = {0x18500009u, 0x84000001u, 0x00001C2Du, 0x534C0123u, 1765468800u, 0, 12000u,
                               0x7FFF8000u, 0x40000000u};
    for (int i = 0; i < 9; ++i)
        for (int b = 0; b < 4; ++b) pkt[4 * i + b] = (uint8_t) (words[i] >> (24 - 8 * b));
    struct vita_packet p;
    assert(vita_parse(pkt, sizeof(pkt), &p) == 0);
    assert(p.stream_id == 0x84000001u && p.oui == FLEX_OUI && p.packet_class == FLEX_CLASS_DAX_REDUCED);
    assert(p.tsi == 1 && p.tsf == 1 && p.ts_int == 1765468800u && p.ts_frac == 12000u);
    assert(p.payload_len == 8);
    float s[8];
    assert(vita_payload_s16be(&p, s, 8) == 4);
    assert(fabsf(s[0] - 32767 / 32768.0f) < 1e-6f && s[1] == -1.0f && s[2] == 0.5f && s[3] == 0.0f);
    assert(vita_parse(pkt, 20, &p) == -1); // truncated
    puts("vita49 ok");
}

static void test_ag(void) {
    // Antenna Genius picker: bands 4=40m 6=20m 7=17m 8=15m, masks are bit per band id.
    const struct ag_band b[] = {{4, "40m", 7.0, 7.3}, {6, "20m", 14.0, 14.35}, {7, "17m", 18.068, 18.168},
                                {8, "15m", 21.0, 21.45}};
    const struct ag_ant a[] = {{1, "Tribander", (1u << 6) | (1u << 8), 0},
                               {2, "40m Yagi", 1u << 4, 0},
                               {3, "Multi V", (1u << 6) | (1u << 7) | (1u << 8), 0}};
    int band, ant;
    char why[160];
    const double one[] = {14.074};
    assert(ag_pick(b, 4, a, 3, one, 1, 0, &band, &ant, why, sizeof(why)) && band == 6 && ant == 0); // AG picks
    const double three[] = {14.074, 18.1, 21.074};
    assert(ag_pick(b, 4, a, 3, three, 3, 0, &band, &ant, why, sizeof(why)) && band == 6 && ant == 3);
    // Multi V busy on the other port: Tribander covers 2 of the 3
    assert(ag_pick(b, 4, a, 3, three, 3, 1u << 3, &band, &ant, why, sizeof(why)) && ant == 1);
    const double mixed[] = {7.05, 14.074};
    assert(ag_pick(b, 4, a, 3, mixed, 2, 0, &band, &ant, why, sizeof(why)) && ant != 0);
    assert(!strcmp(ag_field("port 1 auto=0 source=MANUAL band=6", "source"), "MANUAL"));
    assert(!strcmp(ag_field("port 1 auto=0 source=MANUAL band=6", "band"), "6"));
    assert(ag_field("port 1 auto=0", "rxant") == NULL);
    puts("antenna genius ok");
}

int main(void) {
    test_ag();
    test_vita();
    test_ring();
    test_slots();
    test_decimator();
    test_spot_format();
    puts("all tests passed");
    return 0;
}
