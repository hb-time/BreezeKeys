#include "wh_client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#ifdef ESP_PLATFORM
#include <sys/poll.h>
#else
#include <poll.h>
#endif
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "wh_crypto.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define WH_HANDSHAKE_TIMEOUT_MS 3000
/* Steady-state frames are tiny and the socket is non-blocking; a buffer that
 * stays full for this long means the host stopped draining (half-open socket,
 * stalled receiver). Fail fast instead of freezing the 1 ms input loop for
 * the whole handshake timeout on every report. */
#define WH_FRAME_SEND_TIMEOUT_MS 200

static void set_err(char *err, size_t errlen, const char *msg)
{
    if (err != NULL && errlen > 0) {
        snprintf(err, errlen, "%s", msg);
    }
}

static void set_errno_err(char *err, size_t errlen, const char *what)
{
    if (err != NULL && errlen > 0) {
        snprintf(err, errlen, "%s: %s", what, strerror(errno));
    }
}

static uint16_t load_u16_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint64_t load_u64_le(const uint8_t *p)
{
    uint64_t v = 0;

    for (int i = 7; i >= 0; i--) {
        v = (v << 8) | (uint64_t)p[i];
    }
    return v;
}

static void store_u64_le(uint8_t *p, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v & 0xFFu);
        v >>= 8;
    }
}

void wh_session_init(wh_session *s)
{
    if (s == NULL) {
        return;
    }
    memset(s, 0, sizeof(*s));
    s->fd = -1;
    wh_parser_init(&s->parser);
}

void wh_session_close(wh_session *s)
{
    if (s == NULL) {
        return;
    }
    if (s->fd >= 0) {
        close(s->fd);
    }
    /* Wipe keys and buffers, keep nothing secret around. */
    wh_secure_zero(s, sizeof(*s));
    s->fd = -1;
    wh_parser_init(&s->parser);
}

static int send_all(wh_session *s, const uint8_t *data, size_t len,
                    int64_t deadline_ms, char *err, size_t errlen)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = send(s->fd, data + off, len - off, MSG_NOSIGNAL);

        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd;
            int remain = (int)(deadline_ms - (int64_t)wh_port_now_ms());
            int pr;

            if (remain <= 0) {
                set_err(err, errlen, "send timeout");
                return -1;
            }
            pfd.fd = s->fd;
            pfd.events = POLLOUT;
            pfd.revents = 0;
            pr = poll(&pfd, 1, remain);
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                set_errno_err(err, errlen, "poll(POLLOUT)");
                return -1;
            }
            if (pr == 0) {
                set_err(err, errlen, "send timeout");
                return -1;
            }
            continue;
        }
        set_errno_err(err, errlen, "send()");
        return -1;
    }
    return 0;
}

static int read_plain_frame(wh_session *s, int timeout_ms, wh_frame *out,
                            char *err, size_t errlen)
{
    int64_t deadline = (int64_t)wh_port_now_ms() + timeout_ms;

    for (;;) {
        int rc = wh_parser_next(&s->parser, out);
        int64_t remain;
        struct pollfd pfd;
        int pr;
        uint8_t tmp[64];
        size_t space;
        size_t want;
        ssize_t n;

        if (rc == 1) {
            return 0;
        }
        if (rc < 0) {
            set_err(err, errlen, "framing violation from server");
            return -1;
        }
        remain = deadline - (int64_t)wh_port_now_ms();
        if (remain <= 0) {
            set_err(err, errlen, "timeout waiting for handshake frame");
            return -1;
        }
        pfd.fd = s->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, (int)remain);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            set_errno_err(err, errlen, "poll(POLLIN)");
            return -1;
        }
        if (pr == 0) {
            set_err(err, errlen, "timeout waiting for handshake frame");
            return -1;
        }
        space = sizeof(s->parser.buf) - s->parser.len;
        if (space == 0) {
            set_err(err, errlen, "frame parser buffer full");
            return -1;
        }
        want = space < sizeof(tmp) ? space : sizeof(tmp);
        n = recv(s->fd, tmp, want, 0);
        if (n > 0) {
            (void)wh_parser_feed(&s->parser, tmp, (size_t)n);
        } else if (n == 0) {
            /* After AUTH_OK the host can still abort before finishing the
             * optional encryption negotiation, e.g. when its input backend
             * (/dev/uinput) is not usable. Say so instead of implying the
             * handshake bytes were wrong. */
            if (s->auth_ok) {
                set_err(err, errlen,
                        "connection closed by host after authentication "
                        "(check the host log: input backend unavailable?)");
            } else {
                set_err(err, errlen,
                        "connection closed by host during handshake");
            }
            return -1;
        } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            set_errno_err(err, errlen, "recv()");
            return -1;
        }
        if (pfd.revents & (POLLERR | POLLNVAL)) {
            set_err(err, errlen, "socket error during handshake");
            return -1;
        }
    }
}

static int send_plain(wh_session *s, uint8_t type, const uint8_t *payload,
                      size_t payload_len, char *err, size_t errlen)
{
    uint8_t frame[WH_MAX_FRAME];
    size_t n = wh_build_frame(type, payload, payload_len, frame, sizeof(frame));

    if (n == 0) {
        set_err(err, errlen, "invalid frame payload");
        return -1;
    }
    return send_all(s, frame, n, (int64_t)wh_port_now_ms() + WH_HANDSHAKE_TIMEOUT_MS,
                    err, errlen);
}

int wh_session_connect(wh_session *s, const char *ip, uint16_t port,
                       const uint8_t psk[32], bool encrypt,
                       char *err, size_t errlen)
{
    struct sockaddr_in addr;
    struct pollfd pfd;
    wh_frame f;
    uint8_t nonce[WH_NONCE_SIZE];
    uint8_t mac[WH_HMAC_SIZE];
    int so_error = 0;
    socklen_t so_len = sizeof(so_error);
    int one = 1;
    int rc;

    if (err != NULL && errlen > 0) {
        err[0] = '\0';
    }
    if (s == NULL || ip == NULL || psk == NULL || port == 0) {
        set_err(err, errlen, "invalid arguments");
        return -1;
    }
    wh_session_init(s);

    s->fd = socket(AF_INET, SOCK_STREAM, 0);
    if (s->fd < 0) {
        set_errno_err(err, errlen, "socket()");
        return -1;
    }
    {
        int flags = fcntl(s->fd, F_GETFL, 0);
        if (flags >= 0) {
            (void)fcntl(s->fd, F_SETFL, flags | O_NONBLOCK);
        }
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &addr.sin_addr) != 1) {
        set_err(err, errlen, "invalid IPv4 address");
        goto fail;
    }
    rc = connect(s->fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc != 0) {
        if (errno != EINPROGRESS && errno != EWOULDBLOCK) {
            set_errno_err(err, errlen, "connect()");
            goto fail;
        }
        pfd.fd = s->fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, WH_HANDSHAKE_TIMEOUT_MS);
        if (rc <= 0) {
            set_err(err, errlen, rc == 0 ? "connect timeout" : "poll(connect) failed");
            goto fail;
        }
        if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &so_error, &so_len) != 0 ||
            so_error != 0) {
            if (so_error != 0) {
                errno = so_error;
            }
            set_errno_err(err, errlen, "connect()");
            goto fail;
        }
    }
    (void)setsockopt(s->fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

    /* 1) AUTH_CHALLENGE(32B nonce) -> HMAC-SHA256(PSK, nonce) -> AUTH_RESULT */
    if (read_plain_frame(s, WH_HANDSHAKE_TIMEOUT_MS, &f, err, errlen) != 0) {
        goto fail;
    }
    if (f.type != WH_MSG_AUTH_CHALLENGE || f.length != WH_NONCE_SIZE) {
        snprintf(err, errlen, "expected AUTH_CHALLENGE, got type 0x%02X len %u",
                 f.type, (unsigned)f.length);
        goto fail;
    }
    memcpy(nonce, f.payload, sizeof(nonce));
    wh_hmac(psk, WH_PSK_SIZE, nonce, sizeof(nonce), mac);
    if (send_plain(s, WH_MSG_AUTH_RESPONSE, mac, sizeof(mac), err, errlen) != 0) {
        wh_secure_zero(mac, sizeof(mac));
        wh_secure_zero(nonce, sizeof(nonce));
        goto fail;
    }
    wh_secure_zero(mac, sizeof(mac));

    if (read_plain_frame(s, WH_HANDSHAKE_TIMEOUT_MS, &f, err, errlen) != 0) {
        wh_secure_zero(nonce, sizeof(nonce));
        goto fail;
    }
    if (f.type != WH_MSG_AUTH_RESULT || f.length != 1) {
        wh_secure_zero(nonce, sizeof(nonce));
        snprintf(err, errlen, "expected AUTH_RESULT, got type 0x%02X len %u",
                 f.type, (unsigned)f.length);
        goto fail;
    }
    if (f.payload[0] != WH_AUTH_OK) {
        wh_secure_zero(nonce, sizeof(nonce));
        set_err(err, errlen, "authentication failed (AUTH_RESULT=0x01); check the PSK");
        goto fail;
    }
    s->auth_ok = true;

    /* 2) Optional encrypted transport: CRYPTO_REQUEST(1) -> CRYPTO_ACCEPT(1).
     * Keys are derived from PSK + this connection's AUTH_CHALLENGE nonce. */
    if (encrypt) {
        uint8_t req[1] = {WH_CRYPTO_MODE_CHACHA20_POLY1305};

        wh_derive_session_keys(psk, nonce, s->tx_key, s->rx_key);
        wh_secure_zero(nonce, sizeof(nonce));
        if (send_plain(s, WH_MSG_CRYPTO_REQUEST, req, sizeof(req), err, errlen) != 0) {
            goto fail;
        }
        if (read_plain_frame(s, WH_HANDSHAKE_TIMEOUT_MS, &f, err, errlen) != 0) {
            goto fail;
        }
        if (f.type != WH_MSG_CRYPTO_ACCEPT || f.length != 1 ||
            f.payload[0] != WH_CRYPTO_MODE_CHACHA20_POLY1305) {
            set_err(err, errlen,
                    "encryption negotiation failed (server may be an older build)");
            goto fail;
        }
        /* From here on every frame in both directions is an encrypted record. */
        s->encrypted = true;
        s->tx_seq = 0;
        s->rx_seq = 0;
        s->raw_len = 0;
        wh_parser_init(&s->parser);
    } else {
        wh_secure_zero(nonce, sizeof(nonce));
    }
    return 0;

fail:
    wh_session_close(s);
    return -1;
}

static int send_record(wh_session *s, const uint8_t *frame, size_t frame_len,
                       int timeout_ms, char *err, size_t errlen)
{
    uint8_t record[WH_ENC_MAX_RECORD];
    uint8_t nonce[12];
    uint16_t length = (uint16_t)(8u + frame_len + WH_ENC_TAG_LEN);
    size_t total;

    if (frame_len < WH_HEADER_SIZE || frame_len > WH_MAX_FRAME ||
        frame_len > WH_MAX_FRAME) {
        set_err(err, errlen, "inner frame too large for a record");
        return -1;
    }
    total = 6u + (size_t)length;
    if (total > sizeof(record)) {
        set_err(err, errlen, "record does not fit");
        return -1;
    }
    record[0] = WH_MAGIC_0;
    record[1] = WH_MAGIC_1;
    record[2] = WH_VERSION_ENCRYPTED;
    record[3] = WH_MSG_ENCRYPTED;
    record[4] = (uint8_t)(length & 0xFFu);
    record[5] = (uint8_t)((length >> 8) & 0xFFu);
    store_u64_le(record + 6, s->tx_seq);
    memset(nonce, 0, 4);
    memcpy(nonce + 4, record + 6, 8);
    wh_aead_encrypt(s->tx_key, nonce, record, WH_ENC_HEADER_LEN, frame, frame_len,
                    record + WH_ENC_HEADER_LEN, record + total - WH_ENC_TAG_LEN);
    wh_secure_zero(nonce, sizeof(nonce));
    if (send_all(s, record, total, (int64_t)wh_port_now_ms() + timeout_ms,
                 err, errlen) != 0) {
        return -1;
    }
    s->tx_seq++;
    return 0;
}

int wh_session_send_frame(wh_session *s, uint8_t type, const uint8_t *payload,
                          size_t payload_len, char *err, size_t errlen)
{
    uint8_t frame[WH_MAX_FRAME];
    size_t n;

    if (s == NULL || s->fd < 0 || !s->auth_ok) {
        set_err(err, errlen, "session is not active");
        return -1;
    }
    n = wh_build_frame(type, payload, payload_len, frame, sizeof(frame));
    if (n == 0) {
        set_err(err, errlen, "invalid frame payload");
        return -1;
    }
    if (s->encrypted) {
        if (send_record(s, frame, n, WH_FRAME_SEND_TIMEOUT_MS, err, errlen) != 0) {
            return -1;
        }
    } else {
        if (send_all(s, frame, n, (int64_t)wh_port_now_ms() + WH_FRAME_SEND_TIMEOUT_MS,
                     err, errlen) != 0) {
            return -1;
        }
    }
    s->frames_tx++;
    return 0;
}

int wh_session_send_config(wh_session *s, uint8_t cfg, char *err, size_t errlen)
{
    if ((cfg & ~WH_CONFIG_MASK) != 0) {
        set_err(err, errlen, "invalid DEV_CONFIG bits");
        return -1;
    }
    return wh_session_send_frame(s, WH_MSG_DEV_CONFIG, &cfg, 1, err, errlen);
}

int wh_session_send_kbd(wh_session *s, const uint8_t report[8], char *err, size_t errlen)
{
    if (report == NULL) {
        set_err(err, errlen, "invalid keyboard report");
        return -1;
    }
    return wh_session_send_frame(s, WH_MSG_KBD_REPORT, report, 8, err, errlen);
}

int wh_session_send_mouse(wh_session *s, const uint8_t report[7], char *err, size_t errlen)
{
    if (report == NULL) {
        set_err(err, errlen, "invalid mouse report");
        return -1;
    }
    return wh_session_send_frame(s, WH_MSG_MOUSE_REPORT, report, 7, err, errlen);
}

int wh_session_send_ping(wh_session *s, uint64_t timestamp, char *err, size_t errlen)
{
    uint8_t ts[8];

    store_u64_le(ts, timestamp);
    return wh_session_send_frame(s, WH_MSG_PING, ts, sizeof(ts), err, errlen);
}

/* Handles one decoded server->client frame. Returns 0 on success. */
static int handle_server_frame(wh_session *s, const wh_frame *f,
                               char *err, size_t errlen)
{
    if (f->type == WH_MSG_KBD_LED && f->length == 1) {
        s->last_led = (uint8_t)(f->payload[0] & 0x1Fu);
        s->has_led_event = true;
        return 0;
    }
    if (f->type == WH_MSG_PONG && f->length == 8) {
        uint64_t ts = load_u64_le(f->payload);
        uint64_t now = wh_port_now_ms();

        s->last_pong_ts = ts;
        s->last_pong_rtt_ms = now >= ts ? (uint32_t)(now - ts) : 0;
        s->has_pong_event = true;
        return 0;
    }
    snprintf(err, errlen, "protocol violation: unexpected server frame type 0x%02X",
             f->type);
    return -1;
}

static int process_plain_available(wh_session *s, int *events,
                                   char *err, size_t errlen)
{
    wh_frame f;

    for (;;) {
        int rc = wh_parser_next(&s->parser, &f);

        if (rc == 0) {
            return 0;
        }
        if (rc < 0) {
            set_err(err, errlen, "protocol violation: invalid plaintext frame");
            return -1;
        }
        s->frames_rx++;
        if (handle_server_frame(s, &f, err, errlen) != 0) {
            return -1;
        }
        *events += 1;
    }
}

/* Parses as many complete encrypted records as are buffered. */
static int process_encrypted_available(wh_session *s, int *events,
                                       char *err, size_t errlen)
{
    for (;;) {
        uint16_t length;
        size_t total;
        uint64_t seq;
        uint8_t nonce[12];
        uint8_t inner[WH_MAX_FRAME];
        uint8_t tag[WH_ENC_TAG_LEN];
        size_t ct_len;
        wh_parser tp;
        wh_frame f;
        int rc;

        if (s->raw_len < WH_ENC_HEADER_LEN) {
            return 0;
        }
        if (s->raw[0] != WH_MAGIC_0 || s->raw[1] != WH_MAGIC_1 ||
            s->raw[2] != WH_VERSION_ENCRYPTED || s->raw[3] != WH_MSG_ENCRYPTED) {
            set_err(err, errlen, "protocol violation: malformed encrypted record header");
            return -1;
        }
        length = load_u16_le(s->raw + 4);
        if (length < 8u + WH_HEADER_SIZE + WH_ENC_TAG_LEN ||
            length > 8u + WH_MAX_FRAME + WH_ENC_TAG_LEN) {
            set_err(err, errlen, "protocol violation: invalid encrypted record length");
            return -1;
        }
        total = 6u + (size_t)length;
        if (s->raw_len < total) {
            return 0;
        }
        seq = load_u64_le(s->raw + 6);
        if (seq != s->rx_seq) {
            snprintf(err, errlen,
                     "encrypted record sequence mismatch (expected %llu, got %llu)",
                     (unsigned long long)s->rx_seq, (unsigned long long)seq);
            return -1;
        }
        memset(nonce, 0, 4);
        memcpy(nonce + 4, s->raw + 6, 8);
        ct_len = total - WH_ENC_HEADER_LEN - WH_ENC_TAG_LEN;
        memcpy(tag, s->raw + total - WH_ENC_TAG_LEN, sizeof(tag));
        if (wh_aead_decrypt(s->rx_key, nonce, s->raw, WH_ENC_HEADER_LEN,
                            s->raw + WH_ENC_HEADER_LEN, ct_len, inner, tag) != 0) {
            wh_secure_zero(nonce, sizeof(nonce));
            set_err(err, errlen, "protocol violation: encrypted record authentication failed");
            return -1;
        }
        wh_secure_zero(nonce, sizeof(nonce));
        wh_parser_init(&tp);
        (void)wh_parser_feed(&tp, inner, ct_len);
        rc = wh_parser_next(&tp, &f);
        if (rc != 1 || tp.len != 0) {
            set_err(err, errlen,
                    "protocol violation: record does not contain exactly one v1 frame");
            return -1;
        }
        if (s->raw_len > total) {
            memmove(s->raw, s->raw + total, s->raw_len - total);
        }
        s->raw_len -= total;
        s->rx_seq++;
        s->frames_rx++;
        if (handle_server_frame(s, &f, err, errlen) != 0) {
            return -1;
        }
        *events += 1;
    }
}

int wh_session_poll(wh_session *s, int timeout_ms, char *err, size_t errlen)
{
    int64_t deadline;
    int events = 0;
    int rc;

    if (s == NULL || s->fd < 0 || !s->auth_ok) {
        set_err(err, errlen, "session is not active");
        return -1;
    }
    s->has_pong_event = false;
    s->has_led_event = false;

    rc = s->encrypted ? process_encrypted_available(s, &events, err, errlen)
                      : process_plain_available(s, &events, err, errlen);
    if (rc != 0) {
        return -1;
    }
    if (events > 0) {
        return 1;
    }

    deadline = (int64_t)wh_port_now_ms() + (timeout_ms > 0 ? timeout_ms : 0);
    for (;;) {
        struct pollfd pfd;
        int64_t remain = deadline - (int64_t)wh_port_now_ms();
        uint8_t tmp[64];
        size_t space;
        size_t want;
        ssize_t n;

        if (remain < 0) {
            remain = 0;
        }
        pfd.fd = s->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, (int)remain);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            set_errno_err(err, errlen, "poll(POLLIN)");
            return -1;
        }
        if (pr == 0) {
            return 0;
        }
        if (s->encrypted) {
            space = sizeof(s->raw) - s->raw_len;
        } else {
            space = sizeof(s->parser.buf) - s->parser.len;
        }
        if (space == 0) {
            set_err(err, errlen, "protocol violation: inbound buffer overflow");
            return -1;
        }
        want = space < sizeof(tmp) ? space : sizeof(tmp);
        n = recv(s->fd, tmp, want, 0);
        if (n > 0) {
            if (s->encrypted) {
                memcpy(s->raw + s->raw_len, tmp, (size_t)n);
                s->raw_len += (size_t)n;
                rc = process_encrypted_available(s, &events, err, errlen);
            } else {
                (void)wh_parser_feed(&s->parser, tmp, (size_t)n);
                rc = process_plain_available(s, &events, err, errlen);
            }
            if (rc != 0) {
                return -1;
            }
            if (events > 0) {
                return 1;
            }
            /* Partial frame/record: keep waiting until the deadline. */
            continue;
        }
        if (n == 0) {
            set_err(err, errlen, "connection closed by host");
            return -1;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            continue;
        }
        set_errno_err(err, errlen, "recv()");
        return -1;
    }
}
