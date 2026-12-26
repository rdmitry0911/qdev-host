/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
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
 *   - QEMU (D-INTX-EXTERNAL-LEVEL-OVERWRITE): stock QEMU 11.1.3 recomputes all four PCI INTx lines on any guest
 *     PCI_COMMAND.INTxDisable change (pci_update_irq_disabled -> pci_change_irq_level -> pci_bus_change_irq_level ->
 *     the GPEX setter, with a zero delta too) and on any emulated sharer's level change; on arm virt with an in-kernel
 *     GICv3 that is a KVM_IRQ_LINE carrying QEMU's own OR, which excludes our irqfd level (0 when no emulated device
 *     asserts).  Modelled as qemu_line_overwrite(): the SPI level drops with no EOI and no resamplefd.  KVM half:
 *     upstream vgic semantics (one line_level per SPI, written by both the irqfd and KVM_IRQ_LINE, no per-source OR),
 *     kernel 7.3.5-pve unverified.
 *
 * Checks: no cause is left unread at quiescence (a lost completion); fires <= 4 per raise (at most 3 extra fires
 * per raise episode) for one raise from rest, and fires <= 4 * raises over random walks; the drain after the last
 * raise ends (no storm).  X-OVR1..3: a level overwritten from outside is recovered (at the next raise: X-OVR1/2; with
 * no later raise, by the bounded re-drive: X-OVR3) without a storm.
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
    uint64_t fires, dropped, overwrites;
    /* QEMU vfio_intx_disable_kvm: MASK sent, the old irqfd (our trigger fd) not yet removed -- it must not be written */
    bool qemu_masked;
    uint64_t masked_writes;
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
    if (m->qemu_masked) {
        m->masked_writes++;    /* a write into the retiring route between the client's MASK and its route op */
    }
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
/* the mapper's completion on its own sub-line, as the plugin raises it (.iosfc_raise_irq -> pvg_raise_irq_mapper) */
static void dev_mapper_completion_cause(Model *m)
{
    bool intx = false;

    m->ring_rd++;
    m->raises++;
    (void)pvg_irq_line_raise_cause(&m->line, 0, &intx, false);
}

/* ---- QEMU: KVM_IRQ_LINE with QEMU's OR (0) on our SPI: the level drops, no EOI, no resamplefd ---- */
static void qemu_line_overwrite(Model *m)
{
    m->level = false;
    m->overwrites++;
}

/* ---- QEMU vfio_intx_disable_kvm / enable: the client's explicit MASK, then (route op done) its UNMASK ---- */
static void qemu_client_mask(Model *m)
{
    m->qemu_masked = true;
    (void)pvg_irq_line_mask(&m->line, true, true, NULL);
}
static void qemu_client_unmask(Model *m)
{
    m->qemu_masked = false;
    glue_unmask(m);
}

/* ---- the plugin's bounded re-drive tick (D-INTX-EXTERNAL-LEVEL-OVERWRITE part B); a no-op without it ---- */
static void model_tick(Model *m, uint64_t now_ms)
{
#ifdef PVG_INTX_REDRIVE_PERIOD_MS
    (void)pvg_irq_line_redrive_tick(&m->line, now_ms);
#else
    (void)m;
    (void)now_ms;
#endif
}
static uint64_t model_redrives(const Model *m)
{
#ifdef PVG_INTX_HAS_REDRIVE
    return m->line.intx.redrives;
#else
    (void)m;
    return 0;
#endif
}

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

/* X-OVR2: while set, a high SPI level may be overwritten (QEMU KVM_IRQ_LINE 0) at any step that also allows device
 * events */
static bool walk_overwrites;
/* X-OVR6: overwrites still allowed after the device budget is spent (no later raise re-drives them) */
static unsigned overwrite_tail;

/* one random step; budget > 0: device events allowed.  Returns false at quiescence (nothing enabled). */
static bool step(Model *m, unsigned *budget)
{
    int cand[8], n = 0;

    if (*budget) {
        cand[n++] = 0;
        cand[n++] = 1;
    }
    if (walk_overwrites && m->level && (*budget || overwrite_tail)) {
        cand[n++] = 6;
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
    case 6:
        qemu_line_overwrite(m);
        if (!*budget) {
            overwrite_tail--;
        }
        break;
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

/* ---- D-INTX-EXTERNAL-LEVEL-OVERWRITE (r4e BOOT HANG (INTx): vgic INTID 37 E=1 P=0 L=0 A=0 while qdev-host held) ---- */
static bool drain(Model *m)
{
    unsigned none = 0, steps = 0;

    while (step(m, &none) && ++steps < 10000) {
    }
    return steps < 10000;
}

/* X-OVR1: the observed hang, scripted: a GPU raise asserts; QEMU overwrites the level before the vCPU takes it; the
 * mapper's MAP completion follows.  Both causes must be serviced (the next raise drives the level again). */
static void xovr1(unsigned seeds)
{
    unsigned lost = 0, over = 0, unbounded = 0;
    uint64_t redrives = 0;

    for (unsigned s = 1; s <= seeds; s++) {
        Model m;

        rng = 0x9e3779b97f4a7c15ull * s + 0x51ull;
        model_init(&m);
        dev_gpu_event(&m);                   /* asserts: the SPI is high */
        qemu_line_overwrite(&m);             /* KVM_IRQ_LINE 0 before delivery: no EOI, no resample */
        dev_mapper_completion_cause(&m);     /* MAP id=1: RING_RD += 1, iosfc raise */
        unbounded += !drain(&m);
        lost += lost_mapper(&m) || lost_gpu(&m);
        over += m.fires > 4 * m.raises;
        redrives += model_redrives(&m);
    }
    CHECK(lost == 0, "X-OVR1 overwrite before delivery, then the MAP completion: both causes serviced (%u of %u runs "
          "lost one: the raise was held behind an assertion the guest never sees)", lost, seeds);
    CHECK(over == 0 && unbounded == 0, "X-OVR1b no storm: fires <= 4 x raises (%u over), drain ends (%u unbounded)",
          over, unbounded);
    printf("X-OVR1 %u runs: redrives %llu\n", seeds, (unsigned long long)redrives);
}

/* X-OVR2: random walks with overwrites of a high level interleaved with everything; after the walk the device's next
 * event (a mapper completion) must leave nothing unread, with fires <= 4 x raises and re-drives <= raises. */
static void xovr2(unsigned seeds, unsigned raises)
{
    unsigned lost = 0, gpu = 0, over = 0, redrive_over = 0, unbounded = 0;
    uint64_t tov = 0, tred = 0, tr = 0, tf = 0;

    for (unsigned s = 1; s <= seeds; s++) {
        Model m;
        unsigned budget = raises, steps = 0;

        rng = 0x2545f4914f6cdd1dull * s + 0x0b5ull;
        model_init(&m);
        walk_overwrites = true;
        while (step(&m, &budget) && ++steps < 200000) {
        }
        walk_overwrites = false;
        unbounded += steps >= 200000;
        dev_mapper_completion_cause(&m);     /* the device's next event */
        unbounded += !drain(&m);
        lost += lost_mapper(&m);
        gpu += lost_gpu(&m);
        over += m.fires > 4 * m.raises;
        redrive_over += model_redrives(&m) > m.raises;
        tov += m.overwrites;
        tred += model_redrives(&m);
        tr += m.raises;
        tf += m.fires;
    }
    printf("X-OVR2 %u walks x %u raises (+1): overwrites %llu, raises %llu, fires %llu, redrives %llu\n", seeds, raises,
           (unsigned long long)tov, (unsigned long long)tr, (unsigned long long)tf, (unsigned long long)tred);
    CHECK(lost == 0, "X-OVR2 overwrites in random walks: no mapper completion unread after the next device event (%u of "
          "%u walks lost one)", lost, seeds);
    printf("%s: X-OVR2d GPU stamp left unread in %u of %u walks (the M3d debt, D-INTX-ACK-SOURCE-MERGE; not counted)\n",
           gpu ? "DEBT-RED" : "DEBT-GREEN", gpu, seeds);
    CHECK(over == 0 && redrive_over == 0 && unbounded == 0, "X-OVR2b no storm: fires <= 4 x raises (%u over), redrives <= "
          "raises (%u over), drains end (%u unbounded)", over, redrive_over, unbounded);
}

/* X-OVR3: a GPU raise asserts, QEMU overwrites the level, and no further raise comes.  The bounded re-drive must drive
 * the still-pending level again within one period (model clock in ms). */
static void xovr3(void)
{
    Model m;
    uint64_t t;
    bool delivered = false;

    rng = 0x6a09e667f3bcc909ull;
    model_init(&m);
    dev_gpu_event(&m);
    qemu_line_overwrite(&m);
    for (t = 0; t <= 2000; t++) {
        model_tick(&m, t);
        if (deliverable(&m)) {
            delivered = true;
            break;
        }
    }
    (void)drain(&m);
    CHECK(delivered && !lost_gpu(&m), "X-OVR3 overwrite with no later raise: the pending level is driven again "
          "(delivered %d at t=%llu ms, GPU stamp unread %d)", delivered, (unsigned long long)t, lost_gpu(&m));
#ifdef PVG_INTX_REDRIVE_PERIOD_MS
    CHECK(!delivered || t <= PVG_INTX_REDRIVE_PERIOD_MS, "X-OVR3b recovered within one re-drive period (t=%llu ms, "
          "period %d ms)", (unsigned long long)t, PVG_INTX_REDRIVE_PERIOD_MS);
#endif
}

/* X-MSK1 (ruling 20261221T162658Z item 1): the client's explicit MASK while the line is asserted (QEMU
 * vfio_intx_disable_kvm sends it before it removes the old irqfd, which stays our trigger fd until the route op).
 * Raises during the MASK -- GPU and mapper -- write nothing; the UNMASK delivers their causes. */
static void xmsk1(void)
{
    Model m;
    uint64_t a0;

    model_init(&m);
    dev_gpu_event(&m);                       /* ASSERT (automask), its trigger drained by KVM */
    qemu_client_mask(&m);
    a0 = m.asserts;
    dev_gpu_event(&m);
    dev_mapper_completion_cause(&m);
    CHECK(m.masked_writes == 0 && m.asserts == a0,
          "X-MSK1 explicit MASK while asserted: raises write no trigger before the UNMASK (%llu writes)",
          (unsigned long long)m.masked_writes);
    qemu_line_overwrite(&m);                 /* the route change also takes the old level away */
    qemu_client_unmask(&m);
    CHECK(m.asserts == a0 + 1, "X-MSK1b the UNMASK re-asserts the held causes on the new route");
    (void)drain(&m);
    CHECK(!lost_gpu(&m) && !lost_mapper(&m), "X-MSK1c both held causes serviced after the UNMASK");
}

#ifdef PVG_INTX_REDRIVE_PERIOD_MS
/* X-OVR4: no timed signal once the line is deasserted -- a serviced interrupt (EOI, the cause read, UNMASK: down),
 * also when the assertion's timer had been armed before its UNMASK. */
static void xovr4(void)
{
    Model m;
    uint64_t a0;

    model_init(&m);
    dev_gpu_event(&m);
    model_tick(&m, 0);                       /* the assertion's baseline is taken */
    model_tick(&m, PVG_INTX_REDRIVE_PERIOD_MS / 2);
    cpu_take(&m);                            /* both IES disable; EOI; resample */
    run_action(&m, C_GPU);                   /* the GPU action reads 0x1018 */
    run_action(&m, C_MAPPER);
    qdev_resample(&m);                       /* UNMASK: every cause read -> down */
    a0 = m.asserts;
    for (uint64_t t = PVG_INTX_REDRIVE_PERIOD_MS / 2; t <= 20000; t++) {
        model_tick(&m, t);
    }
    CHECK(!m.line.intx.asserted && m.asserts == a0 && m.line.intx.timed_redrives == 0,
          "X-OVR4 deasserted by its UNMASK (armed before it): no timed signal over 20 s (signals %llu, timed %llu)",
          (unsigned long long)(m.asserts - a0), (unsigned long long)m.line.intx.timed_redrives);
}

/* X-MSK2 (ruling 20261221T162658Z item 2): an armed timer, then the client's explicit MASK: at and past the due time
 * no write into the retiring route and nothing to wait for; after the UNMASK the new assertion re-arms normally. */
static void xmsk2(void)
{
    Model m;
    int64_t w;

    model_init(&m);
    m.enabled = false;                       /* not taken: the assertion stays outstanding */
    dev_gpu_event(&m);
    model_tick(&m, 0);                       /* baseline */
    qemu_client_mask(&m);
    w = pvg_irq_line_redrive_wait_ms(&m.line, PVG_INTX_REDRIVE_PERIOD_MS);
    for (uint64_t t = PVG_INTX_REDRIVE_PERIOD_MS; t <= 10000; t++) {
        model_tick(&m, t);
    }
    CHECK(w == -1 && m.masked_writes == 0 && m.line.intx.timed_redrives == 0,
          "X-MSK2 explicit MASK with the timer armed: no timed write over 10 s, no timed wake (wait %lld, %llu writes)",
          (long long)w, (unsigned long long)m.masked_writes);
    qemu_line_overwrite(&m);
    qemu_client_unmask(&m);                  /* the unread GPU cause re-asserts on the new route */
    model_tick(&m, 10001);
    model_tick(&m, 10001 + PVG_INTX_REDRIVE_PERIOD_MS);
    CHECK(m.line.intx.timed_redrives == 1 && m.level && m.masked_writes == 0,
          "X-MSK2b after the UNMASK the new assertion re-arms: one timed re-drive one period after its baseline");
}

/* X-OVR5: an assertion the guest never services (its vector hard-disabled): the timed re-drive stops at the cap; over
 * the high level it causes no fire; the UNMASK then ends it. */
static void xovr5(void)
{
    Model m;
    uint64_t a0, f0;

    model_init(&m);
    m.enabled = false;                       /* GICD_ICENABLER: the guest does not take SPI 0x25 */
    dev_gpu_event(&m);
    a0 = m.asserts;
    f0 = m.fires;
    for (uint64_t t = 0; t <= 60000; t++) {
        model_tick(&m, t);
    }
    CHECK(m.asserts - a0 == PVG_INTX_REDRIVE_CAP && m.line.intx.timed_redrives == PVG_INTX_REDRIVE_CAP &&
              m.line.intx.asserts == 1 && m.line.intx.asserted && m.fires == f0,
          "X-OVR5 unserviced assertion: %llu timed signals over 60 s (cap %d), no new assert, no fire",
          (unsigned long long)(m.asserts - a0), PVG_INTX_REDRIVE_CAP);
    m.enabled = true;
    f0 = m.fires;
    m.level = true;                          /* the level the last re-drive set (no overwrite) */
    for (uint64_t t = 60001; t <= 61000; t++) {
        model_tick(&m, t);
    }
    CHECK(m.fires == f0 && m.line.intx.timed_redrives == PVG_INTX_REDRIVE_CAP,
          "X-OVR5b the cap holds while the line stays asserted (no further timed signal)");
    (void)drain(&m);
    a0 = m.asserts;
    for (uint64_t t = 61001; t <= 70000; t++) {
        model_tick(&m, t);
    }
    CHECK(!m.line.intx.asserted && !lost_gpu(&m) && m.asserts == a0,
          "X-OVR5c serviced after the vector is enabled again (UNMASK: down): no timed signal afterwards");
}

/* X-OVR6: X-OVR2's walks with the model clock running (1 ms per step) and the timed re-drive ticking: still no loss,
 * fires <= 4 x raises, timed re-drives <= CAP x assertions. */
static void xovr6(unsigned seeds, unsigned raises)
{
    unsigned lost = 0, over = 0, cap_over = 0, unbounded = 0;
    uint64_t ttimed = 0, tf = 0, tr = 0;

    for (unsigned s = 1; s <= seeds; s++) {
        Model m;
        unsigned budget = raises, steps = 0;
        uint64_t t = 0;

        rng = 0x9e3779b97f4a7c15ull * s + 0x0c6ull;
        model_init(&m);
        walk_overwrites = true;
        overwrite_tail = 3;                  /* up to 3 overwrites after the last raise: only the timer recovers */
        while (++steps < 200000) {
            model_tick(&m, t++);
            if (!step(&m, &budget)) {
                if (!m.line.intx.asserted) {
                    break;                   /* quiescent and nothing for the timer */
                }
                t += PVG_INTX_REDRIVE_PERIOD_MS;   /* idle: let the timer run */
            }
        }
        walk_overwrites = false;
        overwrite_tail = 0;
        unbounded += steps >= 200000;
        lost += lost_mapper(&m) || lost_gpu(&m);
        over += m.fires > 4 * m.raises;
        cap_over += m.line.intx.timed_redrives > (uint64_t)PVG_INTX_REDRIVE_CAP * m.line.intx.asserts;
        ttimed += m.line.intx.timed_redrives;
        tf += m.fires;
        tr += m.raises;
    }
    printf("X-OVR6 %u walks x %u raises, clocked: raises %llu, fires %llu, timed redrives %llu\n", seeds, raises,
           (unsigned long long)tr, (unsigned long long)tf, (unsigned long long)ttimed);
    CHECK(lost == 0 && over == 0 && cap_over == 0 && unbounded == 0, "X-OVR6 clocked walks with overwrites and the "
          "timed re-drive: nothing unread at quiescence (%u lost), fires <= 4 x raises (%u over), timed <= cap x "
          "assertions (%u over), %u unbounded", lost, over, cap_over, unbounded);
}
#endif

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
    xovr1(500);
    xovr2(3000, 40);
    xovr3();
    xmsk1();
#ifdef PVG_INTX_REDRIVE_PERIOD_MS
    xovr4();
    xmsk2();
    xovr5();
    xovr6(3000, 40);
#endif
    printf("pvg_intx_xnu_model_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
