// SPDX-License-Identifier: MIT
/*
 * test_supervisor.c - host test of the safety supervisor against the same
 * signal model and fault injector that sensor_resmgr uses, in simulated time.
 *
 *  1. No false alarms: long healthy runs at 10..1000 Hz, with producer timing
 *     jitter of 2% of the period, never leave NORMAL.
 *  2. Every injected fault reaches SAFE_STATE, with the expected cause,
 *     within its deadline (sup_fault_deadline_ns), over many seeds and
 *     injection phases. Prints p50/p99/max detection latency per fault.
 *  3. Consumer-side faults: lost frames (sequence gaps) and replayed frames.
 *  4. SAFE_STATE is latched until sup_reset().
 *
 * Timings here are simulated, so they show the logic's detection bound, not
 * QNX scheduling. The QNX VM test (tests/qnx/supervisor_test.c) measures the
 * real path. Exit 0 = pass.
 */
#include "imu_model.h"
#include "sensor_fault.h"
#include "supervisor.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS(x) ((uint64_t)(x) * UINT64_C(1000000))
#define ARRIVAL_DELAY_NS UINT64_C(50000) /* reader wake-up after capture */

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
            failures++;                                     \
        }                                                   \
    } while (0)

/* A simulated /dev/sensor0 + supervisor reading every frame. */
typedef struct {
    uint32_t rate;
    uint64_t T;
    imu_model_t imu;
    sensor_fault_state_t fs;
    sup_t sup;
    uint64_t tick;      /* producer tick index      */
    uint64_t seq;
    uint64_t rng;
    double jitter_frac; /* producer timing jitter, fraction of T (sigma) */
    uint64_t phase_ns;
} sim_t;

static void sim_init(sim_t *s, uint32_t rate, uint64_t seed, double jitter_frac)
{
    memset(s, 0, sizeof *s);
    s->rate = rate;
    s->T = UINT64_C(1000000000) / rate;
    imu_model_init(&s->imu, seed * 7919 + 1);
    sensor_fault_init(&s->fs, seed * 104729 + 3);
    sup_config_t cfg;
    sup_config_default(&cfg, rate);
    sup_init(&s->sup, &cfg);
    s->rng = seed * 2654435761u + 11;
    s->jitter_frac = jitter_frac;
    s->phase_ns = MS(1000); /* start the clock at 1 s */
}

static uint64_t tick_time(const sim_t *s, uint64_t k) { return s->phase_ns + k * s->T; }

/* Advance the producer by one tick; feeds the supervisor (and dropout ticks
 * at the deadlines in between). Returns the supervisor state. */
static sup_state_t sim_step(sim_t *s)
{
    const uint64_t nominal = tick_time(s, s->tick++);
    int spare_flag = 0;
    double spare = 0;
    double j = s->jitter_frac > 0 ? imu_rand_normal(&s->rng, &spare_flag, &spare) * s->jitter_frac * (double)s->T : 0;
    if (j > 0.3 * (double)s->T) j = 0.3 * (double)s->T;
    if (j < -0.3 * (double)s->T) j = -0.3 * (double)s->T;
    const uint64_t t_cap = (uint64_t)((int64_t)nominal + (int64_t)j);
    const double t_s = (double)t_cap * 1e-9;

    sensor_frame_t f;
    memset(&f, 0, sizeof f);
    imu_model_sample(&s->imu, t_s, &f);
    f.status_flags = STATUS_ACQUIRING;
    const int emitted = sensor_fault_apply(&s->fs, t_s, &f);

    /* Supervisor ticks due before this frame (or before the next tick). */
    const uint64_t horizon = emitted ? t_cap + ARRIVAL_DELAY_NS : tick_time(s, s->tick);
    for (;;) {
        const uint64_t dl = sup_next_deadline_ns(&s->sup);
        if (dl >= horizon || s->sup.state == SUP_SAFE_STATE) break;
        sup_on_tick(&s->sup, dl);
    }
    if (!emitted) {
        sup_on_tick(&s->sup, horizon);
        return s->sup.state;
    }
    f.sequence_id = ++s->seq;
    f.timestamp_cycles = t_cap;
    return sup_on_frame(&s->sup, &f, t_cap, t_cap + ARRIVAL_DELAY_NS);
}

static int cmp_u64(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static uint64_t pct(uint64_t *v, size_t n, double p)
{
    qsort(v, n, sizeof *v, cmp_u64);
    size_t i = (size_t)(p * (double)(n - 1) + 0.5);
    return v[i];
}

/* ---------------------------------------------------------------- tests */

static void test_no_false_alarms(void)
{
    static const uint32_t rates[] = {10, 50, 100, 500, 1000};
    puts("[1] healthy streams stay NORMAL (2% timing jitter)");
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        const uint32_t rate = rates[r];
        const uint64_t frames = (uint64_t)rate * (rate >= 500 ? 60 : 300); /* 60-300 s */
        unsigned warnings = 0, safes = 0;
        for (uint64_t seed = 1; seed <= 3; seed++) {
            sim_t s;
            sim_init(&s, rate, seed, 0.02);
            sup_state_t prev = SUP_NORMAL;
            for (uint64_t i = 0; i < frames; i++) {
                sup_state_t st = sim_step(&s);
                if (st == SUP_WARNING && prev != SUP_WARNING) {
                    warnings++;
                    if (warnings <= 3)
                        printf("  rate %u seed %" PRIu64 ": WARNING (%s) at frame %" PRIu64 "\n", rate, seed,
                               sup_cause_name(s.sup.cause), i);
                }
                if (st == SUP_SAFE_STATE) {
                    safes++;
                    printf("  rate %u seed %" PRIu64 ": SAFE_STATE (%s) at frame %" PRIu64 "\n", rate, seed,
                           sup_cause_name(s.sup.cause), i);
                    break;
                }
                prev = st;
            }
        }
        printf("  %4u Hz: %" PRIu64 " frames x 3 seeds, warnings %u, safe states %u\n", rate, frames, warnings,
               safes);
        CHECK(safes == 0, "%u Hz healthy stream reached SAFE_STATE", rate);
        CHECK(warnings == 0, "%u Hz healthy stream raised %u warnings", rate, warnings);
    }
}

#define TRIALS 200

static void test_faults_detected(void)
{
    static const uint32_t rates[] = {20, 50, 100, 1000};
    puts("[2] every fault reaches SAFE_STATE with the right cause within its deadline");
    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        const uint32_t rate = rates[r];
        for (int fault = 1; fault < SENSOR_FAULT_COUNT; fault++) {
            uint64_t lat[TRIALS];
            size_t n = 0;
            sup_config_t cfg;
            sup_config_default(&cfg, rate);
            const uint64_t deadline = sup_fault_deadline_ns(&cfg, (sensor_fault_t)fault);
            const sup_cause_t want = sup_expected_cause((sensor_fault_t)fault);
            for (uint64_t seed = 1; seed <= TRIALS; seed++) {
                sim_t s;
                sim_init(&s, rate, seed * 31 + (uint64_t)fault, 0.02);
                /* 2 s healthy: calibration (1 s) plus a full jitter history. */
                const uint64_t warm = 2 * (uint64_t)rate + seed % rate;
                int bad = 0;
                for (uint64_t i = 0; i < warm; i++)
                    if (sim_step(&s) != SUP_NORMAL) bad = 1;
                CHECK(!bad, "%u Hz %s seed %" PRIu64 ": not NORMAL before injection (%s)", rate,
                      sensor_fault_name((sensor_fault_t)fault), seed, sup_cause_name(s.sup.cause));
                /* Inject somewhere inside the coming period. */
                const uint64_t t_inj = tick_time(&s, s.tick) - s.T + (seed * 7919) % s.T;
                sensor_fault_set(&s.fs, (sensor_fault_t)fault, (double)t_inj * 1e-9);
                const uint64_t limit = s.tick + 10 * (uint64_t)rate;
                while (s.tick < limit && sim_step(&s) != SUP_SAFE_STATE) {
                }
                if (s.sup.state != SUP_SAFE_STATE) {
                    CHECK(0, "%u Hz %s seed %" PRIu64 ": never reached SAFE_STATE", rate,
                          sensor_fault_name((sensor_fault_t)fault), seed);
                    continue;
                }
                CHECK(s.sup.cause == want, "%u Hz %s seed %" PRIu64 ": cause %s, want %s", rate,
                      sensor_fault_name((sensor_fault_t)fault), seed, sup_cause_name(s.sup.cause),
                      sup_cause_name(want));
                const uint64_t l = s.sup.safe_at_ns > t_inj ? s.sup.safe_at_ns - t_inj : 0;
                CHECK(l <= deadline, "%u Hz %s seed %" PRIu64 ": %.1f ms > deadline %.1f ms", rate,
                      sensor_fault_name((sensor_fault_t)fault), seed, l / 1e6, deadline / 1e6);
                lat[n++] = l;
            }
            if (n)
                printf("  %4u Hz %-10s n=%2zu  p50 %7.1f ms  p99 %7.1f ms  max %7.1f ms  deadline %7.1f ms\n", rate,
                       sensor_fault_name((sensor_fault_t)fault), n, pct(lat, n, 0.5) / 1e6, pct(lat, n, 0.99) / 1e6,
                       pct(lat, n, 1.0) / 1e6, deadline / 1e6);
        }
    }
}

static void feed(sup_t *sup, imu_model_t *imu, uint64_t seq, uint64_t t)
{
    sensor_frame_t f;
    memset(&f, 0, sizeof f);
    imu_model_sample(imu, (double)t * 1e-9, &f);
    f.sequence_id = seq;
    sup_on_frame(sup, &f, t, t + ARRIVAL_DELAY_NS);
}

static void test_consumer_faults(void)
{
    puts("[3] consumer-side faults: lost frames and replayed frames");
    const uint64_t T = MS(20);
    sup_config_t cfg;
    sup_config_default(&cfg, 50);

    /* Lost frames: we see every other frame for a while. */
    {
        sup_t sup;
        imu_model_t imu;
        sup_init(&sup, &cfg);
        imu_model_init(&imu, 5);
        uint64_t seq = 0, t = MS(1000);
        for (int i = 0; i < 120; i++, t += T) feed(&sup, &imu, ++seq, t);
        CHECK(sup.state == SUP_NORMAL, "lost-frames warmup not NORMAL");
        for (int i = 0; i < 40 && sup.state != SUP_SAFE_STATE; i++) {
            seq += 2; /* one frame lost each time */
            t += 2 * T;
            feed(&sup, &imu, seq, t);
        }
        CHECK(sup.state == SUP_SAFE_STATE && sup.cause == SUP_CAUSE_SEQ_GAP, "lost frames: state %s cause %s",
              sup_state_name(sup.state), sup_cause_name(sup.cause));
        printf("  lost frames      -> %s (%s)\n", sup_state_name(sup.state), sup_cause_name(sup.cause));
    }
    /* Replayed frames: the same sequence id keeps arriving. */
    {
        sup_t sup;
        imu_model_t imu;
        sup_init(&sup, &cfg);
        imu_model_init(&imu, 6);
        uint64_t seq = 0, t = MS(1000);
        for (int i = 0; i < 120; i++, t += T) feed(&sup, &imu, ++seq, t);
        for (int i = 0; i < 5; i++, t += T) feed(&sup, &imu, seq, t);
        CHECK(sup.state == SUP_SAFE_STATE && sup.cause == SUP_CAUSE_STALE, "replayed frames: state %s cause %s",
              sup_state_name(sup.state), sup_cause_name(sup.cause));
        printf("  replayed frames  -> %s (%s)\n", sup_state_name(sup.state), sup_cause_name(sup.cause));
    }
    /* Old frames: capture time far behind arrival. */
    {
        sup_t sup;
        imu_model_t imu;
        sup_init(&sup, &cfg);
        imu_model_init(&imu, 7);
        uint64_t seq = 0, t = MS(1000);
        for (int i = 0; i < 120; i++, t += T) feed(&sup, &imu, ++seq, t);
        for (int i = 0; i < 5; i++, t += T) {
            sensor_frame_t f;
            memset(&f, 0, sizeof f);
            imu_model_sample(&imu, (double)t * 1e-9, &f);
            f.sequence_id = ++seq;
            sup_on_frame(&sup, &f, t - MS(150), t + ARRIVAL_DELAY_NS); /* captured 150 ms ago */
        }
        CHECK(sup.state == SUP_SAFE_STATE && sup.cause == SUP_CAUSE_STALE, "old frames: state %s cause %s",
              sup_state_name(sup.state), sup_cause_name(sup.cause));
        printf("  old frames       -> %s (%s)\n", sup_state_name(sup.state), sup_cause_name(sup.cause));
    }
}

static void test_latch_and_reset(void)
{
    puts("[4] SAFE_STATE is latched until sup_reset()");
    sim_t s;
    sim_init(&s, 50, 9, 0.0);
    for (int i = 0; i < 100; i++) sim_step(&s);
    sensor_fault_set(&s.fs, SENSOR_FAULT_SATURATION, (double)tick_time(&s, s.tick) * 1e-9);
    for (int i = 0; i < 20; i++) sim_step(&s);
    CHECK(s.sup.state == SUP_SAFE_STATE, "saturation did not reach SAFE_STATE");
    sensor_fault_set(&s.fs, SENSOR_FAULT_NONE, (double)tick_time(&s, s.tick) * 1e-9);
    for (int i = 0; i < 200; i++) sim_step(&s);
    CHECK(s.sup.state == SUP_SAFE_STATE, "SAFE_STATE cleared itself after the fault went away");
    sup_reset(&s.sup);
    CHECK(s.sup.state == SUP_NORMAL && s.sup.cause == SUP_CAUSE_NONE, "sup_reset() did not return to NORMAL");
    for (int i = 0; i < 200; i++) sim_step(&s);
    CHECK(s.sup.state == SUP_NORMAL, "healthy stream after reset: %s (%s)", sup_state_name(s.sup.state),
          sup_cause_name(s.sup.cause));
    printf("  latched, then NORMAL after reset: %s\n", s.sup.state == SUP_NORMAL ? "ok" : "no");
}

int main(void)
{
    test_no_false_alarms();
    test_faults_detected();
    test_consumer_faults();
    test_latch_and_reset();
    printf("test_supervisor: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
