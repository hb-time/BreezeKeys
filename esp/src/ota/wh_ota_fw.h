/*
 * ESP32-C3 OTA engine (docs/ota.md):
 *
 *   HTTPS manifest + detached Ed25519 signature
 *   -> policy checks (chip / hardware / size / hash / version / channel)
 *   -> streamed download into the inactive app slot (never RAM-resident)
 *   -> esp_ota_end (image format) + SHA-256 + length verification
 *   -> esp_ota_set_boot_partition + reboot
 *   -> new image self-test -> esp_ota_mark_app_valid_cancel_rollback()
 *   -> on failure esp_ota_mark_app_invalid_rollback_and_reboot() -> old slot
 *
 * TLS always uses the ESP-IDF CA bundle; there is deliberately no "insecure"
 * switch. Content is additionally authenticated by an Ed25519 release key that
 * is compiled into the firmware (only the public key is stored here).
 */
#ifndef WH_OTA_FW_H
#define WH_OTA_FW_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include "esp_err.h"
#include "wh_ota.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WH_OTA_VERSION_LEN 24
#define WH_OTA_URL_LEN 256
#define WH_OTA_NOTES_LEN 200

typedef struct {
    wh_ota_state_t state;
    char current_version[WH_OTA_VERSION_LEN];  /* running image */
    char target_version[WH_OTA_VERSION_LEN];   /* manifest / last target */
    char previous_version[WH_OTA_VERSION_LEN]; /* image before this update */
    char error_code[24];
    char error_message[96];
    char channel[8];
    char notes[WH_OTA_NOTES_LEN];
    char manifest_url[WH_OTA_URL_LEN];
    char running_partition[24];
    char boot_partition[24];
    uint64_t partition_size;
    uint64_t total_bytes;
    uint64_t done_bytes;
    uint64_t image_bytes; /* downloaded image size of the last attempt */
    uint32_t attempt;
    uint8_t percent;
    bool capable;        /* an inactive OTA slot exists */
    bool available;      /* last check found a newer release */
    bool rollback;       /* last result was a rollback */
    bool pending_verify; /* booted image not yet marked valid */
    bool busy;
} wh_ota_status_t;

/* Local health check; returns true only when NVS, Wi-Fi, BLE and the control
 * service look usable. Must not depend on an external keyboard/PC being online. */
typedef bool (*wh_ota_health_fn)(char *reason, size_t reason_cap);
typedef void (*wh_ota_event_fn)(const wh_ota_status_t *st);
typedef void (*wh_ota_release_inputs_fn)(void);

/* Creates the OTA worker, reads the persisted result, reconciles the boot
 * partition state (pending verify / rollback), and schedules the health check
 * for a freshly booted OTA image. Call once in app_main after nvs_flash_init(). */
esp_err_t wh_ota_init(wh_ota_event_fn on_event, wh_ota_health_fn health,
                     wh_ota_release_inputs_fn release_inputs);

/* Fetch + verify a manifest without downloading. Safe to call when idle. */
esp_err_t wh_ota_check(const char *manifest_url);

/* Verify the manifest again, then download and switch slots. `allow_downgrade`
 * is only ever set by the serial console recovery command, never by GATT. */
esp_err_t wh_ota_start(const char *manifest_url, bool allow_downgrade);

/* Cancels CHECKING/DOWNLOADING only; returns ESP_ERR_INVALID_STATE otherwise. */
esp_err_t wh_ota_cancel(void);

/* Clears the persisted last result (support/serial `ota clear`). */
esp_err_t wh_ota_clear_result(void);

void wh_ota_get_status(wh_ota_status_t *out);
bool wh_ota_busy(void);

/* Build the current version/build strings (compile-time, no I/O). */
const char *wh_ota_current_version(void);
const char *wh_ota_current_build(void);

#ifdef __cplusplus
}
#endif

#endif /* WH_OTA_FW_H */
