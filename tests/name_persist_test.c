/* name_persist_test.c - what really happens to a client's coid when the
 * server restarts, and the reconnect logic that handles it.
 *
 * NOTE: a coid obtained with name_open() does NOT survive a server restart.
 * The old connection goes stale; the correct design is detect-and-reconnect.
 *
 * Modes:
 *   auto    Non-interactive pass/fail test for the VM suite. Forks a server,
 *           pings it, kill -9s it, restarts it, and checks the client
 *           detected the stale coid and reconnected. Prints RESULT: PASS/FAIL
 *           and exits 0 / 1. Has hard deadlines, so it never hangs.
 *   server  Run just the server (manual demo).
 *   client  Run just the client loop (manual demo, prints STALE/RECONNECTED).
 *
 * Build:  qcc -Vgcc_ntox86_64 -O2 name_persist_test.c -o name_persist_test
 * Run:    ./name_persist_test auto
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include "../include/qp_trace.h"

#define SVC_NAME               "qpulse_persist_test"
#define PING_TYPE              (_IO_MAX + 1)
#define PINGS_BEFORE_KILL      5
#define PINGS_AFTER_RECONNECT  5
#define CONNECT_DEADLINE_MS    5000     /* max time to (re)connect        */
#define TOTAL_DEADLINE_MS      20000    /* whole auto test must end by    */

typedef struct { uint16_t type; uint16_t pad; uint32_t seq; } ping_t;

static uint64_t now_ms(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int run_server(void)
{
    name_attach_t *att = name_attach(NULL, SVC_NAME, 0);
    if (!att) { perror("name_attach"); return 1; }
    printf("server up, registered '%s'\n", SVC_NAME);
    fflush(stdout);

    union { uint16_t type; struct _pulse pulse; ping_t ping; } m;
    for (;;) {
        int rcvid = MsgReceive(att->chid, &m, sizeof m, NULL);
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

/* Returns a coid, or -1 if deadline_ms (0 = wait forever) passes first. */
static int connect_with_retry(unsigned *attempts, uint64_t deadline_ms)
{
    uint64_t t0 = now_ms();
    int coid;
    while ((coid = name_open(SVC_NAME, 0)) == -1) {
        (*attempts)++;
        QP_TRACE(QP_EV_RECONNECT, *attempts, 0);
        if (deadline_ms && now_ms() - t0 > deadline_ms) return -1;
        usleep(20000);                                  /* 20 ms backoff */
    }
    return coid;
}

/* ---- manual client (demo) ---------------------------------------------- */
static int run_client(void)
{
    unsigned attempts = 0;
    int coid = connect_with_retry(&attempts, 0);
    printf("client connected, coid=%d\n", coid);

    for (uint32_t seq = 1;; seq++) {
        ping_t req = { PING_TYPE, 0, seq }, rep;
        if (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) == -1) {
            int e = errno;
            uint64_t t0 = now_ms();
            printf("STALE coid=%d errno=%d (%s) at seq=%u\n", coid, e, strerror(e), seq);
            name_close(coid);
            attempts = 0;
            coid = connect_with_retry(&attempts, 0);
            printf("RECONNECTED after %llu ms (%u retries), new coid=%d\n",
                   (unsigned long long)(now_ms() - t0), attempts, coid);
            continue;
        }
        if (seq % 10 == 0) printf("ok seq=%u\n", rep.seq);
        usleep(100000);
    }
    return 0;   /* not reached */
}

/* ---- automatic pass/fail test ------------------------------------------ */
static pid_t spawn_server(void)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) _exit(run_server());
    return pid;
}

static void reap(pid_t pid)
{
    if (pid > 0) { kill(pid, SIGKILL); waitpid(pid, NULL, 0); }
}

static int run_auto(void)
{
    uint64_t t_begin = now_ms();
    pid_t srv = spawn_server();
    if (srv < 0) { perror("fork"); printf("RESULT: FAIL\n"); return 1; }

    unsigned attempts = 0;
    int coid = connect_with_retry(&attempts, CONNECT_DEADLINE_MS);
    if (coid == -1) {
        printf("FAIL: could not connect to server at start\n");
        reap(srv); printf("RESULT: FAIL\n"); return 1;
    }

    int ok_before = 0, ok_after = 0, stale_seen = 0, reconnects = 0;
    int killed = 0;
    uint64_t reconnect_ms = 0;
    uint32_t seq = 0;

    while (ok_after < PINGS_AFTER_RECONNECT) {
        if (now_ms() - t_begin > TOTAL_DEADLINE_MS) {
            printf("FAIL: total deadline exceeded\n");
            break;
        }
        if (!killed && ok_before >= PINGS_BEFORE_KILL) {
            printf("killing server (kill -9) after %d good pings\n", ok_before);
            reap(srv);
            killed = 1;
            srv = spawn_server();                 /* restart immediately */
        }

        ping_t req = { PING_TYPE, 0, ++seq }, rep;
        if (MsgSend(coid, &req, sizeof req, &rep, sizeof rep) == -1) {
            int e = errno;
            uint64_t t0 = now_ms();
            stale_seen++;
            printf("STALE coid=%d errno=%d (%s) at seq=%u\n", coid, e, strerror(e), seq);
            name_close(coid);
            attempts = 0;
            coid = connect_with_retry(&attempts, CONNECT_DEADLINE_MS);
            if (coid == -1) { printf("FAIL: reconnect timed out\n"); break; }
            reconnect_ms = now_ms() - t0;
            reconnects++;
            printf("RECONNECTED after %llu ms (%u retries), new coid=%d\n",
                   (unsigned long long)reconnect_ms, attempts, coid);
            continue;
        }
        if (rep.seq != seq) { printf("FAIL: bad reply seq %u != %u\n", rep.seq, seq); break; }
        if (killed) ok_after++; else ok_before++;
        usleep(20000);
    }

    if (coid != -1) name_close(coid);
    reap(srv);

    int pass = (ok_before >= PINGS_BEFORE_KILL) && killed &&
               stale_seen >= 1 && reconnects >= 1 &&
               ok_after >= PINGS_AFTER_RECONNECT;
    printf("ok_before=%d stale=%d reconnects=%d ok_after=%d last_reconnect=%llu ms\n",
           ok_before, stale_seen, reconnects, ok_after,
           (unsigned long long)reconnect_ms);
    printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "auto") == 0)   return run_auto();
    if (argc == 2 && strcmp(argv[1], "server") == 0) return run_server();
    if (argc == 2 && strcmp(argv[1], "client") == 0) return run_client();
    fprintf(stderr, "usage: %s auto|server|client\n", argv[0]);
    return 2;
}
