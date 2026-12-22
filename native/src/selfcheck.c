#define _GNU_SOURCE

#include "uhidbridge/selfcheck.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int uhid_selfcheck(char *message, size_t message_len)
{
    struct stat st;
    uid_t uid = getuid();
    int fd;
    int saved;

    if (message == NULL || message_len == 0) {
        return UHID_SELFCHECK_ERR_OTHER;
    }
    message[0] = '\0';

    if (stat(UHID_SELFCHECK_NODE, &st) != 0) {
        saved = errno;
        snprintf(message, message_len,
                 "/dev/uhid 不存在（%s；uid=%ld）。内核可能未启用 CONFIG_UHID，"
                 "或该 ROM 隐藏/移除了 uhid 节点。",
                 strerror(saved), (long)uid);
        return UHID_SELFCHECK_ERR_MISSING;
    }

    do {
        fd = open(UHID_SELFCHECK_NODE, O_RDWR | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);

    if (fd < 0) {
        saved = errno;
        if (saved == EACCES || saved == EPERM) {
            snprintf(message, message_len,
                     "当前身份无法打开 /dev/uhid（%s；uid=%ld，节点权限 %04o，属主 %u:%u）。"
                     "需要 shell 属于 uhid 组，或 SELinux 策略允许该域访问 uhid_device。",
                     strerror(saved), (long)uid, (unsigned)(st.st_mode & 07777),
                     (unsigned)st.st_uid, (unsigned)st.st_gid);
            return UHID_SELFCHECK_ERR_PERMISSION;
        }
        if (saved == ENODEV || saved == ENXIO || saved == ENOENT) {
            snprintf(message, message_len,
                     "/dev/uhid 节点存在但 uhid 驱动不可用（%s）。内核可能缺少 uhid 模块，"
                     "或该 ROM 禁用了虚拟 HID。",
                     strerror(saved));
            return UHID_SELFCHECK_ERR_DRIVER;
        }
        snprintf(message, message_len, "无法打开 /dev/uhid（%s；uid=%ld）。",
                 strerror(saved), (long)uid);
        return UHID_SELFCHECK_ERR_OTHER;
    }
    close(fd);

    snprintf(message, message_len, "/dev/uhid 可读写（uid=%ld，节点权限 %04o）。",
             (long)uid, (unsigned)(st.st_mode & 07777));
    return UHID_SELFCHECK_OK;
}
