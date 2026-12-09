// SPDX-License-Identifier: MIT
#include "imu_model.h"
#include <math.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define GRAVITY_MPS2 9.81

/* Deterministic xorshift32 PRNG -> uniform double in (0, 1] */
static double next_uniform(uint32_t *state) {
    uint32_t x = *state;
    if (x == 0) x = 0x6D2B79F5u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return ((double)x + 1.0) / 4294967296.0;
}

/* Box-Muller transform -> standard normal N(0, 1) */
static double next_gaussian(uint32_t *state) {
    double u1 = next_uniform(state);
    double u2 = next_uniform(state);
    return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

void imu_model_init(imu_model_t *m, uint32_t seed) {
    m->rng_state         = (seed != 0) ? seed : 12345u;
    m->sample_rate_hz    = 100.0;
    m->noise_sigma_accel = 0.03;   /* Matches docs/sensor-faults.md */
    m->noise_sigma_gyro  = 0.001;  /* ~0.05 deg/s RMS */
    m->bias_ax           = 0.02;   /* Small static bias (m/s^2) */
    m->bias_ay           = -0.015;
    m->bias_az           = 0.03;
    m->vib_amp_z         = 0.05;   /* Vertical road vibration amplitude */
    m->vib_freq_hz       = 15.0;   /* Typical 15 Hz suspension/road frequency */
    m->sample_index      = 0;
}

imu_sample_t imu_model_next(imu_model_t *m) {
    imu_sample_t s;
    double t = (double)m->sample_index / m->sample_rate_hz;
    double road_vib = m->vib_amp_z * sin(2.0 * M_PI * m->vib_freq_hz * t);

    s.ax = m->bias_ax + m->noise_sigma_accel * next_gaussian(&m->rng_state);
    s.ay = m->bias_ay + m->noise_sigma_accel * next_gaussian(&m->rng_state);
    s.az = GRAVITY_MPS2 + m->bias_az + road_vib
         + m->noise_sigma_accel * next_gaussian(&m->rng_state);

    s.gx = m->noise_sigma_gyro * next_gaussian(&m->rng_state);
    s.gy = m->noise_sigma_gyro * next_gaussian(&m->rng_state);
    s.gz = m->noise_sigma_gyro * next_gaussian(&m->rng_state);

    m->sample_index++;
    return s;
}