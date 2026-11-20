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
#include <sys/ioctl.h>
#include <sys/types.h>

#include "ipc_contract.h"

/* ====================================================================== */
/* Forward declarations                                                   */
/* ====================================================================== */

static void show_usage(const char *progname);

/* Reopen /dev/sensor0 after the resource manager was killed/restarted.
 * Returns a fresh fd, or -1 on failure. */
static int reconnect(const char *path)
{
    int fd;
    for (int attempt = 0; attempt < 10; attempt++) {
        fd = open(path, O_RDWR);
        if (fd != -1)
            return fd;
        usleep(200000); /* 200 ms between retries */
    }
    return -1;
}

/* ====================================================================== */
/* Main                                                                   */
/* ====================================================================== */

int main(int argc, char *argv[])
{
    int                 fd;           /* /dev/sensor0 file descriptor   */
    sensor_frame_t      frame;        /* latest frame read              */
    sensor_status_t     status;       /* devctl status struct           */
    uint32_t            rate;         /* requested sampling rate        */
    int                 nframes;      /* number of frames to read       */
    int                 i;
    ssize_t             nbytes;
    char               *rate_arg = NULL;
    int                 reconnects = 0; /* E4-6: count RM kill-9 reconnects */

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
        if (*endp != '\0' || val < 1 || val > 1000) {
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
    if (rate != 0) {
        if (devctl(fd, DCMD_SENSOR_SET_RATE, &rate, sizeof(rate), NULL) == -1) {
            fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_SET_RATE %u): %s\n",
                    rate, strerror(errno));
        }
        else {
            printf("Set sample rate to %u Hz\n", rate);
        }
    }

    /* ---- Read 20 sensor_frame_t frames ---- */
    nframes = 20;

    printf("\n--- Reading %d frames from /dev/sensor0 ---\n", nframes);
    printf("%-12s %-18s %-10s %-10s %-10s %-10s %-8s\n",
           "seq_id", "timestamp_cycles", "accel_x", "accel_y", "accel_z", "gyro_x", "status");

    for (i = 0; i < nframes; i++) {
        /* Read one sensor_frame_t (blocking, since O_NONBLOCK not set) */
        nbytes = read(fd, &frame, sizeof(sensor_frame_t));

        if (nbytes <= 0) {
            /* E4-6: RM may have been kill--9'd; fd is now stale.
             * Reopen /dev/sensor0 and report RECONNECT. */
            if (errno == EIO || errno == EBADF || errno == ENXIO) {
                fprintf(stderr, "Frame %d: read lost (%s) — waiting for RM restart…\n",
                        i, strerror(errno));
                close(fd);
                fd = reconnect(DCMD_DEVICE_PATH);
                if (fd == -1) {
                    fprintf(stderr, "Frame %d: reconnect failed, giving up\n", i);
                    break;
                }
                reconnects++;
                printf(">>> RECONNECT #%d: reopened %s after RM restart\n",
                       reconnects, DCMD_DEVICE_PATH);
                i--; /* retry this frame */
                continue;
            }
            fprintf(stderr, "Frame %d: read error or EOF: %s\n",
                    i, strerror(errno));
            break;
        }

        if (nbytes != sizeof(sensor_frame_t)) {
            fprintf(stderr, "Frame %d: short read (%zd != %zu bytes)\n",
                    i, nbytes, sizeof(sensor_frame_t));
            break;
        }

        /* Print frame data */
        printf("%-12llu %-18llu %-10.3f %-10.3f %-10.3f %-10.3f %#06x\n",
               (unsigned long long)frame.sequence_id,
               (unsigned long long)frame.timestamp_cycles,
               frame.accel_xyz[0], frame.accel_xyz[1], frame.accel_xyz[2],
               frame.gyro_xyz[0],
               frame.status_flags);

        /* Brief pause to avoid flooding output if rate is very high */
        usleep(20000); /* 20 ms */
    }

    /* ---- Query DCMD_SENSOR_GET_STATUS ---- */
    memset(&status, 0, sizeof(status));
    if (devctl(fd, DCMD_SENSOR_GET_STATUS, &status, sizeof(status), NULL) == -1) {
        fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_GET_STATUS): %s\n",
                strerror(errno));
    }
    else {
        printf("\n--- DCMD_SENSOR_GET_STATUS ---\n");
        printf("  sample_rate_hz:    %u\n", status.sample_rate_hz);
        printf("  total_samples:     %llu\n",
               (unsigned long long)status.total_samples);
        printf("  overrun_count:     %u\n", status.overrun_count);
        printf("  active_mode:       %u (0=simulated, 1=hardware)\n",
               status.active_mode);
    }

    /* ---- Close and exit ---- */
    close(fd);
    if (reconnects > 0)
        printf("Reconnects total: %d (E4-6 fault-injection verified)\n", reconnects);
    printf("\nDone. Test client exiting.\n");

    return 0;
}

/* ====================================================================== */
/* Usage                                    */
/* ====================================================================== */

static void show_usage(const char *progname)
{
    fprintf(stderr, "Usage: %s [ <rate_hz> ]\n", progname);
    fprintf(stderr, "  <rate_hz>: sampling frequency in Hz (1-1000). Default: 50\n");
}