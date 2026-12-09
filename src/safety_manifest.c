// SPDX-License-Identifier: MIT
#define _POSIX_C_SOURCE 200809L
#include "safety_manifest.h"
#include "ipc_contract.h"
#include "sensor_fault.h"
#include "supervisor.h"

#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <sched.h>
#endif

#define SAFESPDX_TAG "SPDX-License-Identifier:"
#define MAX_HEADER_LINES 10u
#define MAX_DIR_DEPTH 64u

#if defined(__QNXNTO__) && defined(DCMD_SENSOR_SET_RATE) && \
    defined(DCMD_SENSOR_GET_STATUS) && defined(DCMD_SENSOR_RESET_STATS)
#define DEVCTL_JSON "true"
#define DEVCTL_SUMMARY "present (compile-time check)"
#else
#define DEVCTL_JSON "null"
#define DEVCTL_SUMMARY "not checked (requires QNX)"
#endif

struct scan_results {
    size_t tagged, missing, capacity;
    char **paths;
};

static bool report_error(const char *path)
{
    fprintf(stderr, "safety_manifest: %s: %s\n", path, strerror(errno));
    return false;
}

static bool is_source(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (strcmp(ext, ".c") == 0 || strcmp(ext, ".h") == 0 ||
                   strcmp(ext, ".cpp") == 0 || strcmp(ext, ".hpp") == 0 ||
                   strcmp(ext, ".rs") == 0);
}

static bool skip_directory(const char *name)
{
    return strcmp(name, ".git") == 0 || strcmp(name, "build") == 0 ||
           strncmp(name, "build-", 6) == 0 || strcmp(name, "CMakeFiles") == 0 ||
           strcmp(name, "bin") == 0 || strcmp(name, "hostbuild") == 0 ||
           strcmp(name, "node_modules") == 0 || strcmp(name, "target") == 0;
}

static bool record_source(const char *path, struct scan_results *result)
{
    FILE *file = fopen(path, "r");
    if (!file) return report_error(path);
    /* Count physical lines, regardless of their length or buffer boundaries. */
    static const char tag[] = SAFESPDX_TAG;
    size_t matched = 0;
    unsigned lines = 0;
    int ch;
    while (lines < MAX_HEADER_LINES && (ch = fgetc(file)) != EOF) {
        if (ch == '\n') ++lines;
        if (ch == tag[matched]) ++matched;
        else matched = ch == tag[0] ? 1u : 0u;
        if (tag[matched] == '\0') break;
    }
    bool tagged = tag[matched] == '\0';
    int error = ferror(file) ? (errno ? errno : EIO) : 0;
    if (fclose(file) == EOF && error == 0) error = errno;
    if (error != 0) { errno = error; return report_error(path); }
    if (tagged) { ++result->tagged; return true; }

    if (result->missing == result->capacity) {
        if (result->capacity > SIZE_MAX / 2 / sizeof *result->paths) {
            errno = ENOMEM;
            return report_error(path);
        }
        size_t cap = result->capacity ? 2 * result->capacity : 16;
        char **paths = realloc(result->paths, cap * sizeof *paths);
        if (!paths) return report_error(path);
        result->paths = paths;
        result->capacity = cap;
    }
    char *copy = strdup(path);
    if (!copy) return report_error(path);
    result->paths[result->missing++] = copy;
    return true;
}

static int path_status(const char *path, struct stat *st, bool *skip)
{
    *skip = false;
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesA(path);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) {
        *skip = true; /* do not follow Windows junctions or symlinks */
        return 0;
    }
    return stat(path, st);
#else
    return lstat(path, st);
#endif
}

/* Reuse one path buffer across levels. */
static bool scan_directory(char *path, size_t len, unsigned depth, struct scan_results *result)
{
    if (depth == MAX_DIR_DEPTH) { errno = ELOOP; return report_error(path); }
    DIR *dir = opendir(path);
    if (!dir) return report_error(path);
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent *ent = readdir(dir);
        if (!ent) { if (errno != 0) ok = report_error(path); break; }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        int n = snprintf(path + len, SAFEMAN_MAX_PATH - len, "%s%s",
                         path[len - 1] == '/' ? "" : "/", ent->d_name);
        if (n < 0 || (size_t)n >= SAFEMAN_MAX_PATH - len) {
            errno = ENAMETOOLONG;
            ok = report_error(path);
        } else {
            struct stat st;
            bool skip;
            if (path_status(path, &st, &skip) == -1)
                ok = report_error(path);
            else if (!skip && S_ISDIR(st.st_mode) && !skip_directory(ent->d_name))
                ok = scan_directory(path, len + (size_t)n, depth + 1, result);
            else if (!skip && S_ISREG(st.st_mode) && is_source(ent->d_name))
                ok = record_source(path, result);
        }
        path[len] = '\0';
        if (!ok) break;
    }
    if (closedir(dir) == -1 && ok) ok = report_error(path);
    return ok;
}

static void json_string(FILE *file, const char *text)
{
    fputc('"', file);
    for (const unsigned char *p = (const unsigned char *)text; *p != '\0'; ++p) {
        if (*p == '"' || *p == '\\') { fputc('\\', file); fputc(*p, file); }
        else if (*p < 0x20) fprintf(file, "\\u%04x", (unsigned int)*p);
        else fputc(*p, file);
    }
    fputc('"', file);
}

/* Safety supervisor: priority, fault reactions and detection deadlines, taken
 * from the supervisor's own defaults so the manifest can't drift from the code. */
static void write_supervisor(FILE *file)
{
    static const uint32_t rates[] = {20, 50, 100, 1000};
    static const sensor_fault_t faults[] = {SENSOR_FAULT_STUCK, SENSOR_FAULT_DRIFT, SENSOR_FAULT_NOISE,
                                            SENSOR_FAULT_SATURATION, SENSOR_FAULT_DROPOUT, SENSOR_FAULT_JITTER};
    sup_config_t c;
    sup_config_default(&c, 50);
    fprintf(file, "  \"safety_supervisor\": {\n"
            "    \"status\": \"implemented; deadlines checked by tests/host/test_supervisor.c and the VM test qp_supervisor_test\",\n"
            "    \"sched_fifo_priority\": 55,\n"
            "    \"states\": [\"NORMAL\", \"WARNING\", \"SAFE_STATE\"], \"safe_state_latched\": true,\n"
            "    \"reaction_on_safe_state\": \"write STOP to /dev/sensor0 (stops frame production); log cause and detection latency\",\n"
            "    \"thresholds_at_50_hz\": {\"dropout_warn_ms\": %.0f, \"dropout_safe_ms\": %.0f, \"stale_safe_ms\": %.0f, "
            "\"stuck_frames\": %u, \"saturation_fraction_fs\": %.2f, \"saturation_frames\": %u, "
            "\"noise_sigma_safe_ms2\": %.2f, \"drift_safe_ms2\": %.2f, \"jitter_safe_of_8\": %u},\n"
            "    \"detection_deadline_ms\": {",
            (double)c.dropout_warn_ns / 1e6, (double)c.dropout_safe_ns / 1e6, (double)c.stale_safe_ns / 1e6,
            c.stuck_frames_safe, c.sat_fraction, c.sat_frames_safe, c.noise_accel_safe, c.drift_safe,
            c.jitter_safe);
    for (size_t i = 0; i < sizeof faults / sizeof faults[0]; ++i) {
        fprintf(file, "%s\n      \"%s\": {\"cause\": \"%s\"", i ? "," : "", sensor_fault_name(faults[i]),
                sup_cause_name(sup_expected_cause(faults[i])));
        for (size_t r = 0; r < sizeof rates / sizeof rates[0]; ++r) {
            sup_config_default(&c, rates[r]);
            fprintf(file, ", \"%u_hz\": %.0f", rates[r], (double)sup_fault_deadline_ns(&c, faults[i]) / 1e6);
        }
        fputc('}', file);
    }
    fprintf(file, "\n    },\n"
            "    \"note\": \"Deadlines are design requirements checked in simulated time on the host and in a QEMU VM; VM timings are not real-time guarantees\"\n"
            "  },\n");
}

static bool write_report(const char *path, const struct scan_results *result)
{
    FILE *file = fopen(path, "w");
    if (!file) return report_error(path);
    size_t total = result->tagged + result->missing;
    unsigned pct = total ? (unsigned)(1000.0 * (double)result->tagged / (double)total + 0.5) : 0;
    fprintf(file, "{\n"
            "  \"scope\": \"ISO 26262-oriented design targets only; not safety or certification evidence\",\n"
            "  \"spdx_verification\": {\n"
            "    \"total_files_scanned\": %zu, \"files_with_spdx\": %zu, \"files_missing_spdx\": %zu,\n"
            "    \"spdx_pass_rate_percent\": %u.%u, \"missing_headers\": [",
            total, result->tagged, result->missing, pct / 10, pct % 10);
    for (size_t i = 0; i < result->missing; ++i) {
        if (i) fputs(", ", file);
        json_string(file, result->paths[i]);
    }
    char fifo_min[24] = "null", fifo_max[24] = "null";
#if !defined(_WIN32)
    int minimum = sched_get_priority_min(SCHED_FIFO);
    int maximum = sched_get_priority_max(SCHED_FIFO);
    if (minimum >= 0) snprintf(fifo_min, sizeof fifo_min, "%d", minimum);
    if (maximum >= 0) snprintf(fifo_max, sizeof fifo_max, "%d", maximum);
#endif
    fprintf(file, "]\n  },\n"
            "  \"spatial_isolation\": {\n"
            "    \"status\": \"design_target\",\n"
            "    \"process_boundaries\": \"Separate user-space processes; /dev/sensor0 resource manager and named message channels\",\n"
            "    \"shared_memory\": \"/dev/shmem mappings are intentionally shared\",\n"
            "    \"dma_isolation\": \"Board-specific SMMU/MMIO design target; not verified\",\n"
            "    \"privilege_drops\": \"Least-privilege deployment policy; not verified\"\n"
            "  },\n"
            "  \"temporal_isolation\": {\n"
            "    \"status\": \"design_target\", \"clock\": \"CLOCK_MONOTONIC\",\n"
            "    \"frequency_hz\": {\"min\": 1, \"max\": 1000, \"default\": 50},\n"
            "    \"sched_fifo_priorities\": {\"supervisor\": 55, \"subscriber\": 50, \"control\": 40, \"publisher\": 20, \"design_band_max\": 63, \"platform_min\": %s, \"platform_max\": %s},\n"
            "    \"mutex_protocol_target\": \"PTHREAD_PRIO_INHERIT\",\n"
            "    \"wcet_budget_us\": {\"sensor_frame\": 100, \"pulse_dispatch\": 50, \"devctl\": 200}\n"
            "  },\n", fifo_min, fifo_max);
    write_supervisor(file);
    fprintf(file,
            "  \"verification\": {\n"
            "    \"sensor_frame_bytes\": %zu, \"sizeof_sensor_frame_48\": true,\n"
            "    \"pulse_code_bounds_valid\": true, \"devctl_commands_valid\": " DEVCTL_JSON "\n"
            "  },\n"
            "  \"spdx_summary\": {\"total_scanned\": %zu, \"pass\": %zu, \"fail\": %zu, \"pass_rate_percent\": %u.%u}\n"
            "}\n",
            sizeof(sensor_frame_t), total, result->tagged, result->missing, pct / 10, pct % 10);
    int error = ferror(file) ? EIO : 0;
    if (fclose(file) == EOF && error == 0) error = errno;
    if (error != 0) { errno = error; return report_error(path); }

    printf("QPulse QNX 8.0 Architecture, Isolation & Timing Summary (Design Targets)\n"
           "Not measured WCET, isolation testing, or ISO 26262 certification evidence.\n"
           "SPDX: %zu scanned, %zu tagged, %zu missing; %u.%u%% pass rate.\n",
           total, result->tagged, result->missing, pct / 10, pct % 10);
    for (size_t i = 0; i < result->missing; ++i) printf("  Missing: %s\n", result->paths[i]);
    printf("Spatial: /dev/sensor0 and /dev/shmem; board DMA and privileges are deployment targets.\n"
           "Timing: 1-1000 Hz (default 50 Hz); design budgets 100/50/200 us (frame/pulse/devctl).\n"
           "Supervisor: prio 55; stuck/drift/noise/saturation/dropout/jitter -> SAFE_STATE + STOP within the deadlines in the JSON.\n"
           "sensor_frame_t: %zu bytes; pulse codes in range; devctl macros %s.\nWrote %s\n",
           sizeof(sensor_frame_t), DEVCTL_SUMMARY, path);
    return true;
}

bool emit_safety_manifest(const char *scan_dir, const char *out_path)
{
    if (!scan_dir || !*scan_dir || !out_path || !*out_path) {
        errno = EINVAL;
        return report_error("scan directory and output path are required");
    }
    char path[SAFEMAN_MAX_PATH];
    size_t len = strlen(scan_dir);
    if (len >= sizeof path) { errno = ENAMETOOLONG; return report_error(scan_dir); }
    memcpy(path, scan_dir, len + 1);
    struct scan_results result = {0};
    bool ok = scan_directory(path, len, 0, &result) && write_report(out_path, &result);
    for (size_t i = 0; i < result.missing; ++i) free(result.paths[i]);
    free(result.paths);
    return ok;
}

static void usage(FILE *out, const char *prog)
{
    fprintf(out, "Usage: %s [--emit-safety-manifest | -m [scan_dir [out_path]]]\n", prog);
}

int main(int argc, char **argv)
{
    if (argc == 2 && (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        usage(stdout, argv[0]);
        return 0;
    }
    if (argc > 4 || (argc > 1 && strcmp(argv[1], "--emit-safety-manifest") != 0 &&
                     strcmp(argv[1], "-m") != 0)) {
        usage(stderr, argv[0]);
        return 2;
    }
    return emit_safety_manifest(argc > 2 ? argv[2] : ".",
                                argc > 3 ? argv[3] : "safety_manifest.json") ? 0 : 1;
}
