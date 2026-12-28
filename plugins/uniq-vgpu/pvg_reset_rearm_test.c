/* pvg_reset_rearm_test - D-QDEV-RESET-FAILED-REARM: pvg_reset after a QMetal device reset that fails.
 *
 * Item spec: /srv/project/_l162/D-QDEV-RESET-FAILED-REARM.md (lane L162, from the QMetal R3 r3 audit
 * AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261219T182449Z).  The contract under test, for VFU_RESET_DEVICE and
 * VFU_RESET_PCI_FLR when qmu_session_reset_for_device_reset returns a failure other than QMU_NOT_SUPPORTED:
 *   - the reset is refused to its caller: pvg_reset returns -1 with errno EIO.  libvfio-user (third_party, the pinned
 *     copy) answers VFIO_USER_DEVICE_RESET with that errno (libvfio-user.c device_reset 912-922, handle_request
 *     1387-1389 and 1411-1416) and fails an FLR's config-space write with it (pci_caps.c 329-336); QEMU's vfio-user
 *     client (v10.1.2 and the local 10.2.50 tree, the same code) prints "reset reply error" and goes on with
 *     vfio_pci_post_reset (hw/vfio-user/device.c 72-74, pci.c vfio_user_pci_reset), or reports the failed config write
 *     and goes on (hw/vfio/pci.c vfio_pci_write_config): no abort, retry or wedge;
 *   - the firmware PCI identity is not re-armed (config space keeps the device ids);
 *   - guest MMIO stays refused (pvg_mmio_admit: reads all-ones, writes dropped, the Session's MMIO entries not called);
 *   - one terminal "[reset][ERROR] DEVICE_RESET_LIFECYCLE ... phase=device_unavailable" line per refused reset;
 *   - a further reset of the same device is refused the same way, without calling the Session's reset again.
 * Reference (spec section 3): -[PGDevice reset] cannot fail (host decompile ParavirtualizedGraphics-host-lc.c
 * 50724-50743); the closest reference terminal is a refusal to the caller with nothing served (25G83 -[_PGDevice
 * willResume...] 0x22c75ba18, "Host device fails to provide requested capabilities.").
 * Cases R-1 device reset, R-2 FLR, R-3 a repeated reset, R-4 no reset entry point, R-5 a stopped device.
 * Controls: P-1 QMU_OK (re-armed, MMIO admitted, no terminal line); P-2 QMU_NOT_SUPPORTED, the native_eeee_source
 * hold (today's behaviour: re-armed with the "reset unqualified" line).
 *
 * The recovery, through the production reload path (r2, audit decision 20261219T210925Z): availability comes back at
 * one terminal only, a successor that completed its setup and its worker restart or state hand-over.
 *   R-6 a refused reset, then a successor whose setup fails at its slot replay (the production hook
 *       uniq_vgpu_test_fail_slot_replays) after its Session pointer is installed: no phase=device_available; guest
 *       MMIO refused; a guest reset -1 errno EIO, not reaching the partial Session, not re-armed;
 *   P-3 the host's recovery reload, a successor that completes: one phase=device_available, after the reload's
 *       terminal line; MMIO admitted; the next guest reset served and re-armed; a --reset reload of the available
 *       device re-arms and publishes nothing;
 *   P-4 (reworked by the recovery rule below; r2's P-4 was a hand-over from the refused-reset Session ending in ROLLBACK
 *       OK): a suspend-capable library refuses a reset; the recovery reload onto a successor that would refuse a
 *       hand-over takes nothing from the unavailable Session (no willSuspend / finishSuspend), creates the successor
 *       fresh (no willResume), re-arms the firmware identity and bumps the handshake generation as a --reset reload
 *       does; RELOAD OK publishes one phase=device_available; MMIO admitted; reset served;
 *   R-7 (reworked likewise; r2's R-7, a failed rollback, is reachable only from an available device now: U-4) the
 *       recovery of an unavailable suspend-capable device whose successor's setup fails at its slot replay: still no
 *       hand-over and no rollback (stage=session_create); no phase=device_available; MMIO refused; reset -1 errno EIO.
 *
 * The recovery rule (coordinator ruling 2026-12-19, question 2): recovering an unavailable device hands NO state over
 * from the installed Session, which is suspect (it refused a reset or was partly set up): the successor is created
 * fresh, as by --reset, so the guest sees a reset device.  P-4, R-7, and the U-4 recovery below check it.
 *
 * D-L165-UNAVAILABLE-HOST-INGRESS (the same ruling, hold 1): while the device is unavailable every host / VMM entry
 * that would reach the installed Session is refused at the plugin boundary with that entry's existing refusal and one
 * rate-limited "[ingress][WARN] ... (entry=<entry> reason=<reason>)" line, making no Session call and changing no state
 * a later Session would need replayed.  On a suspend-capable library that refused a reset:
 *   I-1 ui_info: -ENODEV, nothing accepted;
 *   I-2, I-3: CONTRACT REVISION D-L165-SLOT-REATTACH (coordinator ruling 2026-12-20, S1; this contract is ours, not
 *       reference-derived).  Before: a display attach / detach of a slot was refused -ENODEV, the slot unchanged, so a
 *       request made while the device was unavailable was lost (the reload's slot replay applied the old state).  Now,
 *       while the device is unavailable and recoverable, the request is KEPT: 0, no Session call, not a refusal (the
 *       refusal count unchanged, no "[ingress][WARN]" line), one INFO line, the accepted desired slot (slots[k])
 *       unchanged; the reload that recovers the device applies it (its slot replay, pvg_slots_apply);
 *   I-2 display attach of slot 1 (a new display replacing its accepted one): kept, 0;
 *   I-3 display detach of slot 1 (after I-2): kept, 0;  I-4 the panel's list (port 0): -ENODEV, none kept;
 *   I-5 a scaler transform: answered not-ready, the executor not called;  I-6 the scaler hello: not ready;
 *   I-7 the INTx UNMASK's RING_RD sample: not served;  I-8 the backend report: served without the Session's
 *       physical identity and with state_handover=0 (the recovery hands nothing over), no line;
 *   I-9 the bootstrap present tick: not passed to the Session;  I-10 the rate limit (refusals 1, 2, 4 logged);
 *   I-R after the recovery reload each entry reaches the successor again, with no refusal line (slot 1: I-3's kept
 *       detach emptied it at the recovery's replay, so its detach answers -ENOTCONN, then its attach is accepted).
 * Each I- case counts the stand-in's Session calls (stub_succ_session_calls) across the entry: 0 while unavailable.
 *
 * D-L165-SLOT-REATTACH (coordinator ruling 2026-12-20, S1 with its conditions): slot requests made while the device is
 * unavailable, on display-ports=4 (slots 1 and 3 with an accepted display, slot 2 none), made unavailable by a refused
 * guest reset:
 *   SR-1 an attach of an empty slot: kept (I-2's checks);
 *   SR-2 a display replaced while unavailable, twice (the last request wins): nothing of the slot's output released at
 *        the requests (its target kept, no release, still shown; with per-port frames, as a release would be queued);
 *        one INFO line per request, each naming the replacement;
 *   SR-3 a detach of an accepted display: kept (I-3's checks);
 *   SR-4 a kept attach undone by a detach: 0, nothing left to apply; a further detach: -ENOTCONN (nothing connected),
 *        no line, no Session call, not a refusal;
 *   SR-5 a terminal stop (retired: the stop phase; exiting: the quit stop): refused -ENODEV, nothing kept, counted as
 *        a refusal (the refusal count +1 each);
 *   SR-6 the recovery reload's slot replay (pvg_slots_apply) applies each kept request as a normal one: slot 1 the last
 *        kept display, slot 2 the kept one (not SR-5's refused one), slot 3 empty; the accepted state follows; one INFO
 *        line per applied request, no ERROR;
 *   SR-7 the replaced display's output released once, at the replay: the old Session's slot target returned by the
 *        reload teardown (pvg_slots_reload_teardown), exactly once;
 *   SR-8 consumed: the next reload of the available device replays the accepted slots, no kept request;
 *   SR-9 a kept request refused at the replay leaves what a refused normal attach leaves: (a) a normal attach the
 *        Session refuses (the stand-in's knob): -EIO, the accepted display kept and attached again; (b) the same request
 *        kept while unavailable, refused at the recovery's replay (the production hook uniq_vgpu_test_fail_slot_replays,
 *        as a QMetal refusal): the recovery completes, and the plugin's accepted slot and the successor's port equal
 *        (a)'s; one ERROR line naming the dropped request;
 *   SR-10 the quit stop of an unavailable device whose Session is gone is terminal too: refused -ENODEV, counted,
 *        nothing kept;
 *   SR-11 (r2, audit REWORK 20261220T030727Z) recovery attempts that fail after their slot replay (at the worker
 *        restart) settle nothing, whether their Session refused or accepted the kept requests: the requests stay kept,
 *        the accepted slots unchanged, no terminal line (one INFO line per kept request); the attempt that recovers
 *        the device applies them;
 *   SR-12 a kept attach refused by a failed attempt and then by the recovering one: one ERROR line, at the recovery,
 *        and the slot keeps its accepted display.
 *   SR-13, SR-14 (D-L165-SLOT-REPLAY-REFUSED-HOST-STATE, slot_outcome_cases): the kept attach's outcome named in the
 *        backend report (slot<k>_kept=pending|attached|refused); a kept detach then a kept attach, the attach refused,
 *        leaves the slot empty, as the same requests served at once.
 *
 * D-L165-RELOAD-PARTIAL-SESSION (coordinator ruling 2026-12-19): a failed reload of a device that was AVAILABLE.  Every
 * reload exit is one of: RELOAD OK (the successor serves), ROLLBACK OK (the previous library re-created and resumed
 * serves), or - past the point where the previous Session stops serving as it was - unavailable: one
 * "phase=device_unavailable reason=reload_failed" line, guest MMIO refused, a guest reset -1 errno EIO reaching no
 * Session, the host's plugin quiesce/resume (qdev-host plugin_resume, called after every reload) calling nothing in the
 * Session, the operator's reply naming it (backend report last_reload_error, as qdev-host reload_reply reads it), and
 * a later successful reload re-opening the device exactly once.  A reload refused before any change (preload,
 * willSuspend) changes nothing: the current Session keeps serving.
 *   U-1 the stop phase fails (the current Session's producer quiesce): unavailable; recovered by a reload;
 *   U-2 the successor's setup fails at its slot replay, no rollback (the current library has no suspend API):
 *       unavailable, the partial Session unreachable; recovered by a reload;
 *   U-3 the successor refuses the suspend state, the rollback restores the previous library: it serves (MMIO, reset
 *       served and re-armed), no unavailable line, nothing republished, the reply names the rollback;
 *   U-4 the successor refuses the state and the rollback's re-creation fails at its slot replay: unavailable, the
 *       partial Session unreachable; recovered by a reload onto a suspend-capable library that takes no state from
 *       the partial Session (the recovery rule; 9fa6a0b recovered it by a hand-over);
 *   U-5 refused before any change (a missing library; willSuspend refused): the current Session serves, no line;
 *   U-6 refused before any change on an unavailable device: it stays unavailable, nothing published.
 * The named gap stage=state_handover (coordinator GO 2026-12-20, a test-only seam: the served library's recorded path
 * cleared, the only state in which a failed hand-over has no rollback; production setup always records a path):
 *   U-7 the successor refuses the suspend state (willResume) before any display worker started: unavailable with
 *       stage=state_handover, no rollback, no worker started; recovered fresh (no hand-over from that Session);
 *   U-8 the successor accepts the state, its display workers start for finishRestore, then didResume fails
 *       (STUB_SUCC_DID_RESUME_FAIL): unavailable with stage=state_handover and those workers left running (idle here;
 *       work dispatched to them while unavailable is the dispatch cases' contract, not exercised in U-8); the recovery
 *       joins them and starts its own, fresh.
 *
 * D-L165-AUTONOMOUS-WORK (audit decision 20261219T224433Z, blocker 1): while the device is unavailable no autonomous
 * worker or timer path takes Session work: each checks availability before its first acquisition, and the work it
 * accepted before the transition is released (not run).  On a library without the optional reset export, so that the
 * refused reset leaves the display workers running (pvg_qmetal_device_reset returns before it stops them):
 *   T-1 the guest's admitted IOSFC MAP_ADDR write arms the present timer (its ticks reach the Session); a refused reset
 *       makes the device unavailable with the timer armed and no tick in flight: over three and more periods the
 *       timer makes no Session call (no acquisition, invoke, release or tick), its first expiry is refused with one
 *       "(entry=present_tick ...)" line and the timer stops;
 *   A-1 QMetal's new-frame signal (port 0 and a slot): no device-loop job, no host work taken;
 *   A-2 QMetal's cursor callbacks (show, move, glyph; a slot's move): no job, no Session call, the shown flag unchanged;
 *   A-3 (r2, audit decision 20261219T231809Z: through the real FIFO, queued before the transition and dequeued after)
 *       the device loop is held behind an ownerless barrier job while the real callbacks queue, with the device
 *       serving, the two frame handlers (port 0, slot 1) and four cursor jobs (show, move, glyph; slot 1's move), each
 *       with its retained host work; the reset is refused, the barrier released and the same FIFO drained: no start
 *       job runs (no Session invoke, no cursor position read, no leaf line), each one's host work is released once,
 *       the slot's signal is counted dropped, one refusal line per entry at its next power of two;
 *   A-4 in the same FIFO behind them, a terminal accepted before the transition, QMetal's frame_completed of the frame
 *       in flight with a frame chained behind it: it runs exactly once (the one invoke), the chained frame is not
 *       started, its deferred host work is released, pending_frames back to 0;
 *   T-R / A-R after a recovery reload the timer arms on the successor and ticks again, the cursor and the frame signal
 *       reach its device loop, with no refusal line;
 *   T-2 a present source merged (its root acquired, as a tick does) just before the next transition is released and
 *       not run: one release, no invoke, tick or acquisition; one refusal line and the timer stops.
 *
 * D-L165-WORKER-UNWIND (the same decision, blocker 2): a display-worker launch that fails after others started.  The
 * reload's worker restart fails at a later launch; every worker it started is joined on that failure path (none is
 * recorded as running), the device is unavailable (stage=worker_restart), and the recovery reload runs on its own
 * fresh workers (no stale handle) and publishes the device once over the failure and the recovery:
 *   W-1 the second render worker's launch fails;  W-2 the present worker's launch fails (both render workers started).
 * The starts and joins are observed by a double of pthread_create / pthread_join for the code of uniq-vgpu.c only
 * (macros below): it records the display workers (pvg_render_thread, pvg_present_thread) and fails the n-th launch.
 *
 * D-L165-DISPATCH-ENVELOPE (audit decision 20261219T231809Z): work queued while the device served and dequeued after
 * the transition, at the dispatch points themselves.  On a library without the reset export whose stand-in has a
 * Vulkan context token, owned frames and an encode (STUB_SUCC_VULKAN), the render workers held at their launch (the
 * pthread_create double starts them behind a gate the test opens):
 *   D-1 the served device: each of four new-frame signals (port 0 twice, slot 1 twice) is acknowledged exactly once on
 *       the Session's context before its callback returns (QMetal's frame-signal contract), and queues its handler;
 *       the handlers prepare one frame per port into the render queue (port 0's second signal chained behind it, the
 *       slot's merged as its again), nothing encoded;
 *   D-1r after the refused reset, two signals (port 0, slot 1): each still acknowledged once on that context, with no
 *       host work (no acquisition, retain, invoke or release), one Session call each (the accessor of the context), no
 *       job;
 *   D-2 the render workers let go: the two prepared frames, queued before the transition, are dequeued after it and not
 *       encoded; each prepared reference is released exactly once and its completion runs on the device loop as that
 *       frame's no-pixel terminal: port 0 leaves pending_frames at 0 with its chained frame's host work released, slot 1
 *       is no longer busy with its again's host work released; the only invokes are those two terminals; nothing held;
 *   D-R the recovery reload: the successor's signal is acknowledged and its frame prepared and encoded;
 *   D-3 terminals of work accepted before the next transition, queued behind the held device loop and drained after
 *       it: port 0's owned-frame done envelope (QMetal's done adopting the terminal reference) and a QMetal display
 *       completion (schedule_display_completion) each run exactly once under their host work, the terminal reference
 *       is released exactly once, pending_frames back to 0, nothing held.
 *
 * D-L165-RECOVERY-FLAG (coordinator GO 2026-12-20, option A): every unavailable terminal (still_unavailable) and every
 * recovery (available_again) also checks the backend report's structured token device_available=0 / =1: once, before
 * " path=" and the first quoted value, where qdev-host's reload admission reads it (tools/test-reload-guard.sh covers
 * the admission itself).
 *
 * Doubles (their scope): the libmlapi entries of a test vtable (pvg_qvt): the device reset, mmio_read/mmio_write,
 * host-work acquire/invoke/release and the reload teardown's quiesce/destroy; for the reload cases, stand-in libmlapi
 * shared objects (stub_reset_successor.c, its build variants) that the production reload loads, binds and creates a
 * token Session on.  libvfio-user is the real library: one context with a PCI config space, never attached (its
 * socket is in the given directory; vfu_destroy_ctx removes it).  No GPU, Vulkan, QMetal Session, guest or QEMU.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#define _GNU_SOURCE   /* as uniq-vgpu.c defines it, before the first system header */
#include <pthread.h>
/* the display workers' launches and joins, observed (and a launch failed) at the libc boundary of uniq-vgpu.c */
static int wt_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg);
static int wt_join(pthread_t t, void **ret);
#define pthread_create wt_create
#define pthread_join wt_join
#define UNIQ_VGPU_TEST_HOOKS 1   /* the production slot-replay failure hook (uniq_vgpu_test_fail_slot_replays) */
#include "uniq-vgpu.c"
#undef pthread_create
#undef pthread_join

enum { WT_MAX = 256 };
static struct {
    pthread_t t;
    bool joined;
} wt_workers[WT_MAX];
static unsigned wt_started, wt_fail_at;   /* wt_fail_at: the n-th display-worker launch from now fails (0: none) */
static bool wt_is_worker(void *(*fn)(void *))
{
    return fn == pvg_render_thread || fn == pvg_present_thread;
}
/* D-cases: a render worker launched while wt_render_held is set waits at its start until the test lets it go, so the
 * jobs given to the render queue meanwhile stay queued (the production queue, the production worker after the gate) */
static pthread_mutex_t wt_gate_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wt_gate_cond = PTHREAD_COND_INITIALIZER;
static bool wt_render_held;
static void *wt_render_gate(void *arg)
{
    pthread_mutex_lock(&wt_gate_lock);
    while (wt_render_held) pthread_cond_wait(&wt_gate_cond, &wt_gate_lock);
    pthread_mutex_unlock(&wt_gate_lock);
    return pvg_render_thread(arg);
}
static void wt_render_hold(bool hold)
{
    pthread_mutex_lock(&wt_gate_lock);
    wt_render_held = hold;
    pthread_cond_broadcast(&wt_gate_cond);
    pthread_mutex_unlock(&wt_gate_lock);
}
static int wt_create(pthread_t *t, const pthread_attr_t *attr, void *(*fn)(void *), void *arg)
{
    bool gated;
    int r;

    if (wt_is_worker(fn) && wt_fail_at && --wt_fail_at == 0) {
        return EAGAIN;   /* as pthread_create without the resources for another thread */
    }
    pthread_mutex_lock(&wt_gate_lock);
    gated = fn == pvg_render_thread && wt_render_held;
    pthread_mutex_unlock(&wt_gate_lock);
    r = pthread_create(t, attr, gated ? wt_render_gate : fn, arg);
    if (r == 0 && wt_is_worker(fn)) {
        if (wt_started >= WT_MAX) { fprintf(stderr, "wt_create: more than %d workers\n", WT_MAX); exit(2); }
        wt_workers[wt_started].t = *t;
        wt_workers[wt_started].joined = false;
        wt_started++;
    }
    return r;
}
static int wt_join(pthread_t t, void **ret)
{
    int r = pthread_join(t, ret);

    for (unsigned i = 0; r == 0 && i < wt_started; i++) {
        if (!wt_workers[i].joined && pthread_equal(wt_workers[i].t, t)) {
            wt_workers[i].joined = true;   /* a live thread's id is never reused: the first unjoined match is it */
            break;
        }
    }
    return r;
}
/* the display workers started since launch FROM and not joined */
static unsigned wt_unjoined_since(unsigned from)
{
    unsigned n = 0;

    for (unsigned i = from; i < wt_started; i++) n += !wt_workers[i].joined;
    return n;
}

static unsigned rr_checks, rr_failures;
static void rr_check(bool ok, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void rr_check(bool ok, const char *fmt, ...)
{
    va_list ap;

    rr_checks++;
    if (!ok) rr_failures++;
    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* ---- the libmlapi doubles ---- */
static qmu_status stub_status;
static unsigned stub_resets, stub_reads, stub_writes, stub_acquires, stub_releases;
static int work_token, session_token;
static qmu_status stub_reset(qmu_session *d)
{
    (void)d;
    stub_resets++;
    return stub_status;
}
static uint64_t stub_mmio_read(qmu_session *d, uint32_t off, unsigned size)
{
    (void)d; (void)size;
    stub_reads++;
    return 0x5a5a0000u | off;
}
static void stub_mmio_write(qmu_session *d, uint32_t off, uint64_t v, unsigned size)
{
    (void)d; (void)off; (void)v; (void)size;
    stub_writes++;
}
static qmu_session_work *stub_acquire(qmu_session *d)
{
    (void)d;
    stub_acquires++;
    return (qmu_session_work *)(void *)&work_token;
}
static void stub_invoke(qmu_session_work *w, void (*fn)(void *), void *opaque)
{
    (void)w;
    fn(opaque);
}
static void stub_release(qmu_session_work *w)
{
    (void)w;
    stub_releases++;
}

static struct pvg_qmu_vt vt;
static vfu_ctx_t *ctx;

enum { FW_VID = 0x106b, FW_DID = 0xeeee, DEV_VID = 0x106b, DEV_DID = 0xeee1 };
enum { PROBE_REG = 0x1004 };   /* any register but the IOSFC ones (pvg_mmio_write_call's present commands) */

/* A device that booted once: its firmware identity is configured and was ended by the guest's first BAR0 access, so
 * config space shows the device ids and fw_identity_armed is false (spec R-1's precondition). */
static PvgState *fresh(qmu_status status)
{
    PvgState *s = g_new0(PvgState, 1);

    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->backing_lock, NULL);
    pthread_mutex_init(&s->present_lock, NULL);
    pthread_mutex_init(&s->log_lock, NULL);
    pthread_cond_init(&s->log_cond, NULL);
    s->log_started = true;   /* the device log queue keeps the lines (no log thread drains it here) */
    s->qmu_dev = (qmu_session *)(void *)&session_token;
    s->vfu = ctx;
    s->fw_identity = true;
    s->fw_vendor_id = FW_VID;
    s->fw_device_id = FW_DID;
    s->pci_vendor_id = DEV_VID;
    s->pci_device_id = DEV_DID;
    s->fw_identity_armed = false;
    pvg_apply_pci_ids(s, ctx);
    stub_status = status;
    stub_resets = stub_reads = stub_writes = stub_acquires = stub_releases = 0;
    return s;
}

static unsigned log_count(PvgState *s, const char *needle)
{
    unsigned n = 0;

    pthread_mutex_lock(&s->log_lock);
    for (PvgLogEntry *e = s->log_head; e; e = e->next) n += strstr(e->text, needle) != NULL;
    pthread_mutex_unlock(&s->log_lock);
    return n;
}

typedef struct {
    int rc, err;
    bool armed;
    uint16_t vid, did;
    uint32_t value;
    unsigned reads, writes, resets, unavailable;
} Outcome;

/* pvg_reset(TYPE), then one guest MMIO read and write as the guest's next boot would make them */
static Outcome reset_then_mmio(PvgState *s, vfu_reset_type_t type)
{
    vfu_pci_config_space_t *cs = vfu_pci_get_config_space(ctx);
    Outcome o = { 0 };
    unsigned r0, w0;

    errno = 0;
    o.rc = pvg_reset(s, type);
    o.err = errno;
    o.armed = s->fw_identity_armed;
    o.vid = cs->hdr.id.vid;
    o.did = cs->hdr.id.did;
    r0 = stub_reads;
    w0 = stub_writes;
    o.value = pvg_mmio_read(s, PROBE_REG);
    pvg_mmio_write(s, PROBE_REG, 1);
    o.reads = stub_reads - r0;
    o.writes = stub_writes - w0;
    o.resets = stub_resets;
    o.unavailable = log_count(s, "phase=device_unavailable");
    return o;
}

/* R-1 / R-2: a failed QMetal reset on a device reset or an FLR */
static void refused(const char *id, vfu_reset_type_t type, const char *what)
{
    PvgState *s = fresh(QMU_ERROR);
    Outcome o = reset_then_mmio(s, type);

    rr_check(o.resets == 1, "%s %s, QMU_ERROR: the Session's reset was called once (got %u)", id, what, o.resets);
    rr_check(o.rc == -1 && o.err == EIO, "%s %s, QMU_ERROR: refused to the reset caller, -1 errno EIO (got %d errno %d)",
             id, what, o.rc, o.err);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "%s %s, QMU_ERROR: the firmware identity is not re-armed (armed=%d, config space %04x:%04x)", id, what,
             o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0,
             "%s %s, QMU_ERROR: guest MMIO refused (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", id, what,
             o.value, o.reads, o.writes);
    rr_check(o.unavailable == 1, "%s %s, QMU_ERROR: one phase=device_unavailable line (got %u)", id, what,
             o.unavailable);
}

/* R-3: a further reset of the device the failed reset left unavailable */
static void refused_again(void)
{
    PvgState *s = fresh(QMU_ERROR);
    Outcome first = reset_then_mmio(s, VFU_RESET_DEVICE);
    Outcome o = reset_then_mmio(s, VFU_RESET_DEVICE);

    rr_check(first.rc == -1 && o.rc == -1 && o.err == EIO,
             "R-3 a second device reset: refused again, -1 errno EIO (got %d, then %d errno %d)", first.rc, o.rc, o.err);
    rr_check(o.resets == 1, "R-3 the Session's reset is not called again on the unavailable device (calls %u)",
             o.resets);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-3 still not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0,
             "R-3 guest MMIO still refused (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", o.value, o.reads,
             o.writes);
    rr_check(o.unavailable == 2, "R-3 a phase=device_unavailable line for each refused reset (got %u)", o.unavailable);
}

/* R-4: a libmlapi without qmu_session_reset_for_device_reset (the PGDevice reset cannot be applied: the old epoch
 * stays and the guest's next boot stalls at its first host wait) - refused like a failed reset */
static void refused_no_entry(void)
{
    PvgState *s = fresh(QMU_OK);
    Outcome o;

    vt.session_reset_for_device_reset = NULL;
    o = reset_then_mmio(s, VFU_RESET_DEVICE);
    vt.session_reset_for_device_reset = stub_reset;
    rr_check(o.rc == -1 && o.err == EIO, "R-4 no reset entry point: refused, -1 errno EIO (got %d errno %d)", o.rc,
             o.err);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-4 no reset entry point: not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0 && o.unavailable == 1,
             "R-4 no reset entry point: guest MMIO refused (read 0x%08x, %u/%u calls), one phase=device_unavailable "
             "line (%u)", o.value, o.reads, o.writes, o.unavailable);
}

/* R-5: a reset of a device after its stop phase (the client connection was lost and a new client connected: "a new
 * client gets a dead device") - refused, no Session call, no re-arm */
static void refused_stopped(void)
{
    PvgState *s = fresh(QMU_OK);
    Outcome o;

    s->retired = true;
    o = reset_then_mmio(s, VFU_RESET_DEVICE);
    rr_check(o.rc == -1 && o.err == EIO && o.resets == 0,
             "R-5 stopped device: refused, -1 errno EIO, no Session reset call (got %d errno %d, %u calls)", o.rc,
             o.err, o.resets);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID,
             "R-5 stopped device: not re-armed (armed=%d, config space %04x:%04x)", o.armed, o.vid, o.did);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0 && o.unavailable == 1,
             "R-5 stopped device: guest MMIO refused (read 0x%08x, %u/%u calls), one phase=device_unavailable line "
             "(%u)", o.value, o.reads, o.writes, o.unavailable);
}

/* ---- the recovery through the production reload path (R-6, P-3, P-4, R-7) ---- */
static char lib_plain[PATH_MAX], lib_susp[PATH_MAX], lib_refuse[PATH_MAX], lib_refuse_arm[PATH_MAX];
static pthread_t loop_thread;

/* the first Session's teardown on the test vtable (pvg_stop_phase_reversible, pvg_reload_teardown); U-1 makes its
 * producer quiesce fail */
static qmu_status vt_quiesce_status = QMU_OK;
static unsigned vt_calls;
static qmu_status vt_quiesce(qmu_session *d) { (void)d; vt_calls++; return vt_quiesce_status; }
static void vt_rethrow(qmu_session *d) { (void)d; vt_calls++; }
static void vt_destroy(qmu_session *d) { (void)d; vt_calls++; }
static void vt_target_release(qmu_display_target *t) { (void)t; }

/* a stand-in instance's counter or knob, read through the current instance's handle (pvg_reload_preload's dlopen); on
 * the first Session (the test vtable, no instance handle) the test vtable's own counters */
static unsigned inst_get(PvgState *s, const char *name)
{
    const unsigned *p = s->qmu_ns ? dlsym(s->qmu_ns, name) : NULL;

    if (!s->qmu_ns) {
        if (!strcmp(name, "stub_succ_mmio_reads")) return stub_reads;
        if (!strcmp(name, "stub_succ_mmio_writes")) return stub_writes;
        if (!strcmp(name, "stub_succ_resets")) return stub_resets;
        if (!strcmp(name, "stub_succ_session_calls"))
            return stub_reads + stub_writes + stub_resets + stub_acquires + stub_releases + vt_calls;
    }
    return p ? *p : 0xdeadu;
}
static void inst_set(PvgState *s, const char *name, int value)
{
    int *p = s->qmu_ns ? dlsym(s->qmu_ns, name) : NULL;

    if (p) *p = value;
}
static void inst_set_reset_status(PvgState *s, int status)
{
    inst_set(s, "stub_succ_reset_status", status);
}
/* a counter of the CURRENT instance that stays readable after a reload replaces it: the stand-ins export no
 * qmu_library_retire, so a replaced instance is never dlclosed (pvg_reload_adopt_and_create) */
static const unsigned *inst_ptr(PvgState *s, const char *name)
{
    return s->qmu_ns ? dlsym(s->qmu_ns, name) : NULL;
}

static unsigned log_len(PvgState *s)
{
    unsigned n = 0;

    pthread_mutex_lock(&s->log_lock);
    for (PvgLogEntry *e = s->log_head; e; e = e->next) n++;
    pthread_mutex_unlock(&s->log_lock);
    return n;
}
/* the index of the first line at or after FROM holding NEEDLE, or -1 */
static int log_find(PvgState *s, unsigned from, const char *needle)
{
    int i = 0, at = -1;

    pthread_mutex_lock(&s->log_lock);
    for (PvgLogEntry *e = s->log_head; e && at < 0; e = e->next, i++) {
        if ((unsigned)i >= from && strstr(e->text, needle)) at = i;
    }
    pthread_mutex_unlock(&s->log_lock);
    return at;
}
static unsigned log_count_from(PvgState *s, unsigned from, const char *needle)
{
    unsigned i = 0, n = 0;

    pthread_mutex_lock(&s->log_lock);
    for (PvgLogEntry *e = s->log_head; e; e = e->next, i++) n += i >= from && strstr(e->text, needle) != NULL;
    pthread_mutex_unlock(&s->log_lock);
    return n;
}

/* A booted device on the test vtable's Session, with what the reload path runs on: the device loop, the scanout, a
 * second display port whose slot 1 holds an accepted display (so every new Session replays it, pvg_slots_apply). */
static PvgState *reload_device(void)
{
    PvgState *s = fresh(QMU_ERROR);

    pthread_cond_init(&s->present_cond, NULL);
    pthread_mutex_init(&s->render_lock, NULL);
    pthread_cond_init(&s->render_cond, NULL);
    pthread_mutex_init(&s->loop_lock, NULL);
    pthread_cond_init(&s->loop_cond, NULL);
    s->display_width = s->display_height = 32;
    if (pvg_scanout_init(s, 32 * 32 * 4)) { perror("pvg_scanout_init"); exit(2); }
    pvg_slots_output_init(s);
    s->display_ports = 2;
    s->slots[1].attached = true;
    s->slots[1].nmodes = 1;
    s->slots[1].modes[0].width = s->slots[1].modes[0].height = 32;
    vt.session_quiesce_host_callback_producers_deferred = vt_quiesce;
    vt.session_rethrow_quiesce = vt_rethrow;
    vt.destroy = vt_destroy;
    vt.display_target_release = vt_target_release;
    pvg_qvt = &vt;
    if (pthread_create(&loop_thread, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    return s;
}

/* stop the workers a reload started, then the device loop */
static void reload_device_end(PvgState *s)
{
    if (s->present_started || s->render_started) (void)pvg_stop_phase_reversible(s);
    pthread_mutex_lock(&s->loop_lock);
    s->loop_stop = true;
    pthread_cond_broadcast(&s->loop_cond);
    pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop_thread, NULL);
}

typedef struct {
    uint32_t value;
    unsigned reads, writes;
    int rc, err;
    unsigned resets;
    bool armed;
    uint16_t vid, did;
} InstOutcome;

/* the guest's next boot on the current instance: one MMIO read and write, then a device reset */
static InstOutcome inst_mmio_then_reset(PvgState *s)
{
    vfu_pci_config_space_t *cs = vfu_pci_get_config_space(ctx);
    const unsigned r0 = inst_get(s, "stub_succ_mmio_reads"), w0 = inst_get(s, "stub_succ_mmio_writes");
    unsigned z0;
    InstOutcome o = { 0 };

    o.value = pvg_mmio_read(s, PROBE_REG);
    pvg_mmio_write(s, PROBE_REG, 1);
    o.reads = inst_get(s, "stub_succ_mmio_reads") - r0;
    o.writes = inst_get(s, "stub_succ_mmio_writes") - w0;
    z0 = inst_get(s, "stub_succ_resets");
    errno = 0;
    o.rc = pvg_reset(s, VFU_RESET_DEVICE);
    o.err = errno;
    o.resets = inst_get(s, "stub_succ_resets") - z0;   /* the reset calls this reset made */
    o.armed = s->fw_identity_armed;
    o.vid = cs->hdr.id.vid;
    o.did = cs->hdr.id.did;
    return o;
}

/* D-L165-RECOVERY-FLAG (coordinator GO 2026-12-20, option A): the backend report states the device's availability in
 * one structured token, device_available=0|1, before " path=" and before the first quoted value (qdev-host's reload
 * admission reads only that structured part and admits a reload of an unavailable device under an attached guest as
 * a recovery).  want: 0 unavailable, 1 available. */
static void report_available(PvgState *s, const char *id, int want)
{
    static const char key[] = "device_available=";
    char rep[4096];
    const char *path, *quote;
    unsigned n = 0;
    int got = -1;
    bool structured = true;

    if (!pvg_backend_report(s, rep, sizeof rep)) {
        rr_check(false, "%s the backend report is served", id);
        return;
    }
    path = strstr(rep, " path=");
    quote = strchr(rep, '\'');
    for (const char *p = strstr(rep, key); p; p = strstr(p + 1, key)) {
        if (p != rep && p[-1] != ' ') continue;   /* a longer key ending in device_available */
        const char *v = p + sizeof key - 1;
        n++;
        got = (v[0] == '0' || v[0] == '1') && (v[1] == ' ' || !v[1]) ? v[0] - '0' : -2;
        structured &= path && p < path && (!quote || p < quote);
    }
    rr_check(n == 1 && got == want && structured,
             "%s the backend report: device_available=%d once in its structured part, before path= (%u token(s), "
             "value %d, before path= and the first quote %d)", id, want, n, got, structured);
}

/* the contract after a failed successor terminal: nothing published, MMIO refused, the reset refused */
static void still_unavailable(PvgState *s, const char *id, unsigned mark)
{
    const unsigned avail = log_count_from(s, mark, "phase=device_available");
    const unsigned u0 = log_count(s, "phase=device_unavailable");
    InstOutcome o = inst_mmio_then_reset(s);

    rr_check(avail == 0, "%s no phase=device_available after the failed terminal (%u)", id, avail);
    rr_check(o.value == 0xffffffffu && o.reads == 0 && o.writes == 0,
             "%s guest MMIO refused: read 0x%08x, the partial Session's mmio_read %u / mmio_write %u calls", id,
             o.value, o.reads, o.writes);
    rr_check(o.rc == -1 && o.err == EIO && o.resets == 0,
             "%s a guest reset: -1 errno EIO (got %d errno %d), the partial Session's reset not called (%u calls)", id,
             o.rc, o.err, o.resets);
    rr_check(!o.armed && o.vid == DEV_VID && o.did == DEV_DID && log_count(s, "phase=device_unavailable") == u0 + 1,
             "%s not re-armed (armed=%d, config space %04x:%04x), one more phase=device_unavailable line", id,
             o.armed, o.vid, o.did);
    report_available(s, id, 0);
}

/* the current Session serves: MMIO admitted; the next guest reset served by it and re-armed */
static void serving(PvgState *s, const char *id)
{
    InstOutcome o;

    inst_set_reset_status(s, QMU_OK);
    o = inst_mmio_then_reset(s);
    rr_check(o.value == (0x5a5a0000u | PROBE_REG) && o.reads == 1 && o.writes == 1,
             "%s guest MMIO admitted on the successor (read 0x%08x, %u/%u calls)", id, o.value, o.reads, o.writes);
    rr_check(o.rc == 0 && o.resets == 1 && o.armed && o.vid == FW_VID && o.did == FW_DID,
             "%s the next guest reset: served (%d, successor reset calls %u), re-armed (armed=%d, config space "
             "%04x:%04x)", id, o.rc, o.resets, o.armed, o.vid, o.did);
    pvg_fw_identity_bar0(s, PROBE_REG, false);   /* the rebooted guest's first BAR0 access ends the identity */
}

/* the contract after a successful successor terminal TERMINAL: one publication, after that line; then serving */
static void available_again(PvgState *s, const char *id, unsigned mark, const char *terminal)
{
    const int term_at = log_find(s, mark, terminal), avail_at = log_find(s, mark, "phase=device_available");
    const unsigned avail = log_count_from(s, mark, "phase=device_available");

    rr_check(avail == 1 && term_at >= 0 && avail_at > term_at,
             "%s one phase=device_available (%u), published after the terminal '%s' (lines %d, %d)", id, avail,
             terminal, term_at, avail_at);
    serving(s, id);
    report_available(s, id, 1);
}

static void reload_cases(void)
{
    PvgState *s = reload_device();
    unsigned mark;
    int rc;

    errno = 0;
    rc = pvg_reset(s, VFU_RESET_DEVICE);
    rr_check(rc == -1 && errno == EIO && log_count(s, "phase=device_unavailable") == 1,
             "R-6 setup: the first Session refuses the reset (%d), the device is unavailable", rc);

    /* R-6: the successor's setup fails after s->qmu_dev = dev (pvg_create_session: the slot replay) */
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    rc = pvg_backend_reload(s, lib_plain, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(rc == -EIO && s->qmu_dev && inst_get(s, "stub_succ_creates") == 1 &&
                 log_count_from(s, mark, "(test-injected failure)") == 1,
             "R-6 the successor's setup fails at its slot replay with its Session installed (reload %d, want %d; "
             "Session %p, creates %u)", rc, -EIO, (void *)s->qmu_dev, inst_get(s, "stub_succ_creates"));
    still_unavailable(s, "R-6", mark);

    /* P-3: the host's recovery reload (qdp.h v4: the caller reloads), a successor that completes */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    rr_check(rc == 0 && inst_get(s, "stub_succ_creates") == 1 && s->render_started && s->present_started,
             "P-3 the recovery reload completes: %d, its Session created, workers restarted", rc);
    available_again(s, "P-3", mark, "OK -> ");
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 1);
    rr_check(rc == 0 && s->fw_identity_armed && log_count_from(s, mark, "armed (backend reload)") == 1 &&
                 log_count_from(s, mark, "phase=device_available") == 0,
             "P-3 a --reset reload of the available device: %d, re-armed (%d), no phase=device_available (%u)", rc,
             s->fw_identity_armed, log_count_from(s, mark, "phase=device_available"));
    pvg_fw_identity_bar0(s, PROBE_REG, false);

    /* P-4: the recovery rule.  The unavailable device's Session refused a reset: nothing is taken from it; the successor
     * (one that would refuse a hand-over, so a hand-over would have ended in a rollback) is created fresh */
    rc = pvg_backend_reload(s, lib_susp, 0);   /* the current library has no suspend API: a legacy reload */
    inst_set_reset_status(s, QMU_ERROR);
    errno = 0;
    {
        const int rr = pvg_reset(s, VFU_RESET_DEVICE);
        rr_check(rc == 0 && rr == -1 && errno == EIO,
                 "P-4 setup: the suspend-capable library serves (%d), then refuses a reset (%d)", rc, rr);
    }
    {
        const unsigned *susp = inst_ptr(s, "stub_succ_suspend_calls");
        const unsigned susp0 = susp ? *susp : 0xdeadu;
        const uint64_t gen0 = s->handshake_generation;

        mark = log_len(s);
        rc = pvg_backend_reload(s, lib_refuse, 0);
        rr_check(rc == 0 && log_count_from(s, mark, "RELOAD #") == 1 && log_count_from(s, mark, "ROLLBACK") == 0 &&
                     s->qmu_path && !strcmp(s->qmu_path, lib_refuse),
                 "P-4 the recovery reload completes on the successor (%d, path %s), no rollback (%u lines)", rc,
                 s->qmu_path ? s->qmu_path : "?", log_count_from(s, mark, "ROLLBACK"));
        rr_check(susp && *susp == susp0 && log_count_from(s, mark, "suspend state captured") == 0,
                 "P-4 no hand-over from the unavailable device's Session: willSuspend / finishSuspend not called "
                 "(%u calls), no suspend state captured (%u)", susp ? *susp - susp0 : 0xdeadu,
                 log_count_from(s, mark, "suspend state captured"));
        rr_check(inst_get(s, "stub_succ_will_resumes") == 0 && inst_get(s, "stub_succ_creates") == 1,
                 "P-4 the successor is created fresh: no willResume (%u calls), one Session (%u)",
                 inst_get(s, "stub_succ_will_resumes"), inst_get(s, "stub_succ_creates"));
        rr_check(log_count_from(s, mark, "armed (backend reload)") == 1 && s->handshake_generation == gen0 + 1,
                 "P-4 as a --reset reload: the firmware identity re-armed (%u), handshake generation %" PRIu64
                 " -> %" PRIu64, log_count_from(s, mark, "armed (backend reload)"), gen0, s->handshake_generation);
        available_again(s, "P-4", mark, "OK -> ");
    }

    /* R-7: the recovery of an unavailable suspend-capable device whose successor's setup fails: no hand-over, so no
     * rollback either; the device stays unavailable */
    inst_set_reset_status(s, QMU_ERROR);
    errno = 0;
    rc = pvg_reset(s, VFU_RESET_DEVICE);
    rr_check(rc == -1 && errno == EIO, "R-7 setup: the suspend-capable library refuses a reset (%d)", rc);
    {
        const unsigned *susp = inst_ptr(s, "stub_succ_suspend_calls");
        const unsigned susp0 = susp ? *susp : 0xdeadu;

        mark = log_len(s);
        uniq_vgpu_test_fail_slot_replays(1);
        rc = pvg_backend_reload(s, lib_refuse_arm, 0);
        uniq_vgpu_test_fail_slot_replays(0);
        rr_check(rc == -EIO && s->qmu_dev && log_count_from(s, mark, "(test-injected failure)") == 1 &&
                     log_count_from(s, mark, "stage=session_create") == 1 &&
                     log_count_from(s, mark, "rolling back") == 0,
                 "R-7 the successor's setup fails at its slot replay with its Session installed: stage=session_create "
                 "(%u), no rollback (%u) (reload %d, Session %p)", log_count_from(s, mark, "stage=session_create"),
                 log_count_from(s, mark, "rolling back"), rc, (void *)s->qmu_dev);
        rr_check(susp && *susp == susp0 && inst_get(s, "stub_succ_will_resumes") == 0,
                 "R-7 no hand-over from the unavailable Session (willSuspend / finishSuspend %u calls, successor "
                 "willResume %u)", susp ? *susp - susp0 : 0xdeadu, inst_get(s, "stub_succ_will_resumes"));
    }
    still_unavailable(s, "R-7", mark);
    reload_device_end(s);
}

/* ---- D-L165-RELOAD-PARTIAL-SESSION: a failed reload of an available device (U-1 .. U-6) ---- */
static char lib_missing[PATH_MAX];

/* the reason the operator's reply gives: the backend report's last_reload_error, cut as qdev-host reload_reply cuts
 * it (from "last_reload_error='" to the report's last quote) */
static const char *operator_reason(PvgState *s)
{
    static char rep[16384], why[1024];
    const char *e, *q;

    why[0] = '\0';
    if (!pvg_backend_report(s, rep, sizeof rep) || !(e = strstr(rep, "last_reload_error='"))) return why;
    e += strlen("last_reload_error='");
    q = strrchr(e, '\'');
    if (q && q > e) snprintf(why, sizeof why, "%.*s", (int)(q - e), e);
    return why;
}

/* the contract right after a reload exit that left the device unavailable (STAGE: the line's stage= token) */
static void unavailable_after_reload(PvgState *s, const char *id, unsigned mark, const char *stage)
{
    char tok[64];
    const char *why;
    unsigned c0;

    snprintf(tok, sizeof tok, "reason=reload_failed stage=%s", stage);
    rr_check(log_count_from(s, mark, "phase=device_unavailable") == 1 && log_count_from(s, mark, tok) == 1,
             "%s one phase=device_unavailable line, '%s' (%u lines, %u with it)", id, tok,
             log_count_from(s, mark, "phase=device_unavailable"), log_count_from(s, mark, tok));
    why = operator_reason(s);
    rr_check(strstr(why, "unavailable") != NULL, "%s the operator's reply names the unavailable device: '%s'", id, why);
    c0 = inst_get(s, "stub_succ_session_calls");
    pvg_quiesce(s);   /* qdev-host reload_run: quiesce_cb, the reload, then plugin_resume -> v2.resume */
    pvg_resume(s);
    rr_check(inst_get(s, "stub_succ_session_calls") == c0,
             "%s the host's plugin quiesce / resume after the failed reload call nothing in the Session (%u calls)", id,
             inst_get(s, "stub_succ_session_calls") - c0);
}

static void reload_failure_cases(void)
{
    PvgState *s = reload_device();
    unsigned mark;
    int rc;

    /* U-1: the stop phase fails on an available device (its producer quiesce), the previous Session not torn down */
    vt_quiesce_status = QMU_ERROR;
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    vt_quiesce_status = QMU_OK;
    rr_check(rc == -EIO && s->qmu_dev == (qmu_session *)(void *)&session_token && !s->qmu_ns,
             "U-1 the stop phase fails: the reload fails (%d, want %d), the previous Session stays installed", rc, -EIO);
    unavailable_after_reload(s, "U-1", mark, "stop_phase");
    still_unavailable(s, "U-1", mark);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    rr_check(rc == 0, "U-1 the recovery reload completes (%d)", rc);
    available_again(s, "U-1", mark, "OK -> ");

    /* U-2: the successor's setup fails at its slot replay, no rollback (the current library has no suspend API) */
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    rc = pvg_backend_reload(s, lib_plain, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(rc == -EIO && s->qmu_dev && inst_get(s, "stub_succ_creates") == 1 &&
                 log_count_from(s, mark, "(test-injected failure)") == 1,
             "U-2 the successor's setup fails at its slot replay with its Session installed (reload %d)", rc);
    unavailable_after_reload(s, "U-2", mark, "session_create");
    still_unavailable(s, "U-2", mark);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    rr_check(rc == 0, "U-2 the recovery reload completes (%d)", rc);
    available_again(s, "U-2", mark, "OK -> ");

    /* U-3: the successor refuses the suspend state; the rollback restores the previous library, which serves */
    rc = pvg_backend_reload(s, lib_susp, 0);   /* the current library has no suspend API: a legacy reload */
    rr_check(rc == 0, "U-3 setup: the suspend-capable library serves (%d)", rc);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_refuse, 0);
    rr_check(rc == -EPROTO && log_count_from(s, mark, "ROLLBACK OK") == 1 && s->qmu_path &&
                 !strcmp(s->qmu_path, lib_susp),
             "U-3 the successor refuses the state: the reload fails (%d, want %d), ROLLBACK OK, path %s", rc, -EPROTO,
             s->qmu_path ? s->qmu_path : "?");
    rr_check(log_count_from(s, mark, "phase=device_unavailable") == 0 &&
                 log_count_from(s, mark, "phase=device_available") == 0,
             "U-3 the rolled-back device was never unavailable: no phase=device_unavailable (%u), nothing republished "
             "(%u)", log_count_from(s, mark, "phase=device_unavailable"),
             log_count_from(s, mark, "phase=device_available"));
    rr_check(strstr(operator_reason(s), "rolled back") != NULL, "U-3 the operator's reply names the rollback: '%s'",
             operator_reason(s));
    serving(s, "U-3");

    /* U-4: the successor refuses the state and the rollback's re-creation fails at its slot replay */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_refuse_arm, 0);
    rr_check(rc == -EPROTO && log_count_from(s, mark, "rollback failed") == 1 &&
                 log_count_from(s, mark, "(test-injected failure)") == 1 && s->qmu_dev &&
                 inst_get(s, "stub_succ_creates") == 1,
             "U-4 the rollback's re-creation fails at its slot replay with its Session installed (reload %d)", rc);
    unavailable_after_reload(s, "U-4", mark, "rollback");
    still_unavailable(s, "U-4", mark);
    {
        /* the recovery rule: the rollback's partial Session (a suspend-capable library) hands nothing over */
        const unsigned *susp = inst_ptr(s, "stub_succ_suspend_calls");
        const unsigned susp0 = susp ? *susp : 0xdeadu;

        mark = log_len(s);
        rc = pvg_backend_reload(s, lib_susp, 0);
        rr_check(rc == 0 && susp && *susp == susp0 && log_count_from(s, mark, "suspend state captured") == 0 &&
                     inst_get(s, "stub_succ_will_resumes") == 0,
                 "U-4 the recovery reload completes (%d) with no hand-over from the partial Session (willSuspend / "
                 "finishSuspend %u calls, successor willResume %u)", rc, susp ? *susp - susp0 : 0xdeadu,
                 inst_get(s, "stub_succ_will_resumes"));
    }
    available_again(s, "U-4", mark, "OK -> ");

    /* U-5: refused before any change: the current Session keeps serving */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_missing, 0);
    rr_check(rc != 0 && log_count_from(s, mark, "refused before any teardown") == 1 &&
                 log_count_from(s, mark, "phase=device_unavailable") == 0,
             "U-5 a missing library: refused before any teardown (%d), no phase=device_unavailable (%u)", rc,
             log_count_from(s, mark, "phase=device_unavailable"));
    serving(s, "U-5 (missing library)");
    inst_set(s, "stub_succ_will_suspend_status", 1);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    inst_set(s, "stub_succ_will_suspend_status", 0);
    rr_check(rc == -EBUSY && log_count_from(s, mark, "phase=device_unavailable") == 0,
             "U-5 willSuspend refused: the reload is refused (%d, want %d), no phase=device_unavailable (%u)", rc,
             -EBUSY, log_count_from(s, mark, "phase=device_unavailable"));
    serving(s, "U-5 (willSuspend refused)");

    /* U-6: refused before any change on an unavailable device: it stays unavailable */
    inst_set_reset_status(s, QMU_ERROR);
    errno = 0;
    rc = pvg_reset(s, VFU_RESET_DEVICE);
    rr_check(rc == -1 && errno == EIO, "U-6 setup: a refused reset (%d)", rc);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_missing, 0);
    rr_check(rc != 0 && log_count_from(s, mark, "phase=device_available") == 0,
             "U-6 a missing library on the unavailable device: refused (%d), nothing published", rc);
    still_unavailable(s, "U-6", mark);
    reload_device_end(s);
}

/* ---- the named gap stage=state_handover (U-7, U-8; coordinator GO 2026-12-20, a test-only seam) ----
 * pvg_backend_reload_body_path's unavailable exit with stage=state_handover: a state hand-over the successor cannot
 * complete while there is no previous library to roll back to.  The seam: the served library's recorded path is
 * cleared before the reload (s->qmu_path = NULL).  Production setup always records one (pvg_setup: the resolved
 * library, else "libmlapi.so"), so this exit is reached only through that state; with a path the same failures roll
 * back (U-3, ROLLBACK OK) or, if the rollback fails, end unavailable with stage=rollback (U-4). */
static char lib_didresume[PATH_MAX];

static void handover_stage_cases(void)
{
    PvgState *s = reload_device();
    unsigned mark, from;
    int rc;

    rc = pvg_backend_reload(s, lib_susp, 0);   /* the test vtable has no suspend API: a legacy reload */
    rr_check(rc == 0 && s->qmu_path && !strcmp(s->qmu_path, lib_susp) && s->render_started && s->present_started,
             "U-7 setup: the suspend-capable library serves (%d) with its display workers", rc);

    /* U-7: the successor refuses the suspend state (willResume) before any display worker started */
    g_free(s->qmu_path);
    s->qmu_path = NULL;                        /* the seam: no previous library path */
    from = wt_started;
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_refuse, 0);
    rr_check(rc == -EPROTO && log_count_from(s, mark, "suspend state captured") == 1 &&
                 log_count_from(s, mark, "refused the suspend state") == 1 &&
                 log_count_from(s, mark, "rolling back") == 0 && log_count_from(s, mark, "ROLLBACK OK") == 0,
             "U-7 a hand-over refused by the successor with no previous library: the reload fails (%d, want %d), the "
             "state was captured (%u) and refused (%u), no rollback (%u, %u)", rc, -EPROTO,
             log_count_from(s, mark, "suspend state captured"), log_count_from(s, mark, "refused the suspend state"),
             log_count_from(s, mark, "rolling back"), log_count_from(s, mark, "ROLLBACK OK"));
    rr_check(s->qmu_dev && !s->render_started && !s->present_started && wt_started == from &&
                 wt_unjoined_since(from) == 0,
             "U-7 the successor's Session installed (%p), no display worker started (render %d, present %d, %u launched)",
             (void *)s->qmu_dev, s->render_started, s->present_started, wt_started - from);
    unavailable_after_reload(s, "U-7", mark, "state_handover");
    still_unavailable(s, "U-7", mark);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_susp, 0);
    rr_check(rc == 0 && log_count_from(s, mark, "recovering the unavailable device") == 1 &&
                 log_count_from(s, mark, "suspend state captured") == 0 && inst_get(s, "stub_succ_will_resumes") == 0,
             "U-7 the recovery reload completes (%d), fresh: no hand-over from the refused successor's Session (%u "
             "captured, successor willResume %u)", rc, log_count_from(s, mark, "suspend state captured"),
             inst_get(s, "stub_succ_will_resumes"));
    available_again(s, "U-7", mark, "OK -> ");

    /* U-8: the successor accepts the state (willResume), its display workers start for finishRestore, then its
     * didResume fails: the device is unavailable with those workers running; the recovery stops and replaces them */
    g_free(s->qmu_path);
    s->qmu_path = NULL;                        /* the seam again */
    from = wt_started;
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_didresume, 0);
    rr_check(rc == -EIO && log_count_from(s, mark, "suspend state captured") == 1 &&
                 log_count_from(s, mark, "didResume failed") == 1 && log_count_from(s, mark, "rolling back") == 0,
             "U-8 didResume fails with no previous library: the reload fails (%d, want %d), the state captured (%u), "
             "didResume failed (%u), no rollback (%u)", rc, -EIO, log_count_from(s, mark, "suspend state captured"),
             log_count_from(s, mark, "didResume failed"), log_count_from(s, mark, "rolling back"));
    rr_check(s->qmu_dev && s->render_started && s->present_started && wt_started - from == PVG_RENDER_THREADS + 1 &&
                 wt_unjoined_since(from) == PVG_RENDER_THREADS + 1,
             "U-8 the successor's Session installed (%p) with its %u display workers running (render %d, present %d; "
             "%u not joined)", (void *)s->qmu_dev, wt_started - from, s->render_started, s->present_started,
             wt_unjoined_since(from));
    unavailable_after_reload(s, "U-8", mark, "state_handover");
    still_unavailable(s, "U-8", mark);
    {
        const unsigned running = wt_started;

        mark = log_len(s);
        rc = pvg_backend_reload(s, lib_susp, 0);
        rr_check(rc == 0 && log_count_from(s, mark, "recovering the unavailable device") == 1 &&
                     log_count_from(s, mark, "suspend state captured") == 0 && inst_get(s, "stub_succ_will_resumes") == 0,
                 "U-8 the recovery reload completes (%d), fresh (%u captured, successor willResume %u)", rc,
                 log_count_from(s, mark, "suspend state captured"), inst_get(s, "stub_succ_will_resumes"));
        rr_check(wt_unjoined_since(from) == PVG_RENDER_THREADS + 1 && wt_unjoined_since(running) == PVG_RENDER_THREADS + 1
                     && wt_started - running == PVG_RENDER_THREADS + 1,
                 "U-8 the recovery joined the failed successor's %d workers and runs its own %u (%u not joined since the "
                 "failure, want %d)", PVG_RENDER_THREADS + 1, wt_started - running, wt_unjoined_since(from),
                 PVG_RENDER_THREADS + 1);
    }
    available_again(s, "U-8", mark, "OK -> ");
    reload_device_end(s);
}

/* ---- D-L165-UNAVAILABLE-HOST-INGRESS: the host / VMM entries of an unavailable device (I-1 .. I-10, I-R) ---- */
static char lib_ingress[PATH_MAX];

static const qdp_display_mode ingress_mode[] = { { 1920, 1080, 60.0 } };
static const qdp_display_attach ingress_slot = { .size = sizeof(qdp_display_attach), .nmodes = 1, .modes = ingress_mode,
                                                 .width_mm = 600, .height_mm = 340, .name = "SLOT ONE" };
static const qdp_display_mode ingress_panel_m[] = { { 2560, 1440, 60.0 }, { 1920, 1080, 60.0 } };
static const qdp_display_attach ingress_panel = { .size = sizeof(qdp_display_attach), .nmodes = 2,
                                                  .modes = ingress_panel_m, .width_mm = 600, .height_mm = 340,
                                                  .name = "PANEL" };
static const qdp_ui_info ingress_ui = { .size = sizeof(qdp_ui_info), .width = 828, .height = 386 };
static const uint8_t ingress_tsd[16];

typedef struct {
    unsigned calls, mark;
} IngressMark;
static IngressMark ingress_begin(PvgState *s)
{
    return (IngressMark){ .calls = inst_get(s, "stub_succ_session_calls"), .mark = log_len(s) };
}
/* an entry while unavailable: REFUSED (its own refusal observed by the caller), no Session call across it, and one
 * refusal line naming the entry and the reason (LINES: the lines expected; 0 for the report, which refuses nothing) */
static void ingress_refused(PvgState *s, const char *id, const char *entry, IngressMark m, bool refused,
                            const char *what, unsigned lines)
{
    char tok[96];
    const unsigned calls = inst_get(s, "stub_succ_session_calls") - m.calls;

    snprintf(tok, sizeof tok, "(entry=%s reason=reset_failed)", entry);
    rr_check(refused && calls == 0, "%s %s while unavailable: %s, no Session call (%u calls)", id, entry, what, calls);
    rr_check(log_count_from(s, m.mark, tok) == lines && log_count_from(s, m.mark, "[ingress][WARN]") == lines,
             "%s %u refusal line(s) '%s' (%u; %u ingress lines)", id, lines, tok, log_count_from(s, m.mark, tok),
             log_count_from(s, m.mark, "[ingress][WARN]"));
}

/* D-L165-SLOT-REATTACH (contract revision, coordinator ruling 2026-12-20): a slot attach / detach while the device is
 * unavailable and recoverable is KEPT, not refused: KEPT (the caller's own check), no Session call across it, not a
 * refusal (ENTRY's refusal count unchanged from REFUSALS0, no "[ingress][WARN]" line), exactly one INFO line holding
 * TOKEN and no "[display][WARN]" / "[display][ERROR]" line */
static void ingress_kept(PvgState *s, const char *id, PvgIngress entry, IngressMark m, uint64_t refusals0, bool kept,
                         const char *what, const char *token)
{
    const unsigned calls = inst_get(s, "stub_succ_session_calls") - m.calls;

    rr_check(kept && calls == 0, "%s %s while unavailable: %s, no Session call (%u calls)", id, pvg_ingress_names[entry],
             what, calls);
    rr_check(s->ingress_refusals[entry] == refusals0 && log_count_from(s, m.mark, "[ingress][WARN]") == 0,
             "%s not a refusal: the %s refusal count unchanged (%llu -> %llu), no refusal line (%u)", id,
             pvg_ingress_names[entry], (unsigned long long)refusals0, (unsigned long long)s->ingress_refusals[entry],
             log_count_from(s, m.mark, "[ingress][WARN]"));
    rr_check(log_count_from(s, m.mark, token) == 1 && log_count_from(s, m.mark, "[display][WARN]") == 0 &&
                 log_count_from(s, m.mark, "[display][ERROR]") == 0,
             "%s one INFO line '%s' (%u), no display WARN / ERROR line (%u / %u)", id, token,
             log_count_from(s, m.mark, token), log_count_from(s, m.mark, "[display][WARN]"),
             log_count_from(s, m.mark, "[display][ERROR]"));
}

static void ingress_cases(void)
{
    PvgState *s = reload_device();
    const unsigned *n;
    IngressMark m;
    uint64_t v = 0, refusals0;
    char rep[16384];
    unsigned mark, c;
    int rc, r;

    s->display_modes_follow = true;   /* ui_info follows (display-modes=follow), the panel's list is taken */
    s->panel_modes = true;
    pthread_mutex_init(&s->scaler_lock, NULL);   /* the listener's gate, as pvg_scaler_open initialises it */
    pthread_cond_init(&s->scaler_cond, NULL);
    s->scaler_gate_init = true;
    rc = pvg_backend_reload(s, lib_ingress, 0);   /* the first Session has no suspend API: a legacy reload */
    inst_set_reset_status(s, QMU_ERROR);
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);
    rr_check(rc == 0 && r == -1 && errno == EIO && s->qmu_dev && inst_get(s, "stub_succ_mode_lists") == 0,
             "I setup: the ingress library serves (%d), then refuses a reset (%d): unavailable, its Session installed",
             rc, r);

    m = ingress_begin(s);
    r = pvg_ui_info(s, &ingress_ui);
    ingress_refused(s, "I-1", "ui_info", m, r == -ENODEV && !s->ui_info_accepted && inst_get(s, "stub_succ_mode_lists") == 0,
                    "-ENODEV, no mode list, nothing accepted", 1);
    /* I-2, I-3: the D-L165-SLOT-REATTACH contract revision (the header): kept, not refused */
    m = ingress_begin(s);
    refusals0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH];
    r = pvg_display_attach(s, 1, &ingress_slot);
    ingress_kept(s, "I-2", PVG_INGRESS_DISPLAY_ATTACH, m, refusals0,
                 r == 0 && s->slots[1].attached && s->slots[1].modes[0].width == 32,
                 "kept (0), slot 1's accepted display unchanged until the recovery's replay",
                 "slot 1: attach kept while the device is unavailable");
    m = ingress_begin(s);
    refusals0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH];
    r = pvg_display_detach(s, 1);
    ingress_kept(s, "I-3", PVG_INGRESS_DISPLAY_DETACH, m, refusals0,
                 r == 0 && s->slots[1].attached && s->slots[1].modes[0].width == 32,
                 "kept (0), slot 1's accepted display unchanged until the recovery's replay",
                 "slot 1: detach kept while the device is unavailable");
    m = ingress_begin(s);
    r = pvg_display_attach(s, 0, &ingress_panel);
    ingress_refused(s, "I-4", "panel_attach", m, r == -ENODEV && !s->panel_have, "-ENODEV, no panel list kept", 1);
    m = ingress_begin(s);
    pvg_scaler_exec(s, 1, 2, ingress_tsd, sizeof ingress_tsd, NULL);
    ingress_refused(s, "I-5", "scaler_transform", m, inst_get(s, "stub_succ_scaler_execs") == 0,
                    "the executor not called (answered not-ready)", 1);
    m = ingress_begin(s);
    r = pvg_scaler_ready(s);
    ingress_refused(s, "I-6", "scaler_hello", m, r == PVG_SCALER_NOT_READY, "not ready", 1);
    m = ingress_begin(s);
    {
        const bool served = pvg_mapper_ring_rd_sample(s, &v);
        ingress_refused(s, "I-7", "intx_unmask_ring_rd", m, !served, "not served (the raise/ack rule decides)", 1);
    }
    m = ingress_begin(s);
    {
        const bool given = pvg_backend_report(s, rep, sizeof rep) != NULL;
        ingress_refused(s, "I-8", "backend_report", m,
                        given && strstr(rep, " gpu_uuid=? ") && strstr(rep, " state_handover=0 ") &&
                            inst_get(s, "stub_succ_identity_queries") == 0,
                        "served without the Session's identity (gpu_uuid=?) and state_handover=0", 0);
    }
    m = ingress_begin(s);
    pvg_atomic_set(&s->iosfc_bootstrap_active, 1);
    pvg_present_on_queue(s);
    pvg_atomic_set(&s->iosfc_bootstrap_active, 0);
    ingress_refused(s, "I-9", "present_tick", m, true, "not passed to the Session", 1);
    m = ingress_begin(s);
    for (int i = 0; i < 3; i++) (void)pvg_ui_info(s, &ingress_ui);   /* refusals 2, 3, 4 of ui_info */
    rr_check(log_count_from(s, m.mark, "(entry=ui_info reason=reset_failed)") == 2 &&
                 inst_get(s, "stub_succ_session_calls") == m.calls,
             "I-10 rate-limited: ui_info refusals 2..4 give 2 lines (refusals 2 and 4; %u), no Session call (%u)",
             log_count_from(s, m.mark, "(entry=ui_info reason=reset_failed)"),
             inst_get(s, "stub_succ_session_calls") - m.calls);

    /* I-R: the recovery reload; each entry reaches the successor again */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "I-R the recovery reload completes (%d), one phase=device_available (%u)", rc,
             log_count_from(s, mark, "phase=device_available"));
    mark = log_len(s);
    c = inst_get(s, "stub_succ_mode_lists");
    r = pvg_ui_info(s, &ingress_ui);
    rr_check(r == 0 && s->ui_info_accepted && inst_get(s, "stub_succ_mode_lists") == c + 1,
             "I-R ui_info: accepted (%d), the successor's mode list set (%u)", r, inst_get(s, "stub_succ_mode_lists") - c);
    /* D-L165-SLOT-REATTACH: I-3's kept detach emptied slot 1 at the recovery's replay (before the revision: I-3 was
     * refused, slot 1 stayed attached and this detach answered 0) */
    rr_check(!s->slots[1].attached, "I-R slot 1 empty after the recovery: I-3's kept detach applied (attached %d)",
             s->slots[1].attached);
    c = inst_get(s, "stub_succ_session_calls");
    r = pvg_display_detach(s, 1);
    rc = pvg_display_attach(s, 1, &ingress_slot);
    rr_check(r == -ENOTCONN && rc == 0 && s->slots[1].attached && s->slots[1].modes[0].width == 1920 &&
                 inst_get(s, "stub_succ_session_calls") > c,
             "I-R display detach / attach of slot 1: %d (-ENOTCONN: nothing connected) / %d, the new display kept, "
             "Session calls %u", r, rc, inst_get(s, "stub_succ_session_calls") - c);
    c = inst_get(s, "stub_succ_mode_lists");
    r = pvg_display_attach(s, 0, &ingress_panel);
    rr_check(r == 0 && s->panel_have && inst_get(s, "stub_succ_mode_lists") == c + 1,
             "I-R the panel's list: taken (%d), the successor's mode list set (%u)", r,
             inst_get(s, "stub_succ_mode_lists") - c);
    c = inst_get(s, "stub_succ_scaler_execs");
    pvg_scaler_exec(s, 1, 2, ingress_tsd, sizeof ingress_tsd, NULL);
    r = pvg_scaler_ready(s);
    rr_check(inst_get(s, "stub_succ_scaler_execs") == c + 1 && r == PVG_SCALER_OK,
             "I-R the scaler: a transform executed (%u), the hello ready (%d)", inst_get(s, "stub_succ_scaler_execs") - c,
             r);
    c = inst_get(s, "stub_succ_mmio_reads");
    rr_check(pvg_mapper_ring_rd_sample(s, &v) && inst_get(s, "stub_succ_mmio_reads") == c + 1,
             "I-R the INTx RING_RD sample: served by the successor (%u reads)", inst_get(s, "stub_succ_mmio_reads") - c);
    c = inst_get(s, "stub_succ_identity_queries");
    rr_check(pvg_backend_report(s, rep, sizeof rep) && !strstr(rep, " gpu_uuid=? ") &&
                 strstr(rep, " state_handover=1 ") && inst_get(s, "stub_succ_identity_queries") == c + 1,
             "I-R the backend report: the successor's identity (%u queries) and state_handover=1",
             inst_get(s, "stub_succ_identity_queries") - c);
    /* D-REPORT-DEVLOST-BLIND (lane L176 U1b): lost_device_close=0|1 is the live library's capability bit 1
     * (qmu_suspend_state_capabilities), a structured token before path=; bit 0 stays handover_flush's alone */
    {
        static const struct { int caps; const char *lost_close, *flush; } lc[] = {
            { 0, " lost_device_close=0 ", " handover_flush=0 " }, { 2, " lost_device_close=1 ", " handover_flush=0 " },
            { 1, " lost_device_close=0 ", " handover_flush=1 " }, { 3, " lost_device_close=1 ", " handover_flush=1 " },
        };
        for (size_t i = 0; i < G_N_ELEMENTS(lc); i++) {
            inst_set(s, "stub_succ_caps", lc[i].caps);
            const bool got = pvg_backend_report(s, rep, sizeof rep) != NULL;
            const char *at = got ? strstr(rep, lc[i].lost_close) : NULL, *path = got ? strstr(rep, " path=") : NULL;
            rr_check(at && path && at < path && strstr(rep, lc[i].flush) && !strstr(at + 1, " lost_device_close="),
                     "I-R the backend report with capabilities %d: exactly one%s before path=, and%s", lc[i].caps,
                     lc[i].lost_close, lc[i].flush);
        }
        inst_set(s, "stub_succ_caps", 0);
    }
    c = inst_get(s, "stub_succ_session_calls");
    pvg_atomic_set(&s->iosfc_bootstrap_active, 1);
    pvg_present_on_queue(s);
    pvg_atomic_set(&s->iosfc_bootstrap_active, 0);
    rr_check(inst_get(s, "stub_succ_session_calls") == c + 1, "I-R the bootstrap present tick reaches the successor "
             "(%u calls)", inst_get(s, "stub_succ_session_calls") - c);
    rr_check(log_count_from(s, mark, "[ingress][WARN]") == 0, "I-R no refusal line after the recovery (%u)",
             log_count_from(s, mark, "[ingress][WARN]"));
    n = inst_ptr(s, "stub_succ_will_resumes");
    rr_check(n && *n == 0, "I-R the recovery handed nothing over (successor willResume %u)", n ? *n : 0xdeadu);
    reload_device_end(s);
}

/* ---- D-L165-SLOT-REATTACH: slot requests kept while the device is unavailable (SR-1 .. SR-9) ---- */
static const qdp_display_mode sr_mode_a[] = { { 1280, 720, 60.0 } }, sr_mode_b[] = { { 1920, 1080, 60.0 } },
                              sr_mode_c[] = { { 1600, 900, 60.0 } }, sr_mode_d[] = { { 1024, 768, 60.0 } };
static const qdp_display_attach sr_a = { .size = sizeof(qdp_display_attach), .nmodes = 1, .modes = sr_mode_a,
                                         .width_mm = 600, .height_mm = 340, .name = "SR A" },
                                sr_b = { .size = sizeof(qdp_display_attach), .nmodes = 1, .modes = sr_mode_b,
                                         .width_mm = 600, .height_mm = 340, .name = "SR B" },
                                sr_c = { .size = sizeof(qdp_display_attach), .nmodes = 1, .modes = sr_mode_c,
                                         .width_mm = 600, .height_mm = 340, .name = "SR C" },
                                sr_d = { .size = sizeof(qdp_display_attach), .nmodes = 1, .modes = sr_mode_d,
                                         .width_mm = 600, .height_mm = 340, .name = "SR D" };
static char sr_target_token;   /* slot 1's display target in SR-2 / SR-7 (an opaque token, released, never used) */

static void sr_noop(void *opaque) { (void)opaque; }
/* the current instance's port state (D-L165-SLOT-REATTACH stand-in exports) */
static unsigned sr_port(PvgState *s, const char *name, uint32_t port)
{
    const unsigned *p = inst_ptr(s, name);

    return p ? p[port] : 0xdeadu;
}
/* the refused guest reset that makes the device unavailable (reset_failed) */
static void sr_unavailable(PvgState *s, const char *id)
{
    int r;

    inst_set_reset_status(s, QMU_ERROR);
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);
    rr_check(r == -1 && errno == EIO && __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE),
             "%s the device unavailable: a refused guest reset (%d, errno %d)", id, r, errno);
}

static void slot_request_cases(void)
{
    PvgState *s = reload_device();
    qmu_display_target *const tok = (qmu_display_target *)(void *)&sr_target_token;
    const unsigned *rel_n;
    void *const *rel_ring;
    IngressMark m;
    uint64_t a0, d0;
    unsigned mark, rel0, a_w, a_sw, a_sa, toks, w0;
    int rc, r, r2;
    bool a_att;

    s->display_ports = 4;            /* slots 1..3: 1 and 3 hold an accepted display, 2 none */
    s->slots[3] = s->slots[1];
    rc = pvg_backend_reload(s, lib_ingress, 0);   /* the first Session has no suspend API: a legacy reload */
    rr_check(rc == 0 && sr_port(s, "stub_succ_slot_attached", 1) == 1 && sr_port(s, "stub_succ_slot_width", 1) == 32 &&
                 sr_port(s, "stub_succ_slot_attached", 2) == 0 && sr_port(s, "stub_succ_slot_attached", 3) == 1,
             "SR setup: the Session replays slots 1 and 3 (%u, width %u; %u; %u)",
             sr_port(s, "stub_succ_slot_attached", 1), sr_port(s, "stub_succ_slot_width", 1),
             sr_port(s, "stub_succ_slot_attached", 2), sr_port(s, "stub_succ_slot_attached", 3));
    sr_unavailable(s, "SR setup");

    /* SR-1 */
    m = ingress_begin(s);
    a0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH];
    r = pvg_display_attach(s, 2, &sr_a);
    ingress_kept(s, "SR-1", PVG_INGRESS_DISPLAY_ATTACH, m, a0, r == 0 && !s->slots[2].attached,
                 "kept (0), slot 2's accepted state (none) unchanged", "slot 2: attach kept while the device is unavailable");

    /* SR-2 */
    s->slot_frames = true;           /* as a backend with per-port frames: a release would be queued, then run */
    s->slot_out[1].target = tok;
    pvg_slot_set_shown(&s->slot_out[1].scan, true, NULL);
    rel_n = inst_ptr(s, "stub_succ_target_releases");
    rel0 = rel_n ? *rel_n : 0xdeadu;
    m = ingress_begin(s);
    r = pvg_display_attach(s, 1, &sr_a);
    rc = pvg_display_attach(s, 1, &sr_b);
    pvg_loop_run_sync(s, sr_noop, NULL);   /* after any job the two requests queued on the device loop */
    s->slot_frames = false;          /* restored: this stand-in has no per-port frames (the reload's preload checks) */
    rr_check(r == 0 && rc == 0 && s->slots[1].attached && s->slots[1].modes[0].width == 32 &&
                 inst_get(s, "stub_succ_session_calls") == m.calls,
             "SR-2 slot 1 replaced twice while unavailable: kept (%d, %d), its accepted display unchanged (%u), no Session "
             "call (%u)", r, rc, s->slots[1].modes[0].width, inst_get(s, "stub_succ_session_calls") - m.calls);
    rr_check(s->slot_out[1].target == tok && rel_n && *rel_n == rel0 && s->slot_out[1].scan.shown &&
                 log_count_from(s, m.mark, "slot 1: nothing shown") == 0,
             "SR-2 nothing of slot 1's output released at the requests: its target kept (%s), %u release(s), shown %d",
             s->slot_out[1].target == tok ? "yes" : "no", rel_n ? *rel_n - rel0 : 0xdeadu, s->slot_out[1].scan.shown);
    rr_check(log_count_from(s, m.mark, "slot 1: attach kept while the device is unavailable") == 2 &&
                 log_count_from(s, m.mark, "replaces") == 2 && log_count_from(s, m.mark, "[ingress][WARN]") == 0,
             "SR-2 one INFO line per request (%u), each naming the replacement (%u), no refusal line",
             log_count_from(s, m.mark, "slot 1: attach kept while the device is unavailable"),
             log_count_from(s, m.mark, "replaces"));

    /* SR-3 */
    m = ingress_begin(s);
    d0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH];
    r = pvg_display_detach(s, 3);
    ingress_kept(s, "SR-3", PVG_INGRESS_DISPLAY_DETACH, m, d0, r == 0 && s->slots[3].attached,
                 "kept (0), slot 3's accepted display unchanged", "slot 3: detach kept while the device is unavailable");

    /* SR-4 */
    m = ingress_begin(s);
    d0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH];
    r = pvg_display_detach(s, 2);
    rc = pvg_display_detach(s, 2);
    rr_check(r == 0 && rc == -ENOTCONN && inst_get(s, "stub_succ_session_calls") == m.calls &&
                 s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH] == d0 &&
                 log_count_from(s, m.mark, "slot 2: detach kept while the device is unavailable") == 1 &&
                 log_count_from(s, m.mark, "[ingress][WARN]") == 0,
             "SR-4 SR-1's kept attach undone (%d), a further detach -ENOTCONN (%d): one INFO line (%u), no Session call, "
             "not a refusal", r, rc, log_count_from(s, m.mark, "slot 2: detach kept while the device is unavailable"));
    r = pvg_display_attach(s, 2, &sr_c);
    rr_check(r == 0, "SR-4 slot 2 attached again while unavailable (sr_c): kept (%d)", r);

    /* SR-5 */
    m = ingress_begin(s);
    a0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH];
    d0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH];
    s->retired = true;
    r = pvg_display_attach(s, 2, &sr_d);
    rc = pvg_display_detach(s, 2);
    s->retired = false;
    s->exiting = true;
    r2 = pvg_display_attach(s, 2, &sr_d);
    s->exiting = false;
    rr_check(r == -ENODEV && rc == -ENODEV && r2 == -ENODEV && inst_get(s, "stub_succ_session_calls") == m.calls &&
                 log_count_from(s, m.mark, "kept while the device is unavailable") == 0,
             "SR-5 a terminal stop (retired, exiting): refused -ENODEV (%d, %d, %d), nothing kept, no Session call", r, rc,
             r2);
    rr_check(s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH] == a0 + 2 &&
                 s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH] == d0 + 1,
             "SR-5 the terminal refusals are refusals: counted (attach +%llu, detach +%llu)",
             (unsigned long long)(s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH] - a0),
             (unsigned long long)(s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH] - d0));

    /* SR-6, SR-7 */
    rel_n = inst_ptr(s, "stub_succ_target_releases");     /* the unavailable instance's: never dlclosed (inst_ptr) */
    rel_ring = s->qmu_ns ? dlsym(s->qmu_ns, "stub_succ_targets_released") : NULL;
    rel0 = rel_n ? *rel_n : 0xdeadu;
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "SR-6 the recovery reload completes (%d), one phase=device_available (%u)", rc,
             log_count_from(s, mark, "phase=device_available"));
    rr_check(sr_port(s, "stub_succ_slot_attached", 1) == 1 && sr_port(s, "stub_succ_slot_width", 1) == 1920 &&
                 s->slots[1].attached && s->slots[1].modes[0].width == 1920,
             "SR-6 slot 1: the last kept display (1920) attached by the successor (%u, width %u), now the accepted one "
             "(%u)", sr_port(s, "stub_succ_slot_attached", 1), sr_port(s, "stub_succ_slot_width", 1),
             s->slots[1].modes[0].width);
    rr_check(sr_port(s, "stub_succ_slot_attached", 2) == 1 && sr_port(s, "stub_succ_slot_width", 2) == 1600 &&
                 s->slots[2].attached && s->slots[2].modes[0].width == 1600,
             "SR-6 slot 2: the kept display (1600), not SR-5's refused one (1024): attached %u, width %u, accepted %u",
             sr_port(s, "stub_succ_slot_attached", 2), sr_port(s, "stub_succ_slot_width", 2), s->slots[2].modes[0].width);
    rr_check(sr_port(s, "stub_succ_slot_attached", 3) == 0 && !s->slots[3].attached,
             "SR-6 slot 3: the kept detach applied: empty on the successor (%u) and accepted (%d)",
             sr_port(s, "stub_succ_slot_attached", 3), s->slots[3].attached);
    rr_check(log_count_from(s, mark, "kept while the device was unavailable is attached") == 2 &&
                 log_count_from(s, mark, "the detach kept while the device was unavailable is applied") == 1 &&
                 log_count_from(s, mark, "[display][ERROR]") == 0,
             "SR-6 one INFO line per applied request (attached %u, detach %u), no display ERROR (%u)",
             log_count_from(s, mark, "kept while the device was unavailable is attached"),
             log_count_from(s, mark, "the detach kept while the device was unavailable is applied"),
             log_count_from(s, mark, "[display][ERROR]"));
    toks = 0;
    for (unsigned i = rel0; rel_n && rel_ring && i < *rel_n && *rel_n - rel0 <= 16; i++) toks += rel_ring[i % 16] == tok;
    rr_check(rel_n && rel_ring && toks == 1 && s->slot_out[1].target == NULL,
             "SR-7 the replaced display's target released once, at the recovery's teardown (%u of %u release(s)), none "
             "left (%s)", toks, rel_n ? *rel_n - rel0 : 0xdeadu, s->slot_out[1].target ? "still set" : "NULL");

    /* SR-8 */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && sr_port(s, "stub_succ_slot_width", 1) == 1920 && sr_port(s, "stub_succ_slot_width", 2) == 1600 &&
                 sr_port(s, "stub_succ_slot_attached", 3) == 0 &&
                 log_count_from(s, mark, "kept while the device was unavailable") == 0,
             "SR-8 the next reload (%d) replays the accepted slots (%u, %u, %u), no kept request (%u lines)", rc,
             sr_port(s, "stub_succ_slot_width", 1), sr_port(s, "stub_succ_slot_width", 2),
             sr_port(s, "stub_succ_slot_attached", 3), log_count_from(s, mark, "kept while the device was unavailable"));

    /* SR-9 (a) a refused normal attach: the control (the state it leaves is SR-9b's oracle) */
    w0 = s->slots[1].modes[0].width;
    inst_set(s, "stub_succ_slot_attach_fails", 1);
    r = pvg_display_attach(s, 1, &sr_a);
    a_att = s->slots[1].attached;
    a_w = s->slots[1].modes[0].width;
    a_sa = sr_port(s, "stub_succ_slot_attached", 1);
    a_sw = sr_port(s, "stub_succ_slot_width", 1);
    rr_check(r == -EIO && a_att && a_w == w0 && a_sa == 1 && a_sw == w0,
             "SR-9a a normal attach the Session refuses: -EIO (%d), slot 1 keeps its accepted display (%u, was %u), "
             "attached again (%u, width %u)", r, a_w, w0, a_sa, a_sw);
    /* (b) the same request kept while unavailable, refused at the recovery's replay */
    sr_unavailable(s, "SR-9b");
    r = pvg_display_attach(s, 1, &sr_a);
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(r == 0 && rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "SR-9b kept (%d); the recovery completes (%d, available %u): a refused kept request does not fail it", r, rc,
             log_count_from(s, mark, "phase=device_available"));
    rr_check(s->slots[1].attached == a_att && s->slots[1].modes[0].width == a_w &&
                 sr_port(s, "stub_succ_slot_attached", 1) == a_sa && sr_port(s, "stub_succ_slot_width", 1) == a_sw,
             "SR-9b the state of SR-9a: slot 1's accepted display %u (want %u), on the successor attached %u width %u "
             "(want %u, %u)", s->slots[1].modes[0].width, a_w, sr_port(s, "stub_succ_slot_attached", 1),
             sr_port(s, "stub_succ_slot_width", 1), a_sa, a_sw);
    rr_check(log_count_from(s, mark, "the display kept while the device was unavailable could not be attached") == 1 &&
                 log_count_from(s, mark, "kept while the device was unavailable is attached") == 0,
             "SR-9b one ERROR line naming the dropped request (%u), none applied (%u)",
             log_count_from(s, mark, "the display kept while the device was unavailable could not be attached"),
             log_count_from(s, mark, "kept while the device was unavailable is attached"));
    reload_device_end(s);
}

/* SR-10 (D-L165-SLOT-REATTACH): the quit stop (teardown, a lost client connection) of an unavailable device whose
 * Session is gone (qmu_dev NULL, as after a reload that failed past its teardown) is terminal too: a slot request is
 * refused -ENODEV and counted, nothing kept.  The fixture takes the Session pointer away for the quit stop's call
 * alone (its precondition; the quit stop of no Session stops nothing). */
static void slot_request_quit_case(void)
{
    PvgState *s = reload_device();
    __typeof__(s->qmu_dev) dev;
    IngressMark m;
    uint64_t a0, d0;
    int r, rc;

    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0, "SR-10 setup: the reload (%d)", rc);
    sr_unavailable(s, "SR-10");
    dev = s->qmu_dev;
    s->qmu_dev = NULL;
    pvg_quit_stop(s);
    s->qmu_dev = dev;
    m = ingress_begin(s);
    a0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH];
    d0 = s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH];
    r = pvg_display_attach(s, 1, &sr_a);
    rc = pvg_display_detach(s, 1);
    rr_check(r == -ENODEV && rc == -ENODEV && inst_get(s, "stub_succ_session_calls") == m.calls &&
                 s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH] == a0 + 1 &&
                 s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH] == d0 + 1 &&
                 log_count_from(s, m.mark, "kept while the device is unavailable") == 0,
             "SR-10 after the quit stop of an unavailable device with no Session: attach / detach refused -ENODEV (%d, "
             "%d), counted (+%llu, +%llu), nothing kept (%u)", r, rc,
             (unsigned long long)(s->ingress_refusals[PVG_INGRESS_DISPLAY_ATTACH] - a0),
             (unsigned long long)(s->ingress_refusals[PVG_INGRESS_DISPLAY_DETACH] - d0),
             log_count_from(s, m.mark, "kept while the device is unavailable"));
    reload_device_end(s);
}

/* SR-11 / SR-12 helper: the kept requests and the accepted slots, unchanged by a failed recovery attempt (slot 1 the
 * kept 1280 replacement over its accepted 32-wide display, slot 2 the kept 1600 attach over no display, slot 3 the
 * kept detach over its accepted display) */
static bool sr_retry_kept_intact(PvgState *s)
{
    return s->slot_kept_valid[1] && s->slot_kept[1].attached && s->slot_kept[1].modes[0].width == 1280 &&
           s->slots[1].attached && s->slots[1].modes[0].width == 32 &&
           s->slot_kept_valid[2] && s->slot_kept[2].attached && s->slot_kept[2].modes[0].width == 1600 &&
           !s->slots[2].attached &&
           s->slot_kept_valid[3] && !s->slot_kept[3].attached && s->slots[3].attached;
}

/* the terminal lines of a kept request (applied, attached, dropped) from MARK */
static unsigned sr_terminal_lines(PvgState *s, unsigned mark)
{
    return log_count_from(s, mark, "kept while the device was unavailable is attached") +
           log_count_from(s, mark, "the detach kept while the device was unavailable is applied") +
           log_count_from(s, mark, "the display kept while the device was unavailable could not be attached");
}

/* D-L165-SLOT-REATTACH r2 (audit REWORK 20261220T030727Z): a recovery attempt that fails after its slot replay (here
 * at the worker restart, stage=worker_restart) settles nothing.  The kept requests stay kept and the accepted slots
 * stay as they were, whatever that attempt's Session did with them (accepted or refused), and no terminal line is
 * logged; the reload that recovers the device (the ruled retry point) applies them.
 *   SR-11 attempt 1: slot 1's kept attach refused by the replay (the production hook), slot 2's attach and slot 3's
 *         detach accepted by it, then the worker restart fails: nothing settled; attempt 2: all accepted, the worker
 *         restart fails again: nothing settled; attempt 3 recovers: every kept request applied as a normal one, one
 *         terminal line each, no display ERROR;
 *   SR-12 a kept attach refused by a failed attempt, then by the recovering one: exactly one ERROR line, at the
 *         recovery (SR-9b's single terminal ERROR), the slot keeps its accepted display (SR-9a's fallback). */
static void slot_request_retry_cases(void)
{
    PvgState *s = reload_device();
    unsigned mark;
    int rc, r1, r2, r3;

    s->display_ports = 4;            /* slots 1..3: 1 and 3 hold an accepted display, 2 none */
    s->slots[3] = s->slots[1];
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && sr_port(s, "stub_succ_slot_width", 1) == 32 && sr_port(s, "stub_succ_slot_attached", 2) == 0 &&
                 sr_port(s, "stub_succ_slot_attached", 3) == 1,
             "SR-11 setup: the Session replays slots 1 (width %u) and 3 (%u), not 2 (%u)",
             sr_port(s, "stub_succ_slot_width", 1), sr_port(s, "stub_succ_slot_attached", 3),
             sr_port(s, "stub_succ_slot_attached", 2));
    sr_unavailable(s, "SR-11 setup");
    r1 = pvg_display_attach(s, 1, &sr_a);
    r2 = pvg_display_attach(s, 2, &sr_c);
    r3 = pvg_display_detach(s, 3);
    rr_check(r1 == 0 && r2 == 0 && r3 == 0 && sr_retry_kept_intact(s),
             "SR-11 setup: slot 1 replacement, slot 2 attach, slot 3 detach kept (%d, %d, %d)", r1, r2, r3);

    /* attempt 1: slot 1's kept attach refused, slots 2 and 3 accepted, then the worker restart fails */
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    wt_fail_at = 1;
    rc = pvg_backend_reload(s, lib_ingress, 0);
    wt_fail_at = 0;
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(rc == -EAGAIN && log_count_from(s, mark, "stage=worker_restart") == 1 &&
                 log_count_from(s, mark, "phase=device_available") == 0 &&
                 __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE),
             "SR-11 attempt 1 fails at the worker restart (%d), the device stays unavailable (%u available)", rc,
             log_count_from(s, mark, "phase=device_available"));
    rr_check(sr_port(s, "stub_succ_slot_width", 1) == 32 && sr_port(s, "stub_succ_slot_width", 2) == 1600 &&
                 sr_port(s, "stub_succ_slot_attached", 3) == 0,
             "SR-11 attempt 1's Session: slot 1 refused (its accepted 32 attached again: %u), slot 2 accepted (%u), slot 3 "
             "detached (%u)", sr_port(s, "stub_succ_slot_width", 1), sr_port(s, "stub_succ_slot_width", 2),
             sr_port(s, "stub_succ_slot_attached", 3));
    rr_check(sr_retry_kept_intact(s),
             "SR-11 attempt 1 settles nothing: the kept requests (%d %d %d) and the accepted slots (1: %d width %u, 2: %d, "
             "3: %d) as before it", s->slot_kept_valid[1], s->slot_kept_valid[2], s->slot_kept_valid[3],
             s->slots[1].attached, s->slots[1].modes[0].width, s->slots[2].attached, s->slots[3].attached);
    rr_check(sr_terminal_lines(s, mark) == 0 && log_count_from(s, mark, "[display][ERROR]") == 0 &&
                 log_count_from(s, mark, "stays kept: this reload did not recover the device") == 3,
             "SR-11 attempt 1: no terminal line (%u), no display ERROR (%u), one INFO line per kept request (%u)",
             sr_terminal_lines(s, mark), log_count_from(s, mark, "[display][ERROR]"),
             log_count_from(s, mark, "stays kept: this reload did not recover the device"));

    /* attempt 2: every kept request accepted by the replay, then the worker restart fails again */
    mark = log_len(s);
    wt_fail_at = 1;
    rc = pvg_backend_reload(s, lib_ingress, 0);
    wt_fail_at = 0;
    rr_check(rc == -EAGAIN && log_count_from(s, mark, "phase=device_available") == 0 &&
                 sr_port(s, "stub_succ_slot_width", 1) == 1280 && sr_port(s, "stub_succ_slot_width", 2) == 1600 &&
                 sr_port(s, "stub_succ_slot_attached", 3) == 0,
             "SR-11 attempt 2 fails (%d) after its Session accepted every kept request (widths %u, %u; slot 3 %u)", rc,
             sr_port(s, "stub_succ_slot_width", 1), sr_port(s, "stub_succ_slot_width", 2),
             sr_port(s, "stub_succ_slot_attached", 3));
    rr_check(sr_retry_kept_intact(s) && sr_terminal_lines(s, mark) == 0,
             "SR-11 attempt 2 settles nothing: the kept requests (%d %d %d) and the accepted slots as before, no terminal "
             "line (%u)", s->slot_kept_valid[1], s->slot_kept_valid[2], s->slot_kept_valid[3],
             sr_terminal_lines(s, mark));

    /* attempt 3 recovers the device */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "SR-11 attempt 3 recovers the device (%d, available %u)", rc, log_count_from(s, mark, "phase=device_available"));
    rr_check(sr_port(s, "stub_succ_slot_width", 1) == 1280 && s->slots[1].attached && s->slots[1].modes[0].width == 1280 &&
                 sr_port(s, "stub_succ_slot_width", 2) == 1600 && s->slots[2].attached &&
                 s->slots[2].modes[0].width == 1600 && sr_port(s, "stub_succ_slot_attached", 3) == 0 &&
                 !s->slots[3].attached && !s->slot_kept_valid[1] && !s->slot_kept_valid[2] && !s->slot_kept_valid[3],
             "SR-11 attempt 3 applies every kept request: slot 1 %u (accepted %u), slot 2 %u (accepted %u), slot 3 empty "
             "(%u, accepted %d), none still kept (%d %d %d)", sr_port(s, "stub_succ_slot_width", 1),
             s->slots[1].modes[0].width, sr_port(s, "stub_succ_slot_width", 2), s->slots[2].modes[0].width,
             sr_port(s, "stub_succ_slot_attached", 3), s->slots[3].attached, s->slot_kept_valid[1], s->slot_kept_valid[2],
             s->slot_kept_valid[3]);
    rr_check(log_count_from(s, mark, "kept while the device was unavailable is attached") == 2 &&
                 log_count_from(s, mark, "the detach kept while the device was unavailable is applied") == 1 &&
                 log_count_from(s, mark, "[display][ERROR]") == 0,
             "SR-11 attempt 3: one terminal line per kept request (attached %u, detach %u), no display ERROR (%u)",
             log_count_from(s, mark, "kept while the device was unavailable is attached"),
             log_count_from(s, mark, "the detach kept while the device was unavailable is applied"),
             log_count_from(s, mark, "[display][ERROR]"));

    /* SR-12: a kept attach refused by a failed attempt and by the recovering one */
    sr_unavailable(s, "SR-12");
    r1 = pvg_display_attach(s, 1, &sr_d);
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    wt_fail_at = 1;
    rc = pvg_backend_reload(s, lib_ingress, 0);
    wt_fail_at = 0;
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(r1 == 0 && rc == -EAGAIN && sr_terminal_lines(s, mark) == 0 && s->slot_kept_valid[1] &&
                 s->slot_kept[1].modes[0].width == 1024 && s->slots[1].modes[0].width == 1280,
             "SR-12 kept (%d); the failed attempt (%d) refused it and settled nothing: no terminal line (%u), still kept "
             "(%d, width %u), slot 1's accepted display %u", r1, rc, sr_terminal_lines(s, mark), s->slot_kept_valid[1],
             s->slot_kept[1].modes[0].width, s->slots[1].modes[0].width);
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1 && !s->slot_kept_valid[1] &&
                 s->slots[1].attached && s->slots[1].modes[0].width == 1280 &&
                 sr_port(s, "stub_succ_slot_attached", 1) == 1 && sr_port(s, "stub_succ_slot_width", 1) == 1280,
             "SR-12 the recovery (%d) refuses it too: dropped (still kept %d), slot 1 keeps its accepted display (%u), "
             "attached again on the successor (%u, width %u)", rc, s->slot_kept_valid[1], s->slots[1].modes[0].width,
             sr_port(s, "stub_succ_slot_attached", 1), sr_port(s, "stub_succ_slot_width", 1));
    rr_check(log_count_from(s, mark, "the display kept while the device was unavailable could not be attached") == 1 &&
                 log_count_from(s, mark, "[display][ERROR]") == 1,
             "SR-12 exactly one ERROR line, at the recovery (dropped %u, display ERROR %u)",
             log_count_from(s, mark, "the display kept while the device was unavailable could not be attached"),
             log_count_from(s, mark, "[display][ERROR]"));
    reload_device_end(s);
}

/* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: slot K's kept-attach outcome as the backend report names it, read as every
 * reader reads a token (by its name, "slot<K>_kept=", in the structured part before path=): "pending", "attached",
 * "refused"; "" when there is no such token; "(dup)" for two of them, "(late)" for one after path= or a quote */
static const char *sr_kept_token(PvgState *s, uint32_t k, char *out, size_t len)
{
    char rep[4096], key[32];
    int n = 0;
    bool structured = true;

    g_snprintf(key, sizeof key, "slot%u_kept=", k);
    out[0] = 0;
    if (!pvg_backend_report(s, rep, sizeof rep)) {
        g_strlcpy(out, "(no report)", len);
        return out;
    }
    for (char *save = NULL, *t = strtok_r(rep, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
        if (!strncmp(t, "path=", 5) || strchr(t, '\'')) {
            structured = false;
        }
        if (!strncmp(t, key, strlen(key))) {
            g_strlcpy(out, !structured ? "(late)" : n++ ? "(dup)" : t + strlen(key), len);
        }
    }
    return out;
}

/* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE (lane L165, FIX_CANDIDATE AUDIT-DRAFT-SLOT-REPLAY-REFUSED-HOST-STATE.md): a
 * kept attach's terminal is the one the same request has when served at once, and the host can read it.
 *   SR-13 the backend report names each slot's kept-attach outcome (a structured token, before path=):
 *         slot<k>_kept=pending after a kept attach; at the recovering reload's served terminal "refused" (the replay
 *         refused it) or "attached" (applied); no token for a kept detach, for a slot never kept, or once the next
 *         request the plugin accepts on that slot replaced the outcome;
 *   SR-14 a kept detach followed by a kept attach, the attach refused at the recovering replay, leaves what the same
 *         two requests leave when served at once: (a) control, the device available: a detach of the accepted
 *         display, then an attach the Session refuses: the slot empty (accepted and on the Session); (b) the same two
 *         requests kept, the attach refused by the replay: the state of (a), one ERROR line saying the slot keeps no
 *         display, slot<k>_kept=refused.  (Before: the replay fell back to the accepted display, which the kept
 *         detach had removed.) */
static void slot_outcome_cases(void)
{
    PvgState *s = reload_device();
    char t1[32], t2[32], t3[32];
    unsigned mark;
    int rc, r1, r2, r3;
    bool a_att;
    unsigned a_sa;

    s->display_ports = 4;            /* slots 1..3: 1 and 3 hold an accepted display, 2 none */
    s->slots[3] = s->slots[1];
    rc = pvg_backend_reload(s, lib_ingress, 0);
    rr_check(rc == 0 && sr_port(s, "stub_succ_slot_attached", 1) == 1 && sr_port(s, "stub_succ_slot_attached", 3) == 1,
             "SR-13 setup: the Session replays slots 1 and 3 (%d)", rc);
    rr_check(!*sr_kept_token(s, 1, t1, sizeof t1) && !*sr_kept_token(s, 2, t2, sizeof t2) &&
                 !*sr_kept_token(s, 3, t3, sizeof t3),
             "SR-13 nothing kept: no slot<k>_kept token ('%s' '%s' '%s')", t1, t2, t3);

    /* SR-13: kept requests, then a recovery that refuses slot 1's and applies slot 2's */
    sr_unavailable(s, "SR-13");
    r1 = pvg_display_attach(s, 1, &sr_b);   /* replaces slot 1's accepted display, no detach before it */
    r2 = pvg_display_attach(s, 2, &sr_a);   /* an empty slot */
    r3 = pvg_display_detach(s, 3);          /* a kept detach */
    rr_check(r1 == 0 && r2 == 0 && r3 == 0 && !strcmp(sr_kept_token(s, 1, t1, sizeof t1), "pending") &&
                 !strcmp(sr_kept_token(s, 2, t2, sizeof t2), "pending") && !*sr_kept_token(s, 3, t3, sizeof t3),
             "SR-13 kept (%d %d %d): slot1_kept '%s', slot2_kept '%s' (want pending, pending), slot3_kept '%s' (want none: "
             "a detach)", r1, r2, r3, t1, t2, t3);
    uniq_vgpu_test_fail_slot_replays(1);    /* the first replayed attach, slot 1's kept one, refused */
    rc = pvg_backend_reload(s, lib_ingress, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(rc == 0 && !__atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE) &&
                 !strcmp(sr_kept_token(s, 1, t1, sizeof t1), "refused") &&
                 !strcmp(sr_kept_token(s, 2, t2, sizeof t2), "attached") && !*sr_kept_token(s, 3, t3, sizeof t3),
             "SR-13 the recovery (%d): slot1_kept '%s' (want refused), slot2_kept '%s' (want attached), slot3_kept '%s' "
             "(want none)", rc, t1, t2, t3);
    rr_check(!strcmp(sr_kept_token(s, 1, t1, sizeof t1), "refused") &&
                 !strcmp(sr_kept_token(s, 2, t2, sizeof t2), "attached"),
             "SR-13 the outcome is state, not an event: a second report names it again ('%s', '%s')", t1, t2);
    r2 = pvg_display_detach(s, 2);          /* the device available: a normal detach of the applied display */
    r1 = pvg_display_attach(s, 1, &sr_c);   /* and a normal attach on slot 1 */
    rr_check(r2 == 0 && r1 == 0 && !*sr_kept_token(s, 1, t1, sizeof t1) && !*sr_kept_token(s, 2, t2, sizeof t2),
             "SR-13 the next accepted request on the slot replaces the outcome (%d, %d): slot1_kept '%s', slot2_kept "
             "'%s' (want none)", r2, r1, t1, t2);

    /* SR-14 (a): served at once: detach slot 1's display, then an attach the Session refuses */
    r1 = pvg_display_detach(s, 1);
    inst_set(s, "stub_succ_slot_attach_fails", 1);
    r2 = pvg_display_attach(s, 1, &sr_a);
    a_att = s->slots[1].attached;
    a_sa = sr_port(s, "stub_succ_slot_attached", 1);
    rr_check(r1 == 0 && r2 == -EIO && !a_att && a_sa == 0,
             "SR-14a detach (%d), then an attach the Session refuses (%d): slot 1 empty, accepted %d, on the Session %u",
             r1, r2, a_att, a_sa);
    r1 = pvg_display_attach(s, 1, &sr_c);   /* slot 1 holds an accepted display again */
    rr_check(r1 == 0 && s->slots[1].attached && sr_port(s, "stub_succ_slot_attached", 1) == 1,
             "SR-14 setup: slot 1 attached again (%d)", r1);

    /* SR-14 (b): the same two requests kept, the attach refused at the recovering replay */
    sr_unavailable(s, "SR-14b");
    r1 = pvg_display_detach(s, 1);
    r2 = pvg_display_attach(s, 1, &sr_a);
    mark = log_len(s);
    uniq_vgpu_test_fail_slot_replays(1);
    rc = pvg_backend_reload(s, lib_ingress, 0);
    uniq_vgpu_test_fail_slot_replays(0);
    rr_check(r1 == 0 && r2 == 0 && rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "SR-14b kept (%d, %d); the recovery completes (%d)", r1, r2, rc);
    rr_check(s->slots[1].attached == a_att && sr_port(s, "stub_succ_slot_attached", 1) == a_sa,
             "SR-14b the state of SR-14a: slot 1 accepted %d (want %d), on the successor %u (want %u): the kept detach "
             "is not lost to the refused attach", s->slots[1].attached, a_att, sr_port(s, "stub_succ_slot_attached", 1),
             a_sa);
    rr_check(log_count_from(s, mark, "the display kept while the device was unavailable could not be attached") == 1 &&
                 log_count_from(s, mark, "the slot keeps no display") == 1 &&
                 !strcmp(sr_kept_token(s, 1, t1, sizeof t1), "refused"),
             "SR-14b one ERROR line naming the dropped request (%u), saying the slot keeps no display (%u); slot1_kept "
             "'%s' (want refused)",
             log_count_from(s, mark, "the display kept while the device was unavailable could not be attached"),
             log_count_from(s, mark, "the slot keeps no display"), t1);
    reload_device_end(s);
}

/* ---- D-L165-AUTONOMOUS-WORK: the autonomous paths of an unavailable device (T-1, A-1 .. A-4, T-R, A-R, T-2) ---- */
static char lib_noreset[PATH_MAX];

/* the host works the current instance holds: roots acquired and children retained, not yet released */
static long work_outstanding(PvgState *s)
{
    return (long)inst_get(s, "stub_succ_work_acquires") + (long)inst_get(s, "stub_succ_work_retains") -
           (long)inst_get(s, "stub_succ_work_releases");
}

typedef struct {
    unsigned calls, acquires, retains, invokes, releases, ticks, mark;
    unsigned acks, gets, prepares, encodes, frames;   /* STUB_SUCC_VULKAN only */
} WorkMark;
static WorkMark work_begin(PvgState *s)
{
    return (WorkMark){ .calls = inst_get(s, "stub_succ_session_calls"),
                       .acquires = inst_get(s, "stub_succ_work_acquires"),
                       .retains = inst_get(s, "stub_succ_work_retains"),
                       .invokes = inst_get(s, "stub_succ_work_invokes"),
                       .releases = inst_get(s, "stub_succ_work_releases"),
                       .ticks = inst_get(s, "stub_succ_present_ticks"), .mark = log_len(s),
                       .acks = inst_get(s, "stub_succ_signal_acks"), .gets = inst_get(s, "stub_succ_vk_gets"),
                       .prepares = inst_get(s, "stub_succ_prepares"), .encodes = inst_get(s, "stub_succ_encodes"),
                       .frames = inst_get(s, "stub_succ_frame_releases") };
}
/* the change of the current instance's counter NAME since the mark (FIELD: its WorkMark field) */
#define WD(s, m, field, name) (inst_get((s), (name)) - (m).field)

/* wait (at most 2 s) for the current instance's Nth present tick */
static bool ticks_reach(PvgState *s, unsigned n)
{
    for (int i = 0; i < 200 && inst_get(s, "stub_succ_present_ticks") < n; i++) usleep(10000);
    return inst_get(s, "stub_succ_present_ticks") >= n;
}
/* with present_lock held: wait (at most 2 s) until a tick in flight (run and released outside the lock) is done, so the
 * instance holds EXPECT host works and the present queue holds none */
static bool present_quiet_locked(PvgState *s, long expect)
{
    for (int i = 0; i < 2000 && work_outstanding(s) != expect; i++) usleep(1000);
    return work_outstanding(s) == expect;
}
static bool timer_active(PvgState *s)
{
    bool a;

    pthread_mutex_lock(&s->present_lock);
    a = s->present_timer_active;
    pthread_mutex_unlock(&s->present_lock);
    return a;
}
static unsigned refusal_lines(PvgState *s, unsigned mark, const char *entry)
{
    char tok[96];

    snprintf(tok, sizeof tok, "(entry=%s reason=reset_failed)", entry);
    return log_count_from(s, mark, tok);
}

/* The device loop held behind an ownerless barrier job (as the auditor's focused check of decision 20261219T231809Z):
 * loop_hold returns once the loop runs the barrier, so every job queued after it waits in the production FIFO;
 * loop_release lets it go and waits until the loop has run all of them. */
typedef struct {
    GMutex gate;
    int entered;
    PvgJob job;
} LoopHold;
static void loop_hold_fn(void *opaque)
{
    LoopHold *h = opaque;

    __atomic_store_n(&h->entered, 1, __ATOMIC_SEQ_CST);
    g_mutex_lock(&h->gate);
    g_mutex_unlock(&h->gate);
}
static bool loop_hold(PvgState *s, LoopHold *h)
{
    memset(h, 0, sizeof(*h));
    g_mutex_init(&h->gate);
    g_mutex_lock(&h->gate);
    h->job.fn = loop_hold_fn;
    h->job.opaque = h;
    h->job.sync = true;   /* the loop leaves it to its owner, as pvg_loop_run_sync's */
    pvg_loop_enqueue(s, &h->job);
    for (int i = 0; i < 2000 && !__atomic_load_n(&h->entered, __ATOMIC_SEQ_CST); i++) usleep(1000);
    return __atomic_load_n(&h->entered, __ATOMIC_SEQ_CST);
}
static void loop_release(PvgState *s, LoopHold *h)
{
    g_mutex_unlock(&h->gate);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);   /* behind everything queued while held */
    g_mutex_clear(&h->gate);
}
/* the jobs in the device loop's FIFO and in the render queue, not yet dequeued */
static unsigned loop_queued(PvgState *s)
{
    unsigned n = 0;

    pthread_mutex_lock(&s->loop_lock);
    for (PvgJob *j = s->loop_head; j; j = j->next) n++;
    pthread_mutex_unlock(&s->loop_lock);
    return n;
}
static unsigned render_queued(PvgState *s)
{
    unsigned n = 0;

    pthread_mutex_lock(&s->render_lock);
    for (PvgRenderJob *j = s->render_head; j; j = j->next) n++;
    pthread_mutex_unlock(&s->render_lock);
    return n;
}
/* wait (at most 2 s) until the current instance holds no host work */
static bool work_drained(PvgState *s)
{
    for (int i = 0; i < 2000 && work_outstanding(s) != 0; i++) usleep(1000);
    return work_outstanding(s) == 0;
}
/* wait (at most 2 s) for the current instance's counter NAME to reach N */
static bool inst_reach(PvgState *s, const char *name, unsigned n)
{
    for (int i = 0; i < 2000 && inst_get(s, name) < n; i++) usleep(1000);
    return inst_get(s, name) >= n;
}
static unsigned leaf_lines(PvgState *s, unsigned mark)
{
    return log_count_from(s, mark, "cursor_show:") + log_count_from(s, mark, "cursor_move:") +
           log_count_from(s, mark, "cursor_glyph:");
}

static void autonomous_cases(void)
{
    static const uint8_t glyph[16];
    PvgState *s = reload_device();
    LoopHold hold;
    WorkMark m, q;
    bool armed, quiet, accepted, held;
    unsigned t0, mark, queued;
    uint64_t signals, dropped;
    int rc, r, err;

    rc = pvg_backend_reload(s, lib_noreset, 0);   /* the first Session has no suspend API: a legacy reload */
    rr_check(rc == 0 && s->present_started && s->render_started && !pvg_qvt->session_reset_for_device_reset,
             "T setup: the library without the optional reset export serves (%d), its display workers run", rc);

    /* T-1: the timer, armed through its real admission path */
    t0 = inst_get(s, "stub_succ_present_ticks");
    pvg_mmio_write(s, PVG_REG_IOSFC_MAP_ADDR, 0x10000);
    rr_check(ticks_reach(s, t0 + 2), "T-1 the admitted IOSFC MAP_ADDR write arms the present timer: its ticks reach "
             "the Session (%u)", inst_get(s, "stub_succ_present_ticks") - t0);
    /* A-4's work accepted before the transition: a frame in flight and one chained behind it (pvg_new_frame_handler_bh's
     * chain-only branch keeps the signal's host work) */
    s->deferred_frame_owner = pvg_host_work_ref(s, false);
    pvg_atomic_set(&s->pending_frames, 2);
    /* A-3 / A-4: the device loop held; with the device serving, the real callbacks queue six start jobs and QMetal's
     * frame_completed the terminal of the frame in flight, each with its retained host work (pvg_schedule_host_bh) */
    s->slot_frames = s->slot_cursors = true;   /* the slot callbacks' port check (pvg_slot_port_ok) */
    held = loop_hold(s, &hold);
    q = work_begin(s);
    pvg_new_frame_signal(s);
    pvg_slot_new_frame_signal(s, 1);
    pvg_cursor_show(s, 0, 1);
    pvg_cursor_move(s, 0);
    pvg_cursor_glyph(s, glyph, sizeof glyph, 8, 2, 2, 0, 0, 0);
    pvg_cursor_move_port(s, 1);
    pvg_frame_completed(s, 0);
    queued = loop_queued(s);
    signals = s->slot_out[1].signals;
    dropped = s->slot_out[1].dropped;
    pthread_mutex_lock(&s->present_lock);
    quiet = present_quiet_locked(s, 8);   /* the deferred host work and the seven jobs': no tick in flight */
    armed = s->present_timer_active && s->present_next_fire_us != 0 && pvg_atomic_read(&s->iosfc_bootstrap_active);
    m = work_begin(s);
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);   /* no reset export: refused before any Session call, the workers left running */
    err = errno;
    pthread_mutex_unlock(&s->present_lock);
    usleep(350000);   /* three and more timer periods (AGFX_DISPLAY_FRAME_INTERVAL_MS) */
    rr_check(r == -1 && err == EIO && log_count_from(s, m.mark, "no qmu_session_reset_for_device_reset") >= 1 &&
                 log_count_from(s, m.mark, "phase=device_unavailable reason=reset_failed") == 1,
             "T-1 the guest reset is refused (%d errno %d): no reset export, the device unavailable", r, err);
    rr_check(armed && quiet, "T-1 at the transition the timer is armed (%d) and no tick is in flight (%d)", armed, quiet);
    rr_check(WD(s, m, calls, "stub_succ_session_calls") == 0,
             "T-1 the armed timer of the unavailable device makes no Session call over 350 ms: %u calls (%u acquires, "
             "%u invokes, %u releases, %u ticks)", WD(s, m, calls, "stub_succ_session_calls"),
             WD(s, m, acquires, "stub_succ_work_acquires"), WD(s, m, invokes, "stub_succ_work_invokes"),
             WD(s, m, releases, "stub_succ_work_releases"), WD(s, m, ticks, "stub_succ_present_ticks"));
    rr_check(refusal_lines(s, m.mark, "present_tick") == 1 && !timer_active(s),
             "T-1 its first expiry is refused (%u line(s) 'entry=present_tick') and the timer stops (active %d)",
             refusal_lines(s, m.mark, "present_tick"), timer_active(s));
    rr_check(held && queued == 7 && WD(s, q, retains, "stub_succ_work_retains") == 7 &&
                 WD(s, q, acquires, "stub_succ_work_acquires") == 0 && WD(s, q, invokes, "stub_succ_work_invokes") == 0,
             "A-3 setup: before the transition the callbacks queued %u jobs behind the held device loop (held %d), each "
             "with its retained host work (%u retains, %u invokes)", queued, held,
             WD(s, q, retains, "stub_succ_work_retains"), WD(s, q, invokes, "stub_succ_work_invokes"));

    /* A-1: QMetal's new-frame signal, port 0 and slot 1, after the transition */
    m = work_begin(s);
    pvg_new_frame_signal(s);
    pvg_slot_new_frame_signal(s, 1);
    rr_check(WD(s, m, acquires, "stub_succ_work_acquires") == 0 && WD(s, m, retains, "stub_succ_work_retains") == 0 &&
                 WD(s, m, invokes, "stub_succ_work_invokes") == 0 && loop_queued(s) == 7 &&
                 s->slot_out[1].signals == signals,
             "A-1 the new-frame signals take no host work (%u retains, %u invokes) and queue no device-loop job (%u "
             "queued)", WD(s, m, retains, "stub_succ_work_retains"), WD(s, m, invokes, "stub_succ_work_invokes"),
             loop_queued(s));
    rr_check(refusal_lines(s, m.mark, "frame_signal") == 2, "A-1 2 refusal lines 'entry=frame_signal' (%u)",
             refusal_lines(s, m.mark, "frame_signal"));

    /* A-2: QMetal's cursor callbacks, after the transition */
    m = work_begin(s);
    pvg_cursor_show(s, 0, 0);
    pvg_cursor_move(s, 0);
    pvg_cursor_glyph(s, glyph, sizeof glyph, 8, 2, 2, 0, 0, 0);
    pvg_cursor_move_port(s, 1);
    rr_check(WD(s, m, calls, "stub_succ_session_calls") == 0 && pvg_atomic_read(&s->cursor_show) == 1 &&
                 loop_queued(s) == 7,
             "A-2 the cursor callbacks make no Session call (%u), queue no job (%u queued) and change nothing (shown %d, "
             "as the show accepted before the transition left it)", WD(s, m, calls, "stub_succ_session_calls"),
             loop_queued(s), pvg_atomic_read(&s->cursor_show));
    rr_check(refusal_lines(s, m.mark, "cursor") == 3, "A-2 refusals 1, 2 and 4 logged: 3 lines 'entry=cursor' (%u)",
             refusal_lines(s, m.mark, "cursor"));

    /* A-3 / A-4: the same FIFO drained after the transition */
    m = work_begin(s);
    loop_release(s, &hold);
    rr_check(WD(s, m, invokes, "stub_succ_work_invokes") == 1 && leaf_lines(s, m.mark) == 0 &&
                 s->slot_out[1].signals == signals + 1 && s->slot_out[1].dropped == dropped + 1,
             "A-3 no start job queued before the transition runs after it: %u invoke(s) (the terminal's alone), %u "
             "cursor leaf line(s), the slot's signal counted dropped (signals +%u, dropped +%u)",
             WD(s, m, invokes, "stub_succ_work_invokes"), leaf_lines(s, m.mark),
             (unsigned)(s->slot_out[1].signals - signals), (unsigned)(s->slot_out[1].dropped - dropped));
    rr_check(WD(s, m, releases, "stub_succ_work_releases") == 8 && WD(s, m, calls, "stub_succ_session_calls") == 9,
             "A-3 each queued job's host work is released once and nothing else reaches the Session: %u releases (6 "
             "start jobs, the terminal and its chained frame), %u Session calls (those and the terminal's invoke; no "
             "cursor position read)", WD(s, m, releases, "stub_succ_work_releases"),
             WD(s, m, calls, "stub_succ_session_calls"));
    rr_check(refusal_lines(s, m.mark, "frame_signal") == 1 && refusal_lines(s, m.mark, "cursor") == 1,
             "A-3 the start jobs are refused under their entries: refusal 4 of 'entry=frame_signal' (%u line) and 8 of "
             "'entry=cursor' (%u line) logged", refusal_lines(s, m.mark, "frame_signal"),
             refusal_lines(s, m.mark, "cursor"));
    rr_check(!s->deferred_frame_owner.state && pvg_atomic_read(&s->pending_frames) == 0 &&
                 refusal_lines(s, m.mark, "render") == 1 && work_outstanding(s) == 0,
             "A-4 the terminal ran once: the chained frame is not started (its deferred host work released, one "
             "'entry=render' line: %u), pending_frames %d; the instance holds no host work (%ld)",
             refusal_lines(s, m.mark, "render"), pvg_atomic_read(&s->pending_frames), work_outstanding(s));
    s->slot_frames = s->slot_cursors = false;

    /* T-R, A-R: the recovery; the timer, the cursor and the frame signal reach the successor again */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_noreset, 0);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1,
             "T-R the recovery reload completes (%d), one phase=device_available", rc);
    t0 = inst_get(s, "stub_succ_present_ticks");
    pvg_mmio_write(s, PVG_REG_IOSFC_MAP_ADDR, 0x10000);
    rr_check(ticks_reach(s, t0 + 2), "T-R the timer arms on the successor and its ticks reach it (%u)",
             inst_get(s, "stub_succ_present_ticks") - t0);
    m = work_begin(s);
    pvg_cursor_move(s, 0);
    pvg_new_frame_signal(s);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    rr_check(WD(s, m, retains, "stub_succ_work_retains") == 2 && log_count_from(s, m.mark, "new_frame_handler_bh") == 1 &&
                 log_count_from(s, mark, "[ingress][WARN]") == 0,
             "A-R the cursor move and the frame signal reach the successor's device loop (%u retains, the handler ran "
             "%u), no refusal line since the recovery", WD(s, m, retains, "stub_succ_work_retains"),
             log_count_from(s, m.mark, "new_frame_handler_bh"));

    /* T-2: a present source merged just before the next transition */
    pthread_mutex_lock(&s->present_lock);
    quiet = present_quiet_locked(s, 0);
    armed = s->present_timer_active && s->present_next_fire_us != 0;
    accepted = !s->present_source_pending;
    pvg_present_merge_source_locked(s, true);   /* the tick's own merge, its root acquired while the device serves */
    accepted = accepted && s->present_source_pending && s->present_source_owner.work && work_outstanding(s) == 1;
    m = work_begin(s);
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);
    err = errno;
    pthread_mutex_unlock(&s->present_lock);
    usleep(350000);
    rr_check(r == -1 && err == EIO && quiet && armed && accepted,
             "T-2 setup: a source merged with the timer armed (quiet %d, armed %d, merged %d), then the reset refused "
             "(%d errno %d)", quiet, armed, accepted, r, err);
    rr_check(WD(s, m, releases, "stub_succ_work_releases") == 1 && WD(s, m, calls, "stub_succ_session_calls") == 1 &&
                 WD(s, m, acquires, "stub_succ_work_acquires") == 0 && WD(s, m, invokes, "stub_succ_work_invokes") == 0 &&
                 WD(s, m, ticks, "stub_succ_present_ticks") == 0 && work_outstanding(s) == 0,
             "T-2 the source accepted before the transition is released, not run: %u releases, %u Session calls (%u "
             "acquires, %u invokes, %u ticks), %ld host works held", WD(s, m, releases, "stub_succ_work_releases"),
             WD(s, m, calls, "stub_succ_session_calls"), WD(s, m, acquires, "stub_succ_work_acquires"),
             WD(s, m, invokes, "stub_succ_work_invokes"), WD(s, m, ticks, "stub_succ_present_ticks"),
             work_outstanding(s));
    rr_check(refusal_lines(s, m.mark, "present_tick") == 1 && !timer_active(s),
             "T-2 one refusal line 'entry=present_tick' (%u), the timer stops (active %d)",
             refusal_lines(s, m.mark, "present_tick"), timer_active(s));
    reload_device_end(s);
}

/* ---- D-L165-WORKER-UNWIND: a display-worker launch that fails after others started (W-1, W-2) ---- */
static void worker_case(PvgState *s, const char *id, unsigned fail_at, unsigned before)
{
    const unsigned all = log_len(s);
    unsigned from, mark;
    int rc;

    from = wt_started;
    mark = log_len(s);
    wt_fail_at = fail_at;
    rc = pvg_backend_reload(s, lib_plain, 0);
    wt_fail_at = 0;
    rr_check(rc == -EAGAIN && wt_started - from == before,
             "%s launch %u fails (the reload %d, want %d) after %u display worker(s) started (want %u)", id, fail_at, rc,
             -EAGAIN, wt_started - from, before);
    rr_check(wt_unjoined_since(from) == 0 && !s->render_started && !s->present_started,
             "%s every worker it started is joined on the failure path (%u not joined), none recorded as running "
             "(render %d, present %d)", id, wt_unjoined_since(from), s->render_started, s->present_started);
    unavailable_after_reload(s, id, mark, "worker_restart");
    still_unavailable(s, id, mark);

    from = wt_started;
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 0);
    rr_check(rc == 0 && s->render_started && s->present_started && wt_started - from == PVG_RENDER_THREADS + 1 &&
                 wt_unjoined_since(0) == PVG_RENDER_THREADS + 1,
             "%s the recovery reload completes (%d) on its own %u fresh workers; no other worker left unjoined (%u "
             "running, want %d)", id, rc, wt_started - from, wt_unjoined_since(0), PVG_RENDER_THREADS + 1);
    available_again(s, id, mark, "OK -> ");
    rr_check(log_count_from(s, all, "phase=device_available") == 1,
             "%s the device is published once over the failure and the recovery (%u)", id,
             log_count_from(s, all, "phase=device_available"));
}

static void worker_cases(void)
{
    PvgState *s = reload_device();

    worker_case(s, "W-1", 2, 1);                                       /* the second render worker's launch */
    worker_case(s, "W-2", PVG_RENDER_THREADS + 1, PVG_RENDER_THREADS);   /* the present worker's launch */
    reload_device_end(s);
    rr_check(wt_started > 0 && wt_unjoined_since(0) == 0,
             "W every display worker this run started was joined (%u started, %u not joined)", wt_started,
             wt_unjoined_since(0));
}

/* ---- D-L165-DISPATCH-ENVELOPE: the dispatch points with a Vulkan context, owned frames and the render queue ---- */
static char lib_vk[PATH_MAX];

typedef struct {
    PvgState *state;
    uint32_t port, width, height;
} SlotModeCall;
/* device loop: QMetal's mode change of a slot (its own mode target) */
static void slot_mode_call(void *opaque)
{
    SlotModeCall *c = opaque;

    pvg_slot_mode_change(c->state, c->port, c->width, c->height);
}
static unsigned display_completions;
static void display_completion(void *opaque)
{
    (void)opaque;
    __atomic_add_fetch(&display_completions, 1, __ATOMIC_SEQ_CST);
}
static void *inst_pointer(PvgState *s, const char *name)
{
    void **p = s->qmu_ns ? dlsym(s->qmu_ns, name) : NULL;

    return p ? __atomic_load_n(p, __ATOMIC_SEQ_CST) : NULL;
}

static void dispatch_cases(void)
{
    static char terminal_frame;   /* the terminal reference QMetal's done transfers (a token) */
    PvgState *s = reload_device();
    PvgSlotOut *o = &s->slot_out[1];
    SlotModeCall mode = { .state = s, .port = 1, .width = 32, .height = 32 };
    qmu_render_frame_completion done_info;
    LoopHold hold;
    WorkMark m;
    unsigned acks, mark, releases, encodes, completions;
    bool each = true, held, drained;
    void *done_ctx;
    int rc, r, err;

    wt_render_hold(true);
    rc = pvg_backend_reload(s, lib_vk, 0);
    rr_check(rc == 0 && s->render_started && s->present_started && !pvg_qvt->session_reset_for_device_reset &&
                 pvg_qvt->vk_prepare_owned_display_frame_port,
             "D setup: the Vulkan stand-in without the reset export serves (%d), its display workers launched", rc);
    if (rc) {
        wt_render_hold(false);
        reload_device_end(s);
        return;
    }
    s->slot_frames = true;   /* the slot callbacks' port check (pvg_slot_port_ok) */
    pvg_loop_run_sync(s, slot_mode_call, &mode);

    /* D-1: four signals of the served device */
    m = work_begin(s);
    for (int i = 0; i < 4; i++) {
        acks = inst_get(s, "stub_succ_signal_acks");
        if (i < 2) {
            pvg_new_frame_signal(s);
        } else {
            pvg_slot_new_frame_signal(s, 1);
        }
        each = each && inst_get(s, "stub_succ_signal_acks") == acks + 1;   /* made before the callback returned */
        pvg_loop_run_sync(s, pvg_test_noop, NULL);                         /* its handler has run */
    }
    rr_check(each && WD(s, m, acks, "stub_succ_signal_acks") == 4 && inst_get(s, "stub_succ_foreign_acks") == 0,
             "D-1 each of the 4 signals is acknowledged exactly once on the Session's Vulkan context before its callback "
             "returns (%u acknowledgements, %u on another pointer)", WD(s, m, acks, "stub_succ_signal_acks"),
             inst_get(s, "stub_succ_foreign_acks"));
    rr_check(WD(s, m, prepares, "stub_succ_prepares") == 2 && render_queued(s) == 2 &&
                 inst_get(s, "stub_succ_encodes") == 0 && pvg_atomic_read(&s->pending_frames) == 2 &&
                 s->deferred_frame_owner.state && o->busy && o->again && work_outstanding(s) == 6,
             "D-1 one frame per port prepared into the held render queue (%u prepared, %u queued, %u encoded), port 0's "
             "second chained (pending_frames %d), the slot's merged as its again (busy %d, again %d); %ld host works",
             WD(s, m, prepares, "stub_succ_prepares"), render_queued(s), inst_get(s, "stub_succ_encodes"),
             pvg_atomic_read(&s->pending_frames), o->busy, o->again, work_outstanding(s));

    /* the transition */
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);
    err = errno;
    rr_check(r == -1 && err == EIO && __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE),
             "D the guest reset is refused (%d errno %d), the device unavailable with both frames queued", r, err);

    /* D-1r: signals of the unavailable device */
    m = work_begin(s);
    pvg_new_frame_signal(s);
    pvg_slot_new_frame_signal(s, 1);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    rr_check(WD(s, m, acks, "stub_succ_signal_acks") == 2 && inst_get(s, "stub_succ_foreign_acks") == 0,
             "D-1r each refused signal is still acknowledged once on the Session's context (%u)",
             WD(s, m, acks, "stub_succ_signal_acks"));
    rr_check(WD(s, m, acquires, "stub_succ_work_acquires") == 0 && WD(s, m, retains, "stub_succ_work_retains") == 0 &&
                 WD(s, m, invokes, "stub_succ_work_invokes") == 0 && WD(s, m, releases, "stub_succ_work_releases") == 0 &&
                 WD(s, m, calls, "stub_succ_session_calls") == 2 && WD(s, m, gets, "stub_succ_vk_gets") == 2 &&
                 WD(s, m, prepares, "stub_succ_prepares") == 0,
             "D-1r no host work (%u acquires, %u retains, %u invokes, %u releases) and no job; the only Session calls "
             "are the context accessor's (%u calls, %u accessor)", WD(s, m, acquires, "stub_succ_work_acquires"),
             WD(s, m, retains, "stub_succ_work_retains"), WD(s, m, invokes, "stub_succ_work_invokes"),
             WD(s, m, releases, "stub_succ_work_releases"), WD(s, m, calls, "stub_succ_session_calls"),
             WD(s, m, gets, "stub_succ_vk_gets"));

    /* D-2: the render workers dequeue the two frames queued before the transition */
    m = work_begin(s);
    wt_render_hold(false);
    drained = inst_reach(s, "stub_succ_frame_releases", m.frames + 2) && work_drained(s);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    rr_check(drained && WD(s, m, encodes, "stub_succ_encodes") == 0 &&
                 WD(s, m, frames, "stub_succ_frame_releases") == 2 && render_queued(s) == 0,
             "D-2 neither prepared frame is encoded after the transition (%u encodes); each prepared reference is "
             "released exactly once (%u)", WD(s, m, encodes, "stub_succ_encodes"),
             WD(s, m, frames, "stub_succ_frame_releases"));
    rr_check(pvg_atomic_read(&s->pending_frames) == 0 && !s->deferred_frame_owner.state && !o->busy && !o->again &&
                 log_count_from(s, m.mark, "slot 1 frame dropped before completion") == 1,
             "D-2 each completion runs as its frame's no-pixel terminal: pending_frames %d, port 0's chained frame "
             "released (%d), slot 1 not busy (%d) and its again released (%d)", pvg_atomic_read(&s->pending_frames),
             !s->deferred_frame_owner.state, o->busy, o->again);
    rr_check(WD(s, m, invokes, "stub_succ_work_invokes") == 2 && work_outstanding(s) == 0 &&
                 refusal_lines(s, m.mark, "render") == 3,
             "D-2 the only invokes are the two terminals' (%u); no host work held (%ld); 4 refusals of 'entry=render' "
             "(2 dequeued frames, the chained frame, the again): %u lines", WD(s, m, invokes, "stub_succ_work_invokes"),
             work_outstanding(s), refusal_lines(s, m.mark, "render"));

    /* D-R: the recovery reload; the successor's frame is prepared and encoded */
    s->slot_frames = false;   /* as the test set it: a successor without qmu_create_extended_display_ports exports none */
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_vk, 0);
    m = work_begin(s);
    pvg_new_frame_signal(s);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    drained = inst_reach(s, "stub_succ_encodes", 1) && work_drained(s);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    rr_check(rc == 0 && log_count_from(s, mark, "phase=device_available") == 1 && drained &&
                 WD(s, m, acks, "stub_succ_signal_acks") == 1 && WD(s, m, prepares, "stub_succ_prepares") == 1 &&
                 WD(s, m, encodes, "stub_succ_encodes") == 1 && pvg_atomic_read(&s->pending_frames) == 0,
             "D-R after the recovery reload (%d) the successor's signal is acknowledged (%u), its frame prepared (%u) and "
             "encoded (%u); pending_frames %d", rc, WD(s, m, acks, "stub_succ_signal_acks"),
             WD(s, m, prepares, "stub_succ_prepares"), WD(s, m, encodes, "stub_succ_encodes"),
             pvg_atomic_read(&s->pending_frames));
    if (rc) {
        printf("D-R reload error: %s\n", operator_reason(s));
        reload_device_end(s);
        return;
    }

    /* D-3: terminals queued before the next transition */
    inst_set(s, "stub_succ_encode_status", 1);   /* the encode owns QMetal's done */
    m = work_begin(s);
    pvg_new_frame_signal(s);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    drained = inst_reach(s, "stub_succ_encodes", m.encodes + 1) && inst_reach(s, "stub_succ_frame_releases", m.frames + 1);
    done_ctx = inst_pointer(s, "stub_succ_last_done_ctx");
    held = loop_hold(s, &hold);
    memset(&done_info, 0, sizeof(done_info));   /* a no-pixel terminal (frame_expected 0) */
    pvg_owned_display_done(done_ctx, (qmu_owned_display_frame *)&terminal_frame, &done_info);   /* QMetal's thread */
    pvg_schedule_display_completion(s, display_completion, NULL);
    completions = display_completions;
    rr_check(drained && held && done_ctx && loop_queued(s) == 2 && pvg_atomic_read(&s->pending_frames) == 1,
             "D-3 setup: a frame encoded (its done QMetal's), then behind the held device loop its done envelope and a "
             "display completion (%u queued), pending_frames %d", loop_queued(s), pvg_atomic_read(&s->pending_frames));
    errno = 0;
    r = pvg_reset(s, VFU_RESET_DEVICE);
    err = errno;
    m = work_begin(s);
    releases = m.frames;
    encodes = m.encodes;
    loop_release(s, &hold);
    rr_check(r == -1 && err == EIO && WD(s, m, invokes, "stub_succ_work_invokes") == 2 &&
                 display_completions == completions + 1 && inst_get(s, "stub_succ_frame_releases") == releases + 1,
             "D-3 after the refused reset (%d errno %d) both terminals run exactly once under their host work (%u "
             "invokes; the display completion %u time(s)); the terminal reference released exactly once (%u)", r, err,
             WD(s, m, invokes, "stub_succ_work_invokes"), display_completions - completions,
             inst_get(s, "stub_succ_frame_releases") - releases);
    rr_check(pvg_atomic_read(&s->pending_frames) == 0 && work_outstanding(s) == 0 &&
                 inst_get(s, "stub_succ_encodes") == encodes,
             "D-3 pending_frames %d, no host work held (%ld), nothing encoded since (%u)",
             pvg_atomic_read(&s->pending_frames), work_outstanding(s), inst_get(s, "stub_succ_encodes") - encodes);
    reload_device_end(s);
}

/* P-1 / P-2: a reset that succeeds, and the native_eeee_source hold */
static void served(const char *id, qmu_status status, const char *what, const char *line)
{
    PvgState *s = fresh(status);
    Outcome o = reset_then_mmio(s, VFU_RESET_DEVICE);

    rr_check(o.rc == 0, "%s %s: pvg_reset returns 0 (got %d)", id, what, o.rc);
    rr_check(o.armed && o.vid == FW_VID && o.did == FW_DID,
             "%s %s: the firmware identity is re-armed (armed=%d, config space %04x:%04x)", id, what, o.armed, o.vid,
             o.did);
    rr_check(o.value == (0x5a5a0000u | PROBE_REG) && o.reads == 1 && o.writes == 1,
             "%s %s: guest MMIO admitted (read 0x%08x, Session mmio_read %u / mmio_write %u calls)", id, what, o.value,
             o.reads, o.writes);
    rr_check(o.unavailable == 0 && log_count(s, line) == 1,
             "%s %s: no phase=device_unavailable line (%u), the line '%s' (%u)", id, what, o.unavailable, line,
             log_count(s, line));
}

/* SD-1 PVG_STOP_STAGE (LOST-DEVICE-DRAIN diagnostic, lane L176, coordinator GO 2026-12-22): the reload's stop and
 * teardown name each of their steps, in order, so a wedged reload's last line names the wait it stays in (the Session's
 * quiesce, a worker join, the destroy).  Driver: a --reset reload of a device whose workers a first reload started. */
static void stop_diag_cases(void)
{
    static const char *const order[] = {
        "PVG_STOP_STAGE stage=session_quiesce", "PVG_STOP_STAGE stage=session_quiesce_returned status=0",
        "PVG_STOP_STAGE stage=present_join", "PVG_STOP_STAGE stage=render_join thread=0",
        "PVG_STOP_STAGE stage=workers_stopped", "PVG_STOP_STAGE stage=teardown_begin",
        "PVG_STOP_STAGE stage=session_destroy", "PVG_STOP_STAGE stage=session_destroyed",
        "PVG_STOP_STAGE stage=teardown_done",
    };
    PvgState *s = reload_device();
    unsigned mark;
    int rc, at = -1;
    bool ordered = true;

    rc = pvg_backend_reload(s, lib_plain, 1);
    rr_check(rc == 0 && s->present_started && s->render_started, "SD-1 setup: a reload starts the workers (%d)", rc);
    mark = log_len(s);
    rc = pvg_backend_reload(s, lib_plain, 1);
    for (size_t i = 0; i < sizeof order / sizeof order[0]; i++) {
        const int next = log_find(s, at < 0 ? mark : (unsigned)at + 1, order[i]);

        if (next < 0) {
            printf("SD-1 missing after line %d: %s\n", at, order[i]);
            ordered = false;
            break;
        }
        at = next;
    }
    rr_check(rc == 0 && ordered, "SD-1 the reload's stop and teardown name their steps in order (reload %d)", rc);
    rr_check(log_count_from(s, mark, "PVG_STOP_STAGE stage=render_join thread=") == PVG_RENDER_THREADS,
             "SD-1 one render_join line per render worker (%u, want %d)",
             log_count_from(s, mark, "PVG_STOP_STAGE stage=render_join thread="), PVG_RENDER_THREADS);
    reload_device_end(s);
}

int main(int argc, char **argv)
{
    char path[PATH_MAX], dir[PATH_MAX], real[PATH_MAX];

    /* the scratch directory, absolute (a reload's rollback re-creates the previous library from an absolute path),
     * and short enough for the fixture names under it */
    if (argc < 2 || !realpath(argv[1], real) || strlen(real) > PATH_MAX - 64) {
        fprintf(stderr, "usage: %s <scratch dir: the vfio-user context's socket; fixture/ the stand-in libmlapi "
                "variants run_reset_rearm_test.sh builds>\n", argv[0]);
        return 2;
    }
    g_strlcpy(dir, real, PATH_MAX - 64);
    snprintf(path, sizeof path, "%.*s/reset-rearm-%d.sock", PATH_MAX - 64, dir, (int)getpid());
    snprintf(lib_plain, sizeof lib_plain, "%.*s/fixture/succ_plain.so", PATH_MAX - 64, dir);
    snprintf(lib_susp, sizeof lib_susp, "%.*s/fixture/succ_susp.so", PATH_MAX - 64, dir);
    snprintf(lib_refuse, sizeof lib_refuse, "%.*s/fixture/succ_refuse.so", PATH_MAX - 64, dir);
    snprintf(lib_refuse_arm, sizeof lib_refuse_arm, "%.*s/fixture/succ_refuse_arm.so", PATH_MAX - 64, dir);
    snprintf(lib_didresume, sizeof lib_didresume, "%.*s/fixture/succ_didresume_fail.so", PATH_MAX - 64, dir);
    snprintf(lib_missing, sizeof lib_missing, "%.*s/fixture/no-such-libmlapi.so", PATH_MAX - 64, dir);
    snprintf(lib_ingress, sizeof lib_ingress, "%.*s/fixture/succ_ingress.so", PATH_MAX - 64, dir);
    snprintf(lib_noreset, sizeof lib_noreset, "%.*s/fixture/succ_noreset.so", PATH_MAX - 64, dir);
    snprintf(lib_vk, sizeof lib_vk, "%.*s/fixture/succ_vk.so", PATH_MAX - 64, dir);
    ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx || vfu_pci_init(ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
        printf("FAIL setup: a libvfio-user context at %s: %s\n", path, strerror(errno));
        return 2;
    }
    vt.session_reset_for_device_reset = stub_reset;
    vt.mmio_read = stub_mmio_read;
    vt.mmio_write = stub_mmio_write;
    vt.session_acquire_host_work = stub_acquire;
    vt.session_invoke_host_work = stub_invoke;
    vt.session_release_host_work = stub_release;
    pvg_qvt = &vt;

    refused("R-1", VFU_RESET_DEVICE, "device reset");
    refused("R-2", VFU_RESET_PCI_FLR, "FLR");
    refused_again();
    refused_no_entry();
    refused_stopped();
    served("P-1", QMU_OK, "QMU_OK", "phase=qmu_reset_complete");
    served("P-2", QMU_NOT_SUPPORTED, "QMU_NOT_SUPPORTED (native_eeee_source hold)",
           "(native_eeee_source session: reset unqualified)");
    rr_check(stub_acquires == stub_releases, "host work: every acquired root released (%u acquired, %u released)",
             stub_acquires, stub_releases);
    reload_cases();
    reload_failure_cases();
    handover_stage_cases();
    ingress_cases();
    slot_request_cases();
    slot_request_quit_case();
    slot_request_retry_cases();
    slot_outcome_cases();
    autonomous_cases();
    worker_cases();
    dispatch_cases();
    stop_diag_cases();

    vfu_destroy_ctx(ctx);   /* removes its socket */
    printf("pvg_reset_rearm_test: %u checks, %u failed\n", rr_checks, rr_failures);
    return rr_failures ? 1 : 0;
}
