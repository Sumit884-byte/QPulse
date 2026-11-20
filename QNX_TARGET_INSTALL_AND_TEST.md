# QPulse — QNX SDP 8.0 Target Install & Test Runbook

This guide gets you from **nothing installed** to running all 15 QNX-target-only
verification gaps on a QNX 8.0 target (QEMU x86_64 quick-start image, no hardware
required). It is written for your WSL2 Linux host.

> **What I cannot do for you:** create a myQNX account or download licensed QNX
> software on your behalf. Steps 1–3 require your myQNX credentials.

---

## Phase 1 — Get a free QNX SDP 8.0 license

### 1. Create a myQNX account
- Go to https://www.qnx.com/ and create a free myQNX account.

### 2. Request the non-commercial license
- Log in to myQNX → hover **Developers** → click **FREE Non-Commercial License**.
- Accept the terms. You should receive an email within ~30 min saying the license is ready.

### 3. Deploy the license to yourself
- Go to https://qnx.com/account/dashboard/ → under **Users**, click
  **Click to deploy to users** → **Deploy** → enter the email tied to your myQNX account.

---

## Phase 2 — Install QNX SDP 8.0 on the WSL2 host

### 4. Install QNX Software Center (Linux)
```bash
cd ~/Downloads
wget https://www.qnx.com/download/group.html?programid=29178 \
     -O qnx-setup-linux.run   # or download via browser
chmod +x qnx-setup-linux.run
./qnx-setup-linux.run
```
- Accept the license, pick an install path (default `~/qnx`), log in with myQNX when prompted.

### 5. Install QNX SDP 8.0 via QNX Software Center
- Launch QNX Software Center → **Add Installation** → expand
  **QNX Software Development Platform 8.0** → select it → **Next** → accept license → **Finish**.
- Package ID: `com.qnx.qnx800`. Installs to `~/qnx800` by default.

### 6. Source the QNX environment
```bash
source ~/qnx800/qnxsdp-env.sh
which qcc   # should print a path like ~/qnx800/host/linux/x86_64/usr/bin/qcc
```

---

## Phase 3 — QEMU target (QNX 8.0 quick-start image)

### 7. Install QEMU (WSL2 Ubuntu)
```bash
sudo apt-get update
sudo apt-get install -y qemu-system-x86 openssh-client
```

### 8. Get the QNX 8.0 quick-start image
In QNX Software Center, install the image package:
- **x86_64 QEMU quick start** — package `com.qnx.qnx800.quickstart.x86` (check exact name in QSC)
- Or download the QNX 8.0 Quick Start Target Image from the QNX download center.

The image installs to `~/qnx800/images` (or similar). Look for a bootable image/IFS for `x86_64` QEMU.

### 9. Boot the QNX target under QEMU
Example (adjust paths to your installed image):
```bash
qemu-system-x86_64 \
  -machine q35,accel=kvm:tcg \
  -cpu host \
  -m 2048 \
  -smp 2 \
  -drive file=~/qnx800/images/qnx800-x86_64.qcow2,format=qcow2 \
  -netdev user,id=net0,hostfwd=tcp::2222-:22 \
  -device e1000,netdev=net0 \
  -nographic
```
- The QNX quick-start image defaults to user `qnx` / password `qnx`.
- SSH into it from the host: `ssh -p 2222 qnx@localhost`

> If you have a Raspberry Pi 4/5, use `gcc_ntoaarch64le` instead and deploy to the board directly.

---

## Phase 4 — Build the QNX tests (on the host)

### 10. Build all QNX-only test binaries
```bash
cd /mnt/c/Users/Admin/Desktop/qnx/QPulse
source ~/qnx800/qnxsdp-env.sh
export QNX_VARIANT=gcc_ntox86_64   # or gcc_ntoaarch64le for Pi
chmod +x qnx_build_tests.sh
./qnx_build_tests.sh
```

This builds:
| Binary | Gap |
|--------|-----|
| `bin/torn_read_qnx` | E1-3 torn read / race on lock-free ring |
| `bin/pulse_burst_qnx` | E1-4 lost/dup/late pulses + E2-5 under load |
| `bin/priority_inversion_bench` | E1-5 + E2-3 priority inversion / inheritance |
| `bin/wakeup_bench_qnx` | E3-4 wakeup abstraction (QNX MsgSendPulse) |
| `bin/pubsub_latency_bench_qnx` | E3-5 pub/sub latency under stress |
| `bin/test_shm_unlink_qnx` | E4-7 shared-memory unlink at startup |

### 11. Copy binaries to the QNX target
```bash
scp -P 2222 bin/torn_read_qnx bin/pulse_burst_qnx bin/priority_inversion_bench \
    bin/wakeup_bench_qnx bin/pubsub_latency_bench_qnx bin/test_shm_unlink_qnx \
    qnx@localhost:/tmp/
```

Also build and copy the resource manager + client (E1 core):
```bash
make VARIANT=gcc_ntox86_64   # builds bin/sensor_resmgr bin/test_client
scp -P 2222 bin/sensor_resmgr bin/test_client qnx@localhost:/tmp/
```

---

## Phase 5 — Run the remaining 15 gaps on the QNX target

### 12. Run the QNX test suite
**Option A — from the host (SSH into target):**
```bash
export QNX_TARGET_IP=localhost
export QNX_TARGET_PORT=2222   # adjust qnx_run_tests.sh if you use a non-22 port
export QNX_TARGET_USER=qnx
chmod +x qnx_run_tests.sh
./qnx_run_tests.sh
```

**Option B — directly on the QNX target:**
```bash
ssh -p 2222 qnx@localhost
cd /tmp
chmod +x torn_read_qnx pulse_burst_qnx priority_inversion_bench \
    wakeup_bench_qnx pubsub_latency_bench_qnx test_shm_unlink_qnx
# then run each test manually, or copy qnx_run_tests.sh to the target and run with --local
```

### What each gap does on target

| Gap | Command on QNX target | What to look for |
|-----|----------------------|------------------|
| E1-1 crash-9 + reconnect | `./sensor_resmgr &` → `kill -9 <pid>` → `./test_client` | Client prints `>>> RECONNECT #1` |
| E1-3 torn read | `./torn_read_qnx 1000` | `corrupted = 0`, `PASS` |
| E1-4 + E2-5 pulse burst | `./pulse_burst_qnx sub &` then `./pulse_burst_qnx pub` | `duplicates=0 late=0 lost=0`, `PASS` |
| E1-5 + E2-3 inversion | `./priority_inversion_bench 300` | `max priority inversion: < 300.0 us`, `PASS` |
| E3-4 wakeup | `./wakeup_bench_qnx 100000` | min/avg/max wake latency, `PASS` |
| E3-5 pub/sub latency | `./pubsub_latency_bench_qnx 5000 5` | p50/p99/max latency us, `PASS` |
| E4-7 shm unlink | `./test_shm_unlink_qnx` | `PASS: shm_unlink(...) -> ENOENT` |

---

## Phase 6 — Demo video (hackathon submission)

`verification_gaps.md` already scripts **Concept 1–5** (Latency Duel, Pulse survives death, Noisy neighbor, Devctl rate change, Emergency stop) as 5 short screen captures. Record these on the QNX target and edit into a <3 min YouTube video for the Devpost submission.

---

## Troubleshooting

| Problem | Fix |
|---------|-----|
| `qcc: command not found` | You didn't `source qnxsdp-env.sh` after installing SDP 8.0 |
| SSH connection refused | QEMU isn't running, or `hostfwd=tcp::2222-:22` wasn't set |
| `permission denied` running binaries | `chmod +x` each binary after `scp` |
| Torn-read needs root | Run `./torn_read_qnx` as root on QNX (it calls `ThreadCtl(_NTO_TCTL_IO)`) |
| No `qnx` user on target | Use the default quick-start image credentials (`qnx`/`qnx`) |

---

**Next step:** Create your myQNX account, get the license, install QNX SDP 8.0 via QNX Software Center, then run `./qnx_build_tests.sh`. The rest follows from Phase 5.
