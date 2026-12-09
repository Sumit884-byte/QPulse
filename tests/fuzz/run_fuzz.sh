#!/bin/sh
# SPDX-License-Identifier: MIT
# Builds and runs the dbg_proxy fuzzer (tests/fuzz/fuzz_dbg.c). CI runs a
# shorter version of this through CTest (fuzz_dbg_seed1..3).
#   Host (Linux/WSL/macOS):  tests/fuzz/run_fuzz.sh            -> gcc + ASan + UBSan
#   QNX target / SDP shell:  CC="qcc -Vgcc_ntox86_64" SAN= tests/fuzz/run_fuzz.sh
#   ITERATIONS=5000000 tests/fuzz/run_fuzz.sh                   -> longer run
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${OUT:-$ROOT/build/fuzz}"
CC="${CC:-gcc}"
SAN="${SAN--fsanitize=address,undefined -fno-sanitize-recover=all}"
ITERATIONS="${ITERATIONS:-1000000}"
mkdir -p "$OUT"
# shellcheck disable=SC2086 # CC and SAN are word lists on purpose
$CC -std=c99 -Wall -Wextra -O1 -g $SAN -I"$ROOT/include" \
    "$ROOT/tests/fuzz/fuzz_dbg.c" "$ROOT/src/dbg_proxy.c" -o "$OUT/fuzz_dbg"
for seed in 1 2 3 4 5; do
    "$OUT/fuzz_dbg" "$seed" "$ITERATIONS"
done
echo "ALL FUZZ RUNS PASSED"
