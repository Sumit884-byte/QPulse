// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "ipc_channel.h"
#include "ipc_contract.h"
#include "qpulse/shmem_ring.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __QNXNTO__
#include <sys/neutrino.h>
#include <sys/syspage.h>
#endif

#define ITERATIONS 10000u
#define WARMUP 1000u
#define TOTAL (WARMUP + ITERATIONS)
#define WAIT_MS 5000u

static uint64_t samples[ITERATIONS];

static uint64_t ticks(void)
{
#ifdef __QNXNTO__
    return ClockCycles();
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == -1) {
        perror("clock_gettime");
        exit(EXIT_FAILURE);
    }
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
#endif
}

static int full_read(int fd, void *buf, size_t left)
{
    unsigned char *p = buf;
    while (left != 0) {
        ssize_t n = read(fd, p, left);
        if (n == -1 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? -EPIPE : -errno;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static int full_write(int fd, const void *buf, size_t left)
{
    const unsigned char *p = buf;
    while (left != 0) {
        ssize_t n = write(fd, p, left);
        if (n == -1 && errno == EINTR) continue;
        if (n <= 0) return n == 0 ? -EPIPE : -errno;
        p += n;
        left -= (size_t)n;
    }
    return 0;
}

static int finish_child(pid_t child, int result)
{
    int status;
    if (result < 0) (void)kill(child, SIGKILL);
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited == -1 && errno == EINTR);
    if (result < 0) return result;
    if (waited == -1) return -errno;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -EIO;
}

static sensor_frame_t request(unsigned iteration)
{
    return (sensor_frame_t){.sequence_id = (uint64_t)iteration + 1,
                            .timestamp_cycles = iteration,
                            .accel_xyz = {1.0f, 2.0f, 3.0f},
                            .gyro_xyz = {4.0f, 5.0f, 6.0f},
                            .temperature_c = 25.0f, .status_flags = 1};
}

static int record_round(unsigned i, uint64_t start, uint64_t end,
                        const sensor_frame_t *sent, const sensor_frame_t *received)
{
    if (memcmp(sent, received, sizeof *sent) != 0) return -EBADMSG;
    if (end < start) return -EIO;
    if (i >= WARMUP) samples[i - WARMUP] = end - start;
    return 0;
}

static int bench_socket(void)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == -1) return -errno;
    pid_t child = fork();
    if (child == -1) {
        int result = -errno;
        close(pair[0]);
        close(pair[1]);
        return result;
    }
    if (child == 0) {
        close(pair[0]);
        for (unsigned i = 0; i < TOTAL; ++i) {
            sensor_frame_t frame;
            if (full_read(pair[1], &frame, sizeof frame) < 0 ||
                full_write(pair[1], &frame, sizeof frame) < 0)
                _exit(EXIT_FAILURE);
        }
        close(pair[1]);
        _exit(EXIT_SUCCESS);
    }
    close(pair[1]);
    int result = 0;
    for (unsigned i = 0; i < TOTAL && result == 0; ++i) {
        const sensor_frame_t sent = request(i);
        sensor_frame_t received;
        uint64_t start = ticks();
        result = full_write(pair[0], &sent, sizeof sent);
        if (result == 0) result = full_read(pair[0], &received, sizeof received);
        uint64_t end = ticks();
        if (result == 0) result = record_round(i, start, end, &sent, &received);
    }
    close(pair[0]);
    return finish_child(child, result);
}

/* A pipe carries only a startup status, outside the measured round trips. */
static int receive_ready(int fd)
{
    int ready;
    int result = full_read(fd, &ready, sizeof ready);
    close(fd);
    return result < 0 ? result : ready;
}

#ifdef __QNXNTO__
static int bench_native(void)
{
    char name[48];
    snprintf(name, sizeof name, "qpulse_bench_%ld", (long)getpid());
    int ready[2];
    if (pipe(ready) == -1) return -errno;
    pid_t child = fork();
    if (child == -1) {
        int result = -errno;
        close(ready[0]);
        close(ready[1]);
        return result;
    }
    if (child == 0) {
        close(ready[0]);
        int error = 0;
        qp_ipc_server_t *server = qp_ipc_server_create(name, &error);
        int status = server ? 0 : -error;
        int result = full_write(ready[1], &status, sizeof status);
        close(ready[1]);
        if (result < 0 || server == NULL) _exit(EXIT_FAILURE);
        for (unsigned i = 0; i < TOTAL;) {
            unsigned char message[sizeof(qp_ipc_hdr_t) + sizeof(sensor_frame_t)];
            qp_ipc_event_t event;
            result = qp_ipc_server_receive_for(server, message, sizeof message, &event,
                                               (uint64_t)WAIT_MS * UINT64_C(1000000));
            if (result < 0) break;
            if (event.kind != QP_IPC_EV_MESSAGE) continue;
            sensor_frame_t frame;
            result = qp_ipc_decode_sensor_frame(message, event.len, &frame);
            if (result < 0) {
                (void)qp_ipc_reply_error(event.rcvid, -result);
                continue;
            }
            result = qp_ipc_reply(event.rcvid, (long)sizeof frame, &frame, sizeof frame);
            if (result < 0) break;
            ++i;
        }
        qp_ipc_server_destroy(server);
        _exit(result == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
    }
    close(ready[1]);
    int result = receive_ready(ready[0]);
    int coid = result == 0 ? qp_ipc_connect(name) : result;
    if (coid < 0) return finish_child(child, coid);
    for (unsigned i = 0; i < TOTAL && result == 0; ++i) {
        const sensor_frame_t sent = request(i);
        sensor_frame_t received;
        uint64_t start = ticks();
        result = qp_ipc_send_sensor_frame(coid, &sent, &received);
        uint64_t end = ticks();
        if (result == 0) result = record_round(i, start, end, &sent, &received);
    }
    (void)qp_ipc_disconnect(coid);
    return finish_child(child, result);
}
#endif

static void ring_child(qp_shmring_t *req, qp_shmring_t *rsp, int ready,
                       const char *req_name, const char *rsp_name,
                       const char *req_service, const char *rsp_service)
{
    qp_shmring_close(req, 0);
    qp_shmring_close(rsp, 0);
    int error = 0;
    req = qp_shmring_open(req_name, &error);
    rsp = req ? qp_shmring_open(rsp_name, &error) : NULL;
    int result = rsp ? qp_shmring_reader_listen(req, req_service) : -error;
    int status = full_write(ready, &result, sizeof result);
    close(ready);
    if (status < 0) result = status;

    for (unsigned i = 0; i < TOTAL && result == 0; ++i) {
        int wait = qp_shmring_wait_for(req, WAIT_MS);
        if (wait != 1) { result = wait < 0 ? wait : -EIO; break; }
        /* Wait for the first request before connecting back. This allows the
         * parent to receive any name_open handshake on the reply channel. */
        if (i == 0) {
            result = qp_shmring_writer_connect(rsp, rsp_service, -1);
            if (result < 0) break;
        }
        uint32_t len;
        const sensor_frame_t *input = qp_shmring_peek(req, &len, NULL);
        sensor_frame_t *output = qp_shmring_reserve(rsp);
        if (!input || len != sizeof *input || !output) { result = -EBADMSG; break; }
        *output = *input; /* echo directly from one shared slot into the other */
        qp_shmring_release(req);
        result = qp_shmring_commit(rsp, sizeof *output);
    }
    qp_shmring_close(req, 0);
    qp_shmring_close(rsp, 0);
    _exit(result == 0 ? EXIT_SUCCESS : EXIT_FAILURE);
}

static int bench_shmem(void)
{
    char req_name[48], rsp_name[48], req_service[48], rsp_service[48];
    long pid = (long)getpid();
    snprintf(req_name, sizeof req_name, "/qpulse_bench_req_%ld", pid);
    snprintf(rsp_name, sizeof rsp_name, "/qpulse_bench_rsp_%ld", pid);
    snprintf(req_service, sizeof req_service, "qpulse_bench_req_%ld", pid);
    snprintf(rsp_service, sizeof rsp_service, "qpulse_bench_rsp_%ld", pid);

    int error = 0;
    qp_shmring_config_t cfg = {req_name, sizeof(sensor_frame_t), 64, 0};
    qp_shmring_t *req = qp_shmring_create(&cfg, &error);
    if (!req) return -error;
    cfg.name = rsp_name;
    qp_shmring_t *rsp = qp_shmring_create(&cfg, &error);
    if (!rsp) { qp_shmring_close(req, 1); return -error; }
    int result;
    int ready[2];
    if (pipe(ready) == -1) { result = -errno; goto cleanup; }
    pid_t child = fork();
    if (child == -1) {
        result = -errno;
        close(ready[0]);
        close(ready[1]);
        goto cleanup;
    }
    if (child == 0) {
        close(ready[0]);
        ring_child(req, rsp, ready[1], req_name, rsp_name, req_service, rsp_service);
    }
    close(ready[1]);
    result = receive_ready(ready[0]);
    if (result == 0) result = qp_shmring_reader_listen(rsp, rsp_service);
    if (result == 0) result = qp_shmring_writer_connect(req, req_service, -1);
    for (unsigned i = 0; i < TOTAL && result == 0; ++i) {
        const sensor_frame_t sent = request(i);
        uint64_t start = ticks();
        sensor_frame_t *output = qp_shmring_reserve(req);
        if (!output) { result = -ENOBUFS; break; }
        *output = sent;
        result = qp_shmring_commit(req, sizeof *output);
        if (result < 0) break;
        int wait = qp_shmring_wait_for(rsp, WAIT_MS);
        if (wait != 1) { result = wait < 0 ? wait : -EIO; break; }
        uint32_t len;
        const sensor_frame_t *received = qp_shmring_peek(rsp, &len, NULL);
        uint64_t end = ticks();
        if (!received || len != sizeof *received) { result = -EBADMSG; break; }
        result = record_round(i, start, end, &sent, received);
        qp_shmring_release(rsp);
    }
    result = finish_child(child, result);
#ifdef __QNXNTO__
    if (result == 0 && (qp_shmring_pulses_sent(req) == 0 || qp_shmring_pulses_sent(rsp) == 0))
        result = -EIO; /* do not report a polling-only execution as pulse IPC */
#endif
cleanup:
    qp_shmring_close(req, 1);
    qp_shmring_close(rsp, 1);
    return result;
}

static int compare_ticks(const void *a, const void *b)
{
    const uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

static uint64_t percentile(unsigned p)
{
    return samples[(p * ITERATIONS + 99u) / 100u - 1u]; /* nearest rank */
}

static int report(const char *label, int (*run)(void), double us_per_tick)
{
    fflush(stdout);
    int result = run();
    if (result < 0) {
        fprintf(stderr, "%s: %s\n", label, strerror(-result));
        return 1;
    }
    qsort(samples, ITERATIONS, sizeof samples[0], compare_ticks);
    printf("%-22s %10.3f %10.3f %10.3f %10.3f %10.3f\n", label,
           samples[0] * us_per_tick, percentile(50) * us_per_tick,
           percentile(95) * us_per_tick, percentile(99) * us_per_tick,
           samples[ITERATIONS - 1u] * us_per_tick);
    return 0;
}

int main(void)
{
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) { perror("signal"); return EXIT_FAILURE; }
#ifdef __QNXNTO__
    const uint64_t cycles_per_sec = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (cycles_per_sec == 0) { fputs("Invalid QNX counter frequency\n", stderr); return EXIT_FAILURE; }
    const double us_per_tick = 1000000.0 / (double)cycles_per_sec;
#else
    const double us_per_tick = 0.001;
#endif
    printf("%u measured round trips per transport; %u warmup; %zu-byte sensor payload; microseconds\n",
           ITERATIONS, WARMUP, sizeof(sensor_frame_t));
    printf("%-22s %10s %10s %10s %10s %10s\n", "transport", "min", "p50", "p95", "p99", "max");
    int failed = report("AF_UNIX socketpair", bench_socket, us_per_tick);
#ifdef __QNXNTO__
    failed |= report("QNX MsgSend/MsgReply", bench_native, us_per_tick);
    failed |= report("/dev/shmem + pulse", bench_shmem, us_per_tick);
#else
    puts("QNX MsgSend/MsgReply   skipped (requires QNX)");
    failed |= report("shared memory (poll)", bench_shmem, us_per_tick);
#endif
    return failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
