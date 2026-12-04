/* Best-effort lifecycle notices without the stderr FILE lock.
 * A full pipe/socket may drop a notice: shutdown must still make progress. */
#ifndef QDP_STDERR_H
#define QDP_STDERR_H
#include <stdbool.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static inline void qdp_stderr_try_write(const char *text)
{
    struct stat st;
    sigset_t set, old, pending;
    int fd = -1, saved;
    bool had_sigpipe;

#ifdef QDEV_HOST_TEST_FAULTS
    if (getenv("UVG_TEST_STALL_WATCHDOG_NOTICE") && strstr(text, "termination watchdog expired"))
        for (;;) pause();
#endif
    if (fstat(STDERR_FILENO, &st) != 0) return;
    if (S_ISSOCK(st.st_mode)) {
        (void)send(STDERR_FILENO, text, strlen(text), MSG_DONTWAIT | MSG_NOSIGNAL);
        return;
    }
    if (S_ISREG(st.st_mode)) {
        /* Use the existing open-file offset, so later stdio does not overwrite
         * the notice. The independent shutdown watchdog bounds a stuck write. */
        (void)write(STDERR_FILENO, text, strlen(text));
        return;
    }
    fd = open("/proc/self/fd/2", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return;
    sigemptyset(&set);
    sigaddset(&set, SIGPIPE);
    if (pthread_sigmask(SIG_BLOCK, &set, &old) != 0) { close(fd); return; }
    sigpending(&pending);
    had_sigpipe = sigismember(&pending, SIGPIPE) == 1;
    saved = write(fd, text, strlen(text)) < 0 ? errno : 0;
    if (saved == EPIPE && !had_sigpipe) {
        struct timespec zero = { 0, 0 };
        (void)sigtimedwait(&set, NULL, &zero);
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    close(fd);
}
#endif
