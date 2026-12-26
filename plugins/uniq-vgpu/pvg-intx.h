/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * pvg-intx: the device side of a level-triggered PCI INTx line over vfio-user (D-ARM64-INTX).
 *
 * The uniq-vgpu device raises one interrupt for the GPU and the IOSurface mapper (QMetal's raise_irq, vector 0;
 * on arm64 the UniqVGPUArmBridge kext fans it out to both stock drivers).  Under MSI each raise is one message.
 * Under INTx the vfio-user client owns the line, the way QEMU's hw/vfio/pci.c does for every vfio device:
 *   - the device signals its INTx eventfd = ASSERT;
 *   - the client raises the guest line and masks the source (automask); a raise while asserted or masked is
 *     not a new edge;
 *   - at the guest's EOI the client deasserts the line and sends UNMASK (QEMU's userspace path:
 *     vfio_pci_intx_eoi() on the first BAR access after the assertion).
 * A level device re-asserts after UNMASK while its condition is still pending.  Here the condition is "a raise
 * the guest's interrupt handler has not acknowledged".  The acknowledgement is the read the stock handlers do,
 * the same registers the MSI path relies on, and each read-and-clear register is a DISTINCT cause: the GPU
 * reads DISPLAY_IRQ 0x1014 (PVG_INTX_ACK_DISPLAY) and EVENT_STAMPS 0x1018 (PVG_INTX_ACK_STAMPS); the mapper
 * reads its ring read counter 0x1250 (PVG_INTX_ACK_MAPPER).  Reading one register does not clear another's
 * cause, so each is a separate ack source.  An ack is recorded before the read is served, so it covers exactly
 * the raises whose cause that read can return.
 *
 * The GPU and the mapper raise the one shared INTx line through DISTINCT QMetal callbacks (.raise_irq for the GPU,
 * .iosfc_raise_irq for the IOSurface mapper; apple-gfx-pci.m fans the single line out to both stock drivers), so a
 * raise IS attributed to a sub-line: pvg_intx_raise_cause(..., gpu) advances gpu_raise_seq or mapper_raise_seq.
 * The line level is the OR of the two sub-lines, each cleared by its own handler read:
 *   - GPU pending  = a GPU raise newer than its read-and-clear acks.  The GPU ISR reads DISPLAY_IRQ 0x1014
 *     (PVG_INTX_ACK_DISPLAY) and EVENT_STAMPS 0x1018 (PVG_INTX_ACK_STAMPS) every interrupt; reading one does not
 *     clear the other, so the GPU is serviced only once every cause the guest has ever read is read at/after the
 *     last GPU raise.  An unread GPU cause (nothing read yet, or a stamp that landed just after the 0x1018 read)
 *     re-asserts -- the fix for R19 / ~1 s VM102 GravityMark stalls, where the earlier "needs a raise after the
 *     last assertion" guard dropped the EVENT_STAMPS edge.
 *   - MAPPER pending = the B'' peek, the exact device state the stock handler reads: RING_RD 0x1250 above the value
 *     the guest last stored to its mirror this+0x150 (25G342 device_interrupt_gated @0x6fc0: 64-bit load 0x6fd0,
 *     compare 0x6fd4, store 0x6fe0).  RING_RD is a MONOTONIC COUNTER advanced once per ring completion
 *     (Mapper::run_ring), not a read-and-clear cause, so its level is this peek, not an ack.  The stock guest makes
 *     ONLY 64-bit RING_RD accesses, so a non-stock access -- a 4-byte read, a refused 64-bit read -- CANNOT change
 *     the guest mirror and leaves the saved observation UNCHANGED (R5); the peek keeps governing.  The peek is immune
 *     to legacy iosfc raises (EFI MAP_ADDR / resume), which raise through .iosfc_raise_irq without advancing RING_RD.
 *     The sequence fallback (unacknowledged mapper raise: mapper_raise_seq > mapper_ack_seq) applies ONLY where no
 *     device peek is available: no baseline yet (first-frame; unreachable under the stock order), an UNSERVED sample
 *     (the device could not read RING_RD now), or a STALE-generation sample (INTx re-enable between sample and
 *     decision).  Each such state ends at the next served 64-bit read.  This closes the first-frame WindowServer hang
 *     (the mapper analogue of R19), the r3 held-completion drop after a partial read (HOLD 20261219T103138Z), and the
 *     r4 over-assert that counted legacy MAP_ADDR raises as ring work (HOLD 20261219T105747Z).  mapper_ever_known
 *     stays an observable but does not gate the decision.
 * Attributing the raise keeps a mapper completion from re-asserting a serviced GPU interrupt (and the reverse):
 * each sub-line clears only on its own handler's read.  The only thing that clears a condition is the guest
 * reading the register (no masking, no guess); no loss (a cause stays pending until read); no storm beyond
 * reference (the line re-fires only on UNMASK, and once its sub-line is serviced it stays down).
 * (D-ARM64-INTX-REASSERT and the mapper first-frame case, fixed 2026-12-19.)
 *
 * Pure state, no locking: the caller serializes every call (uniq-vgpu: irq_lock).
 */
#ifndef PVG_INTX_H
#define PVG_INTX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "libvfio-user.h"

/* Each read-and-clear cause register is its own ack source (0x1014 and 0x1018 are DISTINCT GPU causes: a read of
 * one must not acknowledge the other).  PVG_INTX_ACK_GPU is the apple-videotoolbox device's single read-to-clear
 * ISR status register (it has no split 0x1014/0x1018); it is aliased onto STAMPS so the GPU-pending scan
 * (DISPLAY..STAMPS) sees VideoToolbox's acknowledgement. */
enum pvg_intx_ack_src {
    PVG_INTX_ACK_DISPLAY = 0,
    PVG_INTX_ACK_STAMPS  = 1,
    PVG_INTX_ACK_MAPPER  = 2,
    PVG_INTX_ACK_COUNT,
    PVG_INTX_ACK_GPU     = PVG_INTX_ACK_STAMPS,
};

/* BAR0 offsets whose guest read is a handler acknowledgement */
#define PVG_INTX_ACK_DISPLAY_IRQ   0x1014u   /* PVG_REG_DISPLAY_IRQ, read-and-clear */
#define PVG_INTX_ACK_EVENT_STAMPS  0x1018u   /* PVG_REG_EVENT_STAMPS, read-and-clear */
#define PVG_INTX_ACK_RING_RD       0x1250u   /* IOSurface mapper REG_RING_RD (low dword) */

typedef struct PvgIntx {
    bool masked;                           /* the client masked the source (MASK), or automask after ASSERT */
    bool asserted;                         /* ASSERT signalled and no UNMASK since */
    bool client_masked;                    /* the client's explicit MASK (VFIO_IRQ_SET_ACTION_MASK; QEMU
                                            * vfio_intx_disable_kvm sends it before it removes the old irqfd), until
                                            * its UNMASK or a line reset: the trigger fd may be retiring, write nothing */
    uint64_t raise_seq;                    /* raises so far (any source: for assert/held bookkeeping) */
    uint64_t signalled_seq;                /* raise_seq at the last ASSERT (diagnostic) */
    uint64_t gpu_raise_seq;                /* GPU-cause raises so far (.raise_irq): the GPU sub-line's sequence */
    uint64_t mapper_raise_seq;             /* mapper-cause raises so far (.iosfc_raise_irq): the mapper sub-line's */
    uint64_t mapper_ack_seq;               /* mapper_raise_seq at the last served 64-bit RING_RD read (mapper ack) */
    uint64_t ack_seq[PVG_INTX_ACK_COUNT];  /* gpu_raise_seq when that GPU source's last ack read started */
    bool acked[PVG_INTX_ACK_COUNT];        /* the source has acknowledged at least once */
    uint64_t asserts, reasserts, suppressed, held; /* counters for the device log */
    uint64_t redrives;                     /* D-INTX-EXTERNAL-LEVEL-OVERWRITE A: raises that signalled the trigger again
                                            * while asserted (a subset of held; the line state is unchanged) */
    /* D-INTX-EXTERNAL-LEVEL-OVERWRITE B: the bounded timed re-drive of one assertion (pvg_intx_redrive_due) */
    bool redrive_armed;                    /* the current assertion has a baseline */
    uint64_t redrive_epoch;                /* asserts when it was armed: a new assertion re-arms */
    uint64_t redrive_since_ms;             /* the baseline / the last timed re-drive (caller's monotonic ms) */
    uint32_t redrive_ticks;                /* timed re-drives of this assertion (<= PVG_INTX_REDRIVE_CAP) */
    uint64_t timed_redrives;               /* timed re-drives so far (log) */
} PvgIntx;

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE part A is present (PvgIntx.redrives). */
#define PVG_INTX_HAS_REDRIVE 1

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE part B: while an assertion has seen no UNMASK, the device drives its level again
 * every PVG_INTX_REDRIVE_PERIOD_MS, at most PVG_INTX_REDRIVE_CAP times per assertion.  This covers an overwritten
 * level that no later raise re-drives (part A).
 *   - Over a high level the irqfd inject changes nothing (XNU/KVM model X-OVR5: no extra fire).  Its only cost is an
 *     extra fire when it lands between the KVM EOI resampler and qdev-host's UNMASK (the A window).
 *   - Period, lower bound: >= 60 x the mean assertion span of a healthy boot.  The r4e clean VM 105 boot made 207815
 *     asserts in about 330 s, each closed by its UNMASK before the next, so the mean span is <= 1.6 ms.  The timer
 *     therefore fires only on an assertion that stalled for at least 100 ms.
 *   - Period, upper bound: a recovery well inside the guest's shortest interrupt-loss consequence on record.  The
 *     stock GPU path stepped on 1 s completion timeouts when its interrupts stopped (L93 MAPPER-MAP-HANG E3, runtime).
 *     The stock mapper waits 60 s and then wedges its ring (25G83 do_host_mapping_gated @0xfffffe0008502530, 0x3c s
 *     commandSleep, no poll).  100 ms gives up to 10 attempts inside the first 1 s step.
 *   - Cap 10 = those 10 attempts (1 s).  After that the assertion waits for its UNMASK, a new raise (part A) or a new
 *     assertion, so a guest that legitimately leaves the vector unserviced costs at most 10 eventfd writes.
 *   - The first period is measured from the worker's baseline sample of the assertion (the raise path wakes it at
 *     once).  These bounds make the modelled recovery sufficient (X-OVR3..6); the healthy-boot mean and the
 *     configured intervals do not establish a live latency bound (ruling 20261221T162658Z item 2).
 *   - Never under the client's explicit MASK (client_masked; R2): the trigger fd may be retiring.  The assertion is
 *     disarmed and the worker sleeps until the UNMASK notification. */
#define PVG_INTX_REDRIVE_PERIOD_MS 100
#define PVG_INTX_REDRIVE_CAP 10

/* Part B decision for one assertion at now_ms (caller's monotonic clock).
 *   - Not asserted, or under the client's explicit MASK: disarms and returns false.
 *   - A new assertion: the first call records the baseline.
 *   - Otherwise: returns true (the caller signals the trigger) once PVG_INTX_REDRIVE_PERIOD_MS has passed since the
 *     baseline or the last timed re-drive, at most PVG_INTX_REDRIVE_CAP times per assertion.
 * The line state is never changed. */
bool pvg_intx_redrive_due(PvgIntx *x, uint64_t now_ms);

/* Milliseconds until pvg_intx_redrive_due() should next be called: 0 for a new assertion (take its baseline now, or
 * the period has passed), the rest of the period otherwise, or -1 when it cannot return true without a new event
 * (not asserted, the client's explicit MASK, or the cap reached). */
int64_t pvg_intx_redrive_wait_ms(const PvgIntx *x, uint64_t now_ms);

/* The state the client starts INTx in: line deasserted, source unmasked, no history. */
void pvg_intx_reset(PvgIntx *x);

/* A device raise.  Returns true when the caller must signal the INTx eventfd now: a new ASSERT, or (D-INTX-EXTERNAL-
 * LEVEL-OVERWRITE part A) a re-drive of a line that is already asserted.  pvg_intx_raise() is a GPU-cause raise;
 * pvg_intx_raise_cause(x, false) is a mapper-cause raise (the IOSurface mapper's .iosfc_raise_irq, on the one shared
 * INTx line).  The cause selects which sub-line sequence advances (gpu_raise_seq vs mapper_raise_seq); both advance
 * raise_seq and assert the shared line identically.
 * Re-drive: on arm64 KVM the asserted level can be overwritten from outside -- stock QEMU recomputes every virt INTx
 * SPI with its own OR (which excludes our irqfd level) on any guest PCI_COMMAND.INTxDisable change or emulated sharer
 * transition, as KVM_IRQ_LINE 0, and the vgic keeps one line_level per SPI -- with no EOI and so no UNMASK.  A raise
 * while ASSERTED therefore signals the eventfd again: over a high level the irqfd inject changes nothing (an active
 * interrupt keeps its level until the EOI resampler), over an overwritten one it restores the level the device is
 * driving.  The state does not change (asserted, masked, signalled_seq, asserts); the raise still counts as held and
 * also as a redrive.  Only an AUTOMASKED assertion is re-driven: under the client's explicit MASK (client_masked,
 * asserted or not) the raise is held without signalling -- between QEMU's MASK and its route operation the vendored
 * libvfio-user keeps the old trigger fd installed (ruling 20261221T162658Z item 1) -- and the UNMASK decides it.
 * Reference: QEMU vmapple's apple-gfx-mmio drives its GIC line on every raise_irq (qemu_irq_pulse); none is
 * coalesced behind an unacknowledged one. */
bool pvg_intx_raise(PvgIntx *x);
bool pvg_intx_raise_cause(PvgIntx *x, bool gpu);

/* The guest is about to read the ack register of src (call before the read is served). */
void pvg_intx_ack(PvgIntx *x, enum pvg_intx_ack_src src);

/* The ack source of a BAR0 read at offset, or -1. */
int pvg_intx_ack_source(uint32_t bar0_offset);

/* The client's MASK (mask = true) or UNMASK.  Returns true when the caller must ASSERT now. */
bool pvg_intx_set_mask(PvgIntx *x, bool mask);

/* pvg_intx_set_mask() with an external, non-clearing pending condition (D-ARM64-WAKE-WS-HANG B''): at UNMASK,
 * cause_pending = true says a cause the guest has not read is still pending (the mapper's RING_RD above the value
 * the guest last observed), so the line re-asserts whatever the raise/ack sequences say.  cause_pending = false is
 * exactly pvg_intx_set_mask().  Ignored for MASK. */
bool pvg_intx_set_mask_pending(PvgIntx *x, bool mask, bool cause_pending);

/* The caller could not signal the ASSERT pvg_intx_set_mask() asked for (device interrupts held): the line stays
 * down and unmasked, so the caller's next pvg_intx_raise() asserts. */
void pvg_intx_cancel_assert(PvgIntx *x);

/* ------------------------------------------------------------------------------------------------------------
 * The device's interrupt line over libvfio-user (uniq-vgpu irq= msi|intx|auto), shared by the plugin and its
 * native test.  The caller serializes every call (uniq-vgpu: irq_lock).
 */
enum { PVG_IRQ_MODE_MSI, PVG_IRQ_MODE_INTX, PVG_IRQ_MODE_AUTO };

typedef int (*pvg_irq_trigger_fn)(void *host, uint32_t subindex);   /* qdp_host_ops.irq_trigger */

/* L93 (apple-virgl analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c)): failed INTx triggers.  A failed
 * ASSERT still leaves the line asserted and automasked (unchanged semantics), so every later raise is held until an
 * UNMASK the client has no reason to send.  Every INTx trigger made through a PvgIrqLine is recorded here, by
 * construction: the raise, the UNMASK re-assert and the release of an IRQ held over a guest memory map change.
 * An episode is a run of failures with no successful INTx trigger and no new line generation in between; the first
 * failure of every episode is due for logging.  History is kept across episodes and resets.
 * Line generation (R3, audit HOLD 20261206T153423Z finding 1): +1 at every pvg_irq_line_reset() and at every
 * trigger-index change pvg_irq_line_is_intx() observes, in either direction (INTx enabled again restarts the INTx
 * state; INTx disabled or another route selected leaves it as it was).  A failure records the generation it
 * happened in. */
enum { PVG_INTX_PATH_NONE = 0, PVG_INTX_PATH_RAISE = 1, PVG_INTX_PATH_UNMASK = 2, PVG_INTX_PATH_RELEASE = 3,
       PVG_INTX_PATH_REDRIVE = 4 /* D-INTX-EXTERNAL-LEVEL-OVERWRITE B: the timed re-drive */ };

typedef struct PvgIntxFail {
    uint64_t total;            /* failed INTx triggers so far */
    uint64_t episode;          /* episodes so far (the current or last one) */
    uint64_t in_episode;       /* failures in that episode */
    uint64_t last_seq;         /* raise_seq at the last failure */
    uint64_t last_asserts;     /* asserts at the last failure */
    bool open;                 /* the episode is open: no successful INTx trigger or reset since its last failure */
    bool log_pending;          /* a failure is due for logging (pvg_irq_line_take_fail_log) */
    int last_err;              /* errno of the last failure (positive) */
    int last_path;             /* PVG_INTX_PATH_* of the last failure */
    uint64_t last_gen;         /* the line generation of the last failure (R3) */
} PvgIntxFail;

typedef struct PvgIrqLine {
    int mode;                  /* PVG_IRQ_MODE_* */
    vfu_ctx_t *ctx;            /* for vfu_irq_trigger_index() */
    pvg_irq_trigger_fn trigger;
    void *host;
    int index;                 /* the client's trigger index last seen (-1: none) */
    PvgIntx intx;              /* INTx level state while index == VFU_DEV_INTX_IRQ */
    PvgIntxFail fail;          /* failed INTx triggers (L93) */
    uint64_t gen;              /* line generation (L93 R3): resets and observed trigger-index changes */
    uint64_t msi_disabled_raises; /* D-PVG-MSI-DISABLED-RAISE: irq=msi raises while the client had MSI disabled
                                   * (not signalled, as on PCI; not failed triggers); kept across resets */
    /* D-ARM64-WAKE-WS-HANG B'': the IOSurface mapper's own completion condition.  The stock mapper consumes a
     * completion only in device_interrupt_gated (AppleParavirtIOSurface 25G83 @0xfffffe0008500740), which reads
     * RING_RD (BAR0 0x1250, one 64-bit load) and returns unless it is above the value it last saw (this+0x150);
     * QMetal advances RING_RD before each per-command raise (qmu_iosurface_mapper.cpp run_ring).  So a mapper
     * completion is pending exactly while the device's RING_RD is above the last value the guest observed. */
    bool mapper_known;            /* the guest's RING_RD is known: a served 64-bit read or the confirmed zero
                                   * initialization since init/reset (pvg_irq_line_mapper_load/_store) */
    bool mapper_ever_known;       /* a mapper baseline has been established at least once since the last line reset
                                   * (a served 64-bit read or the bring-up zero store).  Until it is, the B'' peek
                                   * has no baseline, so an unacknowledged mapper raise re-asserts on its own via the
                                   * seq fallback (first-frame mapper completion; main drops it -> WindowServer hang
                                   * with no ~1 s recovery).  R5: a non-stock access (a 4-byte read, a refused 64-bit
                                   * read) leaves the observation UNCHANGED -- it does not clear mapper_known -- so
                                   * the exact peek keeps governing; only a line reset forgets the observation. */
    uint64_t mapper_seen;         /* that value (the guest's this+0x150 after its read; its bring-up zero store) */
    uint64_t mapper_reasserts;    /* additional re-assert decisions: UNMASKs that re-asserted only because a mapper
                                   * completion was unread; counted at the decision, before signalling, so a
                                   * deferred or failed signal is included */
    uint64_t mapper_partial_reads;       /* R20e (log-only): non-stock 4-byte RING_RD accesses (expect 0) */
    uint64_t mapper_refused_reads;       /* R20e (log-only): non-stock refused qword RING_RD reads (expect 0) */
    uint64_t mapper_raise_ring_unchanged;/* R20e (log-only): mapper raises with no RING_RD advance since the last
                                          * served read -- legacy iosfc callbacks (EFI MAP_ADDR / resume) (expect 0) */
} PvgIrqLine;

/* A sample of the device's RING_RD for one UNMASK decision (pvg_irq_line_mask_sampled).  The caller reads RING_RD
 * outside its lock, the way a guest BAR read is served, between _begin() and the decision. */
typedef struct PvgMapperSample {
    bool due;                     /* set by pvg_irq_line_mapper_sample_begin(): read RING_RD now */
    bool valid;                   /* the caller read it (ring_rd); false = the device could not serve the read */
    uint64_t ring_rd;             /* the device's RING_RD */
    uint64_t gen;                 /* the line generation when the sample began */
} PvgMapperSample;

/* pvg_irq_line_raise*(): irq=msi and the client has MSI disabled - not signalled, not an error */
#define PVG_IRQ_NOT_SIGNALLED 1

/* mode, the context and the trigger; index -1, INTx state reset. */
void pvg_irq_line_init(PvgIrqLine *l, int mode, vfu_ctx_t *ctx, pvg_irq_trigger_fn trigger, void *host);

/* PCI interrupt resources for the mode: the MSI capability (+ 1 MSI vector) unless intx, INTA# with the
 * IRQ-state callback cb unless msi.  Returns 0 or -errno. */
int pvg_irq_line_setup(PvgIrqLine *l, vfu_dev_irq_state_cb_t *cb);

/* Re-read the client's trigger index; *changed (optional) = the index changed.  Returns true for INTx.  A change
 * is a new line generation and ends a failure episode (history kept). */
bool pvg_irq_line_is_intx(PvgIrqLine *l, bool *changed);

/* One device raise.  MSI/MSI-X: one trigger.  INTx: through the level state.  *intx = the INTx path was used.
 * Returns the trigger's result, or 0 when the INTx raise waits for the client's UNMASK.  irq=msi while the client
 * has MSI disabled (no MSI / MSI-X trigger index): PVG_IRQ_NOT_SIGNALLED, the trigger is not called and the raise is counted
 * in msi_disabled_raises (D-PVG-MSI-DISABLED-RAISE; reference QEMU apple-gfx-pci.m: msi_notify only if
 * msi_enabled).  irq=auto/intx are unchanged. */
int pvg_irq_line_raise(PvgIrqLine *l, uint32_t vector, bool *intx);

/* pvg_irq_line_raise() with the INTx path recorded for a failure (PVG_INTX_PATH_*); the wrapper above uses RAISE. */
int pvg_irq_line_raise_from(PvgIrqLine *l, uint32_t vector, bool *intx, int path);

/* One device raise attributed to a source on the shared INTx line.  gpu = true: the GPU (.raise_irq / vector 0 GPU
 * causes).  gpu = false: the IOSurface mapper (.iosfc_raise_irq).  pvg_irq_line_raise() is the gpu = true form. */
int pvg_irq_line_raise_cause(PvgIrqLine *l, uint32_t vector, bool *intx, bool gpu);

/* The release of the device interrupts held over a guest memory map change: when pending, the held raise is made
 * now (vector 0, path RELEASE).  Returns the trigger's result, or 0 when nothing was pending (*intx = false). */
int pvg_irq_line_release_pending(PvgIrqLine *l, bool pending, bool *intx);

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE B: the timed re-drive of the line at now_ms (monotonic ms).  INTx only: it does
 * nothing unless the line is INTx (pvg_irq_line_is_intx) and pvg_intx_redrive_due() says so; then it signals the
 * trigger through the failure record (path redrive).  Returns the trigger result, or 0 when nothing was signalled.
 * The caller serializes it with every other call (irq_lock) and calls it only while device interrupts are open. */
int pvg_irq_line_redrive_tick(PvgIrqLine *l, uint64_t now_ms);

/* Milliseconds until the next pvg_irq_line_redrive_tick() can signal, or -1 when only a new event can make it
 * (pvg_intx_redrive_wait_ms on an INTx line; -1 otherwise). */
int64_t pvg_irq_line_redrive_wait_ms(const PvgIrqLine *l, uint64_t now_ms);

/* Under the caller's lock: *snap (optional) = the failure state; clears log_pending.  True when a failure line is
 * due (the first of every episode, the first 10 of an episode, then every 60th). */
bool pvg_irq_line_take_fail_log(PvgIrqLine *l, PvgIntxFail *snap);

/* "raise", "unmask", "release" or "none". */
const char *pvg_intx_path_name(int path);

/* The route the line last observed (index): "intx", "msi", "msix", or "none" (no trigger index, or none observed
 * since init/reset; libvfio-user's trigger index is INTx, MSI, MSI-X or -1). */
const char *pvg_irq_line_route_name(const PvgIrqLine *l);

/* The line's intx_* report tokens, space separated, no quotes (field names fixed for the stand's intx-watch):
 * intx_fail_total intx_fail_episode intx_fail_open intx_fail_in_episode intx_fail_last_errno intx_fail_last_path
 * intx_fail_last_seq intx_fail_last_asserts intx_asserted intx_masked intx_trigger_index intx_line_gen
 * intx_fail_last_gen.  Call on a snapshot taken under the caller's lock.  Returns snprintf's result. */
int pvg_irq_line_report(const PvgIrqLine *l, char *buf, size_t len);

/* D-PVG-MSI-DISABLED-RAISE: the line's irq_* report tokens (no quotes): irq_msi_disabled_raises.  The backend report
 * puts them after path= and before the first quoted value; qdev-host repeats them, with the intx_* tokens, next to
 * irqs / irqs dropped.  Snapshot as above. */
int pvg_irq_line_irq_report(const PvgIrqLine *l, char *buf, size_t len);

/* A guest BAR0 read at offset is about to be served (INTx acknowledgement). */
void pvg_irq_line_bar0_read(PvgIrqLine *l, uint32_t offset);

/* The client's INTx MASK/UNMASK.  can_signal: the device may trigger now; otherwise a re-assert is returned in
 * *deferred and the caller raises it again later.  Returns the trigger's result or 0. */
int pvg_irq_line_mask(PvgIrqLine *l, bool mask, bool can_signal, bool *deferred);

/* D-ARM64-WAKE-WS-HANG B'' observations of the mapper's RING_RD (BAR0 0x1250), reported by the BAR0 glue after the access terminal, under
 * the caller's lock (irq=msi: ignored).  Only a counter value the guest really holds is an observation (12-11 ruling
 * condition 1):
 *  _load():    a 64-bit read.  served: the guest now holds value.  Refused (device stopped; the all-ones reply is no
 *              counter value): unknown.
 *  _store():   a 64-bit write.  Only the stock bring-up zero initialization is an observation: admitted, value 0
 *              and a confirmed zero readback.  QMetal Mapper::mmio_write(REG_RING_RD) stores only while no ring is
 *              mapped (qmu_iosurface_mapper.cpp), so any other store (refused, ignored, or non-zero) leaves the
 *              observation unchanged.
 *  _partial(): a 4-byte access: the 64-bit counter is not observed whole, unknown. */
void pvg_irq_line_mapper_load(PvgIrqLine *l, bool served, uint64_t value);
void pvg_irq_line_mapper_store(PvgIrqLine *l, bool admitted, uint64_t value, bool readback_valid, uint64_t readback);
void pvg_irq_line_mapper_partial(PvgIrqLine *l);

/* Under the caller's lock, before an UNMASK decision: true when the caller should read the device's RING_RD now,
 * outside its lock, into smp->ring_rd (smp->valid = the read was served) and then decide with
 * pvg_irq_line_mask_sampled(..., smp).  False (nothing to sample): decide with smp = NULL. */
bool pvg_irq_line_mapper_sample_begin(PvgIrqLine *l, bool mask, PvgMapperSample *smp);

/* pvg_irq_line_mask() with the mapper sample (NULL: exactly pvg_irq_line_mask()).  At UNMASK a mapper completion
 * is pending when the sampled RING_RD is above the value the guest holds; a pending completion re-asserts the line.
 * Only the mapper counter establishes this override: a non-mapper raise between the sample and the decision is
 * decided by the raise/ack rule. */
int pvg_irq_line_mask_sampled(PvgIrqLine *l, bool mask, bool can_signal, bool *deferred, const PvgMapperSample *smp);

/* Device reset or a new client: INTx starts again from the client's enable.  A new line generation; closes a
 * failure episode (history kept); the mapper's observed RING_RD is unknown again. */
void pvg_irq_line_reset(PvgIrqLine *l);

#endif
