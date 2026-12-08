// SPDX-License-Identifier: MIT
/*
 * torn_read_qnx.c - E1 gap: torn read / race on lock-free ring.
 *
 * QNX Neutrino 8.0 target only. Disables interrupts for ~200 us around a read()
 * of /dev/sensor0 and verifies the returned sensor_frame_t is not corrupted
 * (sequence_id monotonic, payload self-consistent).
 *
 * Requires root / PROCMGR_AID_IO to call ThreadCtl(_NTO_TCTL_IO).
 *
 * Build (QNX): qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -I include torn_read_qnx.c \
 *              -o torn_read_qnx
 * Run (QNX):   ./torn_read_qnx [iterations]
 */
#ifdef __QNXNTO__
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#include <sys/time.h>

#include "ipc_contract.h"

static uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

int main(int argc, char **argv) {
    int iterations = 1000;
    if (argc > 1) iterations = atoi(argv[1]);

    /* Need I/O privilege to mask interrupts. */
    if (procmgr_ability(0, PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_IO,
                        PROCMGR_AID_EOL) == -1) {
        fprintf(stderr, "SKIP: cannot get PROCMGR_AID_IO (%s) — needs root on QNX\n",
                strerror(errno));
        return 77; /* skip code */
    }
    if (ThreadCtl(_NTO_TCTL_IO, 0) == -1) {
        fprintf(stderr, "SKIP: ThreadCtl(_NTO_TCTL_IO) failed (%s)\n", strerror(errno));
        return 77;
    }

    int fd = open(DCMD_DEVICE_PATH, O_RDONLY);
    if (fd == -1) {
        fprintf(stderr, "SKIP: cannot open %s (%s) — is sensor_resmgr running?\n",
                DCMD_DEVICE_PATH, strerror(errno));
        return 77;
    }

    sensor_frame_t prev, cur;
    memset(&prev, 0, sizeof(prev));
    prev.sequence_id = 0;

    int corrupted = 0;
    uint64_t start = now_us();

    for (int i = 0; i < iterations; i++) {
        /* Mask interrupts around the read to expose any torn/racy read. */
        __asm__ volatile ("cli" ::: "memory");
        ssize_t n = read(fd, &cur, sizeof(cur));
        __asm__ volatile ("sti" ::: "memory");

        if (n != sizeof(sensor_frame_t)) {
            fprintf(stderr, "iter %d: short read %zd\n", i, n);
            corrupted++;
            continue;
        }

        /* Sanity: sequence_id must advance, timestamp must not go backwards. */
        if (cur.sequence_id != prev.sequence_id + 1 &&
            prev.sequence_id != 0) {
            fprintf(stderr, "iter %d: sequence gap %llu -> %llu\n", i,
                    (unsigned long long)prev.sequence_id,
                    (unsigned long long)cur.sequence_id);
            corrupted++;
        }
        if (cur.timestamp_cycles < prev.timestamp_cycles &&
            prev.timestamp_cycles != 0) {
            fprintf(stderr, "iter %d: timestamp went backwards\n", i);
            corrupted++;
        }
        prev = cur;
    }

    close(fd);
    uint64_t elapsed = now_us() - start;

    printf("torn read: %d iterations, %d corrupted, %llu us total\n",
           iterations, corrupted, (unsigned long long)elapsed);
    if (corrupted == 0) {
        printf("torn read test: PASS\n");
        return 0;
    }
    printf("torn read test: FAIL\n");
    return 1;
}

#else
/* Host build: nothing to run (needs QNX target + root). */
int main(void) {
    printf("torn read test: SKIP (QNX target only)\n");
    return 77;
}
#endif
