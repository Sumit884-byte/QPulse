# Kernel tracing

QPulse inserts user events into the QNX kernel trace with `QP_TRACE(ev, a, b)`
from [`include/qp_trace.h`](../include/qp_trace.h). The macro calls
`TraceEvent(_NTO_TRACE_INSERTSUSEREVENT, ev, a, b)` on QNX and does nothing on
other systems, so host builds don't change.

| Event | Code | `a` | `b` | Emitted by |
|---|---|---|---|---|
| `QP_EV_PULSE_SEND` | `_NTO_TRACE_USERFIRST + 1` | sequence / value | pulse code | `middleware/src/pubsub.cpp`, `src/shmem_ring.c`, tests |
| `QP_EV_PULSE_RECV` | +2 | value | pulse code | `pubsub.cpp`, `pulse_survival_test` |
| `QP_EV_PUBLISH` | +8 | sequence | topic | `pubsub.cpp` |
| `QP_EV_SENSOR_READ` | +9 | sequence id | status flags | `src/sensor_resmgr.c` (reply to `read`) |
| `QP_EV_SUPERVISOR_STATE` | +10 | new state | cause | `src/sensor_link.c` (`sup_pump`) |
| `QP_EV_FAULT_INJECT` | +11 | fault | — | `sensor_resmgr.c` |
| `QP_EV_RECONNECT` | +6 | attempt | — | `test_client`, `name_persist_test`, `sensor_link.c` |

## Capturing a `.kev` in the VM

`tools/qnx-mac/build-image.sh` starts `tracelogger -n 0 -s 3 -f /tmp/qpulse.kev`
just before the supervisor test, when the image contains `tracelogger`. That
captures 3 seconds, which covers the healthy baseline and the first stuck
fault. At the end of the run the file is printed to the console as hex,
between `QPULSE_KEV_BEGIN` and `QPULSE_KEV_END`. `setup.sh test` turns it back
into `build/qnx-mac/results/qpulse.kev` (it needs `xxd` on the host).

By hand, on a target:

```sh
tracelogger -n 0 -s 5 -f /tmp/qpulse.kev &
qp_supervisor_test 1 50
traceprinter -f /tmp/qpulse.kev | grep -i 'USREVENT'
```

Open the `.kev` in Momentics System Profiler to see the fault injection, the
supervisor's state change and the STOP on one timeline with the kernel
scheduling events. Trace timestamps from a VM show ordering, not real-time
latency.
