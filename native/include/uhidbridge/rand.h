/*
 * CSPRNG wrapper. Never falls back to rand()/time(): if the kernel cannot
 * supply randomness the caller must fail closed (refuse to start / drop conn).
 */
#ifndef UHIDBRIDGE_RAND_H
#define UHIDBRIDGE_RAND_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Fills buf with len cryptographically secure random bytes.
 * Returns 0 on success, negative errno on failure. */
int rand_bytes(uint8_t *buf, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_RAND_H */
