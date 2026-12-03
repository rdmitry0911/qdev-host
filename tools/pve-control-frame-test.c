/* Native Unix-socket peer for the production PVE control client. No VM, DRM or GPU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int checks, failures;
static void die(const char *what) { perror(what); exit(2); }
static void test(const char *name, const char *action, const char *reply, bool split,
                 const char *expected)
{
    char dir[] = "/tmp/w7h-frame-XXXXXX";
    if (!mkdtemp(dir)) die("mkdtemp");
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/s", dir) >= (int)sizeof(addr.sun_path)) exit(2);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0), p[2];
    if (srv < 0 || pipe(p)) die("socket/pipe");
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) || listen(srv, 1)) die("bind/listen");
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) die("fork");
    if (!pid) {
        close(srv); close(p[0]);
        if (dup2(p[1], STDOUT_FILENO) < 0) _exit(80);
        close(p[1]);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        execlp("python3", "python3", "tests/pve/control_frame_driver.py", addr.sun_path, action, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    int peer = accept(srv, NULL, NULL);
    if (peer < 0) die("accept");
    char cmd[256] = {0}; size_t used = 0;
    while (used < sizeof(cmd) - 1 && !strchr(cmd, '\n')) {
        ssize_t n = read(peer, cmd + used, sizeof(cmd) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    size_t len = strlen(reply), first = split ? len / 2 : len;
    if (first && write(peer, reply, first) != (ssize_t)first) die("write first");
    if (split) {
        struct timespec delay = {.tv_nsec = 10000000};
        nanosleep(&delay, NULL);
        if (write(peer, reply + first, len - first) != (ssize_t)(len - first)) die("write last");
    }
    close(peer); close(srv); unlink(addr.sun_path); rmdir(dir);
    char out[2048] = {0}; used = 0;
    while (used < sizeof(out) - 1) {
        ssize_t n = read(p[0], out + used, sizeof(out) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid) die("waitpid");
    const char *wanted = !strcmp(action, "status") ? "kms status\n" :
                         "kms attach /dev/dri/card7:DP-1 no-follow\n";
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !strcmp(cmd, wanted) &&
              !strncmp(out, expected, strlen(expected));
    checks++;
    if (!ok) failures++;
    printf("%s %s: %s", ok ? "PASS" : "FAIL", name, out[0] ? out : "(no output)\n");
}
int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test("complete success split over writes", "attach", "ok attached card7:DP-1 64x48@60 exact copy\n", true, "OK ");
    test("unterminated success", "attach", "ok attached card7:DP-1 64x48@60 exact copy", false, "UNKNOWN ");
    test("unterminated refusal", "attach", "err denied", false, "UNKNOWN ");
    test("empty EOF", "attach", "", false, "UNKNOWN ");
    test("complete refusal", "attach", "err denied\n", false, "ERROR attach ");
    test("unterminated status", "status", "ok detached gen=7 attaches=2 detaches=3", false, "ERROR ");
    test("complete status", "status", "ok detached gen=7 attaches=2 detaches=3\n", false, "OK detached=True gen=7");
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
