# Member 1: native QNX IPC layer (Feature A)

This replaces Unix domain sockets with QNX microkernel message passing, adds a zero-copy shared-memory channel woken by pulses, and adds a benchmark that compares their tail latency.

| Deliverable | File | State |
|---|---|---|
| Request/reply channel over `MsgSend`/`MsgReceive`/`MsgReply` | [ipc_channel.h](../ipc/include/qpulse/ipc_channel.h), [ipc_channel.c](../ipc/src/ipc_channel.c) | **Passes on QNX 8.0** (all 7 channel tests). |
| Zero-copy `/dev/shmem` ring + pulse wakeups | [shmem_ring.h](../ipc/include/qpulse/shmem_ring.h), [shmem_ring.c](../ipc/src/shmem_ring.c) | **Passes on QNX 8.0**, pulse wakeups included. |
| Tail-latency benchmark: UDS vs QNX IPC vs shm | [ipc_latency_bench.c](../ipc/bench/ipc_latency_bench.c) | **Runs on QNX 8.0.** Results below. |
| Tests | [test_ipc_channel.c](../ipc/tests/test_ipc_channel.c), [test_shmem_ring.c](../ipc/tests/test_shmem_ring.c) | **All pass on QNX 8.0.** |

## The channel: `ipc_channel`

```c
/* server */
qp_ipc_server_t *srv = qp_ipc_server_create(IPC_SERVICE_NAME, &err);   /* name_attach() */
qp_ipc_event_t ev;
while (qp_ipc_server_receive(srv, buf, sizeof buf, &ev) == 0) {
    if (ev.kind == QP_IPC_EV_MESSAGE) qp_ipc_reply(ev.rcvid, 0, reply, reply_len);
    else /* QP_IPC_EV_PULSE */        handle_pulse(ev.pulse_code, ev.pulse_value);
}

/* client */
int coid = qp_ipc_connect(IPC_SERVICE_NAME);                            /* name_open() */
long status = qp_ipc_call(coid, &req, sizeof req, &rsp, sizeof rsp);   /* MsgSend(); <0 = -errno */
```

The receive loop handles the details every `name_attach()` server needs:
- **Connect messages:** it answers the connect message from `name_open()`.
- **Other system messages:** message types 0–511 (`_IO_MAX`) are reserved for the system, so it rejects them with `ENOSYS`.
- **Disconnects:** it releases a client's connection when the client disconnects.
- **Oversize requests:** it rejects a request bigger than the server's buffer with `EMSGSIZE` instead of silently truncating it.
- **Errors:** a server error reaches the client as `-errno` from `qp_ipc_call()`.

Application message types start at `QP_IPC_TYPE_BASE` (0x2000).

## The shared-memory ring: `shmem_ring`

**Writer:**
```c
qp_shmring_config_t cfg = { SHM_RING_NAME, sizeof(sensor_frame_t), 64, /*unlink_stale=*/1 };
qp_shmring_t *w = qp_shmring_create(&cfg, &err);
qp_shmring_writer_connect(w, "qpulse_ring_sensor", /*pulse priority*/ -1);
sensor_frame_t *f = qp_shmring_reserve(w);           /* pointer into shared memory; NULL = full */
if (f) { fill(f); qp_shmring_commit(w, sizeof *f); } /* pulses the reader only if it may be asleep */
```

**Reader** (a different process):
```c
qp_shmring_t *r = qp_shmring_open(SHM_RING_NAME, &err);     /* checks the header before trusting it */
qp_shmring_reader_listen(r, "qpulse_ring_sensor");
while (qp_shmring_wait(r) >= 0) {
    const sensor_frame_t *f; uint32_t len;
    while ((f = qp_shmring_peek(r, &len, NULL))) { use(f); qp_shmring_release(r); }
}
```

**Design rules:**
- **One writer and one reader** per ring.
- **Zero copies on the data path:** both sides work on the same shared bytes.
- **A full ring never blocks the writer:** `reserve()` returns `NULL` and the drop is counted (`qp_shmring_dropped`).
- **Fewer pulses:** a pulse is sent only when the reader may be asleep (empty to non-empty), not once per message.
- **The reader checks the header before trusting it:** magic, version, power-of-2 slot count, size arithmetic, `tail - head <= slots`, and `len <= slot_size`. A corrupted or hostile header returns `EPROTO`; it can't be used to read past the mapping.
- **Stale objects:** the creator can unlink a stale object left by a crashed run (`unlink_stale`).
- **Off QNX:** `qp_shmring_wait()` polls instead of sleeping on a pulse, so host numbers for `shm` measure polling.

## The benchmark: `ipc_latency_bench`

For each transport and message size, a client process sends N bytes to a server process and waits for N bytes back. Every round trip is timed separately, so p99, p99.9 and max are real tail values. On QNX the timer is `ClockCycles()`. The results print to stdout and are appended to a CSV log.

```sh
ipc_latency_bench --transport all --sizes 64,1024,4096 --iters 100000 --prio 20 --csv ipc_latency_results.csv
```

**Results on QNX 8.0.0** (x86_64, 2 vCPUs, QEMU VM; 5,000 round trips per row; microseconds):

| Transport | Bytes | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|
| UDS (`socketpair`) | 64 | 151.5 | 206.3 | 296.9 | 756.3 |
| **QNX `MsgSend`** | 64 | **24.9** | **60.8** | **101.6** | **165.4** |
| shm + pulse | 64 | 37.9 | 72.7 | 130.5 | 213.2 |
| UDS (`socketpair`) | 4096 | 192.3 | 241.1 | 277.0 | 302.9 |
| **QNX `MsgSend`** | 4096 | **43.8** | **91.7** | **193.3** | **225.2** |
| shm + pulse | 4096 | 6.0 | 46.8 | 82.7 | 113.6 |

On the same QNX system, native message passing was about **6× faster than Unix domain sockets at the median** for 64-byte requests, and about **3.4× better at p99**. This was an emulated VM, so trust the **ratios**, not the absolute microseconds. Use real hardware before quoting absolute numbers.

## Running on QNX

Everything is built with the QNX toolchain (`qcc`) and run on QNX:

```sh
source ~/qnx800/qnxsdp-env.sh   # QNX SDP 8.0
scripts/qemu_test.sh            # qcc build -> QNX 8.0 VM (mkqnximage) -> run tests + benchmark
```

On a host QNX doesn't support (e.g. an Apple Silicon Mac), use `tools/qnx-mac/setup.sh`. It runs `qcc` and `mkqnximage` in an x86_64 Docker container and boots the QNX VM in QEMU on the host: `setup.sh check`, `image`, `install <qnx-setup-*-linux.run>`, then `test`.

`scripts/qemu_test.sh` runs `test_shmem_ring`, `test_ipc_channel` and the benchmark on the QNX VM, then copies `ipc_latency_results.csv` back into `build/qemu-x86_64/results/`. To build by hand for a board instead:

```sh
qcc -Vgcc_ntoaarch64le -std=c11 -O2 -Iinclude -Iipc/include \
    ipc/src/ipc_channel.c ipc/src/shmem_ring.c ipc/bench/ipc_latency_bench.c -o ipc_latency_bench -lsocket
```

## Contract change

`include/ipc_contract.h` asserted `sizeof(sensor_frame_t) == 72`, but the struct is **48 bytes**: 8 + 8 + 12 + 12 + 4 + 4, with no padding. That made every file that includes the header fail to compile. The assert now says 48. **The team needs to sign off on this**, as the contract rules require.

## Not yet verified

- **Absolute timings:** they need real hardware. The QNX results above come from an emulated VM.

### Settled by the QNX 8.0 run

- **Connect messages:** replying `EOK` to the `_IO_CONNECT` message from `name_open()` works. Connecting, reconnecting and the missing-server case all pass.
- **Header:** `<sys/iomsg.h>` / `<sys/iofunc.h>` provide `_IO_CONNECT` and `_IO_MAX`; the code compiles and links with QNX `qcc`.
- **Pulse coalescing:** 20,000 messages across processes needed only 2 wakeup pulses.
- **`socketpair()` needs `-lsocket`** on QNX. The build scripts and CMake now add it.

### Still to note

- **Permissions:** a public `name_attach()` channel needs `PROCMGR_AID_PUBLIC_CHANNEL`. Run the tests as root, as `qemu_test.sh` does.
