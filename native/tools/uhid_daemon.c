/*
 * uhid_daemon - Phase 2 standalone native daemon for adb shell testing.
 *
 * Usage:
 *   uhid_daemon --port 37650 --psk-file /data/local/tmp/wifihid.psk
 *               [--bind 0.0.0.0] [--bus virtual|usb] [--verbose]
 *
 * The PSK file must contain either 64 hex characters (optional trailing
 * whitespace/newline) or exactly 32 raw bytes. Passing the key on the command
 * line is intentionally unsupported because argv is world-readable on Linux.
 *
 * On SIGINT/SIGTERM/SIGHUP the daemon stops the server gracefully: every open
 * virtual device receives a neutral report, then UHID_DESTROY, then close().
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <linux/input.h>

#include "uhidbridge/crypto.h"
#include "uhidbridge/log.h"
#include "uhidbridge/server.h"

#ifndef BUS_VIRTUAL
#define BUS_VIRTUAL 0x06
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int signo)
{
    (void)signo;
    g_stop = 1;
}

static void print_usage(FILE *out, const char *argv0)
{
    fprintf(out,
            "Usage: %s --port PORT --psk-file PATH [options]\n"
            "\n"
            "Starts the single-hop UHID bridge daemon (TCP + Wire Protocol v1 +\n"
            "HMAC-SHA256 challenge-response + independent virtual keyboard/mouse).\n"
            "\n"
            "Required:\n"
            "  --port PORT         TCP listen port (0 lets the kernel choose; the\n"
            "                      actual port is printed as 'LISTENING port=...')\n"
            "  --psk-file PATH     file with 64 hex chars or 32 raw bytes; chmod 600\n"
            "\n"
            "Options:\n"
            "  --bind ADDR         IPv4 bind address (default 0.0.0.0)\n"
            "  --bus virtual|usb   HID bus reported to the kernel (default virtual)\n"
            "  --name NAME         discovery display name (default hostname)\n"
            "  --verbose           enable DEBUG logs (never logs PSK/payloads)\n"
            "  -h, --help          show this help\n",
            argv0);
}

static bool parse_port(const char *text, uint16_t *out)
{
    char *end = NULL;
    unsigned long value;

    if (text == NULL || *text == '\0' || *text == '-' || *text == '+') {
        return false;
    }
    errno = 0;
    value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value > 65535ul) {
        return false;
    }
    *out = (uint16_t)value;
    return true;
}

/* Reads the PSK file: trims trailing whitespace, then accepts 64 hex chars
 * or exactly 32 raw bytes. The temporary buffer is wiped on every path. */
static int load_psk_file(const char *path, uint8_t out[32], char *err, size_t errlen)
{
    uint8_t buf[1024];
    int fd;
    ssize_t n;
    size_t len;
    int rc = -1;
    struct stat st;

    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        snprintf(err, errlen, "open(%s): %s", path, strerror(errno));
        return -1;
    }
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0077) != 0) {
        uhid_log(UHID_LOG_WARN,
                 "PSK file %s is readable by group/others (mode 0%03o); "
                 "chmod 600 is recommended", path, (unsigned)(st.st_mode & 0777));
    }
    do {
        n = read(fd, buf, sizeof(buf));
    } while (n < 0 && errno == EINTR);
    close(fd);

    if (n < 0) {
        snprintf(err, errlen, "read(%s): %s", path, strerror(errno));
        goto out;
    }
    if (n == 0) {
        snprintf(err, errlen, "PSK file %s is empty", path);
        goto out;
    }
    /* Reject files that might have been truncated by a full buffer. */
    if ((size_t)n == sizeof(buf)) {
        snprintf(err, errlen, "PSK file %s is too large", path);
        goto out;
    }
    len = (size_t)n;
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' ||
                       buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
        buf[--len] = 0;
    }
    if (len == 64 && buf[63] != '\0') {
        char hex[65];

        memcpy(hex, buf, 64);
        hex[64] = '\0';
        if (crypto_hex_decode(hex, out, 32) == 0) {
            crypto_secure_zero(hex, sizeof(hex));
            rc = 0;
            goto out;
        }
        crypto_secure_zero(hex, sizeof(hex));
        snprintf(err, errlen,
                 "PSK file has 64 bytes but is not valid hex (need 64 hex chars or 32 raw bytes)");
        goto out;
    }
    if (len == 32) {
        memcpy(out, buf, 32);
        rc = 0;
        goto out;
    }
    snprintf(err, errlen,
             "PSK file must contain 64 hex characters or 32 raw bytes (got %zu bytes after trimming)",
             len);
out:
    crypto_secure_zero(buf, sizeof(buf));
    return rc;
}

int main(int argc, char **argv)
{
    const char *psk_path = NULL;
    const char *bind_addr = "0.0.0.0";
    const char *disc_name = "";
    uint16_t port = 0;
    bool port_set = false;
    uint16_t bus = BUS_VIRTUAL;
    bool verbose = false;
    bool args_ok = true;
    uint8_t psk[32];
    uhid_server_config cfg;
    uhid_server *server = NULL;
    char err[256];
    int exit_code = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);
    memset(psk, 0, sizeof(psk));
    memset(&cfg, 0, sizeof(cfg));

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0) {
            if (i + 1 >= argc || !parse_port(argv[++i], &port)) {
                fprintf(stderr, "[daemon] ERROR: --port expects an integer 0..65535\n");
                args_ok = false;
            } else {
                port_set = true;
            }
        } else if (strcmp(argv[i], "--psk-file") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "[daemon] ERROR: --psk-file expects a path\n");
                args_ok = false;
            } else {
                psk_path = argv[++i];
            }
        } else if (strcmp(argv[i], "--bind") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "[daemon] ERROR: --bind expects an IPv4 address\n");
                args_ok = false;
            } else {
                bind_addr = argv[++i];
            }
        } else if (strcmp(argv[i], "--bus") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "[daemon] ERROR: --bus expects virtual or usb\n");
                args_ok = false;
            } else if (strcmp(argv[++i], "virtual") == 0) {
                bus = BUS_VIRTUAL;
            } else if (strcmp(argv[i], "usb") == 0) {
                bus = BUS_USB;
            } else {
                fprintf(stderr, "[daemon] ERROR: --bus expects virtual or usb\n");
                args_ok = false;
            }
        } else if (strcmp(argv[i], "--name") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "[daemon] ERROR: --name expects a value\n");
                args_ok = false;
            } else {
                disc_name = argv[++i];
            }
        } else if (strcmp(argv[i], "--verbose") == 0) {
            verbose = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(stdout, argv[0]);
            return 0;
        } else {
            fprintf(stderr, "[daemon] ERROR: unknown option '%s'\n", argv[i]);
            args_ok = false;
        }
    }
    if (!args_ok) {
        print_usage(stderr, argv[0]);
        return 2;
    }
    if (!port_set || psk_path == NULL) {
        fprintf(stderr, "[daemon] ERROR: --port and --psk-file are required\n");
        print_usage(stderr, argv[0]);
        return 2;
    }

    if (verbose) {
        uhid_log_set_min_level(UHID_LOG_DEBUG);
    }

    err[0] = '\0';
    if (load_psk_file(psk_path, psk, err, sizeof(err)) != 0) {
        fprintf(stderr, "[daemon] ERROR: %s\n", err);
        crypto_secure_zero(psk, sizeof(psk));
        return 3;
    }

    {
        struct sigaction sa;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = 0; /* no SA_RESTART: interrupt pause() */
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGHUP, &sa, NULL);
    }

    snprintf(cfg.bind_addr, sizeof(cfg.bind_addr), "%s", bind_addr);
    cfg.port = port;
    cfg.bus = bus;
    snprintf(cfg.name, sizeof(cfg.name), "%s", disc_name);
    memcpy(cfg.psk, psk, sizeof(cfg.psk));
    crypto_secure_zero(psk, sizeof(psk));

    printf("[daemon] uhid_daemon starting (pid=%ld, uid=%ld, bus=0x%02X, psk=32 bytes)\n",
           (long)getpid(), (long)getuid(), (unsigned)bus);

    err[0] = '\0';
    if (uhid_server_start(&cfg, &server, err, sizeof(err)) != 0) {
        fprintf(stderr, "[daemon] ERROR: failed to start server: %s\n",
                err[0] != '\0' ? err : "unknown error");
        crypto_secure_zero(&cfg, sizeof(cfg));
        return 4;
    }
    crypto_secure_zero(&cfg, sizeof(cfg));

    printf("[daemon] LISTENING port=%u\n", (unsigned)uhid_server_port(server));

    while (!g_stop) {
        pause();
    }

    printf("[daemon] signal received; stopping server and releasing devices\n");
    uhid_server_stop(server);
    {
        uhid_server_status st;

        uhid_server_get_status(server, &st);
        printf("[daemon] stats: connections=%llu auth_ok=%llu auth_fail=%llu "
               "auth_timeouts=%llu protocol_errors=%llu heartbeat_timeouts=%llu "
               "takeovers=%llu disconnects=%llu kbd_reports=%llu mouse_reports=%llu "
               "dropped=%llu device_errors=%llu\n",
               (unsigned long long)st.total_connections,
               (unsigned long long)st.auth_ok,
               (unsigned long long)st.auth_fail,
               (unsigned long long)st.auth_timeouts,
               (unsigned long long)st.protocol_errors,
               (unsigned long long)st.heartbeat_timeouts,
               (unsigned long long)st.takeovers,
               (unsigned long long)st.disconnects,
               (unsigned long long)st.kbd_reports,
               (unsigned long long)st.mouse_reports,
               (unsigned long long)st.dropped_reports,
               (unsigned long long)st.device_errors);
        if (st.client_connected) {
            fprintf(stderr, "[daemon] ERROR: client still marked connected after stop\n");
            exit_code = 1;
        }
    }
    uhid_server_destroy(server);
    printf("[daemon] stopped cleanly\n");
    return exit_code;
}
