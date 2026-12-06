/* vfu-log-diag-test: L93 diagnostic receipts of the real qdev-host binary + test-v2 plugin (apple-virgl
 * analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c): a failed interrupt trigger was invisible).
 *   D1 exit-on-disconnect: the client goes, test-v2 returns QDP_RESET_EXIT, qdev-host exits 0.
 *   D2 libvfio-user's own errors reach the qdev-host log: test-v2's IRQ thread raises vector 0 at irq_hz while the
 *      client has set no trigger eventfd, so every vfu_irq_trigger() logs "no fd for interrupt 0" (LOG_ERR) and fails.
 *   D3 they are rate-limited: hundreds of failures within 60 s give exactly 21 routed lines (the first 20, then one
 *      when the 60 s window opens; the rest are counted for the next window).
 *   D4 the stats (irqs / irqs dropped) are printed at that exit, after the exit line, and count the failures.
 * No VM, KVM or GPU.  QMAC_TEST_HOST / QMAC_TEST_PLUGIN select another build.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <time.h>

static int checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

static int64_t millis(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

int main(void)
{
    const char *host = getenv("QMAC_TEST_HOST") ? getenv("QMAC_TEST_HOST") : "./qdev-host";
    const char *plugin = getenv("QMAC_TEST_PLUGIN") ? getenv("QMAC_TEST_PLUGIN") : "plugins/test-v2/test-v2.so";
    char host_abs[PATH_MAX], plugin_abs[PATH_MAX], dir[] = "/tmp/qmac-vfulog.XXXXXX", dev[108], log[108], line[1024];
    int status = 0, routed = 0, no_fd = 0, exit_line = 0, stats_line = 0, n = 0;
    uint64_t irqs = 0, dropped = 0;
    bool exited = false;
    int64_t end;
    pid_t pid;
    FILE *f;

    if (!realpath(host, host_abs) || !realpath(plugin, plugin_abs) || !mkdtemp(dir)) {
        perror("test inputs");
        return 2;
    }
    snprintf(dev, sizeof(dev), "%s/dev.sock", dir);
    snprintf(log, sizeof(log), "%s/host.log", dir);
    pid = fork();
    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);

        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        execl(host_abs, host_abs, "--plugin", plugin_abs, "--plugin-args", "irq_hz=500,fps=30,exit_on_disconnect=1",
              "--socket", dev, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        perror("fork");
        return 2;
    }
    end = millis() + 5000;
    while (access(dev, F_OK) != 0 && millis() < end) {
        usleep(10000);
    }
    vfu_mini_connect(dev);
    usleep(1000000);                      /* ~500 failed triggers: no trigger eventfd was ever set */
    close(sock);
    sock = -1;
    end = millis() + 10000;
    while (millis() < end) {
        if (waitpid(pid, &status, WNOHANG) == pid) {
            exited = true;
            break;
        }
        usleep(20000);
    }
    if (!exited) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    check(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "D1 exit-on-disconnect: qdev-host exited by itself with status 0 after the client went");

    f = fopen(log, "r");
    while (f && fgets(line, sizeof(line), f)) {
        n++;
        if (strstr(line, "qdev-host: libvfio-user ")) {
            routed++;
            if (strstr(line, "qdev-host: libvfio-user error: no fd for interrupt 0")) {
                no_fd++;
            }
        }
        if (!exit_line && strstr(line, "the plugin cannot serve another client (QDP_RESET_EXIT): exiting")) {
            exit_line = n;
        }
        if (strstr(line, "qdev-host: stats: v2: ")) {
            const char *p = strstr(line, ", irqs ");

            stats_line = n;
            if (!p || sscanf(p, ", irqs %" SCNu64 " (dropped %" SCNu64 ")", &irqs, &dropped) != 2) {
                irqs = dropped = 0;
            }
        }
        if (routed <= 22 || stats_line == n || exit_line == n) {
            fputs(line, stdout);
        }
    }
    if (f) {
        fclose(f);
    }
    check(no_fd >= 1, "D2 libvfio-user's \"no fd for interrupt 0\" (vfu_irq_trigger, LOG_ERR) is in the qdev-host log "
          "(%d lines)", no_fd);
    check(routed == 21 && dropped >= 100,
          "D3 rate limit: %d routed libvfio-user lines (expected 21) for %" PRIu64 " failed triggers (expected >= 100)",
          routed, dropped);
    check(exit_line > 0 && stats_line > exit_line && dropped > 0 && irqs == 0,
          "D4 stats at the exit-on-disconnect exit: line %d after the exit line %d, irqs %" PRIu64 " dropped %" PRIu64,
          stats_line, exit_line, irqs, dropped);
    unlink(log);
    unlink(dev);
    rmdir(dir);
    printf("vfu-log-diag-test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
