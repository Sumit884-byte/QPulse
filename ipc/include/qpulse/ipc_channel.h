/*
 * ipc_channel.h - native QNX request/reply channel (Member 1, Feature A).
 *
 * Replaces a Unix-domain-socket request/response link with QNX microkernel
 * message passing: the server registers a name with name_attach(), clients
 * connect with name_open(), and each call is one MsgSend() -> MsgReceive() ->
 * MsgReply() round trip. No socket buffers, no framing, no extra copies through
 * a network stack: the kernel copies straight from the client's buffer into the
 * server's buffer and back.
 *
 * The receive loop hides the plumbing every name_attach() server needs:
 * connect messages from name_open(), other system messages (rejected with
 * ENOSYS), disconnect/unblock pulses, and requests larger than the server's
 * buffer (rejected with EMSGSIZE instead of being silently truncated).
 *
 * On non-QNX hosts every function returns -ENOSYS so code that uses this header
 * still compiles and links; use the UDS path for host testing.
 */
#ifndef QPULSE_IPC_CHANNEL_H
#define QPULSE_IPC_CHANNEL_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Every request starts with this header. QNX reserves message types
 * 0.._IO_MAX for system messages, so application types start well above it.
 */
typedef struct qp_ipc_hdr {
    uint16_t type;    /* QP_IPC_TYPE_BASE + n */
    uint16_t flags;   /* reserved, set to 0   */
    uint32_t len;     /* bytes after the header */
} qp_ipc_hdr_t;

#define QP_IPC_TYPE_BASE 0x2000u
#define QP_IPC_TYPE_ECHO (QP_IPC_TYPE_BASE + 1u) /* used by tests and the benchmark */

typedef struct qp_ipc_server qp_ipc_server_t;

/* What qp_ipc_server_receive() got. */
typedef enum { QP_IPC_EV_MESSAGE = 1, QP_IPC_EV_PULSE = 2 } qp_ipc_event_kind_t;

typedef struct qp_ipc_event {
    qp_ipc_event_kind_t kind;
    long rcvid;        /* MESSAGE: pass to qp_ipc_reply()/qp_ipc_reply_error() */
    size_t len;        /* MESSAGE: bytes received into buf                    */
    int pulse_code;    /* PULSE: user pulse code (>= _PULSE_CODE_MINAVAIL)     */
    long pulse_value;  /* PULSE: value                                          */
} qp_ipc_event_t;

/* ---- server ---- */

/* Registers `name` under /dev/name/local/. Needs PROCMGR_AID_PUBLIC_CHANNEL
 * (root has it). Returns NULL and sets *err (positive errno) on failure. */
qp_ipc_server_t *qp_ipc_server_create(const char *name, int *err);
void qp_ipc_server_destroy(qp_ipc_server_t *srv);
int qp_ipc_server_chid(const qp_ipc_server_t *srv);

/* Blocks until an application message or user pulse arrives. System messages
 * and kernel pulses are handled internally. Returns 0 or -errno. */
int qp_ipc_server_receive(qp_ipc_server_t *srv, void *buf, size_t cap, qp_ipc_event_t *ev);

/* Unblocks the client with `status` (>= 0) and reply bytes. Returns 0 or -errno. */
int qp_ipc_reply(long rcvid, long status, const void *buf, size_t len);
/* Unblocks the client with an error; its qp_ipc_call() returns -err. */
int qp_ipc_reply_error(long rcvid, int err);

/* ---- client ---- */

/* Returns a connection id (>= 0) or -errno (-ENOENT if the server isn't up). */
int qp_ipc_connect(const char *name);
int qp_ipc_disconnect(int coid);

/* One request/reply round trip. Returns the server's status (>= 0) or -errno. */
long qp_ipc_call(int coid, const void *req, size_t req_len, void *rsp, size_t rsp_cap);

/* Non-blocking notification. priority -1 = caller's priority. Returns 0 or -errno. */
int qp_ipc_pulse(int coid, int priority, int code, long value);

#ifdef __cplusplus
}
#endif

#endif /* QPULSE_IPC_CHANNEL_H */
