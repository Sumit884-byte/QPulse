// SPDX-License-Identifier: MIT
/*
 * test_net_rebinder.c - cold-boot multicast recovery test (Member 2, Feature B).
 *
 * Covers the failure the re-binder exists for: the pipeline starts before the
 * non-loopback link is up, the link appears, then flaps. Every step is driven
 * through the injectable interface source, so the test is deterministic and
 * needs no privileges and no physical NIC.
 *
 * The simulated interface is named "eth0" but carries 127.0.0.1: the loopback
 * interface is the only one a sandboxed test can actually join a multicast
 * group on. Interface selection, the socket bind, the IP_ADD_MEMBERSHIP call
 * and the delivery check are all real - only the enumeration is simulated.
 * A separate check runs the real getifaddrs() path.
 *
 * Build: gcc -std=c11 -Wall -Wextra -I net/include \
 *            net/src/net_rebinder.c net/tests/test_net_rebinder.c \
 *            -o test_net_rebinder -lpthread
 */
#if !defined(__QNXNTO__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "qpulse/net_rebinder.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static int g_pass;
static int g_fail;

static void check(int cond, const char *what)
{
    if (cond) {
        printf("  ok   %s\n", what);
        g_pass++;
    } else {
        printf("  FAIL %s\n", what);
        g_fail++;
    }
}

static uint32_t v4(const char *s)
{
    struct in_addr a;

    memset(&a, 0, sizeof a);
    if (inet_pton(AF_INET, s, &a) != 1) {
        return 0;
    }
    return a.s_addr;
}

/* ------------------------------------------------------------------------ */
/* Simulated interface set                                                  */
/* ------------------------------------------------------------------------ */

typedef struct {
    int link_up; /* the non-loopback link is up */
} fake_net_t;

static int fake_source(qp_net_iface_t *out, size_t cap, void *ctx)
{
    const fake_net_t *f = (const fake_net_t *)ctx;

    if (cap < 2) {
        return -1;
    }
    memset(out, 0, 2 * sizeof *out);

    /* lo is always present, but loopback is never selected. */
    snprintf(out[0].name, sizeof out[0].name, "lo");
    out[0].flags = IFF_UP | IFF_LOOPBACK | IFF_MULTICAST;
    out[0].index = 1;
    out[0].addr = v4("127.0.0.1");

    /* The simulated non-loopback link: present but not UP during cold boot. */
    snprintf(out[1].name, sizeof out[1].name, "eth0");
    out[1].flags = IFF_MULTICAST | (f->link_up ? IFF_UP : 0u);
    out[1].index = 2;
    out[1].addr = v4("127.0.0.1");
    return 2;
}

/* ------------------------------------------------------------------------ */
/* Multicast helpers                                                        */
/* ------------------------------------------------------------------------ */

static int send_mcast(const char *group, uint16_t port, const char *msg)
{
    struct sockaddr_in dst;
    struct in_addr lo;
    unsigned char loop = 1;
    ssize_t n;
    int s;

    s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) {
        return -1;
    }
    lo.s_addr = v4("127.0.0.1");
    (void)setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &lo, (socklen_t)sizeof lo);
    (void)setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop,
                     (socklen_t)sizeof loop);
    memset(&dst, 0, sizeof dst);
    dst.sin_family = AF_INET;
    dst.sin_port = htons(port);
    dst.sin_addr.s_addr = v4(group);
    n = sendto(s, msg, strlen(msg), 0, (struct sockaddr *)(void *)&dst,
               (socklen_t)sizeof dst);
    close(s);
    return (n == (ssize_t)strlen(msg)) ? 0 : -1;
}

static int recv_with_timeout(int fd, char *buf, size_t cap, int timeout_ms)
{
    struct pollfd p;
    ssize_t n;

    if (fd < 0) {
        return -1;
    }
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    if (poll(&p, 1, timeout_ms) <= 0) {
        return -1;
    }
    n = recv(fd, buf, cap - 1, 0);
    if (n < 0) {
        return -1;
    }
    buf[n] = '\0';
    return (int)n;
}

static void drain(int fd)
{
    char b[64];

    while (fd >= 0 && recv(fd, b, sizeof b, MSG_DONTWAIT) > 0) {
        /* discard anything queued by an earlier step */
    }
}

static void sleep_ms(int ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

/* True when this host really has a non-loopback, multicast-capable IPv4 link. */
static int host_has_multicast_iface(void)
{
    struct ifaddrs *list = NULL;
    struct ifaddrs *it;
    int found = 0;

    if (getifaddrs(&list) != 0) {
        return 0;
    }
    for (it = list; it != NULL && !found; it = it->ifa_next) {
        if (it->ifa_addr == NULL || it->ifa_addr->sa_family != AF_INET) {
            continue;
        }
        if ((it->ifa_flags & IFF_UP) == 0u ||
            (it->ifa_flags & IFF_MULTICAST) == 0u ||
            (it->ifa_flags & IFF_LOOPBACK) != 0u) {
            continue;
        }
        found = 1;
    }
    freeifaddrs(list);
    return found;
}

/* ------------------------------------------------------------------------ */

int main(void)
{
    const uint16_t port = (uint16_t)(47100 + (getpid() % 400));
    fake_net_t net;
    qp_net_config_t cfg;
    qp_net_stats_t st;
    qp_net_rebinder_t *rb;
    char buf[128];
    int fd;

    memset(&net, 0, sizeof net);
    memset(&cfg, 0, sizeof cfg);
    cfg.group = QP_NET_DEFAULT_GROUP;
    cfg.port = port;
    cfg.poll_ms = 1000;
    cfg.iface_source = fake_source;
    cfg.iface_ctx = &net;

    printf("== cold boot: loopback only ==\n");
    rb = qp_net_rebinder_create(&cfg);
    check(rb != NULL, "rebinder created");
    if (rb == NULL) {
        return 1;
    }
    qp_net_rebinder_stats(rb, &st);
    check(st.state == QP_NET_WAITING, "state is WAITING while only loopback exists");
    check(st.fd == -1, "no socket before a link comes up");
    check(st.joins == 0 && st.rebinds == 0, "no membership attempted");
    check(strcmp(st.group, QP_NET_DEFAULT_GROUP) == 0, "group parsed");

    printf("== link bring-up: rebind + rejoin ==\n");
    net.link_up = 1;
    check(qp_net_rebinder_poll(rb) == 0, "poll after bring-up succeeds");
    qp_net_rebinder_stats(rb, &st);
    check(st.state == QP_NET_READY, "state is READY");
    check(st.fd >= 0, "socket is bound");
    check(st.rebinds == 1, "one rebind");
    check(st.joins == 1, "one IP_ADD_MEMBERSHIP");
    check(strcmp(st.ifname, "eth0") == 0, "selected the non-loopback link");
    check(st.last_error == 0, "no error recorded");
    fd = st.fd;
    check(send_mcast(cfg.group, port, "boot") == 0, "datagram sent to the group");
    check(recv_with_timeout(fd, buf, sizeof buf, 1000) > 0 &&
              strcmp(buf, "boot") == 0,
          "membership delivers traffic after bring-up");

    printf("== link flap: down ==\n");
    net.link_up = 0;
    (void)qp_net_rebinder_poll(rb);
    qp_net_rebinder_stats(rb, &st);
    check(st.state == QP_NET_WAITING, "state back to WAITING");
    check(st.fd == -1, "previous fd released");
    check(st.rebinds == 1 && st.joins == 1, "no rebind while the link is gone");
    check(recv_with_timeout(fd, buf, sizeof buf, 50) < 0,
          "released fd no longer receives");

    printf("== cold-boot recovery: link returns ==\n");
    net.link_up = 1;
    check(qp_net_rebinder_poll(rb) == 0, "poll after recovery succeeds");
    qp_net_rebinder_stats(rb, &st);
    check(st.rebinds == 2, "socket re-bound (second generation)");
    check(st.joins == 2, "group re-joined without restarting the process");
    check(st.fd >= 0 && st.state == QP_NET_READY, "READY on a fresh socket");
    fd = st.fd;
    drain(fd);
    check(send_mcast(cfg.group, port, "recover") == 0, "datagram sent again");
    check(recv_with_timeout(fd, buf, sizeof buf, 1000) > 0 &&
              strcmp(buf, "recover") == 0,
          "multicast flows again after recovery");

    printf("== steady state ==\n");
    for (int i = 0; i < 5; i++) {
        (void)qp_net_rebinder_poll(rb);
    }
    qp_net_rebinder_stats(rb, &st);
    check(st.rebinds == 2, "repeated polls do not churn the fd");
    check(st.joins == 2, "repeated polls do not re-join");
    check(st.polls >= 9, "poll counter tracks every poll");
    qp_net_rebinder_destroy(rb);

    printf("== async polling timer ==\n");
    {
        fake_net_t net2;
        qp_net_rebinder_t *rb2;

        memset(&net2, 0, sizeof net2);
        cfg.iface_ctx = &net2;
        cfg.poll_ms = 20;
        rb2 = qp_net_rebinder_create(&cfg);
        check(rb2 != NULL, "second rebinder created");
        if (rb2 != NULL) {
            check(qp_net_rebinder_start(rb2) == 0, "timer thread started");
            qp_net_rebinder_stats(rb2, &st);
            check(st.state == QP_NET_WAITING, "waiting before the link is up");

            net2.link_up = 1;
            for (int i = 0; i < 200; i++) {
                qp_net_rebinder_stats(rb2, &st);
                if (st.state == QP_NET_READY && st.joins == 1) {
                    break;
                }
                sleep_ms(10);
            }
            check(st.state == QP_NET_READY && st.joins == 1,
                  "timer detected bring-up without a manual poll");
            qp_net_rebinder_stop(rb2);
            qp_net_rebinder_stats(rb2, &st);
            check(st.fd >= 0 && st.state == QP_NET_READY,
                  "stop() leaves the socket usable");
            qp_net_rebinder_destroy(rb2);
        }
        cfg.iface_ctx = &net;
        cfg.poll_ms = 1000;
    }

    printf("== real getifaddrs() enumeration ==\n");
    cfg.iface_source = NULL;
    cfg.iface_ctx = NULL;
    rb = qp_net_rebinder_create(&cfg);
    check(rb != NULL, "rebinder with the real interface source");
    if (rb != NULL) {
        qp_net_rebinder_stats(rb, &st);
        if (host_has_multicast_iface()) {
            check(st.state == QP_NET_READY && st.fd >= 0,
                  "joined on a real non-loopback interface");
            check(st.ifindex != 0, "real interface index recorded");
        } else {
            check(st.state == QP_NET_WAITING,
                  "WAITING because this host has no multicast-capable link");
        }
        qp_net_rebinder_destroy(rb);
    }

    printf("\n  %d passed, %d failed\n", g_pass, g_fail);
    return (g_fail == 0) ? 0 : 1;
}
