/*
 * Wire Protocol v1 client framing (portable core, shared by the ESP firmware
 * and the host-side test/simulator binaries).
 *
 * Header (6 bytes, little-endian):
 *   Magic(2B: 0x57 0x4B) | Version(1B: 0x01) | Type(1B) | Length(u16 LE) | Payload
 */
#ifndef WH_PROTO_H
#define WH_PROTO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_MAGIC_0 0x57u
#define WH_MAGIC_1 0x4Bu
#define WH_VERSION 0x01u
#define WH_HEADER_SIZE 6u
#define WH_MAX_PAYLOAD 64u
#define WH_MAX_FRAME (WH_HEADER_SIZE + WH_MAX_PAYLOAD)

enum wh_msg_type {
    WH_MSG_AUTH_CHALLENGE = 0x01,
    WH_MSG_AUTH_RESPONSE = 0x02,
    WH_MSG_AUTH_RESULT = 0x03,
    WH_MSG_DEV_CONFIG = 0x04,
    WH_MSG_CRYPTO_REQUEST = 0x05,
    WH_MSG_CRYPTO_ACCEPT = 0x06,
    WH_MSG_KBD_REPORT = 0x10,
    WH_MSG_KBD_LED = 0x11,
    WH_MSG_MOUSE_REPORT = 0x20,
    WH_MSG_PING = 0xFE,
    WH_MSG_PONG = 0xFF,
    WH_MSG_ENCRYPTED = 0x7F,
};

#define WH_VERSION_ENCRYPTED 0x81u
#define WH_CRYPTO_MODE_CHACHA20_POLY1305 0x01u
#define WH_ENC_HEADER_LEN 14u /* 6 header bytes + 8 sequence bytes */
#define WH_ENC_TAG_LEN 16u
#define WH_ENC_MAX_RECORD (WH_ENC_HEADER_LEN + WH_MAX_FRAME + WH_ENC_TAG_LEN)

#define WH_AUTH_OK 0x00u
#define WH_AUTH_FAIL 0x01u
#define WH_CONFIG_KBD 0x01u
#define WH_CONFIG_MOUSE 0x02u
#define WH_CONFIG_MASK (WH_CONFIG_KBD | WH_CONFIG_MOUSE)

#define WH_PSK_SIZE 32u
#define WH_NONCE_SIZE 32u
#define WH_HMAC_SIZE 32u

typedef struct {
    uint8_t type;
    uint16_t length;
    uint8_t payload[WH_MAX_PAYLOAD];
} wh_frame;

typedef struct {
    uint8_t buf[WH_MAX_FRAME];
    size_t len;
} wh_parser;

void wh_parser_init(wh_parser *p);
size_t wh_parser_feed(wh_parser *p, const uint8_t *data, size_t len);
/* 1 complete frame, 0 need more bytes, <0 framing violation/unsupported type */
int wh_parser_next(wh_parser *p, wh_frame *out);
int wh_expected_length(uint8_t type);
size_t wh_build_frame(uint8_t type, const uint8_t *payload, size_t payload_len,
                      uint8_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* WH_PROTO_H */
