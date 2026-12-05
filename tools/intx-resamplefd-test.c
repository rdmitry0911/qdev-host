/* intx-resamplefd-test: the real qdev-host binary + test-v2 plugin serve a KVM client's INTx resamplefd
 * (D-VFU-INTX-RESAMPLEFD, docs/D_VFU_INTX_RESAMPLEFD_20261205.md).  The client speaks vfio-user itself
 * (plugins/uniq-vgpu/vfu_mini_client.h) in QEMU's order (hw/vfio/pci.c vfio_intx_enable_kvm: MASK, SET_IRQS(INTx,
 * UNMASK, DATA_EVENTFD), UNMASK) and plays KVM: it signals the resamplefd at the "guest EOI".  Observable here: the
 * host's main loop drains the fd it watches (its copy is the same eventfd), so a signal is consumed exactly while
 * the host keeps that fd, and stays pending once the host has dropped it.  The plugin-side effect of a wakeup (the
 * IRQ state callback with mask = false) is pinned by plugins/uniq-vgpu/pvg_intx_test.c.
 * No VM, KVM, GPU or DRM device.  QMAC_TEST_HOST / QMAC_TEST_PLUGIN select another build (RED on main).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <time.h>

static int checks, failures;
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

static int64_t millis(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static bool readable(int fd)
{
    struct pollfd p = { fd, POLLIN, 0 };

    return poll(&p, 1, 0) == 1 && (p.revents & POLLIN);
}
/* KVM's EOI signal; true when the host drained it within ms */
static bool eoi_consumed(int fd, int ms)
{
    int64_t end = millis() + ms;

    (void)eventfd_write(fd, 1);
    do {
        if (!readable(fd)) {
            return true;
        }
        usleep(5000);
    } while (millis() < end);
    return false;
}
static void drain(int fd)
{
    eventfd_t v;

    while (readable(fd)) {
        (void)eventfd_read(fd, &v);
    }
}
static void connect_dev(const char *path)
{
    int64_t end = millis() + 5000;

    while (access(path, F_OK) != 0 && millis() < end) {
        usleep(10000);
    }
    vfu_mini_connect(path);
}
#define UNMASK_FD(fd) set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_UNMASK, VFIO_IRQ_SET_DATA_EVENTFD, fd)

int main(void)
{
    const char *host = getenv("QMAC_TEST_HOST") ? getenv("QMAC_TEST_HOST") : "./qdev-host";
    const char *plugin = getenv("QMAC_TEST_PLUGIN") ? getenv("QMAC_TEST_PLUGIN") : "plugins/test-v2/test-v2.so";
    char host_abs[PATH_MAX], plugin_abs[PATH_MAX], dir[] = "/tmp/qmac-intx.XXXXXX", dev[108], log[108];
    int rfd[4], status = 0, trig = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), msi = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    pid_t pid;

    if (!realpath(host, host_abs) || !realpath(plugin, plugin_abs) || !mkdtemp(dir)) {
        perror("test inputs");
        return 2;
    }
    snprintf(dev, sizeof(dev), "%s/dev.sock", dir);
    snprintf(log, sizeof(log), "%s/host.log", dir);
    pid = fork();
    if (pid == 0) {
        int f = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);

        if (f >= 0) {
            dup2(f, STDOUT_FILENO);
            dup2(f, STDERR_FILENO);
            close(f);
        }
        execl(host_abs, host_abs, "--plugin", plugin_abs, "--plugin-args", "fps=30", "--socket", dev, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        perror("fork");
        return 2;
    }
    for (int i = 0; i < 4; i++) {
        rfd[i] = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    }
    connect_dev(dev);

    /* QEMU enables INTx (vfio_intx_enable: the trigger eventfd) before vfio_intx_enable_kvm */
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, trig) == 0, "H0 INTx trigger eventfd set (vfio_intx_enable)");
    check(MASK() == 0 && UNMASK_FD(rfd[0]) == 0 && UNMASK() == 0,
          "H1 QEMU KVM order MASK, SET_IRQS(INTx, UNMASK, DATA_EVENTFD), UNMASK: accepted by qdev-host");
    check(eoi_consumed(rfd[0], 2000), "H2 EOI signal on the resamplefd: the host's main loop consumes it");
    check(eoi_consumed(rfd[0], 2000) && eoi_consumed(rfd[0], 2000), "H3 later EOIs: still watched");

    errno = 0;
    check(UNMASK_FD(rfd[1]) < 0 && errno == EBUSY && eoi_consumed(rfd[0], 2000),
          "H4 a second resamplefd while one is registered: EBUSY, the first still watched");
    /* R3 (audit item 2): H5 must not depend on H4's outcome (a build that let rfd[1] replace rfd[0] would pass H5
     * trivially).  Establish the old route on rfd[0] on its own and verify it positively before the MASK. */
    check(MASK() == 0 && UNMASK_FD(-1) == 0 && UNMASK_FD(rfd[0]) == 0 && UNMASK() == 0 && eoi_consumed(rfd[0], 2000),
          "H17 old route established on its own before the route change: rfd[0] registered and watched");
    /* route change (vfio_intx_update: vfio_intx_disable_kvm, then vfio_intx_enable_kvm on the new route) */
    check(MASK() == 0 && !eoi_consumed(rfd[0], 300) && UNMASK() == 0,
          "H5 route change: the MASK retires the old route's fd, no longer watched");
    drain(rfd[0]);
    check(MASK() == 0 && UNMASK_FD(rfd[1]) == 0 && UNMASK() == 0 && eoi_consumed(rfd[1], 2000),
          "H6 new route: its resamplefd is watched");

    check(UNMASK_FD(-1) == 0 && !eoi_consumed(rfd[1], 300), "H7 SET_IRQS without an fd deassigns it: no longer watched");
    drain(rfd[1]);

    check(UNMASK_FD(rfd[2]) == 0 && eoi_consumed(rfd[2], 2000), "H8 set again: watched");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 && !eoi_consumed(rfd[2], 300),
          "H9 full INTx disable (TRIGGER, DATA_NONE, count 0 = vfio_intx_disable): the host closed it");
    drain(rfd[2]);
    errno = 0;
    check(UNMASK_FD(rfd[2]) < 0 && errno == EINVAL, "H10 INTx disabled: a resamplefd is refused (EINVAL)");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, trig) == 0 && UNMASK_FD(rfd[2]) == 0 && eoi_consumed(rfd[2], 2000) &&
              set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_TRIGGER, VFIO_IRQ_SET_DATA_EVENTFD, -1) == 0 &&
              !eoi_consumed(rfd[2], 300),
          "H11 trigger-fd removal (TRIGGER, DATA_EVENTFD, no fd): the host closed it too");
    drain(rfd[2]);

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, trig) == 0 && UNMASK_FD(rfd[3]) == 0 && eoi_consumed(rfd[3], 2000),
          "H12 set before the client goes");
    close(sock);
    sock = -1;
    usleep(200000);
    check(!eoi_consumed(rfd[3], 300), "H13 lost client: the host closed its resamplefd, no longer watched");
    drain(rfd[3]);
    connect_dev(dev);
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, trig) == 0 && UNMASK_FD(rfd[0]) == 0 && eoi_consumed(rfd[0], 2000),
          "H14 the next client's resamplefd is watched");
    /* R3 (audit item 1): an accepted MSI trigger moves ownership away from INTx; the host drops the resamplefd */
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, msi) == 0 && !eoi_consumed(rfd[0], 300),
          "H18 MSI trigger accepted while INTx owned the resamplefd: the host dropped it, no longer watched");
    drain(rfd[0]);
    errno = 0;
    check(set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_MASK, VFIO_IRQ_SET_DATA_EVENTFD, rfd[1]) < 0 && errno == EINVAL,
          "H15 MASK with DATA_EVENTFD refused (EINVAL)");

    close(sock);
    sock = -1;
    kill(pid, SIGTERM);
    waitpid(pid, &status, 0);
    {
        char line[512];
        FILE *f = fopen(log, "r");
        bool bad = false;

        while (f && fgets(line, sizeof(line), f)) {
            if (strstr(line, "INTx resamplefd")) {
                bad = true;
            }
            fputs(line, stdout);
        }
        if (f) {
            fclose(f);
        }
        check(!bad, "H16 no INTx resamplefd error in the host log");
    }
    unlink(log);
    unlink(dev);
    rmdir(dir);
    for (int i = 0; i < 4; i++) {
        close(rfd[i]);
    }
    close(trig);
    close(msi);
    printf("intx-resamplefd-test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
