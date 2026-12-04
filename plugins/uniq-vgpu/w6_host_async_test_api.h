/* Test-facing proposal for the production qdev-host asynchronous log service.
 *
 * This header provides declarations only.  The native fixture must link the
 * actual production implementation; it deliberately contains no logger or
 * queue substitute.  The real qdev-host LOG path must call logf_v1, and its
 * old qdp_host_ops.log callback must call legacy_log_v1 (or the same shared
 * production implementation).  A separate integration test must check that
 * wiring.  The sink hook and queue limits are native-test controls; a release
 * build uses its real sink and production limits.
 */
#ifndef W6_HOST_ASYNC_TEST_API_H
#define W6_HOST_ASYNC_TEST_API_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define QDP_HOST_ASYNC_V1 1u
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
    /* Failed/unwritten frame chunks, separate from original-record loss. */
    uint64_t sink_fragments_dropped[4];
} qdp_host_sink_status_v1;

typedef struct qdp_host_async_record_v1 {
    uint32_t size;
    uint32_t version;
    qdp_host_sink_status_v1 *status; /* stable per-core status page */
    int32_t level;
    uint32_t flags;                /* zero for an ordinary record */
    const char *body;
    size_t body_len;               /* accessible bytes, copied before return */
    uint64_t total_len;            /* exact only when known, else UNKNOWN */
} qdp_host_async_record_v1;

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

/* Missing weak symbols make the unwired baseline RED, rather than silently
 * testing a substitute.  Link the reviewed production object explicitly: a
 * weak reference alone does not extract members from a static archive. */
#if defined(__GNUC__)
#define W6_OPTIONAL_SYMBOL __attribute__((weak))
#define W6_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#error "This fixture needs compiler support for weak optional symbols"
#endif

int qdp_host_async_create_v1(const qdp_host_async_config_v1 *config,
                             void **logger) W6_OPTIONAL_SYMBOL;
int qdp_host_async_submit_v1(void *logger,
                             const qdp_host_async_record_v1 *record) W6_OPTIONAL_SYMBOL;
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
