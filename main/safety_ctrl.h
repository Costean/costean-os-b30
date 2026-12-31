#pragma once
#include "board_b30.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SAFETY_OK = 0,
    SAFETY_FAULT_CHIP_TEMP,
    SAFETY_FAULT_BOARD_TEMP,
    SAFETY_FAULT_VR_TEMP,
    SAFETY_FAULT_OVERPOWER,
    SAFETY_FAULT_FAN_STALL,
    SAFETY_FAULT_SENSOR_LOSS,
} safety_fault_t;

typedef struct {
    float max_chip_temp_c;
    float board_temp_c;
    float vr_temp_c;
    float board_power_w;
    uint16_t fan_rpm;
    uint8_t fan_duty_pct;
    uint8_t sensor_miss_count;
    bool rail_enabled;
} safety_chain_sample_t;

/* Pure C safety evaluator and fan PID helper (host-testable) */
safety_fault_t safety_evaluate_chain(const safety_chain_sample_t *s);
const char *safety_fault_name(safety_fault_t f);
uint8_t safety_compute_fan_duty(float cur_temp_c, float target_temp_c, uint8_t prev_duty);
