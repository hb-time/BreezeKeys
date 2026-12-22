/*
 * uhid_proto_tests - standalone unit tests for SHA-256/HMAC-SHA256,
 * constant-time compare, hex helpers, Wire Protocol v1 framing/parser and
 * the CSPRNG wrapper. Runs on-device (adb shell) or any Android/Linux target
 * with the NDK toolchain; needs no /dev/uhid access.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "uhidbridge/crypto.h"
#include "uhidbridge/protocol.h"
#include "uhidbridge/rand.h"
#include "uhidbridge/selfcheck.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(cond)) {                                                       \
            g_failures++;                                                    \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                    \
    } while (0)

static void check_digest(const char *label, const uint8_t *got, size_t got_len,
                         const char *expected_hex)
{
    uint8_t expected[256];
    size_t n = strlen(expected_hex) / 2;
    char got_hex[2 * 256 + 1];

    g_checks++;
    if (n > sizeof(expected) || got_len != n ||
        crypto_hex_decode(expected_hex, expected, n) != 0 ||
        memcmp(got, expected, n) != 0) {
        g_failures++;
        crypto_hex_encode(got, got_len, got_hex);
        fprintf(stderr, "FAIL %s\n  got:      %s\n  expected: %s\n",
                label, got_hex, expected_hex);
    }
}

static void test_sha256(void)
{
    uint8_t out[SHA256_DIGEST_SIZE];
    sha256_ctx ctx;
    static const char *multi =
        "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

    sha256((const uint8_t *)"", 0, out);
    check_digest("sha256(empty)", out, sizeof(out),
                 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    sha256((const uint8_t *)"abc", 3, out);
    check_digest("sha256(abc)", out, sizeof(out),
                 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    sha256((const uint8_t *)multi, strlen(multi), out);
    check_digest("sha256(56-byte multi-block)", out, sizeof(out),
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");

    /* Streaming one byte at a time must produce the same digest. */
    sha256_init(&ctx);
    for (size_t i = 0; i < strlen(multi); i++) {
        sha256_update(&ctx, (const uint8_t *)&multi[i], 1);
    }
    sha256_final(&ctx, out);
    check_digest("sha256(streaming 1-byte updates)", out, sizeof(out),
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

static void check_hmac_case(const char *label, const uint8_t *key, size_t key_len,
                            const uint8_t *data, size_t data_len,
                            const char *expected_hex)
{
    uint8_t mac[HMAC_SHA256_SIZE];
    hmac_sha256_ctx ctx;
    char label2[96];

    hmac_sha256(key, key_len, data, data_len, mac);
    check_digest(label, mac, sizeof(mac), expected_hex);

    hmac_sha256_init(&ctx, key, key_len);
    hmac_sha256_update(&ctx, data, data_len / 2);
    hmac_sha256_update(&ctx, data + data_len / 2, data_len - data_len / 2);
    hmac_sha256_final(&ctx, mac);
    snprintf(label2, sizeof(label2), "%s (streaming)", label);
    check_digest(label2, mac, sizeof(mac), expected_hex);
}

static void test_hmac_sha256(void)
{
    uint8_t key[131];
    uint8_t data[64];
    static const char *msg1 = "Hi There";
    static const char *msg2 = "what do ya want for nothing?";
    static const char *msg6 = "Test Using Larger Than Block-Size Key - Hash Key First";
    static const char *msg7 =
        "This is a test using a larger than block-size key and a larger than "
        "block-size data. The key needs to be hashed before being used by the "
        "HMAC algorithm.";

    /* RFC 4231 Test Case 1 */
    memset(key, 0x0b, 20);
    check_hmac_case("RFC4231 TC1", key, 20, (const uint8_t *)msg1, strlen(msg1),
                    "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7");

    /* RFC 4231 Test Case 2 */
    check_hmac_case("RFC4231 TC2", (const uint8_t *)"Jefe", 4,
                    (const uint8_t *)msg2, strlen(msg2),
                    "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");

    /* RFC 4231 Test Case 3 */
    memset(key, 0xaa, 20);
    memset(data, 0xdd, 50);
    check_hmac_case("RFC4231 TC3", key, 20, data, 50,
                    "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe");

    /* RFC 4231 Test Case 6 (key larger than the 64-byte block) */
    memset(key, 0xaa, sizeof(key));
    check_hmac_case("RFC4231 TC6", key, sizeof(key), (const uint8_t *)msg6,
                    strlen(msg6),
                    "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54");

    /* RFC 4231 Test Case 7 (large key and large data) */
    check_hmac_case("RFC4231 TC7", key, sizeof(key), (const uint8_t *)msg7,
                    strlen(msg7),
                    "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2");
}

static void test_compare_and_hex(void)
{
    uint8_t a[32];
    uint8_t b[32];
    uint8_t decoded[32];
    char hex[65];

    for (size_t i = 0; i < sizeof(a); i++) {
        a[i] = (uint8_t)(i * 7u + 3u);
    }
    memcpy(b, a, sizeof(a));
    CHECK(crypto_constant_time_equal(a, b, sizeof(a)));

    b[0] ^= 1u;
    CHECK(!crypto_constant_time_equal(a, b, sizeof(a)));
    b[0] = a[0];
    b[15] ^= 0x80u;
    CHECK(!crypto_constant_time_equal(a, b, sizeof(a)));
    b[15] = a[15];
    b[31] ^= 0x01u;
    CHECK(!crypto_constant_time_equal(a, b, sizeof(a)));

    crypto_hex_encode(a, sizeof(a), hex);
    CHECK(strlen(hex) == 64);
    CHECK(strncmp(hex, "030a11181f262d34", 16) == 0);
    CHECK(crypto_hex_decode(hex, decoded, sizeof(decoded)) == 0);
    CHECK(memcmp(decoded, a, sizeof(a)) == 0);

    CHECK(crypto_hex_decode("030a11181f262d3", decoded, sizeof(decoded)) == -1);
    CHECK(crypto_hex_decode("030a11181f262d3g", decoded, 8) == -1);
    {
        char upper[65];

        crypto_hex_encode(a, sizeof(a), upper);
        for (size_t i = 0; upper[i] != '\0'; i++) {
            if (upper[i] >= 'a' && upper[i] <= 'f') {
                upper[i] = (char)(upper[i] - 'a' + 'A');
            }
        }
        CHECK(crypto_hex_decode(upper, decoded, sizeof(decoded)) == 0);
        CHECK(memcmp(decoded, a, sizeof(a)) == 0);
    }
}

static void test_protocol_build(void)
{
    uint8_t payload[32];
    uint8_t frame[PROTO_MAX_FRAME];
    uint8_t challenge[32];
    uint8_t expected_hdr[6] = {0x57, 0x4B, 0x01, 0x10, 0x08, 0x00};
    size_t n;

    memset(payload, 0, sizeof(payload));
    payload[2] = 0x12;
    n = proto_build_frame(PROTO_MSG_KBD_REPORT, payload, 8, frame, sizeof(frame));
    CHECK(n == 14);
    CHECK(memcmp(frame, expected_hdr, sizeof(expected_hdr)) == 0);
    CHECK(memcmp(frame + PROTO_HEADER_SIZE, payload, 8) == 0);

    for (size_t i = 0; i < sizeof(challenge); i++) {
        challenge[i] = (uint8_t)(0xA0u + i);
    }
    n = proto_build_frame(PROTO_MSG_AUTH_CHALLENGE, challenge, 32, frame, sizeof(frame));
    CHECK(n == 38);
    CHECK(frame[3] == PROTO_MSG_AUTH_CHALLENGE);
    CHECK(frame[4] == 32 && frame[5] == 0);
    CHECK(memcmp(frame + PROTO_HEADER_SIZE, challenge, 32) == 0);

    n = proto_build_frame(PROTO_MSG_MOUSE_REPORT, payload, 7, frame, sizeof(frame));
    CHECK(n == 13);
    CHECK(frame[3] == PROTO_MSG_MOUSE_REPORT && frame[4] == 7 && frame[5] == 0);

    /* Length must match the type exactly. */
    CHECK(proto_build_frame(PROTO_MSG_KBD_REPORT, payload, 7, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(PROTO_MSG_MOUSE_REPORT, payload, 8, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(PROTO_MSG_DEV_CONFIG, payload, 2, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(PROTO_MSG_AUTH_CHALLENGE, payload, 8, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(0x77, payload, 1, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(0x00, payload, 0, frame, sizeof(frame)) == 0);
    CHECK(proto_build_frame(PROTO_MSG_AUTH_RESULT, NULL, 1, frame, sizeof(frame)) == 0);

    /* Output capacity is honored. */
    CHECK(proto_build_frame(PROTO_MSG_PING, payload, 8, frame, 13) == 0);
    CHECK(proto_build_frame(PROTO_MSG_PING, payload, 8, frame, 14) == 14);

    CHECK(proto_expected_length(PROTO_MSG_AUTH_CHALLENGE) == 32);
    CHECK(proto_expected_length(PROTO_MSG_AUTH_RESPONSE) == 32);
    CHECK(proto_expected_length(PROTO_MSG_AUTH_RESULT) == 1);
    CHECK(proto_expected_length(PROTO_MSG_DEV_CONFIG) == 1);
    CHECK(proto_expected_length(PROTO_MSG_KBD_REPORT) == 8);
    CHECK(proto_expected_length(PROTO_MSG_KBD_LED) == 1);
    CHECK(proto_expected_length(PROTO_MSG_MOUSE_REPORT) == 7);
    CHECK(proto_expected_length(PROTO_MSG_PING) == 8);
    CHECK(proto_expected_length(PROTO_MSG_PONG) == 8);
    CHECK(proto_expected_length(0x00) == -1);
    CHECK(proto_expected_length(0x77) == -1);
    CHECK(strcmp(proto_type_name(PROTO_MSG_KBD_REPORT), "KBD_REPORT") == 0);
    CHECK(strcmp(proto_type_name(PROTO_MSG_PONG), "PONG") == 0);
    CHECK(strcmp(proto_type_name(0x77), "UNKNOWN") == 0);
}

static void check_stream_frame(const proto_frame *frame, int index,
                               const uint8_t *challenge, const uint8_t *ts,
                               const uint8_t *kbd, const uint8_t *mouse)
{
    static const uint8_t types[6] = {
        PROTO_MSG_AUTH_CHALLENGE, PROTO_MSG_PING, PROTO_MSG_PONG,
        PROTO_MSG_KBD_REPORT, PROTO_MSG_MOUSE_REPORT, PROTO_MSG_KBD_LED,
    };
    static const uint16_t lens[6] = {32, 8, 8, 8, 7, 1};

    if (index < 0 || index >= 6) {
        CHECK(false);
        return;
    }
    CHECK(frame->type == types[index]);
    CHECK(frame->length == lens[index]);
    switch (index) {
    case 0:
        CHECK(memcmp(frame->payload, challenge, 32) == 0);
        break;
    case 1:
    case 2:
        CHECK(memcmp(frame->payload, ts, 8) == 0);
        break;
    case 3:
        CHECK(memcmp(frame->payload, kbd, 8) == 0);
        break;
    case 4:
        CHECK(memcmp(frame->payload, mouse, 7) == 0);
        break;
    case 5:
        CHECK(frame->payload[0] == 0x05);
        break;
    default:
        break;
    }
}

static void test_parser_streaming(void)
{
    uint8_t stream[256];
    size_t stream_len = 0;
    uint8_t challenge[32];
    uint8_t ts[8] = {0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80};
    uint8_t kbd[8] = {0x02, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00};
    uint8_t mouse[7] = {0x01, 0x50, 0x00, 0xB0, 0xFF, 0xFF, 0x01};
    uint8_t led = 0x05;
    proto_parser parser;
    proto_frame frame;
    size_t n;
    int got = 0;

    for (size_t i = 0; i < sizeof(challenge); i++) {
        challenge[i] = (uint8_t)i;
    }
    n = proto_build_frame(PROTO_MSG_AUTH_CHALLENGE, challenge, 32, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 38);
    stream_len += n;
    n = proto_build_frame(PROTO_MSG_PING, ts, 8, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 14);
    stream_len += n;
    n = proto_build_frame(PROTO_MSG_PONG, ts, 8, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 14);
    stream_len += n;
    n = proto_build_frame(PROTO_MSG_KBD_REPORT, kbd, 8, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 14);
    stream_len += n;
    n = proto_build_frame(PROTO_MSG_MOUSE_REPORT, mouse, 7, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 13);
    stream_len += n;
    n = proto_build_frame(PROTO_MSG_KBD_LED, &led, 1, stream + stream_len,
                          sizeof(stream) - stream_len);
    CHECK(n == 7);
    stream_len += n;
    CHECK(stream_len == 100);

    /* --- feed one byte at a time (worst-case header/payload splitting) --- */
    proto_parser_init(&parser);
    got = 0;
    for (size_t i = 0; i < stream_len; i++) {
        size_t fed = proto_parser_feed(&parser, stream + i, 1);
        int rc;

        CHECK(fed == 1);
        while ((rc = proto_parser_next(&parser, &frame)) == 1) {
            check_stream_frame(&frame, got, challenge, ts, kbd, mouse);
            got++;
        }
        CHECK(rc == 0);
    }
    CHECK(got == 6);
    CHECK(parser.len == 0);

    /* --- bulk feed: multiple frames per buffer, bounded by parser capacity --- */
    proto_parser_init(&parser);
    {
        size_t off = 0;

        got = 0;
        while (off < stream_len) {
            size_t want = stream_len - off;
            size_t fed;
            int rc;

            if (want > sizeof(parser.buf)) {
                want = sizeof(parser.buf);
            }
            fed = proto_parser_feed(&parser, stream + off, want);
            CHECK(fed > 0);
            off += fed;
            while ((rc = proto_parser_next(&parser, &frame)) == 1) {
                check_stream_frame(&frame, got, challenge, ts, kbd, mouse);
                got++;
            }
            CHECK(rc == 0);
        }
        CHECK(got == 6);
        CHECK(parser.len == 0);
    }
}

static void test_parser_malformed(void)
{
    proto_parser parser;
    proto_frame frame;
    uint8_t bytes[PROTO_MAX_FRAME + 32];
    uint8_t valid_kbd[14];
    uint8_t kbd[8] = {0};
    uint8_t ping[14];
    uint8_t ts[8] = {0};

    proto_parser_init(&parser);
    bytes[0] = 0x00;
    CHECK(proto_parser_feed(&parser, bytes, 1) == 1);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* bad first magic byte */

    proto_parser_init(&parser);
    bytes[0] = 0x57;
    bytes[1] = 0x00;
    proto_parser_feed(&parser, bytes, 2);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* bad second magic byte */

    proto_parser_init(&parser);
    bytes[0] = 0x57;
    bytes[1] = 0x4B;
    bytes[2] = 0x02;
    proto_parser_feed(&parser, bytes, 3);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* bad version */

    proto_parser_init(&parser);
    bytes[0] = 0x57;
    bytes[1] = 0x4B;
    bytes[2] = 0x01;
    bytes[3] = 0x77;
    bytes[4] = 0x01;
    bytes[5] = 0x00;
    proto_parser_feed(&parser, bytes, 6);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* unknown type */

    proto_parser_init(&parser);
    bytes[3] = PROTO_MSG_KBD_REPORT;
    bytes[4] = 0x07;
    bytes[5] = 0x00;
    proto_parser_feed(&parser, bytes, 6);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* declared length mismatch */

    proto_parser_init(&parser);
    bytes[3] = PROTO_MSG_KBD_REPORT;
    bytes[4] = 0xFF;
    bytes[5] = 0xFF;
    proto_parser_feed(&parser, bytes, 6);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* oversized length */

    proto_parser_init(&parser);
    bytes[3] = PROTO_MSG_KBD_REPORT;
    bytes[4] = 0x08;
    bytes[5] = 0x00;
    proto_parser_feed(&parser, bytes, 5);
    CHECK(proto_parser_next(&parser, &frame) == 0); /* partial header */
    proto_parser_feed(&parser, bytes + 5, 1);
    CHECK(proto_parser_next(&parser, &frame) == 0); /* header done, payload missing */

    /* Partial payload, then completion. */
    CHECK(proto_build_frame(PROTO_MSG_KBD_REPORT, kbd, 8, valid_kbd,
                            sizeof(valid_kbd)) == 14);
    proto_parser_init(&parser);
    proto_parser_feed(&parser, valid_kbd, 13);
    CHECK(proto_parser_next(&parser, &frame) == 0);
    proto_parser_feed(&parser, valid_kbd + 13, 1);
    CHECK(proto_parser_next(&parser, &frame) == 1);
    CHECK(frame.type == PROTO_MSG_KBD_REPORT && frame.length == 8);
    CHECK(parser.len == 0);

    /* Valid frame followed by garbage: first frame succeeds, then -EPROTO. */
    CHECK(proto_build_frame(PROTO_MSG_PING, ts, 8, ping, sizeof(ping)) == 14);
    proto_parser_init(&parser);
    proto_parser_feed(&parser, ping, 14);
    bytes[0] = 0x00;
    proto_parser_feed(&parser, bytes, 1);
    CHECK(proto_parser_next(&parser, &frame) == 1);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO);

    /* Buffer capacity: feed() never overflows and reports a partial copy. */
    proto_parser_init(&parser);
    memset(bytes, 0x57, sizeof(bytes));
    CHECK(proto_parser_feed(&parser, bytes, sizeof(bytes)) == PROTO_MAX_FRAME);
    CHECK(proto_parser_feed(&parser, bytes, 1) == 0);
    CHECK(proto_parser_next(&parser, &frame) == -EPROTO); /* 0x57 0x57 is bad magic */

    /* Two frames in one buffer parsed back-to-back. */
    proto_parser_init(&parser);
    memcpy(bytes, ping, 14);
    memcpy(bytes + 14, valid_kbd, 14);
    proto_parser_feed(&parser, bytes, 28);
    CHECK(proto_parser_next(&parser, &frame) == 1 && frame.type == PROTO_MSG_PING);
    CHECK(proto_parser_next(&parser, &frame) == 1 &&
          frame.type == PROTO_MSG_KBD_REPORT);
    CHECK(proto_parser_next(&parser, &frame) == 0);
    CHECK(parser.len == 0);
}

static void test_chacha20_rfc8439(void)
{
    /* RFC 8439 section 2.3.2: ChaCha20 block function test vector. */
    uint8_t key[32];
    /* RFC 8439 section 2.3.2 nonce: 00:00:00:09:00:00:00:4a:00:00:00:00 */
    uint8_t nonce[12] = {0x00, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00, 0x4a, 0x00, 0x00, 0x00, 0x00};
    uint8_t out[64];

    for (size_t i = 0; i < sizeof(key); i++) {
        key[i] = (uint8_t)i;
    }
    chacha20_block(key, nonce, 1, out);
    check_digest("RFC8439 2.3.2 ChaCha20 block",
                 out, sizeof(out),
                 "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4e"
                 "d2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e");
}

static void test_poly1305_rfc8439(void)
{
    /* RFC 8439 section 2.5.2: Poly1305 test vector (2 full blocks + 2-byte tail). */
    uint8_t key[32];
    uint8_t mac[POLY1305_TAG_SIZE];
    static const uint8_t key_bytes[32] = {
        0x85, 0xd6, 0xbe, 0x78, 0x57, 0x55, 0x6d, 0x33, 0x7f, 0x44, 0x52, 0xfe, 0x42, 0xd5, 0x06, 0xa8,
        0x01, 0x03, 0x80, 0x8a, 0xfb, 0x0d, 0xb2, 0xfd, 0x4a, 0xbf, 0xf6, 0xaf, 0x41, 0x49, 0xf5, 0x1b,
    };
    static const char msg[] = "Cryptographic Forum Research Group";

    memcpy(key, key_bytes, sizeof(key));
    poly1305_mac(key, (const uint8_t *)msg, strlen(msg), mac);
    check_digest("RFC8439 2.5.2 Poly1305", mac, sizeof(mac),
                 "a8061dc1305136c6c22b8baf0c0127a9");

    /* Empty message: tag = s (pad) since the accumulator stays zero. */
    poly1305_mac(key, (const uint8_t *)"", 0, mac);
    check_digest("Poly1305 empty message", mac, sizeof(mac),
                 "0103808afb0db2fd4abff6af4149f51b");
}

static void test_aead_chacha20_poly1305_rfc8439(void)
{
    /* RFC 8439 section 2.8.2: AEAD_CHACHA20_POLY1305 test vector. */
    static const char plaintext[] =
        "Ladies and Gentlemen of the class of '99: If I could offer you only one tip "
        "for the future, sunscreen would be it.";
    static const uint8_t aad[12] = {0x50, 0x51, 0x52, 0x53, 0xc0, 0xc1, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7};
    uint8_t key[32];
    uint8_t nonce[12] = {0x07, 0x00, 0x00, 0x00, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47};
    uint8_t ciphertext[256];
    uint8_t decrypted[256];
    uint8_t tag[POLY1305_TAG_SIZE];
    size_t pt_len = strlen(plaintext);

    for (size_t i = 0; i < sizeof(key); i++) {
        key[i] = (uint8_t)(0x80 + i);
    }
    chacha20_poly1305_encrypt(key, nonce, aad, sizeof(aad),
                              (const uint8_t *)plaintext, pt_len, ciphertext, tag);
    check_digest("RFC8439 2.8.2 ciphertext", ciphertext, pt_len,
                 "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
                 "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
                 "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
                 "3ff4def08e4b7a9de576d26586cec64b6116");
    check_digest("RFC8439 2.8.2 tag", tag, sizeof(tag),
                 "1ae10b594f09e26a7e902ecbd0600691");

    CHECK(chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ciphertext, pt_len,
                                    decrypted, tag) == 0);
    CHECK(memcmp(decrypted, plaintext, pt_len) == 0);

    /* Tampering with the tag, the ciphertext or the AAD must fail closed and
     * must not write into the plaintext buffer. */
    {
        uint8_t bad_tag[POLY1305_TAG_SIZE];

        memcpy(bad_tag, tag, sizeof(bad_tag));
        bad_tag[0] ^= 0x01;
        memset(decrypted, 0xAA, sizeof(decrypted));
        CHECK(chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), ciphertext, pt_len,
                                        decrypted, bad_tag) == -1);
        CHECK(decrypted[0] == 0xAA && decrypted[pt_len - 1] == 0xAA);
    }
    {
        uint8_t bad_ct[256];

        memcpy(bad_ct, ciphertext, pt_len);
        bad_ct[pt_len / 2] ^= 0x80;
        CHECK(chacha20_poly1305_decrypt(key, nonce, aad, sizeof(aad), bad_ct, pt_len,
                                        decrypted, tag) == -1);
    }
    {
        uint8_t bad_aad[12];

        memcpy(bad_aad, aad, sizeof(bad_aad));
        bad_aad[0] ^= 0x01;
        CHECK(chacha20_poly1305_decrypt(key, nonce, bad_aad, sizeof(aad), ciphertext, pt_len,
                                        decrypted, tag) == -1);
    }
    {
        uint8_t bad_key[32];

        memcpy(bad_key, key, sizeof(bad_key));
        bad_key[31] ^= 0x01;
        CHECK(chacha20_poly1305_decrypt(bad_key, nonce, aad, sizeof(aad), ciphertext, pt_len,
                                        decrypted, tag) == -1);
    }

    /* Small record-sized payloads (inner v1 frame sizes 7..38 bytes), empty AAD,
     * in-place encryption and the case where AAD/ciphertext lengths are
     * multiples of 16 (padding edge cases). */
    for (size_t len = 0; len <= 48; len++) {
        uint8_t pt[48];
        uint8_t ct[48];
        uint8_t pt2[48];
        uint8_t aad_small[32];
        uint8_t t[POLY1305_TAG_SIZE];
        size_t aad_len = len % 33;

        for (size_t i = 0; i < len; i++) {
            pt[i] = (uint8_t)(i * 7 + 3);
        }
        for (size_t i = 0; i < aad_len; i++) {
            aad_small[i] = (uint8_t)(i * 11 + 1);
        }
        chacha20_poly1305_encrypt(key, nonce, aad_small, aad_len, pt, len, ct, t);
        CHECK(chacha20_poly1305_decrypt(key, nonce, aad_small, aad_len, ct, len, pt2, t) == 0);
        CHECK(memcmp(pt, pt2, len) == 0);
        if (len > 0) {
            ct[0] ^= 0x01;
            CHECK(chacha20_poly1305_decrypt(key, nonce, aad_small, aad_len, ct, len, pt2, t) == -1);
            ct[0] ^= 0x01;
        }
        if (aad_len > 0) {
            aad_small[aad_len - 1] ^= 0x01;
            CHECK(chacha20_poly1305_decrypt(key, nonce, aad_small, aad_len, ct, len, pt2, t) == -1);
            aad_small[aad_len - 1] ^= 0x01;
        }
        /* Same-buffer encryption (plaintext == ciphertext) must work. */
        memcpy(pt2, pt, len);
        {
            uint8_t pt3[48];

            chacha20_poly1305_encrypt(key, nonce, aad_small, aad_len, pt2, len, pt2, t);
            CHECK(memcmp(pt2, ct, len) == 0);
            CHECK(chacha20_poly1305_decrypt(key, nonce, aad_small, aad_len, pt2, len, pt3, t) == 0);
            CHECK(memcmp(pt3, pt, len) == 0);
        }
    }
}

static void test_session_key_derivation(void)
{
    uint8_t psk[32];
    uint8_t nonce[32];
    uint8_t c2s[32], s2c[32], c2s2[32], s2c2[32];
    uint8_t other[32];

    for (size_t i = 0; i < 32; i++) {
        psk[i] = (uint8_t)(0xA0 + i);
        nonce[i] = (uint8_t)(0x10 + i);
    }
    crypto_derive_session_keys(psk, nonce, c2s, s2c);
    crypto_derive_session_keys(psk, nonce, c2s2, s2c2);
    CHECK(memcmp(c2s, c2s2, 32) == 0 && memcmp(s2c, s2c2, 32) == 0);
    CHECK(memcmp(c2s, s2c, 32) != 0);
    CHECK(memcmp(c2s, psk, 32) != 0 && memcmp(s2c, psk, 32) != 0);
    CHECK(memcmp(c2s, nonce, 32) != 0);

    /* Cross-implementation vector (must match the Rust sender and the Python
     * crypto probe): PSK = 00..1f, nonce = 00..1f. */
    for (size_t i = 0; i < 32; i++) {
        psk[i] = (uint8_t)i;
        nonce[i] = (uint8_t)i;
    }
    crypto_derive_session_keys(psk, nonce, c2s, s2c);
    check_digest("session key c2s vector", c2s, 32,
                 "58c0c25e54dc89006c42af719f42a1c75322cd6c2483caaf541f55a8d0ba9096");
    check_digest("session key s2c vector", s2c, 32,
                 "ef83ef30baf39c4ff91eb1f5552ad34e3a9b3e549aca910ba9cf48258f09522c");
    CHECK(memcmp(c2s, s2c, 32) != 0);

    /* Restore the earlier inputs, then continue with the negative cases. */
    for (size_t i = 0; i < 32; i++) {
        psk[i] = (uint8_t)(0xA0 + i);
        nonce[i] = (uint8_t)(0x10 + i);
    }
    crypto_derive_session_keys(psk, nonce, c2s, s2c);

    /* A different challenge nonce (next connection) yields unrelated keys. */
    nonce[0] ^= 0x01;
    crypto_derive_session_keys(psk, nonce, other, s2c2);
    CHECK(memcmp(c2s, other, 32) != 0);
    /* A different PSK yields unrelated keys. */
    crypto_derive_session_keys(psk, nonce, c2s2, s2c2);
    psk[0] ^= 0x01;
    crypto_derive_session_keys(psk, nonce, other, s2c2);
    CHECK(memcmp(c2s2, other, 32) != 0);
}

static void test_random(void)
{
    uint8_t a[32];
    uint8_t b[32];
    bool any = false;

    CHECK(rand_bytes(a, sizeof(a)) == 0);
    CHECK(rand_bytes(b, sizeof(b)) == 0);
    CHECK(memcmp(a, b, sizeof(a)) != 0);
    for (size_t i = 0; i < sizeof(a); i++) {
        if (a[i] != 0) {
            any = true;
        }
    }
    CHECK(any);
    CHECK(rand_bytes(a, 0) == 0);
    CHECK(rand_bytes(NULL, 1) == -EINVAL);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);

    printf("[proto_tests] sha256 / hmac-sha256 (RFC 4231) ...\n");
    test_sha256();
    test_hmac_sha256();
    test_compare_and_hex();

    printf("[proto_tests] wire protocol v1 framing / parser ...\n");
    test_protocol_build();
    test_parser_streaming();
    test_parser_malformed();

    printf("[proto_tests] ChaCha20-Poly1305 AEAD (RFC 8439) + session key derivation ...\n");
    test_chacha20_rfc8439();
    test_poly1305_rfc8439();
    test_aead_chacha20_poly1305_rfc8439();
    test_session_key_derivation();

    printf("[proto_tests] CSPRNG ...\n");
    test_random();

    printf("[proto_tests] /dev/uhid selfcheck ...\n");
    {
        char sc_msg[384];

        sc_msg[0] = '\0';
        int sc_code = uhid_selfcheck(sc_msg, sizeof(sc_msg));

        printf("[proto_tests] selfcheck code=%d: %s\n", sc_code, sc_msg);
    }

    if (g_failures == 0) {
        printf("[proto_tests] PASS: %d checks\n", g_checks);
        return 0;
    }
    fprintf(stderr, "[proto_tests] FAIL: %d of %d checks failed\n", g_failures, g_checks);
    return 1;
}
