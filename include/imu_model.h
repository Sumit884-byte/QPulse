// SPDX-License-Identifier: MIT
/*
 * imu_model.h - realistic simulated MEMS IMU signal for /dev/sensor0.
 *
 * Replaces the old deterministic sine "ramp". Each sample is
 *
 *   accel = gravity on +z + bias + white noise + road vibration on z
 *   gyro  = bias + white noise
 *   temp  = 25 degC + slow swing + white noise
 *
 * Every number comes from an InvenSense MPU-6050 class part configured for
 * +-4 g / +-250 deg/s with the 44 Hz digital low-pass filter; the derivation
 * is in docs/sensor-faults.md (section "Healthy signal model").
 *
 * Portable C11, no QNX headers: the same code runs in sensor_resmgr and in
 * the host unit tests.
 */
#ifndef QPULSE_IMU_MODEL_H
#define QPULSE_IMU_MODEL_H

#include <stdint.h>

#include "ipc_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

#define IMU_GRAVITY_MS2        9.80665  /* standard gravity                         */
#define IMU_ACCEL_FS_MS2       (4.0 * IMU_GRAVITY_MS2) /* +-4 g full scale           */
#define IMU_GYRO_FS_RADS       4.3633231 /* +-250 deg/s full scale                   */

/* White noise: noise density x sqrt(effective noise bandwidth).
 * Accel: 400 ug/sqrt(Hz) x sqrt(1.57 x 44 Hz) = 3.33 mg = 0.0327 m/s^2.
 * Gyro: 0.005 dps/sqrt(Hz) x sqrt(69 Hz) = 0.0415 dps = 7.25e-4 rad/s.     */
#define IMU_ACCEL_NOISE_MS2    0.0327
#define IMU_GYRO_NOISE_RADS    7.25e-4
#define IMU_TEMP_NOISE_C       0.02

/* Road vibration felt by a chassis-mounted IMU (wheel-hop band, 10-15 Hz). */
#define IMU_VIB_AMPL_MS2       0.15
#define IMU_VIB_FREQ_HZ        12.0

typedef struct imu_model {
    double   accel_bias[3]; /* m/s^2, fixed per part (inside the +-50/80 mg spec) */
    double   gyro_bias[3];  /* rad/s, fixed per part (inside the +-20 dps spec)   */
    double   accel_noise;   /* sigma, m/s^2                                        */
    double   gyro_noise;    /* sigma, rad/s                                        */
    double   vib_ampl;      /* m/s^2 peak on z                                     */
    double   vib_freq_hz;
    uint64_t rng;           /* xorshift64* state, never 0                          */
    int      have_spare;    /* Box-Muller produces normals in pairs                */
    double   spare;
} imu_model_t;

/* Datasheet-typical part. seed 0 is replaced by a fixed non-zero seed. */
void imu_model_init(imu_model_t *m, uint64_t seed);

/* Fills accel_xyz, gyro_xyz and temperature_c for time t_s (seconds since
 * start). Leaves sequence_id, timestamp_cycles and status_flags alone. */
void imu_model_sample(imu_model_t *m, double t_s, sensor_frame_t *f);

/* Standard normal N(0,1) and uniform [0,1) from the model's generator
 * (also used by the fault injector so one seed reproduces a whole run). */
double imu_rand_normal(uint64_t *state, int *have_spare, double *spare);
double imu_rand_uniform(uint64_t *state);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_IMU_MODEL_H */
