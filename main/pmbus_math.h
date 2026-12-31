#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Pure C PMBus LINEAR11 / LINEAR16 conversion & safe voltage ramp helpers */
float pmbus_slinear11_to_float(uint16_t raw);
uint16_t pmbus_float_to_slinear11(float val);
float pmbus_ulinear16_to_float(uint16_t raw, int8_t vout_exp);
uint16_t pmbus_float_to_ulinear16(float val, int8_t vout_exp);
int8_t pmbus_vout_mode_exponent(uint8_t vout_mode);

/* Clamp voltage to [min_mv, max_mv] and compute next safe ramp step (<= max_step_mv) */
uint16_t pmbus_clamp_mv(uint16_t mv, uint16_t min_mv, uint16_t max_mv);
uint16_t pmbus_next_ramp_mv(uint16_t current_mv, uint16_t target_mv, uint16_t max_step_mv);
