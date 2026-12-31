/* Costean OS host tests: per-chip PLL, limits, ramps, trial/confirm state machine,
 * NVS migration, health/outlier detection and Smart AutoTune decisions. */
#include "chip_tuning.h"
#include "bm1373_core.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int checks = 0;
#define CHECK(x) do { assert(x); checks++; } while (0)

static void test_pll(void)
{
    for (int k = 0; k <= 80; k++) {
        float f = 300.0f + 6.25f * k;
        uint32_t reg = 0;
        float a = bm1373_calc_pll(f, &reg);
        CHECK(fabsf(a - f) < 0.01f);                 /* every 6.25 MHz grid point is exact */
        CHECK(chip_tuning_snap_freq(f) == (uint16_t)lrintf(f));
    }
    CHECK(abs((int)chip_tuning_snap_freq(603.0f) - 603) <= 1);
    CHECK(abs((int)chip_tuning_snap_freq(602.0f) - 602) <= 1);
    CHECK(abs((int)chip_tuning_snap_freq(718.75f + 5.0f) - 724) <= 1);   /* +5 MHz nudge stays about 5 MHz */
    CHECK(chip_tuning_snap_freq(100.0f) == 300);
    CHECK(chip_tuning_snap_freq(900.0f) == 800);
    printf("  ok  per-chip PLL calc on the 6.25 MHz grid\n");
}

static void test_limits(void)
{
    CHECK(chip_tuning_check_freq(300) == NULL);
    CHECK(chip_tuning_check_freq(800) == NULL);
    CHECK(chip_tuning_check_freq(299.9) != NULL);
    CHECK(chip_tuning_check_freq(800.1) != NULL);
    CHECK(chip_tuning_check_volt(2900) == NULL);
    CHECK(chip_tuning_check_volt(4200) == NULL);
    CHECK(chip_tuning_check_volt(2899) != NULL);
    CHECK(chip_tuning_check_volt(4201) != NULL);
    CHECK(chip_tuning_mode_from_str("sync") == B30_TUNE_SYNC);
    CHECK(chip_tuning_mode_from_str("independent") == B30_TUNE_BOARD);
    CHECK(chip_tuning_mode_from_str("chip") == B30_TUNE_CHIP);
    CHECK(chip_tuning_mode_from_str("bogus") == -1);
    printf("  ok  server-side limit validation\n");
}

static void test_ramp(void)
{
    float f = 600;
    int steps = 0;
    while (fabsf(f - 740) > 0.01f && steps < 100) {
        float n = chip_tuning_ramp_next(f, 740, CHIP_TUNING_RAMP_STEP_MHZ);
        CHECK(n - f <= CHIP_TUNING_RAMP_STEP_MHZ + 0.01f && n > f);
        f = n; steps++;
    }
    CHECK(steps == 6);
    f = 740; steps = 0;
    while (fabsf(f - 460) > 0.01f && steps < 100) {
        float n = chip_tuning_ramp_next(f, 460, CHIP_TUNING_RAMP_STEP_MHZ);
        CHECK(f - n <= CHIP_TUNING_RAMP_STEP_MHZ + 0.01f && n < f);
        f = n; steps++;
    }
    CHECK(fabsf(f - 460) < 0.01f);
    CHECK(chip_tuning_ramp_next(600, 606.25f, 25) == 606.25f);
    printf("  ok  gradual frequency ramp steps (max 25 MHz, no overshoot)\n");
}

static tune_settings_t normal(void)
{
    b30_config_t cfg;
    config_store_defaults(&cfg);
    tune_settings_t t;
    chip_tuning_from_config(&cfg, &t);
    return t;
}

static void test_session(void)
{
    tune_settings_t n = normal();
    CHECK(n.freq_mhz == 600 && n.volt_mv == 3240);
    tune_session_t ss;
    tune_session_init(&ss, &n);

    tune_settings_t trial = n;
    trial.work_mode = B30_MODE_CUSTOM;
    trial.freq_mhz = 650;
    for (int c = 0; c < 2; c++) for (int i = 0; i < 3; i++) trial.chip_freq[c][i] = 650;
    CHECK(tune_session_apply(&ss, &trial, 100) == TUNE_EV_TRIAL_STARTED);
    CHECK(ss.pending && ss.deadline_s == 160);
    CHECK(tune_session_seconds_left(&ss, 130) == 30);
    CHECK(tune_session_tick(&ss, 159) == TUNE_EV_NONE);
    CHECK(tune_session_tick(&ss, 160) == TUNE_EV_REVERTED_TIMEOUT);
    CHECK(!ss.pending && ss.active.freq_mhz == 600);

    CHECK(tune_session_apply(&ss, &trial, 200) == TUNE_EV_TRIAL_STARTED);
    CHECK(tune_session_confirm(&ss) == TUNE_EV_CONFIRMED);
    CHECK(!ss.pending && ss.confirmed.freq_mhz == 650);
    CHECK(tune_session_tick(&ss, 1000) == TUNE_EV_NONE);
    CHECK(tune_session_confirm(&ss) == TUNE_EV_NONE);

    tune_settings_t t2 = trial;
    t2.volt_mv = 3300;
    CHECK(tune_session_apply(&ss, &t2, 300) == TUNE_EV_TRIAL_STARTED);
    CHECK(tune_session_revert(&ss) == TUNE_EV_REVERTED_USER);
    CHECK(ss.active.volt_mv == 3240 || ss.active.volt_mv == trial.volt_mv);
    CHECK(ss.active.freq_mhz == 650);

    CHECK(tune_session_apply(&ss, &t2, 400) == TUNE_EV_TRIAL_STARTED);
    CHECK(tune_session_safety_trip(&ss) == TUNE_EV_REVERTED_SAFETY);
    CHECK(!ss.pending && chip_tuning_equal(&ss.active, &ss.confirmed));

    /* a new trial while one is pending restarts the 60 s window */
    CHECK(tune_session_apply(&ss, &t2, 500) == TUNE_EV_TRIAL_STARTED);
    CHECK(tune_session_apply(&ss, &trial, 530) == TUNE_EV_TRIAL_STARTED);
    CHECK(ss.deadline_s == 590);
    tune_session_set_confirmed(&ss, &n);
    CHECK(!ss.pending && ss.active.freq_mhz == 600);
    printf("  ok  trial / confirm / revert / 60 s auto-revert / safety fallback state machine\n");
}

static void test_modes(void)
{
    tune_settings_t t = normal();
    t.mode = B30_TUNE_SYNC;
    t.work_mode = B30_MODE_CUSTOM;
    t.chip_freq[0][1] = 625;
    t.chip_freq[1][1] = 500;
    chip_tuning_normalize(&t);
    CHECK(chip_tuning_chip_freq(&t, 1, 1) == 625);   /* sync: Board 1 follows matching Board 0 chip */

    t.mode = B30_TUNE_CHIP;
    t.board_volt[0] = 3200; t.board_volt[1] = 3300;
    t.chip_freq[1][2] = 575;
    chip_tuning_normalize(&t);
    CHECK(chip_tuning_board_volt(&t, 1) == 3300);
    CHECK(chip_tuning_chip_freq(&t, 1, 2) == 575);
    chip_tuning_mirror(&t);
    CHECK(chip_tuning_board_volt(&t, 1) == 3200);
    CHECK(chip_tuning_chip_freq(&t, 1, 2) == chip_tuning_chip_freq(&t, 0, 2));

    b30_config_t cfg;
    config_store_defaults(&cfg);
    chip_tuning_to_config(&t, &cfg);
    CHECK(cfg.tune_mode == B30_TUNE_CHIP && cfg.tune_independent);
    CHECK(config_store_chip_freq(&cfg, 1, 2) == cfg.chip_freq_mhz[0][2]);
    float ths = chip_tuning_expected_ths(&t);
    CHECK(ths > 20.0f && ths < 32.0f);
    CHECK(chip_tuning_estimate_power_w(&t) > 100.0f);
    printf("  ok  synchronized follow, independent per-chip, mirror, estimates\n");
}

static void test_migration(void)
{
    b30_config_t cfg;
    /* older synchronized custom */
    config_store_defaults(&cfg);
    cfg.work_mode = B30_MODE_CUSTOM;
    cfg.freq_mhz = 700; cfg.volt_mv = 3400;
    cfg.tune_independent = false;
    config_store_migrate_tuning(&cfg, false);
    config_store_clamp(&cfg);
    CHECK(cfg.tune_mode == B30_TUNE_SYNC);
    CHECK(config_store_chip_freq(&cfg, 1, 2) == 700);

    /* older independent per board */
    config_store_defaults(&cfg);
    cfg.work_mode = B30_MODE_CUSTOM;
    cfg.tune_independent = true;
    cfg.chain_freq_mhz[0] = 650; cfg.chain_freq_mhz[1] = 580;
    cfg.chain_volt_mv[0] = 3300; cfg.chain_volt_mv[1] = 3200;
    config_store_migrate_tuning(&cfg, false);
    config_store_clamp(&cfg);
    CHECK(cfg.tune_mode == B30_TUNE_BOARD && cfg.tune_independent);
    CHECK(config_store_chip_freq(&cfg, 0, 1) == 650);
    CHECK(config_store_chip_freq(&cfg, 1, 1) == 580);
    CHECK(config_store_chain_volt_mv(&cfg, 1) == 3200);

    /* older preset Normal */
    config_store_defaults(&cfg);
    config_store_migrate_tuning(&cfg, false);
    config_store_clamp(&cfg);
    CHECK(cfg.tune_mode == B30_TUNE_SYNC && config_store_chip_freq(&cfg, 0, 0) == 600);

    /* stored per-chip values are kept */
    cfg.tune_mode = B30_TUNE_CHIP;
    cfg.work_mode = B30_MODE_CUSTOM;
    cfg.chip_freq_mhz[1][0] = 612;
    config_store_migrate_tuning(&cfg, true);
    config_store_clamp(&cfg);
    CHECK(cfg.chip_freq_mhz[1][0] == 613 || cfg.chip_freq_mhz[1][0] == 612);

    /* presets reset tuning to synchronized */
    cfg.work_mode = B30_MODE_TURBO;
    config_store_clamp(&cfg);
    CHECK(cfg.tune_mode == B30_TUNE_SYNC && !cfg.tune_independent && config_store_chip_freq(&cfg, 1, 1) == 740);

    config_store_defaults(&cfg);
    cfg.volt_step_limit_mv = 200;
    config_store_clamp(&cfg);
    CHECK(cfg.volt_step_limit_mv == 100);
    printf("  ok  NVS migration from older tuning config\n");
}

static void test_health(void)
{
    float v[6] = {0.5f, 0.4f, 0.6f, 7.0f, 0.5f, 0.45f};
    float m = chip_tuning_median(v, 6);
    CHECK(m > 0.4f && m < 0.6f);
    CHECK(chip_tuning_error_outlier(5000, 7.0f, m));
    CHECK(!chip_tuning_error_outlier(5000, 0.6f, m));
    CHECK(!chip_tuning_error_outlier(10, 50.0f, m));
    CHECK(chip_tuning_chip_health(60, 5000, 7.0f, m, true) == CHIP_HEALTH_HIGH_ERRORS);
    CHECK(chip_tuning_chip_health(91, 5000, 0.5f, m, true) == CHIP_HEALTH_HOT);
    CHECK(chip_tuning_chip_health(60, 5000, 0.5f, m, true) == CHIP_HEALTH_OK);
    CHECK(chip_tuning_chip_health(60, 5000, 0.5f, m, false) == CHIP_HEALTH_IDLE);
    printf("  ok  chip health badges and error outlier highlight\n");
}

static void test_autotune(void)
{
    autotune_input_t in;
    memset(&in, 0, sizeof(in));
    in.goal = AUTOTUNE_BALANCED;
    in.freq_mhz = 600; in.board_volt_mv = 3240;
    in.checked_1m = 1000; in.err_rate_1m_pct = 0.2f;
    in.temp_c = 55; in.board_temp_c = 45; in.vr_temp_c = 60; in.board_power_w = 180;
    autotune_decision_t d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_RAISE_FREQ && d.new_freq_mhz == 606);

    in.err_rate_1m_pct = 5.0f;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_LOWER_FREQ && d.new_freq_mhz == 594);

    in.err_rate_1m_pct = 0.2f; in.goal = AUTOTUNE_EFFICIENCY;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_LOWER_VOLT && d.new_volt_mv == 3230);
    in.volt_lowered_before = true;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_HOLD);

    in.goal = AUTOTUNE_MAX_HASH; in.temp_c = 86.0f;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_LOWER_FREQ && d.new_freq_mhz == 588);

    in.temp_c = 55; in.board_power_w = 280;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_LOWER_FREQ);

    in.board_power_w = 180; in.checked_1m = 10;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_HOLD);

    in.checked_1m = 1000; in.freq_mhz = 800;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.action == AUTOTUNE_HOLD && d.new_freq_mhz <= 800);
    in.freq_mhz = 300; in.err_rate_1m_pct = 9.0f;
    d = chip_tuning_autotune_decide(&in);
    CHECK(d.new_freq_mhz >= 300);
    printf("  ok  Smart AutoTune decision logic\n");
}

int main(void)
{
    printf("Running Costean B30 Chip Tuning host tests...\n");
    test_pll();
    test_limits();
    test_ramp();
    test_session();
    test_modes();
    test_migration();
    test_health();
    test_autotune();
    printf("ALL CHIP TUNING TESTS PASSED (%d checks)\n", checks);
    return 0;
}
