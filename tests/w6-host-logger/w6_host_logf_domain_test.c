/* D-W6-LOG-FMTDOMAIN on the logger's own host-global entry points (audit HOLD 20261208T123935Z on W6-native): a
 * valid printf format outside the bounded formatter's domain (here %ls, wide strings: qdp-log-format.c refuses them,
 * w6_format_domain_test) given to qdp_host_async_logf_v1 or qdp_host_async_legacy_log_v1 is counted once as
 * domain_dropped on the logger's host-global page and dropped - no accepted original is fabricated - and a fixed,
 * bounded marker is attempted through the same logger and sink with non-waiting admission, on a host-global marker
 * page of its own, so that a lost marker is accounted there, never on the originals' page.  logf answers DROPPED for
 * the original; legacy stays void; both keep the caller's errno.
 * Build: the production qdp-host-async.c and qdp-log-format.c with -DQDP_HOST_ASYNC_TEST_HOOKS (the marker-page read
 * seam qdp_host_async_test_marker_status), this file, -pthread.  The sink is the fixture's real regular file behind its
 * boundary double; no host, guest or GPU.
 *   F1 logf, created logger, working sink: DROPPED, errno kept; domain_dropped 1 and nothing accepted on the global
 *      page; the marker arrives once, the original's text never; the marker page accepted 1, delivered 1;
 *   F2 legacy, created logger: the same, through the void entry point;
 *   F3 logf on the bootstrap logger before its activation, then activated: the marker arrives once (the bootstrap
 *      logger has its marker page too);
 *   F4 control - backpressure: the queue is full (one slot, held by a record behind a consumer blocked in the sink):
 *      the domain original is counted and dropped, the marker is refused without waiting and counted on the marker
 *      page (admission_dropped), the global page's admission_dropped stays 0; once the sink is released only the
 *      queued record is written;
 *   F5 control - contention: the consumer holds the queue lock inside its pop (the admission-wait bound set to 2 s):
 *      the marker is refused at once (no admission wait taken) and counted on the marker page. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

#include <wchar.h>

extern int qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *, void **) __attribute__((weak));
extern int qdp_host_async_activate_v1(void *, int, qdp_host_async_sink_write_v1, void *) __attribute__((weak));
/* the test seam that reads the logger's marker page (absent: the logger has none) */
extern const qdp_host_sink_status_v1 *qdp_host_async_test_marker_status(void *) __attribute__((weak));

extern int qdp_host_async_admit_stats_v1(void *, uint64_t *, uint64_t *, uint64_t *) __attribute__((weak));

/* the logger's other test seams.  The consumer gate: closed, the consumer parks before its next pop, outside the queue
 * lock - an idle consumer's empty pop takes the lock too, and the try-lock admission (the marker's included) may then
 * be refused, so each scenario submits while the consumer is parked there, and opens the gate after.  The pop-locked
 * seam parks the consumer inside its pop holding the queue lock while pop_hold (F5).  The admission-wait bound is 2 s
 * here, so a wait is unmistakable. */
static int gate_closed, gate_parked, pop_hold, pop_parked;
static pthread_mutex_t pop_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pop_cond = PTHREAD_COND_INITIALIZER;
void qdp_host_async_test_consumer_gate(void)
{
    pthread_mutex_lock(&pop_lock);
    while (gate_closed) {
        __atomic_store_n(&gate_parked, 1, __ATOMIC_RELEASE);
        pthread_cond_wait(&pop_cond, &pop_lock);
    }
    __atomic_store_n(&gate_parked, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&pop_lock);
}
static void gate_set(int closed)
{
    pthread_mutex_lock(&pop_lock);
    gate_closed = closed;
    pthread_cond_broadcast(&pop_cond);
    pthread_mutex_unlock(&pop_lock);
}
/* a created logger whose consumer is parked at the closed gate */
static bool start_parked(size_t max_records)
{
    gate_set(1);
    if (!start_logger_with_limits(false, max_records, 32768) || !wait_flag(&gate_parked, WAIT_MS)) {
        check(false, "fixture: the consumer parks at the closed gate");
        return false;
    }
    return true;
}
void qdp_host_async_test_pop_locked(void)
{
    pthread_mutex_lock(&pop_lock);
    while (pop_hold) {
        __atomic_store_n(&pop_parked, 1, __ATOMIC_RELEASE);
        pthread_cond_wait(&pop_cond, &pop_lock);
    }
    pthread_mutex_unlock(&pop_lock);
}
static void pop_hold_set(int hold)
{
    pthread_mutex_lock(&pop_lock);
    pop_hold = hold;
    pthread_cond_broadcast(&pop_cond);
    pthread_mutex_unlock(&pop_lock);
}
uint64_t qdp_host_async_test_admit_wait_ns(void) { return 2000000000ull; }

/* the marker "[format outside bounded domain]" as it reaches the sink: the frame codec escapes a body's leading '['
 * (\x5B), so the needle is the rest of it */
static const char marker_text[] = "format outside bounded domain]";

static size_t sink_text(char *buf, size_t n)
{
    int fd = get_int(&sink.observed_fd);
    ssize_t r = fd > 0 ? pread(fd, buf, n - 1, 0) : -1;
    buf[r > 0 ? r : 0] = 0;
    return r > 0 ? (size_t)r : 0;
}
static int count_of(const char *hay, const char *needle)
{
    int k = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) k++;
    return k;
}
static const qdp_host_sink_status_v1 *marker_page(void)
{
    return qdp_host_async_test_marker_status ? qdp_host_async_test_marker_status(logger) : NULL;
}
/* the marker page's delivered[level] reaches want, or the bound passes */
static bool wait_marker_delivered(int level, uint64_t want)
{
    const qdp_host_sink_status_v1 *m = marker_page();
    for (unsigned i = 0; m && i < WAIT_MS; i++) {
        if (get_u64(&m->delivered[level]) >= want) return true;
        usleep(1000);
    }
    return m && get_u64(&m->delivered[level]) >= want;
}
static bool wait_global_delivered(int level, uint64_t want)
{
    for (unsigned i = 0; i < WAIT_MS; i++) {
        if (get_u64(&global_status.delivered[level]) >= want) return true;
        usleep(1000);
    }
    return false;
}

/* the delivered-marker checks shared by F1-F3 */
static void check_marker_delivered(const char *who)
{
    char text[8192], msg[160];
    const qdp_host_sink_status_v1 *m = marker_page();
    bool arrived = wait_marker_delivered(2, 1);
    sink_text(text, sizeof(text));
    snprintf(msg, sizeof(msg), "%s: the logger has a host-global marker page", who);
    check(m && m->owner_id == 0 && m != &global_status, msg);
    snprintf(msg, sizeof(msg), "%s: the marker arrives once through the logger's sink", who);
    check(arrived && count_of(text, marker_text) == 1, msg);
    if (!(arrived && count_of(text, marker_text) == 1)) printf("     sink text: [%s]\n", text);
    snprintf(msg, sizeof(msg), "%s: the original's text never reaches the sink", who);
    check(count_of(text, "ORIG-") == 0, msg);
    snprintf(msg, sizeof(msg), "%s: the marker page accounts it (accepted 1, delivered 1, nothing dropped)", who);
    check(m && get_u64(&m->accepted[2]) == 1 && get_u64(&m->delivered[2]) == 1 &&
          get_u64(&m->admission_dropped[2]) == 0 && get_u64(&m->sink_dropped[2]) == 0, msg);
    snprintf(msg, sizeof(msg), "%s: the global page: domain_dropped 1, nothing accepted or admission-dropped", who);
    check(get_u64(&global_status.domain_dropped[2]) == 1 && get_u64(&global_status.accepted[2]) == 0 &&
          get_u64(&global_status.admission_dropped[2]) == 0, msg);
}

static int logf_scenario(void)                     /* F1 */
{
    sink.released = 1;
    if (!start_parked(16)) return 1;
    errno = 4242;
    int r = qdp_host_async_logf_v1(logger, 2, "ORIG-%ls", L"wide");
    check(r == QDP_HOST_LOG_DROPPED && errno == 4242, "F1 logf: the out-of-domain original answers DROPPED, errno kept");
    gate_set(0);
    check_marker_delivered("F1 logf");
    return failures ? 1 : 0;
}

static int legacy_scenario_domain(void)            /* F2 */
{
    sink.released = 1;
    if (!start_parked(16)) return 1;
    errno = 4243;
    qdp_host_async_legacy_log_v1(logger, 2, "ORIG-%ls", L"wide");
    check(errno == 4243, "F2 legacy: errno kept");
    gate_set(0);
    check_marker_delivered("F2 legacy");
    return failures ? 1 : 0;
}

static int bootstrap_scenario(void)                /* F3 */
{
    char path[] = "/tmp/w6-logf-domain-XXXXXX";
    int fd = mkstemp(path);
    if (fd < 0) return 1;
    unlink(path);
    init_page(&global_status, 0);
    sink.released = 1;
    if (!qdp_host_async_bootstrap_v1 || !qdp_host_async_activate_v1 ||
        qdp_host_async_bootstrap_v1(&global_status, &logger) != 0) return 1;
    int r = qdp_host_async_logf_v1(logger, 2, "ORIG-%ls", L"wide");   /* before the worker exists */
    check(r == QDP_HOST_LOG_DROPPED, "F3 bootstrap: the out-of-domain original answers DROPPED before activation");
    if (qdp_host_async_activate_v1(logger, fd, sink_write, &sink) != 0) return 1;
    check_marker_delivered("F3 bootstrap");
    return failures ? 1 : 0;
}

static int backpressure_scenario(void)             /* F4 */
{
    char text[8192];
    static const char held[] = "held-record", queued[] = "queued-record";
    sink.released = 0;                             /* the consumer blocks in the sink with its first record */
    if (!start_parked(1)) return 1;
    if (submit(&global_status, 2, held, sizeof(held) - 1, sizeof(held) - 1) != QDP_HOST_LOG_QUEUED ||
        (gate_set(0), !wait_flag(&sink.entered, WAIT_MS)) ||
        submit(&global_status, 2, queued, sizeof(queued) - 1, sizeof(queued) - 1) != QDP_HOST_LOG_QUEUED) return 1;
    int r = qdp_host_async_logf_v1(logger, 2, "ORIG-%ls", L"wide");
    const qdp_host_sink_status_v1 *m = marker_page();
    check(r == QDP_HOST_LOG_DROPPED && get_u64(&global_status.domain_dropped[2]) == 1,
          "F4 full queue: the out-of-domain original is counted once and DROPPED");
    check(m && get_u64(&m->admission_dropped[2]) == 1 && get_u64(&m->accepted[2]) == 0,
          "F4 full queue: the refused marker is counted on the marker page");
    check(get_u64(&global_status.admission_dropped[2]) == 0 && get_u64(&global_status.accepted[2]) == 2,
          "F4 full queue: the global page's admission_dropped is not charged; only its 2 records accepted");
    pthread_mutex_lock(&sink.lock);
    sink.released = 1;
    pthread_cond_broadcast(&sink.cond);
    pthread_mutex_unlock(&sink.lock);
    bool delivered = wait_global_delivered(2, 2);
    sink_text(text, sizeof(text));
    check(delivered && count_of(text, held) == 1 && count_of(text, queued) == 1 && count_of(text, marker_text) == 0 &&
          count_of(text, "ORIG-") == 0, "F4 after the release: only the two queued records are written");
    return failures ? 1 : 0;
}

static int contention_scenario(void)               /* F5 */
{
    char text[8192];
    static const char popped[] = "popped-record";
    uint64_t waits = 0, refused = 0, max_ns = 0;
    sink.released = 1;
    if (!start_parked(16)) return 1;
    pop_hold_set(1);
    if (submit(&core_a, 2, popped, sizeof(popped) - 1, sizeof(popped) - 1) != QDP_HOST_LOG_QUEUED ||
        (gate_set(0), !wait_flag(&pop_parked, WAIT_MS))) {
        check(false, "F5 fixture: the consumer parks inside its pop holding the queue lock");
        return 1;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = qdp_host_async_logf_v1(logger, 2, "ORIG-%ls", L"wide");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000.0 + (double)(t1.tv_nsec - t0.tv_nsec) / 1000000.0;
    const qdp_host_sink_status_v1 *m = marker_page();
    printf("held queue lock: logf of an out-of-domain format returned %d after %.3f ms (admission-wait bound 2 s)\n",
           r, ms);
    check(r == QDP_HOST_LOG_DROPPED && get_u64(&global_status.domain_dropped[2]) == 1 &&
          m && get_u64(&m->admission_dropped[2]) == 1 && get_u64(&m->accepted[2]) == 0,
          "F5 held queue lock: the original counted and DROPPED, the marker refused and counted on the marker page");
    check(ms < 500.0 && qdp_host_async_admit_stats_v1 &&
          qdp_host_async_admit_stats_v1(logger, &waits, &refused, &max_ns) == 0 && waits == 0,
          "F5 held queue lock: the marker's admission does not wait (no admission wait taken, far under the 2 s bound)");
    pop_hold_set(0);
    bool delivered = false;
    for (unsigned i = 0; i < WAIT_MS && !delivered; i++) {
        delivered = get_u64(&core_a.delivered[2]) == 1;
        if (!delivered) usleep(1000);
    }
    sink_text(text, sizeof(text));
    check(delivered && count_of(text, popped) == 1 && count_of(text, marker_text) == 0 && count_of(text, "ORIG-") == 0,
          "F5 after the release: only the popped record is written");
    return failures ? 1 : 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || !qdp_host_async_logf_v1 ||
        !qdp_host_async_legacy_log_v1) {
        fputs("invalid test: the W6 logger is absent\n", stderr);
        return 2;
    }
    bool a = run_child("logf: an out-of-domain format's marker (F1)", logf_scenario, SCENARIO_MS);
    bool b = run_child("legacy: an out-of-domain format's marker (F2)", legacy_scenario_domain, SCENARIO_MS);
    bool c = run_child("bootstrap logger: an out-of-domain format's marker (F3)", bootstrap_scenario, SCENARIO_MS);
    bool d = run_child("full queue: the marker refused without waiting, accounted apart (F4)", backpressure_scenario,
                       SCENARIO_MS);
    bool e = run_child("held queue lock: the marker refused without waiting (F5)", contention_scenario, SCENARIO_MS);
    return a && b && c && d && e ? 0 : 1;
}
