#include "sv2_pubkey.h"
#include "libbase58.h"
#include <stdio.h>
#include <string.h>

#ifdef COSTEAN_HOST_TEST
#include <openssl/sha.h>
static void sv2_sha256(const uint8_t *in, size_t len, uint8_t out[32])
{
    SHA256(in, len, out);
}
#else
#include "mbedtls/sha256.h"
static void sv2_sha256(const uint8_t *in, size_t len, uint8_t out[32])
{
    mbedtls_sha256(in, len, out, 0);
}
#endif

static void set_err(char *buf, size_t cap, const char *msg)
{
    if (buf && cap > 0) {
        snprintf(buf, cap, "%s", msg);
    }
}

bool sv2_decode_authority_pubkey(const char *b58_key, uint8_t out[32], char *err_buf, size_t err_cap)
{
    if (!b58_key || b58_key[0] == '\0') {
        set_err(err_buf, err_cap, "SV2 authority public key is empty");
        return false;
    }

    uint8_t decoded[64];
    size_t decoded_len = sizeof(decoded);
    if (!b58tobin(decoded, &decoded_len, b58_key, 0)) {
        set_err(err_buf, err_cap, "Invalid base58 characters in SV2 authority key");
        return false;
    }

    /* SV2 authority pubkey: 2-byte version + 32-byte x-only pubkey + 4-byte checksum = 38 bytes */
    if (decoded_len != 38) {
        set_err(err_buf, err_cap, "Invalid SV2 authority key length (expected 38 decoded bytes)");
        return false;
    }

    /* b58tobin right-aligns decoded bytes in the buffer */
    const uint8_t *data = decoded + (sizeof(decoded) - decoded_len);

    /* Verify version (0x0001 little-endian -> 0x01, 0x00) */
    if (data[0] != 0x01 || data[1] != 0x00) {
        set_err(err_buf, err_cap, "Unsupported SV2 authority key version");
        return false;
    }

    /* Verify 4-byte double-SHA256 base58check checksum */
    uint8_t h1[32], h2[32];
    sv2_sha256(data, 34, h1);
    sv2_sha256(h1, 32, h2);
    if (memcmp(h2, data + 34, 4) != 0) {
        set_err(err_buf, err_cap, "Invalid SV2 authority key checksum");
        return false;
    }

    if (out) {
        memcpy(out, data + 2, 32);
    }
    return true;
}
