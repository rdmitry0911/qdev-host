/* Owner EXIT/PREWORKER contract on a bootstrapped byte logger. Each case is
 * fork-isolated; pipes/files/sockets are real native fd boundaries. */
#define main w6_host_async_full_fixture_main
#include "w6_host_async_native_test.c"
#undef main
#include <stdarg.h>
#include <sys/socket.h>

extern int qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *, void **) __attribute__((weak));
extern int qdp_host_async_preworker_flush_v1(void *, int) __attribute__((weak));
extern ssize_t __real_write(int, const void *, size_t);
extern int __real_clock_gettime(clockid_t, struct timespec *);
extern void *__real_memcpy(void *, const void *, size_t);
static int guarded_fd = -1, guarded_writes;
static int fake_clock_enabled, fake_expired, framed_writes, inject_eintr, inject_short;
static int frame_builds_after_expiry, body_copies_after_expiry;
int __wrap_snprintf(char *output, size_t size, const char *fmt, ...)
{
    va_list ap;
    if (fake_clock_enabled && fake_expired && strstr(fmt, "[W6 ")) ++frame_builds_after_expiry;
    va_start(ap, fmt);
    int result = vsnprintf(output, size, fmt, ap);
    va_end(ap);
    return result;
}
void *__wrap_memcpy(void *dest, const void *src, size_t size)
{
    if (fake_clock_enabled && fake_expired && size > 1000) ++body_copies_after_expiry;
    return __real_memcpy(dest, src, size);
}
int __wrap_clock_gettime(clockid_t which, struct timespec *value)
{
    if (fake_clock_enabled && which == CLOCK_MONOTONIC) {
        value->tv_sec = 100;
        value->tv_nsec = fake_expired ? 250000000 : 0;
        return 0;
    }
    return __real_clock_gettime(which, value);
}
ssize_t __wrap_write(int fd, const void *buf, size_t count)
{
    if (fd == guarded_fd) ++guarded_writes;
    if (count && ((const char *)buf)[0] == '\n' && inject_eintr) {
        inject_eintr = 0; errno = EINTR; return -1;
    }
    if (count && ((const char *)buf)[0] == '\n' && inject_short) {
        inject_short = 0; ++framed_writes;
        return __real_write(fd, buf, count > 20 ? 20 : count - 1);
    }
    ssize_t n = __real_write(fd, buf, count);
    if (fake_clock_enabled && n > 0 && count && ((const char *)buf)[0] == '\n') {
        ++framed_writes;
        fake_expired = 1;
    }
    return n;
}
static bool bootstrap_one(void)
{
    init_page(&global_status, 0);
    if (qdp_host_async_bootstrap_v1(&global_status, &logger) || !logger) return false;
    return submit(&global_status, 2, "early-message", 13, 13) == QDP_HOST_LOG_QUEUED;
}
static bool deadline_ok(struct timespec a, struct timespec b)
{
    int64_t ns = (int64_t)(b.tv_sec - a.tv_sec) * 1000000000 + b.tv_nsec - a.tv_nsec;
    return ns >= 0 && ns <= 200000000;
}
static int regular_scenario(void)
{
    char path[] = "/tmp/w6-preworker-regular-XXXXXX";
    struct stat st;
    struct timespec a, b;
    int fd = mkstemp(path);
    if (fd < 0 || unlink(path) || !bootstrap_one()) return 1;
    guarded_fd = fd;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int rc = qdp_host_async_preworker_flush_v1(logger, fd);
    clock_gettime(CLOCK_MONOTONIC, &b);
    check(!rc && deadline_ok(a, b) && !guarded_writes && !fstat(fd, &st) && st.st_size == 0 &&
          get_u64(&global_status.sink_dropped[2]) == 1 && get_u64(&global_status.delivered[2]) == 0,
          "regular-file bootstrap record is skipped and counted without a sink write");
    return failures ? 1 : 0;
}
static int pipe_scenario(void)
{
    int fds[2]; char bytes[4096] = {0};
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) || !bootstrap_one()) return 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    ssize_t n = read(fds[0], bytes, sizeof(bytes) - 1);
    check(!rc && n > 0 && bytes[0] == '\n' && bytes[n - 1] == '\n' && strstr(bytes, "[W6 host ") &&
          strstr(bytes, "early-message") && strstr(bytes, "[W6-END]") &&
          get_u64(&global_status.delivered[2]) == 1 && !get_u64(&global_status.sink_dropped[2]),
          "a pipe receives one complete marked early record and terminal delivery status");
    return failures ? 1 : 0;
}
static int full_pipe_scenario(void)
{
    int fds[2]; char fill[4096]; struct timespec a, b;
    memset(fill, 'x', sizeof(fill));
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) || !bootstrap_one()) return 1;
    while (write(fds[1], fill, sizeof(fill)) > 0) {}
    if (errno != EAGAIN) return 1;
    clock_gettime(CLOCK_MONOTONIC, &a);
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    clock_gettime(CLOCK_MONOTONIC, &b);
    check(!rc && deadline_ok(a, b) && get_u64(&global_status.sink_dropped[2]) == 1 &&
          get_u64(&global_status.delivered[2]) == 0,
          "a full nonblocking pipe drops and counts the record within the deadline");
    return failures ? 1 : 0;
}
static int socket_scenario(void)
{
    int fds[2]; char bytes[4096] = {0};
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0, fds) || !bootstrap_one()) return 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[0]);
    ssize_t n = read(fds[1], bytes, sizeof(bytes) - 1);
    check(!rc && n > 0 && bytes[0] == '\n' && bytes[n - 1] == '\n' && strstr(bytes, "early-message") &&
          strstr(bytes, "[W6-END]") && get_u64(&global_status.delivered[2]) == 1,
          "a socket receives the marked early record through a nonblocking send");
    return failures ? 1 : 0;
}
static int deadline_scenario(void)
{
    int fds[2]; char body[8200], bytes[8192] = {0};
    memset(body, 'L', sizeof(body));
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC)) return 1;
    init_page(&global_status, 0);
    if (qdp_host_async_bootstrap_v1(&global_status, &logger) ||
        submit(&global_status, 2, body, sizeof(body), sizeof(body)) != QDP_HOST_LOG_QUEUED) return 1;
    fake_clock_enabled = 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    fake_clock_enabled = 0;
    ssize_t n = read(fds[0], bytes, sizeof(bytes) - 1);
    check(!rc && framed_writes == 1 && n > 0 && strstr(bytes, "[W6-END]") &&
          get_u64(&global_status.sink_dropped[2]) == 1 &&
          get_u64(&global_status.sink_fragments_dropped[2]) == 0 &&
          get_u64(&global_status.delivered[2]) == 0,
          "deadline after one complete chunk drops the original without inventing short fragments");
    return failures ? 1 : 0;
}
static int short_scenario(void)
{
    int fds[2]; char body[8200], bytes[8192] = {0};
    memset(body, 'L', sizeof(body));
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC)) return 1;
    init_page(&global_status, 0);
    if (qdp_host_async_bootstrap_v1(&global_status, &logger) ||
        submit(&global_status, 2, body, sizeof(body), sizeof(body)) != QDP_HOST_LOG_QUEUED) return 1;
    inject_short = 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    ssize_t n = read(fds[0], bytes, sizeof(bytes) - 1);
    check(!rc && framed_writes == 1 && n == 20 && !strstr(bytes, "[W6-END]") &&
          get_u64(&global_status.sink_dropped[2]) == 1 &&
          get_u64(&global_status.sink_fragments_dropped[2]) == 1,
          "a short first chunk is not retried and the actual short fragment is counted once");
    return failures ? 1 : 0;
}
static int eintr_scenario(void)
{
    int fds[2]; char bytes[4096] = {0};
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) || !bootstrap_one()) return 1;
    inject_eintr = 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    ssize_t n = read(fds[0], bytes, sizeof(bytes) - 1);
    check(!rc && !inject_eintr && n > 0 && strstr(bytes, "early-message") &&
          strstr(bytes, "[W6-END]") && get_u64(&global_status.delivered[2]) == 1,
          "EINTR is retried within the same deadline and the complete chunk is delivered");
    return failures ? 1 : 0;
}
static int closed_pipe_scenario(void)
{
    int fds[2];
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) || !bootstrap_one()) return 1;
    close(fds[0]);
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    check(!rc && get_u64(&global_status.sink_dropped[2]) == 1 &&
          get_u64(&global_status.delivered[2]) == 0,
          "a closed pipe is counted without terminating the process");
    return failures ? 1 : 0;
}
static int full_ring_deadline_scenario(void)
{
    enum { RECORDS = 64, BODY = 16000 };
    static char body[BODY];
    int fds[2];
    memset(body, '[', sizeof(body)); /* every byte needs escaping */
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC)) return 1;
    init_page(&global_status, 0);
    if (qdp_host_async_bootstrap_v1(&global_status, &logger)) return 1;
    for (unsigned i = 0; i < RECORDS; i++)
        if (submit(&global_status, 2, body, sizeof(body), sizeof(body)) != QDP_HOST_LOG_QUEUED) return 1;
    fake_clock_enabled = 1;
    int rc = qdp_host_async_preworker_flush_v1(logger, fds[1]);
    fake_clock_enabled = 0;
    check(!rc && framed_writes == 1 && !frame_builds_after_expiry && !body_copies_after_expiry &&
          get_u64(&global_status.accepted[2]) == RECORDS &&
          get_u64(&global_status.sink_dropped[2]) == RECORDS &&
          get_u64(&global_status.sink_fragments_dropped[2]) == 0,
          "after deadline a full ring drops original records without copying or formatting later bodies");
    return failures ? 1 : 0;
}
int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    if (!qdp_host_async_bootstrap_v1 || !qdp_host_async_preworker_flush_v1 || !qdp_host_async_submit_v1) {
        fputs("RED: pre-worker exit logger capability is absent\n", stderr);
        return 1;
    }
    bool a = run_child("pre-worker regular-file skip", regular_scenario, SCENARIO_MS);
    bool b = run_child("pre-worker pipe output", pipe_scenario, SCENARIO_MS);
    bool c = run_child("pre-worker full-pipe progress", full_pipe_scenario, SCENARIO_MS);
    bool d = run_child("pre-worker socket output", socket_scenario, SCENARIO_MS);
    bool e = run_child("pre-worker long-record deadline", deadline_scenario, SCENARIO_MS);
    bool f = run_child("pre-worker short write", short_scenario, SCENARIO_MS);
    bool g = run_child("pre-worker EINTR", eintr_scenario, SCENARIO_MS);
    bool h = run_child("pre-worker closed pipe", closed_pipe_scenario, SCENARIO_MS);
    bool i = run_child("pre-worker full-ring deadline", full_ring_deadline_scenario, SCENARIO_MS);
    return a && b && c && d && e && f && g && h && i ? 0 : 1;
}
