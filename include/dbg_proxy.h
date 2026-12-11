// SPDX-License-Identifier: MIT
/* dbg_proxy.h - bounded receive path for debug-protocol "okdata" packets.
 *
 * Packet layout (little endian):
 *   [0]      cmd       (DBG_CMD_OKDATA)
 *   [1..4]   len       declared payload length (untrusted!)
 *   [5..]    payload   at least `len` bytes must really be present
 *
 * Portable C99: builds on QNX (qcc) and on a host (gcc/clang) so the parser
 * can be fuzzed with ASan/UBSan.
 */
#ifndef DBG_PROXY_H
#define DBG_PROXY_H

#include <stddef.h>
#include <stdint.h>

#define DBG_HDR_LEN    5u
#define DBG_CMD_OKDATA 0x20u

enum {
    DBG_OK          =  0,  /* whole payload stored                         */
    DBG_CLAMPED     =  1,  /* payload larger than free room, truncated     */
    DBG_ERR_SHORT   = -1,  /* packet shorter than header / bad arguments   */
    DBG_ERR_CMD     = -2,  /* not an okdata packet                         */
    DBG_ERR_LEN     = -3,  /* declared len exceeds bytes actually received */
    DBG_ERR_FULL    = -4   /* receive state inconsistent (tot_len > cap)   */
};

typedef struct {
    uint8_t *buf;      /* destination, owned by caller            */
    size_t   cap;      /* size of buf in bytes                    */
    size_t   tot_len;  /* bytes stored so far, invariant <= cap   */
} dbg_rx_t;

void dbg_rx_init(dbg_rx_t *rx, uint8_t *buf, size_t cap);

/* Returns DBG_OK / DBG_CLAMPED or a negative DBG_ERR_*.
 * On any error nothing is written and tot_len is unchanged. */
int dbg_rx_okdata(dbg_rx_t *rx, const uint8_t *pkt, size_t pkt_len);

#endif
