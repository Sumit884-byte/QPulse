// SPDX-License-Identifier: MIT
/*
 * test_client.c - Standalone POSIX test client for /dev/sensor0
 *
 * Engineer 4: Test & Bench
 * Opens /dev/sensor0 as a normal POSIX file, exercises devctl/read/write,
 * and prints frame data.
 *
 * Usage:    ./test_client
 *   or:     ./test_client <rate_hz>
 *
 * Actions:
 *   1. Opens /dev/sensor0
 *   2. Sets sample rate to 50 Hz (or argument)
 *   3. Reads 20 sensor_frame_t frames
 *   4. Prints sequence_id, timestamp_cycles, sensor values
 *   5. Queries DCMD_SENSOR_GET_STATUS
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <devctl.h>
#include <time.h>
#include <sys/types.h>

#include "ipc_contract.h"

/* ====================================================================== */
/* Forward declarations                                                   */
/* ====================================================================== */

static void show_usage(const char *progname);

/* ====================================================================== */
/* Main                                                                   */
/* ====================================================================== */

int main(int argc, char *argv[])
{
    int                 fd;           /* /dev/sensor0 file descriptor   */
    sensor_frame_t      frame;        /* latest frame read              */
    sensor_status_t     status;       /* devctl status struct           */
    uint32_t            rate = 50;    /* requested sampling rate        */
    int                 nframes;      /* number of frames to read       */
    int                 i;
    ssize_t             nbytes;
    char               *rate_arg = NULL;
    uint64_t            last_seq = 0;
    int                 failures = 0;
    int                 err;

    /* ---- Parse arguments ---- */
    if (argc > 2) {
        show_usage(argv[0]);
        return 1;
    }

    if (argc == 2) {
        rate_arg = argv[1];
        /* Validate rate: must be a number 1-1000 */
        char *endp;
        long val = strtol(rate_arg, &endp, 10);
        if (endp == rate_arg || *endp != '\0' || val < 1 || val > 1000) {
            fprintf(stderr, "ERROR: RATE must be an integer in [1..1000]\n");
            show_usage(argv[0]);
            return 1;
        }
        rate = (uint32_t)val;
    }

    /* ---- Open /dev/sensor0 ---- */
    fd = open(DCMD_DEVICE_PATH, O_RDWR);
    if (fd == -1) {
        fprintf(stderr, "ERROR: failed to open %s: %s\n", DCMD_DEVICE_PATH,
                strerror(errno));
        return 1;
    }
    printf("Opened %s successfully\n", DCMD_DEVICE_PATH);

    /* ---- Set sample rate via devctl DCMD_SENSOR_SET_RATE ---- */
    if ((err = devctl(fd, DCMD_SENSOR_SET_RATE, &rate, sizeof(rate), NULL)) != EOK) {
        fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_SET_RATE %u): %s\n",
                rate, strerror(err));
        failures++;
    }
    else {
        printf("Set sample rate to %u Hz\n", rate);
    }

    /* ---- Read 20 sensor_frame_t frames ---- */
    nframes = 20;

    printf("\n--- Reading %d frames from /dev/sensor0 ---\n", nframes);
    printf("%-12s %-18s %-10s %-10s %-10s %-10s %-8s\n",
           "seq_id", "timestamp_cycles", "accel_x", "accel_y", "accel_z", "gyro_x", "status");

    for (i = 0; i < nframes; i++) {
        /* Read one sensor_frame_t (blocking, since O_NONBLOCK not set) */
        do {
            nbytes = read(fd, &frame, sizeof frame);
        } while (nbytes == -1 && errno == EINTR);

        if (nbytes <= 0) {
            fprintf(stderr, "Frame %d: read error or EOF: %s\n",
                    i, nbytes == 0 ? "unexpected EOF" : strerror(errno));
            failures++;
            break;
        }

        if (nbytes != (ssize_t)sizeof frame) {
            fprintf(stderr, "Frame %d: short read (%zd != %zu bytes)\n",
                    i, nbytes, sizeof(sensor_frame_t));
            failures++;
            break;
        }

        /* A blocking read returns the next sample, so ids must increase. */
        if (frame.sequence_id <= last_seq) {
            fprintf(stderr, "Frame %d: sequence_id %llu did not increase\n",
                    i, (unsigned long long)frame.sequence_id);
            failures++;
        }
        last_seq = frame.sequence_id;

        /* Print frame data */
        printf("%-12llu %-18llu %-10.3f %-10.3f %-10.3f %-10.3f %#06x\n",
               (unsigned long long)frame.sequence_id,
               (unsigned long long)frame.timestamp_cycles,
               frame.accel_xyz[0], frame.accel_xyz[1], frame.accel_xyz[2],
               frame.gyro_xyz[0],
               frame.status_flags);

        /* Brief pause to avoid flooding output if rate is very high */
        const struct timespec delay = {0, 20000000}; /* 20 ms */
        (void)nanosleep(&delay, NULL);
    }

    /* ---- Query DCMD_SENSOR_GET_STATUS ---- */
    memset(&status, 0, sizeof(status));
    if ((err = devctl(fd, DCMD_SENSOR_GET_STATUS, &status, sizeof(status), NULL)) != EOK) {
        fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_GET_STATUS): %s\n",
                strerror(err));
        failures++;
    }
    else {
        printf("\n--- DCMD_SENSOR_GET_STATUS ---\n");
        printf("  sample_rate_hz:    %u\n", status.sample_rate_hz);
        printf("  total_samples:     %llu\n",
               (unsigned long long)status.total_samples);
        printf("  overrun_count:     %u\n", status.overrun_count);
        printf("  active_mode:       %u (0=simulated, 1=hardware)\n",
               (unsigned int)status.active_mode);
        if (status.sample_rate_hz != rate) {
            fprintf(stderr, "ERROR: status reports %u Hz, expected %u Hz\n",
                    status.sample_rate_hz, rate);
            failures++;
        }
    }

    /* ---- Close and exit ---- */
    close(fd);
    printf("\nDone. %s\n", failures ? "FAILED" : "PASS");

    return failures ? 1 : 0;
}

/* ====================================================================== */
/* Usage                                    */
/* ====================================================================== */

static void show_usage(const char *progname)
{
    fprintf(stderr, "Usage: %s [ <rate_hz> ]\n", progname);
    fprintf(stderr, "  <rate_hz>: sampling frequency in Hz (1-1000). Default: 50\n");
}