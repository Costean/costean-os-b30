#include "bm1373_core.h"
#include <string.h>
#include <math.h>

uint8_t bm1373_crc5(const uint8_t *data, size_t bit_len)
{
    uint8_t crc = 0x1F;
    for (size_t i = 0; i < bit_len; i++) {
        uint8_t bit = (data[i >> 3] >> (7 - (i & 7))) & 1U;
        uint8_t fb = ((crc >> 4) & 1U) ^ bit;
        crc = (uint8_t)((crc << 1) & 0x1F);
        if (fb) crc ^= 0x05; /* x^5 + x^2 + 1 */
    }
    return crc & 0x1F;
}

uint16_t bm1373_crc16(const uint8_t *data, size_t byte_len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < byte_len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000) crc = (uint16_t)((crc << 1) ^ 0x1021);
            else crc <<= 1;
        }
    }
    return crc;
}

size_t bm1373_build_cmd(uint8_t header, const uint8_t *payload, size_t payload_len,
                        uint8_t *out, size_t out_cap)
{
    size_t total = payload_len + 5; /* 55 AA + hdr + len + payload + crc5 */
    if (!out || out_cap < total || payload_len > 64) return 0;

    out[0] = 0x55;
    out[1] = 0xAA;
    out[2] = header;
    out[3] = (uint8_t)(payload_len + 3); /* hdr + len + payload + crc5 */
    if (payload_len > 0 && payload) {
        memcpy(out + 4, payload, payload_len);
    }
    out[total - 1] = bm1373_crc5(out + 2, (payload_len + 2) * 8);
    return total;
}

static void put_le32(uint8_t *dst, uint32_t v)
{
    dst[0] = (uint8_t)(v & 0xFF);
    dst[1] = (uint8_t)((v >> 8) & 0xFF);
    dst[2] = (uint8_t)((v >> 16) & 0xFF);
    dst[3] = (uint8_t)((v >> 24) & 0xFF);
}

size_t bm1373_build_job(const bm1373_job_t *job, uint8_t *out, size_t out_cap)
{
    /* Full-header work packet: 55 AA + 0x21 + len(0x52) + job_id(1) + num_mid(1) + start_nonce(4) +
     * nbits(4) + ntime(4) + merkle_root(32) + prev_hash(32) + version(4) + crc16(2) = 88 bytes */
    const size_t body_len = 82;
    const size_t total = 2 + 2 + body_len + 2; /* 88 bytes */
    if (!job || !out || out_cap < total) return 0;

    out[0] = 0x55;
    out[1] = 0xAA;
    out[2] = BM1373_TYPE_JOB | 0x01;
    out[3] = (uint8_t)(body_len + 4);
    out[4] = job->job_id;
    out[5] = 0x01; /* 1 midstate / full-header mode */
    put_le32(out + 6, 0x00000000); /* starting nonce */
    put_le32(out + 10, job->nbits);
    put_le32(out + 14, job->ntime);
    memcpy(out + 18, job->merkle_root, 32);
    memcpy(out + 50, job->prev_block_hash, 32);
    put_le32(out + 82, job->version);

    uint16_t crc = bm1373_crc16(out + 2, 2 + body_len);
    out[total - 2] = (uint8_t)(crc >> 8);
    out[total - 1] = (uint8_t)(crc & 0xFF);
    return total;
}

bool bm1373_parse_rx(const uint8_t frame[11], bm1373_rx_frame_t *out)
{
    if (!frame || !out) return false;
    if (frame[0] != 0xAA || frame[1] != 0x55) return false;

    uint8_t expected_crc = bm1373_crc5(frame + 2, 8 * 8);
    uint8_t got_crc = frame[10] & 0x1F;
    if (got_crc != expected_crc) return false;

    memset(out, 0, sizeof(*out));
    out->is_job = ((frame[10] & 0x80) != 0);
    if (out->is_job) {
        out->nonce = ((uint32_t)frame[2]) |
                     ((uint32_t)frame[3] << 8) |
                     ((uint32_t)frame[4] << 16) |
                     ((uint32_t)frame[5] << 24);
        out->midstate_num = frame[6];
        out->job_id = frame[7];
        out->version_bits = (uint16_t)(((uint16_t)frame[8] << 8) | frame[9]);
    } else {
        out->reg_val = ((uint32_t)frame[2] << 24) |
                       ((uint32_t)frame[3] << 16) |
                       ((uint32_t)frame[4] << 8) |
                       ((uint32_t)frame[5]);
        out->chip_addr = frame[6];
        out->reg_addr = frame[7];
    }
    return true;
}

float bm1373_calc_pll(float target_mhz, uint32_t *pll_reg_out)
{
    /* 25 MHz crystal: f_out = 25 * fb_div / (ref_div * post_div1 * post_div2)
     * VCO range 2000..3200 MHz for BM137x family */
    float best_err = 1e9f;
    float best_freq = target_mhz;
    uint32_t best_reg = 0x50000111;

    for (int ref = 1; ref <= 2; ref++) {
        for (int p1 = 1; p1 <= 7; p1++) {
            for (int p2 = 1; p2 <= p1; p2++) {
                float fb_f = target_mhz * (float)(ref * p1 * p2) / 25.0f;
                int fb = (int)lrintf(fb_f);
                if (fb < 40 || fb > 240) continue;
                float vco = 25.0f * (float)fb / (float)ref;
                if (vco < 2000.0f || vco > 3200.0f) continue;
                float f = vco / (float)(p1 * p2);
                float err = fabsf(f - target_mhz);
                if (err < best_err) {
                    best_err = err;
                    best_freq = f;
                    uint8_t flag = (vco > 2400.0f) ? 0x50 : 0x40;
                    best_reg = ((uint32_t)flag << 24) |
                               ((uint32_t)(fb & 0xFF) << 16) |
                               ((uint32_t)(ref & 0x3F) << 8) |
                               ((uint32_t)((p1 - 1) & 0x07) << 4) |
                               ((uint32_t)((p2 - 1) & 0x07));
                }
            }
        }
    }
    if (pll_reg_out) *pll_reg_out = best_reg;
    return best_freq;
}

int bm1373_nonce_chip_index(uint32_t nonce_le, uint8_t chips_on_chain)
{
    if (chips_on_chain == 0) return 0;
    uint32_t be = ((nonce_le & 0x000000FFU) << 24) | ((nonce_le & 0x0000FF00U) << 8) |
                  ((nonce_le & 0x00FF0000U) >> 8)  | ((nonce_le & 0xFF000000U) >> 24);
    uint8_t field = (uint8_t)((be >> 17) & 0xFFU);
    unsigned interval = 256U / chips_on_chain;
    if (interval == 0) interval = 1;
    int idx = (int)(field / interval);
    if (idx >= chips_on_chain) idx = chips_on_chain - 1;
    return idx;
}
