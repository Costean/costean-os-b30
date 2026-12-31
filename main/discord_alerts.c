#include "discord_alerts.h"
#include "discord_core.h"
#include "esp_log.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "alerts";
#define NS "costean_b30"
#define MSGLEN DC_MSGLEN
typedef dc_msg_t msg_t;

static discord_cfg_t s_cfg;
static portMUX_TYPE s_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_save_lock;
static dc_queue_t s_queue;
static SemaphoreHandle_t s_wake;
static portMUX_TYPE s_queue_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_running;
static discord_rate_t s_rate;
static bool s_was_hot;
static int64_t s_offline_since_us;
static int64_t s_last_status_us;
static bool s_offline_sent;

static void load(void)
{
    memset(&s_cfg, 0, sizeof(s_cfg));
    s_cfg.block_found = true;
    s_cfg.best_diff = true;
    s_cfg.offline = true;
    s_cfg.overheat = true;
    s_cfg.status_minutes = 0;
    s_cfg.offline_after_s = 60;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;
    discord_cfg_t saved;
    size_t saved_len = sizeof(saved);
    if (nvs_get_blob(h, "dc_cfg", &saved, &saved_len) == ESP_OK && saved_len == sizeof(saved)) {
        saved.webhook[sizeof(saved.webhook) - 1] = '\0';
        memcpy(&s_cfg, &saved, sizeof(s_cfg));
        nvs_close(h);
        return;
    }
    size_t n = sizeof(s_cfg.webhook);
    nvs_get_str(h, "dc_hook", s_cfg.webhook, &n);
    uint8_t v;
    if (nvs_get_u8(h, "dc_en", &v) == ESP_OK) s_cfg.enabled = v != 0;
    if (nvs_get_u8(h, "dc_blk", &v) == ESP_OK) s_cfg.block_found = v != 0;
    if (nvs_get_u8(h, "dc_best", &v) == ESP_OK) s_cfg.best_diff = v != 0;
    if (nvs_get_u8(h, "dc_off", &v) == ESP_OK) s_cfg.offline = v != 0;
    if (nvs_get_u8(h, "dc_hot", &v) == ESP_OK) s_cfg.overheat = v != 0;
    nvs_get_u16(h, "dc_stat", &s_cfg.status_minutes);
    nvs_close(h);
}

void discord_alerts_get(discord_cfg_t *out)
{
    portENTER_CRITICAL(&s_cfg_mux);
    *out = s_cfg;
    portEXIT_CRITICAL(&s_cfg_mux);
}

bool discord_alerts_available(void) { return s_running; }

static bool queue_put(const msg_t *m, bool front)
{
    portENTER_CRITICAL(&s_queue_mux);
    dc_push_t res = discord_queue_push(&s_queue, m, front, NULL);
    portEXIT_CRITICAL(&s_queue_mux);
    if (res == DC_PUSH_NEED_OVERFLOW) {
        dc_overflow_t *spare = malloc(sizeof(*spare));
        bool used;
        portENTER_CRITICAL(&s_queue_mux);
        res = discord_queue_push(&s_queue, m, front, spare);
        used = false;
        for (dc_overflow_t *o = s_queue.overflow_head; o; o = o->next)
            if (o == spare) { used = true; break; }
        portEXIT_CRITICAL(&s_queue_mux);
        if (spare && !used) free(spare);
    }
    if (res == DC_PUSH_OK) xSemaphoreGive(s_wake);
    return res == DC_PUSH_OK;
}

static bool enqueue_msg(const char *text, dc_kind_t kind, bool test)
{
    if (!s_wake || !s_running || !text) return false;
    msg_t m;
    memset(&m, 0, sizeof(m));
    snprintf(m.text, sizeof(m.text), "%s", text);
    m.kind = kind;
    m.test = test;
    return queue_put(&m, false);
}

static bool enqueue_kind(const char *text, dc_kind_t kind)
{
    return enqueue_msg(text, kind, false);
}

static bool post(const char *url, const char *payload, int *status)
{
    *status = 0;
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 6000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .disable_auto_redirect = true,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    if (!c) return false;
    esp_http_client_set_header(c, "Content-Type", "application/json");
    esp_http_client_set_post_field(c, payload, (int)strlen(payload));
    esp_err_t err = esp_http_client_perform(c);
    if (err == ESP_OK) *status = esp_http_client_get_status_code(c);
    esp_http_client_cleanup(c);
    return err == ESP_OK && *status >= 200 && *status < 300;
}

static void task(void *arg)
{
    (void)arg;
    msg_t m;
    char payload[MSGLEN * 2];
    discord_cfg_t cfg;
    for (;;) {
        dc_overflow_t *freed = NULL;
        portENTER_CRITICAL(&s_queue_mux);
        bool got = discord_queue_pop(&s_queue, &m, &freed);
        portEXIT_CRITICAL(&s_queue_mux);
        free(freed);
        if (!got) {
            xSemaphoreTake(s_wake, portMAX_DELAY);
            continue;
        }
        int64_t wait = discord_rate_wait_ms(&s_rate, esp_timer_get_time() / 1000);
        if (wait > 0) vTaskDelay(pdMS_TO_TICKS((uint32_t)wait));
        discord_alerts_get(&cfg);
        if ((!cfg.enabled && !m.test) || !discord_core_webhook_ok(cfg.webhook)) continue;
        if (!discord_core_payload(m.text, payload, sizeof(payload))) continue;
        int status = 0;
        bool ok = post(cfg.webhook, payload, &status);
        memset(&cfg, 0, sizeof(cfg));
        discord_rate_mark(&s_rate, esp_timer_get_time() / 1000);
        if (ok) ESP_LOGI(TAG, "Alert sent (HTTP %d)", status);
        else if (status == 429 && m.retries < 2) {
            ESP_LOGW(TAG, "Alert rate limited by Discord; retrying later");
            m.retries++;
            vTaskDelay(pdMS_TO_TICKS(5000));
            while (!queue_put(&m, true)) {
                if (m.kind != DC_BLOCK) {
                    ESP_LOGW(TAG, "Alert retry dropped: queue full");
                    break;
                }
                /* Only out-of-memory can refuse a block; keep it in this task and retry. */
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        } else ESP_LOGW(TAG, "Alert send failed (HTTP %d)", status);
    }
}

void discord_alerts_init(void)
{
    if (s_running) return;
    load();
    discord_rate_init(&s_rate, 2000);
    if (!s_save_lock) s_save_lock = xSemaphoreCreateMutex();
    if (!s_wake) s_wake = xSemaphoreCreateBinary();
    if (s_wake && s_save_lock && xTaskCreate(task, "alerts", 8192, NULL, 3, NULL) == pdPASS) s_running = true;
    else ESP_LOGW(TAG, "Could not start alert task");
}

static void set_err(char *err, size_t cap, const char *msg)
{
    if (err && cap) snprintf(err, cap, "%s", msg);
}

bool discord_alerts_set(const discord_cfg_t *cfg, char *err, size_t err_cap)
{
    discord_cfg_t next = *cfg;
    next.webhook[sizeof(next.webhook) - 1] = '\0';
    if (next.webhook[0] && !discord_core_webhook_ok(next.webhook)) {
        set_err(err, err_cap, "Webhook must be an https Discord webhook URL");
        return false;
    }
    if (next.status_minutes > 1440) next.status_minutes = 1440;
    if (!s_save_lock) {
        set_err(err, err_cap, "Alerts are not ready");
        return false;
    }
    xSemaphoreTake(s_save_lock, portMAX_DELAY);
    discord_cfg_t old;
    discord_alerts_get(&old);
    if (memcmp(&old, &next, sizeof(old)) == 0) {
        xSemaphoreGive(s_save_lock);
        return true;
    }
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) {
        xSemaphoreGive(s_save_lock);
        set_err(err, err_cap, "Could not save alert settings");
        return false;
    }
    /* One blob keeps the settings consistent across a power loss. */
    esp_err_t e = nvs_set_blob(h, "dc_cfg", &next, sizeof(next));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e == ESP_OK) {
        portENTER_CRITICAL(&s_cfg_mux);
        memcpy(&s_cfg, &next, sizeof(s_cfg));
        portEXIT_CRITICAL(&s_cfg_mux);
    } else set_err(err, err_cap, "Could not save alert settings");
    xSemaphoreGive(s_save_lock);
    return e == ESP_OK;
}

void discord_alerts_mask(char *out, size_t cap)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    discord_core_mask(c.webhook, out, cap);
}

bool discord_alerts_configured(void)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    return discord_core_webhook_ok(c.webhook);
}

void discord_alerts_notify_block(double diff, double network_diff, const char *pool)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    if (!c.enabled || !c.block_found) return;
    char buf[MSGLEN];
    snprintf(buf, sizeof(buf), "Costean OS: BLOCK FOUND on %s. Share diff %.2f, network %.2f.",
             pool && pool[0] ? pool : "unknown pool", diff, network_diff);
    enqueue_kind(buf, DC_BLOCK);
}

void discord_alerts_notify_best(double diff)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    if (!c.enabled || !c.best_diff) return;
    char buf[160];
    snprintf(buf, sizeof(buf), "Costean OS: new best difficulty %.2f.", diff);
    enqueue_kind(buf, DC_BEST);
}

bool discord_alerts_send_test(void)
{
    if (!discord_alerts_configured()) return false;
    return enqueue_msg("Costean OS test message. If you can read this, Discord alerts are working.", DC_OTHER, true);
}

void discord_alerts_tick(bool pool_connected, bool overheat_near,
                         float hashrate_ths, float temp_c, double best_diff,
                         uint32_t accepted, uint32_t rejected, uint32_t uptime_s)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    if (!c.enabled) {
        s_offline_since_us = 0;
        s_offline_sent = false;
        s_was_hot = false;
        s_last_status_us = 0;
        return;
    }
    int64_t now = esp_timer_get_time();
    if (c.offline) {
        if (!pool_connected) {
            if (!s_offline_since_us) s_offline_since_us = now;
            uint16_t after = c.offline_after_s ? c.offline_after_s : 60;
            if (!s_offline_sent && (now - s_offline_since_us) / 1000000LL >= after) {
                if (enqueue_kind("Costean OS alert: pool has been down past the offline threshold.", DC_OTHER))
                    s_offline_sent = true;
            }
        } else {
            if (!s_offline_sent || enqueue_kind("Costean OS alert: pool is back online.", DC_OTHER)) {
                s_offline_since_us = 0;
                s_offline_sent = false;
            }
        }
    } else {
        s_offline_since_us = 0;
        s_offline_sent = false;
    }
    if (c.overheat) {
        if (overheat_near != s_was_hot) {
            const char *msg = overheat_near ? "Costean OS alert: temperature is near a safety limit."
                                            : "Costean OS alert: temperature is back below the warning level.";
            if (enqueue_kind(msg, DC_OTHER)) s_was_hot = overheat_near;
        }
    } else s_was_hot = false;
    if (c.status_minutes > 0) {
        if (!s_last_status_us) s_last_status_us = now;
        else if ((now - s_last_status_us) / 1000000LL >= (int64_t)c.status_minutes * 60) {
            char buf[MSGLEN];
            snprintf(buf, sizeof(buf), "Costean OS status: %.2f TH/s, %.1f C, best %.2f, shares %lu/%lu, uptime %lu s",
                     hashrate_ths, temp_c, best_diff, (unsigned long)accepted, (unsigned long)rejected, (unsigned long)uptime_s);
            enqueue_kind(buf, DC_STATUS);
            s_last_status_us = now;
        }
    } else s_last_status_us = 0;
}

/* optional status line (standby start / end). Sent only when alerts are enabled. Never blocks. */
void discord_alerts_notify_status(const char *text)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    if (!c.enabled || !text) return;
    enqueue_kind(text, DC_STATUS);
}
