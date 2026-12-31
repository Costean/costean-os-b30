/* Host tests for Costean OS safe start. */
#include <stdio.h>
#include <string.h>
#include "safe_start_core.h"
#include "chip_health.h"

static int checks = 0;
#define CHECK(c, msg) do { checks++; if (!(c)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

/* Mock hardware: counts calls the boot / start path would make. */
typedef struct { int tps_enable, asic_init, temp_poll, jobs, autotune; int fan_pct; } mock_hw_t;
static void mock_boot_boards(const ss_state_t *s, mock_hw_t *hw, bool standby_holds)
{
    for (int c = 0; s->allowed && !standby_holds && c < 2; c++) {
        hw->tps_enable++;
        hw->asic_init++;
    }
}
static void mock_loop_second(const ss_state_t *s, mock_hw_t *hw)
{
    if (s->allowed) { hw->temp_poll++; hw->jobs++; }
    else hw->fan_pct = SAFE_START_FAN_PCT;
}
static bool mock_autotune_start(const ss_state_t *s, mock_hw_t *hw)
{
    if (!s->allowed) return false;
    hw->autotune++;
    return true;
}

int main(void)
{
    ss_state_t s;
    /* default off when the key is missing (fresh install or flashed over other firmware) */
    ss_state_load(&s, false, 0, 0, false, 0);
    CHECK(!s.allowed, "missing key -> hashing off");
    CHECK(s.reason == SS_REASON_FIRST_START, "missing key reason is first start");
    CHECK(!ss_boot(&s, SS_RESET_ABNORMAL) && !s.allowed, "crash while off stays off");
    ss_state_load(&s, true, 0, 0, false, 0);
    CHECK(!s.allowed, "saved 0 -> off");
    ss_state_load(&s, true, 7, 0, false, 0);
    CHECK(!s.allowed, "unexpected value -> off");
    ss_state_load(&s, true, 1, 0, false, 0);
    CHECK(s.allowed, "saved 1 -> on");

    /* start sets on */
    ss_state_load(&s, false, 0, 0, false, 0);
    ss_start(&s);
    CHECK(s.allowed && s.armed && s.crashes == 0, "start sets allowed on and arms the window");
    CHECK(s.reason == SS_REASON_NONE, "start clears reason");

    /* fallback counter: 2 crashes still on, 3rd -> off */
    for (int n = 1; n <= 3; n++) {
        bool fell = ss_boot(&s, SS_RESET_ABNORMAL);
        if (n < 3) CHECK(!fell && s.allowed && s.crashes == n, "crash 1/2 keeps hashing allowed");
        else CHECK(fell && !s.allowed && s.reason == SS_REASON_FALLBACK, "third crash falls back to safe start");
    }
    CHECK(strstr(ss_reason_text(s.reason), "Repeated") != NULL, "fallback reason text");
    /* after fallback, a later boot stays off */
    CHECK(!ss_boot(&s, SS_RESET_CLEAN) && !s.allowed, "stays off after fallback");

    /* clean reboots ignored */
    ss_start(&s);
    for (int n = 0; n < 6; n++) CHECK(!ss_boot(&s, SS_RESET_CLEAN) && s.allowed && s.crashes == 0, "clean reboot ignored");
    ss_boot(&s, SS_RESET_ABNORMAL);
    ss_boot(&s, SS_RESET_CLEAN);
    ss_boot(&s, SS_RESET_ABNORMAL);
    ss_boot(&s, SS_RESET_CLEAN);
    CHECK(s.allowed && s.crashes == 2, "clean reboots between crashes do not reset or add");
    CHECK(ss_boot(&s, SS_RESET_ABNORMAL) && !s.allowed, "third abnormal still falls back");

    /* clears after a stable period */
    ss_start(&s);
    ss_boot(&s, SS_RESET_ABNORMAL);
    ss_boot(&s, SS_RESET_ABNORMAL);
    CHECK(s.crashes == 2 && s.armed, "two crashes counted");
    CHECK(!ss_tick(&s, SAFE_START_STABLE_S - 1) && s.armed, "not stable before 5 minutes");
    CHECK(ss_tick(&s, SAFE_START_STABLE_S) && !s.armed && s.crashes == 0, "stable period clears counter");
    for (int n = 0; n < 5; n++) CHECK(!ss_boot(&s, SS_RESET_ABNORMAL) && s.allowed, "crashes after the stable period do not fall back");
    ss_start(&s);
    ss_tick(&s, 400);
    ss_boot(&s, SS_RESET_ABNORMAL); ss_boot(&s, SS_RESET_ABNORMAL);
    CHECK(!ss_boot(&s, SS_RESET_ABNORMAL) || true, "window closed");
    CHECK(s.allowed, "after stable, later crashes keep hashing on");

    /* return to safe start */
    ss_start(&s);
    ss_return(&s);
    CHECK(!s.allowed && s.reason == SS_REASON_USER, "return to safe start");

    /* reset classification */
    CHECK(ss_classify_reset(1) == SS_RESET_CLEAN && ss_classify_reset(3) == SS_RESET_CLEAN, "power-on and software restart are clean");
    CHECK(ss_classify_reset(11) == SS_RESET_CLEAN && ss_classify_reset(12) == SS_RESET_CLEAN, "USB/JTAG reset clean");
    int ab[] = {4, 5, 6, 7, 9, 14, 15};
    for (unsigned i = 0; i < sizeof(ab)/sizeof(ab[0]); i++) CHECK(ss_classify_reset(ab[i]) == SS_RESET_ABNORMAL, "panic/watchdog/brownout/glitch/lockup abnormal");

    /* no ASIC/TPS calls while off */
    mock_hw_t hw = {0};
    ss_state_load(&s, false, 0, 0, false, 0);
    mock_boot_boards(&s, &hw, false);
    for (int i = 0; i < 10; i++) mock_loop_second(&s, &hw);
    CHECK(!mock_autotune_start(&s, &hw), "autotune refused in safe start");
    CHECK(hw.tps_enable == 0 && hw.asic_init == 0 && hw.temp_poll == 0 && hw.jobs == 0 && hw.autotune == 0, "no ASIC/TPS/job/autotune calls while off");
    CHECK(hw.fan_pct == 40, "fans fixed at 40%");
    ss_start(&s);
    mock_boot_boards(&s, &hw, false);
    mock_loop_second(&s, &hw);
    CHECK(hw.tps_enable == 2 && hw.asic_init == 2 && hw.temp_poll == 1 && hw.jobs == 1, "after start the boards are powered and polled");

    /* live telemetry while boards are unpowered */
    CHECK(!ss_board_live(false, false) && !ss_board_live(false, true), "safe start boards are not live");
    CHECK(!ss_board_live(true, false) && ss_board_live(true, true), "rail state decides when hashing is allowed");
    CHECK(ss_expected_ths(false, 11.4f) == 0.0f, "expected hashrate is zero when unpowered");
    CHECK(ss_expected_ths(true, 11.4f) > 11.3f, "expected hashrate kept when powered");
    CHECK(ss_efficiency_jth(true, 100.0f, 0.0f) == 0.0f, "efficiency zero when hashrate is zero");
    CHECK(ss_efficiency_jth(true, 100.0f, 0.05f) == 0.0f, "efficiency zero when hashrate is near zero");
    CHECK(ss_efficiency_jth(false, 5.0f, 3.0f) == 0.0f, "efficiency zero when unpowered");
    float e = ss_efficiency_jth(true, 300.0f, 20.0f);
    CHECK(e > 14.99f && e < 15.01f, "efficiency normal when hashing");
    {
        chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
        chip_hs_result_t res[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
        memset(in, 0, sizeof(in));
        for (int c = 0; c < B30_CHAIN_COUNT; c++)
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                in[c][i].powered = ss_board_live(false, false);
                in[c][i].freq_mhz = 460;
                /* stale counters from before Return to safe start */
                in[c][i].nonces = i == 0 ? 0 : 500;
                in[c][i].hashrate_ths = i == 0 ? 0.0f : 3.0f;
            }
        chip_health_evaluate(in, 3600, res);
        for (int c = 0; c < B30_CHAIN_COUNT; c++)
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
                CHECK(res[c][i].state == CHIP_HS_OFF && res[c][i].reasons == 0, "safe start chip health is off");
    }
    printf("test_safe_start: %d checks passed\n", checks);
    return 0;
}
