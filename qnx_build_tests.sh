#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# qnx_build_tests.sh - Build all QPulse QNX-only tests with qcc (QNX SDP 8.0).
#
# Prereqs:
#   - QNX SDP 8.0 installed on this host (qcc on PATH)
#   - QNX target variant: gcc_ntox86_64 (QEMU x86_64) or gcc_ntoaarch64le (Pi 4/5)
#
# Usage:
#   source /path/to/qnxsdp-env.sh        # sets QNX_HOST, QNX_TARGET, PATH
#   export QNX_VARIANT=gcc_ntox86_64     # or gcc_ntoaarch64le
#   ./qnx_build_tests.sh
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
VARIANT="${QNX_VARIANT:-gcc_ntox86_64}"

if ! command -v qcc >/dev/null 2>&1; then
  echo "ERROR: qcc not found. Source qnxsdp-env.sh first." >&2
  exit 1
fi

echo "==> Building QPulse QNX tests (VARIANT=$VARIANT)"

# ---------------------------------------------------------------------------
# Member 2 Feature B: dynamic network re-binder / cold-boot multicast recovery
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/net/include" \
    "$ROOT/net/src/net_rebinder.c" "$ROOT/net/tests/test_net_rebinder.c" \
    -o "$ROOT/bin/test_net_rebinder" -lpthread
echo "  built bin/test_net_rebinder"

# ---------------------------------------------------------------------------
# E1-3: Torn read / race on lock-free ring
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/include" \
    "$ROOT/middleware/src/torn_read_qnx.c" -o "$ROOT/bin/torn_read_qnx"
echo "  built bin/torn_read_qnx"

# ---------------------------------------------------------------------------
# E1-4 + E2-5: 100-pulse burst with 5 ms delay (lost/dup/late pulses)
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/include" \
    "$ROOT/tests/qnx/bench_pulse_burst.c" -o "$ROOT/bin/bench_pulse_burst"
echo "  built bin/bench_pulse_burst"

# ---------------------------------------------------------------------------
# E1-5 + E2-3: Priority inversion / inheritance bench
# (existing source, rebuild for QNX)
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/middleware/include" -I "$ROOT/include" \
    "$ROOT/middleware/src/priority_inversion_bench.cpp" -o "$ROOT/bin/priority_inversion_bench" -lpthread
echo "  built bin/priority_inversion_bench"

# ---------------------------------------------------------------------------
# E3-4: Wakeup abstraction bench (QNX MsgSendPulse path)
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/middleware/include" -I "$ROOT/include" \
    "$ROOT/middleware/src/rt.cpp" "$ROOT/middleware/src/wakeup_qnx.cpp" \
    "$ROOT/middleware/src/wakeup_bench.cpp" -o "$ROOT/bin/wakeup_bench_qnx" -lpthread
echo "  built bin/wakeup_bench_qnx"

# ---------------------------------------------------------------------------
# E3-5: Pub/sub latency under stress (QNX)
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/middleware/include" -I "$ROOT/include" \
    "$ROOT/middleware/src/rt.cpp" "$ROOT/middleware/src/pubsub.cpp" \
    "$ROOT/middleware/src/wakeup_qnx.cpp" \
    "$ROOT/middleware/src/pubsub_latency_bench.cpp" -o "$ROOT/bin/pubsub_latency_bench_qnx" -lpthread
echo "  built bin/pubsub_latency_bench_qnx"

# ---------------------------------------------------------------------------
# E4-7: Shared-memory unlink at startup (QNX)
# ---------------------------------------------------------------------------
qcc -V"$VARIANT" -Wall -Wextra -O2 -I "$ROOT/include" \
    "$ROOT/middleware/tests/test_shm_unlink.c" -o "$ROOT/bin/test_shm_unlink_qnx"
echo "  built bin/test_shm_unlink_qnx"

echo "==> Done. QNX binaries in $ROOT/bin/"
