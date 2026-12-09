// SPDX-License-Identifier: MIT
#include "qpulse/pubsub.hpp"
#include "qp_trace.h"

namespace qp {

namespace {
std::atomic<TraceHook> g_trace{nullptr};
}

void set_trace_hook(TraceHook h) { g_trace.store(h, std::memory_order_release); }

void trace(TracePoint p, uint32_t topic, uint64_t seq) {
    if (auto h = g_trace.load(std::memory_order_acquire)) h(p, topic, seq);
}

SubEndpoint* TopicCore::add_subscriber(const SubscribeOptions& o, int sub_priority, std::string* err) {
    std::lock_guard<std::mutex> lk(reg_mu_);
    const size_t n = count_.load(std::memory_order_relaxed);
    if (n >= kMaxSubscribers) {
        if (err) *err = "too many subscribers on topic";
        return nullptr;
    }
    auto ep = std::make_unique<SubEndpoint>(o.wakeup);
    if (!ep->wake.ok() || !ep->notifier.valid()) {
        if (err) *err = ep->wake.error();
        return nullptr;
    }
    ep->pulse_priority = (o.pulse_priority == PulsePriority::Subscriber) ? sub_priority : -1;
    ep->active.store(true, std::memory_order_relaxed);
    eps_[n] = std::move(ep);
    count_.store(n + 1, std::memory_order_release); // publish the new slot to publish_raw
    return eps_[n].get();
}

size_t TopicCore::publish_raw(qp_msg_header_t& hdr, const void* payload) {
    hdr.seq = seq_.fetch_add(1, std::memory_order_relaxed) + 1;
    hdr.publish_ns = now_ns();
    trace(TracePoint::Publish, id_, hdr.seq);
    QP_TRACE(QP_EV_PUBLISH, hdr.seq, id_);

    size_t delivered = 0;
    const size_t n = count_.load(std::memory_order_acquire);
    for (size_t i = 0; i < n; ++i) {
        SubEndpoint& ep = *eps_[i];
        if (!ep.active.load(std::memory_order_acquire)) continue;
        if (!ep.ring.try_push(hdr, payload)) {
            ep.dropped.fetch_add(1, std::memory_order_relaxed);
            trace(TracePoint::Drop, id_, hdr.seq);
            continue;
        }
        ++delivered;
        // Pairs with the fence in run_subscriber_loop: either the subscriber's
        // drain sees this message, or we see signalled==false and pulse it.
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (!ep.signalled.exchange(true, std::memory_order_acq_rel)) {
            QP_TRACE(QP_EV_PULSE_SEND, hdr.seq, QP_PULSE_DATA_READY);
            if (ep.notifier.notify(QP_PULSE_DATA_READY, long(hdr.seq), ep.pulse_priority) != 0) {
                ep.pulse_errors.fetch_add(1, std::memory_order_relaxed);
                ep.signalled.store(false, std::memory_order_release); // retry on next publish
            }
        }
    }
    return delivered;
}

void run_subscriber_loop(SubEndpoint& ep, uint32_t topic, SubscriberStats& st,
                         const std::function<void(const qp_msg_header_t&, const void*)>& on_msg) {
    unsigned char payload[QP_MAX_PAYLOAD];
    qp_msg_header_t hdr{};

    auto note_priority = [&] {
        const int p = current_effective_priority();
        int cur = st.min_effective_priority.load(std::memory_order_relaxed);
        while (p < cur && !st.min_effective_priority.compare_exchange_weak(cur, p)) {
        }
    };

    for (;;) {
        long value = 0;
        const int code = ep.wake.wait(&value);
        if (code < 0 || code == QP_PULSE_STOP) return;
        if (code != QP_PULSE_DATA_READY) continue;

        // Priority right after the wakeup is where inheritance from the pulse
        // (or a message) would show up.
        note_priority();
        trace(TracePoint::Wake, topic, uint64_t(value));
        QP_TRACE(QP_EV_PULSE_RECV, value, code);

        ep.signalled.store(false, std::memory_order_release);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        while (ep.ring.try_pop(hdr, payload)) {
            on_msg(hdr, payload);
            st.received.fetch_add(1, std::memory_order_relaxed);
            trace(TracePoint::Deliver, topic, hdr.seq);
            note_priority();
        }
    }
}

} // namespace qp
