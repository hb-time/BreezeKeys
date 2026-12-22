/*
 * Server status/error codes shared by the native daemon, Phase 3 JNI bridge
 * and the AIDL getStatus() surface.
 */
#ifndef UHIDBRIDGE_STATUS_H
#define UHIDBRIDGE_STATUS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    UHID_SERVER_STOPPED = 0,
    UHID_SERVER_RUNNING = 1,
    UHID_SERVER_STOPPING = 2,
} uhid_server_state;

typedef enum {
    UHID_SERVER_OK = 0,
    UHID_SERVER_ERR_INVALID_ARG = 1,
    UHID_SERVER_ERR_BIND = 2,
    UHID_SERVER_ERR_DEVICE = 3,
    UHID_SERVER_ERR_RANDOM = 4,
    UHID_SERVER_ERR_INTERNAL = 5,
} uhid_server_error;

typedef struct {
    int state; /* uhid_server_state */
    uint16_t port;
    uint16_t bus;
    bool client_connected; /* an authenticated active session exists */
    bool kbd_enabled;      /* virtual keyboard device currently exists */
    bool mouse_enabled;    /* virtual mouse device currently exists */
    uint32_t active_config; /* bit0 keyboard, bit1 mouse */
    char client_addr[64];  /* "a.b.c.d:port" of the active client or "" */
    uint8_t kbd_led;       /* last keyboard LED mask reported by the kernel */
    int last_error;        /* uhid_server_error; 0 = none */

    uint64_t total_connections;
    uint64_t auth_ok;
    uint64_t auth_fail;
    uint64_t auth_timeouts;
    uint64_t protocol_errors;
    uint64_t heartbeat_timeouts;
    uint64_t takeovers;
    uint64_t disconnects;
    uint64_t device_errors;
    uint64_t kbd_reports;
    uint64_t mouse_reports;
    uint64_t dropped_reports;
    uint64_t kbd_led_events;
} uhid_server_status;

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_STATUS_H */
