/* Native owner EXIT worker-drain contract. A real regular-file fd is held by
 * the existing sink boundary double; no host, guest, GPU or reload is used. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main

extern int qdp_host_async_drain_v1(void *, unsigned) __attribute__((weak));
static double elapsed_ms(struct timespec a, struct timespec b)
{
    return (double)(b.tv_sec - a.tv_sec) * 1000.0 + (double)(b.tv_nsec - a.tv_nsec) / 1000000.0;
}
static void release_held_sink(void)
{
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
}
static void *release_later(void *unused)
{
    (void)unused;
    usleep(10000);
    release_held_sink();
    return NULL;
}
static int stalled_scenario(void)
{
    struct timespec a, b;
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int result = qdp_host_async_drain_v1(logger, 60);
    clock_gettime(CLOCK_MONOTONIC, &b);
    double measured_ms = elapsed_ms(a, b);
    printf("held-sink drain CLOCK_MONOTONIC %.3f ms for a 60 ms budget\n", measured_ms);
    check(result == -ETIMEDOUT && measured_ms <= 200.0 &&
          get_u64(&core_a.accepted[0]) == 1 && get_u64(&core_a.delivered[0]) == 0,
          "one drain attempt stops within the ceiling while the sink remains held");
    release_held_sink();
    check(wait_terminal(&core_a, 0) && qdp_host_async_drain_v1(logger, 60) == 0 &&
          get_u64(&core_a.delivered[0]) == 1,
          "a later independent drain observes completed sink delivery");
    return failures ? 1 : 0;
}
static int recovery_scenario(void)
{
    pthread_t releaser;
    if (!start_logger(false) || !accepted_first_record() || !wait_flag(&sink.entered, WAIT_MS)) return 1;
    if (submit(&core_b, 3, "second", 6, 6) != QDP_HOST_LOG_QUEUED) return 1;
    if (pthread_create(&releaser, NULL, release_later, NULL)) return 1;
    int result = qdp_host_async_drain_v1(logger, 200);
    pthread_join(releaser, NULL);
    check(result == 0 && get_u64(&core_a.delivered[0]) == 1 && get_u64(&core_b.delivered[3]) == 1,
          "one bounded drain waits for its entire captured queue frontier when the sink recovers");
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || !qdp_host_async_drain_v1) {
        fputs("RED: bounded worker-drain capability is absent\n", stderr);
        return 1;
    }
    bool a = run_child("held-sink bounded drain", stalled_scenario, SCENARIO_MS);
    bool b = run_child("recovered-sink drain frontier", recovery_scenario, SCENARIO_MS);
    return a && b ? 0 : 1;
}
