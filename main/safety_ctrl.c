#include "safety_ctrl.h"

safety_fault_t safety_evaluate_chain(const safety_chain_sample_t *s)
{
    if (!s || !s->rail_enabled) return SAFETY_OK;

    if (s->sensor_miss_count >= B30_MAX_SENSOR_MISS) {
        return SAFETY_FAULT_SENSOR_LOSS;
    }
    if (s->max_chip_temp_c >= B30_MAX_CHIP_TEMP_C) {
        return SAFETY_FAULT_CHIP_TEMP;
    }
    if (s->board_temp_c >= B30_MAX_BOARD_TEMP_C) {
        return SAFETY_FAULT_BOARD_TEMP;
    }
    if (s->vr_temp_c >= B30_MAX_VR_TEMP_C) {
        return SAFETY_FAULT_VR_TEMP;
    }
    if (s->board_power_w > B30_MAX_BOARD_POWER_W) {
        return SAFETY_FAULT_OVERPOWER;
    }
    if (s->fan_duty_pct >= 30 && s->fan_rpm < B30_MIN_FAN_RPM_RUNNING) {
        return SAFETY_FAULT_FAN_STALL;
    }
    return SAFETY_OK;
}

const char *safety_fault_name(safety_fault_t f)
{
    switch (f) {
        case SAFETY_OK:                return "OK";
        case SAFETY_FAULT_CHIP_TEMP:   return "Chip over-temperature (>=95 C)";
        case SAFETY_FAULT_BOARD_TEMP:  return "Board over-temperature (>=70 C)";
        case SAFETY_FAULT_VR_TEMP:     return "Regulator over-temperature (>=100 C)";
        case SAFETY_FAULT_OVERPOWER:   return "Board over-power (>300 W)";
        case SAFETY_FAULT_FAN_STALL:   return "Fan stall / tach failure";
        case SAFETY_FAULT_SENSOR_LOSS: return "Temperature/power sensor loss";
        default:                       return "Unknown fault";
    }
}

uint8_t safety_compute_fan_duty(float cur_temp_c, float target_temp_c, uint8_t prev_duty)
{
    if (cur_temp_c >= (B30_MAX_CHIP_TEMP_C - 10.0f)) return 100;
    float err = cur_temp_c - target_temp_c;
    int delta = (int)(err * 2.0f);
    if (delta > 10) delta = 10;
    if (delta < -5) delta = -5;
    int next = (int)prev_duty + delta;
    if (next < 35) next = 35;
    if (next > 100) next = 100;
    return (uint8_t)next;
}
