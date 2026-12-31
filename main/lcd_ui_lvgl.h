/* Costean OS B30: Graphical 240x240 LVGL v9 UI screens driven by live telemetry.
 * Pure LVGL module (no hardware headers): compiles identically on ESP32-S3 and Linux host. */
#pragma once
#include "lcd_pages.h"
#include "lcd_block.h"
#include "lcd_setup.h"
#include <stdbool.h>
#include <stdint.h>

/* Initialize internal UI state (call after lv_init() and display creation). */
void lcd_ui_lvgl_init(void);

/* Render one of the 7 main pages, with optional swipe-down status bar overlay. */
void lcd_ui_lvgl_show_page(lcd_page_t page, bool status_bar_open, const lcd_page_data_t *d);

/* Render Block Found celebration (hold ring + confetti) or details view.
 * When staying on the hold screen, updates confetti & hold ring in-place with zero reallocs. */
void lcd_ui_lvgl_show_block(int tick, const lcd_block_info_t *info, bool show_details, uint8_t hold_pct);

/* Render dim standby screen. */
void lcd_ui_lvgl_show_safe_start(const char *reason, const char *ip, uint8_t hold_pct, bool starting);
void lcd_ui_lvgl_show_standby(const char *until, const char *reason);

/* Render Wi-Fi setup screen (step 1: join AP QR; step 2: open setup page QR + phone IP). */
void lcd_ui_lvgl_show_setup(const lcd_setup_view_t *v);

/* Render post-setup / Ethernet-boot Connected screen with dashboard QR. */
void lcd_ui_lvgl_show_connected(const char *ip, bool ethernet);

/* Reset cached screen kind so the next show_* call rebuilds unconditionally. */
void lcd_ui_lvgl_invalidate(void);
