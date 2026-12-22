#include "uhidbridge/descriptors.h"

/*
 * Keyboard: Generic Desktop / Keyboard, Application collection.
 *   Input  : 8 x 1-bit modifiers, 1 x 8-bit reserved, 6 x 8-bit key codes
 *            (Usage Page 0x07, Usage 0x00..0x65)  => 8 bytes
 *   Output : 5 x 1-bit LEDs (Num/Caps/Scroll/Compose/Kana), 3-bit padding
 *                                                  => 1 byte
 * Total descriptor length: 63 bytes.
 */
const uint8_t uhidbridge_kbd_report_desc[UHIDBRIDGE_KBD_REPORT_DESC_SIZE] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop)            */
    0x09, 0x06,        /* Usage (Keyboard)                        */
    0xA1, 0x01,        /* Collection (Application)                */
    0x05, 0x07,        /*   Usage Page (Keyboard/Keypad)          */
    0x19, 0xE0,        /*   Usage Minimum (LeftControl = 0xE0)    */
    0x29, 0xE7,        /*   Usage Maximum (Right GUI    = 0xE7)   */
    0x15, 0x00,        /*   Logical Minimum (0)                   */
    0x25, 0x01,        /*   Logical Maximum (1)                   */
    0x75, 0x01,        /*   Report Size (1)                       */
    0x95, 0x08,        /*   Report Count (8)                      */
    0x81, 0x02,        /*   Input (Data, Variable, Absolute)      */
    0x95, 0x01,        /*   Report Count (1)                      */
    0x75, 0x08,        /*   Report Size (8)                       */
    0x81, 0x01,        /*   Input (Constant)  -> reserved byte    */
    0x95, 0x05,        /*   Report Count (5)                      */
    0x75, 0x01,        /*   Report Size (1)                       */
    0x05, 0x08,        /*   Usage Page (LEDs)                     */
    0x19, 0x01,        /*   Usage Minimum (Num Lock = 1)          */
    0x29, 0x05,        /*   Usage Maximum (Kana     = 5)          */
    0x91, 0x02,        /*   Output (Data, Variable, Absolute)     */
    0x95, 0x01,        /*   Report Count (1)                      */
    0x75, 0x03,        /*   Report Size (3)                       */
    0x91, 0x01,        /*   Output (Constant) -> padding          */
    0x95, 0x06,        /*   Report Count (6)                      */
    0x75, 0x08,        /*   Report Size (8)                       */
    0x15, 0x00,        /*   Logical Minimum (0)                   */
    0x25, 0x65,        /*   Logical Maximum (0x65)                */
    0x05, 0x07,        /*   Usage Page (Keyboard/Keypad)          */
    0x19, 0x00,        /*   Usage Minimum (0x00)                  */
    0x29, 0x65,        /*   Usage Maximum (0x65)                  */
    0x81, 0x00,        /*   Input (Data, Array, Absolute) 6KRO    */
    0xC0               /* End Collection                          */
};

/*
 * Mouse: Generic Desktop / Mouse / Pointer, 7-byte packed input report.
 *   Byte 0      : 5 buttons (Left, Right, Middle, Back, Forward) + 3 pad
 *   Bytes 1..2  : int16 LE X  (-32767..32767)
 *   Bytes 3..4  : int16 LE Y  (-32767..32767)
 *   Byte 5      : int8 wheel  (-127..127, Usage 0x38)
 *   Byte 6      : int8 AC Pan (-127..127, Consumer Page 0x0C Usage 0x0238)
 * Total descriptor length: 79 bytes.
 */
const uint8_t uhidbridge_mouse_report_desc[UHIDBRIDGE_MOUSE_REPORT_DESC_SIZE] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop)            */
    0x09, 0x02,        /* Usage (Mouse)                           */
    0xA1, 0x01,        /* Collection (Application)                */
    0x09, 0x01,        /*   Usage (Pointer)                       */
    0xA1, 0x00,        /*   Collection (Physical)                 */
    0x05, 0x09,        /*     Usage Page (Button)                 */
    0x19, 0x01,        /*     Usage Minimum (Button 1)            */
    0x29, 0x05,        /*     Usage Maximum (Button 5)            */
    0x15, 0x00,        /*     Logical Minimum (0)                 */
    0x25, 0x01,        /*     Logical Maximum (1)                 */
    0x95, 0x05,        /*     Report Count (5)                    */
    0x75, 0x01,        /*     Report Size (1)                     */
    0x81, 0x02,        /*     Input (Data, Variable, Absolute)    */
    0x95, 0x01,        /*     Report Count (1)                    */
    0x75, 0x03,        /*     Report Size (3)                     */
    0x81, 0x01,        /*     Input (Constant) -> button padding  */
    0x05, 0x01,        /*     Usage Page (Generic Desktop)        */
    0x09, 0x30,        /*     Usage (X)                           */
    0x09, 0x31,        /*     Usage (Y)                           */
    0x16, 0x01, 0x80,  /*     Logical Minimum (-32767)            */
    0x26, 0xFF, 0x7F,  /*     Logical Maximum (32767)             */
    0x75, 0x10,        /*     Report Size (16)                    */
    0x95, 0x02,        /*     Report Count (2)                    */
    0x81, 0x06,        /*     Input (Data, Variable, Relative)    */
    0x09, 0x38,        /*     Usage (Wheel)                       */
    0x15, 0x81,        /*     Logical Minimum (-127)              */
    0x25, 0x7F,        /*     Logical Maximum (127)               */
    0x75, 0x08,        /*     Report Size (8)                     */
    0x95, 0x01,        /*     Report Count (1)                    */
    0x81, 0x06,        /*     Input (Data, Variable, Relative)    */
    0x05, 0x0C,        /*     Usage Page (Consumer)               */
    0x0A, 0x38, 0x02,  /*     Usage (AC Pan = 0x0238)             */
    0x15, 0x81,        /*     Logical Minimum (-127)              */
    0x25, 0x7F,        /*     Logical Maximum (127)               */
    0x75, 0x08,        /*     Report Size (8)                     */
    0x95, 0x01,        /*     Report Count (1)                    */
    0x81, 0x06,        /*     Input (Data, Variable, Relative)    */
    0xC0,              /*   End Collection (Physical)             */
    0xC0               /* End Collection (Application)           */
};

_Static_assert(sizeof(uhidbridge_kbd_report_desc) == 63u,
               "keyboard report descriptor must remain exactly 63 bytes");
_Static_assert(sizeof(uhidbridge_mouse_report_desc) == 79u,
               "mouse report descriptor must remain exactly 79 bytes");

const uint8_t *uhidbridge_kbd_descriptor(size_t *len)
{
    if (len != NULL) {
        *len = sizeof(uhidbridge_kbd_report_desc);
    }
    return uhidbridge_kbd_report_desc;
}

const uint8_t *uhidbridge_mouse_descriptor(size_t *len)
{
    if (len != NULL) {
        *len = sizeof(uhidbridge_mouse_report_desc);
    }
    return uhidbridge_mouse_report_desc;
}
