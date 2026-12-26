/* pvg-scaler.c - the scaler executor's USC1 listener (pvg-scaler.h; D-MIRROR-PANEL-FREEZE block B2, lane L158).
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#define _GNU_SOURCE
#include "pvg-scaler.h"

#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

struct PvgScaler {
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    dev_t dev;                 /* identity of the socket file bound (removed at stop only if still it) */
    ino_t ino;
    int listen_fd;
    int conn_fd;               /* -1: no connection */
    bool conn_ready;           /* its hello was answered READY */
    int wake_fd;               /* eventfd: stop */
    pvg_scaler_exec_fn exec;
    pvg_scaler_ready_fn ready;
    pvg_scaler_log_fn log;
    void *opaque;
    pthread_t thread;
    pthread_mutex_t lock;      /* stats, finished, abandoned */
    pthread_cond_t done;       /* CLOCK_MONOTONIC: finished */
    bool finished;             /* the thread has closed its connection and is returning */
    bool abandoned;            /* stop timed out: the thread frees x itself */
    PvgScalerStats stats;
};

static void scaler_free(PvgScaler *x)
{
    close(x->listen_fd);
    close(x->wake_fd);
    pthread_cond_destroy(&x->done);
    pthread_mutex_destroy(&x->lock);
    free(x);
}

static void scaler_log(PvgScaler *x, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void scaler_log(PvgScaler *x, const char *fmt, ...)
{
    char line[512];
    va_list ap;

    if (!x->log) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    x->log(x->opaque, line);
}

static uint32_t load32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, sizeof v);   /* every host target is little-endian, as the record */
    return v;
}

static uint64_t load64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static void close_connection(PvgScaler *x)
{
    if (x->conn_fd >= 0) {
        close(x->conn_fd);
        x->conn_fd = -1;
    }
    x->conn_ready = false;
}

static uint64_t count_up(PvgScaler *x, uint64_t *counter)
{
    pthread_mutex_lock(&x->lock);
    const uint64_t n = ++*counter;
    pthread_mutex_unlock(&x->lock);
    return n;
}

static bool answer(PvgScaler *x, uint64_t seq, int32_t status)
{
    uint8_t r[PVG_SCALER_RESPONSE_SIZE];
    const uint32_t magic = PVG_SCALER_MAGIC, len = PVG_SCALER_RESPONSE_SIZE;

    memcpy(r + 0, &magic, 4);
    memcpy(r + 4, &len, 4);
    memcpy(r + 8, &seq, 8);
    memcpy(r + 16, &status, 4);
    /* bounded: never waits for the peer (an answer inside the exec callback's custody holds a root host work) */
    if (send(x->conn_fd, r, sizeof r, MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)sizeof r) {
        return true;
    }
    const uint64_t n = count_up(x, &x->stats.answer_errors);
    if ((n & (n - 1)) == 0) {
        scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] answer to seq %llu not sent (%s); connection closed (%llu so far)",
                   (unsigned long long)seq, strerror(errno), (unsigned long long)n);
    }
    return false;
}

/* The request in execution's answer (pvg-scaler.h): on the listener thread's stack for one request. */
struct PvgScalerAnswer {
    PvgScaler *x;
    uint64_t seq;
    bool answered;
    bool sent;
};

bool pvg_scaler_answer(PvgScalerAnswer *a, int32_t status)
{
    if (!a || a->answered) {
        return false;
    }
    a->answered = true;
    a->sent = answer(a->x, a->seq, status);
    return a->sent;
}

/* A well-sized hello: false when the connection is to be closed. */
static bool serve_hello(PvgScaler *x, const uint8_t *q, uint64_t seq)
{
    const uint32_t version = load32(q + 16), flags = load32(q + 20);

    count_up(x, &x->stats.hellos);
    /* the hello's seq is 0 (usc_exec.h); another seq is a malformed record (audit decision 20261219T135556Z
     * finding 4: it never opens the connection for requests, and the readiness is not asked) */
    if (seq != 0 || version != PVG_SCALER_VERSION || flags != 0) {
        const int32_t status = seq == 0 && version != PVG_SCALER_VERSION ? PVG_SCALER_UNSUPPORTED
                                                                         : PVG_SCALER_BAD_ARGUMENT;
        const uint64_t n = count_up(x, &x->stats.malformed);
        if ((n & (n - 1)) == 0) {
            scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] unusable USC1 hello (seq %llu, version %u, flags 0x%x): "
                       "answered 0x%08x, connection closed (%llu malformed so far)", (unsigned long long)seq, version,
                       flags, (uint32_t)status, (unsigned long long)n);
        }
        (void)answer(x, seq, status);
        return false;
    }
    const int32_t status = x->ready(x->opaque);   /* its reason, when not READY, is the callback's to report */
    if (!answer(x, seq, status)) {
        return false;
    }
    if (status != PVG_SCALER_OK) {
        count_up(x, &x->stats.not_ready);
        return false;
    }
    x->conn_ready = true;
    return true;
}

/* One message from the connection: false when the connection is to be closed. */
static bool serve_one(PvgScaler *x)
{
    uint8_t q[PVG_SCALER_REQUEST_SIZE];
    ssize_t n;

    do {
        n = recv(x->conn_fd, q, sizeof q, MSG_TRUNC);
    } while (n < 0 && errno == EINTR);
    if (n <= 0) {
        return false;   /* the peer closed (or a socket error): the next connection is accepted */
    }
    const uint32_t magic = (size_t)n >= 4 ? load32(q) : 0, len = (size_t)n >= 8 ? load32(q + 4) : 0;
    const uint64_t seq = (size_t)n >= 16 ? load64(q + 8) : 0;
    const bool hello = (size_t)n == PVG_SCALER_HELLO_SIZE && magic == PVG_SCALER_MAGIC && len == PVG_SCALER_HELLO_SIZE;
    const bool request = (size_t)n == PVG_SCALER_REQUEST_SIZE && magic == PVG_SCALER_MAGIC &&
                         len == PVG_SCALER_REQUEST_SIZE;
    if (!hello && !request) {
        const uint64_t count = count_up(x, &x->stats.malformed);
        if ((count & (count - 1)) == 0) {
            scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] malformed USC1 request (%zd bytes, magic 0x%08x, len 0x%x, "
                       "seq %llu): answered 0x%08x, connection closed (%llu so far)", n, magic, len,
                       (unsigned long long)seq, (uint32_t)PVG_SCALER_BAD_ARGUMENT, (unsigned long long)count);
        }
        (void)answer(x, seq, PVG_SCALER_BAD_ARGUMENT);
        return false;
    }
    if (hello) {
        return serve_hello(x, q, seq);
    }
    if (!x->conn_ready) {
        const uint64_t count = count_up(x, &x->stats.no_hello);
        if ((count & (count - 1)) == 0) {
            scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] request before the hello (seq %llu): answered 0x%08x, "
                       "connection closed (%llu so far)", (unsigned long long)seq, (uint32_t)PVG_SCALER_BAD_ARGUMENT,
                       (unsigned long long)count);
        }
        (void)answer(x, seq, PVG_SCALER_BAD_ARGUMENT);
        return false;
    }
    PvgScalerAnswer a = { .x = x, .seq = seq };
    x->exec(x->opaque, load32(q + 16), load32(q + 20), q + 24, PVG_SCALER_TSD_SIZE, &a);
    count_up(x, &x->stats.requests);
    if (!a.answered) {   /* every request is answered: one the callback left unanswered is NOT_READY */
        const uint64_t count = count_up(x, &x->stats.unanswered);
        if ((count & (count - 1)) == 0) {
            scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] the executor returned without answering seq %llu: answered "
                       "0x%08x (%llu so far)", (unsigned long long)seq, (uint32_t)PVG_SCALER_NOT_READY,
                       (unsigned long long)count);
        }
        (void)pvg_scaler_answer(&a, PVG_SCALER_NOT_READY);
    }
    return a.sent;
}

static void *scaler_thread(void *opaque)
{
    PvgScaler *x = opaque;

    for (;;) {
        struct pollfd p[2] = {
            { .fd = x->wake_fd, .events = POLLIN },
            { .fd = x->conn_fd >= 0 ? x->conn_fd : x->listen_fd, .events = POLLIN },
        };
        if (poll(p, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            scaler_log(x, "[uniq-vgpu-ml][scaler][ERROR] poll: %s; the listener stops", strerror(errno));
            break;
        }
        if (p[0].revents) {
            break;   /* stop */
        }
        if (!p[1].revents) {
            continue;
        }
        if (x->conn_fd < 0) {
            const int fd = accept4(x->listen_fd, NULL, NULL, SOCK_CLOEXEC);
            if (fd >= 0) {
                x->conn_fd = fd;
                x->conn_ready = false;
                const uint64_t n = count_up(x, &x->stats.connections);
                if ((n & (n - 1)) == 0) {
                    scaler_log(x, "[uniq-vgpu-ml][scaler] client connected (connection %llu)", (unsigned long long)n);
                }
            }
            continue;
        }
        if (!serve_one(x)) {
            close_connection(x);
        }
    }
    close_connection(x);
    pthread_mutex_lock(&x->lock);
    x->finished = true;
    const bool abandoned = x->abandoned;
    pthread_cond_broadcast(&x->done);
    pthread_mutex_unlock(&x->lock);
    if (abandoned) {
        scaler_free(x);   /* pvg_scaler_stop gave up waiting (detached): nobody else refers to x */
    }
    return NULL;
}

int pvg_scaler_start(const char *path, pvg_scaler_exec_fn exec, pvg_scaler_ready_fn ready, pvg_scaler_log_fn log,
                     void *opaque, PvgScaler **out)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    struct stat st;
    PvgScaler *x;
    int r;

    if (!path || !*path || !exec || !ready || !out) {
        return -EINVAL;
    }
    if (strlen(path) >= sizeof sa.sun_path) {
        return -ENAMETOOLONG;
    }
    memcpy(sa.sun_path, path, strlen(path) + 1);
    if (lstat(path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            return -EEXIST;   /* never replace a file that is not a socket */
        }
        const int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
        if (probe < 0) {
            return -errno;
        }
        r = connect(probe, (struct sockaddr *)&sa, sizeof sa);
        const int e = errno;
        close(probe);
        if (r == 0 || e == EPROTOTYPE) {
            return -EADDRINUSE;   /* a live listener is there */
        }
        if (e != ECONNREFUSED) {
            return -e;
        }
        if (unlink(path) != 0 && errno != ENOENT) {
            return -errno;   /* a stale socket file (no listener behind it) that cannot be replaced */
        }
    }
    x = calloc(1, sizeof *x);
    if (!x) {
        return -ENOMEM;
    }
    memcpy(x->path, path, strlen(path) + 1);
    x->exec = exec;
    x->ready = ready;
    x->log = log;
    x->opaque = opaque;
    x->conn_fd = -1;
    x->wake_fd = -1;
    pthread_mutex_init(&x->lock, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&x->done, &ca);
    pthread_condattr_destroy(&ca);
    x->listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (x->listen_fd < 0) {
        r = -errno;
        goto fail;
    }
    if (bind(x->listen_fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
        r = -errno;
        goto fail;
    }
    if (lstat(path, &st) != 0) {
        r = -errno;
        goto fail_unlink;
    }
    x->dev = st.st_dev;
    x->ino = st.st_ino;
    if (listen(x->listen_fd, 4) != 0) {
        r = -errno;
        goto fail_unlink;
    }
    x->wake_fd = eventfd(0, EFD_CLOEXEC);
    if (x->wake_fd < 0) {
        r = -errno;
        goto fail_unlink;
    }
    r = pthread_create(&x->thread, NULL, scaler_thread, x);
    if (r != 0) {
        r = -r;
        goto fail_unlink;
    }
    pthread_setname_np(x->thread, "uvg-scaler-lsn");
    *out = x;
    return 0;

fail_unlink:
    unlink(path);
fail:
    if (x->wake_fd >= 0) {
        close(x->wake_fd);
    }
    if (x->listen_fd >= 0) {
        close(x->listen_fd);
    }
    pthread_cond_destroy(&x->done);
    pthread_mutex_destroy(&x->lock);
    free(x);
    return r;
}

int pvg_scaler_stop(PvgScaler *x, int bound_ms)
{
    struct stat st;
    struct timespec until;
    const uint64_t one = 1;

    if (!x) {
        return 0;
    }
    /* no new client from here on: the socket file goes first (only if it is still the one bound) */
    if (lstat(x->path, &st) == 0 && st.st_dev == x->dev && st.st_ino == x->ino) {
        unlink(x->path);
    }
    while (write(x->wake_fd, &one, sizeof one) < 0 && errno == EINTR) {
    }
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += (long)(bound_ms > 0 ? bound_ms : 0) * 1000000L;
    until.tv_sec += until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&x->lock);
    while (!x->finished && pthread_cond_timedwait(&x->done, &x->lock, &until) != ETIMEDOUT) {
    }
    if (!x->finished) {
        /* a request still in execution: never interrupted; its exec callback answers it, then the thread frees x */
        const pthread_t thread = x->thread;
        x->abandoned = true;
        pthread_mutex_unlock(&x->lock);
        pthread_detach(thread);
        return -ETIMEDOUT;
    }
    pthread_mutex_unlock(&x->lock);
    pthread_join(x->thread, NULL);
    scaler_free(x);
    return 0;
}

void pvg_scaler_stats(PvgScaler *x, PvgScalerStats *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof *out);
    if (!x) {
        return;
    }
    pthread_mutex_lock(&x->lock);
    *out = x->stats;
    pthread_mutex_unlock(&x->lock);
}
