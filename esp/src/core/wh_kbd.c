#include "wh_kbd.h"

#include <string.h>

void wh_kbd_zero(uint8_t report[WH_KBD_REPORT_SIZE])
{
    memset(report, 0, WH_KBD_REPORT_SIZE);
}

bool wh_kbd_is_zero(const uint8_t report[WH_KBD_REPORT_SIZE])
{
    for (size_t i = 0; i < WH_KBD_REPORT_SIZE; i++) {
        if (report[i] != 0) {
            return false;
        }
    }
    return true;
}

bool wh_kbd_equal(const uint8_t a[WH_KBD_REPORT_SIZE], const uint8_t b[WH_KBD_REPORT_SIZE])
{
    return memcmp(a, b, WH_KBD_REPORT_SIZE) == 0;
}

int wh_kbd_from_hid_input(uint8_t report_id, const uint8_t *data, size_t len,
                          uint8_t out[WH_KBD_REPORT_SIZE])
{
    (void)report_id;
    if (data == NULL || out == NULL) {
        return -1;
    }
    if (len == WH_KBD_REPORT_SIZE) {
        memcpy(out, data, WH_KBD_REPORT_SIZE);
        out[1] = 0; /* reserved byte is always 0 on the wire */
        return 0;
    }
    if (len == WH_KBD_REPORT_SIZE + 1) {
        memcpy(out, data + 1, WH_KBD_REPORT_SIZE);
        out[1] = 0;
        return 0;
    }
    return -1;
}

int wh_mouse_from_hid_input(const uint8_t *data, size_t len, uint8_t out[WH_MOUSE_REPORT_SIZE])
{
    uint8_t buttons;
    int8_t dx;
    int8_t dy;
    int8_t wheel = 0;
    int8_t hwheel = 0;
    int16_t dx16;
    int16_t dy16;

    if (data == NULL || out == NULL) {
        return -1;
    }
    if (len == 7) {
        /* BOW touchpad (report id 3): already [buttons, dx i16 LE, dy i16 LE,
         * wheel i8, hwheel i8] -- identical to the wire MOUSE_REPORT. */
        out[0] = (uint8_t)(data[0] & 0x1Fu);
        memcpy(out + 1, data + 1, 6);
        return 0;
    }
    if (len < 3 || len > 5) {
        return -1;
    }
    buttons = (uint8_t)(data[0] & 0x1Fu);
    dx = (int8_t)data[1];
    dy = (int8_t)data[2];
    if (len >= 4) {
        wheel = (int8_t)data[3];
    }
    if (len >= 5) {
        hwheel = (int8_t)data[4];
    }
    dx16 = dx;
    dy16 = dy;
    out[0] = buttons;
    out[1] = (uint8_t)(dx16 & 0xFF);
    out[2] = (uint8_t)((dx16 >> 8) & 0xFF);
    out[3] = (uint8_t)(dy16 & 0xFF);
    out[4] = (uint8_t)((dy16 >> 8) & 0xFF);
    out[5] = (uint8_t)wheel;
    out[6] = (uint8_t)hwheel;
    return 0;
}

uint8_t wh_kbd_ascii_usage(char ch, uint8_t *modifier)
{
    uint8_t mod = 0;
    uint8_t usage = 0;

    if (ch >= 'a' && ch <= 'z') {
        usage = (uint8_t)(0x04u + (uint8_t)(ch - 'a'));
    } else if (ch >= 'A' && ch <= 'Z') {
        usage = (uint8_t)(0x04u + (uint8_t)(ch - 'A'));
        mod = 0x02u;
    } else if (ch >= '1' && ch <= '9') {
        usage = (uint8_t)(0x1Eu + (uint8_t)(ch - '1'));
    } else if (ch == '0') {
        usage = 0x27u;
    } else if (ch == '\n' || ch == '\r') {
        usage = 0x28u;
    } else if (ch == '\b') {
        usage = 0x2Au;
    } else if (ch == '\t') {
        usage = 0x2Bu;
    } else if (ch == ' ') {
        usage = 0x2Cu;
    } else if (ch == '-') {
        usage = 0x2Du;
    } else if (ch == '=') {
        usage = 0x2Eu;
    } else if (ch == '[') {
        usage = 0x2Fu;
    } else if (ch == ']') {
        usage = 0x30u;
    } else if (ch == '\\') {
        usage = 0x31u;
    } else if (ch == ';') {
        usage = 0x33u;
    } else if (ch == '\'') {
        usage = 0x34u;
    } else if (ch == '`') {
        usage = 0x35u;
    } else if (ch == ',') {
        usage = 0x36u;
    } else if (ch == '.') {
        usage = 0x37u;
    } else if (ch == '/') {
        usage = 0x38u;
    } else {
        switch (ch) {
        case '!': usage = 0x1Eu; mod = 0x02u; break;
        case '@': usage = 0x1Fu; mod = 0x02u; break;
        case '#': usage = 0x20u; mod = 0x02u; break;
        case '$': usage = 0x21u; mod = 0x02u; break;
        case '%': usage = 0x22u; mod = 0x02u; break;
        case '^': usage = 0x23u; mod = 0x02u; break;
        case '&': usage = 0x24u; mod = 0x02u; break;
        case '*': usage = 0x25u; mod = 0x02u; break;
        case '(': usage = 0x26u; mod = 0x02u; break;
        case ')': usage = 0x27u; mod = 0x02u; break;
        case '_': usage = 0x2Du; mod = 0x02u; break;
        case '+': usage = 0x2Eu; mod = 0x02u; break;
        case '{': usage = 0x2Fu; mod = 0x02u; break;
        case '}': usage = 0x30u; mod = 0x02u; break;
        case '|': usage = 0x31u; mod = 0x02u; break;
        case ':': usage = 0x33u; mod = 0x02u; break;
        case '"': usage = 0x34u; mod = 0x02u; break;
        case '~': usage = 0x35u; mod = 0x02u; break;
        case '<': usage = 0x36u; mod = 0x02u; break;
        case '>': usage = 0x37u; mod = 0x02u; break;
        case '?': usage = 0x38u; mod = 0x02u; break;
        default: break;
        }
    }
    if (modifier != NULL) {
        *modifier = mod;
    }
    return usage;
}
