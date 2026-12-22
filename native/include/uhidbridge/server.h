/*
 * Single-hop UHID bridge server: TCP listener + HMAC-SHA256 challenge-response
 * authentication + Wire Protocol v1 session + independent /dev/uhid devices.
 *
 * All protocol parsing and HID input writes happen on the server's own event
 * loop thread; each open uhid device has its own poll() reader thread. No
 * caller thread ever touches a HID report payload except through this API.
 *
 * Raw PSK bytes are copied into the server and wiped on destroy; they are
 * never logged.
 */
#ifndef UHIDBRIDGE_SERVER_H
#define UHIDBRIDGE_SERVER_H

#include <stddef.h>
#include <stdint.h>

#include "uhidbridge/status.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct uhid_server uhid_server;

typedef struct {
    char bind_addr[32];   /* IPv4 dotted quad; empty -> "0.0.0.0" */
    uint16_t port;        /* 0 -> ephemeral port chosen by the kernel */
    uint8_t psk[32];      /* 32-byte pre-shared key (required) */
    uint16_t bus;         /* 0 -> BUS_VIRTUAL (0x06); BUS_USB is 0x03 */
    char name[32];        /* discovery display name; empty -> hostname */
} uhid_server_config;

/* Creates the listening socket and starts the server thread. Returns 0 on
 * success and stores the server handle; on failure fills errbuf. */
int uhid_server_start(const uhid_server_config *config, uhid_server **out,
                      char *errbuf, size_t errlen);

/* Requests a graceful stop and blocks until the event loop has:
 *   - sent neutral reports to every open HID device,
 *   - destroyed and closed each /dev/uhid device,
 *   - closed every client socket and the listener.
 * Safe to call multiple times; must not be called from the event loop. */
void uhid_server_stop(uhid_server *server);

/* Stops (if still running) and frees the server. */
void uhid_server_destroy(uhid_server *server);

/* Thread-safe snapshot of status and counters. */
void uhid_server_get_status(uhid_server *server, uhid_server_status *out);

/* Actual bound TCP port (useful when config.port == 0). */
uint16_t uhid_server_port(const uhid_server *server);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_SERVER_H */
