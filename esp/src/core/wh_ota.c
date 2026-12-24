#include "wh_ota.h"

#include <string.h>
#include <strings.h>

const char *wh_ota_state_str(wh_ota_state_t st)
{
    switch (st) {
    case WH_OTA_IDLE:
        return "IDLE";
    case WH_OTA_CHECKING:
        return "CHECKING";
    case WH_OTA_DOWNLOADING:
        return "DOWNLOADING";
    case WH_OTA_VERIFYING:
        return "VERIFYING";
    case WH_OTA_READY:
        return "READY";
    case WH_OTA_REBOOTING:
        return "REBOOTING";
    case WH_OTA_SELF_TEST:
        return "SELF_TEST";
    case WH_OTA_SUCCESS:
        return "SUCCESS";
    case WH_OTA_FAILED:
        return "FAILED";
    case WH_OTA_ROLLED_BACK:
        return "ROLLED_BACK";
    default:
        return "UNKNOWN";
    }
}

int wh_ota_state_from_str(const char *s)
{
    static const struct {
        const char *name;
        wh_ota_state_t st;
    } names[] = {
        {"IDLE", WH_OTA_IDLE},
        {"CHECKING", WH_OTA_CHECKING},
        {"DOWNLOADING", WH_OTA_DOWNLOADING},
        {"VERIFYING", WH_OTA_VERIFYING},
        {"READY", WH_OTA_READY},
        {"REBOOTING", WH_OTA_REBOOTING},
        {"SELF_TEST", WH_OTA_SELF_TEST},
        {"SUCCESS", WH_OTA_SUCCESS},
        {"FAILED", WH_OTA_FAILED},
        {"ROLLED_BACK", WH_OTA_ROLLED_BACK},
    };

    if (s == NULL) {
        return -1;
    }
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(s, names[i].name) == 0) {
            return (int)names[i].st;
        }
    }
    return -1;
}

bool wh_ota_state_busy(wh_ota_state_t st)
{
    return st == WH_OTA_CHECKING || st == WH_OTA_DOWNLOADING ||
           st == WH_OTA_VERIFYING || st == WH_OTA_READY || st == WH_OTA_REBOOTING;
}

bool wh_ota_state_terminal(wh_ota_state_t st)
{
    return st == WH_OTA_SUCCESS || st == WH_OTA_FAILED || st == WH_OTA_ROLLED_BACK;
}

bool wh_ota_state_may_cancel(wh_ota_state_t st)
{
    /* Cancellation is only safe while nothing irreversible has happened:
     * the moment the boot partition is switched (READY) a cancel would leave
     * the device rebooting into an unverified image. */
    return st == WH_OTA_CHECKING || st == WH_OTA_DOWNLOADING;
}

bool wh_ota_state_needs_health_check(wh_ota_state_t persisted)
{
    return persisted == WH_OTA_READY || persisted == WH_OTA_REBOOTING ||
           persisted == WH_OTA_SELF_TEST;
}

/* ---- version ordering ---- */

typedef struct {
    int part[4];
    int count;
    char pre[40];
} semver_t;

static bool parse_semver(const char *s, semver_t *out)
{
    const char *p;

    memset(out, 0, sizeof(*out));
    if (s == NULL) {
        return false;
    }
    p = s;
    while (*p == ' ' || *p == '\t') {
        p++;
    }
    if (*p == 'v' || *p == 'V') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    while (*p >= '0' && *p <= '9' && out->count < 4) {
        long v = 0;
        int digits = 0;

        while (*p >= '0' && *p <= '9') {
            v = v * 10 + (*p - '0');
            if (v > 1000000) {
                return false;
            }
            digits++;
            p++;
        }
        if (digits == 0) {
            return false;
        }
        out->part[out->count++] = (int)v;
        if (*p == '.') {
            p++;
            if (*p < '0' || *p > '9') {
                return false;
            }
            continue;
        }
        break;
    }
    if (out->count == 0) {
        return false;
    }
    if (*p == '-' && p[1] != '\0') {
        p++;
        size_t n = 0;

        while (*p != '\0' && *p != '+' && n + 1 < sizeof(out->pre)) {
            out->pre[n++] = *p++;
        }
        out->pre[n] = '\0';
    } else if (*p == '+') {
        /* Build metadata is ignored for ordering. */
    } else if (*p != '\0') {
        return false;
    }
    return true;
}

static int cmp_prerelease(const char *a, const char *b)
{
    if (a[0] == '\0' && b[0] == '\0') {
        return 0;
    }
    if (a[0] == '\0') {
        return 1; /* release > prerelease */
    }
    if (b[0] == '\0') {
        return -1;
    }
    while (true) {
        bool an = a[0] >= '0' && a[0] <= '9';
        bool bn = b[0] >= '0' && b[0] <= '9';

        if (an && bn) {
            long av = 0, bv = 0;

            while (*a >= '0' && *a <= '9') {
                av = av * 10 + (*a - '0');
                a++;
            }
            while (*b >= '0' && *b <= '9') {
                bv = bv * 10 + (*b - '0');
                b++;
            }
            if (av != bv) {
                return av < bv ? -1 : 1;
            }
        } else if (an != bn) {
            return an ? -1 : 1; /* numeric identifiers sort lower */
        } else {
            while (*a != '\0' && *a != '.' && *b != '\0' && *b != '.') {
                if (*a != *b) {
                    return *a < *b ? -1 : 1;
                }
                a++;
                b++;
            }
        }
        bool a_done = *a == '\0';
        bool b_done = *b == '\0';

        if (a_done && b_done) {
            return 0;
        }
        if (a_done) {
            return -1;
        }
        if (b_done) {
            return 1;
        }
        if (*a != '.') {
            return 1;
        }
        if (*b != '.') {
            return -1;
        }
        a++;
        b++;
    }
}

int wh_ota_semver_cmp(const char *a, const char *b)
{
    semver_t va, vb;

    if (!parse_semver(a, &va) || !parse_semver(b, &vb)) {
        return -2;
    }
    for (int i = 0; i < 4; i++) {
        if (va.part[i] != vb.part[i]) {
            return va.part[i] < vb.part[i] ? -1 : 1;
        }
    }
    return cmp_prerelease(va.pre, vb.pre);
}

/* ---- manifest policy ---- */

const char *wh_ota_reject_code(wh_ota_reject_t r)
{
    switch (r) {
    case WH_OTA_ACCEPT:
        return "ok";
    case WH_OTA_REJECT_SCHEMA:
        return "bad_schema";
    case WH_OTA_REJECT_CHIP:
        return "chip_mismatch";
    case WH_OTA_REJECT_HARDWARE:
        return "hardware_mismatch";
    case WH_OTA_REJECT_SIZE:
        return "bad_size";
    case WH_OTA_REJECT_HASH:
        return "bad_hash";
    case WH_OTA_REJECT_INSECURE_URL:
        return "insecure_url";
    case WH_OTA_REJECT_VERSION:
        return "bad_version";
    case WH_OTA_REJECT_DOWNGRADE:
        return "downgrade_blocked";
    case WH_OTA_REJECT_SAME_VERSION:
        return "same_version";
    case WH_OTA_REJECT_SIGNATURE:
        return "bad_signature";
    case WH_OTA_REJECT_CHANNEL:
        return "bad_channel";
    default:
        return "rejected";
    }
}

const char *wh_ota_reject_message(wh_ota_reject_t r)
{
    switch (r) {
    case WH_OTA_ACCEPT:
        return "OK";
    case WH_OTA_REJECT_SCHEMA:
        return "清单格式不受支持";
    case WH_OTA_REJECT_CHIP:
        return "固件不是 ESP32-C3 镜像";
    case WH_OTA_REJECT_HARDWARE:
        return "固件与当前硬件型号不兼容";
    case WH_OTA_REJECT_SIZE:
        return "镜像长度非法或超出 OTA 分区空间";
    case WH_OTA_REJECT_HASH:
        return "SHA-256 字段格式非法";
    case WH_OTA_REJECT_INSECURE_URL:
        return "下载地址必须是 HTTPS";
    case WH_OTA_REJECT_VERSION:
        return "版本号格式非法";
    case WH_OTA_REJECT_DOWNGRADE:
        return "禁止降级；如确需恢复，请在串口控制台使用 ota force";
    case WH_OTA_REJECT_SAME_VERSION:
        return "该版本已安装";
    case WH_OTA_REJECT_SIGNATURE:
        return "清单签名无效或公钥不匹配";
    case WH_OTA_REJECT_CHANNEL:
        return "发布通道必须是 stable 或 beta";
    default:
        return "固件被拒绝";
    }
}

static bool hex32(const char *s)
{
    if (s == NULL || strlen(s) != 64) {
        return false;
    }
    for (int i = 0; i < 64; i++) {
        char c = s[i];

        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
              (c >= 'A' && c <= 'F'))) {
            return false;
        }
    }
    return true;
}

static bool list_has(const char *list, const char *item)
{
    size_t item_len;

    if (list == NULL || item == NULL || item[0] == '\0') {
        return false;
    }
    item_len = strlen(item);
    while (*list != '\0') {
        while (*list == ',' || *list == ' ') {
            list++;
        }
        const char *start = list;

        while (*list != '\0' && *list != ',' && *list != ' ') {
            list++;
        }
        if ((size_t)(list - start) == item_len && strncmp(start, item, item_len) == 0) {
            return true;
        }
    }
    return false;
}

wh_ota_reject_t wh_ota_check_fields(const wh_ota_check_t *c)
{
    semver_t tmp;
    int vc;

    if (c == NULL) {
        return WH_OTA_REJECT_SCHEMA;
    }
    if (c->schema == NULL || strcmp(c->schema, "breezekeys.ota.v1") != 0) {
        return WH_OTA_REJECT_SCHEMA;
    }
    if (!c->signature_ok) {
        return WH_OTA_REJECT_SIGNATURE;
    }
    if (c->chip == NULL || strcasecmp(c->chip, "esp32c3") != 0) {
        return WH_OTA_REJECT_CHIP;
    }
    if (!list_has(c->compatible, c->hardware)) {
        return WH_OTA_REJECT_HARDWARE;
    }
    if (c->partition_size == 0 || c->size == 0 || c->size > c->partition_size ||
        c->partition_size - c->size < 4096) {
        return WH_OTA_REJECT_SIZE;
    }
    if (!hex32(c->sha256)) {
        return WH_OTA_REJECT_HASH;
    }
    if (c->url == NULL || strncmp(c->url, "https://", 8) != 0 || strlen(c->url) > 255) {
        return WH_OTA_REJECT_INSECURE_URL;
    }
    if (c->channel == NULL ||
        (strcmp(c->channel, "stable") != 0 && strcmp(c->channel, "beta") != 0)) {
        return WH_OTA_REJECT_CHANNEL;
    }
    if (!parse_semver(c->version, &tmp) || c->running_version == NULL) {
        return WH_OTA_REJECT_VERSION;
    }
    vc = wh_ota_semver_cmp(c->version, c->running_version);
    if (vc == -2) {
        return WH_OTA_REJECT_VERSION;
    }
    if (vc == 0) {
        return WH_OTA_REJECT_SAME_VERSION;
    }
    if (vc < 0 && !c->allow_downgrade) {
        return WH_OTA_REJECT_DOWNGRADE;
    }
    return WH_OTA_ACCEPT;
}

uint8_t wh_ota_percent(uint64_t done, uint64_t total)
{
    if (total == 0 || done == 0) {
        return 0;
    }
    if (done >= total) {
        return 100;
    }
    return (uint8_t)((done * 100u) / total);
}
