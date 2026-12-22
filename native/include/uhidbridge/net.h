/*
 * Small TCP helpers: non-blocking listener/connections with CLOEXEC and
 * TCP_NODELAY, plus peer formatting. All functions are C11 + POSIX only.
 */
#ifndef UHIDBRIDGE_NET_H
#define UHIDBRIDGE_NET_H

#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Creates a non-blocking, CLOEXEC, TCP_NODELAY listening socket bound to
 * bind_addr (IPv4 dotted quad, e.g. "0.0.0.0") and port (0 = ephemeral).
 * On success returns 0 and stores the fd and the bound port. */
int net_listen_tcp(const char *bind_addr, uint16_t port, int *out_fd,
                   uint16_t *out_port, char *errbuf, size_t errlen);

/* Accepts one pending connection without blocking.
 * Returns 1 with *out_fd/peer filled, 0 if no pending connection (EAGAIN),
 * or negative errno on a fatal accept error. Accepted sockets are
 * non-blocking, CLOEXEC and have TCP_NODELAY enabled. */
int net_accept_one(int listen_fd, int *out_fd, struct sockaddr_in *peer);

/* Returns true if TCP_NODELAY is enabled on fd (used by tests/status). */
bool net_tcp_nodelay_enabled(int fd);

/* Formats "a.b.c.d:port" into out. */
void net_format_peer(const struct sockaddr_in *peer, char *out, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* UHIDBRIDGE_NET_H */
