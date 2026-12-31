/* Host tests for Costean OS per-chip health and manual per-chip frequency limits. */
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "chip_health.h"
#include "bm1373_core.h"

static int checks = 0;
#define CHECK(c, msg) do { checks++; if (!(c)) { fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); return 1; } } while (0)

static uint32_t nonce_for_chip(int chip, uint32_t low)
{
    /* Bits 24..17 of the big-endian nonce word hold the chip field; 256/3 = 85 per chip. */
    uint32_t be = 0x5A000000U | ((uint32_t)(chip * 85 + 10) << 17) | (low & 0x1FFFF);
    return ((be & 0xFF) << 24) | ((be & 0xFF00) << 8) | ((be & 0xFF0000) >> 8) | ((be >> 24) & 0xFF);
}

static void fill(chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN])
{
    memset(in, 0, sizeof(chip_hs_input_t) * B30_TOTAL_CHIPS);
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            chip_hs_input_t *x = &in[c][i];
            x->powered = true;
            x->freq_mhz = 460;
            x->hashrate_ths = 3.0f;
            x->nonces = 500;
            x->checked = 500;
            x->hw_errors = 2;
            x->checked_1m = 200;
            x->hw_errors_1m = 1;
            x->polls = 300;
            x->no_reply = 0;
        }
}

int main(void)
{
    /* 1. Nonce-to-chip attribution */
    for (int chip = 0; chip < 3; chip++) {
        CHECK(bm1373_nonce_chip_index(nonce_for_chip(chip, 0x1234), 3) == chip, "nonce attributed to its chip");
        CHECK(bm1373_nonce_chip_index(nonce_for_chip(chip, 0x1FFFF), 3) == chip, "nonce attributed regardless of low bits");
    }
    {
        int count[3] = {0, 0, 0};
        for (uint32_t k = 0; k < 3000; k++) {
            int chip = (int)(k % 3);
            int idx = bm1373_nonce_chip_index(nonce_for_chip(chip, k * 7919u), 3);
            CHECK(idx >= 0 && idx < 3, "index in range");
            count[idx]++;
        }
        CHECK(count[0] == 1000 && count[1] == 1000 && count[2] == 1000, "even attribution across chips");
    }

    /* 2. Weak-chip flagging */
    chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    chip_hs_result_t out[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    fill(in);
    chip_health_evaluate(in, 600, out);
    for (int c = 0; c < 2; c++) for (int i = 0; i < 3; i++) CHECK(out[c][i].state == CHIP_HS_OK, "balanced chips are OK");

    fill(in);
    in[0][1].hashrate_ths = 1.8f; /* 60% of the others */
    chip_health_evaluate(in, 600, out);
    CHECK(out[0][1].state == CHIP_HS_WEAK && (out[0][1].reasons & CHIP_HS_REASON_LOW_HASH), "low hashrate flagged weak");
    CHECK(out[0][0].state == CHIP_HS_OK && out[0][2].state == CHIP_HS_OK && out[1][1].state == CHIP_HS_OK, "other chips stay OK");

    fill(in);
    in[1][2].hashrate_ths = 2.3f; /* ~77%: below average but not well below */
    chip_health_evaluate(in, 600, out);
    CHECK(out[1][2].state == CHIP_HS_OK, "slightly low chip not flagged");

    fill(in);
    in[0][2].freq_mhz = 300; /* deliberately lowered: hashrate scales with frequency */
    in[0][2].hashrate_ths = 3.0f * 300.0f / 460.0f;
    chip_health_evaluate(in, 600, out);
    CHECK(out[0][2].state == CHIP_HS_OK, "manually lowered chip not flagged for lower hashrate");

    fill(in);
    in[1][0].hw_errors_1m = 6; /* 3% in the last minute */
    chip_health_evaluate(in, 600, out);
    CHECK(out[1][0].state == CHIP_HS_WEAK && (out[1][0].reasons & CHIP_HS_REASON_ERRORS), "recent high error rate flagged");
    fill(in);
    in[1][0].checked_1m = 20; in[1][0].hw_errors_1m = 3;
    chip_health_evaluate(in, 600, out);
    CHECK(!(out[1][0].reasons & CHIP_HS_REASON_ERRORS), "errors need enough checked nonces in the window");
    fill(in);
    in[1][0].hw_errors = 70; /* 14% lifetime, last minute clean: chip was fixed */
    chip_health_evaluate(in, 600, out);
    CHECK(out[1][0].state == CHIP_HS_OK, "lifetime errors alone do not flag a chip");
    fill(in);
    {
        /* Shape of real data: 1-minute rates 2.90, 0.52, 0.15, 0.53, 3.84, 1.27 */
        const int e[2][3] = {{290, 52, 15}, {53, 384, 127}};
        for (int c = 0; c < 2; c++) for (int i = 0; i < 3; i++) { in[c][i].checked_1m = 10000; in[c][i].hw_errors_1m = e[c][i]; }
        chip_health_evaluate(in, 600, out);
        CHECK(out[0][0].state == CHIP_HS_WEAK && out[1][1].state == CHIP_HS_WEAK, "recent rates near 3% flagged");
        CHECK(out[0][1].state == CHIP_HS_OK && out[0][2].state == CHIP_HS_OK && out[1][0].state == CHIP_HS_OK && out[1][2].state == CHIP_HS_OK, "recent rates under 2% not flagged");
    }

    fill(in);
    in[0][0].no_reply = 90; /* 30% of 300 */
    chip_health_evaluate(in, 600, out);
    CHECK(out[0][0].state == CHIP_HS_WEAK && (out[0][0].reasons & CHIP_HS_REASON_NO_REPLY), "no-reply rate flagged");

    fill(in);
    in[1][1].nonces = 0; in[1][1].hashrate_ths = 0.0f;
    chip_health_evaluate(in, 600, out);
    CHECK(out[1][1].state == CHIP_HS_WEAK && (out[1][1].reasons & CHIP_HS_REASON_SILENT), "silent chip flagged");

    fill(in);
    in[0][1].hashrate_ths = 1.0f;
    chip_health_evaluate(in, 30, out);
    CHECK(out[0][1].state == CHIP_HS_WARMUP, "no judgement during warm-up");

    fill(in);
    in[0][0].powered = false; in[0][1].powered = false; in[0][2].powered = false;
    chip_health_evaluate(in, 600, out);
    CHECK(out[0][0].state == CHIP_HS_OFF, "rail off reported as off");

    /* 3. Manual frequency clamping */
    tune_settings_t s;
    chip_tuning_preset(&s, B30_MODE_ECO);
    CHECK(chip_health_mode_freq(&s) == 460, "Eco mode frequency 460");
    chip_tuning_preset(&s, B30_MODE_NORMAL);
    CHECK(chip_health_mode_freq(&s) == 600, "Normal mode frequency 600");
    chip_tuning_preset(&s, B30_MODE_TURBO);
    CHECK(chip_health_mode_freq(&s) == 740, "Turbo mode frequency 740");
    CHECK(chip_health_clamp_manual(500, 460) == 460, "never above the mode frequency");
    CHECK(chip_health_clamp_manual(900, 740) == 740, "never above Turbo");
    CHECK(chip_health_clamp_manual(200, 460) == 300, "floor 300 MHz");
    CHECK(chip_health_clamp_manual(NAN, 460) == 460, "NaN falls back to mode frequency");
    CHECK(chip_health_step(460, -6.25, 460) == chip_tuning_snap_freq(453.75f), "minus step 6.25");
    CHECK(chip_health_step(460, 6.25, 460) == 460, "plus step cannot exceed mode");
    CHECK(chip_health_step(302, -25, 460) == 300, "minus step stops at floor");
    CHECK(chip_health_step(435, -25, 460) == chip_tuning_snap_freq(410), "25 MHz step");
    CHECK(chip_health_clamp_manual(433.0, 460) == chip_tuning_snap_freq(433.0f), "snapped to PLL");

    /* 4. Smart AutoTune interaction */
    chip_tuning_preset(&s, B30_MODE_ECO);
    CHECK(chip_health_autotune_allowed(&s), "AutoTune allowed at mode default");
    CHECK(!chip_health_manual_active(&s), "no manual chip at default");
    for (int c = 0; c < 2; c++) for (int i = 0; i < 3; i++) s.chip_freq[c][i] = 460;
    s.mode = B30_TUNE_CHIP;
    s.work_mode = B30_MODE_CUSTOM;
    s.freq_mhz = 460;
    s.chip_freq[1][1] = chip_health_step(460, -25, 460);
    CHECK(chip_health_manual_active(&s), "lowered chip counts as manual");
    CHECK(!chip_health_autotune_allowed(&s), "AutoTune blocked while a manual chip frequency is set");
    for (int c = 0; c < 2; c++) for (int i = 0; i < 3; i++) s.chip_freq[c][i] = chip_health_mode_freq(&s);
    CHECK(chip_health_autotune_allowed(&s), "AutoTune allowed again after reset to mode default");
    chip_tuning_preset(&s, B30_MODE_TURBO);
    s.mode = B30_TUNE_BOARD;
    s.board_freq[0] = 700; s.board_freq[1] = 740;
    CHECK(!chip_health_autotune_allowed(&s), "board frequency below mode counts as manual");

    CHECK(strstr(chip_health_restart_note("Task watchdog"), "Watchdog") != NULL, "watchdog restart note");
    CHECK(chip_health_restart_note("Power-on")[0] == '\0', "no note for power-on");

    printf("test_chip_health: %d checks passed\n", checks);
    return 0;
}
