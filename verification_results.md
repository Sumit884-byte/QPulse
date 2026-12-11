# QPulse — Host Verification Results

*Run on:* 2026-11-20
*Runner:* `bash scripts/verify_deliverables.sh`

| Host | Toolchain | Result |
|---|---|---|
| Windows / MSYS2 MinGW-w64 | g++ 13.2.0; no `qcc`, `make`, `cmake`, `qemu` | **PASS 13 / FAIL 0 / SKIP 17** |
| WSL2 Ubuntu (x86_64) | gcc/g++ + `make`; no `qcc`; `ulimit -r` = 0 | **PASS 14 / FAIL 0 / SKIP 16** |

Everything below was executed on one of those hosts. No QNX target exists on this
machine (see *QNX availability* at the end), so the SKIP items are not "probably
fine" — they are untested.

---

## What actually passed on the host

| Check | Evidence |
|---|---|
| `test_pubsub` (5 tests: in-order/no-loss, fan-out, overflow-drops-newest, single-publisher rule, stop-without-traffic) | `PASSED (0 failures)` |
| `test_priority` (fixed + inherit modes) | runs, both report `priority check: SKIPPED` — no RT scheduling on Windows |
| Wakeup abstraction (E3-4) | 100 000 iterations: min 0 ns, **avg 716.5 ns**, max 117.8 µs (POSIX condvar path) |
| Pub/sub under noisy-neighbor stress (E3-5) | 5000 msgs: received 1747 / 2000, dropped 253, sequence gaps 204, p50 14.1 µs — **verdict SKIPPED, numbers not evidence** |
| Priority inversion (E1-5 / E2-3) | builds, runs, `SKIPPED (RT scheduling not applied)` |
| 100 publishes into a full ring | 13 µs, never blocks — the no-backpressure claim holds |
| `USE_HW_MMIO` hook present (E1-9) | `#ifdef` confirmed in `src/sensor_resmgr.c`; the MMIO branch is never compiled |
| Shared-memory unlink (E4-7) | **Linux only**: `PASS: shm_unlink(/sensor_ring_shm) -> ENOENT`. Cannot build on MinGW (no `<sys/mman.h>`), so Windows reports SKIP |

The host numbers are **not** real-time numbers. Windows has no `SCHED_FIFO`, so the
publisher, subscriber and CPU hog all run at equal priority. Any latency p50/p99
produced here is memory-copy throughput, not scheduling latency.

---

## Bugs fixed in this pass

1. **`qnx_build_tests.sh` and `qnx_run_tests.sh` pointed at the wrong root.**
   `ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"` — both scripts live in
   the repo root, so `ROOT` resolved to `Desktop/qnx` (the *parent*) and every
   `qcc ... -I "$ROOT/include"` referenced a nonexistent path. The runbook's step 10
   (`./qnx_build_tests.sh`) would have failed on the first file. Removed the `/..`.

2. **`verify_deliverables.sh` reported a false PASS for E3-5.**
   `pubsub_latency_bench` exits 0 even when it prints `latency check: SKIPPED`, and the
   script only checked the exit code — so an unmeasured latency claim passed. The
   script now inspects the verdict line and reports SKIP.

3. **Stale cross-platform binaries in `bin/`.**
   `bin/` contains Linux ELF binaries from an earlier build. On Windows the script's
   build wrote `bin/<name>.exe` while invoking `bin/<name>`, so it executed the stale
   Linux binary and reported `Exec format error` as a test failure. The script now
   builds into `hostbuild/` with the correct `.exe` suffix.
   *Action for you:* run `make clean` (or delete `bin/`) so nobody demos a binary that
   doesn't match the source.

4. **`pubsub_latency_bench` mislabeled dropped-message gaps as reordering.**
   It printed `out_of_order 647`. A single publisher on one SPSC ring cannot reorder
   messages; those were sequence gaps caused by ring overflow. Renamed to
   `sequence gaps` so the number means what it says.

5. **`test_shm_unlink.c` (E4-7) cannot build on Windows.** It includes `<sys/mman.h>`,
   which MinGW does not ship. The "runs on host" claim in `verification_gaps.md` is
   Linux-only. The script now reports SKIP with the reason instead of FAIL.
   It will build and run normally on the QNX target or a Linux host.

---

## QNX availability — checked, not present

| Where | Finding |
|---|---|
| Windows PATH | no `qcc`, `q++`, `qconn`, `qemu-system-x86_64` |
| Windows env | `QNX_HOST` / `QNX_TARGET` unset |
| `C:\qnx800`, `C:\qnx700`, `C:\Program Files\QNX` | absent |
| WSL2 Ubuntu | no `qcc`, no `~/qnx*`, no `qnxsdp-env.sh` |
| `C:\qnx-vbox-image` | **empty directory** |
| VirtualBox | installed; 2 VMs registered but both `<inaccessible>`, no `.vbox` files on disk, no registered disks |
| Downloads | no QNX installer or SDP tarball |

Installing SDP 8.0 needs a myQNX account, a non-commercial license deployed to
that account, and a QNX Software Center login — steps 1–6 of
`QNX_TARGET_INSTALL_AND_TEST.md`. They cannot be automated from here.

WSL2 cannot substitute for the RT numbers either: `ulimit -r` is **0**, so an
unprivileged user cannot request `SCHED_FIFO`. The RT benches correctly report
`SKIPPED` there exactly as they do on Windows.

---

## What still needs the QNX target (16 SKIP)

**Needs `qcc` to compile:**
- `torn_read_qnx.c` (E1-3) — QNX-only, calls `ThreadCtl(_NTO_TCTL_IO)` and uses inline `cli`/`sti`.
- `tests/qnx/bench_pulse_burst.c` (E1-4 / E2-5) — QNX-only, `MsgSendPulse` burst with a 5 ms stall (replaces the removed `pulse_burst_qnx.c`).
- `test_shm_unlink.c` (E4-7) on QNX.

**Needs real RT scheduling:**
- Priority-inversion bound < 300 µs (E1-5) and priority inheritance ≤ 3 pulses (E2-3).
- Pub/sub p50/p99 under a noisy neighbor (E2, E3-5).
- Noise-neighbor jitter comparison.

**Needs the resource manager running:**
- RM crash-9 + client reconnect (E1-1, E4-6).
- Pulse survives sender death (E2).
- `devctl SET_RATE` live change, 20-frame read, emergency-stop latency (E4).
- Name-service coid persistence across restart (E2).

---

## Blocking risk: there are two conflicting `ipc_contract.h` files

Not fixed here, because freezing the contract needs sign-off from all four owners.
But this will break the moment E2 bridges E1's resmgr to E3's middleware:

| | `include/ipc_contract.h` (E1, "FROZEN v1") | `include/qpulse/ipc_contract.h` (E3, "DRAFT v1") |
|---|---|---|
| Include guard | `QPULSE_IPC_CONTRACT_H` | `QPULSE_IPC_CONTRACT_H` — **same** |
| Device path | `DCMD_DEVICE_PATH` | `QP_DEVICE_PATH` |
| Data-ready pulse | `PULSE_RING_DATA_READY` = MIN+**2** | `QP_PULSE_DATA_READY` = MIN+**0** |
| Payload | `sensor_frame_t` (48 B by ABI) | `qp_sensor_sample_t` (16 B) |
| Version macro | `QP_CONTRACT_VERSION 1u` | `QP_CONTRACT_VERSION 1u` — **same** |

Two headers with the same guard and the same version number: whichever is included
first silently wins and the other's definitions vanish, with no error. Pick one
(E3's doc already asks for exactly this), bump the version, and delete the other.

---

## Reproducing

```bash
bash scripts/verify_deliverables.sh      # host only, no qcc required
```

On a machine with `make`, `make bench` and `make verify` do the same thing and also
write to `bin/`.
