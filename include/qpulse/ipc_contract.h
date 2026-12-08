// SPDX-License-Identifier: MIT
/*
 * ipc_contract.h - shared IPC contract for QPulse (all four engineers).
 *
 * STATUS: DRAFT v1, proposed by Engineer 3. Freeze this in the first hour;
 * after that, any change bumps QP_CONTRACT_VERSION and needs sign-off from
 * every owner (E1 resmgr, E2 transport, E3 middleware, E4 build/bench).
 *
 * Plain C so the resource manager (E1) and transport (E2) can include it.
 */
#ifndef QPULSE_IPC_CONTRACT_H
#define QPULSE_IPC_CONTRACT_H

#include <stdint.h>

#ifdef __QNXNTO__
#include <sys/neutrino.h> /* _PULSE_CODE_MINAVAIL / _PULSE_CODE_MAXAVAIL */
#else
/* Host builds only: values mirror <sys/neutrino.h> so code compiles off-target. */
#define _PULSE_CODE_MINAVAIL 0
#define _PULSE_CODE_MAXAVAIL 127
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define QP_CONTRACT_VERSION 1u

/* ---- Pulse codes (user range is _PULSE_CODE_MINAVAIL.._PULSE_CODE_MAXAVAIL) ---- */
#define QP_PULSE_DATA_READY (_PULSE_CODE_MINAVAIL + 0) /* value = latest seq (low bits) */
#define QP_PULSE_STOP       (_PULSE_CODE_MINAVAIL + 1) /* ask a subscriber loop to exit  */
#define QP_PULSE_SENSOR_IRQ (_PULSE_CODE_MINAVAIL + 2) /* reserved for E1 (resmgr)      */

/* ---- Names ---- */
#define QP_NAME_PREFIX "qpulse/"  /* name_attach(): /dev/name/local/qpulse/<topic> */
#define QP_SHM_PREFIX  "/qpulse_" /* shm_open():    /dev/shmem/qpulse_<topic>      */
#define QP_DEVICE_PATH "/dev/sensor0"

/* ---- Sizes (fixed-size messages keep the zero-copy path serialization-free) ---- */
#define QP_MAX_PAYLOAD 256u /* bytes per message payload                  */
#define QP_RING_SLOTS  64u  /* per-subscriber ring depth, must be power of 2 */

/* ---- Priority bands (SCHED_FIFO) ----
 * Keep everything <= 63: above that needs PROCMGR_AID_PRIORITY on QNX 8.0.
 * 254/255 belong to kernel interrupt threads; never use them. */
#define QP_PRIO_SENSOR_SUB 50 /* highest app priority: consumes sensor data   */
#define QP_PRIO_CONTROL    40
#define QP_PRIO_PUBLISHER  20
#define QP_PRIO_LOGGING    10

/* ---- Topic IDs ---- */
enum qp_topic_id {
    QP_TOPIC_SENSOR_RAW = 1,
    QP_TOPIC_CONTROL_CMD = 2,
};

/* Header in front of every payload in a ring slot. 24 bytes, no padding. */
typedef struct qp_msg_header {
    uint32_t topic_id;   /* enum qp_topic_id                       */
    uint32_t size;       /* payload bytes actually used            */
    uint64_t seq;        /* per-publisher, starts at 1, monotonic  */
    uint64_t publish_ns; /* CLOCK_MONOTONIC at publish (for E4)    */
} qp_msg_header_t;

/* Example payload for the sensor topic (E1 produces, E3 delivers). */
typedef struct qp_sensor_sample {
    uint32_t channel;
    int32_t  value;
    uint64_t sample_ns;
} qp_sensor_sample_t;

#ifdef __cplusplus
} /* extern "C" */
static_assert(sizeof(qp_msg_header_t) == 24, "header layout is part of the contract");
static_assert((QP_RING_SLOTS & (QP_RING_SLOTS - 1)) == 0, "QP_RING_SLOTS must be a power of 2");
static_assert(QP_PULSE_STOP <= _PULSE_CODE_MAXAVAIL, "pulse code out of user range");
static_assert(QP_PRIO_SENSOR_SUB <= 63, "stay in the unprivileged priority range");
#endif

#endif /* QPULSE_IPC_CONTRACT_H */
