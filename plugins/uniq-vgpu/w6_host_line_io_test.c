/* Native host-line/shim-summary test. The pipe case uses the real kernel
 * short write of an O_NONBLOCK pipe smaller than the record. The regular-file
 * short/EINTR cases inject only the stated writev result. No guest or reload. */
#define _GNU_SOURCE
#include <errno.h>
#include <sys/uio.h>
#include <unistd.h>
static ssize_t controlled_writev(int fd, const struct iovec *iov, int count);
#define QDP_STDERR_LOG_WRITEV(fd, iov, count) controlled_writev((fd), (iov), (count))
#include "uvg-shim.c"

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t gate_cond = PTHREAD_COND_INITIALIZER;
static int mode, calls, entered, released, writer_done, checks, failures;
static ssize_t first_result;
static char payload[8193];

enum { MODE_PIPE = 1, MODE_SHORT = 2, MODE_EINTR = 3 };
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

static ssize_t controlled_writev(int fd, const struct iovec *iov, int count)
{
    ssize_t r;
    if (__atomic_fetch_add(&calls, 1, __ATOMIC_RELAXED) != 0) return writev(fd, iov, count);
    if (mode == MODE_EINTR) { errno = EINTR; return -1; }
    if (mode == MODE_SHORT) {
        size_t n = iov[0].iov_len > 32 ? 32 : iov[0].iov_len;
        r = write(fd, iov[0].iov_base, n);
    } else {
        r = writev(fd, iov, count);
    }
    first_result = r;
    pthread_mutex_lock(&gate);
    __atomic_store_n(&entered, 1, __ATOMIC_RELEASE);
    while (!released) pthread_cond_wait(&gate_cond, &gate);
    pthread_mutex_unlock(&gate);
    return r;
}

static void *write_host(void *unused)
{
    (void)unused;
    qdp_stderr_log_line("qdev-host: %s", payload);
    __atomic_store_n(&writer_done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static bool wait_flag(int *p, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (__atomic_load_n(p, __ATOMIC_ACQUIRE)) return true;
        usleep(1000);
    }
    return false;
}
static bool wait_file_has(const char *path, const char *text)
{
    for (unsigned i = 0; i < 2000; i++) {
        char buf[16384];
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t n = fd >= 0 ? read(fd, buf, sizeof(buf) - 1) : -1;
        if (fd >= 0) close(fd);
        if (n >= 0) { buf[n] = '\0'; if (strstr(buf, text)) return true; }
        usleep(1000);
    }
    return false;
}
static size_t read_available(int fd, char *buf, size_t used, size_t cap)
{
    for (;;) {
        ssize_t n = read(fd, buf + used, cap - used);
        if (n > 0) { used += (size_t)n; if (used == cap) return used; }
        else if (n < 0 && errno == EINTR) continue;
        else return used;
    }
}
static bool separate_summary(const char *buf, size_t len)
{
    const char marker[] = "[uniq-vgpu][shim] core #7 ";
    const char *p = memmem(buf, len, marker, sizeof(marker) - 1);
    return p && (p == buf || p[-1] == '\n') && memmem(p, len - (size_t)(p - buf), "dropped=1\n", 10);
}

int main(int argc, char **argv)
{
    char path[] = "/tmp/uvg-host-line-io-XXXXXX", captured[32768], expected[8300];
    qdp_host_ops host = { .size = sizeof(host) };
    ShimCore core = { .serial = 7, .services_open = true };
    ShimLogOwner *owner;
    struct timespec begin, end;
    pthread_t writer;
    size_t used = 0;
    int capfd, pipefd[2] = { -1, -1 }, flags, n_expected;
    long pipe_buf = -1;
    bool first_seen = false, summary_seen = false;

    if (argc != 2) return 2;
    mode = !strcmp(argv[1], "pipe") ? MODE_PIPE : !strcmp(argv[1], "short") ? MODE_SHORT :
           !strcmp(argv[1], "eintr") ? MODE_EINTR : 0;
    if (!mode) return 2;
    memset(payload, 'x', sizeof(payload) - 1);
    payload[sizeof(payload) - 1] = '\0';
    n_expected = snprintf(expected, sizeof(expected), "qdev-host: %s\n", payload);
    capfd = mkstemp(path);
    if (capfd < 0) return 2;
    if (mode == MODE_PIPE) {
        if (pipe(pipefd) || fcntl(pipefd[1], F_SETPIPE_SZ, 4096) < 0) return 2;
        pipe_buf = fpathconf(pipefd[1], _PC_PIPE_BUF);
        printf("INFO pipe_buf=%ld record_bytes=%d\n", pipe_buf, n_expected);
        check(pipe_buf > 0 && n_expected > pipe_buf, "the tested host record exceeds this pipe's PIPE_BUF");
        flags = fcntl(pipefd[1], F_GETFL);
        if (flags < 0 || fcntl(pipefd[1], F_SETFL, flags | O_NONBLOCK) < 0 || dup2(pipefd[1], 2) < 0) return 2;
        close(pipefd[1]);
        flags = fcntl(pipefd[0], F_GETFL);
        if (flags < 0 || fcntl(pipefd[0], F_SETFL, flags | O_NONBLOCK) < 0) return 2;
    } else if (dup2(capfd, 2) < 0) return 2;
    sh.host_ops = &host;
    sh.set_up = true;
    sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;
    if (pthread_create(&writer, NULL, write_host, NULL)) return 2;

    if (mode != MODE_EINTR) {
        first_seen = wait_flag(&entered, 2000);
        if (mode == MODE_PIPE) used = read_available(pipefd[0], captured, used, sizeof(captured));
        clock_gettime(CLOCK_MONOTONIC, &begin);
        pthread_mutex_lock(&shim_logger.lock);
        shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "force-drop");
        pthread_mutex_unlock(&shim_logger.lock);
        clock_gettime(CLOCK_MONOTONIC, &end);
        check(first_seen && (end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec - begin.tv_nsec < 2000000000LL,
              "core enqueue remains nonwaiting during the partial host write");
        if (mode == MODE_PIPE) {
            for (unsigned i = 0; i < 2000; i++) {
                used = read_available(pipefd[0], captured, used, sizeof(captured));
                if (memmem(captured, used, "dropped=1\n", 10)) { summary_seen = true; break; }
                usleep(1000);
            }
            check(first_result > 0 && first_result < n_expected && summary_seen,
                  "a real nonblocking pipe partially accepts a record larger than PIPE_BUF and receives a shim summary");
        } else {
            summary_seen = wait_file_has(path, "dropped=1");
            check(first_result == 32 && summary_seen, "the forced short write and shim summary are observed");
        }
        pthread_mutex_lock(&gate); released = 1; pthread_cond_broadcast(&gate_cond); pthread_mutex_unlock(&gate);
    }
    if (mode == MODE_PIPE) {
        for (unsigned i = 0; i < 2000 && !__atomic_load_n(&writer_done, __ATOMIC_ACQUIRE); i++) {
            used = read_available(pipefd[0], captured, used, sizeof(captured));
            usleep(1000);
        }
    }
    pthread_join(writer, NULL);
    shim_logger_flush_shutdown();
    shim_logger_abort_start();
    if (mode == MODE_PIPE) {
        used = read_available(pipefd[0], captured, used, sizeof(captured));
        close(pipefd[0]);
        if (write(capfd, captured, used) != (ssize_t)used) return 2;
    } else {
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        ssize_t n = fd < 0 ? -1 : read(fd, captured, sizeof(captured));
        if (fd >= 0) close(fd);
        if (n < 0) return 2;
        used = (size_t)n;
    }
    close(capfd);
    if (mode == MODE_EINTR) {
        check(__atomic_load_n(&calls, __ATOMIC_ACQUIRE) >= 2 && used == (size_t)n_expected &&
              !memcmp(captured, expected, used), "an interrupted write is retried and preserves the exact host line");
    } else {
        check(memmem(captured, used, expected, (size_t)n_expected) && separate_summary(captured, used),
              "the complete host line and the shim summary each remain an independent line");
    }
    printf("RESULT %d checks, %d failures (capture in %s)\n", checks, failures, path);
    return failures ? 1 : 0;
}
