/*
 * One independent /dev/uhid virtual HID device with a dedicated reader thread.
 *
 * Lifecycle contract (anti-stuck-keys red line):
 *   1. uhid_device_send_neutral(dev)   -> all-zero input report
 *   2. uhid_device_close(dev)          -> UHID_DESTROY, stop/join reader, close(fd)
 * Callers (the server) must send neutral reports to every device that is about
 * to be destroyed BEFORE calling uhid_device_close(). The reader thread uses
 * poll() on the uhid fd until close() asks it to stop, consuming UHID_START,
 * UHID_OPEN, UHID_OUTPUT, UHID_GET_REPORT, UHID_CLOSE and UHID_STOP.
 */
#ifndef UHIDBRIDGE_UHID_DEVICE_H
#define UHIDBRIDGE_UHID_DEVICE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UHID_DEVICE_KEYBOARD = 0,
    UHID_DEVICE_MOUSE = 1,
} uhid_dev_kind;

typedef struct uhid_device uhid_device;

/* Invoked from the keyboard reader thread when the kernel sends UHID_OUTPUT
 * with a 1-byte LED report. led_mask is masked to the 5 defined LED bits.
 * The callback must be non-blocking and thread-safe (the server writes to a
 * wake pipe). */
typedef void (*uhid_led_notify_fn)(void *ctx, uint8_t led_mask);

/* Opens /dev/uhid (O_RDWR | O_CLOEXEC), sends UHID_CREATE2 and starts the
 * reader thread. Returns 0 on success; on failure returns a negative errno
 * and fills errbuf (if non-NULL) with a human readable reason. */
int uhid_device_open(uhid_device **out, uhid_dev_kind kind, uint16_t bus,
                     uhid_led_notify_fn led_fn, void *led_ctx,
                     char *errbuf, size_t errlen);

/* Writes one UHID_INPUT2 report. len must equal the device's fixed report
 * size (keyboard 8, mouse 7). Returns 0 on success, negative errno on failure.
 * Called from the server event-loop thread; serialized with reader replies. */
int uhid_device_send_input(uhid_device *dev, const uint8_t *report, size_t len);

/* Sends an all-zero report of the device's exact size. Logs and ignores
 * write failures (the caller must still proceed to destroy the device). */
void uhid_device_send_neutral(uhid_device *dev);

/* Sends UHID_DESTROY, wakes and joins the reader thread, closes the fd and
 * frees the device. Must only be called after uhid_device_send_neutral().
 * NULL is a no-op. */
void uhid_device_close(uhid_device *dev);

bool uhid_device_is_open(const uhid_device *dev);
size_t uhid_device_report_size(const uhid_device *dev);
const char *uhid_device_name(const uhid_device *dev);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_UHID_DEVICE_H */
