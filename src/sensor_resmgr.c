// SPDX-License-Identifier: MIT
/*
 * sensor_resmgr.c - QNX Neutrino 8.0 resource manager for /dev/sensor0
 *
 * Engineer 1: Resource Manager & Device Layer. Pure C11 + QNX APIs.
 *
 *   - dispatch_create() + iofunc_func_init() + resmgr_attach() for /dev/sensor0
 *   - POSIX interval timer (timer_create + SIGEV_PULSE) drives sampling;
 *     the tick arrives as pulse PULSE_SENSOR_TIMER_TICK on the same channel
 *   - read():   returns one binary sensor_frame_t. A blocking read waits for
 *               the NEXT sample; O_NONBLOCK returns the latest one (EAGAIN if
 *               none yet). A client that is signalled while waiting is
 *               released with EINTR (io_unblock), so it can always be killed.
 *   - write():  ASCII commands "START", "STOP", "RATE=<1-1000>",
 *               "FAULT=<none|stuck|drift|noise|saturation|dropout|jitter>"
 *               (EINVAL otherwise)
 *   - devctl(): DCMD_SENSOR_SET_RATE / GET_STATUS / RESET_STATS / SET_FAULT
 *   - signal:   realistic MEMS IMU model (imu_model.c) run through the fault
 *               injector (sensor_fault.c); see docs/sensor-faults.md
 *   - SIGINT/SIGTERM: graceful shutdown
 *   - USE_HW_MMIO: compile-time hook for real hardware registers
 *
 * Threading: one dispatch thread handles messages and timer pulses, so the
 * device state needs no locks and is updated in a fixed order.
 *
 * Needs root (or PROCMGR_AID_PATHSPACE) to attach /dev/sensor0.
 */

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <devctl.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

#include "ipc_contract.h"
#include "imu_model.h"
#include "qp_trace.h"
#include "sensor_fault.h"

#define RATE_MIN_HZ     1u
#define RATE_MAX_HZ     1000u
#define RATE_DEFAULT_HZ 50u
#define MAX_WAITERS     32      /* clients blocked in read() at once */

/* ---------------------------------------------------------------------- */
/* Device state (touched only by the dispatch thread)                     */
/* ---------------------------------------------------------------------- */

static resmgr_connect_funcs_t connect_funcs;
static resmgr_io_funcs_t      io_funcs;
static iofunc_attr_t          dev_attr;

static timer_t        timer_id;
static uint32_t       sample_rate_hz = RATE_DEFAULT_HZ;
static int            acquiring      = 1;   /* START / STOP */

static sensor_frame_t latest;
static int            have_frame;           /* at least one frame produced */
static int            latest_was_read;      /* someone read `latest`       */
static uint64_t       total_samples;
static uint32_t       overrun_count;        /* frames overwritten unread   */

static imu_model_t          imu;
static sensor_fault_state_t faults;

static rcvid_t        waiters[MAX_WAITERS]; /* rcvids blocked in read()    */
static int            nwaiters;

static volatile sig_atomic_t running = 1;

/* ---------------------------------------------------------------------- */
/* Sampling                                                               */
/* ---------------------------------------------------------------------- */

#if defined(USE_HW_MMIO)
/* Real hardware: map the device with mmap_device_io()/mmap_device_memory()
 * at start-up and read its registers here. Board-specific, so not shipped. */
#error "USE_HW_MMIO: implement hw_read_frame() for your board"
static void hw_read_frame(sensor_frame_t *f);
#define ACTIVE_MODE 1u
#else
#define ACTIVE_MODE 0u
#endif

/* Seconds on CLOCK_MONOTONIC: the time base of the signal model and faults. */
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* Sample, apply the injected fault, publish as `latest`. Returns 0 when the
 * active fault suppresses the frame (DROPOUT, or a lost JITTER tick): then no
 * new frame exists and blocked readers keep waiting, as on a broken bus. */
static int produce_frame(void)
{
    static uint64_t seq;
    sensor_frame_t f;
    const double t = now_s();

    memset(&f, 0, sizeof f);
    f.timestamp_cycles = ClockCycles();
#if defined(USE_HW_MMIO)
    hw_read_frame(&f);
#else
    imu_model_sample(&imu, t, &f);
#endif
    f.status_flags = STATUS_ACQUIRING | (ACTIVE_MODE ? STATUS_HW_MODE : 0u);
    if (!sensor_fault_apply(&faults, t, &f))
        return 0;
    f.sequence_id = ++seq;

    if (have_frame && !latest_was_read && nwaiters == 0)
        overrun_count++;
    latest          = f;
    have_frame      = 1;
    latest_was_read = 0;
    total_samples++;
    return 1;
}

static int reply_frame(rcvid_t rcvid)
{
    int status = MsgReply(rcvid, (long)sizeof latest, &latest, sizeof latest);
    if (status == EOK) {
        latest_was_read = 1;
        QP_TRACE(QP_EV_SENSOR_READ, latest.sequence_id, latest.status_flags);
    }
    return status;
}

static int set_fault(uint32_t fault)
{
    if (fault >= SENSOR_FAULT_COUNT)
        return EINVAL;
    (void)sensor_fault_set(&faults, (sensor_fault_t)fault, now_s());
    QP_TRACE(QP_EV_FAULT_INJECT, fault, 0);
    printf("sensor_resmgr: fault %s\n", sensor_fault_name((sensor_fault_t)fault));
    fflush(stdout);
    return EOK;
}

static int set_rate(uint32_t hz)
{
    struct itimerspec its;

    if (hz < RATE_MIN_HZ || hz > RATE_MAX_HZ)
        return EINVAL;

    memset(&its, 0, sizeof its);
    its.it_value.tv_nsec    = (long)(1000000000u / hz);
    its.it_interval.tv_nsec = its.it_value.tv_nsec;
    if (hz == 1) { /* 1e9 ns does not fit tv_nsec */
        its.it_value.tv_sec = its.it_interval.tv_sec = 1;
        its.it_value.tv_nsec = its.it_interval.tv_nsec = 0;
    }
    if (timer_settime(timer_id, 0, &its, NULL) == -1)
        return errno;
    sample_rate_hz = hz;
    return EOK;
}

/* Timer tick: make a frame and hand it to every blocked reader. */
static int tick_handler(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;

    if (!acquiring)
        return 0;
    if (!produce_frame())
        return 0; /* fault suppressed this sample: readers keep waiting */
    for (int i = 0; i < nwaiters; i++)
        (void)reply_frame(waiters[i]); /* a vanished client is not our problem */
    nwaiters = 0;
    return 0;
}

/* ---------------------------------------------------------------------- */
/* I/O handlers                                                           */
/* ---------------------------------------------------------------------- */

static int sensor_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status, nonblock = 0;

    if ((status = iofunc_read_verify(ctp, msg, ocb, &nonblock)) != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;
    const int64_t requested = (int64_t)_IO_READ_GET_NBYTES(msg);
    if (requested == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return EOK;
    }
    if (requested < (int64_t)sizeof(sensor_frame_t))
        return EINVAL; /* frames are never split */

    if (nonblock) {
        if (!have_frame)
            return EAGAIN;
        reply_frame(ctp->rcvid);
        return _RESMGR_NOREPLY;
    }
    if (nwaiters == MAX_WAITERS)
        return EAGAIN;
    waiters[nwaiters++] = ctp->rcvid; /* replied by tick_handler() */
    return _RESMGR_NOREPLY;
}

/* A reader blocked in read() was signalled or timed out: release it. */
static int sensor_unblock(resmgr_context_t *ctp, io_pulse_t *msg, RESMGR_OCB_T *ocb)
{
    struct _msg_info info;
    int status = iofunc_unblock_default(ctp, msg, ocb);

    if (status != _RESMGR_DEFAULT)
        return status;
    if (MsgInfo(ctp->rcvid, &info) == -1 || !(info.flags & _NTO_MI_UNBLOCK_REQ))
        return _RESMGR_NOREPLY;
    for (int i = 0; i < nwaiters; i++) {
        if (waiters[i] == ctp->rcvid) {
            waiters[i] = waiters[--nwaiters];
            MsgError(ctp->rcvid, -1); /* kernel chooses EINTR or ETIMEDOUT */
            break;
        }
    }
    return _RESMGR_NOREPLY;
}

static int sensor_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    char   cmd[64];
    size_t nbytes, len;
    int    status;

    if ((status = iofunc_write_verify(ctp, msg, ocb, NULL)) != EOK)
        return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE)
        return ENOSYS;

    nbytes = _IO_WRITE_GET_NBYTES(msg);
    if (nbytes == 0 || nbytes >= sizeof cmd)
        return EINVAL;
    if (resmgr_msgget(ctp, cmd, nbytes, sizeof(msg->i)) != (ssize_t)nbytes)
        return EIO;
    cmd[nbytes] = '\0';

    len = strlen(cmd);
    while (len > 0 && (cmd[len - 1] == '\n' || cmd[len - 1] == '\r' || cmd[len - 1] == ' '))
        cmd[--len] = '\0';

    if (strcasecmp(cmd, "START") == 0) {
        acquiring = 1;
    } else if (strcasecmp(cmd, "STOP") == 0) {
        acquiring = 0;
    } else if (strncasecmp(cmd, "RATE=", 5) == 0) {
        char *end;
        unsigned long hz = strtoul(cmd + 5, &end, 10);
        if (end == cmd + 5 || *end != '\0' || hz > RATE_MAX_HZ)
            return EINVAL;
        if ((status = set_rate((uint32_t)hz)) != EOK)
            return status;
    } else if (strncasecmp(cmd, "FAULT=", 6) == 0) {
        sensor_fault_t fault;
        if (sensor_fault_parse(cmd + 6, &fault) != 0)
            return EINVAL;
        if ((status = set_fault((uint32_t)fault)) != EOK)
            return status;
    } else {
        return EINVAL;
    }

    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return EOK;
}

static int sensor_devctl(resmgr_context_t *ctp, io_devctl_t *msg, RESMGR_OCB_T *ocb)
{
    struct _io_devctl_reply *reply = (struct _io_devctl_reply *)ctp->msg;
    size_t  out  = 0;
    int     status;

    if ((int64_t)ctp->size < (int64_t)sizeof(msg->i))
        return EBADMSG;
    if ((status = iofunc_devctl_default(ctp, msg, ocb)) != _RESMGR_DEFAULT)
        return status;

    switch (msg->i.dcmd) {
    case DCMD_SENSOR_SET_RATE: {
        uint32_t hz;
        if (!(ocb->ioflag & _IO_FLAG_WR))
            return EBADF;
        if ((size_t)ctp->size - sizeof msg->i < sizeof hz ||
            resmgr_msgget(ctp, &hz, sizeof hz, sizeof(msg->i)) != (ssize_t)sizeof hz)
            return EINVAL;
        if ((status = set_rate(hz)) != EOK)
            return status;
        break;
    }
    case DCMD_SENSOR_GET_STATUS: {
        sensor_status_t st;
        if (!(ocb->ioflag & _IO_FLAG_RD))
            return EBADF;
        if (ctp->info.dstmsglen < (int64_t)(sizeof *reply + sizeof st))
            return EINVAL;
        memset(&st, 0, sizeof st);
        st.sample_rate_hz = sample_rate_hz;
        st.total_samples  = total_samples;
        st.overrun_count  = overrun_count;
        st.active_mode    = (uint8_t)ACTIVE_MODE;
        st.active_fault   = (uint8_t)faults.fault;
        memcpy(_IO_OUTPUT_PAYLOAD(msg), &st, sizeof st);
        out = sizeof st;
        break;
    }
    case DCMD_SENSOR_SET_FAULT: {
        uint32_t fault;
        if (!(ocb->ioflag & _IO_FLAG_WR))
            return EBADF;
        if ((size_t)ctp->size - sizeof msg->i < sizeof fault ||
            resmgr_msgget(ctp, &fault, sizeof fault, sizeof(msg->i)) != (ssize_t)sizeof fault)
            return EINVAL;
        if ((status = set_fault(fault)) != EOK)
            return status;
        break;
    }
    case DCMD_SENSOR_RESET_STATS:
        if (!(ocb->ioflag & _IO_FLAG_WR))
            return EBADF;
        total_samples = 0;
        overrun_count = 0;
        break;
    default:
        return ENOTTY;
    }

    memset(reply, 0, sizeof *reply);
    reply->nbytes = (uint32_t)out;
    return _RESMGR_PTR(ctp, reply, sizeof *reply + out);
}

/* ---------------------------------------------------------------------- */
/* Main                                                                   */
/* ---------------------------------------------------------------------- */

static void on_signal(int signo)
{
    (void)signo;
    running = 0;
}

static int die(const char *what)
{
    fprintf(stderr, "sensor_resmgr: %s: %s\n", what, strerror(errno));
    return 1;
}

int main(int argc, char *argv[])
{
    dispatch_t *dpp;
    dispatch_context_t *ctp = NULL;
    resmgr_attr_t rattr;
    struct sigevent ev;
    struct sigaction sa;
    int id = -1, coid = -1, timer_created = 0, result = 1;
    const char *error = NULL;
    long rate = RATE_DEFAULT_HZ;

    if (argc == 2) {
        char *end;
        rate = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end != '\0')
            rate = 0;
    }
    if (argc > 2 || rate < (long)RATE_MIN_HZ || rate > (long)RATE_MAX_HZ) {
        fprintf(stderr, "usage: %s [rate_hz 1-1000]\n", argv[0]);
        return 2;
    }

    /* No SA_RESTART: a signal must break dispatch_block() so we can exit. */
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) == -1 || sigaction(SIGTERM, &sa, NULL) == -1)
        return die("sigaction");

    imu_model_init(&imu, UINT64_C(0x51505553)); /* fixed seeds: reproducible runs */
    sensor_fault_init(&faults, UINT64_C(0x46415554));

    if ((dpp = dispatch_create()) == NULL)
        return die("dispatch_create");

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read    = sensor_read;
    io_funcs.write   = sensor_write;
    io_funcs.devctl  = sensor_devctl;
    io_funcs.unblock = sensor_unblock;
    iofunc_attr_init(&dev_attr, S_IFCHR | 0666, NULL, NULL);

    memset(&rattr, 0, sizeof rattr);
    rattr.nparts_max   = 1;
    rattr.msg_max_size = 2048;
    id = resmgr_attach(dpp, &rattr, DCMD_DEVICE_PATH, _FTYPE_ANY, 0,
                       &connect_funcs, &io_funcs, &dev_attr);
    if (id == -1) {
        error = "resmgr_attach " DCMD_DEVICE_PATH;
        goto cleanup;
    }

    /* Sampling timer: pulses PULSE_SENSOR_TIMER_TICK into our own channel. */
    if (pulse_attach(dpp, 0, PULSE_SENSOR_TIMER_TICK, tick_handler, NULL) == -1) {
        error = "pulse_attach";
        goto cleanup;
    }
    if ((coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL)) == -1) {
        error = "message_connect";
        goto cleanup;
    }
    SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, PULSE_SENSOR_TIMER_TICK, 0);
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer_id) == -1) {
        error = "timer_create";
        goto cleanup;
    }
    timer_created = 1;
    if ((errno = set_rate((uint32_t)rate)) != EOK) {
        error = "timer_settime";
        goto cleanup;
    }
    if ((ctp = dispatch_context_alloc(dpp)) == NULL) {
        error = "dispatch_context_alloc";
        goto cleanup;
    }

    printf("sensor_resmgr: %s ready, %u Hz (commands: START, STOP, RATE=<1-1000>, FAULT=<name>)\n",
           DCMD_DEVICE_PATH, sample_rate_hz);
    fflush(stdout);

    while (running) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (got == NULL) {
            if (errno == EINTR)
                continue;
            error = "dispatch_block";
            goto cleanup;
        }
        ctp = got;
        dispatch_handler(ctp);
    }

    result = 0;
    puts("sensor_resmgr: shutting down");

cleanup:
    if (error != NULL)
        result = die(error);
    if (timer_created)
        timer_delete(timer_id);
    if (coid != -1)
        ConnectDetach(coid);
    for (int i = 0; i < nwaiters; i++)
        MsgError(waiters[i], EIO);
    nwaiters = 0;
    if (id != -1)
        resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    if (ctp != NULL)
        dispatch_context_free(ctp);
    dispatch_destroy(dpp);
    return result;
}
