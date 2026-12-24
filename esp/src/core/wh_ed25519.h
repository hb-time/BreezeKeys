/*
 * Ed25519 signature verification for the OTA release manifest.
 *
 * Trimmed, verified-only subset of TweetNaCl
 * (https://tweetnacl.cr.yp.to/20140427/tweetnacl.c, public domain, written by
 * Daniel J. Bernstein, Bernard van Gastel, Wesley Janssen, Tanja Lange,
 * Peter Schwabe and Sjaak Smetsers). Only the SHA-512, field/curve and
 * verification paths are kept; key generation, signing, Salsa20, Poly1305 and
 * the box/secretbox APIs are intentionally absent from the firmware.
 *
 * The public key is compiled into the firmware (never the private key); the
 * manifest signature covers the *exact bytes* of the downloaded manifest.
 */
#ifndef WH_ED25519_H
#define WH_ED25519_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_ED25519_PUBLIC_KEY_SIZE 32u
#define WH_ED25519_SIGNATURE_SIZE 64u

/* Returns 0 when `sig` is a valid Ed25519 signature of `msg` by `pk`,
 * -1 otherwise (including malformed keys/signatures). Never writes to msg. */
int wh_ed25519_verify(const uint8_t pk[WH_ED25519_PUBLIC_KEY_SIZE],
                      const uint8_t *msg, size_t msg_len,
                      const uint8_t sig[WH_ED25519_SIGNATURE_SIZE]);

/* Streaming SHA-512 (exposed for the OTA manifest hash and host tests). */
#define WH_SHA512_DIGEST_SIZE 64u

typedef struct {
    uint8_t h[64];
    uint64_t total; /* bytes hashed so far */
    size_t len;     /* bytes currently buffered */
    uint8_t buf[128];
} wh_sha512_ctx;

void wh_sha512_init(wh_sha512_ctx *ctx);
void wh_sha512_update(wh_sha512_ctx *ctx, const uint8_t *data, size_t len);
void wh_sha512_final(wh_sha512_ctx *ctx, uint8_t out[WH_SHA512_DIGEST_SIZE]);
void wh_sha512(const uint8_t *data, size_t len, uint8_t out[WH_SHA512_DIGEST_SIZE]);

#ifdef __cplusplus
}
#endif

#endif /* WH_ED25519_H */
