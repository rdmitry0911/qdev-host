/* Native reference contract for the byte-counted host async admission and
 * eventual status path only. It reuses the full fixture's real-file sink
 * double and links production symbols; it does not implement a queue. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

static int submit_done, submit_bad;
static void *submit_burst(void *unused)
{
    (void)unused;
    for (unsigned i = 0; i < BURST; i++) {
        int a = submit(&core_a, 1, "core-a", 6, 6);
        int b = submit(&core_b, 3, "core-b", 6, 6);
        if ((a != QDP_HOST_LOG_QUEUED && a != QDP_HOST_LOG_DROPPED) ||
            (b != QDP_HOST_LOG_QUEUED && b != QDP_HOST_LOG_DROPPED))
            __atomic_store_n(&submit_bad, 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&submit_done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static int submit_scenario(void)
{
    pthread_t producer, shutdown_thread;
    char mutable_body[] = "stable-body-original";
    char output[4096] = {0};
    if (!start_logger(true) || !accepted_first_record()) return 1;
    check(wait_flag(&sink.entered, WAIT_MS) && get_int(&sink.regular_file),
          "the production consumer reaches a stalled regular-file sink");
    check(get_u64(&core_a.accepted[0]) == 1 && get_u64(&core_a.delivered[0]) == 0 &&
          get_u64(&core_a.sink_dropped[0]) == 0,
          "admission is not reported as delivery while the sink is held");
    int copy_result = QDP_HOST_LOG_DROPPED;
    for (unsigned i = 0; i < 100 && copy_result == QDP_HOST_LOG_DROPPED; i++) {
        copy_result = submit(&core_b, 0, mutable_body, strlen(mutable_body), strlen(mutable_body));
        if (copy_result == QDP_HOST_LOG_DROPPED) usleep(1000);
    }
    check(copy_result == QDP_HOST_LOG_QUEUED, "mutable record is admitted before caller memory changes");
    memset(mutable_body, 'X', sizeof(mutable_body) - 1);
    if (pthread_create(&producer, NULL, submit_burst, NULL)) return 1;
    bool finished = wait_flag(&submit_done, WAIT_MS);
    check(finished && !get_int(&submit_bad), "byte-counted producers finish while the sink is held");
    if (!finished) return 1;
    pthread_join(producer, NULL);
    check(get_u64(&core_a.accepted[1]) + get_u64(&core_a.admission_dropped[1]) == BURST &&
          get_u64(&core_b.accepted[3]) + get_u64(&core_b.admission_dropped[3]) == BURST &&
          get_u64(&core_a.admission_dropped[1]) && get_u64(&core_b.admission_dropped[3]),
          "saturation accounts each owner and severity without waiting");
    memset(oversized, 'x', sizeof(oversized));
    int oversize_result = submit(&core_a, 2, oversized, QDP_HOST_LOG_MAX_INPUT + 1,
                                 QDP_HOST_LOG_TOTAL_UNKNOWN);
    check(oversize_result == QDP_HOST_LOG_DROPPED && get_u64(&core_a.oversize[2]) == 1 &&
          get_u64(&core_a.admission_dropped[2]) == 1,
          "one oversize event and one rejected record are distinct losses");
    if (pthread_create(&shutdown_thread, NULL, shutdown_request, NULL)) return 1;
    bool shutdown_returned = wait_flag(&shutdown_done, WAIT_MS);
    check(shutdown_returned, "shutdown hint returns while the sink remains blocked");
    if (!shutdown_returned) return 1;
    pthread_join(shutdown_thread, NULL);
    uint64_t before = get_u64(&core_b.accepted[2]) + get_u64(&core_b.admission_dropped[2]);
    int retained = submit(&core_b, 2, "retained", 8, 8);
    check((retained == QDP_HOST_LOG_QUEUED || retained == QDP_HOST_LOG_DROPPED) &&
          get_u64(&core_b.accepted[2]) + get_u64(&core_b.admission_dropped[2]) == before + 1,
          "retained byte producer remains safe and accounted after shutdown hint");
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
    check(wait_terminal(&core_a, 0) && get_u64(&core_a.delivered[0]) == 0 &&
          get_u64(&core_a.sink_dropped[0]) == 1 &&
          get_u64(&core_a.sink_fragments_dropped[0]) == 0,
          "a later EAGAIN counts the lost record without inventing a positive short fragment");
    check(wait_terminal(&core_a, 1) && wait_terminal(&core_b, 3),
          "every admitted tested record reaches a terminal sink status");
    bool copied = wait_terminal(&core_b, 0);
    ssize_t n = pread(get_int(&sink.observed_fd), output, sizeof(output) - 1, 0);
    check(copied && n > 0 && strstr(output, "stable-body-original") && !strstr(output, "XXXXXXXXXXXXXXXX"),
          "admission copies caller-owned bytes before the producer mutates them");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || !qdp_host_async_shutdown_hint_v1) {
        fprintf(stderr, "RED: production byte-counted async logger is unavailable\n");
        return 1;
    }
    bool a = run_child("production byte-counted admission/status", submit_scenario, SCENARIO_MS);
    bool b = run_child("production byte queue enforces its byte budget", byte_budget_scenario, SCENARIO_MS);
    bool c = run_child("process exits with its regular-file sink still blocked", exit_scenario, SCENARIO_MS);
    return a && b && c ? 0 : 1;
}
