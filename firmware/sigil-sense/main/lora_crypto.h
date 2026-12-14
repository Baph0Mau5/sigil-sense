// Encryption used by the meshes, on top of mbedtls (the firmware's TLS library; the PC tests
// compile the same mbedtls sources from ESP-IDF).
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Meshtastic channels: AES-CTR with a 16 or 32 byte key; encrypts and decrypts in place.
bool lc_aes_ctr(const uint8_t *key, size_t keylen, const uint8_t iv[16], uint8_t *buf, size_t n);
void lc_sha256(const uint8_t *p, size_t n, uint8_t out[32]);
// MeshCore channels: "encrypt then MAC". The 16-byte secret is the AES-128 key (ECB, last
// block zero padded); the MAC is HMAC-SHA256 keyed with the secret padded to 32 bytes, cut to
// 2 bytes and placed before the ciphertext.
size_t lc_mc_encrypt(const uint8_t secret[16], const uint8_t *plain, size_t n, uint8_t *out, size_t cap);
// Checks the MAC and decrypts; returns the plaintext length (a multiple of 16), 0 if the MAC
// does not match.
size_t lc_mc_decrypt(const uint8_t secret[16], const uint8_t *blob, size_t n, uint8_t *out, size_t cap);
// MeshCore channel hash: the first byte of SHA-256 of the 16-byte secret.
uint8_t lc_mc_chan_hash(const uint8_t secret[16]);
