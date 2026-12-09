// SPDX-License-Identifier: MIT
/*
 * net_rebinder.h - Feature B: dynamic POSIX network re-binder (Member 2).
 *
 * Owns one UDP multicast socket for the lifetime of the process and keeps it
 * usable across link events, so a cold-booted node never has to restart the
 * pipeline to get multicast working:
 *
 *   - polls getifaddrs() on a timer (async thread, CLOCK_MONOTONIC);
 *   - on a non-loopback / UP / MULTICAST interface appearing, builds a new
 *     socket, re-binds it to INADDR_ANY:<port>, re-joins IP_ADD_MEMBERSHIP on
 *     that interface, swaps it in and closes the old fd;
 *   - when the link disappears, releases the fd and waits for the next one.
 *
 * POSIX only (QNX Neutrino 8.0, Linux, BSD). Windows/MinGW has no getifaddrs().
 */
#ifndef QPULSE_NET_REBINDER_H
#define QPULSE_NET_REBINDER_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QP_NET_DEFAULT_GROUP   "239.255.42.99"
#define QP_NET_DEFAULT_PORT    47401u
#define QP_NET_DEFAULT_POLL_MS 1000u

#define QP_NET_IFNAME_MAX 32
#define QP_NET_GROUP_MAX  16

typedef enum {
    QP_NET_WAITING = 0, /* no usable non-loopback interface yet            */
    QP_NET_READY   = 1, /* socket bound and joined on `ifname`             */
    QP_NET_FAILED  = 2  /* last rebind failed; see stats.last_error (errno) */
} qp_net_state_t;

/* One candidate interface, as reported by a qp_net_iface_source_fn. */
typedef struct {
    char     name[QP_NET_IFNAME_MAX];
    uint32_t flags; /* IFF_UP | IFF_LOOPBACK | IFF_MULTICAST ...            */
    uint32_t index; /* if_nametoindex(); only used for ordering/dedup       */
    uint32_t addr;  /* IPv4 interface address, network byte order           */
} qp_net_iface_t;

/*
 * Interface enumeration hook. Returns the number of entries written, or -1.
 * Pass NULL in qp_net_config_t to use the real getifaddrs().
 */
typedef int (*qp_net_iface_source_fn)(qp_net_iface_t *out, size_t cap, void *ctx);

typedef struct {
    const char *group;      /* dotted-quad multicast group; NULL = default  */
    uint16_t    port;       /* 0 = QP_NET_DEFAULT_PORT                      */
    uint32_t    poll_ms;    /* getifaddrs() period; 0 = default             */
    qp_net_iface_source_fn iface_source; /* NULL = real getifaddrs()       */
    void       *iface_ctx;  /* passed to iface_source                       */
} qp_net_config_t;

typedef struct {
    qp_net_state_t state;
    int      fd;        /* current socket, or -1 when waiting/failed       */
    uint32_t rebinds;   /* fd generations: changed => fd was replaced      */
    uint32_t joins;     /* successful IP_ADD_MEMBERSHIP calls              */
    uint32_t polls;     /* getifaddrs() polls performed                    */
    uint32_t last_error;/* errno from the last failed rebind, 0 if none    */
    uint32_t ifindex;   /* selected interface index, 0 when waiting        */
    char     ifname[QP_NET_IFNAME_MAX];
    char     group[QP_NET_GROUP_MAX];
    uint16_t port;
} qp_net_stats_t;

typedef struct qp_net_rebinder qp_net_rebinder_t;

/*
 * Creates the rebinder and performs one synchronous poll, so stats() is
 * meaningful immediately. Returns NULL on allocation/mutex failure.
 */
qp_net_rebinder_t *qp_net_rebinder_create(const qp_net_config_t *cfg);

/* Stops the timer thread (if any) and releases the socket. NULL is a no-op. */
void qp_net_rebinder_destroy(qp_net_rebinder_t *rb);

/*
 * One synchronous getifaddrs() poll: rebinds/rejoins if the selected
 * interface changed. Returns 0 on success (including "still waiting") and
 * -1 if a rebind was attempted and failed.
 */
int qp_net_rebinder_poll(qp_net_rebinder_t *rb);

/* Starts the async poll thread (polls once first). Idempotent. */
int qp_net_rebinder_start(qp_net_rebinder_t *rb);

/* Stops and joins the poll thread. The socket stays bound. Idempotent. */
void qp_net_rebinder_stop(qp_net_rebinder_t *rb);

/*
 * Current socket, or -1. The fd is owned by the rebinder: do not close it.
 * Re-read it after stats.rebinds changes, or call this every iteration.
 */
int qp_net_rebinder_fd(qp_net_rebinder_t *rb);

void qp_net_rebinder_stats(qp_net_rebinder_t *rb, qp_net_stats_t *out);

const char *qp_net_state_name(qp_net_state_t state);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* QPULSE_NET_REBINDER_H */
