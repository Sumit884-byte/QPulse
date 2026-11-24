/*
 * ipc_channel.c - native QNX request/reply channel (Member 1, Feature A).
 * See ipc_channel.h for the design.
 */
#include "qpulse/ipc_channel.h"

#include <errno.h>
#include <stdlib.h>

#ifdef __QNXNTO__

#include <string.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>

_Static_assert(QP_IPC_TYPE_BASE > _IO_MAX, "application message types must not overlap system messages");

struct qp_ipc_server {
    name_attach_t *attach;
};

qp_ipc_server_t *qp_ipc_server_create(const char *name, int *err)
{
    qp_ipc_server_t *srv = calloc(1, sizeof(*srv));
    if (!srv) {
        if (err) *err = ENOMEM;
        return NULL;
    }
    srv->attach = name_attach(NULL, name, 0);
    if (!srv->attach) {
        if (err) *err = errno;
        free(srv);
        return NULL;
    }
    return srv;
}

void qp_ipc_server_destroy(qp_ipc_server_t *srv)
{
    if (!srv) return;
    if (srv->attach) name_detach(srv->attach, 0);
    free(srv);
}

int qp_ipc_server_chid(const qp_ipc_server_t *srv)
{
    return srv ? srv->attach->chid : -1;
}

int qp_ipc_server_receive(qp_ipc_server_t *srv, void *buf, size_t cap, qp_ipc_event_t *ev)
{
    /* Pulses and system-message headers are small; receive them into a local
     * union so a tiny caller buffer can never truncate them. */
    union {
        uint16_t type;
        struct _pulse pulse;
        char raw[64];
    } small;

    for (;;) {
        struct _msg_info info;
        void *dst = (cap >= sizeof(small)) ? buf : (void *)&small;
        size_t dst_cap = (cap >= sizeof(small)) ? cap : sizeof(small);

        rcvid_t rcvid = MsgReceive(srv->attach->chid, dst, dst_cap, &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            return -errno;
        }

        if (rcvid == 0) { /* pulse */
            struct _pulse *p = (struct _pulse *)dst;
            if (p->code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(p->scoid); /* client went away: free its connection */
                continue;
            }
            if (p->code < 0) continue; /* other kernel pulses (unblock, ...) */
            ev->kind = QP_IPC_EV_PULSE;
            ev->rcvid = 0;
            ev->len = 0;
            ev->pulse_code = p->code;
            ev->pulse_value = p->value.sival_long;
            return 0;
        }

        /* A message. Lengths in _msg_info are signed on 64-bit QNX (ssize64_t),
         * so compare in signed 64-bit and only convert after checking. */
        const int64_t got = (int64_t)info.msglen;
        const int64_t full = (int64_t)info.srcmsglen;
        if (got < (int64_t)sizeof(uint16_t)) {
            MsgError(rcvid, EBADMSG);
            continue;
        }
        uint16_t type = *(const uint16_t *)dst;
        if (type == _IO_CONNECT) { /* name_open() handshake */
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (type <= _IO_MAX) { /* any other system message: not supported */
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (full > (int64_t)cap || got > (int64_t)cap) { /* bigger than the caller's buffer: refuse, don't truncate */
            MsgError(rcvid, EMSGSIZE);
            continue;
        }
        if (dst != buf) memcpy(buf, dst, (size_t)got); /* tiny-buffer case */

        ev->kind = QP_IPC_EV_MESSAGE;
        ev->rcvid = (long)rcvid;
        ev->len = (size_t)got;
        ev->pulse_code = 0;
        ev->pulse_value = 0;
        return 0;
    }
}

int qp_ipc_reply(long rcvid, long status, const void *buf, size_t len)
{
    if (status < 0) return -EINVAL; /* negative statuses are reserved: use qp_ipc_reply_error() */
    return MsgReply((rcvid_t)rcvid, status, buf, len) == -1 ? -errno : 0;
}

int qp_ipc_reply_error(long rcvid, int err)
{
    return MsgError((rcvid_t)rcvid, err) == -1 ? -errno : 0;
}

int qp_ipc_connect(const char *name)
{
    int coid = name_open(name, 0);
    return coid == -1 ? -errno : coid;
}

int qp_ipc_disconnect(int coid)
{
    return name_close(coid) == -1 ? -errno : 0;
}

long qp_ipc_call(int coid, const void *req, size_t req_len, void *rsp, size_t rsp_cap)
{
    long rc = MsgSend_r(coid, req, req_len, rsp, rsp_cap);
    return rc; /* status from MsgReply(), or -errno (MsgSend_r doesn't touch errno) */
}

int qp_ipc_pulse(int coid, int priority, int code, long value)
{
    return MsgSendPulse(coid, priority, code, value) == -1 ? -errno : 0;
}

#else /* !__QNXNTO__ : host stubs so callers compile and link everywhere */

qp_ipc_server_t *qp_ipc_server_create(const char *name, int *err)
{
    (void)name;
    if (err) *err = ENOSYS;
    return NULL;
}
void qp_ipc_server_destroy(qp_ipc_server_t *srv) { (void)srv; }
int qp_ipc_server_chid(const qp_ipc_server_t *srv) { (void)srv; return -1; }
int qp_ipc_server_receive(qp_ipc_server_t *srv, void *buf, size_t cap, qp_ipc_event_t *ev)
{
    (void)srv; (void)buf; (void)cap; (void)ev;
    return -ENOSYS;
}
int qp_ipc_reply(long rcvid, long status, const void *buf, size_t len)
{
    (void)rcvid; (void)status; (void)buf; (void)len;
    return -ENOSYS;
}
int qp_ipc_reply_error(long rcvid, int err) { (void)rcvid; (void)err; return -ENOSYS; }
int qp_ipc_connect(const char *name) { (void)name; return -ENOSYS; }
int qp_ipc_disconnect(int coid) { (void)coid; return -ENOSYS; }
long qp_ipc_call(int coid, const void *req, size_t req_len, void *rsp, size_t rsp_cap)
{
    (void)coid; (void)req; (void)req_len; (void)rsp; (void)rsp_cap;
    return -ENOSYS;
}
int qp_ipc_pulse(int coid, int priority, int code, long value)
{
    (void)coid; (void)priority; (void)code; (void)value;
    return -ENOSYS;
}

#endif /* __QNXNTO__ */
