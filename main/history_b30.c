#include "history_b30.h"
#include "freertos/FreeRTOS.h"
#include <stdbool.h>
#include <string.h>

typedef struct {
    uint32_t uptime_s;
    uint16_t total_cghs;                  /* TH/s * 100 */
    uint16_t chain_cghs[B30_CHAIN_COUNT];
    uint16_t power_dw;                    /* W * 10 */
} hist_rec_t;

static hist_rec_t s_hist[B30_HIST_SAMPLES];
static size_t s_head = 0;
static size_t s_count = 0;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

static float s_sec_sum = 0.0f;     /* sum of 1 Hz samples within the current interval */
static float s_sec_chain[B30_CHAIN_COUNT];
static float s_sec_power = 0.0f;
static uint32_t s_sec_n = 0;

static float s_avg_ring[B30_AVG_WINDOW_S];
static uint32_t s_avg_head = 0;
static uint32_t s_avg_count = 0;
static double s_avg_sum = 0.0;

static uint16_t enc(float v, float scale)
{
    float x = v * scale;
    if (x < 0.0f) x = 0.0f;
    if (x > 65535.0f) x = 65535.0f;
    return (uint16_t)(x + 0.5f);
}

void history_b30_init(void)
{
    portENTER_CRITICAL(&s_mux);
    memset(s_hist, 0, sizeof(s_hist));
    s_head = s_count = 0;
    s_sec_sum = s_sec_power = 0.0f;
    memset(s_sec_chain, 0, sizeof(s_sec_chain));
    s_sec_n = 0;
    s_avg_head = s_avg_count = 0;
    s_avg_sum = 0.0;
    portEXIT_CRITICAL(&s_mux);
}

void history_b30_tick(uint32_t uptime_s, float total_ths, const float chain_ths[B30_CHAIN_COUNT], float power_w)
{
    portENTER_CRITICAL(&s_mux);
    /* rolling 1 h average of the 1 Hz readings */
    if (s_avg_count == B30_AVG_WINDOW_S) {
        s_avg_sum -= s_avg_ring[s_avg_head];
    } else {
        s_avg_count++;
    }
    s_avg_ring[s_avg_head] = total_ths;
    s_avg_sum += total_ths;
    s_avg_head = (s_avg_head + 1) % B30_AVG_WINDOW_S;

    s_sec_sum += total_ths;
    s_sec_power += power_w;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) s_sec_chain[c] += chain_ths[c];
    s_sec_n++;

    if (s_sec_n >= B30_HIST_INTERVAL_S) {
        hist_rec_t *r = &s_hist[s_head];
        r->uptime_s = uptime_s;
        r->total_cghs = enc(s_sec_sum / (float)s_sec_n, 100.0f);
        r->power_dw = enc(s_sec_power / (float)s_sec_n, 10.0f);
        for (int c = 0; c < B30_CHAIN_COUNT; c++) r->chain_cghs[c] = enc(s_sec_chain[c] / (float)s_sec_n, 100.0f);
        s_head = (s_head + 1) % B30_HIST_SAMPLES;
        if (s_count < B30_HIST_SAMPLES) s_count++;
        s_sec_sum = s_sec_power = 0.0f;
        memset(s_sec_chain, 0, sizeof(s_sec_chain));
        s_sec_n = 0;
    }
    portEXIT_CRITICAL(&s_mux);
}

float history_b30_avg_1h(void)
{
    portENTER_CRITICAL(&s_mux);
    float a = s_avg_count ? (float)(s_avg_sum / (double)s_avg_count) : 0.0f;
    portEXIT_CRITICAL(&s_mux);
    return a;
}

bool history_b30_has_samples(void)
{
    portENTER_CRITICAL(&s_mux);
    bool has = s_avg_count > 0;
    portEXIT_CRITICAL(&s_mux);
    return has;
}

size_t history_b30_copy(b30_hist_sample_t *out, size_t cap)
{
    if (!out || cap == 0) return 0;
    portENTER_CRITICAL(&s_mux);
    size_t n = s_count < cap ? s_count : cap;
    size_t start = (s_head + B30_HIST_SAMPLES - n) % B30_HIST_SAMPLES;
    for (size_t i = 0; i < n; i++) {
        const hist_rec_t *r = &s_hist[(start + i) % B30_HIST_SAMPLES];
        out[i].uptime_s = r->uptime_s;
        out[i].total_ths = r->total_cghs / 100.0f;
        out[i].power_w = r->power_dw / 10.0f;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) out[i].chain_ths[c] = r->chain_cghs[c] / 100.0f;
    }
    portEXIT_CRITICAL(&s_mux);
    return n;
}
