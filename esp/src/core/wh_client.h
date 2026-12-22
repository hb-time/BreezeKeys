/*
 * Wire Protocol v1 client session for the Wi-Fi HID hardware controller.
 *
 * Transport-agnostic POSIX/lwIP sockets (blocking recv with poll timeouts,
 * TCP_NODELAY). Performs HMAC-SHA256 challenge-response authentication,
 * optional ChaCha20-Poly1305 record-layer negotiation (CRYPTO_REQUEST /
 * CRYPTO_ACCEPT) and strict sequence checking on inbound records.
 *
 * The platform must provide wh_port_now_ms() (monotonic milliseconds, only
 * used for handshake deadlines and PING/PONG RTT).
 */
#ifndef WH_CLIENT_H
#define WH_CLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "wh_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

uint64_t wh_port_now_ms(void);

typedef struct {
    int fd;
    bool auth_ok;
    bool encrypted;
    uint8_t tx_key[32]; /* client -> server (c2s) */
    uint8_t rx_key[32]; /* server -> client (s2c) */
    uint64_t tx_seq;
    uint64_t rx_seq;
    wh_parser parser;
    uint8_t raw[WH_ENC_MAX_RECORD * 2];
    size_t raw_len;

    /* Events latched by wh_session_poll() (cleared at the start of each call). */
    bool has_pong_event;
    bool has_led_event;
    uint8_t last_led;
    uint32_t last_pong_rtt_ms;
    uint64_t last_pong_ts;
    uint64_t frames_tx;
    uint64_t frames_rx;
} wh_session;

void wh_session_init(wh_session *s);

/* Connects, authenticates and (when encrypt is true) negotiates the encrypted
 * record layer. Returns 0 on success (session is now ACTIVE), -1 on error with
 * a human-readable message in err. The socket is closed on failure. */
int wh_session_connect(wh_session *s, const char *ip, uint16_t port,
                       const uint8_t psk[32], bool encrypt,
                       char *err, size_t errlen);

void wh_session_close(wh_session *s);

/* Sends one frame (wrapped in an encrypted record when negotiated). */
int wh_session_send_frame(wh_session *s, uint8_t type, const uint8_t *payload,
                          size_t payload_len, char *err, size_t errlen);
int wh_session_send_config(wh_session *s, uint8_t cfg, char *err, size_t errlen);
int wh_session_send_kbd(wh_session *s, const uint8_t report[8], char *err, size_t errlen);
int wh_session_send_mouse(wh_session *s, const uint8_t report[7], char *err, size_t errlen);
int wh_session_send_ping(wh_session *s, uint64_t timestamp, char *err, size_t errlen);

/* Waits up to timeout_ms for inbound data, decoding frames/records.
 * Returns 1 if any PONG/LED event was latched, 0 on timeout, -1 on error
 * (connection closed, protocol violation, decryption/sequence failure).
 * On -1 the caller must call wh_session_close(). */
int wh_session_poll(wh_session *s, int timeout_ms, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif

#endif /* WH_CLIENT_H */
