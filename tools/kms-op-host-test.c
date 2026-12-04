/* Production qdev-host Unix control dispatch and KMS operation settlement.
 * Uses no plugin, DRM device, GPU or guest. SPDX-License-Identifier: GPL-2.0-or-later */
#define main qdev_host_main_for_kms_op_test
#include "../qdev-host.c"
#undef main
#include <sys/wait.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL "); } \
                           printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

static int open_control(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    struct timeval limit = { .tv_sec = 3 };
    if (fd < 0) return -1;
    if (strlen(path) >= sizeof(addr.sun_path)) { close(fd); return -1; }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit)) ||
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit)) ||
        connect(fd, (struct sockaddr *)&addr, sizeof(addr))) { close(fd); return -1; }
    return fd;
}

static bool exchange(int fd, const char *request, char *reply, size_t cap)
{
    char line[1024];
    int n = snprintf(line, sizeof(line), "%s\n", request);
    if (n <= 0 || (size_t)n >= sizeof(line)) return false;
    size_t sent = 0;
    while (sent < (size_t)n) {
        ssize_t r = send(fd, line + sent, (size_t)n - sent, MSG_NOSIGNAL);
        if (r <= 0) return false;
        sent += (size_t)r;
    }
    size_t used = 0;
    while (used + 1 < cap) {
        char ch;
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r <= 0) return false;
        if (ch == '\n') { reply[used] = 0; return true; }
        reply[used++] = ch;
    }
    return false;
}

static bool reserve(int fd, unsigned long long *ticket)
{
    char reply[1024], tail;
    return exchange(fd, "kms op reserve", reply, sizeof(reply)) &&
           sscanf(reply, "ok op %llu%c", ticket, &tail) == 1 && *ticket;
}

static void client_cases(const char *path)
{
    const char *missing = "/dev/dri/card9999999999:DP-1";
    char line[1024] = "", reply[1024] = "", terminal[1024] = "", expected[1100] = "";
    unsigned long long first = 0, second = 0, third = 0, fourth = 0;
    int a = open_control(path), b = open_control(path);
    CHECK(a >= 0 && b >= 0, "two real host control connections open");
    if (a < 0 || b < 0) _exit(2);

    CHECK(exchange(a, "kms status", reply, sizeof(reply)) && !strncmp(reply, "ok detached gen=0 ", 18),
          "real control dispatch returns the detached generation (%s)", reply);
    bool have_first = reserve(a, &first);
    CHECK(have_first, "same connection reserves an operation");
    if (have_first) {
        snprintf(line, sizeof(line), "kms attach %s no-follow gen=0 op=%llu", missing, first);
        bool refused = exchange(a, line, terminal, sizeof(terminal)) && !strncmp(terminal, "err ", 4);
        snprintf(line, sizeof(line), "kms op cancel %llu", first);
        snprintf(expected, sizeof(expected), "ok op result %s", terminal);
        CHECK(refused && exchange(b, line, reply, sizeof(reply)) && !strcmp(reply, expected),
              "a second connection receives the exact completed refusal (%s)", reply);
    } else CHECK(false, "a second connection receives the exact completed refusal (no reservation)");

    bool have_second = reserve(a, &second);
    if (have_second) {
        snprintf(line, sizeof(line), "kms op cancel %llu", second);
        bool cancelled = exchange(b, line, reply, sizeof(reply)) && !strcmp(reply, "ok op cancelled");
        snprintf(line, sizeof(line), "kms attach %s no-follow gen=0 op=%llu", missing, second);
        bool stale = exchange(a, line, reply, sizeof(reply)) && !strcmp(reply, "err op stale");
        bool detached = exchange(b, "kms status", reply, sizeof(reply)) && !strncmp(reply, "ok detached gen=0 ", 18);
        CHECK(cancelled && stale && detached, "cancelled delayed command is refused with state unchanged (%s)", reply);
    } else CHECK(false, "cancelled delayed command is refused with state unchanged (no reservation)");

    bool have_third = reserve(a, &third), have_fourth = reserve(b, &fourth);
    if (have_third && have_fourth) {
        snprintf(line, sizeof(line), "kms op cancel %llu", third);
        bool unknown = exchange(a, line, reply, sizeof(reply)) && !strcmp(reply, "err op unknown");
        snprintf(line, sizeof(line), "kms op cancel %llu", fourth);
        bool cancelled = exchange(b, line, reply, sizeof(reply)) && !strcmp(reply, "ok op cancelled");
        CHECK(third != fourth && unknown && cancelled, "a replacement reservation invalidates the earlier ticket");
    } else CHECK(false, "a replacement reservation invalidates the earlier ticket (no reservation)");
    close(a);
    close(b);
    printf("%d checks, %d failures\n", checks, failures);
    fflush(NULL);
    _exit(failures ? 1 : 0);
}

int main(void)
{
    char dir[] = "/tmp/w7h-host-op-XXXXXX", path[108];
    struct stat st;
    errno = 0;
    if (stat("/dev/dri/card9999999999", &st) == 0 || errno != ENOENT) {
        fprintf(stderr, "test card must be absent before the no-DRM test\n");
        return 2;
    }
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(path, sizeof(path), "%s/control.sock", dir);
    opt.control = path;
    const kmsb_feed feed = {0};
    kmsb = kmsb_new(&feed);
    if (!kmsb) return 2;
    setup_control();
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); return 2; }
    if (!pid) client_cases(path);
    int status = 0;
    pid_t waited = 0;
    double deadline = now_s() + 10.0;
    while ((waited = waitpid(pid, &status, WNOHANG)) == 0) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        if (now_s() >= deadline) { kill(pid, SIGKILL); waited = waitpid(pid, &status, 0); break; }
        usleep(1000);
    }
    while (ctls && ctls->len) ctl_free(g_ptr_array_index(ctls, 0));
    if (ctls) g_ptr_array_free(ctls, TRUE);
    kmsb_free(kmsb);
    unlink(path);
    rmdir(dir);
    return waited == pid && WIFEXITED(status) ? WEXITSTATUS(status) : 2;
}
