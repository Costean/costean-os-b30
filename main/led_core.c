/* Costean OS B30: ARGB LED strip effect engine (pure C, host-testable). */
#include "led_core.h"
#include <math.h>
#include <string.h>
#include <strings.h>

void led_core_defaults(b30_led_cfg_t *cfg)
{
    if (!cfg) return;
    memset(cfg, 0, sizeof(*cfg));
    for (int i = 0; i < B30_LED_CHANNELS; i++) {
        cfg->ch[i].enabled = true;
        cfg->ch[i].effect = LED_FX_STATUS;
        cfg->ch[i].r = 238; /* Costean copper */
        cfg->ch[i].g = 138;
        cfg->ch[i].b = 76;
        cfg->ch[i].brightness = 50;
    }
    cfg->off_in_standby = true;
    cfg->quiet_enabled = false;
    cfg->quiet_start_min = 22 * 60; /* 22:00 */
    cfg->quiet_end_min = 7 * 60;    /* 07:00 */
}

void led_core_clamp(b30_led_cfg_t *cfg)
{
    if (!cfg) return;
    for (int i = 0; i < B30_LED_CHANNELS; i++) {
        if (cfg->ch[i].effect > LED_FX_STATUS) cfg->ch[i].effect = LED_FX_STATUS;
        if (cfg->ch[i].brightness > 100) cfg->ch[i].brightness = 100;
    }
    if (cfg->quiet_start_min >= 1440) cfg->quiet_start_min = 22 * 60;
    if (cfg->quiet_end_min >= 1440) cfg->quiet_end_min = 7 * 60;
}

const char *led_core_effect_name(uint8_t fx)
{
    switch (fx) {
        case LED_FX_OFF:       return "off";
        case LED_FX_SOLID:     return "solid";
        case LED_FX_BREATHING: return "breathing";
        case LED_FX_RAINBOW:   return "rainbow";
        case LED_FX_STATUS:    return "status";
        default:               return "status";
    }
}

uint8_t led_core_effect_from_str(const char *s)
{
    if (!s) return LED_FX_STATUS;
    if (strcasecmp(s, "off") == 0) return LED_FX_OFF;
    if (strcasecmp(s, "solid") == 0) return LED_FX_SOLID;
    if (strcasecmp(s, "breathing") == 0 || strcasecmp(s, "breathe") == 0) return LED_FX_BREATHING;
    if (strcasecmp(s, "rainbow") == 0) return LED_FX_RAINBOW;
    if (strcasecmp(s, "status") == 0) return LED_FX_STATUS;
    return LED_FX_STATUS;
}

bool led_core_in_quiet_hours(uint16_t local_min, uint16_t start_min, uint16_t end_min)
{
    local_min %= 1440;
    start_min %= 1440;
    end_min %= 1440;
    if (start_min == end_min) return false;
    if (start_min < end_min) {
        return local_min >= start_min && local_min < end_min;
    }
    /* Wraps across midnight, e.g. 22:00..07:00 */
    return local_min >= start_min || local_min < end_min;
}

uint8_t led_core_effective_scale(uint8_t user_pct)
{
    if (user_pct > 100) user_pct = 100;
    /* Map 0..100 user % into 0..B30_LED_MAX_BRIGHTNESS % of 255. */
    uint32_t eff = ((uint32_t)user_pct * (uint32_t)B30_LED_MAX_BRIGHTNESS * 255U + 5000U) / 10000U;
    if (eff > 255U) eff = 255U;
    return (uint8_t)eff;
}

static b30_rgb_t hsv_to_rgb(uint16_t hue_deg, uint8_t sat, uint8_t val)
{
    uint16_t h = hue_deg % 360U;
    uint16_t region = h / 60U;
    uint16_t rem = (uint16_t)(((h % 60U) * 255U) / 60U);
    uint8_t p = (uint8_t)(((uint16_t)val * (255U - sat)) / 255U);
    uint8_t q = (uint8_t)(((uint16_t)val * (255U - (((uint16_t)sat * rem) / 255U))) / 255U);
    uint8_t t = (uint8_t)(((uint16_t)val * (255U - (((uint16_t)sat * (255U - rem)) / 255U))) / 255U);
    b30_rgb_t c = {0, 0, 0};
    switch (region) {
        case 0: c.r = val; c.g = t;   c.b = p;   break;
        case 1: c.r = q;   c.g = val; c.b = p;   break;
        case 2: c.r = p;   c.g = val; c.b = t;   break;
        case 3: c.r = p;   c.g = q;   c.b = val; break;
        case 4: c.r = t;   c.g = p;   c.b = val; break;
        default:c.r = val; c.g = p;   c.b = q;   break;
    }
    return c;
}

static inline uint8_t scale8(uint8_t v, uint8_t scale)
{
    return (uint8_t)(((uint16_t)v * (uint16_t)scale + 127U) / 255U);
}

static void apply_power_cap(b30_rgb_t *out, int count)
{
    if (count <= 0) return;
    uint32_t sum = 0;
    for (int i = 0; i < count; i++) {
        sum += (uint32_t)out[i].r + (uint32_t)out[i].g + (uint32_t)out[i].b;
    }
    uint32_t budget = (uint32_t)count * 180U;
    if (budget > B30_LED_POWER_BUDGET_SUM) budget = B30_LED_POWER_BUDGET_SUM;
    if (sum > budget && sum > 0) {
        for (int i = 0; i < count; i++) {
            out[i].r = (uint8_t)(((uint32_t)out[i].r * budget) / sum);
            out[i].g = (uint8_t)(((uint32_t)out[i].g * budget) / sum);
            out[i].b = (uint8_t)(((uint32_t)out[i].b * budget) / sum);
        }
    }
}

const char *led_core_live_state(const b30_led_cfg_t *cfg, int ch_idx, const b30_led_status_t *st)
{
    if (!cfg || ch_idx < 0 || ch_idx >= B30_LED_CHANNELS) return "Off";
    const b30_led_ch_cfg_t *ch = &cfg->ch[ch_idx];
    if (!ch->enabled || ch->effect == LED_FX_OFF || ch->brightness == 0) return "Off";
    if (st && st->block_found) return "Block Found!";
    if (st && st->standby && cfg->off_in_standby) return "Standby (off)";
    if (st && cfg->quiet_enabled && st->time_valid &&
        led_core_in_quiet_hours(st->local_min, cfg->quiet_start_min, cfg->quiet_end_min)) {
        return "Quiet hours";
    }
    if (ch->effect == LED_FX_STATUS && st) {
        if (st->fault || st->overheat) return "Fault / Hot";
        if (st->standby) return "Standby";
        if (!st->pool_connected) return "Pool offline";
        return st->hashing ? "Hashing" : "Idle";
    }
    switch (ch->effect) {
        case LED_FX_SOLID:     return "Solid";
        case LED_FX_BREATHING: return "Breathing";
        case LED_FX_RAINBOW:   return "Rainbow";
        default:               return "Status";
    }
}

void led_core_render(const b30_led_cfg_t *cfg, int ch_idx, const b30_led_status_t *st,
                     uint32_t now_ms, b30_rgb_t *out, int count)
{
    if (!out || count <= 0) return;
    memset(out, 0, (size_t)count * sizeof(b30_rgb_t));
    if (!cfg || ch_idx < 0 || ch_idx >= B30_LED_CHANNELS) return;

    const b30_led_ch_cfg_t *ch = &cfg->ch[ch_idx];
    if (!ch->enabled || ch->effect == LED_FX_OFF || ch->brightness == 0) return;

    uint8_t master = led_core_effective_scale(ch->brightness);

    /* Block Found celebration overrides quiet hours & standby so you never miss a block! */
    if (st && st->block_found) {
        uint8_t celeb_scale = master < 110 ? 110 : master; /* ensure visible celebration */
        uint32_t phase = (now_ms / 45U);
        for (int i = 0; i < count; i++) {
            int pos = (int)((phase + (uint32_t)i * 3U) % 16U);
            b30_rgb_t base;
            if (pos == 0 || pos == 1) {
                /* Bright white-gold sparkle */
                base.r = 255; base.g = 240; base.b = 170;
            } else if (pos < 6) {
                /* Rich gold */
                base.r = 255; base.g = 198; base.b = 64;
            } else {
                /* Warm Costean copper */
                base.r = 238; base.g = 116; base.b = 42;
            }
            out[i].r = scale8(base.r, celeb_scale);
            out[i].g = scale8(base.g, celeb_scale);
            out[i].b = scale8(base.b, celeb_scale);
        }
        apply_power_cap(out, count);
        return;
    }

    /* Standby suppression */
    if (st && st->standby && cfg->off_in_standby) return;

    /* Quiet hours suppression (only when clock is valid) */
    if (st && cfg->quiet_enabled && st->time_valid &&
        led_core_in_quiet_hours(st->local_min, cfg->quiet_start_min, cfg->quiet_end_min)) {
        return;
    }

    if (ch->effect == LED_FX_SOLID) {
        b30_rgb_t c = { scale8(ch->r, master), scale8(ch->g, master), scale8(ch->b, master) };
        for (int i = 0; i < count; i++) out[i] = c;
    } else if (ch->effect == LED_FX_BREATHING) {
        /* 3.6-second smooth cosine breathing between 10% and 100% of master */
        float rad = ((float)(now_ms % 3600U) / 3600.0f) * 6.2831853f;
        float wave = 0.5f - 0.5f * cosf(rad); /* 0..1 */
        uint8_t br = (uint8_t)((0.10f + 0.90f * wave) * (float)master);
        b30_rgb_t c = { scale8(ch->r, br), scale8(ch->g, br), scale8(ch->b, br) };
        for (int i = 0; i < count; i++) out[i] = c;
    } else if (ch->effect == LED_FX_RAINBOW) {
        uint16_t base_hue = (uint16_t)((now_ms / 18U) % 360U);
        for (int i = 0; i < count; i++) {
            uint16_t hue = (uint16_t)((base_hue + (uint32_t)i * 360U / (uint32_t)count) % 360U);
            out[i] = hsv_to_rgb(hue, 255, master);
        }
    } else {
        /* LED_FX_STATUS */
        b30_rgb_t base = { 32, 224, 104 }; /* healthy green */
        uint8_t br = master;
        if (st && (st->fault || st->overheat)) {
            /* Fast alert pulse red */
            base.r = 255; base.g = 32; base.b = 16;
            bool hi = ((now_ms / 300U) % 2U) == 0;
            br = hi ? master : (uint8_t)(master / 4U);
        } else if (st && st->standby) {
            /* Calm amber in standby (when off_in_standby is false) */
            base.r = 255; base.g = 168; base.b = 32;
            br = (uint8_t)(master / 2U);
        } else if (st && !st->pool_connected) {
            /* Blinking amber-orange when pool is down */
            base.r = 255; base.g = 110; base.b = 16;
            bool on = ((now_ms / 500U) % 2U) == 0;
            br = on ? master : 0;
        } else {
            /* Gentle living green shimmer while hashing */
            float rad = ((float)(now_ms % 4000U) / 4000.0f) * 6.2831853f;
            float wave = 0.80f + 0.20f * (0.5f - 0.5f * cosf(rad));
            br = (uint8_t)((float)master * wave);
        }
        b30_rgb_t c = { scale8(base.r, br), scale8(base.g, br), scale8(base.b, br) };
        for (int i = 0; i < count; i++) out[i] = c;
    }

    apply_power_cap(out, count);
}
