/* D-VFU-LOG-DIAG-EXIT-STATS-FLAKE (L124, 2026-12-08): the owner's EXIT frontier when the consumer thread is late.
 * qdev-host's host_exit queues its exit stats ("qdev-host: stats: ...") and then waits once, at most 200 ms, for the
 * consumer to write them; a consumer that is not scheduled within that wait lost them (tools/vfu-log-diag-test
 * D4/D7/D9/D11 under load).  The exit frontier must deliver every accepted record when the consumer is merely late,
 * and must still never write while the consumer is inside a stuck sink (W6: a stuck sink never blocks the exit
 * beyond the declared bound).
 * Build: the production qdp-host-async.c with -DQDP_HOST_ASYNC_TEST_HOOKS (its consumer gate seam), this file, -pthread.
 * The sink is the fixture's real regular file behind its boundary double; no host, guest or GPU.
 *   H1 consumer parked before its next pop (not scheduled), 3 records accepted: the exit frontier delivers all 3,
 *      within its 60 ms drain + the 200 ms handover bound, in order;
 *   H4 (H1 continued) the consumer, let go afterwards, writes none of them again;
 *   H2 consumer inside a held sink at the exit: the frontier returns within the bound and the caller writes nothing;
 *   H3 the consumer's in-flight record completes within the handover bound: then every record is delivered, in
 *      order, each once;
 *   H5 the consumer holds the queue lock (inside its pop) while the owner submits its next record: an owner
 *      (host-global) record flagged QDP_HOST_LOG_ADMIT_WAIT waits for the lock at most 2 ms (refused and counted at
 *      the bound) and is admitted once the lock is free; unflagged records and per-core pages keep the single
 *      try-lock; the waits are measured.
 * R3 (audit HOLD 20261208T115947Z findings 2 and 3): the handover's own waits are bounded by its deadline.
 *   H6 the consumer holds the queue lock inside its pop through the exit drain and past the handover deadline (safety
 *      release at 1 s): the exit frontier returns within its bound, incomplete, and writes nothing; once the consumer
 *      is released every record is delivered once (the handover took nothing over);
 *   H7 the consumer is parked before its pop and the exit-owned first sink call is held past the deadline (safety
 *      release at 1 s): the frontier returns within its bound, incomplete, and claims no delivery; after the release
 *      no record is written twice and every accepted record is accounted delivered or dropped;
 *   H8 the sink answers EINTR to every attempt (until 1 s): the frontier returns within its bound, and no write is
 *      retried after it has returned. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

extern int qdp_host_async_drain_v1(void *, unsigned) __attribute__((weak));
extern int qdp_host_async_handover_v1(void *) __attribute__((weak));

/* the consumer gate (qdp-host-async.c's seam): closed = the consumer parks before its next pop */
static int gate_closed, gate_parked;
static pthread_mutex_t gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
void qdp_host_async_test_consumer_gate(void)
{
    pthread_mutex_lock(&gate_lock);
    while (gate_closed) {
        __atomic_store_n(&gate_parked, 1, __ATOMIC_RELEASE);
        pthread_cond_wait(&gate_cond, &gate_lock);
    }
    __atomic_store_n(&gate_parked, 0, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&gate_lock);
}
/* the pop-locked seam: while pop_hold, the consumer parks inside its pop holding the queue lock */
static int pop_hold, pop_parked;
void qdp_host_async_test_pop_locked(void)
{
    pthread_mutex_lock(&gate_lock);
    while (pop_hold) {
        __atomic_store_n(&pop_parked, 1, __ATOMIC_RELEASE);
        pthread_cond_wait(&gate_cond, &gate_lock);
    }
    pthread_mutex_unlock(&gate_lock);
}
static void pop_hold_set(int hold)
{
    pthread_mutex_lock(&gate_lock);
    pop_hold = hold;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate_lock);
}
static void gate_set(int closed)
{
    pthread_mutex_lock(&gate_lock);
    gate_closed = closed;
    pthread_cond_broadcast(&gate_cond);
    pthread_mutex_unlock(&gate_lock);
}
static void sink_release(int released)
{
    pthread_mutex_lock(&sink.lock);
    sink.released = released;
    pthread_cond_broadcast(&sink.cond);
    pthread_mutex_unlock(&sink.lock);
}
static double ms_since(struct timespec a)
{
    struct timespec b;
    clock_gettime(CLOCK_MONOTONIC, &b);
    return (double)(b.tv_sec - a.tv_sec) * 1000.0 + (double)(b.tv_nsec - a.tv_nsec) / 1000000.0;
}
/* the exit frontier as qdev-host's host_log_finish runs it: one drain_v1, then, if that did not complete, the handover
 * (absent in the baseline: the drain alone) */
static int exit_frontier(unsigned ms)
{
    int r = qdp_host_async_drain_v1(logger, ms);
    return r != 0 && qdp_host_async_handover_v1 ? qdp_host_async_handover_v1(logger) : r;
}
static size_t sink_text(char *buf, size_t n)       /* what reached the sink's regular file */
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
/* each of the records once, in this order */
static bool once_in_order(const char *text, const char *const *names, int n)
{
    const char *at = text;
    for (int i = 0; i < n; i++) {
        if (count_of(text, names[i]) != 1) return false;
        const char *p = strstr(text, names[i]);
        if (p < at) return false;
        at = p;
    }
    return true;
}
static bool submit_text(const char *s) { return submit(&core_a, 2, s, strlen(s), strlen(s)) == QDP_HOST_LOG_QUEUED; }

static const char *const stats3[] = { "stats-ticks-A", "stats-v2-B", "stats-plugin-C" };

static int late_consumer_scenario(void)       /* H1, H4 */
{
    char text[8192];
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(1);
    if (!submit_text("before-exit-0") || !wait_terminal(&core_a, 2)) return 1;   /* the consumer has run */
    gate_set(1);
    (void)submit_text("wake-1");                   /* wakes the consumer's poll so that it reaches its gate */
    if (!wait_flag(&gate_parked, WAIT_MS)) { check(false, "H1 fixture: the consumer parks at its gate"); return 1; }
    /* wake-1 may have been taken before the gate closed: what is queued now is the frontier */
    for (int i = 0; i < 3; i++) if (!submit_text(stats3[i])) return 1;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    sink_text(text, sizeof(text));
    printf("late consumer: exit frontier %d after %.1f ms (handover_v1 %s)\n", r, ms,
           qdp_host_async_handover_v1 ? "present" : "absent: drain_v1 baseline");
    check(r == 0 && ms <= 60.0 + 200.0 + 50.0 && once_in_order(text, stats3, 3) &&
              get_u64(&core_a.accepted[2]) == get_u64(&core_a.delivered[2]),
          "H1 a late (parked) consumer: the exit frontier delivers every accepted record, in order, within its bound");
    gate_set(0);
    usleep(300000);                                /* the consumer resumes: it must not write them again */
    sink_text(text, sizeof(text));
    check(once_in_order(text, stats3, 3) && get_u64(&core_a.delivered[2]) + get_u64(&core_a.sink_dropped[2]) ==
                                                get_u64(&core_a.accepted[2]),
          "H4 the consumer, let go after the exit frontier, writes none of those records again");
    return failures ? 1 : 0;
}

static int stuck_sink_scenario(void)          /* H2 */
{
    char text[8192];
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(0);
    if (!submit_text("held-0") || !wait_flag(&sink.entered, WAIT_MS)) return 1;   /* the consumer is in the sink */
    for (int i = 0; i < 3; i++) if (!submit_text(stats3[i])) return 1;
    int calls0 = get_int(&sink.calls);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    int calls1 = get_int(&sink.calls);
    sink_text(text, sizeof(text));
    printf("stuck sink: exit frontier %d after %.1f ms, sink calls %d -> %d\n", r, ms, calls0, calls1);
    check(r == -ETIMEDOUT && ms <= 60.0 + 200.0 + 50.0 && calls1 == calls0 && !strstr(text, "stats-"),
          "H2 a consumer inside a held sink: the exit frontier returns within its bound and writes nothing itself");
    sink_release(1);
    return failures ? 1 : 0;
}

static void *release_after(void *ms)
{
    usleep((useconds_t)(intptr_t)ms * 1000);
    sink_release(1);
    return NULL;
}
static int inflight_scenario(void)            /* H3 */
{
    char text[8192];
    pthread_t t;
    static const char *const all[] = { "held-0", "stats-ticks-A", "stats-v2-B", "stats-plugin-C" };
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(0);
    if (!submit_text("held-0") || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    gate_set(1);                                   /* after this record the consumer would be late */
    for (int i = 0; i < 3; i++) if (!submit_text(stats3[i])) return 1;
    if (pthread_create(&t, NULL, release_after, (void *)(intptr_t)120)) return 1;   /* past the 60 ms drain */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    pthread_join(t, NULL);
    sink_text(text, sizeof(text));
    printf("in-flight record: exit frontier %d after %.1f ms\n", r, ms);
    check(r == 0 && ms <= 60.0 + 200.0 + 50.0 && once_in_order(text, all, 4),
          "H3 the consumer's in-flight record completes within the handover bound: then every record is delivered, "
          "in order, each once");
    gate_set(0);
    return failures ? 1 : 0;
}

/* H5: admission of the owner's own (host-global) records against a consumer holding the queue lock.  qdev-host's
 * print_stats submits its stats records back to back; the consumer, woken by the first, holds the lock in its pop
 * while the next is submitted, and a single try-lock refused it (vfu-log-diag D4/D7/D9/D11, no sink stall needed). */
#ifndef QDP_HOST_LOG_ADMIT_WAIT
#define QDP_HOST_LOG_ADMIT_WAIT 1u
#endif
extern int qdp_host_async_admit_stats_v1(void *, uint64_t *waits, uint64_t *refused, uint64_t *max_wait_ns)
    __attribute__((weak));
static uint64_t test_admit_ns;                     /* 0: the production bound */
uint64_t qdp_host_async_test_admit_wait_ns(void) { return __atomic_load_n(&test_admit_ns, __ATOMIC_ACQUIRE); }

static int submit_flagged(qdp_host_sink_status_v1 *page, uint32_t flags, const char *s)
{
    qdp_host_async_record_v1 record = {
        .size = sizeof(record), .version = QDP_HOST_ASYNC_V1, .status = page, .level = 2, .flags = flags,
        .body = s, .body_len = strlen(s), .total_len = strlen(s),
    };
    return qdp_host_async_submit_v1(logger, &record);
}
static int admitted_result;
static double admitted_ms;
static void *flagged_submitter(void *unused)
{
    (void)unused;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = submit_flagged(&global_status, QDP_HOST_LOG_ADMIT_WAIT, "host-admitted-after-wait");
    admitted_ms = ms_since(t0);
    __atomic_store_n(&admitted_result, r == QDP_HOST_LOG_QUEUED ? 1 : 2, __ATOMIC_RELEASE);
    return NULL;
}
static int admission_scenario(void)           /* H5 */
{
    char text[8192];
    pthread_t a;
    uint64_t waits = 0, refused = 0, max_ns = 0;
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(1);
    pop_hold_set(1);
    if (!submit_text("core-popped-0") || !wait_flag(&pop_parked, WAIT_MS)) {
        check(false, "H5 fixture: the consumer parks inside its pop holding the queue lock");
        return 1;
    }
    check(submit_flagged(&global_status, 0, "host-unflagged") == QDP_HOST_LOG_DROPPED,
          "H5a an unflagged record is still refused at once while the queue lock is held (W6 try-lock unchanged)");
    uint64_t core_drops = get_u64(&core_a.admission_dropped[2]);
    check(submit_flagged(&core_a, QDP_HOST_LOG_ADMIT_WAIT, "core-flagged") == QDP_HOST_LOG_DROPPED &&
              get_u64(&core_a.admission_dropped[2]) == core_drops + 1,
          "H5b the admission wait is refused (and counted) for a per-core status page");
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int capped = submit_flagged(&global_status, QDP_HOST_LOG_ADMIT_WAIT, "host-capped");
    double capped_ms = ms_since(t0);
    printf("held lock: a flagged host record returned %d after %.3f ms (production bound 2 ms)\n", capped, capped_ms);
    check(capped == QDP_HOST_LOG_DROPPED && capped_ms >= 1.9 && capped_ms <= 2.0 + 50.0,
          "H5c a flagged host record waits for the queue lock at most the 2 ms bound, then is refused (counted)");
    __atomic_store_n(&test_admit_ns, 2000000000ull, __ATOMIC_RELEASE);   /* a 2 s bound: scheduling-independent */
    if (pthread_create(&a, NULL, flagged_submitter, NULL)) return 1;
    usleep(20000);
    bool still_waiting = get_int(&admitted_result) == 0;
    pop_hold_set(0);
    pthread_join(a, NULL);
    printf("held lock 20 ms: a flagged host record admitted=%d after %.1f ms\n", get_int(&admitted_result), admitted_ms);
    check(still_waiting && get_int(&admitted_result) == 1,
          "H5d a flagged host record waits while the consumer holds the queue lock, and is admitted when it is released");
    check(wait_terminal(&global_status, 2) && (sink_text(text, sizeof(text)), strstr(text, "host-admitted-after-wait")),
          "H5e the admitted record is delivered");
    check(qdp_host_async_admit_stats_v1 && qdp_host_async_admit_stats_v1(logger, &waits, &refused, &max_ns) == 0 &&
              waits == 2 && refused == 1 && max_ns >= 19000000ull,
          "H5f the admission waits are measured: 2 waits, 1 refused at the bound, the longest >= the 20 ms hold");
    printf("admission stats: waits %llu refused %llu max %.3f ms\n", (unsigned long long)waits,
           (unsigned long long)refused, max_ns / 1e6);
    return failures ? 1 : 0;
}

/* the frontier's budget: the 60 ms drain + the 200 ms handover, and scheduling slack */
static const double FRONTIER_MS = 60.0 + 200.0 + 50.0;

/* the consumer has run once, then parks at its gate; the three exit records are queued behind it */
static bool park_consumer_and_queue(void)
{
    if (!submit_text("before-exit-0") || !wait_terminal(&core_a, 2)) return false;
    gate_set(1);
    (void)submit_text("wake-1");
    if (!wait_flag(&gate_parked, WAIT_MS)) { check(false, "fixture: the consumer parks at its gate"); return false; }
    for (int i = 0; i < 3; i++) if (!submit_text(stats3[i])) return false;
    return true;
}
static bool each_at_most_once(const char *text)
{
    for (int i = 0; i < 3; i++) if (count_of(text, stats3[i]) > 1) return false;
    return count_of(text, "wake-1") <= 1;
}
static void *release_pop_after(void *ms)
{
    usleep((useconds_t)(intptr_t)ms * 1000);
    pop_hold_set(0);
    return NULL;
}
static int held_pop_scenario(void)            /* H6 */
{
    char text[8192];
    pthread_t t;
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(1);
    if (!park_consumer_and_queue()) return 1;
    pop_hold_set(1);
    gate_set(0);                                   /* the consumer pops and parks inside its pop, the lock held */
    if (!wait_flag(&pop_parked, WAIT_MS)) { check(false, "H6 fixture: the consumer parks inside its pop"); return 1; }
    int calls0 = get_int(&sink.calls);
    if (pthread_create(&t, NULL, release_pop_after, (void *)(intptr_t)1000)) return 1;   /* safety release */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    int calls1 = get_int(&sink.calls);
    printf("held pop: exit frontier %d after %.1f ms, sink calls %d -> %d\n", r, ms, calls0, calls1);
    check(r == -ETIMEDOUT && ms <= FRONTIER_MS && calls1 == calls0,
          "H6 the consumer holds the queue lock past the handover deadline: the exit frontier returns within its "
          "bound, incomplete, and writes nothing");
    pthread_join(t, NULL);
    bool settled = wait_terminal(&core_a, 2);
    sink_text(text, sizeof(text));
    check(settled && once_in_order(text, stats3, 3) && get_u64(&core_a.delivered[2]) == get_u64(&core_a.accepted[2]),
          "H6b released afterwards, the consumer delivers every record once (the handover took none over)");
    return failures ? 1 : 0;
}

static int exit_sink_held_scenario(void)      /* H7 */
{
    char text[8192];
    pthread_t t;
    if (!start_logger_with_limits(false, 16, 32768)) return 1;
    sink_release(1);
    if (!park_consumer_and_queue()) return 1;
    sink_release(0);                               /* the consumer is parked: the next sink call is the exit's own */
    __atomic_store_n(&sink.entered, 0, __ATOMIC_RELEASE);
    uint64_t delivered0 = get_u64(&core_a.delivered[2]);
    if (pthread_create(&t, NULL, release_after, (void *)(intptr_t)1000)) return 1;       /* safety release */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    bool entered = get_int(&sink.entered);
    uint64_t delivered1 = get_u64(&core_a.delivered[2]);
    printf("exit-owned sink call held: exit frontier %d after %.1f ms, entered %d, delivered %llu -> %llu\n", r, ms,
           entered, (unsigned long long)delivered0, (unsigned long long)delivered1);
    check(r == -ETIMEDOUT && ms <= FRONTIER_MS && entered && delivered1 == delivered0,
          "H7 the exit-owned first sink call is held past the deadline: the exit frontier returns within its bound, "
          "incomplete, claiming no delivery");
    pthread_join(t, NULL);
    gate_set(0);
    bool settled = wait_terminal(&core_a, 2);
    usleep(100000);
    sink_text(text, sizeof(text));
    check(settled && each_at_most_once(text) &&
              get_u64(&core_a.delivered[2]) + get_u64(&core_a.sink_dropped[2]) == get_u64(&core_a.accepted[2]),
          "H7b after the held write completes, no record is written twice and every accepted record is accounted "
          "delivered or dropped");
    return failures ? 1 : 0;
}

static int eintr_open, eintr_calls;                /* H8's sink: EINTR to every attempt while eintr_open is 0 */
static ssize_t eintr_sink_write(void *opaque, int fd, const void *bytes, size_t len)
{
    (void)opaque;
    __atomic_fetch_add(&eintr_calls, 1, __ATOMIC_RELAXED);
    if (!get_int(&eintr_open)) { errno = EINTR; return -1; }
    return write(fd, bytes, len);
}
static void *eintr_open_after(void *ms)
{
    usleep((useconds_t)(intptr_t)ms * 1000);
    __atomic_store_n(&eintr_open, 1, __ATOMIC_RELEASE);
    return NULL;
}
static int eintr_scenario(void)               /* H8 */
{
    char path[] = "/tmp/w6-host-eintr-XXXXXX";
    int fd = mkstemp(path);
    pthread_t t;
    if (fd < 0) return 1;
    unlink(path);
    init_page(&global_status, 0);
    init_page(&core_a, 7);
    __atomic_store_n(&eintr_open, 1, __ATOMIC_RELEASE);
    qdp_host_async_config_v1 config = {
        .size = sizeof(config), .version = QDP_HOST_ASYNC_V1, .sink_fd = fd, .max_records = 16, .max_bytes = 32768,
        .global_status = &global_status, .sink_write = eintr_sink_write, .sink_cookie = NULL,
    };
    if (qdp_host_async_create_v1(&config, &logger) != 0 || !logger) return 1;
    if (!park_consumer_and_queue()) return 1;
    __atomic_store_n(&eintr_open, 0, __ATOMIC_RELEASE);
    if (pthread_create(&t, NULL, eintr_open_after, (void *)(intptr_t)1000)) return 1;     /* safety */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r = exit_frontier(60);
    double ms = ms_since(t0);
    usleep(50000);
    int calls_a = get_int(&eintr_calls);
    usleep(100000);
    int calls_b = get_int(&eintr_calls);
    printf("EINTR sink: exit frontier %d after %.1f ms, sink calls %d -> %d after it returned\n", r, ms, calls_a,
           calls_b);
    check(r == -ETIMEDOUT && ms <= FRONTIER_MS,
          "H8 a sink that answers EINTR to every attempt: the exit frontier returns within its bound, incomplete");
    check(calls_a == calls_b, "H8b no write is retried once the deadline has passed");
    pthread_join(t, NULL);
    return failures ? 1 : 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || !qdp_host_async_drain_v1) {
        fputs("invalid test: the W6 logger is absent\n", stderr);
        return 2;
    }
    bool a = run_child("late consumer at the exit frontier (H1, H4)", late_consumer_scenario, SCENARIO_MS);
    bool b = run_child("stuck sink at the exit frontier (H2)", stuck_sink_scenario, SCENARIO_MS);
    bool c = run_child("in-flight record at the exit frontier (H3)", inflight_scenario, SCENARIO_MS);
    bool d = run_child("owner record admission against a held queue lock (H5)", admission_scenario, SCENARIO_MS);
    bool e = run_child("consumer holding the queue lock past the handover deadline (H6)", held_pop_scenario,
                       SCENARIO_MS);
    bool f = run_child("exit-owned sink call held past the deadline (H7)", exit_sink_held_scenario, SCENARIO_MS);
    bool g = run_child("EINTR through the handover deadline (H8)", eintr_scenario, SCENARIO_MS);
    return a && b && c && d && e && f && g ? 0 : 1;
}
