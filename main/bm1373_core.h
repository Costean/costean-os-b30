#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* ============================================================================
 * Pure C BM1373 Protocol Core (CRC5, CRC16, PLL, Command & Job Framing)
 * Host-testable with zero ESP-IDF dependencies.
 * ============================================================================ */

#define BM1373_CHIP_ID_1373       0x1373
#define BM1373_CHIP_ID_1372       0x1372

#define BM1373_REG_CHIP_ADDR      0x00
#define BM1373_REG_PLL0_PARAM     0x08
#define BM1373_REG_HASH_COUNT     0x10
#define BM1373_REG_TICKET_MASK    0x14
#define BM1373_REG_MISC_CTRL      0x18
#define BM1373_REG_FAST_UART      0x28
#define BM1373_REG_CORE_CMD       0x3C
#define BM1373_REG_ANALOG_MUX     0x54
#define BM1373_REG_IO_DRV_STR     0x58
#define BM1373_REG_ROSC_DISABLE   0x68
#define BM1373_REG_VERSION_ROLL   0xA4
#define BM1373_REG_SOFT_RESET     0xA8
#define BM1373_REG_TEMP_CTRL      0xB2 /* TempSensorCtrl0, write-only */
#define BM1373_REG_TEMP_DATA      0xB3 /* TempSensorData0 */
#define BM1373_REG_AUTO_WORK      0xC4

#define BM1373_TYPE_JOB           0x20
#define BM1373_TYPE_CMD           0x40
#define BM1373_GROUP_SINGLE       0x00
#define BM1373_GROUP_ALL          0x10
#define BM1373_CMD_SETADDR        0x00
#define BM1373_CMD_WRITE          0x01
#define BM1373_CMD_READ           0x02
#define BM1373_CMD_INACTIVE       0x03

typedef struct {
    uint8_t job_id;
    uint32_t version;
    uint32_t ntime;
    uint32_t nbits;
    uint8_t prev_block_hash[32];
    uint8_t merkle_root[32];
} bm1373_job_t;

typedef struct {
    bool is_job;
    uint32_t nonce;
    uint8_t midstate_num;
    uint8_t job_id;
    uint16_t version_bits;
    uint32_t reg_val;
    uint8_t chip_addr;
    uint8_t reg_addr;
} bm1373_rx_frame_t;

uint8_t bm1373_crc5(const uint8_t *data, size_t bit_len);
uint16_t bm1373_crc16(const uint8_t *data, size_t byte_len);

/* Build command packet (returns total packet length, 0 on error) */
size_t bm1373_build_cmd(uint8_t header, const uint8_t *payload, size_t payload_len,
                        uint8_t *out, size_t out_cap);

/* Build 82-byte full-header job packet (55 AA + hdr + len + 76B body + CRC16) */
size_t bm1373_build_job(const bm1373_job_t *job, uint8_t *out, size_t out_cap);

/* Parse 11-byte RX frame (AA 55 + 8B payload + CRC5/type byte) */
bool bm1373_parse_rx(const uint8_t frame[11], bm1373_rx_frame_t *out);

/* Compute PLL0 32-bit register value for target_mhz (25 MHz crystal); returns actual MHz */
float bm1373_calc_pll(float target_mhz, uint32_t *pll_reg_out);

/* Which chip on a chain produced a nonce response. BM137x-family nonce responses carry the
 * originating chip address in bits 24..17 of the big-endian nonce word; the address space
 * (256) is split evenly across the chips on the chain. nonce_le is the little-endian nonce
 * as parsed from the wire. Returns 0..chips_on_chain-1. */
int bm1373_nonce_chip_index(uint32_t nonce_le, uint8_t chips_on_chain);
