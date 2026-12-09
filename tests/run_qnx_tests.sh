#!/bin/sh
# run_qnx_tests.sh - run the Engineer-2 QNX tests on the target (VM) and print
# one PASS/FAIL line per test. Exit code 0 only if every test passes.
# Hook this into setup.sh:   sh /path/to/run_qnx_tests.sh /path/to/binaries
#
# Needs: bench_pulse_burst, bench_prio_inherit, name_persist_test in $DIR.
# Run as root (bench_prio_inherit uses SCHED_FIFO).
DIR="${1:-.}"
LOGDIR="${2:-/tmp}"
FAIL=0

run() {
    name="$1"; shift
    log="$LOGDIR/$name.log"
    "$DIR/$name" "$@" > "$log" 2>&1
    rc=$?
    if [ "$rc" -eq 0 ] && grep -q "RESULT: PASS" "$log"; then
        echo "PASS $name"
    else
        echo "FAIL $name (exit=$rc)"
        tail -n 8 "$log"
        FAIL=1
    fi
}

run bench_pulse_burst
run bench_prio_inherit
run name_persist_test auto

if [ "$FAIL" -eq 0 ]; then echo "ALL ENG2 QNX TESTS PASSED"; else echo "SOME ENG2 QNX TESTS FAILED"; fi
exit "$FAIL"
