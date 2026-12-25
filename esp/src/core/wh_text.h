/*
 * Portable text -> HID keyboard pipeline (see docs/control-text-input.md).
 *
 * A chunk is stored as UTF-8 bytes. ASCII maps to a boot-keyboard usage; other
 * BMP code points are emitted as Unicode events for the PC target. The module
 * owns validation and press/release timing; the owner builds the report.
 */
#ifndef WH_TEXT_H
#define WH_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 128 code points, at most 384 UTF-8 bytes (3-byte BMP characters). */
#define WH_TEXT_MAX_CHARS 128u
#define WH_TEXT_MAX_BYTES 384u
#define WH_TEXT_KEY_GAP_MS 20u
#define WH_TEXT_CONTROL_GAP_MS 30u
#define WH_TEXT_INTERVAL_MIN_MS 4u
#define WH_TEXT_INTERVAL_MAX_MS 100u
#define WH_TEXT_INTERVAL_DEFAULT_MS 30u

#define WH_TEXT_MOD_LSHIFT 0x02u

#define WH_TEXT_OK 0
#define WH_TEXT_ERR_EMPTY (-1)
#define WH_TEXT_ERR_LONG (-2)
#define WH_TEXT_ERR_CHAR (-3)
#define WH_TEXT_ERR_INTERVAL (-4)

typedef struct {
    uint8_t modifier;
    uint8_t usage;
    /** Valid when `unicode` is true (BMP code point). */
    uint32_t codepoint;
    bool unicode;
} wh_text_key_t;

typedef enum {
    WH_TEXT_IDLE = 0,
    WH_TEXT_PRESS,
    WH_TEXT_RELEASE,
    WH_TEXT_DONE_PENDING,
} wh_text_phase_t;

typedef enum {
    WH_TEXT_EVT_NONE = 0,
    WH_TEXT_EVT_PRESS,
    WH_TEXT_EVT_RELEASE,
    WH_TEXT_EVT_DONE,
} wh_text_evt_t;

typedef struct {
    uint8_t chars[WH_TEXT_MAX_BYTES];
    uint16_t len; /* UTF-8 bytes */
    uint16_t byte_index;
    uint16_t interval_ms;
    uint16_t sent;  /* code points */
    uint16_t total; /* code points */
    uint64_t deadline_ms;
    uint8_t phase;
    uint8_t cur_len;
    uint32_t cur_cp;
    bool key_down;
} wh_text_t;

/** Maps one ASCII/control byte to an 8-byte boot keyboard key. */
int wh_text_map_char(char c, wh_text_key_t *out);

/** Legacy ASCII-only check (kept for the existing host tests). */
int wh_text_check(const char *text, size_t len, uint16_t interval_ms, size_t *bad_index);

/**
 * UTF-8 check. Returns WH_TEXT_OK and stores the codepoint count; on
 * WH_TEXT_ERR_CHAR stores the byte index of the first unsupported code point
 * (invalid UTF-8, controls other than \n/\t/\b, or non-BMP).
 */
int wh_text_check_utf8(const char *text, size_t len, uint16_t interval_ms, size_t *bad_index,
                       uint16_t *codepoints);

/** Copies a validated chunk and schedules the first key at `now`. */
int wh_text_start(wh_text_t *t, const char *text, size_t len, uint16_t interval_ms, uint64_t now);

/** Clears the chunk and any pending key-down state. */
void wh_text_reset(wh_text_t *t);

/** Returns the next action; PRESS/RELEASE need a report, DONE needs none. */
wh_text_evt_t wh_text_tick(wh_text_t *t, uint64_t now, wh_text_key_t *out);

bool wh_text_active(const wh_text_t *t);
uint16_t wh_text_sent(const wh_text_t *t);
uint16_t wh_text_total(const wh_text_t *t);

#ifdef __cplusplus
}
#endif

#endif /* WH_TEXT_H */
