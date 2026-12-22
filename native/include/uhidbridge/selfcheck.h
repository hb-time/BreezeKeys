/*
 * Environment self-check for /dev/uhid.
 *
 * Must be executed in the process that is supposed to own the virtual HID
 * devices (the Shizuku UserService, uid 2000 shell or uid 0 root). Opening
 * /dev/uhid read-write only verifies node existence and permission; it does
 * not create any HID device.
 */
#ifndef UHIDBRIDGE_SELFCHECK_H
#define UHIDBRIDGE_SELFCHECK_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UHID_SELFCHECK_OK = 0,
    /** /dev/uhid does not exist (CONFIG_UHID disabled, module missing, node hidden). */
    UHID_SELFCHECK_ERR_MISSING = 1,
    /** Node exists but this uid / SELinux domain cannot open it read-write. */
    UHID_SELFCHECK_ERR_PERMISSION = 2,
    /** Node exists but the uhid driver refuses the open (no driver bound / disabled). */
    UHID_SELFCHECK_ERR_DRIVER = 3,
    /** Any other open error. */
    UHID_SELFCHECK_ERR_OTHER = 4,
} uhid_selfcheck_code;

#define UHID_SELFCHECK_NODE "/dev/uhid"

/*
 * Returns a uhid_selfcheck_code and writes a human readable diagnostic
 * (uid, errno text, node mode/owner when available) into message.
 * message is always NUL terminated when message_len > 0.
 */
int uhid_selfcheck(char *message, size_t message_len);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_SELFCHECK_H */
