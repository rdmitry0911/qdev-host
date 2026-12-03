/* Native assertions for production PVE move persistence errors with scoped config/device doubles.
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
static void test(const char *scenario, const char *observation)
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
        execlp("python3", "python3", "tests/pve/persist_outcome_driver.py", scenario, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    char out[8192] = {0}; size_t used = 0;
    while (used < sizeof(out) - 1) {
        ssize_t n = read(p[0], out + used, sizeof(out) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); exit(2); }
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strncmp(out, "ERROR ", 6) &&
              strstr(out, "done live") && strstr(out, "saved ownership is unconfirmed") && strstr(out, "inspect both") &&
              strstr(out, "\nLIVE A=False B=True\n") && !strstr(out, "still names") && !strstr(out, "both configs name") &&
              !strstr(out, "run display-attach") && !strstr(out, "qdevctl display-detach") && strstr(out, observation);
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
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
