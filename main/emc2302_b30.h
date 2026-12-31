#pragma once
#include "board_b30.h"
#include <stdbool.h>
#include <stdint.h>

/* Pure C EMC2302 tach-to-RPM conversion (host-testable) */
uint16_t emc2302_tach_to_rpm(uint8_t high_byte, uint8_t low_byte, uint8_t range_mult);

#ifndef COSTEAN_HOST_TEST
#include "driver/i2c_master.h"
#include "esp_err.h"

esp_err_t emc2302_b30_init(i2c_master_bus_handle_t bus);
bool emc2302_b30_is_present(void);
esp_err_t emc2302_b30_set_duty(int fan_idx, uint8_t duty_pct);
esp_err_t emc2302_b30_read_rpm(int fan_idx, uint16_t *rpm_out);
#endif
