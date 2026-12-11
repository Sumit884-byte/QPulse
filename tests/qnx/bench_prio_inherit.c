// SPDX-License-Identifier: MIT
/* bench_prio_inherit.c - priority inversion with and without inheritance.
 *
 * Classic scenario, all pinned to ONE CPU:
 *   L (prio 10) takes the mutex and starts a ~2 ms critical section
 *   M (prio 40) is a CPU hog (~50 ms) that preempts L
 *   H (prio 50) then needs the mutex
 *
 * PTHREAD_PRIO_NONE    : H waits for M's whole run -> large inversion
 * PTHREAD_PRIO_INHERIT : L is boosted to 50, finishes its critical section,
 *                        H waits only ~ the rest of that critical section.
 *
 * Build:  qcc -Vgcc_ntox86_64 -O2 bench_prio_inherit.c -o bench_prio_inherit
 * Run:    ./bench_prio_inherit      (run as root so SCHED_FIFO is allowed)
 *
 * Every thread pins itself to CPU 0: on QNX a runmask set with
 * _NTO_TCTL_RUNMASK applies to the calling thread only and is not inherited,
 * so pinning only main() would let L and M run on different CPUs of a
 * 2-vCPU VM and hide the inversion.
 * Exit: 0 pass, 1 fail, 77 skipped (PTHREAD_PRIO_NONE not supported).
 */
#include <stdio.h>
#include <stdint.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#define CS_US      2000     /* critical section length (CPU time)  */
#define M_US       50000    /* medium-priority hog (CPU time)      */
#define MARGIN_US  1500     /* allowed extra wait with inheritance (VM jitter) */

static pthread_mutex_t mtx;
static volatile int    l_has_lock;
static uint64_t        cps, h_wait_cycles;
static unsigned long   iters_per_us;
static volatile unsigned long sink;

static void set_prio(int p)
{
    struct sched_param sp = { .sched_priority = p };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static void pin_cpu0(void)
{
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)1) == -1)
        perror("ThreadCtl(_NTO_TCTL_RUNMASK)");
}

/* Burn CPU by iteration count, NOT wall clock, so preemption time is not
 * counted as work done. */
static void burn(unsigned long us)
{
    unsigned long n = us * iters_per_us;
    for (unsigned long i = 0; i < n; i++) sink += i;
}

static void calibrate(void)
{
    const unsigned long probe = 5000000UL;
    uint64_t t0 = ClockCycles();
    for (unsigned long i = 0; i < probe; i++) sink += i;
    double us = (double)(ClockCycles() - t0) * 1e6 / (double)cps;
    iters_per_us = (unsigned long)((double)probe / us);
    if (iters_per_us == 0) iters_per_us = 1;
}

static void *low(void *a)  { (void)a; pin_cpu0(); set_prio(10);
    pthread_mutex_lock(&mtx); l_has_lock = 1; burn(CS_US);
    pthread_mutex_unlock(&mtx); return NULL; }

static void *med(void *a)  { (void)a; pin_cpu0(); set_prio(40); burn(M_US); return NULL; }

static void *high(void *a) { (void)a; pin_cpu0(); set_prio(50);
    uint64_t t0 = ClockCycles();
    pthread_mutex_lock(&mtx);
    h_wait_cycles = ClockCycles() - t0;
    pthread_mutex_unlock(&mtx); return NULL; }

static double run_case(int protocol)
{
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    if (pthread_mutexattr_setprotocol(&ma, protocol) != 0) {
        pthread_mutexattr_destroy(&ma);
        return -1.0;
    }
    pthread_mutex_init(&mtx, &ma);
    pthread_mutexattr_destroy(&ma);
    l_has_lock = 0;

    pthread_t tl, tm, th;
    pthread_create(&tl, NULL, low, NULL);
    while (!l_has_lock) delay(1);            /* main (prio 60) sleeps; L runs */
    pthread_create(&tm, NULL, med, NULL);
    pthread_create(&th, NULL, high, NULL);

    pthread_join(th, NULL);
    pthread_join(tm, NULL);
    pthread_join(tl, NULL);
    pthread_mutex_destroy(&mtx);
    return (double)h_wait_cycles * 1e6 / (double)cps;
}

int main(void)
{
    cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    pin_cpu0();                               /* one CPU: forces contention */
    set_prio(60);
    calibrate();

    double none    = run_case(PTHREAD_PRIO_NONE);
    double inherit = run_case(PTHREAD_PRIO_INHERIT);
    if (none < 0.0 || inherit < 0.0) {
        puts("RESULT: SKIPPED (mutex protocol not supported)");
        return 77;
    }

    printf("critical section = %d us, medium hog = %d us\n", CS_US, M_US);
    printf("H wait, PRIO_NONE    : %9.1f us  (inversion: waited behind M)\n", none);
    printf("H wait, PRIO_INHERIT : %9.1f us  (bound: ~CS + %d us)\n", inherit, MARGIN_US);
    /* Main proof: inheritance must be much shorter than no-inheritance.
     * Secondary: it must stay near the critical-section length. */
    int pass = inherit <= (CS_US + MARGIN_US) && none > inherit * 2.0;
    printf("RESULT: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
