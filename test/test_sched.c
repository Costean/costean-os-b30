/* Costean OS B30 host tests: schedules, standby rules a-h, profile windows, Block Found independence. */
#include "sched_core.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>

static int checks = 0, fails = 0;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static int64_t utc_of(int y, int mo, int d, int h, int mi, int off_h)
{
    struct tm t; memset(&t, 0, sizeof t);
    t.tm_year = y - 1900; t.tm_mon = mo - 1; t.tm_mday = d; t.tm_hour = h; t.tm_min = mi;
    return (int64_t)timegm(&t) - off_h * 3600;
}

static void win(sched_cfg_t *c, uint8_t days, int st, int en, uint8_t act)
{
    sched_window_t *w = &c->win[c->count++];
    memset(w, 0, sizeof *w);
    w->enabled = true; w->days = days; w->start_min = (uint16_t)st; w->end_min = (uint16_t)en;
    w->action = act; w->profile_index = -1;
    snprintf(w->name, sizeof w->name, "w%d", c->count - 1);
}

#define ALL 0x7f
#define TOR (-5 * 3600)
#define TOR_DST (-4 * 3600)

static sb_in_t mk(bool known, bool want, bool fault, int sd, int64_t ms)
{
    sb_in_t in = { known, want, fault, sd, ms };
    return in;
}

static void check_tz_window(const nc_tz_t *tz, int st, int en, uint8_t action,
                            int64_t now, int64_t expected)
{
    sched_cfg_t c; sched_cfg_defaults(&c); c.enabled = true;
    win(&c, ALL, st, en, action);
    sched_eval_t e;
    sched_evaluate_tz(&c, now, tz, &e);
    int64_t got = action == SCHED_ACT_STANDBY ? e.next_standby_change_utc : e.next_profile_change_utc;
    int64_t local = action == SCHED_ACT_STANDBY ? e.next_standby_change_local : e.next_profile_change_local;
    if (got != expected) printf("tz window: got %lld expected %lld\n", (long long)got, (long long)expected);
    CHECK(got == expected);
    CHECK(local == (expected ? expected + nc_tz_offset(tz, expected, NULL) : 0));
    if (expected && action == SCHED_ACT_STANDBY) {
        sched_eval_t before, after;
        sched_evaluate(&c, expected - 1, nc_tz_offset(tz, expected - 1, NULL), &before);
        sched_evaluate(&c, expected, nc_tz_offset(tz, expected, NULL), &after);
        CHECK(before.standby == e.standby && after.standby != e.standby);
    }
}

static void test_dst_end_times(void)
{
    nc_tz_t tz;
    CHECK(nc_tz_parse("EST5EDT,M3.2.0,M11.1.0", &tz));
    int night = 23 * 60, morning = 7 * 60;

    /* Spring forward 2027-03-14 02:00 EST -> 03:00 EDT: ends at 11:00 UTC. */
    check_tz_window(&tz, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 3, 13, 23, 30, -5), utc_of(2027, 3, 14, 11, 0, 0));
    check_tz_window(&tz, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 3, 14, 3, 30, -4), utc_of(2027, 3, 14, 11, 0, 0));
    check_tz_window(&tz, night, morning, SCHED_ACT_ECO,
                    utc_of(2027, 3, 13, 23, 30, -5), utc_of(2027, 3, 14, 11, 0, 0));
    /* Fall back 2027-11-07 02:00 EDT -> 01:00 EST: ends at 12:00 UTC. */
    check_tz_window(&tz, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 11, 6, 23, 30, -4), utc_of(2027, 11, 7, 12, 0, 0));
    check_tz_window(&tz, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 11, 7, 1, 30, -5), utc_of(2027, 11, 7, 12, 0, 0));
    /* Ordinary night without a DST change. */
    check_tz_window(&tz, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2026, 12, 30, 23, 30, -5), utc_of(2026, 12, 31, 12, 0, 0));

    /* End time 02:30 does not exist in spring: the window ends when clocks jump to 03:00. */
    check_tz_window(&tz, 60, 150, SCHED_ACT_STANDBY,
                    utc_of(2027, 3, 14, 1, 30, -5), utc_of(2027, 3, 14, 7, 0, 0));
    /* The whole 02:10-02:40 window is skipped; next one is the following day. */
    check_tz_window(&tz, 130, 160, SCHED_ACT_STANDBY,
                    utc_of(2027, 3, 14, 1, 30, -5), utc_of(2027, 3, 15, 2, 10, -4));

    /* Fall back: repeated end time stops on its first occurrence. */
    check_tz_window(&tz, 0, 90, SCHED_ACT_STANDBY,
                    utc_of(2027, 11, 7, 1, 0, -4), utc_of(2027, 11, 7, 1, 30, -4));
    /* Fall back into an earlier local time can end a window that starts later. */
    check_tz_window(&tz, 100, 180, SCHED_ACT_STANDBY,
                    utc_of(2027, 11, 7, 1, 50, -4), utc_of(2027, 11, 7, 6, 0, 0));

    /* Before the window starts, report the start in UTC across DST. */
    check_tz_window(&tz, 7 * 60, 8 * 60, SCHED_ACT_STANDBY,
                    utc_of(2027, 3, 13, 23, 30, -5), utc_of(2027, 3, 14, 11, 0, 0));

    /* Southern hemisphere: Sydney ends DST on 2027-04-04. */
    nc_tz_t syd;
    CHECK(nc_tz_parse("AEST-10AEDT,M10.1.0,M4.1.0/3", &syd));
    check_tz_window(&syd, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 4, 3, 23, 30, 11), utc_of(2027, 4, 4, 7, 0, 10));

    /* Fixed offset, disabled schedule and a schedule that never changes. */
    nc_tz_t india;
    CHECK(nc_tz_parse("IST-5:30", &india));
    check_tz_window(&india, night, morning, SCHED_ACT_STANDBY,
                    utc_of(2027, 1, 5, 18, 0, 0), utc_of(2027, 1, 6, 1, 30, 0));
    sched_cfg_t c; sched_cfg_defaults(&c); c.enabled = true;
    win(&c, ALL, 0, 0, SCHED_ACT_STANDBY);
    sched_eval_t e;
    int64_t now = utc_of(2027, 3, 13, 23, 30, -5);
    sched_evaluate_tz(&c, now, &tz, &e);
    CHECK(e.standby && e.next_standby_change_utc == 0);
    c.enabled = false;
    sched_evaluate_tz(&c, now, &tz, &e);
    CHECK(!e.standby && e.next_standby_change_utc == 0);
    sched_evaluate_tz(&c, 0, &tz, &e);
    CHECK(!e.clock_valid && e.next_standby_change_utc == 0);

    /* Overlapping standby windows: the end is the end of the last one. */
    sched_cfg_defaults(&c); c.enabled = true;
    win(&c, ALL, night, 3 * 60, SCHED_ACT_STANDBY);
    win(&c, ALL, 60, morning, SCHED_ACT_STANDBY);
    sched_evaluate_tz(&c, now + 17, &tz, &e);
    CHECK(e.next_standby_change_utc == utc_of(2027, 3, 14, 11, 0, 0));

    /* Compare against a brute-force UTC minute walk around both DST changes. */
    sched_window_t cases[] = {
        { .enabled = true, .days = ALL, .start_min = 60, .end_min = 120 },
        { .enabled = true, .days = 1, .start_min = 90, .end_min = 150 },
        { .enabled = true, .days = 1 << 6, .start_min = 23 * 60, .end_min = 135 },
        { .enabled = true, .days = ALL, .start_min = 180, .end_min = 120 },
    };
    int64_t starts[2] = { utc_of(2027, 3, 14, 0, 0, -5), utc_of(2027, 11, 7, 0, 0, -4) };
    for (int k = 0; k < 4; k++) {
        sched_cfg_defaults(&c); c.enabled = true;
        c.count = 1; c.win[0] = cases[k]; c.win[0].profile_index = -1;
        for (int j = 0; j < 2; j++) {
            for (int m = 0; m < 240; m += 23) {
                int64_t t0 = starts[j] + m * 60 + 11;
                sched_evaluate_tz(&c, t0, &tz, &e);
                int64_t brute = 0;
                for (int64_t t = (t0 / 60 + 1) * 60; t <= t0 + 2 * 86400; t += 60) {
                    int64_t local = t + nc_tz_offset(&tz, t, NULL);
                    int mow = sched_weekday(local) * 1440 + (int)((local % 86400) / 60);
                    if (sched_window_active(&c.win[0], mow) != e.standby) { brute = t; break; }
                }
                if (brute) CHECK(e.next_standby_change_utc == brute);
            }
        }
    }
}

int main(void)
{
    setenv("TZ", "UTC0", 1); tzset();

    /* ---- window basics, weekday, midnight crossing ---- */
    sched_cfg_t c; sched_cfg_defaults(&c);
    CHECK(!c.enabled && c.standby_fan_pct == 20);
    CHECK(sched_clamp_fan_pct(5) == 15 && sched_clamp_fan_pct(20) == 20 && sched_clamp_fan_pct(150) == 100);
    c.enabled = true;
    /* 2026-12-30 is a Wednesday */
    int64_t wed_noon = utc_of(2026, 12, 30, 12, 0, -5);
    CHECK(sched_weekday(wed_noon + TOR) == 3);

    /* night standby 23:00 -> 07:00, every day (crosses midnight) */
    win(&c, ALL, 23 * 60, 7 * 60, SCHED_ACT_STANDBY);
    sched_eval_t e;
    sched_evaluate(&c, utc_of(2026, 12, 30, 23, 30, -5), TOR, &e);
    CHECK(e.clock_valid && e.standby && e.standby_window == 0);
    sched_evaluate(&c, utc_of(2026, 12, 31, 3, 0, -5), TOR, &e);
    CHECK(e.standby);
    sched_evaluate(&c, utc_of(2026, 12, 31, 6, 59, -5), TOR, &e);
    CHECK(e.standby);
    sched_evaluate(&c, utc_of(2026, 12, 31, 7, 0, -5), TOR, &e);
    CHECK(!e.standby);
    sched_evaluate(&c, wed_noon, TOR, &e);
    CHECK(!e.standby);
    /* next change: from noon, standby starts 23:00 local */
    CHECK(e.next_standby_change_local == wed_noon + TOR + 11 * 3600);
    sched_evaluate(&c, utc_of(2026, 12, 31, 3, 0, -5), TOR, &e);
    CHECK(e.next_standby_change_local == utc_of(2026, 12, 31, 7, 0, -5) + TOR);

    /* day-of-week: window only on Saturday starting 23:00 runs into Sunday morning */
    sched_cfg_t d; sched_cfg_defaults(&d); d.enabled = true;
    win(&d, 1 << 6, 23 * 60, 7 * 60, SCHED_ACT_STANDBY);
    sched_evaluate(&d, utc_of(2027, 1, 3, 2, 0, -5), TOR, &e);   /* Sunday 02:00 */
    CHECK(e.standby);
    sched_evaluate(&d, utc_of(2027, 1, 4, 2, 0, -5), TOR, &e);   /* Monday 02:00 */
    CHECK(!e.standby);
    sched_evaluate(&d, utc_of(2027, 1, 2, 23, 30, -5), TOR, &e); /* Saturday 23:30 */
    CHECK(e.standby);

    /* disabled window never acts; schedules disabled never act */
    d.win[0].enabled = false;
    sched_evaluate(&d, utc_of(2027, 1, 2, 23, 30, -5), TOR, &e);
    CHECK(!e.standby);
    c.enabled = false;
    sched_evaluate(&c, utc_of(2026, 12, 31, 3, 0, -5), TOR, &e);
    CHECK(e.clock_valid && !e.standby);
    c.enabled = true;

    /* ---- no clock ---- */
    sched_evaluate(&c, 0, TOR, &e);
    CHECK(!e.clock_valid && !e.standby);
    sched_evaluate(&c, 1600000000, TOR, &e);
    CHECK(!e.clock_valid);

    /* ---- DST: same UTC 04:30 is 23:30 EST in January (standby) but 00:30 EDT... check both sides ---- */
    /* March 2027: DST starts Sunday March 14 2027 02:00 local. */
    sched_cfg_t z; sched_cfg_defaults(&z); z.enabled = true;
    win(&z, ALL, 0, 60, SCHED_ACT_ECO);   /* 00:00-01:00 local profile window */
    /* Jan 10 2027 05:30 UTC = 00:30 EST -> inside */
    sched_evaluate(&z, utc_of(2027, 1, 10, 5, 30, 0), TOR, &e);
    CHECK(e.profile_window == 0 && e.profile_action == SCHED_ACT_ECO);
    /* July 10 2027 05:30 UTC = 01:30 EDT -> outside; 04:30 UTC = 00:30 EDT -> inside */
    sched_evaluate(&z, utc_of(2027, 7, 10, 5, 30, 0), TOR_DST, &e);
    CHECK(e.profile_window == -1);
    sched_evaluate(&z, utc_of(2027, 7, 10, 4, 30, 0), TOR_DST, &e);
    CHECK(e.profile_window == 0);
    /* if DST were ignored in July, 05:30 UTC would be 00:30 and wrongly inside */
    sched_evaluate(&z, utc_of(2027, 7, 10, 5, 30, 0), TOR, &e);
    CHECK(e.profile_window == 0);

    /* ---- overlap: standby wins over profile ---- */
    sched_cfg_t o; sched_cfg_defaults(&o); o.enabled = true;
    win(&o, ALL, 1 * 60, 5 * 60, SCHED_ACT_TURBO);
    win(&o, ALL, 2 * 60, 4 * 60, SCHED_ACT_STANDBY);
    win(&o, ALL, 1 * 60, 5 * 60, SCHED_ACT_ECO);
    sched_evaluate(&o, utc_of(2026, 12, 30, 3, 0, -5), TOR, &e);
    CHECK(e.standby && e.standby_window == 1 && e.profile_window == -1);
    sched_evaluate(&o, utc_of(2026, 12, 30, 1, 30, -5), TOR, &e);
    CHECK(!e.standby && e.profile_window == 2 && e.profile_action == SCHED_ACT_ECO); /* eco beats turbo */
    sched_evaluate(&o, utc_of(2026, 12, 30, 4, 30, -5), TOR, &e);
    CHECK(!e.standby && e.profile_action == SCHED_ACT_ECO);

    /* validation */
    sched_window_t v; memset(&v, 0, sizeof v); v.enabled = true; v.days = 0; v.action = SCHED_ACT_ECO;
    CHECK(sched_validate_window(&v, NULL) != NULL);
    v.days = ALL; v.start_min = 1440;
    CHECK(sched_validate_window(&v, NULL) != NULL);
    v.start_min = 0; v.action = SCHED_ACT_SAVED; v.profile_index = 2;
    bool used[5] = { true, false, false, false, false };
    CHECK(sched_validate_window(&v, used) != NULL);
    used[2] = true;
    CHECK(sched_validate_window(&v, used) == NULL);

    /* ---- standby state machine ---- */
    sb_state_t s;
    /* normal boot, window active -> shutdown */
    sb_boot(&s, false, false, 0);
    CHECK(s.mode == SB_RUN && !sb_holds_boards(&s));
    sb_in_t in = mk(true, true, false, SB_SD_NONE, 1000);
    CHECK(sb_step(&s, &in) == SB_ACT_SHUTDOWN && s.mode == SB_STANDBY && s.marker);
    in.sd_phase = SB_SD_SAFE;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE);
    in.want_standby = false;
    in.sd_phase = SB_SD_BUSY;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE);          /* finish cooling first */
    in.sd_phase = SB_SD_SAFE;
    CHECK(sb_step(&s, &in) == SB_ACT_RESUME && s.mode == SB_RUN && !s.marker);

    /* rule a: marker at boot -> held, boards never powered */
    sb_boot(&s, true, false, 0);
    CHECK(s.mode == SB_HOLD && sb_holds_boards(&s));
    in = mk(false, false, false, SB_SD_NONE, 5000);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_HOLD);   /* f: no clock, stay held */
    in = mk(true, true, false, SB_SD_NONE, 6000);
    CHECK(sb_step(&s, &in) == SB_ACT_SHUTDOWN && s.mode == SB_STANDBY && s.marker);
    /* rule a: window ended while off -> release like normal boot */
    sb_boot(&s, true, false, 0);
    in = mk(true, false, false, SB_SD_NONE, 6000);
    CHECK(sb_step(&s, &in) == SB_ACT_RELEASE && s.mode == SB_RUN && !s.marker);
    /* rule f: hold max 30 min then start normally */
    sb_boot(&s, true, false, 0);
    in = mk(false, false, false, SB_SD_NONE, SCHED_HOLD_MAX_MS - 1);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_HOLD);
    in.now_ms = SCHED_HOLD_MAX_MS;
    CHECK(sb_step(&s, &in) == SB_ACT_RELEASE && s.mode == SB_RUN && s.hold_timed_out && !s.marker);
    /* boot without marker mines normally even without clock */
    sb_boot(&s, false, false, 0);
    in = mk(false, false, false, SB_SD_NONE, 10);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_RUN);

    /* rule b: manual shutdown never undone by schedule */
    sb_boot(&s, false, false, 0);
    sb_manual_shutdown(&s);
    CHECK(s.mode == SB_MANUAL_OFF && !s.marker);
    in = mk(true, false, false, SB_SD_SAFE, 1000);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_MANUAL_OFF);
    in.want_standby = true;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_MANUAL_OFF);
    in.want_standby = false;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_MANUAL_OFF);
    /* manual shutdown during scheduled standby takes ownership */
    sb_boot(&s, false, false, 0);
    in = mk(true, true, false, SB_SD_NONE, 0);
    sb_step(&s, &in);
    sb_manual_shutdown(&s);
    in.want_standby = false; in.sd_phase = SB_SD_SAFE;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_MANUAL_OFF);

    /* rule c: resume inside a standby window overrides until it ends */
    sb_boot(&s, false, false, 0);
    in = mk(true, true, false, SB_SD_NONE, 0);
    sb_step(&s, &in);
    CHECK(s.mode == SB_STANDBY);
    CHECK(sb_manual_resume(&s, true) == true && s.mode == SB_OVERRIDE);
    in.sd_phase = SB_SD_NONE;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_OVERRIDE);
    in.want_standby = false;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_RUN && !s.marker);
    in.want_standby = true;
    CHECK(sb_step(&s, &in) == SB_ACT_SHUTDOWN);   /* next window applies again */
    /* rule c across a restart: one-shot flag read at boot, then mines; flag is one boot only */
    sb_boot(&s, true, true, 0);
    CHECK(s.mode == SB_RUN && !sb_holds_boards(&s));
    in = mk(true, true, false, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_OVERRIDE);
    sb_boot(&s, true, false, 0);   /* later reboot inside the same window: rule a */
    CHECK(s.mode == SB_HOLD);

    /* rule d: fault always wins */
    sb_boot(&s, false, false, 0);
    in = mk(true, true, true, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_RUN);
    sb_boot(&s, true, false, 0);
    in = mk(true, false, true, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_HOLD);
    in = mk(false, false, true, SB_SD_NONE, SCHED_HOLD_MAX_MS + 1);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_HOLD);
    sb_boot(&s, false, false, 0);
    in = mk(true, true, false, SB_SD_NONE, 0);
    sb_step(&s, &in);
    in.want_standby = false; in.fault = true; in.sd_phase = SB_SD_SAFE;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_STANDBY);
    in.fault = false; in.sd_phase = SB_SD_FAILED;
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_STANDBY);

    /* rule e: standby from pool-down/paused is the same path (no pool input exists) and end resumes normally */
    sb_boot(&s, false, false, 0);
    in = mk(true, true, false, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_SHUTDOWN);

    /* rule f: no clock while running -> no decision */
    sb_boot(&s, false, false, 0);
    in = mk(false, true, false, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_NONE && s.mode == SB_RUN);

    /* rule h: schedules off during standby ends it */
    sb_boot(&s, false, false, 0);
    in = mk(true, true, false, SB_SD_NONE, 0);
    sb_step(&s, &in);
    in.sd_phase = SB_SD_SAFE;
    in.want_standby = false;   /* schedules off => no window acts */
    CHECK(sb_step(&s, &in) == SB_ACT_RESUME && s.mode == SB_RUN);
    sb_boot(&s, true, false, 0);
    in = mk(true, false, false, SB_SD_NONE, 0);
    CHECK(sb_step(&s, &in) == SB_ACT_RELEASE);

    /* ---- profile windows ---- */
    sp_state_t p; sp_init(&p);
    sp_in_t pi; memset(&pi, 0, sizeof pi);
    pi.sched_loaded = true; pi.clock_valid = true; pi.sched_enabled = true; pi.profile_available = true;
    pi.sched_profile = SCHED_ACT_STANDBY; pi.sched_window = -1; pi.sched_index = -1; pi.sched_gen = 1;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE && !p.apply_profile);
    pi.sched_profile = SCHED_ACT_ECO; pi.sched_window = 0;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_SCHEDULED && p.apply_profile && p.active_window == 0);
    /* manual change holds until window ends */
    sp_note_manual_change(&p);
    sp_step(&p, &pi);
    CHECK(p.mode == SP_OVERRIDE && !p.apply_profile);
    pi.sched_profile = SCHED_ACT_STANDBY; pi.sched_window = -1;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE && !p.override_active);
    /* overheat step-down holds for the window */
    pi.sched_profile = SCHED_ACT_TURBO; pi.sched_window = 1;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_SCHEDULED);
    CHECK(sp_note_thermal_stepdown(&p));
    sp_step(&p, &pi);
    CHECK(p.mode == SP_THERMAL_HOLD && !p.apply_profile);
    pi.sched_profile = SCHED_ACT_STANDBY; pi.sched_window = -1;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE && !p.thermal_hold);
    /* step-down outside a window is not held */
    CHECK(!sp_note_thermal_stepdown(&p));
    /* standby wins over profile */
    pi.sched_profile = SCHED_ACT_ECO; pi.sched_window = 0; pi.standby_active = true;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_STANDBY && !p.apply_profile);
    pi.standby_active = false;
    /* no clock: baseline */
    pi.clock_valid = false;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE && !p.apply_profile);
    pi.clock_valid = true;
    /* schedules off: baseline */
    pi.sched_enabled = false;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE);
    pi.sched_enabled = true;
    /* unavailable profile (custom not saved): baseline */
    pi.profile_available = false;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_BASELINE);
    pi.profile_available = true;
    /* saving the schedule clears a manual override */
    sp_step(&p, &pi);
    sp_note_manual_change(&p);
    sp_step(&p, &pi);
    CHECK(p.mode == SP_OVERRIDE);
    pi.sched_gen = 2;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_SCHEDULED && p.apply_profile);
    /* saved profile index change counts as a new window profile */
    pi.sched_profile = SCHED_ACT_SAVED; pi.sched_index = 1;
    sp_step(&p, &pi);
    sp_note_manual_change(&p);
    pi.sched_index = 2;
    sp_step(&p, &pi);
    CHECK(p.mode == SP_SCHEDULED);

    /* ---- Block Found independence (LCD priority) ---- */
    CHECK(sched_lcd_pick(false, false, false) == LCD_SHOW_STATUS);
    CHECK(sched_lcd_pick(false, false, true) == LCD_SHOW_STANDBY);
    CHECK(sched_lcd_pick(true, false, true) == LCD_SHOW_BLOCK);    /* block over standby */
    CHECK(sched_lcd_pick(true, false, false) == LCD_SHOW_BLOCK);
    CHECK(sched_lcd_pick(false, false, true) == LCD_SHOW_STANDBY);  /* dismissed -> back to standby */
    CHECK(sched_lcd_pick(true, true, true) == LCD_SHOW_STATUS);     /* fault keeps its own screen */
    /* standby transitions never touch block state: the picker is pure and takes block_due as input only */
    {
        sb_state_t b; sb_boot(&b, false, false, 0);
        sb_in_t bi = mk(true, true, false, SB_SD_NONE, 0);
        bool pending = true;
        sb_step(&b, &bi);
        CHECK(pending && sched_lcd_pick(pending, false, true) == LCD_SHOW_BLOCK);
        bi.want_standby = false; bi.sd_phase = SB_SD_SAFE;
        sb_step(&b, &bi);
        CHECK(pending && b.mode == SB_RUN);
        /* dismiss does not change standby */
        sb_boot(&b, false, false, 0);
        bi = mk(true, true, false, SB_SD_NONE, 0);
        sb_step(&b, &bi);
        pending = false;   /* dismissed */
        CHECK(b.mode == SB_STANDBY && sched_lcd_pick(pending, false, true) == LCD_SHOW_STANDBY);
    }

    test_dst_end_times();

    printf("schedule and standby: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
