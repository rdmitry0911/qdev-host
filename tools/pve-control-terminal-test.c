/* Native assertions over production KMS mutation reply handling, using scoped reply doubles.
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
static void test(const char *scenario, const char *expected)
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
        execlp("python3", "python3", "tests/pve/control_terminal_driver.py", scenario, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    char out[4096] = {0}; size_t used = 0;
    while (used < sizeof(out) - 1) {
        ssize_t n = read(p[0], out + used, sizeof(out) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); exit(2); }
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strncmp(out, expected, strlen(expected));
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
int main(void)
{
    const char *good[] = {"attach_copy", "attach_zero_copy", "attach_blank", "follow_queued", "follow_unchanged",
        "follow_unsupported", "follow_no_mode", "follow_range", "follow_refused", "detach", "detach_flip",
        "detach_degraded", "detach_degraded_flips", "detach_degraded_numeric", "detach_degraded_mixed",
        "detach_degraded_int_max"};
    const char *bad[] = {"attach_prefix", "attach_partial_mode", "attach_invalid_path", "attach_partial_blank",
        "attach_wrong_connector", "attach_unexpected_suffix", "follow_missing", "follow_partial", "follow_unrequested",
        "detach_token", "detach_partial_identity", "detach_junk", "detach_degraded_missing", "detach_degraded_partial",
        "detach_degraded_negative", "detach_degraded_leading_zero", "detach_degraded_overflow", "detach_degraded_long"};
    for (size_t i = 0; i < sizeof(good) / sizeof(*good); i++) test(good[i], "OK ");
    test("refusal", "ERROR ");
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) test(bad[i], "UNKNOWN ");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
