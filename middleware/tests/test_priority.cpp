// SPDX-License-Identifier: MIT
// Priority-inversion A/B test (the evidence for Engineer 3's real-time claim).
//
// CPU 0: high-priority subscriber (50) + medium-priority CPU hog (30, bursty)
// CPU 1: low-priority publisher (20), publishing every 1 ms
//
//   ./test_priority            mode "fixed":   _NTO_CHF_FIXED_PRIORITY + pulse at subscriber priority
//   ./test_priority inherit    mode "inherit": no FIXED_PRIORITY, pulse at publisher priority (-1)
//
// Expected on QNX 8.0:
//   fixed   -> subscriber's effective priority never drops below 50; latency
//              stays small even while the hog runs. Exit 0.
//   inherit -> subscriber may run at 20 after each pulse, so the hog (30)
//              preempts it: min priority 20 and latency spikes up to the hog
//              burst length. Exit 1 (that's the bug this design avoids).
// Run under tracelogger to get the .kev timeline for the demo.
//
// Off QNX (no RT, no pinning) the priority check is reported as SKIPPED.
#include "qpulse/pubsub.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <mutex>
#include <vector>

#ifdef __QNXNTO__
#include <sys/syspage.h>
#endif

using namespace qp;
using Sample = qp_sensor_sample_t;

namespace {

constexpr int kSubPrio = QP_PRIO_SENSOR_SUB; // 50
constexpr int kHogPrio = 30;
constexpr int kPubPrio = QP_PRIO_PUBLISHER;  // 20
constexpr int kMainPrio = 55;

#ifdef __QNXNTO__
constexpr int kMessages = 3000;
constexpr int kHogBurstMs = 20;
#else
constexpr int kMessages = 300;
constexpr int kHogBurstMs = 5;
#endif

void sleep_ns(long ns) {
    timespec ts{ns / 1000000000L, ns % 1000000000L};
#ifdef __APPLE__
    nanosleep(&ts, nullptr); // no clock_nanosleep on this platform
#else
    clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, nullptr);
#endif
}

uint64_t pct(std::vector<uint64_t>& v, double p) {
    if (v.empty()) return 0;
    size_t i = std::min(v.size() - 1, size_t(p * double(v.size() - 1)));
    std::nth_element(v.begin(), v.begin() + long(i), v.end());
    return v[i];
}

} // namespace

int main(int argc, char** argv) {
    const bool inherit_mode = argc > 1 && std::strcmp(argv[1], "inherit") == 0;
    std::printf("mode: %s\n", inherit_mode ? "inherit (expected to show inversion)" : "fixed (QPulse default)");

#ifdef __QNXNTO__
    // Subscriber + hog share CPU 0, publisher runs on CPU 1. With one CPU the
    // hog would also starve the publisher and the result would mean nothing.
    if (_syspage_ptr->num_cpu < 2) {
        std::printf("priority check: SKIPPED (needs >= 2 CPUs, this system has %u)\n",
                    unsigned(_syspage_ptr->num_cpu));
        return 77; // conventional "skipped" exit code (CTest / automake)
    }
#endif

    // Main thread above everything we create, so orchestration isn't starved.
    if (int rc = set_current_thread_rt(SCHED_FIFO, kMainPrio); rc != 0)
        std::printf("note: main thread not RT (%s)\n", std::strerror(rc));

    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);

    std::mutex lat_mu;
    std::vector<uint64_t> latencies;
    latencies.reserve(kMessages);

    SubscribeOptions opts;
    if (inherit_mode) {
        opts.wakeup.fixed_priority = false;
        opts.pulse_priority = PulsePriority::Sender;
    }

    RtParams sub_p{"qp-sub-hi", SCHED_FIFO, kSubPrio, /*cpu=*/0};
    Subscriber<Sample> sub(
        topic, sub_p,
        [&](const Sample&, const qp_msg_header_t& h) {
            const uint64_t lat = now_ns() - h.publish_ns;
            std::lock_guard<std::mutex> lk(lat_mu);
            latencies.push_back(lat);
        },
        opts);
    if (!sub.ok()) {
        std::printf("subscriber failed: %s\n", sub.error().c_str());
        return 2;
    }

    std::atomic<bool> stop_hog{false};
    RtThread hog = start_rt_thread({"qp-hog-mid", SCHED_FIFO, kHogPrio, 0}, [&] {
        while (!stop_hog.load(std::memory_order_relaxed)) {
            const uint64_t end = now_ns() + uint64_t(kHogBurstMs) * 1000000ull;
            while (now_ns() < end) {
            }                 // burn CPU 0
            sleep_ns(1000000); // 1 ms gap
        }
    });

    auto pub = topic.advertise();
    RtThread pub_t = start_rt_thread({"qp-pub-lo", SCHED_FIFO, kPubPrio, 1}, [&] {
        for (int i = 1; i <= kMessages; ++i) {
            pub.publish(Sample{0, i, now_ns()});
            sleep_ns(1000000);
        }
    });

    join(pub_t);
    for (int i = 0; i < 2000 && sub.received() + sub.dropped() < uint64_t(kMessages); ++i) sleep_ns(1000000);
    stop_hog = true;
    join(hog);
    sub.stop();

    const bool rt = sub.rt_applied() && hog.rt_applied && pub_t.rt_applied;
    std::vector<uint64_t> lat;
    {
        std::lock_guard<std::mutex> lk(lat_mu);
        lat = latencies;
    }

    std::printf("received %llu / %d, dropped %llu, pulse errors %llu\n", (unsigned long long)sub.received(),
                kMessages, (unsigned long long)sub.dropped(), (unsigned long long)sub.pulse_errors());
    std::printf("latency us: p50 %.1f  p99 %.1f  max %.1f\n", pct(lat, 0.50) / 1e3, pct(lat, 0.99) / 1e3,
                pct(lat, 1.0) / 1e3);
    std::printf("subscriber effective priority: assigned %d, lowest observed %d\n", kSubPrio,
                sub.min_effective_priority());

    if (!rt) {
        std::puts("priority check: SKIPPED (RT scheduling not applied on this platform)");
        return 0;
    }
    const bool held = sub.min_effective_priority() >= kSubPrio;
    std::printf("priority check: %s\n", held ? "PASS (never dropped below assigned priority)"
                                            : "FAIL (subscriber was dragged below its priority)");
    return held ? 0 : 1;
}
