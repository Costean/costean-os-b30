#include "emc2302_b30.h"

/* EMC2302 RPM = (3932160 * m) / count, where count = 13-bit (high<<5 | low>>3) */
uint16_t emc2302_tach_to_rpm(uint8_t high_byte, uint8_t low_byte, uint8_t range_mult)
{
    uint16_t count = (uint16_t)(((uint16_t)high_byte << 5) | (low_byte >> 3));
    if (count == 0 || count >= 0x1FF0) return 0; /* stalled / no tach */
    if (range_mult == 0) range_mult = 1;
    uint32_t rpm = (3932160UL * (uint32_t)range_mult) / (uint32_t)count;
    return (rpm > 65535UL) ? 65535U : (uint16_t)rpm;
}

#ifndef COSTEAN_HOST_TEST
#include "esp_log.h"

static const char *TAG = "emc2302";
#define I2C_TIMEOUT_MS          100
#define EMC2302_REG_PRODUCT_ID  0xFD
#define EMC2302_REG_FAN1_SET    0x30
#define EMC2302_REG_FAN1_CFG1   0x32
#define EMC2302_REG_FAN1_SPIN   0x36
#define EMC2302_REG_FAN1_TACH_H 0x3E
#define EMC2302_REG_FAN2_SET    0x40
#define EMC2302_REG_FAN2_CFG1   0x42
#define EMC2302_REG_FAN2_SPIN   0x46
#define EMC2302_REG_FAN2_TACH_H 0x4E

static i2c_master_dev_handle_t s_dev = NULL;
static bool s_present = false;
static uint8_t s_range_mult = 1; /* RNG_500_RPM -> m = 1 */

static esp_err_t write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, 2, I2C_TIMEOUT_MS);
}

esp_err_t emc2302_b30_init(i2c_master_bus_handle_t bus)
{
    s_present = false;
    if (i2c_master_probe(bus, B30_I2C_ADDR_EMC2302, I2C_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGW(TAG, "EMC2302 @0x%02X not responding", B30_I2C_ADDR_EMC2302);
        return ESP_ERR_NOT_FOUND;
    }
    i2c_device_config_t dcfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = B30_I2C_ADDR_EMC2302,
        .scl_speed_hz = B30_I2C_MAIN_FREQ_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &dcfg, &s_dev);
    if (err != ESP_OK) return err;

    uint8_t reg = EMC2302_REG_PRODUCT_ID, pid = 0;
    i2c_master_transmit_receive(s_dev, &reg, 1, &pid, 1, I2C_TIMEOUT_MS);

    /* Configure both channels: 500 RPM min range (m=1), disable spin-up kick, initial 80% duty */
    write_reg(EMC2302_REG_FAN1_CFG1, 0x0B); /* 5 edges (2-pole fan), 500 RPM range */
    write_reg(EMC2302_REG_FAN2_CFG1, 0x0B);
    write_reg(EMC2302_REG_FAN1_SPIN, 0x00); /* disable spin-up kick */
    write_reg(EMC2302_REG_FAN2_SPIN, 0x00);
    s_range_mult = 1;
    s_present = true;

    emc2302_b30_set_duty(0, 80);
    emc2302_b30_set_duty(1, 80);
    ESP_LOGI(TAG, "EMC2302 @0x%02X initialized (product_id=0x%02X, initial duty=80%%)",
             B30_I2C_ADDR_EMC2302, pid);
    return ESP_OK;
}

bool emc2302_b30_is_present(void) { return s_present; }

esp_err_t emc2302_b30_set_duty(int fan_idx, uint8_t duty_pct)
{
    if (!s_present || fan_idx < 0 || fan_idx >= B30_CHAIN_COUNT) return ESP_ERR_INVALID_STATE;
    if (duty_pct > 100) duty_pct = 100;
    uint8_t raw = (uint8_t)(((uint16_t)duty_pct * 255U) / 100U);
    uint8_t reg = (fan_idx == 0) ? EMC2302_REG_FAN1_SET : EMC2302_REG_FAN2_SET;
    return write_reg(reg, raw);
}

esp_err_t emc2302_b30_read_rpm(int fan_idx, uint16_t *rpm_out)
{
    if (!s_present || !rpm_out || fan_idx < 0 || fan_idx >= B30_CHAIN_COUNT) return ESP_ERR_INVALID_STATE;
    uint8_t reg = (fan_idx == 0) ? EMC2302_REG_FAN1_TACH_H : EMC2302_REG_FAN2_TACH_H;
    uint8_t buf[2] = { 0, 0 };
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, 2, I2C_TIMEOUT_MS);
    if (err != ESP_OK) return err;
    *rpm_out = emc2302_tach_to_rpm(buf[0], buf[1], s_range_mult);
    return ESP_OK;
}
#endif
