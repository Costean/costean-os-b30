/* Costean OS B30: Touch UI gesture engine & SC7A20 rotation hysteresis. */
#include "touch_ui_core.h"
#include <stdlib.h>
#include <string.h>

void touch_ui_init(touch_ui_state_t *st, uint32_t now_ms)
{
    if (!st) return;
    memset(st, 0, sizeof(*st));
    st->page = LCD_PAGE_OVERVIEW;
    st->last_activity_ms = now_ms;
}

void touch_ui_reset_block(touch_ui_state_t *st)
{
    if (!st) return;
    st->block_details = false;
    st->block_hold_pct = 0;
    st->hold_fired = false;
}

void touch_ui_map_coords(int16_t raw_x, int16_t raw_y, uint16_t rot_deg, int16_t *out_x, int16_t *out_y)
{
    if (raw_x < 0) raw_x = 0;
    if (raw_x >= LCD_UI_W) raw_x = LCD_UI_W - 1;
    if (raw_y < 0) raw_y = 0;
    if (raw_y >= LCD_UI_H) raw_y = LCD_UI_H - 1;
    int16_t x = raw_x, y = raw_y;
    switch (rot_deg) {
        case 0:
            x = raw_x;
            y = raw_y;
            break;
        case 90:
            x = (int16_t)(LCD_UI_H - 1 - raw_y);
            y = raw_x;
            break;
        case 180:
            x = (int16_t)(LCD_UI_W - 1 - raw_x);
            y = (int16_t)(LCD_UI_H - 1 - raw_y);
            break;
        case 270:
        default:
            /* Stock B30 orientation: swap_xy=true, mirror_y=true */
            x = raw_y;
            y = (int16_t)(LCD_UI_W - 1 - raw_x);
            break;
    }
    if (out_x) *out_x = x;
    if (out_y) *out_y = y;
}

static int iabs16(int v) { return v < 0 ? -v : v; }

touch_action_t touch_ui_process(touch_ui_state_t *st, bool pressed, int16_t x, int16_t y,
                                uint32_t now_ms, bool block_active, bool setup_active,
                                bool standby_active)
{
    if (!st) return TOUCH_ACT_NONE;

    if (pressed) {
        st->last_activity_ms = now_ms;

        /* First touch while dimmed: wake screen and consume the touch until release. */
        if (st->dimmed) {
            st->dimmed = false;
            st->touching = true;
            st->hold_fired = true; /* suppress gesture on this wake press */
            st->start_x = st->last_x = x;
            st->start_y = st->last_y = y;
            st->down_ms = now_ms;
            return TOUCH_ACT_WOKE;
        }

        if (!st->touching) {
            st->touching = true;
            st->hold_fired = false;
            st->start_x = st->last_x = x;
            st->start_y = st->last_y = y;
            st->down_ms = now_ms;
            st->block_hold_pct = 0;
            return TOUCH_ACT_NONE;
        }

        st->last_x = x;
        st->last_y = y;

        /* Block Found 2-second hold-to-dismiss with progress ring */
        if (block_active && !st->hold_fired) {
            int dx = iabs16(x - st->start_x);
            int dy = iabs16(y - st->start_y);
            if (dx <= TOUCH_HOLD_MAX_MOVE && dy <= TOUCH_HOLD_MAX_MOVE) {
                uint32_t held = now_ms - st->down_ms;
                if (held >= TOUCH_BLOCK_HOLD_MS) {
                    st->block_hold_pct = 100;
                    st->hold_fired = true;
                    return TOUCH_ACT_BLOCK_DISMISS;
                }
                uint8_t pct = (uint8_t)((held * 100U) / TOUCH_BLOCK_HOLD_MS);
                if (pct != st->block_hold_pct) {
                    st->block_hold_pct = pct;
                    return TOUCH_ACT_HOLD_UPDATE;
                }
            } else if (st->block_hold_pct != 0) {
                st->block_hold_pct = 0;
                return TOUCH_ACT_HOLD_UPDATE;
            }
        }
        return TOUCH_ACT_NONE;
    }

    /* Finger released */
    if (!st->touching) return TOUCH_ACT_NONE;
    st->touching = false;

    uint32_t dur = now_ms - st->down_ms;
    int dx = (int)st->last_x - (int)st->start_x;
    int dy = (int)st->last_y - (int)st->start_y;
    int adx = iabs16(dx);
    int ady = iabs16(dy);

    bool had_hold_ring = (st->block_hold_pct > 0);
    st->block_hold_pct = 0;

    if (st->hold_fired) {
        st->hold_fired = false;
        return TOUCH_ACT_NONE;
    }

    /* Setup and standby screens: never hijack or break them. */
    if (setup_active || standby_active) {
        return TOUCH_ACT_NONE;
    }

    /* Block Found screen: short tap toggles details; partial hold cancels cleanly. */
    if (block_active) {
        if (dur <= TOUCH_TAP_MAX_MS && adx <= TOUCH_TAP_MAX_MOVE_PX && ady <= TOUCH_TAP_MAX_MOVE_PX) {
            st->block_details = !st->block_details;
            return TOUCH_ACT_BLOCK_DETAILS;
        }
        return had_hold_ring ? TOUCH_ACT_HOLD_UPDATE : TOUCH_ACT_NONE;
    }

    /* Status bar open: swipe up or tap below bar closes it; tap lights button toggles RGB */
    if (st->status_bar_open) {
        if (dy <= -TOUCH_SWIPE_THRESH_PX && ady * 10 >= adx * 12) {
            st->status_bar_open = false;
            return TOUCH_ACT_STATUS_BAR;
        }
        if (dur <= TOUCH_TAP_MAX_MS && adx <= TOUCH_TAP_MAX_MOVE_PX && ady <= TOUCH_TAP_MAX_MOVE_PX) {
            if (st->last_x >= TOUCH_LIGHT_BTN_X0 && st->last_x <= TOUCH_LIGHT_BTN_X1 &&
                st->last_y >= TOUCH_LIGHT_BTN_Y0 && st->last_y <= TOUCH_LIGHT_BTN_Y1) {
                return TOUCH_ACT_TOGGLE_LIGHTS;
            }
            if (st->last_y > TOUCH_SBAR_HEIGHT) {
                st->status_bar_open = false;
                return TOUCH_ACT_STATUS_BAR;
            }
        }
        return TOUCH_ACT_NONE;
    }

    /* Swipe down opens the status bar */
    if (dy >= TOUCH_SWIPE_THRESH_PX && ady * 10 >= adx * 12) {
        st->status_bar_open = true;
        return TOUCH_ACT_STATUS_BAR;
    }

    /* Swipe left / right cycles pages */
    if (adx >= TOUCH_SWIPE_THRESH_PX && adx * 10 >= ady * 12) {
        if (dx < 0) {
            st->page = (lcd_page_t)((st->page + 1) % LCD_PAGE_COUNT);
        } else {
            st->page = (lcd_page_t)((st->page + LCD_PAGE_COUNT - 1) % LCD_PAGE_COUNT);
        }
        return TOUCH_ACT_PAGE_CHANGED;
    }

    return TOUCH_ACT_NONE;
}

bool touch_ui_tick(touch_ui_state_t *st, uint32_t now_ms, uint16_t dim_timeout_s,
                   bool block_active, bool setup_active, bool standby_active)
{
    if (!st) return false;
    if (dim_timeout_s == 0 || block_active || setup_active || standby_active) {
        if (st->dimmed && (block_active || setup_active)) {
            st->dimmed = false;
            return true;
        }
        return false;
    }
    if (!st->dimmed && !st->touching) {
        uint32_t idle_ms = now_ms - st->last_activity_ms;
        if (idle_ms >= (uint32_t)dim_timeout_s * 1000U) {
            st->dimmed = true;
            st->status_bar_open = false;
            return true;
        }
    }
    return false;
}

/* ---------------- SC7A20 Auto-Rotate with Hysteresis ---------------- */
#define ROT_ENTER_MG    650
#define ROT_CROSS_MAX   420
#define ROT_FLAT_Z_MAX  780
#define ROT_DEBOUNCE    3

void accel_rot_init(accel_rot_state_t *ar, uint16_t initial_deg)
{
    if (!ar) return;
    if (initial_deg != 0 && initial_deg != 90 && initial_deg != 180 && initial_deg != 270) {
        initial_deg = 270;
    }
    ar->current_deg = initial_deg;
    ar->candidate_deg = initial_deg;
    ar->candidate_cnt = 0;
}

bool accel_rot_update(accel_rot_state_t *ar, int16_t ax_mg, int16_t ay_mg, int16_t az_mg)
{
    if (!ar) return false;
    int ax = iabs16(ax_mg);
    int ay = iabs16(ay_mg);
    int az = iabs16(az_mg);

    /* Ignore when lying nearly flat (gravity mostly along Z) */
    if (az > ROT_FLAT_Z_MAX) {
        ar->candidate_cnt = 0;
        return false;
    }

    uint16_t detected = ar->current_deg;
    if (ax >= ROT_ENTER_MG && ay <= ROT_CROSS_MAX) {
        detected = (ax_mg > 0) ? 270 : 90;
    } else if (ay >= ROT_ENTER_MG && ax <= ROT_CROSS_MAX) {
        detected = (ay_mg > 0) ? 0 : 180;
    } else {
        /* Inside hysteresis dead-band: keep current orientation */
        ar->candidate_cnt = 0;
        return false;
    }

    if (detected == ar->current_deg) {
        ar->candidate_deg = detected;
        ar->candidate_cnt = 0;
        return false;
    }

    if (detected == ar->candidate_deg) {
        if (ar->candidate_cnt < 255) ar->candidate_cnt++;
    } else {
        ar->candidate_deg = detected;
        ar->candidate_cnt = 1;
    }

    if (ar->candidate_cnt >= ROT_DEBOUNCE) {
        ar->current_deg = detected;
        ar->candidate_cnt = 0;
        return true;
    }
    return false;
}

uint16_t accel_rot_effective_deg(uint8_t rot_mode, const accel_rot_state_t *ar)
{
    switch (rot_mode) {
        case LCD_ROT_0:   return 0;
        case LCD_ROT_90:  return 90;
        case LCD_ROT_180: return 180;
        case LCD_ROT_270: return 270;
        case LCD_ROT_AUTO:
        default:
            return ar ? ar->current_deg : 270;
    }
}
