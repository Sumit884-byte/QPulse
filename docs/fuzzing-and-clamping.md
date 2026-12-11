# Payload clamping and fuzzing

Debug-protocol `okdata` packets carry a payload length chosen by the sender,
so the receiver must never trust it. `src/dbg_proxy.c` (`dbg_rx_okdata`)
enforces three rules before it copies a single byte:

1. **Invariant first.** `tot_len <= cap` is checked before any subtraction.
   With unsigned types, `cap - tot_len` would wrap to a huge value if it were
   ever violated, which is the classic route to a heap overflow.
2. **Declared length must fit the packet.** A declared length larger than the
   bytes that actually arrived is rejected (`DBG_ERR_LEN`).
3. **Strict clamping.** The copy length is `rcv_len = min(declared, cap -
   tot_len)`. If the packet does not fit, it is truncated and the call returns
   `DBG_CLAMPED`; on any error nothing is written and `tot_len` is unchanged.

`tests/fuzz/fuzz_dbg.c` throws random packets at the receiver: truncated headers,
wrong command bytes, declared length `0xFFFFFFFF`, off-by-one lengths and
random lengths. Each packet is allocated at its exact size so AddressSanitizer
catches any over-read, and a canary region after the destination buffer
catches any over-write. It is built with AddressSanitizer and UBSan in CMake
and runs in CI on every push and pull request (3 seeds x 500,000 packets);
any crash or sanitizer report fails the job.

Run it locally: `cmake -S tests -B build-fuzz && cmake --build build-fuzz &&
ctest --test-dir build-fuzz --output-on-failure`.
