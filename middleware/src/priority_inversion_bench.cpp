// SPDX-License-Identifier: MIT
// priority_inversion_bench.cpp - Priority-inversion / priority-inheritance
// micro-benchmark.
//
// Engineer 1 gap: "Measure worst-case inversion (<300 us) with prio-40 reader
// / prio-51 writer."
// Engineer 2 gap: "micro-bench that locks pthread_mutex_t while a prio-40
// thread runs; measure inversion <= 3 pulses."
//
// Scenario:
//   H (prio 51) needs a mutex held by L (prio 10). Without priority
//   inheritance, M (prio 40) preempts L, so H is blocked for the duration of
//   M's critical section -> unbounded inversion.
//   With PTHREAD_PRIO_INHERIT, L temporarily boosts to H's priority, so M
//   cannot preempt -> bounded inversion.
//
// Build (host): g++ -std=c++17 -lpthread priority_inversion_bench.cpp
//
// Run: ./priority_inversion_bench [inversion_us]
//   With inheritance: inversion stays small (< ~1 ms on host).
//   Without inheritance: inversion is large (M's whole critical section).
#include <atomic>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static uint64_t now_ns() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

static pthread_mutex_t g_mutex;
static std::atomic<uint64_t> g_inversion_ns{0};
static std::atomic<bool> g_stop{false};
static std::atomic<bool> g_held{false};

// Low-priority thread: holds the mutex for a long critical section.
static void* low_fn(void*) {
    while (!g_stop.load(std::memory_order_relaxed)) {
        pthread_mutex_lock(&g_mutex);
        g_held.store(true, std::memory_order_release);
        // Long-ish critical section so a mid thread can preempt.
        usleep(2000); // 2 ms
        g_held.store(false, std::memory_order_release);
        pthread_mutex_unlock(&g_mutex);
        usleep(5000);
    }
    return nullptr;
}

// High-priority thread: tries to lock the mutex, measures wait time.
static void* high_fn(void*) {
    while (!g_stop.load(std::memory_order_relaxed)) {
        uint64_t t0 = now_ns();
        pthread_mutex_lock(&g_mutex);
        uint64_t t1 = now_ns();
        uint64_t inv = t1 - t0;
        uint64_t cur = g_inversion_ns.load(std::memory_order_relaxed);
        while (inv > cur &&
               !g_inversion_ns.compare_exchange_weak(cur, inv,
                                                     std::memory_order_relaxed,
                                                     std::memory_order_relaxed)) {}
        pthread_mutex_unlock(&g_mutex);
        usleep(1000);
    }
    return nullptr;
}

// Medium-priority thread: CPU hog that preempts the low thread.
static void* mid_fn(void*) {
    while (!g_stop.load(std::memory_order_relaxed)) {
        const uint64_t end = now_ns() + 3000000ull; // 3 ms burn
        while (now_ns() < end) {}
        usleep(1000);
    }
    return nullptr;
}

int main(int argc, char** argv) {
    int inversion_us = 300;
    if (argc > 1) inversion_us = std::atoi(argv[1]);

    // Use priority inheritance so inversion is bounded.
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&g_mutex, &attr);

    pthread_t low, high, mid;
    struct sched_param sp;
    int rt_applied = 0;

    // Low thread prio 10.
    pthread_create(&low, nullptr, low_fn, nullptr);
    sp.sched_priority = 10;
    if (pthread_setschedparam(low, SCHED_FIFO, &sp) == 0) rt_applied++;

    // High thread prio 51.
    pthread_create(&high, nullptr, high_fn, nullptr);
    sp.sched_priority = 51;
    if (pthread_setschedparam(high, SCHED_FIFO, &sp) == 0) rt_applied++;

    // Mid thread prio 40.
    pthread_create(&mid, nullptr, mid_fn, nullptr);
    sp.sched_priority = 40;
    if (pthread_setschedparam(mid, SCHED_FIFO, &sp) == 0) rt_applied++;

    if (rt_applied == 0) {
        printf("priority inversion bench: SKIPPED (RT scheduling not applied on this platform)\n");
        return 0;
    }

    // Run for 1 second.
    usleep(1000000);
    g_stop.store(true, std::memory_order_release);

    pthread_join(low, nullptr);
    pthread_join(high, nullptr);
    pthread_join(mid, nullptr);

    uint64_t inv = g_inversion_ns.load();
    printf("max priority inversion: %.1f us (threshold %d us)\n",
                inv / 1e3, inversion_us);
    printf("priority inversion bench: %s\n",
                inv <= uint64_t(inversion_us) * 1000ull ? "PASS" : "FAIL (unbounded)");
    return inv <= uint64_t(inversion_us) * 1000ull ? 0 : 1;
}
