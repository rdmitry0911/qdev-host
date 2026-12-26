/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/* pvg-intx: level-triggered INTx state of the uniq-vgpu device (see pvg-intx.h). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* libvfio-user.h needs loff_t (also under -std=c11 builds) */
#endif
#include "pvg-intx.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "pci_caps/msi.h"

void pvg_intx_reset(PvgIntx *x)
{
    memset(x, 0, sizeof(*x));
}

static bool pvg_intx_assert(PvgIntx *x)
{
    x->asserted = true;
    x->masked = true;                      /* automask until the client's UNMASK */
    x->signalled_seq = x->raise_seq;
    x->asserts++;
    return true;
}

bool pvg_intx_raise_cause(PvgIntx *x, bool gpu)
{
    x->raise_seq++;
    if (gpu) {
        x->gpu_raise_seq++;                /* a GPU-cause raise (.raise_irq): the GPU sub-line */
    } else {
        x->mapper_raise_seq++;             /* a mapper-cause raise (.iosfc_raise_irq): the mapper sub-line */
    }
    if (!x->masked && !x->asserted) {
        return pvg_intx_assert(x);
    }
    x->held++;                             /* outstanding until the next UNMASK decides */
    if (x->asserted && !x->client_masked) {
        x->redrives++;                     /* D-INTX-EXTERNAL-LEVEL-OVERWRITE A: drive the automasked level again */
        return true;
    }
    return false;                          /* a client MASK: no signal until its UNMASK (the trigger may be retiring) */
}

bool pvg_intx_redrive_due(PvgIntx *x, uint64_t now_ms)
{
    if (!x->asserted || x->client_masked) {
        /* deasserted (UNMASK, cancel, reset): nothing to drive; or the client's explicit MASK (R2, ruling
         * 20261221T162658Z item 2): the trigger fd may be retiring.  Disarmed: the UNMASK either leaves the line down
         * or asserts anew, and that assertion takes a fresh baseline. */
        x->redrive_armed = false;
        return false;
    }
    if (!x->redrive_armed || x->redrive_epoch != x->asserts) {
        x->redrive_armed = true;           /* a new assertion: baseline now */
        x->redrive_epoch = x->asserts;
        x->redrive_since_ms = now_ms;
        x->redrive_ticks = 0;
        return false;
    }
    if (x->redrive_ticks >= PVG_INTX_REDRIVE_CAP || now_ms - x->redrive_since_ms < PVG_INTX_REDRIVE_PERIOD_MS) {
        return false;
    }
    x->redrive_since_ms = now_ms;
    x->redrive_ticks++;
    x->timed_redrives++;
    return true;
}

int64_t pvg_intx_redrive_wait_ms(const PvgIntx *x, uint64_t now_ms)
{
    uint64_t elapsed;

    if (!x->asserted || x->client_masked) {
        return -1;                         /* nothing to time; an explicit MASK sleeps until the UNMASK wakes it */
    }
    if (!x->redrive_armed || x->redrive_epoch != x->asserts) {
        return 0;                          /* a new assertion: tick now to take its baseline */
    }
    if (x->redrive_ticks >= PVG_INTX_REDRIVE_CAP) {
        return -1;
    }
    elapsed = now_ms - x->redrive_since_ms;
    return elapsed >= PVG_INTX_REDRIVE_PERIOD_MS ? 0 : (int64_t)(PVG_INTX_REDRIVE_PERIOD_MS - elapsed);
}

bool pvg_intx_raise(PvgIntx *x)
{
    return pvg_intx_raise_cause(x, true);  /* GPU cause (uniq-vgpu .raise_irq, apple-videotoolbox) */
}

void pvg_intx_ack(PvgIntx *x, enum pvg_intx_ack_src src)
{
    if ((unsigned)src >= PVG_INTX_ACK_COUNT) {
        return;
    }
    x->ack_seq[src] = x->gpu_raise_seq;    /* the GPU sub-line's sequence: an ack covers the GPU raises so far */
    x->acked[src] = true;
}

int pvg_intx_ack_source(uint32_t bar0_offset)
{
    switch (bar0_offset) {
    case PVG_INTX_ACK_DISPLAY_IRQ:
        return PVG_INTX_ACK_DISPLAY;    /* 0x1014: display cause only */
    case PVG_INTX_ACK_EVENT_STAMPS:
        return PVG_INTX_ACK_STAMPS;     /* 0x1018: completion-stamp cause only */
    case PVG_INTX_ACK_RING_RD:
        return PVG_INTX_ACK_MAPPER;
    default:
        return -1;
    }
}

/* The GPU sub-line is serviced: every GPU read-and-clear cause (DISPLAY 0x1014, STAMPS 0x1018) that has ever been
 * read did so at/after the last GPU raise, and at least one has.  The GPU's 0x1014 and 0x1018 are two DISTINCT
 * read-and-clear causes: reading one does not acknowledge the other (R19 / D-INTX-ACK-SOURCE-MERGE).  The comparison
 * is against gpu_raise_seq (GPU-cause raises only), NOT raise_seq: a mapper raise on the shared line must not make a
 * serviced GPU interrupt look stale (that is the mapper's B'' peek, pvg_irq_line_mask_sampled / cause_pending; the
 * mapper's RING_RD 0x1250 is a MONOTONIC COUNTER, not a read-and-clear cause -- decompile AppleParavirtIOSurface
 * device_interrupt_gated @0xfffffe0008500740).  An unread GPU cause (nothing read yet, or a stamp that landed after
 * the handler's read) is not acknowledged and the GPU sub-line is pending. */
static bool pvg_intx_gpu_acked(const PvgIntx *x)
{
    bool any = false;

    for (int i = PVG_INTX_ACK_DISPLAY; i <= PVG_INTX_ACK_STAMPS; i++) {   /* GPU read-and-clear causes only */
        if (!x->acked[i]) {
            continue;
        }
        any = true;
        if (x->ack_seq[i] < x->gpu_raise_seq) {
            return false;                                 /* that GPU cause is unread for the last GPU raise */
        }
    }
    return any;
}

void pvg_intx_cancel_assert(PvgIntx *x)
{
    if (x->asserted) {
        x->asserted = false;
        x->masked = false;
        x->asserts--;
    }
}

bool pvg_intx_set_mask(PvgIntx *x, bool mask)
{
    return pvg_intx_set_mask_pending(x, mask, false);
}

bool pvg_intx_set_mask_pending(PvgIntx *x, bool mask, bool cause_pending)
{
    if (mask) {
        x->masked = true;
        x->client_masked = true;           /* explicit: no trigger write until the UNMASK (or a line reset) */
        return false;
    }
    x->client_masked = false;
    /* UNMASK: the client has deasserted the line (EOI) and unmasked the source.  A level line stays asserted
     * while its condition is pending -- a raise no source has acknowledged -- independent of whether a newer
     * raise arrived after the last assertion: the asserted raise's own cause can still be unread (e.g. an
     * EVENT_STAMPS edge that landed just after the guest's 0x1018 read; R19, D-ARM64-INTX-REASSERT). */
    x->masked = false;
    x->asserted = false;
    if (!cause_pending) {
        if (x->gpu_raise_seq == 0) {
            return false;                  /* no GPU raise: the GPU sub-line is not pending (the mapper sub-line is
                                            * decided by cause_pending, false here) */
        }
        if (pvg_intx_gpu_acked(x)) {
            x->signalled_seq = x->raise_seq;   /* every GPU read-and-clear cause was read at/after the last GPU raise */
            x->suppressed++;
            return false;
        }
    }
    /* a raise no handler has acknowledged, or (B'') a cause the guest has provably not read: a level line is still
     * asserted after its EOI */
    x->reasserts++;
    return pvg_intx_assert(x);
}

/* ------------------------------------------------------------------------------------------------------------ */
void pvg_irq_line_init(PvgIrqLine *l, int mode, vfu_ctx_t *ctx, pvg_irq_trigger_fn trigger, void *host)
{
    memset(l, 0, sizeof(*l));
    l->mode = mode;
    l->ctx = ctx;
    l->trigger = trigger;
    l->host = host;
    l->index = -1;
}

int pvg_irq_line_setup(PvgIrqLine *l, vfu_dev_irq_state_cb_t *cb)
{
    struct msicap msi = {
        .hdr = { .id = PCI_CAP_ID_MSI },
        .mc = { .c64 = 1 },      /* 1 vector (mmc 0), 64-bit, no per-vector mask */
    };

    if (l->mode != PVG_IRQ_MODE_INTX &&
        (vfu_pci_add_capability(l->ctx, 0, 0, &msi) < 0 || vfu_setup_device_nr_irqs(l->ctx, VFU_DEV_MSI_IRQ, 1) < 0)) {
        return -errno;
    }
    if (l->mode != PVG_IRQ_MODE_MSI &&
        (vfu_setup_device_nr_irqs(l->ctx, VFU_DEV_INTX_IRQ, 1) < 0 ||          /* INTA# in config space */
         vfu_setup_irq_state_callback(l->ctx, VFU_DEV_INTX_IRQ, cb) < 0)) {
        return -errno;
    }
    return 0;
}

bool pvg_irq_line_is_intx(PvgIrqLine *l, bool *changed)
{
    int idx;

    if (changed) {
        *changed = false;
    }
    if (l->mode == PVG_IRQ_MODE_MSI || !l->ctx) {
        return false;
    }
    idx = vfu_irq_trigger_index(l->ctx);
    if (idx != l->index) {
        if (idx == VFU_DEV_INTX_IRQ) {
            pvg_intx_reset(&l->intx);   /* the client enabled INTx: line deasserted, unmasked */
        }
        l->index = idx;
        l->gen++;                       /* L93 R3: either direction is a new line generation ... */
        l->fail.open = false;           /* ... and ends the failure episode (history kept) */
        if (changed) {
            *changed = true;
        }
    }
    return idx == VFU_DEV_INTX_IRQ;
}

/* L93: the result of an INTx trigger (the line state is never changed here).  A success, like a new line generation
 * (a line reset or an observed trigger-index change), closes the failure episode; a failure opens one if none is open and is due for logging when it is the first of its
 * episode, one of its first 10, or every 60th. */
static int pvg_irq_line_note(PvgIrqLine *l, int rc, int path)
{
    PvgIntxFail *f = &l->fail;

    if (rc >= 0) {
        f->open = false;
        return rc;
    }
    f->total++;
    f->last_err = -rc;
    f->last_path = path;
    f->last_seq = l->intx.raise_seq;
    f->last_asserts = l->intx.asserts;
    f->last_gen = l->gen;
    if (!f->open) {
        f->episode++;
        f->in_episode = 0;
        f->open = true;
    }
    f->in_episode++;
    if (f->in_episode == 1 || f->in_episode <= 10 || f->in_episode % 60 == 0) {
        f->log_pending = true;
    }
    return rc;
}

static int pvg_irq_line_raise_impl(PvgIrqLine *l, uint32_t vector, bool *intx, int path, bool gpu)
{
    bool is_intx = pvg_irq_line_is_intx(l, NULL);

    if (intx) {
        *intx = is_intx;
    }
    if (is_intx) {
        return pvg_intx_raise_cause(&l->intx, gpu) ? pvg_irq_line_note(l, l->trigger(l->host, 0), path) : 0;
    }
    /* D-PVG-MSI-DISABLED-RAISE: an MSI-only function whose MSI the client has not enabled does not signal (PCI LB
     * 3.0 6.8.1.3; QEMU hw/display/apple-gfx-pci.m apple_gfx_pci_raise_interrupt: msi_notify only if msi_enabled,
     * otherwise nothing and no replay).  The client's enable is its MSI trigger eventfd (QEMU vfio_msi_enable), so
     * the trigger index says it (MSI-X counts as enabled too: the apple-videotoolbox device's irq=msix mode shares
     * PVG_IRQ_MODE_MSI).  Not a failed trigger: counted apart from the host's "irqs dropped". */
    if (l->mode == PVG_IRQ_MODE_MSI && l->ctx) {
        int idx = vfu_irq_trigger_index(l->ctx);

        if (idx != VFU_DEV_MSI_IRQ && idx != VFU_DEV_MSIX_IRQ) {
            l->msi_disabled_raises++;
            return PVG_IRQ_NOT_SIGNALLED;
        }
    }
    return l->trigger(l->host, vector);
}

int pvg_irq_line_raise_from(PvgIrqLine *l, uint32_t vector, bool *intx, int path)
{
    return pvg_irq_line_raise_impl(l, vector, intx, path, true);   /* GPU cause (release, held raise: default) */
}

int pvg_irq_line_raise_cause(PvgIrqLine *l, uint32_t vector, bool *intx, bool gpu)
{
    return pvg_irq_line_raise_impl(l, vector, intx, PVG_INTX_PATH_RAISE, gpu);
}

int pvg_irq_line_raise(PvgIrqLine *l, uint32_t vector, bool *intx)
{
    return pvg_irq_line_raise_from(l, vector, intx, PVG_INTX_PATH_RAISE);
}

int pvg_irq_line_release_pending(PvgIrqLine *l, bool pending, bool *intx)
{
    if (intx) {
        *intx = false;
    }
    if (!pending) {
        return 0;
    }
    return pvg_irq_line_raise_from(l, 0, intx, PVG_INTX_PATH_RELEASE);
}

int pvg_irq_line_redrive_tick(PvgIrqLine *l, uint64_t now_ms)
{
    if (l->mode == PVG_IRQ_MODE_MSI || !pvg_irq_line_is_intx(l, NULL) || !pvg_intx_redrive_due(&l->intx, now_ms)) {
        return 0;
    }
    return pvg_irq_line_note(l, l->trigger(l->host, 0), PVG_INTX_PATH_REDRIVE);
}

int64_t pvg_irq_line_redrive_wait_ms(const PvgIrqLine *l, uint64_t now_ms)
{
    if (l->mode == PVG_IRQ_MODE_MSI || l->index != VFU_DEV_INTX_IRQ) {
        return -1;
    }
    return pvg_intx_redrive_wait_ms(&l->intx, now_ms);
}

bool pvg_irq_line_take_fail_log(PvgIrqLine *l, PvgIntxFail *snap)
{
    bool due = l->fail.log_pending;

    if (snap) {
        *snap = l->fail;
    }
    l->fail.log_pending = false;
    return due;
}

const char *pvg_intx_path_name(int path)
{
    return path == PVG_INTX_PATH_RAISE ? "raise" : path == PVG_INTX_PATH_UNMASK ? "unmask" :
           path == PVG_INTX_PATH_RELEASE ? "release" : path == PVG_INTX_PATH_REDRIVE ? "redrive" : "none";
}

const char *pvg_irq_line_route_name(const PvgIrqLine *l)
{
    return l->index == VFU_DEV_INTX_IRQ ? "intx" : l->index == VFU_DEV_MSI_IRQ ? "msi" :
           l->index == VFU_DEV_MSIX_IRQ ? "msix" : "none";
}

int pvg_irq_line_report(const PvgIrqLine *l, char *buf, size_t len)
{
    const PvgIntxFail *f = &l->fail;

    return snprintf(buf, len,
                    "intx_fail_total=%" PRIu64 " intx_fail_episode=%" PRIu64 " intx_fail_open=%d intx_fail_in_episode=%"
                    PRIu64 " intx_fail_last_errno=%d intx_fail_last_path=%s intx_fail_last_seq=%" PRIu64
                    " intx_fail_last_asserts=%" PRIu64 " intx_asserted=%d intx_masked=%d intx_trigger_index=%s"
                    " intx_line_gen=%" PRIu64 " intx_fail_last_gen=%" PRIu64,
                    f->total, f->episode, f->open, f->in_episode, f->last_err, pvg_intx_path_name(f->last_path),
                    f->last_seq, f->last_asserts, l->intx.asserted, l->intx.masked, pvg_irq_line_route_name(l),
                    l->gen, f->last_gen);
}

int pvg_irq_line_irq_report(const PvgIrqLine *l, char *buf, size_t len)
{
    return snprintf(buf, len, "irq_msi_disabled_raises=%" PRIu64, l->msi_disabled_raises);
}

void pvg_irq_line_bar0_read(PvgIrqLine *l, uint32_t offset)
{
    int src;

    if (l->mode == PVG_IRQ_MODE_MSI || (src = pvg_intx_ack_source(offset)) < 0) {
        return;
    }
    pvg_intx_ack(&l->intx, (enum pvg_intx_ack_src)src);
}

int pvg_irq_line_mask(PvgIrqLine *l, bool mask, bool can_signal, bool *deferred)
{
    return pvg_irq_line_mask_sampled(l, mask, can_signal, deferred, NULL);
}

void pvg_irq_line_reset(PvgIrqLine *l)
{
    pvg_intx_reset(&l->intx);
    l->index = -1;
    l->gen++;               /* L93 R3: a new line generation */
    l->fail.open = false;   /* L93: the episode ends; its history is kept */
    l->mapper_known = false;   /* B'': a new client or a reset device: the guest's observed RING_RD is not known */
    l->mapper_ever_known = false;   /* ... and no mapper baseline has been established since this reset */
}

/* D-ARM64-WAKE-WS-HANG B'' (pvg-intx.h, PvgIrqLine.mapper_*): the mapper's completion level IS the device state the
 * stock arm64e handler reads -- RING_RD (0x1250) above the value it last stored to its mirror this+0x150.  25G342
 * IOSurfaceParavirtMapperDevice device_interrupt_gated @0x6fc0 does ONE 64-bit RING_RD load (0x6fd0), compares it with
 * this+0x150 (0x6fd4 b.ls return), and updates the mirror (0x6fe0 str) only when it advanced; the bring-up zero store
 * is 0x6e60 (`str xzr`).  An observation is taken only on the applicable MMIO terminal (12-11 ruling condition 1): a
 * served 64-bit read, or the bring-up zero store QMetal accepted (admitted, readback 0: Mapper::mmio_write(REG_RING_RD)
 * stores only while no ring is mapped).  The stock guest makes NO other RING_RD access, so a refused 64-bit read and a
 * 4-byte access -- which no stock handler issues -- leave the last valid observation UNCHANGED (R5, consult
 * 20261219 F1-min; supersedes r3/r4's "unknown", which let the seq fallback count legacy iosfc raises as ring work).
 * Any other store leaves the observation unchanged. */
void pvg_irq_line_mapper_load(PvgIrqLine *l, bool served, uint64_t value)
{
    if (l->mode == PVG_IRQ_MODE_MSI) {
        return;
    }
    if (!served) {
        /* R5: a refused 64-bit read (all-ones reply) is no counter value and no stock access: the last valid
         * observation stands.  Log-only (behavior-neutral): count the non-stock refused read (R20e expects 0). */
        l->mapper_refused_reads++;
        return;
    }
    /* R20e log-only (behavior-neutral): mapper raises since the last served read that did NOT advance RING_RD are
     * legacy iosfc callbacks (EFI MAP_ADDR 0x121C / resume replay; they raise through .iosfc_raise_irq with no ring
     * completion -- qmu_session.cpp:37595/37664, :36661).  Each ring completion is 1 raise : 1 RING_RD advance
     * (Mapper::run_ring: ring_rd_counter_ += 1; raise), so (raises since the last ack) - (RING_RD advance since the
     * last observation) is the legacy count.  Computed before the ack/observation update (mapper_seen and
     * mapper_ack_seq both start at 0, so the first served read counts pre-baseline legacy raises too); RING_RD is
     * monotonic, so value >= mapper_seen outside a reset window.  R20e expects 0. */
    if (value >= l->mapper_seen) {
        uint64_t raises = l->intx.mapper_raise_seq - l->intx.mapper_ack_seq;
        uint64_t advance = value - l->mapper_seen;

        if (raises > advance) {
            l->mapper_raise_ring_unchanged += raises - advance;
        }
    }
    l->mapper_known = true;
    l->mapper_seen = value;
    l->mapper_ever_known = true;                 /* a baseline exists now; the B'' peek has a reference */
    l->intx.mapper_ack_seq = l->intx.mapper_raise_seq;   /* the guest read RING_RD: the mapper sub-line is acked */
}

void pvg_irq_line_mapper_store(PvgIrqLine *l, bool admitted, uint64_t value, bool readback_valid, uint64_t readback)
{
    if (l->mode == PVG_IRQ_MODE_MSI || !admitted || value != 0 || !readback_valid || readback != 0) {
        return;
    }
    l->mapper_known = true;
    l->mapper_ever_known = true;                     /* the bring-up zero store establishes the baseline */
    l->mapper_seen = 0;
    l->intx.mapper_ack_seq = l->intx.mapper_raise_seq;
}

void pvg_irq_line_mapper_partial(PvgIrqLine *l)
{
    if (l->mode == PVG_IRQ_MODE_MSI) {
        return;
    }
    /* R5 (consult 20261219 F1-min): a 4-byte RING_RD access is never the stock handler -- 25G342 touches +0x1020
     * only with 64-bit accesses (0x6e60 `str xzr` bring-up, 0x6fd0 `ldr x` in device_interrupt_gated) and writes its
     * mirror this+0x150 only at 0x6fe0.  A half-counter read cannot change the guest-stored observation, so the saved
     * value is UNCHANGED (no "unknown").  Log-only (behavior-neutral): count the non-stock 4-byte access (R20e
     * expects 0). */
    l->mapper_partial_reads++;
}

bool pvg_irq_line_mapper_sample_begin(PvgIrqLine *l, bool mask, PvgMapperSample *smp)
{
    memset(smp, 0, sizeof(*smp));
    if (mask || l->mode == PVG_IRQ_MODE_MSI || !l->mapper_known) {
        return false;
    }
    smp->due = true;
    smp->gen = l->gen;
    return true;
}

int pvg_irq_line_mask_sampled(PvgIrqLine *l, bool mask, bool can_signal, bool *deferred, const PvgMapperSample *smp)
{
    bool pending = false, by_rule;

    if (deferred) {
        *deferred = false;
    }
    if (!pvg_irq_line_is_intx(l, NULL)) {      /* may start a new INTx state and generation: a sample from before */
        return 0;                             /* it is discarded below */
    }
    if (!mask && smp && smp->due && smp->valid && l->mapper_known && smp->gen == l->gen) {
        /* B'' peek (the precise mapper level): a completion the guest has not observed (RING_RD above the value it
         * last read).  The mapper doorbell drains in-line on the dispatcher thread that also runs this UNMASK, so no
         * mapper completion lands between the sample and now; a non-mapper raise in that interval is decided by the
         * GPU raise/ack rule below. */
        pending = smp->ring_rd > l->mapper_seen;
    } else if (!mask) {
        /* No valid full RING_RD observation for the precise peek.  R5 keeps the saved observation across non-stock
         * accesses (a 4-byte read and a refused 64-bit read no longer clear mapper_known; only a line reset does),
         * so this branch is reached ONLY for:
         *   - no baseline yet (mapper_ever_known false; the first-frame WindowServer hang, the mapper analogue of
         *     R19) -- unreachable under the stock order (the bring-up zero store at 0x6e60 precedes the mapper IES
         *     enable);
         *   - an UNSERVED sample (smp->valid false: a retired / no-host-work device could not read RING_RD now);
         *   - a STALE-generation sample (smp->gen != l->gen: an INTx re-enable between the sample and the decision).
         * Fall back to the sequence rule -- a mapper raise the guest has not acknowledged by the RING_RD read that
         * would set/advance the baseline (mapper_raise_seq > mapper_ack_seq) is still asserted on its own sub-line.
         * Each of these states ends at the next served 64-bit read (which sets mapper_ack_seq, pvg-intx.c mapper_load).
         * This count cannot distinguish a legacy iosfc raise (EFI MAP_ADDR / resume; no RING_RD advance) from a ring
         * completion and so may over-assert in these bounded windows; the exact device peek above is immune and
         * governs the steady state.  (R5 fix for the r4 legacy-callback over-assert, auditor HOLD 20261219T105747Z:
         * r4 reached this fallback after every partial/refused observation and counted legacy MAP_ADDR raises as ring
         * work, re-asserting at every EOI.) */
        pending = l->intx.mapper_raise_seq > l->intx.mapper_ack_seq;
    }
    by_rule = l->intx.gpu_raise_seq != 0 && !pvg_intx_gpu_acked(&l->intx);
    if (!pvg_intx_set_mask_pending(&l->intx, mask, pending)) {
        return 0;
    }
    if (!mask && pending && !by_rule) {
        l->mapper_reasserts++;              /* an additional re-assert decision, counted before signalling */
    }
    if (can_signal) {
        return pvg_irq_line_note(l, l->trigger(l->host, 0), PVG_INTX_PATH_UNMASK);
    }
    pvg_intx_cancel_assert(&l->intx);
    if (deferred) {
        *deferred = true;
    }
    return 0;
}
