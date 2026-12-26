/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_uvg_scaler_host: design §4.3 (a) at the process boundary.  The REAL qdev-host binary loads the uvg-scaler
 * plugin (fork + exec, as tools/vfu-log-diag-test.c spawns it):
 *   (1) no executor configured, and (2) an executor configured that does not listen:
 *       qdev-host exits 1 within the bound, logs "plugin setup failed", never logs "vfio-user socket" (the device is
 *       never realized), and a vfio-user client cannot connect to its socket path (the launcher adds no device);
 *   (3) an executor listening and READY (a USC1 socket double that speaks the handshake, usc_exec.h: it answers the
 *       hello READY; no GPU, no transform): qdev-host logs "vfio-user socket", a vfio-user client reads 106b:1a0b;
 *       SIGTERM to the exact PID launched;
 *   (4) an executor reachable but not READY (the double answers the hello 0xe00002d8, as the uniq-vgpu listener does
 *       for a retired Session or a libmlapi without the transform entry): refused as (1)/(2), "not ready" logged;
 *   (5) T-SAFE-H5 (audit decision 20261219T135556Z finding 3, design §4.3 (3a)): the double holds the hello; nothing
 *       is at the vfio-user socket path while the setup waits, nor after a NOT_READY refusal (to and after the exit,
 *       within connect-ms + T_ans), and READY then publishes it: a vfio-user client enumerates 106b:1a0b.
 *
 * Usage: test_uvg_scaler_host QDEV_HOST PLUGIN.so SCRATCH_DIR
 */
#define _GNU_SOURCE
#include "../uniq-vgpu/vfu_mini_client.h"
#include "usc_exec.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>

static int failures, checks;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static pid_t spawn(const char *host, const char *plugin, const char *args, const char *dev, const char *log)
{
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);
        if (fd >= 0) { dup2(fd, STDOUT_FILENO); dup2(fd, STDERR_FILENO); close(fd); }
        execl(host, host, "--plugin", plugin, "--plugin-args", args, "--socket", dev, (char *)NULL);
        _exit(127);
    }
    return pid;
}

static bool file_has(const char *path, const char *s)
{
    char buf[65536];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
    if (fd >= 0) close(fd);
    if (n <= 0) return false;
    buf[n] = 0;
    return strstr(buf, s) != NULL;
}

static bool can_connect(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    bool ok = fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0;
    if (fd >= 0) close(fd);
    return ok;
}

/* ---- the executor double: the USC1 socket peer, the handshake only (a request is answered 0) ----
 * hold (T-SAFE-H5): every hello received is held unanswered until release (<= 10 s), then answered with the
 * hello_status current at the release (a held hello the client gave up on is answered into its closed connection). */
typedef struct hx {
    char path[108]; int lfd; pthread_t th; uint32_t hello_status; int nhello; int stop;
    int hold, held, release;
} hx;
static void *hx_main(void *a)
{
    hx *d = a;
    while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd p = { d->lfd, POLLIN, 0 };
        if (poll(&p, 1, 50) <= 0) continue;
        int c = accept(d->lfd, NULL, NULL);
        if (c < 0) continue;
        while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
            usc_exec_req r;
            struct pollfd q = { c, POLLIN, 0 };
            if (poll(&q, 1, 50) <= 0) continue;
            ssize_t n = recv(c, &r, sizeof r, 0);
            if (n <= 0) break;
            const int hello = n == (ssize_t)sizeof(usc_exec_hello);
            if (hello && __atomic_load_n(&d->hold, __ATOMIC_ACQUIRE)) {
                __atomic_add_fetch(&d->held, 1, __ATOMIC_SEQ_CST);
                for (int i = 0; i < 2000 && !__atomic_load_n(&d->release, __ATOMIC_ACQUIRE) &&
                                !__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE); i++)
                    usleep(5000);
                __atomic_store_n(&d->hold, 0, __ATOMIC_RELEASE);
            }
            usc_exec_rsp rsp = { USC_EXEC_MAGIC, sizeof rsp, r.seq,
                                 hello ? (int32_t)__atomic_load_n(&d->hello_status, __ATOMIC_ACQUIRE) : 0 };
            if (hello) __atomic_add_fetch(&d->nhello, 1, __ATOMIC_SEQ_CST);
            send(c, &rsp, sizeof rsp, MSG_NOSIGNAL);
            if (hello && d->hello_status != USC_EXEC_READY) break;
        }
        close(c);
    }
    return NULL;
}
static int hx_start(hx *d, const char *path, uint32_t hello_status)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    memset(d, 0, sizeof *d);
    snprintf(d->path, sizeof d->path, "%s", path);
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
    unlink(path);
    d->hello_status = hello_status;
    d->lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (d->lfd < 0 || bind(d->lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(d->lfd, 4) < 0) return -1;
    return pthread_create(&d->th, NULL, hx_main, d);
}
static void hx_stop(hx *d)
{
    __atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
    pthread_join(d->th, NULL);
    close(d->lfd);
    unlink(d->path);
}

static void refused_case(const char *name, const char *host, const char *plugin, const char *args, const char *dir, int bound_ms)
{
    char dev[108], log[256];
    int status = 0;
    bool exited = false;
    snprintf(dev, sizeof dev, "%s/usc-host-%d.sock", dir, (int)getpid());
    snprintf(log, sizeof log, "%s/usc-host-%d.log", dir, (int)getpid());
    unlink(dev);
    int64_t t0 = now_ms();
    pid_t pid = spawn(host, plugin, args, dev, log);
    while (now_ms() - t0 < bound_ms) {
        if (waitpid(pid, &status, WNOHANG) == pid) { exited = true; break; }
        usleep(10000);
    }
    if (!exited) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
    int64_t el = now_ms() - t0;
    check(exited && WIFEXITED(status) && WEXITSTATUS(status) == 1,
          "%s: qdev-host exits 1 (%lld ms)", name, (long long)el);
    check(file_has(log, "plugin setup failed") && file_has(log, "refusing to offer the device") &&
          !file_has(log, "vfio-user socket"),
          "%s: \"plugin setup failed\" + the plugin's refusal logged, never \"vfio-user socket\" (not realized)", name);
    check(!can_connect(dev), "%s: no vfio-user client can connect to %s (no device for the launcher to add)", name, dev);
    if (strstr(name, "NOT_READY"))
        check(file_has(log, "not ready within"), "%s: the refusal names the executor not ready", name);
    unlink(dev);
    unlink(log);
}

/* T-SAFE-H5 (rework of audit decision 20261219T135556Z finding 3; design §4.3 (3a): the scaler process connects to
 * the executor BEFORE it creates its vfio-user socket, and exits non-zero without one if it cannot): the executor
 * double holds every hello unanswered, so the plugin's setup waits in its handshake.  Wanted: during that wait, and
 * after a NOT_READY refusal until (and after) qdev-host exits, nothing is at the vfio-user socket path (no file a
 * launcher could take for the device, nothing connectable) and nothing is left in the directory under that name;
 * after a READY answer the socket is published and a vfio-user client enumerates the device (106b:1a0b). */
static bool endpoint_absent(const char *dev)
{
    struct stat sb;
    return lstat(dev, &sb) != 0 && errno == ENOENT && !can_connect(dev);
}

static int leftovers(const char *dir, const char *base)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    int n = 0;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) n += strncmp(e->d_name, base, strlen(base)) == 0;
    closedir(d);
    return n;
}

/* samples endpoint_absent every 20 ms for ms: the number of samples where the endpoint was present */
static int present_samples(const char *dev, int ms, int *samples)
{
    int present = 0, n = 0;
    for (int64_t end = now_ms() + ms; now_ms() < end; n++) {
        present += !endpoint_absent(dev);
        usleep(20000);
    }
    *samples = n;
    return present;
}

static void held_case(const char *host, const char *plugin, const char *dir, bool ready)
{
    const char *name = ready ? "T-SAFE-H5 hello held, then READY" : "T-SAFE-H5 hello held, then NOT_READY";
    const int connect_ms = ready ? 3000 : 1500;
    char base[64], dev[108], log[256], xpath[108], args[512];
    hx x;

    snprintf(base, sizeof base, "usc-h5%c-%d.sock", ready ? 'r' : 'n', (int)getpid());
    snprintf(dev, sizeof dev, "%s/%s", dir, base);
    snprintf(log, sizeof log, "%s/usc-h5%c-%d.log", dir, ready ? 'r' : 'n', (int)getpid());
    snprintf(xpath, sizeof xpath, "%s/usc-hx5-%d.sock", dir, (int)getpid());
    unlink(dev);
    if (hx_start(&x, xpath, USC_EXEC_READY) != 0) { check(false, "%s: executor double listener", name); return; }
    __atomic_store_n(&x.hold, 1, __ATOMIC_RELEASE);
    snprintf(args, sizeof args, "executor-sock=%s,connect-ms=%d,irq=intx", xpath, connect_ms);
    const int64_t t0 = now_ms();
    pid_t pid = spawn(host, plugin, args, dev, log);
    for (int i = 0; i < 500 && !__atomic_load_n(&x.held, __ATOMIC_SEQ_CST); i++) usleep(10000);
    const bool held = __atomic_load_n(&x.held, __ATOMIC_SEQ_CST) > 0;
    int samples = 0;
    int present = held ? present_samples(dev, 600, &samples) : -1;
    check(held && present == 0 && samples >= 10 && !file_has(log, "vfio-user socket"),
          "%s: while the setup waits for the held hello, nothing at the vfio-user socket path (present in %d of %d "
          "samples over 600 ms; want 0)", name, present, samples);
    __atomic_store_n(&x.hello_status, ready ? USC_EXEC_READY : USC_IORET_NOT_READY, __ATOMIC_RELEASE);
    __atomic_store_n(&x.release, 1, __ATOMIC_RELEASE);
    int status = 0;
    bool exited = false;
    if (!ready) {
        /* after the refusal: the plugin retries within connect-ms, then qdev-host exits 1 */
        int present_after = 0, n_after = 0;
        while (now_ms() - t0 < connect_ms + 3000) {
            if (waitpid(pid, &status, WNOHANG) == pid) { exited = true; break; }
            present_after += !endpoint_absent(dev);
            n_after++;
            usleep(20000);
        }
        if (!exited) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
        const int64_t el = now_ms() - t0;
        check(exited && WIFEXITED(status) && WEXITSTATUS(status) == 1 && present_after == 0 && n_after >= 5 &&
              file_has(log, "not ready within") && !file_has(log, "vfio-user socket"),
              "%s: refused, qdev-host exits 1 after %lld ms; nothing at the path from the refusal to the exit (present "
              "in %d of %d samples; want 0), never \"vfio-user socket\"", name, (long long)el, present_after, n_after);
        check(el <= connect_ms + 250 + 1000,
              "%s: the setup's bound: exit %lld ms after the start <= connect-ms %d + T_ans 250 + 1000 ms process "
              "start/exit slack (usc_exec_connect: a hello begun before connect-ms elapses waits its own 250 ms)",
              name, (long long)el, connect_ms);
        const int left = leftovers(dir, base);
        check(endpoint_absent(dev) && left == 0,
              "%s: after the exit nothing at the path and no file under its name in the directory (%d left)", name,
              left);
    } else {
        bool up = false;
        while (now_ms() - t0 < connect_ms + 5000) {
            if (file_has(log, "vfio-user socket")) { up = true; break; }
            if (waitpid(pid, &status, WNOHANG) == pid) { pid = -1; break; }
            usleep(10000);
        }
        bool enumerated = false;
        if (up) {
            uint8_t c[256];
            vfu_mini_connect(dev);
            rd_cfg(c);
            enumerated = (c[0] | c[1] << 8) == 0x106b && (c[2] | c[3] << 8) == 0x1a0b;
            close(sock);
            sock = -1;
        }
        const int left = leftovers(dir, base);
        check(up && enumerated && left == 1,
              "%s: answered READY, the socket published (\"vfio-user socket\" logged after %lld ms) and a vfio-user "
              "client enumerates 106b:1a0b; exactly the published socket under its name (%d)", name,
              (long long)(now_ms() - t0), left);
        if (pid > 0) {
            kill(pid, SIGTERM);    /* the exact PID this test launched */
            int64_t t1 = now_ms();
            bool gone = false;
            while (now_ms() - t1 < 5000) { if (waitpid(pid, &status, WNOHANG) == pid) { gone = true; break; } usleep(10000); }
            if (!gone) { kill(pid, SIGKILL); waitpid(pid, &status, 0); }
        }
    }
    hx_stop(&x);
    unlink(dev);
    unlink(log);
}

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: %s QDEV_HOST PLUGIN.so SCRATCH_DIR\n", argv[0]); return 2; }
    const char *host = argv[1], *plugin = argv[2], *dir = argv[3];
    char args[512], xpath[108], dev[108], log[256];

    refused_case("T-SAFE-H1 no executor-sock=", host, plugin, "irq=intx", dir, 10000);
    snprintf(args, sizeof args, "executor-sock=%s/usc-none-%d.sock,connect-ms=300,irq=intx", dir, (int)getpid());
    refused_case("T-SAFE-H2 executor not listening", host, plugin, args, dir, 10000);

    /* T-SAFE-H4: an executor reachable but not READY -> refused, as H1/H2 */
    snprintf(xpath, sizeof xpath, "%s/usc-hx-%d.sock", dir, (int)getpid());
    hx x;
    if (hx_start(&x, xpath, USC_IORET_NOT_READY) != 0) { check(false, "executor double listener"); return 1; }
    snprintf(args, sizeof args, "executor-sock=%s,connect-ms=300,irq=intx", xpath);
    refused_case("T-SAFE-H4 executor reachable, hello answered NOT_READY", host, plugin, args, dir, 10000);
    check(__atomic_load_n(&x.nhello, __ATOMIC_SEQ_CST) >= 2,
          "T-SAFE-H4 the plugin sent hellos and kept retrying within connect-ms (%d hellos)", x.nhello);
    hx_stop(&x);

    /* T-SAFE-H3: an executor listening -> the device is offered */
    snprintf(xpath, sizeof xpath, "%s/usc-hx-%d.sock", dir, (int)getpid());
    snprintf(dev, sizeof dev, "%s/usc-host-%d.sock", dir, (int)getpid());
    snprintf(log, sizeof log, "%s/usc-host-%d.log", dir, (int)getpid());
    unlink(dev);
    if (hx_start(&x, xpath, USC_EXEC_READY) != 0) { check(false, "executor double listener"); return 1; }
    snprintf(args, sizeof args, "executor-sock=%s,connect-ms=2000,irq=intx", xpath);
    int64_t t0 = now_ms();
    pid_t pid = spawn(host, plugin, args, dev, log);
    bool up = false;
    while (now_ms() - t0 < 10000) {
        if (file_has(log, "vfio-user socket")) { up = true; break; }
        int st;
        if (waitpid(pid, &st, WNOHANG) == pid) { pid = -1; break; }
        usleep(10000);
    }
    check(up && file_has(log, "106b:1a0b up") && __atomic_load_n(&x.nhello, __ATOMIC_SEQ_CST) >= 1,
          "T-SAFE-H3 executor listening and READY: the hello answered, \"vfio-user socket\" logged, the plugin up (%lld ms)",
          (long long)(now_ms() - t0));
    if (up) {
        uint8_t c[256];
        vfu_mini_connect(dev);
        rd_cfg(c);
        check((c[0] | c[1] << 8) == 0x106b && (c[2] | c[3] << 8) == 0x1a0b, "T-SAFE-H3 a vfio-user client reads 106b:1a0b");
        close(sock);
        sock = -1;
    }
    if (pid > 0) {
        int st;
        kill(pid, SIGTERM);        /* the exact PID this test launched */
        int64_t t1 = now_ms();
        bool gone = false;
        while (now_ms() - t1 < 5000) { if (waitpid(pid, &st, WNOHANG) == pid) { gone = true; break; } usleep(10000); }
        if (!gone) { kill(pid, SIGKILL); waitpid(pid, &st, 0); }
        check(gone, "T-SAFE-H3 qdev-host ends on SIGTERM (%lld ms)", (long long)(now_ms() - t1));
    }
    hx_stop(&x);
    unlink(dev);
    unlink(log);

    /* T-SAFE-H5: the endpoint is published only once the executor answered READY (finding 3) */
    held_case(host, plugin, dir, false);
    held_case(host, plugin, dir, true);
    printf("test_uvg_scaler_host: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
