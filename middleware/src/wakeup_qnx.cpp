// SPDX-License-Identifier: MIT
// QNX implementation of WakeupChannel (compiled only with qcc / __QNXNTO__).
#ifdef __QNXNTO__

#include "qpulse/wakeup.hpp"

#include <cerrno>
#include <cstring>
#include <sys/neutrino.h>

namespace qp {

struct WakeupChannel::Impl {
    int chid = -1;
    std::string err;
};

struct WakeupChannel::Notifier::Impl {
    int coid = -1;
    ~Impl() {
        if (coid != -1) ConnectDetach(coid);
    }
};

WakeupChannel::WakeupChannel(WakeupOptions opts) : impl_(std::make_unique<Impl>()) {
    unsigned flags = 0;
    if (opts.fixed_priority) flags |= _NTO_CHF_FIXED_PRIORITY;
    if (!opts.cross_process) flags |= _NTO_CHF_PRIVATE; // public channels need PROCMGR_AID_PUBLIC_CHANNEL
    impl_->chid = ChannelCreate(flags);
    if (impl_->chid == -1) impl_->err = std::string("ChannelCreate: ") + std::strerror(errno);
}

WakeupChannel::~WakeupChannel() {
    if (impl_->chid != -1) ChannelDestroy(impl_->chid);
}

bool WakeupChannel::ok() const { return impl_->chid != -1; }
const std::string& WakeupChannel::error() const { return impl_->err; }
int WakeupChannel::chid() const { return impl_->chid; }

int WakeupChannel::wait(long* value) {
    union {
        struct _pulse pulse;
        char raw[64];
    } msg;
    for (;;) {
        rcvid_t rcvid = MsgReceive(impl_->chid, &msg, sizeof msg, nullptr);
        if (rcvid == 0) {                      // pulse
            if (msg.pulse.code < 0) {          // kernel pulse (disconnect, unblock, ...)
                if (msg.pulse.code == _PULSE_CODE_DISCONNECT) ConnectDetach(msg.pulse.scoid);
                continue;
            }
            if (value) *value = msg.pulse.value.sival_long;
            return msg.pulse.code;
        }
        if (rcvid > 0) {                       // we only speak pulses on this channel
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (errno == EINTR) continue;
        impl_->err = std::string("MsgReceive: ") + std::strerror(errno);
        return -1;
    }
}

WakeupChannel::Notifier WakeupChannel::connect() {
    Notifier n;
    n.impl_ = std::make_shared<Notifier::Impl>();
    // QNX 8.0: first arg is reserved (0); pid 0 = this process.
    n.impl_->coid = ConnectAttach(0, 0, impl_->chid, _NTO_SIDE_CHANNEL, 0);
    if (n.impl_->coid == -1) impl_->err = std::string("ConnectAttach: ") + std::strerror(errno);
    return n;
}

bool WakeupChannel::Notifier::valid() const { return impl_ && impl_->coid != -1; }

int WakeupChannel::Notifier::notify(int code, long value, int priority) const {
    if (!valid()) return EBADF;
    return MsgSendPulse(impl_->coid, priority, code, value) == -1 ? errno : 0;
}

} // namespace qp

#endif // __QNXNTO__
