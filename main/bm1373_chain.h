#pragma once
#include "board_b30.h"
#include "bm1373_core.h"
#include "chip_temp.h"
#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

typedef void (*bm1373_nonce_cb_t)(int chain, const bm1373_rx_frame_t *frame);

typedef struct {
    bool initialized;
    uint8_t detected_chips;
    uint16_t freq_mhz;
    uint16_t chip_freq_mhz[B30_CHIPS_PER_CHAIN]; /* last PLL frequency written to each chip */
    float chip_temp_c[B30_CHIPS_PER_CHAIN];        /* median of the last 3 fresh readings (display) */
    bool chip_temp_valid[B30_CHIPS_PER_CHAIN];
    bool chip_temps_valid;                          /* at least one chip has a fresh reading */
    float max_chip_temp_c;                          /* hottest latest fresh reading (safety, fans) */
    float max_chip_display_c;                       /* hottest median (display) */
    uint32_t valid_nonces;
    uint32_t bad_crc_frames;
    /* Per-chip counters (chip attributed from the nonce response, see bm1373_nonce_chip_index) */
    uint32_t chip_nonces[B30_CHIPS_PER_CHAIN];     /* CRC-valid nonce responses per chip */
    uint32_t chip_checked[B30_CHIPS_PER_CHAIN];    /* nonces re-hashed against a known job */
    uint32_t chip_hw_errors[B30_CHIPS_PER_CHAIN];  /* checked nonces below the chip ticket difficulty */
    uint32_t chip_unknown_job[B30_CHIPS_PER_CHAIN];/* nonces for a job no longer in the job table */
    /* per-chip health */
    uint32_t chip_shares_submitted[B30_CHIPS_PER_CHAIN]; /* shares sent to a pool from this chip */
    uint32_t chip_shares_accepted[B30_CHIPS_PER_CHAIN];  /* of those, accepted (Stratum V1 replies) */
    uint32_t chip_shares_rejected[B30_CHIPS_PER_CHAIN];  /* of those, rejected (Stratum V1 replies) */
    uint32_t chip_temp_polls[B30_CHIPS_PER_CHAIN];       /* addressed temperature reads sent */
    uint32_t chip_no_reply[B30_CHIPS_PER_CHAIN];         /* addressed reads with no valid reply */
} bm1373_chain_status_t;

/* Hold both chains in hardware reset (GPIO13 & GPIO14 LOW) safely before power-up */
void bm1373_chains_hold_reset(void);
void bm1373_chains_release_reset(int chain);

esp_err_t bm1373_chains_uart_init(bm1373_nonce_cb_t nonce_cb);
esp_err_t bm1373_chain_init_chips(int chain, uint16_t target_freq_mhz);
esp_err_t bm1373_chain_set_frequency(int chain, uint16_t target_freq_mhz);
esp_err_t bm1373_chain_send_job(int chain, const bm1373_job_t *job);
/* Poll die temperatures on every initialized chain whose rail is on (about 40 ms total). */
void bm1373_chains_poll_temps(void);
/* Called by the regulator driver whenever a chain's rail changes state. */
void bm1373_chain_set_rail(int chain, bool on);
void bm1373_chain_get_status(int chain, bm1373_chain_status_t *out);
void bm1373_chain_get_temps(int chain, chip_temp_view_t *out);
/* Record the verification outcome of one nonce response (called from the stratum task). */
/* write the PLL of one chip only (single-chip register write to address chip*0x10). */
esp_err_t bm1373_chain_set_chip_frequency(int chain, int chip, uint16_t target_freq_mhz);
/* clear per-chip nonce / HW error counters. */
void bm1373_chain_reset_error_counters(void);
/* per-chip share accounting. chip_code = chain * 3 + chip + 1 (0 = unknown). */
void bm1373_chain_note_share_submitted(int chain, int chip);
void bm1373_chain_note_share_result(uint8_t chip_code, bool accepted);
void bm1373_chain_note_nonce_check(int chain, int chip, bool hw_error, bool unknown_job);
