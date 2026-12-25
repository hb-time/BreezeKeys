/*
 * Host unit tests for the portable ESP controller core (Wi-Fi HID controller).
 * Built for Android arm64 and executed on the phone via adb (same approach as
 * uhid_proto_tests).
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "wh_client.h"
#include "wh_crypto.h"
#include "wh_disc.h"
#include "wh_kbd.h"
#include "wh_link.h"
#include "wh_switch.h"
#include "wh_text.h"
#include "wh_proto.h"
#include "wh_ed25519.h"
#include "wh_ota.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, what)                                                     \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(cond)) {                                                        \
            g_failures++;                                                     \
            printf("FAIL line %d: %s\n", __LINE__, what);                     \
        }                                                                     \
    } while (0)

static void check_hex(const char *label, const uint8_t *got, size_t len,
                      const char *expected_hex)
{
    char hex[129];
    char expect[129];

    wh_hex_encode(got, len, hex);
    snprintf(expect, sizeof(expect), "%s", expected_hex);
    g_checks++;
    if (strcmp(hex, expect) != 0) {
        g_failures++;
        printf("FAIL %s: got %s expected %s\n", label, hex, expect);
    }
}

static void test_crypto(void)
{
    uint8_t psk[32], nonce[32], c2s[32], s2c[32], key[32], cn[12], ct[32], tag[16], pt[32];
    const uint8_t msg[5] = {1, 2, 3, 4, 5};

    for (int i = 0; i < 32; i++) {
        psk[i] = (uint8_t)i;
        nonce[i] = (uint8_t)i;
    }
    wh_derive_session_keys(psk, nonce, c2s, s2c);
    check_hex("KDF c2s", c2s, 32,
              "58c0c25e54dc89006c42af719f42a1c75322cd6c2483caaf541f55a8d0ba9096");
    check_hex("KDF s2c", s2c, 32,
              "ef83ef30baf39c4ff91eb1f5552ad34e3a9b3e549aca910ba9cf48258f09522c");

    memset(key, 0x42, sizeof(key));
    memset(cn, 0, sizeof(cn));
    cn[0] = 7;
    wh_aead_encrypt(key, cn, msg, 5, msg, 5, ct, tag);
    CHECK(wh_aead_decrypt(key, cn, msg, 5, ct, 5, pt, tag) == 0, "AEAD roundtrip");
    CHECK(memcmp(pt, msg, 5) == 0, "AEAD plaintext");
    tag[0] ^= 1;
    CHECK(wh_aead_decrypt(key, cn, msg, 5, ct, 5, pt, tag) != 0, "AEAD tamper rejected");
    tag[0] ^= 1;
    pt[0] = 0;
    CHECK(wh_aead_decrypt(key, cn, msg, 5, ct, 0, pt, tag) != 0, "AEAD wrong AAD length rejected");
}

static void test_proto(void)
{
    uint8_t frame[WH_MAX_FRAME];
    uint8_t payload[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    wh_parser p;
    wh_frame f;
    size_t n;

    n = wh_build_frame(WH_MSG_PING, payload, 8, frame, sizeof(frame));
    CHECK(n == 14, "PING frame length 14");
    CHECK(frame[0] == 0x57 && frame[1] == 0x4B && frame[2] == 0x01 && frame[3] == 0xFE,
          "PING header bytes");
    CHECK(frame[4] == 8 && frame[5] == 0, "PING payload length LE");
    CHECK(wh_build_frame(WH_MSG_PING, payload, 7, frame, sizeof(frame)) == 0,
          "wrong payload length rejected");
    CHECK(wh_build_frame(WH_MSG_ENCRYPTED, payload, 8, frame, sizeof(frame)) == 0,
          "0x7F cannot be built as plaintext frame");
    CHECK(wh_build_frame(WH_MSG_KBD_REPORT, payload, 8, frame, sizeof(frame)) == 14,
          "KBD_REPORT frame");

    wh_build_frame(WH_MSG_KBD_LED, payload, 1, frame, sizeof(frame));
    wh_parser_init(&p);
    CHECK(wh_parser_next(&p, &f) == 0, "empty parser needs data");
    CHECK(wh_parser_feed(&p, frame, 3) == 3, "partial feed 1");
    CHECK(wh_parser_next(&p, &f) == 0, "partial frame incomplete");
    CHECK(wh_parser_feed(&p, frame + 3, 4) == 4, "partial feed 2");
    CHECK(wh_parser_next(&p, &f) == 1, "frame complete");
    CHECK(f.type == WH_MSG_KBD_LED && f.length == 1 && f.payload[0] == 1, "LED frame decoded");
    CHECK(wh_parser_next(&p, &f) == 0, "parser drained");

    frame[0] = 0x00;
    wh_parser_init(&p);
    (void)wh_parser_feed(&p, frame, 7);
    CHECK(wh_parser_next(&p, &f) < 0, "bad magic rejected");
    frame[0] = 0x57;
    frame[2] = 0x81;
    wh_parser_init(&p);
    (void)wh_parser_feed(&p, frame, 7);
    CHECK(wh_parser_next(&p, &f) < 0, "0x81 version rejected as plaintext frame");
    frame[2] = 0x01;
    frame[4] = 2;
    wh_parser_init(&p);
    (void)wh_parser_feed(&p, frame, 7);
    CHECK(wh_parser_next(&p, &f) < 0, "length mismatch rejected");
}

static void test_discovery(void)
{
    wh_disc_host d;
    const char *reply = "WHID-DISC/1 name=HUAWEI_BKL-AL20 port=37650 bus=virtual proto=1 enc=1\n";
    const char *reply_usb = "WHID-DISC/1 name=esp-port port=40000 bus=usb proto=1 enc=0";

    CHECK(wh_disc_parse_reply(reply, strlen(reply), "192.168.2.125", &d) == 0,
          "parse phone reply");
    CHECK(strcmp(d.ip, "192.168.2.125") == 0, "discovery ip");
    CHECK(strcmp(d.name, "HUAWEI_BKL-AL20") == 0, "discovery name");
    CHECK(d.port == 37650 && d.bus == 0 && d.enc == 1, "discovery fields");
    CHECK(wh_disc_parse_reply(reply_usb, strlen(reply_usb), "10.0.0.2", &d) == 0,
          "parse usb reply");
    CHECK(d.port == 40000 && d.bus == 1 && d.enc == 0, "usb/enc fields");
    CHECK(wh_disc_parse_reply("WHID-DISC/1 name=x port=37650", 28, "10.0.0.2", &d) != 0,
          "missing proto rejected");
    CHECK(wh_disc_parse_reply("WHID-DISC/1 name=x proto=2 port=37650", 37, "10.0.0.2", &d) != 0,
          "wrong proto rejected");
    CHECK(wh_disc_parse_reply("WHID-DISC/1 name=x port=0 proto=1", 33, "10.0.0.2", &d) != 0,
          "port 0 rejected");
    CHECK(wh_disc_parse_reply("OTHER/1 name=x port=1 proto=1", 29, "10.0.0.2", &d) != 0,
          "wrong prefix rejected");
    CHECK(wh_disc_parse_reply("WHID-DISC/1 name=x port=99999 proto=1", 37, "10.0.0.2", &d) != 0,
          "port > 65535 rejected");

    {
        char name[16];

        wh_disc_sanitize_name("HUAWEI BKL-AL20!", name, sizeof(name));
        CHECK(strcmp(name, "HUAWEI-BKL-AL20") == 0, "name sanitize");
        wh_disc_sanitize_name("   ", name, sizeof(name));
        CHECK(strcmp(name, "host") == 0, "name fallback");
    }
}

static void test_hosts(void)
{
    wh_hosts h;
    wh_disc_host d1 = {"192.168.2.125", "PhoneA", 37650, 0, 1};
    wh_disc_host d2 = {"192.168.2.126", "PhoneB", 37650, 1, 1};
    const char *psk1 = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";
    const char *psk2 = "1f1e1d1c1b1a191817161514131211100f0e0d0c0b0a09080706050403020100";
    int a, b, c;

    wh_hosts_init(&h);
    CHECK(h.active == -1 && wh_hosts_count(&h) == 0, "hosts init");
    a = wh_hosts_upsert(&h, &d1);
    b = wh_hosts_upsert(&h, &d2);
    CHECK(a == 0 && b == 1 && wh_hosts_count(&h) == 2, "upsert two hosts");
    CHECK(wh_hosts_pair(&h, a, psk1) == 0, "pair host A");
    CHECK(h.hosts[a].psk_set && h.hosts[a].psk[0] == 0x00 && h.hosts[a].psk[31] == 0x1f,
          "pair stores PSK");
    CHECK(wh_hosts_pair(&h, a, "abcd") != 0, "short PSK rejected");
    CHECK(wh_hosts_pair(&h, a, "zz0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f") != 0,
          "non-hex PSK rejected");
    CHECK(wh_hosts_use(&h, b) != 0, "unpaired host cannot be active");
    CHECK(wh_hosts_use(&h, a) == 0 && h.active == a, "use paired host A");

    /* Discovery refresh keeps PSK and updates metadata. */
    d1.name[0] = '\0';
    snprintf(d1.name, sizeof(d1.name), "PhoneA-Renamed");
    c = wh_hosts_upsert(&h, &d1);
    CHECK(c == a && wh_hosts_count(&h) == 2, "refresh dedupe by ip+port");
    CHECK(strcmp(h.hosts[a].name, "PhoneA-Renamed") == 0 && h.hosts[a].psk_set,
          "refresh keeps pairing");

    CHECK(wh_hosts_pair(&h, b, psk2) == 0 && wh_hosts_use(&h, b) == 0 && h.active == b,
          "switch active host to B");

    /* Reorder (host_swap): entries move, `active` follows the same host. */
    CHECK(wh_hosts_swap(&h, 0, 1) == 0, "swap two used slots");
    CHECK(strcmp(h.hosts[0].name, "PhoneB") == 0 && strcmp(h.hosts[1].name, "PhoneA-Renamed") == 0,
          "swap moves both entries");
    CHECK(h.active == 0 && h.hosts[0].psk_set && h.hosts[0].psk[0] == 0x1f,
          "active follows its host and keeps that host's PSK");
    CHECK(wh_hosts_swap(&h, 0, 1) == 0 && h.active == 1 &&
              strcmp(h.hosts[1].name, "PhoneB") == 0,
          "swap back");
    CHECK(wh_hosts_swap(&h, 0, 0) != 0 && wh_hosts_swap(&h, 0, 2) != 0 &&
              wh_hosts_swap(&h, -1, 0) != 0,
          "same/unused/out-of-range slots rejected");

    wh_hosts_remove(&h, b);
    CHECK(h.active == -1 && !h.hosts[b].used, "remove active clears active");

    {
        wh_disc_host extra = {"10.0.0.1", "x", 1234, 0, 0};

        for (int i = 0; i < WH_MAX_HOSTS; i++) {
            extra.port = (uint16_t)(2000 + i);
            (void)wh_hosts_upsert(&h, &extra);
        }
        CHECK(wh_hosts_count(&h) == WH_MAX_HOSTS, "table fills to max");
        CHECK(wh_hosts_upsert(&h, &extra) == -1, "overflow returns -1");
    }
    wh_hosts_wipe(&h);
    CHECK(h.active == -1 && wh_hosts_count(&h) == 0, "wipe clears table");
}

static void test_kbd(void)
{
    uint8_t in8[8] = {0x02, 0x11, 0x04, 0x05, 0, 0, 0, 0};
    uint8_t in9[9] = {0x01, 0x02, 0x99, 0x04, 0x05, 0, 0, 0, 0};
    uint8_t out[8], zero[8];
    uint8_t mod = 0;

    wh_kbd_zero(zero);
    CHECK(wh_kbd_from_hid_input(0, in8, 8, out) == 0, "8-byte keyboard report");
    CHECK(out[0] == 0x02 && out[1] == 0 && out[2] == 0x04 && out[3] == 0x05,
          "8-byte report normalized");
    CHECK(wh_kbd_from_hid_input(1, in9, 9, out) == 0, "9-byte report with ID");
    CHECK(out[0] == 0x02 && out[1] == 0 && out[2] == 0x04 && out[3] == 0x05,
          "9-byte report strips ID and reserved");
    CHECK(wh_kbd_from_hid_input(0, in8, 3, out) != 0, "short report rejected");
    CHECK(wh_kbd_from_hid_input(0, in8, 20, out) != 0, "NKRO report rejected");
    {
        uint8_t m7[7] = {0x01, 0x14, 0x00, 0xFA, 0xFF, 0x02, 0xFE};
        uint8_t m[7];

        CHECK(wh_mouse_from_hid_input(m7, 7, m) == 0, "7-byte touchpad report");
        CHECK(m[0] == 0x01 && m[1] == 0x14 && m[2] == 0x00 && m[3] == 0xFA &&
              m[4] == 0xFF && m[5] == 0x02 && m[6] == 0xFE,
              "7-byte report passes through with masked buttons");
    }
    {
        uint8_t m4[4] = {0x02, 0x05, 0xFB, 0xFF};
        uint8_t m[7];

        CHECK(wh_mouse_from_hid_input(m4, 4, m) == 0, "4-byte boot mouse report");
        CHECK(m[0] == 0x02 && m[1] == 0x05 && m[2] == 0x00 && m[3] == 0xFB &&
              m[4] == 0xFF && m[5] == 0xFF && m[6] == 0x00,
              "4-byte mouse report converted (dx=5 dy=-5 wheel=-1)");
        CHECK(wh_mouse_from_hid_input(m4, 2, m) != 0, "short mouse report rejected");
    }
    CHECK(wh_kbd_equal(zero, out) == 0, "non-zero report differs from zero");
    CHECK(wh_kbd_is_zero(zero), "zero report");
    CHECK(wh_kbd_ascii_usage('a', &mod) == 0x04 && mod == 0, "ascii a");
    CHECK(wh_kbd_ascii_usage('z', &mod) == 0x1D && mod == 0, "ascii z");
    CHECK(wh_kbd_ascii_usage('A', &mod) == 0x04 && mod == 0x02, "ascii A");
    CHECK(wh_kbd_ascii_usage('1', &mod) == 0x1E && mod == 0, "ascii 1");
    CHECK(wh_kbd_ascii_usage('0', &mod) == 0x27 && mod == 0, "ascii 0");
    CHECK(wh_kbd_ascii_usage('!', &mod) == 0x1E && mod == 0x02, "ascii !");
    CHECK(wh_kbd_ascii_usage(' ', &mod) == 0x2C && mod == 0, "ascii space");
    CHECK(wh_kbd_ascii_usage('\n', &mod) == 0x28 && mod == 0, "ascii enter");
    CHECK(wh_kbd_ascii_usage('?', &mod) == 0x38 && mod == 0x02, "ascii ?");
    CHECK(wh_kbd_ascii_usage('\x01', &mod) == 0, "unsupported ascii");
}

/* ------------------------------------------------------------------------- */
/* Mock server for wh_client session tests                                   */
/* ------------------------------------------------------------------------- */

#define MOCK_OK 0
#define MOCK_BAD_PSK 1
#define MOCK_TAMPER_PONG 2
#define MOCK_SKIP_SEQ 3

typedef struct {
    int listen_fd;
    uint8_t psk[32];
    bool encrypt;
    int mode;
    int result; /* 0 = server saw clean close, -1 = protocol problem */
    int kbd_reports;
    int configs;
} mock_server_arg;

static int srv_read_frame(int fd, wh_parser *p, wh_frame *f)
{
    for (;;) {
        int rc = wh_parser_next(p, f);

        if (rc == 1) {
            return 0;
        }
        if (rc < 0) {
            return -1;
        }
        struct pollfd pfd = {fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 3000);
        if (pr <= 0) {
            return -1;
        }
        uint8_t tmp[64];
        ssize_t n = recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) {
            return -1;
        }
        (void)wh_parser_feed(p, tmp, (size_t)n);
    }
}

static int srv_write_all(int fd, const uint8_t *buf, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n <= 0) {
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int srv_send_plain(int fd, uint8_t type, const uint8_t *payload, size_t len)
{
    uint8_t frame[WH_MAX_FRAME];
    size_t n = wh_build_frame(type, payload, len, frame, sizeof(frame));

    return n == 0 ? -1 : srv_write_all(fd, frame, n);
}

static int srv_seal(int fd, const uint8_t key[32], uint64_t seq, const uint8_t *frame,
                    size_t frame_len, bool tamper)
{
    uint8_t record[WH_ENC_MAX_RECORD];
    uint8_t nonce[12];
    uint16_t length = (uint16_t)(8u + frame_len + WH_ENC_TAG_LEN);
    size_t total = 6u + length;
    uint8_t tag[WH_ENC_TAG_LEN];

    record[0] = WH_MAGIC_0;
    record[1] = WH_MAGIC_1;
    record[2] = WH_VERSION_ENCRYPTED;
    record[3] = WH_MSG_ENCRYPTED;
    record[4] = (uint8_t)(length & 0xFF);
    record[5] = (uint8_t)(length >> 8);
    for (int i = 0; i < 8; i++) {
        record[6 + i] = (uint8_t)(seq >> (8 * i));
    }
    memset(nonce, 0, 4);
    memcpy(nonce + 4, record + 6, 8);
    wh_aead_encrypt(key, nonce, record, WH_ENC_HEADER_LEN, frame, frame_len,
                    record + WH_ENC_HEADER_LEN, tag);
    if (tamper) {
        record[WH_ENC_HEADER_LEN] ^= 0x01;
    }
    memcpy(record + total - WH_ENC_TAG_LEN, tag, WH_ENC_TAG_LEN);
    return srv_write_all(fd, record, total);
}

static int srv_read_record(int fd, const uint8_t key[32], uint8_t *raw, size_t *raw_len,
                           uint64_t *seq, wh_frame *out)
{
    for (;;) {
        if (*raw_len >= WH_ENC_HEADER_LEN) {
            uint16_t length = (uint16_t)(raw[4] | (raw[5] << 8));
            size_t total = 6u + length;

            if (raw[0] != WH_MAGIC_0 || raw[1] != WH_MAGIC_1 ||
                raw[2] != WH_VERSION_ENCRYPTED || raw[3] != WH_MSG_ENCRYPTED) {
                return -1;
            }
            if (*raw_len >= total) {
                uint8_t nonce[12];
                uint8_t inner[WH_MAX_FRAME];
                wh_parser tp;
                size_t ct_len = total - WH_ENC_HEADER_LEN - WH_ENC_TAG_LEN;
                uint64_t got_seq = 0;

                for (int i = 7; i >= 0; i--) {
                    got_seq = (got_seq << 8) | raw[6 + i];
                }
                if (got_seq != *seq) {
                    return -1;
                }
                memset(nonce, 0, 4);
                memcpy(nonce + 4, raw + 6, 8);
                if (wh_aead_decrypt(key, nonce, raw, WH_ENC_HEADER_LEN,
                                    raw + WH_ENC_HEADER_LEN, ct_len, inner,
                                    raw + total - WH_ENC_TAG_LEN) != 0) {
                    return -1;
                }
                wh_parser_init(&tp);
                (void)wh_parser_feed(&tp, inner, ct_len);
                if (wh_parser_next(&tp, out) != 1 || tp.len != 0) {
                    return -1;
                }
                if (*raw_len > total) {
                    memmove(raw, raw + total, *raw_len - total);
                }
                *raw_len -= total;
                (*seq)++;
                return 0;
            }
        }
        struct pollfd pfd = {fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 3000);
        if (pr <= 0) {
            return -1;
        }
        if (*raw_len >= WH_ENC_MAX_RECORD * 2) {
            return -1;
        }
        ssize_t n = recv(fd, raw + *raw_len, WH_ENC_MAX_RECORD * 2 - *raw_len, 0);
        if (n <= 0) {
            return -1;
        }
        *raw_len += (size_t)n;
    }
}

static void *mock_server_main(void *argp)
{
    mock_server_arg *a = argp;
    int cfd;
    wh_parser parser;
    wh_frame f;
    uint8_t nonce[32];
    uint8_t mac[32];
    uint8_t reply = 0;
    uint8_t c2s[32], s2c[32];
    uint64_t tx_seq = 0, rx_seq = 0;
    uint8_t raw[WH_ENC_MAX_RECORD * 2];
    size_t raw_len = 0;
    int led_sent = 0;

    a->result = -1;
    cfd = accept(a->listen_fd, NULL, NULL);
    if (cfd < 0) {
        return NULL;
    }
    for (int i = 0; i < 32; i++) {
        nonce[i] = (uint8_t)(0xA0 + i);
    }
    if (srv_send_plain(cfd, WH_MSG_AUTH_CHALLENGE, nonce, 32) != 0) {
        goto done;
    }
    wh_parser_init(&parser);
    if (srv_read_frame(cfd, &parser, &f) != 0 || f.type != WH_MSG_AUTH_RESPONSE ||
        f.length != 32) {
        goto done;
    }
    wh_hmac(a->psk, 32, nonce, 32, mac);
    if (!wh_ct_equal(mac, f.payload, 32)) {
        reply = WH_AUTH_FAIL;
        (void)srv_send_plain(cfd, WH_MSG_AUTH_RESULT, &reply, 1);
        a->result = a->mode == MOCK_BAD_PSK ? 0 : -1;
        goto done;
    }
    reply = WH_AUTH_OK;
    if (srv_send_plain(cfd, WH_MSG_AUTH_RESULT, &reply, 1) != 0) {
        goto done;
    }
    if (a->encrypt) {
        if (srv_read_frame(cfd, &parser, &f) != 0 || f.type != WH_MSG_CRYPTO_REQUEST ||
            f.length != 1 || f.payload[0] != WH_CRYPTO_MODE_CHACHA20_POLY1305) {
            goto done;
        }
        reply = WH_CRYPTO_MODE_CHACHA20_POLY1305;
        if (srv_send_plain(cfd, WH_MSG_CRYPTO_ACCEPT, &reply, 1) != 0) {
            goto done;
        }
        wh_derive_session_keys(a->psk, nonce, c2s, s2c);
    }

    /* Read client frames until the client closes the connection. */
    for (;;) {
        int rc;

        if (a->encrypt) {
            if (srv_read_record(cfd, c2s, raw, &raw_len, &rx_seq, &f) != 0) {
                a->result = 0; /* clean close or client done */
                break;
            }
        } else {
            if (srv_read_frame(cfd, &parser, &f) != 0) {
                a->result = 0;
                break;
            }
        }
        if (f.type == WH_MSG_DEV_CONFIG) {
            a->configs++;
        } else if (f.type == WH_MSG_KBD_REPORT) {
            uint8_t led = 0x02;
            uint8_t frame[WH_MAX_FRAME];
            size_t flen;

            a->kbd_reports++;
            if (a->encrypt && !led_sent) {
                led_sent = 1;
                flen = wh_build_frame(WH_MSG_KBD_LED, &led, 1, frame, sizeof(frame));
                rc = srv_seal(cfd, s2c, tx_seq++, frame, flen, false);
                if (rc != 0) {
                    goto done;
                }
            }
        } else if (f.type == WH_MSG_PING && f.length == 8) {
            uint8_t frame[WH_MAX_FRAME];
            size_t flen = wh_build_frame(WH_MSG_PONG, f.payload, 8, frame, sizeof(frame));

            if (flen == 0) {
                goto done;
            }
            if (a->encrypt) {
                if (a->mode == MOCK_TAMPER_PONG) {
                    rc = srv_seal(cfd, s2c, tx_seq++, frame, flen, true);
                } else if (a->mode == MOCK_SKIP_SEQ) {
                    tx_seq += 5;
                    rc = srv_seal(cfd, s2c, tx_seq++, frame, flen, false);
                } else {
                    rc = srv_seal(cfd, s2c, tx_seq++, frame, flen, false);
                }
                if (rc != 0) {
                    goto done;
                }
            } else if (srv_write_all(cfd, frame, flen) != 0) {
                goto done;
            }
        }
    }

done:
    close(cfd);
    return NULL;
}

static int start_listener(uint16_t *port_out)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    int one = 1;

    if (fd < 0) {
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    if (getsockname(fd, (struct sockaddr *)&addr, &len) != 0) {
        close(fd);
        return -1;
    }
    *port_out = ntohs(addr.sin_port);
    return fd;
}

static void run_session_case(bool encrypt, int mode, const char *label)
{
    uint16_t port = 0;
    int lfd = start_listener(&port);
    mock_server_arg a;
    pthread_t th;
    wh_session s;
    char err[192];
    uint8_t psk[32];
    uint8_t other[32];
    uint8_t kbd[8] = {0, 0, 0x04, 0, 0, 0, 0, 0};
    bool expect_ok = (mode == MOCK_OK);
    int rc;

    CHECK(lfd >= 0, "mock listener");
    if (lfd < 0) {
        return;
    }
    memset(&a, 0, sizeof(a));
    a.listen_fd = lfd;
    a.encrypt = encrypt;
    a.mode = mode;
    for (int i = 0; i < 32; i++) {
        psk[i] = (uint8_t)(0x10 + i);
        other[i] = (uint8_t)(0x50 + i);
    }
    memcpy(a.psk, psk, 32);
    pthread_create(&th, NULL, mock_server_main, &a);

    err[0] = '\0';
    rc = wh_session_connect(&s, "127.0.0.1", port,
                            mode == MOCK_BAD_PSK ? other : psk, encrypt, err, sizeof(err));
    if (mode == MOCK_BAD_PSK) {
        CHECK(rc != 0 && strstr(err, "authentication failed") != NULL, label);
        pthread_join(th, NULL);
        close(lfd);
        return;
    }
    CHECK(rc == 0, label);
    if (rc != 0) {
        printf("  connect error: %s\n", err);
        pthread_join(th, NULL);
        close(lfd);
        return;
    }
    CHECK(wh_session_send_config(&s, WH_CONFIG_KBD, err, sizeof(err)) == 0, "send DEV_CONFIG");
    CHECK(wh_session_send_kbd(&s, kbd, err, sizeof(err)) == 0, "send KBD_REPORT press");
    wh_kbd_zero(kbd);
    CHECK(wh_session_send_kbd(&s, kbd, err, sizeof(err)) == 0, "send KBD_REPORT release");
    uint64_t ts = wh_port_now_ms();
    CHECK(wh_session_send_ping(&s, ts, err, sizeof(err)) == 0, "send PING");

    int got_pong = 0, got_led = 0, poll_failed = 0;
    uint64_t deadline = wh_port_now_ms() + 1500;

    while (wh_port_now_ms() < deadline) {
        err[0] = '\0';
        rc = wh_session_poll(&s, 70, err, sizeof(err));
        if (rc < 0) {
            poll_failed = 1;
            break;
        }
        if (s.has_pong_event) {
            got_pong++;
            CHECK(s.last_pong_ts == ts, "PONG echoes PING timestamp");
        }
        if (s.has_led_event) {
            got_led++;
            CHECK(s.last_led == 0x02, "LED event payload");
        }
        if (got_pong && (!encrypt || got_led || !expect_ok)) {
            break;
        }
    }
    if (mode == MOCK_TAMPER_PONG) {
        CHECK(poll_failed && strstr(err, "authentication failed") != NULL,
              "tampered encrypted PONG rejected");
    } else if (mode == MOCK_SKIP_SEQ) {
        CHECK(poll_failed && strstr(err, "sequence mismatch") != NULL,
              "record sequence gap rejected");
    } else {
        CHECK(!poll_failed && got_pong == 1, "PONG received");
        if (encrypt) {
            CHECK(got_led == 1, "encrypted LED event received");
            CHECK(s.frames_tx == 4, "four encrypted frames sent");
        } else {
            CHECK(got_led == 0, "no LED event in plaintext mode");
            CHECK(s.frames_tx == 4, "four plaintext frames sent");
        }
    }
    wh_session_close(&s);
    pthread_join(th, NULL);
    CHECK(a.configs == 1 && a.kbd_reports == 2, "server received config + 2 keyboard reports");
    close(lfd);
}

static void test_client_sessions(void)
{
    run_session_case(false, MOCK_OK, "plaintext session handshake + typing");
    run_session_case(true, MOCK_OK, "encrypted session handshake + typing");
    run_session_case(false, MOCK_BAD_PSK, "plaintext wrong PSK rejected");
    run_session_case(true, MOCK_BAD_PSK, "encrypted wrong PSK rejected");
    run_session_case(true, MOCK_TAMPER_PONG, "encrypted tampered record rejected");
    run_session_case(true, MOCK_SKIP_SEQ, "encrypted sequence gap rejected");
}

/*
 * Host tests for the BLE keyboard link supervisor (wh_link.c).
 *
 * These mirror the firmware's real transitions with a fake clock: no radio is
 * touched, so every backoff/timeout boundary is checked deterministically.
 */
static wh_link_target_t make_target(uint8_t last_byte)
{
    wh_link_target_t t;

    memset(&t, 0, sizeof(t));
    t.valid = true;
    t.bda[5] = last_byte;
    t.addr_type = 0;
    t.transport = 2; /* BLE */
    snprintf(t.name, sizeof(t.name), "test-keyboard");
    return t;
}

static void test_link_basic_recovery(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x11);
    uint32_t seq = 0;
    uint64_t now = 0;

    wh_link_init(&l);
    CHECK(!wh_link_auto_enabled(&l), "fresh link has no auto intent");
    wh_link_arm(&l, &t, now);
    CHECK(wh_link_auto_enabled(&l), "arm enables auto intent");
    CHECK(l.state == WH_LINK_WAITING, "arm enters WAITING");

    CHECK(wh_link_tick(&l, now) == WH_LINK_ACT_SCAN, "immediate first recovery scan");
    CHECK(l.state == WH_LINK_SCANNING, "tick enters SCANNING");
    wh_link_on_scan_begin(&l, now + 10);
    CHECK(!wh_link_on_scan_result(&l, now + 2000, false, &seq), "miss issues no ticket");
    CHECK(l.state == WH_LINK_WAITING, "miss returns to WAITING");
    CHECK(l.fails == 1, "miss counted");
    CHECK(l.backoff_ms == 2000, "first backoff is 2 s");
    CHECK(wh_link_tick(&l, now + 3999) == WH_LINK_ACT_NONE, "no scan before the deadline");
    CHECK(wh_link_tick(&l, now + 4000) == WH_LINK_ACT_SCAN, "scan at the deadline");

    CHECK(wh_link_on_scan_result(&l, now + 6000, true, &seq), "match issues a ticket");
    CHECK(l.state == WH_LINK_CONNECTING, "match enters CONNECTING");
    CHECK(seq == 1, "first ticket is 1");
    CHECK(wh_link_tick(&l, now + 6001) == WH_LINK_ACT_NONE, "no scan while connecting");

    wh_link_on_connect_begin(&l, now + 6005, seq, true);
    wh_link_on_connect_result(&l, now + 6500, seq, true);
    CHECK(l.state == WH_LINK_CONNECTED, "open ok -> CONNECTED");
    CHECK(l.attempts == 0 && l.fails == 0 && l.backoff_ms == 0, "success resets counters");
    CHECK(l.recovered == 1, "successful automatic recovery counted");
    CHECK(l.last_recovery_attempts == 1, "recovery used one attempt");
    CHECK(l.last_recovery_ms == 6500, "latency measured from arm (boot path)");
    CHECK(wh_link_auto_enabled(&l), "auto intent survives a successful connection");
    CHECK(wh_link_tick(&l, now + 100000) == WH_LINK_ACT_NONE, "no scanning while connected");
}

static void test_link_backoff_cap(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x22);
    uint64_t now = 0;
    uint32_t seq = 0;

    wh_link_init(&l);
    wh_link_arm(&l, &t, now);
    for (int i = 0; i < 20; i++) {
        CHECK(wh_link_tick(&l, now) == WH_LINK_ACT_SCAN, "scan window in the waiting cycle");
        (void)wh_link_on_scan_result(&l, now + 3000, false, &seq);
        now += 3000 + l.backoff_ms;
    }
    CHECK(l.fails == 20, "twenty misses counted");
    CHECK(l.backoff_ms == WH_LINK_BACKOFF_CAP_MS, "backoff saturates at the cap");
    CHECK(l.scan_windows == 20, "one scan per cycle, never a busy loop");
    CHECK(l.scan_radio_ms == 20ull * WH_LINK_SCAN_SECONDS * 1000u,
          "radio duty tracked (3 s per cycle)");
    CHECK(wh_link_tick(&l, now - 1) == WH_LINK_ACT_NONE, "no scan before the 30 s gap");
}

static void test_link_open_failure_and_stale_result(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x33);
    uint64_t now = 0;
    uint32_t seq = 0;
    uint32_t first;

    wh_link_init(&l);
    wh_link_arm(&l, &t, now);
    (void)wh_link_tick(&l, now);
    CHECK(wh_link_on_scan_result(&l, now + 3000, true, &seq), "match -> ticket");
    first = seq;
    wh_link_on_connect_result(&l, now + 3000 + WH_LINK_OPEN_TIMEOUT_MS, first, false);
    CHECK(l.state == WH_LINK_WAITING, "failed open returns to WAITING");
    CHECK(l.fails == 1, "failed open counted");
    CHECK(l.backoff_ms == 2000, "failed open backs off 2 s");

    /* A late result for the abandoned attempt must not touch the state. */
    now += 3000 + WH_LINK_OPEN_TIMEOUT_MS + 2000; /* failure deadline + backoff */
    CHECK(wh_link_tick(&l, now) == WH_LINK_ACT_SCAN, "new scan after the backoff");
    CHECK(wh_link_on_scan_result(&l, now + 3000, true, &seq), "second ticket");
    CHECK(seq == first + 1, "tickets increase monotonically");
    wh_link_on_connect_result(&l, now + 3100, first, true);
    CHECK(l.state == WH_LINK_CONNECTING, "stale success ignored");
    wh_link_on_connect_result(&l, now + 3200, seq, true);
    CHECK(l.state == WH_LINK_CONNECTED, "current ticket accepted");
    CHECK(l.recovered == 1, "only one recovery counted");
}

static void test_link_connect_timeout(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x44);
    uint64_t now = 0;
    uint32_t seq = 0;

    wh_link_init(&l);
    wh_link_arm(&l, &t, now);
    (void)wh_link_tick(&l, now);
    CHECK(wh_link_on_scan_result(&l, now, true, &seq), "match -> ticket");
    CHECK(wh_link_tick(&l, now + WH_LINK_OPEN_TIMEOUT_MS - 1) == WH_LINK_ACT_NONE,
          "attempt still within its budget");
    CHECK(l.state == WH_LINK_CONNECTING, "still connecting before the timeout");
    CHECK(wh_link_tick(&l, now + WH_LINK_OPEN_TIMEOUT_MS) == WH_LINK_ACT_NONE,
          "timeout does not start a scan in the same tick");
    CHECK(l.state == WH_LINK_WAITING, "hung attempt abandoned at 45 s");
    CHECK(l.fails == 1, "hung attempt counted as a failure");
    CHECK(l.backoff_ms == 2000, "hung attempt backs off");
    wh_link_on_connect_result(&l, now + WH_LINK_OPEN_TIMEOUT_MS + 500, seq, true);
    CHECK(l.state == WH_LINK_WAITING, "late open result after timeout ignored");
}

static void test_link_disconnect_and_user_cancel(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x55);
    uint64_t now = 1000;
    uint32_t seq = 0;

    wh_link_init(&l);
    wh_link_arm(&l, &t, now);
    wh_link_mark_connected(&l, now + 1000, NULL);
    CHECK(l.state == WH_LINK_CONNECTED, "manual connect -> CONNECTED");
    CHECK(l.attempts == 0, "manual connect is not an auto attempt");
    CHECK(l.recovered == 0, "manual connect is not a recovery");

    wh_link_mark_disconnected(&l, now + 5000, 0x13);
    CHECK(l.state == WH_LINK_WAITING, "drop with intent -> WAITING");
    CHECK(l.last_disconnect_reason == 0x13, "drop reason recorded");
    CHECK(l.fails == 0, "a drop is not a failure");
    CHECK(wh_link_tick(&l, now + 5000 + WH_LINK_FIRST_DELAY_MS - 1) == WH_LINK_ACT_NONE,
          "1 s grace after the drop");
    CHECK(wh_link_tick(&l, now + 5000 + WH_LINK_FIRST_DELAY_MS) == WH_LINK_ACT_SCAN,
          "scan right after the grace period");
    CHECK(wh_link_on_scan_result(&l, now + 6500, true, &seq), "match -> ticket");
    wh_link_on_connect_result(&l, now + 9000, seq, true);
    CHECK(l.state == WH_LINK_CONNECTED, "drop recovered");
    CHECK(l.last_recovery_ms == 4000, "drop -> restored input latency measured");
    CHECK(l.last_recovery_attempts == 1, "one attempt for this recovery");

    wh_link_mark_disconnected(&l, now + 12000, 0x08);
    wh_link_disarm(&l);
    CHECK(!wh_link_auto_enabled(&l), "disarm drops the intent");
    CHECK(l.state == WH_LINK_IDLE, "disarm while waiting -> IDLE");
    CHECK(wh_link_tick(&l, now + 3600000) == WH_LINK_ACT_NONE, "no scan after disarm");

    /* A user-initiated close while connected also lands in IDLE. */
    wh_link_init(&l);
    wh_link_set_target(&l, &t);
    wh_link_mark_connected(&l, now, NULL);
    wh_link_mark_disconnected(&l, now + 500, 0x16);
    CHECK(l.state == WH_LINK_IDLE, "close without intent -> IDLE");
    CHECK(!wh_link_auto_enabled(&l), "no intent after a user close");

    /* A later manual connect re-arms recovery. */
    wh_link_arm(&l, &t, now + 1000);
    CHECK(l.state == WH_LINK_WAITING, "manual connect re-arms");
    wh_link_mark_connected(&l, now + 2000, NULL);
    wh_link_mark_disconnected(&l, now + 9000, 0x08);
    CHECK(l.state == WH_LINK_WAITING, "drop after manual connect auto-recovers");
}

static void test_link_identity_and_wedge_guards(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x66);
    wh_link_target_t id = make_target(0x99);
    uint64_t now = 0;

    wh_link_init(&l);
    CHECK(!wh_link_auto_enabled(&l) && l.state == WH_LINK_IDLE, "no target, no intent");
    wh_link_arm(&l, NULL, now);
    CHECK(!wh_link_auto_enabled(&l), "arm without a target stays idle");

    wh_link_arm(&l, &t, now);
    (void)wh_link_tick(&l, now);
    /* The stack reported a bonded identity (RPA resolution) on open. */
    wh_link_mark_connected(&l, now + 4000, &id);
    CHECK(memcmp(l.target.bda, id.bda, 6) == 0, "identity bytes replace the address");
    CHECK(l.recovered == 0, "no auto attempt -> no recovery counter");
    CHECK(strcmp(wh_link_state_str(l.state), "connected") == 0, "state string");

    /* Stuck scan: the owner never reported a result. */
    wh_link_mark_disconnected(&l, now + 5000, 0x3E);
    CHECK(wh_link_tick(&l, now + 5000 + WH_LINK_FIRST_DELAY_MS) == WH_LINK_ACT_SCAN,
          "recovery scan started");
    CHECK(wh_link_tick(&l, now + 5000 + WH_LINK_FIRST_DELAY_MS + 4700) == WH_LINK_ACT_NONE,
          "wedged scan counted as a miss");
    CHECK(l.state == WH_LINK_WAITING && l.fails == 1, "policy unblocked after the wedge");
    CHECK(l.scan_windows == 2, "one scan per recovery cycle (arm + drop)");

    /* Rapid drops never overflow the counters. */
    wh_link_init(&l);
    wh_link_arm(&l, &t, 0);
    for (uint32_t i = 0; i < 5000; i++) {
        wh_link_mark_connected(&l, (uint64_t)i * 10u, NULL);
        wh_link_mark_disconnected(&l, (uint64_t)i * 10u + 5u, 0x08);
    }
    CHECK(wh_link_auto_enabled(&l), "intent survives rapid drop cycles");
    CHECK(l.fails == 0 && l.attempts == 0, "drop cycles never inflate counters");
    CHECK(l.state == WH_LINK_WAITING, "ends in WAITING");
}


static void test_link_manual_connect_ticket(void)
{
    wh_link_t l;
    wh_link_target_t t = make_target(0x77);
    uint64_t now = 0;
    uint32_t seq;

    wh_link_init(&l);
    CHECK(wh_link_begin_connect(&l, now, false) == 0, "no target -> no ticket");

    wh_link_arm(&l, &t, now);
    seq = wh_link_begin_connect(&l, now + 10, false);
    CHECK(seq != 0, "manual connect issues a ticket");
    CHECK(l.state == WH_LINK_CONNECTING, "manual connect enters CONNECTING");
    CHECK(l.attempts == 0, "manual connect is not an auto attempt");
    CHECK(wh_link_tick(&l, now + 10 + WH_LINK_OPEN_TIMEOUT_MS) == WH_LINK_ACT_NONE,
          "manual open is bounded by the same timeout");
    CHECK(l.state == WH_LINK_WAITING, "manual timeout returns to WAITING");
    CHECK(l.fails == 1, "manual timeout counts as a failure");

    seq = wh_link_begin_connect(&l, now + 20, false);
    CHECK(seq != 0, "new ticket after the timeout");
    CHECK(wh_link_on_connect_result(&l, now + 1000, seq, true), "manual result accepted");
    CHECK(l.state == WH_LINK_CONNECTED, "manual connect -> CONNECTED");
    CHECK(l.recovered == 0, "manual connect is not counted as recovery");
}


static void test_ed25519(void)
{
    /* RFC 8032 section 7.1 test vectors (message is a byte, not ASCII). */
    static const uint8_t pk1[32] = {
        0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5, 0x4b, 0xfe, 0xd3,
        0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3, 0xda, 0xa6, 0x23, 0x25,
        0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51, 0x1a,
    };
    static const uint8_t sig1[64] = {
        0xe5, 0x56, 0x43, 0x00, 0xc3, 0x60, 0xac, 0x72, 0x90, 0x86, 0xe2, 0xcc,
        0x80, 0x6e, 0x82, 0x8a, 0x84, 0x87, 0x7f, 0x1e, 0xb8, 0xe5, 0xd9, 0x74,
        0xd8, 0x73, 0xe0, 0x65, 0x22, 0x49, 0x01, 0x55, 0x5f, 0xb8, 0x82, 0x15,
        0x90, 0xa3, 0x3b, 0xac, 0xc6, 0x1e, 0x39, 0x70, 0x1c, 0xf9, 0xb4, 0x6b,
        0xd2, 0x5b, 0xf5, 0xf0, 0x59, 0x5b, 0xbe, 0x24, 0x65, 0x51, 0x41, 0x43,
        0x8e, 0x7a, 0x10, 0x0b,
    };
    static const uint8_t pk2[32] = {
        0x3d, 0x40, 0x17, 0xc3, 0xe8, 0x43, 0x89, 0x5a, 0x92, 0xb7, 0x0a, 0xa7,
        0x4d, 0x1b, 0x7e, 0xbc, 0x9c, 0x98, 0x2c, 0xcf, 0x2e, 0xc4, 0x96, 0x8c,
        0xc0, 0xcd, 0x55, 0xf1, 0x2a, 0xf4, 0x66, 0x0c,
    };
    static const uint8_t sig2[64] = {
        0x92, 0xa0, 0x09, 0xa9, 0xf0, 0xd4, 0xca, 0xb8, 0x72, 0x0e, 0x82, 0x0b,
        0x5f, 0x64, 0x25, 0x40, 0xa2, 0xb2, 0x7b, 0x54, 0x16, 0x50, 0x3f, 0x8f,
        0xb3, 0x76, 0x22, 0x23, 0xeb, 0xdb, 0x69, 0xda, 0x08, 0x5a, 0xc1, 0xe4,
        0x3e, 0x15, 0x99, 0x6e, 0x45, 0x8f, 0x36, 0x13, 0xd0, 0xf1, 0x1d, 0x8c,
        0x38, 0x7b, 0x2e, 0xae, 0xb4, 0x30, 0x2a, 0xee, 0xb0, 0x0d, 0x29, 0x16,
        0x12, 0xbb, 0x0c, 0x00,
    };
    uint8_t msg2[1] = {0x72};
    uint8_t hash[64];
    CHECK(wh_ed25519_verify(pk1, NULL, 0, sig1) == 0, "RFC 8032 vector 1 verifies");
    CHECK(wh_ed25519_verify(pk2, msg2, sizeof(msg2), sig2) == 0,
          "RFC 8032 vector 2 verifies");
    CHECK(wh_ed25519_verify(pk2, msg2, sizeof(msg2), sig1) != 0,
          "signature from another key is rejected");
    {
        uint8_t bad[64];

        memcpy(bad, sig2, sizeof(bad));
        bad[0] ^= 0x01;
        CHECK(wh_ed25519_verify(pk2, msg2, sizeof(msg2), bad) != 0,
              "tampered signature is rejected");
    }
    wh_sha512((const uint8_t *)"abc", 3, hash);
    check_hex("sha512(abc)", hash, sizeof(hash),
              "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
              "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f");
}

static void test_ota_policy(void)
{
    wh_ota_check_t c;
    int vc;

    vc = wh_ota_semver_cmp("0.10.0", "0.9.0");
    CHECK(vc > 0, "0.10.0 > 0.9.0 (numeric, not lexical)");
    CHECK(wh_ota_semver_cmp("0.9.0", "0.9.0") == 0, "equal versions compare 0");
    CHECK(wh_ota_semver_cmp("0.9.0-beta.1", "0.9.0") < 0, "prerelease sorts before release");
    CHECK(wh_ota_semver_cmp("0.9.0-beta.2", "0.9.0-beta.10") < 0,
          "prerelease numeric identifiers compare numerically");
    CHECK(wh_ota_semver_cmp("v1.2.3", "1.2.3") == 0, "leading v is accepted");
    CHECK(wh_ota_semver_cmp("banana", "1.0.0") == -2, "invalid version rejected");

    memset(&c, 0, sizeof(c));
    c.schema = "breezekeys.ota.v1";
    c.chip = "esp32c3";
    c.hardware = "esp32-c3-devkitm-1";
    c.compatible = "esp32-c3-devkitm-1,esp32-c3-devkitc-02";
    c.size = 1500000;
    c.partition_size = 0x1C0000;
    c.sha256 = "0000000000000000000000000000000000000000000000000000000000000000";
    c.url = "https://example.test/fw.bin";
    c.version = "0.10.0";
    c.running_version = "0.9.0";
    c.channel = "beta";
    c.signature_ok = true;
    CHECK(wh_ota_check_fields(&c) == WH_OTA_ACCEPT, "valid manifest accepted");

    c.chip = "esp32s3";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_CHIP, "wrong chip rejected");
    c.chip = "esp32c3";
    c.hardware = "esp32-c3-devkitc-02";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_ACCEPT, "hardware list entry accepted");
    c.hardware = "esp32s3-devkitc-1";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_HARDWARE, "wrong hardware rejected");
    c.hardware = "esp32-c3-devkitm-1";
    c.size = 0x1C0000 + 1;
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_SIZE, "oversized image rejected");
    c.size = 1500000;
    c.partition_size = c.size + 4096 - 1;
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_SIZE, "no safety margin rejected");
    c.partition_size = 0x1C0000;
    c.sha256 = "zz";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_HASH, "bad sha256 rejected");
    c.sha256 = "1111111111111111111111111111111111111111111111111111111111111111";
    c.url = "http://example.test/fw.bin";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_INSECURE_URL, "http URL rejected");
    c.url = "https://example.test/fw.bin";
    c.signature_ok = false;
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_SIGNATURE, "missing signature rejected");
    c.signature_ok = true;
    c.schema = "other";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_SCHEMA, "unknown schema rejected");
    c.schema = "breezekeys.ota.v1";
    c.channel = "nightly";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_CHANNEL, "unknown channel rejected");
    c.channel = "stable";
    c.version = "0.9.0";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_SAME_VERSION, "same version rejected");
    c.version = "0.8.0";
    CHECK(wh_ota_check_fields(&c) == WH_OTA_REJECT_DOWNGRADE, "downgrade blocked by default");
    c.allow_downgrade = true;
    CHECK(wh_ota_check_fields(&c) == WH_OTA_ACCEPT, "serial recovery can force a downgrade");

    CHECK(strcmp(wh_ota_state_str(WH_OTA_DOWNLOADING), "DOWNLOADING") == 0,
          "state string helper");
    CHECK(wh_ota_state_from_str("ROLLED_BACK") == WH_OTA_ROLLED_BACK, "state parse helper");
    CHECK(wh_ota_state_from_str("nope") == -1, "unknown state rejected");
    CHECK(wh_ota_state_busy(WH_OTA_DOWNLOADING), "download counts as busy");
    CHECK(!wh_ota_state_busy(WH_OTA_SUCCESS), "success is not busy");
    CHECK(wh_ota_state_may_cancel(WH_OTA_DOWNLOADING), "cancel allowed while downloading");
    CHECK(!wh_ota_state_may_cancel(WH_OTA_READY), "cancel forbidden after switching slots");
    CHECK(wh_ota_state_needs_health_check(WH_OTA_SELF_TEST), "self-test survives reboot");
    CHECK(wh_ota_percent(0, 100) == 0, "percent before data is 0");
    CHECK(wh_ota_percent(50, 100) == 50, "percent half");
    CHECK(wh_ota_percent(100, 100) == 100, "percent complete");
    CHECK(wh_ota_percent(1, 0) == 0, "unknown total does not divide by zero");
}

static void test_text_input(void)
{
    wh_text_key_t key;
    wh_text_t text;
    size_t bad = 0;
    char longbuf[WH_TEXT_MAX_CHARS + 2];
    char edge[WH_TEXT_MAX_CHARS + 1];
    uint64_t now = 0;

    CHECK(wh_text_map_char('a', &key) == 0 && key.modifier == 0 && key.usage == 0x04,
          "lowercase a maps to usage 0x04");
    CHECK(wh_text_map_char('A', &key) == 0 && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x04,
          "uppercase A maps to LShift + 0x04");
    CHECK(wh_text_map_char('1', &key) == 0 && key.usage == 0x1E, "digit 1 usage");
    CHECK(wh_text_map_char('0', &key) == 0 && key.usage == 0x27, "digit 0 usage");
    CHECK(wh_text_map_char('!', &key) == 0 && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x1E,
          "! maps to LShift + 1");
    CHECK(wh_text_map_char('\n', &key) == 0 && key.usage == 0x28, "newline maps to Enter");
    CHECK(wh_text_map_char('\t', &key) == 0 && key.usage == 0x2B, "tab maps to Tab");
    CHECK(wh_text_map_char('\b', &key) == 0 && key.usage == 0x2A, "backspace maps to 0x2A");
    CHECK(wh_text_map_char(' ', &key) == 0 && key.usage == 0x2C, "space maps to 0x2C");
    CHECK(wh_text_map_char('_', &key) == 0 && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x2D,
          "underscore maps to LShift + -");
    CHECK(wh_text_map_char('{', &key) == 0 && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x2F,
          "brace maps to LShift + [");
    CHECK(wh_text_map_char('?', &key) == 0 && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x38,
          "question mark maps to LShift + /");
    CHECK(wh_text_map_char('\r', &key) != 0, "carriage return is rejected");
    CHECK(wh_text_map_char(0x7f, &key) != 0, "DEL is rejected");
    CHECK(wh_text_map_char(0x1b, &key) != 0, "escape is rejected");
    CHECK(wh_text_map_char((char)0xc3, &key) != 0, "UTF-8 lead byte is rejected");

    CHECK(wh_text_check("", 0, WH_TEXT_INTERVAL_DEFAULT_MS, &bad) == WH_TEXT_ERR_EMPTY,
          "empty chunk is rejected");
    memset(longbuf, 'a', sizeof(longbuf));
    CHECK(wh_text_check(longbuf, sizeof(longbuf), WH_TEXT_INTERVAL_DEFAULT_MS, &bad) ==
              WH_TEXT_ERR_LONG,
          "chunk over 128 bytes is rejected");
    CHECK(wh_text_check("a", 1, WH_TEXT_INTERVAL_MIN_MS - 1, &bad) ==
              WH_TEXT_ERR_INTERVAL,
          "interval below the minimum is rejected");
    CHECK(wh_text_check("a", 1, WH_TEXT_INTERVAL_MAX_MS + 1, &bad) ==
              WH_TEXT_ERR_INTERVAL,
          "interval above the maximum is rejected");
    bad = 99;
    CHECK(wh_text_check("a\xc3\xa9", 3, WH_TEXT_INTERVAL_DEFAULT_MS, &bad) ==
              WH_TEXT_ERR_CHAR &&
              bad == 1,
          "non-ASCII reports the byte index");

    memset(edge, 'a', WH_TEXT_MAX_CHARS);
    edge[WH_TEXT_MAX_CHARS] = '\0';
    CHECK(wh_text_check(edge, WH_TEXT_MAX_CHARS, WH_TEXT_INTERVAL_DEFAULT_MS, &bad) ==
              WH_TEXT_OK,
          "exactly 128 chars are accepted");

    memset(&text, 0, sizeof(text));
    CHECK(wh_text_start(&text, "ab", 2, WH_TEXT_INTERVAL_DEFAULT_MS, now) == WH_TEXT_OK,
          "two-char chunk starts");
    CHECK(wh_text_active(&text), "chunk is active after start");
    CHECK(wh_text_tick(&text, 0, &key) == WH_TEXT_EVT_PRESS && key.usage == 0x04,
          "first key pressed immediately");
    CHECK(text.key_down, "key-down state is tracked");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS - 1, &key) == WH_TEXT_EVT_NONE,
          "release waits for the 8 ms hold");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS, &key) == WH_TEXT_EVT_RELEASE,
          "release after 8 ms");
    CHECK(!text.key_down, "key-down cleared on release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + 10, &key) == WH_TEXT_EVT_NONE,
          "next key waits for interval_ms");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS, &key) ==
              WH_TEXT_EVT_PRESS &&
              key.usage == 0x05,
          "second key at the interval boundary");
    CHECK(wh_text_tick(&text,
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS + WH_TEXT_KEY_GAP_MS,
                       &key) == WH_TEXT_EVT_RELEASE,
          "final release");
    CHECK(wh_text_tick(&text,
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS + WH_TEXT_KEY_GAP_MS + 1,
                       &key) == WH_TEXT_EVT_DONE,
          "done follows the final release");
    CHECK(!wh_text_active(&text), "done clears the chunk");
    CHECK(wh_text_sent(&text) == 2 && wh_text_total(&text) == 2,
          "sent/total counters");

    CHECK(wh_text_start(&text, "a\nA", 3, WH_TEXT_INTERVAL_DEFAULT_MS, now) == WH_TEXT_OK,
          "newline chunk starts");
    CHECK(wh_text_tick(&text, 0, &key) == WH_TEXT_EVT_PRESS, "newline: a press");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS, &key) == WH_TEXT_EVT_RELEASE,
          "newline: a release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS, &key) ==
              WH_TEXT_EVT_PRESS && key.usage == 0x28,
          "newline: Enter press after the normal gap");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS, &key) == WH_TEXT_EVT_RELEASE,
          "newline: Enter release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_CONTROL_GAP_MS - 1, &key) ==
              WH_TEXT_EVT_NONE,
          "newline: uppercase after Enter waits the control gap");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_CONTROL_GAP_MS, &key) ==
              WH_TEXT_EVT_PRESS && key.modifier == WH_TEXT_MOD_LSHIFT,
          "newline: uppercase A after the control gap");

    CHECK(wh_text_start(&text, "x", 1, WH_TEXT_INTERVAL_DEFAULT_MS, now) == WH_TEXT_OK,
          "abort chunk starts");
    CHECK(wh_text_tick(&text, 0, &key) == WH_TEXT_EVT_PRESS, "abort chunk presses");
    wh_text_reset(&text);
    CHECK(!text.key_down && !wh_text_active(&text) && wh_text_sent(&text) == 0,
          "reset releases the key state");
}

static void test_text_unicode(void)
{
    wh_text_t text;
    wh_text_key_t key;
    uint16_t cps = 0;
    size_t bad = 0;

    CHECK(wh_text_check_utf8("中文A", 7, WH_TEXT_INTERVAL_DEFAULT_MS, &bad, &cps) ==
              WH_TEXT_OK && cps == 3,
          "UTF-8 Chinese + ASCII counts 3 code points");
    CHECK(wh_text_check_utf8("\xF0\x9F\x98\x80", 4, WH_TEXT_INTERVAL_DEFAULT_MS, &bad, &cps) ==
              WH_TEXT_ERR_CHAR && bad == 0,
          "non-BMP emoji is rejected");
    CHECK(wh_text_check_utf8("\xC3\x28", 2, WH_TEXT_INTERVAL_DEFAULT_MS, &bad, &cps) ==
              WH_TEXT_ERR_CHAR && bad == 0,
          "bad UTF-8 continuation is rejected");

    memset(&text, 0, sizeof(text));
    CHECK(wh_text_start(&text, "中文A", 7, WH_TEXT_INTERVAL_DEFAULT_MS, 0) == WH_TEXT_OK,
          "Unicode chunk starts");
    CHECK(wh_text_tick(&text, 0, &key) == WH_TEXT_EVT_PRESS && key.unicode &&
              key.codepoint == 0x4E2Du,
          "first Chinese code point is emitted as Unicode");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS, &key) == WH_TEXT_EVT_RELEASE,
          "Chinese release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS, &key) ==
              WH_TEXT_EVT_PRESS && key.unicode && key.codepoint == 0x6587u,
          "second Chinese code point");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS, &key) == WH_TEXT_EVT_RELEASE,
          "second Chinese release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS, &key) ==
              WH_TEXT_EVT_PRESS && !key.unicode && key.modifier == WH_TEXT_MOD_LSHIFT &&
              key.usage == 0x04,
          "ASCII A follows Unicode with Shift");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS + WH_TEXT_KEY_GAP_MS,
                       &key) == WH_TEXT_EVT_RELEASE,
          "ASCII release");
    CHECK(wh_text_tick(&text, WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS +
                       WH_TEXT_KEY_GAP_MS + WH_TEXT_INTERVAL_DEFAULT_MS + WH_TEXT_KEY_GAP_MS + 1,
                       &key) == WH_TEXT_EVT_DONE,
          "Unicode chunk done");
    CHECK(wh_text_sent(&text) == 3 && wh_text_total(&text) == 3, "Unicode sent/total");
}

static void test_switch_intent(void)
{
    uint8_t psk[32];
    uint8_t dgram[WH_SWITCH_DGRAM_LEN];
    uint8_t copy[WH_SWITCH_DGRAM_LEN];
    uint8_t bad_psk[32];
    uint64_t ts = 0;
    int8_t delta = 0;
    char hex[65];

    for (int i = 0; i < 32; i++) {
        psk[i] = (uint8_t)i;
        bad_psk[i] = (uint8_t)i;
    }
    bad_psk[0] ^= 0x01;

    CHECK(wh_switch_build(1700000000123ull, 1, psk, dgram) == WH_SWITCH_DGRAM_LEN,
          "intent datagram is 44 bytes");
    wh_hex_encode(dgram + WH_SWITCH_HEADER_LEN, 32, hex);
    CHECK(strcmp(hex, "356d9eb5f798eaa7ca57cc350ad03cf6c5b2ccb9b49cb91170a3fc51f4764403") == 0,
          "intent HMAC matches the shared Rust/C test vector");
    CHECK(wh_switch_verify(dgram, sizeof(dgram), psk, &ts, &delta) == 0, "valid intent verifies");
    CHECK(ts == 1700000000123ull && delta == 1, "timestamp/delta roundtrip");
    CHECK(wh_switch_build(1700000000123ull, -1, psk, dgram) == WH_SWITCH_DGRAM_LEN,
          "previous-host intent builds");
    CHECK(wh_switch_verify(dgram, sizeof(dgram), psk, &ts, &delta) == 0, "previous intent verifies");
    CHECK(delta == -1, "previous delta is -1");

    CHECK(wh_switch_build(1700000000123ull, 0, psk, dgram) == 0, "delta 0 is rejected");
    CHECK(wh_switch_build(1700000000123ull, 2, psk, dgram) == 0, "delta 2 is rejected");

    memcpy(copy, dgram, sizeof(copy));
    CHECK(wh_switch_verify(copy, sizeof(copy), bad_psk, &ts, &delta) != 0,
          "wrong PSK rejected");

    memcpy(copy, dgram, sizeof(copy));
    copy[3] = 0x01; /* flip -1 -> +1 without recomputing the HMAC */
    CHECK(wh_switch_verify(copy, sizeof(copy), psk, &ts, &delta) != 0,
          "tampered delta rejected");
    memcpy(copy, dgram, sizeof(copy));
    copy[4] ^= 0x01;
    CHECK(wh_switch_verify(copy, sizeof(copy), psk, &ts, &delta) != 0,
          "tampered timestamp rejected");
    memcpy(copy, dgram, sizeof(copy));
    copy[0] = 0x00;
    CHECK(wh_switch_verify(copy, sizeof(copy), psk, &ts, &delta) != 0, "bad magic rejected");
    CHECK(wh_switch_verify(dgram, sizeof(dgram) - 1, psk, &ts, &delta) != 0,
          "short datagram rejected");

    /* v2: stationary cursor position sample + zone math. */
    uint8_t pos = 0;
    CHECK(wh_switch_build_pos(1700000000123ull, 128, psk, dgram) == WH_SWITCH_DGRAM_LEN,
          "position sample builds");
    wh_hex_encode(dgram + WH_SWITCH_HEADER_LEN, 32, hex);
    CHECK(strcmp(hex, "99d0c9c1af749fe6806f63092e919663192990e4e34f9536b7b0eea780a2c7de") == 0,
          "position HMAC matches the shared Rust/C test vector");
    CHECK(wh_switch_verify_pos(dgram, sizeof(dgram), psk, &ts, &pos) == 0,
          "position sample verifies");
    CHECK(ts == 1700000000123ull && pos == 128, "timestamp/pos roundtrip");
    CHECK(wh_switch_verify_pos(dgram, sizeof(dgram), bad_psk, &ts, &pos) != 0,
          "position sample wrong PSK rejected");
    memcpy(copy, dgram, sizeof(copy));
    copy[3] = 127;
    CHECK(wh_switch_verify_pos(copy, sizeof(copy), psk, &ts, &pos) != 0,
          "tampered position rejected");
    CHECK(wh_switch_verify_pos(dgram, sizeof(dgram) - 1, psk, &ts, &pos) != 0,
          "short position sample rejected");
    CHECK(wh_switch_verify(dgram, sizeof(dgram), psk, &ts, &delta) != 0,
          "v2 sample is not accepted as a v1 delta");

    CHECK(wh_switch_zone(0, 2) == 0 && wh_switch_zone(127, 2) == 0 &&
              wh_switch_zone(128, 2) == 1 && wh_switch_zone(255, 2) == 1,
          "two equal zones split at 128");
    CHECK(wh_switch_zone_start(0, 2) == 0 && wh_switch_zone_start(1, 2) == 128,
          "two-zone seams");
    CHECK(wh_switch_zone(85, 3) == 0 && wh_switch_zone(86, 3) == 1 &&
              wh_switch_zone(170, 3) == 1 && wh_switch_zone(171, 3) == 2,
          "three zones use 86/171 seams");
    CHECK(wh_switch_zone_start(1, 3) == 86 && wh_switch_zone_start(2, 3) == 171,
          "three-zone seam positions");
    CHECK(wh_switch_seam_zone(128, 0, 2) == 1 && wh_switch_seam_zone(130, 0, 2) == 1,
          "right seam inside the band");
    CHECK(wh_switch_seam_zone(131, 0, 2) == -1 && wh_switch_seam_zone(200, 0, 2) == -1,
          "far from the seam is ignored");
    CHECK(wh_switch_seam_zone(127, 1, 2) == 0 && wh_switch_seam_zone(126, 1, 2) == 0,
          "left seam inside the band");
    CHECK(wh_switch_seam_zone(125, 1, 2) == -1 && wh_switch_seam_zone(128, 1, 2) == -1,
          "wrong side / same zone ignored");
    CHECK(wh_switch_seam_zone(127, 0, 2) == -1, "cursor in the active zone is ignored");
    CHECK(wh_switch_seam_zone(86, 0, 3) == 1 && wh_switch_seam_zone(88, 0, 3) == 1 &&
              wh_switch_seam_zone(89, 0, 3) == -1,
          "three-zone first seam");
    CHECK(wh_switch_seam_zone(85, 1, 3) == 0 && wh_switch_seam_zone(83, 1, 3) == -1,
          "three-zone reverse seam");
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[wh_core_tests] portable ESP controller core tests\n");
    test_crypto();
    test_proto();
    test_discovery();
    test_hosts();
    test_kbd();
    test_client_sessions();
    test_link_basic_recovery();
    test_link_backoff_cap();
    test_link_open_failure_and_stale_result();
    test_link_connect_timeout();
    test_link_disconnect_and_user_cancel();
    test_link_identity_and_wedge_guards();
    test_link_manual_connect_ticket();
    test_ed25519();
    test_ota_policy();
    test_text_input();
    test_text_unicode();
    test_switch_intent();
    printf("[wh_core_tests] checks=%d failures=%d\n", g_checks, g_failures);
    if (g_failures == 0) {
        printf("[wh_core_tests] PASS: %d checks\n", g_checks);
        return 0;
    }
    printf("[wh_core_tests] FAIL\n");
    return 1;
}
