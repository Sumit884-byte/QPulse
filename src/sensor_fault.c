// SPDX-License-Identifier: MIT
/* sensor_fault.c - fault injector for the simulated IMU. See sensor_fault.h. */
#include "sensor_fault.h"
#include "imu_model.h"

#include <ctype.h>
#include <string.h>

static const char *const fault_names[SENSOR_FAULT_COUNT] = {
    "none", "stuck", "drift", "noise", "saturation", "dropout", "jitter",
};

void sensor_fault_init(sensor_fault_state_t *st, uint64_t seed)
{
    memset(st, 0, sizeof *st);
    st->fault = SENSOR_FAULT_NONE;
    st->rng = seed ? seed : UINT64_C(0xD1B54A32D192ED03);
}

int sensor_fault_set(sensor_fault_state_t *st, sensor_fault_t fault, double t_now_s)
{
    if ((int)fault < 0 || fault >= SENSOR_FAULT_COUNT)
        return -1;
    st->fault = fault;
    st->t_start_s = t_now_s;
    st->skips = 0;
    if (fault == SENSOR_FAULT_STUCK && st->have_last)
        st->frozen = st->last_out; /* freeze at the last value the bus delivered */
    else
        memset(&st->frozen, 0, sizeof st->frozen);
    return 0;
}

static double normal(sensor_fault_state_t *st)
{
    return imu_rand_normal(&st->rng, &st->have_spare, &st->spare);
}

int sensor_fault_apply(sensor_fault_state_t *st, double t_now_s, sensor_frame_t *f)
{
    const double dt = t_now_s - st->t_start_s;

    switch (st->fault) {
    case SENSOR_FAULT_NONE:
        break;
    case SENSOR_FAULT_STUCK:
        if (!st->have_last) { /* nothing delivered yet: freeze at this frame */
            st->frozen = *f;
            st->have_last = 1;
        }
        memcpy(f->accel_xyz, st->frozen.accel_xyz, sizeof f->accel_xyz);
        memcpy(f->gyro_xyz, st->frozen.gyro_xyz, sizeof f->gyro_xyz);
        f->temperature_c = st->frozen.temperature_c;
        break;
    case SENSOR_FAULT_DRIFT:
        f->accel_xyz[2] += (float)(FAULT_DRIFT_RATE_MS2_PER_S * (dt > 0 ? dt : 0));
        break;
    case SENSOR_FAULT_NOISE:
        for (int i = 0; i < 3; i++) {
            f->accel_xyz[i] += (float)(FAULT_NOISE_ACCEL_MS2 * normal(st));
            f->gyro_xyz[i] += (float)(FAULT_NOISE_GYRO_RADS * normal(st));
        }
        break;
    case SENSOR_FAULT_SATURATION:
        f->accel_xyz[2] = (float)IMU_ACCEL_FS_MS2; /* output pinned at the rail */
        f->gyro_xyz[2] = (float)IMU_GYRO_FS_RADS;
        break;
    case SENSOR_FAULT_DROPOUT:
        return 0;
    case SENSOR_FAULT_JITTER:
        if (st->skips < FAULT_JITTER_MAX_SKIPS && imu_rand_uniform(&st->rng) < FAULT_JITTER_SKIP_PROB) {
            st->skips++;
            return 0;
        }
        st->skips = 0;
        break;
    default:
        break;
    }

    /* Keep the output inside what a real converter can report. */
    for (int i = 0; i < 3; i++) {
        if (f->accel_xyz[i] > (float)IMU_ACCEL_FS_MS2) f->accel_xyz[i] = (float)IMU_ACCEL_FS_MS2;
        if (f->accel_xyz[i] < (float)-IMU_ACCEL_FS_MS2) f->accel_xyz[i] = (float)-IMU_ACCEL_FS_MS2;
        if (f->gyro_xyz[i] > (float)IMU_GYRO_FS_RADS) f->gyro_xyz[i] = (float)IMU_GYRO_FS_RADS;
        if (f->gyro_xyz[i] < (float)-IMU_GYRO_FS_RADS) f->gyro_xyz[i] = (float)-IMU_GYRO_FS_RADS;
    }
    if (st->fault != SENSOR_FAULT_NONE)
        f->status_flags |= STATUS_FAULT_INJECTED;
    st->last_out = *f;
    st->have_last = 1;
    return 1;
}

const char *sensor_fault_name(sensor_fault_t fault)
{
    if ((int)fault < 0 || fault >= SENSOR_FAULT_COUNT)
        return "unknown";
    return fault_names[fault];
}

int sensor_fault_parse(const char *name, sensor_fault_t *out)
{
    if (name == NULL || out == NULL)
        return -1;
    for (int i = 0; i < SENSOR_FAULT_COUNT; i++) {
        const char *a = name, *b = fault_names[i];
        while (*a && *b && tolower((unsigned char)*a) == *b) {
            a++;
            b++;
        }
        if (*a == '\0' && *b == '\0') {
            *out = (sensor_fault_t)i;
            return 0;
        }
    }
    return -1;
}
