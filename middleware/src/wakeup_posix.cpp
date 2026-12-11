// SPDX-License-Identifier: MIT
// Non-QNX (POSIX) implementation of WakeupChannel for off-target testing.
// Same contract as the QNX version; priorities are ignored.
#ifndef __QNXNTO__

#include "qpulse/wakeup.hpp"

#include <cerrno>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <utility>

namespace qp {

namespace {
struct Queue {
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::pair<int, long>> pulses;
};
} // namespace

struct WakeupChannel::Impl {
    std::shared_ptr<Queue> q = std::make_shared<Queue>();
    std::string err;
};

struct WakeupChannel::Notifier::Impl {
    std::shared_ptr<Queue> q;
};

WakeupChannel::WakeupChannel(WakeupOptions) : impl_(std::make_unique<Impl>()) {}
WakeupChannel::~WakeupChannel() = default;

bool WakeupChannel::ok() const { return true; }
const std::string& WakeupChannel::error() const { return impl_->err; }
int WakeupChannel::chid() const { return -1; }

int WakeupChannel::wait(long* value) {
    std::unique_lock<std::mutex> lk(impl_->q->m);
    impl_->q->cv.wait(lk, [&] { return !impl_->q->pulses.empty(); });
    auto [code, v] = impl_->q->pulses.front();
    impl_->q->pulses.pop_front();
    if (value) *value = v;
    return code;
}

WakeupChannel::Notifier WakeupChannel::connect() {
    Notifier n;
    n.impl_ = std::make_shared<Notifier::Impl>();
    n.impl_->q = impl_->q;
    return n;
}

bool WakeupChannel::Notifier::valid() const { return impl_ && impl_->q; }

int WakeupChannel::Notifier::notify(int code, long value, int /*priority*/) const {
    if (!valid()) return EBADF;
    {
        std::lock_guard<std::mutex> lk(impl_->q->m);
        impl_->q->pulses.emplace_back(code, value);
    }
    impl_->q->cv.notify_one();
    return 0;
}

} // namespace qp

#endif // !__QNXNTO__
