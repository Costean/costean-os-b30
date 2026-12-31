/* Costean OS B30: pool connection test on a separate socket (never touches live mining). */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "config_store.h"

typedef struct {
    bool running;
    bool done;
    bool pass;
    uint32_t id;
    char target[24];         /* "primary", "backup", "split_a", "split_b", "slot" */
    int slot;                /* saved slot index or -1 */
    char label[32];
    char host[128];
    uint16_t port;
    uint8_t protocol;
    char resolved[4][16];
    int resolved_count;
    double dns_ms;
    double tcp_ms;
    double handshake_ms;
    char handshake_kind[32]; /* "V1 subscribe reply", "TLS handshake", "V2 Noise handshake" */
    double total_ms;
    char stage[16];          /* where it failed: dns, tcp, handshake, "" */
    char error[128];
    char detail[96];         /* extra info, e.g. subscribe result */
    int64_t finished_unix;
} pool_test_result_t;

/* Starts a test in the background. Returns false with err if busy or invalid. */
bool pool_test_start(const b30_pool_slot_t *slot, int slot_index, const char *target, char *err, size_t err_cap);
void pool_test_get(pool_test_result_t *out);
