/* Native control for the real-component selftest's log observation only.
 * It does not create a QMetal device or claim GPU/guest coverage. */
#define _GNU_SOURCE
#include <errno.h>
#include <unistd.h>

/* Scoped to this test binary: inject one read result for the reader under
 * test, then call the real libc read for all later calls. */
static int observer_read_fd = -1;
static int observer_read_error;
static int observer_injections;
static ssize_t observer_read(int fd, void *buf, size_t count);
#define read observer_read
#define main uniq_vgpu_real_selftest_main
#include "selftest.c"
#undef main
#undef read

static ssize_t observer_read(int fd, void *buf, size_t count)
{
    if (fd == observer_read_fd && observer_read_error) {
        errno = observer_read_error;
        observer_read_error = 0;
        observer_injections++;
        return -1;
    }
    return read(fd, buf, count);
}

static int observer_failures;

static void observer_check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    observer_failures += !ok;
}

static bool write_all(int fd, const char *s)
{
    size_t left = strlen(s);
    while (left) {
        ssize_t n = write(fd, s, left);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        s += n;
        left -= (size_t)n;
    }
    return true;
}

int main(int argc, char **argv)
{
    char banner[256] = "";
    bool written = true;

    if (argc == 2 && (!strcmp(argv[1], "reader-eintr") || !strcmp(argv[1], "reader-eio") ||
                      !strcmp(argv[1], "reader-eof"))) {
        int source[2], tee[2];
        bool interrupted = !strcmp(argv[1], "reader-eintr");
        bool failed = !strcmp(argv[1], "reader-eio");

        if (pipe(source) || pipe2(tee, O_NONBLOCK | O_CLOEXEC)) return 2;
        written = write_all(source[1], "[uniq-vgpu][shim] core #7 level=0 "
                                      "[uniq-vgpu-ml][qmetal][ERROR] reader witness\n");
        close(source[1]);
        banner_tee_fd = tee[1];
        observer_read_fd = source[0];
        observer_read_error = interrupted ? EINTR : failed ? EIO : 0;
        banner_reader((void *)(intptr_t)source[0]);
        if (failed) {
            observer_check(written && observer_injections == 1 && get_int(&stderr_observation_lost) == 1,
                           "a permanent reader error marks stderr observation lost");
        } else {
            observer_check(written && observer_injections == (interrupted ? 1 : 0) &&
                           get_int(&qmetal_errors) == 1 && get_int(&stderr_observation_lost) == 0,
                           interrupted ? "an interrupted read retries and observes the following error" :
                                         "ordinary EOF preserves the observed error without reporting loss");
        }
        close(tee[0]);
        close(tee[1]);
        return observer_failures ? 1 : 0;
    }
    if (argc == 2 && !strcmp(argv[1], "blocked-tee")) {
        int fds[2], flags;
        char fill[4096] = { 0 };
        if (pipe2(fds, O_NONBLOCK | O_CLOEXEC)) return 2;
        while (write(fds[1], fill, sizeof(fill)) > 0) {}
        if (errno != EAGAIN) return 2;
        flags = fcntl(fds[1], F_GETFL);
        if (flags < 0 || fcntl(fds[1], F_SETFL, flags & ~O_NONBLOCK) < 0 || dup2(fds[1], 2) < 0) return 2;
        close(fds[1]);
        banner_capture_start();
        written = write_all(2, "[uniq-vgpu][shim] core #7 level=0 [uniq-vgpu-ml][qmetal][ERROR] blocked tee\n") &&
                  write_all(2, "[qmetal] libmlapi built blocked-tee-end\n");
        for (unsigned i = 0; i < 500; i++) {
            get_live_banner(banner, sizeof(banner));
            if (strstr(banner, "blocked-tee-end")) break;
            usleep(1000);
        }
        observer_check(written && strstr(banner, "blocked-tee-end") && get_int(&qmetal_errors) == 1,
                       "a blocked stderr tee does not prevent fallback observation");
        fflush(NULL);
        _exit(observer_failures ? 1 : 0);
    }
    banner_capture_start();
    host_log(NULL, 0, "[uniq-vgpu-ml][qmetal][ERROR] callback witness");
    host_log(NULL, 0, "untagged callback severity zero");
    host_log(NULL, 2, "[uniq-vgpu-ml][display] display-ppi=72 callback witness");
    host_log(NULL, 2, "callback continuation\n[uniq-vgpu-ml][display] display-ppi=73 callback witness");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 lev");
    usleep(30000); /* force a read boundary inside the fallback prefix */
    written &= write_all(2, "el=0 [uniq-vgpu-ml][qmetal][ERROR] sink witness\n");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 level=0 [uniq-vgpu-ml][reset][ERROR] sink witness\n");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 level=0 untagged fallback severity zero\n");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 level=2 QMU_DEVICE_RESET_LIFECYCLE phase=complete status=0\n");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 level=2 [uniq-vgpu-ml] DEVICE_RESET_LIFECYCLE type=1 phase=qmu_reset_complete\n");
    written &= write_all(2, "[uniq-vgpu][shim] core #7 level=0 level=0 dropped=3\n");
    written &= write_all(2, "[uniq-vgpu-ml][qmetal][ERROR] raw stderr witness\n");
    written &= write_all(2, "[qmetal] libmlapi built observer-end\n");
    for (unsigned i = 0; i < 2000; i++) {
        get_live_banner(banner, sizeof(banner));
        if (strstr(banner, "observer-end")) break;
        usleep(1000);
    }
    observer_check(written && strstr(banner, "observer-end"), "capture preserves the live banner");
    observer_check(get_int(&qmetal_errors) == 3, "callback, fragmented fallback and raw QMetal errors are counted once");
    observer_check(get_int(&plugin_errors) == 3 && get_int(&plugin_reset_err) == 1,
                   "tagged and untagged severity-zero messages retain their classifications");
    observer_check(get_int(&qmu_reset_done) == 1 && get_int(&plugin_reset_ok) == 1,
                   "fallback lifecycle witnesses reach the existing counters");
    observer_check(get_int(&display_ppi_lines) == 2, "single and multiline callback echoes are not counted twice");
#ifdef UVG_SELFTEST_LOG_PROVENANCE
#ifdef UVG_SELFTEST_RAW_LOG_PROVENANCE
    observer_check(get_int(&callback_log_lines) == 4 && get_int(&fallback_log_lines) == 6 &&
                   get_int(&raw_log_lines) == 1, "callback, fallback and raw records retain separate provenance");
#else
    observer_check(false, "callback, fallback and raw records retain separate provenance");
#endif
    observer_check(get_int(&logger_drop_summaries) == 1,
                   "a fallback loss summary is visible to the gate");
#else
    observer_check(false, "callback, fallback and raw records retain separate provenance");
    observer_check(false, "a fallback loss summary is visible to the gate");
#endif
    banner_capture_start(); /* repeated users must still share one capture */
    written = write_all(2, "[qmetal] libmlapi built observer-again\n");
    for (unsigned i = 0; i < 500; i++) {
        get_live_banner(banner, sizeof(banner));
        if (strstr(banner, "observer-again")) break;
        usleep(1000);
    }
    observer_check(written && strstr(banner, "observer-again") && get_int(&display_ppi_lines) == 2,
                   "restarting capture does not duplicate or loop the stream");
    fflush(NULL);
    _exit(observer_failures ? 1 : 0);
}
