/*
 * Boot-keyboard report helpers shared by the ESP firmware and host tests.
 *
 * Wire Protocol v1 KBD_REPORT payload is the standard 8-byte boot keyboard
 * report: [modifiers, reserved(0), key1..key6] with HID usage IDs.
 */
#ifndef WH_KBD_H
#define WH_KBD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_KBD_REPORT_SIZE 8u

void wh_kbd_zero(uint8_t report[WH_KBD_REPORT_SIZE]);
bool wh_kbd_is_zero(const uint8_t report[WH_KBD_REPORT_SIZE]);
bool wh_kbd_equal(const uint8_t a[WH_KBD_REPORT_SIZE], const uint8_t b[WH_KBD_REPORT_SIZE]);

/*
 * Normalizes one HID input report from esp_hidh into an 8-byte boot report.
 * Accepts:
 *   - 8 bytes: [modifiers, reserved, key1..key6] (report ID already stripped)
 *   - 9 bytes: [report_id, modifiers, reserved, key1..key6]
 * Returns 0 on success, -1 for unsupported layouts (e.g. NKRO bitmaps or
 * consumer-control reports).
 */
int wh_kbd_from_hid_input(uint8_t report_id, const uint8_t *data, size_t len,
                          uint8_t out[WH_KBD_REPORT_SIZE]);

/*
 * Normalizes a BLE HID mouse / touchpad input report into the 7-byte protocol
 * MOUSE_REPORT: [buttons(0x1F mask), dx i16 LE, dy i16 LE, wheel i8, hwheel i8].
 * Accepted layouts: 3 bytes [btn, x, y], 4 bytes [btn, x, y, wheel] (most
 * boot-style BLE mice/touchpads), 5 bytes [btn, x, y, wheel, pan].
 * Returns 0 on success, -1 for other layouts.
 */
#define WH_MOUSE_REPORT_SIZE 7u
int wh_mouse_from_hid_input(const uint8_t *data, size_t len, uint8_t out[WH_MOUSE_REPORT_SIZE]);

/* US-layout ASCII -> HID usage. Returns 0 if the character is unsupported.
 * *modifier receives the boot modifier byte (shift/right-alt as needed). */
uint8_t wh_kbd_ascii_usage(char ch, uint8_t *modifier);

#ifdef __cplusplus
}
#endif

#endif /* WH_KBD_H */
