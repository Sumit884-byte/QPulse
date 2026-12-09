// SPDX-License-Identifier: MIT
/*
 * ipc_contract.h - THE shared IPC contract for the QPulse QNX SDP 8.0 pipeline.
 * include/qpulse/ipc_contract.h extends this file for the middleware; it no
 * longer defines a competing version of it.
 *
 * Status: FROZEN v3 - Engineer 1 (Resource Manager & Device Layer)
 *          Engineer 2 (IPC Server), Engineer 3 (Middleware), Engineer 4 (Test/Bench)
 *          Any change bumps QP_CONTRACT_VERSION and needs sign-off from all owners.
 *
 * Pure C11/QNX Neutrino 8.0 API. No Linux-specific headers.
 */
#ifndef QPULSE_IPC_CONTRACT_H
#define QPULSE_IPC_CONTRACT_H

#include <stdint.h>

/* QNX Neutrino detection */
#ifdef __QNXNTO__
#include <devctl.h>
#include <sys/neutrino.h> /* _PULSE_CODE_MINAVAIL / _PULSE_CODE_MAXAVAIL */
#else
/* Host builds only: values mirror <sys/neutrino.h> so code compiles off-target. */
#define _PULSE_CODE_MINAVAIL 0
#define _PULSE_CODE_MAXAVAIL 127
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* v3: one pulse-code table for device + middleware, fault injection,
 *     sensor_status_t.active_fault (fits the old padding: still 24 bytes). */
#define QP_CONTRACT_VERSION 3u

/* ====================================================================== */
/* Device & Namespace Paths                                               */
/* ====================================================================== */
/* Resource Manager device path (Engineer 1: resmgr attach point)         */
#define DCMD_DEVICE_PATH "/dev/sensor0"

/* QNX GNS/Name service path (Engineer 2: IPC server name_attach)         */
#define IPC_SERVICE_NAME "qnx_rt_pipeline_ipc"

/* Shared memory object name (Engineer 3: ring buffer SHM)                */
#define SHM_RING_NAME "/sensor_ring_shm"

/* ====================================================================== */
/* Pulse Codes (user range: _PULSE_CODE_MINAVAIL .. _PULSE_CODE_MAXAVAIL) */
/* ====================================================================== */
/* Periodic hardware/simulated sampling trigger                         */
#define PULSE_SENSOR_TIMER_TICK (_PULSE_CODE_MINAVAIL + 1)

/* Wakeup notification for ring buffer (Engineer 2)                     */
#define PULSE_RING_DATA_READY (_PULSE_CODE_MINAVAIL + 2)

/* Emergency stop pulse                                               */
#define PULSE_EMERGENCY_STOP (_PULSE_CODE_MINAVAIL + 3)

/* Ask a middleware subscriber loop to exit (qpulse/ipc_contract.h)     */
#define PULSE_SUBSCRIBER_STOP (_PULSE_CODE_MINAVAIL + 4)

/* ====================================================================== */
/* Custom devctl() Commands (_DCMD_MISC): __DIOT to driver, __DIOF from driver. */
/* ====================================================================== */
/* Sampling rate control: takes uint32_t sampling frequency in Hz (1-1000)*/
#define DCMD_SENSOR_SET_RATE __DIOT(_DCMD_MISC, 1, uint32_t)

/* Get status: returns struct with sample_rate_hz, total_samples, overrun,
   and active_mode (0=simulated waveform, 1=hardware MMIO/I2C)          */
typedef struct {
    uint32_t sample_rate_hz;
    uint64_t total_samples;
    uint32_t overrun_count;
    uint8_t  active_mode;
    uint8_t  active_fault;   /* sensor_fault_t currently injected (0 = none) */
} sensor_status_t;

#define DCMD_SENSOR_GET_STATUS __DIOF(_DCMD_MISC, 2, sensor_status_t)

/* Reset all counters (sample total, overrun)                           */
#define DCMD_SENSOR_RESET_STATS __DION(_DCMD_MISC, 3)

/* Fault injection (test builds and demos): takes a uint32_t sensor_fault_t.
 * The same faults can be set with write(): "FAULT=<name>", see below.     */
#define DCMD_SENSOR_SET_FAULT __DIOT(_DCMD_MISC, 4, uint32_t)

/* ====================================================================== */
/* Injectable sensor faults (definitions: docs/sensor-faults.md)          */
/* ====================================================================== */
typedef enum sensor_fault {
    SENSOR_FAULT_NONE       = 0, /* healthy                                 */
    SENSOR_FAULT_STUCK      = 1, /* output frozen at the last value         */
    SENSOR_FAULT_DRIFT      = 2, /* accelerometer bias grows linearly       */
    SENSOR_FAULT_NOISE      = 3, /* EMI noise burst (high variance)         */
    SENSOR_FAULT_SATURATION = 4, /* output clipped at full scale            */
    SENSOR_FAULT_DROPOUT    = 5, /* bus fault: no new frames                */
    SENSOR_FAULT_JITTER     = 6, /* uneven frame spacing                    */
    SENSOR_FAULT_COUNT
} sensor_fault_t;

/* sensor_frame_t.status_flags bits. STATUS_FAULT_INJECTED exists only so a
 * test log can show when a fault was active; the supervisor never reads it
 * (a real broken sensor would not announce itself).                    */
#define STATUS_ACQUIRING      (1u << 0)
#define STATUS_HW_MODE        (1u << 1)
#define STATUS_FAULT_INJECTED (1u << 2)

/* ====================================================================== */
/* Fixed-layout Data Frame Struct (sensor_frame_t)                      */
/* ====================================================================== */
/* One frame of 6-axis IMU + temperature, produced by E1 (resmgr) and
   consumed by E2/E3/E4 via read()/devctl(). Timestamp via ClockCycles(). */
typedef struct sensor_frame {
    uint64_t sequence_id;    /* monotonically increasing               */
    uint64_t timestamp_cycles; /* ClockCycles() at capture time          */
    float      accel_xyz[3]; /* X, Y, Z acceleration (m/s2 or raw)    */
    float      gyro_xyz[3];  /* X, Y, Z angular rate (rad/s or raw)   */
    float      temperature_c; /* Chip temperature in degrees C          */
    uint32_t status_flags;   /* bitmask of status flags                */
} sensor_frame_t;

/* ====================================================================== */
/* Static assertions (contract validation)                               */
/* ====================================================================== */

/* Verify pulse codes are within user range (host-build safe) */
#if PULSE_SENSOR_TIMER_TICK < _PULSE_CODE_MINAVAIL || PULSE_SUBSCRIBER_STOP > _PULSE_CODE_MAXAVAIL
#error "Sensor pulse codes are outside the user range"
#endif

/* The same wire layout is required in C11 and C++ consumers. */
#ifdef __cplusplus
static_assert(sizeof(sensor_frame_t) == 48, "sensor_frame_t must be 48 bytes");
static_assert(sizeof(sensor_status_t) == 24, "sensor_status_t layout changed");
#else
_Static_assert(sizeof(sensor_frame_t) == 48, "sensor_frame_t must be 48 bytes");
_Static_assert(sizeof(sensor_status_t) == 24, "sensor_status_t layout changed");
#endif

/* Verify devctl command codes are valid */
#if defined(__QNXNTO__)
#if !defined(DCMD_SENSOR_SET_RATE) || !defined(DCMD_SENSOR_GET_STATUS) || !defined(DCMD_SENSOR_RESET_STATS)
#error "All devctl commands must be defined"
#endif
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* QPULSE_IPC_CONTRACT_H */