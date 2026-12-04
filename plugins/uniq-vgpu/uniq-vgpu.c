/*
 * uniq-vgpu plugin for qdev-host: Apple ParavirtualizedGraphics (PVG) PCI
 * personality 106b:eeee (class 03.80), optionally 106b:eee1, served to a
 * stock QEMU through vfio-user-pci. Port of the apple-gfx-ml device of the
 * uniq-vgpu QEMU fork (hw/display/apple-gfx-ml.c at c43589029b) without its
 * env-gated guest-scheduler diagnostics (vCPU state, breakpoints).
 *
 *   PCI   106b:eeee rev 0, no subsystem IDs, class 03.80, PCIe config space,
 *         one capability: MSI, 1 vector, 64-bit, no per-vector mask; no INTx
 *   BAR0  16 KiB MMIO, 32-bit non-prefetchable, every access trapped and
 *         served by QMetal's qmu_mmio_read/qmu_mmio_write (4-byte units)
 *   ROM   none here: the client loads it (vfio-user-pci,romfile=...)
 *
 * Device rendering, FIFOs and guest protocol live in QMetal (libmlapi.so,
 * qmu_create_extended). The plugin provides QMetal's host callbacks over the
 * host's DMA regions, raises MSI through qdp_host_ops, and presents the
 * display through a triple-buffered memfd scanout with plugin damage.
 *
 * Plugin args (comma separated; the fork's property names are accepted):
 *   xres=1920,yres=1080           primary mode (mode 0)
 *   vram_size_mb=256 (vram=)      internal VRAM size (not a BAR); default 512
 *   debug=0                       QMetal debug level
 *   vsync=on, direct_scanout=off  passed to QMetal
 *   spirv_cache_dir=PATH          SPIR-V / VkPipelineCache directory
 *   device-id=0xeee1 (x-pci-device-id=), vendor-id= (x-pci-vendor-id=)
 *   fw-vendor-id=,fw-device-id=   firmware-phase identity (both or neither):
 *                                 config space carries these ids from setup
 *                                 and after every device/FLR reset until the
 *                                 first BAR0 access, then vendor-id/device-id.
 *                                 For a stock option ROM whose UEFI driver
 *                                 checks the ids (Apple's AppleParavirtEFI
 *                                 Supported(): one PciIo->Pci.Read of offset 0,
 *                                 106b:eeee) while the OS sees the device ids;
 *                                 that driver's Start() makes the first BAR0
 *                                 access and reads no ids after it.
 *   log=stderr|host               device log sink (default stderr, the device's
 *                                 "[uniq-vgpu-ml]" lines)
 *   exit-on-disconnect=on         after the client is gone: stop the device
 *                                 and exit the process (default on)
 *   display-modes=follow          follow: a UI size request (qdp v3 ui_info:
 *                                 Display1 SetUIInfo, control "uiinfo") makes
 *                                 the guest's mode list that one size; fixed:
 *                                 requests are refused. Without a request the
 *                                 list stays xres x yres, 1440x1080, 1280x1024.
 *   display-ppi=N                 the display's density in pixels per inch, a
 *                                 whole number >= 1 (VZMacGraphicsDisplay-
 *                                 Configuration pixelsPerInch). Given, the
 *                                 guest sees a physical size of the preferred
 *                                 mode's pixels at N, converted as VZ does
 *                                 (each side (float)px / ((float)N / 25.46f)
 *                                 mm, unrounded), on the configured list and
 *                                 on a UI request without mm. Not given (default): the
 *                                 size stays QMetal's 400 x 300 mm (reference
 *                                 QEMU apple-gfx.m) and a UI request without
 *                                 mm gets 4.8 px/mm. An arm64 guest takes its
 *                                 native mode from the size's aspect ratio
 *                                 (D-ARM64-DISPLAY-PHYSICAL-SIZE).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvg.h"
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/udmabuf.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include "qmu/pvg_regs.h"
#include "pvg_backing.h"
#include "pvg-display-size.h"
#include "pci_caps/msi.h"
#include "uvg-record.h"
#include "uvg-elf.h"

static char *pvg_handle_path(void *h, const char *sym);

#ifdef UVG_CORE_TEST_EXTRA_TAG
/* TEST ONLY (the -extra test build): one-shot fault points of the outgoing half (W6 rework).  With UVG_TEST_FAULT_DIR
 * set, a file named after the point makes the next pass through it fail, and is removed: record_write (the record writer
 * fails once), record_write_all (every record write of that export fails), short_config (CONFIG lacks its last v1 field),
 * dup_tag (CURSOR is written twice), no_counters (COUNTERS is not written), bad_front (SCANOUT names front slot ==
 * nslots), bad_irq_index (IRQ names trigger index 99), bad_ui (DISPLAY: an accepted ui_info of 0x0), rel_lib
 * (QMU_INSTANCE names a relative library path), blob_alloc (the copy of the Session state fails), render_start2 (the
 * second render thread does not start), replay_region (a guest RAM region of the replay cannot be mapped),
 * bad_held (SCANOUT names held slot == nslots), bad_map_len (the VRAM map is handed over at half its size),
 * resume_refuse (the creator refuses the Session state before resuming
 * it: tier-2 T-HA-RB-GPU on a real libmlapi).
 * r4 (ruling 20261203T131554Z): image_pin (the boot finds no mapped image of its libmlapi), image_dup (the export cannot
 * reserve the rollback image descriptor); writer faults outside the v1 domain: wide_stride (SCANOUT 1024x8 stride 2^61:
 * stride x height wraps), wide_offset (SCANOUT slots of 2 GiB, the memfd grown to hold them: a front offset past 32
 * bits), wide_ui (an accepted ui_info width 2^32 + 1280), wide_fb (DISPLAY stride 2^32 + 7680), bad_bool (IRQ pending
 * 2), wide_cursor (CURSOR x 2^40), footer_flags (footer flags 1), entry_pad (a nonzero padding byte, CRC recomputed),
 * with_cursor (a 2x2 cursor image); allocation exhaustion (the request is made unsatisfiable, SIZE_MAX / 2):
 * probe_state_alloc / state_alloc (the device state at probe / at create), cursor_alloc (the cursor image import),
 * path_alloc (the libmlapi path at create), region_alloc / live_alloc / table_alloc (the strict DMA replay's region,
 * live registry and table), nested_blob_alloc (the libmlapi reload's copy of the Session state). */
static bool pvg_test_fault(const char *point)
{
    const char *dir = getenv("UVG_TEST_FAULT_DIR");
    char path[512];

    if (!dir) {
        return false;
    }
    g_snprintf(path, sizeof(path), "%s/%s", dir, point);
    return unlink(path) == 0;
}
#define PVG_TEST_FAULT(point) pvg_test_fault(point)
bool pvg_test_fault_point(const char *point)
{
    return pvg_test_fault(point);
}
#else
#define PVG_TEST_FAULT(point) false
bool pvg_test_fault_point(const char *point)
{
    (void)point;
    return false;
}
#endif
/* an allocation request made unsatisfiable at a fault point (the test build's resource exhaustion) */
#define PVG_TEST_ALLOC(point, n) (PVG_TEST_FAULT(point) ? (SIZE_MAX >> 1) : (size_t)(n))

/* tentative definitions (UD1-W6; defined with the core ops below): the states kept for their stuck producers and
 * whether this core copy must stay mapped */
static PvgState *pvg_stuck_states;
static bool pvg_module_residue;

/* qmu_vk_consume_current_frame_signal is forward-declared in pvg.h (QMetal's
 * qmu_vulkan.h is C++).  The private peers (qmu_get_private_*) and the optional
 * qmu_display_set_mode_list (newer than the first qdev package's QMetal; absent
 * -> a UI size request is refused and everything else works) used to be
 * `#pragma weak` imports; they are now resolved by dlsym in pvg_qmu_vt_bind and
 * stored NULL when the instance does not export them, so the NULL-tests at the
 * call sites route through the vtable instead (and follow a reload). */

#define UNIQ_VGPU_ML_VENDOR_ID          0x106b
#define UNIQ_VGPU_ML_DEVICE_ID          0xeeee
#define UNIQ_VGPU_ML_MMIO_SIZE          (16 * 1024)
#define UNIQ_VGPU_ML_DEFAULT_VRAM_MB    512

/* Log throttling: first N events, then every Mth (fork values) */
#define AGFX_LOG_INITIAL_COUNT  10
#define AGFX_LOG_INTERVAL       60
#define AGFX_LOG_QUEUE_LIMIT    8192
#define AGFX_DISPLAY_FRAME_INTERVAL_MS  100  /* ~10Hz, matches reference */
#define AGFX_QUIT_STOP_LIMIT_MS 20000
#define AGFX_QUIT_NOTICE_LIMIT_MS 1000
#define PIXMAN_x8r8g8b8 0x20020888u
/* The back buffer must coexist with a front and a distinct held buffer. */
#define PVG_SCANOUT_MIN_SLOTS 3
#define PVG_SCANOUT_SLOTS PVG_SCANOUT_MIN_SLOTS

/* The live device of this core copy (one device per process).  libvfio-user's callbacks reach the core through the
 * shim's trampolines with the device as priv (UD-1 H-A); g only guards against a second device. */
static PvgState *g;

static bool pvg_diag_mmio_roundtrip;
static bool pvg_diag_mmio_all;

/* ============================================================ backend vtable
 * The active qmu_* vtable the call-site macros (pvg.h) read.  One device per
 * process, so a single global pointer; it is bound to the base libmlapi at
 * setup and re-bound to the dlmopen target by pvg_backend_reload(). */
const struct pvg_qmu_vt *pvg_qvt;

bool pvg_qmu_vt_bind(struct pvg_qmu_vt *vt, void *handle, long lmid, const char **err)
{
    /* Mandatory symbols: a miss means a wrong/incompatible libmlapi -> fail. */
    struct { const char *name; void **slot; } m[] = {
        { "qmu_create_extended",                                   (void **)&vt->create_extended },
        { "qmu_destroy",                                           (void **)&vt->destroy },
        { "qmu_set_debug_level",                                   (void **)&vt->set_debug_level },
        { "qmu_log_set_callback",                                  (void **)&vt->log_set_callback },
        { "qmu_log_category_name",                                 (void **)&vt->log_category_name },
        { "qmu_log_level_name",                                    (void **)&vt->log_level_name },
        { "qmu_mmio_read",                                         (void **)&vt->mmio_read },
        { "qmu_mmio_write",                                        (void **)&vt->mmio_write },
        { "qmu_session_quiesce_host_callback_producers_deferred",  (void **)&vt->session_quiesce_host_callback_producers_deferred },
        { "qmu_session_rethrow_quiesce",                           (void **)&vt->session_rethrow_quiesce },
        { "qmu_session_finish_retirement_for_exit",               (void **)&vt->session_finish_retirement_for_exit },
        { "qmu_session_get_vulkan",                               (void **)&vt->session_get_vulkan },
        { "qmu_session_acquire_host_work",                        (void **)&vt->session_acquire_host_work },
        { "qmu_session_current_host_work",                        (void **)&vt->session_current_host_work },
        { "qmu_session_invoke_host_work",                         (void **)&vt->session_invoke_host_work },
        { "qmu_session_release_host_work",                        (void **)&vt->session_release_host_work },
        { "qmu_session_retain_host_work",                         (void **)&vt->session_retain_host_work },
        { "qmu_iosfc_present_tick",                              (void **)&vt->iosfc_present_tick },
        { "qmu_display_copy_selected_current_target",           (void **)&vt->display_copy_selected_current_target },
        { "qmu_display_publish_mode_target",                    (void **)&vt->display_publish_mode_target },
        { "qmu_display_target_release",                         (void **)&vt->display_target_release },
        { "qmu_get_display_cursor_position",                    (void **)&vt->get_display_cursor_position },
        { "qmu_owned_display_frame_release",                    (void **)&vt->owned_display_frame_release },
        { "qmu_vk_consume_current_frame_signal",                (void **)&vt->vk_consume_current_frame_signal },
        { "qmu_vk_encode_submit_owned_display_frame",           (void **)&vt->vk_encode_submit_owned_display_frame },
        { "qmu_vk_prepare_owned_display_frame",                 (void **)&vt->vk_prepare_owned_display_frame },
    };
    /* Optional private peers: absent on older builds -> stored NULL. */
    struct { const char *name; void **slot; } o[] = {
        { "qmu_get_private_mapped_transport_v1",              (void **)&vt->get_private_mapped_transport_v1 },
        { "qmu_get_private_guest_ram_region_v1",              (void **)&vt->get_private_guest_ram_region_v1 },
        { "qmu_get_private_ordinary_physical_capture_v2",     (void **)&vt->get_private_ordinary_physical_capture_v2 },
        { "qmu_get_private_ordinary_physical_comparison_v1",  (void **)&vt->get_private_ordinary_physical_comparison_v1 },
        { "qmu_get_private_ordinary_task_memory_v1",          (void **)&vt->get_private_ordinary_task_memory_v1 },
        { "qmu_display_set_mode_list",                        (void **)&vt->display_set_mode_list },
        { "qmu_session_reset_for_device_reset",               (void **)&vt->session_reset_for_device_reset },
        { "qmu_display_frame_attach_destination",             (void **)&vt->display_frame_attach_destination },
        { "qmu_display_frame_attach_destination_fd",          (void **)&vt->display_frame_attach_destination_fd },
        { "qmu_display_forget_destinations",                  (void **)&vt->display_forget_destinations },
        { "qmu_session_will_suspend",                         (void **)&vt->session_will_suspend },
        { "qmu_session_finish_suspend",                       (void **)&vt->session_finish_suspend },
        { "qmu_session_will_resume",                          (void **)&vt->session_will_resume },
        { "qmu_session_did_resume",                           (void **)&vt->session_did_resume },
        { "qmu_suspend_state_validate",                       (void **)&vt->suspend_state_validate },
        { "qmu_suspend_state_free",                           (void **)&vt->suspend_state_free },
        { "qmu_suspend_state_capabilities",                   (void **)&vt->suspend_state_capabilities },
        { "qmu_library_retire",                               (void **)&vt->library_retire },
    };

    (void)dlerror();
    for (size_t i = 0; i < G_N_ELEMENTS(m); i++) {
        *m[i].slot = dlsym(handle, m[i].name);
        if (!*m[i].slot) {
            if (err) { *err = m[i].name; }
            return false;
        }
    }
    for (size_t i = 0; i < G_N_ELEMENTS(o); i++) {
        *o[i].slot = dlsym(handle, o[i].name);   /* NULL ok */
    }
    vt->handle = handle;
    vt->lmid = lmid;
    return true;
}

static int64_t pvg_now_us(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static bool pvg_log_should_emit(uint64_t *counter)
{
    uint64_t value = ++(*counter);

    return value <= AGFX_LOG_INITIAL_COUNT || (value % AGFX_LOG_INTERVAL) == 0;
}

/* =========================================================== logging
 * Fork: agfx-log writer thread; hot paths enqueue formatted lines and one
 * thread writes them (to stderr, the fork's qemu_log sink). */
struct PvgLogEntry {
    PvgLogEntry *next;
    char *text;
};

/* A shim loads every core as its own image. Copy the service endpoint rather
 * than retaining the sized services tail: its cookie is process-lifetime in
 * the shim, including when a core is retained after its service window. */
static struct {
    void (*enqueue)(void *, unsigned, int, const char *);
    void (*select_sink)(void *, unsigned);
    void *cookie;
    uint64_t messages;
    unsigned sink;
    bool bound;
} pvg_log_context;

static void pvg_log_bind(const uvg_shim_services *svc)
{
    const uvg_log_queue_v1 *q = NULL;
    if (pvg_log_context.bound) return;
    if (svc->abi_minor >= UVG_SHIM_ABI_MINOR_LOG_QUEUE &&
        svc->size >= offsetof(uvg_shim_services, log_queue) + sizeof(svc->log_queue))
        q = svc->log_queue;
    if (q && q->size >= sizeof(*q) && q->version == UVG_LOG_QUEUE_V1 && q->cookie && q->enqueue && q->select_sink) {
        pvg_log_context.cookie = q->cookie;
        pvg_log_context.enqueue = q->enqueue;
        pvg_log_context.select_sink = q->select_sink;
        pvg_log_context.select_sink(pvg_log_context.cookie, UVG_LOG_STDERR);
    } else {
        __atomic_add_fetch(&pvg_log_context.messages, 1, __ATOMIC_RELAXED);
        fprintf(stderr, "legacy-log: shim lacks log queue\n");
    }
    pvg_log_context.bound = true;
}

static int pvg_log_level(const char *text)
{
    return text && strstr(text, "[ERROR]") ? 0 : text && strstr(text, "[WARN]") ? 1 : 2;
}

static void pvg_log_queue(PvgState *s, int level, const char *text)
{
    unsigned sink = s ? (s->log_to_host ? UVG_LOG_HOST : UVG_LOG_STDERR) :
                         __atomic_load_n(&pvg_log_context.sink, __ATOMIC_RELAXED);
    pvg_log_context.enqueue(pvg_log_context.cookie, sink, level, text);
}

static bool pvg_host_open(PvgState *s)
{
    return s && pvg_atomic_read(&s->host_open);
}

static void pvg_log_sink(PvgState *s, const char *text)
{
    /* outside the host-services window the device log goes to stderr */
    if (s && s->log_to_host && s->host_ops && pvg_host_open(s)) {
        size_t n = strlen(text);
        int level = strstr(text, "[ERROR]") ? 0 : strstr(text, "[WARN]") ? 1 : 2;

        while (n && text[n - 1] == '\n') {
            n--;
        }
        s->host_ops->log(s->host_ops->host, level, "%.*s", (int)n, text);
        return;
    }
    fputs(text, stderr);
}

void pvg_log_direct(PvgState *s, const char *text)
{
    if (text) {
        __atomic_add_fetch(&pvg_log_context.messages, 1, __ATOMIC_RELAXED);
        if (pvg_log_context.enqueue) {
            char line[1024];
            size_t len;
            snprintf(line, sizeof(line), "%s", text);
            len = strlen(line);
            while (len && line[len - 1] == '\n') line[--len] = '\0';
            pvg_log_queue(s, pvg_log_level(line), line);
        } else pvg_log_sink(s, text);
    }
}

static void *pvg_log_thread(void *opaque)
{
    PvgState *s = opaque;

    pthread_mutex_lock(&s->log_lock);
    for (;;) {
        PvgLogEntry *entry = s->log_head;
        uint64_t dropped = s->log_dropped;

        if (!entry && !dropped) {
            if (s->log_stop) {
                break;
            }
            pthread_cond_wait(&s->log_cond, &s->log_lock);
            continue;
        }
        if (entry) {
            s->log_head = entry->next;
            if (!s->log_head) {
                s->log_tail = NULL;
            }
            s->log_depth--;
        }
        s->log_dropped = 0;
        pthread_mutex_unlock(&s->log_lock);
        if (dropped) {
            char line[96];

            snprintf(line, sizeof(line), "[uniq-vgpu-ml][logger] dropped %" PRIu64
                     " log lines\n", dropped);
            pvg_log_sink(s, line);
        }
        if (entry) {
            pvg_log_sink(s, entry->text);
            g_free(entry->text);
            g_free(entry);
        }
        pthread_mutex_lock(&s->log_lock);
    }
    pthread_mutex_unlock(&s->log_lock);
    return NULL;
}

static void pvg_log_init(PvgState *s)
{
    if (pvg_log_context.enqueue) return;
    pthread_mutex_init(&s->log_lock, NULL);
    pthread_cond_init(&s->log_cond, NULL);
    s->log_started = pthread_create(&s->log_thread, NULL, pvg_log_thread, s) == 0;
    if (s->log_started) {
        pthread_setname_np(s->log_thread, "agfx-log");
    }
}

/* Drains the queue, then stops the writer. */
static void pvg_log_stop(PvgState *s)
{
    if (!s->log_started) {
        return;
    }
    pthread_mutex_lock(&s->log_lock);
    s->log_stop = true;
    pthread_cond_signal(&s->log_cond);
    pthread_mutex_unlock(&s->log_lock);
    pthread_join(s->log_thread, NULL);
    s->log_started = false;
}

static void pvg_enqueue_log_owned(PvgState *s, char *text)
{
    PvgLogEntry *entry;

    if (!text) {
        if (s && s->log_started) {
            pthread_mutex_lock(&s->log_lock);
            s->log_dropped++;
            pthread_cond_signal(&s->log_cond);
            pthread_mutex_unlock(&s->log_lock);
        }
        return;
    }
    if (!s || !s->log_started) {
        pvg_log_sink(s, text);
        g_free(text);
        return;
    }
    pthread_mutex_lock(&s->log_lock);
    if (s->log_stop || s->log_depth >= AGFX_LOG_QUEUE_LIMIT) {
        if (s->log_stop) {
            pthread_mutex_unlock(&s->log_lock);
            pvg_log_sink(s, text);
            g_free(text);
            return;
        }
        s->log_dropped++;
        pthread_mutex_unlock(&s->log_lock);
        g_free(text);
        return;
    }
    entry = calloc(1, sizeof(*entry));   /* item 8 sweep: the logger never aborts; a line it cannot queue is dropped */
    if (!entry) {
        s->log_dropped++;
        pthread_mutex_unlock(&s->log_lock);
        g_free(text);
        return;
    }
    entry->text = text;
    if (s->log_tail) {
        s->log_tail->next = entry;
    } else {
        s->log_head = entry;
    }
    s->log_tail = entry;
    s->log_depth++;
    pthread_cond_signal(&s->log_cond);
    pthread_mutex_unlock(&s->log_lock);
}

void pvg_log(PvgState *s, const char *fmt, ...)
{
    va_list args;
    char *text;

    __atomic_add_fetch(&pvg_log_context.messages, 1, __ATOMIC_RELAXED);
    va_start(args, fmt);
    if (pvg_log_context.enqueue) {
        char line[1024];
        int n = vsnprintf(line, sizeof(line), fmt, args);
        size_t len;
        va_end(args);
        if (n < 0) {
            pvg_log_queue(s, pvg_log_level(fmt), NULL);
            return;
        }
        len = strlen(line);
        while (len && line[len - 1] == '\n') line[--len] = '\0';
        pvg_log_queue(s, pvg_log_level(line), line);
        return;
    }
    if (vasprintf(&text, fmt, args) < 0) {
        text = NULL;                     /* item 8 sweep: no line rather than a fatal allocator (counted below) */
    }
    va_end(args);
    if (!text) {
        if (s && s->log_started) {
            pthread_mutex_lock(&s->log_lock);
            s->log_dropped++;
            pthread_mutex_unlock(&s->log_lock);
        }
        return;
    }
    pvg_enqueue_log_owned(s, text);
}

/* fork agfx_qmu_log_callback: same line format */
static void pvg_qmu_log_callback(void *ctx, qmu_log_level level,
                                 qmu_log_category category, const char *file,
                                 int line, const char *func, const char *fmt,
                                 va_list args) G_GNUC_PRINTF(7, 0);
static void pvg_qmu_log_callback(void *ctx, qmu_log_level level,
                                 qmu_log_category category, const char *file,
                                 int line, const char *func, const char *fmt,
                                 va_list args)
{
    PvgState *s = ctx;
    const char *base = file;
    char *body, *full;

    if (!fmt) {
        return;
    }
    __atomic_add_fetch(&pvg_log_context.messages, 1, __ATOMIC_RELAXED);
    if (file) {
        const char *slash = strrchr(file, '/');
        if (slash && slash[1]) {
            base = slash + 1;
        }
    }
    if (PVG_TEST_FAULT("qmu_log_body_alloc") || vasprintf(&body, fmt, args) < 0) {
        body = NULL;
    }
    if (level == QMU_LOG_ERROR) {
        s->qmu_error_count++;
    }
    if (!body) {
        if (pvg_log_context.enqueue) pvg_log_queue(s, level == QMU_LOG_ERROR ? 0 : 2, NULL);
        else pvg_enqueue_log_owned(s, NULL);
        return;
    }
    /* Health + identity taps for the reload gate: record the per-instance build
     * banner the renderer prints on create, and count errors / GPU restarts. */
    if (body) {
        const char *banner = strstr(body, "libmlapi built");
        if (banner) {
            g_strlcpy(s->backend_banner, banner, sizeof(s->backend_banner));
            char *nl = strchr(s->backend_banner, '\n');
            if (nl) { *nl = '\0'; }
        }
        if (strstr(body, "gpuRestart") || strstr(body, "GPU_HANG") || strstr(body, "gpu_hang")) {
            s->qmu_gpu_restart_count++;
        }
    }
    if (pvg_log_context.enqueue) {
        char queued[1024];
        int n = snprintf(queued, sizeof(queued), "[uniq-vgpu-ml][qmetal][%s][%s] %s:%d %s: %s",
                         qmu_log_level_name(level), qmu_log_category_name(category),
                         base ? base : "?", line, func ? func : "?", body);
        size_t len = strlen(queued);
        while (len && queued[len - 1] == '\n') queued[--len] = '\0';
        pvg_log_queue(s, level == QMU_LOG_ERROR ? 0 : pvg_log_level(queued), n < 0 ? NULL : queued);
        free(body);
        return;
    }
    if (PVG_TEST_FAULT("qmu_log_full_alloc") ||
        asprintf(&full, "[uniq-vgpu-ml][qmetal][%s][%s] %s:%d %s: %s\n", qmu_log_level_name(level),
                 qmu_log_category_name(category), base ? base : "?", line, func ? func : "?", body ? body : "") < 0) {
        full = NULL;
    }
    free(body);
    pvg_enqueue_log_owned(s, full);     /* NULL: dropped */
}

/* =========================================================== host work
 * Fork AgfxHostWork: one accepted Session operation. A child retains its
 * parent's work before publication and releases it after its function has
 * returned. */
static PvgHostWork pvg_host_work_ref(PvgState *s, bool root)
{
    PvgHostWork owner = { .state = s };

    if (s->qmu_dev) {
        owner.work = root ? qmu_session_acquire_host_work(s->qmu_dev) :
            qmu_session_retain_host_work(qmu_session_current_host_work(s->qmu_dev));
        /* callbacks arrive in their own Session scope (fork: assert) */
        if (!root) {
            g_assert(owner.work);
        }
    }
    return owner;
}

static void pvg_host_work_unref(PvgHostWork *owner)
{
    qmu_session_work *work = owner->work;

    owner->work = NULL;
    owner->state = NULL;
    if (work) {
        qmu_session_release_host_work(work);
    }
}

static void pvg_host_work_invoke(const PvgHostWork *owner, void (*fn)(void *),
                                 void *opaque)
{
    if (owner->work) {
        qmu_session_invoke_host_work(owner->work, fn, opaque);
    } else {
        fn(opaque);
    }
}

/* =========================================================== device loop
 * The fork's QEMU main loop (BQL) plane: one thread runs these jobs in FIFO
 * order. A job is the fork's AgfxHostBH envelope. */
struct PvgJob {
    PvgJob *next;
    PvgHostWork owner;
    void (*fn)(void *);
    void *opaque;
    /* one transferred terminal reference spans the leaf's return */
    qmu_owned_display_frame *terminal_frame;
    /* synchronous call from a non-loop thread */
    bool sync;
    bool done;
};

static void pvg_loop_enqueue(PvgState *s, PvgJob *job)
{
    job->next = NULL;
    pthread_mutex_lock(&s->loop_lock);
    if (s->loop_tail) {
        s->loop_tail->next = job;
    } else {
        s->loop_head = job;
    }
    s->loop_tail = job;
    pthread_cond_broadcast(&s->loop_cond);
    pthread_mutex_unlock(&s->loop_lock);
}

static void *pvg_loop_thread(void *opaque)
{
    PvgState *s = opaque;

    pthread_mutex_lock(&s->loop_lock);
    for (;;) {
        PvgJob *job = s->loop_head;

        if (!job) {
            if (s->loop_stop) {
                break;
            }
            pthread_cond_wait(&s->loop_cond, &s->loop_lock);
            continue;
        }
        s->loop_head = job->next;
        if (!s->loop_head) {
            s->loop_tail = NULL;
        }
        pthread_mutex_unlock(&s->loop_lock);

        pvg_host_work_invoke(&job->owner, job->fn, job->opaque);
        if (job->terminal_frame) {
            qmu_owned_display_frame_release(job->terminal_frame);
            job->terminal_frame = NULL;
        }
        pvg_host_work_unref(&job->owner);

        pthread_mutex_lock(&s->loop_lock);
        if (job->sync) {
            job->done = true;
            pthread_cond_broadcast(&s->loop_cond);
        } else {
            g_free(job);
        }
    }
    pthread_mutex_unlock(&s->loop_lock);
    return NULL;
}

/* fork agfx_schedule_host_bh */
static void pvg_schedule_host_bh(PvgState *s, void (*fn)(void *), void *opaque)
{
    PvgJob *job = g_new0(PvgJob, 1);

    job->owner = pvg_host_work_ref(s, false);
    job->fn = fn;
    job->opaque = opaque;
    pvg_loop_enqueue(s, job);
}

/* Run fn on the device loop outside any Session work and wait for it. */
static void pvg_loop_run_sync(PvgState *s, void (*fn)(void *), void *opaque)
{
    PvgJob job = { .fn = fn, .opaque = opaque, .sync = true };

    pvg_loop_enqueue(s, &job);
    pthread_mutex_lock(&s->loop_lock);
    while (!job.done) {
        pthread_cond_wait(&s->loop_cond, &s->loop_lock);
    }
    pthread_mutex_unlock(&s->loop_lock);
}

/* =========================================================== interrupts
 * Fork qemu_raise_irq: any QMetal thread; msi_notify only if the guest has
 * enabled MSI, else the IRQ is dropped. Here irq_trigger() does both (it
 * returns -EINVAL and drops the event while MSI is disabled). While the host
 * changes the guest memory map (quiesce .. resume) no trigger runs: a raise
 * is latched and delivered by resume (MSI is edge-like; the guest reads the
 * read-and-clear status registers). */
#ifndef VFU_IRQ_TRIGGER_INDEX
#error "uniq-vgpu INTx (D-ARM64-INTX) needs the vendored libvfio-user's vfu_irq_trigger_index()"
#endif
static const char *pvg_irq_index_name(int idx)
{
    return idx == VFU_DEV_INTX_IRQ ? "INTx (level)" : idx == VFU_DEV_MSI_IRQ ? "MSI" :
           idx == VFU_DEV_MSIX_IRQ ? "MSI-X" : "nothing (disabled)";
}

/* The client's INTx MASK/UNMASK (libvfio-user IRQ-state callback, host vfio-user thread, through the shim's
 * trampoline).  An UNMASK is the client's EOI: the line is down again and re-asserts while a raise is unacknowledged
 * (pvg-intx.h). */
static void pvg_core_intx_state(void *priv, uint32_t start, uint32_t count, bool mask)
{
    PvgState *s = priv;
    bool deferred;

    (void)start; (void)count;
    if (!s || s->producers_stuck) {
        return;
    }
    pthread_mutex_lock(&s->irq_lock);
    (void)pvg_irq_line_mask(&s->irq_line, mask, s->irq_gate == PVG_IRQ_OPEN, &deferred);
    if (deferred && s->irq_gate == PVG_IRQ_HELD) {
        s->irq_pending = true;     /* held over a guest memory map change: the release raises it again */
    }
    pthread_mutex_unlock(&s->irq_lock);
}

static void pvg_raise_irq(void *ctx, uint32_t vector)
{
    PvgState *s = ctx;
    uint64_t n;
    int rc = -EINVAL;
    int gate;
    bool intx = false;
    int index_now = INT_MIN;
    PvgIntx intx_state = { 0 };

    if (!s) {
        return;
    }
    pthread_mutex_lock(&s->irq_lock);
    gate = s->irq_gate;
    if (gate == PVG_IRQ_OPEN) {
        bool changed;

        (void)pvg_irq_line_is_intx(&s->irq_line, &changed);
        if (changed) {
            index_now = s->irq_line.index;
        }
        rc = pvg_irq_line_raise(&s->irq_line, vector, &intx);
        intx_state = s->irq_line.intx;
    } else if (gate == PVG_IRQ_HELD) {
        s->irq_pending = true;
    } else {
        s->irq_dropped++;
    }
    pthread_mutex_unlock(&s->irq_lock);

    if (index_now != INT_MIN) {
        pvg_log(s, "[uniq-vgpu-ml] irq: the client now triggers %s\n", pvg_irq_index_name(index_now));
    }
    n = pvg_atomic_fetch_inc(&s->irq_count) + 1;
    if (n <= AGFX_LOG_INITIAL_COUNT || (n % AGFX_LOG_INTERVAL) == 0) {
        if (gate == PVG_IRQ_OPEN && intx) {
            pvg_log(s, "[uniq-vgpu-ml] raise_irq #%lu: intx asserts=%" PRIu64 " reasserts=%" PRIu64
                    " held=%" PRIu64 " suppressed=%" PRIu64 "\n", (unsigned long)n, intx_state.asserts,
                    intx_state.reasserts, intx_state.held, intx_state.suppressed);
        } else if (gate == PVG_IRQ_OPEN) {
            pvg_log(s, "[uniq-vgpu-ml] raise_irq #%lu: msi_enabled=%d\n",
                    (unsigned long)n, rc == 0);
        } else {
            pvg_log(s, "[uniq-vgpu-ml] raise_irq #%lu: %s\n", (unsigned long)n,
                    gate == PVG_IRQ_HELD ? "held over a guest memory map change"
                                         : "dropped, device stopped");
        }
    }
}

static void pvg_irq_hold(PvgState *s)
{
    pthread_mutex_lock(&s->irq_lock);
    if (s->irq_gate == PVG_IRQ_OPEN) {
        s->irq_gate = PVG_IRQ_HELD;
    }
    pthread_mutex_unlock(&s->irq_lock);
}

static void pvg_irq_release(PvgState *s)
{
    pthread_mutex_lock(&s->irq_lock);
    if (s->irq_gate == PVG_IRQ_HELD) {
        s->irq_gate = PVG_IRQ_OPEN;
        if (s->irq_pending) {
            bool intx;

            s->irq_pending = false;
            (void)pvg_irq_line_raise(&s->irq_line, 0, &intx);
        }
    }
    pthread_mutex_unlock(&s->irq_lock);
}

static void pvg_irq_drop(PvgState *s)
{
    pthread_mutex_lock(&s->irq_lock);
    s->irq_gate = PVG_IRQ_DROP;
    s->irq_pending = false;
    pthread_mutex_unlock(&s->irq_lock);
}

/* =========================================================== scanout
 * The fork copied each completed frame into the QEMU console surface. Here
 * QMetal reads the CURRENT target straight into one of three memfd buffers.
 * A buffer is never written while it is the published front or the one the
 * host fetched last through get_scanout(), so the host, which reads the
 * buffer of its latest get_scanout() call, never sees a half-written frame. */
/* DISP-D1 knob (coordinator 2026-11-23, after the Intel A/B FAIL): UVG_DISP_D1_DEST=1 turns the scanout readback
 * destination on; unset or anything else = off = the pre-DISP-D1 path (no udmabuf, no forget, no attach, no reservation).
 * The launcher's device class sets it where its gate passed (discrete AMD). Read once per process. */
static int pvg_disp_d1_dest_enabled(void)
{
    static int cached = -1;

    if (cached < 0) {
        const char *v = getenv("UVG_DISP_D1_DEST");

        cached = (v && v[0] == '1' && v[1] == '\0') ? 1 : 0;
    }
    return cached;
}

/* DISP-D1: a udmabuf over the whole scanout memfd, so a device that cannot import the shared mapping as
 * host memory (RADV) can import the same pages as a dma-buf. -1 when /dev/udmabuf is unavailable. */
static int pvg_scanout_dmabuf(int memfd, size_t length)
{
    struct udmabuf_create create = { 0 };
    int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    int fd;

    if (dev < 0) {
        return -1;
    }
    create.memfd = (uint32_t)memfd;
    create.flags = UDMABUF_FLAGS_CLOEXEC;
    create.offset = 0;
    create.size = length;
    fd = ioctl(dev, UDMABUF_CREATE, &create);
    close(dev);
    return fd < 0 ? -1 : fd;
}

static int pvg_scanout_init(PvgState *s, size_t max_frame)
{
    PvgScanout *sc = &s->scan;
    size_t slot = (max_frame + pvg_page_size() - 1) & ~(pvg_page_size() - 1);

    pthread_mutex_init(&sc->lock, NULL);
    sc->front = -1;
    sc->held = -1;
    sc->dmabuf_fd = -1;
    sc->nslots = PVG_SCANOUT_SLOTS;
    sc->fd = memfd_create("uniq-vgpu-scanout", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (sc->fd < 0 || ftruncate(sc->fd, (off_t)(slot * sc->nslots)) < 0) {
        return -errno;
    }
    /* lets the host wrap it into a dma-buf (udmabuf) */
    fcntl(sc->fd, F_ADD_SEALS, F_SEAL_SHRINK);
    sc->map = mmap(NULL, slot * sc->nslots, PROT_READ | PROT_WRITE, MAP_SHARED, sc->fd, 0);
    if (sc->map == MAP_FAILED) {
        sc->map = NULL;
        return -errno;
    }
    sc->slot_size = slot;
    sc->dmabuf_fd = pvg_disp_d1_dest_enabled() ? pvg_scanout_dmabuf(sc->fd, slot * sc->nslots) : -1;
    return 0;
}

/* device loop: room for one frame of frame_size bytes in every buffer */
static bool pvg_scanout_ensure(PvgState *s, size_t frame_size)
{
    PvgScanout *sc = &s->scan;
    size_t slot = (frame_size + pvg_page_size() - 1) & ~(pvg_page_size() - 1);
    uint8_t *map;

    if (frame_size <= sc->slot_size) {
        return true;
    }
    if (ftruncate(sc->fd, (off_t)(slot * sc->nslots)) < 0) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] scanout grow to %zu: %s\n",
                slot * sc->nslots, strerror(errno));
        return false;
    }
    map = mmap(NULL, slot * sc->nslots, PROT_READ | PROT_WRITE, MAP_SHARED, sc->fd, 0);
    if (map == MAP_FAILED) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] scanout map: %s\n", strerror(errno));
        return false;
    }
    /* DISP-D1: QMetal may hold host-pointer imports of the old mapping; frames still in flight keep theirs
     * (their completion is dropped by the start-mode guard: a grow is a mode change). */
    if (pvg_disp_d1_dest_enabled() && pvg_qvt->display_forget_destinations && s->qmu_dev) {
        struct qmu_vulkan_ctx *vk = qmu_session_get_vulkan(s->qmu_dev);

        if (vk) {
            pvg_qvt->display_forget_destinations(vk, sc->map, sc->slot_size * sc->nslots);
        }
    }
    if (sc->dmabuf_fd >= 0) {
        close(sc->dmabuf_fd);   /* QMetal's imports keep their own references */
    }
    sc->dmabuf_fd = pvg_disp_d1_dest_enabled() ? pvg_scanout_dmabuf(sc->fd, slot * sc->nslots) : -1;
    pthread_mutex_lock(&sc->lock);
    munmap(sc->map, sc->slot_size * sc->nslots);
    sc->map = map;
    sc->slot_size = slot;
    sc->front = -1;          /* offsets moved: the host refetches */
    sc->held = -1;
    pthread_mutex_unlock(&sc->lock);
    pvg_log(s, "[uniq-vgpu-ml][display] scanout buffers grown to %zu bytes\n", slot);
    return true;
}

static int pvg_scanout_back(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    int idx = 0;

    pthread_mutex_lock(&sc->lock);
    while (idx == sc->front || idx == sc->held || (sc->reserved & (1u << idx))) {
        idx++;
    }
    pthread_mutex_unlock(&sc->lock);
    g_assert(idx < (int)sc->nslots);
    return idx;
}

/* DISP-D1: a free buffer (not front, held or reserved) for a frame in flight, or -1. */
static int pvg_scanout_reserve(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    int idx = -1;

    pthread_mutex_lock(&sc->lock);
    for (int i = 0; i < (int)sc->nslots; i++) {
        if (i != sc->front && i != sc->held && !(sc->reserved & (1u << i))) {
            sc->reserved |= 1u << i;
            idx = i;
            break;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    return idx;
}

static void pvg_scanout_unreserve(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;

    pthread_mutex_lock(&sc->lock);
    sc->reserved &= ~(1u << idx);
    pthread_mutex_unlock(&sc->lock);
}

static uint8_t *pvg_scanout_buffer(PvgState *s, int idx)
{
    return s->scan.map + (size_t)idx * s->scan.slot_size;
}

/* Publish buffer idx (or, with idx < 0, the unchanged front) as a frame. */
static void pvg_scanout_publish(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;
    qdp_frame_info info = { 0 };
    bool have;

    pthread_mutex_lock(&sc->lock);
    if (idx >= 0) {
        sc->front = idx;
        sc->width = s->fb_width;
        sc->height = s->fb_height;
        sc->stride = s->fb_stride;
    }
    have = sc->front >= 0;
    info.seq = ++sc->seq;
    pthread_mutex_unlock(&sc->lock);
    /* the initial (setup-time) frame is fetched by the host's get_scanout() */
    if (have && pvg_host_open(s)) {
        s->host_ops->frame_ready(s->host_ops->host, &info);
    }
}

/* =========================================================== display mode
 * fork agfx_publish_display_mode: a new geometry gets a new (black) surface,
 * published at once as the console's replace_surface did. */
static void pvg_publish_display_mode(PvgState *s, uint32_t width, uint32_t height,
                                     uint32_t iosurface_pixel_format,
                                     uint64_t protection_requirements)
{
    bool replace;
    uint32_t stride = width * 4u;

    if (width == 0 || height == 0) {
        return;
    }
    replace = !s->display_published || s->fb_width != width || s->fb_height != height;
    s->fb_width = width;
    s->fb_height = height;
    s->fb_stride = stride;
    s->fb_iosurface_pixel_format = iosurface_pixel_format;
    s->fb_protection_requirements = protection_requirements;
    s->display_published = true;
    if (replace && pvg_scanout_ensure(s, (size_t)height * stride)) {
        int idx = pvg_scanout_back(s);

        memset(pvg_scanout_buffer(s, idx), 0, (size_t)height * stride);
        pvg_scanout_publish(s, idx);
    }
}

/* fork apple_gfx_ml_apply_mode_change, device loop */
static void pvg_apply_mode_change(PvgState *s, uint32_t width, uint32_t height,
                                  uint32_t iosurface_pixel_format,
                                  uint64_t protection_requirements)
{
    struct qmu_display_target *next = NULL;
    struct qmu_display_target *outgoing;
    qmu_status status = QMU_OK;

    if (!s || width == 0 || height == 0) {
        return;
    }
    /* Equal geometry keeps the physical owner, including nil after an
     * allocation failure; only metadata changes. */
    if (s->display_published && s->fb_width == width && s->fb_height == height) {
        pvg_publish_display_mode(s, width, height, iosurface_pixel_format,
                                 protection_requirements);
        return;
    }
    pvg_log(s, "[uniq-vgpu-ml] mode_change: %ux%u iosurface_pf=0x%08x protection=0x%016"
            PRIx64 "\n", width, height, iosurface_pixel_format, protection_requirements);
    if (s->qmu_dev) {
        struct qmu_vulkan_ctx *vk = qmu_session_get_vulkan(s->qmu_dev);

        status = qmu_display_publish_mode_target(vk, width, height, &next);
        g_assert(status == QMU_OK || next == NULL);
    }
    outgoing = s->display_target;
    s->display_target = next;
    pvg_publish_display_mode(s, width, height, iosurface_pixel_format,
                             protection_requirements);
    qmu_display_target_release(outgoing);
    if (status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml] mode_change: native target unavailable status=%d\n",
                status);
    }
}

static void pvg_record_render_start_mode(PvgState *s)
{
    s->rendering_frame_width = s->fb_width;
    s->rendering_frame_height = s->fb_height;
}

static bool pvg_render_start_mode_is_current(const PvgState *s)
{
    return s->rendering_frame_width == s->fb_width &&
           s->rendering_frame_height == s->fb_height;
}

/* =========================================================== frame chain */
typedef struct PvgFrameJob {
    PvgState *state;
    bool frame_expected;
    bool chain_needed;
    /* borrowed from the enclosing envelope through the leaf's return */
    qmu_owned_display_frame *terminal_frame;
    int dest_slot1;           /* DISP-D1: 1 + scanout buffer this frame reads back into; 0 = none */
    uint8_t *pixels;          /* compatibility producers only */
    uint32_t width, height, stride;
} PvgFrameJob;

struct PvgRenderJob {
    PvgRenderJob *next;
    PvgState *state;
    PvgHostWork owner;
    qmu_owned_display_frame *prepared_frame;
    /* completion envelope and its work, owned before native prepare */
    PvgJob *completion;
};

static void pvg_frame_completed_bh(void *opaque);
static void pvg_frame_completed(void *ctx, int frame_expected);

static void pvg_free_frame_job(PvgFrameJob *job)
{
    if (job && job->dest_slot1 && job->state) {
        pvg_scanout_unreserve(job->state, job->dest_slot1 - 1);   /* dropped before its publish */
        job->dest_slot1 = 0;
    }
    if (job) {
        g_free(job->pixels);
        g_free(job);
    }
}

static void pvg_discard_unsubmitted_completion(PvgRenderJob *job)
{
    PvgJob *completion = job->completion;

    g_assert(completion && !completion->terminal_frame);
    pvg_free_frame_job(completion->opaque);
    completion->opaque = NULL;
    pvg_host_work_unref(&completion->owner);
    g_free(completion);
    job->completion = NULL;
}

static void pvg_render_job_destroy(PvgRenderJob *job)
{
    g_assert(!job->completion);
    qmu_owned_display_frame_release(job->prepared_frame);
    pvg_host_work_unref(&job->owner);
    g_free(job);
}

static void pvg_render_submit(PvgState *s, PvgRenderJob *job)
{
    job->next = NULL;
    pthread_mutex_lock(&s->render_lock);
    if (s->render_tail) {
        s->render_tail->next = job;
    } else {
        s->render_head = job;
    }
    s->render_tail = job;
    pthread_cond_signal(&s->render_cond);
    pthread_mutex_unlock(&s->render_lock);
}

/* fork agfx_render_submit_call: background encode of the owned frame */
static void pvg_render_submit_call(void *opaque)
{
    PvgRenderJob *job = opaque;
    PvgState *s = job->state;
    int rc;

    g_assert(s && s->qmu_dev && job->prepared_frame);
    rc = qmu_vk_encode_submit_owned_display_frame(job->prepared_frame);
    if (rc > 0) {
        /* an inline done may already own the envelope */
        job->completion = NULL;
    }
    qmu_owned_display_frame_release(job->prepared_frame);
    job->prepared_frame = NULL;
    if (rc <= 0) {
        pvg_discard_unsubmitted_completion(job);
    }
    if (rc > 0) {
        if (pvg_log_should_emit(&s->render_worker_log_count)) {
            pvg_log(s, "[uniq-vgpu-ml] render_worker: submit_owned_output pending_frames=%d"
                    " mmio_wait=%d\n", pvg_atomic_read(&s->pending_frames), 0);
        }
        return;
    }
    if (pvg_log_should_emit(&s->render_worker_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] render_worker: submit_owned_output rc=%d pending_frames=%d\n",
                rc, pvg_atomic_read(&s->pending_frames));
    }
    pvg_frame_completed(s, 0);
}

static void *pvg_render_thread(void *opaque)
{
    PvgState *s = opaque;

    pthread_mutex_lock(&s->render_lock);
    for (;;) {
        PvgRenderJob *job = s->render_head;

        if (!job) {
            if (s->render_stop) {
                break;
            }
            pthread_cond_wait(&s->render_cond, &s->render_lock);
            continue;
        }
        s->render_head = job->next;
        if (!s->render_head) {
            s->render_tail = NULL;
        }
        pthread_mutex_unlock(&s->render_lock);
        pvg_host_work_invoke(&job->owner, pvg_render_submit_call, job);
        pvg_render_job_destroy(job);
        pthread_mutex_lock(&s->render_lock);
    }
    pthread_mutex_unlock(&s->render_lock);
    return NULL;
}

/* fork qemu_owned_display_done: any QMetal thread, adopts the terminal
 * reference into the preowned envelope and queues it on the device loop. */
static void pvg_owned_display_done(void *ctx, qmu_owned_display_frame *owned_terminal,
                                   const qmu_render_frame_completion *completion)
{
    PvgJob *envelope = ctx;
    PvgFrameJob *job = envelope ? envelope->opaque : NULL;
    PvgState *s = job ? job->state : NULL;

    g_assert(s && owned_terminal && completion);
    g_assert(!envelope->terminal_frame && !job->terminal_frame);
    envelope->terminal_frame = owned_terminal;
    job->terminal_frame = owned_terminal;
    job->frame_expected = completion->frame_expected != 0;
    pvg_loop_enqueue(s, envelope);
}

/* DISP-D1, device loop: reserve the scanout buffer this frame will be published from and let QMetal read
 * the frame back straight into it (reference apple-gfx: the VMM chooses where getBytes lands). Any refusal
 * leaves the frame on the copy path. */
static void pvg_attach_scanout_destination(PvgState *s, qmu_owned_display_frame *prepared,
                                           PvgFrameJob *frame)
{
    size_t frame_size;
    int idx;

    if (!pvg_disp_d1_dest_enabled() ||
        (!pvg_qvt->display_frame_attach_destination_fd && !pvg_qvt->display_frame_attach_destination) ||
        !prepared || !s->fb_width || !s->fb_height || s->fb_stride != s->fb_width * 4u) {
        return;
    }
    frame_size = (size_t)s->fb_height * s->fb_stride;
    if (!pvg_scanout_ensure(s, frame_size) || (idx = pvg_scanout_reserve(s)) < 0) {
        return;
    }
    if ((pvg_qvt->display_frame_attach_destination_fd
         ? pvg_qvt->display_frame_attach_destination_fd(prepared, pvg_scanout_buffer(s, idx),
               s->scan.slot_size, s->fb_stride, s->scan.dmabuf_fd, (uint64_t)idx * s->scan.slot_size)
         : pvg_qvt->display_frame_attach_destination(prepared, pvg_scanout_buffer(s, idx),
               s->scan.slot_size, s->fb_stride)) == 1) {
        frame->dest_slot1 = idx + 1;
    } else {
        pvg_scanout_unreserve(s, idx);
    }
}

/* fork agfx_kick_display_render, device loop */
static void pvg_kick_display_render(PvgState *s, struct qmu_vulkan_ctx *vk)
{
    PvgRenderJob *job;
    PvgFrameJob *frame;
    int rc;

    if (!s || !vk) {
        return;
    }
    pvg_record_render_start_mode(s);
    job = g_new0(PvgRenderJob, 1);
    job->state = s;
    job->owner = pvg_host_work_ref(s, false);
    job->completion = g_new0(PvgJob, 1);
    job->completion->owner = pvg_host_work_ref(s, false);
    job->completion->fn = pvg_frame_completed_bh;
    frame = g_new0(PvgFrameJob, 1);
    frame->state = s;
    job->completion->opaque = frame;
    rc = qmu_vk_prepare_owned_display_frame(vk, s->display_target, pvg_owned_display_done,
                                            job->completion, &job->prepared_frame);
    if (rc > 0) {
        pvg_attach_scanout_destination(s, job->prepared_frame, frame);
        if (pvg_log_should_emit(&s->render_worker_log_count)) {
            pvg_log(s, "[uniq-vgpu-ml] kick_display_render: prepared_output pending_frames=%d"
                    " mmio_wait=%d\n", pvg_atomic_read(&s->pending_frames), 0);
        }
        pvg_render_submit(s, job);
        return;
    }
    if (pvg_log_should_emit(&s->render_worker_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] kick_display_render: prepare_output rc=%d pending_frames=%d\n",
                rc, pvg_atomic_read(&s->pending_frames));
    }
    /* a returned rejection is definitely unsubmitted and owes no callback */
    g_assert(!job->prepared_frame);
    pvg_discard_unsubmitted_completion(job);
    pvg_render_job_destroy(job);
    pvg_frame_completed(s, 0);
}

typedef struct PvgRenderKickoff {
    PvgState *state;
    struct qmu_vulkan_ctx *vk;
} PvgRenderKickoff;

static void pvg_render_kickoff_call(void *opaque)
{
    PvgRenderKickoff *kick = opaque;

    pvg_kick_display_render(kick->state, kick->vk);
}

/* Env-gated frame diagnostics of the fork: AGFX_FRAME_CONTENT (hash) and
 * AGFX_FRAME_CAPTURE_DIR_ALL/_START/_MAX/_ARM_FILE (one PPM per present). */
static void pvg_frame_diagnostics(PvgState *s, const uint8_t *fb, uint32_t width,
                                  uint32_t height, uint32_t stride, uint64_t pc)
{
    static int fc_gate = -1;
    static int cap_init, cap_ok;
    static const char *cap_dir, *cap_arm_file;
    static unsigned long cap_start, cap_max, cap_attempts;
    static bool cap_armed;

    if (fc_gate == -1) {
        fc_gate = getenv("AGFX_FRAME_CONTENT") ? 1 : 0;
    }
    if (fc_gate) {
        uint64_t h = 1469598103934665603ULL;   /* FNV-1a */
        uint64_t nonblack = 0, total = 0;

        for (uint32_t y = 0; y < height; y += 4) {
            const uint8_t *row = fb + (size_t)y * stride;
            for (uint32_t x = 0; x < width; x += 4) {
                const uint8_t *px = row + (size_t)x * 4;
                uint32_t v = ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | px[0];
                h = (h ^ v) * 1099511628211ULL;
                if (v > 0x0f0f0f) {
                    nonblack++;
                }
                total++;
            }
        }
        pvg_log(s, "[uniq-vgpu-ml] FRAME_CONTENT: #%lu hash=0x%08x nonblack=%d%%\n",
                (unsigned long)pc, (unsigned)(h ^ (h >> 32)),
                (int)(total ? (nonblack * 100 / total) : 0));
    }
    if (!cap_init) {
        const char *env = getenv("AGFX_FRAME_CAPTURE_DIR_ALL");
        const char *start_env = getenv("AGFX_FRAME_CAPTURE_START");
        const char *max_env = getenv("AGFX_FRAME_CAPTURE_MAX");
        const char *arm_env = getenv("AGFX_FRAME_CAPTURE_ARM_FILE");

        if (start_env && start_env[0]) {
            cap_start = strtoul(start_env, NULL, 10);
        }
        if (env && env[0]) {
            cap_dir = env;
            if (mkdir(env, 0755) == 0 || errno == EEXIST) {
                cap_ok = 1;
                pvg_log(s, "[uniq-vgpu-ml] AGFX_FRAME_CAPTURE_DIR_ALL=%s "
                        "(per-present PPM capture enabled)\n", env);
            } else {
                pvg_log(s, "[uniq-vgpu-ml] AGFX_FRAME_CAPTURE_DIR_ALL=%s "
                        "mkdir failed errno=%d\n", env, errno);
            }
        }
        if (max_env && max_env[0]) {
            char *end = NULL;

            errno = 0;
            cap_max = strtoul(max_env, &end, 10);
            if (errno || end == max_env || *end || !cap_max || cap_max > 4096) {
                cap_ok = 0;
                pvg_log(s, "FRAME_CAPTURE_FAILED reason=max_invalid\n");
            }
        }
        if (arm_env && arm_env[0]) {
            cap_arm_file = arm_env;
            if (arm_env[0] != '/' || !cap_max) {
                cap_ok = 0;
                pvg_log(s, "FRAME_CAPTURE_FAILED reason=arm_requires_absolute_path_and_max\n");
            }
        } else {
            cap_armed = true;
        }
        cap_init = 1;
    }
    if (cap_ok && !cap_armed && cap_arm_file) {
        struct stat arm;

        if (lstat(cap_arm_file, &arm) == 0) {
            if (S_ISREG(arm.st_mode) && !S_ISLNK(arm.st_mode)) {
                cap_armed = true;
                pvg_log(s, "FRAME_CAPTURE_ARMED next_present=%lu\n", (unsigned long)pc);
            } else {
                cap_ok = 0;
                pvg_log(s, "FRAME_CAPTURE_FAILED reason=arm_invalid\n");
            }
        } else if (errno != ENOENT) {
            cap_ok = 0;
            pvg_log(s, "FRAME_CAPTURE_FAILED reason=arm_unreadable\n");
        }
    }
    if (cap_ok && cap_dir && cap_armed && (!cap_max || cap_attempts < cap_max) &&
        (unsigned long)pc >= cap_start) {
        char path[PATH_MAX];
        int n;

        ++cap_attempts;
        n = snprintf(path, sizeof(path), "%s/frame_%06lu.ppm", cap_dir, (unsigned long)pc);
        if (n > 0 && n < (int)sizeof(path)) {
            FILE *f = fopen(path, "wb");

            if (f) {
                bool complete = fprintf(f, "P6\n%u %u\n255\n", width, height) > 0;
                uint8_t *rgb = g_try_malloc((size_t)width * 3);

                complete = complete && rgb;
                for (uint32_t y = 0; complete && y < height; y++) {
                    const uint8_t *row = fb + (size_t)y * stride;
                    for (uint32_t x = 0; x < width; x++) {
                        /* x8r8g8b8 is BGRX in memory; PPM is RGB */
                        rgb[x * 3 + 0] = row[x * 4 + 2];
                        rgb[x * 3 + 1] = row[x * 4 + 1];
                        rgb[x * 3 + 2] = row[x * 4 + 0];
                    }
                    complete = fwrite(rgb, 1, (size_t)width * 3, f) == (size_t)width * 3;
                }
                g_free(rgb);
                if (fclose(f) != 0) {
                    complete = false;
                }
                if (complete) {
                    pvg_log(s, "FRAME_CAPTURED n=%lu fb=%p width=%u height=%u stride=%u"
                            " path=%s\n", (unsigned long)pc, (const void *)fb, width,
                            height, stride, path);
                } else {
                    cap_ok = 0;
                    pvg_log(s, "FRAME_CAPTURE_FAILED n=%lu reason=write_or_close\n",
                            (unsigned long)pc);
                }
            } else {
                cap_ok = 0;
                pvg_log(s, "FRAME_CAPTURE_FAILED n=%lu reason=open errno=%d\n",
                        (unsigned long)pc, errno);
            }
        } else {
            cap_ok = 0;
            pvg_log(s, "FRAME_CAPTURE_FAILED n=%lu reason=path_length\n", (unsigned long)pc);
        }
        if (cap_max && cap_attempts == cap_max) {
            pvg_log(s, "FRAME_CAPTURE_LIMIT_REACHED attempts=%lu max=%lu\n",
                    cap_attempts, cap_max);
        }
    }
}

/* fork apple_gfx_ml_apply_staged_frame, device loop. QMetal reads the
 * explicit CURRENT target straight into a free scanout buffer (the fork read
 * it into a heap copy, then copied that into the console surface). */
static bool pvg_apply_staged_frame(PvgState *s, PvgFrameJob *job)
{
    uint32_t width, height, stride;
    size_t frame_size;
    bool copy_pixels = true;
    int idx;
    uint64_t pc;

    if (!s || !job || !s->qmu_dev) {
        return false;
    }
    /* A completed output whose start mode is no longer current is dropped. */
    if (!pvg_render_start_mode_is_current(s)) {
        return false;
    }
    if (job->terminal_frame) {
        qmu_render_frame_completion actual_read;

        width = s->fb_width;
        height = s->fb_height;
        stride = s->fb_stride;
        frame_size = (size_t)height * stride;
        g_assert(width && height && stride >= (uint64_t)width * 4);
        if (!pvg_scanout_ensure(s, frame_size)) {
            return false;
        }
        /* DISP-D1: the reserved buffer already holds the frame; the read below then copies nothing */
        idx = job->dest_slot1 ? job->dest_slot1 - 1 : pvg_scanout_back(s);
        /* returns only after a real read, or a nil-receiver no-op */
        (void)qmu_display_copy_selected_current_target(job->terminal_frame,
            s->display_target, pvg_scanout_buffer(s, idx), width, height, stride,
            &actual_read);
        copy_pixels = actual_read.pixels != NULL;
        job->frame_expected = actual_read.frame_expected != 0;
    } else {
        /* compatibility producer: its own immutable copy */
        if (!job->pixels || !job->width || !job->height || !job->stride) {
            return false;
        }
        width = job->width;
        height = job->height;
        stride = job->stride;
        frame_size = (size_t)height * stride;
        pvg_publish_display_mode(s, width, height, s->fb_iosurface_pixel_format,
                                 s->fb_protection_requirements);
        if (stride < width * 4u ||
            !pvg_scanout_ensure(s, (size_t)height * s->fb_stride)) {
            return false;
        }
        idx = pvg_scanout_back(s);
        /* rows of the payload's stride into the scanout's stride */
        for (uint32_t y = 0; y < height; y++) {
            memcpy(pvg_scanout_buffer(s, idx) + (size_t)y * s->fb_stride,
                   job->pixels + (size_t)y * stride, (size_t)width * 4);
        }
        stride = s->fb_stride;
    }
    /* nil read: the displayed bytes stay as they are (fork: console bytes) */
    pvg_scanout_publish(s, copy_pixels ? idx : -1);
    if (job->dest_slot1) {
        pvg_scanout_unreserve(s, job->dest_slot1 - 1);   /* now the front (or, on a nil read, free again) */
        job->dest_slot1 = 0;
    }

    s->frame_count++;
    pc = pvg_atomic_fetch_inc(&s->present_count) + 1;
    if (s->scan.front >= 0) {
        pvg_frame_diagnostics(s, pvg_scanout_buffer(s, s->scan.front), width, height,
                              stride, pc);
    }
    if (pc <= AGFX_LOG_INITIAL_COUNT || (pc % AGFX_LOG_INTERVAL) == 0) {
        pvg_log(s, "[uniq-vgpu-ml] present_frame #%lu: %ux%u stride=%u (owner payload)\n",
                (unsigned long)pc, width, height, stride);
    }
    if (s->frame_count <= AGFX_LOG_INITIAL_COUNT || (s->frame_count % AGFX_LOG_INTERVAL) == 0) {
        pvg_log(s, "[uniq-vgpu-ml] frame_completed_bh: present #%lu %ux%u stride=%u\n",
                (unsigned long)s->frame_count, width, height, stride);
    }
    return true;
}

/* fork apple_gfx_ml_frame_completed_bh, device loop */
static void pvg_frame_completed_bh(void *opaque)
{
    PvgFrameJob *job = opaque;
    PvgState *s = job ? job->state : NULL;
    bool frame_applied;
    int pending;

    if (!job || !s) {
        pvg_free_frame_job(job);
        return;
    }
    pending = pvg_atomic_read(&s->pending_frames);
    if (pending > 0) {
        pending = __atomic_sub_fetch(&s->pending_frames, 1, __ATOMIC_SEQ_CST);
    }
    job->chain_needed = pending > 0;
    frame_applied = job->frame_expected ? pvg_apply_staged_frame(s, job) : false;
    if (pvg_log_should_emit(&s->frame_completed_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] frame_completed_bh: pending_frames=%d frame_applied=%d"
                " mmio_wait=%d\n", pvg_atomic_read(&s->pending_frames),
                frame_applied ? 1 : 0, 0);
    }
    if (job->chain_needed && s->qmu_dev) {
        struct qmu_vulkan_ctx *vk = qmu_session_get_vulkan(s->qmu_dev);

        if (!vk) {
            pvg_log(s, "[uniq-vgpu-ml] frame_completed_bh: vk=NULL\n");
        } else {
            PvgHostWork owner = s->deferred_frame_owner;
            PvgRenderKickoff kick = { .state = s, .vk = vk };

            g_assert(owner.state == s);
            memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
            pvg_host_work_invoke(&owner, pvg_render_kickoff_call, &kick);
            pvg_host_work_unref(&owner);
        }
    }
    pvg_free_frame_job(job);
}

/* fork qemu_render_frame_complete: copies the inline payload */
static void pvg_render_frame_complete(void *ctx, const qmu_render_frame_completion *completion)
{
    PvgState *s = ctx;
    PvgFrameJob *job;

    if (!s || !completion) {
        return;
    }
    job = g_new0(PvgFrameJob, 1);
    job->state = s;
    job->frame_expected = completion->frame_expected != 0;
    if (job->frame_expected && completion->pixels && completion->width &&
        completion->height && completion->stride) {
        job->pixels = g_memdup2(completion->pixels,
                                (size_t)completion->height * completion->stride);
        job->width = completion->width;
        job->height = completion->height;
        job->stride = completion->stride;
    }
    pvg_schedule_host_bh(s, pvg_frame_completed_bh, job);
}

static void pvg_frame_completed(void *ctx, int frame_expected)
{
    PvgState *s = ctx;
    PvgFrameJob *job;

    if (!s) {
        return;
    }
    job = g_new0(PvgFrameJob, 1);
    job->state = s;
    job->frame_expected = frame_expected != 0;
    pvg_schedule_host_bh(s, pvg_frame_completed_bh, job);
}

/* fork agfx_new_frame_handler_bh: pending_frames throttle and kickoff */
static void pvg_new_frame_handler_bh(void *opaque)
{
    PvgState *s = opaque;
    struct qmu_vulkan_ctx *vk;
    int pending;

    if (!s || !s->qmu_dev) {
        return;
    }
    vk = qmu_session_get_vulkan(s->qmu_dev);
    if (!vk) {
        pvg_log(s, "[uniq-vgpu-ml] new_frame_handler_bh: vk=NULL\n");
        return;
    }
    if (pvg_log_should_emit(&s->new_frame_handler_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] new_frame_handler_bh: pending_frames=%d mmio_wait=%d\n",
                pvg_atomic_read(&s->pending_frames), 0);
    }
    /* reference throttle: pending_frames >= 2 drops (apple-gfx.m:2672) */
    pending = pvg_atomic_read(&s->pending_frames);
    if (pending >= 2) {
        if (pvg_log_should_emit(&s->new_frame_handler_log_count)) {
            pvg_log(s, "[uniq-vgpu-ml] new_frame_handler_bh: drop pending_frames=%d\n",
                    pending);
        }
        return;
    }
    pending = __atomic_add_fetch(&s->pending_frames, 1, __ATOMIC_SEQ_CST);
    /* reference: with pending > 1 the completion chains the next frame */
    if (pending > 1) {
        g_assert(!s->deferred_frame_owner.state);
        s->deferred_frame_owner = pvg_host_work_ref(s, false);
        if (pvg_log_should_emit(&s->new_frame_handler_log_count)) {
            pvg_log(s, "[uniq-vgpu-ml] new_frame_handler_bh: chain-only pending_frames=%d\n",
                    pending);
        }
        return;
    }
    if (pvg_log_should_emit(&s->new_frame_handler_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] new_frame_handler_bh: queue_render pending_frames=%d\n",
                pending);
    }
    pvg_kick_display_render(s, vk);
}

/* fork qemu_new_frame_signal: PGDisplay newFrameEventHandler analogue */
static void pvg_new_frame_signal(void *ctx)
{
    PvgState *s = ctx;
    struct qmu_vulkan_ctx *vk = NULL;

    if (!s) {
        return;
    }
    if (s->qmu_dev) {
        vk = qmu_session_get_vulkan(s->qmu_dev);
    }
    /* acknowledge the merged signal before the callback returns */
    if (vk) {
        qmu_vk_consume_current_frame_signal(vk);
    }
    if (pvg_log_should_emit(&s->new_frame_signal_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] new_frame_signal: enqueue pending_frames=%d mmio_wait=%d\n",
                pvg_atomic_read(&s->pending_frames), 0);
    }
    pvg_schedule_host_bh(s, pvg_new_frame_handler_bh, s);
}

/* fork qemu_schedule_display_completion: the serial PGDisplay queue; each
 * item runs as its own device-loop job, in order. */
static void pvg_schedule_display_completion(void *ctx, void (*fn)(void *), void *comp_ctx)
{
    PvgState *s = ctx;
    PvgJob *job;

    if (!s || !fn) {
        return;
    }
    job = g_new0(PvgJob, 1);
    job->owner = pvg_host_work_ref(s, false);
    job->fn = fn;
    job->opaque = comp_ctx;
    pvg_log(s, "[uniq-vgpu-ml] schedule_display_completion: enqueue mmio_wait=%d\n", 0);
    pvg_loop_enqueue(s, job);
}

static void pvg_mode_change(void *ctx, uint32_t width, uint32_t height,
                            uint32_t iosurface_pixel_format,
                            uint64_t protection_requirements)
{
    PvgState *s = ctx;

    if (!s || width == 0 || height == 0) {
        return;
    }
    pvg_apply_mode_change(s, width, height, iosurface_pixel_format,
                          protection_requirements);
}

/* =========================================================== bootstrap presents
 * fork agfx-present: the PGEFIPresentQueue analogue owning the 100 ms timer
 * of scheduleFramePresents and its mergeable present source. */
typedef enum { PVG_PRESENT_SCHEDULE, PVG_PRESENT_CANCEL } PvgPresentKind;

struct PvgPresentCommand {
    PvgHostWork owner;
    PvgPresentCommand *next;
    PvgPresentKind kind;
};

static void pvg_present_merge_source_locked(PvgState *s, bool root)
{
    if (!s->present_source_pending) {
        s->present_source_owner = pvg_host_work_ref(s, root);
        s->present_source_pending = true;
        pthread_cond_signal(&s->present_cond);
    }
}

static void pvg_present_cancel_locked(PvgState *s)
{
    s->present_timer_active = false;
    s->present_next_fire_us = 0;
    if (s->present_source_pending) {
        s->present_source_pending = false;
        pvg_host_work_unref(&s->present_source_owner);
    }
}

static void pvg_present_command(PvgState *s, PvgPresentKind kind)
{
    PvgPresentCommand *cmd = g_new0(PvgPresentCommand, 1);

    cmd->owner = pvg_host_work_ref(s, false);
    cmd->kind = kind;
    pthread_mutex_lock(&s->present_lock);
    if (s->present_cmd_tail) {
        s->present_cmd_tail->next = cmd;
    } else {
        s->present_cmd_head = cmd;
    }
    s->present_cmd_tail = cmd;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);
}

static void pvg_present_on_queue(void *opaque)
{
    PvgState *s = opaque;

    if (!s || !s->qmu_dev || !pvg_atomic_read(&s->iosfc_bootstrap_active)) {
        return;
    }
    if (pvg_log_should_emit(&s->bootstrap_present_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] bootstrap_present_queue: iosfc_present_tick mmio_wait=%d"
                " pending_frames=%d\n", 0, pvg_atomic_read(&s->pending_frames));
    }
    (void)qmu_iosfc_present_tick(s->qmu_dev);
}

typedef struct PvgPresentCall {
    PvgState *state;
    PvgPresentCommand *cmd;
} PvgPresentCall;

/* runs with present_lock held, under the command's work */
static void pvg_present_command_call(void *opaque)
{
    PvgPresentCall *call = opaque;
    PvgState *s = call->state;

    switch (call->cmd->kind) {
    case PVG_PRESENT_SCHEDULE:
        pvg_atomic_set(&s->iosfc_bootstrap_active, 1);
        if (!s->present_timer_active) {
            s->present_timer_active = true;
            s->present_next_fire_us = pvg_now_us();
            pthread_cond_signal(&s->present_cond);
            pvg_log(s, "[uniq-vgpu-ml] display frame timer started (%dms interval, present queue)\n",
                    AGFX_DISPLAY_FRAME_INTERVAL_MS);
        } else {
            pvg_present_merge_source_locked(s, false);
        }
        break;
    case PVG_PRESENT_CANCEL:
        pvg_atomic_set(&s->iosfc_bootstrap_active, 0);
        pvg_present_cancel_locked(s);
        break;
    }
}

static void pvg_cond_timedwait_ms(pthread_cond_t *cond, pthread_mutex_t *lock, int64_t ms)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (ms % 1000) * 1000000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000;
    }
    pthread_cond_timedwait(cond, lock, &t);
}

static void *pvg_present_thread(void *opaque)
{
    PvgState *s = opaque;
    const int64_t interval_us = (int64_t)AGFX_DISPLAY_FRAME_INTERVAL_MS * 1000;

    pthread_mutex_lock(&s->present_lock);
    for (;;) {
        PvgPresentCommand *cmd = s->present_cmd_head;
        int64_t now_us, wait_ms;

        if (cmd) {
            PvgPresentCall call = { .state = s, .cmd = cmd };

            s->present_cmd_head = cmd->next;
            if (!s->present_cmd_head) {
                s->present_cmd_tail = NULL;
            }
            /* the serial queue alone mutates the timer/source state */
            pvg_host_work_invoke(&cmd->owner, pvg_present_command_call, &call);
            pvg_host_work_unref(&cmd->owner);
            g_free(cmd);
            continue;
        }
        if (s->present_source_pending) {
            PvgHostWork owner = s->present_source_owner;

            s->present_source_pending = false;
            memset(&s->present_source_owner, 0, sizeof(owner));
            pthread_mutex_unlock(&s->present_lock);
            pvg_host_work_invoke(&owner, pvg_present_on_queue, s);
            pvg_host_work_unref(&owner);
            pthread_mutex_lock(&s->present_lock);
            continue;
        }
        if (s->present_worker_stop) {
            break;
        }
        /* final stop closes only new autonomous ticks */
        if (s->present_roots_stopped || !s->present_timer_active) {
            pthread_cond_wait(&s->present_cond, &s->present_lock);
            continue;
        }
        now_us = pvg_now_us();
        if (s->present_next_fire_us != 0 && now_us >= s->present_next_fire_us) {
            do {
                s->present_next_fire_us += interval_us;
            } while (s->present_next_fire_us <= now_us);
            if (pvg_atomic_read(&s->iosfc_bootstrap_active)) {
                /* the timer merges the present source; it runs later on
                 * the same queue */
                pvg_present_merge_source_locked(s, true);
            }
            continue;
        }
        wait_ms = AGFX_DISPLAY_FRAME_INTERVAL_MS;
        if (s->present_next_fire_us != 0) {
            int64_t delta_us = s->present_next_fire_us - now_us;
            wait_ms = delta_us <= 0 ? 0 : (delta_us + 999) / 1000;
        }
        pvg_cond_timedwait_ms(&s->present_cond, &s->present_lock, wait_ms);
    }
    pthread_mutex_unlock(&s->present_lock);
    return NULL;
}

static void pvg_display_live_takeover(void *ctx)
{
    PvgState *s = ctx;

    if (s && pvg_atomic_read(&s->iosfc_bootstrap_active)) {
        pvg_log(s, "[uniq-vgpu-ml] display_live_takeover: cancel bootstrap presents\n");
        pvg_present_command(s, PVG_PRESENT_CANCEL);
    }
}

/* =========================================================== cursor
 * fork apple_gfx_ml_cursor_*: QMetal's display queue publishes; the device
 * loop converts and announces cursor_changed(); get_cursor() reads it. */
typedef struct PvgCursorGlyphJob {
    PvgState *state;
    uint8_t *pixels;
    uint64_t mapped_length, stride;
    uint32_t width, height, hot_x, hot_y, sum;
} PvgCursorGlyphJob;

typedef struct PvgCursorJob {
    PvgState *state;
    uint32_t display_id;
    bool visible;
} PvgCursorJob;

static void pvg_update_cursor(PvgState *s, uint32_t display_id)
{
    uint32_t packed = 0xffffffffu;
    bool have = s->qmu_dev &&
        qmu_get_display_cursor_position(s->qmu_dev, display_id, &packed) == QMU_OK;

    pthread_mutex_lock(&s->cursor.lock);
    if (have) {
        s->cursor.x = (int16_t)(packed & 0xffffu);
        s->cursor.y = (int16_t)((packed >> 16) & 0xffffu);
    }
    s->cursor.visible = pvg_atomic_read(&s->cursor_show) != 0;
    pthread_mutex_unlock(&s->cursor.lock);
    if (pvg_host_open(s)) {
        s->host_ops->cursor_changed(s->host_ops->host);
    }
}

static void pvg_cursor_glyph_bh(void *opaque)
{
    PvgCursorGlyphJob *job = opaque;
    PvgState *s = job->state;
    uint32_t *data;

    data = g_new(uint32_t, (size_t)job->width * job->height);
    /* Reference copy_GuestBGRA_ToHostBGRA: row y at y * stride, packed rows;
     * QMetal validated (height - 1) * stride + width * 4 <= mapped_length.
     * Same channel conversion as the fork's QEMUCursor (apple-gfx.m). */
    for (uint32_t y = 0; y < job->height; ++y) {
        const uint8_t *src = job->pixels + (size_t)y * job->stride;
        for (uint32_t x = 0; x < job->width; ++x) {
            data[(size_t)y * job->width + x] = ((uint32_t)src[0] << 16u) |
                                               ((uint32_t)src[1] << 8u) |
                                               ((uint32_t)src[2] << 0u) |
                                               ((uint32_t)src[3] << 24u);
            src += 4;
        }
    }
    pvg_log(s, "[uniq-vgpu-ml] cursor_glyph: %ux%u stride=%" PRIu64 " hot=%u,%u sum=0x%08x\n",
            job->width, job->height, job->stride, job->hot_x, job->hot_y, job->sum);
    pthread_mutex_lock(&s->cursor.lock);
    g_free(s->cursor.data);
    s->cursor.data = data;
    s->cursor.width = job->width;
    s->cursor.height = job->height;
    s->cursor.hot_x = job->hot_x;
    s->cursor.hot_y = job->hot_y;
    s->cursor.defined = true;
    s->cursor.serial++;
    pthread_mutex_unlock(&s->cursor.lock);
    pvg_update_cursor(s, s->cursor_display_id);
    g_free(job->pixels);
    g_free(job);
}

static void pvg_cursor_show_bh(void *opaque)
{
    PvgCursorJob *job = opaque;
    PvgState *s = job->state;

    s->cursor_display_id = job->display_id;
    pvg_log(s, "[uniq-vgpu-ml] cursor_show: display=%u visible=%d\n", job->display_id,
            job->visible ? 1 : 0);
    pvg_update_cursor(s, job->display_id);
    g_free(job);
}

static void pvg_cursor_move_bh(void *opaque)
{
    PvgCursorJob *job = opaque;
    PvgState *s = job->state;

    s->cursor_display_id = job->display_id;
    pvg_log(s, "[uniq-vgpu-ml] cursor_move: display=%u\n", job->display_id);
    pvg_update_cursor(s, job->display_id);
    g_free(job);
}

static void pvg_cursor_glyph(void *ctx, const void *pixels, uint64_t mapped_length,
                             uint64_t stride, uint32_t width, uint32_t height,
                             uint32_t hot_x, uint32_t hot_y, uint32_t sum)
{
    PvgState *s = ctx;
    PvgCursorGlyphJob *job;

    if (!s || !pixels || mapped_length == 0) {
        return;
    }
    job = g_new0(PvgCursorGlyphJob, 1);
    job->state = s;
    job->pixels = g_memdup2(pixels, mapped_length);
    job->mapped_length = mapped_length;
    job->stride = stride;
    job->width = width;
    job->height = height;
    job->hot_x = hot_x;
    job->hot_y = hot_y;
    job->sum = sum;
    pvg_schedule_host_bh(s, pvg_cursor_glyph_bh, job);
}

static void pvg_cursor_show(void *ctx, uint32_t display_id, int visible)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (!s) {
        return;
    }
    /* publish before scheduling: a pending update reads the current flag */
    pvg_atomic_set(&s->cursor_show, visible != 0);
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = display_id;
    job->visible = visible != 0;
    pvg_schedule_host_bh(s, pvg_cursor_show_bh, job);
}

static void pvg_cursor_move(void *ctx, uint32_t display_id)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (!s) {
        return;
    }
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = display_id;
    pvg_schedule_host_bh(s, pvg_cursor_move_bh, job);
}

/* =========================================================== VRAM */
static int pvg_read_vram(void *ctx, uint64_t vram_offset, void *buf, size_t size)
{
    PvgState *s = ctx;

    if (!s->vram || vram_offset > s->vram_size || size > s->vram_size - vram_offset) {
        return -1;
    }
    memcpy(buf, s->vram + vram_offset, size);
    return 0;
}

/* =========================================================== MMIO (BAR0) */
static const char *pvg_mmio_offset_name(uint64_t offset)
{
    switch ((uint32_t)offset) {
    case PVG_REG_FIFO_ENABLE: return "FIFO_ENABLE";
    case PVG_REG_FIFO_SIZE: return "FIFO_SIZE";
    case PVG_REG_FIFO_WRITE: return "FIFO_WRITE";
    case PVG_REG_FIFO_READ: return "FIFO_READ";
    case PVG_REG_FIFO_OFFSET: return "FIFO_OFFSET";
    case PVG_REG_SHARED_STATE_PFN: return "SHARED_STATE_PFN";
    case PVG_REG_KICK: return "KICK";
    case PVG_REG_EVENT_STAMPS: return "EVENT_STAMPS";
    case PVG_REG_DISPLAY_IRQ: return "DISPLAY_IRQ";
    case PVG_REG_PENDING_COMP: return "PENDING_COMP";
    case PVG_REG_RESUME_CHILD_FIFO: return "RESUME_CHILD_FIFO";
    case PVG_REG_FAULT_STATUS: return "FAULT_STATUS";
    case PVG_REG_FIFO_PFN: return "FIFO_PFN";
    case PVG_REG_PROTOCOL_VERSION: return "PROTOCOL_VERSION";
    case PVG_REG_IOSFC_ENABLE: return "IOSFC_ENABLE";
    case PVG_REG_IOSFC_CAPS: return "IOSFC_CAPS";
    case PVG_REG_IOSFC_CMD: return "IOSFC_CMD";
    case PVG_REG_IOSFC_DATA: return "IOSFC_DATA";
    case PVG_REG_IOSFC_TASK_PFN: return "IOSFC_TASK_PFN";
    case PVG_REG_IOSFC_TASK_SIZE: return "IOSFC_TASK_SIZE";
    case PVG_REG_IOSFC_MAP_FLAGS: return "IOSFC_MAP_FLAGS";
    case PVG_REG_IOSFC_MAP_ADDR: return "IOSFC_MAP_ADDR";
    case PVG_REG_DISPLAY_DOORBELL: return "DISPLAY_DOORBELL";
    case PVG_REG_IOSFC_RESULT: return "IOSFC_RESULT";
    case PVG_REG_DISPLAY_PORT_COUNT: return "DISPLAY_PORT_COUNT";
    default: return "OTHER";
    }
}

/* fork agfx_log_mmio_roundtrip (QMU_DIAG_MMIO_ROUNDTRIP, QMU_DIAG_MMIO_ALL) */
static void pvg_log_mmio_roundtrip(PvgState *s, const char *where, uint64_t offset,
                                   uint64_t value, unsigned size)
{
    if (!pvg_diag_mmio_roundtrip) {
        return;
    }
    if (!pvg_diag_mmio_all) {
        switch ((uint32_t)offset) {
        case PVG_REG_FIFO_WRITE: case PVG_REG_FIFO_READ: case PVG_REG_KICK:
        case PVG_REG_EVENT_STAMPS: case PVG_REG_DISPLAY_IRQ: case PVG_REG_PENDING_COMP:
        case PVG_REG_RESUME_CHILD_FIFO:
            break;
        default:
            return;
        }
    }
    pvg_log(s, "[uniq-vgpu-ml] DIAG_MMIO_ROUNDTRIP where=%s ts_ns=%llu tid=0x%lx job=%p "
            "off=0x%llx reg=%s value=0x%llx size=%u mmio_wait=%d\n", where,
            (unsigned long long)pvg_now_us() * 1000ULL, (unsigned long)pthread_self(),
            NULL, (unsigned long long)offset, pvg_mmio_offset_name(offset),
            (unsigned long long)value, size, 0);
}

typedef struct PvgMmioCall {
    PvgState *state;
    uint32_t offset;
    uint64_t value;
    unsigned size;
} PvgMmioCall;

static void pvg_mmio_read_call(void *opaque)
{
    PvgMmioCall *call = opaque;

    pvg_log_mmio_roundtrip(call->state, "caller_read_begin", call->offset, 0, call->size);
    call->value = qmu_mmio_read(call->state->qmu_dev, call->offset, call->size);
    pvg_log_mmio_roundtrip(call->state, "caller_read_return", call->offset, call->value,
                           call->size);
}

/* fork agfx_mmio_write_original minus the agfx-io hop: the write runs on
 * the vfio-user thread; KICK/FIFO_WRITE stay posted inside QMetal, every other
 * register first orders after queued doorbells (qmu_mmio_write). */
static void pvg_mmio_write_call(void *opaque)
{
    PvgMmioCall *call = opaque;
    PvgState *s = call->state;

    pvg_log_mmio_roundtrip(s, "caller_write_enqueue", call->offset, call->value, call->size);
    qmu_mmio_write(s->qmu_dev, call->offset, call->value, call->size);
    pvg_log_mmio_roundtrip(s, "caller_write_return", call->offset, call->value, call->size);
    /* scheduleFramePresents is owned by the wrapper: the first MAP_ADDR
     * starts the timer, later ones merge one tick; IOSFC_ENABLE=0 cancels. */
    if (call->offset == PVG_REG_IOSFC_MAP_ADDR && call->value != 0) {
        pvg_present_command(s, PVG_PRESENT_SCHEDULE);
    } else if (call->offset == PVG_REG_IOSFC_ENABLE && call->value == 0) {
        pvg_present_command(s, PVG_PRESENT_CANCEL);
    }
}

static bool pvg_mmio_admit(PvgState *s, PvgHostWork *owner)
{
    static bool reported;

    if (!s->retired && s->qmu_dev) {
        *owner = pvg_host_work_ref(s, true);
        if (owner->work) {
            return true;
        }
    }
    if (!reported) {
        reported = true;
        pvg_log(s, "[uniq-vgpu-ml][mmio][ERROR] access after the device stopped; "
                "reads return all-ones, writes are dropped\n");
    }
    return false;
}

static uint32_t pvg_mmio_read(PvgState *s, uint32_t offset)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .size = 4 };

    if (!pvg_mmio_admit(s, &owner)) {
        return 0xffffffffu;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_read_call, &call);
    pvg_host_work_unref(&owner);
    return (uint32_t)call.value;
}

static void pvg_mmio_write(PvgState *s, uint32_t offset, uint32_t value)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .value = value, .size = 4 };

    if (!pvg_mmio_admit(s, &owner)) {
        return;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_write_call, &call);
    pvg_host_work_unref(&owner);
}

/* D-ARM64-MAPPER-64: QMetal's IOSurface-mapper window (QMetal src/unified/qmu_iosurface_mapper.h WINDOW_BASE/END;
 * the arm bridge maps the stock mapper's register page +0x1000 onto BAR0 0x1230) holds 64-bit registers at an
 * 8-byte stride.  The stock arm64e mapper accesses them with single 64-bit loads and stores
 * (IOSurfaceParavirtMapperDevice::start, AppleParavirtIOSurface 25G342 0x6ca0-0x6cd0: ldr FEATURES, str + ldr
 * DESC_ENABLE, exact compare), so an 8-byte access there is ONE 64-bit register access, served as such by QMetal
 * (qmu_mmio_read/write size 8).  Every other BAR0 range keeps 4-byte registers (an 8-byte access = two dwords). */
#define PVG_MAPPER_WINDOW_BASE 0x1230u
#define PVG_MAPPER_WINDOW_END  0x1268u

static bool pvg_mapper_window_qword(loff_t off, size_t count)
{
    return count == 8 && (uint64_t)off >= PVG_MAPPER_WINDOW_BASE &&
           (uint64_t)off + 8 <= PVG_MAPPER_WINDOW_END;
}

static uint64_t pvg_mmio_read64(PvgState *s, uint32_t offset)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .size = 8 };

    if (!pvg_mmio_admit(s, &owner)) {
        return ~0ull;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_read_call, &call);
    pvg_host_work_unref(&owner);
    return call.value;
}

static void pvg_mmio_write64(PvgState *s, uint32_t offset, uint64_t value)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .value = value, .size = 8 };

    if (!pvg_mmio_admit(s, &owner)) {
        return;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_write_call, &call);
    pvg_host_work_unref(&owner);
}

/* BAR0, on the host's vfio-user thread. Fork MemoryRegionOps: valid 4..8
 * bytes, aligned, impl 4 bytes little-endian (an 8-byte access is the low
 * dword at offset, then the high dword at offset + 4), except the 64-bit
 * IOSurface-mapper window (pvg_mapper_window_qword). Invalid accesses read
 * 0 and drop writes, as QEMU does for a rejected access. */
static inline void pvg_fw_identity_bar0(PvgState *s, loff_t off, bool is_write);

static ssize_t pvg_core_bar0(void *priv, char *buf, size_t count, loff_t off, bool is_write)
{
    PvgState *s = priv;
    static uint64_t invalid;

    if (s->producers_stuck) {
        if (!is_write) memset(buf, 0xff, count);
        return (ssize_t)count;
    }
    pvg_fw_identity_bar0(s, off, is_write);
    if (off < 0 || (count != 4 && count != 8) || ((uint64_t)off & (count - 1)) ||
        (uint64_t)off + count > UNIQ_VGPU_ML_MMIO_SIZE) {
        if (!is_write) {
            memset(buf, 0, count);
        }
        if (++invalid <= AGFX_LOG_INITIAL_COUNT || invalid % AGFX_LOG_INTERVAL == 0) {
            pvg_log(s, "[uniq-vgpu-ml][mmio][WARN] invalid %s off=0x%llx size=%zu (#%" PRIu64 ")\n",
                    is_write ? "write" : "read", (unsigned long long)off, count, invalid);
        }
        return (ssize_t)count;
    }
    if (pvg_mapper_window_qword(off, count)) {
        uint64_t q;

        if (is_write) {
            memcpy(&q, buf, 8);
            pvg_mmio_write64(s, (uint32_t)off, q);
        } else {
            q = pvg_mmio_read64(s, (uint32_t)off);
            memcpy(buf, &q, 8);
        }
        return (ssize_t)count;
    }
    for (size_t i = 0; i < count; i += 4) {
        uint32_t v;

        if (is_write) {
            memcpy(&v, buf + i, 4);
            pvg_mmio_write(s, (uint32_t)off + i, v);
        } else {
            if (s->irq_mode != PVG_IRQ_MODE_MSI && pvg_intx_ack_source((uint32_t)off + i) >= 0) {
                /* D-ARM64-INTX: the handler's acknowledgement, recorded before the read is served */
                pthread_mutex_lock(&s->irq_lock);
                pvg_irq_line_bar0_read(&s->irq_line, (uint32_t)off + i);
                pthread_mutex_unlock(&s->irq_lock);
            }
            v = pvg_mmio_read(s, (uint32_t)off + i);
            memcpy(buf + i, &v, 4);
        }
    }
    return (ssize_t)count;
}

/* =========================================================== QMetal peers */
enum PvgInstallOutcome { PVG_INSTALLED, PVG_RETURNED_FAILURE, PVG_RETAINED };

/* result < 0: the marker has no result field (fork
 * agfx_ordinary_physical_retained); else as agfx_ordinary_task_memory_retained */
static void G_GNUC_NORETURN pvg_retained_forever(const char *what, const char *stage,
                                                 int64_t result)
{
    /* A known failed disposition is terminal evidence: the owners are kept,
     * nothing is retried or freed (fork: an endless main loop). */
    if (result < 0) {
        fprintf(stderr, "%s stage=%s outcome=UNRETURNED owners_preserved=1\n", what, stage);
    } else {
        fprintf(stderr, "%s stage=%s result=%u outcome=UNRETURNED owners_preserved=1\n",
                what, stage, (uint32_t)result);
    }
    fflush(stderr);
    for (;;) {
        pause();
    }
}

static int pvg_negotiate_peers(PvgState *s)
{
    const struct qmu_private_ordinary_physical_capture_v2 *physical =
        qmu_get_private_ordinary_physical_capture_v2 ?
        qmu_get_private_ordinary_physical_capture_v2() : NULL;

    if (!physical || physical->version != QMU_PRIVATE_ORDINARY_PHYSICAL_CAPTURE_V2_VERSION ||
        physical->struct_size != sizeof(*physical) || !physical->prepare ||
        !physical->install || !physical->dispose_returned || !physical->destroy_returned) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Missing exact private ordinary physical "
                "capture peer\n");
        return -ENOTSUP;
    }
    s->ordinary_physical_peer = physical;
    if (qmu_get_private_ordinary_task_memory_v1) {
        const struct qmu_private_ordinary_task_memory_v1 *peer =
            qmu_get_private_ordinary_task_memory_v1();

        if (!peer || peer->version != QMU_PRIVATE_ORDINARY_TASK_MEMORY_V1_VERSION ||
            peer->struct_size != sizeof(*peer) || !peer->prepare || !peer->install ||
            !peer->dispose_returned) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Mismatched private ordinary "
                    "task-memory peer\n");
            return -ENOTSUP;
        }
        s->ordinary_task_memory_peer = peer;
    }
    if (qmu_get_private_mapped_transport_v1) {
        const struct qmu_private_mapped_transport_v1 *api =
            qmu_get_private_mapped_transport_v1();

        if (!api || api->version != QMU_PRIVATE_MAPPED_TRANSPORT_V1_VERSION ||
            api->struct_size != sizeof(*api) || !api->install) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Mismatched private mapped-transport "
                    "peer\n");
            return -ENOTSUP;
        }
        s->mapped_transport_peer = api;
    }
    if (qmu_get_private_guest_ram_region_v1) {
        const struct qmu_private_guest_ram_region_v1 *api = qmu_get_private_guest_ram_region_v1();

        if (!api || api->version != QMU_PRIVATE_GUEST_RAM_REGION_V1_VERSION ||
            api->struct_size != sizeof(*api) || !api->install) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Mismatched private guest-RAM region "
                    "peer\n");
            return -ENOTSUP;
        }
        s->guest_ram_region_peer = api;
    }
    return 0;
}

/* fork agfx_destroy_ordinary_physical: the V2 owned destroy of the Session */
static void pvg_destroy_ordinary_physical(PvgState *s)
{
    g_assert(s->qmu_dev && s->ordinary_physical_peer);
    if (!s->ordinary_physical_peer->destroy_returned(s->ordinary_physical_receipt,
                                                     s->qmu_dev)) {
        pvg_retained_forever("AGFX_ORDINARY_PHYSICAL_RETAINED", "destroy", -1);
    }
    s->qmu_dev = NULL;
}

static enum PvgInstallOutcome pvg_install_ordinary_physical(PvgState *s)
{
    const struct qmu_private_ordinary_physical_capture_v2 *peer = s->ordinary_physical_peer;
    struct qmu_ordinary_physical_handoff_v2 handoff = { 0 };
    uint32_t result;

    if (!agfx_ordinary_physical_context_create(s) ||
        !agfx_ordinary_physical_context_acquire(s->ordinary_physical_context, &handoff)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Cannot acquire ordinary physical context\n");
        return PVG_RETURNED_FAILURE;
    }
    s->ordinary_physical_receipt = peer->prepare(s->qmu_dev, &handoff);
    if (!s->ordinary_physical_receipt) {
        agfx_ordinary_physical_context_release(handoff.acquired_context);
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Ordinary physical prepare returned no "
                "receipt\n");
        return PVG_RETURNED_FAILURE;
    }
    result = peer->install(s->ordinary_physical_receipt);
    if (result == QMU_ORDINARY_PHYSICAL_V2_INSTALLED) {
        return PVG_INSTALLED;
    }
    agfx_ordinary_physical_context_stop(s->ordinary_physical_context);
    if (result != QMU_ORDINARY_PHYSICAL_V2_REJECTED ||
        !peer->dispose_returned(s->ordinary_physical_receipt)) {
        fprintf(stderr, "AGFX_ORDINARY_PHYSICAL_RETAINED stage=install result=%u "
                "outcome=UNRETURNED owners_preserved=1\n", result);
        fflush(stderr);
        return PVG_RETAINED;
    }
    s->ordinary_physical_receipt = NULL;
    pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Ordinary physical install returned rejection\n");
    return PVG_RETURNED_FAILURE;
}

static bool pvg_install_ordinary_physical_comparison(PvgState *s)
{
    const struct qmu_private_ordinary_physical_comparison_v1 *peer;
    struct qmu_ordinary_physical_comparison_handoff_v1 handoff = {
        .version = QMU_PRIVATE_ORDINARY_PHYSICAL_COMPARISON_V1_VERSION,
        .struct_size = sizeof(handoff),
        .memory_ctx_identity = s,
        .physical_context_identity = s->ordinary_physical_context,
        .compare = agfx_ordinary_physical_compare,
    };

    if (!qmu_get_private_ordinary_physical_comparison_v1) {
        return true;   /* older paired peer: comparison unavailable */
    }
    peer = qmu_get_private_ordinary_physical_comparison_v1();
    if (!peer || peer->version != QMU_PRIVATE_ORDINARY_PHYSICAL_COMPARISON_V1_VERSION ||
        peer->struct_size != sizeof(*peer) || !peer->install ||
        !peer->install(s->qmu_dev, &handoff)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Cannot install exact optional physical "
                "comparison peer\n");
        return false;
    }
    return true;
}

static bool pvg_task_memory_callbacks_complete(PvgState *s, const qmu_extended_callbacks *cb)
{
    return cb->abi_magic == QMU_EXTENDED_CALLBACKS_ABI_MAGIC &&
           cb->abi_version == QMU_EXTENDED_ABI_VERSION &&
           cb->struct_size == sizeof(*cb) && cb->user_ctx == s &&
           cb->map_gpa && cb->unmap_gpa && cb->read_memory &&
           cb->mark_mapped_memory_dirty && cb->eeee_task_allocate &&
           cb->eeee_task_remap_shared_fixed_overwrite &&
           cb->eeee_task_protect && cb->eeee_task_deallocate &&
           cb->eeee_task_host_page_size && cb->eeee_task_rcu_enter &&
           cb->eeee_task_rcu_leave && cb->eeee_task_lock &&
           cb->eeee_task_unlock && cb->eeee_task_translate &&
           cb->eeee_task_direct && cb->eeee_task_ram_pointer &&
           cb->eeee_task_region_ref && cb->eeee_task_region_unref &&
           cb->eeee_task_publish && cb->eeee_task_remove &&
           cb->eeee_task_host_write && cb->eeee_task_fatal;
}

static void pvg_task_memory_stop_acquiring(void *opaque)
{
    agfx_eeee_native_context_stop_acquiring(opaque);
}

static enum PvgInstallOutcome pvg_install_ordinary_task_memory(PvgState *s)
{
    const struct qmu_private_ordinary_task_memory_v1 *peer = s->ordinary_task_memory_peer;
    struct qmu_ordinary_task_memory_handoff_v1 handoff = {
        .version = QMU_PRIVATE_ORDINARY_TASK_MEMORY_V1_VERSION,
        .struct_size = sizeof(handoff),
        .profile = QMU_ORDINARY_TASK_MEMORY_LEGACY_CALLBACKS,
    };

    if (!peer) {
        return PVG_INSTALLED;
    }
    s->ordinary_task_memory_context = agfx_eeee_native_context_create(s);
    if (!s->ordinary_task_memory_context) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Cannot create ordinary CPU facilities "
                "context\n");
        return PVG_RETURNED_FAILURE;
    }
    if (!agfx_eeee_native_context_acquire(s->ordinary_task_memory_context, &handoff.facilities)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Cannot acquire ordinary CPU facilities "
                "context\n");
        return PVG_RETURNED_FAILURE;
    }
    handoff.acquired_context = s->ordinary_task_memory_context;
    handoff.release_context = agfx_eeee_native_context_release;
    handoff.stop_acquiring = pvg_task_memory_stop_acquiring;
    handoff.memory_ctx_identity = s;
    if (!pvg_task_memory_callbacks_complete(s, &handoff.facilities)) {
        agfx_eeee_native_context_release(handoff.acquired_context);
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Incomplete ordinary CPU facilities "
                "acquisition\n");
        return PVG_RETURNED_FAILURE;
    }
    s->ordinary_task_memory_receipt = peer->prepare(s->qmu_dev, &handoff);
    if (!s->ordinary_task_memory_receipt) {
        agfx_eeee_native_context_release(handoff.acquired_context);
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Ordinary task-memory prepare returned no "
                "receipt\n");
        return PVG_RETURNED_FAILURE;
    }
    s->ordinary_task_memory_install_result = peer->install(s->ordinary_task_memory_receipt);
    if (s->ordinary_task_memory_install_result == QMU_ORDINARY_TASK_MEMORY_INSTALLED) {
        return PVG_INSTALLED;
    }
    agfx_eeee_native_context_stop_acquiring(s->ordinary_task_memory_context);
    if (s->ordinary_task_memory_install_result != QMU_ORDINARY_TASK_MEMORY_REJECTED) {
        return PVG_RETAINED;
    }
    pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Ordinary task-memory install returned "
            "rejection\n");
    return PVG_RETURNED_FAILURE;
}

static void pvg_return_ordinary_task_memory_after_destroy(PvgState *s)
{
    g_assert(!s->qmu_dev);
    if (s->ordinary_task_memory_receipt) {
        if (!s->ordinary_task_memory_peer->dispose_returned(s->ordinary_task_memory_receipt)) {
            pvg_retained_forever("AGFX_ORDINARY_TASK_MEMORY_RETAINED", "dispose_after_destroy",
                                 s->ordinary_task_memory_install_result);
        }
        s->ordinary_task_memory_receipt = NULL;
    }
    if (s->ordinary_task_memory_context) {
        if (!agfx_eeee_native_context_retire(s->ordinary_task_memory_context)) {
            pvg_retained_forever("AGFX_ORDINARY_TASK_MEMORY_RETAINED", "context_retire",
                                 s->ordinary_task_memory_install_result);
        }
        s->ordinary_task_memory_context = NULL;
    }
}

/* Before any FIFO ingress; a rejection keeps the callback path. */
static void pvg_install_mapped_transport(PvgState *s)
{
    struct qmu_mapped_transport_provider_v1 provider = {
        .version = QMU_PRIVATE_MAPPED_TRANSPORT_V1_VERSION,
        .struct_size = sizeof(provider),
        .contract = QMU_MAPPED_TRANSPORT_RETAINED_RAM_V1,
        .ctx = s,
        .map_retained = pvg_map_retained,
        .topology_sequence = pvg_topology_sequence,
    };

    if (!s->mapped_transport_peer) {
        return;
    }
    s->mapped_transport_installed =
        s->mapped_transport_peer->install(s->qmu_dev, &provider) == QMU_MAPPED_TRANSPORT_INSTALLED;
    if (!s->mapped_transport_installed) {
        pvg_log(s, "[uniq-vgpu-ml][WARN] uniq-vgpu-ml: mapped transport rejected; callback path\n");
    }
}

/* ML-SGR-2: region bounds for QMetal's guest-RAM chunk maps.  Optional: an
 * absent getter or a rejection only keeps QMetal's chunk cache off. */
static void pvg_install_guest_ram_region(PvgState *s)
{
    struct qmu_guest_ram_region_provider_v1 provider = {
        .version = QMU_PRIVATE_GUEST_RAM_REGION_V1_VERSION,
        .struct_size = sizeof(provider),
        .ctx = s,
        .region = pvg_guest_ram_region,
    };

    if (!s->guest_ram_region_peer) {
        return;
    }
    s->guest_ram_region_installed =
        s->guest_ram_region_peer->install(s->qmu_dev, &provider) == QMU_GUEST_RAM_REGION_INSTALLED;
    if (!s->guest_ram_region_installed) {
        pvg_log(s, "[uniq-vgpu-ml][WARN] uniq-vgpu-ml: guest-RAM region provider rejected\n");
    }
}

/* Task-memory install failure: retire what was installed, in reverse order
 * (fork realize fail path). */
static void pvg_unwind_session(PvgState *s)
{
    agfx_eeee_native_context_stop_acquiring(s->ordinary_task_memory_context);
    agfx_ordinary_physical_context_stop(s->ordinary_physical_context);
    pvg_destroy_ordinary_physical(s);
    pvg_return_ordinary_task_memory_after_destroy(s);
    if (s->ordinary_physical_receipt) {
        if (!s->ordinary_physical_peer->dispose_returned(s->ordinary_physical_receipt)) {
            pvg_retained_forever("AGFX_ORDINARY_PHYSICAL_RETAINED",
                                 "startup_dispose_after_destroy", -1);
        }
        s->ordinary_physical_receipt = NULL;
    }
    agfx_ordinary_physical_context_retire(s->ordinary_physical_context);
}

/* =========================================================== stop phase
 * fork agfx_stop_phase + agfx_cleanup_notifier: stop every producer that can
 * call into or run inside the library before the process exits, so library
 * finalizers never run with live users (d441). */
static void pvg_stop_phase(PvgState *s)
{
    qmu_status status;

    if (s->stop_phase_done || !s->qmu_dev) {
        return;
    }
    /* guest MMIO ingress: served on this same thread, now closed */
    s->retired = true;

    /* close autonomous wrapper roots, not the accepted-control executor */
    pthread_mutex_lock(&s->present_lock);
    s->present_roots_stopped = true;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);

    /* The device loop keeps running jobs while this waits (the fork pumped
     * the main loop for the same reason). */
    status = qmu_session_quiesce_host_callback_producers_deferred(s->qmu_dev);
    qmu_session_rethrow_quiesce(s->qmu_dev);
    if (status != QMU_OK) {
        /* never authorizes teardown: owners stay; the watchdog decides */
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] stop phase: Session quiesce status=%d\n",
                (int)status);
        fflush(stderr);
        for (;;) {
            pause();
        }
    }
    g_assert(!s->deferred_frame_owner.state);

    pthread_mutex_lock(&s->present_lock);
    s->present_worker_stop = true;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);
    if (s->present_started) {
        pthread_join(s->present_thread, NULL);
        s->present_started = false;
    }
    pthread_mutex_lock(&s->present_lock);
    pvg_present_cancel_locked(s);
    pthread_mutex_unlock(&s->present_lock);

    if (s->render_started) {
        pthread_mutex_lock(&s->render_lock);
        s->render_stop = true;
        pthread_cond_broadcast(&s->render_cond);
        pthread_mutex_unlock(&s->render_lock);
        for (int i = 0; i < s->render_nstarted; i++) {
            pthread_join(s->render_threads[i], NULL);
        }
        s->render_nstarted = 0;
        s->render_started = false;
    }
    s->stop_phase_done = true;
}

typedef struct PvgQuitWatchdog {
    bool done;
} PvgQuitWatchdog;

static void *pvg_quit_notice_thread(void *opaque)
{
    bool *delivered = opaque;

    fprintf(stderr, "[uniq-vgpu-ml] [ERROR] quit stop phase did not finish in %d ms, "
            "exit without finalizers\n", AGFX_QUIT_STOP_LIMIT_MS);
    fflush(stderr);
    pvg_atomic_set(delivered, true);
    return NULL;
}

static void G_GNUC_NORETURN pvg_quit_fail(void)
{
    static bool delivered;
    pthread_t notice;
    const int64_t limit = pvg_now_us() + (int64_t)AGFX_QUIT_NOTICE_LIMIT_MS * 1000;

    if (pthread_create(&notice, NULL, pvg_quit_notice_thread, &delivered) == 0) {
        pthread_detach(notice);
        while (!pvg_atomic_read(&delivered) && pvg_now_us() < limit) {
            usleep(10 * 1000);
        }
    }
    _exit(EXIT_FAILURE);
}

static void *pvg_quit_watchdog_thread(void *opaque)
{
    PvgQuitWatchdog *watchdog = opaque;
    const int64_t limit = pvg_now_us() + (int64_t)AGFX_QUIT_STOP_LIMIT_MS * 1000;

    while (!pvg_atomic_read(&watchdog->done)) {
        if (pvg_now_us() >= limit) {
            pvg_quit_fail();
        }
        usleep(50 * 1000);
    }
    return NULL;
}

/* fork agfx_cleanup_notifier: the quit stop phase, bounded by a watchdog */
static void pvg_quit_stop(PvgState *s)
{
    PvgQuitWatchdog *watchdog;
    pthread_t thread;
    qmu_status status;
    const int64_t begin = pvg_now_us();

    if (!s->qmu_dev || s->stop_phase_done) {
        return;
    }
    s->exiting = true;
    watchdog = g_new0(PvgQuitWatchdog, 1);   /* heap: survives an escaping stop */
    if (pthread_create(&thread, NULL, pvg_quit_watchdog_thread, watchdog) != 0) {
        _exit(EXIT_FAILURE);
    }
    fprintf(stderr, "[uniq-vgpu-ml] quit stop phase begin\n");
    pvg_stop_phase(s);
    status = qmu_session_finish_retirement_for_exit(s->qmu_dev);
    if (status != QMU_OK) {
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] retirement worker not finished "
                "after stop, status=%d, exit without finalizers\n", (int)status);
        _exit(EXIT_FAILURE);
    }
    fprintf(stderr, "[uniq-vgpu-ml] quit stop phase done ms=%lld\n",
            (long long)((pvg_now_us() - begin) / 1000));
    pvg_atomic_set(&watchdog->done, true);
    pthread_join(thread, NULL);
    g_free(watchdog);
}

/* =========================================================== args */
static bool pvg_parse_bool(const char *v, bool *out)
{
    if (!strcmp(v, "on") || !strcmp(v, "1") || !strcmp(v, "true") || !strcmp(v, "yes")) {
        *out = true;
    } else if (!strcmp(v, "off") || !strcmp(v, "0") || !strcmp(v, "false") || !strcmp(v, "no")) {
        *out = false;
    } else {
        return false;
    }
    return true;
}

static bool pvg_parse_u32(const char *v, uint32_t *out)
{
    char *end = NULL;
    unsigned long n;

    errno = 0;
    n = strtoul(v, &end, 0);
    if (errno || end == v || *end || n > UINT32_MAX) {
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

static int pvg_parse_args(PvgState *s, const char *args)
{
    char *copy, *save = NULL;
    int r = 0;

    if (!args || !args[0]) {
        return 0;
    }
    copy = strdup(args);                 /* item 8: checked (probe and create from a record parse these args) */
    if (!copy) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] no memory for the plugin args\n");
        return -ENOMEM;
    }
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *val = strchr(tok, '=');
        bool ok;

        if (!val) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] arg '%s' has no value\n", tok);
            r = -EINVAL;
            break;
        }
        *val++ = 0;
        if (!strcmp(tok, "xres")) {
            ok = pvg_parse_u32(val, &s->display_width);
        } else if (!strcmp(tok, "yres")) {
            ok = pvg_parse_u32(val, &s->display_height);
        } else if (!strcmp(tok, "vram_size_mb") || !strcmp(tok, "vram")) {
            ok = pvg_parse_u32(val, &s->vram_size_mb);
        } else if (!strcmp(tok, "debug")) {
            ok = pvg_parse_u32(val, &s->debug_level);
        } else if (!strcmp(tok, "vsync")) {
            ok = pvg_parse_bool(val, &s->vsync_enabled);
        } else if (!strcmp(tok, "direct_scanout")) {
            ok = pvg_parse_bool(val, &s->direct_scanout);
        } else if (!strcmp(tok, "spirv_cache_dir")) {
            g_free(s->spirv_cache_dir);
            s->spirv_cache_dir = strdup(val);
            ok = s->spirv_cache_dir != NULL;
        } else if (!strcmp(tok, "device-id") || !strcmp(tok, "x-pci-device-id")) {
            ok = pvg_parse_u32(val, &s->pci_device_id) && s->pci_device_id <= 0xffff;
        } else if (!strcmp(tok, "vendor-id") || !strcmp(tok, "x-pci-vendor-id")) {
            ok = pvg_parse_u32(val, &s->pci_vendor_id) && s->pci_vendor_id <= 0xffff;
        } else if (!strcmp(tok, "fw-vendor-id")) {
            ok = pvg_parse_u32(val, &s->fw_vendor_id) && s->fw_vendor_id <= 0xffff &&
                 s->fw_vendor_id != 0xffff;
            s->fw_identity = true;
        } else if (!strcmp(tok, "fw-device-id")) {
            ok = pvg_parse_u32(val, &s->fw_device_id) && s->fw_device_id <= 0xffff;
            s->fw_identity = true;
        } else if (!strcmp(tok, "guest-page-shift")) {
            ok = pvg_parse_u32(val, &s->guest_page_shift) &&
                 (s->guest_page_shift == 12 || s->guest_page_shift == 14);
#ifndef QMU_EXTENDED_CONFIG_HAS_GUEST_PAGE_SHIFT
            if (ok && s->guest_page_shift != 12) {
                pvg_log(s, "[uniq-vgpu-ml] [ERROR] guest-page-shift=%u needs a QMetal header with "
                        "qmu_extended_config::guest_page_shift (ARM64-PVG-PFN-01)\n", s->guest_page_shift);
                ok = false;
            }
#endif
        } else if (!strcmp(tok, "irq")) {
            /* D-ARM64-INTX: msi (default), intx, auto */
            ok = true;
            if (!strcmp(val, "msi")) s->irq_mode = PVG_IRQ_MODE_MSI;
            else if (!strcmp(val, "intx")) s->irq_mode = PVG_IRQ_MODE_INTX;
            else if (!strcmp(val, "auto")) s->irq_mode = PVG_IRQ_MODE_AUTO;
            else ok = false;
        } else if (!strcmp(tok, "log")) {
            ok = !strcmp(val, "stderr") || !strcmp(val, "host");
            s->log_to_host = !strcmp(val, "host");
            __atomic_store_n(&pvg_log_context.sink, s->log_to_host ? UVG_LOG_HOST : UVG_LOG_STDERR, __ATOMIC_RELAXED);
            if (pvg_log_context.select_sink)
                pvg_log_context.select_sink(pvg_log_context.cookie, s->log_to_host ? UVG_LOG_HOST : UVG_LOG_STDERR);
        } else if (!strcmp(tok, "exit-on-disconnect")) {
            ok = pvg_parse_bool(val, &s->exit_on_disconnect);
        } else if (!strcmp(tok, "display-modes")) {
            ok = !strcmp(val, "follow") || !strcmp(val, "fixed");
            s->display_modes_follow = !strcmp(val, "follow");
        } else if (!strcmp(tok, "display-ppi")) {
            if (!pvg_display_ppi_parse(val, &s->display_ppi)) {
                pvg_log(s, "[uniq-vgpu-ml] [ERROR] display-ppi='%s': pixels per inch must be a whole "
                        "number of at least 1 (as VZMacGraphicsDisplayConfiguration requires)\n", val);
                r = -EINVAL;
                break;
            }
        } else {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] unknown arg '%s'\n", tok);
            r = -EINVAL;
            break;
        }
        if (!ok) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] bad value '%s' for arg '%s'\n", val, tok);
            r = -EINVAL;
            break;
        }
    }
    g_free(copy);
    if (!r && (!s->display_width || !s->display_height || s->display_width > 0xffff ||
               s->display_height > 0xffff || !s->vram_size_mb)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] bad mode %ux%u or VRAM %u MiB\n",
                s->display_width, s->display_height, s->vram_size_mb);
        r = -EINVAL;
    }
    if (!r && s->display_ppi) {
        qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
        qmu_display_settings settings;
        uint32_t count;

        if (pvg_display_configured_install(s->display_width, s->display_height, s->display_ppi, modes,
                                           &count, &settings) != 1) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] display-ppi=%u: %ux%u has a physical size above the "
                    "display page's %u mm\n", s->display_ppi, s->display_width, s->display_height,
                    PVG_DISPLAY_PAGE_MM_MAX);
            r = -EINVAL;
        }
    }
    return r;
}

/* =========================================================== realize */
typedef struct PvgModeCall {
    PvgState *state;
} PvgModeCall;

static void pvg_initial_mode_call(void *opaque)
{
    PvgState *s = ((PvgModeCall *)opaque)->state;

    pvg_apply_mode_change(s, s->display_width, s->display_height,
                          s->fb_iosurface_pixel_format, s->fb_protection_requirements);
    s->rendering_frame_width = s->fb_width;
    s->rendering_frame_height = s->fb_height;
}

/* Keep the boot libmlapi mapped for the life of the process: QMetal's threads
 * survive the stop phase (as in the fork, where the session is never destroyed
 * on quit).  UD-1 H-A: the core itself is NOT pinned -- the shim (which
 * qdev-host loads NODELETE) unloads a retired core copy -- and a core whose
 * Session ran on this pinned instance reports residue at retire, so it stays
 * mapped too (pvg_core_retire). */
static void pvg_pin_libraries(void)
{
    const void *syms[] = { (const void *)qmu_create_extended };

    for (size_t i = 0; i < G_N_ELEMENTS(syms); i++) {
        Dl_info info;

        if (dladdr(syms[i], &info) && info.dli_fname) {
            (void)dlopen(info.dli_fname, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);
        }
    }
}

/* D-RELOAD-VKCTX: pin every loaded object that uses the static TLS model
 * (DT_FLAGS DF_STATIC_TLS: initial-exec TLS of its own or of a dependency).
 * Each Session owns a VkInstance; destroying the last one lets the Vulkan loader
 * dlclose the ICD, and the next vkCreateInstance dlopens it again.  glibc returns
 * a module's static TLS block only when it is the last one allocated, so an ICD
 * with initial-exec TLS (NVIDIA: libnvidia-tls 0x38 bytes) leaks a block per
 * reload until the surplus is gone: the v9 gate's reload #26 on warm-4080 and the
 * selftest's cycle 26 failed with the loader's "libnvidia-tls.so.590.48.01:
 * cannot allocate memory in static TLS block" -> "Found no drivers!" ->
 * vkCreateInstance VK_ERROR_INCOMPATIBLE_DRIVER.  Keeping such objects loaded
 * for the life of the process makes the next dlopen a reference count bump.
 * libmlapi itself uses dynamic TLS (no DF_STATIC_TLS) and is not pinned here. */
static int pvg_pin_static_tls_object(struct dl_phdr_info *info, size_t size, void *opaque)
{
    const ElfW(Dyn) *dyn = NULL;
    unsigned *pinned = opaque;

    (void)size;
    if (!info->dlpi_name || !info->dlpi_name[0]) {
        return 0;   /* the executable (always resident) */
    }
    for (ElfW(Half) i = 0; i < info->dlpi_phnum; i++) {
        if (info->dlpi_phdr[i].p_type == PT_DYNAMIC) {
            dyn = (const ElfW(Dyn) *)(info->dlpi_addr + info->dlpi_phdr[i].p_vaddr);
        }
    }
    for (; dyn && dyn->d_tag != DT_NULL; dyn++) {
        if (dyn->d_tag == DT_FLAGS && (dyn->d_un.d_val & DF_STATIC_TLS)) {
            if (dlopen(info->dlpi_name, RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE)) {
                (*pinned)++;   /* the extra reference is never dropped: process lifetime */
            }
            break;
        }
    }
    return 0;
}

static void pvg_pin_static_tls_objects(PvgState *s)
{
    unsigned pinned = 0;

    dl_iterate_phdr(pvg_pin_static_tls_object, &pinned);
    pvg_log(s, "[uniq-vgpu-ml] pinned %u static-TLS objects for the life of the process\n", pinned);
}

/* Config space ids: the firmware identity while armed, else the device ids. */
static void pvg_apply_pci_ids(PvgState *s, vfu_ctx_t *ctx)
{
    if (s->fw_identity_armed) {
        vfu_pci_set_id(ctx, (uint16_t)s->fw_vendor_id, (uint16_t)s->fw_device_id, 0, 0);
    } else {
        vfu_pci_set_id(ctx, (uint16_t)s->pci_vendor_id, (uint16_t)s->pci_device_id, 0, 0);
    }
}

/* Device or FLR reset: the firmware runs again, so it sees its identity again. */
static void pvg_fw_identity_rearm(PvgState *s, const char *why)
{
    if (!s->fw_identity || !s->vfu) {
        return;
    }
    if (!s->fw_identity_armed) {
        s->fw_identity_armed = true;
        pvg_apply_pci_ids(s, s->vfu);
    }
    pvg_log(s, "[uniq-vgpu-ml] firmware PCI identity %04x:%04x armed (%s)\n",
            s->fw_vendor_id, s->fw_device_id, why);
}

/* The first BAR0 access after a reset ends the firmware identity. */
static inline void pvg_fw_identity_bar0(PvgState *s, loff_t off, bool is_write)
{
    if (G_LIKELY(!s->fw_identity_armed)) {
        return;
    }
    s->fw_identity_armed = false;
    s->fw_identity_switches++;
    pvg_apply_pci_ids(s, s->vfu);
    pvg_log(s, "[uniq-vgpu-ml] firmware PCI identity %04x:%04x ended by the first BAR0 %s "
            "off=0x%llx: config space now %04x:%04x (switch #%" PRIu64 ")\n",
            s->fw_vendor_id, s->fw_device_id, is_write ? "write" : "read", (unsigned long long)off,
            s->pci_vendor_id, s->pci_device_id, s->fw_identity_switches);
}

static int pvg_pci_setup(PvgState *s, vfu_ctx_t *ctx)
{
    int r;

    /* PCIe config space (the fork's type is an INTERFACE_PCIE_DEVICE) with
     * no PCIe capability, header type 0, revision 0. */
    if (vfu_pci_init(ctx, VFU_PCI_TYPE_EXPRESS, PCI_HEADER_TYPE_NORMAL, 0) < 0) {
        return -errno;
    }
    s->fw_identity_armed = s->fw_identity;
    pvg_apply_pci_ids(s, ctx);
    vfu_pci_set_class(ctx, 0x03, 0x80, 0x00);
    if (s->fw_identity) {
        pvg_log(s, "[uniq-vgpu-ml] firmware PCI identity %04x:%04x until the first BAR0 access "
                "after each reset, then %04x:%04x\n", s->fw_vendor_id, s->fw_device_id,
                s->pci_vendor_id, s->pci_device_id);
    }
    if (s->pci_vendor_id != UNIQ_VGPU_ML_VENDOR_ID) {
        pvg_log(s, "[uniq-vgpu-ml] PCI vendor id overridden to 0x%04x\n", s->pci_vendor_id);
    }
    if (s->pci_device_id != UNIQ_VGPU_ML_DEVICE_ID) {
        pvg_log(s, "[uniq-vgpu-ml] PCI device id overridden to 0x%04x\n", s->pci_device_id);
    }
    /* MSI capability + 1 vector unless irq=intx; INTA# (level, D-ARM64-INTX) unless irq=msi */
    pvg_irq_line_init(&s->irq_line, s->irq_mode, ctx, s->host_ops->irq_trigger, s->host_ops->host);
    /* the shim's trampolines: libvfio-user keeps these pointers longer than any core copy lives */
    r = pvg_irq_line_setup(&s->irq_line, s->svc->intx_state);
    if (r < 0) {
        pvg_log(s, "[uniq-vgpu-ml] irq_init FAILED (irq=%s): %d\n",
                s->irq_mode == PVG_IRQ_MODE_MSI ? "msi" : s->irq_mode == PVG_IRQ_MODE_INTX ? "intx" : "auto", r);
        return r;
    }
    if (s->irq_mode != PVG_IRQ_MODE_INTX) {
        pvg_log(s, "[uniq-vgpu-ml] msi_init OK, 1 vector\n");
    }
    if (s->irq_mode != PVG_IRQ_MODE_MSI) {
        pvg_log(s, "[uniq-vgpu-ml] intx_init OK, INTA# level (irq=%s)\n",
                s->irq_mode == PVG_IRQ_MODE_AUTO ? "auto: MSI once the guest enables it" : "intx, no MSI capability");
    }
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, UNIQ_VGPU_ML_MMIO_SIZE,
                         s->svc->bar0_access, VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM,
                         NULL, 0, -1, 0) < 0) {
        return -errno;
    }
    return 0;
}

/* The uniq-vgpu <-> apple-videotoolbox IOSurface-mapper bridge (writer side).
 * The mapper ring (in qmu/libmlapi) publishes each mapped surface through callbacks.mapper_publish;
 * here we create/open a shared-memory region (name agreed with the video process via the
 * launcher-set PVG_MAPPER_BRIDGE_SHM env) and write the mapping_id -> {gpa pages + NV12 layout}
 * registry that apple-videotoolbox's vt_resolve_buffer reads. One region per device/process.
 * Ported from the live-proven uniq-vgpu writer (qdev-host 128ad8f, GVA seam r4). */
#include "pvg_mapper_bridge.h"

static pvg_mapper_bridge *g_pvg_bridge = NULL;

static const char *pvg_bridge_shm_name(void)
{
    const char *n = getenv("PVG_MAPPER_BRIDGE_SHM");
    return (n && *n) ? n : "/pvg-mapper-bridge"; /* launcher should set a VM-scoped name */
}

static pvg_mapper_bridge *pvg_bridge_get(void)
{
    if (g_pvg_bridge) return g_pvg_bridge;
    const char *name = pvg_bridge_shm_name();
    int fd = shm_open(name, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)pvg_mapper_bridge_bytes()) != 0) { close(fd); return NULL; }
    void *p = mmap(NULL, pvg_mapper_bridge_bytes(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    pvg_mapper_bridge *b = (pvg_mapper_bridge *)p;
    if (!pvg_mapper_bridge_valid(b)) pvg_mapper_bridge_init(b, 4096);
    g_pvg_bridge = b;
    return b;
}

static void pvg_mapper_publish(void *ctx, const qmu_mapper_surface_pub *pub)
{
    (void)ctx;
    pvg_mapper_bridge *b = pvg_bridge_get();
    if (!b || !pub) return;
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = pub->pixel_format;
    info.width = pub->width;
    info.height = pub->height;
    info.plane_count = pub->plane_count;
    info.alloc_size = pub->alloc_size;
    info.base_offset = pub->base_offset;
    for (uint32_t i = 0; i < pub->plane_count && i < PVG_BRIDGE_MAX_PLANES; i++) {
        info.planes[i].offset = pub->planes[i].offset;
        info.planes[i].size = pub->planes[i].size;
        info.planes[i].bytes_per_row = pub->planes[i].bytes_per_row;
        info.planes[i].width = pub->planes[i].width;
        info.planes[i].height = pub->planes[i].height;
    }
    info.page_count = pub->page_count;
    info.gpa_pages = pub->gpa_pages;
    info.page_size = pub->page_size;
    (void)pvg_mapper_bridge_publish(b, pub->mapping_id, &info);
}

static void pvg_mapper_retract(void *ctx, uint32_t mapping_id)
{
    (void)ctx;
    if (g_pvg_bridge) pvg_mapper_bridge_retract(g_pvg_bridge, mapping_id);
}

/* defined with the UI size requests below */
static int pvg_install_configured_mode_list(PvgState *s);

static int pvg_create_session(PvgState *s)
{
    qmu_extended_callbacks callbacks = {
        .abi_magic = QMU_EXTENDED_CALLBACKS_ABI_MAGIC,
        .abi_version = QMU_EXTENDED_ABI_VERSION,
        .struct_size = sizeof(qmu_extended_callbacks),
        .user_ctx = s,
        .map_gpa = pvg_map_gpa,
        .unmap_gpa = pvg_unmap_gpa,
        .mark_mapped_memory_dirty = pvg_mark_mapped_memory_dirty,
        .read_memory = pvg_read_memory,
        .read_ram_memory = pvg_read_ram_memory,
        .write_memory = pvg_write_memory,
        .raise_irq = pvg_raise_irq,
        .cursor_glyph = pvg_cursor_glyph,
        .cursor_move = pvg_cursor_move,
        .cursor_show = pvg_cursor_show,
        .mode_change = pvg_mode_change,
        .display_live_takeover = pvg_display_live_takeover,
        .read_vram = pvg_read_vram,
        /* one IRQ line: iosfc_raise_irq is raise_irq (apple-gfx-pci.m:107) */
        .iosfc_map_memory = pvg_iosfc_map_memory,
        .iosfc_unmap_memory = pvg_iosfc_unmap_memory,
        .iosfc_raise_irq = pvg_raise_irq,
        /* the IOSurface-mapper bridge writer (mapping_id -> gpa-ranges + layout) */
        .mapper_publish = pvg_mapper_publish,
        .mapper_retract = pvg_mapper_retract,
        .schedule_display_completion = pvg_schedule_display_completion,
        /* no BQL out of process: the "main loop" forms are the same leaves */
        .read_memory_mainloop = pvg_read_memory,
        .write_memory_mainloop = pvg_write_memory,
        .new_frame_signal = pvg_new_frame_signal,
        .frame_completed = NULL,
        .render_frame_complete = pvg_render_frame_complete,
    };
    qmu_extended_config config = {
        .abi_magic = QMU_EXTENDED_CONFIG_ABI_MAGIC,
        .abi_version = QMU_EXTENDED_ABI_VERSION,
        .struct_size = sizeof(qmu_extended_config),
        .ram_base = 0,
        .ram_size = 0,
        .max_protocol_version = 10,  /* PVG-V10-UPLIFT: binary version 10 ceiling (mapper_io_surfaces era) */
        .iosfc_caps = 0x03,
        .display_port_count = 1,
        .vram_size = s->vram_size,
        .direct_scanout = s->direct_scanout,
        .vsync_enabled = s->vsync_enabled,
        .spirv_cache_dir = s->spirv_cache_dir,
        /* enable the 0x1230 IOSurface-mapper ring + mapper_publish/retract so a guest CMD_MAP
         * walks the surface descriptor and publishes mapping_id -> {gpa pages, NV12 layout} to
         * PVG_MAPPER_BRIDGE_SHM for apple-videotoolbox to resolve. QMetal fails closed (forces
         * it off) unless iosfc_map_memory/unmap_memory/raise_irq are all wired (they are). */
        .using_iosurface_mapper = 1,
    };
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    int r;

#ifdef QMU_EXTENDED_CONFIG_HAS_ROOT_FIFO_SIZE_IS_TOTAL
#if QMU_EXTENDED_ABI_VERSION < 4
#error "root_fifo_size_is_total needs the version-4 qmu_extended ABI (the member sits in version 3's tail padding)"
#endif
    /* PVG-ROOTFIFO-LEN-01: device id 0xeeee is the stock-driver personality: Apple's x86 AppleParavirtGPU, and on
     * arm64 Apple's drivers behind the uniqvgpu-arm-bridge kext.  Those guests allocate exactly FIFO_SIZE bytes for
     * the root FIFO and wrap at FIFO_SIZE - FIFO_OFFSET (PGRootFIFO's reading).  eee1, the uniq-vgpu kext,
     * allocates FIFO_OFFSET + FIFO_SIZE and wraps at FIFO_SIZE: it keeps QMetal's historical reading (0). */
    config.root_fifo_size_is_total = s->pci_device_id == UNIQ_VGPU_ML_DEVICE_ID;
    pvg_log(s, "[uniq-vgpu-ml] root FIFO: FIFO_SIZE read as %s (device id 0x%04x)\n",
            config.root_fifo_size_is_total ? "the total length" : "the ring size", s->pci_device_id);
#endif
#ifdef QMU_EXTENDED_CONFIG_HAS_GUEST_PAGE_SHIFT
    /* ARM64-PVG-PFN-01: guest page numbers are pa >> guest_page_shift (14 for arm64 guests, 12 otherwise). */
    config.guest_page_shift = s->guest_page_shift;
    if (s->guest_page_shift != 12)
        pvg_log(s, "[uniq-vgpu-ml] guest pages: %u bytes (guest-page-shift=%u)\n",
                1u << s->guest_page_shift, s->guest_page_shift);
#endif
#ifdef QMU_EXTENDED_CONFIG_HAS_ARM64_STOCK_FLAGS
#if QMU_EXTENDED_ABI_VERSION < 5
#error "arm64_stock_flags needs the version-5 qmu_extended ABI (the member sits in version 4's tail padding)"
#endif
    /* ARM64-PVG-CHANNEL-01: device id 0xeeee with 16 KiB guest pages is Apple's arm64e AppleParavirtGPU behind the
     * uniqvgpu-arm-bridge kext.  Its child FIFOs are Exec 1 / Object 2 / Memory 3 and it defines its user tasks on the
     * Memory FIFO, so QMetal dispatches child commands by opcode (the reference's one processFifo table).  x86 guests
     * (the stock x86 driver and eee1) keep 0. */
    if (s->pci_device_id == UNIQ_VGPU_ML_DEVICE_ID && s->guest_page_shift == 14) {
        config.arm64_stock_flags = QMU_ARM64_STOCK_CHILD_DISPATCH_BY_OPCODE;
        pvg_log(s, "[uniq-vgpu-ml] arm64 stock driver: child FIFO commands dispatched by opcode\n");
    }
#else
    if (s->pci_device_id == UNIQ_VGPU_ML_DEVICE_ID && s->guest_page_shift == 14)
        pvg_log(s, "[uniq-vgpu-ml] [WARN] arm64 stock driver with a QMetal header without arm64_stock_flags "
                   "(ARM64-PVG-CHANNEL-01): user tasks on the Memory child FIFO are not served\n");
#endif

    /* reference apple-gfx.m:45-49: three modes, mode 0 the primary one */
    config.mode_count = pvg_display_configured_modes(s->display_width, s->display_height, modes);
    for (uint32_t i = 0; i < config.mode_count; i++) {
        config.mode_data[i] = (modes[i].height << 16) | modes[i].width;
    }

    if (s->display_ppi && !qmu_display_set_mode_list) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: display-ppi=%u needs qmu_display_set_mode_list, which "
                "this libmlapi does not export\n", s->display_ppi);
        return -ENOTSUP;
    }
    r = pvg_negotiate_peers(s);
    if (r) {
        return r;
    }
    s->qmu_dev = qmu_create_extended(&config, &callbacks);
    if (!s->qmu_dev) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Failed to create qmetal device\n");
        return -ENODEV;
    }
    /* The Session's VkInstance has the ICD loaded now. */
    pvg_pin_static_tls_objects(s);
    /* item 6: a Session about to resume a state that continues the client's list gets no construction default */
    r = s->create_restores_list ? 0 : pvg_install_configured_mode_list(s);
    if (r) {
        return r;
    }
    switch (pvg_install_ordinary_physical(s)) {
    case PVG_INSTALLED:
        break;
    case PVG_RETAINED:
        /* marker printed; the SAME receipt, Session and context stay owned
         * (fork: realize returns its error without any finalization) */
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Ordinary physical install retained "
                "original unknown receipt\n");
        return -ENODEV;
    case PVG_RETURNED_FAILURE:
        /* a null receipt is covered by the V2 destroy (prepare rejection) */
        pvg_destroy_ordinary_physical(s);
        agfx_ordinary_physical_context_retire(s->ordinary_physical_context);
        return -ENODEV;
    }
    if (!pvg_install_ordinary_physical_comparison(s)) {
        agfx_ordinary_physical_context_stop(s->ordinary_physical_context);
        pvg_destroy_ordinary_physical(s);
        if (!s->ordinary_physical_peer->dispose_returned(s->ordinary_physical_receipt)) {
            pvg_retained_forever("AGFX_ORDINARY_PHYSICAL_RETAINED",
                                 "comparison_install_dispose_after_destroy", -1);
        }
        s->ordinary_physical_receipt = NULL;
        agfx_ordinary_physical_context_retire(s->ordinary_physical_context);
        return -ENODEV;
    }
    switch (pvg_install_ordinary_task_memory(s)) {
    case PVG_INSTALLED:
        break;
    case PVG_RETAINED:
        pvg_retained_forever("AGFX_ORDINARY_TASK_MEMORY_RETAINED", "install",
                             s->ordinary_task_memory_install_result);
    case PVG_RETURNED_FAILURE:
        pvg_unwind_session(s);
        return -ENODEV;
    }
    qmu_log_set_callback(pvg_qmu_log_callback, s);
    qmu_set_debug_level(s->qmu_dev, (int)s->debug_level);
    pvg_install_mapped_transport(s);
    pvg_install_guest_ram_region(s);
    return 0;
}

static int pvg_start_thread(pthread_t *t, void *(*fn)(void *), void *arg, const char *name)
{
    int r = pthread_create(t, NULL, fn, arg);

    if (r == 0) {
        pthread_setname_np(*t, name);
    }
    return -r;
}

/* warm-swap backing helpers (defined with the v3 ops below). */
static const pvg_backing_v1 pvg_builtin_A;
static void pvg_apply_backing(PvgState *s, const pvg_backing_v1 *b);

/* The device state from the plugin args (both creations, UD-1 H-A): defaults, argument parsing, the host services.
 * NULL with the reason in why. */
/* The file the dynamic linker mapped for the base instance `handle`, as an open descriptor of `path` (its link-map
 * name): accepted only when the handle's own mapping has that file's device and inode (uvg_elf_handle_is_file: the
 * handle-to-image identity, no pathname spelling compared, so a symlinked spelling qualifies and a path replaced since
 * the load does not).  The identity a rollback to the base instance loads from; -1 when it cannot be established, and
 * every reload is then refused before its point of no return (pvg_core_export, item 4). */
static int pvg_open_mapped_image(PvgState *s, const char *path, void *handle)
{
    int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;

    if (fd < 0) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: the base libmlapi image %s cannot be opened: no rollback image, "
                "reloads are refused\n", path ? path : "?");
        return -1;
    }
    if (!uvg_elf_handle_is_file(handle, fd)) {
        close(fd);
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: %s is not the file mapped for the base libmlapi (replaced since "
                "the load): no rollback image, reloads are refused\n", path);
        return -1;
    }
    return fd;
}

static PvgState *pvg_state_new(const uvg_shim_services *svc, const char *alloc_point, char *why, size_t whylen)
{
    const char *args = svc->args;
    PvgState *s;
    int r;

    if (g) {
        snprintf(why, whylen, "one device per process");
        return NULL;
    }
    /* item 8: a checked allocation (probe and create from a record refuse on exhaustion; never a fatal allocator) */
    s = calloc(1, PVG_TEST_ALLOC(alloc_point, sizeof(PvgState)));
    if (!s) {
        snprintf(why, whylen, "no memory for the device state");
        return NULL;
    }
    s->svc = svc;
    s->host_ops = svc->host_ops;
    s->qmu_image_fd = -1;
    s->qmu_prev_image_fd = -1;
    s->vram_size_mb = UNIQ_VGPU_ML_DEFAULT_VRAM_MB;
    s->display_width = 1920;
    s->display_height = 1080;
    s->pci_vendor_id = UNIQ_VGPU_ML_VENDOR_ID;
    s->pci_device_id = UNIQ_VGPU_ML_DEVICE_ID;
    s->guest_page_shift = 12;
    s->irq_mode = PVG_IRQ_MODE_MSI;
    s->vsync_enabled = true;
    s->exit_on_disconnect = true;
    s->display_modes_follow = true;
    s->fw_vendor_id = s->fw_device_id = UINT32_MAX;   /* "not given" */
    r = pvg_parse_args(s, args);
    if (!r && s->fw_identity && (s->fw_vendor_id == UINT32_MAX || s->fw_device_id == UINT32_MAX)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] fw-vendor-id and fw-device-id go together\n");
        r = -EINVAL;
    }
    if (r) {
        snprintf(why, whylen, "plugin args refused (%s)", strerror(-r));
        g_free(s);
        return NULL;
    }
    if (!svc->host_ops || svc->host_ops->size < sizeof(qdp_host_ops) ||
        !svc->host_ops->irq_trigger || !svc->host_ops->frame_ready ||
        !svc->host_ops->cursor_changed || !svc->host_ops->log) {
        snprintf(why, whylen, "the host provides no qdp v2 host services (irq_trigger, frame_ready, cursor_changed, log)");
        g_free(s);
        return NULL;
    }
    s->vfu = svc->vfu;
    s->vram_size = (uint64_t)s->vram_size_mb << 20;
    pvg_diag_mmio_roundtrip = getenv("QMU_DIAG_MMIO_ROUNDTRIP") != NULL;
    {
        const char *all = getenv("QMU_DIAG_MMIO_ALL");
        pvg_diag_mmio_all = all && all[0] && strcmp(all, "0") != 0;
    }
    return s;
}

/* the device locks and condition variables (both creations) */
static void pvg_state_init_locks(PvgState *s)
{
    pthread_condattr_t cattr;

    pvg_memory_init(&s->mem);
    pthread_mutex_init(&s->backing_lock, NULL);
    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->cursor.lock, NULL);
    pthread_mutex_init(&s->loop_lock, NULL);
    pthread_cond_init(&s->loop_cond, NULL);
    pthread_mutex_init(&s->render_lock, NULL);
    pthread_cond_init(&s->render_cond, NULL);
    pthread_mutex_init(&s->present_lock, NULL);
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&s->present_cond, &cattr);
    pthread_condattr_destroy(&cattr);
}

/* The device's first creation (qdev-host setup() through the shim: PCI config space, regions and IRQs on the context
 * before vfu_realize_ctx).  The former qdp setup(), unchanged but for the host services and the trampolines coming
 * from the shim. */
static int pvg_core_boot(const uvg_shim_services *svc, void **priv, char *why, size_t whylen)
{
    PvgState *s;
    size_t max_frame;
    PvgModeCall mode = { 0 };
    vfu_ctx_t *ctx = svc->vfu;
    int r;

    s = pvg_state_new(svc, "boot_state_alloc", why, whylen);
    if (!s) {
        pvg_log(NULL, "[uniq-vgpu-ml] [ERROR] %s\n", why);
        return -EINVAL;
    }
    g = s;

    pvg_log_init(s);
    pvg_log(s, "[uniq-vgpu-ml] Realizing device: %ux%u, VRAM=%uMB\n",
            s->display_width, s->display_height, s->vram_size_mb);

    r = pvg_pci_setup(s, ctx);
    if (r) {
        goto fail;
    }

    /* internal VRAM, not a BAR (fork: host_vram RAM region) */
    s->vram = mmap(NULL, s->vram_size, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (s->vram == MAP_FAILED) {
        s->vram = NULL;
        r = -errno;
        goto fail;
    }

    pvg_state_init_locks(s);
    pvg_apply_backing(s, &pvg_builtin_A);   /* boot backend A */
    s->irq_gate = PVG_IRQ_DROP;   /* opened when setup returns */

    max_frame = MAX((size_t)s->display_width * s->display_height,
                    MAX((size_t)1440 * 1080, (size_t)1280 * 1024)) * 4;
    r = pvg_scanout_init(s, max_frame);
    if (r) {
        goto fail;
    }
    r = pvg_start_thread(&s->loop_thread, pvg_loop_thread, s, "agfx-main");
    if (r) {
        goto fail;
    }
    s->loop_started = true;

    /* Bind the backend vtable to the BASE libmlapi before the first qmu_* call.
     * dlopen by SONAME (RUNPATH-resolved) returns the already-mapped base copy
     * (uniq-vgpu.so links it) or loads it into the base namespace; every
     * routed qmu_* call then goes through this instance until a reload. */
    {
        void *base = dlopen("libmlapi.so", RTLD_NOW | RTLD_GLOBAL);
        const char *miss = NULL;
        if (!base) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: cannot dlopen base libmlapi.so: %s\n",
                    dlerror());
            r = -ELIBACC;
            goto fail;
        }
        if (!pvg_qmu_vt_bind(&s->qvt_storage, base, LM_ID_BASE, &miss)) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: base libmlapi missing %s\n",
                    miss ? miss : "(unknown)");
            r = -ENOSYS;
            goto fail;
        }
        pvg_qvt = &s->qvt_storage;
        s->qmu_ns = NULL;            /* base instance */
        s->qmu_lmid = LM_ID_BASE;
        /* D-QDEV-RELOAD-ROLLBACK-EIO: record the file the base instance actually
         * mapped (absolute, RUNPATH-resolved).  A rollback re-creates this instance
         * from a unique-SONAME copy of qmu_path; the bare SONAME "libmlapi.so" is
         * not a file path and the copy's open() fails relative to the cwd. */
        s->qmu_path = pvg_handle_path(base, "qmu_destroy");
        if (!s->qmu_path) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: the base libmlapi's file path is not resolvable: "
                    "a rollback to it cannot be re-created\n");
            s->qmu_path = g_strdup("libmlapi.so");
        }
        s->qmu_image_fd = PVG_TEST_FAULT("image_pin") ? -1 : pvg_open_mapped_image(s, s->qmu_path, base);
    }

    r = pvg_create_session(s);
    if (r) {
        goto fail;
    }

    s->render_nstarted = 0;
    for (int i = 0; i < PVG_RENDER_THREADS; i++) {
        r = pvg_start_thread(&s->render_threads[i], pvg_render_thread, s, "agfx-render");
        if (r) {
            s->render_started = s->render_nstarted > 0;   /* the started ones are joined exactly */
            goto fail;
        }
        s->render_nstarted++;
    }
    s->render_started = true;
    r = pvg_start_thread(&s->present_thread, pvg_present_thread, s, "agfx-present");
    if (r) {
        goto fail;
    }
    s->present_started = true;

    /* initial mode publication on the device loop (fork: console init) */
    mode.state = s;
    pvg_loop_run_sync(s, pvg_initial_mode_call, &mode);
    pvg_pin_libraries();
    s->realized = true;
    pvg_log(s, "[uniq-vgpu-ml] Device realized successfully\n");
    /* No guest access is possible before setup returns: open the window. */
    pthread_mutex_lock(&s->irq_lock);
    s->irq_gate = PVG_IRQ_OPEN;
    pthread_mutex_unlock(&s->irq_lock);
    pvg_atomic_set(&s->host_open, 1);
    /* DISP-D1 knob state, once, AFTER host_open: pvg_log() only enqueues, and pvg_log_sink() routes a line to the host log only
     * once host_open is set, so a line enqueued before it reached the host log or stderr depending on when the log thread drained
     * it (D-QDEV-SELFTEST-DISPD1-LOG-RACE: a faster session create lost the race every time). Enqueued here it always reaches the
     * host log. (The scanout is set up earlier in realize; the values are unchanged.) */
    pvg_log(s, "[uniq-vgpu-ml][display] DISP-D1 dest=%d dmabuf=%d (UVG_DISP_D1_DEST)\n",
            pvg_disp_d1_dest_enabled(), s->scan.dmabuf_fd);
    *priv = s;
    return 0;

fail:
    /* A failed setup ends the host process (qdev-host exits); threads and
     * the Session are left to process exit rather than torn down here. */
    pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize failed: %s\n", strerror(-r));
    snprintf(why, whylen, "realize failed: %s", strerror(-r));
    pvg_log_stop(s);
    return r;
}

/* =========================================================== qdp ops */
static void pvg_teardown(void *priv)
{
    PvgState *s = priv;

    if (s && s->producers_stuck) {
        /* The retained Session's exception still belongs at exit. */
        pvg_teardown(NULL);
        return;
    }
    if (!s) {
        /* uvg-core.h: a retired core kept mapped, at process exit: deliver each stuck Session's stored producer
         * exception (QMetal ec9e59932: rethrow on the main thread before the PCI parent teardown) */
        for (PvgState *t = pvg_stuck_states; t; t = t->stuck_next) {
            if (t->qmu_dev && t->qvt_storage.session_rethrow_quiesce) {
                t->qvt_storage.session_rethrow_quiesce(t->qmu_dev);
            }
        }
        return;
    }
    /* teardown closes the host-services window: no IRQ, frame, cursor or
     * host-log call from here on (the VM is going away with the host) */
    pvg_irq_drop(s);
    pvg_atomic_set(&s->host_open, 0);
    pvg_memory_resume(s);     /* never stop QMetal behind a closed map */
    pvg_quit_stop(s);
    pvg_log_stop(s);
    fflush(stderr);
    /* No destroy: like the fork's normal quit, the stopped Session and its
     * threads stay until process exit (libraries pinned). */
}

typedef struct PvgResetCall {
    PvgState *state;
    qmu_status status;
} PvgResetCall;

static int pvg_restart_workers(PvgState *s);

/* -[PGDevice reset] -> teardownRoot -> teardownDisplays (host decompile
 * ParavirtualizedGraphics-host-lc.c :50724, :47818, :47793): a device reset ends
 * every display of the old boot.  This plugin's part of it: its present/render
 * workers stop and the display mode target and frame state it holds on the
 * QMetal renderer are returned BEFORE qmu_session_reset_for_device_reset, so the
 * reset drains no owned output lease of the old boot (after a VkDevice loss
 * QMetal replaces its Vulkan context there, H-DEVLOST-B, and qmu_vk_destroy
 * refuses a remaining lease); the mode is then published again on the
 * Session's current renderer.  The same steps as the reload path
 * (pvg_reload_teardown, pvg_restart_workers) without its Session quiesce: the
 * Session lives on.  The target and frame state belong to the device loop. */
static void pvg_display_release_call(void *opaque)
{
    PvgState *s = opaque;

    if (s->display_target) {
        qmu_display_target_release(s->display_target);
        s->display_target = NULL;
    }
    s->display_published = false;
    pvg_atomic_set(&s->pending_frames, 0);
    if (s->deferred_frame_owner.state) {
        PvgHostWork owner = s->deferred_frame_owner;

        memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
        pvg_host_work_unref(&owner);
    }
}

/* Returns whether the display workers were running (and are to be restarted). */
static bool pvg_display_reset_stop(PvgState *s)
{
    const bool running = s->present_started || s->render_started;

    if (!running) {
        return false;
    }
    pthread_mutex_lock(&s->present_lock);
    s->present_roots_stopped = true;
    s->present_worker_stop = true;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);
    if (s->present_started) {
        pthread_join(s->present_thread, NULL);   /* drains queued commands first */
        s->present_started = false;
    }
    pthread_mutex_lock(&s->present_lock);
    pvg_present_cancel_locked(s);
    pthread_mutex_unlock(&s->present_lock);
    if (s->render_started) {
        pthread_mutex_lock(&s->render_lock);
        s->render_stop = true;
        pthread_cond_broadcast(&s->render_cond);
        pthread_mutex_unlock(&s->render_lock);
        for (int i = 0; i < s->render_nstarted; i++) {
            pthread_join(s->render_threads[i], NULL);   /* drains queued jobs first */
        }
        s->render_nstarted = 0;
        s->render_started = false;
    }
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    return true;
}

static void pvg_qmetal_device_reset_call(void *opaque)
{
    PvgResetCall *call = opaque;

    call->status = qmu_session_reset_for_device_reset(call->state->qmu_dev);
}

/* The QMetal PGDevice-reset boundary for a guest-visible device reset.  Runs
 * under host-work admission like an MMIO access.  A failure is reported loudly
 * but never aborts the reset path (the identity re-arm still has to happen). */
static void pvg_qmetal_device_reset(PvgState *s, vfu_reset_type_t type)
{
    PvgResetCall call = { .state = s, .status = QMU_INVALID_ARGUMENT };
    PvgHostWork owner;

    if (!qmu_session_reset_for_device_reset) {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] type=%d: this libmlapi has no "
                "qmu_session_reset_for_device_reset; the PGDevice reset is NOT applied and the "
                "guest's next boot sequence will stall\n", (int)type);
        return;
    }
    if (!pvg_mmio_admit(s, &owner)) {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] type=%d: device stopped, QMetal reset not applied\n",
                (int)type);
        return;
    }
    /* The host runs reset() quiesced: this thread holds the guest-memory table
     * write lock (pvg_memory_quiesce) until resume.  QMetal's reset drains work
     * that is already accepted (EXEC3 translators, the old epoch's final submit
     * and its stamp delivery) and those workers read/write guest memory through
     * lookups that wait for that lock: reset would wait on them while they wait
     * on reset.  The reference reset runs under QEMU's RCU read side, which never
     * blocks lookups, so lift the write side for the duration of the call (the
     * map itself is unchanged by a reset) and take it back before returning to
     * the host.  IRQs stay held (latched) throughout. */
    bool was_quiesced = s->mem.quiesced;
    if (was_quiesced) {
        pvg_memory_resume(s);
    }
    /* teardownDisplays, host side: workers stop and the mode target returns
     * while lookups are not blocked (render jobs read guest memory). */
    const bool display_running = pvg_display_reset_stop(s);
    pvg_host_work_invoke(&owner, pvg_qmetal_device_reset_call, &call);
    int display_restart = 0;
    if (display_running) {
        display_restart = pvg_restart_workers(s);   /* and re-publishes the mode */
    }
    if (was_quiesced) {
        pvg_memory_quiesce(s);
    }
    pvg_host_work_unref(&owner);
    if (display_running) {
        pvg_log(s, "[uniq-vgpu-ml]%s DEVICE_RESET_LIFECYCLE type=%d phase=display_republished "
                "target=%d restart=%d %ux%u\n", display_restart || !s->display_target ? "[reset][ERROR]" : "",
                (int)type, s->display_target ? 1 : 0, display_restart, s->fb_width, s->fb_height);
    }
    if (call.status == QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml] DEVICE_RESET_LIFECYCLE type=%d qmu_status=%d "
                "phase=qmu_reset_complete\n", (int)type, (int)call.status);
    } else {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] DEVICE_RESET_LIFECYCLE type=%d qmu_status=%d "
                "phase=qmu_reset_failed%s\n", (int)type, (int)call.status,
                call.status == QMU_NOT_SUPPORTED ? " (native_eeee_source session: reset unqualified)" : "");
    }
}

static int pvg_reset(void *priv, vfu_reset_type_t type)
{
    PvgState *s = priv;

    if (s && s->producers_stuck) {
        return type == VFU_RESET_LOST_CONN ? QDP_RESET_EXIT : 0;
    }
    if (s) {
        pthread_mutex_lock(&s->irq_lock);
        pvg_irq_line_reset(&s->irq_line);
        pthread_mutex_unlock(&s->irq_lock);
    }

    if (type == VFU_RESET_LOST_CONN) {
        pvg_log(s, "[uniq-vgpu-ml] client connection lost: stopping the device\n");
        pvg_irq_drop(s);
        pvg_memory_reopen_after_lost_conn(s);
        pvg_quit_stop(s);
        if (s->exit_on_disconnect) {
            /* The host calls teardown() (idempotent stop, log flush) and exits 0. */
            pvg_log(s, "[uniq-vgpu-ml] exit after the lost connection (exit-on-disconnect)\n");
            return QDP_RESET_EXIT;
        }
        pvg_log(s, "[uniq-vgpu-ml][WARN] device stopped; a new client gets a dead device\n");
        return 0;
    }
    /* Reference: QEMU apple-gfx-pci.m apple_gfx_pci_reset() is [pgdev reset] on
     * EVERY device reset ("New rerference logs and driver/apple-gfx-pci.m"
     * :121-124); -[PGDevice reset] (host decompile ParavirtualizedGraphics-
     * host-lc.c:50724-50743) = setRootPage(0), setBinaryVersion(0),
     * setEFIDisplay(0).  A guest reboot never writes the kext's FIFO_ENABLE
     * 1->0 teardown, so without this call QMetal keeps the old epoch /
     * protocol / IOSFC state and ignores the next boot's register sequence
     * (the new kext stalls at its first host wait, GET_DEVICE_INFO).  It must
     * run BEFORE the firmware identity re-arms and the guest touches BAR0.
     * Only the guest-visible device resets (DEVICE / FLR) reach it: renderer
     * reload and warm swap are plugin ops (pvg_backend_reload, pvg_swap) that
     * never enter pvg_reset, and LOST_CONN returned above. */
    pvg_log(s, "[uniq-vgpu-ml] device reset type=%d\n", (int)type);
    if (type == VFU_RESET_DEVICE || type == VFU_RESET_PCI_FLR) {
        pvg_qmetal_device_reset(s, type);
        pvg_fw_identity_rearm(s, type == VFU_RESET_DEVICE ? "device reset" : "FLR");
    }
    return 0;
}

static bool pvg_get_scanout(void *priv, qdp_scanout *out)
{
    PvgState *s = priv;
    PvgScanout *sc = &s->scan;

    memset(out, 0, sizeof(*out));
    if (s->producers_stuck) {
        out->fd = -1;
        return false;
    }
    pthread_mutex_lock(&sc->lock);
    out->fd = sc->fd;
    if (sc->front >= 0 && sc->width && sc->height) {
        sc->held = sc->front;
        out->enabled = true;
        out->offset = (uint32_t)((size_t)sc->front * sc->slot_size);
        out->width = sc->width;
        out->height = sc->height;
        out->stride = sc->stride;
        out->pixman_format = PIXMAN_x8r8g8b8;
    }
    pthread_mutex_unlock(&sc->lock);
    return true;
}

static bool pvg_get_cursor(void *priv, qdp_cursor *out)
{
    PvgState *s = priv;
    PvgCursor *c = &s->cursor;

    memset(out, 0, sizeof(*out));
    if (s->producers_stuck) return false;
    pthread_mutex_lock(&c->lock);
    if (c->defined && c->data) {
        size_t n = (size_t)c->width * c->height;

        if (c->host_copy_len < n) {
            g_free(c->host_copy);
            c->host_copy = g_new(uint32_t, n);
            c->host_copy_len = n;
        }
        memcpy(c->host_copy, c->data, n * sizeof(uint32_t));
        out->visible = c->visible;
        out->width = c->width;
        out->height = c->height;
        out->hot_x = c->hot_x;
        out->hot_y = c->hot_y;
        out->pixels = c->host_copy;
        out->serial = c->serial;
        /* PVG reports the pointer (hot spot) position */
        out->x = c->x - (int32_t)c->hot_x;
        out->y = c->y - (int32_t)c->hot_y;
    }
    pthread_mutex_unlock(&c->lock);
    return true;
}

/* Host main loop, before a guest memory map change. */
static int pvg_quiesce(void *priv)
{
    PvgState *s = priv;

    /* A failed producer barrier cannot establish the qdp quiesce promise. */
    if (s->producers_stuck) return -EBUSY;
    pvg_irq_hold(s);
    pvg_memory_quiesce(s);
    return 0;
}

static void pvg_resume(void *priv)
{
    PvgState *s = priv;

    pvg_memory_resume(s);
    if (s->producers_stuck) {
        pvg_irq_drop(s);
        return;
    }
    pvg_irq_release(s);
}

static void pvg_dma_register(void *priv, const qdp_dma_region *region)
{
    if (((PvgState *)priv)->producers_stuck) return;
    pvg_memory_dma_register(priv, region);
}

static void pvg_dma_unregister(void *priv, const qdp_dma_region *region)
{
    if (((PvgState *)priv)->producers_stuck) return;
    pvg_memory_dma_unregister(priv, region);
}

/* =========================================================== UI size requests
 * qdp v3 ui_info, host main loop (the plane of the BAR0 accesses). In follow
 * mode the device's PGDisplay.modeList becomes the single requested mode (the
 * preferred one of the guest's EDID) through qmu_display_set_mode_list, the
 * port of -[_PGDisplay setModeList:]: the guest is re-onlined, re-reads the
 * EDID and WindowServer re-lays out; the scanout follows the guest's first
 * present at the new size (pvg_mode_change -> pvg_apply_mode_change). A
 * single mode keeps an older saved resolution out of the guest's choice.
 * Physical size: the request's mm; without them, with display-ppi the
 * request's pixels at that density as VZ converts them (a VZ resize keeps
 * pixelsPerInch: -[VZMacGraphicsDisplay reconfigureWithSizeInPixels:error:]
 * changes only width and height), else (provisional policy, to be measured)
 * 4.8 px/mm, i.e. the reference 1920 px over 400 mm. */

/* NULL when one requested mode can be offered, else the reason. The size
 * limits are the reference's; there is no minimum other than 1x1:
 * - 1..16384 per side: the reference host that issues runtime mode-list
 *   changes from a UI, Virtualization.framework, validates a requested display
 *   (-[VZMacGraphicsDisplayConfiguration validateWithError:], x86_64h dyld
 *   cache 25C56-era @0x7ffb165b9eb0; decompile 10.7.6.112:~/Projects/
 *   ghidra_output/vz_display_resize_20261118/h1s.log) as width and height in
 *   1..16384 ("The display dimensions aren't positive." / "...larger than the
 *   maximum supported display dimensions."), with no other minimum. The PG
 *   layers below it hold any 1..65535 per side. Host: -[_PGDisplayNub
 *   testUpdateModeList:] writes each mode's width/height as u16 fields
 *   (+0x210/+0x212 of a 16-byte entry; at most 0x80 entries) of the display
 *   shared-state page
 *   (ParavirtualizedGraphics-host-lc.c:53052-53210); -[_PGDisplayMode
 *   initWithSizeInPixels:refreshRateInHz:] validates no size (:76210) and
 *   -[_PGDisplay setModeList:] only needs a non-empty list (:76857). Guest:
 *   edidInit encodes (w-1),(h-1) as u16 in the DisplayID type-I timing
 *   (com.apple.driver.AppleParavirtGPU.c:261-430) and
 *   AppleParavirtFramebuffer::validateDetailedTiming takes horizontal and
 *   vertical active < 0x10000, blanking <= 0x10000 (:5973);
 * - at most 16777216 pixels: at 4 bytes they fit the reference framebuffer's
 *   64 MiB IOFBMemorySize (and the eee1 primary backing);
 * - the guest's edidInit (AppleParavirtGPU 25C56, 0x6a4) drops a mode whose
 *   DisplayID pixel clock ((h+10000)(w+10000)*refresh16 + 0x270fffff) /
 *   0x27100000 exceeds 0x1000000 (10 kHz units; blanking fixed at 9999+1)
 *   ("Dropping unsupportable displayMode"); a single-mode list would then
 *   leave the guest without a mode. validateDetailedTiming's upper bound,
 *   max pixel clock <= 0x2710000000 Hz, is the same limit in Hz. Its lower
 *   bound, min pixel clock > 9999 Hz, always holds: the clock is rounded up
 *   to whole 10 kHz units, so any accepted mode has at least 10000 Hz (1x1 at
 *   60 Hz is 600121 units), and no check is needed. Within the two limits
 *   above, 60 Hz cannot exceed the clock (the largest, 16384x1024, is 1745144
 *   units); it is checked before the 60 Hz rule so that it stays in force
 *   when E1 adds rates (16384x1024 reaches it from 576.820 Hz). The guest
 *   compares the clock truncated to 32 bits; the full value is compared here,
 *   since the DisplayID field holds only 24 bits;
 * - 60 Hz only: another rate needs the eee1 kext's VBL period port first
 *   (design debt E1). */
static const char *pvg_ui_info_refusal(const qdp_ui_info *in)
{
    uint64_t refresh16;
    unsigned __int128 clock;

    if (in->flags) {
        return "unknown flags";
    }
    if (!in->width || !in->height || in->width > 16384 || in->height > 16384) {
        return "a side outside 1..16384";
    }
    if ((uint64_t)in->width * in->height > 16777216ull) {
        return "more than 16777216 pixels (64 MiB framebuffer)";
    }
    /* testUpdateModeList: floor(Hz * 65536 + 0.5); 128 bits: any u32 mHz */
    refresh16 = ((uint64_t)in->refresh_mhz * 65536u + 500u) / 1000u;
    clock = (((unsigned __int128)in->height + 10000) * ((uint64_t)in->width + 10000) * refresh16 +
             0x270fffffu) / 0x27100000u;
    if (clock > 0x1000000u) {
        return "pixel clock above the guest EDID limit";
    }
    if (in->refresh_mhz != 60000) {
        return "only 60 Hz is offered (eee1 VBL period port E1 pending)";
    }
    return NULL;
}

typedef struct PvgModeListCall {
    PvgState *state;
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    uint32_t count;
    qmu_display_settings settings;
    qmu_status status;
} PvgModeListCall;

static void pvg_mode_list_call(void *opaque)
{
    PvgModeListCall *call = opaque;

    call->status = qmu_display_set_mode_list(call->state->qmu_dev, 0, call->modes, call->count,
                                             &call->settings);
}

/* D-ARM64-DISPLAY-PHYSICAL-SIZE: with display-ppi, a new Session (realize,
 * and every reload or rollback re-creation) gets the configured list again
 * with the display's physical size at that density, before the guest can see
 * the display: the list stays pending until the guest's SET_SHARED_STATE, whose
 * setupSharedState publishes the size (qmu_display_set_mode_list contract). An
 * accepted UI list replaces it afterwards (pvg_reinstall_ui_info_mode_list).
 * Without display-ppi nothing is installed: QMetal's 400 x 300 mm stands.
 * Returns 0, or -errno (the inputs were checked at argument parsing). */
static int pvg_install_configured_mode_list(PvgState *s)
{
    PvgModeListCall call = { .state = s };
    PvgHostWork owner;
    int r;

    r = pvg_display_configured_install(s->display_width, s->display_height, s->display_ppi, call.modes,
                                       &call.count, &call.settings);
    if (r <= 0) {
        return r;
    }
    owner = pvg_host_work_ref(s, true);
    pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
    pvg_host_work_unref(&owner);
    if (call.status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] display-ppi=%u: configured list %ux%u: status %d\n",
                s->display_ppi, s->display_width, s->display_height, (int)call.status);
        return -EIO;
    }
    pvg_log(s, "[uniq-vgpu-ml][display] display-ppi=%u: configured list [%ux%u, 1440x1080, 1280x1024], "
            "%.1fx%.1f mm\n", s->display_ppi, s->display_width, s->display_height,
            (double)call.settings.size_mm_width, (double)call.settings.size_mm_height);
    return 0;
}

/* The client's mode list and settings for a normalized, accepted request:
 * pvg_ui_info_mode_list (pvg-display-size.c). */

/* -[_PGDisplay setNub:] (26.2 PVG 434CC774, 7ffb1405b4ef): the display CLIENT
 * keeps its modeList and hands it to every Nub it is attached to ("if (nub &&
 * _modeList) [nub setModeList:_modeList]"), including the restoring attach of
 * -[_PGDevice didResume] (7ffb1403bad8: setSharedDisplayStatePage:forPort:
 * restoring:YES -> willRestore, setNub; then finishRestore's state-machine pass,
 * whose testUpdateModeList: 7ffb1403f011 compares that list with the page).
 * Here the client is this plugin: a list accepted through ui_info is client
 * state that outlives a Session.  A re-created Session (reload B, or A again on
 * a rollback) gets it before its resume, so an unchanged list compares equal
 * and the resume posts no display re-attach (debt D-RELOAD-MODELIST).
 * Returns 0, or -errno; nothing to install is 0. */
static int pvg_reinstall_ui_info_mode_list(PvgState *s, const char *who)
{
    PvgModeListCall call = { .state = s };
    PvgHostWork owner;

    if (!s->ui_info_accepted) {
        return 0;
    }
    if (!qmu_display_set_mode_list || !s->qmu_dev) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s has no qmu_display_set_mode_list: the accepted "
                "ui_info mode list %ux%u is not re-installed\n", who, s->ui_info_last.width,
                s->ui_info_last.height);
        s->ui_info_accepted = false;
        return -ENOSYS;
    }
    (void)pvg_ui_info_mode_list(&s->ui_info_last, s->display_ppi, &call.modes[0], &call.settings);
    call.count = 1;
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        /* no accepted Session work: the call never ran; never read its default status as success */
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s: re-install of the ui_info mode list %ux%u: no Session work\n",
                who, s->ui_info_last.width, s->ui_info_last.height);
        s->ui_info_accepted = false;   /* not served: an identical request must not be answered "unchanged" */
        return -ENODEV;
    }
    pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
    pvg_host_work_unref(&owner);
    if (call.status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s: re-install of the ui_info mode list %ux%u: "
                "status %d\n", who, s->ui_info_last.width, s->ui_info_last.height, (int)call.status);
        s->ui_info_accepted = false;   /* not served: an identical request must not be answered "unchanged" */
        return -EIO;
    }
    pvg_log(s, "[uniq-vgpu-ml][reload] %s: ui_info mode list [%ux%u @ %u mHz] re-installed\n", who,
            s->ui_info_last.width, s->ui_info_last.height, s->ui_info_last.refresh_mhz);
    return 0;
}

static int pvg_ui_info(void *priv, const qdp_ui_info *info)
{
    PvgState *s = priv;
    qdp_ui_info req;
    PvgModeListCall call = { .state = s };
    PvgHostWork owner;
    const char *reason;
    bool mm_given;

    if (!s || !info || info->size < sizeof(qdp_ui_info)) {
        return -EINVAL;
    }
    if (s->producers_stuck) return -ENODEV;
    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.width = info->width;
    req.height = info->height;
    mm_given = info->width_mm && info->height_mm;
    req.width_mm = mm_given ? info->width_mm : 0;
    req.height_mm = mm_given ? info->height_mm : 0;
    req.refresh_mhz = info->refresh_mhz ? info->refresh_mhz : 60000;
    req.flags = info->flags;
    if (!s->display_modes_follow) {
        pvg_log(s, "[uniq-vgpu-ml][display] ui_info %ux%u not followed (display-modes=fixed)\n",
                req.width, req.height);
        return -ENOTSUP;
    }
    reason = pvg_ui_info_refusal(&req);
    if (!reason && !pvg_ui_info_mode_list(&req, s->display_ppi, &call.modes[0], &call.settings)) {
        reason = "a physical size above the display page's 65535 mm at display-ppi";
    }
    call.count = 1;
    if (reason) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] ui_info %ux%u %ux%umm %u mHz refused: %s\n",
                req.width, req.height, req.width_mm, req.height_mm, req.refresh_mhz, reason);
        return -EINVAL;
    }
    if (s->ui_info_accepted && !memcmp(&req, &s->ui_info_last, sizeof(req))) {
        return QDP_UI_INFO_UNCHANGED;
    }
    if (!qmu_display_set_mode_list) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] ui_info %ux%u refused: this libmlapi has "
                "no qmu_display_set_mode_list\n", req.width, req.height);
        return -ENOTSUP;
    }
    if (s->retired || !s->qmu_dev) {
        return -ENODEV;
    }
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        return -ENODEV;
    }
    pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
    pvg_host_work_unref(&owner);
    if (call.status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] qmu_display_set_mode_list %ux%u: status %d\n",
                req.width, req.height, (int)call.status);
        return -EIO;
    }
    s->ui_info_last = req;
    s->ui_info_accepted = true;
    pvg_log(s, "[uniq-vgpu-ml][display] ui_info: mode list [%ux%u @ %u mHz], %.1fx%.1f mm%s\n",
            req.width, req.height, req.refresh_mhz, (double)call.settings.size_mm_width,
            (double)call.settings.size_mm_height,
            mm_given ? "" : s->display_ppi ? " (display-ppi)" : " (4.8 px/mm policy)");
    return 0;
}

/* =================================================== in-process renderer reload
 * (L-WARMSWAP-INPROC-RELOAD) Reload the REAL renderer (libmlapi/QMetal) under a
 * live, un-rebooted guest on STOCK QEMU -- no QEMU patch, no device_del/add,
 * vfio-user BOUND throughout.  The device stays realized; the Session is torn
 * down in-process, a new co-resident libmlapi build is dlmopen()-ed, and the
 * Session is re-created from the PARKED PvgState (memory tables, FIFO GPA,
 * display mode, fw identity -- all uniq-vgpu-side, reached by QMetal only via
 * our callbacks, so re-create re-adopts them).  Runs under the host's quiesce
 * (memory write-lock + IRQ hold), so there is no concurrent guest MMIO. */

/* Reload teardown.  The FOUNDATION's crash-safe full in-process teardown is
 * qmu_destroy() itself: it runs qmu_quiesce_renderer_before_destroy (joins the
 * four renderer workers), qmu_vk_wait_all_retired, then qmu_vk_destroy -- proven
 * across 35 create/destroy cycles in one process (RESULT-L-WARMSWAP-INPROC-
 * RELOAD).  The ordinary-physical / task-memory "returned" peer disposals
 * (destroy_returned/dispose_returned) are the NORMAL-EXIT protocol and
 * legitimately RETAIN (return false -> endless owned hold) when driven outside
 * it; for a reload we instead qmu_destroy the Session directly and LEAK-RESET
 * the uniq-vgpu-side owner bookkeeping.  The leak is within the accepted trade
 * (the old instance and its host owners stay mapped for the life of the
 * process); pvg_create_session rebuilds fresh owners on the new instance. */
static void pvg_reload_teardown(PvgState *s)
{
    /* stop host-side capture producers so no callback races the destroy */
    agfx_eeee_native_context_stop_acquiring(s->ordinary_task_memory_context);
    agfx_ordinary_physical_context_stop(s->ordinary_physical_context);

    /* Release the owned output lease (the display mode target) on the OLD
     * instance BEFORE qmu_destroy -- qmu_destroy throws "owned output leases
     * remain after actual Session drainage" otherwise.  pvg_qvt still points at
     * the old instance here (the switch happens after teardown). */
    if (s->display_target) {
        qmu_display_target_release(s->display_target);
        s->display_target = NULL;
    }

    /* foundation step 5: the clean full teardown (workers joined, VkDevice gone) */
    qmu_destroy(s->qmu_dev);
    s->qmu_dev = NULL;

    /* D-RELOAD-RESIDUE: the destroyed instance keeps nothing running.  A reload
     * copy (not the base instance the plugin links) that retired cleanly is
     * unloaded once the next instance's vtable is live (pvg_reload_load_and_create);
     * until then pvg_qvt still points into it.  An instance without the retire
     * entry stays resident, as before. */
    if (pvg_qvt && pvg_qvt->library_retire) {
        int rr = pvg_qvt->library_retire();

        pvg_log(s, "[uniq-vgpu-ml][reload] destroyed instance retired (rc=%d, %s)\n", rr,
                s->qmu_ns ? "reload copy: unloaded after the next instance is live" : "base instance: stays mapped");
        if (rr == 0 && s->qmu_ns && pvg_qvt->handle == s->qmu_ns && !s->qmu_retired_ns) {
            s->qmu_retired_ns = s->qmu_ns;
        } else if (rr != 0) {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] retire of the destroyed instance failed (%d): "
                    "it stays resident\n", rr);
        }
    }

    /* leak-reset the host-side owners + session-scoped handles (the old instance
     * stays mapped forever; its qmu_* struct layouts belong to the old build) */
    s->ordinary_physical_context = NULL;
    s->ordinary_physical_receipt = NULL;
    s->ordinary_physical_peer = NULL;
    s->ordinary_task_memory_context = NULL;
    s->ordinary_task_memory_receipt = NULL;
    s->ordinary_task_memory_peer = NULL;
    s->ordinary_task_memory_install_result = 0;
    s->eeee_native_context = NULL;
    s->eeee_provider_state = NULL;
    s->mapped_transport_peer = NULL;
    s->mapped_transport_installed = false;
    s->guest_ram_region_peer = NULL;
    s->guest_ram_region_installed = false;
    /* display target already released above; force a fresh one on re-publish */
    s->display_published = false;
    pvg_atomic_set(&s->pending_frames, 0);
    memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
}

/* Reversible mirror of pvg_stop_phase, in two halves.  pvg_quiesce_producers: close the autonomous present roots and
 * quiesce the Session's host-callback producers (0 or -errno).  pvg_join_own_workers: stop and join uniq-vgpu's own
 * present/render workers; it never fails and is safe after a failed producer quiesce (the core export joins them on
 * every path, so no thread of a core outlives its export).  Neither sets the terminal retired/exiting/stop_phase_done
 * flags -- the device is coming back on a new instance. */
/* This core copy's states whose Session callback producers did not reach their terminal barrier (export or a refused
 * creation): kept with their Session, never freed, the copy never unloaded.  QMetal's deferred barrier stored the
 * producer's exception for the main thread; it is rethrown at process exit, before the PCI parent goes (qdp teardown:
 * the shim calls teardown(NULL) on every retired core it kept mapped), never in the middle of a reload. */
static PvgState *pvg_stuck_states;

static void pvg_mark_stuck(PvgState *s)
{
    if (!s->producers_stuck) {
        if (pvg_qvt && pvg_qvt != &s->qvt_storage) {
            s->qvt_storage = *pvg_qvt;    /* the instance this Session runs on, for the rethrow at exit */
        }
        s->producers_stuck = true;
        s->stuck_next = pvg_stuck_states;
        pvg_stuck_states = s;
    }
    pvg_module_residue = true;
}

/* A non-OK producer barrier retains the Session (pvg_mark_stuck). Current callers defer its stored exception until
 * process exit (pvg_teardown); they must not treat a failed barrier as permission to release its owners. */
static int pvg_quiesce_producers_ex(PvgState *s, bool rethrow_now)
{
    qmu_status status;

    if (!s->qmu_dev) {
        return 0;
    }
    /* close autonomous present roots (keep the accepted-control executor) */
    pthread_mutex_lock(&s->present_lock);
    s->present_roots_stopped = true;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);

    status = qmu_session_quiesce_host_callback_producers_deferred(s->qmu_dev);
    if (rethrow_now) {
        qmu_session_rethrow_quiesce(s->qmu_dev);
    }
    if (status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] quiesce producers status=%d%s\n", (int)status,
                rethrow_now ? "" : ": the Session is kept; a stored producer exception is rethrown at exit");
        return -EIO;
    }
    return 0;
}

static void pvg_join_own_workers(PvgState *s)
{
    pthread_mutex_lock(&s->present_lock);
    s->present_worker_stop = true;
    pthread_cond_signal(&s->present_cond);
    pthread_mutex_unlock(&s->present_lock);
    if (s->present_started) {
        pthread_join(s->present_thread, NULL);
        s->present_started = false;
    }
    pthread_mutex_lock(&s->present_lock);
    pvg_present_cancel_locked(s);
    pthread_mutex_unlock(&s->present_lock);

    if (s->render_started) {
        pthread_mutex_lock(&s->render_lock);
        s->render_stop = true;
        pthread_cond_broadcast(&s->render_cond);
        pthread_mutex_unlock(&s->render_lock);
        for (int i = 0; i < s->render_nstarted; i++) {
            pthread_join(s->render_threads[i], NULL);
        }
        s->render_nstarted = 0;
        s->render_started = false;
    }
}

/* Both halves; a non-OK barrier leaves the Session and its workers in place.
 * Its stored exception is delivered at the process-exit teardown boundary. */
static int pvg_stop_phase_reversible(PvgState *s)
{
    int r;

    if (!s->qmu_dev) {
        return 0;
    }
    r = pvg_quiesce_producers_ex(s, false);
    if (r) {
        return r;
    }
    pvg_join_own_workers(s);
    return 0;
}

/* A failed nested producer barrier is terminal for new device operations, but
 * its Session, backing and callback executors remain live until process exit. */
static void pvg_nested_terminal(PvgState *s)
{
    pvg_mark_stuck(s);
    s->realized = false;
    pvg_irq_drop(s);
    g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
               "the Session's callback producers did not reach their barrier; the device is down and its owners stay");
}

/* D-R7-PRESENT, hand-over: the display continues at the geometry and format it
 * presented last (s->fb_*).  A new mode target on the new Session; the scanout
 * keeps its front buffer (the guest's last frame), no black replace.  The
 * reference's display client is the same PGDisplay across didResume: setNub:
 * (7ffb1405b4ef) only drops its current frame, and finishRestore re-presents
 * the page's surface (7ffb14040035 -> _presentSurface 7ffb1403d901), which
 * reaches this target through the render workers already running. */
static void pvg_handover_mode_call(void *opaque)
{
    PvgState *s = ((PvgModeCall *)opaque)->state;
    struct qmu_display_target *next = NULL;
    struct qmu_display_target *outgoing;
    qmu_status status = QMU_OK;

    if (s->qmu_dev) {
        status = qmu_display_publish_mode_target(qmu_session_get_vulkan(s->qmu_dev), s->fb_width,
                                                 s->fb_height, &next);
        g_assert(status == QMU_OK || next == NULL);
    }
    outgoing = s->display_target;
    s->display_target = next;
    s->display_published = true;
    qmu_display_target_release(outgoing);
    s->rendering_frame_width = s->fb_width;
    s->rendering_frame_height = s->fb_height;
    pvg_log(s, "[uniq-vgpu-ml][reload]%s hand-over display: mode target %ux%u on the new Session "
            "(status %d), scanout front kept\n", status != QMU_OK ? "[ERROR]" : "", s->fb_width,
            s->fb_height, (int)status);
}

/* Reset the worker state parked by the reversible stop and start fresh present
 * + render workers on the re-created Session.  `handover`: re-publish the
 * display at its current geometry before the resume (pvg_handover_mode_call);
 * otherwise at the configured mode, as a fresh device. */
static int pvg_restart_workers_ex(PvgState *s, bool handover)
{
    PvgModeCall mode = { .state = s };
    int r;

    pthread_mutex_lock(&s->present_lock);
    s->present_worker_stop = false;
    s->present_roots_stopped = false;
    s->present_timer_active = false;
    s->present_next_fire_us = 0;
    s->present_source_pending = false;
    memset(&s->present_source_owner, 0, sizeof(s->present_source_owner));
    s->present_cmd_head = s->present_cmd_tail = NULL;
    pvg_atomic_set(&s->iosfc_bootstrap_active, 0);
    pthread_mutex_unlock(&s->present_lock);

    pthread_mutex_lock(&s->render_lock);
    s->render_stop = false;
    s->render_head = s->render_tail = NULL;
    pthread_mutex_unlock(&s->render_lock);

    s->render_nstarted = 0;
    for (int i = 0; i < PVG_RENDER_THREADS; i++) {
        r = (i == 1 && PVG_TEST_FAULT("render_start2")) ? -EAGAIN :
            pvg_start_thread(&s->render_threads[i], pvg_render_thread, s, "agfx-render");
        if (r) {
            /* a partial start: the threads already running are this state's and are joined exactly (no thread of
             * a refused creation outlives it) */
            s->render_started = s->render_nstarted > 0;
            return r;
        }
        s->render_nstarted++;
    }
    s->render_started = true;
    r = pvg_start_thread(&s->present_thread, pvg_present_thread, s, "agfx-present");
    if (r) {
        return r;
    }
    s->present_started = true;

    /* re-publish the parked display mode on the device loop */
    if (handover && s->fb_width && s->fb_height) {
        pvg_loop_run_sync(s, pvg_handover_mode_call, &mode);
    } else {
        pvg_loop_run_sync(s, pvg_initial_mode_call, &mode);
    }
    return 0;
}

static int pvg_restart_workers(PvgState *s)
{
    return pvg_restart_workers_ex(s, false);
}

/* D-QDEV-RELOAD-ROLLBACK-EIO: the absolute file a dlopen handle mapped (its link
 * map name; dladdr of one of its symbols as the fallback), or NULL.  g_free it. */
static char *pvg_handle_path(void *h, const char *sym)
{
    struct link_map *lm = NULL;
    Dl_info di;
    void *p;

    if (!h) return NULL;
    if (dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0 && lm && lm->l_name && lm->l_name[0] == '/') {
        return strdup(lm->l_name);            /* NULL on exhaustion: no path, the callers refuse */
    }
    p = sym ? dlsym(h, sym) : NULL;
    if (p && dladdr(p, &di) && di.dli_fname && di.dli_fname[0] == '/') {
        return strdup(di.dli_fname);
    }
    return NULL;
}

/* Driver-agnostic co-residency: stamp a UNIQUE DT_SONAME into a sibling copy of
 * an ELF .so so a plain base-namespace dlopen of the copy yields an INDEPENDENT
 * second instance.
 *
 * Why not dlmopen(LM_ID_NEWLM): a secondary link-map namespace is unsafe for ANY
 * Vulkan ICD that performs an internal dlopen(..., RTLD_GLOBAL) during
 * vkCreateDevice.  glibc's add_to_global_resize() (elf/dl-open.c) grows the
 * namespace's global scope (GL(dl_ns)[nsid]._ns_main_searchlist); a secondary
 * namespace has no base-equivalent main-searchlist backing, so the RTLD_GLOBAL
 * dlopen SIGSEGVs.  The proprietary NVIDIA driver trips this via
 * dlopen("libpthread.so.0", RTLD_GLOBAL) inside vkCreateDevice; Mesa RADV/ANV
 * happen not to, which is the only reason they survived.  Loading the fresh
 * instance in the BASE namespace (where BOOT's vkCreateDevice already works on
 * every driver) is correct for all ICDs and never enters the faulting path.
 *
 * glibc aliases shared objects by SONAME, so a plain dlopen of a copy of
 * libmlapi (SONAME "libmlapi.so") returns the already-mapped BOOT instance.  A
 * distinct SONAME defeats that aliasing without a secondary namespace.  We edit
 * a few bytes of .dynstr in a private copy (dependency-free, in-process) rather
 * than requiring an external patchelf.  The new name must be no longer than the
 * original so it fits the existing string slot.  Returns 0 or -errno; on success
 * `out` holds the copy's path. */
static int pvg_stamp_unique_soname_copy(PvgState *s, const char *src, int src_fd,
                                        char *out, size_t outsz, int *fd_out)
{
    static uint64_t ctr;   /* monotonic in THIS core copy only */
    char soname[32], why[512] = "";
    uvg_elf_info info;
    uint64_t id;
    int rc;

    /* The copy lives beside `src` so libmlapi's $ORIGIN RUNPATH still resolves
     * its sibling deps (they are already resident at reload time, but keep the
     * invariant), in a PRIVATE file (uvg-elf.c: O_EXCL, "<src>.pvgns-XXXXXX"):
     * two qdev-host processes copying one installed libmlapi never share a file.
     * UD-1 H-A: every core copy has its own counter, so a reloaded core would
     * name its first SONAME like its predecessor's, which is still loaded under
     * that name: dlopen would return the predecessor's instance (both cores on one
     * libmlapi copy; caught by T-HA-OUT).  Skip every id whose SONAME a loaded
     * object already has. */
    for (;;) {
        void *h;

        id = __atomic_add_fetch(&ctr, 1, __ATOMIC_RELAXED);
        if (id > 0xffffff) {
            return -EEXIST;
        }
        g_snprintf(soname, sizeof(soname), "ml%06" PRIx64 ".so", id);
        h = dlopen(soname, RTLD_NOW | RTLD_NOLOAD);
        if (!h) {
            break;
        }
        dlclose(h);
    }
    rc = uvg_elf_private_copy_fd(src_fd, src, "pvgns", soname, false, out, outsz, fd_out, &info, why, sizeof(why));
    if (rc) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] stamp unique SONAME on %s: %s\n", src, why);
    }
    return rc;
}

/* D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK: load `new_path` as a fresh co-resident libmlapi
 * instance (unique-SONAME copy, RTLD_NOW: every symbol resolved) and bind its
 * vtable WITHOUT touching the live Session, so a successor that cannot be loaded is
 * refused before anything is suspended or torn down.  On failure the reason is
 * kept in s->last_reload_error and returned as -errno: -ENOENT/-ENOEXEC from the
 * copy (missing or not an ELF .so with a SONAME), -ELIBACC when dlopen fails
 * (e.g. an undefined symbol), -ENOSYS when a required entry point is missing (with
 * display-ppi also qmu_display_set_mode_list, which every new Session then needs).  A
 * copy that dlopen'ed but failed the bind stays mapped (it is never used, and its
 * constructors already ran; this is the previous behaviour). */
/* src_fd >= 0: load the exact image an earlier load kept (a rollback: the predecessor's bytes, whatever new_path holds
 * now); else one read of new_path.  *img_fd: the private image's descriptor (the caller's), the identity a later
 * rollback to this instance loads from. */
/* Item 3: the path a load admits is absolute and names the file its image is read from: a relative spelling is
 * resolved against the working directory here, once, before the read; the image, the record's QMU_INSTANCE and every
 * later rollback use that one string.  0, or -errno (no working directory, too long). */
static int pvg_admit_path(const char *in, char *out, size_t outsz)
{
    char cwd[PATH_MAX];

    if (!in || !in[0]) {
        return -EINVAL;
    }
    if (in[0] == '/') {
        return (size_t)g_snprintf(out, outsz, "%s", in) < outsz ? 0 : -ENAMETOOLONG;
    }
    if (!getcwd(cwd, sizeof(cwd))) {
        return -errno;
    }
    return (size_t)g_snprintf(out, outsz, "%s/%s", strcmp(cwd, "/") ? cwd : "", in) < outsz ? 0 : -ENAMETOOLONG;
}

static int pvg_reload_preload(PvgState *s, const char *new_path_in, int src_fd, void **ns_out,
                              struct pvg_qmu_vt *nvt, long *lmid_out, int *img_fd, char *admitted, size_t admsz)
{
    const char *miss = NULL;
    const char *new_path = admitted;
    void *ns;
    long lmid = -1;
    char uniq_path[PATH_MAX];
    int r, ifd = -1;
    bool same;

    *img_fd = -1;
    r = pvg_admit_path(new_path_in, admitted, admsz);
    if (r) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "library path %.300s is not admissible: %s",
                   new_path_in ? new_path_in : "(none)", strerror(-r));
        if (admsz) {
            admitted[0] = '\0';
        }
        return r;
    }
    r = pvg_stamp_unique_soname_copy(s, new_path, src_fd, uniq_path, sizeof(uniq_path), &ifd);
    if (r) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "cannot copy %s for loading: %s", new_path, strerror(-r));
        return r;
    }
    /* No RTLD_NODELETE: a copy that retires cleanly is unloaded after the next
     * reload (qmu_retired_ns); one without the retire entry is never dlclosed. */
    ns = dlopen(uniq_path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
    /* the object mapped is the private image written from the one read of new_path (uvg-elf.c) */
    same = ns && uvg_elf_handle_is_file(ns, ifd);   /* the handle's own mapping (item 4), not a path */
    /* The mapping survives unlink on Linux; drop the on-disk copy so reloads do
     * not accumulate files. */
    unlink(uniq_path);
    if (ns && same) {
        *img_fd = ifd;            /* kept: the identity of this instance's bytes */
    } else {
        close(ifd);
    }
    if (ns && !same) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "the private image of %s was replaced before "
                   "it was loaded", new_path);
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s\n", s->last_reload_error);
        return -EIO;   /* the copy stays mapped, never used (as for a failed bind) */
    }
    if (!ns) {
        const char *why = dlerror();

        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "dlopen %s: %s", new_path,
                   why ? why : "(no dlerror)");
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] dlopen %s (unique-soname copy of %s): %s\n",
                uniq_path, new_path, why ? why : "(no dlerror)");
        return -ELIBACC;
    }
    lmid = LM_ID_BASE;
    dlinfo(ns, RTLD_DI_LMID, &lmid);   /* LM_ID_BASE: base-namespace co-residency */
    memset(nvt, 0, sizeof(*nvt));
    if (!pvg_qmu_vt_bind(nvt, ns, lmid, &miss)) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "%s is missing %s (not a libmlapi?)",
                   new_path, miss ? miss : "(unknown)");
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s missing %s (not a libmlapi?)\n",
                new_path, miss ? miss : "(unknown)");
        close(*img_fd);
        *img_fd = -1;
        return -ENOSYS;
    }
    /* D-ARM64-DISPLAY-PHYSICAL-SIZE (ruling 20261130T130421Z): the binder takes qmu_display_set_mode_list as
     * optional, but with display-ppi every new Session needs it (pvg_create_session refuses without it).
     * Refuse such a successor here, before any suspend or teardown, as an unloadable one (778b7278b): the
     * live Session keeps serving.  Without display-ppi the export stays optional. */
    if (s->display_ppi && !nvt->display_set_mode_list) {
        /* The reason first: last_reload_error is 512 bytes, so a long path is what gets cut, never the
         * missing symbol or the display-ppi (ruling 20261202T110258Z). */
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "no qmu_display_set_mode_list, which display-ppi=%u needs, in %s", s->display_ppi, new_path);
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] no qmu_display_set_mode_list, which display-ppi=%u needs, in %s\n",
                s->display_ppi, new_path);
        close(*img_fd);
        *img_fd = -1;
        return -ENOSYS;
    }
    *ns_out = ns;
    *lmid_out = lmid;
    return 0;
}

/* Item 6 (ruling 20261203T131554Z): does this Session state continue the display client's list?  The QMetal-private
 * QMXT extension after the DSGP bytes (QMetal UD2-W7K 07e0c7e8a src/unified/qmu_suspend_state.h kExt*, ported from
 * qmu_suspend_state.cpp ext_find :349 and crc32_ieee :318): a footer { u32 'QMXT', u32 version 1, u32 records_bytes,
 * u32 crc32(records) } at the very end, preceded by records { u32 tag, u32 length, payload, zero pad to 8 }, and a DSGP
 * header (8 bytes) before them.  True exactly when the extension is well framed and holds one kExtDisplayAttach (7)
 * record: the suspender handed the client's list over.  A legacy state (QMetal ec9e59932: no extension, or no tag 7)
 * does not; a damaged extension or a duplicated tag 7 does not either (the resume refuses it, QMetal 07e0c7e8a
 * qmu_session.cpp :24840). */
static uint32_t pvg_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
#define PVG_QMXT_MAGIC        0x54584d51u
#define PVG_QMXT_FOOTER_BYTES 16u
#define PVG_QMXT_DISPLAY_ATTACH 7u
static bool pvg_state_carries_display_list(const void *blob, size_t len)
{
    const uint8_t *b = blob, *f, *p;
    uint32_t bytes, tag7 = 0;
    size_t at = 0;

    if (!b || len < PVG_QMXT_FOOTER_BYTES + 8) {
        return false;
    }
    f = b + len - PVG_QMXT_FOOTER_BYTES;
    if (pvg_le32(f) != PVG_QMXT_MAGIC || pvg_le32(f + 4) != 1) {
        return false;
    }
    bytes = pvg_le32(f + 8);
    if (bytes > len - PVG_QMXT_FOOTER_BYTES - 8 || (bytes & 7u) || uvg_crc32(f - bytes, bytes) != pvg_le32(f + 12)) {
        return false;
    }
    p = f - bytes;
    while (at < bytes) {
        uint32_t n;

        if (bytes - at < 8) {
            return false;
        }
        n = pvg_le32(p + at + 4);
        if (n > bytes - at - 8) {
            return false;
        }
        tag7 += pvg_le32(p + at) == PVG_QMXT_DISPLAY_ATTACH;
        at += ((size_t)8 + n + 7) & ~(size_t)7;
    }
    return tag7 == 1;
}

/* A libmlapi whose resume restores the display client's list (QMetal UD2-W7K: kExtDisplayAttach format 2) exports
 * qmu_display_attach.  The export alone proves nothing about the state being resumed (a legacy suspender's state has
 * no list): the list is continued exactly when this instance can consume it AND the state carries it. */
static bool pvg_instance_restores_display_list(const struct pvg_qmu_vt *vt)
{
    return vt && vt->handle && dlsym(vt->handle, "qmu_display_attach") != NULL;
}

static bool pvg_resume_continues_display_list(const struct pvg_qmu_vt *vt, const void *blob, size_t len)
{
    return blob && pvg_instance_restores_display_list(vt) && pvg_state_carries_display_list(blob, len);
}

/* The Session a creation makes, then the display client's list: a Session that will resume a state continuing the
 * client's list gets no list before the resume (neither the configured display-ppi list, a construction default that
 * QMetal 07e0c7e8a would take for newer client input, nor the single accepted mode); every other Session gets the
 * configured list at construction and the accepted ui_info mode before any resume (setNub: -> setModeList:, as
 * before).  0, or -errno: the Session could not be created, or the accepted mode could not be installed (the
 * accepted state is cleared and the creation is refused, never continued into a resume). */
static int pvg_create_session_for(PvgState *s, const void *blob, size_t len, const char *who)
{
    bool continues = pvg_resume_continues_display_list(pvg_qvt, blob, len);
    int r;

    s->create_restores_list = continues;
    r = pvg_create_session(s);
    s->create_restores_list = false;
    if (r) {
        return r;
    }
    if (continues) {
        pvg_log(s, "[uniq-vgpu-ml][reload] %s: the resumed state continues the display client's list (QMXT tag 7): "
                "no list installed before the resume\n", who);
        return 0;
    }
    return pvg_reinstall_ui_info_mode_list(s, who);
}

/* Switch the active vtable to a preloaded instance (pvg_reload_preload) and re-create the Session on it (re-adopting
 * the parked PvgState).  Caller holds backing_lock and has torn the previous Session down.  blob: the state the new
 * Session will resume (NULL: a fresh Session).  On failure the caller rolls back (a stateful reload) or the device is
 * down. */
static int pvg_reload_adopt_and_create(PvgState *s, const char *new_path, void *ns,
                                       const struct pvg_qmu_vt *nvt, long lmid, int img_fd, const void *blob,
                                       size_t blob_len)
{
    int r;

    /* the new instance's image identity; the previous one is kept until the next switch (a rollback loads it) */
    if (s->qmu_prev_image_fd >= 0) {
        close(s->qmu_prev_image_fd);
    }
    s->qmu_prev_image_fd = s->qmu_image_fd;
    s->qmu_image_fd = img_fd;

    /* Switch the active vtable: every qmu_* call now targets the NEW instance. */
    s->qvt_storage = *nvt;
    pvg_qvt = &s->qvt_storage;
    s->qmu_ns = ns;
    s->qmu_lmid = lmid;

    /* Nothing refers to the retired copy any more: its Session is destroyed, its
     * threads joined (library_retire) and the vtable points at the new instance.
     * Unload it (D-RELOAD-RESIDUE: +1 thread, +5 mappings and its resident code
     * per reload before). */
    if (s->qmu_retired_ns) {
        void *retired = s->qmu_retired_ns;

        s->qmu_retired_ns = NULL;
        if (dlclose(retired) != 0) {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] dlclose of the retired instance: %s\n", dlerror());
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload] retired instance %p closed\n", retired);
        }
    }

    pvg_log(s, "[uniq-vgpu-ml][reload] loaded %s lmid=%ld; re-creating Session...\n",
            new_path, lmid);

    /* Register the host log callback on the NEW instance BEFORE qmu_create_extended
     * (qmu_log_set_callback is per-instance/global; a fresh namespace starts with
     * none) so the new build's create-time banner flows through our callback and
     * is captured in s->backend_banner for the health/identity report. */
    qmu_log_set_callback(pvg_qmu_log_callback, s);

    /* Re-resolve the private peers + re-create the Session on the new instance, re-adopting the parked PvgState (same
     * config built from s), with the display client's list as pvg_create_session_for decides (item 6: a failed
     * re-install of the accepted mode is returned, never dropped before a resume). */
    r = pvg_create_session_for(s, blob, blob_len, new_path);
    if (r) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] re-create Session on %s failed: %s\n",
                new_path, strerror(-r));
        return r;
    }
    return 0;
}

/* Preload + adopt in one step: the rollback path, whose library served the guest
 * a moment ago.  On failure the device is down. */
static int pvg_reload_load_and_create(PvgState *s, const char *new_path, int src_fd, const void *blob,
                                      size_t blob_len)
{
    struct pvg_qmu_vt nvt;
    void *ns = NULL;
    long lmid = -1;
    char adm[PATH_MAX];
    int img = -1, r = pvg_reload_preload(s, new_path, src_fd, &ns, &nvt, &lmid, &img, adm, sizeof(adm));

    return r ? r : pvg_reload_adopt_and_create(s, adm, ns, &nvt, lmid, img, blob, blob_len);
}

/* Plan Q4-Q6 / H1 (apple-virgl analysis/20261118-QMETAL-PLAN-SUSPEND-RESUME-RELOAD.md
 * section 3): the transparent reload carries the guest-programmed device state
 * across the Session re-creation as Apple's VM save/restore does -- willSuspend +
 * finishSuspend on the old Session (blob = reference DSGP v2), then
 * willResumeWithSuspendState + didResume on the new one.  B refusing the blob
 * rolls back to the previous library, resumed from the same blob. */
static bool pvg_vt_can_suspend(const struct pvg_qmu_vt *vt)
{
    /* The blob is allocated by the suspending instance; a co-resident instance
     * loaded RTLD_DEEPBIND may resolve malloc to a different allocator than the
     * plugin's (live: mimalloc free of a glibc blob -> segfault), so the blob is
     * copied and released by its owner's own free. */
    return vt && vt->session_will_suspend && vt->session_finish_suspend && vt->suspend_state_free;
}
static bool pvg_vt_can_resume(const struct pvg_qmu_vt *vt)
{
    return vt && vt->session_will_resume && vt->session_did_resume;
}
static int pvg_resume_from_blob(PvgState *s, const void *blob, size_t len, const char *who)
{
    uint32_t code = 0;
    int q;

    if (!pvg_vt_can_resume(pvg_qvt)) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s has no suspend/resume API: state hand-over refused\n", who);
        return -ENOSYS;
    }
    q = pvg_qvt->session_will_resume(s->qmu_dev, blob, len, &code);
    if (q != 0) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s refused the suspend state (willResume code %u)\n", who, code);
        return -EPROTO;
    }
    /* The display client is attached and its frame handler live when didResume's
     * finishRestore re-presents the current surface (D-R7-PRESENT): start the
     * workers and publish the current geometry first. */
    q = pvg_restart_workers_ex(s, true);
    if (q != 0) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s: restart workers before didResume failed: %s\n",
                who, strerror(-q));
        return q;
    }
    q = pvg_qvt->session_did_resume(s->qmu_dev);
    if (q != 0) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s didResume failed (%d)\n", who, q);
        return -EIO;
    }
    pvg_log(s, "[uniq-vgpu-ml][reload] state hand-over: %s resumed from the %zu-byte suspend state\n", who, len);
    return 0;
}

static int pvg_backend_reload_body(PvgState *s, const char *new_path, int reset)
{
    void *blob = NULL;
    size_t blob_len = 0;
    char *old_path = NULL, *new_qmu_path = NULL;
    char pre_path[PATH_MAX];
    struct pvg_qmu_vt pre_vt;
    void *pre_ns = NULL;
    long pre_lmid = -1;
    int pre_img = -1;
    bool stateful, ui_accepted0;
    int r;

    if (!s || !new_path || !*new_path) {
        return -EINVAL;
    }
    pthread_mutex_lock(&s->backing_lock);
    ui_accepted0 = s->ui_info_accepted;

    /* D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK: load and bind the successor FIRST, before the
     * suspend (after finishSuspend the old Session cannot simply continue) and before
     * the teardown.  A successor that cannot be loaded (missing, not a libmlapi, or a
     * dlopen failure such as an undefined symbol) is refused here: nothing has been
     * suspended or destroyed, the current Session keeps serving the guest, and the
     * reason is kept for the backend report and the host's reply.  Item 3: the path it
     * admits (pre_path) is absolute, the one its image was read from. */
    s->last_reload_error[0] = '\0';
    r = pvg_reload_preload(s, new_path, -1, &pre_ns, &pre_vt, &pre_lmid, &pre_img, pre_path, sizeof(pre_path));
    if (r) {
        if (s->qmu_dev) {
            pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK: reload of %s refused before any teardown (%s): "
                    "the current Session (%s) continues unchanged\n", new_path, s->last_reload_error,
                    s->qmu_path ? s->qmu_path : "?");
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] reload of %s refused (%s): the device was already "
                    "down, there is no Session to keep\n", new_path, s->last_reload_error);
        }
        pthread_mutex_unlock(&s->backing_lock);
        return r;
    }
    stateful = s->qmu_dev && !reset && pvg_vt_can_suspend(pvg_qvt);

    /* Item 4/8: what a stateful reload needs past willSuspend is acquired before it, so a failure there is a refusal
     * that changes nothing: the rollback image of the running instance, the predecessor's path (resolved when an older
     * realize stored a bare SONAME, D-QDEV-RELOAD-ROLLBACK-EIO) and the successor's admitted path. */
    if (stateful && s->qmu_image_fd < 0) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "no rollback image of the running libmlapi %s "
                   "is pinned: the reload is refused before willSuspend", s->qmu_path ? s->qmu_path : "?");
        r = -ENOENT;
        goto refuse;
    }
    if (s->qmu_path && s->qmu_path[0] != '/') {
        void *h = dlopen(s->qmu_path, RTLD_NOW | RTLD_NOLOAD);

        old_path = pvg_handle_path(h, "qmu_destroy");
        if (h) dlclose(h);
        if (old_path) {
            pvg_log(s, "[uniq-vgpu-ml][reload] previous library %s resolved to %s\n", s->qmu_path, old_path);
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] previous library %s is not a resolvable file path: "
                    "a rollback cannot re-create it\n", s->qmu_path);
        }
        if (stateful && !old_path) {
            g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "the running libmlapi %s has no resolvable "
                       "file path for a rollback: the reload is refused before willSuspend", s->qmu_path);
            r = -ENOENT;
            goto refuse;
        }
    } else if (s->qmu_path) {
        old_path = strdup(s->qmu_path);
        if (!old_path) {
            g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "no memory for the predecessor's path: the "
                       "reload is refused before willSuspend");
            r = -ENOMEM;
            goto refuse;
        }
    }
    new_qmu_path = strdup(pre_path);
    if (!new_qmu_path) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "no memory for the successor's path: the reload "
                   "is refused before willSuspend");
        r = -ENOMEM;
        goto refuse;
    }

    /* Transparent reload (no --reset): suspend the live Session first, while the
     * vtable is still A and before the reversible stop (whose producer quiesce
     * closes root admission for good, so a drain could not finish after it). */
    if (stateful) {
        void *owned = NULL;
        int q = pvg_qvt->session_will_suspend(s->qmu_dev);
        if (q != 0) {
            /* D-MAPPER-RELOAD: willSuspend refuses before it changes anything (QMetal returns ahead of
             * _runState = EnteringSuspend and the FIFO quiesce, e.g. a pre-hand-over library with live
             * iosfc_mapper mappings), so the old Session is intact and keeps serving the guest: the
             * reload is refused, nothing is torn down (re-creating without the state would lose the
             * guest's GPU and video state; apple-virgl evidence/runs/main-v41-20261122 RELOAD
             * DISCRIMINATOR).  The caller replies "err reload: Device or resource busy"; use a cold
             * restart to change the library. */
            pvg_log(s, "[uniq-vgpu-ml][reload] suspend refused (%d) by the loaded library: reload of %s "
                    "refused, the current Session continues unchanged (cold restart to change it)\n", q, new_path);
            r = -EBUSY;
            goto refuse;
        }
        q = pvg_qvt->session_finish_suspend(s->qmu_dev, &owned, &blob_len);
        if (q == 0 && owned) {
            /* item 8: past willSuspend a failed copy is a qualified loss (as a failed finishSuspend), never a fatal
             * allocator */
            blob = blob_len <= UINT32_MAX ? malloc(PVG_TEST_ALLOC("nested_blob_alloc", blob_len ? blob_len : 1)) : NULL;
            if (blob) {
                memcpy(blob, owned, blob_len);       /* plugin-owned copy */
            }
            pvg_qvt->suspend_state_free(owned);       /* released by the instance that made it */
        }
        if (q != 0 || !blob) {
            /* finishSuspend failed after willSuspend accepted (e.g. a drain timeout), or its state could not be
             * copied: the readers are already quiesced, so the old Session cannot simply continue: fall back to the
             * legacy re-create. */
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] suspend refused (%d)%s: reload: guest GPU state lost\n", q,
                    q == 0 ? " (no memory for the state copy)" : "");
            free(blob);
            blob = NULL;
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload] suspend state captured: %zu bytes\n", blob_len);
        }
    } else if (s->qmu_dev && !reset) {
        pvg_log(s, "[uniq-vgpu-ml][reload] current libmlapi has no suspend API: legacy reload "
                "(guest GPU state lost)\n");
    }

    /* On a re-entry after a FAILED reload the Session is already NULL (dead
     * device): skip the stop + teardown and go straight to loading a (rollback)
     * instance.  Otherwise do the reversible quiesce + symmetric teardown. */
    if (s->qmu_dev) {
        r = pvg_stop_phase_reversible(s);
        if (r) {
            pvg_nested_terminal(s);
            pthread_mutex_unlock(&s->backing_lock);
            free(blob);
            free(old_path);
            free(new_qmu_path);
            if (pre_img >= 0) {
                close(pre_img);
            }
            return r;
        }
        /* crash-safe full in-process teardown: qmu_destroy joins the four QMetal
         * workers and releases the VkDevice, then the host owners are leak-reset.
         * Leaves s->qmu_dev == NULL, device state parked in PvgState. */
        pvg_reload_teardown(s);
    }
    g_assert(!s->qmu_dev);

    r = pvg_reload_adopt_and_create(s, pre_path, pre_ns, &pre_vt, pre_lmid, pre_img, blob, blob_len);
    if (!r && blob) {
        r = pvg_resume_from_blob(s, blob, blob_len, pre_path);   /* starts the workers itself */
    }
    if (r && blob && old_path) {
        /* Rollback (plan section 3 step 5): B refused the state, or its creation (Session, accepted mode) failed;
         * re-create A and resume it from the SAME blob.  The reload itself still fails.  B goes only after an OK
         * producer barrier (QMetal ec9e59932: a non-OK status never authorizes qmu_destroy); a B whose producers
         * did not reach it is kept, and A is not loaded over it. */
        int rb;

        pvg_log(s, "[uniq-vgpu-ml][reload] rolling back to %s with the same suspend state\n", old_path);
        if (s->qmu_dev) {
            rb = pvg_stop_phase_reversible(s);   /* B's producers, then B's workers, if any */
            if (rb) {
                pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] rollback impossible: the refused Session's producers did not "
                        "reach their barrier (%d); it is kept, the device is down: guest GPU state lost\n", rb);
                pvg_nested_terminal(s);
                pthread_mutex_unlock(&s->backing_lock);
                free(blob);
                free(old_path);
                free(new_qmu_path);
                return r;
            }
            pvg_reload_teardown(s);
        }
        s->ui_info_accepted = ui_accepted0;  /* A's client state, as the guest saw it before this reload */
        /* the predecessor's exact image (kept at its load), never a reread of old_path */
        rb = s->qmu_prev_image_fd >= 0 ? pvg_reload_load_and_create(s, old_path, s->qmu_prev_image_fd, blob, blob_len)
                                       : -ENOENT;
        if (!rb) rb = pvg_resume_from_blob(s, blob, blob_len, old_path);
        if (!rb) {
            if (strcmp(s->qmu_path ? s->qmu_path : "", old_path)) {
                char *keep = strdup(old_path);

                if (keep) {
                    g_free(s->qmu_path);
                    s->qmu_path = keep;
                }
            }
            pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK OK: %s resumed, reload of %s refused\n",
                    old_path, pre_path);
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] rollback failed: reload: guest GPU state lost\n");
        }
        pthread_mutex_unlock(&s->backing_lock);
        free(blob);
        free(old_path);
        free(new_qmu_path);
        return r;
    }
    if (r) {
        pthread_mutex_unlock(&s->backing_lock);
        free(blob);
        free(old_path);
        free(new_qmu_path);
        return r;   /* device dead; caller rolls back */
    }
    /* a hand-over started the workers before didResume (pvg_resume_from_blob) */
    r = blob ? 0 : pvg_restart_workers(s);
    free(blob);
    free(old_path);
    if (r) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] restart workers failed: %s\n", strerror(-r));
        free(new_qmu_path);
        pthread_mutex_unlock(&s->backing_lock);
        return r;
    }

    /* In-place device reset re-handshake: re-arm the firmware identity and bump
     * the handshake generation (host-side stand-in for the guest kext's
     * HandshakeGeneration bump; the live gate measures the real guest bump). */
    if (reset) {
        pvg_fw_identity_rearm(s, "backend reload");
        s->handshake_generation++;
    }
    s->reload_count++;
    g_free(s->qmu_path);
    s->qmu_path = new_qmu_path;          /* reserved before willSuspend (item 8) */

    pvg_log(s, "[uniq-vgpu-ml][reload] RELOAD #%" PRIu64 " OK -> %s lmid=%ld "
            "handshake_gen=%" PRIu64 " qmu_errors=%" PRIu64 " banner='%s'\n",
            s->reload_count, pre_path, s->qmu_lmid, s->handshake_generation,
            s->qmu_error_count, s->backend_banner);
    pthread_mutex_unlock(&s->backing_lock);
    return 0;

refuse:
    /* before willSuspend: nothing changed, the current Session keeps serving (the preloaded copy stays mapped, never
     * used, as after a failed bind) */
    pvg_log(s, "[uniq-vgpu-ml][reload] reload of %s refused before willSuspend: %s\n", new_path,
            s->last_reload_error[0] ? s->last_reload_error : strerror(-r));
    pthread_mutex_unlock(&s->backing_lock);
    if (pre_img >= 0) {
        close(pre_img);
    }
    free(old_path);
    free(new_qmu_path);
    return r;
}

/* The host runs reload() quiesced (qdev-host: quiesce -> reload -> resume, all on its
 * main loop): this thread holds the guest-memory table write side (pvg_memory_quiesce)
 * for the whole call.  The reload drain -- qmu_session_quiesce_host_callback_producers
 * (accepted-work barrier, FIFO/EXEC3/display worker joins), qmu_destroy's
 * qmu_vk_wait_all_retired -- waits for work the guest's doorbells already handed to
 * QMetal, and that work reads/writes guest memory through lookups that wait for the
 * same write side: reload would wait on them while they wait on reload.  Observed live
 * (apple-virgl evidence/runs/uiinfo-main-candidate-20261118T1813Z G7: qdev-host
 * deadlocked, guest lost) and deterministically in selftest step 10d (root-FIFO worker
 * qmu_process_root_fifo -> pvg_map -> rdlock vs this thread in
 * qmu_session_quiesce_host_callback_producers).  QMetal's contract for that drain is
 * that its caller holds no lock accepted work depends on ("no main-AIO/BQL dependency
 * locks may be held", qmu_session.cpp); the reference teardown runs under QEMU's RCU
 * read side, which never blocks lookups.  A reload does not change the guest memory
 * map, and no map change can arrive during the call (DMA map/unmap reach the plugin
 * only from the same host main loop, which is inside this call), so lift the write side
 * for the duration -- the same lift pvg_qmetal_device_reset makes for the same drain
 * shape -- and take it back before returning to the host.  IRQs stay held (latched)
 * throughout; the host's resume delivers them.  Lifting also keeps the re-created
 * Session's own lookups on this thread off a read lock of a write side it holds. */
int pvg_backend_reload(PvgState *s, const char *new_path, int reset)
{
    bool was_quiesced;
    int r;

    if (!s) {
        return -EINVAL;
    }
    was_quiesced = s->mem.quiesced;
    if (was_quiesced) {
        pvg_memory_resume(s);
    }
    r = pvg_backend_reload_body(s, new_path, reset);
    if (was_quiesced && !s->producers_stuck) {
        pvg_memory_quiesce(s);
    }
    return r;
}

/* =========================================================== warm swap (v3)
 *
 * The FROZEN envelope for the DISPLAY GPU is the PVG MMIO/FIFO register
 * contract (pvg_regs.h), the ch5/virtqueue framing and the DeviceInfo
 * capability-negotiation MECHANISM -- NOT the backend behind it. abi_tag
 * reports that envelope version; swap repoints the VARIABLE backend identity
 * under the host's quiesce (which stalls all guest-RAM access + IRQ delivery,
 * so the accelerated backend freezes while the host's memfd scanout keeps
 * presenting the LAST frame -> the screen is held, not blacked). The guest's
 * FIXED resident picks up the new backend on its next in-place reset
 * re-handshake. Mirrors the apple-videotoolbox inc1 primitive. */
#define PVG_ENVELOPE_VERSION "pvg-envelope-1"   /* PVG MMIO/FIFO contract, protocol v6 */

static const pvg_backing_v1 pvg_builtin_A = {
    PVG_BACKING_ABI, "A", "qmetal-backend-A", 0
};

/* Apply a backing descriptor to the live state. Caller holds s->backing_lock. */
static void pvg_apply_backing(PvgState *s, const pvg_backing_v1 *b)
{
    g_strlcpy(s->backing_tag, b->tag ? b->tag : "?", sizeof(s->backing_tag));
    g_strlcpy(s->backend_version,
              b->backend_version ? b->backend_version : "", sizeof(s->backend_version));
}

/* qdp v3 swap op: resolve `arg` to a backing and apply it, quiesced.
 *   ""/"default"/"A"/"builtin:A" -> built-in A (boot backend)
 *   any other string             -> dlopen it as a backing .so (pvg_backing_v1)
 * On a successful .so swap the previous dlopen handle is closed. Returns 0 or
 * -errno. qdev-host has already quiesced the device before calling this (the
 * memory table write-lock is held, the backend cannot touch guest RAM); it
 * resumes after. A backing's hold_ms widens that quiesce window so the live
 * crux probe can characterise how long the resident holds basic scanout. */
static int pvg_swap(void *priv, const char *arg)
{
    PvgState *s = priv;
    if (!s) return -EINVAL;
    if (s->producers_stuck) return -ENODEV;
    const char *a = arg ? arg : "";
    const pvg_backing_v1 *b = NULL;
    void *newh = NULL;

    if (*a == '\0' || !strcmp(a, "default") || !strcmp(a, "A") || !strcmp(a, "builtin:A")) {
        b = &pvg_builtin_A;
    } else {
        newh = dlopen(a, RTLD_NOW | RTLD_LOCAL);
        if (!newh) {
            pvg_log(s, "[uniq-vgpu-ml][warmswap][ERROR] swap: dlopen %s: %s\n", a, dlerror());
            return -ENOENT;
        }
        pvg_backing_fn fn = (pvg_backing_fn)dlsym(newh, PVG_BACKING_SYMBOL);
        if (!fn) {
            pvg_log(s, "[uniq-vgpu-ml][warmswap][ERROR] swap: %s: no %s symbol\n",
                    a, PVG_BACKING_SYMBOL);
            dlclose(newh);
            return -ENOEXEC;
        }
        b = fn();
        if (!b || b->abi != PVG_BACKING_ABI) {
            pvg_log(s, "[uniq-vgpu-ml][warmswap][ERROR] swap: %s: bad backing ABI\n", a);
            dlclose(newh);
            return -ENOEXEC;
        }
    }

    pthread_mutex_lock(&s->backing_lock);
    pvg_apply_backing(s, b);
    void *oldh = s->backing_h;
    s->backing_h = newh;          /* NULL for the builtin */
    uint32_t hold_ms = b->hold_ms;
    pthread_mutex_unlock(&s->backing_lock);
    if (oldh) dlclose(oldh);

    pvg_log(s, "[uniq-vgpu-ml][warmswap] WARM-SWAP backend -> tag '%s' version '%s' "
            "hold_ms=%u %s%s (envelope %s frozen)\n",
            b->tag ? b->tag : "?", b->backend_version ? b->backend_version : "",
            hold_ms, newh ? "from " : "(builtin)", newh ? a : "", PVG_ENVELOPE_VERSION);

    /* Widen the quiesce window (crux probe): the accelerated backend stays
     * frozen this long while the host memfd holds the last frame. Bounded. */
    if (hold_ms) {
        if (hold_ms > 5000) hold_ms = 5000;
        struct timespec ts = { hold_ms / 1000, (long)(hold_ms % 1000) * 1000000L };
        nanosleep(&ts, NULL);
    }
    return 0;
}

/* The FROZEN envelope/transport version (NOT the backend command/capability set) is the core's
 * uvg_core_ops.envelope; the shim answers qdp v3 abi_tag with it (UD-1 H-A). */

/* qdp v4 reload op: full in-process REAL-renderer (libmlapi/QMetal) reload.
 * The host has already quiesced the device (memory write-lock + IRQ hold); it
 * resumes after.  `path` is the new libmlapi .so; QDP_RELOAD_RESET arms the
 * in-place device-reset re-handshake. */
static int pvg_reload_op(void *priv, const char *path, uint32_t flags)
{
    PvgState *s = priv;
    if (!s) return -EINVAL;
    if (s->producers_stuck) return -ENODEV;
    return pvg_backend_reload(s, path, (flags & QDP_RELOAD_RESET) ? 1 : 0);
}

/* qdp v4 backend_report op: the reload health-gate reads this before and after
 * a reload (envelope frozen? handshake bumped? 0 new QMU errors? gpuRestart
 * within budget?). */
static const char *pvg_backend_report(void *priv, char *buf, size_t len)
{
    PvgState *s = priv;
    if (!s || !buf || !len) return NULL;
    pthread_mutex_lock(&s->backing_lock);
    g_snprintf(buf, len,
               "envelope=%s reloads=%" PRIu64 " handshake_gen=%" PRIu64
               " qmu_errors=%" PRIu64 " gpu_restarts=%" PRIu64 " lmid=%ld instance=%p"
               " state_handover=%d handover_flush=%d device=%s legacy_log_messages=%" PRIu64
               " path=%s banner='%s' last_reload_error='%s'",
               PVG_ENVELOPE_VERSION, s->reload_count, s->handshake_generation,
               s->qmu_error_count, s->qmu_gpu_restart_count, s->qmu_lmid, s->qmu_ns,
               (!s->producers_stuck && pvg_vt_can_suspend(pvg_qvt) && pvg_vt_can_resume(pvg_qvt)) ? 1 : 0,
               (!s->producers_stuck && pvg_vt_can_suspend(pvg_qvt) && pvg_vt_can_resume(pvg_qvt) &&
                pvg_qvt->suspend_state_capabilities && (pvg_qvt->suspend_state_capabilities() & 1u)) ? 1 : 0,
               s->producers_stuck ? "down" : "up", __atomic_load_n(&pvg_log_context.messages, __ATOMIC_RELAXED),
               s->qmu_path ? s->qmu_path : "?", s->backend_banner,
               s->last_reload_error);
    pthread_mutex_unlock(&s->backing_lock);
    return buf;
}

/* =========================================================== UD-1 H-A: the reloadable core
 * This file is uniq-vgpu-core.so: the shim (uvg-shim.c, frozen) loads it and can replace it under a live guest
 * (apple-virgl analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md section 2).  A core reload is the libmlapi reload's
 * hand-over one level up: the old core suspends its Session (willSuspend + finishSuspend, DSGP v2 + QMXT blob), stops
 * and joins every thread of its own, destroys the Session and serializes the device state it holds outside QMetal
 * (scanout memfd, VRAM, IRQ line, PCI identity, cursor, display client, counters) into a UVGH record; the new core
 * builds the device from that record on a fresh libmlapi copy and resumes the Session from the blob (willResume +
 * didResume), quiesced.  Every record tag below is in the record; the must-understand ones (MU) cannot be skipped by
 * a successor. */
enum {
    UVGT_IDENT = 1,         /* MU: build id, envelope, export flags */
    UVGT_CONFIG = 2,        /* MU: the device configuration fixed in config space / the Session config */
    UVGT_QMU_STATE = 3,     /* MU: the QMetal suspend blob (absent: --reset, or the suspend failed) */
    UVGT_QMU_INSTANCE = 4,  /* MU: the libmlapi file the Session ran on */
    UVGT_SCANOUT = 5,       /* MU: the scanout memfd (fd index), slots, front, held, geometry, DISP-D1 dmabuf */
    UVGT_IRQ = 6,           /* MU: gate, latched raise, the client's trigger index, the INTx level state */
    UVGT_PCI_ID = 7,        /* MU: firmware identity armed */
    UVGT_CURSOR = 8,        /* MU: the cursor image and position */
    UVGT_DISPLAY = 9,       /* MU: the display client (fb geometry, render-start mode, accepted UI request) */
    UVGT_COUNTERS = 10,     /* monotonic counters */
    UVGT_STRINGS = 11,      /* banner, backing identity, last reload error */
    UVGT_VRAM = 12,         /* MU: the internal VRAM mapping (map index) */
    UVGT_TEST_EXTRA = 0x7e, /* TEST ONLY (UVG_CORE_TEST_EXTRA_TAG): an optional tag older cores do not know */
};
#define UVG_MU UVG_TAG_MUST_UNDERSTAND
#define UVGH_EXPORT_FLAG_RESET 1u
#define UVGH_EXPORT_FLAG_LOST  ((uint64_t)UVG_EXPORT_LOST)   /* the exporter lost the Session state (uvg-core.h) */

#ifndef UVG_CORE_BUILD
#define UVG_CORE_BUILD "dev"
#endif
#ifdef UVG_CORE_TEST_EXTRA_TAG
#define PVG_CORE_BUILD_ID "uniq-vgpu-core 0.4 " UVG_CORE_BUILD " test-extra-tag"
#else
#define PVG_CORE_BUILD_ID "uniq-vgpu-core 0.4 " UVG_CORE_BUILD
#endif

static const uint32_t pvg_core_tags[] = {
    UVGT_IDENT | UVG_MU, UVGT_CONFIG | UVG_MU, UVGT_QMU_STATE | UVG_MU, UVGT_QMU_INSTANCE | UVG_MU,
    UVGT_SCANOUT | UVG_MU, UVGT_IRQ | UVG_MU, UVGT_PCI_ID | UVG_MU, UVGT_CURSOR | UVG_MU, UVGT_DISPLAY | UVG_MU,
    UVGT_COUNTERS, UVGT_STRINGS, UVGT_VRAM | UVG_MU,
#ifdef UVG_CORE_TEST_EXTRA_TAG
    UVGT_TEST_EXTRA,
#endif
};

static bool pvg_core_knows(uint32_t tag)
{
    uint32_t id = UVG_TAG_ID(tag);

#ifdef UVG_CORE_TEST_EXTRA_TAG
    if (id == UVGT_TEST_EXTRA) {
        return true;
    }
#endif
    return id >= UVGT_IDENT && id <= UVGT_VRAM;
}


/* the cookie that marks a record this core copy allocated (free_record) */
static int pvg_record_cookie;

/* The successor's libmlapi, loaded by probe() before anything of the running core changes (D-QDEV-RELOAD-DLOPEN-
 * NO-ROLLBACK one level up), adopted by create(). */
static struct {
    bool ready;
    void *ns;
    struct pvg_qmu_vt vt;
    long lmid;
    int img_fd;                       /* the probed copy's image identity */
    char path[PATH_MAX];
} pvg_probed = { .img_fd = -1 };

/* a core copy that leaked something its unload would break (pvg_core_retire) */
static bool pvg_module_residue;

/* "key=VALUE" in a ' '/','-separated line */
static bool pvg_kv(const char *line, const char *key, char *out, size_t outsz)
{
    size_t kl = strlen(key);

    for (const char *p = line; p && *p;) {
        size_t n = strcspn(p, " ,");

        if (n > kl && !strncmp(p, key, kl) && p[kl] == '=') {
            g_snprintf(out, outsz, "%.*s", (int)(n - kl - 1), p + kl + 1);
            return out[0] != '\0';
        }
        p += n;
        p += strspn(p, " ,");
    }
    return false;
}

/* The device loop is a process-lifetime thread of a boot-only device; a core that hands its device over joins it. */
static void pvg_loop_stop(PvgState *s)
{
    if (!s->loop_started) {
        return;
    }
    pthread_mutex_lock(&s->loop_lock);
    s->loop_stop = true;
    pthread_cond_broadcast(&s->loop_cond);
    pthread_mutex_unlock(&s->loop_lock);
    pthread_join(s->loop_thread, NULL);    /* runs the queued jobs first */
    s->loop_started = false;
}

static void pvg_probed_release(void)
{
    int rr;

    if (!pvg_probed.ready) {
        return;
    }
    pvg_probed.ready = false;
    if (pvg_probed.img_fd >= 0) {
        close(pvg_probed.img_fd);
        pvg_probed.img_fd = -1;
    }
    rr = pvg_probed.vt.library_retire ? (int)pvg_probed.vt.library_retire() : -1;
    if (rr != 0 || dlclose(pvg_probed.ns) != 0) {
        fprintf(stderr, "[uniq-vgpu-ml][core] the probed libmlapi copy of %s stays mapped (retire %d)\n",
                pvg_probed.path, rr);
    }
}

/* ------------------------------------------------------------------------------------------------ describe / probe */
static size_t pvg_core_describe(void *priv, uint32_t *tags, size_t max, char *hint, size_t hintlen)
{
    PvgState *s = priv;
    size_t n = G_N_ELEMENTS(pvg_core_tags);

    for (size_t i = 0; i < n && i < max; i++) {
        tags[i] = pvg_core_tags[i];
    }
    g_snprintf(hint, hintlen, "qmu=%s", s && s->qmu_path ? s->qmu_path : "");
    return n;
}

static int pvg_core_probe(const uvg_shim_services *svc, const char *opts, const char *hint, const uint32_t *tags,
                          size_t ntags, char *why, size_t whylen)
{
    char lib[PATH_MAX] = "";
    bool handover = false;
    PvgState *t;
    int r;

    if (!svc || svc->size < UVG_SHIM_SERVICES_V1_SIZE || svc->abi_major != UVG_SHIM_ABI_MAJOR) {
        g_snprintf(why, whylen, "shim services ABI not supported");
        return -EPROTO;
    }
    pvg_log_bind(svc);

    for (size_t i = 0; i < ntags; i++) {
        if ((tags[i] & UVG_TAG_MUST_UNDERSTAND) && !pvg_core_knows(tags[i])) {
            g_snprintf(why, whylen, "must-understand record tag 0x%x is not adoptable by %s", tags[i],
                       PVG_CORE_BUILD_ID);
            return -EPROTO;
        }
        handover |= UVG_TAG_ID(tags[i]) == UVGT_QMU_STATE;
    }
    if (!pvg_kv(opts, "qmu", lib, sizeof(lib)) && !pvg_kv(hint, "qmu", lib, sizeof(lib))) {
        g_snprintf(why, whylen, "no libmlapi to load (core:PATH,qmu=LIB, or the running core's qmu= hint)");
        return -EINVAL;
    }
    pvg_probed_release();
    t = pvg_state_new(svc, "probe_state_alloc", why, whylen);
    if (!t) {
        return -EINVAL;
    }
    pvg_atomic_set(&t->host_open, 1);      /* its log lines go to the host log */
    r = pvg_reload_preload(t, lib, -1, &pvg_probed.ns, &pvg_probed.vt, &pvg_probed.lmid, &pvg_probed.img_fd,
                           pvg_probed.path, sizeof(pvg_probed.path));
    if (r) {
        g_snprintf(why, whylen, "%s", t->last_reload_error);
    } else {
        pvg_probed.ready = true;
        if (handover && !(pvg_vt_can_suspend(&pvg_probed.vt) && pvg_vt_can_resume(&pvg_probed.vt))) {
            g_snprintf(why, whylen, "%s has no suspend/resume API: it cannot adopt the running Session's state", lib);
            pvg_probed_release();
            r = -ENOSYS;
        }
    }
    g_free(t->spirv_cache_dir);
    g_free(t);
    return r;
}

/* The UVGH v1 record of this device (the v1 schema pvg_record_schema[] qualifies on the reading side).  blob: the
 * Session's suspend state, or NULL (reset / lost).  test_fail: the -extra test build's writer fault.  0 and the
 * container in *bytes, or -errno (nothing allocated). */
static int pvg_core_write_record(PvgState *s, uint64_t export_flags, const void *blob, size_t blob_len, int gate,
                                 bool pending, const PvgIrqLine *irq_line, uint64_t qmu_image_index, bool test_fail,
                                 uint8_t **bytes, size_t *len)
{
    uvg_wbuf wb, *w = &wb;
    PvgIrqLine line = *irq_line;
    int r;

    uvg_w_init(w);
    uvg_w_begin(w, UVGT_IDENT | UVG_MU);
    uvg_p_str(w, PVG_CORE_BUILD_ID);
    uvg_p_str(w, PVG_ENVELOPE_VERSION);
    uvg_p_u64(w, export_flags);
    uvg_w_end(w);
    uvg_w_begin(w, UVGT_CONFIG | UVG_MU);
    uvg_p_u64(w, s->vram_size_mb);
    uvg_p_u64(w, s->display_width);
    uvg_p_u64(w, s->display_height);
    uvg_p_u64(w, s->pci_vendor_id);
    uvg_p_u64(w, s->pci_device_id);
    uvg_p_u64(w, s->fw_vendor_id);
    uvg_p_u64(w, s->fw_device_id);
    uvg_p_u64(w, s->fw_identity);
    uvg_p_u64(w, s->guest_page_shift);
    uvg_p_u64(w, (uint64_t)s->irq_mode);
    if (!PVG_TEST_FAULT("short_config")) {
        uvg_p_u64(w, s->display_ppi);
    }
    uvg_w_end(w);
    if (blob) {
        if (blob_len > UINT32_MAX - 8) {
            uvg_w_free(w);
            return -EOVERFLOW;                       /* never a narrowed tag length */
        }
        uvg_w_tag(w, UVGT_QMU_STATE | UVG_MU, blob, (uint32_t)blob_len);
    }
    uvg_w_begin(w, UVGT_QMU_INSTANCE | UVG_MU);
    uvg_p_str(w, PVG_TEST_FAULT("rel_lib") ? "libmlapi.so" : s->qmu_path);
    uvg_p_u64(w, qmu_image_index);                    /* fds[i]: the exact libmlapi image, UINT64_MAX: unknown */
    uvg_w_end(w);
    bool wide_stride = PVG_TEST_FAULT("wide_stride"), wide_offset = PVG_TEST_FAULT("wide_offset");

    if (wide_offset && ftruncate(s->scan.fd, (off_t)((uint64_t)s->scan.nslots << 31)) != 0) {
        wide_offset = false;
    }
    uvg_w_begin(w, UVGT_SCANOUT | UVG_MU);
    uvg_p_u64(w, 0);                                         /* fds[0]: the memfd */
    uvg_p_u64(w, s->scan.dmabuf_fd >= 0 ? 1 : UINT64_MAX);   /* fds[1]: the DISP-D1 udmabuf, if any */
    uvg_p_u64(w, wide_offset ? (1ull << 31) : s->scan.slot_size);
    uvg_p_u64(w, PVG_TEST_FAULT("single_scanout_slot") ? 1 :
                 PVG_TEST_FAULT("undersized_scanout_ring") ? PVG_SCANOUT_SLOTS - 1 : s->scan.nslots);
    uvg_p_u64(w, wide_stride ? 1024 : s->scan.width);
    uvg_p_u64(w, wide_stride ? 8 : s->scan.height);
    uvg_p_u64(w, wide_stride ? (1ull << 61) : s->scan.stride);
    uvg_p_u64(w, PVG_TEST_FAULT("bad_front") ? (uint64_t)s->scan.nslots : (uint64_t)(int64_t)s->scan.front);
    uvg_p_u64(w, PVG_TEST_FAULT("bad_held") ? (uint64_t)s->scan.nslots : (uint64_t)(int64_t)s->scan.held);
    uvg_w_end(w);
    uvg_w_begin(w, UVGT_IRQ | UVG_MU);
    uvg_p_u64(w, (uint64_t)gate);
    uvg_p_u64(w, PVG_TEST_FAULT("bad_bool") ? 2 : pending);
    uvg_p_u64(w, PVG_TEST_FAULT("bad_irq_index") ? 99u : (uint64_t)(int64_t)line.index);
    uvg_p_u64(w, line.intx.masked);
    uvg_p_u64(w, line.intx.asserted);
    uvg_p_u64(w, line.intx.raise_seq);
    uvg_p_u64(w, line.intx.signalled_seq);
    uvg_p_u64(w, line.intx.ack_seq[PVG_INTX_ACK_GPU]);
    uvg_p_u64(w, line.intx.ack_seq[PVG_INTX_ACK_MAPPER]);
    uvg_p_u64(w, line.intx.acked[PVG_INTX_ACK_GPU]);
    uvg_p_u64(w, line.intx.acked[PVG_INTX_ACK_MAPPER]);
    uvg_w_end(w);
    uvg_w_begin(w, UVGT_PCI_ID | UVG_MU);
    uvg_p_u64(w, s->fw_identity_armed);
    uvg_w_end(w);
    pthread_mutex_lock(&s->cursor.lock);
    uvg_w_begin(w, UVGT_CURSOR | UVG_MU);
    uvg_p_u64(w, s->cursor.defined);
    uvg_p_u64(w, s->cursor.visible);
    uvg_p_u64(w, PVG_TEST_FAULT("wide_cursor") ? (1ull << 40) : (uint64_t)(int64_t)s->cursor.x);
    uvg_p_u64(w, (uint64_t)(int64_t)s->cursor.y);
    uvg_p_u64(w, s->cursor.hot_x);
    uvg_p_u64(w, s->cursor.hot_y);
    {
        static const uint8_t px2x2[16] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16 };
        bool with_cursor = PVG_TEST_FAULT("with_cursor");

        uvg_p_u64(w, with_cursor ? 2 : s->cursor.width);
        uvg_p_u64(w, with_cursor ? 2 : s->cursor.height);
        if (with_cursor) {
            uvg_p_bytes(w, px2x2, sizeof(px2x2));
        } else {
            uvg_p_bytes(w, s->cursor.data, s->cursor.data ? s->cursor.width * s->cursor.height * 4u : 0);
        }
    }
    uvg_p_u64(w, s->cursor_display_id);
    uvg_p_u64(w, (uint64_t)pvg_atomic_read(&s->cursor_show));
    uvg_w_end(w);
    if (PVG_TEST_FAULT("dup_tag")) {
        uvg_w_begin(w, UVGT_CURSOR | UVG_MU);
        uvg_p_u64(w, 0);
        uvg_w_end(w);
    }
    pthread_mutex_unlock(&s->cursor.lock);
    uvg_w_begin(w, UVGT_DISPLAY | UVG_MU);
    uvg_p_u64(w, s->fb_width);
    uvg_p_u64(w, s->fb_height);
    uvg_p_u64(w, PVG_TEST_FAULT("wide_fb") ? (1ull << 32) + 7680 : s->fb_stride);
    uvg_p_u64(w, s->rendering_frame_width);
    uvg_p_u64(w, s->rendering_frame_height);
    uvg_p_u64(w, s->fb_iosurface_pixel_format);
    uvg_p_u64(w, s->fb_protection_requirements);
    bool bad_ui = PVG_TEST_FAULT("bad_ui"), wide_ui = PVG_TEST_FAULT("wide_ui");

    uvg_p_u64(w, bad_ui || wide_ui ? 1 : s->ui_info_accepted);
    uvg_p_u64(w, bad_ui ? 0 : wide_ui ? (1ull << 32) + 1280 : s->ui_info_last.width);
    uvg_p_u64(w, wide_ui ? 800 : s->ui_info_last.height);
    uvg_p_u64(w, wide_ui ? 300 : s->ui_info_last.width_mm);
    uvg_p_u64(w, wide_ui ? 190 : s->ui_info_last.height_mm);
    uvg_p_u64(w, wide_ui ? 60000 : s->ui_info_last.refresh_mhz);
    uvg_p_u64(w, wide_ui ? 0 : s->ui_info_last.flags);
    uvg_w_end(w);
    bool no_counters = PVG_TEST_FAULT("no_counters");

    if (!no_counters) {
    uvg_w_begin(w, UVGT_COUNTERS);
    uvg_p_u64(w, s->reload_count);
    uvg_p_u64(w, s->handshake_generation);
    uvg_p_u64(w, s->qmu_error_count);
    uvg_p_u64(w, s->qmu_gpu_restart_count);
    uvg_p_u64(w, s->frame_count);
    uvg_p_u64(w, s->present_count);
    uvg_p_u64(w, s->irq_count);
    uvg_p_u64(w, s->irq_dropped);
    uvg_p_u64(w, s->scan.seq);
    uvg_p_u64(w, s->cursor.serial);
    uvg_p_u64(w, s->fw_identity_switches);
    uvg_p_u64(w, line.intx.asserts);
    uvg_p_u64(w, line.intx.reasserts);
    uvg_p_u64(w, line.intx.suppressed);
    uvg_p_u64(w, line.intx.held);
    uvg_p_u64(w, s->core_generation);
    uvg_w_end(w);
    }
    uvg_w_begin(w, UVGT_STRINGS);
    uvg_p_str(w, s->backend_banner);
    uvg_p_str(w, s->backing_tag);
    uvg_p_str(w, s->backend_version);
    uvg_p_str(w, s->last_reload_error);
    uvg_w_end(w);
    uvg_w_begin(w, UVGT_VRAM | UVG_MU);
    uvg_p_u64(w, 0);                 /* maps[0] */
    uvg_p_u64(w, s->vram_size);
    uvg_w_end(w);
#ifdef UVG_CORE_TEST_EXTRA_TAG
    uvg_w_tag(w, UVGT_TEST_EXTRA, "test-extra", 10);
#endif
    r = uvg_w_finish(w, bytes, len);
    if (!r && *len >= UVGH_FOOTER_LEN + 8 && PVG_TEST_FAULT("footer_flags")) {
        (*bytes)[*len - UVGH_FOOTER_LEN + 6] = 1;                     /* footer flags: not covered by the CRC */
    }
    if (!r && *len >= UVGH_FOOTER_LEN + 8 && PVG_TEST_FAULT("entry_pad")) {
        size_t body = *len - UVGH_FOOTER_LEN;
        uint32_t crc;

        (*bytes)[body - 1] = 0x5a;                                     /* the last entry's padding (test-extra: 6) */
        crc = uvg_crc32(*bytes, body);
        for (int i = 0; i < 4; i++) {
            (*bytes)[*len - 4 + i] = (uint8_t)(crc >> (8 * i));
        }
    }
    if (!r && test_fail) {
        free(*bytes);
        *bytes = NULL;
        *len = 0;
        r = -ENOMEM;
    }
    if (r) {
        uvg_w_free(w);
    }
    return r;
}

/* ------------------------------------------------------------------------------------------------ export
 * uvg-core.h export_state: REFUSED (< 0, nothing changed) only before willSuspend accepted; past it the outcome is
 * EXPORTED (0) or LOST (UVG_EXPORT_LOST): the record then carries no Session state and the LOST flag, so the successor
 * starts the guest protocol fresh, and the shim reports the loss.  The core's own workers are joined on every path past
 * the point of no return; a core whose Session callback producers did not quiesce is never unloaded (residue) and its
 * state is never freed (pvg_core_retire). */
static int pvg_core_export(void *priv, uint32_t flags, uvg_record *out, char *why, size_t whylen)
{
    PvgState *s = priv;
    const bool reset = flags & UVG_EXPORT_RESET;
    const bool fail_all = PVG_TEST_FAULT("record_write_all");
    bool was_quiesced = s->mem.quiesced;
    void *blob = NULL;
    size_t blob_len = 0;
    PvgIrqLine line;
    char lost[256] = "";
    uint64_t export_flags = reset ? UVGH_EXPORT_FLAG_RESET : 0, qidx = UINT64_MAX;
    int out_img = -1;
    int gate, r;
    bool pending;

    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    if (s->exported || !s->realized) {
        g_snprintf(why, whylen, "the device was not created or is already exported");
        return -EINVAL;
    }
    if (s->qmu_dev && !reset && !pvg_vt_can_suspend(pvg_qvt)) {
        /* nothing to hand over: only an explicit --reset (the operator's consent to the loss) may proceed */
        g_snprintf(why, whylen, "%s has no suspend API: the Session state cannot be handed over (reload with --reset)",
                   s->qmu_path ? s->qmu_path : "the running libmlapi");
        return -ENOSYS;
    }
    /* item 4: the rollback image (the exact bytes this device's libmlapi was mapped from, pvg_open_mapped_image /
     * pvg_reload_preload) is reserved before the point of no return: a predecessor's creator needs it to roll back
     * onto this record, so an export that could not carry it is refused while nothing has changed */
    if (s->qmu_image_fd < 0) {
        g_snprintf(why, whylen, "no rollback image of the running libmlapi %s is pinned (its mapped file could not be "
                   "identified at load): the export is refused before willSuspend", s->qmu_path ? s->qmu_path : "?");
        return -ENOENT;
    }
    errno = 0;
    out_img = PVG_TEST_FAULT("image_dup") ? -1 : fcntl(s->qmu_image_fd, F_DUPFD_CLOEXEC, 0);
    if (out_img < 0) {
        int e = errno ? errno : EMFILE;   /* the test build's fault: as a full descriptor table */

        g_snprintf(why, whylen, "the rollback image descriptor of %s cannot be reserved (%s): the export is refused "
                   "before willSuspend", s->qmu_path ? s->qmu_path : "?", strerror(e));
        return -e;
    }
    /* the drain below waits for accepted work that reads guest memory: lift the host's write side for it, as the
     * libmlapi reload does (pvg_backend_reload) */
    if (was_quiesced) {
        pvg_memory_resume(s);
    }
    pthread_mutex_lock(&s->backing_lock);
    if (s->qmu_dev && !reset) {
        void *owned = NULL;
        int q = pvg_qvt->session_will_suspend(s->qmu_dev);

        if (q != 0) {
            /* D-MAPPER-RELOAD: willSuspend refuses before it changes anything: the Session keeps serving */
            pthread_mutex_unlock(&s->backing_lock);
            if (was_quiesced) {
                pvg_memory_quiesce(s);
            }
            close(out_img);
            g_snprintf(why, whylen, "willSuspend refused (%d) by %s: the current Session continues unchanged", q,
                       s->qmu_path ? s->qmu_path : "?");
            pvg_log(s, "[uniq-vgpu-ml][core] core reload refused: %s\n", why);
            return -EBUSY;
        }
        /* the point of no return */
        q = pvg_qvt->session_finish_suspend(s->qmu_dev, &owned, &blob_len);
        if (q == 0 && owned) {
            /* this core's copy, with a qualified allocation (past the point of no return a failure is LOST, never a
             * fatal allocator); the record's tag length is 32 bits */
            if (blob_len <= UINT32_MAX - 8 && !PVG_TEST_FAULT("blob_alloc")) {
                blob = malloc(blob_len ? blob_len : 1);
                if (blob) {
                    memcpy(blob, owned, blob_len);
                }
            }
            pvg_qvt->suspend_state_free(owned);       /* released by the instance that made it */
            if (!blob) {
                g_snprintf(lost, sizeof(lost), "the %zu-byte Session state could not be copied into the record",
                           blob_len);
            }
        }
        if (!lost[0] && (q != 0 || !blob)) {
            g_snprintf(lost, sizeof(lost), "finishSuspend failed (%d) after willSuspend", q);
            free(blob);
            blob = NULL;
            blob_len = 0;
        } else {
            pvg_log(s, "[uniq-vgpu-ml][core] suspend state captured: %zu bytes\n", blob_len);
        }
    }
    if (!s->qmu_dev && !reset) {
        g_snprintf(lost, sizeof(lost), "the device had no Session to suspend");
    }
    /* stop the Session's callback producers, join every thread of this core (always, whatever the producers did),
     * then the Session goes (its libmlapi copy retires) */
    if (s->qmu_dev) {
        /* QMetal ec9e59932 (qmetal_unified.h): only an OK barrier authorizes qmu_destroy; a stored callback exception
         * is rethrown unchanged by pvg_quiesce_producers (it never returns then) */
        r = pvg_quiesce_producers_ex(s, false);
        if (r) {
            /* the producers still own what they may reach: the Session is not destroyed and no backing (scanout memfd,
             * DISP-D1 udmabuf, VRAM) is transferred; this core keeps them, stays mapped, and the device goes down.
             * Ruling 20261203T131554Z item 1: the retained Session's callbacks keep everything they can reach until
             * its owners reach a terminal: its VRAM view (read_vram), the device loop that runs the jobs they submit
             * and the render and present workers those jobs feed are neither stopped nor joined (process exit ends
             * them, after teardown(NULL) delivered a stored exception). */
            pthread_mutex_lock(&s->irq_lock);
            s->irq_gate = PVG_IRQ_DROP;
            s->irq_pending = false;
            pthread_mutex_unlock(&s->irq_lock);
            free(blob);
            close(out_img);
            pvg_mark_stuck(s);
            s->exported = true;
            s->realized = false;
            out->owner = &pvg_record_cookie;  /* an empty record: nothing to adopt, nothing to free */
            pthread_mutex_unlock(&s->backing_lock);
            g_snprintf(why, whylen, "guest GPU state lost at export: the Session's callback producers did not reach "
                       "their terminal barrier (%d); the Session and its backing stay with this core, no record", r);
            pvg_log(s, "[uniq-vgpu-ml][core][ERROR] export: %s\n", why);
            if (g == s) {
                g = NULL;
            }
            return UVG_EXPORT_LOST;
        }
        pvg_join_own_workers(s);             /* an OK barrier: this core's own threads go before the Session */
        pvg_reload_teardown(s);
    } else {
        pvg_join_own_workers(s);
    }
    pvg_loop_stop(s);
    if (pvg_qvt) {
        qmu_log_set_callback(NULL, NULL);   /* the instance names no function of this core any more */
    }
    pthread_mutex_lock(&s->irq_lock);
    gate = s->irq_gate;
    pending = s->irq_pending;
    line = s->irq_line;
    s->irq_gate = PVG_IRQ_DROP;
    s->irq_pending = false;
    pthread_mutex_unlock(&s->irq_lock);

    if (lost[0]) {
        free(blob);
        blob = NULL;
        blob_len = 0;
    }
    qidx = s->scan.dmabuf_fd >= 0 ? 2u : 1u;          /* the reserved image: the record's last fd */
    r = pvg_core_write_record(s, export_flags | (lost[0] ? UVGH_EXPORT_FLAG_LOST : 0), blob, blob_len, gate, pending,
                              &line, qidx, fail_all || PVG_TEST_FAULT("record_write"), &out->bytes, &out->len);
    if (r) {
        /* past finishSuspend the state cannot be given back: a minimal record without it, the LOST flag set */
        if (!lost[0]) {
            g_snprintf(lost, sizeof(lost), "the hand-over record could not be written (%s)", strerror(-r));
        }
        r = pvg_core_write_record(s, export_flags | UVGH_EXPORT_FLAG_LOST, NULL, 0, gate, pending, &line, qidx,
                                  fail_all, &out->bytes, &out->len);
        if (r) {
            out->bytes = NULL;
            out->len = 0;
        }
    }
    free(blob);
    /* the scanout memfd, its dmabuf and the VRAM mapping move to the record (freed by free_record unless adopted) */
    out->owner = &pvg_record_cookie;
    out->fds[out->nfds++] = s->scan.fd;
    if (s->scan.dmabuf_fd >= 0) {
        out->fds[out->nfds++] = s->scan.dmabuf_fd;
    }
    if (out_img >= 0) {
        out->fds[out->nfds++] = out_img;
    }
    out->maps[out->nmaps].addr = s->vram;
    out->maps[out->nmaps++].len = PVG_TEST_FAULT("bad_map_len") ? s->vram_size / 2 : s->vram_size;
    s->scan.fd = -1;
    s->scan.dmabuf_fd = -1;
    s->vram = NULL;
    s->exported = true;
    s->realized = false;
    pthread_mutex_unlock(&s->backing_lock);
    if (lost[0]) {
        g_snprintf(why, whylen, "guest GPU state lost at export: %s%s", lost,
                   out->bytes ? "" : "; no record could be written");
        pvg_log(s, "[uniq-vgpu-ml][core][ERROR] device exported LOST: %s (%zu-byte record, %u fds, VRAM moved)\n", why,
                out->len, out->nfds);
    } else {
        pvg_log(s, "[uniq-vgpu-ml][core] device exported: %zu-byte record, Session %s, %u fds, VRAM moved\n", out->len,
                blob_len ? "suspended" : (reset ? "not suspended (--reset)" : "absent"), out->nfds);
    }
    pvg_log_stop(s);
    if (g == s) {
        g = NULL;
    }
    return lost[0] ? UVG_EXPORT_LOST : 0;
}

static void pvg_core_free_record(uvg_record *rec)
{
    if (!rec || rec->owner != &pvg_record_cookie) {
        fprintf(stderr, "[uniq-vgpu-ml][core][ERROR] free_record of a record another core copy allocated\n");
        return;
    }
    if (!rec->adopted) {
        for (uint32_t i = 0; i < rec->nfds; i++) {
            if (rec->fds[i] >= 0) {
                close(rec->fds[i]);
            }
        }
        for (uint32_t i = 0; i < rec->nmaps; i++) {
            if (rec->maps[i].addr) {
                munmap(rec->maps[i].addr, rec->maps[i].len);
            }
        }
    }
    free(rec->bytes);
    rec->bytes = NULL;
    rec->len = 0;
}

/* ------------------------------------------------------------------------------------------------ create from */
typedef struct PvgReplay {
    PvgState *s;
    unsigned  regions, failed;
    uint64_t  first_failed_iova;
} PvgReplay;

/* one region of the shim's registry: mapped exactly as the predecessor had it, or the creation is refused */
static void pvg_core_replay_region(void *opaque, const qdp_dma_region *region)
{
    PvgReplay *rp = opaque;
    int r = PVG_TEST_FAULT("replay_region") ? -ENOMEM : pvg_memory_dma_register_checked(rp->s, region);

    rp->regions++;
    if (r && !rp->failed++) {
        rp->first_failed_iova = region->iova;
    }
}

/* What a failed creation took, given back; never the record's fds or maps.  Returns false when something stays that
 * this core's code may still be reached through (the module then reports residue at retire). */
static bool pvg_core_unwind(PvgState *s, bool *stuck)
{
    bool clean = true;

    *stuck = false;
    if (s->qmu_dev) {
        /* as the export: only an OK producer barrier authorizes the Session's destruction (a stored exception is
         * rethrown unchanged); otherwise the Session, this state and what it reached (the record's backing) stay */
        *stuck = pvg_quiesce_producers_ex(s, false) != 0;
        if (*stuck) {
            /* item 1: the retained Session keeps the record's backing in view (VRAM, scanout), its device loop and the
             * workers its jobs feed; the shim pins the record (adopted) and never rolls back onto it */
            pvg_mark_stuck(s);
            if (g == s) {
                g = NULL;
            }
            return false;
        }
        pvg_join_own_workers(s);      /* an OK barrier: no worker of a refused creation outlives it */
        pvg_reload_teardown(s);
    } else {
        pvg_join_own_workers(s);
    }
    pvg_loop_stop(s);
    /* the producers ceased (OK barrier) and the loop ran its last job: nothing reaches the record's backing through
     * this state any more; it was never this creation's (the record keeps it) */
    s->scan.fd = -1;
    s->scan.dmabuf_fd = -1;
    s->vram = NULL;
    if (pvg_qvt == &s->qvt_storage) {
        qmu_log_set_callback(NULL, NULL);
        if (s->qmu_retired_ns) {
            clean = clean && dlclose(s->qmu_retired_ns) == 0;
        } else if (s->qmu_ns) {
            int rr = pvg_qvt->library_retire ? (int)pvg_qvt->library_retire() : -1;

            clean = clean && rr == 0 && dlclose(s->qmu_ns) == 0;
        }
        pvg_qvt = NULL;
    }
    (void)pvg_memory_release_all(s);
    if (s->scan.map) {
        munmap(s->scan.map, s->scan.slot_size * s->scan.nslots);
    }
    g_free(s->cursor.data);
    g_free(s->cursor.host_copy);
    pvg_log_stop(s);
    if (g == s) {
        g = NULL;
    }
    if (clean) {
        pvg_memory_free_live(s);
        if (s->qmu_image_fd >= 0) close(s->qmu_image_fd);
        if (s->qmu_prev_image_fd >= 0) close(s->qmu_prev_image_fd);
        g_free(s->qmu_path);
        g_free(s->spirv_cache_dir);
        g_free(s);
    } else {
        pvg_module_residue = true;    /* its libmlapi instance stays: keep what its owners may still name */
    }
    return clean;
}

/* The v1 record schema (frozen with the LRP core's outgoing half): every tag, whether a v1 record must carry it, and
 * its v1 fields in order (u = u64, s = string, b = byte string).  A required tag must be present and carry every v1
 * field, well framed; QMU_STATE is opaque (the Session's suspend state) and absent exactly when IDENT's flags say reset
 * or lost; STRINGS is optional per-instance identity whose fields default to "".  A later writer may append fields;
 * a later tag needs the must-understand bit to be required. */
static const struct {
    uint32_t    id;
    bool        required;
    const char *v1;
    const char *name;
} pvg_record_schema[] = {
    { UVGT_IDENT, true, "ssu", "IDENT" },          { UVGT_CONFIG, true, "uuuuuuuuuuu", "CONFIG" },
    { UVGT_QMU_STATE, false, NULL, "QMU_STATE" },  { UVGT_QMU_INSTANCE, true, "su", "QMU_INSTANCE" },
    { UVGT_SCANOUT, true, "uuuuuuuuu", "SCANOUT" }, { UVGT_IRQ, true, "uuuuuuuuuuu", "IRQ" },
    { UVGT_PCI_ID, true, "u", "PCI_ID" },          { UVGT_CURSOR, true, "uuuuuuuubuu", "CURSOR" },
    { UVGT_DISPLAY, true, "uuuuuuuuuuuuuu", "DISPLAY" },
    { UVGT_COUNTERS, true, "uuuuuuuuuuuuuuuu", "COUNTERS" },
    { UVGT_STRINGS, false, "ssss", "STRINGS" },    { UVGT_VRAM, true, "uu", "VRAM" },
};

/* A string field that fits the reader's buffer exactly as written (no silent truncation) and carries no NUL inside:
 * the name a creator uses is the name the writer recorded.  Absent: !required (an optional field defaults to ""). */
static bool pvg_f_str_fits(uvg_fields *f, size_t bufsz, bool required)
{
    uint32_t n;
    const uint8_t *p = required ? uvg_f_req_bytes(f, &n) : uvg_f_bytes(f, &n);

    if (!p) {
        return !required;
    }
    return n < bufsz && !memchr(p, '\0', n);
}

#define PVG_BOOL_DOMAIN(v) ((v) <= 1u)
#define PVG_REC_BUILD_MAX 160      /* IDENT build id buffer of a creator */
#define PVG_REC_ENV_MAX   64       /* IDENT envelope buffer of a creator */
#define PVG_FIELD_SIZE(m) sizeof(((PvgState *)0)->m)

/* The identities a record names and the v1 domain of every field the creator narrows, checked in the wire domain (u64)
 * before any of the record is used (ruling 20261203T131554Z item 5): the record struct, its fd and map tables, the
 * scanout slots against the record-owned memfd (every slot offset inside qdp_scanout's u32 offset), the frame inside a
 * slot (stride bounded before it multiplies), the IRQ gate, flags and trigger index, the cursor geometry and position,
 * the display client and the accepted ui_info (u32/u16 fields bounded before narrowing), the strings (exact fit), the
 * libmlapi path a rollback would load. */
static int pvg_record_identities(const uvg_record *rec, const uvg_tag_view *tv, char *why, size_t whylen)
{
    uvg_fields f;
    uint64_t fdi, dmi, slot, nslots, w, h, stride, front, held, mapi;
    struct stat st;

    if (rec->size < sizeof(uvg_record) || rec->nfds > UVG_RECORD_MAX_FDS || rec->nmaps > UVG_RECORD_MAX_MAPS) {
        g_snprintf(why, whylen, "the record struct (size %u, %u fds, %u maps) is not a v1 record", rec->size, rec->nfds,
                   rec->nmaps);
        return -EPROTO;
    }
    /* IDENT: the build id and envelope fit their buffers */
    uvg_f_init(&f, &tv[UVGT_IDENT]);
    if (!pvg_f_str_fits(&f, PVG_REC_BUILD_MAX, true) || !pvg_f_str_fits(&f, PVG_REC_ENV_MAX, true)) {
        g_snprintf(why, whylen, "the record's IDENT build id or envelope is not a v1 string");
        return -EPROTO;
    }
    /* SCANOUT: fd index, optional udmabuf index (distinct), slots inside the memfd, a frame inside a slot */
    uvg_f_init(&f, &tv[UVGT_SCANOUT]);
    fdi = uvg_f_req_u64(&f);
    dmi = uvg_f_req_u64(&f);
    slot = uvg_f_req_u64(&f);
    nslots = uvg_f_req_u64(&f);
    w = uvg_f_req_u64(&f);
    h = uvg_f_req_u64(&f);
    stride = uvg_f_req_u64(&f);
    front = uvg_f_req_u64(&f);
    held = uvg_f_req_u64(&f);
    if (fdi >= rec->nfds || rec->fds[fdi] < 0 || (dmi != UINT64_MAX && (dmi >= rec->nfds || dmi == fdi ||
        rec->fds[dmi] < 0))) {
        g_snprintf(why, whylen, "the record's scanout fds (%" PRIu64 ", %" PRIu64 ") are not record fds", fdi, dmi);
        return -EPROTO;
    }
    if (nslots < PVG_SCANOUT_MIN_SLOTS) {
        g_snprintf(why, whylen, "the record's scanout ring has %" PRIu64 " slots; at least %u are required",
                   nslots, PVG_SCANOUT_MIN_SLOTS);
        return -EPROTO;
    }
    if (!slot || slot % pvg_page_size() || nslots > 32 || slot > SIZE_MAX / nslots ||
        fstat(rec->fds[fdi], &st) != 0 || !S_ISREG(st.st_mode) || (uint64_t)st.st_size < slot * nslots) {
        g_snprintf(why, whylen, "the record's scanout backing (%" PRIu64 " x %" PRIu64 " bytes) is not inside its memfd",
                   nslots, slot);
        return -EPROTO;
    }
    if ((nslots - 1) > UINT32_MAX / slot) {
        /* qdp_scanout.offset is u32: every slot's offset must be one */
        g_snprintf(why, whylen, "the record's scanout slots (%" PRIu64 " x %" PRIu64 " bytes) put a slot offset past "
                   "the qdp scanout offset's 32 bits", nslots, slot);
        return -EPROTO;
    }
    {
        uvg_fields fq;
        uint64_t qi;

        uvg_f_init(&fq, &tv[UVGT_QMU_INSTANCE]);
        (void)uvg_f_req_bytes(&fq, (uint32_t[]){ 0 });
        qi = uvg_f_req_u64(&fq);
        if (rec->nfds != 1u + (dmi != UINT64_MAX) + (qi != UINT64_MAX) || rec->nmaps != 1 ||
            (qi != UINT64_MAX && (qi != rec->nfds - 1 || qi == fdi || qi == dmi || rec->fds[qi] < 0))) {
            g_snprintf(why, whylen, "the record carries %u fds and %u maps; its tags name scanout %" PRIu64 ", udmabuf "
                       "%" PRId64 ", libmlapi image %" PRId64 " and one map", rec->nfds, rec->nmaps, fdi, (int64_t)dmi,
                       (int64_t)qi);
            return -EPROTO;
        }
    }
    if (dmi != UINT64_MAX) {
        off_t end = lseek(rec->fds[dmi], 0, SEEK_END);    /* a dma-buf reports its size at SEEK_END */

        (void)lseek(rec->fds[dmi], 0, SEEK_SET);
        if (end < 0 || (uint64_t)end < slot * nslots) {
            g_snprintf(why, whylen, "the record's DISP-D1 udmabuf (%lld bytes) does not cover the %" PRIu64 " scanout "
                       "bytes", (long long)end, slot * nslots);
            return -EPROTO;
        }
    }
    if ((front != UINT64_MAX && front >= nslots) || (held != UINT64_MAX && held >= nslots)) {
        g_snprintf(why, whylen, "the record's scanout front %" PRId64 " / held %" PRId64 " names no slot of %" PRIu64,
                   (int64_t)front, (int64_t)held, nslots);
        return -EPROTO;
    }
    /* the stride is bounded to its u32 field and to the slot before it multiplies the height */
    if (w > 16384 || h > 16384 || stride > UINT32_MAX ||
        (w && (stride < w * 4 || (h && stride > slot / h)))) {
        g_snprintf(why, whylen, "the record's scanout frame %" PRIu64 "x%" PRIu64 " stride %" PRIu64 " is not inside a "
                   "%" PRIu64 "-byte slot", w, h, stride, slot);
        return -EPROTO;
    }
    /* VRAM: a record map */
    uvg_f_init(&f, &tv[UVGT_VRAM]);
    mapi = uvg_f_req_u64(&f);
    {
        uvg_fields fc;
        uint64_t vram_mb;

        uvg_f_init(&fc, &tv[UVGT_CONFIG]);
        vram_mb = uvg_f_req_u64(&fc);
        if (mapi < rec->nmaps && (vram_mb > (SIZE_MAX >> 20) || rec->maps[mapi].len != (size_t)(vram_mb << 20))) {
            g_snprintf(why, whylen, "the record's VRAM map holds %zu bytes, its CONFIG names %" PRIu64 " MiB",
                       rec->maps[mapi].len, vram_mb);
            return -EPROTO;
        }
    }
    if (mapi >= rec->nmaps || !rec->maps[mapi].addr || !rec->maps[mapi].len) {
        g_snprintf(why, whylen, "the record's VRAM map %" PRIu64 " is not a record map", mapi);
        return -EPROTO;
    }
    /* IRQ: the gate, the boolean flags, -1 (none seen) or one of the device's IRQ indexes */
    uvg_f_init(&f, &tv[UVGT_IRQ]);
    {
        uint64_t gate = uvg_f_req_u64(&f), pending = uvg_f_req_u64(&f);
        int64_t idx = (int64_t)uvg_f_req_u64(&f);
        uint64_t masked = uvg_f_req_u64(&f), asserted = uvg_f_req_u64(&f), b[2];

        for (int i = 0; i < 4; i++) {
            (void)uvg_f_req_u64(&f);          /* raise / signalled / ack sequences: u64 */
        }
        b[0] = uvg_f_req_u64(&f);
        b[1] = uvg_f_req_u64(&f);
        if (idx < -1 || idx >= VFU_DEV_NUM_IRQS) {
            g_snprintf(why, whylen, "the record's IRQ trigger index %" PRId64 " is not an IRQ index", idx);
            return -EPROTO;
        }
        if (gate > PVG_IRQ_DROP || !PVG_BOOL_DOMAIN(pending) || !PVG_BOOL_DOMAIN(masked) ||
            !PVG_BOOL_DOMAIN(asserted) || !PVG_BOOL_DOMAIN(b[0]) || !PVG_BOOL_DOMAIN(b[1])) {
            g_snprintf(why, whylen, "the record's IRQ gate %" PRIu64 " / flags (%" PRIu64 " %" PRIu64 " %" PRIu64 " %"
                       PRIu64 " %" PRIu64 ") are outside the v1 domain", gate, pending, masked, asserted, b[0], b[1]);
            return -EPROTO;
        }
    }
    /* PCI_ID: a flag */
    uvg_f_init(&f, &tv[UVGT_PCI_ID]);
    if (!PVG_BOOL_DOMAIN(uvg_f_req_u64(&f))) {
        g_snprintf(why, whylen, "the record's PCI_ID armed flag is not a v1 boolean");
        return -EPROTO;
    }
    /* CURSOR: flags, an int32 position, u32 hot spot, a glyph of at most 4096 x 4096, a u32 display, a show flag */
    uvg_f_init(&f, &tv[UVGT_CURSOR]);
    {
        uint64_t defined = uvg_f_req_u64(&f), visible = uvg_f_req_u64(&f);
        int64_t x = (int64_t)uvg_f_req_u64(&f), y = (int64_t)uvg_f_req_u64(&f);
        uint64_t hx = uvg_f_req_u64(&f), hy = uvg_f_req_u64(&f), cw = uvg_f_req_u64(&f), ch = uvg_f_req_u64(&f);
        uint32_t n;
        uint64_t did, show;

        (void)uvg_f_req_bytes(&f, &n);
        did = uvg_f_req_u64(&f);
        show = uvg_f_req_u64(&f);
        if (!PVG_BOOL_DOMAIN(defined) || !PVG_BOOL_DOMAIN(visible) || x < INT32_MIN || x > INT32_MAX ||
            y < INT32_MIN || y > INT32_MAX || hx > UINT32_MAX || hy > UINT32_MAX || cw > 4096 || ch > 4096 ||
            did > UINT32_MAX || !PVG_BOOL_DOMAIN(show)) {
            g_snprintf(why, whylen, "the record's cursor (position %" PRId64 ",%" PRId64 " hot %" PRIu64 ",%" PRIu64
                       " glyph %" PRIu64 "x%" PRIu64 " display %" PRIu64 ") is outside the v1 domain", x, y, hx, hy,
                       cw, ch, did);
            return -EPROTO;
        }
    }
    /* DISPLAY: the client's geometry and the accepted ui_info, as the creator would re-install them */
    uvg_f_init(&f, &tv[UVGT_DISPLAY]);
    {
        uint64_t fbw = uvg_f_req_u64(&f), fbh = uvg_f_req_u64(&f), fbs = uvg_f_req_u64(&f);
        uint64_t rw = uvg_f_req_u64(&f), rh = uvg_f_req_u64(&f), fmt = uvg_f_req_u64(&f);
        uint64_t acc, uw, uh, umw, umh, ur, ufl;
        qdp_ui_info ui = { .size = sizeof(ui) };
        const char *reason;

        (void)uvg_f_req_u64(&f);              /* protection requirements: u64 */
        acc = uvg_f_req_u64(&f);
        uw = uvg_f_req_u64(&f);
        uh = uvg_f_req_u64(&f);
        umw = uvg_f_req_u64(&f);
        umh = uvg_f_req_u64(&f);
        ur = uvg_f_req_u64(&f);
        ufl = uvg_f_req_u64(&f);
        if (fbw > 16384 || fbh > 16384 || rw > 16384 || rh > 16384 || fbs > UINT32_MAX || fmt > UINT32_MAX ||
            (fbw && fbs < fbw * 4)) {
            g_snprintf(why, whylen, "the record's display client %" PRIu64 "x%" PRIu64 " stride %" PRIu64 " format %"
                       PRIu64 " is not a display geometry", fbw, fbh, fbs, fmt);
            return -EPROTO;
        }
        if (!PVG_BOOL_DOMAIN(acc) || uw > UINT32_MAX || uh > UINT32_MAX || umw > UINT16_MAX || umh > UINT16_MAX ||
            ur > UINT32_MAX || ufl > UINT32_MAX) {
            g_snprintf(why, whylen, "the record's ui_info (accepted %" PRIu64 ", %" PRIu64 "x%" PRIu64 ", %" PRIu64 "x%"
                       PRIu64 " mm, %" PRIu64 " mHz, flags %" PRIu64 ") is outside its fields", acc, uw, uh, umw, umh,
                       ur, ufl);
            return -EPROTO;
        }
        ui.width = (uint32_t)uw;
        ui.height = (uint32_t)uh;
        ui.width_mm = (uint16_t)umw;
        ui.height_mm = (uint16_t)umh;
        ui.refresh_mhz = (uint32_t)ur;
        ui.flags = (uint32_t)ufl;
        if (acc && (reason = pvg_ui_info_refusal(&ui)) != NULL) {
            g_snprintf(why, whylen, "the record's accepted ui_info %ux%u is not acceptable: %s", ui.width, ui.height,
                       reason);
            return -EPROTO;
        }
    }
    /* STRINGS (optional): each fits the creator's buffer */
    if (tv[UVGT_STRINGS].payload) {
        uvg_f_init(&f, &tv[UVGT_STRINGS]);
        if (!pvg_f_str_fits(&f, PVG_FIELD_SIZE(backend_banner), false) ||
            !pvg_f_str_fits(&f, PVG_FIELD_SIZE(backing_tag), false) ||
            !pvg_f_str_fits(&f, PVG_FIELD_SIZE(backend_version), false) ||
            !pvg_f_str_fits(&f, PVG_FIELD_SIZE(last_reload_error), false)) {
            g_snprintf(why, whylen, "the record's STRINGS do not fit their v1 fields");
            return -EPROTO;
        }
    }
    /* QMU_INSTANCE: the absolute library a rollback (no probe) loads, exactly as recorded */
    {
        uvg_fields fq;
        char lib[PATH_MAX] = "";

        uvg_f_init(&f, &tv[UVGT_QMU_INSTANCE]);
        fq = f;
        if (!pvg_f_str_fits(&fq, sizeof(lib), true) || !uvg_f_req_str(&f, lib, sizeof(lib)) || lib[0] != '/') {
            g_snprintf(why, whylen, "the record's QMU_INSTANCE library '%.300s' is not an absolute path", lib);
            return -EPROTO;
        }
    }
    return 0;
}

/* Every required tag present with every v1 field; optional tags well framed; the cursor image exactly its size. */
static int pvg_record_qualify(const uvg_tag_view *tv, const bool *have, char *why, size_t whylen)
{
    for (size_t i = 0; i < G_N_ELEMENTS(pvg_record_schema); i++) {
        uint32_t id = pvg_record_schema[i].id;
        const char *k = pvg_record_schema[i].v1;
        uvg_fields f;
        int n = 0;

        if (!have[id]) {
            if (pvg_record_schema[i].required) {
                g_snprintf(why, whylen, "the record has no tag %s (%u)", pvg_record_schema[i].name, id);
                return -EPROTO;
            }
            continue;
        }
        if (!k) {
            continue;
        }
        uvg_f_init(&f, &tv[id]);
        for (; *k; k++, n++) {
            uint32_t bl;

            if (*k == 'u') {
                (void)(pvg_record_schema[i].required ? uvg_f_req_u64(&f) : uvg_f_u64(&f, 0));
            } else {
                (void)(pvg_record_schema[i].required ? uvg_f_req_bytes(&f, &bl) : uvg_f_bytes(&f, &bl));
            }
        }
        if (!uvg_f_ok(&f)) {
            g_snprintf(why, whylen, "the record's %s payload %s (%zu bytes; v1 has %d fields)", pvg_record_schema[i].name,
                       f.missing ? "lacks a v1 field" : "is malformed", (size_t)tv[id].len, n);
            return -EPROTO;
        }
    }
    {
        uvg_fields f;
        uint64_t w, h;
        uint32_t n;

        uvg_f_init(&f, &tv[UVGT_CURSOR]);
        for (int i = 0; i < 6; i++) {
            (void)uvg_f_req_u64(&f);
        }
        w = uvg_f_req_u64(&f);
        h = uvg_f_req_u64(&f);
        if (uvg_f_req_bytes(&f, &n) && n && (w > 4096 || h > 4096 || n != w * h * 4u)) {
            g_snprintf(why, whylen, "the record's cursor image holds %u bytes for %" PRIu64 "x%" PRIu64, n, w, h);
            return -EPROTO;
        }
    }
    return 0;
}

#define PVG_REFUSE(err, ...) do { g_snprintf(why, whylen, __VA_ARGS__); r = (err); goto fail; } while (0)

static int pvg_core_create_from(const uvg_shim_services *svc, const uvg_record *rec, void **priv, char *why,
                                size_t whylen)
{
    uvg_tag_view tv[UVGT_VRAM + 1] = { { 0 } }, qs = { 0 };
    bool have[UVGT_VRAM + 1] = { false };
    char skipped[256] = "", lib[PATH_MAX] = "", build[PVG_REC_BUILD_MAX] = "", envelope[PVG_REC_ENV_MAX] = "";
    uint64_t export_flags = 0, fdi, dmi, mapi, qfi = UINT64_MAX;
    size_t body, off = 0;
    uvg_tag_view t;
    uvg_fields f;
    PvgState *s = NULL;
    int r;

    r = uvg_r_check(rec->bytes, rec->len, &body, why, whylen);
    if (r) {
        return r;
    }
    r = uvg_r_unique(rec->bytes, body, why, whylen);    /* two entries of one tag: ambiguous, never adopted */
    if (r) {
        return r;
    }
    while (uvg_r_next(rec->bytes, body, &off, &t)) {
        uint32_t id = UVG_TAG_ID(t.tag);

        if (!pvg_core_knows(t.tag)) {
            size_t l = strlen(skipped);

            if (t.tag & UVG_TAG_MUST_UNDERSTAND) {
                g_snprintf(why, whylen, "the record carries must-understand tag 0x%x unknown to %s", t.tag,
                           PVG_CORE_BUILD_ID);
                return -EPROTO;
            }
            g_snprintf(skipped + l, sizeof(skipped) - l, "%s0x%x", l ? "," : "", t.tag);
            continue;
        }
        if (id <= UVGT_VRAM && !have[id]) {
            have[id] = true;
            tv[id] = t;
        }
    }
    r = pvg_record_qualify(tv, have, why, whylen);
    if (!r) {
        r = pvg_record_identities(rec, tv, why, whylen);
    }
    if (r) {
        return r;
    }
    if (have[UVGT_QMU_STATE]) {
        qs = tv[UVGT_QMU_STATE];
    }
    uvg_f_init(&f, &tv[UVGT_IDENT]);
    uvg_f_req_str(&f, build, sizeof(build));
    uvg_f_req_str(&f, envelope, sizeof(envelope));
    export_flags = uvg_f_req_u64(&f);
    if (strcmp(envelope, PVG_ENVELOPE_VERSION)) {
        g_snprintf(why, whylen, "the record's envelope %s is not %s", envelope, PVG_ENVELOPE_VERSION);
        return -EPROTO;
    }
    if (export_flags & ~(UVGH_EXPORT_FLAG_RESET | UVGH_EXPORT_FLAG_LOST)) {
        g_snprintf(why, whylen, "the record's export flags 0x%" PRIx64 " are unknown", export_flags);
        return -EPROTO;
    }
    if (!qs.payload == !(export_flags & (UVGH_EXPORT_FLAG_RESET | UVGH_EXPORT_FLAG_LOST))) {
        /* the Session state is there exactly when no reset or loss is declared: anything else is ambiguous */
        g_snprintf(why, whylen, "the record %s the Session state with export flags 0x%" PRIx64,
                   qs.payload ? "carries" : "lacks", export_flags);
        return -EPROTO;
    }

    s = pvg_state_new(svc, "state_alloc", why, whylen);
    if (!s) {
        return -EINVAL;
    }
    g = s;
    pvg_atomic_set(&s->host_open, 1);   /* the host serves: its services and log are open during the creation */
    pvg_state_init_locks(s);
    pthread_mutex_init(&s->scan.lock, NULL);
    s->scan.fd = -1;
    s->scan.dmabuf_fd = -1;
    /* the configuration fixed in the running device must be the one these args give */
    {
        uint64_t v[11];
        const char *name[11] = { "vram_size_mb", "xres", "yres", "vendor-id", "device-id", "fw-vendor-id",
                                 "fw-device-id", "fw identity", "guest-page-shift", "irq", "display-ppi" };
        uint64_t mine[11] = { s->vram_size_mb, s->display_width, s->display_height, s->pci_vendor_id,
                              s->pci_device_id, s->fw_vendor_id, s->fw_device_id, s->fw_identity,
                              s->guest_page_shift, (uint64_t)s->irq_mode, s->display_ppi };

        uvg_f_init(&f, &tv[UVGT_CONFIG]);
        for (int i = 0; i < 11; i++) {
            v[i] = uvg_f_req_u64(&f);        /* qualified: every v1 field is there */
            if (v[i] != mine[i]) {
                PVG_REFUSE(-EPROTO, "the running device has %s %" PRIu64 ", these args give %" PRIu64 " (cold restart)",
                           name[i], v[i], mine[i]);
            }
        }
    }
    pvg_log_init(s);
    pvg_log(s, "[uniq-vgpu-ml][core] %s: creating the device from a %zu-byte record of %s\n", PVG_CORE_BUILD_ID,
            rec->len, build);
    if (skipped[0]) {
        pvg_log(s, "[uniq-vgpu-ml][core] optional record tag %s unknown to this core: skipped\n", skipped);
    }
    s->irq_gate = PVG_IRQ_HELD;      /* the Session's resume may raise: latched until the host's resume */

    /* VRAM */
    uvg_f_init(&f, &tv[UVGT_VRAM]);
    mapi = uvg_f_u64(&f, UINT64_MAX);
    if (mapi >= rec->nmaps || rec->maps[mapi].len != s->vram_size || uvg_f_u64(&f, 0) != s->vram_size) {
        PVG_REFUSE(-EPROTO, "the record's VRAM map %" PRIu64 " does not hold %" PRIu64 " bytes", mapi, s->vram_size);
    }
    /* scanout: the same memfd, mapped again here */
    uvg_f_init(&f, &tv[UVGT_SCANOUT]);
    fdi = uvg_f_u64(&f, UINT64_MAX);
    dmi = uvg_f_u64(&f, UINT64_MAX);
    s->scan.slot_size = (size_t)uvg_f_u64(&f, 0);
    s->scan.nslots = (unsigned)uvg_f_u64(&f, 0);
    s->scan.width = (uint32_t)uvg_f_u64(&f, 0);
    s->scan.height = (uint32_t)uvg_f_u64(&f, 0);
    s->scan.stride = (uint32_t)uvg_f_u64(&f, 0);
    s->scan.front = (int)(int64_t)uvg_f_u64(&f, (uint64_t)-1);
    s->scan.held = (int)(int64_t)uvg_f_u64(&f, (uint64_t)-1);
    if (fdi >= rec->nfds || (dmi != UINT64_MAX && dmi >= rec->nfds) || !s->scan.slot_size || !s->scan.nslots ||
        s->scan.nslots > 32) {
        PVG_REFUSE(-EPROTO, "the record's scanout (fd %" PRIu64 ", %u x %zu bytes) is not usable", fdi, s->scan.nslots,
                   s->scan.slot_size);
    }
    s->scan.map = mmap(NULL, s->scan.slot_size * s->scan.nslots, PROT_READ | PROT_WRITE, MAP_SHARED,
                       rec->fds[fdi], 0);
    if (s->scan.map == MAP_FAILED) {
        s->scan.map = NULL;
        PVG_REFUSE(-errno, "mmap of the scanout memfd: %s", strerror(errno));
    }
    /* used from here on (QMetal's read_vram, a scanout grow); they become the device's only on success: the refusal
     * path below forgets them, never closes or unmaps them */
    s->scan.fd = rec->fds[fdi];
    s->scan.dmabuf_fd = dmi != UINT64_MAX ? rec->fds[dmi] : -1;
    s->vram = rec->maps[mapi].addr;
    /* IRQ line: the context's IRQ resources stay; the state continues */
    pvg_irq_line_init(&s->irq_line, s->irq_mode, s->vfu, s->host_ops->irq_trigger, s->host_ops->host);
    uvg_f_init(&f, &tv[UVGT_IRQ]);
    (void)uvg_f_u64(&f, PVG_IRQ_HELD);                         /* the predecessor's gate (held: quiesced) */
    s->irq_pending = uvg_f_u64(&f, 0) != 0;
    s->irq_line.index = (int)(int64_t)uvg_f_u64(&f, (uint64_t)-1);
    s->irq_line.intx.masked = uvg_f_u64(&f, 0) != 0;
    s->irq_line.intx.asserted = uvg_f_u64(&f, 0) != 0;
    s->irq_line.intx.raise_seq = uvg_f_u64(&f, 0);
    s->irq_line.intx.signalled_seq = uvg_f_u64(&f, 0);
    s->irq_line.intx.ack_seq[PVG_INTX_ACK_GPU] = uvg_f_u64(&f, 0);
    s->irq_line.intx.ack_seq[PVG_INTX_ACK_MAPPER] = uvg_f_u64(&f, 0);
    s->irq_line.intx.acked[PVG_INTX_ACK_GPU] = uvg_f_u64(&f, 0) != 0;
    s->irq_line.intx.acked[PVG_INTX_ACK_MAPPER] = uvg_f_u64(&f, 0) != 0;
    uvg_f_init(&f, &tv[UVGT_PCI_ID]);
    s->fw_identity_armed = uvg_f_u64(&f, 0) != 0;
    /* cursor */
    uvg_f_init(&f, &tv[UVGT_CURSOR]);
    s->cursor.defined = uvg_f_u64(&f, 0) != 0;
    s->cursor.visible = uvg_f_u64(&f, 0) != 0;
    s->cursor.x = (int32_t)(int64_t)uvg_f_u64(&f, 0);
    s->cursor.y = (int32_t)(int64_t)uvg_f_u64(&f, 0);
    s->cursor.hot_x = (uint32_t)uvg_f_u64(&f, 0);
    s->cursor.hot_y = (uint32_t)uvg_f_u64(&f, 0);
    s->cursor.width = (uint32_t)uvg_f_u64(&f, 0);
    s->cursor.height = (uint32_t)uvg_f_u64(&f, 0);
    {
        uint32_t n;
        const uint8_t *px = uvg_f_bytes(&f, &n);

        if (px && n && n == s->cursor.width * s->cursor.height * 4u) {
            /* item 8: a checked copy, a refusal on exhaustion (the record keeps everything it owns) */
            s->cursor.data = malloc(PVG_TEST_ALLOC("cursor_alloc", n));
            if (!s->cursor.data) {
                PVG_REFUSE(-ENOMEM, "no memory for the %ux%u cursor image of the record", s->cursor.width,
                           s->cursor.height);
            }
            memcpy(s->cursor.data, px, n);
        }
    }
    s->cursor_display_id = (uint32_t)uvg_f_u64(&f, 0);
    pvg_atomic_set(&s->cursor_show, (int)uvg_f_u64(&f, 0));
    /* display client */
    uvg_f_init(&f, &tv[UVGT_DISPLAY]);
    s->fb_width = (uint32_t)uvg_f_u64(&f, 0);
    s->fb_height = (uint32_t)uvg_f_u64(&f, 0);
    s->fb_stride = (uint32_t)uvg_f_u64(&f, 0);
    s->rendering_frame_width = (uint32_t)uvg_f_u64(&f, 0);
    s->rendering_frame_height = (uint32_t)uvg_f_u64(&f, 0);
    s->fb_iosurface_pixel_format = (uint32_t)uvg_f_u64(&f, 0);
    s->fb_protection_requirements = uvg_f_u64(&f, 0);
    s->ui_info_accepted = uvg_f_u64(&f, 0) != 0;
    s->ui_info_last.size = sizeof(s->ui_info_last);
    s->ui_info_last.width = (uint32_t)uvg_f_u64(&f, 0);
    s->ui_info_last.height = (uint32_t)uvg_f_u64(&f, 0);
    s->ui_info_last.width_mm = (uint16_t)uvg_f_u64(&f, 0);
    s->ui_info_last.height_mm = (uint16_t)uvg_f_u64(&f, 0);
    s->ui_info_last.refresh_mhz = (uint32_t)uvg_f_u64(&f, 0);
    s->ui_info_last.flags = (uint32_t)uvg_f_u64(&f, 0);
    /* counters (required: cursor serial, scanout sequence, handshake and core generation) and strings (optional) */
    {
        uvg_f_init(&f, &tv[UVGT_COUNTERS]);
        s->reload_count = uvg_f_u64(&f, 0);
        s->handshake_generation = uvg_f_u64(&f, 0);
        s->qmu_error_count = uvg_f_u64(&f, 0);
        s->qmu_gpu_restart_count = uvg_f_u64(&f, 0);
        s->frame_count = uvg_f_u64(&f, 0);
        s->present_count = uvg_f_u64(&f, 0);
        s->irq_count = uvg_f_u64(&f, 0);
        s->irq_dropped = uvg_f_u64(&f, 0);
        s->scan.seq = uvg_f_u64(&f, 0);
        s->cursor.serial = uvg_f_u64(&f, 0);
        s->fw_identity_switches = uvg_f_u64(&f, 0);
        s->irq_line.intx.asserts = uvg_f_u64(&f, 0);
        s->irq_line.intx.reasserts = uvg_f_u64(&f, 0);
        s->irq_line.intx.suppressed = uvg_f_u64(&f, 0);
        s->irq_line.intx.held = uvg_f_u64(&f, 0);
        s->core_generation = uvg_f_u64(&f, 0);
    }
    if (have[UVGT_STRINGS]) {
        uvg_f_init(&f, &tv[UVGT_STRINGS]);
        uvg_f_str(&f, s->backend_banner, sizeof(s->backend_banner));
        uvg_f_str(&f, s->backing_tag, sizeof(s->backing_tag));
        uvg_f_str(&f, s->backend_version, sizeof(s->backend_version));
        uvg_f_str(&f, s->last_reload_error, sizeof(s->last_reload_error));
    } else {
        pvg_apply_backing(s, &pvg_builtin_A);
    }
    uvg_f_init(&f, &tv[UVGT_QMU_INSTANCE]);
    uvg_f_req_str(&f, lib, sizeof(lib));
    qfi = uvg_f_req_u64(&f);
    /* guest RAM: the host's regions, replayed by the shim's registry (no client DMA_MAP) */
    {
        PvgReplay rp = { .s = s };

        svc->region_foreach(pvg_core_replay_region, &rp);
        if (rp.failed) {
            PVG_REFUSE(-EIO, "the replay of the guest RAM regions failed for %u of %u (first iova 0x%" PRIx64 ")",
                       rp.failed, rp.regions, rp.first_failed_iova);
        }
    }
    r = pvg_start_thread(&s->loop_thread, pvg_loop_thread, s, "agfx-main");
    if (r) {
        PVG_REFUSE(r, "device loop thread: %s", strerror(-r));
    }
    s->loop_started = true;
    /* libmlapi: the copy probe() loaded, or (a rollback, no probe) a fresh copy of the record's */
    if (!pvg_probed.ready) {
        struct pvg_qmu_vt nvt;
        void *ns = NULL;
        long lmid = -1;

        int img = -1;

        /* the predecessor's exact image travels in the record: a rollback never rereads the path */
        if (qfi == UINT64_MAX) {
            PVG_REFUSE(-ENOENT, "the record carries no image of its libmlapi %s: a rollback cannot load the same bytes",
                       lib);
        }
        r = pvg_reload_preload(s, lib, rec->fds[qfi], &ns, &nvt, &lmid, &img, pvg_probed.path,
                               sizeof(pvg_probed.path));
        if (r) {
            PVG_REFUSE(r, "libmlapi %s: %s", lib, s->last_reload_error);
        }
        pvg_probed.img_fd = img;
        pvg_probed.ns = ns;
        pvg_probed.vt = nvt;
        pvg_probed.lmid = lmid;
        pvg_probed.ready = true;
    }
    /* item 8: the path is copied while the probed instance is still pvg_probed's (a refusal here leaves it to
     * retire(NULL), never to this state) */
    s->qmu_path = malloc(PVG_TEST_ALLOC("path_alloc", strlen(pvg_probed.path) + 1));
    if (!s->qmu_path) {
        PVG_REFUSE(-ENOMEM, "no memory for the libmlapi path %s", pvg_probed.path);
    }
    memcpy(s->qmu_path, pvg_probed.path, strlen(pvg_probed.path) + 1);
    s->qvt_storage = pvg_probed.vt;
    pvg_qvt = &s->qvt_storage;
    s->qmu_ns = pvg_probed.ns;
    s->qmu_lmid = pvg_probed.lmid;
    s->qmu_image_fd = pvg_probed.img_fd;
    pvg_probed.img_fd = -1;
    pvg_probed.ready = false;          /* the device owns the instance now */
    qmu_log_set_callback(pvg_qmu_log_callback, s);
    /* item 6: the display client's list.  A resume whose state continues it (a QMXT tag 7 that this instance
     * consumes) gets no list before it, neither the configured construction default nor the single accepted mode;
     * otherwise (a fresh Session, a legacy state, an older instance) the accepted mode is re-installed first */
    {
        bool continues = pvg_resume_continues_display_list(pvg_qvt, qs.payload, qs.len);

        s->create_restores_list = continues;
        r = pvg_create_session(s);
        s->create_restores_list = false;
        if (r) {
            PVG_REFUSE(r, "Session on %s: %s", s->qmu_path, strerror(-r));
        }
        if (continues) {
            pvg_log(s, "[uniq-vgpu-ml][core] the resumed state continues the display client's list (QMXT tag 7): no "
                    "list installed before the resume\n");
        }
        r = continues ? 0 : pvg_reinstall_ui_info_mode_list(s, "core reload");
    }
    if (r) {
        PVG_REFUSE(r, "re-install of the accepted ui_info mode list %ux%u on %s failed (%s)", s->ui_info_last.width,
                   s->ui_info_last.height, s->qmu_path, strerror(-r));
    }
    if (qs.payload) {
        if (PVG_TEST_FAULT("resume_refuse")) {
            PVG_REFUSE(-EPROTO, "TEST fault resume_refuse: this core refuses the Session state");
        }
        r = pvg_resume_from_blob(s, qs.payload, qs.len, s->qmu_path);   /* starts the workers itself */
        if (r) {
            PVG_REFUSE(r, "the Session on %s refused the suspend state (%s)", s->qmu_path, strerror(-r));
        }
    } else {
        /* --reset, or a predecessor that lost the state: the guest protocol starts fresh */
        r = pvg_restart_workers(s);
        if (r) {
            PVG_REFUSE(r, "restart workers: %s", strerror(-r));
        }
        pvg_fw_identity_rearm(s, export_flags & UVGH_EXPORT_FLAG_LOST ? "core reload, state lost" : "core reload --reset");
        s->handshake_generation++;
        if (export_flags & UVGH_EXPORT_FLAG_LOST) {
            pvg_log(s, "[uniq-vgpu-ml][core][ERROR] the predecessor lost the Session state: a fresh Session, the guest "
                    "GPU protocol restarts (handshake generation %" PRIu64 ")\n", s->handshake_generation);
        }
    }
    /* adopted: the memfd, its dmabuf and the VRAM mapping are this device's now (the shim marks the record); the
     * predecessor's libmlapi image is closed: this device runs on its own image */
    if (qfi != UINT64_MAX) {
        close(rec->fds[qfi]);
    }
    s->core_generation++;
    s->realized = true;
    if (svc->quiesced()) {
        pvg_memory_quiesce(s);       /* the host's resume() follows the reload */
    } else {
        pvg_irq_release(s);
    }
    pvg_log(s, "[uniq-vgpu-ml][core] device created from the record (core generation %" PRIu64 ", Session %s, "
            "%u regions, scanout %ux%u front %d)\n", s->core_generation, qs.payload ? "resumed" : "re-created",
            s->mem.ntab, s->scan.width, s->scan.height, s->scan.front);
    *priv = s;
    return 0;
fail:
    pvg_log(s, "[uniq-vgpu-ml][core][ERROR] creation from the record refused: %s\n", why);
    /* item 1: the record's VRAM and scanout stay this state's view until its Session's producers reach the barrier
     * (pvg_core_unwind forgets them after an OK barrier, never closes or unmaps them) */
    {
        bool stuck;

        (void)pvg_core_unwind(s, &stuck);
        if (stuck) {
            /* uvg-core.h create: -ENOTRECOVERABLE = the record's backing stays pinned by this failed creation */
            size_t l = strlen(why);

            g_snprintf(why + l, whylen - l, "; the new Session's callback producers did not reach their terminal "
                       "barrier: the record's backing stays pinned by it (no rollback)");
            return -ENOTRECOVERABLE;
        }
    }
    return r;
}

static int pvg_core_create(const uvg_shim_services *svc, const uvg_record *rec, void **priv, char *why, size_t whylen)
{
    if (!svc || svc->size < UVG_SHIM_SERVICES_V1_SIZE || svc->abi_major != UVG_SHIM_ABI_MAJOR) {
        g_snprintf(why, whylen, "shim services ABI %u (size %u) not supported", svc ? svc->abi_major : 0,
                   svc ? svc->size : 0);
        return -EPROTO;
    }
    pvg_log_bind(svc);
    return rec ? pvg_core_create_from(svc, rec, priv, why, whylen) : pvg_core_boot(svc, priv, why, whylen);
}

/* ------------------------------------------------------------------------------------------------ retire */
static int pvg_core_retire(void *priv)
{
    PvgState *s = priv;
    bool clean;
    unsigned pinned;

    if (!s) {
        pvg_probed_release();
        return pvg_module_residue ? 1 : 0;
    }
    if (!s->exported) {
        fprintf(stderr, "[uniq-vgpu-ml][core][ERROR] retire of a device that was not exported\n");
        return 1;
    }
    if (s->producers_stuck) {
        /* its Session's callback producers never confirmed they stopped: keep the code and the state they name */
        fprintf(stderr, "[uniq-vgpu-ml][core] retired: callback producers did not quiesce: this core and its state "
                "stay\n");
        pvg_module_residue = true;
        return 1;
    }
    /* Its libmlapi instance: a copy whose Session was destroyed and that retired cleanly is unloaded now, and then
     * nothing of that instance can reach this core.  The boot instance (pinned) or a copy that did not retire may
     * still hold the leak-reset owners' callbacks (pvg_reload_teardown): this core stays mapped (FIX_CANDIDATE 2.4,
     * the T-HA-RESIDUE fallback). */
    if (s->qmu_retired_ns) {
        clean = dlclose(s->qmu_retired_ns) == 0;
        s->qmu_retired_ns = NULL;
    } else {
        clean = false;
    }
    pinned = pvg_memory_release_all(s);
    if (s->scan.map) {
        munmap(s->scan.map, s->scan.slot_size * s->scan.nslots);
        s->scan.map = NULL;
    }
    pthread_mutex_lock(&s->cursor.lock);
    g_free(s->cursor.data);
    g_free(s->cursor.host_copy);
    s->cursor.data = s->cursor.host_copy = NULL;
    pthread_mutex_unlock(&s->cursor.lock);
    fprintf(stderr, "[uniq-vgpu-ml][core] retired: libmlapi %s %s, %u guest RAM mapping%s still pinned%s\n",
            s->qmu_path ? s->qmu_path : "?", clean ? "unloaded" : "stays mapped", pinned, pinned == 1 ? "" : "s",
            clean ? "" : ": this core stays mapped");
    if (!clean) {
        pvg_module_residue = true;
        return 1;                    /* s stays allocated: what the instance's owners may name */
    }
    if (s->backing_h) {
        dlclose(s->backing_h);       /* the descriptor a swap installed: nothing of this device names it any more */
        s->backing_h = NULL;
    }
    pvg_memory_free_live(s);
    if (s->qmu_image_fd >= 0) close(s->qmu_image_fd);
    if (s->qmu_prev_image_fd >= 0) close(s->qmu_prev_image_fd);
    g_free(s->qmu_path);
    g_free(s->spirv_cache_dir);
    g_free(s);
    if (!g && g_pvg_bridge) {
        munmap(g_pvg_bridge, pvg_mapper_bridge_bytes());
        g_pvg_bridge = NULL;
    }
    return pvg_module_residue ? 1 : 0;
}

/* ------------------------------------------------------------------------------------------------ control */
static int pvg_core_control(void *priv, const char *line, uint32_t flags, const qdp_control_reply *reply)
{
    PvgState *s = priv;
    char text[1024];

    if (s->producers_stuck) {
        reply->fn(reply->host, -ENODEV, "device is down after a failed producer barrier");
        return 0;
    }
    if (!strcmp(line, "info")) {
        struct stat st_scan, st_dmabuf;
        unsigned long scan_ino = s->scan.fd >= 0 && fstat(s->scan.fd, &st_scan) == 0 ? (unsigned long)st_scan.st_ino : 0;
        unsigned long dmabuf_ino = s->scan.dmabuf_fd >= 0 && fstat(s->scan.dmabuf_fd, &st_dmabuf) == 0 ?
                                   (unsigned long)st_dmabuf.st_ino : 0;

        g_snprintf(text, sizeof(text), "build=%s generation=%" PRIu64 " reloads=%" PRIu64 " qmu=%s irqs=%" PRIu64
                   " irqs_dropped=%" PRIu64 " regions=%u scanout=%ux%u seq=%" PRIu64 " scan_ino=%lu dmabuf_ino=%lu"
                   " vram=%p handshake_gen=%" PRIu64 " ui=%ux%u ui_mm=%ux%u ui_accepted=%d cursor_serial=%" PRIu64,
                   PVG_CORE_BUILD_ID, s->core_generation, s->reload_count, s->qmu_path ? s->qmu_path : "?",
                   (uint64_t)pvg_atomic_read(&s->irq_count), s->irq_dropped, s->mem.ntab, s->scan.width,
                   s->scan.height, s->scan.seq, scan_ino, dmabuf_ino, (void *)s->vram, s->handshake_generation,
                   s->ui_info_last.width, s->ui_info_last.height, s->ui_info_last.width_mm, s->ui_info_last.height_mm,
                   (int)s->ui_info_accepted, s->cursor.serial);
        reply->fn(reply->host, 0, text);
        return 0;
    }
    g_snprintf(text, sizeof(text), "unknown core command '%.200s' (core: info; shim: status, abi, reload)", line);
    reply->fn(reply->host, -EINVAL, text);
    return 0;
}

static const uvg_core_ops pvg_core_ops = {
    .size = sizeof(uvg_core_ops),
    .abi_major = UVG_CORE_ABI_MAJOR,
    .abi_minor = UVG_CORE_ABI_MINOR_LOG_QUEUE,
    .name = "uniq-vgpu-core",
    .build_id = PVG_CORE_BUILD_ID,
    .envelope = PVG_ENVELOPE_VERSION,
    .describe = pvg_core_describe,
    .probe = pvg_core_probe,
    .create = pvg_core_create,
    .export_state = pvg_core_export,
    .free_record = pvg_core_free_record,
    .retire = pvg_core_retire,
    .teardown = pvg_teardown,
    .bar0_access = pvg_core_bar0,
    .intx_state = pvg_core_intx_state,
    .reset = pvg_reset,
    .quiesce = pvg_quiesce,
    .resume = pvg_resume,
    .dma_register = pvg_dma_register,
    .dma_unregister = pvg_dma_unregister,
    .get_scanout = pvg_get_scanout,
    .get_cursor = pvg_get_cursor,
    .ui_info = pvg_ui_info,
    .swap = pvg_swap,
    .reload_backend = pvg_reload_op,
    .backend_report = pvg_backend_report,
    .control = pvg_core_control,
};

__attribute__((visibility("default")))
const uvg_core_ops *uvg_core_v1(void) { return &pvg_core_ops; }
