/* Native owner MAXIN/OVERSIZE contract for a proposed size/version extension.
 * Provenance field values here are candidate internal ABI choices, not owner
 * prescribed spelling. The only double is the existing real-file sink hook. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

enum { TEST_RECORD_V2 = 2, TEST_COMPLETE = 0, TEST_OVERSIZE_UNKNOWN = 1,
       TEST_OVERSIZE_EXACT = 2, TEST_UPSTREAM_COUNTED = 1 };
_Static_assert(QDP_HOST_ASYNC_RECORD_V2 == TEST_RECORD_V2 &&
               (unsigned)QDP_HOST_LOG_COMPLETE == TEST_COMPLETE &&
               (unsigned)QDP_HOST_LOG_OVERSIZE_UNKNOWN == TEST_OVERSIZE_UNKNOWN &&
               (unsigned)QDP_HOST_LOG_OVERSIZE_EXACT == TEST_OVERSIZE_EXACT &&
               QDP_HOST_LOG_UPSTREAM_COUNTED == TEST_UPSTREAM_COUNTED,
               "candidate provenance ABI differs from the native observer");
static char body[QDP_HOST_LOG_MAX_INPUT];
static char output[65536];
static int submit_v2(qdp_host_sink_status_v1 *page, int level, size_t length,
                     uint64_t total, uint32_t provenance, uint32_t accounting_flags)
{
    qdp_host_async_record_v2 r = { .base = {
        .size = sizeof(r), .version = TEST_RECORD_V2, .status = page, .level = level,
        .body = body, .body_len = length, .total_len = total,
    }, .provenance = provenance, .accounting_flags = accounting_flags };
    return qdp_host_async_submit_v1(logger, &r.base);
}
static void release_sink(void)
{
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
}
static int oversize_scenario(void)
{
    memset(body, 'P', sizeof(body));
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    /* The shim has already counted this one event; the host must not count it
     * a second time when the marked record reaches its final sink. */
    __atomic_store_n(&core_b.oversize[1], 1, __ATOMIC_RELEASE);
    int admitted = submit_v2(&core_b, 1, sizeof(body), QDP_HOST_LOG_TOTAL_UNKNOWN,
                             TEST_OVERSIZE_UNKNOWN, TEST_UPSTREAM_COUNTED);
    check(admitted == QDP_HOST_LOG_QUEUED, "explicit unknown-total capped bytes are admitted");
    release_sink();
    if (admitted != QDP_HOST_LOG_QUEUED) return 1;
    bool finished = wait_terminal(&core_b, 1);
    ssize_t n = pread(get_int(&sink.observed_fd), output, sizeof(output) - 1, 0);
    const char *marker = "\\x5Boversize total>=16385]";
    char *first = n > 0 ? strstr(output, marker) : NULL;
    check(finished && get_u64(&core_b.delivered[1]) == 1 && first && !strstr(first + 1, marker),
          "the final framed sink carries the lower-bound marker exactly once");
    check(get_u64(&core_b.oversize[1]) == 1,
          "a shim-origin oversize event is not counted again by the host");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
static int invalid_scenario(void)
{
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    int a = submit_v2(&core_b, 2, 1, QDP_HOST_LOG_TOTAL_UNKNOWN, TEST_OVERSIZE_UNKNOWN, 0);
    int b = submit_v2(&core_b, 2, sizeof(body), QDP_HOST_LOG_MAX_INPUT, TEST_OVERSIZE_EXACT, 0);
    int c = submit_v2(&core_b, 2, 2, 5, TEST_COMPLETE, 0);
    check(a == QDP_HOST_LOG_DROPPED && b == QDP_HOST_LOG_DROPPED && c == QDP_HOST_LOG_DROPPED &&
          get_u64(&core_b.accepted[2]) == 0 && get_u64(&core_b.admission_dropped[2]) == 3 &&
          get_u64(&core_b.oversize[2]) == 0,
          "invalid provenance is refused without inventing oversize events");
    release_sink();
    return failures ? 1 : 0;
}
static int exact_and_complete_scenario(void)
{
    memset(body, 'P', sizeof(body));
    if (!start_logger_with_limits(false, 4, 65536) || !accepted_first_record() ||
        !wait_flag(&sink.entered, WAIT_MS)) return 1;
    int exact = submit_v2(&core_a, 1, sizeof(body), 20000, TEST_OVERSIZE_EXACT, 0);
    int complete = submit_v2(&core_b, 3, sizeof(body), sizeof(body), TEST_COMPLETE, 0);
    check(exact == QDP_HOST_LOG_QUEUED && complete == QDP_HOST_LOG_QUEUED,
          "trusted oversize and exactly capped complete records are both admitted");
    release_sink();
    if (exact != QDP_HOST_LOG_QUEUED || complete != QDP_HOST_LOG_QUEUED) return 1;
    bool done = wait_terminal(&core_a, 1) && wait_terminal(&core_b, 3);
    ssize_t n = pread(get_int(&sink.observed_fd), output, sizeof(output) - 1, 0);
    const char *marker = "\\x5Boversize total=20000]";
    char *first = n > 0 ? strstr(output, marker) : NULL;
    check(done && first && !strstr(first + 1, marker) && !strstr(output, "total>=16385"),
          "the trusted marker appears once and the complete record receives none");
    check(get_u64(&core_a.oversize[1]) == 1 && get_u64(&core_b.oversize[3]) == 0 &&
          get_u64(&core_a.delivered[1]) == 1 && get_u64(&core_b.delivered[3]) == 1,
          "exact oversize and complete delivery preserve separate event counts");
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1) return 1;
    bool a = run_child("unknown-total provenance and single event", oversize_scenario, SCENARIO_MS);
    bool b = run_child("inconsistent provenance is rejected", invalid_scenario, SCENARIO_MS);
    bool c = run_child("trusted total and exact-cap complete", exact_and_complete_scenario, SCENARIO_MS);
    return a && b && c ? 0 : 1;
}
