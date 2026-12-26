/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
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
#include <inttypes.h>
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
    check(pvg_intx_raise(&x) && x.asserts == 1 && x.held == 1 && x.redrives == 1 && x.asserted && x.masked,
          "A2 raise while asserted: re-drive (signal again; no new assert, held, the line state unchanged; "
          "D-INTX-EXTERNAL-LEVEL-OVERWRITE A)");
    check(pvg_intx_set_mask(&x, false), "A3 UNMASK with a raise after the assertion and no source acknowledged: re-assert");
    check(pvg_intx_set_mask(&x, false), "A4 UNMASK with the asserted raise still unacknowledged: re-asserts (the level stays pending until the handler reads its cause)");
    check(pvg_intx_set_mask(&x, false), "A5 UNMASK again, the cause still unread: re-asserts again (level still pending)");
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);                /* the handler finally reads the cause (0x1018) */
    check(!pvg_intx_set_mask(&x, false), "A5b once the handler has read the cause: deasserted (the re-assert is bounded by the guest reading, no infinite storm)");

    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);                /* the GPU ISR reads 0x1018 ... */
    pvg_intx_ack(&x, PVG_INTX_ACK_DISPLAY);               /* ... and 0x1014, every pass, after both raises */
    {
        bool again = pvg_intx_set_mask(&x, false);
        check(!again && x.suppressed == 1,
              "A6 UNMASK after the GPU handler read every cause: deasserted (suppressed %llu)", (unsigned long long)x.suppressed);
    }

    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);
    (void)pvg_intx_raise(&x);                             /* raise after the handler's 0x1018 read: its stamp cause is unread */
    check(pvg_intx_set_mask(&x, false), "A7 raise after the handler's read: re-assert (no loss)");

    pvg_intx_reset(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_MAPPER);                /* the mapper read RING_RD once (a monotonic counter, not a read-and-clear cause) */
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);                /* the GPU read 0x1018 ... */
    pvg_intx_ack(&x, PVG_INTX_ACK_DISPLAY);               /* ... and 0x1014 after the raises */
    check(!pvg_intx_set_mask(&x, false), "A8 a stale mapper ack does not replay a serviced GPU interrupt: deasserted (the mapper's level is the B'' peek, not this read-and-clear level; see XS1)");
    (void)pvg_intx_raise(&x);                             /* a fresh raise, GPU cause unread */
    check(pvg_intx_set_mask(&x, false), "A9 a later raise with the GPU cause unread: re-asserts");
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);
    pvg_intx_ack(&x, PVG_INTX_ACK_DISPLAY);
    check(!pvg_intx_set_mask(&x, false), "A9b the GPU cause read: deasserted (no storm)");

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

    check(pvg_intx_ack_source(0x1014) == PVG_INTX_ACK_DISPLAY && pvg_intx_ack_source(0x1018) == PVG_INTX_ACK_STAMPS &&
          pvg_intx_ack_source(0x1250) == PVG_INTX_ACK_MAPPER && pvg_intx_ack_source(0x1254) < 0 &&
          pvg_intx_ack_source(0x1020) < 0 && pvg_intx_ack_source(0x1230) < 0,
          "A15 ack registers: 0x1014 DISPLAY, 0x1018 STAMPS (distinct GPU causes), 0x1250 mapper, nothing else (0x1254, KICK 0x1020, RING_BASE 0x1230)");
}

/* ------------------------------------------------------------------------------------------------ server */
typedef struct Dev Dev;
struct Dev {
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
    /* Part X (D-ARM64-WAKE-WS-HANG B''): boundary double of QMetal's IOSurface mapper RING_RD (qmu_iosurface_mapper
     * Mapper::mmio_read REG_RING_RD = ring_rd_counter_, advanced before each per-command raise_irq) */
    uint64_t ring_rd;                   /* the device's RING_RD, atomic */
    bool ring_unserved;                 /* the device cannot serve a read (stopped): the sample is invalid, atomic */
    bool ring_mapped;                   /* QMetal Mapper::mmio_write(REG_RING_RD) ignores stores while a ring is mapped */
    bool bar_refused;                   /* the plugin refuses qword BAR accesses (pvg_mmio_admit: device stopped):
                                         * reads return all ones, writes are dropped, atomic */
    void (*sample_hook)(Dev *);         /* test control: runs between the RING_RD sample and the decision */
};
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
/* The plugin's INTx state callback (uniq-vgpu.c pvg_intx_state_cb): the mapper's RING_RD is sampled outside the
 * lock between pvg_irq_line_mapper_sample_begin() and the decision, as the plugin does (B''). */
static void dev_state_cb(vfu_ctx_t *ctx, uint32_t start, uint32_t count, bool mask)
{
    PvgMapperSample smp;
    bool due;

    (void)ctx; (void)start; (void)count;
    pthread_mutex_lock(&cur->lock);
    due = pvg_irq_line_mapper_sample_begin(&cur->line, mask, &smp);
    pthread_mutex_unlock(&cur->lock);
    if (due) {
        smp.valid = !__atomic_load_n(&cur->ring_unserved, __ATOMIC_ACQUIRE);
        smp.ring_rd = __atomic_load_n(&cur->ring_rd, __ATOMIC_ACQUIRE);
        if (cur->sample_hook) {
            cur->sample_hook(cur);
        }
    }
    pthread_mutex_lock(&cur->lock);
    (void)pvg_irq_line_mask_sampled(&cur->line, mask, true, NULL, due ? &smp : NULL);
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
/* The plugin's BAR0 callback (uniq-vgpu.c pvg_bar0_access) for the INTx hooks: a 4-byte read is an acknowledgement
 * (recorded before it is served); an 8-byte access in the mapper window (0x1230..0x1267, D-ARM64-MAPPER-64) is one
 * 64-bit register access with no acknowledgement hook, as in the plugin.  RING_RD (0x1250) accesses are reported
 * after their terminal (B''): a qword read with served/refused, a qword write with admitted and, for a zero store,
 * the glue's readback; a 4-byte access as partial.  Reads return 0, except RING_RD = ring_rd (a refused qword read:
 * all ones).  A qword RING_RD write stores only when admitted and no ring is mapped (QMetal Mapper::mmio_write). */
static ssize_t dev_bar0(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    bool qword = count == 8 && (uint64_t)off >= 0x1230 && (uint64_t)off + 8 <= 0x1268;
    bool refused = qword && __atomic_load_n(&cur->bar_refused, __ATOMIC_ACQUIRE);
    uint64_t v = 0;

    (void)ctx;
    if (!is_write) {
        if (!qword) {
            pthread_mutex_lock(&cur->lock);
            pvg_irq_line_bar0_read(&cur->line, (uint32_t)off);
            pthread_mutex_unlock(&cur->lock);
        }
        if ((uint32_t)off == 0x1250) {
            v = refused ? ~0ull : __atomic_load_n(&cur->ring_rd, __ATOMIC_ACQUIRE);
        }
        memset(buf, 0, count);
        memcpy(buf, &v, count < 8 ? count : 8);
    } else {
        memcpy(&v, buf, count < 8 ? count : 8);
        if (qword && !refused && (uint32_t)off == 0x1250 && !__atomic_load_n(&cur->ring_mapped, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&cur->ring_rd, v, __ATOMIC_RELEASE);
        }
    }
    if ((uint32_t)off == 0x1250) {
        uint64_t rb = 0;
        bool rbv = false;

        if (qword && is_write && !refused && v == 0) {      /* the glue's readback of a zero store */
            rbv = !__atomic_load_n(&cur->ring_unserved, __ATOMIC_ACQUIRE);
            rb = __atomic_load_n(&cur->ring_rd, __ATOMIC_ACQUIRE);
        }
        pthread_mutex_lock(&cur->lock);
        if (!qword) {
            pvg_irq_line_mapper_partial(&cur->line);
        } else if (is_write) {
            pvg_irq_line_mapper_store(&cur->line, !refused, v, rbv, rb);
        } else {
            pvg_irq_line_mapper_load(&cur->line, !refused, v);
        }
        pthread_mutex_unlock(&cur->lock);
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

static void dev_raise(Dev *d, bool *intx)              /* the GPU's .raise_irq (vector 0 GPU causes) */
{
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise(&d->line, 0, intx);
    pthread_mutex_unlock(&d->lock);
}

static void dev_raise_mapper(Dev *d, bool *intx)       /* the IOSurface mapper's .iosfc_raise_irq (distinct cause) */
{
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise_cause(&d->line, 0, intx, false);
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
static PvgIrqLine x_line(Dev *d);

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
    check(take(ei) == 1 && x_line(d).intx.asserts == 1 && x_line(d).intx.redrives == 1,
          "B6 raise while asserted: re-drive (the eventfd signalled again, no new assert; D-INTX-EXTERNAL-LEVEL-"
          "OVERWRITE A)");
    check(UNMASK() == 0 && take(ei) == 1, "B7 client EOI + UNMASK, no handler read yet: re-ASSERT");
    (void)rd(0, 0x1018, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B8 handler read 0x1018, UNMASK, no raise since: line stays down");

    dev_raise(d, &intx);
    dev_raise(d, &intx);
    (void)rd(0, 0x1014, 4);
    (void)rd(0, 0x1018, 4);                                /* the GPU ISR reads BOTH 0x1014 and 0x1018 every pass */
    check(take(ei) == 2 && UNMASK() == 0 && take(ei) == 0,
          "B9 two raises (ASSERT + re-drive), handler read 0x1014 and 0x1018 after both, UNMASK: deasserted (no "
          "spurious re-assert)");

    dev_raise(d, &intx);
    (void)rd(0, 0x1018, 4);
    dev_raise(d, &intx);                                   /* after the handler's read */
    check(take(ei) == 2 && UNMASK() == 0 && take(ei) == 1, "B10 raise after the handler's read (a re-drive while "
          "asserted): re-ASSERT after UNMASK (no loss)");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B11 read and UNMASK: down");

    (void)rd(0, 0x1250, 4);                               /* the mapper handler runs (RING_RD) */
    dev_raise(d, &intx);
    dev_raise(d, &intx);
    (void)rd(0, 0x1018, 4);
    check(take(ei) == 2 && UNMASK() == 0 && take(ei) == 1,
          "B12 mapper active, only the GPU read after the raises (ASSERT + re-drive): re-ASSERT");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);                                /* the GPU ISR reads both status registers */
    (void)rd(0, 0x1250, 4);
    check(UNMASK() == 0 && take(ei) == 0, "B13 both handlers read (0x1018, 0x1014, mapper): down");

    check(MASK() == 0, "B14 client MASK");
    dev_raise(d, &intx);
    check(take(ei) == 0 && UNMASK() == 0 && take(ei) == 1, "B15 raise while masked: no edge; UNMASK: ASSERT");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);                                /* the GPU ISR reads both status registers */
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
        check(take(ei) == 1 && eoi_resample(d, rfd) && take(ei) == 1,
              "R2 second raise held and re-driven (one signal, no new assert); guest EOI (resamplefd), no handler "
              "read: re-ASSERT");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);                            /* the GPU ISR reads both status registers */
        (void)rd(0, 0x1250, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0, "R3 both handlers read, EOI: line stays down");
        dev_raise(d, &intx);
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);
        (void)rd(0, 0x1250, 4);
        dev_raise(d, &intx);                               /* after the handlers' reads */
        check(take(ei) == 2 && eoi_resample(d, rfd) && take(ei) == 1, "R4 raise after the handlers' reads (a "
              "re-drive while asserted): re-ASSERT at EOI (no loss)");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);                            /* the GPU ISR reads both status registers */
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
        /* D-INTX-EXTERNAL-LEVEL-OVERWRITE R2 (ruling 20261221T162658Z item 1): between this MASK and the route
         * operation the vendored libvfio-user keeps the old trigger fd installed (QEMU still owns the old irqfd).  A
         * raise on the asserted line must not write it: the cause is held for the UNMASK. */
        dev_raise(d, &intx);
        check(take(ei) == 0 && x_line(d).intx.asserted,
              "R9b a raise after the client's MASK, the line asserted: no trigger write before the UNMASK (held)");
        n = resamples(d);
        hold_resample(d, false);
        check(UNMASK() == 0 && take(ei) == 1, "R10 userspace delivery resumes: the client's UNMASK re-ASSERTs the held "
              "raises (R9b's included)");
        usleep(100000);
        {
            struct pollfd q = { rfd, POLLIN, 0 };

            check(resamples(d) == n && take(ei) == 0 && poll(&q, 1, 0) == 1,
                  "R11 the EOI queued on the old route is never read after the MASK (no UNMASK from it, still pending)");
            (void)take(rfd);
        }
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);
        (void)rd(0, 0x1250, 4);
        (void)UNMASK();
        check(MASK() == 0 && UNMASK_FD(rfd2) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g1) >= 0 && g1 != g2 && UNMASK() == 0,
              "R12 new route (vfio_intx_enable_kvm: MASK, new resamplefd, UNMASK): registered");
        dev_raise(d, &intx);
        dev_raise(d, &intx);
        check(take(ei) == 2 && eoi_resample(d, rfd2) && take(ei) == 1, "R13 new route rearmed (ASSERT + re-drive): "
              "EOI on the new fd re-ASSERTs");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);
        (void)rd(0, 0x1250, 4);
        (void)eoi_resample(d, rfd2);

        check(UNMASK_FD(-1) == 0 && vfu_irq_intx_unmask_fd(d->ctx, &g2) == -1 && g2 != g1,
              "R14 SET_IRQS(INTx, UNMASK, DATA_EVENTFD) without an fd deassigns it");
        dev_raise(d, &intx);
        dev_raise(d, &intx);
        check(take(ei) == 2 && UNMASK() == 0 && take(ei) == 1, "R15 deassigned (ASSERT + re-drive): the userspace "
              "UNMASK message path still re-ASSERTs");
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);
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

        /* L155 B2 reference-contract tests on the production resamplefd entry (R19, in-kernel KVM irqfd+resamplefd).
         * The KVM resampler delivers the guest EOI as an UNMASK, typically BEFORE the handler's 0x1018 read.  Oracle:
         * Linux vfio-pci vfio_pci_intx_unmask_handler (re-send iff still pending at unmask) and PCI level INTx#; not
         * derived from pvg-intx.  R20 reset the INTx state (disable/re-enable), so the line is down and unacked. */
        check(MASK() == 0 && UNMASK_FD(rfd) == 0 && UNMASK() == 0, "R28.0 resamplefd re-armed, line down");
        dev_raise(d, &intx);
        check(take(ei) == 1, "R28 raise: ASSERT");
        check(eoi_resample(d, rfd) && take(ei) == 1,
              "R28 EOI via the resamplefd BEFORE any 0x1018 read: re-ASSERT (the cause is unread; RED on origin/main, GREEN on the fix)");
        (void)rd(0, 0x1018, 4);                            /* the GPU ISR reads its status (both registers) */
        (void)rd(0, 0x1014, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0, "R28 the handler read its status, EOI: line stays down");

        /* R29 (R19 gap-1): one stamp serviced, then a new stamp; reading 0x1014 (not 0x1018) does not acknowledge the
         * new STAMPS cause, so the EOI re-asserts.  The device-path analogue of D1. */
        dev_raise(d, &intx);                               /* R1 */
        (void)take(ei);
        (void)rd(0, 0x1018, 4);                            /* the handler reads 0x1018 (ack R1's STAMPS) and 0x1014 */
        (void)rd(0, 0x1014, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0, "R29.0 R1 serviced, EOI: down");
        dev_raise(d, &intx);                               /* R2: a new stamp */
        check(take(ei) == 1, "R29 raise2 (a new stamp): ASSERT");
        (void)rd(0, 0x1014, 4);                            /* the handler reads 0x1014 and 0x102c, NOT 0x1018 */
        (void)rd(0, 0x102c, 4);
        check(eoi_resample(d, rfd) && take(ei) == 1,
              "R29 (gap-1) 0x1014 does not acknowledge the unread 0x1018 STAMPS: re-ASSERT (RED on origin/main, GREEN on the fix)");
        (void)rd(0, 0x1018, 4);                            /* finally reads 0x1018 */
        check(eoi_resample(d, rfd) && take(ei) == 0, "R29 0x1018 read, EOI: down");

        /* R30 (bounded, no storm beyond reference): one re-assert per early EOI until the handler reads, never more. */
        dev_raise(d, &intx);
        check(take(ei) == 1, "R30 raise: ASSERT");
        {
            int reasserts = 0;

            for (int i = 0; i < 3; ++i) {                  /* three early EOIs before the handler reads */
                (void)eoi_resample(d, rfd);
                reasserts += (int)take(ei);
            }
            check(reasserts == 3, "R30 three early EOIs before the read: exactly three re-ASSERTs (one per EOI, never more): %d",
                  reasserts);
        }
        (void)rd(0, 0x1018, 4);                            /* the handler reads its status */
        (void)rd(0, 0x1014, 4);
        check(eoi_resample(d, rfd) && take(ei) == 0, "R30 after the read, EOI: down");
        check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0,
              "R30 repeated EOIs after the read: nothing (no storm)");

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
        (void)rd(0, 0x1014, 4);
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
        /* D-INTX-EXTERNAL-LEVEL-OVERWRITE A: a raise while asserted is itself a trigger (a re-drive, see F2a5), so the
         * loop no longer interleaves one; the asserted raise stays unacknowledged, which makes each UNMASK re-assert */
        if (k == 1) {
            rc = f_raise(d);                              /* line down: the raise ASSERTs, the trigger fails */
        } else {
            rc = f_unmask(d);                             /* UNMASK with the raise unacknowledged: re-ASSERT, fails */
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
    bad_rc = f_raise(d) != 0;                             /* held and re-driven: the trigger succeeds */
    rc = f_unmask(d);                                     /* re-ASSERT, the trigger succeeds */
    check(!bad_rc && rc == 0 && take(ei) == 2 && !f_take(d, &f) && !f.open && f.total == 11 && f.episode == 1,
          "F2a2 a successful INTx trigger (re-drive, then re-ASSERT) closes the episode; history kept (total %llu)",
          (unsigned long long)f.total);
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR reads both status registers: the raise is acked */
    (void)rd(0, 0x1014, 4);
    rc = f_unmask(d);                                     /* the cause read, no raise since: the line goes down */
    x = f_intx(d);
    check(rc == 0 && !x.asserted && !x.masked && take(ei) == 0, "F2a3 cause read, UNMASK with no raise since: line down");
    f_fail(d, -EINVAL);
    rc = f_raise(d);
    due = f_take(d, &f);
    check(rc == -EINVAL && due && f.episode == 2 && f.in_episode == 1 && f.open && f.total == 12 &&
              f.last_path == PVG_INTX_PATH_RAISE && f.last_err == EINVAL &&
              f.last_seq != ep1_seq && f.last_asserts != ep1_asserts,
          "F2a4 the next failure opens episode 2 (failure 1 of it, log due, path %s); seq/asserts %llu/%llu vs "
          "episode 1 %llu/%llu", pvg_intx_path_name(f.last_path), (unsigned long long)f.last_seq,
          (unsigned long long)f.last_asserts, (unsigned long long)ep1_seq, (unsigned long long)ep1_asserts);
    x = f_intx(d);
    rc = f_raise(d);                                      /* asserted (the failed ASSERT): a re-drive, it fails too */
    due = f_take(d, &f);
    check(rc == -EINVAL && due && f.episode == 2 && f.in_episode == 2 && f.total == 13 &&
              f.last_path == PVG_INTX_PATH_RAISE && f_intx(d).asserts == x.asserts && f_intx(d).redrives == x.redrives + 1,
          "F2a5 a failed re-drive (D-INTX-EXTERNAL-LEVEL-OVERWRITE A) is recorded as an INTx trigger failure on the raise "
          "path, no new assert (total %llu, in episode %llu)", (unsigned long long)f.total,
          (unsigned long long)f.in_episode);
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
    rc2 = f_unmask(d);                                    /* the asserted raise unacknowledged: re-ASSERT (no held
                                                           * raise interleaved: under A it would be a trigger itself) */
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
        /* no held raise interleaved (D-INTX-EXTERNAL-LEVEL-OVERWRITE A: it would be a re-drive trigger itself); the
         * asserted raise stays unacknowledged, so each UNMASK re-asserts */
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

/* ------------------------------------------------------------------------------------------------ Part X
 * D-ARM64-WAKE-WS-HANG B'' (apple-virgl analysis/20261210-D-ARM64-WAKE-WS-HANG-RECURRENCE-1.md, Addenda B/F/G):
 * the IOSurface mapper's completion condition at UNMASK.  Reference: the stock mapper consumes a completion only in
 * IOSurfaceParavirtMapperDevice::device_interrupt_gated (AppleParavirtIOSurface 25G83 arm64e @0xfffffe0008500740,
 * run by its IOInterruptEventSource action block @0xfffffe0008500734 on every dispatch): one 64-bit load of RING_RD
 * (its register page +0x1020 = BAR0 0x1250), "return unless above this+0x150", then this+0x150 = RING_RD.  The
 * bring-up stores RING_WR = RING_RD = 0 with 64-bit stores.  QMetal advances RING_RD before each per-command
 * raise_irq (qmu_iosurface_mapper.cpp run_ring) and serves the read without side effects (Mapper::mmio_read).
 * C3b: a completion whose fire the guest consumed with no handler (AppleARMGIC 25G83 handleInterrupt
 * @0xfffffe0007ebc040 on a soft-disabled vector: disableVectorHard + EOI) is unread at that EOI.
 * Boundary doubles here: the QMetal RING_RD register (Dev.ring_rd), the plugin's BAR0/state-callback glue
 * (dev_bar0/dev_state_cb, mirroring uniq-vgpu.c), the client (vfu_mini_client; KVM's EOI = a resamplefd signal;
 * QEMU's userspace EOI = UNMASK after the access).  No QEMU, KVM, guest or GPU. */
static uint64_t rd64(uint64_t off)                   /* one 8-byte BAR0 read (the stock mapper's 64-bit load) */
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 8];
    struct vfio_user_region_access *a = (void *)buf;
    uint64_t v = 0;

    a->offset = off;
    a->region = VFU_PCI_DEV_BAR0_REGION_IDX;
    a->count = 8;
    if (xfer(VFIO_USER_REGION_READ, buf, sizeof(*a), NULL, 0, buf, sizeof(buf)) < 0) {
        fprintf(stderr, "client: read64: %s\n", strerror(errno));
        exit(2);
    }
    memcpy(&v, a->data, 8);
    return v;
}
static void wr64(uint64_t off, uint64_t v)          /* one 8-byte BAR0 write (the stock mapper's 64-bit store) */
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 8];
    struct vfio_user_region_access *a = (void *)buf;

    a->offset = off;
    a->region = VFU_PCI_DEV_BAR0_REGION_IDX;
    a->count = 8;
    memcpy(a->data, &v, 8);
    if (xfer(VFIO_USER_REGION_WRITE, buf, sizeof(buf), NULL, 0, buf, sizeof(*a)) < 0) {
        fprintf(stderr, "client: write64: %s\n", strerror(errno));
        exit(2);
    }
}
static PvgIrqLine x_line(Dev *d)
{
    PvgIrqLine l;

    pthread_mutex_lock(&d->lock);
    l = d->line;
    pthread_mutex_unlock(&d->lock);
    return l;
}
static void x_complete(Dev *d)                       /* QMetal run_ring: RING_RD += 1, then iosfc_raise_irq (mapper) */
{
    bool intx = false;

    __atomic_add_fetch(&d->ring_rd, 1, __ATOMIC_ACQ_REL);
    dev_raise_mapper(d, &intx);
}
/* X7, the ordering the plugin's dispatcher admits (12-11 ruling condition 2): BAR requests, the mapper doorbell (whose
 * completions QMetal drains in-line, qmu_session.cpp:32205) and both UNMASK entry points run on the one qdev-host
 * dispatcher thread, so between the sample and the decision only another QMetal thread's non-mapper raise (GPU,
 * display, fault) can land: the mapper counter is unchanged. */
static void x_race_hook(Dev *d)                      /* after the sample, before the decision */
{
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise(&d->line, 0, NULL);             /* a GPU raise (held: the line is masked) */
    pthread_mutex_unlock(&d->lock);
    d->sample_hook = NULL;
}
/* X7c, an API contract row, not a dispatcher ordering: a non-mapper raise and its acknowledgement both between the
 * sample and the decision.  Only the mapper counter may establish the mapper override. */
static void x_contract_hook(Dev *d)
{
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise(&d->line, 0, NULL);
    pvg_irq_line_bar0_read(&d->line, 0x1018);                /* the GPU ISR reads BOTH status registers */
    pvg_irq_line_bar0_read(&d->line, 0x1014);
    pthread_mutex_unlock(&d->lock);
    d->sample_hook = NULL;
}
/* T5: an INTx re-enable observed between the sample and the decision.  Making the line's last-seen index stale forces
 * the decision's pvg_irq_line_is_intx() to treat the trigger index as newly (re-)enabled: it bumps the generation
 * (so the sample is stale) and resets the INTx seqs -- exactly a guest INTx re-enable.  The mapper mirror (mapper_seen,
 * the guest's this+0x150) is a PvgIrqLine field and is NOT reset, so the device observation survives (R5). */
static void t5_stalegen_hook(Dev *d)
{
    pthread_mutex_lock(&d->lock);
    d->line.index = -1;                                  /* != VFU_DEV_INTX_IRQ: the next is_intx sees a re-enable */
    pthread_mutex_unlock(&d->lock);
    d->sample_hook = NULL;
}

static void part_x_state(void)
{
    PvgIntx x;
    int n = 0;

    printf("== X: B'' level state with an external pending condition\n");
    /* the auditor's anti-storm control, verbatim (apple-virgl audit-evidence/intx-ack-20261204T0828Z
     * donor-v2-audit/stale_mapper_test.c, sha256 4833771f..., 12-04 REWORK finding 3) */
    pvg_intx_reset(&x);
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(PVG_INTX_ACK_RING_RD));
    n += pvg_intx_raise(&x) ? 0 : 100;
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(PVG_INTX_ACK_EVENT_STAMPS));
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(PVG_INTX_ACK_DISPLAY_IRQ));
    for (int i = 0; i < 4; ++i) {
        n += pvg_intx_set_mask_pending(&x, false, false);
        pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(PVG_INTX_ACK_EVENT_STAMPS));
        pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(PVG_INTX_ACK_DISPLAY_IRQ));
    }
    check(n == 0, "XS1 stale mapper ack must not replay a serviced GPU interrupt (REWORK 12-04 control): reassertions=%d", n);

    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    check(pvg_intx_set_mask_pending(&x, false, true) && x.reasserts == 1,
          "XS2 UNMASK with no raise since the assertion but a cause still pending (C3b): re-assert");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, PVG_INTX_ACK_STAMPS);
    check(pvg_intx_set_mask_pending(&x, false, true) && x.suppressed == 0,
          "XS3 every acknowledging source read after the raises, a cause still pending: re-assert, not suppressed");
    pvg_intx_reset(&x);
    check(!pvg_intx_set_mask_pending(&x, true, true) && x.masked, "XS4 MASK ignores the pending condition");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    (void)pvg_intx_raise(&x);
    check(pvg_intx_set_mask_pending(&x, false, false) && pvg_intx_set_mask_pending(&x, false, false) &&
          pvg_intx_set_mask_pending(&x, false, false), "XS5 pending = false is pvg_intx_set_mask (A3-A5: a GPU cause left unread re-asserts on every UNMASK until read)");
    {
        PvgIrqLine l;
        PvgMapperSample s;

        pvg_irq_line_init(&l, PVG_IRQ_MODE_MSI, NULL, NULL, NULL);
        pvg_irq_line_mapper_load(&l, true, 5);
        pvg_irq_line_mapper_store(&l, true, 0, true, 0);
        check(!l.mapper_known && !pvg_irq_line_mapper_sample_begin(&l, false, &s) && !s.due,
              "XS6 irq=msi: no mapper level (RING_RD accesses are not recorded, nothing is sampled)");
        pvg_irq_line_init(&l, PVG_IRQ_MODE_INTX, NULL, NULL, NULL);
        pvg_irq_line_mapper_store(&l, true, 7, true, 7);        /* a non-zero store */
        pvg_irq_line_mapper_store(&l, false, 0, false, 0);      /* a refused zero store */
        pvg_irq_line_mapper_store(&l, true, 0, true, 9);        /* a zero store QMetal ignored (ring mapped) */
        pvg_irq_line_mapper_store(&l, true, 0, false, 0);       /* a zero store whose readback was not served */
        check(!l.mapper_known && !pvg_irq_line_mapper_sample_begin(&l, false, &s),
              "XS7 stores other than the confirmed zero initialization are no observation (unknown stays unknown)");
        pvg_irq_line_mapper_load(&l, true, 9);
        check(l.mapper_known && l.mapper_seen == 9 && pvg_irq_line_mapper_sample_begin(&l, false, &s) && s.due &&
              !pvg_irq_line_mapper_sample_begin(&l, true, &s),
              "XS8 a served 64-bit RING_RD read records the value the guest holds; an UNMASK then samples, a MASK does not");
        pvg_irq_line_mapper_store(&l, true, 12, true, 9);
        pvg_irq_line_mapper_store(&l, true, 0, true, 9);
        pvg_irq_line_mapper_store(&l, false, 0, false, 0);
        check(l.mapper_known && l.mapper_seen == 9,
              "XS8b ignored, non-zero and refused stores leave the last valid observation (9): %" PRIu64, l.mapper_seen);
        pvg_irq_line_mapper_load(&l, false, ~0ull);
        check(l.mapper_known && l.mapper_seen == 9 && l.mapper_refused_reads == 1,
              "XS8c a refused 64-bit read (all-ones reply) is no stock access (25G342 reads +0x1020 only at 0x6fd0 "
              "ldr x): it leaves the last valid observation (9) unchanged; counted (R5)");
        pvg_irq_line_mapper_store(&l, true, 0, true, 0);
        check(l.mapper_known && l.mapper_seen == 0, "XS8d the zero initialization with a zero readback: observed 0");
        pvg_irq_line_mapper_partial(&l);
        check(l.mapper_known && l.mapper_seen == 0 && l.mapper_partial_reads == 1,
              "XS9 a 4-byte RING_RD access is never the stock handler (25G342 touches +0x1020 only 64-bit: 0x6e60 "
              "str, 0x6fd0 ldr; mirror written at 0x6fe0): the observed value (0) is unchanged; counted (R5)");
        pvg_irq_line_mapper_load(&l, true, 3);
        pvg_irq_line_reset(&l);
        check(!l.mapper_known, "XS10 a line reset (device reset or new client) forgets the observed value");
    }
}

static void part_x_mapper(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-mapper.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;
    PvgIrqLine l;
    int re = 0;

    printf("== X: B'' mapper completion level over libvfio-user (KVM resamplefd)\n");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && MASK() == 0 && UNMASK_FD(rfd) == 0 && UNMASK() == 0,
          "X0 INTx enabled, KVM order MASK, resamplefd, UNMASK");
    (void)take(ei);
    wr64(0x1250, 0);                                      /* stock bring-up: RING_RD = 0, one 64-bit store */
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 0, "X1 bring-up 64-bit RING_RD store: the guest's observed RING_RD is known (0)");

    x_complete(d);
    check(take(ei) == 1, "X2a mapper completion (RING_RD 1): ASSERT");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "X2 C3b: the fire consumed with no handler (soft-disabled vector: hard-disable + EOI), EOI: the unread "
          "completion re-ASSERTs (main: the line stays down, the completion is stranded)");
    check(rd64(0x1250) == 1 && eoi_resample(d, rfd) && take(ei) == 0,
          "X3 the mapper's 64-bit RING_RD read (device_interrupt_gated), EOI: down (mapper sub-line alone, no GPU read)");
    check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0, "X3b repeated EOIs: nothing (no storm)");

    dev_raise(d, &intx);
    check(take(ei) == 1, "X4a GPU raise: ASSERT");
    (void)rd64(0x1250);                                   /* the mapper action runs first: nothing new */
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR services the GPU raise (X4a): both regs read */
    (void)rd(0, 0x1014, 4);
    check(eoi_resample(d, rfd) && take(ei) == 0, "X4b mapper and GPU read, EOI, no raise since: down");
    x_complete(d);                                        /* R: RING_RD 2 */
    check(take(ei) == 1, "X4c mapper completion R: ASSERT");
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR reads its status after R (both regs) */
    (void)rd(0, 0x1014, 4);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "X4 R's completion unobserved by the mapper, the GPU serviced, EOI: re-ASSERT (main: down, R stranded)");
    (void)rd64(0x1250);
    check(eoi_resample(d, rfd) && take(ei) == 0, "X4d the mapper reads R, EOI: down");

    dev_raise(d, &intx);
    check(take(ei) == 1, "X5a GPU raise: ASSERT");
    x_complete(d);                                        /* RING_RD 3 while asserted */
    check(take(ei) == 1, "X5b mapper completion while asserted: held and re-driven (one signal, no new assert)");
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR reads its status (both regs); the mapper completion is unobserved */
    (void)rd(0, 0x1014, 4);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "X5 held completion unobserved by the mapper, the GPU serviced, EOI: "
          "re-ASSERT (main: suppressed, the completion stranded)");
    (void)rd64(0x1250);
    (void)rd(0, 0x1018, 4);
    check(eoi_resample(d, rfd) && take(ei) == 0, "X5c both read, EOI: down");

    dev_raise(d, &intx);                                  /* the anti-storm control under the sample */
    re = (int)take(ei) - 1;
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    for (int i = 0; i < 4; ++i) {
        (void)eoi_resample(d, rfd);
        re += (int)take(ei);
        (void)rd(0, 0x1018, 4);
        (void)rd(0, 0x1014, 4);
    }
    check(re == 0, "X6 REWORK control under B'': mapper up to date, a serviced GPU-only interrupt, 4 EOI/read cycles: "
          "%d re-asserts", re);

    dev_raise(d, &intx);
    (void)take(ei);
    (void)rd(0, 0x1018, 4);
    l = x_line(d);
    d->sample_hook = x_race_hook;
    check(eoi_resample(d, rfd) && take(ei) == 2 && x_line(d).mapper_reasserts == l.mapper_reasserts,
          "X7 (admitted ordering) mapper counter unchanged, a non-mapper raise between the sample and the decision "
          "(re-driven: the line is still asserted then): the raise/ack rule decides (unacknowledged raise: re-ASSERT), "
          "no mapper override");
    (void)rd64(0x1250);
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);                               /* the GPU ISR reads both status registers */
    check(eoi_resample(d, rfd) && take(ei) == 0, "X7b mapper and both GPU regs read, EOI: down");
    dev_raise(d, &intx);
    (void)take(ei);
    (void)rd(0, 0x1018, 4);
    d->sample_hook = x_contract_hook;
    check(eoi_resample(d, rfd) && take(ei) == 1 && !x_line(d).intx.asserted,
          "X7c (API contract) mapper counter unchanged, a non-mapper raise (re-driven while still asserted: one "
          "signal) and its acknowledgement between the sample and the decision: the raise/ack rule decides (every "
          "source read after it: down), the shared raise sequence is no mapper override");

    __atomic_store_n(&d->ring_unserved, true, __ATOMIC_RELEASE);
    x_complete(d);
    (void)take(ei);
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR services the shared interrupt (both regs) */
    (void)rd(0, 0x1014, 4);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "X8 the GPU serviced but the device cannot serve the RING_RD sample (observation unavailable): the held "
          "mapper completion re-ASSERTs on its own sub-line via the sequence fallback -- identical stranding to X5, "
          "which the host's inability to take a fresh RING_RD observation must not turn into a drop.  R4 corrects "
          "r3's 'down' (auditor HOLD 20261219T103138Z: the stock arm64e device_interrupt_gated observes the full "
          "counter; dropping it is the regression, not reference behavior)");
    __atomic_store_n(&d->ring_unserved, false, __ATOMIC_RELEASE);
    check(eoi_resample(d, rfd) && take(ei) == 1, "X8b the sample served again: the unread completion re-ASSERTs");
    (void)rd64(0x1250);
    check(eoi_resample(d, rfd) && take(ei) == 0, "X8c read, EOI: down");

    (void)rd(0, 0x1250, 4);
    l = x_line(d);
    x_complete(d);
    (void)take(ei);
    (void)rd(0, 0x1018, 4);                               /* the GPU ISR services the shared interrupt (both regs) */
    (void)rd(0, 0x1014, 4);
    check(l.mapper_known && eoi_resample(d, rfd) && take(ei) == 1,
          "X9 the GPU serviced; a 4-byte RING_RD read did NOT change the observation (R5: 25G342 reads +0x1020 "
          "64-bit only at 0x6fd0, mirror at 0x6fe0), so the subsequent ring completion is seen by the exact B'' "
          "peek and re-ASSERTs (RING_RD > this+0x150)");
    (void)rd64(0x1250);
    l = x_line(d);
    check(l.mapper_known && eoi_resample(d, rfd) && take(ei) == 0, "X9b a 64-bit read makes it known again (up to date): down");
    l = x_line(d);
    check(l.mapper_reasserts == 6, "X9c mapper_reasserts counts every re-assert the GPU raise/ack rule would not "
          "have made -- the mapper completion was pending while the GPU sub-line was not: X2, X4, X5, X8b, X8 "
          "(unserved sample -> seq fallback) and X9 (the kept observation's exact peek saw the new ring completion). "
          "X2 is counted because, with the raise attributed to the mapper sub-line, no GPU raise means the GPU rule "
          "does not fire: %" PRIu64, l.mapper_reasserts);

    close(ei);
    (void)stop_dev(d);
    close(rfd);
}

/* 12-11 ruling condition 1: a RING_RD observation only on the applicable MMIO terminal.  QMetal Mapper::mmio_write
 * (REG_RING_RD) stores only while no ring is mapped; the plugin's qword path refuses accesses once the device has
 * stopped (pvg_mmio_admit: reads all ones, writes dropped). */
static void part_x_terminal(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-mapper-term.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    PvgIrqLine l;
    uint64_t v;

    printf("== X: B'' RING_RD observations only on the applicable MMIO terminal\n");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && MASK() == 0 && UNMASK_FD(rfd) == 0 && UNMASK() == 0,
          "XT0 INTx enabled, KVM order");
    (void)take(ei);
    wr64(0x1250, 0);
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 0,
          "XT1 the stock zero initialization (admitted, no ring mapped, zero readback): observed 0");
    __atomic_store_n(&d->ring_mapped, true, __ATOMIC_RELEASE);

    x_complete(d);
    (void)take(ei);
    wr64(0x1250, 5);                                      /* ignored by QMetal: a ring is mapped */
    l = x_line(d);
    check(__atomic_load_n(&d->ring_rd, __ATOMIC_ACQUIRE) == 1 && l.mapper_known && l.mapper_seen == 0,
          "XT2a a RING_RD store above the observed value while a ring is mapped is ignored by QMetal: no observation");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "XT2 the ignored store does not suppress the unread completion: EOI re-ASSERTs");
    check(rd64(0x1250) == 1 && eoi_resample(d, rfd) && take(ei) == 0, "XT2b the mapper reads it, EOI: down");

    wr64(0x1250, 0);                                      /* ignored: the readback is 1, not 0 */
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 1 && eoi_resample(d, rfd) && take(ei) == 0,
          "XT3 an ignored zero store after an acknowledged completion recreates no pending condition: EOI down");

    __atomic_store_n(&d->bar_refused, true, __ATOMIC_RELEASE);
    v = rd64(0x1250);
    l = x_line(d);
    check(v == ~0ull && l.mapper_known && l.mapper_seen == 1 && x_line(d).mapper_refused_reads == 1,
          "XT4 a refused qword RING_RD read keeps its all-ones reply and is no stock access (25G342 0x6fd0 reads the "
          "counter 64-bit only): the last valid observation (1) is unchanged; counted (R5)");
    __atomic_store_n(&d->bar_refused, false, __ATOMIC_RELEASE);
    check(rd64(0x1250) == 1 && x_line(d).mapper_known && eoi_resample(d, rfd) && take(ei) == 0,
          "XT4b served again: observed 1, EOI down");

    __atomic_store_n(&d->bar_refused, true, __ATOMIC_RELEASE);
    wr64(0x1250, 0);                                      /* dropped */
    __atomic_store_n(&d->bar_refused, false, __ATOMIC_RELEASE);
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 1 && __atomic_load_n(&d->ring_rd, __ATOMIC_ACQUIRE) == 1 &&
          eoi_resample(d, rfd) && take(ei) == 0,
          "XT5 a refused qword RING_RD store is dropped and is no observation: EOI down");

    __atomic_store_n(&d->ring_mapped, false, __ATOMIC_RELEASE);
    __atomic_store_n(&d->ring_unserved, true, __ATOMIC_RELEASE);
    wr64(0x1250, 0);                                      /* stored, but the readback is not served */
    __atomic_store_n(&d->ring_unserved, false, __ATOMIC_RELEASE);
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 1, "XT6 a zero store without a confirmed readback: no observation");
    wr64(0x1250, 0);
    l = x_line(d);
    check(l.mapper_known && l.mapper_seen == 0, "XT6b a zero store with a zero readback (no ring mapped): observed 0");
    l = x_line(d);
    check(l.mapper_reasserts == 1, "XT7 mapper_reasserts: XT2 only (%" PRIu64 ")", l.mapper_reasserts);
    close(ei);
    (void)stop_dev(d);
    close(rfd);
}

static void part_x_userspace(const char *dir)
{
    Dev *d;
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;

    printf("== X: B'' mapper completion level, QEMU userspace INTx (no resamplefd; EOI after each BAR access)\n");
    next_no_unmask_fd = true;
    d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-mapper-user.sock");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0, "X10 INTx enabled (asynchronous-quiesce host: no resamplefd)");
    wr64(0x1250, 0);
    x_complete(d);
    check(take(ei) == 1, "X10a completion R1: ASSERT");
    (void)rd64(0x1250);
    check(UNMASK() == 0 && take(ei) == 0,
          "X10b the mapper's read, then the client's EOI after that access (QEMU 11.1.3 hw/vfio/region.c: the access, "
          "then vfio_eoi; REWORK finding 1 order): down (mapper sub-line alone, no GPU read)");
    x_complete(d);
    check(take(ei) == 1, "X10c completion R2: ASSERT");
    dev_raise(d, &intx);
    check(take(ei) == 1, "X10d GPU raise while asserted: held and re-driven (one signal, no new assert)");
    (void)rd(0, 0x1018, 4);
    check(UNMASK() == 0 && take(ei) == 1,
          "X10 the GPU read after both, the EOI after that access: R2 unread, re-ASSERT (main: suppressed, R2 stranded)");
    (void)rd64(0x1250);
    check(UNMASK() == 0 && take(ei) == 0, "X10e the mapper reads R2, EOI after the access: down");
    close(ei);
    (void)stop_dev(d);
}

/* First-frame mapper completion (coordinator 12-19, A2 try-1 hang on the R21CURSOR main 5fd0a7f pair: the gpu0r
 * journal stops right after "mapper: MAP surface id=1" with no doorbell/KICK for 5 min 52 s, no panic, no ~1 s
 * recovery).  The mapper analogue of R19: before the guest has read RING_RD even once (no bring-up zero store, no
 * served 64-bit read -> mapper_ever_known false), the B'' peek has no baseline.  A mapper completion the guest has
 * not acknowledged must still re-assert on its own sub-line.  Main drops it (the signalled_seq guard, no peek), so
 * the mapper waits forever.  XF3 is the auditor's X3-regression check in isolation: once a baseline exists, a
 * serviced mapper completion (served RING_RD) does NOT re-assert on repeated UNMASK -- RED on ed5b3b7 (the shared
 * raise_seq keeps re-asserting a serviced mapper completion because no GPU cause was ever acked), GREEN here. */
static void part_x_firstframe(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-mapper-ff.sock");
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

    printf("== X: first-frame mapper completion, no RING_RD baseline yet (A2 hang)\n");
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && MASK() == 0 && UNMASK_FD(rfd) == 0 && UNMASK() == 0,
          "XF0 INTx enabled, KVM order; NO bring-up RING_RD store (the mapper baseline is not yet known)");
    (void)take(ei);
    check(!x_line(d).mapper_ever_known, "XF0b no mapper baseline has ever been established");

    x_complete(d);                                       /* the first mapper completion (RING_RD 1) */
    check(take(ei) == 1, "XF1a first mapper completion: ASSERT");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "XF1 EOI before the guest has read RING_RD (no baseline): re-ASSERT (main drops it -> WindowServer hang, no "
          "~1 s recovery; RED on origin/main, GREEN on the fix)");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "XF1b still unread: re-ASSERT again (bounded: one per EOI until the guest reads RING_RD)");
    check(rd64(0x1250) == 1 && x_line(d).mapper_ever_known,
          "XF2a the guest's 64-bit RING_RD read establishes the baseline");
    check(eoi_resample(d, rfd) && take(ei) == 0, "XF2 baseline up to date, EOI: down");
    check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0,
          "XF2b repeated EOIs after the read: nothing (no storm)");

    x_complete(d);                                       /* RING_RD 2, baseline now established */
    check(take(ei) == 1, "XF3a mapper completion R2: ASSERT");
    check(eoi_resample(d, rfd) && take(ei) == 1, "XF3b EOI before the read: the unread completion re-ASSERTs");
    check(rd64(0x1250) == 2 && eoi_resample(d, rfd) && take(ei) == 0, "XF3c the mapper reads R2, EOI: down");
    check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0,
          "XF3 served mapper completion, repeated UNMASK: NO re-assert (a serviced mapper completion does not keep "
          "re-asserting; RED on ed5b3b7's shared raise_seq, GREEN on the per-source fix)");

    close(ei);
    close(rfd);
    (void)stop_dev(d);
}

/* Masked-mapper adversarial matrix over (observation-state x raise-source x mask-state x EOI-order); the full table
 * is in the run receipt.  History: r3 (HOLD 103138Z) dropped a held completion after a partial read; r4 (HOLD
 * 105747Z) then over-asserted for a legacy EFI MAP_ADDR callback because its seq fallback could not tell a legacy
 * iosfc raise (no RING_RD advance) from ring work.  R5 (consult 20261219 F1-min) makes the mapper level the exact
 * device peek the stock handler reads (RING_RD 0x1250 > the guest mirror this+0x150; 25G342 device_interrupt_gated
 * 0x6fc0, 64-bit load 0x6fd0, compare 0x6fd4, store 0x6fe0): a non-stock access (a 4-byte read, a refused 64-bit
 * read) leaves the saved observation UNCHANGED, so the peek keeps governing and is immune to legacy raises.  MM1-MM6
 * cover the held-completion / partial / refused / serviced / GPU-mixed cells; T3-T7 add the legacy-callback (S6) and
 * stale-generation (T5) cells.  Against r4 (70f7ac9d) logic the corrected oracles and T7 are RED; all are GREEN on
 * R5.  MM4/MM5 (serviced -> no replay) are GREEN on both. */
static Dev *r4_begin(const char *dir, const char *sock, int *ei, int *rfd)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, sock);

    *ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    *rfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    check(*ei >= 0 && *rfd >= 0 && TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, *ei) == 0 && MASK() == 0 &&
          UNMASK_FD(*rfd) == 0 && UNMASK() == 0, "%s: INTx enabled (KVM order, resamplefd)", sock);
    (void)take(*ei);
    return d;
}
static void r4_end(Dev *d, int ei, int rfd)
{
    close(ei);
    (void)stop_dev(d);
    close(rfd);
}
static void part_x_r4_masked_mapper(const char *dir)
{
    Dev *d;
    int ei, rfd;
    bool intx = false;

    printf("== X: R4 masked-mapper matrix (held completion survives an INVALID RING_RD observation)\n");

    /* MM1 obs=partial-BEFORE, src=mapper, mask=automasked, eoi=resamplefd (the auditor's masked-mapper control). */
    d = r4_begin(dir, "r4-partial-before.sock", &ei, &rfd);
    wr64(0x1250, 0);
    check(x_line(d).mapper_known && x_line(d).mapper_seen == 0, "MM1a 64-bit zero store establishes the baseline");
    (void)rd(0, 0x1250, 4);
    check(x_line(d).mapper_known && x_line(d).mapper_seen == 0 && x_line(d).mapper_partial_reads == 1,
          "MM1b a 4-byte RING_RD read is not a stock access and leaves the observation UNCHANGED (mapper_known true, "
          "seen 0; R5: 25G342 reads +0x1020 64-bit only at 0x6fd0, mirror at 0x6fe0); counted");
    x_complete(d);
    check(take(ei) == 1, "MM1c first mapper completion asserts and automasks");
    x_complete(d);
    check(take(ei) == 1 && x_line(d).intx.held == 1 && x_line(d).intx.asserts == 1,
          "MM1d second completion latches while the line is automasked (re-driven: one signal, no new assert)");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "MM1 held completions after a 4-byte read: the exact B'' peek (RING_RD 2 > seen 0) re-ASSERTs on EOI "
          "(eventfd=1; the partial read did not disturb the observation -- R5 via the peek, not r4's seq fallback; "
          "auditor masked-mapper control)");
    check(rd64(0x1250) == 2 && eoi_resample(d, rfd) && take(ei) == 0,
          "MM1e the 64-bit read observes both completions and the line stays down");
    r4_end(d, ei, rfd);

    /* MM2 obs=partial-AFTER, src=mapper, eoi=resamplefd (coordinator's variant: the partial read lands after both). */
    d = r4_begin(dir, "r4-partial-after.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);
    check(take(ei) == 1, "MM2a first mapper completion asserts");
    x_complete(d);
    check(take(ei) == 1 && x_line(d).intx.held == 1 && x_line(d).intx.asserts == 1,
          "MM2b second completion latches while masked (re-driven: one signal, no new assert)");
    (void)rd(0, 0x1250, 4);
    check(x_line(d).mapper_known && x_line(d).mapper_seen == 0 && x_line(d).mapper_partial_reads == 1,
          "MM2c the 4-byte read AFTER the completions leaves the observation UNCHANGED (mapper_known true, seen 0; "
          "R5); counted");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "MM2 held completions, then a 4-byte read: the exact peek (RING_RD 2 > seen 0) re-ASSERTs (eventfd=1; "
          "R5 via the peek; coordinator variant)");
    check(rd64(0x1250) == 2 && eoi_resample(d, rfd) && take(ei) == 0, "MM2e the full read services both, down");
    r4_end(d, ei, rfd);

    /* MM3 obs=refused-qword-read, src=mapper, eoi=resamplefd (the other observation-invalidating read path). */
    d = r4_begin(dir, "r4-refused.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);
    check(take(ei) == 1, "MM3a mapper completion asserts");
    x_complete(d);
    check(take(ei) == 1, "MM3b second completion latches (re-driven: one signal, no new assert)");
    __atomic_store_n(&d->bar_refused, true, __ATOMIC_RELEASE);
    check(rd64(0x1250) == ~0ull && x_line(d).mapper_known && x_line(d).mapper_seen == 0 &&
          x_line(d).mapper_refused_reads == 1,
          "MM3c a refused qword RING_RD read keeps its all-ones reply and leaves the observation UNCHANGED "
          "(mapper_known true, seen 0; R5); counted");
    __atomic_store_n(&d->bar_refused, false, __ATOMIC_RELEASE);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "MM3 held completions, then a refused read: the exact peek (RING_RD 2 > seen 0) re-ASSERTs (eventfd=1; R5). "
          "RED on f280eab, GREEN "
          "on r4)");
    check(rd64(0x1250) == 2 && eoi_resample(d, rfd) && take(ei) == 0, "MM3e served full read, down");
    r4_end(d, ei, rfd);

    /* MM4 negative: obs=partial but the mapper was already SERVICED (full read) -> no replay (fallback sees
     * mapper_raise_seq == mapper_ack_seq).  GREEN on both f280eab and r4: the broadened fallback must not over-assert. */
    d = r4_begin(dir, "r4-serviced-then-partial.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);
    check(take(ei) == 1, "MM4a mapper completion asserts");
    check(rd64(0x1250) == 1, "MM4b the guest's 64-bit read services the mapper (mapper_ack_seq == mapper_raise_seq)");
    (void)rd(0, 0x1250, 4);
    check(eoi_resample(d, rfd) && take(ei) == 0,
          "MM4 serviced mapper, then a partial read: NO replay (sequence fallback is not pending; GREEN on both)");
    r4_end(d, ei, rfd);

    /* MM5 negative: obs=partial, src=none (no completion pending) -> down.  GREEN on both. */
    d = r4_begin(dir, "r4-partial-no-completion.sock", &ei, &rfd);
    wr64(0x1250, 0);
    (void)rd(0, 0x1250, 4);
    check(eoi_resample(d, rfd) && take(ei) == 0,
          "MM5 a partial read with no mapper completion pending: down (no spurious assert; GREEN on both)");
    r4_end(d, ei, rfd);

    /* MM6 obs=partial, src=GPU+mapper: the GPU cause is fully read but the mapper is held under the partial read.
     * The mapper sub-line must re-assert independently -- r3 drops it because no GPU cause is pending to carry the
     * line (eventfd=0).  RED on f280eab, GREEN on r4. */
    d = r4_begin(dir, "r4-gpu-and-mapper.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);
    check(take(ei) == 1, "MM6a mapper completion asserts");
    dev_raise(d, &intx);
    check(take(ei) == 1, "MM6b a GPU raise while asserted: held and re-driven (one signal, no new assert)");
    (void)rd(0, 0x1014, 4);
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1250, 4);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "MM6 GPU serviced but the mapper held under a partial read: the mapper sub-line re-ASSERTs independently "
          "(eventfd=1; RED on f280eab which drops it with no GPU cause pending, GREEN on r4)");
    check(rd64(0x1250) == 1 && eoi_resample(d, rfd) && take(ei) == 0, "MM6e the mapper reads RING_RD, down");
    r4_end(d, ei, rfd);

    /* ---- R5 (consult 20261219 F1-min) legacy-callback (S6) and stale-generation (T5) coverage ----
     * A legacy iosfc callback (EFI MAP_ADDR / resume) raises through .iosfc_raise_irq WITHOUT advancing RING_RD:
     * dev_raise_mapper() models it (a mapper-cause raise, no x_complete).  The exact device peek is immune to it
     * (RING_RD does not move); only the bounded seq-fallback windows (no baseline / unserved / stale-gen) can see it,
     * and each ends at the next served 64-bit read.  All three R20e counters are exercised here. */

    /* T3 obs=no-baseline, src=legacy: bounded re-assert via the seq fallback until the first served read. */
    d = r4_begin(dir, "r5-t3-legacy-nobaseline.sock", &ei, &rfd);
    check(!x_line(d).mapper_ever_known, "T3a no mapper baseline has been established yet");
    dev_raise_mapper(d, &intx);
    check(take(ei) == 1, "T3b a legacy iosfc callback with no baseline asserts");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "T3 legacy callback before any baseline: bounded re-assert via the seq fallback (no device peek reference "
          "yet -- the first-frame window); ends at the first served 64-bit read");
    check(rd64(0x1250) == 0 && x_line(d).mapper_ever_known && x_line(d).mapper_raise_ring_unchanged == 1,
          "T3c the first served 64-bit read (RING_RD 0) establishes the baseline and acks; the legacy raise had no "
          "ring advance -> counted (mapper_raise_ring_unchanged)");
    check(eoi_resample(d, rfd) && take(ei) == 0, "T3d baseline up to date (RING_RD 0 == seen 0), EOI: down");
    r4_end(d, ei, rfd);

    /* T4 obs=unserved, src=legacy: bounded re-assert via the seq fallback; ends at the next served read. */
    d = r4_begin(dir, "r5-t4-legacy-unserved.sock", &ei, &rfd);
    wr64(0x1250, 0);
    dev_raise_mapper(d, &intx);
    check(take(ei) == 1, "T4a legacy callback asserts (baseline 0 established)");
    __atomic_store_n(&d->ring_unserved, true, __ATOMIC_RELEASE);
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "T4 legacy callback + an unserved sample: bounded re-assert via the seq fallback (the device cannot be "
          "peeked now); ends at the next served read");
    __atomic_store_n(&d->ring_unserved, false, __ATOMIC_RELEASE);
    check(rd64(0x1250) == 0 && x_line(d).mapper_raise_ring_unchanged == 1,
          "T4b a served 64-bit read (RING_RD 0 == seen 0) acks; the legacy raise had no ring advance -> counted");
    check(eoi_resample(d, rfd) && take(ei) == 0, "T4c RING_RD 0 == seen 0, EOI: down");
    r4_end(d, ei, rfd);

    /* T5 obs=stale-generation, src=ring (held): the device observation survives an INTx re-enable; must not drop. */
    d = r4_begin(dir, "r5-t5-stalegen.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);                                       /* a held ring completion: RING_RD 1 > seen 0, unread */
    check(take(ei) == 1, "T5a ring completion asserts");
    d->sample_hook = t5_stalegen_hook;                   /* an INTx re-enable between the sample and the decision */
    check(eoi_resample(d, rfd) && take(ei) == 0 && x_line(d).mapper_known && x_line(d).mapper_seen == 0,
          "T5 a stale-generation sample at the re-enable is not applied and the line is reset, but the device "
          "observation (mapper_seen 0, the guest mirror this+0x150) SURVIVES the re-enable (R5: is_intx resets the "
          "INTx seqs, not the PvgIrqLine mapper mirror)");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "T5b the next UNMASK re-derives the held completion from the surviving observation via the exact peek "
          "(RING_RD 1 > seen 0): the completion is NOT dropped across the generation change");
    check(rd64(0x1250) == 1 && eoi_resample(d, rfd) && take(ei) == 0, "T5c the guest reads RING_RD (1), EOI: down");
    r4_end(d, ei, rfd);

    /* T6 obs=partial, src=ring(held)+legacy mixed: the peek re-asserts the REAL ring work, not the legacy raise. */
    d = r4_begin(dir, "r5-t6-mixed.sock", &ei, &rfd);
    wr64(0x1250, 0);
    x_complete(d);                                       /* a ring completion: RING_RD 1 (real ring work) */
    check(take(ei) == 1, "T6a ring completion asserts");
    dev_raise_mapper(d, &intx);                          /* a legacy callback, held under automask (no ring advance) */
    check(take(ei) == 1, "T6b legacy callback while asserted: held and re-driven (one signal, no new assert)");
    (void)rd(0, 0x1250, 4);                              /* a 4-byte read: the observation is UNCHANGED */
    check(x_line(d).mapper_known && x_line(d).mapper_seen == 0, "T6c the 4-byte read leaves the observation unchanged");
    check(eoi_resample(d, rfd) && take(ei) == 1,
          "T6 held ring completion + a legacy callback + a 4-byte read: the exact peek (RING_RD 1 > seen 0) re-ASSERTs "
          "the REAL ring work; the legacy raise does not add ring work (R5)");
    check(rd64(0x1250) == 1 && x_line(d).mapper_raise_ring_unchanged == 1 && x_line(d).mapper_partial_reads == 1,
          "T6d the full read (RING_RD 1) acks the ring completion; the legacy raise had no ring advance -> counted; "
          "the 4-byte access -> counted");
    check(eoi_resample(d, rfd) && take(ei) == 0, "T6e RING_RD 1 == seen 1, EOI: down");
    r4_end(d, ei, rfd);

    /* T7 THE HOLD 20261219T105747Z regression, directly: a legacy callback after a 4-byte read, NO ring completion.
     * R5 peeks the device (RING_RD 0 == seen 0) and stays DOWN; r4 marked the observation unknown and its seq
     * fallback counted the legacy raise as ring work, re-asserting at every EOI.  Discriminator: RED (1/1) on r4. */
    d = r4_begin(dir, "r5-t7-legacy-after-partial.sock", &ei, &rfd);
    wr64(0x1250, 0);                                     /* baseline seen=0, device RING_RD stays 0 (no completion) */
    (void)rd(0, 0x1250, 4);                              /* a 4-byte read: observation UNCHANGED (R5) */
    dev_raise_mapper(d, &intx);                          /* a legacy iosfc callback, no RING_RD advance */
    check(take(ei) == 1, "T7a legacy callback asserts");
    check(eoi_resample(d, rfd) && take(ei) == 0,
          "T7 legacy callback after a 4-byte read, NO ring completion: the exact peek (RING_RD 0 == seen 0) is DOWN "
          "(R5). r4 re-asserted here -- the legacy MAP_ADDR over-assert, HOLD 20261219T105747Z");
    check(eoi_resample(d, rfd) && take(ei) == 0 && eoi_resample(d, rfd) && take(ei) == 0,
          "T7b repeated EOIs: still down (no storm; the legacy callback created no ring work)");
    check(x_line(d).mapper_raise_ring_unchanged == 0 && x_line(d).mapper_partial_reads == 1,
          "T7c no served read yet acked the legacy raise, so it is not yet attributed; the 4-byte access is counted");
    r4_end(d, ei, rfd);
}

/* D-INTX-ACK-SOURCE-MERGE (R19, D-ARM64-INTX-REASSERT): the GPU's two read-and-clear status registers are DISTINCT
 * causes (0x1014 DISPLAY, 0x1018 STAMPS).  A GPU cause the guest has not re-read must re-assert at UNMASK, whether
 * or not a newer raise arrived.  These were "known debt" on main (the signalled_seq guard + the merged GPU ack
 * dropped them, hanging the guest ~1 s on an unread stamp); the fix closes them, so they are now counted
 * reference-contract checks: RED on origin/main, GREEN on the fix.  The mapper's own completion is the B'' peek
 * (part_x), not this read-and-clear level. */
static void part_d(void)
{
    PvgIntx x;

    printf("== D: D-INTX-ACK-SOURCE-MERGE closed (GPU read-and-clear re-assert)\n");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(0x1018));
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(0x1014));
    check(pvg_intx_set_mask(&x, false), "D1 (R19 gap-1) a stamp raised between the stock ISR's 0x1018 and 0x1014 reads "
          "re-asserts at UNMASK (the later 0x1014 read does not acknowledge the unread 0x1018 cause)");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(0x1018));
    (void)pvg_intx_set_mask(&x, false);                  /* EOI after the 0x1018 access */
    (void)pvg_intx_raise(&x);                            /* a new stamp: asserts */
    pvg_intx_ack(&x, (enum pvg_intx_ack_src)pvg_intx_ack_source(0x1014));
    check(pvg_intx_set_mask(&x, false), "D2 (per-access EOI, after-access order) the new stamp, unread, re-asserts "
          "at the EOI after the 0x1014 access");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);                            /* a GPU stamp asserts; its fire consumed with no handler read */
    check(pvg_intx_set_mask(&x, false), "D3 (Addendum F F-1, GPU cause) EOI with the stamp unread re-asserts "
          "(the split DISPLAY/STAMPS level gives qdev-host the exact GPU level; B'' covers the mapper)");
}

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE R2 (ruling 20261221T162658Z item 1), pure state: the client's explicit MASK (QEMU
 * vfio_intx_disable_kvm, sent before it removes the old irqfd) is distinct from the automask of an ASSERT.  A raise
 * re-drives only an automasked assertion; under an explicit MASK it is held for the UNMASK, which clears the explicit
 * mask and delivers the pending causes. */
static void part_msk(void)
{
    PvgIntx x;

    printf("== MSK: explicit client MASK vs automask (D-INTX-EXTERNAL-LEVEL-OVERWRITE R2)\n");
    pvg_intx_reset(&x);
    (void)pvg_intx_raise(&x);                              /* ASSERT, automasked */
    check(pvg_intx_raise(&x) && x.redrives == 1, "MSK1 automasked assertion: a raise re-drives (part A)");
    (void)pvg_intx_set_mask(&x, true);                     /* the client's MASK while asserted */
    check(!pvg_intx_raise(&x) && x.redrives == 1 && x.held == 2 && x.asserted && x.asserts == 1,
          "MSK2 explicit MASK while asserted: the raise is held, no re-drive, the state kept");
    check(pvg_intx_set_mask(&x, false) && x.asserts == 2 && x.asserted,
          "MSK3 UNMASK: the held, unread GPU cause re-asserts (delivered)");
    check(pvg_intx_raise(&x) && x.redrives == 2, "MSK4 after the UNMASK the new assertion is automasked: a raise "
          "re-drives again");
    pvg_intx_reset(&x);
    (void)pvg_intx_set_mask(&x, true);                     /* MASK, line down */
    check(!pvg_intx_raise(&x) && !x.asserted && x.asserts == 0, "MSK5 explicit MASK, line down: the raise is held");
    check(pvg_intx_set_mask(&x, false) && x.asserts == 1, "MSK6 UNMASK delivers it");
    (void)pvg_intx_set_mask(&x, true);
    pvg_intx_reset(&x);
    check(pvg_intx_raise(&x) && x.asserts == 1, "MSK7 a line reset clears the explicit MASK: the next raise asserts");
}

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE B over the real libvfio-user eventfd: the timed re-drive of an assertion without
 * an UNMASK, its cap, and no timed signal once the line is down (the clock is the test's ms counter). */
static int rd_tick(Dev *d, uint64_t now_ms)
{
    int rc;

    pthread_mutex_lock(&d->lock);
    rc = pvg_irq_line_redrive_tick(&d->line, now_ms);
    pthread_mutex_unlock(&d->lock);
    return rc;
}
static int64_t rd_wait(Dev *d, uint64_t now_ms)
{
    int64_t w;

    pthread_mutex_lock(&d->lock);
    w = pvg_irq_line_redrive_wait_ms(&d->line, now_ms);
    pthread_mutex_unlock(&d->lock);
    return w;
}
static void part_rd(const char *dir)
{
    Dev *d = start_dev(PVG_IRQ_MODE_INTX, dir, "intx-redrive.sock");
    Dev *m;
    int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK), em = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;
    uint64_t sig = 0, t;
    PvgIntxFail f;

    printf("== RD: timed INTx re-drive (D-INTX-EXTERNAL-LEVEL-OVERWRITE B), period %d ms, cap %d\n",
           PVG_INTX_REDRIVE_PERIOD_MS, PVG_INTX_REDRIVE_CAP);
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0, "RD0 SET_IRQS INTx eventfd");
    check(rd_wait(d, 0) == -1 && rd_tick(d, 0) == 0 && take(ei) == 0, "RD1 line down: nothing to re-drive, no signal");
    dev_raise(d, &intx);
    check(intx && take(ei) == 1 && rd_wait(d, 1000) == 0, "RD2 raise: ASSERT; the timer wants its baseline now");
    check(rd_tick(d, 1000) == 0 && take(ei) == 0 && rd_wait(d, 1000) == PVG_INTX_REDRIVE_PERIOD_MS,
          "RD3 the first tick takes the baseline (no signal); next in one period");
    check(rd_tick(d, 1000 + PVG_INTX_REDRIVE_PERIOD_MS - 1) == 0 && take(ei) == 0, "RD4 before the period: no signal");
    check(rd_tick(d, 1000 + PVG_INTX_REDRIVE_PERIOD_MS) == 0 && take(ei) == 1 && x_line(d).intx.asserts == 1 &&
              x_line(d).intx.asserted && x_line(d).intx.masked && x_line(d).intx.timed_redrives == 1,
          "RD5 one period without an UNMASK: one timed signal, no new assert, the line state unchanged");
    for (t = 1000 + 2 * PVG_INTX_REDRIVE_PERIOD_MS; t <= 60000; t += PVG_INTX_REDRIVE_PERIOD_MS) {
        (void)rd_tick(d, t);
        sig += take(ei);
    }
    check(sig == PVG_INTX_REDRIVE_CAP - 1 && x_line(d).intx.timed_redrives == PVG_INTX_REDRIVE_CAP &&
              rd_wait(d, 60000) == -1,
          "RD6 the cap: %llu more timed signals over 59 s (cap %d in all), then none and nothing to wait for",
          (unsigned long long)sig, PVG_INTX_REDRIVE_CAP);
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    check(UNMASK() == 0 && take(ei) == 0 && !x_line(d).intx.asserted, "RD7 the causes read, UNMASK: down");
    sig = 0;
    for (t = 60000; t <= 70000; t += 10) {
        (void)rd_tick(d, t);
        sig += take(ei);
    }
    check(sig == 0 && rd_wait(d, 70000) == -1, "RD8 deasserted by the UNMASK: no timed signal over 10 s");
    dev_raise(d, &intx);
    check(take(ei) == 1 && rd_tick(d, 70000) == 0, "RD9 a new assertion re-arms (baseline at 70000)");
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    check(UNMASK() == 0 && take(ei) == 0, "RD10 serviced within the period: UNMASK, down");
    sig = 0;
    for (t = 70001; t <= 80000; t++) {
        (void)rd_tick(d, t);
        sig += take(ei);
    }
    check(sig == 0, "RD11 armed, then UNMASKed before its period: no timed signal afterwards");
    dev_raise(d, &intx);
    (void)take(ei);
    (void)rd_tick(d, 80000);
    f_fail(d, -EINVAL);
    {
        int rc = rd_tick(d, 80000 + PVG_INTX_REDRIVE_PERIOD_MS);
        bool due = f_take(d, &f);

        check(rc == -EINVAL && due && f.last_path == PVG_INTX_PATH_REDRIVE &&
                  !strcmp(pvg_intx_path_name(f.last_path), "redrive"),
              "RD12 a failed timed re-drive is recorded (path %s)", pvg_intx_path_name(f.last_path));
    }
    f_fail(d, 0);
    /* R2 (ruling 20261221T162658Z item 2): an armed assertion, then the client's explicit MASK (QEMU
     * vfio_intx_disable_kvm; the old trigger fd stays installed until the route op): no timed write and no timed
     * wake while masked; after the UNMASK the next assertion re-arms normally. */
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    (void)UNMASK();
    (void)take(ei);
    dev_raise(d, &intx);
    check(take(ei) == 1 && rd_tick(d, 90000) == 0 && rd_wait(d, 90000) == PVG_INTX_REDRIVE_PERIOD_MS,
          "RD16 a new assertion, its timer armed (baseline 90000)");
    {
        uint64_t timed0 = x_line(d).intx.timed_redrives;
        int64_t w = -2;

        check(MASK() == 0, "RD17 the client's MASK while asserted");
        w = rd_wait(d, 90000 + PVG_INTX_REDRIVE_PERIOD_MS);
        sig = 0;
        for (t = 90000 + PVG_INTX_REDRIVE_PERIOD_MS; t <= 100000; t += 10) {
            (void)rd_tick(d, t);
            sig += take(ei);
        }
        check(w == -1 && sig == 0 && x_line(d).intx.timed_redrives == timed0 && rd_wait(d, 100000) == -1,
              "RD18 explicit MASK at and past the due time: no trigger write, no timed wake (wait %lld, %llu writes)",
              (long long)w, (unsigned long long)sig);
        check(UNMASK() == 0 && take(ei) == 1 && rd_wait(d, 100000) == 0,
              "RD19 UNMASK: the unread GPU cause re-asserts; the new assertion wants its baseline");
        check(rd_tick(d, 100000) == 0 && take(ei) == 0 && rd_tick(d, 100000 + PVG_INTX_REDRIVE_PERIOD_MS) == 0 &&
                  take(ei) == 1 && x_line(d).intx.timed_redrives == timed0 + 1,
              "RD20 after the UNMASK the timer re-arms normally: one timed signal one period after its baseline");
    }
    (void)rd(0, 0x1018, 4);
    (void)rd(0, 0x1014, 4);
    check(UNMASK() == 0 && take(ei) == 0 && !x_line(d).intx.asserted, "RD21 serviced: down");
    stop_dev(d);
    close(ei);

    m = start_dev(PVG_IRQ_MODE_MSI, dir, "intx-redrive-msi.sock");
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0, "RD13 irq=msi: SET_IRQS MSI eventfd");
    dev_raise(m, &intx);
    check(!intx && take(em) == 1, "RD14 irq=msi raise: one MSI");
    sig = 0;
    for (t = 0; t <= 5000; t += 10) {
        sig += rd_tick(m, t) != 0;
        sig += take(em);
    }
    check(sig == 0 && rd_wait(m, 5000) == -1, "RD15 irq=msi: the timed re-drive never signals (INTx only)");
    stop_dev(m);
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
    part_x_state();
    part_x_mapper(argc > 1 ? argv[1] : dir);
    part_x_terminal(argc > 1 ? argv[1] : dir);
    part_x_userspace(argc > 1 ? argv[1] : dir);
    part_x_firstframe(argc > 1 ? argv[1] : dir);
    part_x_r4_masked_mapper(argc > 1 ? argv[1] : dir);
    part_d();
    part_msk();
    part_rd(argc > 1 ? argv[1] : dir);
    rmdir(dir);
    printf("pvg_intx_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
