/* Costean OS B30: Stratum V2 client over Noise NX (standard + extended channel support). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Pure-C helper: convert 256-bit LE SV2 target into Bitcoin difficulty. */
double sv2_target_to_diff(const uint8_t target[32]);

/* Validate SV2 authority key policy before connecting:
 * - If b58_pubkey is non-empty: decode and verify base58check; writes 32-byte x-only key to key_out and *has_key_out = true.
 * - If b58_pubkey is empty and allow_nokey is true: sets *has_key_out = false and returns true.
 * - If b58_pubkey is empty and allow_nokey is false: writes clear error to err_buf and returns false. */
bool sv2_client_validate_ep(const char *b58_pubkey, bool allow_nokey,
                            uint8_t key_out[32], bool *has_key_out,
                            char *err_buf, size_t err_cap);

#ifndef COSTEAN_HOST_TEST
#include "sv2_noise.h"
#include "sv2_protocol.h"
#include "esp_transport.h"

typedef struct {
    uint32_t sv2_job_id;
    uint32_t version;
    uint8_t prev_hash[32];
    uint8_t merkle_root[32];
    uint32_t ntime;
    uint32_t nbits;
    bool clean_jobs;
    bool is_extended;
    uint8_t extranonce[32];
    uint8_t extranonce_len;
} sv2_ready_job_t;

typedef struct {
    esp_transport_handle_t transport;
    sv2_noise_ctx_t *noise;
    sv2_conn_t conn;
    double pool_diff;
    bool open;
    uint32_t ext_en_ctr;
    int8_t leg;              /* leg index for traffic counters, -1 = not counted */
} sv2_session_t;

typedef void (*sv2_on_job_cb_t)(const sv2_ready_job_t *job, void *ctx);
/* seq: for success the last acknowledged share sequence, for error the rejected sequence (latency stats). */
typedef void (*sv2_on_share_cb_t)(bool accepted, uint32_t count, uint32_t seq, const char *err_msg, void *ctx);
typedef void (*sv2_on_diff_cb_t)(double diff, void *ctx);

/* Connect, complete Noise NX handshake, SetupConnection, and OpenMiningChannel (standard preferred, extended fallback). */
bool sv2_session_open(sv2_session_t *s, const char *host, uint16_t port,
                      const char *user, const char *b58_pubkey, bool allow_nokey,
                      char *err_buf, size_t err_cap);

/* Poll for one encrypted SV2 frame (up to timeout_ms).
 * Returns: 1 = frame handled, 0 = timeout (no data), -1 = connection/protocol error. */
int sv2_session_poll(sv2_session_t *s, int timeout_ms,
                     sv2_on_job_cb_t on_job, sv2_on_share_cb_t on_share,
                     sv2_on_diff_cb_t on_diff, void *cb_ctx);

/* Submit a share on the active standard or extended channel. */
bool sv2_session_submit(sv2_session_t *s, uint32_t sv2_job_id, uint32_t nonce,
                        uint32_t ntime, uint32_t version,
                        bool is_extended, const uint8_t *extranonce, uint8_t extranonce_len);

void sv2_session_close(sv2_session_t *s);

/* Health-check probe using real SV2 Noise + SetupConnection + OpenChannel + initial work check. */
bool sv2_probe_endpoint(const char *host, uint16_t port, const char *user,
                        const char *b58_pubkey, bool allow_nokey,
                        bool (*cancelled_cb)(void *), void *cancel_ctx,
                        char *err_buf, size_t err_cap);
#endif
