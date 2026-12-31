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
 *   gpu=SEL                       physical GPU of the Session (B13-G1-GPU-SELECT-01): PCI address
 *                                 dddd:bb:dd.f / bb:dd.f or device UUID; QMetal refuses one that names
 *                                 no GPU (no fallback).  A reload PATH may end in ",gpu=SEL"
 *                                 (pvg-gpu-select.h)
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
 *                                 "[uniq-vgpu-ml]" lines); stderr is the ML
 *                                 logger's fallback stream, declared to a QMetal
 *                                 that exports qmu_log_declare_shared_sink
 *                                 (its dual-sink lines are then written once)
 *   exit-on-disconnect=on         after the client is gone: stop the device
 *                                 and exit the process (default on)
 *   display-modes=follow          follow: a UI size request (qdp v3 ui_info:
 *                                 Display1 SetUIInfo, control "uiinfo") makes
 *                                 the guest's mode list that one size; fixed:
 *                                 requests are refused. Without a request the
 *                                 list stays xres x yres, 1440x1080, 1280x1024
 *                                 (xres x yres alone with display-ppi).
 *   panel-modes=on                (L130 PANEL-MODES-01) on (default): the host's
 *                                 description of the primary display's monitor
 *                                 (qdp v5 display_attach on port 0: qdev-host's
 *                                 --kms panel, at start and on the control verb
 *                                 "display-reconnect") becomes the guest's list:
 *                                 each of its sizes once, in its order (its
 *                                 preferred mode first), at the panel's rate
 *                                 for it (display-hz), within the
 *                                 guest's limits, with its physical size; while
 *                                 it is in force a UI size request is not
 *                                 followed (reference QEMU apple-gfx.m: a
 *                                 configured list, no ui_info).  With
 *                                 display-ppi the one timing stays and takes
 *                                 the panel's rate.  Needs
 *                                 display-modes=follow; off:
 *                                 refused (-ENOTSUP), as before.
 *   display-hz=N                  (DISPLAY-RATES-01) the refresh rate of the
 *                                 display the guest's picture goes to, 60..200,
 *                                 when qdev-host cannot see it (no --kms panel;
 *                                 a panel's own list always wins). Not given
 *                                 (default): 60, as VZ and reference QEMU.
 *   display-ppi=N                 the display's density in pixels per inch, a
 *                                 whole number >= 1 (VZMacGraphicsDisplay-
 *                                 Configuration pixelsPerInch). Given, the
 *                                 guest sees a physical size of the preferred
 *                                 mode's pixels at N, converted as VZ does
 *                                 (each side (float)px / ((float)N / 25.46f)
 *                                 mm, unrounded), on the configured list and
 *                                 on a UI request without mm; the configured
 *                                 list is then VZ's one mode xres x yres at
 *                                 60 Hz (display-hz), so every guest resolution is a scaled
 *                                 mode of the one timing (D-ARM64-DISPLAY-
 *                                 SINGLE-TIMING). Not given (default): the
 *                                 size stays QMetal's 400 x 300 mm (reference
 *                                 QEMU apple-gfx.m) and a UI request without
 *                                 mm gets 4.8 px/mm. An arm64 guest takes its
 *                                 native mode from the size's aspect ratio
 *                                 (D-ARM64-DISPLAY-PHYSICAL-SIZE).
 *   display-ports=N               (L118 U6a) the device's display port count,
 *                                 1..16 (default 1). Ports 1..N-1 are slots:
 *                                 each starts without a display and is
 *                                 connected and disconnected by the host
 *                                 (qdp v5 display_attach / display_detach,
 *                                 the control socket's "display <k> ...").
 *                                 N > 1 needs a libmlapi with
 *                                 qmu_display_attach / qmu_display_detach.
 *                                 A slot request made while the device is
 *                                 unavailable but recoverable is kept and
 *                                 applied by the reload that recovers it
 *                                 (D-L165-SLOT-REATTACH).
 *                                 (L118 U6b-1) Each slot's frames are
 *                                 exported per port (qdp v5
 *                                 get_scanout_port / frame_ready_port) when
 *                                 the libmlapi has QMetal's per-port display
 *                                 frames (qmu_vk_prepare_owned_display_frame_
 *                                 port, qmu_create_extended_display_ports,
 *                                 qmu_display_publish_mode_target_port) and
 *                                 the host frame_ready_port; otherwise not
 *                                 (logged).
 *   scaler-sock=PATH              (D-MIRROR-PANEL-FREEZE B2) the paravirtual
 *                                 scaler's executor: a SOCK_SEQPACKET listener
 *                                 at PATH (USC1 records, pvg-scaler.h) for the
 *                                 uvg-scaler device process; each transform
 *                                 runs QMetal's qmu_scaler_execute_v1. Not
 *                                 given (default): no listener. A libmlapi
 *                                 without that export: no listener (logged).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "pvg.h"
#include <dlfcn.h>
#include <elf.h>
#include <link.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <limits.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "qmu/pvg_regs.h"
#include "pvg_backing.h"
#include "pvg-display-size.h"
#include "pvg-gpu-select.h"
#include "pvg-protocol.h"
#include "pvg-scaler.h"
#include "pvg-admit.h"
#include "pci_caps/msi.h"

static char *pvg_handle_path(void *h, const char *sym);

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
/* D-PLUGIN-LOG-WARN-ADMIT: the limit bounds the verbose levels; WARN and ERROR are admitted past it, in order (QMetal's
 * ML logger rule, ml_async_logger_enqueue: a zero-error gate reads them), up to this hard bound - past it they are
 * dropped too, counted and reported as an [ERROR] line.  At most twice the verbose limit's entries. */
#define AGFX_LOG_QUEUE_HARD_LIMIT (2 * AGFX_LOG_QUEUE_LIMIT)
#define AGFX_DISPLAY_FRAME_INTERVAL_MS  100  /* ~10Hz, matches reference */
#define AGFX_QUIT_STOP_LIMIT_MS 20000
#define AGFX_QUIT_NOTICE_LIMIT_MS 1000
#define PIXMAN_x8r8g8b8 0x20020888u
/* KMS-ZC-FLIP-01: three, as before: the whole-memfd DISP-D1 udmabuf of three 2880x1800 buffers stays within the
 * default 64 MiB udmabuf size limit (four do not).  Front, held and prev_held can cover all three; a frame or mode
 * surface that then finds no free buffer is delivered when the host's next fetch frees one (pvg_scanout_deliver_owed). */
#define PVG_SCANOUT_SLOTS 3

/* libvfio-user region callbacks get no private pointer (one device per
 * process, as tb-vga). */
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
        { "qmu_get_private_physical_gpu_v1",                  (void **)&vt->get_private_physical_gpu_v1 },
        { "qmu_get_private_ordinary_physical_capture_v2",     (void **)&vt->get_private_ordinary_physical_capture_v2 },
        { "qmu_get_private_ordinary_physical_comparison_v1",  (void **)&vt->get_private_ordinary_physical_comparison_v1 },
        { "qmu_get_private_ordinary_task_memory_v1",          (void **)&vt->get_private_ordinary_task_memory_v1 },
        { "qmu_display_set_mode_list",                        (void **)&vt->display_set_mode_list },
        { "qmu_set_mapper_admit",                             (void **)&vt->set_mapper_admit },
        { "qmu_display_frame_attach_destination_notify",      (void **)&vt->display_frame_attach_destination_notify },
        { "qmu_display_attach",                               (void **)&vt->display_attach },
        { "qmu_display_detach",                               (void **)&vt->display_detach },
        { "qmu_display_get_attached",                         (void **)&vt->display_get_attached },
        { "qmu_vk_prepare_owned_display_frame_port",          (void **)&vt->vk_prepare_owned_display_frame_port },
        { "qmu_create_extended_display_ports",                (void **)&vt->create_extended_display_ports },
        { "qmu_create_extended_with_personality",             (void **)&vt->create_extended_with_personality },
        { "qmu_display_publish_mode_target_port",             (void **)&vt->display_publish_mode_target_port },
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
        { "qmu_a64_verdict_query",                            (void **)&vt->a64_verdict_query },
        { "qmu_a64_verdict_abi",                              (void **)&vt->a64_verdict_abi },
        { "qmu_log_declare_shared_sink",                      (void **)&vt->log_declare_shared_sink },
        { "qmu_scaler_execute_v1",                            (void **)&vt->scaler_execute_v1 },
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

static bool pvg_host_open(PvgState *s)
{
    return s && pvg_atomic_read(&s->host_open);
}

/* a device log line's level, as the host log takes it: [ERROR] 0, [WARN] 1, otherwise 2 */
static int pvg_log_text_level(const char *text)
{
    return strstr(text, "[ERROR]") ? 0 : strstr(text, "[WARN]") ? 1 : 2;
}

static void pvg_log_sink(PvgState *s, const char *text)
{
    /* outside the host-services window the device log goes to stderr */
    if (s && s->log_to_host && s->host_ops && pvg_host_open(s)) {
        size_t n = strlen(text);
        int level = pvg_log_text_level(text);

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
        pvg_log_sink(s, text);
    }
}

static void *pvg_log_thread(void *opaque)
{
    PvgState *s = opaque;

    pthread_mutex_lock(&s->log_lock);
    for (;;) {
        PvgLogEntry *entry = s->log_head;
        uint64_t dropped = s->log_dropped, dropped_severe = s->log_dropped_severe;

        if (!entry && !dropped && !dropped_severe) {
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
        s->log_dropped_severe = 0;
        pthread_mutex_unlock(&s->log_lock);
        if (dropped) {
            char line[96];

            snprintf(line, sizeof(line), "[uniq-vgpu-ml][logger] dropped %" PRIu64
                     " log lines\n", dropped);
            pvg_log_sink(s, line);
        }
        if (dropped_severe) {                    /* D-PLUGIN-LOG-WARN-ADMIT: a lost WARN/ERROR is an error */
            char line[160];

            snprintf(line, sizeof(line), "[uniq-vgpu-ml][logger][ERROR] dropped %" PRIu64
                     " WARN/ERROR log lines at the queue's hard bound (%u records)\n", dropped_severe,
                     (unsigned)AGFX_LOG_QUEUE_HARD_LIMIT);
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
        return;
    }
    if (!s || !s->log_started) {
        pvg_log_sink(s, text);
        g_free(text);
        return;
    }
    pthread_mutex_lock(&s->log_lock);
    if (s->log_stop) {
        pthread_mutex_unlock(&s->log_lock);
        pvg_log_sink(s, text);
        g_free(text);
        return;
    }
    if (s->log_depth >= AGFX_LOG_QUEUE_LIMIT) {
        /* D-PLUGIN-LOG-WARN-ADMIT: past the limit only WARN and ERROR, up to the hard bound */
        bool severe = pvg_log_text_level(text) < 2;

        if (!severe || s->log_depth >= AGFX_LOG_QUEUE_HARD_LIMIT) {
            if (severe) {
                s->log_dropped_severe++;
            } else {
                s->log_dropped++;
            }
            pthread_mutex_unlock(&s->log_lock);
            g_free(text);
            return;
        }
    }
    entry = g_new0(PvgLogEntry, 1);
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

    va_start(args, fmt);
    text = g_strdup_vprintf(fmt, args);
    va_end(args);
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
    if (file) {
        const char *slash = strrchr(file, '/');
        if (slash && slash[1]) {
            base = slash + 1;
        }
    }
    body = g_strdup_vprintf(fmt, args);
    /* Health + identity taps for the reload gate: record the per-instance build
     * banner the renderer prints on create, and count errors / GPU restarts. */
    if (body) {
        const char *banner = strstr(body, "libmlapi built");
        if (banner) {
            g_strlcpy(s->backend_banner, banner, sizeof(s->backend_banner));
            char *nl = strchr(s->backend_banner, '\n');
            if (nl) { *nl = '\0'; }
        }
        if (level == QMU_LOG_ERROR) {
            s->qmu_error_count++;
        }
        if (strstr(body, "gpuRestart") || strstr(body, "GPU_HANG") || strstr(body, "gpu_hang")) {
            s->qmu_gpu_restart_count++;
        }
    }
    full = g_strdup_printf("[uniq-vgpu-ml][qmetal][%s][%s] %s:%d %s: %s\n",
                           qmu_log_level_name(level),
                           qmu_log_category_name(category),
                           base ? base : "?", line, func ? func : "?",
                           body ? body : "");
    g_free(body);
    pvg_enqueue_log_owned(s, full);
}

/* D-QMU-LOG-DUAL-SINK-MACROS: the lines pvg_qmu_log_callback takes reach this process's fd 2, the stream the ML
 * logger's no-callback fallback writes (QMetal src/ml_c_api_logging.cpp ml_async_write_entry: fprintf(stderr), in
 * whichever link-map namespace the instance was loaded; every namespace's stderr is fd 2).  True only for log=stderr:
 * pvg_log_sink then writes every line with fputs(stderr), and this stderr must be fd 2 and open.  log=host hands
 * them to the host's log service (qdp_host_ops.log), a stream the plugin does not own: a host may keep it in memory
 * (selftest.c) - not the same stream, so no declaration. */
static bool pvg_log_shares_ml_fallback(const PvgState *s)
{
    int fd = fileno(stderr);

    return s && !s->log_to_host && fd == STDERR_FILENO && fcntl(fd, F_GETFD) != -1;
}

/* Install the QMetal log bridge callback on the active instance, and on an instance that exports
 * qmu_log_declare_shared_sink declare the shared destination when it really is one (pvg_log_shares_ml_fallback);
 * without the export, or with another stream, nothing is declared and QMetal writes as before.  The declaration is
 * per instance, so every instance the plugin binds (setup, each reload's new namespace) gets it here. */
static void pvg_qmu_log_attach(PvgState *s)
{
    qmu_log_set_callback(pvg_qmu_log_callback, s);
    if (pvg_qvt->log_declare_shared_sink && pvg_log_shares_ml_fallback(s)) {
        pvg_qvt->log_declare_shared_sink(PVG_QMU_LOG_SHARED_WITH_ML_FALLBACK);
    }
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
    /* D-L165-DISPATCH-ENVELOPE: a start job (pvg_schedule_start_bh) has DISCARD, which frees OPAQUE when the job is
     * refused under ENTRY at its dispatch (pvg_loop_thread); every other job is run */
    void (*discard)(void *opaque);
    PvgIngress entry;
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

static bool pvg_ingress_refused(PvgState *s, PvgIngress entry);

/* D-L165-DISPATCH-ENVELOPE (audit decision 20261219T231809Z): the device loop's dispatch is the envelope of the work a
 * job carries.  A start job (pvg_schedule_start_bh: a new-frame handler, a cursor update) is work the plugin begins on
 * its own; dequeued while the device is unavailable it is refused here, before any Session call: its function is not
 * run (no qmu_session_invoke_host_work), DISCARD frees its argument, and the host work it retained while the device
 * served is released, once.  Every other job runs, unavailable or not: a terminal of work accepted before the
 * transition (a frame completion, an owned-frame done envelope with its terminal reference, QMetal's display
 * completion, which QMetal calls exactly once and whose own work its retirement waits for), a synchronous call of a
 * control path, and the plugin-local jobs that take no host work (the scanout's settle and owed copy, a slot's
 * release).  What a terminal would start anew is refused where it is dispatched (pvg_frame_completed_bh's chain,
 * pvg_slot_frame_completed_bh's again). */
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

        if (job->discard && pvg_ingress_refused(s, job->entry)) {
            g_assert(!job->terminal_frame);   /* a start job carries no terminal reference */
            job->discard(job->opaque);
        } else {
            pvg_host_work_invoke(&job->owner, job->fn, job->opaque);
        }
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

/* D-L165-DISPATCH-ENVELOPE: pvg_schedule_host_bh for a start job, refused under ENTRY at its dispatch while the device
 * is unavailable (pvg_loop_thread); DISCARD (device loop) then frees OPAQUE and accounts the drop as FN would */
static void pvg_schedule_start_bh(PvgState *s, PvgIngress entry, void (*fn)(void *), void *opaque,
                                  void (*discard)(void *))
{
    PvgJob *job = g_new0(PvgJob, 1);

    job->owner = pvg_host_work_ref(s, false);
    job->fn = fn;
    job->opaque = opaque;
    job->discard = discard;
    job->entry = entry;
    pvg_loop_enqueue(s, job);
}

/* a start job's DISCARD for an argument it does not own (port 0's handler: the device state) */
static void pvg_start_discard_none(void *opaque)
{
    (void)opaque;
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

/* L93 (apple-virgl analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c)): a failed INTx trigger still
 * leaves the line asserted and automasked, so every later raise is held until an UNMASK the client has no reason to
 * send.  pvg-intx.c records every INTx trigger made through the line (raise, UNMASK re-assert, release) per failure
 * episode; each entry takes the due log under irq_lock and logs it after unlocking.  Best effort: pvg_log enqueues
 * and pvg_enqueue_log_owned drops at its queue limit.  The durable, queryable receipt is the intx_* state of the
 * backend report (control "backend" and "stats", and the host's stats at exit). */
static void pvg_intx_fail_log(PvgState *s, const PvgIntxFail *f)
{
    pvg_log(s, "[uniq-vgpu-ml] intx: %s trigger failed: %s (episode=%" PRIu64 " failure %" PRIu64 " of episode, total=%"
            PRIu64 ", seq=%" PRIu64 " asserts=%" PRIu64 "; the line stays asserted)\n", pvg_intx_path_name(f->last_path),
            strerror(f->last_err), f->episode, f->in_episode, f->total, f->last_seq, f->last_asserts);
}

/* The client's INTx MASK/UNMASK (libvfio-user IRQ-state callback, host vfio-user thread).  An UNMASK is the
 * client's EOI: the line is down again and re-asserts while a raise is unacknowledged (pvg-intx.h). */
static bool pvg_mapper_ring_rd_sample(PvgState *s, uint64_t *value);
static bool pvg_ingress_refused(PvgState *s, PvgIngress entry);

static void pvg_intx_state_cb(vfu_ctx_t *ctx, uint32_t start, uint32_t count, bool mask)
{
    PvgState *s = g;
    bool deferred, fail_due, due;
    PvgIntxFail fail;
    PvgMapperSample smp;

    (void)ctx; (void)start; (void)count;
    if (!s) {
        return;
    }
    /* D-ARM64-WAKE-WS-HANG B'': an UNMASK also re-asserts while a mapper completion is unread.  RING_RD is read
     * from QMetal outside irq_lock, as a guest BAR read is served (this is the vfio-user thread, which also runs
     * the guest's mapper doorbell that advances RING_RD and raises). */
    pthread_mutex_lock(&s->irq_lock);
    due = pvg_irq_line_mapper_sample_begin(&s->irq_line, mask, &smp);
    pthread_mutex_unlock(&s->irq_lock);
    if (due) {
        smp.valid = pvg_mapper_ring_rd_sample(s, &smp.ring_rd);
    }
    pthread_mutex_lock(&s->irq_lock);
    (void)pvg_irq_line_mask_sampled(&s->irq_line, mask, s->irq_gate == PVG_IRQ_OPEN, &deferred, due ? &smp : NULL);
    if (deferred && s->irq_gate == PVG_IRQ_HELD) {
        s->irq_pending = true;     /* held over a guest memory map change: the release raises it again */
    }
    if (s->redrive_started) {
        pthread_cond_signal(&s->redrive_cond);   /* B: a re-assert re-arms the timed re-drive; a deassert or the client's
                                                  * MASK disarms it (R2: it sleeps until this UNMASK notification) */
    }
    fail_due = pvg_irq_line_take_fail_log(&s->irq_line, &fail);
    pthread_mutex_unlock(&s->irq_lock);
    if (fail_due) {
        pvg_intx_fail_log(s, &fail);
    }
}

static void pvg_raise_irq_cause(void *ctx, uint32_t vector, bool gpu)
{
    PvgState *s = ctx;
    uint64_t n;
    int rc = -EINVAL;
    int gate;
    bool intx = false;
    int index_now = INT_MIN;
    PvgIntx intx_state = { 0 };
    uint64_t mapper_reasserts = 0;
    uint64_t mapper_partial_reads = 0, mapper_refused_reads = 0, mapper_raise_ring_unchanged = 0;
    bool fail_due = false;
    PvgIntxFail fail;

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
        rc = pvg_irq_line_raise_cause(&s->irq_line, vector, &intx, gpu);
        intx_state = s->irq_line.intx;
        mapper_reasserts = s->irq_line.mapper_reasserts;
        mapper_partial_reads = s->irq_line.mapper_partial_reads;
        mapper_refused_reads = s->irq_line.mapper_refused_reads;
        mapper_raise_ring_unchanged = s->irq_line.mapper_raise_ring_unchanged;
        fail_due = pvg_irq_line_take_fail_log(&s->irq_line, &fail);
        if (intx && s->redrive_started) {
            pthread_cond_signal(&s->redrive_cond);   /* B: a new assertion arms the timed re-drive */
        }
    } else if (gate == PVG_IRQ_HELD) {
        s->irq_pending = true;
    } else {
        s->irq_dropped++;
    }
    pthread_mutex_unlock(&s->irq_lock);

    if (index_now != INT_MIN) {
        pvg_log(s, "[uniq-vgpu-ml] irq: the client now triggers %s\n", pvg_irq_index_name(index_now));
    }
    if (fail_due) {
        pvg_intx_fail_log(s, &fail);
    }
    n = pvg_atomic_fetch_inc(&s->irq_count) + 1;
    if (n <= AGFX_LOG_INITIAL_COUNT || (n % AGFX_LOG_INTERVAL) == 0) {
        if (gate == PVG_IRQ_OPEN && intx) {
            /* mapper_reasserts (B''): the reasserts made for an unread mapper completion, a subset of reasserts;
             * appended last (scripts/stand/intx-watch RAISE_RE matches the prefix) */
            pvg_log(s, "[uniq-vgpu-ml] raise_irq #%lu: intx asserts=%" PRIu64 " reasserts=%" PRIu64
                    " held=%" PRIu64 " suppressed=%" PRIu64 " mapper_reasserts=%" PRIu64
                    " mapper_partial_reads=%" PRIu64 " mapper_refused_reads=%" PRIu64
                    " mapper_raise_ring_unchanged=%" PRIu64 " redrives=%" PRIu64 " timed_redrives=%" PRIu64 "\n",
                    (unsigned long)n, intx_state.asserts, intx_state.reasserts, intx_state.held, intx_state.suppressed,
                    mapper_reasserts, mapper_partial_reads, mapper_refused_reads, mapper_raise_ring_unchanged,
                    intx_state.redrives, intx_state.timed_redrives);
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

/* QMetal raises the one shared INTx line through two distinct callbacks (qmetal_unified.h qmu_extended_callbacks):
 * .raise_irq for the GPU and .iosfc_raise_irq for the IOSurface mapper (apple-gfx-pci.m fans the single line out to
 * both stock drivers).  Attributing the raise to its sub-line keeps a mapper completion from re-asserting a
 * serviced GPU interrupt and keeps a first-frame mapper completion from being dropped (pvg-intx.h). */
static void pvg_raise_irq(void *ctx, uint32_t vector)
{
    pvg_raise_irq_cause(ctx, vector, true);    /* GPU cause */
}

static void pvg_raise_irq_mapper(void *ctx, uint32_t vector)
{
    pvg_raise_irq_cause(ctx, vector, false);   /* IOSurface mapper cause */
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
    bool fail_due = false;
    PvgIntxFail fail;

    pthread_mutex_lock(&s->irq_lock);
    if (s->irq_gate == PVG_IRQ_HELD) {
        bool intx, pending = s->irq_pending;

        s->irq_gate = PVG_IRQ_OPEN;
        s->irq_pending = false;
        /* L93: the held raise goes through the line's release seam, which records a failed INTx trigger */
        (void)pvg_irq_line_release_pending(&s->irq_line, pending, &intx);
        fail_due = pvg_irq_line_take_fail_log(&s->irq_line, &fail);
        if (s->redrive_started) {
            pthread_cond_signal(&s->redrive_cond);   /* B: the gate is open again */
        }
    }
    pthread_mutex_unlock(&s->irq_lock);
    if (fail_due) {
        pvg_intx_fail_log(s, &fail);
    }
}

static void pvg_irq_drop(PvgState *s)
{
    pthread_mutex_lock(&s->irq_lock);
    s->irq_gate = PVG_IRQ_DROP;
    s->irq_pending = false;
    if (s->redrive_started) {
        pthread_cond_signal(&s->redrive_cond);   /* B: the re-drive worker ends */
    }
    pthread_mutex_unlock(&s->irq_lock);
}

/* D-INTX-EXTERNAL-LEVEL-OVERWRITE B (pvg-intx.h PVG_INTX_REDRIVE_PERIOD_MS): while device interrupts are open, an
 * INTx assertion that has seen no UNMASK is driven again every period, at most PVG_INTX_REDRIVE_CAP times.  It sleeps
 * until an assertion arms it (the raise, UNMASK and release paths signal redrive_cond), and it ends at
 * PVG_IRQ_DROP.  Started only for irq= intx|auto; irq=msi has no such worker. */
static void pvg_cond_timedwait_ms(pthread_cond_t *cond, pthread_mutex_t *lock, int64_t ms);

static void *pvg_intx_redrive_thread(void *opaque)
{
    PvgState *s = opaque;

    pthread_mutex_lock(&s->irq_lock);
    while (s->irq_gate != PVG_IRQ_DROP) {
        int64_t wait = -1;
        bool fail_due = false;
        PvgIntxFail fail;

        if (s->irq_gate == PVG_IRQ_OPEN) {
            uint64_t now_ms = (uint64_t)(pvg_now_us() / 1000);

            (void)pvg_irq_line_redrive_tick(&s->irq_line, now_ms);
            fail_due = pvg_irq_line_take_fail_log(&s->irq_line, &fail);
            wait = pvg_irq_line_redrive_wait_ms(&s->irq_line, now_ms);
        }
        if (fail_due) {
            pthread_mutex_unlock(&s->irq_lock);
            pvg_intx_fail_log(s, &fail);
            pthread_mutex_lock(&s->irq_lock);
            continue;
        }
        if (wait < 0) {
            pthread_cond_wait(&s->redrive_cond, &s->irq_lock);
        } else if (wait > 0) {
            pvg_cond_timedwait_ms(&s->redrive_cond, &s->irq_lock, wait);
        }
    }
    pthread_mutex_unlock(&s->irq_lock);
    return NULL;
}

/* =========================================================== scanout
 * The fork copied each completed frame into the QEMU console surface. Here
 * QMetal reads the CURRENT target straight into one of three memfd buffers.
 * A buffer is never written while it is the published front or one of the
 * two the host fetched last through get_scanout() (KMS-ZC-FLIP-01: a zero-copy
 * monitor scans the older one until the page flip to the newer one completed,
 * and the host fetches no further slot before that; QDP_F_SCANOUT_RETAIN2), so
 * the host never sees a half-written frame.  When all three are taken that
 * way, the completed frame (or a mode's black surface) waits in a private
 * staging copy and is published when the host's next fetch frees a buffer
 * (reference apple-gfx.m apple_gfx_render_frame_completed_bh /
 * apple_gfx_fb_update_display: a completed frame of the current mode always
 * reaches the surface; only its presentation waits for the consumer). */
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

/* KMS-ZC-CACHE-01 R2 (lane L123, apple-virgl analysis/20261207-L123-VM104-COMPRESSOR-PANIC.md section 10).  The plugin
 * writes a frame into a scanout slot with the CPU (QMetal's copy into the slot, the owed copy, a mode's black fill)
 * through its cacheable MAP_SHARED mapping of the memfd, and a zero-copy monitor (qdev-host kms-sink) scans the slot
 * through its own udmabuf import of the same pages.  The dma-buf rule for CPU access (Linux uapi DMA_BUF_IOCTL_SYNC;
 * Documentation/driver-api/dma-buf.rst "CPU Access to DMA Buffer Objects"): SYNC_START before the first CPU access,
 * SYNC_END after the last, so the exporter makes the bytes coherent for every device that reads them.  The writer issues
 * the bracket on a udmabuf of exactly that slot's pages (one per slot: udmabuf refuses buffers above 64 MiB), START |
 * WRITE before its first byte and END | WRITE after its last, both before the slot is published (frame_ready), and the
 * host fetches only published slots.  udmabuf's end_cpu_udmabuf syncs the sg of those pages for its own device; on the
 * Snapdragon laptop's running 7.3.5-1-pve that device is neither coherent nor skip-sync, so the sync is a dc cvac
 * clean of the pages to the point of coherency, which a display engine that is not IO-coherent then reads (receipt in
 * the analysis note); on an IO-coherent system it does nothing.  Without /dev/udmabuf, or when a bracket is refused,
 * this is reported once and the write and publication go ahead as before (the previous behaviour, no new failure). */
static int pvg_scanout_slot_dmabuf(int memfd, size_t offset, size_t length)
{
    struct udmabuf_create create = { 0 };
    int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    int fd;

    if (dev < 0) {
        return -1;
    }
    create.memfd = (uint32_t)memfd;
    create.flags = UDMABUF_FLAGS_CLOEXEC;
    create.offset = offset;
    create.size = length;
    fd = ioctl(dev, UDMABUF_CREATE, &create);
    close(dev);
    return fd < 0 ? -1 : fd;
}

/* the per-slot bracket dma-bufs of a (new) generation: memfd, slot bytes per slot */
static void pvg_scanout_slot_syncs_open(PvgScanout *sc, int memfd, size_t slot)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->slot_sync_fd); i++) {
        sc->slot_sync_fd[i] = i < sc->nslots ? pvg_scanout_slot_dmabuf(memfd, (size_t)i * slot, slot) : -1;
    }
}

/* growth: the retiring generation is never written again (every write goes to the current generation) */
static void pvg_scanout_slot_syncs_close(PvgScanout *sc)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->slot_sync_fd); i++) {
        if (sc->slot_sync_fd[i] >= 0) {
            close(sc->slot_sync_fd[i]);
        }
        sc->slot_sync_fd[i] = -1;
    }
}

static int pvg_scanout_sync(int fd, uint64_t flags)
{
    struct dma_buf_sync sync = { .flags = flags };
    int r, tries = 0;

    while ((r = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync)) < 0 && (errno == EINTR || errno == EAGAIN) && ++tries < 8) {
    }
    return r;
}

/* device loop: the CPU access of slot idx begins (before its first byte).  true: the bracket is open and
 * pvg_scanout_cpu_end must close it; false: no bracket (reported once), the write goes ahead unbracketed. */
static bool pvg_scanout_cpu_begin(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;
    const int fd = idx >= 0 && (unsigned)idx < G_N_ELEMENTS(sc->slot_sync_fd) ? sc->slot_sync_fd[idx] : -1;
    const int err = fd < 0 ? ENODEV : pvg_scanout_sync(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE) < 0 ? errno : 0;

    if (err && !sc->sync_refused) {
        sc->sync_refused = true;
        pvg_log(s, "[uniq-vgpu-ml][display] scanout slot %d: no DMA_BUF_IOCTL_SYNC bracket (%s); a display that is not "
                "IO-coherent may show stale rows (reported once)\n", idx,
                fd < 0 ? "no per-slot udmabuf" : strerror(err));
    }
    return err == 0;
}

/* device loop: the CPU access of slot idx ended (after its last byte, before the slot is published) */
static void pvg_scanout_cpu_end(PvgState *s, int idx, bool begun)
{
    PvgScanout *sc = &s->scan;

    if (!begun) {
        return;
    }
    if (pvg_scanout_sync(sc->slot_sync_fd[idx], DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE) < 0 && !sc->sync_refused) {
        sc->sync_refused = true;
        pvg_log(s, "[uniq-vgpu-ml][display] scanout slot %d: DMA_BUF_SYNC_END refused (%s); a display that is not "
                "IO-coherent may show stale rows (reported once)\n", idx, strerror(errno));
    }
}

static int pvg_scanout_init(PvgState *s, size_t max_frame)
{
    PvgScanout *sc = &s->scan;
    size_t slot = (max_frame + pvg_page_size() - 1) & ~(pvg_page_size() - 1);

    pthread_mutex_init(&sc->lock, NULL);
    sc->front = -1;
    sc->held = -1;
    sc->prev_held = -1;
    sc->gen = sc->held_gen = sc->prev_held_gen = 1;
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->dest); i++) {
        sc->dest[i].state = s;   /* D-DISPD1-FINAL-RELEASE: slot i's notification context */
        sc->dest[i].idx = (int)i;
    }
    if (sem_init(&sc->final_sem, 0, 0)) {
        return -errno;
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->res_gen); i++) {
        sc->res_gen[i] = 1;      /* a reservation is of the generation current when it was made (init: the first) */
    }
    sc->dmabuf_fd = -1;
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->slot_sync_fd); i++) {
        sc->slot_sync_fd[i] = -1;
    }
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
    pvg_scanout_slot_syncs_open(sc, sc->fd, slot);   /* KMS-ZC-CACHE-01 R2 */
    return 0;
}

static void pvg_scanout_queue_owed_locked(PvgState *s);

G_STATIC_ASSERT(G_N_ELEMENTS(((PvgScanout *)0)->retired) >= PVG_SCANOUT_SLOTS + 2);
G_STATIC_ASSERT(G_N_ELEMENTS(((PvgScanout *)0)->slot_sync_fd) >= PVG_SCANOUT_SLOTS);
G_STATIC_ASSERT(G_N_ELEMENTS(((PvgScanout *)0)->res_gen) >= PVG_SCANOUT_SLOTS);
G_STATIC_ASSERT(G_N_ELEMENTS(((PvgScanout *)0)->dest) >= PVG_SCANOUT_SLOTS);

/* sc->lock held: generation g is still referred to (held, prev_held, or a reservation made in it; pvg.h) */
static bool pvg_scanout_gen_in_use_locked(const PvgScanout *sc, uint32_t g)
{
    if ((sc->held >= 0 && sc->held_gen == g) || (sc->prev_held >= 0 && sc->prev_held_gen == g)) {
        return true;
    }
    for (unsigned i = 0; i < sc->nslots; i++) {
        if ((sc->reserved & (1u << i)) && sc->res_gen[i] == g) {
            return true;
        }
    }
    return false;
}

/* sc->lock held: free every retired generation nobody uses any more (KMS-ZC-FLIP-01 r3/r4, pvg.h); the number freed.
 * A freed generation also counts as a release: what waits (owed) is queued.  No logging here (sc->lock held). */
static unsigned pvg_scanout_reap_locked(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    unsigned n = 0;

    for (unsigned i = 0; i < G_N_ELEMENTS(sc->retired); i++) {
        if (!sc->retired[i].used || pvg_scanout_gen_in_use_locked(sc, sc->retired[i].gen)) {
            continue;
        }
        munmap(sc->retired[i].map, sc->retired[i].len);
        close(sc->retired[i].fd);
        sc->retired[i].used = false;
        sc->gens_freed++;
        sc->last_freed_gen = sc->retired[i].gen;
        n++;
    }
    if (n) {
        pvg_scanout_queue_owed_locked(s);
    }
    return n;
}

/* after sc->lock is released: the receipt of generations freed meanwhile */
static void pvg_scanout_log_freed(PvgState *s, unsigned n, uint32_t last)
{
    if (n) {
        pvg_log(s, "[uniq-vgpu-ml][display] scanout generation %u freed (%u freed now)\n", last, n);
    }
}

/* sc->lock held: reservations bits are free again (their owners are done); the number of generations freed */
static unsigned pvg_scanout_release_locked(PvgState *s, uint32_t bits)
{
    PvgScanout *sc = &s->scan;
    unsigned n;

    sc->reserved &= ~bits;
    sc->returning &= ~bits;
    n = pvg_scanout_reap_locked(s);
    if (bits) {
        pvg_scanout_queue_owed_locked(s);   /* a buffer is free: what waits for one is published */
    }
    return n;
}

/* device loop: room for one frame of frame_size bytes in every buffer.  KMS-ZC-FLIP-01 r3: a larger frame gets a new
 * memfd generation; the old fd, mapping and bytes stay until the host and every destination owner let go of them
 * (QDP_F_SCANOUT_RETAIN2), see pvg.h.  A failure leaves the current generation as it was. */
static bool pvg_scanout_ensure(PvgState *s, size_t frame_size)
{
    PvgScanout *sc = &s->scan;
    size_t slot = (frame_size + pvg_page_size() - 1) & ~(pvg_page_size() - 1);
    uint8_t *map;
    int fd, r = -1;
    unsigned freed;
    uint32_t last, kept = 0;

    if (frame_size <= sc->slot_size) {
        return true;
    }
    if (sc->d1_closed && pvg_disp_d1_dest_enabled()) {
        return false;   /* D-TEARDOWN: the forget of the retiring generation cannot be made now; what waits stays owed */
    }
    pthread_mutex_lock(&sc->lock);
    freed = pvg_scanout_reap_locked(s);
    last = sc->last_freed_gen;
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->retired) && r < 0; i++) {
        if (!sc->retired[i].used) {
            r = (int)i;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    pvg_scanout_log_freed(s, freed, last);
    if (r < 0) {                         /* not reachable with retired[] >= 2 + nslots (pvg.h); kept as a refusal */
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] scanout grow: every retired generation is still in use\n");
        return false;
    }
    fd = memfd_create("uniq-vgpu-scanout", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, (off_t)(slot * sc->nslots)) < 0) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] scanout grow to %zu: %s\n",
                slot * sc->nslots, strerror(errno));
        if (fd >= 0) {
            close(fd);
        }
        return false;
    }
    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);   /* lets the host wrap it into a dma-buf (udmabuf) */
    map = mmap(NULL, slot * sc->nslots, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] scanout map: %s\n", strerror(errno));
        close(fd);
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
    sc->dmabuf_fd = pvg_disp_d1_dest_enabled() ? pvg_scanout_dmabuf(fd, slot * sc->nslots) : -1;
    pvg_scanout_slot_syncs_close(sc);           /* KMS-ZC-CACHE-01 R2: the new generation's slots get their own */
    pvg_scanout_slot_syncs_open(sc, fd, slot);
    pthread_mutex_lock(&sc->lock);
    sc->retired[r].used = true;           /* the old generation: kept while held, prev_held or a reservation uses it */
    sc->retired[r].gen = sc->gen;
    sc->retired[r].fd = sc->fd;
    sc->retired[r].map = sc->map;
    sc->retired[r].len = sc->slot_size * sc->nslots;
    for (unsigned i = 0; i < sc->nslots; i++) {
        if ((sc->reserved & (1u << i)) && sc->res_gen[i] == sc->gen) {
            kept |= 1u << i;             /* reservations of the retiring generation (for the receipt) */
        }
    }
    sc->fd = fd;
    sc->map = map;
    sc->slot_size = slot;
    sc->gen++;
    sc->front = -1;          /* a new generation: the host refetches */
    sc->front_wake = 0;      /* L178 */
    freed = pvg_scanout_reap_locked(s);
    last = sc->last_freed_gen;
    pvg_scanout_queue_owed_locked(s);
    pthread_mutex_unlock(&sc->lock);
    pvg_scanout_log_freed(s, freed, last);
    pvg_log(s, "[uniq-vgpu-ml][display] scanout buffers grown to %zu bytes (generation %u, %u retired with "
            "reservations 0x%x)\n", slot, sc->gen, sc->gen - 1, kept);
    return true;
}

/* DISP-SLEEP-HANDLER-01 (R2 audit finding 2, kept in R3): while the display sleeps, get_scanout() hands no buffer out,
 * so a front the host never fetched (host_frame_ready coalesces and can defer the fetch) is under no custody
 * (QDP_F_SCANOUT_RETAIN2 covers the fetched held / prev_held only) and is free for the next frame.  Otherwise front +
 * held + prev_held can fill all PVG_SCANOUT_SLOTS, and no disabled fetch frees one, so a frame during the sleep (kept
 * as the latest front for the wake) would never find a buffer. */
static bool pvg_scanout_front_reusable_asleep(const PvgScanout *sc)
{
    return sc->sleeping && !(sc->front == sc->held && sc->held_gen == sc->gen) &&
           !(sc->front == sc->prev_held && sc->prev_held_gen == sc->gen);
}

static bool pvg_scanout_slot_free(const PvgScanout *sc, int i)
{
    return (i != sc->front || pvg_scanout_front_reusable_asleep(sc)) && !(i == sc->held && sc->held_gen == sc->gen) &&
           !(i == sc->prev_held && sc->prev_held_gen == sc->gen) && !(sc->reserved & (1u << i));
}

/* a free buffer (not front - unless asleep and never fetched -, either of the last two fetched, or reserved), or -1
 * when none is */
static int pvg_scanout_back(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    int idx = -1;

    pthread_mutex_lock(&sc->lock);
    for (int i = 0; i < (int)sc->nslots && idx < 0; i++) {
        if (pvg_scanout_slot_free(sc, i)) {
            idx = i;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    return idx;
}

/* DISP-D1: a free buffer (not front, held or reserved) for a frame in flight, or -1.  DISP-SLEEP-HANDLER-01 R4: never the
 * front, not even the asleep, never-fetched one the staged path may reuse (pvg_scanout_front_reusable_asleep): the wake
 * presents the front at once, while QMetal's read into a destination is outstanding until the frame completes.  With no
 * other free buffer the frame stays on the staged path. */
static int pvg_scanout_reserve(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    int idx = -1;

    pthread_mutex_lock(&sc->lock);
    for (int i = 0; i < (int)sc->nslots; i++) {
        if (i != sc->front && pvg_scanout_slot_free(sc, i)) {
            sc->reserved |= 1u << i;
            sc->res_gen[i] = sc->gen;    /* r4: the reservation pins exactly this generation */
            idx = i;
            break;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    return idx;
}

/* the reservation's buffer is free now (its frame is the front, or no QMetal destination was attached) */
static void pvg_scanout_unreserve(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;

    unsigned freed;
    uint32_t last;

    pthread_mutex_lock(&sc->lock);
    freed = pvg_scanout_release_locked(s, 1u << idx);
    last = sc->last_freed_gen;
    pthread_mutex_unlock(&sc->lock);
    pvg_scanout_log_freed(s, freed, last);
}

/* KMS-ZC-FLIP-01 r3: reservation idx was made in a generation that growth has since retired */
static bool pvg_scanout_reservation_retired(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;
    bool retired;

    pthread_mutex_lock(&sc->lock);
    retired = sc->res_gen[idx] != sc->gen;
    pthread_mutex_unlock(&sc->lock);
    return retired;
}

static void pvg_loop_enqueue(PvgState *s, PvgJob *job);

static void pvg_scanout_settle_bh(void *opaque)
{
    PvgState *s = opaque;
    PvgScanout *sc = &s->scan;

    uint32_t bits, last;
    unsigned freed;
    bool emit;

    pthread_mutex_lock(&sc->lock);
    bits = sc->returning;
    freed = pvg_scanout_release_locked(s, bits);
    last = sc->last_freed_gen;
    pthread_mutex_unlock(&sc->lock);
    emit = bits && pvg_log_should_emit(&sc->settle_log_count);   /* the counter: device loop only */
    if (emit) {
        pvg_log(s, "[uniq-vgpu-ml][display] scanout destination slots 0x%x returned after their final release "
                "(#%" PRIu64 ")\n", bits, sc->settle_log_count);
    }
    pvg_scanout_log_freed(s, freed, last);
}

/* A DISP-D1 destination is returned by its frame's final release (D-DISPD1-FINAL-RELEASE; any thread): the buffer
 * becomes free on a device-loop job queued now. */
static void pvg_scanout_unreserve_after_release(PvgState *s, int idx)
{
    PvgScanout *sc = &s->scan;
    PvgJob *job = g_new0(PvgJob, 1);

    pthread_mutex_lock(&sc->lock);
    sc->returning |= 1u << idx;
    pthread_mutex_unlock(&sc->lock);
    job->fn = pvg_scanout_settle_bh;
    job->opaque = s;
    pvg_loop_enqueue(s, job);
}

/* D-DISPD1-FINAL-RELEASE: QMetal's notification of an attached frame's final release (any thread: a QMetal worker
 * after done() RETURN, the device loop's terminal release, or the render worker's unsubmitted release).  The slot,
 * held reserved (so unwritten, and its generation mapped) since the attach, returns on the device loop. */
/* QMetal's thread (or whichever drops the last reference): no lock, no allocation, no wait - an atomic bit and a
 * semaphore post (both non-blocking). */
static void pvg_scanout_destination_released(void *opaque)
{
    struct PvgDestRecord *r = opaque;
    PvgScanout *sc = &r->state->scan;

    __atomic_fetch_or(&sc->final_bits, 1u << r->idx, __ATOMIC_RELEASE);
    __atomic_fetch_add(&sc->final_posted, 1, __ATOMIC_RELEASE);
    sem_post(&sc->final_sem);
}

/* The final-release thread: hands finally released slots to the device loop (which may block: own thread). */
static void *pvg_scanout_final_thread(void *opaque)
{
    PvgState *s = opaque;
    PvgScanout *sc = &s->scan;

    for (;;) {
        uint32_t bits;

        while (sem_wait(&sc->final_sem) != 0 && errno == EINTR) {
        }
        bits = __atomic_exchange_n(&sc->final_bits, 0, __ATOMIC_ACQUIRE);
        for (unsigned i = 0; bits; i++) {
            if (bits & (1u << i)) {
                bits &= ~(1u << i);
                pvg_scanout_unreserve_after_release(s, (int)i);
            }
        }
        __atomic_fetch_add(&sc->final_handed, 1, __ATOMIC_RELEASE);   /* this post's bits are queued on the loop */
        if (__atomic_load_n(&sc->final_stop, __ATOMIC_ACQUIRE) &&
            !__atomic_load_n(&sc->final_bits, __ATOMIC_ACQUIRE)) {
            break;
        }
    }
    return NULL;
}

/* after the device loop started */
static int pvg_scanout_final_start(PvgState *s)
{
    int r = pthread_create(&s->scan.final_thread, NULL, pvg_scanout_final_thread, s);

    if (r == 0) {
        pthread_setname_np(s->scan.final_thread, "agfx-d1-final");
        s->scan.final_started = true;
    }
    return -r;
}

/* before the device loop stops: every slot already finally released is handed to the loop first (drained) */
static G_GNUC_UNUSED void pvg_scanout_final_stop(PvgState *s)
{
    if (!s->scan.final_started) {
        return;
    }
    __atomic_store_n(&s->scan.final_stop, true, __ATOMIC_RELEASE);
    sem_post(&s->scan.final_sem);
    pthread_join(s->scan.final_thread, NULL);
    s->scan.final_started = false;
}

static uint8_t *pvg_scanout_buffer(PvgState *s, int idx)
{
    return s->scan.map + (size_t)idx * s->scan.slot_size;
}

/* Publish buffer idx (or, with idx < 0, the unchanged front) as a frame.  wake (L178): PvgScanout.front_wake with idx */
static void pvg_scanout_publish(PvgState *s, int idx, uint32_t wake)
{
    PvgScanout *sc = &s->scan;
    qdp_frame_info info = { 0 };
    bool have;

    pthread_mutex_lock(&sc->lock);
    if (idx >= 0) {
        sc->owed_frame = sc->owed_mode = false;   /* a newer frame or surface of the current mode supersedes them */
        sc->owed_wait = false;
        sc->front = idx;
        sc->front_wake = wake;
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

/* DISP-SLEEP-HANDLER-01 R3, device loop (QMetal's client queue is pvg_schedule_display_completion): the PGDisplay
 * sleepHandler, which QMetal delivers as mode_change(0, 0, 0, 0) for CmdDisplaySleepState state 1
 * (-[_PGDisplayNub _sleepState:] block 0x22c75e684, arm64e 25G83), with no qmu_extended ABI change.  The reference
 * client, VZ (VirtualMachine 25C56: setSleepHandler: @0x1000fd6b6, block 0x1000fde90), forwards an empty surface, so
 * the display shows nothing.  Here the scanout reads as disabled (pvg_get_scanout) until the wake (pvg_display_wake),
 * and the unchanged front is announced so the host fetches now.  qdev-host takes enabled -> disabled as a mode change:
 * "scanout off", Display1 Disable, KMS disabled.  Frames completing meanwhile (an in-flight render, a later frame, an
 * owed delivery) are published as the front but stay dark (coordinator rule B: only the explicit wake ends a sleep).
 * The fetched buffers' custody (held / prev_held, QDP_F_SCANOUT_RETAIN2) is kept: a disabled fetch releases nothing;
 * a front never fetched is free meanwhile (pvg_scanout_front_reusable_asleep). */
static void pvg_display_sleep(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    bool already;
    int front;

    pthread_mutex_lock(&sc->lock);
    already = sc->sleeping;
    sc->sleeping = true;
    front = sc->front;
    pthread_mutex_unlock(&sc->lock);
    pvg_log(s, "[uniq-vgpu-ml] display_sleep: display 0 asleep (front %d%s): scanout disabled until the wake\n",
            front, already ? ", already asleep" : "");
    pvg_scanout_publish(s, -1, 0);
}

/* DISP-SLEEP-HANDLER-01 R3, device loop: a nonzero mode_change ends a sleep.  QMetal's wake (CmdDisplaySleepState
 * state != 1) re-sends the mode it last delivered, then signals the current frame (signalCurrentFrame ->
 * new_frame_signal).  Returns whether the display was asleep; the caller then applies the mode and announces the front,
 * which presents the latest frame kept during the sleep.  A frame-coupled mode change during the sleep (a frame of a
 * new size, format or protection) ends it too: debt D-L80-SLEEP-SIZECHANGE-WAKES (not observed: the guest stops
 * presenting after display-off). */
static bool pvg_display_wake(PvgState *s, uint32_t width, uint32_t height)
{
    PvgScanout *sc = &s->scan;
    bool was;
    int front;

    pthread_mutex_lock(&sc->lock);
    was = sc->sleeping;
    sc->sleeping = false;
    front = sc->front;
    pthread_mutex_unlock(&sc->lock);
    if (was) {
        pvg_log(s, "[uniq-vgpu-ml] display_sleep: display 0 awake (mode %ux%u, front %d): scanout enabled again\n",
                width, height, front);
    }
    return was;
}

/* DISP-SLEEP-HANDLER-01 R3: a display torn down (device reset, reload, release) or given its initial mode starts awake,
 * as a fresh session; the guest's next sleep edge puts it to sleep again. */
static void pvg_scanout_clear_sleep(PvgState *s, const char *why)
{
    bool was;

    pthread_mutex_lock(&s->scan.lock);
    was = s->scan.sleeping;
    s->scan.sleeping = false;
    pthread_mutex_unlock(&s->scan.lock);
    if (was) {
        pvg_log(s, "[uniq-vgpu-ml] display_sleep: display 0 awake (%s)\n", why);
    }
}

/* KMS-ZC-FLIP-01, device loop: publish what is owed (pvg.h PvgScanout.owed*) if a buffer is free now; otherwise
 * leave owed_wait set (atomically with the search, so a fetch that frees one cannot be missed). */
static void pvg_scanout_deliver_owed(PvgState *s)
{
    PvgScanout *sc = &s->scan;
    int idx = -1;

    if (sc->owed_frame && (sc->owed_w != s->fb_width || sc->owed_h != s->fb_height ||
                           sc->owed_stride != s->fb_stride)) {
        sc->owed_frame = false;           /* a mode change since: its own surface supersedes the frame */
    }
    if (!sc->owed_frame && !sc->owed_mode) {
        return;
    }
    /* r4/r5: an owed mode may need a larger backing first.  r5: the wait is armed under sc->lock BEFORE the
     * allocation (pvg_scanout_ensure drops the lock around it), so a release that races a failed allocation (a host
     * fetch) queues the retry; a failure leaves it armed for the next release path; success re-decides it below. */
    if (sc->owed_mode && (size_t)s->fb_height * s->fb_stride > sc->slot_size) {
        pthread_mutex_lock(&sc->lock);
        sc->owed_wait = true;
        pthread_mutex_unlock(&sc->lock);
        if (!pvg_scanout_ensure(s, (size_t)s->fb_height * s->fb_stride)) {
            return;
        }
    }
    pthread_mutex_lock(&sc->lock);
    for (int i = 0; i < (int)sc->nslots && idx < 0; i++) {
        if (pvg_scanout_slot_free(sc, i)) {
            idx = i;
        }
    }
    sc->owed_wait = idx < 0;
    pthread_mutex_unlock(&sc->lock);
    if (idx < 0) {
        return;
    }
    const bool begun = pvg_scanout_cpu_begin(s, idx);   /* KMS-ZC-CACHE-01 R2: before the first byte */
    if (sc->owed_frame) {
        memcpy(pvg_scanout_buffer(s, idx), sc->owed, (size_t)sc->owed_h * sc->owed_stride);
    } else {
        memset(pvg_scanout_buffer(s, idx), 0, (size_t)s->fb_height * s->fb_stride);
    }
    pvg_scanout_cpu_end(s, idx, begun);                 /* after the last byte, before the publication */
    pvg_scanout_publish(s, idx, sc->owed_frame ? sc->owed_wake : 0);   /* clears owed_frame / owed_mode */
}

static void pvg_scanout_owed_bh(void *opaque)
{
    pvg_scanout_deliver_owed(opaque);
}

/* D-TEARDOWN (consultation 184735Z item 3; QMetal qmu_owned_display_frame.h: the caller proves its destination calls
 * have returned before the context and its destination cache are destroyed).  Around a Session destroy (reload) or a
 * QMetal device reset (which may replace the Vulkan context) the plugin makes no DISP-D1 destination call.  Every
 * attach and every forget runs on the device loop, and not every loop job holds Session work (the owed delivery, whose
 * grow forgets the retiring generation, holds none), so the close is a device-loop job: once it returned, no attach or
 * forget is in progress, and until the reopen attach is refused (the copy path) and a grow waits (its forget cannot be
 * made; the owed mode stays armed and nothing is retired or unmapped).  The reopen retries what waits; after a destroy
 * the Session is gone (qmu_dev NULL: a grow then needs no forget, the context freed its imports). */
static void pvg_scanout_d1_close_call(void *opaque)
{
    ((PvgState *)opaque)->scan.d1_closed = true;
}

static void pvg_scanout_d1_open_call(void *opaque)
{
    PvgState *s = opaque;

    s->scan.d1_closed = false;
    pvg_scanout_deliver_owed(s);
}

/* from a non-loop thread, around the destroy or reset (the loop runs: started in pvg_setup).  DISP-D1 off (the
 * default): no destination call is ever made, and nothing changes. */
static void pvg_scanout_d1_close(PvgState *s)
{
    if (s->loop_started && pvg_disp_d1_dest_enabled()) {
        pvg_loop_run_sync(s, pvg_scanout_d1_close_call, s);
    }
}

static void pvg_scanout_d1_open(PvgState *s)
{
    if (s->loop_started && pvg_disp_d1_dest_enabled()) {
        pvg_loop_run_sync(s, pvg_scanout_d1_open_call, s);
    }
}

/* host main loop (get_scanout), sc->lock held: a buffer was freed while a delivery waits for one.  A plain device-loop
 * job (no Session work: the delivery only copies bytes and calls frame_ready). */
static void pvg_scanout_queue_owed_locked(PvgState *s)
{
    PvgJob *job;

    if (!s->scan.owed_wait) {
        return;
    }
    s->scan.owed_wait = false;
    job = g_new0(PvgJob, 1);
    job->fn = pvg_scanout_owed_bh;
    job->opaque = s;
    pvg_loop_enqueue(s, job);
}

/* device loop: the staging copy for a completed frame that finds no free buffer (never scanned out by the host) */
static uint8_t *pvg_scanout_staging(PvgState *s, size_t size)
{
    PvgScanout *sc = &s->scan;

    if (sc->owed_cap < size) {
        g_free(sc->owed);
        sc->owed = g_malloc(size);
        sc->owed_cap = size;
    }
    return sc->owed;
}

/* device loop: the frame now in the staging copy is owed; publish it at once if a buffer freed meanwhile */
static void pvg_scanout_owe_frame(PvgState *s, uint32_t width, uint32_t height, uint32_t stride)
{
    PvgScanout *sc = &s->scan;

    sc->owed_frame = true;
    sc->owed_mode = false;                /* the frame is of the current mode: it supersedes the black surface */
    sc->owed_w = width;
    sc->owed_h = height;
    sc->owed_stride = stride;
    pvg_scanout_deliver_owed(s);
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
    if (replace || s->scan.owed_mode) {   /* r4: an owed mode is retried even by a same-size callback */
        /* r5: the new surface is owed from the start (published below if its backing and a buffer are there; the
         * delivery arms the retry before any allocation, see pvg_scanout_deliver_owed) */
        pthread_mutex_lock(&s->scan.lock);
        if (replace) {
            s->scan.owed_frame = false;   /* a frame of the old geometry is superseded by this surface */
        }
        s->scan.owed_mode = true;
        pthread_mutex_unlock(&s->scan.lock);
        pvg_scanout_deliver_owed(s);      /* black surface into a free buffer, or owed until one is free */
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
    uint32_t port;            /* L118 U6b-1: the display port it was prepared for (0: port 0's chain) */
    uint32_t done_port;       /* the port QMetal's done_port named (slots only) */
    int64_t kick_us;          /* L177 SLOT-FRAME-STATS: the slot job's kick (g_get_monotonic_time); 0: not timed */
    uint32_t wake;            /* L178 OUTPUT-ON-DEMAND: PvgScanout.wakes when the copy began (port 0); 0: not known */
} PvgFrameJob;

struct PvgRenderJob {
    PvgRenderJob *next;
    PvgState *state;
    PvgHostWork owner;
    qmu_owned_display_frame *prepared_frame;
    /* completion envelope and its work, owned before native prepare */
    PvgJob *completion;
    uint32_t port;            /* L118 U6b-1: 0, or the slot whose frame this is */
    int64_t kick_us;          /* L177 SLOT-FRAME-STATS: a slot job's kick, for its pvg_slot_frame_failed */
};

static void pvg_frame_completed_bh(void *opaque);
static void pvg_frame_completed(void *ctx, int frame_expected);
static void pvg_slot_frame_failed(PvgState *s, uint32_t port, int64_t kick_us);   /* L118 U6b-1, the slots' frames */

static void pvg_free_frame_job(PvgFrameJob *job)
{
    if (job) {
        job->dest_slot1 = 0;   /* D-DISPD1-FINAL-RELEASE: QMetal's final-release notification returns the slot */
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
    if (job->port) {
        pvg_slot_frame_failed(s, job->port, job->kick_us);   /* L118 U6b-1: a slot's frame; port 0's chain untouched */
        return;
    }
    pvg_frame_completed(s, 0);
}

/* D-L165-DISPATCH-ENVELOPE (audit decision 20261219T231809Z, the render worker): a prepared frame dequeued while the
 * device is unavailable is not encoded.  It is definitely unsubmitted (QMetal include/qmu/qmu_owned_display_frame.h:
 * a prepared frame owes a native callback only after a positive encode), so its prepared reference is released here
 * and no done will come; its completion envelope, preowned at the kick with its host work retained, goes to the device
 * loop as that frame's no-pixel terminal (no terminal reference, frame_expected 0), where the frame's accounting
 * lives: port 0's pvg_frame_completed_bh takes it off pending_frames and releases a frame chained behind it, a slot's
 * pvg_slot_frame_completed_bh clears busy and releases its again.  The same accounting as an encode that returns
 * nonpositive (pvg_render_submit_call), without a new host work: the render worker is outside any Session scope here.
 * Then pvg_render_job_destroy releases the job's own host work. */
static void pvg_render_job_refused(PvgState *s, PvgRenderJob *job)
{
    PvgJob *completion = job->completion;

    g_assert(completion && !completion->terminal_frame && !completion->discard);
    qmu_owned_display_frame_release(job->prepared_frame);
    job->prepared_frame = NULL;
    job->completion = NULL;
    pvg_loop_enqueue(s, completion);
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
        /* the dispatch envelope: refused before any Session call (pvg_render_job_refused) */
        if (pvg_ingress_refused(s, PVG_INGRESS_RENDER)) {
            pvg_render_job_refused(s, job);
        } else {
            pvg_host_work_invoke(&job->owner, pvg_render_submit_call, job);
        }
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

    PvgDestRelease release;

    /* D-DISPD1-FINAL-RELEASE: attached bytes are QMetal's until the frame's final release, which may come on a
     * QMetal thread after its done() returned; only the notifying attach tells the plugin when that is. */
    if (!pvg_disp_d1_dest_enabled() || !pvg_qvt->display_frame_attach_destination_notify || s->scan.d1_closed ||
        !prepared || !s->fb_width || !s->fb_height || s->fb_stride != s->fb_width * 4u) {
        return;
    }
    frame_size = (size_t)s->fb_height * s->fb_stride;
    if (!pvg_scanout_ensure(s, frame_size) || (idx = pvg_scanout_reserve(s)) < 0) {
        return;
    }
    release = (PvgDestRelease){ .size = sizeof(release), .released = pvg_scanout_destination_released,
                                .context = &s->scan.dest[idx] };   /* pre-allocated: the callback allocates nothing */
    if (pvg_qvt->display_frame_attach_destination_notify(prepared, pvg_scanout_buffer(s, idx), s->scan.slot_size,
            s->fb_stride, s->scan.dmabuf_fd, (uint64_t)idx * s->scan.slot_size, &release) == 1) {
        frame->dest_slot1 = idx + 1;   /* QMetal's final release of this frame notifies exactly once */
        if (pvg_log_should_emit(&s->scan.attach_log_count)) {   /* device loop only */
            pvg_log(s, "[uniq-vgpu-ml][display] DISP-D1 destination attached: slot %d generation %u (#%" PRIu64 ")\n",
                    idx, s->scan.gen, s->scan.attach_log_count);
        }
    } else {
        pvg_scanout_unreserve(s, idx);    /* not attached (refused or error): never notified */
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
    pthread_mutex_lock(&s->scan.lock);         /* L178: before the prepare: the picture is chosen after this */
    frame->wake = s->scan.begun_wake = s->scan.wakes;
    pthread_mutex_unlock(&s->scan.lock);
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
    /* KMS-ZC-FLIP-01 r3: its destination is in a retired generation (the backing grew meanwhile): a mode change too */
    if (job->dest_slot1 && pvg_scanout_reservation_retired(s, job->dest_slot1 - 1)) {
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
        /* KMS-ZC-CACHE-01 R2: QMetal's read writes the slot with the CPU (copy_rows; with a DISP-D1 destination it
         * normally copies nothing, and the bracket then covers no CPU byte) */
        const bool begun = idx >= 0 && pvg_scanout_cpu_begin(s, idx);
        /* returns only after a real read, or a nil-receiver no-op; with every buffer taken, into the staging copy */
        (void)qmu_display_copy_selected_current_target(job->terminal_frame,
            s->display_target, idx >= 0 ? pvg_scanout_buffer(s, idx) : pvg_scanout_staging(s, frame_size),
            width, height, stride, &actual_read);
        pvg_scanout_cpu_end(s, idx, begun);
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
        uint8_t *dst = idx >= 0 ? pvg_scanout_buffer(s, idx) :
                       pvg_scanout_staging(s, (size_t)height * s->fb_stride);
        const bool begun = idx >= 0 && pvg_scanout_cpu_begin(s, idx);   /* KMS-ZC-CACHE-01 R2 (a slot, not staging) */
        /* rows of the payload's stride into the scanout's stride */
        for (uint32_t y = 0; y < height; y++) {
            memcpy(dst + (size_t)y * s->fb_stride, job->pixels + (size_t)y * stride, (size_t)width * 4);
        }
        pvg_scanout_cpu_end(s, idx, begun);
        stride = s->fb_stride;
    }
    if (idx < 0 && copy_pixels) {
        s->scan.owed_wake = job->wake;
        pvg_scanout_owe_frame(s, width, height, stride);   /* KMS-ZC-FLIP-01: published when a buffer is free */
    } else {
        /* nil read: the displayed bytes stay as they are (fork: console bytes) */
        pvg_scanout_publish(s, copy_pixels ? idx : -1, job->wake);
    }
    /* D-DISPD1-FINAL-RELEASE: a DISP-D1 destination stays reserved (unwritten, its generation mapped) whether it
     * is now the front or was dropped; only the frame's final release returns it (pvg_scanout_destination_released). */
    job->dest_slot1 = 0;

    s->frame_count++;
    pc = pvg_atomic_fetch_inc(&s->present_count) + 1;
    if (s->scan.owed_frame) {             /* KMS-ZC-FLIP-01: this frame waits in the staging copy */
        pvg_frame_diagnostics(s, s->scan.owed, width, height, stride, pc);
    } else if (s->scan.front >= 0) {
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
    if (job->chain_needed && pvg_ingress_refused(s, PVG_INGRESS_RENDER)) {
        /* D-L165-AUTONOMOUS-WORK: an unavailable device starts no next frame; the chained frame's host work (retained
         * before the transition) is released and the frame is no longer pending */
        if (s->deferred_frame_owner.state) {
            PvgHostWork owner = s->deferred_frame_owner;

            memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
            pvg_host_work_unref(&owner);
        }
        if (pvg_atomic_read(&s->pending_frames) > 0) {
            __atomic_sub_fetch(&s->pending_frames, 1, __ATOMIC_SEQ_CST);
        }
    } else if (job->chain_needed && s->qmu_dev) {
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
static void pvg_start_display_frame(PvgState *s)
{
    struct qmu_vulkan_ctx *vk;
    int pending;

    /* D-L165-DISPATCH-ENVELOPE: a start job; one dequeued while the device is unavailable is refused at its dispatch
     * (pvg_loop_thread) and never reaches this function */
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

/* a start job: the guest signalled a new frame of port 0.  L178 OUTPUT-ON-DEMAND: with nobody to take its picture it is
 * left there.  The signal is acknowledged already (pvg_new_frame_signal) and the guest's own completions do not pass
 * here, so nothing of the guest's waits for the picture; a copy under way ends as usual. */
static void pvg_new_frame_handler_bh(void *opaque)
{
    PvgState *s = opaque;
    bool skip;

    pthread_mutex_lock(&s->scan.lock);
    skip = s->scan.unwatched;
    s->scan.output_skipped += skip;
    pthread_mutex_unlock(&s->scan.lock);
    if (!skip) {
        pvg_start_display_frame(s);
    }
}

/* L178 OUTPUT-ON-DEMAND, a start job too (pvg_output_wanted): the host waits for a picture copied after somebody came:
 * the guest's current frame again, unless a copy that began late enough is under way (behind an older one it is chained
 * like any new frame) */
static void pvg_output_fresh_bh(void *opaque)
{
    PvgState *s = opaque;
    PvgScanout *sc = &s->scan;
    const bool under_way = pvg_atomic_read(&s->pending_frames) == 1;
    bool start;

    pthread_mutex_lock(&sc->lock);
    start = !sc->unwatched && sc->front_wake != sc->wakes && !(under_way && sc->begun_wake == sc->wakes);
    pthread_mutex_unlock(&sc->lock);
    if (start) {
        pvg_start_display_frame(s);
    }
}

/* D-L165-DISPATCH-ENVELOPE (audit decision 20261219T231809Z, the frame signals): acknowledge to QMetal the signal this
 * new_frame_signal callback delivers.  Where and when (QMetal main ea8209d40): include/qmu/qmetal_unified.h:401-406,
 * qmu_vk_consume_current_frame_signal from new_frame_signal is "the required recursive-lock signal acknowledgement and
 * must finish before the callback returns" (it is the one QMetal display call a display callback may make
 * synchronously); src/unified/qmu_vulkan.cpp qmu_vk_signal_current_frame (63749) merges each later signal of a source
 * still pending in the same delivery epoch into a re-signal, with no callback, and qmu_vk_consume_current_frame_signal
 * (63887) clears it or delivers that re-signal once.  So it is made in every delivery, refused or not, after the
 * availability check and before the callback returns: a refused delivery that skipped it would leave that source of
 * the Session silent for the rest of its delivery epoch (for a successor between its worker restart and RELOAD OK,
 * still refused, after RELOAD OK too).  It takes no host work and starts nothing of the plugin's.  The context comes
 * from the accessor qmu_session_get_vulkan (qmu_session.cpp:9804-9808: returns the Session's context, no admission,
 * lock or state); a copy kept by the plugin could name a context a QMetal reset replaced (H-DEVLOST-B,
 * qmu_session.cpp:36107-36148). */
static void pvg_frame_signal_ack(PvgState *s)
{
    struct qmu_vulkan_ctx *vk = s->qmu_dev ? qmu_session_get_vulkan(s->qmu_dev) : NULL;

    if (vk) {
        qmu_vk_consume_current_frame_signal(vk);
    }
}

/* fork qemu_new_frame_signal: PGDisplay newFrameEventHandler analogue */
static void pvg_new_frame_signal(void *ctx)
{
    PvgState *s = ctx;
    bool refused;

    if (!s) {
        return;
    }
    /* D-L165-AUTONOMOUS-WORK, D-L165-DISPATCH-ENVELOPE: the availability check comes before any Session call; the
     * signal is acknowledged either way (pvg_frame_signal_ack); an unavailable device queues no handler and retains no
     * host work */
    refused = pvg_ingress_refused(s, PVG_INGRESS_FRAME_SIGNAL);
    pvg_frame_signal_ack(s);
    if (refused) {
        return;
    }
    if (pvg_log_should_emit(&s->new_frame_signal_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] new_frame_signal: enqueue pending_frames=%d mmio_wait=%d\n",
                pvg_atomic_read(&s->pending_frames), 0);
    }
    pvg_schedule_start_bh(s, PVG_INGRESS_FRAME_SIGNAL, pvg_new_frame_handler_bh, s, pvg_start_discard_none);
}

/* in the Session's host work (pvg_output_wanted) */
static void pvg_output_fresh_call(void *opaque)
{
    pvg_schedule_start_bh(opaque, PVG_INGRESS_FRAME_SIGNAL, pvg_output_fresh_bh, opaque, pvg_start_discard_none);
}

/* qdp v8 output_wanted (qdp.h), host main loop: port 0 only; a slot's frames are always copied (pvg_slot_kick).  The
 * plugin's own frame diagnostics (pvg_frame_diagnostics) read every picture: with one of them set all are copied. */
static bool pvg_output_stopped(const PvgState *s)
{
    return !s->qmu_dev || s->retired || __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE);
}

static int pvg_output_wanted(void *priv, uint32_t port, bool wanted)
{
    PvgState *s = priv;
    PvgScanout *sc = &s->scan;
    const char *dir = getenv("AGFX_FRAME_CAPTURE_DIR_ALL");
    PvgHostWork owner;
    uint64_t skipped;
    bool changed, copied, enabled;

    if (port != 0) {
        return -ENOTSUP;
    }
    if (getenv("AGFX_FRAME_CONTENT") || (dir && dir[0])) {
        return QDP_OUTPUT_ALWAYS;
    }
    pthread_mutex_lock(&sc->lock);
    changed = sc->unwatched == wanted;
    sc->unwatched = !wanted;
    sc->wakes += changed && wanted;
    copied = sc->front >= 0 && sc->front_wake == sc->wakes;
    enabled = sc->width && sc->height && !sc->sleeping;
    skipped = sc->output_skipped;
    pthread_mutex_unlock(&sc->lock);
    if (changed && pvg_log_should_emit(&sc->output_log_count)) {
        pvg_log(s, "[uniq-vgpu-ml] output_wanted: port 0 %s (%" PRIu64 " frame(s) not copied so far)\n",
                wanted ? "taken" : "taken by nobody", skipped);
    }
    if (!wanted) return QDP_OUTPUT_NOT_YET;
    /* (no refusal is counted: the host asks, it does not enter the Session) */
    if (pvg_output_stopped(s)) return -ESHUTDOWN;
    if (copied) return enabled ? QDP_OUTPUT_FRESH : QDP_OUTPUT_NOT_YET;
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        return -ESHUTDOWN;
    }
    pvg_host_work_invoke(&owner, pvg_output_fresh_call, s);
    pvg_host_work_unref(&owner);
    return QDP_OUTPUT_NOT_YET;
}

/* fork qemu_schedule_display_completion: the serial PGDisplay queue; each
 * item runs as its own device-loop job, in order. */
static void pvg_schedule_display_completion(void *ctx, void (*fn)(void *), void *comp_ctx)
{
    PvgState *s = ctx;
    PvgJob *job;
    uint64_t n;

    if (!s || !fn) {
        return;
    }
    job = g_new0(PvgJob, 1);
    job->owner = pvg_host_work_ref(s, false);
    job->fn = fn;
    job->opaque = comp_ctx;
    /* D-VM103-COMPLETION-LOG-RATE: one completion per guest frame - the hot-path rate rule (as raise_irq) */
    n = pvg_atomic_fetch_inc(&s->display_completion_count) + 1;
    if (n <= AGFX_LOG_INITIAL_COUNT || (n % AGFX_LOG_INTERVAL) == 0) {
        pvg_log(s, "[uniq-vgpu-ml] schedule_display_completion: enqueue mmio_wait=%d count=%" PRIu64 "\n", 0, n);
    }
    pvg_loop_enqueue(s, job);
}

static void pvg_mode_change(void *ctx, uint32_t width, uint32_t height,
                            uint32_t iosurface_pixel_format,
                            uint64_t protection_requirements)
{
    PvgState *s = ctx;
    bool woke;

    if (!s) {
        return;
    }
    /* DISP-SLEEP-HANDLER-01 R3: the zero-size mode is QMetal's sleepHandler ("no surface") */
    if (width == 0 && height == 0) {
        pvg_display_sleep(s);
        return;
    }
    if (width == 0 || height == 0) {
        return;
    }
    woke = pvg_display_wake(s, width, height);   /* a nonzero mode: the surface again */
    pvg_apply_mode_change(s, width, height, iosurface_pixel_format,
                          protection_requirements);
    if (woke) {
        pvg_scanout_publish(s, -1, 0);   /* present the latest front kept during the sleep */
    }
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

static void pvg_present_cancel_locked(PvgState *s)
{
    s->present_timer_active = false;
    s->present_next_fire_us = 0;
    if (s->present_source_pending) {
        s->present_source_pending = false;
        pvg_host_work_unref(&s->present_source_owner);
    }
}

static void pvg_present_merge_source_locked(PvgState *s, bool root)
{
    /* D-L165-AUTONOMOUS-WORK: the timer's expiry (root) and a SCHEDULE's re-merge (child) take no Session work for an
     * unavailable device: refused before the acquisition, and the timer stops (a source merged before the transition
     * is released).  A recovery restarts the present worker with no timer (pvg_restart_workers_ex). */
    if (pvg_ingress_refused(s, PVG_INGRESS_PRESENT_TICK)) {
        pvg_present_cancel_locked(s);
        return;
    }
    if (!s->present_source_pending) {
        s->present_source_owner = pvg_host_work_ref(s, root);
        s->present_source_pending = true;
        pthread_cond_signal(&s->present_cond);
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
    /* D-L165-UNAVAILABLE-HOST-INGRESS: the timer the Session asked for does not tick a Session that refused a reset or
     * was partly set up; a recovery restarts the workers (no bootstrap) */
    if (pvg_ingress_refused(s, PVG_INGRESS_PRESENT_TICK)) {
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
            /* the serial queue alone mutates the timer/source state; D-L165-AUTONOMOUS-WORK: a command accepted before
             * the device became unavailable is released, not run (a SCHEDULE would arm a timer whose tick is refused) */
            if (!pvg_ingress_refused(s, PVG_INGRESS_PRESENT_TICK)) {
                pvg_host_work_invoke(&cmd->owner, pvg_present_command_call, &call);
            }
            pvg_host_work_unref(&cmd->owner);
            g_free(cmd);
            continue;
        }
        if (s->present_source_pending) {
            PvgHostWork owner = s->present_source_owner;

            /* D-L165-AUTONOMOUS-WORK: a source merged before the device became unavailable is released, not run; the
             * timer stops */
            if (pvg_ingress_refused(s, PVG_INGRESS_PRESENT_TICK)) {
                pvg_present_cancel_locked(s);
                continue;
            }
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
    uint32_t port;               /* L152: the display port (0: the legacy job) */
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

/* the glyph's packed ARGB copy (g_free) */
static uint32_t *pvg_cursor_glyph_argb(const PvgCursorGlyphJob *job)
{
    uint32_t *data = g_new(uint32_t, (size_t)job->width * job->height);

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
    return data;
}

/* D-L165-DISPATCH-ENVELOPE: a cursor job is a start job (it reads the Session's cursor position); refused at its
 * dispatch, its copy is freed and the cursor stays as it was */
static void pvg_cursor_glyph_job_free(void *opaque)
{
    PvgCursorGlyphJob *job = opaque;

    g_free(job->pixels);
    g_free(job);
}

static void pvg_cursor_glyph_bh(void *opaque)
{
    PvgCursorGlyphJob *job = opaque;
    PvgState *s = job->state;
    uint32_t *data;

    data = pvg_cursor_glyph_argb(job);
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

    /* D-L165-AUTONOMOUS-WORK (the cursor callbacks): an unavailable device queues no cursor job */
    if (!s || !pixels || mapped_length == 0 || pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {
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
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_cursor_glyph_bh, job, pvg_cursor_glyph_job_free);
}

static void pvg_cursor_show(void *ctx, uint32_t display_id, int visible)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (!s || pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {
        return;
    }
    /* publish before scheduling: a pending update reads the current flag */
    pvg_atomic_set(&s->cursor_show, visible != 0);
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = display_id;
    job->visible = visible != 0;
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_cursor_show_bh, job, g_free);
}

static void pvg_cursor_move(void *ctx, uint32_t display_id)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (!s || pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {
        return;
    }
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = display_id;
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_cursor_move_bh, job, g_free);
}

/* ---- L152 DISP-SLOT-CURSOR-01: QMetal's per-port cursor callbacks (qmu_display_port_callbacks cursor_glyph,
 * cursor_move, cursor_show; registered by pvg_display_callbacks).  Reference (apple-virgl
 * analysis/20261219-L152-HDMI-TV-CURSOR-PRESENT-FIX-CANDIDATE.md section 2): the guest's cursor glyph
 * (APVCmdDisplayCursorGlyph display_index), visibility and position (the port's shared state +0xe00, its 0x1220
 * doorbell) are per display port, and each port's own client handles them (-[_PGDisplayNub doorbell]).  QMetal
 * (qmetal_unified.h DISP-PORT-FRAMES-01): a member set in the record receives every port's event, port 0's included,
 * and the legacy member none; the legacy display_id is the port on every physical display FIFO.  So port 0 goes to
 * the unchanged handlers above with display_id 0, and a slot k >= 1 to its own cursor plane (s->slot_cursor[k]),
 * announced with the host's qdp v6 cursor_changed_port(k) and read with get_cursor_port(k).  Device loop, as port 0's. */
static bool pvg_slot_port_ok(const PvgState *s, uint32_t port);
static bool pvg_slot_cursor_port_ok(const PvgState *s, uint32_t port)
{
    return pvg_slot_port_ok(s, port) && s->slot_cursors;
}

static void pvg_slot_cursor_announce(PvgState *s, uint32_t port)
{
    if (pvg_host_open(s) && QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(s->host_ops)) {
        s->host_ops->cursor_changed_port(s->host_ops->host, port);
    }
}

/* port k's pointer position (QMetal's mirror of the port's +0xe00, committed by its doorbell) and visibility */
static void pvg_slot_update_cursor(PvgState *s, uint32_t port)
{
    PvgCursor *c = &s->slot_cursor[port];
    uint32_t packed = 0xffffffffu;
    bool have = s->qmu_dev && qmu_get_display_cursor_position(s->qmu_dev, port, &packed) == QMU_OK;

    pthread_mutex_lock(&c->lock);
    if (have) {
        c->x = (int16_t)(packed & 0xffffu);
        c->y = (int16_t)((packed >> 16) & 0xffffu);
    }
    c->visible = pvg_atomic_read(&s->slot_cursor_show[port]) != 0;
    pthread_mutex_unlock(&c->lock);
    pvg_slot_cursor_announce(s, port);
}

static void pvg_slot_cursor_glyph_bh(void *opaque)
{
    PvgCursorGlyphJob *job = opaque;
    PvgState *s = job->state;
    const uint32_t port = job->port;

    if (pvg_slot_cursor_port_ok(s, port)) {
        PvgCursor *c = &s->slot_cursor[port];
        uint32_t *data = pvg_cursor_glyph_argb(job);

        pvg_log(s, "[uniq-vgpu-ml] cursor_glyph: port=%u %ux%u stride=%" PRIu64 " hot=%u,%u sum=0x%08x\n", port,
                job->width, job->height, job->stride, job->hot_x, job->hot_y, job->sum);
        pthread_mutex_lock(&c->lock);
        g_free(c->data);
        c->data = data;
        c->width = job->width;
        c->height = job->height;
        c->hot_x = job->hot_x;
        c->hot_y = job->hot_y;
        c->defined = true;
        c->serial++;
        pthread_mutex_unlock(&c->lock);
        pvg_slot_update_cursor(s, port);
    }
    g_free(job->pixels);
    g_free(job);
}

static void pvg_slot_cursor_show_bh(void *opaque)
{
    PvgCursorJob *job = opaque;
    PvgState *s = job->state;

    if (pvg_slot_cursor_port_ok(s, job->display_id)) {
        pvg_log(s, "[uniq-vgpu-ml] cursor_show: port=%u visible=%d\n", job->display_id, job->visible ? 1 : 0);
        pvg_slot_update_cursor(s, job->display_id);
    }
    g_free(job);
}

static void pvg_slot_cursor_move_bh(void *opaque)
{
    PvgCursorJob *job = opaque;
    PvgState *s = job->state;
    const uint32_t port = job->display_id;

    if (pvg_slot_cursor_port_ok(s, port)) {
        if (pvg_log_should_emit(&s->slot_cursor_moves[port])) {   /* moves follow the pointer: counted, logged sparsely */
            pvg_log(s, "[uniq-vgpu-ml] cursor_move: port=%u moves=%" PRIu64 "\n", port, s->slot_cursor_moves[port]);
        }
        pvg_slot_update_cursor(s, port);
    }
    g_free(job);
}

static G_GNUC_UNUSED void pvg_cursor_glyph_port(void *ctx, uint32_t port, const void *pixels, uint64_t mapped_length,
                                                uint64_t stride, uint32_t width, uint32_t height, uint32_t hot_x,
                                                uint32_t hot_y, uint32_t sum)
{
    PvgState *s = ctx;
    PvgCursorGlyphJob *job;

    if (port == 0) {
        pvg_cursor_glyph(ctx, pixels, mapped_length, stride, width, height, hot_x, hot_y, sum);
        return;
    }
    if (!pvg_slot_cursor_port_ok(s, port) || !pixels || mapped_length == 0 ||
        pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {   /* D-L165-AUTONOMOUS-WORK, as port 0 */
        return;
    }
    job = g_new0(PvgCursorGlyphJob, 1);
    job->state = s;
    job->port = port;
    job->pixels = g_memdup2(pixels, mapped_length);
    job->mapped_length = mapped_length;
    job->stride = stride;
    job->width = width;
    job->height = height;
    job->hot_x = hot_x;
    job->hot_y = hot_y;
    job->sum = sum;
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_slot_cursor_glyph_bh, job, pvg_cursor_glyph_job_free);
}

static G_GNUC_UNUSED void pvg_cursor_show_port(void *ctx, uint32_t port, int visible)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (port == 0) {
        pvg_cursor_show(ctx, 0, visible);
        return;
    }
    if (!pvg_slot_cursor_port_ok(s, port) || pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {
        return;
    }
    /* publish before scheduling: a pending update reads the current flag (port 0's rule, per slot) */
    pvg_atomic_set(&s->slot_cursor_show[port], visible != 0);
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = port;
    job->visible = visible != 0;
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_slot_cursor_show_bh, job, g_free);
}

static G_GNUC_UNUSED void pvg_cursor_move_port(void *ctx, uint32_t port)
{
    PvgState *s = ctx;
    PvgCursorJob *job;

    if (port == 0) {
        pvg_cursor_move(ctx, 0);
        return;
    }
    if (!pvg_slot_cursor_port_ok(s, port) || pvg_ingress_refused(s, PVG_INGRESS_CURSOR)) {
        return;
    }
    job = g_new0(PvgCursorJob, 1);
    job->state = s;
    job->display_id = port;
    pvg_schedule_start_bh(s, PVG_INGRESS_CURSOR, pvg_slot_cursor_move_bh, job, g_free);
}

/* device loop (pvg_slot_output_release): slot `port`'s display is gone, so is its cursor: not visible, no image, a new
 * serial (qdp_cursor: the host presents nothing until a later image), announced */
static void pvg_slot_cursor_release(PvgState *s, uint32_t port)
{
    PvgCursor *c;
    bool had;

    if (!pvg_slot_cursor_port_ok(s, port)) {
        return;
    }
    c = &s->slot_cursor[port];
    pvg_atomic_set(&s->slot_cursor_show[port], 0);
    pthread_mutex_lock(&c->lock);
    had = c->defined || c->visible;
    if (had) {
        g_free(c->data);
        c->data = NULL;
        c->width = c->height = c->hot_x = c->hot_y = 0;
        c->defined = false;
        c->visible = false;
        c->serial++;
    }
    pthread_mutex_unlock(&c->lock);
    if (had) {
        pvg_slot_cursor_announce(s, port);
    }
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

    if (!s->retired && !__atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE) && s->qmu_dev) {
        *owner = pvg_host_work_ref(s, true);
        if (owner->work) {
            return true;
        }
    }
    if (!reported) {
        reported = true;
        pvg_log(s, "[uniq-vgpu-ml][mmio][ERROR] access after the device stopped or became unavailable (a refused "
                "reset or a failed reload); reads return all-ones, writes are dropped\n");
    }
    return false;
}

/* the reason the device is unavailable (pvg_device_unavailable), a static token */
static const char *pvg_unavailable_reason(PvgState *s)
{
    const char *reason = __atomic_load_n(&s->unavailable_reason, __ATOMIC_ACQUIRE);

    return reason ? reason : "reset_failed";
}

/* D-L165-UNAVAILABLE-HOST-INGRESS (coordinator ruling 2026-12-19, hold 1): true when the device is unavailable
 * (pvg_device_unavailable), so the host / VMM entry ENTRY must not reach the installed Session, which refused a reset
 * or was partly set up.  The caller then gives that entry's existing refusal, makes no Session call and changes no
 * state a later Session would need replayed.  The line is logged at refusal 1, 2, 4, 8, ... of each entry; the counts
 * are zeroed when the device serves again (pvg_successor_available).  Any thread: the flag and the counts are atomic.
 * The entries and their refusals: ui_info -ENODEV, display attach / detach -ENODEV, the panel's list (attach of port 0)
 * -ENODEV, a scaler transform answered not-ready, the scaler hello not-ready, the INTx UNMASK's RING_RD sample not
 * served (the raise/ack rule decides).  D-L165-SLOT-REATTACH (coordinator ruling 2026-12-20, a revision of this
 * contract for those two entries alone): a slot's display attach / detach is not refused while the device is
 * unavailable but recoverable: it is kept (0, one INFO line, no Session call, not counted) for the reload that
 * recovers the device, whose slot replay applies it (pvg_slot_keep_wanted, pvg_slots_apply), settled only at that
 * reload's successful terminal: a reload that ends unavailable leaves it kept (pvg_slots_kept_settle; r2, audit REWORK
 * 20261220T030727Z); in a terminal stop it is refused, as here.  The backend report refuses nothing: it leaves out
 * the Session's part (pvg_backend_report); the reload's own guard reads nothing from the Session
 * (pvg_reload_a64v_guard).
 *
 * D-L165-AUTONOMOUS-WORK (audit decision 20261219T224433Z, blocker 1) and D-L165-DISPATCH-ENVELOPE (audit decision
 * 20261219T231809Z): the same check closes every autonomous path BEFORE it takes Session work (a root acquired, a child
 * retained, a host work invoked, a frame prepared or encoded), at the point where the work is dispatched, not in the
 * function it would run; work accepted before the transition is released there, not run.  Every dequeue / dispatch
 * point of the plugin (the class):
 *   present worker (pvg_present_thread), entry present_tick: a queued command is released without being run; a source
 *                 merged before the transition is cancelled (its root released); the timer's expiry and a SCHEDULE's
 *                 re-merge are refused in pvg_present_merge_source_locked before the root is acquired, and the timer
 *                 stops (pvg_present_on_queue checks too).  The present worker's wait is the plugin's only timer;
 *   device loop (pvg_loop_thread), entries frame_signal and cursor: a start job (pvg_schedule_start_bh: port 0's and a
 *                 slot's new-frame handler, the cursor glyph / show / move jobs of port 0 and a slot) dequeued while
 *                 unavailable is not run: its argument is freed (a slot's signal counted dropped), its retained host
 *                 work released.  The device loop's other jobs run: terminals of work accepted before the transition
 *                 (pvg_frame_completed_bh from pvg_frame_completed / pvg_render_frame_complete / a refused render job,
 *                 pvg_slot_frame_completed_bh from pvg_slot_frame_failed / a refused render job, the owned-frame done
 *                 envelopes with their terminal reference, QMetal's display completions), synchronous control calls,
 *                 and the plugin-local scanout / slot-release jobs, which take no host work;
 *   chained starts inside those terminals, entry render: port 0's chain (pvg_frame_completed_bh) and a slot's again
 *                 (pvg_slot_frame_completed_bh) are refused immediately before their invoke, the retained host work
 *                 released.  With the handlers above these are every caller of pvg_kick_display_render and
 *                 pvg_slot_kick: no frame is prepared while unavailable (L178: the copy the host waits for is started by a
 *                 frame_signal start job, refused at its dispatch like a signal's);
 *   render workers (pvg_render_thread), entry render: a prepared frame dequeued while unavailable is not encoded: its
 *                 prepared reference is released and its preowned completion runs on the device loop as the frame's
 *                 no-pixel terminal (pending_frames, a slot's busy and again: pvg_render_job_refused);
 *   QMetal's callbacks: the new-frame signals (port 0, a slot), entry frame_signal, are checked first, acknowledged to
 *                 QMetal in every delivery as its contract requires (pvg_frame_signal_ack: the context accessor and the
 *                 acknowledgement, no host work), and queue nothing; the cursor callbacks, entry cursor, queue nothing
 *                 and change nothing.  A completion or terminal callback (pvg_frame_completed, pvg_render_frame_complete,
 *                 the owned-frame done, pvg_schedule_display_completion, pvg_display_live_takeover's cancel,
 *                 pvg_mode_change) is not refused: it queues or runs the terminal of work QMetal accepted, under the
 *                 host work it holds, and the recovery's producer quiesce waits for that work;
 *   scaler listener and INTx: refused above (scaler_transform, scaler_hello, intx_unmask_ring_rd).
 * The scanout final-release thread, the log thread and the quit threads take no Session work.  A start dispatched just
 * before the transition runs as work accepted before it; what it queues is refused at the next dispatch point.  Between
 * a recovering reload's worker restart and its RELOAD OK the successor's own signals are refused too (the device is not
 * yet published; the guest cannot reach it), and acknowledged. */
static const char *const pvg_ingress_names[PVG_INGRESS_ENTRIES] = {
    [PVG_INGRESS_UI_INFO] = "ui_info",
    [PVG_INGRESS_DISPLAY_ATTACH] = "display_attach",
    [PVG_INGRESS_DISPLAY_DETACH] = "display_detach",
    [PVG_INGRESS_PANEL_ATTACH] = "panel_attach",
    [PVG_INGRESS_SCALER_TRANSFORM] = "scaler_transform",
    [PVG_INGRESS_SCALER_HELLO] = "scaler_hello",
    [PVG_INGRESS_INTX_RING_RD] = "intx_unmask_ring_rd",
    [PVG_INGRESS_PRESENT_TICK] = "present_tick",
    [PVG_INGRESS_FRAME_SIGNAL] = "frame_signal",
    [PVG_INGRESS_RENDER] = "render",
    [PVG_INGRESS_CURSOR] = "cursor",
};

static bool pvg_ingress_refused(PvgState *s, PvgIngress entry)
{
    uint64_t n;

    if (!__atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE)) {
        return false;
    }
    n = __atomic_add_fetch(&s->ingress_refusals[entry], 1, __ATOMIC_RELAXED);
    if ((n & (n - 1)) == 0) {
        pvg_log(s, "[uniq-vgpu-ml][ingress][WARN] %s refused: the device is unavailable (entry=%s reason=%s); "
                "nothing reaches its Session until a reload recovers it (%llu so far)\n",
                entry >= PVG_INGRESS_PRESENT_TICK ? "autonomous work" : "host entry", pvg_ingress_names[entry],
                pvg_unavailable_reason(s), (unsigned long long)n);
    }
    return true;
}

/* D-QDEV-RESET-FAILED-REARM, D-L165-RELOAD-PARTIAL-SESSION: the one way the device stops serving the guest, for a
 * refused reset (pvg_reset, "reset_failed") and a failed reload (pvg_reload_unavailable, "reload_failed"):
 * pvg_mmio_admit refuses guest MMIO and pvg_qmetal_device_reset refuses a guest reset before any Session call, whatever
 * Session pointer is installed; the host / VMM entries are refused as well (pvg_ingress_refused), and a recovering
 * reload hands nothing over from that Session (pvg_backend_reload_body_path).  The caller logs the
 * phase=device_unavailable line.  REASON: a static token. */
static void pvg_device_unavailable(PvgState *s, const char *reason)
{
    __atomic_store_n(&s->unavailable_reason, reason, __ATOMIC_RELEASE);
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
}

/* D-QDEV-RESET-FAILED-REARM: a device a refused reset or a failed reload left unavailable (pvg_device_unavailable)
 * serves the guest again only when a successor Session serves it: called at exactly the reload's two
 * successful-successor terminals,
 * pvg_backend_reload_body_path's "RELOAD #n OK" and its "ROLLBACK OK" (the previous library re-created and resumed),
 * each after the Session's whole setup (pvg_create_session) and the worker restart or the state hand-over.  Never at
 * a Session's creation: pvg_create_session can still fail after it installs s->qmu_dev (the configured mode list,
 * the slot replay, the private peers), and so can the hand-over and the worker restart (audit decision
 * 20261219T210925Z); every failing exit leaves the flag set.  A recovering reload is a fresh one (the recovery rule,
 * pvg_backend_reload_body_path): its RELOAD OK re-arms the firmware identity and bumps the handshake generation as a
 * --reset reload does, and a rollback cannot follow it (nothing was suspended), so under that rule only "RELOAD #n OK"
 * publishes; the rollback terminal keeps the call so that either successful terminal publishes by construction. */
static void pvg_successor_available(PvgState *s, const char *terminal)
{
    const char *reason = pvg_unavailable_reason(s);

    if (__atomic_exchange_n(&s->device_unavailable, false, __ATOMIC_ACQ_REL)) {
        for (unsigned i = 0; i < PVG_INGRESS_ENTRIES; i++) {
            __atomic_store_n(&s->ingress_refusals[i], 0, __ATOMIC_RELAXED);
        }
        pvg_log(s, "[uniq-vgpu-ml] DEVICE_RESET_LIFECYCLE phase=device_available (%s): a successor Session serves "
                "the guest (unavailable since reason=%s); guest MMIO and the host entries are admitted again\n",
                terminal, reason);
    }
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

/* =========================================================== scaler executor
 * D-MIRROR-PANEL-FREEZE block B2 (lane L158; apple-virgl design 20261219-L156-ARM64-PARAVIRT-SCALER-DESIGN.md 4.3,
 * 4.6): scaler-sock=PATH opens the USC1 listener (pvg-scaler.h) the uvg-scaler device process connects to.  Each
 * well-formed request runs the Session's qmu_scaler_execute_v1 on the listener thread, admitted as host work like an
 * MMIO access (pvg_mmio_admit).
 * Custody and bounds (rework of audit decision 20261219T110736Z finding 1, lane L157): a request passes the gate
 * (pvg_scaler_enter) and then takes backing_lock (bounded, PVG_SCALER_LOCK_MS) only for its admission -- a live
 * Session, the bound instance's export, one root host work acquired (behind the C-ABI boundary pvg_admit_root_work:
 * an acquire that throws is a refusal, audit decision 20261219T135556Z finding 1); the executor runs with no plugin
 * lock held, and the request stays past the gate until the executor has returned and its host work is released.  So:
 *   - a reload (pvg_backend_reload) first closes the gate and drains the requests past it, bounded by
 *     PVG_SCALER_DRAIN_MS; one still in execution refuses the reload with -EBUSY before any teardown, so the
 *     Session, the vtable and the instance a transform runs on are never replaced under it; a request meeting the
 *     closed gate answers 0xe00002d8 at once (a transient executor loss: design 4.3 (4));
 *   - teardown (pvg_scaler_close) closes the gate for good and stops the listener within PVG_SCALER_STOP_MS; a
 *     transform still in execution is not interrupted: pvg_scaler_exec answers it when the executor returns, BEFORE
 *     it releases the root host work that holds the Session -- the stop phase's producer quiesce (pvg_quit_stop)
 *     waits for that work, under the quit watchdog (AGFX_QUIT_STOP_LIMIT_MS), so qdev-host's orderly exit follows
 *     the answer's (bounded) send (audit decision 20261219T135556Z finding 2); the Session is never destroyed
 *     (process exit).  Both routes into the stop phase close ingress first: pvg_teardown and the lost-client
 *     reset (pvg_reset VFU_RESET_LOST_CONN).
 *   - backend_report and warm swap, the other backing_lock holders on the host's main loop, never wait for a
 *     transform. */
#define PVG_SCALER_LOCK_MS 100
#define PVG_SCALER_STOP_MS 500     /* teardown's bound on the listener's stop (2 x T_ans) */
#define PVG_SCALER_DRAIN_MS 1000   /* a reload's bound on the transforms in execution (4 x T_ans) */

/* The admission gate (see above).  pvg_scaler_open initialises it; without a listener there is nothing to gate. */
static bool pvg_scaler_enter(PvgState *s)
{
    bool open;

    pthread_mutex_lock(&s->scaler_lock);
    open = !s->scaler_stopping && s->scaler_holds == 0;
    if (open) {
        s->scaler_inflight++;
    }
    pthread_mutex_unlock(&s->scaler_lock);
    return open;
}

static void pvg_scaler_leave(PvgState *s)
{
    pthread_mutex_lock(&s->scaler_lock);
    if (--s->scaler_inflight == 0) {
        pthread_cond_broadcast(&s->scaler_cond);
    }
    pthread_mutex_unlock(&s->scaler_lock);
}

/* A reload, before it changes anything: close the gate, then wait at most PVG_SCALER_DRAIN_MS for the requests past
 * it.  0: none left (the gate stays closed until pvg_scaler_drain_end).  -EBUSY: a transform is still in execution;
 * the reload is refused before any teardown (last_reload_error says so).  pvg_scaler_drain_end follows either way. */
static int pvg_scaler_drain_begin(PvgState *s)
{
    struct timespec until;
    unsigned left;

    if (!s->scaler_gate_init) {
        return 0;
    }
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_nsec += PVG_SCALER_DRAIN_MS * 1000000L;
    until.tv_sec += until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
    pthread_mutex_lock(&s->scaler_lock);
    s->scaler_holds++;
    while (s->scaler_inflight && pthread_cond_timedwait(&s->scaler_cond, &s->scaler_lock, &until) != ETIMEDOUT) {
    }
    left = s->scaler_inflight;
    pthread_mutex_unlock(&s->scaler_lock);
    if (!left) {
        return 0;
    }
    pthread_mutex_lock(&s->backing_lock);   /* held only briefly by the transform path (its admission) */
    g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
               "a scaler transform is still in execution after %d ms (%u admitted); its Session and host work stay "
               "held until it ends", PVG_SCALER_DRAIN_MS, left);
    pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK: %s; refused before any teardown, the current Session continues\n",
            s->last_reload_error);
    pthread_mutex_unlock(&s->backing_lock);
    return -EBUSY;
}

static void pvg_scaler_drain_end(PvgState *s)
{
    if (!s->scaler_gate_init) {
        return;
    }
    pthread_mutex_lock(&s->scaler_lock);
    s->scaler_holds--;
    pthread_mutex_unlock(&s->scaler_lock);
}

typedef struct PvgScalerCall {
    PvgState *state;
    qmu_session *session;            /* admitted under backing_lock */
    int32_t (*execute)(qmu_session *, uint32_t, uint32_t, const void *, size_t);
    uint32_t src_id, dst_id;
    const uint8_t *tsd;
    size_t tsd_size;
    int32_t status;
} PvgScalerCall;

static void pvg_scaler_execute_call(void *opaque)
{
    PvgScalerCall *call = opaque;

    call->status = call->execute(call->session, call->src_id, call->dst_id, call->tsd, call->tsd_size);
}

/* listener thread only */
static void pvg_scaler_not_ready(PvgState *s, const char *why)
{
    static uint64_t count;
    const uint64_t n = ++count;

    if ((n & (n - 1)) == 0) {
        pvg_log(s, "[uniq-vgpu-ml][scaler][ERROR] transform answered 0xe00002d8: %s (%llu so far)\n", why,
                (unsigned long long)n);
    }
}

static void pvg_scaler_deadline(struct timespec *until, long ms)
{
    clock_gettime(CLOCK_REALTIME, until);
    until->tv_nsec += ms * 1000000L;
    until->tv_sec += until->tv_nsec / 1000000000L;
    until->tv_nsec %= 1000000000L;
}

/* The root host work of a scaler request or hello, on the listener thread (C, no handler above it).  The bound
 * qmu_session_acquire_host_work can throw (its allocation, the accepted-Work lock); pvg_admit_root_work (pvg-admit.cpp)
 * is the C-ABI boundary that turns that into a refusal with nothing admitted (audit decision 20261219T135556Z
 * finding 1).  Caller: under backing_lock, past the gate, s->qmu_dev live.  owner.work NULL: *why says why. */
static PvgHostWork pvg_scaler_admit(PvgState *s, const char **why)
{
    PvgHostWork owner = { .state = s };
    int escaped = 0;

    owner.work = pvg_admit_root_work(qmu_session_acquire_host_work, s->qmu_dev, &escaped);
    if (!owner.work) {
        *why = escaped ? "the Session's host work admission threw (caught at the C boundary: nothing admitted)"
                       : "the Session admits no host work";
    }
    return owner;
}

/* The request's answer is sent here, before its custody ends (rework of audit decision 20261219T135556Z finding 2):
 * after the executor has returned and BEFORE the root host work is released and the gate left.  The stop phase's
 * quiesce waits for that Work and qdev-host _exits only after it, so an orderly exit can no longer come between the
 * executor's return and the answer; the send itself never waits for the peer (pvg-scaler.c). */
static void pvg_scaler_exec(void *opaque, uint32_t src_id, uint32_t dst_id, const uint8_t *tsd, size_t tsd_size,
                            PvgScalerAnswer *answer)
{
    PvgState *s = opaque;
    PvgScalerCall call = { .state = s, .src_id = src_id, .dst_id = dst_id, .tsd = tsd, .tsd_size = tsd_size,
                           .status = PVG_SCALER_NOT_READY };
    PvgHostWork owner = { 0 };
    struct timespec until;
    const char *why = NULL;

    if (!pvg_scaler_enter(s)) {
        (void)pvg_scaler_answer(answer, PVG_SCALER_NOT_READY);
        pvg_scaler_not_ready(s, "the device is stopping or a reload is in progress");
        return;
    }
    pvg_scaler_deadline(&until, PVG_SCALER_LOCK_MS);
    if (pthread_mutex_timedlock(&s->backing_lock, &until) != 0) {
        (void)pvg_scaler_answer(answer, PVG_SCALER_NOT_READY);
        pvg_scaler_leave(s);
        pvg_scaler_not_ready(s, "the Session is being replaced (reload)");
        return;
    }
    if (pvg_ingress_refused(s, PVG_INGRESS_SCALER_TRANSFORM)) {
        why = NULL;   /* D-L165-UNAVAILABLE-HOST-INGRESS: answered not-ready below; the ingress line is its one line */
    } else if (s->retired || !s->qmu_dev) {
        why = "no live Session";
    } else if (!pvg_qvt->scaler_execute_v1) {
        why = "the bound libmlapi has no qmu_scaler_execute_v1";
    } else {
        owner = pvg_scaler_admit(s, &why);
        if (owner.work) {
            call.session = s->qmu_dev;
            call.execute = pvg_qvt->scaler_execute_v1;
        }
    }
    pthread_mutex_unlock(&s->backing_lock);
    /* No plugin lock across the executor (it waits for queue order and its fence).  The gate keeps a reload from
     * replacing the Session or pvg_qvt (whose invoke/release the host work uses) until pvg_scaler_leave. */
    if (owner.work) {
        pvg_host_work_invoke(&owner, pvg_scaler_execute_call, &call);
    }
    (void)pvg_scaler_answer(answer, call.status);   /* the terminal answer, inside the custody (see above) */
    pvg_host_work_unref(&owner);
    pvg_scaler_leave(s);
    if (why) {
        pvg_scaler_not_ready(s, why);
    }
}

/* The USC1 hello (rework of audit decision 20261219T110736Z finding 2; design 4.3 (3): the scaler device is offered
 * only while transforms can be served): READY when a transform would be admitted now -- a live Session, the bound
 * instance's qmu_scaler_execute_v1, and a root host work admitted (acquired and released at once: the admission
 * pvg_scaler_exec makes, without a transform).  Listener thread only. */
static int32_t pvg_scaler_ready(void *opaque)
{
    PvgState *s = opaque;
    static uint64_t count;
    struct timespec until;
    const char *why = NULL;
    bool refused = false;

    if (!pvg_scaler_enter(s)) {
        why = "the device is stopping or a reload is in progress";
        goto out;
    }
    pvg_scaler_deadline(&until, PVG_SCALER_LOCK_MS);
    if (pthread_mutex_timedlock(&s->backing_lock, &until) != 0) {
        why = "the Session is being replaced (reload)";
    } else {
        if ((refused = pvg_ingress_refused(s, PVG_INGRESS_SCALER_HELLO))) {
            /* D-L165-UNAVAILABLE-HOST-INGRESS: not ready; the ingress line is its one line */
        } else if (s->retired || !s->qmu_dev) {
            why = "no live Session";
        } else if (!pvg_qvt->scaler_execute_v1) {
            why = "the bound libmlapi has no qmu_scaler_execute_v1";
        } else {
            PvgHostWork owner = pvg_scaler_admit(s, &why);

            pvg_host_work_unref(&owner);   /* the admission only (no transform): released at once */
        }
        pthread_mutex_unlock(&s->backing_lock);
    }
    pvg_scaler_leave(s);
out:
    if (refused) {
        return PVG_SCALER_NOT_READY;
    }
    if (!why) {
        return PVG_SCALER_OK;
    }
    const uint64_t n = ++count;
    if ((n & (n - 1)) == 0) {
        pvg_log(s, "[uniq-vgpu-ml][scaler][ERROR] hello answered 0xe00002d8: %s; the scaler device is not offered "
                "(%llu so far)\n", why, (unsigned long long)n);
    }
    return PVG_SCALER_NOT_READY;
}

static void pvg_scaler_log_line(void *opaque, const char *line)
{
    pvg_log(opaque, "%s\n", line);
}

/* End of setup (the Session exists, the host log is open).  Off unless scaler-sock= is given.  A libmlapi without the
 * executor opens no listener: the scaler process then cannot connect and the scaler device is not presented (design
 * 4.3 (3): never present the device unless transforms can be served).  A listener whose Session later cannot serve
 * (retired, a reload onto an instance without the export) answers the scaler process's hello NOT_READY
 * (pvg_scaler_ready), so its setup refuses too. */
static void pvg_scaler_open(PvgState *s)
{
    int r;

    if (!s->scaler_sock) {
        return;
    }
    if (!s->scaler_gate_init) {
        pthread_condattr_t ca;

        pthread_mutex_init(&s->scaler_lock, NULL);
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&s->scaler_cond, &ca);
        pthread_condattr_destroy(&ca);
        s->scaler_gate_init = true;
    }
    pthread_mutex_lock(&s->scaler_lock);
    s->scaler_stopping = false;
    pthread_mutex_unlock(&s->scaler_lock);
    if (!pvg_qvt->scaler_execute_v1) {
        pvg_log(s, "[uniq-vgpu-ml][scaler][ERROR] scaler-sock=%s: the bound libmlapi has no qmu_scaler_execute_v1; "
                "no executor listener\n", s->scaler_sock);
        return;
    }
    r = pvg_scaler_start(s->scaler_sock, pvg_scaler_exec, pvg_scaler_ready, pvg_scaler_log_line, s, &s->scaler);
    if (r) {
        pvg_log(s, "[uniq-vgpu-ml][scaler][ERROR] scaler-sock=%s: no executor listener: %s\n", s->scaler_sock,
                strerror(-r));
        return;
    }
    pvg_log(s, "[uniq-vgpu-ml][scaler] executor listener on %s (USC1)\n", s->scaler_sock);
}

/* Before the Session stops (pvg_teardown, and the lost-client reset): the gate closes for good (every later request
 * or hello answers 0xe00002d8 at once), then the listener stops within PVG_SCALER_STOP_MS.  A transform still in
 * execution keeps its custody (see the section comment): pvg_scaler_exec answers it when the executor returns, then
 * releases its host work.  Idempotent (no listener: nothing to do). */
static void pvg_scaler_close(PvgState *s)
{
    int r;

    if (!s->scaler) {
        return;
    }
    pthread_mutex_lock(&s->scaler_lock);
    s->scaler_stopping = true;
    pthread_mutex_unlock(&s->scaler_lock);
    r = pvg_scaler_stop(s->scaler, PVG_SCALER_STOP_MS);
    s->scaler = NULL;
    if (r == -ETIMEDOUT) {
        pvg_log(s, "[uniq-vgpu-ml][scaler][ERROR] a transform is still in execution %d ms into teardown: it is "
                "answered when the executor returns; its root host work keeps the Session until after that answer "
                "(the stop phase's quiesce waits for it, under the quit watchdog)\n", PVG_SCALER_STOP_MS);
    }
}

/* D-ARM64-MAPPER-64: QMetal's IOSurface-mapper window (QMetal src/unified/qmu_iosurface_mapper.h WINDOW_BASE/END;
 * the arm bridge maps the stock mapper's register page +0x1000 onto BAR0 0x1230) holds 64-bit registers at an
 * 8-byte stride.  The stock arm64e mapper accesses them with single 64-bit loads and stores
 * (IOSurfaceParavirtMapperDevice::start, AppleParavirtIOSurface 25G342 0x6ca0-0x6cd0: ldr FEATURES, str + ldr
 * DESC_ENABLE, exact compare), so an 8-byte access there is ONE 64-bit register access, served as such by QMetal
 * (qmu_mmio_read/write size 8).  Every other BAR0 range keeps 4-byte registers (an 8-byte access = two dwords). */
/* F1-P1-B: the window is at 0x3000 for the arm64 stock personality configured for 0xee or above (pvg-protocol.h
 * pvg_mapper_window_base, the placement QMetal applies; the arm bridge places the stock mapper nub on it). */
static uint32_t pvg_mapper_window_base_of(const PvgState *s)
{
    const bool arm64_stock = s->pci_device_id == UNIQ_VGPU_ML_DEVICE_ID && s->guest_page_shift == 14;

    return pvg_mapper_window_base(pvg_max_protocol_version(s->pci_device_id, UNIQ_VGPU_ML_DEVICE_ID,
                                                           s->guest_page_shift), arm64_stock);
}

/* The register name the BAR0 decisions below use (pvg-protocol.h pvg_bar0_register). */
static uint32_t pvg_bar0_reg(const PvgState *s, uint32_t off)
{
    return pvg_bar0_register(off, pvg_mapper_window_base_of(s));
}

static bool pvg_mapper_window_qword(const PvgState *s, loff_t off, size_t count)
{
    return count == 8 && pvg_mapper_register((uint32_t)off, pvg_mapper_window_base_of(s)) != 0;
}

/* *served (optional) = the read was admitted and served (false: refused, the reply is all ones) */
static uint64_t pvg_mmio_read64(PvgState *s, uint32_t offset, bool *served)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .size = 8 };

    if (served) {
        *served = false;
    }
    if (!pvg_mmio_admit(s, &owner)) {
        return ~0ull;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_read_call, &call);
    pvg_host_work_unref(&owner);
    if (served) {
        *served = true;
    }
    return call.value;
}

/* B'' (pvg_intx_state_cb): the device's RING_RD for one UNMASK decision, read like the guest's 64-bit read but
 * not a guest access (no acknowledgement, no caller_read trace, no "access after the device stopped" report).
 * QMetal serves it without side effects (Mapper::mmio_read REG_RING_RD).  False when the device cannot serve it;
 * the decision then falls back to the raise/ack rule. */
static void pvg_mapper_ring_rd_call(void *opaque)
{
    PvgMmioCall *call = opaque;

    call->value = qmu_mmio_read(call->state->qmu_dev, call->offset, call->size);
}

static bool pvg_mapper_ring_rd_sample(PvgState *s, uint64_t *value)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s,
                         .offset = pvg_mapper_window_base_of(s) + (PVG_INTX_ACK_RING_RD - PVG_MAPPER_WINDOW_LEGACY_BASE),
                         .size = 8 };

    /* D-L165-UNAVAILABLE-HOST-INGRESS: the client's UNMASK does not read a Session that refused a reset or was partly
     * set up (false: the raise/ack rule decides) */
    if (pvg_ingress_refused(s, PVG_INGRESS_INTX_RING_RD) || s->retired || !s->qmu_dev) {
        return false;
    }
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        return false;
    }
    pvg_host_work_invoke(&owner, pvg_mapper_ring_rd_call, &call);
    pvg_host_work_unref(&owner);
    *value = call.value;
    return true;
}

/* Returns true when the write was admitted and passed to QMetal (false: refused and dropped). */
static bool pvg_mmio_write64(PvgState *s, uint32_t offset, uint64_t value)
{
    PvgHostWork owner;
    PvgMmioCall call = { .state = s, .offset = offset, .value = value, .size = 8 };

    if (!pvg_mmio_admit(s, &owner)) {
        return false;
    }
    pvg_host_work_invoke(&owner, pvg_mmio_write_call, &call);
    pvg_host_work_unref(&owner);
    return true;
}

/* BAR0, on the host's vfio-user thread. Fork MemoryRegionOps: valid 4..8
 * bytes, aligned, impl 4 bytes little-endian (an 8-byte access is the low
 * dword at offset, then the high dword at offset + 4), except the 64-bit
 * IOSurface-mapper window (pvg_mapper_window_qword). Invalid accesses read
 * 0 and drop writes, as QEMU does for a rejected access. */
static inline void pvg_fw_identity_bar0(PvgState *s, loff_t off, bool is_write);

static ssize_t pvg_bar0_access(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off,
                               bool is_write)
{
    PvgState *s = g;
    static uint64_t invalid;

    (void)ctx;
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
    if (pvg_mapper_window_qword(s, off, count)) {
        bool ring_rd = s->irq_mode != PVG_IRQ_MODE_MSI && pvg_bar0_reg(s, (uint32_t)off) == PVG_INTX_ACK_RING_RD;
        bool done, rb_valid = false;
        uint64_t q, rb = 0;

        if (is_write) {
            memcpy(&q, buf, 8);
            done = pvg_mmio_write64(s, (uint32_t)off, q);
            if (ring_rd && done && q == 0) {
                /* B'': QMetal stores RING_RD only while no ring is mapped; a zero store is the stock bring-up
                 * initialization only if it took effect */
                rb_valid = pvg_mapper_ring_rd_sample(s, &rb);
            }
        } else {
            q = pvg_mmio_read64(s, (uint32_t)off, &done);
            memcpy(buf, &q, 8);
        }
        if (ring_rd) {
            /* D-ARM64-WAKE-WS-HANG B'': the stock mapper's 64-bit RING_RD access, after its terminal: a served read
             * or the confirmed zero initialization is the value the guest holds; a refused read makes it unknown;
             * other stores are no observation (pvg-intx.h pvg_irq_line_mapper_load/_store; the reply is unchanged) */
            pthread_mutex_lock(&s->irq_lock);
            if (is_write) {
                pvg_irq_line_mapper_store(&s->irq_line, done, q, rb_valid, rb);
            } else {
                pvg_irq_line_mapper_load(&s->irq_line, done, q);
            }
            pthread_mutex_unlock(&s->irq_lock);
        }
        return (ssize_t)count;
    }
    for (size_t i = 0; i < count; i += 4) {
        uint32_t v;

        if (is_write) {
            memcpy(&v, buf + i, 4);
            pvg_mmio_write(s, (uint32_t)off + i, v);
        } else {
            if (s->irq_mode != PVG_IRQ_MODE_MSI && pvg_intx_ack_source(pvg_bar0_reg(s, (uint32_t)off + i)) >= 0) {
                /* D-ARM64-INTX: the handler's acknowledgement, recorded before the read is served */
                pthread_mutex_lock(&s->irq_lock);
                pvg_irq_line_bar0_read(&s->irq_line, pvg_bar0_reg(s, (uint32_t)off + i));
                pthread_mutex_unlock(&s->irq_lock);
            }
            v = pvg_mmio_read(s, (uint32_t)off + i);
            memcpy(buf + i, &v, 4);
        }
        if (s->irq_mode != PVG_IRQ_MODE_MSI && pvg_bar0_reg(s, (uint32_t)off + i) == PVG_INTX_ACK_RING_RD) {
            /* B'': a 4-byte RING_RD access sees half of the 64-bit counter: its observed value becomes unknown */
            pthread_mutex_lock(&s->irq_lock);
            pvg_irq_line_mapper_partial(&s->irq_line);
            pthread_mutex_unlock(&s->irq_lock);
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
    /* B13-G1/G4: optional; a mismatched present table fails realize as the other peers do */
    s->physical_gpu_peer = NULL;
    if (qmu_get_private_physical_gpu_v1) {
        const struct qmu_private_physical_gpu_v1 *api = qmu_get_private_physical_gpu_v1();

        if (!api || api->version != QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION || api->struct_size != sizeof(*api) ||
            !api->set_thread_selector || !api->query_identity) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Mismatched private physical-GPU peer\n");
            return -ENOTSUP;
        }
        s->physical_gpu_peer = api;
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
    /* guest MMIO ingress: served on this same thread, now closed.  Under backing_lock: the scaler listener's
     * admissions read it under that lock (audit decision 20261219T135556Z finding 2). */
    pthread_mutex_lock(&s->backing_lock);
    s->retired = true;
    pthread_mutex_unlock(&s->backing_lock);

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
        for (int i = 0; i < PVG_RENDER_THREADS; i++) {
            pthread_join(s->render_threads[i], NULL);
        }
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

    /* D-L165-SLOT-REATTACH: the quit stop has begun, with or without a Session (an unavailable device's may be gone):
     * terminal, nothing is kept for a recovery (pvg_slot_keep_wanted) */
    s->quit_stop_begun = true;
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

/* DISPLAY-RATES-01: the accepted panel's list as a request (pvg-display-size.h takes one) */
static qdp_display_attach pvg_panel_rates(const PvgState *s)
{
    return (qdp_display_attach){ .size = sizeof(qdp_display_attach), .nmodes = s->panel_nrates, .modes = s->panel_rates };
}

/* DISPLAY-RATES-01: the rate a timing of w x h is offered at, on the display its picture goes to (pvg-display-size.h) */
static double pvg_display_size_rate(const PvgState *s, uint32_t w, uint32_t h)
{
    const qdp_display_attach a = pvg_panel_rates(s);
    double hz;

    if (pvg_display_panel_hz(&a, w, h, &hz) == 0) {
        return hz;
    }
    return s->display_hz > 0.0 ? s->display_hz : PVG_DISPLAY_HZ_DEFAULT;
}

/* that of the configured size */
static double pvg_display_hz(const PvgState *s)
{
    return pvg_display_size_rate(s, s->display_width, s->display_height);
}

static int pvg_parse_args(PvgState *s, const char *args)
{
    char *copy, *save = NULL;
    int r = 0;

    if (!args || !args[0]) {
        return 0;
    }
    copy = g_strdup(args);
    for (char *tok = strtok_r(copy, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        char *val = strchr(tok, '=');
        bool ok;

        if (!val) {
            fprintf(stderr, "[uniq-vgpu-ml] [ERROR] arg '%s' has no value\n", tok);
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
        } else if (!strcmp(tok, "gpu")) {
            /* B13-G1-GPU-SELECT-01: grammar checked here, the match is QMetal's at Session creation */
            ok = *val && pvg_gpu_selector_valid(val);
            if (ok) {
                g_free(s->gpu_selector);
                s->gpu_selector = g_strdup(val);
            }
        } else if (!strcmp(tok, "scaler-sock")) {
            /* D-MIRROR-PANEL-FREEZE B2: the scaler executor's listener path (opened at the end of setup) */
            ok = *val != 0;
            if (ok) {
                g_free(s->scaler_sock);
                s->scaler_sock = g_strdup(val);
            }
        } else if (!strcmp(tok, "spirv_cache_dir")) {
            g_free(s->spirv_cache_dir);
            s->spirv_cache_dir = g_strdup(val);
            ok = true;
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
                fprintf(stderr, "[uniq-vgpu-ml] [ERROR] guest-page-shift=%u needs a QMetal header with "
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
        } else if (!strcmp(tok, "exit-on-disconnect")) {
            ok = pvg_parse_bool(val, &s->exit_on_disconnect);
        } else if (!strcmp(tok, "panel-modes")) {
            /* L130 PANEL-MODES-01 */
            ok = !strcmp(val, "on") || !strcmp(val, "off");
            s->panel_modes = !strcmp(val, "on");
        } else if (!strcmp(tok, "display-modes")) {
            ok = !strcmp(val, "follow") || !strcmp(val, "fixed");
            s->display_modes_follow = !strcmp(val, "follow");
        } else if (!strcmp(tok, "display-ports")) {
            /* L118 U6a: 1..16 (QMetal's kQmuDisplayPortCapacity), a whole decimal number */
            char *end = NULL;
            unsigned long n = strtoul(val, &end, 10);
            ok = val[0] >= '0' && val[0] <= '9' && end && !*end && n >= 1 && n <= 16;
            if (ok) s->display_ports = (uint32_t)n;
        } else if (!strcmp(tok, "display-hz")) {
            ok = pvg_display_hz_parse(val, &s->display_hz);
        } else if (!strcmp(tok, "display-ppi")) {
            if (!pvg_display_ppi_parse(val, &s->display_ppi)) {
                fprintf(stderr, "[uniq-vgpu-ml] [ERROR] display-ppi='%s': pixels per inch must be a whole "
                        "number of at least 1 (as VZMacGraphicsDisplayConfiguration requires)\n", val);
                r = -EINVAL;
                break;
            }
        } else {
            fprintf(stderr, "[uniq-vgpu-ml] [ERROR] unknown arg '%s'\n", tok);
            r = -EINVAL;
            break;
        }
        if (!ok) {
            fprintf(stderr, "[uniq-vgpu-ml] [ERROR] bad value '%s' for arg '%s'\n", val, tok);
            r = -EINVAL;
            break;
        }
    }
    g_free(copy);
    if (!r && (!s->display_width || !s->display_height || s->display_width > 0xffff ||
               s->display_height > 0xffff || !s->vram_size_mb)) {
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] bad mode %ux%u or VRAM %u MiB\n",
                s->display_width, s->display_height, s->vram_size_mb);
        r = -EINVAL;
    }
    if (!r && s->display_ppi) {
        qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
        qmu_display_settings settings;
        uint32_t count;

        if (pvg_display_configured_install(s->display_width, s->display_height, s->display_ppi, pvg_display_hz(s),
                                           modes, &count, &settings) != 1) {
            fprintf(stderr, "[uniq-vgpu-ml] [ERROR] display-ppi=%u: %ux%u has a physical size above the "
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

    pvg_scanout_clear_sleep(s, "initial mode");   /* DISP-SLEEP-HANDLER-01 R3 */
    pvg_apply_mode_change(s, s->display_width, s->display_height,
                          s->fb_iosurface_pixel_format, s->fb_protection_requirements);
    s->rendering_frame_width = s->fb_width;
    s->rendering_frame_height = s->fb_height;
}

/* Keep libmlapi and this plugin mapped for the life of the process: QMetal's
 * threads survive the stop phase (as in the fork, where the session is never
 * destroyed on quit), so neither object may be unloaded under them. */
static void pvg_pin_libraries(void)
{
    const void *syms[] = { (const void *)qmu_create_extended, (const void *)pvg_pin_libraries };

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
    r = pvg_irq_line_setup(&s->irq_line, pvg_intx_state_cb);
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
                         pvg_bar0_access, VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM,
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
static int g_pvg_bridge_fd = -1;    /* the object that g_pvg_bridge maps, kept for giving memory to its slots */

static const char *pvg_bridge_shm_name(void)
{
    const char *n = getenv("PVG_MAPPER_BRIDGE_SHM");
    return (n && *n) ? n : "/pvg-mapper-bridge"; /* launcher should set a VM-scoped name */
}

static pvg_mapper_bridge *pvg_bridge_get(void)
{
    char name[256];
    const off_t bytes = (off_t)pvg_mapper_bridge_bytes();
    int fd, e;
    bool made;
    void *p;

    if (g_pvg_bridge) return g_pvg_bridge;
    errno = ENAMETOOLONG;
    if (pvg_mapper_bridge_object_name(name, sizeof name, pvg_bridge_shm_name()) != 0) return NULL;
    fd = shm_open(name, O_CREAT | O_RDWR, 0600);
    if (fd < 0) return NULL;
    made = pvg_mapper_bridge_fd_valid(fd);    /* by an earlier process of this device: its slots go on */
    /* init needs zeroes, and memory for the head before anyone touches it */
    if ((made || (ftruncate(fd, bytes) == 0 &&
                  fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, 0, bytes) == 0 &&
                  pvg_bridge_give(fd, 0, PVG_BRIDGE_HEAD_BYTES))) &&
        (p = mmap(NULL, (size_t)bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) != MAP_FAILED) {
        g_pvg_bridge = p;
        g_pvg_bridge_fd = fd;
        if (!made) pvg_mapper_bridge_init(g_pvg_bridge, 4096);
        return g_pvg_bridge;
    }
    e = errno;
    close(fd);
    errno = e;
    return NULL;    /* tried again at the next MAP */
}

/* Is there a place, with memory, for this surface?  The reason for a no is logged when it changes. */
static bool pvg_bridge_reserve(PvgState *s, const qmu_mapper_surface_pub *pub)
{
    static int said;
    pvg_mapper_bridge *b = pvg_bridge_get();
    const int open_error = b ? 0 : errno;
    int e;

    if (pvg_mapper_bridge_reserve(b, g_pvg_bridge_fd, pub->mapping_id, pub->pixel_format, pub->page_count)) {
        return true;
    }
    e = open_error ? open_error : errno;
    if (e != said) {
        said = e;
        pvg_log(s, "[uniq-vgpu][mapper-bridge][ERROR] no place for video surface %u (%ux%u, %u pages): %s\n",
                pub->mapping_id, pub->width, pub->height, pub->page_count, strerror(e));
    }
    return false;
}

static void pvg_mapper_publish(void *ctx, const qmu_mapper_surface_pub *pub)
{
    if (!pub) return;
    /* again after the admission: a QMetal without qmu_set_mapper_admit asks nobody before */
    (void)pvg_bridge_reserve(ctx, pub);
    pvg_mapper_bridge *b = g_pvg_bridge;
    if (!b) return;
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

/* QMetal asks this before it tells the guest that a MAP worked (MAPPER-ADMIT-01): 0 = pvg_mapper_publish would find no
 * place for the surface, so the video process could never write a picture into it. */
static int pvg_mapper_admit(void *ctx, const qmu_mapper_surface_pub *pub)
{
    return pub && pvg_bridge_reserve(ctx, pub);
}

static void pvg_mapper_retract(void *ctx, uint32_t mapping_id)
{
    (void)ctx;
    if (g_pvg_bridge) pvg_mapper_bridge_retract(g_pvg_bridge, mapping_id);
}

/* defined with the UI size requests below */
static int pvg_install_configured_mode_list(PvgState *s);
static int pvg_slots_apply(PvgState *s, const char *who);
/* defined with the guest display slots below (L118 U6b-1) */
static void pvg_display_callbacks(PvgState *s, struct qmu_display_port_callbacks *pcb);
static void pvg_slots_output_init(PvgState *s);
static void pvg_slots_release_all(PvgState *s, const char *why);
static void pvg_slots_reload_teardown(PvgState *s);
static void pvg_slots_restart_call(void *opaque);
static void pvg_slot_output_release_async(PvgState *s, uint32_t port);
typedef struct PvgSlotsRestart {
    PvgState *state;
    bool handover;
} PvgSlotsRestart;

/* B13-G1: the create call pvg_gpu_create_with_selector runs with the thread's selector set */
struct pvg_create_args {
    PvgState *s;
    const qmu_extended_config *config;
    const qmu_extended_callbacks *callbacks;
#ifdef QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC
    const qmu_display_port_callbacks *port_callbacks;
#else
    const void *port_callbacks;
#endif
    uint32_t declared_personality;   /* out: the personality the creation declared (0: none) */
};

/* L153 U1-A (QMetal QMU-GUEST-PERSONALITY-01, include/qmu/qmetal_unified.h at main 4a7520464): the guest personality
 * this device declares when its Session is created.  device-id=0xeee1 is the uniq-vgpu (eee1) kext: it is declared
 * QMU_GUEST_PERSONALITY_EEE1, and only such a Session is offered the host GL trust list (UQTL, IDENTITY_CAPS bit 1).
 * 0xeeee (Apple's x86 driver, and Apple's arm64e driver with 16 KiB pages) and every other id declare nothing.  QMetal
 * cannot tell the guest driver from qmu_extended_config (root_fifo_size_is_total / arm64_stock_flags are FIFO-reading
 * and dispatch choices), so this explicit record is the only signal. */
#define PVG_PERSONALITY_EEE1_DEVICE_ID 0xeee1u
#ifdef QMU_GUEST_PERSONALITY_ABI_MAGIC
_Static_assert(QMU_GUEST_PERSONALITY_EEE1 == PVG_PERSONALITY_EEE1_DEVICE_ID, "QMetal's eee1 personality value");
#endif
static bool pvg_declares_eee1(const PvgState *s)
{
    return s->pci_device_id == PVG_PERSONALITY_EEE1_DEVICE_ID;
}

/* The creation entry of the instance pvg_qvt names.  eee1 on an instance that exports qmu_create_extended_with_personality: that entry with the EEE1
 * record (and the per-port record when the slots export frames, else NULL = qmu_create_extended).  Otherwise, as
 * before: undeclared. */
static qmu_session *pvg_call_create_entry(struct pvg_create_args *a)
{
#if defined(QMU_GUEST_PERSONALITY_ABI_MAGIC) && defined(QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC)
    if (pvg_declares_eee1(a->s) && pvg_qvt->create_extended_with_personality) {
        const qmu_guest_personality personality = {
            .abi_magic = QMU_GUEST_PERSONALITY_ABI_MAGIC,
            .abi_version = QMU_GUEST_PERSONALITY_ABI_VERSION,
            .struct_size = sizeof(qmu_guest_personality),
            .personality = QMU_GUEST_PERSONALITY_EEE1,
            .reserved = 0,
        };
        a->declared_personality = QMU_GUEST_PERSONALITY_EEE1;
        return pvg_qvt->create_extended_with_personality(a->config, a->callbacks,
                                                         a->s->slot_frames ? a->port_callbacks : NULL, &personality);
    }
#endif
#ifdef QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC
    return a->s->slot_frames
        ? pvg_qvt->create_extended_display_ports(a->config, a->callbacks, a->port_callbacks)
        : qmu_create_extended(a->config, a->callbacks);
#else
    return qmu_create_extended(a->config, a->callbacks);
#endif
}

/* The one Session creation (realize and a reload's re-creation, both through pvg_create_session, on the instance
 * pvg_qvt names).  The mapper admission is set here, before the guest or a restore can map anything. */
static void *pvg_create_qmu_session(void *arg)
{
    qmu_session *dev = pvg_call_create_entry(arg);

    if (dev && pvg_qvt->set_mapper_admit) {
        pvg_qvt->set_mapper_admit(dev, pvg_mapper_admit);
    }
    return dev;
}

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
        /* one shared IRQ line (apple-gfx-pci.m:107), but the mapper is a distinct cause: it is attributed to the
         * mapper sub-line so a mapper completion does not re-assert a serviced GPU interrupt, and a first-frame
         * mapper completion is not dropped (pvg-intx.h, D-ARM64-INTX-REASSERT mapper case) */
        .iosfc_map_memory = pvg_iosfc_map_memory,
        .iosfc_unmap_memory = pvg_iosfc_unmap_memory,
        .iosfc_raise_irq = pvg_raise_irq_mapper,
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
        /* PVG-V10-UPLIFT: binary version 10 ceiling (mapper_io_surfaces era); the arm64e stock driver (0xeeee,
         * 16 KiB pages) 0xf5 (apple-virgl L118 F1-P7; was 31 from L50; pvg-protocol.h). */
        .max_protocol_version = pvg_max_protocol_version(s->pci_device_id, UNIQ_VGPU_ML_DEVICE_ID,
                                                         s->guest_page_shift),
        .iosfc_caps = 0x03,
        .display_port_count = s->display_ports ? s->display_ports : 1,   /* L118 U6a display-ports */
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

    /* reference apple-gfx.m:45-49: three modes, mode 0 the primary one; with display-ppi VZ's one
     * mode (D-ARM64-DISPLAY-SINGLE-TIMING), the same list pvg_install_configured_mode_list installs */
    config.mode_count = pvg_display_session_modes(s->display_width, s->display_height, s->display_ppi, pvg_display_hz(s),
                                                  modes);
    for (uint32_t i = 0; i < config.mode_count; i++) {
        config.mode_data[i] = (modes[i].height << 16) | modes[i].width;
    }

    if ((s->display_ppi || pvg_display_hz(s) != PVG_DISPLAY_HZ_DEFAULT) && !qmu_display_set_mode_list) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: display-ppi=%u display-hz=%g needs qmu_display_set_mode_list, which "
                "this libmlapi does not export\n", s->display_ppi, pvg_display_hz(s));
        return -ENOTSUP;
    }
    if (s->display_ports > 1 && (!qmu_display_attach || !qmu_display_detach || !qmu_display_get_attached)) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: display-ports=%u needs qmu_display_attach, qmu_display_detach "
                "and qmu_display_get_attached, which this libmlapi does not export\n", s->display_ports);
        return -ENOTSUP;
    }
    r = pvg_negotiate_peers(s);
    if (r) {
        return r;
    }
    /* L118 U6b-1 R2: with display-ports > 1 the per-port display callback record (slot frames) given to
     * qmu_create_extended_display_ports (L124 U3 R2); port 0's legacy members unchanged.  Otherwise, as before. */
    struct pvg_create_args create_args = { s, &config, &callbacks, NULL };
#ifdef QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC
    qmu_display_port_callbacks port_callbacks;
    pvg_display_callbacks(s, &port_callbacks);
    create_args.port_callbacks = &port_callbacks;
#else
    pvg_display_callbacks(s, NULL);
#endif
    /* B13-G1-GPU-SELECT-01: the Session opens the GPU of the reload's ",gpu=" or the live selector (gpu=), set as this
     * thread's explicit selector around the create (never the environment: G1-R-HOLD-1) */
    {
        const char *sel = s->reload_gpu_selector ? s->reload_gpu_selector : s->gpu_selector;
        void *dev = NULL;
        const int sr = pvg_gpu_create_with_selector(s->physical_gpu_peer, sel, pvg_create_qmu_session, &create_args,
                                                    &dev);
        if (sr) {
            pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: gpu=%s %s: no Session (no fallback to another GPU)\n", sel,
                    sr == -ENOTSUP ? "needs qmu_get_private_physical_gpu_v1, which this libmlapi does not export"
                                   : "refused by the library's selector");
            return sr;
        }
        s->qmu_dev = dev;
        if (sel && dev) pvg_log(s, "[uniq-vgpu-ml] Session created on the GPU selector %s\n", sel);
        if (dev && pvg_declares_eee1(s)) {
            pvg_log(s, create_args.declared_personality
                           ? "[uniq-vgpu-ml] guest personality 0xeee1 declared to QMetal "
                             "(qmu_create_extended_with_personality)\n"
                           : "[uniq-vgpu-ml] guest personality 0xeee1 not declared: this libmlapi (or the plugin's "
                             "QMetal include) has no qmu_create_extended_with_personality; no host GL trust list\n");
        }
    }
    if (!s->qmu_dev) {
        pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize: Failed to create qmetal device\n");
        return -ENODEV;
    }
    /* The Session's VkInstance has the ICD loaded now. */
    pvg_pin_static_tls_objects(s);
    r = pvg_install_configured_mode_list(s);
    if (r) {
        return r;
    }
    /* L118 U6a: every port of a new Session (realize, or a reload's or rollback's re-creation) starts attached:
     * each slot is made the plugin's (empty, or its last attach again) before the guest can see it */
    r = pvg_slots_apply(s, "new Session");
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
    pvg_qmu_log_attach(s);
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

/* D-L165-WORKER-UNWIND (audit decision 20261219T224433Z, blocker 2): start the display workers, the
 * PVG_RENDER_THREADS render workers and then the present worker.  It starts all of them or none: when a later launch
 * fails, the render workers this call started are stopped and joined before the error returns, so
 * render_started / present_started never hide a running thread.  Otherwise a later stop (pvg_stop_phase_reversible,
 * pvg_display_reset_stop) would skip that thread, and a recovery's start would overwrite its live handle and share its
 * queue.  The render queue is empty here (setup, or the restart that reset it), so a stopped worker exits at once.
 * Returns 0 or -errno. */
static int pvg_start_display_workers(PvgState *s)
{
    int started = 0, r = 0;

    for (; started < PVG_RENDER_THREADS; started++) {
        r = pvg_start_thread(&s->render_threads[started], pvg_render_thread, s, "agfx-render");
        if (r) {
            break;
        }
    }
    if (!r) {
        r = pvg_start_thread(&s->present_thread, pvg_present_thread, s, "agfx-present");
        if (!r) {
            s->render_started = true;
            s->present_started = true;
            return 0;
        }
    }
    pthread_mutex_lock(&s->render_lock);
    s->render_stop = true;
    pthread_cond_broadcast(&s->render_cond);
    pthread_mutex_unlock(&s->render_lock);
    for (int i = 0; i < started; i++) {
        pthread_join(s->render_threads[i], NULL);
    }
    pvg_log(s, "[uniq-vgpu-ml][ERROR] display workers: the %s worker's launch failed (%s); the %d render worker(s) "
            "it followed were stopped and joined, none runs\n", started < PVG_RENDER_THREADS ? "render" : "present",
            strerror(-r), started);
    return r;
}

/* warm-swap backing helpers (defined with the v3 ops below). */
static const pvg_backing_v1 pvg_builtin_A;
static void pvg_apply_backing(PvgState *s, const pvg_backing_v1 *b);

static int pvg_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    PvgState *s;
    pthread_condattr_t cattr;
    size_t max_frame;
    PvgModeCall mode = { 0 };
    int r;

    if (g) {
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] one device per process\n");
        return -EBUSY;
    }
    s = g_new0(PvgState, 1);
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
    s->panel_modes = true;                            /* L130 PANEL-MODES-01 */
    s->fw_vendor_id = s->fw_device_id = UINT32_MAX;   /* "not given" */
    r = pvg_parse_args(s, args);
    if (!r && s->fw_identity && (s->fw_vendor_id == UINT32_MAX || s->fw_device_id == UINT32_MAX)) {
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] fw-vendor-id and fw-device-id go together\n");
        r = -EINVAL;
    }
    if (r) {
        g_free(s->gpu_selector);
        g_free(s->scaler_sock);
        g_free(s);
        return r;
    }
    /* B13-G1-GPU-SELECT-01: the first Session's GPU; setup runs before any QMetal thread exists */
    if (!env || env->size < offsetof(qdp_host_env, host_ops) + sizeof(env->host_ops) ||
        !env->host_ops || env->host_ops->size < offsetof(qdp_host_ops, log) + sizeof(env->host_ops->log) ||
        !env->host_ops->irq_trigger || !env->host_ops->frame_ready ||
        !env->host_ops->cursor_changed || !env->host_ops->log) {
        fprintf(stderr, "[uniq-vgpu-ml] [ERROR] the host provides no qdp v2 host services "
                "(irq_trigger, frame_ready, cursor_changed, log)\n");
        g_free(s);
        return -ENOTSUP;
    }
    s->host_ops = env->host_ops;
    s->vfu = ctx;
    s->vram_size = (uint64_t)s->vram_size_mb << 20;
    g = s;
    pvg_diag_mmio_roundtrip = getenv("QMU_DIAG_MMIO_ROUNDTRIP") != NULL;
    {
        const char *all = getenv("QMU_DIAG_MMIO_ALL");
        pvg_diag_mmio_all = all && all[0] && strcmp(all, "0") != 0;
    }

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

    pvg_memory_init(&s->mem);
    pthread_mutex_init(&s->backing_lock, NULL);
    pvg_apply_backing(s, &pvg_builtin_A);   /* boot backend A */
    pthread_mutex_init(&s->irq_lock, NULL);
    s->irq_gate = PVG_IRQ_DROP;   /* opened when setup returns */
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);   /* pvg_cond_timedwait_ms deadlines are monotonic */
    pthread_cond_init(&s->redrive_cond, &cattr);
    pthread_condattr_destroy(&cattr);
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

    max_frame = MAX((size_t)s->display_width * s->display_height,
                    MAX((size_t)1440 * 1080, (size_t)1280 * 1024)) * 4;
    r = pvg_scanout_init(s, max_frame);
    if (r) {
        goto fail;
    }
    pvg_slots_output_init(s);   /* L118 U6b-1: each slot's buffers start empty (allocated at its first mode) */
    r = pvg_start_thread(&s->loop_thread, pvg_loop_thread, s, "agfx-main");
    if (r) {
        goto fail;
    }
    s->loop_started = true;
    r = pvg_scanout_final_start(s);
    if (r) {
        goto fail;
    }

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
    }

    r = pvg_create_session(s);
    if (r) {
        goto fail;
    }

    r = pvg_start_display_workers(s);
    if (r) {
        goto fail;
    }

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
    if (s->irq_mode != PVG_IRQ_MODE_MSI) {
        /* D-INTX-EXTERNAL-LEVEL-OVERWRITE B: the timed INTx re-drive (irq= intx|auto only).  Without it the device
         * still works with part A only (a re-drive at every raise while asserted); a start failure is logged. */
        pthread_mutex_lock(&s->irq_lock);
        s->redrive_started = pvg_start_thread(&s->redrive_thread, pvg_intx_redrive_thread, s, "agfx-intx-redrive") == 0;
        if (s->redrive_started) {
            pthread_detach(s->redrive_thread);   /* it ends by itself at PVG_IRQ_DROP; nothing joins it */
        }
        pthread_mutex_unlock(&s->irq_lock);
        if (!s->redrive_started) {
            pvg_log(s, "[uniq-vgpu-ml][WARN] intx: the timed re-drive worker did not start (re-drive at raises only)\n");
        }
    }
    pvg_atomic_set(&s->host_open, 1);
    /* DISP-D1 knob state, once, AFTER host_open: pvg_log() only enqueues, and pvg_log_sink() routes a line to the host log only
     * once host_open is set, so a line enqueued before it reached the host log or stderr depending on when the log thread drained
     * it (D-QDEV-SELFTEST-DISPD1-LOG-RACE: a faster session create lost the race every time). Enqueued here it always reaches the
     * host log. (The scanout is set up earlier in realize; the values are unchanged.) */
    pvg_log(s, "[uniq-vgpu-ml][display] DISP-D1 dest=%d dmabuf=%d final_release=%d (UVG_DISP_D1_DEST)\n",
            pvg_disp_d1_dest_enabled(), s->scan.dmabuf_fd, pvg_qvt->display_frame_attach_destination_notify != NULL);
    pvg_scaler_open(s);   /* D-MIRROR-PANEL-FREEZE B2: scaler-sock= */
    *priv = s;
    return 0;

fail:
    /* A failed setup ends the host process (qdev-host exits); threads and
     * the Session are left to process exit rather than torn down here. */
    pvg_log(s, "[uniq-vgpu-ml] [ERROR] realize failed: %s\n", strerror(-r));
    pvg_log_stop(s);
    return r;
}

/* =========================================================== qdp ops */
static void pvg_teardown(void *priv)
{
    PvgState *s = priv;

    if (!s) {
        return;
    }
    pvg_scaler_close(s);   /* D-MIRROR-PANEL-FREEZE B2: no transform from here on */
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
    s->scan.owed_frame = s->scan.owed_mode = false;   /* KMS-ZC-FLIP-01: the mode is published again after this */
    pvg_scanout_clear_sleep(s, "display released");    /* DISP-SLEEP-HANDLER-01 R3 */
    pvg_atomic_set(&s->pending_frames, 0);
    if (s->deferred_frame_owner.state) {
        PvgHostWork owner = s->deferred_frame_owner;

        memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
        pvg_host_work_unref(&owner);
    }
    pvg_slots_release_all(s, "device reset");   /* L118 U6b-1: every slot's display ends too */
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
        for (int i = 0; i < PVG_RENDER_THREADS; i++) {
            pthread_join(s->render_threads[i], NULL);   /* drains queued jobs first */
        }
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

/* pvg_qmetal_device_reset's outcomes besides the qmu_status the Session returned (qmu_status values are >= 0) */
enum {
    PVG_RESET_NO_ENTRY = -1,      /* this libmlapi has no qmu_session_reset_for_device_reset */
    PVG_RESET_STOPPED = -2,       /* the device is stopped (stop phase, no Session or no host work) */
    PVG_RESET_UNAVAILABLE = -3,   /* an earlier reset was refused and no successor Session is installed */
};

/* The QMetal PGDevice-reset boundary for a guest-visible device reset.  Runs under host-work admission like an MMIO
 * access and returns the Session's qmu_status, or a PVG_RESET_* outcome when no Session reset was made.
 * D-QDEV-RESET-FAILED-REARM: the reference reset cannot fail (-[PGDevice reset], host decompile
 * ParavirtualizedGraphics-host-lc.c 50724-50743); its closest terminal is a refusal to the caller with nothing
 * served (25G83 -[_PGDevice willResume...] 0x22c75ba18).  So a failure here is no longer followed by the identity
 * re-arm: pvg_reset refuses the reset and leaves the device unavailable (QMU_NOT_SUPPORTED, the native_eeee_source
 * hold, keeps today's re-arm; its change needs its own ruling). */
static int pvg_qmetal_device_reset(PvgState *s, vfu_reset_type_t type)
{
    PvgResetCall call = { .state = s, .status = QMU_INVALID_ARGUMENT };
    PvgHostWork owner;

    if (!qmu_session_reset_for_device_reset) {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] type=%d: this libmlapi has no "
                "qmu_session_reset_for_device_reset; the PGDevice reset is NOT applied\n", (int)type);
        return PVG_RESET_NO_ENTRY;
    }
    if (__atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE)) {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] type=%d: the device is unavailable (reason=%s, an earlier refused "
                "reset or failed reload); QMetal reset not applied\n", (int)type, pvg_unavailable_reason(s));
        return PVG_RESET_UNAVAILABLE;
    }
    if (!pvg_mmio_admit(s, &owner)) {
        pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] type=%d: device stopped, QMetal reset not applied\n",
                (int)type);
        return PVG_RESET_STOPPED;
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
    /* D-TEARDOWN: QMetal's reset may replace its Vulkan context (H-DEVLOST-B); no DISP-D1 destination call meanwhile */
    pvg_scanout_d1_close(s);
    pvg_host_work_invoke(&owner, pvg_qmetal_device_reset_call, &call);
    pvg_scanout_d1_open(s);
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
    return (int)call.status;
}

static int pvg_reset(void *priv, vfu_reset_type_t type)
{
    PvgState *s = priv;

    if (s) {
        pthread_mutex_lock(&s->irq_lock);
        pvg_irq_line_reset(&s->irq_line);
        pthread_mutex_unlock(&s->irq_lock);
    }

    if (type == VFU_RESET_LOST_CONN) {
        pvg_log(s, "[uniq-vgpu-ml] client connection lost: stopping the device\n");
        /* D-MIRROR-PANEL-FREEZE B2 (audit decision 20261219T135556Z finding 2): scaler ingress closed before the stop
         * phase, as on teardown (a transform in execution is answered before its host work ends) */
        pvg_scaler_close(s);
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
        const int status = pvg_qmetal_device_reset(s, type);

        if (status != QMU_OK && status != QMU_NOT_SUPPORTED) {
            /* D-QDEV-RESET-FAILED-REARM: the Session cannot serve the guest.  Refused to the reset caller: libvfio-user
             * answers VFIO_USER_DEVICE_RESET with this errno and fails an FLR's config write with it (third_party
             * libvfio-user.c device_reset / handle_request, pci_caps.c handle_px_pxdc_write); QEMU's vfio-user client
             * reports it and goes on (hw/vfio-user/device.c vfio_user_device_reset, hw/vfio/pci.c
             * vfio_pci_write_config).  No re-arm; guest MMIO stays refused (pvg_mmio_admit) until a successor Session
             * serves the guest (a reload's successful terminal, pvg_successor_available); the Session itself is left
             * as it is (it already refuses guest work). */
            /* an unavailable device keeps the reason it became unavailable for (a refused reset or a failed reload) */
            const char *reason = __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE) ? pvg_unavailable_reason(s)
                                                                                          : "reset_failed";

            pvg_device_unavailable(s, reason);
            pvg_log(s, "[uniq-vgpu-ml][reset][ERROR] DEVICE_RESET_LIFECYCLE type=%d qmu_status=%d%s "
                    "phase=device_unavailable reason=%s: the QMetal Session cannot serve the guest; the firmware "
                    "identity is not re-armed; %s\n", (int)type, status,
                    status == PVG_RESET_NO_ENTRY      ? " (no qmu_session_reset_for_device_reset)"
                    : status == PVG_RESET_STOPPED     ? " (device stopped)"
                    : status == PVG_RESET_UNAVAILABLE ? " (the device is unavailable)"
                                                      : "",
                    reason,
                    status == PVG_RESET_STOPPED ? "the stopped device serves no guest"
                                                : "a successor Session (device-reload) is required");
            errno = EIO;
            return -1;
        }
        pvg_fw_identity_rearm(s, type == VFU_RESET_DEVICE ? "device reset" : "FLR");
    }
    return 0;
}

/* qdp v8 get_scanout_state: the buffer, its publication's number and whether it is the picture the host waits for (L178:
 * front_wake), all of one moment: a new mode or a newer frame is before all three or after them */
static bool pvg_get_scanout_state(void *priv, qdp_scanout *out, qdp_scanout_state *state)
{
    PvgState *s = priv;
    PvgScanout *sc = &s->scan;
    unsigned freed = 0;
    uint32_t last = 0;

    memset(out, 0, sizeof(*out));
    memset(state, 0, sizeof(*state));
    pthread_mutex_lock(&sc->lock);
    state->seq = sc->seq;
    out->fd = sc->fd;
    /* DISP-SLEEP-HANDLER-01 R3: an asleep display has no surface (pvg_display_sleep); custody stays as fetched. */
    if (sc->front >= 0 && sc->width && sc->height && !sc->sleeping) {
        if (sc->front != sc->held || sc->held_gen != sc->gen) {   /* KMS-ZC-FLIP-01: the previous fetch may still be on screen */
            sc->prev_held = sc->held;
            sc->prev_held_gen = sc->held_gen;
            sc->held = sc->front;
            sc->held_gen = sc->gen;
            freed = pvg_scanout_reap_locked(s);   /* r3: a retired generation neither fetch uses any more */
            last = sc->last_freed_gen;
            pvg_scanout_queue_owed_locked(s);  /* the one fetched before prev_held is free now */
        }
        out->enabled = true;
        state->fresh = sc->front_wake == sc->wakes && !pvg_output_stopped(s);
        out->offset = (uint32_t)((size_t)sc->front * sc->slot_size);
        out->width = sc->width;
        out->height = sc->height;
        out->stride = sc->stride;
        out->pixman_format = PIXMAN_x8r8g8b8;
    }
    sc->fetched_width = out->width;
    sc->fetched_height = out->height;
    pthread_mutex_unlock(&sc->lock);
    pvg_scanout_log_freed(s, freed, last);
    return true;
}

static bool pvg_get_scanout(void *priv, qdp_scanout *out)
{
    qdp_scanout_state state;

    return pvg_get_scanout_state(priv, out, &state);
}

/* D-CURSOR-1X-EDGE (apple-virgl L61, UVG-CURSOR-SPACE-01), host main loop: the display mode the PG cursor position is
 * in, when this plugin installed the guest's only mode - an accepted ui_info list (written on this loop), else
 * display-ppi's VZ single timing (D-ARM64-DISPLAY-SINGLE-TIMING, fixed at argument parsing).  Without either the guest
 * chooses among QMetal's configured list: false, and the reference's semantics stand (apple-gfx.m hands
 * cursorPosition to dpy_mouse_set as console pixels). */
static bool pvg_cursor_mode(const PvgState *s, uint32_t *w, uint32_t *h)
{
    if (s->ui_info_accepted) {
        *w = s->ui_info_last.width;
        *h = s->ui_info_last.height;
        return true;
    }
    if (s->display_ppi) {
        *w = s->display_width;
        *h = s->display_height;
        return true;
    }
    return false;
}

static bool pvg_get_cursor(void *priv, qdp_cursor *out)
{
    PvgState *s = priv;
    PvgCursor *c = &s->cursor;
    uint32_t mode_w = 0, mode_h = 0, scan_w, scan_h;

    memset(out, 0, sizeof(*out));
    (void)pvg_cursor_mode(s, &mode_w, &mode_h);
    pthread_mutex_lock(&s->scan.lock);   /* the last scanout get_scanout() handed the host */
    scan_w = s->scan.fetched_width;
    scan_h = s->scan.fetched_height;
    pthread_mutex_unlock(&s->scan.lock);
    pthread_mutex_lock(&c->lock);
    if (c->defined && c->data) {
        size_t n = (size_t)c->width * c->height;
        int32_t px = c->x, py = c->y;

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
        /* PVG reports the pointer (hot spot) position, in the pixels of the guest's display mode; a qdp cursor is in
         * scanout pixels, as are the guest's glyph and its hotspot (a 1x scaled mode: a 1x glyph) */
        pvg_display_mode_point_to_scanout(mode_w, mode_h, scan_w, scan_h, &px, &py);
        out->x = px - (int32_t)c->hot_x;
        out->y = py - (int32_t)c->hot_y;
    }
    pthread_mutex_unlock(&c->lock);
    return true;
}

/* qdp v6 get_cursor_port (L152 DISP-SLOT-CURSOR-01), host main loop: slot `port`'s cursor plane.  The serial and
 * visibility are reported with or without an image (a released slot: a new serial, no pixels, not visible).
 * L177 D-SLOT-CURSOR-SPACE: the slot's pointer position (the port's +0xe00) is in the pixels of the timing the guest
 * selected for that display, its scanout is the presented surface (QMetal's mode_change size), and a qdp cursor is in
 * scanout pixels, as are the glyph and its hotspot.  The guest never reports its timing; the plugin knows it when it
 * installed the slot's only timing (pvg_display_attach under display-ppi, the VZ shape): then the point is mapped into
 * the scanout last handed the host, as port 0's (pvg_display_mode_point_to_scanout).  Without display-ppi (even with a
 * one-mode attach) or with more than one installed mode the reference pass-through stands (the guest's timing is not
 * the plugin's; QMAC 20261223T094840Z finding 1). */
static bool pvg_get_cursor_port(void *priv, uint32_t port, qdp_cursor *out)
{
    PvgState *s = priv;
    PvgCursor *c;
    PvgSlotScanout *sc;
    uint32_t mode_w = 0, mode_h = 0, scan_w, scan_h;
    int32_t px, py;

    memset(out, 0, sizeof(*out));
    if (!pvg_slot_cursor_port_ok(s, port)) {
        return false;
    }
    /* display-ppi only: there the one installed mode is the plugin's VZ single timing (pvg_display_attach); without it
     * a one-mode attach is a host list like any other (display-verb.c), the reference-QEMU shape: pass-through */
    if (s->display_ppi && s->slots[port].attached && s->slots[port].nmodes == 1) {   /* host main loop state */
        mode_w = s->slots[port].modes[0].width;
        mode_h = s->slots[port].modes[0].height;
    }
    sc = &s->slot_out[port].scan;
    pthread_mutex_lock(&sc->lock);
    scan_w = sc->fetched_width;
    scan_h = sc->fetched_height;
    pthread_mutex_unlock(&sc->lock);
    c = &s->slot_cursor[port];
    pthread_mutex_lock(&c->lock);
    out->visible = c->visible;
    out->serial = c->serial;
    if (c->defined && c->data) {
        size_t n = (size_t)c->width * c->height;

        if (c->host_copy_len < n) {
            g_free(c->host_copy);
            c->host_copy = g_new(uint32_t, n);
            c->host_copy_len = n;
        }
        memcpy(c->host_copy, c->data, n * sizeof(uint32_t));
        out->width = c->width;
        out->height = c->height;
        out->hot_x = c->hot_x;
        out->hot_y = c->hot_y;
        out->pixels = c->host_copy;
    }
    px = c->x;
    py = c->y;
    pvg_display_mode_point_to_scanout(mode_w, mode_h, scan_w, scan_h, &px, &py);
    out->x = px - (int32_t)out->hot_x;
    out->y = py - (int32_t)out->hot_y;
    pthread_mutex_unlock(&c->lock);
    return true;
}

/* Host main loop, before a guest memory map change. */
static int pvg_quiesce(void *priv)
{
    PvgState *s = priv;

    pvg_irq_hold(s);
    pvg_memory_quiesce(s);
    return 0;
}

static void pvg_resume(void *priv)
{
    PvgState *s = priv;

    pvg_memory_resume(s);
    pvg_irq_release(s);
}

static void pvg_dma_register(void *priv, const qdp_dma_region *region)
{
    pvg_memory_dma_register(priv, region);
}

static void pvg_dma_unregister(void *priv, const qdp_dma_region *region)
{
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
 *   above, 200 Hz cannot exceed the clock (the largest, 16384x1024, is 5817145
 *   units and reaches it from 576.820 Hz); it is checked before the rate, so
 *   that it stays in force if the rate's bound moves. The guest
 *   compares the clock truncated to 32 bits; the full value is compared here,
 *   since the DisplayID field holds only 24 bits;
 * - 60..200 Hz (DISPLAY-RATES-01, pvg-display-size.h): both guest drivers take
 *   the VBL period from the mode, the eee1 kext from 5 ms up. */
static const char *pvg_ui_info_refusal(const qdp_ui_info *in)
{
    if (in->flags) {
        return "unknown flags";
    }
    /* L130: the size, pixel, clock and rate limits are shared with the panel's list (pvg-display-size.c) */
    return pvg_display_mode_refusal(in->width, in->height, in->refresh_mhz);
}

/* X86-SCALED-MODES-01 (pvg-display-size.h): a UI size request gives an x86 guest (4 KiB guest pages: the x86
 * AppleParavirtGPU framebuffer or the eee1 kext, which show only the host's modes) the request plus the guest OS's
 * scaled sizes; an arm64 guest (16 KiB pages) keeps VZ's one timing (D-ARM64-DISPLAY-SINGLE-TIMING). */
static bool pvg_ui_info_x86_scaled(const PvgState *s)
{
    return s->guest_page_shift == 12;
}

typedef struct PvgModeListCall {
    PvgState *state;
    qmu_display_mode modes[QMU_DISPLAY_MODE_LIST_MAX];   /* L130: a panel's list (at most 128); an x86 UI list (L177) */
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
 * (VZ's one mode, D-ARM64-DISPLAY-SINGLE-TIMING)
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

    r = pvg_display_configured_install(s->display_width, s->display_height, s->display_ppi, pvg_display_hz(s),
                                       call.modes, &call.count, &call.settings);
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
    pvg_log(s, "[uniq-vgpu-ml][display] display-ppi=%u: configured list [%ux%u] (%s), "
            "%.1fx%.1f mm, %.3f Hz\n", s->display_ppi, s->display_width, s->display_height,
            s->display_ppi ? "VZ's single timing" : "and two more", (double)call.settings.size_mm_width,
            (double)call.settings.size_mm_height, call.modes[0].refresh_hz);
    return 0;
}

/* a request as the guest's list takes it: no rate asked = the display's for the size asked (DISPLAY-RATES-01) */
static qdp_ui_info pvg_ui_info_resolved(const PvgState *s, const qdp_ui_info *in)
{
    qdp_ui_info r = *in;

    if (!r.refresh_mhz) {
        r.refresh_mhz = (uint32_t)(pvg_display_size_rate(s, r.width, r.height) * 1000.0 + 0.5);
    }
    return r;
}

/* The guest's list for a request as asked.  Without a rate in it each of an x86 guest's scaled sizes has the display's
 * rate for that size, as the first mode has.  Returns the count, 0 as pvg_ui_info_mode_list_for_guest. */
static uint32_t pvg_ui_info_list(const PvgState *s, const qdp_ui_info *asked, qmu_display_mode *modes,
                                 qmu_display_settings *settings)
{
    const qdp_ui_info req = pvg_ui_info_resolved(s, asked);
    const uint32_t n = pvg_ui_info_mode_list_for_guest(&req, s->display_ppi, pvg_ui_info_x86_scaled(s), modes, settings);

    for (uint32_t i = 1; i < n && !asked->refresh_mhz; i++) {
        modes[i].refresh_hz = (uint32_t)(pvg_display_size_rate(s, modes[i].width, modes[i].height) * 1000.0 + 0.5) / 1000.0;
    }
    return n;
}

static bool pvg_mode_lists_equal(const PvgModeListCall *a, const PvgModeListCall *b)
{
    for (uint32_t i = 0; i < a->count && a->count == b->count; i++) {
        const qmu_display_mode *x = &a->modes[i], *y = &b->modes[i];

        if (x->width != y->width || x->height != y->height || x->refresh_hz != y->refresh_hz || x->flags != y->flags) {
            return false;
        }
    }
    return a->count == b->count;
}

/* what is offered for w x h and what the accepted panel does with it: two facts (the cap, 59.94 offered as 60) */
static char *pvg_panel_rate_text(const PvgState *s, uint32_t w, uint32_t h, double hz)
{
    const qdp_display_attach a = pvg_panel_rates(s);
    qdp_display_mode m;

    if (pvg_display_panel_shows(&a, w, h, &m) != 0) {
        return g_strdup_printf("%ux%u @ %.3f Hz; no panel", w, h, hz);
    }
    return g_strdup_printf("%ux%u @ %.3f Hz; the panel shows it at %ux%u @ %.3f Hz%s", w, h, hz, m.width, m.height,
                           m.refresh_hz, m.refresh_hz > PVG_DISPLAY_HZ_MAX ? " (above the guest's cap of 200 Hz)" : "");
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
    qdp_ui_info last;

    if (s->panel_have) {
        /* L130 PANEL-MODES-01: the panel's list is the client's list in force (it superseded any UI request) */
        if (!qmu_display_set_mode_list || !s->qmu_dev) {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s has no qmu_display_set_mode_list: the panel's mode list "
                    "(%u mode(s)) is not re-installed\n", who, s->panel_count);
            return -ENOSYS;
        }
        memcpy(call.modes, s->panel_list, sizeof(call.modes[0]) * s->panel_count);
        call.count = s->panel_count;
        call.settings = s->panel_settings;
        owner = pvg_host_work_ref(s, true);
        pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
        pvg_host_work_unref(&owner);
        if (call.status != QMU_OK) {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s: re-install of the panel's mode list (%u mode(s)): "
                    "status %d\n", who, s->panel_count, (int)call.status);
            return -EIO;
        }
        pvg_log(s, "[uniq-vgpu-ml][reload] %s: the panel's mode list (%u mode(s), first %ux%u) re-installed\n", who,
                s->panel_count, s->panel_list[0].width, s->panel_list[0].height);
        return 0;
    }
    if (!s->ui_info_accepted) {
        return 0;
    }
    if (!qmu_display_set_mode_list || !s->qmu_dev) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s has no qmu_display_set_mode_list: the accepted "
                "ui_info mode list %ux%u is not re-installed\n", who, s->ui_info_last.width,
                s->ui_info_last.height);
        return -ENOSYS;
    }
    last = pvg_ui_info_resolved(s, &s->ui_info_last);
    call.count = pvg_ui_info_list(s, &s->ui_info_last, call.modes, &call.settings);
    if (!call.count) {
        call.count = 1;   /* not reached: the request was accepted with the same inputs */
    }
    owner = pvg_host_work_ref(s, true);
    pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
    pvg_host_work_unref(&owner);
    if (call.status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s: re-install of the ui_info mode list %ux%u: "
                "status %d\n", who, s->ui_info_last.width, s->ui_info_last.height, (int)call.status);
        return -EIO;
    }
    pvg_log(s, "[uniq-vgpu-ml][reload] %s: ui_info mode list [%ux%u @ %u mHz] re-installed (%u mode(s))\n", who,
            last.width, last.height, last.refresh_mhz, call.count);
    return 0;
}

static int pvg_ui_info(void *priv, const qdp_ui_info *info)
{
    PvgState *s = priv;
    qdp_ui_info asked, req, last;
    PvgModeListCall call = { .state = s };
    PvgHostWork owner;
    const char *reason;
    bool mm_given;

    if (!s || !info || info->size < sizeof(qdp_ui_info)) {
        return -EINVAL;
    }
    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.width = info->width;
    req.height = info->height;
    mm_given = info->width_mm && info->height_mm;
    req.width_mm = mm_given ? info->width_mm : 0;
    req.height_mm = mm_given ? info->height_mm : 0;
    req.refresh_mhz = info->refresh_mhz;
    req.flags = info->flags;
    asked = req;
    req = pvg_ui_info_resolved(s, &asked);
    if (!s->display_modes_follow) {
        pvg_log(s, "[uniq-vgpu-ml][display] ui_info %ux%u not followed (display-modes=fixed)\n",
                req.width, req.height);
        return -ENOTSUP;
    }
    if (s->panel_have) {
        /* L130 PANEL-MODES-01: the attached panel's list is the display's (reference QEMU apple-gfx.m: a configured
         * list, no ui_info handler); a UI window shows the panel's output scaled */
        pvg_log(s, "[uniq-vgpu-ml][display] ui_info %ux%u not followed: the panel's list (%u mode(s), first %ux%u) is "
                "in force\n", req.width, req.height, s->panel_count, s->panel_list[0].width, s->panel_list[0].height);
        return -ENOTSUP;
    }
    reason = pvg_ui_info_refusal(&req);
    if (!reason) {
        call.count = pvg_ui_info_list(s, &asked, call.modes, &call.settings);
        if (!call.count) {
            reason = "a physical size above the display page's 65535 mm at display-ppi";
        }
    }
    if (reason) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] ui_info %ux%u %ux%umm %u mHz refused: %s\n",
                req.width, req.height, req.width_mm, req.height_mm, req.refresh_mhz, reason);
        return -EINVAL;
    }
    last = pvg_ui_info_resolved(s, &s->ui_info_last);
    if (s->ui_info_accepted && !memcmp(&req, &last, sizeof(req))) {
        PvgModeListCall now = { .state = s };

        now.count = pvg_ui_info_list(s, &s->ui_info_last, now.modes, &now.settings);
        if (pvg_mode_lists_equal(&now, &call)) {
            s->ui_info_last = asked;   /* the same list; "60" and "the display's rate" part at the next panel */
            return QDP_UI_INFO_UNCHANGED;
        }
    }
    if (!qmu_display_set_mode_list) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] ui_info %ux%u refused: this libmlapi has "
                "no qmu_display_set_mode_list\n", req.width, req.height);
        return -ENOTSUP;
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS: -ENODEV (qdev-host: "err WxH refused: No such device", Display1.Error.Failed),
     * nothing accepted */
    if (pvg_ingress_refused(s, PVG_INGRESS_UI_INFO) || s->retired || !s->qmu_dev) {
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
    s->ui_info_last = asked;
    s->ui_info_accepted = true;
    pvg_log(s, "[uniq-vgpu-ml][display] ui_info: mode list [%ux%u @ %u mHz], %.1fx%.1f mm%s\n",
            req.width, req.height, req.refresh_mhz, (double)call.settings.size_mm_width,
            (double)call.settings.size_mm_height,
            mm_given ? "" : s->display_ppi ? " (display-ppi)" : " (4.8 px/mm policy)");
    if (s->panel_nrates) {
        char *text = pvg_panel_rate_text(s, req.width, req.height, call.modes[0].refresh_hz);

        pvg_log(s, "[uniq-vgpu-ml][display] ui_info: the timing in force: %s\n", text);
        g_free(text);
    }
    if (call.count > 1) {
        pvg_log(s, "[uniq-vgpu-ml][display] ui_info: + %u x86 scaled sizes %ux%u .. %ux%u (X86-SCALED-MODES-01)\n",
                call.count - 1, call.modes[1].width, call.modes[1].height, call.modes[call.count - 1].width,
                call.modes[call.count - 1].height);
    }
    return 0;
}

/* =================================================== guest display slots (L118 U6a, qdp v5)
 * display-ports=N gives the device N display ports; ports 1..N-1 are slots whose client display the host connects
 * and disconnects at runtime (the VM's per-connector display process, through the control socket's "display <k>
 * attach|detach").  QMetal's attach/detach (DISP-PORT-ATTACH-01) are called on the host main loop, outside any MMIO
 * dispatch, inside the plugin's host work, as qmu_display_set_mode_list is (pvg_ui_info).  The plugin is each slot's
 * client: what it last attached is its state, applied to every new Session (QMetal starts every port attached;
 * realize empties each slot, a reload re-attaches or empties it).  D-L165-SLOT-REATTACH: a request made while the
 * device is unavailable but recoverable is kept and applied by the slot replay of the reload that recovers it. */
typedef struct PvgSlotCall {
    PvgState *state;
    uint32_t port;
    enum { PVG_SLOT_GET, PVG_SLOT_ATTACH, PVG_SLOT_DETACH } op;
    const struct PvgDisplaySlot *slot;
    bool attached;
    qmu_status status;
} PvgSlotCall;

static void pvg_slot_call(void *opaque)
{
    PvgSlotCall *c = opaque;
    qmu_session *q = c->state->qmu_dev;

    switch (c->op) {
    case PVG_SLOT_GET:
        c->status = qmu_display_get_attached(q, c->port, &c->attached);
        break;
    case PVG_SLOT_ATTACH:
        c->status = qmu_display_attach(q, c->port, c->slot->modes, c->slot->nmodes, &c->slot->desc);
        break;
    case PVG_SLOT_DETACH:
        c->status = qmu_display_detach(q, c->port);
        break;
    }
}

static qmu_status pvg_slot_invoke(PvgState *s, PvgSlotCall *c)
{
    PvgHostWork owner = pvg_host_work_ref(s, true);

    if (!owner.work) {
        return QMU_ERROR;
    }
    c->state = s;
    c->status = QMU_ERROR;
    pvg_host_work_invoke(&owner, pvg_slot_call, c);
    pvg_host_work_unref(&owner);
    return c->status;
}

static bool pvg_slot_valid(const PvgState *s, uint32_t port)
{
    return port >= 1 && port < s->display_ports && port < 16;
}

/* Disconnects `port` when QMetal has a display on it: 0, or -EIO */
static int pvg_slot_empty(PvgState *s, uint32_t port, bool *was)
{
    PvgSlotCall get = { .port = port, .op = PVG_SLOT_GET };
    PvgSlotCall det = { .port = port, .op = PVG_SLOT_DETACH };

    if (pvg_slot_invoke(s, &get) != QMU_OK) {
        return -EIO;
    }
    if (was) {
        *was = get.attached;
    }
    if (get.attached && pvg_slot_invoke(s, &det) != QMU_OK) {
        return -EIO;
    }
    return 0;
}

/* L118 U6a R2 test support (selftest --display-ports, via dlsym): the next n slot replays fail at their attach, as a
 * QMetal refusal would (QMAC 20261207T181846Z item 2).  L124 D-UV-TEST-HOOKS-IN-PROD: only in the test-only plugin
 * (uniq-vgpu-test.so, -DUNIQ_VGPU_TEST_HOOKS); the production .so exports qdp_plugin_v1 alone (pvg_export_test). */
#ifdef UNIQ_VGPU_TEST_HOOKS
static unsigned pvg_test_slot_replay_failures;
__attribute__((visibility("default"))) void uniq_vgpu_test_fail_slot_replays(unsigned n)
{
    pvg_test_slot_replay_failures = n;
}
#endif

/* true when this slot replay attach is to fail (the test hook above); false in the production plugin */
static bool pvg_slot_replay_injected(void)
{
#ifdef UNIQ_VGPU_TEST_HOOKS
    if (pvg_test_slot_replay_failures > 0) {
        pvg_test_slot_replay_failures--;
        return true;
    }
#endif
    return false;   /* L124: no fault injection in the production plugin */
}

/* D-L165-SLOT-REATTACH (coordinator ruling 2026-12-20, S1; a revision, for the slot attach / detach entries alone, of
 * D-L165-UNAVAILABLE-HOST-INGRESS, our own contract, not reference-derived): true when the device is unavailable
 * (pvg_device_unavailable) but recoverable, i.e. not in a terminal stop: neither the quit stop (teardown, a lost client
 * connection: quit_stop_begun, with or without a Session; exiting) nor the stop phase (retired, stop_phase_done) has
 * begun.  A
 * slot request is then kept, not refused: the host's display process, told "err stopped", would not retry it before
 * its next hotplug event, and the reload that recovers the device replays the slots.  Its retry point is that
 * replay (pvg_slots_apply), not a timer.  In a terminal stop the request is refused -ENODEV, counted as a refusal,
 * and nothing is kept. */
static bool pvg_slot_keep_wanted(PvgState *s)
{
    return __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE) && !s->quit_stop_begun && !s->exiting &&
           !s->retired && !s->stop_phase_done;
}

/* the slot's desired state for the host: its kept request, else its accepted state */
static bool pvg_slot_desired_attached(const PvgState *s, uint32_t port)
{
    return s->slot_kept_valid[port] ? s->slot_kept[port].attached : s->slots[port].attached;
}

/* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: the outcome of a slot's last kept attach, as the host reads it (the backend
 * report's slot<k>_kept=pending|attached|refused; no token for none).  PvgState.slot_kept_result. */
enum { PVG_SLOT_RESULT_NONE, PVG_SLOT_RESULT_PENDING, PVG_SLOT_RESULT_ATTACHED, PVG_SLOT_RESULT_REFUSED };

/* D-L165-SLOT-REATTACH: an attach of slot PORT (NEXT, validated as an accepted one) kept while the device is
 * unavailable but recoverable.  It replaces a request kept before (the last wins).  No Session call; the accepted
 * slot (slots[port]) and its output are unchanged until the replay: the replaced display's output is released once,
 * by the recovering reload (its teardown, pvg_slots_reload_teardown, and the new Session's slot restart), so nothing
 * is queued here.  Not a refusal: not counted, one INFO line.  0. */
static int pvg_slot_keep_attach(PvgState *s, uint32_t port, const struct PvgDisplaySlot *next)
{
    const bool before = pvg_slot_desired_attached(s, port);

    /* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: a detach of the accepted display kept before this attach (directly, or
     * carried by the kept attach this one replaces) stays part of the request: refused, the slot ends empty, as after
     * the same detach and refused attach served at once (pvg_slots_apply, pvg_slots_kept_settle) */
    s->slot_kept_detach_first[port] = s->slot_kept_valid[port] &&
                                      (s->slot_kept[port].attached ? s->slot_kept_detach_first[port]
                                                                   : s->slots[port].attached);
    s->slot_kept[port] = *next;
    s->slot_kept_valid[port] = true;
    s->slot_kept_result[port] = PVG_SLOT_RESULT_PENDING;
    pvg_log(s, "[uniq-vgpu-ml][display] slot %u: attach kept while the device is unavailable (reason=%s): %u mode(s), "
            "first %ux%u, name '%s'%s; the reload that recovers the device attaches it\n", port,
            pvg_unavailable_reason(s), next->nmodes, next->modes[0].width, next->modes[0].height, next->desc.name,
            before ? "; it replaces the display requested before" : "");
    return 0;
}

/* D-L165-SLOT-REATTACH: a detach of slot PORT kept while the device is unavailable but recoverable.  -ENOTCONN when
 * no display is desired on it (nothing connected; nothing kept, no line).  A kept attach of a slot with no accepted
 * display is withdrawn; otherwise a detach is kept for the replay.  No Session call, not counted, one INFO line.
 * 0 or -ENOTCONN. */
static int pvg_slot_keep_detach(PvgState *s, uint32_t port)
{
    if (!pvg_slot_desired_attached(s, port)) {
        return -ENOTCONN;
    }
    s->slot_kept_detach_first[port] = false;
    s->slot_kept_result[port] = PVG_SLOT_RESULT_NONE;   /* SLOT-REPLAY-REFUSED: no kept attach's outcome to read */
    if (s->slots[port].attached) {
        memset(&s->slot_kept[port], 0, sizeof(s->slot_kept[port]));   /* attached false: a detach */
        s->slot_kept_valid[port] = true;
    } else {
        s->slot_kept_valid[port] = false;
    }
    pvg_log(s, "[uniq-vgpu-ml][display] slot %u: detach kept while the device is unavailable (reason=%s): %s\n", port,
            pvg_unavailable_reason(s),
            s->slot_kept_valid[port] ? "the reload that recovers the device detaches its display"
                                     : "the attach kept before is withdrawn; nothing to apply");
    return 0;
}

/* D-L165-SLOT-REATTACH r2: what a Session's slot replay did with a kept request (PvgState.slot_kept_outcome) */
enum { PVG_SLOT_KEPT_NONE, PVG_SLOT_KEPT_DETACHED, PVG_SLOT_KEPT_ATTACHED, PVG_SLOT_KEPT_REFUSED };

/* Every slot of the current Session made the plugin's: empty, or its last attach again.  D-L165-SLOT-REATTACH: a
 * request kept while the device was unavailable (pvg_slot_keep_attach / _detach) is given to this Session first, as
 * the normal request is (pvg_display_attach / _detach): its detach leaves the slot empty; its attach, accepted, is the
 * slot's display; refused, the slot gets its accepted display again below, or none, as after a refused attach.
 * D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: refused, a kept attach that carries a kept detach of the accepted display
 * (slot_kept_detach_first) leaves the slot empty: the same detach and refused attach served at once do.
 * r2 (audit REWORK 20261220T030727Z): this Session may still fail to serve (the rest of its setup, the state hand-over,
 * the worker restart), so the replay only records what it did (slot_kept_outcome[k]): the request stays kept, slots[k]
 * stays the accepted state, and no terminal line is logged here.  pvg_slots_kept_settle settles it at the reload's
 * terminal: applied (slots[k] following it) or dropped (ERROR line) when the reload serves, still kept when it ends
 * unavailable.  0, or -EIO. */
static int pvg_slots_apply(PvgState *s, const char *who)
{
    uint32_t attached = 0;

    memset(s->slot_kept_outcome, PVG_SLOT_KEPT_NONE, sizeof(s->slot_kept_outcome));
    for (uint32_t k = 1; k < s->display_ports && k < 16; k++) {
        PvgSlotCall at = { .port = k, .op = PVG_SLOT_ATTACH, .slot = &s->slots[k] };

        if (pvg_slot_empty(s, k, NULL) != 0) {
            pvg_log(s, "[uniq-vgpu-ml][display][ERROR] %s: slot %u could not be emptied\n", who, k);
            return -EIO;
        }
        if (s->slot_kept_valid[k]) {
            const struct PvgDisplaySlot *req = &s->slot_kept[k];
            PvgSlotCall kept = { .port = k, .op = PVG_SLOT_ATTACH, .slot = req };
            bool injected;

            if (!req->attached) {
                s->slot_kept_outcome[k] = PVG_SLOT_KEPT_DETACHED;
                continue;
            }
            injected = pvg_slot_replay_injected();
            if (!injected && pvg_slot_invoke(s, &kept) == QMU_OK) {
                s->slot_kept_outcome[k] = PVG_SLOT_KEPT_ATTACHED;
                attached++;
                continue;
            }
            s->slot_kept_outcome[k] = PVG_SLOT_KEPT_REFUSED;
            s->slot_kept_status[k] = (int32_t)kept.status;
            s->slot_kept_injected[k] = injected;
            if (s->slot_kept_detach_first[k]) {
                continue;   /* SLOT-REPLAY-REFUSED: the detach kept before it applies; no fall-back display */
            }
        }
        if (s->slots[k].attached) {
            const bool injected = pvg_slot_replay_injected();

            if (injected || pvg_slot_invoke(s, &at) != QMU_OK) {
                pvg_log(s, "[uniq-vgpu-ml][display][ERROR] %s: slot %u: its display (%u mode(s)) could not be "
                        "attached again: status %d%s\n", who, k, s->slots[k].nmodes, (int)at.status,
                        injected ? " (test-injected failure)" : "");
                /* L118 U6a R2 (QMAC 20261207T181846Z item 2): the accepted desired slot is kept (its list and
                 * descriptor too) until an accepted detach or replacement changes it: a later Session (the rollback's,
                 * or the next reload's) replays it again */
                return -EIO;
            }
            attached++;
        }
    }
    if (s->display_ports > 1) {
        pvg_log(s, "[uniq-vgpu-ml][display] %s: %u display port(s), %u of %u slot(s) with a display\n", who,
                s->display_ports, attached, s->display_ports - 1);
    }
    return 0;
}

/* D-L165-SLOT-REATTACH r2 (audit REWORK 20261220T030727Z): the kept slot requests settled at a reload's terminal (host
 * main loop, under the reload's backing_lock), from what the serving Session's replay did with them
 * (slot_kept_outcome, pvg_slots_apply).
 * SERVED (the reload's two successful-successor terminals, RELOAD OK and ROLLBACK OK, before the device is published
 * available): each kept request is consumed, as the normal request is: a detach empties slots[k]; an accepted attach
 * becomes slots[k]; a refused attach is dropped, slots[k] unchanged (that Session attached it again, or none), one
 * ERROR line, the single terminal line of SR-9.
 * Not SERVED (pvg_reload_unavailable: every exit that leaves the device unavailable, STAGE naming its step): nothing
 * is settled, whatever the failed Session did with them; each request stays kept and slots[k] stays the accepted
 * state, so the reload that recovers the device (the ruled retry point) applies them; one INFO line each.
 * A request the replay did not reach (its Session's setup failed before it, or no Session) stays kept either way. */
static void pvg_slots_kept_settle(PvgState *s, bool served, const char *stage)
{
    for (uint32_t k = 1; k < s->display_ports && k < 16; k++) {
        const uint8_t outcome = s->slot_kept_outcome[k];
        const struct PvgDisplaySlot *req = &s->slot_kept[k];

        s->slot_kept_outcome[k] = PVG_SLOT_KEPT_NONE;
        if (!s->slot_kept_valid[k]) {
            continue;
        }
        if (served && outcome == PVG_SLOT_KEPT_NONE) {
            continue;   /* not reached by a replay that returned 0 (it visits every slot); kept for the next one */
        }
        if (!served) {
            char replay[96];

            if (outcome == PVG_SLOT_KEPT_REFUSED) {
                g_snprintf(replay, sizeof replay, "refused it: status %d%s", (int)s->slot_kept_status[k],
                           s->slot_kept_injected[k] ? " (test-injected failure)" : "");
            } else {
                g_strlcpy(replay, outcome == PVG_SLOT_KEPT_NONE ? "did not reach it" : "accepted it", sizeof replay);
            }
            pvg_log(s, "[uniq-vgpu-ml][display] slot %u: the %s kept while the device is unavailable stays kept: this "
                    "reload did not recover the device (it failed at %s; its Session's slot replay %s); the reload "
                    "that recovers the device applies it\n", k, req->attached ? "attach" : "detach", stage, replay);
            continue;
        }
        s->slot_kept_valid[k] = false;
        switch (outcome) {
        case PVG_SLOT_KEPT_DETACHED:
            s->slots[k].attached = false;
            s->slot_kept_result[k] = PVG_SLOT_RESULT_NONE;
            pvg_log(s, "[uniq-vgpu-ml][display] %s: slot %u: the detach kept while the device was unavailable is "
                    "applied\n", stage, k);
            break;
        case PVG_SLOT_KEPT_ATTACHED:
            s->slots[k] = *req;
            s->slot_kept_result[k] = PVG_SLOT_RESULT_ATTACHED;
            pvg_log(s, "[uniq-vgpu-ml][display] %s: slot %u: the display kept while the device was unavailable is "
                    "attached: %u mode(s), first %ux%u, name '%s'\n", stage, k, req->nmodes, req->modes[0].width,
                    req->modes[0].height, req->desc.name);
            break;
        default:   /* PVG_SLOT_KEPT_REFUSED */
            /* SLOT-REPLAY-REFUSED: a detach kept before the attach is applied (the replay attached no fall-back) */
            if (s->slot_kept_detach_first[k]) {
                s->slots[k].attached = false;
            }
            s->slot_kept_result[k] = PVG_SLOT_RESULT_REFUSED;
            pvg_log(s, "[uniq-vgpu-ml][display][ERROR] %s: slot %u: the display kept while the device was unavailable "
                    "could not be attached (%u mode(s), first %ux%u): status %d%s; dropped, as a refused attach: the "
                    "slot keeps %s\n", stage, k, req->nmodes, req->modes[0].width, req->modes[0].height,
                    (int)s->slot_kept_status[k], s->slot_kept_injected[k] ? " (test-injected failure)" : "",
                    s->slots[k].attached ? "its previous display"
                    : s->slot_kept_detach_first[k] ? "no display (the detach kept before it is applied)" : "no display");
            break;
        }
    }
}

/* DISPLAY-RATES-01: the list in force with display-ppi: an accepted UI request's, else VZ's one timing */
static void pvg_display_ppi_list(const PvgState *s, PvgModeListCall *call)
{
    if (s->ui_info_accepted) {
        call->count = pvg_ui_info_list(s, &s->ui_info_last, call->modes, &call->settings);
    } else {
        (void)pvg_display_configured_install(s->display_width, s->display_height, s->display_ppi, pvg_display_hz(s),
                                             call->modes, &call->count, &call->settings);
    }
}

/* DISPLAY-RATES-01: with display-ppi the guest keeps VZ's one timing (D-ARM64-DISPLAY-SINGLE-TIMING), or the size a UI
 * request made of it; the panel gives it only its rate.  The panel's list is kept, so that a later UI size takes the
 * panel's rate for that size.  The list in force is worked out again, whichever it is: unchanged installs nothing,
 * changed is installed, and every re-created Session gets it (pvg_install_configured_mode_list,
 * pvg_reinstall_ui_info_mode_list).  Returns as pvg_panel_attach; a refused one keeps the panel's list before it. */
static int pvg_panel_rate(PvgState *s, const qdp_display_attach *a)
{
    PvgModeListCall before = { .state = s }, now = { .state = s };
    qdp_display_mode kept[QDP_DISPLAY_MODES_MAX];
    const uint32_t nkept = s->panel_nrates;
    double hz;
    bool changed;
    char *text;
    int r;

    if (pvg_display_panel_hz(a, s->display_width, s->display_height, &hz) != 0) {
        return -EINVAL;
    }
    if (!qmu_display_set_mode_list) {
        return -ENOTSUP;
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS, as pvg_panel_attach */
    if (pvg_ingress_refused(s, PVG_INGRESS_PANEL_ATTACH) || s->retired || !s->qmu_dev) {
        return -ENODEV;
    }
    pvg_display_ppi_list(s, &before);
    memcpy(kept, s->panel_rates, sizeof(kept));
    memcpy(s->panel_rates, a->modes, sizeof(a->modes[0]) * a->nmodes);
    s->panel_nrates = a->nmodes;
    pvg_display_ppi_list(s, &now);
    changed = !pvg_mode_lists_equal(&now, &before);
    if (changed) {
        r = s->ui_info_accepted ? pvg_reinstall_ui_info_mode_list(s, "the panel's rate")
                                : pvg_install_configured_mode_list(s);
        if (r < 0) {
            memcpy(s->panel_rates, kept, sizeof(kept));
            s->panel_nrates = nkept;
            return r;
        }
    }
    text = pvg_panel_rate_text(s, now.modes[0].width, now.modes[0].height, now.modes[0].refresh_hz);
    pvg_log(s, "[uniq-vgpu-ml][display] the panel's list (%u mode(s)) gives the one timing (display-ppi) its rate: %s%s\n",
            a->nmodes, text, changed ? "" : ", as before");
    g_free(text);
    return 0;
}

/* L130 PANEL-MODES-01: qdp v5 display_attach on port 0 - the host's description of the primary display's monitor (the
 * --kms panel; again on its "display-reconnect").  Port 0 always has its client display (QMetal starts every port
 * attached; this plugin never detaches port 0), so the monitor is not attached: its list replaces port 0's, as any
 * client list (qmu_display_set_mode_list, the port of -[_PGDisplay setModeList:]: a changed list re-arms the guest's
 * display, an identical one changes nothing), and it stays the client's list in force: a UI size request is not
 * followed while it is (pvg_ui_info), and every re-created Session gets it (pvg_reinstall_ui_info_mode_list).
 * Runs on the host main loop, as ui_info.  Returns 0; -ENOTSUP when the list is not the guest's to follow
 * (display-modes=fixed, panel-modes=off, no qmu_display_set_mode_list; display-ppi: pvg_panel_rate); -EINVAL for
 * no usable size; -ENODEV without a Session; -EIO when QMetal refuses it (nothing is in force then). */
static int pvg_panel_attach(PvgState *s, const qdp_display_attach *a)
{
    PvgModeListCall call = { .state = s };
    PvgHostWork owner;
    uint32_t dropped = 0;
    const char *off = !s->panel_modes ? "panel-modes=off" : !s->display_modes_follow ? "display-modes=fixed" : NULL;

    if (off) {
        pvg_log(s, "[uniq-vgpu-ml][display] the panel's list (%u mode(s)) not used: %s\n", a->nmodes, off);
        return -ENOTSUP;
    }
    if (s->display_ppi) {
        return pvg_panel_rate(s, a);
    }
    if (pvg_display_panel_modes(a, call.modes, &call.count, &call.settings, &dropped) != 0) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] the panel's list (%u mode(s)) refused: no size the guest can take "
                "(%u outside its limits)\n", a->nmodes, dropped);
        return -EINVAL;
    }
    if (!qmu_display_set_mode_list) {
        pvg_log(s, "[uniq-vgpu-ml][display][WARN] the panel's list refused: this libmlapi has no "
                "qmu_display_set_mode_list\n");
        return -ENOTSUP;
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS: -ENODEV (qdev-host: "err stopped"), no list kept */
    if (pvg_ingress_refused(s, PVG_INGRESS_PANEL_ATTACH) || s->retired || !s->qmu_dev) {
        return -ENODEV;
    }
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        return -ENODEV;
    }
    pvg_host_work_invoke(&owner, pvg_mode_list_call, &call);
    pvg_host_work_unref(&owner);
    if (call.status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] qmu_display_set_mode_list: the panel's list (%u mode(s), first "
                "%ux%u): status %d\n", call.count, call.modes[0].width, call.modes[0].height, (int)call.status);
        return -EIO;
    }
    memcpy(s->panel_list, call.modes, sizeof(call.modes[0]) * call.count);
    s->panel_count = call.count;
    s->panel_settings = call.settings;
    s->panel_have = true;
    s->ui_info_accepted = false;   /* superseded: the panel's list is the client's list now */
    pvg_log(s, "[uniq-vgpu-ml][display] the panel's list: %u mode(s) (of %u; %u outside the guest's limits), "
            "first %ux%u @ %.3f Hz, %.1fx%.1f mm\n", call.count, a->nmodes, dropped, call.modes[0].width,
            call.modes[0].height, call.modes[0].refresh_hz, (double)call.settings.size_mm_width, (double)call.settings.size_mm_height);
    for (uint32_t i = 0; i < call.count; i++) {
        qdp_display_mode m;

        if (pvg_display_panel_shows(a, call.modes[i].width, call.modes[i].height, &m) == 0 && m.refresh_hz > PVG_DISPLAY_HZ_MAX) {
            pvg_log(s, "[uniq-vgpu-ml][display] the panel's list: %ux%u is offered at %.3f Hz, the panel itself runs it at "
                    "%.3f Hz (above the guest's cap of 200 Hz)\n", m.width, m.height, call.modes[i].refresh_hz, m.refresh_hz);
        }
    }
    return 0;
}

static int pvg_display_attach(void *priv, uint32_t port, const qdp_display_attach *a)
{
    PvgState *s = priv;
    struct PvgDisplaySlot *next;
    PvgSlotCall at = { .port = port, .op = PVG_SLOT_ATTACH };
    bool was = false, keep;
    int r;

    if (!s || !a || a->size < sizeof(qdp_display_attach)) {
        return -EINVAL;
    }
    if (port == 0) {
        return pvg_panel_attach(s, a);
    }
    if (!pvg_slot_valid(s, port)) {
        return -ENOENT;
    }
    if (!a->modes || a->nmodes == 0 || a->nmodes > QDP_DISPLAY_MODES_MAX) {
        return -EINVAL;
    }
    if (!qmu_display_attach || !qmu_display_detach || !qmu_display_get_attached) {
        return -ENOTSUP;
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS: -ENODEV (qdev-host: "err stopped"), the slot unchanged.  D-L165-SLOT-REATTACH:
     * not while the device is unavailable but recoverable: the request, validated as any, is kept (0) below */
    keep = pvg_slot_keep_wanted(s);
    if (!keep && (pvg_ingress_refused(s, PVG_INGRESS_DISPLAY_ATTACH) || s->retired || !s->qmu_dev)) {
        return -ENODEV;
    }
    next = calloc(1, sizeof(*next));
    if (!next) {
        return -ENOMEM;
    }
    next->attached = true;
    next->nmodes = a->nmodes;
    /* the list and descriptor (pvg-display-size.c): validated completely before anything is changed */
    if (pvg_display_slot_attach(a, port, next->modes, &next->desc) != 0) {
        free(next);
        return -EINVAL;
    }
    /* L177 D-SLOT-CURSOR-SPACE: under display-ppi (VZ's shape: one timing per display, port 0's
     * D-ARM64-DISPLAY-SINGLE-TIMING) a slot is one timing too: the list's first, the connector's preferred mode
     * (qdev-disp's attach order, the mode kms-sink scales a non-exact scanout into), so the slot's cursor position,
     * in that timing's pixels, maps into its scanout (pvg_get_cursor_port).  The guest still offers its scaled modes. */
    if (s->display_ppi && next->nmodes > 1) {
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u: one timing %ux%u @ %.3f Hz of the %u offered (display-ppi: VZ's "
                "single timing per display)\n", port, next->modes[0].width, next->modes[0].height,
                next->modes[0].refresh_hz, next->nmodes);
        next->nmodes = 1;
    }
    if (keep) {
        r = pvg_slot_keep_attach(s, port, next);
        free(next);
        return r;
    }
    /* a slot already connected is replaced: disconnected first */
    if (pvg_slot_empty(s, port, &was) != 0) {
        free(next);
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u: the previous display could not be detached\n", port);
        return -EIO;
    }
    at.slot = next;
    if (pvg_slot_invoke(s, &at) != QMU_OK) {
        /* L118 U6a R2 (item 2): the request was not accepted, so the desired slot stays the previous one; a previous
         * display that was disconnected for the replacement is attached again (a failure is logged; the next Session
         * replays the kept state) */
        PvgSlotCall back = { .port = port, .op = PVG_SLOT_ATTACH, .slot = &s->slots[port] };
        const bool restored = was && s->slots[port].attached && pvg_slot_invoke(s, &back) == QMU_OK;
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u attach (%u mode(s), first %ux%u): status %d; the previous "
                "display %s\n", port, next->nmodes, next->modes[0].width, next->modes[0].height, (int)at.status,
                !was ? "was none" : restored ? "is attached again" : "could not be attached again (kept as desired)");
        free(next);
        return -EIO;
    }
    s->slots[port] = *next;
    s->slot_kept_result[port] = PVG_SLOT_RESULT_NONE;   /* SLOT-REPLAY-REFUSED: an accepted request replaces it */
    if (was) {
        pvg_slot_output_release_async(s, port);   /* L118 U6b-1: the replaced display's output ends */
    }
    pvg_log(s, "[uniq-vgpu-ml][display] slot %u %s: %u mode(s), first %ux%u @ %.3f Hz, %.0fx%.0f mm, serial %u, "
            "name '%s'\n", port, was ? "replaced" : "attached", next->nmodes, next->modes[0].width,
            next->modes[0].height, next->modes[0].refresh_hz, (double)next->desc.settings.size_mm_width,
            (double)next->desc.settings.size_mm_height, next->desc.settings.serial_num, next->desc.name);
    free(next);
    return 0;
}

static int pvg_display_detach(void *priv, uint32_t port)
{
    PvgState *s = priv;
    bool was = false;

    if (!s) {
        return -EINVAL;
    }
    if (!pvg_slot_valid(s, port)) {
        return -ENOENT;
    }
    if (!qmu_display_attach || !qmu_display_detach || !qmu_display_get_attached) {
        return -ENOTSUP;
    }
    /* D-L165-SLOT-REATTACH: kept (0) while the device is unavailable but recoverable, -ENOTCONN with nothing desired */
    if (pvg_slot_keep_wanted(s)) {
        return pvg_slot_keep_detach(s, port);
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS: -ENODEV (qdev-host: "err stopped"), the slot unchanged */
    if (pvg_ingress_refused(s, PVG_INGRESS_DISPLAY_DETACH) || s->retired || !s->qmu_dev) {
        return -ENODEV;
    }
    if (pvg_slot_empty(s, port, &was) != 0) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u detach failed\n", port);
        return -EIO;
    }
    s->slots[port].attached = false;
    if (!was) {
        return -ENOTCONN;
    }
    s->slot_kept_result[port] = PVG_SLOT_RESULT_NONE;   /* SLOT-REPLAY-REFUSED: an accepted request replaces it */
    pvg_log(s, "[uniq-vgpu-ml][display] slot %u detached\n", port);
    pvg_slot_output_release_async(s, port);   /* L118 U6b-1: the slot exports nothing (its target returns) */
    return 0;
}

/* =================================================== the slots' frames (L118 U6b-1, DISP-SLOT-EXPORT-01)
 * With display-ports=N > 1 the plugin is the client of each display port's frames, as it is of port 0's: QMetal's
 * per-port display callbacks (DISP-PORT-FRAMES-01 R2, L124 U3 R2, qmetal_unified.h: the qmu_display_port_callbacks
 * record given to qmu_create_extended_display_ports; a member set there receives every port's events, port 0's
 * included, and the legacy member none) route port 0 to its unchanged path and a slot k >= 1 here.  Per slot: its own
 * mode target (qmu_display_publish_mode_target_port(k) at the slot's size: DISP-PORT-CURRENT-01 R2), its own
 * memfd buffers (PvgSlotScanout), and its frames: new_frame_signal_port(k) -> on the device loop
 * qmu_vk_prepare_owned_display_frame_port(vk, k, target_k, done_port) -> encode on a render worker -> done_port(k) ->
 * on the device loop the terminal read into a free buffer of slot k -> frame_ready_port(k).  One frame per slot is in
 * flight; signals meanwhile merge into one more frame after it (port 0's chain, apple-gfx.m newFrameEventHandler).  A
 * mode's black surface and every frame are written inside the KMS-ZC-CACHE-01 R2 dma-buf bracket.  Registered only
 * when the backend has the per-port frame API and the host frame_ready_port; else the slots export nothing (logged):
 * QMetal then delivers a slot's events to nobody (legacy members serve port 0 only).  L152 DISP-SLOT-CURSOR-01: a
 * slot's cursor is exported too (pvg_cursor_*_port, qdp v6 get_cursor_port / cursor_changed_port) when the host has
 * cursor_changed_port.  Not exported: DISP-D1 destinations (slots use the copy path), the frame diagnostics. */
static bool pvg_slot_port_ok(const PvgState *s, uint32_t port)
{
    return s && s->slot_frames && port >= 1 && port < s->display_ports && port < G_N_ELEMENTS(s->slot_out);
}

static void pvg_slots_output_init(PvgState *s)
{
    for (unsigned k = 0; k < G_N_ELEMENTS(s->slot_out); k++) {
        PvgSlotScanout *sc = &s->slot_out[k].scan;

        pthread_mutex_init(&sc->lock, NULL);
        sc->fd = -1;
        sc->front = sc->held = sc->prev_held = -1;
        sc->gen = sc->held_gen = sc->prev_held_gen = 1;
        for (unsigned i = 0; i < PVG_SLOT_BUFFERS; i++) {
            sc->sync_fd[i] = -1;
        }
        pthread_mutex_init(&s->slot_cursor[k].lock, NULL);   /* L152: the slot's cursor plane */
        pthread_mutex_init(&s->slot_out[k].job_lock, NULL);  /* L177 SLOT-FRAME-STATS R3: its timing tuple */
    }
}

static uint8_t *pvg_slot_buffer(PvgSlotScanout *sc, int idx)
{
    return sc->map + (size_t)idx * sc->buf_size;
}

/* sc->lock held: free every retired generation neither held nor prev_held is in (QDP_F_SCANOUT_RETAIN2) */
static void pvg_slot_reap_locked(PvgSlotScanout *sc)
{
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->retired); i++) {
        const uint32_t g = sc->retired[i].gen;

        if (!sc->retired[i].used || (sc->held >= 0 && sc->held_gen == g) ||
            (sc->prev_held >= 0 && sc->prev_held_gen == g)) {
            continue;
        }
        munmap(sc->retired[i].map, sc->retired[i].len);
        close(sc->retired[i].fd);
        sc->retired[i].used = false;
    }
}

/* device loop: buffers for frames of frame_size bytes; a larger size gets a new memfd generation (the old one stays
 * while the host holds a buffer of it).  false: none (logged), the slot keeps what it shows. */
static bool pvg_slot_scanout_ensure(PvgState *s, uint32_t port, size_t frame_size)
{
    PvgSlotScanout *sc = &s->slot_out[port].scan;
    const size_t buf = (frame_size + pvg_page_size() - 1) & ~(pvg_page_size() - 1);
    int sync[PVG_SLOT_BUFFERS];
    uint8_t *map;
    int fd, r = -1;

    if (sc->fd >= 0 && frame_size <= sc->buf_size) {
        return true;
    }
    pthread_mutex_lock(&sc->lock);
    pvg_slot_reap_locked(sc);
    for (unsigned i = 0; i < G_N_ELEMENTS(sc->retired) && r < 0; i++) {
        if (!sc->retired[i].used) {
            r = (int)i;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    if (sc->fd >= 0 && r < 0) {   /* not reachable: held and prev_held pin at most two of the three (pvg.h) */
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u: every retired buffer generation is still held\n", port);
        return false;
    }
    fd = memfd_create("uniq-vgpu-slot", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, (off_t)(buf * PVG_SLOT_BUFFERS)) < 0) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u buffers of %zu bytes: %s\n", port, buf, strerror(errno));
        if (fd >= 0) {
            close(fd);
        }
        return false;
    }
    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);   /* lets the host (and the bracket's udmabufs) wrap it */
    map = mmap(NULL, buf * PVG_SLOT_BUFFERS, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u buffer map: %s\n", port, strerror(errno));
        close(fd);
        return false;
    }
    for (unsigned i = 0; i < PVG_SLOT_BUFFERS; i++) {   /* KMS-ZC-CACHE-01 R2: one bracket dma-buf per buffer */
        sync[i] = pvg_scanout_slot_dmabuf(fd, (size_t)i * buf, buf);
        if (sc->sync_fd[i] >= 0) {
            close(sc->sync_fd[i]);              /* the retiring generation is never written again */
        }
        sc->sync_fd[i] = sync[i];
    }
    pthread_mutex_lock(&sc->lock);
    if (sc->fd >= 0) {
        sc->retired[r].used = true;
        sc->retired[r].gen = sc->gen;
        sc->retired[r].fd = sc->fd;
        sc->retired[r].map = sc->map;
        sc->retired[r].len = sc->buf_size * PVG_SLOT_BUFFERS;
    }
    sc->fd = fd;
    sc->map = map;
    sc->buf_size = buf;
    sc->gen++;
    sc->front = -1;                              /* a new generation: published again before the host fetches */
    pvg_slot_reap_locked(sc);
    pthread_mutex_unlock(&sc->lock);
    pvg_log(s, "[uniq-vgpu-ml][display] slot %u buffers: %u of %zu bytes (generation %u)\n", port, PVG_SLOT_BUFFERS,
            buf, sc->gen);
    return true;
}

/* a buffer the slot may write: not the front, not one of the last two the host fetched (QDP_F_SCANOUT_RETAIN2); with
 * PVG_SLOT_BUFFERS = 4 there always is one */
static int pvg_slot_back(PvgSlotScanout *sc)
{
    int idx = -1;

    pthread_mutex_lock(&sc->lock);
    for (int i = 0; i < PVG_SLOT_BUFFERS && idx < 0; i++) {
        if (i != sc->front && !(i == sc->held && sc->held_gen == sc->gen) &&
            !(i == sc->prev_held && sc->prev_held_gen == sc->gen)) {
            idx = i;
        }
    }
    pthread_mutex_unlock(&sc->lock);
    return idx;
}

/* device loop, KMS-ZC-CACHE-01 R2 (qdev-host 67e0b339; pvg_scanout_cpu_begin / _end for port 0): START | WRITE
 * before the first CPU byte of buffer idx, END | WRITE after the last, both before its publication */
static bool pvg_slot_cpu_begin(PvgState *s, uint32_t port, int idx)
{
    PvgSlotScanout *sc = &s->slot_out[port].scan;
    const int fd = idx >= 0 && idx < PVG_SLOT_BUFFERS ? sc->sync_fd[idx] : -1;
    const int err = fd < 0 ? ENODEV : pvg_scanout_sync(fd, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE) < 0 ? errno : 0;

    if (err && !sc->sync_refused) {
        sc->sync_refused = true;
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u buffer %d: no DMA_BUF_IOCTL_SYNC bracket (%s); a display that is "
                "not IO-coherent may show stale rows (reported once)\n", port, idx,
                fd < 0 ? "no per-buffer udmabuf" : strerror(err));
    }
    return err == 0;
}

static void pvg_slot_cpu_end(PvgState *s, uint32_t port, int idx, bool begun)
{
    PvgSlotScanout *sc = &s->slot_out[port].scan;

    if (!begun) {
        return;
    }
    if (pvg_scanout_sync(sc->sync_fd[idx], DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE) < 0 && !sc->sync_refused) {
        sc->sync_refused = true;
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u buffer %d: DMA_BUF_SYNC_END refused (%s); a display that is not "
                "IO-coherent may show stale rows (reported once)\n", port, idx, strerror(errno));
    }
}

/* device loop: buffer idx (w x h, stride) is slot `port`'s new front; idx < 0: only what is shown changed (a sleep, a
 * wake, a release).  Either way the host is told (frame_ready_port) and fetches with get_scanout_port. */
static void pvg_slot_publish(PvgState *s, uint32_t port, int idx, uint32_t w, uint32_t h, uint32_t stride)
{
    PvgSlotScanout *sc = &s->slot_out[port].scan;
    qdp_frame_info info = { 0 };

    pthread_mutex_lock(&sc->lock);
    if (idx >= 0) {
        sc->front = idx;
        sc->width = w;
        sc->height = h;
        sc->stride = stride;
    }
    info.seq = ++sc->seq;
    pthread_mutex_unlock(&sc->lock);
    if (pvg_host_open(s) && QDP_HOST_OPS_HAS_FRAME_READY_PORT(s->host_ops)) {
        s->host_ops->frame_ready_port(s->host_ops->host, port, &info);
    }
}

static void pvg_slot_set_shown(PvgSlotScanout *sc, bool shown, bool *was)
{
    pthread_mutex_lock(&sc->lock);
    if (was) {
        *was = sc->shown;
    }
    sc->shown = shown;
    if (!shown) {
        sc->sleeping = false;
    }
    pthread_mutex_unlock(&sc->lock);
}

/* L118 U6b-1 R2: slot `port`'s own mode target (QMetal DISP-PORT-CURRENT-01 R2, qmu_owned_display_frame.h: each port
 * has its own physical target, published with qmu_display_publish_mode_target_port; the legacy publish is port 0's and
 * a slot must never re-version it).  Slot frames are only exported when the backend has it (pvg_display_callbacks). */
static qmu_status pvg_slot_publish_target(PvgState *s, uint32_t port, uint32_t w, uint32_t h,
                                          struct qmu_display_target **next)
{
    *next = NULL;
    if (!pvg_qvt->display_publish_mode_target_port) {
        return QMU_ERROR;
    }
    return pvg_qvt->display_publish_mode_target_port(qmu_session_get_vulkan(s->qmu_dev), port, w, h, next);
}

/* device loop (QMetal's client queue): the mode of slot `port`'s display.  0x0 is its sleepHandler (DISP-SLEEP-HANDLER-01
 * carriage, as port 0's): nothing shown until a mode again.  A new geometry gets the port's own new target and a black
 * surface at once (port 0: pvg_apply_mode_change / pvg_publish_display_mode); the same geometry keeps its target. */
static void pvg_slot_mode_change(PvgState *s, uint32_t port, uint32_t w, uint32_t h)
{
    PvgSlotOut *o = &s->slot_out[port];
    PvgSlotScanout *sc = &o->scan;
    struct qmu_display_target *next = NULL, *outgoing;
    qmu_status status = QMU_OK;
    bool was, begun;
    int idx;

    if (w == 0 && h == 0) {
        pthread_mutex_lock(&sc->lock);
        was = sc->sleeping;
        sc->sleeping = true;
        pthread_mutex_unlock(&sc->lock);
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u asleep%s: nothing shown until the wake\n", port,
                was ? " (already)" : "");
        pvg_slot_publish(s, port, -1, 0, 0, 0);
        return;
    }
    if (w == 0 || h == 0) {
        return;
    }
    pthread_mutex_lock(&sc->lock);
    was = sc->sleeping;
    sc->sleeping = false;
    pthread_mutex_unlock(&sc->lock);
    if (o->target && o->width == w && o->height == h) {
        pvg_slot_set_shown(sc, true, NULL);
        if (was) {
            pvg_log(s, "[uniq-vgpu-ml][display] slot %u awake (mode %ux%u)\n", port, w, h);
            pvg_slot_publish(s, port, -1, 0, 0, 0);
        }
        return;
    }
    if (s->qmu_dev) {
        status = pvg_slot_publish_target(s, port, w, h, &next);
        g_assert(status == QMU_OK || next == NULL);
    }
    outgoing = o->target;
    o->target = next;
    o->width = w;
    o->height = h;
    qmu_display_target_release(outgoing);
    pvg_log(s, "[uniq-vgpu-ml][display]%s slot %u mode %ux%u: its own target (status %d)\n",
            status != QMU_OK ? "[ERROR]" : "", port, w, h, (int)status);
    if (!pvg_slot_scanout_ensure(s, port, (size_t)w * 4u * h) || (idx = pvg_slot_back(sc)) < 0) {
        return;
    }
    begun = pvg_slot_cpu_begin(s, port, idx);
    memset(pvg_slot_buffer(sc, idx), 0, (size_t)w * 4u * h);
    pvg_slot_cpu_end(s, port, idx, begun);
    pvg_slot_set_shown(sc, true, NULL);
    pvg_slot_publish(s, port, idx, w, h, w * 4u);
}

/* device loop: slot `port`'s display is gone (detached, a device reset's teardownDisplays, a new Session without a
 * hand-over): its target returns to QMetal, nothing is shown, the host is told; a frame in flight completes unseen */
static void pvg_slot_output_release(PvgState *s, uint32_t port, const char *why)
{
    PvgSlotOut *o = &s->slot_out[port];
    bool was;

    if (o->target) {
        qmu_display_target_release(o->target);
        o->target = NULL;
    }
    o->width = o->height = 0;
    if (o->again) {
        PvgHostWork owner = o->again_owner;

        memset(&o->again_owner, 0, sizeof(o->again_owner));
        o->again = false;
        pvg_host_work_unref(&owner);
    }
    pvg_slot_set_shown(&o->scan, false, &was);
    if (was) {
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u: nothing shown (%s)\n", port, why);
        pvg_slot_publish(s, port, -1, 0, 0, 0);
    }
    pvg_slot_cursor_release(s, port);   /* L152 DISP-SLOT-CURSOR-01: its cursor goes with it */
}

typedef struct PvgSlotSignal {
    PvgState *state;
    uint32_t port;
} PvgSlotSignal;

static void pvg_slot_release_job(void *opaque)
{
    PvgSlotSignal *sig = opaque;

    pvg_slot_output_release(sig->state, sig->port, "display detached");
    g_free(sig);
}

/* host main loop (display_detach / a replacing display_attach): the release runs on the device loop, which owns the
 * slot's target */
static void pvg_slot_output_release_async(PvgState *s, uint32_t port)
{
    PvgSlotSignal *sig;
    PvgJob *job;

    if (!pvg_slot_port_ok(s, port)) {
        return;
    }
    sig = g_new0(PvgSlotSignal, 1);
    sig->state = s;
    sig->port = port;
    job = g_new0(PvgJob, 1);
    job->fn = pvg_slot_release_job;
    job->opaque = sig;
    pvg_loop_enqueue(s, job);
}

/* device loop: the frame QMetal completed for the slot, read on its target into a free buffer and published */
static bool pvg_slot_apply_frame(PvgState *s, uint32_t port, PvgFrameJob *job)
{
    PvgSlotOut *o = &s->slot_out[port];
    PvgSlotScanout *sc = &o->scan;
    const uint32_t w = o->width, h = o->height, stride = o->width * 4u;
    qmu_render_frame_completion read;
    bool begun;
    int idx;

    if (job->done_port != port) {
        pvg_log(s, "[uniq-vgpu-ml][display][ERROR] slot %u: its frame completed for port %u: not shown\n", port,
                job->done_port);
        return false;
    }
    /* the mode or the target changed since its preparation (a new mode, a detach): dropped, as port 0's start-mode
     * guard drops a frame of an old mode */
    if (!o->target || o->target != o->render_target || o->render_w != w || o->render_h != h || !sc->map ||
        (size_t)stride * h > sc->buf_size || (idx = pvg_slot_back(sc)) < 0) {
        return false;
    }
    begun = pvg_slot_cpu_begin(s, port, idx);
    memset(&read, 0, sizeof(read));
    (void)qmu_display_copy_selected_current_target(job->terminal_frame, o->target, pvg_slot_buffer(sc, idx), w, h,
                                                   stride, &read);
    pvg_slot_cpu_end(s, port, idx, begun);
    if (!read.pixels) {
        return false;                         /* a nil read: what is shown stays */
    }
    pvg_slot_publish(s, port, idx, w, h, stride);
    o->frames++;
    return true;
}

/* L177 SLOT-FRAME-STATS: the slot frame counters (PvgSlotOut signals, dropped, merged, jobs, ingress; R3: not the
 * timing tuple, see pvg_slot_stat_job_time), written on the device loop (ingress: the QMetal thread) and
 * read by pvg_backend_report on the host main loop: relaxed atomics, no lock, nothing else ordered by them */
static inline void pvg_slot_stat_add(uint64_t *c, uint64_t v)
{
    __atomic_fetch_add(c, v, __ATOMIC_RELAXED);
}

static inline uint64_t pvg_slot_stat(const uint64_t *c)
{
    return __atomic_load_n(c, __ATOMIC_RELAXED);
}

/* R3 (QMAC REWORK 20261223T184238Z): the slot-export fixture's pause point inside the timing tuple update (it defines
 * the macro before including this file); none in the plugin build */
#ifndef PVG_TEST_SLOT_JOB_STATS_PAUSE
#define PVG_TEST_SLOT_JOB_STATS_PAUSE(o) ((void)0)
#endif

/* a started job's kick -> apply / publish decision time (us; a negative one, never from the monotonic clock, counts
 * 0), and one more timed completion.  R3: (jobs_timed, job_us_sum, job_us_max) is one tuple, updated under the slot's
 * job_lock (device loop; the apply and the callbacks run outside it) and read under it (pvg_slot_job_stats) */
static void pvg_slot_stat_job_time(PvgSlotOut *o, int64_t us)
{
    const uint64_t d = us > 0 ? (uint64_t)us : 0;

    pthread_mutex_lock(&o->job_lock);
    o->jobs_timed++;
    PVG_TEST_SLOT_JOB_STATS_PAUSE(o);
    o->job_us_sum += d;
    o->job_us_max = MAX(o->job_us_max, d);
    pthread_mutex_unlock(&o->job_lock);
}

/* R3: one snapshot of the slot's timing tuple (host main loop, pvg_backend_report) */
static void pvg_slot_job_stats(PvgSlotOut *o, uint64_t *timed, uint64_t *sum, uint64_t *max)
{
    pthread_mutex_lock(&o->job_lock);
    *timed = o->jobs_timed;
    *sum = o->job_us_sum;
    *max = o->job_us_max;
    pthread_mutex_unlock(&o->job_lock);
}

static void pvg_slot_kick(PvgState *s, uint32_t port);

static void pvg_slot_kick_call(void *opaque)
{
    PvgSlotSignal *sig = opaque;

    pvg_slot_kick(sig->state, sig->port);
}

/* device loop: a slot's frame completed (done_port), or will never complete (refused at prepare or encode) */
static void pvg_slot_frame_completed_bh(void *opaque)
{
    PvgFrameJob *job = opaque;
    PvgState *s = job ? job->state : NULL;
    PvgSlotOut *o;
    bool shown = false;

    if (!s || !job->port || job->port >= G_N_ELEMENTS(s->slot_out)) {
        pvg_free_frame_job(job);
        return;
    }
    o = &s->slot_out[job->port];
    o->busy = false;
    if (job->terminal_frame && job->frame_expected) {
        shown = pvg_slot_apply_frame(s, job->port, job);
    }
    /* L177 SLOT-FRAME-STATS R2: the job's kick -> its apply / publish decision (pvg_slot_apply_frame's terminal read
     * and frame_ready_port, or no frame); the failure terminals (no terminal frame) are timed here too */
    if (job->kick_us) {
        pvg_slot_stat_job_time(o, g_get_monotonic_time() - job->kick_us);
    }
    if (job->terminal_frame) {
        if (pvg_log_should_emit(&o->log_count)) {
            pvg_log(s, "[uniq-vgpu-ml][display] slot %u frame completed (done_port %u, frame_expected %d, shown %d)\n",
                    job->port, job->done_port, job->frame_expected ? 1 : 0, shown ? 1 : 0);
        }
    } else if (pvg_log_should_emit(&o->log_count)) {
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u frame dropped before completion (prepare or encode refused)\n",
                job->port);
    }
    if (o->again) {                           /* the signals that came meanwhile: one more frame */
        PvgHostWork owner = o->again_owner;
        PvgSlotSignal kick = { .state = s, .port = job->port };

        memset(&o->again_owner, 0, sizeof(o->again_owner));
        o->again = false;
        /* D-L165-AUTONOMOUS-WORK: an unavailable device starts no next frame; the host work is released */
        if (o->target && s->qmu_dev && !pvg_ingress_refused(s, PVG_INGRESS_RENDER)) {
            pvg_host_work_invoke(&owner, pvg_slot_kick_call, &kick);
        }
        pvg_host_work_unref(&owner);
    }
    pvg_free_frame_job(job);
}

static void pvg_slot_frame_failed(PvgState *s, uint32_t port, int64_t kick_us)
{
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);

    job->state = s;
    job->port = port;
    job->kick_us = kick_us;
    pvg_schedule_host_bh(s, pvg_slot_frame_completed_bh, job);
}

/* any QMetal thread: port k's done_port adopts the terminal reference into the preowned envelope (as
 * pvg_owned_display_done for port 0) and queues it on the device loop */
static void pvg_slot_owned_display_done(void *ctx, uint32_t port, qmu_owned_display_frame *owned_terminal,
                                        const qmu_render_frame_completion *completion)
{
    PvgJob *envelope = ctx;
    PvgFrameJob *job = envelope ? envelope->opaque : NULL;
    PvgState *s = job ? job->state : NULL;

    g_assert(s && owned_terminal && completion);
    g_assert(!envelope->terminal_frame && !job->terminal_frame);
    envelope->terminal_frame = owned_terminal;
    job->terminal_frame = owned_terminal;
    job->done_port = port;
    job->frame_expected = completion->frame_expected != 0;
    pvg_loop_enqueue(s, envelope);
}

/* device loop, inside a Session host work: prepare slot `port`'s frame on its own target and hand it to a render
 * worker (port 0: pvg_kick_display_render) */
static void pvg_slot_kick(PvgState *s, uint32_t port)
{
    PvgSlotOut *o = &s->slot_out[port];
    struct qmu_vulkan_ctx *vk = s->qmu_dev ? qmu_session_get_vulkan(s->qmu_dev) : NULL;
    PvgRenderJob *job;
    PvgFrameJob *frame;
    int rc;

    if (!vk || !o->target || !pvg_qvt->vk_prepare_owned_display_frame_port) {
        pvg_slot_stat_add(&o->dropped, 1);
        return;
    }
    o->busy = true;
    const int64_t kick_us = g_get_monotonic_time();   /* L177 SLOT-FRAME-STATS: a job started, timed from here */
    pvg_slot_stat_add(&o->jobs, 1);
    o->render_w = o->width;
    o->render_h = o->height;
    o->render_target = o->target;
    job = g_new0(PvgRenderJob, 1);
    job->state = s;
    job->port = port;
    job->kick_us = kick_us;
    job->owner = pvg_host_work_ref(s, false);
    job->completion = g_new0(PvgJob, 1);
    job->completion->owner = pvg_host_work_ref(s, false);
    job->completion->fn = pvg_slot_frame_completed_bh;
    frame = g_new0(PvgFrameJob, 1);
    frame->state = s;
    frame->port = port;
    frame->kick_us = kick_us;
    job->completion->opaque = frame;
    rc = pvg_qvt->vk_prepare_owned_display_frame_port(vk, port, o->target, pvg_slot_owned_display_done,
                                                       job->completion, &job->prepared_frame);
    if (rc > 0) {
        pvg_render_submit(s, job);
        return;
    }
    if (pvg_log_should_emit(&o->log_count)) {
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u: prepare_owned_display_frame_port rc=%d\n", port, rc);
    }
    g_assert(!job->prepared_frame);           /* a returned rejection is unsubmitted and owes no callback */
    pvg_discard_unsubmitted_completion(job);
    pvg_render_job_destroy(job);
    pvg_slot_frame_failed(s, port, kick_us);
}

/* device loop, in the signal's host work: one frame per slot in flight; signals meanwhile merge into one more */
static void pvg_slot_frame_handler_bh(void *opaque)
{
    PvgSlotSignal *sig = opaque;
    PvgState *s = sig->state;
    const uint32_t port = sig->port;
    PvgSlotOut *o = &s->slot_out[port];

    g_free(sig);
    pvg_slot_stat_add(&o->signals, 1);
    /* no mode yet, or the display is gone.  D-L165-DISPATCH-ENVELOPE: a start job; one dequeued while the device is
     * unavailable is refused at its dispatch (pvg_slot_signal_dropped) and never reaches this function */
    if (!s->qmu_dev || !o->target) {
        pvg_slot_stat_add(&o->dropped, 1);
        return;
    }
    if (o->busy) {
        pvg_slot_stat_add(&o->merged, 1);     /* L177 SLOT-FRAME-STATS: each one, armed `again` or not */
        if (!o->again) {
            o->again = true;
            o->again_owner = pvg_host_work_ref(s, false);
        }
        return;
    }
    pvg_slot_kick(s, port);
}

/* D-L165-DISPATCH-ENVELOPE, device loop: the DISCARD of a slot's handler refused at its dispatch: the signal is counted
 * dropped, as pvg_slot_frame_handler_bh counts one it cannot serve */
static void pvg_slot_signal_dropped(void *opaque)
{
    PvgSlotSignal *sig = opaque;
    PvgSlotOut *o = &sig->state->slot_out[sig->port];

    g_free(sig);
    pvg_slot_stat_add(&o->signals, 1);
    pvg_slot_stat_add(&o->dropped, 1);
}

/* any QMetal thread, inside the Session's host work: port k's new frame signal */
static void pvg_slot_new_frame_signal(PvgState *s, uint32_t port)
{
    PvgSlotSignal *sig;
    bool refused;

    /* L177 SLOT-FRAME-STATS R2: host ingress, the callback's arrival, counted here before any enqueue (a callback
     * QMetal delivered for the port; not, by itself, one guest event: QMetal merges a source's later signals of the
     * same delivery epoch into one re-signal, qmu_vk_signal_current_frame) */
    if (pvg_slot_port_ok(s, port)) {
        pvg_slot_stat_add(&s->slot_out[port].ingress, 1);
    }
    /* D-L165-AUTONOMOUS-WORK, D-L165-DISPATCH-ENVELOPE: the availability check first; the port's merged signal is
     * acknowledged before the callback returns, refused or not (pvg_frame_signal_ack; QMetal selects the callback's
     * source); an unavailable device queues no handler (as port 0) */
    refused = pvg_ingress_refused(s, PVG_INGRESS_FRAME_SIGNAL);
    pvg_frame_signal_ack(s);
    if (refused || !pvg_slot_port_ok(s, port)) {
        return;
    }
    sig = g_new0(PvgSlotSignal, 1);
    sig->state = s;
    sig->port = port;
    pvg_schedule_start_bh(s, PVG_INGRESS_FRAME_SIGNAL, pvg_slot_frame_handler_bh, sig, pvg_slot_signal_dropped);
}

/* ---- QMetal's per-port display callbacks: port 0 to its unchanged path, a slot here */
static G_GNUC_UNUSED void pvg_mode_change_port(void *ctx, uint32_t port, uint32_t width, uint32_t height,
                                               uint32_t iosurface_pixel_format, uint64_t protection_requirements)
{
    PvgState *s = ctx;

    if (port == 0) {
        pvg_mode_change(ctx, width, height, iosurface_pixel_format, protection_requirements);
        return;
    }
    if (pvg_slot_port_ok(s, port)) {
        pvg_slot_mode_change(s, port, width, height);
    }
}

static G_GNUC_UNUSED void pvg_new_frame_signal_port(void *ctx, uint32_t port)
{
    if (port == 0) {
        pvg_new_frame_signal(ctx);
        return;
    }
    if (ctx) {
        pvg_slot_new_frame_signal(ctx, port);
    }
}

/* port 0: its compatibility completions (pvg_render_frame_complete).  A slot's frames come with done_port; a
 * frame-request completion for a slot (QMetal: a request for port >= 1) carries no frame of ours: dropped. */
static G_GNUC_UNUSED void pvg_render_frame_complete_port(void *ctx, uint32_t port,
                                                         const qmu_render_frame_completion *completion)
{
    PvgState *s = ctx;

    if (port == 0) {
        pvg_render_frame_complete(ctx, completion);
        return;
    }
    if (s && port < G_N_ELEMENTS(s->slot_out) && pvg_log_should_emit(&s->slot_out[port].log_count)) {
        pvg_log(s, "[uniq-vgpu-ml][display] slot %u: a frame-request completion (no owned frame of the slot): "
                "dropped\n", port);
    }
}

/* pvg_create_session: the per-port display callback record (QMetal DISP-PORT-FRAMES-01 R2, qmetal_unified.h: a
 * separate qmu_display_port_callbacks given to qmu_create_extended_display_ports; a member set there receives every
 * port's events, port 0's included, and its legacy member none; the frame family as a whole).  Filled, with its ABI
 * prefix, only with display-ports > 1 and when the backend has the per-port Session creation, the per-port mode target
 * and the per-port owned frame, and the host frame_ready_port: mode_change, new_frame_signal and render_frame_complete,
 * which hand port 0's events to its unchanged handlers; present_frame, frame_completed and live takeover stay legacy
 * (port 0).  L152 DISP-SLOT-CURSOR-01: with those, and only when the host has the qdp v6 cursor_changed_port,
 * cursor_glyph, cursor_move and cursor_show too (pvg_cursor_*_port: port 0 to its unchanged handlers); without it the
 * cursor stays legacy (port 0 only), logged.  Otherwise the record names no member and the Session is created as
 * before.  s->slot_frames and s->slot_cursors record the decisions. */
static void pvg_display_callbacks(PvgState *s, struct qmu_display_port_callbacks *pcb)
{
    const char *why = NULL;

    s->slot_frames = false;
    s->slot_cursors = false;
#ifdef QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC
    memset(pcb, 0, sizeof(*pcb));
    pcb->abi_magic = QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC;
    pcb->abi_version = QMU_DISPLAY_PORT_CALLBACKS_ABI_VERSION;
    pcb->struct_size = sizeof(*pcb);
    if (s->display_ports <= 1) {
        return;
    }
    if (!pvg_qvt->vk_prepare_owned_display_frame_port) {
        why = "this libmlapi has no qmu_vk_prepare_owned_display_frame_port";
    } else if (!pvg_qvt->create_extended_display_ports) {
        why = "this libmlapi has no qmu_create_extended_display_ports";
    } else if (!pvg_qvt->display_publish_mode_target_port) {
        why = "this libmlapi has no qmu_display_publish_mode_target_port";
    } else if (!QDP_HOST_OPS_HAS_FRAME_READY_PORT(s->host_ops)) {
        why = "the host has no qdp v5 frame_ready_port";
    } else {
        pcb->mode_change = pvg_mode_change_port;
        pcb->new_frame_signal = pvg_new_frame_signal_port;
        pcb->render_frame_complete = pvg_render_frame_complete_port;
        s->slot_frames = true;
        pvg_log(s, "[uniq-vgpu-ml][display] slot frames: per-port display callbacks registered for %u slot(s)\n",
                s->display_ports - 1);
        if (QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(s->host_ops)) {
            pcb->cursor_glyph = pvg_cursor_glyph_port;
            pcb->cursor_move = pvg_cursor_move_port;
            pcb->cursor_show = pvg_cursor_show_port;
            s->slot_cursors = true;
            pvg_log(s, "[uniq-vgpu-ml][display] slot cursors: per-port cursor callbacks registered for %u slot(s)\n",
                    s->display_ports - 1);
        } else {
            pvg_log(s, "[uniq-vgpu-ml][display][WARN] display-ports=%u: the slots' cursors are not exported: the host "
                    "has no qdp v6 cursor_changed_port\n", s->display_ports);
        }
        return;
    }
#else
    (void)pcb;
    if (s->display_ports <= 1) {
        return;
    }
    why = "the QMetal header this plugin was built with has no per-port display callback record";
#endif
    pvg_log(s, "[uniq-vgpu-ml][display][WARN] display-ports=%u: the slots' frames are not exported: %s\n",
            s->display_ports, why);
}

/* qdp v5 get_scanout_port, host main loop: slot `port`'s front, fetched (held / prev_held) as pvg_get_scanout does */
static bool pvg_get_scanout_port(void *priv, uint32_t port, qdp_scanout *out)
{
    PvgState *s = priv;
    PvgSlotScanout *sc;

    memset(out, 0, sizeof(*out));
    out->fd = -1;
    if (!pvg_slot_port_ok(s, port)) {
        return false;
    }
    sc = &s->slot_out[port].scan;
    pthread_mutex_lock(&sc->lock);
    out->fd = sc->fd;
    if (sc->shown && !sc->sleeping && sc->front >= 0 && sc->width && sc->height) {
        if (sc->front != sc->held || sc->held_gen != sc->gen) {
            sc->prev_held = sc->held;
            sc->prev_held_gen = sc->held_gen;
            sc->held = sc->front;
            sc->held_gen = sc->gen;
            pvg_slot_reap_locked(sc);
        }
        out->enabled = true;
        out->offset = (uint32_t)((size_t)sc->front * sc->buf_size);
        out->width = sc->width;
        out->height = sc->height;
        out->stride = sc->stride;
        out->pixman_format = PIXMAN_x8r8g8b8;
    }
    sc->fetched_width = out->width;      /* L177: the scanout the slot's cursor is mapped into */
    sc->fetched_height = out->height;
    pthread_mutex_unlock(&sc->lock);
    return true;
}

/* device loop (pvg_display_release_call): a device reset ends every display (teardownDisplays): the slots' too */
static void pvg_slots_release_all(PvgState *s, const char *why)
{
    for (uint32_t k = 1; k < s->display_ports && k < G_N_ELEMENTS(s->slot_out); k++) {
        s->slot_out[k].busy = false;
        pvg_slot_output_release(s, k, why);
    }
}

/* reload teardown (quiesced, before qmu_destroy): the old instance's slot targets return (qmu_destroy refuses an
 * owned output lease); the merged-signal owners belong to the old Session (leak-reset, as port 0's); the slots'
 * buffers and fronts stay for the hand-over */
static void pvg_slots_reload_teardown(PvgState *s)
{
    for (uint32_t k = 1; k < G_N_ELEMENTS(s->slot_out); k++) {
        PvgSlotOut *o = &s->slot_out[k];

        if (o->target) {
            qmu_display_target_release(o->target);
            o->target = NULL;
        }
        o->render_target = NULL;
        o->busy = false;
        o->again = false;
        memset(&o->again_owner, 0, sizeof(o->again_owner));
    }
}

/* device loop, a new Session's workers started: a hand-over re-publishes each shown slot's mode target at its size
 * and keeps its front (port 0: pvg_handover_mode_call); otherwise the slots show nothing until their next mode */
static void pvg_slots_restart_call(void *opaque)
{
    PvgSlotsRestart *r = opaque;
    PvgState *s = r->state;

    if (!s->slot_frames) {
        return;
    }
    for (uint32_t k = 1; k < s->display_ports && k < G_N_ELEMENTS(s->slot_out); k++) {
        PvgSlotOut *o = &s->slot_out[k];
        struct qmu_display_target *next = NULL;
        qmu_status status = QMU_OK;

        if (!r->handover || !o->width || !o->scan.shown || !s->qmu_dev) {
            pvg_slot_output_release(s, k, "new Session");
            continue;
        }
        status = pvg_slot_publish_target(s, k, o->width, o->height, &next);
        g_assert(status == QMU_OK || next == NULL);
        qmu_display_target_release(o->target);
        o->target = next;
        pvg_log(s, "[uniq-vgpu-ml][reload]%s hand-over slot %u: mode target %ux%u on the new Session (status %d), "
                "front kept\n", status != QMU_OK ? "[ERROR]" : "", k, o->width, o->height, (int)status);
    }
}

#ifdef UNIQ_VGPU_TEST_HOOKS   /* L124 D-UV-TEST-HOOKS-IN-PROD: the test-only plugin's (uniq-vgpu-test.so) */
/* L118 U6b-1 test support (selftest --display-ports, via dlsym): deliver one of slot `port`'s display events the way
 * QMetal does, on the real Session: what 0 = mode_change_port(port, width, height) as a client-queue job on the device
 * loop; 1 = new_frame_signal_port(port) from this thread inside the Session's host work.  Returns 0 once the device
 * loop has run what was queued, or -errno. */
typedef struct PvgTestSlotEvent {
    PvgState *state;
    uint32_t port, what, width, height;
} PvgTestSlotEvent;

static void pvg_test_slot_mode_job(void *opaque)
{
    PvgTestSlotEvent *ev = opaque;

    pvg_mode_change_port(ev->state, ev->port, ev->width, ev->height, 0, 0);
    g_free(ev);
}

static void pvg_test_slot_event_call(void *opaque)
{
    PvgTestSlotEvent *ev = opaque;

    if (ev->what == 0) {
        pvg_schedule_display_completion(ev->state, pvg_test_slot_mode_job, g_memdup2(ev, sizeof(*ev)));
    } else {
        pvg_new_frame_signal_port(ev->state, ev->port);
    }
}

static void pvg_test_noop(void *opaque)
{
    (void)opaque;
}

__attribute__((visibility("default"))) int uniq_vgpu_test_slot_event(unsigned port, unsigned what, uint32_t width,
                                                                    uint32_t height)
{
    PvgState *s = g;
    PvgTestSlotEvent ev = { .state = s, .port = port, .what = what, .width = width, .height = height };
    PvgHostWork owner;

    if (!s || !s->qmu_dev || s->retired) {
        return -ENODEV;
    }
    if (!pvg_slot_port_ok(s, port) || what > 1) {
        return -EINVAL;
    }
    owner = pvg_host_work_ref(s, true);
    if (!owner.work) {
        return -ENODEV;
    }
    pvg_host_work_invoke(&owner, pvg_test_slot_event_call, &ev);
    pvg_host_work_unref(&owner);
    pvg_loop_run_sync(s, pvg_test_noop, NULL);
    return 0;
}
#endif /* UNIQ_VGPU_TEST_HOOKS */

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
/* PVG_STOP_STAGE (LOST-DEVICE-DRAIN diagnostic, apple-virgl lane L176, coordinator GO 2026-12-22): one INFO line per
 * step of the reload's stop (pvg_stop_phase_reversible) and teardown (pvg_reload_teardown).  Behaviour-neutral: a log
 * line only.  The VM103 2026-12-22 reload logged nothing after QMetal's "QUARANTINE_CLOSE where=stop": a wait inside
 * the Session's quiesce (QMetal's QMU_STOP_STAGE / QMU_STOP_WAIT lines name it) and a wait of ours after it (the
 * present / render worker joins, the teardown) were indistinguishable.  DETAIL: "" or " key=value". */
static void pvg_stop_stage(PvgState *s, const char *stage, const char *detail)
{
    pvg_log(s, "[uniq-vgpu-ml][reload] PVG_STOP_STAGE stage=%s%s\n", stage, detail ? detail : "");
}

static void pvg_reload_teardown(PvgState *s)
{
    pvg_stop_stage(s, "teardown_begin", NULL);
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
    pvg_slots_reload_teardown(s);   /* L118 U6b-1: the slots' own targets likewise */

    /* foundation step 5: the clean full teardown (workers joined, VkDevice gone).  D-TEARDOWN: no DISP-D1 destination
     * call is in progress or made while the context and its destination cache are destroyed. */
    pvg_scanout_d1_close(s);
    pvg_stop_stage(s, "session_destroy", NULL);
    qmu_destroy(s->qmu_dev);
    s->qmu_dev = NULL;
    pvg_stop_stage(s, "session_destroyed", NULL);
    pvg_scanout_d1_open(s);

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
    s->scan.owed_frame = s->scan.owed_mode = false;   /* KMS-ZC-FLIP-01: the mode is published again after this */
    pvg_scanout_clear_sleep(s, "reload");               /* DISP-SLEEP-HANDLER-01 R3: the new Session starts awake */
    pvg_atomic_set(&s->pending_frames, 0);
    memset(&s->deferred_frame_owner, 0, sizeof(s->deferred_frame_owner));
    pvg_stop_stage(s, "teardown_done", NULL);
}

/* Reversible mirror of pvg_stop_phase: stop uniq-vgpu's present/render workers
 * and quiesce the Session's host-callback producers, but DO NOT set the
 * terminal retired/exiting/stop_phase_done flags -- the device is coming back
 * on a new instance.  Returns 0 or -errno. */
static int pvg_stop_phase_reversible(PvgState *s)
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

    pvg_stop_stage(s, "session_quiesce", NULL);
    status = qmu_session_quiesce_host_callback_producers_deferred(s->qmu_dev);
    {
        char detail[32];

        snprintf(detail, sizeof detail, " status=%d", (int)status);
        pvg_stop_stage(s, "session_quiesce_returned", detail);
    }
    qmu_session_rethrow_quiesce(s->qmu_dev);
    if (status != QMU_OK) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] quiesce producers status=%d\n", (int)status);
        return -EIO;
    }

    pvg_stop_stage(s, "present_join", s->present_started ? NULL : " started=0");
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
        for (int i = 0; i < PVG_RENDER_THREADS; i++) {
            char detail[32];

            snprintf(detail, sizeof detail, " thread=%d", i);
            pvg_stop_stage(s, "render_join", detail);
            pthread_join(s->render_threads[i], NULL);
        }
        s->render_started = false;
    }
    pvg_stop_stage(s, "workers_stopped", NULL);
    return 0;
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

    /* D-L165-WORKER-UNWIND: all or none; on a failure nothing runs and the reload's terminal is unavailable
     * (stage=worker_restart), so a recovery publishes the device only after ITS workers started */
    r = pvg_start_display_workers(s);
    if (r) {
        return r;
    }

    /* re-publish the parked display mode on the device loop */
    if (handover && s->fb_width && s->fb_height) {
        pvg_loop_run_sync(s, pvg_handover_mode_call, &mode);
    } else {
        pvg_loop_run_sync(s, pvg_initial_mode_call, &mode);
    }
    {   /* L118 U6b-1: the slots (a hand-over keeps what they show on new targets; otherwise they show nothing) */
        PvgSlotsRestart slots = { .state = s, .handover = handover };

        pvg_loop_run_sync(s, pvg_slots_restart_call, &slots);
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
        return g_strdup(lm->l_name);
    }
    p = sym ? dlsym(h, sym) : NULL;
    if (p && dladdr(p, &di) && di.dli_fname && di.dli_fname[0] == '/') {
        return g_strdup(di.dli_fname);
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
static int pvg_stamp_unique_soname_copy(PvgState *s, const char *src,
                                        char *out, size_t outsz)
{
    static uint64_t ctr;   /* process-local monotonic; unique per reload */
    uint64_t id = __atomic_add_fetch(&ctr, 1, __ATOMIC_RELAXED);
    unsigned char *buf = NULL;
    int fd = -1, ofd = -1, rc = -EIO;
    struct stat st;

    /* The copy lives beside `src` so libmlapi's $ORIGIN RUNPATH still resolves
     * its sibling deps (they are already resident at reload time, but keep the
     * invariant). */
    if (g_snprintf(out, outsz, "%s.pvgns%06" PRIx64, src, id & 0xffffff) >= (int)outsz) {
        return -ENAMETOOLONG;
    }

    /* D-QDEV-RELOAD-ROLLBACK-EIO: report the real cause (a missing or unreadable
     * file was printed as "Input/output error"); -EIO stays for a short read only. */
    fd = open(src, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { rc = -errno; goto out; }
    if (fstat(fd, &st) != 0) { rc = -errno; goto out; }
    if (st.st_size < (off_t)sizeof(Elf64_Ehdr)) { rc = -ENOEXEC; goto out; }
    buf = g_malloc((size_t)st.st_size);
    for (size_t got = 0; got < (size_t)st.st_size; ) {
        ssize_t n = read(fd, buf + got, (size_t)st.st_size - got);
        if (n < 0) { if (errno == EINTR) continue; rc = -errno; goto out; }
        if (n == 0) { rc = -EIO; goto out; }   /* truncated */
        got += (size_t)n;
    }

    if (memcmp(buf, ELFMAG, SELFMAG) != 0 || buf[EI_CLASS] != ELFCLASS64) {
        rc = -ENOEXEC;
        goto out;
    }
    Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
    if (eh->e_phoff == 0 ||
        eh->e_phoff + (uint64_t)eh->e_phnum * eh->e_phentsize > (uint64_t)st.st_size) {
        rc = -ENOEXEC;
        goto out;
    }
    Elf64_Phdr *ph = (Elf64_Phdr *)(buf + eh->e_phoff);

    Elf64_Dyn *dyn = NULL;
    size_t dync = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_DYNAMIC) {
            if (ph[i].p_offset + ph[i].p_filesz > (uint64_t)st.st_size) { rc = -ENOEXEC; goto out; }
            dyn = (Elf64_Dyn *)(buf + ph[i].p_offset);
            dync = ph[i].p_filesz / sizeof(Elf64_Dyn);
            break;
        }
    }
    if (!dyn) { rc = -ENOEXEC; goto out; }

    Elf64_Addr strtab_va = 0;
    Elf64_Xword soname_off = 0;
    int has_soname = 0;
    for (size_t i = 0; i < dync && dyn[i].d_tag != DT_NULL; i++) {
        if (dyn[i].d_tag == DT_STRTAB) strtab_va = dyn[i].d_un.d_ptr;
        else if (dyn[i].d_tag == DT_SONAME) { soname_off = dyn[i].d_un.d_val; has_soname = 1; }
    }
    if (!has_soname || strtab_va == 0) { rc = -ENOEXEC; goto out; }

    /* Map DT_STRTAB's virtual address to a file offset via its PT_LOAD segment. */
    uint64_t strtab_fo = 0;
    int found = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD &&
            strtab_va >= ph[i].p_vaddr &&
            strtab_va < ph[i].p_vaddr + ph[i].p_filesz) {
            strtab_fo = ph[i].p_offset + (strtab_va - ph[i].p_vaddr);
            found = 1;
            break;
        }
    }
    if (!found || strtab_fo + soname_off >= (uint64_t)st.st_size) { rc = -ENOEXEC; goto out; }

    char *oldname = (char *)(buf + strtab_fo + soname_off);
    size_t maxlen = (size_t)st.st_size - (strtab_fo + soname_off);
    size_t oldlen = strnlen(oldname, maxlen);
    if (oldlen == maxlen) { rc = -ENOEXEC; goto out; }   /* unterminated */

    char newname[64];
    /* "ml%06x.so" is <= 10 chars; fits any real libmlapi SONAME length (>= 11). */
    int nl = g_snprintf(newname, sizeof(newname), "ml%06" PRIx64 ".so", id & 0xffffff);
    if (nl < 0 || (size_t)nl > oldlen) { rc = -ENAMETOOLONG; goto out; }
    memset(oldname, 0, oldlen + 1);
    memcpy(oldname, newname, (size_t)nl);

    ofd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
    if (ofd < 0) { rc = -errno; goto out; }
    for (size_t put = 0; put < (size_t)st.st_size; ) {
        ssize_t n = write(ofd, buf + put, (size_t)st.st_size - put);
        if (n < 0) { if (errno == EINTR) continue; rc = -errno; goto out; }
        put += (size_t)n;
    }
    rc = 0;

out:
    if (buf) g_free(buf);
    if (fd >= 0) close(fd);
    if (ofd >= 0) close(ofd);
    if (rc) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] stamp unique SONAME on %s: %s\n",
                src, strerror(-rc));
    }
    return rc;
}

/* ARM64-G2 successor guard (D-W6-G2-SCOPE, coordinator 2026-12-04 00:11Z; D-G2-HANDOVER-REFUSE 2026-12-03 23:11Z;
 * DEC-3 2026-12-04).  The arm64 accelerator kext arms a verdict page (BAR0 0x2600..0x260F) and from then on sends
 * ADMIT 0x7E21; a host that does not serve the page answers ADMIT as an unknown command, i.e. a stamp fault on the
 * Object child, which the stock arm64e ISR turns into a global GPU restart.  So a live armed guest must never meet a
 * successor that cannot keep the page: with the current Session armed and a successor that does not export
 * qmu_a64_verdict_abi (or reports less than PVG_A64_VERDICT_ABI_MIN), the reload is refused here, before any suspend
 * or teardown, like an unloadable successor (778b7278b): the current Session keeps serving.  Fail closed: a Session
 * whose armed state cannot be read counts as armed in front of such a successor.  A predecessor without
 * qmu_a64_verdict_query has no verdict page (pre-G2), and an unarmed Session reloads exactly as before.  This applies
 * to a --reset reload too: the re-created Session starts unarmed while the guest still holds its page.
 *
 * Ordering: the state read here cannot change before the teardown.  The only writers of the page state are BAR0
 * writes (PAGE_HI arms, the version handshake disarms) and the device reset; libvfio-user delivers both from
 * vfu_run_ctx on qdev-host's main loop (vfu_io_cb), and qdev-host runs this reload on that same loop (reload_run:
 * quiesce_cb -> v2.reload -> resume, from the control socket or the --vm-qmp reload job's main-loop callback).  No
 * BAR0 access is served until the reload returns (qdev-host.c, the --vm-qmp note above reload_job_t).  With no live
 * Session (a re-entry after a failed reload, or the rollback re-creation) there is nothing to check. */
#define PVG_A64_VERDICT_ABI_MIN 1u
static int pvg_reload_a64v_guard(PvgState *s, const struct pvg_qmu_vt *nvt, const char *new_path)
{
    uint32_t abi, armed = 0, slots = 0;
    uint64_t gpa = 0;
    int q;

    if (!s->qmu_dev || !pvg_qvt || !pvg_qvt->a64_verdict_query) {
        return 0;
    }
    abi = nvt->a64_verdict_abi ? nvt->a64_verdict_abi() : 0;
    if (abi >= PVG_A64_VERDICT_ABI_MIN) {
        return 0;
    }
    /* D-L165-UNAVAILABLE-HOST-INGRESS: an unavailable device's Session refused a reset or was partly set up; it is not
     * asked (the recovery takes nothing from it).  Fail closed, as for a state that cannot be read: refused, nothing
     * changed, the device stays unavailable. */
    if (__atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE)) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "the device is unavailable (reason=%s): its Session's arm64 verdict page state is not read (counted "
                   "as armed) and the successor %s (needs qmu_a64_verdict_abi >= %u): refused, in %s",
                   pvg_unavailable_reason(s),
                   nvt->a64_verdict_abi ? "reports a lower qmu_a64_verdict_abi" : "has no qmu_a64_verdict_abi",
                   PVG_A64_VERDICT_ABI_MIN, new_path);
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s\n", s->last_reload_error);
        return -ENOSYS;
    }
    q = pvg_qvt->a64_verdict_query(s->qmu_dev, &armed, &gpa, &slots);
    if (q == 0 && !armed) {
        return 0;
    }
    /* The reason first: last_reload_error is 512 bytes, so a long path is what gets cut (ruling 20261202T110258Z). */
    if (q != 0) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "the current Session's arm64 verdict page state cannot be read (qmu_a64_verdict_query status %d) "
                   "and the successor %s (needs qmu_a64_verdict_abi >= %u): refused, in %s", q,
                   nvt->a64_verdict_abi ? "reports a lower qmu_a64_verdict_abi" : "has no qmu_a64_verdict_abi",
                   PVG_A64_VERDICT_ABI_MIN, new_path);
    } else {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "the guest's arm64 verdict page is armed (gpa=0x%" PRIx64 ", %u slots) and the successor cannot "
                   "keep it (%s%u, needs >= %u), in %s", gpa, slots,
                   nvt->a64_verdict_abi ? "qmu_a64_verdict_abi()=" : "no qmu_a64_verdict_abi export, abi ", abi,
                   PVG_A64_VERDICT_ABI_MIN, new_path);
    }
    pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s\n", s->last_reload_error);
    return -ENOSYS;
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
static int pvg_reload_preload(PvgState *s, const char *new_path, const char *gpu, void **ns_out,
                              struct pvg_qmu_vt *nvt, long *lmid_out)
{
    const char *miss = NULL;
    void *ns;
    long lmid = -1;
    char uniq_path[PATH_MAX];
    int r;

    r = pvg_stamp_unique_soname_copy(s, new_path, uniq_path, sizeof(uniq_path));
    if (r) {
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "cannot copy %s for loading: %s", new_path, strerror(-r));
        return r;
    }
    /* No RTLD_NODELETE: a copy that retires cleanly is unloaded after the next
     * reload (qmu_retired_ns); one without the retire entry is never dlclosed. */
    ns = dlopen(uniq_path, RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
    /* The mapping survives unlink on Linux; drop the on-disk copy so reloads do
     * not accumulate files. */
    unlink(uniq_path);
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
        return -ENOSYS;
    }
    /* D-ARM64-DISPLAY-PHYSICAL-SIZE (ruling 20261130T130421Z): the binder takes qmu_display_set_mode_list as
     * optional, but with display-ppi every new Session needs it (pvg_create_session refuses without it).
     * Refuse such a successor here, before any suspend or teardown, as an unloadable one (778b7278b): the
     * live Session keeps serving.  Without display-ppi the export stays optional. */
    if ((s->display_ppi || pvg_display_hz(s) != PVG_DISPLAY_HZ_DEFAULT) && !nvt->display_set_mode_list) {
        /* The reason first: last_reload_error is 512 bytes, so a long path is what gets cut, never the
         * missing symbol or the display-ppi (ruling 20261202T110258Z). */
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "no qmu_display_set_mode_list, which display-ppi=%u needs, in %s", s->display_ppi, new_path);
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] no qmu_display_set_mode_list, which display-ppi=%u needs, in %s\n",
                s->display_ppi, new_path);
        return -ENOSYS;
    }
    /* L118 U6a R2 (QMAC 20261207T181846Z item 1): with display-ports > 1 every new Session needs the slot exports
     * (pvg_create_session refuses without them): refuse such a successor here, before any suspend or teardown */
    if (s->display_ports > 1) {
        const char *miss = !nvt->display_attach ? "qmu_display_attach"
                           : !nvt->display_detach ? "qmu_display_detach"
                           : !nvt->display_get_attached ? "qmu_display_get_attached" : NULL;
        if (miss) {
            g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                       "no %s, which display-ports=%u needs, in %s", miss, s->display_ports, new_path);
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] no %s, which display-ports=%u needs, in %s\n", miss,
                    s->display_ports, new_path);
            return -ENOSYS;
        }
    }
    /* L118 U6b-1: a Session whose slots export frames keeps exporting them on the successor (the host's slot servers
     * stay): a successor without the per-port owned frame is refused here, before any suspend or teardown */
    /* L118 U6b-1 R2: the slots' frames need the per-port owned frame, the per-port Session creation (the callback
     * record) and the per-port mode target on the successor too */
    if (s->slot_frames) {
        const char *missing = !nvt->vk_prepare_owned_display_frame_port ? "qmu_vk_prepare_owned_display_frame_port"
                            : !nvt->create_extended_display_ports ? "qmu_create_extended_display_ports"
                            : !nvt->display_publish_mode_target_port ? "qmu_display_publish_mode_target_port"
                            : NULL;
        if (missing) {
            g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                       "no %s, which the slots' frames (display-ports=%u) need, in %s",
                       missing, s->display_ports, new_path);
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] no %s, which the slots' frames (display-ports=%u) need, in %s\n",
                    missing, s->display_ports, new_path);
            return -ENOSYS;
        }
    }
    /* B13-G1-GPU-SELECT-01: the successor's Session will be created on gpu (the reload's ",gpu=" or the live
     * selector).  Its own matcher answers whether that GPU is there, here, before any suspend or teardown: a wrong
     * selector, or a successor without the explicit selector, is refused and the live Session keeps serving (else
     * the Session create would fail after the teardown and leave the device down). */
    if (gpu) {
        const struct qmu_private_physical_gpu_v1 *api =
            nvt->get_private_physical_gpu_v1 ? nvt->get_private_physical_gpu_v1() : NULL;
        const bool exact = api && api->version == QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION &&
                           api->struct_size == sizeof(*api) && api->probe_selector && api->set_thread_selector &&
                           api->query_identity;
        const int pr = exact ? api->probe_selector(gpu) : -ENOSYS;
        if (pr) {
            g_snprintf(s->last_reload_error, sizeof(s->last_reload_error), "gpu=%s %s in %s", gpu,
                       pr == -ENOSYS ? "needs qmu_get_private_physical_gpu_v1 (exact v1), absent"
                       : pr == -EINVAL ? "is malformed for the successor" : "names no single GPU of the successor",
                       new_path);
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] %s\n", s->last_reload_error);
            return pr == -ENOSYS ? -ENOSYS : -ENODEV;
        }
    }
    r = pvg_reload_a64v_guard(s, nvt, new_path);
    if (r) {
        return r;
    }
    *ns_out = ns;
    *lmid_out = lmid;
    return 0;
}

/* Switch the active vtable to a preloaded instance (pvg_reload_preload) and
 * re-create the Session on it (re-adopting the parked PvgState).  Caller holds
 * backing_lock and has torn the previous Session down; on failure the device is
 * down. */
static int pvg_reload_adopt_and_create(PvgState *s, const char *new_path, void *ns,
                                       const struct pvg_qmu_vt *nvt, long lmid)
{
    int r;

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
     * is captured in s->backend_banner for the health/identity report.  The new instance
     * starts undeclared: pvg_qmu_log_attach declares its shared destination too. */
    pvg_qmu_log_attach(s);

    /* Re-resolve the private peers + re-create the Session on the new instance,
     * re-adopting the parked PvgState (same config built from s). */
    r = pvg_create_session(s);
    if (r) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] re-create Session on %s failed: %s\n",
                new_path, strerror(-r));
        return r;   /* device dead; caller rolls back */
    }
    /* The display client's accepted mode list goes to the new Session before
     * any resume (setNub: -> setModeList:).  A failure is logged; the Session
     * then keeps its configured list, as before this step. */
    (void)pvg_reinstall_ui_info_mode_list(s, new_path);
    /* L118 U6a: the slots got the plugin's client state again when the Session was created (pvg_slots_apply) */
    return 0;
}

/* Preload + adopt in one step: the rollback path, whose library served the guest
 * a moment ago.  On failure the device is down. */
static int pvg_reload_load_and_create(PvgState *s, const char *new_path)
{
    struct pvg_qmu_vt nvt;
    void *ns = NULL;
    long lmid = -1;
    int r = pvg_reload_preload(s, new_path, s->gpu_selector, &ns, &nvt, &lmid);

    return r ? r : pvg_reload_adopt_and_create(s, new_path, ns, &nvt, lmid);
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

static int pvg_backend_reload_body_path(PvgState *s, const char *new_path, int reset, const char *gpu);

/* B13-G1-GPU-SELECT-01: the reload target is "PATH" or "PATH,gpu=SEL" (pvg-gpu-select.h).  A malformed target is
 * refused here, before anything is loaded, suspended or torn down. */
static int pvg_backend_reload_body(PvgState *s, const char *target, int reset)
{
    char *path = NULL, *gpu = NULL;
    int r;

    if (!s || !target || !*target) {
        return -EINVAL;
    }
    if (pvg_reload_target_split(target, &path, &gpu) != 0) {
        pthread_mutex_lock(&s->backing_lock);
        g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                   "reload target %.400s: empty path or malformed ,gpu= selector", target);
        pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK: %s; refused before any teardown, the current Session continues\n",
                s->last_reload_error);
        pthread_mutex_unlock(&s->backing_lock);
        return -EINVAL;
    }
    r = pvg_backend_reload_body_path(s, path, reset, gpu);
    g_free(path);
    g_free(gpu);
    return r;
}

/* D-L165-RELOAD-PARTIAL-SESSION (coordinator ruling 2026-12-19, extending D-QDEV-RESET-FAILED-REARM r2): every exit of
 * pvg_backend_reload_body_path is one of three outcomes.
 *   RELOAD OK    the successor serves (set up, resumed or its workers restarted): returns 0;
 *   ROLLBACK OK  the successor could not take the suspend state; the previous library, re-created and resumed from
 *                it, serves: returns the successor's error, last_reload_error names the rollback;
 *   unavailable  any other exit after the previous Session stopped serving as it was (willSuspend accepted, or the
 *                stop phase begun): this function.  The device becomes unavailable as after a refused reset
 *                (pvg_device_unavailable: guest MMIO refused, a guest reset -1 EIO before any Session call, whatever
 *                Session pointer is left installed - the previous one with its producers quiesced, or a successor's
 *                or a rollback's partial one), one phase=device_unavailable line with reason=reload_failed and the
 *                stage, and last_reload_error names it, which the host's reply carries (qdev-host reload_reply, "err
 *                reload: <errno> (<last_reload_error>)").  The host's plugin_resume after the reload (pvg_resume:
 *                guest-memory table and IRQ gate) calls nothing in the Session, and the host / VMM entries are refused
 *                at the plugin boundary while the device is unavailable (pvg_ingress_refused).  A later reload reaching
 *                a successful terminal recovers the device (pvg_successor_available); it takes nothing from the
 *                unavailable Session and creates its successor fresh, as by --reset (the recovery rule, below), so that
 *                terminal is RELOAD OK.
 * A reload refused before that point (a malformed target, the scaler drain, the preload with its successor guards,
 * willSuspend) changes nothing: the current Session keeps serving if it served, and an unavailable device stays
 * unavailable. */
static int pvg_reload_unavailable(PvgState *s, int r, const char *stage, const char *new_path)
{
    char prior[sizeof s->last_reload_error];

    g_strlcpy(prior, s->last_reload_error, sizeof prior);
    pvg_device_unavailable(s, "reload_failed");
    pvg_slots_kept_settle(s, false, stage);   /* D-L165-SLOT-REATTACH r2: nothing settled, the requests stay kept */
    g_snprintf(s->last_reload_error, sizeof s->last_reload_error, "device unavailable: %s failed (%s)%s%s", stage,
               strerror(-r), prior[0] ? "; " : "", prior);
    pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] DEVICE_RESET_LIFECYCLE phase=device_unavailable reason=reload_failed "
            "stage=%s error=%d: the reload of %s failed after the previous Session stopped serving; guest MMIO is "
            "refused and a guest reset is refused (-1 EIO) without reaching a Session; a successful reload or "
            "rollback recovers the device\n", stage, r, new_path);
    return r;
}

/* the log tail of a reload refused before any change */
static const char *pvg_reload_unchanged(PvgState *s)
{
    return __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE)
               ? "nothing changed: the device stays unavailable"
               : "the current Session continues unchanged";
}

static int pvg_backend_reload_body_path(PvgState *s, const char *new_path, int reset, const char *gpu)
{
    void *blob = NULL;
    size_t blob_len = 0;
    char *old_path = NULL;
    struct pvg_qmu_vt pre_vt;
    void *pre_ns = NULL;
    long pre_lmid = -1;
    int r;

    if (!s || !new_path || !*new_path) {
        return -EINVAL;
    }
    pthread_mutex_lock(&s->backing_lock);

    /* D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK: load and bind the successor FIRST, before the
     * suspend (after finishSuspend the old Session cannot simply continue) and before
     * the teardown.  A successor that cannot be loaded (missing, not a libmlapi, or a
     * dlopen failure such as an undefined symbol) is refused here: nothing has been
     * suspended or destroyed, the current Session keeps serving the guest, and the
     * reason is kept for the backend report and the host's reply. */
    s->last_reload_error[0] = '\0';
    r = pvg_reload_preload(s, new_path, gpu ? gpu : s->gpu_selector, &pre_ns, &pre_vt, &pre_lmid);
    if (r) {
        if (s->qmu_dev) {
            pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK: reload of %s refused before any teardown (%s): "
                    "%s (%s)\n", new_path, s->last_reload_error, pvg_reload_unchanged(s),
                    s->qmu_path ? s->qmu_path : "?");
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] reload of %s refused (%s): the device was already "
                    "down, there is no Session to keep\n", new_path, s->last_reload_error);
        }
        pthread_mutex_unlock(&s->backing_lock);
        return r;
    }

    /* The recovery rule (coordinator ruling 2026-12-19, question 2): an unavailable device's Session refused a reset or
     * was partly set up, so it is suspect and nothing is taken from it.  The successor is created fresh, as by
     * --reset: no willSuspend / finishSuspend, no state hand-over (so no rollback either), and at RELOAD OK the
     * firmware identity is re-armed and the handshake generation bumped, so the guest sees a reset device.  The only
     * calls this reload makes into that Session are its stop phase and teardown. */
    const bool recovering = __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE);
    const bool fresh = reset || recovering;

    /* Transparent reload (no --reset): suspend the live Session first, while the
     * vtable is still A and before the reversible stop (whose producer quiesce
     * closes root admission for good, so a drain could not finish after it). */
    if (s->qmu_dev && !fresh && pvg_vt_can_suspend(pvg_qvt)) {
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
                    "refused, %s (cold restart to change it)\n", q, new_path, pvg_reload_unchanged(s));
            pthread_mutex_unlock(&s->backing_lock);
            return -EBUSY;
        }
        q = pvg_qvt->session_finish_suspend(s->qmu_dev, &owned, &blob_len);
        if (q == 0 && owned) {
            blob = g_memdup2(owned, blob_len);        /* plugin-owned copy */
            pvg_qvt->suspend_state_free(owned);       /* released by the instance that made it */
        }
        if (q != 0 || !blob) {
            /* finishSuspend failed after willSuspend accepted (e.g. a drain timeout):
             * the readers are already quiesced, so the old Session cannot simply
             * continue: fall back to the legacy re-create. */
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] suspend refused (%d): reload: guest GPU state lost\n", q);
            g_free(blob);
            blob = NULL;
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload] suspend state captured: %zu bytes\n", blob_len);
        }
    } else if (recovering) {
        pvg_log(s, "[uniq-vgpu-ml][reload] recovering the unavailable device (reason=%s): no state hand-over from its "
                "Session (it refused a reset or was partly set up); the successor is created fresh, as by --reset\n",
                pvg_unavailable_reason(s));
    } else if (s->qmu_dev && !reset) {
        pvg_log(s, "[uniq-vgpu-ml][reload] current libmlapi has no suspend API: legacy reload "
                "(guest GPU state lost)\n");
    }
    old_path = s->qmu_path ? g_strdup(s->qmu_path) : NULL;
    if (old_path && old_path[0] != '/') {
        /* D-QDEV-RELOAD-ROLLBACK-EIO guard: a non-absolute record (an older realize
         * stored the bare SONAME) is resolved from the loaded instance before the
         * Session is torn down, so a rollback can re-create it. */
        void *h = dlopen(old_path, RTLD_NOW | RTLD_NOLOAD);
        char *abs = pvg_handle_path(h, "qmu_destroy");
        if (h) dlclose(h);
        if (abs) {
            pvg_log(s, "[uniq-vgpu-ml][reload] previous library %s resolved to %s\n", old_path, abs);
            g_free(old_path);
            old_path = abs;
        } else {
            pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] previous library %s is not a resolvable file path: "
                    "a rollback cannot re-create it\n", old_path);
        }
    }

    /* From here the previous Session no longer serves as it was (it is suspended, or its stop phase begins): every
     * exit below is RELOAD OK, ROLLBACK OK or unavailable (pvg_reload_unavailable). */
    /* On a re-entry after a FAILED reload the Session is already NULL (dead
     * device): skip the stop + teardown and go straight to loading a (rollback)
     * instance.  Otherwise do the reversible quiesce + symmetric teardown. */
    if (s->qmu_dev) {
        r = pvg_stop_phase_reversible(s);
        if (r) {
            /* the previous Session stays installed with its present roots closed (and suspended, with a state) */
            (void)pvg_reload_unavailable(s, r, "stop_phase", new_path);
            pthread_mutex_unlock(&s->backing_lock);
            g_free(blob);
            g_free(old_path);
            return r;
        }
        /* crash-safe full in-process teardown: qmu_destroy joins the four QMetal
         * workers and releases the VkDevice, then the host owners are leak-reset.
         * Leaves s->qmu_dev == NULL, device state parked in PvgState. */
        pvg_reload_teardown(s);
    }
    g_assert(!s->qmu_dev);

    /* B13-G1-GPU-SELECT-01: the new Session opens the GPU of ",gpu=SEL" (none: the live Session's selector).  SEL is
     * pending (reload_gpu_selector, this create only); s->gpu_selector stays the previous Session's until the reload
     * succeeds, so a same-blob rollback re-creates the previous Session on its own selector (audit HOLD
     * 20261218T013525Z, selftest 10j).  It is committed with the path and the reload count below. */
    if (gpu) {
        pvg_log(s, "[uniq-vgpu-ml][reload] new Session GPU selector %s (was %s)\n", gpu,
                s->gpu_selector ? s->gpu_selector : "default");
    }
    s->reload_gpu_selector = gpu;
    r = pvg_reload_adopt_and_create(s, new_path, pre_ns, &pre_vt, pre_lmid);
    s->reload_gpu_selector = NULL;
    const char *stage = "session_create";   /* the step an unavailable exit below names */
    if (!r && blob) {
        stage = "state_handover";
        r = pvg_resume_from_blob(s, blob, blob_len, new_path);   /* starts the workers itself */
        if (r && old_path) {
            /* Rollback (plan section 3 step 5): B refused the state; re-create A and
             * resume it from the SAME blob.  The reload itself still fails. */
            int rb;
            pvg_log(s, "[uniq-vgpu-ml][reload] rolling back to %s with the same suspend state\n", old_path);
            if (s->qmu_dev && (s->present_started || s->render_started)) {
                (void)pvg_stop_phase_reversible(s);   /* B's workers, if didResume failed */
            }
            pvg_reload_teardown(s);
            rb = pvg_reload_load_and_create(s, old_path);
            if (!rb) rb = pvg_resume_from_blob(s, blob, blob_len, old_path);
            if (!rb) {
                g_free(s->qmu_path);
                s->qmu_path = g_strdup(old_path);
                pvg_log(s, "[uniq-vgpu-ml][reload] ROLLBACK OK: %s resumed, reload of %s refused\n",
                        old_path, new_path);
                /* the reason first: last_reload_error is 512 bytes, so a long path is what gets cut */
                g_snprintf(s->last_reload_error, sizeof(s->last_reload_error),
                           "rolled back: the successor could not resume the suspend state (%s); the previous "
                           "library serves: %s (refused: %s)", strerror(-r), old_path, new_path);
                /* the rollback's successful-successor terminal: set up, workers restarted, resumed (didResume).  Under
                 * the recovery rule a rollback follows only a suspend, i.e. a reload of an AVAILABLE device, so this
                 * publishes nothing; kept so that either successful terminal publishes by construction */
                pvg_slots_kept_settle(s, true, "rollback");
                pvg_successor_available(s, "rollback");
            } else {
                pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] rollback failed: reload: guest GPU state lost\n");
                (void)pvg_reload_unavailable(s, rb, "rollback", new_path);
            }
            pthread_mutex_unlock(&s->backing_lock);
            g_free(blob);
            g_free(old_path);
            return r;
        }
    }
    if (r) {
        /* the successor's setup failed (no Session, or a partial one installed), or its state hand-over failed with
         * no previous library to roll back to */
        (void)pvg_reload_unavailable(s, r, stage, new_path);
        pthread_mutex_unlock(&s->backing_lock);
        g_free(blob);
        g_free(old_path);
        return r;   /* device unavailable; a later reload recovers it */
    }
    /* a hand-over started the workers before didResume (pvg_resume_from_blob) */
    r = blob ? 0 : pvg_restart_workers(s);
    g_free(blob);
    g_free(old_path);
    if (r) {
        pvg_log(s, "[uniq-vgpu-ml][reload][ERROR] restart workers failed: %s\n", strerror(-r));
        (void)pvg_reload_unavailable(s, r, "worker_restart", new_path);
        pthread_mutex_unlock(&s->backing_lock);
        return r;
    }

    /* In-place device reset re-handshake: re-arm the firmware identity and bump
     * the handshake generation (host-side stand-in for the guest kext's
     * HandshakeGeneration bump; the live gate measures the real guest bump).
     * A recovery is a reset reload too (the recovery rule above). */
    if (fresh) {
        pvg_fw_identity_rearm(s, "backend reload");
        s->handshake_generation++;
    }
    s->reload_count++;
    g_free(s->qmu_path);
    s->qmu_path = g_strdup(new_path);
    if (gpu) {
        g_free(s->gpu_selector);
        s->gpu_selector = g_strdup(gpu);
    }

    pvg_log(s, "[uniq-vgpu-ml][reload] RELOAD #%" PRIu64 " OK -> %s lmid=%ld "
            "handshake_gen=%" PRIu64 " qmu_errors=%" PRIu64 " banner='%s'\n",
            s->reload_count, new_path, s->qmu_lmid, s->handshake_generation,
            s->qmu_error_count, s->backend_banner);
    /* the reload's successful-successor terminal: set up, then resumed (hand-over) or its workers restarted; the kept
     * slot requests are settled here, before the device is published (D-L165-SLOT-REATTACH r2) */
    pvg_slots_kept_settle(s, true, "reload");
    pvg_successor_available(s, "reload");
    pthread_mutex_unlock(&s->backing_lock);
    return 0;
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
    /* D-MIRROR-PANEL-FREEZE B2 (audit 20261219T110736Z finding 1): no scaler transform runs across the reload; the
     * drain waits with the memory table open, since a transform's guest-memory lookups need it. */
    r = pvg_scaler_drain_begin(s);
    if (r == 0) {
        r = pvg_backend_reload_body(s, new_path, reset);
    }
    pvg_scaler_drain_end(s);
    if (was_quiesced) {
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

/* qdp v3 abi_tag op: the FROZEN envelope/transport version (NOT the backend
 * command/capability set). An updater compares this across a bundle swap. */
static const char *pvg_abi_tag(void *priv) { (void)priv; return PVG_ENVELOPE_VERSION; }

/* qdp v4 reload op: full in-process REAL-renderer (libmlapi/QMetal) reload.
 * The host has already quiesced the device (memory write-lock + IRQ hold); it
 * resumes after.  `path` is the new libmlapi .so; QDP_RELOAD_RESET arms the
 * in-place device-reset re-handshake. */
static int pvg_reload_op(void *priv, const char *path, uint32_t flags)
{
    PvgState *s = priv;
    if (!s) return -EINVAL;
    return pvg_backend_reload(s, path, (flags & QDP_RELOAD_RESET) ? 1 : 0);
}

/* qdp v4 backend_report op: the reload health-gate reads this before and after
 * a reload (envelope frozen? handshake bumped? 0 new QMU errors? gpuRestart
 * within budget?). */
/* D-L165-PATH-QUOTE (option E, coordinator GO 2026-12-20): the backend report's path= value bound (its encoding,
 * without the NUL).  With it the whole report stays within qdev-host's BACKEND_REPORT_MAX (4096): about 2.8 KB at
 * most. */
#define PVG_REPORT_PATH_MAX 1023

/* D-L165-PATH-QUOTE: SRC as the report's path= value, ONE token: '%' (0x25), '\'' (0x27), every byte <= 0x20 and 0x7f
 * as %XX (two upper-case hex digits), every other byte literal, so a path without them is written as before (the
 * display verb's name= is the in-tree precedent, disp-follow.h).  NULL (no library): "?".  False, OUT empty, when the
 * encoding exceeds PVG_REPORT_PATH_MAX bytes or LEN: the caller reports "?", never a cut value (a cut value would be
 * a wrong rollback target for qdevctl). */
static bool pvg_report_path_escape(const char *src, char *out, size_t len)
{
    static const char hex[] = "0123456789ABCDEF";
    const size_t max = MIN(len, (size_t)PVG_REPORT_PATH_MAX + 1);
    size_t n = 0;

    if (!len) {
        return false;
    }
    out[0] = 0;
    if (!src) {
        g_strlcpy(out, "?", len);
        return len >= 2;
    }
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        const bool esc = *p == '%' || *p == '\'' || *p <= 0x20 || *p == 0x7f;

        if (n + (esc ? 3 : 1) >= max) {
            out[0] = 0;
            return false;
        }
        if (esc) {
            out[n++] = '%';
            out[n++] = hex[*p >> 4];
            out[n++] = hex[*p & 15];
        } else {
            out[n++] = (char)*p;
        }
    }
    out[n] = 0;
    return true;
}

static const char *pvg_backend_report(void *priv, char *buf, size_t len)
{
    PvgState *s = priv;
    PvgIrqLine line;
    char intx[512], irq[64], path[PVG_REPORT_PATH_MAX + 1];

    if (!s || !buf || !len) return NULL;
    /* L93: the durable INTx failure receipt (intx_* tokens, pvg_irq_line_report; qdev-host's control "stats" and
     * its stats at exit repeat them).  Snapshot under irq_lock, released before backing_lock: no new lock nesting.
     * Report contract (R3): every structured key=value token, the intx_* tokens among them, comes BEFORE the first
     * quoted free-text value (banner='...', last_reload_error='...': unescaped, e.g. "the guest's ...").  A
     * consumer may stop at the first token holding a quote (qdev-host plugin_intx_tokens).  Keys and value formats
     * are unchanged; " path=" (with its leading space) is the served library's key.  D-L165-PATH-QUOTE: path= is ONE
     * token, never holding a space or a quote: its value is the served file with '%', '\'', the bytes <= 0x20 and
     * 0x7f as %XX (pvg_report_path_escape), "?" for no library or one whose encoding exceeds PVG_REPORT_PATH_MAX.
     * Readers find every token by its name (qdev-host plugin_report_field / plugin_intx_tokens, qdevctl
     * _parse_backend_report), none by its neighbour. */
    pthread_mutex_lock(&s->irq_lock);
    line = s->irq_line;
    pthread_mutex_unlock(&s->irq_lock);
    pvg_irq_line_report(&line, intx, sizeof(intx));
    /* D-PVG-MSI-DISABLED-RAISE: the irq_* tokens follow path= (the intx_* tokens keep their place right before it) and
     * precede the first quoted value, so qdev-host repeats them next to irqs / irqs dropped */
    pvg_irq_line_irq_report(&line, irq, sizeof(irq));
    pthread_mutex_lock(&s->backing_lock);
    /* D-L165-UNAVAILABLE-HOST-INGRESS: an unavailable device's Session (it refused a reset or was partly set up) is
     * not asked for its identity (gpu_uuid=? ...), and it hands no state over (the recovery rule,
     * pvg_backend_reload_body_path): state_handover=0 handover_flush=0, so qdev-host's reload admission under an
     * attached guest treats the recovery as the state loss it is (a fresh Session, as --reset) */
    const bool unavailable = __atomic_load_n(&s->device_unavailable, __ATOMIC_ACQUIRE);
    const bool handover = !unavailable && pvg_vt_can_suspend(pvg_qvt) && pvg_vt_can_resume(pvg_qvt);
    /* B13-G4-PHYS-IDENTITY-01: the Session's own physical GPU and loss latch (structured tokens, before path=) */
    char gpu[192];
    {
        struct qmu_physical_identity_v1 id;
        memset(&id, 0, sizeof id);
        id.version = QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION;
        id.struct_size = sizeof id;
        const bool have = !unavailable && s->qmu_dev && s->physical_gpu_peer &&
                          s->physical_gpu_peer->query_identity(s->qmu_dev, &id) == 0;
        pvg_gpu_report_tokens(have ? &id : NULL, gpu, sizeof gpu);
    }
    if (!pvg_report_path_escape(s->qmu_path, path, sizeof path)) {
        g_strlcpy(path, "?", sizeof path);
        if (!s->report_path_warned) {
            s->report_path_warned = true;
            pvg_log(s, "[uniq-vgpu-ml][WARN] backend report: the served library's file name (%zu bytes) exceeds the "
                    "report's path= bound (%d bytes encoded): reported as path=?, so qdevctl has no rollback target "
                    "for this library\n", strlen(s->qmu_path), PVG_REPORT_PATH_MAX);
        }
    }
    /* D-L165-RECOVERY-FLAG: device_available=0|1 (the flag that gates guest MMIO, the reset and the host ingress), a
     * structured token before state_handover, so before path= and the first quoted value: qdev-host's reload
     * admission (plugin_report_token) admits a reload of an unavailable device under an attached guest as a
     * recovery, whose guest GPU state is already lost (the recovery rule, pvg_backend_reload_body_path) */
    /* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: each slot's kept-attach outcome (slot_kept_result), structured tokens
     * before path=: slot<k>_kept=pending|attached|refused, none for no outcome.  qdev-host's display verb reads them
     * ("ok kept ..." for a kept attach, "display <k> status").  Host main loop, as every slot field. */
    char kept[16 * 24] = "";
    for (uint32_t k = 1, n = 0; k < s->display_ports && k < 16; k++) {
        static const char *const name[] = { [PVG_SLOT_RESULT_PENDING] = "pending",
                                            [PVG_SLOT_RESULT_ATTACHED] = "attached",
                                            [PVG_SLOT_RESULT_REFUSED] = "refused" };
        const uint8_t r = s->slot_kept_result[k];

        if (r > PVG_SLOT_RESULT_NONE && r <= PVG_SLOT_RESULT_REFUSED) {
            n += (uint32_t)g_snprintf(kept + n, sizeof kept - n, " slot%u_kept=%s", k, name[r]);
        }
    }
    /* D-REPORT-DEVLOST-BLIND (lane L176 U1b): lost_device_close=0|1, the live library's capability that its Session
     * closes after a native device loss (PVG_QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE), a structured token right after
     * device_available (before state_handover, so the documented "handover_flush, then the intx_* tokens" order holds);
     * qdev-host refuses a reload of a device whose device_lost=1 (the gpu tokens) without it, before the QMP stop */
    const uint32_t caps = pvg_qvt && pvg_qvt->suspend_state_capabilities ? pvg_qvt->suspend_state_capabilities() : 0;
    /* L177 SLOT-FRAME-STATS (behaviour-neutral diagnostic, the D1 J8 discriminator: the guest's port-k frame signal
     * rate vs the host's slot frame jobs and their latency): per exported slot k (1 .. display-ports - 1) the slot
     * frame counters, structured tokens right after the slot<k>_kept tokens (before the intx_* tokens, so before
     * path= and the first quoted value; qdev-host's control "stats" repeats them, plugin_intx_tokens):
     *   slot<k>_ingress    (R2) the port's new_frame_signal callback arrivals, counted in the callback before the
     *                      enqueue (host ingress, not a guest event count)
     *   slot<k>_signals    the port's new-frame signals that reached pvg_slot_frame_handler_bh or were refused at
     *                      its dispatch (pvg_slot_signal_dropped): device-loop dispatch
     *   slot<k>_merged     those that came while a frame was in flight (each one, whether or not it armed `again`)
     *   slot<k>_dropped    those with no target to serve them (and a kick that found no Vulkan context)
     *   slot<k>_jobs       frame jobs started (pvg_slot_kick set busy), the one more of a merge included
     *   slot<k>_jobs_timed (R2) the timed completions (a mean over a window: delta job_ms_sum / delta jobs_timed,
     *                      only for a positive delta jobs_timed; R3: jobs_timed, job_ms_sum and job_ms_max are one
     *                      snapshot, pvg_slot_job_stats)
     *   slot<k>_job_ms_sum, slot<k>_job_ms_max   the timed jobs' kick -> apply / publish decision time in
     *                      pvg_slot_frame_completed_bh (g_get_monotonic_time), ms with three decimals; max is
     *                      cumulative for the plugin instance
     * All cumulative for the plugin instance (not reset by a reload); readers take interval deltas of two reads on
     * one instance.  Never a cut token: when the report with them does not fit LEN, it is written again without them
     * (exactly the report as before; a reader treats that sample as unavailable). */
    char fstats[16 * 8 * 40] = "";
    for (uint32_t k = 1, n = 0; k < s->display_ports && k < G_N_ELEMENTS(s->slot_out) && n < sizeof fstats; k++) {
        PvgSlotOut *o = &s->slot_out[k];
        uint64_t timed, sum, max;

        pvg_slot_job_stats(o, &timed, &sum, &max);   /* R3: one tuple, never a count with another update's time */

        n += (uint32_t)g_snprintf(fstats + n, sizeof fstats - n,
                                  " slot%u_ingress=%" PRIu64 " slot%u_signals=%" PRIu64 " slot%u_merged=%" PRIu64
                                  " slot%u_dropped=%" PRIu64 " slot%u_jobs=%" PRIu64 " slot%u_jobs_timed=%" PRIu64
                                  " slot%u_job_ms_sum=%" PRIu64 ".%03u slot%u_job_ms_max=%" PRIu64 ".%03u",
                                  k, pvg_slot_stat(&o->ingress), k, pvg_slot_stat(&o->signals), k,
                                  pvg_slot_stat(&o->merged), k, pvg_slot_stat(&o->dropped), k, pvg_slot_stat(&o->jobs),
                                  k, timed, k, sum / 1000,
                                  (unsigned)(sum % 1000), k, max / 1000, (unsigned)(max % 1000));
    }
    /* L178 OUTPUT-ON-DEMAND: output_skipped=N, port 0's frames not copied while nobody took them (cumulative for the
     * plugin instance): a structured token after the slot<k>_kept ones, in every report */
    pthread_mutex_lock(&s->scan.lock);
    const uint64_t output_skipped = s->scan.output_skipped;
    pthread_mutex_unlock(&s->scan.lock);
#define PVG_BACKEND_REPORT_FORMAT(frame_stats)                                                                         \
    g_snprintf(buf, len,                                                                                               \
               "envelope=%s reloads=%" PRIu64 " handshake_gen=%" PRIu64                                                \
               " qmu_errors=%" PRIu64 " gpu_restarts=%" PRIu64 " lmid=%ld instance=%p device_available=%d"             \
               " lost_device_close=%d state_handover=%d handover_flush=%d%s output_skipped=%" PRIu64 "%s %s %s path=%s" \
               " %s banner='%s'"                                                                                       \
               " last_reload_error='%s'",                                                                              \
               PVG_ENVELOPE_VERSION, s->reload_count, s->handshake_generation,                                         \
               s->qmu_error_count, s->qmu_gpu_restart_count, s->qmu_lmid, s->qmu_ns, unavailable ? 0 : 1,              \
               (caps & PVG_QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE) ? 1 : 0,                                                 \
               handover ? 1 : 0, (handover && (caps & 1u)) ? 1 : 0,                                                    \
               kept, output_skipped, (frame_stats), intx, gpu, path, irq, s->backend_banner, s->last_reload_error)
    const int need = PVG_BACKEND_REPORT_FORMAT(fstats);
    if ((need < 0 || (size_t)need >= len) && fstats[0]) {
        (void)PVG_BACKEND_REPORT_FORMAT("");
    }
#undef PVG_BACKEND_REPORT_FORMAT
    pthread_mutex_unlock(&s->backing_lock);
    return buf;
}

static const qdp_device_ops ops = {
    .abi_version = QDP_ABI_VERSION,
    .name = "uniq-vgpu",
    .version = "0.3-reload",
    .setup = pvg_setup,
    .teardown = pvg_teardown,
    .reset = pvg_reset,
    .get_scanout = pvg_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2,   /* KMS-ZC-FLIP-01: held + prev_held stay unwritten */
    .quiesce = pvg_quiesce,
    .resume = pvg_resume,
    .dma_register = pvg_dma_register,
    .dma_unregister = pvg_dma_unregister,
    .get_cursor = pvg_get_cursor,
    .ui_info = pvg_ui_info,
    .abi_tag = pvg_abi_tag,
    .swap = pvg_swap,
    .reload = pvg_reload_op,
    .backend_report = pvg_backend_report,
    .display_attach = pvg_display_attach,                /* qdp v5 (L118 U6a) */
    .display_detach = pvg_display_detach,
    .get_scanout_port = pvg_get_scanout_port,            /* qdp v5 (L118 U6b-1) */
    .get_cursor_port = pvg_get_cursor_port,              /* qdp v6 (L152 DISP-SLOT-CURSOR-01) */
    .output_wanted = pvg_output_wanted,                  /* qdp v8 (L178 OUTPUT-ON-DEMAND) */
    .get_scanout_state = pvg_get_scanout_state,
};

__attribute__((visibility("default")))
const qdp_device_ops *qdp_plugin_v1(void) { return &ops; }
