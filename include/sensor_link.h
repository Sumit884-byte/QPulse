// SPDX-License-Identifier: MIT
/*
 * sensor_link.h - feeds /dev/sensor0 frames to the safety supervisor.
 *
 * A reader thread blocks in read() on the device and queues each frame with
 * its arrival time; the supervisor thread waits on that queue with a
 * deadline. That way a dropout is caught by the supervisor's own timed wait,
 * not by read() timeouts, and the device's reply path stays a plain blocking
 * read. If the device disappears (resource manager killed), the reader keeps
 * reopening it.
 *
 * POSIX + pthreads (builds on QNX and on Linux); the timestamps use
 * ClockCycles() on QNX so they share a clock with sensor_frame_t.
 */
#ifndef QPULSE_SENSOR_LINK_H
#define QPULSE_SENSOR_LINK_H

#include <signal.h>
#include <stdint.h>

#include "ipc_contract.h"
#include "supervisor.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct sensor_link sensor_link_t;

/* Opens `path` (NULL = DCMD_DEVICE_PATH) and starts the reader thread at
 * SCHED_FIFO `priority` (falls back to default scheduling if not allowed).
 * Returns NULL and sets *err (positive errno) on failure. */
sensor_link_t *sensor_link_open(const char *path, int priority, int *err);
void sensor_link_close(sensor_link_t *l);

/* Next frame, waiting until deadline_ns at most (sensor_now_ns() clock;
 * UINT64_MAX = no deadline). Returns 1 with a frame, 0 on timeout. */
int sensor_link_next(sensor_link_t *l, uint64_t deadline_ns, sensor_frame_t *f, uint64_t *arrival_ns);
/* Drops queued frames. */
void sensor_link_flush(sensor_link_t *l);
/* Writes an ASCII command ("STOP", "START", "RATE=50", "FAULT=stuck").
 * Returns 0 or -errno. */
int sensor_link_command(sensor_link_t *l, const char *cmd);

/* Counters for logs. */
uint64_t sensor_link_frames(const sensor_link_t *l);
uint64_t sensor_link_dropped(const sensor_link_t *l);   /* queue overflow     */
uint32_t sensor_link_reopens(const sensor_link_t *l);   /* device reconnects  */
int sensor_link_rt_applied(const sensor_link_t *l);

/* Monotonic time in ns, on the same clock as sensor_frame_ns(). */
uint64_t sensor_now_ns(void);
/* A frame's capture time (timestamp_cycles) in ns. */
uint64_t sensor_frame_ns(const sensor_frame_t *f);

/* Called on every supervisor state change. */
typedef void (*sup_change_fn)(const sup_t *s, sup_state_t from, uint64_t now_ns, void *ctx);

/* Feeds the supervisor until it reaches `stop_at`, until_ns passes, or
 * *stop becomes non-zero (may be NULL). Returns the supervisor's state. */
sup_state_t sup_pump(sensor_link_t *l, sup_t *s, uint64_t until_ns, sup_state_t stop_at,
                     const volatile sig_atomic_t *stop, sup_change_fn on_change, void *ctx);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_SENSOR_LINK_H */
