// SPDX-License-Identifier: MIT
/*
 * supervisor_test.c - QNX VM test: every sensor fault must drive the safety
 * supervisor to SAFE_STATE within its deadline, and the reaction (STOP) must
 * actually stop the data.
 *
 * Needs sensor_resmgr running (it creates /dev/sensor0). For each fault in
 * docs/sensor-faults.md, `trials` times:
 *   1. clear faults, START, run 2 s healthy (calibration) -> must stay NORMAL
 *   2. inject the fault with write("FAULT=<name>") and note the time
 *   3. feed frames to the supervisor until SAFE_STATE
 *      -> detection latency = SAFE_STATE time - injection time
 *      -> must be <= the fault's deadline, with the expected cause
 *   4. send STOP (the reaction) and check no frame arrives for 5 periods
 * A 3 s healthy baseline first must stay out of SAFE_STATE.
 *
 * Prints p50/p99/max detection latency per fault in microseconds. VM timings
 * are not real-time evidence; pass/fail against the deadlines is the result.
 *
 * Usage: supervisor_test [trials (default 3)] [rate_hz (default 50)]
 * Exit:  0 pass, 1 fail, 77 skipped (no /dev/sensor0).
 */
#if !defined(__QNXNTO__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "qpulse/ipc_contract.h"
#include "sensor_fault.h"
#include "sensor_link.h"
#include "supervisor.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_TRIALS 50
#define S(x) ((uint64_t)((x) * 1e9))

static int failures;

static int cmd(sensor_link_t *l, const char *c)
{
    const int rc = sensor_link_command(l, c);
    if (rc != 0) {
        printf("  FAIL command %s: %s\n", c, strerror(-rc));
        failures++;
    }
    return rc;
}

static void sleep_ns(uint64_t ns)
{
    struct timespec ts = {(time_t)(ns / 1000000000u), (long)(ns % 1000000000u)};
    while (nanosleep(&ts, &ts) == -1 && errno == EINTR) {
    }
}

static int cmp_u64(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static double pct_us(uint64_t *v, size_t n, double p)
{
    if (n == 0) return 0;
    qsort(v, n, sizeof *v, cmp_u64);
    return (double)v[(size_t)(p * (double)(n - 1) + 0.5)] / 1e3;
}

/* Healthy stream for `secs`; returns the worst state seen. */
static sup_state_t healthy(sensor_link_t *l, sup_t *s, double secs, unsigned *warnings)
{
    sup_state_t worst = SUP_NORMAL;
    const uint64_t until = sensor_now_ns() + S(secs);
    while (sensor_now_ns() < until) {
        const sup_state_t before = s->state;
        sup_pump(l, s, until, SUP_WARNING, NULL, NULL, NULL);
        if (s->state > worst) worst = s->state;
        if (s->state == SUP_WARNING) {
            if (before != SUP_WARNING && warnings) {
                (*warnings)++;
                printf("    note: WARNING (%s) during healthy run\n", sup_cause_name(s->cause));
            }
            /* Ride out a transient warning; only SAFE_STATE is a failure. */
            sup_pump(l, s, until, SUP_SAFE_STATE, NULL, NULL, NULL);
            if (s->state > worst) worst = s->state;
            if (s->state == SUP_SAFE_STATE) break;
        }
    }
    return worst;
}

int main(int argc, char **argv)
{
    int trials = argc > 1 ? atoi(argv[1]) : 3;
    const long rate = argc > 2 ? strtol(argv[2], NULL, 10) : 50;
    if (trials < 1 || trials > MAX_TRIALS || rate < 1 || rate > 1000) {
        fprintf(stderr, "usage: %s [trials 1-%d] [rate_hz 1-1000]\n", argv[0], MAX_TRIALS);
        return 2;
    }

    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = QP_PRIO_SUPERVISOR;
    const int rt = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);

    int err = 0;
    sensor_link_t *l = sensor_link_open(NULL, QP_PRIO_SUPERVISOR, &err);
    if (!l) {
        printf("supervisor_test: SKIPPED (open %s: %s; is sensor_resmgr running?)\n", DCMD_DEVICE_PATH,
               strerror(err));
        return 77;
    }
    printf("supervisor_test: %d trials per fault at %ld Hz, RT %s\n", trials, rate,
           rt == 0 && sensor_link_rt_applied(l) ? "applied" : "NOT applied (timings meaningless)");

    char buf[32];
    snprintf(buf, sizeof buf, "RATE=%ld", rate);
    cmd(l, "FAULT=none");
    cmd(l, buf);
    cmd(l, "START");

    sup_config_t cfg;
    sup_config_default(&cfg, (uint32_t)rate);
    sup_t sup;

    /* ---- baseline: no fault, no SAFE_STATE ---- */
    unsigned warnings = 0;
    sup_init(&sup, &cfg);
    sensor_link_flush(l);
    const sup_state_t base = healthy(l, &sup, 3.0, &warnings);
    printf("  baseline 3 s healthy: %s, %u warnings, %llu frames\n", sup_state_name(base), warnings,
           (unsigned long long)sup.frames);
    if (base == SUP_SAFE_STATE) {
        printf("  FAIL baseline reached SAFE_STATE (%s)\n", sup_cause_name(sup.cause));
        failures++;
    }
    if (sup.frames < (uint64_t)rate * 2) {
        printf("  FAIL baseline got only %llu frames in 3 s\n", (unsigned long long)sup.frames);
        failures++;
    }

    printf("  %-10s %3s %10s %10s %10s %10s  %s\n", "fault", "n", "p50 us", "p99 us", "max us", "deadline", "result");
    for (int fault = 1; fault < SENSOR_FAULT_COUNT; fault++) {
        const char *name = sensor_fault_name((sensor_fault_t)fault);
        const uint64_t deadline = sup_fault_deadline_ns(&cfg, (sensor_fault_t)fault);
        const sup_cause_t want = sup_expected_cause((sensor_fault_t)fault);
        uint64_t lat[MAX_TRIALS];
        size_t n = 0;
        int fault_failures = 0;

        for (int t = 0; t < trials; t++) {
            cmd(l, "FAULT=none");
            cmd(l, "START");
            sleep_ns(cfg.period_ns * 2);
            sensor_link_flush(l);
            sup_init(&sup, &cfg);

            const sup_state_t warm = healthy(l, &sup, 2.0, NULL);
            if (warm != SUP_NORMAL || sup.state != SUP_NORMAL) {
                /* One retry: a VM hiccup during warm-up is not the fault under test. */
                sup_init(&sup, &cfg);
                if (healthy(l, &sup, 2.0, NULL) == SUP_SAFE_STATE || sup.state != SUP_NORMAL) {
                    printf("  FAIL %s trial %d: not NORMAL before injection (%s, %s)\n", name, t,
                           sup_state_name(sup.state), sup_cause_name(sup.cause));
                    fault_failures++;
                    continue;
                }
            }

            snprintf(buf, sizeof buf, "FAULT=%s", name);
            const uint64_t t_inj = sensor_now_ns();
            if (cmd(l, buf) != 0) {
                fault_failures++;
                continue;
            }
            sup_pump(l, &sup, t_inj + 3 * deadline, SUP_SAFE_STATE, NULL, NULL, NULL);
            if (sup.state != SUP_SAFE_STATE) {
                printf("  FAIL %s trial %d: no SAFE_STATE within %.0f ms (state %s)\n", name, t,
                       3 * deadline / 1e6, sup_state_name(sup.state));
                fault_failures++;
                continue;
            }
            const uint64_t latency = sup.safe_at_ns > t_inj ? sup.safe_at_ns - t_inj : 0;
            lat[n++] = latency;
            if (sup.cause != want) {
                printf("  FAIL %s trial %d: cause %s, want %s\n", name, t, sup_cause_name(sup.cause),
                       sup_cause_name(want));
                fault_failures++;
            }
            if (latency > deadline) {
                printf("  FAIL %s trial %d: detected after %.1f ms, deadline %.1f ms\n", name, t, latency / 1e6,
                       deadline / 1e6);
                fault_failures++;
            }

            /* Reaction: STOP must stop the data. */
            cmd(l, "STOP");
            sleep_ns(cfg.period_ns * 2); /* a frame already in flight may still land */
            sensor_link_flush(l);
            sensor_frame_t f;
            if (sensor_link_next(l, sensor_now_ns() + 5 * cfg.period_ns, &f, NULL) == 1) {
                printf("  FAIL %s trial %d: frames still arrive after STOP\n", name, t);
                fault_failures++;
            }
        }

        double p50 = pct_us(lat, n, 0.5), p99 = pct_us(lat, n, 0.99), mx = pct_us(lat, n, 1.0);
        printf("  %-10s %3zu %10.0f %10.0f %10.0f %10.0f  %s\n", name, n, p50, p99, mx, deadline / 1e3,
               fault_failures ? "FAIL" : "PASS");
        failures += fault_failures;
    }

    cmd(l, "FAULT=none");
    cmd(l, "START");
    printf("supervisor_test: queue drops %llu, device reconnects %u\n",
           (unsigned long long)sensor_link_dropped(l), sensor_link_reopens(l));
    sensor_link_close(l);
    printf("supervisor_test: %s (measured in a QEMU VM: latencies are not real-time evidence)\n",
           failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
