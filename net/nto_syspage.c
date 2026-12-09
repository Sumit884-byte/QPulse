// SPDX-License-Identifier: MIT
/*
 * nto_syspage.c - _SYSPAGE_ENTRY hardware detection for the nto_compat Rust
 * shim (Member 2, Feature C).
 *
 * Rust cannot compute the syspage entry offsets: SYSPAGE_ENTRY() resolves them
 * from the system page at runtime and the layout is BSP/version specific. So
 * this thin C file, built with qcc for aarch64-unknown-nto-qnx800, does the
 * syspage access and exposes four flat accessors that nto_compat.rs declares
 * as `extern "C"`.
 *
 * Compiles to nothing off QNX - same convention as middleware/src/wakeup_qnx.cpp.
 *
 * Reference: QNX SDP 8.0 "System Page" chapter (syspage_entry.num_cpu,
 * cpuinfo_entry.name as an index into SYSPAGE_ENTRY(strings), and
 * qtime_entry.cycles_per_sec for ClockCycles()).
 */
#ifdef __QNXNTO__

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/syspage.h>

/* cpuinfo_entry.name is a byte offset into the syspage string table
 * (strings_entry.data), not a char array. */
static const char *qp_cpu_name(void)
{
    struct cpuinfo_entry *ci;
    struct strings_entry *se;

    ci = SYSPAGE_ENTRY(cpuinfo);
    if (ci == NULL || ci->name == 0u) {
        return NULL;
    }
    se = SYSPAGE_ENTRY(strings);
    if (se == NULL) {
        return NULL;
    }
    return &se->data[ci->name];
}

static intptr_t qp_copy(const char *src, char *buf, size_t cap)
{
    size_t n;

    if (src == NULL || buf == NULL || cap == 0u) {
        return -1;
    }
    n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(buf, src, n);
    buf[n] = '\0';
    return (intptr_t)n;
}

uint32_t qp_nto_syspage_cpu_count(void)
{
    return (uint32_t)_syspage_ptr->num_cpu;
}

intptr_t qp_nto_syspage_cpu_name(char *buf, size_t cap)
{
    return qp_copy(qp_cpu_name(), buf, cap);
}

uint32_t qp_nto_syspage_cpu_mhz(void)
{
    struct cpuinfo_entry *ci = SYSPAGE_ENTRY(cpuinfo);

    return (ci != NULL) ? (uint32_t)ci->speed : 0u;
}

uint64_t qp_nto_syspage_cycles_per_sec(void)
{
    struct qtime_entry *qt = SYSPAGE_ENTRY(qtime);

    return (qt != NULL) ? (uint64_t)qt->cycles_per_sec : 0u;
}

#endif /* __QNXNTO__ */
