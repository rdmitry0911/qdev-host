/*
 * test-v2 plugin for qdev-host: an ABI v2 test device without real function.
 * It exercises every v2 callback and host service so the host can be checked
 * without a VM (tools/vfu-test-client, or a stock QEMU without a guest).
 *
 *   PCI 1234:7e57, class 03.80, INTx + one MSI vector
 *   BAR0 4 KiB MMIO, message-based (no fd: keeps the client's posted writes)
 *   expansion ROM: none by default; plugin arg rom=SIZE registers a read-only
 *   ROM region of SIZE bytes (reads as 0) for the D-VFU-EROM-WRITE test
 *   capabilities: MSI only by default; plugin arg caps=all makes the function
 *   PCI Express and adds PM, PCI Express, a vendor-specific capability, a
 *   Device Serial Number and a vendor-specific extended capability after MSI
 *   (every libvfio-user capability header size) for the D-VFU-CAPHDR-EPERM test;
 *   plugin arg caps=cross makes it PCI Express and adds two adjacent pairs of
 *   vendor-specific capabilities after MSI (standard 4 + 8 bytes, extended
 *   12 + 16 bytes) for the D-VFU-CAP-CROSS test (an access that crosses from
 *   one capability into the next)
 *
 * What it does:
 *  - dma_register/dma_unregister: log iova, len, fd, fd_offset, vaddr; read the
 *    first word of the region through vaddr and through its own
 *    mmap(fd, fd_offset) and compare; keep a region table for its threads.
 *  - IRQ thread: raises vector 0 at IRQ_HZ from its own thread. Before each IRQ
 *    it writes the 16-byte record {seq, CLOCK_MONOTONIC ns} at guest address
 *    REC, so a client can measure trigger -> eventfd latency.
 *  - render thread: draws frames into a memfd scanout at FPS and announces
 *    them with frame_ready() (QDP_F_PLUGIN_DAMAGE). Pixel (0,0) carries the low
 *    24 bits of the frame seq as R,G,B.
 *  - cursor: 32x32, follows the moving square, new image every 30 frames.
 *  - quiesce/resume: park the IRQ thread (the only one touching guest memory or
 *    raising IRQs) and check the host's rules: dma_unregister only while
 *    quiesced, every callback on the setup thread.
 *
 * BAR0 registers (32-bit):
 *   0x00 ID          RO 0x7e570002
 *   0x04 IRQ_HZ      RW IRQ thread rate, 0 = stopped
 *   0x08 IRQS_OK     RO irq_trigger() calls that returned 0
 *   0x0c IRQS_DROP   RO irq_trigger() calls that returned -errno
 *   0x10 REC_LO, 0x14 REC_HI      RW guest address of the IRQ record (0 = none)
 *   0x18 PROBE_LO, 0x1c PROBE_HI  W  writing PROBE_HI reads the u64 at that guest
 *                                     address through vaddr and through mmap(fd)
 *   0x20 PROBE_VAL_LO, 0x24 PROBE_VAL_HI  RO value read through vaddr (or fd)
 *   0x28 PROBE_STATUS RO 1 equal, 2 different, 3 not mapped, 4 vaddr only, 5 fd only
 *   0x2c FPS         RW render rate, 0 = stopped
 *   0x30 FRAMES      RO frames announced
 *   0x34 VIOLATIONS  RO host rule violations seen (must stay 0)
 *   0x38 QUIESCES    RO
 *   0x3c REGIONS     RO regions currently registered
 *   0x40 IRQ_NS_AVG, 0x44 IRQ_NS_MAX  RO duration of the irq_trigger() call
 *   0x48 COMPARES    RO region words compared equal through vaddr and fd
 *   0x4c SCANOUT     RW the scanout the guest shows: (W << 16) | H, at most the mode= size (the frame buffer's
 *                    top-left part, its stride kept); 0 = scanout off.  A write announces a full frame.  Default
 *                    the mode= size.  (L118 D-KMS-OWNER-FRAME-IOCTLS: the guest's own mode set / sleep / wake.)
 *
 * Plugin args: "irq_hz=N,fps=N,mode=WxH,exit_on_disconnect=1" (defaults 0, 0,
 * 640x480, 0). With exit_on_disconnect reset(LOST_CONN) returns QDP_RESET_EXIT.
 * reset(LOST_CONN) also checks that the regions are still mapped (it reads the
 * first word of each through vaddr) and logs how many were.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "qdp.h"
#include "pci_caps/msi.h"

#define MMIO_SIZE  0x1000
#define PIXMAN_x8r8g8b8 0x20020888u
#define CUR_W 32
#define CUR_H 32
#define MAX_REGIONS 64

typedef struct {
    qdp_dma_region r;
    bool used;
} region_t;

typedef struct t2 {
    const qdp_host_ops *host;
    pthread_t setup_thread;

    /* guest memory gate: the IRQ thread touches guest memory and raises IRQs
     * only between gate_enter() and gate_leave() */
    pthread_mutex_t m;
    pthread_cond_t cv;
    bool quiescing, stopping;
    int active;

    pthread_mutex_t rm;               /* region table */
    region_t regions[MAX_REGIONS];

    /* BAR0 state: written on the main loop, read by the threads (and the other
     * way round for the counters), always through LD()/ST()/ADD() */
    uint32_t irq_hz, fps;
    uint64_t rec;
    uint64_t probe, probe_val;
    uint32_t probe_status;
    uint64_t irqs_ok, irqs_drop, irq_ns_sum, irq_ns_max, frames, violations, quiesces, compares;
    bool exit_on_disconnect;
    int lost_conn_regions;            /* regions still registered at reset(LOST_CONN), -1 = none yet */

    /* scanout + cursor */
    uint32_t w, h;
    uint32_t sw, sh;                  /* the scanout (BAR0 0x4c; main loop only): 0 = off */
    int fb_fd;
    uint32_t *fb;
    pthread_mutex_t cm;
    int32_t cx, cy;
    uint64_t cserial;
    uint32_t cimg[2][CUR_W * CUR_H];

    pthread_t irq_thr, render_thr;
} t2;

static t2 *g;   /* libvfio-user region callbacks get no private pointer */

#define TLOG(lvl, ...) g->host->log(g->host->host, lvl, __VA_ARGS__)
#define LD(x)     __atomic_load_n(&(x), __ATOMIC_RELAXED)
#define ST(x, v)  __atomic_store_n(&(x), (v), __ATOMIC_RELAXED)
#define ADD(x, v) __atomic_add_fetch(&(x), (v), __ATOMIC_RELAXED)

static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }

static void violation(const char *what)
{
    __atomic_add_fetch(&g->violations, 1, __ATOMIC_RELAXED);
    TLOG(0, "VIOLATION: %s", what);
}
static void check_main_thread(const char *what)
{
    if (!pthread_equal(pthread_self(), g->setup_thread)) violation(what);
}

/* ------------------------------------------------------------- gate */
static bool gate_enter(t2 *d)
{
    pthread_mutex_lock(&d->m);
    while (d->quiescing && !d->stopping) pthread_cond_wait(&d->cv, &d->m);
    bool ok = !d->stopping;
    if (ok) d->active++;
    pthread_mutex_unlock(&d->m);
    return ok;
}
static void gate_leave(t2 *d)
{
    pthread_mutex_lock(&d->m);
    if (--d->active == 0) pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->m);
}

/* ------------------------------------------------------------ regions */
/* host pointer for [iova, iova + len) through the region's vaddr, or NULL */
static void *guest_ptr(t2 *d, uint64_t iova, uint64_t len, region_t *out)
{
    void *p = NULL;
    pthread_mutex_lock(&d->rm);
    for (int i = 0; i < MAX_REGIONS; i++) {
        region_t *r = &d->regions[i];
        if (!r->used || iova < r->r.iova || iova + len > r->r.iova + r->r.len) continue;
        if (out) *out = *r;
        if (r->r.vaddr) p = (uint8_t *)r->r.vaddr + (iova - r->r.iova);
        break;
    }
    pthread_mutex_unlock(&d->rm);
    return p;
}

/* read the u64 at file offset off of fd with a private mapping of the plugin */
static bool fd_read_u64(int fd, uint64_t off, uint64_t *val)
{
    long page = sysconf(_SC_PAGESIZE);
    uint64_t base = off & ~(uint64_t)(page - 1);
    size_t len = (off - base) + sizeof(uint64_t) > (size_t)page ? 2 * page : page;
    void *m = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, base);
    if (m == MAP_FAILED) return false;
    memcpy(val, (uint8_t *)m + (off - base), sizeof(*val));
    munmap(m, len);
    return true;
}

/* compare the u64 at iova through vaddr and through mmap(fd); PROBE_STATUS code */
static uint32_t probe(t2 *d, uint64_t iova, uint64_t *val)
{
    region_t r;
    void *p = guest_ptr(d, iova, 8, &r);
    if (!p && !(r.r.len && iova >= r.r.iova && iova + 8 <= r.r.iova + r.r.len)) return 3;
    uint64_t a = 0, b = 0;
    bool have_a = p != NULL, have_b = r.r.fd >= 0 && fd_read_u64(r.r.fd, r.r.fd_offset + (iova - r.r.iova), &b);
    if (have_a) memcpy(&a, p, sizeof(a));
    *val = have_a ? a : b;
    if (have_a && have_b) return a == b ? 1 : 2;
    return have_a ? 4 : have_b ? 5 : 3;
}

static void t2_dma_register(void *priv, const qdp_dma_region *reg)
{
    t2 *d = priv;
    check_main_thread("dma_register off the main loop");
    struct stat st = { 0 };
    if (reg->fd >= 0) fstat(reg->fd, &st);
    pthread_mutex_lock(&d->rm);
    int slot = -1;
    for (int i = 0; i < MAX_REGIONS; i++) {
        if (d->regions[i].used && d->regions[i].r.iova == reg->iova) { pthread_mutex_unlock(&d->rm); violation("dma_register of a region already registered"); return; }
        if (!d->regions[i].used && slot < 0) slot = i;
    }
    if (slot >= 0) { d->regions[slot].r = *reg; d->regions[slot].used = true; }
    pthread_mutex_unlock(&d->rm);
    uint64_t v = 0;
    uint32_t st_code = probe(d, reg->iova, &v);
    static const char *what[] = { "?", "vaddr == mmap(fd)", "vaddr != mmap(fd)", "not readable", "vaddr only", "fd only" };
    if (st_code == 1) d->compares++;
    if (st_code == 2) violation("vaddr and mmap(fd, fd_offset) differ");
    TLOG(2, "dma_register iova 0x%llx len 0x%llx fd %d (ino %llu) fd_offset 0x%llx vaddr %p prot %x%s: word 0x%016llx, %s",
         (unsigned long long)reg->iova, (unsigned long long)reg->len, reg->fd, (unsigned long long)st.st_ino,
         (unsigned long long)reg->fd_offset, reg->vaddr, reg->prot, d->quiescing ? " (quiesced)" : "",
         (unsigned long long)v, what[st_code]);
    if (slot < 0) violation("region table full");
}

static void t2_dma_unregister(void *priv, const qdp_dma_region *reg)
{
    t2 *d = priv;
    check_main_thread("dma_unregister off the main loop");
    pthread_mutex_lock(&d->m);
    bool ok = d->quiescing && d->active == 0;
    pthread_mutex_unlock(&d->m);
    if (!ok) violation("dma_unregister without quiesce");
    bool found = false;
    pthread_mutex_lock(&d->rm);
    for (int i = 0; i < MAX_REGIONS; i++)
        if (d->regions[i].used && d->regions[i].r.iova == reg->iova && d->regions[i].r.len == reg->len) { d->regions[i].used = false; found = true; }
    pthread_mutex_unlock(&d->rm);
    if (!found) violation("dma_unregister of an unknown region");
    /* the fd must still be open here */
    if (reg->fd >= 0 && fcntl(reg->fd, F_GETFD) < 0) violation("region fd closed before dma_unregister returned");
    TLOG(2, "dma_unregister iova 0x%llx len 0x%llx fd %d", (unsigned long long)reg->iova, (unsigned long long)reg->len, reg->fd);
}

static int t2_quiesce(void *priv)
{
    t2 *d = priv;
    check_main_thread("quiesce off the main loop");
    uint64_t t0 = now_ns();
    pthread_mutex_lock(&d->m);
    if (d->quiescing) { pthread_mutex_unlock(&d->m); violation("quiesce while quiesced"); return 0; }
    d->quiescing = true;
    while (d->active > 0) pthread_cond_wait(&d->cv, &d->m);
    pthread_mutex_unlock(&d->m);
    d->quiesces++;
    TLOG(3, "quiesced in %llu us", (unsigned long long)(now_ns() - t0) / 1000);
    return 0;
}

static void t2_resume(void *priv)
{
    t2 *d = priv;
    check_main_thread("resume off the main loop");
    pthread_mutex_lock(&d->m);
    if (!d->quiescing) violation("resume without quiesce");
    d->quiescing = false;
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->m);
    TLOG(3, "resumed");
}

/* ------------------------------------------------------------ threads */
static void sleep_ns(uint64_t ns) { struct timespec t = { ns / 1000000000ull, ns % 1000000000ull }; nanosleep(&t, NULL); }

static void *irq_thread(void *arg)
{
    t2 *d = arg;
    uint64_t seq = 0, next = now_ns();
    for (;;) {
        uint32_t hz = LD(d->irq_hz);
        if (!hz) { if (LD(d->stopping)) break; sleep_ns(10000000); next = now_ns(); continue; }
        if (!gate_enter(d)) break;
        uint64_t rec = LD(d->rec);
        uint64_t *p = rec ? guest_ptr(d, rec, 16, NULL) : NULL;
        seq++;
        uint64_t t0 = now_ns();
        if (p) { __atomic_store_n(&p[0], seq, __ATOMIC_RELAXED); __atomic_store_n(&p[1], t0, __ATOMIC_RELEASE); }
        int r = d->host->irq_trigger(d->host->host, 0);
        uint64_t dt = now_ns() - t0;
        gate_leave(d);
        if (r == 0) {
            ADD(d->irqs_ok, 1); ADD(d->irq_ns_sum, dt);
            if (dt > LD(d->irq_ns_max)) ST(d->irq_ns_max, dt);
        } else {
            ADD(d->irqs_drop, 1);
        }
        next += 1000000000ull / hz;
        uint64_t now = now_ns();
        if (next > now) sleep_ns(next - now); else next = now;
    }
    return NULL;
}

static void draw_cursor_images(t2 *d)
{
    for (int y = 0; y < CUR_H; y++)
        for (int x = 0; x < CUR_W; x++) {
            bool arrow = x <= y && x < 20 && y < 28;               /* image 0: white triangle, black edge */
            bool edge = arrow && (x == 0 || x == y || y == 27 || x == 19);
            d->cimg[0][y * CUR_W + x] = arrow ? (edge ? 0xff000000u : 0xffffffffu) : 0;
            bool ring = abs(x - 16) + abs(y - 16) <= 14 && abs(x - 16) + abs(y - 16) >= 10;
            d->cimg[1][y * CUR_W + x] = ring ? 0xffff2020u : 0;    /* image 1: red diamond ring */
        }
}

static void *render_thread(void *arg)
{
    t2 *d = arg;
    uint64_t seq = 0, next = now_ns();
    int bx = 0, by = 0, dx = 7, dy = 5;
    const int B = 64;
    for (;;) {
        uint32_t fps = LD(d->fps);
        if (LD(d->stopping)) break;
        if (!fps) { sleep_ns(10000000); next = now_ns(); continue; }
        seq++;
        int ox = bx, oy = by;
        bx += dx; by += dy;
        if (bx < 0 || bx + B > (int)d->w) { dx = -dx; bx += 2 * dx; }
        if (by < 0 || by + B > (int)d->h) { dy = -dy; by += 2 * dy; }
        bool full = seq % 30 == 1;
        uint32_t bg = 0x00203040u + ((uint32_t)(seq / 30 % 8) << 4);
        if (full) for (size_t i = 0; i < (size_t)d->w * d->h; i++) d->fb[i] = bg;
        else for (int y = oy; y < oy + B; y++) for (int x = ox; x < ox + B; x++) d->fb[(size_t)y * d->w + x] = bg;
        for (int y = by; y < by + B; y++) for (int x = bx; x < bx + B; x++) d->fb[(size_t)y * d->w + x] = 0x00e0c020u;
        d->fb[0] = (uint32_t)(seq & 0xffffff);                     /* seq in pixel (0,0) */
        /* damage: old and new square plus pixel (0,0), i.e. [0, max right) x [0, max bottom) */
        qdp_frame_info f = { .seq = seq };
        if (!full) { f.w = (ox > bx ? ox : bx) + B; f.h = (oy > by ? oy : by) + B; }
        ST(d->frames, seq);
        d->host->frame_ready(d->host->host, &f);
        pthread_mutex_lock(&d->cm);
        d->cx = bx + B / 2; d->cy = by + B / 2;
        if (seq % 30 == 1) d->cserial++;
        pthread_mutex_unlock(&d->cm);
        d->host->cursor_changed(d->host->host);
        next += 1000000000ull / fps;
        uint64_t now = now_ns();
        if (next > now) sleep_ns(next - now); else next = now;
    }
    return NULL;
}

/* ------------------------------------------------------------ expansion ROM (rom=SIZE) */
static ssize_t rom_cb(vfu_ctx_t *c, char *buf, size_t n, loff_t off, bool w)
{
    (void)c; (void)off;
    if (w) return -EINVAL;                       /* registered read-only */
    memset(buf, 0, n);
    return (ssize_t)n;
}

/* ------------------------------------------------------------ BAR0 */
static ssize_t bar0_cb(vfu_ctx_t *c, char *buf, size_t n, loff_t off, bool w)
{
    t2 *d = g;
    uint32_t v = 0;
    check_main_thread("BAR0 access off the main loop");
    if (n != 4 || (off & 3)) { if (!w) memset(buf, 0, n); return n; }
    if (w) {
        memcpy(&v, buf, 4);
        switch (off) {
        case 0x04: ST(d->irq_hz, v); TLOG(2, "IRQ thread at %u Hz", v); break;
        case 0x10: ST(d->rec, (LD(d->rec) & ~0xffffffffull) | v); break;
        case 0x14: ST(d->rec, (LD(d->rec) & 0xffffffffull) | ((uint64_t)v << 32)); break;
        case 0x18: d->probe = (d->probe & ~0xffffffffull) | v; break;
        case 0x1c:
            d->probe = (d->probe & 0xffffffffull) | ((uint64_t)v << 32);
            d->probe_status = probe(d, d->probe, &d->probe_val);
            if (d->probe_status == 1) d->compares++;
            if (d->probe_status == 2) violation("probe: vaddr and mmap(fd, fd_offset) differ");
            TLOG(2, "probe 0x%llx: 0x%016llx status %u", (unsigned long long)d->probe, (unsigned long long)d->probe_val, d->probe_status);
            break;
        case 0x2c: ST(d->fps, v); TLOG(2, "rendering at %u fps", v); break;
        case 0x4c: {
            uint32_t sw = v >> 16, sh = v & 0xffff;
            if (sw > d->w || sh > d->h || !sw != !sh) break;            /* not a scanout of this frame buffer */
            d->sw = sw; d->sh = sh;
            TLOG(2, "scanout %ux%u", sw, sh);
            qdp_frame_info f = { .seq = LD(d->frames) };                 /* w = h = 0: the whole frame */
            d->host->frame_ready(d->host->host, &f);
            break;
        }
        }
        return n;
    }
    switch (off) {
    case 0x00: v = 0x7e570002; break;
    case 0x04: v = LD(d->irq_hz); break;
    case 0x08: v = LD(d->irqs_ok); break;
    case 0x0c: v = LD(d->irqs_drop); break;
    case 0x10: v = LD(d->rec); break;
    case 0x14: v = LD(d->rec) >> 32; break;
    case 0x18: v = d->probe; break;
    case 0x1c: v = d->probe >> 32; break;
    case 0x20: v = d->probe_val; break;
    case 0x24: v = d->probe_val >> 32; break;
    case 0x28: v = d->probe_status; break;
    case 0x2c: v = LD(d->fps); break;
    case 0x30: v = LD(d->frames); break;
    case 0x34: v = __atomic_load_n(&d->violations, __ATOMIC_RELAXED); break;
    case 0x38: v = d->quiesces; break;
    case 0x3c: { pthread_mutex_lock(&d->rm); for (int i = 0; i < MAX_REGIONS; i++) v += d->regions[i].used; pthread_mutex_unlock(&d->rm); break; }
    case 0x40: { uint64_t n = LD(d->irqs_ok); v = n ? LD(d->irq_ns_sum) / n : 0; break; }
    case 0x44: v = LD(d->irq_ns_max); break;
    case 0x48: v = d->compares; break;
    case 0x4c: v = d->sw << 16 | d->sh; break;
    }
    memcpy(buf, &v, 4);
    return n;
}

/* ------------------------------------------------------------ ops */
static bool t2_get_scanout(void *priv, qdp_scanout *out)
{
    t2 *d = priv;
    check_main_thread("get_scanout off the main loop");
    if (!d->sw) { *out = (qdp_scanout){ .enabled = false }; return true; }
    *out = (qdp_scanout){ .enabled = true, .fd = d->fb_fd, .width = d->sw, .height = d->sh, .stride = d->w * 4,
                          .pixman_format = PIXMAN_x8r8g8b8 };
    return true;
}

static bool t2_get_cursor(void *priv, qdp_cursor *out)
{
    t2 *d = priv;
    check_main_thread("get_cursor off the main loop");
    pthread_mutex_lock(&d->cm);
    *out = (qdp_cursor){ .visible = true, .x = d->cx - 1, .y = d->cy - 1, .hot_x = 1, .hot_y = 1,
                         .width = CUR_W, .height = CUR_H, .pixels = d->cimg[d->cserial & 1], .serial = d->cserial };
    pthread_mutex_unlock(&d->cm);
    return true;
}

static int t2_reset(void *priv, vfu_reset_type_t type)
{
    t2 *d = priv;
    check_main_thread("reset off the main loop");
    pthread_mutex_lock(&d->m);
    bool q = d->quiescing;
    pthread_mutex_unlock(&d->m);
    TLOG(2, "reset type %d%s", type, q ? " (quiesced)" : "");
    if (!q) violation("reset without quiesce");
    ST(d->irq_hz, 0); ST(d->rec, 0);
    if (type != VFU_RESET_LOST_CONN) return 0;
    /* the regions must still be mapped here: read the first word of each */
    int n = 0;
    uint64_t sum = 0;
    pthread_mutex_lock(&d->rm);
    for (int i = 0; i < MAX_REGIONS; i++) {
        if (!d->regions[i].used) continue;
        n++;
        if (d->regions[i].r.vaddr) sum += *(volatile uint64_t *)d->regions[i].r.vaddr;
    }
    pthread_mutex_unlock(&d->rm);
    d->lost_conn_regions = n;
    TLOG(2, "lost connection with %d regions still mapped (checksum 0x%llx)%s", n, (unsigned long long)sum,
         d->exit_on_disconnect ? ": cannot serve another client, QDP_RESET_EXIT" : "");
    return d->exit_on_disconnect ? QDP_RESET_EXIT : 0;
}

static int t2_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    if (env->size < offsetof(qdp_host_env, host_ops) + sizeof(env->host_ops) || !env->host_ops ||
        env->host_ops->size < sizeof(qdp_host_ops))
        return -EINVAL;
    t2 *d = calloc(1, sizeof(*d));
    d->host = env->host_ops;
    d->setup_thread = pthread_self();
    d->w = 640; d->h = 480; d->lost_conn_regions = -1;
    unsigned irq_hz = 0, fps = 0;
    unsigned long rom_size = 0;
    bool all_caps = false, cross_caps = false;
    if (args) {
        char *copy = strdup(args), *save = NULL;
        for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
            if (!strncmp(tok, "irq_hz=", 7)) irq_hz = strtoul(tok + 7, NULL, 10);
            else if (!strncmp(tok, "fps=", 4)) fps = strtoul(tok + 4, NULL, 10);
            else if (!strncmp(tok, "rom=", 4)) rom_size = strtoul(tok + 4, NULL, 0);
            else if (!strcmp(tok, "caps=all")) all_caps = true;
            else if (!strcmp(tok, "caps=cross")) cross_caps = true;
            else if (!strncmp(tok, "mode=", 5)) sscanf(tok + 5, "%ux%u", &d->w, &d->h);
            else if (!strncmp(tok, "exit_on_disconnect=", 19)) d->exit_on_disconnect = atoi(tok + 19) != 0;
            else { d->host->log(d->host->host, 0, "unknown arg '%s'", tok); free(copy); free(d); return -EINVAL; }
        }
        free(copy);
    }
    if (d->w < 128 || d->h < 128 || d->w > 8192 || d->h > 8192) { free(d); return -EINVAL; }
    d->sw = d->w; d->sh = d->h;
    pthread_mutex_init(&d->m, NULL); pthread_cond_init(&d->cv, NULL);
    pthread_mutex_init(&d->rm, NULL); pthread_mutex_init(&d->cm, NULL);
    size_t fb_len = (size_t)d->w * d->h * 4;
    d->fb_fd = memfd_create("test-v2-scanout", MFD_ALLOW_SEALING | MFD_CLOEXEC);
    if (d->fb_fd < 0 || ftruncate(d->fb_fd, fb_len) < 0) { free(d); return -errno; }
    fcntl(d->fb_fd, F_ADD_SEALS, F_SEAL_SHRINK);
    d->fb = mmap(NULL, fb_len, PROT_READ | PROT_WRITE, MAP_SHARED, d->fb_fd, 0);
    if (d->fb == MAP_FAILED) { close(d->fb_fd); free(d); return -errno; }
    draw_cursor_images(d);
    g = d;

    if (vfu_pci_init(ctx, all_caps || cross_caps ? VFU_PCI_TYPE_EXPRESS : VFU_PCI_TYPE_CONVENTIONAL,
                     PCI_HEADER_TYPE_NORMAL, 0) < 0)
        return -errno;
    vfu_pci_set_id(ctx, 0x1234, 0x7e57, 0x1af4, 0x1100);
    vfu_pci_set_class(ctx, 0x03, 0x80, 0x00);
    struct msicap msi = { .hdr = { .id = PCI_CAP_ID_MSI }, .mc = { .c64 = 1 } };   /* one vector, 64-bit, no mask */
    if (vfu_pci_add_capability(ctx, 0, 0, &msi) < 0) return -errno;
    if (all_caps) {
        /* caps=all (D-VFU-CAPHDR-EPERM): one capability of every kind libvfio-user handles, so a test reaches every
         * header size (standard 2, vendor-specific 3, extended 4, vendor-specific extended 8).  Raw bytes for the two
         * vendor-specific ones (their libvfio-user structs end in a flexible array). */
        struct pmcap pm = { .hdr = { .id = PCI_CAP_ID_PM }, .pc = { .vs = 3 } };
        struct pxcap px = { .hdr = { .id = PCI_CAP_ID_EXP }, .pxcaps = { .ver = 2 } };
        uint8_t vsc[8] = { PCI_CAP_ID_VNDR, 0, sizeof(vsc), 0x11, 0x22, 0x33, 0x44, 0x55 };   /* id, next, length, data */
        struct dsncap dsn = { .hdr = { .id = PCI_EXT_CAP_ID_DSN, .version = 1 }, .sn_lo = 0x01234567, .sn_hi = 0x89abcdef };
        uint8_t evsc[16] = { PCI_EXT_CAP_ID_VNDR, 0, 0x01, 0,                /* ext header: id 0x000b, version 1, next 0 */
                             0x57, 0x7e, 0x01, 0x01,                         /* VSEC header: id 0x7e57, rev 1, length 16 */
                             0xa0, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7 };
        if (vfu_pci_add_capability(ctx, 0, 0, &pm) < 0 || vfu_pci_add_capability(ctx, 0, 0, &px) < 0 ||
            vfu_pci_add_capability(ctx, 0, 0, vsc) < 0 ||
            vfu_pci_add_capability(ctx, 0, VFU_CAP_FLAG_EXTENDED, &dsn) < 0 ||
            vfu_pci_add_capability(ctx, 0, VFU_CAP_FLAG_EXTENDED, evsc) < 0) return -errno;
    }
    if (cross_caps) {
        /* caps=cross (D-VFU-CAP-CROSS): two vendor-specific capabilities that touch (A ends where B starts), standard
         * and extended, so a config access can start in A and run into B.  Their bodies are raw-writable in
         * libvfio-user, so a byte of B that A's handler wrongly receives shows up in B's header. */
        uint8_t vsc_a[4] = { PCI_CAP_ID_VNDR, 0, sizeof(vsc_a), 0xa3 };                           /* 0x58: 3-byte header + 1 */
        uint8_t vsc_b[8] = { PCI_CAP_ID_VNDR, 0, sizeof(vsc_b), 0xb3, 0xb4, 0xb5, 0xb6, 0xb7 };   /* 0x5c */
        uint8_t evsc_a[12] = { PCI_EXT_CAP_ID_VNDR, 0, 0x01, 0,         /* 0x100: ext header id 0x000b, version 1 */
                               0x57, 0x7e, 0xc1, 0x00,                  /* VSEC header: id 0x7e57, rev 1, length 12 */
                               0xa8, 0xa9, 0xaa, 0xab };
        uint8_t evsc_b[16] = { PCI_EXT_CAP_ID_VNDR, 0, 0x01, 0,         /* 0x10c */
                               0x58, 0x7e, 0x01, 0x01,                  /* VSEC header: id 0x7e58, rev 1, length 16 */
                               0xb8, 0xb9, 0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0xbf };
        if (vfu_pci_add_capability(ctx, 0, 0, vsc_a) < 0 || vfu_pci_add_capability(ctx, 0, 0, vsc_b) < 0 ||
            vfu_pci_add_capability(ctx, 0, VFU_CAP_FLAG_EXTENDED, evsc_a) < 0 ||
            vfu_pci_add_capability(ctx, 0, VFU_CAP_FLAG_EXTENDED, evsc_b) < 0) return -errno;
    }
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, MMIO_SIZE, bar0_cb, VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM,
                         NULL, 0, -1, 0) < 0) return -errno;
    if (rom_size && vfu_setup_region(ctx, VFU_PCI_DEV_ROM_REGION_IDX, rom_size, rom_cb, VFU_REGION_FLAG_READ,
                                     NULL, 0, -1, 0) < 0) return -errno;
    if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_INTX_IRQ, 1) < 0 || vfu_setup_device_nr_irqs(ctx, VFU_DEV_MSI_IRQ, 1) < 0) return -errno;
    /* v2: no vfu_setup_device_dma()/vfu_setup_device_quiesce_cb() here, the host owns them */
    ST(d->irq_hz, irq_hz); ST(d->fps, fps);
    if (pthread_create(&d->irq_thr, NULL, irq_thread, d) || pthread_create(&d->render_thr, NULL, render_thread, d)) return -EAGAIN;
    *priv = d;
    TLOG(2, "test-v2 %ux%u, irq_hz %u, fps %u", d->w, d->h, irq_hz, fps);
    return 0;
}

static void t2_teardown(void *priv)
{
    t2 *d = priv;
    if (!d) return;
    pthread_mutex_lock(&d->m);
    ST(d->stopping, true);
    pthread_cond_broadcast(&d->cv);
    pthread_mutex_unlock(&d->m);
    pthread_join(d->irq_thr, NULL); pthread_join(d->render_thr, NULL);
    TLOG(2, "teardown: irqs ok %llu dropped %llu (trigger avg %llu ns max %llu ns), frames %llu, quiesces %llu, compares %llu, "
         "regions at lost connection %d, violations %llu",
         (unsigned long long)d->irqs_ok, (unsigned long long)d->irqs_drop,
         (unsigned long long)(d->irqs_ok ? d->irq_ns_sum / d->irqs_ok : 0), (unsigned long long)d->irq_ns_max,
         (unsigned long long)d->frames, (unsigned long long)d->quiesces, (unsigned long long)d->compares,
         d->lost_conn_regions, (unsigned long long)d->violations);
    munmap(d->fb, (size_t)d->w * d->h * 4); close(d->fb_fd);
    if (g == d) g = NULL;
    free(d);
}

#ifdef TEST_V2_RELOAD
/* test-v2-reload.so (the same source built with -DTEST_V2_RELOAD): an ABI 4 variant with a
 * counting reload() and a backend_report() of "reloads=N", for the host-side reload guard test
 * (tools/test-reload-guard.sh): a reload the host refuses must never reach the plugin. */
static unsigned t2_reloads;
static uint64_t t2_reload_begin_ns, t2_reload_end_ns;    /* CLOCK_MONOTONIC of the last reload */

static uint64_t t2_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* D-L165-RECOVERY-FLAG (tools/test-reload-guard.sh): T2_AVAILABLE=1 models the uniq-vgpu backend's availability
 * (uniq-vgpu.c pvg_backend_report, pvg_reload_unavailable, the recovery rule): it starts available with a flushed
 * state hand-over; a reload whose path holds "/fail" fails (-EIO) and leaves the device unavailable
 * (device_available=0 state_handover=0 handover_flush=0); any other reload succeeds and makes it available.  The
 * fail-closed forms of the report: q = the token only inside a quoted free-text value, x = a malformed value, p = a
 * longer key ending in device_available, n = no report at all.  Every reload attempt counts (reloads=N).
 * D-L165-RECOVERY-FLAG r2 (REWORK 20261220T004043Z): the structured prefix ends at the first token that begins with
 * path= (its value is unquoted and may hold spaces) or holds a quote, and a field counts only once.  Legacy reports
 * (no device_available, state_handover=0 handover_flush=0) that hold the gate words elsewhere: l = the path holds
 * " device_available=0 ", h = the path holds " state_handover=1 handover_flush=1 ", k = no path=, the words only
 * inside a quoted value; duplicate structured fields: d = device_available=0 then =1, e = device_available=0 twice,
 * H = state_handover / handover_flush =0 then =1. */
static int t2_available = 1;

static int t2_reload(void *priv, const char *path, uint32_t flags)
{
    const char *ms = getenv("T2_RELOAD_MS");
    const char *av = getenv("T2_AVAILABLE");

    t2_reload_begin_ns = t2_now_ns();
    t2_reloads++;
    if (g) TLOG(2, "reload #%u %s flags %#x", t2_reloads, path, flags);
    if (ms && atoi(ms) > 0) usleep((useconds_t)atoi(ms) * 1000);
    t2_reload_end_ns = t2_now_ns();
    if (av && *av == '1') {
        t2_available = !strstr(path, "/fail");
        return t2_available ? 0 : -EIO;
    }
    return 0;
}

static const char *t2_backend_report(void *priv, char *buf, size_t len)
{
    /* T2_HANDOVER=1: report a state hand-over without the suspend-time flush;
     * T2_HANDOVER=2: with it (the uniq-vgpu backend's state_handover/handover_flush). */
    const char *h = getenv("T2_HANDOVER");
    const char *ix = getenv("T2_INTX_REPORT");
    const char *av = getenv("T2_AVAILABLE");
    const char *dl = getenv("T2_DEVLOST");
    if (av && *av == 'n') return NULL;
    if (dl && *dl && strchr("01ucdqpkC", *dl)) {
        /* D-REPORT-DEVLOST-BLIND (lane L176 U1b, tools/test-reload-guard.sh): the uniq-vgpu layout of a Session with
         * a flushed state hand-over (pvg_backend_report: state_handover, handover_flush, lost_device_close, the gpu
         * tokens with device_lost, path=, the quoted values).  device_lost is the Session's native loss latch
         * (QMetal query_identity), lost_device_close the live library's capability that its Session closes after a
         * device loss.  0 = not lost; 1 = lost, no capability; u = device_lost=? (unknown); c = lost, capability;
         * d = device_lost=0 then =1 (duplicate); q = device_lost=0, "device_lost=1" only quoted; p = device_lost=0,
         * the path holds " device_lost=1 "; k = lost, lost_device_close=1 twice; C = lost, "lost_device_close=1"
         * only quoted. */
        const char *lost = "0", *cap = "0", *dup = "", *in_path = "", *banner = "test-v2-reload";

        switch (*dl) {
        case '1': lost = "1"; break;
        case 'u': lost = "?"; break;
        case 'c': lost = "1"; cap = "1"; break;
        case 'd': dup = " device_lost=1"; break;
        case 'q': banner = "quoted device_lost=1 text"; break;
        case 'p': in_path = " device_lost=1 y"; break;
        case 'k': lost = "1"; cap = "1 lost_device_close=1"; break;
        case 'C': lost = "1"; banner = "quoted lost_device_close=1 text"; break;
        }
        snprintf(buf, len, "reloads=%u device_available=1 state_handover=1 handover_flush=1 lost_device_close=%s "
                 "gpu_uuid=00000000-0300-0000-0000-000000000000 gpu_pci=0000:03:00.0 device_lost=%s%s "
                 "reload_begin_ns=%llu reload_end_ns=%llu path=/x%s/t2-reload.so banner='%s' last_reload_error=''",
                 t2_reloads, cap, lost, dup, (unsigned long long)t2_reload_begin_ns,
                 (unsigned long long)t2_reload_end_ns, in_path, banner);
        return buf;
    }
    if (av && *av == 'k') {
        /* no path=: the structured prefix ends at the first quoted value, which holds the gate words */
        snprintf(buf, len, "reloads=%u state_handover=0 handover_flush=0 banner='quoted state_handover=1 "
                 "handover_flush=1 device_available=0 text' last_reload_error=''", t2_reloads);
        return buf;
    }
    if (av && *av && strchr("1qxpldehH", *av)) {
        /* the uniq-vgpu layout: structured tokens, path=, then the quoted values (pvg_backend_report) */
        const int a = *av == '1' ? t2_available : 0;
        const char *tok = "", *dup = "", *in_path = "", *banner = "test-v2-reload";

        switch (*av) {
        case '1': tok = a ? " device_available=1" : " device_available=0"; break;
        case 'x': tok = " device_available=00"; break;
        case 'p': tok = " no_device_available=0"; break;
        case 'q': banner = "quoted device_available=0 text"; break;
        case 'l': in_path = " device_available=0 y"; break;
        case 'd': tok = " device_available=0 device_available=1"; break;
        case 'e': tok = " device_available=0 device_available=0"; break;
        case 'h': in_path = " state_handover=1 handover_flush=1 y"; break;
        case 'H': dup = " state_handover=1 handover_flush=1"; break;
        }
        snprintf(buf, len, "reloads=%u%s state_handover=%d handover_flush=%d%s path=/x%s/t2-reload.so "
                 "banner='%s' last_reload_error=''", t2_reloads, tok, a, a, dup, in_path, banner);
        return buf;
    }
    if (ix && *ix == '1') {
        /* L93 boundary double (tools/vfu-log-diag-test D5-D7), not the uniq-vgpu report.  The report contract
         * (R3): structured tokens before the first quoted free-text value.  intx_* tokens of the uniq-vgpu INTx
         * failure state among others, a 1000-byte token (a report longer than 512 bytes), a quoted value that holds
         * an intx_ word, and an intx_ token after that quoted text (neither is a receipt token). */
        char filler[1001];
        memset(filler, 'f', sizeof(filler) - 1);
        filler[sizeof(filler) - 1] = 0;
        snprintf(buf, len, "reloads=%u intx_fail_total=3 intx_fail_episode=2 intx_fail_open=1 "
                 "intx_fail_last_path=release intx_asserted=1 filler=%s banner='quoted intx_inside_quote=1 text' "
                 "intx_after_quote=9 tail_token=7", t2_reloads, filler);
    } else if (ix && (*ix == '2' || *ix == '3' || *ix == '4')) {
        /* L93 R3 boundary double (vfu-log-diag-test D8-D11): the uniq-vgpu report's layout and key order
         * (pvg_backend_report: the intx_* tokens right after handover_flush, before path=, banner='...' and
         * last_reload_error='...'), with the arm64 reload guard's production error texts (uniq-vgpu.c
         * pvg_reload_a64v_guard), which hold an unescaped apostrophe: "guest's" (2, 4) or "Session's" (3).
         * 4 (D-PVG-MSI-DISABLED-RAISE, D12-D13): the line's irq_msi_disabled_raises token (pvg_irq_line_irq_report)
         * after path= and before the first quoted value, where pvg_backend_report puts it. */
        snprintf(buf, len, "envelope=pvg-envelope-1 reloads=%u handshake_gen=3 qmu_errors=0 gpu_restarts=0 lmid=-1 "
                 "instance=0x7f3a2c001000 state_handover=1 handover_flush=1 intx_fail_total=12 intx_fail_episode=3 "
                 "intx_fail_open=1 intx_fail_in_episode=1 intx_fail_last_errno=22 intx_fail_last_path=raise "
                 "intx_fail_last_seq=1 intx_fail_last_asserts=1 intx_asserted=1 intx_masked=1 intx_trigger_index=intx "
                 "intx_line_gen=6 intx_fail_last_gen=6 path=/opt/uvg/qmetal/libmlapi.so%s "
                 "banner='[qmetal] libmlapi built 2026-12-06 git=89f209e91 marker=0' last_reload_error='%s'",
                 t2_reloads, *ix == '4' ? " irq_msi_disabled_raises=5" : "",
                 *ix != '3'
                     ? "the guest's arm64 verdict page is armed (gpa=0x8f000000, 4 slots) and the successor cannot "
                       "keep it (no qmu_a64_verdict_abi export, abi 0, needs >= 1), in /opt/uvg/next/libmlapi.so"
                     : "the current Session's arm64 verdict page state cannot be read (qmu_a64_verdict_query status "
                       "-5) and the successor has no qmu_a64_verdict_abi (needs qmu_a64_verdict_abi >= 1): refused, "
                       "in /opt/uvg/next/libmlapi.so");
    } else if (h && (*h == '1' || *h == '2'))
        snprintf(buf, len, "reloads=%u state_handover=1 handover_flush=%d reload_begin_ns=%llu reload_end_ns=%llu",
                 t2_reloads, *h == '2', (unsigned long long)t2_reload_begin_ns, (unsigned long long)t2_reload_end_ns);
    else
        snprintf(buf, len, "reloads=%u reload_begin_ns=%llu reload_end_ns=%llu", t2_reloads,
                 (unsigned long long)t2_reload_begin_ns, (unsigned long long)t2_reload_end_ns);
    return buf;
}
#endif

static const qdp_device_ops ops = {
#ifdef TEST_V2_RELOAD
    .abi_version = 4,
    .name = "test-v2-reload",
    .reload = t2_reload,
    .backend_report = t2_backend_report,
#else
    /* Stays an ABI 2 plugin (no v3 operation): the v2 compatibility check of
     * newer hosts (tools/test-abi-v2.sh). */
    .abi_version = 2,
    .name = "test-v2",
#endif
    .version = "0.1",
    .setup = t2_setup,
    .teardown = t2_teardown,
    .reset = t2_reset,
    .get_scanout = t2_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE,
    .quiesce = t2_quiesce,
    .resume = t2_resume,
    .dma_register = t2_dma_register,
    .dma_unregister = t2_dma_unregister,
    .get_cursor = t2_get_cursor,
};

const qdp_device_ops *qdp_plugin_v1(void) { return &ops; }
