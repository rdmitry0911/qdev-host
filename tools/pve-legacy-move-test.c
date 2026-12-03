/* Native assertions for the production PVE move routine with scoped control doubles.
 * No VM, DRM device or GPU is touched. SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL "); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)
static void run_case(const char *scenario, bool strict)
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
        execlp("python3", "python3", "tests/pve/legacy_move_driver.py", scenario, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    char out[8192] = {0}; size_t used = 0;
    for (;;) {
        ssize_t n = read(p[0], out + used, sizeof(out) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
        if (used == sizeof(out) - 1) break;
    }
    close(p[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); exit(2); }
    bool result = WIFEXITED(status) && WEXITSTATUS(status) == 0 && strstr(out, "ERROR ") &&
                  strstr(out, "\nSOURCE attached\n");
    if (strict)
        result = result && strstr(out, "\nCALLS detach:A,attach:B,attach:A\n") && strstr(out, "rolled back");
    else
        result = result && strstr(out, "\nCALLS \n") && strstr(out, "legacy");
    CHECK(result, "%s source: %s", scenario, result ? "expected outcome and ownership" : out);
}

int main(void)
{
    run_case("legacy", false);
    run_case("missing", false);
    run_case("invalid", false);
    run_case("strict", true);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
