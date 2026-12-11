// SPDX-License-Identifier: MIT
/* sensor_link.c - /dev/sensor0 reader thread + supervisor pump. See sensor_link.h. */
#if !defined(__QNXNTO__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "sensor_link.h"
#include "qp_trace.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <sys/neutrino.h>
#include <sys/syspage.h>
#endif

#define QUEUE_LEN 64u
#define REOPEN_BACKOFF_NS 20000000L

struct sensor_link {
    char path[128];
    int fd;          /* reader's fd (owned by the reader thread once started) */
    int ctl_fd;      /* commands                                              */
    pthread_t tid;
    int started;
    int rt_applied;

    pthread_mutex_t mu;
    pthread_cond_t cv;
    sensor_frame_t q[QUEUE_LEN];
    uint64_t q_arrival[QUEUE_LEN];
    unsigned head, count;
    uint64_t frames, dropped;
    uint32_t reopens;
};

/* ---------------------------------------------------------------- clocks */

#ifdef __QNXNTO__
static uint64_t cycles_to_ns(uint64_t c)
{
    static uint64_t cps;
    if (cps == 0) cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    /* Split to avoid overflowing c * 1e9. */
    return (c / cps) * UINT64_C(1000000000) + (c % cps) * UINT64_C(1000000000) / cps;
}
uint64_t sensor_now_ns(void) { return cycles_to_ns(ClockCycles()); }
uint64_t sensor_frame_ns(const sensor_frame_t *f) { return cycles_to_ns(f->timestamp_cycles); }
#else
uint64_t sensor_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}
/* Off QNX the producer (a test double) stores CLOCK_MONOTONIC ns directly. */
uint64_t sensor_frame_ns(const sensor_frame_t *f) { return f->timestamp_cycles; }
#endif

static struct timespec abs_after(uint64_t ns)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    uint64_t total = (uint64_t)ts.tv_nsec + ns % UINT64_C(1000000000);
    ts.tv_sec += (time_t)(ns / UINT64_C(1000000000) + total / UINT64_C(1000000000));
    ts.tv_nsec = (long)(total % UINT64_C(1000000000));
    return ts;
}

/* ---------------------------------------------------------------- reader */

static void push(sensor_link_t *l, const sensor_frame_t *f, uint64_t arrival)
{
    pthread_mutex_lock(&l->mu);
    if (l->count == QUEUE_LEN) { /* supervisor stalled: keep the newest */
        l->head = (l->head + 1) % QUEUE_LEN;
        l->count--;
        l->dropped++;
    }
    const unsigned slot = (l->head + l->count) % QUEUE_LEN;
    l->q[slot] = *f;
    l->q_arrival[slot] = arrival;
    l->count++;
    l->frames++;
    pthread_cond_signal(&l->cv);
    pthread_mutex_unlock(&l->mu);
}

static void *reader_main(void *arg)
{
    sensor_link_t *l = arg;
    sensor_frame_t f;

    for (;;) {
        if (l->fd < 0) {
            int fd = open(l->path, O_RDONLY);
            if (fd < 0) {
                struct timespec ts = {0, REOPEN_BACKOFF_NS};
                nanosleep(&ts, NULL); /* cancellation point */
                continue;
            }
            l->fd = fd;
            pthread_mutex_lock(&l->mu);
            l->reopens++;
            pthread_mutex_unlock(&l->mu);
            QP_TRACE(QP_EV_RECONNECT, l->reopens, 0);
        }
        const ssize_t n = read(l->fd, &f, sizeof f); /* cancellation point */
        const uint64_t arrival = sensor_now_ns();
        if (n == (ssize_t)sizeof f) {
            push(l, &f, arrival);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        /* Device gone or broken: drop it and reopen. The supervisor sees the
         * silence as a dropout, which is what it is. */
        close(l->fd);
        l->fd = -1;
    }
    return NULL;
}

sensor_link_t *sensor_link_open(const char *path, int priority, int *err)
{
    sensor_link_t *l = calloc(1, sizeof *l);
    if (!l) {
        if (err) *err = ENOMEM;
        return NULL;
    }
    const char *p = path ? path : DCMD_DEVICE_PATH;
    if (strlen(p) >= sizeof l->path) {
        free(l);
        if (err) *err = ENAMETOOLONG;
        return NULL;
    }
    strcpy(l->path, p);
    l->fd = open(p, O_RDONLY);
    l->ctl_fd = l->fd >= 0 ? open(p, O_WRONLY) : -1;
    if (l->fd < 0 || l->ctl_fd < 0) {
        const int e = errno;
        if (l->fd >= 0) close(l->fd);
        free(l);
        if (err) *err = e;
        return NULL;
    }
    pthread_mutex_init(&l->mu, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&l->cv, &ca);
    pthread_condattr_destroy(&ca);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    int rc = EINVAL;
    if (priority > 0) {
        struct sched_param sp;
        memset(&sp, 0, sizeof sp);
        sp.sched_priority = priority;
        pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
        pthread_attr_setschedparam(&attr, &sp);
        rc = pthread_create(&l->tid, &attr, reader_main, l);
        l->rt_applied = rc == 0;
    }
    if (rc != 0) /* no RT permission (host): run anyway, timing claims void */
        rc = pthread_create(&l->tid, NULL, reader_main, l);
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        close(l->fd);
        close(l->ctl_fd);
        pthread_cond_destroy(&l->cv);
        pthread_mutex_destroy(&l->mu);
        free(l);
        if (err) *err = rc;
        return NULL;
    }
    l->started = 1;
    return l;
}

void sensor_link_close(sensor_link_t *l)
{
    if (!l) return;
    if (l->started) {
        pthread_cancel(l->tid); /* blocked in read() or nanosleep(): both cancel */
        pthread_join(l->tid, NULL);
    }
    if (l->fd >= 0) close(l->fd);
    if (l->ctl_fd >= 0) close(l->ctl_fd);
    pthread_cond_destroy(&l->cv);
    pthread_mutex_destroy(&l->mu);
    free(l);
}

int sensor_link_next(sensor_link_t *l, uint64_t deadline_ns, sensor_frame_t *f, uint64_t *arrival_ns)
{
    pthread_mutex_lock(&l->mu);
    while (l->count == 0) {
        if (deadline_ns == UINT64_MAX) {
            pthread_cond_wait(&l->cv, &l->mu);
            continue;
        }
        const uint64_t now = sensor_now_ns();
        if (now >= deadline_ns) {
            pthread_mutex_unlock(&l->mu);
            return 0;
        }
        /* Convert the ClockCycles-based deadline to a CLOCK_MONOTONIC abstime. */
        const struct timespec ts = abs_after(deadline_ns - now);
        pthread_cond_timedwait(&l->cv, &l->mu, &ts);
    }
    *f = l->q[l->head];
    if (arrival_ns) *arrival_ns = l->q_arrival[l->head];
    l->head = (l->head + 1) % QUEUE_LEN;
    l->count--;
    pthread_mutex_unlock(&l->mu);
    return 1;
}

void sensor_link_flush(sensor_link_t *l)
{
    pthread_mutex_lock(&l->mu);
    l->head = 0;
    l->count = 0;
    pthread_mutex_unlock(&l->mu);
}

int sensor_link_command(sensor_link_t *l, const char *cmd)
{
    const size_t n = strlen(cmd);
    for (;;) {
        const ssize_t w = write(l->ctl_fd, cmd, n);
        if (w == (ssize_t)n) return 0;
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno != EINVAL) {
            /* Device restarted under us: reopen the control fd once. */
            close(l->ctl_fd);
            l->ctl_fd = open(l->path, O_WRONLY);
            if (l->ctl_fd >= 0 && write(l->ctl_fd, cmd, n) == (ssize_t)n) return 0;
        }
        return w < 0 ? -errno : -EIO;
    }
}

uint64_t sensor_link_frames(const sensor_link_t *l) { return l->frames; }
uint64_t sensor_link_dropped(const sensor_link_t *l) { return l->dropped; }
uint32_t sensor_link_reopens(const sensor_link_t *l) { return l->reopens; }
int sensor_link_rt_applied(const sensor_link_t *l) { return l->rt_applied; }

/* ---------------------------------------------------------------- pump */

sup_state_t sup_pump(sensor_link_t *l, sup_t *s, uint64_t until_ns, sup_state_t stop_at,
                     const volatile sig_atomic_t *stop, sup_change_fn on_change, void *ctx)
{
    const uint64_t poll_cap = UINT64_C(100000000); /* re-check *stop every 100 ms */
    while (s->state < stop_at && (stop == NULL || !*stop)) {
        const uint64_t now = sensor_now_ns();
        if (now >= until_ns) break;
        uint64_t deadline = sup_next_deadline_ns(s);
        if (deadline > until_ns) deadline = until_ns;
        if (deadline > now + poll_cap) deadline = now + poll_cap;

        const sup_state_t before = s->state;
        const sup_cause_t before_cause = s->cause;
        sensor_frame_t f;
        uint64_t arrival = 0;
        if (sensor_link_next(l, deadline, &f, &arrival) == 1)
            sup_on_frame(s, &f, sensor_frame_ns(&f), arrival);
        else
            sup_on_tick(s, sensor_now_ns());
        if (s->state != before || s->cause != before_cause) {
            QP_TRACE(QP_EV_SUPERVISOR_STATE, s->state, s->cause);
            if (on_change) on_change(s, before, sensor_now_ns(), ctx);
        }
    }
    return s->state;
}
