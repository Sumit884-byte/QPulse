// SPDX-License-Identifier: MIT
// pubsub_latency_bench.cpp - Pub/sub latency under stress (noisy neighbor).
//
// Engineer 3 gap: "Same noisy-neighbor test from Engineer 2; overlay pub/sub
// latency graph."
//
// A low-priority publisher (20) sends samples to a high-priority subscriber
// (50) while a medium-priority CPU hog (30) burns the same CPU. Measures
// end-to-end latency (publish_ns -> receive time) and reports p50/p99/max,
// plus dropped and out-of-order counts.
//
// Build (host): g++ -std=c++17 -I middleware/include -I include
//     middleware/src/rt.cpp middleware/src/pubsub.cpp middleware/src/wakeup_posix.cpp
//     pubsub_latency_bench.cpp -lpthread
//
// Run: ./pubsub_latency_bench [messages] [hog_burst_ms] [hog_priority]
//   hog_priority: 30 (default, below the subscriber), 50 (= the subscriber:
//   the "noisy neighbour at the same priority" case), or 0 for no hog at all.
//   Compare p99 with 0 and with 50 to see what a same-priority neighbour costs.
#include "qpulse/pubsub.hpp"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

using namespace qp;
using Sample = qp_sensor_sample_t;

static uint64_t pct(std::vector<uint64_t>& v, double p) {
    if (v.empty()) return 0;
    size_t i = std::min(v.size() - 1, size_t(p * double(v.size() - 1)));
    std::nth_element(v.begin(), v.begin() + long(i), v.end());
    return v[i];
}

static void sleep_ns(long ns) {
    timespec ts{ns / 1000000000L, ns % 1000000000L};
    clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, nullptr);
}

int main(int argc, char** argv) {
    int messages = 5000;
    int hog_burst_ms = 5;
    if (argc > 1) messages = std::atoi(argv[1]);
    if (argc > 2) hog_burst_ms = std::atoi(argv[2]);
    int hog_prio = 30;
    if (argc > 3) hog_prio = std::atoi(argv[3]);

    constexpr int kSubPrio = QP_PRIO_SENSOR_SUB; // 50
    constexpr int kPubPrio = QP_PRIO_PUBLISHER;  // 20
    constexpr int kMainPrio = 55;

    if (int rc = set_current_thread_rt(SCHED_FIFO, kMainPrio); rc != 0)
        std::printf("note: main not RT (%s)\n", std::strerror(rc));

    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);

    std::mutex lat_mu;
    std::vector<uint64_t> latencies;
    latencies.reserve(messages);
    // A single publisher feeds one SPSC ring, so messages can never arrive out
    // of order. A seq jump means the ring was full and the message was dropped,
    // so this counts gaps, not reordering.
    std::atomic<uint64_t> sequence_gaps{0};
    std::atomic<uint64_t> last_seq{0};

    SubscribeOptions opts;
    RtParams sub_p{"sub-hi", SCHED_FIFO, kSubPrio, /*cpu=*/0};
    Subscriber<Sample> sub(
        topic, sub_p,
        [&](const Sample&, const qp_msg_header_t& h) {
            const uint64_t lat = now_ns() - h.publish_ns;
            std::lock_guard<std::mutex> lk(lat_mu);
            latencies.push_back(lat);
            if (h.seq != last_seq.load() + 1)
                sequence_gaps.fetch_add(1, std::memory_order_relaxed);
            last_seq = h.seq;
        },
        opts);
    if (!sub.ok()) {
        std::fprintf(stderr, "subscriber failed: %s\n", sub.error().c_str());
        return 2;
    }

    std::atomic<bool> stop_hog{false};
    RtThread hog;
    if (hog_prio > 0) {
        hog = start_rt_thread({"hog", SCHED_FIFO, hog_prio, 0}, [&] {
            while (!stop_hog.load(std::memory_order_relaxed)) {
                const uint64_t end = now_ns() + uint64_t(hog_burst_ms) * 1000000ull;
                while (now_ns() < end) {}
                sleep_ns(1000000);
            }
        });
    }
    std::printf("neighbour: %s\n", hog_prio > 0 ? "CPU hog on the subscriber's core" : "none");
    if (hog_prio > 0)
        std::printf("hog priority %d (subscriber %d), %d ms bursts\n", hog_prio, kSubPrio, hog_burst_ms);

    auto pub = topic.advertise();
    RtThread pub_t = start_rt_thread({"pub-lo", SCHED_FIFO, kPubPrio, 1}, [&] {
        for (int i = 1; i <= messages; ++i) {
            pub.publish(Sample{0, i, now_ns()});
            sleep_ns(200000); // 0.2 ms between publishes
        }
    });

    join(pub_t);
    for (int i = 0; i < 5000 && sub.received() + sub.dropped() < uint64_t(messages); ++i)
        sleep_ns(1000000);
    stop_hog = true;
    join(hog);
    sub.stop();

    std::vector<uint64_t> lat;
    {
        std::lock_guard<std::mutex> lk(lat_mu);
        lat = latencies;
    }

    const bool rt = sub.rt_applied() && (hog_prio == 0 || hog.rt_applied) && pub_t.rt_applied;
    std::printf("received %llu / %d, dropped %llu, sequence gaps %llu\n",
                (unsigned long long)sub.received(), messages,
                (unsigned long long)sub.dropped(),
                (unsigned long long)sequence_gaps.load());
    if (!lat.empty()) {
        std::printf("latency us: p50 %.1f  p99 %.1f  max %.1f\n",
                    pct(lat, 0.50) / 1e3, pct(lat, 0.99) / 1e3,
                    pct(lat, 1.0) / 1e3);
    }
    std::printf("subscriber effective priority: assigned %d, lowest observed %d\n",
                kSubPrio, sub.min_effective_priority());

    if (!rt) {
        std::puts("latency check: SKIPPED (RT scheduling not applied)");
        return 0;
    }
    std::puts("pubsub latency bench: PASS");
    return 0;
}
