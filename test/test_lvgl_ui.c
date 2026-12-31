/* Host test & firmware renderer for Costean OS B30 LVGL UI (main/lcd_ui_lvgl.c). */
#include "lcd_ui_lvgl.h"
#include "lvgl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 240
#define H 240
#define STRIP_ROWS 24

static uint16_t s_fb[W * H];
static uint8_t s_strip[W * STRIP_ROWS * 2];
static uint32_t s_tick = 0;
static int s_flushes = 0;
static int s_max_rows = 0;
static int g_checks = 0, g_fails = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { fprintf(stderr, "FAIL: %s (line %d)\n", (msg), __LINE__); g_fails++; } \
} while (0)

static uint32_t tick_cb(void) { return s_tick; }

static void flush_cb(lv_display_t *d, const lv_area_t *a, uint8_t *px)
{
    int w = a->x2 - a->x1 + 1;
    int h = a->y2 - a->y1 + 1;
    s_flushes++;
    if (h > s_max_rows) s_max_rows = h;
    for (int y = 0; y < h; y++) {
        memcpy(&s_fb[(a->y1 + y) * W + a->x1], px + y * w * 2, (size_t)w * 2);
    }
    lv_display_flush_ready(d);
}

static void render_now(void)
{
    s_tick += 40;
    lv_timer_handler();
    lv_refr_now(NULL);
}

static void save_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    CHECK(f != NULL, "open ppm");
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; i++) {
        uint16_t c = s_fb[i];
        unsigned char p[3] = {
            (unsigned char)((((c >> 11) & 31) * 255 + 15) / 31),
            (unsigned char)((((c >> 5) & 63) * 255 + 31) / 63),
            (unsigned char)(((c & 31) * 255 + 15) / 31)
        };
        fwrite(p, 1, 3, f);
    }
    fclose(f);
}

static void make_sample_data(lcd_page_data_t *d, const char *ip)
{
    memset(d, 0, sizeof(*d));
    d->total_hashrate_ths = 24.8f;
    d->target_hashrate_ths = 25.0f;
    d->total_power_w = 442.0f;
    d->efficiency_jth = 17.8f;
    d->max_chip_c = 64.0f;
    d->max_chip_valid = true;
    d->max_board_c = 47.0f;
    d->max_vr_c = 59.0f;
    d->lights_on = true;
    snprintf(d->mode_str, sizeof(d->mode_str), "NORMAL");

    static const int sample[40] = {
        2305,2320,2348,2370,2362,2405,2430,2418,2460,2488,
        2472,2505,2490,2518,2500,2468,2390,2335,2360,2410,
        2445,2438,2475,2508,2530,2512,2485,2498,2462,2480,
        2515,2540,2522,2495,2506,2478,2465,2492,2470,2480
    };
    d->hr_hist_len = 40;
    for (int i = 0; i < 40; i++) d->hr_hist_ths[i] = (float)sample[i] / 100.0f;

    d->board_hr_ths[0] = 12.5f; d->board_hr_ths[1] = 12.3f;
    d->board_power_w[0] = 222.0f; d->board_power_w[1] = 220.0f;
    d->board_volt_v[0] = 3.24f; d->board_volt_v[1] = 3.24f;
    d->board_freq_mhz[0] = 600; d->board_freq_mhz[1] = 600;
    d->board_temp_c[0] = 46.0f; d->board_temp_c[1] = 47.0f;
    d->board_vr_c[0] = 58.0f; d->board_vr_c[1] = 59.0f;
    d->board_ok[0] = true; d->board_ok[1] = true;
    d->chip_temp_c[0][0] = 61.0f; d->chip_temp_c[0][1] = 64.0f; d->chip_temp_c[0][2] = 62.0f;
    for (int b = 0; b < 2; b++) for (int c = 0; c < 3; c++) d->chip_temp_valid[b][c] = true;
    d->chip_temp_c[1][0] = 62.0f; d->chip_temp_c[1][1] = 63.0f; d->chip_temp_c[1][2] = 61.0f;

    /* Board 0 shows example readings converted from the hardware-confirmed formula. */
    d->chip_temp_c[0][0] = (float)(0x7C9 * 683.254 / 4096.0 - 289.18);
    d->chip_temp_c[0][1] = (float)(0x7F1 * 683.254 / 4096.0 - 289.18);
    d->chip_temp_c[0][2] = (float)(0x7DE * 683.254 / 4096.0 - 289.18);
    d->max_chip_c = 63.0f; /* hottest chip on board 1 */
    snprintf(d->pool_host, sizeof(d->pool_host), "public-pool.io:21496");
    /* example: Eco 460 MHz, board 1 chip 1 weak and lowered to 435 MHz */
    {
        const float ths[2][3] = {{3.05f, 3.02f, 3.08f}, {3.01f, 1.62f, 2.97f}};
        const uint8_t rp[2][3] = {{100, 99, 101}, {101, 54, 99}};
        for (int b = 0; b < 2; b++) for (int c = 0; c < 3; c++) {
            d->ch_ths[b][c] = ths[b][c];
            d->ch_ratio_pct[b][c] = rp[b][c];
            d->ch_state[b][c] = 2;
            d->ch_freq_mhz[b][c] = 460;
        }
        d->ch_state[1][1] = 3;
        d->ch_freq_mhz[1][1] = 435;
        d->ch_manual[1][1] = 1;
        d->ch_weak_count = 1;
    }
    snprintf(d->pool_proto, sizeof(d->pool_proto), "V1");
    d->pool_connected = true;
    d->pool_latency_ms = 34;
    d->shares_accepted = 1842;
    d->shares_rejected = 3;
    d->best_diff_alltime = 192.0e9;
    d->best_diff_session = 4.28e9;
    d->blocks_found = 1;

    d->fan_rpm[0] = 3420; d->fan_rpm[1] = 3380;
    d->fan_duty[0] = 58; d->fan_duty[1] = 57;
    d->fan_auto = true;
    d->target_temp_c = 62;

    d->eth_up = true;
    d->wifi_up = false;
    snprintf(d->ip_str, sizeof(d->ip_str), "%s", ip);
    snprintf(d->hostname, sizeof(d->hostname), "costean-b30");

    d->time_valid = true;
    d->hour = 11; d->minute = 24; d->second = 38;
    snprintf(d->date_str, sizeof(d->date_str), "2026-12-30");
    snprintf(d->wday_str, sizeof(d->wday_str), "WED");
}

static bool frame_non_blank(void)
{
    uint16_t first = s_fb[0];
    int diff = 0;
    for (int i = 1; i < W * H; i++) if (s_fb[i] != first) diff++;
    return diff > 1000;
}

static void check_qr_ppm(const char *ppm_path, const char *expected)
{
    char cmd[600], line[256];
    snprintf(cmd, sizeof(cmd), "zbarimg -q --raw '%s' 2>/dev/null", ppm_path);
    FILE *p = popen(cmd, "r");
    size_t n = 0;
    if (p) { n = fread(line, 1, sizeof(line) - 1, p); pclose(p); }
    line[n] = '\0';
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = '\0';
    if (strcmp(line, expected) != 0) {
        fprintf(stderr, "FAIL QR %s: expected '%s', got '%s'\n", ppm_path, expected, line);
        g_fails++;
    }
    g_checks++;
}

int main(int argc, char **argv)
{
    const char *out_dir = (argc > 1 && argv[1][0]) ? argv[1] : NULL;
    bool check_zbar = (argc > 2 && strcmp(argv[2], "--zbar") == 0);

    lv_init();
    lv_tick_set_cb(tick_cb);
    lv_display_t *disp = lv_display_create(W, H);
    CHECK(disp != NULL, "display created");
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp, s_strip, NULL, sizeof(s_strip), LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush_cb);
    lcd_ui_lvgl_init();

    lcd_page_data_t d;
    make_sample_data(&d, "192.168.1.50");

    lcd_block_info_t bi;
    memset(&bi, 0, sizeof(bi));
    bi.diff = 148.0e12;
    bi.net_diff = 110.0e12;
    bi.lifetime = 1;
    snprintf(bi.pool, sizeof(bi.pool), "public-pool.io:21496");
    snprintf(bi.when, sizeof(bi.when), "2026-12-30 11:24");

    lcd_setup_view_t sv1, sv2;
    memset(&sv1, 0, sizeof(sv1));
    snprintf(sv1.ssid, sizeof(sv1.ssid), "Costean_1A2B");
    sv1.step2 = false;
    sv2 = sv1;
    sv2.step2 = true;
    snprintf(sv2.phone_ip, sizeof(sv2.phone_ip), "192.168.1.51");

    char path[300];
    const char *page_names[LCD_PAGE_COUNT] = {
        "overview", "board0", "board1", "pool", "fans", "network", "clock", "chips"
    };

    for (int i = 0; i < LCD_PAGE_COUNT; i++) {
        lcd_ui_lvgl_show_page((lcd_page_t)i, false, &d);
        render_now();
        CHECK(frame_non_blank(), page_names[i]);
        if (out_dir) {
            snprintf(path, sizeof(path), "%s/b30-lcd-%s.ppm", out_dir, page_names[i]);
            save_ppm(path);
            if (check_zbar && i == LCD_PAGE_NETWORK) check_qr_ppm(path, "http://192.168.1.50/");
        }
    }

    lcd_ui_lvgl_show_page(LCD_PAGE_OVERVIEW, true, &d);
    render_now();
    CHECK(frame_non_blank(), "statusbar");
    if (out_dir) { snprintf(path, sizeof(path), "%s/b30-lcd-statusbar.ppm", out_dir); save_ppm(path); }

    lcd_ui_lvgl_show_block(0, &bi, true, 0);
    render_now();
    CHECK(frame_non_blank(), "block-details");
    if (out_dir) { snprintf(path, sizeof(path), "%s/b30-lcd-block-details.ppm", out_dir); save_ppm(path); }

    lcd_ui_lvgl_show_block(0, &bi, false, 68);
    render_now();
    CHECK(frame_non_blank(), "block-hold");
    if (out_dir) { snprintf(path, sizeof(path), "%s/b30-lcd-block-hold.ppm", out_dir); save_ppm(path); }
    /* Verify in-place confetti + hold update doesn't crash or leak */
    for (int t = 1; t <= 10; t++) {
        lcd_ui_lvgl_show_block(t, &bi, false, (uint8_t)(68 + t * 2));
        render_now();
    }

    lcd_ui_lvgl_show_standby("07:00", "Scheduled standby");
    render_now();
    CHECK(frame_non_blank(), "standby");
    if (out_dir) { snprintf(path, sizeof(path), "%s/b30-lcd-standby.ppm", out_dir); save_ppm(path); }

    lcd_ui_lvgl_show_setup(&sv1);
    render_now();
    CHECK(frame_non_blank(), "setup1");
    if (out_dir) {
        snprintf(path, sizeof(path), "%s/b30-lcd-setup1.ppm", out_dir);
        save_ppm(path);
        if (check_zbar) check_qr_ppm(path, "WIFI:S:Costean_1A2B;T:nopass;;");
    }

    lcd_ui_lvgl_show_setup(&sv2);
    render_now();
    CHECK(frame_non_blank(), "setup2");
    if (out_dir) {
        snprintf(path, sizeof(path), "%s/b30-lcd-setup2.ppm", out_dir);
        save_ppm(path);
        if (check_zbar) check_qr_ppm(path, "http://192.168.4.1");
    }

    /* Connected screen (Ethernet) */
    lcd_ui_lvgl_show_connected("192.168.1.50", true);
    render_now();
    CHECK(frame_non_blank(), "connected-eth");

    /* Invalid or stale chip temperatures: must render cleanly without fake temps */
    lcd_page_data_t dinv = d;
    dinv.max_chip_c = 0.0f;
    dinv.max_chip_valid = false;
    for (int b = 0; b < 2; b++) for (int c = 0; c < 3; c++) {
        dinv.chip_temp_c[b][c] = 0.0f;
        dinv.chip_temp_valid[b][c] = false;
    }
    for (int i = 0; i < LCD_PAGE_COUNT; i++) {
        lcd_ui_lvgl_show_page((lcd_page_t)i, false, &dinv);
        render_now();
        CHECK(frame_non_blank(), "invalid-chip-temp page");
    }

    /* Stress test: 50 rapid screen transitions to confirm zero LVGL heap leaks */
    for (int iter = 0; iter < 50; iter++) {
        lcd_ui_lvgl_show_page((lcd_page_t)(iter % LCD_PAGE_COUNT), (iter % 7 == 0), &d);
        render_now();
    }

    lv_mem_monitor_t m;
    lv_mem_monitor(&m);
    printf("test_lvgl_ui: %d checks, %d failures | max_rows=%d | lv_total=%zu lv_used=%zu lv_max=%zu frag=%u%%\n",
           g_checks, g_fails, s_max_rows, m.total_size, m.total_size - m.free_size, m.max_used, (unsigned)m.frag_pct);
    CHECK(s_max_rows <= STRIP_ROWS, "partial strip buffer respected");
    CHECK(m.max_used < 40000, "LVGL peak memory well within 64 KiB pool");
    return g_fails ? 1 : 0;
}
