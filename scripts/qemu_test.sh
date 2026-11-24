#!/usr/bin/env bash
#
# qemu_test.sh - End-to-end test of the QPulse middleware on a QNX SDP 8.0
# virtual machine under QEMU. Builds the tests with qcc, boots a QNX image made
# with mkqnximage, copies the tests in over ssh, runs them, collects logs, and
# shuts the VM down.
#
# Host requirements (mkqnximage supports Linux and Windows hosts):
#   - QNX SDP 8.0 installed and its environment sourced:  source ~/qnx800/qnxsdp-env.sh
#   - qemu-system-x86_64 (or qemu-system-aarch64), ssh, scp, ssh-keygen, timeout
#
# Usage:
#   scripts/qemu_test.sh
#
# Environment knobs:
#   QPULSE_QEMU_ARCH=x86_64|aarch64le  target architecture (default x86_64)
#   QPULSE_REBUILD=1                   force mkqnximage --build even if an image exists
#   QPULSE_KEEP_VM=1                   leave the VM running afterwards (for ssh debugging)
#   QPULSE_BOOT_TIMEOUT=300            seconds to wait for the VM to report an IP
#   QPULSE_SSH_IDENT=<path>            value passed to mkqnximage --ssh-ident
#                                      (default: a key generated for this script, .pub file;
#                                      check `mkqnximage --help=ssh-ident` on your SDP)
#
# Exit codes: 0 all required tests passed, 1 a required test failed, 2 setup problem.
#
# What the results mean in QEMU:
#   * Priority checks (sched_curpriority) are kernel bookkeeping, so they are
#     meaningful in a VM.
#   * Latency numbers are NOT: vCPUs are host threads and get preempted by the
#     host. Use real hardware for timing claims.
#   * test_priority needs >= 2 vCPUs; it reports SKIPPED otherwise. If it skips,
#     find the CPU-count option with `mkqnximage --help=brief`.
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH="${QPULSE_QEMU_ARCH:-x86_64}"
BOOT_TIMEOUT="${QPULSE_BOOT_TIMEOUT:-300}"
WORK="$ROOT/build/qemu-$ARCH"
BIN="$WORK/bin"
IMAGE_DIR="$WORK/image"
RESULTS="$WORK/results"
KEY="$WORK/id_qpulse"
REMOTE_DIR="/data/qpulse" # /data is always read-write on mkqnximage images

case "$ARCH" in
  x86_64)    VARIANT="gcc_ntox86_64";    QEMU_BIN="qemu-system-x86_64" ;;
  aarch64le) VARIANT="gcc_ntoaarch64le"; QEMU_BIN="qemu-system-aarch64" ;;
  *) echo "ERROR: QPULSE_QEMU_ARCH must be x86_64 or aarch64le (got '$ARCH')" >&2; exit 2 ;;
esac

log()  { echo "==> $*"; }
die()  { echo "ERROR: $*" >&2; exit 2; }

# ---------------------------------------------------------------------------
# 1. Preflight
# ---------------------------------------------------------------------------
log "Preflight"
if [[ "$(uname -s)" == "Darwin" ]]; then
  die "mkqnximage supports Linux and Windows hosts only. Run this on Linux or WSL2."
fi
[[ -n "${QNX_HOST:-}" && -n "${QNX_TARGET:-}" ]] ||
  die "QNX environment not set. Run: source ~/qnx800/qnxsdp-env.sh"
for tool in qcc q++ mkqnximage "$QEMU_BIN" ssh scp ssh-keygen timeout; do
  command -v "$tool" >/dev/null 2>&1 || die "'$tool' not found on PATH"
done
mkdir -p "$BIN" "$IMAGE_DIR" "$RESULTS"
rm -f "$RESULTS"/*.log

# ---------------------------------------------------------------------------
# 2. Build the tests for the QNX target
# ---------------------------------------------------------------------------
log "Building tests with qcc (-V$VARIANT)"
CXXFLAGS=(-V"$VARIANT" -std=c++17 -O2 -Wall -Wextra
          -I"$ROOT/include" -I"$ROOT/middleware/include")
MW_SRC=("$ROOT/middleware/src/rt.cpp" "$ROOT/middleware/src/pubsub.cpp"
        "$ROOT/middleware/src/wakeup_qnx.cpp" "$ROOT/middleware/src/wakeup_posix.cpp")
for t in test_pubsub test_priority; do
  q++ "${CXXFLAGS[@]}" "${MW_SRC[@]}" "$ROOT/middleware/tests/$t.cpp" -o "$BIN/$t" ||
    die "build of $t failed"
  echo "  built $BIN/$t"
done

# Member 1 (native IPC): plain C11
CFLAGS=(-V"$VARIANT" -std=c11 -O2 -Wall -Wextra -I"$ROOT/include" -I"$ROOT/ipc/include")
IPC_SRC=("$ROOT/ipc/src/ipc_channel.c" "$ROOT/ipc/src/shmem_ring.c")
for t in tests/test_shmem_ring tests/test_ipc_channel bench/ipc_latency_bench; do
  qcc "${CFLAGS[@]}" "${IPC_SRC[@]}" "$ROOT/ipc/$t.c" -o "$BIN/${t#*/}" -lsocket ||
    die "build of ${t#*/} failed"
  echo "  built $BIN/${t#*/}"
done

# ---------------------------------------------------------------------------
# 3. Build and boot the QNX image (headless)
# ---------------------------------------------------------------------------
[[ -f "$KEY" ]] || ssh-keygen -q -t ed25519 -N "" -C "qpulse-qemu-test" -f "$KEY"
SSH_IDENT="${QPULSE_SSH_IDENT:-$KEY.pub}"

cleanup() {
  local rc=$?
  if [[ -f "$IMAGE_DIR/output/qemu.out" ]]; then
    cp "$IMAGE_DIR/output/qemu.out" "$RESULTS/qemu_console.log" 2>/dev/null || true
  fi
  if [[ "${QPULSE_KEEP_VM:-0}" == "1" ]]; then
    log "Leaving VM running (QPULSE_KEEP_VM=1). Stop it with: (cd $IMAGE_DIR && mkqnximage --stop)"
  else
    log "Stopping VM"
    (cd "$IMAGE_DIR" && mkqnximage --stop >/dev/null 2>&1) || true
  fi
  exit "$rc"
}
trap cleanup EXIT

cd "$IMAGE_DIR"
if [[ ! -d output || "${QPULSE_REBUILD:-0}" == "1" ]]; then
  log "Building QNX $ARCH image with mkqnximage (first run takes a while)"
  mkqnximage --type=qemu --arch="$ARCH" --ssh-ident="$SSH_IDENT" --build \
    > "$RESULTS/mkqnximage_build.log" 2>&1 ||
    die "mkqnximage --build failed; see $RESULTS/mkqnximage_build.log"
fi

log "Booting VM headless (console log: $IMAGE_DIR/output/qemu.out)"
mkqnximage --run=-h > "$RESULTS/mkqnximage_run.log" 2>&1 ||
  die "mkqnximage --run=-h failed; see $RESULTS/mkqnximage_run.log"

log "Waiting up to ${BOOT_TIMEOUT}s for the VM's IP address"
IP="$(timeout "$BOOT_TIMEOUT" mkqnximage --getip 2>/dev/null | tail -n 1 | tr -d '[:space:]')" || true
[[ "$IP" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]] ||
  die "VM did not report an IP (got '$IP'). Check $IMAGE_DIR/output/qemu.out"
echo "  VM IP: $IP"

# ---------------------------------------------------------------------------
# 4. Connect over ssh (key first, then root/root password if sshpass exists)
# ---------------------------------------------------------------------------
SSH_OPTS=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null
          -o ConnectTimeout=5 -o LogLevel=ERROR)
SSH=(ssh "${SSH_OPTS[@]}" -o BatchMode=yes -i "$KEY")
SCP=(scp "${SSH_OPTS[@]}" -o BatchMode=yes -i "$KEY")

ssh_ready=0
for _ in $(seq 1 30); do
  if "${SSH[@]}" "root@$IP" true 2>/dev/null; then ssh_ready=1; break; fi
  sleep 2
done
if [[ $ssh_ready -eq 0 ]] && command -v sshpass >/dev/null 2>&1; then
  log "Key login failed; trying the image's default root password"
  SSH=(sshpass -p root ssh "${SSH_OPTS[@]}")
  SCP=(sshpass -p root scp "${SSH_OPTS[@]}")
  "${SSH[@]}" "root@$IP" true 2>/dev/null && ssh_ready=1
fi
[[ $ssh_ready -eq 1 ]] ||
  die "cannot ssh to root@$IP. Check 'mkqnximage --help=ssh-ident', or install sshpass."

log "Copying tests to $IP:$REMOTE_DIR"
"${SSH[@]}" "root@$IP" "mkdir -p $REMOTE_DIR"
"${SCP[@]}" "$BIN/test_pubsub" "$BIN/test_priority" \
  "$BIN/test_shmem_ring" "$BIN/test_ipc_channel" "$BIN/ipc_latency_bench" "root@$IP:$REMOTE_DIR/"
"${SSH[@]}" "root@$IP" "uname -a; pidin info 2>/dev/null | head -n 12" > "$RESULTS/target_info.log" 2>&1 || true

# ---------------------------------------------------------------------------
# 5. Run the tests
# ---------------------------------------------------------------------------
declare -a SUMMARY=()
FAILED=0

# run_remote <log-name> <command...>  -> sets RC, output saved in $RESULTS/<log-name>.log
run_remote() {
  local name="$1"; shift
  set +e
  "${SSH[@]}" "root@$IP" "cd $REMOTE_DIR && $*" > "$RESULTS/$name.log" 2>&1
  RC=$?
  set -e
  sed 's/^/    /' "$RESULTS/$name.log"
}

log "Test 1/6: test_pubsub (functional: order, loss, fan-out, overflow, shutdown)"
run_remote test_pubsub ./test_pubsub
if [[ $RC -eq 0 ]]; then SUMMARY+=("PASS  test_pubsub")
else SUMMARY+=("FAIL  test_pubsub (exit $RC)"); FAILED=1; fi

log "Test 2/6: test_priority (QPulse design: subscriber priority must never drop)"
run_remote test_priority_fixed ./test_priority
if [[ $RC -eq 77 ]] || grep -q "SKIPPED" "$RESULTS/test_priority_fixed.log"; then
  SUMMARY+=("SKIP  test_priority fixed $(sed -n 's/.*SKIPPED //p' "$RESULTS/test_priority_fixed.log" | head -n 1)")
elif [[ $RC -eq 0 ]] && grep -q "priority check: PASS" "$RESULTS/test_priority_fixed.log"; then
  SUMMARY+=("PASS  test_priority fixed")
else
  SUMMARY+=("FAIL  test_priority fixed (exit $RC)"); FAILED=1
fi

log "Test 3/6: test_priority inherit (protections OFF on purpose; informational)"
run_remote test_priority_inherit ./test_priority inherit
if [[ $RC -eq 77 ]] || grep -q "SKIPPED" "$RESULTS/test_priority_inherit.log"; then
  SUMMARY+=("SKIP  test_priority inherit")
elif [[ $RC -eq 1 ]]; then
  SUMMARY+=("INFO  test_priority inherit: inversion reproduced (expected without the fix)")
elif [[ $RC -eq 0 ]]; then
  SUMMARY+=("INFO  test_priority inherit: NOT reproduced - pulses did not lower the receiver's priority on this kernel. Record this finding.")
else
  SUMMARY+=("FAIL  test_priority inherit crashed (exit $RC)"); FAILED=1
fi

# required_test <label> <log-name> <command...>: PASS on 0, SKIP on 77, else FAIL
required_test() {
  local label="$1" name="$2"; shift 2
  run_remote "$name" "$@"
  if [[ $RC -eq 0 ]]; then SUMMARY+=("PASS  $label")
  elif [[ $RC -eq 77 ]]; then SUMMARY+=("SKIP  $label")
  else SUMMARY+=("FAIL  $label (exit $RC)"); FAILED=1; fi
}

log "Test 4/6: test_shmem_ring (Member 1: zero-copy /dev/shmem ring + pulse wakeups)"
required_test "test_shmem_ring" test_shmem_ring ./test_shmem_ring

log "Test 5/6: test_ipc_channel (Member 1: MsgSend/MsgReceive/MsgReply channel)"
required_test "test_ipc_channel" test_ipc_channel ./test_ipc_channel

log "Test 6/6: ipc_latency_bench (Member 1: UDS vs native QNX IPC vs shm, tail latency)"
run_remote ipc_latency_bench ./ipc_latency_bench --iters 20000 --warmup 1000 \
  --csv "$REMOTE_DIR/ipc_latency_results.csv"
if [[ $RC -eq 0 ]]; then
  "${SCP[@]}" "root@$IP:$REMOTE_DIR/ipc_latency_results.csv" "$RESULTS/" 2>/dev/null || true
  SUMMARY+=("INFO  ipc_latency_bench: results in $RESULTS/ipc_latency_results.csv (VM timings, not real-time evidence)")
else
  SUMMARY+=("FAIL  ipc_latency_bench (exit $RC)"); FAILED=1
fi

# ---------------------------------------------------------------------------
# 6. Summary
# ---------------------------------------------------------------------------
echo
log "Summary ($ARCH, VM $IP)"
printf '  %s\n' "${SUMMARY[@]}" | tee "$RESULTS/summary.txt"
echo "  Logs: $RESULTS/"
echo "  Note: latency numbers from a VM are not real-time evidence; priority results are."
exit $FAILED
