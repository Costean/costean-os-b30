/* Costean OS B30: Live data model for the 240x240 LVGL graphical touch LCD pages. */
#pragma once
#include "touch_ui_core.h"
#include "lcd_block.h"
#include <stdbool.h>
#include <stdint.h>

#define LCD_PAGES_W           240
#define LCD_PAGES_H           240
#define LCD_SPARK_POINTS      40

typedef struct {
    /* Overview */
    float total_hashrate_ths;
    float target_hashrate_ths;
    float total_power_w;
    float efficiency_jth;
    float max_chip_c;
    bool max_chip_valid;
    float max_board_c;
    float max_vr_c;
    bool fault_active;
    bool standby_active;
    bool lights_on;
    char mode_str[12];
    char fault_str[24];
    float hr_hist_ths[LCD_SPARK_POINTS];
    uint8_t hr_hist_len;

    /* Per-board (2 boards, 3 chips each) */
    float board_hr_ths[2];
    float board_power_w[2];
    float board_volt_v[2];
    uint16_t board_freq_mhz[2];
    float board_temp_c[2];
    float board_vr_c[2];
    float chip_temp_c[2][3];
    bool chip_temp_valid[2][3];
    bool board_ok[2];

    /* Pool */
    char pool_host[64];
    char pool_proto[8];     /* "V1", "TLS", "V2" */
    bool pool_connected;
    int32_t pool_latency_ms; /* < 0 if unknown/offline */
    uint32_t shares_accepted;
    uint32_t shares_rejected;
    double best_diff_session;
    double best_diff_alltime;
    uint32_t blocks_found;

    /* Fans */
    uint16_t fan_rpm[2];
    uint8_t fan_duty[2];
    bool fan_auto;
    uint8_t target_temp_c;

    /* Network */
    bool eth_up;
    bool wifi_up;
    int8_t wifi_rssi;
    char ip_str[20];
    char hostname[32];

    /* Clock */
    bool time_valid;
    uint8_t hour;
    uint8_t minute;
    uint8_t second;
    char date_str[16];      /* "2026-12-30" */
    char wday_str[8];       /* "WED" */

    /* Chip health page */
    float ch_ths[2][3];
    uint8_t ch_ratio_pct[2][3];   /* normalized hashrate vs the board's other chips */
    uint8_t ch_state[2][3];       /* chip_hs_state_t */
    uint8_t ch_manual[2][3];      /* chip frequency differs from the mode frequency */
    uint16_t ch_freq_mhz[2][3];
    uint8_t ch_weak_count;
} lcd_page_data_t;
