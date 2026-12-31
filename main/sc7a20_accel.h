/* Costean OS B30: Optional SC7A20 accelerometer on shared I2C0 (bus-protected). */
#pragma once
#include "driver/i2c_master.h"
#include "esp_err.h"
#include <stdbool.h>
#include <stdint.h>

/* Probe SC7A20 at 0x19 on existing I2C0 bus, verify WHO_AM_I == 0x11, and configure 10 Hz XYZ.
 * Optional peripheral: if missing or unresponsive, returns error and disables itself. */
esp_err_t sc7a20_accel_init(i2c_master_bus_handle_t i2c0_bus);

bool sc7a20_accel_present(void);

/* Read XYZ acceleration in milli-g. If 5 consecutive errors occur, permanently disables
 * SC7A20 for this boot to protect shared I2C0 devices (TPS546, TMP75, EMC2302). */
bool sc7a20_accel_read_mg(int16_t *ax_mg, int16_t *ay_mg, int16_t *az_mg);
