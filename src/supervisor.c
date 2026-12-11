// SPDX-License-Identifier: MIT
/*
 * supervisor.c - QPulse safety supervisor daemon for /dev/sensor0.
 *
 * Reads every frame from the sensor resource manager and checks it against
 * the fault rules in docs/sensor-faults.md: dropout, stale/repeated frames,
 * sequence gaps, stuck output, saturation, noise bursts, bias drift and
 * timing jitter. Drives NORMAL -> WARNING -> SAFE_STATE. On SAFE_STATE it
 * writes STOP to /dev/sensor0 (the safe reaction for this demo pipeline:
 * no more data flows on to consumers) and logs the detection latency.
 *
 * Usage: supervisor [rate_hz] [--device PATH] [--exit-on-safe] [--duration S]
 *   rate_hz          nominal rate; also written to the device (default 50)
 *   --exit-on-safe   exit with status 3 once SAFE_STATE is reached
 *   --duration S     stop after S seconds (default: until SIGINT/SIGTERM)
 *
 * Exit: 0 stopped while not in SAFE_STATE, 3 SAFE_STATE reached, 1 error, 2 usage.
 *
 * Runs at QP_PRIO_SUPERVISOR (55), above every other QPulse thread, so a
 * busy pipeline cannot delay fault detection. Needs root on QNX for that.
 */
#if !defined(__QNXNTO__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "qpulse/ipc_contract.h" /* QP_PRIO_SUPERVISOR */
#include "sensor_link.h"
#include "supervisor.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile sig_atomic_t stop_requested;

static void on_signal(int signo)
{
    (void)signo;
    stop_requested = 1;
}

typedef struct {
    uint64_t t0;
    sensor_link_t *link;
} log_ctx_t;

static void on_change(const sup_t *s, sup_state_t from, uint64_t now_ns, void *arg)
{
    log_ctx_t *ctx = arg;
    printf("[%10.3f s] %s -> %s (cause: %s, frames %llu)\n", (double)(now_ns - ctx->t0) * 1e-9,
           sup_state_name(from), sup_state_name(s->state), sup_cause_name(s->cause),
           (unsigned long long)s->frames);
    if (s->state == SUP_SAFE_STATE) {
        const int rc = sensor_link_command(ctx->link, "STOP");
        const uint64_t since_good = s->safe_at_ns > s->last_good_ns ? s->safe_at_ns - s->last_good_ns : 0;
        printf("SAFE_STATE cause=%s detection_latency_us=%.1f (since last healthy frame) "
               "reaction=STOP %s\n",
               sup_cause_name(s->cause), (double)since_good / 1e3, rc == 0 ? "sent" : strerror(-rc));
    }
    fflush(stdout);
}

static void usage(const char *prog)
{
    fprintf(stderr, "usage: %s [rate_hz 1-1000] [--device PATH] [--exit-on-safe] [--duration S]\n", prog);
}

int main(int argc, char **argv)
{
    long rate = 50;
    const char *device = NULL;
    int exit_on_safe = 0;
    double duration_s = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--device") == 0 && i + 1 < argc) {
            device = argv[++i];
        } else if (strcmp(argv[i], "--exit-on-safe") == 0) {
            exit_on_safe = 1;
        } else if (strcmp(argv[i], "--duration") == 0 && i + 1 < argc) {
            duration_s = strtod(argv[++i], NULL);
        } else {
            char *end;
            rate = strtol(argv[i], &end, 10);
            if (end == argv[i] || *end != '\0' || rate < 1 || rate > 1000) {
                usage(argv[0]);
                return 2;
            }
        }
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    struct sched_param sp;
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = QP_PRIO_SUPERVISOR;
    const int rt = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rt != 0)
        fprintf(stderr, "supervisor: running without SCHED_FIFO %d (%s); timings are not RT\n",
                QP_PRIO_SUPERVISOR, strerror(rt));

    int err = 0;
    sensor_link_t *link = sensor_link_open(device, QP_PRIO_SUPERVISOR, &err);
    if (!link) {
        fprintf(stderr, "supervisor: open %s: %s\n", device ? device : DCMD_DEVICE_PATH, strerror(err));
        return 1;
    }
    char cmd[32];
    snprintf(cmd, sizeof cmd, "RATE=%ld", rate);
    if ((err = sensor_link_command(link, cmd)) != 0)
        fprintf(stderr, "supervisor: %s: %s\n", cmd, strerror(-err));

    sup_config_t cfg;
    sup_config_default(&cfg, (uint32_t)rate);
    sup_t sup;
    sup_init(&sup, &cfg);

    log_ctx_t ctx = {sensor_now_ns(), link};
    printf("supervisor: watching %s at %ld Hz, priority %d%s\n", device ? device : DCMD_DEVICE_PATH, rate,
           QP_PRIO_SUPERVISOR, rt == 0 ? "" : " (not applied)");
    printf("supervisor: deadlines ms: stuck %.0f drift %.0f noise %.0f saturation %.0f dropout %.0f jitter %.0f\n",
           sup_fault_deadline_ns(&cfg, SENSOR_FAULT_STUCK) / 1e6, sup_fault_deadline_ns(&cfg, SENSOR_FAULT_DRIFT) / 1e6,
           sup_fault_deadline_ns(&cfg, SENSOR_FAULT_NOISE) / 1e6,
           sup_fault_deadline_ns(&cfg, SENSOR_FAULT_SATURATION) / 1e6,
           sup_fault_deadline_ns(&cfg, SENSOR_FAULT_DROPOUT) / 1e6,
           sup_fault_deadline_ns(&cfg, SENSOR_FAULT_JITTER) / 1e6);
    fflush(stdout);

    const uint64_t until = duration_s > 0 ? ctx.t0 + (uint64_t)(duration_s * 1e9) : UINT64_MAX;
    sup_pump(link, &sup, until, SUP_SAFE_STATE, &stop_requested, on_change, &ctx);
    if (sup.state == SUP_SAFE_STATE && !exit_on_safe) {
        /* Stay up and latched: an operator (or the test) decides what comes next. */
        sup_pump(link, &sup, until, SUP_SAFE_STATE + 1, &stop_requested, NULL, NULL);
    }

    printf("supervisor: exiting in %s, %llu frames, %llu queue drops, %u reconnects\n",
           sup_state_name(sup.state), (unsigned long long)sup.frames,
           (unsigned long long)sensor_link_dropped(link), sensor_link_reopens(link));
    const int code = sup.state == SUP_SAFE_STATE ? 3 : 0;
    sensor_link_close(link);
    return code;
}
