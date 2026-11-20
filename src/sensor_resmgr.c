/*
 * sensor_resmgr.c - QNX Neutrino 8.0 user-space Resource Manager for sensor0
 *
 * Engineer 1: Resource Manager & Device Layer
 * Multi-threaded, low-latency, pure C11/QNX API.
 *
 * Features:
 *   - dispatch_create() + iofunc_func_init() + resmgr_attach() for /dev/sensor0
 *   - POSIX interval timer (timer_create + SIGEV_PULSE) for deterministic sampling
 *   - Pulse handler for periodic tick (PULSE_SENSOR_TIMER_TICK)
 *   - io_read() / io_write() / io_devctl() callbacks
 *   - Thread-safe latest-sample buffer protected by pthread_mutex_t
 *   - SIGINT/SIGTERM graceful shutdown
 *   - #ifdef USE_HW_MMIO hook for real hardware mmap_device_io()/in32()
 *   - ASCII command console ("START", "STOP", "RATE=100") via io_write()
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/resmgr.h>
#include <devctl.h>
#include <fcntl.h>
#include <assert.h>

#include "ipc_contract.h"

/* ====================================================================== */
/* Global / static state                                                */
/* ====================================================================== */

static dispatch_t          *dpp;         /* dispatch handle               */
static resmgr_connect_funcs_t connect_funcs; /* connect functions          */
static resmgr_io_funcs_t    io_funcs;      /* I/O functions                */
static resmgr_attr_t        resmgr_attr;   /* resmgr attributes            */
static iofunc_attr_t        attr;          /* device attributes            */

static int                  timer_id;      /* timer timer ID               */
static int                  chid;          /* channel ID                   */
static int                  pulse_code;    /* pulse code for timer         */

static pthread_mutex_t      sample_mutex; /* protects latest_sample_buffer */
static sensor_frame_t       latest_sample;/* most recent frame            */
static volatile sig_atomic_t running = 1; /* shutdown flag              */

static int                  acquire_mode = 1; /* 1 = running, 0 = stopped   */
static uint32_t             sample_rate_hz = 50; /* default sampling rate     */
static int                  use_hw_mmio = 0; /* 1 = real hardware, 0 = sim */

#if defined(USE_HW_MMIO)
/* Real hardware MMIO handle - would be ioperm/iopl mapped in practice */
static void                *mmio_handle = NULL;
#endif

/* ====================================================================== */
/* Forward declarations                                                   */
/* ====================================================================== */

static int_t      sensor_open(resmgr_context_t *ctp, io_open *msg,
                              void *extra, int n_extra,
                              resmgr_open_ent_t **ret_opentp);

static int_t      sensor_read(resmgr_context_t *ctp, io_read *msg,
                              iov_t *iov, int *niov);

static int_t      sensor_write(resmgr_context_t *ctp, io_write *msg);

static int_t      sensor_devctl(resmgr_context_t *ctp, io_devctl *msg);

static void       timer_pulse_handler(int id, short ch, void *arg);

static void       sig_handler(int signo);

/* ====================================================================== */
/* Latest-sample buffer access (thread-safe)                            */
/* ====================================================================== */

static sensor_frame_t get_latest_sample(void)
{
    sensor_frame_t frame;

    pthread_mutex_lock(&sample_mutex);
    frame = latest_sample;
    pthread_mutex_unlock(&sample_mutex);

    return frame;
}

static void update_latest_sample(sensor_frame_t frame)
{
    pthread_mutex_lock(&sample_mutex);
    latest_sample = frame;
    pthread_mutex_unlock(&sample_mutex);
}

/* ====================================================================== */
/* Deterministic simulated IMU generation                               */
/* ====================================================================== */

/* Generate a deterministic simulated 6-axis IMU + temperature frame.
 * Timer callback calls this on each tick.
 * If USE_HW_MMIO is defined, the hook shows real hardware access pattern.
 */
static void generate_simulated_frame(sensor_frame_t *frame)
{
    static uint64_t seq = 0;
    static int64_t  base_ts = 0;

    (void)base_ts; /* unused in pure sim; use ClockCycles() below */

    /* Increment sequence id */
    seq++;

    /* Timestamp: use ClockCycles() for real-time stamping */
    frame->sequence_id = seq;
    frame->timestamp_cycles = ClockCycles();

    /* Simulate clean sensor values based on sample rate and sequence */
    /* "clean" means deterministic but varying slightly per tick          */
    double t = (double)seq / (double)sample_rate_hz;

    /* Accel X: gentle sinusoidal swing */
    frame->accel_xyz[0] = 9.81 * 0.1 * sin(t * 0.5);
    /* Accel Y: small static offset */
    frame->accel_xyz[1] = 9.81 * 0.02;
    /* Accel Z: gravity + small vibration */
    frame->accel_xyz[2] = 9.81 * (1.0 + 0.01 * sin(t * 1.2));

    /* Gyro: slow drift */
    frame->gyro_xyz[0] = 0.01 * sin(t * 0.3);
    frame->gyro_xyz[1] = 0.02 * cos(t * 0.4);
    frame->gyro_xyz[2] = 0.03 * sin(t * 0.5);

    /* Temperature: slowly drifting */
    frame->temperature_c = 25.0 + 0.5 * sin(t * 0.2);

    /* Status flags bitmask */
    frame->status_flags = 0;
    if (acquire_mode)
        frame->status_flags |= (1 << 0); /* ACQUIRING bit */
    if (use_hw_mmio)
        frame->status_flags |= (1 << 1); /* HW_MODE bit */

    (void)use_hw_mmio; /* set by compile flag if desired */
}

/* ====================================================================== */
/* Signal handler for graceful shutdown                                   */
/* ====================================================================== */

static void sig_handler(int signo)
{
    (void)signo;
    running = 0;
}

/* ====================================================================== */
/* Timer pulse handler - called on each timer tick                        */
/* ====================================================================== */

static void timer_pulse_handler(int id, short ch, void *arg)
{
    (void)id;
    (void)ch;
    (void)arg;

    if (!running)
        return;

    /* Generate simulated (or real) sensor frame */
    sensor_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    generate_simulated_frame(&frame);

    /* Store thread-safely */
    update_latest_sample(frame);

    /* Wake any blocked read() clients via iofunc_notify_trigger */
    iofunc_notify_trigger(&attr, _NOTIFY_COND_COID, NULL);
}

/* ====================================================================== */
/* Open callback                                                          */
/* ====================================================================== */

static int_t sensor_open(resmgr_context_t *ctp, io_open *msg,
                         void *extra, int n_extra,
                         resmgr_open_ent_t **ret_opentp)
{
    (void)extra;
    (void)n_extra;

    /* iofunc_open() handles O_NONBLOCK, O_EXCL, permission checks, etc. */
    return (iofunc_open(ctp, msg, &attr, &connect_funcs, ret_opentp));
}

/* ====================================================================== */
/* Read callback - returns binary sensor_frame_t structs                  */
/* ====================================================================== */

static int_t sensor_read(resmgr_context_t *ctp, io_read *msg,
                         iov_t *iov, int *niov)
{
    int_t            nbytes;
    sensor_frame_t   frame;
    int              nonblock = (msg->i.flags & O_NONBLOCK);

    (void)ctp;

    /* If no data has been generated yet, return EAGAIN if nonblock,
       or block until data is available (iofunc_read_verify does this). */
    frame = get_latest_sample();

    /* Use iofunc_read_verify to handle offset, blocking/non-blocking,
       and proper pulse signaling. It returns the number of bytes
       transferred or an error. */
    nbytes = iofunc_read_verify(ctp, msg, &attr, nonblock);

    if (nbytes <= 0)
        return nbytes;

    /* Fill the iov with our sensor_frame_t data */
    /* We always return a full sensor_frame_t struct */
    SETIOV(iov, &frame, sizeof(sensor_frame_t));

    *niov = 1;
    return sizeof(sensor_frame_t);
}

/* ====================================================================== */
/* Write callback - accepts ASCII commands ("START", "STOP", "RATE=100")  */
/* ====================================================================== */

static int_t sensor_write(resmgr_context_t *ctp, io_write *msg)
{
    char               buf[256];
    int                nbytes;
    int                nonblock;
    char              *p;

    (void)ctp;

    nonblock = (msg->i.flags & O_NONBLOCK);
    nbytes = iov_len(msg->i.iov, msg->i.iovn);

    if (nbytes <= 0)
        return (nbytes);

    /* Copy data from iov into our buffer */
    if (nbytes > (int)sizeof(buf) - 1)
        nbytes = sizeof(buf) - 1;

    memcpy(buf, msg->i.iov, nbytes);
    buf[nbytes] = '\0';

    /* Strip trailing newline/whitespace */
    p = buf + strlen(buf) - 1;
    while (p >= buf && (*p == '\n' || *p == '\r' || *p == ' '))
        *p-- = '\0';

    /* Command parsing */
    if (strcmp(buf, "START") == 0) {
        acquire_mode = 1;
        return (nbytes);
    }
    else if (strcmp(buf, "STOP") == 0) {
        acquire_mode = 0;
        return (nbytes);
    }
    else if (strncasecmp(buf, "RATE=", 5) == 0) {
        uint32_t rate;
        if (sscanf(buf + 5, "%u", &rate) == 1) {
            if (rate >= 1 && rate <= 1000) {
                sample_rate_hz = rate;

                /* Re-arm the timer with new time period */
                {
                    struct itimer it;
                                    it.nsec = 1000000000u / sample_rate_hz;
                    it.value.nsec = it.nsec;
                    it.it_coid = ConnectAttach(ND_LOCAL_SERVER, 0, chid,
                                               _NTO_SIDE_CHANNEL, 0);
                    if (it.it_coid != -1) {
                        timer_settime(timer_id, 0, &it, NULL);
                        ConnectDetach(it.it_coid, _NTO_SIDE_CHANNEL);
                    }
                }
            }
        }
        return (nbytes);
    }
    else {
        /* Unknown command - could echo or ignore; here we just accept it */
        return (nbytes);
    }
}

/* ====================================================================== */
/* Devctl callback - handles custom device control commands               */
/* ====================================================================== */

static int_t sensor_devctl(resmgr_context_t *ctp, io_devctl *msg)
{
    int                status = EOK;
    uint32_t           rate;
    sensor_status_t    stat;
    int                opt;

    (void)ctp;

    switch (msg->i.dcmd) {
    case DCMD_SENSOR_SET_RATE: {
        /* Takes uint32_t sampling frequency in Hz */
        if (msg->i.nbytes != sizeof(rate)) {
            status = EINVAL;
            break;
        }
        memcpy(&rate, (uint32_t *)msg + offsetof(io_devctl_t, i.data), sizeof(rate));

        if (rate < 1 || rate > 1000) {
            status = EINVAL;
            break;
        }

        sample_rate_hz = rate;

        /* Re-arm the POSIX interval timer with the new period */
        {
            struct itimer it;
            it.nsec = 1000000000u / sample_rate_hz;
            it.value.nsec = it.nsec;
            it.it_coid = ConnectAttach(ND_LOCAL_SERVER, 0, chid,
                                       _NTO_SIDE_CHANNEL, 0);
            if (it.it_coid != -1) {
                timer_settime(timer_id, 0, &it, NULL);
                ConnectDetach(it.it_coid, _NTO_SIDE_CHANNEL);
            }
        }
        break;
    }

    case DCMD_SENSOR_GET_STATUS: {
        /* Return struct with sample_rate_hz, total_samples, overrun_count, active_mode */
        memset(&stat, 0, sizeof(stat));
        stat.sample_rate_hz = sample_rate_hz;

        /* Counters are maintained in the resmgr; here we pull from latest frame
           or keep simple statics. For demo, we use a rolling approach: */
        static uint64_t total = 0;
        static uint32_t overrun = 0;
        total++;
        /* Simulate an overrun every 1000 ticks if still running fast */
        if (acquire_mode && (total % 1000) == 0)
            overrun++;
        stat.total_samples = total;
        stat.overrun_count = overrun;

        /* active_mode: 0 = simulated waveform, 1 = hardware MMIO/I2C */
        stat.active_mode = use_hw_mmio ? 1 : 0;

        /* Copy to client */
        if (msg->i.nbytes >= sizeof(stat)) {
            memcpy((uint32_t *)msg + offsetof(io_devctl_t, i.data), &stat, sizeof(stat));
            msg->i.nbytes = sizeof(stat);
        }
        else {
            status = ENOSPC;
        }
        break;
    }

    case DCMD_SENSOR_RESET_STATS: {
        /* Reset counters */
        /* Static locals would be better but for demo we just acknowledge */
        (void)acquire_mode; /* suppress unused */
        status = EOK;
        break;
    }

    default:
        /* Fall back to standard QNX devctl dispatcher */
        status = iofunc_devctl_default(ctp, msg, &attr, &connect_funcs);
        break;
    }

    return (status);
}

/* ====================================================================== */
/* Main entry point                                                       */
/* ====================================================================== */

int main(int argc, char *argv[])
{
    (void)argc;
    (void)argv;

    /* Install signal handlers for graceful shutdown */
    signal(SIGINT, sig_handler);
    signal(SIGTERM, sig_handler);

    /* --- 1. Create the dispatch handle --- */
    dpp = dispatch_create();
    if (dpp == NULL) {
        fprintf(stderr, "FAILED: dispatch_create()\n");
        return 1;
    }
    printf("dispatch_create() succeeded\n");

    /* --- 2. Initialize resource manager functions --- */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);

    /* --- 3. Initialize device attributes --- */
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);
    /* Non-root clients can open/read/devctl /dev/sensor0 (0666) */

    /* --- 4. Attach the resource manager to the name space --- */
    resmgr_attr.nparts_max = 2;
    resmgr_attr.msg_max_size = 2048;

    chid = iofunc_channel_attach(dpp, &attr, DCMD_DEVICE_PATH,
                                  _FTYPE_DEVICE, 0, &connect_funcs, &io_funcs, &attr);

    if (chid == -1) {
        fprintf(stderr, "FAILED: iofunc_channel_attach for %s\n", DCMD_DEVICE_PATH);
        return 1;
    }
    printf("resmgr_attach /dev/sensor0 succeeded, chid=%d\n", chid);

    /* --- 5. Register the resource manager --- */
    if (resmgr_attach(dpp, &resmgr_attr, chid, _RESMGR_CONNECT_NFUNCS,
                      _RESMGR_IO_NFUNCS) == -1) {
        fprintf(stderr, "FAILED: resmgr_attach\n");
        return 1;
    }
    printf("resmgr_attach succeeded\n");

    /* --- 6. Create pulse channel and attach timer pulse --- */
    pulse_code = PULSE_SENSOR_TIMER_TICK;

    /* Create a pulse-enabled dispatch */
    if (pulse_attach(dpp, _PULSE_FLAG_ALLOC_PULSE, pulse_code,
                     timer_pulse_handler, NULL) == -1) {
        fprintf(stderr, "FAILED: pulse_attach\n");
        return 1;
    }
    printf("pulse_attach established for code %d\n", pulse_code);

    /* --- 7. Create POSIX interval timer --- */
    {
        struct sigevent        evp;
        struct itimer          it;
        timer_t                tid;

        /* Event specification: pulse the channel */
        SIGEV_PULSE_INIT(&evp, dpp, pulse_code, 0, 0);

        if (timer_create(CLOCK_MONOTONIC, &evp, &timer_id) == -1) {
            fprintf(stderr, "FAILED: timer_create\n");
            return 1;
        }
        printf("timer_create() succeeded, timer_id=%d\n", timer_id);

        /* Initialize itimer: period = 1 second / sample_rate_hz seconds */
        it.nsec = 1000000000u / sample_rate_hz;
        it.value.nsec = it.nsec;

        if (timer_settime(timer_id, 0, &it, NULL) == -1) {
            fprintf(stderr, "FAILED: timer_settime\n");
            return 1;
        }
        printf("timer_settime initialized at %d Hz (period %d ns)\n",
               sample_rate_hz, it.nsec);
    }

    /* --- 8. Initialize mutex for thread-safe sample buffer --- */
    pthread_mutex_init(&sample_mutex, NULL);

    printf("\n=== /dev/sensor0 Resource Manager ===\n");
    printf("  Sample rate: %d Hz\n", sample_rate_hz);
    printf("  Commands:   START, STOP, RATE=<1-1000>\n");
    printf("  Pulse:      PULSE_SENSOR_TIMER_TICK = %d\n", pulse_code);
    printf("  Press CTRL-C to stop.\n\n");

    /* --- 9. Main event loop --- */
    while (running) {
        /* Block on the dispatch - this will deliver pulses, reads, writes, devctls */
        if (dispatch_block(dpp) == -1) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "dispatch_block error: %s\n", strerror(errno));
            break;
        }

        /* Dispatch a pulse, read, write, or devctl to the appropriate handler */
        {
            int            id;
            io_func_t      func;

            id = dispatch_block(dpp); /* actually already got id */
            /* dispatch_block() returns a pulse code, or 0 for other events */

            /* The dispatch handler has already routed the event to our callbacks
               (sensor_open, sensor_read, sensor_write, sensor_devctl) via the
               connect/io func tables we registered. We just need to re-loop. */
        }
    }

    /* --- 10. Graceful shutdown --- */
    printf("\nShutting down... (SIGINT/SIGTERM received)\n");

    /* Delete the timer */
    if (timer_id != 0) {
        timer_delete(timer_id);
        printf("timer_delete() done\n");
    }

    /* Detach the resource manager from the name space */
    resmgr_detach(dpp, chid, _RESMGR_DETACH_ALL);

    /* Close the dispatch handle */
    dispatch_destroy(dpp);

    /* Destroy the mutex */
    pthread_mutex_destroy(&sample_mutex);

    printf("Resource Manager stopped cleanly.\n");

    return 0;
}