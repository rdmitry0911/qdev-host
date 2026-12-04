/* D-W6-LOG-EXIT/FRAME, production-host process test. No guest, GPU, uniq-vgpu
 * core, plugin reload, or filtered core lifecycle operation is exercised. An
 * ordinary test-v2 device supplies the ABI-v2 signal-termination exit path. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum { CAP = 65536 };
typedef struct Capture {
    char log[CAP], trace[64];
    size_t log_len, trace_len;
    int status;
    bool exited, sent_term;
} Capture;

static double now_seconds(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec + now.tv_nsec / 1e9;
}

static bool signal_is_caught(pid_t pid, int signal_number)
{
    char path[80], line[256];
    snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool caught = false;
    while (fgets(line, sizeof(line), f)) {
        unsigned long long mask;
        if (sscanf(line, "SigCgt: %llx", &mask) == 1) {
            caught = (mask & (1ull << (signal_number - 1))) != 0;
            break;
        }
    }
    fclose(f);
    return caught;
}

static void collect(int fd, char *out, size_t *used, size_t capacity)
{
    for (;;) {
        ssize_t n = read(fd, out + *used, capacity - *used - 1);
        if (n <= 0) break;
        *used += (size_t)n;
        out[*used] = '\0';
        if (*used + 1 == capacity) break;
    }
}

static bool run_host(const char *binary, const char *plugin, bool terminate, Capture *out)
{
    int logs[2], trace[2];
    char socket_path[120];
    if (pipe(logs) || pipe(trace)) return false;
    snprintf(socket_path, sizeof(socket_path), "/tmp/qdp-w6-host-%ld.sock", (long)getpid());
    unlink(socket_path);
    pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) {
        char trace_fd[24];
        close(logs[0]); close(trace[0]);
        if (dup2(logs[1], STDERR_FILENO) < 0) _exit(121);
        close(logs[1]);
        snprintf(trace_fd, sizeof(trace_fd), "%d", trace[1]);
        setenv("QDEV_HOST_TEST_TRACE_FD", trace_fd, 1);
        setenv("QDEV_CPU_AFFINITY", "off", 1);
        unsetenv("LD_PRELOAD");
        execl(binary, binary, "--plugin", plugin, "--socket", socket_path, (char *)NULL);
        _exit(122);
    }
    close(logs[1]); close(trace[1]);
    fcntl(logs[0], F_SETFL, fcntl(logs[0], F_GETFL) | O_NONBLOCK);
    fcntl(trace[0], F_SETFL, fcntl(trace[0], F_GETFL) | O_NONBLOCK);
    double deadline = now_seconds() + 6.0;
    while (now_seconds() < deadline) {
        collect(logs[0], out->log, &out->log_len, sizeof(out->log));
        collect(trace[0], out->trace, &out->trace_len, sizeof(out->trace));
        if (terminate && !out->sent_term && strstr(out->log, "vfio-user socket ") &&
            signal_is_caught(pid, SIGTERM)) {
            out->sent_term = kill(pid, SIGTERM) == 0;
        }
        if (waitpid(pid, &out->status, WNOHANG) == pid) { out->exited = true; break; }
        struct pollfd fds[] = { { .fd = logs[0], .events = POLLIN }, { .fd = trace[0], .events = POLLIN } };
        (void)poll(fds, 2, 10);
    }
    if (!out->exited) { kill(pid, SIGKILL); (void)waitpid(pid, &out->status, 0); }
    collect(logs[0], out->log, &out->log_len, sizeof(out->log));
    collect(trace[0], out->trace, &out->trace_len, sizeof(out->trace));
    close(logs[0]); close(trace[0]); unlink(socket_path);
    return out->exited;
}

/* Require one complete marked record carrying the exact byte string, not a
 * substring in an incomplete fragment or an unrelated raw/legacy line. */
static bool exact_framed_once(const char *log, const char *message)
{
    const char *found = strstr(log, message);
    if (!found || strstr(found + 1, message)) return false;
    const char *line = found;
    while (line > log && line[-1] != '\n') --line;
    unsigned long long seq;
    unsigned part, more, len, nl;
    int header_len = 0;
    if (sscanf(line, "[W6 host level=2 seq=%llu part=%u more=%u len=%u nl=%u]%n",
               &seq, &part, &more, &len, &nl, &header_len) != 5 ||
        !header_len || line[header_len] != ' ' || seq == 0 || part != 1 || more || nl ||
        len != strlen(message)) return false;
    const char *end = strchr(found, '\n');
    const char *body = line + header_len + 1;
    static const char suffix[] = " [W6-END]";
    if (!end || body > found || body >= end) return false;
    return body == found && (size_t)(end - found) == strlen(message) + sizeof(suffix) - 1 &&
           !memcmp(found + strlen(message), suffix, sizeof(suffix) - 1);
}

static void check(bool condition, const char *description, int *failures)
{
    printf("%s %s\n", condition ? "PASS" : "FAIL", description);
    if (!condition) ++*failures;
}

/* B before the affinity LOG, A afterward, one or more post-worker LOGs,
 * and one final <=200 ms drain. The trace observes actual calls only. */
static bool startup_and_one_drain(const char *trace)
{
    if (trace[0] != 'B' || trace[1] != 'L' || trace[2] != 'A') return false;
    trace += 3;
    if (*trace++ != 'L') return false;
    while (*trace == 'L') ++trace;
    return trace[0] == 'D' && trace[1] == '\0';
}

int main(int argc, char **argv)
{
    static const char missing[] = "/definitely/not-installed-qdp-w6-test.so";
    static const char early[] = "qdev-host: cpu affinity unchanged (QDEV_CPU_AFFINITY=off)";
    char expected_error[1024];
    Capture error_exit = {0}, term_exit = {0};
    int failures = 0;
    if (argc != 3) return 2;
    (void)dlopen(missing, RTLD_NOW);
    const char *reason = dlerror();
    if (!reason) return 2;
    snprintf(expected_error, sizeof(expected_error), "qdev-host: dlopen %s: %s", missing, reason);

    bool error_ran = run_host(argv[1], missing, false, &error_exit);
    check(error_ran && WIFEXITED(error_exit.status) && WEXITSTATUS(error_exit.status) == 1,
          "missing plugin reaches the ordinary error-exit path", &failures);
    check(exact_framed_once(error_exit.log, early) && exact_framed_once(error_exit.log, expected_error),
          "early affinity and exact error are complete host records", &failures);
    check(startup_and_one_drain(error_exit.trace),
          "error exit bootstraps, activates after affinity and drains exactly once", &failures);

    bool term_ran = run_host(argv[1], argv[2], true, &term_exit);
    check(term_ran && term_exit.sent_term && WIFEXITED(term_exit.status) && WEXITSTATUS(term_exit.status) == 0,
          "test ABI-v2 process reaches its signal termination path", &failures);
    check(exact_framed_once(term_exit.log, early) &&
          exact_framed_once(term_exit.log, "qdev-host: terminating"),
          "ABI-v2 termination retains exact framed host records", &failures);
    check(startup_and_one_drain(term_exit.trace),
          "ABI-v2 _exit drains exactly once after worker activation", &failures);
    if (failures) {
        fprintf(stderr, "error trace='%s' log:\n%s\nterm trace='%s' log:\n%s\n",
                error_exit.trace, error_exit.log, term_exit.trace, term_exit.log);
    }
    printf("RESULT 6 checks, %d failures\n", failures);
    return failures ? 1 : 0;
}
