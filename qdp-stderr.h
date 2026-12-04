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
#include <time.h>
#include <unistd.h>

#ifndef QDP_STDERR_LOG_TEST_HOOK
#define QDP_STDERR_LOG_TEST_HOOK() ((void)0)
#endif
#ifndef QDP_STDERR_WRITE_TEST_HOOK
#define QDP_STDERR_WRITE_TEST_HOOK() ((void)0)
#endif

/* Ordinary qdev-host LOG lines (distinct from best-effort watchdog notices). */
static inline void qdp_stderr_log_line(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    QDP_STDERR_LOG_TEST_HOOK();
    fputc('\n', stderr);
}

static inline bool qdp_stderr_write(const char *text)
{
    struct stat st;
    sigset_t set, old, pending;
    int fd = -1, saved;
    bool had_sigpipe;
    size_t len = strlen(text);
    ssize_t written;

#ifdef QDEV_HOST_TEST_FAULTS
    if (getenv("UVG_TEST_STALL_WATCHDOG_NOTICE") && strstr(text, "termination watchdog expired"))
        for (;;) pause();
#endif
    if (fstat(STDERR_FILENO, &st) != 0) return false;
    if (S_ISSOCK(st.st_mode)) {
        return send(STDERR_FILENO, text, len, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)len;
    }
    if (S_ISREG(st.st_mode)) {
        /* Use the existing open-file offset, so later stdio does not overwrite
         * the notice. The independent shutdown watchdog bounds a stuck write. */
        QDP_STDERR_WRITE_TEST_HOOK();
        return write(STDERR_FILENO, text, len) == (ssize_t)len;
    }
    fd = open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &set, &old) != 0) { close(fd); return false; }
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
    return written == (ssize_t)len;
}

static inline void qdp_stderr_try_write(const char *text)
{
    (void)qdp_stderr_write(text);
}
#endif
