/* QDP v2 permits host services from any plugin thread. Invoke the real
 * frame_ready path on a small, valid pthread stack and inject one EINTR at the
 * eventfd boundary. W6_BASELINE compiles the exact saved main source; neither
 * case loads a plugin or exercises a guest, reload, or core lifecycle. */
#define main qdp_host_main_under_test
#ifdef W6_BASELINE
#include "baseline-host.c"
#else
#include "../../qdev-host.c"
#endif
#undef main
#include <fcntl.h>
#include <limits.h>

static int inject_wake_error;
ssize_t __real_write(int, const void *, size_t);
ssize_t __wrap_write(int fd, const void *buf, size_t count)
{
    if (fd == wake_fd && __atomic_exchange_n(&inject_wake_error, 0, __ATOMIC_ACQ_REL)) {
        errno = EINTR;
        return -1;
    }
    return __real_write(fd, buf, count);
}
static void *producer(void *unused)
{
    (void)unused;
    qdp_frame_info frame = {0};
    host_frame_ready(NULL, &frame);
    return NULL;
}
int main(int argc, char **argv)
{
    pthread_attr_t attr;
    pthread_t thread;
    if (argc != 2) return 2;
    long requested = strtol(argv[1], NULL, 10);
    if (requested < PTHREAD_STACK_MIN) return 2;
    int sink = open("/dev/null", O_WRONLY);
    if (sink < 0 || dup2(sink, STDERR_FILENO) < 0) return 2;
    close(sink);
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd < 0) return 2;
#ifndef W6_BASELINE
    host_log_bootstrap();
    host_log_activate();
    if (!host_logger || !host_log_worker) return 2;
#endif
    if (pthread_attr_init(&attr) || pthread_attr_setstacksize(&attr, (size_t)requested) ||
        pthread_attr_setguardsize(&attr, (size_t)sysconf(_SC_PAGESIZE))) return 2;
    __atomic_store_n(&inject_wake_error, 1, __ATOMIC_RELEASE);
    if (pthread_create(&thread, &attr, producer, NULL)) return 2;
    pthread_attr_destroy(&attr);
    if (pthread_join(thread, NULL) || __atomic_load_n(&inject_wake_error, __ATOMIC_ACQUIRE)) return 2;
#ifndef W6_BASELINE
    host_log_finish();
#endif
    printf("PASS real frame_ready callback returned on a %ld-byte stack after injected wake EINTR\n", requested);
    return 0;
}
