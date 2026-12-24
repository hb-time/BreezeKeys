/*
 * Target -> ESP host-switch intent (UDP side channel).
 *
 * The PC target knows the ESP controller's LAN address from its accepted TCP
 * session, so it can ask the controller to change its active host without
 * touching Wire Protocol v1 (old phones/ESP builds keep working).
 *
 * Datagram (44 bytes, little-endian):
 *   0..1   magic "WS" (0x57 0x53)
 *   2      version 0x01
 *   3      delta  (int8: +1 next / -1 previous)
 *   4..11  timestamp (u64 LE, milliseconds since UNIX epoch, set by the PC)
 *   12..43 HMAC-SHA256(host PSK, bytes 0..11)
 *
 * The ESP only accepts the intent from the source IP of a paired host, only
 * when that host is the active one, verifies the HMAC with that host's PSK,
 * requires a strictly increasing timestamp (per host, RAM only) and applies a
 * short rate limit before switching. No key material is logged.
 */
#ifndef WH_SWITCH_H
#define WH_SWITCH_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_SWITCH_PORT 37653u
#define WH_SWITCH_VERSION 0x01u
#define WH_SWITCH_HEADER_LEN 12u
#define WH_SWITCH_DGRAM_LEN (WH_SWITCH_HEADER_LEN + 32u)
#define WH_SWITCH_RATE_MS 300u

/* Builds one intent datagram. Returns WH_SWITCH_DGRAM_LEN (or 0 on bad args). */
size_t wh_switch_build(uint64_t ts_ms, int8_t delta, const uint8_t psk[32],
                       uint8_t out[WH_SWITCH_DGRAM_LEN]);

/* Verifies magic/version/delta/HMAC. Returns 0 on success and writes the
 * timestamp/delta; -1 on any malformed or unauthenticated datagram. Replay and
 * rate checks are the caller's responsibility. */
int wh_switch_verify(const uint8_t *dgram, size_t len, const uint8_t psk[32],
                     uint64_t *ts_ms, int8_t *delta);

#ifdef __cplusplus
}
#endif

#endif /* WH_SWITCH_H */
