/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * pvg_intx_xnu_model_test: storm/loss model of the arm64 F5 INTx path (D-ARM64-WAKE-WS-HANG, B'').
 *
 * Production code under test: qdev-host's INTx line, plugins/uniq-vgpu/pvg-intx.c (pvg_irq_line_raise,
 * pvg_irq_line_bar0_read, and, unless PVG_MODEL_MAIN, pvg_irq_line_mapper_load / _store /
 * pvg_irq_line_mapper_sample_begin / pvg_irq_line_mask_sampled; with PVG_MODEL_MAIN, main 1737bb5's
 * pvg_irq_line_mask).
 *
 * Boundary doubles (explicit scope; NOT guest, KVM, GPU or end-to-end evidence):
 *   - libvfio-user: vfu_irq_trigger_index() = INTx (the client enabled INTx); the setup entry points abort.
 *   - The plugin glue (uniq-vgpu.c): a 4-byte read of 0x1018 is acknowledged before it is served; the stock mapper's
 *     8-byte RING_RD read takes the mapper-window qword path (no acknowledgement; B'' records the value served);
 *     the INTx UNMASK samples RING_RD before deciding (B'').  Same thread, so one model step.
 *   - QMetal: RING_RD += 1 then raise_irq per mapper command (qmu_iosurface_mapper.cpp run_ring); the GPU's
 *     EVENT_STAMPS as ONE read-and-clear register (the two-register stamp/display interleaving is separate debt,
 *     D-INTX-ACK-SOURCE-MERGE, out of this model's scope).
 *   - KVM: the device's trigger is an irqfd with resample (kvm_set_irq level 1); a level SPI is delivered while
 *     enabled, high and not active (vgic-v3.c populate_lr: no pending+active for a level software interrupt); the
 *     guest's EOI deactivates, the EOI maintenance interrupt runs irqfd_resampler_ack (level 0, resamplefd), and
 *     qdev-host later handles the resamplefd as an UNMASK (Linux v6.14 vgic-v3.c:107-147, eventfd.c:42-89).
 *   - The guest: AppleARMGIC 25G83 handleInterrupt @0xfffffe0007ebc040 (a fire on a soft-disabled vector:
 *     disableVectorHard + EOI, no handler; otherwise the handler, then EOI) and enableVector (ISENABLER);
 *     XNU xnu-12377.121.6 IOInterruptController::enableInterrupt/disableInterrupt (:296-355, soft then lazy hard)
 *     and IOSharedInterruptController (:587-588 init, :640-660 registerInterrupt soft-disabled, :734-764 enable,
 *     :767-797 disable, :808-850 handleInterrupt: dispatch to enabled sources, then disable the parent while any
 *     source is disabled); three consumers of the F5 shared SPI 0x25 (DT flags 1 = level, getInterruptType):
 *     the GPU and the mapper as IOInterruptEventSource (autoDisable: disable + signal; checkForWork: action, then
 *     enable unless explicitly disabled; IOInterruptEventSource.cpp:144, 387-439, 477-512), uniq-vgpu-gl as an
 *     IOFilterInterruptEventSource whose filter claims only with GL work (none modelled: it never claims).
 *   - The actions: the GPU reads 0x1018; the mapper's device_interrupt_gated (25G83 @0xfffffe0008500740) reads
 *     RING_RD with one 64-bit load and consumes it when above its saved value (this+0x150).
 *
 * Checks: no cause is left unread at quiescence (a lost completion); fires <= 4 per raise (at most 3 extra fires
 * per raise episode) for one raise from rest, and fires <= 4 * raises over random walks; the drain after the last
 * raise ends (no storm).
 *
 * M4 (L165, D-ARM64-FIRSTFRAME-HANG-RESIDUAL, 2026-12-20): consumer independence.  Reference contract: QEMU
 * hw/vmapple/vmapple.c gives the stock GPU and the stock IOSurface mapper SEPARATE interrupt lines (irqmap
 * VMAPPLE_APV_GFX 0x11, VMAPPLE_APV_IOSFC 0x10; apple-gfx-mmio.m irq_gfx / irq_iosfc), so a GPU event source that
 * stays disabled (its work-loop action does not end) cannot keep a mapper completion from being delivered.  With
 * the one shared level INTx (SPI 0x25: XNU IOSharedInterruptController keeps the parent disabled while
 * vectorsEnabled != vectorsRegistered, xnu-12377.121.6 IOInterruptController.cpp:845-849) it can: M4 is RED by
 * design until each stock consumer has its own line.  M4b (expected GREEN) shows that the same completion is
 * delivered once the GPU action ends, so M4's loss is the cross-consumer gating, not a host-side loss.
 */
#define _GNU_SOURCE
#include "pvg-intx.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int vfu_irq_trigger_index(vfu_ctx_t *c) { (void)c; return VFU_DEV_INTX_IRQ; }
int vfu_setup_device_nr_irqs(vfu_ctx_t *c, enum vfu_dev_irq_type t, uint32_t n) { (void)c; (void)t; (void)n; abort(); }
int vfu_setup_irq_state_callback(vfu_ctx_t *c, enum vfu_dev_irq_type t, vfu_dev_irq_state_cb_t *cb)
{ (void)c; (void)t; (void)cb; abort(); }
ssize_t vfu_pci_add_capability(vfu_ctx_t *c, size_t p, int f, void *d) { (void)c; (void)p; (void)f; (void)d; abort(); }

static int checks, failures;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failures++; printf("FAIL: " __VA_ARGS__); putchar('\n'); } } while (0)

enum { C_GPU, C_MAPPER, C_GL, C_N };

typedef struct {
    /* device: qdev-host's production line + the QMetal doubles */
    PvgIrqLine line;
    char ctx_token;
    uint64_t ring_rd;          /* QMetal Mapper ring_rd_counter_ */
    unsigned gpu_status;       /* EVENT_STAMPS, read-and-clear */
    uint64_t raises, asserts;
    /* KVM: the level SPI and the resampler */
    bool level, enabled, active, resample;
    uint64_t fires, dropped;
    /* guest: AppleARMGIC vector of SPI 0x25 */
    bool soft, hard;
    /* guest: IOSharedInterruptController */
    bool src_soft[C_N];
    int vectors_enabled, vectors_registered;
    bool controller_disabled;
    /* guest: the event sources */
    unsigned produced[C_N], consumed[C_N];
    bool explicit_disable[C_N];
    uint64_t mapper_saved;     /* device_interrupt_gated's this+0x150 */
} Model;

static int m_trigger(void *host, uint32_t sub)
{
    Model *m = host;

    (void)sub;
    m->level = true;           /* irqfd_inject with a resampler: kvm_set_irq(..., 1) */
    m->asserts++;
    return 0;
}

/* ---- plugin glue doubles ---- */
static unsigned glue_read_gpu(Model *m)
{
    unsigned v;

    pvg_irq_line_bar0_read(&m->line, PVG_INTX_ACK_EVENT_STAMPS);   /* acknowledged before it is served */
    v = m->gpu_status;
    m->gpu_status = 0;
    return v;
}
static uint64_t glue_read_ring_rd64(Model *m)
{
    uint64_t v = m->ring_rd;                                         /* qword path: no acknowledgement hook */
#ifndef PVG_MODEL_MAIN
    pvg_irq_line_mapper_load(&m->line, true, v);                     /* a served read */
#endif
    return v;
}
static void glue_write_ring_rd64(Model *m, uint64_t v)
{
    m->ring_rd = v;                       /* the bring-up store, no ring mapped yet: QMetal stores it */
#ifndef PVG_MODEL_MAIN
    pvg_irq_line_mapper_store(&m->line, true, v, true, m->ring_rd);   /* admitted, the glue's readback */
#endif
}
static void glue_unmask(Model *m)
{
#ifndef PVG_MODEL_MAIN
    PvgMapperSample s;
    bool due = pvg_irq_line_mapper_sample_begin(&m->line, false, &s);

    if (due) {
        s.valid = true;
        s.ring_rd = m->ring_rd;
    }
    (void)pvg_irq_line_mask_sampled(&m->line, false, true, NULL, due ? &s : NULL);
#else
    (void)pvg_irq_line_mask(&m->line, false, true, NULL);
#endif
}

/* ---- device ---- */
static void dev_raise(Model *m)
{
    bool intx = false;

    m->raises++;
    (void)pvg_irq_line_raise(&m->line, 0, &intx);
}
static void dev_gpu_event(Model *m) { m->gpu_status |= 1; dev_raise(m); }
static void dev_mapper_completion(Model *m) { m->ring_rd++; dev_raise(m); }

/* ---- guest: AppleARMGIC + IOInterruptController (the parent vector) ---- */
static void parent_enable(Model *m)          /* IOInterruptController::enableInterrupt */
{
    if (m->soft) {
        m->soft = false;
        if (m->hard) {
            m->hard = false;
            m->enabled = true;               /* AppleARMGICv3::enableVector: GICD_ISENABLER */
        }
    }
}
static void parent_disable(Model *m) { m->soft = true; }   /* IOInterruptController::disableInterrupt: soft only */

/* ---- guest: IOSharedInterruptController ---- */
static void shared_enable(Model *m, int c)
{
    if (!m->src_soft[c]) {
        return;
    }
    m->src_soft[c] = false;
    m->vectors_enabled++;
    if (m->controller_disabled && m->vectors_enabled == m->vectors_registered) {
        m->controller_disabled = false;
        parent_enable(m);                    /* provider->enableInterrupt(0) */
    }
}
static void shared_disable(Model *m, int c)
{
    if (!m->src_soft[c]) {
        m->src_soft[c] = true;
        m->vectors_enabled--;
    }
}
static void ies_interrupt(Model *m, int c)  /* the consumer's primary handler */
{
    if (c == C_GL) {
        return;                              /* filter: no GL work, not claimed */
    }
    shared_disable(m, c);                    /* disableInterruptOccurred: prov->disableInterrupt(source) */
    m->produced[c]++;                        /* producerCount++, signalWorkAvailable */
}
static void shared_handle(Model *m)
{
    for (int c = 0; c < C_N; c++) {
        if (!m->src_soft[c]) {
            ies_interrupt(m, c);
        }
    }
    if (m->vectors_enabled != m->vectors_registered) {
        parent_disable(m);                   /* nub->disableInterrupt(0) */
        m->controller_disabled = true;
    }
}

/* ---- KVM + the CPU ---- */
static bool deliverable(const Model *m) { return m->enabled && m->level && !m->active; }
static void cpu_take(Model *m)
{
    m->active = true;
    m->fires++;
    if (m->soft) {                           /* AppleARMGIC::handleInterrupt on a soft-disabled vector */
        m->hard = true;
        m->enabled = false;                  /* disableVectorHard: GICD_ICENABLER */
        m->dropped++;
    } else {
        shared_handle(m);
    }
    m->active = false;                       /* endOfInterrupt: ICC_EOIR1_EL1, EOImode 0 */
    m->level = false;                        /* EOI maintenance -> irqfd_resampler_ack: kvm_set_irq(..., 0) */
    m->resample = true;                      /* ... and the resamplefd (coalescing eventfd) */
}
static void qdev_resample(Model *m)
{
    m->resample = false;
    glue_unmask(m);
}

/* ---- guest work loops (checkForWork) ---- */
static bool action_due(const Model *m, int c) { return m->produced[c] != m->consumed[c]; }
static void run_action(Model *m, int c)
{
    m->consumed[c] = m->produced[c];
    if (c == C_GPU) {
        (void)glue_read_gpu(m);
    } else {
        uint64_t v = glue_read_ring_rd64(m);   /* device_interrupt_gated */

        if (v > m->mapper_saved) {
            m->mapper_saved = v;
        }
    }
    if (!m->explicit_disable[c]) {
        shared_enable(m, c);                 /* enable(): provider->enableInterrupt(intIndex) */
    }
}

static void model_init(Model *m)
{
    memset(m, 0, sizeof(*m));
    pvg_irq_line_init(&m->line, PVG_IRQ_MODE_INTX, (vfu_ctx_t *)&m->ctx_token, m_trigger, m);
    (void)pvg_irq_line_is_intx(&m->line, NULL);   /* the client enabled INTx */
    m->soft = m->hard = true;                     /* registered, not enabled */
    m->controller_disabled = true;
    for (int c = 0; c < C_N; c++) {
        m->src_soft[c] = true;                    /* registerInterrupt: starts soft-disabled */
        m->vectors_registered++;
    }
    glue_write_ring_rd64(m, 0);                   /* the mapper's bring-up store RING_RD = 0 */
    for (int c = 0; c < C_N; c++) {
        shared_enable(m, c);                      /* the drivers enable their event sources */
    }
}

static uint64_t rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)(rng % n);
}

/* one random step; budget > 0: device events allowed.  Returns false at quiescence (nothing enabled). */
static bool step(Model *m, unsigned *budget)
{
    int cand[8], n = 0;

    if (*budget) {
        cand[n++] = 0;
        cand[n++] = 1;
    }
    if (deliverable(m)) {
        cand[n++] = 2;
    }
    if (action_due(m, C_GPU)) {
        cand[n++] = 3;
    }
    if (action_due(m, C_MAPPER)) {
        cand[n++] = 4;
    }
    if (m->resample) {
        cand[n++] = 5;
    }
    if (!n) {
        return false;
    }
    switch (cand[rnd((unsigned)n)]) {
    case 0: dev_gpu_event(m); --*budget; break;
    case 1: dev_mapper_completion(m); --*budget; break;
    case 2: cpu_take(m); break;
    case 3: run_action(m, C_GPU); break;
    case 4: run_action(m, C_MAPPER); break;
    case 5: qdev_resample(m); break;
    }
    return true;
}

static bool lost_mapper(const Model *m) { return m->mapper_saved != m->ring_rd; }
static bool lost_gpu(const Model *m) { return m->gpu_status != 0; }

/* M1: the recurrence-1 sequence (Addendum B, B1), scripted */
static void m1_scripted(void)
{
    Model m;

    model_init(&m);
    dev_gpu_event(&m);                   /* G asserts */
    cpu_take(&m);                        /* both IES disable; the parent is soft-disabled; EOI */
    qdev_resample(&m);                   /* UNMASK */
    run_action(&m, C_MAPPER);            /* the mapper action first: nothing new; its source enabled again */
    dev_mapper_completion(&m);           /* R, while the GPU action is pending */
    while (deliverable(&m) || m.resample) {
        if (deliverable(&m)) {
            cpu_take(&m);                /* R's fire on the soft-disabled parent: hard-disabled, EOI, no handler */
        } else {
            qdev_resample(&m);
        }
    }
    run_action(&m, C_GPU);               /* the GPU action ends: all enabled, enableVector */
    for (int i = 0; i < 64; i++) {
        unsigned none = 0;

        if (!step(&m, &none)) {
            break;
        }
    }
    CHECK(!lost_mapper(&m) && !lost_gpu(&m), "M1 recurrence-1 sequence: R delivered after the GPU action re-enables "
          "(saved %llu ring %llu, fires %llu, dropped %llu)", (unsigned long long)m.mapper_saved,
          (unsigned long long)m.ring_rd, (unsigned long long)m.fires, (unsigned long long)m.dropped);
}

/* M2: one raise from rest, every interleaving the scheduler finds: fires <= 4 (<= 3 extra), nothing lost */
static void m2_single_raise(unsigned seeds)
{
    uint64_t worst = 0;
    unsigned bad_fire = 0, bad_loss = 0, bad_drain = 0;

    for (int kind = 0; kind < 2; kind++) {
        for (unsigned s = 1; s <= seeds; s++) {
            Model m;
            unsigned none = 0, steps = 0;

            rng = 0x9e3779b97f4a7c15ull * (s + 7919u * (unsigned)kind);
            model_init(&m);
            if (kind) {
                dev_mapper_completion(&m);
            } else {
                dev_gpu_event(&m);
            }
            while (step(&m, &none) && ++steps < 10000) {
            }
            bad_drain += steps >= 10000;
            bad_fire += m.fires > 4;
            bad_loss += lost_mapper(&m) || lost_gpu(&m);
            worst = m.fires > worst ? m.fires : worst;
        }
    }
    CHECK(bad_fire == 0, "M2 one raise from rest: fires <= 4 (<= 3 extra) in every run (worst %llu, %u runs over)",
          (unsigned long long)worst, bad_fire);
    CHECK(bad_loss == 0 && bad_drain == 0, "M2b one raise from rest: no loss (%u), drain ends (%u unbounded)",
          bad_loss, bad_drain);
    printf("M2 worst fires for one raise: %llu\n", (unsigned long long)worst);
}

/* M3: random walks, raises interleaved with everything */
static void m3_random(unsigned seeds, unsigned raises)
{
    unsigned lost_runs = 0, gpu_runs = 0, over = 0, unbounded = 0;
    uint64_t tf = 0, tr = 0, td = 0, tre = 0, mre = 0;

    for (unsigned s = 1; s <= seeds; s++) {
        Model m;
        unsigned budget = raises, steps = 0;

        rng = 0x2545f4914f6cdd1dull * s + 1;
        model_init(&m);
        while (step(&m, &budget) && ++steps < 200000) {
        }
        unbounded += steps >= 200000;
        lost_runs += lost_mapper(&m);
        gpu_runs += lost_gpu(&m);
        over += m.fires > 4 * m.raises;
        tf += m.fires;
        tr += m.raises;
        td += m.dropped;
        tre += m.line.intx.reasserts;
#ifndef PVG_MODEL_MAIN
        mre += m.line.mapper_reasserts;
#endif
    }
    printf("M3 %u walks x %u raises: fires %llu (%.3f per raise), dropped fires %llu, reasserts %llu (only for an unread mapper completion %llu), "
           "walks ending with a mapper completion unread %u, with a GPU stamp unread %u\n", seeds, raises,
           (unsigned long long)tf, tr ? (double)tf / (double)tr : 0.0, (unsigned long long)td, (unsigned long long)tre,
           (unsigned long long)mre, lost_runs, gpu_runs);
    CHECK(lost_runs == 0, "M3 no mapper completion left unread at quiescence (%u of %u walks lost one)", lost_runs, seeds);
    /* the GPU's C3b (a stamp whose fire was dropped on the soft-disabled parent, unread at the EOI) needs the GPU's
     * exact level, which a read-and-clear EVENT_STAMPS cannot give qdev-host: D-INTX-ACK-SOURCE-MERGE / the 12-04
     * non-clearing status peer in QMetal.  Reported, not counted. */
    printf("%s: M3d GPU stamp left unread at quiescence in %u of %u walks (known debt outside B'', not counted)\n",
           gpu_runs ? "DEBT-RED" : "DEBT-GREEN", gpu_runs, seeds);
    CHECK(over == 0, "M3b fires <= 4 x raises in every walk (%u over)", over);
    CHECK(unbounded == 0, "M3c every drain ends (%u unbounded)", unbounded);
}

/* Drive every step except the GPU action (a GPU work loop whose action does not end) until nothing is left. */
static void drain_without_gpu_action(Model *m)
{
    for (unsigned steps = 0; steps < 10000; steps++) {
        if (deliverable(m)) {
            cpu_take(m);
        } else if (m->resample) {
            qdev_resample(m);
        } else if (action_due(m, C_MAPPER)) {
            run_action(m, C_MAPPER);
        } else {
            return;
        }
    }
}

/* M4: a GPU event source left disabled must not starve a mapper completion (reference: separate lines) */
static void m4_stuck_gpu_consumer(void)
{
    Model m;
    uint64_t fires_before;

    model_init(&m);
    dev_gpu_event(&m);                   /* a GPU stamp; the line asserts */
    cpu_take(&m);                        /* both IES disable and signal; the parent is soft-disabled; EOI */
    CHECK(action_due(&m, C_GPU) && m.src_soft[C_GPU], "M4 precondition: the GPU event source is disabled and its "
          "action is pending");
    drain_without_gpu_action(&m);        /* UNMASK; the mapper action runs and re-enables the mapper source */
    CHECK(!m.src_soft[C_MAPPER], "M4 precondition: the mapper event source is enabled again");
    fires_before = m.fires;
    dev_mapper_completion(&m);           /* the first mapper ring completion (MAP surface id=1) */
    drain_without_gpu_action(&m);
    CHECK(!lost_mapper(&m), "M4 a mapper completion is delivered while the GPU event source stays disabled "
          "(reference: vmapple irq_iosfc 0x10 is not irq_gfx 0x11): saved %llu ring %llu, fires after the completion "
          "%llu (dropped on the disabled parent %llu), parent soft=%d hard=%d enabled=%d, vectorsEnabled %d of %d",
          (unsigned long long)m.mapper_saved, (unsigned long long)m.ring_rd,
          (unsigned long long)(m.fires - fires_before), (unsigned long long)m.dropped, m.soft, m.hard, m.enabled,
          m.vectors_enabled, m.vectors_registered);

    /* M4b: the GPU action ends; the same completion is then delivered (the loss above is the gating) */
    run_action(&m, C_GPU);
    for (int i = 0; i < 64; i++) {
        unsigned none = 0;

        if (!step(&m, &none)) {
            break;
        }
    }
    CHECK(!lost_mapper(&m) && !lost_gpu(&m), "M4b once the GPU action ends the completion is delivered (saved %llu "
          "ring %llu)", (unsigned long long)m.mapper_saved, (unsigned long long)m.ring_rd);
}

int main(void)
{
#ifdef PVG_MODEL_MAIN
    printf("pvg_intx_xnu_model_test: variant main (pvg-intx.c without B'')\n");
#else
    printf("pvg_intx_xnu_model_test: variant B''\n");
#endif
    m1_scripted();
    m2_single_raise(3000);
    m3_random(3000, 40);
    m4_stuck_gpu_consumer();
    printf("pvg_intx_xnu_model_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
