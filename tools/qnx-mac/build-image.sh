#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# build-image.sh - runs INSIDE the x86_64 container (repo at /work, output at /vm).
# Builds every QPulse test with qcc for x86_64 QNX 8.0, then makes a QEMU image
# with mkqnximage that runs the tests at boot and prints the results to the
# serial console between QPULSE_BEGIN / QPULSE_END markers.
#
set -euo pipefail
# shellcheck disable=SC1091
source "$HOME/qnx800/qnxsdp-env.sh"

ROOT=/work
VM=/vm
SCALE="${QPULSE_SCALE:-small}" # small: shorter runs for emulated QEMU
mkdir -p "$VM/bin" "$VM/local/snippets"
rm -f "$VM"/bin/qp_* # never ship a binary from an earlier build

echo "build: qcc $(qcc -V 2>&1 | head -n 1)"

CXX=(q++ -Vgcc_ntox86_64 -std=c++17 -O2 -Wall -Wextra -D_QNX_SOURCE
     -I"$ROOT/include" -I"$ROOT/middleware/include")
MW=("$ROOT/middleware/src/rt.cpp" "$ROOT/middleware/src/pubsub.cpp"
    "$ROOT/middleware/src/wakeup_qnx.cpp" "$ROOT/middleware/src/wakeup_posix.cpp")
for t in tests/test_pubsub tests/test_priority src/pubsub_latency_bench; do
  name="${t##*/}"
  "${CXX[@]}" "${MW[@]}" "$ROOT/middleware/$t.cpp" -o "$VM/bin/qp_$name"
  echo "build: qp_$name"
done

CC=(qcc -Vgcc_ntox86_64 -std=c11 -O2 -Wall -Wextra -D_QNX_SOURCE
    -I"$ROOT/include" -I"$ROOT/ipc/include")
IPC=("$ROOT/src/ipc_channel.c" "$ROOT/src/shmem_ring.c")
for t in ipc/tests/test_shmem_ring ipc/tests/test_ipc_channel src/ipc_benchmark; do
  name="${t##*/}"
  "${CC[@]}" "${IPC[@]}" "$ROOT/$t.c" -o "$VM/bin/qp_$name" -lsocket # sockets live in libsocket on QNX
  echo "build: qp_$name"
done

# Engineer 1: /dev/sensor0 resource manager (IMU model + fault injection) and its test client.
SENSOR=("$ROOT/src/imu_model.c" "$ROOT/src/sensor_fault.c")
"${CC[@]}" "$ROOT/src/sensor_resmgr.c" "${SENSOR[@]}" -o "$VM/bin/qp_sensor_resmgr" -lm
"${CC[@]}" "$ROOT/src/test_client.c" -o "$VM/bin/qp_test_client"
echo "build: qp_sensor_resmgr qp_test_client"

# Safety supervisor: daemon and its fault-injection VM test.
SUP=("$ROOT/src/supervisor_core.c" "$ROOT/src/sensor_link.c" "${SENSOR[@]}")
"${CC[@]}" "$ROOT/src/supervisor.c" "${SUP[@]}" -o "$VM/bin/qp_supervisor" -lm
"${CC[@]}" "$ROOT/tests/qnx/supervisor_test.c" "${SUP[@]}" -o "$VM/bin/qp_supervisor_test" -lm
echo "build: qp_supervisor qp_supervisor_test"

# Verification tests (PR #9 and the robustness suite).
for t in bench_pulse_burst bench_prio_inherit name_persist_test pulse_survival_test; do
  "${CC[@]}" "$ROOT/tests/qnx/$t.c" -o "$VM/bin/qp_$t"
  echo "build: qp_$t"
done
"${CC[@]}" -I"$ROOT/net/include" "$ROOT/net/src/net_rebinder.c" "$ROOT/tests/qnx/net_rebind_vm_test.c" \
  -o "$VM/bin/qp_net_rebind_vm_test" -lsocket
echo "build: qp_net_rebind_vm_test"

# Put the binaries into the image's /system/bin.
: > "$VM/local/snippets/system_files.custom"
for b in "$VM"/bin/qp_*; do
  echo "[perms=555] bin/$(basename "$b")=$b" >> "$VM/local/snippets/system_files.custom"
done

if [[ "$SCALE" == "small" ]]; then
  SHM_MSGS=20000
  SUP_TRIALS=3
  LAT_MSGS=2000
else
  SHM_MSGS=200000
  SUP_TRIALS=10
  LAT_MSGS=10000
fi

# Run every test at the end of boot; the host parses the console log.
# The first block carries the build-time settings; the rest is quoted so the
# target shell expands it, not this one.
cat > "$VM/local/snippets/post_start.custom" <<EOF
SHM_MSGS=$SHM_MSGS
SUP_TRIALS=$SUP_TRIALS
LAT_MSGS=$LAT_MSGS
EOF
cat >> "$VM/local/snippets/post_start.custom" <<'EOF'
echo "qpulse: tests starting"
pidin info | head -n 6
run_test() {
  name=$1; shift
  echo "QPULSE_BEGIN $name"
  "$@"
  echo "QPULSE_END $name rc=$?"
}
wait_dev() { # wait_dev present|absent
  n=0
  if [ "$1" = present ]; then
    while [ ! -e /dev/sensor0 ] && [ $n -lt 20 ]; do sleep 1; n=$((n + 1)); done # emulated boots can be slow
  else
    while [ -e /dev/sensor0 ] && [ $n -lt 20 ]; do sleep 1; n=$((n + 1)); done
  fi
}
# Resource manager killed with SIGKILL mid-read; the client must reconnect.
crash_test() {
  qp_sensor_resmgr 50 &
  r=$!
  wait_dev present
  qp_test_client 50 --frames 150 --reconnect-ms 15000 --expect-reconnect &
  c=$!
  sleep 2
  echo "crash_test: kill -9 sensor_resmgr (pid $r) while the client reads"
  kill -9 $r
  sleep 1
  qp_sensor_resmgr 50 &
  r=$!
  wait $c
  rc=$?
  kill $r
  wait_dev absent
  return $rc
}

run_test test_pubsub qp_test_pubsub
run_test test_priority_fixed qp_test_priority
run_test test_priority_inherit qp_test_priority inherit
run_test test_shmem_ring qp_test_shmem_ring $SHM_MSGS
run_test test_ipc_channel qp_test_ipc_channel
run_test ipc_benchmark qp_ipc_benchmark
run_test pubsub_latency_nohog qp_pubsub_latency_bench $LAT_MSGS 5 0
run_test pubsub_latency_samehog qp_pubsub_latency_bench $LAT_MSGS 5 50
run_test bench_pulse_burst qp_bench_pulse_burst
run_test bench_prio_inherit qp_bench_prio_inherit
run_test name_persist qp_name_persist_test selftest
run_test pulse_survival qp_pulse_survival_test 5

qp_sensor_resmgr 100 &
resmgr=$!
wait_dev present
run_test sensor_resmgr qp_test_client 200
kill $resmgr
wait_dev absent

# Safety supervisor: every injected fault must reach SAFE_STATE in time.
qp_sensor_resmgr 50 > /tmp/qp_resmgr.log 2>&1 &
resmgr=$!
wait_dev present
if type tracelogger > /dev/null 2>&1; then
  tracelogger -n 0 -s 3 -f /tmp/qpulse.kev > /tmp/qp_tracelogger.log 2>&1 & # first seconds: baseline + stuck fault
fi
run_test supervisor qp_supervisor_test $SUP_TRIALS 50
kill $resmgr
wait_dev absent

run_test resmgr_crash crash_test

# Last: takes the network interface down and up again.
run_test net_rebind qp_net_rebind_vm_test

# Hand the kernel trace to the host as hex (it is reassembled into a .kev file).
if [ -s /tmp/qpulse.kev ] && type od > /dev/null 2>&1; then
  echo "QPULSE_KEV_BEGIN"
  od -A n -t x1 -v /tmp/qpulse.kev
  echo "QPULSE_KEV_END"
fi
echo "qpulse: done"
EOF

cd "$VM"
mkqnximage --type=qemu --arch=x86_64 --noprompt --ssh-ident=none --hostname=qpulse --build
ls -l "$VM/output/ifs.bin" "$VM/output/disk-qemu.vmdk"
echo "build: done"
