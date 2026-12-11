// SPDX-License-Identifier: MIT
// rt.hpp - real-time thread helpers (Engineer 3).
//
// Encodes the QNX SDP 8.0 rules we verified:
//  * New threads default to PTHREAD_INHERIT_SCHED, so policy/priority set on
//    the attr are ignored unless we set PTHREAD_EXPLICIT_SCHED.
//  * Priorities above the unprivileged max (63 by default, procnto -P) need
//    PROCMGR_AID_PRIORITY; 254/255 are kernel interrupt threads.
//  * sched_param::sched_curpriority is the effective (possibly inherited)
//    priority; sched_priority is only the assigned one.
#pragma once

#include <pthread.h>
#include <sched.h>

#include <cstdint>
#include <functional>
#include <string>

namespace qp {

struct RtParams {
    std::string name;          // shown in tracelogger / pidin
    int policy = SCHED_FIFO;   // SCHED_FIFO or SCHED_RR
    int priority = 10;
    int cpu = -1;              // >=0 pins the thread to this CPU (QNX runmask)
    // strict: fail if RT scheduling can't be applied. Defaults to true on QNX
    // (a silent fallback would invalidate every timing claim) and false on
    // non-QNX builds so the functional tests can run off-target.
#ifdef __QNXNTO__
    bool strict = true;
#else
    bool strict = false;
#endif
};

struct RtThread {
    pthread_t tid{};
    bool started = false;
    bool rt_applied = false; // false => running with default scheduling
    int error = 0;           // errno-style code of the last failure
    std::string error_msg;
};

// Highest priority this process may use without extra abilities.
int max_unprivileged_priority();

// Returns "" if params are usable, otherwise a human-readable reason.
std::string validate(const RtParams& p);

// QNX: ask procmgr for PROCMGR_AID_PRIORITY (needed only above 63).
// Returns 0 or an errno value. Host: no-op, returns 0.
int request_priority_ability();

// Starts fn on a new thread with explicit RT scheduling. Join with join().
RtThread start_rt_thread(const RtParams& p, std::function<void()> fn);
int join(RtThread& t);

// Apply RT scheduling to the calling thread (e.g. main) BEFORE it creates
// other threads, so threads it spawns inherit it.
int set_current_thread_rt(int policy, int priority);

// Effective priority the scheduler is using right now for the calling thread
// (QNX: sched_curpriority, includes inheritance/boosts).
int current_effective_priority();
// Assigned (base) priority of the calling thread.
int current_assigned_priority();

// Monotonic clock in ns (shared time base with E4's harness).
uint64_t now_ns();

} // namespace qp
