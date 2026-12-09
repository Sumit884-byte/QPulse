// SPDX-License-Identifier: MIT
// wakeup_bench.cpp - Wakeup abstraction benchmark: pulse vs. condvar.
//
// Engineer 3 gap: "Run ./wakeup_qnx and ./wakeup_posix; time a
// pthread_cond_signal vs. name_trigger."
//
// On the host (Linux/macOS) this measures pthread_cond_signal wakeup latency,
// which is the same code path used by WakeupChannel's posix implementation.
// On QNX the equivalent measures MsgSendPulse wakeup latency through the
// channel. Both report min/avg/max wakeup latency over N iterations.
//
// Build (host): g++ -std=c++17 -I middleware/include -I include
//     middleware/src/rt.cpp middleware/src/wakeup_posix.cpp wakeup_bench.cpp
//
// Run: ./wakeup_bench [iterations]
#include "qpulse/rt.hpp"
#include "qpulse/wakeup.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

using namespace qp;

int main(int argc, char** argv) {
    int iterations = 100000;
    if (argc > 1) iterations = std::atoi(argv[1]);

    WakeupChannel wake{}; // posix condvar path on host
    if (!wake.ok()) {
        std::fprintf(stderr, "wakeup channel failed: %s\n", wake.error().c_str());
        return 2;
    }

    auto notifier = wake.connect();
    if (!notifier.valid()) {
        std::fprintf(stderr, "notifier invalid\n");
        return 2;
    }

    std::vector<uint64_t> latencies;
    latencies.reserve(iterations);

    std::atomic<bool> stop{false};
    std::atomic<uint64_t> woken{0};

    // Consumer thread: blocks in wake.wait(), measures wakeup latency.
    std::thread consumer([&] {
        long value = 0;
        while (!stop.load(std::memory_order_relaxed)) {
            uint64_t t0 = now_ns();
            int code = wake.wait(&value);
            uint64_t t1 = now_ns();
            if (code < 0) break;
            latencies.push_back(t1 - t0);
            woken.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // Give the consumer time to start blocking.
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    // Producer: pulse the notifier, then yield so the consumer can wake.
    for (int i = 0; i < iterations; ++i) {
        notifier.notify(0, 0, -1);
        std::this_thread::yield();
    }

    stop.store(true, std::memory_order_relaxed);
    notifier.notify(0, 0, -1); // unblock consumer if it's waiting
    consumer.join();

    // Drop the first few warm-up samples.
    const size_t drop = 10;
    uint64_t min_lat = UINT64_MAX, max_lat = 0, sum_lat = 0;
    size_t n = 0;
    for (size_t i = drop; i < latencies.size(); ++i) {
        uint64_t l = latencies[i];
        if (l < min_lat) min_lat = l;
        if (l > max_lat) max_lat = l;
        sum_lat += l;
        ++n;
    }

    std::printf("wakeup bench (%s path): %zu samples\n",
#ifdef __QNXNTO__
        "QNX pulse (MsgSendPulse)",
#else
        "POSIX condvar (pthread_cond_signal)",
#endif
        n);
    if (n > 0) {
        std::printf("  min %llu ns  avg %.1f ns  max %llu ns\n",
                    (unsigned long long)min_lat,
                    double(sum_lat) / double(n),
                    (unsigned long long)max_lat);
    }
    std::printf("  woken %llu times\n", (unsigned long long)woken.load());
    std::printf("wakeup bench: %s\n", n > 0 ? "PASS" : "FAIL");
    return n > 0 ? 0 : 1;
}
