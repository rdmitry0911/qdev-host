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
 *   I-1 ui_info: -ENODEV, nothing accepted;  I-2 display attach of slot 1: -ENODEV, the slot unchanged;
 *   I-3 display detach of slot 1: -ENODEV, still attached;  I-4 the panel's list (port 0): -ENODEV, none kept;
 *   I-5 a scaler transform: answered not-ready, the executor not called;  I-6 the scaler hello: not ready;
 *   I-7 the INTx UNMASK's RING_RD sample: not served;  I-8 the backend report: served without the Session's
 *       physical identity and with state_handover=0 (the recovery hands nothing over), no line;
 *   I-9 the bootstrap present tick: not passed to the Session;  I-10 the rate limit (refusals 1, 2, 4 logged);
 *   I-R after the recovery reload each entry reaches the successor again, with no refusal line.
 * Each I- case counts the stand-in's Session calls (stub_succ_session_calls) across the entry: 0 while unavailable.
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
 *
 * Doubles (their scope): the libmlapi entries of a test vtable (pvg_qvt): the device reset, mmio_read/mmio_write,
 * host-work acquire/invoke/release and the reload teardown's quiesce/destroy; for the reload cases, stand-in libmlapi
 * shared objects (stub_reset_successor.c, its build variants) that the production reload loads, binds and creates a
 * token Session on.  libvfio-user is the real library: one context with a PCI config space, never attached (its
 * socket is in the given directory; vfu_destroy_ctx removes it).  No GPU, Vulkan, QMetal Session, guest or QEMU.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define UNIQ_VGPU_TEST_HOOKS 1   /* the production slot-replay failure hook (uniq_vgpu_test_fail_slot_replays) */
#include "uniq-vgpu.c"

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

static void ingress_cases(void)
{
    PvgState *s = reload_device();
    const unsigned *n;
    IngressMark m;
    uint64_t v = 0;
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
    m = ingress_begin(s);
    r = pvg_display_attach(s, 1, &ingress_slot);
    ingress_refused(s, "I-2", "display_attach", m,
                    r == -ENODEV && s->slots[1].attached && s->slots[1].modes[0].width == 32,
                    "-ENODEV, slot 1 keeps its display", 1);
    m = ingress_begin(s);
    r = pvg_display_detach(s, 1);
    ingress_refused(s, "I-3", "display_detach", m, r == -ENODEV && s->slots[1].attached,
                    "-ENODEV, slot 1 still attached", 1);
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
    c = inst_get(s, "stub_succ_session_calls");
    r = pvg_display_detach(s, 1);
    rc = pvg_display_attach(s, 1, &ingress_slot);
    rr_check(r == 0 && rc == 0 && s->slots[1].attached && s->slots[1].modes[0].width == 1920 &&
                 inst_get(s, "stub_succ_session_calls") > c,
             "I-R display detach / attach of slot 1: %d / %d, the new display kept, Session calls %u", r, rc,
             inst_get(s, "stub_succ_session_calls") - c);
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
    snprintf(lib_missing, sizeof lib_missing, "%.*s/fixture/no-such-libmlapi.so", PATH_MAX - 64, dir);
    snprintf(lib_ingress, sizeof lib_ingress, "%.*s/fixture/succ_ingress.so", PATH_MAX - 64, dir);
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
    ingress_cases();

    vfu_destroy_ctx(ctx);   /* removes its socket */
    printf("pvg_reset_rearm_test: %u checks, %u failed\n", rr_checks, rr_failures);
    return rr_failures ? 1 : 0;
}
