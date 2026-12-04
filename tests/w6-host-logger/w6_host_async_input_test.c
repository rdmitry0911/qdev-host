/* Native byte-service input contract: a trusted total below the cap cannot be
 * represented by fewer accessible bytes than the total. No printf involved. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

static int incomplete_scenario(void)
{
    enum { ATTEMPTS = 4 };
    int accepted = 0, refused = 0;
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    for (unsigned i = 0; i < ATTEMPTS; i++) {
        int result = submit(&core_b, 2, "xy", 2, 5);
        accepted += result == QDP_HOST_LOG_QUEUED;
        refused += result == QDP_HOST_LOG_DROPPED;
    }
    check(!accepted && refused == ATTEMPTS && get_u64(&core_b.accepted[2]) == 0 &&
          get_u64(&core_b.admission_dropped[2]) == ATTEMPTS,
          "incomplete trusted input below MAXIN is refused and counted, never published as complete");
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
    check(wait_terminal(&core_a, 0), "the independent first record still reaches a terminal sink status");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1) return 1;
    return run_child("trusted byte length validation", incomplete_scenario, SCENARIO_MS) ? 0 : 1;
}
