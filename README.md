# QPulse

QPulse is a QNX Neutrino RTOS SDP 8.0 sensor pipeline. The resource manager exposes simulated IMU frames through `/dev/sensor0`. The native IPC library can transport the same **48-byte `sensor_frame_t`** through a named synchronous channel or one producer and one consumer sharing a ring.

- **Engineer 1:** `/dev/sensor0`, device control, native IPC, `/dev/shmem` ring, and IPC benchmark.
- **Engineer 2:** Network rebinding and QNX compatibility (`net/`).
- **Engineer 3:** Priority-aware publish/subscribe middleware (`middleware/`).
- **Member 4:** SPDX scan, safety design manifest, and build/submission instructions.

## Build for QNX SDP 8.0

Load the SDK environment first (for example, `source ~/qnx800/qnxsdp-env.sh` on Linux). Build for each target into a separate directory:

```sh
make VARIANT=gcc_ntox86_64 BINDIR=bin/qemu
make VARIANT=gcc_ntoaarch64le BINDIR=bin/pi5
```

Each build produces `sensor_resmgr`, `test_client`, `safety_manifest`, and `ipc_benchmark`. The default `make` uses `qcc -Vgcc_ntox86_64` and writes to `bin/`. Raspberry Pi 5 uses `qcc -Vgcc_ntoaarch64le`; boot a matching QNX image before deploying that binary.

For CMake, use a fresh build directory for each architecture. Example for QEMU:

```sh
cmake -S . -B build-qemu -DCMAKE_SYSTEM_NAME=QNX \
  -DCMAKE_C_COMPILER=qcc -DCMAKE_CXX_COMPILER=q++ \
  -DCMAKE_C_COMPILER_TARGET=gcc_ntox86_64 \
  -DCMAKE_CXX_COMPILER_TARGET=gcc_ntox86_64
cmake --build build-qemu
```

For Raspberry Pi 5, use `build-pi5` and substitute `gcc_ntoaarch64le` for both compiler targets. CMake builds the reusable `qpulse_ipc` library and the `test_ipc_channel` and `test_shmem_ring` regression executables. A native POSIX build can use `cmake -S . -B build-host`, `cmake --build build-host`, and `ctest --test-dir build-host --output-on-failure`. The native-channel test skips off QNX.

## Run on QNX

Copy the matching executables to QEMU or the Raspberry Pi. Start the resource manager with the abilities required to create `/dev/sensor0`, then use a second shell for the client and benchmark:

```sh
# Shell 1
./sensor_resmgr 50

# Shell 2
./test_client 50
./ipc_benchmark
```

The client sets the rate, reads 20 frames, checks that sequence IDs increase, and verifies the reported rate. `make test` builds its executable prerequisite and runs it; use it on QNX with `/dev/sensor0` already running. For cross-built binaries, deploy them and run on the target, or supply a compatible `RUNNER` to Make.

Named IPC channels require the relevant QNX permissions (including `PROCMGR_AID_PUBLIC_CHANNEL`); the Unix socket path requires a target image with `AF_UNIX` support. The benchmark compares cross-process echo round trips over `socketpair(AF_UNIX)`, `MsgSend`/`MsgReply`, and two zero-copy shared rings with `MsgSendPulse` wakeups. Each transport uses the same 48-byte payload, 1,000 warmups, and 10,000 measured iterations. Output shows min, p50, p95, p99 and max in microseconds. On QNX it uses `ClockCycles()` and `qtime.cycles_per_sec`. POSIX-host runs skip native messaging and measure shared memory with polling instead. VM measurements are not hard real-time bounds.

## Safety manifest

On a POSIX build host, build and run the report without QNX:

```sh
make CC=gcc BINDIR=hostbuild manifest
./hostbuild/safety_manifest --emit-safety-manifest . /tmp/qpulse-safety.json
```

`make manifest` uses the configured compiler and runs the resulting program; a cross-built QNX executable needs a QNX target or a compatible `RUNNER`. The default output is `safety_manifest.json`. The scan looks for `SPDX-License-Identifier:` in the first ten lines of supported C, C++, and Rust sources, skips build directories and symlink entries, and lists missing tags. Missing headers are reported in the JSON; filesystem errors cause a nonzero exit. A host report marks QNX devctl verification as not checked.

The isolation architecture, priorities, and timing budgets in the report are **design targets**, not observed WCET, evidence of DMA isolation, or ISO 26262 certification.

## Continuous integration

GitHub Actions builds and tests every push and pull request on a native host. When a self-hosted QNX runner is configured, it also builds with qcc and runs the test suite in a QNX 8.0 VM under QEMU. Tags matching `v*` publish a release with the QNX binaries, and each QNX run on `main` updates the [QNX test report](https://qpulse-qnx-tests.vercel.app). See [CI setup](docs/ci.md).

See [Engineer 1 IPC notes](docs/member1-ipc.md), [QNX target setup](QNX_TARGET_INSTALL_AND_TEST.md), and the [MIT license](LICENSE).
