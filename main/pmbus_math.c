#include "pmbus_math.h"
#include <math.h>

float pmbus_slinear11_to_float(uint16_t raw)
{
    int16_t exp = (int16_t)(raw >> 11);
    if (exp & 0x10) exp |= (int16_t)0xFFE0;
    int16_t mant = (int16_t)(raw & 0x07FF);
    if (mant & 0x0400) mant |= (int16_t)0xF800;
    return ldexpf((float)mant, exp);
}

uint16_t pmbus_float_to_slinear11(float val)
{
    if (val == 0.0f) return 0;
    int exp = -16;
    float mant_f;
    while (exp < 15) {
        mant_f = ldexpf(val, -exp);
        if (mant_f >= -1024.0f && mant_f <= 1023.0f) {
            break;
        }
        exp++;
    }
    int16_t mant = (int16_t)lrintf(ldexpf(val, -exp));
    if (mant > 1023) mant = 1023;
    if (mant < -1024) mant = -1024;
    return (uint16_t)(((exp & 0x1F) << 11) | (mant & 0x07FF));
}

int8_t pmbus_vout_mode_exponent(uint8_t vout_mode)
{
    int8_t exp = (int8_t)(vout_mode & 0x1F);
    if (exp & 0x10) exp |= (int8_t)0xE0;
    return exp;
}

float pmbus_ulinear16_to_float(uint16_t raw, int8_t vout_exp)
{
    return ldexpf((float)raw, vout_exp);
}

uint16_t pmbus_float_to_ulinear16(float val, int8_t vout_exp)
{
    if (val <= 0.0f) return 0;
    float scaled = ldexpf(val, -vout_exp);
    if (scaled < 0.0f) return 0;
    if (scaled > 65535.0f) return 65535;
    return (uint16_t)lrintf(scaled);
}

uint16_t pmbus_clamp_mv(uint16_t mv, uint16_t min_mv, uint16_t max_mv)
{
    if (mv < min_mv) return min_mv;
    if (mv > max_mv) return max_mv;
    return mv;
}

uint16_t pmbus_next_ramp_mv(uint16_t current_mv, uint16_t target_mv, uint16_t max_step_mv)
{
    if (max_step_mv == 0) max_step_mv = 50;
    if (target_mv > current_mv) {
        uint16_t diff = (uint16_t)(target_mv - current_mv);
        return (diff <= max_step_mv) ? target_mv : (uint16_t)(current_mv + max_step_mv);
    } else if (target_mv < current_mv) {
        uint16_t diff = (uint16_t)(current_mv - target_mv);
        return (diff <= max_step_mv) ? target_mv : (uint16_t)(current_mv - max_step_mv);
    }
    return target_mv;
}
