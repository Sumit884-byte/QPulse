/*
 * ipc_latency_bench.c - round-trip tail latency: Unix domain sockets vs native
 * QNX message passing vs zero-copy shared memory + pulses (Member 1, Feature A).
 *
 * For each transport and message size, a client process sends `size` bytes to
 * a server process and waits for `size` bytes back, `iters` times. Every round
 * trip is timed individually, so p99 / p99.9 / max are real tail numbers, not
 * averages. Results go to stdout and are appended to a CSV log.
 *
 *   uds : socketpair(AF_UNIX, SOCK_STREAM) between two processes
 *   qnx : name_attach / name_open + MsgSend / MsgReceive / MsgReply   (QNX only)
 *   shm : two shmem rings (request, reply); QNX: pulse wakeups, host: polling
 *
 * Usage: ipc_latency_bench [--transport uds|qnx|shm|all] [--sizes 64,1024,4096]
 *                          [--iters 100000] [--warmup 1000] [--prio N]
 *                          [--csv ipc_latency_results.csv]
 *
 * Timing: ClockCycles() on QNX (converted with SYSPAGE_ENTRY(qtime)->cycles_per_sec),
 * CLOCK_MONOTONIC elsewhere. Numbers from a VM are not real-time evidence.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "qpulse/ipc_channel.h"
#include "qpulse/shmem_ring.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <inttypes.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#endif

#define MAX_SIZE 65536u

/* ------------------------------------------------------------------ timing */

static double g_ns_per_tick = 1.0;

static void timing_init(void)
{
#ifdef __QNXNTO__
    g_ns_per_tick = 1e9 / (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
#endif
}

static inline uint64_t ticks(void)
{
#ifdef __QNXNTO__
    return ClockCycles();
#elif defined(__APPLE__)
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); /* CLOCK_MONOTONIC is only 1 us resolution here */
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
#endif
}

/* ------------------------------------------------------------------- stats */

typedef struct {
    double p50, p90, p99, p999, max, mean; /* microseconds */
} stats_t;

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static double pct(const uint64_t *s, size_t n, double p)
{
    size_t idx = (size_t)(p * (double)n + 0.999999);
    if (idx == 0) idx = 1;
    if (idx > n) idx = n;
    return (double)s[idx - 1] * g_ns_per_tick / 1000.0;
}

static stats_t compute_stats(uint64_t *s, size_t n)
{
    stats_t st = {0};
    qsort(s, n, sizeof *s, cmp_u64);
    double sum = 0;
    for (size_t i = 0; i < n; i++) sum += (double)s[i];
    st.mean = sum / (double)n * g_ns_per_tick / 1000.0;
    st.p50 = pct(s, n, 0.50);
    st.p90 = pct(s, n, 0.90);
    st.p99 = pct(s, n, 0.99);
    st.p999 = pct(s, n, 0.999);
    st.max = pct(s, n, 1.0);
    return st;
}

/* --------------------------------------------------------------- settings */

typedef struct {
    size_t iters, warmup;
    int prio;
} opts_t;

static void apply_priority(int prio)
{
    if (prio <= 0) return;
    struct sched_param sp = {0};
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    if (rc != 0) fprintf(stderr, "  note: SCHED_FIFO %d not applied (%s)\n", prio, strerror(rc));
}

static int read_full(int fd, void *buf, size_t n)
{
    unsigned char *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r == 0) return 0;
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += r;
        n -= (size_t)r;
    }
    return 1;
}

static int write_full(int fd, const void *buf, size_t n)
{
    const unsigned char *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        p += w;
        n -= (size_t)w;
    }
    return 1;
}

/* ------------------------------------------------------------- transports */
/* Each returns the number of samples filled (iters), or -errno / 0 if skipped. */

static long run_uds(size_t size, const opts_t *o, uint64_t *samples)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == -1) return -errno;
    static unsigned char buf[MAX_SIZE];

    fflush(NULL); /* don't duplicate buffered output into the child */
    pid_t pid = fork();
    if (pid == -1) return -errno;
    if (pid == 0) { /* server: echo until EOF */
        close(sv[0]);
        apply_priority(o->prio);
        while (read_full(sv[1], buf, size) == 1)
            if (write_full(sv[1], buf, size) != 1) break;
        _exit(0);
    }
    close(sv[1]);
    apply_priority(o->prio);
    memset(buf, 0xA5, size);
    long done = (long)o->iters;
    for (size_t i = 0; i < o->warmup + o->iters; i++) {
        uint64_t t0 = ticks();
        if (write_full(sv[0], buf, size) != 1 || read_full(sv[0], buf, size) != 1) {
            done = -EIO;
            break;
        }
        uint64_t t1 = ticks();
        if (i >= o->warmup) samples[i - o->warmup] = t1 - t0;
    }
    close(sv[0]); /* EOF stops the server */
    waitpid(pid, NULL, 0);
    return done;
}

static long run_qnx(size_t size, const opts_t *o, uint64_t *samples)
{
#ifndef __QNXNTO__
    (void)size; (void)o; (void)samples;
    return 0; /* skipped */
#else
    char name[64];
    snprintf(name, sizeof name, "qpulse_bench_%d", (int)getpid());
    const size_t msg_len = sizeof(qp_ipc_hdr_t) + size;
    static unsigned char req[sizeof(qp_ipc_hdr_t) + MAX_SIZE], rsp[sizeof(qp_ipc_hdr_t) + MAX_SIZE];

    fflush(NULL); /* don't duplicate buffered output into the child */
    pid_t pid = fork();
    if (pid == -1) return -errno;
    if (pid == 0) { /* server: echo every message back */
        apply_priority(o->prio);
        int err = 0;
        qp_ipc_server_t *srv = qp_ipc_server_create(name, &err);
        if (!srv) {
            fprintf(stderr, "  qnx server: name_attach failed (%s)\n", strerror(err));
            _exit(1);
        }
        static unsigned char buf[sizeof(qp_ipc_hdr_t) + MAX_SIZE];
        for (;;) {
            qp_ipc_event_t ev;
            if (qp_ipc_server_receive(srv, buf, sizeof buf, &ev) < 0) break;
            if (ev.kind != QP_IPC_EV_MESSAGE) continue;
            const qp_ipc_hdr_t *h = (const qp_ipc_hdr_t *)buf;
            qp_ipc_reply(ev.rcvid, 0, buf, ev.len);
            if (h->flags == 1) break; /* quit */
        }
        qp_ipc_server_destroy(srv);
        _exit(0);
    }

    apply_priority(o->prio);
    int coid = -ENOENT;
    for (int tries = 0; tries < 400 && coid < 0; tries++) { /* wait up to ~2 s for the server */
        coid = qp_ipc_connect(name);
        if (coid < 0) usleep(5000);
    }
    if (coid < 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        return coid;
    }
    qp_ipc_hdr_t *h = (qp_ipc_hdr_t *)req;
    h->type = QP_IPC_TYPE_ECHO;
    h->flags = 0;
    h->len = (uint32_t)size;
    memset(req + sizeof *h, 0xA5, size);

    long done = (long)o->iters;
    for (size_t i = 0; i < o->warmup + o->iters; i++) {
        uint64_t t0 = ticks();
        long rc = qp_ipc_call(coid, req, msg_len, rsp, msg_len);
        uint64_t t1 = ticks();
        if (rc < 0) {
            done = rc;
            break;
        }
        if (i >= o->warmup) samples[i - o->warmup] = t1 - t0;
    }
    h->flags = 1; /* quit */
    qp_ipc_call(coid, req, sizeof *h, rsp, sizeof rsp);
    qp_ipc_disconnect(coid);
    waitpid(pid, NULL, 0);
    return done;
#endif
}

static long run_shm(size_t size, const opts_t *o, uint64_t *samples)
{
    char req_name[32], rsp_name[32], req_svc[48], rsp_svc[48];
    snprintf(req_name, sizeof req_name, "/qpb_rq_%d", (int)getpid());
    snprintf(rsp_name, sizeof rsp_name, "/qpb_rs_%d", (int)getpid());
    snprintf(req_svc, sizeof req_svc, "qpulse_bench_rq_%d", (int)getpid());
    snprintf(rsp_svc, sizeof rsp_svc, "qpulse_bench_rs_%d", (int)getpid());

    int err = 0;
    qp_shmring_config_t cfg = {req_name, (uint32_t)(size ? size : 1), 64, 1};
    qp_shmring_t *req = qp_shmring_create(&cfg, &err);
    if (!req) return -err;
    cfg.name = rsp_name;
    qp_shmring_t *rsp = qp_shmring_create(&cfg, &err);
    if (!rsp) {
        qp_shmring_close(req, 1);
        return -err;
    }

    fflush(NULL); /* don't duplicate buffered output into the child */
    pid_t pid = fork();
    if (pid == -1) {
        int e = errno;
        qp_shmring_close(req, 1);
        qp_shmring_close(rsp, 1);
        return -e;
    }
    if (pid == 0) { /* server: reads req ring, echoes into rsp ring */
        apply_priority(o->prio);
        if (qp_shmring_reader_listen(req, req_svc) < 0) _exit(1);
        int rc = -1;
        for (int tries = 0; tries < 400 && rc < 0; tries++) {
            rc = qp_shmring_writer_connect(rsp, rsp_svc, -1);
            if (rc < 0) usleep(5000);
        }
        for (;;) {
            if (qp_shmring_wait(req) < 0) break;
            uint32_t len;
            const void *in = qp_shmring_peek(req, &len, NULL);
            if (!in) continue;
            if (len == 0) break; /* quit */
            void *out;
            while (!(out = qp_shmring_reserve(rsp))) sched_yield();
            memcpy(out, in, len);
            qp_shmring_release(req);
            qp_shmring_commit(rsp, len);
        }
        _exit(0);
    }

    apply_priority(o->prio);
    long done = (long)o->iters;
    int rc = qp_shmring_reader_listen(rsp, rsp_svc);
    for (int tries = 0; rc == 0 && tries < 400; tries++) {
        int c = qp_shmring_writer_connect(req, req_svc, -1);
        if (c == 0) break;
        if (tries == 399) rc = c;
        usleep(5000);
    }
    if (rc < 0) done = rc;

    for (size_t i = 0; done > 0 && i < o->warmup + o->iters; i++) {
        uint64_t t0 = ticks();
        void *out;
        while (!(out = qp_shmring_reserve(req))) sched_yield();
        memset(out, 0xA5, size);
        qp_shmring_commit(req, (uint32_t)size);
        int w = qp_shmring_wait(rsp);
        if (w < 0) {
            done = w;
            break;
        }
        uint32_t len;
        if (!qp_shmring_peek(rsp, &len, NULL) || len != size) {
            done = -EPROTO;
            break;
        }
        qp_shmring_release(rsp);
        uint64_t t1 = ticks();
        if (i >= o->warmup) samples[i - o->warmup] = t1 - t0;
    }
    void *q;
    while (!(q = qp_shmring_reserve(req))) sched_yield();
    qp_shmring_commit(req, 0); /* quit */
    waitpid(pid, NULL, 0);
    qp_shmring_close(req, 1);
    qp_shmring_close(rsp, 1);
    return done;
}

/* -------------------------------------------------------------------- main */

typedef long (*runner_t)(size_t, const opts_t *, uint64_t *);

static const char *platform_name(void)
{
#ifdef __QNXNTO__
    return "qnx";
#else
    return "posix";
#endif
}

int main(int argc, char **argv)
{
    opts_t o = {100000, 1000, 0};
    const char *transport = "all";
    const char *csv_path = "ipc_latency_results.csv";
    char sizes_arg[256] = "64,1024,4096";

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--transport") && i + 1 < argc) transport = argv[++i];
        else if (!strcmp(argv[i], "--iters") && i + 1 < argc) o.iters = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--warmup") && i + 1 < argc) o.warmup = strtoul(argv[++i], NULL, 10);
        else if (!strcmp(argv[i], "--prio") && i + 1 < argc) o.prio = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--csv") && i + 1 < argc) csv_path = argv[++i];
        else if (!strcmp(argv[i], "--sizes") && i + 1 < argc) {
            strncpy(sizes_arg, argv[++i], sizeof sizes_arg - 1);
        } else {
            fprintf(stderr, "usage: %s [--transport uds|qnx|shm|all] [--sizes 64,1024] [--iters N] "
                            "[--warmup N] [--prio N] [--csv path]\n", argv[0]);
            return 2;
        }
    }
    if (o.iters == 0) {
        fprintf(stderr, "--iters must be > 0\n");
        return 2;
    }
    timing_init();
    signal(SIGPIPE, SIG_IGN);

    uint64_t *samples = malloc(o.iters * sizeof *samples);
    if (!samples) return 1;

    struct utsname u;
    uname(&u);
    printf("ipc_latency_bench: %s %s %s, iters=%zu warmup=%zu prio=%d\n", u.sysname, u.release,
           u.machine, o.iters, o.warmup, o.prio);
    printf("%-5s %7s %10s %10s %10s %10s %10s %10s   (round trip, microseconds)\n", "kind",
           "bytes", "p50", "p90", "p99", "p99.9", "max", "mean");

    struct stat st;
    int need_header = stat(csv_path, &st) != 0 || st.st_size == 0;
    FILE *csv = fopen(csv_path, "a");
    if (csv && need_header)
        fprintf(csv, "platform,arch,transport,bytes,iters,p50_us,p90_us,p99_us,p999_us,max_us,mean_us\n");

    const char *names[] = {"uds", "qnx", "shm"};
    runner_t runners[] = {run_uds, run_qnx, run_shm};
    int failures = 0;

    for (int t = 0; t < 3; t++) {
        if (strcmp(transport, "all") && strcmp(transport, names[t])) continue;
        char sizes[256];
        strcpy(sizes, sizes_arg);
        for (char *tok = strtok(sizes, ","); tok; tok = strtok(NULL, ",")) {
            size_t size = strtoul(tok, NULL, 10);
            if (size == 0 || size > MAX_SIZE) {
                fprintf(stderr, "size %s out of range 1..%u\n", tok, MAX_SIZE);
                continue;
            }
            long n = runners[t](size, &o, samples);
            if (n == 0) {
                printf("%-5s %7zu   skipped (needs QNX)\n", names[t], size);
                continue;
            }
            if (n < 0) {
                printf("%-5s %7zu   FAILED: %s\n", names[t], size, strerror((int)-n));
                failures++;
                continue;
            }
            stats_t s = compute_stats(samples, (size_t)n);
            printf("%-5s %7zu %10.2f %10.2f %10.2f %10.2f %10.2f %10.2f\n", names[t], size, s.p50,
                   s.p90, s.p99, s.p999, s.max, s.mean);
            if (csv)
                fprintf(csv, "%s,%s,%s,%zu,%ld,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f\n", platform_name(),
                        u.machine, names[t], size, n, s.p50, s.p90, s.p99, s.p999, s.max, s.mean);
            fflush(stdout);
        }
    }
    if (csv) {
        fclose(csv);
        printf("results appended to %s\n", csv_path);
    }
    free(samples);
    return failures ? 1 : 0;
}
