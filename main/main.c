#include "board_b30.h"
#include <time.h>
#include <string.h>
#include "config_store.h"
#include "log_ring.h"
#include "tps546_b30.h"
#include "tmp75_b30.h"
#include "emc2302_b30.h"
#include "bm1373_chain.h"
#include "chip_temp.h"
#include "safety_ctrl.h"
#include "stratum_v1.h"
#include "network_mgr.h"
#include "setup_mgr.h"
#include "net_diag.h"
#include "lcd_st7789.h"
#include "lcd_block.h"
#include "web_server.h"
#include "history_b30.h"
#include "event_log.h"
#include "tune_mgr.h"
#include "chip_health.h"
#include "block_found.h"
#include "discord_alerts.h"
#include "restart_report.h"
#include "config_store.h"
#include "standby_mgr.h"
#include "safe_start.h"
#include "chip_tuning.h"
#include "cst816_touch.h"
#include "sc7a20_accel.h"
#include "led_strip_mgr.h"
#include "touch_ui_core.h"
#include "lcd_pages.h"
#include "freertos/semphr.h"

#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "costean_b30";

static b30_config_t s_cfg;
static b30_runtime_state_t s_rt;
static uint8_t s_sensor_miss[B30_CHAIN_COUNT];
static uint32_t s_prev_nonces[B30_CHAIN_COUNT];
static uint32_t s_prev_chip_nonces[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
static touch_ui_state_t s_ui;
static accel_rot_state_t s_rot;
static SemaphoreHandle_t s_ui_mu = NULL;
static volatile bool s_ui_dirty = true;
static volatile bool s_block_active_flag = false;
static volatile bool s_setup_active_flag = false;
static volatile bool s_standby_active_flag = false;
static volatile bool s_safe_screen_flag = false;
static volatile uint8_t s_safe_hold_pct = 0;
static float s_lcd_spark[LCD_SPARK_POINTS];
static uint8_t s_lcd_spark_len = 0;

static void touch_poll_task(void *arg)
{
    (void)arg;
    const bool has_touch = cst816_touch_present();
    while (1) {
        uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000LL);
        bool blk = s_block_active_flag;
        bool su  = s_setup_active_flag;
        bool stb = s_standby_active_flag;
        touch_action_t act = TOUCH_ACT_NONE;
        bool dimmed_now = false;
        bool dim_changed = false;

        if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (has_touch) {
                cst816_sample_t samp = {0};
                if (cst816_touch_read(&samp)) {
                    int16_t lx = 0, ly = 0;
                    touch_ui_map_coords(samp.x, samp.y, lcd_st7789_get_rotation(), &lx, &ly);
                    act = touch_ui_process(&s_ui, samp.pressed, lx, ly, now_ms, blk, su, stb);
                }
            }
            /* hold the Start hashing button (y 150..206) for 2 s to confirm. */
            if (has_touch && s_safe_screen_flag) {
                cst816_sample_t ss = {0};
                static bool s_safe_down = false;
                static uint32_t s_safe_down_ms = 0;
                static bool s_safe_fired = false;
                if (cst816_touch_read(&ss)) {
                    int16_t lx = 0, ly = 0;
                    touch_ui_map_coords(ss.x, ss.y, lcd_st7789_get_rotation(), &lx, &ly);
                    bool on_btn = ss.pressed && ly >= 150 && ly <= 206 && lx >= 24 && lx <= 216;
                    if (on_btn && !s_safe_down) { s_safe_down = true; s_safe_down_ms = now_ms; }
                    if (!ss.pressed) { s_safe_down = false; s_safe_fired = false; }
                    uint8_t pct = 0;
                    if (on_btn && s_safe_down && !s_safe_fired) {
                        uint32_t held = now_ms - s_safe_down_ms;
                        pct = held >= 2000 ? 100 : (uint8_t)(held * 100U / 2000U);
                        if (held >= 2000) { s_safe_fired = true; safe_start_request_start(); }
                    }
                    if (pct != s_safe_hold_pct) { s_safe_hold_pct = pct; s_ui_dirty = true; }
                }
                act = TOUCH_ACT_NONE;
            } else if (s_safe_hold_pct) {
                s_safe_hold_pct = 0;
            }
            dim_changed = touch_ui_tick(&s_ui, now_ms, s_cfg.lcd_dim_timeout_s, blk, su, stb);
            dimmed_now = s_ui.dimmed;
            xSemaphoreGive(s_ui_mu);
        }

        if (act == TOUCH_ACT_WOKE || dim_changed) {
            lcd_st7789_set_dimmed(dimmed_now, s_cfg.lcd_brightness);
            s_ui_dirty = true;
        }
        if (act == TOUCH_ACT_TOGGLE_LIGHTS) {
            s_cfg.led.ch[0].enabled = !s_cfg.led.ch[0].enabled;
            led_strip_mgr_update_cfg(&s_cfg.led);
            config_store_save(&s_cfg);
            s_ui_dirty = true;
        } else if (act == TOUCH_ACT_BLOCK_DISMISS) {
            /* Dismissing Block Found NEVER touches power, fans, or standby. */
            block_found_dismiss();
            if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(20)) == pdTRUE) {
                touch_ui_reset_block(&s_ui);
                xSemaphoreGive(s_ui_mu);
            }
            s_ui_dirty = true;
        } else if (act != TOUCH_ACT_NONE) {
            s_ui_dirty = true;
        }

        vTaskDelay(pdMS_TO_TICKS(has_touch ? 25 : 250)); /* 40 Hz touch poll */
    }
}

static void build_lcd_page_data(lcd_page_data_t *d, float max_chip, float max_board, float max_vr)
{
    memset(d, 0, sizeof(*d));
    stratum_stats_t st;
    b30_net_status_t net;
    nd_status_t nds;
    stratum_v1_get_stats(&st);
    network_mgr_get_status(&net);
    net_diag_get_status(&nds);

    d->total_hashrate_ths = s_rt.total_hashrate_ths;
    d->target_hashrate_ths = (s_cfg.work_mode == B30_MODE_ECO) ? 20.0f :
                             (s_cfg.work_mode == B30_MODE_TURBO) ? 28.0f : 25.0f;
    d->hr_hist_len = s_lcd_spark_len;
    if (s_lcd_spark_len > 0) memcpy(d->hr_hist_ths, s_lcd_spark, s_lcd_spark_len * sizeof(float));
    d->total_power_w = s_rt.total_power_w;
    d->efficiency_jth = s_rt.efficiency_jth;
    d->max_chip_c = max_chip;
    d->max_board_c = max_board;
    d->max_vr_c = max_vr;
    d->fault_active = (s_rt.fault != SAFETY_OK);
    d->standby_active = standby_mgr_screen_active();
    d->lights_on = s_cfg.led.ch[0].enabled && s_cfg.led.ch[0].effect != LED_FX_OFF;
    snprintf(d->mode_str, sizeof(d->mode_str), "%s",
             (s_cfg.work_mode == B30_MODE_ECO) ? "ECO" :
             (s_cfg.work_mode == B30_MODE_TURBO) ? "TURBO" :
             (s_cfg.work_mode == B30_MODE_CUSTOM) ? "CUSTOM" : "NORMAL");
    if (d->fault_active) snprintf(d->fault_str, sizeof(d->fault_str), "%s", safety_fault_name(s_rt.fault));

    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        d->board_hr_ths[c] = s_rt.chain_hashrate_ths[c];
        d->board_power_w[c] = s_rt.vcore[c].power_w;
        d->board_volt_v[c] = s_rt.vcore[c].vout_v;
        d->board_freq_mhz[c] = config_store_chain_freq(&s_cfg, c);
        d->board_temp_c[c] = s_rt.board_temp_c[c];
        d->board_vr_c[c] = s_rt.vcore[c].temp_c;
        d->board_ok[c] = s_rt.vcore[c].enabled && s_rt.fault == SAFETY_OK;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            d->chip_temp_c[c][i] = s_rt.chain[c].chip_temp_c[i];
            d->chip_temp_valid[c][i] = s_rt.chain[c].chip_temp_valid[i];
            if (d->chip_temp_valid[c][i]) d->max_chip_valid = true;
        }
    }

    int leg = 0;
    if (st.pool_mode == B30_POOL_MODE_SPLIT) {
        for (int i = 0; i < 3; i++) if (st.pools[i].state == PF_ST_CONNECTED) { leg = i; break; }
    } else if (st.fo.active == PF_BACKUP) {
        leg = PF_BACKUP;
    }
    snprintf(d->pool_host, sizeof(d->pool_host), "%s", st.pools[leg].host);
    snprintf(d->pool_proto, sizeof(d->pool_proto), "%s", config_store_proto_badge(st.pools[leg].protocol));
    d->pool_connected = st.connected;
    nd_pool_latency_t nlat;
    memset(&nlat, 0, sizeof(nlat));
    net_diag_get_latency(leg, &nlat);
    d->pool_latency_ms = (st.connected && nlat.lat.count > 0) ? (int32_t)nlat.lat.last_ms : -1;
    d->shares_accepted = st.shares_accepted;
    d->shares_rejected = st.shares_rejected;
    d->best_diff_session = st.best_diff;
    d->best_diff_alltime = st.best_diff_alltime;
    d->blocks_found = st.blocks_found;

    /* chip health page */
    {
        chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
        chip_hs_result_t res[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                chip_hs_input_t *x = &in[c][i];
                memset(x, 0, sizeof(*x));
                x->powered = ss_board_live(safe_start_hashing_allowed(), s_rt.vcore[c].enabled) && s_rt.chain[c].initialized;
                x->hashrate_ths = s_rt.chip_hashrate_ths[c][i];
                x->freq_mhz = tune_mgr_hw_chip_freq(c, i);
                if (!x->freq_mhz) x->freq_mhz = s_rt.chain[c].chip_freq_mhz[i];
                x->nonces = s_rt.chain[c].chip_nonces[i];
                x->checked = s_rt.chain[c].chip_checked[i];
                x->hw_errors = s_rt.chain[c].chip_hw_errors[i];
                tune_mgr_window(c, i, &x->checked_1m, &x->hw_errors_1m);
                x->polls = s_rt.chain[c].chip_temp_polls[i];
                x->no_reply = s_rt.chain[c].chip_no_reply[i];
            }
        }
        chip_health_evaluate(in, s_rt.uptime_s, res);
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                float rp = res[c][i].ratio * 100.0f;
                if (rp < 0) rp = 0;
                if (rp > 250) rp = 250;
                d->ch_ths[c][i] = s_rt.chip_hashrate_ths[c][i];
                d->ch_ratio_pct[c][i] = (uint8_t)(rp + 0.5f);
                d->ch_state[c][i] = (uint8_t)res[c][i].state;
                d->ch_manual[c][i] = tune_mgr_chip_is_manual(c, i);
                d->ch_freq_mhz[c][i] = in[c][i].freq_mhz;
                if (res[c][i].state == CHIP_HS_WEAK) d->ch_weak_count++;
            }
        }
    }

    d->fan_rpm[0] = s_rt.fan_rpm[0];
    d->fan_rpm[1] = s_rt.fan_rpm[1];
    d->fan_duty[0] = s_rt.fan_duty[0];
    d->fan_duty[1] = s_rt.fan_duty[1];
    d->fan_auto = s_cfg.fan_auto;
    d->target_temp_c = s_cfg.target_temp_c;

    d->eth_up = net.eth_has_ip;
    d->wifi_up = net.wifi_connected;
    d->wifi_rssi = (int8_t)nds.wifi.rssi;
    snprintf(d->ip_str, sizeof(d->ip_str), "%s", net.eth_ip[0] ? net.eth_ip : net.wifi_ip);
    snprintf(d->hostname, sizeof(d->hostname), "%s", s_cfg.hostname);

    time_t now_utc = time(NULL);
    if (now_utc > 1700000000) {
        int32_t tz_off = net_diag_tz_offset_now(NULL);
        time_t loc = now_utc + (time_t)tz_off;
        struct tm tmv;
        gmtime_r(&loc, &tmv);
        d->time_valid = true;
        d->hour = (uint8_t)tmv.tm_hour;
        d->minute = (uint8_t)tmv.tm_min;
        d->second = (uint8_t)tmv.tm_sec;
        strftime(d->date_str, sizeof(d->date_str), "%Y-%m-%d", &tmv);
        static const char *const WDAYS[7] = { "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT" };
        snprintf(d->wday_str, sizeof(d->wday_str), "%s", WDAYS[tmv.tm_wday % 7]);
    }
}

static void on_stratum_job(const bm1373_job_t *job)
{
    if (s_rt.fault != SAFETY_OK) return;
    if (standby_mgr_jobs_blocked()) return;   /* no jobs while in standby */
    if (!safe_start_hashing_allowed()) return; /* safe start, no pool work */
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bm1373_chain_send_job(c, job);
    }
}

static void on_asic_nonce(int chain, const bm1373_rx_frame_t *frame)
{
    stratum_v1_on_nonce(chain, frame);
}

static const char *mode_name(uint8_t m)
{
    switch (m) {
        case B30_MODE_ECO: return "Eco";
        case B30_MODE_NORMAL: return "Normal";
        case B30_MODE_TURBO: return "Turbo";
        default: return "Custom";
    }
}


/* safe start: seconds of hashing since this boot's hashing began (boot or Start hashing). */
static uint32_t s_hash_since_s;
static bool s_hash_started;

static void safe_start_power_boards_eco(void)
{
    /* Gentle start: switch the saved tuning to Eco, then the normal boot power-up ramp. */
    tune_settings_t eco;
    chip_tuning_preset(&eco, B30_MODE_ECO);
    chip_tuning_to_config(&eco, &s_cfg);
    config_store_save(&s_cfg);
    tune_mgr_on_config_saved();
    tune_mgr_set_paused(false);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (!tps546_b30_is_present(c)) continue;
        if (tps546_b30_set_enabled(c, true) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
            tps546_b30_ramp_voltage_mv(c, config_store_chain_volt_mv(&s_cfg, c));
            vTaskDelay(pdMS_TO_TICKS(100));
            if (bm1373_chain_init_chips(c, config_store_chain_freq(&s_cfg, c)) != ESP_OK) {
                ESP_LOGW(TAG, "Chain %d ASIC init failed after Start hashing; turning off chain VCORE", c);
                tps546_b30_set_enabled(c, false);
            }
        }
    }
    tune_mgr_hw_forget();
}

static void safe_start_unpower_boards(void)
{
    bm1373_chains_hold_reset();
    for (int c = 0; c < B30_CHAIN_COUNT; c++) tps546_b30_set_enabled(c, false);
    tune_mgr_set_paused(true);
}

static void safe_start_service(void)
{
    int req = safe_start_take_request();
    if (req == 1 && !safe_start_hashing_allowed() && s_rt.fault == SAFETY_OK) {
        safe_start_set_starting(true);
        safe_start_apply_start();
        safe_start_power_boards_eco();
        s_hash_started = true;
        s_hash_since_s = s_rt.uptime_s;
        safe_start_set_starting(false);
        s_ui_dirty = true;
    } else if (req == 2 && safe_start_hashing_allowed()) {
        safe_start_apply_return();
        safe_start_unpower_boards();
        s_hash_started = false;
        s_ui_dirty = true;
    }
    if (safe_start_hashing_allowed()) {
        if (!s_hash_started) { s_hash_started = true; s_hash_since_s = 0; }
        safe_start_tick(s_rt.uptime_s >= s_hash_since_s ? s_rt.uptime_s - s_hash_since_s : 0);
    } else if (s_rt.fault == SAFETY_OK) {
        tune_mgr_set_paused(true);
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            if (s_rt.vcore[c].enabled) tps546_b30_set_enabled(c, false);
            if (s_rt.fan_duty[c] != SAFE_START_FAN_PCT) {
                emc2302_b30_set_duty(c, SAFE_START_FAN_PCT);
                s_rt.fan_duty[c] = SAFE_START_FAN_PCT;
            }
        }
    }
}

static void on_config_applied(const b30_config_t *new_cfg)
{
    event_log_record(EV_INFO, EV_CAT_TUNING, "Settings saved: %s mode, %s, board 0 %u MHz/%u mV, board 1 %u MHz/%u mV, fans %s",
             mode_name(new_cfg->work_mode), new_cfg->tune_independent ? "independent per board" : "synchronized",
             config_store_chain_freq(new_cfg, 0), config_store_chain_volt_mv(new_cfg, 0),
             config_store_chain_freq(new_cfg, 1), config_store_chain_volt_mv(new_cfg, 1),
             new_cfg->fan_auto ? "auto" : "manual");
    ESP_LOGI(TAG, "Settings applied: mode %s, %s, board 0 %u MHz/%u mV, board 1 %u MHz/%u mV, fans %s",
             mode_name(new_cfg->work_mode), new_cfg->tune_independent ? "independent per board" : "synchronized",
             config_store_chain_freq(new_cfg, 0), config_store_chain_volt_mv(new_cfg, 0),
             config_store_chain_freq(new_cfg, 1), config_store_chain_volt_mv(new_cfg, 1),
             new_cfg->fan_auto ? "auto" : "manual");
    tune_mgr_on_config_saved();
    stratum_v1_update_config(new_cfg);
    lcd_st7789_set_brightness(new_cfg->lcd_brightness);
    lcd_st7789_set_rotation(accel_rot_effective_deg(new_cfg->lcd_rot_mode, &s_rot));
    led_strip_mgr_update_cfg(&new_cfg->led);
    s_ui_dirty = true;
    if (s_rt.fault == SAFETY_OK) {
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            /* Voltage and frequency changes are ramped gradually by tune_mgr_tick(). */
            if (!new_cfg->fan_auto && safe_start_hashing_allowed()) {
                emc2302_b30_set_duty(c, new_cfg->fan_duty[c]);
                s_rt.fan_duty[c] = new_cfg->fan_duty[c];
            }
        }
    }
}

static void emergency_shutdown(safety_fault_t fault)
{
    if (s_rt.fault == fault && fault != SAFETY_OK) return;
    s_rt.fault = fault;
    ESP_LOGE(TAG, "EMERGENCY SHUTDOWN: %s — cutting ASIC VCORE & setting fans 100%%",
             safety_fault_name(fault));
    tps546_b30_shutdown_all();
    bm1373_chains_hold_reset();
    emc2302_b30_set_duty(0, 100);
    emc2302_b30_set_duty(1, 100);
    s_rt.fan_duty[0] = 100;
    s_rt.fan_duty[1] = 100;
    /* Record only after the chips are safely powered down and fans are at full speed. */
    event_log_record(EV_ERROR, EV_CAT_SAFETY, "Safety shutdown: %s; ASIC VCORE cut, fans 100%%", safety_fault_name(fault));
    tune_mgr_on_safety_trip(fault);
    standby_mgr_on_fault();
    event_log_persist();
}

void app_main(void)
{
    /* 1. Immediately hold ASIC chains in hardware reset before touching power */
    bm1373_chains_hold_reset();

    log_ring_init();
    ESP_LOGI(TAG, "=== %s %s (%s / %s) ===",
             COSTEAN_FW_NAME, COSTEAN_FW_VERSION, COSTEAN_DEVICE_MODEL, COSTEAN_ASIC_NAME);

    /* 2. NVS & Configuration */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }
    config_store_load(&s_cfg);
    event_log_init();
    block_found_init();
    discord_alerts_init();
    restart_report_boot();
    tune_mgr_init(&s_cfg, &s_rt);
    standby_mgr_boot(&s_cfg, &s_rt);
    safe_start_boot(&s_cfg, &s_rt);

    /* 3. Main I2C0 Bus (SDA=47, SCL=48, 100 kHz) */
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = B30_I2C_MAIN_PORT,
        .sda_io_num = B30_I2C_MAIN_SDA_GPIO,
        .scl_io_num = B30_I2C_MAIN_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t i2c_bus = NULL;
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &i2c_bus));

    /* 4. Regulators (rails OFF), board temp sensors, dual fan controller (80% initial) */
    tps546_b30_init(i2c_bus);
    tmp75_b30_init(i2c_bus);
    emc2302_b30_init(i2c_bus);
    s_rt.fan_duty[0] = s_cfg.fan_duty[0];
    s_rt.fan_duty[1] = s_cfg.fan_duty[1];

    /* 5. Display, Network (W5500 Ethernet + Wi-Fi), Web UI */
    history_b30_init();
    lcd_st7789_init(s_cfg.lcd_brightness);
    sc7a20_accel_init(i2c_bus);
    cst816_touch_init();
    led_strip_mgr_init(&s_cfg.led);
    s_ui_mu = xSemaphoreCreateMutex();
    touch_ui_init(&s_ui, (uint32_t)(esp_timer_get_time() / 1000LL));
    accel_rot_init(&s_rot, 270);
    lcd_st7789_set_rotation(accel_rot_effective_deg(s_cfg.lcd_rot_mode, &s_rot));
    xTaskCreate(touch_poll_task, "touch_ui", 3072, NULL, 4, NULL);
    network_mgr_init(&s_cfg);
    web_server_start(&s_cfg, &s_rt, on_config_applied);
    setup_mgr_start(&s_cfg);

    /* 6. UART init + safe power-up sequence for both chains */
    bm1373_chains_uart_init(on_asic_nonce);

    /* rule a: booted held for scheduled standby, so the boards are not powered. */
    for (int c = 0; safe_start_hashing_allowed() && !standby_mgr_boot_holds() && c < B30_CHAIN_COUNT; c++) {
        if (!tps546_b30_is_present(c)) {
            ESP_LOGW(TAG, "Chain %d TPS546 absent; skipping chain power-up", c);
            continue;
        }
        if (tps546_b30_set_enabled(c, true) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
            tps546_b30_ramp_voltage_mv(c, config_store_chain_volt_mv(&s_cfg, c));
            vTaskDelay(pdMS_TO_TICKS(100));
            if (bm1373_chain_init_chips(c, config_store_chain_freq(&s_cfg, c)) != ESP_OK) {
                ESP_LOGW(TAG, "Chain %d ASIC init failed; turning off chain VCORE", c);
                tps546_b30_set_enabled(c, false);
            }
        }
    }

    /* 7. Start Stratum v1 client */
    stratum_v1_start(&s_cfg, on_stratum_job);
    net_diag_start();

    /* 8. 1 Hz Telemetry, Fan PID & Safety Watchdog Loop */
    int64_t boot_us = esp_timer_get_time();
    uint32_t tick = 0;
    static chip_temp_debounce_t chip_trip[B30_CHAIN_COUNT];
    static chip_temp_log_t chip_log[B30_CHAIN_COUNT];
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tick++;
        stratum_v1_tick();
        standby_mgr_tick(s_rt.uptime_s);
        tune_mgr_tick((uint32_t)((esp_timer_get_time() - boot_us) / 1000000LL));
        s_rt.uptime_s = (uint32_t)((esp_timer_get_time() - boot_us) / 1000000LL);
        event_log_tick(s_rt.uptime_s);

        float total_pw = 0.0f;
        float total_hr = 0.0f;
        float max_chip_all = 0.0f;
        float max_chip_display_all = 0.0f;
        bool any_chip_valid = false;
        float max_vr_all = 0.0f;

        /* One batched poll per second: both chains share the same four 10 ms waits. */
        safe_start_service();
        if (s_rt.fault == SAFETY_OK && safe_start_hashing_allowed()) bm1373_chains_poll_temps();

        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            bool ok_tps = (tps546_b30_read_telemetry(c, &s_rt.vcore[c]) == ESP_OK);
            bool ok_tmp = (tmp75_b30_read_c(c, &s_rt.board_temp_c[c]) == ESP_OK);
            bool ok_fan = (emc2302_b30_read_rpm(c, &s_rt.fan_rpm[c]) == ESP_OK);

            if (s_rt.vcore[c].enabled && (!ok_tps || !ok_tmp || !ok_fan)) {
                s_sensor_miss[c]++;
            } else {
                s_sensor_miss[c] = 0;
            }

            bm1373_chain_get_status(c, &s_rt.chain[c]);

            const bm1373_chain_status_t *cs = &s_rt.chain[c];
            bool chip_valid = cs->chip_temps_valid;
            float max_chip = chip_valid ? cs->max_chip_temp_c : 0.0f;
            if (chip_valid) {
                if (!any_chip_valid || max_chip > max_chip_all) max_chip_all = max_chip;
                if (!any_chip_valid || cs->max_chip_display_c > max_chip_display_all)
                    max_chip_display_all = cs->max_chip_display_c;
                any_chip_valid = true;
            }
            switch (chip_temp_event(&chip_log[c], s_rt.vcore[c].enabled, chip_valid, esp_timer_get_time())) {
                case CHIP_TEMP_LOG_FIRST:
                    event_log_record(EV_INFO, EV_CAT_SYSTEM, "Board %d: chip temperature readings active; hottest chip %.1f C; 95 C limit on",
                                     c, (double)max_chip);
                    break;
                case CHIP_TEMP_LOG_MISSING:
                    event_log_record(EV_WARN, EV_CAT_SAFETY, "Board %d: no chip temperature data; board (70 C) and regulator (100 C) limits remain active", c);
                    ESP_LOGW(TAG, "Chain %d: no valid chip temperature data", c);
                    break;
                default:
                    break;
            }
            bool chip_trip_now = chip_temp_debounce(&chip_trip[c], chip_valid && s_rt.vcore[c].enabled, max_chip);
            if (s_rt.vcore[c].temp_c > max_vr_all) max_vr_all = s_rt.vcore[c].temp_c;

            /* Estimate chain hashrate from nonces/sec at ticket_mask=255 (diff ~256) */
            uint32_t dn = s_rt.chain[c].valid_nonces - s_prev_nonces[c];
            s_prev_nonces[c] = s_rt.chain[c].valid_nonces;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                uint32_t cn = s_rt.chain[c].chip_nonces[i];
                uint32_t cdn = cn - s_prev_chip_nonces[c][i];
                s_prev_chip_nonces[c][i] = cn;
                float chip_ths = ((float)cdn * 256.0f * 4294967296.0f) / 1e12f;
                s_rt.chip_hashrate_ths[c][i] = s_rt.chip_hashrate_ths[c][i] * 0.9f + chip_ths * 0.1f;
                s_rt.chip_nonce_rate[c][i] = s_rt.chip_nonce_rate[c][i] * 0.9f + (float)cdn * 0.1f;
                if (!safe_start_hashing_allowed()) {
                    s_rt.chip_hashrate_ths[c][i] = 0.0f;
                    s_rt.chip_nonce_rate[c][i] = 0.0f;
                }
            }
            float inst_ths = ((float)dn * 256.0f * 4294967296.0f) / 1e12f;
            s_rt.chain_hashrate_ths[c] = s_rt.chain_hashrate_ths[c] * 0.85f + inst_ths * 0.15f;
            if (!safe_start_hashing_allowed()) s_rt.chain_hashrate_ths[c] = 0.0f;

            total_pw += s_rt.vcore[c].power_w;
            total_hr += s_rt.chain_hashrate_ths[c];

            safety_chain_sample_t samp = {
                /* Keep board and regulator checks running on the first over-limit chip reading. */
                .max_chip_temp_c = chip_trip_now ? max_chip : -100.0f,
                .board_temp_c = s_rt.board_temp_c[c],
                .vr_temp_c = s_rt.vcore[c].temp_c,
                .board_power_w = s_rt.vcore[c].power_w,
                .fan_rpm = s_rt.fan_rpm[c],
                .fan_duty_pct = s_rt.fan_duty[c],
                .sensor_miss_count = s_sensor_miss[c],
                .rail_enabled = s_rt.vcore[c].enabled,
            };
            bool sb_off = standby_mgr_screen_active();
            if (sb_off) samp.rail_enabled = true;   /* overtemp / sensor checks keep running in standby */
            safety_fault_t f = safety_evaluate_chain(&samp);
            if (sb_off && (f == SAFETY_FAULT_OVERPOWER)) f = SAFETY_OK;
            if (f != SAFETY_OK) {
                emergency_shutdown(f);
            } else if (s_cfg.fan_auto && s_rt.fault == SAFETY_OK && !standby_mgr_owns_fans() && safe_start_hashing_allowed()) {
                float ctrl_temp = chip_temp_fan_input(chip_valid, max_chip, s_rt.board_temp_c[c]);
                uint8_t next_d = safety_compute_fan_duty(ctrl_temp, (float)s_cfg.target_temp_c, s_rt.fan_duty[c]);
                if (next_d != s_rt.fan_duty[c]) {
                    emc2302_b30_set_duty(c, next_d);
                    s_rt.fan_duty[c] = next_d;
                }
            }
        }
        /* safe start keeps fans at the fixed safe speed, after standby and fan control ran. */
        if (!safe_start_hashing_allowed() && s_rt.fault == SAFETY_OK) {
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                if (s_rt.fan_duty[c] != SAFE_START_FAN_PCT) {
                    emc2302_b30_set_duty(c, SAFE_START_FAN_PCT);
                    s_rt.fan_duty[c] = SAFE_START_FAN_PCT;
                }
            }
        }

        s_rt.total_power_w = total_pw;
        s_rt.total_hashrate_ths = total_hr;
        s_rt.efficiency_jth = ss_efficiency_jth(safe_start_hashing_allowed(), total_pw, total_hr);
        /* Before the first Start hashing there is no mining history to record. */
        if (safe_start_hashing_allowed() || history_b30_has_samples())
            history_b30_tick(s_rt.uptime_s, total_hr, s_rt.chain_hashrate_ths, total_pw);
        if (s_lcd_spark_len == 0 || (tick % 15) == 0) {
            if (s_lcd_spark_len < LCD_SPARK_POINTS) {
                s_lcd_spark[s_lcd_spark_len++] = total_hr;
            } else {
                memmove(s_lcd_spark, s_lcd_spark + 1, (LCD_SPARK_POINTS - 1) * sizeof(float));
                s_lcd_spark[LCD_SPARK_POINTS - 1] = total_hr;
            }
        }
        if ((tick % 60) == 0) stratum_v1_persist_best();

        {
            stratum_stats_t ast;
            stratum_v1_get_stats(&ast);
            float chip = 0, board = 0, vr = 0;
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                if (s_rt.board_temp_c[c] > board) board = s_rt.board_temp_c[c];
                if (s_rt.vcore[c].temp_c > vr) vr = s_rt.vcore[c].temp_c;
                if (s_rt.chain[c].chip_temps_valid && s_rt.chain[c].max_chip_temp_c > chip)
                    chip = s_rt.chain[c].max_chip_temp_c;
            }
            int active_pool = 0;
            if (ast.pool_mode == B30_POOL_MODE_SPLIT) {
                for (int i = 0; i < 3; i++)
                    if (ast.pools[i].state == PF_ST_CONNECTED) { active_pool = i; break; }
            } else if (ast.fo.active == PF_BACKUP) active_pool = PF_BACKUP;
            const char *ph = ast.pools[active_pool].host;
            restart_report_note_stats(s_rt.total_hashrate_ths, chip, board, vr, s_rt.total_power_w, ph, s_rt.uptime_s);
            restart_report_tick(s_rt.uptime_s);
            bool hot = chip >= B30_MAX_CHIP_TEMP_C - 5.0f || board >= B30_MAX_BOARD_TEMP_C - 5.0f || vr >= B30_MAX_VR_TEMP_C - 5.0f || s_rt.fault != SAFETY_OK;
            /* a pool disconnect while in standby is expected, so it is not reported as offline. */
            discord_alerts_tick(ast.connected || standby_mgr_screen_active(), hot, s_rt.total_hashrate_ths, chip, ast.best_diff_alltime,
                                ast.shares_accepted, ast.shares_rejected, s_rt.uptime_s);
        }

        /* SC7A20 auto-rotate (read on main I2C0 thread, zero bus contention) */
        if (sc7a20_accel_present() && s_cfg.lcd_rot_mode == LCD_ROT_AUTO) {
            int16_t ax = 0, ay = 0, az = 0;
            if (sc7a20_accel_read_mg(&ax, &ay, &az)) {
                if (accel_rot_update(&s_rot, ax, ay, az)) {
                    lcd_st7789_set_rotation(accel_rot_effective_deg(s_cfg.lcd_rot_mode, &s_rot));
                    s_ui_dirty = true;
                }
            }
        }

        /* update ARGB strip live status */
        {
            stratum_stats_t lst_s;
            stratum_v1_get_stats(&lst_s);
            float max_brd = s_rt.board_temp_c[0] > s_rt.board_temp_c[1] ? s_rt.board_temp_c[0] : s_rt.board_temp_c[1];
            bool hot_now = max_chip_all >= B30_MAX_CHIP_TEMP_C - 5.0f ||
                           max_brd >= B30_MAX_BOARD_TEMP_C - 5.0f ||
                           max_vr_all >= B30_MAX_VR_TEMP_C - 5.0f;
            b30_led_status_t ls = {
                .hashing = (s_rt.total_hashrate_ths > 0.1f && !standby_mgr_screen_active()),
                .standby = standby_mgr_screen_active(),
                .fault = (s_rt.fault != SAFETY_OK),
                .overheat = hot_now,
                .pool_connected = lst_s.connected,
                .block_found = block_found_banner(),
                .time_valid = false,
                .local_min = 0,
            };
            time_t nu = time(NULL);
            if (nu > 1700000000) {
                time_t loc = nu + (time_t)net_diag_tz_offset_now(NULL);
                struct tm tmv;
                gmtime_r(&loc, &tmv);
                ls.time_valid = true;
                ls.local_min = (uint16_t)(tmv.tm_hour * 60 + tmv.tm_min);
            }
            led_strip_mgr_update_status(&ls);
        }

        /* responsive LCD refresh (handles touch swipes/hold-ring within 50 ms) */
        {
            float max_brd_all = s_rt.board_temp_c[0] > s_rt.board_temp_c[1] ? s_rt.board_temp_c[0] : s_rt.board_temp_c[1];
            bool test = false;
            double bd = 0, bn = 0;
            int64_t be = 0;
            char bp[80];
            static bool showing = false;
            static int bticks = 0;
            bool block_due = block_found_screen_due(esp_timer_get_time(), &test, &bd, &bn, &be, bp, sizeof(bp));
            lcd_pick_t pick = sched_lcd_pick(block_due, s_rt.fault != SAFETY_OK, standby_mgr_screen_active());
            s_block_active_flag = (pick == LCD_SHOW_BLOCK);
            if (pick == LCD_SHOW_BLOCK) s_safe_screen_flag = false;
            s_standby_active_flag = (pick == LCD_SHOW_STANDBY);

            if (pick == LCD_SHOW_BLOCK) {
                s_setup_active_flag = false;
                lcd_block_info_t info;
                memset(&info, 0, sizeof(info));
                info.test = test;
                info.diff = bd;
                info.net_diff = bn;
                info.epoch_s = be;
                info.lifetime = block_found_lifetime();
                snprintf(info.pool, sizeof(info.pool), "%s", bp);
                if (be > 1700000000) {
                    time_t tt = (time_t)be + (time_t)net_diag_tz_offset_now(NULL);
                    struct tm tmv;
                    gmtime_r(&tt, &tmv);
                    strftime(info.when, sizeof(info.when), "%Y-%m-%d %H:%M", &tmv);
                }
                if (!showing) lcd_st7789_wake_for_block(s_cfg.lcd_brightness);
                showing = true;
                bool det = false;
                uint8_t hpct = 0;
                if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(10)) == pdTRUE) {
                    det = s_ui.block_details;
                    hpct = s_ui.block_hold_pct;
                    xSemaphoreGive(s_ui_mu);
                }
                lcd_st7789_draw_block_v2(bticks++, &info, det, hpct);
                s_ui_dirty = false;
            } else {
                if (showing) {
                    lcd_st7789_restore_brightness(s_cfg.lcd_brightness);
                    if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(10)) == pdTRUE) {
                        touch_ui_reset_block(&s_ui);
                        xSemaphoreGive(s_ui_mu);
                    }
                }
                showing = false;
                bticks = 0;
                /* setup / Connected screen, below Block Found and faults, above standby. */
                char su_ssid[20] = "", su_eth[20] = "", su_ip[20] = "";
                uint32_t su_elapsed = 0;
                bool su_is_eth = false;
                setup_lcd_t su = (s_rt.fault == SAFETY_OK)
                    ? setup_mgr_lcd(su_ssid, sizeof(su_ssid), &su_elapsed, su_eth, sizeof(su_eth), su_ip, sizeof(su_ip), &su_is_eth)
                    : SETUP_LCD_NONE;
                s_setup_active_flag = (su != SETUP_LCD_NONE);
                s_safe_screen_flag = false;
                if (su != SETUP_LCD_NONE) {
                    lcd_st7789_leave_standby(s_cfg.lcd_brightness);
                    if (su == SETUP_LCD_SETUP) {
                        lcd_setup_view_t v;
                        memset(&v, 0, sizeof(v));
                        snprintf(v.ssid, sizeof(v.ssid), "%s", su_ssid);
                        v.step2 = setup_mgr_lcd_step2(v.phone_ip, sizeof(v.phone_ip));
                        snprintf(v.eth_ip, sizeof(v.eth_ip), "%s", su_eth);
                        lcd_st7789_draw_setup(&v, s_cfg.lcd_brightness);
                    } else {
                        lcd_st7789_draw_connected(su_ip, su_is_eth, s_cfg.lcd_brightness);
                    }
                } else {
                    lcd_st7789_leave_setup(s_cfg.lcd_brightness);
                    if (!safe_start_hashing_allowed() && s_rt.fault == SAFETY_OK) {
                        /* safe start screen with hold-to-confirm Start hashing. */
                        lcd_page_data_t sd;
                        build_lcd_page_data(&sd, max_chip_display_all, max_brd_all, max_vr_all);
                        uint8_t hp = 0;
                        if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(10)) == pdTRUE) {
                            hp = s_safe_hold_pct;
                            xSemaphoreGive(s_ui_mu);
                        }
                        lcd_st7789_leave_standby(s_cfg.lcd_brightness);
                        const char *sip = (sd.ip_str[0] && strcmp(sd.ip_str, "0.0.0.0") != 0) ? sd.ip_str : "";
                        lcd_st7789_draw_safe_start(safe_start_reason(), sip, hp, safe_start_starting());
                        s_safe_screen_flag = true;
                    } else if (pick == LCD_SHOW_STANDBY) {
                        s_safe_screen_flag = false;
                        char su_until[8], sr[32];
                        standby_mgr_screen_text(su_until, sizeof(su_until), sr, sizeof(sr));
                        lcd_st7789_draw_standby(su_until, sr, s_cfg.lcd_brightness);
                    } else {
                        lcd_st7789_leave_standby(s_cfg.lcd_brightness);
                        lcd_page_data_t pd;
                        build_lcd_page_data(&pd, max_chip_display_all, max_brd_all, max_vr_all);
                        lcd_page_t pg = LCD_PAGE_OVERVIEW;
                        bool sbar = false;
                        if (s_ui_mu && xSemaphoreTake(s_ui_mu, pdMS_TO_TICKS(10)) == pdTRUE) {
                            pg = s_ui.page;
                            sbar = s_ui.status_bar_open;
                            xSemaphoreGive(s_ui_mu);
                        }
                        lcd_st7789_draw_page(pg, sbar, &pd, false);
                    }
                }
                s_ui_dirty = false;
            }
        }
    }
}
