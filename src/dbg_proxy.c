// SPDX-License-Identifier: MIT
/* dbg_proxy.c - bounded okdata receive. See dbg_proxy.h. */
#include <string.h>
#include "dbg_proxy.h"

void dbg_rx_init(dbg_rx_t *rx, uint8_t *buf, size_t cap)
{
    rx->buf = buf;
    rx->cap = cap;
    rx->tot_len = 0;
}

int dbg_rx_okdata(dbg_rx_t *rx, const uint8_t *pkt, size_t pkt_len)
{
    if (rx == NULL || rx->buf == NULL || pkt == NULL)
        return DBG_ERR_SHORT;

    /* Check the invariant BEFORE any subtraction: with unsigned types,
     * (cap - tot_len) would wrap to a huge number if tot_len > cap. */
    if (rx->tot_len > rx->cap)
        return DBG_ERR_FULL;

    if (pkt_len < DBG_HDR_LEN)
        return DBG_ERR_SHORT;
    if (pkt[0] != DBG_CMD_OKDATA)
        return DBG_ERR_CMD;

    uint32_t declared = (uint32_t)pkt[1]
                      | ((uint32_t)pkt[2] << 8)
                      | ((uint32_t)pkt[3] << 16)
                      | ((uint32_t)pkt[4] << 24);

    /* Never trust the peer's length: it may not exceed what really arrived. */
    size_t avail = pkt_len - DBG_HDR_LEN;
    if ((size_t)declared > avail)
        return DBG_ERR_LEN;

    /* Strict payload clamping: rcv_len = min(declared, room left). */
    size_t room    = rx->cap - rx->tot_len;
    size_t rcv_len = declared;
    int    rc      = DBG_OK;
    if (rcv_len > room) {
        rcv_len = room;
        rc = DBG_CLAMPED;
    }

    if (rcv_len > 0)
        memcpy(rx->buf + rx->tot_len, pkt + DBG_HDR_LEN, rcv_len);
    rx->tot_len += rcv_len;
    return rc;
}
