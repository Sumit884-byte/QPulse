<!-- SPDX-License-Identifier: MIT -->
# QPulse Sensor-Chain Hazard Analysis & FMEA

## 1. Scope & Design Disclaimer
This document provides a Failure Mode and Effects Analysis (FMEA) for the QPulse inertial sensor chain (`/dev/sensor0` -> QNX IPC / pub-sub -> `supervisor.c`).

* **Design work only:** This analysis is intended as structured engineering design work for the QPulse Automotive & Mobility prototype. It is **not** an ISO 26262 safety case, functional safety audit, or certification artifact.
* **Timing note:** All detection latencies and benchmarks referenced by QPulse are **measured in a QEMU VM** and do not constitute hard real-time guarantees on physical automotive hardware.
* **Threshold alignment:** All numerical thresholds and fault injection triggers match `docs/sensor-faults.md` (100 Hz nominal rate, MPU-6050 $\pm 4g$ reference).

---

## 2. Sensor-Chain FMEA Table

| Failure Mode | Potential Cause | Effect on Vehicle / System | Detection Mechanism (`supervisor.c`) | System Reaction | Detection Deadline |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Stuck output** | Frozen ADC, I2C register lockup, or stalled DMA buffer. | Control loop receives stale orientation/acceleration; vehicle fails to react to actual motion. | `|x[k] - x[k-1]| < 1e-5 m/s²` across all 3 accel axes for `N >= 5` (`WARNING`) / `N >= 10` (`SAFE_STATE`) consecutive frames. | `NORMAL -> WARNING` at 50 ms; force `SAFE_STATE` and send `STOP` to `/dev/sensor0` at 100 ms. | **100 ms** |
| **Bias drift** | Thermal runaway, MEMS mechanical stress, or uncalibrated offset shift. | Gradual heading/attitude error; vehicle drifts off intended trajectory over time. | 1 s (100-frame) rolling mean of `|accel_mag - 9.81|` exceeds `0.50 m/s²` (`WARNING`) / `1.50 m/s²` (`SAFE_STATE`). | Log drift in `WARNING`; force `SAFE_STATE` and send `STOP` to `/dev/sensor0` upon crossing `1.50 m/s²`. | **1000 ms** |
| **Noise burst (EMI)** | Motor switching interference, loose ground wire, or power-rail ripple. | Erratic high-frequency control commands; actuator chatter or loss of stability. | 20-frame (200 ms) rolling standard deviation exceeds `0.30 m/s²` (`WARNING`) / `1.00 m/s²` for 2 consecutive windows (`SAFE_STATE`). | Enter `WARNING` on first spike window; force `SAFE_STATE` and send `STOP` if sustained across 2 windows. | **400 ms** |
| **Saturation (rail clip)** | Damaged MEMS proof-mass, electrical short, or extreme unmodeled impact. | Clipped sensor readings blind the estimator to true acceleration/rotation magnitude. | Any axis `>= 98%` FSR (`>= 38.45 m/s²` accel or `>= 245 deg/s` gyro) for 1–2 frames (`WARNING`) / `>= 3` consecutive frames (`SAFE_STATE`). | Enter `WARNING` immediately; force `SAFE_STATE` and send `STOP` on 3rd consecutive clipped frame. | **30 ms** |
| **Dropout (bus fault)** | Disconnected wire, I2C bus hang, or `/dev/sensor0` resource manager crash. | Complete loss of inertial telemetry; closed-loop controller runs blind. | Frame age `(t_now - t_last_frame) > 20 ms` (`WARNING`) or `> 50 ms` / sequence gap `>= 5` (`SAFE_STATE`). | Enter `WARNING` at 20 ms; force `SAFE_STATE` and send `STOP` at 50 ms (or log fault if resmgr is dead). | **50 ms** |
| **Timing jitter** | RTOS priority inversion, CPU starvation, or bus contention. | Non-uniform `dt` corrupts discrete integration and degrades control phase margin. | Inter-frame delta `|dt - 10 ms| > 3 ms` (`WARNING`) or `> 5 ms` for `>= 3` frames within a 10-frame window (`SAFE_STATE`). | Enter `WARNING` on single violation; force `SAFE_STATE` and send `STOP` if persistent. | **100 ms** |
| **IPC / Supervisor starvation** | High-priority background task blocks pub/sub delivery or supervisor thread. | Delayed fault detection; vehicle stays active past safe reaction window. | Priority-aware pub/sub with priority inheritance (`bench_prio_inherit`) + frame-age watchdog check in `supervisor.c`. | Prevent inversion via priority inheritance; if frame age still breaches 50 ms, force `SAFE_STATE`. | **50 ms** |

---

## 3. Safe State Definition
When `supervisor.c` enters `SAFE_STATE`:
1. Immediately issues a `STOP` command to `/dev/sensor0` to halt untrusted sensor publication.
2. Records the fault type and detection latency (`p50`/`p99`/`max` in $\mu\text{s}$, measured in a QEMU VM).
3. Latches in `SAFE_STATE` until an explicit recovery/reset command is issued (preventing automatic oscillation back to `NORMAL` on intermittent wiring faults).