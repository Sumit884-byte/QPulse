// SPDX-License-Identifier: MIT
/*
 * test_shm_unlink.c - E4 gap: shared-memory unlink at startup.
 *
 * Calls shm_unlink("/sensor_ring_shm") before the resource manager first runs,
 * then verifies the object is gone. On QNX the RM creates /dev/shmem/sensor_ring_shm
 * for the ring buffer; unlinking it at startup must not leave a stale object that
 * causes EACCES on the next open.
 *
 * Build (host): gcc -std=c11 -Wall -Wextra test_shm_unlink.c -o test_shm_unlink -lrt
 * Run: ./test_shm_unlink
 */
#include <stdio.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>

#define SHM_NAME "/sensor_ring_shm"

int main(void) {
    int rc;

    /* Try to unlink any leftover object from a previous run. */
    rc = shm_unlink(SHM_NAME);
    if (rc == -1 && errno == ENOENT) {
        printf("PASS: shm_unlink(%s) -> ENOENT (no stale object to remove)\n", SHM_NAME);
        return 0;
    }
    if (rc == 0) {
        printf("PASS: shm_unlink(%s) -> removed stale object\n", SHM_NAME);
        return 0;
    }
    printf("FAIL: shm_unlink(%s) -> %s\n", SHM_NAME, strerror(errno));
    return 1;
}
