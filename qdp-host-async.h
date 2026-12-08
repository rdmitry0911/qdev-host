/* Internal qdev-host async log service. Status and sink lifetime extend to
 * process exit. This is a candidate service, not a public plugin ABI. */
#ifndef QDP_HOST_ASYNC_H
#define QDP_HOST_ASYNC_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define QDP_HOST_ASYNC_V1 1u
#define QDP_HOST_ASYNC_RECORD_V2 2u
#define QDP_HOST_LOG_MAX_INPUT 16384u
#define QDP_HOST_LOG_TOTAL_UNKNOWN UINT64_MAX

enum qdp_host_async_result {
    QDP_HOST_LOG_DROPPED = 0,
    QDP_HOST_LOG_QUEUED = 1,
};

/* Fixed-size, version-qualified page, owned by the caller and valid until
 * process exit even if its core or device has retired.  All counter accesses
 * use atomic operations.  Each status is cumulative, by severity 0..3:
 * accepted means queue admission only; delivered and sink_dropped are terminal
 * worker outcomes.  admission_dropped is a failed enqueue; oversize is a
 * separate truncation event, including when that record also drops.  Internal
 * summary records must not change these original-record counters.
 */
typedef struct qdp_host_sink_status_v1 {
    uint32_t size;
    uint32_t version;
    uint64_t owner_id;
    _Alignas(8) uint64_t accepted[4];
    uint64_t delivered[4];
    uint64_t admission_dropped[4];
    uint64_t sink_dropped[4];
    uint64_t oversize[4];
    uint64_t domain_dropped[4]; /* original records outside bounded format domain */
    /* Actual positive-short writes, separate from original-record loss. */
    uint64_t sink_fragments_dropped[4];
} qdp_host_sink_status_v1;

typedef struct qdp_host_async_record_v1 {
    uint32_t size;
    uint32_t version;
    qdp_host_sink_status_v1 *status; /* stable per-core status page */
    int32_t level;
    uint32_t flags;                /* zero for an ordinary record, or QDP_HOST_LOG_ADMIT_WAIT */
    const char *body;
    size_t body_len;               /* accessible bytes, copied before return */
    uint64_t total_len;            /* exact only when known, else UNKNOWN */
} qdp_host_async_record_v1;
/* Only for the owner's own host-global records (status page owner_id 0), from the owner's own non-real-time threads
 * (qdev-host's host_log_record): if the queue lock is contended, wait for it at most 2 ms instead of refusing at
 * once; refused and counted at the bound.  On a per-core page the record is refused and counted. */
#define QDP_HOST_LOG_ADMIT_WAIT 1u

/* A byte producer supplies unmarked kept bytes and asserts how it established
 * the input boundary. Exact totals require a trusted source; UNKNOWN requires
 * a separately observed byte beyond the cap. This is an internal candidate
 * ABI, not a way to infer an output prefix for an unsupported printf input. */
enum qdp_host_log_provenance_v2 {
    QDP_HOST_LOG_COMPLETE = 0,
    QDP_HOST_LOG_OVERSIZE_UNKNOWN = 1,
    QDP_HOST_LOG_OVERSIZE_EXACT = 2,
};
#define QDP_HOST_LOG_UPSTREAM_COUNTED 1u
typedef struct qdp_host_async_record_v2 {
    qdp_host_async_record_v1 base;
    uint32_t provenance;
    uint32_t accounting_flags;
} qdp_host_async_record_v2;

typedef ssize_t (*qdp_host_async_sink_write_v1)(void *cookie, int fd,
                                                const void *bytes, size_t len);
typedef struct qdp_host_async_config_v1 {
    uint32_t size;
    uint32_t version;
    int sink_fd;
    uint32_t reserved;
    size_t max_records;            /* deterministic native-test limits */
    size_t max_bytes;
    qdp_host_sink_status_v1 *global_status;
    qdp_host_async_sink_write_v1 sink_write; /* native-test boundary double */
    void *sink_cookie;             /* process-lifetime for this fixture */
} qdp_host_async_config_v1;

/* Test callers can request weak declarations to expose an unwired baseline. */
#if defined(__GNUC__)
#ifdef QDP_HOST_ASYNC_OPTIONAL
#define W6_OPTIONAL_SYMBOL __attribute__((weak))
#else
#define W6_OPTIONAL_SYMBOL
#endif
#define W6_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#error "This fixture needs compiler support for weak optional symbols"
#endif

int qdp_host_async_create_v1(const qdp_host_async_config_v1 *config,
                             void **logger) W6_OPTIONAL_SYMBOL;
/* One process-global, allocation-free bootstrap ring. Call bootstrap before
 * any logger worker exists; activate exactly once after affinity setup and
 * before publishing the logger to other threads. The status page and sink
 * callback/cookie remain alive until process exit. */
int qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *global_status,
                                void **logger) W6_OPTIONAL_SYMBOL;
int qdp_host_async_activate_v1(void *logger, int sink_fd,
                               qdp_host_async_sink_write_v1 sink_write,
                               void *sink_cookie) W6_OPTIONAL_SYMBOL;
/* Before worker activation, make one deadline-bounded best-effort attempt per
 * framed pipe/socket chunk; unqualified sink types are skipped and counted. */
int qdp_host_async_preworker_flush_v1(void *logger, int sink_fd) W6_OPTIONAL_SYMBOL;
/* One final wait for the captured accepted-record frontier, bounded to 200 ms.
 * Production calls this at most once per logger before its exit frontier. */
int qdp_host_async_drain_v1(void *logger, unsigned timeout_ms) W6_OPTIONAL_SYMBOL;
/* The owner's exit frontier after a drain_v1 that did not complete (the consumer is late or stuck): take the queue
 * over from the consumer.  It pops nothing more; once its in-flight record completes, a writer thread of the handover
 * writes the rest in order through the same sink hook.  One deadline, 200 ms after the call, bounds the queue lock,
 * the wait for the in-flight record and every write attempt; the caller itself only waits, at most to that deadline,
 * for the writer's result (a sink call that blocks once begun holds the writer, not the caller).  Returns 0 when
 * every remaining record is delivered, -ETIMEDOUT when incomplete at the deadline (a consumer holding the queue lock
 * or still in the sink: nothing taken over or written beside it; undelivered records are never counted delivered),
 * or -errno when no writer could be started (nothing attempted).  At most once, just before process exit. */
int qdp_host_async_handover_v1(void *logger) W6_OPTIONAL_SYMBOL;
int qdp_host_async_submit_v1(void *logger,
                             const qdp_host_async_record_v1 *record) W6_OPTIONAL_SYMBOL;
/* QDP_HOST_LOG_ADMIT_WAIT admissions that found the lock held: their count, those refused at the bound, and the
 * longest wait (ns). */
int qdp_host_async_admit_stats_v1(void *logger, uint64_t *waits, uint64_t *refused,
                                  uint64_t *max_wait_ns) W6_OPTIONAL_SYMBOL;
int qdp_host_async_logf_v1(void *logger, int level, const char *fmt, ...)
    W6_OPTIONAL_SYMBOL W6_PRINTF(3, 4);
/* Old callback: best effort, no caller-visible result or per-core attribution. */
void qdp_host_async_legacy_log_v1(void *logger, int level, const char *fmt, ...)
    W6_OPTIONAL_SYMBOL W6_PRINTF(3, 4);
/* Request a best-effort flush/summary; never join or wait for sink recovery.
 * Keep logger, status pages, sink hook and cookie live until process exit, and
 * continue to accept or account retained-producer calls after this hint. */
void qdp_host_async_shutdown_hint_v1(void *logger) W6_OPTIONAL_SYMBOL;

#undef W6_OPTIONAL_SYMBOL
#undef W6_PRINTF
#endif
