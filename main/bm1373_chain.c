#include "bm1373_chain.h"
#include "chip_temp.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/portmacro.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <math.h>

static const char *TAG = "bm1373_chain";

typedef struct {
    uart_port_t port;
    int tx_gpio;
    int rx_gpio;
    int rst_gpio;
} chain_hw_t;

static const chain_hw_t s_hw[B30_CHAIN_COUNT] = {
    { B30_CHAIN0_UART_PORT, B30_CHAIN0_TX_GPIO, B30_CHAIN0_RX_GPIO, B30_CHAIN0_RST_GPIO },
    { B30_CHAIN1_UART_PORT, B30_CHAIN1_TX_GPIO, B30_CHAIN1_RX_GPIO, B30_CHAIN1_RST_GPIO },
};

static bm1373_chain_status_t s_st[B30_CHAIN_COUNT];
static chip_temp_chain_t s_temp[B30_CHAIN_COUNT];
static portMUX_TYPE s_temp_mux = portMUX_INITIALIZER_UNLOCKED;

void bm1373_chain_set_rail(int chain, bool on)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT) return;
    portENTER_CRITICAL(&s_temp_mux);
    chip_temp_set_rail(&s_temp[chain], on);
    portEXIT_CRITICAL(&s_temp_mux);
}

static void temp_set_active(int chain, bool active)
{
    portENTER_CRITICAL(&s_temp_mux);
    chip_temp_set_active(&s_temp[chain], active);
    portEXIT_CRITICAL(&s_temp_mux);
}
static bm1373_nonce_cb_t s_nonce_cb = NULL;
static volatile bool s_scanning[B30_CHAIN_COUNT];
static volatile uint8_t s_scan_count[B30_CHAIN_COUNT];

void bm1373_chains_hold_reset(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << B30_CHAIN0_RST_GPIO) | (1ULL << B30_CHAIN1_RST_GPIO),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) temp_set_active(c, false);
    gpio_set_level(B30_CHAIN0_RST_GPIO, 0);
    gpio_set_level(B30_CHAIN1_RST_GPIO, 0);
}

void bm1373_chains_release_reset(int chain)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT) return;
    gpio_set_level(s_hw[chain].rst_gpio, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(s_hw[chain].rst_gpio, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
}

static void send_cmd(int chain, uint8_t hdr, const uint8_t *payload, size_t len)
{
    uint8_t pkt[96];
    size_t n = bm1373_build_cmd(hdr, payload, len, pkt, sizeof(pkt));
    if (n > 0) {
        uart_write_bytes(s_hw[chain].port, pkt, n);
    }
}

static void write_reg_all(int chain, uint8_t reg, uint32_t val)
{
    uint8_t p[6] = {
        0x00, reg,
        (uint8_t)(val >> 24), (uint8_t)(val >> 16),
        (uint8_t)(val >> 8),  (uint8_t)(val & 0xFF)
    };
    send_cmd(chain, BM1373_TYPE_CMD | BM1373_GROUP_ALL | BM1373_CMD_WRITE, p, sizeof(p));
}

static void write_reg_chip(int chain, uint8_t chip_addr, uint8_t reg, uint32_t val)
{
    uint8_t p[6] = {
        chip_addr, reg,
        (uint8_t)(val >> 24), (uint8_t)(val >> 16),
        (uint8_t)(val >> 8),  (uint8_t)(val & 0xFF)
    };
    send_cmd(chain, BM1373_TYPE_CMD | BM1373_GROUP_SINGLE | BM1373_CMD_WRITE, p, sizeof(p));
}

static void read_reg_all(int chain, uint8_t reg)
{
    uint8_t p[2] = { 0x00, reg };
    send_cmd(chain, BM1373_TYPE_CMD | BM1373_GROUP_ALL | BM1373_CMD_READ, p, sizeof(p));
}

static void chain_rx_task(void *arg)
{
    int c = (int)(intptr_t)arg;
    uint8_t ring[256];
    size_t rlen = 0;

    while (1) {
        uint8_t chunk[64];
        int got = uart_read_bytes(s_hw[c].port, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        if (got <= 0) continue;
        if (rlen + (size_t)got > sizeof(ring)) rlen = 0;
        memcpy(ring + rlen, chunk, (size_t)got);
        rlen += (size_t)got;

        size_t pos = 0;
        while (pos + 11 <= rlen) {
            if (ring[pos] == 0xAA && ring[pos + 1] == 0x55) {
                bm1373_rx_frame_t fr;
                if (bm1373_parse_rx(ring + pos, &fr)) {
                    if (fr.is_job) {
                        s_st[c].valid_nonces++;
                        int ci = bm1373_nonce_chip_index(fr.nonce, B30_CHIPS_PER_CHAIN);
                        if (ci >= 0 && ci < B30_CHIPS_PER_CHAIN) s_st[c].chip_nonces[ci]++;
                        if (s_nonce_cb) s_nonce_cb(c, &fr);
                    } else {
                        if (s_scanning[c] && fr.reg_addr == BM1373_REG_CHIP_ADDR) {
                            uint16_t id = (uint16_t)(fr.reg_val >> 16);
                            if (id == BM1373_CHIP_ID_1373 || id == BM1373_CHIP_ID_1372) {
                                s_scan_count[c]++;
                            }
                        } else if (fr.reg_addr == BM1373_REG_TEMP_DATA) {
                            portENTER_CRITICAL(&s_temp_mux);
                            (void)chip_temp_receive(&s_temp[c], &fr, esp_timer_get_time());
                            portEXIT_CRITICAL(&s_temp_mux);
                        }
                    }
                    pos += 11;
                    continue;
                } else {
                    s_st[c].bad_crc_frames++;
                }
            }
            pos++;
        }
        if (pos > 0 && pos < rlen) {
            memmove(ring, ring + pos, rlen - pos);
            rlen -= pos;
        } else if (pos >= rlen) {
            rlen = 0;
        }
    }
}

esp_err_t bm1373_chains_uart_init(bm1373_nonce_cb_t nonce_cb)
{
    s_nonce_cb = nonce_cb;
    memset(s_st, 0, sizeof(s_st));

    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        uart_config_t ucfg = {
            .baud_rate = B30_ASIC_INIT_BAUD,
            .data_bits = UART_DATA_8_BITS,
            .parity = UART_PARITY_DISABLE,
            .stop_bits = UART_STOP_BITS_1,
            .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
            .source_clk = UART_SCLK_DEFAULT,
        };
        ESP_ERROR_CHECK(uart_param_config(s_hw[c].port, &ucfg));
        ESP_ERROR_CHECK(uart_set_pin(s_hw[c].port, s_hw[c].tx_gpio, s_hw[c].rx_gpio,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
        ESP_ERROR_CHECK(uart_driver_install(s_hw[c].port, 2048, 2048, 0, NULL, 0));

        char tname[16];
        snprintf(tname, sizeof(tname), "asic_rx_%d", c);
        xTaskCreate(chain_rx_task, tname, 4096, (void *)(intptr_t)c, 12, NULL);
    }
    return ESP_OK;
}

esp_err_t bm1373_chain_init_chips(int chain, uint16_t target_freq_mhz)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT) return ESP_ERR_INVALID_ARG;
    temp_set_active(chain, false);
    uart_set_baudrate(s_hw[chain].port, B30_ASIC_INIT_BAUD);
    bm1373_chains_release_reset(chain);

    /* Probe chip count at 115200 baud */
    s_scan_count[chain] = 0;
    s_scanning[chain] = true;
    read_reg_all(chain, BM1373_REG_CHIP_ADDR);
    vTaskDelay(pdMS_TO_TICKS(150));
    s_scanning[chain] = false;

    s_st[chain].detected_chips = s_scan_count[chain];
    ESP_LOGI(TAG, "Chain %d detected %u/%u BM1373 chips",
             chain, s_st[chain].detected_chips, B30_CHIPS_PER_CHAIN);
    if (s_st[chain].detected_chips == 0) {
        return ESP_ERR_NOT_FOUND;
    }

    /* Chain inactive + assign chip addresses 0x00, 0x10, 0x20 */
    uint8_t inactive[2] = { 0x00, 0x00 };
    send_cmd(chain, BM1373_TYPE_CMD | BM1373_GROUP_ALL | BM1373_CMD_INACTIVE, inactive, 2);
    vTaskDelay(pdMS_TO_TICKS(15));

    for (uint8_t i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
        uint8_t ap[2] = { (uint8_t)(i * B30_CHIP_ADDR_STRIDE), 0x00 };
        send_cmd(chain, BM1373_TYPE_CMD | BM1373_GROUP_SINGLE | BM1373_CMD_SETADDR, ap, 2);
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    /* Core & IO setup matching BM1373 family defaults */
    write_reg_all(chain, BM1373_REG_SOFT_RESET, 0xF00701F0);
    vTaskDelay(pdMS_TO_TICKS(20));
    write_reg_all(chain, BM1373_REG_MISC_CTRL, 0xFF00C100);
    write_reg_all(chain, BM1373_REG_IO_DRV_STR, 0x00011111);
    write_reg_chip(chain, (B30_CHIPS_PER_CHAIN - 1) * B30_CHIP_ADDR_STRIDE,
                   BM1373_REG_IO_DRV_STR, 0x0001F111);
    write_reg_all(chain, BM1373_REG_HASH_COUNT, 0x00001EB5);
    write_reg_all(chain, BM1373_REG_TICKET_MASK, 0x000000FF);
    write_reg_all(chain, BM1373_REG_VERSION_ROLL, 0x9000FFFF);
    write_reg_all(chain, BM1373_REG_ANALOG_MUX, 0x00000002);
    write_reg_all(chain, BM1373_REG_AUTO_WORK, 0x00000000);
    vTaskDelay(pdMS_TO_TICKS(15));

    /* Switch to 1 Mbaud for reliable dual-chain operation */
    write_reg_all(chain, BM1373_REG_FAST_UART, 0x01300200);
    vTaskDelay(pdMS_TO_TICKS(15));
    uart_set_baudrate(s_hw[chain].port, B30_ASIC_RUN_BAUD);
    vTaskDelay(pdMS_TO_TICKS(15));

    /* Ramp frequency gently from 300 MHz up to target in 50 MHz steps */
    uint16_t f = B30_MIN_FREQ_MHZ;
    while (f < target_freq_mhz) {
        bm1373_chain_set_frequency(chain, f);
        vTaskDelay(pdMS_TO_TICKS(80));
        f = (uint16_t)(f + 50);
    }
    bm1373_chain_set_frequency(chain, target_freq_mhz);
    temp_set_active(chain, true);
    s_st[chain].initialized = true;
    return ESP_OK;
}

esp_err_t bm1373_chain_set_frequency(int chain, uint16_t target_freq_mhz)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT) return ESP_ERR_INVALID_ARG;
    if (target_freq_mhz < B30_MIN_FREQ_MHZ) target_freq_mhz = B30_MIN_FREQ_MHZ;
    if (target_freq_mhz > B30_MAX_FREQ_MHZ) target_freq_mhz = B30_MAX_FREQ_MHZ;
    uint32_t pll = 0;
    float actual = bm1373_calc_pll((float)target_freq_mhz, &pll);
    write_reg_all(chain, BM1373_REG_PLL0_PARAM, pll);
    s_st[chain].freq_mhz = (uint16_t)actual;
    for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) s_st[chain].chip_freq_mhz[i] = (uint16_t)actual;
    return ESP_OK;
}

esp_err_t bm1373_chain_set_chip_frequency(int chain, int chip, uint16_t target_freq_mhz)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return ESP_ERR_INVALID_ARG;
    if (target_freq_mhz < B30_MIN_FREQ_MHZ) target_freq_mhz = B30_MIN_FREQ_MHZ;
    if (target_freq_mhz > B30_MAX_FREQ_MHZ) target_freq_mhz = B30_MAX_FREQ_MHZ;
    uint32_t pll = 0;
    /* Same PLL math as the chain-wide set; only the register write is addressed to one chip. */
    float actual = bm1373_calc_pll((float)target_freq_mhz, &pll);
    write_reg_chip(chain, (uint8_t)(chip * B30_CHIP_ADDR_STRIDE), BM1373_REG_PLL0_PARAM, pll);
    s_st[chain].chip_freq_mhz[chip] = (uint16_t)lrintf(actual);
    return ESP_OK;
}

void bm1373_chain_reset_error_counters(void)
{
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
            s_st[c].chip_nonces[i] = 0;
            s_st[c].chip_checked[i] = 0;
            s_st[c].chip_hw_errors[i] = 0;
            s_st[c].chip_unknown_job[i] = 0;
            s_st[c].chip_shares_submitted[i] = 0;
            s_st[c].chip_shares_accepted[i] = 0;
            s_st[c].chip_shares_rejected[i] = 0;
            s_st[c].chip_temp_polls[i] = 0;
            s_st[c].chip_no_reply[i] = 0;
        }
        s_st[c].bad_crc_frames = 0;
    }
}

esp_err_t bm1373_chain_send_job(int chain, const bm1373_job_t *job)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || !s_st[chain].initialized) return ESP_ERR_INVALID_STATE;
    uint8_t pkt[96];
    size_t n = bm1373_build_job(job, pkt, sizeof(pkt));
    if (n == 0) return ESP_ERR_INVALID_ARG;
    uart_write_bytes(s_hw[chain].port, pkt, n);
    return ESP_OK;
}

typedef struct {
    uint32_t generation[B30_CHAIN_COUNT];
    bool selected[B30_CHAIN_COUNT];
} poll_ctx_t;

static bool poll_enabled(void *ctx, int chain)
{
    poll_ctx_t *p = (poll_ctx_t *)ctx;
    if (!p->selected[chain]) return false;
    portENTER_CRITICAL(&s_temp_mux);
    bool on = s_temp[chain].rail_on && s_temp[chain].active &&
              s_temp[chain].generation == p->generation[chain];
    portEXIT_CRITICAL(&s_temp_mux);
    return on;
}

static void poll_send(void *ctx, int chain, const uint8_t *pkt, size_t len)
{
    if (len > 0 && poll_enabled(ctx, chain)) {
        /* The UART driver locks each complete write, so mining jobs interleave between frames. */
        uart_write_bytes(s_hw[chain].port, pkt, len);
    }
}

static void poll_wait(void *ctx, unsigned ms)
{
    (void)ctx;
    vTaskDelay(pdMS_TO_TICKS(ms));
}

static void poll_expect(void *ctx, int chain, int chip)
{
    poll_ctx_t *p = (poll_ctx_t *)ctx;
    portENTER_CRITICAL(&s_temp_mux);
    if (s_temp[chain].rail_on && s_temp[chain].active &&
        s_temp[chain].generation == p->generation[chain]) {
        /* the previous addressed read of this chip was never answered. */
        if (s_temp[chain].chip[chip].awaiting) s_st[chain].chip_no_reply[chip]++;
        s_st[chain].chip_temp_polls[chip]++;
        s_temp[chain].chip[chip].awaiting = true;
    }
    portEXIT_CRITICAL(&s_temp_mux);
}

void bm1373_chains_poll_temps(void)
{
    poll_ctx_t ctx = {0};
    portENTER_CRITICAL(&s_temp_mux);
    for (int c = 0; c < B30_CHAIN_COUNT; c++) {
        ctx.generation[c] = s_temp[c].generation;
        ctx.selected[c] = s_st[c].initialized && s_temp[c].rail_on && s_temp[c].active;
    }
    portEXIT_CRITICAL(&s_temp_mux);
    const chip_temp_io_t io = {
        .ctx = &ctx, .enabled = poll_enabled, .send = poll_send,
        .wait_ms = poll_wait, .expect = poll_expect,
    };
    (void)chip_temp_poll(&io);
}

void bm1373_chain_get_temps(int chain, chip_temp_view_t *out)
{
    if (!out) return;
    if (chain < 0 || chain >= B30_CHAIN_COUNT) { memset(out, 0, sizeof(*out)); return; }
    portENTER_CRITICAL(&s_temp_mux);
    chip_temp_view(&s_temp[chain], esp_timer_get_time(), out);
    portEXIT_CRITICAL(&s_temp_mux);
}

void bm1373_chain_get_status(int chain, bm1373_chain_status_t *out)
{
    if (!out || chain < 0 || chain >= B30_CHAIN_COUNT) return;
    *out = s_st[chain];
    chip_temp_view_t v;
    bm1373_chain_get_temps(chain, &v);
    for (int i = 0; i < B30_CHIPS_PER_CHAIN; i++) {
        out->chip_temp_c[i] = v.display_c[i];
        out->chip_temp_valid[i] = v.chip_valid[i];
    }
    out->chip_temps_valid = v.valid;
    out->max_chip_temp_c = v.max_c;
    out->max_chip_display_c = v.display_max_c;
}

void bm1373_chain_note_nonce_check(int chain, int chip, bool hw_error, bool unknown_job)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return;
    if (unknown_job) {
        s_st[chain].chip_unknown_job[chip]++;
        return;
    }
    s_st[chain].chip_checked[chip]++;
    if (hw_error) s_st[chain].chip_hw_errors[chip]++;
}

void bm1373_chain_note_share_submitted(int chain, int chip)
{
    if (chain < 0 || chain >= B30_CHAIN_COUNT || chip < 0 || chip >= B30_CHIPS_PER_CHAIN) return;
    s_st[chain].chip_shares_submitted[chip]++;
}

void bm1373_chain_note_share_result(uint8_t chip_code, bool accepted)
{
    if (chip_code == 0 || chip_code > B30_TOTAL_CHIPS) return;
    int idx = chip_code - 1;
    int chain = idx / B30_CHIPS_PER_CHAIN, chip = idx % B30_CHIPS_PER_CHAIN;
    if (accepted) s_st[chain].chip_shares_accepted[chip]++;
    else s_st[chain].chip_shares_rejected[chip]++;
}
