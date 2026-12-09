// SPDX-License-Identifier: MIT
// Functional tests for the QPulse pub/sub layer. Runs on host and on QNX.
#include "qpulse/pubsub.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <sched.h>
#include <thread>
#include <vector>

using namespace qp;
using Sample = qp_sensor_sample_t;

static int g_failures = 0;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            std::fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            ++g_failures;                                                        \
        }                                                                        \
    } while (0)

static RtParams sub_rt(const char* name) {
    RtParams p;
    p.name = name;
    p.priority = QP_PRIO_SENSOR_SUB;
    p.strict = false; // functional tests must also run unprivileged
    return p;
}

template <class Pred>
static bool wait_until(Pred pred, int timeout_ms = 5000) {
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
}

static void test_in_order_no_loss() {
    std::puts("test_in_order_no_loss");
    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);
    std::atomic<uint64_t> last_seq{0}, out_of_order{0}, bad_value{0};
    Subscriber<Sample> sub(topic, sub_rt("t1-sub"), [&](const Sample& s, const qp_msg_header_t& h) {
        if (h.seq != last_seq.load() + 1) out_of_order++;
        if (s.value != int32_t(h.seq)) bad_value++;
        last_seq = h.seq;
    });
    CHECK(sub.ok());
    auto pub = topic.advertise();
    CHECK(pub.valid());

    const int N = 20000;
    for (int i = 1; i <= N; ++i) {
        while (sub.backlog() >= QP_RING_SLOTS) sched_yield(); // test-side backpressure
        Sample s{0, i, now_ns()};
        CHECK(pub.publish(s) == 1);
    }
    CHECK(wait_until([&] { return sub.received() == uint64_t(N); }));
    CHECK(out_of_order == 0);
    CHECK(bad_value == 0);
    CHECK(sub.dropped() == 0);
    CHECK(sub.pulse_errors() == 0);
}

static void test_fan_out() {
    std::puts("test_fan_out");
    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);
    std::vector<std::unique_ptr<Subscriber<Sample>>> subs;
    for (int i = 0; i < 3; ++i)
        subs.push_back(std::make_unique<Subscriber<Sample>>(topic, sub_rt("t2-sub"),
                                                            [](const Sample&, const qp_msg_header_t&) {}));
    auto pub = topic.advertise();
    const int N = 5000;
    for (int i = 1; i <= N; ++i) {
        for (auto& s : subs)
            while (s->backlog() >= QP_RING_SLOTS) sched_yield();
        CHECK(pub.publish(Sample{0, i, 0}) == 3);
    }
    for (auto& s : subs) {
        CHECK(wait_until([&] { return s->received() == uint64_t(N); }));
        CHECK(s->dropped() == 0);
    }
}

static void test_overflow_drops_newest_and_never_blocks() {
    std::puts("test_overflow_drops_newest_and_never_blocks");
    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);
    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<bool> in_callback{false};

    Subscriber<Sample> sub(topic, sub_rt("t3-sub"), [&](const Sample&, const qp_msg_header_t& h) {
        if (h.seq == 1) { // park inside the first callback
            in_callback = true;
            std::unique_lock<std::mutex> lk(m);
            cv.wait(lk, [&] { return release; });
        }
    });
    auto pub = topic.advertise();

    pub.publish(Sample{0, 1, 0});
    CHECK(wait_until([&] { return in_callback.load(); }));

    // Subscriber is stuck: ring holds QP_RING_SLOTS more, the rest must be dropped
    // without the publisher blocking.
    const int extra = 100;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < extra; ++i) pub.publish(Sample{0, i, 0});
    auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    std::printf("  %d publishes into a full ring took %lld us\n", extra, (long long)us);

    CHECK(sub.dropped() == uint64_t(extra - QP_RING_SLOTS));
    {
        std::lock_guard<std::mutex> lk(m);
        release = true;
    }
    cv.notify_all();
    CHECK(wait_until([&] { return sub.received() == uint64_t(1 + QP_RING_SLOTS); }));
}

static void test_single_publisher_rule() {
    std::puts("test_single_publisher_rule");
    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);
    auto p1 = topic.advertise();
    auto p2 = topic.advertise();
    CHECK(p1.valid());
    CHECK(!p2.valid());
    CHECK(p2.publish(Sample{}) == 0);
}

static void test_stop_without_traffic() {
    std::puts("test_stop_without_traffic");
    Topic<Sample> topic(QP_TOPIC_SENSOR_RAW);
    for (int i = 0; i < 5; ++i) {
        Subscriber<Sample> sub(topic, sub_rt("t5-sub"), [](const Sample&, const qp_msg_header_t&) {});
        CHECK(sub.ok());
    } // destructor must not hang
}

int main() {
    test_in_order_no_loss();
    test_fan_out();
    test_overflow_drops_newest_and_never_blocks();
    test_single_publisher_rule();
    test_stop_without_traffic();
    std::printf("%s (%d failure%s)\n", g_failures ? "FAILED" : "PASSED", g_failures, g_failures == 1 ? "" : "s");
    return g_failures ? 1 : 0;
}
