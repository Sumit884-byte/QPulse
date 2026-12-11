// SPDX-License-Identifier: MIT
// wakeup.hpp - how a publisher wakes a blocked subscriber thread.
//
// QNX: a channel per subscriber + MsgSendPulse(). The channel is created with
// _NTO_CHF_FIXED_PRIORITY by default, because message-driven priority
// inheritance would otherwise let a low-priority publisher LOWER the
// subscriber's priority (Becker et al., RTAS 2023, rule R8; QNX 8.0
// ChannelCreate docs). Pulses are also sent at the subscriber's own priority.
//
// Non-QNX builds: mutex + condition variable, same semantics, for off-target testing.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace qp {

struct WakeupOptions {
    bool fixed_priority = true; // QNX: _NTO_CHF_FIXED_PRIORITY (set false only for the A/B demo)
    bool cross_process = false; // QNX: omit _NTO_CHF_PRIVATE (needs PROCMGR_AID_PUBLIC_CHANNEL)
};

class WakeupChannel {
public:
    explicit WakeupChannel(WakeupOptions opts = {});
    ~WakeupChannel();
    WakeupChannel(const WakeupChannel&) = delete;
    WakeupChannel& operator=(const WakeupChannel&) = delete;

    bool ok() const;
    const std::string& error() const;

    // Subscriber thread: block until a user pulse arrives. Returns its code,
    // or -1 on an unrecoverable error. System pulses are handled internally.
    int wait(long* value);

    // QNX channel id, so Engineer 2 can expose it via
    // dispatch_create_channel(chid, 0) + name_attach(). -1 on host.
    int chid() const;

    // Producer-side handle. Cheap to copy; create once per publisher.
    class Notifier {
    public:
        Notifier() = default;
        // priority: pulse priority, or -1 to use the calling thread's priority.
        // Returns 0 or an errno value. Never blocks.
        int notify(int code, long value, int priority) const;
        bool valid() const;

    private:
        friend class WakeupChannel;
        struct Impl;
        std::shared_ptr<Impl> impl_;
    };

    Notifier connect();

    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
};

} // namespace qp
