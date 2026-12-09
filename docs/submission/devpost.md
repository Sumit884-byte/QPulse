# Devpost write-up (draft)

> Draft for Lidiya. Fill in the `[…]` numbers from the final VM run
> (`build/qnx-mac/results/supervisor.log`) before submitting on 14 Dec.
> Keep "measured in a QEMU VM" next to every timing number.

## Inspiration

A car's controller is only as safe as the sensor data it trusts. IMUs fail in
quiet ways: a value freezes, the bias drifts, EMI adds noise, the output
saturates, frames stop or arrive late. None of these crash a program, so a
normal pipeline just keeps using bad data. We wanted a QNX pipeline that
notices bad data and reacts within a deadline, and we wanted to prove it in
tests rather than slides.

## What it does

QPulse publishes a simulated MPU-6050 IMU through a QNX resource manager,
`/dev/sensor0`. Its noise, bias and range come from the datasheet. The frames
travel over native QNX IPC (message passing, pulses and a zero-copy
shared-memory ring) to priority-aware subscribers. A **safety supervisor**
at the highest application priority watches the stream and drives NORMAL →
WARNING → SAFE_STATE. On SAFE_STATE it sends STOP to the sensor and logs the
detection latency.

Six faults can be injected live with `echo FAULT=stuck > /dev/sensor0`: stuck,
drift, noise, saturation, dropout and jitter. Each one must reach SAFE_STATE,
with the right cause, inside its own deadline.

## How we built it

- **QNX resource manager** with blocked readers (`_RESMGR_NOREPLY`), devctl
  for rate, status and fault injection, and ASCII commands.
- **Supervisor**: the detection logic is pure C in simulated time, so the same
  code runs in host unit tests (200 trials × 4 rates per fault) and on QNX. A
  reader thread feeds a deadline queue, so a dropout is caught by the
  supervisor's own timer.
- **IPC**: `MsgSend`/`MsgReply`, pulses sent at the subscriber's priority,
  `_NTO_CHF_FIXED_PRIORITY` channels and `PTHREAD_PRIO_INHERIT`.
- **Kernel tracing**: `TraceEvent` user events at publish, pulse send,
  sensor read, fault injection and supervisor state change. They are
  captured with `tracelogger` into a `.kev` file for System Profiler.
- **CI**: a host job on every PR (CMake with `-Werror`, unit tests, an
  ASan/UBSan fuzzer for our debug-protocol parser) and a self-hosted job that
  builds with `qcc`, boots QNX 8.0 in QEMU and runs the whole VM suite.

## Results (QNX 8.0, measured in a QEMU VM: not real-time guarantees)

- Every injected fault reached SAFE_STATE within its deadline. Detection
  latency at 50 Hz, p50 / p99 / max: stuck […], drift […], noise […],
  saturation […], dropout […], jitter […] µs, measured in a QEMU VM.
- A high-priority subscriber stayed at priority 50 under a CPU hog with our
  design. With the protections off, it was dragged down to 20 (max latency
  333 µs vs 20,445 µs, measured in a QEMU VM).
- `MsgSend` was about 6× faster than Unix sockets at the median for 64-byte
  messages (measured in a QEMU VM; the ratio matters, not the µs).
- The resource manager killed with `kill -9` mid-read: the client reconnected
  and carried on. A pulse sender killed: the subscriber kept working.
- Interface down and up: the multicast group was rejoined without a restart.

## Challenges

- Telling faults apart: saturation looks like noise, and noise looks like
  drift. We gate each check (saturated frames stay out of the noise window,
  only plausible frames feed the drift filter) so each fault reports its own
  cause.
- Real-time behaviour in a VM: we treat VM timings as evidence of behaviour,
  not as guarantees, and label every number.
- On QNX a runmask applies only to the calling thread, which silently broke
  our first priority-inversion benchmark.

## What we learned

QNX makes the safety argument easier when you use what it gives you: separate
processes, priority-correct pulses, and a kernel trace showing a fault, its
detection and the reaction on one timeline.

## What's next

- A watchdog for the supervisor itself (QNX HAM or a hardware watchdog).
- A second IMU, for faults that look plausible.
- Timing on a Raspberry Pi 5 instead of a VM.

## Built with

QNX Neutrino 8.0 · QNX SDP 8.0 (`qcc`, `mkqnximage`, `tracelogger`) · C11 · C++17 · CMake · QEMU · Docker · GitHub Actions · ASan/UBSan
