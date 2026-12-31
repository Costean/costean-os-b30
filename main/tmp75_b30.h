#pragma once
#include "board_b30.h"
#include <stdbool.h>
#include <stdint.h>

/* Pure C 12-bit TMP75 register decode (host-testable) */
float tmp75_decode_raw(uint8_t msb, uint8_t lsb);

#ifndef COSTEAN_HOST_TEST
#include "driver/i2c_master.h"
#include "esp_err.h"

esp_err_t tmp75_b30_init(i2c_master_bus_handle_t bus);
bool tmp75_b30_is_present(int chain);
esp_err_t tmp75_b30_read_c(int chain, float *temp_c);
#endif
