#pragma once
#include "chip_tuning.h"
#include "web_server.h"
#include "safety_ctrl.h"

/* Costean OS: firmware-side Chip Tuning manager.
 * Owns the trial/confirm session, the gradual frequency ramp, the 1-minute HW error
 * windows and Smart AutoTune. Called from the web server (httpd task) and the 1 Hz
 * control loop; all state is guarded by one mutex. */

typedef void (*tune_mgr_save_cb_t)(void);

void tune_mgr_init(b30_config_t *cfg, b30_runtime_state_t *rt);
void tune_mgr_lock(void);
void tune_mgr_unlock(void);

tune_session_t *tune_mgr_session(void);          /* call while locked */
bool tune_mgr_autotune_running(void);
uint8_t tune_mgr_autotune_goal(void);
uint32_t tune_mgr_autotune_steps(void);
const char *tune_mgr_autotune_status(void);

/* Put new trial settings on the hardware (RAM only). */
tune_event_t tune_mgr_apply(const tune_settings_t *trial);
tune_event_t tune_mgr_confirm(void);             /* saves confirmed settings to NVS */
tune_event_t tune_mgr_revert(void);

/* Called after /api/config saved new settings (Presets tab). */
void tune_mgr_on_config_saved(void);
/* Called when the safety controller trips. */
void tune_mgr_on_safety_trip(safety_fault_t fault);

/* 1 Hz from the control loop: ramp, auto-revert, AutoTune. */
void tune_mgr_tick(uint32_t uptime_s);

void tune_mgr_window(int chain, int chip, uint32_t *checked_1m, uint32_t *errors_1m);
void tune_mgr_reset_windows(void);
uint16_t tune_mgr_hw_chip_freq(int chain, int chip);

esp_err_t tune_mgr_autotune_start(uint8_t goal);
void tune_mgr_autotune_stop(const char *why);

/* Save current config to NVS but with the confirmed tuning if a trial is pending. */
esp_err_t tune_mgr_save_config(const b30_config_t *cfg);

/* scheduled profiles: put a profile on the hardware without saving it; NVS keeps the baseline. */
void tune_mgr_overlay_apply(const tune_settings_t *t);
void tune_mgr_overlay_clear(void);
bool tune_mgr_overlay_active(void);
void tune_mgr_baseline(tune_settings_t *out);
/* standby: while paused the ramp does not touch clocks or voltage. */
void tune_mgr_set_paused(bool paused);
bool tune_mgr_paused(void);
/* resume: re-read the hardware frequencies after a fresh chip init. */
void tune_mgr_hw_forget(void);

/* true if this chip's active target frequency differs from the mode frequency. */
bool tune_mgr_chip_is_manual(int chain, int chip);
