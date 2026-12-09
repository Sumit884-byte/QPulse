#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# setup.sh - QNX SDP 8.0 toolchain + QEMU test runs on hosts QNX doesn't
# support natively (e.g. Apple Silicon Macs). QNX tools run in an x86_64
# Docker container; the QNX VM boots in QEMU on the host.
#
#   tools/qnx-mac/setup.sh check                 what's installed / missing
#   tools/qnx-mac/setup.sh image                 build the container image
#   tools/qnx-mac/setup.sh install <installer>   one-time QNX SDP 8.0 install (asks for myQNX login)
#   tools/qnx-mac/setup.sh test                  qcc build -> QNX image -> boot in QEMU -> results
#
# Prerequisites: Docker Desktop running, `brew install qemu`, a free myQNX
# account with the non-commercial license (qnx.com/getqnx), and the QNX
# Software Center Linux installer (qnx-setup-*-linux.run) downloaded from myQNX.
#
# Environment for `test`:
#   QPULSE_SCALE=small|full   run length inside the VM (default small: emulation is slow)
#   QPULSE_BOOT_TIMEOUT=1800  seconds to wait for the tests to finish in the VM
#
# Exit codes for `test`: 0 required tests passed, 1 a test failed, 2 setup problem.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
IMAGE=qpulse-qnx-host
VOLUME=qnx-home
WORK="$ROOT/build/qnx-mac"
VM="$WORK/vm"
RESULTS="$WORK/results"

die() { echo "ERROR: $*" >&2; exit 2; }
log() { echo "==> $*"; }

need_docker() {
  docker info >/dev/null 2>&1 || die "Docker isn't running. Start Docker Desktop (open -a Docker) and retry."
}
sdp_installed() {
  docker run --rm -v "$VOLUME":/root "$IMAGE" test -f /root/qnx800/qnxsdp-env.sh >/dev/null 2>&1
}

cmd_check() {
  local ok=1
  if docker info >/dev/null 2>&1; then echo "  [ok] Docker running"; else echo "  [--] Docker not running (open -a Docker)"; ok=0; fi
  if command -v qemu-system-x86_64 >/dev/null; then echo "  [ok] $(qemu-system-x86_64 --version | head -n 1)"; else echo "  [--] QEMU missing (brew install qemu)"; ok=0; fi
  if [[ $ok -eq 1 ]] && docker image inspect "$IMAGE" >/dev/null 2>&1; then echo "  [ok] container image $IMAGE"; else echo "  [--] container image missing ($0 image)"; ok=0; fi
  if [[ $ok -eq 1 ]] && sdp_installed; then echo "  [ok] QNX SDP 8.0 installed in volume $VOLUME"; else echo "  [--] QNX SDP 8.0 not installed ($0 install <qnx-setup-*-linux.run>)"; ok=0; fi
  [[ $ok -eq 1 ]] && echo "ready" || return 1
}

cmd_image() {
  need_docker
  log "Building $IMAGE (x86_64 Ubuntu 24.04)"
  docker build -t "$IMAGE" "$ROOT/tools/qnx-mac"
}

cmd_install() {
  need_docker
  local installer="${1:-}"
  [[ -f "$installer" ]] || die "usage: $0 install <path to qnx-setup-*-linux.run downloaded from myQNX>"
  docker image inspect "$IMAGE" >/dev/null 2>&1 || cmd_image
  local dir file
  dir="$(cd "$(dirname "$installer")" && pwd)"
  file="$(basename "$installer")"

  # Credentials: QNX_USER / QNX_PASS / QNX_KEY from the repo's git-ignored .env
  # (parsed as plain KEY=VALUE text, never executed or printed); anything
  # missing is asked for interactively with hidden input.
  QNX_USER="" QNX_PASS="" QNX_KEY=""
  if [[ -f "$ROOT/.env" ]]; then
    local k v
    while IFS='=' read -r k v; do
      k="${k#export }"; k="${k//[[:space:]]/}"
      v="${v#"${v%%[![:space:]]*}"}"; v="${v%"${v##*[![:space:]]}"}" # trim
      v="${v#\"}"; v="${v%\"}"; v="${v#\'}"; v="${v%\'}"              # unquote
      case "$k" in QNX_USER) QNX_USER="$v" ;; QNX_PASS) QNX_PASS="$v" ;; QNX_KEY) QNX_KEY="$v" ;; esac
    done < "$ROOT/.env"
    echo "Read from .env: QNX_USER $([[ -n $QNX_USER ]] && echo set || echo missing)," \
         "QNX_PASS $([[ -n $QNX_PASS ]] && echo set || echo missing)," \
         "QNX_KEY $([[ -n $QNX_KEY ]] && echo set || echo missing)"
  fi
  [[ -n "$QNX_USER" ]] || read -r -p "myQNX user (email): " QNX_USER
  [[ -n "$QNX_PASS" ]] || { read -r -s -p "myQNX password: " QNX_PASS; echo; }
  [[ -n "$QNX_USER" && -n "$QNX_PASS" ]] || die "myQNX user and password are required"
  [[ -n "$QNX_KEY" ]] || echo "No QNX_KEY: will activate the license deployed to your myQNX account."
  export QNX_USER QNX_PASS QNX_KEY
  # --rm so the credentials passed as env vars don't linger in a stopped container.
  docker run --rm -v "$VOLUME":/root -v "$ROOT":/work:ro -v "$dir":/inst:ro \
    -e QSC_RUN="/inst/$file" -e QNX_USER -e QNX_PASS -e QNX_KEY \
    "$IMAGE" bash /work/tools/qnx-mac/install-sdp.sh 2>&1 |
    awk 'BEGIN { p = ENVIRON["QNX_PASS"] }
         { line = $0
           if (p != "") while ((i = index(line, p)) > 0)   # literal match, no regex
             line = substr(line, 1, i - 1) "<password>" substr(line, i + length(p))
           print line; fflush() }'
  local rc=${PIPESTATUS[0]}
  unset QNX_USER QNX_PASS QNX_KEY
  return "$rc"
}

cmd_test() {
  need_docker
  command -v qemu-system-x86_64 >/dev/null || die "QEMU missing: brew install qemu"
  sdp_installed || die "QNX SDP 8.0 isn't installed yet: $0 install <qnx-setup-*-linux.run>"
  mkdir -p "$VM" "$RESULTS"
  rm -f "$RESULTS"/*.log "$RESULTS"/*.csv "$RESULTS"/summary.txt

  log "Building tests with qcc and the QNX image with mkqnximage (in the container)"
  if ! docker run --rm -v "$VOLUME":/root -v "$ROOT":/work:ro -v "$VM":/vm -e QPULSE_SCALE="${QPULSE_SCALE:-small}" \
      "$IMAGE" bash /work/tools/qnx-mac/build-image.sh 2>&1 | tee "$RESULTS/build.log"; then
    die "build failed; see $RESULTS/build.log"
  fi

  local console="$RESULTS/console.log" timeout="${QPULSE_BOOT_TIMEOUT:-1800}"
  log "Booting QNX 8.0 in QEMU (2 vCPUs, emulated x86_64; console: $console)"
  : > "$console"
  qemu-system-x86_64 -smp 2 -cpu max -m 1G -no-reboot -display none -monitor none \
    -drive file="$VM/output/disk-qemu.vmdk",if=ide,id=drv0 -kernel "$VM/output/ifs.bin" \
    -serial file:"$console" \
    -object rng-random,filename=/dev/urandom,id=rng0 -device virtio-rng-pci,rng=rng0 </dev/null &
  QEMU_PID=$! # global: the EXIT trap runs after this function's locals are gone
  trap 'kill "${QEMU_PID:-}" 2>/dev/null || true' EXIT

  local waited=0
  until grep -q "qpulse: done" "$console" 2>/dev/null; do
    kill -0 "$QEMU_PID" 2>/dev/null || die "QEMU exited early; see $console"
    (( waited >= timeout )) && die "tests didn't finish within ${timeout}s; see $console"
    sleep 5; waited=$((waited + 5))
    (( waited % 60 == 0 )) && echo "  ... ${waited}s, last line: $(tail -n 1 "$console" | tr -d '\r' | cut -c1-80)"
  done
  kill "$QEMU_PID" 2>/dev/null || true
  log "Tests finished after ~${waited}s"

  # Split the console into one log per test and collect exit codes.
  tr -d '\r' < "$console" | awk -v dir="$RESULTS" '
    /^QPULSE_BEGIN / { name=$2; file=dir "/" name ".log"; printf "" > file; next }
    /^QPULSE_END /   { split($3, a, "="); print name, a[2] > (dir "/rc.txt"); close(file); name=""; next }
    name { print >> file }'

  local failed=0 summary=()
  rc_of() { awk -v n="$1" '$1==n {print $2}' "$RESULTS/rc.txt" 2>/dev/null; }
  required() {
    local n="$1" rc; rc="$(rc_of "$n")"
    if [[ "$rc" == "0" ]]; then summary+=("PASS  $n")
    elif [[ "$rc" == "77" ]]; then summary+=("SKIP  $n")
    else summary+=("FAIL  $n (exit ${rc:-missing})"); failed=1; fi
  }
  required test_pubsub
  local rc; rc="$(rc_of test_priority_fixed)"
  if [[ "$rc" == "0" ]] && grep -q "priority check: PASS" "$RESULTS/test_priority_fixed.log"; then summary+=("PASS  test_priority fixed")
  elif [[ "$rc" == "77" ]] || grep -q SKIPPED "$RESULTS/test_priority_fixed.log" 2>/dev/null; then summary+=("SKIP  test_priority fixed")
  else summary+=("FAIL  test_priority fixed (exit ${rc:-missing})"); failed=1; fi
  rc="$(rc_of test_priority_inherit)"
  case "$rc" in
    1)  summary+=("INFO  test_priority inherit: inversion reproduced (expected without the fix)") ;;
    0)  summary+=("INFO  test_priority inherit: NOT reproduced on this kernel - record this finding") ;;
    77) summary+=("SKIP  test_priority inherit") ;;
    *)  summary+=("FAIL  test_priority inherit (exit ${rc:-missing})"); failed=1 ;;
  esac
  required test_shmem_ring
  required test_ipc_channel
  required ipc_benchmark
  required sensor_resmgr
  required supervisor      # every sensor fault -> SAFE_STATE within its deadline
  required resmgr_crash    # kill -9 of sensor_resmgr mid-read; client reconnects
  required pulse_survival  # subscriber still gets the next pulse after a sender's kill -9
  required name_persist    # stale coid after a server restart, then reconnect
  required bench_pulse_burst
  required bench_prio_inherit
  required net_rebind      # interface down/up -> multicast group rejoined without restart
  local lat
  for n in pubsub_latency_nohog pubsub_latency_samehog; do
    rc="$(rc_of "$n")"
    lat="$(grep -m1 '^latency us' "$RESULTS/$n.log" 2>/dev/null || true)"
    if [[ "$rc" == "0" ]]; then summary+=("INFO  $n: ${lat:-no latency line} (VM timing)")
    else summary+=("FAIL  $n (exit ${rc:-missing})"); failed=1; fi
  done

  # Kernel trace (if tracelogger ran in the image): hex dump -> .kev file.
  if command -v xxd >/dev/null && grep -q '^QPULSE_KEV_BEGIN' <(tr -d '\r' < "$console"); then
    tr -d '\r' < "$console" | awk '/^QPULSE_KEV_BEGIN/{on=1; next} /^QPULSE_KEV_END/{on=0} on' |
      tr -d ' \n' | xxd -r -p > "$RESULTS/qpulse.kev"
    summary+=("INFO  kernel trace: $RESULTS/qpulse.kev ($(wc -c < "$RESULTS/qpulse.kev" | tr -d ' ') bytes; open in System Profiler)")
  else
    summary+=("INFO  kernel trace: none (tracelogger not in this image)")
  fi

  echo
  log "Summary (QNX 8.0 x86_64 under QEMU)"
  printf '  %s\n' "${summary[@]}" | tee "$RESULTS/summary.txt"
  echo "  Logs: $RESULTS/"
  echo "  Note: timings from an emulated VM are not real-time evidence; pass/fail and priority results are."
  return $failed
}

case "${1:-}" in
  check)   cmd_check ;;
  image)   cmd_image ;;
  install) shift; cmd_install "$@" ;;
  test)    cmd_test ;;
  *) sed -n '3,22p' "$0"; exit 2 ;;
esac
