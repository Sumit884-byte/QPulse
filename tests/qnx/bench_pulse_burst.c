// SPDX-License-Identifier: MIT
/* bench_pulse_burst.c - 100-pulse burst with an intentional 5 ms stall.
 *
 * Sender (prio 30) fires 100 pulses back to back, pausing 5 ms before pulse
 * #50. The receiver (prio 20) runs on the SAME CPU, so the burst queues in
 * the kernel until the sender yields. We count lost, duplicate and late
 * pulses (late = receive - send > LATE_US).
 *
 * Build:  qcc -Vgcc_ntox86_64 -O2 bench_pulse_burst.c -o bench_pulse_burst
 * Run:    ./bench_pulse_burst
 * Trace:  tracelogger -s 5 -f /tmp/qpulse.kev &   (then run the bench)
 */
#include <stdio.h>
#include <stdint.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include "qp_trace.h"

#define N_PULSES        100
#define DELAY_AT        50
#define BURST_DELAY_US  5000
#define LATE_US         2000
#define PULSE_DATA      (_PULSE_CODE_MINAVAIL + 2)
#define PULSE_DONE      (_PULSE_CODE_MINAVAIL + 3)

static int      g_chid;
static uint64_t g_cps;
static uint64_t t_send[N_PULSES], t_recv[N_PULSES];
static int      seen[N_PULSES];
static int      dup_cnt, bad_cnt;

static void set_prio(int prio)
{
    struct sched_param sp = { .sched_priority = prio };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static void *rx_thread(void *arg)
{
    (void)arg;
    set_prio(20);
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)1); /* same CPU as sender */

    struct _pulse p;
    for (;;) {
        if (MsgReceivePulse(g_chid, &p, sizeof p, NULL) == -1) {
            if (errno == EINTR) continue;
            break;
        }
        if (p.code == PULSE_DONE) break;
        if (p.code != PULSE_DATA) continue;

        int v = p.value.sival_int;
        if (v < 0 || v >= N_PULSES) { bad_cnt++; continue; }
        QP_TRACE(QP_EV_PULSE_RECV, v, 0);
        if (seen[v]) dup_cnt++;
        else { seen[v] = 1; t_recv[v] = ClockCycles(); }
    }
    return NULL;
}

int main(void)
{
    g_cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)1);

    g_chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, g_chid, _NTO_SIDE_CHANNEL, 0);
    if (g_chid == -1 || coid == -1) { perror("channel"); return 2; }

    pthread_t th;
    pthread_create(&th, NULL, rx_thread, NULL);
    set_prio(30);

    for (int i = 0; i < N_PULSES; i++) {
        if (i == DELAY_AT) usleep(BURST_DELAY_US);
        t_send[i] = ClockCycles();
        QP_TRACE(QP_EV_PULSE_SEND, i, 0);
        if (MsgSendPulse(coid, -1, PULSE_DATA, i) == -1) perror("MsgSendPulse");
    }

    usleep(50000);                       /* let the receiver drain */
    MsgSendPulse(coid, -1, PULSE_DONE, 0);
    pthread_join(th, NULL);

    int lost = 0, late = 0;
    double max_us = 0.0;
    for (int i = 0; i < N_PULSES; i++) {
        if (!seen[i]) { lost++; continue; }
        double us = (double)(t_recv[i] - t_send[i]) * 1e6 / (double)g_cps;
        if (us > max_us) max_us = us;
        if (us > LATE_US) late++;
    }

    printf("sent=%d received=%d lost=%d duplicate=%d out_of_range=%d late(>%dus)=%d max_latency=%.1fus\n",
           N_PULSES, N_PULSES - lost, lost, dup_cnt, bad_cnt, LATE_US, late, max_us);
    printf("RESULT: %s\n", (lost == 0 && dup_cnt == 0 && bad_cnt == 0) ? "PASS" : "FAIL");
    return (lost == 0 && dup_cnt == 0 && bad_cnt == 0) ? 0 : 1;
}
