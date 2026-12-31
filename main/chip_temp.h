#pragma once
/* Costean OS B30: per-chip die temperature readout, filtering and safety debounce. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "board_b30.h"
#include "bm1373_core.h"

#define CHIP_TEMP_STAGES       4
#define CHIP_TEMP_WAIT_MS      10
#define CHIP_TEMP_STALE_US     5000000LL
#define CHIP_TEMP_GRACE_US     10000000LL

typedef struct {
    float samples[3];
    int64_t last_us;
    float latest;
    uint8_t count;
    uint8_t next;
    bool awaiting;
} chip_temp_chip_t;

typedef struct {
    chip_temp_chip_t chip[B30_CHIPS_PER_CHAIN];
    bool rail_on;
    bool active;
    uint32_t generation;
    uint32_t seq;
} chip_temp_chain_t;

typedef struct {
    float display_c[B30_CHIPS_PER_CHAIN];
    bool chip_valid[B30_CHIPS_PER_CHAIN];
    bool valid;
    float max_c;       /* hottest latest fresh reading, used for safety and fans */
    float display_max_c;
    uint32_t seq;
} chip_temp_view_t;

typedef struct {
    void *ctx;
    bool (*enabled)(void *ctx, int chain);
    void (*send)(void *ctx, int chain, const uint8_t *pkt, size_t len);
    void (*wait_ms)(void *ctx, unsigned ms);
    void (*expect)(void *ctx, int chain, int chip);
} chip_temp_io_t;

typedef struct {
    uint8_t over_count;
} chip_temp_debounce_t;

typedef struct {
    bool first_logged;
    bool missing_logged;
} chip_temp_log_t;

typedef enum { CHIP_TEMP_LOG_NONE = 0, CHIP_TEMP_LOG_FIRST, CHIP_TEMP_LOG_MISSING } chip_temp_event_t;

/* BM1372-family conversion; the caller checks status bits separately. */
bool chip_temp_decode(uint32_t raw, float *out_c);
int chip_temp_index(uint8_t address);
size_t chip_temp_build_write(uint8_t address, int stage, uint8_t *out, size_t cap);
size_t chip_temp_build_read(uint8_t address, uint8_t *out, size_t cap);

void chip_temp_clear(chip_temp_chain_t *t);
void chip_temp_set_rail(chip_temp_chain_t *t, bool on);
void chip_temp_set_active(chip_temp_chain_t *t, bool active);
bool chip_temp_receive(chip_temp_chain_t *t, const bm1373_rx_frame_t *fr, int64_t now_us);
void chip_temp_view(chip_temp_chain_t *t, int64_t now_us, chip_temp_view_t *out);

/* Polls all enabled chains stage by stage: four 10 ms waits in total, never one per chip. */
bool chip_temp_poll(const chip_temp_io_t *io);

/* true after two consecutive over-limit evaluations. */
bool chip_temp_debounce(chip_temp_debounce_t *d, bool valid, float max_c);
float chip_temp_fan_input(bool valid, float max_c, float board_c);
chip_temp_event_t chip_temp_event(chip_temp_log_t *l, bool rail_on, bool valid, int64_t boot_us);
