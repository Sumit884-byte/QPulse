// SPDX-License-Identifier: MIT
/*
 * pulse_survival_test.c - QNX VM test: a subscriber's channel keeps working
 * after a pulse sender is killed with SIGKILL (kill -9).
 *
 * The parent owns a channel (the subscriber). Each round, a child process
 * connects to it, sends one pulse and kills itself with SIGKILL. The parent
 * confirms the child died by SIGKILL, then a second child sends the "next"
 * pulse, which the subscriber must receive.
 *
 * Required (exit 1 if not): after every sender death the subscriber still
 * receives the next pulse, with the right value, and nothing is duplicated.
 * Recorded (informational): whether the pulse queued by the killed sender
 * itself was still delivered after its death.
 *
 * Usage: pulse_survival_test [rounds (default 5)]
 * Exit:  0 pass, 1 fail, 2 setup error.
 */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "qp_trace.h"

#define CODE_DATA (_PULSE_CODE_MINAVAIL + 5)

static int chid;

static void sender(pid_t owner, int value, int die)
{
    int coid = ConnectAttach(0, owner, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) _exit(10);
    QP_TRACE(QP_EV_PULSE_SEND, value, CODE_DATA);
    if (MsgSendPulse(coid, -1, CODE_DATA, value) == -1) _exit(11);
    if (die) kill(getpid(), SIGKILL); /* kill -9 right after sending */
    _exit(0);
}

/* Receives pulses for up to timeout_ms; records which values arrived. */
static int drain(int seen[], int nvals, int timeout_ms)
{
    int got = 0;
    for (;;) {
        uint64_t ns = (uint64_t)timeout_ms * 1000000u;
        struct _pulse p;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &ns, NULL);
        if (MsgReceivePulse(chid, &p, sizeof p, NULL) == -1) {
            if (errno == ETIMEDOUT) return got;
            if (errno == EINTR) continue;
            perror("MsgReceivePulse");
            return -1;
        }
        if (p.code != CODE_DATA) continue; /* kernel pulses */
        int v = p.value.sival_int;
        QP_TRACE(QP_EV_PULSE_RECV, v, CODE_DATA);
        if (v >= 0 && v < nvals) seen[v]++;
        got++;
        timeout_ms = 50; /* after the first, only collect what is already queued */
    }
}

int main(int argc, char **argv)
{
    int rounds = argc > 1 ? atoi(argv[1]) : 5;
    if (rounds < 1 || rounds > 100) rounds = 5;

    chid = ChannelCreate(0); /* public: the senders are other processes */
    if (chid == -1) {
        perror("ChannelCreate (needs PROCMGR_AID_PUBLIC_CHANNEL; run as root)");
        return 2;
    }

    int failures = 0, queued_survived = 0;
    for (int r = 0; r < rounds; r++) {
        const int v_dead = 2 * r, v_next = 2 * r + 1;
        int seen[256] = {0};

        pid_t a = fork();
        if (a == 0) sender(getppid(), v_dead, 1);
        int st = 0;
        waitpid(a, &st, 0);
        if (!WIFSIGNALED(st) || WTERMSIG(st) != SIGKILL) {
            printf("  round %d: first sender did not die by SIGKILL (status %#x)\n", r, st);
            failures++;
            continue;
        }
        if (drain(seen, 256, 200) < 0) return 2; /* whatever the dead sender left */
        queued_survived += seen[v_dead] > 0;

        pid_t b = fork();
        if (b == 0) sender(getppid(), v_next, 0);
        waitpid(b, &st, 0);
        if (drain(seen, 256, 1000) < 0) return 2;

        const int ok = seen[v_next] == 1 && seen[v_dead] <= 1;
        printf("  round %d: sender %d killed (-9); its own pulse %s; next pulse %s%s\n", r, (int)a,
               seen[v_dead] ? "delivered" : "dropped", seen[v_next] ? "received" : "MISSING",
               seen[v_next] > 1 || seen[v_dead] > 1 ? " (DUPLICATE)" : "");
        if (!ok) failures++;
    }

    printf("STILL READY: subscriber channel %s after %d sender deaths\n", failures ? "FAILED" : "kept working",
           rounds);
    printf("info: pulse queued by the killed sender delivered in %d/%d rounds\n", queued_survived, rounds);
    printf("pulse_survival_test: %s\n", failures ? "FAIL" : "PASS");
    ChannelDestroy(chid);
    return failures ? 1 : 0;
}
