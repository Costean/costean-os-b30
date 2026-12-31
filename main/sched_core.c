/* Costean OS B30: schedules and standby decision logic. Pure C. See sched_core.h. */
#include "sched_core.h"
#include <string.h>
#include <stdio.h>

void sched_cfg_defaults(sched_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->enabled = false;
    c->standby_fan_pct = SCHED_FAN_DEFAULT;
}

uint8_t sched_clamp_fan_pct(int pct)
{
    if (pct < SCHED_FAN_FLOOR) return SCHED_FAN_FLOOR;
    if (pct > 100) return 100;
    return (uint8_t)pct;
}

const char *sched_action_key(uint8_t a)
{
    switch (a) {
    case SCHED_ACT_STANDBY: return "standby";
    case SCHED_ACT_ECO: return "eco";
    case SCHED_ACT_NORMAL: return "normal";
    case SCHED_ACT_TURBO: return "turbo";
    case SCHED_ACT_CUSTOM: return "custom";
    case SCHED_ACT_SAVED: return "saved";
    default: return "unknown";
    }
}

int sched_action_from_key(const char *s)
{
    if (!s) return -1;
    if (!strcmp(s, "standby")) return SCHED_ACT_STANDBY;
    if (!strcmp(s, "eco")) return SCHED_ACT_ECO;
    if (!strcmp(s, "normal")) return SCHED_ACT_NORMAL;
    if (!strcmp(s, "turbo")) return SCHED_ACT_TURBO;
    if (!strcmp(s, "custom")) return SCHED_ACT_CUSTOM;
    if (!strcmp(s, "saved")) return SCHED_ACT_SAVED;
    return -1;
}

int sched_profile_rank(uint8_t a)
{
    switch (a) {
    case SCHED_ACT_ECO: return 1;
    case SCHED_ACT_NORMAL: return 2;
    case SCHED_ACT_CUSTOM: return 3;
    case SCHED_ACT_TURBO: return 4;
    case SCHED_ACT_SAVED: return 5;   /* user values can be anything: never wins against built-ins */
    default: return 99;
    }
}

const char *sched_validate_window(const sched_window_t *w, const bool *saved_used)
{
    if (w->start_min > 1439) return "start must be 00:00-23:59";
    if (w->end_min > 1439) return "end must be 00:00-23:59";
    if ((w->days & 0x7f) == 0) return "pick at least one day";
    if (w->action > SCHED_ACT_SAVED) return "unknown action";
    if (w->action == SCHED_ACT_SAVED) {
        if (w->profile_index < 0 || w->profile_index >= 5) return "saved profile index must be 0-4";
        if (saved_used && !saved_used[w->profile_index]) return "that saved profile is empty";
    }
    return NULL;
}

static int64_t floor_div(int64_t a, int64_t b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

int sched_weekday(int64_t local_s)
{
    int64_t days = floor_div(local_s, 86400);
    return (int)(days >= -4 ? (days + 4) % 7 : (days + 5) % 7 + 6);
}

bool sched_window_active(const sched_window_t *w, int mow)
{
    if (!w->enabled || w->start_min > 1439 || w->end_min > 1439) return false;
    const int week = 7 * 1440;
    int len = (int)w->end_min - (int)w->start_min;
    if (len <= 0) len += 1440;
    for (int day = 0; day < 7; day++) {
        if (!(w->days & (1 << day))) continue;
        int s = day * 1440 + w->start_min;
        int off = ((mow - s) % week + week) % week;
        if (off < len) return true;
    }
    return false;
}

static void at_minute(const sched_cfg_t *c, int mow, bool *sb, int *sbw, int *pw, uint8_t *pa, int8_t *pi)
{
    *sb = false; *sbw = -1; *pw = -1; *pa = SCHED_ACT_STANDBY; *pi = -1;
    for (int i = 0; i < c->count && i < SCHED_MAX_WINDOWS; i++) {
        const sched_window_t *w = &c->win[i];
        if (!sched_window_active(w, mow)) continue;
        if (w->action == SCHED_ACT_STANDBY) {
            if (!*sb) { *sb = true; *sbw = i; }   /* g: standby wins, first one names the window */
            continue;
        }
        if (*pw < 0 || sched_profile_rank(w->action) < sched_profile_rank(*pa)) {
            *pw = i; *pa = w->action; *pi = w->action == SCHED_ACT_SAVED ? w->profile_index : -1;
        }
    }
}

static void evaluate_at(const sched_cfg_t *c, int64_t utc, int32_t tz_offset_s, sched_eval_t *out, bool future)
{
    memset(out, 0, sizeof(*out));
    out->standby_window = -1;
    out->profile_window = -1;
    out->profile_index = -1;
    if (utc < SCHED_CLOCK_VALID_EPOCH) return;
    out->clock_valid = true;
    int64_t local = utc + tz_offset_s;
    out->local_now = local;
    if (!c->enabled) return;
    int64_t day = floor_div(local, 86400);
    int mow = sched_weekday(local) * 1440 + (int)((local - day * 86400) / 60);
    int sbw, pw; bool sb; uint8_t pa; int8_t pi;
    at_minute(c, mow, &sb, &sbw, &pw, &pa, &pi);
    out->standby = sb;
    out->standby_window = sbw;
    if (!sb) {   /* g: while standby is active no profile window applies */
        out->profile_window = pw;
        out->profile_action = pa;
        out->profile_index = pi;
    }
    if (!future) return;
    for (int dm = 1; dm <= 8 * 1440; dm++) {
        int sbw2, pw2; bool sb2; uint8_t pa2; int8_t pi2;
        at_minute(c, (mow + dm) % (7 * 1440), &sb2, &sbw2, &pw2, &pa2, &pi2);
        if (sb2) pw2 = -1;
        int64_t t = (local / 60 + dm) * 60;
        if (!out->next_standby_change_local && sb2 != sb) out->next_standby_change_local = t;
        if (!out->next_profile_change_local && (pw2 < 0 ? -1 : pw2) != out->profile_window)
            out->next_profile_change_local = t;
        if (out->next_standby_change_local && out->next_profile_change_local) break;
    }
}

void sched_evaluate(const sched_cfg_t *c, int64_t utc, int32_t tz_offset_s, sched_eval_t *out)
{
    evaluate_at(c, utc, tz_offset_s, out, true);
}

static int minute_of_week(int64_t local)
{
    int64_t day = floor_div(local, 86400);
    return sched_weekday(local) * 1440 + (int)((local - day * 86400) / 60);
}

/* Seconds from local until the next start or end of any enabled window. */
static int64_t to_next_boundary(const sched_cfg_t *c, int64_t local)
{
    const int week = 7 * 1440;
    int mow = minute_of_week(local);
    int64_t into = local - floor_div(local, 60) * 60;
    int best = week;
    for (int i = 0; i < c->count && i < SCHED_MAX_WINDOWS; i++) {
        const sched_window_t *w = &c->win[i];
        if (!w->enabled || w->start_min > 1439 || w->end_min > 1439) continue;
        for (int day = 0; day < 7; day++) {
            if (!(w->days & (1 << day))) continue;
            int b[2] = { day * 1440 + w->start_min,
                         ((day + (w->end_min <= w->start_min ? 1 : 0)) * 1440 + w->end_min) % week };
            for (int k = 0; k < 2; k++) {
                int d = ((b[k] - mow) % week + week) % week;
                if (d == 0) d = week;
                if (d < best) best = d;
            }
        }
    }
    return (int64_t)best * 60 - into;
}

void sched_evaluate_tz(const sched_cfg_t *c, int64_t utc, const nc_tz_t *tz, sched_eval_t *out)
{
    evaluate_at(c, utc, nc_tz_offset(tz, utc, NULL), out, false);
    if (!out->clock_valid || !c->enabled) return;
    const int64_t limit = utc + 8LL * 86400;
    int64_t t = utc;
    while (t < limit) {
        int32_t off = nc_tz_offset(tz, t, NULL);
        int64_t next = t + to_next_boundary(c, t + off);
        int64_t dst = nc_tz_next_change(tz, t);
        if (dst && dst < next) next = dst;
        if (next > limit) break;
        t = next;
        int64_t local = t + nc_tz_offset(tz, t, NULL);
        int sbw, pw; bool sb; uint8_t pa; int8_t pi;
        at_minute(c, minute_of_week(local), &sb, &sbw, &pw, &pa, &pi);
        if (sb) pw = -1;
        if (!out->next_standby_change_utc && sb != out->standby) {
            out->next_standby_change_utc = t;
            out->next_standby_change_local = local;
        }
        if (!out->next_profile_change_utc && pw != out->profile_window) {
            out->next_profile_change_utc = t;
            out->next_profile_change_local = local;
        }
        if (out->next_standby_change_utc && out->next_profile_change_utc) break;
    }
}

/* ---------------- standby ---------------- */

void sb_boot(sb_state_t *s, bool marker, bool manual_start, int64_t now_ms)
{
    memset(s, 0, sizeof(*s));
    s->marker = marker;
    s->hold_since_ms = now_ms;
    if (manual_start) { s->mode = SB_RUN; s->override_pending = true; }
    else s->mode = marker ? SB_HOLD : SB_RUN;
}

bool sb_holds_boards(const sb_state_t *s) { return s->mode == SB_HOLD; }

bool sb_is_off(const sb_state_t *s) { return s->mode == SB_HOLD || s->mode == SB_STANDBY; }

void sb_manual_shutdown(sb_state_t *s)
{
    s->mode = SB_MANUAL_OFF;
    s->marker = false;
    s->override_pending = false;
}

bool sb_manual_resume(sb_state_t *s, bool in_standby_window)
{
    bool ovr = in_standby_window || s->mode == SB_HOLD || s->override_pending;
    s->mode = ovr ? SB_OVERRIDE : SB_RUN;
    s->marker = ovr;          /* a reboot now inside the window boots held again (rule a) */
    s->override_pending = false;
    return ovr;
}

sb_act_t sb_step(sb_state_t *s, const sb_in_t *in)
{
    switch (s->mode) {
    case SB_HOLD:
        if (in->fault) return SB_ACT_NONE;                         /* d */
        if (!in->sched_known) {                                    /* f */
            if (in->now_ms - s->hold_since_ms < SCHED_HOLD_MAX_MS) return SB_ACT_NONE;
            s->mode = SB_RUN; s->marker = false; s->hold_timed_out = true;
            return SB_ACT_RELEASE;
        }
        if (s->override_pending) {
            s->override_pending = false;
            if (in->want_standby) { s->mode = SB_OVERRIDE; s->marker = true; return SB_ACT_RELEASE; }
        }
        if (in->want_standby) { s->mode = SB_STANDBY; s->marker = true; return SB_ACT_SHUTDOWN; }
        s->mode = SB_RUN; s->marker = false;
        return SB_ACT_RELEASE;
    case SB_RUN:
        if (!in->sched_known) return SB_ACT_NONE;                  /* f */
        if (s->override_pending) {                                 /* c */
            s->override_pending = false;
            if (in->want_standby) { s->mode = SB_OVERRIDE; s->marker = true; return SB_ACT_NONE; }
        }
        if (s->marker && !in->want_standby) s->marker = false;
        if (!in->want_standby || in->fault) return SB_ACT_NONE;    /* d */
        if (in->sd_phase != SB_SD_NONE) return SB_ACT_NONE;        /* another shutdown is under way */
        s->mode = SB_STANDBY; s->marker = true;
        return SB_ACT_SHUTDOWN;
    case SB_OVERRIDE:
        if (in->sched_known && !in->want_standby) { s->mode = SB_RUN; s->marker = false; }
        return SB_ACT_NONE;
    case SB_STANDBY:
        if (!in->sched_known || in->want_standby) return SB_ACT_NONE;
        if (in->fault || in->sd_phase == SB_SD_FAILED) return SB_ACT_NONE;   /* d */
        if (in->sd_phase != SB_SD_SAFE) return SB_ACT_NONE;        /* finish ramping / cooling first */
        s->mode = SB_RUN; s->marker = false;
        return SB_ACT_RESUME;
    case SB_MANUAL_OFF:
    default:
        return SB_ACT_NONE;                                        /* b */
    }
}

const char *sb_mode_key(sb_mode_t m)
{
    switch (m) {
    case SB_HOLD: return "hold";
    case SB_STANDBY: return "standby";
    case SB_OVERRIDE: return "override";
    case SB_MANUAL_OFF: return "manual_off";
    default: return "run";
    }
}

/* ---------------- profiles ---------------- */

void sp_init(sp_state_t *s)
{
    memset(s, 0, sizeof(*s));
    s->override_window = -1;
    s->active_window = -1;
    s->scheduled_index = -1;
    s->override_index = -1;
}

static void clear_holds(sp_state_t *s)
{
    s->override_active = false;
    s->thermal_hold = false;
    s->override_window = -1;
    s->override_profile = SCHED_ACT_STANDBY;
    s->override_index = -1;
}

void sp_step(sp_state_t *s, const sp_in_t *in)
{
    if (in->sched_gen != s->last_sched_gen) {
        clear_holds(s);
        s->last_sched_gen = in->sched_gen;
    }
    bool want = in->sched_loaded && in->clock_valid && in->sched_enabled && !in->standby_active
             && in->sched_profile >= SCHED_ACT_ECO && in->sched_profile <= SCHED_ACT_SAVED
             && in->profile_available;
    if (!want || in->sched_window != s->override_window || in->sched_profile != s->override_profile
        || in->sched_index != s->override_index) {
        clear_holds(s);
    }
    s->scheduled_profile = want ? in->sched_profile : SCHED_ACT_STANDBY;
    s->scheduled_index = want ? in->sched_index : -1;
    s->active_window = want ? in->sched_window : -1;
    s->apply_profile = false;

    if (in->standby_active) { s->mode = SP_STANDBY; return; }
    if (want) {
        if (s->override_active) { s->mode = SP_OVERRIDE; return; }
        if (s->thermal_hold) { s->mode = SP_THERMAL_HOLD; return; }
        s->mode = SP_SCHEDULED;
        s->apply_profile = true;
        return;
    }
    s->mode = SP_BASELINE;
}

void sp_note_manual_change(sp_state_t *s)
{
    if (s->scheduled_profile != SCHED_ACT_STANDBY && s->active_window >= 0) {
        s->override_active = true;
        s->thermal_hold = false;
        s->override_window = s->active_window;
        s->override_profile = s->scheduled_profile;
        s->override_index = s->scheduled_index;
    }
}

bool sp_note_thermal_stepdown(sp_state_t *s)
{
    if ((s->mode == SP_SCHEDULED || s->mode == SP_THERMAL_HOLD)
        && s->scheduled_profile != SCHED_ACT_STANDBY && s->active_window >= 0) {
        s->thermal_hold = true;
        s->override_window = s->active_window;
        s->override_profile = s->scheduled_profile;
        s->override_index = s->scheduled_index;
        s->mode = SP_THERMAL_HOLD;
        return true;
    }
    return false;
}

const char *sp_mode_key(sp_mode_t m)
{
    switch (m) {
    case SP_SCHEDULED: return "scheduled";
    case SP_OVERRIDE: return "override";
    case SP_STANDBY: return "standby";
    case SP_THERMAL_HOLD: return "thermal_hold";
    default: return "baseline";
    }
}

lcd_pick_t sched_lcd_pick(bool block_due, bool fault, bool standby_screen)
{
    if (block_due && !fault) return LCD_SHOW_BLOCK;
    if (standby_screen && !fault) return LCD_SHOW_STANDBY;
    return LCD_SHOW_STATUS;
}
