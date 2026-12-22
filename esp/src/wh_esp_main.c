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
 *     bt open <idx>        connect to a scanned keyboard (auto-reconnects later)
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

#include "esp_hid_gap.h"

/* Phase 8: BLE GATT control terminal (docs/control-gatt.md). */
#include "cJSON.h"
#include "esp_bt_device.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "wh_gatts.h"

#define TAG "wifihid-esp"
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_ASSOC_BIT BIT1
#define NVS_NS "whcfg"
#define KEEPALIVE_MS 250
#define RECONNECT_MS 2000
#define BT_RETRY_MS 10000
#define BT_SCAN_MAX 24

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
        err = nvs_commit(nvs);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "saving hosts failed: %d", (int)err);
    }
    nvs_close(nvs);
}

static void load_hosts(void)
{
    nvs_handle_t nvs;
    size_t sz = sizeof(g_hosts);

    wh_hosts_init(&g_hosts);
    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(nvs, "hosts", &g_hosts, &sz) != ESP_OK || sz != sizeof(g_hosts)) {
        wh_hosts_init(&g_hosts);
    } else if (g_hosts.active < -1 || g_hosts.active >= WH_MAX_HOSTS) {
        g_hosts.active = -1;
    }
    nvs_close(nvs);
}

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
    return ok;
}

static void save_bt_target(const uint8_t bda[6], uint8_t transport, uint8_t addr_type)
{
    nvs_handle_t nvs;

    if (nvs_open(NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_blob(nvs, "bt_bda", bda, 6);
    (void)nvs_set_u8(nvs, "bt_tr", transport);
    (void)nvs_set_u8(nvs, "bt_at", addr_type);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static bool load_bt_target(uint8_t bda[6], uint8_t *transport, uint8_t *addr_type)
{
    nvs_handle_t nvs;
    size_t sz = 6;
    bool ok = false;

    if (nvs_open(NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    *addr_type = 0;
    if (nvs_get_blob(nvs, "bt_bda", bda, &sz) == ESP_OK && sz == 6 &&
        nvs_get_u8(nvs, "bt_tr", transport) == ESP_OK) {
        (void)nvs_get_u8(nvs, "bt_at", addr_type);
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
static volatile bool g_bt_connected;
static volatile bool g_bt_scanning;
static bt_scan_slot_t g_bt_scan[BT_SCAN_MAX];
static volatile int g_bt_scan_count;
static uint32_t g_bt_frames;
static bool g_bt_ready;
static uint8_t g_bt_saved_bda[6];
static uint8_t g_bt_saved_tr;
static uint8_t g_bt_saved_at; /* BLE address type: 0 public / 1 random */
static bool g_bt_have_saved;
static volatile bool g_bt_open_busy;
static uint64_t g_bt_open_started;
static volatile bool g_bt_fast_conn_pending;
static uint64_t g_bt_fast_conn_at_ms;
static char g_bt_conn_name[64];
static uint8_t g_bt_conn_bda[6];
static volatile bool g_bt_conn_bda_valid;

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
                memcpy(g_bt_saved_bda, bda, 6);
                memcpy(g_bt_conn_bda, bda, 6);
                g_bt_conn_bda_valid = true;
                g_bt_saved_tr = (uint8_t)esp_hidh_dev_transport_get(param->open.dev);
                g_bt_have_saved = true;
                /* Request a short BLE connection interval once the HID
                 * services are up; the Bluedroid default (30-50 ms) makes the
                 * touchpad pointer visibly choppy. */
                g_bt_fast_conn_at_ms = wh_port_now_ms() + 600;
                g_bt_fast_conn_pending = true;
            }
            printf("[bt] keyboard connected: %s\n", esp_hidh_dev_name_get(param->open.dev));
            ESP_LOGI(TAG, "HID open: %s", esp_hidh_dev_name_get(param->open.dev));
        } else {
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
        printf("[bt] keyboard disconnected\n");
        ESP_LOGW(TAG, "HID close");
        /* esp_hidh frees the device object after this event returns. */
        break;
    }
    case ESP_HIDH_INPUT_EVENT:
        if (g_bt_queue != NULL &&
            param->input.length <= sizeof(((bt_input_evt_t *)0)->data)) {
            bt_input_evt_t ev;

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

    g_bt_queue = xQueueCreate(16, sizeof(bt_input_evt_t));
    if (g_bt_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = esp_hid_gap_init(HID_HOST_MODE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_hid_gap_init failed: %d", (int)err);
        return err;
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
    g_bt_ready = true;
    return ESP_OK;
}

typedef struct {
    bt_scan_slot_t slots[BT_SCAN_MAX];
    int count;
    uint32_t seconds;
} bt_scan_job_t;

static void bt_scan_task(void *arg)
{
    bt_scan_job_t *job = arg;
    esp_hid_scan_result_t *results = NULL;
    size_t n = 0;
    esp_err_t err;
    int copied = 0;

    err = wh_ble_scan_bounded(job->seconds, &n, &results);
    if (err != ESP_OK) {
        printf("[bt] scan failed: %d\n", (int)err);
        g_bt_scan_count = 0;
        g_bt_scanning = false;
        free(job);
        vTaskDelete(NULL);
        return;
    }
    for (esp_hid_scan_result_t *r = results; r != NULL && copied < BT_SCAN_MAX; r = r->next) {
        bt_scan_slot_t *slot = &job->slots[copied];

        memset(slot, 0, sizeof(*slot));
        memset(slot->bda, 0, 6);
        memcpy(slot->bda, r->bda, 6);
        slot->transport = (uint8_t)r->transport;
        slot->addr_type = (r->transport == ESP_HID_TRANSPORT_BLE)
                              ? (uint8_t)r->ble.addr_type
                              : 0;
        slot->rssi = (int8_t)r->rssi;
        /* esp_hid_usage_from_appearance() in this IDF always reports GENERIC,
         * so classify BLE HID candidates from the HID appearance category
         * (0x03C0..0x03CF: keyboard 0x03C1, mouse 0x03C2, ...) as well. */
        slot->is_hid = (r->usage == ESP_HID_USAGE_KEYBOARD || r->usage == ESP_HID_USAGE_MOUSE) ||
                       (r->transport == ESP_HID_TRANSPORT_BLE &&
                        ((unsigned)r->ble.appearance & 0xFFC0u) == 0x03C0u);
        snprintf(slot->name, sizeof(slot->name), "%s", r->name ? r->name : "(unnamed)");
        slot->valid = true;
        printf("[bt] scan[%d] %s %02x:%02x:%02x:%02x:%02x:%02x name=\"%s\" usage=%s rssi=%d\n",
               copied,
               r->transport == ESP_HID_TRANSPORT_BLE ? "BLE" : "BT ",
               slot->bda[0], slot->bda[1], slot->bda[2], slot->bda[3], slot->bda[4],
               slot->bda[5], slot->name, esp_hid_usage_str(r->usage), (int)r->rssi);
        copied++;
    }
    esp_hid_scan_results_free(results);
    g_bt_scan_count = copied;
    for (int i = 0; i < copied; i++) {
        g_bt_scan[i] = job->slots[i];
    }
    printf("[bt] scan done: %d device(s); use \"bt open <idx>\"\n", copied);
    g_bt_scanning = false;
    free(job);
    vTaskDelete(NULL);
}

static void bt_start_scan(uint32_t seconds)
{
    bt_scan_job_t *job;

    if (!g_bt_ready) {
        printf("[bt] Bluetooth HID host is not initialised\n");
        return;
    }
    if (g_bt_scanning) {
        printf("[bt] scan already running\n");
        return;
    }
    if (g_bt_open_busy) {
        printf("[bt] BLE connect attempt in progress; wait for it to finish\n");
        return;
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
        return;
    }
    job->seconds = seconds;
    g_bt_scanning = true;
    g_bt_scan_count = 0;
    if (xTaskCreate(bt_scan_task, "bt_scan", 8192, job, 4, NULL) != pdPASS) {
        free(job);
        g_bt_scanning = false;
        printf("[bt] failed to start scan task\n");
    } else {
        printf("[bt] scanning for %" PRIu32 " s (put the keyboard in pairing mode)...\n",
               seconds);
    }
}

typedef struct {
    uint8_t bda[6];
    uint8_t transport;
    uint8_t addr_type;
} bt_open_req_t;

/* esp_hidh_dev_open() blocks until Bluedroid reports the GATTC open result
 * (which may take many seconds or never arrive for a non-connectable peer).
 * Run it in its own task so Wi-Fi keepalive, the phone session and the serial
 * console keep working while a BLE connection is being attempted. */
static void bt_open_task(void *arg)
{
    bt_open_req_t *req = arg;
    esp_hidh_dev_t *dev;

    printf("[bt] connecting to %02x:%02x:%02x:%02x:%02x:%02x (type=%u)...\n",
           req->bda[0], req->bda[1], req->bda[2], req->bda[3], req->bda[4],
           req->bda[5], (unsigned)req->addr_type);
    dev = esp_hidh_dev_open(req->bda, (esp_hid_transport_t)req->transport,
                            req->addr_type);
    if (dev == NULL) {
        printf("[bt] open failed (unreachable or not a HID device)\n");
    }
    g_bt_open_busy = false;
    free(req);
    vTaskDelete(NULL);
}

static bool bt_open_async(const uint8_t bda[6], uint8_t transport, uint8_t addr_type)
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
    g_bt_open_busy = true;
    g_bt_open_started = wh_port_now_ms();
    if (xTaskCreate(bt_open_task, "bt_open", 6144, req, 4, NULL) != pdPASS) {
        g_bt_open_busy = false;
        free(req);
        printf("[bt] failed to start BLE open task\n");
        return false;
    }
    return true;
}

static void bt_open_slot(int idx)
{
    if (idx < 0 || idx >= g_bt_scan_count || !g_bt_scan[idx].valid) {
        printf("[bt] no scan result %d (run \"bt scan\" first)\n", idx);
        return;
    }
    if (g_bt_connected) {
        printf("[bt] keyboard already connected\n");
        return;
    }
    {
        bt_scan_slot_t slot = g_bt_scan[idx];

        save_bt_target(slot.bda, slot.transport, slot.addr_type);
        g_bt_have_saved = true;
        memcpy(g_bt_saved_bda, slot.bda, 6);
        g_bt_saved_tr = slot.transport;
        g_bt_saved_at = slot.addr_type;
        printf("[bt] selected [%d] \"%s\"\n", idx, slot.name);
        (void)bt_open_async(slot.bda, slot.transport, slot.addr_type);
    }
}

static void bt_conn_tune(uint64_t now)
{
#if CONFIG_BT_BLE_ENABLED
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
    {
        esp_ble_conn_update_params_t p;

        memset(&p, 0, sizeof(p));
        memcpy(p.bda, g_bt_saved_bda, 6);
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

/* Bluedroid has no timeout on esp_hidh_dev_open(): if the peer never answers
 * the GATTC open callback the worker task stays blocked forever. Reboot the
 * controller after 15 s so a stale/wrong BLE address can never wedge bt open. */
static void bt_open_watchdog(uint64_t now)
{
    if (!g_bt_open_busy || now < g_bt_open_started) {
        return;
    }
    if (now - g_bt_open_started > 15000) {
        printf("[bt] BLE connect attempt timed out after 15 s; restarting\n");
        vTaskDelay(pdMS_TO_TICKS(80));
        esp_restart();
    }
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
    uint64_t last_ping_ms;
    uint64_t last_reconnect_ms;
    uint32_t reconnects;
    uint32_t last_rtt_ms;
    bool have_rtt;
} host_conn;

/* One persistent Wire Protocol session per paired host: both the PC target
 * and the Android phone can stay connected at the same time; input is sent
 * only to the active host and switching is instant (no reconnect). */
static host_conn g_conns[WH_MAX_HOSTS];
static uint8_t g_last_kbd[8];
static uint8_t g_last_mouse[7];
static uint32_t g_reconnects;
static uint32_t g_dropped_keys;
static uint8_t g_last_led;
static const uint8_t g_zero_mouse[7] = {0};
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

    if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
        return;
    }
    if (!wh_kbd_is_zero(g_last_kbd)) {
        wh_kbd_zero(z);
        (void)wh_session_send_kbd(&g_conns[a].sess, z, err, sizeof(err));
    }
    if (memcmp(g_last_mouse, g_zero_mouse, sizeof(g_zero_mouse)) != 0) {
        (void)wh_session_send_mouse(&g_conns[a].sess, g_zero_mouse, err, sizeof(err));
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
    wh_session_init(&g_conns[idx].sess);
    g_conns[idx].last_ping_ms = 0;
    g_conns[idx].have_rtt = false;
    g_conns[idx].last_rtt_ms = 0;
}

static int session_connect_host(int idx)
{
    wh_host_entry *e;
    char err[192];
    bool use_enc;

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
    if (g_conns[idx].connected) {
        return 0;
    }
    e = &g_hosts.hosts[idx];
    wh_session_init(&g_conns[idx].sess);
    use_enc = e->enc != 0;
    if (wh_session_connect(&g_conns[idx].sess, e->ip, e->port, e->psk, use_enc,
                           err, sizeof(err)) != 0) {
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "%s", err);
        printf("[host] connect [%d] %s:%u failed: %s\n", idx, e->ip, (unsigned)e->port, err);
        return -1;
    }
    /* Enable both virtual devices: BOW-style combo devices send keyboard and
     * touchpad/mouse reports over the same BLE HID connection. */
    if (wh_session_send_config(&g_conns[idx].sess, WH_CONFIG_KBD | WH_CONFIG_MOUSE,
                               err, sizeof(err)) != 0) {
        snprintf(g_last_host_connect_err, sizeof(g_last_host_connect_err), "%s", err);
        printf("[host] DEV_CONFIG failed: %s\n", err);
        wh_session_close(&g_conns[idx].sess);
        return -1;
    }
    g_conns[idx].connected = true;
    g_conns[idx].last_ping_ms = 0;
    g_conns[idx].last_rtt_ms = 0;
    g_conns[idx].have_rtt = false;
    g_conns[idx].reconnects++;
    g_reconnects++;
    printf("[host] connected to [%d] %s (%s:%u), transport=%s, DEV_CONFIG keyboard=on mouse=on\n",
           idx, e->name, e->ip, (unsigned)e->port,
           g_conns[idx].sess.encrypted ? "ChaCha20-Poly1305 encrypted records" : "plaintext v1");
    return 0;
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

    if (a < 0 || a >= WH_MAX_HOSTS || !g_conns[a].connected) {
        return -1;
    }
    if (wh_session_send_mouse(&g_conns[a].sess, report, err, sizeof(err)) != 0) {
        printf("[host] send MOUSE_REPORT to [%d] failed: %s; closing session\n", a, err);
        session_close_host(a, false);
        g_conns[a].last_reconnect_ms = 0;
        return -1;
    }
    memcpy(g_last_mouse, report, 7);
    return 0;
}

static void session_tick(uint64_t now)
{
    char err[160];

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
            }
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
     * opened (use "connect <idx>" to keep a second target alive). */
    {
        int a = g_hosts.active;

        if (a >= 0 && a < WH_MAX_HOSTS && g_hosts.hosts[a].used &&
            g_hosts.hosts[a].psk_set && !g_conns[a].connected &&
            wifi_is_connected()) {
            if (now - g_conns[a].last_reconnect_ms >= RECONNECT_MS) {
                g_conns[a].last_reconnect_ms = now;
                (void)session_connect_host(a);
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
    CTRL_CMD_USE,
    CTRL_CMD_DEVICE_REBOOT,
    CTRL_CMD_FACTORY_RESET,
} ctrl_cmd_kind_t;

typedef struct {
    int32_t id;
    uint8_t kind;
    int16_t index;
    uint16_t port;
    uint8_t bus;
    uint8_t enc;
    char a[64]; /* ssid | host | keyboard address */
    char b[72]; /* password | psk */
    char c[48]; /* name */
} ctrl_cmd_msg_t;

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
static bool s_kbd_scan_pending;
static bool s_host_auth_failed[WH_MAX_HOSTS];
static char s_host_err[WH_MAX_HOSTS][80];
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

static cJSON *ctrl_build_snapshot(bool real)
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
    char pass[65];
    bool prov = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));
    bool connected = wifi_is_connected();
    bool have_ip = connected && wifi_ip_string(ip, sizeof(ip));
    int active = (g_hosts.active >= 0 && g_hosts.active < WH_MAX_HOSTS &&
                  g_conns[g_hosts.active].connected)
                     ? g_hosts.active
                     : -1;

    wh_secure_zero(pass, sizeof(pass));
    ctrl_mac_str(mac);
    cJSON_AddStringToObject(dev, "name", "wifihid-ctrl");
    cJSON_AddStringToObject(dev, "fw", CONFIG_WH_FW_VERSION "-ctrl");
    cJSON_AddStringToObject(dev, "mac", mac);
    if (have_ip) {
        cJSON_AddStringToObject(dev, "ip", ip);
    } else {
        cJSON_AddNullToObject(dev, "ip");
    }
    cJSON_AddNumberToObject(dev, "free_flash", (double)ctrl_free_flash());
    cJSON_AddNumberToObject(dev, "free_heap", real ? (double)esp_get_free_heap_size() : 0.0);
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
        cJSON_AddItemToObject(root, "keyboard", kbd);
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
    cJSON *cmp = ctrl_build_snapshot(false);
    char *cs = cJSON_PrintUnformatted(cmp);
    bool changed;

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
        cJSON_AddItemToObject(ev, "data", ctrl_build_snapshot(true));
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
    char pass[65];
    bool prov = load_wifi_creds(ssid, sizeof(ssid), pass, sizeof(pass));

    wh_secure_zero(pass, sizeof(pass));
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
        ctrl_reply_ok(cmd->id, ctrl_build_snapshot(true));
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
        } else if (g_bt_scanning) {
            ctrl_reply_err(cmd->id, "busy", "扫描已在进行中");
        } else if (g_bt_open_busy) {
            ctrl_reply_err(cmd->id, "busy", "正在连接 BLE 键盘，请稍候");
        } else {
            if (s_kbd_phase == CTRL_KBD_FAILED) {
                s_kbd_phase = CTRL_KBD_DISCONNECTED;
                s_kbd_err_code[0] = '\0';
                s_kbd_err_msg[0] = '\0';
            }
            ctrl_reply_ok(cmd->id, NULL);
            ctrl_emit_event("kbd_scan_started", NULL);
            bt_start_scan(5);
            s_kbd_scan_pending = g_bt_scanning;
            if (!s_kbd_scan_pending) {
                ctrl_emit_event("kbd_scan_done", NULL);
            }
        }
        break;

    case CTRL_CMD_KBD_CONNECT: {
        uint8_t bda[6];
        const bt_scan_slot_t *slot;
        bt_scan_slot_t s;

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
        save_bt_target(s.bda, s.transport, s.addr_type);
        g_bt_have_saved = true;
        memcpy(g_bt_saved_bda, s.bda, 6);
        g_bt_saved_tr = s.transport;
        g_bt_saved_at = s.addr_type;
        if (!bt_open_async(s.bda, s.transport, s.addr_type)) {
            ctrl_reply_err(cmd->id, "error", "无法发起 BLE 连接");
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
        printf("[ctrl] kbd_connect %s \"%s\"\n", s_kbd_req_addr, s_kbd_req_name);
        break;
    }

    case CTRL_CMD_KBD_DISCONNECT:
    case CTRL_CMD_KBD_FORGET: {
        cJSON *d;

        if (g_hid_dev != NULL) {
            (void)esp_hidh_dev_close((esp_hidh_dev_t *)g_hid_dev);
        }
        if (cmd->kind == CTRL_CMD_KBD_FORGET) {
            clear_bt_target();
            g_bt_have_saved = false;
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
        printf("[ctrl] %s\n", cmd->kind == CTRL_CMD_KBD_FORGET ? "kbd_forget" : "kbd_disconnect");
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
        s_host_auth_failed[idx] = false;
        s_host_err[idx][0] = '\0';
        ctrl_reply_ok(cmd->id, NULL);
        ctrl_emit_host_status(idx, "connecting", e->name, -1, NULL);
        if (session_connect_host(idx) == 0) {
            ctrl_emit_host_status(idx, "connected", e->name,
                                  g_conns[idx].have_rtt ? (int)g_conns[idx].last_rtt_ms : -1, NULL);
        } else if (strstr(g_last_host_connect_err, "authentication failed") != NULL) {
            s_host_auth_failed[idx] = true;
            snprintf(s_host_err[idx], sizeof(s_host_err[idx]),
                     "认证失败：PSK 已轮换，需重新配对");
            ctrl_emit_host_status(idx, "auth_failed", e->name, -1, s_host_err[idx]);
        } else {
            snprintf(s_host_err[idx], sizeof(s_host_err[idx]), "连接失败：%.60s",
                     g_last_host_connect_err[0] ? g_last_host_connect_err : "unknown error");
            ctrl_emit_host_status(idx, "error", e->name, -1, s_host_err[idx]);
        }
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
            save_hosts();
        }
        ctrl_emit_host_status(idx, "switched", e->name,
                              g_conns[idx].have_rtt ? (int)g_conns[idx].last_rtt_ms : -1, NULL);
        printf("[ctrl] use -> [%d] %s (instant switch)\n", idx, e->name);
        break;
    }

    case CTRL_CMD_DEVICE_REBOOT:
        ctrl_reply_ok(cmd->id, NULL);
        release_active_inputs();
        printf("[ctrl] device_reboot requested\n");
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
    if (s_ctrl_cmd_q == NULL || s_ctrl_disc_q == NULL) {
        printf("[ctrl] queue allocation failed; control terminal disabled\n");
        return;
    }
    if (xTaskCreate(ctrl_task, "wh_ctrl", 6144, NULL, 4, NULL) != pdPASS) {
        printf("[ctrl] task creation failed; control terminal disabled\n");
        return;
    }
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
    printf("[status] wifi: %s%s%s ssid=%s ip=%s\n", wifi_is_connected() ? "connected" : "disconnected",
           have_ssid ? "" : " (no credentials; use: wifi <ssid> <pass>)",
           "", have_ssid ? ssid : "-", wifi_ip_string(ip, sizeof(ip)) ? ip : "-");
    printf("[status] bluetooth: %s%s%s%s\n", g_bt_ready ? "ready (BLE)" : "disabled",
           g_bt_connected ? ", keyboard=connected" : ", keyboard=disconnected",
           g_bt_scanning ? ", scanning" : "", g_bt_have_saved ? "" : ", no saved keyboard");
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
}

static void print_help(void)
{
    printf("wifi-hid ESP32-C3 BLE controller commands:\n"
           "  wifi <ssid> <pass>    join Wi-Fi (saved to NVS)   | wifi = show\n"
           "  scan [ip]             UDP discover wifi-hid bridges (default broadcast)\n"
           "  list                  list known hosts and pairing state\n"
           "  pair <idx> <pskhex>   save 64-hex PSK for a discovered host\n"
           "  use <idx>             switch active target (instant; other sessions stay connected)\n"
           "  connect [idx]         connect a host without switching (default: active)\n"
           "  disconnect [idx]      close a host session (default: active)\n"
           "  status                Wi-Fi / Bluetooth / sessions summary\n"
           "  ctrl                  BLE GATT control terminal (wifihid-ctrl) status\n"
           "  ping                  send one PING on the active session\n"
           "  bt scan [sec]         scan for Bluetooth LE (BLE) HID keyboards\n"
           "  bt open <idx>         connect to keyboard from the last scan\n"
           "  bt forget             forget the saved keyboard\n"
           "  key <hex16>           send a raw 8-byte boot keyboard report (debug)\n"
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
                (void)session_connect_host(idx);
            }
        } else {
            int old = g_hosts.active;

            if (old >= 0 && old < WH_MAX_HOSTS) {
                /* release keyboard keys + mouse buttons on the old host, but
                 * keep its session alive so switching back is instant. */
                release_active_inputs();
            }
            (void)wh_hosts_use(&g_hosts, idx);
            save_hosts();
            if (g_conns[idx].connected) {
                printf("[use] active host -> [%d] %s (already connected; instant switch)\n",
                       idx, g_hosts.hosts[idx].name);
            } else {
                printf("[use] active host -> [%d] %s (connecting...)\n", idx, g_hosts.hosts[idx].name);
                g_conns[idx].last_reconnect_ms = 0;
                (void)session_connect_host(idx);
            }
        }
    } else if (strcmp(argv[0], "connect") == 0) {
        int idx = argc >= 2 ? atoi(argv[1]) : g_hosts.active;

        if (idx < 0 || idx >= WH_MAX_HOSTS || !g_hosts.hosts[idx].used) {
            printf("[connect] no host in slot %d\n", idx);
        } else if (g_conns[idx].connected) {
            printf("[host] host[%d] already connected\n", idx);
        } else {
            (void)session_connect_host(idx);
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
            bt_start_scan(argc >= 3 ? (uint32_t)atoi(argv[2]) : 5);
        } else if (argc >= 3 && strcmp(argv[1], "open") == 0) {
            bt_open_slot(atoi(argv[2]));
        } else if (argc >= 2 && strcmp(argv[1], "forget") == 0) {
            clear_bt_target();
            g_bt_have_saved = false;
            printf("[bt] saved keyboard forgotten (use \"bt scan\" + \"bt open <idx>\")\n");
        } else {
            printf("[bt] usage: bt scan [sec] | bt open <idx> | bt forget\n");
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
    } else if (strcmp(argv[0], "reboot") == 0) {
        printf("[sys] restarting\n");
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
    if (have_creds) {
        printf("[wifi] connecting to \"%s\"...\n", ssid);
        if (wifi_apply(ssid, pass) != ESP_OK) {
            printf("[wifi] failed to apply credentials\n");
        }
    } else {
        printf("[wifi] no Wi-Fi credentials: run \"wifi <ssid> <pass>\"\n");
    }
    wh_secure_zero(pass, sizeof(pass));

    err = bt_init();
    if (err != ESP_OK) {
        printf("[bt] BLE HID init failed (%d); continuing Wi-Fi only\n", (int)err);
    } else {
        g_bt_have_saved = load_bt_target(saved_bda, &saved_tr, &saved_at);
        if (g_bt_have_saved) {
            memcpy(g_bt_saved_bda, saved_bda, 6);
            g_bt_saved_tr = saved_tr;
            g_bt_saved_at = saved_at;
            printf("[bt] saved keyboard on record (BOW-style BLE pads advertise a new address each pairing); run \"bt scan\" then \"bt open <idx>\"\n");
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
                printf("[ctrl] BLE GATT control service \"%s\" advertising (service 77696669-6869-6400-6374-726c00000001)\n",
                       gatts_name);
            }
            ctrl_start();
        }
    }

    printf("hosts: %d known, active=%d\nwh> ", wh_hosts_count(&g_hosts), g_hosts.active);

    for (;;) {
        uint64_t now = wh_port_now_ms();
        bt_input_evt_t ev;
        static uint32_t unhandled_logged;

        console_poll();
        ctrl_poll();
        while (g_bt_queue != NULL && xQueueReceive(g_bt_queue, &ev, 0) == pdTRUE) {
            if (ev.usage == ESP_HID_USAGE_KEYBOARD) {
                uint8_t report[8];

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
                (void)session_send_mouse_active(mreport);
            } else {
                if (unhandled_logged < 8) {
                    unhandled_logged++;
                    printf("[bt] unhandled input usage=%u id=%u len=%u\n",
                           (unsigned)ev.usage, (unsigned)ev.report_id,
                           (unsigned)ev.length);
                }
            }
        }
        ctrl_tick(now);
        bt_open_watchdog(now);
        bt_conn_tune(now);
        session_tick(now);
        vTaskDelay(1);
    }
}
