/* Costean OS B30: ARGB LED strip manager using espressif/led_strip RMT backend. */
#pragma once
#include "led_core.h"
#include "esp_err.h"
#include <stdbool.h>

esp_err_t led_strip_mgr_init(const b30_led_cfg_t *initial_cfg);
bool led_strip_mgr_present(void);
void led_strip_mgr_update_cfg(const b30_led_cfg_t *cfg);
void led_strip_mgr_update_status(const b30_led_status_t *st);
void led_strip_mgr_get_status(b30_led_status_t *out);
