/* Costean OS B30: Optional SC7A20 accelerometer on shared I2C0. */
#include "sc7a20_accel.h"
#include "board_b30.h"
#include "esp_log.h"

static const char *TAG = "sc7a20";

#define SC7A20_REG_WHO_AM_I  0x0F
#define SC7A20_WHO_AM_I_VAL  0x11
#define SC7A20_REG_CTRL1     0x20
#define SC7A20_REG_CTRL4     0x23
#define SC7A20_REG_OUT_X_L   0x28
#define SC7A20_MAX_ERRS      5

static i2c_master_dev_handle_t s_dev = NULL;
static bool s_present = false;
static uint8_t s_err_streak = 0;

static esp_err_t write_reg(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, 2, 30);
}

static esp_err_t read_regs(uint8_t reg, uint8_t *out, size_t len)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, out, len, 30);
}

esp_err_t sc7a20_accel_init(i2c_master_bus_handle_t i2c0_bus)
{
    s_present = false;
    s_err_streak = 0;
    if (!i2c0_bus) return ESP_ERR_INVALID_ARG;

    if (i2c_master_probe(i2c0_bus, B30_I2C_ADDR_SC7A20, 50) != ESP_OK) {
        ESP_LOGW(TAG, "SC7A20 (0x%02X) not found on I2C0 — auto-rotate disabled", B30_I2C_ADDR_SC7A20);
        return ESP_ERR_NOT_FOUND;
    }

    i2c_device_config_t dcfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = B30_I2C_ADDR_SC7A20,
        .scl_speed_hz = B30_I2C_MAIN_FREQ_HZ,
    };
    esp_err_t err = i2c_master_bus_add_device(i2c0_bus, &dcfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SC7A20 add device failed (%s)", esp_err_to_name(err));
        return err;
    }

    uint8_t who = 0;
    err = read_regs(SC7A20_REG_WHO_AM_I, &who, 1);
    if (err != ESP_OK || who != SC7A20_WHO_AM_I_VAL) {
        ESP_LOGW(TAG, "SC7A20 WHO_AM_I mismatch (got 0x%02X, expected 0x%02X) — disabling",
                 who, SC7A20_WHO_AM_I_VAL);
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return ESP_ERR_NOT_FOUND;
    }

    /* 10 Hz ODR, normal mode, XYZ enabled; +/-2g full scale, BDU enabled */
    err = write_reg(SC7A20_REG_CTRL1, 0x27);
    if (err == ESP_OK) err = write_reg(SC7A20_REG_CTRL4, 0x80);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "SC7A20 config write failed (%s) — disabling", esp_err_to_name(err));
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return err;
    }

    s_present = true;
    ESP_LOGI(TAG, "SC7A20 accelerometer ready on I2C0 (addr=0x%02X, WHO_AM_I=0x%02X)",
             B30_I2C_ADDR_SC7A20, who);
    return ESP_OK;
}

bool sc7a20_accel_present(void)
{
    return s_present;
}

bool sc7a20_accel_read_mg(int16_t *ax_mg, int16_t *ay_mg, int16_t *az_mg)
{
    if (!s_present || !s_dev) return false;
    uint8_t raw[6] = {0};
    /* Bit 7 enables auto-increment across OUT_X_L..OUT_Z_H */
    esp_err_t err = read_regs(SC7A20_REG_OUT_X_L | 0x80, raw, sizeof(raw));
    if (err != ESP_OK) {
        if (++s_err_streak >= SC7A20_MAX_ERRS) {
            ESP_LOGW(TAG, "SC7A20 failed %u consecutive reads on I2C0 — disabling to protect bus",
                     (unsigned)s_err_streak);
            s_present = false;
            i2c_master_bus_rm_device(s_dev);
            s_dev = NULL;
        }
        return false;
    }
    s_err_streak = 0;

    /* 12-bit left-justified signed values at +/-2g: 1 LSB (12-bit) = ~1 mg */
    int16_t rx = (int16_t)((uint16_t)raw[0] | ((uint16_t)raw[1] << 8)) >> 4;
    int16_t ry = (int16_t)((uint16_t)raw[2] | ((uint16_t)raw[3] << 8)) >> 4;
    int16_t rz = (int16_t)((uint16_t)raw[4] | ((uint16_t)raw[5] << 8)) >> 4;

    if (ax_mg) *ax_mg = rx;
    if (ay_mg) *ay_mg = ry;
    if (az_mg) *az_mg = rz;
    return true;
}
