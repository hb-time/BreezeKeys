/*
 * UDP LAN discovery message parsing + the ESP-side host bookkeeping table.
 *
 * Wire format (Phase 7, see docs/protocol-v1.md):
 *   probe : "WHID-DISC/1\n"  -> 255.255.255.255:37652 or unicast
 *   reply : "WHID-DISC/1 name=<sanitized> port=<tcp> bus=<virtual|usb> proto=1 enc=<0|1>\n"
 *
 * Replies never contain the PSK. A host must be paired once (serial
 * "pair <idx> <64 hex>") before the ESP can authenticate to it.
 */
#ifndef WH_DISC_H
#define WH_DISC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WH_DISC_PORT 37652u
#define WH_DISC_PROBE "WHID-DISC/1"
#define WH_MAX_HOSTS 8

typedef struct {
    char ip[16];
    char name[33];
    uint16_t port;
    uint8_t bus; /* 0 = virtual, 1 = usb */
    uint8_t enc; /* 1 = server supports ChaCha20-Poly1305 record layer */
} wh_disc_host;

/* Parses one reply datagram from from_ip. Returns 0 on success, -1 if the
 * message is malformed or has an unexpected prefix/version. */
int wh_disc_parse_reply(const char *msg, size_t msg_len, const char *from_ip,
                        wh_disc_host *out);

typedef struct {
    bool used;
    char ip[16];
    char name[33];
    uint16_t port;
    uint8_t bus;
    uint8_t enc;
    bool psk_set;
    uint8_t psk[32];
} wh_host_entry;

typedef struct {
    wh_host_entry hosts[WH_MAX_HOSTS];
    int active; /* index into hosts, or -1 */
} wh_hosts;

void wh_hosts_init(wh_hosts *h);
/* Adds or refreshes a discovered host (matched by ip+port). Existing pairing
 * is preserved. Returns the slot index, or -1 if the table is full. */
int wh_hosts_upsert(wh_hosts *h, const wh_disc_host *d);
int wh_hosts_find(const wh_hosts *h, const char *ip, uint16_t port);
/* Stores a 64-hex-char PSK for slot idx. Returns 0 on success. */
int wh_hosts_pair(wh_hosts *h, int idx, const char *psk_hex);
/* Swaps two used slots and keeps `active` pointing at the same host. */
int wh_hosts_swap(wh_hosts *h, int a, int b);
/* Marks a paired host as the active target. Returns 0 on success. */
int wh_hosts_use(wh_hosts *h, int idx);
int wh_hosts_count(const wh_hosts *h);
void wh_hosts_remove(wh_hosts *h, int idx);
void wh_hosts_wipe(wh_hosts *h);

/* Copies sanitized display text (printable ASCII subset, no whitespace). */
void wh_disc_sanitize_name(const char *in, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* WH_DISC_H */
