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
#include <syslog.h>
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
    int fail_rc;                        /* Part F boundary double: != 0 = dev_trigger returns this, under lock */
    int trigger_calls;                  /* Part M: dev_trigger calls (the host's irq_trigger service), under lock */
    int vfu_errs;                       /* Part M: libvfio-user LOG_ERR messages ("no fd for interrupt"), atomic */
} Dev;
static Dev *cur;
static bool next_no_unmask_fd;          /* the next start_dev() host does not offer the resamplefd */

static int dev_trigger(void *host, uint32_t subindex)   /* qdev-host host_irq_trigger */
{
    Dev *d = host;

    d->trigger_calls++;
    if (d->fail_rc) {
        return d->fail_rc;              /* Part F: a failing host trigger (boundary double), the eventfd untouched */
    }
    if (vfu_irq_trigger(d->ctx, subindex) < 0) {
        return errno == ENOENT ? -EINVAL : -errno;
    }
    return 0;
}
/* libvfio-user's own log at LOG_ERR, as qdev-host routes it (vfu_setup_log); counted per device */
static void dev_vfu_log(vfu_ctx_t *ctx, int level, const char *msg)
{
    Dev *d = vfu_get_private(ctx);

    (void)level;
    if (d && strstr(msg, "no fd for interrupt")) {
        __atomic_add_fetch(&d->vfu_errs, 1, __ATOMIC_RELAXED);
    }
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
    d->ctx = vfu_create_ctx(VFU_TRANS_SOCK, d->path, LIBVFIO_USER_FLAG_ATTACH_NB, d, VFU_DEV_TYPE_PCI);
    if (!d->ctx || vfu_setup_log(d->ctx, dev_vfu_log, LOG_ERR) < 0 ||
        vfu_pci_init(d->ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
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

/* ------------------------------------------------------------------------------------------------ Part F */
/* L93 (apple-virgl analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c); audit HOLD 20261206T151626Z
 * findings 1 and 2): every failed INTx trigger through the production PvgIrqLine is recorded per episode, including
 * the release of an IRQ held over a guest memory map change, and the line's level semantics are unchanged (a failed
 * ASSERT stays asserted and automasked).  Boundary double: Dev.fail_rc makes dev_trigger, the stand-in for
 * qdev-host's host_irq_trigger, return a failure instead of signalling the INTx eventfd.  The line, its INTx state
 * (pvg-intx.c) and the libvfio-user context with the client's INTx trigger index are production. */
static void f_fail(Dev *d, int rc)
{
    pthread_mutex_lock(&d->lock);
    d->fail_rc = rc;
    pthread_mutex_unlock(&d->lock);
}
static int f_raise(Dev *d)
{
    int rc;

    pthread_mutex_lock(&d->lock);
    rc = pvg_irq_line_raise(&d->line, 0, NULL);
    pthread_mutex_unlock(&d->lock);
    return rc;
}
static int f_unmask(Dev *d)       /* the client's UNMASK, as the plugin's IRQ state callback makes it */
{
    int rc;

    pthread_mutex_lock(&d->lock);
    rc = pvg_irq_line_mask(&d->line, false, true, NULL);
    pthread_mutex_unlock(&d->lock);
    return rc;
}
static int f_release(Dev *d, bool pending, bool *intx)   /* uniq-vgpu pvg_irq_release's production seam */
{
    int rc;

    pthread_mutex_lock(&d->lock);
    rc = pvg_irq_line_release_pending(&d->line, pending, intx);
    pthread_mutex_unlock(&d->lock);
    return rc;
}
static bool f_take(Dev *d, PvgIntxFail *snap)
{
    bool due;

    pthread_mutex_lock(&d->lock);
    due = pvg_irq_line_take_fail_log(&d->line, snap);
    pthread_mutex_unlock(&d->lock);
    return due;
}
static PvgIntx f_intx(Dev *d)
{
    PvgIntx x;

    pthread_mutex_lock(&d->lock);
    x = d->line.intx;
    pthread_mutex_unlock(&d->lock);
    return x;
}
static void f_reset(Dev *d)
{
    pthread_mutex_lock(&d->lock);
    pvg_irq_line_reset(&d->line);
    pthread_mutex_unlock(&d->lock);
}

static void part_f_release(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-fail-release.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rc;
    bool intx = true, due;
    PvgIntxFail f;
    PvgIntx x;

    printf("== F: failed INTx triggers (L93), boundary double = failing host trigger\n");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "F0 SET_IRQS INTx eventfd: trigger index INTx");
    rc = f_release(d, false, &intx);
    check(rc == 0 && !intx && !f_take(d, &f) && f.total == 0 && take(ei) == 0,
          "F1a release with nothing held pending: no trigger, nothing recorded");
    f_fail(d, -EBADF);
    rc = f_release(d, true, &intx);
    x = f_intx(d);
    due = f_take(d, &f);
    check(rc == -EBADF && intx && take(ei) == 0,
          "F1b a raise held over a memory map change, released through the production seam; the trigger fails: "
          "the result is returned (rc %d)", rc);
    check(f.total == 1 && f.episode == 1 && f.in_episode == 1 && f.open && f.last_path == PVG_INTX_PATH_RELEASE &&
              f.last_err == EBADF && due,
          "F1c recorded: total %llu, episode %llu, open %d, path %s, errno %d, log due %d",
          (unsigned long long)f.total, (unsigned long long)f.episode, f.open, pvg_intx_path_name(f.last_path),
          f.last_err, due);
    check(x.asserted && x.masked && x.asserts == 1 && f.last_seq == x.raise_seq && f.last_asserts == x.asserts,
          "F1d line semantics as before: asserted and masked after the failed ASSERT; seq %llu asserts %llu recorded",
          (unsigned long long)f.last_seq, (unsigned long long)f.last_asserts);
    check(!f_take(d, NULL), "F1e the due log is taken once");
    stop_dev(d);
    close(ei);
}

static void part_f_episodes(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-fail-episodes.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rc, bad_rc = 0;
    bool due_1_10 = true, due_11 = true, due;
    uint64_t ep1_seq, ep1_asserts;
    PvgIntxFail f;
    PvgIntx x;

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0, "F2 SET_IRQS INTx eventfd");
    f_fail(d, -EINVAL);
    for (int k = 1; k <= 11; k++) {
        if (k == 1) {
            rc = f_raise(d);                              /* line down: the raise ASSERTs, the trigger fails */
        } else {
            bad_rc |= f_raise(d) != 0;                    /* asserted: held */
            rc = f_unmask(d);                             /* UNMASK with that raise unacknowledged: re-ASSERT, fails */
        }
        bad_rc |= rc != -EINVAL;
        if (k <= 10) {
            due_1_10 &= f_take(d, &f);
        } else {
            due_11 = f_take(d, &f);
        }
    }
    check(!bad_rc && due_1_10 && !due_11 && f.total == 11 && f.episode == 1 && f.in_episode == 11 && f.open &&
              f.last_path == PVG_INTX_PATH_UNMASK,
          "F2a1 11 failures in one episode (raise, then UNMASK re-asserts): logs due for 1-10, not for 11 "
          "(total %llu, episode %llu, in episode %llu)", (unsigned long long)f.total, (unsigned long long)f.episode,
          (unsigned long long)f.in_episode);
    ep1_seq = f.last_seq;
    ep1_asserts = f.last_asserts;
    f_fail(d, 0);
    bad_rc = f_raise(d) != 0;                             /* held */
    rc = f_unmask(d);                                     /* re-ASSERT, the trigger succeeds */
    check(!bad_rc && rc == 0 && take(ei) == 1 && !f_take(d, &f) && !f.open && f.total == 11 && f.episode == 1,
          "F2a2 a successful INTx trigger closes the episode; history kept (total %llu)", (unsigned long long)f.total);
    rc = f_unmask(d);                                     /* no raise since: the line goes down */
    x = f_intx(d);
    check(rc == 0 && !x.asserted && !x.masked && take(ei) == 0, "F2a3 UNMASK with no raise since: line down");
    f_fail(d, -EINVAL);
    rc = f_raise(d);
    due = f_take(d, &f);
    check(rc == -EINVAL && due && f.episode == 2 && f.in_episode == 1 && f.open && f.total == 12 &&
              f.last_path == PVG_INTX_PATH_RAISE && f.last_err == EINVAL &&
              f.last_seq != ep1_seq && f.last_asserts != ep1_asserts,
          "F2a4 the next failure opens episode 2 (failure 1 of it, log due, path %s); seq/asserts %llu/%llu vs "
          "episode 1 %llu/%llu", pvg_intx_path_name(f.last_path), (unsigned long long)f.last_seq,
          (unsigned long long)f.last_asserts, (unsigned long long)ep1_seq, (unsigned long long)ep1_asserts);
    stop_dev(d);
    close(ei);
}

static void part_f_reset(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-fail-reset.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rc1, rc2, rc3;
    bool due1, due2;
    PvgIntxFail f;

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0, "F3 SET_IRQS INTx eventfd");
    f_fail(d, -EBADF);
    rc1 = f_raise(d);
    due1 = f_take(d, NULL);
    (void)f_raise(d);
    rc2 = f_unmask(d);
    due2 = f_take(d, &f);
    check(rc1 == -EBADF && rc2 == -EBADF && due1 && due2 && f.episode == 1 && f.in_episode == 2 && f.open,
          "F2b1 two failures in episode 1");
    f_reset(d);
    (void)f_take(d, &f);
    check(!f.open && f.total == 2 && f.episode == 1, "F2b2 line reset (device reset / new client): the episode is "
          "closed, history kept");
    rc3 = f_raise(d);                                     /* the client's INTx index is re-read: line down, ASSERT */
    due1 = f_take(d, &f);
    check(rc3 == -EBADF && due1 && f.episode == 2 && f.in_episode == 1 && f.open && f.total == 3 &&
              f_intx(d).asserted,
          "F2b3 a failure after the reset opens episode 2 with its log due (total %llu)", (unsigned long long)f.total);
    stop_dev(d);
    close(ei);
}

/* L93 R3 (audit HOLD 20261206T153423Z finding 1): a trigger-index change observed by the line, in either direction,
 * is a new line generation and ends the failure episode, as a line reset does.  The changes are made by the client
 * over the real libvfio-user SET_IRQS seam (the B19-B22 / R19-R20 route changes); the line observes them the way
 * uniq-vgpu's raise and IRQ-state entries do (pvg_irq_line_is_intx).  Boundary double: Dev.fail_rc as above. */
static bool f_observe(Dev *d)
{
    bool changed;

    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_is_intx(&d->line, &changed);
    pthread_mutex_unlock(&d->lock);
    return changed;
}
static PvgIrqLine f_line(Dev *d, char *rep, size_t len)   /* a snapshot and its production report tokens */
{
    PvgIrqLine l;

    pthread_mutex_lock(&d->lock);
    l = d->line;
    pthread_mutex_unlock(&d->lock);
    pvg_irq_line_report(&l, rep, len);
    return l;
}
static bool f_has(const char *rep, const char *fmt, ...)   /* rep has the token " <fmt>" ending at a space or end */
{
    char want[128];
    const char *p;
    size_t n;
    va_list ap;

    want[0] = ' ';
    va_start(ap, fmt);
    vsnprintf(want + 1, sizeof(want) - 1, fmt, ap);
    va_end(ap);
    n = strlen(want);
    for (p = rep; (p = strstr(p, want)) != NULL; p++) {
        if (p[n] == ' ' || p[n] == 0) {
            return true;
        }
    }
    return !strncmp(rep, want + 1, n - 1) && (rep[n - 1] == ' ' || rep[n - 1] == 0);
}

static void part_f_route(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_AUTO, dir, "intx-fail-route.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), em = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rc, bad = 0, ntok = 0;
    bool due_all = true, changed, due, intx_only = true;
    unsigned long long g0;
    char rep[512], tmp[512];
    PvgIntxFail f;
    PvgIrqLine l;

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "F3a irq=auto, SET_IRQS INTx eventfd: trigger index INTx");
    f_fail(d, -EINVAL);
    for (int k = 1; k <= 10; k++) {
        if (k > 1) {
            bad |= f_raise(d) != 0;                       /* asserted: held */
        }
        rc = k == 1 ? f_raise(d) : f_unmask(d);           /* ASSERT / re-ASSERT, the trigger fails */
        bad |= rc != -EINVAL;
        due_all &= f_take(d, &f);
    }
    l = f_line(d, rep, sizeof(rep));
    g0 = (unsigned long long)l.gen;
    check(!bad && due_all && f.total == 10 && f.episode == 1 && f.in_episode == 10 && f.open && f.last_gen == l.gen,
          "F3b 10 failures in one open episode, logs due for all (generation %llu)", g0);

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 && vfu_irq_trigger_index(d->ctx) == -1, "F3c0 client disables INTx");
    changed = f_observe(d);
    l = f_line(d, rep, sizeof(rep));
    check(changed && l.gen == g0 + 1 && !l.fail.open && l.fail.total == 10 && l.fail.episode == 1 &&
              !strcmp(pvg_irq_line_route_name(&l), "none") && f_has(rep, "intx_trigger_index=none") &&
              f_has(rep, "intx_fail_open=0") && f_has(rep, "intx_line_gen=%llu", g0 + 1),
          "F3c INTx disabled, observed: route none, episode closed, history kept, generation +1; the retained INTx "
          "state is qualified by the route: %s", rep);

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "F3d0 client enables INTx again");
    changed = f_observe(d);
    l = f_line(d, rep, sizeof(rep));
    check(changed && l.gen == g0 + 2 && !l.fail.open && !l.intx.asserted && !l.intx.masked && l.intx.raise_seq == 0 &&
              f_has(rep, "intx_trigger_index=intx"),
          "F3d INTx enabled again, observed: INTx state restarted (line down, unmasked, seq 0), generation +2 in all");

    rc = f_raise(d);
    due = f_take(d, &f);
    l = f_line(d, rep, sizeof(rep));
    check(rc == -EINVAL && due && f.episode == 2 && f.in_episode == 1 && f.open && f.total == 11 &&
              f.last_gen == l.gen && l.gen >= g0 + 2 && f.last_seq == 1 && f.last_asserts == 1 && l.intx.asserted &&
              f_has(rep, "intx_fail_episode=2") && f_has(rep, "intx_fail_in_episode=1") &&
              f_has(rep, "intx_trigger_index=intx") && f_has(rep, "intx_line_gen=%llu", (unsigned long long)l.gen) &&
              f_has(rep, "intx_fail_last_gen=%llu", (unsigned long long)l.gen),
          "F3e the first assert after the re-enable fails: a new episode (2), failure 1 of it, log due, "
          "last_gen == line gen %llu (failures 1-10 in %llu): %s", (unsigned long long)l.gen, g0, rep);

    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 && TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0 &&
              vfu_irq_trigger_index(d->ctx) == VFU_DEV_MSI_IRQ,
          "F3f0 client selects MSI (INTx disabled, MSI eventfd)");
    changed = f_observe(d);
    l = f_line(d, rep, sizeof(rep));
    check(changed && l.gen == g0 + 3 && !l.fail.open && l.fail.episode == 2 && f_has(rep, "intx_trigger_index=msi") &&
              f_has(rep, "intx_fail_open=0"),
          "F3f MSI selected, observed: route msi, episode 2 closed, generation +1");

    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1) == 0 && TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 &&
              vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "F3g0 client back to INTx");
    rc = f_raise(d);                                      /* the raise itself observes the change, then ASSERTs */
    due = f_take(d, &f);
    l = f_line(d, rep, sizeof(rep));
    check(rc == -EINVAL && due && f.episode == 3 && f.in_episode == 1 && f.open && f.total == 12 && l.gen == g0 + 4 &&
              f.last_gen == l.gen && f_has(rep, "intx_trigger_index=intx"),
          "F3g back to INTx, observed by the raise; its assert fails: episode 3, failure 1, log due, last_gen %llu",
          (unsigned long long)f.last_gen);

    snprintf(tmp, sizeof(tmp), "%s", rep);
    for (char *save = NULL, *t = strtok_r(tmp, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        ntok++;
        intx_only &= !strncmp(t, "intx_", 5) && strchr(t, '=') != NULL;
    }
    check(ntok == 13 && intx_only && !strchr(rep, '\'') && f_has(rep, "intx_fail_last_errno=%d", EINVAL) &&
              f_has(rep, "intx_fail_last_path=raise") && f_has(rep, "intx_asserted=1") && f_has(rep, "intx_masked=1"),
          "F3h the report tokens: 13 intx_* key=value tokens, no quote (%d tokens)", ntok);
    stop_dev(d);
    close(ei);
    close(em);
}

/* ------------------------------------------------------------------------------------------------ Part M */
/* D-PVG-MSI-DISABLED-RAISE.  Reference contract: QEMU hw/display/apple-gfx-pci.m apple_gfx_pci_raise_interrupt (the
 * PVG PCI device's host implementation): `if (msi_enabled(dev)) msi_notify(dev, vector);` and nothing otherwise - no
 * signal, no error, no later replay; the device is MSI-only (no INTx pin, no per-vector mask, so no pending bits).
 * PCI LB 3.0 6.8.1.3: with MSI Enable = 0 the function does not signal through MSI.  The vfio-user client's MSI
 * enable is its SET_IRQS(MSI, TRIGGER, DATA_EVENTFD) (QEMU vfio_msi_enable), its disable SET_IRQS(MSI, TRIGGER,
 * DATA_NONE, count 0) (vfio_msi_disable); libvfio-user's vfu_irq_trigger_index() is then MSI / -1.
 * The stock guest raises such interrupts routinely: the firmware phase never enables MSI, and
 * AppleParavirtAccelerator::start (25C56 x86_64 0x1ee2) enables it (setupInterrupts 0x2058) only after its kernel
 * task's root commands.  Expected for irq=msi: a raise while MSI is disabled is not signalled (return 1), does not
 * call the host trigger, logs no libvfio-user error and is counted as irq_msi_disabled_raises (report token); with
 * MSI enabled every raise is one message; a host trigger failing while MSI is enabled stays a failure.  irq=auto
 * (the arm64 INTx path) is out of scope and unchanged: pinned by M9. */
static long long m_tok(Dev *d, const char *key)     /* the report token's value, or -1 when absent */
{
    char rep[512];
    const char *p;
    PvgIrqLine l;

    pthread_mutex_lock(&d->lock);
    l = d->line;
    pthread_mutex_unlock(&d->lock);
    pvg_irq_line_irq_report(&l, rep, sizeof(rep));
    p = strstr(rep, key);
    return p ? strtoll(p + strlen(key), NULL, 10) : -1;
}
static int m_calls(Dev *d)
{
    int n;

    pthread_mutex_lock(&d->lock);
    n = d->trigger_calls;
    pthread_mutex_unlock(&d->lock);
    return n;
}
static int m_errs(Dev *d) { return __atomic_load_n(&d->vfu_errs, __ATOMIC_RELAXED); }

static void part_m_msi_disabled(const char *dir)
{
    static const char tok[] = "irq_msi_disabled_raises=";
    int em = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rc1, rc2, rc3, c0;
    Dev *d;

    printf("== M: irq=msi raise while the client has MSI disabled (D-PVG-MSI-DISABLED-RAISE)\n");
    d = start_dev(PVG_IRQ_MODE_MSI, dir, "msi-disabled.sock");
    check(vfu_irq_trigger_index(d->ctx) == -1 && m_tok(d, tok) == 0,
          "M1 irq=msi before the guest enables MSI: no trigger index; the report counts irq_msi_disabled_raises=0 (%lld)",
          m_tok(d, tok));
    rc1 = f_raise(d);
    check(rc1 == 1 && m_calls(d) == 0 && m_errs(d) == 0 && take(em) == 0 && m_tok(d, tok) == 1,
          "M2 raise with MSI disabled: not signalled (rc %d, want 1), host trigger not called (%d calls), no "
          "libvfio-user error (%d), counted (%lld)", rc1, m_calls(d), m_errs(d), m_tok(d, tok));
    rc1 = f_raise(d);
    rc2 = f_raise(d);
    check(rc1 == 1 && rc2 == 1 && m_calls(d) == 0 && m_errs(d) == 0 && m_tok(d, tok) == 3,
          "M3 two more: still not signalled, count 3 (%lld), no trigger call, no error", m_tok(d, tok));
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0 && vfu_irq_trigger_index(d->ctx) == VFU_DEV_MSI_IRQ,
          "M4 guest enables MSI: SET_IRQS(MSI, eventfd), trigger index MSI");
    rc1 = f_raise(d);
    rc2 = f_raise(d);
    check(rc1 == 0 && rc2 == 0 && take(em) == 2 && m_calls(d) == 2 && m_tok(d, tok) == 3 && m_errs(d) == 0,
          "M5 MSI enabled: one message per raise (2), the count unchanged (%lld)", m_tok(d, tok));
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1) == 0 && vfu_irq_trigger_index(d->ctx) == -1,
          "M6 guest disables MSI: SET_IRQS(MSI, DATA_NONE), no trigger index");
    c0 = m_calls(d);
    rc1 = f_raise(d);
    check(rc1 == 1 && m_calls(d) == c0 && take(em) == 0 && m_errs(d) == 0 && m_tok(d, tok) == 4,
          "M7 raise after the disable: not signalled, no trigger call, no error, count 4 (%lld)", m_tok(d, tok));
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0, "M8a guest enables MSI again");
    f_fail(d, -EIO);
    rc3 = f_raise(d);
    f_fail(d, 0);
    rc1 = f_raise(d);
    check(rc3 == -EIO && rc1 == 0 && take(em) == 1 && m_tok(d, tok) == 4,
          "M8 MSI enabled, the host trigger fails: the failure is returned (rc %d), not counted as MSI-disabled; the "
          "next raise is a message", rc3);
    stop_dev(d);

    d = start_dev(PVG_IRQ_MODE_AUTO, dir, "msi-disabled-auto.sock");
    rc1 = f_raise(d);
    check(rc1 == -EINVAL && m_calls(d) == 1 && m_tok(d, tok) == 0,
          "M9 irq=auto (arm64 INTx path, out of scope) with nothing enabled: unchanged - the host trigger is called and "
          "its failure returned (rc %d, %d calls), not counted as MSI-disabled", rc1, m_calls(d));
    stop_dev(d);
    close(em);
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
    part_f_release(argc > 1 ? argv[1] : dir);
    part_f_episodes(argc > 1 ? argv[1] : dir);
    part_f_reset(argc > 1 ? argv[1] : dir);
    part_f_route(argc > 1 ? argv[1] : dir);
    part_m_msi_disabled(argc > 1 ? argv[1] : dir);
    rmdir(dir);
    printf("pvg_intx_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
