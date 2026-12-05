/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * pvg_intx_test: native test of the uniq-vgpu interrupt line (D-ARM64-INTX): the production pvg-intx.c state and
 * dispatch, over the vendored (patched) libvfio-user, driven by a vfio-user client speaking the protocol itself.
 * No GPU, no VM, no libmlapi.
 *
 * Reference contract (the vfio-user client side, QEMU 11.1.3 hw/vfio/pci.c, stock):
 *   ASSERT = the device signals its INTx eventfd; the client raises the guest line and automasks the source
 *   (vfio_intx_interrupt).  At the guest's EOI it deasserts the line and sends SET_IRQS(INTx, UNMASK, DATA_NONE)
 *   (vfio_pci_intx_eoi, on the first BAR access after the assertion).  A level device re-asserts after UNMASK
 *   while its condition is pending.  The guest's acknowledgement is the stock handlers' status read: 0x1014 /
 *   0x1018 (GPU, read-and-clear) and 0x1250 RING_RD (IOSurface mapper).  Under KVM (vfio_intx_enable_kvm) the
 *   client sends MASK, its resamplefd as SET_IRQS(INTx, UNMASK, DATA_EVENTFD), then UNMASK; from then on KVM
 *   signals the resamplefd at the guest's EOI instead of the UNMASK message (D-VFU-INTX-RESAMPLEFD; device side
 *   as Linux vfio-pci vfio_pci_set_intx_unmask: a signal = UNMASK, fd -1 clears, vfio_intx_disable closes).
 *
 * Part A: the level state (pvg_intx_*) alone.  Part B: one device per irq= mode on a real libvfio-user context;
 * the client checks config space, SET_IRQS handling, the trigger index, and every assert/deassert step by the
 * eventfd counts, with the client's UNMASK messages and BAR0 status reads in the reference order.
 */
#define _GNU_SOURCE
#include "pvg-intx.h"
#include "vfio-user.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>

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

/* ------------------------------------------------------------------------------------------------ Part A */
static void part_a(void)
{
    PvgIntx x;

    printf("== A: level state\n");
    pvg_intx_reset(&x);
    check(pvg_intx_raise(&x), "A1 first raise asserts (line down, unmasked)");
    check(!pvg_intx_raise(&x), "A2 raise while asserted: no new edge (held)");
    check(pvg_intx_set_mask(&x, false), "A3 UNMASK with a raise after the assertion and no source acknowledged: re-assert");
    check(!pvg_intx_set_mask(&x, false), "A4 UNMASK with no raise since the last assertion: line stays down");
    check(!pvg_intx_set_mask(&x, false), "A5 repeated UNMASK without a raise: still nothing (no storm)");

    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_GPU);                   /* handler reads 0x1018 after both raises */
    {
        bool again = pvg_intx_set_mask(&x, false);
        check(!again && x.suppressed == 1,
              "A6 UNMASK after the GPU handler read every raise: deasserted (suppressed %llu)", (unsigned long long)x.suppressed);
    }

    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_GPU);
    (void)pvg_intx_raise(&x);                             /* raise after the ack started: its cause may be unread */
    check(pvg_intx_set_mask(&x, false), "A7 raise after the handler's read: re-assert (no loss)");

    pvg_intx_reset(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_MAPPER);                /* the mapper handler has run once */
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_GPU);                   /* only the GPU read after the raises */
    check(pvg_intx_set_mask(&x, false), "A8 an acknowledging source (mapper) has not read since the raise: re-assert");
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_GPU);
    pvg_intx_ack(&x, PVG_INTX_ACK_MAPPER);
    check(!pvg_intx_set_mask(&x, false), "A9 both sources read after the raise: deasserted");

    pvg_intx_reset(&x);
    check(!pvg_intx_set_mask(&x, true), "A10 client MASK");
    check(!pvg_intx_raise(&x), "A11 raise while masked: no edge");
    check(pvg_intx_set_mask(&x, false), "A12 UNMASK: the masked raise asserts");

    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    check(pvg_intx_set_mask(&x, false), "A13 re-assert requested ...");
    pvg_intx_cancel_assert(&x);                           /* device interrupts held: not signalled */
    check(!x.asserted && !x.masked && pvg_intx_raise(&x), "A14 ... cancelled: the next raise asserts");

    check(pvg_intx_ack_source(0x1014) == PVG_INTX_ACK_GPU && pvg_intx_ack_source(0x1018) == PVG_INTX_ACK_GPU &&
          pvg_intx_ack_source(0x1250) == PVG_INTX_ACK_MAPPER && pvg_intx_ack_source(0x1254) < 0 &&
          pvg_intx_ack_source(0x1020) < 0 && pvg_intx_ack_source(0x1230) < 0,
          "A15 ack registers: 0x1014/0x1018 GPU, 0x1250 mapper, nothing else (0x1254, KICK 0x1020, RING_BASE 0x1230)");
}

/* ------------------------------------------------------------------------------------------------ server */
typedef struct {
    int mode;
    char path[108];
    vfu_ctx_t *ctx;
    PvgIrqLine line;
    pthread_mutex_t lock;              /* the plugin's irq_lock */
    pthread_t thread;
    int ready;                          /* socket listening */
    pthread_mutex_t rlock;
    pthread_cond_t rcond;
    int resamples;                      /* resamplefd wakeups handled (vfu_irq_intx_unmask_signalled), under rlock */
    int unmask_fd_at_detach;            /* vfu_irq_intx_unmask_fd() once the client is gone */
    bool hold;                          /* test control: the loop does not poll the resamplefd, under rlock */
    bool no_unmask_fd;                  /* do not call vfu_setup_irq_intx_unmask_fd() (an asynchronous-quiesce host) */
    int unmask_cbs;                     /* INTx state callbacks with mask = false, under lock */
} Dev;
static Dev *cur;
static bool next_no_unmask_fd;          /* the next start_dev() host does not offer the resamplefd */

static int dev_trigger(void *host, uint32_t subindex)   /* qdev-host host_irq_trigger */
{
    Dev *d = host;

    if (vfu_irq_trigger(d->ctx, subindex) < 0) {
        return errno == ENOENT ? -EINVAL : -errno;
    }
    return 0;
}
static void dev_state_cb(vfu_ctx_t *ctx, uint32_t start, uint32_t count, bool mask)
{
    (void)ctx; (void)start; (void)count;
    pthread_mutex_lock(&cur->lock);
    (void)pvg_irq_line_mask(&cur->line, mask, true, NULL);
    cur->unmask_cbs += !mask;
    pthread_mutex_unlock(&cur->lock);
}
static int unmask_cbs(Dev *d)
{
    int n;

    pthread_mutex_lock(&d->lock);
    n = d->unmask_cbs;
    pthread_mutex_unlock(&d->lock);
    return n;
}
static ssize_t dev_bar0(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    (void)ctx;
    if (!is_write) {
        pthread_mutex_lock(&cur->lock);
        pvg_irq_line_bar0_read(&cur->line, (uint32_t)off);
        pthread_mutex_unlock(&cur->lock);
        memset(buf, 0, count);
    }
    return (ssize_t)count;
}
static void *dev_main(void *arg)
{
    Dev *d = arg;
    int r;

    /* non-blocking, like qdev-host (LIBVFIO_USER_FLAG_ATTACH_NB): one loop polls the socket and the resamplefd */
    d->ctx = vfu_create_ctx(VFU_TRANS_SOCK, d->path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!d->ctx || vfu_pci_init(d->ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
        fprintf(stderr, "server: context: %s\n", strerror(errno));
        exit(2);
    }
    vfu_pci_set_id(d->ctx, 0x106b, 0xeeee, 0, 0);
    pvg_irq_line_init(&d->line, d->mode, d->ctx, dev_trigger, d);
    if (pvg_irq_line_setup(&d->line, dev_state_cb) < 0 ||
        (!d->no_unmask_fd && vfu_setup_irq_intx_unmask_fd(d->ctx) < 0) ||   /* this loop is the only request thread */
        vfu_setup_region(d->ctx, VFU_PCI_DEV_BAR0_REGION_IDX, 0x4000, dev_bar0, VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM,
                         NULL, 0, -1, 0) < 0 ||
        vfu_realize_ctx(d->ctx) < 0) {
        fprintf(stderr, "server: setup: %s\n", strerror(errno));
        exit(2);
    }
    pthread_mutex_lock(&d->rlock);
    d->ready = 1;
    pthread_cond_signal(&d->rcond);
    pthread_mutex_unlock(&d->rlock);
    for (;;) {
        struct pollfd p = { vfu_get_poll_fd(d->ctx), POLLIN, 0 };

        if (vfu_attach_ctx(d->ctx) == 0) {
            break;
        }
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            fprintf(stderr, "server: attach: %s\n", strerror(errno));
            exit(2);
        }
        (void)poll(&p, 1, -1);
    }
    /* the request loop of qdev-host's main loop: the vfio-user socket and, once the client set one, the INTx
     * resamplefd (re-read after every request: only requests change it) */
    for (;;) {
        struct pollfd p[2] = { { vfu_get_poll_fd(d->ctx), POLLIN, 0 }, { vfu_irq_intx_unmask_fd(d->ctx, NULL), POLLIN, 0 } };
        bool hold;

        pthread_mutex_lock(&d->rlock);
        hold = d->hold;
        pthread_mutex_unlock(&d->rlock);
        if (hold) {
            p[1].fd = -1;
        }
        if (poll(p, p[1].fd >= 0 ? 2 : 1, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            fprintf(stderr, "server: poll: %s\n", strerror(errno));
            exit(2);
        }
        if (p[1].fd >= 0 && (p[1].revents & POLLIN)) {
            (void)vfu_irq_intx_unmask_signalled(d->ctx);
            pthread_mutex_lock(&d->rlock);
            d->resamples++;
            pthread_cond_broadcast(&d->rcond);
            pthread_mutex_unlock(&d->rlock);
        }
        if (p[0].revents) {
            r = vfu_run_ctx(d->ctx);
            if (r < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK && errno != EBUSY) {
                break;
            }
        }
    }
    d->unmask_fd_at_detach = vfu_irq_intx_unmask_fd(d->ctx, NULL);
    vfu_destroy_ctx(d->ctx);
    return NULL;
}

static void dev_raise(Dev *d, bool *intx)
{
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise(&d->line, 0, intx);
    pthread_mutex_unlock(&d->lock);
}

#include "vfu_mini_client.h"

static Dev *start_dev(int mode, const char *dir, const char *name)
{
    Dev *d = calloc(1, sizeof(*d));

    d->mode = mode;
    d->no_unmask_fd = next_no_unmask_fd;
    next_no_unmask_fd = false;
    snprintf(d->path, sizeof(d->path), "%s/%s", dir, name);
    unlink(d->path);
    pthread_mutex_init(&d->lock, NULL);
    pthread_mutex_init(&d->rlock, NULL);
    pthread_cond_init(&d->rcond, NULL);
    cur = d;
    pthread_create(&d->thread, NULL, dev_main, d);
    pthread_mutex_lock(&d->rlock);
    while (!d->ready) {
        pthread_cond_wait(&d->rcond, &d->rlock);
    }
    pthread_mutex_unlock(&d->rlock);
    vfu_mini_connect(d->path);
    return d;
}
static int stop_dev(Dev *d)        /* returns the server's INTx resamplefd once the client is gone */
{
    int fd;

    close(sock);
    sock = -1;
    pthread_join(d->thread, NULL);
    fd = d->unmask_fd_at_detach;
    unlink(d->path);
    free(d);
    cur = NULL;
    return fd;
}

static int resamples(Dev *d)
{
    int n;

    pthread_mutex_lock(&d->rlock);
    n = d->resamples;
    pthread_mutex_unlock(&d->rlock);
    return n;
}
/* The guest's EOI under KVM: KVM signals the resamplefd.  True once the server has handled a wakeup for it
 * (within 2 s). */
static bool eoi_resample(Dev *d, int rfd)
{
    struct timespec t;
    int before = resamples(d);
    bool done;

    (void)eventfd_write(rfd, 1);
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += 2;
    pthread_mutex_lock(&d->rlock);
    while (d->resamples == before && pthread_cond_timedwait(&d->rcond, &d->rlock, &t) == 0) {
    }
    done = d->resamples != before;
    pthread_mutex_unlock(&d->rlock);
    return done;
}
/* Test control: the server's loop stops (on) or resumes (off) polling the resamplefd.  On takes effect from the
 * loop iteration after one request (a config read), so a signal written afterwards stays queued. */
static void hold_resample(Dev *d, bool on)
{
    uint8_t cfg[256];

    pthread_mutex_lock(&d->rlock);
    d->hold = on;
    pthread_mutex_unlock(&d->rlock);
    if (on) {
        rd_cfg(cfg);
    }
}
#define UNMASK_FD(fd) set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_UNMASK, VFIO_IRQ_SET_DATA_EVENTFD, fd)

static bool has_msi_cap(const uint8_t *c) { return vfu_mini_has_cap(c, 0x05); }

/* ------------------------------------------------------------------------------------------------ Part B */
static void part_b_auto(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_AUTO, dir, "intx-auto.sock");
    uint8_t cfg[256];
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), em = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;

    printf("== B: irq=auto over libvfio-user\n");
    rd_cfg(cfg);
    check(cfg[0x3d] == 1 && has_msi_cap(cfg), "B1 config: INTA# (pin %u) and the MSI capability", cfg[0x3d]);
    check(vfu_irq_trigger_index(d->ctx) == -1, "B2 no trigger index before the client sets an eventfd");
    dev_raise(d, &intx);
    check(!intx && take(ei) == 0, "B3 raise with nothing enabled: dropped, as on PCI");

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "B4 SET_IRQS INTx eventfd: trigger index INTx");
    dev_raise(d, &intx);
    check(intx && take(ei) == 1, "B5 raise: ASSERT (INTx eventfd signalled once)");
    dev_raise(d, &intx);
    check(take(ei) == 0, "B6 raise while asserted: no second edge");
    check(UNMASK() == 0 && take(ei) == 1, "B7 client EOI + UNMASK, no handler read yet: re-ASSERT");
    (void)rd(0, 0x1018, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B8 handler read 0x1018, UNMASK, no raise since: line stays down");

    dev_raise(d, &intx);
    dev_raise(d, &intx);
    (void)rd(0, 0x1014, 4);
    check(take(ei) == 1 && UNMASK() == 0 && take(ei) == 0,
          "B9 two raises, handler read 0x1014 after both, UNMASK: deasserted (no spurious re-assert)");

    dev_raise(d, &intx);
    (void)rd(0, 0x1018, 4);
    dev_raise(d, &intx);                                   /* after the handler's read */
    check(take(ei) == 1 && UNMASK() == 0 && take(ei) == 1, "B10 raise after the handler's read: re-ASSERT after UNMASK (no loss)");
    (void)rd(0, 0x1018, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B11 read and UNMASK: down");

    (void)rd(0, 0x1250, 4);                               /* the mapper handler runs (RING_RD) */
    dev_raise(d, &intx);
    dev_raise(d, &intx);
    (void)rd(0, 0x1018, 4);
    check(take(ei) == 1 && UNMASK() == 0 && take(ei) == 1,
          "B12 mapper active, only the GPU read after the raises: re-ASSERT");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1250, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B13 both handlers read: down");

    check(MASK() == 0, "B14 client MASK");
    dev_raise(d, &intx);
    check(take(ei) == 0 && UNMASK() == 0 && take(ei) == 1, "B15 raise while masked: no edge; UNMASK: ASSERT");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1250, 4);
    check(UNMASK() == 0 && UNMASK() == 0 && UNMASK() == 0 && take(ei) == 0, "B16 three UNMASKs without a raise: nothing (no storm)");

    /* D-VFU-INTX-RESAMPLEFD: the KVM client's resamplefd (QEMU vfio_intx_enable_kvm; Linux vfio-pci
     * vfio_pci_set_intx_unmask: a signal on it = UNMASK, fd -1 clears it; vfio_intx_disable closes it) */
    {
        int rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rfd2 = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), e;
        uint64_t g0 = 0, g1 = 0, g2 = 0;
        int n;

        (void)vfu_irq_intx_unmask_fd(d->ctx, &g0);
        check(MASK() == 0 && UNMASK_FD(rfd) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && g1 != g0 && UNMASK() == 0,
              "B17 KVM enable order MASK, SET_IRQS(INTx, UNMASK, DATA_EVENTFD), UNMASK: the resamplefd is accepted and kept");
        e = set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_MASK, VFIO_IRQ_SET_DATA_EVENTFD, rfd2) < 0 ? errno : 0;
        n = set_irqs(VFIO_PCI_MSI_IRQ_INDEX, VFIO_IRQ_SET_ACTION_UNMASK, VFIO_IRQ_SET_DATA_EVENTFD, rfd2) < 0 ? errno : 0;
        check(e == EINVAL && n == EINVAL && vfu_irq_intx_unmask_fd(d->ctx, &g2) >= 0 && g2 == g1,
              "B18 MASK with DATA_EVENTFD and an MSI UNMASK eventfd refused (EINVAL); the INTx resamplefd unchanged");

        dev_raise(d, &intx);
        check(intx && take(ei) == 1, "R1 raise: ASSERT (the INTx eventfd, KVM raises the guest line)");
        dev_raise(d, &intx);
        check(take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 1,
              "R2 second raise held; guest EOI (resamplefd), no handler read: re-ASSERT");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0, "R3 both handlers read, EOI: line stays down");
        dev_raise(d, &intx);
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        dev_raise(d, &intx);                               /* after the handlers' reads */
        check(take(ei) == 1 && eoi_resample(d, rfd) && take(ei) == 1, "R4 raise after the handlers' reads: re-ASSERT at EOI (no loss)");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0,
              "R5 repeated EOIs without a raise: nothing (no storm)");

        /* R2 admission (audit 12:07:40Z item 2): a second live registration is EBUSY and keeps the first; an fd that
         * is not a non-blocking eventfd is EINVAL and keeps it */
        {
            int pfd[2] = { -1, -1 }, blk = eventfd(0, EFD_CLOEXEC);

            /* non-blocking (R3, audit item 2): the pipe must fail the eventfd-type check, not the O_NONBLOCK one */
            if (pipe2(pfd, O_NONBLOCK | O_CLOEXEC) != 0) {
                pfd[0] = pfd[1] = -1;
            }
            e = UNMASK_FD(rfd2) < 0 ? errno : 0;
            check(e == EBUSY && vfu_irq_intx_unmask_fd(d->ctx, &g2) >= 0 && g2 == g1,
                  "R6 a second resamplefd while one is registered: EBUSY (vfio_virqfd_enable), the first kept");
            n = (MASK() == 0 && UNMASK_FD(-1) == 0 && UNMASK() == 0) ? 0 : 1;   /* deassigned: none registered */
            e = UNMASK_FD(pfd[0]) < 0 ? errno : 0;
            n += UNMASK_FD(blk) < 0 && errno == EINVAL ? 0 : 1;
            check(n == 0 && e == EINVAL && vfu_irq_intx_unmask_fd(d->ctx, NULL) == -1,
                  "R7 a non-blocking pipe or a blocking eventfd is refused (EINVAL): nothing registered");
            check(UNMASK_FD(rfd) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && UNMASK_FD(pfd[0]) < 0 && errno == EINVAL &&
                      vfu_irq_intx_unmask_fd(d->ctx, &g2) >= 0 && g2 == g1 && eoi_resample(d, rfd),
                  "R8 an invalid fd while one is registered: EINVAL, the registration kept and still served");
            close(pfd[0]);
            close(pfd[1]);
            close(blk);
        }

        /* R3 (audit item 2): R9-R11 must not depend on R6-R8 (a build that let the pipe replace rfd would pass R11
         * with rfd unowned).  Establish the old route on rfd on its own and verify that the server serves it. */
        {
            int cbs;

            n = (MASK() == 0 && UNMASK_FD(-1) == 0 && UNMASK_FD(rfd) == 0 && UNMASK() == 0) ? 0 : 1;
            cbs = unmask_cbs(d);
            check(n == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && eoi_resample(d, rfd) && unmask_cbs(d) == cbs + 1,
                  "R24 old route established on its own before the route change: rfd registered, its EOI served (UNMASK)");
        }

        /* R2 route-only retirement (audit item 1): QEMU vfio_intx_update -> vfio_intx_disable_kvm = MASK, remove the
         * irqfd, close its own copy, userspace delivery, UNMASK; then vfio_intx_enable_kvm on the new route */
        dev_raise(d, &intx);
        dev_raise(d, &intx);
        (void)take(ei);
        hold_resample(d, true);                            /* the server does not read the resamplefd ... */
        (void)eventfd_write(rfd, 1);                       /* ... so this old-route EOI is still queued at the MASK */
        check(MASK() == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g2) == -1 && g2 != g1,
              "R9 route change: the client's MASK retires the old route's resamplefd");
        n = resamples(d);
        hold_resample(d, false);
        check(UNMASK() == 0 && take(ei) == 1, "R10 userspace delivery resumes: the client's UNMASK re-ASSERTs the held raise");
        usleep(100000);
        {
            struct pollfd q = { rfd, POLLIN, 0 };

            check(resamples(d) == n && take(ei) == 0 && poll(&q, 1, 0) == 1,
                  "R11 the EOI queued on the old route is never read after the MASK (no UNMASK from it, still pending)");
            (void)take(rfd);
        }
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        (void)UNMASK();
        check(MASK() == 0 && UNMASK_FD(rfd2) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && g1 != g2 && UNMASK() == 0,
              "R12 new route (vfio_intx_enable_kvm: MASK, new resamplefd, UNMASK): registered");
        dev_raise(d, &intx);
        dev_raise(d, &intx);
        check(take(ei) == 1 && eoi_resample(d, rfd2) && take(ei) == 1, "R13 new route rearmed: EOI on the new fd re-ASSERTs");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        (void)eoi_resample(d, rfd2);

        check(UNMASK_FD(-1) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g2) == -1 && g2 != g1,
              "R14 SET_IRQS(INTx, UNMASK, DATA_EVENTFD) without an fd deassigns it");
        dev_raise(d, &intx);
        dev_raise(d, &intx);
        check(take(ei) == 1 && UNMASK() == 0 && take(ei) == 1, "R15 deassigned: the userspace UNMASK message path still re-ASSERTs");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        (void)UNMASK();

        check(UNMASK_FD(rfd) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g2) >= 0 &&
              xfer(VFIO_USER_DEVICE_RESET, NULL, 0, NULL, 0, NULL, 0) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && g1 == g2,
              "R16 a device reset keeps the resamplefd (vfio-pci; QEMU disables INTx before a reset)");
        check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 && vfu_irq_intx_unmask_fd(d->ctx, NULL) == -1,
              "R17 full INTx disable (TRIGGER, DATA_NONE, count 0 = vfio_intx_disable) closes it");
        e = UNMASK_FD(rfd) < 0 ? errno : 0;
        check(e == EINVAL && vfu_irq_intx_unmask_fd(d->ctx, NULL) == -1,
              "R18 INTx not the trigger index: the resamplefd is refused (EINVAL, vfio-pci !is_intx)");
        check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && UNMASK_FD(rfd) == 0 &&
                  set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_TRIGGER, VFIO_IRQ_SET_DATA_EVENTFD, -1) == 0 &&
                  vfu_irq_intx_unmask_fd(d->ctx, NULL) == -1 && vfu_irq_trigger_index(d->ctx) == -1,
              "R19 trigger-fd removal (TRIGGER, DATA_EVENTFD, no fd) clears the trigger index and closes it too");
        check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
              "R20 INTx enabled again");
        close(rfd);
        close(rfd2);
    }

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 && vfu_irq_trigger_index(d->ctx) == -1 &&
          TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_MSI_IRQ,
          "B19 guest enables MSI (client disables INTx, sets the MSI eventfd): trigger index MSI");
    dev_raise(d, &intx);
    dev_raise(d, &intx);
    dev_raise(d, &intx);
    check(!intx && take(em) == 3 && take(ei) == 0, "B20 MSI preferred: three raises = three messages, no INTx");

    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1) == 0 && TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 &&
          vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ, "B21 back to INTx");
    dev_raise(d, &intx);
    check(intx && take(ei) == 1, "B22 INTx state started again (line down, unmasked): ASSERT");
    {
        int rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), cbs, r;
        uint64_t g0 = 0, g1 = 0;
        struct pollfd q = { rfd, POLLIN, 0 };

        /* R3 (audit item 1): an accepted MSI/MSI-X trigger moves ownership away from INTx while the resamplefd is
         * live (the library accepts it; stock QEMU disables INTx first).  The fd ends with the transfer, so a
         * watch still on the old fd that drains afterwards makes no INTx callback. */
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1250, 4);
        cbs = unmask_cbs(d);
        check(UNMASK_FD(rfd) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g0) >= 0 && eoi_resample(d, rfd) && unmask_cbs(d) == cbs + 1,
              "R25 resamplefd registered under INTx and served (its EOI = UNMASK callback)");
        (void)take(ei);
        hold_resample(d, true);                            /* the old watch has not run yet ... */
        (void)eventfd_write(rfd, 1);                       /* ... and an EOI is queued on it */
        check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_MSI_IRQ &&
                  vfu_irq_intx_unmask_fd(d->ctx, &g1) == -1 && g1 != g0,
              "R26 MSI trigger accepted while INTx owned the resamplefd: the fd is retired with the transfer");
        cbs = unmask_cbs(d);
        r = vfu_irq_intx_unmask_signalled(d->ctx);         /* the old watch fires now */
        check(r == 0 && unmask_cbs(d) == cbs && poll(&q, 1, 0) == 1 && take(ei) == 0,
              "R27 the old watch's drain after the transfer: nothing read, no INTx callback (EOI still pending on the client's fd)");
        hold_resample(d, false);
        (void)take(rfd);
        (void)take(em);
        (void)TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1);
        (void)TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei);

        check(UNMASK_FD(rfd) == 0 && vfu_irq_intx_unmask_fd(d->ctx, NULL) >= 0, "R22 resamplefd set before the client goes");
        close(ei);
        close(em);
        check(stop_dev(d) == -1, "R23 the lost client's resamplefd is closed (irqs_reset, synchronous reset)");
        close(rfd);
    }
}

static void part_b_modes(const char *dir)
{
    uint8_t cfg[256];
    Dev *d;
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;

    printf("== B: irq=intx and irq=msi\n");
    d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-only.sock");
    rd_cfg(cfg);
    check(cfg[0x3d] == 1 && !has_msi_cap(cfg), "B23 irq=intx config: INTA#, no MSI capability (the guest must use INTx)");
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, efd) < 0, "B24 irq=intx: the client cannot set an MSI eventfd");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd) == 0, "B25 irq=intx: INTx eventfd");
    dev_raise(d, &intx);
    check(intx && take(efd) == 1, "B26 irq=intx: ASSERT");
    stop_dev(d);

    next_no_unmask_fd = true;           /* audit item 3: a host whose plugin quiesce may complete asynchronously */
    d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-nofd.sock");
    {
        int rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), e;

        e = TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd) == 0 && UNMASK_FD(rfd) < 0 ? errno : 0;
        check(e == EINVAL && vfu_irq_intx_unmask_fd(d->ctx, NULL) == -1 && UNMASK() == 0,
              "R21 resamplefd not offered (no vfu_setup_irq_intx_unmask_fd): EINVAL, the UNMASK message path stays");
        close(rfd);
    }
    stop_dev(d);

    d = start_dev(PVG_IRQ_MODE_MSI, dir, "intx-msi.sock");
    rd_cfg(cfg);
    check(cfg[0x3d] == 0 && has_msi_cap(cfg), "B27 irq=msi (default) config: unchanged, no INTx pin, MSI capability");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd) < 0, "B28 irq=msi: no INTx eventfd");
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, efd) == 0, "B29 irq=msi: MSI eventfd");
    (void)rd(0, 0x1018, 4);
    dev_raise(d, &intx);
    dev_raise(d, &intx);
    check(!intx && take(efd) == 2, "B30 irq=msi: one message per raise, no INTx state");
    stop_dev(d);
    close(efd);
}

int main(int argc, char **argv)
{
    char dir[] = "/tmp/pvg-intx-test.XXXXXX";

    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 2;
    }
    part_a();
    part_b_auto(argc > 1 ? argv[1] : dir);
    part_b_modes(argc > 1 ? argv[1] : dir);
    rmdir(dir);
    printf("pvg_intx_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
