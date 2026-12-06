/* vfu-log-diag-test: L93 diagnostic receipts of the real qdev-host binary + test-v2 plugin (apple-virgl
 * analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c): a failed interrupt trigger was invisible).
 *   D1 exit-on-disconnect: the client goes, test-v2 returns QDP_RESET_EXIT, qdev-host exits 0.
 *   D2 libvfio-user's own errors reach the qdev-host log: test-v2's IRQ thread raises vector 0 at irq_hz while the
 *      client has set no trigger eventfd, so every vfu_irq_trigger() logs "no fd for interrupt 0" (LOG_ERR) and fails.
 *   D3 they are rate-limited: hundreds of failures within 60 s give exactly 21 routed lines (the first 20, then one
 *      when the 60 s window opens; the rest are counted for the next window).
 *   D4 the stats (irqs / irqs dropped) are printed at that exit, after the exit line, and count the failures.
 * L93 R2 (audit HOLD 20261206T151626Z finding 2: a durable, queryable receipt), with test-v2-reload (ABI 4) whose
 * backend_report is a boundary double under T2_INTX_REPORT=1 (intx_* tokens among others, a 1000-byte token and a
 * quoted intx_ word; not the uniq-vgpu report):
 *   D5 the control "stats" reply carries exactly the report's intx_* tokens (none of the others, not the quoted word);
 *   D6 the control "backend" reply carries the whole report (longer than 512 bytes) up to its last token;
 *   D7 the stats printed at the exit-on-disconnect exit carry the same intx_* tokens.
 * No VM, KVM or GPU.  QMAC_TEST_HOST / QMAC_TEST_PLUGIN / QMAC_TEST_PLUGIN4 select another build.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/un.h>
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

static pid_t spawn_host(const char *host, const char *plugin, const char *args, const char *dev, const char *ctl,
                        const char *log)
{
    pid_t pid = fork();

    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);

        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        execl(host, host, "--plugin", plugin, "--plugin-args", args, "--socket", dev, "--control", ctl, (char *)NULL);
        _exit(127);
    }
    return pid;
}

/* one control command; the reply line without its newline, or "" */
static void ctl_cmd(const char *path, const char *cmd, char *reply, size_t max)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    size_t n = 0;
    int64_t end = millis() + 3000;

    reply[0] = 0;
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || write(fd, cmd, strlen(cmd)) < 0 ||
        write(fd, "\n", 1) < 0) {
        if (fd >= 0) {
            close(fd);
        }
        return;
    }
    while (n + 1 < max && millis() < end) {
        struct pollfd p = { fd, POLLIN, 0 };
        ssize_t r;

        if (poll(&p, 1, 100) <= 0) {
            continue;
        }
        r = read(fd, reply + n, max - 1 - n);
        if (r <= 0) {
            break;
        }
        n += (size_t)r;
        reply[n] = 0;
        if (strchr(reply, '\n')) {
            break;
        }
    }
    reply[n] = 0;
    if (strchr(reply, '\n')) {
        *strchr(reply, '\n') = 0;
    }
    close(fd);
}

static const char intx_tokens[] = "intx_fail_total=3 intx_fail_episode=2 intx_fail_open=1 "
                                  "intx_fail_last_path=release intx_asserted=1";

/* D5-D7 */
static void report_phase(const char *host_abs, const char *dir)
{
    const char *p4 = getenv("QMAC_TEST_PLUGIN4") ? getenv("QMAC_TEST_PLUGIN4") : "plugins/test-v2/test-v2-reload.so";
    char plugin_abs[PATH_MAX], dev[108], ctl[108], log[108], stats[8192], backend[8192], line[2048], want[256];
    int status = 0, n = 0, exit_line = 0, intx_line = 0;
    bool exited = false;
    int64_t end;
    pid_t pid;
    FILE *f;

    if (!realpath(p4, plugin_abs)) {
        check(false, "D5 test input %s", p4);
        return;
    }
    snprintf(dev, sizeof(dev), "%s/dev4.sock", dir);
    snprintf(ctl, sizeof(ctl), "%s/ctl4.sock", dir);
    snprintf(log, sizeof(log), "%s/host4.log", dir);
    setenv("T2_INTX_REPORT", "1", 1);
    pid = spawn_host(host_abs, plugin_abs, "exit_on_disconnect=1", dev, ctl, log);
    unsetenv("T2_INTX_REPORT");
    end = millis() + 5000;
    while ((access(dev, F_OK) != 0 || access(ctl, F_OK) != 0) && millis() < end) {
        usleep(10000);
    }
    vfu_mini_connect(dev);
    ctl_cmd(ctl, "stats", stats, sizeof(stats));
    ctl_cmd(ctl, "backend", backend, sizeof(backend));
    snprintf(want, sizeof(want), " %s", intx_tokens);
    check(!strncmp(stats, "ok seq=", 7) && strstr(stats, want) && strlen(stats) >= strlen(want) &&
              !strcmp(stats + strlen(stats) - strlen(intx_tokens), intx_tokens) && !strstr(stats, "reloads=") &&
              !strstr(stats, "filler=") && !strstr(stats, "intx_inside_quote") && !strstr(stats, "tail_token"),
          "D5 control stats carries exactly the report's intx_* tokens: \"...%s\"",
          strlen(stats) > 120 ? stats + strlen(stats) - 120 : stats);
    check(!strncmp(backend, "ok reloads=", 11) && strlen(backend) > 1000 &&
              !strcmp(backend + strlen(backend) - strlen(" tail_token=7"), " tail_token=7"),
          "D6 control backend carries the whole report (%zu bytes) to its last token", strlen(backend));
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
    f = fopen(log, "r");
    while (f && fgets(line, sizeof(line), f)) {
        n++;
        if (!exit_line && strstr(line, "the plugin cannot serve another client (QDP_RESET_EXIT): exiting")) {
            exit_line = n;
        }
        if (strstr(line, "qdev-host: stats: plugin ") && strstr(line, intx_tokens) && !strstr(line, "reloads=")) {
            intx_line = n;
            fputs(line, stdout);
        }
    }
    if (f) {
        fclose(f);
    }
    check(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0 && exit_line > 0 && intx_line > exit_line,
          "D7 the stats at the exit-on-disconnect exit carry the intx_* tokens (line %d after the exit line %d)",
          intx_line, exit_line);
    unlink(log);
    unlink(dev);
    unlink(ctl);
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
    report_phase(host_abs, dir);
    rmdir(dir);
    printf("vfu-log-diag-test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
