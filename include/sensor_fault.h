// SPDX-License-Identifier: MIT
/*
 * sensor_fault.h - fault injector for the simulated IMU (docs/sensor-faults.md).
 *
 * sensor_resmgr runs every produced frame through sensor_fault_apply(). The
 * host tests use the same code, so the faults the supervisor is tested
 * against on the host are exactly the ones the VM demo injects.
 *
 * Portable C11, no QNX headers.
 */
#ifndef QPULSE_SENSOR_FAULT_H
#define QPULSE_SENSOR_FAULT_H

#include <stdint.h>

#include "ipc_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Injected fault magnitudes (docs/sensor-faults.md, "Injected faults"). */
#define FAULT_DRIFT_RATE_MS2_PER_S 2.0   /* accel z bias growth, accelerated for the demo */
#define FAULT_NOISE_ACCEL_MS2      3.0   /* EMI burst sigma on every accel axis           */
#define FAULT_NOISE_GYRO_RADS      0.5   /* EMI burst sigma on every gyro axis            */
#define FAULT_JITTER_SKIP_PROB     0.5   /* chance a sample tick is lost                  */
#define FAULT_JITTER_MAX_SKIPS     2     /* never more than this many ticks in a row      */

typedef struct sensor_fault_state {
    sensor_fault_t fault;
    double         t_start_s;  /* when the current fault was injected */
    int            have_last;  /* last_out holds a frame              */
    sensor_frame_t last_out;   /* last frame actually emitted         */
    sensor_frame_t frozen;     /* STUCK: values captured at onset     */
    int            skips;      /* JITTER: consecutive skipped ticks   */
    uint64_t       rng;
    int            have_spare;
    double         spare;
} sensor_fault_state_t;

void sensor_fault_init(sensor_fault_state_t *st, uint64_t seed);

/* Select a fault (SENSOR_FAULT_NONE clears it). Returns 0, or -1 if out of range. */
int sensor_fault_set(sensor_fault_state_t *st, sensor_fault_t fault, double t_now_s);

/* Modify a freshly sampled frame for the active fault. Returns 1 if the frame
 * should be delivered, 0 if the fault suppresses it (DROPOUT, JITTER skip).
 * Frames that are delivered while a fault is active get STATUS_FAULT_INJECTED. */
int sensor_fault_apply(sensor_fault_state_t *st, double t_now_s, sensor_frame_t *f);

/* "none", "stuck", "drift", "noise", "saturation", "dropout", "jitter". */
const char *sensor_fault_name(sensor_fault_t fault);
/* Case-insensitive name -> fault. Returns 0, or -1 if unknown. */
int sensor_fault_parse(const char *name, sensor_fault_t *out);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_SENSOR_FAULT_H */
