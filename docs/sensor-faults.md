# Sensor faults: model, injection and detection

QPulse simulates an InvenSense **MPU-6050** 6-axis IMU behind `/dev/sensor0`. The
resource manager can inject six common IMU faults, and the safety supervisor
(`src/supervisor_core.c`) must detect each one and reach `SAFE_STATE` within a
deadline. This page lists every threshold and the reason for it.

> Thresholds come from the datasheet, from published sensor-fault taxonomies, or
> from the frame rate. Detection latencies in this page come from the host unit
> test in **simulated time**. VM numbers are in the VM test log and are
> **measured in a QEMU VM**: they are not real-time guarantees.

## 1. Healthy signal model (`src/imu_model.c`)

| Quantity | Value in the model | Source |
|---|---|---|
| Accelerometer range | ±4 g (8192 LSB/g) | MPU-6050 PS rev 3.4, §6.2 (AFS_SEL = 1) |
| Gyroscope range | ±250 °/s = ±4.363 rad/s (131 LSB/(°/s)) | PS §6.1 (FS_SEL = 0) |
| Digital low-pass filter | 44 Hz accel / 42 Hz gyro | Register map §4.3 (DLPF_CFG = 3) |
| Accel noise density | 400 µg/√Hz → σ = **0.0327 m/s²** per axis | PS §6.2; noise bandwidth ≈ π/2 × 44 Hz ≈ 69 Hz |
| Gyro noise density | 0.005 °/s/√Hz → σ = **7.25 × 10⁻⁴ rad/s** | PS §6.1, same bandwidth |
| Accel bias (after calibration) | (0.049, −0.029, 0.078) m/s² (≤ 8 mg) | Inside the ±50 mg (X/Y), ±80 mg (Z) zero-g offset of PS §6.2 |
| Gyro bias (after calibration) | (0.0021, −0.0012, 0.0030) rad/s | Residual after start-up calibration; raw ZRO is ±20 °/s |
| Gravity | +9.80665 m/s² on z (vehicle level) | — |
| Road vibration | 0.15 m/s² at 12 Hz on z | Typical body vibration of a car on a smooth road; small next to the 1 m/s² noise limit |
| Temperature | 25 °C + 0.5 °C sine (10 min period) + noise | — |

`tests/host/test_imu_model.c` checks the model over 10,000 samples: the mean
of each axis matches gravity plus bias, and σ matches the datasheet value within
statistical tolerance.

## 2. Fault table

Injected with `echo FAULT=<name> > /dev/sensor0` or with
`devctl(DCMD_SENSOR_SET_FAULT)` (`include/ipc_contract.h`, contract v3).
`FAULT=none` clears the fault. `DCMD_SENSOR_GET_STATUS` reports the active
fault, and every faulty frame carries `STATUS_FAULT_INJECTED`.

| Fault | Real-world cause | What injection does (`src/sensor_fault.c`) | Detection rule (defaults, T = 1/rate) | Deadline at 50 Hz |
|---|---|---|---|---|
| **stuck** (frozen output) | I²C bus lock-up, a FIFO that stops updating, firmware hang. The "CONSTANT" fault in Sharma et al. | Every frame repeats the last delivered sample bit for bit. The sequence id and timestamp still advance | 3 bit-identical frames in a row that also span ≥ 50 ms. Real noise (σ 0.03 m/s²) makes two equal float samples practically impossible | 130 ms |
| **drift** (bias drift) | Temperature-driven offset change, ageing, mounting stress (PS §6.2: zero-g level change over 0–70 °C is ±35 mg on X/Y and ±60 mg on Z) | Adds 2.0 m/s² per second to accel z | Low-pass the norm \|a\| (τ = 0.5 s) and compare it with a 1 s start-up reference. WARNING at 0.3 m/s², SAFE at 0.6 m/s². Only plausible frames feed it, so noise and saturation do not trigger a false drift | 1240 ms |
| **noise** (EMI burst) | Ignition, motor or PWM interference coupling into the sensor lines. The "NOISE" fault in Ni et al. | Adds white noise, σ 3.0 m/s² (accel) and 0.5 rad/s (gyro) | Rolling σ of first differences divided by √2 (this removes drift and slow motion) over W = clamp(0.16 × rate, 8, 64) frames. SAFE above 1.0 m/s² (≈ 30 × the healthy σ) or 0.2 rad/s | 160 ms |
| **saturation** | A shock beyond ±4 g, or a failed sensor pinned at a rail | Pins accel z at +4 g and gyro z at full scale | \|x\| ≥ 0.98 × full scale on any axis for 3 frames in a row | 120 ms |
| **dropout** | Lost bus or power, a crashed driver | No new frames at all | Supervisor's own timer: no frame for max(4T, 30 ms) → WARNING, for max(6T, 60 ms) → SAFE | 160 ms |
| **jitter** (timing) | Bus contention, an overloaded producer | Randomly skips 1–2 ticks (p = 0.5) | An interval off by more than 0.5 T is an event. 2 events in the last 8 frames → WARNING, 4 → SAFE | 1240 ms |

Two transport checks run alongside the fault checks:

- **Stale frame**: a frame older than max(5T, 100 ms) on arrival, or 3 repeated sequence ids.
- **Sequence gap**: more than max(5, rate/10) frames lost within one second.

### Why each threshold

- **Counts of 3 frames** (stuck, saturation, stale). One bad frame is not
  enough: a real shock can saturate for a frame. Three frames at 50 Hz is
  60 ms, which leaves most of a fault-tolerant time interval of a few hundred
  ms for the reaction. A real FTTI comes from the vehicle-level hazard analysis.
- **Noise limit of 1.0 m/s²** is about 30 times the healthy σ. Vibration at
  12 Hz adds about 0.15 m/s², so a healthy run never comes near the limit. The
  host test runs healthy sensors at 10, 50, 100, 500 and 1000 Hz with 2 % timing
  jitter and gets **zero** warnings.
- **Drift limit of 0.6 m/s²** (≈ 60 mg) is just above the datasheet's
  worst-case temperature drift of the zero-g level (±60 mg on Z). Anything larger is a fault, not ordinary
  temperature change.
- **Deadline** = detection time + a margin of max(2T, 20 ms) for scheduling:
  - stuck: max(4T, 50 ms + 2T);
  - saturation: 4T;
  - noise: (W/2 + 2) T;
  - dropout: the SAFE timeout;
  - drift: 1200 ms;
  - jitter: max(1 s, 60T).

  `safety_manifest --emit-safety-manifest` prints the deadline at every rate,
  computed by the same function the tests use.

### Cause precedence

The checks run in this order, and the first one that fires names the cause:
dropout → stale → sequence gap → stuck → saturation → noise → drift → jitter.
SAFE_STATE **latches**: once it is reached, only `sup_reset()` (an operator
action) clears it. Saturated frames are kept out of the noise window, and the
drift filter takes only frames that are not saturated, not noisy and not stuck.
This is what keeps each fault reporting its own cause.

## 3. Detection latency (host, simulated time)

Results from `tests/host/test_supervisor.c` at 50 Hz, 200 trials per fault,
with random injection times. This is **simulated time on the host, not a VM
and not real hardware**.

| Fault | p50 | max | Deadline |
|---|---|---|---|
| stuck | 59 ms | 61 ms | 130 ms |
| drift | 678 ms | 681 ms | 1240 ms |
| noise | 20 ms | 60 ms | 160 ms |
| saturation | 59 ms | 61 ms | 120 ms |
| dropout | 119 ms | 121 ms | 160 ms |
| jitter | 279 ms | 1000 ms | 1240 ms |

The test also covers 20, 100 and 1000 Hz. In the QNX VM suite,
`qp_supervisor_test` injects every fault into the real resource manager and
prints p50, p99 and max in µs, **measured in a QEMU VM**. The VM log is in
`build/qnx-mac/results/supervisor.log`.

## 4. Limitations

- The drift check assumes the vehicle is roughly level and not accelerating
  for long periods: it watches |a| against gravity. Sustained braking or a
  steep hill looks like drift. A production system would cross-check with
  wheel speed or GNSS.
- Jitter detection at 1 kHz needs real hardware timing. In an emulated VM the
  host scheduler adds jitter of its own.
- One sensor cannot tell a real ±4 g crash from a saturated sensor. Telling
  them apart needs redundancy (a second IMU), which is outside the scope.

## Sources

- InvenSense, *MPU-6000 and MPU-6050 Product Specification*, PS-MPU-6000A-00, rev 3.4 (2013), §6.1–6.2.
- InvenSense, *MPU-6000 and MPU-6050 Register Map and Descriptions*, RM-MPU-6000A-00, rev 4.2, §4.3 (CONFIG / DLPF).
- A. B. Sharma, L. Golubchik, R. Govindan, "Sensor faults: Detection methods and prevalence in real-world datasets," *ACM Transactions on Sensor Networks* 6(3), 2010.
- K. Ni et al., "Sensor network data fault types," *ACM Transactions on Sensor Networks* 5(3), 2009.
