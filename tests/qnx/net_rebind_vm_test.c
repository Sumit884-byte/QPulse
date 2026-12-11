// SPDX-License-Identifier: MIT
/*
 * net_rebind_vm_test.c - QNX VM test for the network re-binder (net/): take
 * the interface down and back up, and check the multicast group is rejoined
 * without restarting anything.
 *
 *  1. Start the re-binder (100 ms polls) and wait for READY on the VM's NIC.
 *  2. Baseline: a datagram sent to the group with multicast loopback must
 *     reach the re-binder's socket (if this environment can't loop multicast
 *     back, the datagram checks are skipped and only the state checks run).
 *  3. ifconfig <if> down (SIOCSIFFLAGS)  -> re-binder must release its socket
 *     and go WAITING.
 *  4. ifconfig <if> up                   -> READY again on the same interface,
 *     with a new socket generation and a new IP_ADD_MEMBERSHIP, and the
 *     datagram check must pass on the new socket.
 * The interface is always brought back up before exiting.
 *
 * Needs root (interface flags). Run near the end of the VM suite: it takes
 * the network down for a moment.
 * Exit: 0 pass, 1 fail, 77 skipped (no usable interface), 2 setup error.
 */
#if !defined(__QNXNTO__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include "qpulse/net_rebinder.h"

#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#ifdef __QNXNTO__
#include <sys/sockio.h>
#endif

static char g_if[QP_NET_IFNAME_MAX];
static int g_if_down;

static void sleep_ms(unsigned ms)
{
    struct timespec ts = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    nanosleep(&ts, NULL);
}

/* ifr_name is IFNAMSIZ (16) bytes; interface names never come close. */
static void copy_ifname(struct ifreq *ifr, const char *ifname)
{
    size_t n = strlen(ifname);
    if (n >= sizeof ifr->ifr_name) n = sizeof ifr->ifr_name - 1;
    memcpy(ifr->ifr_name, ifname, n);
    ifr->ifr_name[n] = 0;
}

static int set_up(const char *ifname, int up)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    copy_ifname(&ifr, ifname);
    int rc = ioctl(s, SIOCGIFFLAGS, &ifr);
    if (rc == 0) {
        if (up) ifr.ifr_flags |= IFF_UP;
        else ifr.ifr_flags &= ~IFF_UP;
        rc = ioctl(s, SIOCSIFFLAGS, &ifr);
    }
    const int e = errno;
    close(s);
    errno = e;
    if (rc == 0) g_if_down = !up;
    return rc;
}

static int wait_state(qp_net_rebinder_t *rb, qp_net_state_t want, unsigned timeout_ms, qp_net_stats_t *st)
{
    for (unsigned waited = 0;; waited += 50) {
        qp_net_rebinder_stats(rb, st);
        if (st->state == want) return 1;
        if (waited >= timeout_ms) return 0;
        sleep_ms(50);
    }
}

/* Sends one datagram to the group via ifaddr with loopback on, and waits for
 * it on fd. Returns 1 received, 0 not received, -1 couldn't send. */
static int loop_datagram(int fd, uint32_t ifaddr_be, const char *group, uint16_t port, unsigned tag)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return -1;
    struct in_addr ifa = {ifaddr_be};
    unsigned char loop = 1, ttl = 1;
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_IF, &ifa, sizeof ifa);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof loop);
    setsockopt(s, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof ttl);
    struct sockaddr_in to;
    memset(&to, 0, sizeof to);
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    inet_pton(AF_INET, group, &to.sin_addr);
    char msg[32];
    snprintf(msg, sizeof msg, "qpulse-rebind-%u", tag);
    const ssize_t sent = sendto(s, msg, strlen(msg), 0, (struct sockaddr *)&to, sizeof to);
    close(s);
    if (sent < 0) return -1;

    for (int tries = 0; tries < 20; tries++) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(fd, &rd);
        struct timeval tv = {0, 100000};
        if (select(fd + 1, &rd, NULL, NULL, &tv) <= 0) continue;
        char buf[64];
        const ssize_t n = recv(fd, buf, sizeof buf - 1, 0);
        if (n <= 0) continue;
        buf[n] = '\0';
        if (strcmp(buf, msg) == 0) return 1; /* ignore anything else on the group */
    }
    return 0;
}

static uint32_t iface_addr(const char *ifname)
{
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    struct ifreq ifr;
    memset(&ifr, 0, sizeof ifr);
    copy_ifname(&ifr, ifname);
    uint32_t a = 0;
    if (s >= 0 && ioctl(s, SIOCGIFADDR, &ifr) == 0)
        a = ((struct sockaddr_in *)(void *)&ifr.ifr_addr)->sin_addr.s_addr;
    if (s >= 0) close(s);
    return a;
}

int main(void)
{
    qp_net_config_t cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.poll_ms = 100;
    qp_net_rebinder_t *rb = qp_net_rebinder_create(&cfg);
    if (!rb || qp_net_rebinder_start(rb) != 0) {
        puts("net_rebind_vm_test: cannot create the re-binder");
        return 2;
    }
    int failures = 0;
    qp_net_stats_t st;
    if (!wait_state(rb, QP_NET_READY, 15000, &st)) {
        printf("net_rebind_vm_test: SKIPPED (no UP+MULTICAST IPv4 interface; state %s, errno %u)\n",
               qp_net_state_name(st.state), st.last_error);
        qp_net_rebinder_destroy(rb);
        return 77;
    }
    snprintf(g_if, sizeof g_if, "%s", st.ifname);
    const uint32_t r0 = st.rebinds, j0 = st.joins;
    const uint32_t addr = iface_addr(g_if);
    printf("  READY on %s (group %s:%u, generation %u)\n", g_if, st.group, st.port, r0);

    int dgram = addr ? loop_datagram(qp_net_rebinder_fd(rb), addr, st.group, st.port, 1) : -1;
    const int check_dgram = dgram == 1;
    printf("  baseline multicast loopback: %s\n",
           dgram == 1 ? "received" : "not available here (datagram checks skipped)");

    if (set_up(g_if, 0) != 0) {
        printf("  cannot bring %s down: %s (need root)\n", g_if, strerror(errno));
        qp_net_rebinder_destroy(rb);
        return 2;
    }
    if (wait_state(rb, QP_NET_WAITING, 5000, &st) && st.fd == -1) {
        printf("  %s down -> WAITING, socket released\n", g_if);
    } else {
        printf("  FAIL %s down: state %s fd %d\n", g_if, qp_net_state_name(st.state), st.fd);
        failures++;
    }

    if (set_up(g_if, 1) != 0) {
        printf("  FAIL cannot bring %s back up: %s\n", g_if, strerror(errno));
        failures++;
    }
    if (wait_state(rb, QP_NET_READY, 15000, &st) && strcmp(st.ifname, g_if) == 0 && st.rebinds > r0 &&
        st.joins > j0) {
        printf("  %s up -> READY again, generation %u, joins %u (rejoined without restart)\n", g_if, st.rebinds,
               st.joins);
        if (check_dgram) {
            if (loop_datagram(qp_net_rebinder_fd(rb), addr, st.group, st.port, 2) == 1) {
                puts("  multicast datagram received on the new socket");
            } else {
                puts("  FAIL no multicast datagram on the new socket");
                failures++;
            }
        }
    } else {
        printf("  FAIL %s up: state %s if '%s' generation %u joins %u\n", g_if, qp_net_state_name(st.state),
               st.ifname, st.rebinds, st.joins);
        failures++;
    }

    if (g_if_down) set_up(g_if, 1);
    qp_net_rebinder_destroy(rb);
    printf("net_rebind_vm_test: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
