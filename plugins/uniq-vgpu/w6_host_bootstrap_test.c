/* Native owner EXIT bootstrap contract: production byte queue before worker,
 * then worker activation after affinity. File output uses the existing sink
 * double; no qdev host, plugin lifecycle, guest, GPU or reload is exercised. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main
#include <sched.h>

extern int qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *, void **) __attribute__((weak));
extern int qdp_host_async_activate_v1(void *, int, qdp_host_async_sink_write_v1, void *) __attribute__((weak));
extern int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
static unsigned created_threads;
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                          void *(*fn)(void *), void *arg)
{
    __atomic_add_fetch(&created_threads, 1, __ATOMIC_RELAXED);
    return __real_pthread_create(thread, attr, fn, arg);
}
static int selected_cpu, correct_affinity;
static ssize_t affinity_sink(void *opaque, int fd, const void *bytes, size_t len)
{
    cpu_set_t current;
    if (!sched_getaffinity(0, sizeof(current), &current) && CPU_COUNT(&current) == 1 &&
        CPU_ISSET(selected_cpu, &current)) __atomic_store_n(&correct_affinity, 1, __ATOMIC_RELEASE);
    return sink_write(opaque, fd, bytes, len);
}
static int bootstrap_scenario(void)
{
    char path[] = "/tmp/w6-host-bootstrap-XXXXXX", early[] = "early-owned-body", capture[32768] = {0};
    cpu_set_t current, selected;
    int fd = mkstemp(path);
    if (fd < 0 || unlink(path) || sched_getaffinity(0, sizeof(current), &current)) return 1;
    for (selected_cpu = 0; selected_cpu < CPU_SETSIZE && !CPU_ISSET(selected_cpu, &current); selected_cpu++) {}
    if (selected_cpu == CPU_SETSIZE) return 1;
    init_page(&global_status, 0);
    if (qdp_host_async_bootstrap_v1(&global_status, &logger) || !logger) return 1;
    check(__atomic_load_n(&created_threads, __ATOMIC_ACQUIRE) == 0,
          "bootstrap creates no thread before affinity setup");
    int first = submit(&global_status, 2, early, strlen(early), strlen(early));
    check(first == QDP_HOST_LOG_QUEUED && get_u64(&global_status.delivered[2]) == 0,
          "an early message is copied and queued without claiming delivery");
    memset(early, 'X', sizeof(early) - 1);
    CPU_ZERO(&selected); CPU_SET(selected_cpu, &selected);
    if (sched_setaffinity(0, sizeof(selected), &selected)) return 1;
    pthread_mutex_lock(&sink.lock); sink.released = 1; pthread_cond_broadcast(&sink.cond); pthread_mutex_unlock(&sink.lock);
    check(qdp_host_async_activate_v1(logger, fd, affinity_sink, &sink) == 0,
          "worker activation succeeds after affinity setup");
    bool terminal = wait_terminal(&global_status, 2);
    ssize_t n = pread(fd, capture, sizeof(capture) - 1, 0);
    check(terminal && get_u64(&global_status.delivered[2]) == 1 &&
          get_int(&correct_affinity) && __atomic_load_n(&created_threads, __ATOMIC_ACQUIRE) == 1,
          "the sink worker inherits the selected CPU and delivers the early record");
    check(n > 0 && strstr(capture, "early-owned-body") && !strstr(capture, "XXXXXXXXXXXXXXXX"),
          "the early record preserves caller bytes copied before activation");
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_bootstrap_v1 || !qdp_host_async_activate_v1 || !qdp_host_async_submit_v1) {
        fputs("RED: pre-worker host queue capability is absent\n", stderr);
        return 1;
    }
    return run_child("pre-affinity queue and post-affinity activation", bootstrap_scenario, SCENARIO_MS) ? 0 : 1;
}
