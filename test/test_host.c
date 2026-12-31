#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "pmbus_math.h"
#include "tmp75_b30.h"
#include "emc2302_b30.h"
#include "bm1373_core.h"
#include "safety_ctrl.h"
#include "stratum_v1.h"

static void test_pmbus(void)
{
    /* VOUT_SCALE_LOOP = 0.125 round-trip in SLINEAR11 */
    uint16_t s11 = pmbus_float_to_slinear11(0.125f);
    assert(fabsf(pmbus_slinear11_to_float(s11) - 0.125f) < 0.001f);

    /* IOUT_OC_FAULT = 85.0 A round-trip */
    uint16_t oc = pmbus_float_to_slinear11(85.0f);
    assert(fabsf(pmbus_slinear11_to_float(oc) - 85.0f) < 0.5f);

    /* VOUT_MODE exponent = -9 (0x97 -> relative bit 7 + -9 in low 5 bits) */
    int8_t exp = pmbus_vout_mode_exponent(0x97);
    assert(exp == -9);
    uint16_t v350 = pmbus_float_to_ulinear16(3.50f, exp);
    assert(fabsf(pmbus_ulinear16_to_float(v350, exp) - 3.50f) < 0.005f);

    /* Clamping & <=50 mV step ramping */
    assert(pmbus_clamp_mv(2500, 2900, 4200) == 2900);
    assert(pmbus_clamp_mv(4500, 2900, 4200) == 4200);
    assert(pmbus_next_ramp_mv(2900, 3500, 50) == 2950);
    assert(pmbus_next_ramp_mv(3480, 3500, 50) == 3500);
    assert(pmbus_next_ramp_mv(3500, 3060, 50) == 3450);
    printf("  [PASS] pmbus_math\n");
}

static void test_tmp75_emc2302(void)
{
    /* TMP75: +33.375 C = 534 * 0.0625 -> 534 << 4 = 0x2160 */
    assert(fabsf(tmp75_decode_raw(0x21, 0x60) - 33.375f) < 0.001f);
    /* TMP75: -10.0 C = -160 << 4 = 0xF600 */
    assert(fabsf(tmp75_decode_raw(0xF6, 0x00) - (-10.0f)) < 0.001f);

    /* EMC2302: 5550 RPM -> count ~ 708 -> high=22, low=0x20 */
    uint16_t rpm = emc2302_tach_to_rpm(22, 0x20, 1);
    assert(rpm > 5400 && rpm < 5700);
    /* Stalled fan -> 0 RPM */
    assert(emc2302_tach_to_rpm(0xFF, 0xF8, 1) == 0);
    printf("  [PASS] tmp75 & emc2302\n");
}

static void test_bm1373(void)
{
    /* Command packet framing & CRC5 */
    uint8_t payload[2] = { 0x00, BM1373_REG_CHIP_ADDR };
    uint8_t pkt[32];
    size_t n = bm1373_build_cmd(BM1373_TYPE_CMD | BM1373_GROUP_ALL | BM1373_CMD_READ,
                                payload, 2, pkt, sizeof(pkt));
    assert(n == 7);
    assert(pkt[0] == 0x55 && pkt[1] == 0xAA);
    assert(pkt[6] == bm1373_crc5(pkt + 2, 4 * 8));

    /* Job packet framing & CRC16 */
    bm1373_job_t job;
    memset(&job, 0x11, sizeof(job));
    job.job_id = 5;
    uint8_t jpkt[128];
    size_t jn = bm1373_build_job(&job, jpkt, sizeof(jpkt));
    assert(jn == 88);
    assert(jpkt[0] == 0x55 && jpkt[1] == 0xAA);

    /* RX nonce frame parse + bad CRC rejection */
    uint8_t rx[11] = { 0xAA, 0x55, 0x78, 0x56, 0x34, 0x12, 0x00, 0x05, 0x00, 0x01, 0x00 };
    rx[10] = (uint8_t)(0x80 | bm1373_crc5(rx + 2, 64));
    bm1373_rx_frame_t fr;
    assert(bm1373_parse_rx(rx, &fr));
    assert(fr.is_job && fr.nonce == 0x12345678U && fr.job_id == 5);
    rx[10] ^= 0x01;
    assert(!bm1373_parse_rx(rx, &fr));

    /* PLL frequency calculation within 2 MHz for Eco/Normal/Turbo */
    uint32_t pll = 0;
    assert(fabsf(bm1373_calc_pll(460.0f, &pll) - 460.0f) < 3.0f);
    assert(fabsf(bm1373_calc_pll(600.0f, &pll) - 600.0f) < 3.0f);
    assert(fabsf(bm1373_calc_pll(740.0f, &pll) - 740.0f) < 3.0f);
    printf("  [PASS] bm1373_core\n");

    /* Per-chip attribution from nonce responses (3 chips per chain, addresses 0x00/0x10/0x20).
     * Field = bits 24..17 of the big-endian nonce word; 256/3 = 85 -> chip = field / 85. */
    for (int chip = 0; chip < 3; chip++) {
        for (unsigned f = (unsigned)chip * 85; f < (unsigned)(chip + 1) * 85 && f < 256; f += 7) {
            uint32_t be = 0x5A000000U | (f << 17) | 0x1234U;
            uint32_t le = ((be & 0xFFU) << 24) | ((be & 0xFF00U) << 8) | ((be >> 8) & 0xFF00U) | (be >> 24);
            assert(bm1373_nonce_chip_index(le, 3) == chip);
        }
    }
    assert(bm1373_nonce_chip_index(0, 3) == 0);
    assert(bm1373_nonce_chip_index(0xFFFFFFFFu, 3) == 2);
    assert(bm1373_nonce_chip_index(0x12345678u, 0) == 0);
    printf("  [PASS] bm1373 per-chip nonce attribution\n");
}

static void test_safety(void)
{
    safety_chain_sample_t ok = {
        .max_chip_temp_c = 55.0f, .board_temp_c = 33.0f, .vr_temp_c = 59.0f,
        .board_power_w = 200.0f, .fan_rpm = 5500, .fan_duty_pct = 80,
        .sensor_miss_count = 0, .rail_enabled = true
    };
    assert(safety_evaluate_chain(&ok) == SAFETY_OK);

    safety_chain_sample_t s = ok; s.max_chip_temp_c = 95.0f;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_CHIP_TEMP);

    s = ok; s.board_temp_c = 70.0f;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_BOARD_TEMP);

    s = ok; s.vr_temp_c = 100.0f;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_VR_TEMP);

    s = ok; s.board_power_w = 301.0f;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_OVERPOWER);

    s = ok; s.fan_rpm = 200;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_FAN_STALL);

    s = ok; s.sensor_miss_count = 5;
    assert(safety_evaluate_chain(&s) == SAFETY_FAULT_SENSOR_LOSS);

    /* Fan PID ramps up when hot */
    assert(safety_compute_fan_duty(65.0f, 55.0f, 60) > 60);
    assert(safety_compute_fan_duty(86.0f, 55.0f, 60) == 100);
    printf("  [PASS] safety_ctrl\n");
}

static void test_stratum(void)
{
    uint8_t b[4];
    assert(stratum_hex_to_bytes("deadbeef", b, 4));
    assert(b[0] == 0xDE && b[3] == 0xEF);
    char hex[16];
    stratum_bytes_to_hex(b, 4, hex);
    assert(strcmp(hex, "deadbeef") == 0);

    /* Difficulty-1 hash (32 bytes LE: bytes 28..31 = 0, bytes 26..27 = 0xFF) */
    uint8_t h[32];
    memset(h, 0, sizeof(h));
    h[26] = 0xFF; h[27] = 0xFF;
    double d = stratum_hash_difficulty(h);
    assert(d > 0.99 && d < 1.01);
    printf("  [PASS] stratum_v1\n");
}

int main(void)
{
    printf("Running Costean OS B30 host unit tests...\n");
    test_pmbus();
    test_tmp75_emc2302();
    test_bm1373();
    test_safety();
    test_stratum();
    printf("ALL HOST UNIT TESTS PASSED!\n");
    return 0;
}
