/* Native owner contract: host-global losses produce one summary after output
 * resumes. The production byte logger is linked; only the real-file sink
 * boundary is held and fails once. Summary field spelling is test-facing. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

extern int qdp_host_async_drain_v1(void *, unsigned) __attribute__((weak));
static int summary_scenario(void)
{
    static char capture[65536];
    if (!start_logger(true)) return 1;
    int first = QDP_HOST_LOG_DROPPED;
    for (unsigned i = 0; i < 100 && first == QDP_HOST_LOG_DROPPED; i++) {
        first = submit(&global_status, 2, "host-first", 10, 10);
        if (first == QDP_HOST_LOG_DROPPED) usleep(1000);
    }
    if (first != QDP_HOST_LOG_QUEUED || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    for (unsigned i = 0; i < BURST; i++) (void)submit(&global_status, 2, "burst", 5, 5);
    check(get_u64(&global_status.admission_dropped[2]) > 0 && get_u64(&global_status.delivered[2]) == 0,
          "saturation counts host-global losses while the sink is held");
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
    bool terminal = wait_terminal(&global_status, 2);
    int drained = qdp_host_async_drain_v1(logger, 200);
    char *summary = NULL;
    for (unsigned i = 0; i < WAIT_MS; i++) {
        ssize_t n = pread(get_int(&sink.observed_fd), capture, sizeof(capture) - 1, 0);
        if (n > 0) { capture[n] = '\0'; summary = strstr(capture, "host-drop-summary "); if (summary) break; }
        usleep(1000);
    }
    uint64_t expected = get_u64(&global_status.admission_dropped[2]) + get_u64(&global_status.sink_dropped[2]);
    unsigned long long parsed = 0;
    if (summary) (void)sscanf(summary, "host-drop-summary dropped=%llu", &parsed);
    check(terminal && !drained && summary && !strstr(summary + 1, "host-drop-summary ") && parsed == expected,
          "one complete host-global summary reports each lost original record once");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || !qdp_host_async_drain_v1) return 1;
    return run_child("host-global summary after recovery", summary_scenario, SCENARIO_MS) ? 0 : 1;
}
