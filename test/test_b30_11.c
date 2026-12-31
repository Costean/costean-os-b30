/* Costean OS B30 host tests: touch gestures, page nav, Block Found hold ring,
 * SC7A20 rotation hysteresis, LED effect math, settings persistence & preview rendering. */
#include "touch_ui_core.h"
#include "led_core.h"
#include "lcd_pages.h"
#include "config_store.h"
#include "setup_core.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;
static int g_fails = 0;

#define CHECK(cond, msg) do {     g_checks++;     if (!(cond)) {         fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg);         g_fails++;     } } while (0)

static void test_gestures_and_nav(void)
{
    touch_ui_state_t ui;
    touch_ui_init(&ui, 1000);
    CHECK(ui.page == LCD_PAGE_OVERVIEW, "starts on Overview");
    CHECK(!ui.dimmed && !ui.status_bar_open, "awake and status bar closed");

    /* Coordinate mapping across all 4 rotations */
    int16_t mx = 0, my = 0;
    touch_ui_map_coords(10, 20, 0, &mx, &my);
    CHECK(mx == 10 && my == 20, "rot 0 maps identity");
    touch_ui_map_coords(10, 20, 90, &mx, &my);
    CHECK(mx == 219 && my == 10, "rot 90 maps correctly");
    touch_ui_map_coords(10, 20, 180, &mx, &my);
    CHECK(mx == 229 && my == 219, "rot 180 maps correctly");
    touch_ui_map_coords(10, 20, 270, &mx, &my);
    CHECK(mx == 20 && my == 229, "rot 270 maps correctly");

    /* Swipe left through all 8 pages and wrap back to Overview */
    uint32_t t = 2000;
    for (int i = 0; i < LCD_PAGE_COUNT; i++) {
        CHECK(touch_ui_process(&ui, true, 180, 120, t, false, false, false) == TOUCH_ACT_NONE, "down");
        CHECK(touch_ui_process(&ui, true, 100, 122, t + 60, false, false, false) == TOUCH_ACT_NONE, "move left");
        touch_action_t act = touch_ui_process(&ui, false, 100, 122, t + 100, false, false, false);
        CHECK(act == TOUCH_ACT_PAGE_CHANGED, "swipe left changes page");
        CHECK(ui.page == (lcd_page_t)((i + 1) % LCD_PAGE_COUNT), "page incremented");
        t += 300;
    }
    CHECK(ui.page == LCD_PAGE_OVERVIEW, "wrapped back to Overview");

    /* Swipe right wraps from Overview to Chip health */
    touch_ui_process(&ui, true, 60, 120, t, false, false, false);
    touch_ui_process(&ui, true, 160, 118, t + 80, false, false, false);
    CHECK(touch_ui_process(&ui, false, 160, 118, t + 100, false, false, false) == TOUCH_ACT_PAGE_CHANGED, "swipe right");
    CHECK(ui.page == LCD_PAGE_CHIPS, "wrapped to Chip health");
    t += 300;

    /* Swipe down opens status bar, tap lights button toggles lights, swipe up closes */
    touch_ui_process(&ui, true, 120, 20, t, false, false, false);
    touch_ui_process(&ui, true, 122, 90, t + 80, false, false, false);
    CHECK(touch_ui_process(&ui, false, 122, 90, t + 100, false, false, false) == TOUCH_ACT_STATUS_BAR, "swipe down opens status bar");
    CHECK(ui.status_bar_open, "status bar open");
    t += 300;

    int16_t lx = (TOUCH_LIGHT_BTN_X0 + TOUCH_LIGHT_BTN_X1) / 2;
    int16_t ly = (TOUCH_LIGHT_BTN_Y0 + TOUCH_LIGHT_BTN_Y1) / 2;
    touch_ui_process(&ui, true, lx, ly, t, false, false, false);
    CHECK(touch_ui_process(&ui, false, lx, ly, t + 80, false, false, false) == TOUCH_ACT_TOGGLE_LIGHTS, "lights button toggles");
    CHECK(ui.status_bar_open, "status bar stays open after lights tap");
    t += 300;

    touch_ui_process(&ui, true, 120, 90, t, false, false, false);
    touch_ui_process(&ui, true, 118, 20, t + 70, false, false, false);
    CHECK(touch_ui_process(&ui, false, 118, 20, t + 90, false, false, false) == TOUCH_ACT_STATUS_BAR, "swipe up closes status bar");
    CHECK(!ui.status_bar_open, "status bar closed");

    /* Dim timeout & tap-to-wake */
    CHECK(!touch_ui_tick(&ui, t + 30000, 60, false, false, false), "not dimmed before 60s");
    CHECK(touch_ui_tick(&ui, t + 61000, 60, false, false, false), "dimmed after 60s");
    CHECK(ui.dimmed, "dimmed flag set");
    /* First tap wakes and is consumed (does not change page) */
    lcd_page_t prev = ui.page;
    CHECK(touch_ui_process(&ui, true, 180, 120, t + 62000, false, false, false) == TOUCH_ACT_WOKE, "tap wakes");
    CHECK(!ui.dimmed, "awake after tap");
    CHECK(touch_ui_process(&ui, false, 80, 120, t + 62100, false, false, false) == TOUCH_ACT_NONE, "wake touch consumed");
    CHECK(ui.page == prev, "page unchanged on wake");

    /* Never-dim when timeout == 0 */
    CHECK(!touch_ui_tick(&ui, t + 900000, 0, false, false, false), "timeout 0 never dims");

    /* Setup and standby screens are never hijacked */
    touch_ui_process(&ui, true, 180, 120, t + 63000, false, true, false);
    CHECK(touch_ui_process(&ui, false, 80, 120, t + 63100, false, true, false) == TOUCH_ACT_NONE, "setup screen ignores swipe");
    CHECK(ui.page == prev, "page unchanged during setup");
    touch_ui_process(&ui, true, 180, 120, t + 64000, false, false, true);
    CHECK(touch_ui_process(&ui, false, 80, 120, t + 64100, false, false, true) == TOUCH_ACT_NONE, "standby ignores swipe");
}

static void test_block_found_touch(void)
{
    touch_ui_state_t ui;
    touch_ui_init(&ui, 1000);
    uint32_t t = 5000;

    /* Short tap toggles details */
    touch_ui_process(&ui, true, 120, 120, t, true, false, false);
    CHECK(touch_ui_process(&ui, false, 122, 118, t + 150, true, false, false) == TOUCH_ACT_BLOCK_DETAILS, "tap toggles block details");
    CHECK(ui.block_details, "details now shown");

    /* Partial hold (< 2s) shows progress ring and cancels on early release */
    t += 500;
    touch_ui_process(&ui, true, 120, 120, t, true, false, false);
    CHECK(touch_ui_process(&ui, true, 121, 121, t + 1000, true, false, false) == TOUCH_ACT_HOLD_UPDATE, "1s hold updates progress");
    CHECK(ui.block_hold_pct >= 45 && ui.block_hold_pct <= 55, "50% at 1s");
    CHECK(touch_ui_process(&ui, false, 121, 121, t + 1200, true, false, false) == TOUCH_ACT_HOLD_UPDATE, "early lift clears ring");
    CHECK(ui.block_hold_pct == 0, "ring cleared");

    /* Full 2-second hold dismisses Block Found */
    t += 2000;
    touch_ui_process(&ui, true, 120, 120, t, true, false, false);
    touch_ui_process(&ui, true, 120, 120, t + 1500, true, false, false);
    CHECK(ui.block_hold_pct >= 70, "75% at 1.5s");
    CHECK(touch_ui_process(&ui, true, 122, 119, t + 2000, true, false, false) == TOUCH_ACT_BLOCK_DISMISS, "2s hold dismisses");
    CHECK(touch_ui_process(&ui, false, 122, 119, t + 2100, true, false, false) == TOUCH_ACT_NONE, "release after dismiss no-op");
}

static void test_rotation_hysteresis(void)
{
    accel_rot_state_t ar;
    accel_rot_init(&ar, 270);
    CHECK(ar.current_deg == 270, "starts at 270");

    /* Lying flat (az = 980 mg) must not change rotation */
    for (int i = 0; i < 5; i++) {
        CHECK(!accel_rot_update(&ar, 100, 100, 980), "flat ignored");
    }
    CHECK(ar.current_deg == 270, "still 270 when flat");

    /* Hysteresis deadband near 45 deg (ax=550, ay=550) must not flip */
    for (int i = 0; i < 5; i++) {
        CHECK(!accel_rot_update(&ar, 550, 550, 100), "deadband ignored");
    }

    /* Rotate to 0 deg (ay = +950 mg): requires 3 consecutive samples */
    CHECK(!accel_rot_update(&ar, 50, 950, 100), "sample 1 debouncing");
    CHECK(!accel_rot_update(&ar, 40, 940, 110), "sample 2 debouncing");
    CHECK(accel_rot_update(&ar, 30, 960, 90), "sample 3 commits rotation");
    CHECK(ar.current_deg == 0, "rotated to 0 deg");

    /* Manual overrides take precedence */
    CHECK(accel_rot_effective_deg(LCD_ROT_AUTO, &ar) == 0, "auto uses accel");
    CHECK(accel_rot_effective_deg(LCD_ROT_90, &ar) == 90, "manual 90");
    CHECK(accel_rot_effective_deg(LCD_ROT_180, &ar) == 180, "manual 180");
    CHECK(accel_rot_effective_deg(LCD_ROT_270, &ar) == 270, "manual 270");
}

static void test_led_effects_and_caps(void)
{
    b30_led_cfg_t cfg;
    led_core_defaults(&cfg);
    b30_led_status_t st = {
        .hashing = true, .standby = false, .fault = false, .overheat = false,
        .pool_connected = true, .block_found = false, .time_valid = true, .local_min = 12 * 60
    };
    b30_rgb_t px[34];

    /* Hardware brightness cap: 100% user maps to <= 65% of 255 (166) */
    uint8_t sc100 = led_core_effective_scale(100);
    CHECK(sc100 <= 167 && sc100 >= 160, "brightness capped at 65%");

    /* Full white at 100% brightness must obey total current budget (sum <= 34*180) */
    cfg.ch[0].effect = LED_FX_SOLID;
    cfg.ch[0].r = 255; cfg.ch[0].g = 255; cfg.ch[0].b = 255;
    cfg.ch[0].brightness = 100;
    led_core_render(&cfg, 0, &st, 0, px, 34);
    uint32_t sum = 0;
    for (int i = 0; i < 34; i++) sum += px[i].r + px[i].g + px[i].b;
    CHECK(sum <= B30_LED_POWER_BUDGET_SUM && sum > 0, "total current cap enforced");

    /* Breathing varies smoothly over time */
    cfg.ch[0].effect = LED_FX_BREATHING;
    cfg.ch[0].r = 238; cfg.ch[0].g = 138; cfg.ch[0].b = 76;
    b30_rgb_t b0[34], b1[34];
    led_core_render(&cfg, 0, &st, 0, b0, 34);
    led_core_render(&cfg, 0, &st, 1800, b1, 34);
    CHECK(b1[0].r > b0[0].r * 3, "breathing peaks at half-period");

    /* Rainbow produces distinct hues across the strip */
    cfg.ch[0].effect = LED_FX_RAINBOW;
    led_core_render(&cfg, 0, &st, 500, px, 34);
    CHECK(px[0].r != px[11].r || px[0].g != px[11].g || px[0].b != px[11].b, "rainbow varies across LEDs");

    /* Status mode: green hashing */
    cfg.ch[0].effect = LED_FX_STATUS;
    cfg.ch[0].brightness = 80;
    led_core_render(&cfg, 0, &st, 1000, px, 34);
    CHECK(px[0].g > px[0].r * 2 && px[0].g > px[0].b, "status hashing = green");

    /* Status mode: pool offline blinks */
    st.pool_connected = false;
    led_core_render(&cfg, 0, &st, 100, px, 34);
    CHECK(px[0].r > 0, "pool offline blink ON phase");
    led_core_render(&cfg, 0, &st, 600, px, 34);
    CHECK(px[0].r == 0 && px[0].g == 0 && px[0].b == 0, "pool offline blink OFF phase");
    st.pool_connected = true;

    /* Status mode: overheat/fault = red */
    st.overheat = true;
    led_core_render(&cfg, 0, &st, 0, px, 34);
    CHECK(px[0].r > px[0].g * 3 && px[0].r > px[0].b * 3, "status overheat = red");
    st.overheat = false;

    /* Standby suppression: off when off_in_standby=true, amber when false */
    st.standby = true;
    cfg.off_in_standby = true;
    led_core_render(&cfg, 0, &st, 0, px, 34);
    CHECK(px[0].r == 0 && px[0].g == 0 && px[0].b == 0, "off in standby when enabled");
    cfg.off_in_standby = false;
    led_core_render(&cfg, 0, &st, 0, px, 34);
    CHECK(px[0].r > 0 && px[0].g > 0 && px[0].r > px[0].b * 2, "amber in standby when off_in_standby=false");
    st.standby = false;

    /* Quiet hours midnight wrap (22:00..07:00) */
    CHECK(led_core_in_quiet_hours(23 * 60, 22 * 60, 7 * 60), "23:00 in 22:00..07:00");
    CHECK(led_core_in_quiet_hours(3 * 60, 22 * 60, 7 * 60), "03:00 in 22:00..07:00");
    CHECK(!led_core_in_quiet_hours(12 * 60, 22 * 60, 7 * 60), "12:00 not in quiet hours");
    cfg.quiet_enabled = true;
    st.local_min = 23 * 60 + 30;
    led_core_render(&cfg, 0, &st, 0, px, 34);
    CHECK(px[0].r == 0 && px[0].g == 0 && px[0].b == 0, "quiet hours turns strip off");

    /* Block Found celebration overrides quiet hours & standby */
    st.block_found = true;
    st.standby = true;
    cfg.off_in_standby = true;
    led_core_render(&cfg, 0, &st, 100, px, 34);
    CHECK(px[0].r > 50 && px[0].g > 20, "Block Found celebration shines during quiet/standby");
}

static void test_config_and_allowlist(void)
{
    b30_config_t cfg;
    config_store_defaults(&cfg);
    CHECK(cfg.lcd_dim_timeout_s == 60, "default dim timeout 60s");
    CHECK(cfg.lcd_rot_mode == 0, "default rotation auto");
    CHECK(cfg.led.ch[0].enabled && cfg.led.ch[0].effect == LED_FX_STATUS, "default LED status on");
    CHECK(cfg.led.off_in_standby, "default off_in_standby true");

    cfg.lcd_dim_timeout_s = 5;
    cfg.lcd_rot_mode = 99;
    cfg.led.ch[0].brightness = 250;
    cfg.led.ch[0].effect = 42;
    config_store_clamp(&cfg);
    CHECK(cfg.lcd_dim_timeout_s == 15, "dim timeout clamped to min 15s");
    CHECK(cfg.lcd_rot_mode == 0, "rot mode clamped to 0");
    CHECK(cfg.led.ch[0].brightness == 100, "led brightness clamped to 100");
    CHECK(cfg.led.ch[0].effect == LED_FX_STATUS, "led effect clamped");

    /* Setup-network allowlist must keep blocking lighting & display endpoints */
    CHECK(!setup_ap_path_allowed("GET", "/api/lighting"), "setup AP blocks GET /api/lighting");
    CHECK(!setup_ap_path_allowed("POST", "/api/lighting"), "setup AP blocks POST /api/lighting");
    CHECK(!setup_ap_path_allowed("GET", "/api/display"), "setup AP blocks GET /api/display");
    CHECK(!setup_ap_path_allowed("POST", "/api/display"), "setup AP blocks POST /api/display");
}

int main(int argc, char **argv)
{
    test_gestures_and_nav();
    test_block_found_touch();
    test_rotation_hysteresis();
    test_led_effects_and_caps();
    test_config_and_allowlist();

    (void)argc; (void)argv;

    printf("touch UI tests: %d checks, %d failures\n", g_checks, g_fails);
    return g_fails ? 1 : 0;
}
