/* Real PVE client + real kmsb_control/kmsb binding and sink; DRM/sysfs are
 * the existing kms-attach-test boundary doubles. No qdev-host, VM or GPU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define main existing_kms_fixture_main
#include "kms-attach-test.c"
#undef main
#include <sys/socket.h>
#include <sys/un.h>

static int socket_line(int fd, char *out, size_t cap)
{
    size_t i = 0;
    while (i + 1 < cap) {
        char ch;
        ssize_t n = recv(fd, &ch, 1, 0);
        if (n <= 0) return -1;
        if (ch == '\n') { out[i] = 0; return 0; }
        out[i++] = ch;
    }
    return -1;
}
static int socket_reply(int fd, const char *line)
{
    char buf[1200];
    int n = snprintf(buf, sizeof(buf), "%s\n", line);
    return n > 0 && (size_t)n < sizeof(buf) && send(fd, buf, (size_t)n, MSG_NOSIGNAL) == n ? 0 : -1;
}
static int accept_timed(int listener)
{
    int fd = accept(listener, NULL, NULL);
    if (fd >= 0) {
        struct timeval timeout = { .tv_sec = 4 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    }
    return fd;
}
static void integration_case(const char *scenario)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char path[108], request[1024] = "", pending[1024] = "", terminal[1024] = "", reply[1024] = "", output[4096] = "";
    if (!strcmp(scenario, "degraded")) {
        attach(b, "", reply, sizeof(reply));
        D.fail_dpms_set = 1;
    }
    snprintf(path, sizeof(path), "/tmp/w7h-real-%ld.sock", (long)getpid());
    unlink(path);
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    struct timeval timeout = { .tv_sec = 5 };
    if (listener < 0 || setsockopt(listener, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
        bind(listener, (struct sockaddr *)&addr, sizeof(addr)) || listen(listener, 4)) {
        perror("integration listener"); exit(2);
    }
    int p[2];
    if (pipe(p)) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        close(listener); close(p[0]);
        if (dup2(p[1], STDOUT_FILENO) < 0) _exit(80);
        close(p[1]);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        execlp("python3", "python3", "tests/pve/op_integration_driver.py", path, scenario, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    bool protocol = true, legacy = false;
    int fd = accept_timed(listener);
    if (fd < 0 || socket_line(fd, request, sizeof(request))) protocol = false;
    if (protocol && !strcmp(request, "kms op reserve")) {
        kmsb_control(b, request + 4, reply, sizeof(reply));
        if (socket_reply(fd, reply) || socket_line(fd, pending, sizeof(pending)) || strncmp(pending, "kms ", 4)) protocol = false;
    } else if (protocol && (!strncmp(request, "kms attach ", 11) || !strncmp(request, "kms detach ", 11))) {
        legacy = true;
        snprintf(pending, sizeof(pending), "%s", request);
    } else {
        protocol = false;
    }
    if (protocol && strcmp(scenario, "cancel") && strcmp(scenario, "competitor"))
        kmsb_control(b, pending + 4, terminal, sizeof(terminal));
    if (protocol && !strcmp(scenario, "competitor"))
        kmsb_control(b, "attach /dev/dri/card7:DP-1 no-follow gen=0", terminal, sizeof(terminal));
    if (protocol && !strcmp(scenario, "malformed")) protocol = socket_reply(fd, "ok") == 0;
    if (fd >= 0) close(fd);                 /* simulate a lost/malformed mutation reply */
    if (protocol && !legacy && !strcmp(scenario, "overwritten")) kmsb_control(b, "op reserve", reply, sizeof(reply));
    fd = protocol && !legacy ? accept_timed(listener) : -1;
    if (protocol && !legacy && (fd < 0 || socket_line(fd, request, sizeof(request)) ||
                                strncmp(request, "kms op cancel ", 14))) protocol = false;
    if (protocol && !legacy) {
        kmsb_control(b, request + 4, reply, sizeof(reply));
        if (socket_reply(fd, reply)) protocol = false;
        if (!strcmp(scenario, "cancel") || !strcmp(scenario, "competitor")) {
            kmsb_control(b, pending + 4, reply, sizeof(reply));
            if (strncmp(reply, "err op stale", 12)) protocol = false;
        }
    }
    if (fd >= 0) close(fd);
    close(listener); unlink(path);
    size_t used = 0;
    while (used + 1 < sizeof(output)) {
        ssize_t n = read(p[0], output + used, sizeof(output) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int status;
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status)) protocol = false;
    bool attached = kmsb_kms(b) != NULL;
    char expected[1100];
    snprintf(expected, sizeof(expected), "SUCCESS %s\n", terminal);
    bool ok;
    if (!strcmp(scenario, "cancel")) ok = !strncmp(output, "REFUSED ", 8) && !attached && D.opens == 0;
    else if (!strcmp(scenario, "competitor")) ok = !strncmp(output, "REFUSED ", 8) && attached && D.opens == 1;
    else if (!strcmp(scenario, "overwritten")) ok = !strncmp(output, "UNKNOWN ", 8) && attached;
    else if (!strcmp(scenario, "degraded")) ok = !strcmp(output, expected) && strstr(terminal, "detached-degraded") &&
                                                  strstr(terminal, "dpms=EIO") && !attached && nothing_held();
    else ok = !strcmp(output, expected) && !strncmp(terminal, "ok attached ", 12) && attached;
    CHECK(protocol && ok, "W7H integrated %s: %s", scenario, output[0] ? output : "(no client output)");
    kmsb_free(b);
}
int main(void)
{
    D.memfd = memfd_create("w7h-integration", MFD_CLOEXEC);
    if (D.memfd < 0 || ftruncate(D.memfd, (off_t)SLOT * NSLOT) < 0) return 2;
    D.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, D.memfd, 0);
    snprintf(sysroot, sizeof(sysroot), "/tmp/w7h-integrated-sysroot-%ld", (long)getpid());
    integration_case("done");
    integration_case("malformed");
    integration_case("cancel");
    integration_case("competitor");
    integration_case("overwritten");
    integration_case("degraded");
    rm_rf(sysroot);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
