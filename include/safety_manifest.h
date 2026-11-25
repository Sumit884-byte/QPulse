// SPDX-License-Identifier: MIT
// safety_manifest.h - SPDX header validator + QNX 8.0 Architecture, Isolation &
// Timing Summary (Design Targets) for QPulse QNX SDP 8.0 pipeline.
#ifndef QPULSE_SAFETY_MANIFEST_H
#define QPULSE_SAFETY_MANIFEST_H

#include <stdbool.h>

#ifndef SAFEMAN_MAX_PATH
#define SAFEMAN_MAX_PATH 1024
#endif

#ifdef __cplusplus
extern "C" {
#endif

/*
 * emit_safety_manifest()
 *   Recursively scan source directories for SPDX-License-Identifier tags,
 *   verify contract invariants, and emit a QNX 8.0 Architecture, Isolation &
 *   Timing Summary (Design Targets).
 *
 *   The JSON output is written to out_path and a human-readable summary is
 *   printed to stdout.
 *
 *   scan_dir:  root directory to scan recursively (e.g. the repository root)
 *   out_path:  path to write safety_manifest.json
 *
 *   returns: true on success, false on failure (e.g. scan dir not found)
 */
bool emit_safety_manifest(const char *scan_dir, const char *out_path);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_SAFETY_MANIFEST_H */