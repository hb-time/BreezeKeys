/*
 * wifihid-ctrl GATT server transport for the ESP32-C3 WiFi-HID controller.
 *
 * Phase 8 (docs/control-gatt.md):
 *   Service  77696669-6869-6400-6374-726c00000001
 *   Write    77696669-6869-6400-6374-726c00000002  (App -> ESP, newline framed JSON)
 *   Notify   77696669-6869-6400-6374-726c00000003  (ESP -> App, chunked by MTU)
 *
 * The GATT callbacks (BTC task) only buffer bytes / queue frames; protocol
 * parsing and JSON generation happen in the control task and main loop.
 */
#ifndef WH_GATTS_H
#define WH_GATTS_H

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Registers the GATT service, starts advertising `dev_name` and launches the
 * notification TX task. Call after esp_hid_gap_init()/Bluedroid is enabled. */
esp_err_t wh_gatts_init(const char *dev_name);

/* True while the control terminal (phone) is connected over BLE GATT. */
bool wh_gatts_connected(void);

/* Current negotiated ATT MTU (23 until the central requests a larger one). */
uint16_t wh_gatts_mtu(void);

/* Queues one complete JSON frame (a trailing '\n' is appended automatically).
 * Thread-safe; returns 0 on success, -1 when not connected or queue full. */
int wh_gatts_send_frame(const char *json);

/* Blocking read of one received byte from the write characteristic.
 * Returns 1 when a byte was read, 0 on timeout. */
int wh_gatts_read_byte(uint8_t *out, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* WH_GATTS_H */
