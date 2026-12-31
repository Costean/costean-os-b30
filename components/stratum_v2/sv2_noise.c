#include "sv2_noise.h"
#include "sv2_protocol.h"

#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "esp_timer.h"

#include "secp256k1.h"
#include "secp256k1_ellswift.h"
#include "secp256k1_schnorrsig.h"
#include "secp256k1_extrakeys.h"

#ifdef COSTEAN_HOST_TEST
#include <sys/socket.h>
#include <sys/select.h>
#include <errno.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#define ESP_LOG_BUFFER_HEX_LEVEL(tag, buf, len, lvl) do { (void)(tag); (void)(buf); (void)(len); (void)(lvl); } while (0)
static void sv2_fill_random(void *buf, size_t len) { RAND_bytes((unsigned char *)buf, (int)len); }
static int sv2_transport_read(esp_transport_handle_t t, char *buf, int len, int timeout_ms)
{
    int fd = *(int *)t;
    fd_set rd;
    FD_ZERO(&rd);
    FD_SET(fd, &rd);
    struct timeval tv = { .tv_sec = timeout_ms / 1000, .tv_usec = (timeout_ms % 1000) * 1000 };
    int sel = select(fd + 1, &rd, NULL, NULL, &tv);
    if (sel == 0) return 0; /* timeout */
    if (sel < 0) return -1;
    ssize_t r = recv(fd, buf, (size_t)len, 0);
    if (r == 0) return -1; /* EOF */
    return (int)r;
}
static int sv2_transport_write(esp_transport_handle_t t, const char *buf, int len, int timeout_ms)
{
    (void)timeout_ms;
    int fd = *(int *)t;
    int sent = 0;
    while (sent < len) {
        ssize_t w = send(fd, buf + sent, (size_t)(len - sent), 0);
        if (w <= 0) return -1;
        sent += (int)w;
    }
    return sent;
}
#else
#include "esp_random.h"
#include "mbedtls/sha256.h"
#include "mbedtls/md.h"
#include "mbedtls/chachapoly.h"
static void sv2_fill_random(void *buf, size_t len) { esp_fill_random(buf, len); }
static int sv2_transport_read(esp_transport_handle_t t, char *buf, int len, int timeout_ms)
{
    /* esp_transport_read returns >0 bytes, 0 on timeout/EOF depending on errno, <0 on error */
    return esp_transport_read(t, buf, len, timeout_ms);
}
static int sv2_transport_write(esp_transport_handle_t t, const char *buf, int len, int timeout_ms)
{
    return esp_transport_write(t, buf, len, timeout_ms);
}
#endif

static const char *TAG = "sv2_noise";

#define TRANSPORT_TIMEOUT_MS    5000
#define RECV_TIMEOUT_MS         (60 * 3 * 1000)
#define HANDSHAKE_TIMEOUT_MS    10000

static const char NOISE_PROTOCOL_NAME[] = "Noise_NX_Secp256k1+EllSwift_ChaChaPoly_SHA256";

struct sv2_noise_ctx {
    uint8_t h[32];
    uint8_t ck[32];
    uint8_t e_priv[32];
    uint8_t e_pub_encoded[64];
    uint8_t send_key[32];
    uint8_t recv_key[32];
    uint64_t send_nonce;
    uint64_t recv_nonce;
    bool handshake_complete;
    secp256k1_context *secp_ctx;
};

static int noise_recv_exact(esp_transport_handle_t transport, uint8_t *buf, int len,
                            int first_timeout_ms, bool allow_initial_timeout)
{
    int received = 0;
    while (received < len) {
        int to = (received == 0) ? first_timeout_ms : TRANSPORT_TIMEOUT_MS;
        int r = sv2_transport_read(transport, (char *)buf + received, len - received, to);
        if (r == 0 && received == 0 && allow_initial_timeout) {
            return SV2_NOISE_TIMEOUT;
        }
        if (r <= 0) {
            return SV2_NOISE_ERR;
        }
        received += r;
    }
    return SV2_NOISE_OK;
}

static int noise_send_all(esp_transport_handle_t transport, const uint8_t *buf, int len)
{
    int ret = sv2_transport_write(transport, (const char *)buf, len, TRANSPORT_TIMEOUT_MS);
    if (ret < 0) {
        ESP_LOGE(TAG, "send failed: ret=%d", ret);
        return SV2_NOISE_ERR;
    }
    return SV2_NOISE_OK;
}

static void build_nonce(uint64_t counter, uint8_t nonce[12])
{
    memset(nonce, 0, 4);
    for (int i = 0; i < 8; i++) {
        nonce[4 + i] = (uint8_t)(counter >> (i * 8));
    }
}

#ifdef COSTEAN_HOST_TEST

static int sha256_concat(const uint8_t *part1, size_t len1,
                         const uint8_t *part2, size_t len2,
                         uint8_t out[32])
{
    EVP_MD_CTX *mctx = EVP_MD_CTX_new();
    if (!mctx) return -1;
    unsigned int outlen = 0;
    int ok = EVP_DigestInit_ex(mctx, EVP_sha256(), NULL) == 1 &&
             (len1 == 0 || EVP_DigestUpdate(mctx, part1, len1) == 1) &&
             (len2 == 0 || EVP_DigestUpdate(mctx, part2, len2) == 1) &&
             EVP_DigestFinal_ex(mctx, out, &outlen) == 1 && outlen == 32;
    EVP_MD_CTX_free(mctx);
    return ok ? 0 : -1;
}

static void hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t out[32])
{
    unsigned int outlen = 0;
    if (!HMAC(EVP_sha256(), key, (int)key_len, data, data_len, out, &outlen) || outlen != 32) {
        memset(out, 0, 32);
    }
}

static int noise_encrypt(const uint8_t key[32], uint64_t nonce_counter,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *plaintext, size_t pt_len,
                         uint8_t *out)
{
    uint8_t nonce[12];
    build_nonce(nonce_counter, nonce);
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    if (!cctx) return -1;
    int len = 0, flen = 0;
    int ok = EVP_EncryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
             EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
             EVP_EncryptInit_ex(cctx, NULL, NULL, key, nonce) == 1 &&
             (aad_len == 0 || EVP_EncryptUpdate(cctx, NULL, &len, aad, (int)aad_len) == 1) &&
             (pt_len == 0 || EVP_EncryptUpdate(cctx, out, &len, plaintext, (int)pt_len) == 1) &&
             EVP_EncryptFinal_ex(cctx, out + len, &flen) == 1 &&
             EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_GET_TAG, 16, out + pt_len) == 1;
    EVP_CIPHER_CTX_free(cctx);
    return ok ? 0 : -1;
}

static int noise_decrypt(const uint8_t key[32], uint64_t nonce_counter,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ciphertext, size_t ct_len,
                         uint8_t *out)
{
    if (ct_len < 16) return -1;
    size_t pt_len = ct_len - 16;
    uint8_t nonce[12];
    build_nonce(nonce_counter, nonce);
    EVP_CIPHER_CTX *cctx = EVP_CIPHER_CTX_new();
    if (!cctx) return -1;
    int len = 0, flen = 0;
    int ok = EVP_DecryptInit_ex(cctx, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1 &&
             EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1 &&
             EVP_DecryptInit_ex(cctx, NULL, NULL, key, nonce) == 1 &&
             (aad_len == 0 || EVP_DecryptUpdate(cctx, NULL, &len, aad, (int)aad_len) == 1) &&
             (pt_len == 0 || EVP_DecryptUpdate(cctx, out, &len, ciphertext, (int)pt_len) == 1) &&
             EVP_CIPHER_CTX_ctrl(cctx, EVP_CTRL_AEAD_SET_TAG, 16, (void *)(ciphertext + pt_len)) == 1 &&
             EVP_DecryptFinal_ex(cctx, out + len, &flen) == 1;
    EVP_CIPHER_CTX_free(cctx);
    return ok ? 0 : -1;
}

#else /* ESP-IDF mbedTLS */

static int sha256_concat(const uint8_t *part1, size_t len1,
                         const uint8_t *part2, size_t len2,
                         uint8_t out[32])
{
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    int rc = mbedtls_sha256_starts(&ctx, 0);
    if (rc == 0 && len1 > 0) rc = mbedtls_sha256_update(&ctx, part1, len1);
    if (rc == 0 && len2 > 0) rc = mbedtls_sha256_update(&ctx, part2, len2);
    if (rc == 0) rc = mbedtls_sha256_finish(&ctx, out);
    mbedtls_sha256_free(&ctx);
    if (rc != 0) {
        memset(out, 0, 32);
        return -1;
    }
    return 0;
}

static void hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t out[32])
{
    const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!info || mbedtls_md_hmac(info, key, key_len, data, data_len, out) != 0) {
        memset(out, 0, 32);
    }
}

static int noise_encrypt(const uint8_t key[32], uint64_t nonce_counter,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *plaintext, size_t pt_len,
                         uint8_t *out)
{
    uint8_t nonce[12];
    build_nonce(nonce_counter, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int rc = mbedtls_chachapoly_setkey(&ctx, key);
    if (rc == 0) {
        rc = mbedtls_chachapoly_encrypt_and_tag(&ctx, pt_len, nonce, aad, aad_len,
                                                plaintext, out, out + pt_len);
    }
    mbedtls_chachapoly_free(&ctx);
    return rc == 0 ? 0 : -1;
}

static int noise_decrypt(const uint8_t key[32], uint64_t nonce_counter,
                         const uint8_t *aad, size_t aad_len,
                         const uint8_t *ciphertext, size_t ct_len,
                         uint8_t *out)
{
    if (ct_len < 16) return -1;
    size_t pt_len = ct_len - 16;
    uint8_t nonce[12];
    build_nonce(nonce_counter, nonce);
    mbedtls_chachapoly_context ctx;
    mbedtls_chachapoly_init(&ctx);
    int rc = mbedtls_chachapoly_setkey(&ctx, key);
    if (rc == 0) {
        rc = mbedtls_chachapoly_auth_decrypt(&ctx, pt_len, nonce, aad, aad_len,
                                             ciphertext + pt_len, ciphertext, out);
    }
    mbedtls_chachapoly_free(&ctx);
    return rc == 0 ? 0 : -1;
}

#endif

static void mix_hash(uint8_t h[32], const uint8_t *data, size_t len)
{
    sha256_concat(h, 32, data, len, h);
}

static void hkdf2(uint8_t ck[32], const uint8_t *ikm, size_t ikm_len,
                  uint8_t out1[32], uint8_t out2[32])
{
    uint8_t prk[32];
    hmac_sha256(ck, 32, ikm, ikm_len, prk);

    uint8_t one = 0x01;
    hmac_sha256(prk, 32, &one, 1, out1);

    uint8_t buf[33];
    memcpy(buf, out1, 32);
    buf[32] = 0x02;
    hmac_sha256(prk, 32, buf, 33, out2);
}

sv2_noise_ctx_t *sv2_noise_create(void)
{
    sv2_noise_ctx_t *ctx = calloc(1, sizeof(sv2_noise_ctx_t));
    if (!ctx) return NULL;

    ctx->secp_ctx = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    if (!ctx->secp_ctx) {
        free(ctx);
        return NULL;
    }

    uint8_t seed[32];
    sv2_fill_random(seed, sizeof(seed));
    if (!secp256k1_context_randomize(ctx->secp_ctx, seed)) {
        secp256k1_context_destroy(ctx->secp_ctx);
        free(ctx);
        return NULL;
    }
    return ctx;
}

void sv2_noise_destroy(sv2_noise_ctx_t *ctx)
{
    if (!ctx) return;
    memset(ctx->e_priv, 0, 32);
    memset(ctx->send_key, 0, 32);
    memset(ctx->recv_key, 0, 32);
    if (ctx->secp_ctx) {
        secp256k1_context_destroy(ctx->secp_ctx);
    }
    free(ctx);
}

static bool sv2_noise_selftest(secp256k1_context *secp_ctx)
{
    uint8_t seckey_a[32] = {0};
    uint8_t seckey_b[32] = {0};
    seckey_a[31] = 1;
    seckey_b[31] = 2;

    uint8_t ell_a[64], ell_b[64];
    if (!secp256k1_ellswift_create(secp_ctx, ell_a, seckey_a, NULL) ||
        !secp256k1_ellswift_create(secp_ctx, ell_b, seckey_b, NULL)) {
        return false;
    }

    uint8_t shared_a[32], shared_b[32];
    if (!secp256k1_ellswift_xdh(secp_ctx, shared_a, ell_a, ell_b, seckey_a, 0,
                                secp256k1_ellswift_xdh_hash_function_bip324, NULL) ||
        !secp256k1_ellswift_xdh(secp_ctx, shared_b, ell_a, ell_b, seckey_b, 1,
                                secp256k1_ellswift_xdh_hash_function_bip324, NULL)) {
        return false;
    }
    return memcmp(shared_a, shared_b, 32) == 0;
}

int sv2_noise_handshake(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                        const uint8_t *authority_pubkey)
{
    if (!ctx) return SV2_NOISE_ERR;
    int64_t hs_start_us = esp_timer_get_time();

    static bool selftest_done = false;
    if (!selftest_done) {
        if (!sv2_noise_selftest(ctx->secp_ctx)) {
            ESP_LOGE(TAG, "secp256k1 ellswift self-test failed");
            return SV2_NOISE_ERR;
        }
        selftest_done = true;
    }

    if (sha256_concat((const uint8_t *)NOISE_PROTOCOL_NAME,
                      strlen(NOISE_PROTOCOL_NAME), NULL, 0, ctx->h) != 0) {
        return SV2_NOISE_ERR;
    }
    memcpy(ctx->ck, ctx->h, 32);

    static const uint8_t expected_h[32] = {
        46, 180, 120, 129, 32, 142, 158, 238, 31, 102, 159, 103, 198, 110, 231, 14,
        169, 234, 136, 9, 13, 80, 63, 232, 48, 220, 75, 200, 62, 41, 191, 16
    };
    if (memcmp(ctx->h, expected_h, 32) != 0) {
        ESP_LOGE(TAG, "Initial protocol hash mismatch");
        return SV2_NOISE_ERR;
    }

    /* MixHash(empty prologue) */
    mix_hash(ctx->h, (const uint8_t *)"", 0);

    sv2_fill_random(ctx->e_priv, 32);
    uint8_t auxrand[32];
    sv2_fill_random(auxrand, sizeof(auxrand));
    if (!secp256k1_ellswift_create(ctx->secp_ctx, ctx->e_pub_encoded,
                                   ctx->e_priv, auxrand)) {
        ESP_LOGE(TAG, "Failed to generate ephemeral key");
        return SV2_NOISE_ERR;
    }

    /* Process 'e' token and EncryptAndHash(empty) */
    mix_hash(ctx->h, ctx->e_pub_encoded, 64);
    mix_hash(ctx->h, (const uint8_t *)"", 0);

    if (noise_send_all(transport, ctx->e_pub_encoded, 64) != SV2_NOISE_OK) {
        return SV2_NOISE_ERR;
    }

    uint8_t resp[234];
    if (noise_recv_exact(transport, resp, 234, HANDSHAKE_TIMEOUT_MS, false) != SV2_NOISE_OK) {
        ESP_LOGE(TAG, "Failed to receive Noise Act 2 response");
        return SV2_NOISE_ERR;
    }

    const uint8_t *re_pub = resp;
    mix_hash(ctx->h, re_pub, 64);

    uint8_t shared[32];
    if (!secp256k1_ellswift_xdh(ctx->secp_ctx, shared,
                                ctx->e_pub_encoded, re_pub,
                                ctx->e_priv, 0,
                                secp256k1_ellswift_xdh_hash_function_bip324,
                                NULL)) {
        ESP_LOGE(TAG, "ECDH #1 failed");
        return SV2_NOISE_ERR;
    }

    uint8_t temp_k[32];
    hkdf2(ctx->ck, shared, 32, ctx->ck, temp_k);

    uint8_t rs_static[64];
    if (noise_decrypt(temp_k, 0, ctx->h, 32, resp + 64, 80, rs_static) != 0) {
        ESP_LOGE(TAG, "Failed to decrypt responder static key");
        return SV2_NOISE_ERR;
    }
    mix_hash(ctx->h, resp + 64, 80);

    uint8_t shared2[32];
    if (!secp256k1_ellswift_xdh(ctx->secp_ctx, shared2,
                                ctx->e_pub_encoded, rs_static,
                                ctx->e_priv, 0,
                                secp256k1_ellswift_xdh_hash_function_bip324,
                                NULL)) {
        ESP_LOGE(TAG, "ECDH #2 failed");
        return SV2_NOISE_ERR;
    }

    uint8_t temp_k2[32];
    hkdf2(ctx->ck, shared2, 32, ctx->ck, temp_k2);

    uint8_t sig_msg[74];
    if (noise_decrypt(temp_k2, 0, ctx->h, 32, resp + 144, 90, sig_msg) != 0) {
        ESP_LOGE(TAG, "Failed to decrypt responder certificate");
        return SV2_NOISE_ERR;
    }

    if (authority_pubkey) {
        secp256k1_pubkey decoded_pubkey;
        secp256k1_ellswift_decode(ctx->secp_ctx, &decoded_pubkey, rs_static);
        secp256k1_xonly_pubkey xonly_pk;
        int pk_parity = 0;
        if (!secp256k1_xonly_pubkey_from_pubkey(ctx->secp_ctx, &xonly_pk, &pk_parity, &decoded_pubkey)) {
            ESP_LOGE(TAG, "Failed to extract x-only pubkey from server key");
            return SV2_NOISE_ERR;
        }
        uint8_t xonly_bytes[32];
        secp256k1_xonly_pubkey_serialize(ctx->secp_ctx, xonly_bytes, &xonly_pk);

        uint8_t sig_hash[32];
        if (sha256_concat(sig_msg, 10, xonly_bytes, sizeof(xonly_bytes), sig_hash) != 0) {
            return SV2_NOISE_ERR;
        }

        secp256k1_xonly_pubkey auth_pk;
        if (!secp256k1_xonly_pubkey_parse(ctx->secp_ctx, &auth_pk, authority_pubkey)) {
            ESP_LOGE(TAG, "Invalid authority public key");
            return SV2_NOISE_ERR;
        }

        const uint8_t *schnorr_sig = sig_msg + 10;
        if (!secp256k1_schnorrsig_verify(ctx->secp_ctx, schnorr_sig, sig_hash, 32, &auth_pk)) {
            ESP_LOGE(TAG, "Server certificate Schnorr verification failed");
            return SV2_NOISE_ERR;
        }
        ESP_LOGI(TAG, "Server certificate verified OK");
    } else {
        ESP_LOGW(TAG, "SV2 Noise handshake without authority key verification");
    }

    hkdf2(ctx->ck, (const uint8_t *)"", 0, ctx->send_key, ctx->recv_key);
    memset(ctx->e_priv, 0, 32);
    memset(ctx->ck, 0, 32);
    memset(ctx->h, 0, 32);
    ctx->send_nonce = 0;
    ctx->recv_nonce = 0;
    ctx->handshake_complete = true;

    int64_t elapsed_ms = (esp_timer_get_time() - hs_start_us) / 1000;
    ESP_LOGI(TAG, "Noise handshake complete (%ld ms)", (long)elapsed_ms);
    return SV2_NOISE_OK;
}

int sv2_noise_send(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                   const uint8_t *frame, int frame_len)
{
    if (!ctx || !ctx->handshake_complete || frame_len < SV2_FRAME_HEADER_SIZE) {
        return SV2_NOISE_ERR;
    }

    int payload_len = frame_len - SV2_FRAME_HEADER_SIZE;
    if (payload_len <= 0) {
        uint8_t enc_hdr[22];
        if (noise_encrypt(ctx->send_key, ctx->send_nonce++, NULL, 0,
                          frame, SV2_FRAME_HEADER_SIZE, enc_hdr) != 0) {
            return SV2_NOISE_ERR;
        }
        return noise_send_all(transport, enc_hdr, 22);
    }

    int total_len = 22 + payload_len + 16;
    uint8_t *out = malloc((size_t)total_len);
    if (!out) return SV2_NOISE_ERR;

    if (noise_encrypt(ctx->send_key, ctx->send_nonce++, NULL, 0,
                      frame, SV2_FRAME_HEADER_SIZE, out) != 0 ||
        noise_encrypt(ctx->send_key, ctx->send_nonce++, NULL, 0,
                      frame + SV2_FRAME_HEADER_SIZE, (size_t)payload_len, out + 22) != 0) {
        free(out);
        return SV2_NOISE_ERR;
    }

    int ret = noise_send_all(transport, out, total_len);
    free(out);
    return ret;
}

int sv2_noise_recv_timeout(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                           uint8_t hdr_out[6], uint8_t *payload_out,
                           int max_payload_len, int *payload_len_out, int timeout_ms)
{
    if (!ctx || !ctx->handshake_complete) {
        return SV2_NOISE_ERR;
    }

    *payload_len_out = 0;

    uint8_t enc_hdr[22];
    int rc = noise_recv_exact(transport, enc_hdr, 22, timeout_ms, true);
    if (rc != SV2_NOISE_OK) {
        return rc;
    }

    if (noise_decrypt(ctx->recv_key, ctx->recv_nonce++, NULL, 0,
                      enc_hdr, 22, hdr_out) != 0) {
        ESP_LOGE(TAG, "Failed to decrypt SV2 frame header");
        return SV2_NOISE_ERR;
    }

    sv2_frame_header_t hdr;
    sv2_parse_frame_header(hdr_out, &hdr);
    if (hdr.msg_length == 0) {
        return SV2_NOISE_OK;
    }

    if ((int)hdr.msg_length > max_payload_len) {
        ESP_LOGE(TAG, "SV2 payload too large: %lu > %d", (unsigned long)hdr.msg_length, max_payload_len);
        return SV2_NOISE_ERR;
    }

    int enc_len = (int)hdr.msg_length + 16;
    uint8_t *enc_payload = malloc((size_t)enc_len);
    if (!enc_payload) return SV2_NOISE_ERR;

    if (noise_recv_exact(transport, enc_payload, enc_len, TRANSPORT_TIMEOUT_MS, false) != SV2_NOISE_OK) {
        free(enc_payload);
        return SV2_NOISE_ERR;
    }

    if (noise_decrypt(ctx->recv_key, ctx->recv_nonce++, NULL, 0,
                      enc_payload, (size_t)enc_len, payload_out) != 0) {
        ESP_LOGE(TAG, "Failed to decrypt SV2 payload");
        free(enc_payload);
        return SV2_NOISE_ERR;
    }

    free(enc_payload);
    *payload_len_out = (int)hdr.msg_length;
    return SV2_NOISE_OK;
}

int sv2_noise_recv(sv2_noise_ctx_t *ctx, esp_transport_handle_t transport,
                   uint8_t hdr_out[6], uint8_t *payload_out,
                   int max_payload_len, int *payload_len_out)
{
    return sv2_noise_recv_timeout(ctx, transport, hdr_out, payload_out,
                                  max_payload_len, payload_len_out, RECV_TIMEOUT_MS);
}
