#pragma once
#include "board_b30.h"
#include "driver/i2c_master.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool present;
    bool enabled;
    float vin_v;
    float vout_v;
    float iout_a;
    float power_w;
    float temp_c;
    uint16_t status_word;
    uint16_t set_mv;
} tps546_telemetry_t;

esp_err_t tps546_b30_init(i2c_master_bus_handle_t bus);
bool tps546_b30_is_present(int chain);
esp_err_t tps546_b30_set_enabled(int chain, bool enable);
esp_err_t tps546_b30_shutdown_all(void);
esp_err_t tps546_b30_ramp_voltage_mv(int chain, uint16_t target_mv);
/* same ramp with a caller-chosen maximum step (clamped to 5..100 mV). */
esp_err_t tps546_b30_ramp_voltage_step_mv(int chain, uint16_t target_mv, uint16_t max_step_mv);
/* last commanded VOUT in mV (0 if unknown). */
uint16_t tps546_b30_commanded_mv(int chain);
esp_err_t tps546_b30_read_telemetry(int chain, tps546_telemetry_t *out);
