#include "web_server.h"
#include "board_b30.h"
#include "log_ring.h"
#include "network_mgr.h"
#include "stratum_v1.h"
#include "tps546_b30.h"
#include "esp_http_server.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_log.h"
#include "cJSON.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>
#include <time.h>
#include "history_b30.h"
#include "config_store.h"
#include "pool_failover.h"
#include "pool_split.h"
#include "sv2_pubkey.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "driver/temperature_sensor.h"
#include "event_log.h"
#include "nvs.h"
#include "tune_mgr.h"
#include "chip_health.h"
#include "safe_start.h"
#include "chip_tuning.h"
#include "bm1373_chain.h"
#include "net_diag.h"
#include "block_found.h"
#include "discord_alerts.h"
#include "restart_report.h"
#include "limits.h"
#include "freertos/semphr.h"
#include "pool_test.h"
#include "standby_mgr.h"
#include "setup_mgr.h"
#include "net_core.h"
#include "setup_core.h"
#include "lcd_setup.h"
#include "lcd_st7789.h"
#include "led_core.h"
#include "led_strip_mgr.h"
#include "cst816_touch.h"
#include "sc7a20_accel.h"
#include <sys/socket.h>
#include <netinet/in.h>

/* Observed stock output: ~28.16 TH/s from 6 BM1373 at 740 MHz. */
#define B30_THS_PER_CHIP_MHZ (28.163f / (6.0f * 740.0f))

static temperature_sensor_handle_t s_tsens = NULL;
static void add_latency_status(cJSON *root, cJSON *jpool, const stratum_stats_t *st);

static float esp32_temp_c(bool *ok)
{
    float t = 0.0f;
    *ok = false;
    if (!s_tsens) {
        temperature_sensor_config_t tc = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
        if (temperature_sensor_install(&tc, &s_tsens) != ESP_OK) { s_tsens = NULL; return 0.0f; }
        if (temperature_sensor_enable(s_tsens) != ESP_OK) { s_tsens = NULL; return 0.0f; }
    }
    if (temperature_sensor_get_celsius(s_tsens, &t) == ESP_OK) *ok = true;
    return t;
}

static const char *reset_reason_name(esp_reset_reason_t r)
{
    switch (r) {
        case ESP_RST_POWERON: return "Power-on";
        case ESP_RST_EXT: return "External reset pin";
        case ESP_RST_SW: return "Software restart";
        case ESP_RST_PANIC: return "Software panic";
        case ESP_RST_INT_WDT: return "Interrupt watchdog";
        case ESP_RST_TASK_WDT: return "Task watchdog";
        case ESP_RST_WDT: return "Other watchdog";
        case ESP_RST_DEEPSLEEP: return "Deep sleep wake";
        case ESP_RST_BROWNOUT: return "Brownout";
        case ESP_RST_SDIO: return "SDIO";
        case ESP_RST_USB: return "USB";
        case ESP_RST_JTAG: return "JTAG";
        default: return "Unknown";
    }
}

static const char *mode_label(uint8_t m)
{
    switch (m) {
        case B30_MODE_ECO: return "Eco";
        case B30_MODE_NORMAL: return "Normal";
        case B30_MODE_TURBO: return "Turbo";
        default: return "Custom";
    }
}

static void short_worker(const char *w, char *out, size_t cap)
{
    if (!cap) return;
    size_t n = strlen(w);
    const char *dot = strchr(w, '.');
    size_t addr_len = dot ? (size_t)(dot - w) : n;
    if (n == 0 || addr_len <= 14) {
        const char *src = n ? w : "(wallet not set)";
        size_t len = strlen(src);
        if (len >= cap) len = cap - 1;
        memcpy(out, src, len);
        out[len] = '\0';
        return;
    }
    size_t pos = 0;
    const char *parts[] = { w, "…", w + addr_len - 4, dot ? dot : "" };
    size_t lens[] = { 6, strlen("…"), 4, dot ? strlen(dot) : 0 };
    for (int i = 0; i < 4; i++) {
        size_t len = lens[i];
        if (len > cap - 1 - pos) len = cap - 1 - pos;
        memcpy(out + pos, parts[i], len);
        pos += len;
    }
    out[pos] = '\0';
}


static const char *pool_enc_label(const stratum_pool_info_t *pi)
{
    if (pi->protocol == B30_PROTO_V1_TLS) return pi->tls_skip_verify ? "TLS (unverified)" : "TLS (verified)";
    if (pi->protocol == B30_PROTO_V2) {
        if (pi->sv2_has_key) return "Noise NX (verified)";
        if (pi->sv2_allow_nokey) return "Noise NX (no key)";
        return "Noise NX (key missing)";
    }
    return "Plaintext";
}

static void add_pool_status_obj(cJSON *o, const char *role, const stratum_pool_info_t *pi,
                                bool is_active, bool is_standby, bool is_recovering)
{
    char worker[128];
    short_worker(pi->worker, worker, sizeof(worker));
    cJSON_AddStringToObject(o, "role", role);
    cJSON_AddNumberToObject(o, "slot", pi->slot_index);
    cJSON_AddStringToObject(o, "label", pi->label);
    cJSON_AddStringToObject(o, "state", pf_state_name(pi->state));
    cJSON_AddStringToObject(o, "host", pi->host);
    cJSON_AddNumberToObject(o, "port", pi->port);
    cJSON_AddStringToObject(o, "worker", worker);
    cJSON_AddStringToObject(o, "protocol", config_store_proto_key(pi->protocol));
    cJSON_AddStringToObject(o, "protocol_badge", config_store_proto_badge(pi->protocol));
    cJSON_AddStringToObject(o, "encryption", pool_enc_label(pi));
    cJSON_AddBoolToObject(o, "tls_skip_verify", pi->tls_skip_verify);
    cJSON_AddBoolToObject(o, "sv2_has_key", pi->sv2_has_key);
    cJSON_AddBoolToObject(o, "sv2_allow_nokey", pi->sv2_allow_nokey);
    cJSON_AddNumberToObject(o, "diff", pi->diff);
    cJSON_AddNumberToObject(o, "effective_pct", pi->effective_pct);
    cJSON_AddBoolToObject(o, "active", is_active);
    cJSON_AddBoolToObject(o, "standby", is_standby);
    cJSON_AddBoolToObject(o, "recovering", is_recovering);
    cJSON_AddNumberToObject(o, "accepted", pi->accepted);
    cJSON_AddNumberToObject(o, "rejected", pi->rejected);
    cJSON_AddStringToObject(o, "error", pi->error);
}

static const char *TAG = "web_srv";

extern const uint8_t web_ui_html_start[] asm("_binary_web_ui_html_start");
extern const uint8_t web_ui_html_end[]   asm("_binary_web_ui_html_end");
extern const uint8_t setup_page_html_start[] asm("_binary_setup_page_html_start");
extern const uint8_t setup_page_html_end[]   asm("_binary_setup_page_html_end");

static b30_config_t *s_cfg = NULL;
static b30_runtime_state_t *s_rt = NULL;
static b30_apply_cfg_cb_t s_apply_cb = NULL;

static void add_standby_status(cJSON *root);

static esp_err_t handle_index(httpd_req_t *req)
{
    size_t len = (size_t)(web_ui_html_end - web_ui_html_start);
    if (len > 0 && web_ui_html_start[len - 1] == '\0') len--;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, (const char *)web_ui_html_start, (ssize_t)len);
}

static cJSON *temp_json(bool valid, float t)
{
    return valid ? cJSON_CreateNumber(t) : cJSON_CreateNull();
}

static void add_temp_json(cJSON *obj, const char *key, bool valid, float t)
{
    if (valid) cJSON_AddNumberToObject(obj, key, t);
    else cJSON_AddNullToObject(obj, key);
}

static bool any_rail_enabled(void)
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) if (s_rt->vcore[c].enabled) return true;
    return false;
}

static esp_err_t handle_status(httpd_req_t *req)
{
    b30_net_status_t net;
    stratum_stats_t st;
    network_mgr_get_status(&net);
    stratum_v1_get_stats(&st);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw_name", COSTEAN_FW_NAME);
    cJSON_AddStringToObject(root, "fw_version", COSTEAN_FW_VERSION);
    cJSON_AddStringToObject(root, "model", COSTEAN_DEVICE_MODEL);
    cJSON_AddStringToObject(root, "asic", COSTEAN_ASIC_NAME);
    cJSON_AddNumberToObject(root, "uptime_s", s_rt->uptime_s);
    cJSON_AddNumberToObject(root, "hashrate_ths", s_rt->total_hashrate_ths);
    cJSON_AddNumberToObject(root, "power_w", s_rt->total_power_w);
    bool any_live = false;
    float expected = 0.0f;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bool live = ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled);
        if (live) any_live = true;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
            expected += ss_expected_ths(live, (float)config_store_chip_freq(s_cfg, c, i) * B30_THS_PER_CHIP_MHZ);
    }
    cJSON_AddNumberToObject(root, "efficiency_jth", ss_efficiency_jth(any_live, s_rt->total_power_w, s_rt->total_hashrate_ths));
    if (history_b30_has_samples()) cJSON_AddNumberToObject(root, "hashrate_1h_ths", history_b30_avg_1h());
    else cJSON_AddNullToObject(root, "hashrate_1h_ths");
    cJSON_AddStringToObject(root, "tune_mode", chip_tuning_mode_key(s_cfg->tune_mode));
    cJSON_AddNumberToObject(root, "expected_ths", expected);
    cJSON_AddNumberToObject(root, "work_mode", s_cfg->work_mode);
    cJSON_AddStringToObject(root, "work_mode_name", mode_label(s_cfg->work_mode));
    cJSON_AddBoolToObject(root, "tune_independent", s_cfg->tune_independent);
    cJSON_AddNumberToObject(root, "freq_mhz", s_cfg->freq_mhz);
    cJSON_AddNumberToObject(root, "volt_mv", s_cfg->volt_mv);
    cJSON_AddBoolToObject(root, "fan_auto", s_cfg->fan_auto);
    cJSON_AddNumberToObject(root, "target_temp_c", s_cfg->target_temp_c);
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_free_heap", esp_get_minimum_free_heap_size());
    cJSON_AddStringToObject(root, "reset_reason", reset_reason_name(esp_reset_reason()));
    bool tok = false;
    float esp_t = esp32_temp_c(&tok);
    if (tok) cJSON_AddNumberToObject(root, "esp_temp_c", esp_t); else cJSON_AddNullToObject(root, "esp_temp_c");
    time_t wall = time(NULL);
    cJSON_AddNumberToObject(root, "time_unix", wall > 1700000000 ? (double)wall : 0);

    const char *health, *health_detail = "";
    if (s_rt->fault != SAFETY_OK) { health = "safety"; health_detail = safety_fault_name(s_rt->fault); }
    else if (!st.connected || !st.authorized) { health = "pool_down"; health_detail = (s_cfg->wallet[0] || config_store_backup_active(s_cfg)) ? "Pool not connected" : "Wallet not set"; }
    else if (s_rt->uptime_s < 180 || (expected > 0 && s_rt->total_hashrate_ths < 0.5f * expected)) { health = "warming"; }
    else { health = "mining"; }
    cJSON_AddStringToObject(root, "health", health);
    cJSON_AddStringToObject(root, "health_detail", health_detail);

    float vin = 0.0f; int vinn = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) if (s_rt->vcore[c].vin_v > 1.0f) { vin += s_rt->vcore[c].vin_v; vinn++; }
    cJSON_AddNumberToObject(root, "input_voltage", vinn ? vin / vinn : 0.0f);
    cJSON_AddBoolToObject(root, "fault_active", s_rt->fault != SAFETY_OK);
    cJSON_AddStringToObject(root, "fault_reason", safety_fault_name(s_rt->fault));

    const esp_partition_t *running = esp_ota_get_running_partition();
    cJSON_AddStringToObject(root, "partition", running ? running->label : "unknown");

    cJSON *jnet = cJSON_AddObjectToObject(root, "network");
    cJSON_AddStringToObject(jnet, "hostname", net.hostname);
    cJSON_AddBoolToObject(jnet, "eth_up", net.eth_link_up);
    cJSON_AddStringToObject(jnet, "eth_ip", net.eth_ip);
    cJSON_AddBoolToObject(jnet, "wifi_up", net.wifi_connected);
    cJSON_AddStringToObject(jnet, "wifi_ip", net.wifi_ip);
    cJSON_AddBoolToObject(jnet, "ap_active", net.ap_active);

    bool is_split = (st.pool_mode == B30_POOL_MODE_SPLIT);
    int active = is_split ? 0 : (st.fo.active == PF_BACKUP ? PF_BACKUP : PF_PRIMARY);
    const char *active_host = s_cfg->pool_host;
    uint16_t active_port = s_cfg->pool_port;
    const char *active_user = s_cfg->wallet;
    if (st.pools[active].host[0]) {
        active_host = st.pools[active].host;
        active_port = st.pools[active].port;
        active_user = st.pools[active].worker;
    }
    cJSON *jpool = cJSON_AddObjectToObject(root, "pool");
    cJSON_AddStringToObject(root, "pool_mode", is_split ? "split" : "single");
    cJSON_AddStringToObject(jpool, "mode", is_split ? "split" : "single");
    cJSON_AddNumberToObject(jpool, "split_pct_a", st.split_pct_a);
    cJSON_AddNumberToObject(jpool, "split_pct_b", 100 - st.split_pct_a);
    cJSON_AddStringToObject(jpool, "host", active_host);
    cJSON_AddNumberToObject(jpool, "port", active_port);
    cJSON_AddStringToObject(jpool, "protocol", config_store_proto_key(st.pools[active].protocol));
    cJSON_AddStringToObject(jpool, "protocol_badge", config_store_proto_badge(st.pools[active].protocol));
    cJSON_AddStringToObject(jpool, "encryption", pool_enc_label(&st.pools[active]));
    cJSON_AddStringToObject(root, "active_pool", is_split ? "split" : pf_name(active));
    cJSON_AddStringToObject(jpool, "active_pool", is_split ? "split" : pf_name(active));
    uint32_t fo_cnt = is_split ? st.split.failover_count : st.fo.failover_count;
    cJSON_AddNumberToObject(jpool, "failover_count", fo_cnt);
    cJSON_AddNumberToObject(jpool, "switch_count", st.fo.switch_count);
    cJSON_AddNumberToObject(jpool, "last_switch_unix", (double)st.fo.last_switch_unix);
    if (st.fo.switch_count) {
        cJSON_AddNumberToObject(jpool, "last_switch_uptime_s", (double)(st.fo.last_switch_ms / 1000));
        cJSON_AddNumberToObject(jpool, "last_switch_age_s", (double)((esp_timer_get_time() / 1000 - st.fo.last_switch_ms) / 1000));
    } else {
        cJSON_AddNullToObject(jpool, "last_switch_uptime_s");
        cJSON_AddNullToObject(jpool, "last_switch_age_s");
    }
    cJSON_AddNumberToObject(root, "failover_count", fo_cnt);
    cJSON_AddNumberToObject(root, "last_switch_unix", (double)st.fo.last_switch_unix);
    cJSON_AddBoolToObject(jpool, "retaining_job", st.retaining_job && s_rt->fault == SAFETY_OK);
    cJSON_AddBoolToObject(jpool, "all_down", is_split ? st.split.outage : st.fo.outage);
    cJSON_AddNumberToObject(jpool, "recovery_probes", st.fo.good_probes);
    cJSON_AddNumberToObject(jpool, "recovery_probes_required", PF_PROBES_REQUIRED);
    cJSON_AddNumberToObject(jpool, "probe_interval_s", PF_PROBE_INTERVAL_S);
    cJSON *jpools = cJSON_AddObjectToObject(root, "pools");
    if (is_split) {
        static const char *const roles[3] = { "split_a", "split_b", "backup" };
        for (int i = 0; i < 3; i++) {
            cJSON *o = cJSON_AddObjectToObject(jpools, roles[i]);
            bool is_act = (st.pools[i].state == PF_ST_CONNECTED && st.pools[i].effective_pct > 0);
            bool is_stby = (i == 2 && st.pools[i].slot_index >= 0 && !ps_backup_needed(&st.split));
            add_pool_status_obj(o, roles[i], &st.pools[i], is_act, is_stby, false);
        }
    } else {
        for (int i = 0; i < 2; i++) {
            cJSON *o = cJSON_AddObjectToObject(jpools, pf_name(i));
            stratum_pool_info_t pi = st.pools[i];
            if (!pi.host[0] && i == PF_PRIMARY) {
                snprintf(pi.host, sizeof(pi.host), "%s", s_cfg->pool_host);
                snprintf(pi.worker, sizeof(pi.worker), "%s", s_cfg->wallet);
                pi.port = s_cfg->pool_port;
                if (!s_cfg->wallet[0]) pi.state = PF_ST_DISABLED;
            }
            bool is_act = (active == i && pi.state != PF_ST_DISABLED);
            bool is_stby = (i == PF_BACKUP && active == PF_PRIMARY &&
                            st.fo.backup_enabled && pi.state == PF_ST_PROBING);
            bool is_rec = (i == PF_PRIMARY && active == PF_BACKUP && st.fo.good_probes > 0);
            add_pool_status_obj(o, pf_name(i), &pi, is_act, is_stby, is_rec);
        }
    }
    cJSON_AddBoolToObject(jpool, "connected", st.connected);
    cJSON_AddBoolToObject(jpool, "authorized", st.authorized);
    cJSON_AddNumberToObject(jpool, "diff", st.pool_diff);
    cJSON_AddNumberToObject(jpool, "best_diff", st.best_diff);
    cJSON_AddNumberToObject(jpool, "accepted", st.shares_accepted);
    cJSON_AddNumberToObject(jpool, "rejected", st.shares_rejected);
    cJSON_AddNumberToObject(jpool, "blocks", block_found_lifetime());
    cJSON_AddNumberToObject(jpool, "blocks_session", st.blocks_found);
    {
        cJSON *jb = cJSON_AddObjectToObject(root, "block");
        cJSON_AddBoolToObject(jb, "pending", block_found_banner());
        cJSON_AddNumberToObject(jb, "lifetime", block_found_lifetime());
        double bd=0, bn=0; int64_t be=0; char bp[80];
        block_found_last(&bd, &bn, &be, bp, sizeof(bp));
        cJSON_AddNumberToObject(jb, "diff", bd);
        cJSON_AddNumberToObject(jb, "network_diff", bn);
        cJSON_AddNumberToObject(jb, "epoch_s", (double)be);
        cJSON_AddStringToObject(jb, "pool", bp);
    }
    cJSON_AddStringToObject(root, "last_restart", restart_report_short_reason());
    add_standby_status(root);
    char wk[128];
    short_worker(active_user, wk, sizeof(wk));
    cJSON_AddStringToObject(jpool, "worker", wk);
    cJSON_AddBoolToObject(jpool, "wallet_set", active_user[0] != '\0');
    cJSON_AddNumberToObject(jpool, "best_diff_alltime", st.best_diff_alltime > st.best_diff ? st.best_diff_alltime : st.best_diff);
    uint32_t tot_sh = st.shares_accepted + st.shares_rejected;
    cJSON_AddNumberToObject(jpool, "reject_pct", tot_sh ? (double)st.shares_rejected * 100.0 / tot_sh : 0.0);
    cJSON_AddNumberToObject(jpool, "reconnects", st.reconnects);
    if (st.last_share_us > 0) {
        cJSON_AddNumberToObject(jpool, "last_share_age_s", (double)((esp_timer_get_time() - st.last_share_us) / 1000000LL));
    } else {
        cJSON_AddNullToObject(jpool, "last_share_age_s");
    }
    cJSON_AddNumberToObject(jpool, "last_share_unix", (double)st.last_share_unix);
    add_latency_status(root, jpool, &st);

    {
        static const char *const kw[] = {
            "EMERGENCY", "SHUTDOWN", "safety", "Safety", "fault", "Fault",
            "Pool switch", "Pools unavailable", "Primary health check", "Pool settings changed",
            "Connected to", "Disconnected", "Connect failed", "DNS lookup", "Authorize",
            "Settings applied", "BLOCK FOUND", "Share rejected", "==="
        };
        char ev[1400];
        log_ring_recent_events(ev, sizeof(ev), 5, kw, sizeof(kw) / sizeof(kw[0]));
        cJSON *jev = cJSON_AddArrayToObject(root, "events");
        char *save = NULL;
        for (char *ln = strtok_r(ev, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
            cJSON_AddItemToArray(jev, cJSON_CreateString(ln));
        }
    }

    cJSON *jchains = cJSON_AddArrayToObject(root, "chains");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON *jc = cJSON_CreateObject();
        cJSON_AddNumberToObject(jc, "id", c);
        cJSON_AddNumberToObject(jc, "chips", s_rt->chain[c].detected_chips);
        cJSON_AddNumberToObject(jc, "freq_mhz", s_rt->chain[c].freq_mhz);
        cJSON_AddNumberToObject(jc, "hashrate_ths", s_rt->chain_hashrate_ths[c]);
        cJSON_AddNumberToObject(jc, "board_temp_c", s_rt->board_temp_c[c]);
        cJSON_AddNumberToObject(jc, "vr_temp_c", s_rt->vcore[c].temp_c);
        cJSON_AddNumberToObject(jc, "vin_v", s_rt->vcore[c].vin_v);
        cJSON_AddNumberToObject(jc, "vout_v", s_rt->vcore[c].vout_v);
        cJSON_AddNumberToObject(jc, "iout_a", s_rt->vcore[c].iout_a);
        cJSON_AddNumberToObject(jc, "power_w", s_rt->vcore[c].power_w);
        cJSON_AddNumberToObject(jc, "fan_rpm", s_rt->fan_rpm[c]);
        cJSON_AddNumberToObject(jc, "fan_duty", s_rt->fan_duty[c]);
        cJSON_AddNumberToObject(jc, "set_freq_mhz", config_store_chain_freq(s_cfg, c));
        cJSON_AddNumberToObject(jc, "set_volt_mv", config_store_chain_volt_mv(s_cfg, c));
        cJSON_AddBoolToObject(jc, "rail_enabled", s_rt->vcore[c].enabled);
        cJSON_AddBoolToObject(jc, "initialized", s_rt->chain[c].initialized);
        cJSON_AddNumberToObject(jc, "bad_crc_frames", s_rt->chain[c].bad_crc_frames);
        bool live = ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled);
        float bexp = 0.0f;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) bexp += (float)config_store_chip_freq(s_cfg, c, i) * B30_THS_PER_CHIP_MHZ;
        cJSON_AddNumberToObject(jc, "expected_ths", ss_expected_ths(live, bexp));
        cJSON_AddNumberToObject(jc, "efficiency_jth", ss_efficiency_jth(live, s_rt->vcore[c].power_w, s_rt->chain_hashrate_ths[c]));
        chip_temp_view_t tv;
        bm1373_chain_get_temps(c, &tv);
        cJSON *jchips = cJSON_AddArrayToObject(jc, "chip_stats");
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            cJSON *jch = cJSON_CreateObject();
            cJSON_AddNumberToObject(jch, "index", c * B30_CHIPS_PER_CHAIN + i);
            cJSON_AddNumberToObject(jch, "address", i * B30_CHIP_ADDR_STRIDE);
            cJSON_AddNumberToObject(jch, "set_freq_mhz", config_store_chip_freq(s_cfg, c, i));
            add_temp_json(jch, "temp_c", tv.chip_valid[i], tv.display_c[i]);
            cJSON_AddBoolToObject(jch, "temp_valid", tv.chip_valid[i]);
            cJSON_AddNumberToObject(jch, "hashrate_ths", s_rt->chip_hashrate_ths[c][i]);
            cJSON_AddNumberToObject(jch, "nonce_rate", s_rt->chip_nonce_rate[c][i]);
            cJSON_AddNumberToObject(jch, "nonces", s_rt->chain[c].chip_nonces[i]);
            cJSON_AddNumberToObject(jch, "checked", s_rt->chain[c].chip_checked[i]);
            cJSON_AddNumberToObject(jch, "hw_errors", s_rt->chain[c].chip_hw_errors[i]);
            uint32_t ck = s_rt->chain[c].chip_checked[i];
            cJSON_AddNumberToObject(jch, "hw_error_pct", ck ? (double)s_rt->chain[c].chip_hw_errors[i] * 100.0 / ck : 0.0);
            cJSON_AddItemToArray(jchips, jch);
        }
        cJSON *jct = cJSON_AddArrayToObject(jc, "chip_temps");
        cJSON *jcv = cJSON_AddArrayToObject(jc, "chip_temp_valid");
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            cJSON_AddItemToArray(jct, temp_json(tv.chip_valid[i], tv.display_c[i]));
            cJSON_AddItemToArray(jcv, cJSON_CreateBool(tv.chip_valid[i]));
        }
        cJSON_AddBoolToObject(jc, "chip_temps_valid", tv.valid);
        add_temp_json(jc, "max_chip_temp_c", tv.valid, tv.display_max_c);
        add_temp_json(jc, "max_chip_temp_latest_c", tv.valid, tv.max_c);
        cJSON_AddItemToArray(jchains, jc);
    }
    {
        /* Flat, nullable values for Home Assistant REST sensors. */
        cJSON *ha = cJSON_AddObjectToObject(root, "home_assistant");
        bool any = false;
        float hottest = 0.0f;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            chip_temp_view_t tv;
            bm1373_chain_get_temps(c, &tv);
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                char key[32];
                snprintf(key, sizeof(key), "board%d_chip%d_temp_c", c, i);
                add_temp_json(ha, key, tv.chip_valid[i], tv.display_c[i]);
            }
            if (tv.valid && (!any || tv.max_c > hottest)) { hottest = tv.max_c; any = true; }
        }
        add_temp_json(ha, "max_chip_temp_c", any, hottest);
        cJSON_AddBoolToObject(ha, "chip_temps_valid", any);
        cJSON_AddNumberToObject(ha, "chip_temp_limit_c", B30_MAX_CHIP_TEMP_C);
        cJSON_AddStringToObject(ha, "temperature_unit", "°C");
        add_temp_json(root, "max_chip_temp_c", any, hottest);
        cJSON_AddBoolToObject(root, "chip_temps_valid", any);
    }


    {
        /* safe start */
        cJSON *ssj = cJSON_AddObjectToObject(root, "safe_start");
        bool allowed = safe_start_hashing_allowed();
        cJSON_AddBoolToObject(ssj, "hashing_allowed", allowed);
        cJSON_AddBoolToObject(ssj, "active", !allowed);
        cJSON_AddStringToObject(ssj, "state", allowed ? "hashing_allowed" : (safe_start_starting() ? "starting" : "safe_start"));
        cJSON_AddStringToObject(ssj, "reason", safe_start_reason());
        cJSON_AddNumberToObject(ssj, "fan_pct_when_off", SAFE_START_FAN_PCT);
    }
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{}");
    free(txt);
    return res;
}

static esp_err_t handle_history(httpd_req_t *req)
{
    b30_hist_sample_t *h = malloc(sizeof(b30_hist_sample_t) * B30_HIST_SAMPLES);
    if (!h) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    size_t n = history_b30_copy(h, B30_HIST_SAMPLES);
    httpd_resp_set_type(req, "application/json");
    char buf[160];
    int k = snprintf(buf, sizeof(buf), "{\"interval_s\":%d,\"capacity\":%d,\"uptime_s\":%lu,\"samples\":[",
                     B30_HIST_INTERVAL_S, B30_HIST_SAMPLES, (unsigned long)s_rt->uptime_s);
    esp_err_t res = httpd_resp_send_chunk(req, buf, k);
    for (size_t i = 0; i < n && res == ESP_OK; i++) {
        k = snprintf(buf, sizeof(buf), "%s[%lu,%.2f,%.2f,%.2f,%.1f]", i ? "," : "",
                     (unsigned long)h[i].uptime_s, h[i].total_ths, h[i].chain_ths[0], h[i].chain_ths[1], h[i].power_w);
        res = httpd_resp_send_chunk(req, buf, k);
    }
    free(h);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, "]}", 2);
    if (res == ESP_OK) res = httpd_resp_send_chunk(req, NULL, 0);
    return res;
}

static void add_ip_json(cJSON *parent, const char *key, const b30_ip_cfg_t *ip)
{
    cJSON *o = cJSON_AddObjectToObject(parent, key);
    cJSON_AddBoolToObject(o, "dhcp", ip->dhcp);
    cJSON_AddStringToObject(o, "ip", ip->ip);
    cJSON_AddStringToObject(o, "netmask", ip->netmask);
    cJSON_AddStringToObject(o, "gateway", ip->gateway);
    cJSON_AddStringToObject(o, "dns", ip->dns);
}

static void parse_ip_json(cJSON *o, b30_ip_cfg_t *ip)
{
    if (!cJSON_IsObject(o)) return;
    cJSON *f;
    if ((f = cJSON_GetObjectItem(o, "dhcp")) && cJSON_IsBool(f)) ip->dhcp = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(o, "ip")) && cJSON_IsString(f)) strncpy(ip->ip, f->valuestring, sizeof(ip->ip) - 1);
    if ((f = cJSON_GetObjectItem(o, "netmask")) && cJSON_IsString(f)) strncpy(ip->netmask, f->valuestring, sizeof(ip->netmask) - 1);
    if ((f = cJSON_GetObjectItem(o, "gateway")) && cJSON_IsString(f)) strncpy(ip->gateway, f->valuestring, sizeof(ip->gateway) - 1);
    if ((f = cJSON_GetObjectItem(o, "dns")) && cJSON_IsString(f)) strncpy(ip->dns, f->valuestring, sizeof(ip->dns) - 1);
}

static esp_err_t handle_config_get(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "pool_host", s_cfg->pool_host);
    cJSON_AddNumberToObject(root, "pool_port", s_cfg->pool_port);
    cJSON_AddStringToObject(root, "wallet", s_cfg->wallet);
    cJSON_AddStringToObject(root, "pool_pass", s_cfg->pool_pass);
    cJSON_AddBoolToObject(root, "backup_enabled", s_cfg->backup_enabled);
    cJSON_AddStringToObject(root, "backup_host", s_cfg->backup_host);
    cJSON_AddNumberToObject(root, "backup_port", s_cfg->backup_port);
    cJSON_AddStringToObject(root, "backup_wallet", s_cfg->backup_wallet);
    cJSON_AddStringToObject(root, "backup_pass", s_cfg->backup_pass);
    cJSON_AddStringToObject(root, "pool_mode", s_cfg->pool_mode == B30_POOL_MODE_SPLIT ? "split" : "single");
    cJSON_AddNumberToObject(root, "primary_slot", s_cfg->primary_slot);
    cJSON_AddNumberToObject(root, "backup_slot", s_cfg->backup_slot);
    cJSON_AddNumberToObject(root, "split_slot_a", s_cfg->split_slot_a);
    cJSON_AddNumberToObject(root, "split_slot_b", s_cfg->split_slot_b);
    cJSON_AddNumberToObject(root, "split_pct_a", s_cfg->split_pct_a);
    cJSON *jslots = cJSON_AddArrayToObject(root, "pool_slots");
    for (int i = 0; i < B30_POOL_SLOTS; i++) {
        const b30_pool_slot_t *sl = &s_cfg->slots[i];
        cJSON *so = cJSON_CreateObject();
        cJSON_AddNumberToObject(so, "index", i);
        cJSON_AddStringToObject(so, "label", sl->label);
        cJSON_AddStringToObject(so, "host", sl->host);
        cJSON_AddNumberToObject(so, "port", sl->port);
        cJSON_AddStringToObject(so, "protocol", config_store_proto_key(sl->protocol));
        cJSON_AddStringToObject(so, "protocol_badge", config_store_proto_badge(sl->protocol));
        cJSON_AddStringToObject(so, "encryption", config_store_encryption_label(sl));
        cJSON_AddBoolToObject(so, "tls_skip_verify", sl->tls_skip_verify);
        cJSON_AddStringToObject(so, "sv2_pubkey", sl->sv2_pubkey);
        cJSON_AddBoolToObject(so, "sv2_allow_nokey", sl->sv2_allow_nokey);
        cJSON_AddStringToObject(so, "wallet", sl->wallet);
        cJSON_AddStringToObject(so, "pass", sl->pass);
        cJSON_AddItemToArray(jslots, so);
    }
    cJSON_AddStringToObject(root, "hostname", s_cfg->hostname);
    cJSON_AddStringToObject(root, "wifi_ssid", s_cfg->wifi_ssid);
    add_ip_json(root, "eth", &s_cfg->eth_ip);
    add_ip_json(root, "wifi", &s_cfg->wifi_ip);
    cJSON_AddNumberToObject(root, "work_mode", s_cfg->work_mode);
    cJSON_AddNumberToObject(root, "freq_mhz", s_cfg->freq_mhz);
    cJSON_AddNumberToObject(root, "volt_mv", s_cfg->volt_mv);
    cJSON_AddBoolToObject(root, "fan_auto", s_cfg->fan_auto);
    cJSON_AddNumberToObject(root, "fan_duty_0", s_cfg->fan_duty[0]);
    cJSON_AddNumberToObject(root, "fan_duty_1", s_cfg->fan_duty[1]);
    cJSON_AddNumberToObject(root, "target_temp_c", s_cfg->target_temp_c);
    cJSON_AddNumberToObject(root, "lcd_brightness", s_cfg->lcd_brightness);
    cJSON_AddBoolToObject(root, "tune_independent", s_cfg->tune_independent);
    cJSON_AddStringToObject(root, "tune_mode", chip_tuning_mode_key(s_cfg->tune_mode));
    cJSON_AddNumberToObject(root, "volt_step_limit_mv", s_cfg->volt_step_limit_mv);
    {
        cJSON *cfq = cJSON_AddArrayToObject(root, "chip_freq_mhz");
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            cJSON *row = cJSON_CreateArray();
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cJSON_AddItemToArray(row, cJSON_CreateNumber(config_store_chip_freq(s_cfg, c, i)));
            cJSON_AddItemToArray(cfq, row);
        }
    }
    cJSON *jf = cJSON_AddArrayToObject(root, "chain_freq_mhz");
    cJSON *jv = cJSON_AddArrayToObject(root, "chain_volt_mv");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON_AddItemToArray(jf, cJSON_CreateNumber(s_cfg->chain_freq_mhz[c]));
        cJSON_AddItemToArray(jv, cJSON_CreateNumber(s_cfg->chain_volt_mv[c]));
    }

    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{}");
    free(txt);
    return res;
}

static bool same_pool_text(const char *a, const char *b) { return strcmp(a, b) == 0; }

/* Validate all pool fields before saving anything. Unchanged legacy values sent by
 * other settings tabs remain acceptable. */

static const char *apply_slots_json(cJSON *root, b30_config_t *next, char *stripped_note, size_t stripped_cap)
{
    static char err_msg[160];
    bool touched = false;
    cJSON *jslots = cJSON_GetObjectItem(root, "pool_slots");
    if (cJSON_IsArray(jslots)) {
        touched = true;
        int n = cJSON_GetArraySize(jslots);
        for (int idx = 0; idx < n; idx++) {
            cJSON *so = cJSON_GetArrayItem(jslots, idx);
            if (!cJSON_IsObject(so)) continue;
            cJSON *ji = cJSON_GetObjectItem(so, "index");
            int si = cJSON_IsNumber(ji) ? ji->valueint : idx;
            if (si < 0 || si >= B30_POOL_SLOTS) continue;
            b30_pool_slot_t *sl = &next->slots[si];

            cJSON *f;
            if ((f = cJSON_GetObjectItem(so, "label")) && cJSON_IsString(f)) {
                snprintf(sl->label, sizeof(sl->label), "%s", f->valuestring);
            }
            if ((f = cJSON_GetObjectItem(so, "host")) && cJSON_IsString(f)) {
                snprintf(sl->host, sizeof(sl->host), "%s", f->valuestring);
                char scheme[32] = {0};
                if (config_store_strip_scheme(sl->host, sizeof(sl->host), scheme, sizeof(scheme))) {
                    if (stripped_note && stripped_cap > 0) {
                        snprintf(stripped_note, stripped_cap, "Stripped %s prefix from Slot %d host", scheme, si + 1);
                    }
                }
            }
            if ((f = cJSON_GetObjectItem(so, "port")) && cJSON_IsNumber(f)) {
                double pv = f->valuedouble;
                if (pv != 0 && !pf_valid_port(pv)) {
                    snprintf(err_msg, sizeof(err_msg), "Slot %d: port must be a whole number from 1 to 65535", si + 1);
                    return err_msg;
                }
                sl->port = (uint16_t)pv;
            }
            if ((f = cJSON_GetObjectItem(so, "protocol")) && cJSON_IsString(f)) {
                sl->protocol = config_store_proto_from_str(f->valuestring);
            }
            if ((f = cJSON_GetObjectItem(so, "tls_skip_verify")) && cJSON_IsBool(f)) {
                sl->tls_skip_verify = cJSON_IsTrue(f);
            }
            if ((f = cJSON_GetObjectItem(so, "sv2_pubkey")) && cJSON_IsString(f)) {
                snprintf(sl->sv2_pubkey, sizeof(sl->sv2_pubkey), "%s", f->valuestring);
            }
            if ((f = cJSON_GetObjectItem(so, "sv2_allow_nokey")) && cJSON_IsBool(f)) {
                sl->sv2_allow_nokey = cJSON_IsTrue(f);
            }
            if ((f = cJSON_GetObjectItem(so, "wallet")) && cJSON_IsString(f)) {
                snprintf(sl->wallet, sizeof(sl->wallet), "%s", f->valuestring);
            }
            if ((f = cJSON_GetObjectItem(so, "pass")) && cJSON_IsString(f)) {
                snprintf(sl->pass, sizeof(sl->pass), "%s", f->valuestring);
            }

            /* Validate non-empty slot */
            if (sl->host[0] != '\0') {
                if (!pf_valid_host(sl->host)) {
                    snprintf(err_msg, sizeof(err_msg), "Slot %d: enter a hostname or IPv4 address without a scheme or path", si + 1);
                    return err_msg;
                }
                if (!pf_valid_port(sl->port)) {
                    snprintf(err_msg, sizeof(err_msg), "Slot %d: port must be a whole number from 1 to 65535", si + 1);
                    return err_msg;
                }
                if (!pf_valid_credential(sl->wallet, sizeof(sl->wallet), false)) {
                    snprintf(err_msg, sizeof(err_msg), "Slot %d: invalid wallet.worker", si + 1);
                    return err_msg;
                }
                if (!pf_valid_credential(sl->pass, sizeof(sl->pass), true)) {
                    snprintf(err_msg, sizeof(err_msg), "Slot %d: invalid password", si + 1);
                    return err_msg;
                }
                if (sl->protocol == B30_PROTO_V2) {
                    if (sl->sv2_pubkey[0] != '\0') {
                        uint8_t pk[32];
                        char kerr[96] = {0};
                        if (!sv2_decode_authority_pubkey(sl->sv2_pubkey, pk, kerr, sizeof(kerr))) {
                            snprintf(err_msg, sizeof(err_msg), "Slot %d: %s", si + 1, kerr);
                            return err_msg;
                        }
                    } else if (!sl->sv2_allow_nokey) {
                        snprintf(err_msg, sizeof(err_msg), "Slot %d: Stratum V2 requires an authority public key (or enable Connect without authority key)", si + 1);
                        return err_msg;
                    }
                }
            }
        }
    }

    cJSON *f;
    if ((f = cJSON_GetObjectItem(root, "pool_mode")) && cJSON_IsString(f)) {
        next->pool_mode = (strcmp(f->valuestring, "split") == 0) ? B30_POOL_MODE_SPLIT : B30_POOL_MODE_SINGLE;
        touched = true;
    }
    if ((f = cJSON_GetObjectItem(root, "primary_slot")) && cJSON_IsNumber(f)) {
        if (f->valueint < 0 || f->valueint >= B30_POOL_SLOTS) return "Invalid primary_slot";
        next->primary_slot = (int8_t)f->valueint;
        touched = true;
    }
    if ((f = cJSON_GetObjectItem(root, "backup_slot")) && cJSON_IsNumber(f)) {
        if (f->valueint < -1 || f->valueint >= B30_POOL_SLOTS) return "Invalid backup_slot";
        next->backup_slot = (int8_t)f->valueint;
        touched = true;
    }
    if ((f = cJSON_GetObjectItem(root, "split_slot_a")) && cJSON_IsNumber(f)) {
        if (f->valueint < 0 || f->valueint >= B30_POOL_SLOTS) return "Invalid split_slot_a";
        next->split_slot_a = (int8_t)f->valueint;
        touched = true;
    }
    if ((f = cJSON_GetObjectItem(root, "split_slot_b")) && cJSON_IsNumber(f)) {
        if (f->valueint < -1 || f->valueint >= B30_POOL_SLOTS) return "Invalid split_slot_b";
        next->split_slot_b = (int8_t)f->valueint;
        touched = true;
    }
    if ((f = cJSON_GetObjectItem(root, "split_pct_a")) && cJSON_IsNumber(f)) {
        int pct = f->valueint;
        if (pct < B30_SPLIT_MIN_PCT || pct > B30_SPLIT_MAX_PCT) return "Split percentage must be between 5 and 95";
        next->split_pct_a = (uint8_t)pct;
        touched = true;
    }
    if (touched) {
        if (next->pool_mode == B30_POOL_MODE_SPLIT) {
            if (next->split_slot_b < 0 || next->split_slot_b == next->split_slot_a ||
                !config_store_slot_configured(&next->slots[next->split_slot_a]) ||
                !config_store_slot_configured(&next->slots[next->split_slot_b])) {
                return "Split mode requires two distinct configured pool slots (with host, port, and wallet)";
            }
        }
        config_store_sync_legacy(next);
    }
    return NULL;
}

static const char *apply_pool_json(cJSON *root, b30_config_t *next)
{
    static const char *const keys[2][4] = {
        { "pool_host", "pool_port", "wallet", "pool_pass" },
        { "backup_host", "backup_port", "backup_wallet", "backup_pass" }
    };
    static const char *const errors[2][4] = {
        { "Primary pool: enter a hostname or IPv4 address without a scheme or path",
          "Primary pool: port must be a whole number from 1 to 65535",
          "Primary pool: wallet.worker must be at most 127 bytes with no spaces or control characters",
          "Primary pool: password must be at most 63 bytes with no control characters" },
        { "Backup pool: enter a hostname or IPv4 address without a scheme or path",
          "Backup pool: port must be a whole number from 1 to 65535",
          "Backup pool: wallet.worker must be at most 127 bytes with no spaces or control characters",
          "Backup pool: password must be at most 63 bytes with no control characters" }
    };
    bool touched = false;
    cJSON *en = cJSON_GetObjectItem(root, "backup_enabled");
    if (en) {
        if (!cJSON_IsBool(en)) return "Backup pool: backup_enabled must be true or false";
        touched = true;
    }
    bool was_backup = next->backup_enabled;
    char previous_backup_host[sizeof(next->backup_host)];
    memcpy(previous_backup_host, next->backup_host, sizeof(previous_backup_host));

    for (int i = 0; i < 2; i++) {
        char *hosts = i ? next->backup_host : next->pool_host;
        char *users = i ? next->backup_wallet : next->wallet;
        char *passes = i ? next->backup_pass : next->pool_pass;
        uint16_t *port = i ? &next->backup_port : &next->pool_port;
        for (int k = 0; k < 4; k++) {
            cJSON *f = cJSON_GetObjectItem(root, keys[i][k]);
            if (!f) continue;
            if (k == 1) {
                if (!cJSON_IsNumber(f)) return errors[i][k];
                double v = f->valuedouble;
                if (!pf_valid_port(v) && !(i == 1 && v == 0)) return errors[i][k];
                if ((uint16_t)v != *port) touched = true;
                *port = (uint16_t)v;
                continue;
            }
            if (!cJSON_IsString(f)) return errors[i][k];
            const char *v = f->valuestring;
            char *dst = k == 0 ? hosts : k == 2 ? users : passes;
            size_t cap = k == 3 ? sizeof(next->pool_pass) : sizeof(next->pool_host);
            bool changed = !same_pool_text(dst, v);
            if (changed) touched = true;
            if (changed) {
                bool ok;
                if (k == 0) ok = (i == 1 && !v[0]) || pf_valid_host(v);
                else ok = pf_valid_credential(v, cap, k == 3);
                if (!ok) return errors[i][k];
            }
            if (strlen(v) >= cap) return errors[i][k];
            memcpy(dst, v, strlen(v) + 1);
        }
    }
    if (en) next->backup_enabled = cJSON_IsTrue(en);
    else if (!next->backup_host[0]) next->backup_enabled = false;
    else if (!was_backup && previous_backup_host[0] == '\0' && cJSON_GetObjectItem(root, "backup_host"))
        next->backup_enabled = true;

    if (!next->backup_host[0] && next->backup_enabled && en && cJSON_IsTrue(en))
        return "Backup pool: host is required when the backup is enabled";
    if (!next->backup_host[0]) next->backup_enabled = false;

    if (touched || (en && next->backup_enabled != was_backup)) {
        if (!pf_valid_host(next->pool_host)) return errors[0][0];
        if (!pf_valid_port(next->pool_port)) return errors[0][1];
        if (!pf_valid_credential(next->wallet, sizeof(next->wallet), false)) return errors[0][2];
        if (!pf_valid_credential(next->pool_pass, sizeof(next->pool_pass), true)) return errors[0][3];
        if (next->backup_enabled) {
            if (!pf_valid_host(next->backup_host)) return errors[1][0];
            if (!pf_valid_port(next->backup_port)) return errors[1][1];
            if (!next->backup_wallet[0]) return "Backup pool: wallet.worker is required when the backup is enabled";
            if (!pf_valid_credential(next->backup_wallet, sizeof(next->backup_wallet), false)) return errors[1][2];
            if (!pf_valid_credential(next->backup_pass, sizeof(next->backup_pass), true)) return errors[1][3];
        }
    }
    return NULL;
}

static esp_err_t handle_config_post(httpd_req_t *req)
{
    if (req->content_len <= 0 || req->content_len > 8192) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid length");
    }
    char *buf = calloc(1, (size_t)req->content_len + 1);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    int got = 0;
    int timeouts = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, buf + got, req->content_len - (size_t)got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
        if (n <= 0) { free(buf); return ESP_FAIL; }
        got += n;
    }

    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!root) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Bad JSON");

    b30_config_t next = *s_cfg;
    cJSON *f;
    char stripped_note[128] = {0};
    const char *pool_error = cJSON_IsObject(root) ? apply_slots_json(root, &next, stripped_note, sizeof(stripped_note)) : "Bad JSON";
    if (!pool_error && !cJSON_GetObjectItem(root, "pool_slots") && !cJSON_GetObjectItem(root, "pool_mode")) {
        pool_error = apply_pool_json(root, &next);
        if (!pool_error && (cJSON_GetObjectItem(root, "pool_host") || cJSON_GetObjectItem(root, "backup_host") || cJSON_GetObjectItem(root, "backup_enabled"))) {
            int p = next.primary_slot >= 0 && next.primary_slot < B30_POOL_SLOTS ? next.primary_slot : 0;
            memcpy(next.slots[p].host, next.pool_host, sizeof(next.slots[p].host));
            next.slots[p].port = next.pool_port;
            memcpy(next.slots[p].wallet, next.wallet, sizeof(next.slots[p].wallet));
            memcpy(next.slots[p].pass, next.pool_pass, sizeof(next.slots[p].pass));
            if (next.backup_enabled && next.backup_host[0]) {
                int b = (next.backup_slot >= 0 && next.backup_slot != p) ? next.backup_slot : ((p == 0) ? 1 : 0);
                next.backup_slot = (int8_t)b;
                memcpy(next.slots[b].host, next.backup_host, sizeof(next.slots[b].host));
                next.slots[b].port = next.backup_port;
                memcpy(next.slots[b].wallet, next.backup_wallet, sizeof(next.slots[b].wallet));
                memcpy(next.slots[b].pass, next.backup_pass, sizeof(next.slots[b].pass));
            } else if (!next.backup_enabled) {
                next.backup_slot = -1;
            }
        }
    }
    if (pool_error) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, pool_error);
    }
    if ((f = cJSON_GetObjectItem(root, "hostname")) && cJSON_IsString(f)) strncpy(next.hostname, f->valuestring, sizeof(next.hostname) - 1);
    if ((f = cJSON_GetObjectItem(root, "wifi_ssid")) && cJSON_IsString(f)) strncpy(next.wifi_ssid, f->valuestring, sizeof(next.wifi_ssid) - 1);
    if ((f = cJSON_GetObjectItem(root, "wifi_pass")) && cJSON_IsString(f) && f->valuestring[0]) strncpy(next.wifi_pass, f->valuestring, sizeof(next.wifi_pass) - 1);
    parse_ip_json(cJSON_GetObjectItem(root, "eth"), &next.eth_ip);
    parse_ip_json(cJSON_GetObjectItem(root, "wifi"), &next.wifi_ip);
    if (cJSON_GetObjectItem(root, "hostname") && !nc_valid_hostname(next.hostname)) {
        cJSON_Delete(root);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Hostname: use letters, digits and hyphens only (max 31)");
    }
    {
        const char *ierr = NULL;
        if (cJSON_GetObjectItem(root, "eth"))
            ierr = nc_validate_ip_cfg(next.eth_ip.dhcp, next.eth_ip.ip, next.eth_ip.netmask, next.eth_ip.gateway, next.eth_ip.dns);
        if (!ierr && cJSON_GetObjectItem(root, "wifi")) {
            ierr = nc_validate_ip_cfg(next.wifi_ip.dhcp, next.wifi_ip.ip, next.wifi_ip.netmask, next.wifi_ip.gateway, next.wifi_ip.dns);
            if (ierr) {
                static char werr[128];
                snprintf(werr, sizeof(werr), "Wi-Fi %s", ierr);
                ierr = werr;
            }
        } else if (ierr) {
            static char eerr[128];
            snprintf(eerr, sizeof(eerr), "Ethernet %s", ierr);
            ierr = eerr;
        }
        if (ierr) {
            cJSON_Delete(root);
            return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, ierr);
        }
    }
    if ((f = cJSON_GetObjectItem(root, "work_mode")) && cJSON_IsNumber(f)) next.work_mode = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "freq_mhz")) && cJSON_IsNumber(f)) next.freq_mhz = (uint16_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "volt_mv")) && cJSON_IsNumber(f)) next.volt_mv = (uint16_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "fan_auto")) && cJSON_IsBool(f)) next.fan_auto = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(root, "fan_duty_0")) && cJSON_IsNumber(f)) next.fan_duty[0] = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "fan_duty_1")) && cJSON_IsNumber(f)) next.fan_duty[1] = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "target_temp_c")) && cJSON_IsNumber(f)) next.target_temp_c = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(root, "lcd_brightness")) && cJSON_IsNumber(f)) next.lcd_brightness = (uint8_t)f->valueint;
    bool tune_fields = false;
    if ((f = cJSON_GetObjectItem(root, "tune_independent")) && cJSON_IsBool(f)) {
        bool ind = cJSON_IsTrue(f);
        /* Keep per-chip mode if it is active and the client still asks for independent. */
        if (!ind) next.tune_mode = 0;
        else if (next.tune_mode == 0) next.tune_mode = 1;
        next.tune_independent = ind;
        tune_fields = true;
    }
    if ((f = cJSON_GetObjectItem(root, "tune_mode")) && cJSON_IsString(f)) {
        int m = chip_tuning_mode_from_str(f->valuestring);
        if (m >= 0) { next.tune_mode = (uint8_t)m; tune_fields = true; }
    }
    if (cJSON_GetObjectItem(root, "freq_mhz") || cJSON_GetObjectItem(root, "volt_mv") ||
        cJSON_GetObjectItem(root, "work_mode") || cJSON_GetObjectItem(root, "chain_freq_mhz")) tune_fields = true;
    uint8_t prev_tune_mode = s_cfg->tune_mode;
    cJSON *cf = cJSON_GetObjectItem(root, "chain_freq_mhz");
    cJSON *cv = cJSON_GetObjectItem(root, "chain_volt_mv");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON *e;
        if (cJSON_IsArray(cf) && (e = cJSON_GetArrayItem(cf, c)) && cJSON_IsNumber(e)) next.chain_freq_mhz[c] = (uint16_t)e->valueint;
        if (cJSON_IsArray(cv) && (e = cJSON_GetArrayItem(cv, c)) && cJSON_IsNumber(e)) next.chain_volt_mv[c] = (uint16_t)e->valueint;
    }
    cJSON_Delete(root);

    /* Presets & Tuning edits board-level values: keep per-chip frequencies consistent. */
    if (tune_fields) {
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            bool freq_changed = next.chain_freq_mhz[c] != s_cfg->chain_freq_mhz[c] || next.freq_mhz != s_cfg->freq_mhz;
            if (next.tune_mode != 2 || freq_changed || prev_tune_mode != 2) {
                uint16_t f = next.tune_mode != 0 ? next.chain_freq_mhz[c] : next.freq_mhz;
                if (next.work_mode != B30_MODE_CUSTOM) f = next.freq_mhz;
                for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) next.chip_freq_mhz[c][i] = f;
            }
        }
    }

    config_store_clamp(&next);
    if (tune_mgr_save_config(&next) != ESP_OK) {
        ESP_LOGE(TAG, "Could not save settings");
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save settings");
    }
    *s_cfg = next;
    if (s_apply_cb) s_apply_cb(s_cfg);

    httpd_resp_set_type(req, "application/json");
    if (stripped_note[0]) {
        cJSON *resp = cJSON_CreateObject();
        cJSON_AddBoolToObject(resp, "ok", true);
        cJSON_AddStringToObject(resp, "notice", stripped_note);
        char *rtxt = cJSON_PrintUnformatted(resp);
        cJSON_Delete(resp);
        esp_err_t rr = httpd_resp_sendstr(req, rtxt ? rtxt : "{\"ok\":true}");
        free(rtxt);
        return rr;
    }
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t handle_logs(httpd_req_t *req)
{
    char *buf = malloc(16384);
    if (!buf) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    size_t n = log_ring_copy(buf, 16384);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    esp_err_t res = httpd_resp_send(req, buf, (ssize_t)n);
    free(buf);
    return res;
}


static esp_err_t handle_events(httpd_req_t *req)
{
    cJSON *root = event_log_json();
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{}");
    free(txt);
    return res;
}

static esp_err_t handle_diag(httpd_req_t *req)
{
    b30_net_status_t net;
    network_mgr_get_status(&net);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw_version", COSTEAN_FW_VERSION);
    cJSON_AddNumberToObject(root, "free_heap", esp_get_free_heap_size());
    cJSON_AddNumberToObject(root, "min_free_heap", esp_get_minimum_free_heap_size());
    cJSON_AddNumberToObject(root, "largest_free_block", heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    cJSON_AddStringToObject(root, "reset_reason", event_log_reset_reason());
    cJSON_AddBoolToObject(root, "reset_unexpected", event_log_reset_unexpected());
    cJSON_AddNumberToObject(root, "boot_count", event_log_boot_count());
    cJSON_AddNumberToObject(root, "quick_resets", event_log_quick_resets());
    cJSON_AddNumberToObject(root, "uptime_s", s_rt->uptime_s);
    cJSON_AddNumberToObject(root, "uptime_ms", (double)(esp_timer_get_time() / 1000LL));
    time_t wall = time(NULL);
    cJSON_AddNumberToObject(root, "time_unix", wall > 1700000000 ? (double)wall : 0);
    cJSON_AddBoolToObject(root, "clock_valid", wall > 1700000000);
    bool tok = false;
    float esp_t = esp32_temp_c(&tok);
    if (tok) cJSON_AddNumberToObject(root, "esp_temp_c", esp_t); else cJSON_AddNullToObject(root, "esp_temp_c");
    cJSON *jnet = cJSON_AddObjectToObject(root, "network");
    cJSON_AddStringToObject(jnet, "hostname", net.hostname);
    cJSON_AddBoolToObject(jnet, "eth_up", net.eth_link_up);
    cJSON_AddStringToObject(jnet, "eth_ip", net.eth_ip);
    cJSON_AddBoolToObject(jnet, "wifi_up", net.wifi_connected);
    cJSON_AddStringToObject(jnet, "wifi_ip", net.wifi_ip);
    cJSON_AddBoolToObject(jnet, "ap_active", net.ap_active);
    nvs_stats_t st;
    bool stats_ok = nvs_get_stats(NULL, &st) == ESP_OK;
    cJSON_AddNumberToObject(root, "nvs_write_errors", config_store_nvs_write_errors());
    if (stats_ok) {
        cJSON_AddNumberToObject(root, "nvs_free_entries", st.free_entries);
        cJSON_AddNumberToObject(root, "nvs_used_entries", st.used_entries);
        cJSON_AddNumberToObject(root, "nvs_total_entries", st.total_entries);
    } else {
        cJSON_AddNullToObject(root, "nvs_free_entries");
    }
    cJSON_AddBoolToObject(root, "fault_active", s_rt->fault != SAFETY_OK);
    cJSON_AddStringToObject(root, "fault_reason", safety_fault_name(s_rt->fault));
    char *txt = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{}");
    free(txt);
    return res;
}

static esp_err_t handle_ota(httpd_req_t *req)
{
    if (req->content_len <= 1024 || req->content_len > 7 * 1024 * 1024) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware size");
    }
    const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
    if (!target) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA slot");

    /* Safely turn off VCORE before flashing */
    tps546_b30_shutdown_all();

    esp_ota_handle_t ota_h = 0;
    esp_err_t err = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &ota_h);
    if (err != ESP_OK) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");

    uint8_t *chunk = malloc(4096);
    if (!chunk) { esp_ota_abort(ota_h); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM"); }

    int remaining = req->content_len;
    bool first = true;
    while (remaining > 0) {
        int to_read = remaining < 4096 ? remaining : 4096;
        int got = httpd_req_recv(req, (char *)chunk, to_read);
        if (got <= 0) { free(chunk); esp_ota_abort(ota_h); return ESP_FAIL; }
        if (first) {
            first = false;
            if (chunk[0] != 0xE9) {
                free(chunk);
                esp_ota_abort(ota_h);
                return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Not a valid ESP32 image");
            }
        }
        if (esp_ota_write(ota_h, chunk, (size_t)got) != ESP_OK) {
            free(chunk);
            esp_ota_abort(ota_h);
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write failed");
        }
        remaining -= got;
    }
    free(chunk);

    if (esp_ota_end(ota_h) != ESP_OK || esp_ota_set_boot_partition(target) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA verify failed");
    }

    ESP_LOGI(TAG, "OTA update written to %s; rebooting...", target->label);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"rebooting\":true}");
    vTaskDelay(pdMS_TO_TICKS(500));
    event_log_mark_restart_requested();
    esp_restart();
    return ESP_OK;
}

static esp_err_t handle_reboot(httpd_req_t *req)
{
    tps546_b30_shutdown_all();
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    vTaskDelay(pdMS_TO_TICKS(300));
    event_log_mark_restart_requested();
    esp_restart();
    return ESP_OK;
}

static esp_err_t handle_factory_reset(httpd_req_t *req)
{
    tps546_b30_shutdown_all();
    config_store_factory_reset(s_cfg);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    vTaskDelay(pdMS_TO_TICKS(300));
    event_log_mark_restart_requested();
    esp_restart();
    return ESP_OK;
}


/* ======================= Chip Tuning API ======================= */

static esp_err_t send_json_obj(httpd_req_t *req, cJSON *o)
{
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{}");
    free(txt);
    return res;
}

static esp_err_t send_json_err(httpd_req_t *req, const char *status, const char *msg)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", msg);
    char *txt = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    esp_err_t res = httpd_resp_sendstr(req, txt ? txt : "{\"ok\":false}");
    free(txt);
    return res;
}

static char *read_body(httpd_req_t *req, size_t max_len)
{
    if (req->content_len <= 0 || req->content_len > max_len) return NULL;
    char *buf = calloc(1, req->content_len + 1);
    if (!buf) return NULL;
    int got = 0, timeouts = 0;
    while (got < (int)req->content_len) {
        int n = httpd_req_recv(req, buf + got, req->content_len - (size_t)got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 3) continue;
        if (n <= 0) { free(buf); return NULL; }
        got += n;
    }
    return buf;
}

static void add_profile_json(cJSON *arr, int index, const b30_tune_profile_t *p)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "index", index);
    cJSON_AddBoolToObject(o, "used", p->used);
    cJSON_AddStringToObject(o, "name", p->used ? p->name : "");
    cJSON_AddStringToObject(o, "mode", chip_tuning_mode_key(p->mode));
    cJSON *v = cJSON_AddArrayToObject(o, "board_volt_mv");
    cJSON *f = cJSON_AddArrayToObject(o, "chip_freq_mhz");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON_AddItemToArray(v, cJSON_CreateNumber(p->board_volt_mv[c]));
        cJSON *row = cJSON_CreateArray();
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cJSON_AddItemToArray(row, cJSON_CreateNumber(p->chip_freq_mhz[c][i]));
        cJSON_AddItemToArray(f, row);
    }
    cJSON_AddItemToArray(arr, o);
}

static const char *health_key(chip_health_t h)
{
    switch (h) {
        case CHIP_HEALTH_HIGH_ERRORS: return "high_errors";
        case CHIP_HEALTH_HOT: return "hot";
        case CHIP_HEALTH_IDLE: return "idle";
        default: return "ok";
    }
}

static cJSON *chips_json(void)
{
    tune_mgr_lock();
    tune_session_t *ss = tune_mgr_session();
    const tune_settings_t *act = &ss->active;
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw_version", COSTEAN_FW_VERSION);
    cJSON_AddNumberToObject(root, "uptime_s", s_rt->uptime_s);
    cJSON_AddStringToObject(root, "mode", chip_tuning_mode_key(act->mode));
    cJSON_AddStringToObject(root, "mode_label", chip_tuning_mode_label(act->mode));
    cJSON_AddBoolToObject(root, "independent", act->mode != B30_TUNE_SYNC);
    cJSON_AddNumberToObject(root, "work_mode", s_cfg->work_mode);
    cJSON_AddBoolToObject(root, "pending", ss->pending);
    cJSON_AddNumberToObject(root, "seconds_left", tune_session_seconds_left(ss, s_rt->uptime_s));
    cJSON_AddNumberToObject(root, "confirm_window_s", CHIP_TUNING_CONFIRM_S);
    cJSON_AddBoolToObject(root, "autotune_running", tune_mgr_autotune_running());
    cJSON_AddNumberToObject(root, "volt_step_limit_mv", s_cfg->volt_step_limit_mv);
    cJSON_AddNumberToObject(root, "freq_step_mhz", CHIP_TUNING_GRID_MHZ);
    cJSON_AddBoolToObject(root, "safety_tripped", s_rt->fault != SAFETY_OK);
    cJSON_AddStringToObject(root, "safety_status", s_rt->fault == SAFETY_OK ? "OK" : safety_fault_name(s_rt->fault));

    cJSON *lim = cJSON_AddObjectToObject(root, "limits");
    cJSON_AddNumberToObject(lim, "freq_min_mhz", B30_MIN_FREQ_MHZ);
    cJSON_AddNumberToObject(lim, "freq_max_mhz", B30_MAX_FREQ_MHZ);
    cJSON_AddNumberToObject(lim, "volt_min_mv", B30_MIN_VOLT_MV);
    cJSON_AddNumberToObject(lim, "volt_max_mv", B30_MAX_VOLT_MV);
    cJSON_AddNumberToObject(lim, "chip_temp_c", B30_MAX_CHIP_TEMP_C);
    cJSON_AddNumberToObject(lim, "board_temp_c", B30_MAX_BOARD_TEMP_C);
    cJSON_AddNumberToObject(lim, "vr_temp_c", B30_MAX_VR_TEMP_C);
    cJSON_AddNumberToObject(lim, "board_power_w", B30_MAX_BOARD_POWER_W);

    cJSON *tg = cJSON_AddObjectToObject(root, "target");
    cJSON_AddNumberToObject(tg, "freq_mhz", act->freq_mhz);
    cJSON_AddNumberToObject(tg, "volt_mv", act->volt_mv);
    cJSON *bv = cJSON_AddArrayToObject(tg, "board_volt_mv");
    cJSON *cf = cJSON_AddArrayToObject(tg, "chip_freq_mhz");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON_AddItemToArray(bv, cJSON_CreateNumber(chip_tuning_board_volt(act, c)));
        cJSON *row = cJSON_CreateArray();
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cJSON_AddItemToArray(row, cJSON_CreateNumber(chip_tuning_chip_freq(act, c, i)));
        cJSON_AddItemToArray(cf, row);
    }
    cJSON *cfmd = cJSON_AddObjectToObject(root, "confirmed");
    cJSON_AddStringToObject(cfmd, "mode", chip_tuning_mode_key(ss->confirmed.mode));
    cJSON *cbv = cJSON_AddArrayToObject(cfmd, "board_volt_mv");
    cJSON *ccf = cJSON_AddArrayToObject(cfmd, "chip_freq_mhz");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON_AddItemToArray(cbv, cJSON_CreateNumber(chip_tuning_board_volt(&ss->confirmed, c)));
        cJSON *row = cJSON_CreateArray();
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cJSON_AddItemToArray(row, cJSON_CreateNumber(chip_tuning_chip_freq(&ss->confirmed, c, i)));
        cJSON_AddItemToArray(ccf, row);
    }

    cJSON_AddNumberToObject(root, "expected_ths", ss_expected_ths(safe_start_hashing_allowed() && any_rail_enabled(), chip_tuning_expected_ths(act)));
    cJSON_AddNumberToObject(root, "estimated_power_w", chip_tuning_estimate_power_w(act));

    /* median error rate across chips for outlier detection */
    float errs[B30_TOTAL_CHIPS];
    int ne = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            uint32_t ck = s_rt->chain[c].chip_checked[i];
            errs[ne++] = ck ? (float)s_rt->chain[c].chip_hw_errors[i] * 100.0f / (float)ck : 0.0f;
        }
    float median = chip_tuning_median(errs, ne);

    int online = 0;
    float total_eff = 0, total_power = 0, tsum = 0, tmin = 1e9f, tmax = -1e9f;
    int tcount = 0;
    uint64_t total_err = 0, total_checked = 0, total_nonces = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) total_nonces += s_rt->chain[c].chip_nonces[i];

    cJSON *boards = cJSON_AddArrayToObject(root, "boards");
    cJSON *chips = cJSON_AddArrayToObject(root, "chips");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cJSON *b = cJSON_CreateObject();
        cJSON_AddNumberToObject(b, "id", c);
        cJSON_AddBoolToObject(b, "rail_enabled", s_rt->vcore[c].enabled);
        cJSON_AddNumberToObject(b, "chips_detected", s_rt->chain[c].detected_chips);
        float measured_mv = s_rt->vcore[c].vout_v * 1000.0f;
        cJSON_AddNumberToObject(b, "measured_mv", measured_mv);
        cJSON_AddNumberToObject(b, "domain_mv", measured_mv / (float)B30_CHIPS_PER_CHAIN);
        cJSON_AddNumberToObject(b, "set_volt_mv", chip_tuning_board_volt(act, c));
        cJSON_AddNumberToObject(b, "confirmed_volt_mv", chip_tuning_board_volt(&ss->confirmed, c));
        cJSON_AddNumberToObject(b, "board_temp_c", s_rt->board_temp_c[c]);
        cJSON_AddNumberToObject(b, "vr_temp_c", s_rt->vcore[c].temp_c);
        cJSON_AddNumberToObject(b, "power_w", s_rt->vcore[c].power_w);
        cJSON_AddNumberToObject(b, "iout_a", s_rt->vcore[c].iout_a);
        chip_temp_view_t tv;
        bm1373_chain_get_temps(c, &tv);
        float b_eff = 0, b_exp = 0;
        uint64_t b_err = 0, b_checked = 0, b_nonces = 0;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            b_eff += s_rt->chip_hashrate_ths[c][i];
            b_exp += (float)chip_tuning_chip_freq(act, c, i) * CHIP_TUNING_THS_PER_CHIP_MHZ;
            b_err += s_rt->chain[c].chip_hw_errors[i];
            b_checked += s_rt->chain[c].chip_checked[i];
            b_nonces += s_rt->chain[c].chip_nonces[i];
        }
        cJSON_AddNumberToObject(b, "effective_ths", b_eff);
        cJSON_AddNumberToObject(b, "theoretical_ths", ss_expected_ths(ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled), b_exp));
        cJSON_AddNumberToObject(b, "efficiency_jth", ss_efficiency_jth(
            ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled), s_rt->vcore[c].power_w, b_eff));
        add_temp_json(b, "max_chip_temp_c", tv.valid, tv.display_max_c);
        cJSON_AddBoolToObject(b, "chip_temps_valid", tv.valid);
        cJSON_AddNumberToObject(b, "hw_errors", (double)b_err);
        cJSON_AddNumberToObject(b, "checked", (double)b_checked);
        cJSON_AddNumberToObject(b, "hw_error_pct", b_checked ? (double)b_err * 100.0 / (double)b_checked : 0.0);
        cJSON_AddNumberToObject(b, "valid_nonces", (double)b_nonces);
        cJSON_AddItemToArray(boards, b);
        total_eff += b_eff;
        total_power += s_rt->vcore[c].power_w;
        total_err += b_err;
        total_checked += b_checked;

        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            cJSON *ch = cJSON_CreateObject();
            bool rail = ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled) && s_rt->chain[c].initialized;
            bool is_online = rail && (s_rt->chain[c].detected_chips > i || s_rt->chain[c].chip_nonces[i] > 0);
            if (is_online) online++;
            uint16_t setf = chip_tuning_chip_freq(act, c, i);
            float exp = (float)setf * CHIP_TUNING_THS_PER_CHIP_MHZ;
            float eff = s_rt->chip_hashrate_ths[c][i];
            uint32_t ck = s_rt->chain[c].chip_checked[i];
            float ep = ck ? (float)s_rt->chain[c].chip_hw_errors[i] * 100.0f / (float)ck : 0.0f;
            uint32_t wck, wer;
            tune_mgr_window(c, i, &wck, &wer);
            bool temp_valid = tv.chip_valid[i];
            float temp = tv.display_c[i];
            bool est = false;
            if (temp_valid) {
                tsum += temp; tcount++;
                if (temp < tmin) tmin = temp;
                if (temp > tmax) tmax = temp;
            }
            chip_health_t h = chip_tuning_chip_health(temp, ck, ep, median, rail);
            cJSON_AddNumberToObject(ch, "index", c * B30_CHIPS_PER_CHAIN + i);
            cJSON_AddNumberToObject(ch, "board", c);
            cJSON_AddNumberToObject(ch, "domain", i);
            cJSON_AddNumberToObject(ch, "address", i * B30_CHIP_ADDR_STRIDE);
            cJSON_AddBoolToObject(ch, "online", is_online);
            cJSON_AddNumberToObject(ch, "set_freq_mhz", setf);
            cJSON_AddNumberToObject(ch, "active_freq_mhz", tune_mgr_hw_chip_freq(c, i));
            cJSON_AddNumberToObject(ch, "confirmed_freq_mhz", chip_tuning_chip_freq(&ss->confirmed, c, i));
            cJSON_AddNumberToObject(ch, "expected_ths", ss_expected_ths(rail, exp));
            cJSON_AddNumberToObject(ch, "effective_ths", eff);
            cJSON_AddNumberToObject(ch, "efficiency_pct", rail && exp > 0 ? eff / exp * 100.0f : 0.0f);
            cJSON_AddNumberToObject(ch, "loss_pct", rail && exp > 0 && eff < exp ? (exp - eff) / exp * 100.0f : 0.0f);
            add_temp_json(ch, "temp_c", temp_valid, temp);
            cJSON_AddBoolToObject(ch, "temp_valid", temp_valid);
            cJSON_AddBoolToObject(ch, "temp_estimated", est);
            add_temp_json(ch, "temp_headroom_c", temp_valid, B30_MAX_CHIP_TEMP_C - temp);
            cJSON_AddNumberToObject(ch, "domain_mv", measured_mv / (float)B30_CHIPS_PER_CHAIN);
            cJSON_AddNumberToObject(ch, "nonces", s_rt->chain[c].chip_nonces[i]);
            cJSON_AddNumberToObject(ch, "nonce_share_pct", total_nonces ? (double)s_rt->chain[c].chip_nonces[i] * 100.0 / (double)total_nonces : 0.0);
            cJSON_AddNumberToObject(ch, "nonce_rate", s_rt->chip_nonce_rate[c][i]);
            cJSON_AddNumberToObject(ch, "checked", ck);
            cJSON_AddNumberToObject(ch, "hw_errors", s_rt->chain[c].chip_hw_errors[i]);
            cJSON_AddNumberToObject(ch, "hw_error_pct", ep);
            cJSON_AddNumberToObject(ch, "hw_errors_1m", wer);
            cJSON_AddNumberToObject(ch, "checked_1m", wck);
            cJSON_AddNumberToObject(ch, "hw_error_1m_pct", wck ? (double)wer * 100.0 / (double)wck : 0.0);
            cJSON_AddNumberToObject(ch, "unknown_job", s_rt->chain[c].chip_unknown_job[i]);
            cJSON_AddStringToObject(ch, "health", rail || safe_start_hashing_allowed() ? health_key(h) : "off");
            cJSON_AddBoolToObject(ch, "error_outlier", safe_start_hashing_allowed() && chip_tuning_error_outlier(ck, ep, median));
            cJSON_AddItemToArray(chips, ch);
        }
    }

    cJSON *sum = cJSON_AddObjectToObject(root, "summary");
    cJSON_AddNumberToObject(sum, "chips_online", online);
    cJSON_AddNumberToObject(sum, "chips_total", B30_TOTAL_CHIPS);
    cJSON_AddNumberToObject(sum, "online_pct", 100.0 * online / B30_TOTAL_CHIPS);
    cJSON_AddNumberToObject(sum, "effective_ths", total_eff);
    cJSON_AddNumberToObject(sum, "theoretical_ths", ss_expected_ths(safe_start_hashing_allowed() && any_rail_enabled(), chip_tuning_expected_ths(act)));
    cJSON_AddNumberToObject(sum, "power_w", total_power);
    cJSON_AddNumberToObject(sum, "efficiency_jth", ss_efficiency_jth(safe_start_hashing_allowed() && any_rail_enabled(), total_power, total_eff));
    cJSON_AddBoolToObject(sum, "chip_temps_valid", tcount > 0);
    add_temp_json(sum, "avg_chip_temp_c", tcount > 0, tcount ? tsum / tcount : 0.0f);
    add_temp_json(sum, "min_chip_temp_c", tcount > 0, tmin);
    add_temp_json(sum, "max_chip_temp_c", tcount > 0, tmax);
    cJSON_AddNumberToObject(sum, "hw_errors", (double)total_err);
    cJSON_AddNumberToObject(sum, "checked", (double)total_checked);
    cJSON_AddNumberToObject(sum, "hw_error_pct", total_checked ? (double)total_err * 100.0 / (double)total_checked : 0.0);
    cJSON_AddNumberToObject(sum, "median_chip_error_pct", median);

    cJSON *prof = cJSON_AddArrayToObject(root, "profiles");
    int pcount = 0;
    for (int p = 0; p < B30_TUNE_PROFILES; p++) {
        add_profile_json(prof, p, &s_cfg->profiles[p]);
        if (s_cfg->profiles[p].used) pcount++;
    }
    cJSON_AddNumberToObject(root, "profile_count", pcount);
    cJSON_AddNumberToObject(root, "profile_slots", B30_TUNE_PROFILES);
    cJSON_AddBoolToObject(root, "boot_default_set", s_cfg->boot_default_set);
    if (s_cfg->boot_default_set) {
        cJSON *bd = cJSON_AddArrayToObject(root, "boot_default");
        add_profile_json(bd, 0, &s_cfg->boot_default);
    }

    cJSON *at = cJSON_AddObjectToObject(root, "autotune");
    cJSON_AddBoolToObject(at, "running", tune_mgr_autotune_running());
    cJSON_AddStringToObject(at, "goal", chip_tuning_autotune_goal_key(tune_mgr_autotune_goal()));
    cJSON_AddNumberToObject(at, "steps", tune_mgr_autotune_steps());
    cJSON_AddStringToObject(at, "status", tune_mgr_autotune_status());

    tune_mgr_unlock();
    return root;
}


/* ======================= Network diagnostics API ======================= */

static void add_num_or_null(cJSON *o, const char *k, bool have, double v)
{
    if (have) cJSON_AddNumberToObject(o, k, v); else cJSON_AddNullToObject(o, k);
}

static const char *leg_role(const stratum_stats_t *st, int leg)
{
    if (st->pool_mode == B30_POOL_MODE_SPLIT) return leg == 0 ? "Split A" : leg == 1 ? "Split B" : "Backup";
    return leg == 0 ? "Primary" : "Backup";
}

static cJSON *latency_json(int leg, const stratum_stats_t *st, bool spark)
{
    nd_pool_latency_t *L = calloc(1, sizeof(*L));
    cJSON *o = cJSON_CreateObject();
    if (!L) return o;
    net_diag_get_latency(leg, L);
    const stratum_pool_info_t *pi = &st->pools[leg];
    bool configured = pi->slot_index >= 0 && pi->host[0];
    if (!configured && leg == 0 && st->pool_mode != B30_POOL_MODE_SPLIT) configured = true;
    cJSON_AddNumberToObject(o, "leg", leg);
    cJSON_AddStringToObject(o, "role", leg_role(st, leg));
    cJSON_AddBoolToObject(o, "configured", configured);
    cJSON_AddNumberToObject(o, "slot", pi->slot_index);
    cJSON_AddStringToObject(o, "label", pi->label);
    cJSON_AddStringToObject(o, "host", pi->host);
    cJSON_AddNumberToObject(o, "port", pi->port);
    cJSON_AddStringToObject(o, "protocol", config_store_proto_key(pi->protocol));
    cJSON_AddStringToObject(o, "state", pf_state_name(pi->state));
    cJSON_AddNumberToObject(o, "samples", L->lat.count);
    cJSON_AddNumberToObject(o, "samples_total", L->samples_total);
    cJSON_AddNumberToObject(o, "probes", L->probes);
    bool have = L->lat.count > 0;
    add_num_or_null(o, "last_ms", have, L->lat.last_ms);
    add_num_or_null(o, "avg_ms", have, L->lat.avg_ms);
    add_num_or_null(o, "min_ms", have, L->lat.min_ms);
    add_num_or_null(o, "max_ms", have, L->lat.max_ms);
    add_num_or_null(o, "jitter_ms", have, L->lat.jitter_ms);
    cJSON_AddBoolToObject(o, "last_is_probe", L->last_is_probe);
    add_num_or_null(o, "last_age_s", L->last_sample_age_s >= 0, (double)L->last_sample_age_s);
    cJSON_AddNumberToObject(o, "msgs_tx", L->msgs_tx);
    cJSON_AddNumberToObject(o, "msgs_rx", L->msgs_rx);
    cJSON_AddNumberToObject(o, "bytes_tx", (double)L->bytes_tx);
    cJSON_AddNumberToObject(o, "bytes_rx", (double)L->bytes_rx);
    if (spark) {
        cJSON *a = cJSON_AddArrayToObject(o, "spark");
        for (uint8_t i = 0; i < L->spark_n; i++) cJSON_AddItemToArray(a, cJSON_CreateNumber(L->spark[i]));
    }
    free(L);
    return o;
}

/* Adds pool.latency (active pool) and latency[] (per leg) to /api/status. */
static void add_latency_status(cJSON *root, cJSON *jpool, const stratum_stats_t *st)
{
    bool split = st->pool_mode == B30_POOL_MODE_SPLIT;
    int active = split ? (st->pools[0].state == PF_ST_CONNECTED ? 0 : st->pools[1].state == PF_ST_CONNECTED ? 1 : 2)
                       : (st->fo.active == PF_BACKUP ? 1 : 0);
    cJSON *a = latency_json(active, st, false);
    cJSON_DeleteItemFromObject(a, "spark");
    cJSON_AddItemToObject(jpool, "latency", a);
    cJSON *arr = cJSON_AddArrayToObject(root, "latency");
    for (int i = 0; i < 3; i++) {
        if (!split && i == 2) continue;
        cJSON_AddItemToArray(arr, latency_json(i, st, false));
    }
}

static void add_lease(cJSON *o, bool known, uint32_t lease, uint32_t rem, const char *server)
{
    cJSON_AddBoolToObject(o, "lease_known", known);
    if (known) {
        cJSON_AddNumberToObject(o, "lease_s", lease);
        cJSON_AddNumberToObject(o, "lease_remaining_s", rem);
    }
    cJSON_AddStringToObject(o, "dhcp_server", server);
}

static cJSON *time_json(void)
{
    nc_time_cfg_t t;
    net_diag_time_get(&t);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ntp1", t.ntp1);
    cJSON_AddStringToObject(o, "ntp2", t.ntp2);
    cJSON_AddStringToObject(o, "zone", t.zone);
    cJSON_AddStringToObject(o, "tz", t.tz);
    bool synced = net_diag_time_synced();
    cJSON_AddBoolToObject(o, "synced", synced);
    int64_t ls = net_diag_last_sync();
    add_num_or_null(o, "last_sync_unix", ls > 0, (double)ls);
    time_t now = time(NULL);
    bool valid = now > 1700000000;
    add_num_or_null(o, "now_unix", valid, (double)now);
    char buf[48];
    if (valid) net_diag_format_local((int64_t)now, buf, sizeof(buf)); else buf[0] = '\0';
    cJSON_AddStringToObject(o, "now_local", buf);
    const char *ab = "";
    cJSON_AddNumberToObject(o, "utc_offset_s", net_diag_tz_offset_now(&ab));
    cJSON_AddStringToObject(o, "abbr", ab);
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
    cJSON_AddBoolToObject(o, "second_server_supported", true);
#else
    cJSON_AddBoolToObject(o, "second_server_supported", false);
#endif
    return o;
}

static esp_err_t handle_net_status(httpd_req_t *req)
{
    nd_status_t *n = calloc(1, sizeof(*n));
    if (!n) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    net_diag_get_status(n);
    stratum_stats_t *st = calloc(1, sizeof(*st));
    if (!st) { free(n); return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM"); }
    stratum_v1_get_stats(st);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "active", n->active);
    cJSON_AddStringToObject(root, "hostname", n->hostname);
    cJSON_AddBoolToObject(root, "dns_ok", n->dns_ok);
    cJSON_AddBoolToObject(root, "internet_ok", n->internet_ok);
    cJSON_AddNumberToObject(root, "dns_failures", n->dns_failures);
    add_num_or_null(root, "dns_check_age_s", n->dns_check_age_s >= 0, (double)n->dns_check_age_s);
    cJSON_AddNumberToObject(root, "reconnects", n->reconnects);
    cJSON_AddNumberToObject(root, "pool_reconnects", st->reconnects);
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000LL));

    cJSON *e = cJSON_AddObjectToObject(root, "eth");
    cJSON_AddBoolToObject(e, "present", n->eth.present);
    cJSON_AddBoolToObject(e, "link_up", n->eth.link_up);
    cJSON_AddBoolToObject(e, "has_ip", n->eth.has_ip);
    cJSON_AddBoolToObject(e, "dhcp", n->eth.dhcp);
    if (n->eth.speed_known) {
        cJSON_AddNumberToObject(e, "speed_mbps", n->eth.speed_mbps);
        cJSON_AddStringToObject(e, "duplex", n->eth.full_duplex ? "full" : "half");
    } else {
        cJSON_AddNullToObject(e, "speed_mbps");
        cJSON_AddNullToObject(e, "duplex");
    }
    cJSON_AddStringToObject(e, "mac", n->eth.mac);
    cJSON_AddStringToObject(e, "ip", n->eth.ip);
    cJSON_AddStringToObject(e, "netmask", n->eth.netmask);
    cJSON_AddStringToObject(e, "gateway", n->eth.gateway);
    cJSON_AddStringToObject(e, "dns", n->eth.dns);
    cJSON_AddStringToObject(e, "dns2", n->eth.dns2);
    add_lease(e, n->eth.lease_known, n->eth.lease_s, n->eth.lease_remaining_s, n->eth.dhcp_server);
    cJSON_AddNumberToObject(e, "link_up_s", n->eth.link_up_s);
    cJSON_AddNumberToObject(e, "link_drops", n->eth.link_drops);
    cJSON_AddNumberToObject(e, "rx_bytes", (double)n->eth.rx_bytes);
    cJSON_AddNumberToObject(e, "tx_bytes", (double)n->eth.tx_bytes);
    cJSON_AddNumberToObject(e, "rx_packets", n->eth.rx_packets);
    cJSON_AddNumberToObject(e, "tx_packets", n->eth.tx_packets);

    cJSON *w = cJSON_AddObjectToObject(root, "wifi");
    cJSON_AddBoolToObject(w, "sta_configured", n->wifi.sta_configured);
    cJSON_AddBoolToObject(w, "ap_active", n->wifi.ap_active);
    cJSON_AddBoolToObject(w, "connected", n->wifi.connected);
    cJSON_AddStringToObject(w, "ssid", n->wifi.ssid);
    cJSON_AddStringToObject(w, "bssid", n->wifi.bssid);
    cJSON_AddNumberToObject(w, "channel", n->wifi.channel);
    if (n->wifi.connected) {
        cJSON_AddNumberToObject(w, "rssi", n->wifi.rssi);
        cJSON_AddNumberToObject(w, "quality", n->wifi.quality);
        cJSON_AddNumberToObject(w, "bars", n->wifi.bars);
    } else {
        cJSON_AddNullToObject(w, "rssi");
        cJSON_AddNullToObject(w, "quality");
        cJSON_AddNullToObject(w, "bars");
    }
    cJSON_AddStringToObject(w, "security", n->wifi.security);
    cJSON_AddStringToObject(w, "mac", n->wifi.mac);
    cJSON_AddBoolToObject(w, "dhcp", n->wifi.dhcp);
    cJSON_AddStringToObject(w, "ip", n->wifi.ip);
    cJSON_AddStringToObject(w, "netmask", n->wifi.netmask);
    cJSON_AddStringToObject(w, "gateway", n->wifi.gateway);
    cJSON_AddStringToObject(w, "dns", n->wifi.dns);
    cJSON_AddStringToObject(w, "dns2", n->wifi.dns2);
    add_lease(w, n->wifi.lease_known, n->wifi.lease_s, n->wifi.lease_remaining_s, n->wifi.dhcp_server);
    cJSON_AddNumberToObject(w, "connected_s", n->wifi.connected_s);
    cJSON_AddNumberToObject(w, "disconnects", n->wifi.disconnects);
    cJSON_AddNumberToObject(w, "last_reason", n->wifi.last_reason);
    cJSON_AddStringToObject(w, "last_reason_text", n->wifi.last_reason_text);
    cJSON_AddNumberToObject(w, "rx_bytes", (double)n->wifi.rx_bytes);
    cJSON_AddNumberToObject(w, "tx_bytes", (double)n->wifi.tx_bytes);
    cJSON_AddNumberToObject(w, "rx_packets", n->wifi.rx_packets);
    cJSON_AddNumberToObject(w, "tx_packets", n->wifi.tx_packets);

    cJSON *lat = cJSON_AddArrayToObject(root, "latency");
    for (int i = 0; i < 3; i++) cJSON_AddItemToArray(lat, latency_json(i, st, true));
    cJSON_AddItemToObject(root, "time", time_json());
    free(n);
    free(st);
    return send_json_obj(req, root);
}

static esp_err_t handle_wifi_scan(httpd_req_t *req)
{
    nc_scan_t *sc = calloc(1, sizeof(*sc));
    if (!sc) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
    char err[96] = {0};
    esp_err_t rc = net_diag_wifi_scan(sc, err, sizeof(err));
    if (rc != ESP_OK) {
        free(sc);
        return send_json_err(req, rc == ESP_ERR_TIMEOUT ? "504 Gateway Timeout" : "503 Service Unavailable", err);
    }
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "count", sc->count);
    cJSON *arr = cJSON_AddArrayToObject(root, "networks");
    for (int i = 0; i < sc->count; i++) {
        const nc_scan_ap_t *a = &sc->ap[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "ssid", a->hidden ? "(hidden)" : a->ssid);
        cJSON_AddBoolToObject(o, "hidden", a->hidden);
        cJSON_AddNumberToObject(o, "rssi", a->rssi);
        cJSON_AddNumberToObject(o, "quality", nc_signal_quality(a->rssi));
        cJSON_AddNumberToObject(o, "bars", nc_signal_bars(a->rssi));
        cJSON_AddNumberToObject(o, "channel", a->channel);
        cJSON_AddStringToObject(o, "security", a->security);
        cJSON_AddBoolToObject(o, "open", a->open);
        cJSON_AddNumberToObject(o, "access_points", a->count);
        cJSON_AddItemToArray(arr, o);
    }
    free(sc);
    return send_json_obj(req, root);
}

extern nc_history_t *net_diag_history(void);
extern SemaphoreHandle_t net_diag_lock(void);

static esp_err_t handle_net_history(httpd_req_t *req)
{
    nc_history_t *h = net_diag_history();
    cJSON *root = cJSON_CreateObject();
    cJSON_AddNumberToObject(root, "interval_s", NC_HIST_INTERVAL);
    cJSON_AddNumberToObject(root, "capacity", NC_HIST_CAP);
    cJSON *arr = cJSON_AddArrayToObject(root, "samples");
    SemaphoreHandle_t lk = net_diag_lock();
    if (h && lk) {
        xSemaphoreTake(lk, portMAX_DELAY);
        for (size_t i = 0; i < h->count; i++) {
            const nc_hist_sample_t *sm = nc_hist_at(h, i);
            cJSON *o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "uptime_s", sm->uptime_s);
            if (sm->rssi == INT8_MIN) cJSON_AddNullToObject(o, "rssi");
            else cJSON_AddNumberToObject(o, "rssi", sm->rssi);
            cJSON *l = cJSON_AddArrayToObject(o, "lat");
            for (int k = 0; k < NC_POOLS; k++) {
                if (sm->lat[k] == NC_NO_LAT) cJSON_AddItemToArray(l, cJSON_CreateNull());
                else cJSON_AddItemToArray(l, cJSON_CreateNumber(sm->lat[k]));
            }
            cJSON_AddNumberToObject(o, "probe_mask", sm->probe_mask);
            cJSON_AddItemToArray(arr, o);
        }
        xSemaphoreGive(lk);
    }
    /* Reconnect / disconnect history from the event timeline (Network + Pool). */
    cJSON *ev = event_log_json();
    cJSON *hist = cJSON_AddArrayToObject(root, "events");
    cJSON *src = cJSON_GetObjectItem(ev, "events");
    cJSON *it;
    cJSON_ArrayForEach(it, src) {
        cJSON *cat = cJSON_GetObjectItem(it, "category");
        if (!cJSON_IsString(cat)) continue;
        if (strcmp(cat->valuestring, "network") && strcmp(cat->valuestring, "pool") && strcmp(cat->valuestring, "failover")) continue;
        cJSON *o = cJSON_Duplicate(it, 1);
        cJSON *ep = cJSON_GetObjectItem(it, "epoch_s");
        if (cJSON_IsNumber(ep) && ep->valuedouble > 1700000000) {
            char buf[48];
            net_diag_format_local((int64_t)ep->valuedouble, buf, sizeof(buf));
            cJSON_AddStringToObject(o, "local_time", buf);
        }
        cJSON_AddItemToArray(hist, o);
    }
    cJSON_DeleteItemFromObject(root, "now");
    cJSON *nu = cJSON_GetObjectItem(ev, "now_utc");
    cJSON_AddNumberToObject(root, "now_utc", nu ? nu->valuedouble : 0);
    cJSON_Delete(ev);
    return send_json_obj(req, root);
}


static esp_err_t handle_pool_test_get(httpd_req_t *req);
static esp_err_t handle_pool_test_post(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Invalid request body");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_json_err(req, "400 Bad Request", "Bad JSON");
    cJSON *jt = cJSON_GetObjectItem(j, "target");
    cJSON *js = cJSON_GetObjectItem(j, "slot");
    const char *target = cJSON_IsString(jt) ? jt->valuestring : "slot";
    b30_pool_slot_t *slot = calloc(1, sizeof(*slot));
    if (!slot) { cJSON_Delete(j); return send_json_err(req, "500 Internal Server Error", "OOM"); }
    int idx = -1;
    bool split = s_cfg->pool_mode == B30_POOL_MODE_SPLIT;
    if (strcmp(target, "slot") == 0) {
        idx = cJSON_IsNumber(js) ? js->valueint : -1;
    } else if (strcmp(target, "primary") == 0) {
        idx = split ? s_cfg->split_slot_a : s_cfg->primary_slot;
        if (!split && (idx < 0)) idx = 0;
    } else if (strcmp(target, "backup") == 0) {
        idx = s_cfg->backup_slot;
    } else if (strcmp(target, "split_a") == 0) {
        idx = s_cfg->split_slot_a;
    } else if (strcmp(target, "split_b") == 0) {
        idx = s_cfg->split_slot_b;
    }
    cJSON_Delete(j);
    if (idx < 0 || idx >= B30_POOL_SLOTS || !s_cfg->slots[idx].host[0]) {
        free(slot);
        return send_json_err(req, "400 Bad Request", "That pool is not configured");
    }
    *slot = s_cfg->slots[idx];
    char err[96] = {0};
    bool ok = pool_test_start(slot, idx, target, err, sizeof(err));
    free(slot);
    if (!ok) return send_json_err(req, "409 Conflict", err);
    return handle_pool_test_get(req);
}

static esp_err_t handle_pool_test_get(httpd_req_t *req)
{
    pool_test_result_t *r = calloc(1, sizeof(*r));
    if (!r) return send_json_err(req, "500 Internal Server Error", "OOM");
    pool_test_get(r);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "id", r->id);
    cJSON_AddBoolToObject(o, "running", r->running);
    cJSON_AddBoolToObject(o, "done", r->done);
    cJSON_AddBoolToObject(o, "pass", r->pass);
    cJSON_AddStringToObject(o, "target", r->target);
    cJSON_AddNumberToObject(o, "slot", r->slot);
    cJSON_AddStringToObject(o, "label", r->label);
    cJSON_AddStringToObject(o, "host", r->host);
    cJSON_AddNumberToObject(o, "port", r->port);
    cJSON_AddStringToObject(o, "protocol", config_store_proto_key(r->protocol));
    cJSON_AddStringToObject(o, "protocol_badge", config_store_proto_badge(r->protocol));
    cJSON *ips = cJSON_AddArrayToObject(o, "resolved");
    for (int i = 0; i < r->resolved_count; i++) cJSON_AddItemToArray(ips, cJSON_CreateString(r->resolved[i]));
    add_num_or_null(o, "dns_ms", r->resolved_count > 0, r->dns_ms);
    add_num_or_null(o, "tcp_ms", r->done && strcmp(r->stage, "dns") != 0 && r->tcp_ms > 0, r->tcp_ms);
    add_num_or_null(o, "handshake_ms", r->done && r->handshake_ms > 0, r->handshake_ms);
    cJSON_AddStringToObject(o, "handshake_kind", r->handshake_kind);
    cJSON_AddNumberToObject(o, "total_ms", r->total_ms);
    cJSON_AddStringToObject(o, "stage", r->stage);
    cJSON_AddStringToObject(o, "error", r->error);
    cJSON_AddStringToObject(o, "detail", r->detail);
    add_num_or_null(o, "finished_unix", r->finished_unix > 0, (double)r->finished_unix);
    free(r);
    return send_json_obj(o ? req : req, o);
}

static esp_err_t handle_time_get(httpd_req_t *req)
{
    return send_json_obj(req, time_json());
}

static esp_err_t handle_time_post(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Invalid request body");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_json_err(req, "400 Bad Request", "Bad JSON");
    nc_time_cfg_t t;
    net_diag_time_get(&t);
    cJSON *f;
    if ((f = cJSON_GetObjectItem(j, "ntp1")) && cJSON_IsString(f)) snprintf(t.ntp1, sizeof(t.ntp1), "%s", f->valuestring);
    if ((f = cJSON_GetObjectItem(j, "ntp2")) && cJSON_IsString(f)) snprintf(t.ntp2, sizeof(t.ntp2), "%s", f->valuestring);
    if ((f = cJSON_GetObjectItem(j, "zone")) && cJSON_IsString(f)) snprintf(t.zone, sizeof(t.zone), "%s", f->valuestring);
    if ((f = cJSON_GetObjectItem(j, "tz")) && cJSON_IsString(f)) snprintf(t.tz, sizeof(t.tz), "%s", f->valuestring);
    cJSON_Delete(j);
    const char *err = nc_time_validate(&t);
    if (err) return send_json_err(req, "400 Bad Request", err);
    if (net_diag_time_set(&t) != ESP_OK) return send_json_err(req, "500 Internal Server Error", "Could not save time settings");
    cJSON *o = time_json();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_obj(req, o);
}

/* ======================= per-chip health ======================= */

static void chip_health_collect(chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN],
                                chip_hs_result_t res[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN])
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bm1373_chain_status_t st;
        bm1373_chain_get_status(c, &st);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            chip_hs_input_t *x = &in[c][i];
            memset(x, 0, sizeof(*x));
            x->powered = ss_board_live(safe_start_hashing_allowed(), s_rt->vcore[c].enabled) && st.initialized;
            x->hashrate_ths = s_rt->chip_hashrate_ths[c][i];
            x->freq_mhz = tune_mgr_hw_chip_freq(c, i);
            if (!x->freq_mhz) x->freq_mhz = st.chip_freq_mhz[i];
            x->nonces = st.chip_nonces[i];
            x->checked = st.chip_checked[i];
            x->hw_errors = st.chip_hw_errors[i];
            tune_mgr_window(c, i, &x->checked_1m, &x->hw_errors_1m);
            x->polls = st.chip_temp_polls[i];
            x->no_reply = st.chip_no_reply[i];
        }
    }
    chip_health_evaluate(in, s_rt->uptime_s, res);
}

static cJSON *chip_health_json(void)
{
    chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    chip_hs_result_t res[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
    tune_mgr_lock();
    chip_health_collect(in, res);
    tune_session_t *ss = tune_mgr_session();
    const tune_settings_t *act = &ss->active;
    uint16_t mode_freq = chip_health_mode_freq(act);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "fw_version", COSTEAN_FW_VERSION);
    cJSON_AddNumberToObject(root, "uptime_s", s_rt->uptime_s);
    const char *rr = restart_report_short_reason();
    cJSON *lr = cJSON_AddObjectToObject(root, "last_restart");
    cJSON_AddStringToObject(lr, "reason", rr);
    cJSON_AddStringToObject(lr, "note", chip_health_restart_note(rr));
    cJSON_AddBoolToObject(lr, "watchdog", strstr(rr, "atchdog") != NULL);

    cJSON_AddNumberToObject(root, "mode_freq_mhz", mode_freq);
    cJSON_AddNumberToObject(root, "work_mode", act->work_mode);
    cJSON_AddStringToObject(root, "tuning_mode", chip_tuning_mode_key(act->mode));
    cJSON_AddNumberToObject(root, "step_mhz", CHIP_HEALTH_STEP_MHZ);
    cJSON_AddNumberToObject(root, "freq_floor_mhz", B30_MIN_FREQ_MHZ);
    cJSON_AddBoolToObject(root, "pending", ss->pending);
    cJSON_AddNumberToObject(root, "seconds_left", tune_session_seconds_left(ss, s_rt->uptime_s));
    bool manual = chip_health_manual_active(act) || chip_health_manual_active(&ss->confirmed);
    cJSON_AddBoolToObject(root, "manual_chip_freq", manual);
    cJSON_AddBoolToObject(root, "autotune_running", tune_mgr_autotune_running());
    cJSON_AddBoolToObject(root, "autotune_allowed", !manual);
    cJSON_AddStringToObject(root, "autotune_note", manual
        ? "Smart AutoTune is paused while manual per-chip frequencies are set. Use \"Reset all to mode default\" to allow it again."
        : "");

    int weak = 0;
    cJSON *chips = cJSON_AddArrayToObject(root, "chips");
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bm1373_chain_status_t st;
        bm1373_chain_get_status(c, &st);
        chip_temp_view_t tv;
        bm1373_chain_get_temps(c, &tv);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            cJSON *ch = cJSON_CreateObject();
            const chip_hs_result_t *r = &res[c][i];
            if (r->state == CHIP_HS_WEAK) weak++;
            cJSON_AddNumberToObject(ch, "index", c * B30_CHIPS_PER_CHAIN + i);
            cJSON_AddNumberToObject(ch, "board", c);
            cJSON_AddNumberToObject(ch, "chip", i);
            cJSON_AddNumberToObject(ch, "address", i * B30_CHIP_ADDR_STRIDE);
            cJSON_AddStringToObject(ch, "state", chip_health_state_key(r->state));
            cJSON_AddBoolToObject(ch, "weak", r->state == CHIP_HS_WEAK);
            cJSON *rs = cJSON_AddArrayToObject(ch, "reasons");
            if (r->reasons & CHIP_HS_REASON_SILENT) cJSON_AddItemToArray(rs, cJSON_CreateString("no nonces"));
            if (r->reasons & CHIP_HS_REASON_LOW_HASH) cJSON_AddItemToArray(rs, cJSON_CreateString("low hashrate"));
            if (r->reasons & CHIP_HS_REASON_ERRORS) cJSON_AddItemToArray(rs, cJSON_CreateString("high errors"));
            if (r->reasons & CHIP_HS_REASON_NO_REPLY) cJSON_AddItemToArray(rs, cJSON_CreateString("no reply"));
            cJSON_AddNumberToObject(ch, "hash_ratio", r->ratio);
            cJSON_AddNumberToObject(ch, "hashrate_ths", in[c][i].hashrate_ths);
            cJSON_AddNumberToObject(ch, "nonces", st.chip_nonces[i]);
            cJSON_AddNumberToObject(ch, "shares_submitted", st.chip_shares_submitted[i]);
            cJSON_AddNumberToObject(ch, "shares_accepted", st.chip_shares_accepted[i]);
            cJSON_AddNumberToObject(ch, "shares_rejected", st.chip_shares_rejected[i]);
            cJSON_AddNumberToObject(ch, "checked", st.chip_checked[i]);
            cJSON_AddNumberToObject(ch, "hw_errors", st.chip_hw_errors[i]);
            cJSON_AddNumberToObject(ch, "hw_error_pct", r->error_pct);
            { uint32_t wck, wer; tune_mgr_window(c, i, &wck, &wer);
              cJSON_AddNumberToObject(ch, "checked_1m", wck);
              cJSON_AddNumberToObject(ch, "hw_errors_1m", wer); }
            cJSON_AddNumberToObject(ch, "hw_error_1m_pct", r->error_1m_pct);
            cJSON_AddNumberToObject(ch, "unknown_job", st.chip_unknown_job[i]);
            cJSON_AddNumberToObject(ch, "temp_polls", st.chip_temp_polls[i]);
            cJSON_AddNumberToObject(ch, "no_reply", st.chip_no_reply[i]);
            cJSON_AddNumberToObject(ch, "no_reply_pct", r->no_reply_pct);
            cJSON_AddNumberToObject(ch, "set_freq_mhz", chip_tuning_chip_freq(act, c, i));
            cJSON_AddNumberToObject(ch, "confirmed_freq_mhz", chip_tuning_chip_freq(&ss->confirmed, c, i));
            cJSON_AddNumberToObject(ch, "freq_mhz", in[c][i].freq_mhz);
            cJSON_AddBoolToObject(ch, "manual", chip_tuning_chip_freq(act, c, i) != mode_freq);
            add_temp_json(ch, "temp_c", tv.chip_valid[i], tv.display_c[i]);
            cJSON_AddBoolToObject(ch, "temp_valid", tv.chip_valid[i]);
            cJSON_AddItemToArray(chips, ch);
        }
    }
    cJSON_AddNumberToObject(root, "weak_count", weak);
    cJSON_AddBoolToObject(root, "safe_start", !safe_start_hashing_allowed());
    tune_mgr_unlock();
    return root;
}

static esp_err_t handle_chip_health_get(httpd_req_t *req)
{
    return send_json_obj(req, chip_health_json());
}

static esp_err_t handle_chips_get(httpd_req_t *req)
{
    return send_json_obj(req, chips_json());
}

static bool json_num(cJSON *o, const char *k, double *out)
{
    cJSON *f = cJSON_GetObjectItem(o, k);
    if (!f || !cJSON_IsNumber(f)) return false;
    *out = f->valuedouble;
    return true;
}

/* Build trial settings from the request on top of the current active settings.
 * Returns NULL on success or an error message. */
static const char *parse_tuning_request(cJSON *root, tune_settings_t *t, bool *changed)
{
    *changed = false;
    tune_settings_t base = *t;
    cJSON *f;
    bool mode_given = false;
    if ((f = cJSON_GetObjectItem(root, "mode"))) {
        int m = cJSON_IsString(f) ? chip_tuning_mode_from_str(f->valuestring) :
                cJSON_IsNumber(f) ? f->valueint : -1;
        if (m < 0 || m > B30_TUNE_CHIP) return "mode must be sync, board or chip";
        mode_given = true;
        if (m != t->mode) {
            /* Carry current effective values into the new mode. */
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                t->board_volt[c] = chip_tuning_board_volt(&base, c);
                for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t->chip_freq[c][i] = chip_tuning_chip_freq(&base, c, i);
                t->board_freq[c] = t->chip_freq[c][0];
            }
            if (m == B30_TUNE_BOARD) {
                for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                    uint16_t mx = t->chip_freq[c][0];
                    for (int i = 1; i < B30_CHIPS_PER_CHAIN; i++) if (t->chip_freq[c][i] > mx) mx = t->chip_freq[c][i];
                    t->board_freq[c] = mx;
                }
            }
            t->mode = (uint8_t)m;
            t->work_mode = B30_MODE_CUSTOM;
            *changed = true;
        }
    }
    double v;
    if (json_num(root, "volt_mv", &v)) {
        const char *e = chip_tuning_check_volt(v);
        if (e) return e;
        t->volt_mv = (uint16_t)lrint(v);
        t->board_volt[0] = t->board_volt[1] = t->volt_mv;
        *changed = true;
    }
    if (json_num(root, "freq_mhz", &v)) {
        const char *e = chip_tuning_check_freq(v);
        if (e) return e;
        t->freq_mhz = chip_tuning_snap_freq((float)v);
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            t->board_freq[c] = t->freq_mhz;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t->chip_freq[c][i] = t->freq_mhz;
        }
        *changed = true;
    }
    cJSON *bv = cJSON_GetObjectItem(root, "board_volt_mv");
    if (cJSON_IsArray(bv)) {
        for (int c = 0; c < B30_CHAIN_COUNT && c < cJSON_GetArraySize(bv); c++) {
            cJSON *e = cJSON_GetArrayItem(bv, c);
            if (!e || cJSON_IsNull(e)) continue;
            if (!cJSON_IsNumber(e)) return "board_volt_mv must contain numbers";
            const char *err = chip_tuning_check_volt(e->valuedouble);
            if (err) return err;
            if (t->mode == B30_TUNE_SYNC && c == 1 && lrint(e->valuedouble) != t->board_volt[0])
                return "In Synchronized mode Board 1 follows Board 0; set Board 0 voltage";
            t->board_volt[c] = (uint16_t)lrint(e->valuedouble);
            if (c == 0) t->volt_mv = t->board_volt[0];
            *changed = true;
        }
    }
    cJSON *bf = cJSON_GetObjectItem(root, "board_freq_mhz");
    if (cJSON_IsArray(bf)) {
        for (int c = 0; c < B30_CHAIN_COUNT && c < cJSON_GetArraySize(bf); c++) {
            cJSON *e = cJSON_GetArrayItem(bf, c);
            if (!e || cJSON_IsNull(e)) continue;
            if (!cJSON_IsNumber(e)) return "board_freq_mhz must contain numbers";
            const char *err = chip_tuning_check_freq(e->valuedouble);
            if (err) return err;
            uint16_t fq = chip_tuning_snap_freq((float)e->valuedouble);
            t->board_freq[c] = fq;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t->chip_freq[c][i] = fq;
            if (t->mode == B30_TUNE_CHIP) t->mode = B30_TUNE_BOARD;
            *changed = true;
        }
    }
    cJSON *cf = cJSON_GetObjectItem(root, "chip_freq_mhz");
    if (cJSON_IsArray(cf)) {
        bool any = false;
        for (int c = 0; c < B30_CHAIN_COUNT && c < cJSON_GetArraySize(cf); c++) {
            cJSON *row = cJSON_GetArrayItem(cf, c);
            if (!cJSON_IsArray(row)) continue;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN && i < cJSON_GetArraySize(row); i++) {
                cJSON *e = cJSON_GetArrayItem(row, i);
                if (!e || cJSON_IsNull(e)) continue;
                if (!cJSON_IsNumber(e)) return "chip_freq_mhz must contain numbers";
                const char *err = chip_tuning_check_freq(e->valuedouble);
                if (err) return err;
                t->chip_freq[c][i] = chip_tuning_snap_freq((float)e->valuedouble);
                any = true;
            }
        }
        if (any) {
            if (t->mode == B30_TUNE_SYNC && !mode_given) {
                /* Per-chip edit without an explicit mode: leave Synchronized mode. */
                t->mode = B30_TUNE_CHIP;
            }
            /* In Synchronized mode chip_tuning_normalize() copies Board 0 chips to Board 1. */
            if (t->mode == B30_TUNE_BOARD) t->mode = B30_TUNE_CHIP;
            t->work_mode = B30_MODE_CUSTOM;
            *changed = true;
        }
    }
    if (*changed) t->work_mode = B30_MODE_CUSTOM;
    chip_tuning_normalize(t);
    return NULL;
}

static void fill_profile_from_settings(const tune_settings_t *t, const char *name, b30_tune_profile_t *p)
{
    memset(p, 0, sizeof(*p));
    p->used = true;
    snprintf(p->name, sizeof(p->name), "%s", name ? name : "");
    p->mode = t->mode;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        p->board_volt_mv[c] = chip_tuning_board_volt(t, c);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) p->chip_freq_mhz[c][i] = chip_tuning_chip_freq(t, c, i);
    }
}

static void settings_from_profile(const b30_tune_profile_t *p, tune_settings_t *t)
{
    memset(t, 0, sizeof(*t));
    t->mode = p->mode <= 2 ? p->mode : 0;
    t->work_mode = B30_MODE_CUSTOM;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        t->board_volt[c] = p->board_volt_mv[c];
        t->board_freq[c] = p->chip_freq_mhz[c][0];
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t->chip_freq[c][i] = p->chip_freq_mhz[c][i];
    }
    t->volt_mv = t->board_volt[0];
    t->freq_mhz = t->chip_freq[0][0];
    chip_tuning_normalize(t);
}

static const char *check_profile_limits(const b30_tune_profile_t *p)
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        const char *e = chip_tuning_check_volt(p->board_volt_mv[c]);
        if (e) return e;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            e = chip_tuning_check_freq(p->chip_freq_mhz[c][i]);
            if (e) return e;
        }
    }
    return NULL;
}

static esp_err_t handle_tuning_post(httpd_req_t *req)
{
    char *buf = read_body(req, 4096);
    if (!buf) return send_json_err(req, "400 Bad Request", "Invalid body");
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    if (!cJSON_IsObject(root)) { cJSON_Delete(root); return send_json_err(req, "400 Bad Request", "Bad JSON"); }
    cJSON *a = cJSON_GetObjectItem(root, "action");
    const char *action = cJSON_IsString(a) ? a->valuestring : "apply";
    const char *err = NULL;
    const char *notice = NULL;
    int http_conflict = 0;

    tune_mgr_lock();
    tune_session_t *ss = tune_mgr_session();

    if (strcmp(action, "apply") == 0 || strcmp(action, "mirror") == 0 || strcmp(action, "load_profile") == 0) {
        if (s_rt->fault != SAFETY_OK) { err = "Safety shutdown is active; tuning is locked"; http_conflict = 1; }
        else if (tune_mgr_autotune_running()) { err = "Stop Smart AutoTune before changing settings"; http_conflict = 1; }
        else {
            tune_settings_t t = ss->active;
            if (strcmp(action, "mirror") == 0) {
                for (int c = 0; c < 1; c++) {}
                if (t.mode == B30_TUNE_SYNC) { err = "Mirror is only needed in Independent mode"; }
                else {
                    for (int c = 0; c < B30_CHAIN_COUNT; c++)
                        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t.chip_freq[c][i] = chip_tuning_chip_freq(&ss->active, c, i);
                    t.board_volt[0] = chip_tuning_board_volt(&ss->active, 0);
                    chip_tuning_mirror(&t);
                    notice = "Board 0 voltage and chip frequencies copied to Board 1 (trial)";
                    if (!err) tune_mgr_apply(&t);
                }
            } else if (strcmp(action, "load_profile") == 0) {
                double idx = -1;
                if (!json_num(root, "index", &idx) || idx < 0 || idx >= B30_TUNE_PROFILES || !s_cfg->profiles[(int)idx].used) {
                    err = "Unknown profile";
                } else if ((err = check_profile_limits(&s_cfg->profiles[(int)idx])) == NULL) {
                    settings_from_profile(&s_cfg->profiles[(int)idx], &t);
                    tune_mgr_apply(&t);
                    notice = "Profile applied as a trial; confirm to keep it";
                }
            } else {
                bool changed = false;
                err = parse_tuning_request(root, &t, &changed);
                if (!err) {
                    tune_event_t ev = tune_mgr_apply(&t);
                    notice = ev == TUNE_EV_TRIAL_STARTED ? "Trial applied; confirm within 60 s to keep it" : "Settings unchanged";
                }
            }
        }
    } else if (strcmp(action, "confirm") == 0) {
        if (tune_mgr_autotune_running()) tune_mgr_autotune_stop("settings confirmed");
        if (tune_mgr_confirm() == TUNE_EV_NONE) notice = "Nothing to confirm";
        else notice = "Settings confirmed and saved";
    } else if (strcmp(action, "revert") == 0) {
        if (tune_mgr_revert() == TUNE_EV_NONE) notice = "No trial pending";
        else notice = "Reverted to last confirmed settings";
    } else if (strcmp(action, "preset") == 0) {
        cJSON *p = cJSON_GetObjectItem(root, "preset");
        int preset = -1;
        if (cJSON_IsString(p)) {
            if (!strcmp(p->valuestring, "eco")) preset = B30_MODE_ECO;
            else if (!strcmp(p->valuestring, "normal")) preset = B30_MODE_NORMAL;
            else if (!strcmp(p->valuestring, "turbo")) preset = B30_MODE_TURBO;
        } else if (cJSON_IsNumber(p) && p->valueint >= 0 && p->valueint <= 2) preset = p->valueint;
        if (preset < 0) err = "preset must be eco, normal or turbo";
        else if (s_rt->fault != SAFETY_OK) { err = "Safety shutdown is active; tuning is locked"; http_conflict = 1; }
        else {
            if (tune_mgr_autotune_running()) tune_mgr_autotune_stop("preset selected");
            tune_settings_t t;
            chip_tuning_preset(&t, (uint8_t)preset);
            tune_mgr_apply(&t);
            notice = "Preset applied as a trial; confirm within 60 s to keep it";
        }
    } else if (strcmp(action, "save_profile") == 0) {
        cJSON *nm = cJSON_GetObjectItem(root, "name");
        double idx = -1;
        int slot = -1;
        if (json_num(root, "index", &idx) && idx >= 0 && idx < B30_TUNE_PROFILES) slot = (int)idx;
        if (slot < 0) for (int p = 0; p < B30_TUNE_PROFILES; p++) if (!s_cfg->profiles[p].used) { slot = p; break; }
        if (!cJSON_IsString(nm) || !nm->valuestring[0]) err = "Profile name required";
        else if (strlen(nm->valuestring) >= B30_PROFILE_NAME_LEN) err = "Profile name too long (max 23 characters)";
        else if (slot < 0) err = "All 5 profile slots are used; delete one first";
        else {
            const tune_settings_t *src = &ss->confirmed;
            fill_profile_from_settings(src, nm->valuestring, &s_cfg->profiles[slot]);
            if (tune_mgr_save_config(s_cfg) != ESP_OK) err = "Could not save profile";
            else {
                event_log_record(EV_INFO, EV_CAT_TUNING, "Tuning profile %d saved: %s", slot + 1, nm->valuestring);
                notice = "Profile saved";
            }
        }
    } else if (strcmp(action, "delete_profile") == 0) {
        double idx = -1;
        if (!json_num(root, "index", &idx) || idx < 0 || idx >= B30_TUNE_PROFILES) err = "Unknown profile";
        else {
            memset(&s_cfg->profiles[(int)idx], 0, sizeof(b30_tune_profile_t));
            tune_mgr_save_config(s_cfg);
            notice = "Profile deleted";
        }
    } else if (strcmp(action, "set_default") == 0) {
        if (ss->pending) { err = "Confirm or revert the current trial first"; http_conflict = 1; }
        else {
            fill_profile_from_settings(&ss->confirmed, "My default", &s_cfg->boot_default);
            s_cfg->boot_default_set = true;
            if (tune_mgr_save_config(s_cfg) != ESP_OK) err = "Could not save boot default";
            else {
                event_log_record(EV_INFO, EV_CAT_TUNING, "Current confirmed tuning stored as the boot default (NVS)");
                notice = "Saved as boot default";
            }
        }
    } else if (strcmp(action, "clear_default") == 0) {
        s_cfg->boot_default_set = false;
        tune_mgr_save_config(s_cfg);
        notice = "Boot default cleared";
    } else if (strcmp(action, "set_volt_step") == 0) {
        double v;
        if (!json_num(root, "volt_step_limit_mv", &v) || v < 5 || v > 100) err = "Voltage step limit must be 5..100 mV";
        else {
            s_cfg->volt_step_limit_mv = (uint8_t)lrint(v);
            tune_mgr_save_config(s_cfg);
            notice = "Voltage step limit saved";
        }
    } else if (strcmp(action, "safe_start_start") == 0 || strcmp(action, "safe_start_return") == 0) {
        /* Start hashing / Return to safe start. The control loop does the power sequencing. */
        if (strcmp(action, "safe_start_start") == 0) {
            if (safe_start_hashing_allowed()) { err = "Hashing is already allowed"; http_conflict = 1; }
            else if (s_rt->fault != SAFETY_OK) { err = "Safety shutdown is active; clear it before starting hashing"; http_conflict = 1; }
            else { safe_start_request_start(); notice = "Starting hashing in Eco"; }
        } else {
            if (!safe_start_hashing_allowed()) { err = "Already in safe start"; http_conflict = 1; }
            else { safe_start_request_return(); notice = "Returning to safe start; boards will be unpowered"; }
        }
    } else if (strcmp(action, "chip_step") == 0 || strcmp(action, "chip_reset") == 0) {
        /* manual per-chip frequency from the Chip Health card, through the normal trial path. */
        if (s_rt->fault != SAFETY_OK) { err = "Safety shutdown is active; tuning is locked"; http_conflict = 1; }
        else if (tune_mgr_autotune_running()) { err = "Stop Smart AutoTune before changing chip frequencies"; http_conflict = 1; }
        else if (strcmp(action, "chip_reset") == 0) {
            tune_settings_t t = ss->active;
            uint16_t mf = chip_health_mode_freq(&t);
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                t.board_freq[c] = mf;
                for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t.chip_freq[c][i] = mf;
            }
            if (t.work_mode == B30_MODE_CUSTOM && t.mode == B30_TUNE_CHIP) {
                /* keep independent board voltages, but every chip back at the mode frequency */
            }
            tune_mgr_apply(&t);
            notice = "All chips set back to the mode frequency (trial); confirm within 60 s to keep it";
        } else {
            double b, i, d;
            if (!json_num(root, "board", &b) || !json_num(root, "chip", &i) || !json_num(root, "delta_mhz", &d) ||
                b < 0 || b >= B30_CHAIN_COUNT || i < 0 || i >= B30_CHIPS_PER_CHAIN || d < -50.0 || d > 50.0) {
                err = "chip_step needs board (0-1), chip (0-2) and delta_mhz (-50..50)";
            } else {
                tune_settings_t t = ss->active;
                int bc = (int)b, ic = (int)i;
                uint16_t mf = chip_health_mode_freq(&t);
                for (int c = 0; c < B30_CHAIN_COUNT; c++)
                    for (int k = 0; k < B30_CHIPS_PER_CHAIN; k++) t.chip_freq[c][k] = chip_tuning_chip_freq(&t, c, k);
                uint16_t cur = t.chip_freq[bc][ic];
                uint16_t nf = chip_health_step(cur, d, mf);
                if (t.mode == B30_TUNE_SYNC) {
                    t.board_volt[0] = t.board_volt[1] = t.volt_mv;
                } else {
                    t.board_volt[0] = chip_tuning_board_volt(&t, 0);
                    t.board_volt[1] = chip_tuning_board_volt(&t, 1);
                }
                t.mode = B30_TUNE_CHIP;
                t.work_mode = B30_MODE_CUSTOM;
                t.chip_freq[bc][ic] = nf;
                tune_mgr_apply(&t);
                notice = nf == cur ? "Chip frequency unchanged (limit reached)" : "Chip frequency trial applied; confirm within 60 s to keep it";
            }
        }
    } else if (strcmp(action, "autotune_start") == 0) {
        cJSON *g = cJSON_GetObjectItem(root, "goal");
        uint8_t goal = AUTOTUNE_BALANCED;
        if (cJSON_IsString(g)) {
            if (!strcmp(g->valuestring, "efficiency")) goal = AUTOTUNE_EFFICIENCY;
            else if (!strcmp(g->valuestring, "max_hashrate")) goal = AUTOTUNE_MAX_HASH;
        }
        cJSON *ack = cJSON_GetObjectItem(root, "acknowledge");
        if (!cJSON_IsTrue(ack)) err = "Smart AutoTune needs explicit confirmation (acknowledge: true)";
        else if (ss->pending) { err = "Confirm or revert the current trial before starting Smart AutoTune"; http_conflict = 1; }
        else if (!chip_health_autotune_allowed(&ss->active) || !chip_health_autotune_allowed(&ss->confirmed)) {
            err = "Smart AutoTune is paused while manual per-chip frequencies are set; reset all chips to the mode default first";
            http_conflict = 1;
        }
        else if (tune_mgr_autotune_start(goal) != ESP_OK) { err = "Safety shutdown is active"; http_conflict = 1; }
        else notice = "Smart AutoTune started";
    } else if (strcmp(action, "autotune_stop") == 0) {
        tune_mgr_autotune_stop("stopped by user");
        notice = "Smart AutoTune stopped";
    } else {
        err = "Unknown action";
    }
    tune_mgr_unlock();
    cJSON_Delete(root);

    if (err) return send_json_err(req, http_conflict ? "409 Conflict" : "400 Bad Request", err);
    cJSON *resp = chips_json();
    cJSON_AddBoolToObject(resp, "ok", true);
    if (notice) cJSON_AddStringToObject(resp, "notice", notice);
    return send_json_obj(req, resp);
}

static esp_err_t handle_reset_errors(httpd_req_t *req)
{
    tune_mgr_lock();
    bm1373_chain_reset_error_counters();
    tune_mgr_reset_windows();
    tune_mgr_unlock();
    event_log_record(EV_INFO, EV_CAT_TUNING, "Per-chip error counters reset");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}


static esp_err_t handle_block_dismiss(httpd_req_t *req)
{
    block_found_dismiss();
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_obj(req, o);
}

static esp_err_t handle_block_test(httpd_req_t *req)
{
    int secs = 30;
    char *body = read_body(req, 256);
    if (body) {
        cJSON *j = cJSON_Parse(body);
        free(body);
        if (j) {
            cJSON *f = cJSON_GetObjectItem(j, "seconds");
            if (cJSON_IsNumber(f)) secs = f->valueint;
            cJSON_Delete(j);
        }
    }
    if (secs < 5 || secs > 120) return send_json_err(req, "400 Bad Request", "Test duration must be 5 to 120 seconds");
    if (!block_found_test(secs)) return send_json_err(req, "409 Conflict", "real block pending");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "seconds", secs);
    cJSON_AddBoolToObject(o, "counted", false);
    return send_json_obj(req, o);
}

static cJSON *discord_json(void)
{
    discord_cfg_t c;
    discord_alerts_get(&c);
    cJSON *o = cJSON_CreateObject();
    char mask[192];
    discord_alerts_mask(mask, sizeof(mask));
    cJSON_AddStringToObject(o, "webhook_preview", mask);
    cJSON_AddBoolToObject(o, "configured", discord_alerts_configured());
    cJSON_AddBoolToObject(o, "enabled", c.enabled);
    cJSON_AddBoolToObject(o, "block_found", c.block_found);
    cJSON_AddBoolToObject(o, "best_diff", c.best_diff);
    cJSON_AddBoolToObject(o, "offline", c.offline);
    cJSON_AddBoolToObject(o, "overheat", c.overheat);
    cJSON_AddNumberToObject(o, "status_minutes", c.status_minutes);
    return o;
}

static esp_err_t handle_discord_get(httpd_req_t *req) { return send_json_obj(req, discord_json()); }

static esp_err_t handle_discord_post(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Invalid request body");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!j) return send_json_err(req, "400 Bad Request", "Bad JSON");
    discord_cfg_t c;
    discord_alerts_get(&c);
    cJSON *f;
    if ((f = cJSON_GetObjectItem(j, "webhook")) && cJSON_IsString(f) && f->valuestring[0] && !strstr(f->valuestring, "****"))
        snprintf(c.webhook, sizeof(c.webhook), "%s", f->valuestring);
    if ((f = cJSON_GetObjectItem(j, "enabled")) && cJSON_IsBool(f)) c.enabled = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "block_found")) && cJSON_IsBool(f)) c.block_found = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "best_diff")) && cJSON_IsBool(f)) c.best_diff = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "offline")) && cJSON_IsBool(f)) c.offline = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "overheat")) && cJSON_IsBool(f)) c.overheat = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "status_minutes")) && cJSON_IsNumber(f)) c.status_minutes = (uint16_t)f->valueint;
    cJSON_Delete(j);
    char err[96] = {0};
    if (!discord_alerts_set(&c, err, sizeof(err))) return send_json_err(req, "400 Bad Request", err[0] ? err : "Could not save alerts");
    cJSON *o = discord_json();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_obj(req, o);
}

static esp_err_t handle_discord_test(httpd_req_t *req)
{
    if (!discord_alerts_send_test()) return send_json_err(req, "400 Bad Request", "Save a Discord webhook first");
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_obj(req, o);
}


/* ---------------- schedule and standby ---------------- */

static void add_standby_status(cJSON *root)
{
    standby_status_t st;
    standby_mgr_status(&st);
    cJSON *sb = cJSON_AddObjectToObject(root, "standby");
    cJSON_AddStringToObject(sb, "mode", sb_mode_key(st.mode));
    const char *rk[] = { "none", "schedule", "manual", "fault", "boot" };
    cJSON_AddStringToObject(sb, "reason", rk[st.reason <= SB_REASON_BOOT ? st.reason : 0]);
    cJSON_AddStringToObject(sb, "phase", st.phase);
    cJSON_AddBoolToObject(sb, "boards_off", st.boards_off);
    cJSON_AddBoolToObject(sb, "clock_valid", st.clock_valid);
    add_num_or_null(sb, "until", st.until_utc > 0, (double)st.until_utc);
    if (st.until_hhmm[0]) cJSON_AddStringToObject(sb, "until_hhmm", st.until_hhmm);
    else cJSON_AddNullToObject(sb, "until_hhmm");
    cJSON_AddNumberToObject(sb, "fan_pct", st.fan_pct);
    cJSON_AddNumberToObject(sb, "fan_now_pct", st.fan_now_pct);
    cJSON_AddBoolToObject(sb, "shutdown_failed", st.shutdown_failed);
    cJSON_AddBoolToObject(sb, "hold_timed_out", st.hold_timed_out);

    cJSON *sc = cJSON_AddObjectToObject(root, "schedule");
    cJSON_AddBoolToObject(sc, "enabled", st.sched_enabled);
    if (st.active_window >= 0) cJSON_AddNumberToObject(sc, "active_window", st.active_window);
    else cJSON_AddNullToObject(sc, "active_window");
    cJSON_AddStringToObject(sc, "active_window_name", st.active_window_name);
    cJSON_AddStringToObject(sc, "profile", st.profile_action == SCHED_ACT_STANDBY ? "none" : sched_action_key(st.profile_action));
    if (st.profile_action == SCHED_ACT_SAVED) cJSON_AddNumberToObject(sc, "profile_index", st.profile_index);
    else cJSON_AddNullToObject(sc, "profile_index");
    cJSON_AddStringToObject(sc, "profile_mode", sp_mode_key(st.profile_mode));
}

static cJSON *schedule_json(void)
{
    sched_cfg_t *c = calloc(1, sizeof(*c));
    cJSON *o = cJSON_CreateObject();
    if (!c) return o;
    standby_mgr_get_config(c);
    cJSON_AddBoolToObject(o, "enabled", c->enabled);
    cJSON_AddNumberToObject(o, "standby_fan_pct", c->standby_fan_pct);
    cJSON_AddNumberToObject(o, "standby_fan_min_pct", SCHED_FAN_FLOOR);
    cJSON_AddNumberToObject(o, "max_windows", SCHED_MAX_WINDOWS);
    cJSON *arr = cJSON_AddArrayToObject(o, "windows");
    for (int i = 0; i < c->count; i++) {
        const sched_window_t *w = &c->win[i];
        cJSON *j = cJSON_CreateObject();
        cJSON_AddBoolToObject(j, "on", w->enabled);
        cJSON_AddNumberToObject(j, "days", w->days);
        cJSON_AddNumberToObject(j, "start", w->start_min);
        cJSON_AddNumberToObject(j, "end", w->end_min);
        cJSON_AddStringToObject(j, "action", w->action == SCHED_ACT_STANDBY ? "standby" : "profile");
        cJSON_AddStringToObject(j, "profile", w->action == SCHED_ACT_STANDBY ? "none" : sched_action_key(w->action));
        if (w->action == SCHED_ACT_SAVED) cJSON_AddNumberToObject(j, "profile_index", w->profile_index);
        else cJSON_AddNullToObject(j, "profile_index");
        cJSON_AddStringToObject(j, "name", w->name);
        cJSON_AddItemToArray(arr, j);
    }
    free(c);
    standby_status_t st;
    standby_mgr_status(&st);
    cJSON_AddBoolToObject(o, "clock_valid", st.clock_valid);
    if (st.active_window >= 0) cJSON_AddNumberToObject(o, "active_window", st.active_window);
    else cJSON_AddNullToObject(o, "active_window");
    nc_time_cfg_t t;
    net_diag_time_get(&t);
    cJSON_AddStringToObject(o, "tz", t.zone);
    cJSON_AddStringToObject(o, "tz_rule", t.tz);
    return o;
}

static esp_err_t handle_schedule_get(httpd_req_t *req) { return send_json_obj(req, schedule_json()); }

static esp_err_t handle_schedule_post(httpd_req_t *req)
{
    char *body = read_body(req, 4096);
    if (!body) return send_json_err(req, "400 Bad Request", "Invalid request body");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return send_json_err(req, "400 Bad Request", "Bad JSON"); }
    sched_cfg_t *c = calloc(1, sizeof(*c));
    if (!c) { cJSON_Delete(j); return send_json_err(req, "500 Internal Server Error", "Out of memory"); }
    standby_mgr_get_config(c);
    const char *err = NULL;
    cJSON *f;
    if ((f = cJSON_GetObjectItem(j, "enabled"))) {
        if (!cJSON_IsBool(f)) err = "enabled must be true or false";
        else c->enabled = cJSON_IsTrue(f);
    }
    if (!err && (f = cJSON_GetObjectItem(j, "standby_fan_pct"))) {
        if (!cJSON_IsNumber(f) || f->valueint < SCHED_FAN_FLOOR || f->valueint > 100) err = "standby_fan_pct must be 15-100";
        else c->standby_fan_pct = (uint8_t)f->valueint;
    }
    if (!err && (f = cJSON_GetObjectItem(j, "windows"))) {
        if (!cJSON_IsArray(f)) err = "windows must be an array";
        else if (cJSON_GetArraySize(f) > SCHED_MAX_WINDOWS) err = "at most 8 windows";
        else {
            c->count = 0;
            cJSON *w;
            cJSON_ArrayForEach(w, f) {
                if (err) break;
                if (!cJSON_IsObject(w)) { err = "window must be an object"; break; }
                sched_window_t *d = &c->win[c->count];
                memset(d, 0, sizeof(*d));
                d->profile_index = -1;
                cJSON *x = cJSON_GetObjectItem(w, "on");
                d->enabled = x ? cJSON_IsTrue(x) : true;
                if ((x = cJSON_GetObjectItem(w, "days"))) {
                    if (!cJSON_IsNumber(x) || x->valueint < 0 || x->valueint > 127) { err = "days must be 0-127"; break; }
                    d->days = (uint8_t)x->valueint;
                } else d->days = 0x7f;
                if ((x = cJSON_GetObjectItem(w, "start"))) {
                    if (!cJSON_IsNumber(x) || x->valueint < 0 || x->valueint > 1439) { err = "start must be 0-1439"; break; }
                    d->start_min = (uint16_t)x->valueint;
                }
                if ((x = cJSON_GetObjectItem(w, "end"))) {
                    if (!cJSON_IsNumber(x) || x->valueint < 0 || x->valueint > 1439) { err = "end must be 0-1439"; break; }
                    d->end_min = (uint16_t)x->valueint;
                }
                const char *act = NULL, *prof = NULL;
                if ((x = cJSON_GetObjectItem(w, "action")) && cJSON_IsString(x)) act = x->valuestring;
                if ((x = cJSON_GetObjectItem(w, "profile")) && cJSON_IsString(x)) prof = x->valuestring;
                if (act && !strcmp(act, "standby")) d->action = SCHED_ACT_STANDBY;
                else if (act && strcmp(act, "profile")) {
                    int a = sched_action_from_key(act);
                    if (a < 0) { err = "action must be standby or profile"; break; }
                    d->action = (uint8_t)a;
                } else {
                    int a = prof ? sched_action_from_key(prof) : -1;
                    if (a < 0) { err = "profile must be eco, normal, turbo, custom or saved"; break; }
                    d->action = (uint8_t)a;
                }
                if ((x = cJSON_GetObjectItem(w, "profile_index")) && cJSON_IsNumber(x)) d->profile_index = (int8_t)x->valueint;
                if (d->action == SCHED_ACT_SAVED && d->profile_index < 0) { err = "profile_index required for a saved profile"; break; }
                if ((x = cJSON_GetObjectItem(w, "name")) && cJSON_IsString(x)) snprintf(d->name, sizeof(d->name), "%s", x->valuestring);
                c->count++;
            }
        }
    }
    cJSON_Delete(j);
    if (!err) err = standby_mgr_set_config(c);
    free(c);
    if (err) return send_json_err(req, "400 Bad Request", err);
    cJSON *o = schedule_json();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json_obj(req, o);
}

static esp_err_t standby_reply(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    add_standby_status(o);
    return send_json_obj(req, o);
}

static esp_err_t handle_standby_post(httpd_req_t *req)
{
    bool conflict = false;
    const char *e = standby_mgr_request_standby(&conflict);
    if (e) return send_json_err(req, conflict ? "409 Conflict" : "400 Bad Request", e);
    return standby_reply(req);
}

static esp_err_t handle_resume_post(httpd_req_t *req)
{
    bool conflict = false;
    const char *e = standby_mgr_request_resume(&conflict);
    if (e) return send_json_err(req, conflict ? "409 Conflict" : "400 Bad Request", e);
    return standby_reply(req);
}

static esp_err_t handle_restart_get(httpd_req_t *req)
{
    rr_history_t *h = calloc(1, sizeof(*h));
    if (!h) return send_json_err(req, "500 Internal Server Error", "OOM");
    restart_report_history(h);
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "reason", restart_report_short_reason());
    cJSON *arr = cJSON_AddArrayToObject(root, "reports");
    for (int i = 0; i < h->count && i < RR_KEEP; i++) {
        const rr_report_t *r = &h->r[i];
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "reason", r->reason);
        cJSON_AddNumberToObject(o, "uptime_s", r->uptime_s);
        cJSON_AddNumberToObject(o, "hashrate_ths", r->hashrate_ths);
        cJSON_AddNumberToObject(o, "chip_c", r->chip_c);
        cJSON_AddNumberToObject(o, "board_c", r->board_c);
        cJSON_AddNumberToObject(o, "vr_c", r->vr_c);
        cJSON_AddNumberToObject(o, "power_w", r->power_w);
        cJSON_AddStringToObject(o, "pool", r->pool);
        if (r->panic_pc) {
            char pc[16];
            snprintf(pc, sizeof(pc), "0x%08lx", (unsigned long)r->panic_pc);
            cJSON_AddStringToObject(o, "panic_pc", pc);
            cJSON *bt = cJSON_AddArrayToObject(o, "backtrace");
            for (int k = 0; k < r->panic_bt_n; k++) {
                char b[16];
                snprintf(b, sizeof(b), "0x%08lx", (unsigned long)r->panic_bt[k]);
                cJSON_AddItemToArray(bt, cJSON_CreateString(b));
            }
        }
        cJSON_AddStringToObject(o, "logs", r->logs);
        cJSON_AddItemToArray(arr, o);
    }
    free(h);
    return send_json_obj(req, root);
}


/* ======================= Wi-Fi setup ======================= */

/* True if this request arrived on the setup network (local address 192.168.4.1). */
/* The ESP-IDF HTTP server uses dual-stack IPv6 sockets, so IPv4 clients usually
 * appear as IPv4-mapped IPv6 addresses. */
static uint32_t sock_ipv4(const struct sockaddr_storage *ss)
{
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *a = (const struct sockaddr_in *)ss;
        return ntohl(a->sin_addr.s_addr);
    }
#if CONFIG_LWIP_IPV6
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *a = (const struct sockaddr_in6 *)ss;
        uint8_t b[16];
        memcpy(b, &a->sin6_addr, sizeof(b));
        static const uint8_t mapped[12] = {0,0,0,0,0,0,0,0,0,0,0xff,0xff};
        if (memcmp(b, mapped, sizeof(mapped)) == 0)
            return ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) | ((uint32_t)b[14] << 8) | b[15];
    }
#endif
    return 0;
}

static bool req_from_setup_ap(httpd_req_t *req)
{
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0) return true; /* cannot identify the client: restrict access */
    struct sockaddr_storage local = {0}, peer = {0};
    socklen_t len = sizeof(local), plen = sizeof(peer);
    if (getsockname(fd, (struct sockaddr *)&local, &len) != 0) return true;
    if (sock_ipv4(&local) == 0xC0A80401u) return true;
    if (getpeername(fd, (struct sockaddr *)&peer, &plen) == 0 &&
        (sock_ipv4(&peer) & 0xFFFFFF00u) == 0xC0A80400u) return true;
    return false;
}

static bool host_is_known_to_setup(httpd_req_t *req)
{
    char host[96] = {0};
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    return strcmp(host, SETUP_AP_IP) == 0 || strcmp(host, SETUP_AP_IP ":80") == 0;
}

static const char *method_name(int m)
{
    switch (m) {
    case HTTP_GET: return "GET";
    case HTTP_POST: return "POST";
    case HTTP_PUT: return "PUT";
    case HTTP_DELETE: return "DELETE";
    default: return "OTHER";
    }
}

static esp_err_t redirect_to_setup(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" SETUP_AP_IP "/setup");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t setup_forbidden(httpd_req_t *req)
{
    return send_json_err(req, "403 Forbidden", "Finish Wi-Fi setup first");
}

/* Every registered handler goes through here. Clients on the setup network only get setup endpoints. */
static esp_err_t setup_gate(httpd_req_t *req)
{
    esp_err_t (*next)(httpd_req_t *) = (esp_err_t (*)(httpd_req_t *))req->user_ctx;
    if (req_from_setup_ap(req)) {
        const char *m = method_name(req->method);
        setup_path_t kind = setup_classify_path(req->uri);
        if (kind == SETUP_PATH_PORTAL) return redirect_to_setup(req);
        if (req->method == HTTP_GET && !host_is_known_to_setup(req)) return redirect_to_setup(req);
        if (strcmp(req->uri, "/") == 0 && req->method == HTTP_GET) return redirect_to_setup(req);
        if (!setup_ap_path_allowed(m, req->uri)) return setup_forbidden(req);
    }
    return next(req);
}

static esp_err_t setup_not_found(httpd_req_t *req, httpd_err_code_t err)
{
    (void)err;
    if (req_from_setup_ap(req)) {
        /* OS connectivity checks and any unknown page open the setup page. */
        if (setup_ap_path_allowed(method_name(req->method), req->uri)) return setup_forbidden(req);
        return redirect_to_setup(req);
    }
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    return ESP_FAIL;
}

static esp_err_t handle_setup_page(httpd_req_t *req)
{
    size_t len = (size_t)(setup_page_html_end - setup_page_html_start);
    if (len > 0 && setup_page_html_start[len - 1] == '\0') len--;
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)setup_page_html_start, (ssize_t)len);
}

static const char *join_name(setup_join_state_t j)
{
    switch (j) {
    case SETUP_JOIN_CONNECTING: return "connecting";
    case SETUP_JOIN_CONNECTED: return "connected";
    case SETUP_JOIN_FAILED: return "failed";
    default: return "idle";
    }
}

static esp_err_t handle_setup_status(httpd_req_t *req)
{
    setup_status_t st;
    setup_mgr_get_status(&st);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "active", st.active);
    cJSON_AddStringToObject(o, "ssid", st.ssid);
    cJSON_AddNumberToObject(o, "clients", st.clients);
    cJSON_AddNumberToObject(o, "seconds_left", st.seconds_left);
    cJSON_AddStringToObject(o, "source", st.source);
    cJSON_AddBoolToObject(o, "eth_ok", st.eth_ok);
    cJSON_AddStringToObject(o, "eth_ip", st.eth_ip);
    cJSON_AddBoolToObject(o, "wifi_ok", st.wifi_ok);
    cJSON_AddStringToObject(o, "wifi_ip", st.wifi_ip);
    cJSON_AddStringToObject(o, "saved_ssid", st.saved_ssid);
    cJSON_AddBoolToObject(o, "saved_password_set", st.saved_pass_set); /* password itself is never sent */
    cJSON_AddStringToObject(o, "join", join_name(st.join));
    cJSON_AddStringToObject(o, "join_ssid", st.join_ssid);
    cJSON_AddStringToObject(o, "join_ip", st.join == SETUP_JOIN_CONNECTED ? st.join_ip : "");
    cJSON_AddStringToObject(o, "join_error", st.join_error ? st.join_error : "");
    cJSON_AddBoolToObject(o, "via_setup_ap", req_from_setup_ap(req));
    return send_json_obj(req, o);
}

static esp_err_t handle_setup_start(httpd_req_t *req)
{
    if (setup_mgr_request_start() != ESP_OK) return send_json_err(req, "500 Internal Server Error", "Could not start the setup network");
    return handle_setup_status(req);
}

static esp_err_t handle_setup_stop(httpd_req_t *req)
{
    setup_mgr_request_stop();
    return handle_setup_status(req);
}

static esp_err_t handle_setup_wifi(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Bad request");
    cJSON *j = cJSON_Parse(body);
    memset(body, 0, strlen(body));
    free(body);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return send_json_err(req, "400 Bad Request", "Bad JSON"); }
    cJSON *js = cJSON_GetObjectItem(j, "ssid");
    cJSON *jp = cJSON_GetObjectItem(j, "password");
    cJSON *jh = cJSON_GetObjectItem(j, "hidden");
    cJSON *jd = cJSON_GetObjectItem(j, "dhcp");
    b30_ip_cfg_t ip = { .dhcp = true };
    const char *err = NULL;
    if (!cJSON_IsString(js) || !js->valuestring[0] || strlen(js->valuestring) > 32) err = "Enter a network name (1-32 characters)";
    else if (jp && !cJSON_IsString(jp)) err = "Password must be text";
    else if (cJSON_IsString(jp) && strlen(jp->valuestring) > 63) err = "Password must be at most 63 characters";
    else if (cJSON_IsString(jp) && jp->valuestring[0] && strlen(jp->valuestring) < 8)
        err = "Password must be at least 8 characters, or empty for an open network";
    else if (jd && !cJSON_IsBool(jd)) err = "IP mode must be DHCP or static";
    else if (jd && cJSON_IsFalse(jd)) {
        ip.dhcp = false;
        const char *keys[4] = { "ip", "netmask", "gateway", "dns" };
        char *dest[4] = { ip.ip, ip.netmask, ip.gateway, ip.dns };
        for (int i = 0; i < 4 && !err; i++) {
            cJSON *v = cJSON_GetObjectItem(j, keys[i]);
            if (v && (!cJSON_IsString(v) || strlen(v->valuestring) >= 20)) err = "Static IP settings are not valid";
            else if (v) snprintf(dest[i], 20, "%s", v->valuestring);
        }
        if (!err) err = nc_validate_ip_cfg(false, ip.ip, ip.netmask, ip.gateway, ip.dns);
    }
    if (err) { cJSON_Delete(j); return send_json_err(req, "400 Bad Request", err); }
    char ssid[33], pass[64];
    snprintf(ssid, sizeof(ssid), "%s", js->valuestring);
    snprintf(pass, sizeof(pass), "%s", cJSON_IsString(jp) ? jp->valuestring : "");
    bool hidden = cJSON_IsTrue(jh);
    cJSON_Delete(j);
    esp_err_t e = setup_mgr_join(ssid, pass, hidden, &ip);
    memset(pass, 0, sizeof(pass));
    if (e == ESP_ERR_INVALID_STATE)
        return send_json_err(req, "409 Conflict", "A Wi-Fi connection attempt is already running");
    if (e != ESP_OK) return send_json_err(req, "500 Internal Server Error", "Could not save Wi-Fi settings");
    return httpd_resp_sendstr(req, "{\"ok\":true,\"join\":\"connecting\"}") == ESP_OK ? ESP_OK : ESP_FAIL;
}

/* QR matrices for the Network tab, from the same encoder the LCD uses. rows: '1' = black module. */
static void add_qr(cJSON *parent, const char *key, const char *text)
{
    lcd_qr_t *q = calloc(1, sizeof(*q));
    cJSON *o = cJSON_AddObjectToObject(parent, key);
    cJSON_AddStringToObject(o, "text", text);
    if (!q || !lcd_qr_encode(text, q)) { free(q); cJSON_AddNumberToObject(o, "size", 0); return; }
    cJSON_AddNumberToObject(o, "size", q->size);
    cJSON *rows = cJSON_AddArrayToObject(o, "rows");
    for (int y = 0; y < q->size; y++) {
        char row[LCD_SETUP_QR_MAX + 1];
        for (int x = 0; x < q->size; x++) row[x] = q->mod[y][x] ? '1' : '0';
        row[q->size] = '\0';
        cJSON_AddItemToArray(rows, cJSON_CreateString(row));
    }
    free(q);
}

static esp_err_t handle_setup_qr(httpd_req_t *req)
{
    setup_status_t st;
    setup_mgr_get_status(&st);
    char join[96];
    setup_wifi_qr_text(st.ssid, join, sizeof(join));
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ssid", st.ssid);
    add_qr(o, "join", join);
    add_qr(o, "page", "http://" SETUP_AP_IP "/setup");
    return send_json_obj(req, o);
}


/* ---------------- Lighting & Display/Touch API ---------------- */
static bool parse_hex_color(const char *s, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (!s) return false;
    if (*s == '#') s++;
    if (strlen(s) != 6) return false;
    unsigned int rv = 0, gv = 0, bv = 0;
    if (sscanf(s, "%02x%02x%02x", &rv, &gv, &bv) != 3) return false;
    *r = (uint8_t)rv; *g = (uint8_t)gv; *b = (uint8_t)bv;
    return true;
}

static bool parse_hhmm(const char *s, uint16_t *out_min)
{
    if (!s) return false;
    unsigned int hh = 0, mm = 0;
    if (sscanf(s, "%u:%u", &hh, &mm) != 2 || hh >= 24 || mm >= 60) return false;
    *out_min = (uint16_t)(hh * 60U + mm);
    return true;
}

static esp_err_t handle_lighting_get(httpd_req_t *req)
{
    b30_led_status_t st;
    memset(&st, 0, sizeof(st));
    led_strip_mgr_get_status(&st);

    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "present", led_strip_mgr_present());
    cJSON_AddNumberToObject(o, "channel_count", B30_LED_CHANNELS);
    cJSON_AddNumberToObject(o, "max_brightness_cap", B30_LED_MAX_BRIGHTNESS);
    cJSON_AddBoolToObject(o, "off_in_standby", s_cfg->led.off_in_standby);
    cJSON_AddBoolToObject(o, "quiet_enabled", s_cfg->led.quiet_enabled);
    char qs[8], qe[8];
    snprintf(qs, sizeof(qs), "%02u:%02u", (unsigned)(s_cfg->led.quiet_start_min / 60U), (unsigned)(s_cfg->led.quiet_start_min % 60U));
    snprintf(qe, sizeof(qe), "%02u:%02u", (unsigned)(s_cfg->led.quiet_end_min / 60U), (unsigned)(s_cfg->led.quiet_end_min % 60U));
    cJSON_AddStringToObject(o, "quiet_start", qs);
    cJSON_AddStringToObject(o, "quiet_end", qe);

    cJSON *chs = cJSON_AddArrayToObject(o, "channels");
    for (int i = 0; i < B30_LED_CHANNELS; i++) {
        const b30_led_ch_cfg_t *ch = &s_cfg->led.ch[i];
        cJSON *co = cJSON_CreateObject();
        cJSON_AddNumberToObject(co, "id", i);
        cJSON_AddNumberToObject(co, "gpio", B30_ARGB_GPIO);
        cJSON_AddNumberToObject(co, "leds", B30_ARGB_LED_COUNT);
        cJSON_AddBoolToObject(co, "enabled", ch->enabled);
        cJSON_AddStringToObject(co, "effect", led_core_effect_name(ch->effect));
        char hex[10];
        snprintf(hex, sizeof(hex), "#%02x%02x%02x", ch->r, ch->g, ch->b);
        cJSON_AddStringToObject(co, "color", hex);
        cJSON_AddNumberToObject(co, "r", ch->r);
        cJSON_AddNumberToObject(co, "g", ch->g);
        cJSON_AddNumberToObject(co, "b", ch->b);
        cJSON_AddNumberToObject(co, "brightness", ch->brightness);
        cJSON_AddStringToObject(co, "state", led_core_live_state(&s_cfg->led, i, &st));
        cJSON_AddItemToArray(chs, co);
    }
    return send_json_obj(req, o);
}

static esp_err_t handle_lighting_post(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Bad request");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return send_json_err(req, "400 Bad Request", "Invalid JSON"); }

    b30_config_t next = *s_cfg;
    cJSON *f;
    if ((f = cJSON_GetObjectItem(j, "enabled")) && cJSON_IsBool(f)) next.led.ch[0].enabled = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "effect")) && cJSON_IsString(f)) next.led.ch[0].effect = led_core_effect_from_str(f->valuestring);
    if ((f = cJSON_GetObjectItem(j, "color")) && cJSON_IsString(f)) {
        uint8_t r = 0, g = 0, b = 0;
        if (!parse_hex_color(f->valuestring, &r, &g, &b)) {
            cJSON_Delete(j);
            return send_json_err(req, "400 Bad Request", "Color must be #RRGGBB");
        }
        next.led.ch[0].r = r; next.led.ch[0].g = g; next.led.ch[0].b = b;
    }
    if ((f = cJSON_GetObjectItem(j, "r")) && cJSON_IsNumber(f)) next.led.ch[0].r = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(j, "g")) && cJSON_IsNumber(f)) next.led.ch[0].g = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(j, "b")) && cJSON_IsNumber(f)) next.led.ch[0].b = (uint8_t)f->valueint;
    if ((f = cJSON_GetObjectItem(j, "brightness")) && cJSON_IsNumber(f)) {
        int v = f->valueint;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        next.led.ch[0].brightness = (uint8_t)v;
    }
    if ((f = cJSON_GetObjectItem(j, "off_in_standby")) && cJSON_IsBool(f)) next.led.off_in_standby = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "quiet_enabled")) && cJSON_IsBool(f)) next.led.quiet_enabled = cJSON_IsTrue(f);
    if ((f = cJSON_GetObjectItem(j, "quiet_start")) && cJSON_IsString(f)) {
        uint16_t qm = 0;
        if (!parse_hhmm(f->valuestring, &qm)) {
            cJSON_Delete(j);
            return send_json_err(req, "400 Bad Request", "quiet_start must be HH:MM");
        }
        next.led.quiet_start_min = qm;
    }
    if ((f = cJSON_GetObjectItem(j, "quiet_end")) && cJSON_IsString(f)) {
        uint16_t qm = 0;
        if (!parse_hhmm(f->valuestring, &qm)) {
            cJSON_Delete(j);
            return send_json_err(req, "400 Bad Request", "quiet_end must be HH:MM");
        }
        next.led.quiet_end_min = qm;
    }
    cJSON_Delete(j);

    config_store_clamp(&next);
    *s_cfg = next;
    config_store_save(s_cfg);
    led_strip_mgr_update_cfg(&s_cfg->led);
    return handle_lighting_get(req);
}

static esp_err_t handle_display_get(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddNumberToObject(o, "lcd_brightness", s_cfg->lcd_brightness);
    cJSON_AddNumberToObject(o, "lcd_dim_timeout_s", s_cfg->lcd_dim_timeout_s);
    cJSON_AddNumberToObject(o, "lcd_rot_mode", s_cfg->lcd_rot_mode);
    cJSON_AddNumberToObject(o, "rotation_deg", lcd_st7789_get_rotation());
    cJSON_AddBoolToObject(o, "touch_present", cst816_touch_present());
    cJSON_AddBoolToObject(o, "accel_present", sc7a20_accel_present());
    return send_json_obj(req, o);
}

static esp_err_t handle_display_post(httpd_req_t *req)
{
    char *body = read_body(req, 512);
    if (!body) return send_json_err(req, "400 Bad Request", "Bad request");
    cJSON *j = cJSON_Parse(body);
    free(body);
    if (!cJSON_IsObject(j)) { cJSON_Delete(j); return send_json_err(req, "400 Bad Request", "Invalid JSON"); }

    b30_config_t next = *s_cfg;
    cJSON *f;
    if ((f = cJSON_GetObjectItem(j, "lcd_brightness")) && cJSON_IsNumber(f)) {
        int v = f->valueint;
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        next.lcd_brightness = (uint8_t)v;
    }
    if ((f = cJSON_GetObjectItem(j, "lcd_dim_timeout_s")) && cJSON_IsNumber(f)) {
        int v = f->valueint;
        if (v < 0) v = 0;
        if (v > 3600) v = 3600;
        next.lcd_dim_timeout_s = (uint16_t)v;
    }
    if ((f = cJSON_GetObjectItem(j, "lcd_rot_mode")) && cJSON_IsNumber(f)) {
        int v = f->valueint;
        if (v < 0 || v > 4) v = 0;
        next.lcd_rot_mode = (uint8_t)v;
    }
    cJSON_Delete(j);

    config_store_clamp(&next);
    *s_cfg = next;
    config_store_save(s_cfg);
    if (s_apply_cb) s_apply_cb(s_cfg);
    return handle_display_get(req);
}

esp_err_t web_server_start(b30_config_t *cfg, b30_runtime_state_t *rt, b30_apply_cfg_cb_t apply_cb)
{
    s_cfg = cfg;
    s_rt = rt;
    s_apply_cb = apply_cb;

    httpd_config_t hcfg = HTTPD_DEFAULT_CONFIG();
    hcfg.max_uri_handlers = 50;
    hcfg.stack_size = 10240;
    httpd_handle_t srv = NULL;
    esp_err_t err = httpd_start(&srv, &hcfg);
    if (err != ESP_OK) return err;

    const httpd_uri_t uris[] = {
        { "/",                  HTTP_GET,  handle_index,         NULL },
        { "/api/status",        HTTP_GET,  handle_status,        NULL },
        { "/api/config",        HTTP_GET,  handle_config_get,    NULL },
        { "/api/config",        HTTP_POST, handle_config_post,   NULL },
        { "/api/logs",          HTTP_GET,  handle_logs,          NULL },
        { "/api/events",        HTTP_GET,  handle_events,        NULL },
        { "/api/diag",          HTTP_GET,  handle_diag,          NULL },
        { "/api/history",       HTTP_GET,  handle_history,       NULL },
        { "/api/ota",           HTTP_POST, handle_ota,           NULL },
        { "/api/reboot",        HTTP_POST, handle_reboot,        NULL },
        { "/api/factory-reset", HTTP_POST, handle_factory_reset, NULL },
        { "/api/chips",         HTTP_GET,  handle_chips_get,     NULL },
        { "/api/chip_health",   HTTP_GET,  handle_chip_health_get, NULL },
        { "/api/tuning",        HTTP_POST, handle_tuning_post,   NULL },
        { "/api/chips/reset_errors", HTTP_POST, handle_reset_errors, NULL },
        { "/api/net/status",    HTTP_GET,  handle_net_status,    NULL },
        { "/api/net/history",   HTTP_GET,  handle_net_history,   NULL },
        { "/api/wifi/scan",     HTTP_GET,  handle_wifi_scan,     NULL },
        { "/api/pool/test",     HTTP_POST, handle_pool_test_post, NULL },
        { "/api/pool/test",     HTTP_GET,  handle_pool_test_get, NULL },
        { "/api/time",          HTTP_GET,  handle_time_get,      NULL },
        { "/api/time",          HTTP_POST, handle_time_post,     NULL },
        { "/api/block/dismiss", HTTP_POST, handle_block_dismiss, NULL },
        { "/api/block/test",    HTTP_POST, handle_block_test,    NULL },
        { "/api/discord",       HTTP_GET,  handle_discord_get,   NULL },
        { "/api/discord",       HTTP_POST, handle_discord_post,  NULL },
        { "/api/discord/test",  HTTP_POST, handle_discord_test,  NULL },
        { "/api/restart",       HTTP_GET,  handle_restart_get,   NULL },
        { "/api/schedule",      HTTP_GET,  handle_schedule_get,  NULL },
        { "/api/schedule",      HTTP_POST, handle_schedule_post, NULL },
        { "/api/standby",       HTTP_POST, handle_standby_post,  NULL },
        { "/api/resume",        HTTP_POST, handle_resume_post,   NULL },
        { "/setup",             HTTP_GET,  handle_setup_page,    NULL },
        { "/api/setup/status",  HTTP_GET,  handle_setup_status,  NULL },
        { "/api/setup/start",   HTTP_POST, handle_setup_start,   NULL },
        { "/api/setup/stop",    HTTP_POST, handle_setup_stop,    NULL },
        { "/api/setup/wifi",    HTTP_POST, handle_setup_wifi,    NULL },
        { "/api/setup/qr",      HTTP_GET,  handle_setup_qr,      NULL },
        { "/api/lighting",      HTTP_GET,  handle_lighting_get,  NULL },
        { "/api/lighting",      HTTP_POST, handle_lighting_post, NULL },
        { "/api/display",       HTTP_GET,  handle_display_get,   NULL },
        { "/api/display",       HTTP_POST, handle_display_post,  NULL },
        { "/generate_204",      HTTP_GET,  handle_index,         NULL },
        { "/gen_204",           HTTP_GET,  handle_index,         NULL },
        { "/hotspot-detect.html", HTTP_GET, handle_index,       NULL },
        { "/connecttest.txt",   HTTP_GET,  handle_index,         NULL },
        { "/ncsi.txt",          HTTP_GET,  handle_index,         NULL },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++) {
        httpd_uri_t u = uris[i];
        u.user_ctx = (void *)uris[i].handler;
        u.handler = setup_gate;
        httpd_register_uri_handler(srv, &u);
    }
    httpd_register_err_handler(srv, HTTPD_404_NOT_FOUND, setup_not_found);
    ESP_LOGI(TAG, "Costean OS Web UI listening on port 80");
    return ESP_OK;
}
