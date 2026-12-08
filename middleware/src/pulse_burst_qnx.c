// SPDX-License-Identifier: MIT
/*
 * pulse_burst_qnx.c - E1 gap (lost/duplicated/late pulses) + E2 gap
 * (lost/dup pulses under load, 100-pulse burst with 5 ms delay).
 *
 * QNX Neutrino 8.0 target only. Publisher sends 100 QNX pulses to a named
 * subscriber channel, intentionally delaying 5 ms between every 10th pulse.
 * Subscriber counts received, duplicate (same seq twice), late (out of order),
 * and lost pulses.
 *
 * Modes:
 *   ./pulse_burst_qnx sub   # subscriber, creates channel, waits
 *   ./pulse_burst_qnx pub   # publisher, finds channel via name_open, sends burst
 *
 * Build (QNX): qcc -Vgcc_ntox86_64 -Wall -Wextra -O2 -I include pulse_burst_qnx.c \
 *              -o pulse_burst_qnx
 * Run (QNX):   ./pulse_burst_qnx sub &  ./pulse_burst_qnx pub
 */
#ifdef __QNXNTO__
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/neutrino.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>

#include "ipc_contract.h"

#define SERVICE_NAME "qnx_rt_pipeline_ipc"
#define NPULSES 100

static int received = 0, duplicates = 0, late = 0;
static uint64_t last_seq = 0;

static void subscriber(void) {
    /* Attach a name so the publisher can find us. */
    name_attach_t *attach = name_attach(NULL, SERVICE_NAME, 0);
    if (!attach) {
        fprintf(stderr, "sub: name_attach failed (%s)\n", strerror(errno));
        exit(1);
    }

    printf("sub: channel attached as %s, chid=%d\n", SERVICE_NAME, attach->chid);

    union {
        struct _pulse pulse;
        char raw[64];
    } msg;

    for (int i = 0; i < NPULSES; ) {
        int rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == 0) { /* pulse */
            uint64_t seq = (uint64_t)msg.pulse.value.sival_long;
            if (msg.pulse.code == PULSE_RING_DATA_READY) {
                if (seq == last_seq) {
                    duplicates++;
                    printf("sub: DUPLICATE seq=%llu\n", (unsigned long long)seq);
                } else if (seq != last_seq + 1 && last_seq != 0) {
                    late++;
                    printf("sub: LATE seq=%llu (expected %llu)\n",
                           (unsigned long long)seq,
                           (unsigned long long)last_seq + 1);
                }
                last_seq = seq;
                received++;
                i++;
            }
        } else if (rcvid == -1) {
            if (errno == EINTR) continue;
            fprintf(stderr, "sub: MsgReceive failed (%s)\n", strerror(errno));
            break;
        } else {
            MsgError(rcvid, ENOSYS);
        }
    }

    name_detach(attach, 0);

    printf("pulse burst: received=%d duplicates=%d late=%d lost=%d\n",
           received, duplicates, late,
           NPULSES - received - duplicates);
    printf("pulse burst test: %s\n",
           (duplicates == 0 && late == 0 && received == NPULSES) ? "PASS" : "FAIL");
}

static void publisher(void) {
    /* Wait for subscriber to register its name. */
    int coid = -1;
    for (int i = 0; i < 50; i++) {
        coid = name_open(SERVICE_NAME, 0);
        if (coid != -1) break;
        usleep(100000); /* 100 ms */
    }
    if (coid == -1) {
        fprintf(stderr, "pub: name_open(%s) failed (%s) — is subscriber running?\n",
                SERVICE_NAME, strerror(errno));
        exit(1);
    }

    printf("pub: connected to subscriber, sending %d pulses\n", NPULSES);
    for (int i = 1; i <= NPULSES; i++) {
        int rc = MsgSendPulse(coid, /*priority=*/-1,
                              PULSE_RING_DATA_READY, (long)(intptr_t)i);
        if (rc == -1) {
            fprintf(stderr, "pub: pulse %d failed (%s)\n", i, strerror(errno));
            break;
        }
        /* Intentionally delay every 10th pulse by 5 ms to stress ordering. */
        if (i % 10 == 0) usleep(5000);
        usleep(100); /* small gap between pulses */
    }

    CloseDetach(coid);
    printf("pub: sent %d pulses\n", NPULSES);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s sub|pub\n", argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "sub") == 0) subscriber();
    else if (strcmp(argv[1], "pub") == 0) publisher();
    else {
        fprintf(stderr, "Usage: %s sub|pub\n", argv[0]);
        return 1;
    }
    return 0;
}

#else
int main(void) {
    printf("pulse burst test: SKIP (QNX target only)\n");
    return 77;
}
#endif
