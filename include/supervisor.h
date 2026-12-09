// SPDX-License-Identifier: MIT
/*
 * supervisor.h - safety supervisor for the /dev/sensor0 IMU stream.
 *
 * Pure decision logic: no I/O, no clocks, no threads. The caller feeds it
 * every frame (with the frame's capture time and the time it arrived) and
 * calls sup_on_tick() when no frame arrived in time. That keeps the logic
 * testable on any host with simulated time (tests/host/test_supervisor.c)
 * and identical to what runs on QNX (src/supervisor.c,
 * tests/qnx/supervisor_test.c).
 *
 * States: NORMAL -> WARNING -> SAFE_STATE. WARNING clears by itself when the
 * condition goes away; SAFE_STATE is latched until sup_reset(), because a
 * safe state that undoes itself is not a safe state.
 *
 * Every threshold below comes from docs/sensor-faults.md, where each number
 * is derived and its source named. Change the doc and this table together.
 */
#ifndef QPULSE_SUPERVISOR_H
#define QPULSE_SUPERVISOR_H

#include <stdint.h>

#include "ipc_contract.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum sup_state {
    SUP_NORMAL = 0,
    SUP_WARNING = 1,
    SUP_SAFE_STATE = 2,
} sup_state_t;

/* Which check raised the current (or latched) state. */
typedef enum sup_cause {
    SUP_CAUSE_NONE = 0,
    SUP_CAUSE_DROPOUT,    /* no new frame within the deadline        */
    SUP_CAUSE_STALE,      /* frame too old on arrival, or repeated   */
    SUP_CAUSE_SEQ_GAP,    /* frames lost between producer and us     */
    SUP_CAUSE_STUCK,      /* bit-identical output                    */
    SUP_CAUSE_SATURATION, /* output at full scale                    */
    SUP_CAUSE_NOISE,      /* variance far above the noise floor      */
    SUP_CAUSE_DRIFT,      /* |a| moved away from its calibrated value */
    SUP_CAUSE_JITTER,     /* frame spacing far from the period       */
    SUP_CAUSE_COUNT
} sup_cause_t;

#define SUP_NOISE_WINDOW_MAX 64
#define SUP_JITTER_HISTORY   8

typedef struct sup_config {
    uint32_t rate_hz;           /* nominal sample rate (1..1000)                         */
    uint64_t period_ns;         /* derived: 1e9 / rate_hz                                */
    /* dropout / freshness */
    uint64_t dropout_warn_ns;   /* no frame for this long -> WARNING                     */
    uint64_t dropout_safe_ns;   /* no frame for this long -> SAFE_STATE                  */
    uint64_t stale_safe_ns;     /* frame older than this on arrival -> SAFE_STATE        */
    uint32_t stale_frames_safe; /* this many repeated/old frames in a row -> SAFE_STATE  */
    /* sequence gaps */
    uint32_t gap_frames_safe;   /* frames lost within one second -> SAFE_STATE           */
    /* stuck output */
    uint32_t stuck_frames_safe; /* identical frames in a row -> SAFE_STATE               */
    uint64_t stuck_min_ns;      /* ...and the identical run lasted at least this long    */
    /* saturation */
    double   accel_fs;          /* m/s^2 full scale                                      */
    double   gyro_fs;           /* rad/s full scale                                      */
    double   sat_fraction;      /* |x| >= sat_fraction * FS counts as saturated          */
    uint32_t sat_frames_safe;   /* saturated frames in a row -> SAFE_STATE               */
    /* noise burst */
    uint32_t noise_window;      /* frames in the rolling variance window                 */
    double   noise_accel_warn;  /* rolling sigma (m/s^2), any accel axis -> WARNING      */
    double   noise_accel_safe;  /* rolling sigma (m/s^2), any accel axis -> SAFE_STATE   */
    double   noise_gyro_safe;   /* rolling sigma (rad/s), any gyro axis -> SAFE_STATE    */
    /* bias drift */
    uint64_t calib_ns;          /* learn the reference |a| over this long at start       */
    double   drift_tau_s;       /* low-pass time constant for |a|                        */
    double   drift_warn;        /* | lowpass |a| - reference | (m/s^2) -> WARNING        */
    double   drift_safe;        /* ... -> SAFE_STATE                                     */
    /* timing jitter */
    double   jitter_tol;        /* | dt - T | > jitter_tol * T is a jitter event          */
    uint32_t jitter_warn;       /* events in the last SUP_JITTER_HISTORY frames          */
    uint32_t jitter_safe;
} sup_config_t;

typedef struct sup {
    sup_config_t cfg;
    sup_state_t  state;
    sup_cause_t  cause;          /* cause of `state` (first cause for SAFE_STATE) */
    uint64_t     safe_at_ns;     /* arrival-clock time SAFE_STATE was entered     */
    uint64_t     last_good_ns;   /* arrival time of the last frame with no alarm  */

    int          have_frame;
    uint64_t     last_seq;
    uint64_t     last_frame_ns;  /* capture time of the previous frame            */
    uint64_t     last_arrival_ns;
    uint64_t     start_ns;       /* arrival time of the first frame               */
    sensor_frame_t prev;

    uint32_t     stale_run;
    uint64_t     gap_window_start_ns;
    uint32_t     gap_frames;
    uint32_t     stuck_run;
    uint64_t     stuck_since_ns;
    uint32_t     sat_run;

    float        win[6][SUP_NOISE_WINDOW_MAX]; /* accel xyz, gyro xyz */
    uint32_t     win_len, win_pos;

    double       calib_sum;
    uint32_t     calib_n;
    int          calibrated;
    double       ref_norm;
    double       lp_norm;

    uint16_t     jitter_bits;    /* 1 = jitter event, newest in bit 0 */
    uint32_t     jitter_n;       /* intervals seen (saturates at history size) */

    uint64_t     frames;
    uint32_t     transitions;    /* state changes, for logs and tests */
} sup_t;

/* Thresholds from docs/sensor-faults.md for a stream at rate_hz (clamped to 1..1000). */
void sup_config_default(sup_config_t *cfg, uint32_t rate_hz);

void sup_init(sup_t *s, const sup_config_t *cfg);
/* Back to NORMAL, forget history (needs a fresh calibration). */
void sup_reset(sup_t *s);

/* One frame. frame_ns: capture time (the frame's own timestamp, in ns);
 * arrival_ns: when the supervisor got it. Both on the same monotonic clock.
 * Returns the new state. */
sup_state_t sup_on_frame(sup_t *s, const sensor_frame_t *f, uint64_t frame_ns, uint64_t arrival_ns);

/* No frame arrived; now_ns is the current time. Checks dropout. Returns the state. */
sup_state_t sup_on_tick(sup_t *s, uint64_t now_ns);

/* Latest time at which sup_on_tick() must run if no frame arrives, so a
 * dropout is caught on time. UINT64_MAX before the first frame. */
uint64_t sup_next_deadline_ns(const sup_t *s);

/* Detection deadline for a fault: time from onset by which SAFE_STATE must be
 * reached (docs/sensor-faults.md, column "Deadline"). 0 for SENSOR_FAULT_NONE. */
uint64_t sup_fault_deadline_ns(const sup_config_t *cfg, sensor_fault_t fault);
/* The cause the supervisor should report for each injected fault. */
sup_cause_t sup_expected_cause(sensor_fault_t fault);

const char *sup_state_name(sup_state_t s);
const char *sup_cause_name(sup_cause_t c);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_SUPERVISOR_H */
