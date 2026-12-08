/* Candidate byte-counted qdev-host log service. Host-only production wiring
 * is under review; core/shim routing and integration gates remain separate. */
#define _GNU_SOURCE
#include "qdp-host-async.h"
#include "qdp-log-frame.h"
#include "qdp-log-format.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define QDP_HOST_ASYNC_MAX_RECORDS 4096u
#define QDP_HOST_ASYNC_MAX_BYTES (1024u * 1024u)
#define QDP_HOST_BOOTSTRAP_RECORDS 64u

typedef struct HostRecord {
    qdp_host_sink_status_v1 *status; /* caller keeps this alive to process exit */
    size_t offset, length;
    uint64_t sequence;
    int level;
} HostRecord;

typedef struct HostLogger {
    pthread_mutex_t lock;
    int wake_fd, drain_fd, sink_fd;
    size_t max_records, max_bytes, count, head, tail, bytes, byte_head, byte_tail;
    size_t frame_bound;
    uint64_t sequence;
    uint64_t completed_sequence, drain_target;
    /* Exit handover (qdp_host_async_handover_v1): handover is set under lock, and once it is set the consumer pops no
     * further record; in_emit marks the consumer between its pop and that record's last sink write.  Both are also
     * read and written with sequentially consistent atomics, so the consumer's completion takes no lock. */
    bool handover, in_emit;
    uint64_t admit_waits, admit_refused, admit_max_ns; /* QDP_HOST_LOG_ADMIT_WAIT admissions, atomics */
    HostRecord *records;
    unsigned char *arena;
    qdp_host_sink_status_v1 *global_status;
    /* D-W6-LOG-FMTDOMAIN: the host-global page of the markers host_vsubmit queues for out-of-domain formats; it lives
     * as long as the logger (to process exit), so a queued marker's status pointer stays valid */
    qdp_host_sink_status_v1 marker_status;
    uint64_t reported_host_drops; /* consumer only */
    qdp_host_async_sink_write_v1 sink_write;
    void *sink_cookie;
} HostLogger;

/* No allocation, fd or thread is needed before affinity setup. */
static HostRecord bootstrap_records[QDP_HOST_BOOTSTRAP_RECORDS];
static unsigned char bootstrap_arena[QDP_HOST_ASYNC_MAX_BYTES];
static HostLogger bootstrap_logger = {
    .lock = PTHREAD_MUTEX_INITIALIZER, .wake_fd = -1, .drain_fd = -1,
    .max_records = QDP_HOST_BOOTSTRAP_RECORDS, .max_bytes = QDP_HOST_ASYNC_MAX_BYTES,
    .records = bootstrap_records, .arena = bootstrap_arena,
    .marker_status = { .size = sizeof(qdp_host_sink_status_v1), .version = QDP_HOST_ASYNC_V1 },
};
static int bootstrap_claimed, bootstrap_activated;

static bool status_valid(const qdp_host_sink_status_v1 *status)
{
    return status && status->version == QDP_HOST_ASYNC_V1 &&
           status->size >= sizeof(*status);
}

static void count_inc(uint64_t *value)
{
    __atomic_fetch_add(value, 1, __ATOMIC_RELAXED);
}

/* Native-test seams (tests/w6-host-logger, -DQDP_HOST_ASYNC_TEST_HOOKS), no-ops in every other build: the consumer
 * parks before its next pop (a consumer thread that is not scheduled), or inside its pop with the queue lock held (a
 * producer's admission contends with it). */
#ifdef QDP_HOST_ASYNC_TEST_HOOKS
void qdp_host_async_test_consumer_gate(void);
void qdp_host_async_test_pop_locked(void);
uint64_t qdp_host_async_test_admit_wait_ns(void);   /* 0: the production bound */
#define QDP_HOST_ASYNC_TEST_CONSUMER_GATE() qdp_host_async_test_consumer_gate()
#define QDP_HOST_ASYNC_TEST_POP_LOCKED() qdp_host_async_test_pop_locked()
#define QDP_HOST_ASYNC_TEST_ADMIT_WAIT_NS() qdp_host_async_test_admit_wait_ns()
#else
#define QDP_HOST_ASYNC_TEST_CONSUMER_GATE() ((void)0)
#define QDP_HOST_ASYNC_TEST_POP_LOCKED() ((void)0)
#define QDP_HOST_ASYNC_TEST_ADMIT_WAIT_NS() 0ull
#endif

/* QDP_HOST_LOG_ADMIT_WAIT: the owner's host-global record waits for a contended queue lock at most this long.  The
 * lock is held only for a pop's or an admission's copy, never across a sink write. */
#define QDP_HOST_ASYNC_ADMIT_WAIT_NS 2000000ull

static void wake_consumer(HostLogger *logger)
{
    uint64_t one = 1;
    int fd = __atomic_load_n(&logger->wake_fd, __ATOMIC_ACQUIRE);
    if (fd < 0) return; /* queued before the post-affinity worker exists */
    /* eventfd is nonblocking. EAGAIN means the consumer is already signaled;
     * even if interrupted, the consumer's bounded poll retries the queue. */
    (void)write(fd, &one, sizeof(one));
}

static void arena_copy_in(HostLogger *logger, const void *input, size_t length)
{
    size_t first = logger->max_bytes - logger->byte_tail;
    if (first > length) first = length;
    if (first) memcpy(logger->arena + logger->byte_tail, input, first);
    if (length > first) memcpy(logger->arena, (const unsigned char *)input + first, length - first);
    logger->byte_tail = (logger->byte_tail + length) % logger->max_bytes;
}

/* A NULL body removes only bounded metadata, used after the exit deadline.  The consumer pops with consumer set: it
 * then takes nothing after an exit handover, and is marked in_emit until consumer_done. */
static void queue_take_locked(HostLogger *logger, HostRecord *record, unsigned char *body)
{
    size_t first;
    *record = logger->records[logger->head];
    first = logger->max_bytes - record->offset;
    if (first > record->length) first = record->length;
    if (body && first) memcpy(body, logger->arena + record->offset, first);
    if (body && record->length > first) memcpy(body + first, logger->arena, record->length - first);
    logger->head = (logger->head + 1) % logger->max_records;
    logger->count--;
    logger->bytes -= record->length;
    logger->byte_head = (logger->byte_head + record->length) % logger->max_bytes;
}

static bool queue_pop_as(HostLogger *logger, HostRecord *record, unsigned char *body, bool consumer)
{
    pthread_mutex_lock(&logger->lock);
    if (!logger->count || (consumer && logger->handover)) { pthread_mutex_unlock(&logger->lock); return false; }
    if (consumer) QDP_HOST_ASYNC_TEST_POP_LOCKED();
    if (consumer) __atomic_store_n(&logger->in_emit, true, __ATOMIC_SEQ_CST);
    queue_take_locked(logger, record, body);
    pthread_mutex_unlock(&logger->lock);
    return true;
}

/* The queue lock by a monotonic deadline, or not at all (a deadline already past: only a free lock is taken). */
static bool lock_by(HostLogger *logger, const struct timespec *deadline)
{
    return pthread_mutex_clocklock(&logger->lock, CLOCK_MONOTONIC, deadline) == 0;
}

/* The exit handover's pop: 1 popped, 0 the queue is empty, -1 the lock was not had by the deadline. */
static int queue_pop_by(HostLogger *logger, HostRecord *record, unsigned char *body, const struct timespec *deadline)
{
    if (!lock_by(logger, deadline)) return -1;
    if (!logger->count) { pthread_mutex_unlock(&logger->lock); return 0; }
    queue_take_locked(logger, record, body);
    pthread_mutex_unlock(&logger->lock);
    return 1;
}

static bool queue_pop(HostLogger *logger, HostRecord *record, unsigned char *body)
{
    return queue_pop_as(logger, record, body, false);
}

/* The consumer has finished every sink write for its popped record.  After a handover the exit thread waits on the
 * drain eventfd for exactly this.  Store, then load (both seq_cst) against the handover's store-then-load: either the
 * exit thread sees in_emit cleared, or this sees handover and signals. */
static void consumer_done(HostLogger *logger)
{
    __atomic_store_n(&logger->in_emit, false, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&logger->handover, __ATOMIC_SEQ_CST)) {
        uint64_t one = 1;
        (void)write(logger->drain_fd, &one, sizeof(one));
    }
}

static ssize_t write_frame(void *opaque, const void *bytes, size_t len)
{
    HostLogger *logger = opaque;
    return logger->sink_write(logger->sink_cookie, logger->sink_fd, bytes, len);
}

static void report_host_drops(HostLogger *logger, uint64_t sequence)
{
    qdp_host_sink_status_v1 *status = logger->global_status;
    uint64_t dropped = 0;
    for (size_t level = 0; level < sizeof(status->sink_dropped) / sizeof(status->sink_dropped[0]); ++level) {
        dropped += __atomic_load_n(&status->admission_dropped[level], __ATOMIC_RELAXED);
        dropped += __atomic_load_n(&status->sink_dropped[level], __ATOMIC_RELAXED);
    }
    uint64_t pending = dropped - logger->reported_host_drops;
    if (!pending) return;

    char body[64];
    int len = snprintf(body, sizeof(body), "host-drop-summary dropped=%" PRIu64, pending);
    if (len < 0 || (size_t)len >= sizeof(body)) return;
    /* A separate writer label keeps the summary out of the accepted queue's
     * sequence space, even though it refers to the record that saw recovery. */
    qdp_log_frame_result result = qdp_log_frame_emit(write_frame, logger, logger->frame_bound,
                                                      "host-summary level=2", sequence, body, (size_t)len);
    if (result.positive_short) {
        __atomic_fetch_add(&status->sink_fragments_dropped[2], result.positive_short, __ATOMIC_RELAXED);
    }
    if (!result.dropped) logger->reported_host_drops = dropped;
}

static void *consumer_main(void *opaque)
{
    HostLogger *logger = opaque;
    struct pollfd wake = { .fd = logger->wake_fd, .events = POLLIN };
    unsigned char body[QDP_LOG_RECORD_MAX];
    HostRecord record;
    for (;;) {
        QDP_HOST_ASYNC_TEST_CONSUMER_GATE();
        if (queue_pop_as(logger, &record, body, true)) {
            char identity[96];
            if (record.status->owner_id)
                snprintf(identity, sizeof(identity), "core #%llu level=%d",
                         (unsigned long long)record.status->owner_id, record.level);
            else snprintf(identity, sizeof(identity), "host level=%d", record.level);
            qdp_log_frame_result result = qdp_log_frame_emit(write_frame, logger, logger->frame_bound,
                                                              identity, record.sequence, body, record.length);
            if (result.dropped) {
                __atomic_fetch_add(&record.status->sink_fragments_dropped[record.level],
                                   result.positive_short, __ATOMIC_RELAXED);
                count_inc(&record.status->sink_dropped[record.level]);
            } else count_inc(&record.status->delivered[record.level]);
            __atomic_store_n(&logger->completed_sequence, record.sequence, __ATOMIC_RELEASE);
            uint64_t target = __atomic_load_n(&logger->drain_target, __ATOMIC_ACQUIRE);
            if (target && record.sequence >= target && logger->drain_fd >= 0) {
                uint64_t one = 1;
                (void)write(logger->drain_fd, &one, sizeof(one));
            }
            /* Recovery reporting is best effort. A summary is never part of
             * the original-record completion frontier that an exit waits on. */
            if (!result.dropped) report_host_drops(logger, record.sequence);
            consumer_done(logger);
            continue;
        }
        if (poll(&wake, 1, 250) > 0) {
            uint64_t ignored;
            (void)read(logger->wake_fd, &ignored, sizeof(ignored));
        }
    }
    return NULL;
}

int qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *global_status, void **out)
{
    if (!out) return -EINVAL;
    *out = NULL;
    if (!status_valid(global_status) || global_status->owner_id) return -EINVAL;
    if (__atomic_exchange_n(&bootstrap_claimed, 1, __ATOMIC_ACQ_REL)) return -EALREADY;
    bootstrap_logger.global_status = global_status;
    *out = &bootstrap_logger;
    return 0;
}

int qdp_host_async_activate_v1(void *opaque, int sink_fd,
                               qdp_host_async_sink_write_v1 sink_write, void *sink_cookie)
{
    HostLogger *logger = opaque;
    struct stat st;
    pthread_t thread;
    size_t bound = QDP_LOG_FRAME_MAX;
    int fd, drain_fd, error;
    if (logger != &bootstrap_logger || !sink_write || sink_fd < 0 ||
        !__atomic_load_n(&bootstrap_claimed, __ATOMIC_ACQUIRE)) return -EINVAL;
    if (fstat(sink_fd, &st) < 0) return -errno;
    if (S_ISFIFO(st.st_mode)) {
        long pipe_bound = fpathconf(sink_fd, _PC_PIPE_BUF);
        if (pipe_bound < 128) return -EINVAL;
        if ((size_t)pipe_bound < bound) bound = (size_t)pipe_bound;
    }
    if (__atomic_exchange_n(&bootstrap_activated, 1, __ATOMIC_ACQ_REL)) return -EALREADY;
    fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (fd < 0) { error = errno; goto fail_claim; }
    drain_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (drain_fd < 0) { error = errno; close(fd); goto fail_claim; }
    logger->sink_fd = sink_fd;
    logger->sink_write = sink_write;
    logger->sink_cookie = sink_cookie;
    logger->frame_bound = bound;
    logger->drain_fd = drain_fd;
    __atomic_store_n(&logger->wake_fd, fd, __ATOMIC_RELEASE);
    error = pthread_create(&thread, NULL, consumer_main, logger);
    if (error) {
        __atomic_store_n(&logger->wake_fd, -1, __ATOMIC_RELEASE);
        close(fd);
        close(drain_fd);
        logger->drain_fd = -1;
        goto fail_claim;
    }
    pthread_detach(thread);
    wake_consumer(logger); /* initial records predate eventfd */
    return 0;
fail_claim:
    __atomic_store_n(&bootstrap_activated, 0, __ATOMIC_RELEASE);
    return -error;
}

int qdp_host_async_drain_v1(void *opaque, unsigned timeout_ms)
{
    HostLogger *logger = opaque;
    struct pollfd completion;
    uint64_t target;
    int result;
    if (!logger || logger->drain_fd < 0) return -EINVAL;
    if (timeout_ms > 200) timeout_ms = 200;
    target = __atomic_load_n(&logger->sequence, __ATOMIC_ACQUIRE);
    if (!target) return 0;
    __atomic_store_n(&logger->drain_target, target, __ATOMIC_RELEASE);
    if (__atomic_load_n(&logger->completed_sequence, __ATOMIC_ACQUIRE) >= target) return 0;
    completion = (struct pollfd){ .fd = logger->drain_fd, .events = POLLIN };
    result = poll(&completion, 1, (int)timeout_ms); /* exactly one bounded wait */
    if (__atomic_load_n(&logger->completed_sequence, __ATOMIC_ACQUIRE) >= target) return 0;
    return result < 0 ? -errno : -ETIMEDOUT;
}

typedef struct PreworkerSink {
    int fd;
    bool socket, usable, saw_epipe;
    struct timespec deadline;
} PreworkerSink;

/* A nonblocking syscall per chunk. The frame helper may retry EINTR, but this
 * check applies the same deadline to each retry and never retries short/EAGAIN. */
static bool preworker_can_start(void *opaque)
{
    PreworkerSink *sink = opaque;
    struct timespec now;
    if (!sink->usable || clock_gettime(CLOCK_MONOTONIC, &now) != 0 ||
        now.tv_sec > sink->deadline.tv_sec ||
        (now.tv_sec == sink->deadline.tv_sec && now.tv_nsec >= sink->deadline.tv_nsec)) {
        errno = EAGAIN;
        return false;
    }
    return true;
}

static ssize_t preworker_write(void *opaque, const void *bytes, size_t len)
{
    PreworkerSink *sink = opaque;
    ssize_t result;
    if (!preworker_can_start(opaque)) return -1;
    result = sink->socket ? send(sink->fd, bytes, len, MSG_DONTWAIT | MSG_NOSIGNAL) :
                            write(sink->fd, bytes, len);
    if (result < 0 && errno == EPIPE) sink->saw_epipe = true;
    return result;
}

int qdp_host_async_preworker_flush_v1(void *opaque, int sink_fd)
{
    HostLogger *logger = opaque;
    PreworkerSink sink = { .fd = -1 };
    struct stat st;
    struct timespec now;
    HostRecord record;
    unsigned char body[QDP_LOG_RECORD_MAX];
    size_t bound = QDP_LOG_FRAME_MAX;
    sigset_t set, old, pending;
    bool masked = false, had_sigpipe = false;
    if (logger != &bootstrap_logger || sink_fd < 0 ||
        !__atomic_load_n(&bootstrap_claimed, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&bootstrap_activated, __ATOMIC_ACQUIRE)) return -EINVAL;
    if (clock_gettime(CLOCK_MONOTONIC, &now) == 0) {
        sink.deadline = now;
        sink.deadline.tv_nsec += 200000000L;
        if (sink.deadline.tv_nsec >= 1000000000L) { sink.deadline.tv_sec++; sink.deadline.tv_nsec -= 1000000000L; }
        if (fstat(sink_fd, &st) == 0 && S_ISSOCK(st.st_mode)) {
            sink.fd = sink_fd;
            sink.socket = sink.usable = true;
        } else if (fstat(sink_fd, &st) == 0 && S_ISFIFO(st.st_mode)) {
            char path[64];
            long pipe_bound = fpathconf(sink_fd, _PC_PIPE_BUF);
            if (pipe_bound >= 128) {
                if ((size_t)pipe_bound < bound) bound = (size_t)pipe_bound;
                snprintf(path, sizeof(path), "/proc/self/fd/%d", sink_fd);
                sink.fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
                if (sink.fd >= 0) {
                    sigemptyset(&set); sigaddset(&set, SIGPIPE);
                    if (pthread_sigmask(SIG_BLOCK, &set, &old) == 0) {
                        masked = true;
                        if (sigpending(&pending) == 0) had_sigpipe = sigismember(&pending, SIGPIPE) == 1;
                        sink.usable = true;
                    }
                }
            }
        }
    }
    for (;;) {
        bool within_deadline = preworker_can_start(&sink);
        if (!queue_pop(logger, &record, within_deadline ? body : NULL)) break;
        if (!within_deadline || !preworker_can_start(&sink)) {
            count_inc(&record.status->sink_dropped[record.level]);
            continue; /* deadline or unqualified sink: metadata only */
        }
        char identity[96];
        if (record.status->owner_id)
            snprintf(identity, sizeof(identity), "core #%llu level=%d",
                     (unsigned long long)record.status->owner_id, record.level);
        else snprintf(identity, sizeof(identity), "host level=%d", record.level);
        qdp_log_frame_result result = qdp_log_frame_emit_controlled(preworker_write, &sink,
                                                                     preworker_can_start, bound, identity,
                                                                     record.sequence, body, record.length);
        if (result.dropped) {
            __atomic_fetch_add(&record.status->sink_fragments_dropped[record.level],
                               result.positive_short, __ATOMIC_RELAXED);
            count_inc(&record.status->sink_dropped[record.level]);
        } else count_inc(&record.status->delivered[record.level]);
    }
    if (masked) {
        if (sink.saw_epipe && !had_sigpipe) {
            struct timespec zero = { 0, 0 };
            (void)sigtimedwait(&set, NULL, &zero);
        }
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }
    if (!sink.socket && sink.fd >= 0) close(sink.fd);
    return 0;
}

/* The exit handover (D9; R3: audit HOLD 20261208T115947Z findings 2 and 3).  Its writer thread does the handover;
 * the exit thread only waits, at most to the deadline, for that thread's result.  Every wait of the writer is bounded
 * by the same deadline (the queue lock, the consumer's in-flight record, each write attempt) except a sink call that
 * blocks after it has begun (a regular file's write(2)): that one holds only the writer, never the exit thread.  The
 * job is owned by both threads and freed by the last; its body buffer is the writer's alone. */
typedef struct ExitHandover {
    HostLogger *logger;
    struct timespec deadline;
    int done_fd;                       /* eventfd: the writer's result is published */
    int result, refs;                  /* atomics */
    unsigned char body[QDP_LOG_RECORD_MAX];
} ExitHandover;

static void handover_unref(ExitHandover *h)
{
    if (__atomic_sub_fetch(&h->refs, 1, __ATOMIC_ACQ_REL)) return;
    close(h->done_fd);
    free(h);
}

static long ms_until(const struct timespec *deadline)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return 0;
    long ms = (long)(deadline->tv_sec - now.tv_sec) * 1000L + (deadline->tv_nsec - now.tv_nsec) / 1000000L;
    return ms > 0 ? ms : 0;
}

static bool handover_can_start(void *opaque)
{
    ExitHandover *h = opaque;
    if (ms_until(&h->deadline) > 0) return true;
    errno = EAGAIN;
    return false;
}

/* every attempt, so also each EINTR retry of a chunk (qdp_log_frame_emit_controlled), starts only before the deadline */
static ssize_t handover_write(void *opaque, const void *bytes, size_t len)
{
    ExitHandover *h = opaque;
    if (!handover_can_start(h)) return -1;
    return write_frame(h->logger, bytes, len);
}

/* The writer thread's handover: 0 every remaining record delivered; -ETIMEDOUT incomplete at the deadline (the queue
 * not taken over, the consumer's record still in flight, or records dropped and counted sink_dropped).  A record
 * left queued stays accepted and undelivered; none is counted delivered unless its every chunk was written. */
static int handover_run(ExitHandover *h)
{
    HostLogger *logger = h->logger;
    HostRecord record;
    bool busy, lost = false;
    /* The consumer is late or stuck.  Take the queue over from it: it pops nothing more; the writer writes only once
     * no record of the consumer's is in flight, so every record is written once, in sequence order.  A consumer that
     * holds the queue lock past the deadline keeps the queue: nothing is taken over. */
    if (!lock_by(logger, &h->deadline)) return -ETIMEDOUT;
    __atomic_store_n(&logger->handover, true, __ATOMIC_SEQ_CST);   /* after this the consumer's pop sees handover */
    pthread_mutex_unlock(&logger->lock);
    busy = __atomic_load_n(&logger->in_emit, __ATOMIC_SEQ_CST);
    while (busy) {
        struct pollfd done = { .fd = logger->drain_fd, .events = POLLIN };
        long left = ms_until(&h->deadline);
        if (!left) return -ETIMEDOUT; /* a stuck sink: the handover never writes beside it */
        if (poll(&done, 1, (int)left) > 0) {
            uint64_t ignored;
            (void)read(logger->drain_fd, &ignored, sizeof(ignored));
        }
        busy = __atomic_load_n(&logger->in_emit, __ATOMIC_SEQ_CST);
    }
    for (;;) {
        bool open = handover_can_start(h);
        int got = queue_pop_by(logger, &record, open ? h->body : NULL, &h->deadline);
        if (got < 0) return -ETIMEDOUT;   /* the lock not had by the deadline: the rest stays accepted, undelivered */
        if (!got) break;
        if (!open) {
            count_inc(&record.status->sink_dropped[record.level]);
            lost = true;
            continue; /* past the deadline: metadata only */
        }
        char identity[96];
        if (record.status->owner_id)
            snprintf(identity, sizeof(identity), "core #%llu level=%d",
                     (unsigned long long)record.status->owner_id, record.level);
        else snprintf(identity, sizeof(identity), "host level=%d", record.level);
        qdp_log_frame_result result = qdp_log_frame_emit_controlled(handover_write, h, handover_can_start,
                                                                     logger->frame_bound, identity,
                                                                     record.sequence, h->body, record.length);
        if (result.dropped) {
            __atomic_fetch_add(&record.status->sink_fragments_dropped[record.level],
                               result.positive_short, __ATOMIC_RELAXED);
            count_inc(&record.status->sink_dropped[record.level]);
            lost = true;
        } else count_inc(&record.status->delivered[record.level]);
        __atomic_store_n(&logger->completed_sequence, record.sequence, __ATOMIC_RELEASE);
    }
    return lost ? -ETIMEDOUT : 0;
}

static void *handover_main(void *opaque)
{
    ExitHandover *h = opaque;
    uint64_t one = 1;
    __atomic_store_n(&h->result, handover_run(h), __ATOMIC_RELEASE);
    (void)write(h->done_fd, &one, sizeof(one));
    handover_unref(h);
    return NULL;
}

int qdp_host_async_handover_v1(void *opaque)
{
    HostLogger *logger = opaque;
    ExitHandover *h;
    pthread_t thread;
    int error, result = -ETIMEDOUT;
    if (!logger || logger->drain_fd < 0) return -EINVAL;
    h = calloc(1, sizeof(*h));
    if (!h) return -ENOMEM;
    h->logger = logger;
    h->refs = 2;
    if (clock_gettime(CLOCK_MONOTONIC, &h->deadline) != 0) { error = errno; free(h); return -error; }
    h->deadline.tv_nsec += 200000000L;
    if (h->deadline.tv_nsec >= 1000000000L) { h->deadline.tv_sec++; h->deadline.tv_nsec -= 1000000000L; }
    h->done_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (h->done_fd < 0) { error = errno; free(h); return -error; }
    /* no writer: nothing is attempted, the queued records stay accepted and undelivered */
    error = pthread_create(&thread, NULL, handover_main, h);
    if (error) { close(h->done_fd); free(h); return -error; }
    pthread_detach(thread);
    for (;;) {                                     /* the exit thread's only wait: to the deadline */
        struct pollfd done = { .fd = h->done_fd, .events = POLLIN };
        if (poll(&done, 1, (int)ms_until(&h->deadline)) > 0) {
            result = __atomic_load_n(&h->result, __ATOMIC_ACQUIRE);
            break;
        }
        if (!ms_until(&h->deadline)) break;        /* not done by the deadline: incomplete (EINTR: wait the rest) */
    }
    handover_unref(h);
    return result;
}

int qdp_host_async_create_v1(const qdp_host_async_config_v1 *config, void **out)
{
    HostLogger *logger;
    pthread_t thread;
    struct stat st;
    int error;
    if (!out) return -EINVAL;
    *out = NULL;
    if (!config || config->size < sizeof(*config) || config->version != QDP_HOST_ASYNC_V1 ||
        !config->max_records || config->max_records > QDP_HOST_ASYNC_MAX_RECORDS ||
        !config->max_bytes || config->max_bytes > QDP_HOST_ASYNC_MAX_BYTES ||
        !status_valid(config->global_status) || !config->sink_write) return -EINVAL;
    logger = calloc(1, sizeof(*logger));
    if (!logger) return -ENOMEM;
    logger->wake_fd = -1;
    logger->drain_fd = -1;
    logger->marker_status = (qdp_host_sink_status_v1){ .size = sizeof(qdp_host_sink_status_v1),
                                                       .version = QDP_HOST_ASYNC_V1 };
    logger->records = calloc(config->max_records, sizeof(*logger->records));
    logger->arena = malloc(config->max_bytes);
    if (!logger->records || !logger->arena) { error = ENOMEM; goto fail_memory; }
    error = pthread_mutex_init(&logger->lock, NULL);
    if (error) goto fail_memory;
    logger->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (logger->wake_fd < 0) { error = errno; goto fail_mutex; }
    logger->drain_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (logger->drain_fd < 0) { error = errno; goto fail_fd; }
    logger->sink_fd = config->sink_fd;
    logger->max_records = config->max_records;
    logger->max_bytes = config->max_bytes;
    logger->global_status = config->global_status;
    logger->sink_write = config->sink_write;
    logger->sink_cookie = config->sink_cookie;
    logger->frame_bound = QDP_LOG_FRAME_MAX;
    if (!fstat(config->sink_fd, &st) && S_ISFIFO(st.st_mode)) {
        long pipe_bound = fpathconf(config->sink_fd, _PC_PIPE_BUF);
        if (pipe_bound < 128) { error = EINVAL; goto fail_drain_fd; }
        if ((size_t)pipe_bound < logger->frame_bound) logger->frame_bound = (size_t)pipe_bound;
    }
    error = pthread_create(&thread, NULL, consumer_main, logger);
    if (error) goto fail_drain_fd;
    pthread_detach(thread);
    *out = logger;
    return 0;
fail_drain_fd:
    close(logger->drain_fd);
fail_fd:
    close(logger->wake_fd);
fail_mutex:
    pthread_mutex_destroy(&logger->lock);
fail_memory:
    free(logger->records);
    free(logger->arena);
    free(logger);
    return -error;
}

/* A flagged owner record found the queue lock held: wait for it, bounded, and measure the wait. */
static bool admit_lock(HostLogger *logger)
{
    struct timespec start, deadline, end;
    uint64_t bound = QDP_HOST_ASYNC_TEST_ADMIT_WAIT_NS(), waited, max;
    if (!bound) bound = QDP_HOST_ASYNC_ADMIT_WAIT_NS;
    if (clock_gettime(CLOCK_MONOTONIC, &start) != 0) return false;
    deadline.tv_sec = start.tv_sec + (time_t)(bound / 1000000000ull);
    deadline.tv_nsec = start.tv_nsec + (long)(bound % 1000000000ull);
    if (deadline.tv_nsec >= 1000000000L) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000L; }
    int r = pthread_mutex_clocklock(&logger->lock, CLOCK_MONOTONIC, &deadline);
    clock_gettime(CLOCK_MONOTONIC, &end);
    waited = (uint64_t)(end.tv_sec - start.tv_sec) * 1000000000ull + (uint64_t)end.tv_nsec - (uint64_t)start.tv_nsec;
    count_inc(&logger->admit_waits);
    max = __atomic_load_n(&logger->admit_max_ns, __ATOMIC_RELAXED);
    while (waited > max && !__atomic_compare_exchange_n(&logger->admit_max_ns, &max, waited, false,
                                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
    if (r == 0) return true;
    count_inc(&logger->admit_refused);
    return false;
}

int qdp_host_async_admit_stats_v1(void *opaque, uint64_t *waits, uint64_t *refused, uint64_t *max_wait_ns)
{
    HostLogger *logger = opaque;
    if (!logger || !waits || !refused || !max_wait_ns) return -EINVAL;
    *waits = __atomic_load_n(&logger->admit_waits, __ATOMIC_RELAXED);
    *refused = __atomic_load_n(&logger->admit_refused, __ATOMIC_RELAXED);
    *max_wait_ns = __atomic_load_n(&logger->admit_max_ns, __ATOMIC_RELAXED);
    return 0;
}

int qdp_host_async_submit_v1(void *opaque, const qdp_host_async_record_v1 *record)
{
    HostLogger *logger = opaque;
    qdp_host_sink_status_v1 *status;
    size_t kept, marker_len = 0, stored;
    char marker[80];
    bool oversize, upstream_counted = false, invalid = false;
    int level, n;
    if (!logger || !record || record->size < sizeof(*record) ||
        !(status = record->status) || !status_valid(status) || record->level < 0 || record->level > 3 ||
        (!record->body && record->body_len)) return QDP_HOST_LOG_DROPPED;
    level = record->level;
    kept = record->body_len > QDP_LOG_INPUT_MAX ? QDP_LOG_INPUT_MAX : record->body_len;
    oversize = false;
    /* The admission wait is the owner's own (host-global) records' only; a per-core page is refused and counted. */
    bool admit_wait = record->flags == QDP_HOST_LOG_ADMIT_WAIT;
    if (record->flags && (!admit_wait || status->owner_id)) invalid = true;
    else if (record->version == QDP_HOST_ASYNC_V1) {
        invalid = record->total_len != QDP_HOST_LOG_TOTAL_UNKNOWN &&
                  (record->total_len < record->body_len ||
                   (record->total_len > record->body_len && record->body_len < QDP_LOG_INPUT_MAX));
        oversize = record->body_len > QDP_LOG_INPUT_MAX ||
                   (record->total_len != QDP_HOST_LOG_TOTAL_UNKNOWN && record->total_len > QDP_LOG_INPUT_MAX);
    } else if (record->version == QDP_HOST_ASYNC_RECORD_V2 &&
               record->size >= sizeof(qdp_host_async_record_v2)) {
        const qdp_host_async_record_v2 *v2 = (const qdp_host_async_record_v2 *)record;
        invalid = (v2->accounting_flags & ~QDP_HOST_LOG_UPSTREAM_COUNTED) != 0;
        upstream_counted = (v2->accounting_flags & QDP_HOST_LOG_UPSTREAM_COUNTED) != 0;
        if (v2->provenance == QDP_HOST_LOG_COMPLETE) {
            invalid |= record->body_len > QDP_LOG_INPUT_MAX || upstream_counted ||
                       (record->total_len != QDP_HOST_LOG_TOTAL_UNKNOWN && record->total_len != record->body_len);
        } else if (v2->provenance == QDP_HOST_LOG_OVERSIZE_UNKNOWN) {
            oversize = true;
            invalid |= record->body_len != QDP_LOG_INPUT_MAX || record->total_len != QDP_HOST_LOG_TOTAL_UNKNOWN;
        } else if (v2->provenance == QDP_HOST_LOG_OVERSIZE_EXACT) {
            oversize = true;
            invalid |= record->body_len != QDP_LOG_INPUT_MAX || record->total_len == QDP_HOST_LOG_TOTAL_UNKNOWN ||
                       record->total_len <= QDP_LOG_INPUT_MAX;
        } else invalid = true;
        if (upstream_counted && !status->owner_id) invalid = true;
    } else invalid = true;
    if (invalid || (oversize && kept != QDP_LOG_INPUT_MAX)) {
        count_inc(&status->admission_dropped[level]);
        return QDP_HOST_LOG_DROPPED;
    }
    if (oversize) {
        if (!upstream_counted) count_inc(&status->oversize[level]);
        if (record->total_len == QDP_HOST_LOG_TOTAL_UNKNOWN)
            n = snprintf(marker, sizeof(marker), " [oversize total>=16385]");
        else n = snprintf(marker, sizeof(marker), " [oversize total=%llu]", (unsigned long long)record->total_len);
        if (n < 0 || (size_t)n >= sizeof(marker)) { count_inc(&status->admission_dropped[level]); return QDP_HOST_LOG_DROPPED; }
        marker_len = (size_t)n;
    }
    stored = kept + marker_len;
    if (stored > logger->max_bytes ||
        (pthread_mutex_trylock(&logger->lock) != 0 && !(admit_wait && admit_lock(logger)))) {
        count_inc(&status->admission_dropped[level]);
        return QDP_HOST_LOG_DROPPED;
    }
    if (logger->count == logger->max_records || stored > logger->max_bytes - logger->bytes) {
        pthread_mutex_unlock(&logger->lock);
        count_inc(&status->admission_dropped[level]);
        return QDP_HOST_LOG_DROPPED;
    }
    HostRecord *slot = &logger->records[logger->tail];
    *slot = (HostRecord){ .status = status, .offset = logger->byte_tail, .length = stored,
                          .sequence = __atomic_add_fetch(&logger->sequence, 1, __ATOMIC_RELAXED), .level = level };
    arena_copy_in(logger, record->body, kept);
    arena_copy_in(logger, marker, marker_len);
    logger->tail = (logger->tail + 1) % logger->max_records;
    logger->count++;
    logger->bytes += stored;
    count_inc(&status->accepted[level]);
    pthread_mutex_unlock(&logger->lock);
    wake_consumer(logger);
    return QDP_HOST_LOG_QUEUED;
}

/* D-W6-NATIVE-TEST-EXIT1: the header's host-global entry points, ported from qdev-host.c host_log_record (the bounded
 * formatter qdp_format_v1, then a v2 record whose provenance is the formatter's outcome) onto the logger's host-global
 * status page.  A format outside the bounded domain (D-W6-LOG-FMTDOMAIN=1, as host_log_record): the original is
 * counted once (domain_dropped) and dropped, and a fixed marker is attempted through the same logger and sink on the
 * logger's own host-global marker page (marker_status), where its delivery or loss is accounted apart from the
 * originals; the caller's result is the original's (DROPPED), never the marker's.  No QDP_HOST_LOG_ADMIT_WAIT, for
 * the marker either: these callers' threads are not known to be the owner's own. */
static int host_vsubmit(HostLogger *logger, int level, const char *fmt, va_list ap)
{
    static const char domain_marker[] = "[format outside bounded domain]";
    char body[QDP_FORMAT_INPUT_MAX + 1];
    qdp_format_result formatted;
    qdp_host_sink_status_v1 *status = logger ? logger->global_status : NULL;
    if (!status || !fmt || level < 0 || level > 3) return QDP_HOST_LOG_DROPPED;
    qdp_format_v1(body, &formatted, fmt, ap);
    if (formatted.status == QDP_FORMAT_DOMAIN) {
        count_inc(&status->domain_dropped[level]);
        qdp_host_async_record_v2 marker = {
            .base = { .size = sizeof(marker), .version = QDP_HOST_ASYNC_RECORD_V2, .status = &logger->marker_status,
                      .level = level, .body = domain_marker, .body_len = sizeof(domain_marker) - 1,
                      .total_len = sizeof(domain_marker) - 1 },
            .provenance = QDP_HOST_LOG_COMPLETE,
        };
        (void)qdp_host_async_submit_v1(logger, &marker.base);
        return QDP_HOST_LOG_DROPPED;
    }
    qdp_host_async_record_v2 record = {
        .base = { .size = sizeof(record), .version = QDP_HOST_ASYNC_RECORD_V2, .status = status, .level = level,
                  .body = body, .body_len = formatted.kept_len, .total_len = formatted.total_len },
        .provenance = formatted.status == QDP_FORMAT_OVERSIZE_EXACT ? QDP_HOST_LOG_OVERSIZE_EXACT :
                      formatted.status == QDP_FORMAT_OVERSIZE_UNKNOWN ? QDP_HOST_LOG_OVERSIZE_UNKNOWN :
                      QDP_HOST_LOG_COMPLETE,
    };
    return qdp_host_async_submit_v1(logger, &record.base);
}

int qdp_host_async_logf_v1(void *opaque, int level, const char *fmt, ...)
{
    int saved_errno = errno, r;
    va_list ap;
    va_start(ap, fmt);
    r = host_vsubmit(opaque, level, fmt, ap);
    va_end(ap);
    errno = saved_errno;
    return r;
}

void qdp_host_async_legacy_log_v1(void *opaque, int level, const char *fmt, ...)
{
    int saved_errno = errno;
    va_list ap;
    va_start(ap, fmt);
    (void)host_vsubmit(opaque, level, fmt, ap);
    va_end(ap);
    errno = saved_errno;
}

#ifdef QDP_HOST_ASYNC_TEST_HOOKS
/* native-test seam: the logger's marker page, read-only (w6_host_logf_domain_test) */
const qdp_host_sink_status_v1 *qdp_host_async_test_marker_status(void *opaque);
const qdp_host_sink_status_v1 *qdp_host_async_test_marker_status(void *opaque)
{
    return opaque ? &((HostLogger *)opaque)->marker_status : NULL;
}
#endif

void qdp_host_async_shutdown_hint_v1(void *opaque)
{
    HostLogger *logger = opaque;
    if (logger) wake_consumer(logger);
}
