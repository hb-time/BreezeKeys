#define _GNU_SOURCE

#include "uhidbridge/rand.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/random.h>
#include <unistd.h>

static int urandom_fill(uint8_t *buf, size_t len)
{
    int fd;
    size_t done = 0;

    do {
        fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
        return -errno;
    }

    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);

        if (n > 0) {
            done += (size_t)n;
        } else if (n == 0) {
            close(fd);
            return -EIO;
        } else if (errno != EINTR) {
            int saved = errno;

            close(fd);
            return -saved;
        }
    }
    close(fd);
    return 0;
}

int rand_bytes(uint8_t *buf, size_t len)
{
    size_t done = 0;

    if (buf == NULL && len != 0) {
        return -EINVAL;
    }
    while (done < len) {
        ssize_t n = getrandom(buf + done, len - done, 0);

        if (n > 0) {
            done += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && errno == ENOSYS) {
            return urandom_fill(buf + done, len - done);
        } else if (n < 0) {
            return -errno;
        } else {
            return -EIO;
        }
    }
    return 0;
}
