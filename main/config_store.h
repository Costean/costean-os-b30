#pragma once
#include "board_b30.h"
#include "led_core.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#ifndef COSTEAN_HOST_TEST
#include "esp_err.h"
#endif

#define B30_POOL_SLOTS 4
#define B30_SPLIT_MIN_PCT 5
#define B30_SPLIT_MAX_PCT 95

typedef enum {
    B30_PROTO_V1 = 0,
    B30_PROTO_V1_TLS = 1,
    B30_PROTO_V2 = 2,
} b30_stratum_proto_t;

typedef enum {
    B30_POOL_MODE_SINGLE = 0,
    B30_POOL_MODE_SPLIT = 1,
} b30_pool_mode_t;

typedef struct {
    char label[32];
    char host[128];
    uint16_t port;
    uint8_t protocol;        /* b30_stratum_proto_t */
    bool tls_skip_verify;    /* V1+TLS: allow self-signed / skip verification (off by default) */
    char sv2_pubkey[64];     /* V2: base58check authority public key */
    bool sv2_allow_nokey;    /* V2: connect without authority key (off by default) */
    char wallet[128];
    char pass[64];
} b30_pool_slot_t;

#define B30_TUNE_PROFILES 5
#define B30_PROFILE_NAME_LEN 24

typedef struct {
    bool used;
    char name[B30_PROFILE_NAME_LEN];
    uint8_t mode;
    uint16_t board_volt_mv[B30_CHAIN_COUNT];
    uint16_t chip_freq_mhz[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
} b30_tune_profile_t;

typedef struct {
    bool dhcp;
    char ip[20];
    char netmask[20];
    char gateway[20];
    char dns[20];
} b30_ip_cfg_t;

typedef struct {
    /* Legacy primary/backup mirrors (kept in sync with active primary/backup slots) */
    char pool_host[128];
    uint16_t pool_port;
    char wallet[128];
    char pool_pass[64];

    char hostname[32];
    char wifi_ssid[64];
    char wifi_pass[64];
    b30_ip_cfg_t eth_ip;
    b30_ip_cfg_t wifi_ip;

    uint8_t work_mode;      /* b30_work_mode_t */
    uint16_t freq_mhz;      /* 300..800 */
    uint16_t volt_mv;       /* 2900..4200 */

    bool fan_auto;          /* true = PID auto, false = manual */
    uint8_t fan_duty[B30_CHAIN_COUNT]; /* 25..100% when manual */
    uint8_t target_temp_c;  /* PID target temp (35..75 C) */
    uint8_t lcd_brightness;    /* 0..100% */
    uint16_t lcd_dim_timeout_s;/* 0 = never dim, 15..3600 s (default 60) */
    uint8_t lcd_rot_mode;      /* 0=auto, 1=0, 2=90, 3=180, 4=270 */
    b30_led_cfg_t led;         /* ARGB lighting settings */

    /* Per-board tuning. Synchronized (default): both boards use freq_mhz / volt_mv.
     * Independent: board c uses chain_freq_mhz[c] / chain_volt_mv[c]. */
    bool tune_independent;
    uint16_t chain_freq_mhz[B30_CHAIN_COUNT];
    uint16_t chain_volt_mv[B30_CHAIN_COUNT];

    /* Chip Tuning. tune_mode: 0 synchronized (Board 1 follows Board 0),
     * 1 independent per board, 2 independent boards with per-chip frequency.
     * tune_independent mirrors (tune_mode != 0) for older clients. */
    uint8_t tune_mode;
    uint16_t chip_freq_mhz[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    uint8_t volt_step_limit_mv;   /* 5..100 mV max voltage change per ramp step */
    b30_tune_profile_t profiles[B30_TUNE_PROFILES];
    bool boot_default_set;        /* "Set as my default": tuning applied at boot */
    b30_tune_profile_t boot_default;

    /* Legacy backup mirrors */
    bool backup_enabled;
    char backup_host[128];
    uint16_t backup_port;
    char backup_wallet[128];
    char backup_pass[64];

    /* 4 saved pool slots & routing mode */
    b30_pool_slot_t slots[B30_POOL_SLOTS];
    uint8_t pool_mode;      /* b30_pool_mode_t: SINGLE or SPLIT */
    int8_t primary_slot;    /* 0..3 */
    int8_t backup_slot;     /* -1 = none, 0..3 */
    int8_t split_slot_a;    /* 0..3 */
    int8_t split_slot_b;    /* -1 = none, 0..3 */
    uint8_t split_pct_a;    /* 5..95 (%) for split_slot_a */
} b30_config_t;

const char *config_store_proto_key(uint8_t proto);
const char *config_store_proto_badge(uint8_t proto);
uint8_t config_store_proto_from_str(const char *s);
const char *config_store_encryption_label(const b30_pool_slot_t *slot);

/* Strip stratum+tcp://, stratum+ssl://, stratum+tls://, stratum2+tcp:// prefixes.
 * Returns true if a prefix was stripped, writing the stripped prefix to stripped_out if non-NULL. */
bool config_store_strip_scheme(char *host, size_t cap, char *stripped_out, size_t stripped_cap);

bool config_store_slot_configured(const b30_pool_slot_t *slot);
bool config_store_backup_active(const b30_config_t *cfg);
void config_store_sync_legacy(b30_config_t *cfg);
void config_store_migrate_legacy(b30_config_t *cfg);

/* Effective target for one board, honouring the synchronized/independent setting. */
uint16_t config_store_chain_freq(const b30_config_t *cfg, int chain);
/* effective set frequency of one chip, honouring the tuning mode. */
uint16_t config_store_chip_freq(const b30_config_t *cfg, int chain, int chip);
/* migrate tuning fields loaded from NVS. tune_mode_present=false for older saved settings. */
void config_store_migrate_tuning(b30_config_t *cfg, bool tune_mode_present);
/* Fill a profile from the effective tuning in cfg. */
void config_store_profile_from_config(const b30_config_t *cfg, const char *name, b30_tune_profile_t *out);
/* Copy a profile's tuning into cfg (work_mode becomes Custom). */
void config_store_apply_profile(b30_config_t *cfg, const b30_tune_profile_t *p);
uint16_t config_store_chain_volt_mv(const b30_config_t *cfg, int chain);

void config_store_defaults(b30_config_t *cfg);
void config_store_clamp(b30_config_t *cfg);

#ifndef COSTEAN_HOST_TEST
esp_err_t config_store_load(b30_config_t *cfg);
esp_err_t config_store_save(const b30_config_t *cfg);
esp_err_t config_store_factory_reset(b30_config_t *cfg);
#endif

/* number of failed settings writes to NVS since boot. */
uint32_t config_store_nvs_write_errors(void);
