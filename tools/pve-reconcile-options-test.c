/* Native assertions for production lost-reply option reconciliation using scoped control doubles.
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
static void test(const char *scenario, bool valid, const char *observation)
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
        execlp("python3", "python3", "tests/pve/reconcile_options_driver.py", scenario, (char *)NULL);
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
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && strstr(out, "\nCALLS detach:A,attach:B");
    if (valid)
        ok = ok && !strncmp(out, "OK\n", 3) && strstr(out, "\nWRITES B,A\n");
    else
        ok = ok && !strncmp(out, "ERROR ", 6) && strstr(out, "UNKNOWN") && strstr(out, observation) &&
             !strstr(out, "rolled back") && strstr(out, "\nWRITES \n");
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
int main(void)
{
    test("dest_match", false, "ACTOR requested");
    test("dest_competitor_same", false, "ACTOR competitor");
    test("dest_copy", false, "copy=1");
    test("dest_follow", false, "follow=1");
    test("dest_take_console", false, "take_console=1");
    test("dest_legacy", false, "legacy=1");
    test("rollback_copy", false, "copy=1");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
