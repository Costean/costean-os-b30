/* Costean OS B30: Optional CST816 capacitive touch driver on I2C1. */
#include "cst816_touch.h"
#include "board_b30.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "cst816";

static i2c_master_bus_handle_t s_bus = NULL;
static i2c_master_dev_handle_t s_dev = NULL;
static bool s_present = false;
static uint8_t s_err_streak = 0;

esp_err_t cst816_touch_init(void)
{
    s_present = false;
    s_err_streak = 0;

    /* Hardware reset pulse on GPIO 12 (active low) */
    gpio_config_t rst_cfg = {
        .pin_bit_mask = (1ULL << B30_TOUCH_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&rst_cfg);
    gpio_set_level(B30_TOUCH_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(B30_TOUCH_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(50));

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = B30_TOUCH_I2C_PORT,
        .sda_io_num = B30_TOUCH_SDA_GPIO,
        .scl_io_num = B30_TOUCH_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t err = i2c_new_master_bus(&bus_cfg, &s_bus);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Touch I2C1 init failed (%s) — continuing without touch", esp_err_to_name(err));
        return err;
    }

    err = i2c_master_probe(s_bus, B30_TOUCH_I2C_ADDR, 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CST816 (0x%02X) not detected on I2C1 — continuing without touch", B30_TOUCH_I2C_ADDR);
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        return err;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = B30_TOUCH_I2C_ADDR,
        .scl_speed_hz = 400000,
    };
    err = i2c_master_bus_add_device(s_bus, &dev_cfg, &s_dev);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CST816 device add failed (%s)", esp_err_to_name(err));
        i2c_del_master_bus(s_bus);
        s_bus = NULL;
        return err;
    }

    s_present = true;
    ESP_LOGI(TAG, "CST816 touch ready on I2C1 (SDA=%d SCL=%d RST=%d addr=0x%02X, polled 40 Hz)",
             B30_TOUCH_SDA_GPIO, B30_TOUCH_SCL_GPIO, B30_TOUCH_RST_GPIO, B30_TOUCH_I2C_ADDR);
    return ESP_OK;
}

bool cst816_touch_present(void)
{
    return s_present;
}

bool cst816_touch_read(cst816_sample_t *out)
{
    if (!s_present || !s_dev || !out) return false;
    memset(out, 0, sizeof(*out));

    /* CST816 registers 0x02..0x06: finger_num, xh, xl, yh, yl */
    uint8_t reg = 0x02;
    uint8_t buf[5] = {0};
    esp_err_t err = i2c_master_transmit_receive(s_dev, &reg, 1, buf, sizeof(buf), 20);
    if (err != ESP_OK) {
        /* CST816 sleeps when untouched and may NACK polls — treat occasional NACK as not pressed. */
        if (++s_err_streak > 200) {
            s_err_streak = 200;
        }
        return true;
    }
    s_err_streak = 0;

    uint8_t fingers = buf[0] & 0x0F;
    if (fingers > 0 && fingers <= 2) {
        int16_t x = (int16_t)(((uint16_t)(buf[1] & 0x0F) << 8) | buf[2]);
        int16_t y = (int16_t)(((uint16_t)(buf[3] & 0x0F) << 8) | buf[4]);
        out->pressed = true;
        out->x = x;
        out->y = y;
    }
    return true;
}
