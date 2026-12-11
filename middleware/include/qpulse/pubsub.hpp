// SPDX-License-Identifier: MIT
// pubsub.hpp - QPulse typed publish/subscribe API (Engineer 3).
//
//   qp::Topic<qp_sensor_sample_t> topic(QP_TOPIC_SENSOR_RAW);
//   qp::Subscriber<qp_sensor_sample_t> sub(topic, {"sensor-sub", SCHED_FIFO, QP_PRIO_SENSOR_SUB},
//       [](const qp_sensor_sample_t& s, const qp_msg_header_t& h) { ... });
//   auto pub = topic.advertise();
//   pub.publish(sample);
//
// Design rules (each backed by evidence, see docs/engineer3.md):
//  * One RT receive thread per subscriber, explicit SCHED_FIFO priority.
//  * Subscriber channel uses _NTO_CHF_FIXED_PRIORITY and pulses are sent at the
//    subscriber's priority, so a low-priority publisher can't drag it down.
//  * Fixed-size, trivially-copyable messages: no serialization on the hot path.
//  * publish() never blocks: full ring => message dropped and counted.
//  * One publisher per topic (SPSC rings). Topic must outlive its pubs/subs.
#pragma once

#include "qpulse/ipc_contract.h"
#include "qpulse/ring.hpp"
#include "qpulse/rt.hpp"
#include "qpulse/wakeup.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <type_traits>

namespace qp {

// ---------------------------------------------------------------- codec hook
// Specialize Codec<T> to send a type that isn't trivially copyable. The default
// is a memcpy, which is what the zero-copy path wants.
template <class T>
struct Codec {
    static_assert(std::is_trivially_copyable_v<T>,
                  "specialize qp::Codec<T> for non-trivially-copyable types");
    static_assert(sizeof(T) <= QP_MAX_PAYLOAD, "message exceeds QP_MAX_PAYLOAD");
    static uint32_t encode(const T& v, void* dst) {
        std::memcpy(dst, &v, sizeof(T));
        return sizeof(T);
    }
    static bool decode(const void* src, uint32_t n, T& out) {
        if (n != sizeof(T)) return false;
        std::memcpy(&out, src, sizeof(T));
        return true;
    }
};

// ---------------------------------------------------------------- trace hook
// Engineer 4 installs a hook that calls TraceEvent() so these show up in .kev.
enum class TracePoint : int { Publish = 1, Wake = 2, Deliver = 3, Drop = 4 };
using TraceHook = void (*)(TracePoint, uint32_t topic, uint64_t seq);
void set_trace_hook(TraceHook h);
void trace(TracePoint p, uint32_t topic, uint64_t seq);

// How the publisher picks the pulse priority.
enum class PulsePriority {
    Subscriber, // default: pulse at the subscriber's own priority
    Sender,     // -1: inherit the publishing thread's priority (A/B demo of the bug)
};

struct SubscribeOptions {
    WakeupOptions wakeup{};
    PulsePriority pulse_priority = PulsePriority::Subscriber;
};

// ------------------------------------------------------- untyped topic core
constexpr size_t kMaxSubscribers = 8;

struct SubEndpoint {
    RingStorage storage;
    SpscRing ring{&storage};
    WakeupChannel wake;
    WakeupChannel::Notifier notifier;
    std::atomic<bool> signalled{false};
    std::atomic<bool> active{false};
    std::atomic<uint64_t> dropped{0};
    std::atomic<uint64_t> pulse_errors{0};
    int pulse_priority = -1;

    explicit SubEndpoint(const WakeupOptions& o) : wake(o) { notifier = wake.connect(); }
};

class TopicCore {
public:
    explicit TopicCore(uint32_t id) : id_(id) {}
    uint32_t id() const { return id_; }

    // Returns nullptr when kMaxSubscribers is reached or the channel failed.
    SubEndpoint* add_subscriber(const SubscribeOptions& o, int sub_priority, std::string* err);
    bool claim_publisher() { return !has_publisher_.exchange(true); }

    // Hot path. Returns how many subscribers accepted the message.
    size_t publish_raw(qp_msg_header_t& hdr, const void* payload);

private:
    uint32_t id_;
    std::atomic<bool> has_publisher_{false};
    std::atomic<uint64_t> seq_{0};
    std::mutex reg_mu_; // registration only, never taken by publish_raw
    std::array<std::unique_ptr<SubEndpoint>, kMaxSubscribers> eps_{};
    std::atomic<size_t> count_{0};
};

// Subscriber loop shared by all Subscriber<T>.
// on_msg returns nothing; payload points to QP_MAX_PAYLOAD bytes.
struct SubscriberStats {
    std::atomic<uint64_t> received{0};
    std::atomic<uint64_t> decode_errors{0};
    std::atomic<int> min_effective_priority{1 << 30}; // lowest priority seen while handling data
};

void run_subscriber_loop(SubEndpoint& ep, uint32_t topic, SubscriberStats& st,
                         const std::function<void(const qp_msg_header_t&, const void*)>& on_msg);

// ----------------------------------------------------------------- typed API
template <class T>
class Publisher;

template <class T>
class Topic {
public:
    explicit Topic(uint32_t id) : core_(id) {}
    TopicCore& core() { return core_; }
    // At most one publisher per topic; a second call returns an invalid Publisher.
    Publisher<T> advertise() { return Publisher<T>(core_.claim_publisher() ? &core_ : nullptr); }

private:
    TopicCore core_;
};

template <class T>
class Publisher {
public:
    // Move-only: copies would let two threads push into the same SPSC ring.
    Publisher(const Publisher&) = delete;
    Publisher& operator=(const Publisher&) = delete;
    Publisher(Publisher&& o) noexcept : core_(o.core_) { o.core_ = nullptr; }
    Publisher& operator=(Publisher&& o) noexcept {
        core_ = o.core_;
        o.core_ = nullptr;
        return *this;
    }

    bool valid() const { return core_ != nullptr; }

    // Never blocks. Returns how many subscribers received the message.
    size_t publish(const T& msg) {
        if (!core_) return 0;
        unsigned char buf[QP_MAX_PAYLOAD];
        qp_msg_header_t hdr{};
        hdr.topic_id = core_->id();
        hdr.size = Codec<T>::encode(msg, buf);
        return core_->publish_raw(hdr, buf);
    }

private:
    friend class Topic<T>;
    explicit Publisher(TopicCore* c) : core_(c) {}
    TopicCore* core_;
};

template <class T>
class Subscriber {
public:
    using Callback = std::function<void(const T&, const qp_msg_header_t&)>;

    Subscriber(Topic<T>& topic, RtParams rt, Callback cb, SubscribeOptions opts = {})
        : topic_id_(topic.core().id()), cb_(std::move(cb)) {
        ep_ = topic.core().add_subscriber(opts, rt.priority, &error_);
        if (!ep_) return;
        thread_ = start_rt_thread(rt, [this] {
            run_subscriber_loop(*ep_, topic_id_, stats_, [this](const qp_msg_header_t& h, const void* p) {
                T v;
                if (!Codec<T>::decode(p, h.size, v)) {
                    stats_.decode_errors.fetch_add(1, std::memory_order_relaxed);
                    return;
                }
                cb_(v, h);
            });
        });
        if (!thread_.started) {
            error_ = thread_.error_msg;
            ep_->active.store(false);
        }
    }

    ~Subscriber() { stop(); }
    Subscriber(const Subscriber&) = delete;
    Subscriber& operator=(const Subscriber&) = delete;

    void stop() {
        if (!thread_.started) return;
        ep_->active.store(false);
        ep_->notifier.notify(QP_PULSE_STOP, 0, -1);
        join(thread_);
    }

    bool ok() const { return ep_ && thread_.started; }
    bool rt_applied() const { return thread_.rt_applied; }
    const std::string& error() const { return error_; }
    uint64_t received() const { return stats_.received.load(); }
    uint64_t dropped() const { return ep_ ? ep_->dropped.load() : 0; }
    uint64_t pulse_errors() const { return ep_ ? ep_->pulse_errors.load() : 0; }
    size_t backlog() const { return ep_ ? ep_->ring.size() : 0; }
    int min_effective_priority() const { return stats_.min_effective_priority.load(); }

private:
    uint32_t topic_id_;
    Callback cb_;
    SubEndpoint* ep_ = nullptr;
    SubscriberStats stats_;
    RtThread thread_;
    std::string error_;
};

} // namespace qp
