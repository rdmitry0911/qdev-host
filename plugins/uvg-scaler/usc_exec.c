/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * usc_exec.c - the uvg-scaler executor client, channel USC1 (see usc_exec.h).  Our own protocol (design §4.6,
 * debt D-SC-2): no reference code exists for it; the reference only fixes the outcomes it must produce (VZ
 * SC-VZ-02 one transform at a time; design §4.3 the answer bound and the statuses).
 */
#define _GNU_SOURCE
#include "usc_exec.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static int64_t mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int usc_exec_init(usc_exec *x, const char *path)
{
    size_t n = path ? strlen(path) : 0;
    memset(x, 0, sizeof *x);
    x->fd = -1;
    x->next_seq = 1;
    x->hello_status = USC_EXEC_HELLO_NONE;
    if (!n || n >= sizeof x->path) return -EINVAL;
    memcpy(x->path, path, n + 1);
    return 0;
}

int usc_exec_connected(const usc_exec *x) { return x->fd >= 0; }

void usc_exec_close(usc_exec *x)
{
    if (x->fd >= 0) close(x->fd);
    x->fd = -1;
    x->next_seq = 1;
    x->outstanding = 0;
}

/* One non-blocking attempt.  0 or -errno. */
static int try_connect(usc_exec *x)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    int fd, e;
    if (x->fd >= 0) return 0;
    if (!x->path[0]) return -EINVAL;
    memcpy(sa.sun_path, x->path, strlen(x->path) + 1);
    fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -errno;
    if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
        e = errno;
        close(fd);
        return -e;
    }
    x->fd = fd;
    x->next_seq = 1;
    x->outstanding = 0;
    x->connects++;
    return 0;
}

/* The answer to seq before end_ms.  0 (*status set), 1 (no answer in time), -1 (connection closed or a malformed
 * record: the connection is closed, the right counter bumped). */
static int await(usc_exec *x, uint64_t seq, int64_t end_ms, int32_t *status)
{
    for (;;) {
        usc_exec_rsp r;
        int64_t left = end_ms - mono_ms();
        struct pollfd p = { x->fd, POLLIN, 0 };
        ssize_t n;
        int pr;
        if (left <= 0) return 1;
        pr = poll(&p, 1, (int)left);
        if (pr < 0) {
            if (errno == EINTR) continue;
            goto disconnected;
        }
        if (pr == 0) return 1;
        n = recv(x->fd, &r, sizeof r, MSG_DONTWAIT | MSG_TRUNC);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) continue;
            goto disconnected;
        }
        if (n == 0) goto disconnected;
        if ((size_t)n != sizeof r || r.magic != USC_EXEC_MAGIC || r.len != sizeof r || r.seq != seq) {
            x->protocol_errors++;
            usc_exec_close(x);
            return -1;
        }
        *status = r.status;
        return 0;
    }
disconnected:
    x->disconnects++;
    usc_exec_close(x);
    return -1;
}

/* The hello on the fresh connection, answered before end_ms (usc_exec.h, the handshake).  0: READY.  Else the
 * connection is closed: -EAGAIN NOT_READY, -EPROTO another status or a malformed answer, -ETIMEDOUT no answer in time,
 * -errno the connection failed. */
static int hello(usc_exec *x, int64_t end_ms)
{
    const usc_exec_hello h = { USC_EXEC_MAGIC, sizeof h, 0, USC_EXEC_VERSION, 0 };
    const uint64_t protocol_errors = x->protocol_errors;
    int32_t st = 0;
    int rc;

    x->hello_status = USC_EXEC_HELLO_NONE;
    x->hellos++;
    if (send(x->fd, &h, sizeof h, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof h) {
        rc = -errno;
        x->disconnects++;
        usc_exec_close(x);
        x->hellos_refused++;
        return rc;
    }
    rc = await(x, 0, end_ms, &st);
    if (rc != 0) {
        if (rc > 0) usc_exec_close(x);   /* unanswered: a late answer must not meet the next record */
        x->hellos_refused++;
        return rc > 0 ? -ETIMEDOUT : x->protocol_errors != protocol_errors ? -EPROTO : -ECONNRESET;
    }
    x->hello_status = (uint32_t)st;
    if ((uint32_t)st == USC_EXEC_READY) return 0;
    usc_exec_close(x);
    x->hellos_refused++;
    return (uint32_t)st == USC_IORET_NOT_READY ? -EAGAIN : -EPROTO;
}

int usc_exec_connect(usc_exec *x, int wait_ms)
{
    const int64_t end = mono_ms() + (wait_ms > 0 ? wait_ms : 0);
    if (x->fd >= 0) return 0;
    for (;;) {
        int rc = try_connect(x);
        int64_t left;
        if (rc == 0) rc = hello(x, mono_ms() + USC_EXEC_ANSWER_MS);
        if (rc == 0) return 0;
        left = end - mono_ms();
        if (left <= 0) return rc;
        usleep((useconds_t)((left < 20 ? left : 20) * 1000));
    }
}

uint32_t usc_exec_call(usc_exec *x, const usc_transform *t, int answer_ms)
{
    const int64_t end = mono_ms() + (answer_ms > 0 ? answer_ms : 0);
    usc_exec_req q;
    int32_t st = 0;
    int rc;

    if (x->fd < 0 && (try_connect(x) < 0 || hello(x, end) < 0)) {   /* a connection carries requests once READY */
        x->not_ready++;
        return USC_IORET_NOT_READY;
    }
    if (x->outstanding) {                       /* the answer to a request this client stopped waiting for */
        rc = await(x, x->outstanding, end, &st);
        if (rc > 0) { x->timeouts++; return USC_IORET_TIMEOUT; }
        if (rc < 0) { x->not_ready++; return USC_IORET_NOT_READY; }
        x->outstanding = 0;
        x->drained++;
    }
    q.magic = USC_EXEC_MAGIC;
    q.len = sizeof q;
    q.seq = x->next_seq++;
    q.src_id = t->src_id;
    q.dst_id = t->dst_id;
    memcpy(q.tsd, t->tsd, sizeof q.tsd);
    if (send(x->fd, &q, sizeof q, MSG_NOSIGNAL | MSG_DONTWAIT) != (ssize_t)sizeof q) {
        x->disconnects++;
        usc_exec_close(x);
        x->not_ready++;
        return USC_IORET_NOT_READY;
    }
    x->sent++;
    rc = await(x, q.seq, end, &st);
    if (rc > 0) {
        x->outstanding = q.seq;
        x->timeouts++;
        return USC_IORET_TIMEOUT;
    }
    if (rc < 0) { x->not_ready++; return USC_IORET_NOT_READY; }
    x->answered++;
    return (uint32_t)st;
}
