#pragma once
#include "bm1373_core.h"
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "pool_failover.h"
#include "pool_split.h"

typedef struct {
    int8_t slot_index;
    char label[32];
    char host[128];
    char worker[128];
    uint16_t port;
    uint8_t protocol;        /* b30_stratum_proto_t */
    bool tls_skip_verify;
    bool sv2_has_key;
    bool sv2_allow_nokey;
    double diff;
    uint32_t accepted;
    uint32_t rejected;
    uint8_t effective_pct;
    pf_state_t state;
    char error[64];
} stratum_pool_info_t;

typedef struct {
    bool connected;
    bool authorized;
    double pool_diff;
    double best_diff;
    uint32_t shares_accepted;
    uint32_t shares_rejected;
    uint32_t blocks_found;
    uint32_t jobs_received;
    char extranonce1[32];
    int extranonce2_size;
    uint32_t version_mask;
    double best_diff_alltime;       /* persisted in NVS across reboots */
    int64_t last_share_us;          /* esp_timer time of last accepted share, 0 = none */
    int64_t last_share_unix;        /* wall-clock time of last accepted share, 0 = clock not set */
    uint32_t reconnects;            /* pool disconnects since boot */
    uint8_t pool_mode;              /* b30_pool_mode_t: SINGLE or SPLIT */
    uint8_t split_pct_a;            /* configured split % for Leg A (5..95) */
    pool_failover_t fo;
    pool_split_t split;
    bool retaining_job;
    stratum_pool_info_t pools[3];   /* Single: [0]=Primary,[1]=Backup; Split: [0]=A,[1]=B,[2]=Backup */
} stratum_stats_t;

/* Pure C helpers (host-testable) */
bool stratum_hex_to_bytes(const char *hex, uint8_t *out, size_t out_len);
void stratum_bytes_to_hex(const uint8_t *in, size_t len, char *out_hex);
double stratum_hash_difficulty(const uint8_t hash32[32]);

#ifndef COSTEAN_HOST_TEST
#include "config_store.h"
#include "esp_err.h"

typedef void (*stratum_job_cb_t)(const bm1373_job_t *job);

esp_err_t stratum_v1_start(const b30_config_t *cfg, stratum_job_cb_t job_cb);
void stratum_v1_update_config(const b30_config_t *cfg);
void stratum_v1_on_nonce(int chain, const bm1373_rx_frame_t *frame);
void stratum_v1_get_stats(stratum_stats_t *out);
void stratum_v1_persist_best(void);
void stratum_v1_tick(void);
#endif
