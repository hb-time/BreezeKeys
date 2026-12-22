#include "uhidbridge/protocol.h"

#include <errno.h>
#include <string.h>

int proto_expected_length(uint8_t type)
{
    switch (type) {
    case PROTO_MSG_AUTH_CHALLENGE:
        return (int)PROTO_NONCE_SIZE;
    case PROTO_MSG_AUTH_RESPONSE:
        return (int)PROTO_HMAC_SIZE;
    case PROTO_MSG_AUTH_RESULT:
        return 1;
    case PROTO_MSG_DEV_CONFIG:
        return 1;
    case PROTO_MSG_CRYPTO_REQUEST:
        return 1;
    case PROTO_MSG_CRYPTO_ACCEPT:
        return 1;
    case PROTO_MSG_KBD_REPORT:
        return 8;
    case PROTO_MSG_KBD_LED:
        return 1;
    case PROTO_MSG_MOUSE_REPORT:
        return 7;
    case PROTO_MSG_PING:
        return 8;
    case PROTO_MSG_PONG:
        return 8;
    default:
        return -1;
    }
}

const char *proto_type_name(uint8_t type)
{
    switch (type) {
    case PROTO_MSG_AUTH_CHALLENGE:
        return "AUTH_CHALLENGE";
    case PROTO_MSG_AUTH_RESPONSE:
        return "AUTH_RESPONSE";
    case PROTO_MSG_AUTH_RESULT:
        return "AUTH_RESULT";
    case PROTO_MSG_DEV_CONFIG:
        return "DEV_CONFIG";
    case PROTO_MSG_CRYPTO_REQUEST:
        return "CRYPTO_REQUEST";
    case PROTO_MSG_CRYPTO_ACCEPT:
        return "CRYPTO_ACCEPT";
    case PROTO_MSG_KBD_REPORT:
        return "KBD_REPORT";
    case PROTO_MSG_KBD_LED:
        return "KBD_LED";
    case PROTO_MSG_MOUSE_REPORT:
        return "MOUSE_REPORT";
    case PROTO_MSG_PING:
        return "PING";
    case PROTO_MSG_PONG:
        return "PONG";
    default:
        return "UNKNOWN";
    }
}

void proto_parser_init(proto_parser *parser)
{
    if (parser != NULL) {
        memset(parser, 0, sizeof(*parser));
    }
}

size_t proto_parser_feed(proto_parser *parser, const uint8_t *data, size_t len)
{
    size_t space;
    size_t take;

    if (parser == NULL || data == NULL || len == 0) {
        return 0;
    }
    space = sizeof(parser->buf) - parser->len;
    take = len < space ? len : space;
    if (take > 0) {
        memcpy(parser->buf + parser->len, data, take);
        parser->len += take;
    }
    return take;
}

int proto_parser_next(proto_parser *parser, proto_frame *out)
{
    uint8_t type;
    int expected;
    uint16_t declared;
    size_t total;

    if (parser == NULL || out == NULL) {
        return -EPROTO;
    }
    if (parser->len < PROTO_HEADER_SIZE) {
        /* Reject obviously wrong bytes as soon as they arrive. */
        if (parser->len >= 1 && parser->buf[0] != PROTO_MAGIC_0) {
            return -EPROTO;
        }
        if (parser->len >= 2 && parser->buf[1] != PROTO_MAGIC_1) {
            return -EPROTO;
        }
        if (parser->len >= 3 && parser->buf[2] != PROTO_VERSION) {
            return -EPROTO;
        }
        if (parser->len >= 4) {
            type = parser->buf[3];
            if (proto_expected_length(type) < 0) {
                return -EPROTO;
            }
        }
        return 0;
    }

    if (parser->buf[0] != PROTO_MAGIC_0 || parser->buf[1] != PROTO_MAGIC_1 ||
        parser->buf[2] != PROTO_VERSION) {
        return -EPROTO;
    }
    type = parser->buf[3];
    expected = proto_expected_length(type);
    if (expected < 0) {
        return -EPROTO;
    }
    declared = (uint16_t)((uint16_t)parser->buf[4] |
                          ((uint16_t)parser->buf[5] << 8));
    if (declared != (uint16_t)expected) {
        return -EPROTO;
    }
    total = PROTO_HEADER_SIZE + (size_t)declared;
    if (parser->len < total) {
        return 0;
    }

    out->type = type;
    out->length = declared;
    memset(out->payload, 0, sizeof(out->payload));
    if (declared > 0) {
        memcpy(out->payload, parser->buf + PROTO_HEADER_SIZE, declared);
    }
    if (parser->len > total) {
        memmove(parser->buf, parser->buf + total, parser->len - total);
    }
    parser->len -= total;
    return 1;
}

size_t proto_build_frame(uint8_t type, const uint8_t *payload, size_t payload_len,
                         uint8_t *out, size_t out_cap)
{
    int expected = proto_expected_length(type);
    size_t total;

    if (expected < 0 || payload_len != (size_t)expected) {
        return 0;
    }
    total = PROTO_HEADER_SIZE + payload_len;
    if (out == NULL || out_cap < total) {
        return 0;
    }
    if (payload_len > 0 && payload == NULL) {
        return 0;
    }
    out[0] = PROTO_MAGIC_0;
    out[1] = PROTO_MAGIC_1;
    out[2] = PROTO_VERSION;
    out[3] = type;
    out[4] = (uint8_t)(payload_len & 0xFFu);
    out[5] = (uint8_t)((payload_len >> 8) & 0xFFu);
    if (payload_len > 0) {
        memcpy(out + PROTO_HEADER_SIZE, payload, payload_len);
    }
    return total;
}
