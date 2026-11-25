// SPDX-License-Identifier: MIT
/*
 * shmem_ring.h - zero-copy single-producer/single-consumer ring in POSIX
 * shared memory (/dev/shmem on QNX), woken by QNX pulses (Member 1, Feature A).
 *
 * Zero-copy: the writer gets a pointer straight into the shared slot
 * (qp_shmring_reserve), fills it in place and commits; the reader gets a
 * pointer to the same bytes (qp_shmring_peek) and releases the slot when done.
 * No byte goes through the kernel on the data path.
 *
 * Wakeups: the reader registers a name (qp_shmring_reader_listen); the writer
 * connects to it (qp_shmring_writer_connect). A pulse is sent only when the
 * reader may be asleep (empty -> non-empty), not once per message.
 * On non-QNX hosts there are no pulses: qp_shmring_wait() polls instead.
 *
 * Rules: exactly one writer process/thread and one reader. The writer never
 * blocks: if the ring is full, reserve() returns NULL and the drop is counted.
 * The reader validates the shared header before trusting it.
 */
#ifndef QPULSE_SHMEM_RING_H
#define QPULSE_SHMEM_RING_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QP_SHMRING_MAGIC   0x51505247u /* "QPRG" */
#define QP_SHMRING_VERSION 1u
#define QP_SHMRING_MAX_SLOT_SIZE  (1u << 20) /* 1 MiB per message      */
#define QP_SHMRING_MAX_SLOTS      (1u << 16) /* 65536 slots, power of 2 */

typedef struct qp_shmring qp_shmring_t;

typedef struct qp_shmring_config {
    const char *name;     /* "/sensor_ring_shm" -> /dev/shmem/sensor_ring_shm (keep <= 30 chars: some hosts limit shm names) */
    uint32_t slot_size;   /* max payload bytes per message                    */
    uint32_t slot_count;  /* power of 2                                       */
    int unlink_stale;     /* 1: remove a leftover object from a crashed run   */
} qp_shmring_config_t;

/* Writer side: creates and initialises the object. Returns NULL, *err = errno. */
qp_shmring_t *qp_shmring_create(const qp_shmring_config_t *cfg, int *err);
/* Reader side: maps an existing ring and validates its header. */
qp_shmring_t *qp_shmring_open(const char *name, int *err);
/* Unmaps. unlink=1 also removes the shared object (normally the creator). */
void qp_shmring_close(qp_shmring_t *r, int unlink);

/* ---- writer (zero-copy) ---- */
/* Pointer to the next free slot (slot_size bytes), or NULL if full (drop counted). */
void *qp_shmring_reserve(qp_shmring_t *r);
/* Publishes the reserved slot with `len` bytes and wakes the reader if needed.
 * Returns 0 or -errno (-EINVAL if len > slot_size or nothing reserved). */
int qp_shmring_commit(qp_shmring_t *r, uint32_t len);
/* Convenience: reserve + memcpy + commit. Returns 0, -ENOBUFS when full, or -errno. */
int qp_shmring_write(qp_shmring_t *r, const void *data, uint32_t len);

/* ---- reader (zero-copy) ---- */
/* Pointer to the oldest message, or NULL if empty. Valid until release(). */
const void *qp_shmring_peek(qp_shmring_t *r, uint32_t *len, uint64_t *seq);
void qp_shmring_release(qp_shmring_t *r);
/* Blocks until the ring is non-empty or qp_shmring_wake() is called.
 * Returns 1 if data is available, 0 if woken without data, -errno on error. */
int qp_shmring_wait(qp_shmring_t *r);
/* As above, but returns -ETIMEDOUT after timeout_ms if no data or wake. */
int qp_shmring_wait_for(qp_shmring_t *r, unsigned timeout_ms);

/* ---- wakeup wiring (QNX pulses; no-ops returning 0 on other hosts) ---- */
int qp_shmring_reader_listen(qp_shmring_t *r, const char *service_name);
int qp_shmring_writer_connect(qp_shmring_t *r, const char *service_name, int pulse_priority);
/* Interrupts a reader blocked in qp_shmring_wait() (e.g. for shutdown). Writer side. */
int qp_shmring_wake(qp_shmring_t *r);

/* ---- introspection ---- */
uint32_t qp_shmring_slot_size(const qp_shmring_t *r);
uint32_t qp_shmring_slot_count(const qp_shmring_t *r);
uint64_t qp_shmring_used(const qp_shmring_t *r);
uint64_t qp_shmring_dropped(const qp_shmring_t *r);
uint64_t qp_shmring_pulses_sent(const qp_shmring_t *r);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_SHMEM_RING_H */
