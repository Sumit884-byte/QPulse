# QPulse MEMS IMU Sensor Fault Specification

## 1. Reference Sensor & Assumptions
Thresholds below are derived from the **InvenSense MPU-6050** MEMS IMU datasheet (typical automotive/robotics configuration) and first-principles signal limits. Adjust sample counts (`N`) if `/dev/sensor0` runs at a different nominal rate.

* **Nominal sampling rate ($f_s$):** 100 Hz (nominal frame period $T_s = 10\text{ ms}$)
* **Accelerometer full-scale range (FSR):** $\pm 4g$ ($\pm 39.24\text{ m/s}^2$)
* **Gyroscope full-scale range (FSR):** $\pm 250^\circ/\text{s}$ ($\pm 4.36\text{ rad/s}$)
* **Nominal accelerometer RMS noise ($\sigma$):** $\approx 0.03\text{ m/s}^2$ (from $400\ \mu g/\sqrt{\text{Hz}}$ across a ~50 Hz DLPF bandwidth)
* **State machine:** `NORMAL` -> `WARNING` -> `SAFE_STATE` (sends `STOP` to `/dev/sensor0`)

---

## 2. Failure Modes, Thresholds, and Reactions

| Fault | What it looks like in the data | Detection rule and threshold | Reaction & deadline | Threshold basis |
| :--- | :--- | :--- | :--- | :--- |
| **Stuck output** | Identical raw/scaled value across consecutive frames (frozen ADC or I2C register lockup). | `|x[k] - x[k-1]| == 0` (or `< 1e-5` m/s²) on all 3 accel axes for `N` consecutive frames.<br>• `WARNING`: `N >= 5` frames (50 ms)<br>• `SAFE_STATE`: `N >= 10` frames (100 ms) | Transition `NORMAL -> WARNING` at 50 ms; force `SAFE_STATE` + `STOP` at **100 ms**. | A live MPU-6050 always exhibits thermal/white noise ($\sigma \approx 0.03\text{ m/s}^2$); 10 identical samples in a row has near-zero probability in healthy hardware. |
| **Bias drift** | Slow DC offset growth away from expected $1g$ ($9.81\text{ m/s}^2$) gravity vector during steady state. | Rolling mean (1 s / 100 frames) of `|accel_mag - 9.81|` exceeds threshold.<br>• `WARNING`: `> 0.50 m/s²` (~50 mg)<br>• `SAFE_STATE`: `> 1.50 m/s²` (~150 mg) | Log drift in `WARNING`; force `SAFE_STATE` + `STOP` within **1000 ms** (1 window) of crossing $1.50\text{ m/s}^2$. | MPU-6050 initial zero-g tolerance is typically $\pm 50\text{–}80\text{ mg}$; sustained drift $> 150\text{ mg}$ indicates MEMS mechanical stress, thermal runaway, or uncalibrated failure. |
| **Noise burst (EMI)** | Short, high-variance spikes caused by motor switching, loose ground, or electromagnetic interference. | Rolling standard deviation ($\sigma_{win}$) over 20 frames (200 ms) exceeds multiple of nominal $\sigma$.<br>• `WARNING`: `sigma_win > 0.30 m/s²` (~10x nominal $\sigma$)<br>• `SAFE_STATE`: `sigma_win > 1.00 m/s²` (~33x nominal $\sigma$) for 2 consecutive windows | Enter `WARNING` on first spike window; force `SAFE_STATE` + `STOP` within **400 ms** if sustained. | Distinguishes brief road bumps from sustained EMI corruption well above the $0.03\text{ m/s}^2$ datasheet noise floor. |
| **Saturation** | Signal clipped at positive or negative full-scale rail (damaged MEMS element or rail short). | Any axis meets or exceeds 98% of FSR (`>= 38.45 m/s²` for $\pm 4g$ accel, or `>= 245 deg/s` for gyro).<br>• `WARNING`: 1–2 frames<br>• `SAFE_STATE`: `>= 3` consecutive frames (30 ms) | Enter `WARNING` immediately; force `SAFE_STATE` + `STOP` within **30 ms**. | Normal vehicle dynamics stay well below $\pm 4g$; 3 consecutive clipped frames rule out a single-sample glitch and confirm rail lock. |
| **Dropout (bus fault)** | No new frames arriving from `/dev/sensor0` (disconnected wire, I2C bus hang, or resource manager stall). | Frame age `(t_now - t_last_frame)` or sequence gap exceeds deadline.<br>• `WARNING`: age `> 20 ms` (1 missed frame)<br>• `SAFE_STATE`: age `> 50 ms` (5 missed frames) or sequence gap `>= 5` | Enter `WARNING` at 20 ms; force `SAFE_STATE` + `STOP` within **50 ms**. | At 100 Hz ($T_s = 10\text{ ms}$), 50 ms without fresh inertial data is the hard upper bound before closed-loop control becomes blind. |
| **Timing jitter** | Uneven spacing between consecutive frame timestamps (scheduler starvation or bus contention). | Inter-frame delta `|dt - 10 ms|` exceeds tolerance.<br>• `WARNING`: `|dt - 10 ms| > 3 ms` (30% of $T_s$)<br>• `SAFE_STATE`: `|dt - 10 ms| > 5 ms` (50% of $T_s$) for `>= 3` frames within a 10-frame window | Enter `WARNING` on single jitter violation; force `SAFE_STATE` + `STOP` within **100 ms** if persistent. | Real-time control loops assume uniform $T_s$; jitter $> 50\%$ breaks discrete integration and indicates RTOS priority inversion or bus overload. |

---

## 3. Fault Injection Commands (for `sensor_resmgr`)
To verify the supervisor in the QEMU VM (`qp_supervisor_test`), `sensor_resmgr` should accept these write commands on `/dev/sensor0`:

* `FAULT=none` — restore normal IMU signal model
* `FAULT=stuck` — freeze output at last sample
* `FAULT=drift` — add $+0.2\text{ m/s}^2$ per second ramp to $z$-axis
* `FAULT=noise` — inject $\sigma = 2.0\text{ m/s}^2$ white noise burst
* `FAULT=saturation` — clamp output to $+39.24\text{ m/s}^2$
* `FAULT=dropout` — pause frame publication
* `FAULT=jitter` — add random $\pm 6\text{ ms}$ delay between frames