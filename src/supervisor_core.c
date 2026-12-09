// SPDX-License-Identifier: MIT
/* supervisor_core.c - safety supervisor decision logic. See supervisor.h and
 * docs/sensor-faults.md (every threshold here is derived there). */
#include "supervisor.h"
#include "imu_model.h"

#include <math.h>
#include <string.h>

#define MS(x) ((uint64_t)(x) * UINT64_C(1000000))

static uint64_t max_u64(uint64_t a, uint64_t b) { return a > b ? a : b; }

void sup_config_default(sup_config_t *c, uint32_t rate_hz)
{
    if (rate_hz < 1) rate_hz = 1;
    if (rate_hz > 1000) rate_hz = 1000;
    memset(c, 0, sizeof *c);
    c->rate_hz = rate_hz;
    c->period_ns = UINT64_C(1000000000) / rate_hz;
    const uint64_t T = c->period_ns;

    c->dropout_warn_ns = max_u64(4 * T, MS(30));
    c->dropout_safe_ns = max_u64(6 * T, MS(60));
    c->stale_safe_ns = max_u64(5 * T, MS(100));
    c->stale_frames_safe = 3;

    c->gap_frames_safe = rate_hz / 10 > 5 ? rate_hz / 10 : 5;

    c->stuck_frames_safe = 3;
    c->stuck_min_ns = MS(50);

    c->accel_fs = IMU_ACCEL_FS_MS2;
    c->gyro_fs = IMU_GYRO_FS_RADS;
    c->sat_fraction = 0.98;
    c->sat_frames_safe = 3;

    uint32_t w = (uint32_t)(0.16 * rate_hz + 0.5);
    c->noise_window = w < 8 ? 8 : (w > SUP_NOISE_WINDOW_MAX ? SUP_NOISE_WINDOW_MAX : w);
    c->noise_accel_warn = 0.5;
    c->noise_accel_safe = 1.0;
    c->noise_gyro_safe = 0.2;

    c->calib_ns = MS(1000);
    c->drift_tau_s = 0.5;
    c->drift_warn = 0.3;
    c->drift_safe = 0.6;

    c->jitter_tol = 0.5;
    c->jitter_warn = 2;
    c->jitter_safe = 4;
}

void sup_init(sup_t *s, const sup_config_t *cfg)
{
    memset(s, 0, sizeof *s);
    s->cfg = *cfg;
    s->state = SUP_NORMAL;
    s->cause = SUP_CAUSE_NONE;
}

void sup_reset(sup_t *s)
{
    const sup_config_t cfg = s->cfg;
    sup_init(s, &cfg);
}

/* ---------------------------------------------------------------- helpers */

typedef struct {
    sup_state_t level;
    sup_cause_t cause;
} verdict_t;

/* Keep the highest level; for equal levels keep the first cause (check order
 * = precedence, see docs/sensor-faults.md "Cause precedence"). */
static void raise_level(verdict_t *v, sup_state_t level, sup_cause_t cause)
{
    if (level > v->level) {
        v->level = level;
        v->cause = cause;
    }
}

static void apply(sup_t *s, const verdict_t *v, uint64_t now_ns)
{
    if (s->state == SUP_SAFE_STATE)
        return; /* latched */
    sup_state_t next = v->level;
    sup_cause_t cause = v->level == SUP_NORMAL ? SUP_CAUSE_NONE : v->cause;
    if (next != s->state || cause != s->cause)
        s->transitions++;
    s->state = next;
    s->cause = cause;
    if (next == SUP_SAFE_STATE)
        s->safe_at_ns = now_ns;
}

static void dropout_check(const sup_t *s, uint64_t now_ns, verdict_t *v)
{
    if (!s->have_frame || now_ns < s->last_arrival_ns)
        return;
    const uint64_t silent = now_ns - s->last_arrival_ns;
    if (silent >= s->cfg.dropout_safe_ns)
        raise_level(v, SUP_SAFE_STATE, SUP_CAUSE_DROPOUT);
    else if (silent >= s->cfg.dropout_warn_ns)
        raise_level(v, SUP_WARNING, SUP_CAUSE_DROPOUT);
}

static int is_saturated(const sup_config_t *c, const sensor_frame_t *f)
{
    for (int i = 0; i < 3; i++) {
        if (fabs((double)f->accel_xyz[i]) >= c->sat_fraction * c->accel_fs) return 1;
        if (fabs((double)f->gyro_xyz[i]) >= c->sat_fraction * c->gyro_fs) return 1;
    }
    return 0;
}

static int same_output(const sensor_frame_t *a, const sensor_frame_t *b)
{
    return memcmp(a->accel_xyz, b->accel_xyz, sizeof a->accel_xyz) == 0 &&
           memcmp(a->gyro_xyz, b->gyro_xyz, sizeof a->gyro_xyz) == 0 &&
           memcmp(&a->temperature_c, &b->temperature_c, sizeof a->temperature_c) == 0;
}

/* Noise estimate per axis: sigma of first differences / sqrt(2). Differencing
 * removes slow drift and gravity, so only fast variance (EMI) is measured; for
 * white noise std(x[k] - x[k-1]) = sqrt(2) * sigma. */
static void noise_sigma(const sup_t *s, double out[6])
{
    const uint32_t n = s->win_len;
    for (int a = 0; a < 6; a++) {
        double sum = 0.0, sq = 0.0;
        for (uint32_t i = 0; i < n; i++) {
            const double d = s->win[a][i];
            sum += d;
            sq += d * d;
        }
        const double mean = sum / n;
        double var = sq / n - mean * mean;
        if (var < 0.0) var = 0.0;
        out[a] = sqrt(var) / sqrt(2.0);
    }
}

static unsigned popcount16(uint16_t v)
{
    unsigned c = 0;
    for (; v; v &= (uint16_t)(v - 1)) c++;
    return c;
}

static double accel_norm(const sensor_frame_t *f)
{
    const double x = f->accel_xyz[0], y = f->accel_xyz[1], z = f->accel_xyz[2];
    return sqrt(x * x + y * y + z * z);
}

/* ------------------------------------------------------------------ frame */

sup_state_t sup_on_frame(sup_t *s, const sensor_frame_t *f, uint64_t frame_ns, uint64_t arrival_ns)
{
    const sup_config_t *c = &s->cfg;
    verdict_t v = {SUP_NORMAL, SUP_CAUSE_NONE};

    s->frames++;
    if (!s->have_frame) {
        s->have_frame = 1;
        s->start_ns = arrival_ns;
        s->last_seq = f->sequence_id;
        s->last_frame_ns = frame_ns;
        s->last_arrival_ns = arrival_ns;
        s->last_good_ns = arrival_ns;
        s->gap_window_start_ns = arrival_ns;
        s->prev = *f;
        if (is_saturated(c, f)) {
            s->sat_run = 1;
            raise_level(&v, SUP_WARNING, SUP_CAUSE_SATURATION);
        }
        apply(s, &v, arrival_ns);
        return s->state;
    }

    /* 1. Dropout: a frame that arrives after a long silence still proves the silence. */
    dropout_check(s, arrival_ns, &v);

    /* 2. Freshness: repeated / out-of-order sequence ids, or too old on arrival. */
    const int repeated = f->sequence_id <= s->last_seq;
    const int too_old = arrival_ns > frame_ns && arrival_ns - frame_ns > c->stale_safe_ns;
    if (repeated || too_old) {
        s->stale_run++;
        raise_level(&v, s->stale_run >= c->stale_frames_safe ? SUP_SAFE_STATE : SUP_WARNING,
                    SUP_CAUSE_STALE);
    } else {
        s->stale_run = 0;
    }
    if (repeated) {
        /* No new information: don't let a replayed frame feed the signal checks. */
        s->last_arrival_ns = arrival_ns;
        apply(s, &v, arrival_ns);
        return s->state;
    }

    /* 3. Sequence gaps: frames the producer made that we never saw. */
    const uint64_t missed = f->sequence_id - s->last_seq - 1;
    if (arrival_ns - s->gap_window_start_ns >= MS(1000)) {
        s->gap_window_start_ns = arrival_ns;
        s->gap_frames = 0;
    }
    if (missed > 0) {
        s->gap_frames += missed > UINT32_MAX - s->gap_frames ? UINT32_MAX - s->gap_frames : (uint32_t)missed;
        raise_level(&v, s->gap_frames >= c->gap_frames_safe ? SUP_SAFE_STATE : SUP_WARNING,
                    SUP_CAUSE_SEQ_GAP);
    }

    /* 4. Saturation: output at the converter's rail. */
    const int saturated = is_saturated(c, f);
    if (saturated) {
        s->sat_run++;
        raise_level(&v, s->sat_run >= c->sat_frames_safe ? SUP_SAFE_STATE : SUP_WARNING,
                    SUP_CAUSE_SATURATION);
    } else {
        s->sat_run = 0;
    }

    /* 5. Stuck output: every axis bit-identical to the previous frame. With the
     * datasheet noise floor (~27 LSB sigma on accel) that never happens twice. */
    if (same_output(f, &s->prev)) {
        if (s->stuck_run == 0)
            s->stuck_since_ns = s->last_frame_ns;
        s->stuck_run++;
        const int long_enough = frame_ns >= s->stuck_since_ns &&
                                frame_ns - s->stuck_since_ns >= c->stuck_min_ns;
        raise_level(&v, s->stuck_run >= c->stuck_frames_safe && long_enough ? SUP_SAFE_STATE
                                                                            : SUP_WARNING,
                    SUP_CAUSE_STUCK);
    } else {
        s->stuck_run = 0;
    }

    /* 6. Noise burst: rolling sigma of first differences. Saturated frames are
     * left out: the jump to the rail is saturation, not noise. */
    double sigma[6] = {0};
    int noisy = 0;
    if (!saturated) {
        const float d[6] = {
            f->accel_xyz[0] - s->prev.accel_xyz[0], f->accel_xyz[1] - s->prev.accel_xyz[1],
            f->accel_xyz[2] - s->prev.accel_xyz[2], f->gyro_xyz[0] - s->prev.gyro_xyz[0],
            f->gyro_xyz[1] - s->prev.gyro_xyz[1],   f->gyro_xyz[2] - s->prev.gyro_xyz[2],
        };
        for (int a = 0; a < 6; a++)
            s->win[a][s->win_pos] = d[a];
        s->win_pos = (s->win_pos + 1) % c->noise_window;
        if (s->win_len < c->noise_window)
            s->win_len++;
        if (s->win_len == c->noise_window) {
            noise_sigma(s, sigma);
            sup_state_t lvl = SUP_NORMAL;
            for (int a = 0; a < 3; a++) {
                if (sigma[a] >= c->noise_accel_safe) lvl = SUP_SAFE_STATE;
                else if (sigma[a] >= c->noise_accel_warn && lvl < SUP_WARNING) lvl = SUP_WARNING;
            }
            for (int a = 3; a < 6; a++)
                if (sigma[a] >= c->noise_gyro_safe) lvl = SUP_SAFE_STATE;
            if (lvl != SUP_NORMAL) {
                noisy = 1;
                raise_level(&v, lvl, SUP_CAUSE_NOISE);
            }
        }
    }

    /* 7. Bias drift: low-pass |a| against the value learned during calibration.
     * Only plausible frames (not saturated, not noisy) feed the statistics. */
    if (!saturated && !noisy && s->stuck_run == 0) {
        const double norm = accel_norm(f);
        if (!s->calibrated) {
            s->calib_sum += norm;
            s->calib_n++;
            if (arrival_ns - s->start_ns >= c->calib_ns && s->calib_n >= 8) {
                s->ref_norm = s->calib_sum / s->calib_n;
                s->lp_norm = s->ref_norm;
                s->calibrated = 1;
            }
        } else {
            const double dt = frame_ns > s->last_frame_ns ? (double)(frame_ns - s->last_frame_ns) * 1e-9
                                                          : (double)c->period_ns * 1e-9;
            const double alpha = 1.0 - exp(-dt / c->drift_tau_s);
            s->lp_norm += alpha * (norm - s->lp_norm);
        }
    }
    if (s->calibrated) {
        const double dev = fabs(s->lp_norm - s->ref_norm);
        if (dev >= c->drift_safe) raise_level(&v, SUP_SAFE_STATE, SUP_CAUSE_DRIFT);
        else if (dev >= c->drift_warn) raise_level(&v, SUP_WARNING, SUP_CAUSE_DRIFT);
    }

    /* 8. Timing jitter: capture-time spacing against the period (gaps already
     * explain missing frames, so expect (missed + 1) periods). */
    if (frame_ns > s->last_frame_ns) {
        const double dt = (double)(frame_ns - s->last_frame_ns);
        const double expect = (double)c->period_ns * (double)(missed + 1);
        const int event = fabs(dt - expect) > c->jitter_tol * (double)c->period_ns;
        s->jitter_bits = (uint16_t)(((s->jitter_bits << 1) | (event ? 1u : 0u)) &
                                    ((1u << SUP_JITTER_HISTORY) - 1u));
        if (s->jitter_n < SUP_JITTER_HISTORY) s->jitter_n++;
        const unsigned events = popcount16(s->jitter_bits);
        if (events >= c->jitter_safe) raise_level(&v, SUP_SAFE_STATE, SUP_CAUSE_JITTER);
        else if (events >= c->jitter_warn) raise_level(&v, SUP_WARNING, SUP_CAUSE_JITTER);
    }

    s->last_seq = f->sequence_id;
    s->last_frame_ns = frame_ns;
    s->last_arrival_ns = arrival_ns;
    s->prev = *f;
    if (v.level == SUP_NORMAL)
        s->last_good_ns = arrival_ns;
    apply(s, &v, arrival_ns);
    return s->state;
}

sup_state_t sup_on_tick(sup_t *s, uint64_t now_ns)
{
    verdict_t v = {SUP_NORMAL, SUP_CAUSE_NONE};
    dropout_check(s, now_ns, &v);
    /* Silence only grows between frames, so a tick can only escalate; it never
     * clears a warning raised by a frame. */
    if (v.level > s->state)
        apply(s, &v, now_ns);
    return s->state;
}

uint64_t sup_next_deadline_ns(const sup_t *s)
{
    if (!s->have_frame)
        return UINT64_MAX;
    const uint64_t d = s->state == SUP_NORMAL ? s->cfg.dropout_warn_ns : s->cfg.dropout_safe_ns;
    return s->last_arrival_ns + d;
}

/* Deadline = worst-case detection time for the fault (derived in
 * docs/sensor-faults.md) + a scheduling margin of max(2 periods, 20 ms). */
uint64_t sup_fault_deadline_ns(const sup_config_t *c, sensor_fault_t fault)
{
    const uint64_t T = c->period_ns;
    const uint64_t margin = max_u64(2 * T, MS(20));
    switch (fault) {
    case SENSOR_FAULT_STUCK:
        return max_u64((c->stuck_frames_safe + 1) * T, c->stuck_min_ns + 2 * T) + margin;
    case SENSOR_FAULT_SATURATION:
        return (c->sat_frames_safe + 1) * T + margin;
    case SENSOR_FAULT_NOISE:
        return (c->noise_window / 2 + 2) * T + margin;
    case SENSOR_FAULT_DROPOUT:
        return c->dropout_safe_ns + margin;
    case SENSOR_FAULT_DRIFT:
        return MS(1200) + margin;
    case SENSOR_FAULT_JITTER:
        return max_u64(MS(1000), 60 * T) + margin;
    case SENSOR_FAULT_NONE:
    default:
        return 0;
    }
}

sup_cause_t sup_expected_cause(sensor_fault_t fault)
{
    switch (fault) {
    case SENSOR_FAULT_STUCK: return SUP_CAUSE_STUCK;
    case SENSOR_FAULT_DRIFT: return SUP_CAUSE_DRIFT;
    case SENSOR_FAULT_NOISE: return SUP_CAUSE_NOISE;
    case SENSOR_FAULT_SATURATION: return SUP_CAUSE_SATURATION;
    case SENSOR_FAULT_DROPOUT: return SUP_CAUSE_DROPOUT;
    case SENSOR_FAULT_JITTER: return SUP_CAUSE_JITTER;
    case SENSOR_FAULT_NONE:
    default: return SUP_CAUSE_NONE;
    }
}

const char *sup_state_name(sup_state_t st)
{
    switch (st) {
    case SUP_NORMAL: return "NORMAL";
    case SUP_WARNING: return "WARNING";
    case SUP_SAFE_STATE: return "SAFE_STATE";
    default: return "UNKNOWN";
    }
}

const char *sup_cause_name(sup_cause_t c)
{
    static const char *const names[SUP_CAUSE_COUNT] = {
        "none", "dropout", "stale", "seq_gap", "stuck", "saturation", "noise", "drift", "jitter",
    };
    return (int)c >= 0 && c < SUP_CAUSE_COUNT ? names[c] : "unknown";
}
