// SPDX-License-Identifier: MIT
// ring.hpp - single-producer / single-consumer ring of fixed-size slots.
//
// Engineer 3 ships this in-process version so the middleware is testable now.
// RingStorage is standard-layout with lock-free atomics, so Engineer 2 can place
// the same struct in a shm_open()/mmap() region for the cross-process path
// without changing the push/pop code.
#pragma once

#include "qpulse/ipc_contract.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace qp {

struct alignas(64) RingSlot {
    qp_msg_header_t hdr;
    unsigned char payload[QP_MAX_PAYLOAD];
};

struct RingStorage {
    alignas(64) std::atomic<uint64_t> head{0}; // next slot to read  (consumer writes)
    alignas(64) std::atomic<uint64_t> tail{0}; // next slot to write (producer writes)
    RingSlot slots[QP_RING_SLOTS];
};

static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "ring must be lock-free to be usable from shared memory");
static_assert(std::is_standard_layout_v<RingStorage>, "RingStorage must be placeable in shm");

class SpscRing {
public:
    explicit SpscRing(RingStorage* s) : s_(s) {}

    // Producer only. Never blocks; returns false when full (caller counts a drop).
    bool try_push(const qp_msg_header_t& hdr, const void* payload) {
        if (hdr.size > QP_MAX_PAYLOAD) return false;
        const uint64_t t = s_->tail.load(std::memory_order_relaxed);
        const uint64_t h = s_->head.load(std::memory_order_acquire);
        if (t - h == QP_RING_SLOTS) return false;
        RingSlot& slot = s_->slots[t & (QP_RING_SLOTS - 1)];
        slot.hdr = hdr;
        std::memcpy(slot.payload, payload, hdr.size);
        s_->tail.store(t + 1, std::memory_order_release);
        return true;
    }

    // Consumer only. Copies one message out; returns false when empty.
    bool try_pop(qp_msg_header_t& hdr, void* payload_out) {
        const uint64_t h = s_->head.load(std::memory_order_relaxed);
        const uint64_t t = s_->tail.load(std::memory_order_acquire);
        if (h == t) return false;
        const RingSlot& slot = s_->slots[h & (QP_RING_SLOTS - 1)];
        hdr = slot.hdr;
        std::memcpy(payload_out, slot.payload, hdr.size);
        s_->head.store(h + 1, std::memory_order_release);
        return true;
    }

    size_t size() const {
        return size_t(s_->tail.load(std::memory_order_acquire) -
                      s_->head.load(std::memory_order_acquire));
    }

private:
    RingStorage* s_;
};

} // namespace qp
