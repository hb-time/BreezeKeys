/*
 * Portable OTA policy shared by the ESP32-C3 firmware and host tests:
 * version ordering, manifest field checks, state names and progress maths.
 * No ESP-IDF, no sockets, no JSON library — the firmware feeds it values it
 * parsed with cJSON, so every rule can be exercised on a Linux host.
 */
#ifndef WH_OTA_H
#define WH_OTA_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lifecycle required by docs/ota.md. States are persisted in NVS so the app
 * can report the real outcome across the reboot that performs the switch. */
typedef enum {
    WH_OTA_IDLE = 0,     /* no update in progress (last result may be below) */
    WH_OTA_CHECKING,     /* fetching + verifying the release manifest */
    WH_OTA_DOWNLOADING,  /* streaming the image into the inactive slot */
    WH_OTA_VERIFYING,    /* image end/hash/length checks */
    WH_OTA_READY,        /* boot partition switched, reboot pending */
    WH_OTA_REBOOTING,    /* reboot requested */
    WH_OTA_SELF_TEST,    /* new image booted, local health checks running */
    WH_OTA_SUCCESS,      /* new image healthy and marked valid */
    WH_OTA_FAILED,       /* download/verification failed; old slot still boots */
    WH_OTA_ROLLED_BACK,  /* new image failed and the bootloader came back */
} wh_ota_state_t;

const char *wh_ota_state_str(wh_ota_state_t st);
int wh_ota_state_from_str(const char *s); /* returns wh_ota_state_t or -1 */
bool wh_ota_state_busy(wh_ota_state_t st);       /* CHECKING..REBOOTING */
bool wh_ota_state_terminal(wh_ota_state_t st);   /* SUCCESS/FAILED/ROLLED_BACK */
bool wh_ota_state_may_cancel(wh_ota_state_t st); /* CHECKING/DOWNLOADING */

/* A release that never finished self-test must not look successful later. */
bool wh_ota_state_needs_health_check(wh_ota_state_t persisted);

/* Semver-ish comparison: accepts an optional leading 'v', 1-4 numeric
 * components, optional '-pre' / '+build'. Returns <0, 0, >0. Invalid input
 * returns -2. Pre-release sorts before the same numeric version. */
int wh_ota_semver_cmp(const char *a, const char *b);

typedef enum {
    WH_OTA_ACCEPT = 0,
    WH_OTA_REJECT_SCHEMA,
    WH_OTA_REJECT_CHIP,
    WH_OTA_REJECT_HARDWARE,
    WH_OTA_REJECT_SIZE,
    WH_OTA_REJECT_HASH,
    WH_OTA_REJECT_INSECURE_URL,
    WH_OTA_REJECT_VERSION,
    WH_OTA_REJECT_DOWNGRADE,
    WH_OTA_REJECT_SAME_VERSION,
    WH_OTA_REJECT_SIGNATURE,
    WH_OTA_REJECT_CHANNEL,
} wh_ota_reject_t;

const char *wh_ota_reject_code(wh_ota_reject_t r);
const char *wh_ota_reject_message(wh_ota_reject_t r);

typedef struct {
    const char *schema;
    const char *chip;
    const char *hardware;     /* comma-free device hardware id */
    const char *compatible;   /* manifest hardware list as "a,b,c" */
    uint64_t size;
    const char *sha256;
    const char *url;
    const char *version;
    const char *running_version;
    uint64_t partition_size;
    const char *channel;
    bool signature_ok;
    bool allow_downgrade;
} wh_ota_check_t;

/* Applies every content/security rule before a single byte is downloaded. */
wh_ota_reject_t wh_ota_check_fields(const wh_ota_check_t *c);

/* 0..100; 0 while total is unknown/zero. */
uint8_t wh_ota_percent(uint64_t done, uint64_t total);

#ifdef __cplusplus
}
#endif

#endif /* WH_OTA_H */
