/*
 * Portable UTF-8 text -> HID keyboard pipeline.
 *
 * ASCII is sent as a key usage; Chinese/other BMP characters are emitted as Unicode
 * events and the PC target injects them with its Unicode input API. Every key is
 * released after WH_TEXT_KEY_GAP_MS, otherwise the next code point starts after
 * `interval_ms` (plus a longer gap after Enter/Tab/Backspace).
 */
#include "wh_text.h"

#include <string.h>

static int utf8_next(const uint8_t *s, size_t len, size_t i, size_t *next, uint32_t *cp)
{
    uint8_t b;

    if (i >= len) {
        return -1;
    }
    b = s[i];
    if (b < 0x80u) {
        *cp = b;
        *next = 1;
        return 0;
    }
    if ((b & 0xE0u) == 0xC0u) {
        if (i + 1 >= len || (s[i + 1] & 0xC0u) != 0x80u) {
            return -1;
        }
        *cp = (uint32_t)(b & 0x1Fu) << 6 | (uint32_t)(s[i + 1] & 0x3Fu);
        if (*cp < 0x80u) {
            return -1; /* overlong */
        }
        *next = 2;
        return 0;
    }
    if ((b & 0xF0u) == 0xE0u) {
        if (i + 2 >= len || (s[i + 1] & 0xC0u) != 0x80u || (s[i + 2] & 0xC0u) != 0x80u) {
            return -1;
        }
        *cp = (uint32_t)(b & 0x0Fu) << 12 | (uint32_t)(s[i + 1] & 0x3Fu) << 6 |
              (uint32_t)(s[i + 2] & 0x3Fu);
        if (*cp < 0x800u || (*cp >= 0xD800u && *cp <= 0xDFFFu)) {
            return -1; /* overlong or surrogate */
        }
        *next = 3;
        return 0;
    }
    if ((b & 0xF8u) == 0xF0u) {
        if (i + 3 >= len || (s[i + 1] & 0xC0u) != 0x80u || (s[i + 2] & 0xC0u) != 0x80u ||
            (s[i + 3] & 0xC0u) != 0x80u) {
            return -1;
        }
        *cp = (uint32_t)(b & 0x07u) << 18 | (uint32_t)(s[i + 1] & 0x3Fu) << 12 |
              (uint32_t)(s[i + 2] & 0x3Fu) << 6 | (uint32_t)(s[i + 3] & 0x3Fu);
        if (*cp < 0x10000u || *cp > 0x10FFFFu) {
            return -1;
        }
        *next = 4;
        return 0;
    }
    return -1;
}

int wh_text_map_char(char c, wh_text_key_t *out)
{
    uint8_t modifier = 0;
    uint8_t usage = 0;

    if (out == NULL) {
        return -1;
    }
    if (c >= 'a' && c <= 'z') {
        usage = (uint8_t)(0x04u + (uint8_t)(c - 'a'));
    } else if (c >= 'A' && c <= 'Z') {
        usage = (uint8_t)(0x04u + (uint8_t)(c - 'A'));
        modifier = WH_TEXT_MOD_LSHIFT;
    } else if (c >= '1' && c <= '9') {
        usage = (uint8_t)(0x1Eu + (uint8_t)(c - '1'));
    } else if (c == '0') {
        usage = 0x27u;
    } else {
        switch (c) {
        case '\b': usage = 0x2Au; break;
        case '\t': usage = 0x2Bu; break;
        case '\n': usage = 0x28u; break;
        case ' ': usage = 0x2Cu; break;

        case '!': usage = 0x1Eu; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '"': usage = 0x1Fu; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '#': usage = 0x20u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '$': usage = 0x21u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '%': usage = 0x22u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '&': usage = 0x23u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '\'': usage = 0x34u; break;
        case '(': usage = 0x26u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case ')': usage = 0x27u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '*': usage = 0x25u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '+': usage = 0x2Eu; modifier = WH_TEXT_MOD_LSHIFT; break;
        case ',': usage = 0x36u; break;
        case '-': usage = 0x2Du; break;
        case '.': usage = 0x37u; break;
        case '/': usage = 0x38u; break;

        case ':': usage = 0x33u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case ';': usage = 0x33u; break;
        case '<': usage = 0x36u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '=': usage = 0x2Eu; break;
        case '>': usage = 0x37u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '?': usage = 0x38u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '@': usage = 0x1Fu; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '[': usage = 0x2Fu; break;
        case '\\': usage = 0x31u; break;
        case ']': usage = 0x30u; break;
        case '^': usage = 0x23u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '_': usage = 0x2Du; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '`': usage = 0x35u; break;
        case '{': usage = 0x2Fu; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '|': usage = 0x31u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '}': usage = 0x30u; modifier = WH_TEXT_MOD_LSHIFT; break;
        case '~': usage = 0x35u; modifier = WH_TEXT_MOD_LSHIFT; break;

        default: return -1;
        }
    }
    out->modifier = modifier;
    out->usage = usage;
    out->codepoint = (uint32_t)(unsigned char)c;
    out->unicode = false;
    return 0;
}

int wh_text_check(const char *text, size_t len, uint16_t interval_ms, size_t *bad_index)
{
    if (text == NULL || len == 0) {
        return WH_TEXT_ERR_EMPTY;
    }
    if (len > WH_TEXT_MAX_CHARS) {
        return WH_TEXT_ERR_LONG;
    }
    if (interval_ms < WH_TEXT_INTERVAL_MIN_MS || interval_ms > WH_TEXT_INTERVAL_MAX_MS) {
        return WH_TEXT_ERR_INTERVAL;
    }
    for (size_t i = 0; i < len; i++) {
        wh_text_key_t key;

        if (wh_text_map_char(text[i], &key) != 0) {
            if (bad_index != NULL) {
                *bad_index = i;
            }
            return WH_TEXT_ERR_CHAR;
        }
    }
    return WH_TEXT_OK;
}

int wh_text_check_utf8(const char *text, size_t len, uint16_t interval_ms, size_t *bad_index,
                       uint16_t *codepoints)
{
    size_t i = 0;
    uint16_t count = 0;

    if (text == NULL || len == 0) {
        return WH_TEXT_ERR_EMPTY;
    }
    if (len > WH_TEXT_MAX_BYTES) {
        return WH_TEXT_ERR_LONG;
    }
    if (interval_ms < WH_TEXT_INTERVAL_MIN_MS || interval_ms > WH_TEXT_INTERVAL_MAX_MS) {
        return WH_TEXT_ERR_INTERVAL;
    }
    while (i < len) {
        size_t next = 0;
        uint32_t cp = 0;

        if (utf8_next((const uint8_t *)text, len, i, &next, &cp) != 0 || cp > 0xFFFFu) {
            if (bad_index != NULL) {
                *bad_index = i;
            }
            return WH_TEXT_ERR_CHAR;
        }
        if (cp < 0x20u && cp != '\n' && cp != '\t' && cp != '\b') {
            if (bad_index != NULL) {
                *bad_index = i;
            }
            return WH_TEXT_ERR_CHAR;
        }
        if (cp == 0x7Fu) {
            if (bad_index != NULL) {
                *bad_index = i;
            }
            return WH_TEXT_ERR_CHAR;
        }
        if (cp < 0x80u) {
            wh_text_key_t key;

            if (wh_text_map_char((char)cp, &key) != 0) {
                if (bad_index != NULL) {
                    *bad_index = i;
                }
                return WH_TEXT_ERR_CHAR;
            }
        }
        count++;
        if (count > WH_TEXT_MAX_CHARS) {
            if (bad_index != NULL) {
                *bad_index = i;
            }
            return WH_TEXT_ERR_LONG;
        }
        i += next;
    }
    if (codepoints != NULL) {
        *codepoints = count;
    }
    return WH_TEXT_OK;
}

int wh_text_start(wh_text_t *t, const char *text, size_t len, uint16_t interval_ms, uint64_t now)
{
    size_t bad_index = 0;
    uint16_t codepoints = 0;
    int rc;

    if (t == NULL) {
        return WH_TEXT_ERR_EMPTY;
    }
    rc = wh_text_check_utf8(text, len, interval_ms, &bad_index, &codepoints);
    if (rc != WH_TEXT_OK) {
        return rc;
    }
    memset(t, 0, sizeof(*t));
    memcpy(t->chars, text, len);
    t->len = (uint16_t)len;
    t->total = codepoints;
    t->interval_ms = interval_ms;
    t->deadline_ms = now;
    t->phase = WH_TEXT_PRESS;
    return WH_TEXT_OK;
}

void wh_text_reset(wh_text_t *t)
{
    if (t != NULL) {
        memset(t, 0, sizeof(*t));
    }
}

wh_text_evt_t wh_text_tick(wh_text_t *t, uint64_t now, wh_text_key_t *out)
{
    if (t == NULL || out == NULL || t->phase == WH_TEXT_IDLE) {
        return WH_TEXT_EVT_NONE;
    }
    if (now < t->deadline_ms) {
        return WH_TEXT_EVT_NONE;
    }
    switch (t->phase) {
    case WH_TEXT_PRESS: {
        size_t next = 0;
        uint32_t cp = 0;

        if (t->byte_index >= t->len ||
            utf8_next(t->chars, t->len, t->byte_index, &next, &cp) != 0) {
            wh_text_reset(t);
            return WH_TEXT_EVT_DONE;
        }
        t->cur_len = (uint8_t)next;
        t->cur_cp = cp;
        t->key_down = true;
        if (cp < 0x80u) {
            if (wh_text_map_char((char)cp, out) != 0) {
                wh_text_reset(t);
                return WH_TEXT_EVT_DONE;
            }
        } else {
            out->modifier = 0;
            out->usage = 0;
            out->codepoint = cp;
            out->unicode = true;
        }
        t->phase = WH_TEXT_RELEASE;
        t->deadline_ms = now + WH_TEXT_KEY_GAP_MS;
        return WH_TEXT_EVT_PRESS;
    }
    case WH_TEXT_RELEASE:
        t->key_down = false;
        t->byte_index = (uint16_t)(t->byte_index + t->cur_len);
        t->sent++;
        if (t->sent >= t->total) {
            t->phase = WH_TEXT_DONE_PENDING;
            t->deadline_ms = 0;
        } else {
            uint16_t gap = t->interval_ms;

            if ((t->cur_cp == '\n' || t->cur_cp == '\t' || t->cur_cp == '\b') &&
                gap < WH_TEXT_CONTROL_GAP_MS) {
                gap = WH_TEXT_CONTROL_GAP_MS;
            }
            t->phase = WH_TEXT_PRESS;
            t->deadline_ms = now + gap;
        }
        return WH_TEXT_EVT_RELEASE;
    case WH_TEXT_DONE_PENDING:
        t->phase = WH_TEXT_IDLE;
        return WH_TEXT_EVT_DONE;
    default:
        wh_text_reset(t);
        return WH_TEXT_EVT_DONE;
    }
}

bool wh_text_active(const wh_text_t *t)
{
    return t != NULL && t->phase != WH_TEXT_IDLE;
}

uint16_t wh_text_sent(const wh_text_t *t)
{
    return t != NULL ? t->sent : 0;
}

uint16_t wh_text_total(const wh_text_t *t)
{
    return t != NULL ? t->total : 0;
}
