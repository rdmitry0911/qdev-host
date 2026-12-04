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
 * r4 (ruling 20261203T131554Z item 1): will_resume_vread (willResume refuses; this instance's next producer barrier is a
 * producer that is still admitted: it reads VRAM through the registered read_vram callback before the barrier returns,
 * and logs the result), will_resume_stuck_loop (as will_resume_stuck; after the non-OK barrier a retained producer
 * thread reads VRAM and calls cursor_show(display 7), whose job runs on the core's device loop), quiesce_producers_loop
 * (the export's barrier fails the same way, with the same retained producer).
 * -DDOUBLE_W7K (item 6): finishSuspend appends the QMetal QMXT extension with one kExtDisplayAttach (tag 7) record,
 * as QMetal UD2-W7K 07e0c7e8a does; willResume reports whether it adopted the saved list, kept newer client input (a
 * qmu_display_set_mode_list on this Session before the resume) or had none (a state without tag 7).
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
#include <pthread.h>
#include <unistd.h>
#include "qmu/qmetal_unified.h"
#include "qmu/qmu_owned_display_frame.h"
#include "qmu-private/qmu_ordinary_physical_capture_v2.h"

#define EXPORT __attribute__((visibility("default")))
#define DOUBLE_BLOB "DSGP-DOUBLE-v1:root=0x1000:fifo=0x2000:protocol=6"

void qmu_double_arm_escape(void);   /* mlapi_double_throw.cpp */
static bool stuck_quiesce;           /* this instance: the next producer quiesce fails (will_resume_stuck) */
static bool throw_on_stuck;          /* ... with the producer's exception stored (will_resume_throw) */
static bool vread_at_barrier;       /* this instance: the next barrier reads VRAM first (will_resume_vread) */
static bool loop_after_stuck;       /* this instance: a retained producer after the next non-OK barrier */
static qmu_extended_callbacks saved_cb;   /* the Session's callbacks (the core's ctx and leaves) */
static bool have_cb;
static unsigned mode_lists_since_create;  /* qmu_display_set_mode_list calls on the current Session */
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
    mode_lists_since_create = 0;
    if (cb) {
        memcpy(&saved_cb, cb, sizeof(saved_cb));
        have_cb = true;
    }
    dlog(QMU_LOG_INFO, "libmlapi built DOUBLE marker=mlapi-double session=%u", sessions_made);
    return (qmu_session *)&session_obj;
}
EXPORT void qmu_destroy(qmu_session *s)
{
    sessions_live--;
    dlog(QMU_LOG_INFO, "double: session destroyed (live %d)", sessions_live);
}
EXPORT void qmu_set_debug_level(qmu_session *s, int level) {}
EXPORT void qmu_log_set_callback(qmu_log_callback_fn cb, void *ctx)
{
    log_cb = cb;
    log_ctx = ctx;
    /* Boot installs the callback after create_extended; emit only once it is
     * installed. Significant text is beyond the shim's bounded record size. */
    if (cb && getenv("UVG_W6_HEALTH_LONG")) {
        char prefix[4097];
        memset(prefix, 'x', sizeof(prefix) - 1);
        prefix[sizeof(prefix) - 1] = '\0';
        dlog(QMU_LOG_INFO, "%s gpuRestart", prefix);
        dlog(QMU_LOG_ERROR, "%s GPU_HANG", prefix);
        dlog(QMU_LOG_INFO, "%s libmlapi built HEALTH-LONG", prefix);
    }
    if (cb && getenv("UVG_W6_HEALTH_LIMIT")) {
        char kept[16401], beyond[16401];
        memset(kept, 'x', sizeof(kept) - 1);
        memset(beyond, 'x', sizeof(beyond) - 1);
        kept[sizeof(kept) - 1] = beyond[sizeof(beyond) - 1] = '\0';
        memcpy(kept + 16360, "gpuRestart", 10);
        memcpy(beyond + 16390, "GPU_HANG", 8);
        dlog(QMU_LOG_INFO, "%s", kept);
        dlog(QMU_LOG_ERROR, "%s", beyond);
    }
}
EXPORT const char *qmu_log_category_name(qmu_log_category c) { return "GENERAL"; }
EXPORT const char *qmu_log_level_name(qmu_log_level l) { return l == QMU_LOG_ERROR ? "ERROR" : "INFO"; }
EXPORT uint64_t qmu_mmio_read(qmu_session *s, uint32_t offset, unsigned size) { return 0xD0B1E000u | offset; }
EXPORT void qmu_mmio_write(qmu_session *s, uint32_t offset, uint64_t value, unsigned size) {}
/* a producer the barrier has not yet seen to its end: one VRAM read through the core's callback */
static int producer_read_vram(void)
{
    uint8_t b[16];

    return have_cb && saved_cb.read_vram ? saved_cb.read_vram(saved_cb.user_ctx, 0, b, sizeof(b)) : -99;
}

/* a producer the non-OK barrier left running: it still reads VRAM and submits a device-loop job (cursor_show) */
static void *retained_producer(void *arg)
{
    int rc;

    (void)arg;
    usleep(300 * 1000);
    rc = producer_read_vram();
    dlog(QMU_LOG_INFO, "double: retained producer read_vram rc=%d", rc);
    if (have_cb && saved_cb.cursor_show) {
        saved_cb.cursor_show(saved_cb.user_ctx, 7, 1);
    }
    dlog(QMU_LOG_INFO, "double: retained producer submitted cursor_show display 7");
    return NULL;
}

static void spawn_retained_producer(void)
{
    pthread_t t;

    if (pthread_create(&t, NULL, retained_producer, NULL) == 0) {
        pthread_detach(t);
    }
}

EXPORT qmu_status qmu_session_quiesce_host_callback_producers_deferred(qmu_session *s)
{
    if (vread_at_barrier) {
        vread_at_barrier = false;
        dlog(QMU_LOG_INFO, "double: producer read_vram at the barrier rc=%d", producer_read_vram());
    }
    if (fault("quiesce_producers_loop")) {
        dlog(QMU_LOG_INFO, "double: FAULT quiesce_producers_loop");
        spawn_retained_producer();
        return QMU_ERROR;
    }
    if (stuck_quiesce || fault("quiesce_producers")) {
        stuck_quiesce = false;
        if (loop_after_stuck) {
            loop_after_stuck = false;
            spawn_retained_producer();
        }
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
    mode_lists_since_create++;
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
    if (fault("emit_qmu_error")) dlog(QMU_LOG_ERROR, "double: test error");
    dlog(QMU_LOG_INFO, "double: willSuspend");
    return QMU_OK;
}
#ifdef DOUBLE_W7K
/* QMetal 07e0c7e8a src/unified/qmu_suspend_state.cpp crc32_ieee / ext_append: the QMXT extension after the state */
static uint32_t crc32_ieee(const uint8_t *p, size_t n)
{
    uint32_t c = 0xffffffffu;

    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int k = 0; k < 8; ++k) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
#define EXT_TAG7_PAYLOAD 12u     /* a stand-in for the format-2 record: the double only needs its framing */
#endif

EXPORT qmu_status qmu_session_finish_suspend(qmu_session *s, void **blob, size_t *len)
{
    size_t base = sizeof(DOUBLE_BLOB);

    if (fault("finish_suspend")) {
        *blob = NULL;
        *len = 0;
        dlog(QMU_LOG_INFO, "double: FAULT finish_suspend");
        return QMU_ERROR;
    }
#ifdef DOUBLE_W7K
    {
        /* records { tag 7, len 12, payload, pad to 8 } + footer { 'QMXT', 1, records_bytes, crc32(records) } */
        const uint32_t rec = 8 + ((EXT_TAG7_PAYLOAD + 7) & ~7u);
        uint8_t *b;

        *len = base + rec + 16;
        b = calloc(1, *len);
        memcpy(b, DOUBLE_BLOB, base);
        put32(b + base, 7);
        put32(b + base + 4, EXT_TAG7_PAYLOAD);
        memcpy(b + base + 8, "W7K-LIST-v2\0", EXT_TAG7_PAYLOAD);
        put32(b + base + rec, 0x54584d51u);
        put32(b + base + rec + 4, 1);
        put32(b + base + rec + 8, rec);
        put32(b + base + rec + 12, crc32_ieee(b + base, rec));
        *blob = b;
    }
#else
    *len = base;
    *blob = malloc(*len);
    memcpy(*blob, DOUBLE_BLOB, *len);
#endif
    dlog(QMU_LOG_INFO, "double: finishSuspend %zu bytes", *len);
    return QMU_OK;
}
EXPORT qmu_status qmu_session_will_resume(qmu_session *s, const void *blob, size_t len, uint32_t *code)
{
    const size_t base = sizeof(DOUBLE_BLOB);

    /* A successor refusal arms an independent failure of the rollback
     * creation or resume. Test-only double, not a QMetal behavior claim. */
    if (fault("will_resume_then_create_fail") || fault("will_resume_twice")) {
        const char *dir = getenv("UVG_TEST_FAULT_DIR");
        char path[512];
        FILE *f;
        bool create_fail = false;

        /* The first marker is gone; the other marker, if any, is irrelevant.
         * Select rollback creation by an additional explicit selector. */
        if (fault("rollback_create_selector")) create_fail = true;
        snprintf(path, sizeof(path), "%s/%s", dir, create_fail ? "create_session" : "will_resume");
        f = fopen(path, "w");
        if (f) fclose(f);
        *code = 9;
        dlog(QMU_LOG_INFO, "double: FAULT successor resume; armed rollback %s", create_fail ? "create" : "resume");
        return QMU_INVALID_ARGUMENT;
    }
    if (fault("will_resume_vread")) {
        *code = 9;
        vread_at_barrier = true;
        dlog(QMU_LOG_INFO, "double: FAULT will_resume_vread");
        return QMU_INVALID_ARGUMENT;
    }
    if (fault("will_resume_stuck_loop")) {
        *code = 9;
        stuck_quiesce = true;
        loop_after_stuck = true;
        dlog(QMU_LOG_INFO, "double: FAULT will_resume_stuck_loop");
        return QMU_INVALID_ARGUMENT;
    }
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
    if (len < base || memcmp(blob, DOUBLE_BLOB, base)) {
        *code = 7;
        dlog(QMU_LOG_ERROR, "double: willResume refused a %zu-byte state", len);
        return QMU_INVALID_ARGUMENT;
    }
#ifdef DOUBLE_W7K
    if (len > base) {
        const uint8_t *b = blob, *f = b + len - 16;
        uint32_t rb = len >= base + 16 ? get32(f + 8) : 0;

        if (len < base + 16 || get32(f) != 0x54584d51u || get32(f + 4) != 1 || rb != len - base - 16 ||
            crc32_ieee(f - rb, rb) != get32(f + 12) || rb < 8 || get32(b + base) != 7) {
            *code = 7;
            dlog(QMU_LOG_ERROR, "double: willResume refused a damaged QMXT extension (%zu bytes)", len);
            return QMU_INVALID_ARGUMENT;
        }
        /* QMetal 07e0c7e8a: a client list installed on this Session before the resume is newer client input */
        if (mode_lists_since_create) {
            dlog(QMU_LOG_INFO, "double: willResume keeps the newer client list (%u installed before the resume): the "
                 "saved display list is not adopted", mode_lists_since_create);
        } else {
            dlog(QMU_LOG_INFO, "double: willResume restores the saved display list (tag 7)");
        }
    } else {
        dlog(QMU_LOG_INFO, "double: willResume: no saved display list (a state without tag 7)");
    }
#endif
    /* an older library ignores the bytes after its state (QMetal qmu_suspend_state.h: the QMXT extension) */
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
