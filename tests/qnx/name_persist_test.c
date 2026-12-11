// SPDX-License-Identifier: MIT
/* name_persist_test.c - what really happens to a client's coid when the
 * server restarts, and the reconnect logic that handles it.
 *
 * NOTE: a coid obtained with name_open() does NOT survive a server restart.
 * The old connection goes stale; the correct design is detect-and-reconnect.
 *
 * Build:  qcc -Vgcc_ntox86_64 -O2 name_persist_test.c -o name_persist_test
 * Demo:   ./name_persist_test server &
 *         ./name_persist_test client &
 *         ls /dev/name/local/                # entry visible while server runs
 *         slay -s KILL name_persist_test_srv  (or kill -9 the server pid)
 *         ./name_persist_test server &       # restart
 *   Client prints STALE ..., then RECONNECTED after N ms, and continues.
 *
 * VM suite: ./name_persist_test selftest
 *   Forks a server, pings it, kills it with SIGKILL, checks the old coid is
 *   now stale, starts a new server and checks the client reconnects within
 *   RECONNECT_LIMIT_MS. Exit 0 pass, 1 fail, 2 setup error.
 */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include "qp_trace.h"

#define SVC_NAME   "qpulse_persist_test"
#define PING_TYPE  (_IO_MAX + 1)
#define RECONNECT_LIMIT_MS 2000u

typedef struct { uint16_t type; uint16_t pad; uint32_t seq; } ping_t;

static uint64_t now_ms(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int run_server(void)
{
    name_attach_t *att = NULL;
    /* A killed predecessor's name can linger for a moment: retry briefly. */
    for (int i = 0; i < 100 && !(att = name_attach(NULL, SVC_NAME, 0)); i++)
        usleep(20000);
    if (!att) { perror("name_attach"); return 1; }
    printf("server up, registered '%s'\n", SVC_NAME);

    union { uint16_t type; struct _pulse pulse; ping_t ping; } m;
    for (;;) {
        rcvid_t rcvid = MsgReceive(att->chid, &m, sizeof m, NULL);
        if (rcvid == -1) { if (errno == EINTR) continue; break; }
        if (rcvid == 0) {                              /* pulse */
            if (m.pulse.code == _PULSE_CODE_DISCONNECT)
                ConnectDetach(m.pulse.scoid);
            continue;
        }
        if (m.type == _IO_CONNECT) { MsgReply(rcvid, EOK, NULL, 0); continue; }
        if (m.type == PING_TYPE)   { MsgReply(rcvid, EOK, &m.ping, sizeof m.ping); continue; }
        MsgError(rcvid, ENOSYS);
    }
    name_detach(att, 0);
    return 0;
}

static int connect_with_retry(unsigned *attempts)
{
    int coid;
    while ((coid = name_open(SVC_NAME, 0)) == -1) {
        (*attempts)++;
        QP_TRACE(QP_EV_RECONNECT, *attempts, 0);
        usleep(20000);                                  /* 20 ms backoff */
    }
    return coid;
}

static int run_client(void)
{
    unsigned attempts = 0;
    int coid = connect_with_retry(&attempts);
    printf("client connected, coid=%d\n", coid);

    for (uint32_t seq = 1;; seq++) {
        ping_t req = { PING_TYPE, 0, seq }, rep;
        if (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) == -1) {
            int e = errno;
            uint64_t t0 = now_ms();
            printf("STALE coid=%d errno=%d (%s) at seq=%u\n", coid, e, strerror(e), seq);
            name_close(coid);
            attempts = 0;
            coid = connect_with_retry(&attempts);
            printf("RECONNECTED after %llu ms (%u retries), new coid=%d\n",
                   (unsigned long long)(now_ms() - t0), attempts, coid);
            continue;
        }
        if (seq % 10 == 0) printf("ok seq=%u\n", rep.seq);
        usleep(100000);
    }
    return 0; /* not reached */
}

static int ping(int coid, uint32_t seq)
{
    ping_t req = { PING_TYPE, 0, seq }, rep;
    if (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) == -1) return -errno;
    return rep.seq == seq ? 0 : -EBADMSG;
}

static pid_t spawn_server(void)
{
    pid_t pid = fork();
    if (pid == 0) _exit(run_server());
    return pid;
}

static int connect_within(unsigned limit_ms, unsigned *attempts)
{
    uint64_t t0 = now_ms();
    int coid;
    while ((coid = name_open(SVC_NAME, 0)) == -1) {
        (*attempts)++;
        QP_TRACE(QP_EV_RECONNECT, *attempts, 0);
        if (now_ms() - t0 > limit_ms) return -1;
        usleep(20000);
    }
    return coid;
}

static int run_selftest(void)
{
    int failures = 0;
    unsigned attempts = 0;
    pid_t srv = spawn_server();
    if (srv < 0) { perror("fork"); return 2; }
    int coid = connect_within(RECONNECT_LIMIT_MS, &attempts);
    if (coid < 0) { puts("FAIL: first server never appeared"); kill(srv, SIGKILL); return 2; }
    for (uint32_t s = 1; s <= 5; s++)
        if (ping(coid, s) != 0) { printf("FAIL: ping %u before restart\n", s); failures++; }

    kill(srv, SIGKILL);
    waitpid(srv, NULL, 0);
    int rc = ping(coid, 6);
    printf("old coid=%d after server kill -9: %s\n", coid, rc == 0 ? "STILL WORKS" : strerror(-rc));
    if (rc == 0) { puts("FAIL: a coid to a dead server should be stale"); failures++; }
    name_close(coid);

    uint64_t t0 = now_ms();
    srv = spawn_server();
    attempts = 0;
    coid = connect_within(RECONNECT_LIMIT_MS, &attempts);
    if (coid < 0 || ping(coid, 7) != 0) {
        printf("FAIL: no reconnect within %u ms\n", RECONNECT_LIMIT_MS);
        failures++;
    } else {
        printf("RECONNECTED after %llu ms (%u retries), new coid=%d\n",
               (unsigned long long)(now_ms() - t0), attempts, coid);
        name_close(coid);
    }
    kill(srv, SIGKILL);
    waitpid(srv, NULL, 0);
    printf("name_persist_test: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "selftest") == 0) return run_selftest();
    if (argc == 2 && strcmp(argv[1], "server") == 0) return run_server();
    if (argc == 2 && strcmp(argv[1], "client") == 0) return run_client();
    fprintf(stderr, "usage: %s server|client|selftest\n", argv[0]);
    return 2;
}
