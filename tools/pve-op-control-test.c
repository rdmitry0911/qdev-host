/* Native assertions for the production PVE client with a scoped Unix control-process double.
 * No qdev-host, VM, DRM or GPU. SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures;
static bool run(const char *scenario, char *out, size_t cap)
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
        execlp("python3", "python3", "tests/pve/op_control_driver.py", scenario, (char *)NULL);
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
static void test(const char *scenario, const char *result, const char *calls)
{
    char out[8192] = {0};
    bool ok = run(scenario, out, sizeof(out)) && strstr(out, result) && strstr(out, calls) && !strstr(out, "SERVER_ERROR");
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
int main(void)
{
    test("done", "RESULT ok ok attached card7:DP-1", "kms op cancel 1");
    test("degraded", "RESULT ok ok detached-degraded", "kms op cancel 1");
    test("cancel", "RESULT refused", "kms op cancel 1");
    test("overwritten", "RESULT unknown", "kms op cancel 1");
    test("malformed", "RESULT unknown", "kms op cancel 1");
    test("reply_malformed", "RESULT ok ok attached card7:DP-1", "kms op cancel 1");
    test("replaced", "RESULT unknown", "CALLS kms op reserve,kms attach");
    test("dead_after_reply", "RESULT unknown", "CALLS kms op reserve,kms attach");
    test("different_peer", "RESULT unknown", "REPLACEMENT_BYTES 0");
    test("preflight_swap", "RESULT refused", "REPLACEMENT_BYTES 0");
    test("legacy_swap", "RESULT refused", "REPLACEMENT_BYTES 0");
    test("legacy_dead_after_reply", "RESULT unknown", "CALLS kms status,kms op reserve,kms attach");
    test("bad_ticket", "RESULT refused", "CALLS kms op reserve");
    test("legacy_ok", "RESULT ok ok attached card7:DP-1", "CALLS kms op reserve,kms attach");
    test("legacy_lost", "RESULT unknown", "CALLS kms op reserve,kms attach");
    test("no_pidfd_ok", "RESULT ok ok attached card7:DP-1", "CALLS kms attach");
    test("no_pidfd_lost", "RESULT unknown", "CALLS kms attach");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
