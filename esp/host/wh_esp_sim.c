/*
 * wh_esp_sim - host-side simulator for the portable ESP controller core.
 *
 * Runs on an Android device (or any POSIX host) and exercises the exact same
 * wh_core client code that the ESP firmware uses:
 *
 *   wh_esp_sim discover [--target 255.255.255.255] [--timeout-ms 1800]
 *   wh_esp_sim ping --host IP --port PORT --psk-file PATH [--encrypt] [--count 4]
 *   wh_esp_sim type --host IP --port PORT --psk-file PATH [--encrypt]
 *                   [--attach-ms 1200] [--settle-ms 500] TEXT
 *   wh_esp_sim key  ... --report <16 hex chars>   (raw 8-byte boot report)
 */
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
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

static void sleep_ms(int ms)
{
    struct pollfd dummy = {-1, 0, 0};

    (void)poll(&dummy, 0, ms);
}

static const char *arg_value(int argc, char **argv, const char *name, const char *def)
{
    for (int i = 1; i + 1 < argc; i++) {
        if (strcmp(argv[i], name) == 0) {
            return argv[i + 1];
        }
    }
    return def;
}

static bool has_flag(int argc, char **argv, const char *name)
{
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], name) == 0) {
            return true;
        }
    }
    return false;
}

static int load_psk(const char *path, uint8_t out[32])
{
    FILE *fp = fopen(path, "rb");
    char buf[256];
    size_t n;

    if (fp == NULL) {
        fprintf(stderr, "[sim] cannot open PSK file %s: %s\n", path, strerror(errno));
        return -1;
    }
    n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    if (n != 64 || wh_hex_decode(buf, out, 32) != 0) {
        wh_secure_zero(buf, sizeof(buf));
        fprintf(stderr, "[sim] PSK file must contain exactly 64 hex characters\n");
        return -1;
    }
    wh_secure_zero(buf, sizeof(buf));
    return 0;
}

static int cmd_discover(int argc, char **argv)
{
    const char *target = arg_value(argc, argv, "--target", "255.255.255.255");
    const char *tmo = arg_value(argc, argv, "--timeout-ms", "1800");
    int timeout_ms = atoi(tmo);
    int fd;
    int one = 1;
    struct sockaddr_in to;
    uint8_t probe[] = WH_DISC_PROBE "\n";
    uint64_t deadline;
    wh_hosts hosts;
    int found = 0;

    if (timeout_ms <= 0) {
        timeout_ms = 1800;
    }
    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(WH_DISC_PORT);
    if (inet_pton(AF_INET, target, &to.sin_addr) != 1) {
        fprintf(stderr, "[sim] invalid --target %s\n", target);
        close(fd);
        return 1;
    }
    if (sendto(fd, probe, sizeof(probe) - 1, 0, (struct sockaddr *)&to, sizeof(to)) < 0) {
        fprintf(stderr, "[sim] sendto %s:%u: %s\n", target, (unsigned)WH_DISC_PORT,
                strerror(errno));
        close(fd);
        return 1;
    }
    printf("[sim] discovery probe sent to %s:%u\n", target, (unsigned)WH_DISC_PORT);
    wh_hosts_init(&hosts);
    deadline = wh_port_now_ms() + (uint64_t)timeout_ms;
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
        n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
        if (n <= 0) {
            continue;
        }
        buf[n < (ssize_t)sizeof(buf) ? n : (ssize_t)sizeof(buf) - 1] = '\0';
        {
            char ip[INET_ADDRSTRLEN];
            wh_disc_host d;
            int idx;

            inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
            if (wh_disc_parse_reply((const char *)buf, (size_t)n, ip, &d) != 0) {
                printf("[sim] ignoring malformed reply from %s\n", ip);
                continue;
            }
            idx = wh_hosts_upsert(&hosts, &d);
            if (idx >= 0) {
                found++;
                printf("[sim] host idx=%d ip=%s port=%u name=%s bus=%s enc=%u\n",
                       idx, d.ip, (unsigned)d.port, d.name,
                       d.bus ? "usb" : "virtual", (unsigned)d.enc);
            }
        }
    }
    close(fd);
    printf("[sim] discovery done: %d host(s)\n", found);
    return found > 0 ? 0 : 1;
}

static int common_connect(wh_session *s, int argc, char **argv, const char *psk_path,
                          const char *host, const char *port_text)
{
    uint8_t psk[32];
    char err[192];
    unsigned long port = strtoul(port_text, NULL, 10);
    bool enc = has_flag(argc, argv, "--encrypt");

    if (load_psk(psk_path, psk) != 0) {
        return -1;
    }
    if (port == 0 || port > 65535) {
        fprintf(stderr, "[sim] invalid --port\n");
        return -1;
    }
    if (wh_session_connect(s, host, (uint16_t)port, psk, enc, err, sizeof(err)) != 0) {
        wh_secure_zero(psk, sizeof(psk));
        fprintf(stderr, "[sim] connect failed: %s\n", err);
        return -1;
    }
    wh_secure_zero(psk, sizeof(psk));
    printf("[sim] authenticated (HMAC-SHA256, 32-byte PSK, transport=%s)\n",
           s->encrypted ? "ChaCha20-Poly1305 encrypted records" : "plaintext v1");
    return 0;
}

static int pump_until_pong(wh_session *s, int timeout_ms, uint32_t *rtt)
{
    uint64_t deadline = wh_port_now_ms() + (uint64_t)timeout_ms;
    char err[192];

    while (wh_port_now_ms() < deadline) {
        int rc = wh_session_poll(s, 50, err, sizeof(err));
        if (rc < 0) {
            fprintf(stderr, "[sim] poll failed: %s\n", err);
            return -1;
        }
        if (s->has_pong_event) {
            if (rtt != NULL) {
                *rtt = s->last_pong_rtt_ms;
            }
            return 0;
        }
    }
    return -1;
}

static int cmd_ping(int argc, char **argv)
{
    const char *host = arg_value(argc, argv, "--host", NULL);
    const char *port = arg_value(argc, argv, "--port", NULL);
    const char *psk_path = arg_value(argc, argv, "--psk-file", NULL);
    int count = atoi(arg_value(argc, argv, "--count", "4"));
    wh_session s;
    char err[192];

    if (host == NULL || port == NULL || psk_path == NULL) {
        fprintf(stderr, "[sim] ping needs --host --port --psk-file\n");
        return 2;
    }
    bool enc = false;
    if (common_connect(&s, argc, argv, psk_path, host, port) != 0) {
        return 1;
    }
    enc = s.encrypted;
    for (int i = 0; i < count; i++) {
        uint32_t rtt = 0;

        if (wh_session_send_ping(&s, wh_port_now_ms(), err, sizeof(err)) != 0) {
            fprintf(stderr, "[sim] ping send failed: %s\n", err);
            wh_session_close(&s);
            return 1;
        }
        if (pump_until_pong(&s, 2000, &rtt) != 0) {
            fprintf(stderr, "[sim] PONG timeout (encrypted=%d)\n", s.encrypted);
            wh_session_close(&s);
            return 1;
        }
        printf("[sim] ping #%d rtt=%u ms\n", i + 1, (unsigned)rtt);
        sleep_ms(40);
    }
    wh_session_close(&s);
    printf("[sim] ping ok (%d pings, encrypted=%d)\n", count, enc ? 1 : 0);
    return 0;
}

static int finish_after_key(wh_session *s, int settle_ms, const char *what, int sent)
{
    char err[192];
    uint32_t rtt = 0;

    if (settle_ms > 0) {
        sleep_ms(settle_ms);
    }
    if (wh_session_send_ping(s, wh_port_now_ms(), err, sizeof(err)) != 0) {
        fprintf(stderr, "[sim] ping failed: %s\n", err);
        wh_session_close(s);
        return 1;
    }
    if (pump_until_pong(s, 1500, &rtt) == 0) {
        printf("[sim] PONG rtt=%u ms\n", (unsigned)rtt);
    }
    printf("[sim] %s sent %d key event(s) transport=%s\n", what, sent,
           s->encrypted ? "ChaCha20-Poly1305 encrypted records" : "plaintext v1");
    wh_session_close(s);
    return 0;
}

static int cmd_type(int argc, char **argv)
{
    const char *host = arg_value(argc, argv, "--host", NULL);
    const char *port = arg_value(argc, argv, "--port", NULL);
    const char *psk_path = arg_value(argc, argv, "--psk-file", NULL);
    int attach_ms = atoi(arg_value(argc, argv, "--attach-ms", "1200"));
    int settle_ms = atoi(arg_value(argc, argv, "--settle-ms", "500"));
    const char *text = NULL;
    wh_session s;
    char err[192];
    uint8_t report[8];
    int sent = 0;

    /* TEXT is always the final argument (options follow the command and take
     * a value each, so scanning for the first bare token is ambiguous). */
    if (argc < 2 || argv[argc - 1][0] == '-' || argv[argc - 1][0] == '\0') {
        fprintf(stderr, "[sim] type needs --host --port --psk-file ... TEXT\n");
        return 2;
    }
    text = argv[argc - 1];
    if (host == NULL || port == NULL || psk_path == NULL || text == NULL) {
        fprintf(stderr, "[sim] type needs --host --port --psk-file TEXT\n");
        return 2;
    }
    if (common_connect(&s, argc, argv, psk_path, host, port) != 0) {
        return 1;
    }
    if (wh_session_send_config(&s, WH_CONFIG_KBD, err, sizeof(err)) != 0) {
        fprintf(stderr, "[sim] DEV_CONFIG failed: %s\n", err);
        wh_session_close(&s);
        return 1;
    }
    if (attach_ms > 0) {
        sleep_ms(attach_ms);
    }
    for (const char *p = text; *p != '\0'; p++) {
        uint8_t mod = 0;
        uint8_t usage = wh_kbd_ascii_usage(*p, &mod);

        if (usage == 0) {
            fprintf(stderr, "[sim] unsupported character 0x%02X\n", (unsigned char)*p);
            continue;
        }
        wh_kbd_zero(report);
        report[0] = mod;
        report[2] = usage;
        if (wh_session_send_kbd(&s, report, err, sizeof(err)) != 0) {
            fprintf(stderr, "[sim] key press failed: %s\n", err);
            wh_session_close(&s);
            return 1;
        }
        sleep_ms(25);
        wh_kbd_zero(report);
        if (wh_session_send_kbd(&s, report, err, sizeof(err)) != 0) {
            fprintf(stderr, "[sim] key release failed: %s\n", err);
            wh_session_close(&s);
            return 1;
        }
        sleep_ms(25);
        sent++;
    }
    return finish_after_key(&s, settle_ms, "type", sent);
}

static int cmd_key(int argc, char **argv)
{
    const char *host = arg_value(argc, argv, "--host", NULL);
    const char *port = arg_value(argc, argv, "--port", NULL);
    const char *psk_path = arg_value(argc, argv, "--psk-file", NULL);
    const char *hex = arg_value(argc, argv, "--report", NULL);
    int attach_ms = atoi(arg_value(argc, argv, "--attach-ms", "1200"));
    int settle_ms = atoi(arg_value(argc, argv, "--settle-ms", "300"));
    wh_session s;
    char err[192];
    uint8_t report[8];
    uint8_t zero[8];

    if (host == NULL || port == NULL || psk_path == NULL || hex == NULL ||
        strlen(hex) != 16 || wh_hex_decode(hex, report, 8) != 0) {
        fprintf(stderr, "[sim] key needs --report <16 hex chars>\n");
        return 2;
    }
    if (common_connect(&s, argc, argv, psk_path, host, port) != 0) {
        return 1;
    }
    if (wh_session_send_config(&s, WH_CONFIG_KBD, err, sizeof(err)) != 0) {
        fprintf(stderr, "[sim] DEV_CONFIG failed: %s\n", err);
        wh_session_close(&s);
        return 1;
    }
    if (attach_ms > 0) {
        sleep_ms(attach_ms);
    }
    wh_kbd_zero(zero);
    report[1] = 0;
    if (wh_session_send_kbd(&s, report, err, sizeof(err)) != 0) {
        wh_session_close(&s);
        return 1;
    }
    sleep_ms(30);
    if (wh_session_send_kbd(&s, zero, err, sizeof(err)) != 0) {
        wh_session_close(&s);
        return 1;
    }
    return finish_after_key(&s, settle_ms, "key", 1);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (argc < 2) {
        fprintf(stderr,
                "usage: wh_esp_sim discover [--target IP] [--timeout-ms N]\n"
                "       wh_esp_sim ping --host IP --port PORT --psk-file PATH [--encrypt] [--count N]\n"
                "       wh_esp_sim type --host IP --port PORT --psk-file PATH [--encrypt] [--attach-ms N] TEXT\n"
                "       wh_esp_sim key  --host IP --port PORT --psk-file PATH [--encrypt] --report HEX16\n");
        return 2;
    }
    if (strcmp(argv[1], "discover") == 0) {
        return cmd_discover(argc, argv);
    }
    if (strcmp(argv[1], "ping") == 0) {
        return cmd_ping(argc, argv);
    }
    if (strcmp(argv[1], "type") == 0) {
        return cmd_type(argc, argv);
    }
    if (strcmp(argv[1], "key") == 0) {
        return cmd_key(argc, argv);
    }
    fprintf(stderr, "[sim] unknown command %s\n", argv[1]);
    return 2;
}
