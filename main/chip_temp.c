#include "chip_temp.h"
#include <string.h>
#include <math.h>

static const uint32_t k_stages[CHIP_TEMP_STAGES] = {
    0x40020000U, 0x60020000U, 0x61020000U, 0x70020000U
};

bool chip_temp_decode(uint32_t raw, float *out_c)
{
    if (!out_c) return false;
    if ((raw & 0x80000000U) == 0 || (raw & 0x40000000U) != 0) return false;
    double c = (double)(raw & 0xFFFFU) * 683.254 / 4096.0 - 289.18;
    if (c < -20.0 || c > 150.0) return false;
    *out_c = (float)c;
    return true;
}

int chip_temp_index(uint8_t address)
{
    if (address % B30_CHIP_ADDR_STRIDE != 0) return -1;
    int idx = address / B30_CHIP_ADDR_STRIDE;
    return idx < B30_CHIPS_PER_CHAIN ? idx : -1;
}

size_t chip_temp_build_write(uint8_t address, int stage, uint8_t *out, size_t cap)
{
    if (stage < 0 || stage >= CHIP_TEMP_STAGES || chip_temp_index(address) < 0) return 0;
    uint32_t v = k_stages[stage];
    uint8_t p[6] = { address, BM1373_REG_TEMP_CTRL,
                     (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v };
    return bm1373_build_cmd(BM1373_TYPE_CMD | BM1373_GROUP_SINGLE | BM1373_CMD_WRITE, p, sizeof(p), out, cap);
}

size_t chip_temp_build_read(uint8_t address, uint8_t *out, size_t cap)
{
    if (chip_temp_index(address) < 0) return 0;
    uint8_t p[2] = { address, BM1373_REG_TEMP_DATA };
    return bm1373_build_cmd(BM1373_TYPE_CMD | BM1373_GROUP_SINGLE | BM1373_CMD_READ, p, sizeof(p), out, cap);
}

void chip_temp_clear(chip_temp_chain_t *t)
{
    memset(t->chip, 0, sizeof(t->chip));
    t->generation++;
}

void chip_temp_set_rail(chip_temp_chain_t *t, bool on)
{
    if (t->rail_on != on) {
        chip_temp_clear(t);
        t->rail_on = on;
    }
}

void chip_temp_set_active(chip_temp_chain_t *t, bool active)
{
    chip_temp_clear(t);
    t->active = active;
}

bool chip_temp_receive(chip_temp_chain_t *t, const bm1373_rx_frame_t *fr, int64_t now_us)
{
    if (!t || !fr || fr->is_job || fr->reg_addr != BM1373_REG_TEMP_DATA) return false;
    if (!t->rail_on || !t->active) return false;
    int i = chip_temp_index(fr->chip_addr);
    if (i < 0) return false;
    chip_temp_chip_t *ch = &t->chip[i];
    if (!ch->awaiting) return false;
    float c;
    if (!chip_temp_decode(fr->reg_val, &c)) return false;
    ch->awaiting = false;
    if (ch->count && now_us - ch->last_us > CHIP_TEMP_STALE_US) {
        ch->count = 0;
        ch->next = 0;
    }
    ch->samples[ch->next] = c;
    ch->next = (uint8_t)((ch->next + 1) % 3);
    if (ch->count < 3) ch->count++;
    ch->latest = c;
    ch->last_us = now_us;
    t->seq++;
    return true;
}

static float median(const chip_temp_chip_t *ch)
{
    if (ch->count == 1) return ch->samples[0];
    if (ch->count == 2) return (ch->samples[0] + ch->samples[1]) * 0.5f;
    float a = ch->samples[0], b = ch->samples[1], c = ch->samples[2], t;
    if (a > b) { t = a; a = b; b = t; }
    if (b > c) { t = b; b = c; c = t; }
    if (a > b) { t = a; a = b; b = t; }
    return b;
}

void chip_temp_view(chip_temp_chain_t *t, int64_t now_us, chip_temp_view_t *out)
{
    memset(out, 0, sizeof(*out));
    out->seq = t->seq;
    for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
        chip_temp_chip_t *ch = &t->chip[i];
        if (ch->count && now_us - ch->last_us > CHIP_TEMP_STALE_US) {
            ch->count = 0;
            ch->next = 0;
        }
        if (!t->rail_on || !t->active || ch->count == 0) continue;
        float m = median(ch);
        out->chip_valid[i] = true;
        out->display_c[i] = m;
        if (!out->valid) {
            out->max_c = ch->latest;
            out->display_max_c = m;
            out->valid = true;
        } else {
            if (ch->latest > out->max_c) out->max_c = ch->latest;
            if (m > out->display_max_c) out->display_max_c = m;
        }
    }
}

bool chip_temp_poll(const chip_temp_io_t *io)
{
    if (!io) return false;
    bool sent = false;
    for (int stage = 0; stage < CHIP_TEMP_STAGES; stage++) {
        bool any = false;
        for (int c = 0; c < B30_CHAIN_COUNT; c++) {
            for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
                if (!io->enabled(io->ctx, c)) break;
                uint8_t pkt[11];
                size_t n = chip_temp_build_write((uint8_t)(i * B30_CHIP_ADDR_STRIDE), stage, pkt, sizeof(pkt));
                io->send(io->ctx, c, pkt, n);
                any = true;
            }
        }
        if (!any) return sent;
        sent = true;
        io->wait_ms(io->ctx, CHIP_TEMP_WAIT_MS);
    }
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            if (!io->enabled(io->ctx, c)) break;
            uint8_t pkt[7];
            size_t n = chip_temp_build_read((uint8_t)(i * B30_CHIP_ADDR_STRIDE), pkt, sizeof(pkt));
            io->expect(io->ctx, c, i);
            io->send(io->ctx, c, pkt, n);
        }
    }
    return sent;
}

bool chip_temp_debounce(chip_temp_debounce_t *d, bool valid, float max_c)
{
    if (!valid || !isfinite(max_c) || max_c < B30_MAX_CHIP_TEMP_C) {
        d->over_count = 0;
        return false;
    }
    if (d->over_count < 2) d->over_count++;
    return d->over_count >= 2;
}

float chip_temp_fan_input(bool valid, float max_c, float board_c)
{
    return valid ? max_c : board_c;
}

chip_temp_event_t chip_temp_event(chip_temp_log_t *l, bool rail_on, bool valid, int64_t boot_us)
{
    if (valid) {
        if (!l->first_logged) {
            l->first_logged = true;
            return CHIP_TEMP_LOG_FIRST;
        }
        return CHIP_TEMP_LOG_NONE;
    }
    /* Rails off in standby: no chip data is expected. */
    if (rail_on && boot_us >= CHIP_TEMP_GRACE_US && !l->missing_logged) {
        l->missing_logged = true;
        return CHIP_TEMP_LOG_MISSING;
    }
    return CHIP_TEMP_LOG_NONE;
}
