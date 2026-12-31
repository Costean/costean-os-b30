#include "chip_tuning.h"
#include "bm1373_core.h"
#include <math.h>
#include <string.h>

const char *chip_tuning_mode_key(uint8_t mode)
{
    switch (mode) {
        case B30_TUNE_BOARD: return "board";
        case B30_TUNE_CHIP:  return "chip";
        default:             return "sync";
    }
}

const char *chip_tuning_mode_label(uint8_t mode)
{
    switch (mode) {
        case B30_TUNE_BOARD: return "independent per board";
        case B30_TUNE_CHIP:  return "independent per chip";
        default:             return "synchronized";
    }
}

int chip_tuning_mode_from_str(const char *s)
{
    if (!s) return -1;
    if (strcmp(s, "sync") == 0 || strcmp(s, "synchronized") == 0) return B30_TUNE_SYNC;
    if (strcmp(s, "board") == 0 || strcmp(s, "independent_board") == 0 || strcmp(s, "independent") == 0) return B30_TUNE_BOARD;
    if (strcmp(s, "chip") == 0 || strcmp(s, "independent_chip") == 0) return B30_TUNE_CHIP;
    return -1;
}

uint16_t chip_tuning_snap_freq(float mhz)
{
    if (!(mhz > 0.0f)) mhz = B30_MIN_FREQ_MHZ;
    /* Use the closest frequency the PLL can actually produce (about 1 MHz apart), so the
     * 5 MHz nudges in the UI stay 5 MHz. The 6.25 MHz points are all exact. */
    if (mhz < B30_MIN_FREQ_MHZ) mhz = B30_MIN_FREQ_MHZ;
    if (mhz > B30_MAX_FREQ_MHZ) mhz = B30_MAX_FREQ_MHZ;
    uint32_t reg = 0;
    float actual = bm1373_calc_pll(mhz, &reg);
    return (uint16_t)lrintf(actual);
}

void chip_tuning_from_config(const b30_config_t *cfg, tune_settings_t *out)
{
    memset(out, 0, sizeof(*out));
    out->mode = cfg->tune_mode <= B30_TUNE_CHIP ? cfg->tune_mode : B30_TUNE_SYNC;
    out->work_mode = cfg->work_mode;
    out->freq_mhz = cfg->freq_mhz;
    out->volt_mv = cfg->volt_mv;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        out->board_freq[c] = cfg->chain_freq_mhz[c];
        out->board_volt[c] = cfg->chain_volt_mv[c];
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) out->chip_freq[c][i] = cfg->chip_freq_mhz[c][i];
    }
}

void chip_tuning_to_config(const tune_settings_t *s, b30_config_t *cfg)
{
    cfg->tune_mode = s->mode;
    cfg->work_mode = s->work_mode;
    cfg->freq_mhz = s->freq_mhz;
    cfg->volt_mv = s->volt_mv;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        cfg->chain_freq_mhz[c] = s->board_freq[c];
        cfg->chain_volt_mv[c] = s->board_volt[c];
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) cfg->chip_freq_mhz[c][i] = s->chip_freq[c][i];
    }
    cfg->tune_independent = (s->mode != B30_TUNE_SYNC);
    config_store_clamp(cfg);
}

uint16_t chip_tuning_chip_freq(const tune_settings_t *s, int board, int chip)
{
    if (board < 0 || board >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return s->freq_mhz;
    if (s->mode == B30_TUNE_CHIP) return s->chip_freq[board][chip];
    if (s->mode == B30_TUNE_BOARD) return s->board_freq[board];
    return s->chip_freq[0][chip]; /* SYNC: Board 1 follows the matching Board 0 chip */
}

uint16_t chip_tuning_board_volt(const tune_settings_t *s, int board)
{
    if (s->mode != B30_TUNE_SYNC && board >= 0 && board < B30_CHAIN_COUNT) return s->board_volt[board];
    return s->volt_mv;
}

bool chip_tuning_equal(const tune_settings_t *a, const tune_settings_t *b)
{
    if (a->mode != b->mode) return false;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        if (chip_tuning_board_volt(a, c) != chip_tuning_board_volt(b, c)) return false;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            if (chip_tuning_chip_freq(a, c, i) != chip_tuning_chip_freq(b, c, i)) return false;
        }
    }
    return true;
}

const char *chip_tuning_check_freq(double mhz)
{
    if (isnan(mhz)) return "Frequency must be a number";
    if (mhz < B30_MIN_FREQ_MHZ || mhz > B30_MAX_FREQ_MHZ) return "Frequency must be between 300 and 800 MHz";
    return NULL;
}

const char *chip_tuning_check_volt(double mv)
{
    if (isnan(mv)) return "Voltage must be a number";
    if (mv < B30_MIN_VOLT_MV || mv > B30_MAX_VOLT_MV) return "Board voltage must be between 2900 and 4200 mV";
    return NULL;
}

void chip_tuning_preset(tune_settings_t *s, uint8_t preset)
{
    uint16_t f = B30_PRESET_NORMAL_FREQ, v = B30_PRESET_NORMAL_MV;
    if (preset == B30_MODE_ECO) { f = B30_PRESET_ECO_FREQ; v = B30_PRESET_ECO_MV; }
    else if (preset == B30_MODE_TURBO) { f = B30_PRESET_TURBO_FREQ; v = B30_PRESET_TURBO_MV; }
    else preset = B30_MODE_NORMAL;
    s->mode = B30_TUNE_SYNC;
    s->work_mode = preset;
    s->freq_mhz = f;
    s->volt_mv = v;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        s->board_freq[c] = f;
        s->board_volt[c] = v;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) s->chip_freq[c][i] = f;
    }
}

float chip_tuning_expected_ths(const tune_settings_t *s)
{
    float t = 0.0f;
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
            t += (float)chip_tuning_chip_freq(s, c, i) * CHIP_TUNING_THS_PER_CHIP_MHZ;
    return t;
}

float chip_tuning_estimate_power_w(const tune_settings_t *s)
{
    /* CMOS dynamic power scales roughly with f * V^2; scaled from the reference point. */
    float p = 0.0f;
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        float v = (float)chip_tuning_board_volt(s, c) / CHIP_TUNING_REF_VOLT_MV;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            p += (CHIP_TUNING_REF_POWER_W / (float)B30_TOTAL_CHIPS) *
                 ((float)chip_tuning_chip_freq(s, c, i) / CHIP_TUNING_REF_FREQ_MHZ) * v * v;
        }
    }
    return p;
}

float chip_tuning_ramp_next(float cur, float target, float max_step)
{
    if (max_step <= 0.0f) max_step = CHIP_TUNING_RAMP_STEP_MHZ;
    float d = target - cur;
    if (fabsf(d) <= max_step) return target;
    return d > 0 ? cur + max_step : cur - max_step;
}

void tune_session_init(tune_session_t *ss, const tune_settings_t *confirmed)
{
    memset(ss, 0, sizeof(*ss));
    ss->confirmed = *confirmed;
    ss->active = *confirmed;
}

tune_event_t tune_session_apply(tune_session_t *ss, const tune_settings_t *trial, uint32_t now_s)
{
    if (!ss->pending && chip_tuning_equal(trial, &ss->confirmed) && trial->mode == ss->confirmed.mode) {
        ss->active = *trial;
        ss->confirmed = *trial;
        return TUNE_EV_CONFIRMED;
    }
    ss->active = *trial;
    ss->pending = true;
    ss->deadline_s = now_s + CHIP_TUNING_CONFIRM_S;
    ss->trials++;
    return TUNE_EV_TRIAL_STARTED;
}

tune_event_t tune_session_confirm(tune_session_t *ss)
{
    if (!ss->pending) return TUNE_EV_NONE;
    ss->confirmed = ss->active;
    ss->pending = false;
    return TUNE_EV_CONFIRMED;
}

tune_event_t tune_session_revert(tune_session_t *ss)
{
    if (!ss->pending) return TUNE_EV_NONE;
    ss->active = ss->confirmed;
    ss->pending = false;
    return TUNE_EV_REVERTED_USER;
}

tune_event_t tune_session_tick(tune_session_t *ss, uint32_t now_s)
{
    if (!ss->pending) return TUNE_EV_NONE;
    if ((int32_t)(now_s - ss->deadline_s) < 0) return TUNE_EV_NONE;
    ss->active = ss->confirmed;
    ss->pending = false;
    ss->auto_reverts++;
    return TUNE_EV_REVERTED_TIMEOUT;
}

tune_event_t tune_session_safety_trip(tune_session_t *ss)
{
    if (!ss->pending) return TUNE_EV_NONE;
    ss->active = ss->confirmed;
    ss->pending = false;
    return TUNE_EV_REVERTED_SAFETY;
}

void tune_session_set_confirmed(tune_session_t *ss, const tune_settings_t *s)
{
    ss->confirmed = *s;
    ss->active = *s;
    ss->pending = false;
}

uint32_t tune_session_seconds_left(const tune_session_t *ss, uint32_t now_s)
{
    if (!ss->pending) return 0;
    if ((int32_t)(ss->deadline_s - now_s) <= 0) return 0;
    return ss->deadline_s - now_s;
}

float chip_tuning_median(float *vals, int n)
{
    if (n <= 0) return 0.0f;
    for (int i = 1; i < n; i++) {
        float v = vals[i];
        int j = i - 1;
        while (j >= 0 && vals[j] > v) { vals[j + 1] = vals[j]; j--; }
        vals[j + 1] = v;
    }
    return (n & 1) ? vals[n / 2] : 0.5f * (vals[n / 2 - 1] + vals[n / 2]);
}

bool chip_tuning_error_outlier(uint32_t checked, float err_pct, float median_err_pct)
{
    if (checked < 200) return false;           /* too few samples to judge */
    if (err_pct < 1.0f) return false;
    return err_pct >= 2.0f * median_err_pct + 1.0f;
}

chip_health_t chip_tuning_chip_health(float temp_c, uint32_t checked, float err_pct,
                                     float median_err_pct, bool rail_on)
{
    if (!rail_on) return CHIP_HEALTH_IDLE;
    if (temp_c >= 90.0f) return CHIP_HEALTH_HOT;
    if (err_pct >= 5.0f && checked >= 50) return CHIP_HEALTH_HIGH_ERRORS;
    if (chip_tuning_error_outlier(checked, err_pct, median_err_pct)) return CHIP_HEALTH_HIGH_ERRORS;
    return CHIP_HEALTH_OK;
}

static uint16_t clamp_u16(int v, int lo, int hi) { return (uint16_t)(v < lo ? lo : v > hi ? hi : v); }

void chip_tuning_normalize(tune_settings_t *s)
{
    if (s->mode > B30_TUNE_CHIP) s->mode = B30_TUNE_SYNC;
    s->freq_mhz = chip_tuning_snap_freq(s->freq_mhz);
    s->volt_mv = clamp_u16(s->volt_mv, B30_MIN_VOLT_MV, B30_MAX_VOLT_MV);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        s->board_freq[c] = chip_tuning_snap_freq(s->board_freq[c]);
        s->board_volt[c] = clamp_u16(s->board_volt[c], B30_MIN_VOLT_MV, B30_MAX_VOLT_MV);
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) s->chip_freq[c][i] = chip_tuning_snap_freq(s->chip_freq[c][i]);
    }
    if (s->mode == B30_TUNE_SYNC) {
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            s->board_volt[c] = s->volt_mv;
            s->board_freq[c] = s->freq_mhz;
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) s->chip_freq[c][i] = s->chip_freq[0][i];
        }
    }
}

void chip_tuning_mirror(tune_settings_t *s)
{
    s->board_volt[1] = s->board_volt[0];
    s->board_freq[1] = s->board_freq[0];
    for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) s->chip_freq[1][i] = s->chip_freq[0][i];
    if (s->mode == B30_TUNE_SYNC) s->volt_mv = s->board_volt[0];
}

const char *chip_tuning_autotune_goal_key(uint8_t goal)
{
    switch (goal) {
        case AUTOTUNE_EFFICIENCY: return "efficiency";
        case AUTOTUNE_MAX_HASH:   return "max_hashrate";
        default:                  return "balanced";
    }
}

autotune_decision_t chip_tuning_autotune_decide(const autotune_input_t *in)
{
    autotune_decision_t d = { AUTOTUNE_HOLD, in->freq_mhz, in->board_volt_mv, "stable" };
    /* Hard guards: stay well inside the safety limits (chip 95, board 70, VR 100 C, 300 W). */
    bool hot = in->temp_c >= 85.0f || in->board_temp_c >= 63.0f || in->vr_temp_c >= 92.0f;
    bool near_power = in->board_power_w >= 270.0f;
    if ((hot || near_power) && in->freq_mhz > B30_MIN_FREQ_MHZ) {
        d.action = AUTOTUNE_LOWER_FREQ;
        d.new_freq_mhz = chip_tuning_snap_freq((float)in->freq_mhz - 12.5f);
        d.reason = hot ? "temperature margin low" : "board power near 300 W";
        return d;
    }
    if (hot || near_power) { d.reason = "at minimum frequency, holding"; return d; }
    if (in->checked_1m < 100) { d.reason = "waiting for 1-minute error samples"; return d; }

    float high = in->goal == AUTOTUNE_EFFICIENCY ? 1.5f : in->goal == AUTOTUNE_MAX_HASH ? 4.0f : 2.5f;
    float low  = in->goal == AUTOTUNE_EFFICIENCY ? 0.3f : in->goal == AUTOTUNE_MAX_HASH ? 1.5f : 0.8f;
    bool headroom = in->temp_c <= 78.0f && in->board_temp_c <= 58.0f && in->vr_temp_c <= 85.0f &&
                    in->board_power_w <= 240.0f;

    if (in->err_rate_1m_pct > high) {
        if (in->freq_mhz > B30_MIN_FREQ_MHZ) {
            d.action = AUTOTUNE_LOWER_FREQ;
            d.new_freq_mhz = chip_tuning_snap_freq((float)in->freq_mhz - 6.25f);
            d.reason = "1-minute HW error rate high";
        }
        return d;
    }
    if (in->err_rate_1m_pct <= low && headroom) {
        if (in->goal == AUTOTUNE_EFFICIENCY && !in->volt_lowered_before &&
            in->board_volt_mv > B30_MIN_VOLT_MV + 10) {
            d.action = AUTOTUNE_LOWER_VOLT;
            d.new_volt_mv = (uint16_t)(in->board_volt_mv - 10);
            d.reason = "low errors and good headroom: trim voltage for efficiency";
            return d;
        }
        if (in->goal != AUTOTUNE_EFFICIENCY && in->freq_mhz < B30_MAX_FREQ_MHZ) {
            d.action = AUTOTUNE_RAISE_FREQ;
            d.new_freq_mhz = chip_tuning_snap_freq((float)in->freq_mhz + 6.25f);
            d.reason = "low errors and good headroom: raise frequency";
            return d;
        }
    }
    return d;
}
