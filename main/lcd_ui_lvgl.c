/* Costean OS B30: Graphical 240x240 LVGL v9 UI screens.
 * Uses LVGL v9 (MIT) and Nayuki qrcodegen (MIT, components/qrcodegen).
 * Original Costean OS layouts, vector icons, gauges, sparkline, and animations. */
#include "lcd_ui_lvgl.h"
#include "setup_core.h"
#include "qrcodegen.h"
#include "lvgl.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define W 240
#define H 240
#define PI_F 3.1415926535f

/* ---------- palette ---------- */
#define C_BG      0x0E1116U
#define C_CARD    0x171C24U
#define C_CARD2   0x1E2530U
#define C_LINE    0x2A323DU
#define C_TRACK   0x252C37U
#define C_TEXT    0xF3F5F8U
#define C_MUTED   0x8E99A8U
#define C_DIM     0x5C6673U
#define C_COPPER  0xEE8A4CU
#define C_GOLD    0xF6CB6EU
#define C_GREEN   0x5CF2A6U
#define C_RED     0xFF4A1CU
#define C_AMBER   0xFFB347U

#define F12 (&lv_font_montserrat_12)
#define F14 (&lv_font_montserrat_14)
#define F16 (&lv_font_montserrat_16)
#define F20 (&lv_font_montserrat_20)
#define F24 (&lv_font_montserrat_24)
#define F28 (&lv_font_montserrat_28)
#define F32 (&lv_font_montserrat_32)
#define F40 (&lv_font_montserrat_40)
#define F48 (&lv_font_montserrat_48)

/* ---------- screen mode tracking ---------- */
typedef enum {
    SCR_NONE = 0,
    SCR_PAGE,
    SCR_BLOCK_HOLD,
    SCR_BLOCK_DETAILS,
    SCR_STANDBY,
    SCR_SETUP,
    SCR_CONNECTED,
    SCR_SAFE_START
} scr_kind_t;

static scr_kind_t s_kind = SCR_NONE;
static int s_last_block_tick = -1;

/* Sparkline backing data */
static float s_spark[LCD_SPARK_POINTS];
static int s_spark_len = 0;
static float s_spark_min = 22.5f;
static float s_spark_max = 26.0f;

/* Block Found in-place handles */
#define NCONF 30
typedef struct {
    float x, y, vy, ph;
    int w, h;
    uint32_t col;
} particle_t;

static particle_t s_parts[NCONF];
static bool s_conf_inited = false;
static lv_obj_t *s_conf_obj = NULL;
static lv_obj_t *s_hold_arc = NULL;
static lv_obj_t *s_hold_label = NULL;
static lv_obj_t *s_hold_text = NULL;
static double s_hold_last_diff = -1.0;

/* ---------- formatting helpers ---------- */
static void format_diff(double d, char *buf, size_t n)
{
    if (d <= 0.0) {
        snprintf(buf, n, "0");
    } else if (d >= 1e12) {
        snprintf(buf, n, "%.2fT", d / 1e12);
    } else if (d >= 1e9) {
        snprintf(buf, n, "%.2fG", d / 1e9);
    } else if (d >= 1e6) {
        snprintf(buf, n, "%.2fM", d / 1e6);
    } else if (d >= 1e3) {
        snprintf(buf, n, "%.1fK", d / 1e3);
    } else {
        snprintf(buf, n, "%.0f", d);
    }
}

static void format_diff_split(double d, char *val, size_t vn, char *unit, size_t un)
{
    if (d >= 1e12) {
        snprintf(val, vn, "%.2f", d / 1e12);
        snprintf(unit, un, "T");
    } else if (d >= 1e9) {
        snprintf(val, vn, "%.2f", d / 1e9);
        snprintf(unit, un, "G");
    } else if (d >= 1e6) {
        snprintf(val, vn, "%.2f", d / 1e6);
        snprintf(unit, un, "M");
    } else if (d >= 1e3) {
        snprintf(val, vn, "%.1f", d / 1e3);
        snprintf(unit, un, "K");
    } else {
        snprintf(val, vn, "%.0f", d > 0.0 ? d : 0.0);
        if (un > 0) unit[0] = '\0';
    }
}

static const char *month_short(int m)
{
    static const char *const mon[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    if (m < 1 || m > 12) return "Jan";
    return mon[m - 1];
}

static const char *wday_full(const char *w)
{
    if (!w || !w[0]) return "";
    if (strncmp(w, "SUN", 3) == 0 || strncmp(w, "Sun", 3) == 0) return "Sunday";
    if (strncmp(w, "MON", 3) == 0 || strncmp(w, "Mon", 3) == 0) return "Monday";
    if (strncmp(w, "TUE", 3) == 0 || strncmp(w, "Tue", 3) == 0) return "Tuesday";
    if (strncmp(w, "WED", 3) == 0 || strncmp(w, "Wed", 3) == 0) return "Wednesday";
    if (strncmp(w, "THU", 3) == 0 || strncmp(w, "Thu", 3) == 0) return "Thursday";
    if (strncmp(w, "FRI", 3) == 0 || strncmp(w, "Fri", 3) == 0) return "Friday";
    if (strncmp(w, "SAT", 3) == 0 || strncmp(w, "Sat", 3) == 0) return "Saturday";
    return w;
}

static const char *wday_title3(const char *w)
{
    if (!w || !w[0]) return "";
    if (strncmp(w, "SUN", 3) == 0 || strncmp(w, "Sun", 3) == 0) return "Sun";
    if (strncmp(w, "MON", 3) == 0 || strncmp(w, "Mon", 3) == 0) return "Mon";
    if (strncmp(w, "TUE", 3) == 0 || strncmp(w, "Tue", 3) == 0) return "Tue";
    if (strncmp(w, "WED", 3) == 0 || strncmp(w, "Wed", 3) == 0) return "Wed";
    if (strncmp(w, "THU", 3) == 0 || strncmp(w, "Thu", 3) == 0) return "Thu";
    if (strncmp(w, "FRI", 3) == 0 || strncmp(w, "Fri", 3) == 0) return "Fri";
    if (strncmp(w, "SAT", 3) == 0 || strncmp(w, "Sat", 3) == 0) return "Sat";
    return w;
}

static void format_dates(const char *date_str, const char *wday_str,
                         char *long_date, size_t ln,
                         char *year_buf, size_t yn,
                         char *short_date, size_t sn)
{
    int y = 0, mo = 0, day = 0;
    if (date_str && sscanf(date_str, "%d-%d-%d", &y, &mo, &day) == 3 && mo >= 1 && mo <= 12) {
        const char *wf = wday_full(wday_str);
        const char *ws = wday_title3(wday_str);
        if (wf[0]) {
            snprintf(long_date, ln, "%s, %d %s", wf, day, month_short(mo));
        } else {
            snprintf(long_date, ln, "%d %s", day, month_short(mo));
        }
        snprintf(year_buf, yn, "%04d", y);
        if (ws[0]) {
            snprintf(short_date, sn, "%s %d %s", ws, day, month_short(mo));
        } else {
            snprintf(short_date, sn, "%d %s", day, month_short(mo));
        }
    } else {
        snprintf(long_date, ln, "%s", (date_str && date_str[0]) ? date_str : "Waiting for NTP");
        if (yn > 0) year_buf[0] = '\0';
        snprintf(short_date, sn, "%s", (date_str && date_str[0]) ? date_str : "--");
    }
}

static void format_mode_badge(const char *mode, char *out, size_t n)
{
    if (!mode || !mode[0]) {
        snprintf(out, n, "Normal");
        return;
    }
    if (strcmp(mode, "ECO") == 0) snprintf(out, n, "Eco");
    else if (strcmp(mode, "TURBO") == 0) snprintf(out, n, "Turbo");
    else if (strcmp(mode, "CUSTOM") == 0) snprintf(out, n, "Custom");
    else if (strcmp(mode, "NORMAL") == 0) snprintf(out, n, "Normal");
    else snprintf(out, n, "%s", mode);
}

static uint32_t mixhex(uint32_t fg, uint32_t bg, int a)
{
    int r = (int)((((fg >> 16) & 255U) * (uint32_t)a + ((bg >> 16) & 255U) * (uint32_t)(255 - a)) / 255U);
    int g = (int)((((fg >> 8) & 255U) * (uint32_t)a + ((bg >> 8) & 255U) * (uint32_t)(255 - a)) / 255U);
    int b = (int)(((fg & 255U) * (uint32_t)a + (bg & 255U) * (uint32_t)(255 - a)) / 255U);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static uint32_t temp_color(int t)
{
    if (t >= 80) return C_RED;
    if (t >= 70) return C_AMBER;
    return C_GREEN;
}

static uint32_t latency_color(int32_t ms, bool have)
{
    if (!have) return C_DIM;
    if (ms < 300) return C_GREEN;
    if (ms < 1000) return C_COPPER;
    return C_RED;
}

/* ---------- LVGL primitives ---------- */
static lv_obj_t *reset_root(uint32_t bg)
{
    lv_obj_t *s = lv_screen_active();
    lv_obj_clean(s);
    s_conf_obj = NULL;
    s_hold_arc = NULL;
    s_hold_label = NULL;
    s_hold_text = NULL;
    lv_obj_remove_style_all(s);
    lv_obj_set_scrollable(s, false);
    lv_obj_set_style_bg_color(s, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);
    return s;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, uint32_t col, int radius)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollable(o, false);
    lv_obj_set_clickable(o, false);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *plain(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *o = box(p, x, y, w, h, C_BG, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return o;
}

static lv_obj_t *card(lv_obj_t *p, int x, int y, int w, int h)
{
    lv_obj_t *o = box(p, x, y, w, h, C_CARD, 10);
    lv_obj_set_style_border_width(o, 1, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(C_LINE), 0);
    lv_obj_set_style_border_opa(o, LV_OPA_60, 0);
    lv_obj_set_style_shadow_width(o, 3, 0);
    lv_obj_set_style_shadow_offset_y(o, 1, 0);
    lv_obj_set_style_shadow_color(o, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(o, 90, 0);
    return o;
}

static lv_obj_t *label(lv_obj_t *p, const char *txt, const lv_font_t *f, uint32_t col, int x, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, f, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_pos(l, x, y);
    return l;
}

static int textw(const char *t, const lv_font_t *f)
{
    lv_point_t pt;
    lv_text_get_size(&pt, t ? t : "", f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return (int)pt.x;
}

static lv_obj_t *label_center(lv_obj_t *p, const char *txt, const lv_font_t *f, uint32_t col, int cx, int y)
{
    lv_obj_t *l = label(p, txt, f, col, 0, y);
    lv_obj_update_layout(l);
    lv_obj_set_x(l, cx - lv_obj_get_width(l) / 2);
    return l;
}

static lv_obj_t *label_right(lv_obj_t *p, const char *txt, const lv_font_t *f, uint32_t col, int rx, int y)
{
    lv_obj_t *l = label(p, txt, f, col, 0, y);
    lv_obj_update_layout(l);
    lv_obj_set_x(l, rx - lv_obj_get_width(l));
    return l;
}

static void left_value(lv_obj_t *p, const char *v, const lv_font_t *fv, uint32_t cv,
                       const char *u, const lv_font_t *fu, uint32_t cu, int x, int y, int gap)
{
    lv_obj_t *a = label(p, v, fv, cv, x, y);
    lv_obj_update_layout(a);
    if (u && u[0]) {
        int dy = (int)(lv_font_get_line_height(fv) - fv->base_line) -
                 (int)(lv_font_get_line_height(fu) - fu->base_line);
        (void)label(p, u, fu, cu, x + lv_obj_get_width(a) + gap, y + dy);
    }
}

static void centered_value(lv_obj_t *p, const char *v, const lv_font_t *fv, uint32_t cv,
                           const char *u, const lv_font_t *fu, uint32_t cu, int cx, int y, int gap)
{
    int total = textw(v, fv) + ((u && u[0]) ? textw(u, fu) + gap : 0);
    left_value(p, v, fv, cv, u, fu, cu, cx - total / 2, y, gap);
}

static void right_value(lv_obj_t *p, const char *v, const lv_font_t *fv, uint32_t cv,
                        const char *u, const lv_font_t *fu, uint32_t cu, int rx, int y, int gap)
{
    int total = textw(v, fv) + ((u && u[0]) ? textw(u, fu) + gap : 0);
    left_value(p, v, fv, cv, u, fu, cu, rx - total, y, gap);
}

static lv_obj_t *pill(lv_obj_t *p, const char *txt, uint32_t col, int rx, int y)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, txt ? txt : "");
    lv_obj_set_style_text_font(l, F12, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_bg_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_bg_opa(l, 40, 0);
    lv_obj_set_style_border_width(l, 1, 0);
    lv_obj_set_style_border_color(l, lv_color_hex(col), 0);
    lv_obj_set_style_border_opa(l, 140, 0);
    lv_obj_set_style_radius(l, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_hor(l, 7, 0);
    lv_obj_set_style_pad_ver(l, 2, 0);
    lv_obj_update_layout(l);
    lv_obj_set_pos(l, rx - lv_obj_get_width(l), y);
    return l;
}

static void dots(lv_obj_t *s, int active, int n)
{
    int dw = 5, gap = 5, aw = 14;
    int total = aw + (n - 1) * (dw + gap);
    int x = (W - total) / 2;
    for (int i = 0; i < n; i++) {
        if (i == active) {
            box(s, x, 233, aw, 4, C_COPPER, 2);
            x += aw + gap;
        } else {
            box(s, x, 233, dw, 4, 0x3A4350U, 2);
            x += dw + gap;
        }
    }
}

static lv_obj_t *arc_make(lv_obj_t *p, int cx, int cy, int size, int width, int start, int end,
                          uint32_t track, uint32_t ind, int value)
{
    if (value < 0) value = 0;
    if (value > 1000) value = 1000;
    lv_obj_t *a = lv_arc_create(p);
    lv_obj_remove_style(a, NULL, LV_PART_KNOB);
    lv_obj_set_clickable(a, false);
    lv_obj_set_size(a, size, size);
    lv_obj_set_pos(a, cx - size / 2, cy - size / 2);
    lv_arc_set_rotation(a, 0);
    lv_arc_set_bg_angles(a, (lv_value_precise_t)start, (lv_value_precise_t)end);
    lv_arc_set_range(a, 0, 1000);
    lv_arc_set_value(a, value);
    lv_obj_set_style_arc_width(a, width, LV_PART_MAIN);
    lv_obj_set_style_arc_width(a, width, LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(a, lv_color_hex(track), LV_PART_MAIN);
    lv_obj_set_style_arc_color(a, lv_color_hex(ind), LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(a, true, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(a, LV_OPA_TRANSP, LV_PART_KNOB);
    return a;
}

static lv_obj_t *bar_make(lv_obj_t *p, int x, int y, int w, int h, int pct, uint32_t col)
{
    lv_obj_t *t = box(p, x, y, w, h, C_TRACK, h / 2);
    if (pct <= 0) return t;
    if (pct > 100) pct = 100;
    int fw = (w * pct) / 100;
    if (fw < h) fw = h;
    box(t, 0, 0, fw, h, col, h / 2);
    return t;
}

/* ---------- low-level layer draw helpers ---------- */
static void dline(lv_layer_t *l, int x1, int y1, int x2, int y2, int w, uint32_t col)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = x1; d.p1.y = y1; d.p2.x = x2; d.p2.y = y2;
    d.width = w; d.color = lv_color_hex(col); d.opa = LV_OPA_COVER;
    d.round_start = 1; d.round_end = 1;
    lv_draw_line(l, &d);
}

static void drect(lv_layer_t *l, int x, int y, int w, int h, uint32_t col, int radius, lv_opa_t opa)
{
    if (w <= 0 || h <= 0) return;
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color = lv_color_hex(col); d.bg_opa = opa; d.radius = radius;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(l, &d, &a);
}

static void dtri(lv_layer_t *l, int x1, int y1, int x2, int y2, int x3, int y3, uint32_t col)
{
    lv_draw_triangle_dsc_t d;
    lv_draw_triangle_dsc_init(&d);
    d.p[0].x = x1; d.p[0].y = y1;
    d.p[1].x = x2; d.p[1].y = y2;
    d.p[2].x = x3; d.p[2].y = y3;
    d.color = lv_color_hex(col); d.opa = LV_OPA_COVER;
    lv_draw_triangle(l, &d);
}

static void darc(lv_layer_t *l, int cx, int cy, int r, int start, int end, int w, uint32_t col, int rounded)
{
    lv_draw_arc_dsc_t d;
    lv_draw_arc_dsc_init(&d);
    d.center.x = cx; d.center.y = cy; d.radius = (uint16_t)r;
    d.start_angle = (lv_value_precise_t)((start % 360 + 360) % 360);
    d.end_angle = (lv_value_precise_t)((end % 360 + 360) % 360);
    d.width = w; d.color = lv_color_hex(col); d.opa = LV_OPA_COVER;
    d.rounded = (uint8_t)rounded;
    lv_draw_arc(l, &d);
}

static void dframe(lv_layer_t *l, int x, int y, int w, int h, uint32_t col, int radius, int bw)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_opa = LV_OPA_TRANSP;
    d.border_color = lv_color_hex(col);
    d.border_opa = LV_OPA_COVER;
    d.border_width = bw;
    d.radius = radius;
    lv_area_t a = {x, y, x + w - 1, y + h - 1};
    lv_draw_rect(l, &d, &a);
}

/* ---------- original vector icons ---------- */
enum {
    IC_BOLT = 0, IC_LEAF, IC_THERMO, IC_FAN, IC_CHIP, IC_WIFI, IC_ETH,
    IC_POOL, IC_CLOCK, IC_BULB, IC_MOON, IC_VOLT, IC_FREQ, IC_CUBE, IC_HOME, IC_CHART
};

static void icon_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_layer_t *l = lv_event_get_layer(e);
    uintptr_t u = (uintptr_t)lv_event_get_user_data(e);
    int type = (int)(u >> 24);
    uint32_t c = (uint32_t)(u & 0xFFFFFFU);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    float s = (float)lv_area_get_width(&a) / 16.0f;
    int w = s >= 1.5f ? 2 : (s > 1.1f ? 2 : 1);
    if (type == IC_FAN || type == IC_THERMO || type == IC_BULB) w = s >= 1.4f ? 2 : 1;
#define IX(v) (a.x1 + (int)lroundf((v) * s))
#define IY(v) (a.y1 + (int)lroundf((v) * s))
#define IL(x1, y1, x2, y2) dline(l, IX(x1), IY(y1), IX(x2), IY(y2), w, c)
    switch (type) {
    case IC_BOLT:
        dtri(l, IX(9), IY(0), IX(2), IY(9), IX(8), IY(9), c);
        dtri(l, IX(7), IY(7), IX(14), IY(7), IX(6), IY(16), c);
        dtri(l, IX(5), IY(7), IX(11), IY(7), IX(6), IY(10), c);
        break;
    case IC_LEAF:
        dtri(l, IX(3), IY(13), IX(3), IY(5), IX(14), IY(1), c);
        dtri(l, IX(3), IY(13), IX(14), IY(1), IX(13), IY(10), c);
        dtri(l, IX(3), IY(13), IX(13), IY(10), IX(8), IY(13), c);
        IL(1, 15, 7, 9);
        break;
    case IC_THERMO:
        dframe(l, IX(5), IY(0), (int)(6 * s), (int)(11 * s), c, LV_RADIUS_CIRCLE, w);
        drect(l, IX(3), IY(9), (int)(10 * s), (int)(7 * s), c, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        IL(8, 5, 8, 11);
        break;
    case IC_FAN:
        for (int k = 0; k < 3; k++) {
            float t = (-90.0f + (float)k * 120.0f) * PI_F / 180.0f;
            float t1 = t - 0.65f, t2 = t + 0.45f;
            dtri(l, IX(8), IY(8),
                 IX(8.0f + 7.5f * cosf(t1)), IY(8.0f + 7.5f * sinf(t1)),
                 IX(8.0f + 7.5f * cosf(t2)), IY(8.0f + 7.5f * sinf(t2)), c);
        }
        drect(l, IX(6), IY(6), (int)(4 * s), (int)(4 * s), C_CARD, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        break;
    case IC_CHIP:
        dframe(l, IX(3), IY(3), (int)(10 * s), (int)(10 * s), c, 2, w);
        drect(l, IX(6), IY(6), (int)(4 * s), (int)(4 * s), c, 1, LV_OPA_COVER);
        for (int k = 0; k < 2; k++) {
            int p = 5 + k * 5;
            IL(p, 0, p, 2); IL(p, 14, p, 16); IL(0, p, 2, p); IL(14, p, 16, p);
        }
        break;
    case IC_WIFI: {
        int cx = IX(8), cy = IY(14);
        darc(l, cx, cy, (int)(13 * s), 225, 315, w, c, 1);
        darc(l, cx, cy, (int)(8.5f * s), 225, 315, w, c, 1);
        darc(l, cx, cy, (int)(4.5f * s), 225, 315, w, c, 1);
        drect(l, cx - 1, cy - 1, 3, 3, c, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        break;
    }
    case IC_ETH:
        dframe(l, IX(1), IY(2), (int)(14 * s), (int)(10 * s), c, 2, w);
        IL(5, 12, 5, 14); IL(5, 14, 11, 14); IL(11, 14, 11, 12);
        IL(5, 5, 5, 8); IL(8, 5, 8, 8); IL(11, 5, 11, 8);
        break;
    case IC_POOL:
        dframe(l, IX(5), IY(0), (int)(6 * s), (int)(6 * s), c, LV_RADIUS_CIRCLE, w);
        dframe(l, IX(0), IY(10), (int)(6 * s), (int)(6 * s), c, LV_RADIUS_CIRCLE, w);
        dframe(l, IX(10), IY(10), (int)(6 * s), (int)(6 * s), c, LV_RADIUS_CIRCLE, w);
        IL(7, 6, 4, 10); IL(9, 6, 12, 10); IL(6, 13, 10, 13);
        break;
    case IC_CLOCK:
        dframe(l, IX(0), IY(0), (int)(16 * s), (int)(16 * s), c, LV_RADIUS_CIRCLE, w);
        IL(8, 3, 8, 8); IL(8, 8, 12, 10);
        break;
    case IC_BULB:
        dframe(l, IX(3), IY(0), (int)(10 * s), (int)(11 * s), c, LV_RADIUS_CIRCLE, w);
        IL(6, 12, 10, 12); IL(6, 15, 10, 15);
        break;
    case IC_MOON:
        drect(l, IX(1), IY(1), (int)(14 * s), (int)(14 * s), c, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        drect(l, IX(6), IY(-1), (int)(12 * s), (int)(12 * s), 0x07090CU, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        break;
    case IC_VOLT:
        dframe(l, IX(0), IY(4), (int)(13 * s), (int)(9 * s), c, 2, w);
        IL(15, 7, 15, 10); IL(4, 8, 9, 8); IL(6, 6, 6, 10);
        break;
    case IC_FREQ:
        IL(0, 8, 3, 8); IL(3, 8, 5, 2); IL(5, 2, 8, 14); IL(8, 14, 11, 4); IL(11, 4, 13, 8); IL(13, 8, 16, 8);
        break;
    case IC_CUBE:
        IL(8, 0, 15, 4); IL(15, 4, 15, 12); IL(15, 12, 8, 16);
        IL(8, 16, 1, 12); IL(1, 12, 1, 4); IL(1, 4, 8, 0);
        IL(1, 4, 8, 8); IL(8, 8, 15, 4); IL(8, 8, 8, 16);
        break;
    case IC_HOME:
        IL(0, 7, 8, 0); IL(8, 0, 16, 7); IL(3, 7, 3, 15); IL(3, 15, 13, 15); IL(13, 15, 13, 7);
        break;
    case IC_CHART:
        IL(0, 13, 4, 8); IL(4, 8, 8, 10); IL(8, 10, 12, 3); IL(12, 3, 16, 5);
        break;
    default:
        break;
    }
#undef IX
#undef IY
#undef IL
}

static lv_obj_t *icon(lv_obj_t *p, int type, int x, int y, int size, uint32_t col)
{
    lv_obj_t *o = plain(p, x, y, size, size);
    uintptr_t u = ((uintptr_t)(unsigned int)type << 24) | (col & 0xFFFFFFU);
    lv_obj_add_event_cb(o, icon_cb, LV_EVENT_DRAW_MAIN, (void *)u);
    return o;
}

static void pg_header(lv_obj_t *s, int ic, const char *title, const char *badge, uint32_t col)
{
    icon(s, ic, 11, 6, 14, C_COPPER);
    label(s, title, F14, C_TEXT, 31, 4);
    if (badge && badge[0]) pill(s, badge, col, 230, 3);
}

/* ---------- sparkline ---------- */
static void load_spark(const lcd_page_data_t *d)
{
    int n = (int)d->hr_hist_len;
    if (n > LCD_SPARK_POINTS) n = LCD_SPARK_POINTS;
    if (n < 2) {
        s_spark_len = 2;
        s_spark[0] = d->total_hashrate_ths;
        s_spark[1] = d->total_hashrate_ths;
    } else {
        s_spark_len = n;
        for (int i = 0; i < n; i++) s_spark[i] = d->hr_hist_ths[i];
    }
    float mn = s_spark[0], mx = s_spark[0];
    for (int i = 1; i < s_spark_len; i++) {
        if (s_spark[i] < mn) mn = s_spark[i];
        if (s_spark[i] > mx) mx = s_spark[i];
    }
    if (mn >= 22.6f && mx <= 25.9f) {
        s_spark_min = 22.5f;
        s_spark_max = 26.0f;
    } else {
        float span = mx - mn;
        if (span < 3.5f) {
            float mid = (mn + mx) * 0.5f;
            s_spark_min = mid - 1.75f;
            s_spark_max = mid + 1.75f;
            if (s_spark_min < 0.0f) {
                s_spark_min = 0.0f;
                s_spark_max = 3.5f;
            }
        } else {
            s_spark_min = mn - span * 0.15f;
            if (s_spark_min < 0.0f) s_spark_min = 0.0f;
            s_spark_max = mx + span * 0.15f;
        }
    }
}

static int spark_y(int i, int h)
{
    float span = s_spark_max - s_spark_min;
    if (span < 0.01f) span = 1.0f;
    float f = (s_spark[i] - s_spark_min) / span;
    if (f < 0.0f) f = 0.0f;
    if (f > 1.0f) f = 1.0f;
    return (int)lroundf((float)(h - 3) - f * (float)(h - 7));
}

static void spark_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int w = lv_area_get_width(&a) - 3;
    int h = lv_area_get_height(&a);
    if (w <= 0 || h <= 0 || s_spark_len < 2) return;

    int segs = s_spark_len - 1;
    for (int x = 0; x < w; x += 8) drect(l, a.x1 + x, a.y1 + h - 1, 4, 1, 0x3A4350U, 0, LV_OPA_COVER);
    for (int x = 0; x < w; x += 2) {
        float t = (float)x * (float)segs / (float)w;
        int i = (int)t;
        if (i >= segs) i = segs - 1;
        float f = t - (float)i;
        int y = (int)lroundf((float)spark_y(i, h) * (1.0f - f) + (float)spark_y(i + 1, h) * f);
        int cw = (w - x < 2) ? (w - x) : 2;
        lv_draw_rect_dsc_t d;
        lv_draw_rect_dsc_init(&d);
        int alpha = 45 + (h - y) * 150 / h;
        if (alpha < 0) alpha = 0;
        if (alpha > 255) alpha = 255;
        d.bg_opa = LV_OPA_COVER;
        d.bg_color = lv_color_hex(mixhex(C_COPPER, C_CARD, alpha));
        d.bg_grad.dir = LV_GRAD_DIR_VER;
        d.bg_grad.stops_count = 2;
        d.bg_grad.stops[0].color = d.bg_color;
        d.bg_grad.stops[0].opa = LV_OPA_COVER;
        d.bg_grad.stops[0].frac = 0;
        d.bg_grad.stops[1].color = lv_color_hex(C_CARD);
        d.bg_grad.stops[1].opa = LV_OPA_COVER;
        d.bg_grad.stops[1].frac = 255;
        lv_area_t r = {a.x1 + x, a.y1 + y, a.x1 + x + cw - 1, a.y1 + h - 2};
        if (r.y2 >= r.y1) lv_draw_rect(l, &d, &r);
    }
    for (int i = 0; i < segs; i++) {
        int x1 = (int)lroundf((float)i * (float)w / (float)segs);
        int x2 = (int)lroundf((float)(i + 1) * (float)w / (float)segs);
        dline(l, a.x1 + x1, a.y1 + spark_y(i, h), a.x1 + x2, a.y1 + spark_y(i + 1, h), 2, 0xFFA56BU);
    }
    int ex = a.x1 + w, ey = a.y1 + spark_y(segs, h);
    drect(l, ex - 3, ey - 3, 7, 7, C_CARD, LV_RADIUS_CIRCLE, LV_OPA_COVER);
    drect(l, ex - 2, ey - 2, 5, 5, C_GOLD, LV_RADIUS_CIRCLE, LV_OPA_COVER);
}

/* ---------- compact QR draw callback (uses components/qrcodegen) ---------- */
typedef struct {
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    int n, scale, side;
} qrdata_t;

static void qr_draw_cb(lv_event_t *e)
{
    qrdata_t *q = (qrdata_t *)lv_event_get_user_data(e);
    if (lv_event_get_code(e) == LV_EVENT_DELETE) {
        lv_free(q);
        return;
    }
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_layer_t *l = lv_event_get_layer(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int off = (q->side - q->n * q->scale) / 2;
    for (int y = 0; y < q->n; y++) {
        for (int x = 0; x < q->n;) {
            if (!qrcodegen_getModule(q->qr, x, y)) {
                x++;
                continue;
            }
            int st = x;
            while (x < q->n && qrcodegen_getModule(q->qr, x, y)) x++;
            drect(l, a.x1 + off + st * q->scale, a.y1 + off + y * q->scale,
                  (x - st) * q->scale, q->scale, 0x000000U, 0, LV_OPA_COVER);
        }
    }
}

static int qr_make(lv_obj_t *p, const char *payload, int top, int area_h)
{
    if (!payload || !payload[0]) return 0;
    qrdata_t *q = (qrdata_t *)lv_malloc(sizeof(qrdata_t));
    if (!q) return 0;
    uint8_t tmp[qrcodegen_BUFFER_LEN_FOR_VERSION(5)];
    if (!qrcodegen_encodeText(payload, tmp, q->qr, qrcodegen_Ecc_LOW, 1, 5, qrcodegen_Mask_AUTO, true)) {
        lv_free(q);
        return 0;
    }
    q->n = qrcodegen_getSize(q->qr);
    q->scale = area_h / (q->n + 8);
    if (q->scale < 1) q->scale = 1;
    q->side = (q->n + 8) * q->scale;
    lv_obj_t *plate = box(p, (W - q->side) / 2, top + (area_h - q->side) / 2, q->side, q->side, 0xFFFFFFU, 3);
    lv_obj_add_event_cb(plate, qr_draw_cb, LV_EVENT_DRAW_MAIN, q);
    lv_obj_add_event_cb(plate, qr_draw_cb, LV_EVENT_DELETE, q);
    return q->side;
}

/* ---------- temperature zone gauge ---------- */
static void temp_zones_cb(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_current_target_obj(e);
    lv_layer_t *l = lv_event_get_layer(e);
    int t = (int)(intptr_t)lv_event_get_user_data(e);
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    int size = lv_area_get_width(&a);
    int cx = a.x1 + size / 2, cy = a.y1 + size / 2;
    /* range 20..100 C; green <70, amber 70..79, red >=80 */
    int z1 = 135 + (70 - 20) * 270 / 80;
    int z2 = 135 + (80 - 20) * 270 / 80;
    darc(l, cx, cy, size / 2, 135, z1 - 3, 2, mixhex(C_GREEN, C_CARD, 150), 0);
    darc(l, cx, cy, size / 2, z1, z2 - 3, 2, C_AMBER, 0);
    darc(l, cx, cy, size / 2, z2, 45, 2, C_RED, 0);
    darc(l, cx, cy, size / 2 - 5, 135, 45, 5, C_TRACK, 1);
    if (t > 1) {
        int clamped = t < 20 ? 20 : (t > 100 ? 100 : t);
        int v = 135 + (clamped - 20) * 270 / 80;
        if (v > 405) v = 405;
        darc(l, cx, cy, size / 2 - 5, 135, v, 5, temp_color(t), 1);
    }
}

static void temp_gauge(lv_obj_t *p, int cx, int cy, int size, int t)
{
    lv_obj_t *o = plain(p, cx - size / 2, cy - size / 2, size, size);
    lv_obj_add_event_cb(o, temp_zones_cb, LV_EVENT_DRAW_MAIN, (void *)(intptr_t)t);
}

/* ---------- Page 0: Overview ---------- */
static void build_overview(lv_obj_t *s, const lcd_page_data_t *d)
{
    char badge[16], buf[32];
    uint32_t bcol = C_GREEN;
    if (d->fault_active) {
        snprintf(badge, sizeof(badge), "Fault");
        bcol = C_RED;
    } else {
        format_mode_badge(d->mode_str, badge, sizeof(badge));
    }
    pg_header(s, IC_HOME, "Costean OS", badge, bcol);

    int cx = 62, cy = 89;
    float target = d->target_hashrate_ths > 1.0f ? d->target_hashrate_ths : 25.0f;
    arc_make(s, cx, cy, 116, 10, 135, 45, C_TRACK, C_COPPER, (int)lroundf(d->total_hashrate_ths / 30.0f * 1000.0f));
    label_center(s, "Hashrate", F12, C_MUTED, cx, 53);
    snprintf(buf, sizeof(buf), "%.1f", d->total_hashrate_ths);
    label_center(s, buf, F32, C_TEXT, cx, 68);
    label_center(s, "TH/s", F14, C_COPPER, cx, 104);
    box(s, cx + 61, cy - 4, 7, 7, C_TEXT, LV_RADIUS_CIRCLE);
    snprintf(buf, sizeof(buf), "Target %.0f TH/s", target);
    label_center(s, buf, F12, C_MUTED, cx, 133);

    lv_obj_t *c1 = card(s, 132, 30, 100, 56);
    icon(c1, IC_BOLT, 6, 6, 10, C_GOLD);
    label(c1, "Power", F12, C_MUTED, 20, 3);
    snprintf(buf, sizeof(buf), "%.0f", d->total_power_w);
    left_value(c1, buf, F24, C_TEXT, "W", F12, C_MUTED, 8, 23, 3);

    lv_obj_t *c2 = card(s, 132, 92, 100, 56);
    icon(c2, IC_LEAF, 6, 6, 10, C_GREEN);
    label(c2, "Efficiency", F12, C_MUTED, 20, 3);
    if (d->efficiency_jth > 0.05f) {
        snprintf(buf, sizeof(buf), "%.1f", d->efficiency_jth);
    } else {
        snprintf(buf, sizeof(buf), "--");
    }
    left_value(c2, buf, F24, C_GREEN, "J/T", F12, C_MUTED, 8, 23, 3);

    load_spark(d);
    lv_obj_t *sc = card(s, 8, 153, 224, 55);
    label(sc, "Hashrate history", F12, C_MUTED, 8, 2);
    label_right(sc, "10 min", F12, C_MUTED, 214, 2);
    lv_obj_t *sp = plain(sc, 8, 17, 206, 34);
    lv_obj_add_event_cb(sp, spark_cb, LV_EVENT_DRAW_MAIN, NULL);

    /* Footer: show chip temp if valid; otherwise fall back to board temp (no fake 0 C). */
    if (d->max_chip_valid) {
        int tc = (int)lroundf(d->max_chip_c);
        uint32_t col = temp_color(tc);
        icon(s, IC_THERMO, 11, 213, 12, col);
        snprintf(buf, sizeof(buf), "%d\xC2\xB0", tc);
        label(s, buf, F14, col, 26, 210);
    } else if (d->max_board_c > 1.0f) {
        int tb = (int)lroundf(d->max_board_c);
        uint32_t col = temp_color(tb);
        icon(s, IC_THERMO, 11, 213, 12, col);
        snprintf(buf, sizeof(buf), "B%d\xC2\xB0", tb);
        label(s, buf, F14, col, 26, 210);
    } else {
        icon(s, IC_THERMO, 11, 213, 12, C_MUTED);
        label(s, "--", F14, C_MUTED, 26, 210);
    }

    if (d->max_vr_c > 1.0f) {
        int tv = (int)lroundf(d->max_vr_c);
        uint32_t col = temp_color(tv);
        icon(s, IC_CHIP, 72, 212, 13, col);
        snprintf(buf, sizeof(buf), "VR %d\xC2\xB0", tv);
        label(s, buf, F14, col, 89, 210);
    } else {
        icon(s, IC_CHIP, 72, 212, 13, C_MUTED);
        label(s, "VR --", F14, C_MUTED, 89, 210);
    }

    uint16_t rpm = d->fan_rpm[0] >= d->fan_rpm[1] ? d->fan_rpm[0] : d->fan_rpm[1];
    icon(s, IC_FAN, 157, 212, 13, C_COPPER);
    snprintf(buf, sizeof(buf), "%u", (unsigned)rpm);
    label(s, buf, F14, C_TEXT, 174, 210);
    dots(s, 0, LCD_PAGE_COUNT);
}

/* ---------- Pages 1 & 2: Hash Boards ---------- */
static void build_board(lv_obj_t *s, int b, const lcd_page_data_t *d)
{
    const char *badge = d->fault_active ? "Fault" : (d->board_ok[b] ? "OK" : "Off");
    uint32_t bcol = d->fault_active ? C_RED : (d->board_ok[b] ? C_GREEN : C_MUTED);
    pg_header(s, IC_CHIP, b ? "Hash board 1" : "Hash board 0", badge, bcol);
    char buf[32];

    int cx = 57, cy = 76;
    arc_make(s, cx, cy, 100, 9, 135, 45, C_TRACK, C_COPPER,
             (int)lroundf(d->board_hr_ths[b] / 15.0f * 1000.0f));
    snprintf(buf, sizeof(buf), "%.1f", d->board_hr_ths[b]);
    label_center(s, buf, F28, C_TEXT, cx, 55);
    label_center(s, "TH/s", F14, C_COPPER, cx, 86);

    lv_obj_t *c = card(s, 111, 29, 121, 96);
    label(c, "Power", F12, C_MUTED, 9, 7);
    snprintf(buf, sizeof(buf), "%.0f", d->board_power_w[b]);
    right_value(c, buf, F14, C_TEXT, "W", F12, C_MUTED, 112, 5, 2);
    box(c, 8, 31, 103, 1, C_LINE, 0);

    label(c, "Voltage", F12, C_MUTED, 9, 38);
    snprintf(buf, sizeof(buf), "%.2f", d->board_volt_v[b]);
    right_value(c, buf, F14, C_COPPER, "V", F12, C_COPPER, 112, 36, 2);
    box(c, 8, 62, 103, 1, C_LINE, 0);

    label(c, "Freq", F12, C_MUTED, 9, 69);
    snprintf(buf, sizeof(buf), "%u", (unsigned)d->board_freq_mhz[b]);
    right_value(c, buf, F14, C_TEXT, "MHz", F12, C_MUTED, 112, 67, 2);

    label(s, "Chip temperatures", F12, C_MUTED, 11, 130);
    for (int i = 0; i < 3; i++) {
        float tf = d->chip_temp_c[b][i];
        bool valid = d->chip_temp_valid[b][i];
        int t = valid ? (int)lroundf(tf) : 0;
        uint32_t col = valid ? temp_color(t) : C_MUTED;
        uint32_t bg = valid ? mixhex(col, C_CARD, 28) : C_CARD;
        uint32_t brd = valid ? mixhex(col, C_CARD, 105) : C_LINE;

        lv_obj_t *tile = box(s, 8 + i * 76, 148, 72, 51, bg, 10);
        lv_obj_set_style_border_width(tile, 1, 0);
        lv_obj_set_style_border_color(tile, lv_color_hex(brd), 0);
        snprintf(buf, sizeof(buf), "Chip %d", i);
        label_center(tile, buf, F12, C_MUTED, 35, 2);
        if (valid) {
            snprintf(buf, sizeof(buf), "%d\xC2\xB0", t);
            label_center(tile, buf, F20, col, 35, 16);
            int pct = (t - 20) * 100 / 80;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            (void)bar_make(tile, 9, 42, 52, 4, pct, col);
        } else {
            label_center(tile, "--", F20, C_MUTED, 35, 16);
            (void)bar_make(tile, 9, 42, 52, 4, 0, C_MUTED);
        }
    }

    lv_obj_t *ft = plain(s, 8, 204, 224, 23);
    icon(ft, IC_THERMO, 9, 4, 13, C_MUTED);
    if (d->board_temp_c[b] > 1.0f) {
        snprintf(buf, sizeof(buf), "Board %d\xC2\xB0", (int)lroundf(d->board_temp_c[b]));
    } else {
        snprintf(buf, sizeof(buf), "Board --");
    }
    label(ft, buf, F14, C_TEXT, 27, 2);

    icon(ft, IC_THERMO, 133, 4, 13, C_MUTED);
    if (d->board_vr_c[b] > 1.0f) {
        snprintf(buf, sizeof(buf), "VR %d\xC2\xB0", (int)lroundf(d->board_vr_c[b]));
    } else {
        snprintf(buf, sizeof(buf), "VR --");
    }
    label(ft, buf, F14, C_TEXT, 151, 2);
    dots(s, b + 1, LCD_PAGE_COUNT);
}

/* ---------- Page 3: Pool ---------- */
static void build_pool(lv_obj_t *s, const lcd_page_data_t *d)
{
    const char *proto = d->pool_proto[0] ? d->pool_proto : "V1";
    pg_header(s, IC_POOL, "Mining pool", proto, d->pool_connected ? C_GREEN : C_AMBER);
    char buf[40], b2[24];
    bool have = (d->pool_latency_ms >= 0);
    uint32_t lc = latency_color(d->pool_latency_ms, have);

    lv_obj_t *pc = card(s, 8, 29, 224, 46);
    uint32_t pcol = d->pool_connected ? lc : C_RED;
    lv_obj_t *ring = box(pc, 11, 14, 16, 16, pcol, LV_RADIUS_CIRCLE);
    lv_obj_set_style_bg_opa(ring, 75, 0);
    box(pc, 14, 17, 10, 10, pcol, LV_RADIUS_CIRCLE);
    label(pc, d->pool_connected ? "Connected" : "Disconnected", F14,
          d->pool_connected ? C_GREEN : C_RED, 36, 3);
    lv_obj_t *hl = label(pc, d->pool_host[0] ? d->pool_host : "No pool set", F14, C_TEXT, 36, 22);
    lv_obj_set_width(hl, 180);
    lv_label_set_long_mode(hl, LV_LABEL_LONG_DOT);

    lv_obj_t *lc_card = card(s, 8, 81, 224, 84);
    label(lc_card, "Pool latency", F12, C_MUTED, 10, 5);
    if (have) snprintf(buf, sizeof(buf), "%ld", (long)d->pool_latency_ms);
    else snprintf(buf, sizeof(buf), "--");
    left_value(lc_card, buf, F32, lc, have ? "ms" : NULL, F16, lc, 10, 19, 4);
    const char *state = !have ? "No data" :
                        (d->pool_latency_ms < 300 ? "Fast" :
                        (d->pool_latency_ms < 1000 ? "Slow" : "Very slow"));
    label_right(lc_card, state, F14, lc, 212, 29);

    int x0 = 10, sy = 59;
    box(lc_card, x0, sy, 60, 6, C_GREEN, 3);
    box(lc_card, x0 + 62, sy, 94, 6, C_COPPER, 0);
    box(lc_card, x0 + 158, sy, 44, 6, C_RED, 3);
    if (have) {
        int32_t ms = d->pool_latency_ms;
        int mx;
        if (ms < 300) mx = x0 + (int)(ms * 60 / 300);
        else if (ms < 1000) mx = x0 + 62 + (int)((ms - 300) * 94 / 700);
        else {
            int32_t over = ms - 1000;
            mx = x0 + 158 + (int)(over > 1000 ? 40 : (over * 40 / 1000));
        }
        lv_obj_t *m = box(lc_card, mx - 3, sy - 3, 7, 12, C_TEXT, 3);
        lv_obj_set_style_border_width(m, 1, 0);
        lv_obj_set_style_border_color(m, lv_color_hex(C_CARD), 0);
    }
    label(lc_card, "0", F12, C_MUTED, 8, 66);
    label_center(lc_card, "300 ms", F12, C_MUTED, 71, 66);
    label_center(lc_card, "1 s", F12, C_MUTED, 167, 66);

    lv_obj_t *a = card(s, 8, 171, 109, 56);
    label(a, "Shares", F12, C_MUTED, 8, 2);
    snprintf(buf, sizeof(buf), "%lu", (unsigned long)d->shares_accepted);
    label(a, buf, F20, C_TEXT, 8, 16);
    snprintf(buf, sizeof(buf), "%lu rejected", (unsigned long)d->shares_rejected);
    label(a, buf, F12, C_COPPER, 8, 38);

    lv_obj_t *b = card(s, 123, 171, 109, 56);
    label(b, "Best diff.", F12, C_MUTED, 8, 2);
    format_diff(d->best_diff_alltime, buf, sizeof(buf));
    label(b, buf, F20, C_GOLD, 8, 16);
    format_diff(d->best_diff_session, b2, sizeof(b2));
    snprintf(buf, sizeof(buf), "Session %s", b2);
    label(b, buf, F12, C_MUTED, 8, 38);
    dots(s, 3, LCD_PAGE_COUNT);
}

/* ---------- Page 4: Fans & Temps ---------- */
static void fan_row(lv_obj_t *s, int y, const char *name, uint16_t rpm, uint8_t duty)
{
    char buf[24];
    lv_obj_t *c = card(s, 8, y, 224, 53);
    arc_make(c, 27, 25, 40, 4, 135, 45, C_TRACK, C_COPPER, (int)duty * 10);
    icon(c, IC_FAN, 16, 14, 23, C_COPPER);
    label(c, name, F12, C_MUTED, 55, 5);
    snprintf(buf, sizeof(buf), "%u", (unsigned)rpm);
    left_value(c, buf, F24, C_TEXT, "RPM", F12, C_MUTED, 55, 20, 4);
    snprintf(buf, sizeof(buf), "%u%%", (unsigned)duty);
    label_right(c, buf, F20, C_COPPER, 213, 13);
}

static void build_fans(lv_obj_t *s, const lcd_page_data_t *d)
{
    char badge[20], buf[16];
    if (d->fan_auto) snprintf(badge, sizeof(badge), "Auto %u\xC2\xB0", (unsigned)d->target_temp_c);
    else snprintf(badge, sizeof(badge), "Manual");
    pg_header(s, IC_FAN, "Fans & temps", badge, C_COPPER);
    fan_row(s, 29, "Fan 0", d->fan_rpm[0], d->fan_duty[0]);
    fan_row(s, 87, "Fan 1", d->fan_rpm[1], d->fan_duty[1]);

    const char *names[3] = {"Chip", "Board", "VR"};
    float vals[3] = {d->max_chip_c, d->max_board_c, d->max_vr_c};
    for (int i = 0; i < 3; i++) {
        lv_obj_t *t = card(s, 8 + i * 76, 146, 72, 81);
        label_center(t, names[i], F14, C_MUTED, 35, 4);
        bool valid = (i == 0) ? d->max_chip_valid : (vals[i] > 1.0f);
        int tv = valid ? (int)lroundf(vals[i]) : 0;
        temp_gauge(t, 35, 49, 58, tv);
        if (valid) {
            snprintf(buf, sizeof(buf), "%d\xC2\xB0", tv);
            label_center(t, buf, F16, temp_color(tv), 35, 39);
        } else {
            label_center(t, "--", F16, C_MUTED, 35, 39);
        }
    }
    dots(s, 4, LCD_PAGE_COUNT);
}

/* ---------- Page 5: Network ---------- */
static void build_network(lv_obj_t *s, const lcd_page_data_t *d)
{
    const char *host = d->hostname[0] ? d->hostname : "costean-b30";
    int ic = d->eth_up ? IC_ETH : IC_WIFI;
    const char *net_badge = d->eth_up ? "Ethernet" : (d->wifi_up ? "Wi-Fi" : "Offline");
    uint32_t ncol = (d->eth_up || d->wifi_up) ? C_GREEN : C_RED;

    pg_header(s, ic, host, net_badge, ncol);
    if (d->ip_str[0] && strcmp(d->ip_str, "0.0.0.0") != 0) {
        char url[48];
        snprintf(url, sizeof(url), "http://%s/", d->ip_str);
        qr_make(s, url, 27, 165);
        label_center(s, d->ip_str, F20, C_TEXT, 120, 192);
        label_center(s, "Scan to open dashboard", F12, C_MUTED, 120, 215);
    } else {
        label_center(s, "No network", F20, C_MUTED, 120, 100);
        label_center(s, "Plug in Ethernet or press Reset", F12, C_MUTED, 120, 132);
    }
    dots(s, 5, LCD_PAGE_COUNT);
}

/* ---------- Page 6: Clock ---------- */
static void build_clock(lv_obj_t *s, const lcd_page_data_t *d)
{
    pg_header(s, IC_CLOCK, "Clock", d->time_valid ? "Time synced" : "No NTP",
              d->time_valid ? C_GREEN : C_AMBER);
    char tbuf[16], hbuf[8], long_date[32], year_buf[12], short_date[24], buf[24];

    if (d->time_valid) {
        snprintf(tbuf, sizeof(tbuf), "%02u:%02u", (unsigned)d->hour, (unsigned)d->minute);
        snprintf(hbuf, sizeof(hbuf), "%02u", (unsigned)d->hour);
        centered_value(s, tbuf, F48, C_TEXT, NULL, F12, C_MUTED, 120, 43, 0);
        int start = 120 - textw(tbuf, F48) / 2;
        int cx = start + textw(hbuf, F48);
        label(s, ":", F48, C_COPPER, cx, 43);
    } else {
        centered_value(s, "--:--", F48, C_MUTED, NULL, F12, C_MUTED, 120, 43, 0);
    }

    format_dates(d->date_str, d->wday_str, long_date, sizeof(long_date),
                 year_buf, sizeof(year_buf), short_date, sizeof(short_date));
    label_center(s, long_date, F16, C_TEXT, 120, 101);
    label_center(s, year_buf, F12, C_MUTED, 120, 122);

    lv_obj_t *progress = card(s, 20, 143, 200, 19);
    lv_obj_set_style_bg_opa(progress, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(progress, 0, 0);
    lv_obj_set_style_shadow_width(progress, 0, 0);
    int sec = d->time_valid ? (int)d->second : 0;
    bar_make(progress, 0, 7, 164, 5, sec * 100 / 60, C_COPPER);
    snprintf(buf, sizeof(buf), "%02ds", sec);
    label_right(progress, buf, F12, C_MUTED, 199, 0);

    lv_obj_t *c = card(s, 8, 171, 224, 55);
    snprintf(buf, sizeof(buf), "%.1f", d->total_hashrate_ths);
    centered_value(c, buf, F20, C_COPPER, NULL, F12, C_MUTED, 39, 5, 0);
    label_center(c, "TH/s", F12, C_MUTED, 39, 33);
    box(c, 75, 10, 1, 34, C_LINE, 0);

    if (d->max_chip_valid) {
        int tc = (int)lroundf(d->max_chip_c);
        snprintf(buf, sizeof(buf), "%d\xC2\xB0", tc);
        label_center(c, buf, F20, temp_color(tc), 111, 5);
        label_center(c, "Chip", F12, C_MUTED, 111, 33);
    } else if (d->max_board_c > 1.0f) {
        int tb = (int)lroundf(d->max_board_c);
        snprintf(buf, sizeof(buf), "%d\xC2\xB0", tb);
        label_center(c, buf, F20, temp_color(tb), 111, 5);
        label_center(c, "Board", F12, C_MUTED, 111, 33);
    } else if (d->max_vr_c > 1.0f) {
        int tv = (int)lroundf(d->max_vr_c);
        snprintf(buf, sizeof(buf), "%d\xC2\xB0", tv);
        label_center(c, buf, F20, temp_color(tv), 111, 5);
        label_center(c, "VR", F12, C_MUTED, 111, 33);
    } else {
        label_center(c, "--", F20, C_MUTED, 111, 5);
        label_center(c, "Temp", F12, C_MUTED, 111, 33);
    }

    box(c, 147, 10, 1, 34, C_LINE, 0);
    snprintf(buf, sizeof(buf), "%.0f", d->total_power_w);
    centered_value(c, buf, F20, C_TEXT, NULL, F12, C_MUTED, 184, 5, 0);
    label_center(c, "Watts", F12, C_MUTED, 184, 33);
    dots(s, 6, LCD_PAGE_COUNT);
}

/* ---------- Swipe-down Status Bar Overlay ---------- */
static void add_status_bar(lv_obj_t *s, const lcd_page_data_t *d)
{
    lv_obj_t *shade = box(s, 0, 0, W, H, 0x000000U, 0);
    lv_obj_set_style_bg_opa(shade, 150, 0);

    lv_obj_t *sb = box(s, 0, 0, W, TOUCH_SBAR_HEIGHT, 0x141A22U, 14);
    lv_obj_set_style_border_width(sb, 1, 0);
    lv_obj_set_style_border_color(sb, lv_color_hex(0x3A4350U), 0);
    lv_obj_set_style_border_side(sb, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_shadow_width(sb, 8, 0);
    lv_obj_set_style_shadow_color(sb, lv_color_hex(0), 0);
    lv_obj_set_style_shadow_opa(sb, 100, 0);

    char tbuf[16], long_date[32], year_buf[12], short_date[24];
    if (d->time_valid) snprintf(tbuf, sizeof(tbuf), "%02u:%02u", (unsigned)d->hour, (unsigned)d->minute);
    else snprintf(tbuf, sizeof(tbuf), "--:--");
    format_dates(d->date_str, d->wday_str, long_date, sizeof(long_date),
                 year_buf, sizeof(year_buf), short_date, sizeof(short_date));

    label(sb, tbuf, F24, C_TEXT, 12, 6);
    label_right(sb, short_date, F14, C_MUTED, 228, 13);

    lv_obj_t *eth = box(sb, 10, 43, 106, 30, d->eth_up ? 0x1C2930U : 0x1D2430U, 8);
    icon(eth, IC_ETH, 8, 8, 14, d->eth_up ? C_GREEN : C_MUTED);
    label(eth, d->eth_up ? "Ethernet" : "Eth off", F14, d->eth_up ? C_GREEN : C_MUTED, 28, 6);

    lv_obj_t *wf = box(sb, 122, 43, 108, 30, d->wifi_up ? 0x1C2930U : 0x1D2430U, 8);
    icon(wf, IC_WIFI, 7, 8, 14, d->wifi_up ? C_GREEN : C_MUTED);
    label(wf, d->wifi_up ? "Wi-Fi" : "Wi-Fi off", F14, d->wifi_up ? C_GREEN : C_MUTED, 27, 6);

    lv_obj_t *pool = plain(sb, 10, 79, 114, 22);
    icon(pool, IC_POOL, 2, 3, 13, d->pool_connected ? C_GREEN : C_RED);
    label(pool, d->pool_connected ? "Pool OK" : "Pool off", F14,
          d->pool_connected ? C_GREEN : C_RED, 21, 1);

    lv_obj_t *st = plain(sb, 10, 104, 114, 22);
    icon(st, IC_CHIP, 2, 3, 13, d->standby_active ? C_AMBER : C_MUTED);
    label(st, d->standby_active ? "Standby on" : "Standby off", F14,
          d->standby_active ? C_AMBER : C_TEXT, 21, 1);

    uint32_t btn_bg = d->lights_on ? C_COPPER : C_TRACK;
    uint32_t btn_fg = d->lights_on ? 0x241207U : C_MUTED;
    lv_obj_t *btn = box(sb, TOUCH_LIGHT_BTN_X0, TOUCH_LIGHT_BTN_Y0,
                        TOUCH_LIGHT_BTN_X1 - TOUCH_LIGHT_BTN_X0,
                        TOUCH_LIGHT_BTN_Y1 - TOUCH_LIGHT_BTN_Y0, btn_bg, 12);
    icon(btn, IC_BULB, 12, 16, 18, btn_fg);
    label(btn, "Lights", F12, btn_fg, 39, 7);
    label(btn, d->lights_on ? "On" : "Off", F20, btn_fg, 39, 22);

    box(sb, 104, 140, 32, 4, 0x56616FU, 2);
}

/* ---------- Block Found (Hold + Confetti & Details) ---------- */
static void confetti_init(void)
{
    static const uint32_t cols[4] = {C_GOLD, C_COPPER, 0xFFE9ADU, C_GOLD};
    unsigned seed = 17U;
    for (int i = 0; i < NCONF; i++) {
        seed = seed * 1103515245U + 12345U;
        s_parts[i].x = (float)((seed >> 8) % 236U);
        seed = seed * 1103515245U + 12345U;
        s_parts[i].y = (float)((seed >> 8) % 240U);
        s_parts[i].vy = 1.0f + (float)(i % 5) * 0.35f;
        s_parts[i].ph = (float)i * 0.7f;
        s_parts[i].w = 3 + (i % 3);
        s_parts[i].h = 4 + (i % 3) * 2;
        s_parts[i].col = cols[i % 4];
    }
    s_conf_inited = true;
}

static void confetti_draw(lv_event_t *e)
{
    lv_layer_t *l = lv_event_get_layer(e);
    for (int i = 0; i < NCONF; i++) {
        float f = fabsf(cosf(s_parts[i].ph));
        int w = 2 + (int)((float)s_parts[i].w * f);
        if (i % 5 == 0) {
            drect(l, (int)s_parts[i].x, (int)s_parts[i].y, 3, 3, s_parts[i].col, LV_RADIUS_CIRCLE, LV_OPA_COVER);
        } else {
            drect(l, (int)s_parts[i].x, (int)s_parts[i].y, w, s_parts[i].h, s_parts[i].col, 1, 230);
        }
    }
}

static void confetti_step(int frames)
{
    if (!s_conf_inited) confetti_init();
    for (int f = 0; f < frames; f++) {
        for (int i = 0; i < NCONF; i++) {
            s_parts[i].y += s_parts[i].vy;
            s_parts[i].ph += 0.16f;
            s_parts[i].x += 0.45f * sinf(s_parts[i].ph);
            if (s_parts[i].y > 242.0f) s_parts[i].y = -8.0f;
        }
    }
    if (s_conf_obj) lv_obj_invalidate(s_conf_obj);
}

static void update_hold_widgets(uint8_t pct)
{
    if (!s_hold_arc || !s_hold_label || !s_hold_text) return;
    if (pct > 100) pct = 100;
    lv_arc_set_value(s_hold_arc, (int)pct * 10);
    char b[16];
    snprintf(b, sizeof(b), "%u%%", (unsigned)pct);
    lv_label_set_text(s_hold_label, pct > 0 ? b : "Tap");
    lv_label_set_text(s_hold_text, pct >= 100 ? "Dismissed" : (pct > 0 ? "Keep holding" : "for details"));
    lv_obj_update_layout(s_hold_label);
    lv_obj_set_x(s_hold_label, 120 - lv_obj_get_width(s_hold_label) / 2);
    lv_obj_update_layout(s_hold_text);
    lv_obj_set_x(s_hold_text, 120 - lv_obj_get_width(s_hold_text) / 2);
}

static void build_block_hold(const lcd_block_info_t *info, uint8_t hold_pct)
{
    if (!s_conf_inited) confetti_init();
    lv_obj_t *s = reset_root(0x0B0D12U);
    s_conf_obj = plain(s, 0, 0, W, H);
    lv_obj_add_event_cb(s_conf_obj, confetti_draw, LV_EVENT_DRAW_MAIN, NULL);

    lv_obj_t *titlebg = box(s, 15, 7, 210, 33, 0x0B0D12U, 10);
    label_center(titlebg, info->test ? "Block Found (Test)" : "Block Found!", F24, C_GOLD, 105, 2);

    int cx = 120, cy = 116;
    box(s, cx - 66, cy - 66, 132, 132, 0x0B0D12U, LV_RADIUS_CIRCLE);
    s_hold_arc = arc_make(s, cx, cy, 124, 9, 0, 360, 0x302B20U, C_GOLD, (int)hold_pct * 10);
    lv_arc_set_rotation(s_hold_arc, 270);
    lv_obj_t *inner = box(s, cx - 50, cy - 50, 100, 100, 0x181710U, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(inner, 1, 0);
    lv_obj_set_style_border_color(inner, lv_color_hex(0x3A3322U), 0);
    icon(s, IC_CUBE, cx - 10, cy - 39, 20, C_GOLD);
    s_hold_label = label_center(s, "", F28, C_GOLD, cx, cy - 17);
    s_hold_text = label_center(s, "", F12, C_TEXT, cx, cy + 17);
    update_hold_widgets(hold_pct);

    lv_obj_t *icard = card(s, 22, 188, 196, 27);
    lv_obj_set_style_bg_color(icard, lv_color_hex(0x17150FU), 0);
    lv_obj_set_style_border_color(icard, lv_color_hex(0x57482AU), 0);
    char dbuf[24];
    format_diff(info->diff, dbuf, sizeof(dbuf));
    centered_value(icard, dbuf, F14, C_GOLD, "share difficulty", F12, C_MUTED, 97, 4, 5);

    lv_obj_t *hint = box(s, 29, 219, 182, 17, 0x0B0D12U, 4);
    label_center(hint, "Hold 2 s to dismiss", F12, C_TEXT, 91, 0);
    s_hold_last_diff = info->diff;
}

static void build_block_details(const lcd_block_info_t *info)
{
    lv_obj_t *s = reset_root(C_BG);
    icon(s, IC_CUBE, 11, 6, 16, C_GOLD);
    label(s, info->test ? "Block Found (Test)" : "Block Found!", F16, C_GOLD, 33, 3);

    lv_obj_t *c = card(s, 8, 30, 224, 64);
    lv_obj_set_style_bg_color(c, lv_color_hex(0x292315U), 0);
    lv_obj_set_style_border_color(c, lv_color_hex(C_GOLD), 0);
    lv_obj_set_style_border_opa(c, LV_OPA_70, 0);
    label_center(c, "Share difficulty", F12, 0xC8B995U, 111, 4);
    char dval[24], dunit[8];
    format_diff_split(info->diff, dval, sizeof(dval), dunit, sizeof(dunit));
    centered_value(c, dval, F32, C_GOLD, dunit[0] ? dunit : NULL, F20, C_GOLD, 111, 21, 3);

    lv_obj_t *p = card(s, 8, 100, 224, 40);
    icon(p, IC_POOL, 9, 12, 16, C_COPPER);
    label(p, "Pool", F12, C_MUTED, 34, 2);
    lv_obj_t *pl = label(p, info->pool[0] ? info->pool : "Unknown pool", F14, C_TEXT, 34, 18);
    lv_obj_set_width(pl, 182);
    lv_label_set_long_mode(pl, LV_LABEL_LONG_DOT);

    /* Parse "YYYY-MM-DD HH:MM" or fallback */
    char time_hm[16] = "--:--";
    char found_on[40] = "";
    int y = 0, mo = 0, day = 0, hh = 0, mm = 0;
    if (info->when[0] && sscanf(info->when, "%d-%d-%d %d:%d", &y, &mo, &day, &hh, &mm) == 5 &&
        mo >= 1 && mo <= 12) {
        snprintf(time_hm, sizeof(time_hm), "%02d:%02d", hh, mm);
        snprintf(found_on, sizeof(found_on), "Found on %d %s %04d", day, month_short(mo), y);
    } else if (info->when[0]) {
        snprintf(time_hm, sizeof(time_hm), "%.5s", info->when);
        snprintf(found_on, sizeof(found_on), "Found %s", info->when);
    }

    lv_obj_t *tm = card(s, 8, 146, 139, 45);
    icon(tm, IC_CLOCK, 8, 15, 15, C_COPPER);
    label(tm, "Time", F12, C_MUTED, 31, 3);
    label(tm, time_hm, F20, C_TEXT, 31, 18);

    lv_obj_t *lt = card(s, 153, 146, 79, 45);
    label_center(lt, "Blocks", F12, C_MUTED, 38, 3);
    char lbuf[16];
    snprintf(lbuf, sizeof(lbuf), "%lu", (unsigned long)info->lifetime);
    label_center(lt, lbuf, F20, C_GREEN, 38, 18);

    if (found_on[0]) label_center(s, found_on, F12, C_MUTED, 120, 196);
    label_center(s, "Tap back  |  Hold 2 s to dismiss", F12, C_TEXT, 120, 217);
}

/* ---------- Public API ---------- */
void lcd_ui_lvgl_init(void)
{
    s_kind = SCR_NONE;
    s_last_block_tick = -1;
    confetti_init();
}

/* ---------- Chip health ---------- */
static void build_chips(lv_obj_t *s, const lcd_page_data_t *d)
{
    char buf[40];
    int off_count = 0;
    for (int c = 0; c < 2; c++)
        for (int i = 0; i < 3; i++) if (d->ch_state[c][i] == 0) off_count++;
    if (d->ch_weak_count) snprintf(buf, sizeof(buf), "%u weak", (unsigned)d->ch_weak_count);
    else if (off_count == 6) snprintf(buf, sizeof(buf), "Off");
    else snprintf(buf, sizeof(buf), "OK");
    pg_header(s, IC_CHIP, "Chip health", buf, d->ch_weak_count ? C_RED : off_count == 6 ? C_MUTED : C_GREEN);
    label(s, "Chip", F12, C_MUTED, 12, 30);
    label(s, "TH/s", F12, C_MUTED, 62, 30);
    label(s, "vs brd", F12, C_MUTED, 112, 30);
    label(s, "MHz", F12, C_MUTED, 160, 30);
    label(s, "Tune", F12, C_MUTED, 198, 30);
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < 3; i++) {
            int y = 48 + (c * 3 + i) * 28;
            bool weak = d->ch_state[c][i] == 3;
            bool off = d->ch_state[c][i] == 0;
            lv_obj_t *row = box(s, 6, y, 228, 25, weak ? 0x3A1512U : C_CARD, 6);
            if (weak) {
                lv_obj_set_style_border_width(row, 1, 0);
                lv_obj_set_style_border_color(row, lv_color_hex(C_RED), 0);
            }
            uint32_t col = weak ? C_RED : off ? C_MUTED : C_TEXT;
            snprintf(buf, sizeof(buf), "B%d.%d", c, i);
            label(row, buf, F14, col, 6, 3);
            if (off) {
                label(row, "off", F14, C_MUTED, 58, 3);
                continue;
            }
            snprintf(buf, sizeof(buf), "%.2f", d->ch_ths[c][i]);
            label(row, buf, F14, col, 56, 3);
            if (d->ch_state[c][i] == 1) snprintf(buf, sizeof(buf), "...");
            else snprintf(buf, sizeof(buf), "%u%%", (unsigned)d->ch_ratio_pct[c][i]);
            label(row, buf, F14, weak ? C_RED : C_TEXT, 108, 3);
            snprintf(buf, sizeof(buf), "%u", (unsigned)d->ch_freq_mhz[c][i]);
            label(row, buf, F14, C_TEXT, 156, 3);
            label(row, d->ch_manual[c][i] ? "man." : "def.", F12, d->ch_manual[c][i] ? C_AMBER : C_MUTED, 196, 4);
        }
    }
    dots(s, LCD_PAGE_CHIPS, LCD_PAGE_COUNT);
}

void lcd_ui_lvgl_invalidate(void)
{
    s_kind = SCR_NONE;
    s_last_block_tick = -1;
}

void lcd_ui_lvgl_show_page(lcd_page_t page, bool status_bar_open, const lcd_page_data_t *d)
{
    if (!d) return;
    lv_obj_t *s = reset_root(C_BG);
    switch (page) {
    case LCD_PAGE_BOARD0:  build_board(s, 0, d); break;
    case LCD_PAGE_BOARD1:  build_board(s, 1, d); break;
    case LCD_PAGE_POOL:    build_pool(s, d); break;
    case LCD_PAGE_FANS:    build_fans(s, d); break;
    case LCD_PAGE_NETWORK: build_network(s, d); break;
    case LCD_PAGE_CLOCK:   build_clock(s, d); break;
    case LCD_PAGE_CHIPS:   build_chips(s, d); break;
    case LCD_PAGE_OVERVIEW:
    default:               build_overview(s, d); break;
    }
    if (status_bar_open) add_status_bar(s, d);
    s_kind = SCR_PAGE;
}

void lcd_ui_lvgl_show_block(int tick, const lcd_block_info_t *info, bool show_details, uint8_t hold_pct)
{
    if (!info) return;
    if (show_details) {
        build_block_details(info);
        s_kind = SCR_BLOCK_DETAILS;
        return;
    }
    if (s_kind == SCR_BLOCK_HOLD && s_hold_arc != NULL && info->diff == s_hold_last_diff) {
        int dt = (s_last_block_tick >= 0 && tick > s_last_block_tick) ? (tick - s_last_block_tick) : 1;
        if (dt > 6) dt = 6;
        confetti_step(dt);
        update_hold_widgets(hold_pct);
        s_last_block_tick = tick;
        return;
    }
    build_block_hold(info, hold_pct);
    s_kind = SCR_BLOCK_HOLD;
    s_last_block_tick = tick;
}


/* safe start screen: banner + hold-to-confirm Start hashing button. */
void lcd_ui_lvgl_show_safe_start(const char *reason, const char *ip, uint8_t hold_pct, bool starting)
{
    lv_obj_t *s = reset_root(C_BG);
    lv_obj_t *ban = box(s, 8, 8, 224, 34, 0x3A2A08U, 8);
    lv_obj_set_style_border_width(ban, 1, 0);
    lv_obj_set_style_border_color(ban, lv_color_hex(0xE0A526U), 0);
    label_center(s, "Safe start: hashing off", F16, 0xF2C14EU, 120, 16);

    label_center(s, "Hash boards unpowered", F14, C_TEXT, 120, 52);
    label_center(s, "Fans 40%  -  network and web OK", F12, C_MUTED, 120, 72);
    if (reason && reason[0]) {
        lv_obj_t *r = label_center(s, reason, F12, 0xC9A24AU, 120, 88);
        lv_obj_set_width(r, 224);
        lv_label_set_long_mode(r, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_x(r, 8);
    }
    char ib[40];
    if (ip && ip[0]) snprintf(ib, sizeof(ib), "Web: http://%s", ip);
    else snprintf(ib, sizeof(ib), "Waiting for network");
    label_center(s, ib, F12, C_TEXT, 120, 124);

    lv_obj_t *btn = box(s, 24, 150, 192, 56, starting ? 0x2E5A3AU : 0x1F7A3AU, 12);
    if (hold_pct > 0 && !starting) {
        int w = 192 * (hold_pct > 100 ? 100 : hold_pct) / 100;
        if (w > 0) box(btn, 0, 0, w, 56, 0x3DBE63U, 12);
    }
    label_center(s, starting ? "Starting in Eco..." : "Start hashing", F20, 0xFFFFFFU, 120, 158);
    if (!starting) label_center(s, hold_pct > 0 ? "Keep holding..." : "Hold 2 s to confirm", F12, 0xCFEFD8U, 120, 184);
    label_center(s, "Costean OS safe start", F12, C_MUTED, 120, 216);
    s_kind = SCR_SAFE_START;
}

void lcd_ui_lvgl_show_standby(const char *until, const char *reason)
{
    lv_obj_t *s = reset_root(0x07090CU);
    lv_obj_t *ring = box(s, 88, 30, 64, 64, 0x07090CU, LV_RADIUS_CIRCLE);
    lv_obj_set_style_border_width(ring, 1, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0x202A37U), 0);
    icon(s, IC_MOON, 104, 46, 32, 0x596779U);
    label_center(s, "Standby", F32, 0x7A8798U, 120, 106);

    char ubuf[40];
    if (until && until[0]) snprintf(ubuf, sizeof(ubuf), "Resumes at %s", until);
    else snprintf(ubuf, sizeof(ubuf), "Manual standby");
    label_center(s, ubuf, F16, 0x627082U, 120, 151);

    if (reason && reason[0]) {
        label_center(s, reason, F12, 0x4B5767U, 120, 176);
    }
    label_center(s, "Tap to wake", F12, 0x4B5767U, 120, 211);
    s_kind = SCR_STANDBY;
}

void lcd_ui_lvgl_show_setup(const lcd_setup_view_t *v)
{
    if (!v) return;
    lv_obj_t *s = reset_root(C_BG);
    icon(s, v->step2 ? IC_HOME : IC_WIFI, 10, 7, 15, C_COPPER);
    label(s, v->step2 ? "Open setup page" : "Join setup Wi-Fi", F16, C_TEXT, 30, 4);
    label_right(s, v->step2 ? "2/2" : "1/2", F12, C_COPPER, 231, 7);

    char payload[80];
    if (!v->step2) {
        const char *ssid = v->ssid[0] ? v->ssid : "Costean_0000";
        setup_wifi_qr_text(ssid, payload, sizeof(payload));
        qr_make(s, payload, 26, 186);
        label_center(s, ssid, F20, C_COPPER, 120, 213);
    } else {
        snprintf(payload, sizeof(payload), "http://%s", SETUP_AP_IP);
        qr_make(s, payload, 28, 165);
        label_center(s, SETUP_AP_IP, F20, C_COPPER, 120, 194);
        if (v->phone_ip[0]) {
            char pbuf[48];
            snprintf(pbuf, sizeof(pbuf), "Phone connected: %s", v->phone_ip);
            label_center(s, pbuf, F12, C_GREEN, 120, 222);
        } else {
            label_center(s, "Scan to open Wi-Fi setup", F12, C_MUTED, 120, 222);
        }
    }
    s_kind = SCR_SETUP;
}

void lcd_ui_lvgl_show_connected(const char *ip, bool ethernet)
{
    lv_obj_t *s = reset_root(C_BG);
    pg_header(s, ethernet ? IC_ETH : IC_WIFI, "Connected", ethernet ? "Ethernet" : "Wi-Fi", C_GREEN);
    if (ip && ip[0]) {
        char url[48];
        snprintf(url, sizeof(url), "http://%s/", ip);
        qr_make(s, url, 27, 165);
        label_center(s, ip, F20, C_TEXT, 120, 192);
        label_center(s, "Scan to open dashboard", F12, C_MUTED, 120, 215);
    } else {
        label_center(s, "Network connected", F20, C_TEXT, 120, 110);
    }
    s_kind = SCR_CONNECTED;
}
