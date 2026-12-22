/*
 * uhid_smoke_test - Phase 1 standalone /dev/uhid smoke verification tool.
 *
 * Creates two independent virtual HID devices through /dev/uhid:
 *   1. "Shizuku Virtual Keyboard" (boot keyboard, 8-byte input, 1-byte LED)
 *   2. "Shizuku Virtual Mouse"    (5 buttons, int16 X/Y, wheel, AC Pan)
 *
 * While the devices are alive every kernel event is consumed with poll():
 * UHID_START / UHID_OPEN / UHID_OUTPUT / UHID_GET_REPORT / UHID_CLOSE /
 * UHID_STOP. GET_REPORT is answered with a neutral (all-zero) report so the
 * kernel never waits on us.
 *
 * Scripted actions: type "ok" on the keyboard, then move the mouse along a
 * small square. Teardown ALWAYS sends a neutral report to both devices
 * BEFORE UHID_DESTROY and close(), including on error and on SIGINT/SIGTERM.
 *
 * This file intentionally uses the kernel headers directly and shares no
 * networking code with the Phase 2 daemon.
 */
#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uhid.h>

#include "uhidbridge/descriptors.h"

#ifndef BUS_VIRTUAL
#define BUS_VIRTUAL 0x06
#endif
#ifndef BUS_USB
#define BUS_USB 0x03
#endif

#define UHID_NODE "/dev/uhid"
#define DEFAULT_OPEN_TIMEOUT_MS 5000
#define OPEN_SETTLE_MS 150
#define KBD_KEY_HOLD_MS 40
#define MOUSE_STEP_PAUSE_MS 30
#define SQUARE_SIDE 80
#define RELEASE_SETTLE_MS 20

enum {
    SMOKE_OK = 0,
    SMOKE_USAGE = 2,
    SMOKE_OPEN_FAILED = 3,
    SMOKE_CREATE_FAILED = 4,
    SMOKE_NOT_OPENED = 5,
    SMOKE_WRITE_FAILED = 6,
    SMOKE_CLEANUP_FAILED = 7,
    SMOKE_INTERRUPTED = 130,
};

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int signo)
{
    (void)signo;
    g_stop = 1;
}

typedef struct smoke_dev {
    int fd;
    const char *name;
    const char *phys;
    const char *uniq;
    const uint8_t *report_desc;
    size_t report_desc_size;
    uint16_t product_id;
    uint16_t input_report_size; /* neutral report length + GET_REPORT reply */
    uint16_t bus;
    bool created;
    bool started;
    bool opened;
} smoke_dev;

static int64_t now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void print_uhid_open_hint(int err)
{
    fprintf(stderr, "[smoke] hint: current uid=%ld\n", (long)getuid());
    if (err == ENOENT) {
        fprintf(stderr,
                "[smoke] hint: %s does not exist. The kernel may lack CONFIG_UHID, "
                "or the ROM hides the node.\n", UHID_NODE);
    } else if (err == EACCES || err == EPERM) {
        fprintf(stderr,
                "[smoke] hint: this uid cannot open %s. Inspect `ls -lZ %s`, "
                "`getenforce`, and the kernel SELinux policy. Shizuku runs as uid 2000 "
                "(shell), so the same restriction applies to the UserService.\n",
                UHID_NODE, UHID_NODE);
    } else if (err == ENODEV || err == ENXIO) {
        fprintf(stderr,
                "[smoke] hint: the kernel has no uhid driver bound (CONFIG_UHID=m not loaded "
                "or disabled by the ROM).\n");
    }
}

/*
 * Write one complete struct uhid_event. The kernel expects exactly
 * sizeof(struct uhid_event) bytes and returns that size on success.
 */
static int write_uhid_event(int fd, const struct uhid_event *ev)
{
    ssize_t n;

    do {
        n = write(fd, ev, sizeof(*ev));
    } while (n < 0 && errno == EINTR);

    if (n < 0) {
        return -errno;
    }
    if ((size_t)n != sizeof(*ev)) {
        return -EIO;
    }
    return 0;
}

static int send_input_report(const smoke_dev *dev, const uint8_t *report,
                             size_t len)
{
    struct uhid_event ev;

    if (dev->fd < 0 || !dev->created) {
        return -ENODEV;
    }
    if (len == 0 || len > sizeof(ev.u.input2.data)) {
        return -EINVAL;
    }

    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_INPUT2;
    ev.u.input2.size = (uint16_t)len;
    memcpy(ev.u.input2.data, report, len);
    return write_uhid_event(dev->fd, &ev);
}

static void dispatch_event(smoke_dev *dev, const struct uhid_event *ev)
{
    switch (ev->type) {
    case UHID_START:
        dev->started = true;
        printf("[smoke] %s: UHID_START\n", dev->name);
        break;
    case UHID_OPEN:
        dev->opened = true;
        printf("[smoke] %s: UHID_OPEN (input consumer attached)\n", dev->name);
        break;
    case UHID_CLOSE:
        dev->opened = false;
        printf("[smoke] %s: UHID_CLOSE\n", dev->name);
        break;
    case UHID_STOP:
        dev->started = false;
        printf("[smoke] %s: UHID_STOP\n", dev->name);
        break;
    case UHID_OUTPUT: {
        size_t len = ev->u.output.size;

        if (len > sizeof(ev->u.output.data)) {
            len = sizeof(ev->u.output.data);
        }
        if (len >= 1) {
            printf("[smoke] %s: UHID_OUTPUT len=%zu first_byte=0x%02X%s\n",
                   dev->name, len, (unsigned)ev->u.output.data[0],
                   dev->product_id == UHIDBRIDGE_KBD_PRODUCT_ID
                       ? " (keyboard LED mask)"
                       : "");
        } else {
            printf("[smoke] %s: UHID_OUTPUT len=0\n", dev->name);
        }
        break;
    }
    case UHID_GET_REPORT: {
        struct uhid_event reply;
        int rc;

        memset(&reply, 0, sizeof(reply));
        reply.type = UHID_GET_REPORT_REPLY;
        reply.u.get_report_reply.id = ev->u.get_report.id;
        reply.u.get_report_reply.err = 0;
        reply.u.get_report_reply.size = dev->input_report_size;
        /* All-zero data is the neutral state: no keys, no buttons, no motion. */

        rc = write_uhid_event(dev->fd, &reply);
        if (rc < 0) {
            fprintf(stderr,
                    "[smoke] WARN: %s: UHID_GET_REPORT reply failed: %s\n",
                    dev->name, strerror(-rc));
        } else {
            printf("[smoke] %s: UHID_GET_REPORT id=%u -> replied %u neutral bytes\n",
                   dev->name, (unsigned)ev->u.get_report.id,
                   (unsigned)dev->input_report_size);
        }
        break;
    }
    default:
        printf("[smoke] %s: uhid event type=%u (ignored)\n", dev->name,
               (unsigned)ev->type);
        break;
    }
}

/*
 * Poll both uhid descriptors for up to timeout_ms and consume every readable
 * event. Returns 0 on timeout/EINTR, negative errno on a fatal poll error.
 */
static int pump_once(smoke_dev *devs, size_t ndevs, int timeout_ms)
{
    struct pollfd pfds[2];
    smoke_dev *owners[2];
    nfds_t nfds = 0;
    int rc;

    for (size_t i = 0; i < ndevs && nfds < 2; i++) {
        if (devs[i].fd >= 0) {
            pfds[nfds].fd = devs[i].fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            owners[nfds] = &devs[i];
            nfds++;
        }
    }
    if (nfds == 0) {
        return 0;
    }

    rc = poll(pfds, nfds, timeout_ms);
    if (rc < 0) {
        if (errno == EINTR) {
            return 0;
        }
        return -errno;
    }
    if (rc == 0) {
        return 0;
    }

    for (nfds_t i = 0; i < nfds; i++) {
        if (pfds[i].revents & POLLIN) {
            struct uhid_event ev;
            ssize_t n;

            memset(&ev, 0, sizeof(ev));
            do {
                n = read(pfds[i].fd, &ev, sizeof(ev));
            } while (n < 0 && errno == EINTR);

            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    continue;
                }
                fprintf(stderr, "[smoke] WARN: %s: read failed: %s\n",
                        owners[i]->name, strerror(errno));
            } else if (n > 0) {
                if ((size_t)n != sizeof(ev)) {
                    fprintf(stderr,
                            "[smoke] WARN: %s: short uhid read (%zd of %zu bytes)\n",
                            owners[i]->name, n, sizeof(ev));
                }
                dispatch_event(owners[i], &ev);
            }
        }
        if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            fprintf(stderr, "[smoke] WARN: %s: uhid poll revents=0x%x\n",
                    owners[i]->name, (unsigned)pfds[i].revents);
        }
    }
    return 0;
}

/* Keep consuming kernel events for a fixed short duration (never sleeps blind). */
static void pump_for(smoke_dev *devs, size_t ndevs, int64_t duration_ms)
{
    int64_t deadline = now_ms() + duration_ms;

    for (;;) {
        int64_t remaining = deadline - now_ms();
        int slice;

        if (remaining <= 0) {
            break;
        }
        slice = remaining > 100 ? 100 : (int)remaining;
        if (pump_once(devs, ndevs, slice) < 0) {
            break;
        }
    }
}

/* Hold devices alive while still servicing kernel events; stop on signal. */
static void pump_hold(smoke_dev *devs, size_t ndevs, int64_t duration_ms)
{
    int64_t deadline = now_ms() + duration_ms;

    while (!g_stop) {
        int64_t remaining = deadline - now_ms();
        int slice;

        if (remaining <= 0) {
            break;
        }
        slice = remaining > 100 ? 100 : (int)remaining;
        if (pump_once(devs, ndevs, slice) < 0) {
            break;
        }
    }
}

static int create_device(smoke_dev *dev, uint16_t bus)
{
    struct uhid_event ev;
    int fd;
    int rc;

    if (dev->report_desc_size > sizeof(ev.u.create2.rd_data) ||
        dev->report_desc_size > UINT16_MAX) {
        fprintf(stderr, "[smoke] ERROR: %s: report descriptor too large\n",
                dev->name);
        return SMOKE_CREATE_FAILED;
    }

    /* Linux red line: exact open flags, one independent fd per virtual device. */
    do {
        fd = open(UHID_NODE, O_RDWR | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);

    if (fd < 0) {
        int saved = errno;

        fprintf(stderr, "[smoke] ERROR: open(%s) for %s failed: %s\n",
                UHID_NODE, dev->name, strerror(saved));
        print_uhid_open_hint(saved);
        return SMOKE_OPEN_FAILED;
    }
    dev->fd = fd;
    dev->bus = bus;

    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_CREATE2;
    snprintf((char *)ev.u.create2.name, sizeof(ev.u.create2.name), "%s",
             dev->name);
    snprintf((char *)ev.u.create2.phys, sizeof(ev.u.create2.phys), "%s",
             dev->phys);
    snprintf((char *)ev.u.create2.uniq, sizeof(ev.u.create2.uniq), "%s",
             dev->uniq);
    ev.u.create2.rd_size = (uint16_t)dev->report_desc_size;
    ev.u.create2.bus = bus;
    ev.u.create2.vendor = UHIDBRIDGE_VENDOR_ID;
    ev.u.create2.product = dev->product_id;
    ev.u.create2.version = UHIDBRIDGE_DEVICE_VERSION;
    ev.u.create2.country = 0;
    memcpy(ev.u.create2.rd_data, dev->report_desc, dev->report_desc_size);

    rc = write_uhid_event(fd, &ev);
    if (rc < 0) {
        fprintf(stderr, "[smoke] ERROR: %s: UHID_CREATE2 failed: %s\n",
                dev->name, strerror(-rc));
        fprintf(stderr,
                "[smoke] hint: try `--bus usb` if the ROM rejects BUS_VIRTUAL.\n");
        return SMOKE_CREATE_FAILED;
    }

    dev->created = true;
    printf("[smoke] %s: UHID_CREATE2 sent (fd=%d, bus=0x%02X, vid=0x%04X, pid=0x%04X, "
           "rdesc=%zu bytes)\n",
           dev->name, fd, (unsigned)bus, (unsigned)UHIDBRIDGE_VENDOR_ID,
           (unsigned)dev->product_id, dev->report_desc_size);
    return SMOKE_OK;
}

static int wait_until_opened(smoke_dev *devs, size_t ndevs, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;

    for (;;) {
        bool all_ready = true;

        for (size_t i = 0; i < ndevs; i++) {
            if (!devs[i].started || !devs[i].opened) {
                all_ready = false;
            }
        }
        if (all_ready) {
            return 0;
        }
        if (g_stop) {
            return -EINTR;
        }

        int64_t remaining = deadline - now_ms();
        if (remaining <= 0) {
            break;
        }
        int slice = remaining > 100 ? 100 : (int)remaining;
        int rc = pump_once(devs, ndevs, slice);
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: poll on uhid fds failed: %s\n",
                    strerror(-rc));
            return rc;
        }
    }

    for (size_t i = 0; i < ndevs; i++) {
        fprintf(stderr, "[smoke] ERROR: %s not ready within %d ms (START=%s, OPEN=%s)\n",
                devs[i].name, timeout_ms, devs[i].started ? "yes" : "no",
                devs[i].opened ? "yes" : "no");
    }
    fprintf(stderr,
            "[smoke] hint: check `dumpsys input` / `getevent -pl` while the tool runs. "
            "If the device node exists but never opens, the ROM input stack may refuse "
            "virtual HID devices.\n");
    return -ETIMEDOUT;
}

static int type_ok(smoke_dev *kbd, smoke_dev *devs, size_t ndevs)
{
    /* HID Usage Page 0x07: 'o' = 0x12, 'k' = 0x0E. */
    static const uint8_t key_usages[] = {0x12, 0x0E};
    static const char text[] = "ok";

    for (size_t i = 0; i < sizeof(key_usages); i++) {
        uint8_t press[UHIDBRIDGE_KBD_INPUT_SIZE] = {0};
        uint8_t release[UHIDBRIDGE_KBD_INPUT_SIZE] = {0};
        int rc;

        if (g_stop) {
            return -EINTR;
        }
        press[2] = key_usages[i]; /* modifier=0, reserved=0, key1=usage */

        rc = send_input_report(kbd, press, sizeof(press));
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: keyboard press '%c' failed: %s\n",
                    text[i], strerror(-rc));
            return rc;
        }
        pump_for(devs, ndevs, KBD_KEY_HOLD_MS);

        rc = send_input_report(kbd, release, sizeof(release));
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: keyboard release '%c' failed: %s\n",
                    text[i], strerror(-rc));
            return rc;
        }
        pump_for(devs, ndevs, KBD_KEY_HOLD_MS);
        printf("[smoke] keyboard: typed '%c' (usage 0x%02X)\n", text[i],
               (unsigned)key_usages[i]);
    }
    return 0;
}

static int draw_square(smoke_dev *mouse, smoke_dev *devs, size_t ndevs,
                       unsigned long step_pause_ms, bool drag_square,
                       bool click_after)
{
    /* 7-byte report: buttons, int16 LE dx, int16 LE dy, wheel, hwheel. */
    static const int16_t steps[4][2] = {
        {SQUARE_SIDE, 0},
        {0, SQUARE_SIDE},
        {-SQUARE_SIDE, 0},
        {0, -SQUARE_SIDE},
    };
    uint8_t idle[UHIDBRIDGE_MOUSE_INPUT_SIZE] = {0};
    uint8_t press[UHIDBRIDGE_MOUSE_INPUT_SIZE] = {0x01, 0, 0, 0, 0, 0, 0};
    uint8_t held_buttons = drag_square ? 0x01 : 0x00;
    int rc;

    for (size_t i = 0; i < 4; i++) {
        uint16_t ux = (uint16_t)steps[i][0];
        uint16_t uy = (uint16_t)steps[i][1];
        uint8_t report[UHIDBRIDGE_MOUSE_INPUT_SIZE] = {
            held_buttons,
            (uint8_t)(ux & 0xFFu),
            (uint8_t)((ux >> 8) & 0xFFu),
            (uint8_t)(uy & 0xFFu),
            (uint8_t)((uy >> 8) & 0xFFu),
            0x00,
            0x00,
        };

        if (g_stop) {
            return -EINTR;
        }
        rc = send_input_report(mouse, report, sizeof(report));
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: mouse step %zu failed: %s\n",
                    i + 1, strerror(-rc));
            return rc;
        }
        pump_for(devs, ndevs, (int64_t)step_pause_ms);
        printf("[smoke] mouse: square edge %zu/4 dx=%d dy=%d buttons=0x%02X\n",
               i + 1, (int)steps[i][0], (int)steps[i][1],
               (unsigned)held_buttons);
    }

    /* Release the button (if dragging) with the neutral report. */
    rc = send_input_report(mouse, idle, sizeof(idle));
    if (rc < 0) {
        fprintf(stderr, "[smoke] WARN: mouse idle report failed: %s\n",
                strerror(-rc));
    } else {
        pump_for(devs, ndevs, (int64_t)step_pause_ms);
        if (drag_square) {
            printf("[smoke] mouse: left button released after square drag\n");
        }
    }

    if (click_after && !g_stop) {
        /* Optional: click at the final pointer position (back at the start). */
        rc = send_input_report(mouse, press, sizeof(press));
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: mouse left-button press failed: %s\n",
                    strerror(-rc));
            return rc;
        }
        pump_for(devs, ndevs, 60);
        rc = send_input_report(mouse, idle, sizeof(idle));
        if (rc < 0) {
            fprintf(stderr, "[smoke] ERROR: mouse left-button release failed: %s\n",
                    strerror(-rc));
            return rc;
        }
        pump_for(devs, ndevs, 60);
        printf("[smoke] mouse: left click at final pointer position (buttons 0x01 -> 0x00)\n");
    }
    return 0;
}

/*
 * Mandatory release order for every created device:
 *   1. neutral (all-zero) input report: 8 bytes keyboard, 7 bytes mouse
 *   2. let the kernel consume it while we keep draining uhid events
 *   3. UHID_DESTROY
 *   4. close(fd)
 * Errors are reported but never skip steps for the remaining devices.
 */
static int cleanup_devices(smoke_dev *devs, size_t ndevs)
{
    uint8_t zeros[16] = {0};
    bool any_created = false;
    int failures = 0;

    for (size_t i = 0; i < ndevs; i++) {
        smoke_dev *dev = &devs[i];
        int rc;

        if (dev->fd < 0 || !dev->created) {
            continue;
        }
        any_created = true;
        rc = send_input_report(dev, zeros, dev->input_report_size);
        if (rc < 0) {
            fprintf(stderr, "[smoke] WARN: %s: neutral %u-byte report failed: %s\n",
                    dev->name, (unsigned)dev->input_report_size, strerror(-rc));
            failures++;
        } else {
            printf("[smoke] %s: neutral %u-byte report sent\n", dev->name,
                   (unsigned)dev->input_report_size);
        }
    }

    if (any_created) {
        pump_for(devs, ndevs, RELEASE_SETTLE_MS);
    }

    for (size_t i = 0; i < ndevs; i++) {
        smoke_dev *dev = &devs[i];

        if (dev->fd < 0) {
            continue;
        }
        if (dev->created) {
            struct uhid_event ev;
            int rc;

            memset(&ev, 0, sizeof(ev));
            ev.type = UHID_DESTROY;
            rc = write_uhid_event(dev->fd, &ev);
            if (rc < 0) {
                fprintf(stderr, "[smoke] WARN: %s: UHID_DESTROY failed: %s\n",
                        dev->name, strerror(-rc));
                failures++;
            } else {
                printf("[smoke] %s: UHID_DESTROY sent\n", dev->name);
            }
            dev->created = false;
        }
        if (close(dev->fd) != 0) {
            fprintf(stderr, "[smoke] WARN: %s: close failed: %s\n", dev->name,
                    strerror(errno));
            failures++;
        } else {
            printf("[smoke] %s: fd closed\n", dev->name);
        }
        dev->fd = -1;
    }

    return failures == 0 ? 0 : -1;
}

static bool parse_uint(const char *text, unsigned long max, unsigned long *out)
{
    char *end = NULL;
    unsigned long value;

    if (text == NULL || *text == '\0' || *text == '-' || *text == '+') {
        return false;
    }
    errno = 0;
    value = strtoul(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || value > max) {
        return false;
    }
    *out = value;
    return true;
}

static void print_usage(FILE *out, const char *argv0)
{
    fprintf(out,
            "Usage: %s [options]\n"
            "\n"
            "Creates an independent virtual keyboard and mouse via /dev/uhid,\n"
            "types \"ok\", draws a small square with the cursor, then releases\n"
            "all keys/buttons and destroys both devices.\n"
            "\n"
            "Options:\n"
            "  --hold SEC        keep both devices alive and idle for SEC seconds\n"
            "                    before acting (default 0; use it to inspect dumpsys input)\n"
            "  --timeout-ms MS   wait for UHID_START+UHID_OPEN on both devices\n"
            "                    (default %d, range 50..60000)\n"
            "  --bus virtual|usb report BUS_VIRTUAL (0x06, default) or BUS_USB (0x03)\n"
            "  --step-pause-ms MS  pause between the four mouse square edges\n"
            "                    (default %d, range 10..2000; use 300 to watch slowly)\n"
            "  --drag            hold left button while tracing the square, then\n"
            "                    release it (with Developer options > Pointer location\n"
            "                    enabled this draws a visible square trail on screen)\n"
            "  --click           after the square, send one left click at the final\n"
            "                    pointer position (optional visual/debug check)\n"
            "  --no-type         skip typing \"ok\"\n"
            "  --no-mouse        skip the mouse square\n"
            "  -h, --help        show this help\n"
            "\n"
            "Exit codes: 0 ok, 2 usage, 3 open(/dev/uhid) failed, 4 UHID_CREATE2 failed,\n"
            "            5 devices not opened in time, 6 HID report write failed,\n"
            "            7 cleanup failed, 130 interrupted (devices still released).\n"
            "\n"
            "Before running, focus a text field on the phone so \"ok\" is visible.\n",
            argv0, DEFAULT_OPEN_TIMEOUT_MS, MOUSE_STEP_PAUSE_MS);
}

int main(int argc, char **argv)
{
    unsigned long hold_sec = 0;
    unsigned long timeout_arg = DEFAULT_OPEN_TIMEOUT_MS;
    unsigned long step_pause_ms = MOUSE_STEP_PAUSE_MS;
    uint16_t bus = BUS_VIRTUAL;
    bool do_type = true;
    bool do_mouse = true;
    bool drag_square = false;
    bool click_after = false;
    bool args_ok = true;
    char kbd_uniq[64];
    char mouse_uniq[64];
    smoke_dev devs[2];
    struct sigaction sa;
    int exit_code = SMOKE_OK;
    int rc;

    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--hold") == 0) {
            if (i + 1 >= argc || !parse_uint(argv[++i], 3600, &hold_sec)) {
                fprintf(stderr, "[smoke] ERROR: --hold expects integer seconds 0..3600\n");
                args_ok = false;
            }
        } else if (strcmp(argv[i], "--timeout-ms") == 0) {
            if (i + 1 >= argc || !parse_uint(argv[++i], 60000, &timeout_arg) ||
                timeout_arg < 50) {
                fprintf(stderr,
                        "[smoke] ERROR: --timeout-ms expects integer milliseconds 50..60000\n");
                args_ok = false;
            }
        } else if (strcmp(argv[i], "--bus") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "[smoke] ERROR: --bus expects virtual or usb\n");
                args_ok = false;
            } else if (strcmp(argv[++i], "virtual") == 0) {
                bus = BUS_VIRTUAL;
            } else if (strcmp(argv[i], "usb") == 0) {
                bus = BUS_USB;
            } else {
                fprintf(stderr, "[smoke] ERROR: --bus expects virtual or usb\n");
                args_ok = false;
            }
        } else if (strcmp(argv[i], "--step-pause-ms") == 0) {
            if (i + 1 >= argc || !parse_uint(argv[++i], 2000, &step_pause_ms) ||
                step_pause_ms < 10) {
                fprintf(stderr,
                        "[smoke] ERROR: --step-pause-ms expects integer milliseconds 10..2000\n");
                args_ok = false;
            }
        } else if (strcmp(argv[i], "--drag") == 0) {
            drag_square = true;
        } else if (strcmp(argv[i], "--click") == 0) {
            click_after = true;
        } else if (strcmp(argv[i], "--no-type") == 0) {
            do_type = false;
        } else if (strcmp(argv[i], "--no-mouse") == 0) {
            do_mouse = false;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage(stdout, argv[0]);
            return SMOKE_OK;
        } else {
            fprintf(stderr, "[smoke] ERROR: unknown option '%s'\n", argv[i]);
            args_ok = false;
        }
    }
    if (!args_ok) {
        print_usage(stderr, argv[0]);
        return SMOKE_USAGE;
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* no SA_RESTART: let poll() wake promptly on SIGINT/SIGTERM */
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);

    snprintf(kbd_uniq, sizeof(kbd_uniq), "wifihid-smoke-kbd-%ld", (long)getpid());
    snprintf(mouse_uniq, sizeof(mouse_uniq), "wifihid-smoke-mouse-%ld", (long)getpid());

    memset(devs, 0, sizeof(devs));
    devs[0].fd = -1;
    devs[0].name = UHIDBRIDGE_KBD_NAME;
    devs[0].phys = "uhid/wifihid-kbd";
    devs[0].uniq = kbd_uniq;
    devs[0].report_desc = uhidbridge_kbd_report_desc;
    devs[0].report_desc_size = sizeof(uhidbridge_kbd_report_desc);
    devs[0].product_id = UHIDBRIDGE_KBD_PRODUCT_ID;
    devs[0].input_report_size = UHIDBRIDGE_KBD_INPUT_SIZE;

    devs[1].fd = -1;
    devs[1].name = UHIDBRIDGE_MOUSE_NAME;
    devs[1].phys = "uhid/wifihid-mouse";
    devs[1].uniq = mouse_uniq;
    devs[1].report_desc = uhidbridge_mouse_report_desc;
    devs[1].report_desc_size = sizeof(uhidbridge_mouse_report_desc);
    devs[1].product_id = UHIDBRIDGE_MOUSE_PRODUCT_ID;
    devs[1].input_report_size = UHIDBRIDGE_MOUSE_INPUT_SIZE;

    printf("[smoke] uhid_smoke_test starting (uid=%ld, pid=%ld, bus=0x%02X, "
           "kbd_rdesc=%zuB, mouse_rdesc=%zuB)\n",
           (long)getuid(), (long)getpid(), (unsigned)bus,
           devs[0].report_desc_size, devs[1].report_desc_size);

    for (size_t i = 0; i < 2; i++) {
        rc = create_device(&devs[i], bus);
        if (rc != SMOKE_OK) {
            exit_code = rc;
            goto cleanup;
        }
    }

    rc = wait_until_opened(devs, 2, (int)timeout_arg);
    if (rc != 0) {
        exit_code = (rc == -EINTR) ? SMOKE_INTERRUPTED : SMOKE_NOT_OPENED;
        goto cleanup;
    }
    printf("[smoke] both virtual devices are STARTed and OPENed\n");
    /* Give Android's InputReader a moment to classify the new devices. */
    pump_for(devs, 2, OPEN_SETTLE_MS);

    if (hold_sec > 0) {
        printf("[smoke] holding devices for %lu s; inspect with "
               "`adb shell dumpsys input` now\n", hold_sec);
        pump_hold(devs, 2, (int64_t)hold_sec * 1000);
    }
    if (g_stop) {
        printf("[smoke] signal received, skipping actions and releasing devices\n");
        exit_code = SMOKE_INTERRUPTED;
        goto cleanup;
    }

    if (do_type) {
        rc = type_ok(&devs[0], devs, 2);
        if (rc < 0) {
            exit_code = (rc == -EINTR) ? SMOKE_INTERRUPTED : SMOKE_WRITE_FAILED;
            goto cleanup;
        }
    } else {
        printf("[smoke] keyboard typing skipped (--no-type)\n");
    }

    if (do_mouse) {
        rc = draw_square(&devs[1], devs, 2, step_pause_ms, drag_square, click_after);
        if (rc < 0) {
            exit_code = (rc == -EINTR) ? SMOKE_INTERRUPTED : SMOKE_WRITE_FAILED;
            goto cleanup;
        }
    } else {
        printf("[smoke] mouse square skipped (--no-mouse)\n");
    }

    if (g_stop) {
        exit_code = SMOKE_INTERRUPTED;
    }

cleanup:
    if (cleanup_devices(devs, 2) != 0 && exit_code == SMOKE_OK) {
        exit_code = SMOKE_CLEANUP_FAILED;
    }

    if (exit_code == SMOKE_OK) {
        char actions[128];

        if (do_type && do_mouse) {
            snprintf(actions, sizeof(actions),
                     "typed \"ok\" and drew a %dpx square", SQUARE_SIDE);
        } else if (do_type) {
            snprintf(actions, sizeof(actions), "typed \"ok\"");
        } else if (do_mouse) {
            snprintf(actions, sizeof(actions), "drew a %dpx square", SQUARE_SIDE);
        } else {
            snprintf(actions, sizeof(actions),
                     "ran device lifecycle only (typing and mouse skipped)");
        }
        printf("[smoke] PASS: %s, released all inputs and destroyed both devices\n",
               actions);
    } else if (exit_code == SMOKE_INTERRUPTED) {
        printf("[smoke] INTERRUPTED: exit code %d; all created devices were still "
               "released and destroyed\n", exit_code);
    } else {
        printf("[smoke] FAIL: exit code %d (cleanup was still attempted)\n", exit_code);
    }
    return exit_code;
}
