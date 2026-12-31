#pragma once
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>
#include "lcd_setup.h"
#include "lcd_pages.h"

typedef struct {
    float hashrate_ths;
    float power_w;
    float max_chip_c;
    float max_vr_c;
    uint16_t fan0_rpm;
    uint16_t fan1_rpm;
    uint32_t shares_accepted;
    uint32_t blocks_found;
    bool fault_active;
    const char *ip_str;
    const char *mode_str;
} lcd_status_t;

esp_err_t lcd_st7789_init(uint8_t brightness_pct);
void lcd_st7789_set_brightness(uint8_t brightness_pct);
void lcd_st7789_set_rotation(uint16_t deg);
uint16_t lcd_st7789_get_rotation(void);
void lcd_st7789_draw_status(const lcd_status_t *st);
void lcd_st7789_draw_block(int tick, const void *info);
void lcd_st7789_draw_block_v2(int tick, const void *info, bool show_details, uint8_t hold_pct);
void lcd_st7789_wake_for_block(uint8_t restore_pct);
void lcd_st7789_restore_brightness(uint8_t pct);
/* safe start and standby screens */
void lcd_st7789_draw_safe_start(const char *reason, const char *ip, uint8_t hold_pct, bool starting);
void lcd_st7789_draw_standby(const char *until, const char *reason, uint8_t normal_pct);
void lcd_st7789_leave_standby(uint8_t normal_pct);
/* Wi-Fi setup screens */
void lcd_st7789_draw_setup(const lcd_setup_view_t *v, uint8_t normal_pct);
void lcd_st7789_draw_connected(const char *ip, bool ethernet, uint8_t normal_pct);
void lcd_st7789_leave_setup(uint8_t normal_pct);
/* touch pages & partial redraw */
void lcd_st7789_draw_page(lcd_page_t page, bool status_bar_open, const lcd_page_data_t *data, bool force_full);
void lcd_st7789_set_dimmed(bool dimmed, uint8_t normal_pct);
void lcd_st7789_invalidate_cache(void);
