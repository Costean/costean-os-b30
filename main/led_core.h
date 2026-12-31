/* Costean OS B30: ARGB LED strip effect math, status mode & current cap. */
#pragma once
#include <stdbool.h>
#include <stdint.h>

#define B30_LED_CHANNELS          1
#define B30_LED_MAX_BRIGHTNESS    65  /* Hardware current-limit ceiling (% of full scale) */
#define B30_LED_POWER_BUDGET_SUM  (34U * 180U) /* Total R+G+B sum cap across 34 LEDs (~650 mA max) */

typedef enum {
    LED_FX_OFF       = 0,
    LED_FX_SOLID     = 1,
    LED_FX_BREATHING = 2,
    LED_FX_RAINBOW   = 3,
    LED_FX_STATUS    = 4,
} b30_led_effect_t;

typedef struct {
    bool enabled;
    uint8_t effect;     /* b30_led_effect_t */
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t brightness; /* 0..100 user scale (mapped within B30_LED_MAX_BRIGHTNESS) */
} b30_led_ch_cfg_t;

typedef struct {
    b30_led_ch_cfg_t ch[B30_LED_CHANNELS];
    bool off_in_standby;
    bool quiet_enabled;
    uint16_t quiet_start_min; /* 0..1439 (minutes since local midnight) */
    uint16_t quiet_end_min;   /* 0..1439 */
} b30_led_cfg_t;

typedef struct {
    bool hashing;
    bool standby;
    bool fault;
    bool overheat;
    bool pool_connected;
    bool block_found;
    bool time_valid;
    uint16_t local_min; /* 0..1439 when time_valid is true */
} b30_led_status_t;

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} b30_rgb_t;

void led_core_defaults(b30_led_cfg_t *cfg);
void led_core_clamp(b30_led_cfg_t *cfg);

const char *led_core_effect_name(uint8_t fx);
uint8_t led_core_effect_from_str(const char *s);

/* True if local_min falls within [start_min, end_min) (handles midnight wrap). */
bool led_core_in_quiet_hours(uint16_t local_min, uint16_t start_min, uint16_t end_min);

/* Effective scaled brightness 0..255 after applying the hardware ceiling. */
uint8_t led_core_effective_scale(uint8_t user_pct);

/* Render one frame of count LEDs for channel ch_idx at time now_ms.
 * Applies standby/quiet-hours suppression, Block Found celebration, and total-current cap. */
void led_core_render(const b30_led_cfg_t *cfg, int ch_idx, const b30_led_status_t *st,
                     uint32_t now_ms, b30_rgb_t *out, int count);

/* Returns a short human-readable state label ("Hashing", "Standby (off)", "Quiet hours",
 * "Block Found!", "Fault", "Pool offline", "Off", etc.). */
const char *led_core_live_state(const b30_led_cfg_t *cfg, int ch_idx, const b30_led_status_t *st);
