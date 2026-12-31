/* Costean OS B30: ARGB LED strip manager (GPIO 8, 34 LEDs, RMT backend). */
#include "led_strip_mgr.h"
#include "board_b30.h"
#include "led_strip.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "argb_mgr";

static led_strip_handle_t s_strip = NULL;
static SemaphoreHandle_t s_mu = NULL;
static b30_led_cfg_t s_cfg;
static b30_led_status_t s_status;
static bool s_present = false;

static void led_task(void *arg)
{
    (void)arg;
    b30_rgb_t frame[B30_ARGB_LED_COUNT];
    b30_rgb_t prev[B30_ARGB_LED_COUNT];
    bool have_prev = false;

    while (s_present && s_strip) {
        b30_led_cfg_t cfg_copy;
        b30_led_status_t st_copy;
        if (xSemaphoreTake(s_mu, pdMS_TO_TICKS(50)) == pdTRUE) {
            cfg_copy = s_cfg;
            st_copy = s_status;
            xSemaphoreGive(s_mu);
        } else {
            vTaskDelay(pdMS_TO_TICKS(33));
            continue;
        }

        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
        led_core_render(&cfg_copy, 0, &st_copy, now_ms, frame, B30_ARGB_LED_COUNT);

        if (!have_prev || memcmp(frame, prev, sizeof(frame)) != 0) {
            for (int i = 0; i < B30_ARGB_LED_COUNT; i++) {
                led_strip_set_pixel(s_strip, (uint32_t)i, frame[i].r, frame[i].g, frame[i].b);
            }
            led_strip_refresh(s_strip);
            memcpy(prev, frame, sizeof(frame));
            have_prev = true;
        }
        vTaskDelay(pdMS_TO_TICKS(33)); /* ~30 Hz animation */
    }
    vTaskDelete(NULL);
}

esp_err_t led_strip_mgr_init(const b30_led_cfg_t *initial_cfg)
{
    s_present = false;
    if (initial_cfg) s_cfg = *initial_cfg;
    else led_core_defaults(&s_cfg);
    memset(&s_status, 0, sizeof(s_status));

    s_mu = xSemaphoreCreateMutex();
    if (!s_mu) return ESP_ERR_NO_MEM;

    led_strip_config_t scfg = {
        .strip_gpio_num = B30_ARGB_GPIO,
        .max_leds = B30_ARGB_LED_COUNT,
        .led_model = LED_MODEL_WS2812,
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags = { .invert_out = false },
    };
    led_strip_rmt_config_t rcfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000, /* 10 MHz */
        .mem_block_symbols = 64,
        .flags = { .with_dma = false },
    };
    esp_err_t err = led_strip_new_rmt_device(&scfg, &rcfg, &s_strip);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ARGB strip init on GPIO %d failed (%s) — continuing without lighting",
                 B30_ARGB_GPIO, esp_err_to_name(err));
        s_strip = NULL;
        return err;
    }

    led_strip_clear(s_strip);
    s_present = true;
    xTaskCreate(led_task, "argb_strip", 3072, NULL, 3, NULL);
    ESP_LOGI(TAG, "ARGB strip ready: ch0 GPIO %d, %d LEDs (cap %d%%)",
             B30_ARGB_GPIO, B30_ARGB_LED_COUNT, B30_LED_MAX_BRIGHTNESS);
    return ESP_OK;
}

bool led_strip_mgr_present(void)
{
    return s_present;
}

void led_strip_mgr_update_cfg(const b30_led_cfg_t *cfg)
{
    if (!cfg || !s_mu) return;
    if (xSemaphoreTake(s_mu, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_cfg = *cfg;
        led_core_clamp(&s_cfg);
        xSemaphoreGive(s_mu);
    }
}

void led_strip_mgr_update_status(const b30_led_status_t *st)
{
    if (!st || !s_mu) return;
    if (xSemaphoreTake(s_mu, pdMS_TO_TICKS(50)) == pdTRUE) {
        s_status = *st;
        xSemaphoreGive(s_mu);
    }
}

void led_strip_mgr_get_status(b30_led_status_t *out)
{
    if (!out || !s_mu) return;
    if (xSemaphoreTake(s_mu, pdMS_TO_TICKS(50)) == pdTRUE) {
        *out = s_status;
        xSemaphoreGive(s_mu);
    }
}
