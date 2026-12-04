/* Native assertions for current PVE config-writer interleavings.  Device/system calls are scoped doubles;
 * the production writer entry points and config read/replace/unlink use a temporary directory.  No VM, DRM or GPU.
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
static void test(const char *scenario, const char *expected)
{
    char out[8192] = {0};
    bool ok = run_driver("tests/pve/config_lock_driver.py", scenario, out, sizeof(out)) && strstr(out, expected);
    if (strcmp(scenario, "guards")) {
        ok = ok && strstr(out, "RESULT attach=ok writer=ok\n");
        ok = ok && strstr(out, "ORDER writer_completed_during_read=False\n") &&
             strstr(out, "LOCK writer=blocked\n");
        if (strcmp(scenario, "remove")) ok = ok && strstr(out, "OBS kms=/dev/dri/card7:DP-1\n");
    }
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
static void test_move(const char *scenario, const char *expected)
{
    char out[8192] = {0};
    bool ok = run_driver("tests/pve/config_move_lock_driver.py", scenario, out, sizeof(out)) &&
              strstr(out, "RESULT move=ok writer=ok\n") && strstr(out, expected) &&
              strstr(out, "ORDER writer_completed_during_read=False\n") && strstr(out, "LOCK writer=blocked\n") &&
              strstr(out, "OBS dest_kms=/dev/dri/card7:DP-1\n");
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", scenario, out[0] ? out : "(no output)\n");
}
int main(void)
{
    test("update", "OBS device=present\nOBS args=new\nOBS kms=/dev/dri/card7:DP-1\n");
    test("remove", "OBS device=absent\nOBS args=None\nOBS kms=None\n");
    test("add", "OBS extra=present\n");
    test("policy", "OBS policy=reset\n");
    test("tb", "OBS tb_ports=4\n");
    test("process", "OBS device=present\nOBS args=new\nOBS kms=/dev/dri/card7:DP-1\n");
    test("guards", "OBS nested_exception=True\nOBS pair_finished=2\nOBS pair_alive=0\n"
                   "OBS second_refused=True\nOBS first_released=True\n");
    test_move("destination_update", "OBS dest_args=new\n");
    test_move("source_remove", "OBS source=absent\n");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
