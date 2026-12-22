#define _GNU_SOURCE

#include "uhidbridge/server.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>

#include "uhidbridge/crypto.h"
#include "uhidbridge/log.h"
#include "uhidbridge/net.h"
#include "uhidbridge/protocol.h"
#include "uhidbridge/rand.h"
#include "uhidbridge/uhid_device.h"

#ifndef BUS_VIRTUAL
#define BUS_VIRTUAL 0x06
#endif

#define SERVER_MAX_CONNS 8
#define SERVER_OUTBUF_CAP 4096
#define SERVER_READ_CHUNK 512
#define AUTH_TIMEOUT_MS 3000
#define HEARTBEAT_TIMEOUT_MS 5000
#define CLOSING_FLUSH_TIMEOUT_MS 300
#define RELEASE_SETTLE_MS 15
#define POLL_SLICE_MAX_MS 100

typedef enum {
    CONN_FREE = 0,
    CONN_AUTH_WAIT,
    CONN_ACTIVE,
    CONN_CLOSING,
} conn_state;

typedef struct {
    int fd;
    conn_state state;
    int64_t deadline_ms;
    char peer[64];
    proto_parser parser;
    uint8_t outbuf[SERVER_OUTBUF_CAP];
    size_t out_len; /* pending bytes always start at outbuf[0] */
    uint8_t nonce[PROTO_NONCE_SIZE];

    /* Optional encrypted record layer (Phase 6). Keys are derived from the
     * PSK and the AUTH_CHALLENGE nonce when authentication succeeds. */
    bool crypto_ready;
    bool crypto_active;
    uint8_t rx_key[32]; /* client -> server */
    uint8_t tx_key[32]; /* server -> client */
    uint64_t tx_seq;
    uint64_t rx_seq;
    uint8_t crypt_buf[PROTO_ENCRYPTED_MAX_RECORD * 2];
    size_t crypt_len;
} connection;

struct uhid_server {
    uhid_server_config cfg;
    int listen_fd;
    int disc_fd; /* UDP LAN discovery responder (Phase 7), -1 when unavailable */
    int wake_r;
    int wake_w;
    uint16_t port;
    char disc_reply[160];
    size_t disc_reply_len;
    pthread_t thread;
    bool thread_started;

    _Atomic bool stop_requested;
    _Atomic int state;
    _Atomic int pending_led; /* -1 = none, else 0..31 (written by kbd reader) */

    pthread_mutex_t status_lock;
    uhid_server_status st;

    /* Everything below is owned by the event-loop thread. */
    connection conns[SERVER_MAX_CONNS];
    int active; /* index into conns or -1 */
    uhid_device *kbd;
    uhid_device *mouse;
    uint32_t config_mask;
};

static int64_t now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void sleep_ms(int ms)
{
    struct timespec req;
    struct timespec rem;

    if (ms <= 0) {
        return;
    }
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) != 0 && errno == EINTR) {
        req = rem;
    }
}

static void status_inc(uhid_server *srv, uint64_t *field)
{
    pthread_mutex_lock(&srv->status_lock);
    (*field)++;
    pthread_mutex_unlock(&srv->status_lock);
}

/* ------------------------------------------------------------------------- */
/* Connection buffer helpers                                                 */
/* ------------------------------------------------------------------------- */

/* Flushes pending output. Keeps any unsent bytes compacted at outbuf[0].
 * Returns 0 when everything was sent or the socket would block, -1 on a
 * fatal send error. */
static int conn_flush(connection *c)
{
    size_t sent = 0;

    while (sent < c->out_len) {
        ssize_t n = send(c->fd, c->outbuf + sent, c->out_len - sent,
                         MSG_NOSIGNAL);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            return -1;
        }
    }
    if (sent > 0) {
        if (sent < c->out_len) {
            memmove(c->outbuf, c->outbuf + sent, c->out_len - sent);
        }
        c->out_len -= sent;
    }
    return 0;
}

/* Wraps one v1 frame into an encrypted record and queues it.
 * Record: Magic(2) Version(0x81) Type(0x7F) Length(2) Seq(8) Ciphertext Tag(16),
 * with the 14 header bytes as AAD and nonce = 0x00000000 || Seq. */
static int conn_queue_encrypted(connection *c, uint8_t type,
                                const uint8_t *payload, size_t len)
{
    uint8_t inner[PROTO_MAX_FRAME];
    uint8_t record[PROTO_ENCRYPTED_MAX_RECORD];
    uint8_t nonce[CHACHA20_NONCE_SIZE] = {0};
    size_t inner_len;
    size_t ct_len;
    size_t rec_len;
    uint16_t body;

    inner_len = proto_build_frame(type, payload, len, inner, sizeof(inner));
    if (inner_len == 0) {
        return -1;
    }
    /* body = Seq(8) + ciphertext(inner_len) + Tag(16) */
    body = (uint16_t)(8 + inner_len + PROTO_ENCRYPTED_TAG_LEN);
    ct_len = inner_len + PROTO_ENCRYPTED_TAG_LEN;
    rec_len = PROTO_ENCRYPTED_HEADER_LEN + ct_len;
    if (rec_len > sizeof(record)) {
        return -1;
    }

    record[0] = PROTO_MAGIC_0;
    record[1] = PROTO_MAGIC_1;
    record[2] = (uint8_t)PROTO_VERSION_ENCRYPTED;
    record[3] = (uint8_t)PROTO_MSG_ENCRYPTED;
    record[4] = (uint8_t)(body & 0xFFu);
    record[5] = (uint8_t)((body >> 8) & 0xFFu);
    for (size_t i = 0; i < 8; i++) {
        record[6 + i] = (uint8_t)((c->tx_seq >> (8 * i)) & 0xFFu);
        nonce[4 + i] = record[6 + i];
    }
    /* ciphertext || tag are written at record + 14 */
    chacha20_poly1305_encrypt(c->tx_key, nonce, record, PROTO_ENCRYPTED_HEADER_LEN,
                              inner, inner_len, record + PROTO_ENCRYPTED_HEADER_LEN,
                              record + PROTO_ENCRYPTED_HEADER_LEN + inner_len);
    c->tx_seq++;
    crypto_secure_zero(inner, sizeof(inner));

    if (c->out_len + rec_len > sizeof(c->outbuf)) {
        return -1; /* peer is not draining its socket */
    }
    memcpy(c->outbuf + c->out_len, record, rec_len);
    c->out_len += rec_len;
    crypto_secure_zero(record, sizeof(record));
    return conn_flush(c);
}

/* Queues one frame and tries to send it immediately (low latency PONG etc.).
 * Plaintext until CRYPTO_ACCEPT has been sent; encrypted records afterwards.
 * Returns 0 on success (possibly with bytes still pending), -1 on error. */
static int conn_send_frame(uhid_server *srv, int idx, uint8_t type,
                           const uint8_t *payload, size_t len)
{
    connection *c = &srv->conns[idx];
    uint8_t frame[PROTO_MAX_FRAME];
    size_t flen;

    if (c->state == CONN_FREE || c->fd < 0) {
        return -1;
    }
    if (c->crypto_active) {
        return conn_queue_encrypted(c, type, payload, len);
    }
    flen = proto_build_frame(type, payload, len, frame, sizeof(frame));
    if (flen == 0) {
        return -1;
    }
    if (c->out_len + flen > sizeof(c->outbuf)) {
        return -1; /* peer is not draining its socket */
    }
    memcpy(c->outbuf + c->out_len, frame, flen);
    c->out_len += flen;
    return conn_flush(c);
}

static void free_conn_slot(uhid_server *srv, int idx)
{
    connection *c = &srv->conns[idx];

    if (c->fd >= 0) {
        close(c->fd);
    }
    crypto_secure_zero(c, sizeof(*c));
    c->fd = -1;
    c->state = CONN_FREE;
}

/* ------------------------------------------------------------------------- */
/* HID device lifecycle                                                      */
/* ------------------------------------------------------------------------- */

/* Mandatory order: neutral reports for every device being disabled FIRST,
 * then (after a short settle) UHID_DESTROY + reader join + close(fd). */
static void disable_devices(uhid_server *srv, bool disable_kbd, bool disable_mouse)
{
    bool any = false;

    if (disable_kbd && srv->kbd != NULL) {
        uhid_device_send_neutral(srv->kbd);
        any = true;
    }
    if (disable_mouse && srv->mouse != NULL) {
        uhid_device_send_neutral(srv->mouse);
        any = true;
    }
    if (any) {
        sleep_ms(RELEASE_SETTLE_MS);
    }
    if (disable_kbd && srv->kbd != NULL) {
        uhid_device_close(srv->kbd);
        srv->kbd = NULL;
    }
    if (disable_mouse && srv->mouse != NULL) {
        uhid_device_close(srv->mouse);
        srv->mouse = NULL;
    }
}

static void release_all_devices(uhid_server *srv)
{
    disable_devices(srv, true, true);
    srv->config_mask = 0;

    pthread_mutex_lock(&srv->status_lock);
    srv->st.kbd_enabled = false;
    srv->st.mouse_enabled = false;
    srv->st.active_config = 0;
    pthread_mutex_unlock(&srv->status_lock);
}

/* Releases devices first, then closes the active socket and forgets it. */
static void drop_active(uhid_server *srv, const char *reason)
{
    int idx = srv->active;

    if (idx < 0) {
        return;
    }
    uhid_log(UHID_LOG_INFO, "session %s closed: %s", srv->conns[idx].peer, reason);

    release_all_devices(srv);

    pthread_mutex_lock(&srv->status_lock);
    srv->st.disconnects++;
    srv->st.client_connected = false;
    srv->st.client_addr[0] = '\0';
    srv->st.kbd_enabled = false;
    srv->st.mouse_enabled = false;
    srv->st.active_config = 0;
    pthread_mutex_unlock(&srv->status_lock);

    free_conn_slot(srv, idx);
    srv->active = -1;
}

/* Logs a protocol violation, then releases devices (if active) and closes. */
static int protocol_violation(uhid_server *srv, int idx, const char *reason)
{
    char peer[64];

    snprintf(peer, sizeof(peer), "%s", srv->conns[idx].peer);
    status_inc(srv, &srv->st.protocol_errors);
    uhid_log(UHID_LOG_WARN, "protocol violation from %s: %s", peer, reason);
    if (idx == srv->active) {
        drop_active(srv, reason);
    } else {
        free_conn_slot(srv, idx);
    }
    return -1;
}

/* Called from the keyboard reader thread. Never blocks; stores the latest
 * LED mask and pokes the event loop's wake pipe. */
static void on_kbd_led(void *ctx, uint8_t mask)
{
    uhid_server *srv = ctx;
    uint8_t wake = 0x4C; /* 'L' */
    ssize_t ignored;

    atomic_store_explicit(&srv->pending_led, (int)(mask & 0x1Fu),
                          memory_order_release);
    ignored = write(srv->wake_w, &wake, 1);
    (void)ignored;
}

/* Disables devices that are no longer requested, then creates newly requested
 * devices. On any failure all devices are released (neutral + destroy) and
 * -1 is returned; the caller must close the session. */
static int apply_config(uhid_server *srv, uint32_t cfg)
{
    bool want_kbd = (cfg & PROTO_CONFIG_KBD) != 0;
    bool want_mouse = (cfg & PROTO_CONFIG_MOUSE) != 0;
    char err[192];

    if ((cfg & ~PROTO_CONFIG_MASK) != 0) {
        return -EINVAL;
    }

    disable_devices(srv,
                    srv->kbd != NULL && !want_kbd,
                    srv->mouse != NULL && !want_mouse);

    if (want_kbd && srv->kbd == NULL) {
        int rc;

        err[0] = '\0';
        rc = uhid_device_open(&srv->kbd, UHID_DEVICE_KEYBOARD, srv->cfg.bus,
                              on_kbd_led, srv, err, sizeof(err));
        if (rc != 0) {
            uhid_log(UHID_LOG_ERROR, "failed to create virtual keyboard: %s", err);
            pthread_mutex_lock(&srv->status_lock);
            srv->st.last_error = UHID_SERVER_ERR_DEVICE;
            srv->st.device_errors++;
            pthread_mutex_unlock(&srv->status_lock);
            release_all_devices(srv);
            return -1;
        }
        uhid_log(UHID_LOG_INFO, "virtual keyboard created");
    }

    if (want_mouse && srv->mouse == NULL) {
        int rc;

        err[0] = '\0';
        rc = uhid_device_open(&srv->mouse, UHID_DEVICE_MOUSE, srv->cfg.bus,
                              NULL, NULL, err, sizeof(err));
        if (rc != 0) {
            uhid_log(UHID_LOG_ERROR, "failed to create virtual mouse: %s", err);
            pthread_mutex_lock(&srv->status_lock);
            srv->st.last_error = UHID_SERVER_ERR_DEVICE;
            srv->st.device_errors++;
            pthread_mutex_unlock(&srv->status_lock);
            release_all_devices(srv);
            return -1;
        }
        uhid_log(UHID_LOG_INFO, "virtual mouse created");
    }

    srv->config_mask = cfg;
    pthread_mutex_lock(&srv->status_lock);
    srv->st.kbd_enabled = srv->kbd != NULL;
    srv->st.mouse_enabled = srv->mouse != NULL;
    srv->st.active_config = cfg;
    pthread_mutex_unlock(&srv->status_lock);
    uhid_log(UHID_LOG_INFO, "device config applied: keyboard=%s mouse=%s",
             want_kbd ? "on" : "off", want_mouse ? "on" : "off");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Frame handling                                                            */
/* ------------------------------------------------------------------------- */

/* Returns 0 to keep processing this connection, -1 if it was closed. */
static int handle_frame(uhid_server *srv, int idx, const proto_frame *f)
{
    connection *c = &srv->conns[idx];

    if (c->state == CONN_AUTH_WAIT) {
        uint8_t expected[PROTO_HMAC_SIZE];
        uint8_t result;

        if (f->type != PROTO_MSG_AUTH_RESPONSE) {
            char reason[96];

            snprintf(reason, sizeof(reason), "pre-auth %s rejected",
                     proto_type_name(f->type));
            return protocol_violation(srv, idx, reason);
        }

        hmac_sha256(srv->cfg.psk, sizeof(srv->cfg.psk), c->nonce,
                    sizeof(c->nonce), expected);
        if (!crypto_constant_time_equal(expected, f->payload, sizeof(expected))) {
            crypto_secure_zero(expected, sizeof(expected));
            crypto_secure_zero(c->nonce, sizeof(c->nonce));
            status_inc(srv, &srv->st.auth_fail);
            uhid_log(UHID_LOG_WARN, "authentication failed from %s", c->peer);
            result = PROTO_AUTH_FAIL;
            if (conn_send_frame(srv, idx, PROTO_MSG_AUTH_RESULT, &result, 1) == 0) {
                c->state = CONN_CLOSING;
                c->deadline_ms = now_ms() + CLOSING_FLUSH_TIMEOUT_MS;
            } else {
                free_conn_slot(srv, idx);
            }
            return 0;
        }
        crypto_secure_zero(expected, sizeof(expected));
        /* Session keys for the optional encrypted transport are derived from
         * the PSK and this connection's challenge nonce, then the nonce is
         * wiped. A session that never sends CRYPTO_REQUEST stays plaintext. */
        crypto_derive_session_keys(srv->cfg.psk, c->nonce, c->rx_key, c->tx_key);
        c->crypto_ready = true;
        crypto_secure_zero(c->nonce, sizeof(c->nonce));

        result = PROTO_AUTH_OK;
        if (conn_send_frame(srv, idx, PROTO_MSG_AUTH_RESULT, &result, 1) != 0) {
            uhid_log(UHID_LOG_WARN, "failed to send AUTH_RESULT to %s", c->peer);
            free_conn_slot(srv, idx);
            return 0;
        }
        status_inc(srv, &srv->st.auth_ok);

        /* Red line (Phase 5 policy implemented from day one): a newly
         * authenticated connection resets and takes over any existing
         * session at authentication time. */
        if (srv->active >= 0) {
            status_inc(srv, &srv->st.takeovers);
            uhid_log(UHID_LOG_INFO,
                     "new authenticated connection %s takes over existing session",
                     c->peer);
            drop_active(srv, "taken over by a newly authenticated connection");
        }

        c->state = CONN_ACTIVE;
        c->deadline_ms = now_ms() + HEARTBEAT_TIMEOUT_MS;
        srv->active = idx;
        srv->config_mask = 0;
        pthread_mutex_lock(&srv->status_lock);
        srv->st.client_connected = true;
        snprintf(srv->st.client_addr, sizeof(srv->st.client_addr), "%s", c->peer);
        srv->st.active_config = 0;
        srv->st.kbd_enabled = false;
        srv->st.mouse_enabled = false;
        pthread_mutex_unlock(&srv->status_lock);
        uhid_log(UHID_LOG_INFO, "client %s authenticated", c->peer);
        return 0;
    }

    if (c->state != CONN_ACTIVE) {
        return 0;
    }

    switch (f->type) {
    case PROTO_MSG_DEV_CONFIG:
        if ((f->payload[0] & ~PROTO_CONFIG_MASK) != 0) {
            return protocol_violation(srv, idx, "DEV_CONFIG has reserved bits set");
        }
        if (apply_config(srv, f->payload[0]) != 0) {
            drop_active(srv, "failed to apply DEV_CONFIG");
            return -1;
        }
        return 0;

    case PROTO_MSG_KBD_REPORT: {
        int rc;

        if (srv->kbd == NULL) {
            status_inc(srv, &srv->st.dropped_reports);
            return 0; /* keyboard disabled: never auto-create it */
        }
        rc = uhid_device_send_input(srv->kbd, f->payload, f->length);
        if (rc < 0) {
            uhid_log(UHID_LOG_ERROR, "keyboard report write failed: %s",
                     strerror(-rc));
            status_inc(srv, &srv->st.device_errors);
            drop_active(srv, "keyboard input report write failed");
            return -1;
        }
        status_inc(srv, &srv->st.kbd_reports);
        return 0;
    }

    case PROTO_MSG_MOUSE_REPORT: {
        int rc;

        if (srv->mouse == NULL) {
            status_inc(srv, &srv->st.dropped_reports);
            return 0; /* mouse disabled: drop silently */
        }
        rc = uhid_device_send_input(srv->mouse, f->payload, f->length);
        if (rc < 0) {
            uhid_log(UHID_LOG_ERROR, "mouse report write failed: %s",
                     strerror(-rc));
            status_inc(srv, &srv->st.device_errors);
            drop_active(srv, "mouse input report write failed");
            return -1;
        }
        status_inc(srv, &srv->st.mouse_reports);
        return 0;
    }

    case PROTO_MSG_PING:
        if (conn_send_frame(srv, idx, PROTO_MSG_PONG, f->payload, f->length) != 0) {
            drop_active(srv, "failed to send PONG");
            return -1;
        }
        c->deadline_ms = now_ms() + HEARTBEAT_TIMEOUT_MS;
        return 0;

    case PROTO_MSG_CRYPTO_REQUEST: {
        uint8_t mode;

        if (!c->crypto_ready) {
            return protocol_violation(srv, idx, "CRYPTO_REQUEST without session keys");
        }
        if (c->crypto_active) {
            return protocol_violation(srv, idx, "duplicate CRYPTO_REQUEST");
        }
        if (f->payload[0] != PROTO_CRYPTO_MODE_CHACHA20_POLY1305) {
            return protocol_violation(srv, idx, "unsupported crypto mode");
        }
        mode = PROTO_CRYPTO_MODE_CHACHA20_POLY1305;
        /* CRYPTO_ACCEPT itself is the last plaintext frame; everything the
         * server sends afterwards (PONG, KBD_LED, ...) is encrypted. */
        if (conn_send_frame(srv, idx, PROTO_MSG_CRYPTO_ACCEPT, &mode, 1) != 0) {
            drop_active(srv, "failed to send CRYPTO_ACCEPT");
            return -1;
        }
        c->crypto_active = true;
        c->tx_seq = 0;
        c->rx_seq = 0;
        c->crypt_len = 0;
        uhid_log(UHID_LOG_INFO,
                 "session %s switched to encrypted transport (ChaCha20-Poly1305, per-session keys)",
                 c->peer);
        return 0;
    }

    default: {
        char reason[96];

        snprintf(reason, sizeof(reason), "unexpected %s in active session",
                 proto_type_name(f->type));
        return protocol_violation(srv, idx, reason);
    }
    }
}

/* Feeds newly received bytes through the streaming frame parser. Closes the
 * connection itself on malformed input or handler failure. */
static void feed_bytes(uhid_server *srv, int idx, const uint8_t *data, size_t len)
{
    size_t off = 0;

    while (off < len) {
        connection *c = &srv->conns[idx];
        proto_frame frame;
        size_t fed;

        if (c->state == CONN_FREE || c->state == CONN_CLOSING) {
            return;
        }
        fed = proto_parser_feed(&c->parser, data + off, len - off);
        off += fed;

        for (;;) {
            int prc;

            c = &srv->conns[idx];
            if (c->state == CONN_FREE || c->state == CONN_CLOSING) {
                return;
            }
            prc = proto_parser_next(&c->parser, &frame);
            if (prc == 0) {
                break;
            }
            if (prc < 0) {
                protocol_violation(srv, idx, "malformed frame or invalid length");
                return;
            }
            if (handle_frame(srv, idx, &frame) < 0) {
                return;
            }
        }

        if (fed == 0 && off < len) {
            c = &srv->conns[idx];
            if (c->state != CONN_FREE) {
                protocol_violation(srv, idx, "parser buffer overflow");
            }
            return;
        }
    }
}

/*
 * Encrypted record layer receive path (used once CRYPTO_ACCEPT was sent).
 * Validates the record header as bytes arrive, enforces the strict sequence
 * number, authenticates (and only then decrypts) with ChaCha20-Poly1305, then
 * feeds the single inner v1 frame to handle_frame(). Any violation drops the
 * session, which releases every virtual device (all-zero report, destroy).
 */
static void feed_encrypted_bytes(uhid_server *srv, int idx, const uint8_t *data, size_t len)
{
    size_t off = 0;

    while (off < len) {
        connection *c = &srv->conns[idx];
        size_t space;
        size_t take;

        if (c->state != CONN_ACTIVE || !c->crypto_active) {
            return;
        }
        space = sizeof(c->crypt_buf) - c->crypt_len;
        take = (len - off) < space ? (len - off) : space;
        if (take > 0) {
            memcpy(c->crypt_buf + c->crypt_len, data + off, take);
            c->crypt_len += take;
            off += take;
        }

        for (;;) {
            size_t clen;
            uint16_t body;
            uint64_t seq;
            size_t ct_len;
            size_t total;
            uint8_t nonce[CHACHA20_NONCE_SIZE] = {0};
            uint8_t plain[PROTO_MAX_FRAME];
            proto_parser inner;
            proto_frame frame;

            c = &srv->conns[idx];
            if (c->state != CONN_ACTIVE || !c->crypto_active) {
                return;
            }
            clen = c->crypt_len;
            if (clen < 1) {
                break;
            }
            if (c->crypt_buf[0] != PROTO_MAGIC_0) {
                protocol_violation(srv, idx, "non-record byte in encrypted session");
                return;
            }
            if (clen < 2) {
                break;
            }
            if (c->crypt_buf[1] != PROTO_MAGIC_1) {
                protocol_violation(srv, idx, "bad record magic in encrypted session");
                return;
            }
            if (clen < 3) {
                break;
            }
            if (c->crypt_buf[2] != PROTO_VERSION_ENCRYPTED) {
                protocol_violation(srv, idx, "plaintext frame rejected in encrypted session");
                return;
            }
            if (clen < 4) {
                break;
            }
            if (c->crypt_buf[3] != PROTO_MSG_ENCRYPTED) {
                protocol_violation(srv, idx, "unexpected record type in encrypted session");
                return;
            }
            if (clen < 6) {
                break;
            }
            body = (uint16_t)((uint16_t)c->crypt_buf[4] | ((uint16_t)c->crypt_buf[5] << 8));
            /* body = Seq(8) + ciphertext(6..38) + Tag(16) */
            if (body < 8 + PROTO_HEADER_SIZE + PROTO_ENCRYPTED_TAG_LEN ||
                body > 8 + PROTO_MAX_FRAME + PROTO_ENCRYPTED_TAG_LEN) {
                protocol_violation(srv, idx, "bad encrypted record length");
                return;
            }
            /* The Length field counts everything after the 6-byte common
             * header: Seq(8) + ciphertext + Tag(16). */
            total = PROTO_HEADER_SIZE + (size_t)body;
            if (clen < total) {
                break;
            }

            seq = 0;
            for (size_t i = 0; i < 8; i++) {
                seq |= (uint64_t)c->crypt_buf[6 + i] << (8 * i);
                nonce[4 + i] = c->crypt_buf[6 + i];
            }
            if (seq != c->rx_seq) {
                protocol_violation(srv, idx, "encrypted record sequence mismatch (replay or reorder)");
                return;
            }
            ct_len = (size_t)body - 8 - PROTO_ENCRYPTED_TAG_LEN;
            if (chacha20_poly1305_decrypt(c->rx_key, nonce, c->crypt_buf,
                                          PROTO_ENCRYPTED_HEADER_LEN,
                                          c->crypt_buf + PROTO_ENCRYPTED_HEADER_LEN, ct_len,
                                          plain, c->crypt_buf + PROTO_ENCRYPTED_HEADER_LEN + ct_len) != 0) {
                protocol_violation(srv, idx, "encrypted record authentication failed");
                return;
            }
            c->rx_seq++;

            /* The plaintext must be exactly one complete v1 frame. */
            proto_parser_init(&inner);
            if (proto_parser_feed(&inner, plain, ct_len) != ct_len ||
                proto_parser_next(&inner, &frame) != 1 || inner.len != 0) {
                crypto_secure_zero(plain, sizeof(plain));
                protocol_violation(srv, idx, "malformed inner frame in encrypted record");
                return;
            }
            crypto_secure_zero(plain, sizeof(plain));

            /* Consume the record before dispatching it. */
            if (clen > total) {
                memmove(c->crypt_buf, c->crypt_buf + total, clen - total);
            }
            c->crypt_len = clen - total;

            if (handle_frame(srv, idx, &frame) < 0) {
                return;
            }
            /* CRYPTO_REQUEST cannot be valid inside an encrypted session; if a
             * handler changed the state, stop processing this buffer. */
            c = &srv->conns[idx];
            if (c->state != CONN_ACTIVE || !c->crypto_active) {
                return;
            }
        }

        if (take == 0) {
            /* Buffer full without a complete record: cannot happen for valid
             * records (max 68 bytes < buffer); treat as a protocol violation. */
            c = &srv->conns[idx];
            if (c->state == CONN_ACTIVE) {
                protocol_violation(srv, idx, "encrypted record buffer overflow");
            }
            return;
        }
    }
}

static void handle_readable(uhid_server *srv, int idx)
{
    uint8_t buf[SERVER_READ_CHUNK];

    for (;;) {
        connection *c = &srv->conns[idx];
        ssize_t n;

        if (c->state == CONN_FREE || c->state == CONN_CLOSING) {
            return;
        }
        n = recv(c->fd, buf, sizeof(buf), 0);
        if (n > 0) {
            if (c->crypto_active) {
                feed_encrypted_bytes(srv, idx, buf, (size_t)n);
            } else {
                feed_bytes(srv, idx, buf, (size_t)n);
            }
            c = &srv->conns[idx];
            if (c->state == CONN_FREE || c->state == CONN_CLOSING) {
                return;
            }
            continue;
        }
        if (n == 0) {
            if (idx == srv->active) {
                drop_active(srv, "peer closed connection (EOF)");
            } else {
                free_conn_slot(srv, idx);
            }
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        {
            char reason[96];

            snprintf(reason, sizeof(reason), "recv failed: %s", strerror(errno));
            if (idx == srv->active) {
                drop_active(srv, reason);
            } else {
                free_conn_slot(srv, idx);
            }
            return;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Accept, wake pipe, deadlines                                              */
/* ------------------------------------------------------------------------- */

static void accept_new_connections(uhid_server *srv)
{
    for (;;) {
        struct sockaddr_in peer;
        int peer_fd = -1;
        int rc = net_accept_one(srv->listen_fd, &peer_fd, &peer);
        connection *c;
        int slot = -1;

        if (rc == 0) {
            return;
        }
        if (rc < 0) {
            uhid_log(UHID_LOG_WARN, "accept failed: %s", strerror(-rc));
            return;
        }
        for (int i = 0; i < SERVER_MAX_CONNS; i++) {
            if (srv->conns[i].state == CONN_FREE) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            uhid_log(UHID_LOG_WARN, "connection limit reached; rejecting new peer");
            close(peer_fd);
            continue;
        }

        c = &srv->conns[slot];
        memset(c, 0, sizeof(*c));
        c->fd = peer_fd;
        c->state = CONN_AUTH_WAIT;
        c->deadline_ms = now_ms() + AUTH_TIMEOUT_MS;
        net_format_peer(&peer, c->peer, sizeof(c->peer));
        proto_parser_init(&c->parser);
        status_inc(srv, &srv->st.total_connections);

        if (rand_bytes(c->nonce, sizeof(c->nonce)) != 0) {
            uhid_log(UHID_LOG_ERROR, "CSPRNG failed; dropping connection from %s",
                     c->peer);
            pthread_mutex_lock(&srv->status_lock);
            srv->st.last_error = UHID_SERVER_ERR_RANDOM;
            pthread_mutex_unlock(&srv->status_lock);
            free_conn_slot(srv, slot);
            continue;
        }
        if (conn_send_frame(srv, slot, PROTO_MSG_AUTH_CHALLENGE, c->nonce,
                            sizeof(c->nonce)) != 0) {
            uhid_log(UHID_LOG_WARN, "failed to send AUTH_CHALLENGE to %s", c->peer);
            free_conn_slot(srv, slot);
            continue;
        }
        uhid_log(UHID_LOG_INFO, "connection from %s: AUTH_CHALLENGE sent", c->peer);
    }
}

static void drain_wake(uhid_server *srv)
{
    uint8_t buf[128];

    for (;;) {
        ssize_t n = read(srv->wake_r, buf, sizeof(buf));

        if (n > 0) {
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

static void process_pending_led(uhid_server *srv)
{
    int led = atomic_exchange_explicit(&srv->pending_led, -1,
                                       memory_order_acq_rel);

    if (led < 0) {
        return;
    }
    pthread_mutex_lock(&srv->status_lock);
    srv->st.kbd_led = (uint8_t)led;
    srv->st.kbd_led_events++;
    pthread_mutex_unlock(&srv->status_lock);

    if (srv->active >= 0 && srv->conns[srv->active].state == CONN_ACTIVE &&
        srv->kbd != NULL) {
        int idx = srv->active;
        uint8_t payload = (uint8_t)led;

        if (conn_send_frame(srv, idx, PROTO_MSG_KBD_LED, &payload, 1) != 0) {
            drop_active(srv, "failed to send KBD_LED");
        } else {
            uhid_log(UHID_LOG_INFO, "forwarded KBD_LED mask=0x%02X to %s",
                     (unsigned)payload, srv->conns[idx].peer);
        }
    }
}

static void close_conn_with_reason(uhid_server *srv, int idx, const char *reason)
{
    if (idx == srv->active) {
        drop_active(srv, reason);
    } else {
        free_conn_slot(srv, idx);
    }
}

static void handle_conn_events(uhid_server *srv, int idx, short revents)
{
    connection *c;

    if (idx < 0 || idx >= SERVER_MAX_CONNS) {
        return;
    }
    c = &srv->conns[idx];
    if (c->state == CONN_FREE) {
        return;
    }

    if (revents & POLLIN) {
        handle_readable(srv, idx);
    }
    c = &srv->conns[idx];
    if (c->state == CONN_FREE) {
        return;
    }

    if ((revents & POLLOUT) && c->out_len > 0) {
        if (conn_flush(c) != 0) {
            close_conn_with_reason(srv, idx, "send failed");
            return;
        }
    }
    if (c->state == CONN_CLOSING && c->out_len == 0) {
        free_conn_slot(srv, idx);
        return;
    }
    if (revents & (POLLERR | POLLHUP | POLLNVAL)) {
        char reason[80];

        snprintf(reason, sizeof(reason), "socket error/hangup (revents=0x%x)",
                 (unsigned)revents);
        close_conn_with_reason(srv, idx, reason);
    }
}

static void check_deadlines(uhid_server *srv, int64_t now)
{
    for (int i = 0; i < SERVER_MAX_CONNS; i++) {
        connection *c = &srv->conns[i];

        if (c->state == CONN_FREE) {
            continue;
        }
        if (c->deadline_ms > now &&
            !(c->state == CONN_CLOSING && c->out_len == 0)) {
            continue;
        }
        switch (c->state) {
        case CONN_AUTH_WAIT:
            status_inc(srv, &srv->st.auth_timeouts);
            uhid_log(UHID_LOG_WARN, "authentication timeout from %s", c->peer);
            free_conn_slot(srv, i);
            break;
        case CONN_ACTIVE:
            if (i == srv->active) {
                status_inc(srv, &srv->st.heartbeat_timeouts);
                drop_active(srv, "heartbeat timeout (>5s without PING)");
            }
            break;
        case CONN_CLOSING:
            free_conn_slot(srv, i);
            break;
        default:
            break;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* LAN discovery responder (Phase 7)                                         */
/* ------------------------------------------------------------------------- */

/* Discovery names travel in a single whitespace-delimited text line. */
static void discovery_sanitize_name(const char *in, char *out, size_t out_cap)
{
    size_t j = 0;

    if (out_cap == 0) {
        return;
    }
    if (in != NULL) {
        for (size_t i = 0; in[i] != '\0' && j + 1 < out_cap; i++) {
            unsigned char ch = (unsigned char)in[i];
            bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                      (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.';

            if (ok) {
                out[j++] = (char)ch;
            } else if ((ch == ' ' || ch == '\t') && j > 0 && out[j - 1] != '-') {
                out[j++] = '-';
            }
        }
    }
    while (j > 0 && out[j - 1] == '-') {
        j--;
    }
    if (j == 0) {
        const char *fallback = "wifihid";

        for (size_t i = 0; fallback[i] != '\0' && j + 1 < out_cap; i++) {
            out[j++] = fallback[i];
        }
    }
    out[j] = '\0';
}

static int discovery_open(uint16_t port, char *errbuf, size_t errlen)
{
    struct sockaddr_in addr;
    int fd;
    int one = 1;

    fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "discovery socket(): %s", strerror(errno));
        }
        return -1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "bind(0.0.0.0:%u UDP): %s", (unsigned)port, strerror(errno));
        }
        close(fd);
        return -1;
    }
    return fd;
}

static void discovery_handle(uhid_server *srv)
{
    for (int i = 0; i < 8; i++) {
        uint8_t buf[160];
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);
        ssize_t n;
        size_t len;

        fromlen = sizeof(from);
        n = recvfrom(srv->disc_fd, buf, sizeof(buf) - 1, 0,
                     (struct sockaddr *)&from, &fromlen);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0 || fromlen < (socklen_t)sizeof(struct sockaddr_in)) {
            continue;
        }
        buf[n] = '\0';
        len = (size_t)n;
        while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                           buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
            buf[--len] = '\0';
        }
        if (len != sizeof(PROTO_DISCOVERY_PROBE) - 1 ||
            memcmp(buf, PROTO_DISCOVERY_PROBE, len) != 0) {
            continue;
        }
        (void)sendto(srv->disc_fd, srv->disc_reply, srv->disc_reply_len, 0,
                     (struct sockaddr *)&from, fromlen);
    }
}

/* ------------------------------------------------------------------------- */
/* Event loop                                                                */
/* ------------------------------------------------------------------------- */

static void *server_loop(void *arg)
{
    uhid_server *srv = arg;

    while (!atomic_load_explicit(&srv->stop_requested, memory_order_acquire)) {
        struct pollfd pfds[3 + SERVER_MAX_CONNS];
        int map[3 + SERVER_MAX_CONNS];
        nfds_t nfds = 0;
        int timeout = POLL_SLICE_MAX_MS;
        int64_t now = now_ms();
        int rc;

        pfds[nfds].fd = srv->listen_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        map[nfds++] = -1;

        pfds[nfds].fd = srv->wake_r;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        map[nfds++] = -2;

        if (srv->disc_fd >= 0) {
            pfds[nfds].fd = srv->disc_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            map[nfds++] = -3;
        }

        for (int i = 0; i < SERVER_MAX_CONNS; i++) {
            connection *c = &srv->conns[i];
            int64_t rem;

            if (c->state == CONN_FREE) {
                continue;
            }
            pfds[nfds].fd = c->fd;
            pfds[nfds].events = (short)((c->state != CONN_CLOSING ? POLLIN : 0) |
                                        (c->out_len > 0 ? POLLOUT : 0));
            pfds[nfds].revents = 0;
            map[nfds++] = i;

            rem = c->deadline_ms - now;
            if (rem < 0) {
                rem = 0;
            }
            if (rem < timeout) {
                timeout = (int)rem;
            }
        }

        rc = poll(pfds, nfds, timeout);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            uhid_log(UHID_LOG_ERROR, "server poll failed: %s", strerror(errno));
            break;
        }
        if (rc == 0) {
            check_deadlines(srv, now_ms());
            continue;
        }

        if (pfds[1].revents & POLLIN) {
            drain_wake(srv);
            process_pending_led(srv);
        }
        if (atomic_load_explicit(&srv->stop_requested, memory_order_acquire)) {
            break;
        }

        if (pfds[0].revents & POLLIN) {
            accept_new_connections(srv);
        }

        for (nfds_t k = 2; k < nfds; k++) {
            int idx = map[k];
            connection *c;

            if (idx == -3) {
                if (pfds[k].revents & POLLIN) {
                    discovery_handle(srv);
                }
                continue;
            }
            if (idx < 0 || idx >= SERVER_MAX_CONNS) {
                continue;
            }
            c = &srv->conns[idx];
            /* A previous handler in this same pass (e.g. takeover) may have
             * closed or replaced this slot. Skip if it is no longer the same
             * connection that was polled. */
            if (c->state == CONN_FREE || c->fd != pfds[k].fd) {
                continue;
            }
            handle_conn_events(srv, idx, pfds[k].revents);
        }

        check_deadlines(srv, now_ms());
    }

    if (srv->active >= 0) {
        drop_active(srv, "server stopping");
    }
    for (int i = 0; i < SERVER_MAX_CONNS; i++) {
        if (srv->conns[i].state != CONN_FREE) {
            free_conn_slot(srv, i);
        }
    }
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
        srv->listen_fd = -1;
    }
    if (srv->disc_fd >= 0) {
        close(srv->disc_fd);
        srv->disc_fd = -1;
    }
    atomic_store_explicit(&srv->state, UHID_SERVER_STOPPED, memory_order_release);
    pthread_mutex_lock(&srv->status_lock);
    srv->st.client_connected = false;
    srv->st.client_addr[0] = '\0';
    srv->st.kbd_enabled = false;
    srv->st.mouse_enabled = false;
    srv->st.active_config = 0;
    pthread_mutex_unlock(&srv->status_lock);
    uhid_log(UHID_LOG_INFO, "server stopped (port %u)", (unsigned)srv->port);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

int uhid_server_start(const uhid_server_config *config, uhid_server **out,
                      char *errbuf, size_t errlen)
{
    uhid_server *srv;
    int pipefd[2];
    int rc;

    if (out == NULL) {
        return -EINVAL;
    }
    *out = NULL;
    if (config == NULL) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "server config is NULL");
        }
        return -EINVAL;
    }

    srv = calloc(1, sizeof(*srv));
    if (srv == NULL) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "out of memory");
        }
        return -ENOMEM;
    }
    srv->listen_fd = -1;
    srv->disc_fd = -1;
    srv->wake_r = -1;
    srv->wake_w = -1;
    srv->active = -1;
    for (int i = 0; i < SERVER_MAX_CONNS; i++) {
        srv->conns[i].fd = -1;
        srv->conns[i].state = CONN_FREE;
    }
    srv->cfg = *config;
    srv->cfg.bind_addr[sizeof(srv->cfg.bind_addr) - 1] = '\0';
    if (srv->cfg.bind_addr[0] == '\0') {
        snprintf(srv->cfg.bind_addr, sizeof(srv->cfg.bind_addr), "0.0.0.0");
    }
    if (srv->cfg.bus == 0) {
        srv->cfg.bus = BUS_VIRTUAL;
    }
    pthread_mutex_init(&srv->status_lock, NULL);
    atomic_init(&srv->stop_requested, false);
    atomic_init(&srv->state, UHID_SERVER_STOPPED);
    atomic_init(&srv->pending_led, -1);

    if (pipe2(pipefd, O_NONBLOCK | O_CLOEXEC) != 0) {
        rc = -errno;
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "pipe2(): %s", strerror(errno));
        }
        goto fail_early;
    }
    srv->wake_r = pipefd[0];
    srv->wake_w = pipefd[1];

    rc = net_listen_tcp(srv->cfg.bind_addr, srv->cfg.port, &srv->listen_fd,
                        &srv->port, errbuf, errlen);
    if (rc != 0) {
        goto fail_early;
    }

    /* LAN discovery responder (Phase 7): optional; a bind failure (another
     * discovery responder on the same port) never prevents the bridge from
     * starting. The reply never contains the PSK. */
    {
        char host[64];
        char display[33];
        char derr[128];

        host[0] = '\0';
        if (srv->cfg.name[0] != '\0') {
            snprintf(host, sizeof(host), "%s", srv->cfg.name);
        } else if (gethostname(host, sizeof(host) - 1) != 0) {
            host[0] = '\0';
        }
        host[sizeof(host) - 1] = '\0';
        discovery_sanitize_name(host, display, sizeof(display));
        snprintf(srv->disc_reply, sizeof(srv->disc_reply),
                 "%sname=%s port=%u bus=%s proto=1 enc=1\n",
                 PROTO_DISCOVERY_REPLY_PREFIX, display, (unsigned)srv->port,
                 srv->cfg.bus == BUS_USB ? "usb" : "virtual");
        srv->disc_reply_len = strlen(srv->disc_reply);
        derr[0] = '\0';
        srv->disc_fd = discovery_open((uint16_t)PROTO_DISCOVERY_PORT, derr, sizeof(derr));
        if (srv->disc_fd < 0) {
            uhid_log(UHID_LOG_WARN, "discovery responder disabled: %s", derr);
        }
    }

    pthread_mutex_lock(&srv->status_lock);
    srv->st.port = srv->port;
    srv->st.bus = srv->cfg.bus;
    srv->st.client_addr[0] = '\0';
    pthread_mutex_unlock(&srv->status_lock);

    rc = pthread_create(&srv->thread, NULL, server_loop, srv);
    if (rc != 0) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "pthread_create(server): %s", strerror(rc));
        }
        rc = -rc;
        goto fail_early;
    }
    srv->thread_started = true;
    atomic_store_explicit(&srv->state, UHID_SERVER_RUNNING, memory_order_release);
    uhid_log(UHID_LOG_INFO, "listening on %s:%u (bus=0x%02X, TCP_NODELAY=1)",
             srv->cfg.bind_addr, (unsigned)srv->port, (unsigned)srv->cfg.bus);
    *out = srv;
    return 0;

fail_early:
    if (srv->listen_fd >= 0) {
        close(srv->listen_fd);
    }
    if (srv->disc_fd >= 0) {
        close(srv->disc_fd);
    }
    if (srv->wake_r >= 0) {
        close(srv->wake_r);
    }
    if (srv->wake_w >= 0) {
        close(srv->wake_w);
    }
    crypto_secure_zero(srv->cfg.psk, sizeof(srv->cfg.psk));
    pthread_mutex_destroy(&srv->status_lock);
    free(srv);
    return rc != 0 ? rc : -EINVAL;
}

void uhid_server_stop(uhid_server *server)
{
    uint8_t wake = 0;
    ssize_t ignored;

    if (server == NULL || !server->thread_started) {
        return;
    }
    atomic_store_explicit(&server->stop_requested, true, memory_order_release);
    atomic_store_explicit(&server->state, UHID_SERVER_STOPPING, memory_order_release);
    ignored = write(server->wake_w, &wake, 1);
    (void)ignored;
    pthread_join(server->thread, NULL);
    server->thread_started = false;
}

void uhid_server_destroy(uhid_server *server)
{
    if (server == NULL) {
        return;
    }
    if (server->thread_started) {
        uhid_server_stop(server);
    }
    if (server->wake_r >= 0) {
        close(server->wake_r);
    }
    if (server->wake_w >= 0) {
        close(server->wake_w);
    }
    crypto_secure_zero(server->cfg.psk, sizeof(server->cfg.psk));
    pthread_mutex_destroy(&server->status_lock);
    free(server);
}

void uhid_server_get_status(uhid_server *server, uhid_server_status *out)
{
    if (server == NULL || out == NULL) {
        return;
    }
    pthread_mutex_lock(&server->status_lock);
    *out = server->st;
    pthread_mutex_unlock(&server->status_lock);
    out->state = atomic_load_explicit(&server->state, memory_order_acquire);
    out->port = server->port;
}

uint16_t uhid_server_port(const uhid_server *server)
{
    return server != NULL ? server->port : 0;
}
