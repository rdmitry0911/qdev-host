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
 *      order, each once. */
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
    return a && b && c ? 0 : 1;
}
