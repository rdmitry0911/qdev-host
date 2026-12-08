/* D9 R3 (audit HOLD 20261208T115947Z finding 1): the bounded admission wait (QDP_HOST_LOG_ADMIT_WAIT) is the owner's
 * own, never a plugin thread's.  The production qdev-host, linked with tests/w6-host-logger/w6_host_admit_probe.c
 * (an observer of every submit's flag and thread), runs the real host IRQ path without a trigger eventfd: test-v2's
 * IRQ thread calls host_irq_trigger at 500 Hz, libvfio-user's vfu_irq_trigger logs "no fd for interrupt 0" through
 * the registered vfu_log callback synchronously on that plugin thread, and qdev-host turns it into a host record.
 *   O1 the IRQ path ran: the libvfio-user error is in the host log and records were submitted from a non-main thread;
 *   O2 no record submitted from a non-main thread asks for the admission wait (with the wait refused to it, H5a of
 *      w6_host_exit_handover_test proves it is never delayed by a held queue lock);
 *   O3 the owner's exit stats, on the main loop, still ask for it.
 * Usage: w6_host_owner_admission_test QDEV_HOST_WITH_PROBE TEST_V2_SO.  No VM, KVM or GPU. */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/wait.h>
#include <time.h>

static int checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    checks++;
    if (!ok) failures++;
}
static long long millis(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

int main(int argc, char **argv)
{
    char host[PATH_MAX], plugin[PATH_MAX], dir[] = "/tmp/w6-owner-admit.XXXXXX", dev[160], log[160], fdtext[24];
    static char trace[1 << 20], text[1 << 20];
    int pipefd[2], status = 0;
    size_t trace_len = 0;
    bool exited = false;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc != 3 || !realpath(argv[1], host) || !realpath(argv[2], plugin) || !mkdtemp(dir) || pipe(pipefd)) {
        fputs("invalid test: usage: w6_host_owner_admission_test QDEV_HOST_WITH_PROBE TEST_V2_SO\n", stderr);
        return 2;
    }
    snprintf(dev, sizeof(dev), "%s/dev.sock", dir);
    snprintf(log, sizeof(log), "%s/host.log", dir);
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
        close(pipefd[0]);
        snprintf(fdtext, sizeof(fdtext), "%d", pipefd[1]);
        setenv("QDEV_HOST_TEST_ADMIT_FD", fdtext, 1);
        setenv("QDEV_CPU_AFFINITY", "off", 1);
        unsetenv("LD_PRELOAD");
        execl(host, host, "--plugin", plugin, "--plugin-args", "irq_hz=500,fps=30,exit_on_disconnect=1",
              "--socket", dev, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return 2;
    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
    long long end = millis() + 5000;
    while (access(dev, F_OK) != 0 && millis() < end) usleep(10000);
    vfu_mini_connect(dev);
    usleep(300000);                                /* ~150 failed triggers: no trigger eventfd was ever set */
    close(sock);
    sock = -1;
    end = millis() + 10000;
    while (millis() < end) {
        ssize_t n = read(pipefd[0], trace + trace_len, sizeof(trace) - 1 - trace_len);
        if (n > 0) trace_len += (size_t)n;
        if (waitpid(pid, &status, WNOHANG) == pid) { exited = true; break; }
        usleep(10000);
    }
    if (!exited) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
    for (ssize_t n; (n = read(pipefd[0], trace + trace_len, sizeof(trace) - 1 - trace_len)) > 0;) trace_len += (size_t)n;
    int fd = open(log, O_RDONLY);
    ssize_t got = fd >= 0 ? read(fd, text, sizeof(text) - 1) : -1;
    text[got > 0 ? got : 0] = 0;
    if (fd >= 0) close(fd);
    int M = 0, m = 0, P = 0, p = 0;
    for (size_t i = 0; i < trace_len; i++) {
        M += trace[i] == 'M'; m += trace[i] == 'm'; P += trace[i] == 'P'; p += trace[i] == 'p';
    }
    printf("submits: main flagged %d, main unflagged %d, other-thread flagged %d, other-thread unflagged %d; "
           "exit status %d\n", M, m, P, p, exited && WIFEXITED(status) ? WEXITSTATUS(status) : -1);
    check(exited && strstr(text, "qdev-host: libvfio-user error: no fd for interrupt 0") && P + p >= 1,
          "O1 the real host IRQ no-eventfd path ran: libvfio-user's error reached the host log from a non-main thread");
    check(P == 0, "O2 no record submitted from a non-main (plugin) thread asks for the admission wait");
    check(M >= 1 && strstr(text, "qdev-host: stats: "), "O3 the owner's exit stats on the main loop ask for it");
    unlink(log);
    unlink(dev);
    rmdir(dir);
    printf("RESULT %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
