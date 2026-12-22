/*
 * HID report descriptors and report geometry for the two virtual devices.
 *
 * The keyboard and the mouse are exposed as two independent /dev/uhid
 * devices. Their report descriptors are plain HID 1.11 bytecode (not Linux
 * structs), so keeping them in a shared C unit lets the Phase 1 smoke tool
 * and the later UserService library use byte-for-byte identical descriptors.
 */
#ifndef UHIDBRIDGE_DESCRIPTORS_H
#define UHIDBRIDGE_DESCRIPTORS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Boot keyboard, 6KRO, 8-byte input report, 1-byte LED output report. */
#define UHIDBRIDGE_KBD_REPORT_DESC_SIZE 63u
#define UHIDBRIDGE_KBD_INPUT_SIZE 8u
#define UHIDBRIDGE_KBD_OUTPUT_SIZE 1u

/* Relative mouse: 5 buttons, int16 X/Y, int8 wheel, int8 AC Pan. */
#define UHIDBRIDGE_MOUSE_REPORT_DESC_SIZE 79u
#define UHIDBRIDGE_MOUSE_INPUT_SIZE 7u

/* USB-IF open source VID pair used by pid.codes projects (0x1209). */
#define UHIDBRIDGE_VENDOR_ID 0x1209u
#define UHIDBRIDGE_KBD_PRODUCT_ID 0x0001u
#define UHIDBRIDGE_MOUSE_PRODUCT_ID 0x0002u
#define UHIDBRIDGE_DEVICE_VERSION 0x0100u

#define UHIDBRIDGE_KBD_NAME "Shizuku Virtual Keyboard"
#define UHIDBRIDGE_MOUSE_NAME "Shizuku Virtual Mouse"

extern const uint8_t uhidbridge_kbd_report_desc[UHIDBRIDGE_KBD_REPORT_DESC_SIZE];
extern const uint8_t uhidbridge_mouse_report_desc[UHIDBRIDGE_MOUSE_REPORT_DESC_SIZE];

const uint8_t *uhidbridge_kbd_descriptor(size_t *len);
const uint8_t *uhidbridge_mouse_descriptor(size_t *len);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_DESCRIPTORS_H */
