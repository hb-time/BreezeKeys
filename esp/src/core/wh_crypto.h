/*
 * Self-contained SHA-256 / HMAC-SHA256 and small constant-time helpers.
 * No OpenSSL/BoringSSL dependency: the library only needs libc.
 */
#ifndef WH_CRYPTO_H
#define WH_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_SHA256_DIGEST_SIZE 32u
#define WH_SHA256_BLOCK_SIZE 64u
#define WH_HMAC_SIZE 32u

typedef struct {
    uint32_t state[8];
    uint64_t bitlen; /* number of complete data bits already compressed */
    uint8_t data[WH_SHA256_BLOCK_SIZE];
    size_t datalen;
} wh_sha256_ctx;

void wh_sha256_init(wh_sha256_ctx *ctx);
void wh_sha256_update(wh_sha256_ctx *ctx, const uint8_t *data, size_t len);
void wh_sha256_final(wh_sha256_ctx *ctx, uint8_t hash[WH_SHA256_DIGEST_SIZE]);
void wh_sha256(const uint8_t *data, size_t len, uint8_t out[WH_SHA256_DIGEST_SIZE]);

typedef struct {
    wh_sha256_ctx inner;
    wh_sha256_ctx outer;
} wh_hmac_ctx;

void wh_hmac_init(wh_hmac_ctx *ctx, const uint8_t *key, size_t key_len);
void wh_hmac_update(wh_hmac_ctx *ctx, const uint8_t *data, size_t len);
void wh_hmac_final(wh_hmac_ctx *ctx, uint8_t mac[WH_HMAC_SIZE]);
void wh_hmac(const uint8_t *key, size_t key_len, const uint8_t *data,
                 size_t len, uint8_t out[WH_HMAC_SIZE]);

/* ---- ChaCha20-Poly1305 AEAD (RFC 8439) for the optional encrypted record layer ---- */
#define WH_CHACHA20_KEY_SIZE 32u
#define WH_CHACHA20_NONCE_SIZE 12u
#define WH_POLY1305_TAG_SIZE 16u

/* Raw ChaCha20 block function (used for the RFC 8439 test vectors and the
 * Poly1305 one-time key). */
void wh_chacha20_block(const uint8_t key[WH_CHACHA20_KEY_SIZE],
                    const uint8_t nonce[WH_CHACHA20_NONCE_SIZE], uint32_t counter,
                    uint8_t out[64]);

/* Raw Poly1305 MAC (RFC 8439 section 2.5). */
void wh_poly1305_mac(const uint8_t key[32], const uint8_t *msg, size_t msg_len,
                  uint8_t mac[WH_POLY1305_TAG_SIZE]);

/* AEAD_CHACHA20_POLY1305 encryption (RFC 8439 section 2.8). The ChaCha20
 * counter starts at 1; the Poly1305 one-time key comes from block 0.
 * ciphertext must have room for plaintext_len bytes (may alias plaintext). */
void wh_aead_encrypt(const uint8_t key[WH_CHACHA20_KEY_SIZE],
                               const uint8_t nonce[WH_CHACHA20_NONCE_SIZE],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *plaintext, size_t plaintext_len,
                               uint8_t *ciphertext, uint8_t tag[WH_POLY1305_TAG_SIZE]);

/* Verifies the tag in constant time and only then decrypts. Returns 0 on
 * success, -1 when authentication fails (plaintext is not written). */
int wh_aead_decrypt(const uint8_t key[WH_CHACHA20_KEY_SIZE],
                              const uint8_t nonce[WH_CHACHA20_NONCE_SIZE],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *ciphertext, size_t ciphertext_len,
                              uint8_t *plaintext, const uint8_t tag[WH_POLY1305_TAG_SIZE]);

/*
 * Per-session transport keys for the optional encrypted record layer.
 *   PRK    = HMAC-wh_sha256(key = PSK, "wifihid/v1/session-key" || auth_nonce)
 *   c2s    = HMAC-wh_sha256(key = PRK, "c2s" || 0x01)
 *   s2c    = HMAC-wh_sha256(key = PRK, "s2c" || 0x01)
 * auth_nonce is the 32-byte AUTH_CHALLENGE nonce of the connection, so keys
 * are fresh for every session even though the PSK is long-lived.
 */
void wh_derive_session_keys(const uint8_t psk[32], const uint8_t auth_nonce[32],
                                uint8_t c2s_key[32], uint8_t s2c_key[32]);

/* Constant-time comparison for fixed-size secrets/tags. */
bool wh_ct_equal(const uint8_t *a, const uint8_t *b, size_t len);

/* Wipe memory that held key material; the compiler may not elide the writes. */
void wh_secure_zero(void *ptr, size_t len);

/* out must have room for 2*len + 1 bytes. Returns out. */
const char *wh_hex_encode(const uint8_t *data, size_t len, char *out);

/* Decodes exactly 2*out_len hex characters. Returns 0 on success, -1 otherwise. */
int wh_hex_decode(const char *hex, uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif /* WH_CRYPTO_H */
