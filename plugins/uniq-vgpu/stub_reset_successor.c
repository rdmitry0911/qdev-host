/* D-QDEV-RESET-FAILED-REARM r2 fixture (pvg_reset_rearm_test.c): a stand-in libmlapi that the production reload path
 * (pvg_backend_reload -> pvg_reload_preload -> pvg_qmu_vt_bind -> teardown -> pvg_reload_adopt_and_create ->
 * pvg_create_session -> resume / worker restart -> terminal) loads, binds and creates a Session on.  A boundary double,
 * explicit in scope: no Vulkan, no GPU, no guest; the Session is a token, the host-work API runs its function inline,
 * display targets are none (NULL, status OK), and the device reset returns a status the test sets.  This is not
 * libmlapi and not E2E evidence.
 *
 * Signatures are ABI-compatible with QMetal main ea8209d40 include/qmu (qmu_status = int, the pointer types as void *);
 * only the ordinary physical capture v2 peer uses the plugin's private header, for its layout.
 *
 * Build variants (-D):
 *   STUB_SUCC_SUSPEND          the suspend / resume API (will_suspend 0, finish_suspend a 16-byte blob, will_resume 0,
 *                              did_resume 0, suspend_state_free)
 *   STUB_SUCC_RESUME_REFUSE    with STUB_SUCC_SUSPEND: will_resume refuses (1, code 7), as a successor that cannot take
 *                              the suspend state (the reload then rolls back)
 *   STUB_SUCC_ARM_REPLAY_FAILURE  with the two above: will_resume first arms one slot-replay failure through the
 *                              plugin's test hook uniq_vgpu_test_fail_slot_replays (UNIQ_VGPU_TEST_HOOKS, exported by the
 *                              test executable), so the rollback's re-creation of the previous library fails at its
 *                              slot replay with its Session pointer installed
 *   STUB_SUCC_DID_RESUME_FAIL  with STUB_SUCC_SUSPEND: did_resume fails (1) after will_resume accepted the state, i.e.
 *                              after the plugin started the display workers for finishRestore (the named gap
 *                              stage=state_handover, U-8)
 *   STUB_SUCC_INGRESS          the host-ingress exports (D-L165-UNAVAILABLE-HOST-INGRESS): qmu_display_set_mode_list
 *                              (ui_info, the panel's list), qmu_scaler_execute_v1 (the scaler listener) and the physical
 *                              GPU peer's query_identity (the backend report), each counted
 *   STUB_SUCC_NO_RESET         no qmu_session_reset_for_device_reset (an optional export): a guest reset of this
 *                              instance's device is refused before any Session call (pvg_qmetal_device_reset
 *                              PVG_RESET_NO_ENTRY), with the display workers left running (D-L165-AUTONOMOUS-WORK)
 *   STUB_SUCC_VULKAN           a Vulkan context token (qmu_session_get_vulkan, counted stub_succ_vk_gets), the
 *                              frame-signal acknowledgement counted on it (stub_succ_signal_acks; on any other pointer
 *                              stub_succ_foreign_acks), mode targets (tokens, port 0 and qmu_display_publish_mode_target_
 *                              port), owned display frames (qmu_vk_prepare_owned_display_frame and its _port form: rc 1
 *                              and a frame token, stub_succ_prepares; the last done and its context kept for the test,
 *                              which calls it as QMetal's thread), the encode (stub_succ_encodes, returning
 *                              stub_succ_encode_status, set by the test; -1 unsubmitted by default) and every frame
 *                              reference released (stub_succ_frame_releases, NULL not counted).  No frame is rendered.
 *                              (D-L165-DISPATCH-ENVELOPE, audit decision 20261219T231809Z)
 * Observed by the test (dlsym on the instance's handle): stub_succ_creates, stub_succ_destroys, stub_succ_resets,
 * stub_succ_mmio_reads, stub_succ_mmio_writes, stub_succ_will_resumes, stub_succ_suspend_calls (will_suspend and
 * finish_suspend: a state hand-over taken from this instance's Session), stub_succ_session_calls (every call of an export
 * that takes the Session or one of its host works, D-L165-RELOAD-PARTIAL-SESSION), the host-work calls by kind
 * (stub_succ_work_acquires: a root acquired, stub_succ_work_retains: a child retained, stub_succ_work_invokes,
 * stub_succ_work_releases) and stub_succ_present_ticks (qmu_iosfc_present_tick), with STUB_SUCC_INGRESS
 * stub_succ_mode_lists, stub_succ_scaler_execs, stub_succ_identity_queries; set by the test:
 * stub_succ_reset_status, stub_succ_quiesce_status (qmu_session_quiesce_host_callback_producers_deferred, so a reload's
 * stop phase fails on this instance), stub_succ_will_suspend_status (STUB_SUCC_SUSPEND: will_suspend refuses).
 * D-L165-SLOT-REATTACH, every variant: the slots' state per port (stub_succ_slot_attached[16]: 1 attached; the first
 * mode's width of its last qmu_display_attach, stub_succ_slot_width[16]: qmu_display_mode's first member, QMetal
 * qmetal_unified.h; stub_succ_slot_attaches counts them), the display targets released (stub_succ_target_releases,
 * NULL not counted; the last 16 in stub_succ_targets_released, a ring at stub_succ_target_releases % 16); set by the
 * test: stub_succ_slot_attach_fails (the next N qmu_display_attach calls refuse, status 1, as a Session that cannot
 * attach the display). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "qmu-private/qmu_ordinary_physical_capture_v2.h"

#define EXPORT __attribute__((visibility("default")))

EXPORT unsigned stub_succ_creates, stub_succ_destroys, stub_succ_resets, stub_succ_mmio_reads, stub_succ_mmio_writes,
    stub_succ_will_resumes, stub_succ_suspend_calls, stub_succ_session_calls;
EXPORT unsigned stub_succ_work_acquires, stub_succ_work_retains, stub_succ_work_invokes, stub_succ_work_releases,
    stub_succ_present_ticks;
EXPORT int stub_succ_reset_status;   /* qmu_status of qmu_session_reset_for_device_reset (0 = QMU_OK) */
EXPORT int stub_succ_quiesce_status; /* qmu_status of qmu_session_quiesce_host_callback_producers_deferred */
EXPORT int stub_succ_will_suspend_status;   /* STUB_SUCC_SUSPEND: qmu_session_will_suspend's return */
/* atomic: the plugin's present, render and device-loop threads call the exports too */
#define SESSION_CALL() (__atomic_fetch_add(&stub_succ_session_calls, 1, __ATOMIC_SEQ_CST))

static char session_token, work_token, receipt_token;
/* D-L165-SLOT-REATTACH: the slots and the targets, observed by the test */
EXPORT unsigned stub_succ_slot_attached[16], stub_succ_slot_width[16], stub_succ_slot_attaches;
EXPORT unsigned stub_succ_slot_attach_fails;
EXPORT unsigned stub_succ_target_releases;
EXPORT void *stub_succ_targets_released[16];

/* ---- the mandatory exports (pvg_qmu_vt_bind) ---- */
EXPORT void *qmu_create_extended(const void *cfg, const void *cb)
{
    (void)cfg; (void)cb;
    stub_succ_creates++;
    memset(stub_succ_slot_attached, 0, sizeof(stub_succ_slot_attached));   /* a new Session's ports */
    memset(stub_succ_slot_width, 0, sizeof(stub_succ_slot_width));
    return &session_token;
}
EXPORT void qmu_destroy(void *s) { (void)s; SESSION_CALL(); stub_succ_destroys++; }
EXPORT void qmu_set_debug_level(void *s, int level) { (void)s; (void)level; SESSION_CALL(); }
EXPORT void qmu_log_set_callback(void *fn, void *ctx) { (void)fn; (void)ctx; }
EXPORT const char *qmu_log_category_name(int c) { (void)c; return "stub"; }
EXPORT const char *qmu_log_level_name(int l) { (void)l; return "stub"; }
EXPORT uint64_t qmu_mmio_read(void *s, uint32_t offset, unsigned size)
{
    (void)s; (void)size;
    SESSION_CALL();
    stub_succ_mmio_reads++;
    return 0x5a5a0000u | offset;
}
EXPORT void qmu_mmio_write(void *s, uint32_t offset, uint64_t value, unsigned size)
{
    (void)s; (void)offset; (void)value; (void)size;
    SESSION_CALL();
    stub_succ_mmio_writes++;
}
EXPORT int qmu_session_quiesce_host_callback_producers_deferred(void *s)
{
    (void)s;
    SESSION_CALL();
    return stub_succ_quiesce_status;
}
EXPORT void qmu_session_rethrow_quiesce(void *s) { (void)s; SESSION_CALL(); }
EXPORT int qmu_session_finish_retirement_for_exit(void *s) { (void)s; SESSION_CALL(); return 0; }
#ifdef STUB_SUCC_VULKAN
static char vk_token, target_tokens[16], frame_token;
EXPORT unsigned stub_succ_vk_gets, stub_succ_signal_acks, stub_succ_foreign_acks, stub_succ_prepares, stub_succ_encodes,
    stub_succ_frame_releases;
EXPORT int stub_succ_encode_status = -1;
EXPORT void *stub_succ_last_done, *stub_succ_last_done_ctx;
EXPORT void *qmu_session_get_vulkan(void *s)
{
    (void)s;
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_vk_gets, 1, __ATOMIC_SEQ_CST);
    return &vk_token;
}
#else
EXPORT void *qmu_session_get_vulkan(void *s) { (void)s; SESSION_CALL(); return NULL; }
#endif
EXPORT void *qmu_session_acquire_host_work(void *s)
{
    (void)s;
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_work_acquires, 1, __ATOMIC_SEQ_CST);
    return &work_token;
}
EXPORT void *qmu_session_current_host_work(void *s) { (void)s; SESSION_CALL(); return &work_token; }
EXPORT void qmu_session_invoke_host_work(void *w, void (*fn)(void *), void *ctx)
{
    (void)w;
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_work_invokes, 1, __ATOMIC_SEQ_CST);
    fn(ctx);
}
EXPORT void qmu_session_release_host_work(void *w)
{
    (void)w;
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_work_releases, 1, __ATOMIC_SEQ_CST);
}
EXPORT void *qmu_session_retain_host_work(void *w)
{
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_work_retains, 1, __ATOMIC_SEQ_CST);
    return w;
}
EXPORT int qmu_iosfc_present_tick(void *s)
{
    (void)s;
    SESSION_CALL();
    __atomic_fetch_add(&stub_succ_present_ticks, 1, __ATOMIC_SEQ_CST);
    return 0;
}
EXPORT int qmu_display_copy_selected_current_target(void *f, void *t, void *px, uint32_t w, uint32_t h, uint32_t st,
                                                    void *md)
{
    (void)f; (void)t; (void)px; (void)w; (void)h; (void)st; (void)md;
    return 1;
}
#ifdef STUB_SUCC_VULKAN
/* a mode target token per port (status OK) */
EXPORT int qmu_display_publish_mode_target(void *vk, uint32_t w, uint32_t h, void **out)
{
    (void)vk; (void)w; (void)h;
    *out = &target_tokens[0];
    return 0;
}
EXPORT int qmu_display_publish_mode_target_port(void *vk, uint32_t port, uint32_t w, uint32_t h, void **out)
{
    (void)vk; (void)w; (void)h;
    *out = port < 16 ? &target_tokens[port] : NULL;
    return port < 16 ? 0 : 3;
}
#else
/* no mode target (a nil physical owner, status OK), as after an allocation failure */
EXPORT int qmu_display_publish_mode_target(void *vk, uint32_t w, uint32_t h, void **out)
{
    (void)vk; (void)w; (void)h;
    *out = NULL;
    return 0;
}
#endif
EXPORT void qmu_display_target_release(void *t)
{
    if (t) stub_succ_targets_released[stub_succ_target_releases++ % 16] = t;
}
EXPORT int qmu_get_display_cursor_position(void *s, uint32_t id, uint32_t *pos)
{
    (void)s; (void)id;
    SESSION_CALL();
    *pos = 0;
    return 1;
}
#ifdef STUB_SUCC_VULKAN
EXPORT void qmu_owned_display_frame_release(void *f)
{
    if (f) __atomic_fetch_add(&stub_succ_frame_releases, 1, __ATOMIC_SEQ_CST);
}
EXPORT void qmu_vk_consume_current_frame_signal(void *vk)
{
    __atomic_fetch_add(vk == &vk_token ? &stub_succ_signal_acks : &stub_succ_foreign_acks, 1, __ATOMIC_SEQ_CST);
}
EXPORT int qmu_vk_encode_submit_owned_display_frame(void *f)
{
    (void)f;
    __atomic_fetch_add(&stub_succ_encodes, 1, __ATOMIC_SEQ_CST);
    return __atomic_load_n(&stub_succ_encode_status, __ATOMIC_SEQ_CST);
}
static int prepare(void *done, void *ctx, void **out)
{
    __atomic_store_n(&stub_succ_last_done, done, __ATOMIC_SEQ_CST);
    __atomic_store_n(&stub_succ_last_done_ctx, ctx, __ATOMIC_SEQ_CST);
    __atomic_fetch_add(&stub_succ_prepares, 1, __ATOMIC_SEQ_CST);
    *out = &frame_token;
    return 1;
}
EXPORT int qmu_vk_prepare_owned_display_frame(void *vk, void *t, void *done, void *ctx, void **out)
{
    (void)vk; (void)t;
    return prepare(done, ctx, out);
}
EXPORT int qmu_vk_prepare_owned_display_frame_port(void *vk, uint32_t port, void *t, void *done, void *ctx, void **out)
{
    (void)vk; (void)port; (void)t;
    return prepare(done, ctx, out);
}
#else
EXPORT void qmu_owned_display_frame_release(void *f) { (void)f; }
EXPORT void qmu_vk_consume_current_frame_signal(void *vk) { (void)vk; }
EXPORT int qmu_vk_encode_submit_owned_display_frame(void *f) { (void)f; return -1; }
EXPORT int qmu_vk_prepare_owned_display_frame(void *vk, void *t, void *done, void *ctx, void **out)
{
    (void)vk; (void)t; (void)done; (void)ctx;
    *out = NULL;
    return -1;
}
#endif

/* ---- the optional exports this fixture serves ---- */
#ifndef STUB_SUCC_NO_RESET
EXPORT int qmu_session_reset_for_device_reset(void *s)
{
    (void)s;
    SESSION_CALL();
    stub_succ_resets++;
    return stub_succ_reset_status;
}
#endif
/* display-ports=2: the slot exports pvg_reload_preload requires and pvg_slots_apply calls */
EXPORT int qmu_display_get_attached(void *s, uint32_t port, bool *attached)
{
    (void)s;
    SESSION_CALL();
    *attached = port < 16 && stub_succ_slot_attached[port];
    return 0;
}
EXPORT int qmu_display_attach(void *s, uint32_t port, const void *modes, uint32_t count, const void *desc)
{
    (void)s; (void)count; (void)desc;
    SESSION_CALL();
    if (stub_succ_slot_attach_fails) {
        stub_succ_slot_attach_fails--;
        return 1;
    }
    stub_succ_slot_attaches++;
    if (port < 16) {
        stub_succ_slot_attached[port] = 1;
        stub_succ_slot_width[port] = modes ? *(const uint32_t *)modes : 0;   /* qmu_display_mode.width, its first */
    }
    return 0;
}
EXPORT int qmu_display_detach(void *s, uint32_t port)
{
    (void)s;
    SESSION_CALL();
    if (port < 16) stub_succ_slot_attached[port] = 0;
    return 0;
}

/* the ordinary physical capture v2 peer pvg_negotiate_peers requires: prepare gives a receipt, install accepts it */
static void *peer_prepare(qmu_session *s, const struct qmu_ordinary_physical_handoff_v2 *h)
{
    (void)s; (void)h;
    SESSION_CALL();
    return &receipt_token;
}
static uint32_t peer_install(void *r) { (void)r; SESSION_CALL(); return QMU_ORDINARY_PHYSICAL_V2_INSTALLED; }
static bool peer_dispose(void *r) { (void)r; SESSION_CALL(); return true; }
static bool peer_destroy(void *r, qmu_session *s) { (void)r; (void)s; SESSION_CALL(); return true; }
static const struct qmu_private_ordinary_physical_capture_v2 peer = {
    .version = QMU_PRIVATE_ORDINARY_PHYSICAL_CAPTURE_V2_VERSION,
    .struct_size = sizeof(peer),
    .prepare = peer_prepare,
    .install = peer_install,
    .dispose_returned = peer_dispose,
    .destroy_returned = peer_destroy,
};
EXPORT const struct qmu_private_ordinary_physical_capture_v2 *qmu_get_private_ordinary_physical_capture_v2(void)
{
    return &peer;
}

#ifdef STUB_SUCC_INGRESS
EXPORT unsigned stub_succ_mode_lists, stub_succ_scaler_execs, stub_succ_identity_queries;
EXPORT int qmu_display_set_mode_list(void *s, uint32_t port, const void *modes, uint32_t count, const void *settings)
{
    (void)s; (void)port; (void)modes; (void)count; (void)settings;
    SESSION_CALL();
    stub_succ_mode_lists++;
    return 0;
}
EXPORT int32_t qmu_scaler_execute_v1(void *s, uint32_t src, uint32_t dst, const void *tsd, size_t tsd_size)
{
    (void)s; (void)src; (void)dst; (void)tsd; (void)tsd_size;
    SESSION_CALL();
    stub_succ_scaler_execs++;
    return 0;
}
/* the physical GPU peer, laid out as the plugin's qmu-private/qmu_physical_gpu_v1.h (version 1; that header includes
 * the QMetal API header, whose real types this fixture's void * signatures would conflict with).  The plugin refuses a
 * table whose struct_size differs, so a layout drift fails the reload this fixture is created by. */
struct stub_physical_identity {
    uint32_t version, struct_size;
    uint8_t device_uuid[16], driver_uuid[16];
    uint32_t vendor_id, device_id, driver_id, driver_version, has_pci, pci_domain, pci_bus, pci_device, pci_function;
    uint32_t device_lost;
};
struct stub_physical_gpu {
    uint32_t version, struct_size;
    int (*set_thread_selector)(const char *sel);
    int (*probe_selector)(const char *sel);
    int (*query_identity)(void *s, struct stub_physical_identity *out);
};
static int gpu_set_selector(const char *sel) { (void)sel; return 0; }
static int gpu_probe_selector(const char *sel) { (void)sel; return 0; }
static int gpu_query_identity(void *s, struct stub_physical_identity *out)
{
    (void)s;
    SESSION_CALL();
    stub_succ_identity_queries++;
    memset(out->device_uuid, 0xab, sizeof(out->device_uuid));
    out->vendor_id = 0x1002;
    out->device_id = 0x73ff;
    return 0;
}
static const struct stub_physical_gpu gpu_peer = {
    .version = 1,
    .struct_size = sizeof(gpu_peer),
    .set_thread_selector = gpu_set_selector,
    .probe_selector = gpu_probe_selector,
    .query_identity = gpu_query_identity,
};
EXPORT const struct stub_physical_gpu *qmu_get_private_physical_gpu_v1(void) { return &gpu_peer; }
/* D-REPORT-DEVLOST-BLIND (lane L176 U1b): the suspend/resume port's capability bits (QMetal qmu_suspend_state_
 * capabilities), set by the test: stub_succ_caps (bit0 flushes resources, bit1 a lost Session closes; 0 by default,
 * the bits of a library without the export) */
EXPORT int stub_succ_caps;
EXPORT uint32_t qmu_suspend_state_capabilities(void) { return (uint32_t)stub_succ_caps; }
#endif

#ifdef STUB_SUCC_SUSPEND
EXPORT int qmu_session_will_suspend(void *s)
{
    (void)s;
    SESSION_CALL();
    stub_succ_suspend_calls++;
    return stub_succ_will_suspend_status;
}
EXPORT int qmu_session_finish_suspend(void *s, void **blob, size_t *length)
{
    (void)s;
    SESSION_CALL();
    stub_succ_suspend_calls++;
    *blob = calloc(1, 16);
    *length = 16;
    return *blob ? 0 : 1;
}
EXPORT void qmu_suspend_state_free(void *blob) { free(blob); }
#ifdef STUB_SUCC_ARM_REPLAY_FAILURE
extern void uniq_vgpu_test_fail_slot_replays(unsigned n) __attribute__((weak));
#endif
EXPORT int qmu_session_will_resume(void *s, const void *blob, size_t length, uint32_t *code)
{
    (void)s; (void)blob; (void)length;
    SESSION_CALL();
    stub_succ_will_resumes++;
#ifdef STUB_SUCC_RESUME_REFUSE
#ifdef STUB_SUCC_ARM_REPLAY_FAILURE
    if (uniq_vgpu_test_fail_slot_replays) uniq_vgpu_test_fail_slot_replays(1);
#endif
    *code = 7;
    return 1;
#else
    *code = 0;
    return 0;
#endif
}
#ifdef STUB_SUCC_DID_RESUME_FAIL
EXPORT int qmu_session_did_resume(void *s) { (void)s; SESSION_CALL(); return 1; }
#else
EXPORT int qmu_session_did_resume(void *s) { (void)s; SESSION_CALL(); return 0; }
#endif
#endif
