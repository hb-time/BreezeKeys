/*
 * wifihid-ctrl GATT server transport (Bluedroid, ESP32-C3).
 *
 *  - Registers a primary service with a Write characteristic and a Notify
 *    characteristic + CCCD (0x2902), then advertises as "wifihid-ctrl-XXXX"
 *    (last two MAC bytes) with the 128-bit service UUID in the scan response.
 *  - Write characteristic data is copied into a 2 KB stream buffer; newline
 *    delimited JSON frames are parsed by the control task.
 *  - Outgoing frames are queued (heap allocated) and sent by a dedicated TX
 *    task in (MTU - 3) byte notifications, paced by ESP_GATTS_CONF_EVT with a
 *    150 ms timeout so a missing confirm can never stall notifications forever.
 *  - Advertising is restarted after every disconnect (and retried from the TX
 *    task loop if the stack was not ready yet).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/semphr.h"

#include "esp_log.h"
#include "esp_err.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_bt_defs.h"
#include "esp_gap_ble_api.h"
#include "esp_gatts_api.h"
#include "esp_gatt_defs.h"
#include "esp_gatt_common_api.h"

#include "wh_gatts.h"

#define WH_GATTS_APP_ID 0x57
#define WH_GATTS_TX_MAX 2048
#define WH_GATTS_TX_DEPTH 24
#define WH_GATTS_RX_BUF 2048
#define WH_GATTS_CONF_TIMEOUT_MS 150
#define WH_GATTS_ATTR_MAX 512

#if CONFIG_BT_GATTS_ENABLE

static const char *TAG = "wh-gatts";

/* 128-bit UUIDs, little-endian byte order as required by Bluedroid. */
static const uint8_t UUID_SERVICE[16] = {
    0x01, 0x00, 0x00, 0x00, 0x6c, 0x72, 0x74, 0x63,
    0x00, 0x64, 0x69, 0x68, 0x69, 0x66, 0x69, 0x77,
};
static const uint8_t UUID_WRITE[16] = {
    0x02, 0x00, 0x00, 0x00, 0x6c, 0x72, 0x74, 0x63,
    0x00, 0x64, 0x69, 0x68, 0x69, 0x66, 0x69, 0x77,
};
static const uint8_t UUID_NOTIFY[16] = {
    0x03, 0x00, 0x00, 0x00, 0x6c, 0x72, 0x74, 0x63,
    0x00, 0x64, 0x69, 0x68, 0x69, 0x66, 0x69, 0x77,
};

typedef struct {
    uint16_t len;
    char data[]; /* len JSON bytes + '\n' */
} gatts_tx_msg_t;

static esp_gatt_if_t s_gatts_if = ESP_GATT_IF_NONE;
static uint16_t s_service_handle = 0;
static uint16_t s_write_handle = 0;
static uint16_t s_notify_handle = 0;
static uint16_t s_cccd_handle = 0;
static volatile uint16_t s_conn_id = 0xFFFF;
static volatile bool s_connected = false;
static volatile bool s_notify_on = false;
static volatile uint16_t s_mtu = 23;
static volatile bool s_adv_active = false;
static volatile bool s_service_started = false;

static StreamBufferHandle_t s_rx;
static QueueHandle_t s_tx_q;
static SemaphoreHandle_t s_conf_sem;

static char s_dev_name[24];
static uint8_t s_write_buf[WH_GATTS_ATTR_MAX];
static uint8_t s_notify_buf[2];
static uint8_t s_cccd_buf[2] = {0, 0};

static esp_attr_value_t s_write_val = {
    .attr_max_len = sizeof(s_write_buf),
    .attr_len = 0,
    .attr_value = s_write_buf,
};
static esp_attr_value_t s_notify_val = {
    .attr_max_len = sizeof(s_notify_buf),
    .attr_len = sizeof(s_notify_buf),
    .attr_value = s_notify_buf,
};
static esp_attr_value_t s_cccd_val = {
    .attr_max_len = sizeof(s_cccd_buf),
    .attr_len = sizeof(s_cccd_buf),
    .attr_value = s_cccd_buf,
};

static esp_ble_adv_params_t s_adv_params = {
    /* Slower advertising leaves more 2.4 GHz airtime for Wi-Fi HID reports;
     * discovery still finds the device within a 10 s app scan. */
    .adv_int_min = 0xA0, /* 100 ms */
    .adv_int_max = 0xC0, /* 120 ms */
    .adv_type = ADV_TYPE_IND,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .channel_map = ADV_CHNL_ALL,
    .adv_filter_policy = ADV_FILTER_ALLOW_SCAN_ANY_CON_ANY,
};

static void gatts_start_adv(void)
{
    esp_err_t err = esp_ble_gap_start_advertising(&s_adv_params);

    if (err == ESP_OK) {
        s_adv_active = true;
    } else {
        ESP_LOGD(TAG, "start_advertising failed: %d", (int)err);
    }
}

static void gatts_tx_flush(void)
{
    gatts_tx_msg_t *msg = NULL;

    while (s_tx_q != NULL && xQueueReceive(s_tx_q, &msg, 0) == pdTRUE) {
        free(msg);
    }
}

static void gatts_tx_task(void *arg)
{
    (void)arg;
    for (;;) {
        gatts_tx_msg_t *msg = NULL;

        if (xQueueReceive(s_tx_q, &msg, pdMS_TO_TICKS(800)) != pdTRUE) {
            /* Idle: make sure we are advertising whenever no central is connected. */
            if (s_service_started && !s_connected && !s_adv_active) {
                gatts_start_adv();
            }
            continue;
        }
        if (msg == NULL) {
            continue;
        }
        if (s_connected && s_notify_on) {
            uint16_t chunk = (uint16_t)(((s_mtu > 23 ? s_mtu : 23) - 3));
            uint16_t off = 0;
            TickType_t started = xTaskGetTickCount();
            int total_tries = 0;

            while (off < msg->len && s_connected && s_notify_on) {
                uint16_t n = (uint16_t)(msg->len - off);
                esp_err_t err = ESP_FAIL;
                int tries;

                if (n > chunk) {
                    n = chunk;
                }
                /* Bluedroid can briefly report the ATT fixed channel as
                 * congested (esp_ble_gatts_send_indicate -> ESP_FAIL) right
                 * after GATT operations. Retry for up to ~2 s instead of
                 * dropping the frame; never gate on ESP_GATTS_CONGEST_EVT alone
                 * because the flag is only re-evaluated when data is queued. */
                for (tries = 0; tries < 200 && s_connected && s_notify_on; tries++) {
                    err = esp_ble_gatts_send_indicate(s_gatts_if, s_conn_id, s_notify_handle, n,
                                                      (uint8_t *)(msg->data + off), false);
                    if (err == ESP_OK) {
                        break;
                    }
                    vTaskDelay(pdMS_TO_TICKS(10));
                }
                total_tries += tries;
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "notify failed (%d), dropping frame (sendable=%u)", (int)err,
                             (unsigned)esp_ble_get_cur_sendable_packets_num(s_conn_id));
                    break;
                }
                (void)xSemaphoreTake(s_conf_sem, pdMS_TO_TICKS(WH_GATTS_CONF_TIMEOUT_MS));
                off = (uint16_t)(off + n);
            }
            if (total_tries > 0) {
                ESP_LOGI(TAG, "frame len=%u sent in %lums retries=%d", (unsigned)msg->len,
                         (unsigned long)((xTaskGetTickCount() - started) * portTICK_PERIOD_MS),
                         total_tries);
            }
        }
        free(msg);
    }
}

static void gatts_handle_write(esp_gatt_if_t gatts_if, esp_ble_gatts_cb_param_t *param)
{
    uint16_t handle = param->write.handle;

    if (param->write.need_rsp) {
        (void)esp_ble_gatts_send_response(gatts_if, param->write.conn_id, param->write.trans_id,
                                          ESP_GATT_OK, NULL);
    }
    if (handle == s_write_handle) {
        if (param->write.is_prep) {
            ESP_LOGW(TAG, "prepare write not supported; ignoring chunk");
            return;
        }
        if (param->write.len > 0 && s_rx != NULL) {
            size_t sent = xStreamBufferSend(s_rx, param->write.value, param->write.len, 0);

            if (sent != param->write.len) {
                ESP_LOGW(TAG, "rx buffer full: dropped %u of %u bytes",
                         (unsigned)(param->write.len - sent), (unsigned)param->write.len);
            }
        }
    } else if (handle == s_cccd_handle) {
        if (param->write.len >= 2 && param->write.value != NULL) {
            uint16_t v = (uint16_t)(param->write.value[0] | (param->write.value[1] << 8));

            s_notify_on = (v & 0x0001) != 0;
            ESP_LOGI(TAG, "control notifications %s (cccd=0x%04x)",
                     s_notify_on ? "enabled" : "disabled", (unsigned)v);
        }
    } else {
        ESP_LOGD(TAG, "write to unhandled attribute 0x%04x len=%u", (unsigned)handle,
                 (unsigned)param->write.len);
    }
}

static void gatts_event_handler(esp_gatts_cb_event_t event, esp_gatt_if_t gatts_if,
                                esp_ble_gatts_cb_param_t *param)
{
    switch (event) {
    case ESP_GATTS_REG_EVT: {
        esp_ble_adv_data_t adv;
        esp_ble_adv_data_t rsp;

        if (param->reg.status != ESP_GATT_OK) {
            ESP_LOGE(TAG, "app register failed: %d", (int)param->reg.status);
            break;
        }
        s_gatts_if = gatts_if;

        /* Advertising packet: flags + complete local name ("wifihid-ctrl-XXXX").
         * Scan response: the 128-bit control service UUID (legacy ADV is 31 B). */
        memset(&adv, 0, sizeof(adv));
        adv.set_scan_rsp = false;
        adv.include_name = true;
        adv.include_txpower = false;
        adv.min_interval = 0x0006;
        adv.max_interval = 0x0010;
        adv.service_uuid_len = 0;
        adv.p_service_uuid = NULL;
        adv.flag = ESP_BLE_ADV_FLAG_GEN_DISC | ESP_BLE_ADV_FLAG_BREDR_NOT_SPT;

        memset(&rsp, 0, sizeof(rsp));
        rsp.set_scan_rsp = true;
        rsp.include_name = false;
        rsp.include_txpower = false;
        rsp.min_interval = 0x0006;
        rsp.max_interval = 0x0010;
        rsp.service_uuid_len = sizeof(UUID_SERVICE);
        rsp.p_service_uuid = (uint8_t *)UUID_SERVICE;
        rsp.flag = 0;

        (void)esp_ble_gap_set_device_name(s_dev_name);
        (void)esp_ble_gap_config_adv_data(&adv);
        (void)esp_ble_gap_config_adv_data(&rsp);
        {
            esp_gatt_srvc_id_t srvc_id;

            memset(&srvc_id, 0, sizeof(srvc_id));
            srvc_id.is_primary = true;
            srvc_id.id.inst_id = 0;
            srvc_id.id.uuid.len = ESP_UUID_LEN_128;
            memcpy(srvc_id.id.uuid.uuid.uuid128, UUID_SERVICE, sizeof(UUID_SERVICE));
            if (esp_ble_gatts_create_service(gatts_if, &srvc_id, 10) != ESP_OK) {
                ESP_LOGE(TAG, "create_service failed");
            }
        }
        break;
    }
    case ESP_GATTS_CREATE_EVT: {
        esp_bt_uuid_t uuid;

        if (param->create.status != ESP_GATT_OK) {
            ESP_LOGE(TAG, "create service failed: %d", (int)param->create.status);
            break;
        }
        s_service_handle = param->create.service_handle;
        memset(&uuid, 0, sizeof(uuid));
        uuid.len = ESP_UUID_LEN_128;
        memcpy(uuid.uuid.uuid128, UUID_WRITE, sizeof(UUID_WRITE));
        if (esp_ble_gatts_add_char(s_service_handle, &uuid,
                                   ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
                                   ESP_GATT_CHAR_PROP_BIT_WRITE | ESP_GATT_CHAR_PROP_BIT_WRITE_NR,
                                   &s_write_val, NULL) != ESP_OK) {
            ESP_LOGE(TAG, "add write char failed");
        }
        break;
    }
    case ESP_GATTS_ADD_CHAR_EVT: {
        if (param->add_char.status != ESP_GATT_OK) {
            ESP_LOGE(TAG, "add_char failed: %d", (int)param->add_char.status);
            break;
        }
        if (s_write_handle == 0) {
            esp_bt_uuid_t uuid;

            s_write_handle = param->add_char.attr_handle;
            memset(&uuid, 0, sizeof(uuid));
            uuid.len = ESP_UUID_LEN_128;
            memcpy(uuid.uuid.uuid128, UUID_NOTIFY, sizeof(UUID_NOTIFY));
            if (esp_ble_gatts_add_char(s_service_handle, &uuid,
                                       ESP_GATT_PERM_READ,
                                       ESP_GATT_CHAR_PROP_BIT_NOTIFY,
                                       &s_notify_val, NULL) != ESP_OK) {
                ESP_LOGE(TAG, "add notify char failed");
            }
        } else if (s_notify_handle == 0) {
            esp_bt_uuid_t descr;

            s_notify_handle = param->add_char.attr_handle;
            memset(&descr, 0, sizeof(descr));
            descr.len = ESP_UUID_LEN_16;
            descr.uuid.uuid16 = ESP_GATT_UUID_CHAR_CLIENT_CONFIG;
            if (esp_ble_gatts_add_char_descr(s_service_handle, &descr,
                                             ESP_GATT_PERM_READ | ESP_GATT_PERM_WRITE,
                                             &s_cccd_val, NULL) != ESP_OK) {
                ESP_LOGE(TAG, "add CCCD failed");
            }
        }
        break;
    }
    case ESP_GATTS_ADD_CHAR_DESCR_EVT:
        if (param->add_char_descr.status == ESP_GATT_OK) {
            s_cccd_handle = param->add_char_descr.attr_handle;
            if (esp_ble_gatts_start_service(s_service_handle) != ESP_OK) {
                ESP_LOGE(TAG, "start_service failed");
            }
        } else {
            ESP_LOGE(TAG, "add descriptor failed: %d", (int)param->add_char_descr.status);
        }
        break;
    case ESP_GATTS_START_EVT:
        if (param->start.status == ESP_GATT_OK) {
            s_service_started = true;
            ESP_LOGI(TAG, "service started (write=0x%04x notify=0x%04x cccd=0x%04x)",
                     (unsigned)s_write_handle, (unsigned)s_notify_handle, (unsigned)s_cccd_handle);
            gatts_start_adv();
        }
        break;
    case ESP_GATTS_CONNECT_EVT:
        /* Bluedroid also reports GATTC-initiated links (e.g. the BLE HID
         * keyboard, ESP = master -> link_role 0) to the GATTS callback. Only
         * the peripheral-role link from the phone control terminal is ours. */
        if (s_connected || param->connect.link_role == 0) {
            ESP_LOGI(TAG, "ignoring non-control link (conn_id=%u role=%u)",
                     (unsigned)param->connect.conn_id, (unsigned)param->connect.link_role);
            break;
        }
        s_conn_id = param->connect.conn_id;
        s_connected = true;
        s_notify_on = false;
        s_mtu = 23;
        s_adv_active = false;
        (void)xSemaphoreTake(s_conf_sem, 0);
        if (s_rx != NULL) {
            (void)xStreamBufferReset(s_rx);
        }
        ESP_LOGI(TAG, "control terminal connected (conn_id=%u, bda=%02x:%02x:%02x:%02x:%02x:%02x)",
                 (unsigned)s_conn_id, param->connect.remote_bda[0], param->connect.remote_bda[1],
                 param->connect.remote_bda[2], param->connect.remote_bda[3],
                 param->connect.remote_bda[4], param->connect.remote_bda[5]);
        printf("[ctrl] phone connected over BLE GATT\n");
        break;
    case ESP_GATTS_DISCONNECT_EVT:
        if (param->disconnect.conn_id == s_conn_id) {
            s_connected = false;
            s_notify_on = false;
            s_conn_id = 0xFFFF;
            s_mtu = 23;
            s_adv_active = false;
            gatts_tx_flush();
            if (s_rx != NULL) {
                (void)xStreamBufferReset(s_rx);
            }
            (void)xSemaphoreGive(s_conf_sem);
            ESP_LOGI(TAG, "control terminal disconnected (reason=0x%x); restarting advertising",
                     (unsigned)param->disconnect.reason);
            printf("[ctrl] phone disconnected; advertising wifihid-ctrl\n");
            gatts_start_adv();
        }
        break;
    case ESP_GATTS_MTU_EVT:
        s_mtu = param->mtu.mtu > 23 ? param->mtu.mtu : 23;
        ESP_LOGI(TAG, "MTU = %u", (unsigned)s_mtu);
        break;
    case ESP_GATTS_WRITE_EVT:
        gatts_handle_write(gatts_if, param);
        break;
    case ESP_GATTS_CONF_EVT:
        (void)xSemaphoreGive(s_conf_sem);
        break;
    default:
        break;
    }
}

esp_err_t wh_gatts_init(const char *dev_name)
{
    BaseType_t ok;

    snprintf(s_dev_name, sizeof(s_dev_name), "%s", dev_name != NULL ? dev_name : "wifihid-ctrl");
    s_rx = xStreamBufferCreate(WH_GATTS_RX_BUF, 1);
    s_tx_q = xQueueCreate(WH_GATTS_TX_DEPTH, sizeof(gatts_tx_msg_t *));
    s_conf_sem = xSemaphoreCreateBinary();
    if (s_rx == NULL || s_tx_q == NULL || s_conf_sem == NULL) {
        ESP_LOGE(TAG, "out of memory");
        return ESP_ERR_NO_MEM;
    }
    /* 5120 B: large (~1 KB) state snapshots + Bluedroid's notify path exceed the
     * old 3072 B stack (observed "Stack protection fault" in wh_gatts_tx). */
    ok = xTaskCreate(gatts_tx_task, "wh_gatts_tx", 5120, NULL, 5, NULL);
    if (ok != pdPASS) {
        ESP_LOGE(TAG, "failed to create TX task");
        return ESP_ERR_NO_MEM;
    }
    if (esp_ble_gatts_register_callback(gatts_event_handler) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ble_gatts_register_callback failed");
        return ESP_FAIL;
    }
    if (esp_ble_gatts_app_register(WH_GATTS_APP_ID) != ESP_OK) {
        ESP_LOGE(TAG, "esp_ble_gatts_app_register failed");
        return ESP_FAIL;
    }
    return ESP_OK;
}

bool wh_gatts_connected(void)
{
    return s_connected;
}

uint16_t wh_gatts_mtu(void)
{
    return s_mtu;
}

int wh_gatts_send_frame(const char *json)
{
    size_t len;
    gatts_tx_msg_t *msg;

    if (json == NULL || !s_connected || s_tx_q == NULL) {
        return -1;
    }
    len = strlen(json);
    while (len > 0 && (json[len - 1] == '\n' || json[len - 1] == '\r')) {
        len--;
    }
    if (len == 0 || len + 1 > WH_GATTS_TX_MAX - 1) {
        ESP_LOGW(TAG, "frame too large (%u bytes), dropped", (unsigned)len);
        return -1;
    }
    msg = malloc(sizeof(*msg) + len + 1);
    if (msg == NULL) {
        return -1;
    }
    msg->len = (uint16_t)(len + 1);
    memcpy(msg->data, json, len);
    msg->data[len] = '\n';
    /* Wait for queue space instead of dropping events such as kbd_scan_done. */
    if (xQueueSend(s_tx_q, &msg, pdMS_TO_TICKS(1500)) != pdTRUE) {
        ESP_LOGW(TAG, "tx queue full for 1.5 s, dropping frame (%u bytes)", (unsigned)len);
        free(msg);
        return -1;
    }
    return 0;
}

int wh_gatts_read_byte(uint8_t *out, uint32_t timeout_ms)
{
    size_t n;

    if (out == NULL || s_rx == NULL) {
        return 0;
    }
    n = xStreamBufferReceive(s_rx, out, 1, pdMS_TO_TICKS(timeout_ms));
    return n == 1 ? 1 : 0;
}

#else /* !CONFIG_BT_GATTS_ENABLE */

esp_err_t wh_gatts_init(const char *dev_name)
{
    (void)dev_name;
    return ESP_ERR_NOT_SUPPORTED;
}

bool wh_gatts_connected(void)
{
    return false;
}

uint16_t wh_gatts_mtu(void)
{
    return 23;
}

int wh_gatts_send_frame(const char *json)
{
    (void)json;
    return -1;
}

int wh_gatts_read_byte(uint8_t *out, uint32_t timeout_ms)
{
    (void)out;
    (void)timeout_ms;
    return 0;
}

#endif /* CONFIG_BT_GATTS_ENABLE */
