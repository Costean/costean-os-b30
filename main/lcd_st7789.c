/* Costean OS B30: ST7789 240x240 SPI LCD driver + LVGL v9 partial-buffer display task.
 * Uses a single 240x24 RGB565 DMA buffer in internal RAM (11,520 B; B30 has no PSRAM). */
#include "lcd_st7789.h"
#include "lcd_ui_lvgl.h"
#include "board_b30.h"
#include "driver/spi_master.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "lvgl.h"
#include <string.h>
#include <stdlib.h>

static const char *TAG = "lcd_st7789";

#define LCD_LVGL_STRIP_ROWS 24
#define LCD_LVGL_BUF_BYTES  (B30_LCD_WIDTH * LCD_LVGL_STRIP_ROWS * sizeof(uint16_t))
#define LCD_LVGL_TASK_STACK 6144
#define LCD_LVGL_TASK_PRIO  3   /* Below mining/UART/stratum tasks so hashing is never starved */

static esp_lcd_panel_handle_t s_panel = NULL;
static esp_lcd_panel_io_handle_t s_lcd_io = NULL;
static bool s_ready = false;
static bool s_lvgl_ready = false;
static bool s_block_woke = false;
static bool s_standby_dimmed = false;
static bool s_setup_lit = false;
static bool s_touch_dimmed = false;
static uint16_t s_rot_deg = 270;

static uint8_t *s_strip_buf = NULL;
static lv_display_t *s_disp = NULL;
static SemaphoreHandle_t s_lvgl_mu = NULL;
static TaskHandle_t s_lvgl_task = NULL;

static uint32_t lvgl_tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000LL);
}

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    if (s_panel && s_lcd_io) {
        int32_t w = area->x2 - area->x1 + 1;
        int32_t h = area->y2 - area->y1 + 1;
        lv_draw_sw_rgb565_swap(px_map, (uint32_t)(w * h));
        esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px_map);
        /* Wait for SPI DMA transfer to finish before LVGL reuses the single partial buffer. */
        esp_lcd_panel_io_tx_param(s_lcd_io, 0x00, NULL, 0);
    }
    lv_display_flush_ready(disp);
}

static void lvgl_task(void *arg)
{
    (void)arg;
    while (1) {
        uint32_t wait_ms = 50;
        if (s_lvgl_mu && xSemaphoreTake(s_lvgl_mu, pdMS_TO_TICKS(100)) == pdTRUE) {
            uint32_t next_ms = lv_timer_handler();
            if (next_ms < 20) wait_ms = 20;
            else if (next_ms > 100) wait_ms = 100;
            else wait_ms = next_ms;
            xSemaphoreGive(s_lvgl_mu);
        }
        /* Wake immediately when a caller updates the UI, or after wait_ms. */
        (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
    }
}

static bool lvgl_lock(void)
{
    return s_ready && s_lvgl_ready && s_lvgl_mu &&
           xSemaphoreTake(s_lvgl_mu, pdMS_TO_TICKS(200)) == pdTRUE;
}

static void lvgl_unlock_and_wake(void)
{
    if (s_lvgl_mu) xSemaphoreGive(s_lvgl_mu);
    if (s_lvgl_task) xTaskNotifyGive(s_lvgl_task);
}

void lcd_st7789_invalidate_cache(void)
{
    if (!lvgl_lock()) return;
    lcd_ui_lvgl_invalidate();
    lv_obj_invalidate(lv_screen_active());
    lvgl_unlock_and_wake();
}

void lcd_st7789_set_rotation(uint16_t deg)
{
    if (!s_ready || !s_panel) return;
    if (deg != 0 && deg != 90 && deg != 180 && deg != 270) deg = 270;
    if (deg == s_rot_deg) return;

    bool locked = lvgl_lock();
    s_rot_deg = deg;
    esp_lcd_panel_io_tx_param(s_lcd_io, 0x00, NULL, 0);
    switch (deg) {
        case 0:
            esp_lcd_panel_swap_xy(s_panel, false);
            esp_lcd_panel_mirror(s_panel, false, false);
            esp_lcd_panel_set_gap(s_panel, 0, 0);
            break;
        case 90:
            esp_lcd_panel_swap_xy(s_panel, true);
            esp_lcd_panel_mirror(s_panel, true, false);
            esp_lcd_panel_set_gap(s_panel, 0, 0);
            break;
        case 180:
            esp_lcd_panel_swap_xy(s_panel, false);
            esp_lcd_panel_mirror(s_panel, true, true);
            esp_lcd_panel_set_gap(s_panel, 0, 80);
            break;
        case 270:
        default:
            esp_lcd_panel_swap_xy(s_panel, true);
            esp_lcd_panel_mirror(s_panel, false, true);
            esp_lcd_panel_set_gap(s_panel, 0, 0);
            break;
    }
    if (locked) {
        lv_obj_invalidate(lv_screen_active());
        lvgl_unlock_and_wake();
    }
}

uint16_t lcd_st7789_get_rotation(void)
{
    return s_rot_deg;
}

esp_err_t lcd_st7789_init(uint8_t brightness_pct)
{
    ledc_timer_config_t tcfg = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = 5000,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&tcfg);
    ledc_channel_config_t ccfg = {
        .gpio_num = B30_LCD_BL_GPIO,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0,
        .timer_sel = LEDC_TIMER_0,
        .duty = 0,
        .hpoint = 0,
    };
    ledc_channel_config(&ccfg);
    lcd_st7789_set_brightness(brightness_pct);

    spi_bus_config_t buscfg = {
        .mosi_io_num = B30_LCD_MOSI_GPIO,
        .miso_io_num = -1,
        .sclk_io_num = B30_LCD_SCLK_GPIO,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_LVGL_BUF_BYTES,
    };
    esp_err_t err = spi_bus_initialize(B30_LCD_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;

    esp_lcd_panel_io_handle_t io = NULL;
    esp_lcd_panel_io_spi_config_t io_cfg = {
        .dc_gpio_num = B30_LCD_DC_GPIO,
        .cs_gpio_num = B30_LCD_CS_GPIO,
        .pclk_hz = B30_LCD_SPI_CLOCK_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
    };
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)B30_LCD_SPI_HOST, &io_cfg, &io);
    if (err != ESP_OK) return err;

    esp_lcd_panel_dev_config_t pcfg = {
        .reset_gpio_num = B30_LCD_RST_GPIO,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    s_lcd_io = io;
    err = esp_lcd_new_panel_st7789(io, &pcfg, &s_panel);
    if (err != ESP_OK) return err;

    esp_lcd_panel_reset(s_panel);
    esp_lcd_panel_init(s_panel);
    esp_lcd_panel_invert_color(s_panel, true);
    /* Rotation 270 deg matching stock orientation */
    esp_lcd_panel_swap_xy(s_panel, true);
    esp_lcd_panel_mirror(s_panel, false, true);
    esp_lcd_panel_disp_on_off(s_panel, true);

    s_rot_deg = 270;
    s_ready = true;

    /* Initialize LVGL v9 with a single 240x24 partial DMA buffer; log and continue if it fails. */
    s_strip_buf = heap_caps_malloc(LCD_LVGL_BUF_BYTES, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_lvgl_mu = xSemaphoreCreateMutex();
    if (!s_strip_buf || !s_lvgl_mu) {
        ESP_LOGE(TAG, "LVGL init failed (DMA buffer or mutex alloc); continuing headless");
        s_lvgl_ready = false;
        return ESP_OK;
    }

    lv_init();
    lv_tick_set_cb(lvgl_tick_ms);
    s_disp = lv_display_create(B30_LCD_WIDTH, B30_LCD_HEIGHT);
    if (!s_disp) {
        ESP_LOGE(TAG, "LVGL display creation failed; continuing headless");
        s_lvgl_ready = false;
        return ESP_OK;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(s_disp, s_strip_buf, NULL, LCD_LVGL_BUF_BYTES, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, lvgl_flush_cb);
    lcd_ui_lvgl_init();

    if (xTaskCreate(lvgl_task, "lcd_lvgl", LCD_LVGL_TASK_STACK, NULL, LCD_LVGL_TASK_PRIO, &s_lvgl_task) != pdPASS) {
        ESP_LOGE(TAG, "LVGL task creation failed; continuing headless");
        s_lvgl_ready = false;
        return ESP_OK;
    }

    s_lvgl_ready = true;
    ESP_LOGI(TAG, "1.54 in ST7789 LVGL v9 LCD initialized (strip=%u B, free_heap=%lu B)",
             (unsigned)LCD_LVGL_BUF_BYTES, (unsigned long)esp_get_free_heap_size());
    return ESP_OK;
}

void lcd_st7789_set_brightness(uint8_t brightness_pct)
{
    if (brightness_pct > 100) brightness_pct = 100;
    uint32_t duty = ((uint32_t)brightness_pct * 1023U) / 100U;
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, duty);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}

void lcd_st7789_set_dimmed(bool dimmed, uint8_t normal_pct)
{
    if (!s_ready) return;
    if (dimmed == s_touch_dimmed) return;
    s_touch_dimmed = dimmed;
    if (s_block_woke || s_setup_lit || s_standby_dimmed) return;
    if (dimmed) {
        uint8_t d = normal_pct > 8 ? 8 : 0;
        lcd_st7789_set_brightness(d);
    } else {
        lcd_st7789_set_brightness(normal_pct);
    }
}

void lcd_st7789_draw_page(lcd_page_t page, bool status_bar_open, const lcd_page_data_t *data, bool force_full)
{
    if (!data || !lvgl_lock()) return;
    if (force_full) lcd_ui_lvgl_invalidate();
    lcd_ui_lvgl_show_page(page, status_bar_open, data);
    lvgl_unlock_and_wake();
}

void lcd_st7789_draw_status(const lcd_status_t *st)
{
    if (!st) return;
    lcd_page_data_t d;
    memset(&d, 0, sizeof(d));
    d.total_hashrate_ths = st->hashrate_ths;
    d.total_power_w = st->power_w;
    d.efficiency_jth = st->hashrate_ths > 0.05f ? (st->power_w / st->hashrate_ths) : 0.0f;
    d.max_chip_c = st->max_chip_c;
    d.max_chip_valid = st->max_chip_c > 1.0f;
    d.max_vr_c = st->max_vr_c;
    d.fan_rpm[0] = st->fan0_rpm;
    d.fan_rpm[1] = st->fan1_rpm;
    d.shares_accepted = st->shares_accepted;
    d.blocks_found = st->blocks_found;
    d.fault_active = st->fault_active;
    if (st->ip_str) snprintf(d.ip_str, sizeof(d.ip_str), "%s", st->ip_str);
    if (st->mode_str) snprintf(d.mode_str, sizeof(d.mode_str), "%s", st->mode_str);
    lcd_st7789_draw_page(LCD_PAGE_OVERVIEW, false, &d, false);
}

void lcd_st7789_draw_block_v2(int tick, const void *info, bool show_details, uint8_t hold_pct)
{
    if (!info || !lvgl_lock()) return;
    lcd_ui_lvgl_show_block(tick, (const lcd_block_info_t *)info, show_details, hold_pct);
    lvgl_unlock_and_wake();
}

void lcd_st7789_draw_block(int tick, const void *info)
{
    lcd_st7789_draw_block_v2(tick, info, false, 0);
}

void lcd_st7789_wake_for_block(uint8_t restore_pct)
{
    if (!s_ready) return;
    s_block_woke = true;
    uint8_t pct = restore_pct < 75 ? 100 : restore_pct;
    lcd_st7789_set_brightness(pct);
}

void lcd_st7789_restore_brightness(uint8_t pct)
{
    if (!s_ready || !s_block_woke) return;
    s_block_woke = false;
    lcd_st7789_set_brightness(s_touch_dimmed ? (pct > 8 ? 8 : 0) : pct);
    lcd_st7789_invalidate_cache();
}

void lcd_st7789_draw_safe_start(const char *reason, const char *ip, uint8_t hold_pct, bool starting)
{
    if (!s_ready) return;
    if (!lvgl_lock()) return;
    lcd_ui_lvgl_show_safe_start(reason, ip, hold_pct, starting);
    lvgl_unlock_and_wake();
}

void lcd_st7789_draw_standby(const char *until, const char *reason, uint8_t normal_pct)
{
    if (!s_ready) return;
    if (!s_standby_dimmed) {
        s_standby_dimmed = true;
        uint8_t dim = normal_pct > 15 ? 15 : normal_pct;
        lcd_st7789_set_brightness(dim);
    }
    if (!lvgl_lock()) return;
    lcd_ui_lvgl_show_standby(until, reason);
    lvgl_unlock_and_wake();
}

void lcd_st7789_leave_standby(uint8_t normal_pct)
{
    if (!s_ready || !s_standby_dimmed) return;
    s_standby_dimmed = false;
    lcd_st7789_set_brightness(s_touch_dimmed ? (normal_pct > 8 ? 8 : 0) : normal_pct);
    lcd_st7789_invalidate_cache();
}

void lcd_st7789_draw_setup(const lcd_setup_view_t *v, uint8_t normal_pct)
{
    if (!s_ready || !v) return;
    if (!s_setup_lit) {
        s_setup_lit = true;
        lcd_st7789_set_brightness(normal_pct < 75 ? 90 : normal_pct);
    }
    if (!lvgl_lock()) return;
    lcd_ui_lvgl_show_setup(v);
    lvgl_unlock_and_wake();
}

void lcd_st7789_draw_connected(const char *ip, bool ethernet, uint8_t normal_pct)
{
    if (!s_ready) return;
    if (!s_setup_lit) {
        s_setup_lit = true;
        lcd_st7789_set_brightness(normal_pct < 75 ? 90 : normal_pct);
    }
    if (!lvgl_lock()) return;
    lcd_ui_lvgl_show_connected(ip, ethernet);
    lvgl_unlock_and_wake();
}

void lcd_st7789_leave_setup(uint8_t normal_pct)
{
    if (!s_ready || !s_setup_lit) return;
    s_setup_lit = false;
    lcd_st7789_set_brightness(s_touch_dimmed ? (normal_pct > 8 ? 8 : 0) : normal_pct);
    lcd_st7789_invalidate_cache();
}
