#include "wh_proto.h"

#include <string.h>

int wh_expected_length(uint8_t type)
{
    switch (type) {
    case WH_MSG_AUTH_CHALLENGE:
        return (int)WH_NONCE_SIZE;
    case WH_MSG_AUTH_RESPONSE:
        return (int)WH_HMAC_SIZE;
    case WH_MSG_AUTH_RESULT:
        return 1;
    case WH_MSG_DEV_CONFIG:
        return 1;
    case WH_MSG_CRYPTO_REQUEST:
        return 1;
    case WH_MSG_CRYPTO_ACCEPT:
        return 1;
    case WH_MSG_KBD_REPORT:
        return 8;
    case WH_MSG_KBD_LED:
        return 1;
    case WH_MSG_MOUSE_REPORT:
        return 7;
    case WH_MSG_PING:
        return 8;
    case WH_MSG_PONG:
        return 8;
    default:
        /* 0x7F (encrypted record) is never accepted as a plaintext frame. */
        return -1;
    }
}

void wh_parser_init(wh_parser *p)
{
    if (p != NULL) {
        memset(p, 0, sizeof(*p));
    }
}

size_t wh_parser_feed(wh_parser *p, const uint8_t *data, size_t len)
{
    size_t space;
    size_t take;

    if (p == NULL || data == NULL || len == 0) {
        return 0;
    }
    space = sizeof(p->buf) - p->len;
    take = len < space ? len : space;
    if (take > 0) {
        memcpy(p->buf + p->len, data, take);
        p->len += take;
    }
    return take;
}

int wh_parser_next(wh_parser *p, wh_frame *out)
{
    uint8_t type;
    int expected;
    uint16_t declared;
    size_t total;

    if (p == NULL || out == NULL) {
        return -1;
    }
    if (p->len < WH_HEADER_SIZE) {
        if (p->len >= 1 && p->buf[0] != WH_MAGIC_0) {
            return -1;
        }
        if (p->len >= 2 && p->buf[1] != WH_MAGIC_1) {
            return -1;
        }
        if (p->len >= 3 && p->buf[2] != WH_VERSION) {
            return -1;
        }
        if (p->len >= 4 && wh_expected_length(p->buf[3]) < 0) {
            return -1;
        }
        return 0;
    }
    if (p->buf[0] != WH_MAGIC_0 || p->buf[1] != WH_MAGIC_1 ||
        p->buf[2] != WH_VERSION) {
        return -1;
    }
    type = p->buf[3];
    expected = wh_expected_length(type);
    if (expected < 0) {
        return -1;
    }
    declared = (uint16_t)((uint16_t)p->buf[4] | ((uint16_t)p->buf[5] << 8));
    if (declared != (uint16_t)expected) {
        return -1;
    }
    total = WH_HEADER_SIZE + (size_t)declared;
    if (p->len < total) {
        return 0;
    }
    out->type = type;
    out->length = declared;
    memset(out->payload, 0, sizeof(out->payload));
    if (declared > 0) {
        memcpy(out->payload, p->buf + WH_HEADER_SIZE, declared);
    }
    if (p->len > total) {
        memmove(p->buf, p->buf + total, p->len - total);
    }
    p->len -= total;
    return 1;
}

size_t wh_build_frame(uint8_t type, const uint8_t *payload, size_t payload_len,
                      uint8_t *out, size_t out_cap)
{
    int expected = wh_expected_length(type);
    size_t total;

    if (expected < 0 || payload_len != (size_t)expected) {
        return 0;
    }
    total = WH_HEADER_SIZE + payload_len;
    if (out == NULL || out_cap < total) {
        return 0;
    }
    if (payload_len > 0 && payload == NULL) {
        return 0;
    }
    out[0] = WH_MAGIC_0;
    out[1] = WH_MAGIC_1;
    out[2] = WH_VERSION;
    out[3] = type;
    out[4] = (uint8_t)(payload_len & 0xFFu);
    out[5] = (uint8_t)((payload_len >> 8) & 0xFFu);
    if (payload_len > 0) {
        memcpy(out + WH_HEADER_SIZE, payload, payload_len);
    }
    return total;
}
