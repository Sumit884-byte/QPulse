// SPDX-License-Identifier: MIT
/* qp_trace.h - QNX kernel-trace instrumentation for QPulse critical paths.
 *
 * On QNX these macros insert user events into the kernel event stream, so
 * they show up on the same timeline as context switches, pulses and
 * interrupts in the System Profiler. On other OSes they compile to nothing.
 *
 * Where to call them (see docs/trace-integration.md):
 *   publish            -> QP_EV_PUBLISH
 *   pulse send/recv    -> QP_EV_PULSE_SEND / QP_EV_PULSE_RECV
 *   /dev/sensor0 read  -> QP_EV_SENSOR_READ
 *   supervisor state   -> QP_EV_STATE_CHANGE (data1 = old, data2 = new)
 */
#ifndef QP_TRACE_H
#define QP_TRACE_H

#ifdef __QNXNTO__
#include <sys/trace.h>

enum {
    QP_EV_PULSE_SEND = _NTO_TRACE_USERFIRST + 1,  /* data1 = sequence/value */
    QP_EV_PULSE_RECV,                             /* data1 = sequence/value */
    QP_EV_RING_PUSH,                              /* data1 = sequence_id    */
    QP_EV_RING_POP,                               /* data1 = sequence_id    */
    QP_EV_RING_OVERRUN,                           /* data1 = frames lost    */
    QP_EV_RECONNECT,                              /* data1 = attempt        */
    QP_EV_ESTOP,                                  /* emergency stop         */
    QP_EV_PUBLISH,                                /* data1 = topic/seq      */
    QP_EV_SENSOR_READ,                            /* data1 = sequence_id    */
    QP_EV_STATE_CHANGE                            /* data1 = old, data2 = new */
};

#define QP_TRACE(ev, a, b) \
    TraceEvent(_NTO_TRACE_INSERTSUSEREVENT, (ev), (unsigned)(a), (unsigned)(b))
#define QP_TRACE_STR(ev, s) \
    TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, (ev), (s))
#else
#define QP_TRACE(ev, a, b)  ((void)0)
#define QP_TRACE_STR(ev, s) ((void)0)
#endif

#endif
