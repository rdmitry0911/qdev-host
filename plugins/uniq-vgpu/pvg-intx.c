/* SPDX-License-Identifier: GPL-2.0-or-later */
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

bool pvg_intx_raise(PvgIntx *x)
{
    x->raise_seq++;
    if (!x->masked && !x->asserted) {
        return pvg_intx_assert(x);
    }
    x->held++;                             /* outstanding until the next UNMASK decides */
    return false;
}

void pvg_intx_ack(PvgIntx *x, enum pvg_intx_ack_src src)
{
    if ((unsigned)src >= PVG_INTX_ACK_COUNT) {
        return;
    }
    x->ack_seq[src] = x->raise_seq;
    x->acked[src] = true;
}

int pvg_intx_ack_source(uint32_t bar0_offset)
{
    switch (bar0_offset) {
    case PVG_INTX_ACK_DISPLAY_IRQ:
    case PVG_INTX_ACK_EVENT_STAMPS:
        return PVG_INTX_ACK_GPU;
    case PVG_INTX_ACK_RING_RD:
        return PVG_INTX_ACK_MAPPER;
    default:
        return -1;
    }
}

/* Every source that has ever acknowledged did so after the last raise (and at least one has). */
static bool pvg_intx_all_acked(const PvgIntx *x)
{
    bool any = false;

    for (int i = 0; i < PVG_INTX_ACK_COUNT; i++) {
        if (!x->acked[i]) {
            continue;
        }
        any = true;
        if (x->ack_seq[i] < x->raise_seq) {
            return false;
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
        return false;
    }
    /* UNMASK: the client has deasserted the line (EOI) and unmasked the source. */
    x->masked = false;
    x->asserted = false;
    if (!cause_pending) {
        if (x->raise_seq == x->signalled_seq) {
            return false;                  /* no raise since the last assertion */
        }
        if (pvg_intx_all_acked(x)) {
            x->signalled_seq = x->raise_seq;   /* the handlers read every cause: stay deasserted */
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

int pvg_irq_line_raise_from(PvgIrqLine *l, uint32_t vector, bool *intx, int path)
{
    bool is_intx = pvg_irq_line_is_intx(l, NULL);

    if (intx) {
        *intx = is_intx;
    }
    if (is_intx) {
        return pvg_intx_raise(&l->intx) ? pvg_irq_line_note(l, l->trigger(l->host, 0), path) : 0;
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
           path == PVG_INTX_PATH_RELEASE ? "release" : "none";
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
}

/* D-ARM64-WAKE-WS-HANG B'' (pvg-intx.h, PvgIrqLine.mapper_*): the mapper's completion level from the value the
 * guest last observed in RING_RD.  Only 64-bit accesses record it: the stock arm64e mapper reads and writes RING_RD
 * with single 64-bit accesses (device_interrupt_gated @0xfffffe0008500740, its bring-up stores); a 4-byte access
 * sees half of the counter, so the value becomes unknown and the line falls back to the raise/ack decision. */
void pvg_irq_line_bar0_served(PvgIrqLine *l, uint32_t offset, unsigned size, uint64_t value, bool is_write)
{
    (void)is_write;   /* the value read (the guest now holds it) or written (the bring-up store) */
    if (l->mode == PVG_IRQ_MODE_MSI || offset != PVG_INTX_ACK_RING_RD) {
        return;
    }
    if (size != 8) {
        l->mapper_known = false;
        return;
    }
    l->mapper_known = true;
    l->mapper_seen = value;
}

/* 12-11 ruling condition 1, RED commit: the observation API with the reviewed head's (8d70ca4) semantics - every
 * 64-bit payload observed, whether served, refused or ignored.  The GREEN commit replaces them. */
void pvg_irq_line_mapper_load(PvgIrqLine *l, bool served, uint64_t value)
{
    (void)served;
    pvg_irq_line_bar0_served(l, PVG_INTX_ACK_RING_RD, 8, value, false);
}

void pvg_irq_line_mapper_store(PvgIrqLine *l, bool admitted, uint64_t value, bool readback_valid, uint64_t readback)
{
    (void)admitted; (void)readback_valid; (void)readback;
    pvg_irq_line_bar0_served(l, PVG_INTX_ACK_RING_RD, 8, value, true);
}

void pvg_irq_line_mapper_partial(PvgIrqLine *l)
{
    pvg_irq_line_bar0_served(l, PVG_INTX_ACK_RING_RD, 4, 0, false);
}

bool pvg_irq_line_mapper_sample_begin(PvgIrqLine *l, bool mask, PvgMapperSample *smp)
{
    memset(smp, 0, sizeof(*smp));
    if (mask || l->mode == PVG_IRQ_MODE_MSI || !l->mapper_known) {
        return false;
    }
    smp->due = true;
    smp->raise_seq = l->intx.raise_seq;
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
        /* a completion the guest has not observed; or a raise between the sample and now, whose completion the
         * sample may have missed (QMetal advances RING_RD before raising): conservatively pending */
        pending = smp->ring_rd > l->mapper_seen || l->intx.raise_seq != smp->raise_seq;
    }
    by_rule = l->intx.raise_seq != l->intx.signalled_seq && !pvg_intx_all_acked(&l->intx);
    if (!pvg_intx_set_mask_pending(&l->intx, mask, pending)) {
        return 0;
    }
    if (!mask && pending && !by_rule) {
        l->mapper_reasserts++;              /* a re-assert the raise/ack rule alone would not have made */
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
