/*
 * Self-contained SHA-256 / HMAC-SHA256 and small constant-time helpers.
 * No OpenSSL/BoringSSL dependency: the library only needs libc.
 */
#ifndef UHIDBRIDGE_CRYPTO_H
#define UHIDBRIDGE_CRYPTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHA256_DIGEST_SIZE 32u
#define SHA256_BLOCK_SIZE 64u
#define HMAC_SHA256_SIZE 32u

typedef struct {
    uint32_t state[8];
    uint64_t bitlen; /* number of complete data bits already compressed */
    uint8_t data[SHA256_BLOCK_SIZE];
    size_t datalen;
} sha256_ctx;

void sha256_init(sha256_ctx *ctx);
void sha256_update(sha256_ctx *ctx, const uint8_t *data, size_t len);
void sha256_final(sha256_ctx *ctx, uint8_t hash[SHA256_DIGEST_SIZE]);
void sha256(const uint8_t *data, size_t len, uint8_t out[SHA256_DIGEST_SIZE]);

typedef struct {
    sha256_ctx inner;
    sha256_ctx outer;
} hmac_sha256_ctx;

void hmac_sha256_init(hmac_sha256_ctx *ctx, const uint8_t *key, size_t key_len);
void hmac_sha256_update(hmac_sha256_ctx *ctx, const uint8_t *data, size_t len);
void hmac_sha256_final(hmac_sha256_ctx *ctx, uint8_t mac[HMAC_SHA256_SIZE]);
void hmac_sha256(const uint8_t *key, size_t key_len, const uint8_t *data,
                 size_t len, uint8_t out[HMAC_SHA256_SIZE]);

/* ---- ChaCha20-Poly1305 AEAD (RFC 8439) for the optional encrypted record layer ---- */
#define CHACHA20_KEY_SIZE 32u
#define CHACHA20_NONCE_SIZE 12u
#define POLY1305_TAG_SIZE 16u

/* Raw ChaCha20 block function (used for the RFC 8439 test vectors and the
 * Poly1305 one-time key). */
void chacha20_block(const uint8_t key[CHACHA20_KEY_SIZE],
                    const uint8_t nonce[CHACHA20_NONCE_SIZE], uint32_t counter,
                    uint8_t out[64]);

/* Raw Poly1305 MAC (RFC 8439 section 2.5). */
void poly1305_mac(const uint8_t key[32], const uint8_t *msg, size_t msg_len,
                  uint8_t mac[POLY1305_TAG_SIZE]);

/* AEAD_CHACHA20_POLY1305 encryption (RFC 8439 section 2.8). The ChaCha20
 * counter starts at 1; the Poly1305 one-time key comes from block 0.
 * ciphertext must have room for plaintext_len bytes (may alias plaintext). */
void chacha20_poly1305_encrypt(const uint8_t key[CHACHA20_KEY_SIZE],
                               const uint8_t nonce[CHACHA20_NONCE_SIZE],
                               const uint8_t *aad, size_t aad_len,
                               const uint8_t *plaintext, size_t plaintext_len,
                               uint8_t *ciphertext, uint8_t tag[POLY1305_TAG_SIZE]);

/* Verifies the tag in constant time and only then decrypts. Returns 0 on
 * success, -1 when authentication fails (plaintext is not written). */
int chacha20_poly1305_decrypt(const uint8_t key[CHACHA20_KEY_SIZE],
                              const uint8_t nonce[CHACHA20_NONCE_SIZE],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *ciphertext, size_t ciphertext_len,
                              uint8_t *plaintext, const uint8_t tag[POLY1305_TAG_SIZE]);

/*
 * Per-session transport keys for the optional encrypted record layer.
 *   PRK    = HMAC-SHA256(key = PSK, "wifihid/v1/session-key" || auth_nonce)
 *   c2s    = HMAC-SHA256(key = PRK, "c2s" || 0x01)
 *   s2c    = HMAC-SHA256(key = PRK, "s2c" || 0x01)
 * auth_nonce is the 32-byte AUTH_CHALLENGE nonce of the connection, so keys
 * are fresh for every session even though the PSK is long-lived.
 */
void crypto_derive_session_keys(const uint8_t psk[32], const uint8_t auth_nonce[32],
                                uint8_t c2s_key[32], uint8_t s2c_key[32]);

/* Constant-time comparison for fixed-size secrets/tags. */
bool crypto_constant_time_equal(const uint8_t *a, const uint8_t *b, size_t len);

/* Wipe memory that held key material; the compiler may not elide the writes. */
void crypto_secure_zero(void *ptr, size_t len);

/* out must have room for 2*len + 1 bytes. Returns out. */
const char *crypto_hex_encode(const uint8_t *data, size_t len, char *out);

/* Decodes exactly 2*out_len hex characters. Returns 0 on success, -1 otherwise. */
int crypto_hex_decode(const char *hex, uint8_t *out, size_t out_len);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_CRYPTO_H */
