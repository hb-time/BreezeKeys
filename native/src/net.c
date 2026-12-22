#define _GNU_SOURCE

#include "uhidbridge/net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

int net_listen_tcp(const char *bind_addr, uint16_t port, int *out_fd,
                   uint16_t *out_port, char *errbuf, size_t errlen)
{
    int fd = -1;
    int one = 1;
    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    const char *addr_text = (bind_addr != NULL && bind_addr[0] != '\0')
                                ? bind_addr
                                : "0.0.0.0";

    if (out_fd == NULL || out_port == NULL) {
        return -EINVAL;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    if (inet_pton(AF_INET, addr_text, &addr.sin_addr) != 1) {
        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "invalid bind address '%s'", addr_text);
        }
        return -EINVAL;
    }

    fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "socket(): %s", strerror(saved));
        }
        return -saved;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) != 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "setsockopt(SO_REUSEADDR): %s",
                     strerror(saved));
        }
        close(fd);
        return -saved;
    }
    /* Set on the listener too; accepted sockets are set individually. */
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "setsockopt(TCP_NODELAY): %s",
                     strerror(saved));
        }
        close(fd);
        return -saved;
    }
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "bind(%s:%u): %s", addr_text,
                     (unsigned)port, strerror(saved));
        }
        close(fd);
        return -saved;
    }
    if (listen(fd, 8) != 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "listen(): %s", strerror(saved));
        }
        close(fd);
        return -saved;
    }
    if (getsockname(fd, (struct sockaddr *)&addr, &addr_len) != 0) {
        int saved = errno;

        if (errbuf != NULL && errlen > 0) {
            snprintf(errbuf, errlen, "getsockname(): %s", strerror(saved));
        }
        close(fd);
        return -saved;
    }

    *out_fd = fd;
    *out_port = ntohs(addr.sin_port);
    return 0;
}

int net_accept_one(int listen_fd, int *out_fd, struct sockaddr_in *peer)
{
    struct sockaddr_in addr;
    socklen_t addr_len = sizeof(addr);
    int fd;
    int one = 1;

    memset(&addr, 0, sizeof(addr));
    do {
        fd = accept4(listen_fd, (struct sockaddr *)&addr, &addr_len,
                     SOCK_NONBLOCK | SOCK_CLOEXEC);
    } while (fd < 0 && errno == EINTR);

    if (fd < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return 0;
        }
        return -errno;
    }
    /* Low-latency red line: every accepted TCP socket gets TCP_NODELAY=1. */
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) != 0) {
        int saved = errno;

        close(fd);
        return -saved;
    }
    *out_fd = fd;
    if (peer != NULL) {
        *peer = addr;
    }
    return 1;
}

bool net_tcp_nodelay_enabled(int fd)
{
    int value = 0;
    socklen_t len = sizeof(value);

    if (getsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &value, &len) != 0) {
        return false;
    }
    return value != 0;
}

void net_format_peer(const struct sockaddr_in *peer, char *out, size_t out_cap)
{
    char ip[INET_ADDRSTRLEN] = "?";

    if (out == NULL || out_cap == 0) {
        return;
    }
    if (peer == NULL) {
        snprintf(out, out_cap, "?");
        return;
    }
    (void)inet_ntop(AF_INET, &peer->sin_addr, ip, sizeof(ip));
    snprintf(out, out_cap, "%s:%u", ip, (unsigned)ntohs(peer->sin_port));
}
