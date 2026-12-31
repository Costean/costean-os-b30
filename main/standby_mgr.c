/* Costean OS B30: schedule and standby manager. Hardware actions run in the 1 Hz control loop;
 * HTTP handlers only queue requests. */
#include "standby_mgr.h"
#include "safe_start.h"
#include "tune_mgr.h"
#include "chip_tuning.h"
#include "tps546_b30.h"
#include "bm1373_chain.h"
#include "emc2302_b30.h"
#include "event_log.h"
#include "discord_alerts.h"
#include "net_diag.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>
#include <stdio.h>
#include <time.h>

static const char *TAG = "standby";
#define NS "costean_b30"
#define K_SCHED "sch9"
#define K_MARK  "sb_mark"
#define K_OVR   "sb_ovr"

#define COOL_TARGET_C   45.0f
#define COOL_MAX_S      90
#define CLOCK_FLOOR_MHZ B30_MIN_FREQ_MHZ
#define RAIL_OFF_MV     600

enum { PH_NONE = 0, PH_STOPPING, PH_CLOCKS, PH_VOLTAGE, PH_RAIL_OFF, PH_COOLING, PH_STANDBY, PH_STARTING, PH_FAILED };

typedef struct {
    uint8_t ver;
    uint8_t enabled;
    uint8_t fan_pct;
    uint8_t count;
    struct {
        uint8_t enabled, days, action;
        int8_t profile_index;
        uint16_t start_min, end_min;
        char name[SCHED_NAME_LEN];
    } w[SCHED_MAX_WINDOWS];
} sched_blob_t;

static b30_config_t *s_cfg;
static b30_runtime_state_t *s_rt;
static SemaphoreHandle_t s_lock;
static sched_cfg_t s_sched;
static uint32_t s_sched_gen = 1;
static sb_state_t s_sb;
static sp_state_t s_sp;
static sched_eval_t s_ev;
static int s_phase = PH_NONE;
static sb_reason_t s_reason = SB_REASON_NONE;
static volatile int s_req;          /* 1 = manual standby, 2 = resume */
static bool s_jobs_blocked;
static bool s_owns_fans;
static int64_t s_phase_since_ms;
static int64_t s_cool_start_ms;
static int64_t s_rail_off_ms;
static uint8_t s_fan_now;
static bool s_profile_applied;
static uint8_t s_applied_action;
static int8_t s_applied_index;
static bool s_thermal_pending;
static bool s_manual_tuning_pending;
static bool s_boot_marker;

static void lock(void) { if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
static void unlock(void) { if (s_lock) xSemaphoreGiveRecursive(s_lock); }
static int64_t now_ms(void) { return esp_timer_get_time() / 1000; }

static const char *phase_key(int p)
{
    switch (p) {
    case PH_STOPPING: return "stopping";
    case PH_CLOCKS: return "clocks";
    case PH_VOLTAGE: return "voltage";
    case PH_RAIL_OFF: return "rail_off";
    case PH_COOLING: return "cooling";
    case PH_STANDBY: return "standby";
    case PH_STARTING: return "starting";
    case PH_FAILED: return "failed";
    default: return "none";
    }
}

static const char *reason_key(sb_reason_t r)
{
    switch (r) {
    case SB_REASON_SCHEDULE: return "schedule";
    case SB_REASON_MANUAL: return "manual";
    case SB_REASON_FAULT: return "fault";
    case SB_REASON_BOOT: return "boot";
    default: return "none";
    }
}

/* ---------------- NVS ---------------- */

static void blob_from_cfg(const sched_cfg_t *c, sched_blob_t *b)
{
    memset(b, 0, sizeof(*b));
    b->ver = 1;
    b->enabled = c->enabled ? 1 : 0;
    b->fan_pct = c->standby_fan_pct;
    b->count = c->count > SCHED_MAX_WINDOWS ? SCHED_MAX_WINDOWS : c->count;
    for (int i = 0; i < b->count; i++) {
        b->w[i].enabled = c->win[i].enabled ? 1 : 0;
        b->w[i].days = c->win[i].days;
        b->w[i].action = c->win[i].action;
        b->w[i].profile_index = c->win[i].profile_index;
        b->w[i].start_min = c->win[i].start_min;
        b->w[i].end_min = c->win[i].end_min;
        memcpy(b->w[i].name, c->win[i].name, SCHED_NAME_LEN);
        b->w[i].name[SCHED_NAME_LEN - 1] = 0;
    }
}

static void cfg_from_blob(const sched_blob_t *b, sched_cfg_t *c)
{
    sched_cfg_defaults(c);
    c->enabled = b->enabled != 0;
    c->standby_fan_pct = sched_clamp_fan_pct(b->fan_pct);
    c->count = b->count > SCHED_MAX_WINDOWS ? SCHED_MAX_WINDOWS : b->count;
    for (int i = 0; i < c->count; i++) {
        c->win[i].enabled = b->w[i].enabled != 0;
        c->win[i].days = b->w[i].days & 0x7f;
        c->win[i].action = b->w[i].action <= SCHED_ACT_SAVED ? b->w[i].action : SCHED_ACT_STANDBY;
        c->win[i].profile_index = b->w[i].profile_index;
        c->win[i].start_min = b->w[i].start_min;
        c->win[i].end_min = b->w[i].end_min;
        memcpy(c->win[i].name, b->w[i].name, SCHED_NAME_LEN);
        c->win[i].name[SCHED_NAME_LEN - 1] = 0;
    }
}

static void save_flag(const char *key, bool v, bool erase_when_false)
{
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return;
    uint8_t cur = 0;
    bool have = nvs_get_u8(h, key, &cur) == ESP_OK;
    if (v && (!have || cur != 1)) { nvs_set_u8(h, key, 1); nvs_commit(h); }
    else if (!v && have) {
        if (erase_when_false) nvs_erase_key(h, key); else if (cur != 0) nvs_set_u8(h, key, 0);
        nvs_commit(h);
    }
    nvs_close(h);
}

static bool load_flag(const char *key)
{
    nvs_handle_t h;
    uint8_t v = 0;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;
    nvs_get_u8(h, key, &v);
    nvs_close(h);
    return v == 1;
}

void standby_mgr_boot(b30_config_t *cfg, b30_runtime_state_t *rt)
{
    s_cfg = cfg;
    s_rt = rt;
    if (!s_lock) s_lock = xSemaphoreCreateRecursiveMutex();
    sched_cfg_defaults(&s_sched);
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) == ESP_OK) {
        sched_blob_t b;
        size_t len = sizeof(b);
        if (nvs_get_blob(h, K_SCHED, &b, &len) == ESP_OK && len == sizeof(b) && b.ver == 1) cfg_from_blob(&b, &s_sched);
        nvs_close(h);
    }
    bool marker = load_flag(K_MARK);
    bool ovr = load_flag(K_OVR);
    if (ovr) save_flag(K_OVR, false, true);   /* one-shot: never survives a second boot (rule c) */
    s_boot_marker = marker;
    sb_boot(&s_sb, marker, ovr, now_ms());
    sp_init(&s_sp);
    if (sb_holds_boards(&s_sb)) {
        s_reason = SB_REASON_BOOT;
        s_jobs_blocked = true;
        s_owns_fans = true;
        s_phase = PH_STANDBY;
        ESP_LOGW(TAG, "Booting held for scheduled standby: boards stay OFF until the clock decides");
        event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby: booted held (last decision was scheduled standby), boards stay off");
    } else if (ovr) {
        ESP_LOGW(TAG, "Resume was pressed before the restart: a standby window active now is overridden until it ends");
    }
}

bool standby_mgr_boot_holds(void) { return sb_holds_boards(&s_sb); }

/* ---------------- helpers ---------------- */

static void evaluate(void)
{
    int64_t utc = (int64_t)time(NULL);
    nc_tz_t tz;
    net_diag_tz_get(&tz);
    sched_evaluate_tz(&s_sched, utc, &tz, &s_ev);
}

static void hhmm_local(int64_t local_s, char *out)
{
    out[0] = 0;
    if (local_s <= 0) return;
    int m = (int)((local_s % 86400) / 60);
    snprintf(out, 6, "%02d:%02d", m / 60, m % 60);
}

static void set_fans(uint8_t pct)
{
    /* while safe start is active its fixed fan speed wins over standby. */
    if (!safe_start_hashing_allowed()) pct = SAFE_START_FAN_PCT;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        emc2302_b30_set_duty(c, pct);
        s_rt->fan_duty[c] = pct;
    }
    s_fan_now = pct;
}

static float max_chip_temp(void)
{
    float m = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
            if (s_rt->chain[c].chip_temp_valid[i] && s_rt->chain[c].chip_temp_c[i] > m)
                m = s_rt->chain[c].chip_temp_c[i];
    return m;
}

static float max_board_temp(void)
{
    float m = 0;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        if (s_rt->board_temp_c[c] > m) m = s_rt->board_temp_c[c];
    return m;
}

static void discord_standby(bool start, const char *why)
{
    char msg[160];
    char hm[6];
    hhmm_local(s_ev.next_standby_change_local, hm);
    if (start && hm[0] && s_reason == SB_REASON_SCHEDULE)
        snprintf(msg, sizeof(msg), "Costean OS status: standby started (%s), resumes %s.", why, hm);
    else if (start)
        snprintf(msg, sizeof(msg), "Costean OS status: standby started (%s).", why);
    else
        snprintf(msg, sizeof(msg), "Costean OS status: standby ended (%s), mining starts again.", why);
    discord_alerts_notify_status(msg);
}

/* ---------------- shutdown / start-up ---------------- */

static void shutdown_begin(sb_reason_t why)
{
    s_reason = why;
    s_jobs_blocked = true;
    s_owns_fans = true;
    s_phase = PH_STOPPING;
    s_phase_since_ms = now_ms();
    tune_mgr_set_paused(true);
    ESP_LOGW(TAG, "Standby shutdown starting (%s): jobs stopped", reason_key(why));
}

/* One step per second. Returns nothing; sets phase. */
static void shutdown_step(void)
{
    switch (s_phase) {
    case PH_STOPPING:
        s_phase = PH_CLOCKS;
        /* fall through */
    case PH_CLOCKS: {
        bool done = true;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            bm1373_chain_status_t st;
            bm1373_chain_get_status(c, &st);
            if (!st.initialized) continue;
            uint16_t hi = 0;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
                if (st.chip_freq_mhz[i] > hi) hi = st.chip_freq_mhz[i];
            if (hi == 0) hi = st.freq_mhz;
            if (hi > CLOCK_FLOOR_MHZ) {
                uint16_t next = hi > CLOCK_FLOOR_MHZ + 50 ? (uint16_t)(hi - 50) : CLOCK_FLOOR_MHZ;
                bm1373_chain_set_frequency(c, next);
                if (next > CLOCK_FLOOR_MHZ) done = false;
            }
        }
        if (done) s_phase = PH_VOLTAGE;
        break;
    }
    case PH_VOLTAGE: {
        bool done = true;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            if (!tps546_b30_is_present(c)) continue;
            uint16_t cur = tps546_b30_commanded_mv(c);
            if (cur > B30_MIN_VOLT_MV) {
                uint16_t step = s_cfg->volt_step_limit_mv ? s_cfg->volt_step_limit_mv : 50;
                if (step < 25) step = 25;
                uint16_t next = (uint16_t)(cur - B30_MIN_VOLT_MV <= step ? B30_MIN_VOLT_MV : cur - step);
                tps546_b30_ramp_voltage_step_mv(c, next, step);
                if (next > B30_MIN_VOLT_MV) done = false;
            }
        }
        if (done) { s_phase = PH_RAIL_OFF; s_rail_off_ms = now_ms(); }
        break;
    }
    case PH_RAIL_OFF: {
        tps546_b30_shutdown_all();   /* OPERATION off on both regulators */
        bm1373_chains_hold_reset();
        vTaskDelay(pdMS_TO_TICKS(200));
        bool off = true;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            if (!tps546_b30_is_present(c)) continue;
            tps546_telemetry_t t;
            if (tps546_b30_read_telemetry(c, &t) != ESP_OK) { off = false; continue; }
            if (t.vout_v * 1000.0f > RAIL_OFF_MV) off = false;
        }
        if (!off && now_ms() - s_rail_off_ms < 6000) break;   /* retry for a few seconds */
        if (!off) {
            s_phase = PH_FAILED;
            set_fans(100);
            ESP_LOGE(TAG, "Standby: rail did not turn off; fans 100%%");
            event_log_record(EV_ERROR, EV_CAT_SYSTEM, "Standby: regulator output did not turn off (fault)");
            break;
        }
        s_phase = PH_COOLING;
        s_cool_start_ms = now_ms();
        set_fans(100);
        ESP_LOGW(TAG, "Standby: rails off and confirmed; cooling with fans 100%%");
        break;
    }
    case PH_COOLING: {
        float chip = max_chip_temp();
        float board = max_board_temp();
        float t = chip > 1.0f ? chip : board;
        int64_t el = (now_ms() - s_cool_start_ms) / 1000;
        if ((t > 1.0f && t <= COOL_TARGET_C) || el >= COOL_MAX_S) {
            s_phase = PH_STANDBY;
            set_fans(s_sched.standby_fan_pct);
            ESP_LOGW(TAG, "Standby: cooled to %.1f C after %lld s; fans %u%%", t, (long long)el, s_sched.standby_fan_pct);
        } else {
            set_fans(100);
        }
        break;
    }
    case PH_STANDBY:
        if (s_rt->fault == SAFETY_OK && s_fan_now != s_sched.standby_fan_pct) set_fans(s_sched.standby_fan_pct);
        /* keep rails off */
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            if (s_rt->vcore[c].enabled) tps546_b30_set_enabled(c, false);
        }
        break;
    default:
        break;
    }
}

/* Normal start-up, the same sequence as boot. */
static bool startup_boards(void)
{
    /* safe start keeps the boards unpowered; only Start hashing powers them. */
    if (!safe_start_hashing_allowed()) return false;
    s_phase = PH_STARTING;
    bool any = false;
    tune_settings_t base;
    tune_mgr_baseline(&base);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (!tps546_b30_is_present(c)) continue;
        if (tps546_b30_set_enabled(c, true) == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(100));
            tps546_b30_ramp_voltage_mv(c, chip_tuning_board_volt(&base, c));
            vTaskDelay(pdMS_TO_TICKS(100));
            if (bm1373_chain_init_chips(c, chip_tuning_chip_freq(&base, c, 0)) != ESP_OK) {
                ESP_LOGW(TAG, "Board %d ASIC init failed on resume; turning off board VCORE", c);
                tps546_b30_set_enabled(c, false);
            } else {
                any = true;
            }
        }
    }
    tune_mgr_hw_forget();
    tune_mgr_set_paused(false);
    s_jobs_blocked = false;
    s_owns_fans = false;
    s_phase = PH_NONE;
    /* give fans back to the normal control */
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (!s_cfg->fan_auto) emc2302_b30_set_duty(c, s_cfg->fan_duty[c]);
    }
    return any;
}

/* ---------------- profiles ---------------- */

static bool custom_available(void)
{
    if (s_cfg->boot_default_set) return true;
    return s_cfg->work_mode == B30_MODE_CUSTOM;
}

static bool resolve_profile(uint8_t action, int8_t index, tune_settings_t *out)
{
    switch (action) {
    case SCHED_ACT_ECO: chip_tuning_preset(out, B30_MODE_ECO); return true;
    case SCHED_ACT_NORMAL: chip_tuning_preset(out, B30_MODE_NORMAL); return true;
    case SCHED_ACT_TURBO: chip_tuning_preset(out, B30_MODE_TURBO); return true;
    case SCHED_ACT_CUSTOM:
        if (s_cfg->boot_default_set) {
            const b30_tune_profile_t *p = &s_cfg->boot_default;
            memset(out, 0, sizeof(*out));
            out->mode = p->mode <= 2 ? p->mode : 0;
            out->work_mode = B30_MODE_CUSTOM;
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                out->board_volt[c] = p->board_volt_mv[c];
                out->board_freq[c] = p->chip_freq_mhz[c][0];
                for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) out->chip_freq[c][i] = p->chip_freq_mhz[c][i];
            }
            out->volt_mv = out->board_volt[0];
            out->freq_mhz = out->chip_freq[0][0];
            chip_tuning_normalize(out);
            return true;
        }
        if (s_cfg->work_mode == B30_MODE_CUSTOM) { tune_mgr_baseline(out); return true; }
        return false;
    case SCHED_ACT_SAVED:
        if (index < 0 || index >= B30_TUNE_PROFILES || !s_cfg->profiles[index].used) return false;
        {
            const b30_tune_profile_t *p = &s_cfg->profiles[index];
            memset(out, 0, sizeof(*out));
            out->mode = p->mode <= 2 ? p->mode : 0;
            out->work_mode = B30_MODE_CUSTOM;
            for (int c = 0; c < B30_CHAIN_COUNT; c++) {
                out->board_volt[c] = p->board_volt_mv[c];
                out->board_freq[c] = p->chip_freq_mhz[c][0];
                for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) out->chip_freq[c][i] = p->chip_freq_mhz[c][i];
            }
            out->volt_mv = out->board_volt[0];
            out->freq_mhz = out->chip_freq[0][0];
            chip_tuning_normalize(out);
            return true;
        }
    default:
        return false;
    }
}

static void profile_name(uint8_t action, int8_t index, char *out, size_t cap)
{
    if (action == SCHED_ACT_SAVED && index >= 0 && index < B30_TUNE_PROFILES)
        snprintf(out, cap, "saved profile %d (%s)", index + 1, s_cfg->profiles[index].name);
    else
        snprintf(out, cap, "%s", sched_action_key(action));
}

static const char *window_name(int i)
{
    if (i < 0 || i >= s_sched.count) return "";
    return s_sched.win[i].name;
}

static void profile_tick(void)
{
    if (s_manual_tuning_pending) {
        s_manual_tuning_pending = false;
        sp_note_manual_change(&s_sp);
    }
    if (s_thermal_pending) {
        s_thermal_pending = false;
        sp_note_thermal_stepdown(&s_sp);
    }
    bool standby_active = sb_is_off(&s_sb) || s_sb.mode == SB_MANUAL_OFF || s_phase != PH_NONE
                       || (s_ev.clock_valid && s_ev.standby);
    bool avail = true;
    if (s_ev.profile_window >= 0) {
        tune_settings_t tmp;
        avail = resolve_profile(s_ev.profile_action, s_ev.profile_index, &tmp);
    }
    sp_in_t in = {
        .sched_loaded = true,
        .clock_valid = s_ev.clock_valid,
        .sched_enabled = s_sched.enabled,
        .standby_active = standby_active,
        .sched_profile = s_ev.profile_window >= 0 ? s_ev.profile_action : SCHED_ACT_STANDBY,
        .sched_index = s_ev.profile_window >= 0 ? s_ev.profile_index : -1,
        .sched_window = (int8_t)s_ev.profile_window,
        .sched_gen = s_sched_gen,
        .profile_available = avail,
    };
    sp_mode_t before = s_sp.mode;
    sp_step(&s_sp, &in);

    if (standby_active || s_rt->fault != SAFETY_OK) return;   /* nothing is applied while the boards are off */

    if (s_sp.apply_profile) {
        if (!s_profile_applied || s_applied_action != s_sp.scheduled_profile || s_applied_index != s_sp.scheduled_index
            || !tune_mgr_overlay_active()) {
            tune_settings_t t;
            if (resolve_profile(s_sp.scheduled_profile, s_sp.scheduled_index, &t)) {
                tune_mgr_overlay_apply(&t);
                s_profile_applied = true;
                s_applied_action = s_sp.scheduled_profile;
                s_applied_index = s_sp.scheduled_index;
                char pn[48];
                profile_name(s_applied_action, s_applied_index, pn, sizeof(pn));
                event_log_record(EV_INFO, EV_CAT_TUNING, "Schedule: profile %s applied (window '%s')", pn,
                                 window_name(s_sp.active_window));
                ESP_LOGI(TAG, "Scheduled profile %s applied", pn);
            }
        }
    } else if (s_profile_applied) {
        s_profile_applied = false;
        if (tune_mgr_overlay_active()) {
            tune_mgr_overlay_clear();
            event_log_record(EV_INFO, EV_CAT_TUNING, "Schedule: profile window ended, baseline tuning restored");
        } else if (s_sp.mode == SP_OVERRIDE || before == SP_OVERRIDE) {
            event_log_record(EV_INFO, EV_CAT_TUNING, "Schedule: profile window ended, manual tuning kept as baseline");
        }
    }
    if (before != s_sp.mode && s_sp.mode == SP_THERMAL_HOLD) {
        event_log_record(EV_WARN, EV_CAT_TUNING, "Schedule: overheat step-down held until the profile window ends");
    }
}

/* ---------------- main tick ---------------- */

static int sd_phase_code(void)
{
    if (s_phase == PH_NONE) return SB_SD_NONE;
    if (s_phase == PH_STANDBY) return SB_SD_SAFE;
    if (s_phase == PH_FAILED) return SB_SD_FAILED;
    return SB_SD_BUSY;
}

void standby_mgr_tick(uint32_t uptime_s)
{
    (void)uptime_s;
    lock();
    evaluate();
    bool fault = s_rt->fault != SAFETY_OK || s_phase == PH_FAILED;

    int req = s_req;
    s_req = 0;
    if (req == 1) {
        sb_manual_shutdown(&s_sb);
        save_flag(K_MARK, false, false);
        if (s_phase == PH_NONE || s_phase == PH_STARTING) shutdown_begin(SB_REASON_MANUAL);
        else s_reason = SB_REASON_MANUAL;   /* already shutting down or off: now it belongs to the user */
        event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby started (manual)");
        discord_standby(true, "manual");
    } else if (req == 2) {
        /* No clock yet: a held boot can only be inside a standby window, so treat it as one (rule c). */
        bool in_win = (s_ev.clock_valid && s_ev.standby) || (!s_ev.clock_valid && s_sb.mode == SB_HOLD);
        sb_reason_t was = s_reason;
        sb_manual_resume(&s_sb, in_win);
        save_flag(K_MARK, s_sb.marker, false);
        if (s_phase != PH_NONE) {
            startup_boards();
            event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby ended (manual resume%s), normal start-up",
                             in_win ? ", standby window overridden until it ends" : "");
            discord_standby(false, "manual");
        }
        (void)was;
        s_reason = SB_REASON_NONE;
    }

    sb_in_t in = {
        .sched_known = s_ev.clock_valid,
        .want_standby = s_ev.clock_valid && s_ev.standby,
        .fault = fault,
        .sd_phase = sd_phase_code(),
        .now_ms = now_ms(),
    };
    sb_mode_t before = s_sb.mode;
    bool marker_before = s_sb.marker;
    sb_act_t a = sb_step(&s_sb, &in);
    if (s_sb.marker != marker_before) save_flag(K_MARK, s_sb.marker, false);

    if (a == SB_ACT_SHUTDOWN) {
        if (s_sb.mode == SB_STANDBY && before == SB_HOLD) {
            /* boot hold confirmed inside the window: rails are already off, confirm and cool */
            s_reason = SB_REASON_SCHEDULE;
            s_phase = PH_RAIL_OFF;
            s_phase_since_ms = now_ms();
            s_rail_off_ms = s_phase_since_ms;
            event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby started (schedule, window '%s') after boot hold",
                             window_name(s_ev.standby_window));
        } else {
            shutdown_begin(SB_REASON_SCHEDULE);
            event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby started (schedule, window '%s')",
                             window_name(s_ev.standby_window));
        }
        discord_standby(true, "schedule");
    } else if (a == SB_ACT_RESUME) {
        const char *why = s_sched.enabled ? "schedule" : "schedules turned off";
        startup_boards();
        event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby ended (%s), normal start-up", why);
        discord_standby(false, why);
        s_reason = SB_REASON_NONE;
    } else if (a == SB_ACT_RELEASE) {
        startup_boards();
        event_log_record(EV_INFO, EV_CAT_SYSTEM, "Standby ended (%s), boards started like a normal boot",
                         s_sb.hold_timed_out ? "no network time after 30 min" :
                         (s_sched.enabled ? "schedule" : "schedules turned off"));
        discord_standby(false, "schedule");
        s_reason = SB_REASON_NONE;
    }
    if (before == SB_HOLD && s_sb.mode == SB_HOLD && s_owns_fans && s_rt->fault == SAFETY_OK) {
        set_fans(s_sched.standby_fan_pct);
    }

    /* advance a shutdown in progress */
    if (s_phase != PH_NONE && s_phase != PH_STARTING) {
        if (s_rt->fault != SAFETY_OK) {
            /* fault wins: rails are already cut by the safety handler, fans at 100 % */
            s_owns_fans = false;
        } else {
            int prev = s_phase;
            if (prev == PH_RAIL_OFF) s_phase_since_ms = s_phase_since_ms ? s_phase_since_ms : now_ms();
            shutdown_step();
        }
    }

    profile_tick();
    unlock();
}

bool standby_mgr_jobs_blocked(void) { return s_jobs_blocked || sb_holds_boards(&s_sb); }
bool standby_mgr_owns_fans(void) { return s_owns_fans && s_rt && s_rt->fault == SAFETY_OK; }

bool standby_mgr_screen_active(void)
{
    return s_phase != PH_NONE && s_phase != PH_STARTING;
}

void standby_mgr_screen_text(char *until, size_t ucap, char *reason, size_t rcap)
{
    lock();
    until[0] = 0;
    if (s_sb.mode == SB_STANDBY && s_ev.next_standby_change_local) hhmm_local(s_ev.next_standby_change_local, until);
    if (until[0] && ucap < 6) until[0] = 0;
    const char *r = s_sb.mode == SB_HOLD ? "Waiting for network time" :
                    s_sb.mode == SB_MANUAL_OFF ? "Manual standby" :
                    s_phase == PH_FAILED ? "Shutdown failed" : "Scheduled standby";
    if (s_rt && s_rt->fault != SAFETY_OK) r = "Safety fault";
    snprintf(reason, rcap, "%s", r);
    unlock();
}

void standby_mgr_on_fault(void)
{
    lock();
    if (s_phase != PH_NONE) {
        s_reason = SB_REASON_FAULT;
        s_owns_fans = false;
        s_jobs_blocked = true;
        event_log_record(EV_ERROR, EV_CAT_SYSTEM, "Standby: safety fault during standby; boards stay off");
    }
    unlock();
}

void standby_mgr_note_manual_tuning(void)
{
    lock();
    s_manual_tuning_pending = true;
    s_profile_applied = false;
    unlock();
}

bool standby_mgr_note_thermal_stepdown(void)
{
    lock();
    bool held = (s_sp.mode == SP_SCHEDULED || s_sp.mode == SP_THERMAL_HOLD) && s_sp.active_window >= 0;
    if (held) s_thermal_pending = true;
    unlock();
    return held;
}

void standby_mgr_get_config(sched_cfg_t *out)
{
    lock();
    *out = s_sched;
    unlock();
}

const char *standby_mgr_set_config(const sched_cfg_t *cfg)
{
    sched_cfg_t c = *cfg;
    if (c.count > SCHED_MAX_WINDOWS) return "at most 8 windows";
    c.standby_fan_pct = sched_clamp_fan_pct(c.standby_fan_pct);
    bool used[B30_TUNE_PROFILES];
    lock();
    for (int i = 0; i < B30_TUNE_PROFILES; i++) used[i] = s_cfg->profiles[i].used;
    for (int i = 0; i < c.count; i++) {
        const char *e = sched_validate_window(&c.win[i], used);
        if (e) { unlock(); return e; }
        if (c.win[i].action == SCHED_ACT_CUSTOM && !custom_available()) {
            unlock();
            return "no saved Custom profile: use 'Set as my default' or run Custom first";
        }
    }
    sched_blob_t b;
    blob_from_cfg(&c, &b);
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, K_SCHED, &b, sizeof(b));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) { unlock(); return "could not save the schedule"; }
    bool was_enabled = s_sched.enabled;
    s_sched = c;
    s_sched_gen++;
    unlock();
    event_log_record(EV_INFO, EV_CAT_SYSTEM, "Schedule saved: %s, %u window%s, standby fans %u%%",
                     c.enabled ? "on" : "off", c.count, c.count == 1 ? "" : "s", c.standby_fan_pct);
    (void)was_enabled;
    return NULL;
}

void standby_mgr_status(standby_status_t *o)
{
    lock();
    memset(o, 0, sizeof(*o));
    o->mode = s_sb.mode;
    o->reason = s_reason;
    if (s_rt && s_rt->fault != SAFETY_OK && s_phase != PH_NONE) o->reason = SB_REASON_FAULT;
    o->phase = phase_key(s_phase);
    o->boards_off = s_phase != PH_NONE && s_phase != PH_STARTING;
    o->clock_valid = s_ev.clock_valid;
    if (s_sb.mode == SB_STANDBY && s_ev.next_standby_change_local && s_ev.clock_valid) {
        o->until_utc = s_ev.next_standby_change_utc;
        hhmm_local(s_ev.next_standby_change_local, o->until_hhmm);
    }
    o->fan_pct = s_sched.standby_fan_pct;
    o->fan_now_pct = s_fan_now;
    o->shutdown_failed = s_phase == PH_FAILED;
    o->hold_timed_out = s_sb.hold_timed_out;
    o->sched_enabled = s_sched.enabled;
    o->active_window = -1;
    if (s_sched.enabled && s_ev.clock_valid) {
        if (s_ev.standby) o->active_window = s_ev.standby_window;
        else if (s_ev.profile_window >= 0) o->active_window = s_ev.profile_window;
    }
    snprintf(o->active_window_name, sizeof(o->active_window_name), "%s", window_name(o->active_window));
    o->profile_action = s_sp.scheduled_profile;
    o->profile_index = s_sp.scheduled_index;
    o->profile_mode = s_sp.mode;
    o->local_now = s_ev.local_now;
    unlock();
}

const char *standby_mgr_request_standby(bool *conflict)
{
    *conflict = false;
    lock();
    const char *e = NULL;
    if (s_rt->fault != SAFETY_OK) { e = "Safety shutdown is active"; *conflict = true; }
    else if (s_sb.mode == SB_MANUAL_OFF && s_phase != PH_NONE) { e = "Already in manual standby"; *conflict = true; }
    else s_req = 1;
    unlock();
    return e;
}

const char *standby_mgr_request_resume(bool *conflict)
{
    *conflict = false;
    lock();
    const char *e = NULL;
    if (s_rt->fault != SAFETY_OK) { e = "Safety shutdown is active; resume is not allowed"; *conflict = true; }
    else if (s_phase == PH_FAILED) { e = "Standby shutdown failed; restart the miner"; *conflict = true; }
    else if (s_phase == PH_NONE && !sb_holds_boards(&s_sb)) { e = "Not in standby"; *conflict = true; }
    else if (s_phase != PH_NONE && s_phase != PH_STANDBY && s_phase != PH_COOLING) { e = "Shutdown still in progress; try again shortly"; *conflict = true; }
    else s_req = 2;
    unlock();
    return e;
}
