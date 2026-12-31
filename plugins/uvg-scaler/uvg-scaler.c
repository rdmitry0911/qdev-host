/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * uvg-scaler.c - qdev-host plugin: the host side of the paravirt scaler device the stock arm64 guest kext
 * AppleM2ScalerParavirtDriver binds (apple-virgl lane L156 design, block B1: D-MIRROR-PANEL-FREEZE).
 *
 * Name exception (owner, 2026-12-19): the device carries the PCI identity 106b:1a0b because the stock guest code
 * matches exactly that (S1 Info.plist IOPCIPrimaryMatch 0x1a0b106b, probe 0x6da8 re-reads 0x106b/0x1a0b); our own
 * names carry no vendor word.
 *
 * CLEAN-ROOM.  Sources: the VIRTIO 1.x modern-PCI transport (the register code below is a copy of the
 * plugins/apple-videotoolbox transport, qdev-host origin/main e684b452, debt D-SC-1: factor it out later together
 * with a VT re-verification) and the reference decompiles named at each function (README.md has the full list):
 *   S1 AppleM2ScalerParavirtDriver 26.3 (guest), S3 AppleM2ScalerCSC 26.3 (host CSC), S4 IOSurfaceAccelerator
 *   25G83 (host replay), S5 VirtualMachine.arm64e 25C56 (VZ AppleM2ScalerDevice).
 *
 * What it is:
 *   - a virtio-1.x modern PCI device 106b:1a0b with ONE virtqueue (index 0, SC-VIO-02), queue_size 256, features
 *     VERSION_1 | INDIRECT_DESC (no EVENT_IDX: the VT plugin's finding with the stock AppleVirtIO transport);
 *   - each chain [device-readable request][device-writable response] is decided in the reference's order
 *     (usc_decide, S5 FUN_1001c7998): type 1 (0x20) is answered from this device's own capabilities table,
 *     type 2 (0x610) is sent to the scaler executor (usc_exec, channel USC1, block B2 in QMetal), any other type
 *     is echoed; the processed request is echoed into the response with used.len = the request length;
 *   - a malformed element sets device-needs-reset (status 0x40, queue stopped, config interrupt; port of S5
 *     FUN_10025ae2c) and produces no used entry.
 *
 * Safety (design §4.3): the device must never be offered unless transforms can be served.  setup() refuses
 * (-EINVAL / -errno) without an `executor-sock=` and when the executor is not reached and READY within `connect-ms`
 * (a hello begun before connect-ms elapses still waits its own T_ans, so the refusal comes at most connect-ms +
 * 250 ms after the start of setup); qdev-host then exits 1 before it realizes the device (no "vfio-user socket"
 * line), so the launcher adds no device.  The plugin sets QDP_F_PUBLISH_AFTER_SETUP (qdp.h): the vfio-user socket
 * path is published only after setup() succeeded, so nothing is at it while the handshake runs or after a refusal
 * (design §4.3 (3a); audit decision 20261219T135556Z finding 3).  Once offered, every type-2 request is answered
 * within T_ans = 250 ms (0xe00002d6 on timeout) and a lost executor answers 0xe00002d8 (reconnect at the next
 * request, never a device reset).  Type 1 never needs the executor (SC-START-03: any type-1 answer publishes the
 * service, so its answer does not change with the executor's state; the lever is the device's presence).
 *
 * Plugin args (comma separated key=value):
 *   executor-sock=PATH   mandatory: the executor's USC1 listener (uniq-vgpu `scaler-sock=`)
 *   connect-ms=N         0..60000, default 5000: the bounded wait for that listener at setup
 *   irq=msix|intx|auto   default msix (as the VT plugin)
 *
 * Holds this file depends on (none guessed; each has a refusal path or a stated choice):
 *   H1c      CLOSED: the 26.4.1 build VM102 runs has the 26.3 wire contract (usc_wire.h)
 *   H-CAPS   ScalerVersion 0 (usc_caps_encode)
 *   H-FMT    BGRA8 only advertised (usc_caps_encode); the executor validates the surfaces (B2)
 *   H-QC-OPTS the TSD flag bits are counted per bit (backend report flagbit<N>=), not interpreted here
 *   H-SYNC   ordering is the executor's (B2, design §4.7)
 *   H-VZ-NIL mapping IDs outside 1..8191 -> 0xe00002c2 (usc_prepare_transform)
 */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libvfio-user.h>

#include "qdp.h"
#include "../uniq-vgpu/pvg-intx.h"   /* irq= intx|auto: the level INTx line shared with uniq-vgpu and VT */
#include "usc_wire.h"
#include "usc_virtq.h"
#include "usc_exec.h"

#define USC_VERSION "0.1-b1"

/* ---- device constants ---- */
#define USC_PCI_VENDOR    0x106bu   /* the identity the stock guest kext matches (owner exception) */
#define USC_PCI_DEVICE    0x1a0bu
#define USC_PCI_CLASS     0x04u     /* the VT plugin's class constants (design §4.2; the guest matches the ID only) */
#define USC_PCI_SUBCLASS  0x80u

#define USC_BAR0_SIZE     0x10000u
#define USC_CFG_COMMON    0x0000u
#define USC_CFG_ISR       0x1000u
#define USC_CFG_NOTIFY    0x4000u   /* notify multiplier 4 */
#define USC_CFG_DEVICE    0x8000u   /* empty */
#define USC_NOTIFY_MULT   4u

#define USC_QUEUES        1u
#define USC_MSIX_VECTORS  (USC_QUEUES + 1u)   /* queue 0 + config */
#define USC_NO_VECTOR     0xffffu

#define VIRTIO_F_INDIRECT_DESC  (1ull << 28)
#define VIRTIO_F_VERSION_1      (1ull << 32)
#define USC_DEVICE_FEATURES     (VIRTIO_F_INDIRECT_DESC | VIRTIO_F_VERSION_1)

#define VIRTIO_STATUS_DRIVER_OK    0x04u
#define VIRTIO_STATUS_FEATURES_OK  0x08u
#define VIRTIO_STATUS_NEEDS_RESET  0x40u

#define VIRTIO_PCI_CAP_COMMON_CFG 1
#define VIRTIO_PCI_CAP_NOTIFY_CFG 2
#define VIRTIO_PCI_CAP_ISR_CFG    3
#define VIRTIO_PCI_CAP_DEVICE_CFG 4
#define VIRTIO_PCI_CAP_PCI_CFG    5
#ifndef PCI_CAP_ID_VNDR
#define PCI_CAP_ID_VNDR 0x09
#endif
struct virtio_pci_cap {
    uint8_t  cap_vndr, cap_next, cap_len, cfg_type, bar, id, padding[2];
    uint32_t offset, length;
} __attribute__((packed));
struct virtio_pci_notify_cap {
    struct virtio_pci_cap cap;
    uint32_t notify_off_multiplier;
} __attribute__((packed));

#define USC_BAR2_SIZE      0x1000u   /* MSI-X table + PBA */
#define USC_MSIX_TABLE_OFF 0x0u
#define USC_MSIX_PBA_OFF   0x800u
#define USC_MSIX_BAR       2u

#define USC_MAX_REGIONS    64
/* DV-SC-3 [ours]: the largest request this device gathers.  VZ mallocs the whole readable total, any size; a type
 * 1/2 request has one exact length, so a longer chain is only ever an echoed unknown type: above this bound it is
 * a needs-reset instead of an echo. */
#define USC_MAX_REQUEST    0x10000u
#define USC_DEFAULT_CONNECT_MS 5000
#define USC_MAX_CONNECT_MS     60000

typedef struct usc_dev {
    const qdp_host_ops *host;

    pthread_mutex_t  m;          /* registers, ring state, interrupt line, counters */
    pthread_cond_t   cv;         /* worker wake-up (kick / stop) */
    pthread_rwlock_t mem;        /* guest memory: the worker holds it shared while it touches guest RAM;
                                  * quiesce() .. resume() hold it exclusively (host main loop) */
    pthread_t        worker;
    int              worker_started, stop, kick, quiesced, tearing_down;
    uint64_t         gen;        /* +1 at every device reset: an executor answer for an older gen is dropped */

    /* virtio-modern common config */
    uint64_t device_features, driver_features;
    uint32_t device_feature_select, driver_feature_select;
    uint8_t  device_status;      /* the driver's bits; NEEDS_RESET is needs_reset */
    uint8_t  config_generation;
    uint16_t msix_config, queue_msix, queue_select;
    usc_vq   vq;
    uint8_t  needs_reset;

    qdp_dma_region regions[USC_MAX_REGIONS];
    int      n_regions;
    uint8_t  msix_bar[USC_BAR2_SIZE];

    int        irq_mode;
    uint64_t   irqs_off_said;      /* line.msi_disabled_raises at the last reset's line */
    PvgIrqLine line;
    uint8_t    isr;              /* bit 0 queue, bit 1 config (INTx only) */

    usc_exec   x;                /* the worker's only (no lock); its counters are copied to xs under m */
    usc_exec   xs;
    int        connect_ms;

    /* counters (backend report) */
    uint64_t n_caps, n_caps_refused, n_transform, n_echo, n_resets, n_tx_status_nonzero, n_dropped_stale;
    uint64_t flagbit[64];        /* H-QC-OPTS: type-2 TSD flags (TSD+0x20) per bit */
    uint32_t echo_logged;        /* "Invalid payload type" logged once per type (first 32 types) */
    const char *last_reset_reason;

    usc_chain chain;             /* worker only */
    uint8_t   req[USC_MAX_REQUEST];
} usc_dev;

/* libvfio-user region callbacks get no plugin pointer: one instance per host process (as the VT plugin). */
static usc_dev *g_dev;

static void usc_log(usc_dev *d, int level, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void usc_log(usc_dev *d, int level, const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (d && d->host && d->host->log) d->host->log(d->host->host, level, "uvg-scaler: %s", line);
    else fprintf(stderr, "uvg-scaler: %s\n", line);
}

/* ---- guest memory (worker: under mem shared + m; the regions change only quiesced) ---- */
static void *usc_map(void *ctx, uint64_t iova, uint64_t len)
{
    usc_dev *d = ctx;
    if (!len || iova + len < iova) return NULL;
    for (int i = 0; i < d->n_regions; i++) {
        const qdp_dma_region *r = &d->regions[i];
        if (r->vaddr && iova >= r->iova && iova + len <= r->iova + r->len)
            return (uint8_t *)r->vaddr + (iova - r->iova);
    }
    return NULL;
}

/* ---- interrupts (under m) ---- */
static void usc_raise(usc_dev *d, bool config)
{
    if (d->tearing_down) return;
    if (pvg_irq_line_is_intx(&d->line, NULL)) {
        d->isr |= config ? 0x2u : 0x1u;
        (void)pvg_irq_line_raise(&d->line, 0, NULL);
        return;
    }
    uint16_t vec = config ? d->msix_config : d->queue_msix;
    if (d->host && d->host->irq_trigger && vec != USC_NO_VECTOR) {
        /* In MSI-X-only mode the helper can withhold a raise after the client switched MSI-X off.
         * AUTO uses the branch selected above. An INTx raise here would bypass the ISR update. */
        if (d->irq_mode == PVG_IRQ_MODE_MSI)
            (void)pvg_irq_line_raise(&d->line, vec, NULL);
        else
            (void)d->host->irq_trigger(d->host->host, vec);
    }
}

/* Device-needs-reset.  Port of S5 VirtualMachine.arm64e 25C56 FUN_10025ae2c (decompile
 * /srv/project/_l156/ghidra/host_xpc_VirtualMachine_25C56_arm64e/functions/0x10025ae2c_FUN_10025ae2c.c), reached
 * from FUN_10026a764 ("Instance %u needs reset for reason: %{public}s"):
 *     if (!(status & 0x40)) {
 *         for each queue: queue->stop();                         (vtable +0x10)
 *         status |= 0x40;
 *         if (MSI-X enabled)  { if (config vector != 0xffff && !function-masked && !entry-masked) send MSI; }
 *         else if (INTx line && !(PCI command & INTx-disable)) { line->assert(1); ISR |= 2; }
 *     }
 * The MSI-X enable/mask and INTx-disable gating are the vfio-user client's here (libvfio-user / QEMU own those
 * registers); usc_raise() picks the route the client set up, as for every other interrupt of this device. */
static void usc_needs_reset(usc_dev *d, const char *reason)
{
    if (d->needs_reset) return;
    d->needs_reset = 1;            /* the queue stops: the worker serves nothing until a device reset */
    d->n_resets++;
    d->last_reset_reason = reason;
    usc_log(d, 1, "needs reset for reason: %s", reason);
    usc_raise(d, true);
}

/* Full device reset: VIRTIO status 0 and the client's device reset (under m). */
static void usc_device_reset_locked(usc_dev *d)
{
    d->gen++;
    d->driver_features = 0;
    d->device_feature_select = d->driver_feature_select = 0;
    d->device_status = 0;
    d->needs_reset = 0;
    d->queue_select = 0;
    d->msix_config = USC_NO_VECTOR;
    d->queue_msix = USC_NO_VECTOR;
    d->isr = 0;
    memset(&d->vq, 0, sizeof d->vq);
    d->vq.size = USC_VQ_MAX_SIZE;
    d->kick = 0;
}

/* ---- the worker: one element at a time (VZ SC-VZ-02: one transform outstanding) ---- */

/* Answer the popped element: the first n bytes of d->req into the writable chain, used.len = n, queue interrupt.
 * Under mem shared + m. */
static void usc_answer(usc_dev *d, size_t n)
{
    if (usc_vq_scatter(&d->chain, usc_map, d, d->req, n) < 0) { usc_needs_reset(d, "Invalid response address"); return; }
    if (usc_vq_retire(&d->vq, usc_map, d, d->chain.head, (uint32_t)n) < 0) { usc_needs_reset(d, "Invalid used ring"); return; }
    usc_raise(d, false);
}

static bool usc_can_serve(const usc_dev *d)
{
    /* VIRTIO §3.1.1 / §2.1.2: no buffer is consumed before DRIVER_OK, nor on features the device did not accept */
    return !d->stop && !d->tearing_down && !d->needs_reset && (d->device_status & VIRTIO_STATUS_DRIVER_OK) &&
           (d->device_status & VIRTIO_STATUS_FEATURES_OK) && usc_vq_ready(&d->vq);
}

/* One element.  Returns 1 when one was handled (look for the next), 0 when the queue is empty or stopped. */
static int usc_serve_one(usc_dev *d)
{
    usc_transform t;
    usc_decision dec;
    uint64_t gen;
    uint32_t st;
    int rc;

    pthread_rwlock_rdlock(&d->mem);
    pthread_mutex_lock(&d->m);
    if (!usc_can_serve(d)) goto idle;
    rc = usc_vq_pop(&d->vq, usc_map, d, &d->chain);
    if (rc == 0) goto idle;
    if (rc < 0) { usc_needs_reset(d, "Invalid descriptor chain"); goto idle; }   /* [ours] VZ's queue library */
    if (d->chain.rlen > USC_MAX_REQUEST) { usc_needs_reset(d, "Request too large"); goto idle; }   /* DV-SC-3 */
    if (d->chain.rlen && usc_vq_gather(&d->chain, usc_map, d, d->req, d->chain.rlen) < 0) {
        usc_needs_reset(d, "Invalid request address");   /* [ours] */
        goto idle;
    }
    dec = usc_decide(d->req, d->chain.rlen, d->chain.wlen);
    switch (dec.act) {
    case USC_ACT_RESET:
        usc_needs_reset(d, dec.reason);
        goto done;
    case USC_ACT_CAPS:
        if (usc_serve_caps(d->req, usc_map, d) < 0) {
            /* S5: "Invalid capabilities address", then "Invalid capabilities request" -> reset */
            usc_log(d, 1, "Invalid capabilities address");
            usc_needs_reset(d, "Invalid capabilities request");
            goto done;
        }
        d->n_caps++;
        if (usc_ld32(d->req + 4) != USC_IORET_SUCCESS) d->n_caps_refused++;
        usc_answer(d, USC_T1_LEN);
        goto done;
    case USC_ACT_ECHO:
        if (dec.type >= 32 || !(d->echo_logged & (1u << dec.type))) {
            if (dec.type < 32) d->echo_logged |= 1u << dec.type;
            usc_log(d, 1, "Invalid payload type: %u", dec.type);
        }
        d->n_echo++;
        usc_answer(d, d->chain.rlen);
        goto done;
    case USC_ACT_TRANSFORM:
        break;
    }
    /* type 2 */
    d->n_transform++;
    {
        uint64_t flags = usc_ld64(d->req + USC_T2_TSD_OFF + USC_TSD_FLAGS_OFF);
        for (int b = 0; b < 64; b++) if (flags >> b & 1) d->flagbit[b]++;
    }
    st = usc_prepare_transform(d->req, &t);
    if (st != USC_IORET_SUCCESS) {
        d->n_tx_status_nonzero++;
        usc_answer(d, USC_T2_LEN);
        goto done;
    }
    gen = d->gen;
    pthread_mutex_unlock(&d->m);
    pthread_rwlock_unlock(&d->mem);

    st = usc_exec_call(&d->x, &t, USC_EXEC_ANSWER_MS);   /* no lock held: bounded by T_ans */

    pthread_rwlock_rdlock(&d->mem);
    pthread_mutex_lock(&d->m);
    d->xs = d->x;
    if (d->gen != gen || d->stop || d->tearing_down) {
        d->n_dropped_stale++;       /* the device was reset meanwhile: the element no longer exists */
        goto done;
    }
    usc_set_status(d->req, st);
    if (st != USC_IORET_SUCCESS) d->n_tx_status_nonzero++;
    usc_answer(d, USC_T2_LEN);
done:
    pthread_mutex_unlock(&d->m);
    pthread_rwlock_unlock(&d->mem);
    return 1;
idle:
    pthread_mutex_unlock(&d->m);
    pthread_rwlock_unlock(&d->mem);
    return 0;
}

static void *usc_worker_main(void *arg)
{
    usc_dev *d = arg;
    pthread_mutex_lock(&d->m);
    for (;;) {
        while (!d->stop && !d->kick) pthread_cond_wait(&d->cv, &d->m);
        if (d->stop) break;
        d->kick = 0;
        pthread_mutex_unlock(&d->m);
        while (usc_serve_one(d)) {}
        pthread_mutex_lock(&d->m);
    }
    pthread_mutex_unlock(&d->m);
    return NULL;
}

static void usc_kick(usc_dev *d)    /* under m */
{
    d->kick = 1;
    pthread_cond_signal(&d->cv);
}

/* ---- BAR0: virtio-modern common config + ISR + notify (copied from the VT plugin, D-SC-1) ---- */
static uint64_t ld(const void *p, size_t n) { uint64_t v = 0; memcpy(&v, p, n < 8 ? n : 8); return v; }
static void st(void *p, size_t n, uint64_t v) { memcpy(p, &v, n < 8 ? n : 8); }

static void set64_part(uint64_t *field, unsigned byte, size_t w, uint64_t val)
{
    uint64_t f = *field;
    unsigned bit = byte * 8, i;
    for (i = 0; i < w && byte + i < 8; i++) {
        f &= ~((uint64_t)0xff << (bit + i * 8));
        f |= ((val >> (i * 8)) & 0xff) << (bit + i * 8);
    }
    *field = f;
}

static uint16_t usc_vector(uint64_t v) { return v < USC_MSIX_VECTORS ? (uint16_t)v : USC_NO_VECTOR; }

/* VIRTIO §3.1.1: FEATURES_OK only for a subset of the offered features that includes VERSION_1. */
static bool usc_features_ok(const usc_dev *d)
{
    return !(d->driver_features & ~d->device_features) && (d->driver_features & VIRTIO_F_VERSION_1);
}

static void usc_status_write(usc_dev *d, uint8_t v)
{
    if (!v) { usc_device_reset_locked(d); return; }
    v &= (uint8_t)~VIRTIO_STATUS_NEEDS_RESET;                 /* device-owned */
    if ((v & VIRTIO_STATUS_FEATURES_OK) && !(d->device_status & VIRTIO_STATUS_FEATURES_OK) && !usc_features_ok(d))
        v &= (uint8_t)~VIRTIO_STATUS_FEATURES_OK;            /* refused: the driver reads it back cleared */
    bool driver_ok_now = (v & VIRTIO_STATUS_DRIVER_OK) && !(d->device_status & VIRTIO_STATUS_DRIVER_OK);
    d->device_status = v;
    if (driver_ok_now) usc_kick(d);
}

static void usc_common_cfg(usc_dev *d, uint64_t off, char *buf, size_t n, bool wr)
{
    const uint16_t q = d->queue_select;
    usc_vq *vq = q < USC_QUEUES ? &d->vq : NULL;
    const uint64_t v = wr ? ld(buf, n) : 0;

#define RD(x) do { if (!wr) st(buf, n, (uint64_t)(x)); } while (0)
    switch (off) {
    case 0x00: if (wr) d->device_feature_select = (uint32_t)v; else RD(d->device_feature_select); break;
    case 0x04: RD(d->device_feature_select > 1 ? 0 : (d->device_features >> (d->device_feature_select ? 32 : 0)) & 0xffffffffu); break;
    case 0x08: if (wr) d->driver_feature_select = (uint32_t)v; else RD(d->driver_feature_select); break;
    case 0x0c:
        if (wr) {
            if (d->driver_feature_select <= 1 && !(d->device_status & VIRTIO_STATUS_FEATURES_OK)) {
                uint64_t shift = d->driver_feature_select ? 32 : 0;
                d->driver_features &= ~((uint64_t)0xffffffffu << shift);
                d->driver_features |= (v & 0xffffffffu) << shift;
            }
        } else RD(d->driver_feature_select > 1 ? 0 : (d->driver_features >> (d->driver_feature_select ? 32 : 0)) & 0xffffffffu);
        break;
    case 0x10: if (wr) d->msix_config = usc_vector(v); else RD(d->msix_config); break;
    case 0x12: RD(USC_QUEUES); break;
    case 0x14:
        if (wr) usc_status_write(d, (uint8_t)v);
        else RD(d->device_status | (d->needs_reset ? VIRTIO_STATUS_NEEDS_RESET : 0));
        break;
    case 0x15: RD(d->config_generation); break;
    case 0x16: if (wr) d->queue_select = (uint16_t)v; else RD(d->queue_select); break;
    case 0x18:
        if (wr) { if (vq && !vq->ready && v && v <= USC_VQ_MAX_SIZE && !(v & (v - 1))) vq->size = (uint16_t)v; }
        else RD(vq ? vq->size : 0);
        break;
    case 0x1a: if (wr) { if (vq) d->queue_msix = usc_vector(v); } else RD(vq ? d->queue_msix : USC_NO_VECTOR); break;
    case 0x1c:
        if (wr && vq) {
            if (v && !vq->ready) { vq->ready = 1; vq->last_avail = 0; vq->used_idx = 0; usc_kick(d); }
        } else RD(vq ? vq->ready : 0);
        break;
    case 0x1e: RD(vq ? q : 0); break;
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x27:
        if (wr) { if (vq && !vq->ready) set64_part(&vq->desc, (unsigned)(off - 0x20), n, v); }
        else RD(vq ? (vq->desc >> ((off - 0x20) * 8)) : 0);
        break;
    case 0x28: case 0x29: case 0x2a: case 0x2b: case 0x2c: case 0x2d: case 0x2e: case 0x2f:
        if (wr) { if (vq && !vq->ready) set64_part(&vq->avail, (unsigned)(off - 0x28), n, v); }
        else RD(vq ? (vq->avail >> ((off - 0x28) * 8)) : 0);
        break;
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: case 0x36: case 0x37:
        if (wr) { if (vq && !vq->ready) set64_part(&vq->used, (unsigned)(off - 0x30), n, v); }
        else RD(vq ? (vq->used >> ((off - 0x30) * 8)) : 0);
        break;
    default: if (!wr) memset(buf, 0, n); break;
    }
#undef RD
}

static ssize_t usc_bar0(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    usc_dev *d = g_dev;
    (void)ctx;
    if (!d || count > 8 || off < 0) return is_write ? (ssize_t)count : -1;
    pthread_mutex_lock(&d->m);
    if (off >= USC_CFG_COMMON && off < USC_CFG_COMMON + 0x40) {
        usc_common_cfg(d, (uint64_t)off - USC_CFG_COMMON, buf, count, is_write);
    } else if (off >= USC_CFG_ISR && off < USC_CFG_ISR + 0x1000) {
        if (!is_write) {
            uint8_t v = 0;
            if (d->irq_mode != PVG_IRQ_MODE_MSI) {      /* the read is the INTx acknowledgement (pvg-intx.h) */
                pvg_intx_ack(&d->line.intx, PVG_INTX_ACK_GPU);
                v = d->isr;
                d->isr = 0;
            }
            st(buf, count, v);
        }
    } else if (off >= USC_CFG_NOTIFY && off < USC_CFG_NOTIFY + USC_QUEUES * USC_NOTIFY_MULT) {
        if (is_write) usc_kick(d);
        else memset(buf, 0, count);
    } else if (!is_write) {
        memset(buf, 0, count);                       /* device config @0x8000 is empty */
    }
    pthread_mutex_unlock(&d->m);
    return (ssize_t)count;
}

static ssize_t usc_bar2(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    usc_dev *d = g_dev;
    (void)ctx;
    if (!d || off < 0 || (size_t)off + count > USC_BAR2_SIZE) return is_write ? (ssize_t)count : -1;
    pthread_mutex_lock(&d->m);
    if (is_write) memcpy(d->msix_bar + off, buf, count);
    else memcpy(buf, d->msix_bar + off, count);
    pthread_mutex_unlock(&d->m);
    return (ssize_t)count;
}

static int usc_add_caps(vfu_ctx_t *ctx, int with_msix)
{
    if (with_msix) {
        struct msixcap msix;
        memset(&msix, 0, sizeof msix);
        msix.hdr.id = PCI_CAP_ID_MSIX;
        msix.mxc.ts = USC_MSIX_VECTORS - 1;
        msix.mtab.tbir = USC_MSIX_BAR;
        msix.mtab.to = USC_MSIX_TABLE_OFF >> 3;
        msix.mpba.pbir = USC_MSIX_BAR;
        msix.mpba.pbao = USC_MSIX_PBA_OFF >> 3;
        if (vfu_pci_add_capability(ctx, 0, 0, &msix) < 0) return -1;
    }
    struct virtio_pci_cap c;
#define VCAP(type, boff, blen) do {                                     \
        memset(&c, 0, sizeof c);                                       \
        c.cap_vndr = PCI_CAP_ID_VNDR; c.cap_len = sizeof c;             \
        c.cfg_type = (type); c.bar = 0;                                 \
        c.offset = (uint32_t)(boff); c.length = (uint32_t)(blen);      \
        if (vfu_pci_add_capability(ctx, 0, 0, &c) < 0) return -1;      \
    } while (0)
    VCAP(VIRTIO_PCI_CAP_COMMON_CFG, USC_CFG_COMMON, 0x1000);
    VCAP(VIRTIO_PCI_CAP_ISR_CFG, USC_CFG_ISR, 0x1000);
    struct virtio_pci_notify_cap ncap;
    memset(&ncap, 0, sizeof ncap);
    ncap.cap.cap_vndr = PCI_CAP_ID_VNDR; ncap.cap.cap_len = sizeof ncap;
    ncap.cap.cfg_type = VIRTIO_PCI_CAP_NOTIFY_CFG; ncap.cap.bar = 0;
    ncap.cap.offset = USC_CFG_NOTIFY; ncap.cap.length = 0x1000;
    ncap.notify_off_multiplier = USC_NOTIFY_MULT;
    if (vfu_pci_add_capability(ctx, 0, 0, &ncap) < 0) return -1;
    VCAP(VIRTIO_PCI_CAP_DEVICE_CFG, USC_CFG_DEVICE, 0x1000);
    VCAP(VIRTIO_PCI_CAP_PCI_CFG, 0, 0);
#undef VCAP
    return 0;
}

static void usc_intx_state_cb(vfu_ctx_t *ctx, uint32_t start, uint32_t count, bool mask)
{
    usc_dev *d = g_dev;
    (void)ctx; (void)start; (void)count;
    if (!d) return;
    pthread_mutex_lock(&d->m);
    (void)pvg_irq_line_mask(&d->line, mask, !d->tearing_down, NULL);
    pthread_mutex_unlock(&d->m);
}

/* One whole `key=value` token of the args (the VT plugin's vt_arg).  1 found, 0 absent, -1 does not fit out. */
static int usc_arg(const char *args, const char *key, char *out, size_t cap)
{
    size_t kl = strlen(key);
    for (const char *p = args; p && *p;) {
        const char *end = strchr(p, ',');
        size_t n = end ? (size_t)(end - p) : strlen(p);
        if (n > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            size_t vl = n - kl - 1;
            if (vl >= cap) return -1;
            memcpy(out, p + kl + 1, vl);
            out[vl] = 0;
            return 1;
        }
        p = end ? end + 1 : NULL;
    }
    return 0;
}

static int usc_parse_args(usc_dev *d, const char *args, char *sock, size_t cap)
{
    char v[32];
    int r;
    d->irq_mode = PVG_IRQ_MODE_MSI;
    d->connect_ms = USC_DEFAULT_CONNECT_MS;
    if ((r = usc_arg(args, "executor-sock", sock, cap)) <= 0 || !sock[0]) return -EINVAL;
    if ((r = usc_arg(args, "connect-ms", v, sizeof v)) < 0) return -EINVAL;
    if (r) {
        char *e;
        unsigned long x = strtoul(v, &e, 10);
        if (!v[0] || *e || x > USC_MAX_CONNECT_MS) return -EINVAL;
        d->connect_ms = (int)x;
    }
    if ((r = usc_arg(args, "irq", v, sizeof v)) < 0) return -EINVAL;
    if (r) {
        if (!strcmp(v, "msix")) d->irq_mode = PVG_IRQ_MODE_MSI;
        else if (!strcmp(v, "intx")) d->irq_mode = PVG_IRQ_MODE_INTX;
        else if (!strcmp(v, "auto")) d->irq_mode = PVG_IRQ_MODE_AUTO;
        else return -EINVAL;
    }
    return 0;
}

static void usc_free(usc_dev *d)
{
    usc_exec_close(&d->x);
    pthread_rwlock_destroy(&d->mem);
    pthread_cond_destroy(&d->cv);
    pthread_mutex_destroy(&d->m);
    free(d);
}

static int usc_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    usc_dev *d;
    char sock[sizeof d->x.path + 1] = "";
    pthread_rwlockattr_t ra;
    int rc;

    if (!env || env->size < offsetof(qdp_host_env, host_ops) + sizeof(env->host_ops) || !env->host_ops ||
        env->host_ops->size < sizeof(qdp_host_ops))
        return -EINVAL;
    d = calloc(1, sizeof *d);
    if (!d) return -ENOMEM;
    d->host = env->host_ops;
    d->x.fd = d->xs.fd = -1;   /* usc_free() closes x.fd: never fd 0 of a calloc'd device refused before usc_exec_init */
    pthread_mutex_init(&d->m, NULL);
    pthread_cond_init(&d->cv, NULL);
    pthread_rwlockattr_init(&ra);
    pthread_rwlockattr_setkind_np(&ra, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
    pthread_rwlock_init(&d->mem, &ra);
    pthread_rwlockattr_destroy(&ra);
    d->device_features = USC_DEVICE_FEATURES;
    usc_device_reset_locked(d);
    d->gen = 0;

    if (usc_parse_args(d, args, sock, sizeof sock) < 0) {
        usc_log(d, 0, "refusing to offer the device: bad or missing plugin args (executor-sock= is mandatory; "
                      "connect-ms=0..%d; irq=msix|intx|auto)", USC_MAX_CONNECT_MS);
        usc_free(d);
        return -EINVAL;
    }
    if (usc_exec_init(&d->x, sock) < 0) {
        usc_log(d, 0, "refusing to offer the device: executor-sock path too long");
        usc_free(d);
        return -EINVAL;
    }
    /* design §4.3 (a) and (3): no device unless the executor is reachable and READY now (the USC1 hello) */
    rc = usc_exec_connect(&d->x, d->connect_ms);
    if (rc == -EAGAIN || rc == -EPROTO || rc == -ETIMEDOUT) {
        char why[64];
        if (rc == -ETIMEDOUT)
            snprintf(why, sizeof why, "hello unanswered within %d ms", USC_EXEC_ANSWER_MS);
        else if (d->x.hello_status == USC_EXEC_HELLO_NONE)
            snprintf(why, sizeof why, "malformed hello answer");
        else
            snprintf(why, sizeof why, "hello answered 0x%08x", d->x.hello_status);
        usc_log(d, 0, "refusing to offer the device: executor %s not ready within %d ms (%s)", sock, d->connect_ms,
                why);
        usc_free(d);
        return rc;
    }
    if (rc < 0) {
        usc_log(d, 0, "refusing to offer the device: executor %s not reachable within %d ms (%s)", sock,
                d->connect_ms, strerror(-rc));
        usc_free(d);
        return rc;
    }
    d->xs = d->x;

    if (vfu_pci_init(ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) goto fail;
    vfu_pci_set_id(ctx, USC_PCI_VENDOR, USC_PCI_DEVICE, USC_PCI_VENDOR, USC_PCI_DEVICE);
    vfu_pci_set_class(ctx, USC_PCI_CLASS, USC_PCI_SUBCLASS, 0x00);
    if (usc_add_caps(ctx, d->irq_mode != PVG_IRQ_MODE_INTX) < 0) goto fail;
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, USC_BAR0_SIZE, usc_bar0,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        goto fail;
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR2_REGION_IDX, USC_BAR2_SIZE, usc_bar2,
                         VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM, NULL, 0, -1, 0) < 0)
        goto fail;
    if (d->irq_mode != PVG_IRQ_MODE_INTX && vfu_setup_device_nr_irqs(ctx, VFU_DEV_MSIX_IRQ, USC_MSIX_VECTORS) < 0)
        goto fail;
    if (vfu_setup_device_nr_irqs(ctx, VFU_DEV_INTX_IRQ, 1) < 0) goto fail;
    pvg_irq_line_init(&d->line, d->irq_mode, ctx, d->host->irq_trigger, d->host->host);
    if (d->irq_mode != PVG_IRQ_MODE_MSI && vfu_setup_irq_state_callback(ctx, VFU_DEV_INTX_IRQ, usc_intx_state_cb) < 0)
        goto fail;

    g_dev = d;
    if (pthread_create(&d->worker, NULL, usc_worker_main, d) != 0) { g_dev = NULL; errno = EAGAIN; goto fail; }
    d->worker_started = 1;
    *priv = d;
    usc_log(d, 2, "%04x:%04x up (1 virtqueue, irq=%s, executor %s connected)", USC_PCI_VENDOR, USC_PCI_DEVICE,
            d->irq_mode == PVG_IRQ_MODE_INTX ? "intx" : d->irq_mode == PVG_IRQ_MODE_AUTO ? "auto" : "msix", sock);
    return 0;
fail:
    rc = errno ? -errno : -EINVAL;
    usc_log(d, 0, "device setup failed: %s", strerror(-rc));
    usc_free(d);
    return rc;
}

static void usc_teardown(void *priv)
{
    usc_dev *d = priv;
    if (!d) return;
    pthread_mutex_lock(&d->m);
    d->stop = 1;
    d->tearing_down = 1;
    pthread_cond_signal(&d->cv);
    pthread_mutex_unlock(&d->m);
    if (d->worker_started) pthread_join(d->worker, NULL);   /* an executor call in flight ends within T_ans */
    if (g_dev == d) g_dev = NULL;
    usc_free(d);
}

static int usc_reset(void *priv, vfu_reset_type_t type)
{
    usc_dev *d = priv;
    (void)type;
    if (!d) return 0;
    pthread_mutex_lock(&d->m);
    usc_device_reset_locked(d);
    pvg_irq_line_reset(&d->line);
    const uint64_t off = d->line.msi_disabled_raises - d->irqs_off_said;
    d->irqs_off_said = d->line.msi_disabled_raises;
    if (off) usc_log(d, 2, "device reset: %llu interrupt%s not raised, the client had switched them off", (unsigned long long)off, off == 1 ? "" : "s");
    pthread_mutex_unlock(&d->m);
    return 0;
}

static void usc_dma_register(void *priv, const qdp_dma_region *region)
{
    usc_dev *d = priv;
    pthread_mutex_lock(&d->m);
    if (d->n_regions < USC_MAX_REGIONS) d->regions[d->n_regions++] = *region;
    else usc_log(d, 1, "DMA region table full; region %#llx dropped", (unsigned long long)region->iova);
    pthread_mutex_unlock(&d->m);
}

static void usc_dma_unregister(void *priv, const qdp_dma_region *region)
{
    usc_dev *d = priv;
    pthread_mutex_lock(&d->m);
    for (int i = 0; i < d->n_regions; i++)
        if (d->regions[i].iova == region->iova && d->regions[i].len == region->len) {
            d->regions[i] = d->regions[--d->n_regions];
            break;
        }
    pthread_mutex_unlock(&d->m);
}

/* Guest memory map changes and resets run between these (host main loop).  The worker touches guest memory only
 * under `mem` shared and never holds it across an executor call, so quiesce waits at most for one element's
 * ring/buffer copies, never for the executor. */
static int usc_quiesce(void *priv)
{
    usc_dev *d = priv;
    if (!d || d->quiesced) return 0;
    pthread_rwlock_wrlock(&d->mem);
    d->quiesced = 1;
    return 0;
}

static void usc_resume(void *priv)
{
    usc_dev *d = priv;
    if (!d || !d->quiesced) return;
    d->quiesced = 0;
    pthread_rwlock_unlock(&d->mem);
}

static const char *usc_backend_report(void *priv, char *buf, size_t len)
{
    usc_dev *d = priv;
    size_t n;
    if (!d || !buf || !len) return NULL;
    pthread_mutex_lock(&d->m);
    n = (size_t)snprintf(buf, len,
        "uvg-scaler=%s executor=%s exec_sent=%llu exec_answered=%llu exec_timeouts=%llu exec_not_ready=%llu "
        "exec_protocol_errors=%llu exec_disconnects=%llu exec_connects=%llu exec_drained=%llu exec_hellos=%llu "
        "exec_hellos_refused=%llu exec_hello_status=0x%08x caps=%llu caps_refused=%llu transforms=%llu "
        "transform_status_nonzero=%llu echo=%llu resets=%llu stale=%llu needs_reset=%u",
        USC_VERSION, usc_exec_connected(&d->xs) ? "connected" : "down",
        (unsigned long long)d->xs.sent, (unsigned long long)d->xs.answered, (unsigned long long)d->xs.timeouts,
        (unsigned long long)d->xs.not_ready, (unsigned long long)d->xs.protocol_errors,
        (unsigned long long)d->xs.disconnects, (unsigned long long)d->xs.connects, (unsigned long long)d->xs.drained,
        (unsigned long long)d->xs.hellos, (unsigned long long)d->xs.hellos_refused, d->xs.hello_status,
        (unsigned long long)d->n_caps, (unsigned long long)d->n_caps_refused, (unsigned long long)d->n_transform,
        (unsigned long long)d->n_tx_status_nonzero, (unsigned long long)d->n_echo, (unsigned long long)d->n_resets,
        (unsigned long long)d->n_dropped_stale, d->needs_reset);
    for (int b = 0; b < 64 && n < len; b++)
        if (d->flagbit[b]) n += (size_t)snprintf(buf + n, len - n, " flagbit%d=%llu", b, (unsigned long long)d->flagbit[b]);
    if (n < len) {
        char t[512];
        pvg_irq_line_report(&d->line, t, sizeof t);
        n += (size_t)snprintf(buf + n, len - n, " %s", t);
    }
    if (n < len && d->last_reset_reason)
        (void)snprintf(buf + n, len - n, " last_reset_reason='%s'", d->last_reset_reason);
    pthread_mutex_unlock(&d->m);
    return buf;
}

static const qdp_device_ops ops = {
    .abi_version = QDP_ABI_VERSION,
    .name = "uvg-scaler",
    .version = USC_VERSION,
    .setup = usc_setup,
    .teardown = usc_teardown,
    .reset = usc_reset,
    /* design §4.3 (3a): the vfio-user socket appears only after setup() found the executor READY (qdp.h; audit
     * decision 20261219T135556Z finding 3) */
    .flags = QDP_F_PUBLISH_AFTER_SETUP,
    .quiesce = usc_quiesce,
    .resume = usc_resume,
    .dma_register = usc_dma_register,
    .dma_unregister = usc_dma_unregister,
    .backend_report = usc_backend_report,
};

__attribute__((visibility("default")))
const qdp_device_ops *qdp_plugin_v1(void) { return &ops; }
