/*
 * Wire Protocol v1 framing (TCP, little-endian).
 *
 * Header (6 bytes):
 *   Magic(2B: 0x57 0x4B) | Version(1B: 0x01) | Type(1B) |
 *   Length(2B uint16 LE) | Payload(Length bytes)
 *
 * Every message type has a fixed payload length. The parser validates the
 * magic/version/type as soon as those bytes arrive and rejects unknown types
 * or length mismatches immediately (fail closed, never buffer unbounded data).
 */
#ifndef UHIDBRIDGE_PROTOCOL_H
#define UHIDBRIDGE_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PROTO_MAGIC_0 0x57u
#define PROTO_MAGIC_1 0x4Bu
#define PROTO_VERSION 0x01u
#define PROTO_HEADER_SIZE 6u
#define PROTO_MAX_PAYLOAD 64u
#define PROTO_MAX_FRAME (PROTO_HEADER_SIZE + PROTO_MAX_PAYLOAD)

enum proto_msg_type {
    PROTO_MSG_AUTH_CHALLENGE = 0x01, /* S -> C, 32 bytes nonce            */
    PROTO_MSG_AUTH_RESPONSE = 0x02,  /* C -> S, 32 bytes HMAC-SHA256      */
    PROTO_MSG_AUTH_RESULT = 0x03,    /* S -> C, 1 byte  (0x00 ok/0x01 fail)*/
    PROTO_MSG_DEV_CONFIG = 0x04,     /* C -> S, 1 byte  (bit0 kbd/bit1 mouse)*/
    PROTO_MSG_CRYPTO_REQUEST = 0x05, /* C -> S, 1 byte mode (optional, Phase 6) */
    PROTO_MSG_CRYPTO_ACCEPT = 0x06,  /* S -> C, 1 byte mode; everything after is encrypted */
    PROTO_MSG_KBD_REPORT = 0x10,     /* C -> S, 8 bytes                   */
    PROTO_MSG_KBD_LED = 0x11,        /* S -> C, 1 byte LED mask           */
    PROTO_MSG_MOUSE_REPORT = 0x20,   /* C -> S, 7 bytes                   */
    PROTO_MSG_PING = 0xFE,           /* C -> S, 8 bytes uint64 LE         */
    PROTO_MSG_PONG = 0xFF,           /* S -> C, 8 bytes echoed timestamp  */
    /* Encrypted record layer (opt-in, negotiated with CRYPTO_REQUEST/ACCEPT).
     * It is never accepted as a plaintext frame; FrameParser rejects it. */
    PROTO_MSG_ENCRYPTED = 0x7F,
};

/*
 * Optional encrypted transport (Phase 6, backwards compatible with v1):
 *
 *   after AUTH_RESULT(OK):
 *     C -> S  CRYPTO_REQUEST(0x05): [mode=0x01]
 *     S -> C  CRYPTO_ACCEPT (0x06): [mode=0x01]
 *   from then on every frame in both directions is wrapped in a record:
 *
 *     Magic(0x57 0x4B) | Version(0x81) | Type(0x7F) | Length(u16 LE) |
 *     Seq(u64 LE) | Ciphertext | Tag(16)
 *
 *   Length   = 8 + ciphertext_len + 16
 *   AAD      = the 14 header bytes (Magic .. Seq inclusive)
 *   Nonce    = 0x00000000 || Seq(u64 LE)    (12 bytes, IETF ChaCha20-Poly1305)
 *   Keys     = crypto_derive_session_keys(PSK, AUTH_CHALLENGE nonce) -> c2s / s2c
 *   Plaintext= exactly one complete v1 frame (6..38 bytes)
 *   Seq      = starts at 0 per direction and must increase by exactly 1
 *
 * Records with a bad tag, bad sequence number or a plaintext frame arriving
 * after CRYPTO_ACCEPT are protocol violations: the session is dropped and all
 * virtual devices are released (all-zero report -> UHID_DESTROY -> close).
 */
#define PROTO_VERSION_ENCRYPTED 0x81u
#define PROTO_CRYPTO_MODE_CHACHA20_POLY1305 0x01u
#define PROTO_ENCRYPTED_HEADER_LEN 14u   /* 6 header bytes + 8 sequence bytes */
#define PROTO_ENCRYPTED_TAG_LEN 16u
#define PROTO_ENCRYPTED_MIN_RECORD (PROTO_ENCRYPTED_HEADER_LEN + PROTO_HEADER_SIZE + PROTO_ENCRYPTED_TAG_LEN)
#define PROTO_ENCRYPTED_MAX_RECORD (PROTO_ENCRYPTED_HEADER_LEN + PROTO_MAX_FRAME + PROTO_ENCRYPTED_TAG_LEN)

#define PROTO_AUTH_OK 0x00u
#define PROTO_AUTH_FAIL 0x01u

/*
 * Phase 7: LAN discovery (UDP, port 37652, request/reply both plaintext and
 * unauthenticated -- they never carry the PSK or any key material).
 *
 *   ESP/browser -> 255.255.255.255:37652 (or unicast to a known IP)
 *       "WHID-DISC/1\n"  (also accepted without the newline)
 *   server -> sender's UDP source port
 *       "WHID-DISC/1 name=<sanitized> port=<tcp port> bus=<virtual|usb> proto=1 enc=1\n"
 *
 * `enc=1` means the server understands CRYPTO_REQUEST/CRYPTO_ACCEPT
 * (ChaCha20-Poly1305 record layer, Phase 6). The PSK is never sent; a new
 * controller must be paired once (URI/QR or serial command) before it can
 * authenticate.
 */
#define PROTO_DISCOVERY_PORT 37652u
#define PROTO_DISCOVERY_PROBE "WHID-DISC/1"
#define PROTO_DISCOVERY_REPLY_PREFIX "WHID-DISC/1 "

#define PROTO_CONFIG_KBD 0x01u
#define PROTO_CONFIG_MOUSE 0x02u
#define PROTO_CONFIG_MASK (PROTO_CONFIG_KBD | PROTO_CONFIG_MOUSE)

#define PROTO_PSK_SIZE 32u
#define PROTO_NONCE_SIZE 32u
#define PROTO_HMAC_SIZE 32u

typedef struct {
    uint8_t type;
    uint16_t length;
    uint8_t payload[PROTO_MAX_PAYLOAD];
} proto_frame;

typedef struct {
    uint8_t buf[PROTO_MAX_FRAME];
    size_t len;
} proto_parser;

void proto_parser_init(proto_parser *parser);

/* Copies as many bytes as fit. Callers must drain complete frames with
 * proto_parser_next() before feeding more so the parser never fills up with
 * a valid-but-unconsumed frame. Returns the number of bytes copied. */
size_t proto_parser_feed(proto_parser *parser, const uint8_t *data, size_t len);

/* Returns 1 and fills *out when a complete valid frame is available,
 * 0 when more bytes are needed, or -EPROTO for a framing violation. */
int proto_parser_next(proto_parser *parser, proto_frame *out);

/* Fixed payload length for a known type, or -1 for an unknown type. */
int proto_expected_length(uint8_t type);

const char *proto_type_name(uint8_t type);

/* Builds one complete frame into out. Returns the frame size, or 0 if the
 * type is unknown, the payload length is wrong for that type, or out_cap is
 * too small. payload may be NULL only when payload_len would be 0 (no such
 * message exists in v1, so in practice payload is always required). */
size_t proto_build_frame(uint8_t type, const uint8_t *payload, size_t payload_len,
                         uint8_t *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_PROTOCOL_H */
