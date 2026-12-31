#ifndef SV2_NOISE_H
#define SV2_NOISE_H

#include <stdint.h>
#include <stdbool.h>

#ifdef COSTEAN_HOST_TEST
typedef void *esp_transport_handle_t;
#else
#include "esp_transport.h"
#endif

#define SV2_NOISE_OK       0
#define SV2_NOISE_ERR     -1
#define SV2_NOISE_TIMEOUT -2

typedef struct sv2_noise_ctx sv2_noise_ctx_t;

sv2_noise_ctx_t *sv2_noise_create(void);
void sv2_noise_destroy(sv2_noise_ctx_t *ctx);

/* Perform Noise_NX handshake as initiator over the given transport.
 * authority_pubkey is an optional 32-byte x-only public key for Schnorr
 * signature verification of the responder's certificate. Pass NULL to skip.
 * Returns 0 on success, -1 on error. */
int sv2_noise_handshake(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                        const uint8_t *authority_pubkey);

/* Send an SV2 frame (header + payload) encrypted via Noise.
 * Returns 0 on success, -1 on error. */
int sv2_noise_send(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                   const uint8_t *frame, int frame_len);

/* Receive and decrypt an SV2 frame via Noise with a poll timeout for the first byte.
 * Returns SV2_NOISE_OK (0) on frame, SV2_NOISE_TIMEOUT (-2) if no data arrived before timeout_ms,
 * or SV2_NOISE_ERR (-1) on transport/decrypt error. */
int sv2_noise_recv_timeout(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                           uint8_t hdr_out[6], uint8_t *payload_out,
                           int max_payload_len, int *payload_len_out, int timeout_ms);

/* Blocking receive (default 180 s timeout). */
int sv2_noise_recv(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                   uint8_t hdr_out[6], uint8_t *payload_out,
                   int max_payload_len, int *payload_len_out);

#endif /* SV2_NOISE_H */
