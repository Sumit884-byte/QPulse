#!/bin/sh
# Builds and runs the dbg_proxy fuzzer.
#   Host (Linux/WSL/macOS):  ./run_fuzz.sh            -> gcc + ASan + UBSan
#   QNX target / SDP shell:  CC="qcc -Vgcc_ntox86_64" SAN= ./run_fuzz.sh
set -e
CC="${CC:-gcc}"
SAN="${SAN--fsanitize=address,undefined -fno-sanitize-recover=all}"
$CC -std=c99 -Wall -Wextra -O1 -g $SAN fuzz_dbg.c ../src/dbg_proxy.c -o fuzz_dbg
for seed in 1 2 3 4 5; do
    ./fuzz_dbg "$seed" 1000000
done
echo "ALL FUZZ RUNS PASSED"
