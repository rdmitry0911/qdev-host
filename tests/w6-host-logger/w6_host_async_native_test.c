/* qdev-host W6 asynchronous logger contract, without guest/GPU access.
 *
 * The only double is sink_write: it stalls a real regular-file write in the
 * production consumer, or returns EAGAIN once.  All queues, admission,
 * accounting, host LOG and legacy callback paths are production functions.
 * The sink boundary double does not establish real GPU or E2E behavior.
 */
#define _GNU_SOURCE
#include "w6_host_async_test_api.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { BURST = 64, WAIT_MS = 1500, SCENARIO_MS = 5000 };

/* The endpoint pages, logger handle and sink cookie survive device teardown
 * and remain valid for every worker/retained producer until _exit. */
static qdp_host_sink_status_v1 global_status, core_a, core_b;
static void *logger;
static char oversized[QDP_HOST_LOG_MAX_INPUT + 2];
static int checks, failures;

typedef struct Sink {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int entered;
    int released;
    int regular_file;
    int fail_first;
    int calls;
    int observed_fd;
} Sink;
static Sink sink = { .lock = PTHREAD_MUTEX_INITIALIZER,
                     .cond = PTHREAD_COND_INITIALIZER };

static uint64_t get_u64(const uint64_t *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static int get_int(const int *p)
{
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
}

static void check(bool passed, const char *message)
{
    printf("%s %s\n", passed ? "PASS" : "FAIL", message);
    ++checks;
    if (!passed) ++failures;
}

static void init_page(qdp_host_sink_status_v1 *page, uint64_t owner_id)
{
    memset(page, 0, sizeof(*page));
    page->size = sizeof(*page);
    page->version = QDP_HOST_ASYNC_V1;
    page->owner_id = owner_id;
}

/* Only the sink worker calls this test boundary.  It reaches a real regular
 * file; blocking and EAGAIN are injected, never a stand-in queue. */
static ssize_t sink_write(void *opaque, int fd, const void *bytes, size_t len)
{
    Sink *s = opaque;
    struct stat st;
    int first = __atomic_fetch_add(&s->calls, 1, __ATOMIC_RELAXED) == 0;
    __atomic_store_n(&s->observed_fd, fd, __ATOMIC_RELEASE);
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
        __atomic_store_n(&s->regular_file, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&s->lock);
    __atomic_store_n(&s->entered, 1, __ATOMIC_RELEASE);
    while (!s->released) pthread_cond_wait(&s->cond, &s->lock);
    pthread_mutex_unlock(&s->lock);
    if (first && s->fail_first) {
        errno = EAGAIN;
        return -1;
    }
    return write(fd, bytes, len);
}

static bool wait_flag(const int *flag, unsigned timeout_ms)
{
    for (unsigned i = 0; i < timeout_ms; ++i) {
        if (get_int(flag)) return true;
        usleep(1000);
    }
    return get_int(flag) != 0;
}

static int submit(qdp_host_sink_status_v1 *page, int level,
                  const char *body, size_t len, uint64_t total)
{
    qdp_host_async_record_v1 record = {
        .size = sizeof(record), .version = QDP_HOST_ASYNC_V1,
        .status = page, .level = level, .flags = 0,
        .body = body, .body_len = len, .total_len = total,
    };
    return qdp_host_async_submit_v1(logger, &record);
}

static bool accepted_first_record(void)
{
    static const char body[] = "first-core-record";
    /* A try-lock may legitimately refuse a contended first attempt. */
    for (unsigned i = 0; i < 100; ++i) {
        int r = submit(&core_a, 0, body, sizeof(body) - 1, sizeof(body) - 1);
        if (r == QDP_HOST_LOG_QUEUED) return true;
        if (r != QDP_HOST_LOG_DROPPED) return false;
        usleep(1000);
    }
    return false;
}

static bool start_logger_with_limits(bool fail_first, size_t max_records, size_t max_bytes)
{
    char path[] = "/tmp/w6-host-async-XXXXXX";
    int fd = mkstemp(path);
    qdp_host_async_config_v1 config;
    if (fd < 0) return false;
    unlink(path);
    init_page(&global_status, 0);
    init_page(&core_a, 7);
    init_page(&core_b, 9);
    sink.fail_first = fail_first;
    config = (qdp_host_async_config_v1){
        .size = sizeof(config), .version = QDP_HOST_ASYNC_V1,
        .sink_fd = fd, .max_records = max_records, .max_bytes = max_bytes,
        .global_status = &global_status, .sink_write = sink_write,
        .sink_cookie = &sink,
    };
    if (qdp_host_async_create_v1(&config, &logger) != 0 || !logger) return false;
    return true; /* fd, hook and cookie remain live until process exit */
}

static bool start_logger(bool fail_first)
{
    return start_logger_with_limits(fail_first, 2, 32768);
}

static int burst_done, legacy_unattributed, bad_results;
static void *burst_producer(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < BURST; ++i) {
        int r0 = qdp_host_async_logf_v1(logger, 2, "host LOG %u", i);
        int r1 = submit(&core_a, 1, "core-a", 6, 6);
        int r2 = submit(&core_b, 3, "core-b", 6, 6);
        if ((r0 != QDP_HOST_LOG_QUEUED && r0 != QDP_HOST_LOG_DROPPED) ||
            (r1 != QDP_HOST_LOG_QUEUED && r1 != QDP_HOST_LOG_DROPPED) ||
            (r2 != QDP_HOST_LOG_QUEUED && r2 != QDP_HOST_LOG_DROPPED))
            __atomic_store_n(&bad_results, 1, __ATOMIC_RELEASE);
    }
    /* A legacy void callback cannot report a downstream failure to its caller
     * or attach it to a particular core; the host still counts it globally. */
    uint64_t before_a = get_u64(&core_a.accepted[1]) + get_u64(&core_a.admission_dropped[1]);
    uint64_t before_b = get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]);
    qdp_host_async_legacy_log_v1(logger, 2, "legacy callback");
    __atomic_store_n(&legacy_unattributed,
                     before_a == get_u64(&core_a.accepted[1]) + get_u64(&core_a.admission_dropped[1]) &&
                     before_b == get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]),
                     __ATOMIC_RELEASE);
    int r0 = qdp_host_async_logf_v1(logger, 2, "%s", oversized);
    int r1 = submit(&core_a, 1, oversized, QDP_HOST_LOG_MAX_INPUT + 1,
                    QDP_HOST_LOG_TOTAL_UNKNOWN);
    if ((r0 != QDP_HOST_LOG_QUEUED && r0 != QDP_HOST_LOG_DROPPED) ||
        (r1 != QDP_HOST_LOG_QUEUED && r1 != QDP_HOST_LOG_DROPPED))
        __atomic_store_n(&bad_results, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&burst_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static int shutdown_done;
static void *shutdown_request(void *unused)
{
    (void)unused;
    qdp_host_async_shutdown_hint_v1(logger);
    __atomic_store_n(&shutdown_done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static bool wait_terminal(const qdp_host_sink_status_v1 *page, int level)
{
    for (unsigned i = 0; i < WAIT_MS; ++i) {
        if (get_u64(&page->accepted[level]) ==
            get_u64(&page->delivered[level]) + get_u64(&page->sink_dropped[level]))
            return true;
        usleep(1000);
    }
    return false;
}

static int status_scenario(void)
{
    pthread_t producer, shutdown_thread;
    if (!start_logger(true) || !accepted_first_record()) {
        check(false, "production logger starts and accepts a record");
        return 1;
    }
    check(wait_flag(&sink.entered, WAIT_MS) && get_int(&sink.regular_file),
          "production consumer stalls inside a regular-file sink");
    check(get_u64(&core_a.accepted[0]) == 1 && get_u64(&core_a.delivered[0]) == 0 &&
          get_u64(&core_a.sink_dropped[0]) == 0,
          "enqueue acceptance is observable before any sink outcome");

    if (pthread_create(&producer, NULL, burst_producer, NULL) != 0) return 1;
    bool finished = wait_flag(&burst_done, WAIT_MS);
    check(finished && !get_int(&bad_results),
          "host LOG, core enqueues and void legacy callback return while the sink is stalled");
    if (!finished) return 1; /* the parent watchdog ends this child, no joins */
    pthread_join(producer, NULL);

    check(get_u64(&global_status.accepted[2]) + get_u64(&global_status.admission_dropped[2]) == BURST + 2 &&
          get_u64(&global_status.admission_dropped[2]) > 0,
          "bounded saturation accounts every host-global attempt, including the legacy callback");
    check(get_u64(&core_a.accepted[1]) + get_u64(&core_a.admission_dropped[1]) == BURST + 1 &&
          get_u64(&core_a.admission_dropped[1]) > 0 &&
          get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]) == BURST &&
          get_u64(&core_b.admission_dropped[3]) > 0,
          "saturation accounts drops separately by core and severity");
    check(get_u64(&global_status.oversize[2]) == 1 && get_u64(&core_a.oversize[1]) == 1,
          "oversize attempts are counted even when the host queue is saturated");
    check(get_int(&legacy_unattributed),
          "old void callback is best effort and does not fabricate per-core status");

    if (pthread_create(&shutdown_thread, NULL, shutdown_request, NULL) != 0) return 1;
    bool shutdown_returned = wait_flag(&shutdown_done, WAIT_MS);
    check(shutdown_returned, "shutdown hint returns without sink recovery or worker join");
    if (!shutdown_returned) return 1;
    pthread_join(shutdown_thread, NULL);
    uint64_t old_total = get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]);
    int retained = submit(&core_b, 3, "retained", 8, 8);
    check((retained == QDP_HOST_LOG_QUEUED || retained == QDP_HOST_LOG_DROPPED) &&
          get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]) == old_total + 1,
          "a retained producer remains safe and accounted after shutdown hint");

    pthread_mutex_lock(&sink.lock);
    sink.released = 1;
    pthread_cond_broadcast(&sink.cond);
    pthread_mutex_unlock(&sink.lock);
    bool finished_a = wait_terminal(&core_a, 0);
    check(finished_a && get_u64(&core_a.accepted[0]) == 1 &&
          get_u64(&core_a.delivered[0]) == 0 && get_u64(&core_a.sink_dropped[0]) == 1,
          "a later EAGAIN changes accepted to sink-dropped, never delivered");
    check(wait_terminal(&global_status, 2) && wait_terminal(&core_a, 1) && wait_terminal(&core_b, 3),
          "after the worker resumes every admitted original record has a terminal sink status");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int exit_scenario(void)
{
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS))
        return 1;
    /* The parent checks that this process exits; the sink is never released. */
    qdp_host_async_shutdown_hint_v1(logger);
    return 0;
}

static int legacy_scenario(void)
{
    if (!start_logger(true)) return 1;
    /* A void callback cannot return QUEUED. Retry only until this test observes
     * one admission in the host-global counters; an individual try-lock
     * refusal is permitted.  No simulated callback is substituted here. */
    for (unsigned i = 0; i < 100 && !get_u64(&global_status.accepted[2]); ++i) {
        qdp_host_async_legacy_log_v1(logger, 2, "old void host callback");
        usleep(1000);
    }
    bool entered = wait_flag(&sink.entered, WAIT_MS);
    check(entered && get_u64(&global_status.accepted[2]) == 1 &&
          get_u64(&global_status.delivered[2]) == 0 &&
          get_u64(&core_a.accepted[2]) == 0 && get_u64(&core_b.accepted[2]) == 0,
          "void legacy callback returns before output and has no invented per-core status");
    if (!entered) return 1;
    pthread_mutex_lock(&sink.lock);
    sink.released = 1;
    pthread_cond_broadcast(&sink.cond);
    pthread_mutex_unlock(&sink.lock);
    bool terminal = wait_terminal(&global_status, 2);
    check(terminal && get_u64(&global_status.sink_dropped[2]) == 1 &&
          get_u64(&global_status.delivered[2]) == 0,
          "later legacy sink failure is host-global, not a result observable by its caller");
    return failures ? 1 : 0;
}

static int byte_budget_scenario(void)
{
    char body[700];
    memset(body, 'b', sizeof(body));
    if (!start_logger_with_limits(false, 1024, 1024) || !accepted_first_record() ||
        !wait_flag(&sink.entered, WAIT_MS)) return 1;
    int first = submit(&core_a, 1, body, sizeof(body), sizeof(body));
    int second = submit(&core_b, 3, body, sizeof(body), sizeof(body));
    check(first == QDP_HOST_LOG_QUEUED && second == QDP_HOST_LOG_DROPPED &&
          get_u64(&core_b.admission_dropped[3]) == 1,
          "byte capacity rejects the second payload even with message slots available");
    return failures ? 1 : 0; /* child exits with its sink still blocked */
}

static bool run_child(const char *name, int (*scenario)(void), unsigned timeout_ms)
{
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) _exit(scenario() ? 1 : 0);
    for (unsigned i = 0; i < timeout_ms; ++i) {
        int status;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) {
            bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
            printf("%s %s\n", ok ? "PASS" : "FAIL", name);
            return ok;
        }
        if (r < 0 && errno != EINTR) break;
        usleep(1000);
    }
    kill(pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
    printf("FAIL %s (bounded child timeout)\n", name);
    return false;
}

int main(void)
{
    bool status_ok, legacy_ok, bytes_ok, exit_ok;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 ||
        !qdp_host_async_logf_v1 || !qdp_host_async_legacy_log_v1 ||
        !qdp_host_async_shutdown_hint_v1) {
        fprintf(stderr, "RED: production qdp_host_async_v1 entry points are unavailable; "
                        "no substitute logger was exercised\n");
        return 1;
    }
    memset(oversized, 'x', sizeof(oversized) - 1);
    oversized[sizeof(oversized) - 1] = '\0';
    status_ok = run_child("production enqueue and asynchronous status", status_scenario, SCENARIO_MS);
    legacy_ok = run_child("legacy void-callback delivery is best effort", legacy_scenario, SCENARIO_MS);
    bytes_ok = run_child("production queue enforces its byte budget", byte_budget_scenario, SCENARIO_MS);
    exit_ok = run_child("process exits with its regular-file sink still blocked", exit_scenario, SCENARIO_MS);
    return status_ok && legacy_ok && bytes_ok && exit_ok ? 0 : 1;
}
