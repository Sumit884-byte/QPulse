// SPDX-License-Identifier: MIT
/* qp_trace.h - QNX kernel-trace instrumentation for QPulse critical paths.
 *
 * On QNX these macros insert user events into the kernel event stream, so
 * they show up on the same timeline as context switches, pulses and
 * interrupts in the System Profiler (capture with tracelogger, see
 * docs/tracing.md). On other OSes they compile to nothing.
 *
 * Event ids are offsets from _NTO_TRACE_USERFIRST; keep the list in sync with
 * docs/tracing.md so the System Profiler filters stay meaningful.
 */
#ifndef QP_TRACE_H
#define QP_TRACE_H

#ifdef __QNXNTO__
#include <sys/trace.h>
#define QP_TRACE_BASE _NTO_TRACE_USERFIRST
#else
#define QP_TRACE_BASE 0 /* host: ids only exist so the arguments are type-checked */
#endif

enum {
    QP_EV_PULSE_SEND = QP_TRACE_BASE + 1,        /* data1 = sequence/value, data2 = code */
    QP_EV_PULSE_RECV,                             /* data1 = sequence/value             */
    QP_EV_RING_PUSH,                              /* data1 = sequence_id                */
    QP_EV_RING_POP,                               /* data1 = sequence_id                */
    QP_EV_RING_OVERRUN,                           /* data1 = frames lost                */
    QP_EV_RECONNECT,                              /* data1 = attempt                    */
    QP_EV_ESTOP,                                  /* emergency stop                     */
    QP_EV_PUBLISH,                                /* data1 = seq, data2 = topic         */
    QP_EV_SENSOR_READ,                            /* data1 = sequence_id, data2 = flags */
    QP_EV_SUPERVISOR_STATE,                       /* data1 = new state, data2 = cause   */
    QP_EV_FAULT_INJECT                            /* data1 = sensor_fault_t             */
};

#ifdef __QNXNTO__
#define QP_TRACE(ev, a, b) \
    ((void)TraceEvent(_NTO_TRACE_INSERTSUSEREVENT, (int)(ev), (int)(unsigned)(a), (int)(unsigned)(b)))
#define QP_TRACE_STR(ev, s) \
    ((void)TraceEvent(_NTO_TRACE_INSERTUSRSTREVENT, (int)(ev), (s)))
#else
/* Not evaluated, but a misspelt argument still fails the host build. */
#define QP_TRACE(ev, a, b)  ((void)sizeof(ev), (void)sizeof(a), (void)sizeof(b))
#define QP_TRACE_STR(ev, s) ((void)sizeof(ev), (void)sizeof(s))
#endif

#endif
