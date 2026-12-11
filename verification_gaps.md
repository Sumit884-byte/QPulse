# QPulse verification status

*Rewritten 9 Dec 2026.* This replaces the 20 Nov version. That version marked
several items ✅ with no QNX run behind them (for example "RM kill -9 recovery",
when `test_client` had no reconnect code yet).

## Rules

- **✅ VM log**: a test in the QNX VM suite (`tools/qnx-mac/setup.sh test`, or
  the `qnx` CI job) passed, and its log is attached. The log is the file in
  the Log column, under `build/qnx-mac/results/` (the `qnx-vm-results` CI
  artifact). **Nothing else gets ✅.**
- **🧪 in VM suite**: the test exists, is built by `build-image.sh` and graded
  by `setup.sh`, but no log has been attached yet. Run the suite, check the
  log, then change the row to ✅ and put the CI run link in the Notes column.
- **📄 VM result in docs**: a team member ran it on QNX 8.0 in QEMU and wrote
  the numbers down, but the raw log isn't in the repo or CI.
- **🖥️ host only**: proven on Linux or Windows (CI host job), not on QNX.
- **📋 open**: not built yet.

Every timing number from a VM is **measured in a QEMU VM** and is not a
real-time guarantee.

## Status

| Claim | Status | Test (VM suite name) | Log | Notes |
|---|---|---|---|---|
| Every sensor fault (stuck, drift, noise, saturation, dropout, jitter) reaches SAFE_STATE within its deadline, with the right cause, and STOP stops the frames | 🧪 | `supervisor` (`qp_supervisor_test`) | `supervisor.log` | Host: 🖥️ `test_supervisor`, 200 trials × 4 rates, all within deadline (simulated time) |
| No false alarm on a healthy sensor | 🧪 | `supervisor` (3 s baseline) | `supervisor.log` | Host: 🖥️ 10–1000 Hz with 2 % jitter, zero warnings |
| IMU model mean and σ match the MPU-6050 datasheet | 🖥️ | — | CI `test_imu_model` | Pure math; no VM needed |
| Resource manager killed (`kill -9`) mid-read → client reconnects | 🧪 | `resmgr_crash` | `resmgr_crash.log` | `test_client --reconnect-ms --expect-reconnect` fails if no reconnect happened |
| Pulse subscriber survives the sender's `kill -9` | 🧪 | `pulse_survival` | `pulse_survival.log` | Also logs whether the dead sender's queued pulse arrived (informational) |
| Name-service coid goes stale after a server restart; client reconnects | 🧪 | `name_persist` | `name_persist.log` | The old claim "coid stays valid" was wrong: a coid to a dead server must fail, and the test checks that it does |
| Lost/duplicated pulses in a 100-pulse burst with a 5 ms stall | 🧪 | `bench_pulse_burst` | `bench_pulse_burst.log` | Replaces the removed `middleware/src/pulse_burst_qnx.c` |
| Priority inheritance bounds the inversion | 🧪 | `bench_prio_inherit` | `bench_prio_inherit.log` | Every thread now pins itself to CPU 0 (a runmask isn't inherited) |
| Subscriber priority never drops with `_NTO_CHF_FIXED_PRIORITY` | 📄 + 🧪 | `test_priority_fixed`, `test_priority_inherit` | `test_priority_*.log` | Numbers in `docs/engineer3.md` (QEMU, 2 vCPUs); attach the log |
| Noisy neighbour at the same priority: p99 with and without | 🧪 | `pubsub_latency_nohog`, `pubsub_latency_samehog` | `pubsub_latency_*.log` | Informational (VM timing); `setup.sh` prints both p99 values |
| Network interface down/up → group rejoined, no restart | 🧪 | `net_rebind` | `net_rebind.log` | Exit 77 (SKIP) if the VM has no multicast interface. Host: 🖥️ `test_net_rebinder` |
| Pub/sub ordering, fan-out, overflow drops newest | 🧪 | `test_pubsub` | `test_pubsub.log` | Host: 🖥️ CTest |
| Shared-memory ring: no loss, no torn frames | 🧪 | `test_shmem_ring` | `test_shmem_ring.log` | Host: 🖥️ CTest |
| Native channel round trip | 🧪 | `test_ipc_channel` | `test_ipc_channel.log` | Skips off QNX |
| IPC latency table (UDS vs MsgSend vs shm) | 🧪 | `ipc_benchmark` | `ipc_benchmark.log` | Informational |
| `/dev/sensor0` read, set rate, status | 🧪 | `sensor_resmgr` | `sensor_resmgr.log` | — |
| Debug-proxy parser never overflows (`rcv_len` clamp) | 🖥️ | — | CI `fuzz_dbg_seed1..3` | ASan + UBSan, 3 × 300k packets per CI run |
| Kernel trace (`.kev`) with QPulse user events | 🧪 | (captured during `supervisor`) | `qpulse.kev` | Only if the image has `tracelogger` |
| SPDX header on every source file | 🖥️ | — | `safety_manifest.json` | 56 of 56 files |
| Torn read with interrupts disabled (`torn_read_qnx.c`) | 📋 | — | — | Built by `qnx_build_tests.sh`; not in the VM suite |
| Emergency-stop latency "12 µs" | 📋 | — | — | No log exists. Don't quote it until a test measures it |
| aarch64le (Raspberry Pi 5) build | 📋 | — | — | `make VARIANT=gcc_ntoaarch64le` is set up; no record that it was run |
| `USE_HW_MMIO` path | 📋 | — | — | Never compiled |
| Supervisor watchdog (who watches the supervisor) | 📋 | — | — | FMEA item F14 in `docs/safety.md` |

## How to turn 🧪 into ✅

```sh
tools/qnx-mac/setup.sh test     # or open the qnx job's qnx-vm-results artifact
ls build/qnx-mac/results/       # one <name>.log per row above, plus summary.txt
```

Read the log, confirm it shows PASS (not SKIPPED), then edit the row: set the
status to ✅ and put the CI run URL or the date in Notes.
