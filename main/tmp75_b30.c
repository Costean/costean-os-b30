#include "tmp75_b30.h"

float tmp75_decode_raw(uint8_t msb, uint8_t lsb)
{
    int16_t raw = (int16_t)(((uint16_t)msb << 8) | lsb);
    raw >>= 4; /* 12-bit two's complement, 0.0625 C/LSB */
    return (float)raw * 0.0625f;
}

#ifndef COSTEAN_HOST_TEST
#include "esp_log.h"
#include <string.h>

static const char *TAG = "tmp75";
#define TMP75_REG_TEMP   0x00
#define TMP75_REG_CONFIG 0x01
#define TMP75_CFG_12BIT  0x60 /* 12-bit resolution, continuous conversion */
#define I2C_TIMEOUT_MS   100

static const uint8_t s_addrs[B30_CHAIN_COUNT] = {
    B30_I2C_ADDR_TMP75_0,
    B30_I2C_ADDR_TMP75_1,
};

static i2c_master_dev_handle_t s_devs[B30_CHAIN_COUNT];
static bool s_present[B30_CHAIN_COUNT];

esp_err_t tmp75_b30_init(i2c_master_bus_handle_t bus)
{
    memset(s_devs, 0, sizeof(s_devs));
    memset(s_present, 0, sizeof(s_present));
    int found = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (i2c_master_probe(bus, s_addrs[c], I2C_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGW(TAG, "Chain %d TMP75 @0x%02X not responding", c, s_addrs[c]);
            continue;
        }
        i2c_device_config_t dcfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = s_addrs[c],
            .scl_speed_hz = B30_I2C_MAIN_FREQ_HZ,
        };
        if (i2c_master_bus_add_device(bus, &dcfg, &s_devs[c]) != ESP_OK) continue;
        uint8_t cfg_buf[2] = { TMP75_REG_CONFIG, TMP75_CFG_12BIT };
        if (i2c_master_transmit(s_devs[c], cfg_buf, 2, I2C_TIMEOUT_MS) == ESP_OK) {
            s_present[c] = true;
            found++;
            ESP_LOGI(TAG, "Chain %d TMP75 @0x%02X configured (12-bit)", c, s_addrs[c]);
        }
    }
    return found > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool tmp75_b30_is_present(int chain)
{
    return (chain >= 0 && chain < B30_CHAIN_COUNT) && s_present[chain];
}

esp_err_t tmp75_b30_read_c(int chain, float *temp_c)
{
    if (!tmp75_b30_is_present(chain) || !temp_c) return ESP_ERR_NOT_FOUND;
    uint8_t reg = TMP75_REG_TEMP;
    uint8_t buf[2] = { 0, 0 };
    esp_err_t err = i2c_master_transmit_receive(s_devs[chain], &reg, 1, buf, 2, I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    *temp_c = tmp75_decode_raw(buf[0], buf[1]);
    return ESP_OK;
}
#endif
