/*
 * mlapi_double.c - TEST ONLY: a libmlapi double (SONAME libmlapi.so) for the tier-1 T-HA-OUT test of the PRODUCTION
 * uniq-vgpu core (shim_core_test.c, UD-1 W6a).  No Vulkan, no GPU, no guest protocol: it exports the symbols the
 * core binds (pvg_qmu_vt_bind: the 26 mandatory ones, the ordinary-physical capture peer, the PGDevice suspend/resume
 * API, qmu_library_retire), creates an opaque Session, admits host work by calling the function, serves BAR0 reads as
 * 0xD0B1E000 | offset and produces a fixed DSGP-like blob on finishSuspend that willResume checks byte for byte.  It
 * logs through the registered log callback, so its lines reach the core's banner tap and the host log.  A boundary
 * double: never evidence of QMetal behaviour.
 *
 * One-shot faults (W6 rework, T-HA-RB / T-HA-OUT): with UVG_TEST_FAULT_DIR set, a file named after a fault point in
 * that directory makes the next call at that point fail, and is removed: finish_suspend (finishSuspend fails after
 * willSuspend accepted), quiesce_producers (the host-callback producers do not quiesce: QMU_ERROR, no exception),
 * quiesce_throw (QMU_ERROR and the stored exception: qmu_session_rethrow_quiesce, mlapi_double_throw.cpp, throws it),
 * will_resume (willResume refuses the state), will_resume_stuck (willResume refuses and this instance's next producer
 * quiesce fails), will_resume_throw (the same with the producer's exception stored), create_session (qmu_create_extended returns NULL), mode_list (qmu_display_set_mode_list fails).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "qmu/qmetal_unified.h"
#include "qmu/qmu_owned_display_frame.h"
#include "qmu-private/qmu_ordinary_physical_capture_v2.h"

#define EXPORT __attribute__((visibility("default")))
#define DOUBLE_BLOB "DSGP-DOUBLE-v1:root=0x1000:fifo=0x2000:protocol=6"

void qmu_double_arm_escape(void);   /* mlapi_double_throw.cpp */
static bool stuck_quiesce;           /* this instance: the next producer quiesce fails (will_resume_stuck) */
static bool throw_on_stuck;          /* ... with the producer's exception stored (will_resume_throw) */
static qmu_log_callback_fn log_cb;
static void *log_ctx;
static int sessions_live;
static unsigned sessions_made;
static struct { int dummy; } session_obj, work_obj, vk_obj, target_obj;
static int receipt_obj;

static bool fault(const char *point)
{
    const char *dir = getenv("UVG_TEST_FAULT_DIR");
    char path[512];

    if (!dir) {
        return false;
    }
    snprintf(path, sizeof(path), "%s/%s", dir, point);
    return unlink(path) == 0;
}

static void dlog(qmu_log_level level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void dlog(qmu_log_level level, const char *fmt, ...)
{
    va_list ap;

    if (!log_cb) {
        return;
    }
    va_start(ap, fmt);
    log_cb(log_ctx, level, QMU_LOG_CAT_GENERAL, __FILE__, 0, "double", fmt, ap);
    va_end(ap);
}

EXPORT qmu_session *qmu_create_extended(const qmu_extended_config *cfg, const qmu_extended_callbacks *cb)
{
    if (fault("create_session")) {
        dlog(QMU_LOG_INFO, "double: FAULT create_session");
        return NULL;
    }
    sessions_live++;
    sessions_made++;
    dlog(QMU_LOG_INFO, "libmlapi built DOUBLE marker=mlapi-double session=%u", sessions_made);
    return (qmu_session *)&session_obj;
}
EXPORT void qmu_destroy(qmu_session *s)
{
    sessions_live--;
    dlog(QMU_LOG_INFO, "double: session destroyed (live %d)", sessions_live);
}
EXPORT void qmu_set_debug_level(qmu_session *s, int level) {}
EXPORT void qmu_log_set_callback(qmu_log_callback_fn cb, void *ctx) { log_cb = cb; log_ctx = ctx; }
EXPORT const char *qmu_log_category_name(qmu_log_category c) { return "GENERAL"; }
EXPORT const char *qmu_log_level_name(qmu_log_level l) { return l == QMU_LOG_ERROR ? "ERROR" : "INFO"; }
EXPORT uint64_t qmu_mmio_read(qmu_session *s, uint32_t offset, unsigned size) { return 0xD0B1E000u | offset; }
EXPORT void qmu_mmio_write(qmu_session *s, uint32_t offset, uint64_t value, unsigned size) {}
EXPORT qmu_status qmu_session_quiesce_host_callback_producers_deferred(qmu_session *s)
{
    if (stuck_quiesce || fault("quiesce_producers")) {
        stuck_quiesce = false;
        if (throw_on_stuck) {
            throw_on_stuck = false;
            qmu_double_arm_escape();
        }
        dlog(QMU_LOG_INFO, "double: FAULT quiesce_producers");
        return QMU_ERROR;
    }
    if (fault("quiesce_throw")) {
        dlog(QMU_LOG_INFO, "double: FAULT quiesce_throw (exception stored)");
        qmu_double_arm_escape();
        return QMU_ERROR;
    }
    return QMU_OK;
}
EXPORT qmu_status qmu_session_finish_retirement_for_exit(qmu_session *s) { return QMU_OK; }
EXPORT struct qmu_vulkan_ctx *qmu_session_get_vulkan(qmu_session *s) { return (struct qmu_vulkan_ctx *)&vk_obj; }
EXPORT qmu_session_work *qmu_session_acquire_host_work(qmu_session *s)
{
    return sessions_live > 0 ? (qmu_session_work *)&work_obj : NULL;
}
EXPORT qmu_session_work *qmu_session_current_host_work(qmu_session *s) { return (qmu_session_work *)&work_obj; }
EXPORT void qmu_session_invoke_host_work(qmu_session_work *w, void (*fn)(void *), void *ctx) { fn(ctx); }
EXPORT void qmu_session_release_host_work(qmu_session_work *w) {}
EXPORT qmu_session_work *qmu_session_retain_host_work(qmu_session_work *w) { return w; }
EXPORT qmu_status qmu_iosfc_present_tick(qmu_session *s) { return QMU_OK; }
EXPORT qmu_status qmu_display_copy_selected_current_target(qmu_owned_display_frame *f, qmu_display_target *t,
                                                           void *px, uint32_t w, uint32_t h, uint32_t stride,
                                                           qmu_render_frame_completion *out)
{
    return QMU_NOT_SUPPORTED;
}
EXPORT qmu_status qmu_display_publish_mode_target(struct qmu_vulkan_ctx *vk, uint32_t width, uint32_t height,
                                                  qmu_display_target **out)
{
    *out = (qmu_display_target *)&target_obj;
    return QMU_OK;
}
EXPORT void qmu_display_target_release(qmu_display_target *t) {}
EXPORT qmu_status qmu_get_display_cursor_position(qmu_session *s, uint32_t id, uint32_t *packed)
{
    *packed = 0;
    return QMU_OK;
}
EXPORT void qmu_owned_display_frame_release(qmu_owned_display_frame *f) {}
EXPORT void qmu_vk_consume_current_frame_signal(struct qmu_vulkan_ctx *vk) {}
EXPORT int qmu_vk_encode_submit_owned_display_frame(qmu_owned_display_frame *f) { return -1; }
EXPORT int qmu_vk_prepare_owned_display_frame(struct qmu_vulkan_ctx *vk, qmu_display_target *t, qmu_owned_display_done done, void *ctx,
                                              qmu_owned_display_frame **out)
{
    *out = NULL;
    return -1;
}
EXPORT qmu_status qmu_session_reset_for_device_reset(qmu_session *s) { return QMU_OK; }
#ifdef DOUBLE_W7K
/* -DDOUBLE_W7K (test-mlapi-w7k/): a libmlapi whose suspend state carries the client's display list (QMetal UD2-W7K
 * kExtDisplayAttach): the export the core looks for */
EXPORT qmu_status qmu_display_attach(qmu_session *s, uint32_t port, const qmu_display_mode *modes, uint32_t count,
                                     const void *desc)
{
    dlog(QMU_LOG_INFO, "double: display attach port %u, %u modes", port, count);
    return QMU_OK;
}
#endif

/* the display mode list a ui_info installs (accepted, logged: display state for the T-HA-OUT round trip) */
EXPORT qmu_status qmu_display_set_mode_list(qmu_session *s, uint32_t port, const qmu_display_mode *modes, uint32_t count,
                                            const qmu_display_settings *settings)
{
    if (fault("mode_list")) {
        dlog(QMU_LOG_INFO, "double: FAULT mode_list");
        return QMU_ERROR;
    }
    dlog(QMU_LOG_INFO, "double: mode list %u entr%s, first %ux%u", count, count == 1 ? "y" : "ies",
         count ? modes[0].width : 0, count ? modes[0].height : 0);
    return QMU_OK;
}

/* the ordinary-physical capture peer the core negotiates before it creates a Session */
static void *peer_prepare(qmu_session *s, const struct qmu_ordinary_physical_handoff_v2 *h) { return &receipt_obj; }
static uint32_t peer_install(void *receipt) { return QMU_ORDINARY_PHYSICAL_V2_INSTALLED; }
static bool peer_dispose(void *receipt) { return true; }
static bool peer_destroy(void *receipt, qmu_session *s) { qmu_destroy(s); return true; }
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

/* PGDevice suspend/resume (shape of QMetal's qmu_suspend API) */
EXPORT qmu_status qmu_session_will_suspend(qmu_session *s)
{
    dlog(QMU_LOG_INFO, "double: willSuspend");
    return QMU_OK;
}
EXPORT qmu_status qmu_session_finish_suspend(qmu_session *s, void **blob, size_t *len)
{
    if (fault("finish_suspend")) {
        *blob = NULL;
        *len = 0;
        dlog(QMU_LOG_INFO, "double: FAULT finish_suspend");
        return QMU_ERROR;
    }
    *len = sizeof(DOUBLE_BLOB);
    *blob = malloc(*len);
    memcpy(*blob, DOUBLE_BLOB, *len);
    dlog(QMU_LOG_INFO, "double: finishSuspend %zu bytes", *len);
    return QMU_OK;
}
EXPORT qmu_status qmu_session_will_resume(qmu_session *s, const void *blob, size_t len, uint32_t *code)
{
    if (fault("will_resume_throw")) {
        *code = 9;
        stuck_quiesce = true;
        throw_on_stuck = true;
        dlog(QMU_LOG_INFO, "double: FAULT will_resume_throw");
        return QMU_INVALID_ARGUMENT;
    }
    if (fault("will_resume_stuck")) {
        *code = 9;
        stuck_quiesce = true;
        dlog(QMU_LOG_INFO, "double: FAULT will_resume_stuck");
        return QMU_INVALID_ARGUMENT;
    }
    if (fault("will_resume")) {
        *code = 9;
        dlog(QMU_LOG_INFO, "double: FAULT will_resume");
        return QMU_INVALID_ARGUMENT;
    }
    if (len != sizeof(DOUBLE_BLOB) || memcmp(blob, DOUBLE_BLOB, len)) {
        *code = 7;
        dlog(QMU_LOG_ERROR, "double: willResume refused a %zu-byte state", len);
        return QMU_INVALID_ARGUMENT;
    }
    dlog(QMU_LOG_INFO, "double: willResume adopted the %zu-byte state", len);
    return QMU_OK;
}
EXPORT qmu_status qmu_session_did_resume(qmu_session *s)
{
    dlog(QMU_LOG_INFO, "double: didResume");
    return QMU_OK;
}
EXPORT qmu_status qmu_suspend_state_validate(const void *blob, size_t len, uint32_t *code) { return QMU_OK; }
EXPORT void qmu_suspend_state_free(void *blob) { free(blob); }
EXPORT uint32_t qmu_suspend_state_capabilities(void) { return 1u; }
EXPORT qmu_status qmu_library_retire(void) { return sessions_live == 0 ? QMU_OK : QMU_INVALID_ARGUMENT; }
