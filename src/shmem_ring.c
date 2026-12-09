// SPDX-License-Identifier: MIT
/*
 * shmem_ring.c - zero-copy SPSC ring in POSIX shared memory with QNX pulse
 * wakeups (Member 1, Feature A). See shmem_ring.h for the API contract.
 */
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE /* MAP_SHARED etc. under strict POSIX */
#endif

#include "qpulse/shmem_ring.h"
#include "qpulse/ipc_channel.h"
#include "ipc_contract.h" /* PULSE_RING_DATA_READY */
#include "qp_trace.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

_Static_assert(_Generic((uint64_t)0, unsigned long: ATOMIC_LONG_LOCK_FREE,
                        unsigned long long: ATOMIC_LLONG_LOCK_FREE) == 2,
               "64-bit ring counters must be lock-free");
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "32-bit ring flags must be lock-free");

#define CACHELINE 64u

/* Layout of the shared object: header, then slot_count slots of `stride` bytes. */
typedef struct shm_header {
    _Atomic uint32_t magic;   /* written last by the creator (release)      */
    uint32_t version;
    uint32_t slot_size;       /* payload capacity per slot                  */
    uint32_t slot_count;      /* power of 2                                 */
    uint64_t total_bytes;     /* whole object size, checked by the reader   */
    _Alignas(CACHELINE) _Atomic uint64_t head;     /* next slot to read  (reader writes) */
    _Alignas(CACHELINE) _Atomic uint64_t tail;     /* next slot to write (writer writes) */
    _Alignas(CACHELINE) _Atomic uint32_t signalled; /* a wakeup pulse is in flight       */
    _Atomic uint32_t wake_req;                      /* qp_shmring_wake() was called      */
    _Atomic uint64_t dropped;
    _Atomic uint64_t pulses;
} shm_header_t;

typedef struct slot_header {
    uint32_t len;
    uint32_t reserved;
    uint64_t seq;
} slot_header_t;

struct qp_shmring {
    char name[64];
    shm_header_t *hdr;
    unsigned char *slots;
    size_t map_len;
    size_t stride;
    uint32_t slot_count;
    uint32_t slot_size;
    int reserved;           /* writer: a slot is reserved, awaiting commit */
    int corrupt;            /* reader: header failed a consistency check   */
    qp_ipc_server_t *srv;   /* reader: pulse channel                       */
    int coid;               /* writer: connection to the reader's channel  */
    int pulse_priority;
};

static size_t round_up(size_t v, size_t a) { return (v + a - 1) / a * a; }

static size_t header_bytes(void) { return round_up(sizeof(shm_header_t), CACHELINE); }

static size_t slot_stride(uint32_t slot_size)
{
    return round_up(sizeof(slot_header_t) + slot_size, CACHELINE);
}

static int is_pow2(uint32_t v) { return v && !(v & (v - 1)); }

static slot_header_t *slot_at(qp_shmring_t *r, uint64_t index)
{
    return (slot_header_t *)(r->slots + (size_t)(index & (r->slot_count - 1)) * r->stride);
}

static qp_shmring_t *alloc_handle(const char *name, int *err)
{
    if (!name || name[0] != '/' || name[1] == '\0' || strchr(name + 1, '/') || strlen(name) >= sizeof(((qp_shmring_t *)0)->name)) {
        if (err) *err = EINVAL;
        return NULL;
    }
    qp_shmring_t *r = calloc(1, sizeof(*r));
    if (!r) {
        if (err) *err = ENOMEM;
        return NULL;
    }
    strcpy(r->name, name);
    r->coid = -1;
    return r;
}

qp_shmring_t *qp_shmring_create(const qp_shmring_config_t *cfg, int *err)
{
    if (!cfg || !is_pow2(cfg->slot_count) || cfg->slot_count > QP_SHMRING_MAX_SLOTS ||
        cfg->slot_size == 0 || cfg->slot_size > QP_SHMRING_MAX_SLOT_SIZE) {
        if (err) *err = EINVAL;
        return NULL;
    }
    qp_shmring_t *r = alloc_handle(cfg->name, err);
    if (!r) return NULL;

    if (cfg->unlink_stale) shm_unlink(cfg->name); /* ENOENT is fine */

    int fd = shm_open(cfg->name, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd == -1) goto fail_errno;

    r->slot_count = cfg->slot_count;
    r->slot_size = cfg->slot_size;
    r->stride = slot_stride(r->slot_size);
    r->map_len = header_bytes() + r->stride * cfg->slot_count;
    if (ftruncate(fd, (off_t)r->map_len) == -1) {
        int e = errno;
        close(fd);
        shm_unlink(cfg->name);
        errno = e;
        goto fail_errno;
    }
    void *base = mmap(NULL, r->map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int map_error = errno;
    close(fd);
    errno = map_error;
    if (base == MAP_FAILED) {
        int e = errno;
        shm_unlink(cfg->name);
        errno = e;
        goto fail_errno;
    }

    r->hdr = base;
    r->slots = (unsigned char *)base + header_bytes();
    r->hdr->version = QP_SHMRING_VERSION;
    r->hdr->slot_size = cfg->slot_size;
    r->hdr->slot_count = cfg->slot_count;
    r->hdr->total_bytes = r->map_len;
    atomic_init(&r->hdr->head, 0);
    atomic_init(&r->hdr->tail, 0);
    atomic_init(&r->hdr->signalled, 0);
    atomic_init(&r->hdr->wake_req, 0);
    atomic_init(&r->hdr->dropped, 0);
    atomic_init(&r->hdr->pulses, 0);
    /* Publish: a reader that sees the magic also sees every field above. */
    atomic_store_explicit(&r->hdr->magic, QP_SHMRING_MAGIC, memory_order_release);
    return r;

fail_errno:
    if (err) *err = errno;
    free(r);
    return NULL;
}

qp_shmring_t *qp_shmring_open(const char *name, int *err)
{
    qp_shmring_t *r = alloc_handle(name, err);
    if (!r) return NULL;

    int fd = shm_open(name, O_RDWR, 0);
    if (fd == -1) goto fail_errno;

    struct stat st;
    if (fstat(fd, &st) == -1) {
        int e = errno;
        close(fd);
        errno = e;
        goto fail_errno;
    }
    if (st.st_size < (off_t)header_bytes()) {
        close(fd);
        errno = EAGAIN; /* creator hasn't sized it yet, or not a ring */
        goto fail_errno;
    }
#if UINTMAX_MAX > SIZE_MAX
    if ((uintmax_t)st.st_size > SIZE_MAX) {
        close(fd);
        errno = EOVERFLOW;
        goto fail_errno;
    }
#endif
    r->map_len = (size_t)st.st_size;
    void *base = mmap(NULL, r->map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    int map_error = errno;
    close(fd);
    errno = map_error;
    if (base == MAP_FAILED) goto fail_errno;
    r->hdr = base;
    r->slots = (unsigned char *)base + header_bytes();

    /* Don't trust anything in shared memory until it checks out. */
    if (atomic_load_explicit(&r->hdr->magic, memory_order_acquire) != QP_SHMRING_MAGIC) {
        errno = EAGAIN; /* not initialised yet (or not a ring) */
        goto fail_unmap;
    }
    const uint32_t count = r->hdr->slot_count;
    const uint32_t size = r->hdr->slot_size;
    if (r->hdr->version != QP_SHMRING_VERSION || !is_pow2(count) || count > QP_SHMRING_MAX_SLOTS ||
        size == 0 || size > QP_SHMRING_MAX_SLOT_SIZE) {
        errno = EPROTO;
        goto fail_unmap;
    }
    r->slot_count = count;
    r->slot_size = size;
    r->stride = slot_stride(size);
    /* The object may be larger than requested (some systems round shm sizes up
     * to a page), but never smaller, and the header's own arithmetic must agree. */
    if (header_bytes() + r->stride * count != r->hdr->total_bytes || r->hdr->total_bytes > r->map_len) {
        errno = EPROTO;
        goto fail_unmap;
    }
    return r;

fail_unmap: {
    int e = errno;
    munmap(base, r->map_len);
    errno = e;
}
fail_errno:
    if (err) *err = errno;
    free(r);
    return NULL;
}

void qp_shmring_close(qp_shmring_t *r, int unlink_obj)
{
    if (!r) return;
    if (r->srv) qp_ipc_server_destroy(r->srv);
    if (r->coid >= 0) qp_ipc_disconnect(r->coid);
    if (r->hdr) munmap(r->hdr, r->map_len);
    if (unlink_obj) shm_unlink(r->name);
    free(r);
}

/* ------------------------------------------------------------------ writer */

static void send_pulse(qp_shmring_t *r)
{
    if (r->coid < 0) return; /* host build, or writer not connected: reader polls */
    QP_TRACE(QP_EV_PULSE_SEND, atomic_load_explicit(&r->hdr->tail, memory_order_relaxed), PULSE_RING_DATA_READY);
    if (qp_ipc_pulse(r->coid, r->pulse_priority, PULSE_RING_DATA_READY, 0) == 0)
        atomic_fetch_add_explicit(&r->hdr->pulses, 1, memory_order_relaxed);
    else
        atomic_store_explicit(&r->hdr->signalled, 0, memory_order_release); /* retry next commit */
}

void *qp_shmring_reserve(qp_shmring_t *r)
{
    if (r->reserved) return NULL;
    const uint64_t tail = atomic_load_explicit(&r->hdr->tail, memory_order_relaxed);
    const uint64_t head = atomic_load_explicit(&r->hdr->head, memory_order_acquire);
    if (tail - head >= r->slot_count) {
        atomic_fetch_add_explicit(&r->hdr->dropped, 1, memory_order_relaxed);
        return NULL;
    }
    r->reserved = 1;
    return (unsigned char *)slot_at(r, tail) + sizeof(slot_header_t);
}

int qp_shmring_commit(qp_shmring_t *r, uint32_t len)
{
    if (!r->reserved || len > r->slot_size) return -EINVAL;
    const uint64_t tail = atomic_load_explicit(&r->hdr->tail, memory_order_relaxed);
    slot_header_t *s = slot_at(r, tail);
    s->len = len;
    s->seq = tail + 1;
    r->reserved = 0;
    atomic_store_explicit(&r->hdr->tail, tail + 1, memory_order_release);

    /* Pairs with the fence in qp_shmring_wait(): either the reader sees this
     * message, or we see signalled == 0 and send a pulse. */
    atomic_thread_fence(memory_order_seq_cst);
    if (!atomic_exchange_explicit(&r->hdr->signalled, 1, memory_order_acq_rel)) send_pulse(r);
    return 0;
}

int qp_shmring_write(qp_shmring_t *r, const void *data, uint32_t len)
{
    if (len > r->slot_size || (len != 0 && data == NULL)) return -EINVAL;
    void *dst = qp_shmring_reserve(r);
    if (!dst) return -ENOBUFS;
    if (len != 0) memcpy(dst, data, len);
    return qp_shmring_commit(r, len);
}

int qp_shmring_wake(qp_shmring_t *r)
{
    atomic_store_explicit(&r->hdr->wake_req, 1, memory_order_release);
    atomic_store_explicit(&r->hdr->signalled, 1, memory_order_release);
    if (r->coid >= 0) return qp_ipc_pulse(r->coid, r->pulse_priority, PULSE_RING_DATA_READY, 0);
    return 0;
}

/* ------------------------------------------------------------------ reader */

const void *qp_shmring_peek(qp_shmring_t *r, uint32_t *len, uint64_t *seq)
{
    const uint64_t head = atomic_load_explicit(&r->hdr->head, memory_order_relaxed);
    const uint64_t tail = atomic_load_explicit(&r->hdr->tail, memory_order_acquire);
    if (head == tail) return NULL;
    if (tail - head > r->slot_count) { /* impossible for a healthy writer */
        r->corrupt = 1;
        return NULL;
    }
    const slot_header_t *s = slot_at(r, head);
    const uint32_t slot_len = s->len;
    if (slot_len > r->slot_size) { /* never hand out bytes past the slot */
        r->corrupt = 1;
        return NULL;
    }
    if (len) *len = slot_len;
    if (seq) *seq = s->seq;
    return (const unsigned char *)s + sizeof(slot_header_t);
}

void qp_shmring_release(qp_shmring_t *r)
{
    const uint64_t head = atomic_load_explicit(&r->hdr->head, memory_order_relaxed);
    if (head != atomic_load_explicit(&r->hdr->tail, memory_order_acquire))
        atomic_store_explicit(&r->hdr->head, head + 1, memory_order_release);
}

static void short_sleep(void)
{
    struct timespec ts = {0, 20000}; /* 20 us */
    nanosleep(&ts, NULL);
}

static int wait_for_data(qp_shmring_t *r, int timed, unsigned timeout_ms)
{
    /* The pulse is a hint; a bounded receive recovers from a failed send. */
    const uint64_t interval = UINT64_C(10000000);
    struct timespec start = {0};
    if (timed && clock_gettime(CLOCK_MONOTONIC, &start) == -1) return -errno;
    for (unsigned spins = 0;; ++spins) {
        if (r->corrupt) return -EPROTO;
        atomic_store_explicit(&r->hdr->signalled, 0, memory_order_release);
        atomic_thread_fence(memory_order_seq_cst);
        const uint64_t used = qp_shmring_used(r);
        if (used > r->slot_count) return -EPROTO;
        if (used != 0) return 1;
        if (atomic_exchange_explicit(&r->hdr->wake_req, 0, memory_order_acq_rel)) return 0;

        uint64_t delay = interval;
        if (timed) {
            struct timespec now;
            if (clock_gettime(CLOCK_MONOTONIC, &now) == -1) return -errno;
            uint64_t elapsed = ((uint64_t)now.tv_sec - (uint64_t)start.tv_sec) * UINT64_C(1000000000)
                               + (uint64_t)now.tv_nsec - (uint64_t)start.tv_nsec;
            uint64_t budget = (uint64_t)timeout_ms * UINT64_C(1000000);
            if (elapsed >= budget) return -ETIMEDOUT;
            if (budget - elapsed < interval) delay = budget - elapsed;
        }
        if (r->srv) {
            unsigned char buf[64];
            qp_ipc_event_t ev;
            int rc = qp_ipc_server_receive_for(r->srv, buf, sizeof buf, &ev, delay);
            if (rc == -ETIMEDOUT) continue;
            if (rc < 0) return rc;
            if (ev.kind == QP_IPC_EV_MESSAGE) qp_ipc_reply_error(ev.rcvid, ENOSYS);
            continue;
        }
        /* A host without QNX pulses uses the same ring with polling. */
        if (spins < 2000) sched_yield();
        else short_sleep();
    }
}

int qp_shmring_wait(qp_shmring_t *r) { return wait_for_data(r, 0, 0); }

int qp_shmring_wait_for(qp_shmring_t *r, unsigned timeout_ms)
{
    return wait_for_data(r, 1, timeout_ms);
}

int qp_shmring_reader_listen(qp_shmring_t *r, const char *service_name)
{
#ifdef __QNXNTO__
    if (r->srv != NULL) return -EALREADY;
    int err = 0;
    r->srv = qp_ipc_server_create(service_name, &err);
    return r->srv ? 0 : -err;
#else
    (void)r;
    (void)service_name;
    return 0; /* no pulses off QNX: qp_shmring_wait() polls */
#endif
}

int qp_shmring_writer_connect(qp_shmring_t *r, const char *service_name, int pulse_priority)
{
#ifdef __QNXNTO__
    if (r->coid >= 0) return -EALREADY;
    int coid = qp_ipc_connect(service_name);
    if (coid < 0) return coid;
    r->coid = coid;
    r->pulse_priority = pulse_priority;
    return 0;
#else
    (void)r;
    (void)service_name;
    (void)pulse_priority;
    return 0;
#endif
}

/* ------------------------------------------------------------ introspection */

uint32_t qp_shmring_slot_size(const qp_shmring_t *r) { return r->slot_size; }
uint32_t qp_shmring_slot_count(const qp_shmring_t *r) { return r->slot_count; }

uint64_t qp_shmring_used(const qp_shmring_t *r)
{
    return atomic_load_explicit(&r->hdr->tail, memory_order_acquire) -
           atomic_load_explicit(&r->hdr->head, memory_order_acquire);
}

uint64_t qp_shmring_dropped(const qp_shmring_t *r)
{
    return atomic_load_explicit(&r->hdr->dropped, memory_order_relaxed);
}

uint64_t qp_shmring_pulses_sent(const qp_shmring_t *r)
{
    return atomic_load_explicit(&r->hdr->pulses, memory_order_relaxed);
}
