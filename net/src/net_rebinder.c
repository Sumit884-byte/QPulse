// SPDX-License-Identifier: MIT
/*
 * net_rebinder.c - Feature B: dynamic POSIX network re-binder (Member 2).
 *
 * The swap is create-then-close: the replacement socket is bound and joined
 * before the old fd is released, so a failed rebind never leaves the caller
 * without a socket. SO_REUSEADDR is set on every generation so the new socket
 * can bind the same port while the old one is still open (normal for multicast
 * receivers). Callers must re-read qp_net_rebinder_fd() whenever
 * stats.rebinds changes; the rebinder closes the previous fd.
 *
 * Build (host): gcc -std=c11 -Wall -Wextra -I net/include \
 *                    net/src/net_rebinder.c net/tests/test_net_rebinder.c \
 *                    -o test_net_rebinder -lpthread
 */
#if !defined(__QNXNTO__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "qpulse/net_rebinder.h"

#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_IFACES 16

struct qp_net_rebinder {
    pthread_mutex_t lock;

    qp_net_config_t cfg;
    char            group_str[QP_NET_GROUP_MAX];
    uint32_t        group_be; /* parsed group, network byte order */
    uint16_t        port;

    int            fd;
    qp_net_state_t state;
    uint32_t       ifindex;
    uint32_t       ifaddr;
    char           ifname[QP_NET_IFNAME_MAX];

    uint32_t rebinds;
    uint32_t joins;
    uint32_t polls;
    uint32_t last_error;

    /* async poll timer */
    pthread_t       tid;
    pthread_cond_t  cv;
    int             thread_running;
    int             stop;
};

static void add_ms(struct timespec *ts, uint32_t ms)
{
    ts->tv_sec += (time_t)(ms / 1000u);
    ts->tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_nsec -= 1000000000L;
        ts->tv_sec += 1;
    }
}

/* ------------------------------------------------------------------------ */
/* Interface enumeration                                                    */
/* ------------------------------------------------------------------------ */

/* Real getifaddrs(): every AF_INET address on the system. */
static int default_iface_source(qp_net_iface_t *out, size_t cap, void *ctx)
{
    struct ifaddrs *list = NULL;
    struct ifaddrs *it;
    size_t n = 0;

    (void)ctx;
    if (getifaddrs(&list) != 0) {
        return -1;
    }
    for (it = list; it != NULL && n < cap; it = it->ifa_next) {
        const struct sockaddr_in *sin;
        qp_net_iface_t *e;

        if (it->ifa_addr == NULL || it->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        sin = (const struct sockaddr_in *)(const void *)it->ifa_addr;
        e = &out[n++];
        memset(e, 0, sizeof *e);
        snprintf(e->name, sizeof e->name, "%s", it->ifa_name);
        e->flags = (uint32_t)it->ifa_flags;
        e->index = if_nametoindex(it->ifa_name);
        e->addr = sin->sin_addr.s_addr;
    }
    freeifaddrs(list);
    return (int)n;
}

/*
 * Picks the interface to join on: UP, MULTICAST, not LOOPBACK, has an IPv4
 * address. Lowest ifindex wins, so the choice is stable across polls.
 * Returns 1 and fills *out, or 0 when nothing qualifies.
 */
static int select_iface(qp_net_rebinder_t *rb, qp_net_iface_t *out)
{
    qp_net_iface_t list[MAX_IFACES];
    int n;
    int best = -1;
    int i;

    if (rb->cfg.iface_source != NULL) {
        n = rb->cfg.iface_source(list, MAX_IFACES, rb->cfg.iface_ctx);
    } else {
        n = default_iface_source(list, MAX_IFACES, NULL);
    }
    if (n <= 0) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        const qp_net_iface_t *e = &list[i];

        if ((e->flags & IFF_UP) == 0u) {
            continue;
        }
        if ((e->flags & IFF_LOOPBACK) != 0u) {
            continue;
        }
        if ((e->flags & IFF_MULTICAST) == 0u) {
            continue;
        }
        if (e->addr == 0u) {
            continue;
        }
        if (best < 0 || e->index < list[best].index) {
            best = i;
        }
    }
    if (best < 0) {
        return 0;
    }
    *out = list[best];
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Socket generation                                                        */
/* ------------------------------------------------------------------------ */

/*
 * Builds one socket generation: bind INADDR_ANY:<port>, then join the group on
 * *iface. Returns the fd, or -1 with *err_out set to the failing errno.
 */
static int open_socket(qp_net_rebinder_t *rb, const qp_net_iface_t *iface,
                       int *err_out)
{
    struct sockaddr_in addr;
    struct ip_mreq mreq;
    int one = 1;
    int fd;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        *err_out = errno;
        return -1;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, (socklen_t)sizeof one) != 0) {
        *err_out = errno;
        close(fd);
        return -1;
    }
#ifdef SO_REUSEPORT
    /* Best effort: lets the new generation bind while the old one is open. */
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &one, (socklen_t)sizeof one);
#endif

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons(rb->port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(fd, (struct sockaddr *)(void *)&addr, (socklen_t)sizeof addr) != 0) {
        *err_out = errno;
        close(fd);
        return -1;
    }

    /* Rejoin: the group is added on the interface that just came up. */
    memset(&mreq, 0, sizeof mreq);
    mreq.imr_multiaddr.s_addr = rb->group_be;
    mreq.imr_interface.s_addr = iface->addr;
    if (setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq,
                   (socklen_t)sizeof mreq) != 0) {
        *err_out = errno;
        close(fd);
        return -1;
    }

    *err_out = 0;
    return fd;
}

/* ------------------------------------------------------------------------ */
/* Poll                                                                     */
/* ------------------------------------------------------------------------ */

int qp_net_rebinder_poll(qp_net_rebinder_t *rb)
{
    qp_net_iface_t iface;
    int found;
    int rc = 0;

    if (rb == NULL) {
        return -1;
    }
    pthread_mutex_lock(&rb->lock);
    rb->polls++;

    found = select_iface(rb, &iface);
    if (!found) {
        if (rb->fd >= 0) {
            close(rb->fd);
            rb->fd = -1;
        }
        rb->state = QP_NET_WAITING;
        rb->ifindex = 0;
        rb->ifaddr = 0;
        rb->ifname[0] = '\0';
    } else if (rb->fd >= 0 && rb->ifindex == iface.index &&
               rb->ifaddr == iface.addr &&
               strncmp(rb->ifname, iface.name, QP_NET_IFNAME_MAX) == 0) {
        /* Same interface: no rebind, no rejoin, no churn. */
    } else {
        int err = 0;
        int fd = open_socket(rb, &iface, &err);

        if (fd < 0) {
            rb->last_error = (uint32_t)err;
            rb->state = QP_NET_FAILED;
            rc = -1;
        } else {
            int old = rb->fd;

            rb->fd = fd;
            rb->rebinds++;
            rb->joins++;
            rb->ifindex = iface.index;
            rb->ifaddr = iface.addr;
            snprintf(rb->ifname, sizeof rb->ifname, "%s", iface.name);
            rb->state = QP_NET_READY;
            rb->last_error = 0;
            if (old >= 0) {
                close(old);
            }
        }
    }

    pthread_mutex_unlock(&rb->lock);
    return rc;
}

/* ------------------------------------------------------------------------ */
/* Async poll timer                                                         */
/* ------------------------------------------------------------------------ */

static void *timer_main(void *arg)
{
    qp_net_rebinder_t *rb = (qp_net_rebinder_t *)arg;

    pthread_mutex_lock(&rb->lock);
    while (!rb->stop) {
        struct timespec ts;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        add_ms(&ts, rb->cfg.poll_ms);
        (void)pthread_cond_timedwait(&rb->cv, &rb->lock, &ts);
        if (rb->stop) {
            break;
        }
        pthread_mutex_unlock(&rb->lock);
        (void)qp_net_rebinder_poll(rb); /* takes the lock itself */
        pthread_mutex_lock(&rb->lock);
    }
    pthread_mutex_unlock(&rb->lock);
    return NULL;
}

int qp_net_rebinder_start(qp_net_rebinder_t *rb)
{
    int rc;

    if (rb == NULL) {
        return -1;
    }
    pthread_mutex_lock(&rb->lock);
    if (rb->thread_running) {
        pthread_mutex_unlock(&rb->lock);
        return 0;
    }
    rb->stop = 0;
    pthread_mutex_unlock(&rb->lock);

    /* Poll once up front so a link that is already up is picked up at start. */
    (void)qp_net_rebinder_poll(rb);

    pthread_mutex_lock(&rb->lock);
    rc = pthread_create(&rb->tid, NULL, timer_main, rb);
    if (rc == 0) {
        rb->thread_running = 1;
    }
    pthread_mutex_unlock(&rb->lock);
    return (rc == 0) ? 0 : -1;
}

void qp_net_rebinder_stop(qp_net_rebinder_t *rb)
{
    pthread_t tid;

    if (rb == NULL) {
        return;
    }
    pthread_mutex_lock(&rb->lock);
    if (!rb->thread_running) {
        pthread_mutex_unlock(&rb->lock);
        return;
    }
    rb->stop = 1;
    pthread_cond_signal(&rb->cv);
    tid = rb->tid;
    pthread_mutex_unlock(&rb->lock);

    pthread_join(tid, NULL);

    pthread_mutex_lock(&rb->lock);
    rb->thread_running = 0;
    rb->stop = 0;
    pthread_mutex_unlock(&rb->lock);
}

/* ------------------------------------------------------------------------ */
/* Lifecycle and accessors                                                  */
/* ------------------------------------------------------------------------ */

qp_net_rebinder_t *qp_net_rebinder_create(const qp_net_config_t *cfg)
{
    qp_net_rebinder_t *rb;
    pthread_condattr_t ca;
    struct in_addr parsed;
    const char *group;

    rb = (qp_net_rebinder_t *)calloc(1, sizeof *rb);
    if (rb == NULL) {
        return NULL;
    }
    if (pthread_mutex_init(&rb->lock, NULL) != 0) {
        free(rb);
        return NULL;
    }
    if (pthread_condattr_init(&ca) != 0) {
        pthread_mutex_destroy(&rb->lock);
        free(rb);
        return NULL;
    }
    /* CLOCK_MONOTONIC so the wait is immune to wall-clock steps. */
    (void)pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    if (pthread_cond_init(&rb->cv, &ca) != 0) {
        pthread_condattr_destroy(&ca);
        pthread_mutex_destroy(&rb->lock);
        free(rb);
        return NULL;
    }
    pthread_condattr_destroy(&ca);

    if (cfg != NULL) {
        rb->cfg = *cfg;
    }
    group = (rb->cfg.group != NULL) ? rb->cfg.group : QP_NET_DEFAULT_GROUP;
    snprintf(rb->group_str, sizeof rb->group_str, "%s", group);
    if (inet_pton(AF_INET, rb->group_str, &parsed) != 1) {
        /* Unparseable group: refuse rather than silently join 0.0.0.0. */
        pthread_cond_destroy(&rb->cv);
        pthread_mutex_destroy(&rb->lock);
        free(rb);
        return NULL;
    }
    rb->group_be = parsed.s_addr;
    rb->port = (rb->cfg.port != 0u) ? rb->cfg.port : (uint16_t)QP_NET_DEFAULT_PORT;
    if (rb->cfg.poll_ms == 0u) {
        rb->cfg.poll_ms = QP_NET_DEFAULT_POLL_MS;
    }
    rb->fd = -1;
    rb->state = QP_NET_WAITING;

    (void)qp_net_rebinder_poll(rb);
    return rb;
}

void qp_net_rebinder_destroy(qp_net_rebinder_t *rb)
{
    if (rb == NULL) {
        return;
    }
    qp_net_rebinder_stop(rb);
    if (rb->fd >= 0) {
        close(rb->fd);
        rb->fd = -1;
    }
    pthread_cond_destroy(&rb->cv);
    pthread_mutex_destroy(&rb->lock);
    free(rb);
}

int qp_net_rebinder_fd(qp_net_rebinder_t *rb)
{
    int fd;

    if (rb == NULL) {
        return -1;
    }
    pthread_mutex_lock(&rb->lock);
    fd = rb->fd;
    pthread_mutex_unlock(&rb->lock);
    return fd;
}

void qp_net_rebinder_stats(qp_net_rebinder_t *rb, qp_net_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof *out);
    if (rb == NULL) {
        return;
    }
    pthread_mutex_lock(&rb->lock);
    out->state = rb->state;
    out->fd = rb->fd;
    out->rebinds = rb->rebinds;
    out->joins = rb->joins;
    out->polls = rb->polls;
    out->last_error = rb->last_error;
    out->ifindex = rb->ifindex;
    memcpy(out->ifname, rb->ifname, sizeof out->ifname);
    memcpy(out->group, rb->group_str, sizeof out->group);
    out->port = rb->port;
    pthread_mutex_unlock(&rb->lock);
}

const char *qp_net_state_name(qp_net_state_t state)
{
    switch (state) {
    case QP_NET_WAITING:
        return "WAITING";
    case QP_NET_READY:
        return "READY";
    case QP_NET_FAILED:
        return "FAILED";
    default:
        return "UNKNOWN";
    }
}
