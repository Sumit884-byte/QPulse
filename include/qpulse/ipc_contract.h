// SPDX-License-Identifier: MIT
/*
 * qpulse/ipc_contract.h - middleware part of the QPulse IPC contract.
 *
 * This header used to be a second, competing ipc_contract.h with the same
 * include guard and the same QP_CONTRACT_VERSION as include/ipc_contract.h,
 * so whichever was included first silently won. It now EXTENDS the single
 * contract instead: it includes include/ipc_contract.h (device path, devctl
 * commands, sensor_frame_t, the version) and adds only what the pub/sub
 * middleware needs on top. Pulse codes are allocated from one table in
 * include/ipc_contract.h, so they can never collide.
 *
 * Plain C so the resource manager (E1) and transport (E2) can include it.
 */
#ifndef QPULSE_MIDDLEWARE_CONTRACT_H
#define QPULSE_MIDDLEWARE_CONTRACT_H

#include "../ipc_contract.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Pulse codes (aliases into the one table in include/ipc_contract.h) ---- */
#define QP_PULSE_DATA_READY PULSE_RING_DATA_READY   /* value = latest seq (low bits) */
#define QP_PULSE_STOP       PULSE_SUBSCRIBER_STOP   /* ask a subscriber loop to exit  */
#define QP_PULSE_SENSOR_IRQ PULSE_SENSOR_TIMER_TICK /* E1's sampling tick            */

/* ---- Names ---- */
#define QP_NAME_PREFIX "qpulse/"        /* name_attach(): /dev/name/local/qpulse/<topic> */
#define QP_SHM_PREFIX  "/qpulse_"       /* shm_open():    /dev/shmem/qpulse_<topic>      */
#define QP_DEVICE_PATH DCMD_DEVICE_PATH /* "/dev/sensor0"                                */

/* ---- Sizes (fixed-size messages keep the zero-copy path serialization-free) ---- */
#define QP_MAX_PAYLOAD 256u /* bytes per message payload                  */
#define QP_RING_SLOTS  64u  /* per-subscriber ring depth, must be power of 2 */

/* ---- Priority bands (SCHED_FIFO) ----
 * Keep everything <= 63: above that needs PROCMGR_AID_PRIORITY on QNX 8.0.
 * 254/255 belong to kernel interrupt threads; never use them. */
#define QP_PRIO_SUPERVISOR 55 /* safety supervisor: must preempt everything else */
#define QP_PRIO_SENSOR_SUB 50 /* consumes sensor data                            */
#define QP_PRIO_CONTROL    40
#define QP_PRIO_PUBLISHER  20
#define QP_PRIO_LOGGING    10

/* ---- Topic IDs ---- */
enum qp_topic_id {
    QP_TOPIC_SENSOR_RAW = 1,
    QP_TOPIC_CONTROL_CMD = 2,
    QP_TOPIC_SAFETY_STATE = 3,
};

/* Header in front of every payload in a ring slot. 24 bytes, no padding. */
typedef struct qp_msg_header {
    uint32_t topic_id;   /* enum qp_topic_id                       */
    uint32_t size;       /* payload bytes actually used            */
    uint64_t seq;        /* per-publisher, starts at 1, monotonic  */
    uint64_t publish_ns; /* CLOCK_MONOTONIC at publish (for E4)    */
} qp_msg_header_t;

/* Compact sample used by the middleware tests and benchmarks. The device
 * itself produces sensor_frame_t (48 bytes), which also fits a ring slot. */
typedef struct qp_sensor_sample {
    uint32_t channel;
    int32_t  value;
    uint64_t sample_ns;
} qp_sensor_sample_t;

#ifdef __cplusplus
} /* extern "C" */
static_assert(sizeof(qp_msg_header_t) == 24, "header layout is part of the contract");
static_assert(sizeof(sensor_frame_t) <= QP_MAX_PAYLOAD, "a device frame must fit one ring slot");
static_assert((QP_RING_SLOTS & (QP_RING_SLOTS - 1)) == 0, "QP_RING_SLOTS must be a power of 2");
static_assert(QP_PULSE_STOP <= _PULSE_CODE_MAXAVAIL, "pulse code out of user range");
static_assert(QP_PRIO_SUPERVISOR <= 63, "stay in the unprivileged priority range");
#else
_Static_assert(sizeof(qp_msg_header_t) == 24, "header layout is part of the contract");
_Static_assert(sizeof(sensor_frame_t) <= QP_MAX_PAYLOAD, "a device frame must fit one ring slot");
#endif

#endif /* QPULSE_MIDDLEWARE_CONTRACT_H */
