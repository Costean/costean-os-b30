/* Costean OS B30: Touch gesture recogniser, LCD page state & auto-rotate hysteresis. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define LCD_UI_W 240
#define LCD_UI_H 240

typedef enum {
    LCD_PAGE_OVERVIEW = 0,
    LCD_PAGE_BOARD0   = 1,
    LCD_PAGE_BOARD1   = 2,
    LCD_PAGE_POOL     = 3,
    LCD_PAGE_FANS     = 4,
    LCD_PAGE_NETWORK  = 5,
    LCD_PAGE_CLOCK    = 6,
    LCD_PAGE_CHIPS    = 7, /* per-chip health */
    LCD_PAGE_COUNT    = 8
} lcd_page_t;

typedef enum {
    LCD_ROT_AUTO = 0,
    LCD_ROT_0    = 1,
    LCD_ROT_90   = 2,
    LCD_ROT_180  = 3,
    LCD_ROT_270  = 4
} lcd_rot_mode_t;

typedef enum {
    TOUCH_ACT_NONE            = 0,
    TOUCH_ACT_WOKE            = 1,
    TOUCH_ACT_PAGE_CHANGED    = 2,
    TOUCH_ACT_STATUS_BAR      = 3,
    TOUCH_ACT_TOGGLE_LIGHTS   = 4,
    TOUCH_ACT_BLOCK_DETAILS   = 5,
    TOUCH_ACT_BLOCK_DISMISS   = 6,
    TOUCH_ACT_HOLD_UPDATE     = 7,
} touch_action_t;

/* Status bar lights button hit-box (within status bar y = 0..108) */
#define TOUCH_SBAR_HEIGHT     150
#define TOUCH_LIGHT_BTN_X0    128
#define TOUCH_LIGHT_BTN_Y0    80
#define TOUCH_LIGHT_BTN_X1    230
#define TOUCH_LIGHT_BTN_Y1    131

#define TOUCH_BLOCK_HOLD_MS   2000U
#define TOUCH_SWIPE_THRESH_PX 36
#define TOUCH_TAP_MAX_MOVE_PX 24
#define TOUCH_TAP_MAX_MS      450U
#define TOUCH_HOLD_MAX_MOVE   28

typedef struct {
    bool touching;
    bool hold_fired;
    int16_t start_x;
    int16_t start_y;
    int16_t last_x;
    int16_t last_y;
    uint32_t down_ms;
    uint32_t last_activity_ms;

    lcd_page_t page;
    bool status_bar_open;
    bool dimmed;

    /* Block Found touch state */
    bool block_details;
    uint8_t block_hold_pct; /* 0..100 while holding on Block Found screen */
} touch_ui_state_t;

/* Auto-rotate hysteresis state for SC7A20 accelerometer */
typedef struct {
    uint16_t current_deg;   /* 0, 90, 180, 270 */
    uint16_t candidate_deg;
    uint8_t candidate_cnt;
} accel_rot_state_t;

/* Initialize UI state (default Overview page, awake). */
void touch_ui_init(touch_ui_state_t *st, uint32_t now_ms);

/* Map raw CST816 touch coordinates (0..239) into logical screen coordinates for rot_deg (0/90/180/270). */
void touch_ui_map_coords(int16_t raw_x, int16_t raw_y, uint16_t rot_deg, int16_t *out_x, int16_t *out_y);

/* Feed one polled touch sample (pressed, logical x/y, now_ms).
 * block_active: true when Block Found celebration is displayed.
 * setup_active: true when the Wi-Fi setup or Ethernet Connected QR is displayed.
 * standby_active: true when standby screen is displayed.
 */
touch_action_t touch_ui_process(touch_ui_state_t *st, bool pressed, int16_t x, int16_t y,
                                uint32_t now_ms, bool block_active, bool setup_active,
                                bool standby_active);

/* Periodic tick for dim timeout (dim_timeout_s == 0 disables auto-dim).
 * Returns true if dimmed state changed. */
bool touch_ui_tick(touch_ui_state_t *st, uint32_t now_ms, uint16_t dim_timeout_s,
                   bool block_active, bool setup_active, bool standby_active);

/* Reset Block Found touch state when leaving Block Found screen. */
void touch_ui_reset_block(touch_ui_state_t *st);

/* Auto-rotate helpers */
void accel_rot_init(accel_rot_state_t *ar, uint16_t initial_deg);

/* Feed SC7A20 acceleration in milli-g (ax, ay, az).
 * Returns true if current_deg changed. */
bool accel_rot_update(accel_rot_state_t *ar, int16_t ax_mg, int16_t ay_mg, int16_t az_mg);

/* Resolve effective rotation in degrees given mode (LCD_ROT_*) and auto state. */
uint16_t accel_rot_effective_deg(uint8_t rot_mode, const accel_rot_state_t *ar);
