/* ESP32-C3 OTA engine. See wh_ota_fw.h and docs/ota.md. */
#include "wh_ota_fw.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "esp_app_format.h"
#include "esp_heap_caps.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "wh_crypto.h"
#include "wh_ed25519.h"
#include "wh_ota.h"

#ifndef CONFIG_WH_FW_VERSION
#define CONFIG_WH_FW_VERSION "0.9.0"
#endif
#ifndef CONFIG_WH_FW_BUILD
#define CONFIG_WH_FW_BUILD "dev"
#endif
#ifndef CONFIG_WH_HW_VERSION
#define CONFIG_WH_HW_VERSION "esp32-c3-devkitm-1"
#endif
/*
 * Development release key (public half only). Release builds must override it
 * with -DWH_OTA_PUBKEY_HEX="<64 hex>" and keep the private key outside the
 * repository (CI secret). See docs/ota.md §6.
 */
#ifndef WH_OTA_PUBKEY_HEX
#define WH_OTA_PUBKEY_HEX \
    "b40209e5c7f0efa0ac89a834be0fe41d0309786714d22f6a273b7f039639a7a3"
#endif

#define TAG "wh-ota"
#define OTA_NS "otarec"
#define OTA_REC_MAGIC 0x42524b4fu /* "BRKO" */
#define OTA_REC_VERSION 1u
#define MANIFEST_MAX 8192u
#define SIG_MAX 256u
#define IMAGE_CHUNK 4096u
#define DOWNLOAD_ATTEMPTS 3u
#define HEALTH_DELAY_MS 20000u
#define PROGRESS_EVENT_MS 2000u

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint8_t state;
    uint8_t rollback;
    char target[WH_OTA_VERSION_LEN];
    char previous[WH_OTA_VERSION_LEN];
    char error_code[24];
    char error_message[96];
    char channel[8];
    char url[WH_OTA_URL_LEN];
    uint32_t attempts;
} wh_ota_rec_t;

typedef struct {
    bool pending;
    bool check_only;
    bool allow_downgrade;
    char url[WH_OTA_URL_LEN];
} wh_ota_req_t;

static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static TaskHandle_t s_health_task;
static wh_ota_status_t s_status;
static wh_ota_req_t s_req;
static wh_ota_rec_t s_rec;
static bool s_has_rec;
static volatile bool s_cancel;
static wh_ota_event_fn s_event;
static wh_ota_health_fn s_health;
static wh_ota_release_inputs_fn s_release;
static uint8_t s_pub[WH_ED25519_PUBLIC_KEY_SIZE];
static bool s_pub_ok;
static uint8_t s_manifest[MANIFEST_MAX];
static uint32_t s_last_progress_ms;
static uint8_t s_last_progress_pct;

/* ------------------------------------------------------------------------- */
/* status + persistence                                                      */
/* ------------------------------------------------------------------------- */

static void status_snapshot(wh_ota_status_t *out)
{
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    *out = s_status;
    if (out->state == WH_OTA_CHECKING || out->state == WH_OTA_DOWNLOADING ||
        out->state == WH_OTA_VERIFYING || out->state == WH_OTA_READY ||
        out->state == WH_OTA_REBOOTING) {
        out->busy = true;
    }
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void rec_from_status(wh_ota_rec_t *r, const wh_ota_status_t *st)
{
    memset(r, 0, sizeof(*r));
    r->magic = OTA_REC_MAGIC;
    r->version = OTA_REC_VERSION;
    r->state = (uint8_t)st->state;
    r->rollback = st->rollback ? 1 : 0;
    snprintf(r->target, sizeof(r->target), "%s", st->target_version);
    snprintf(r->previous, sizeof(r->previous), "%s", st->previous_version);
    snprintf(r->error_code, sizeof(r->error_code), "%s", st->error_code);
    snprintf(r->error_message, sizeof(r->error_message), "%s", st->error_message);
    snprintf(r->channel, sizeof(r->channel), "%s", st->channel);
    snprintf(r->url, sizeof(r->url), "%s", st->manifest_url);
    r->attempts = st->attempt;
}

static void rec_save(const wh_ota_status_t *st)
{
    nvs_handle_t nvs;
    wh_ota_rec_t rec;

    rec_from_status(&rec, st);
    if (nvs_open(OTA_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        ESP_LOGW(TAG, "cannot open NVS namespace %s; result not persisted", OTA_NS);
        return;
    }
    if (nvs_set_blob(nvs, "rec", &rec, sizeof(rec)) != ESP_OK ||
        nvs_commit(nvs) != ESP_OK) {
        ESP_LOGW(TAG, "cannot persist OTA result");
    }
    nvs_close(nvs);
}

static void rec_clear(void)
{
    nvs_handle_t nvs;

    if (nvs_open(OTA_NS, NVS_READWRITE, &nvs) == ESP_OK) {
        (void)nvs_erase_key(nvs, "rec");
        (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

static void rec_load(void)
{
    nvs_handle_t nvs;
    wh_ota_rec_t rec;
    size_t len = sizeof(rec);

    memset(&s_rec, 0, sizeof(s_rec));
    s_has_rec = false;
    if (nvs_open(OTA_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    if (nvs_get_blob(nvs, "rec", &rec, &len) == ESP_OK && len == sizeof(rec) &&
        rec.magic == OTA_REC_MAGIC && rec.version == OTA_REC_VERSION) {
        s_rec = rec;
        s_has_rec = true;
    }
    nvs_close(nvs);
}

static void notify_event(const wh_ota_status_t *st)
{
    if (s_event != NULL) {
        s_event(st);
    }
}

/* Must be called with s_lock released (it re-locks to publish). */
static void set_state(wh_ota_state_t st, const char *code, const char *msg)
{
    wh_ota_status_t copy;

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    s_status.state = st;
    snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", code != NULL ? code : "");
    snprintf(s_status.error_message, sizeof(s_status.error_message), "%s",
             msg != NULL ? msg : "");
    s_status.busy = wh_ota_state_busy(st);
    if (st != WH_OTA_ROLLED_BACK) {
        /* rollback flag is sticky until a new update starts */
    }
    if (st == WH_OTA_CHECKING) {
        s_status.done_bytes = 0;
        s_status.total_bytes = 0;
        s_status.percent = 0;
        s_status.available = false;
    }
    copy = s_status;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    rec_save(&copy);
    notify_event(&copy);
}

static void set_error(wh_ota_state_t st, const char *code, const char *msg)
{
    set_state(st, code, msg);
}

static void set_progress(uint64_t done, uint64_t total)
{
    wh_ota_status_t copy;
    uint32_t now = (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);

    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    s_status.done_bytes = done;
    s_status.total_bytes = total;
    s_status.percent = wh_ota_percent(done, total);
    copy = s_status;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    if (copy.percent != s_last_progress_pct &&
        (now - s_last_progress_ms >= PROGRESS_EVENT_MS || copy.percent == 100)) {
        s_last_progress_pct = copy.percent;
        s_last_progress_ms = now;
        notify_event(&copy);
    }
}

/* ------------------------------------------------------------------------- */
/* HTTP helpers                                                              */
/* ------------------------------------------------------------------------- */

static esp_http_client_handle_t http_open(const char *url, char *err, size_t errlen)
{
    esp_http_client_config_t cfg = {
        .url = url,
        .timeout_ms = 30000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .keep_alive_enable = false,
    };
    esp_http_client_handle_t c = esp_http_client_init(&cfg);
    esp_err_t e;

    if (c == NULL) {
        snprintf(err, errlen, "cannot create HTTP client");
        return NULL;
    }
    e = esp_http_client_open(c, 0);
    if (e != ESP_OK) {
        snprintf(err, errlen, "HTTPS open failed: %s", esp_err_to_name(e));
        esp_http_client_cleanup(c);
        return NULL;
    }
    (void)esp_http_client_fetch_headers(c);
    if (esp_http_client_get_status_code(c) != 200) {
        snprintf(err, errlen, "HTTP status %d", esp_http_client_get_status_code(c));
        esp_http_client_cleanup(c);
        return NULL;
    }
    if (esp_http_client_get_transport_type(c) != HTTP_TRANSPORT_OVER_SSL) {
        /* Redirects must never downgrade the transport to plain HTTP. */
        snprintf(err, errlen, "refusing non-TLS final URL");
        esp_http_client_cleanup(c);
        return NULL;
    }
    return c;
}

static esp_err_t http_get_buffer(const char *url, uint8_t *buf, size_t cap, size_t *out_len,
                                 char *err, size_t errlen)
{
    esp_http_client_handle_t c = http_open(url, err, errlen);
    int content_length;
    size_t len = 0;

    if (c == NULL) {
        return ESP_FAIL;
    }
    content_length = esp_http_client_get_content_length(c);
    if (content_length > (int)cap) {
        snprintf(err, errlen, "response too large (%d > %u)", content_length, (unsigned)cap);
        esp_http_client_cleanup(c);
        return ESP_ERR_INVALID_SIZE;
    }
    while (len < cap) {
        int r = esp_http_client_read(c, (char *)buf + len, (int)(cap - len));

        if (r < 0) {
            snprintf(err, errlen, "read failed: %s", esp_err_to_name((esp_err_t)r));
            esp_http_client_cleanup(c);
            return ESP_FAIL;
        }
        if (r == 0) {
            break;
        }
        len += (size_t)r;
    }
    if (content_length >= 0 && len != (size_t)content_length) {
        snprintf(err, errlen, "short response (%u of %d bytes)", (unsigned)len, content_length);
        esp_http_client_cleanup(c);
        return ESP_FAIL;
    }
    if (len == cap && !esp_http_client_is_complete_data_received(c)) {
        snprintf(err, errlen, "response exceeds %u bytes", (unsigned)cap);
        esp_http_client_cleanup(c);
        return ESP_ERR_INVALID_SIZE;
    }
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    *out_len = len;
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* manifest verification                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    char schema[32];
    char chip[16];
    char hardware[128];
    char version[WH_OTA_VERSION_LEN];
    char channel[8];
    char sha256[65];
    char url[WH_OTA_URL_LEN];
    char notes[WH_OTA_NOTES_LEN];
    uint64_t size;
} manifest_t;

static bool get_str(const cJSON *root, const char *key, char *out, size_t cap)
{
    const cJSON *j = cJSON_GetObjectItemCaseSensitive(root, key);

    if (!cJSON_IsString(j) || j->valuestring == NULL) {
        return false;
    }
    snprintf(out, cap, "%s", j->valuestring);
    return true;
}

static bool get_hardware(const cJSON *root, char *out, size_t cap)
{
    const cJSON *j = cJSON_GetObjectItemCaseSensitive(root, "hardware");
    size_t used = 0;

    out[0] = '\0';
    if (cJSON_IsString(j) && j->valuestring != NULL) {
        snprintf(out, cap, "%s", j->valuestring);
        return true;
    }
    if (!cJSON_IsArray(j)) {
        return false;
    }
    cJSON *item = NULL;

    cJSON_ArrayForEach(item, j) {
        if (!cJSON_IsString(item) || item->valuestring == NULL) {
            continue;
        }
        if (used > 0 && used + 1 < cap) {
            out[used++] = ',';
        }
        size_t n = strlen(item->valuestring);

        if (used + n + 1 > cap) {
            n = cap - used - 1;
        }
        memcpy(out + used, item->valuestring, n);
        used += n;
    }
    out[used] = '\0';
    return used > 0;
}

static int base64_decode(const char *in, uint8_t *out, size_t out_cap)
{
    /* Minimal base64 (no whitespace inside the token except line wraps). */
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t olen = 0;
    uint32_t acc = 0;
    int bits = 0;

    for (const char *p = in; *p != '\0'; p++) {
        int v;

        if (*p == '\n' || *p == '\r' || *p == ' ' || *p == '\t') {
            continue;
        }
        if (*p == '=') {
            break;
        }
        const char *q = strchr(tbl, *p);

        if (q == NULL) {
            return -1;
        }
        v = (int)(q - tbl);
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (olen >= out_cap) {
                return -1;
            }
            out[olen++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    return (int)olen;
}

static void build_sig_url(const char *manifest_url, char *out, size_t cap)
{
    const char *q = strchr(manifest_url, '?');

    if (q == NULL) {
        snprintf(out, cap, "%s.sig", manifest_url);
        return;
    }
    size_t head = (size_t)(q - manifest_url);

    if (head + 5 >= cap) {
        snprintf(out, cap, "%s", manifest_url);
        return;
    }
    memcpy(out, manifest_url, head);
    memcpy(out + head, ".sig", 4);
    snprintf(out + head + 4, cap - head - 4, "%s", q);
}

static wh_ota_reject_t parse_and_check_manifest(const uint8_t *raw, size_t raw_len,
                                                const char *manifest_url,
                                                const char *running_version,
                                                bool allow_downgrade,
                                                uint64_t partition_size,
                                                manifest_t *m, char *err, size_t errlen)
{
    char sig_url[WH_OTA_URL_LEN + 8];
    uint8_t sig_buf[SIG_MAX + 1];
    size_t sig_len = 0;
    uint8_t sig[WH_ED25519_SIGNATURE_SIZE];
    int decoded;
    cJSON *root;
    cJSON *jsize;
    wh_ota_check_t chk;
    wh_ota_reject_t rej;

    if (raw_len == 0 || raw_len > MANIFEST_MAX) {
        snprintf(err, errlen, "manifest missing or too large");
        return WH_OTA_REJECT_SCHEMA;
    }
    if (!s_pub_ok) {
        snprintf(err, errlen, "OTA public key is not configured");
        return WH_OTA_REJECT_SIGNATURE;
    }
    build_sig_url(manifest_url, sig_url, sizeof(sig_url));
    if (http_get_buffer(sig_url, sig_buf, SIG_MAX, &sig_len, err, errlen) != ESP_OK) {
        return WH_OTA_REJECT_SIGNATURE;
    }
    sig_buf[sig_len] = '\0';
    decoded = base64_decode((const char *)sig_buf, sig, sizeof(sig));
    if (decoded != (int)sizeof(sig)) {
        snprintf(err, errlen, "signature file is not a 64-byte Ed25519 signature");
        return WH_OTA_REJECT_SIGNATURE;
    }
    if (wh_ed25519_verify(s_pub, raw, raw_len, sig) != 0) {
        snprintf(err, errlen, "manifest Ed25519 signature verification failed");
        return WH_OTA_REJECT_SIGNATURE;
    }

    root = cJSON_ParseWithLength((const char *)raw, raw_len);
    if (root == NULL) {
        snprintf(err, errlen, "manifest is not valid JSON");
        return WH_OTA_REJECT_SCHEMA;
    }
    memset(m, 0, sizeof(*m));
    if (!get_str(root, "schema", m->schema, sizeof(m->schema)) ||
        !get_str(root, "chip", m->chip, sizeof(m->chip)) ||
        !get_hardware(root, m->hardware, sizeof(m->hardware)) ||
        !get_str(root, "version", m->version, sizeof(m->version)) ||
        !get_str(root, "channel", m->channel, sizeof(m->channel)) ||
        !get_str(root, "sha256", m->sha256, sizeof(m->sha256)) ||
        !get_str(root, "url", m->url, sizeof(m->url))) {
        cJSON_Delete(root);
        snprintf(err, errlen, "manifest is missing a required field");
        return WH_OTA_REJECT_SCHEMA;
    }
    (void)get_str(root, "notes", m->notes, sizeof(m->notes));
    jsize = cJSON_GetObjectItemCaseSensitive(root, "size");
    if (!cJSON_IsNumber(jsize) || jsize->valuedouble < 0) {
        cJSON_Delete(root);
        snprintf(err, errlen, "manifest size is missing or invalid");
        return WH_OTA_REJECT_SIZE;
    }
    m->size = (uint64_t)jsize->valuedouble;
    cJSON_Delete(root);

    memset(&chk, 0, sizeof(chk));
    chk.schema = m->schema;
    chk.chip = m->chip;
    chk.hardware = CONFIG_WH_HW_VERSION;
    chk.compatible = m->hardware;
    chk.size = m->size;
    chk.sha256 = m->sha256;
    chk.url = m->url;
    chk.version = m->version;
    chk.running_version = running_version;
    chk.partition_size = partition_size;
    chk.channel = m->channel;
    chk.signature_ok = true;
    chk.allow_downgrade = allow_downgrade;
    rej = wh_ota_check_fields(&chk);
    if (rej != WH_OTA_ACCEPT) {
        snprintf(err, errlen, "%s", wh_ota_reject_message(rej));
    }
    return rej;
}

static esp_err_t load_manifest(const char *manifest_url, bool allow_downgrade,
                               manifest_t *m, char *err, size_t errlen)
{
    size_t len = 0;
    wh_ota_reject_t rej;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);

    if (part == NULL) {
        snprintf(err, errlen, "no inactive OTA slot (factory-only partition table)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    printf("[ota] heap before manifest: free=%u largest=%u\n",
           (unsigned)esp_get_free_heap_size(),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
    if (http_get_buffer(manifest_url, s_manifest, MANIFEST_MAX, &len, err, errlen) != ESP_OK) {
        return ESP_FAIL;
    }
    rej = parse_and_check_manifest(s_manifest, len, manifest_url, wh_ota_current_version(),
                                   allow_downgrade, part->size, m, err, errlen);
    if (rej != WH_OTA_ACCEPT) {
        return (rej == WH_OTA_REJECT_DOWNGRADE) ? ESP_ERR_NOT_ALLOWED : ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------------- */
/* image download                                                            */
/* ------------------------------------------------------------------------- */

static esp_err_t download_image(const manifest_t *m, const esp_partition_t *part,
                                char *err, size_t errlen)
{
    for (uint32_t attempt = 1; attempt <= DOWNLOAD_ATTEMPTS; attempt++) {
        esp_http_client_handle_t c = NULL;
        esp_ota_handle_t otah = 0;
        static uint8_t chunk[IMAGE_CHUNK];
        uint8_t digest[32];
        wh_sha256_ctx sha;
        uint64_t done = 0;
        int content_length;
        esp_err_t err_ret = ESP_OK;
        bool io_error = false;

        if (s_cancel) {
            snprintf(err, errlen, "cancelled");
            return ESP_ERR_INVALID_STATE;
        }
        {
            wh_ota_status_t st;
            status_snapshot(&st);
            st.attempt = attempt;
            if (s_lock != NULL) {
                xSemaphoreTake(s_lock, portMAX_DELAY);
            }
            s_status.attempt = attempt;
            if (s_lock != NULL) {
                xSemaphoreGive(s_lock);
            }
            notify_event(&st);
        }
        printf("[ota] heap before download: free=%u largest=%u min=%u\n",
               (unsigned)esp_get_free_heap_size(),
               (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
               (unsigned)esp_get_minimum_free_heap_size());
        if (esp_ota_begin(part, m->size, &otah) != ESP_OK) {
            snprintf(err, errlen, "esp_ota_begin failed (flash write/erase)");
            return ESP_FAIL;
        }
        wh_sha256_init(&sha);
        c = http_open(m->url, err, errlen);
        if (c == NULL) {
            esp_ota_abort(otah);
            if (attempt < DOWNLOAD_ATTEMPTS) {
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            return ESP_FAIL;
        }
        content_length = esp_http_client_get_content_length(c);
        if (content_length >= 0 && (uint64_t)content_length != m->size) {
            snprintf(err, errlen, "image length %d does not match manifest %llu",
                     content_length, (unsigned long long)m->size);
            esp_http_client_cleanup(c);
            esp_ota_abort(otah);
            return ESP_ERR_INVALID_SIZE;
        }
        set_state(WH_OTA_DOWNLOADING, NULL, NULL);
        while (done < m->size) {
            int r;

            if (s_cancel) {
                snprintf(err, errlen, "cancelled");
                err_ret = ESP_ERR_INVALID_STATE;
                break;
            }
            r = esp_http_client_read(c, (char *)chunk, sizeof(chunk));
            if (r < 0) {
                snprintf(err, errlen, "read failed: %s", esp_err_to_name((esp_err_t)r));
                io_error = true;
                err_ret = ESP_FAIL;
                break;
            }
            if (r == 0) {
                snprintf(err, errlen, "download ended at %llu/%llu bytes",
                         (unsigned long long)done, (unsigned long long)m->size);
                io_error = true;
                err_ret = ESP_ERR_INVALID_SIZE;
                break;
            }
            wh_sha256_update(&sha, chunk, (size_t)r);
            if (esp_ota_write(otah, chunk, (size_t)r) != ESP_OK) {
                snprintf(err, errlen, "esp_ota_write failed at %llu bytes",
                         (unsigned long long)done);
                err_ret = ESP_FAIL;
                break;
            }
            done += (uint64_t)r;
            set_progress(done, m->size);
        }
        esp_http_client_close(c);
        esp_http_client_cleanup(c);
        if (err_ret == ESP_ERR_INVALID_STATE || s_cancel) {
            esp_ota_abort(otah);
            snprintf(err, errlen, "cancelled");
            return ESP_ERR_INVALID_STATE;
        }
        if (err_ret != ESP_OK) {
            esp_ota_abort(otah);
            if (io_error && attempt < DOWNLOAD_ATTEMPTS) {
                ESP_LOGW(TAG, "download attempt %u failed: %s (retrying)", (unsigned)attempt, err);
                vTaskDelay(pdMS_TO_TICKS(1000));
                continue;
            }
            return err_ret;
        }
        if (done != m->size) {
            snprintf(err, errlen, "short image (%llu/%llu)", (unsigned long long)done,
                     (unsigned long long)m->size);
            esp_ota_abort(otah);
            return ESP_ERR_INVALID_SIZE;
        }
        set_state(WH_OTA_VERIFYING, NULL, NULL);
        wh_sha256_final(&sha, digest);
        {
            char hex[65];

            wh_hex_encode(digest, 32, hex);
            if (strcasecmp(hex, m->sha256) != 0) {
                esp_ota_abort(otah);
                snprintf(err, errlen, "SHA-256 mismatch (got %.16s...)", hex);
                return ESP_ERR_INVALID_CRC;
            }
        }
        if (esp_ota_end(otah) != ESP_OK) {
            snprintf(err, errlen, "esp_ota_end rejected the image (format/checksum)");
            return ESP_ERR_INVALID_ARG; /* handle already freed by esp_ota_end */
        }
        {
            esp_image_header_t hdr;

            if (esp_partition_read(part, 0, &hdr, sizeof(hdr)) != ESP_OK ||
                hdr.magic != ESP_IMAGE_HEADER_MAGIC) {
                snprintf(err, errlen, "image header unreadable after write");
                return ESP_ERR_INVALID_ARG;
            }
            if (hdr.chip_id != ESP_CHIP_ID_ESP32C3) {
                snprintf(err, errlen, "image chip id %u is not ESP32-C3", (unsigned)hdr.chip_id);
                return WH_OTA_REJECT_CHIP;
            }
        }
        return ESP_OK;
    }
    return ESP_FAIL;
}

/* ------------------------------------------------------------------------- */
/* update worker                                                             */
/* ------------------------------------------------------------------------- */

static void run_check(const wh_ota_req_t *req)
{
    manifest_t m;
    char err[96];

    set_state(WH_OTA_CHECKING, NULL, NULL);
    if (load_manifest(req->url, false, &m, err, sizeof(err)) != ESP_OK) {
        set_error(WH_OTA_FAILED, s_cancel ? "cancelled" : "check_failed", err);
        return;
    }
    if (s_cancel) {
        set_error(WH_OTA_FAILED, "cancelled", "升级已取消");
        return;
    }
    {
        wh_ota_status_t copy;

        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        snprintf(s_status.target_version, sizeof(s_status.target_version), "%s", m.version);
        snprintf(s_status.channel, sizeof(s_status.channel), "%s", m.channel);
        snprintf(s_status.notes, sizeof(s_status.notes), "%s", m.notes);
        snprintf(s_status.manifest_url, sizeof(s_status.manifest_url), "%s", req->url);
        s_status.image_bytes = m.size;
        s_status.total_bytes = m.size;
        s_status.available = true;
        s_status.attempt = 0;
        copy = s_status;
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }
        rec_save(&copy);
        set_state(WH_OTA_IDLE, NULL, NULL);
        printf("[ota] check: %s is available (%llu bytes, %s)\n", m.version,
               (unsigned long long)m.size, m.channel);
    }
}

static void run_update(const wh_ota_req_t *req)
{
    manifest_t m;
    char err[96];
    const esp_partition_t *part;

    if (s_release != NULL) {
        /* Drop any key/button that is currently held before the link pauses. */
        s_release();
    }
    set_state(WH_OTA_CHECKING, NULL, NULL);
    if (load_manifest(req->url, req->allow_downgrade, &m, err, sizeof(err)) != ESP_OK) {
        set_error(WH_OTA_FAILED, s_cancel ? "cancelled" : "check_failed", err);
        return;
    }
    if (s_cancel) {
        set_error(WH_OTA_FAILED, "cancelled", "升级已取消");
        return;
    }
    part = esp_ota_get_next_update_partition(NULL);
    if (part == NULL) {
        set_error(WH_OTA_FAILED, "no_slot", "没有可用的 OTA 分区");
        return;
    }
    {
        wh_ota_status_t copy;

        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        snprintf(s_status.previous_version, sizeof(s_status.previous_version), "%s",
                 wh_ota_current_version());
        snprintf(s_status.target_version, sizeof(s_status.target_version), "%s", m.version);
        snprintf(s_status.channel, sizeof(s_status.channel), "%s", m.channel);
        snprintf(s_status.notes, sizeof(s_status.notes), "%s", m.notes);
        snprintf(s_status.manifest_url, sizeof(s_status.manifest_url), "%s", req->url);
        s_status.image_bytes = m.size;
        s_status.total_bytes = m.size;
        s_status.available = true;
        s_status.rollback = false;
        copy = s_status;
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }
        rec_save(&copy);
    }
    printf("[ota] upgrading %s -> %s (%llu bytes, channel %s)\n",
           wh_ota_current_version(), m.version, (unsigned long long)m.size, m.channel);
    if (download_image(&m, part, err, sizeof(err)) != ESP_OK) {
        if (s_cancel) {
            set_error(WH_OTA_FAILED, "cancelled", "升级已取消（旧固件仍在运行）");
        } else {
            set_error(WH_OTA_FAILED, "download_failed", err);
        }
        printf("[ota] failed: %s\n", err);
        return;
    }
    {
        wh_ota_status_t copy;

        if (s_lock != NULL) {
            xSemaphoreTake(s_lock, portMAX_DELAY);
        }
        s_status.done_bytes = m.size;
        s_status.total_bytes = m.size;
        s_status.percent = 100;
        copy = s_status;
        if (s_lock != NULL) {
            xSemaphoreGive(s_lock);
        }
        notify_event(&copy);
    }
    if (esp_ota_set_boot_partition(part) != ESP_OK) {
        set_error(WH_OTA_FAILED, "set_boot_failed", "无法切换启动分区");
        return;
    }
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    snprintf(s_status.boot_partition, sizeof(s_status.boot_partition), "%s", part->label);
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    set_state(WH_OTA_READY, NULL, NULL);
    printf("[ota] image verified; boot partition -> %s; rebooting\n", part->label);
    vTaskDelay(pdMS_TO_TICKS(600));
    set_state(WH_OTA_REBOOTING, NULL, NULL);
    vTaskDelay(pdMS_TO_TICKS(200));
    esp_restart();
}

static void ota_task(void *arg)
{
    (void)arg;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (!s_req.pending) {
            continue;
        }
        s_req.pending = false;
        s_cancel = false;
        if (s_req.check_only) {
            run_check(&s_req);
        } else {
            run_update(&s_req);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* boot reconciliation + self test                                           */
/* ------------------------------------------------------------------------- */

static void health_task(void *arg)
{
    (void)arg;
    char reason[96] = "健康检查超时";

    vTaskDelay(pdMS_TO_TICKS(HEALTH_DELAY_MS));
#ifdef WH_OTA_TEST_FAIL_SELFTEST
    /* Build-only fault injection for the rollback acceptance test. Never set
     * in release builds; it is not a runtime command. */
    snprintf(reason, sizeof(reason), "forced self-test failure (WH_OTA_TEST_FAIL_SELFTEST)");
    bool healthy = false;
#else
    bool healthy = s_health != NULL && s_health(reason, sizeof(reason));
#endif
#ifdef WH_OTA_TEST_KEEP_FAILED
    if (!healthy) {
        printf("[ota] self-test failed (test build kept in the new image): %s\n", reason);
        set_error(WH_OTA_FAILED, "self_test_failed", reason);
        s_health_task = NULL;
        vTaskDelete(NULL);
        return;
    }
#endif
    if (healthy) {
        esp_err_t e = esp_ota_mark_app_valid_cancel_rollback();

        if (e != ESP_OK) {
            ESP_LOGW(TAG, "mark_app_valid failed: %s", esp_err_to_name(e));
            set_error(WH_OTA_FAILED, "mark_valid_failed", esp_err_to_name(e));
            return;
        }
        s_status.rollback = false;
        set_state(WH_OTA_SUCCESS, NULL, NULL);
        printf("[ota] new image self-test passed; marked valid (version %s, slot %s)\n",
               wh_ota_current_version(), s_status.running_partition);
    } else {
        printf("[ota] self-test FAILED: %s; rolling back\n", reason);
        set_error(WH_OTA_FAILED, "self_test_failed", reason);
        vTaskDelay(pdMS_TO_TICKS(200));
        esp_ota_mark_app_invalid_rollback_and_reboot();
        /* Only returns if rollback is disabled/unavailable. */
        ESP_LOGE(TAG, "rollback reboot did not happen; staying in the new image");
    }
    s_health_task = NULL;
    vTaskDelete(NULL);
}

static void boot_reconcile(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t img_state = ESP_OTA_IMG_UNDEFINED;
    bool pending = false;
    bool rolled = false;
    bool on_target = false;

    memset(&s_status, 0, sizeof(s_status));
    snprintf(s_status.current_version, sizeof(s_status.current_version), "%s",
             wh_ota_current_version());
    snprintf(s_status.running_partition, sizeof(s_status.running_partition), "%s",
             running != NULL ? running->label : "-");
    snprintf(s_status.boot_partition, sizeof(s_status.boot_partition), "%s",
             boot != NULL ? boot->label : "-");
    s_status.capable = other != NULL;
    s_status.partition_size = other != NULL ? other->size : 0;
    s_status.state = WH_OTA_IDLE;

    if (running != NULL) {
        s_status.pending_verify =
            esp_ota_get_state_partition(running, &img_state) == ESP_OK &&
            img_state == ESP_OTA_IMG_PENDING_VERIFY;
        pending = s_status.pending_verify;
    }
    rec_load();
    if (s_has_rec) {
        snprintf(s_status.target_version, sizeof(s_status.target_version), "%s", s_rec.target);
        snprintf(s_status.previous_version, sizeof(s_status.previous_version), "%s", s_rec.previous);
        snprintf(s_status.channel, sizeof(s_status.channel), "%s", s_rec.channel);
        snprintf(s_status.manifest_url, sizeof(s_status.manifest_url), "%s", s_rec.url);
        /* Restore the failure reason as well: without this the persisted
         * error_code/error_message were wiped on every reboot (and then
         * written back empty by rec_save below), so a failed update showed up
         * as FAILED with "unknown reason" after the device restarted. */
        snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", s_rec.error_code);
        snprintf(s_status.error_message, sizeof(s_status.error_message), "%s",
                 s_rec.error_message);
        s_status.attempt = s_rec.attempts;
        s_status.rollback = s_rec.rollback != 0;
        on_target = s_status.target_version[0] != '\0' &&
                    strcmp(s_status.target_version, wh_ota_current_version()) == 0;
        s_status.state = (s_rec.state <= (uint8_t)WH_OTA_ROLLED_BACK)
                             ? (wh_ota_state_t)s_rec.state
                             : WH_OTA_IDLE;
        if (s_status.state == WH_OTA_SUCCESS &&
            strcmp(s_status.target_version, wh_ota_current_version()) != 0) {
            /* The saved success belongs to another image (e.g. a manual USB
             * flash after an update); it is not this image's result. */
            s_status.state = WH_OTA_IDLE;
        }

        if (!pending && other != NULL && running != NULL &&
            s_status.target_version[0] != '\0' &&
            strcmp(s_status.target_version, wh_ota_current_version()) != 0) {
            esp_ota_img_states_t other_state = ESP_OTA_IMG_UNDEFINED;

            /* The bootloader marks the image that failed its self-test ABORTED
             * (or INVALID) before booting this slot again. That is the only
             * trustworthy rollback signal; a plain download failure never
             * changes the other slot's state. */
            if (esp_ota_get_state_partition(other, &other_state) == ESP_OK &&
                (other_state == ESP_OTA_IMG_ABORTED || other_state == ESP_OTA_IMG_INVALID)) {
                rolled = true;
            }
        }
        if (s_status.state == WH_OTA_SELF_TEST && !pending &&
            strcmp(s_status.target_version, wh_ota_current_version()) == 0) {
            /* We are in the new image but the mark was interrupted; re-run the
             * local health check instead of trusting app_main entry. */
            pending = true;
            s_status.pending_verify = true;
        }
        if (rolled) {
            if (s_status.state == WH_OTA_FAILED && s_rec.error_message[0] != '\0') {
                /* Keep the reason the failed image persisted before rollback. */
                snprintf(s_status.error_code, sizeof(s_status.error_code), "%s",
                         s_rec.error_code[0] ? s_rec.error_code : "rolled_back");
                snprintf(s_status.error_message, sizeof(s_status.error_message), "%s",
                         s_rec.error_message);
            } else {
                snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", "rolled_back");
                snprintf(s_status.error_message, sizeof(s_status.error_message),
                         "新固件未通过自检，已自动回滚到 %s", wh_ota_current_version());
            }
            s_status.state = WH_OTA_ROLLED_BACK;
            s_status.rollback = true;
        } else if (on_target && pending) {
            /* The new image is running and the bootloader still expects the
             * local health check: this is a normal first boot, not an
             * interrupted reboot. */
            s_status.state = WH_OTA_SELF_TEST;
            s_status.pending_verify = true;
            snprintf(s_status.target_version, sizeof(s_status.target_version), "%s",
                     wh_ota_current_version());
        } else if (on_target &&
                   (s_status.state == WH_OTA_READY || s_status.state == WH_OTA_REBOOTING ||
                    (s_status.state == WH_OTA_FAILED &&
                     strcmp(s_status.error_code, "reboot_interrupted") == 0))) {
            /* The target image booted and the bootloader no longer considers
             * it pending, so the update succeeded. The record was written just
             * before the reboot and the old status path never updated it, which
             * previously surfaced as FAILED/"reboot_interrupted" in the App. */
            s_status.state = WH_OTA_SUCCESS;
            s_status.error_code[0] = '\0';
            s_status.error_message[0] = '\0';
        } else if (s_status.state == WH_OTA_READY || s_status.state == WH_OTA_REBOOTING) {
            /* Reboot was interrupted before the new image booted; the old
             * firmware must still be running. */
            snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", "reboot_interrupted");
            snprintf(s_status.error_message, sizeof(s_status.error_message),
                     "升级在重启前被中断，旧固件继续运行");
            s_status.state = WH_OTA_FAILED;
        } else if (s_status.state == WH_OTA_CHECKING ||
                   s_status.state == WH_OTA_DOWNLOADING ||
                   s_status.state == WH_OTA_VERIFYING) {
            snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", "power_loss");
            snprintf(s_status.error_message, sizeof(s_status.error_message),
                     "升级过程中断电/重启，旧固件保持可启动");
            s_status.state = WH_OTA_FAILED;
        } else if (pending) {
            s_status.state = WH_OTA_SELF_TEST;
        }
    } else if (pending) {
        s_status.state = WH_OTA_SELF_TEST;
        snprintf(s_status.target_version, sizeof(s_status.target_version), "%s",
                 wh_ota_current_version());
    }
    s_status.busy = wh_ota_state_busy(s_status.state);
    s_status.available = s_status.state == WH_OTA_IDLE && s_has_rec &&
                         strcmp(s_status.target_version, wh_ota_current_version()) > 0;
    rec_save(&s_status);
    if (pending && s_health_task == NULL) {
        xTaskCreate(health_task, "wh_ota_health", 8192, NULL, 3, &s_health_task);
    }
}

/* ------------------------------------------------------------------------- */
/* public API                                                                */
/* ------------------------------------------------------------------------- */

const char *wh_ota_current_version(void)
{
    return CONFIG_WH_FW_VERSION;
}

const char *wh_ota_current_build(void)
{
    return CONFIG_WH_FW_BUILD;
}

void wh_ota_get_status(wh_ota_status_t *out)
{
    status_snapshot(out);
}

bool wh_ota_busy(void)
{
    wh_ota_status_t st;

    status_snapshot(&st);
    return st.busy;
}

esp_err_t wh_ota_init(wh_ota_event_fn on_event, wh_ota_health_fn health,
                     wh_ota_release_inputs_fn release_inputs)
{
    static bool pub_checked;

    s_event = on_event;
    s_health = health;
    s_release = release_inputs;
    s_lock = xSemaphoreCreateMutex();
    if (s_lock == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (!pub_checked) {
        pub_checked = true;
        if (strlen(WH_OTA_PUBKEY_HEX) == 64 &&
            wh_hex_decode(WH_OTA_PUBKEY_HEX, s_pub, sizeof(s_pub)) == 0) {
            s_pub_ok = true;
        } else {
            ESP_LOGE(TAG, "WH_OTA_PUBKEY_HEX must be 64 hex characters; OTA disabled");
        }
    }
    s_status.capable = esp_ota_get_next_update_partition(NULL) != NULL;
    boot_reconcile();
    notify_event(&s_status);
    if (xTaskCreate(ota_task, "wh_ota", 10240, NULL, 4, &s_task) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    printf("[ota] version %s (build %s, hw %s), slot %s, OTA %s%s\n",
           wh_ota_current_version(), wh_ota_current_build(), CONFIG_WH_HW_VERSION,
           s_status.running_partition, s_status.capable ? "capable" : "NOT capable (USB migration needed)",
           s_status.state == WH_OTA_SELF_TEST ? ", pending self-test" : "");
    return ESP_OK;
}

esp_err_t wh_ota_check(const char *manifest_url)
{
    wh_ota_status_t st;

    if (manifest_url == NULL || strncmp(manifest_url, "https://", 8) != 0 ||
        strlen(manifest_url) >= WH_OTA_URL_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    status_snapshot(&st);
    if (st.busy || s_req.pending) {
        return ESP_ERR_INVALID_STATE;
    }
    s_cancel = false;
    snprintf(s_req.url, sizeof(s_req.url), "%s", manifest_url);
    s_req.check_only = true;
    s_req.allow_downgrade = false;
    s_req.pending = true;
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

esp_err_t wh_ota_start(const char *manifest_url, bool allow_downgrade)
{
    wh_ota_status_t st;

    if (manifest_url == NULL || strncmp(manifest_url, "https://", 8) != 0 ||
        strlen(manifest_url) >= WH_OTA_URL_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!s_pub_ok) {
        return ESP_ERR_INVALID_STATE;
    }
    status_snapshot(&st);
    if (st.busy || s_req.pending) {
        return ESP_ERR_INVALID_STATE;
    }
    s_cancel = false;
    snprintf(s_req.url, sizeof(s_req.url), "%s", manifest_url);
    s_req.check_only = false;
    s_req.allow_downgrade = allow_downgrade;
    s_req.pending = true;
    xTaskNotifyGive(s_task);
    return ESP_OK;
}

esp_err_t wh_ota_clear_result(void)
{
    wh_ota_status_t st;

    status_snapshot(&st);
    if (st.busy) {
        return ESP_ERR_INVALID_STATE;
    }
    rec_clear();
    if (s_lock != NULL) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
    }
    snprintf(s_status.error_code, sizeof(s_status.error_code), "%s", "");
    snprintf(s_status.error_message, sizeof(s_status.error_message), "%s", "");
    s_status.state = WH_OTA_IDLE;
    s_status.rollback = false;
    s_status.available = false;
    s_status.target_version[0] = '\0';
    s_status.done_bytes = 0;
    s_status.total_bytes = 0;
    s_status.percent = 0;
    s_status.attempt = 0;
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
    notify_event(&s_status);
    return ESP_OK;
}

esp_err_t wh_ota_cancel(void)
{
    wh_ota_status_t st;

    status_snapshot(&st);
    if (!wh_ota_state_may_cancel(st.state)) {
        return ESP_ERR_INVALID_STATE;
    }
    s_cancel = true;
    printf("[ota] cancel requested in state %s\n", wh_ota_state_str(st.state));
    return ESP_OK;
}
