# QPulse

QPulse is a sensor pipeline for **QNX Neutrino 8.0** with a **safety supervisor**.
A resource manager publishes a simulated MPU-6050 IMU at `/dev/sensor0`. The
frames travel over native QNX IPC (message passing, pulses and a zero-copy
`/dev/shmem` ring) to priority-aware subscribers. A supervisor process watches
the stream, detects stale, frozen or implausible data, and drives
**NORMAL → WARNING → SAFE_STATE**. On SAFE_STATE it sends **STOP** and logs the
detection latency.

Everything below runs in a QNX 8.0 VM under QEMU. **Timings from a VM are not
real-time guarantees:** the host can preempt the virtual CPUs. Each timing
number in this repository says where it was measured.

## Architecture

```
                 FAULT=<name> (write/devctl)
                          │
┌─────────────────────────▼──────────────┐   read()/devctl    ┌──────────────────────────────┐
│ sensor_resmgr  (/dev/sensor0, prio 20) │◄──────────────────►│ supervisor  (prio 55)        │
│  imu_model.c  : MPU-6050 noise, bias,  │   48-byte frames   │  reader thread → deadline q  │
│                 gravity, 12 Hz vibration│                   │  checks: dropout, stale, gap,│
│  sensor_fault : stuck drift noise      │◄──── "STOP" ───────│  stuck, saturation, noise,   │
│                 saturation dropout jitter│                  │  drift, jitter → SAFE_STATE  │
└──────────────┬─────────────────────────┘                    └──────────────────────────────┘
               │ frames
     ┌─────────▼──────────┐  MsgSend / pulses / shm ring  ┌───────────────────────────────┐
     │ IPC (src/ipc_*,    │──────────────────────────────►│ middleware pub/sub (prio 50)  │
     │  src/shmem_ring.c) │   pulse at subscriber prio,   │ _NTO_CHF_FIXED_PRIORITY,      │
     └────────────────────┘   coalesced wakeups           │ PTHREAD_PRIO_INHERIT          │
                                                          └───────────────────────────────┘
  net/       : multicast re-binder (interface down/up → rejoin without restart)
  src/dbg_proxy.c : debug-protocol parser with payload clamping (fuzzed)
  QP_TRACE() : user events in the kernel trace (.kev) for System Profiler
```

| Part | Code | Docs |
|---|---|---|
| `/dev/sensor0` resource manager, IMU model, fault injection | `src/sensor_resmgr.c`, `src/imu_model.c`, `src/sensor_fault.c` | [sensor-faults.md](docs/sensor-faults.md) |
| Safety supervisor | `src/supervisor_core.c` (pure logic), `src/sensor_link.c`, `src/supervisor.c` (daemon) | [safety.md](docs/safety.md) (FMEA) |
| Native IPC and shared-memory ring | `src/ipc_channel.c`, `src/shmem_ring.c`, `src/ipc_benchmark.c` | [member1-ipc.md](docs/member1-ipc.md) |
| Priority-aware pub/sub | `middleware/` | [engineer3.md](docs/engineer3.md) |
| Network re-binder | `net/` | — |
| Kernel tracing | `include/qp_trace.h` | [tracing.md](docs/tracing.md) |
| CI and the VM suite | `.github/workflows/ci.yml`, `tools/qnx-mac/` | [ci.md](docs/ci.md) |
| Shared contract (frame layout, pulse codes, devctl) | `include/ipc_contract.h` (v3) | — |

## Build and run on QEMU

You need QNX SDP 8.0 (myQNX account), Docker and `qemu-system-x86_64`. This
also works on hosts QNX doesn't support, such as an Apple Silicon Mac:

```sh
tools/qnx-mac/setup.sh check                        # tools present?
tools/qnx-mac/setup.sh install qnx-setup-*-linux.run # once: SDP into a Docker volume
tools/qnx-mac/setup.sh test                          # qcc build → image → boot QEMU → run the suite
```

`test` builds every binary with `qcc` for x86_64, makes an image with
`mkqnximage`, and boots it. The tests run at boot, and their results are read
back from the serial console. It writes one log per test to
`build/qnx-mac/results/`, prints a PASS/FAIL summary, and exits non-zero if
any required test failed. `QPULSE_SCALE=full` makes the runs longer (10
supervisor trials per fault instead of 3).

By hand, on a running QNX target:

```sh
make VARIANT=gcc_ntox86_64 BINDIR=bin/qemu    # or gcc_ntoaarch64le for a Raspberry Pi 5
./sensor_resmgr 50 &
./test_client 50                              # 20 frames, rate and status check
./supervisor 50 &                             # prints state changes
echo FAULT=stuck > /dev/sensor0               # → SAFE_STATE cause=stuck ... reaction=STOP sent
echo FAULT=none > /dev/sensor0               # clear the fault
echo START > /dev/sensor0                    # STOP latched production off; restart it
```

Without QNX, the host tests run with CMake (`cmake -S . -B build-host &&
cmake --build build-host && ctest --test-dir build-host`) or with
`make host-test fuzz`.

## What the VM suite proves

Each test gives a pass/fail rule in `tools/qnx-mac/setup.sh`.
[verification_gaps.md](verification_gaps.md) marks each claim, and ✅ goes
only where a VM log exists.

| Test | Pass rule |
|---|---|
| `supervisor` | Healthy 3 s baseline has no SAFE_STATE. Each fault (stuck, drift, noise, saturation, dropout, jitter) reaches SAFE_STATE with the right cause within its deadline, and no frames arrive after STOP. Prints p50/p99/max detection latency |
| `resmgr_crash` | `sensor_resmgr` gets `kill -9` mid-read; `test_client` reconnects and finishes |
| `pulse_survival` | After each pulse sender's `kill -9`, the subscriber still gets the next pulse, with no duplicates |
| `name_persist` | Coid to a killed server is stale; the client reconnects to the new server within 2 s |
| `bench_pulse_burst` | 100-pulse burst with a 5 ms stall: none lost, none duplicated |
| `bench_prio_inherit` | Priority inheritance bounds the inversion |
| `test_priority_fixed` | Subscriber priority never drops below 50 under a priority-30 hog |
| `net_rebind` | Interface down → WAITING; up → READY with a new membership, no restart |
| `test_pubsub`, `test_shmem_ring`, `test_ipc_channel`, `sensor_resmgr` | Functional tests of each layer |
| `pubsub_latency_nohog` / `_samehog` | Informational: p99 without a neighbour and with a same-priority CPU hog |

## Results

| Result | Value | Where measured |
|---|---|---|
| Subscriber priority under a hog, QPulse design | stays at **50**; latency p50 13 µs, max 333 µs | QNX 8.0, **measured in a QEMU VM** (2 vCPUs) |
| Same, protections off | drops to **20**; p50 9,906 µs, max 20,445 µs | **measured in a QEMU VM** |
| `MsgSend` vs Unix socket, 64 B round trip | p50 24.9 vs 151.5 µs (≈ 6×), p99 60.8 vs 206.3 µs | **measured in a QEMU VM**; trust the ratio, not the µs |
| Pulse coalescing | 20,000 messages needed 2 wakeup pulses | **measured in a QEMU VM** |
| Supervisor detection latency at 50 Hz (p50 / max) | stuck 59/61 ms, saturation 59/61, noise 20/60, dropout 119/121, drift 678/681, jitter 279/1000 | Host, **simulated time**, 200 trials per fault. The VM numbers are in `supervisor.log` |
| Healthy-sensor false alarms | 0 at 10–1000 Hz with 2 % timing jitter | Host, simulated time |
| Debug-proxy fuzzing | 0 crashes, 0 sanitizer reports in 900k packets per CI run | Host CI, ASan + UBSan |

## Payload clamping and fuzzing

The debug proxy (`src/dbg_proxy.c`) reassembles `okdata` packets into a
fixed buffer. The bug fixed in PR #9 was a copy of the length the sender
*declared*. The parser now rejects a declared length longer than the bytes
actually received (`DBG_ERR_LEN`). It copies `rcv_len = min(declared, room
left in the buffer)` and reports `DBG_CLAMPED` when it had to cut. So no
packet can write past the buffer or read past its own end.
`tests/fuzz/fuzz_dbg.c` feeds random and malformed packets: wrong commands,
truncated headers, lying lengths, oversize payloads and buffer-full cases.
Each packet goes into a heap block of its exact size (so ASan catches any
over-read), with canary bytes after the destination (so any over-write is
caught even without sanitizers). CTest runs 3 seeds × 300,000 packets under
ASan + UBSan on every push, and any report fails the build. Run
`tests/fuzz/run_fuzz.sh` for a longer run. The fuzzer covers only the parser.
The transport around it is not fuzzed.

## Safety manifest

```sh
make CC=gcc BINDIR=hostbuild manifest
```

This writes `safety_manifest.json`, with:

- the SPDX header check (every source file);
- process isolation and priorities;
- the supervisor's thresholds, fault reactions and detection deadline per fault at 20, 50, 100 and 1000 Hz. These come from the supervisor's own code, so they can't drift from it.

All of it is **design targets and test evidence, not ISO 26262
certification**. See [safety.md](docs/safety.md) for the FMEA and its open
items, such as a watchdog for the supervisor itself.

## Continuous integration

Every push and PR runs the host job: CMake with `-Werror`, CTest (including
the supervisor tests and the fuzzer), the network re-binder test and the
manifest. A self-hosted runner with the QNX SDP runs the full VM suite.
Pull requests qualify for it only when their branch is in this repository,
never from a fork. Tags `v*` publish a release. See [docs/ci.md](docs/ci.md).

MIT licensed, see [LICENSE](LICENSE).
