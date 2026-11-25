// SPDX-License-Identifier: MIT
/*
 * test_shmem_ring.c - tests for the zero-copy shared-memory ring (Member 1).
 * Runs on any POSIX host; on QNX the cross-process test uses pulse wakeups.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include "qpulse/shmem_ring.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static char g_name[32];
static void make_name(const char *tag)
{
    snprintf(g_name, sizeof g_name, "/qpt_%s_%d", tag, (int)getpid()); /* <= 30 chars: some hosts limit shm names */
}

/* Deterministic payload so the reader can verify every byte it receives. */
static uint32_t payload_len(uint64_t seq, uint32_t max) { return (uint32_t)(seq * 2654435761u % max) + 1; }
static unsigned char payload_byte(uint64_t seq, uint32_t i) { return (unsigned char)(seq * 31u + i * 7u); }

static void fill(void *dst, uint64_t seq, uint32_t len)
{
    unsigned char *p = dst;
    for (uint32_t i = 0; i < len; i++) p[i] = payload_byte(seq, i);
}

static int verify(const void *src, uint64_t seq, uint32_t len)
{
    const unsigned char *p = src;
    for (uint32_t i = 0; i < len; i++)
        if (p[i] != payload_byte(seq, i)) return 0;
    return 1;
}

static void test_config_validation(void)
{
    puts("test_config_validation");
    int err = 0;
    qp_shmring_config_t bad_count = {"/qpt_bad", 64, 3, 1};
    CHECK(qp_shmring_create(&bad_count, &err) == NULL && err == EINVAL);
    qp_shmring_config_t bad_name = {"no_slash", 64, 4, 1};
    CHECK(qp_shmring_create(&bad_name, &err) == NULL && err == EINVAL);
    qp_shmring_config_t bad_size = {"/qpt_bad", 0, 4, 1};
    CHECK(qp_shmring_create(&bad_size, &err) == NULL && err == EINVAL);
    CHECK(qp_shmring_open("/qpt_does_not_exist_x", &err) == NULL && err == ENOENT);
}

static void test_basic_order_full_and_wrap(void)
{
    puts("test_basic_order_full_and_wrap");
    make_name("basic");
    int err = 0;
    qp_shmring_config_t cfg = {g_name, 128, 8, 1};
    qp_shmring_t *w = qp_shmring_create(&cfg, &err);
    CHECK(w != NULL);
    if (!w) return;
    qp_shmring_t *r = qp_shmring_open(g_name, &err);
    CHECK(r != NULL);
    if (!r) {
        qp_shmring_close(w, 1);
        return;
    }
    CHECK(qp_shmring_slot_size(r) == 128 && qp_shmring_slot_count(r) == 8);

    /* Fill exactly to capacity, then one more must be dropped, not block. */
    for (uint64_t s = 1; s <= 8; s++) {
        void *slot = qp_shmring_reserve(w);
        CHECK(slot != NULL);
        if (!slot) break;
        fill(slot, s, payload_len(s, 128));
        CHECK(qp_shmring_commit(w, payload_len(s, 128)) == 0);
    }
    CHECK(qp_shmring_reserve(w) == NULL);
    CHECK(qp_shmring_dropped(w) == 1);
    CHECK(qp_shmring_write(w, "x", 1) == -ENOBUFS);

    /* Drain and check order + content via the zero-copy peek pointer. */
    for (uint64_t s = 1; s <= 8; s++) {
        uint32_t len = 0;
        uint64_t seq = 0;
        const void *p = qp_shmring_peek(r, &len, &seq);
        CHECK(p != NULL && seq == s && len == payload_len(s, 128) && verify(p, s, len));
        qp_shmring_release(r);
    }
    CHECK(qp_shmring_peek(r, NULL, NULL) == NULL);

    /* Wrap around many times. */
    uint64_t next_read = 9;
    for (uint64_t s = 9; s < 9 + 8 * 50; s++) {
        CHECK(qp_shmring_write(w, &s, sizeof s) == 0);
        uint64_t seq = 0;
        uint32_t len = 0;
        const void *p = qp_shmring_peek(r, &len, &seq);
        uint64_t v = 0;
        if (p) memcpy(&v, p, sizeof v);
        CHECK(p && seq == next_read && len == sizeof v && v == s);
        qp_shmring_release(r);
        next_read++;
    }

    /* Oversized commit is refused. */
    CHECK(qp_shmring_reserve(w) != NULL);
    CHECK(qp_shmring_commit(w, 129) == -EINVAL);
    CHECK(qp_shmring_commit(w, 0) == 0);

    qp_shmring_close(r, 0);
    qp_shmring_close(w, 1);
}

static void test_reader_rejects_bad_headers(void)
{
    puts("test_reader_rejects_bad_headers");
    make_name("hdr");
    int err = 0;
    qp_shmring_config_t cfg = {g_name, 64, 4, 1};
    qp_shmring_t *w = qp_shmring_create(&cfg, &err);
    CHECK(w != NULL);
    if (!w) return;

    /* Raw view of the object to corrupt it the way a buggy/hostile writer could. */
    int fd = shm_open(g_name, O_RDWR, 0);
    CHECK(fd != -1);
    unsigned char *raw = mmap(NULL, 192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    CHECK(raw != MAP_FAILED);
    if (raw == MAP_FAILED) {
        qp_shmring_close(w, 1);
        return;
    }
    uint32_t saved;
    memcpy(&saved, raw + 4, sizeof saved); /* version field (offset 4) */

    uint32_t bogus = 99;
    memcpy(raw + 4, &bogus, sizeof bogus);
    CHECK(qp_shmring_open(g_name, &err) == NULL && err == EPROTO);
    memcpy(raw + 4, &saved, sizeof saved);

    uint32_t bad_count = 5; /* slot_count (offset 12) not a power of 2 */
    memcpy(&saved, raw + 12, sizeof saved);
    memcpy(raw + 12, &bad_count, sizeof bad_count);
    CHECK(qp_shmring_open(g_name, &err) == NULL && err == EPROTO);
    memcpy(raw + 12, &saved, sizeof saved);

    qp_shmring_t *r = qp_shmring_open(g_name, &err);
    CHECK(r != NULL); /* restored header opens fine */
    if (r) {
        /* A writer that claims more messages than there are slots must not be
         * trusted: forge tail (offset 128: head and tail each sit on their own
         * 64-byte cache line) and expect the reader to refuse. */
        uint64_t forged_tail = 1000;
        memcpy(raw + 128, &forged_tail, sizeof forged_tail);
        CHECK(qp_shmring_peek(r, NULL, NULL) == NULL);
        CHECK(qp_shmring_wait(r) == -EPROTO);
        qp_shmring_close(r, 0);
    }
    munmap(raw, 192);
    qp_shmring_close(w, 1);
}

static void pause_ns(long ns)
{
    const struct timespec delay = {0, ns};
    (void)nanosleep(&delay, NULL);
}

static void *waiter(void *arg)
{
    qp_shmring_t *r = arg;
    long rc = qp_shmring_wait_for(r, 5000);
    return (void *)rc;
}

static void test_wake_interrupts_wait(void)
{
    puts("test_wake_interrupts_wait");
    make_name("wake");
    int err = 0;
    qp_shmring_config_t cfg = {g_name, 64, 4, 1};
    qp_shmring_t *w = qp_shmring_create(&cfg, &err);
    qp_shmring_t *r = w ? qp_shmring_open(g_name, &err) : NULL;
    CHECK(w && r);
    if (!w || !r) return;

    char svc[48];
    snprintf(svc, sizeof svc, "qpulse_test_wake_%d", (int)getpid());
    CHECK(qp_shmring_reader_listen(r, svc) == 0);
    CHECK(qp_shmring_wait_for(r, 0) == -ETIMEDOUT);
    pthread_t t;
    int thread_error = pthread_create(&t, NULL, waiter, r);
    CHECK(thread_error == 0);
    if (thread_error != 0) { qp_shmring_close(r, 0); qp_shmring_close(w, 1); return; }
    CHECK(qp_shmring_writer_connect(w, svc, -1) == 0);
    pause_ns(50000000); /* let it block */
    CHECK(qp_shmring_wake(w) == 0);
    void *ret = NULL;
    pthread_join(t, &ret);
    CHECK((long)ret == 0); /* woken without data */

    CHECK(qp_shmring_write(w, "hi", 2) == 0);
    CHECK(qp_shmring_wait(r) == 1); /* data available */

    qp_shmring_close(r, 0);
    qp_shmring_close(w, 1);
}

static uint64_t g_messages = 200000; /* argv[1] overrides (shorter runs on emulated targets) */

static void test_cross_process_stream(void)
{
    puts("test_cross_process_stream");
    make_name("xproc");
    const uint64_t N = g_messages;
    const uint32_t SLOT = 256;
    int err = 0;
    qp_shmring_config_t cfg = {g_name, SLOT, 64, 1};
    qp_shmring_t *ring = qp_shmring_create(&cfg, &err);
    CHECK(ring != NULL);
    if (!ring) return;
    char svc[48];
    snprintf(svc, sizeof svc, "qpulse_test_x_%d", (int)getpid());

    fflush(NULL); /* don't duplicate buffered output into the child */
    pid_t pid = fork();
    CHECK(pid != -1);
    if (pid == -1) { qp_shmring_close(ring, 1); return; }
    if (pid == 0) { /* writer process */
        qp_shmring_t *w = qp_shmring_open(g_name, &err);
        if (!w) _exit(10);
        int rc = -1;
        for (int i = 0; i < 400 && rc < 0; i++) {
            rc = qp_shmring_writer_connect(w, svc, -1);
            if (rc < 0) pause_ns(5000000);
        }
        if (rc < 0) _exit(11);
        for (uint64_t s = 1; s <= N; s++) {
            while (qp_shmring_used(w) == qp_shmring_slot_count(w)) sched_yield(); /* backpressure for the test */
            void *slot = qp_shmring_reserve(w);
            if (!slot) _exit(12);
            uint32_t len = payload_len(s, SLOT);
            fill(slot, s, len);
            qp_shmring_commit(w, len);
        }
        qp_shmring_close(w, 0);
        _exit(0);
    }

    CHECK(qp_shmring_reader_listen(ring, svc) == 0);
    uint64_t expect = 1, bad = 0;
    while (expect <= N) {
        int wr = qp_shmring_wait_for(ring, 5000);
        if (wr < 0) {
            bad++;
            break;
        }
        uint32_t len;
        uint64_t seq;
        const void *p;
        while ((p = qp_shmring_peek(ring, &len, &seq)) != NULL) {
            if (seq != expect || len != payload_len(seq, SLOT) || !verify(p, seq, len)) bad++;
            qp_shmring_release(ring);
            expect++;
        }
    }
    if (expect <= N) (void)kill(pid, SIGKILL);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(bad == 0);
    CHECK(expect == N + 1);
    CHECK(qp_shmring_dropped(ring) == 0);
    printf("  %llu messages across processes, %llu pulses sent\n", (unsigned long long)N,
           (unsigned long long)qp_shmring_pulses_sent(ring));
    qp_shmring_close(ring, 1);
}

int main(int argc, char **argv)
{
    if (argc > 1) g_messages = strtoull(argv[1], NULL, 10);
    if (g_messages == 0) g_messages = 1;
    alarm(600); /* watchdog: a stuck reader must fail the run, not hang it */
    test_config_validation();
    test_basic_order_full_and_wrap();
    test_reader_rejects_bad_headers();
    test_wake_interrupts_wait();
    test_cross_process_stream();
    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
