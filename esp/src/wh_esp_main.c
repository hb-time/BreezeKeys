/*
 * wifi-hid ESP32-C3 hardware controller (Phase 7, BLE edition).
 *
 *   Bluetooth Low Energy HID keyboard -> ESP32-C3 -> Wi-Fi (Wire Protocol v1,
 *   optional ChaCha20-Poly1305) -> Android phone running the wifi-hid bridge
 *   (discovered over UDP 37652). Multiple paired targets are stored in NVS and
 *   switched from the serial console:
 *
 *     scan                 UDP discover wifi-hid bridges on the LAN
 *     list                 list hosts, pairing state and the active target
 *     pair <idx> <pskhex>  store the 64-hex PSK shown in the phone's QR/URI
 *     use <idx>            release keys and switch to that host
 *     status               Wi-Fi / Bluetooth / session / RTT summary
 *     bt scan [sec]        scan for Bluetooth LE HID keyboards
 *     bt open <idx>        pair/connect a scanned keyboard and persist its identity
 *                          (ble link auto-recovers after sleep/drop/reboot)
 *     bt auto [on|off]     enable/disable background auto-recovery
 *     bt disconnect        disconnect and cancel auto-recovery
 *     key <hex16>          send a raw 8-byte boot keyboard report (debug)
 *     ping                 send a PING and wait for PONG
 *     help
 *
 * Hardware note: ESP32-C3 has a single RISC-V core with Wi-Fi + Bluetooth LE
 * only (no Bluetooth Classic). The keyboard therefore has to be a BLE HID
 * (Bluetooth 4.0/5.0 BLE) keyboard; Classic-only keyboards are not supported.
 * Classic ESP32 boards (BT Classic + BLE) need CONFIG_BT_CLASSIC_ENABLED and
 * CONFIG_BT_HID_HOST_ENABLED in sdkconfig.defaults plus board = esp32dev.
 * See docs/verify-phase7.md.
 */
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "driver/uart.h"
#include "esp_event.h"
#include "esp_hid_common.h"
#include "esp_hidh.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_hidh_bluedroid.h"
#if CONFIG_BT_BLE_ENABLED
#include "esp_hidh_gattc.h"
#endif
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#ifdef CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
#include "driver/usb_serial_jtag.h"
#endif

#include "wh_client.h"
#include "wh_crypto.h"
#include "wh_disc.h"
#include "wh_kbd.h"
#include "wh_link.h"
#include "wh_switch.h"
#include "wh_text.h"

#include "esp_hid_gap.h"
#include "esp_coexist.h"

/* Phase 8: BLE GATT control terminal (docs/control-gatt.md). */
#include "cJSON.h"
#include "esp_bt.h"
#include "esp_bt_device.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "wh_gatts.h"
#include "wh_ota_fw.h"

#define TAG "wifihid-esp"
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_ASSOC_BIT BIT1
#define NVS_NS "whcfg"
#define KEEPALIVE_MS 250
#define RECONNECT_MS 2000
/* A live host answers every keepalive PING; the receiver closes at 5 s, so
 * mirror that on this side instead of trusting a half-open TCP socket. */
#define HOST_PONG_TIMEOUT_MS 5000u
#define HOST_CONNECT_STACK 4096
#define HOST_CONNECT_PRIO 4
#define BT_RETRY_MS 10000
#define BT_SCAN_MAX 32
/* esp_hidh_init() creates its event task at uxTaskPriorityGet(NULL), i.e. the
 * app_main priority (1). On the single-core C3 that task only runs when the
 * Wi-Fi/BT tasks (23) and lwIP (18) are idle, so queued GATTC notifications
 * (its event queue is only 5 deep, posted with portMAX_DELAY) stall the BLE
 * host and then reach the HID callback in bursts. Run it between the app and
 * lwIP instead. */
#define WH_HIDH_EVENT_PRIO 12
/* The HID forwarding loop runs at app_main's priority 1 by default, below
 * Wi-Fi (23) and lwIP (18), so bursts of traffic delay the queue drain and
 * the TCP forward. Keep it above the background tasks but below the HID event
 * task and the network stack; it blocks on the BLE queue when idle. */
#define WH_MAIN_LOOP_PRIO 5

uint64_t wh_port_now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000);
}

/* ------------------------------------------------------------------------- */
/* Wi-Fi station                                                             */
/* ------------------------------------------------------------------------- */

static EventGroupHandle_t g_wifi_events;
static esp_netif_t *g_netif;
static bool g_has_wifi_creds;
static bool g_wifi_started;
static volatile uint8_t g_wifi_last_reason;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (g_has_wifi_creds) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(g_wifi_events, WIFI_ASSOC_BIT);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *ev = data;

        xEventGroupClearBits(g_wifi_events, WIFI_CONNECTED_BIT | WIFI_ASSOC_BIT);
        g_wifi_last_reason = ev ? (uint8_t)ev->reason : 0;
        ESP_LOGW(TAG, "wifi disconnected (reason=%d)%s", ev ? ev->reason : -1,
                 g_has_wifi_creds ? ", reconnecting" : "");
        if (g_has_wifi_creds) {
            esp_wifi_connect();
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = data;

        ESP_LOGI(TAG, "wifi got ip " IPSTR, IP2STR(&ev->ip_info.ip));
        xEventGroupSetBits(g_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_once(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();

    g_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    g_netif = esp_netif_create_default_wifi_sta();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
    ESP_ERROR_CHECK(esp_wifi_start());
    g_wifi_started = true;
}

static esp_err_t wifi_apply(const char *ssid, const char *pass)
{
    wifi_config_t wc = {0};
    size_t slen = strlen(ssid);
    size_t plen = strlen(pass);

    if (slen == 0 || slen > 32 || plen > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(wc.sta.ssid, ssid, slen);
    memcpy(wc.sta.password, pass, plen);
    wc.sta.threshold.authmode = plen > 0 ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    g_has_wifi_creds = true;
    xEventGroupClearBits(g_wifi_events, WIFI_CONNECTED_BIT | WIFI_ASSOC_BIT);
    g_wifi_last_reason = 0;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    (void)esp_wifi_disconnect();
    return esp_wifi_connect();
}

static bool wifi_is_connected(void)
{
    return g_wifi_events != NULL &&
           (xEventGroupGetBits(g_wifi_events) & WIFI_CONNECTED_BIT) != 0;
}

static bool wifi_ip_string(char *out, size_t cap)
{
    esp_netif_ip_info_t info;

    if (out == NULL || cap == 0) {
        return false;
    }
    out[0] = '\0';
    if (!g_wifi_started || esp_netif_get_ip_info(g_netif, &info) != ESP_OK) {
        return false;
    }
    snprintf(out, cap, IPSTR, IP2STR(&info.ip));
    return true;
}

static bool wifi_assoc(void)
{
    return g_wifi_events != NULL && (xEventGroupGetBits(g_wifi_events) & WIFI_ASSOC_BIT) != 0;
}

static int wifi_rssi(void)
{
    wifi_ap_record_t ap;

    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        return ap.rssi;
    }
    return 0;
}

/* ------------------------------------------------------------------------- */
/* NVS persistence                                                           */
/* ------------------------------------------------------------------------- */

static wh_hosts g_hosts;

/* Active-host switches happen many times per session. Storing the active index
 * in its own NVS u8 key avoids rewriting the entire g_hosts blob on every
 * switch, and deferring the commit keeps BLE HID forwarding jitter-free. */
#define HOSTS_PERSIST_DELAY_MS 1500u
#define NVS_ACTIVE_NONE 0xFFu
static bool g_hosts_dirty;
static uint64_t g_hosts_dirty_since;
static int s_saved_active = -2;

static uint8_t encode_active_host(int active)
{
    return (active >= 0 && active < WH_MAX_HOSTS) ? (uint8_t)active : NVS_ACTIVE_NONE;
}

static int decode_active_host(uint8_t raw)
{
    return (raw < (uint8_t)WH_MAX_HOSTS) ? (int)raw : -1;
}

static void save_active_host(void)
{
    nvs_handle_t nvs;
    esp_err_t err;

    if (g_hosts.active == s_saved_active) {
        g_hosts_dirty = false;
        return;
    }
    err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open for active save failed: %d", (int)err);
        return;
    }
    err = nvs_set_u8(nvs, "active", encode_active_host(g_hosts.active));
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving active host failed: %d", (int)err);
    } else {
        s_saved_active = g_hosts.active;
        g_hosts_dirty = false;
    }
    nvs_close(nvs);
}

static void save_hosts(void)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &nvs);

    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs_open for save failed: %d", (int)err);
        return;
    }
    err = nvs_set_blob(nvs, "hosts", &g_hosts, sizeof(g_hosts));
    if (err == ESP_OK) {
        err = nvs_set_u8(nvs, "active", encode_active_host(g_hosts.active));
    }
    if (err == ESP_OK) {
        err = nvs_commit(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving hosts failed: %d", (int)err);
    } else {
        s_saved_active = g_hosts.active;
        g_hosts_dirty = false;
    }
    nvs_close(nvs);
}

/* Marks the active-host index for a deferred single-byte NVS commit. */
static void mark_hosts_dirty(uint64_t now)
{
    g_hosts_dirty = true;
    g_hosts_dirty_since = now;
}

/* Flushes a pending selection before an explicit reboot. */
static void hosts_flush(void)
{
    if (g_hosts_dirty) {
        save_active_host();
    }
}

/* Single coalesced NVS u8 write; called from the main loop while idle. */
static void hosts_persist_poll(uint64_t now)
{
    if (!g_hosts_dirty || now - g_hosts_dirty_since < HOSTS_PERSIST_DELAY_MS) {
        return;
    }
    save_active_host();
    if (g_hosts_dirty) {
        /* NVS was busy/failed: retry after another quiet period. */
        g_hosts_dirty_since = now;
    }
}

static void load_hosts(void)
{
    nvs_handle_t nvs;
    size_t sz = sizeof(g_hosts);
    uint8_t active_raw = NVS_ACTIVE_NONE;

    wh_hosts_init(&g_hosts);
    s_saved_active = -2;
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(nvs, "hosts", &g_hosts, &sz) != ESP_OK || sz != sizeof(g_hosts)) {
        wh_hosts_init(&g_hosts);
    } else {
        if (nvs_get_u8(nvs, "active", &active_raw) == ESP_OK) {
            g_hosts.active = decode_active_host(active_raw);
            s_saved_active = g_hosts.active;
        } else if (g_hosts.active < -1 || g_hosts.active >= WH_MAX_HOSTS) {
            g_hosts.active = -1;
        }
    }
    nvs_close(nvs);
}

static bool g_wifi_creds_cached;
static char g_wifi_ssid_cached[33];

static void save_wifi_creds(const char *ssid, const char *pass)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_str(nvs, "wifi_ssid", ssid);
    (void)nvs_set_str(nvs, "wifi_pass", pass);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
    snprintf(g_wifi_ssid_cached, sizeof(g_wifi_ssid_cached), "%s", ssid != NULL ? ssid : "");
    g_wifi_creds_cached = true;
}

static bool load_wifi_creds(char *ssid, size_t ssid_cap, char *pass, size_t pass_cap)
{
    nvs_handle_t nvs;
    size_t slen = ssid_cap;
    size_t plen = pass_cap;
    bool ok = false;

    ssid[0] = '\0';
    pass[0] = '\0';
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    if (nvs_get_str(nvs, "wifi_ssid", ssid, &slen) == ESP_OK) {
        if (nvs_get_str(nvs, "wifi_pass", pass, &plen) != ESP_OK) {
            pass[0] = '\0';
        }
        ok = ssid[0] != '\0';
    }
    nvs_close(nvs);
    snprintf(g_wifi_ssid_cached, sizeof(g_wifi_ssid_cached), "%s", ok ? ssid : "");
    g_wifi_creds_cached = true;
    return ok;
}

static bool cached_wifi_ssid(char *ssid, size_t ssid_cap)
{
    if (!g_wifi_creds_cached) {
        char tmp_ssid[33];
        char tmp_pass[65];
        (void)load_wifi_creds(tmp_ssid, sizeof(tmp_ssid), tmp_pass, sizeof(tmp_pass));
        wh_secure_zero(tmp_pass, sizeof(tmp_pass));
    }
    if (ssid != NULL && ssid_cap > 0) {
        snprintf(ssid, ssid_cap, "%s", g_wifi_ssid_cached);
    }
    return g_wifi_ssid_cached[0] != '\0';
}

static void save_bt_target(const uint8_t bda[6], uint8_t transport, uint8_t addr_type,
                           const char *name)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_blob(nvs, "bt_bda", bda, 6);
    (void)nvs_set_u8(nvs, "bt_tr", transport);
    (void)nvs_set_u8(nvs, "bt_at", addr_type);
    if (name != NULL && name[0] != '\0') {
        (void)nvs_set_str(nvs, "bt_name", name);
    }
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

/* Auto-recovery intent. A keyboard that was paired before this key existed is
 * treated as auto-enabled so upgrading does not lose the recovery behaviour. */
static bool g_bt_auto = true; /* mirror of NVS "bt_auto" */

static void save_bt_auto(bool enabled)
{
    nvs_handle_t nvs;

    if (g_bt_auto == enabled) {
        return; /* avoid flash wear when the state did not change */
    }
    g_bt_auto = enabled;
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_u8(nvs, "bt_auto", enabled ? 1u : 0u);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static bool load_bt_target(uint8_t bda[6], uint8_t *transport, uint8_t *addr_type,
                           char *name, size_t name_len, bool *auto_recover)
{
    nvs_handle_t nvs;
    size_t sz = 6;
    bool ok = false;

    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    *addr_type = 0;
    if (name != NULL && name_len > 0) {
        name[0] = '\0';
    }
    *auto_recover = true;
    if (nvs_get_blob(nvs, "bt_bda", bda, &sz) == ESP_OK && sz == 6 &&
        nvs_get_u8(nvs, "bt_tr", transport) == ESP_OK) {
        uint8_t auto_flag = 1;

        (void)nvs_get_u8(nvs, "bt_at", addr_type);
        (void)nvs_get_u8(nvs, "bt_auto", &auto_flag);
        *auto_recover = auto_flag != 0;
        if (name != NULL && name_len > 0) {
            size_t nsz = name_len;

            if (nvs_get_str(nvs, "bt_name", name, &nsz) != ESP_OK) {
                name[0] = '\0';
            }
        }
        ok = true;
    }
    nvs_close(nvs);
    return ok;
}

static void clear_bt_target(void)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        (void)nvs_erase_key(nvs, "bt_bda");
        (void)nvs_erase_key(nvs, "bt_tr");
        (void)nvs_erase_key(nvs, "bt_at");
        (void)nvs_erase_key(nvs, "bt_name");
        (void)nvs_erase_key(nvs, "bt_auto");
        (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

/* ------------------------------------------------------------------------- */
/* Bluetooth HID keyboard (host)                                             */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t usage; /* esp_hid_usage_t: 1 keyboard, 2 mouse, ... */
    uint16_t report_id;
    uint16_t length;
    uint8_t data[16];
} bt_input_evt_t;

typedef struct {
    bool valid;
    uint8_t bda[6];
    uint8_t transport;
    uint8_t addr_type;
    int8_t rssi;
    bool is_hid; /* keyboard / mouse HID device (connectable from the control app) */
    char name[64];
} bt_scan_slot_t;

static QueueHandle_t g_bt_queue;
static volatile esp_hidh_dev_t *g_hid_dev;
static bool s_bt_suspended;
static bool s_gatt_ota_pending;
static char s_gatt_ota_url[WH_OTA_URL_LEN];
static uint64_t s_gatt_ota_at;
static bool s_ota_gatt_origin;
static bool s_ota_was_busy;
static uint64_t s_ota_reboot_check_at;
/* Survives a rollback reboot so the previous image can report how far it got. */
RTC_NOINIT_ATTR static uint32_t s_boot_stage;
static volatile bool g_bt_connected;
static volatile bool g_bt_scanning;
static bt_scan_slot_t g_bt_scan[BT_SCAN_MAX];
static volatile int g_bt_scan_count;
static uint32_t g_bt_frames;
static bool g_bt_ready;
static uint8_t g_bt_saved_bda[6]; /* bonded identity (or last-known) keyboard address */
static uint8_t g_bt_saved_tr;
static uint8_t g_bt_saved_at; /* BLE address type: 0 public / 1 random */
static char g_bt_saved_name[64];
static bool g_bt_have_saved;
static volatile bool g_bt_open_busy;
static volatile bool g_bt_fast_conn_pending;
static uint64_t g_bt_fast_conn_at_ms;
static char g_bt_conn_name[64];
static uint8_t g_bt_conn_bda[6]; /* address actually used for the live connection */
static volatile bool g_bt_conn_bda_valid;

/* Single BLE link supervisor: every (re)connect decision lives in wh_link.c. */
static wh_link_t g_bt_link;

/* Target -> ESP host-switch intents (UDP side channel, see wh_switch.h). */
static int g_switch_fd = -1;
static uint64_t g_switch_last_ts[WH_MAX_HOSTS];
static uint64_t g_switch_last_rx_ms;
static uint32_t g_switch_accepted;
static uint32_t g_switch_rejected;
/* Cursor-zone samples (v2): candidate seam + dwell, and switch cooldown. */
static int g_zone_candidate = -1;
static uint64_t g_zone_since_ms;
static uint64_t g_zone_last_switch_ms;
static uint32_t g_zone_accepted;
static uint32_t g_zone_samples;

/* Layered latency diagnostics: BLE arrival -> forwarded report -> loop period.
 * Windowed counters are returned by get_state and reset on read so the app or
 * a test script can compare the ESP layers against the PC target's arrival
 * gaps in the same interval. */
static volatile uint32_t g_diag_ble_mouse;
static volatile uint32_t g_diag_ble_gap_max;
static volatile uint32_t g_diag_ble_gap50;
static volatile uint64_t g_diag_ble_last_ms;
static uint32_t g_diag_tx_mouse;
static uint32_t g_diag_tx_gap_max;
static uint32_t g_diag_tx_step_max;
static uint32_t g_diag_tx_block_max;
static uint64_t g_diag_tx_last_ms;
static uint32_t g_diag_loop_gap_max;
static uint64_t g_diag_loop_last_ms;

/* Control-terminal text pipeline (docs/control-text-input.md). */
static wh_text_t g_text;
static QueueHandle_t s_text_q;
static volatile bool s_text_running;
static volatile bool s_text_stop_req;
static void text_abort(const char *reason);

typedef enum {
    BT_SCAN_USER = 0,  /* control app / serial "bt scan": results only */
    BT_SCAN_RECOVER,   /* background auto-recovery window */
} bt_scan_kind_t;

/* Cross-context hand-off: the esp_hidh event task and the open/scan tasks only
 * set flags; the main loop consumes them and drives the state machine. */
static volatile bool g_bt_close_pending;
static volatile uint8_t g_bt_close_reason;
static volatile bool g_bt_kbd_release_pending;
static volatile bool g_bt_open_result_pending;
static volatile bool g_bt_open_ok;
static volatile uint32_t g_bt_open_result_seq;
static volatile uint64_t g_bt_open_duration_ms;
static volatile bool g_bt_scan_done_pending;
static volatile int g_bt_scan_kind;
static volatile bool g_bt_scan_match;
static volatile int g_bt_scan_total;
static volatile bool g_bt_user_scan_queued;
static uint64_t g_bt_user_quiet_until; /* user is interacting: pause background scans */
static bool s_kbd_scan_pending; /* user scan in flight (control app) */

static const char *bt_disconnect_reason_str(uint8_t reason)
{
    switch (reason) {
    case 0x08:
        return "supervision timeout";
    case 0x13:
        return "remote user terminated";
    case 0x16:
        return "remote device terminated";
    case 0x22:
        return "LMP response timeout";
    case 0x3B:
        return "unacceptable connection parameters";
    case 0x3E:
        return "connection failed to be established";
    default:
        return "other";
    }
}

static void hidh_callback(void *handler_args, esp_event_base_t base, int32_t id, void *event_data)
{
    esp_hidh_event_data_t *param = event_data;
    (void)handler_args;
    (void)base;

    switch ((esp_hidh_event_t)id) {
    case ESP_HIDH_OPEN_EVENT:
        if (param->open.status == ESP_OK) {
            const uint8_t *bda = esp_hidh_dev_bda_get(param->open.dev);

            g_hid_dev = param->open.dev;
            g_bt_connected = true;
            {
                const char *dev_name = esp_hidh_dev_name_get(param->open.dev);

                snprintf(g_bt_conn_name, sizeof(g_bt_conn_name), "%s",
                         dev_name != NULL ? dev_name : "BLE Keyboard");
            }
            if (bda != NULL) {
                memcpy(g_bt_conn_bda, bda, 6);
                g_bt_conn_bda_valid = true;
                g_bt_saved_tr = (uint8_t)esp_hidh_dev_transport_get(param->open.dev);
                /* Request a short BLE connection interval once the HID
                 * services are up; the Bluedroid default (30-50 ms) makes the
                 * touchpad pointer visibly choppy. */
                g_bt_fast_conn_at_ms = wh_port_now_ms() + 600;
                g_bt_fast_conn_pending = true;
            }
            printf("[bt] keyboard connected: %s\n", esp_hidh_dev_name_get(param->open.dev));
            ESP_LOGI(TAG, "HID open: %s", esp_hidh_dev_name_get(param->open.dev));
        } else {
            /* esp_hidh_dev_open() returns NULL for this case; the open task
             * reports the failure to the main loop. */
            printf("[bt] open failed (status=%d)\n", (int)param->open.status);
        }
        break;
    case ESP_HIDH_CLOSE_EVENT: {
        if (g_hid_dev == param->close.dev) {
            g_hid_dev = NULL;
        }
        g_bt_connected = false;
        g_bt_conn_name[0] = '\0';
        g_bt_conn_bda_valid = false;
        g_bt_close_reason = (uint8_t)param->close.reason;
        g_bt_close_pending = true;
        /* Never touch the Wi-Fi session from this callback: the main loop sends
         * the all-zero keyboard/mouse reports so a held key cannot stick. */
        g_bt_kbd_release_pending = true;
        printf("[bt] keyboard disconnected (reason=0x%02x %s)\n",
               (unsigned)g_bt_close_reason, bt_disconnect_reason_str(g_bt_close_reason));
        ESP_LOGW(TAG, "HID close: reason=0x%02x %s", (unsigned)g_bt_close_reason,
                 bt_disconnect_reason_str(g_bt_close_reason));
        /* esp_hidh frees the device object after this event returns. */
        break;
    }
    case ESP_HIDH_INPUT_EVENT:
        if (g_bt_queue != NULL &&
            param->input.length <= sizeof(((bt_input_evt_t *)0)->data)) {
            bt_input_evt_t ev;

            if (param->input.usage == ESP_HID_USAGE_MOUSE) {
                uint64_t ts = wh_port_now_ms();

                if (g_diag_ble_last_ms != 0) {
                    uint32_t gap = (uint32_t)(ts - g_diag_ble_last_ms);

                    if (gap > g_diag_ble_gap_max) {
                        g_diag_ble_gap_max = gap;
                    }
                    if (gap > 50) {
                        g_diag_ble_gap50++;
                    }
                }
                g_diag_ble_last_ms = ts;
                g_diag_ble_mouse++;
            }
            memset(&ev, 0, sizeof(ev));
            ev.usage = (uint8_t)param->input.usage;
            ev.report_id = param->input.report_id;
            ev.length = param->input.length;
            memcpy(ev.data, param->input.data, param->input.length);
            (void)xQueueSend(g_bt_queue, &ev, 0);
        }
        break;
    default:
        break;
    }
}

static esp_err_t bt_init(void)
{
    esp_err_t err;
    esp_hidh_config_t cfg;

    g_bt_queue = xQueueCreate(32, sizeof(bt_input_evt_t));
    if (g_bt_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = esp_hid_gap_init(HID_HOST_MODE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hid_gap_init failed: %d", (int)err);
        return err;
    }
    {
        esp_err_t coex = esp_coex_preference_set(ESP_COEX_PREFER_WIFI);

        printf("[bt] coexist preference Wi-Fi (ret=%d)\n", (int)coex);
    }
    memset(&cfg, 0, sizeof(cfg));
    cfg.callback = hidh_callback;
    cfg.event_stack_size = 4096;
#if CONFIG_BT_BLE_ENABLED
    /* Required before esp_hidh_init() in BLE mode (matches the ESP-IDF
     * esp_hid_host example); without it esp_hidh_init blocks. */
    err = esp_ble_gattc_register_callback(esp_hidh_gattc_event_handler);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ble_gattc_register_callback failed: %d", (int)err);
        return err;
    }
#endif
    err = esp_hidh_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hidh_init failed: %d", (int)err);
        return err;
    }
    {
        TaskHandle_t hidh = xTaskGetHandle("esp_hidh_events");

        if (hidh != NULL) {
            UBaseType_t prev = uxTaskPriorityGet(hidh);

            vTaskPrioritySet(hidh, WH_HIDH_EVENT_PRIO);
            printf("[bt] esp_hidh events task priority %u -> %u\n",
                   (unsigned)prev, (unsigned)WH_HIDH_EVENT_PRIO);
        } else {
            printf("[bt] esp_hidh events task not found\n");
        }
    }
    g_bt_ready = true;
    return ESP_OK;
}

typedef struct {
    bt_scan_slot_t slots[BT_SCAN_MAX];
    int count;
    int total;
    uint32_t seconds;
    bt_scan_kind_t kind;
    wh_link_target_t target; /* snapshot taken on the main loop */
} bt_scan_job_t;

static bool bt_slot_matches_target(const wh_link_target_t *t, const bt_scan_slot_t *s)
{
    if (!t->valid || !s->valid) {
        return false;
    }
    if (t->transport != s->transport) {
        return false;
    }
    /* Address-only identity match. Never match by name or RSSI: a stranger's
     * keyboard must not be connected automatically. */
    return memcmp(t->bda, s->bda, 6) == 0;
}

static void bt_fill_slot(bt_scan_slot_t *slot, const esp_hid_scan_result_t *r)
{
    memset(slot, 0, sizeof(*slot));
    memcpy(slot->bda, r->bda, 6);
    slot->transport = (uint8_t)r->transport;
    slot->addr_type = (r->transport == ESP_HID_TRANSPORT_BLE) ? (uint8_t)r->ble.addr_type : 0;
    slot->rssi = (int8_t)r->rssi;
    /* esp_hid_usage_from_appearance() in this IDF always reports GENERIC,
     * so classify BLE HID candidates from the HID appearance category
     * (0x03C0..0x03CF: keyboard 0x03C1, mouse 0x03C2, ...) as well. */
    slot->is_hid = (r->usage == ESP_HID_USAGE_KEYBOARD || r->usage == ESP_HID_USAGE_MOUSE) ||
                   (r->transport == ESP_HID_TRANSPORT_BLE &&
                    ((unsigned)r->ble.appearance & 0xFFC0u) == 0x03C0u);
    snprintf(slot->name, sizeof(slot->name), "%s", r->name ? r->name : "(unnamed)");
    slot->valid = true;
}

static void bt_scan_task(void *arg)
{
    bt_scan_job_t *job = arg;
    esp_hid_scan_result_t *results = NULL;
    size_t n = 0;
    esp_err_t err;
    int copied = 0;
    int total = 0;
    bool match = false;
    bool name_hint = false;
    bt_scan_slot_t hint_slot;
    bt_scan_slot_t match_slot;

    memset(&match_slot, 0, sizeof(match_slot));
    memset(&hint_slot, 0, sizeof(hint_slot));
    err = wh_ble_scan_bounded(job->seconds, &n, &results);
    if (err != ESP_OK) {
        printf("[bt] scan failed: %d\n", (int)err);
        g_bt_scan_count = 0;
        g_bt_scan_total = 0;
        g_bt_scan_match = false;
        g_bt_scan_done_pending = true;
        g_bt_scanning = false;
        free(job);
        vTaskDelete(NULL);
        return;
    }
    for (esp_hid_scan_result_t *r = results; r != NULL; r = r->next) {
        bt_scan_slot_t slot;

        total++;
        bt_fill_slot(&slot, r);
        if (!name_hint && job->target.name[0] != '\0' && slot.name[0] != '\0' &&
            strcmp(job->target.name, slot.name) == 0) {
            /* Same keyboard name, different address: a B.O.W-style peripheral
             * that re-paired. Never connect it automatically; tell the user. */
            name_hint = true;
            hint_slot = slot;
        }
        if (!match && bt_slot_matches_target(&job->target, &slot)) {
            /* Keep the paired keyboard even when a crowded 2.4 GHz band fills
             * the result table: recovery must never miss it. */
            match = true;
            match_slot = slot;
        }
        if (copied < BT_SCAN_MAX) {
            job->slots[copied] = slot;
            printf("[bt] scan[%d] %s %02x:%02x:%02x:%02x:%02x:%02x name=\"%s\" usage=%s rssi=%d\n",
                   copied, r->transport == ESP_HID_TRANSPORT_BLE ? "BLE" : "BT ",
                   slot.bda[0], slot.bda[1], slot.bda[2], slot.bda[3], slot.bda[4],
                   slot.bda[5], slot.name, esp_hid_usage_str(r->usage), (int)r->rssi);
            copied++;
        }
    }
    esp_hid_scan_results_free(results);
    if (match && (copied == BT_SCAN_MAX) &&
        !bt_slot_matches_target(&job->target, &job->slots[BT_SCAN_MAX - 1])) {
        job->slots[BT_SCAN_MAX - 1] = match_slot; /* guarantee the keyboard is listed */
    }
    job->count = copied;
    job->total = total;
    g_bt_scan_count = copied;
    g_bt_scan_total = total;
    g_bt_scan_match = match;
    for (int i = 0; i < copied; i++) {
        g_bt_scan[i] = job->slots[i];
    }
    if (job->kind == BT_SCAN_RECOVER && !match && name_hint &&
        !bt_slot_matches_target(&job->target, &hint_slot)) {
        printf("[bt] recovery: named candidate \"%s\" at %02x:%02x:%02x:%02x:%02x:%02x but the "
               "stored identity differs; manual re-pair required (no auto-connect)\n",
               hint_slot.name, hint_slot.bda[0], hint_slot.bda[1], hint_slot.bda[2],
               hint_slot.bda[3], hint_slot.bda[4], hint_slot.bda[5]);
    }
    if (job->kind == BT_SCAN_RECOVER) {
        printf("[bt] recovery scan done: %d device(s), identity match=%s\n", total,
               match ? "yes" : "no");
    } else {
        printf("[bt] scan done: %d device(s); use \"bt open <idx>\"\n", total);
    }
    g_bt_scan_done_pending = true;
    g_bt_scanning = false;
    free(job);
    vTaskDelete(NULL);
}

static bool bt_start_scan(uint32_t seconds, bt_scan_kind_t kind)
{
    bt_scan_job_t *job;

    if (!g_bt_ready) {
        printf("[bt] Bluetooth HID host is not initialised\n");
        return false;
    }
    if (g_bt_scanning) {
        printf("[bt] scan already running\n");
        return false;
    }
    if (g_bt_open_busy) {
        printf("[bt] BLE connect attempt in progress; wait for it to finish\n");
        return false;
    }
    if (seconds < 3) {
        seconds = 3;
    }
    if (seconds > 20) {
        seconds = 20;
    }
    job = calloc(1, sizeof(*job));
    if (job == NULL) {
        printf("[bt] out of memory\n");
        return false;
    }
    job->seconds = seconds;
    job->kind = kind;
    job->target = g_bt_link.target;
    if (kind == BT_SCAN_USER) {
        /* Give the control app a quiet window to pick a candidate and connect
         * without a background recovery window stealing the radio. */
        g_bt_user_quiet_until = wh_port_now_ms() + 30000;
    }
    g_bt_scan_kind = kind;
    g_bt_scan_done_pending = false;
    g_bt_scanning = true;
    g_bt_scan_count = 0;
    if (xTaskCreate(bt_scan_task, "bt_scan", 8192, job, 4, NULL) != pdPASS) {
        free(job);
        g_bt_scanning = false;
        printf("[bt] failed to start scan task\n");
        return false;
    }
    if (kind == BT_SCAN_USER) {
        printf("[bt] scanning for %" PRIu32 " s (put the keyboard in pairing mode)...\n",
               seconds);
    }
    return true;
}

typedef struct {
    uint8_t bda[6];
    uint8_t transport;
    uint8_t addr_type;
    uint32_t seq;
} bt_open_req_t;

/* esp_hidh_dev_open() blocks until Bluedroid reports the GATTC open result
 * (which may take many seconds or never arrive for a non-connectable peer).
 * Run it in its own task so Wi-Fi keepalive, the phone session and the serial
 * console keep working while a BLE connection is being attempted. */
static void bt_open_task(void *arg)
{
    bt_open_req_t *req = arg;
    esp_hidh_dev_t *dev;
    uint64_t started = wh_port_now_ms();

    printf("[bt] connecting to %02x:%02x:%02x:%02x:%02x:%02x (type=%u)...\n",
           req->bda[0], req->bda[1], req->bda[2], req->bda[3], req->bda[4],
           req->bda[5], (unsigned)req->addr_type);
    dev = esp_hidh_dev_open(req->bda, (esp_hid_transport_t)req->transport,
                            req->addr_type);
    if (dev == NULL) {
        printf("[bt] open failed (unreachable or not a HID device)\n");
    }
    g_bt_open_busy = false;
    g_bt_open_result_seq = req->seq;
    g_bt_open_ok = (dev != NULL);
    g_bt_open_duration_ms = wh_port_now_ms() - started;
    g_bt_open_result_pending = true;
    free(req);
    vTaskDelete(NULL);
}

static bool bt_open_async(const uint8_t bda[6], uint8_t transport, uint8_t addr_type,
                          uint32_t seq)
{
    bt_open_req_t *req;

    if (!g_bt_ready) {
        printf("[bt] Bluetooth HID host is not initialised\n");
        return false;
    }
    if (g_bt_open_busy) {
        printf("[bt] a BLE connect attempt is already in progress\n");
        return false;
    }
    req = calloc(1, sizeof(*req));
    if (req == NULL) {
        printf("[bt] out of memory\n");
        return false;
    }
    memcpy(req->bda, bda, 6);
    req->transport = transport;
    req->addr_type = addr_type;
    req->seq = seq;
    g_bt_open_busy = true;
    if (xTaskCreate(bt_open_task, "bt_open", 6144, req, 4, NULL) != pdPASS) {
        g_bt_open_busy = false;
        free(req);
        printf("[bt] failed to start BLE open task\n");
        return false;
    }
    return true;
}

/* Normalise a scanned address type for the controller: public/random identity
 * (2/3) map onto the connectable public/random types. */
static uint8_t bt_connectable_addr_type(uint8_t addr_type)
{
    return (uint8_t)(addr_type & 0x1u);
}

static void bt_save_identity(const uint8_t bda[6], uint8_t transport, uint8_t addr_type,
                             const char *name)
{
    uint8_t at = bt_connectable_addr_type(addr_type);
    char new_name[64];
    bool changed;

    snprintf(new_name, sizeof(new_name), "%s",
             (name != NULL && name[0] != '\0') ? name : g_bt_saved_name);
    changed = !g_bt_have_saved || memcmp(g_bt_saved_bda, bda, 6) != 0 ||
              g_bt_saved_tr != transport || g_bt_saved_at != at ||
              strcmp(g_bt_saved_name, new_name) != 0;
    memcpy(g_bt_saved_bda, bda, 6);
    g_bt_saved_tr = transport;
    g_bt_saved_at = at;
    snprintf(g_bt_saved_name, sizeof(g_bt_saved_name), "%s", new_name);
    g_bt_have_saved = true;
    if (changed) {
        /* Only write NVS when the identity actually changed: a keyboard that
         * reconnects every few minutes must not wear the flash. */
        save_bt_target(g_bt_saved_bda, g_bt_saved_tr, g_bt_saved_at, g_bt_saved_name);
    }
}

/* Map a peer address to the bonded identity address (RPA-aware). The Bluetooth
 * stack persists the keys, this only reads its bond table: no key material is
 * copied, logged or stored by the firmware. */
static int bt_bond_count(void)
{
    int n = esp_ble_get_bond_device_num();

    return n > 0 ? n : 0;
}

static bool bt_bond_identity(const uint8_t bda[6], uint8_t out_bda[6], uint8_t *out_type)
{
#if CONFIG_BT_BLE_ENABLED
    esp_ble_bond_dev_t list[16];
    int num = (int)(sizeof(list) / sizeof(list[0]));

    memcpy(out_bda, bda, 6);
    if (out_type != NULL) {
        *out_type = 0;
    }
    if (esp_ble_get_bond_device_list(&num, list) != ESP_OK || num <= 0) {
        return false;
    }
    for (int i = 0; i < num; i++) {
        if (memcmp(list[i].bd_addr, bda, 6) == 0) {
            memcpy(out_bda, list[i].bd_addr, 6);
            if (out_type != NULL) {
                *out_type = bt_connectable_addr_type(list[i].bd_addr_type);
            }
            return true;
        }
    }
#endif
    return false;
}

static bool bt_target_from_slot(const bt_scan_slot_t *slot, wh_link_target_t *out)
{
    uint8_t bda[6];
    uint8_t addr_type = slot->addr_type;
    bool bonded;

    memcpy(bda, slot->bda, 6);
    bonded = bt_bond_identity(slot->bda, bda, &addr_type);
    memset(out, 0, sizeof(*out));
    memcpy(out->bda, bda, 6);
    out->addr_type = bt_connectable_addr_type(addr_type);
    out->transport = slot->transport;
    out->valid = true;
    snprintf(out->name, sizeof(out->name), "%s", slot->name[0] ? slot->name : "BLE Keyboard");
    printf("[bt] identity: scan=%02x:%02x:%02x:%02x:%02x:%02x type=%u, bond=%s, using "
           "%02x:%02x:%02x:%02x:%02x:%02x type=%u\n",
           slot->bda[0], slot->bda[1], slot->bda[2], slot->bda[3], slot->bda[4],
           slot->bda[5], (unsigned)slot->addr_type, bonded ? "yes" : "no", out->bda[0],
           out->bda[1], out->bda[2], out->bda[3], out->bda[4], out->bda[5],
           (unsigned)out->addr_type);
    return true;
}

/* Start a manual connection (control app / serial / bt open): arm auto-recovery
 * for that identity and hand out a connect ticket. */
static bool bt_connect_target(const wh_link_target_t *target, uint64_t now, const char *why)
{
    uint32_t seq;

    save_bt_auto(true);
    g_bt_user_quiet_until = now + 30000;
    wh_link_arm(&g_bt_link, target, now);
    seq = wh_link_begin_connect(&g_bt_link, now, false);
    if (seq == 0) {
        return false;
    }
    printf("[bt] %s: opening %02x:%02x:%02x:%02x:%02x:%02x type=%u \"%s\" (auto-recovery on)\n",
           why, target->bda[0], target->bda[1], target->bda[2], target->bda[3],
           target->bda[4], target->bda[5], (unsigned)target->addr_type, target->name);
    if (!bt_open_async(target->bda, target->transport, target->addr_type, seq)) {
        wh_link_on_connect_result(&g_bt_link, now, seq, false);
        return false;
    }
    return true;
}

static void bt_open_slot(int idx)
{
    wh_link_target_t target;

    if (idx < 0 || idx >= g_bt_scan_count || !g_bt_scan[idx].valid) {
        printf("[bt] no scan result %d (run \"bt scan\" first)\n", idx);
        return;
    }
    if (g_bt_connected) {
        printf("[bt] keyboard already connected\n");
        return;
    }
    if (g_bt_scanning) {
        printf("[bt] a scan is running; wait for it to finish before opening\n");
        return;
    }
    if (g_bt_open_busy) {
        printf("[bt] a connect attempt is already in progress\n");
        return;
    }
    if (!bt_target_from_slot(&g_bt_scan[idx], &target)) {
        return;
    }
    printf("[bt] selected [%d] \"%s\"\n", idx, target.name);
    bt_save_identity(target.bda, target.transport, target.addr_type, target.name);
    (void)bt_connect_target(&target, wh_port_now_ms(), "manual connect");
}

static void bt_conn_tune(uint64_t now)
{
#if CONFIG_BT_BLE_ENABLED
    if (s_bt_suspended) {
        return;
    }
    if (!g_bt_fast_conn_pending) {
        return;
    }
    if (!g_bt_connected) {
        g_bt_fast_conn_pending = false;
        return;
    }
    if (now < g_bt_fast_conn_at_ms) {
        return;
    }
    g_bt_fast_conn_pending = false;
    if (!g_bt_conn_bda_valid) {
        return;
    }
    {
        esp_ble_conn_update_params_t p;

        memset(&p, 0, sizeof(p));
        memcpy(p.bda, g_bt_conn_bda, 6);
        /* Keep BLE input timely: the 15-30 ms interval batched touchpad
         * reports and felt sticky/jumpy on the real BOW, so stay at the
         * original fast interval and get Wi-Fi airtime back from the slower
         * control advertising plus the Wi-Fi coexistence preference. */
        p.min_int = 6;   /* 7.5 ms */
        p.max_int = 12;  /* 15 ms */
        p.latency = 0;
        p.timeout = 400; /* 4 s */
        esp_err_t err = esp_ble_gap_update_conn_params(&p);

        printf("[bt] fast BLE connection interval requested (7.5-15 ms, ret=%d)\n",
               (int)err);
    }
#endif
}

static void bt_set_led(uint8_t mask)
{
    esp_hidh_dev_t *dev = (esp_hidh_dev_t *)g_hid_dev;
    uint8_t data[1];

    if (dev == NULL || !g_bt_connected) {
        return;
    }
    data[0] = mask;
    /* Best effort: most boot keyboards expose LED output report id 0 on map 0. */
    esp_err_t err = esp_hidh_dev_output_set(dev, 0, 0, data, 1);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "keyboard LED output_set failed: %d", (int)err);
    }
}

/* ------------------------------------------------------------------------- */
/* Wi-Fi HID session + host switching                                        */
/* ------------------------------------------------------------------------- */

typedef struct {
    wh_session sess;
    bool connected;
    bool connecting; /* a worker task is running the blocking handshake */
    uint32_t connect_seq;
    uint64_t last_ping_ms;
    uint64_t last_pong_ms;
    uint64_t last_reconnect_ms;
    uint32_t reconnects;
    uint32_t last_rtt_ms;
    bool have_rtt;
} host_conn;

/* One blocking handshake runs at a time in a worker task: connect + HMAC
 * auth + optional crypto negotiation can take seconds (3 s per poll), which
 * used to freeze the 1 ms input loop whenever the active host was asleep. */
typedef struct {
    int idx;
    uint32_t seq;
    char ip[20];
    uint16_t port;
    uint8_t psk[32];
    bool enc;
    bool manual; /* GATT host_connect: emit phase events for the App */
} host_connect_req;

static host_connect_req s_conn_req;
static host_connect_req s_conn_pending;
static bool s_conn_pending_valid;
static wh_session s_conn_sess;
static volatile bool s_conn_busy;
static volatile bool s_conn_done;
static bool s_conn_ok;
static char s_conn_err[160];
static TaskHandle_t s_conn_task;

/* One persistent Wire Protocol session per paired host: both the PC target
 * and the Android phone can stay connected at the same time; input is sent
 * only to the active host and switching is instant (no reconnect). */
static host_conn g_conns[WH_MAX_HOSTS];
static bool s_host_auth_failed[WH_MAX_HOSTS];
static char s_host_err[WH_MAX_HOSTS][80];
static uint8_t g_last_kbd[8];
static uint8_t g_last_mouse[7];
static uint32_t g_reconnects;
static uint32_t g_dropped_keys;
static uint8_t g_last_led;
static const uint8_t g_zero_mouse[7] = {0};
static bool s_ota_hold_hosts;
static char g_last_host_connect_err[192];

static const char *host_bus_str(uint8_t bus)
{
    return bus ? "usb" : "virtual";
}

static void release_active_inputs(void)
{
    int a = g_hosts.active;
    char err[128];
    uint8_t z[8];

    /* A pending text chunk must not keep typing into the old target. */
    text_abort("host");
    if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
        return;
    }
    if (!wh_kbd_is_zero(g_last_kbd)) {
        int rc;

        wh_kbd_zero(z);
        rc = wh_session_send_kbd(&g_conns[a].sess, z, err, sizeof(err));
        printf("[bt] stuck-key release: all-zero keyboard report -> host[%d] rc=%d\n", a, rc);
    }
    if (memcmp(g_last_mouse, g_zero_mouse, sizeof(g_zero_mouse)) != 0) {
        int rc = wh_session_send_mouse(&g_conns[a].sess, g_zero_mouse, err, sizeof(err));

        printf("[bt] stuck-key release: all-zero mouse report -> host[%d] rc=%d\n", a, rc);
    }
    wh_kbd_zero(g_last_kbd);
    memset(g_last_mouse, 0, sizeof(g_last_mouse));
}

static void session_close_host(int idx, bool release_keys)
{
    if (idx < 0 || idx >= WH_MAX_HOSTS) {
        return;
    }
    if (release_keys && idx == g_hosts.active) {
        release_active_inputs();
    }
    if (g_conns[idx].connected) {
        wh_session_close(&g_conns[idx].sess);
        g_conns[idx].connected = false;
    }
    /* Cancel any handshake still running for this slot: its result carries
     * the old sequence number and will be discarded (and its fd closed). */
    g_conns[idx].connecting = false;
    g_conns[idx].connect_seq++;
    wh_session_init(&g_conns[idx].sess);
    g_conns[idx].last_ping_ms = 0;
    g_conns[idx].last_pong_ms = 0;
    g_conns[idx].have_rtt = false;
    g_conns[idx].last_rtt_ms = 0;
}

/* Blocking handshake worker. Only one connect runs at a time; the main loop
 * stays free to forward HID input and answer the control link while a dead or
 * sleeping host times out (3 s per poll step in wh_session_connect). */
static void host_connect_task(void *arg)
{
    (void)arg;
    for (;;) {
        char err[160];

        if (ulTaskNotifyTake(pdTRUE, portMAX_DELAY) == 0) {
            continue;
        }
        wh_session_init(&s_conn_sess);
        err[0] = '\0';
        s_conn_ok = wh_session_connect(&s_conn_sess, s_conn_req.ip, s_conn_req.port,
                                       s_conn_req.psk, s_conn_req.enc, err, sizeof(err)) == 0;
        if (s_conn_ok) {
            /* Enable both virtual devices: BOW-style combo devices send
             * keyboard and touchpad/mouse reports over the same BLE HID link. */
            if (wh_session_send_config(&s_conn_sess, WH_CONFIG_KBD | WH_CONFIG_MOUSE,
                                       err, sizeof(err)) != 0) {
                wh_session_close(&s_conn_sess);
                s_conn_ok = false;
            }
        }
        wh_secure_zero(s_conn_req.psk, sizeof(s_conn_req.psk));
        if (!s_conn_ok) {
            snprintf(s_conn_err, sizeof(s_conn_err), "%s",
                     err[0] ? err : "connect failed");
        } else {
            s_conn_err[0] = '\0';
        }
        s_conn_done = true;
    }
}

static void host_connect_init(void)
{
    if (s_conn_task != NULL) {
        return;
    }
    if (xTaskCreate(host_connect_task, "host_conn", HOST_CONNECT_STACK, NULL,
                    HOST_CONNECT_PRIO, &s_conn_task) != pdPASS) {
        s_conn_task = NULL;
        printf("[host] failed to start connect worker; host connects disabled\n");
    }
}

static bool conn_req_wanted(const host_connect_req *r)
{
    int idx = r->idx;

    return idx >= 0 && idx < WH_MAX_HOSTS && g_conns[idx].connecting &&
           g_conns[idx].connect_seq == r->seq && !g_conns[idx].connected &&
           g_hosts.hosts[idx].used && g_hosts.hosts[idx].psk_set &&
           strcmp(g_hosts.hosts[idx].ip, r->ip) == 0 && g_hosts.hosts[idx].port == r->port;
}

/* Returns 0 when the handshake was queued or is already pending for this
 * slot, -1 when the host cannot be connected, -2 when the worker is busy with
 * an auto-reconnect and the slot of the manual request is unchanged. A manual
 * request may wait in a one-slot queue so it runs as soon as the current
 * handshake finishes. */
static int session_connect_request(int idx, bool manual)
{
    wh_host_entry *e;
    host_connect_req r;

    g_last_host_connect_err[0] = '\0';
    if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used ||
        !g_hosts.hosts[idx].psk_set) {
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err),
                 "host[%d] is missing or not paired", idx);
        printf("[host] host[%d] is missing or not paired (pair %d <64-hex-psk>)\n", idx, idx);
        return -1;
    }
    if (!wifi_is_connected()) {
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "Wi-Fi is not connected");
        printf("[host] Wi-Fi is not connected yet\n");
        return -1;
    }
    if (g_conns[idx].connected || g_conns[idx].connecting) {
        return 0;
    }
    if (s_conn_task == NULL || s_ota_hold_hosts) {
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "%s",
                 s_ota_hold_hosts ? "update window is running" : "connect worker unavailable");
        return -2;
    }
    e = &g_hosts.hosts[idx];
    memset(&r, 0, sizeof(r));
    r.idx = idx;
    r.seq = ++g_conns[idx].connect_seq;
    snprintf(r.ip, sizeof(r.ip), "%s", e->ip);
    r.port = e->port;
    memcpy(r.psk, e->psk, 32);
    r.enc = e->enc != 0;
    r.manual = manual;
    if (!s_conn_busy) {
        s_conn_req = r;
        g_conns[idx].connecting = true;
        s_conn_done = false;
        s_conn_busy = true;
        xTaskNotifyGive(s_conn_task);
        return 0;
    }
    if (!manual || s_conn_pending_valid) {
        wh_secure_zero(r.psk, sizeof(r.psk));
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "%s",
                 s_conn_pending_valid ? "another connect is queued"
                                      : "another connect is in progress");
        return -2;
    }
    s_conn_pending = r;
    s_conn_pending_valid = true;
    g_conns[idx].connecting = true;
    return 0;
}

static void ctrl_emit_host_status(int idx, const char *phase, const char *name, int rtt_ms,
                                  const char *message);

/* Applies a finished worker handshake to the host slot (or drops it when the
 * slot was closed/swapped/deleted in the meantime). Called from the main loop. */
static void host_connect_poll(uint64_t now)
{
    int idx;
    bool want;

    if (!s_conn_done) {
        return;
    }
    s_conn_done = false;
    idx = s_conn_req.idx;
    want = conn_req_wanted(&s_conn_req);

    if (s_conn_ok && want) {
        wh_host_entry *e = &g_hosts.hosts[idx];

        g_conns[idx].connecting = false;
        g_conns[idx].sess = s_conn_sess;
        wh_session_init(&s_conn_sess); /* fd now owned by the slot */
        g_conns[idx].connected = true;
        g_conns[idx].last_ping_ms = 0;
        g_conns[idx].last_pong_ms = now;
        g_conns[idx].last_reconnect_ms = 0;
        g_conns[idx].last_rtt_ms = 0;
        g_conns[idx].have_rtt = false;
        g_conns[idx].reconnects++;
        g_reconnects++;
        printf("[host] connected to [%d] %s (%s:%u), transport=%s, DEV_CONFIG keyboard=on mouse=on\n",
               idx, e->name, e->ip, (unsigned)e->port,
               g_conns[idx].sess.encrypted ? "ChaCha20-Poly1305 encrypted records" : "plaintext v1");
        if (s_conn_req.manual) {
            ctrl_emit_host_status(idx, "connected", e->name, -1, NULL);
        }
    } else {
        if (s_conn_ok) {
            wh_session_close(&s_conn_sess);
        }
        if (want) {
            g_conns[idx].connecting = false;
        }
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "%s",
                 s_conn_err[0] ? s_conn_err : "connect cancelled");
        printf("[host] connect [%d] %s:%u failed: %s\n", idx, s_conn_req.ip,
               (unsigned)s_conn_req.port, g_last_host_connect_err);
        if (!s_conn_ok && s_conn_req.manual && idx >= 0 && idx < WH_MAX_HOSTS &&
            g_hosts.hosts[idx].used) {
            const char *name = g_hosts.hosts[idx].name;

            if (strstr(g_last_host_connect_err, "authentication failed") != NULL) {
                s_host_auth_failed[idx] = true;
                snprintf(s_host_err[idx], sizeof(s_host_err[idx]),
                         "认证失败：PSK 已轮换，需重新配对");
                ctrl_emit_host_status(idx, "auth_failed", name, -1, s_host_err[idx]);
            } else {
                snprintf(s_host_err[idx], sizeof(s_host_err[idx]), "连接失败：%.60s",
                         g_last_host_connect_err);
                ctrl_emit_host_status(idx, "error", name, -1, s_host_err[idx]);
            }
        }
    }
    if (s_conn_pending_valid) {
        host_connect_req next = s_conn_pending;

        s_conn_pending_valid = false;
        memset(&s_conn_pending, 0, sizeof(s_conn_pending));
        if (conn_req_wanted(&next)) {
            s_conn_req = next;
            s_conn_done = false;
            xTaskNotifyGive(s_conn_task);
            return; /* worker stays busy with the queued request */
        }
        wh_secure_zero(next.psk, sizeof(next.psk));
        if (next.idx >= 0 && next.idx < WH_MAX_HOSTS &&
            g_conns[next.idx].connect_seq == next.seq) {
            g_conns[next.idx].connecting = false;
        }
    }
    s_conn_busy = false;
}

static int session_send_kbd_active(const uint8_t report[8])
{
    int a = g_hosts.active;
    char err[160];

    if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
        g_dropped_keys++;
        return -1;
    }
    if (wh_session_send_kbd(&g_conns[a].sess, report, err, sizeof(err)) != 0) {
        printf("[host] send KBD_REPORT to [%d] failed: %s; closing session\n", a, err);
        session_close_host(a, false);
        g_conns[a].last_reconnect_ms = 0;
        return -1;
    }
    memcpy(g_last_kbd, report, 8);
    return 0;
}

static int session_send_mouse_active(const uint8_t report[7])
{
    int a = g_hosts.active;
    char err[160];
    uint64_t t0;
    uint64_t t1;
    int rc;

    if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
        return -1;
    }
    t0 = wh_port_now_ms();
    rc = wh_session_send_mouse(&g_conns[a].sess, report, err, sizeof(err));
    t1 = wh_port_now_ms();
    if ((uint32_t)(t1 - t0) > g_diag_tx_block_max) {
        g_diag_tx_block_max = (uint32_t)(t1 - t0);
    }
    if (rc != 0) {
        printf("[host] send MOUSE_REPORT to [%d] failed: %s; closing session\n", a, err);
        session_close_host(a, false);
        g_conns[a].last_reconnect_ms = 0;
        return -1;
    }
    g_diag_tx_mouse++;
    if (g_diag_tx_last_ms != 0) {
        uint32_t gap = (uint32_t)(t1 - g_diag_tx_last_ms);

        if (gap > g_diag_tx_gap_max) {
            g_diag_tx_gap_max = gap;
        }
    }
    g_diag_tx_last_ms = t1;
    {
        int32_t dx = (int16_t)((uint16_t)report[1] | ((uint16_t)report[2] << 8));
        int32_t dy = (int16_t)((uint16_t)report[3] | ((uint16_t)report[4] << 8));
        int32_t adx = dx < 0 ? -dx : dx;
        int32_t ady = dy < 0 ? -dy : dy;
        uint32_t step = (uint32_t)(adx > ady ? adx : ady);

        if (step > g_diag_tx_step_max) {
            g_diag_tx_step_max = step;
        }
    }
    memcpy(g_last_mouse, report, 7);
    return 0;
}

static void session_tick(uint64_t now)
{
    char err[160];

    /* Always drain a finished handshake first, even during the OTA window so
     * a stale result is closed instead of lingering in the worker slot. */
    host_connect_poll(now);
    if (s_ota_hold_hosts) {
        if (wh_ota_busy() || s_gatt_ota_pending) {
            return;
        }
        s_ota_hold_hosts = false;
        printf("[ota] update window ended; host reconnects resume\n");
    }

    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        host_conn *hc = &g_conns[i];
        int rc;

        if (!hc->connected) {
            continue;
        }
        rc = wh_session_poll(&hc->sess, 0, err, sizeof(err));
        if (rc < 0) {
            printf("[host] [%d] session error: %s; closing\n", i, err);
            session_close_host(i, false);
            if (i == g_hosts.active) {
                hc->last_reconnect_ms = 0;
            }
            continue;
        }
        if (rc > 0) {
            if (hc->sess.has_led_event && i == g_hosts.active) {
                g_last_led = hc->sess.last_led;
                printf("[host] KBD_LED mask=0x%02x\n", (unsigned)hc->sess.last_led);
                bt_set_led(hc->sess.last_led);
            }
            if (hc->sess.has_pong_event) {
                hc->last_rtt_ms = hc->sess.last_pong_rtt_ms;
                hc->have_rtt = true;
                hc->last_pong_ms = now;
            }
        }
        /* A sleeping/crashed host can leave a half-open TCP connection with no
         * FIN; without this the slot stayed "connected" and input went into a
         * dead socket until TCP gave up minutes later. */
        if (hc->last_pong_ms != 0 && now - hc->last_pong_ms > HOST_PONG_TIMEOUT_MS) {
            printf("[host] [%d] no PONG for %llu ms; closing stale session\n", i,
                   (unsigned long long)(now - hc->last_pong_ms));
            session_close_host(i, false);
            if (i == g_hosts.active) {
                hc->last_reconnect_ms = 0;
            }
            continue;
        }
        if (now - hc->last_ping_ms >= KEEPALIVE_MS) {
            if (wh_session_send_ping(&hc->sess, now, err, sizeof(err)) != 0) {
                printf("[host] [%d] keepalive PING failed: %s\n", i, err);
                session_close_host(i, false);
                if (i == g_hosts.active) {
                    hc->last_reconnect_ms = 0;
                }
            } else {
                hc->last_ping_ms = now;
            }
        }
    }

    /* Auto-connect only the active host; other sessions stay connected once
     * opened. The handshake runs in the connect worker so an offline host
     * never blocks the input loop. */
    {
        int a = g_hosts.active;

        if (a >= 0 && a < WH_MAX_HOSTS && g_hosts.hosts[a].used &&
            g_hosts.hosts[a].psk_set && !g_conns[a].connected &&
            !g_conns[a].connecting && wifi_is_connected()) {
            if (now - g_conns[a].last_reconnect_ms >= RECONNECT_MS) {
                g_conns[a].last_reconnect_ms = now;
                (void)session_connect_request(a, false);
            }
        }
    }
}

/* Control-event emit is defined with the GATT control section below. */
static void ctrl_emit_event(const char *name, cJSON *data);

/* ------------------------------------------------------------------------- */
/* BLE keyboard link supervision (single state machine in wh_link.c)         */
/* ------------------------------------------------------------------------- */

static void bt_link_on_open(uint64_t now, uint32_t seq)
{
    uint8_t link_bda[6];
    uint8_t id_bda[6];
    uint8_t type;
    bool bonded;
    bool automatic = g_bt_link.open_auto;
    wh_link_target_t t;

    memcpy(link_bda, g_bt_conn_bda_valid ? g_bt_conn_bda : g_bt_saved_bda, 6);
    type = g_bt_saved_at;
    bonded = bt_bond_identity(link_bda, id_bda, &type);
    memset(&t, 0, sizeof(t));
    memcpy(t.bda, id_bda, 6);
    t.addr_type = bt_connectable_addr_type(type);
    t.transport = g_bt_saved_tr;
    t.valid = true;
    snprintf(t.name, sizeof(t.name), "%s",
             g_bt_conn_name[0] ? g_bt_conn_name
                               : (g_bt_saved_name[0] ? g_bt_saved_name : "BLE Keyboard"));

    if (!wh_link_on_connect_result(&g_bt_link, now, seq, true)) {
        if (!g_bt_connected) {
            printf("[bt] open result for stale ticket %u ignored\n", (unsigned)seq);
            return;
        }
        /* The 45 s policy timeout fired but the stack did complete the link a
         * moment later. The HID link is real: adopt it instead of scanning. */
        printf("[bt] stale ticket %u but the HID link is up; adopting the connection\n",
               (unsigned)seq);
        wh_link_mark_connected(&g_bt_link, now, NULL);
    }
    wh_link_set_target(&g_bt_link, &t);
    bt_save_identity(t.bda, t.transport, t.addr_type, t.name);
    save_bt_auto(true);
    printf("[bt] link identity stored: %02x:%02x:%02x:%02x:%02x:%02x type=%u transport=%u "
           "bond=%s auto=on\n",
           t.bda[0], t.bda[1], t.bda[2], t.bda[3], t.bda[4], t.bda[5],
           (unsigned)t.addr_type, (unsigned)t.transport, bonded ? "yes" : "no");
    if (automatic) {
        if (g_bt_link.last_disconnect_reason != 0) {
            printf("[bt] auto-recovery complete in %llu ms (%u attempt(s), %u scan window(s), "
                   "reason was 0x%02x %s)\n",
                   (unsigned long long)g_bt_link.last_recovery_ms,
                   (unsigned)g_bt_link.last_recovery_attempts,
                   (unsigned)g_bt_link.scan_windows,
                   (unsigned)g_bt_link.last_disconnect_reason,
                   bt_disconnect_reason_str(g_bt_link.last_disconnect_reason));
        } else {
            printf("[bt] auto-recovery complete in %llu ms (%u attempt(s), %u scan window(s), "
                   "arm/drop recovery)\n",
                   (unsigned long long)g_bt_link.last_recovery_ms,
                   (unsigned)g_bt_link.last_recovery_attempts,
                   (unsigned)g_bt_link.scan_windows);
        }
    }
}

static void bt_link_on_close(uint64_t now)
{
    uint8_t reason = g_bt_close_reason;

    wh_link_mark_disconnected(&g_bt_link, now, reason);
    printf("[bt] link drop handled: reason=0x%02x (%s) -> state=%s, auto=%s, next scan in "
           "%u ms\n",
           (unsigned)reason, bt_disconnect_reason_str(reason),
           wh_link_state_str(g_bt_link.state), wh_link_auto_enabled(&g_bt_link) ? "on" : "off",
           (g_bt_link.state == WH_LINK_WAITING && g_bt_link.next_scan_ms > now)
               ? (unsigned)(g_bt_link.next_scan_ms - now)
               : 0u);
}

static void bt_link_on_recovery_scan(uint64_t now)
{
    uint32_t seq = 0;

    printf("[bt] recovery scan result: %d device(s), identity match=%s\n",
           (int)g_bt_scan_total, g_bt_scan_match ? "yes" : "no");
    if (!wh_link_on_scan_result(&g_bt_link, now, g_bt_scan_match, &seq) || seq == 0) {
        printf("[bt] recovery: no usable identity in this window; waiting (state=%s, "
               "backoff=%u ms)\n",
               wh_link_state_str(g_bt_link.state), (unsigned)g_bt_link.backoff_ms);
        return;
    }
    printf("[bt] recovery: matching identity found -> connect attempt %u\n",
           (unsigned)g_bt_link.attempts);
    if (!bt_open_async(g_bt_link.target.bda, g_bt_link.target.transport,
                       g_bt_link.target.addr_type, seq)) {
        (void)wh_link_on_connect_result(&g_bt_link, now, seq, false);
        return;
    }
    wh_link_on_connect_begin(&g_bt_link, now, seq, true);
}

/* Main-loop driver for the BLE keyboard link. */
static void bt_link_poll(uint64_t now)
{
    wh_link_action_t act;

    if (s_bt_suspended) {
        return;
    }

    if (g_bt_kbd_release_pending) {
        /* The keyboard vanished while a key/button may still be down: send the
         * all-zero reports to the active target before anything else. */
        g_bt_kbd_release_pending = false;
        release_active_inputs();
    }
    if (g_bt_close_pending) {
        g_bt_close_pending = false;
        bt_link_on_close(now);
    }
    if (g_bt_open_result_pending) {
        uint32_t seq;
        bool ok;
        uint64_t took;

        g_bt_open_result_pending = false;
        seq = g_bt_open_result_seq;
        ok = g_bt_open_ok;
        took = g_bt_open_duration_ms;
        if (ok) {
            bt_link_on_open(now, seq);
        } else if (wh_link_on_connect_result(&g_bt_link, now, seq, false)) {
            printf("[bt] connect attempt %u failed after %llu ms; retry in %u ms "
                   "(state=%s)\n",
                   (unsigned)seq, (unsigned long long)took, (unsigned)g_bt_link.backoff_ms,
                   wh_link_state_str(g_bt_link.state));
        } else {
            printf("[bt] connect attempt %u failed after %llu ms (stale, ignored)\n",
                   (unsigned)seq, (unsigned long long)took);
        }
    }
    if (g_bt_scan_done_pending && !g_bt_scanning) {
        int kind = g_bt_scan_kind;

        g_bt_scan_done_pending = false;
        if (kind == BT_SCAN_RECOVER) {
            if (g_bt_user_scan_queued) {
                /* The control app asked for a scan while the recovery window was
                 * running. Let the user's scan win this cycle: consume the
                 * recovery result (counted as a miss) and start the 5 s scan. */
                g_bt_user_scan_queued = false;
                (void)wh_link_on_scan_result(&g_bt_link, now, false, NULL);
                s_kbd_scan_pending = bt_start_scan(5, BT_SCAN_USER);
                if (!s_kbd_scan_pending) {
                    ctrl_emit_event("kbd_scan_done", NULL);
                } else {
                    printf("[bt] queued user kbd_scan started after the recovery window\n");
                }
            } else {
                bt_link_on_recovery_scan(now);
            }
        }
    }

    /* While the user is driving the keyboard screen (scan / connect), pause the
     * background scan action but keep advancing the CONNECTING timeout. */
    if (now < g_bt_user_quiet_until && g_bt_link.state != WH_LINK_CONNECTING) {
        act = WH_LINK_ACT_NONE;
    } else {
        act = wh_link_tick(&g_bt_link, now);
    }
    if (act == WH_LINK_ACT_SCAN) {
        if (g_bt_connected || g_bt_scanning || g_bt_open_busy) {
            /* The radio is busy (phone-initiated scan or a stalled open):
             * skip this window instead of stacking work on top of it. */
            (void)wh_link_on_scan_result(&g_bt_link, now, false, NULL);
            return;
        }
        if (!bt_start_scan(WH_LINK_SCAN_SECONDS, BT_SCAN_RECOVER)) {
            (void)wh_link_on_scan_result(&g_bt_link, now, false, NULL);
            return;
        }
        wh_link_on_scan_begin(&g_bt_link, now);
        printf("[bt] recovery scan #%u (%u s window, backoff=%u ms, %llu ms of scan "
               "radio so far)\n",
               (unsigned)g_bt_link.scan_windows, (unsigned)WH_LINK_SCAN_SECONDS,
               (unsigned)g_bt_link.backoff_ms, (unsigned long long)g_bt_link.scan_radio_ms);
    }
}

/* ------------------------------------------------------------------------- */
/* Target -> ESP host-switch intent (UDP 37653, HMAC'd with the host PSK)    */
/* ------------------------------------------------------------------------- */

static void edge_switch_init(void)
{
    struct sockaddr_in addr;
    int fd;
    int one = 1;

    if (g_switch_fd >= 0) {
        return;
    }
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        printf("[edge] switch intent socket() failed: %s\n", strerror(errno));
        return;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(WH_SWITCH_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        printf("[edge] switch intent bind UDP %u failed: %s\n", WH_SWITCH_PORT, strerror(errno));
        close(fd);
        return;
    }
    (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    g_switch_fd = fd;
    printf("[edge] PC->ESP host-switch intents listening on UDP %u (HMAC-SHA256)\n",
           WH_SWITCH_PORT);
}

/* Number of online hosts that make up the cursor zones. */
static unsigned edge_zone_count(void)
{
    unsigned n = 0;

    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        if (g_hosts.hosts[i].used && g_hosts.hosts[i].psk_set && g_conns[i].connected) {
            n++;
        }
    }
    return n;
}

/* Rank of host `idx` among the online hosts (its zone number). */
static unsigned edge_zone_of(int idx)
{
    unsigned rank = 0;

    for (int i = 0; i < idx && i < WH_MAX_HOSTS; i++) {
        if (g_hosts.hosts[i].used && g_hosts.hosts[i].psk_set && g_conns[i].connected) {
            rank++;
        }
    }
    return rank;
}

static int edge_host_by_zone(unsigned zone)
{
    unsigned rank = 0;

    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        if (g_hosts.hosts[i].used && g_hosts.hosts[i].psk_set && g_conns[i].connected) {
            if (rank == zone) {
                return i;
            }
            rank++;
        }
    }
    return -1;
}

static void edge_switch_host(int from, int8_t delta, uint64_t now)
{
    int target = -1;
    char src[20];

    for (int i = from + delta; i >= 0 && i < WH_MAX_HOSTS; i += delta) {
        if (g_hosts.hosts[i].used && g_hosts.hosts[i].psk_set && g_conns[i].connected) {
            target = i;
            break;
        }
    }
    if (target < 0) {
        printf("[edge] no online host %s of [%d]; staying on [%d]\n",
               delta > 0 ? "after" : "before", from, from);
        return;
    }
    snprintf(src, sizeof(src), "%s", g_hosts.hosts[from].ip);
    /* Release any held key/button on the old target before moving input. */
    release_active_inputs();
    if (wh_hosts_use(&g_hosts, target) != 0) {
        printf("[edge] switch to [%d] rejected by host table\n", target);
        return;
    }
    mark_hosts_dirty(now);
    g_switch_accepted++;
    printf("[edge] PC target %s requested %s -> active host [%d] %s at uptime=%llu ms\n",
           src, delta > 0 ? "next" : "previous", target, g_hosts.hosts[target].name,
           (unsigned long long)now);
}

/* v2 cursor sample: switch only after the cursor parks within the band of an
 * adjacent zone seam for WH_SWITCH_ZONE_DWELL_MS. A plain crossing never
 * qualifies. */
static void edge_zone_switch(int from, uint8_t pos, uint64_t now)
{
    unsigned n = edge_zone_count();
    unsigned azone = edge_zone_of(from);
    int zone;
    int target;
    char src[20];

    g_zone_samples++;
    if (n < 2) {
        g_zone_candidate = -1;
        return;
    }
    zone = wh_switch_seam_zone(pos, azone, n);
    if (zone < 0) {
        g_zone_candidate = -1;
        return;
    }
    if (g_zone_candidate != zone) {
        g_zone_candidate = zone;
        g_zone_since_ms = now;
        return;
    }
    if (now - g_zone_since_ms < WH_SWITCH_ZONE_DWELL_MS) {
        return;
    }
    if (g_zone_last_switch_ms != 0 &&
        now - g_zone_last_switch_ms < WH_SWITCH_ZONE_COOLDOWN_MS) {
        return;
    }
    target = edge_host_by_zone((unsigned)zone);
    if (target < 0) {
        g_zone_candidate = -1;
        return;
    }
    snprintf(src, sizeof(src), "%s", g_hosts.hosts[from].ip);
    release_active_inputs();
    if (wh_hosts_use(&g_hosts, target) != 0) {
        printf("[zone] switch to [%d] rejected by host table\n", target);
        g_zone_candidate = -1;
        return;
    }
    mark_hosts_dirty(now);
    g_zone_candidate = -1;
    g_zone_last_switch_ms = now;
    g_switch_accepted++;
    g_zone_accepted++;
    printf("[zone] PC target %s parked at seam %d/%u -> active host [%d] %s at uptime=%llu ms\n",
           src, zone + 1, n, target, g_hosts.hosts[target].name,
           (unsigned long long)now);
}

/* Identifies the sending host by source IP + HMAC. Several paired slots may
 * share one IP (two ports on one PC, or a test target); the PSK decides. */
static int edge_switch_match(uint32_t addr_be, const uint8_t *buf, size_t len,
                             uint64_t *ts, int8_t *delta, uint8_t *pos, int *is_pos)
{
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        const wh_host_entry *e = &g_hosts.hosts[i];
        struct in_addr in;
        uint64_t t = 0;
        uint8_t p = 0;
        int8_t d = 0;

        if (!e->used || !e->psk_set || e->ip[0] == '\0') {
            continue;
        }
        if (inet_pton(AF_INET, e->ip, &in) != 1 || in.s_addr != addr_be) {
            continue;
        }
        if (wh_switch_verify_pos(buf, len, e->psk, &t, &p) == 0) {
            *ts = t;
            *pos = p;
            *is_pos = 1;
            return i;
        }
        if (wh_switch_verify(buf, len, e->psk, &t, &d) == 0) {
            *ts = t;
            *delta = d;
            *is_pos = 0;
            return i;
        }
    }
    return -1;
}

static void edge_switch_poll(uint64_t now)
{
    uint8_t buf[WH_SWITCH_DGRAM_LEN];
    struct sockaddr_in from;

    if (g_switch_fd < 0) {
        return;
    }
    for (;;) {
        struct pollfd pfd;
        socklen_t fl = sizeof(from);
        ssize_t n;

        pfd.fd = g_switch_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) <= 0) {
            return;
        }
        memset(&from, 0, sizeof(from));
        n = recvfrom(g_switch_fd, buf, sizeof(buf), MSG_DONTWAIT,
                     (struct sockaddr *)&from, &fl);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return;
            }
            return;
        }
        if (n != (ssize_t)WH_SWITCH_DGRAM_LEN) {
            g_switch_rejected++;
            continue;
        }
        {
            uint64_t ts = 0;
            int8_t delta = 0;
            uint8_t pos = 0;
            int is_pos = 0;
            int idx;
            char ip[20];

            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            idx = edge_switch_match(from.sin_addr.s_addr, buf, (size_t)n, &ts, &delta,
                                    &pos, &is_pos);
            if (idx < 0) {
                g_switch_rejected++;
                printf("[edge] rejected intent from %s (authentication failed)\n", ip);
                continue;
            }
            /* Only the currently active, connected target may move input.
             * Position samples from other hosts are routine (the old target
             * keeps sampling for a moment after a switch), so ignore those
             * silently instead of inflating the rejection counter. */
            if (idx != g_hosts.active || !g_conns[idx].connected) {
                if (!is_pos) {
                    g_switch_rejected++;
                }
                continue;
            }
            if (ts <= g_switch_last_ts[idx]) {
                g_switch_rejected++;
                printf("[edge] rejected replayed intent from %s\n", ip);
                continue;
            }
            if (is_pos) {
                g_switch_last_ts[idx] = ts;
                edge_zone_switch(idx, pos, now);
            } else {
                if (g_switch_last_rx_ms != 0 &&
                    now - g_switch_last_rx_ms < WH_SWITCH_RATE_MS) {
                    g_switch_rejected++;
                    continue;
                }
                g_switch_last_ts[idx] = ts;
                g_switch_last_rx_ms = now;
                edge_switch_host(idx, delta, now);
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* UDP discovery                                                             */
/* ------------------------------------------------------------------------- */

static int discovery_scan(int timeout_ms, const char *target_override)
{
    int fd;
    int one = 1;
    struct sockaddr_in to;
    const char *probe = WH_DISC_PROBE "\n";
    int sent = 0;
    int new_hosts = 0;
    uint64_t deadline;

    if (!wifi_is_connected()) {
        printf("[scan] Wi-Fi is not connected; configure with: wifi <ssid> <pass>\n");
        return 0;
    }
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        printf("[scan] socket() failed: %s\n", strerror(errno));
        return 0;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(WH_DISC_PORT);
    if (target_override != NULL && target_override[0] != '\0') {
        if (inet_pton(AF_INET, target_override, &to.sin_addr) != 1) {
            printf("[scan] invalid target IP %s\n", target_override);
            close(fd);
            return 0;
        }
        (void)sendto(fd, probe, strlen(probe), 0, (struct sockaddr *)&to, sizeof(to));
        sent++;
        printf("[scan] probe -> %s:%u\n", target_override, (unsigned)WH_DISC_PORT);
    } else {
        esp_netif_ip_info_t info;

        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        (void)sendto(fd, probe, strlen(probe), 0, (struct sockaddr *)&to, sizeof(to));
        sent++;
        printf("[scan] probe -> 255.255.255.255:%u\n", (unsigned)WH_DISC_PORT);
        if (esp_netif_get_ip_info(g_netif, &info) == ESP_OK && info.ip.addr != 0) {
            uint32_t ip = ntohl(info.ip.addr);
            uint32_t mask = ntohl(info.netmask.addr);

            to.sin_addr.s_addr = htonl(ip | ~mask);
            (void)sendto(fd, probe, strlen(probe), 0, (struct sockaddr *)&to, sizeof(to));
            sent++;
            printf("[scan] probe -> directed broadcast\n");
        }
    }
    deadline = wh_port_now_ms() + (uint64_t)(timeout_ms > 0 ? timeout_ms : 1800);
    for (;;) {
        struct pollfd pfd = {fd, POLLIN, 0};
        int64_t remain = (int64_t)deadline - (int64_t)wh_port_now_ms();
        uint8_t buf[256];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t n;

        if (remain <= 0) {
            break;
        }
        if (poll(&pfd, 1, (int)remain) <= 0) {
            break;
        }
        fromlen = sizeof(from);
        n = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fromlen);
        if (n <= 0) {
            continue;
        }
        buf[n] = '\0';
        {
            char ip[INET_ADDRSTRLEN];
            wh_disc_host d;
            int idx;
            bool is_new;

            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            if (wh_disc_parse_reply((const char *)buf, (size_t)n, ip, &d) != 0) {
                printf("[scan] ignoring malformed reply from %s\n", ip);
                continue;
            }
            is_new = wh_hosts_find(&g_hosts, d.ip, d.port) < 0;
            idx = wh_hosts_upsert(&g_hosts, &d);
            if (idx < 0) {
                printf("[scan] host table full; ignoring %s\n", d.ip);
                continue;
            }
            printf("[scan] %s host[%d] %s:%u name=%s bus=%s enc=%u\n",
                   is_new ? "NEW" : "upd", idx, d.ip, (unsigned)d.port, d.name,
                   host_bus_str(d.bus), (unsigned)d.enc);
            if (is_new) {
                new_hosts++;
            }
        }
    }
    close(fd);
    save_hosts();
    printf("[scan] done: %d new host(s) in %d probe(s)\n", new_hosts, sent);
    return new_hosts;
}

/* ------------------------------------------------------------------------- */
/* BLE GATT control terminal (Phase 8, docs/control-gatt.md)                 */
/* ------------------------------------------------------------------------- */

#define WH_CTRL_LINE_MAX 2048
#define WH_CTRL_CMD_DEPTH 8
#define WH_CTRL_DISC_DEPTH 12
#define WH_CTRL_STATE_MAX 2048
#define WH_CTRL_TICK_MS 100

typedef enum {
    CTRL_WIFI_UNPROVISIONED = 0,
    CTRL_WIFI_CONNECTED,
    CTRL_WIFI_CONNECTING,
    CTRL_WIFI_OBTAINING_IP,
    CTRL_WIFI_FAILED,
} ctrl_wifi_phase_t;

typedef enum {
    CTRL_KBD_DISCONNECTED = 0,
    CTRL_KBD_CONNECTING,
    CTRL_KBD_CONNECTED,
    CTRL_KBD_FAILED,
} ctrl_kbd_phase_t;

typedef enum {
    CTRL_CMD_GET_STATE = 1,
    CTRL_CMD_WIFI_CONNECT,
    CTRL_CMD_WIFI_FORGET,
    CTRL_CMD_KBD_SCAN,
    CTRL_CMD_KBD_CONNECT,
    CTRL_CMD_KBD_DISCONNECT,
    CTRL_CMD_KBD_FORGET,
    CTRL_CMD_HOST_PAIR,
    CTRL_CMD_HOST_CONNECT,
    CTRL_CMD_HOST_DISCONNECT,
    CTRL_CMD_HOST_DELETE,
    CTRL_CMD_HOST_SWAP,
    CTRL_CMD_USE,
    CTRL_CMD_DEVICE_REBOOT,
    CTRL_CMD_FACTORY_RESET,
    CTRL_CMD_OTA_CHECK,
    CTRL_CMD_OTA_START,
    CTRL_CMD_OTA_CANCEL,
    CTRL_CMD_OTA_STATUS,
} ctrl_cmd_kind_t;

typedef struct {
    int32_t id;
    uint8_t kind;
    int16_t index;
    int16_t to; /* host_swap destination */
    uint16_t port;
    uint8_t bus;
    uint8_t enc;
    char a[64]; /* ssid | host | keyboard address */
    char b[72]; /* password | psk */
    char c[48]; /* name */
    char d[WH_OTA_URL_LEN]; /* OTA manifest URL */
} ctrl_cmd_msg_t;

/* Text chunks travel through their own small queue: adding 128 bytes to the
 * 8-slot command queue would cost 1 KB of heap for a feature that only needs
 * one chunk in flight (docs/control-text-input.md). */
typedef struct {
    uint16_t interval_ms;
    uint16_t len;      /* UTF-8 bytes */
    uint16_t codepoints;
    char text[WH_TEXT_MAX_BYTES];
} ctrl_text_msg_t;

static QueueHandle_t s_ctrl_cmd_q;
static QueueHandle_t s_ctrl_disc_q;
static char s_ctrl_state_last[WH_CTRL_STATE_MAX];
static uint64_t s_ctrl_last_tick_ms;
static uint64_t s_wifi_op_started_ms;
static bool s_wifi_connecting;
static ctrl_wifi_phase_t s_wifi_phase = CTRL_WIFI_UNPROVISIONED;
static char s_wifi_err_code[24];
static char s_wifi_err_msg[96];
static ctrl_kbd_phase_t s_kbd_phase = CTRL_KBD_DISCONNECTED;
static char s_kbd_err_code[16];
static char s_kbd_err_msg[96];
static char s_kbd_req_name[64];
static char s_kbd_req_addr[20];
static int8_t s_kbd_req_rssi;
static uint64_t s_kbd_op_started_ms;
static bool s_kbd_recovering_announced;
static uint32_t s_free_flash_bytes;

/* ---- JSON output helpers (thread-safe: wh_gatts_send_frame only queues) ---- */

static void ctrl_json_send(cJSON *root)
{
    char *text = cJSON_PrintUnformatted(root);

    cJSON_Delete(root);
    if (text == NULL) {
        return;
    }
    (void)wh_gatts_send_frame(text);
    cJSON_free(text);
}

static void ctrl_reply_ok(int32_t id, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();

    cJSON_AddNumberToObject(o, "id", (double)id);
    cJSON_AddStringToObject(o, "event", "result");
    cJSON_AddBoolToObject(o, "ok", true);
    if (data != NULL) {
        cJSON_AddItemToObject(o, "data", data);
    }
    ctrl_json_send(o);
}

static void ctrl_reply_err(int32_t id, const char *error, const char *message)
{
    cJSON *o = cJSON_CreateObject();

    cJSON_AddNumberToObject(o, "id", (double)id);
    cJSON_AddStringToObject(o, "event", "result");
    cJSON_AddBoolToObject(o, "ok", false);
    cJSON_AddStringToObject(o, "error", error != NULL ? error : "error");
    if (message != NULL) {
        cJSON_AddStringToObject(o, "message", message);
    }
    ctrl_json_send(o);
}

static void ctrl_emit_event(const char *event, cJSON *data)
{
    cJSON *o = cJSON_CreateObject();

    cJSON_AddStringToObject(o, "event", event);
    cJSON_AddItemToObject(o, "data", data != NULL ? data : cJSON_CreateObject());
    ctrl_json_send(o);
}

/* ---- Control-terminal text pipeline (docs/control-text-input.md) ---- */

static void text_emit_status(const char *phase, uint16_t sent, uint16_t total, const char *reason)
{
    cJSON *d = cJSON_CreateObject();

    cJSON_AddStringToObject(d, "phase", phase);
    cJSON_AddNumberToObject(d, "sent", (double)sent);
    cJSON_AddNumberToObject(d, "total", (double)total);
    cJSON_AddNumberToObject(d, "remaining", (double)(total > sent ? total - sent : 0));
    if (reason != NULL) {
        cJSON_AddStringToObject(d, "reason", reason);
    }
    ctrl_emit_event("text_status", d);
}

static void text_clear_all(void)
{
    if (s_text_q != NULL) {
        (void)xQueueReset(s_text_q);
    }
    s_text_stop_req = false;
    s_text_running = false;
    wh_text_reset(&g_text);
}

static void text_abort(const char *reason)
{
    bool active = wh_text_active(&g_text);
    bool queued = s_text_q != NULL && uxQueueMessagesWaiting(s_text_q) > 0;
    uint16_t sent = wh_text_sent(&g_text);
    uint16_t total = wh_text_total(&g_text);

    text_clear_all();
    if (active || queued) {
        text_emit_status("aborted", sent, total, reason);
    }
}

static void text_fail(const char *reason)
{
    uint16_t sent = wh_text_sent(&g_text);
    uint16_t total = wh_text_total(&g_text);

    text_clear_all();
    text_emit_status("error", sent, total, reason);
}

static void text_poll(uint64_t now)
{
    if (s_text_stop_req) {
        if (s_text_running || wh_text_active(&g_text) ||
            (s_text_q != NULL && uxQueueMessagesWaiting(s_text_q) > 0)) {
            text_abort("user");
            release_active_inputs();
        } else {
            s_text_stop_req = false;
        }
    }
    /* The App cannot receive progress once the control link is gone; stop
     * typing rather than injecting a stale chunk. */
    if (s_text_running && !wh_gatts_connected()) {
        text_abort("link");
        release_active_inputs();
    }
    if (!wh_text_active(&g_text)) {
        ctrl_text_msg_t msg;

        s_text_running = false;
        if (s_text_q != NULL && xQueueReceive(s_text_q, &msg, 0) == pdTRUE) {
            int a = g_hosts.active;

            if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
                text_emit_status("error", 0, msg.codepoints, "no_host");
            } else if (wh_text_start(&g_text, msg.text, msg.len, msg.interval_ms, now) !=
                       WH_TEXT_OK) {
                text_emit_status("error", 0, msg.codepoints, "bad_text");
            } else {
                s_text_running = true;
                text_emit_status("typing", 0, msg.codepoints, NULL);
            }
        }
    }
    if (!wh_text_active(&g_text)) {
        return;
    }

    {
        wh_text_key_t key;
        uint8_t report[8] = {0};
        wh_text_evt_t ev = wh_text_tick(&g_text, now, &key);

        switch (ev) {
        case WH_TEXT_EVT_PRESS:
            if (key.unicode) {
                /* BMP code point: marker 0x02 in the reserved byte, UTF-16LE
                 * code unit in bytes 2..3. The PC target injects it as Unicode;
                 * old targets only see this when the user sends non-ASCII. */
                report[1] = 0x02;
                report[2] = (uint8_t)(key.codepoint & 0xFFu);
                report[3] = (uint8_t)((key.codepoint >> 8) & 0xFFu);
            } else {
                report[0] = key.modifier;
                report[2] = key.usage;
            }
            if (session_send_kbd_active(report) != 0) {
                text_fail("send_failed");
            }
            break;
        case WH_TEXT_EVT_RELEASE:
            if (g_text.cur_cp >= 0x80u) {
                report[1] = 0x02; /* Unicode release: no code unit, releases previous */
            }
            if (session_send_kbd_active(report) != 0) {
                text_fail("send_failed");
            }
            break;
        case WH_TEXT_EVT_DONE: {
            uint16_t sent = wh_text_sent(&g_text);
            uint16_t total = wh_text_total(&g_text);

            s_text_running = false;
            text_emit_status("done", sent, total, NULL);
            printf("[ctrl] text_input done: %u char(s)\n", (unsigned)total);
            break;
        }
        default:
            break;
        }
    }
}

/* ---- OTA: status JSON, control events, boot health check ---- */

static bool s_gatts_ready;
static bool s_ctrl_ready;
static char s_ota_url[WH_OTA_URL_LEN];

static cJSON *ota_status_json_ex(const wh_ota_status_t *st, bool with_progress)
{
    cJSON *o = cJSON_CreateObject();

    cJSON_AddStringToObject(o, "state", wh_ota_state_str(st->state));
    cJSON_AddStringToObject(o, "current", st->current_version);
    cJSON_AddStringToObject(o, "version", st->target_version);
    cJSON_AddStringToObject(o, "previous", st->previous_version);
    cJSON_AddStringToObject(o, "channel", st->channel);
    cJSON_AddStringToObject(o, "notes", st->notes);
    if (st->error_code[0]) {
        cJSON_AddStringToObject(o, "error", st->error_code);
    } else {
        cJSON_AddNullToObject(o, "error");
    }
    if (st->error_message[0]) {
        cJSON_AddStringToObject(o, "message", st->error_message);
    } else {
        cJSON_AddNullToObject(o, "message");
    }
    if (with_progress) {
        /* Volatile fields belong in ota_status events only: putting them in the
         * structural snapshot would emit a full `state` frame every 100 ms
         * while the download progresses. */
        cJSON_AddNumberToObject(o, "bytes", (double)st->done_bytes);
        cJSON_AddNumberToObject(o, "total", (double)st->total_bytes);
        cJSON_AddNumberToObject(o, "percent", st->percent);
        cJSON_AddNumberToObject(o, "attempt", st->attempt);
        cJSON_AddBoolToObject(o, "pending_verify", st->pending_verify);
        cJSON_AddBoolToObject(o, "busy", st->busy);
    }
    cJSON_AddBoolToObject(o, "available", st->available);
    cJSON_AddBoolToObject(o, "rollback", st->rollback);
    cJSON_AddBoolToObject(o, "capable", st->capable);
    cJSON_AddStringToObject(o, "partition", st->running_partition);
    cJSON_AddNumberToObject(o, "slot_size", (double)st->partition_size);
    return o;
}

static cJSON *ota_status_json(const wh_ota_status_t *st)
{
    return ota_status_json_ex(st, true);
}

static void ota_event_cb(const wh_ota_status_t *st)
{
    ctrl_emit_event("ota_status", ota_status_json(st));
}

static const char *reset_reason_str(esp_reset_reason_t r)
{
    switch (r) {
    case ESP_RST_POWERON:
        return "power-on";
    case ESP_RST_SW:
        return "software";
    case ESP_RST_PANIC:
        return "panic";
    case ESP_RST_INT_WDT:
        return "interrupt-watchdog";
    case ESP_RST_TASK_WDT:
        return "task-watchdog";
    case ESP_RST_WDT:
        return "watchdog";
    case ESP_RST_DEEPSLEEP:
        return "deep-sleep";
    case ESP_RST_BROWNOUT:
        return "brownout";
    case ESP_RST_SDIO:
        return "sdio";
    default:
        return "unknown";
    }
}

static bool ota_health_check(char *reason, size_t reason_cap)
{
    nvs_handle_t nvs;
    esp_err_t err;
    size_t blob_len = 0;

    /* NVS must open and the host-table key must be readable (NOT_FOUND is a
     * perfectly healthy empty table). */
    err = nvs_open(NVS_NS, NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        snprintf(reason, reason_cap, "NVS 不可读 (%s)", esp_err_to_name(err));
        return false;
    }
    err = nvs_get_blob(nvs, "hosts", NULL, &blob_len);
    nvs_close(nvs);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        snprintf(reason, reason_cap, "NVS 主机表损坏 (%s)", esp_err_to_name(err));
        return false;
    }
    if (!g_wifi_started) {
        snprintf(reason, reason_cap, "Wi-Fi 子系统未启动");
        return false;
    }
    if (!g_bt_ready) {
        snprintf(reason, reason_cap, "BLE 子系统未启动");
        return false;
    }
    if (!s_gatts_ready) {
        snprintf(reason, reason_cap, "BLE 控制服务未注册");
        return false;
    }
    if (!s_ctrl_ready) {
        snprintf(reason, reason_cap, "控制任务未启动");
        return false;
    }
    if (esp_get_free_heap_size() < 20000) {
        snprintf(reason, reason_cap, "剩余堆不足 (%u B)",
                 (unsigned)esp_get_free_heap_size());
        return false;
    }
    if (esp_get_minimum_free_heap_size() < 10000) {
        snprintf(reason, reason_cap, "历史最小堆过低 (%u B)",
                 (unsigned)esp_get_minimum_free_heap_size());
        return false;
    }
    if (heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) < 6000) {
        snprintf(reason, reason_cap, "最大连续堆块不足 (%u B)",
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        return false;
    }
    if (uxTaskGetStackHighWaterMark(NULL) < 512) {
        snprintf(reason, reason_cap, "健康检查任务栈余量不足 (%u B)",
                 (unsigned)uxTaskGetStackHighWaterMark(NULL));
        return false;
    }
    return true;
}

static void ota_hold_host_sessions(void)
{
    /* OTA TLS needs a large, contiguous heap block. Host sessions are plain
     * TCP (no TLS) but reconnect churn fragments the heap, so close them for
     * the update window and keep pairing/NVS intact. */
    s_ota_hold_hosts = true;
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        session_close_host(i, true);
    }
    printf("[ota] host sessions paused for the update window (pairings kept)\n");
}

/* Wired/serial recovery path only: give mbedTLS a large contiguous heap block
 * by releasing Bluedroid + the BLE controller. The next boot re-initialises
 * BLE normally; a failed OTA leaves BLE off until the operator reboots. The
 * GATT-triggered path deliberately keeps BLE alive for live progress. */
static void bt_suspend_for_ota(void)
{
    if (s_bt_suspended || !g_bt_ready) {
        return;
    }
    printf("[ota] releasing BLE for the wired update window (free=%u largest=%u)\n",
           (unsigned)esp_get_free_heap_size(),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    wh_link_disarm(&g_bt_link);
    if (g_hid_dev != NULL) {
        (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
    }
    esp_bluedroid_disable();
    esp_bluedroid_deinit();
    esp_bt_controller_disable();
    esp_bt_controller_deinit();
    esp_bt_controller_mem_release(ESP_BT_MODE_BLE);
    g_bt_ready = false;
    g_bt_connected = false;
    s_gatts_ready = false;
    s_ctrl_ready = false;
    s_bt_suspended = true;
    printf("[ota] BLE released: free=%u largest=%u\n",
           (unsigned)esp_get_free_heap_size(),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
}

static void ota_release_inputs(void)
{
    /* Called from the OTA task: never touch host sessions here. The main loop
     * releases held keys synchronously before wh_ota_start(), where it is the
     * only writer of g_last_kbd/g_last_mouse. */
    printf("[ota] update window starting (held input was released by the main loop)\n");
}

static void ota_save_url(const char *url)
{
    nvs_handle_t nvs;

    snprintf(s_ota_url, sizeof(s_ota_url), "%s", url);
    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        (void)nvs_set_str(nvs, "ota_url", s_ota_url);
        (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

static void ota_load_url(void)
{
    nvs_handle_t nvs;
    size_t len = sizeof(s_ota_url);

    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        s_ota_url[0] = '\0';
        return;
    }
    if (nvs_get_str(nvs, "ota_url", s_ota_url, &len) != ESP_OK) {
        s_ota_url[0] = '\0';
    }
    nvs_close(nvs);
}

static const char *ota_start_err(esp_err_t e)
{
    switch (e) {
    case ESP_OK:
        return "ok";
    case ESP_ERR_INVALID_STATE:
        return "busy";
    case ESP_ERR_INVALID_ARG:
        return "bad_url";
    case ESP_ERR_NOT_SUPPORTED:
        return "no_ota_partition";
    case ESP_ERR_NOT_ALLOWED:
        return "downgrade_blocked";
    default:
        return "ota_error";
    }
}

static const char *ctrl_arg_str(const cJSON *args, const char *key)
{
    cJSON *it;

    if (args == NULL) {
        return NULL;
    }
    it = cJSON_GetObjectItemCaseSensitive(args, key);
    return (it != NULL && cJSON_IsString(it) && it->valuestring != NULL) ? it->valuestring : NULL;
}

static bool ctrl_arg_int(const cJSON *args, const char *key, int *out)
{
    cJSON *it;

    if (args == NULL) {
        return false;
    }
    it = cJSON_GetObjectItemCaseSensitive(args, key);
    if (it == NULL || !cJSON_IsNumber(it)) {
        return false;
    }
    *out = (int)it->valuedouble;
    return true;
}

static bool ctrl_arg_bool(const cJSON *args, const char *key, bool def)
{
    cJSON *it;

    if (args == NULL) {
        return def;
    }
    it = cJSON_GetObjectItemCaseSensitive(args, key);
    if (it == NULL || !cJSON_IsBool(it)) {
        return def;
    }
    return cJSON_IsTrue(it);
}

/* ---- Wi-Fi scan (runs in the control task; only touches the Wi-Fi driver) ---- */

static void ctrl_do_wifi_scan(int32_t id)
{
    wifi_scan_config_t sc;
    esp_err_t err;
    int emitted = 0;

    ctrl_reply_ok(id, NULL);
    ctrl_emit_event("wifi_scan_started", NULL);
    memset(&sc, 0, sizeof(sc));
    sc.show_hidden = false;
    err = esp_wifi_scan_start(&sc, true);
    if (err == ESP_OK) {
        uint16_t n = 16;
        wifi_ap_record_t *recs = calloc(n, sizeof(*recs));

        if (recs != NULL) {
            if (esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
                for (uint16_t i = 0; i < n; i++) {
                    const char *ssid = (const char *)recs[i].ssid;
                    bool dup = false;

                    if (ssid[0] == '\0') {
                        continue;
                    }
                    /* APs come strongest-first: keep the first record of each SSID. */
                    for (uint16_t k = 0; k < i && !dup; k++) {
                        if (strncmp((const char *)recs[k].ssid, ssid, sizeof(recs[k].ssid)) == 0) {
                            dup = true;
                        }
                    }
                    if (dup) {
                        continue;
                    }
                    {
                        cJSON *d = cJSON_CreateObject();

                        cJSON_AddStringToObject(d, "ssid", ssid);
                        cJSON_AddNumberToObject(d, "rssi", recs[i].rssi);
                        cJSON_AddBoolToObject(d, "secured", recs[i].authmode != WIFI_AUTH_OPEN);
                        ctrl_emit_event("wifi_scan_item", d);
                        emitted++;
                    }
                }
            }
            free(recs);
        }
    } else {
        printf("[ctrl] wifi_scan failed: %d\n", (int)err);
    }
    {
        cJSON *done = cJSON_CreateObject();

        cJSON_AddNumberToObject(done, "count", emitted);
        ctrl_emit_event("wifi_scan_done", done);
    }
    printf("[ctrl] wifi_scan done: %d network(s)\n", emitted);
}

/* ---- Host discovery probe (control task); results are forwarded through
 * s_ctrl_disc_q to the main loop which owns g_hosts and emits the events. ---- */

static void ctrl_do_host_scan(int32_t id)
{
    int fd;
    int one = 1;
    struct sockaddr_in to;
    const char *probe = WH_DISC_PROBE "\n";
    uint64_t deadline;

    if (!wifi_is_connected()) {
        ctrl_reply_err(id, "offline", "Wi-Fi 未连接，无法发现主机");
        return;
    }
    ctrl_reply_ok(id, NULL);
    ctrl_emit_event("host_scan_started", NULL);
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons(WH_DISC_PORT);
        to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
        (void)sendto(fd, probe, strlen(probe), 0, (struct sockaddr *)&to, sizeof(to));
        {
            esp_netif_ip_info_t info;

            if (esp_netif_get_ip_info(g_netif, &info) == ESP_OK && info.ip.addr != 0) {
                uint32_t ip = ntohl(info.ip.addr);
                uint32_t mask = ntohl(info.netmask.addr);

                to.sin_addr.s_addr = htonl(ip | ~mask);
                (void)sendto(fd, probe, strlen(probe), 0, (struct sockaddr *)&to, sizeof(to));
            }
        }
        deadline = wh_port_now_ms() + 1800;
        for (;;) {
            struct pollfd pfd = {fd, POLLIN, 0};
            int64_t remain = (int64_t)deadline - (int64_t)wh_port_now_ms();
            uint8_t buf[256];
            struct sockaddr_in from;
            socklen_t fromlen = sizeof(from);
            ssize_t n;
            char ip[INET_ADDRSTRLEN];
            wh_disc_host d;

            if (remain <= 0) {
                break;
            }
            if (poll(&pfd, 1, (int)remain) <= 0) {
                break;
            }
            fromlen = sizeof(from);
            n = recvfrom(fd, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &fromlen);
            if (n <= 0) {
                continue;
            }
            buf[n] = '\0';
            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            if (wh_disc_parse_reply((const char *)buf, (size_t)n, ip, &d) != 0) {
                continue;
            }
            if (s_ctrl_disc_q != NULL) {
                (void)xQueueSend(s_ctrl_disc_q, &d, pdMS_TO_TICKS(20));
            }
        }
        close(fd);
    }
    {
        wh_disc_host done;

        memset(&done, 0, sizeof(done));
        if (s_ctrl_disc_q != NULL) {
            (void)xQueueSend(s_ctrl_disc_q, &done, pdMS_TO_TICKS(100));
        }
    }
}

/* ---- Snapshot builder / state change detection ---- */

static void ctrl_bda_str(const uint8_t bda[6], char out[18])
{
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", bda[0], bda[1], bda[2], bda[3],
             bda[4], bda[5]);
}

static void ctrl_mac_str(char out[18])
{
    const uint8_t *bda = esp_bt_dev_get_address();

    if (bda == NULL) {
        snprintf(out, 18, "00:00:00:00:00:00");
        return;
    }
    ctrl_bda_str(bda, out);
}

static uint32_t ctrl_free_flash(void)
{
    if (s_free_flash_bytes == 0) {
        const esp_partition_t *part = esp_ota_get_running_partition();

        if (part != NULL) {
            esp_partition_pos_t pos;
            esp_image_metadata_t meta;

            pos.offset = part->address;
            pos.size = part->size;
            if (esp_image_get_metadata(&pos, &meta) == ESP_OK && meta.image_len <= part->size) {
                s_free_flash_bytes = (uint32_t)(part->size - meta.image_len);
            }
        }
    }
    return s_free_flash_bytes;
}

/* RTT is quantised to 5 ms buckets so 1-2 ms Wi-Fi jitter does not trigger a
 * state notification on every PING/PONG round. */
static unsigned ctrl_rtt_q(uint32_t rtt_ms)
{
    return (unsigned)(((rtt_ms + 2u) / 5u) * 5u);
}

static cJSON *ctrl_build_snapshot(bool real, bool consume_diag)
{
    static const char *const wifi_phase_names[] = {
        "unprovisioned", "connected", "connecting", "obtaining_ip", "failed",
    };
    static const char *const kbd_phase_names[] = {
        "disconnected", "connecting", "connected", "failed",
    };
    cJSON *root = cJSON_CreateObject();
    cJSON *dev = cJSON_CreateObject();
    cJSON *wifi = cJSON_CreateObject();
    cJSON *kbd = cJSON_CreateObject();
    cJSON *hosts = cJSON_CreateArray();
    char mac[18];
    char ip[20];
    char ssid[33];
    wh_ota_status_t ota;
    bool prov = cached_wifi_ssid(ssid, sizeof(ssid));
    bool connected = wifi_is_connected();
    bool have_ip = connected && wifi_ip_string(ip, sizeof(ip));
    int active = (g_hosts.active >= 0 && g_hosts.active < WH_MAX_HOSTS &&
                  g_conns[g_hosts.active].connected)
                     ? g_hosts.active
                     : -1;
    ctrl_mac_str(mac);
    cJSON_AddStringToObject(dev, "name", "wifihid-ctrl");
    cJSON_AddStringToObject(dev, "fw", CONFIG_WH_FW_VERSION "-ctrl");
    cJSON_AddStringToObject(dev, "fw_build", wh_ota_current_build());
    cJSON_AddStringToObject(dev, "hw", CONFIG_WH_HW_VERSION);
    cJSON_AddStringToObject(dev, "chip", "esp32c3");
    wh_ota_get_status(&ota);
    cJSON_AddStringToObject(dev, "partition", ota.running_partition);
    cJSON_AddNumberToObject(dev, "slot_size", (double)ota.partition_size);
    cJSON_AddItemToObject(dev, "ota", ota_status_json_ex(&ota, false));
    cJSON_AddStringToObject(dev, "mac", mac);
    if (have_ip) {
        cJSON_AddStringToObject(dev, "ip", ip);
    } else {
        cJSON_AddNullToObject(dev, "ip");
    }
    cJSON_AddNumberToObject(dev, "free_flash", (double)ctrl_free_flash());
    cJSON_AddNumberToObject(dev, "free_heap", real ? (double)esp_get_free_heap_size() : 0.0);
    if (real) {
        cJSON_AddNumberToObject(dev, "min_free_heap",
                                (double)esp_get_minimum_free_heap_size());
        cJSON_AddNumberToObject(dev, "largest_free",
                                (double)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        cJSON_AddStringToObject(dev, "reset_reason",
                                reset_reason_str(esp_reset_reason()));
    }
    cJSON_AddNumberToObject(dev, "uptime", real ? (double)(wh_port_now_ms() / 1000) : 0.0);
    cJSON_AddItemToObject(root, "device", dev);

    cJSON_AddBoolToObject(wifi, "provisioned", prov);
    cJSON_AddBoolToObject(wifi, "connected", connected);
    if (prov) {
        cJSON_AddStringToObject(wifi, "ssid", ssid);
    } else {
        cJSON_AddNullToObject(wifi, "ssid");
    }
    if (have_ip) {
        cJSON_AddStringToObject(wifi, "ip", ip);
    } else {
        cJSON_AddNullToObject(wifi, "ip");
    }
    if (connected) {
        cJSON_AddNumberToObject(wifi, "rssi", wifi_rssi());
    } else {
        cJSON_AddNullToObject(wifi, "rssi");
    }
    cJSON_AddStringToObject(wifi, "phase", wifi_phase_names[(int)s_wifi_phase]);
    if (s_wifi_err_code[0]) {
        cJSON_AddStringToObject(wifi, "reason", s_wifi_err_code);
    } else {
        cJSON_AddNullToObject(wifi, "reason");
    }
    if (s_wifi_err_msg[0]) {
        cJSON_AddStringToObject(wifi, "message", s_wifi_err_msg);
    } else {
        cJSON_AddNullToObject(wifi, "message");
    }
    cJSON_AddItemToObject(root, "wifi", wifi);

    {
        bool kc = g_bt_connected;

        cJSON_AddBoolToObject(kbd, "connected", kc);
        if (kc) {
            const char *name = g_bt_conn_name[0] ? g_bt_conn_name : s_kbd_req_name;
            char addr[18];

            cJSON_AddStringToObject(kbd, "name", name[0] ? name : "BLE Keyboard");
            if (g_bt_conn_bda_valid) {
                ctrl_bda_str(g_bt_conn_bda, addr);
                cJSON_AddStringToObject(kbd, "address", addr);
            } else if (s_kbd_req_addr[0]) {
                cJSON_AddStringToObject(kbd, "address", s_kbd_req_addr);
            } else {
                cJSON_AddNullToObject(kbd, "address");
            }
            cJSON_AddNumberToObject(kbd, "rssi", (double)s_kbd_req_rssi);
        } else {
            if (s_kbd_req_name[0]) {
                cJSON_AddStringToObject(kbd, "name", s_kbd_req_name);
            } else {
                cJSON_AddNullToObject(kbd, "name");
            }
            if (s_kbd_req_addr[0]) {
                cJSON_AddStringToObject(kbd, "address", s_kbd_req_addr);
            } else {
                cJSON_AddNullToObject(kbd, "address");
            }
            if (s_kbd_req_name[0]) {
                cJSON_AddNumberToObject(kbd, "rssi", (double)s_kbd_req_rssi);
            } else {
                cJSON_AddNullToObject(kbd, "rssi");
            }
        }
        cJSON_AddNullToObject(kbd, "battery");
        cJSON_AddStringToObject(kbd, "phase", kbd_phase_names[(int)s_kbd_phase]);
        if (s_kbd_err_code[0]) {
            cJSON_AddStringToObject(kbd, "reason", s_kbd_err_code);
        } else {
            cJSON_AddNullToObject(kbd, "reason");
        }
        if (s_kbd_err_msg[0]) {
            cJSON_AddStringToObject(kbd, "message", s_kbd_err_msg);
        } else {
            cJSON_AddNullToObject(kbd, "message");
        }
        /* Auto-recovery observability (the control app ignores unknown keys and
         * keeps the four existing phases). */
        cJSON_AddBoolToObject(kbd, "auto_reconnect", wh_link_auto_enabled(&g_bt_link));
        {
            cJSON *rc = cJSON_CreateObject();
            char saved[18];

            if (g_bt_have_saved) {
                snprintf(saved, sizeof(saved), "%02x:%02x:%02x:%02x:%02x:%02x",
                         g_bt_saved_bda[0], g_bt_saved_bda[1], g_bt_saved_bda[2],
                         g_bt_saved_bda[3], g_bt_saved_bda[4], g_bt_saved_bda[5]);
            } else {
                snprintf(saved, sizeof(saved), "00:00:00:00:00:00");
            }
            cJSON_AddStringToObject(rc, "state", wh_link_state_str(g_bt_link.state));
            cJSON_AddStringToObject(rc, "target", saved);
            cJSON_AddNumberToObject(rc, "attempts", (double)g_bt_link.attempts);
            cJSON_AddNumberToObject(rc, "backoff_ms", (double)g_bt_link.backoff_ms);
            /* The countdown ticks every 100 ms: never let it into the
             * structural comparison or the control link would emit a 1 KB
             * state frame 10 times a second while the keyboard is away. */
            cJSON_AddNumberToObject(rc, "next_scan_in_ms",
                                    (real && g_bt_link.state == WH_LINK_WAITING &&
                                     g_bt_link.next_scan_ms > wh_port_now_ms())
                                        ? (double)(g_bt_link.next_scan_ms - wh_port_now_ms())
                                        : 0.0);
            cJSON_AddNumberToObject(rc, "recovered", (double)g_bt_link.recovered);
            cJSON_AddNumberToObject(rc, "last_recovery_ms", (double)g_bt_link.last_recovery_ms);
            cJSON_AddNumberToObject(rc, "last_drop_reason", (double)g_bt_link.last_disconnect_reason);
            cJSON_AddItemToObject(kbd, "reconnect", rc);
        }
        cJSON_AddItemToObject(root, "keyboard", kbd);
    }

    {
        cJSON *ti = cJSON_CreateObject();

        cJSON_AddBoolToObject(ti, "supported", true);
        cJSON_AddBoolToObject(ti, "unicode", true);
        cJSON_AddNumberToObject(ti, "max_chars", (double)WH_TEXT_MAX_CHARS);
        cJSON_AddNumberToObject(ti, "max_bytes", (double)WH_TEXT_MAX_BYTES);
        cJSON_AddNumberToObject(ti, "default_interval_ms",
                                (double)WH_TEXT_INTERVAL_DEFAULT_MS);
        cJSON_AddNumberToObject(ti, "min_interval_ms", (double)WH_TEXT_INTERVAL_MIN_MS);
        cJSON_AddNumberToObject(ti, "max_interval_ms", (double)WH_TEXT_INTERVAL_MAX_MS);
        cJSON_AddNumberToObject(ti, "max_queue", 2);
        cJSON_AddItemToObject(root, "text_input", ti);
    }

    /* Diagnostics are intentionally excluded from the structural comparison
     * snapshot (real == false); otherwise their ever-changing counters would
     * push a ~1 KB state event every control tick and starve the heap. */
    if (real) {
        cJSON *diag = cJSON_CreateObject();

        cJSON_AddNumberToObject(diag, "ble_mouse", (double)g_diag_ble_mouse);
        cJSON_AddNumberToObject(diag, "ble_gap_max_ms", (double)g_diag_ble_gap_max);
        cJSON_AddNumberToObject(diag, "ble_gap_over_50", (double)g_diag_ble_gap50);
        cJSON_AddNumberToObject(diag, "tx_mouse", (double)g_diag_tx_mouse);
        cJSON_AddNumberToObject(diag, "tx_gap_max_ms", (double)g_diag_tx_gap_max);
        cJSON_AddNumberToObject(diag, "tx_step_max", (double)g_diag_tx_step_max);
        cJSON_AddNumberToObject(diag, "tx_block_max_ms", (double)g_diag_tx_block_max);
        cJSON_AddNumberToObject(diag, "loop_gap_max_ms", (double)g_diag_loop_gap_max);
        cJSON_AddItemToObject(root, "diag", diag);
        /* Only an explicit get_state consumes the window; automatic state
         * events keep reporting the same cumulative counters. */
        if (consume_diag) {
            g_diag_ble_mouse = 0;
            g_diag_ble_gap_max = 0;
            g_diag_ble_gap50 = 0;
            g_diag_ble_last_ms = 0;
            g_diag_tx_mouse = 0;
            g_diag_tx_gap_max = 0;
            g_diag_tx_step_max = 0;
            g_diag_tx_block_max = 0;
            g_diag_tx_last_ms = 0;
            g_diag_loop_gap_max = 0;
        }
    }

    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        const wh_host_entry *e = &g_hosts.hosts[i];
        cJSON *h;

        if (!e->used || !e->psk_set) {
            continue;
        }
        h = cJSON_CreateObject();
        cJSON_AddNumberToObject(h, "index", i);
        cJSON_AddStringToObject(h, "name", e->name[0] ? e->name : e->ip);
        cJSON_AddStringToObject(h, "host", e->ip);
        cJSON_AddNumberToObject(h, "port", e->port);
        cJSON_AddStringToObject(h, "bus", host_bus_str(e->bus));
        cJSON_AddBoolToObject(h, "enc", e->enc != 0);
        cJSON_AddBoolToObject(h, "paired", true);
        cJSON_AddBoolToObject(h, "connected", g_conns[i].connected);
        cJSON_AddBoolToObject(h, "active", (i == g_hosts.active) && g_conns[i].connected);
        /* RTT jitters by a few ms on every 250 ms PING; only include the live
         * value in real snapshots (compare snapshots keep it null so RTT noise
         * never triggers a stream of 800-byte state events). */
        if (real && g_conns[i].connected && g_conns[i].have_rtt) {
            cJSON_AddNumberToObject(h, "rtt_ms", (double)ctrl_rtt_q(g_conns[i].last_rtt_ms));
        } else {
            cJSON_AddNullToObject(h, "rtt_ms");
        }
        cJSON_AddBoolToObject(h, "auth_failed", s_host_auth_failed[i]);
        if (s_host_err[i][0]) {
            cJSON_AddStringToObject(h, "error", s_host_err[i]);
        }
        cJSON_AddItemToArray(hosts, h);
    }
    cJSON_AddNumberToObject(root, "active_host", active);
    cJSON_AddItemToObject(root, "hosts", hosts);
    return root;
}

static unsigned s_last_rtt_sent[WH_MAX_HOSTS];
static uint64_t s_last_state_ms;

/* Compares the structural snapshot (no uptime, heap figure or RTT jitter) with
 * the last emitted one and pushes a `state` event when anything changed. A
 * live RTT drift of >= 10 ms refreshes the snapshot at most every 4 s. */
static void ctrl_check_state(bool force, uint64_t now)
{
    cJSON *cmp;
    char *cs;
    bool changed;

    if (!wh_gatts_connected()) {
        s_ctrl_state_last[0] = '\0';
        return;
    }
    cmp = ctrl_build_snapshot(false, false);
    cs = cJSON_PrintUnformatted(cmp);
    cJSON_Delete(cmp);
    if (cs == NULL) {
        return;
    }
    changed = force || strcmp(cs, s_ctrl_state_last) != 0;
    if (!changed && now - s_last_state_ms >= 4000) {
        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            if (g_conns[i].connected && g_conns[i].have_rtt) {
                unsigned q = ctrl_rtt_q(g_conns[i].last_rtt_ms);
                unsigned prev = s_last_rtt_sent[i];
                unsigned diff = q > prev ? q - prev : prev - q;

                if (diff >= 10) {
                    changed = true;
                    break;
                }
            }
        }
    }
    if (changed) {
        snprintf(s_ctrl_state_last, sizeof(s_ctrl_state_last), "%.*s",
                 (int)sizeof(s_ctrl_state_last) - 1, cs);
        s_last_state_ms = now;
        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            s_last_rtt_sent[i] = (g_conns[i].connected && g_conns[i].have_rtt)
                                     ? ctrl_rtt_q(g_conns[i].last_rtt_ms)
                                     : 0;
        }
    }
    cJSON_free(cs);
    if (changed && wh_gatts_connected()) {
        cJSON *ev = cJSON_CreateObject();

        cJSON_AddStringToObject(ev, "event", "state");
        cJSON_AddItemToObject(ev, "data", ctrl_build_snapshot(true, false));
        ctrl_json_send(ev);
    }
}

/* ---- Status event helpers ---- */

static void ctrl_emit_wifi_failed(const char *ssid)
{
    cJSON *d = cJSON_CreateObject();

    cJSON_AddStringToObject(d, "phase", "failed");
    if (ssid != NULL && ssid[0]) {
        cJSON_AddStringToObject(d, "ssid", ssid);
    }
    cJSON_AddStringToObject(d, "reason", s_wifi_err_code);
    cJSON_AddStringToObject(d, "message", s_wifi_err_msg);
    ctrl_emit_event("wifi_status", d);
    printf("[ctrl] wifi failed: %s\n", s_wifi_err_code);
}

static void ctrl_emit_kbd_failed(void)
{
    cJSON *d = cJSON_CreateObject();

    cJSON_AddStringToObject(d, "phase", "failed");
    if (s_kbd_req_name[0]) {
        cJSON_AddStringToObject(d, "name", s_kbd_req_name);
    }
    if (s_kbd_req_addr[0]) {
        cJSON_AddStringToObject(d, "address", s_kbd_req_addr);
    }
    cJSON_AddStringToObject(d, "reason", s_kbd_err_code);
    cJSON_AddStringToObject(d, "message", s_kbd_err_msg);
    ctrl_emit_event("kbd_status", d);
    printf("[ctrl] keyboard failed: %s\n", s_kbd_err_code);
}

static void ctrl_emit_kbd_scan_result(void)
{
    for (int i = 0; i < g_bt_scan_count && i < BT_SCAN_MAX; i++) {
        const bt_scan_slot_t *s = &g_bt_scan[i];
        char addr[18];
        cJSON *d;

        if (!s->valid) {
            continue;
        }
        ctrl_bda_str(s->bda, addr);
        d = cJSON_CreateObject();
        cJSON_AddStringToObject(d, "name", s->name[0] ? s->name : "(unnamed)");
        cJSON_AddStringToObject(d, "address", addr);
        cJSON_AddNumberToObject(d, "rssi", s->rssi);
        cJSON_AddBoolToObject(d, "is_hid", s->is_hid);
        ctrl_emit_event("kbd_scan_item", d);
    }
    ctrl_emit_event("kbd_scan_done", NULL);
}

static void ctrl_emit_host_status(int idx, const char *phase, const char *name, int rtt_ms,
                                  const char *message)
{
    cJSON *d = cJSON_CreateObject();

    cJSON_AddNumberToObject(d, "index", idx);
    cJSON_AddStringToObject(d, "phase", phase);
    if (name != NULL && name[0]) {
        cJSON_AddStringToObject(d, "name", name);
    }
    if (rtt_ms >= 0) {
        cJSON_AddNumberToObject(d, "rtt_ms", rtt_ms);
    }
    if (message != NULL && message[0]) {
        cJSON_AddStringToObject(d, "message", message);
    }
    ctrl_emit_event("host_status", d);
}

static void ctrl_wifi_map_reason(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
    case WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD:
        snprintf(s_wifi_err_code, sizeof(s_wifi_err_code), "ap_not_found");
        snprintf(s_wifi_err_msg, sizeof(s_wifi_err_msg), "找不到该热点（AP 不存在或不在范围内）");
        break;
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        snprintf(s_wifi_err_code, sizeof(s_wifi_err_code), "wrong_password");
        snprintf(s_wifi_err_msg, sizeof(s_wifi_err_msg), "密码错误，请检查后重试");
        break;
    default:
        snprintf(s_wifi_err_code, sizeof(s_wifi_err_code), "timeout");
        snprintf(s_wifi_err_msg, sizeof(s_wifi_err_msg), "连接超时，请靠近路由器后重试");
        break;
    }
}

/* ---- Periodic ticks (main loop) ---- */

static void ctrl_tick_wifi(uint64_t now)
{
    bool connected = wifi_is_connected();
    bool assoc = wifi_assoc();
    char ssid[33];
    bool prov = cached_wifi_ssid(ssid, sizeof(ssid));
    if (connected) {
        if (s_wifi_phase != CTRL_WIFI_CONNECTED) {
            char ip[20];
            cJSON *d = cJSON_CreateObject();

            s_wifi_phase = CTRL_WIFI_CONNECTED;
            s_wifi_connecting = false;
            s_wifi_err_code[0] = '\0';
            s_wifi_err_msg[0] = '\0';
            cJSON_AddStringToObject(d, "phase", "connected");
            if (prov) {
                cJSON_AddStringToObject(d, "ssid", ssid);
            }
            if (wifi_ip_string(ip, sizeof(ip))) {
                cJSON_AddStringToObject(d, "ip", ip);
            }
            cJSON_AddNumberToObject(d, "rssi", wifi_rssi());
            ctrl_emit_event("wifi_status", d);
            printf("[ctrl] wifi connected: %s\n", wifi_ip_string(ip, sizeof(ip)) ? ip : "?");
        }
        return;
    }
    if (!prov) {
        if (s_wifi_phase != CTRL_WIFI_UNPROVISIONED) {
            cJSON *d = cJSON_CreateObject();

            s_wifi_phase = CTRL_WIFI_UNPROVISIONED;
            s_wifi_connecting = false;
            s_wifi_err_code[0] = '\0';
            s_wifi_err_msg[0] = '\0';
            cJSON_AddStringToObject(d, "phase", "unprovisioned");
            ctrl_emit_event("wifi_status", d);
        }
        return;
    }
    if (!s_wifi_connecting) {
        if (s_wifi_phase == CTRL_WIFI_UNPROVISIONED) {
            /* Credentials were applied outside the control app (serial console). */
            cJSON *d = cJSON_CreateObject();

            s_wifi_connecting = true;
            s_wifi_op_started_ms = now;
            s_wifi_phase = CTRL_WIFI_CONNECTING;
            cJSON_AddStringToObject(d, "phase", "connecting");
            cJSON_AddStringToObject(d, "ssid", ssid);
            ctrl_emit_event("wifi_status", d);
        } else if (s_wifi_phase == CTRL_WIFI_CONNECTED) {
            /* Connection dropped after being up. */
            s_wifi_phase = CTRL_WIFI_FAILED;
            ctrl_wifi_map_reason(g_wifi_last_reason);
            ctrl_emit_wifi_failed(ssid);
            return;
        } else {
            return;
        }
    }
    if (assoc && s_wifi_phase != CTRL_WIFI_OBTAINING_IP) {
        cJSON *d = cJSON_CreateObject();

        s_wifi_phase = CTRL_WIFI_OBTAINING_IP;
        cJSON_AddStringToObject(d, "phase", "obtaining_ip");
        cJSON_AddStringToObject(d, "ssid", ssid);
        ctrl_emit_event("wifi_status", d);
    }
    {
        uint8_t reason = g_wifi_last_reason;
        bool auth_fail = reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
                         reason == WIFI_REASON_AUTH_FAIL ||
                         reason == WIFI_REASON_HANDSHAKE_TIMEOUT ||
                         reason == WIFI_REASON_MIC_FAILURE;
        bool no_ap = reason == WIFI_REASON_NO_AP_FOUND ||
                     reason == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY ||
                     reason == WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD ||
                     reason == WIFI_REASON_NO_AP_FOUND_IN_RSSI_THRESHOLD;

        if ((auth_fail || no_ap) && now - s_wifi_op_started_ms > 300) {
            s_wifi_phase = CTRL_WIFI_FAILED;
            s_wifi_connecting = false;
            ctrl_wifi_map_reason(reason);
            ctrl_emit_wifi_failed(ssid);
            return;
        }
        if (now - s_wifi_op_started_ms > 12000) {
            s_wifi_phase = CTRL_WIFI_FAILED;
            s_wifi_connecting = false;
            snprintf(s_wifi_err_code, sizeof(s_wifi_err_code), "timeout");
            snprintf(s_wifi_err_msg, sizeof(s_wifi_err_msg), "连接超时，请靠近路由器后重试");
            ctrl_emit_wifi_failed(ssid);
        }
    }
}

static void ctrl_tick_kbd(uint64_t now)
{
    if (g_bt_connected) {
        if (s_kbd_phase != CTRL_KBD_CONNECTED) {
            cJSON *d = cJSON_CreateObject();

            s_kbd_phase = CTRL_KBD_CONNECTED;
            s_kbd_err_code[0] = '\0';
            s_kbd_err_msg[0] = '\0';
            if (g_bt_conn_name[0]) {
                snprintf(s_kbd_req_name, sizeof(s_kbd_req_name), "%s", g_bt_conn_name);
            } else if (!s_kbd_req_name[0]) {
                snprintf(s_kbd_req_name, sizeof(s_kbd_req_name), "%s", "BLE Keyboard");
            }
            if (g_bt_conn_bda_valid) {
                ctrl_bda_str(g_bt_conn_bda, s_kbd_req_addr);
            }
            cJSON_AddStringToObject(d, "phase", "connected");
            cJSON_AddStringToObject(d, "name", s_kbd_req_name);
            if (s_kbd_req_addr[0]) {
                cJSON_AddStringToObject(d, "address", s_kbd_req_addr);
            }
            cJSON_AddNumberToObject(d, "rssi", (double)s_kbd_req_rssi);
            ctrl_emit_event("kbd_status", d);
            printf("[ctrl] keyboard connected: %s\n", s_kbd_req_name);
        }
        return;
    }
    if (s_kbd_phase == CTRL_KBD_CONNECTED) {
        cJSON *d = cJSON_CreateObject();

        s_kbd_phase = CTRL_KBD_DISCONNECTED;
        cJSON_AddStringToObject(d, "phase", "disconnected");
        ctrl_emit_event("kbd_status", d);
        return;
    }
    if (s_kbd_phase == CTRL_KBD_CONNECTING) {
        if ((!g_bt_open_busy && now - s_kbd_op_started_ms > 300) ||
            now - s_kbd_op_started_ms > 10000) {
            s_kbd_phase = CTRL_KBD_FAILED;
            snprintf(s_kbd_err_code, sizeof(s_kbd_err_code), "timeout");
            snprintf(s_kbd_err_msg, sizeof(s_kbd_err_msg),
                     "连接超时，请确认键盘处于 BLE 配对模式并靠近设备");
            ctrl_emit_kbd_failed();
        }
    }
    /* Background auto-recovery is firmware-driven. Announce it once per cycle
     * without changing the app-facing phase, so existing control-app screens
     * keep their semantics (the keyboard is simply disconnected until it is
     * actually back). */
    {
        bool recovering = !g_bt_connected && wh_link_auto_enabled(&g_bt_link) &&
                          (g_bt_link.state == WH_LINK_SCANNING ||
                           g_bt_link.state == WH_LINK_CONNECTING);

        if (recovering && !s_kbd_recovering_announced) {
            cJSON *d = cJSON_CreateObject();

            s_kbd_recovering_announced = true;
            cJSON_AddStringToObject(d, "phase", "reconnecting");
            cJSON_AddBoolToObject(d, "auto", true);
            cJSON_AddNumberToObject(d, "attempts", (double)g_bt_link.attempts);
            cJSON_AddNumberToObject(d, "backoff_ms", (double)g_bt_link.backoff_ms);
            if (g_bt_saved_name[0]) {
                cJSON_AddStringToObject(d, "name", g_bt_saved_name);
            }
            ctrl_emit_event("kbd_status", d);
            printf("[ctrl] keyboard auto-recovery started (attempt %u, backoff %u ms)\n",
                   (unsigned)g_bt_link.attempts, (unsigned)g_bt_link.backoff_ms);
        } else if (!recovering) {
            s_kbd_recovering_announced = false;
        }
    }
    if (s_kbd_scan_pending && !g_bt_scanning) {
        s_kbd_scan_pending = false;
        ctrl_emit_kbd_scan_result();
        printf("[ctrl] kbd_scan done: %d device(s)\n", g_bt_scan_count);
    }
}

static void ctrl_tick_hosts(void)
{
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        if (g_conns[i].connected && (s_host_auth_failed[i] || s_host_err[i][0])) {
            s_host_auth_failed[i] = false;
            s_host_err[i][0] = '\0';
        }
    }
}

/* ---- Command handling (main loop; owns g_hosts / g_conns / BT) ---- */

/* Reordering swaps the per-slot runtime state together with the host entry so
 * live sessions, auth errors, RTT throttles and replay timestamps stay with
 * their host. */
static void host_swap_slots(int a, int b)
{
    host_conn tc;
    bool tf;
    char te[sizeof(s_host_err[0])];
    uint64_t ts;
    unsigned rtt;

    /* An in-flight handshake is bound to one slot; cancel it rather than let
     * a result land on the host that moved into the slot. */
    g_conns[a].connecting = false;
    g_conns[a].connect_seq++;
    g_conns[b].connecting = false;
    g_conns[b].connect_seq++;
    if (s_conn_pending_valid && (s_conn_pending.idx == a || s_conn_pending.idx == b)) {
        s_conn_pending_valid = false;
        wh_secure_zero(&s_conn_pending, sizeof(s_conn_pending));
    }
    tc = g_conns[a];
    g_conns[a] = g_conns[b];
    g_conns[b] = tc;

    tf = s_host_auth_failed[a];
    s_host_auth_failed[a] = s_host_auth_failed[b];
    s_host_auth_failed[b] = tf;

    memcpy(te, s_host_err[a], sizeof(te));
    memcpy(s_host_err[a], s_host_err[b], sizeof(te));
    memcpy(s_host_err[b], te, sizeof(te));

    ts = g_switch_last_ts[a];
    g_switch_last_ts[a] = g_switch_last_ts[b];
    g_switch_last_ts[b] = ts;

    rtt = s_last_rtt_sent[a];
    s_last_rtt_sent[a] = s_last_rtt_sent[b];
    s_last_rtt_sent[b] = rtt;
}

static bool ctrl_parse_mac(const char *s, uint8_t out[6])
{
    unsigned v[6];

    if (s == NULL || sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (v[i] > 0xFFu) {
            return false;
        }
        out[i] = (uint8_t)v[i];
    }
    return true;
}

static const bt_scan_slot_t *ctrl_find_scan_slot(const uint8_t bda[6])
{
    for (int i = 0; i < g_bt_scan_count && i < BT_SCAN_MAX; i++) {
        if (g_bt_scan[i].valid && memcmp(g_bt_scan[i].bda, bda, 6) == 0) {
            return &g_bt_scan[i];
        }
    }
    return NULL;
}

static void ctrl_handle_cmd(const ctrl_cmd_msg_t *cmd, uint64_t now)
{
    switch (cmd->kind) {
    case CTRL_CMD_GET_STATE:
        ctrl_reply_ok(cmd->id, ctrl_build_snapshot(true, true));
        break;

    case CTRL_CMD_WIFI_CONNECT: {
        esp_err_t err;

        save_wifi_creds(cmd->a, cmd->b);
        err = wifi_apply(cmd->a, cmd->b);
        if (err != ESP_OK) {
            ctrl_reply_err(cmd->id, "error", "应用 Wi-Fi 凭据失败");
            break;
        }
        s_wifi_connecting = true;
        s_wifi_op_started_ms = now;
        s_wifi_phase = CTRL_WIFI_CONNECTING;
        s_wifi_err_code[0] = '\0';
        s_wifi_err_msg[0] = '\0';
        g_wifi_last_reason = 0;
        ctrl_reply_ok(cmd->id, NULL);
        {
            cJSON *d = cJSON_CreateObject();

            cJSON_AddStringToObject(d, "phase", "connecting");
            cJSON_AddStringToObject(d, "ssid", cmd->a);
            ctrl_emit_event("wifi_status", d);
        }
        printf("[ctrl] wifi_connect \"%s\"\n", cmd->a);
        break;
    }

    case CTRL_CMD_WIFI_FORGET: {
        nvs_handle_t nvs;

        if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) == ESP_OK) {
            (void)nvs_erase_key(nvs, "wifi_ssid");
            (void)nvs_erase_key(nvs, "wifi_pass");
            (void)nvs_commit(nvs);
            nvs_close(nvs);
        }
        g_wifi_ssid_cached[0] = '\0';
        g_wifi_creds_cached = true;
        g_has_wifi_creds = false;
        if (g_wifi_events != NULL) {
            xEventGroupClearBits(g_wifi_events, WIFI_CONNECTED_BIT | WIFI_ASSOC_BIT);
        }
        g_wifi_last_reason = 0;
        (void)esp_wifi_disconnect();
        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            session_close_host(i, true);
        }
        s_wifi_connecting = false;
        s_wifi_phase = CTRL_WIFI_UNPROVISIONED;
        s_wifi_err_code[0] = '\0';
        s_wifi_err_msg[0] = '\0';
        ctrl_reply_ok(cmd->id, NULL);
        {
            cJSON *d = cJSON_CreateObject();

            cJSON_AddStringToObject(d, "phase", "unprovisioned");
            ctrl_emit_event("wifi_status", d);
        }
        printf("[ctrl] wifi_forget: credentials erased, host sessions closed\n");
        break;
    }

    case CTRL_CMD_KBD_SCAN:
        if (!g_bt_ready) {
            ctrl_reply_err(cmd->id, "error", "蓝牙未就绪");
        } else if (g_bt_scanning && g_bt_scan_kind != BT_SCAN_RECOVER) {
            ctrl_reply_err(cmd->id, "busy", "扫描已在进行中");
        } else if (g_bt_open_busy) {
            ctrl_reply_err(cmd->id, "busy", "正在连接 BLE 键盘，请稍候");
        } else if (g_bt_scanning) {
            /* A background auto-recovery window is running. Queue the user scan
             * instead of replying "busy": the control app must never see a
             * spurious error because the firmware was looking for its keyboard. */
            g_bt_user_scan_queued = true;
            if (s_kbd_phase == CTRL_KBD_FAILED) {
                s_kbd_phase = CTRL_KBD_DISCONNECTED;
                s_kbd_err_code[0] = '\0';
                s_kbd_err_msg[0] = '\0';
            }
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_event("kbd_scan_started", NULL);
            printf("[ctrl] kbd_scan queued behind the auto-recovery window\n");
        } else {
            if (s_kbd_phase == CTRL_KBD_FAILED) {
                s_kbd_phase = CTRL_KBD_DISCONNECTED;
                s_kbd_err_code[0] = '\0';
                s_kbd_err_msg[0] = '\0';
            }
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_event("kbd_scan_started", NULL);
            s_kbd_scan_pending = bt_start_scan(5, BT_SCAN_USER);
            if (!s_kbd_scan_pending) {
                ctrl_emit_event("kbd_scan_done", NULL);
            }
        }
        break;

    case CTRL_CMD_KBD_CONNECT: {
        uint8_t bda[6];
        const bt_scan_slot_t *slot;
        bt_scan_slot_t s;
        wh_link_target_t target;

        if (!ctrl_parse_mac(cmd->a, bda)) {
            ctrl_reply_err(cmd->id, "bad_args", "蓝牙地址格式无效");
            break;
        }
        slot = ctrl_find_scan_slot(bda);
        if (slot == NULL) {
            ctrl_reply_err(cmd->id, "not_found", "设备不在最近一次扫描结果中，请重新扫描");
            break;
        }
        s = *slot;
        snprintf(s_kbd_req_name, sizeof(s_kbd_req_name), "%s", s.name);
        ctrl_bda_str(s.bda, s_kbd_req_addr);
        s_kbd_req_rssi = s.rssi;
        if (!s.is_hid) {
            s_kbd_phase = CTRL_KBD_FAILED;
            snprintf(s_kbd_err_code, sizeof(s_kbd_err_code), "not_hid");
            snprintf(s_kbd_err_msg, sizeof(s_kbd_err_msg),
                     "该设备不是 HID 输入设备，无法作为键盘使用");
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_kbd_failed();
            break;
        }
        if (!g_bt_ready) {
            ctrl_reply_err(cmd->id, "error", "蓝牙未就绪");
            break;
        }
        if (g_bt_connected) {
            ctrl_reply_err(cmd->id, "error", "键盘已连接，请先断开");
            break;
        }
        if (g_bt_scanning) {
            ctrl_reply_err(cmd->id, "busy", "正在扫描 BLE 设备，请稍候再连接");
            break;
        }
        if (g_bt_open_busy) {
            ctrl_reply_err(cmd->id, "busy", "已有 BLE 连接尝试进行中，请稍候");
            break;
        }
        (void)bt_target_from_slot(&s, &target);
        bt_save_identity(target.bda, target.transport, target.addr_type,
                         target.name[0] ? target.name : s_kbd_req_name);
        if (!bt_connect_target(&target, now, "kbd_connect")) {
            ctrl_reply_err(cmd->id, "error", "无法发起 BLE 连接");
            s_kbd_phase = CTRL_KBD_FAILED;
            snprintf(s_kbd_err_code, sizeof(s_kbd_err_code), "error");
            snprintf(s_kbd_err_msg, sizeof(s_kbd_err_msg), "无法发起 BLE 连接");
            break;
        }
        s_kbd_phase = CTRL_KBD_CONNECTING;
        s_kbd_op_started_ms = now;
        s_kbd_err_code[0] = '\0';
        s_kbd_err_msg[0] = '\0';
        ctrl_reply_ok(cmd->id, NULL);
        {
            cJSON *d = cJSON_CreateObject();

            cJSON_AddStringToObject(d, "phase", "connecting");
            cJSON_AddStringToObject(d, "name", s_kbd_req_name);
            cJSON_AddStringToObject(d, "address", s_kbd_req_addr);
            ctrl_emit_event("kbd_status", d);
        }
        printf("[ctrl] kbd_connect %s \"%s\" (auto-recovery armed)\n", s_kbd_req_addr,
               s_kbd_req_name);
        break;
    }

    case CTRL_CMD_KBD_DISCONNECT:
    case CTRL_CMD_KBD_FORGET: {
        cJSON *d;

        /* A user-initiated disconnect/forget always cancels auto-recovery until
         * the user connects again (the intent survives a reboot). */
        wh_link_disarm(&g_bt_link);
        g_bt_user_scan_queued = false;
        save_bt_auto(false);
        if (g_hid_dev != NULL) {
            (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
        }
        if (cmd->kind == CTRL_CMD_KBD_FORGET) {
            clear_bt_target();
            g_bt_have_saved = false;
            g_bt_saved_name[0] = '\0';
            s_kbd_req_name[0] = '\0';
            s_kbd_req_addr[0] = '\0';
        }
        s_kbd_phase = CTRL_KBD_DISCONNECTED;
        s_kbd_err_code[0] = '\0';
        s_kbd_err_msg[0] = '\0';
        ctrl_reply_ok(cmd->id, NULL);
        d = cJSON_CreateObject();
        cJSON_AddStringToObject(d, "phase", "disconnected");
        ctrl_emit_event("kbd_status", d);
        printf("[ctrl] %s (auto-recovery cancelled)\n",
               cmd->kind == CTRL_CMD_KBD_FORGET ? "kbd_forget" : "kbd_disconnect");
        break;
    }

    case CTRL_CMD_HOST_PAIR: {
        uint8_t key[32];
        wh_disc_host d;
        int idx;
        cJSON *data;

        if (strlen(cmd->b) != 64 || wh_hex_decode(cmd->b, key, sizeof(key)) != 0) {
            wh_secure_zero(key, sizeof(key));
            ctrl_reply_err(cmd->id, "bad_psk", "PSK 必须为 64 位十六进制");
            break;
        }
        wh_secure_zero(key, sizeof(key));
        memset(&d, 0, sizeof(d));
        snprintf(d.ip, sizeof(d.ip), "%.15s", cmd->a);
        wh_disc_sanitize_name(cmd->c[0] ? cmd->c : cmd->a, d.name, sizeof(d.name));
        d.port = cmd->port != 0 ? cmd->port : 37650;
        d.bus = cmd->bus;
        d.enc = cmd->enc;
        idx = wh_hosts_upsert(&g_hosts, &d);
        if (idx < 0) {
            ctrl_reply_err(cmd->id, "table_full", "主机表已满（最多 8 台）");
            break;
        }
        if (wh_hosts_pair(&g_hosts, idx, cmd->b) != 0) {
            ctrl_reply_err(cmd->id, "bad_psk", "PSK 必须为 64 位十六进制");
            break;
        }
        save_hosts();
        s_host_auth_failed[idx] = false;
        s_host_err[idx][0] = '\0';
        data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "index", idx);
        cJSON_AddStringToObject(data, "name", g_hosts.hosts[idx].name);
        cJSON_AddStringToObject(data, "host", g_hosts.hosts[idx].ip);
        cJSON_AddNumberToObject(data, "port", g_hosts.hosts[idx].port);
        ctrl_reply_ok(cmd->id, data);
        printf("[ctrl] host_pair [%d] %s:%u name=%s enc=%u\n", idx, g_hosts.hosts[idx].ip,
               (unsigned)g_hosts.hosts[idx].port, g_hosts.hosts[idx].name, (unsigned)d.enc);
        break;
    }

    case CTRL_CMD_HOST_CONNECT: {
        int idx = cmd->index;
        wh_host_entry *e;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used ||
            !g_hosts.hosts[idx].psk_set) {
            ctrl_reply_err(cmd->id, "not_found", "主机不存在或未配对");
            break;
        }
        e = &g_hosts.hosts[idx];
        if (!wifi_is_connected()) {
            ctrl_reply_err(cmd->id, "offline", "Wi-Fi 未连接，无法连接主机");
            break;
        }
        if (g_conns[idx].connected) {
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_host_status(idx, "connected", e->name,
                                  g_conns[idx].have_rtt ? (int)g_conns[idx].last_rtt_ms : -1, NULL);
            break;
        }
        if (g_conns[idx].connecting) {
            /* Already being connected by the worker (or queued behind it). */
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_host_status(idx, "connecting", e->name, -1, NULL);
            break;
        }
        s_host_auth_failed[idx] = false;
        s_host_err[idx][0] = '\0';
        {
            int rc = session_connect_request(idx, true);

            if (rc == -2) {
                ctrl_reply_err(cmd->id, "busy", "另一个连接正在进行，请稍后重试");
                break;
            }
            if (rc != 0) {
                snprintf(s_host_err[idx], sizeof(s_host_err[idx]), "连接失败：%.60s",
                         g_last_host_connect_err[0] ? g_last_host_connect_err : "unknown error");
                ctrl_reply_err(cmd->id, "offline", s_host_err[idx]);
                break;
            }
        }
        ctrl_reply_ok(cmd->id, NULL);
        ctrl_emit_host_status(idx, "connecting", e->name, -1, NULL);
        break;
    }

    case CTRL_CMD_HOST_DISCONNECT: {
        int idx = cmd->index;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used) {
            ctrl_reply_err(cmd->id, "not_found", "主机不存在");
            break;
        }
        session_close_host(idx, true);
        ctrl_reply_ok(cmd->id, NULL);
        ctrl_emit_host_status(idx, "disconnected", g_hosts.hosts[idx].name, -1, NULL);
        break;
    }

    case CTRL_CMD_HOST_DELETE: {
        int idx = cmd->index;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used) {
            ctrl_reply_err(cmd->id, "not_found", "主机不存在");
            break;
        }
        session_close_host(idx, true);
        wh_hosts_remove(&g_hosts, idx);
        save_hosts();
        s_host_auth_failed[idx] = false;
        s_host_err[idx][0] = '\0';
        ctrl_reply_ok(cmd->id, NULL);
        printf("[ctrl] host_delete [%d]\n", idx);
        break;
    }

    case CTRL_CMD_HOST_SWAP: {
        int a = cmd->index;
        int b = cmd->to;

        if (a < 0 || a >= WH_MAX_HOSTS || b < 0 || b >= WH_MAX_HOSTS || a == b) {
            ctrl_reply_err(cmd->id, "bad_args", "槽位必须是两个不同的 0-7 索引");
            break;
        }
        if (!g_hosts.hosts[a].used || !g_hosts.hosts[a].psk_set ||
            !g_hosts.hosts[b].used || !g_hosts.hosts[b].psk_set) {
            ctrl_reply_err(cmd->id, "not_found", "只能调整已配对主机");
            break;
        }
        host_swap_slots(a, b);
        (void)wh_hosts_swap(&g_hosts, a, b);
        save_hosts();
        g_zone_candidate = -1;
        printf("[ctrl] host_swap [%d] <-> [%d] (active=%d)\n", a, b, g_hosts.active);
        ctrl_reply_ok(cmd->id, ctrl_build_snapshot(true, false));
        break;
    }

    case CTRL_CMD_USE: {
        int idx = cmd->index;
        wh_host_entry *e;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used ||
            !g_hosts.hosts[idx].psk_set) {
            ctrl_reply_err(cmd->id, "not_found", "主机不存在或未配对");
            break;
        }
        e = &g_hosts.hosts[idx];
        if (s_host_auth_failed[idx]) {
            ctrl_reply_err(cmd->id, "auth_failed", "认证失败：PSK 已轮换，需重新配对");
            break;
        }
        if (!g_conns[idx].connected) {
            ctrl_reply_err(cmd->id, "offline", "目标离线，需先重连");
            break;
        }
        ctrl_reply_ok(cmd->id, NULL);
        ctrl_emit_host_status(idx, "switching", e->name, -1, NULL);
        if (g_hosts.active != idx) {
            release_active_inputs();
            (void)wh_hosts_use(&g_hosts, idx);
            mark_hosts_dirty(now);
        }
        ctrl_emit_host_status(idx, "switched", e->name,
                              g_conns[idx].have_rtt ? (int)g_conns[idx].last_rtt_ms : -1, NULL);
        printf("[ctrl] use -> [%d] %s (instant switch)\n", idx, e->name);
        break;
    }

    case CTRL_CMD_OTA_CHECK:
    case CTRL_CMD_OTA_START: {
        const char *url = cmd->d[0] ? cmd->d : s_ota_url;
        esp_err_t e;
        wh_ota_status_t st;

        if (url[0] == '\0') {
            ctrl_reply_err(cmd->id, "no_url", "未配置更新地址（控制端请填写 manifest URL）");
            break;
        }
        if (cmd->kind == CTRL_CMD_OTA_START) {
            release_active_inputs();
            ota_hold_host_sessions();
            wh_link_disarm(&g_bt_link);
            if (g_hid_dev != NULL) {
                (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
            }
            /* Reply first, then let the main loop release BLE and start the
             * worker with a large contiguous heap. The App reconnects after
             * the device reboot and reads the persisted result. */
            snprintf(s_gatt_ota_url, sizeof(s_gatt_ota_url), "%s", url);
            s_gatt_ota_pending = true;
            s_ota_gatt_origin = true;
            s_ota_was_busy = false;
            s_gatt_ota_at = wh_port_now_ms() + 400;
            wh_ota_get_status(&st);
            ctrl_reply_ok(cmd->id, ota_status_json(&st));
            printf("[ctrl] ota_start queued; BLE will pause for download\n");
            break;
        } else {
            e = wh_ota_check(url);
        }
        wh_ota_get_status(&st);
        if (e != ESP_OK) {
            const char *code = ota_start_err(e);

            ctrl_reply_err(cmd->id, code,
                           e == ESP_ERR_NOT_ALLOWED
                               ? "禁止降级"
                               : (e == ESP_ERR_INVALID_STATE
                                      ? "升级正在进行中或没有可用的 OTA 分区"
                                      : (e == ESP_ERR_NOT_SUPPORTED
                                             ? "设备没有 OTA 分区，需要一次 USB 串口迁移"
                                             : "更新请求被拒绝（地址必须是 HTTPS）")));
            break;
        }
        ctrl_reply_ok(cmd->id, ota_status_json(&st));
        printf("[ctrl] %s requested: %.120s\n",
               cmd->kind == CTRL_CMD_OTA_START ? "ota_start" : "ota_check", url);
        break;
    }

    case CTRL_CMD_OTA_CANCEL: {
        esp_err_t e = wh_ota_cancel();
        wh_ota_status_t st;

        wh_ota_get_status(&st);
        if (e != ESP_OK) {
            ctrl_reply_err(cmd->id, "not_cancellable", "当前阶段不允许取消（仅检查/下载中可取消）");
            break;
        }
        ctrl_reply_ok(cmd->id, ota_status_json(&st));
        break;
    }

    case CTRL_CMD_OTA_STATUS: {
        wh_ota_status_t st;

        wh_ota_get_status(&st);
        ctrl_reply_ok(cmd->id, ota_status_json(&st));
        break;
    }

    case CTRL_CMD_DEVICE_REBOOT:
        ctrl_reply_ok(cmd->id, NULL);
        release_active_inputs();
        printf("[ctrl] device_reboot requested\n");
        hosts_flush();
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_restart();
        break;

    case CTRL_CMD_FACTORY_RESET: {
        esp_err_t nerr;

        ctrl_reply_ok(cmd->id, NULL);
        release_active_inputs();
        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            session_close_host(i, true);
        }
        printf("[ctrl] factory_reset requested: wiping NVS\n");
        vTaskDelay(pdMS_TO_TICKS(200));
        nerr = nvs_flash_erase();
        if (nerr != ESP_OK) {
            printf("[ctrl] nvs_flash_erase failed: %d\n", (int)nerr);
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        esp_restart();
        break;
    }

    default:
        break;
    }
}

/* ---- Control task: newline framing + blocking scans ---- */

static void ctrl_do_text_input(int32_t id, cJSON *args)
{
    const char *text = ctrl_arg_str(args, "text");
    size_t len = text != NULL ? strlen(text) : 0;
    size_t bad = 0;
    uint16_t codepoints = 0;
    int interval = WH_TEXT_INTERVAL_DEFAULT_MS;
    int rc;
    char msg[128];

    (void)ctrl_arg_int(args, "interval_ms", &interval);
    rc = wh_text_check_utf8(text, len, (uint16_t)interval, &bad, &codepoints);
    if (rc == WH_TEXT_ERR_EMPTY) {
        ctrl_reply_err(id, "text_empty", "请输入要发送的字符");
        return;
    }
    if (rc == WH_TEXT_ERR_LONG) {
        snprintf(msg, sizeof(msg), "单次最多 %u 个字符（%u UTF-8 字节），请由 App 分块发送",
                 (unsigned)WH_TEXT_MAX_CHARS, (unsigned)WH_TEXT_MAX_BYTES);
        ctrl_reply_err(id, "text_too_long", msg);
        return;
    }
    if (rc == WH_TEXT_ERR_INTERVAL) {
        snprintf(msg, sizeof(msg), "interval_ms 必须在 %u..%u 之间",
                 (unsigned)WH_TEXT_INTERVAL_MIN_MS, (unsigned)WH_TEXT_INTERVAL_MAX_MS);
        ctrl_reply_err(id, "text_bad_interval", msg);
        return;
    }
    if (rc == WH_TEXT_ERR_CHAR) {
        snprintf(msg, sizeof(msg), "位置 %u 的字节 0x%02X 不支持（控制字符、无效 UTF-8 或非 BMP 字符）",
                 (unsigned)bad, (unsigned)(unsigned char)text[bad]);
        ctrl_reply_err(id, "text_unsupported", msg);
        return;
    }
    if (s_text_running || s_text_q == NULL ||
        uxQueueMessagesWaiting(s_text_q) > 0) {
        ctrl_reply_err(id, "text_busy", "上一段文字仍在输入，请等待完成");
        return;
    }
    {
        ctrl_text_msg_t msg_in;
        cJSON *data = cJSON_CreateObject();

        memset(&msg_in, 0, sizeof(msg_in));
        msg_in.interval_ms = (uint16_t)interval;
        msg_in.len = (uint16_t)len;
        msg_in.codepoints = codepoints;
        memcpy(msg_in.text, text, len);
        if (xQueueSend(s_text_q, &msg_in, 0) != pdTRUE) {
            cJSON_Delete(data);
            ctrl_reply_err(id, "text_busy", "文字队列已满，请稍后重试");
            return;
        }
        cJSON_AddNumberToObject(data, "accepted", (double)codepoints);
        cJSON_AddNumberToObject(data, "bytes", (double)len);
        cJSON_AddNumberToObject(data, "interval_ms", (double)interval);
        ctrl_reply_ok(id, data);
        printf("[ctrl] text_input queued: %u char(s), %u bytes, interval=%u ms\n",
               (unsigned)codepoints, (unsigned)len, (unsigned)interval);
    }
}

static void ctrl_do_text_stop(int32_t id)
{
    s_text_stop_req = true;
    ctrl_reply_ok(id, NULL);
}

static void ctrl_handle_line(char *line)
{
    cJSON *root = cJSON_Parse(line);
    cJSON *jid;
    cJSON *jcmd;
    cJSON *args;
    int32_t id;
    const char *cmd;

    if (root == NULL) {
        printf("[ctrl] ignoring malformed JSON frame\n");
        return;
    }
    jid = cJSON_GetObjectItemCaseSensitive(root, "id");
    jcmd = cJSON_GetObjectItemCaseSensitive(root, "cmd");
    args = cJSON_GetObjectItemCaseSensitive(root, "args");
    id = (jid != NULL && cJSON_IsNumber(jid)) ? (int32_t)jid->valuedouble : 0;
    if (!cJSON_IsString(jcmd) || jcmd->valuestring == NULL || jcmd->valuestring[0] == '\0') {
        ctrl_reply_err(id, "bad_args", "缺少 cmd");
        cJSON_Delete(root);
        return;
    }
    cmd = jcmd->valuestring;
    if (strcmp(cmd, "wifi_scan") == 0) {
        ctrl_do_wifi_scan(id);
    } else if (strcmp(cmd, "host_scan") == 0) {
        ctrl_do_host_scan(id);
    } else if (strcmp(cmd, "text_input") == 0) {
        ctrl_do_text_input(id, args);
    } else if (strcmp(cmd, "text_stop") == 0) {
        ctrl_do_text_stop(id);
    } else {
        ctrl_cmd_msg_t msg;
        bool ok = true;
        const char *aerr = "bad_args";
        const char *amsg = "参数错误";

        memset(&msg, 0, sizeof(msg));
        msg.id = id;
        if (strcmp(cmd, "get_state") == 0) {
            msg.kind = CTRL_CMD_GET_STATE;
        } else if (strcmp(cmd, "wifi_connect") == 0) {
            const char *ssid = ctrl_arg_str(args, "ssid");
            const char *pass = ctrl_arg_str(args, "password");

            if (ssid == NULL || ssid[0] == '\0' || strlen(ssid) > 32) {
                amsg = "缺少 SSID 或 SSID 过长";
                ok = false;
            } else if (pass == NULL || strlen(pass) > 64) {
                amsg = "缺少 password 或密码过长";
                ok = false;
            } else {
                msg.kind = CTRL_CMD_WIFI_CONNECT;
                snprintf(msg.a, sizeof(msg.a), "%s", ssid);
                snprintf(msg.b, sizeof(msg.b), "%s", pass);
            }
        } else if (strcmp(cmd, "wifi_forget") == 0) {
            msg.kind = CTRL_CMD_WIFI_FORGET;
        } else if (strcmp(cmd, "kbd_scan") == 0) {
            msg.kind = CTRL_CMD_KBD_SCAN;
        } else if (strcmp(cmd, "kbd_connect") == 0) {
            const char *addr = ctrl_arg_str(args, "address");
            const char *name = ctrl_arg_str(args, "name");

            if (addr == NULL || addr[0] == '\0' || strlen(addr) > 21) {
                amsg = "缺少 address";
                ok = false;
            } else {
                msg.kind = CTRL_CMD_KBD_CONNECT;
                snprintf(msg.a, sizeof(msg.a), "%s", addr);
                if (name != NULL) {
                    snprintf(msg.c, sizeof(msg.c), "%s", name);
                }
            }
        } else if (strcmp(cmd, "kbd_disconnect") == 0) {
            msg.kind = CTRL_CMD_KBD_DISCONNECT;
        } else if (strcmp(cmd, "kbd_forget") == 0) {
            msg.kind = CTRL_CMD_KBD_FORGET;
        } else if (strcmp(cmd, "host_pair") == 0) {
            const char *host = ctrl_arg_str(args, "host");
            const char *psk = ctrl_arg_str(args, "psk");
            const char *name = ctrl_arg_str(args, "name");
            const char *bus = ctrl_arg_str(args, "bus");
            int port = 37650;

            (void)ctrl_arg_int(args, "port", &port);
            if (host == NULL || host[0] == '\0' || strlen(host) > 15) {
                amsg = "缺少主机地址";
                ok = false;
            } else if (psk == NULL || strlen(psk) != 64) {
                aerr = "bad_psk";
                amsg = "PSK 必须为 64 位十六进制";
                ok = false;
            } else if (port < 1 || port > 65535) {
                amsg = "端口必须是 1-65535";
                ok = false;
            } else {
                msg.kind = CTRL_CMD_HOST_PAIR;
                snprintf(msg.a, sizeof(msg.a), "%s", host);
                snprintf(msg.b, sizeof(msg.b), "%s", psk);
                if (name != NULL) {
                    snprintf(msg.c, sizeof(msg.c), "%s", name);
                }
                msg.port = (uint16_t)port;
                msg.bus = (bus != NULL && strcmp(bus, "usb") == 0) ? 1 : 0;
                msg.enc = ctrl_arg_bool(args, "enc", true) ? 1 : 0;
            }
        } else if (strcmp(cmd, "host_swap") == 0) {
            int from = -1;
            int to = -1;

            if (!ctrl_arg_int(args, "from", &from) || from < 0 || from >= WH_MAX_HOSTS ||
                !ctrl_arg_int(args, "to", &to) || to < 0 || to >= WH_MAX_HOSTS ||
                from == to) {
                amsg = "from/to 必须是两个不同的槽位（0-7）";
                ok = false;
            } else {
                msg.kind = CTRL_CMD_HOST_SWAP;
                msg.index = (int16_t)from;
                msg.to = (int16_t)to;
            }
        } else if (strcmp(cmd, "host_connect") == 0 || strcmp(cmd, "host_disconnect") == 0 ||
                   strcmp(cmd, "host_delete") == 0 || strcmp(cmd, "use") == 0) {
            int index = -1;

            if (!ctrl_arg_int(args, "index", &index) || index < 0 || index >= WH_MAX_HOSTS) {
                amsg = "index 必须是 0-7";
                ok = false;
            } else {
                if (strcmp(cmd, "host_connect") == 0) {
                    msg.kind = CTRL_CMD_HOST_CONNECT;
                } else if (strcmp(cmd, "host_disconnect") == 0) {
                    msg.kind = CTRL_CMD_HOST_DISCONNECT;
                } else if (strcmp(cmd, "host_delete") == 0) {
                    msg.kind = CTRL_CMD_HOST_DELETE;
                } else {
                    msg.kind = CTRL_CMD_USE;
                }
                msg.index = (int16_t)index;
            }
        } else if (strcmp(cmd, "ota_check") == 0 || strcmp(cmd, "ota_start") == 0) {
            const char *url = ctrl_arg_str(args, "url");

            if (ctrl_arg_bool(args, "allow_downgrade", false)) {
                ctrl_reply_err(id, "downgrade_blocked",
                               "控制端不允许降级；如确需恢复，请在串口控制台使用 ota force");
                cJSON_Delete(root);
                return;
            }
            if (url != NULL && url[0] != '\0' && strlen(url) >= WH_OTA_URL_LEN) {
                amsg = "更新地址过长";
                ok = false;
            } else {
                msg.kind = strcmp(cmd, "ota_check") == 0 ? CTRL_CMD_OTA_CHECK
                                                          : CTRL_CMD_OTA_START;
                if (url != NULL) {
                    snprintf(msg.d, sizeof(msg.d), "%s", url);
                }
            }
        } else if (strcmp(cmd, "ota_cancel") == 0) {
            msg.kind = CTRL_CMD_OTA_CANCEL;
        } else if (strcmp(cmd, "ota_status") == 0) {
            msg.kind = CTRL_CMD_OTA_STATUS;
        } else if (strcmp(cmd, "device_reboot") == 0) {
            msg.kind = CTRL_CMD_DEVICE_REBOOT;
        } else if (strcmp(cmd, "factory_reset") == 0) {
            msg.kind = CTRL_CMD_FACTORY_RESET;
        } else {
            ctrl_reply_err(id, "unknown_cmd", "未知命令");
            cJSON_Delete(root);
            return;
        }
        if (!ok) {
            ctrl_reply_err(id, aerr, amsg);
        } else if (s_ctrl_cmd_q == NULL ||
                   xQueueSend(s_ctrl_cmd_q, &msg, pdMS_TO_TICKS(300)) != pdTRUE) {
            ctrl_reply_err(id, "busy", "命令队列已满，请稍后再试");
        }
    }
    cJSON_Delete(root);
}

static void ctrl_task(void *arg)
{
    static char line[WH_CTRL_LINE_MAX];
    size_t len = 0;

    (void)arg;
    for (;;) {
        uint8_t ch;

        if (wh_gatts_read_byte(&ch, 200) != 1) {
            if (!wh_gatts_connected()) {
                len = 0;
            }
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            if (len > 0) {
                line[len] = '\0';
                ctrl_handle_line(line);
                len = 0;
            }
        } else if (len + 1 < sizeof(line)) {
            line[len++] = (char)ch;
        } else {
            len = 0; /* overlong frame: drop until the next newline */
        }
    }
}

/* ---- Main-loop hooks ---- */

static void ctrl_poll_disc(void)
{
    wh_disc_host d;

    if (s_ctrl_disc_q == NULL) {
        return;
    }
    while (xQueueReceive(s_ctrl_disc_q, &d, 0) == pdTRUE) {
        cJSON *it;
        bool is_new;
        int idx;

        if (d.ip[0] == '\0') {
            ctrl_emit_event("host_scan_done", NULL);
            continue;
        }
        is_new = wh_hosts_find(&g_hosts, d.ip, d.port) < 0;
        idx = wh_hosts_upsert(&g_hosts, &d);
        if (idx < 0) {
            printf("[scan] host table full; ignoring %s\n", d.ip);
            continue;
        }
        save_hosts();
        printf("[scan] %s host[%d] %s:%u name=%s bus=%s enc=%u\n", is_new ? "NEW" : "upd", idx,
               d.ip, (unsigned)d.port, g_hosts.hosts[idx].name, host_bus_str(d.bus),
               (unsigned)d.enc);
        it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "name", g_hosts.hosts[idx].name);
        cJSON_AddStringToObject(it, "host", d.ip);
        cJSON_AddNumberToObject(it, "port", d.port);
        cJSON_AddStringToObject(it, "bus", host_bus_str(d.bus));
        cJSON_AddBoolToObject(it, "enc", d.enc != 0);
        ctrl_emit_event("host_scan_item", it);
    }
}

static void ctrl_poll(void)
{
    ctrl_cmd_msg_t cmd;

    if (s_ctrl_cmd_q != NULL) {
        while (xQueueReceive(s_ctrl_cmd_q, &cmd, 0) == pdTRUE) {
            ctrl_handle_cmd(&cmd, wh_port_now_ms());
        }
    }
    ctrl_poll_disc();
}

static void ctrl_tick(uint64_t now)
{
    if (now - s_ctrl_last_tick_ms < WH_CTRL_TICK_MS) {
        return;
    }
    s_ctrl_last_tick_ms = now;
    ctrl_tick_wifi(now);
    ctrl_tick_kbd(now);
    ctrl_tick_hosts();
    ctrl_check_state(false, now);
}

static void ctrl_start(void)
{
    char ssid[33];
    char pass[65];
    bool prov;

    s_ctrl_cmd_q = xQueueCreate(WH_CTRL_CMD_DEPTH, sizeof(ctrl_cmd_msg_t));
    s_ctrl_disc_q = xQueueCreate(WH_CTRL_DISC_DEPTH, sizeof(wh_disc_host));
    s_text_q = xQueueCreate(2, sizeof(ctrl_text_msg_t));
    if (s_ctrl_cmd_q == NULL || s_ctrl_disc_q == NULL || s_text_q == NULL) {
        printf("[ctrl] queue allocation failed; control terminal disabled\n");
        return;
    }
    if (xTaskCreate(ctrl_task, "wh_ctrl", 6144, NULL, 4, NULL) != pdPASS) {
        printf("[ctrl] task creation failed; control terminal disabled\n");
        return;
    }
    s_ctrl_ready = true;
    s_ctrl_state_last[0] = '\0';
    s_ctrl_last_tick_ms = 0;
    s_last_state_ms = 0;
    memset(s_last_rtt_sent, 0, sizeof(s_last_rtt_sent));
    prov = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));
    wh_secure_zero(pass, sizeof(pass));
    if (wifi_is_connected()) {
        s_wifi_phase = CTRL_WIFI_CONNECTED;
    } else if (prov) {
        s_wifi_phase = CTRL_WIFI_CONNECTING;
        s_wifi_connecting = true;
        s_wifi_op_started_ms = wh_port_now_ms();
    } else {
        s_wifi_phase = CTRL_WIFI_UNPROVISIONED;
    }
    if (g_bt_connected) {
        s_kbd_phase = CTRL_KBD_CONNECTED;
        snprintf(s_kbd_req_name, sizeof(s_kbd_req_name), "%s",
                 g_bt_conn_name[0] ? g_bt_conn_name : "BLE Keyboard");
        if (g_bt_conn_bda_valid) {
            ctrl_bda_str(g_bt_conn_bda, s_kbd_req_addr);
        }
    } else {
        s_kbd_phase = CTRL_KBD_DISCONNECTED;
    }
}

/* ------------------------------------------------------------------------- */
/* Serial console                                                            */
/* ------------------------------------------------------------------------- */

#define UART_CONSOLE UART_NUM_0
#define WH_LINE_MAX 512

static void print_hosts(void)
{
    int n = wh_hosts_count(&g_hosts);

    printf("[hosts] %d/%d slots used, active=%d\n", n, WH_MAX_HOSTS, g_hosts.active);
    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        const wh_host_entry *e = &g_hosts.hosts[i];

        if (!e->used) {
            continue;
        }
        printf("[host] [%d]%s %s:%u name=%s bus=%s enc=%u psk=%s connected=%s\n",
               i, i == g_hosts.active ? "*" : " ", e->ip, (unsigned)e->port, e->name,
               host_bus_str(e->bus), (unsigned)e->enc, e->psk_set ? "paired" : "unpaired",
               g_conns[i].connected ? "yes" : "no");
    }
}

static void print_status(void)
{
    char ip[20];
    char ssid[33];
    char pass[65];
    bool have_ssid = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));
    int idx = g_hosts.active;

    wh_secure_zero(pass, sizeof(pass));
    printf("[status] uptime=%llu ms\n", (unsigned long long)wh_port_now_ms());
    {
        wh_ota_status_t ost;

        wh_ota_get_status(&ost);
        printf("[status] heap: free=%u min=%u largest=%u\n",
               (unsigned)esp_get_free_heap_size(),
               (unsigned)esp_get_minimum_free_heap_size(),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
        printf("[status] ota: fw=%s build=%s hw=%s slot=%s boot=%s state=%s capable=%s\n",
               wh_ota_current_version(), wh_ota_current_build(), CONFIG_WH_HW_VERSION,
               ost.running_partition, ost.boot_partition, wh_ota_state_str(ost.state),
               ost.capable ? "yes" : "no");
    }
    printf("[status] wifi: %s%s%s ssid=%s ip=%s\n", wifi_is_connected() ? "connected" : "disconnected",
           have_ssid ? "" : " (no credentials; use: wifi <ssid> <pass>)",
           "", have_ssid ? ssid : "-", wifi_ip_string(ip, sizeof(ip)) ? ip : "-");
    printf("[status] bluetooth: %s%s%s%s\n", g_bt_ready ? "ready (BLE)" : "disabled",
           g_bt_connected ? ", keyboard=connected" : ", keyboard=disconnected",
           g_bt_scanning ? ", scanning" : "", g_bt_have_saved ? "" : ", no saved keyboard");
    {
        char addr[18] = "none";
        uint32_t next_ms = 0;

        if (g_bt_have_saved) {
            snprintf(addr, sizeof(addr), "%02x:%02x:%02x:%02x:%02x:%02x",
                     g_bt_saved_bda[0], g_bt_saved_bda[1], g_bt_saved_bda[2],
                     g_bt_saved_bda[3], g_bt_saved_bda[4], g_bt_saved_bda[5]);
        }
        if (g_bt_link.state == WH_LINK_WAITING && g_bt_link.next_scan_ms > wh_port_now_ms()) {
            next_ms = (uint32_t)(g_bt_link.next_scan_ms - wh_port_now_ms());
        }
        printf("[status] ble link: state=%s auto=%s target=%s type=%u transport=%u "
               "attempts=%u backoff=%u ms next_scan=%u ms recovered=%u bonds=%d\n",
               wh_link_state_str(g_bt_link.state),
               wh_link_auto_enabled(&g_bt_link) ? "on" : "off", addr,
               (unsigned)g_bt_saved_at, (unsigned)g_bt_saved_tr,
               (unsigned)g_bt_link.attempts, (unsigned)g_bt_link.backoff_ms,
               (unsigned)next_ms, (unsigned)g_bt_link.recovered, bt_bond_count());
        if (g_bt_have_saved) {
            uint8_t id_bda[6];
            uint8_t id_type = g_bt_saved_at;

            if (bt_bond_identity(g_bt_saved_bda, id_bda, &id_type)) {
                printf("[status] ble identity: target is bonded -> identity "
                       "%02x:%02x:%02x:%02x:%02x:%02x type=%u (RPA-resolution safe)\n",
                       id_bda[0], id_bda[1], id_bda[2], id_bda[3], id_bda[4], id_bda[5],
                       (unsigned)bt_connectable_addr_type(id_type));
            } else {
                printf("[status] ble identity: target has no bond entry; recovery matches the "
                       "exact address only (re-pair if the keyboard rotates its address)\n");
            }
        }
        if (g_bt_link.last_disconnect_ms != 0) {
            printf("[status] ble last drop: reason=0x%02x (%s) at uptime=%llu ms; last "
                   "recovery=%llu ms (%u attempt(s))\n",
                   (unsigned)g_bt_link.last_disconnect_reason,
                   bt_disconnect_reason_str(g_bt_link.last_disconnect_reason),
                   (unsigned long long)g_bt_link.last_disconnect_ms,
                   (unsigned long long)g_bt_link.last_recovery_ms,
                   (unsigned)g_bt_link.last_recovery_attempts);
        }
        printf("[status] ble recovery scan overhead: %u window(s), %llu ms radio while idle\n",
               (unsigned)g_bt_link.scan_windows,
               (unsigned long long)g_bt_link.scan_radio_ms);
    }
    if (idx >= 0 && idx < WH_MAX_HOSTS && g_hosts.hosts[idx].used) {
        const wh_host_entry *e = &g_hosts.hosts[idx];
        host_conn *hc = &g_conns[idx];

        printf("[status] active host [%d] %s:%u name=%s paired=%s\n", idx, e->ip,
               (unsigned)e->port, e->name, e->psk_set ? "yes" : "no");
        printf("[status] active session: %s%s rtt=%s frames_tx=%llu rx=%llu reconnects=%u led=0x%02x\n",
               hc->connected ? "connected" : "disconnected",
               hc->connected ? (hc->sess.encrypted ? " (ChaCha20-Poly1305)" : " (plaintext v1)") : "",
               hc->have_rtt ? "yes" : "-",
               (unsigned long long)hc->sess.frames_tx, (unsigned long long)hc->sess.frames_rx,
               (unsigned)hc->reconnects, (unsigned)g_last_led);
        if (hc->have_rtt) {
            printf("[status] last PONG rtt=%u ms\n", (unsigned)hc->last_rtt_ms);
        }
    } else {
        printf("[status] active host: none\n");
    }
    printf("[status] connected hosts:");
    {
        int any = 0;

        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            if (g_conns[i].connected) {
                printf(" [%d]%s(%s)", i, i == g_hosts.active ? "*" : "",
                       g_conns[i].sess.encrypted ? "encrypted" : "plaintext");
                any = 1;
            }
        }
        if (!any) {
            printf(" none");
        }
        printf("\n");
    }
    printf("[status] dropped_inputs=%u reconnects=%u led=0x%02x bt_input_reports=%lu\n",
           (unsigned)g_dropped_keys, (unsigned)g_reconnects, (unsigned)g_last_led,
           (unsigned long)g_bt_frames);
    printf("[status] pc->esp switch intents: accepted=%u (zone=%u, samples=%u) rejected=%u "
           "(udp %u)%s\n",
           (unsigned)g_switch_accepted, (unsigned)g_zone_accepted,
           (unsigned)g_zone_samples, (unsigned)g_switch_rejected, WH_SWITCH_PORT,
           g_switch_fd < 0 ? " listener disabled" : "");
}

static void print_help(void)
{
    printf("wifi-hid ESP32-C3 BLE controller commands:\n"
           "  wifi <ssid> <pass>    join Wi-Fi (saved to NVS)   | wifi = show\n"
           "  scan [ip]             UDP discover wifi-hid bridges (default broadcast)\n"
           "  ota status|cancel|check|start|url <https>|force <https>  OTA firmware update\n"
           "  list                  list known hosts and pairing state\n"
           "  pair <idx> <pskhex>   save 64-hex PSK for a discovered host\n"
           "  use <idx>             switch active target (instant; other sessions stay connected)\n"
           "  connect [idx]         connect a host without switching (default: active)\n"
           "  disconnect [idx]      close a host session (default: active)\n"
           "  status                Wi-Fi / Bluetooth / sessions summary\n"
           "  ctrl                  BLE GATT control terminal (wifihid-ctrl) status\n"
           "  ping                  send one PING on the active session\n"
           "  bt scan [sec]         scan for Bluetooth LE (BLE) HID keyboards\n"
           "  bt open <idx>         connect to keyboard from the last scan (arms auto-recovery)\n"
           "  bt disconnect         disconnect and cancel auto-recovery\n"
           "  bt forget             forget the saved keyboard and its auto intent\n"
           "  bt auto [on|off]      show / enable / disable background auto-recovery\n"
           "  bt drop               drop the live link but keep auto-recovery on (test hook)\n"
           "  key <hex16>           send a raw 8-byte boot keyboard report (debug)\n"
           "  keyhold <hex16>       press without releasing (stuck-key release test)\n"
           "  mouse <dx> <dy> [buttons] [wheel] [hwheel]  send a mouse report (debug)\n"
           "  help                  this text\n");
}

static int split_args(char *line, char **argv, int max_args)
{
    int argc = 0;
    char *p = line;

    while (*p != '\0' && argc < max_args) {
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        argv[argc++] = p;
        while (*p != '\0' && *p != ' ' && *p != '\t') {
            p++;
        }
        if (*p != '\0') {
            *p++ = '\0';
        }
    }
    return argc;
}

static void handle_command(char *line)
{
    char *argv[12];
    int argc = split_args(line, argv, 12);

    if (argc == 0) {
        return;
    }
    if (strcmp(argv[0], "help") == 0 || strcmp(argv[0], "?") == 0) {
        print_help();
    } else if (strcmp(argv[0], "wifi") == 0) {
        if (argc >= 3) {
            char ssid[33];
            char pass[65];

            snprintf(ssid, sizeof(ssid), "%s", argv[1]);
            snprintf(pass, sizeof(pass), "%s", argv[2]);
            save_wifi_creds(ssid, pass);
            if (wifi_apply(ssid, pass) == ESP_OK) {
                printf("[wifi] connecting to \"%s\" (saved)\n", ssid);
            } else {
                printf("[wifi] failed to apply credentials\n");
            }
            wh_secure_zero(pass, sizeof(pass));
        } else {
            char ip[20];
            char ssid[33];
            char pass[65];
            bool have = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));

            wh_secure_zero(pass, sizeof(pass));
            printf("[wifi] %s ssid=%s ip=%s\n", wifi_is_connected() ? "connected" : "disconnected",
                   have ? ssid : "(not configured)", wifi_ip_string(ip, sizeof(ip)) ? ip : "-");
        }
    } else if (strcmp(argv[0], "scan") == 0) {
        const char *target = argc >= 2 ? argv[1] : NULL;
        int tmo = argc >= 3 ? atoi(argv[2]) : 1800;

        (void)discovery_scan(tmo, target);
    } else if (strcmp(argv[0], "list") == 0) {
        print_hosts();
    } else if (strcmp(argv[0], "pair") == 0) {
        if (argc < 3) {
            printf("usage: pair <idx> <64-hex-psk>\n");
        } else {
            int idx = atoi(argv[1]);
            uint8_t key[32];

            if (strlen(argv[2]) != 64 || wh_hex_decode(argv[2], key, sizeof(key)) != 0) {
                printf("[pair] PSK must be exactly 64 hex characters\n");
            } else if (wh_hosts_pair(&g_hosts, idx, argv[2]) != 0) {
                printf("[pair] no host in slot %d\n", idx);
            } else {
                save_hosts();
                printf("[pair] host[%d] paired\n", idx);
            }
            wh_secure_zero(key, sizeof(key));
        }
    } else if (strcmp(argv[0], "use") == 0) {
        int idx = argc >= 2 ? atoi(argv[1]) : -1;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used) {
            printf("[use] no host in slot %d\n", idx);
        } else if (!g_hosts.hosts[idx].psk_set) {
            printf("[use] host[%d] is not paired yet: pair %d <64-hex-psk>\n", idx, idx);
        } else if (idx == g_hosts.active) {
            printf("[use] host[%d] is already active%s\n", idx,
                   g_conns[idx].connected ? "" : " (connecting...)");
            if (!g_conns[idx].connected) {
                g_conns[idx].last_reconnect_ms = 0;
                (void)session_connect_request(idx, false);
            }
        } else {
            int old = g_hosts.active;

            if (old >= 0 && old < WH_MAX_HOSTS) {
                /* release keyboard keys + mouse buttons on the old host, but
                 * keep its session alive so switching back is instant. */
                release_active_inputs();
            }
            (void)wh_hosts_use(&g_hosts, idx);
            mark_hosts_dirty(wh_port_now_ms());
            if (g_conns[idx].connected) {
                printf("[use] active host -> [%d] %s (already connected; instant switch)\n",
                       idx, g_hosts.hosts[idx].name);
            } else {
                printf("[use] active host -> [%d] %s (connecting...)\n", idx, g_hosts.hosts[idx].name);
                g_conns[idx].last_reconnect_ms = 0;
                (void)session_connect_request(idx, false);
            }
        }
    } else if (strcmp(argv[0], "connect") == 0) {
        int idx = argc >= 2 ? atoi(argv[1]) : g_hosts.active;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used) {
            printf("[connect] no host in slot %d\n", idx);
        } else if (g_conns[idx].connected) {
            printf("[host] host[%d] already connected\n", idx);
        } else if (session_connect_request(idx, false) != 0) {
            printf("[connect] %s\n", g_last_host_connect_err);
        }
    } else if (strcmp(argv[0], "disconnect") == 0) {
        int idx = argc >= 2 ? atoi(argv[1]) : g_hosts.active;

        if (idx < 0 || idx >= WH_MAX_HOSTS) {
            printf("[disconnect] no host in slot %d\n", idx);
        } else {
            session_close_host(idx, true);
            printf("[host] host[%d] disconnected (other sessions untouched)\n", idx);
        }
    } else if (strcmp(argv[0], "status") == 0) {
        print_status();
    } else if (strcmp(argv[0], "ping") == 0) {
        char err[128];
        int a = g_hosts.active;

        if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
            printf("[host] active host is not connected\n");
        } else if (wh_session_send_ping(&g_conns[a].sess, (uint64_t)wh_port_now_ms(), err,
                                        sizeof(err)) != 0) {
            printf("[host] ping failed: %s\n", err);
            session_close_host(a, false);
        } else {
            printf("[host] PING queued on host[%d]\n", a);
        }
    } else if (strcmp(argv[0], "bt") == 0) {
        if (argc >= 2 && strcmp(argv[1], "scan") == 0) {
            (void)bt_start_scan(argc >= 3 ? (uint32_t)atoi(argv[2]) : 5, BT_SCAN_USER);
        } else if (argc >= 3 && strcmp(argv[1], "open") == 0) {
            bt_open_slot(atoi(argv[2]));
        } else if (argc >= 2 && strcmp(argv[1], "disconnect") == 0) {
            wh_link_disarm(&g_bt_link);
            g_bt_user_scan_queued = false;
            save_bt_auto(false);
            if (g_hid_dev != NULL) {
                (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
            }
            printf("[bt] disconnected; auto-recovery cancelled (bt auto on to re-arm)\n");
        } else if (argc >= 2 && strcmp(argv[1], "drop") == 0) {
            if (g_hid_dev == NULL) {
                printf("[bt] no live keyboard link to drop\n");
            } else {
                printf("[bt] dropping the live link to exercise auto-recovery (intent stays on)\n");
                (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
            }
        } else if (argc >= 2 && strcmp(argv[1], "forget") == 0) {
            wh_link_disarm(&g_bt_link);
            g_bt_user_scan_queued = false;
            if (g_hid_dev != NULL) {
                (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
            }
            clear_bt_target();
            g_bt_have_saved = false;
            g_bt_saved_name[0] = '\0';
            s_kbd_req_name[0] = '\0';
            s_kbd_req_addr[0] = '\0';
            printf("[bt] saved keyboard forgotten (use \"bt scan\" + \"bt open <idx>\")\n");
        } else if (argc >= 2 && strcmp(argv[1], "auto") == 0) {
            if (argc >= 3 && strcmp(argv[2], "on") == 0) {
                if (!g_bt_have_saved) {
                    printf("[bt] no saved keyboard; run bt scan + bt open first\n");
                } else {
                    wh_link_target_t t;
                    uint64_t now = wh_port_now_ms();

                    memset(&t, 0, sizeof(t));
                    memcpy(t.bda, g_bt_saved_bda, 6);
                    t.addr_type = g_bt_saved_at;
                    t.transport = g_bt_saved_tr;
                    t.valid = true;
                    snprintf(t.name, sizeof(t.name), "%s", g_bt_saved_name);
                    save_bt_auto(true);
                    wh_link_arm(&g_bt_link, &t, now);
                    printf("[bt] auto-recovery on; state=%s\n",
                           wh_link_state_str(g_bt_link.state));
                }
            } else if (argc >= 3 && strcmp(argv[2], "off") == 0) {
                wh_link_disarm(&g_bt_link);
                save_bt_auto(false);
                printf("[bt] auto-recovery off\n");
            } else {
                char addr[18] = "none";

                if (g_bt_have_saved) {
                    snprintf(addr, sizeof(addr), "%02x:%02x:%02x:%02x:%02x:%02x",
                             g_bt_saved_bda[0], g_bt_saved_bda[1], g_bt_saved_bda[2],
                             g_bt_saved_bda[3], g_bt_saved_bda[4], g_bt_saved_bda[5]);
                }
                printf("[bt] auto=%s target=%s type=%u transport=%u state=%s attempts=%u "
                       "backoff=%u ms\n",
                       wh_link_auto_enabled(&g_bt_link) ? "on" : "off", addr,
                       (unsigned)g_bt_saved_at, (unsigned)g_bt_saved_tr,
                       wh_link_state_str(g_bt_link.state), (unsigned)g_bt_link.attempts,
                       (unsigned)g_bt_link.backoff_ms);
            }
        } else {
            printf("[bt] usage: bt scan [sec] | bt open <idx> | bt disconnect | bt forget | "
                   "bt auto [on|off]\n");
        }
    } else if (strcmp(argv[0], "keyhold") == 0) {
        uint8_t report[8];

        if (argc < 2 || strlen(argv[1]) != 16 || wh_hex_decode(argv[1], report, 8) != 0) {
            printf("usage: keyhold <16 hex chars>  (press and DO NOT release)\n");
        } else {
            report[1] = 0;
            if (session_send_kbd_active(report) == 0) {
                printf("[key] held %s (no release; send key 0000000000000000 to release)\n",
                       argv[1]);
            } else {
                printf("[key] not sent (no active/connected session)\n");
            }
        }
    } else if (strcmp(argv[0], "key") == 0) {
        uint8_t report[8];

        if (argc < 2 || strlen(argv[1]) != 16 || wh_hex_decode(argv[1], report, 8) != 0) {
            printf("usage: key <16 hex chars = 8-byte boot report>\n");
        } else {
            report[1] = 0;
            if (session_send_kbd_active(report) == 0) {
                uint8_t zero[8];

                vTaskDelay(pdMS_TO_TICKS(30));
                wh_kbd_zero(zero);
                (void)session_send_kbd_active(zero);
                printf("[key] sent %s then release\n", argv[1]);
            } else {
                printf("[key] not sent (no active/connected session)\n");
            }
        }
    } else if (strcmp(argv[0], "mouse") == 0) {
        int dx, dy, buttons = 0, wheel = 0, hwheel = 0;
        uint8_t m[7];
        int16_t dx16, dy16;

        if (argc < 3) {
            printf("usage: mouse <dx> <dy> [buttons] [wheel] [hwheel]\n");
        } else {
            dx = atoi(argv[1]);
            dy = atoi(argv[2]);
            if (argc >= 4) {
                buttons = atoi(argv[3]) & 0x1F;
            }
            if (argc >= 5) {
                wheel = atoi(argv[4]);
                if (wheel > 127) wheel = 127;
                if (wheel < -127) wheel = -127;
            }
            if (argc >= 6) {
                hwheel = atoi(argv[5]);
                if (hwheel > 127) hwheel = 127;
                if (hwheel < -127) hwheel = -127;
            }
            if (dx > 32767) dx = 32767;
            if (dx < -32767) dx = -32767;
            if (dy > 32767) dy = 32767;
            if (dy < -32767) dy = -32767;
            dx16 = (int16_t)dx;
            dy16 = (int16_t)dy;
            m[0] = (uint8_t)buttons;
            m[1] = (uint8_t)(dx16 & 0xFF);
            m[2] = (uint8_t)((dx16 >> 8) & 0xFF);
            m[3] = (uint8_t)(dy16 & 0xFF);
            m[4] = (uint8_t)((dy16 >> 8) & 0xFF);
            m[5] = (uint8_t)(int8_t)wheel;
            m[6] = (uint8_t)(int8_t)hwheel;
            if (session_send_mouse_active(m) == 0) {
                if (buttons != 0) {
                    vTaskDelay(pdMS_TO_TICKS(30));
                    (void)session_send_mouse_active(g_zero_mouse);
                }
                printf("[mouse] sent dx=%d dy=%d buttons=0x%02x wheel=%d hwheel=%d\n",
                       dx, dy, (unsigned)(buttons & 0x1F), wheel, hwheel);
            } else {
                printf("[mouse] not sent (no active/connected session)\n");
            }
        }
    } else if (strcmp(argv[0], "ctrl") == 0) {
        printf("[ctrl] GATT control terminal (wifihid-ctrl): %s, mtu=%u\n",
               wh_gatts_connected() ? "connected" : "advertising / waiting",
               (unsigned)wh_gatts_mtu());
    } else if (strcmp(argv[0], "ota") == 0) {
        wh_ota_status_t st;

        wh_ota_get_status(&st);
        if (argc < 2 || strcmp(argv[1], "status") == 0) {
            printf("[ota] state=%s current=%s target=%s slot=%s boot=%s capable=%s "
                   "progress=%u%% (%llu/%llu) attempt=%u\n",
                   wh_ota_state_str(st.state), st.current_version, st.target_version,
                   st.running_partition, st.boot_partition, st.capable ? "yes" : "no",
                   (unsigned)st.percent, (unsigned long long)st.done_bytes,
                   (unsigned long long)st.total_bytes, (unsigned)st.attempt);
            if (st.error_code[0]) {
                printf("[ota] last error: %s (%s)\n", st.error_code, st.error_message);
            }
            printf("[ota] usage: ota status | ota cancel | ota url <https://...> | "
                   "ota check <url> | ota start <url> | ota force <url> (recovery downgrade)\n");
        } else if (strcmp(argv[1], "clear") == 0) {
            printf("[ota] clear result -> %s\n",
                   esp_err_to_name(wh_ota_clear_result()));
        } else if (strcmp(argv[1], "cancel") == 0) {
            if (wh_ota_cancel() == ESP_OK) {
                printf("[ota] cancel requested\n");
            } else {
                printf("[ota] cannot cancel in state %s\n", wh_ota_state_str(st.state));
            }
        } else if (strcmp(argv[1], "url") == 0) {
            if (argc < 3 || strncmp(argv[2], "https://", 8) != 0) {
                printf("[ota] usage: ota url <https://manifest>\n");
            } else {
                ota_save_url(argv[2]);
                printf("[ota] manifest URL saved\n");
            }
        } else if (strcmp(argv[1], "check") == 0 || strcmp(argv[1], "start") == 0) {
            const char *url = argc >= 3 ? argv[2] : s_ota_url;
            esp_err_t e;

            if (url[0] == '\0') {
                printf("[ota] no manifest URL: use \"ota url <https://...>\"\n");
            } else {
                if (strcmp(argv[1], "start") == 0) {
                    release_active_inputs();
                    ota_hold_host_sessions();
                    bt_suspend_for_ota();
                }
                e = strcmp(argv[1], "check") == 0 ? wh_ota_check(url)
                                                  : wh_ota_start(url, false);
                printf("[ota] %s -> %s\n", argv[1], esp_err_to_name(e));
            }
        } else if (strcmp(argv[1], "force") == 0) {
            if (argc < 3 || strncmp(argv[2], "https://", 8) != 0) {
                printf("[ota] usage: ota force <https://manifest>  (authorised recovery only)\n");
            } else {
                release_active_inputs();
                ota_hold_host_sessions();
                bt_suspend_for_ota();
                printf("[ota] forced (downgrade-allowed) update -> %s\n",
                       esp_err_to_name(wh_ota_start(argv[2], true)));
            }
        } else {
            printf("[ota] unknown subcommand \"%s\"\n", argv[1]);
        }
    } else if (strcmp(argv[0], "mem") == 0) {
        nvs_stats_t nvs_stats;

        nvs_get_stats(NULL, &nvs_stats);
        printf("[mem] free=%u min=%u largest=%u stack_hw=%u nvs used=%u free=%u total=%u\n",
               (unsigned)esp_get_free_heap_size(),
               (unsigned)esp_get_minimum_free_heap_size(),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
               (unsigned)uxTaskGetStackHighWaterMark(NULL),
               (unsigned)nvs_stats.used_entries, (unsigned)nvs_stats.free_entries,
               (unsigned)nvs_stats.total_entries);
    } else if (strcmp(argv[0], "reboot") == 0) {
        printf("[sys] restarting\n");
        hosts_flush();
        esp_restart();
    } else {
        printf("unknown command \"%s\" (type help)\n", argv[0]);
    }
    printf("wh> ");
}

static void console_feed_byte(uint8_t ch)
{
    static char line[WH_LINE_MAX];
    static size_t len;

    if (ch == '\r' || ch == '\n') {
        if (len > 0) {
            line[len] = '\0';
            len = 0;
            handle_command(line);
        }
    } else if (ch == 0x08 || ch == 0x7F) {
        if (len > 0) {
            len--;
        }
    } else if (len + 1 < sizeof(line)) {
        line[len++] = (char)ch;
    }
}

/* Accepts serial commands from both console paths on the ESP32-C3:
 *   - UART0 (GPIO20/21) on boards with a USB-UART bridge (DevKitM-1 etc.)
 *   - native USB Serial/JTAG on boards wired directly to GPIO18/19
 * Console output is mirrored to both by CONFIG_ESP_CONSOLE_UART_DEFAULT +
 * CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG. */
static void console_poll(void)
{
    uint8_t ch;

    while (uart_read_bytes(UART_CONSOLE, &ch, 1, 0) == 1) {
        console_feed_byte(ch);
    }
#ifdef CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
    while (usb_serial_jtag_read_bytes(&ch, 1, 0) == 1) {
        console_feed_byte(ch);
    }
#endif
}

/* ------------------------------------------------------------------------- */
/* app_main                                                                  */
/* ------------------------------------------------------------------------- */

void app_main(void)
{
    esp_err_t err;
    char ssid[33];
    char pass[65];
    bool have_creds;
    uint8_t saved_bda[6];
    uint8_t saved_tr = 0;
    uint8_t saved_at = 0;

    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);

    err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    /* OTA bookkeeping must run before any subsystem so a freshly booted
     * update image can schedule its local self-test. */
    ota_load_url();
    printf("[sys] reset reason: %s; previous boot stage=%u\n",
           reset_reason_str(esp_reset_reason()), (unsigned)s_boot_stage);
    s_boot_stage = 1;
    if (wh_ota_init(ota_event_cb, ota_health_check, ota_release_inputs) != ESP_OK) {
        printf("[ota] engine init failed; OTA commands disabled\n");
    }

    uart_config_t ucfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(UART_CONSOLE, 1024, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(UART_CONSOLE, &ucfg));
#ifdef CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG
    {
        usb_serial_jtag_driver_config_t jcfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();

        if (usb_serial_jtag_driver_install(&jcfg) != ESP_OK) {
            printf("[sys] USB Serial/JTAG console driver install failed (UART0 only)\n");
        }
    }
#endif

    printf("\n=== wifi-hid ESP32-C3 BLE controller (BLE keyboard -> Wi-Fi HID bridge) ===\n");
    printf("type \"help\" for serial commands (UART0 or native USB Serial/JTAG)\n");

    for (int i = 0; i < WH_MAX_HOSTS; i++) {
        wh_session_init(&g_conns[i].sess);
        g_conns[i].connected = false;
    }
    wh_kbd_zero(g_last_kbd);
    memset(g_last_mouse, 0, sizeof(g_last_mouse));
    load_hosts();
    have_creds = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));
    if (!have_creds) {
        ssid[0] = '\0';
        pass[0] = '\0';
#ifdef CONFIG_WH_WIFI_SSID
        snprintf(ssid, sizeof(ssid), "%s", CONFIG_WH_WIFI_SSID);
#endif
#ifdef CONFIG_WH_WIFI_PASSWORD
        snprintf(pass, sizeof(pass), "%s", CONFIG_WH_WIFI_PASSWORD);
#endif
        have_creds = ssid[0] != '\0';
    }

    wifi_init_once();
    edge_switch_init();
    if (have_creds) {
        printf("[wifi] connecting to \"%s\"...\n", ssid);
        if (wifi_apply(ssid, pass) != ESP_OK) {
            printf("[wifi] failed to apply credentials\n");
        }
    } else {
        printf("[wifi] no Wi-Fi credentials: run \"wifi <ssid> <pass>\"\n");
    }
    wh_secure_zero(pass, sizeof(pass));
    s_boot_stage = 2;

    err = bt_init();
    if (err != ESP_OK) {
        printf("[bt] BLE HID init failed (%d); continuing Wi-Fi only\n", (int)err);
    } else {
        bool auto_recover = true;
        char saved_name[64];

        wh_link_init(&g_bt_link);
        g_bt_have_saved = load_bt_target(saved_bda, &saved_tr, &saved_at, saved_name,
                                          sizeof(saved_name), &auto_recover);
        g_bt_auto = auto_recover;
        if (g_bt_have_saved) {
            wh_link_target_t t;

            memcpy(g_bt_saved_bda, saved_bda, 6);
            g_bt_saved_tr = saved_tr;
            g_bt_saved_at = saved_at;
            snprintf(g_bt_saved_name, sizeof(g_bt_saved_name), "%s", saved_name);
            memset(&t, 0, sizeof(t));
            memcpy(t.bda, g_bt_saved_bda, 6);
            t.addr_type = g_bt_saved_at;
            t.transport = g_bt_saved_tr;
            t.valid = true;
            snprintf(t.name, sizeof(t.name), "%s", g_bt_saved_name);
            wh_link_set_target(&g_bt_link, &t);
            if (auto_recover) {
                wh_link_arm(&g_bt_link, &t, wh_port_now_ms());
                printf("[bt] auto-recovery armed after boot for %02x:%02x:%02x:%02x:%02x:%02x "
                       "name=\"%s\" (no app needed)\n",
                       t.bda[0], t.bda[1], t.bda[2], t.bda[3], t.bda[4], t.bda[5],
                       g_bt_saved_name[0] ? g_bt_saved_name : "BLE Keyboard");
            } else {
                printf("[bt] auto-recovery off (user disconnected/forgot it); use \"bt auto on\" "
                       "or \"bt scan\" + \"bt open <idx>\"\n");
            }
        } else {
            printf("[bt] no saved keyboard: run \"bt scan\" then \"bt open <idx>\"\n");
        }
        {
            const uint8_t *bda = esp_bt_dev_get_address();
            char gatts_name[24];

            if (bda != NULL) {
                snprintf(gatts_name, sizeof(gatts_name), "wifihid-ctrl-%02X%02X", bda[4], bda[5]);
            } else {
                snprintf(gatts_name, sizeof(gatts_name), "wifihid-ctrl");
            }
            err = wh_gatts_init(gatts_name);
            if (err != ESP_OK) {
                printf("[ctrl] BLE GATT control service init failed (%d); control terminal disabled\n",
                       (int)err);
            } else {
                s_gatts_ready = true;
                printf("[ctrl] BLE GATT control service \"%s\" advertising (service 77696669-6869-6400-6374-726c00000001)\n",
                       gatts_name);
            }
            ctrl_start();
        }
    }
    host_connect_init();
    s_boot_stage = 3;

    printf("hosts: %d known, active=%d\nwh> ", wh_hosts_count(&g_hosts), g_hosts.active);
    vTaskPrioritySet(NULL, WH_MAIN_LOOP_PRIO);

    for (;;) {
        uint64_t now = wh_port_now_ms();
        bt_input_evt_t ev;

        if (g_diag_loop_last_ms != 0) {
            uint32_t gap = (uint32_t)(now - g_diag_loop_last_ms);

            if (gap > g_diag_loop_gap_max) {
                g_diag_loop_gap_max = gap;
            }
        }
        g_diag_loop_last_ms = now;

        if (s_boot_stage < 4) {
            s_boot_stage = 4; /* main loop reached */
        }
        if (s_gatt_ota_pending && now >= s_gatt_ota_at) {
            s_gatt_ota_pending = false;
            printf("[ota] GATT update: releasing BLE before worker start\n");
            bt_suspend_for_ota();
            esp_err_t oe = wh_ota_start(s_gatt_ota_url, false);
            printf("[ota] GATT delayed start -> %s\n", esp_err_to_name(oe));
            s_ota_was_busy = true;
            s_ota_reboot_check_at = now + 3000;
        }
        if (s_ota_gatt_origin && s_bt_suspended && s_ota_was_busy &&
            now >= s_ota_reboot_check_at && !wh_ota_busy()) {
            printf("[ota] GATT update failed/cancelled; restarting to restore BLE\n");
            vTaskDelay(pdMS_TO_TICKS(800));
            esp_restart();
        }
        static uint32_t unhandled_logged;

        console_poll();
        ctrl_poll();
        {
            /* Drain queued BLE HID events with mouse relative-delta coalescing.
             * Cap per-iteration work so periodic ticks stay responsive. */
            bool have_mouse = false;
            uint8_t pending_buttons = 0;
            int32_t pending_dx = 0;
            int32_t pending_dy = 0;
            int32_t pending_wheel = 0;
            int32_t pending_hwheel = 0;
            unsigned drained = 0;

            while (g_bt_queue != NULL && drained < 16 &&
                   xQueueReceive(g_bt_queue, &ev, 0) == pdTRUE) {
                drained++;
                if (ev.usage == ESP_HID_USAGE_KEYBOARD) {
                    uint8_t report[8];

                    if (have_mouse) {
                        uint8_t out_m[WH_MOUSE_REPORT_SIZE];
                        out_m[0] = pending_buttons;
                        out_m[1] = (uint8_t)(pending_dx & 0xFF);
                        out_m[2] = (uint8_t)((pending_dx >> 8) & 0xFF);
                        out_m[3] = (uint8_t)(pending_dy & 0xFF);
                        out_m[4] = (uint8_t)((pending_dy >> 8) & 0xFF);
                        out_m[5] = (uint8_t)(int8_t)pending_wheel;
                        out_m[6] = (uint8_t)(int8_t)pending_hwheel;
                        (void)session_send_mouse_active(out_m);
                        have_mouse = false;
                    }
                    if (wh_kbd_from_hid_input((uint8_t)ev.report_id, ev.data, ev.length, report) != 0) {
                        printf("[bt] unsupported keyboard report (id=%u len=%u)\n",
                               (unsigned)ev.report_id, (unsigned)ev.length);
                        continue;
                    }
                    g_bt_frames++;
                    (void)session_send_kbd_active(report);
                } else if (ev.usage == ESP_HID_USAGE_MOUSE) {
                    uint8_t mreport[WH_MOUSE_REPORT_SIZE];
                    static uint32_t mouse_logs;
                    int32_t dx;
                    int32_t dy;
                    int32_t wheel;
                    int32_t hwheel;

                    if (mouse_logs < 8) {
                        char hex[2 * 16 + 1];
                        size_t off = 0;

                        mouse_logs++;
                        hex[0] = '\0';
                        for (uint16_t k = 0; k < ev.length && k < 16; k++) {
                            static const char digits[] = "0123456789abcdef";
                            hex[off++] = digits[(ev.data[k] >> 4) & 0xF];
                            hex[off++] = digits[ev.data[k] & 0xF];
                        }
                        hex[off] = '\0';
                        printf("[bt] mouse input id=%u len=%u data=%s\n",
                               (unsigned)ev.report_id, (unsigned)ev.length, hex);
                    }
                    if (wh_mouse_from_hid_input(ev.data, ev.length, mreport) != 0) {
                        printf("[bt] unsupported mouse report (id=%u len=%u data0=0x%02x)\n",
                               (unsigned)ev.report_id, (unsigned)ev.length,
                               ev.length > 0 ? ev.data[0] : 0);
                        continue;
                    }
                    g_bt_frames++;
                    dx = (int16_t)((uint16_t)mreport[1] | ((uint16_t)mreport[2] << 8));
                    dy = (int16_t)((uint16_t)mreport[3] | ((uint16_t)mreport[4] << 8));
                    wheel = (int8_t)mreport[5];
                    hwheel = (int8_t)mreport[6];
                    if (have_mouse &&
                        (mreport[0] != pending_buttons ||
                         pending_dx + dx < -32768 || pending_dx + dx > 32767 ||
                         pending_dy + dy < -32768 || pending_dy + dy > 32767 ||
                         pending_wheel + wheel < -128 || pending_wheel + wheel > 127 ||
                         pending_hwheel + hwheel < -128 || pending_hwheel + hwheel > 127)) {
                        uint8_t out_m[WH_MOUSE_REPORT_SIZE];
                        out_m[0] = pending_buttons;
                        out_m[1] = (uint8_t)(pending_dx & 0xFF);
                        out_m[2] = (uint8_t)((pending_dx >> 8) & 0xFF);
                        out_m[3] = (uint8_t)(pending_dy & 0xFF);
                        out_m[4] = (uint8_t)((pending_dy >> 8) & 0xFF);
                        out_m[5] = (uint8_t)(int8_t)pending_wheel;
                        out_m[6] = (uint8_t)(int8_t)pending_hwheel;
                        (void)session_send_mouse_active(out_m);
                        have_mouse = false;
                    }
                    if (!have_mouse) {
                        have_mouse = true;
                        pending_buttons = mreport[0];
                        pending_dx = dx;
                        pending_dy = dy;
                        pending_wheel = wheel;
                        pending_hwheel = hwheel;
                    } else {
                        pending_dx += dx;
                        pending_dy += dy;
                        pending_wheel += wheel;
                        pending_hwheel += hwheel;
                    }
                } else {
                    if (unhandled_logged < 8) {
                        unhandled_logged++;
                        printf("[bt] unhandled input usage=%u id=%u len=%u\n",
                               (unsigned)ev.usage, (unsigned)ev.report_id,
                               (unsigned)ev.length);
                    }
                }
            }
            if (have_mouse) {
                uint8_t out_m[WH_MOUSE_REPORT_SIZE];
                out_m[0] = pending_buttons;
                out_m[1] = (uint8_t)(pending_dx & 0xFF);
                out_m[2] = (uint8_t)((pending_dx >> 8) & 0xFF);
                out_m[3] = (uint8_t)(pending_dy & 0xFF);
                out_m[4] = (uint8_t)((pending_dy >> 8) & 0xFF);
                out_m[5] = (uint8_t)(int8_t)pending_wheel;
                out_m[6] = (uint8_t)(int8_t)pending_hwheel;
                (void)session_send_mouse_active(out_m);
            }
        }
        ctrl_tick(now);
        bt_link_poll(now);
        bt_conn_tune(now);
        session_tick(now);
        text_poll(now);
        edge_switch_poll(now);
        hosts_persist_poll(now);
        /* Block on g_bt_queue for up to 1 tick so incoming BLE HID reports wake
         * the forwarding loop immediately instead of waiting out a fixed sleep. */
        if (g_bt_queue != NULL && !s_bt_suspended) {
            (void)xQueuePeek(g_bt_queue, &ev, 1);
        } else {
            vTaskDelay(1);
        }
    }
}
