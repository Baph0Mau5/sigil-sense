#include "lora_crypto.h"
#include <string.h>
#include "mbedtls/aes.h"
#include "mbedtls/sha256.h"

bool lc_aes_ctr(const uint8_t *key, size_t keylen, const uint8_t iv[16], uint8_t *buf, size_t n) {
    mbedtls_aes_context c;
    uint8_t nonce[16], stream[16];
    size_t off = 0;
    memcpy(nonce, iv, 16);
    mbedtls_aes_init(&c);
    bool ok = mbedtls_aes_setkey_enc(&c, key, (unsigned)(keylen * 8)) == 0 &&
              mbedtls_aes_crypt_ctr(&c, n, &off, nonce, stream, buf, buf) == 0;
    mbedtls_aes_free(&c);
    return ok;
}
void lc_sha256(const uint8_t *p, size_t n, uint8_t out[32]) { mbedtls_sha256(p, n, out, 0); }

static void hmac2(const uint8_t secret[16], const uint8_t *msg, size_t n, uint8_t mac[2]) {
    uint8_t k[64] = { 0 }, ipad[64], opad[64], inner[32], outer[32];
    memcpy(k, secret, 16);                               // 32-byte key: the secret then zeros
    for (int i = 0; i < 64; i++) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
    mbedtls_sha256_context c;
    mbedtls_sha256_init(&c);
    mbedtls_sha256_starts(&c, 0); mbedtls_sha256_update(&c, ipad, 64); mbedtls_sha256_update(&c, msg, n); mbedtls_sha256_finish(&c, inner);
    mbedtls_sha256_starts(&c, 0); mbedtls_sha256_update(&c, opad, 64); mbedtls_sha256_update(&c, inner, 32); mbedtls_sha256_finish(&c, outer);
    mbedtls_sha256_free(&c);
    mac[0] = outer[0]; mac[1] = outer[1];
}
size_t lc_mc_encrypt(const uint8_t secret[16], const uint8_t *plain, size_t n, uint8_t *out, size_t cap) {
    size_t blocks = (n + 15) / 16, len = 2 + blocks * 16;
    if (!n || len > cap) return 0;
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    mbedtls_aes_setkey_enc(&c, secret, 128);
    for (size_t b = 0; b < blocks; b++) {
        uint8_t blk[16] = { 0 };
        size_t k = n - b * 16 < 16 ? n - b * 16 : 16;
        memcpy(blk, plain + b * 16, k);
        mbedtls_aes_crypt_ecb(&c, MBEDTLS_AES_ENCRYPT, blk, out + 2 + b * 16);
    }
    mbedtls_aes_free(&c);
    hmac2(secret, out + 2, blocks * 16, out);
    return len;
}
size_t lc_mc_decrypt(const uint8_t secret[16], const uint8_t *blob, size_t n, uint8_t *out, size_t cap) {
    if (n < 2 + 16 || (n - 2) % 16) return 0;
    uint8_t mac[2];
    hmac2(secret, blob + 2, n - 2, mac);
    if (memcmp(mac, blob, 2) || n - 2 > cap) return 0;
    mbedtls_aes_context c;
    mbedtls_aes_init(&c);
    mbedtls_aes_setkey_dec(&c, secret, 128);
    for (size_t b = 0; b < (n - 2) / 16; b++) mbedtls_aes_crypt_ecb(&c, MBEDTLS_AES_DECRYPT, blob + 2 + b * 16, out + b * 16);
    mbedtls_aes_free(&c);
    return n - 2;
}
uint8_t lc_mc_chan_hash(const uint8_t secret[16]) {
    uint8_t h[32];
    lc_sha256(secret, 16, h);
    return h[0];
}
