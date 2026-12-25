/*
 * Portable text -> HID keyboard pipeline.
 *
 * ASCII is restricted to printable US-layout characters plus Enter/Tab/Backspace.
 * Every accepted character is sent as a key-down report followed by an all-zero
 * report after WH_TEXT_KEY_GAP_MS, then the next key after `interval_ms`. The
 * caller owns the actual report transport.
 */
#include "wh_text.h"

#include <string.h>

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

int wh_text_start(wh_text_t *t, const char *text, size_t len, uint16_t interval_ms, uint64_t now)
{
    size_t bad_index = 0;
    int rc;

    if (t == NULL) {
        return WH_TEXT_ERR_EMPTY;
    }
    rc = wh_text_check(text, len, interval_ms, &bad_index);
    if (rc != WH_TEXT_OK) {
        return rc;
    }
    memset(t, 0, sizeof(*t));
    memcpy(t->chars, text, len);
    t->len = (uint16_t)len;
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
        wh_text_key_t key;

        if (t->index >= t->len || wh_text_map_char(t->chars[t->index], &key) != 0) {
            wh_text_reset(t);
            return WH_TEXT_EVT_DONE;
        }
        *out = key;
        t->key_down = true;
        t->phase = WH_TEXT_RELEASE;
        t->deadline_ms = now + WH_TEXT_KEY_GAP_MS;
        return WH_TEXT_EVT_PRESS;
    }
    case WH_TEXT_RELEASE:
        t->key_down = false;
        t->index++;
        t->sent = t->index;
        if (t->index >= t->len) {
            t->phase = WH_TEXT_DONE_PENDING;
            t->deadline_ms = 0;
        } else {
            char just = t->chars[t->index - 1];
            uint16_t gap = t->interval_ms;

            if ((just == '\n' || just == '\t' || just == '\b') &&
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
    return t != NULL ? t->len : 0;
}
