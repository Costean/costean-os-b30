#include "config_store.h"
#ifndef COSTEAN_HOST_TEST
#include "nvs.h"
#include "nvs_flash.h"

static uint32_t s_nvs_write_errors = 0;

uint32_t config_store_nvs_write_errors(void)
{
    return s_nvs_write_errors;
}
#include "esp_log.h"
#endif
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#ifndef COSTEAN_HOST_TEST
static const char *TAG = "config";
#define NVS_NS "costean_b30"
#endif

const char *config_store_proto_key(uint8_t proto)
{
    switch (proto) {
        case B30_PROTO_V1_TLS: return "v1_tls";
        case B30_PROTO_V2:     return "v2";
        default:               return "v1";
    }
}

const char *config_store_proto_badge(uint8_t proto)
{
    switch (proto) {
        case B30_PROTO_V1_TLS: return "V1Â·TLS";
        case B30_PROTO_V2:     return "V2";
        default:               return "V1";
    }
}

uint8_t config_store_proto_from_str(const char *s)
{
    if (!s) return B30_PROTO_V1;
    if (strcmp(s, "v1_tls") == 0 || strcmp(s, "v1+tls") == 0 || strcmp(s, "tls") == 0)
        return B30_PROTO_V1_TLS;
    if (strcmp(s, "v2") == 0 || strcmp(s, "sv2") == 0)
        return B30_PROTO_V2;
    return B30_PROTO_V1;
}

const char *config_store_encryption_label(const b30_pool_slot_t *slot)
{
    if (!slot) return "Plaintext";
    if (slot->protocol == B30_PROTO_V1_TLS) {
        return slot->tls_skip_verify ? "TLS (unverified)" : "TLS (verified)";
    }
    if (slot->protocol == B30_PROTO_V2) {
        if (slot->sv2_pubkey[0] != '\0') return "Noise NX (verified)";
        if (slot->sv2_allow_nokey) return "Noise NX (no key)";
        return "Noise NX (key missing)";
    }
    return "Plaintext";
}

static bool strncase_eq(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (!a[i] || tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return true;
}

bool config_store_strip_scheme(char *host, size_t cap, char *stripped_out, size_t stripped_cap)
{
    if (!host || cap == 0) return false;
    static const char *const prefixes[] = {
        "stratum+tcp://",
        "stratum+ssl://",
        "stratum+tls://",
        "stratum2+tcp://",
    };
    /* Trim leading whitespace */
    size_t lead = 0;
    while (host[lead] && isspace((unsigned char)host[lead])) lead++;
    if (lead > 0) {
        memmove(host, host + lead, strlen(host + lead) + 1);
    }
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t plen = strlen(prefixes[i]);
        if (strncase_eq(host, prefixes[i], plen)) {
            if (stripped_out && stripped_cap > 0) {
                snprintf(stripped_out, stripped_cap, "%s", prefixes[i]);
            }
            memmove(host, host + plen, strlen(host + plen) + 1);
            /* Trim trailing slash if someone pasted stratum+tcp://host/ */
            size_t len = strlen(host);
            while (len > 0 && (host[len - 1] == '/' || isspace((unsigned char)host[len - 1]))) {
                host[--len] = '\0';
            }
            return true;
        }
    }
    return false;
}

bool config_store_slot_configured(const b30_pool_slot_t *slot)
{
    return slot && slot->host[0] != '\0' && slot->port != 0 && slot->wallet[0] != '\0';
}

void config_store_sync_legacy(b30_config_t *cfg)
{
    if (!cfg) return;
    int p = (cfg->primary_slot >= 0 && cfg->primary_slot < B30_POOL_SLOTS) ? cfg->primary_slot : 0;
    const b30_pool_slot_t *ps = &cfg->slots[p];
    memcpy(cfg->pool_host, ps->host, sizeof(cfg->pool_host));
    cfg->pool_port = ps->port;
    memcpy(cfg->wallet, ps->wallet, sizeof(cfg->wallet));
    memcpy(cfg->pool_pass, ps->pass, sizeof(cfg->pool_pass));

    if (cfg->backup_slot >= 0 && cfg->backup_slot < B30_POOL_SLOTS && cfg->backup_slot != p) {
        const b30_pool_slot_t *bs = &cfg->slots[cfg->backup_slot];
        cfg->backup_enabled = (bs->host[0] != '\0');
        memcpy(cfg->backup_host, bs->host, sizeof(cfg->backup_host));
        cfg->backup_port = bs->port;
        memcpy(cfg->backup_wallet, bs->wallet, sizeof(cfg->backup_wallet));
        memcpy(cfg->backup_pass, bs->pass, sizeof(cfg->backup_pass));
    } else {
        cfg->backup_enabled = false;
        cfg->backup_host[0] = '\0';
        cfg->backup_port = 0;
        cfg->backup_wallet[0] = '\0';
        cfg->backup_pass[0] = '\0';
    }
}

void config_store_migrate_legacy(b30_config_t *cfg)
{
    if (!cfg) return;
    memset(cfg->slots, 0, sizeof(cfg->slots));
    snprintf(cfg->slots[0].label, sizeof(cfg->slots[0].label), "Slot 1");
    snprintf(cfg->slots[0].host, sizeof(cfg->slots[0].host), "%s",
             cfg->pool_host[0] ? cfg->pool_host : COSTEAN_DEFAULT_POOL_HOST);
    cfg->slots[0].port = cfg->pool_port ? cfg->pool_port : COSTEAN_DEFAULT_POOL_PORT;
    cfg->slots[0].protocol = B30_PROTO_V1;
    snprintf(cfg->slots[0].wallet, sizeof(cfg->slots[0].wallet), "%s", cfg->wallet);
    snprintf(cfg->slots[0].pass, sizeof(cfg->slots[0].pass), "%s",
             cfg->pool_pass[0] ? cfg->pool_pass : COSTEAN_DEFAULT_PASS);

    cfg->pool_mode = B30_POOL_MODE_SINGLE;
    cfg->primary_slot = 0;
    cfg->backup_slot = -1;
    cfg->split_slot_a = 0;
    cfg->split_slot_b = -1;
    cfg->split_pct_a = 50;

    if (cfg->backup_host[0] != '\0') {
        snprintf(cfg->slots[1].label, sizeof(cfg->slots[1].label), "Backup Pool");
        snprintf(cfg->slots[1].host, sizeof(cfg->slots[1].host), "%s", cfg->backup_host);
        cfg->slots[1].port = cfg->backup_port;
        cfg->slots[1].protocol = B30_PROTO_V1;
        snprintf(cfg->slots[1].wallet, sizeof(cfg->slots[1].wallet), "%s", cfg->backup_wallet);
        snprintf(cfg->slots[1].pass, sizeof(cfg->slots[1].pass), "%s",
                 cfg->backup_pass[0] ? cfg->backup_pass : COSTEAN_DEFAULT_PASS);
        if (cfg->backup_enabled) {
            cfg->backup_slot = 1;
        }
    }
    config_store_sync_legacy(cfg);
}


void config_store_profile_from_config(const b30_config_t *cfg, const char *name, b30_tune_profile_t *out)
{
    memset(out, 0, sizeof(*out));
    out->used = true;
    if (name) snprintf(out->name, sizeof(out->name), "%s", name);
    out->mode = cfg->tune_mode;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        out->board_volt_mv[c] = config_store_chain_volt_mv(cfg, c);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) out->chip_freq_mhz[c][i] = config_store_chip_freq(cfg, c, i);
    }
}

void config_store_apply_profile(b30_config_t *cfg, const b30_tune_profile_t *p)
{
    cfg->work_mode = B30_MODE_CUSTOM;
    cfg->tune_mode = p->mode <= 2 ? p->mode : 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cfg->chain_volt_mv[c] = p->board_volt_mv[c];
        uint32_t sum = 0;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            cfg->chip_freq_mhz[c][i] = p->chip_freq_mhz[c][i];
            sum += p->chip_freq_mhz[c][i];
        }
        cfg->chain_freq_mhz[c] = (uint16_t)(sum / B30_CHIPS_PER_CHAIN);
    }
    cfg->volt_mv = cfg->chain_volt_mv[0];
    cfg->freq_mhz = cfg->chip_freq_mhz[0][0];
    if (cfg->tune_mode == 1) cfg->freq_mhz = cfg->chain_freq_mhz[0];
    cfg->tune_independent = cfg->tune_mode != 0;
}

void config_store_defaults(b30_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    strncpy(cfg->pool_host, COSTEAN_DEFAULT_POOL_HOST, sizeof(cfg->pool_host) - 1);
    cfg->pool_port = COSTEAN_DEFAULT_POOL_PORT;
    strncpy(cfg->wallet, COSTEAN_DEFAULT_WALLET, sizeof(cfg->wallet) - 1);
    strncpy(cfg->pool_pass, COSTEAN_DEFAULT_PASS, sizeof(cfg->pool_pass) - 1);

    /* Slot 1 ships with public-pool.io:21496 (Stratum V1, blank wallet); Slots 2-4 empty */
    strncpy(cfg->slots[0].label, "Public Pool", sizeof(cfg->slots[0].label) - 1);
    strncpy(cfg->slots[0].host, COSTEAN_DEFAULT_POOL_HOST, sizeof(cfg->slots[0].host) - 1);
    cfg->slots[0].port = COSTEAN_DEFAULT_POOL_PORT;
    cfg->slots[0].protocol = B30_PROTO_V1;
    strncpy(cfg->slots[0].wallet, COSTEAN_DEFAULT_WALLET, sizeof(cfg->slots[0].wallet) - 1);
    strncpy(cfg->slots[0].pass, COSTEAN_DEFAULT_PASS, sizeof(cfg->slots[0].pass) - 1);

    cfg->pool_mode = B30_POOL_MODE_SINGLE;
    cfg->primary_slot = 0;
    cfg->backup_slot = -1;
    cfg->split_slot_a = 0;
    cfg->split_slot_b = -1;
    cfg->split_pct_a = 50;

    strncpy(cfg->hostname, "costean-b30", sizeof(cfg->hostname) - 1);
    cfg->eth_ip.dhcp = true;
    strncpy(cfg->eth_ip.netmask, "255.255.255.0", sizeof(cfg->eth_ip.netmask) - 1);
    strncpy(cfg->eth_ip.dns, "1.1.1.1", sizeof(cfg->eth_ip.dns) - 1);

    cfg->wifi_ip.dhcp = true;
    strncpy(cfg->wifi_ip.netmask, "255.255.255.0", sizeof(cfg->wifi_ip.netmask) - 1);
    strncpy(cfg->wifi_ip.dns, "1.1.1.1", sizeof(cfg->wifi_ip.dns) - 1);

    cfg->work_mode = B30_MODE_NORMAL;
    cfg->freq_mhz = B30_PRESET_NORMAL_FREQ;
    cfg->volt_mv = B30_PRESET_NORMAL_MV;

    cfg->fan_auto = true;
    cfg->fan_duty[0] = 80;
    cfg->fan_duty[1] = 80;
    cfg->target_temp_c = 55;
    cfg->lcd_brightness = 70;

    cfg->tune_independent = false;
    for (int i = 0; i < B30_CHAIN_COUNT; i++) {
        cfg->chain_freq_mhz[i] = B30_PRESET_NORMAL_FREQ;
        cfg->chain_volt_mv[i] = B30_PRESET_NORMAL_MV;
    }
    cfg->tune_mode = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cfg->chip_freq_mhz[c][i] = B30_PRESET_NORMAL_FREQ;
    cfg->volt_step_limit_mv = 50;
    memset(cfg->profiles, 0, sizeof(cfg->profiles));
    cfg->boot_default_set = false;
    memset(&cfg->boot_default, 0, sizeof(cfg->boot_default));
    cfg->lcd_dim_timeout_s = 60;
    cfg->lcd_rot_mode = 0;
    led_core_defaults(&cfg->led);
}

uint16_t config_store_chain_freq(const b30_config_t *cfg, int chain)
{
    if (cfg->tune_mode != 0 && chain >= 0 && chain < B30_CHAIN_COUNT) return cfg->chain_freq_mhz[chain];
    return cfg->freq_mhz;
}

uint16_t config_store_chip_freq(const b30_config_t *cfg, int chain, int chip)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return cfg->freq_mhz;
    if (cfg->tune_mode == 2) return cfg->chip_freq_mhz[chain][chip];
    if (cfg->tune_mode == 1) return cfg->chain_freq_mhz[chain];
    return cfg->chip_freq_mhz[0][chip];
}

void config_store_migrate_tuning(b30_config_t *cfg, bool tune_mode_present)
{
    if (!tune_mode_present) {
        /* Older saved settings: tune_independent chose synchronized or independent per board. */
        cfg->tune_mode = cfg->tune_independent ? 1 : 0;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            uint16_t f = (cfg->tune_independent || cfg->work_mode == B30_MODE_CUSTOM) ? cfg->chain_freq_mhz[c] : cfg->freq_mhz;
            if (!cfg->tune_independent) f = cfg->freq_mhz;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cfg->chip_freq_mhz[c][i] = f;
        }
    }
}

uint16_t config_store_chain_volt_mv(const b30_config_t *cfg, int chain)
{
    if (cfg->tune_independent && chain >= 0 && chain < B30_CHAIN_COUNT) return cfg->chain_volt_mv[chain];
    return cfg->volt_mv;
}

bool config_store_backup_active(const b30_config_t *cfg)
{
    if (!cfg) return false;
    if (cfg->backup_slot < 0 || cfg->backup_slot >= B30_POOL_SLOTS) return false;
    if (cfg->pool_mode == B30_POOL_MODE_SINGLE && cfg->backup_slot == cfg->primary_slot) return false;
    if (cfg->pool_mode == B30_POOL_MODE_SPLIT &&
        (cfg->backup_slot == cfg->split_slot_a || cfg->backup_slot == cfg->split_slot_b)) return false;
    return config_store_slot_configured(&cfg->slots[cfg->backup_slot]);
}

void config_store_clamp(b30_config_t *cfg)
{
    for (int i = 0; i < B30_POOL_SLOTS; i++) {
        b30_pool_slot_t *s = &cfg->slots[i];
        config_store_strip_scheme(s->host, sizeof(s->host), NULL, 0);
        if (s->protocol > B30_PROTO_V2) s->protocol = B30_PROTO_V1;
        if (s->host[0] == '\0') {
            s->port = 0;
            s->tls_skip_verify = false;
            s->sv2_allow_nokey = false;
        }
    }

    if (cfg->pool_mode > B30_POOL_MODE_SPLIT) cfg->pool_mode = B30_POOL_MODE_SINGLE;
    if (cfg->primary_slot < 0 || cfg->primary_slot >= B30_POOL_SLOTS) cfg->primary_slot = 0;
    if (cfg->backup_slot < -1 || cfg->backup_slot >= B30_POOL_SLOTS) cfg->backup_slot = -1;
    if (cfg->backup_slot >= 0 && cfg->slots[cfg->backup_slot].host[0] == '\0') cfg->backup_slot = -1;
    if (cfg->pool_mode == B30_POOL_MODE_SINGLE && cfg->backup_slot == cfg->primary_slot) cfg->backup_slot = -1;

    if (cfg->split_slot_a < 0 || cfg->split_slot_a >= B30_POOL_SLOTS) cfg->split_slot_a = 0;
    if (cfg->split_slot_b < -1 || cfg->split_slot_b >= B30_POOL_SLOTS) cfg->split_slot_b = -1;
    if (cfg->split_slot_b == cfg->split_slot_a) cfg->split_slot_b = -1;
    if (cfg->split_slot_b >= 0 && cfg->slots[cfg->split_slot_b].host[0] == '\0') cfg->split_slot_b = -1;
    if (cfg->split_pct_a < B30_SPLIT_MIN_PCT) cfg->split_pct_a = B30_SPLIT_MIN_PCT;
    if (cfg->split_pct_a > B30_SPLIT_MAX_PCT) cfg->split_pct_a = B30_SPLIT_MAX_PCT;

    config_store_sync_legacy(cfg);

    if (cfg->work_mode == B30_MODE_ECO) {
        cfg->freq_mhz = B30_PRESET_ECO_FREQ;
        cfg->volt_mv = B30_PRESET_ECO_MV;
    } else if (cfg->work_mode == B30_MODE_NORMAL) {
        cfg->freq_mhz = B30_PRESET_NORMAL_FREQ;
        cfg->volt_mv = B30_PRESET_NORMAL_MV;
    } else if (cfg->work_mode == B30_MODE_TURBO) {
        cfg->freq_mhz = B30_PRESET_TURBO_FREQ;
        cfg->volt_mv = B30_PRESET_TURBO_MV;
    } else {
        cfg->work_mode = B30_MODE_CUSTOM;
    }

    if (cfg->freq_mhz < B30_MIN_FREQ_MHZ) cfg->freq_mhz = B30_MIN_FREQ_MHZ;
    if (cfg->freq_mhz > B30_MAX_FREQ_MHZ) cfg->freq_mhz = B30_MAX_FREQ_MHZ;
    if (cfg->volt_mv < B30_MIN_VOLT_MV) cfg->volt_mv = B30_MIN_VOLT_MV;
    if (cfg->volt_mv > B30_MAX_VOLT_MV) cfg->volt_mv = B30_MAX_VOLT_MV;

    if (cfg->tune_mode > 2) cfg->tune_mode = 0;
    if (cfg->work_mode != B30_MODE_CUSTOM) cfg->tune_mode = 0;
    cfg->tune_independent = (cfg->tune_mode != 0);

    for (int i = 0; i < B30_CHAIN_COUNT; i++) {
        if (cfg->work_mode != B30_MODE_CUSTOM || cfg->tune_mode == 0) {
            cfg->chain_volt_mv[i] = cfg->volt_mv;
        }
        if (cfg->work_mode != B30_MODE_CUSTOM) {
            cfg->chain_freq_mhz[i] = cfg->freq_mhz;
        } else if (cfg->tune_mode == 0) {
            cfg->chain_freq_mhz[i] = cfg->freq_mhz;
        }
        if (cfg->chain_freq_mhz[i] < B30_MIN_FREQ_MHZ) cfg->chain_freq_mhz[i] = B30_MIN_FREQ_MHZ;
        if (cfg->chain_freq_mhz[i] > B30_MAX_FREQ_MHZ) cfg->chain_freq_mhz[i] = B30_MAX_FREQ_MHZ;
        if (cfg->chain_volt_mv[i] < B30_MIN_VOLT_MV) cfg->chain_volt_mv[i] = B30_MIN_VOLT_MV;
        if (cfg->chain_volt_mv[i] > B30_MAX_VOLT_MV) cfg->chain_volt_mv[i] = B30_MAX_VOLT_MV;
    }

    /* per-chip frequencies */
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            uint16_t *f = &cfg->chip_freq_mhz[c][i];
            if (cfg->work_mode != B30_MODE_CUSTOM) *f = cfg->freq_mhz;
            else if (cfg->tune_mode == 1) *f = cfg->chain_freq_mhz[c];
            if (*f < B30_MIN_FREQ_MHZ) *f = B30_MIN_FREQ_MHZ;
            if (*f > B30_MAX_FREQ_MHZ) *f = B30_MAX_FREQ_MHZ;
        }
    }
    if (cfg->tune_mode == 0 && cfg->work_mode == B30_MODE_CUSTOM) {
        /* Synchronized with per-chip offsets: Board 1 mirrors Board 0. */
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cfg->chip_freq_mhz[1][i] = cfg->chip_freq_mhz[0][i];
    }
    if (cfg->volt_step_limit_mv < 5) cfg->volt_step_limit_mv = 5;
    if (cfg->volt_step_limit_mv > 100) cfg->volt_step_limit_mv = 100;
    for (int p = 0; p < B30_TUNE_PROFILES; p++) {
        cfg->profiles[p].name[B30_PROFILE_NAME_LEN - 1] = '\0';
        if (cfg->profiles[p].mode > 2) cfg->profiles[p].mode = 0;
    }

    for (int i = 0; i < B30_CHAIN_COUNT; i++) {
        if (cfg->fan_duty[i] < 25) cfg->fan_duty[i] = 25;
        if (cfg->fan_duty[i] > 100) cfg->fan_duty[i] = 100;
    }
    if (cfg->target_temp_c < 35) cfg->target_temp_c = 35;
    if (cfg->target_temp_c > 75) cfg->target_temp_c = 75;
    if (cfg->lcd_brightness > 100) cfg->lcd_brightness = 100;
    if (cfg->lcd_dim_timeout_s != 0 && cfg->lcd_dim_timeout_s < 15) cfg->lcd_dim_timeout_s = 15;
    if (cfg->lcd_dim_timeout_s > 3600) cfg->lcd_dim_timeout_s = 3600;
    if (cfg->lcd_rot_mode > 4) cfg->lcd_rot_mode = 0;
    led_core_clamp(&cfg->led);
    if (cfg->hostname[0] == '\0') strncpy(cfg->hostname, "costean-b30", sizeof(cfg->hostname) - 1);
}

#ifndef COSTEAN_HOST_TEST

static void load_str(nvs_handle_t h, const char *key, char *dst, size_t cap)
{
    size_t len = cap;
    (void)nvs_get_str(h, key, dst, &len);
}

static void slot_key(char out[16], int i, const char *suffix)
{
    snprintf(out, 16, "s%d_%s", i, suffix);
}


static void prof_key(char out[16], const char *prefix, int i, const char *suffix)
{
    snprintf(out, 16, "%s%d_%s", prefix, i, suffix);
}

static void load_profile(nvs_handle_t h, const char *prefix, int i, b30_tune_profile_t *p)
{
    char k[16];
    uint8_t u8 = 0;
    uint16_t u16 = 0;
    prof_key(k, prefix, i, "use");
    if (nvs_get_u8(h, k, &u8) != ESP_OK) return;
    p->used = (u8 != 0);
    prof_key(k, prefix, i, "nm"); load_str(h, k, p->name, sizeof(p->name));
    prof_key(k, prefix, i, "md"); if (nvs_get_u8(h, k, &u8) == ESP_OK) p->mode = u8;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        char sfx[8];
        snprintf(sfx, sizeof(sfx), "v%d", c);
        prof_key(k, prefix, i, sfx);
        if (nvs_get_u16(h, k, &u16) == ESP_OK) p->board_volt_mv[c] = u16;
        for (int j = 0; j < B30_CHIPS_PER_CHAIN; j++) {
            snprintf(sfx, sizeof(sfx), "f%d%d", c, j);
            prof_key(k, prefix, i, sfx);
            if (nvs_get_u16(h, k, &u16) == ESP_OK) p->chip_freq_mhz[c][j] = u16;
        }
    }
}

static void save_profile(nvs_handle_t h, const char *prefix, int i, const b30_tune_profile_t *p)
{
    char k[16];
    prof_key(k, prefix, i, "use"); nvs_set_u8(h, k, p->used ? 1 : 0);
    if (!p->used) return;
    prof_key(k, prefix, i, "nm"); nvs_set_str(h, k, p->name);
    prof_key(k, prefix, i, "md"); nvs_set_u8(h, k, p->mode);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        char sfx[8];
        snprintf(sfx, sizeof(sfx), "v%d", c);
        prof_key(k, prefix, i, sfx); nvs_set_u16(h, k, p->board_volt_mv[c]);
        for (int j = 0; j < B30_CHIPS_PER_CHAIN; j++) {
            snprintf(sfx, sizeof(sfx), "f%d%d", c, j);
            prof_key(k, prefix, i, sfx); nvs_set_u16(h, k, p->chip_freq_mhz[c][j]);
        }
    }
}

esp_err_t config_store_load(b30_config_t *cfg)
{
    config_store_defaults(cfg);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        ESP_LOGI(TAG, "No saved NVS config; defaults active (Normal 600MHz/3.24V, public-pool.io)");
        return ESP_OK;
    }
    load_str(h, "pool_host", cfg->pool_host, sizeof(cfg->pool_host));
    load_str(h, "wallet", cfg->wallet, sizeof(cfg->wallet));
    load_str(h, "pool_pass", cfg->pool_pass, sizeof(cfg->pool_pass));
    load_str(h, "hostname", cfg->hostname, sizeof(cfg->hostname));
    load_str(h, "wifi_ssid", cfg->wifi_ssid, sizeof(cfg->wifi_ssid));
    load_str(h, "wifi_pass", cfg->wifi_pass, sizeof(cfg->wifi_pass));

    load_str(h, "eth_ip", cfg->eth_ip.ip, sizeof(cfg->eth_ip.ip));
    load_str(h, "eth_mask", cfg->eth_ip.netmask, sizeof(cfg->eth_ip.netmask));
    load_str(h, "eth_gw", cfg->eth_ip.gateway, sizeof(cfg->eth_ip.gateway));
    load_str(h, "eth_dns", cfg->eth_ip.dns, sizeof(cfg->eth_ip.dns));

    load_str(h, "w_ip", cfg->wifi_ip.ip, sizeof(cfg->wifi_ip.ip));
    load_str(h, "w_mask", cfg->wifi_ip.netmask, sizeof(cfg->wifi_ip.netmask));
    load_str(h, "w_gw", cfg->wifi_ip.gateway, sizeof(cfg->wifi_ip.gateway));
    load_str(h, "w_dns", cfg->wifi_ip.dns, sizeof(cfg->wifi_ip.dns));

    uint16_t u16 = 0;
    uint8_t u8 = 0;
    int8_t i8 = 0;
    if (nvs_get_u16(h, "pool_port", &u16) == ESP_OK) cfg->pool_port = u16;
    if (nvs_get_u8(h, "eth_dhcp", &u8) == ESP_OK) cfg->eth_ip.dhcp = (u8 != 0);
    if (nvs_get_u8(h, "w_dhcp", &u8) == ESP_OK) cfg->wifi_ip.dhcp = (u8 != 0);
    if (nvs_get_u8(h, "work_mode", &u8) == ESP_OK) cfg->work_mode = u8;
    if (nvs_get_u16(h, "freq_mhz", &u16) == ESP_OK) cfg->freq_mhz = u16;
    if (nvs_get_u16(h, "volt_mv", &u16) == ESP_OK) cfg->volt_mv = u16;
    if (nvs_get_u8(h, "fan_auto", &u8) == ESP_OK) cfg->fan_auto = (u8 != 0);
    if (nvs_get_u8(h, "fan_d0", &u8) == ESP_OK) cfg->fan_duty[0] = u8;
    if (nvs_get_u8(h, "fan_d1", &u8) == ESP_OK) cfg->fan_duty[1] = u8;
    if (nvs_get_u8(h, "tgt_temp", &u8) == ESP_OK) cfg->target_temp_c = u8;
    if (nvs_get_u8(h, "lcd_br", &u8) == ESP_OK) cfg->lcd_brightness = u8;
    if (nvs_get_u16(h, "lcd_dim", &u16) == ESP_OK) cfg->lcd_dim_timeout_s = u16;
    if (nvs_get_u8(h, "lcd_rot", &u8) == ESP_OK) cfg->lcd_rot_mode = u8;
    {
        uint32_t u32 = 0;
        if (nvs_get_u8(h, "led0_on", &u8) == ESP_OK) cfg->led.ch[0].enabled = (u8 != 0);
        if (nvs_get_u8(h, "led0_fx", &u8) == ESP_OK) cfg->led.ch[0].effect = u8;
        if (nvs_get_u32(h, "led0_rgb", &u32) == ESP_OK) {
            cfg->led.ch[0].r = (uint8_t)((u32 >> 16) & 0xFFU);
            cfg->led.ch[0].g = (uint8_t)((u32 >> 8) & 0xFFU);
            cfg->led.ch[0].b = (uint8_t)(u32 & 0xFFU);
        }
        if (nvs_get_u8(h, "led0_br", &u8) == ESP_OK) cfg->led.ch[0].brightness = u8;
        if (nvs_get_u8(h, "led_stby", &u8) == ESP_OK) cfg->led.off_in_standby = (u8 != 0);
        if (nvs_get_u8(h, "led_qon", &u8) == ESP_OK) cfg->led.quiet_enabled = (u8 != 0);
        if (nvs_get_u16(h, "led_qs", &u16) == ESP_OK) cfg->led.quiet_start_min = u16;
        if (nvs_get_u16(h, "led_qe", &u16) == ESP_OK) cfg->led.quiet_end_min = u16;
    }
    if (nvs_get_u8(h, "tune_ind", &u8) == ESP_OK) cfg->tune_independent = (u8 != 0);
    if (nvs_get_u16(h, "freq_c0", &u16) == ESP_OK) cfg->chain_freq_mhz[0] = u16;
    if (nvs_get_u16(h, "freq_c1", &u16) == ESP_OK) cfg->chain_freq_mhz[1] = u16;
    if (nvs_get_u16(h, "volt_c0", &u16) == ESP_OK) cfg->chain_volt_mv[0] = u16;
    if (nvs_get_u16(h, "volt_c1", &u16) == ESP_OK) cfg->chain_volt_mv[1] = u16;

    if (nvs_get_u8(h, "bk_en", &u8) == ESP_OK) cfg->backup_enabled = (u8 != 0);
    load_str(h, "bk_host", cfg->backup_host, sizeof(cfg->backup_host));
    if (nvs_get_u16(h, "bk_port", &u16) == ESP_OK) cfg->backup_port = u16;
    load_str(h, "bk_wallet", cfg->backup_wallet, sizeof(cfg->backup_wallet));
    load_str(h, "bk_pass", cfg->backup_pass, sizeof(cfg->backup_pass));

    uint8_t p_ver = 0;
    if (nvs_get_u8(h, "p_ver", &p_ver) == ESP_OK && p_ver >= 1) {
        if (nvs_get_u8(h, "p_mode", &u8) == ESP_OK) cfg->pool_mode = u8;
        if (nvs_get_i8(h, "p_prim", &i8) == ESP_OK) cfg->primary_slot = i8;
        if (nvs_get_i8(h, "p_bkp", &i8) == ESP_OK) cfg->backup_slot = i8;
        if (nvs_get_i8(h, "p_spa", &i8) == ESP_OK) cfg->split_slot_a = i8;
        if (nvs_get_i8(h, "p_spb", &i8) == ESP_OK) cfg->split_slot_b = i8;
        if (nvs_get_u8(h, "p_spct", &u8) == ESP_OK) cfg->split_pct_a = u8;

        for (int i = 0; i < B30_POOL_SLOTS; i++) {
            char k[16];
            b30_pool_slot_t *s = &cfg->slots[i];
            memset(s, 0, sizeof(*s));
            slot_key(k, i, "lbl"); load_str(h, k, s->label, sizeof(s->label));
            slot_key(k, i, "hst"); load_str(h, k, s->host, sizeof(s->host));
            slot_key(k, i, "prt"); if (nvs_get_u16(h, k, &u16) == ESP_OK) s->port = u16;
            slot_key(k, i, "pro"); if (nvs_get_u8(h, k, &u8) == ESP_OK) s->protocol = u8;
            slot_key(k, i, "tsk"); if (nvs_get_u8(h, k, &u8) == ESP_OK) s->tls_skip_verify = (u8 != 0);
            slot_key(k, i, "v2k"); load_str(h, k, s->sv2_pubkey, sizeof(s->sv2_pubkey));
            slot_key(k, i, "v2n"); if (nvs_get_u8(h, k, &u8) == ESP_OK) s->sv2_allow_nokey = (u8 != 0);
            slot_key(k, i, "wal"); load_str(h, k, s->wallet, sizeof(s->wallet));
            slot_key(k, i, "pas"); load_str(h, k, s->pass, sizeof(s->pass));
        }
    } else {
        ESP_LOGI(TAG, "Migrating legacy pool settings into 4-slot storage");
        config_store_migrate_legacy(cfg);
    }

    /* Chip Tuning fields (absent in older saved settings -> migrate) */
    bool tune_mode_present = (nvs_get_u8(h, "tune_mode", &u8) == ESP_OK);
    if (tune_mode_present) cfg->tune_mode = u8;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            char k[16];
            snprintf(k, sizeof(k), "cf_%d%d", c, i);
            if (nvs_get_u16(h, k, &u16) == ESP_OK) cfg->chip_freq_mhz[c][i] = u16;
        }
    }
    if (nvs_get_u8(h, "vstep", &u8) == ESP_OK) cfg->volt_step_limit_mv = u8;
    for (int p = 0; p < B30_TUNE_PROFILES; p++) load_profile(h, "tp", p, &cfg->profiles[p]);
    if (nvs_get_u8(h, "bd_set", &u8) == ESP_OK) cfg->boot_default_set = (u8 != 0);
    load_profile(h, "bd", 0, &cfg->boot_default);

    nvs_close(h);
    config_store_migrate_tuning(cfg, tune_mode_present);
    if (cfg->boot_default_set && cfg->boot_default.used) config_store_apply_profile(cfg, &cfg->boot_default);
    config_store_clamp(cfg);
    return ESP_OK;
}

esp_err_t config_store_save(const b30_config_t *in_cfg)
{
    b30_config_t cfg = *in_cfg;
    config_store_clamp(&cfg);

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) { s_nvs_write_errors++; return err; }

    nvs_set_str(h, "pool_host", cfg.pool_host);
    nvs_set_u16(h, "pool_port", cfg.pool_port);
    nvs_set_str(h, "wallet", cfg.wallet);
    nvs_set_str(h, "pool_pass", cfg.pool_pass);
    nvs_set_str(h, "hostname", cfg.hostname);
    nvs_set_str(h, "wifi_ssid", cfg.wifi_ssid);
    nvs_set_str(h, "wifi_pass", cfg.wifi_pass);

    nvs_set_u8(h, "eth_dhcp", cfg.eth_ip.dhcp ? 1 : 0);
    nvs_set_str(h, "eth_ip", cfg.eth_ip.ip);
    nvs_set_str(h, "eth_mask", cfg.eth_ip.netmask);
    nvs_set_str(h, "eth_gw", cfg.eth_ip.gateway);
    nvs_set_str(h, "eth_dns", cfg.eth_ip.dns);

    nvs_set_u8(h, "w_dhcp", cfg.wifi_ip.dhcp ? 1 : 0);
    nvs_set_str(h, "w_ip", cfg.wifi_ip.ip);
    nvs_set_str(h, "w_mask", cfg.wifi_ip.netmask);
    nvs_set_str(h, "w_gw", cfg.wifi_ip.gateway);
    nvs_set_str(h, "w_dns", cfg.wifi_ip.dns);

    nvs_set_u8(h, "work_mode", cfg.work_mode);
    nvs_set_u16(h, "freq_mhz", cfg.freq_mhz);
    nvs_set_u16(h, "volt_mv", cfg.volt_mv);
    nvs_set_u8(h, "fan_auto", cfg.fan_auto ? 1 : 0);
    nvs_set_u8(h, "fan_d0", cfg.fan_duty[0]);
    nvs_set_u8(h, "fan_d1", cfg.fan_duty[1]);
    nvs_set_u8(h, "tgt_temp", cfg.target_temp_c);
    nvs_set_u8(h, "lcd_br", cfg.lcd_brightness);
    nvs_set_u16(h, "lcd_dim", cfg.lcd_dim_timeout_s);
    nvs_set_u8(h, "lcd_rot", cfg.lcd_rot_mode);
    nvs_set_u8(h, "led0_on", cfg.led.ch[0].enabled ? 1 : 0);
    nvs_set_u8(h, "led0_fx", cfg.led.ch[0].effect);
    {
        uint32_t rgb = ((uint32_t)cfg.led.ch[0].r << 16) | ((uint32_t)cfg.led.ch[0].g << 8) | cfg.led.ch[0].b;
        nvs_set_u32(h, "led0_rgb", rgb);
    }
    nvs_set_u8(h, "led0_br", cfg.led.ch[0].brightness);
    nvs_set_u8(h, "led_stby", cfg.led.off_in_standby ? 1 : 0);
    nvs_set_u8(h, "led_qon", cfg.led.quiet_enabled ? 1 : 0);
    nvs_set_u16(h, "led_qs", cfg.led.quiet_start_min);
    nvs_set_u16(h, "led_qe", cfg.led.quiet_end_min);
    nvs_set_u8(h, "tune_ind", cfg.tune_independent ? 1 : 0);
    nvs_set_u16(h, "freq_c0", cfg.chain_freq_mhz[0]);
    nvs_set_u16(h, "freq_c1", cfg.chain_freq_mhz[1]);
    nvs_set_u16(h, "volt_c0", cfg.chain_volt_mv[0]);
    nvs_set_u16(h, "volt_c1", cfg.chain_volt_mv[1]);
    nvs_set_u8(h, "tune_mode", cfg.tune_mode);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            char k[16];
            snprintf(k, sizeof(k), "cf_%d%d", c, i);
            nvs_set_u16(h, k, cfg.chip_freq_mhz[c][i]);
        }
    }
    nvs_set_u8(h, "vstep", cfg.volt_step_limit_mv);
    for (int p = 0; p < B30_TUNE_PROFILES; p++) save_profile(h, "tp", p, &cfg.profiles[p]);
    nvs_set_u8(h, "bd_set", cfg.boot_default_set ? 1 : 0);
    save_profile(h, "bd", 0, &cfg.boot_default);

    esp_err_t bk = ESP_OK, e;
    e = nvs_set_u8(h, "bk_en", cfg.backup_enabled ? 1 : 0); if (e != ESP_OK) bk = e;
    e = nvs_set_str(h, "bk_host", cfg.backup_host); if (e != ESP_OK) bk = e;
    e = nvs_set_u16(h, "bk_port", cfg.backup_port); if (e != ESP_OK) bk = e;
    e = nvs_set_str(h, "bk_wallet", cfg.backup_wallet); if (e != ESP_OK) bk = e;
    e = nvs_set_str(h, "bk_pass", cfg.backup_pass); if (e != ESP_OK) bk = e;

    nvs_set_u8(h, "p_ver", 1);
    nvs_set_u8(h, "p_mode", cfg.pool_mode);
    nvs_set_i8(h, "p_prim", cfg.primary_slot);
    nvs_set_i8(h, "p_bkp", cfg.backup_slot);
    nvs_set_i8(h, "p_spa", cfg.split_slot_a);
    nvs_set_i8(h, "p_spb", cfg.split_slot_b);
    nvs_set_u8(h, "p_spct", cfg.split_pct_a);

    for (int i = 0; i < B30_POOL_SLOTS; i++) {
        char k[16];
        const b30_pool_slot_t *s = &cfg.slots[i];
        slot_key(k, i, "lbl"); e = nvs_set_str(h, k, s->label); if (e != ESP_OK) bk = e;
        slot_key(k, i, "hst"); e = nvs_set_str(h, k, s->host); if (e != ESP_OK) bk = e;
        slot_key(k, i, "prt"); e = nvs_set_u16(h, k, s->port); if (e != ESP_OK) bk = e;
        slot_key(k, i, "pro"); e = nvs_set_u8(h, k, s->protocol); if (e != ESP_OK) bk = e;
        slot_key(k, i, "tsk"); e = nvs_set_u8(h, k, s->tls_skip_verify ? 1 : 0); if (e != ESP_OK) bk = e;
        slot_key(k, i, "v2k"); e = nvs_set_str(h, k, s->sv2_pubkey); if (e != ESP_OK) bk = e;
        slot_key(k, i, "v2n"); e = nvs_set_u8(h, k, s->sv2_allow_nokey ? 1 : 0); if (e != ESP_OK) bk = e;
        slot_key(k, i, "wal"); e = nvs_set_str(h, k, s->wallet); if (e != ESP_OK) bk = e;
        slot_key(k, i, "pas"); e = nvs_set_str(h, k, s->pass); if (e != ESP_OK) bk = e;
    }

    err = nvs_commit(h);
    if (err == ESP_OK) err = bk;
    if (err != ESP_OK) s_nvs_write_errors++;
    nvs_close(h);
    return err;
}

esp_err_t config_store_factory_reset(b30_config_t *cfg)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_all(h);
        nvs_commit(h);
        nvs_close(h);
    }
    config_store_defaults(cfg);
    return ESP_OK;
}
#endif
