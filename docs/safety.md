# Safety design and FMEA

> **Scope.** This is design work in the style of ISO 26262 Part 9 / IEC 60812
> FMEA. It is **not** an ISO 26262 safety case and not certification evidence.
> No hazard analysis (HARA) was done for a real vehicle, and the ASIL labels
> below are assumptions made for this design exercise. Timings come from the
> host in simulated time, or are **measured in a QEMU VM**. Neither is a
> real-time guarantee.

## 1. Item and safety goal

**Item:** the IMU data path. The `/dev/sensor0` resource manager feeds
subscribers at 1–1000 Hz (default 50 Hz), and the safety supervisor watches it.

**Assumed safety goal (SG-1):** a consumer must never act on IMU data that is
frozen, missing, too old or implausible for longer than the detection deadline.
When such data is found, the system goes to a defined safe state.

**Safe state:** the supervisor sends `STOP` to `/dev/sensor0`, so no more
frames are produced and consumers see no new data. It also latches
`SAFE_STATE` and logs the cause and the detection latency. A downstream
controller is expected to treat "no frames" as "hold or degrade" (that part is
outside the scope).

## 2. Architecture for freedom from interference

| Element | Process | SCHED_FIFO prio | Why |
|---|---|---|---|
| Safety supervisor (`supervisor`) | own process | **55** | Highest application priority, so a busy consumer can't delay detection |
| Sensor subscriber | own process | 50 | — |
| Control | own process | 40 | — |
| Publisher / sensor resmgr | own process | 20 | — |
| Logging | own process | 10 | — |

- **Spatial.** Every element is a separate QNX process with its own address
  space. The supervisor talks to the sensor only through `/dev/sensor0`
  (`read`, `write`, `devctl`), so a crash in the resource manager can't
  corrupt the supervisor.
- **Temporal.** The supervisor's reader thread blocks in `read()`. The
  detection thread waits on a condvar with a deadline, so **a dropout is
  detected by the supervisor's own timer**, not by data that never arrives.
  Subscriber channels use `_NTO_CHF_FIXED_PRIORITY`, so a low-priority sender
  can't lower a high-priority receiver (shown in the VM, see `docs/engineer3.md`).
- **Restart.** If `/dev/sensor0` disappears, the supervisor link reopens it
  with a 20 ms backoff. `test_client --reconnect-ms` does the same. The VM
  suite kills the resource manager with `kill -9` mid-read to prove it.

## 3. FMEA

Severity (S), occurrence (O) and detection (D) are rated 1–10. RPN = S×O×D.
"D after" is the detection rating with the supervisor in place.

| # | Component / function | Failure mode | Effect on item | S | O | D before | Detection / mitigation | D after | RPN before → after | Verified by |
|---|---|---|---|---|---|---|---|---|---|---|
| F1 | IMU output | Stuck (frozen value) | Controller acts on a constant value; motion goes unseen | 9 | 4 | 9 | 3 identical frames over ≥ 50 ms → SAFE + STOP | 2 | 324 → 72 | host test; VM `supervisor` (stuck) |
| F2 | IMU output | Bias drift | Slow error in estimated attitude or acceleration | 7 | 5 | 9 | Low-passed \|a\| against a calibrated reference; WARNING at 0.3, SAFE at 0.6 m/s² | 3 | 315 → 105 | host; VM (drift) |
| F3 | IMU output | EMI noise burst | Jumpy control output | 7 | 4 | 7 | σ of first differences > 1.0 m/s² → SAFE | 2 | 196 → 56 | host; VM (noise) |
| F4 | IMU output | Saturation | Clipped data under-reports a shock | 8 | 3 | 8 | ≥ 0.98 FS for 3 frames → SAFE | 2 | 192 → 48 | host; VM (saturation) |
| F5 | Bus / driver | Dropout (no frames) | Consumer keeps the last value | 9 | 4 | 8 | Supervisor timer: 6T / 60 ms → SAFE | 1 | 288 → 36 | host; VM (dropout) |
| F6 | Producer timing | Jitter / skipped ticks | Integration errors, uneven control loop | 5 | 5 | 8 | ≥ 4 interval errors in 8 frames → SAFE | 3 | 200 → 75 | host; VM (jitter) |
| F7 | Resource manager | Crash (`kill -9`) | Readers get errors; data stops | 8 | 3 | 5 | Dropout → SAFE; clients and the supervisor reopen the device | 2 | 120 → 48 | VM `resmgr_crash` |
| F8 | Transport | Lost frames (ring overrun) | Missing samples | 6 | 4 | 6 | Sequence-gap check; `overrun_count` in status | 2 | 144 → 48 | host |
| F9 | Transport | Stale or replayed frame | Old data treated as new | 8 | 2 | 7 | Frame age > max(5T, 100 ms), or a repeated sequence id → SAFE | 2 | 112 → 32 | host |
| F10 | Pulse sender | Sender dies (`kill -9`) | Subscriber stops waking | 6 | 3 | 6 | Pulses are kernel objects; the channel keeps working | 3 | 108 → 54 | VM `pulse_survival` |
| F11 | Scheduler | Priority inversion | Subscriber delayed by a lower-priority hog | 8 | 4 | 7 | `PTHREAD_PRIO_INHERIT`, fixed-priority channels | 3 | 224 → 96 | VM `bench_prio_inherit`, `test_priority_*` |
| F12 | Debug proxy | Oversized packet | Buffer overflow | 9 | 3 | 6 | `rcv_len` clamped to the buffer; fuzzed with ASan/UBSan | 2 | 162 → 54 | host CI fuzzer |
| F13 | Network | Interface down/up | Multicast group lost silently | 5 | 4 | 7 | Re-binder notices the change and rejoins the group | 2 | 140 → 40 | VM `net_rebind` |
| F14 | Supervisor itself | Crash or hang | Faults go unseen | 9 | 2 | 9 | **Open:** needs an external watchdog (QNX HAM or a hardware watchdog) | 9 | 162 → 162 | — |

## 4. Residual risks and open items

- **F14:** nothing watches the supervisor yet. The next step is a QNX High
  Availability Manager entry, or a hardware watchdog that the supervisor
  kicks only while it is healthy.
- **Common cause.** The supervisor reads the same sensor it judges. Faults
  that look plausible (a slow drift below 60 mg, or a believable wrong value)
  need a second, independent sensor.
- **Timing evidence.** All latencies are simulated or **measured in a QEMU
  VM**. Real WCET needs the target board under load.
- **Safe-state hand-off.** What a consumer does after `STOP` is outside the
  scope.

The machine-readable summary (priorities, deadlines, reactions) is produced by
`safety_manifest --emit-safety-manifest`. See also [sensor-faults.md](sensor-faults.md).
