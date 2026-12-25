/*
 * Portable text -> HID keyboard pipeline (see docs/control-text-input.md).
 *
 * The control terminal sends one chunk of ASCII text over the GATT control
 * service; this module owns the exact press/release timing and validation so the
 * ESP firmware and host tests share one implementation. It never touches the
 * radio, never blocks and never allocates.
 */
#ifndef WH_TEXT_H
#define WH_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_TEXT_MAX_CHARS 128u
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
    char chars[WH_TEXT_MAX_CHARS];
    uint16_t len;
    uint16_t index;
    uint16_t interval_ms;
    uint16_t sent;
    uint64_t deadline_ms;
    uint8_t phase;
    bool key_down;
} wh_text_t;

/** Maps one allowed ASCII/control byte to an 8-byte boot keyboard key. */
int wh_text_map_char(char c, wh_text_key_t *out);

/**
 * Validates a chunk without starting it. On success returns WH_TEXT_OK; on
 * WH_TEXT_ERR_CHAR stores the zero-based byte index in `bad_index` when non-NULL.
 */
int wh_text_check(const char *text, size_t len, uint16_t interval_ms, size_t *bad_index);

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
