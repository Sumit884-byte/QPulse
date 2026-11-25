#!/usr/bin/env bash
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

echo "build: qcc $(qcc -V 2>&1 | head -n 1)"

CXX=(q++ -Vgcc_ntox86_64 -std=c++17 -O2 -Wall -Wextra -D_QNX_SOURCE
     -I"$ROOT/include" -I"$ROOT/middleware/include")
MW=("$ROOT/middleware/src/rt.cpp" "$ROOT/middleware/src/pubsub.cpp"
    "$ROOT/middleware/src/wakeup_qnx.cpp" "$ROOT/middleware/src/wakeup_posix.cpp")
for t in test_pubsub test_priority; do
  "${CXX[@]}" "${MW[@]}" "$ROOT/middleware/tests/$t.cpp" -o "$VM/bin/qp_$t"
  echo "build: qp_$t"
done

CC=(qcc -Vgcc_ntox86_64 -std=c11 -O2 -Wall -Wextra -D_QNX_SOURCE
    -I"$ROOT/include" -I"$ROOT/ipc/include")
IPC=("$ROOT/src/ipc_channel.c" "$ROOT/src/shmem_ring.c")
for t in ipc/tests/test_shmem_ring ipc/tests/test_ipc_channel src/ipc_benchmark; do
  name="${t##*/}"
  "${CC[@]}" "${IPC[@]}" "$ROOT/$t.c" -o "$VM/bin/qp_$name" -lsocket # sockets live in libsocket on QNX
  echo "build: qp_$name"
done

# Engineer 1: /dev/sensor0 resource manager and its test client.
"${CC[@]}" "$ROOT/src/sensor_resmgr.c" -o "$VM/bin/qp_sensor_resmgr" -lm
"${CC[@]}" "$ROOT/src/test_client.c" -o "$VM/bin/qp_test_client"
echo "build: qp_sensor_resmgr qp_test_client"

# Put the binaries into the image's /system/bin.
: > "$VM/local/snippets/system_files.custom"
for b in "$VM"/bin/qp_*; do
  echo "[perms=555] bin/$(basename "$b")=$b" >> "$VM/local/snippets/system_files.custom"
done

if [[ "$SCALE" == "small" ]]; then
  SHM_MSGS=20000
else
  SHM_MSGS=200000
fi

# Run every test at the end of boot; the host parses the console log.
cat > "$VM/local/snippets/post_start.custom" <<EOF
echo "qpulse: tests starting"
pidin info | head -n 6
run_test() {
  name=\$1; shift
  echo "QPULSE_BEGIN \$name"
  "\$@"
  echo "QPULSE_END \$name rc=\$?"
}
run_test test_pubsub qp_test_pubsub
run_test test_priority_fixed qp_test_priority
run_test test_priority_inherit qp_test_priority inherit
run_test test_shmem_ring qp_test_shmem_ring $SHM_MSGS
run_test test_ipc_channel qp_test_ipc_channel
run_test ipc_benchmark qp_ipc_benchmark
qp_sensor_resmgr 100 &
resmgr=\$!
n=0
while [ ! -e /dev/sensor0 ] && [ \$n -lt 20 ]; do sleep 1; n=\$((n + 1)); done # emulated boots can be slow
run_test sensor_resmgr qp_test_client 200
kill \$resmgr
echo "qpulse: done"
EOF

cd "$VM"
mkqnximage --type=qemu --arch=x86_64 --noprompt --ssh-ident=none --hostname=qpulse --build
ls -l "$VM/output/ifs.bin" "$VM/output/disk-qemu.vmdk"
echo "build: done"
