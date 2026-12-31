#include "standby_mgr.h"
#include "safe_start.h"
#include "tune_mgr.h"
#include "chip_health.h"
#include "bm1373_chain.h"
#include "tps546_b30.h"
#include "event_log.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#include <stdio.h>
#include <math.h>

static const char *TAG = "chip_tuning";

static b30_config_t *s_cfg;
static b30_runtime_state_t *s_rt;
static tune_session_t s_ss;
static SemaphoreHandle_t s_lock;
static float s_hw_freq[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
static bool s_hw_known = false;
static bool s_volt_dirty = true;
/* a scheduled profile is on the hardware (RAM only). While set, NVS saves keep the baseline tuning. */
static bool s_overlay = false;
static bool s_overlay_paused = false;

#define WIN 60
static uint32_t s_prev_checked[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
static uint32_t s_prev_errors[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN];
static uint16_t s_win_checked[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN][WIN];
static uint16_t s_win_errors[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN][WIN];
static int s_win_pos = 0;

static bool s_at_running = false;
static uint8_t s_at_goal = AUTOTUNE_BALANCED;
static uint32_t s_at_steps = 0;
static uint32_t s_at_next_s = 0;
static int s_at_cursor = 0;
static bool s_at_volt_lowered[B30_CHAIN_COUNT];
static int s_at_stable_rounds = 0;
static char s_at_status[96] = "Off";

#define AUTOTUNE_INTERVAL_S 30
#define AUTOTUNE_MAX_STEPS  60

void tune_mgr_lock(void) { if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
void tune_mgr_unlock(void) { if (s_lock) xSemaphoreGiveRecursive(s_lock); }
tune_session_t *tune_mgr_session(void) { return &s_ss; }
bool tune_mgr_autotune_running(void) { return s_at_running; }
uint8_t tune_mgr_autotune_goal(void) { return s_at_goal; }
uint32_t tune_mgr_autotune_steps(void) { return s_at_steps; }
const char *tune_mgr_autotune_status(void) { return s_at_status; }

static void sync_cfg_from_active(void)
{
    chip_tuning_to_config(&s_ss.active, s_cfg);
}

void tune_mgr_init(b30_config_t *cfg, b30_runtime_state_t *rt)
{
    s_cfg = cfg;
    s_rt = rt;
    s_lock = xSemaphoreCreateRecursiveMutex();
    tune_settings_t t;
    chip_tuning_from_config(cfg, &t);
    tune_session_init(&s_ss, &t);
    if (cfg->boot_default_set) {
        event_log_record(EV_INFO, EV_CAT_TUNING, "Boot default tuning applied: %s", chip_tuning_mode_label(t.mode));
    }
}

esp_err_t tune_mgr_save_config(const b30_config_t *cfg)
{
    b30_config_t tmp = *cfg;
    tune_mgr_lock();
    if (s_overlay) {
        /* a scheduled profile is temporary; persist the user's baseline instead. */
        uint8_t step = tmp.volt_step_limit_mv;
        chip_tuning_to_config(&s_ss.confirmed, &tmp);
        tmp.volt_step_limit_mv = step;
    } else if (s_ss.pending) {
        /* Never persist an unconfirmed trial (e.g. when saving pool or network settings). */
        uint8_t step = tmp.volt_step_limit_mv;
        chip_tuning_to_config(&s_ss.confirmed, &tmp);
        tmp.volt_step_limit_mv = step;
    }
    tune_mgr_unlock();
    return config_store_save(&tmp);
}

static void describe(const tune_settings_t *t, char *out, size_t cap)
{
    snprintf(out, cap, "%s, B0 %u/%u/%u MHz %u mV, B1 %u/%u/%u MHz %u mV",
             chip_tuning_mode_label(t->mode),
             chip_tuning_chip_freq(t, 0, 0), chip_tuning_chip_freq(t, 0, 1), chip_tuning_chip_freq(t, 0, 2),
             chip_tuning_board_volt(t, 0),
             chip_tuning_chip_freq(t, 1, 0), chip_tuning_chip_freq(t, 1, 1), chip_tuning_chip_freq(t, 1, 2),
             chip_tuning_board_volt(t, 1));
}

tune_event_t tune_mgr_apply(const tune_settings_t *trial)
{
    tune_settings_t t = *trial;
    chip_tuning_normalize(&t);
    tune_event_t ev = tune_session_apply(&s_ss, &t, s_rt->uptime_s);
    if (ev == TUNE_EV_CONFIRMED) {
        /* Same effective settings but maybe a different stored mode: keep NVS in step. */
        s_ss.confirmed = t;
        s_ss.active = t;
        sync_cfg_from_active();
        config_store_save(s_cfg);
        return ev;
    }
    sync_cfg_from_active();
    s_volt_dirty = true;
    if (s_overlay) { s_overlay = false; standby_mgr_note_manual_tuning(); }   /* manual change holds */
    char d[160];
    describe(&t, d, sizeof(d));
    if (ev == TUNE_EV_TRIAL_STARTED) {
        event_log_record(EV_INFO, EV_CAT_TUNING, "Chip Tuning trial applied (confirm within %d s): %s",
                         CHIP_TUNING_CONFIRM_S, d);
    }
    return ev;
}

tune_event_t tune_mgr_confirm(void)
{
    if (!s_ss.pending) return TUNE_EV_NONE;
    if (s_overlay) { s_overlay = false; standby_mgr_note_manual_tuning(); }
    tune_event_t ev = tune_session_confirm(&s_ss);
    sync_cfg_from_active();
    if (config_store_save(s_cfg) != ESP_OK) {
        event_log_record(EV_ERROR, EV_CAT_TUNING, "Chip Tuning confirmed but saving to NVS failed");
    }
    char d[160];
    describe(&s_ss.confirmed, d, sizeof(d));
    event_log_record(EV_INFO, EV_CAT_TUNING, "Chip Tuning confirmed and saved: %s", d);
    if (s_at_running) tune_mgr_autotune_stop("settings confirmed");
    return ev;
}

static void reverted_common(tune_event_t ev)
{
    sync_cfg_from_active();
    s_volt_dirty = true;
    char d[160];
    describe(&s_ss.confirmed, d, sizeof(d));
    if (ev == TUNE_EV_REVERTED_TIMEOUT) {
        event_log_record(EV_WARN, EV_CAT_TUNING, "Chip Tuning trial not confirmed within %d s; reverted to last confirmed: %s",
                         CHIP_TUNING_CONFIRM_S, d);
    } else if (ev == TUNE_EV_REVERTED_USER) {
        event_log_record(EV_INFO, EV_CAT_TUNING, "Chip Tuning trial reverted: %s", d);
    }
}

tune_event_t tune_mgr_revert(void)
{
    if (s_at_running) tune_mgr_autotune_stop("reverted by user");
    tune_event_t ev = tune_session_revert(&s_ss);
    if (ev != TUNE_EV_NONE) reverted_common(ev);
    return ev;
}

void tune_mgr_on_config_saved(void)
{
    tune_mgr_lock();
    tune_settings_t t;
    chip_tuning_from_config(s_cfg, &t);
    if (s_overlay) {
        if (chip_tuning_equal(&t, &s_ss.active)) {
            /* Only pool, network or fan settings changed: the scheduled profile stays, baseline unchanged. */
            tune_mgr_unlock();
            return;
        }
        /* a manual tuning change during a scheduled profile becomes the new baseline and holds
         * until the window ends. */
        s_overlay = false;
        extern void standby_mgr_note_manual_tuning(void);
        standby_mgr_note_manual_tuning();
    }
    if (s_at_running) tune_mgr_autotune_stop("settings saved from Presets & Tuning");
    if (s_ss.pending) {
        event_log_record(EV_INFO, EV_CAT_TUNING, "Unconfirmed Chip Tuning trial replaced by settings saved from Presets & Tuning");
    }
    tune_session_set_confirmed(&s_ss, &t);
    s_volt_dirty = true;
    tune_mgr_unlock();
}

void tune_mgr_on_safety_trip(safety_fault_t fault)
{
    tune_mgr_lock();
    if (s_at_running) {
        s_at_running = false;
        snprintf(s_at_status, sizeof(s_at_status), "Stopped: safety trip");
        event_log_record(EV_ERROR, EV_CAT_TUNING, "Smart AutoTune stopped: safety trip (%s)", safety_fault_name(fault));
    }
    tune_event_t ev = tune_session_safety_trip(&s_ss);
    if (ev != TUNE_EV_NONE) {
        sync_cfg_from_active();
        event_log_record(EV_WARN, EV_CAT_SAFETY, "Safety trip during unconfirmed Chip Tuning trial; fell back to last confirmed settings");
    }
    tune_mgr_unlock();
}

/* ---- hardware ramp ---- */

static void ramp_step(void)
{
    if (s_rt->fault != SAFETY_OK || s_overlay_paused) return;
    if (!safe_start_hashing_allowed()) return;   /* boards unpowered in safe start */
    const tune_settings_t *t = &s_ss.active;
    if (!s_hw_known) {
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            bm1373_chain_status_t st;
            bm1373_chain_get_status(c, &st);
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
                s_hw_freq[c][i] = st.chip_freq_mhz[i] ? st.chip_freq_mhz[i] : st.freq_mhz;
        }
        s_hw_known = true;
    }
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bool all_same_target = true, all_same_hw = true;
        for (int i = 1; i < B30_CHIPS_PER_CHAIN; i++) {
            if (chip_tuning_chip_freq(t, c, i) != chip_tuning_chip_freq(t, c, 0)) all_same_target = false;
            if (fabsf(s_hw_freq[c][i] - s_hw_freq[c][0]) > 0.5f) all_same_hw = false;
        }
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            float target = (float)chip_tuning_chip_freq(t, c, i);
            if (fabsf(s_hw_freq[c][i] - target) < 0.5f) continue;
            float next = chip_tuning_ramp_next(s_hw_freq[c][i], target, CHIP_TUNING_RAMP_STEP_MHZ);
            if (i == 0 && all_same_target && all_same_hw) {
                bm1373_chain_set_frequency(c, (uint16_t)lrintf(next));
                for (int k = 0; k < B30_CHIPS_PER_CHAIN; k++) s_hw_freq[c][k] = next;
                ESP_LOGI(TAG, "Board %d frequency ramp -> %.2f MHz (target %.0f)", c, next, target);
                break;
            }
            bm1373_chain_set_chip_frequency(c, i, (uint16_t)lrintf(next));
            s_hw_freq[c][i] = next;
            ESP_LOGI(TAG, "Board %d chip %d frequency ramp -> %.2f MHz (target %.0f)", c, i, next, target);
        }
    }
    if (s_volt_dirty) {
        bool done = true;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            if (!tps546_b30_is_present(c)) continue;
            uint16_t target = chip_tuning_board_volt(t, c);
            uint16_t cur = tps546_b30_commanded_mv(c);
            uint16_t step = s_cfg->volt_step_limit_mv;
            if (cur >= B30_MIN_VOLT_MV && cur <= B30_MAX_VOLT_MV && cur != target) {
                uint16_t next = cur;
                if (target > cur) next = (uint16_t)(target - cur <= step ? target : cur + step);
                else next = (uint16_t)(cur - target <= step ? target : cur - step);
                tps546_b30_ramp_voltage_step_mv(c, next, step);
                if (next != target) done = false;
            } else if (cur != target) {
                tps546_b30_ramp_voltage_step_mv(c, target, step);
            }
        }
        s_volt_dirty = !done;
    }
}

/* ---- 1-minute windows ---- */

static void window_sample(void)
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            uint32_t ck = s_rt->chain[c].chip_checked[i];
            uint32_t er = s_rt->chain[c].chip_hw_errors[i];
            uint32_t dck = ck >= s_prev_checked[c][i] ? ck - s_prev_checked[c][i] : ck;
            uint32_t der = er >= s_prev_errors[c][i] ? er - s_prev_errors[c][i] : er;
            s_prev_checked[c][i] = ck;
            s_prev_errors[c][i] = er;
            s_win_checked[c][i][s_win_pos] = (uint16_t)(dck > 65535 ? 65535 : dck);
            s_win_errors[c][i][s_win_pos] = (uint16_t)(der > 65535 ? 65535 : der);
        }
    }
    s_win_pos = (s_win_pos + 1) % WIN;
}

void tune_mgr_window(int chain, int chip, uint32_t *checked_1m, uint32_t *errors_1m)
{
    uint32_t ck = 0, er = 0;
    if (chain >= 0 && chain < B30_CHAIN_COUNT && chip >= 0 && chip < B30_CHIPS_PER_CHAIN) {
        for (int k = 0; k < WIN; k++) {
            ck += s_win_checked[chain][chip][k];
            er += s_win_errors[chain][chip][k];
        }
    }
    if (checked_1m) *checked_1m = ck;
    if (errors_1m) *errors_1m = er;
}

void tune_mgr_reset_windows(void)
{
    memset(s_win_checked, 0, sizeof(s_win_checked));
    memset(s_win_errors, 0, sizeof(s_win_errors));
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        bm1373_chain_status_t st;
        bm1373_chain_get_status(c, &st);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            s_prev_checked[c][i] = st.chip_checked[i];
            s_prev_errors[c][i] = st.chip_hw_errors[i];
        }
    }
}

uint16_t tune_mgr_hw_chip_freq(int chain, int chip)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return 0;
    return (uint16_t)lrintf(s_hw_freq[chain][chip]);
}

/* ---- Smart AutoTune ---- */

esp_err_t tune_mgr_autotune_start(uint8_t goal)
{
    if (s_rt->fault != SAFETY_OK) return ESP_ERR_INVALID_STATE;
    if (!safe_start_hashing_allowed()) return ESP_ERR_NOT_ALLOWED;
    /* never let AutoTune overwrite manual per-chip frequencies. */
    if (!chip_health_autotune_allowed(&s_ss.active) || !chip_health_autotune_allowed(&s_ss.confirmed)) {
        snprintf(s_at_status, sizeof(s_at_status), "Paused: manual per-chip frequencies are set");
        return ESP_ERR_NOT_ALLOWED;
    }
    if (goal > AUTOTUNE_MAX_HASH) goal = AUTOTUNE_BALANCED;
    s_at_running = true;
    s_at_goal = goal;
    s_at_steps = 0;
    s_at_cursor = 0;
    s_at_stable_rounds = 0;
    memset(s_at_volt_lowered, 0, sizeof(s_at_volt_lowered));
    s_at_next_s = s_rt->uptime_s + WIN; /* let a fresh 1-minute window fill first */
    snprintf(s_at_status, sizeof(s_at_status), "Running (%s), collecting 1-minute samples", chip_tuning_autotune_goal_key(goal));
    /* AutoTune works per chip. */
    if (s_ss.active.mode != B30_TUNE_CHIP) {
        tune_settings_t t = s_ss.active;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            t.board_volt[c] = chip_tuning_board_volt(&t, c);
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) t.chip_freq[c][i] = chip_tuning_chip_freq(&t, c, i);
        }
        t.mode = B30_TUNE_CHIP;
        t.work_mode = B30_MODE_CUSTOM;
        tune_mgr_apply(&t);
    } else if (!s_ss.pending) {
        tune_session_apply(&s_ss, &s_ss.active, s_rt->uptime_s);
        s_ss.pending = true; /* results stay a trial until the user confirms */
    }
    event_log_record(EV_WARN, EV_CAT_TUNING, "Smart AutoTune started, goal %s (results are a trial until confirmed)",
                     chip_tuning_autotune_goal_key(goal));
    return ESP_OK;
}

void tune_mgr_autotune_stop(const char *why)
{
    if (!s_at_running) return;
    s_at_running = false;
    snprintf(s_at_status, sizeof(s_at_status), "Stopped: %s", why ? why : "user");
    if (s_ss.pending) s_ss.deadline_s = s_rt->uptime_s + CHIP_TUNING_CONFIRM_S;
    event_log_record(EV_INFO, EV_CAT_TUNING, "Smart AutoTune stopped (%s) after %lu steps%s", why ? why : "user",
                     (unsigned long)s_at_steps, s_ss.pending ? "; confirm within 60 s to keep results" : "");
}

static float chip_temp_or_est(int c, int i, bool *est)
{
    float t = s_rt->chain[c].chip_temp_c[i];
    *est = false;
    if (!s_rt->chain[c].chip_temp_valid[i]) { t = s_rt->board_temp_c[c] + 8.0f; *est = true; }
    return t;
}

static void autotune_step(void)
{
    tune_settings_t t = s_ss.active;
    bool changed = false;
    int holds = 0;
    for (int n = 0; n < B30_TOTAL_CHIPS; n++) {
        int idx = (s_at_cursor + n) % B30_TOTAL_CHIPS;
        int c = idx / B30_CHIPS_PER_CHAIN, i = idx % B30_CHIPS_PER_CHAIN;
        autotune_input_t in;
        memset(&in, 0, sizeof(in));
        in.goal = s_at_goal;
        in.freq_mhz = chip_tuning_chip_freq(&t, c, i);
        in.board_volt_mv = chip_tuning_board_volt(&t, c);
        uint32_t ck, er;
        tune_mgr_window(c, i, &ck, &er);
        in.checked_1m = ck;
        in.err_rate_1m_pct = ck ? (float)er * 100.0f / (float)ck : 0.0f;
        bool est;
        in.temp_c = chip_temp_or_est(c, i, &est);
        in.board_temp_c = s_rt->board_temp_c[c];
        in.vr_temp_c = s_rt->vcore[c].temp_c;
        in.board_power_w = s_rt->vcore[c].power_w;
        in.volt_lowered_before = s_at_volt_lowered[c];
        autotune_decision_t d = chip_tuning_autotune_decide(&in);
        if (d.action == AUTOTUNE_HOLD) { holds++; continue; }
        if (d.action == AUTOTUNE_LOWER_VOLT) {
            uint16_t nv = d.new_volt_mv;
            uint16_t lim = s_cfg->volt_step_limit_mv;
            if (in.board_volt_mv - nv > lim) nv = (uint16_t)(in.board_volt_mv - lim);
            if (nv < B30_MIN_VOLT_MV) nv = B30_MIN_VOLT_MV;
            t.board_volt[c] = nv;
            if (t.mode == B30_TUNE_SYNC) t.volt_mv = nv;
            s_at_volt_lowered[c] = true;
            event_log_record(EV_INFO, EV_CAT_TUNING, "Smart AutoTune: board %d voltage %u -> %u mV (%s)", c, in.board_volt_mv, nv, d.reason);
        } else {
            t.chip_freq[c][i] = d.new_freq_mhz;
            t.mode = B30_TUNE_CHIP;
            event_log_record(EV_INFO, EV_CAT_TUNING, "Smart AutoTune: board %d chip %d frequency %u -> %u MHz (%s, 1-min errors %.2f%%)",
                             c, i, in.freq_mhz, d.new_freq_mhz, d.reason, in.err_rate_1m_pct);
        }
        changed = true;
        s_at_cursor = (idx + 1) % B30_TOTAL_CHIPS;
        break; /* one slow adjustment per interval */
    }
    if (changed) {
        s_at_steps++;
        s_at_stable_rounds = 0;
        chip_tuning_normalize(&t);
        s_ss.active = t;
        s_ss.pending = true;
        sync_cfg_from_active();
        s_volt_dirty = true;
        snprintf(s_at_status, sizeof(s_at_status), "Running (%s), %lu adjustments", chip_tuning_autotune_goal_key(s_at_goal), (unsigned long)s_at_steps);
    } else if (holds == B30_TOTAL_CHIPS) {
        s_at_stable_rounds++;
    }
    if (s_at_steps >= AUTOTUNE_MAX_STEPS) tune_mgr_autotune_stop("step limit reached");
    else if (s_at_stable_rounds >= 4) tune_mgr_autotune_stop("settled");
}

void tune_mgr_tick(uint32_t uptime_s)
{
    tune_mgr_lock();
    window_sample();
    if (s_ss.pending && !s_at_running) {
        tune_event_t ev = tune_session_tick(&s_ss, uptime_s);
        if (ev == TUNE_EV_REVERTED_TIMEOUT) reverted_common(ev);
    }
    if (s_at_running && s_rt->fault == SAFETY_OK && uptime_s >= s_at_next_s) {
        s_at_next_s = uptime_s + AUTOTUNE_INTERVAL_S;
        autotune_step();
    }
    ramp_step();
    tune_mgr_unlock();
}

/* ---- scheduled profiles ---- */

bool tune_mgr_overlay_active(void) { return s_overlay; }

void tune_mgr_baseline(tune_settings_t *out)
{
    tune_mgr_lock();
    *out = s_ss.confirmed;
    tune_mgr_unlock();
}

void tune_mgr_overlay_apply(const tune_settings_t *t)
{
    tune_mgr_lock();
    if (s_at_running) tune_mgr_autotune_stop("scheduled profile started");
    if (s_ss.pending) {
        /* An unconfirmed trial is dropped in favour of the schedule; the baseline stays the confirmed settings. */
        s_ss.pending = false;
    }
    s_ss.active = *t;
    chip_tuning_normalize(&s_ss.active);
    s_overlay = true;
    sync_cfg_from_active();
    s_volt_dirty = true;
    tune_mgr_unlock();
}

void tune_mgr_overlay_clear(void)
{
    tune_mgr_lock();
    if (s_overlay) {
        s_overlay = false;
        s_ss.active = s_ss.confirmed;
        s_ss.pending = false;
        sync_cfg_from_active();
        s_volt_dirty = true;
    }
    tune_mgr_unlock();
}

void tune_mgr_set_paused(bool paused)
{
    tune_mgr_lock();
    s_overlay_paused = paused;
    tune_mgr_unlock();
}

bool tune_mgr_paused(void) { return s_overlay_paused; }

void tune_mgr_hw_forget(void)
{
    tune_mgr_lock();
    s_hw_known = false;
    s_volt_dirty = true;
    tune_mgr_unlock();
}

bool tune_mgr_chip_is_manual(int chain, int chip)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return false;
    tune_mgr_lock();
    bool m = chip_tuning_chip_freq(&s_ss.active, chain, chip) != chip_health_mode_freq(&s_ss.active);
    tune_mgr_unlock();
    return m;
}
