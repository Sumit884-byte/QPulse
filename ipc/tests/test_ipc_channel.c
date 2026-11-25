// SPDX-License-Identifier: MIT
/*
 * test_ipc_channel.c - tests for the native QNX request/reply channel (Member 1).
 * QNX only: on other hosts it prints SKIP and exits 77.
 */
#define _POSIX_C_SOURCE 200809L
#include "qpulse/ipc_channel.h"
#include "ipc_contract.h"

#include <stdio.h>

#ifndef __QNXNTO__
int main(void)
{
    puts("test_ipc_channel: SKIP (native QNX message passing needs a QNX target)");
    return 77;
}
#else

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define T_ECHO     QP_IPC_TYPE_ECHO          /* reply status = payload length, body echoed */
#define T_FAIL     (QP_IPC_TYPE_BASE + 3u)   /* reply with MsgError(EPERM)                 */
#define T_GETPULSE (QP_IPC_TYPE_BASE + 4u)   /* reply status = last user pulse value       */
#define T_QUIT     (QP_IPC_TYPE_BASE + 5u)
#define TEST_PULSE (_PULSE_CODE_MINAVAIL + 5)
#define SERVER_CAP 8192u

static int failures;
#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);         \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static void server(const char *name)
{
    int err = 0;
    qp_ipc_server_t *srv = qp_ipc_server_create(name, &err);
    if (!srv) {
        fprintf(stderr, "server: create failed: %s\n", strerror(err));
        _exit(1);
    }
    static unsigned char buf[SERVER_CAP];
    long last_pulse = 0;
    for (;;) {
        qp_ipc_event_t ev;
        if (qp_ipc_server_receive(srv, buf, sizeof buf, &ev) < 0) _exit(2);
        if (ev.kind == QP_IPC_EV_PULSE) {
            if (ev.pulse_code == TEST_PULSE) last_pulse = ev.pulse_value;
            continue;
        }
        const qp_ipc_hdr_t *h = (const qp_ipc_hdr_t *)buf;
        if (ev.len < sizeof *h) {
            qp_ipc_reply_error(ev.rcvid, EBADMSG);
            continue;
        }
        switch (h->type) {
        case T_ECHO:     qp_ipc_reply(ev.rcvid, (long)h->len, buf, ev.len); break;
        case QP_IPC_TYPE_SENSOR_FRAME: {
            sensor_frame_t frame;
            int rc = qp_ipc_decode_sensor_frame(buf, ev.len, &frame);
            if (rc < 0) qp_ipc_reply_error(ev.rcvid, -rc);
            else qp_ipc_reply(ev.rcvid, (long)sizeof frame, &frame, sizeof frame);
            break;
        }
        case T_FAIL:     qp_ipc_reply_error(ev.rcvid, EPERM); break;
        case T_GETPULSE: qp_ipc_reply(ev.rcvid, last_pulse, NULL, 0); break;
        case T_QUIT:
            qp_ipc_reply(ev.rcvid, 0, NULL, 0);
            qp_ipc_server_destroy(srv);
            _exit(0);
        default: qp_ipc_reply_error(ev.rcvid, ENOTSUP); break;
        }
    }
}

static void pause_ns(long ns)
{
    const struct timespec delay = {0, ns};
    (void)nanosleep(&delay, NULL);
}

static int connect_retry(const char *name)
{
    int coid = -ENOENT;
    for (int i = 0; i < 400 && coid < 0; i++) {
        coid = qp_ipc_connect(name);
        if (coid < 0) pause_ns(5000000);
    }
    return coid;
}

static long call_type(int coid, uint16_t type)
{
    qp_ipc_hdr_t h = {type, 0, 0};
    return qp_ipc_call(coid, &h, sizeof h, NULL, 0);
}

int main(void)
{
    char name[64];
    snprintf(name, sizeof name, "qpulse_test_ipc_%d", (int)getpid());
    pid_t pid = fork();
    if (pid == -1) { perror("fork"); return 1; }
    if (pid == 0) server(name);

    int coid = connect_retry(name);
    CHECK(coid >= 0);
    if (coid < 0) {
        kill(pid, SIGTERM);
        waitpid(pid, NULL, 0);
        puts("FAILED (could not connect)");
        return 1;
    }

    puts("test_echo_round_trips");
    static unsigned char req[SERVER_CAP], rsp[SERVER_CAP];
    int bad = 0;
    for (uint32_t i = 0; i < 2000; i++) {
        uint32_t len = (i * 37u) % (SERVER_CAP - sizeof(qp_ipc_hdr_t));
        qp_ipc_hdr_t *h = (qp_ipc_hdr_t *)req;
        h->type = T_ECHO;
        h->flags = 0;
        h->len = len;
        for (uint32_t b = 0; b < len; b++) req[sizeof *h + b] = (unsigned char)(i + b);
        long st = qp_ipc_call(coid, req, sizeof *h + len, rsp, sizeof *h + len);
        if (st != (long)len || memcmp(req, rsp, sizeof *h + len) != 0) bad++;
    }
    CHECK(bad == 0);

    puts("test_sensor_frame_round_trip");
    const sensor_frame_t sent = {.sequence_id = 42, .temperature_c = 25.0f};
    sensor_frame_t received = {0};
    CHECK(qp_ipc_send_sensor_frame(coid, &sent, &received) == 0);
    CHECK(memcmp(&sent, &received, sizeof sent) == 0);
    CHECK(call_type(coid, QP_IPC_TYPE_SENSOR_FRAME) == -EMSGSIZE);

    puts("test_error_propagates");
    CHECK(call_type(coid, T_FAIL) == -EPERM);
    CHECK(call_type(coid, QP_IPC_TYPE_BASE + 99u) == -ENOTSUP);

    puts("test_oversize_request_rejected_not_truncated");
    static unsigned char big[SERVER_CAP * 2];
    qp_ipc_hdr_t *bh = (qp_ipc_hdr_t *)big;
    bh->type = T_ECHO;
    bh->len = sizeof big - sizeof *bh;
    CHECK(qp_ipc_call(coid, big, sizeof big, rsp, sizeof rsp) == -EMSGSIZE);

    puts("test_system_message_type_rejected");
    CHECK(call_type(coid, 0x0010) == -ENOSYS); /* inside the reserved 0.._IO_MAX range */

    puts("test_pulse_delivery");
    CHECK(qp_ipc_pulse(coid, -1, TEST_PULSE, 4242) == 0);
    long got = 0;
    for (int i = 0; i < 100 && got != 4242; i++) {
        got = call_type(coid, T_GETPULSE);
        if (got != 4242) pause_ns(1000000);
    }
    CHECK(got == 4242);

    puts("test_reconnect_after_disconnect");
    CHECK(qp_ipc_disconnect(coid) == 0);
    coid = connect_retry(name);
    CHECK(coid >= 0);
    qp_ipc_hdr_t ping = {T_ECHO, 0, 0};
    CHECK(qp_ipc_call(coid, &ping, sizeof ping, rsp, sizeof ping) == 0);

    puts("test_connect_to_missing_server");
    CHECK(qp_ipc_connect("qpulse_no_such_server_xyz") == -ENOENT);

    call_type(coid, T_QUIT);
    qp_ipc_disconnect(coid);
    int status = 0;
    waitpid(pid, &status, 0);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);

    printf("%s (%d failure%s)\n", failures ? "FAILED" : "PASSED", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
#endif
