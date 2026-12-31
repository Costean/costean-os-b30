/* Costean OS B30: Optional CST816 capacitive touch driver on I2C1 (polled). */
#pragma once
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool pressed;
    int16_t x;
    int16_t y;
} cst816_sample_t;

/* Initialize I2C1, pulse RST (GPIO 12), and probe CST816 at 0x15.
 * Returns ESP_OK if present, or an error if absent (caller should keep running). */
esp_err_t cst816_touch_init(void);

/* True if CST816 responded during init and is active. */
bool cst816_touch_present(void);

/* Poll one sample from CST816 (safe to call at 30-50 Hz). */
bool cst816_touch_read(cst816_sample_t *out);
