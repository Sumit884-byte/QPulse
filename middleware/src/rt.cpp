// SPDX-License-Identifier: MIT
#include "qpulse/rt.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>

#ifdef __QNXNTO__
#include <sys/neutrino.h>
#include <sys/procmgr.h>
#endif

namespace qp {

int max_unprivileged_priority() {
#ifdef __QNXNTO__
    return 63; // default; procnto -P can change it. Above this needs PROCMGR_AID_PRIORITY.
#else
    return sched_get_priority_max(SCHED_FIFO);
#endif
}

std::string validate(const RtParams& p) {
    if (p.policy != SCHED_FIFO && p.policy != SCHED_RR)
        return "policy must be SCHED_FIFO or SCHED_RR";
    const int lo = sched_get_priority_min(p.policy);
    const int hi = sched_get_priority_max(p.policy);
    if (p.priority < lo || p.priority > hi)
        return "priority " + std::to_string(p.priority) + " outside [" + std::to_string(lo) +
               ", " + std::to_string(hi) + "]";
#ifdef __QNXNTO__
    if (p.priority >= 254) return "254/255 are reserved for kernel interrupt threads";
#endif
    return "";
}

int request_priority_ability() {
#ifdef __QNXNTO__
    int rc = procmgr_ability(0,
                             PROCMGR_ADN_ROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_PRIORITY,
                             PROCMGR_ADN_NONROOT | PROCMGR_AOP_ALLOW | PROCMGR_AID_PRIORITY,
                             PROCMGR_AID_EOL);
    return rc == -1 ? errno : rc; // procmgr_ability returns EOK or an error value
#else
    return 0;
#endif
}

namespace {

struct Trampoline {
    std::function<void()> fn;
    std::string name;
    int cpu;
};

void set_name_self(const std::string& name) {
    if (name.empty()) return;
#if defined(__APPLE__)
    pthread_setname_np(name.c_str());
#else
    pthread_setname_np(pthread_self(), name.c_str());
#endif
}

void pin_self(int cpu) {
    if (cpu < 0) return;
#ifdef __QNXNTO__
    uint64_t runmask = uint64_t{1} << cpu;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void*)runmask) == -1) {
        // Don't fail silently: an unpinned thread invalidates contention tests.
        std::fprintf(stderr, "qp: pinning thread to CPU %d failed: %s\n", cpu, std::strerror(errno));
    }
#else
    (void)cpu; // not needed for host functional tests
#endif
}

void* run(void* arg) {
    std::unique_ptr<Trampoline> t(static_cast<Trampoline*>(arg));
    set_name_self(t->name);
    pin_self(t->cpu);
    t->fn();
    return nullptr;
}

int create(pthread_t* tid, const pthread_attr_t* attr, Trampoline* t) {
    return pthread_create(tid, attr, run, t);
}

} // namespace

RtThread start_rt_thread(const RtParams& p, std::function<void()> fn) {
    RtThread out;
    if (auto why = validate(p); !why.empty()) {
        out.error = EINVAL;
        out.error_msg = why;
        if (p.strict) return out;
    }

    auto* tramp = new Trampoline{std::move(fn), p.name, p.cpu};

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    // The step people forget: without this the policy/priority below are ignored.
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, p.policy);
    sched_param sp{};
    sp.sched_priority = p.priority;
    pthread_attr_setschedparam(&attr, &sp);

    int rc = out.error ? out.error : create(&out.tid, &attr, tramp);
    pthread_attr_destroy(&attr);

    if (rc == 0) {
        out.started = true;
        out.rt_applied = true;
        return out;
    }

    out.error = rc;
    if (out.error_msg.empty())
        out.error_msg = std::string("RT pthread_create failed: ") + std::strerror(rc) +
                        (rc == EPERM ? " (QNX: priority > 63 needs PROCMGR_AID_PRIORITY)" : "");
    if (p.strict) {
        delete tramp;
        return out;
    }
    // Host fallback: run with default scheduling so functional tests still work.
    rc = create(&out.tid, nullptr, tramp);
    if (rc == 0) {
        out.started = true;
    } else {
        delete tramp;
        out.error = rc;
    }
    return out;
}

int join(RtThread& t) {
    if (!t.started) return 0;
    t.started = false;
    return pthread_join(t.tid, nullptr);
}

int set_current_thread_rt(int policy, int priority) {
    sched_param sp{};
    sp.sched_priority = priority;
    return pthread_setschedparam(pthread_self(), policy, &sp);
}

int current_effective_priority() {
    int policy = 0;
    sched_param sp{};
    if (pthread_getschedparam(pthread_self(), &policy, &sp) != 0) return -1;
#ifdef __QNXNTO__
    return sp.sched_curpriority; // includes priority inheritance / server boost
#else
    return sp.sched_priority;
#endif
}

int current_assigned_priority() {
    int policy = 0;
    sched_param sp{};
    if (pthread_getschedparam(pthread_self(), &policy, &sp) != 0) return -1;
    return sp.sched_priority;
}

uint64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

} // namespace qp
