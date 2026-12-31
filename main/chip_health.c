/* Costean OS B30: per-chip health evaluation and manual per-chip frequency limits. */
#include "chip_health.h"
#include "chip_tuning.h"
#include <math.h>
#include <string.h>

uint16_t chip_health_mode_freq(const tune_settings_t *s)
{
    uint16_t f = s->freq_mhz;
    if (s->work_mode == B30_MODE_ECO) f = B30_PRESET_ECO_FREQ;
    else if (s->work_mode == B30_MODE_NORMAL) f = B30_PRESET_NORMAL_FREQ;
    else if (s->work_mode == B30_MODE_TURBO) f = B30_PRESET_TURBO_FREQ;
    if (f < B30_MIN_FREQ_MHZ) f = B30_MIN_FREQ_MHZ;
    if (f > B30_MAX_FREQ_MHZ) f = B30_MAX_FREQ_MHZ;
    return f;
}

uint16_t chip_health_clamp_manual(double mhz, uint16_t mode_freq)
{
    if (isnan(mhz)) mhz = mode_freq;
    if (mhz < B30_MIN_FREQ_MHZ) mhz = B30_MIN_FREQ_MHZ;
    if (mhz > mode_freq) mhz = mode_freq;
    if (mhz > B30_MAX_FREQ_MHZ) mhz = B30_MAX_FREQ_MHZ;
    uint16_t r = chip_tuning_snap_freq((float)mhz);
    /* Snapping must not push the result past the mode frequency. */
    if (r > mode_freq) r = mode_freq;
    if (r < B30_MIN_FREQ_MHZ) r = B30_MIN_FREQ_MHZ;
    return r;
}

uint16_t chip_health_step(uint16_t current_mhz, double delta_mhz, uint16_t mode_freq)
{
    if (isnan(delta_mhz)) delta_mhz = 0.0;
    return chip_health_clamp_manual((double)current_mhz + delta_mhz, mode_freq);
}

bool chip_health_manual_active(const tune_settings_t *s)
{
    uint16_t m = chip_health_mode_freq(s);
    for (int c = 0; c < B30_CHAIN_COUNT; c++)
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++)
            if (chip_tuning_chip_freq(s, c, i) != m) return true;
    return false;
}

bool chip_health_autotune_allowed(const tune_settings_t *s)
{
    return !chip_health_manual_active(s);
}

static float norm(const chip_hs_input_t *x)
{
    return x->freq_mhz ? x->hashrate_ths / (float)x->freq_mhz : x->hashrate_ths;
}

void chip_health_evaluate(const chip_hs_input_t in[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN],
                          uint32_t uptime_s,
                          chip_hs_result_t out[B30_CHAIN_COUNT][B30_CHIPS_PER_CHAIN])
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        uint32_t chain_nonces = 0;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) chain_nonces += in[c][i].nonces;
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            const chip_hs_input_t *x = &in[c][i];
            chip_hs_result_t *r = &out[c][i];
            memset(r, 0, sizeof(*r));
            r->error_pct = x->checked ? (float)x->hw_errors * 100.0f / (float)x->checked : 0.0f;
            r->error_1m_pct = x->checked_1m ? (float)x->hw_errors_1m * 100.0f / (float)x->checked_1m : 0.0f;
            r->no_reply_pct = x->polls ? (float)x->no_reply * 100.0f / (float)x->polls : 0.0f;
            r->ratio = 1.0f;
            if (!x->powered) { r->state = CHIP_HS_OFF; continue; }

            /* Compare with the other chips on the same board, normalized by frequency so a
             * deliberately lowered chip is not flagged just for running slower. */
            float sum = 0.0f;
            int n = 0;
            uint32_t others_nonces = 0;
            for (int k = 0; k < B30_CHIPS_PER_CHAIN; k++) {
                if (k == i || !in[c][k].powered) continue;
                sum += norm(&in[c][k]);
                others_nonces += in[c][k].nonces;
                n++;
            }
            float ref = n ? sum / (float)n : 0.0f;
            if (ref > 0.0f) r->ratio = norm(x) / ref;

            bool warm = uptime_s < CHIP_HS_MIN_UPTIME_S || chain_nonces < CHIP_HS_MIN_CHAIN_NONCES;
            if (warm) { r->state = CHIP_HS_WARMUP; continue; }

            if (x->nonces == 0 && others_nonces >= CHIP_HS_MIN_CHAIN_NONCES) r->reasons |= CHIP_HS_REASON_SILENT;
            if (n > 0 && ref > 0.0f && r->ratio < CHIP_HS_LOW_HASH_RATIO) r->reasons |= CHIP_HS_REASON_LOW_HASH;
            if (x->checked_1m >= CHIP_HS_MIN_CHECKED_1M && r->error_1m_pct >= CHIP_HS_HIGH_ERROR_PCT) r->reasons |= CHIP_HS_REASON_ERRORS;
            if (x->polls >= CHIP_HS_MIN_POLLS && x->no_reply >= 5 && r->no_reply_pct >= CHIP_HS_NO_REPLY_PCT)
                r->reasons |= CHIP_HS_REASON_NO_REPLY;
            r->state = r->reasons ? CHIP_HS_WEAK : CHIP_HS_OK;
        }
    }
}

const char *chip_health_state_key(chip_hs_state_t s)
{
    switch (s) {
        case CHIP_HS_OFF: return "off";
        case CHIP_HS_WARMUP: return "warmup";
        case CHIP_HS_WEAK: return "weak";
        default: return "ok";
    }
}

const char *chip_health_restart_note(const char *reason)
{
    if (!reason) return "";
    if (strstr(reason, "watchdog") || strstr(reason, "Watchdog"))
        return "Watchdog restart: the firmware stopped responding. A chip that stops answering or floods errors can stall mining; check the weak-chip flags and the saved log lines.";
    if (strstr(reason, "panic") || strstr(reason, "Crash"))
        return "Crash restart: see the crash address and log lines in the restart report.";
    if (strstr(reason, "brownout") || strstr(reason, "Brownout") || strstr(reason, "Power dip") || strstr(reason, "glitch"))
        return "Power dip restart: check the power supply and cable rather than chip tuning.";
    if (strstr(reason, "Software") || strstr(reason, "software"))
        return "Software restart (reboot, update or settings change).";
    return "";
}
