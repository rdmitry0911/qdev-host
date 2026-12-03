/* Native assertions over the production PVE KMS status parser. No VM, DRM or GPU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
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
        execlp("python3", "python3", "tests/pve/status_schema_driver.py", scenario, (char *)NULL);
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
    test("valid_attached", "OK attached=True gen=7");
    test("valid_detached", "OK attached=False gen=7");
    test("valid_true", "OK attached=True gen=7");
    test("valid_u64_max", "OK attached=False gen=18446744073709551615");
    const char *bad[] = {"dup_gen", "dup_equal_gen", "dup_follow", "dup_unknown", "reserved_attached",
        "reserved_spec", "invalid_follow", "invalid_copy", "invalid_console", "invalid_legacy", "missing_legacy",
        "missing_gen", "unicode_gen", "overflow_gen"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++) test(bad[i], "ERROR ");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
