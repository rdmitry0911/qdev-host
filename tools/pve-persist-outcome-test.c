/* Native assertions for production PVE persistence errors with scoped config/device doubles.
 * No VM, DRM or GPU. SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures;
static bool run_driver(const char *driver, const char *scenario, char *out, size_t cap)
{
    int p[2];
    if (pipe(p)) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        close(p[0]);
        if (dup2(p[1], STDOUT_FILENO) < 0) _exit(80);
        close(p[1]);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        execlp("python3", "python3", driver, scenario, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    size_t used = 0;
    while (used < cap - 1) {
        ssize_t n = read(p[0], out + used, cap - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); exit(2); }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}
static void test(const char *scenario, const char *observation)
{
    char out[8192] = {0};
    bool ok = run_driver("tests/pve/persist_outcome_driver.py", scenario, out, sizeof(out)) &&
              !strncmp(out, "ERROR ", 6) &&
              strstr(out, "done live") && strstr(out, "saved ownership is unconfirmed") && strstr(out, "inspect both") &&
              strstr(out, "\nLIVE A=False B=True\n") && !strstr(out, "still names") && !strstr(out, "both configs name") &&
              !strstr(out, "run display-attach") && !strstr(out, "qdevctl display-detach") && strstr(out, observation);
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
static void test_single(const char *scenario, bool attach, bool persist, const char *cause, bool degraded)
{
    char out[8192] = {0};
    bool ok = run_driver("tests/pve/single_persist_driver.py", scenario, out, sizeof(out)) &&
              strstr(out, attach ? "\nLIVE attached=True\n" : "\nLIVE attached=False\n") &&
              strstr(out, persist ? "\nWRITES 1\n" : "\nWRITES 0\n");
    if (persist) {
        ok = ok && !strncmp(out, "ERROR QdevError ", strlen("ERROR QdevError ")) &&
             strstr(out, attach ? "attach returned success" : "detach returned success") &&
             strstr(out, "saved ownership is unconfirmed") && strstr(out, "inspect saved configuration") &&
             strstr(out, "display-status") && strstr(out, cause) &&
             strstr(out, degraded ? "detached-degraded" : attach ? "ok attached" : "ok detached");
        if (degraded) ok = ok && strstr(out, "dpms=EIO");
    } else {
        ok = ok && !strncmp(out, "RETURN ", 7);
    }
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
int main(void)
{
    test("unsaved_destination", "SAVED A=None B=None");
    test("source_clear", "SAVED A=/dev/dri/card7:DP-1 B=/dev/dri/card7:DP-1");
    test("removed_destination", "no device pvg0 any more");
    test("same_removed", "no device dst any more");
    test("destination_json", "invalid destination config");
    test("source_json", "invalid source config");
    test("same_json", "invalid same-VM config");
    test_single("attach_os", true, true, "disk refused", false);
    test_single("detach_os", false, true, "disk refused", false);
    test_single("attach_missing", true, true, "device disappeared", false);
    test_single("detach_missing", false, true, "device disappeared", false);
    test_single("attach_json", true, true, "invalid config", false);
    test_single("detach_json", false, true, "invalid config", false);
    test_single("detach_degraded", false, true, "disk refused", true);
    test_single("attach_no_persist", true, false, NULL, false);
    test_single("detach_no_persist", false, false, NULL, false);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
