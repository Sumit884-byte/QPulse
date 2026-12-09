// SPDX-License-Identifier: MIT
/*
 * test_client.c - Standalone POSIX test client for /dev/sensor0
 *
 * Engineer 4: Test & Bench
 * Opens /dev/sensor0 as a normal POSIX file, exercises devctl/read/write,
 * and prints frame data.
 *
 * Usage: ./test_client [rate_hz] [--frames N] [--reconnect-ms MS] [--expect-reconnect]
 *   rate_hz            sampling frequency 1-1000 (default 50)
 *   --frames N         frames to read (default 20)
 *   --reconnect-ms MS  if the device goes away (resource manager killed),
 *                      keep reopening it for up to MS ms, re-apply the rate
 *                      and carry on; prints ">>> RECONNECT #n"
 *   --expect-reconnect fail unless at least one reconnect happened (VM test)
 *
 * Actions:
 *   1. Opens /dev/sensor0
 *   2. Sets the sample rate with devctl DCMD_SENSOR_SET_RATE
 *   3. Reads N sensor_frame_t frames; sequence ids must increase (they
 *      restart after a reconnect, because a new resource manager restarts them)
 *   4. Queries DCMD_SENSOR_GET_STATUS and checks the reported rate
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
#include "qp_trace.h"

static void show_usage(const char *progname)
{
    fprintf(stderr, "Usage: %s [rate_hz 1-1000] [--frames N] [--reconnect-ms MS] [--expect-reconnect]\n",
            progname);
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int set_rate(int fd, uint32_t rate)
{
    int err = devctl(fd, DCMD_SENSOR_SET_RATE, &rate, sizeof(rate), NULL);
    if (err != EOK)
        fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_SET_RATE %u): %s\n", rate, strerror(err));
    else
        printf("Set sample rate to %u Hz\n", rate);
    return err;
}

/* Reopens the device for up to limit_ms. Returns the fd or -1. */
static int reopen(uint32_t limit_ms)
{
    const uint64_t t0 = now_ms();
    for (;;) {
        int fd = open(DCMD_DEVICE_PATH, O_RDWR);
        if (fd != -1)
            return fd;
        if (now_ms() - t0 >= limit_ms)
            return -1;
        const struct timespec backoff = {0, 20000000}; /* 20 ms */
        nanosleep(&backoff, NULL);
    }
}

int main(int argc, char *argv[])
{
    int                 fd;
    sensor_frame_t      frame;
    sensor_status_t     status;
    uint32_t            rate = 50;
    long                nframes = 20;
    long                reconnect_ms = 0;
    int                 expect_reconnect = 0;
    unsigned            reconnects = 0;
    uint64_t            last_seq = 0;
    int                 failures = 0;
    int                 err;

    for (int a = 1; a < argc; a++) {
        char *endp;
        if (strcmp(argv[a], "--frames") == 0 && a + 1 < argc) {
            nframes = strtol(argv[++a], &endp, 10);
            if (*endp != '\0' || nframes < 1 || nframes > 1000000) { show_usage(argv[0]); return 1; }
        } else if (strcmp(argv[a], "--reconnect-ms") == 0 && a + 1 < argc) {
            reconnect_ms = strtol(argv[++a], &endp, 10);
            if (*endp != '\0' || reconnect_ms < 0 || reconnect_ms > 600000) { show_usage(argv[0]); return 1; }
        } else if (strcmp(argv[a], "--expect-reconnect") == 0) {
            expect_reconnect = 1;
        } else {
            long val = strtol(argv[a], &endp, 10);
            if (endp == argv[a] || *endp != '\0' || val < 1 || val > 1000) {
                fprintf(stderr, "ERROR: RATE must be an integer in [1..1000]\n");
                show_usage(argv[0]);
                return 1;
            }
            rate = (uint32_t)val;
        }
    }

    fd = open(DCMD_DEVICE_PATH, O_RDWR);
    if (fd == -1) {
        fprintf(stderr, "ERROR: failed to open %s: %s\n", DCMD_DEVICE_PATH, strerror(errno));
        return 1;
    }
    printf("Opened %s successfully\n", DCMD_DEVICE_PATH);
    if (set_rate(fd, rate) != EOK)
        failures++;

    printf("\n--- Reading %ld frames from %s ---\n", nframes, DCMD_DEVICE_PATH);
    printf("%-12s %-18s %-10s %-10s %-10s %-10s %-8s\n",
           "seq_id", "timestamp_cycles", "accel_x", "accel_y", "accel_z", "gyro_x", "status");

    for (long i = 0; i < nframes; i++) {
        ssize_t nbytes;
        do {
            nbytes = read(fd, &frame, sizeof frame);
        } while (nbytes == -1 && errno == EINTR);

        if (nbytes <= 0 && reconnect_ms > 0) {
            /* The resource manager went away (e.g. kill -9): reopen and go on. */
            const int why = nbytes == 0 ? 0 : errno;
            const uint64_t t0 = now_ms();
            close(fd);
            fd = reopen((uint32_t)reconnect_ms);
            if (fd == -1) {
                fprintf(stderr, "Frame %ld: device gone (%s) and not back within %ld ms\n", i,
                        why ? strerror(why) : "EOF", reconnect_ms);
                failures++;
                break;
            }
            reconnects++;
            QP_TRACE(QP_EV_RECONNECT, reconnects, 0);
            printf(">>> RECONNECT #%u after %s, device back in %llu ms\n", reconnects,
                   why ? strerror(why) : "EOF", (unsigned long long)(now_ms() - t0));
            if (set_rate(fd, rate) != EOK)
                failures++;
            last_seq = 0; /* a new resource manager starts its sequence again */
            i--;          /* this frame was not read */
            continue;
        }
        if (nbytes <= 0) {
            fprintf(stderr, "Frame %ld: read error or EOF: %s\n",
                    i, nbytes == 0 ? "unexpected EOF" : strerror(errno));
            failures++;
            break;
        }
        if (nbytes != (ssize_t)sizeof frame) {
            fprintf(stderr, "Frame %ld: short read (%zd != %zu bytes)\n", i, nbytes, sizeof(sensor_frame_t));
            failures++;
            break;
        }

        /* A blocking read returns the next sample, so ids must increase. */
        if (frame.sequence_id <= last_seq) {
            fprintf(stderr, "Frame %ld: sequence_id %llu did not increase\n",
                    i, (unsigned long long)frame.sequence_id);
            failures++;
        } else if (last_seq != 0 && frame.sequence_id != last_seq + 1) {
            printf("overrun gap=%llu (frames produced while we slept)\n",
                   (unsigned long long)(frame.sequence_id - last_seq - 1));
        }
        last_seq = frame.sequence_id;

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

    memset(&status, 0, sizeof(status));
    if (fd != -1 && (err = devctl(fd, DCMD_SENSOR_GET_STATUS, &status, sizeof(status), NULL)) != EOK) {
        fprintf(stderr, "ERROR: devctl(DCMD_SENSOR_GET_STATUS): %s\n", strerror(err));
        failures++;
    } else if (fd != -1) {
        printf("\n--- DCMD_SENSOR_GET_STATUS ---\n");
        printf("  sample_rate_hz:    %u\n", status.sample_rate_hz);
        printf("  total_samples:     %llu\n", (unsigned long long)status.total_samples);
        printf("  overrun_count:     %u\n", status.overrun_count);
        printf("  active_mode:       %u (0=simulated, 1=hardware)\n", (unsigned int)status.active_mode);
        printf("  active_fault:      %u (0=none)\n", (unsigned int)status.active_fault);
        if (status.sample_rate_hz != rate) {
            fprintf(stderr, "ERROR: status reports %u Hz, expected %u Hz\n", status.sample_rate_hz, rate);
            failures++;
        }
    }
    if (expect_reconnect && reconnects == 0) {
        fprintf(stderr, "ERROR: --expect-reconnect given but the device never went away\n");
        failures++;
    }

    if (fd != -1)
        close(fd);
    printf("\nDone. reconnects=%u %s\n", reconnects, failures ? "FAILED" : "PASS");
    return failures ? 1 : 0;
}
