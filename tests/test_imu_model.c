// SPDX-License-Identifier: MIT
#include "imu_model.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define NUM_SAMPLES 10000

static void check_near(const char *label, double actual, double expected, double tol) {
    if (fabs(actual - expected) > tol) {
        fprintf(stderr, "FAIL %s: actual=%.5f, expected=%.5f (tol=%.5f)\n",
                label, actual, expected, tol);
        exit(1);
    }
    printf("PASS %s: actual=%.5f (expected=%.5f +/- %.5f)\n",
           label, actual, expected, tol);
}

int main(void) {
    imu_model_t model;
    imu_model_init(&model, 42u);

    double sum_x = 0.0, sum_y = 0.0, sum_z = 0.0;
    double sq_x = 0.0, sq_y = 0.0, sq_z = 0.0;

    for (int i = 0; i < NUM_SAMPLES; i++) {
        imu_sample_t s = imu_model_next(&model);
        sum_x += s.ax;  sq_x += s.ax * s.ax;
        sum_y += s.ay;  sq_y += s.ay * s.ay;
        sum_z += s.az;  sq_z += s.az * s.az;
    }

    double mean_x = sum_x / NUM_SAMPLES;
    double mean_y = sum_y / NUM_SAMPLES;
    double mean_z = sum_z / NUM_SAMPLES;

    double std_x = sqrt((sq_x / NUM_SAMPLES) - (mean_x * mean_x));
    double std_y = sqrt((sq_y / NUM_SAMPLES) - (mean_y * mean_y));
    double std_z = sqrt((sq_z / NUM_SAMPLES) - (mean_z * mean_z));

    /* Expected Z std combines white noise + road vibration RMS (amp / sqrt(2)) */
    double vib_rms = model.vib_amp_z / sqrt(2.0);
    double expected_std_z = sqrt(model.noise_sigma_accel * model.noise_sigma_accel
                                 + vib_rms * vib_rms);

    check_near("mean_ax", mean_x, model.bias_ax, 0.005);
    check_near("mean_ay", mean_y, model.bias_ay, 0.005);
    check_near("mean_az", mean_z, 9.81 + model.bias_az, 0.005);

    check_near("sigma_ax", std_x, model.noise_sigma_accel, 0.003);
    check_near("sigma_ay", std_y, model.noise_sigma_accel, 0.003);
    check_near("sigma_az", std_z, expected_std_z, 0.004);

    printf("All %d-sample IMU model checks passed.\n", NUM_SAMPLES);
    return 0;
}