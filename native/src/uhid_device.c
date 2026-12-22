#define _GNU_SOURCE

#include "uhidbridge/uhid_device.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input.h>
#include <linux/uhid.h>

#include "uhidbridge/descriptors.h"
#include "uhidbridge/log.h"

#ifndef BUS_VIRTUAL
#define BUS_VIRTUAL 0x06
#endif

#define UHID_NODE "/dev/uhid"

struct uhid_device {
    int fd;
    int wake_r;
    int wake_w;
    uhid_dev_kind kind;
    const char *name;
    const char *phys;
    const uint8_t *report_desc;
    size_t report_desc_size;
    uint16_t product_id;
    uint16_t bus;
    uint8_t report_size;
    char uniq[64];

    uhid_led_notify_fn led_fn;
    void *led_ctx;

    pthread_t reader;
    bool reader_started;
    pthread_mutex_t write_lock; /* serializes UHID_INPUT2/DESTROY and GET_REPORT_REPLY */
    bool created;               /* protected by write_lock */

    _Atomic bool started;
    _Atomic bool opened;
    _Atomic bool stop;
};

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

static int write_input_locked(uhid_device *dev, const uint8_t *report, size_t len)
{
    struct uhid_event ev;

    if (!dev->created) {
        return -ENODEV;
    }
    if (len != dev->report_size) {
        return -EINVAL;
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_INPUT2;
    ev.u.input2.size = (uint16_t)len;
    memcpy(ev.u.input2.data, report, len);
    return write_uhid_event(dev->fd, &ev);
}

static void reader_dispatch(uhid_device *dev, const struct uhid_event *ev)
{
    switch (ev->type) {
    case UHID_START:
        atomic_store_explicit(&dev->started, true, memory_order_release);
        uhid_log(UHID_LOG_DEBUG, "%s: UHID_START", dev->name);
        break;
    case UHID_OPEN:
        atomic_store_explicit(&dev->opened, true, memory_order_release);
        uhid_log(UHID_LOG_DEBUG, "%s: UHID_OPEN", dev->name);
        break;
    case UHID_CLOSE:
        atomic_store_explicit(&dev->opened, false, memory_order_release);
        uhid_log(UHID_LOG_DEBUG, "%s: UHID_CLOSE", dev->name);
        break;
    case UHID_STOP:
        atomic_store_explicit(&dev->started, false, memory_order_release);
        uhid_log(UHID_LOG_DEBUG, "%s: UHID_STOP", dev->name);
        break;
    case UHID_OUTPUT: {
        size_t len = ev->u.output.size;

        if (dev->kind != UHID_DEVICE_KEYBOARD || len < 1) {
            break; /* mice have no output reports in our descriptor */
        }
        uint8_t mask = (uint8_t)(ev->u.output.data[0] & 0x1Fu);

        uhid_log(UHID_LOG_DEBUG, "%s: UHID_OUTPUT LED mask=0x%02X",
                 dev->name, (unsigned)mask);
        if (dev->led_fn != NULL) {
            dev->led_fn(dev->led_ctx, mask);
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
        reply.u.get_report_reply.size = dev->report_size;
        /* All-zero data: neutral report (no keys/buttons/motion). */

        pthread_mutex_lock(&dev->write_lock);
        rc = dev->created ? write_uhid_event(dev->fd, &reply) : -ENODEV;
        pthread_mutex_unlock(&dev->write_lock);
        if (rc < 0) {
            uhid_log(UHID_LOG_WARN, "%s: GET_REPORT reply failed: %s",
                     dev->name, strerror(-rc));
        } else {
            uhid_log(UHID_LOG_DEBUG, "%s: GET_REPORT -> %u neutral bytes",
                     dev->name, (unsigned)dev->report_size);
        }
        break;
    }
    default:
        uhid_log(UHID_LOG_DEBUG, "%s: uhid event type=%u ignored",
                 dev->name, (unsigned)ev->type);
        break;
    }
}

static void *reader_main(void *arg)
{
    uhid_device *dev = arg;

    while (!atomic_load_explicit(&dev->stop, memory_order_acquire)) {
        struct pollfd pfds[2];
        int rc;

        pfds[0].fd = dev->fd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        pfds[1].fd = dev->wake_r;
        pfds[1].events = POLLIN;
        pfds[1].revents = 0;

        rc = poll(pfds, 2, -1);
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            uhid_log(UHID_LOG_ERROR, "%s: reader poll failed: %s",
                     dev->name, strerror(errno));
            break;
        }
        if (pfds[1].revents & POLLIN) {
            uint8_t drain[32];

            while (read(dev->wake_r, drain, sizeof(drain)) > 0) {
                /* drain wake pipe and exit */
            }
            break; /* close requested */
        }
        if (pfds[0].revents & POLLIN) {
            struct uhid_event ev;
            ssize_t n;

            memset(&ev, 0, sizeof(ev));
            do {
                n = read(dev->fd, &ev, sizeof(ev));
            } while (n < 0 && errno == EINTR);

            if (n > 0) {
                if ((size_t)n != sizeof(ev)) {
                    uhid_log(UHID_LOG_WARN, "%s: short uhid read (%zd/%zu)",
                             dev->name, n, sizeof(ev));
                }
                reader_dispatch(dev, &ev);
            } else if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                /* EIO/ENODEV after UHID_DESTROY is expected on shutdown. */
                uhid_log(UHID_LOG_DEBUG, "%s: reader read ended: %s",
                         dev->name, strerror(errno));
                break;
            }
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            uhid_log(UHID_LOG_DEBUG, "%s: uhid poll revents=0x%x",
                     dev->name, (unsigned)pfds[0].revents);
            break;
        }
    }
    return NULL;
}

int uhid_device_open(uhid_device **out, uhid_dev_kind kind, uint16_t bus,
                     uhid_led_notify_fn led_fn, void *led_ctx,
                     char *errbuf, size_t errlen)
{
    uhid_device *dev;
    struct uhid_event ev;
    int fd = -1;
    int rc;

    if (out == NULL || (kind != UHID_DEVICE_KEYBOARD && kind != UHID_DEVICE_MOUSE)) {
        return -EINVAL;
    }
    *out = NULL;

    dev = calloc(1, sizeof(*dev));
    if (dev == NULL) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "out of memory");
        }
        return -ENOMEM;
    }
    dev->fd = -1;
    dev->wake_r = -1;
    dev->wake_w = -1;
    dev->kind = kind;
    dev->bus = bus;
    dev->led_fn = led_fn;
    dev->led_ctx = led_ctx;
    atomic_init(&dev->started, false);
    atomic_init(&dev->opened, false);
    atomic_init(&dev->stop, false);
    pthread_mutex_init(&dev->write_lock, NULL);

    if (kind == UHID_DEVICE_KEYBOARD) {
        dev->name = UHIDBRIDGE_KBD_NAME;
        dev->phys = "uhid/wifihid-kbd";
        dev->report_desc = uhidbridge_kbd_report_desc;
        dev->report_desc_size = sizeof(uhidbridge_kbd_report_desc);
        dev->product_id = UHIDBRIDGE_KBD_PRODUCT_ID;
        dev->report_size = UHIDBRIDGE_KBD_INPUT_SIZE;
        snprintf(dev->uniq, sizeof(dev->uniq), "wifihid-kbd-%ld", (long)getpid());
    } else {
        dev->name = UHIDBRIDGE_MOUSE_NAME;
        dev->phys = "uhid/wifihid-mouse";
        dev->report_desc = uhidbridge_mouse_report_desc;
        dev->report_desc_size = sizeof(uhidbridge_mouse_report_desc);
        dev->product_id = UHIDBRIDGE_MOUSE_PRODUCT_ID;
        dev->report_size = UHIDBRIDGE_MOUSE_INPUT_SIZE;
        snprintf(dev->uniq, sizeof(dev->uniq), "wifihid-mouse-%ld", (long)getpid());
    }

    {
        int pipefd[2];

        if (pipe2(pipefd, O_NONBLOCK | O_CLOEXEC) != 0) {
            int saved = errno;

            if (errbuf != NULL && errlen > 0) {
                snprintf(errbuf, errlen, "pipe2(): %s", strerror(saved));
            }
            rc = -saved;
            goto fail;
        }
        dev->wake_r = pipefd[0];
        dev->wake_w = pipefd[1];
    }

    /* Red line: independent descriptor, exact open flags. */
    do {
        fd = open(UHID_NODE, O_RDWR | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "open(%s) failed: %s (uid=%ld)", UHID_NODE,
                     strerror(saved), (long)getuid());
        }
        rc = -saved;
        goto fail;
    }
    dev->fd = fd;

    memset(&ev, 0, sizeof(ev));
    ev.type = UHID_CREATE2;
    snprintf((char *)ev.u.create2.name, sizeof(ev.u.create2.name), "%s", dev->name);
    snprintf((char *)ev.u.create2.phys, sizeof(ev.u.create2.phys), "%s", dev->phys);
    snprintf((char *)ev.u.create2.uniq, sizeof(ev.u.create2.uniq), "%s", dev->uniq);
    ev.u.create2.rd_size = (uint16_t)dev->report_desc_size;
    ev.u.create2.bus = bus;
    ev.u.create2.vendor = UHIDBRIDGE_VENDOR_ID;
    ev.u.create2.product = dev->product_id;
    ev.u.create2.version = UHIDBRIDGE_DEVICE_VERSION;
    ev.u.create2.country = 0;
    memcpy(ev.u.create2.rd_data, dev->report_desc, dev->report_desc_size);

    rc = write_uhid_event(dev->fd, &ev);
    if (rc < 0) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "%s: UHID_CREATE2 failed: %s", dev->name,
                     strerror(-rc));
        }
        goto fail;
    }
    dev->created = true;

    rc = pthread_create(&dev->reader, NULL, reader_main, dev);
    if (rc != 0) {
        struct uhid_event destroy;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "pthread_create(reader): %s", strerror(rc));
        }
        /* Device exists in the kernel: destroy it before closing. */
        memset(&destroy, 0, sizeof(destroy));
        destroy.type = UHID_DESTROY;
        (void)write_uhid_event(dev->fd, &destroy);
        dev->created = false;
        rc = -rc;
        goto fail;
    }
    dev->reader_started = true;
    *out = dev;
    return 0;

fail:
    if (dev->fd >= 0) {
        close(dev->fd);
    }
    if (dev->wake_r >= 0) {
        close(dev->wake_r);
    }
    if (dev->wake_w >= 0) {
        close(dev->wake_w);
    }
    pthread_mutex_destroy(&dev->write_lock);
    free(dev);
    return rc;
}

int uhid_device_send_input(uhid_device *dev, const uint8_t *report, size_t len)
{
    int rc;

    if (dev == NULL || report == NULL || len != dev->report_size) {
        return -EINVAL;
    }
    pthread_mutex_lock(&dev->write_lock);
    rc = write_input_locked(dev, report, len);
    pthread_mutex_unlock(&dev->write_lock);
    return rc;
}

void uhid_device_send_neutral(uhid_device *dev)
{
    uint8_t zeros[16] = {0};
    int rc;

    if (dev == NULL) {
        return;
    }
    rc = uhid_device_send_input(dev, zeros, dev->report_size);
    if (rc < 0) {
        uhid_log(UHID_LOG_WARN, "%s: neutral %u-byte report failed: %s",
                 dev->name, (unsigned)dev->report_size, strerror(-rc));
    } else {
        uhid_log(UHID_LOG_INFO, "%s: neutral %u-byte report sent",
                 dev->name, (unsigned)dev->report_size);
    }
}

void uhid_device_close(uhid_device *dev)
{
    uint8_t wake = 0;

    if (dev == NULL) {
        return;
    }

    /* UHID_DESTROY happens after the caller's neutral report. Keep the write
     * lock so a concurrent GET_REPORT_REPLY cannot interleave. */
    pthread_mutex_lock(&dev->write_lock);
    if (dev->created) {
        struct uhid_event ev;
        int rc;

        memset(&ev, 0, sizeof(ev));
        ev.type = UHID_DESTROY;
        rc = write_uhid_event(dev->fd, &ev);
        if (rc < 0) {
            uhid_log(UHID_LOG_WARN, "%s: UHID_DESTROY failed: %s",
                     dev->name, strerror(-rc));
        } else {
            uhid_log(UHID_LOG_INFO, "%s: UHID_DESTROY sent", dev->name);
        }
        dev->created = false;
    }
    pthread_mutex_unlock(&dev->write_lock);

    atomic_store_explicit(&dev->stop, true, memory_order_release);
    {
        ssize_t ignored = write(dev->wake_w, &wake, 1);

        (void)ignored;
    }
    if (dev->reader_started) {
        (void)pthread_join(dev->reader, NULL);
        dev->reader_started = false;
    }

    if (dev->fd >= 0) {
        close(dev->fd);
        dev->fd = -1;
    }
    if (dev->wake_r >= 0) {
        close(dev->wake_r);
        dev->wake_r = -1;
    }
    if (dev->wake_w >= 0) {
        close(dev->wake_w);
        dev->wake_w = -1;
    }
    pthread_mutex_destroy(&dev->write_lock);
    uhid_log(UHID_LOG_INFO, "%s: fd closed", dev->name);
    free(dev);
}

bool uhid_device_is_open(const uhid_device *dev)
{
    return dev != NULL && atomic_load_explicit(&dev->opened, memory_order_acquire);
}

size_t uhid_device_report_size(const uhid_device *dev)
{
    return dev != NULL ? (size_t)dev->report_size : 0;
}

const char *uhid_device_name(const uhid_device *dev)
{
    return dev != NULL ? dev->name : "uhid";
}
