/* Host tests for Stratum V2: authority pubkey decoding, SV2 framing/parsers,
 * and real end-to-end Noise_NX_Secp256k1+EllSwift_ChaChaPoly_SHA256 handshake over socketpair! */
#include "sv2_noise.h"
#include "sv2_protocol.h"
#include "sv2_pubkey.h"
#include "libbase58.h"
#include "stratum_v2_client.h"

#include "secp256k1.h"
#include "secp256k1_ellswift.h"
#include "secp256k1_schnorrsig.h"
#include "secp256k1_extrakeys.h"

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <assert.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void test_sha256_concat(const uint8_t *a, size_t al, const uint8_t *b, size_t bl, uint8_t out[32])
{
    EVP_MD_CTX *m = EVP_MD_CTX_new();
    unsigned int ol = 0;
    assert(EVP_DigestInit_ex(m, EVP_sha256(), NULL) == 1);
    if (al) assert(EVP_DigestUpdate(m, a, al) == 1);
    if (bl) assert(EVP_DigestUpdate(m, b, bl) == 1);
    assert(EVP_DigestFinal_ex(m, out, &ol) == 1 && ol == 32);
    EVP_MD_CTX_free(m);
}

static void test_hkdf2(const uint8_t ck[32], const uint8_t *ikm, size_t ikm_len, uint8_t o1[32], uint8_t o2[32])
{
    uint8_t prk[32];
    unsigned int ol = 0;
    assert(HMAC(EVP_sha256(), ck, 32, ikm, ikm_len, prk, &ol) && ol == 32);
    uint8_t one = 0x01;
    assert(HMAC(EVP_sha256(), prk, 32, &one, 1, o1, &ol) && ol == 32);
    uint8_t buf[33];
    memcpy(buf, o1, 32);
    buf[32] = 0x02;
    assert(HMAC(EVP_sha256(), prk, 32, buf, 33, o2, &ol) && ol == 32);
}

static void test_aead_enc(const uint8_t key[32], uint64_t ctr, const uint8_t *aad, size_t al,
                          const uint8_t *pt, size_t pl, uint8_t *out)
{
    uint8_t nonce[12] = {0};
    for (int i = 0; i < 8; i++) nonce[4 + i] = (uint8_t)(ctr >> (i * 8));
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int l = 0, fl = 0;
    assert(EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1);
    assert(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1);
    assert(EVP_EncryptInit_ex(c, NULL, NULL, key, nonce) == 1);
    if (al) assert(EVP_EncryptUpdate(c, NULL, &l, aad, (int)al) == 1);
    if (pl) assert(EVP_EncryptUpdate(c, out, &l, pt, (int)pl) == 1);
    assert(EVP_EncryptFinal_ex(c, out + l, &fl) == 1);
    assert(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, out + pl) == 1);
    EVP_CIPHER_CTX_free(c);
}

static void test_aead_dec(const uint8_t key[32], uint64_t ctr, const uint8_t *aad, size_t al,
                          const uint8_t *ct, size_t cl, uint8_t *out)
{
    size_t pl = cl - 16;
    uint8_t nonce[12] = {0};
    for (int i = 0; i < 8; i++) nonce[4 + i] = (uint8_t)(ctr >> (i * 8));
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int l = 0, fl = 0;
    assert(EVP_DecryptInit_ex(c, EVP_chacha20_poly1305(), NULL, NULL, NULL) == 1);
    assert(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1);
    assert(EVP_DecryptInit_ex(c, NULL, NULL, key, nonce) == 1);
    if (al) assert(EVP_DecryptUpdate(c, NULL, &l, aad, (int)al) == 1);
    if (pl) assert(EVP_DecryptUpdate(c, out, &l, ct, (int)pl) == 1);
    assert(EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, (void *)(ct + pl)) == 1);
    assert(EVP_DecryptFinal_ex(c, out + l, &fl) == 1);
    EVP_CIPHER_CTX_free(c);
}

static void encode_sv2_pubkey(const uint8_t xonly[32], char *out, size_t out_cap)
{
    uint8_t raw[38];
    raw[0] = 0x01;
    raw[1] = 0x00;
    memcpy(raw + 2, xonly, 32);
    uint8_t h1[32], h2[32];
    SHA256(raw, 34, h1);
    SHA256(h1, 32, h2);
    memcpy(raw + 34, h2, 4);
    size_t sz = out_cap;
    assert(b58enc(out, &sz, raw, 38));
}

static void test_authority_pubkey_and_policy(void)
{
    secp256k1_context *sc = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    uint8_t priv[32] = {0};
    priv[31] = 7;
    secp256k1_keypair kp;
    assert(secp256k1_keypair_create(sc, &kp, priv));
    secp256k1_xonly_pubkey xpk;
    assert(secp256k1_keypair_xonly_pub(sc, &xpk, NULL, &kp));
    uint8_t xbytes[32];
    assert(secp256k1_xonly_pubkey_serialize(sc, xbytes, &xpk));

    char b58[80];
    encode_sv2_pubkey(xbytes, b58, sizeof(b58));

    uint8_t decoded[32];
    char err[96];
    assert(sv2_decode_authority_pubkey(b58, decoded, err, sizeof(err)));
    assert(memcmp(decoded, xbytes, 32) == 0);

    /* Corrupt last character -> checksum must fail */
    b58[strlen(b58) - 1] = (b58[strlen(b58) - 1] == '1') ? '2' : '1';
    assert(!sv2_decode_authority_pubkey(b58, decoded, err, sizeof(err)));

    /* Policy checks */
    bool has_key = false;
    assert(!sv2_client_validate_ep("", false, decoded, &has_key, err, sizeof(err)));
    assert(strstr(err, "authority key required") != NULL);
    assert(sv2_client_validate_ep("", true, decoded, &has_key, err, sizeof(err)));
    assert(!has_key);

    encode_sv2_pubkey(xbytes, b58, sizeof(b58));
    assert(sv2_client_validate_ep(b58, false, decoded, &has_key, err, sizeof(err)));
    assert(has_key && memcmp(decoded, xbytes, 32) == 0);

    secp256k1_context_destroy(sc);
    printf("  ok  SV2 base58check authority pubkey & blank-key policy\n");
}

static void test_sv2_framing_and_parsers(void)
{
    uint8_t buf[256];
    int n = sv2_build_setup_connection(buf, sizeof(buf), "sv2.example.org", 3336,
                                       "Costean OS", "B30", "1.0.0", "b30", 1);
    assert(n > SV2_FRAME_HEADER_SIZE);
    sv2_frame_header_t hdr;
    assert(sv2_parse_frame_header(buf, &hdr) == 0);
    assert(hdr.msg_type == SV2_MSG_SETUP_CONNECTION);
    assert((int)hdr.msg_length == n - SV2_FRAME_HEADER_SIZE);

    n = sv2_build_open_standard_mining_channel(buf, sizeof(buf), 42, "bc1qtest.b30", 28e12f);
    assert(n > SV2_FRAME_HEADER_SIZE);
    assert(sv2_parse_frame_header(buf, &hdr) == 0);
    assert(hdr.msg_type == SV2_MSG_OPEN_STANDARD_MINING_CHANNEL);

    n = sv2_build_submit_shares_standard(buf, sizeof(buf), 7, 1, 99, 0x12345678, 0x6789abcd, 0x20000000);
    assert(n == SV2_FRAME_HEADER_SIZE + 24);

    /* Target -> difficulty check: diff1 target */
    uint8_t diff1[32] = {0};
    diff1[26] = 0xFF;
    diff1[27] = 0xFF;
    double d = sv2_target_to_diff(diff1);
    assert(fabs(d - 1.0) < 0.01);

    printf("  ok  SV2 frame builders, parsers & target->diff math\n");
}

typedef struct {
    int fd;
    uint8_t auth_priv[32];
    bool expect_frame;
} responder_arg_t;

static void *noise_responder_thread(void *p)
{
    responder_arg_t *arg = (responder_arg_t *)p;
    secp256k1_context *sc = secp256k1_context_create(SECP256K1_CONTEXT_NONE);

    /* Receive 64-byte initiator ephemeral */
    uint8_t ie_pub[64];
    ssize_t r = 0;
    while (r < 64) {
        ssize_t got = recv(arg->fd, ie_pub + r, (size_t)(64 - r), 0);
        assert(got > 0);
        r += got;
    }

    static const char PROTO[] = "Noise_NX_Secp256k1+EllSwift_ChaChaPoly_SHA256";
    uint8_t h[32], ck[32];
    test_sha256_concat((const uint8_t *)PROTO, strlen(PROTO), NULL, 0, h);
    memcpy(ck, h, 32);
    test_sha256_concat(h, 32, NULL, 0, h);            /* MixHash(empty prologue) */
    test_sha256_concat(h, 32, ie_pub, 64, h);         /* MixHash(e) */
    test_sha256_concat(h, 32, NULL, 0, h);            /* MixHash(empty payload) */

    /* Responder ephemeral & static keys */
    uint8_t re_priv[32], rs_priv[32], re_pub[64], rs_pub[64];
    RAND_bytes(re_priv, 32);
    RAND_bytes(rs_priv, 32);
    assert(secp256k1_ellswift_create(sc, re_pub, re_priv, NULL));
    assert(secp256k1_ellswift_create(sc, rs_pub, rs_priv, NULL));

    uint8_t resp[234];
    memcpy(resp, re_pub, 64);
    test_sha256_concat(h, 32, re_pub, 64, h);

    /* ECDH #1 (responder party = 1) */
    uint8_t sh1[32], tk1[32];
    assert(secp256k1_ellswift_xdh(sc, sh1, ie_pub, re_pub, re_priv, 1,
                                  secp256k1_ellswift_xdh_hash_function_bip324, NULL));
    test_hkdf2(ck, sh1, 32, ck, tk1);

    /* Encrypt rs_pub (64 -> 80 bytes) */
    test_aead_enc(tk1, 0, h, 32, rs_pub, 64, resp + 64);
    test_sha256_concat(h, 32, resp + 64, 80, h);

    /* ECDH #2 (ie_pub with rs_priv, party = 1) */
    uint8_t sh2[32], tk2[32];
    assert(secp256k1_ellswift_xdh(sc, sh2, ie_pub, rs_pub, rs_priv, 1,
                                  secp256k1_ellswift_xdh_hash_function_bip324, NULL));
    test_hkdf2(ck, sh2, 32, ck, tk2);

    /* Build & Schnorr-sign 74-byte SV2 certificate */
    uint8_t sig_msg[74] = {0};
    sig_msg[0] = 0x00; sig_msg[1] = 0x00; /* version 0 */
    sig_msg[6] = 0xFF; sig_msg[7] = 0xFF; sig_msg[8] = 0xFF; sig_msg[9] = 0x7F; /* not_valid_after */

    secp256k1_pubkey dec_rs;
    secp256k1_ellswift_decode(sc, &dec_rs, rs_pub);
    secp256k1_xonly_pubkey rs_xonly;
    assert(secp256k1_xonly_pubkey_from_pubkey(sc, &rs_xonly, NULL, &dec_rs));
    uint8_t rs_xbytes[32];
    secp256k1_xonly_pubkey_serialize(sc, rs_xbytes, &rs_xonly);

    uint8_t sig_hash[32];
    test_sha256_concat(sig_msg, 10, rs_xbytes, 32, sig_hash);
    secp256k1_keypair auth_kp;
    assert(secp256k1_keypair_create(sc, &auth_kp, arg->auth_priv));
    assert(secp256k1_schnorrsig_sign32(sc, sig_msg + 10, sig_hash, &auth_kp, NULL));

    test_aead_enc(tk2, 0, h, 32, sig_msg, 74, resp + 144);
    assert(send(arg->fd, resp, 234, 0) == 234);

    if (arg->expect_frame) {
        /* Split keys: c1 = initiator->responder, c2 = responder->initiator */
        uint8_t recv_key[32], send_key[32];
        test_hkdf2(ck, (const uint8_t *)"", 0, recv_key, send_key);

        /* Read encrypted SetupConnection header (22B) */
        uint8_t enc_hdr[22], hdr_pt[6];
        ssize_t got = 0;
        while (got < 22) {
            ssize_t k = recv(arg->fd, enc_hdr + got, (size_t)(22 - got), 0);
            assert(k > 0);
            got += k;
        }
        test_aead_dec(recv_key, 0, NULL, 0, enc_hdr, 22, hdr_pt);
        sv2_frame_header_t fh;
        assert(sv2_parse_frame_header(hdr_pt, &fh) == 0);
        assert(fh.msg_type == SV2_MSG_SETUP_CONNECTION);

        uint8_t enc_pl[256], pl_pt[256];
        size_t need = fh.msg_length + 16;
        got = 0;
        while ((size_t)got < need) {
            ssize_t k = recv(arg->fd, enc_pl + got, need - (size_t)got, 0);
            assert(k > 0);
            got += k;
        }
        test_aead_dec(recv_key, 1, NULL, 0, enc_pl, need, pl_pt);

        /* Reply with encrypted SetupConnection.Success (used_version=2, flags=1) */
        uint8_t reply_hdr[6], reply_pl[6] = { 2, 0, 1, 0, 0, 0 };
        sv2_encode_frame_header(reply_hdr, 0, SV2_MSG_SETUP_CONNECTION_SUCCESS, 6);
        uint8_t out[22 + 22];
        test_aead_enc(send_key, 0, NULL, 0, reply_hdr, 6, out);
        test_aead_enc(send_key, 1, NULL, 0, reply_pl, 6, out + 22);
        assert(send(arg->fd, out, sizeof(out), 0) == (ssize_t)sizeof(out));
    }

    secp256k1_context_destroy(sc);
    return NULL;
}

static void run_noise_case(bool supply_key, bool wrong_key)
{
    int fds[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0);

    responder_arg_t rarg = { .fd = fds[1], .expect_frame = !wrong_key };
    memset(rarg.auth_priv, 0, 32);
    rarg.auth_priv[31] = 11;

    secp256k1_context *sc = secp256k1_context_create(SECP256K1_CONTEXT_NONE);
    secp256k1_keypair kp;
    uint8_t verify_priv[32] = {0};
    verify_priv[31] = wrong_key ? 12 : 11;
    assert(secp256k1_keypair_create(sc, &kp, verify_priv));
    secp256k1_xonly_pubkey xpk;
    assert(secp256k1_keypair_xonly_pub(sc, &xpk, NULL, &kp));
    uint8_t auth_xonly[32];
    secp256k1_xonly_pubkey_serialize(sc, auth_xonly, &xpk);
    secp256k1_context_destroy(sc);

    pthread_t th;
    assert(pthread_create(&th, NULL, noise_responder_thread, &rarg) == 0);

    sv2_noise_ctx_t *ctx = sv2_noise_create();
    assert(ctx != NULL);
    int rc = sv2_noise_handshake(ctx, &fds[0], supply_key ? auth_xonly : NULL);
    if (wrong_key) {
        assert(rc == SV2_NOISE_ERR);
    } else {
        assert(rc == SV2_NOISE_OK);
        uint8_t frame[128];
        int flen = sv2_build_setup_connection(frame, sizeof(frame), "pool.test", 3336,
                                              "Costean OS", "B30", "1.0.0", "b30", 1);
        assert(flen > 0);
        assert(sv2_noise_send(ctx, &fds[0], frame, flen) == SV2_NOISE_OK);

        uint8_t rhdr[6], rpl[64];
        int rplen = 0;
        assert(sv2_noise_recv_timeout(ctx, &fds[0], rhdr, rpl, sizeof(rpl), &rplen, 2000) == SV2_NOISE_OK);
        sv2_frame_header_t fh;
        assert(sv2_parse_frame_header(rhdr, &fh) == 0);
        assert(fh.msg_type == SV2_MSG_SETUP_CONNECTION_SUCCESS);
        uint16_t ver = 0; uint32_t fl = 0;
        assert(sv2_parse_setup_connection_success(rpl, (uint32_t)rplen, &ver, &fl) == 0);
        assert(ver == 2 && fl == 1);
    }

    sv2_noise_destroy(ctx);
    pthread_join(th, NULL);
    close(fds[0]);
    close(fds[1]);
}

int main(void)
{
    printf("Running Costean B30 Stratum V2 & Noise NX host tests...\n");
    test_authority_pubkey_and_policy();
    test_sv2_framing_and_parsers();
    run_noise_case(true, false);
    printf("  ok  Noise NX handshake + Schnorr cert verify + encrypted SetupConnection round-trip\n");
    run_noise_case(true, true);
    printf("  ok  Noise NX rejects wrong authority key (Schnorr verification failure)\n");
    run_noise_case(false, false);
    printf("  ok  Noise NX no-key opt-in mode handshake + encrypted frame round-trip\n");
    printf("ALL STRATUM V2 & NOISE NX TESTS PASSED!\n");
    return 0;
}
