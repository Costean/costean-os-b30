#include "tps546_b30.h"
#include "bm1373_chain.h"
#include "pmbus_math.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "tps546";

/* PMBus standard & TPS546D24A command codes */
#define PMBUS_OPERATION            0x01
#define PMBUS_ON_OFF_CONFIG        0x02
#define PMBUS_CLEAR_FAULTS         0x03
#define PMBUS_WRITE_PROTECT        0x10
#define PMBUS_VOUT_MODE            0x20
#define PMBUS_VOUT_COMMAND         0x21
#define PMBUS_VOUT_MAX             0x24
#define PMBUS_VOUT_SCALE_LOOP      0x29
#define PMBUS_VOUT_MIN             0x2B
#define PMBUS_VOUT_OV_FAULT_LIMIT  0x40
#define PMBUS_VOUT_OV_WARN_LIMIT   0x42
#define PMBUS_VOUT_UV_WARN_LIMIT   0x43
#define PMBUS_VOUT_UV_FAULT_LIMIT  0x44
#define PMBUS_IOUT_OC_FAULT_LIMIT  0x46
#define PMBUS_IOUT_OC_WARN_LIMIT   0x4A
#define PMBUS_STATUS_WORD          0x79
#define PMBUS_READ_VIN             0x88
#define PMBUS_READ_VOUT            0x8B
#define PMBUS_READ_IOUT            0x8C
#define PMBUS_READ_TEMPERATURE_1   0x8D
#define PMBUS_PIN_DETECT_OVERRIDE  0xEE

#define I2C_TIMEOUT_MS             100

static const uint8_t s_addrs[B30_CHAIN_COUNT] = {
    B30_I2C_ADDR_TPS546_0,
    B30_I2C_ADDR_TPS546_1,
};

typedef struct {
    i2c_master_dev_handle_t dev;
    bool present;
    bool enabled;
    int8_t vout_exp;
    uint16_t set_mv;
} tps_ctx_t;

static tps_ctx_t s_tps[B30_CHAIN_COUNT];

static esp_err_t write_u8(int c, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_tps[c].dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t write_u16(int c, uint8_t reg, uint16_t val)
{
    uint8_t buf[3] = { reg, (uint8_t)(val & 0xFF), (uint8_t)(val >> 8) };
    return i2c_master_transmit(s_tps[c].dev, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t write_cmd(int c, uint8_t reg)
{
    return i2c_master_transmit(s_tps[c].dev, &reg, 1, I2C_TIMEOUT_MS);
}

static esp_err_t read_u8(int c, uint8_t reg, uint8_t *out)
{
    return i2c_master_transmit_receive(s_tps[c].dev, &reg, 1, out, 1, I2C_TIMEOUT_MS);
}

static esp_err_t read_u16(int c, uint8_t reg, uint16_t *out)
{
    uint8_t buf[2] = { 0, 0 };
    esp_err_t err = i2c_master_transmit_receive(s_tps[c].dev, &reg, 1, buf, 2, I2C_TIMEOUT_MS);
    if (err == ESP_OK) {
        *out = (uint16_t)(buf[0] | ((uint16_t)buf[1] << 8));
    }
    return err;
}

static esp_err_t configure_one(int c)
{
    /* 1. Unlock writes, require BOTH EN pin and PMBus OPERATION bit (0x1F), force OFF */
    esp_err_t err = write_u8(c, PMBUS_WRITE_PROTECT, 0x00);
    if (err != ESP_OK) return err;
    err = write_u8(c, PMBUS_ON_OFF_CONFIG, 0x1F);
    if (err != ESP_OK) return err;
    err = write_u8(c, PMBUS_OPERATION, 0x00);
    if (err != ESP_OK) return err;
    vTaskDelay(pdMS_TO_TICKS(30));

    /* 2. Allow PMBus to override pin-strapped VOUT_SCALE_LOOP */
    err = write_u16(c, PMBUS_PIN_DETECT_OVERRIDE, 0x003F);
    if (err != ESP_OK) return err;

    /* 3. Read VOUT_MODE exponent (normally -9) */
    uint8_t vmode = 0x97;
    if (read_u8(c, PMBUS_VOUT_MODE, &vmode) == ESP_OK) {
        s_tps[c].vout_exp = pmbus_vout_mode_exponent(vmode);
    } else {
        s_tps[c].vout_exp = -9;
    }

    /* 4. Set VOUT_SCALE_LOOP = 0.125 for B30 3-series-chip rail (2.9-4.2 V) */
    err = write_u16(c, PMBUS_VOUT_SCALE_LOOP, pmbus_float_to_slinear11(0.125f));
    if (err != ESP_OK) return err;

    /* 5. Set hardware-enforced voltage and current limits matching stock B30 */
    write_u16(c, PMBUS_VOUT_MAX, pmbus_float_to_ulinear16(4.30f, s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_MIN, pmbus_float_to_ulinear16(2.80f, s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_COMMAND, pmbus_float_to_ulinear16(2.90f, s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_OV_FAULT_LIMIT, pmbus_float_to_ulinear16(1.0952f, s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_OV_WARN_LIMIT,  pmbus_float_to_ulinear16(1.0476f, s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_UV_WARN_LIMIT,  pmbus_float_to_ulinear16(0.84f,   s_tps[c].vout_exp));
    write_u16(c, PMBUS_VOUT_UV_FAULT_LIMIT, pmbus_float_to_ulinear16(0.60f,   s_tps[c].vout_exp));
    write_u16(c, PMBUS_IOUT_OC_WARN_LIMIT,  pmbus_float_to_slinear11(75.0f));
    write_u16(c, PMBUS_IOUT_OC_FAULT_LIMIT, pmbus_float_to_slinear11(85.0f));

    write_cmd(c, PMBUS_CLEAR_FAULTS);
    vTaskDelay(pdMS_TO_TICKS(10));
    write_u8(c, PMBUS_OPERATION, 0x00);

    s_tps[c].enabled = false;
    s_tps[c].set_mv = B30_MIN_VOLT_MV;
    ESP_LOGI(TAG, "Chain %d TPS546 @0x%02X ready (VOUT_MODE=0x%02X exp=%d, scale=0.125, rail OFF)",
             c, s_addrs[c], vmode, s_tps[c].vout_exp);
    return ESP_OK;
}

esp_err_t tps546_b30_init(i2c_master_bus_handle_t bus)
{
    memset(s_tps, 0, sizeof(s_tps));
    int found = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (i2c_master_probe(bus, s_addrs[c], I2C_TIMEOUT_MS) != ESP_OK) {
            ESP_LOGW(TAG, "Chain %d TPS546 @0x%02X not responding", c, s_addrs[c]);
            continue;
        }
        i2c_device_config_t dcfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = s_addrs[c],
            .scl_speed_hz = B30_I2C_MAIN_FREQ_HZ,
        };
        if (i2c_master_bus_add_device(bus, &dcfg, &s_tps[c].dev) != ESP_OK) {
            continue;
        }
        if (configure_one(c) == ESP_OK) {
            s_tps[c].present = true;
            found++;
        }
    }
    return found > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

bool tps546_b30_is_present(int chain)
{
    return (chain >= 0 && chain < B30_CHAIN_COUNT) && s_tps[chain].present;
}

esp_err_t tps546_b30_set_enabled(int chain, bool enable)
{
    if (!tps546_b30_is_present(chain)) return ESP_ERR_NOT_FOUND;
    /* Stop temperature polling before cutting power, and clear old die readings. */
    if (!enable) bm1373_chain_set_rail(chain, false);
    esp_err_t err = write_u8(chain, PMBUS_OPERATION, enable ? 0x80 : 0x00);
    if (enable && err == ESP_OK) bm1373_chain_set_rail(chain, true);
    if (!enable && err != ESP_OK && s_tps[chain].enabled) {
        /* Power-off failed: the chips may still be running, keep monitoring them. */
        bm1373_chain_set_rail(chain, true);
    }
    if (err == ESP_OK) {
        s_tps[chain].enabled = enable;
        ESP_LOGI(TAG, "Chain %d VCORE -> %s", chain, enable ? "ON" : "OFF");
    }
    return err;
}

esp_err_t tps546_b30_shutdown_all(void)
{
    esp_err_t res = ESP_OK;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (s_tps[c].present) {
            esp_err_t e = tps546_b30_set_enabled(c, false);
            if (e != ESP_OK) res = e;
        }
    }
    return res;
}

esp_err_t tps546_b30_ramp_voltage_mv(int chain, uint16_t target_mv)
{
    return tps546_b30_ramp_voltage_step_mv(chain, target_mv, B30_RAMP_MAX_STEP_MV);
}

uint16_t tps546_b30_commanded_mv(int chain)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT) return 0;
    return s_tps[chain].set_mv;
}

esp_err_t tps546_b30_ramp_voltage_step_mv(int chain, uint16_t target_mv, uint16_t max_step_mv)
{
    if (max_step_mv < 5) max_step_mv = 5;
    if (max_step_mv > 100) max_step_mv = 100;
    if (!tps546_b30_is_present(chain)) return ESP_ERR_NOT_FOUND;
    uint16_t clamped = pmbus_clamp_mv(target_mv, B30_MIN_VOLT_MV, B30_MAX_VOLT_MV);
    uint16_t cur = s_tps[chain].set_mv;
    if (cur < B30_MIN_VOLT_MV || cur > B30_MAX_VOLT_MV) cur = B30_MIN_VOLT_MV;

    while (cur != clamped) {
        cur = pmbus_next_ramp_mv(cur, clamped, max_step_mv);
        uint16_t raw = pmbus_float_to_ulinear16((float)cur / 1000.0f, s_tps[chain].vout_exp);
        esp_err_t err = write_u16(chain, PMBUS_VOUT_COMMAND, raw);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Chain %d VOUT_COMMAND write failed at %u mV (err=0x%x)", chain, cur, err);
            return err;
        }
        s_tps[chain].set_mv = cur;
        if (cur != clamped) {
            vTaskDelay(pdMS_TO_TICKS(B30_RAMP_STEP_DELAY_MS));
        }
    }
    ESP_LOGI(TAG, "Chain %d Vcore target applied: %u mV", chain, clamped);
    return ESP_OK;
}

esp_err_t tps546_b30_read_telemetry(int chain, tps546_telemetry_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!tps546_b30_is_present(chain)) return ESP_ERR_NOT_FOUND;

    uint16_t r_vin = 0, r_vout = 0, r_iout = 0, r_temp = 0, r_stat = 0;
    esp_err_t e1 = read_u16(chain, PMBUS_READ_VIN, &r_vin);
    esp_err_t e2 = read_u16(chain, PMBUS_READ_VOUT, &r_vout);
    esp_err_t e3 = read_u16(chain, PMBUS_READ_IOUT, &r_iout);
    esp_err_t e4 = read_u16(chain, PMBUS_READ_TEMPERATURE_1, &r_temp);
    esp_err_t e5 = read_u16(chain, PMBUS_STATUS_WORD, &r_stat);
    if (e1 != ESP_OK || e2 != ESP_OK || e3 != ESP_OK || e4 != ESP_OK) {
        return ESP_FAIL;
    }

    out->present = true;
    out->enabled = s_tps[chain].enabled;
    out->set_mv = s_tps[chain].set_mv;
    out->vin_v = pmbus_slinear11_to_float(r_vin);
    out->vout_v = pmbus_ulinear16_to_float(r_vout, s_tps[chain].vout_exp);
    out->iout_a = pmbus_slinear11_to_float(r_iout);
    if (out->iout_a < 0.0f) out->iout_a = 0.0f;
    out->power_w = out->vout_v * out->iout_a;
    out->temp_c = pmbus_slinear11_to_float(r_temp);
    out->status_word = (e5 == ESP_OK) ? r_stat : 0;
    return ESP_OK;
}
