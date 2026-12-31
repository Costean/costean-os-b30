#pragma once
#include "config_store.h"
#include "tps546_b30.h"
#include "bm1373_chain.h"
#include "safety_ctrl.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

typedef struct {
    float total_hashrate_ths;
    float chain_hashrate_ths[B30_CHAIN_COUNT];
    float total_power_w;
    float efficiency_jth;
    float board_temp_c[B30_CHAIN_COUNT];
    uint16_t fan_rpm[B30_CHAIN_COUNT];
    uint8_t fan_duty[B30_CHAIN_COUNT];
    tps546_telemetry_t vcore[B30_CHAIN_COUNT];
    bm1373_chain_status_t chain[B30_CHAIN_COUNT];
    safety_fault_t fault;
    uint32_t uptime_s;
    float chip_hashrate_ths[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    float chip_nonce_rate[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN]; /* nonce responses per second */
} b30_runtime_state_t;

typedef void (*b30_apply_cfg_cb_t)(const b30_config_t *new_cfg);

esp_err_t web_server_start(b30_config_t *cfg, b30_runtime_state_t *rt, b30_apply_cfg_cb_t apply_cb);
