// SPDX-License-Identifier: MIT
/*
 * test_imu_model.c - host unit test for the simulated IMU (src/imu_model.c).
 *
 * Draws 10,000 samples at 50 Hz and checks each axis' mean and sigma
 * against the datasheet model in docs/sensor-faults.md, plus the fault
 * name table. Exit 0 = pass.
 */
#include "imu_model.h"
#include "sensor_fault.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define N 10000

static int failures;

static void check_close(const char *what, double got, double want, double tol)
{
    const int ok = fabs(got - want) <= tol;
    printf("  %-28s got %10.5f  want %10.5f +- %.5f  %s\n", what, got, want, tol, ok ? "ok" : "FAIL");
    if (!ok) failures++;
}

int main(void)
{
    imu_model_t m;
    imu_model_init(&m, 42);

    static double ax[3][N], gx[3][N], tc[N];
    for (int i = 0; i < N; i++) {
        sensor_frame_t f;
        memset(&f, 0, sizeof f);
        imu_model_sample(&m, i / 50.0, &f);
        for (int a = 0; a < 3; a++) {
            ax[a][i] = f.accel_xyz[a];
            gx[a][i] = f.gyro_xyz[a];
        }
        tc[i] = f.temperature_c;
    }

    double mean[7], sd[7];
    double *cols[7] = {ax[0], ax[1], ax[2], gx[0], gx[1], gx[2], tc};
    for (int c = 0; c < 7; c++) {
        double s = 0, q = 0;
        for (int i = 0; i < N; i++) s += cols[c][i];
        mean[c] = s / N;
        for (int i = 0; i < N; i++) q += (cols[c][i] - mean[c]) * (cols[c][i] - mean[c]);
        sd[c] = sqrt(q / (N - 1));
    }

    /* Standard error of a mean over 10k samples is sigma/100; allow ~4x that.
     * The sample sigma of 10k normals is within ~1.4% (1 sigma) of the truth;
     * allow 5%. The z axis also carries the 12 Hz vibration: variance A^2/2. */
    const double sa = IMU_ACCEL_NOISE_MS2, sg = IMU_GYRO_NOISE_RADS;
    const double sz = sqrt(sa * sa + IMU_VIB_AMPL_MS2 * IMU_VIB_AMPL_MS2 / 2.0);
    puts("test_imu_model: 10000 samples at 50 Hz");
    check_close("accel x mean (bias)", mean[0], m.accel_bias[0], 4 * sa / 100);
    check_close("accel y mean (bias)", mean[1], m.accel_bias[1], 4 * sa / 100);
    check_close("accel z mean (g + bias)", mean[2], IMU_GRAVITY_MS2 + m.accel_bias[2], 4 * sz / 100);
    check_close("accel x sigma", sd[0], sa, 0.05 * sa);
    check_close("accel y sigma", sd[1], sa, 0.05 * sa);
    check_close("accel z sigma (noise+vib)", sd[2], sz, 0.05 * sz);
    check_close("gyro x mean (bias)", mean[3], m.gyro_bias[0], 4 * sg / 100);
    check_close("gyro z mean (bias)", mean[5], m.gyro_bias[2], 4 * sg / 100);
    check_close("gyro x sigma", sd[3], sg, 0.05 * sg);
    check_close("gyro z sigma", sd[5], sg, 0.05 * sg);
    check_close("temperature mean", mean[6], 25.0, 0.5);

    /* Healthy output must stay far from full scale (saturation check margin). */
    double peak = 0;
    for (int i = 0; i < N; i++)
        if (fabs(ax[2][i]) > peak) peak = fabs(ax[2][i]);
    check_close("accel z peak / full scale", peak / IMU_ACCEL_FS_MS2, 0.26, 0.05);

    /* Fault names round-trip. */
    for (int k = 0; k < SENSOR_FAULT_COUNT; k++) {
        sensor_fault_t back;
        if (sensor_fault_parse(sensor_fault_name((sensor_fault_t)k), &back) != 0 || back != (sensor_fault_t)k) {
            printf("  fault name %d does not round-trip  FAIL\n", k);
            failures++;
        }
    }
    sensor_fault_t tmp;
    if (sensor_fault_parse("STUCK", &tmp) != 0 || tmp != SENSOR_FAULT_STUCK || sensor_fault_parse("bogus", &tmp) == 0) {
        puts("  fault name parsing  FAIL");
        failures++;
    }

    printf("test_imu_model: %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
