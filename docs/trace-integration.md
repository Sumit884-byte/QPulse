# Trace instrumentation: where to add `QP_TRACE`

`include/qp_trace.h` compiles to nothing on non-QNX hosts, so it is safe to
add to shared code. Add `#include "qp_trace.h"` (adjust the path) and one line
at each point below. Variable names are examples; use the real ones.

| Where | Line to add |
|---|---|
| pub/sub publish function | `QP_TRACE(QP_EV_PUBLISH, seq, topic_id);` |
| right before `MsgSendPulse(...)` | `QP_TRACE(QP_EV_PULSE_SEND, value, 0);` |
| right after `MsgReceive/MsgReceivePulse` returns a pulse | `QP_TRACE(QP_EV_PULSE_RECV, pulse.value.sival_int, 0);` |
| after a successful read of `/dev/sensor0` | `QP_TRACE(QP_EV_SENSOR_READ, frame.sequence_id, 0);` |
| ring push / pop (if the ring is used) | `QP_TRACE(QP_EV_RING_PUSH, seq, 0);` / `QP_TRACE(QP_EV_RING_POP, seq, 0);` |
| supervisor state change | `QP_TRACE(QP_EV_SUPERVISOR_STATE, new_state, cause);` |

`tests/qnx/bench_pulse_burst.c` already emits `QP_EV_PULSE_SEND` / `QP_EV_PULSE_RECV`, so
it can produce a sample trace on its own.

## Capture a `.kev` file in the VM

```sh
tracelogger -s 5 -f /tmp/qpulse.kev &     # log 5 seconds
./bench_pulse_burst                        # or your pub/sub + supervisor run
wait
```

Copy `/tmp/qpulse.kev` out of the VM and open it in the QNX System Profiler
(Momentics / QNX Developer Desktop). Filter on the user-event class to see the
`QP_EV_*` markers on the same timeline as the pulses and context switches.
Commit a small sample `.kev` and a screenshot.

If no user events appear, check the tracelogger event-class filter and that
the constants in `qp_trace.h` match your SDP's `<sys/trace.h>`.
