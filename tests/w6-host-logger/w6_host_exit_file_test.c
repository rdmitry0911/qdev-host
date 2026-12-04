/* Production exit/FILE-lock control. Includes the real host source and wraps
 * only drain-call observation; no plugin, guest, GPU, reload or core lifecycle. */
#define main qdp_host_main_under_test
#include "../../qdev-host.c"
#undef main
#include <poll.h>
#include <sys/wait.h>

static int event_fd = -1;
static int locked;
int __real_qdp_host_async_drain_v1(void *, unsigned);
int __wrap_qdp_host_async_drain_v1(void *logger, unsigned timeout_ms)
{
    (void)write(event_fd, "D", 1);
    int result = __real_qdp_host_async_drain_v1(logger, timeout_ms);
    (void)write(event_fd, "d", 1);
    return result;
}
static void *hold_stderr_file(void *unused)
{
    (void)unused;
    flockfile(stderr);
    __atomic_store_n(&locked, 1, __ATOMIC_RELEASE);
    for (;;) pause();
    return NULL;
}
static double time_seconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
}
typedef struct Observed {
    char events[64], logs[8192];
    size_t event_len, log_len;
    int status;
    bool exited;
} Observed;
static void collect(int fd, char *out, size_t *used, size_t cap)
{
    for (;;) {
        if (*used + 1 >= cap) return;
        ssize_t n = read(fd, out + *used, cap - *used - 1);
        if (n <= 0) return;
        *used += (size_t)n;
        out[*used] = '\0';
    }
}
static bool run_case(bool lock_file, bool v2, Observed *out)
{
    int events[2], logs[2];
    if (pipe(events) || pipe(logs)) return false;
    pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) {
        pthread_t thread;
        close(events[0]); close(logs[0]);
        event_fd = events[1];
        if (dup2(logs[1], STDERR_FILENO) < 0) _exit(121);
        close(logs[1]);
        host_log_bootstrap();
        LOG("file-lock-control");
        host_log_activate();
        if (lock_file) {
            if (pthread_create(&thread, NULL, hold_stderr_file, NULL)) _exit(122);
            while (!__atomic_load_n(&locked, __ATOMIC_ACQUIRE)) sched_yield();
        }
        (void)write(event_fd, "H", 1);
        if (v2) { abi = 2; host_exit(0); }
        host_log_exit(0);
    }
    close(events[1]); close(logs[1]);
    fcntl(events[0], F_SETFL, fcntl(events[0], F_GETFL) | O_NONBLOCK);
    fcntl(logs[0], F_SETFL, fcntl(logs[0], F_GETFL) | O_NONBLOCK);
    double deadline = time_seconds() + 1.0;
    while (time_seconds() < deadline) {
        collect(events[0], out->events, &out->event_len, sizeof(out->events));
        collect(logs[0], out->logs, &out->log_len, sizeof(out->logs));
        if (waitpid(pid, &out->status, WNOHANG) == pid) { out->exited = true; break; }
        struct pollfd fds[] = { { .fd = events[0], .events = POLLIN }, { .fd = logs[0], .events = POLLIN } };
        (void)poll(fds, 2, 10);
    }
    if (!out->exited) { kill(pid, SIGKILL); (void)waitpid(pid, &out->status, 0); }
    collect(events[0], out->events, &out->event_len, sizeof(out->events));
    collect(logs[0], out->logs, &out->log_len, sizeof(out->logs));
    close(events[0]); close(logs[0]);
    return out->exited && WIFEXITED(out->status) && WEXITSTATUS(out->status) == 0;
}

int main(void)
{
    int failures = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (int v2 = 0; v2 <= 1; ++v2) {
        Observed clear = {0}, held = {0};
        bool clear_exit = run_case(false, v2 != 0, &clear);
        bool clear_ok = clear_exit && !strcmp(clear.events, "HDd") &&
                        strstr(clear.logs, "qdev-host: file-lock-control [W6-END]");
        printf("%s %s exit drains and terminates with the FILE lock free\n",
               clear_ok ? "PASS" : "FAIL", v2 ? "ABI-v2" : "ordinary");
        failures += !clear_ok;
        bool held_exit = run_case(true, v2 != 0, &held);
        bool held_ok = held_exit && !strcmp(held.events, "HDd") &&
                       strstr(held.logs, "qdev-host: file-lock-control [W6-END]");
        printf("%s %s exit terminates after its drain with stderr FILE lock held\n",
               held_ok ? "PASS" : "FAIL", v2 ? "ABI-v2" : "ordinary");
        if (!held_ok) printf("OBSERVED exit=%d events='%s' complete_frame=%d\n",
                             held_exit, held.events,
                             strstr(held.logs, "qdev-host: file-lock-control [W6-END]") != NULL);
        failures += !held_ok;
    }
    printf("RESULT 4 checks, %d failures\n", failures);
    return failures ? 1 : 0;
}
