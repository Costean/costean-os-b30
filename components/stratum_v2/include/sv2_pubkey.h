#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Decode a Stratum V2 base58check authority public key:
 * 2-byte version (0x01, 0x00 LE = 0x0001) + 32-byte x-only pubkey + 4-byte SHA256d checksum = 38 bytes.
 * Returns true on valid key (writes 32-byte x-only pubkey to out[32]).
 * On failure, writes a human-readable error into err_buf (if non-NULL) and returns false. */
bool sv2_decode_authority_pubkey(const char *b58_key, uint8_t out[32], char *err_buf, size_t err_cap);
