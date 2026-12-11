# Demo video script (draft, target 2:45)

> Under 3 minutes. Record the terminal at a readable font size. Every on-screen
> timing gets a caption: "measured in a QEMU VM: not a real-time guarantee".

| Time | Screen | Voice-over |
|---|---|---|
| 0:00–0:15 | Title card: "QPulse: a QNX sensor pipeline that notices bad data" | "Sensors fail quietly: values freeze, drift or stop. QPulse is a QNX 8.0 pipeline that catches those faults and reacts within a deadline." |
| 0:15–0:40 | README architecture diagram | "A resource manager publishes a simulated MPU-6050 at /dev/sensor0. Frames go over native QNX message passing and pulses to priority-aware subscribers. A supervisor at the highest priority watches the stream." |
| 0:40–1:20 | Split terminal: left `sensor_resmgr 50`, right `supervisor 50`. Type `echo FAULT=stuck > /dev/sensor0` | "Let's freeze the sensor." (supervisor prints WARNING, then SAFE_STATE cause=stuck, STOP sent) "Detected in about [..] milliseconds, inside the 130 ms deadline, and the sensor is stopped." Repeat quickly with `FAULT=noise`, then `FAULT=dropout` |
| 1:20–1:45 | `setup.sh test` summary and the `supervisor` latency table | "This isn't a one-off demo. CI boots QNX in QEMU and injects all six faults, several times each. Every one must reach SAFE_STATE, with the right cause, in time." Caption: measured in a QEMU VM |
| 1:45–2:10 | `resmgr_crash` log: `kill -9`, then `>>> RECONNECT #1` | "We kill the sensor driver with kill -9 in the middle of a read. The client reconnects and keeps going. The supervisor sees the gap as a dropout." |
| 2:10–2:30 | System Profiler with the `.kev`: fault inject → state change → STOP | "Kernel trace events put the injection, the detection and the reaction on one timeline with the scheduler." |
| 2:30–2:45 | Priority table from the README | "And the plumbing respects priorities: our subscriber stays at priority 50 under load. With the protections off, it drops to 20." Close: "QPulse: tested in a QNX VM, on every pull request." |

**Before recording:** run `QPULSE_SCALE=full tools/qnx-mac/setup.sh test`,
copy the real latencies into the `[..]` gaps, and keep the log for the
Devpost page.
