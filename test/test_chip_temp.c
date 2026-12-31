#include "chip_temp.h"
#include "safety_ctrl.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

static int checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)
#define NEAR(a,b,e) (fabs((double)(a) - (double)(b)) <= (e))

static bm1373_rx_frame_t reply(uint8_t addr, uint8_t reg, uint32_t raw)
{
    uint8_t f[11] = {0xAA, 0x55, (uint8_t)(raw >> 24), (uint8_t)(raw >> 16),
                     (uint8_t)(raw >> 8), (uint8_t)raw, addr, reg, 0, 0, 0};
    f[10] = bm1373_crc5(f + 2, 64);
    bm1373_rx_frame_t out;
    assert(bm1373_parse_rx(f, &out));
    return out;
}

static uint32_t raw_for(double c)
{
    long n = lround((c + 289.18) * 4096.0 / 683.254);
    return 0x80000000U | (uint32_t)n;
}

typedef struct {
    chip_temp_chain_t ch[B30_CHAIN_COUNT];
    uint8_t frames[64][16];
    size_t lens[16 + 48];
    int chains[64];
    int n;
    int waits;
    unsigned waited;
    int marks[8];
    int rail_off_after_wait; /* 0 = never */
} sim_t;

static sim_t sim;
static chip_temp_view_t view;

static bool en(void *p, int c) { sim_t *s = p; return s->ch[c].rail_on && s->ch[c].active; }
static void send(void *p, int c, const uint8_t *b, size_t n)
{
    sim_t *s = p;
    assert(s->n < 64 && n <= 16);
    memcpy(s->frames[s->n], b, n); s->lens[s->n] = n; s->chains[s->n] = c; s->n++;
}
static void wait_ms(void *p, unsigned ms)
{
    sim_t *s = p;
    s->waits++; s->waited += ms;
    if (s->waits <= 8) s->marks[s->waits - 1] = s->n;
    if (s->rail_off_after_wait == s->waits) {
        for (int c = 0; c < B30_CHAIN_COUNT; c++) chip_temp_set_rail(&s->ch[c], false);
    }
}
static void expect(void *p, int c, int i) { ((sim_t *)p)->ch[c].chip[i].awaiting = true; }

static void clear_tx(void)
{
    sim.n = 0; sim.waits = 0; sim.waited = 0; sim.rail_off_after_wait = 0;
}

static bool feed(int c, uint8_t addr, uint32_t raw, int64_t now)
{
    int i = chip_temp_index(addr);
    if (i >= 0) sim.ch[c].chip[i].awaiting = true;
    bm1373_rx_frame_t f = reply(addr, BM1373_REG_TEMP_DATA, raw);
    return chip_temp_receive(&sim.ch[c], &f, now);
}

static void power_on(void)
{
    memset(&sim, 0, sizeof(sim));
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        chip_temp_set_rail(&sim.ch[c], true);
        chip_temp_set_active(&sim.ch[c], true);
    }
}

int main(void)
{
    static const uint8_t w00[4][11] = {
        {0x55,0xAA,0x41,0x09,0x00,0xB2,0x40,0x02,0x00,0x00,0x13},
        {0x55,0xAA,0x41,0x09,0x00,0xB2,0x60,0x02,0x00,0x00,0x1B},
        {0x55,0xAA,0x41,0x09,0x00,0xB2,0x61,0x02,0x00,0x00,0x12},
        {0x55,0xAA,0x41,0x09,0x00,0xB2,0x70,0x02,0x00,0x00,0x1F},
    };
    static const uint8_t crc10[4] = {0x10,0x18,0x11,0x1C};
    static const uint8_t r00[7] = {0x55,0xAA,0x42,0x05,0x00,0xB3,0x04};
    static const uint8_t r10[7] = {0x55,0xAA,0x42,0x05,0x10,0xB3,0x17};
    uint8_t b[16];

    for (int st = 0; st < 4; st++) {
        CHECK(chip_temp_build_write(0x00, st, b, sizeof(b)) == 11);
        CHECK(memcmp(b, w00[st], 11) == 0);
        CHECK(bm1373_crc5(b + 2, 64) == w00[st][10]);
        uint8_t w10[11];
        memcpy(w10, w00[st], 11);
        w10[4] = 0x10; w10[10] = crc10[st];
        CHECK(chip_temp_build_write(0x10, st, b, sizeof(b)) == 11);
        CHECK(memcmp(b, w10, 11) == 0);
    }
    CHECK(chip_temp_build_read(0x00, b, sizeof(b)) == 7 && memcmp(b, r00, 7) == 0);
    CHECK(chip_temp_build_read(0x10, b, sizeof(b)) == 7 && memcmp(b, r10, 7) == 0);
    CHECK(chip_temp_build_write(0x01, 0, b, sizeof(b)) == 0);
    CHECK(chip_temp_build_read(0x30, b, sizeof(b)) == 0);

    float t = 0;
    CHECK(chip_temp_decode(0x800007C9U, &t) && NEAR(t, 43.3, 0.05));
    CHECK(chip_temp_decode(0x800007C8U, &t) && NEAR(t, 43.1, 0.05));
    CHECK(chip_temp_decode(0x800007F1U, &t) && NEAR(t, 49.9, 0.05));
    CHECK(chip_temp_decode(0x800007F2U, &t) && NEAR(t, 50.1, 0.05));
    CHECK(chip_temp_decode(0x80000000U | 1884U, &t) && NEAR(t, 25.09, 0.005));
    CHECK(chip_temp_decode(0x80000000U | 2333U, &t) && NEAR(t, 99.99, 0.005));
    CHECK(!chip_temp_decode(0x000007C9U, &t));
    CHECK(!chip_temp_decode(0xC00007C9U, &t));
    CHECK(!chip_temp_decode(0x400007C9U, &t));
    CHECK(!chip_temp_decode(2U, &t));                 /* old 0x54 readback */
    CHECK(!chip_temp_decode(0x80000000U, &t));
    CHECK(!chip_temp_decode(0x8000FFFFU, &t));
    CHECK(chip_temp_decode(0x80000000U | 1614U, &t));  /* just above -20 */
    CHECK(!chip_temp_decode(0x80000000U | 1613U, &t)); /* just below -20 */
    CHECK(chip_temp_decode(0x80000000U | 2632U, &t));  /* just below 150 */
    CHECK(!chip_temp_decode(0x80000000U | 2633U, &t)); /* just above 150 */
    CHECK(!chip_temp_decode(raw_for(-20.5), &t));
    CHECK(chip_temp_decode(raw_for(-10), &t) && t < 0);

    const chip_temp_io_t io = { .ctx=&sim, .enabled=en, .send=send, .wait_ms=wait_ms, .expect=expect };

    /* Two full polls: every poll repeats all four stages for every chip. */
    power_on();
    for (int poll = 0; poll < 2; poll++) {
        clear_tx();
        CHECK(chip_temp_poll(&io));
        CHECK(sim.n == 30);
        CHECK(sim.waits == 4 && sim.waited == 40);
        for (int st = 0; st < 5; st++) {
            if (st < 4) CHECK(sim.marks[st] == (st + 1) * 6);
            for (int k = 0; k < 6; k++) {
                int idx = st * 6 + k;
                const uint8_t *f = sim.frames[idx];
                CHECK(sim.chains[idx] == k / 3);
                CHECK(f[4] == (k % 3) * 0x10);
                if (st < 4) {
                    CHECK(sim.lens[idx] == 11 && f[2] == 0x41 && f[5] == 0xB2);
                    CHECK(memcmp(f + 6, w00[st] + 6, 4) == 0);
                } else {
                    CHECK(sim.lens[idx] == 7 && f[2] == 0x42 && f[5] == 0xB3);
                }
            }
        }
    }

    /* Route by chip address, out of order and across chains. */
    int64_t now = 1000000;
    bm1373_rx_frame_t f = reply(0x10, 0xB3, 0x800007F1U);
    CHECK(chip_temp_receive(&sim.ch[1], &f, now));
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now)); /* duplicate */
    f = reply(0x00, 0xB3, 0x800007C9U);
    CHECK(chip_temp_receive(&sim.ch[1], &f, now));
    f = reply(0x01, 0xB3, 0x800007C9U);
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now));
    f = reply(0x30, 0xB3, 0x800007C9U);
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now));
    f = reply(0x20, 0x54, 0x800007C9U);
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now));
    f = reply(0x20, 0xB3, 0x000007C9U);
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now));
    f = reply(0x20, 0xB3, 0xC00007C9U);
    CHECK(!chip_temp_receive(&sim.ch[1], &f, now));

    chip_temp_view(&sim.ch[0], now, &view);
    CHECK(!view.valid);
    chip_temp_view(&sim.ch[1], now, &view);
    CHECK(view.valid && view.chip_valid[0] && view.chip_valid[1] && !view.chip_valid[2]);
    CHECK(NEAR(view.display_c[0], 43.3, .05) && NEAR(view.display_c[1], 49.9, .05));
    CHECK(NEAR(view.max_c, 49.9, .05));

    /* Stale after more than 5 seconds, independently per chip. */
    CHECK(feed(1, 0x10, raw_for(50), now + 3000000));
    chip_temp_view(&sim.ch[1], now + 5000000, &view);
    CHECK(view.chip_valid[0] && view.chip_valid[1]);
    chip_temp_view(&sim.ch[1], now + 5000001, &view);
    CHECK(view.valid && !view.chip_valid[0] && view.chip_valid[1]);
    chip_temp_view(&sim.ch[1], now + 8000001, &view);
    CHECK(!view.valid);

    /* Display median uses only the last three good readings. */
    power_on();
    now = 10000000;
    CHECK(feed(0, 0x00, raw_for(40), now));
    CHECK(feed(0, 0x00, raw_for(60), now + 1000000));
    chip_temp_view(&sim.ch[0], now + 1000000, &view);
    CHECK(NEAR(view.display_c[0], 50, .2));
    CHECK(feed(0, 0x00, raw_for(41), now + 2000000));
    chip_temp_view(&sim.ch[0], now + 2000000, &view);
    CHECK(NEAR(view.display_c[0], 41, .2));
    CHECK(!feed(0, 0x00, 0, now + 2100000));
    CHECK(feed(0, 0x00, raw_for(140), now + 3000000));
    chip_temp_view(&sim.ch[0], now + 3000000, &view);
    CHECK(NEAR(view.display_c[0], 60, .2));
    CHECK(NEAR(view.max_c, 140, .2));
    CHECK(feed(0, 0x00, raw_for(42), now + 4000000));
    chip_temp_view(&sim.ch[0], now + 4000000, &view);
    CHECK(NEAR(view.display_c[0], 42, .2));

    /* Negative valid readings remain valid and are not replaced by zero. */
    power_on();
    CHECK(feed(0, 0x20, raw_for(-10), now));
    CHECK(feed(0, 0x00, raw_for(-15), now));
    chip_temp_view(&sim.ch[0], now, &view);
    CHECK(view.valid && NEAR(view.max_c, -10, .2));
    CHECK(chip_temp_fan_input(view.valid, view.max_c, 30) == view.max_c);

    /* Two consecutive over-limit evaluations are required. */
    chip_temp_debounce_t d = {0};
    CHECK(!chip_temp_debounce(&d, true, 95.0f));
    CHECK(!chip_temp_debounce(&d, true, 94.9f));
    CHECK(!chip_temp_debounce(&d, true, 99.0f));
    CHECK(chip_temp_debounce(&d, true, 99.0f));
    CHECK(chip_temp_debounce(&d, true, 100.0f));
    CHECK(!chip_temp_debounce(&d, true, 60.0f));
    CHECK(!chip_temp_debounce(&d, true, 99.0f));
    CHECK(!chip_temp_debounce(&d, false, 99.0f));
    CHECK(!chip_temp_debounce(&d, true, 99.0f));

    safety_chain_sample_t ss = {
        .board_temp_c=35, .vr_temp_c=42, .board_power_w=100,
        .fan_rpm=3000, .fan_duty_pct=60, .rail_enabled=true
    };
    ss.max_chip_temp_c = chip_temp_debounce(&d, true, 99.0f) ? 99.0f : -100.0f;
    CHECK(safety_evaluate_chain(&ss) == SAFETY_FAULT_CHIP_TEMP);

    /* No-data fallback keeps board and regulator protection. */
    power_on();
    chip_temp_view(&sim.ch[0], now, &view);
    CHECK(!view.valid);
    CHECK(chip_temp_fan_input(view.valid, view.max_c, 35) == 35);
    memset(&d, 0, sizeof(d));
    ss.max_chip_temp_c = -100;
    CHECK(!chip_temp_debounce(&d, view.valid, view.max_c));
    CHECK(safety_evaluate_chain(&ss) == SAFETY_OK);
    ss.board_temp_c = 70;
    CHECK(safety_evaluate_chain(&ss) == SAFETY_FAULT_BOARD_TEMP);
    ss.board_temp_c = 35; ss.vr_temp_c = 100;
    CHECK(safety_evaluate_chain(&ss) == SAFETY_FAULT_VR_TEMP);

    chip_temp_log_t lg = {0};
    CHECK(chip_temp_event(&lg, true, false, 0) == CHIP_TEMP_LOG_NONE);
    CHECK(chip_temp_event(&lg, true, false, 9999999) == CHIP_TEMP_LOG_NONE);
    CHECK(chip_temp_event(&lg, false, false, 12000000) == CHIP_TEMP_LOG_NONE);
    CHECK(chip_temp_event(&lg, true, false, 10000000) == CHIP_TEMP_LOG_MISSING);
    CHECK(chip_temp_event(&lg, true, false, 11000000) == CHIP_TEMP_LOG_NONE);
    CHECK(chip_temp_event(&lg, true, true, 12000000) == CHIP_TEMP_LOG_FIRST);
    CHECK(chip_temp_event(&lg, true, true, 13000000) == CHIP_TEMP_LOG_NONE);

    /* Standby: no traffic while rails are off; old readings are discarded. */
    power_on();
    CHECK(feed(0, 0, raw_for(60), now));
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        chip_temp_set_rail(&sim.ch[c], false);
        chip_temp_view(&sim.ch[c], now, &view);
        CHECK(!view.valid);
    }
    CHECK(!feed(0, 0, raw_for(60), now));
    clear_tx();
    CHECK(!chip_temp_poll(&io));
    CHECK(sim.n == 0 && sim.waits == 0);

    /* Only chain 1 powered: chain 0 receives nothing. */
    chip_temp_set_rail(&sim.ch[1], true);
    clear_tx();
    CHECK(chip_temp_poll(&io));
    CHECK(sim.n == 15);
    for (int i = 0; i < sim.n; i++) CHECK(sim.chains[i] == 1);

    /* Reset chain is not polled until initialized again. */
    chip_temp_set_active(&sim.ch[1], false);
    clear_tx();
    CHECK(!chip_temp_poll(&io) && sim.n == 0);

    /* Power cut in the middle of a poll aborts the remaining traffic. */
    power_on();
    clear_tx();
    sim.rail_off_after_wait = 2;
    CHECK(chip_temp_poll(&io));
    CHECK(sim.n == 12 && sim.waits == 2);

    printf("test_chip_temp: %d checks passed\n", checks);
    return 0;
}
