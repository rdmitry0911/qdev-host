/* Best-effort lifecycle notices without the stderr FILE lock.
 * A full pipe/socket may drop a notice: shutdown must still make progress. */
#ifndef QDP_STDERR_H
#define QDP_STDERR_H
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#ifndef QDP_STDERR_LOG_TEST_HOOK
#define QDP_STDERR_LOG_TEST_HOOK() ((void)0)
#endif
#ifndef QDP_STDERR_WRITE_TEST_HOOK
#define QDP_STDERR_WRITE_TEST_HOOK() ((void)0)
#endif
#ifndef QDP_STDERR_LOG_WRITEV
#define QDP_STDERR_LOG_WRITEV(fd, iov, count) writev((fd), (iov), (count))
#endif

/* Ordinary qdev-host LOG lines (distinct from best-effort watchdog notices). */
static inline void qdp_stderr_log_line(const char *fmt, ...)
{
    char local[2048], *line = local;
    struct iovec pieces[2], *part = pieces;
    int remaining = 2, n;
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    n = vsnprintf(local, sizeof(local), fmt, copy);
    va_end(copy);
    if (n < 0) { va_end(ap); return; }
    if ((size_t)n >= sizeof(local)) {
        line = malloc((size_t)n + 1);
        if (!line) {
            /* Preserve the ordinary stdio fallback on allocation failure. */
            vfprintf(stderr, fmt, ap);
            va_end(ap);
            QDP_STDERR_LOG_TEST_HOOK();
            fputc('\n', stderr);
            return;
        }
        if (vsnprintf(line, (size_t)n + 1, fmt, ap) < 0) {
            va_end(ap);
            free(line);
            return;
        }
    }
    va_end(ap);
    pieces[0] = (struct iovec){ .iov_base = line, .iov_len = (size_t)n };
    pieces[1] = (struct iovec){ .iov_base = "\n", .iov_len = 1 };
    QDP_STDERR_LOG_TEST_HOOK();
    while (remaining) {
        ssize_t written = QDP_STDERR_LOG_WRITEV(STDERR_FILENO, part, remaining);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) break;
        while (remaining && (size_t)written >= part->iov_len) {
            written -= (ssize_t)part->iov_len;
            part++;
            remaining--;
        }
        if (remaining && written) {
            part->iov_base = (char *)part->iov_base + written;
            part->iov_len -= (size_t)written;
        }
    }
    if (line != local) free(line);
}

/* Consumer-only one-shot sink: preserve a positive short count and errno for
 * per-owner accounting. Producers must never call this to wait for output. */
static inline ssize_t qdp_stderr_write_once(const void *text, size_t len)
{
    struct stat st;
    sigset_t set, old, pending;
    int fd = -1, saved;
    bool had_sigpipe;
    ssize_t written;

    if (fstat(STDERR_FILENO, &st) != 0) return -1;
    if (S_ISSOCK(st.st_mode)) {
        return send(STDERR_FILENO, text, len, MSG_DONTWAIT | MSG_NOSIGNAL);
    }
    if (S_ISREG(st.st_mode)) {
        /* Use the existing open-file offset, so later stdio does not overwrite
         * the notice. The independent shutdown watchdog bounds a stuck write. */
        QDP_STDERR_WRITE_TEST_HOOK();
        return write(STDERR_FILENO, text, len);
    }
    fd = open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return -1;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &set, &old) != 0) { close(fd); errno = EIO; return -1; }
    sigpending(&pending);
    had_sigpipe = sigismember(&pending, SIGPIPE) == 1;
    written = write(fd, text, len);
    saved = written < 0 ? errno : 0;
    if (saved == EPIPE && !had_sigpipe) {
        struct timespec zero = { 0, 0 };
        (void)sigtimedwait(&set, NULL, &zero);
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    close(fd);
    if (written < 0) errno = saved;
    return written;
}

static inline bool qdp_stderr_write(const char *text)
{
    size_t len = strlen(text);
#ifdef QDEV_HOST_TEST_FAULTS
    if (getenv("UVG_TEST_STALL_WATCHDOG_NOTICE") && strstr(text, "termination watchdog expired"))
        for (;;) pause();
#endif
    return qdp_stderr_write_once(text, len) == (ssize_t)len;
}

static inline void qdp_stderr_try_write(const char *text)
{
    (void)qdp_stderr_write(text);
}
#endif
