/*
 * ipc_contract.h - shared IPC contract for QNX SDP 8.0 pipeline (all four engineers).
 *
 * Status: FROZEN v1 - Engineer 1 (Resource Manager & Device Layer)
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
#include <sys/neutrino.h> /* _PULSE_CODE_MINAVAIL / _PULSE_CODE_MAXAVAIL */
#else
/* Host builds only: values mirror <sys/neutrino.h> so code compiles off-target. */
#define _PULSE_CODE_MINAVAIL 0
#define _PULSE_CODE_MAXAVAIL 127
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define QP_CONTRACT_VERSION 2u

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

/* ====================================================================== */
/* Custom devctl() Commands (class _DCMD_MISC)                           */
/* QNX direction macros: __DIOT = data TO the device (client -> driver),  */
/* __DIOF = data FROM the device (driver -> client), __DION = no data.    */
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
} sensor_status_t;

#define DCMD_SENSOR_GET_STATUS __DIOF(_DCMD_MISC, 2, sensor_status_t)

/* Reset all counters (sample total, overrun)                           */
#define DCMD_SENSOR_RESET_STATS __DION(_DCMD_MISC, 3)

/* ====================================================================== */
/* Packed Data Frame Struct (sensor_frame_t)                            */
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
#if defined(__QNXNTO__)
#if PULSE_EMERGENCY_STOP > _PULSE_CODE_MAXAVAIL
#error "PULSE_EMERGENCY_STEPOUT OF USER RANGE"
#endif
#endif

/* Verify struct size is as expected (adjust if padding changes).
 * 8 + 8 + 3*4 + 3*4 + 4 + 4 = 48 bytes, no padding. The original value (72)
 * could never hold, so every file including this header failed to compile.
 * Fixed by Member 1 (IPC); needs team sign-off per the contract rules. */
typedef char assert_sensor_frame_size[(sizeof(sensor_frame_t) == 48) ? 1 : -1];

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