#include "block_found.h"
#include "event_log.h"
#include "discord_alerts.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

static const char *TAG = "block";
#define NS "costean_b30"

static SemaphoreHandle_t s_lock;
static block_evt_t s_evt;
static block_view_t s_view;
static bool s_banner;
static uint32_t s_life;
static double s_last_diff, s_last_net;
static int64_t s_last_epoch;
static char s_last_pool[80];

static void save_life(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) == ESP_OK) {
        esp_err_t e = nvs_set_u32(h, "blk_life", s_life);
        if (e == ESP_OK) e = nvs_commit(h);
        if (e != ESP_OK) ESP_LOGW(TAG, "Could not save lifetime block count");
        nvs_close(h);
    }
    if (s_lock) xSemaphoreGive(s_lock);
}

void block_found_init(void)
{
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "blk_life", &s_life);
        nvs_close(h);
    }
}

void block_found_note(double share_diff, double network_diff, const char *pool, const char *protocol)
{
    if (!block_core_is_candidate(share_diff, network_diff)) return;
    time_t now = time(NULL);
    int64_t epoch = now > 1700000000 ? (int64_t)now : 0;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    s_life++;
    s_banner = true;
    s_last_diff = share_diff;
    s_last_net = network_diff;
    s_last_epoch = epoch;
    snprintf(s_last_pool, sizeof(s_last_pool), "%s", pool ? pool : "");
    block_evt_post(&s_evt, false, BLOCK_TEST_MIN_S, share_diff, network_diff, epoch, s_last_pool);
    uint32_t life = s_life;
    if (s_lock) xSemaphoreGive(s_lock);
    save_life();
    event_log_record(EV_INFO, EV_CAT_POOL, "BLOCK FOUND on %s (%s): diff %.2f, network %.2f, lifetime %lu",
                     pool && pool[0] ? pool : "unknown pool", protocol ? protocol : "?",
                     share_diff, network_diff, (unsigned long)life);
    discord_alerts_notify_block(share_diff, network_diff, pool);
    ESP_LOGI(TAG, "Block candidate recorded, lifetime %lu", (unsigned long)life);
}

bool block_found_test(int seconds)
{
    seconds = block_core_clamp_test_s(seconds);
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_banner) {
        if (s_lock) xSemaphoreGive(s_lock);
        return false;
    }
    block_evt_post(&s_evt, true, seconds, 0, 0, 0, "TEST");
    if (s_lock) xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "Block Found test screen for %d s (not counted)", seconds);
    return true;
}

void block_found_dismiss(void)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    s_banner = false;
    /* Dismiss both real blocks and test screens; display state only. */
    s_view.seen_seq = s_evt.seq;
    s_view.until_us = 0;
    s_view.test_on = false;
    if (s_lock) xSemaphoreGive(s_lock);
}

bool block_found_banner(void)
{
    return s_banner;
}

uint32_t block_found_lifetime(void)
{
    return s_life;
}

void block_found_last(double *diff, double *net, int64_t *epoch, char *pool, size_t cap)
{
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    if (diff) *diff = s_last_diff;
    if (net) *net = s_last_net;
    if (epoch) *epoch = s_last_epoch;
    if (pool && cap) snprintf(pool, cap, "%s", s_last_pool);
    if (s_lock) xSemaphoreGive(s_lock);
}

bool block_found_screen_due(int64_t now_us, bool *test, double *diff, double *net, int64_t *epoch, char *pool, size_t cap)
{
    bool due;
    if (s_lock) xSemaphoreTake(s_lock, portMAX_DELAY);
    due = block_view_poll(&s_view, &s_evt, now_us, s_banner, NULL);
    if (test) *test = s_view.test_on;
    if (diff) *diff = s_view.diff;
    if (net) *net = s_view.net_diff;
    if (epoch) *epoch = s_view.epoch_s;
    if (pool && cap) snprintf(pool, cap, "%s", s_view.pool);
    if (s_lock) xSemaphoreGive(s_lock);
    return due;
}
