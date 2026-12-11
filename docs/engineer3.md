# Engineer 3: middleware and real-time scheduling

The typed publish/subscribe layer, real-time thread setup, and the priority-inversion test.

## Status

| Item | State |
|---|---|
| `Topic<T>` / `Publisher<T>` / `Subscriber<T>` API | Done. Tests pass, also under ThreadSanitizer. |
| Real-time threads (`SCHED_FIFO`, explicit scheduling, CPU pinning) | **Passes on QNX 8.0.** |
| QNX wakeup path (channel + pulses) | **Passes on QNX 8.0.** |
| Priority-inversion A/B test | **Confirmed on QNX 8.0.** Results below. |
| Cross-process transport | Engineer 2's work. The hooks are below. |
| `ipc_contract.h` | **Frozen at v3** (9 Dec): adds `QP_PULSE_STOP`, `DCMD_SENSOR_SET_FAULT` and `active_fault` in the status. `include/qpulse/ipc_contract.h` now maps onto `include/ipc_contract.h` instead of defining its own pulse codes. |

## Using it

```cpp
#include "qpulse/pubsub.hpp"

qp::Topic<qp_sensor_sample_t> topic(QP_TOPIC_SENSOR_RAW);

qp::Subscriber<qp_sensor_sample_t> sub(topic,
    {"sensor-sub", SCHED_FIFO, QP_PRIO_SENSOR_SUB, /*cpu=*/0},
    [](const qp_sensor_sample_t& s, const qp_msg_header_t& h) { /* runs on the RT thread */ });

auto pub = topic.advertise();   // one publisher per topic
pub.publish(sample);            // never blocks; full ring = dropped + counted
```

## Design rules, and why

| Rule | Reason | Evidence |
|---|---|---|
| Subscriber channels use `_NTO_CHF_FIXED_PRIORITY`, and pulses go out at the **subscriber's** priority | When a thread receives, it takes on the sender's priority. That can **lower** a high-priority subscriber when the publisher is low-priority. | QNX 8.0 `ChannelCreate()` docs. Becker et al., RTAS 2023, rule R8 (tested on QNX 7.1). |
| Every RT thread sets `PTHREAD_EXPLICIT_SCHED` | The default is `PTHREAD_INHERIT_SCHED`, which ignores the policy and priority we set. | QNX 8.0 `pthread_attr_setinheritsched()` docs |
| All priorities stay at 63 or below (see `ipc_contract.h`) | Going higher needs `PROCMGR_AID_PRIORITY`; 254 and 255 belong to kernel threads. | QNX 8.0 scheduling priority docs |
| The priority check reads `sched_curpriority`, not `sched_priority` | Only `sched_curpriority` shows priority inheritance and boosts. | QNX 8.0 `sched_param` docs |
| Messages are fixed-size and trivially copyable (`Codec<T>` is the hook for other types) | No serialization on the zero-copy path | Agnocast (arXiv 2025) |
| Wakeups use pulses, not polling | Avoids the polling delay floor seen in iceoryx2 | ipc_shared_ptr (arXiv 2026) |
| Each subscriber has one receive thread and nothing is nested | Keeps the priority behaviour analysable | Becker et al., RTAS 2023, design assumptions |
| A full ring drops the newest message and counts it; `publish()` never blocks | A slow subscriber can't stall the publisher | `test_overflow_drops_newest_and_never_blocks` |

We're not using vsomeip or a ROS 2 RMW layer. vsomeip has no plug-in transport and measured slow (Klüner et al., arXiv 2025). An RMW layer is 40+ functions, too much for a hackathon.

## What I need from each of you

**Engineer 2 (transport)**
- `RingStorage` in [ring.hpp](../middleware/include/qpulse/ring.hpp) is standard-layout with lock-free atomics. Please `mmap` it into `/dev/shmem/qpulse_<topic>` rather than inventing a second layout.
- For cross-process wakeups:
  - Create the subscriber channel with `opts.wakeup.cross_process = true`. That leaves out `_NTO_CHF_PRIVATE`, so the process needs `PROCMGR_AID_PUBLIC_CHANNEL`.
  - Expose the channel with `dispatch_create_channel(wake.chid(), 0)` + `name_attach()`.
  - The publisher calls `name_open()` and then `MsgSendPulse(coid, sub_prio, QP_PULSE_DATA_READY, seq)`.

**Engineer 4 (build and benchmarks)**
- Use `qp::set_trace_hook()` to forward `Publish`, `Wake`, `Deliver` and `Drop` to `TraceEvent()`, so they show up in the `.kev` file.
- Point the toolchain file at the root `CMakeLists.txt`. It's untested so far: CMake wasn't available on my machine.
- `qp_msg_header_t.publish_ns` is `CLOCK_MONOTONIC`, for end-to-end latency.

**Engineer 1 (resource manager)**
- Publish `qp_sensor_sample_t` on `QP_TOPIC_SENSOR_RAW` from your polling or interrupt-pulse handler. `QP_PULSE_SENSOR_IRQ` is reserved for you.

## Running the priority demo on the target

```sh
# The test pins threads to CPU 0 and CPU 1, so it needs at least 2 cores.
tracelogger -n 0 -s 5 -f /tmp/qpulse_fixed.kev &
./test_priority             # expect: "priority check: PASS"; small latency despite the CPU hog
./test_priority inherit     # expect: priority drops to 20, latency spikes, exit 1
```

The `inherit` mode switches off both protections on purpose, to show the bug the design avoids. If it **doesn't** show the drop on 8.0, record that: it would mean pulses don't lower the receiver's priority there. The `fixed` mode is safe either way.

## Running the tests on QNX in QEMU (no hardware needed)

`scripts/qemu_test.sh` does the whole loop:
1. Builds the tests with `qcc`.
2. Boots a QNX 8.0 VM with `mkqnximage --run=-h`.
3. Copies the tests in over ssh, runs them, and stops the VM.

```sh
source ~/qnx800/qnxsdp-env.sh   # QNX SDP 8.0 (mkqnximage runs on Linux or Windows/WSL2 hosts)
scripts/qemu_test.sh            # logs go to build/qemu-x86_64/results/
QPULSE_KEEP_VM=1 scripts/qemu_test.sh   # leave the VM up so you can ssh in
```

Exit codes: `0` means the required tests passed, `1` means a test failed, `2` means setup failed.

In a VM, the **priority** results are real evidence: they come from kernel bookkeeping. The **latency** numbers aren't, because the host can preempt the virtual CPUs. `test_priority` needs at least 2 virtual CPUs and reports SKIPPED otherwise. `mkqnximage --help=brief` shows how to set the CPU count; the docs don't list that option.

## Results on QNX 8.0

QNX 8.0.0, x86_64, 2 vCPUs, QEMU VM. The subscriber ran at priority 50 and the publisher at 20, with a CPU hog at priority 30 on the subscriber's core.

| Mode | Lowest subscriber priority seen | Latency p50 | Latency max |
|---|---|---|---|
| **QPulse design** (`_NTO_CHF_FIXED_PRIORITY` + pulse at subscriber priority) | **50** (never dropped) | 13 µs | 333 µs |
| Protections off (pulse at the publisher's priority, inheritance on) | **20** (dragged down) | 9,906 µs | 20,445 µs |

This settles the open question: **on QNX 8.0, a pulse sent at the publisher's priority does lower the receiving subscriber.** Once lowered, the subscriber waited behind the hog for up to the hog's whole 20 ms burst. The QPulse design prevents that. The priority numbers are kernel bookkeeping, so they hold in a VM; the latencies show the effect but aren't real-time evidence.

## Not yet verified

- Absolute latencies on real hardware.
- `procmgr_ability()` for `PROCMGR_AID_PRIORITY` from a non-root process. We only need it if someone goes above 63.
