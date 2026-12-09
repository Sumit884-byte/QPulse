// SPDX-License-Identifier: MIT
/* imu_model.c - realistic simulated MEMS IMU signal. See imu_model.h. */
#include "imu_model.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

double imu_rand_uniform(uint64_t *state)
{
    /* xorshift64* (Vigna): small, fast, good enough for test signals. */
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return (double)((x * UINT64_C(2685821657736338717)) >> 11) * (1.0 / 9007199254740992.0);
}

double imu_rand_normal(uint64_t *state, int *have_spare, double *spare)
{
    if (*have_spare) {
        *have_spare = 0;
        return *spare;
    }
    double u1;
    do {
        u1 = imu_rand_uniform(state);
    } while (u1 <= 1e-300);
    const double u2 = imu_rand_uniform(state);
    const double r = sqrt(-2.0 * log(u1));
    *spare = r * sin(2.0 * M_PI * u2);
    *have_spare = 1;
    return r * cos(2.0 * M_PI * u2);
}

void imu_model_init(imu_model_t *m, uint64_t seed)
{
    memset(m, 0, sizeof *m);
    /* One plausible part: offsets well inside the datasheet tolerances. */
    m->accel_bias[0] = 0.049;   /*  5 mg */
    m->accel_bias[1] = -0.029;  /* -3 mg */
    m->accel_bias[2] = 0.078;   /*  8 mg */
    m->gyro_bias[0] = 0.0021;   /*  0.12 dps */
    m->gyro_bias[1] = -0.0012;  /* -0.07 dps */
    m->gyro_bias[2] = 0.0030;   /*  0.17 dps */
    m->accel_noise = IMU_ACCEL_NOISE_MS2;
    m->gyro_noise = IMU_GYRO_NOISE_RADS;
    m->vib_ampl = IMU_VIB_AMPL_MS2;
    m->vib_freq_hz = IMU_VIB_FREQ_HZ;
    m->rng = seed ? seed : UINT64_C(0x9E3779B97F4A7C15);
}

static double clampd(double v, double fs)
{
    return v > fs ? fs : (v < -fs ? -fs : v);
}

void imu_model_sample(imu_model_t *m, double t_s, sensor_frame_t *f)
{
    double n[7];
    for (int i = 0; i < 7; i++)
        n[i] = imu_rand_normal(&m->rng, &m->have_spare, &m->spare);

    const double vib = m->vib_ampl * sin(2.0 * M_PI * m->vib_freq_hz * t_s);
    const double accel[3] = {
        m->accel_bias[0] + m->accel_noise * n[0],
        m->accel_bias[1] + m->accel_noise * n[1],
        IMU_GRAVITY_MS2 + m->accel_bias[2] + vib + m->accel_noise * n[2],
    };
    for (int i = 0; i < 3; i++) {
        /* A real converter clips at full scale; a healthy signal never gets close. */
        f->accel_xyz[i] = (float)clampd(accel[i], IMU_ACCEL_FS_MS2);
        f->gyro_xyz[i] = (float)clampd(m->gyro_bias[i] + m->gyro_noise * n[3 + i], IMU_GYRO_FS_RADS);
    }
    f->temperature_c = (float)(25.0 + 0.5 * sin(2.0 * M_PI * t_s / 600.0) + IMU_TEMP_NOISE_C * n[6]);
}
