// SPDX-License-Identifier: MIT
/* fuzz_dbg.c - malformed-packet fuzzer for dbg_rx_okdata().
 *
 * Usage: ./fuzz_dbg [seed] [iterations]
 * Build with -fsanitize=address,undefined on a host (see run_fuzz.sh).
 * Each packet is malloc'd at its exact size so ASan catches any over-read;
 * the destination has a canary region so any over-write is caught even
 * without sanitizers. Exit code 0 = pass, 1 = fail.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "dbg_proxy.h"

#define CAP    128u
#define GUARD  64u
#define CANARY 0xA5u

static uint64_t g_state;

static uint32_t rnd(void)
{
    uint64_t x = g_state;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    g_state = x;
    return (uint32_t)(x >> 16);
}

static void put_len(uint8_t *p, uint32_t v)
{
    p[1] = (uint8_t)v;         p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)(v >> 16); p[4] = (uint8_t)(v >> 24);
}

int main(int argc, char **argv)
{
    uint64_t seed = argc > 1 ? strtoull(argv[1], NULL, 0) : 1;
    long     iters = argc > 2 ? atol(argv[2]) : 1000000;
    g_state = seed ? seed : 1;

    static uint8_t backing[CAP + GUARD];
    memset(backing + CAP, CANARY, GUARD);

    dbg_rx_t rx;
    dbg_rx_init(&rx, backing, CAP);

    long counts[8] = {0};   /* index = rc + 4 */
    for (long i = 0; i < iters; i++) {
        if (rnd() % 8 == 0)
            dbg_rx_init(&rx, backing, CAP);

        size_t len = rnd() % 300;
        uint8_t *pkt = malloc(len ? len : 1);
        if (!pkt) return 2;
        for (size_t k = 0; k < len; k++) pkt[k] = (uint8_t)rnd();

        if (len >= DBG_HDR_LEN) {
            uint32_t real = (uint32_t)(len - DBG_HDR_LEN);
            if (rnd() % 5 != 0) pkt[0] = DBG_CMD_OKDATA;
            switch (rnd() % 6) {
            case 0: put_len(pkt, real);          break; /* honest      */
            case 1: put_len(pkt, 0xFFFFFFFFu);   break; /* max         */
            case 2: put_len(pkt, real + 1);      break; /* off by one  */
            case 3: put_len(pkt, rnd());         break; /* random      */
            case 4: put_len(pkt, 0);             break; /* empty       */
            default: put_len(pkt, rnd() % 200);  break;
            }
        }

        size_t before = rx.tot_len;
        int rc = dbg_rx_okdata(&rx, pkt, len);
        free(pkt);

        int bad = 0;
        if (rc < DBG_ERR_FULL || rc > DBG_CLAMPED) bad = 1;
        if (rx.tot_len > CAP)                      bad = 1;
        if (rc < 0 && rx.tot_len != before)        bad = 1;
        for (size_t g = 0; g < GUARD; g++)
            if (backing[CAP + g] != CANARY)        bad = 1;
        if (bad) {
            fprintf(stderr, "FAIL iter=%ld seed=%llu rc=%d tot_len=%zu\n",
                    i, (unsigned long long)seed, rc, rx.tot_len);
            return 1;
        }
        counts[rc + 4]++;
    }

    printf("PASS seed=%llu iters=%ld\n", (unsigned long long)seed, iters);
    printf("  ok=%ld clamped=%ld short=%ld bad_cmd=%ld bad_len=%ld full=%ld\n",
           counts[4], counts[5], counts[3], counts[2], counts[1], counts[0]);
    return 0;
}
