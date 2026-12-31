/*
 * uniq-vgpu plugin: internal declarations shared by its source files.
 *
 * Port of the apple-gfx-ml device of the uniq-vgpu QEMU fork
 * (hw/display/apple-gfx-ml.c and companions at c43589029b) to a qdev-host
 * plugin. The QEMU main loop / BQL of the fork becomes one plugin thread, the
 * "device loop" (agfx-main): every function the fork ran in a main-loop BH
 * runs there, in FIFO order. MMIO is served directly on the host's vfio-user
 * thread. Guest memory comes from the host's DMA regions (memfd + offset),
 * which the plugin maps itself, so a mapping handed to QMetal stays valid
 * while QMetal holds it, as a MemoryRegion reference does in the fork.
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#ifndef UNIQ_VGPU_H
#define UNIQ_VGPU_H

#define _GNU_SOURCE
#include "pvg-intx.h"
#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>
#include <glib.h>

#include "qdp.h"
#include "qmu/qmetal_unified.h"
#include "qmu/qmu_log_bridge.h"   /* QMU_LOG_SHARED_WITH_ML_FALLBACK, when the include is new enough */
#include "qmu/qmu_owned_display_frame.h"
#include "qmu-private/qmu_guest_ram_region_v1.h"
#include "qmu-private/qmu_mapped_transport_v1.h"
#include "qmu-private/qmu_ordinary_physical_capture_v2.h"
#include "qmu-private/qmu_ordinary_physical_comparison_v1.h"
#include "qmu-private/qmu_ordinary_task_memory_v1.h"
#include "qmu-private/qmu_physical_gpu_v1.h"

/* Declared in QMetal's C++ qmu_vulkan.h, which C cannot include. Forward it
 * here so the backend vtable below can take its exact type. */
struct qmu_vulkan_ctx;
/* Optional per-port callback record: old QMetal headers do not declare it. */
struct qmu_display_port_callbacks;
void qmu_vk_consume_current_frame_signal(struct qmu_vulkan_ctx *ctx);

/* ============================================================ backend vtable
 * (L-WARMSWAP-INPROC-RELOAD) The REAL renderer (libmlapi / QMetal) is reloaded
 * in-process on stock QEMU by destroying the live Session, dlmopen()-ing a new,
 * co-resident libmlapi build into a fresh link-map namespace, and re-creating
 * the Session on it from the PARKED PvgState.  struct layouts can differ
 * between builds, so EVERY qmu_* call on a Session must go to the instance that
 * CREATED it: the whole qmu_* surface this plugin imports (29 functions + the
 * added qmu_destroy, 35 call sites) is routed through this per-process
 * function-pointer vtable, bound from the active instance's dlopen handle.
 *
 * The field types are taken with __typeof__ from the real prototypes above, so
 * the vtable is exact and tracks the headers automatically; the call sites are
 * then rewritten to the vtable by the object-like macros at the end of this
 * block.  Because the only remaining references to the qmu_* names are these
 * compile-time __typeof__ uses, uniq-vgpu.so carries no direct link-time
 * dependency on any routed symbol: the base instance is bound explicitly by
 * dlopen("libmlapi.so") at setup, and every reload target by dlmopen(NEWLM). */
/* D-REPORT-DEVLOST-BLIND (lane L176): qmu_suspend_state_capabilities() bit of a library whose Session closes after a
 * native device loss (QMetal QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE, LOST-DEVICE-DRAIN); reported as lost_device_close=1,
 * which qdev-host's reload admission requires before it reloads a device whose report says device_lost=1 */
#define PVG_QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE 2u
struct pvg_qmu_vt {
    __typeof__(qmu_create_extended)                                   *create_extended;
    __typeof__(qmu_destroy)                                           *destroy;
    __typeof__(qmu_set_debug_level)                                   *set_debug_level;
    __typeof__(qmu_log_set_callback)                                  *log_set_callback;
    __typeof__(qmu_log_category_name)                                 *log_category_name;
    __typeof__(qmu_log_level_name)                                    *log_level_name;
    __typeof__(qmu_mmio_read)                                         *mmio_read;
    __typeof__(qmu_mmio_write)                                        *mmio_write;
    __typeof__(qmu_session_quiesce_host_callback_producers_deferred)  *session_quiesce_host_callback_producers_deferred;
    __typeof__(qmu_session_rethrow_quiesce)                           *session_rethrow_quiesce;
    __typeof__(qmu_session_finish_retirement_for_exit)                *session_finish_retirement_for_exit;
    __typeof__(qmu_session_get_vulkan)                                *session_get_vulkan;
    __typeof__(qmu_session_acquire_host_work)                         *session_acquire_host_work;
    __typeof__(qmu_session_current_host_work)                         *session_current_host_work;
    __typeof__(qmu_session_invoke_host_work)                          *session_invoke_host_work;
    __typeof__(qmu_session_release_host_work)                         *session_release_host_work;
    __typeof__(qmu_session_retain_host_work)                          *session_retain_host_work;
    __typeof__(qmu_get_private_mapped_transport_v1)                   *get_private_mapped_transport_v1;
    __typeof__(qmu_get_private_guest_ram_region_v1)                   *get_private_guest_ram_region_v1;
    __typeof__(qmu_get_private_physical_gpu_v1)                       *get_private_physical_gpu_v1;
    __typeof__(qmu_get_private_ordinary_physical_capture_v2)          *get_private_ordinary_physical_capture_v2;
    __typeof__(qmu_get_private_ordinary_physical_comparison_v1)       *get_private_ordinary_physical_comparison_v1;
    __typeof__(qmu_get_private_ordinary_task_memory_v1)               *get_private_ordinary_task_memory_v1;
    __typeof__(qmu_iosfc_present_tick)                                *iosfc_present_tick;
    __typeof__(qmu_display_copy_selected_current_target)              *display_copy_selected_current_target;
    __typeof__(qmu_display_publish_mode_target)                       *display_publish_mode_target;
    __typeof__(qmu_display_target_release)                            *display_target_release;
    __typeof__(qmu_get_display_cursor_position)                       *get_display_cursor_position;
    __typeof__(qmu_owned_display_frame_release)                       *owned_display_frame_release;
    __typeof__(qmu_vk_consume_current_frame_signal)                   *vk_consume_current_frame_signal;
    __typeof__(qmu_vk_encode_submit_owned_display_frame)              *vk_encode_submit_owned_display_frame;
    __typeof__(qmu_vk_prepare_owned_display_frame)                    *vk_prepare_owned_display_frame;
    /* Optional (newer than the first qdev package's QMetal): NULL when the
     * instance does not export it, exactly like the private getters. */
    __typeof__(qmu_display_set_mode_list)                             *display_set_mode_list;
    /* Optional (QMetal MAPPER-ADMIT-01): the plugin's answer whether a surface finds a place in the mapper bridge.  A plain
     * pointer type, so the plugin builds against an older QMetal include; NULL on an instance that does not export it ->
     * a surface without a place is mapped all the same, as before. */
    int (*set_mapper_admit)(qmu_session *, int (*admit)(void *, const qmu_mapper_surface_pub *));
    /* Optional (L118 U6a, QMetal DISP-PORT-ATTACH-01): the guest display slots' client attach/detach. */
    __typeof__(qmu_display_attach)                                    *display_attach;
    __typeof__(qmu_display_detach)                                    *display_detach;
    __typeof__(qmu_display_get_attached)                              *display_get_attached;
    /* Optional (L118 U6b-1, QMetal DISP-PORT-FRAMES-01 U3b): a display port's own owned frame; the done callback names
     * the port (qmu_owned_display_done_port).  Plain pointer types, so the plugin builds against an older QMetal
     * include; NULL on an instance that does not export it -> the slots' frames are not exported (logged). */
    int (*vk_prepare_owned_display_frame_port)(struct qmu_vulkan_ctx *, uint32_t port, struct qmu_display_target *,
                                               void (*done_port)(void *, uint32_t, qmu_owned_display_frame *,
                                                                 const qmu_render_frame_completion *),
                                               void *done_context, qmu_owned_display_frame **out_owned);
    /* Optional (L118 U6b-1 R2, QMetal DISP-PORT-FRAMES-01 R2 / DISP-PORT-CURRENT-01 R2, lane L124 U3 R2 / U3b R2): the
     * Session's creation with the per-port display callback record (qmu_display_port_callbacks), and a port's own
     * output target (the legacy qmu_display_publish_mode_target is port 0's).  Plain pointer types, so the plugin
     * builds against an older QMetal include; NULL on an instance that does not export them -> no slot frames. */
    qmu_session *(*create_extended_display_ports)(const qmu_extended_config *, const qmu_extended_callbacks *,
                                                  const struct qmu_display_port_callbacks *);
    /* Optional (L153 U1-A, QMetal QMU-GUEST-PERSONALITY-01, main 4a7520464): the same creation with a declared guest
     * personality record (qmu_guest_personality); only a Session created through it with QMU_GUEST_PERSONALITY_EEE1 is
     * offered the host GL trust list (UQTL).  Plain pointer types, so the plugin builds against an older QMetal
     * include; NULL on an instance that does not export it -> the Session is created undeclared, as before. */
    qmu_session *(*create_extended_with_personality)(const qmu_extended_config *, const qmu_extended_callbacks *,
                                                     const struct qmu_display_port_callbacks *,
                                                     const struct qmu_guest_personality *);
    qmu_status (*display_publish_mode_target_port)(struct qmu_vulkan_ctx *, uint32_t port, uint32_t width,
                                                   uint32_t height, struct qmu_display_target **out_owned_current);
    /* Optional: the PGDevice reset boundary (reference -[PGDevice reset]).
     * NULL on a libmlapi older than the port of the reset lifecycle; pvg_reset
     * then logs an [ERROR] (the guest's next boot would stall) and goes on. */
    __typeof__(qmu_session_reset_for_device_reset)                    *session_reset_for_device_reset;
    /* Optional (DISP-D1, QMetal newer than 2522102b1): the frame's readback lands straight in the scanout
     * buffer reserved for it. Typed here, not by __typeof__, so the plugin still builds against an older
     * QMetal include; NULL on an instance that does not export them -> the BH read copies as before. */
    int (*display_frame_attach_destination)(qmu_owned_display_frame *, void *bytes, size_t length,
                                            uint32_t stride);
    int (*display_frame_attach_destination_fd)(qmu_owned_display_frame *, void *bytes, size_t length,
                                               uint32_t stride, int dmabuf_fd, uint64_t dmabuf_offset);
    void (*display_forget_destinations)(struct qmu_vulkan_ctx *, const void *base, size_t length);
    /* Optional (D-DISPD1-FINAL-RELEASE, QMetal lane/l19-d1-final-release-20261204 de8b41df): the same attach plus a
     * notification of the frame's FINAL release (qmu_owned_display_frame.h); `release` is a PvgDestRelease (the
     * layout of qmu_display_destination_release v1).  DISP-D1 attaches only through it: without it the plugin cannot
     * learn when the attached bytes are its own again, so the frame keeps the copy path. */
    int (*display_frame_attach_destination_notify)(qmu_owned_display_frame *, void *bytes, size_t length,
                                                   uint32_t stride, int dmabuf_fd, uint64_t dmabuf_offset,
                                                   const void *release);
    /* Optional: the PGDevice suspend/resume state hand-over (apple-virgl plan
     * 20261118 Q4-Q6; DSGP v2 blob = reference serializeSuspendState format).
     * Plain pointer types, so the plugin builds against an older header; NULL
     * on a libmlapi without the port -> reload uses the legacy re-create. */
    int (*session_will_suspend)(qmu_session *s);
    int (*session_finish_suspend)(qmu_session *s, void **blob, size_t *length);
    int (*session_will_resume)(qmu_session *s, const void *blob, size_t length, uint32_t *error_code);
    int (*session_did_resume)(qmu_session *s);
    int (*suspend_state_validate)(const void *blob, size_t length, uint32_t *error_code);
    void (*suspend_state_free)(void *blob);   /* the blob's owning instance releases it */
    /* bit0: finishSuspend flushes every GPU-written resource to its guest backing
     * (reference flushResources).  Absent = no flush.
     * bit1 (PVG_QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE): a Session whose native device is lost still closes (every
     * pending job, fence and stamp completes or fails within a bound).  Absent = a lost Session's stop may hang. */
    uint32_t (*suspend_state_capabilities)(void);
    /* D-RELOAD-RESIDUE: joins the instance's process-lifetime threads after its
     * last Session was destroyed.  Absent on an older build -> the retired
     * instance stays resident (RTLD_NODELETE semantics, as before). */
    int (*library_retire)(void);
    /* Optional (QMetal ARM64-G2 r2; D-W6-G2-SCOPE / DEC-3 2026-12-04): side-effect-free queries for the reload's
     * successor guard.  a64_verdict_query reads the Session's armed arm64 verdict page (QMU_OK = 0, armed 0/1);
     * a64_verdict_abi reports that the instance serves ADMIT 0x7E21 and carries an armed page across a hand-over
     * (QMXT tag 8), >= PVG_A64_VERDICT_ABI_MIN.  Plain pointer types (the plugin builds against an older QMetal
     * include); NULL on an instance that does not export them: a predecessor without the query has nothing armed,
     * a successor without the abi cannot keep an armed page. */
    qmu_status (*a64_verdict_query)(qmu_session *s, uint32_t *armed, uint64_t *gpa, uint32_t *slots);
    uint32_t (*a64_verdict_abi)(void);
    /* Optional (D-QMU-LOG-DUAL-SINK-MACROS, QMetal lane/l117-log-shared-dest-20261208 6335c8bed,
     * include/qmu/qmu_log_bridge.h): the embedder declares that the log bridge callback writes to the same stream as
     * the ML logger's no-callback stderr fallback; QMetal then writes a dual-sink diagnostic once, through the bridge
     * (while no ML callback is installed).  Per instance (a dlmopen'd instance starts undeclared).  Plain pointer type
     * (the plugin builds against an older QMetal include); NULL on an instance that does not export it -> no call, every
     * dual-sink line keeps its two copies, as before. */
    void (*log_declare_shared_sink)(unsigned int flags);
    /* Optional (D-MIRROR-PANEL-FREEZE B2, lane L158; QMetal include/qmu/qmu_scaler.h): the paravirtual scaler's
     * transform on two IOSurfaceParavirt mapping IDs with the processed 0x1b0-byte TSD; returns the IOReturn the
     * scaler device answers.  Plain pointer type (the plugin builds against an older QMetal include); NULL on an
     * instance that does not export it -> scaler-sock= opens no listener (setup) / requests answer 0xe00002d8. */
    int32_t (*scaler_execute_v1)(qmu_session *s, uint32_t src_mapping_id, uint32_t dst_mapping_id, const void *tsd,
                                 size_t tsd_size);
    /* identity of the instance this vtable was bound from */
    void       *handle;        /* dlopen/dlmopen handle (base = the LM_ID_BASE copy) */
    long        lmid;          /* link-map namespace id (LM_ID_BASE for the base)    */
};

/* The active backend vtable (one device per process; the call-site macros read
 * it).  Bound to the base instance at setup, re-bound to the dlmopen target by
 * pvg_backend_reload(). */
extern const struct pvg_qmu_vt *pvg_qvt;

/* Resolve all routed symbols from `handle` into `vt`.  The four optional
 * private getters may be absent (stored NULL, as the old weak imports were);
 * every other symbol is mandatory and a miss fails the bind.  On failure,
 * `*err` (if non-NULL) names the first missing mandatory symbol. */
bool pvg_qmu_vt_bind(struct pvg_qmu_vt *vt, void *handle, long lmid, const char **err);

/* QMetal's QMU_LOG_SHARED_WITH_ML_FALLBACK (qmu_log_bridge.h, 6335c8bed), for log_declare_shared_sink: the bridge
 * callback writes to the same stream as ML's no-callback stderr fallback.  Kept here so an older include builds. */
#define PVG_QMU_LOG_SHARED_WITH_ML_FALLBACK 0x1u
#ifdef QMU_LOG_SHARED_WITH_ML_FALLBACK
_Static_assert(QMU_LOG_SHARED_WITH_ML_FALLBACK == PVG_QMU_LOG_SHARED_WITH_ML_FALLBACK,
               "QMetal's QMU_LOG_SHARED_WITH_ML_FALLBACK value");
#endif

/* Route every qmu_* call site through the active vtable.  Object-like macros,
 * so both a call `qmu_foo(a)` -> `(pvg_qvt->foo)(a)` and the NULL-test of an
 * optional getter `qmu_get_private_x ? qmu_get_private_x() : NULL` rewrite
 * correctly.  Defined AFTER the struct so the __typeof__ uses above see the
 * real prototypes. */
#define qmu_create_extended                                  (pvg_qvt->create_extended)
#define qmu_destroy                                          (pvg_qvt->destroy)
#define qmu_set_debug_level                                  (pvg_qvt->set_debug_level)
#define qmu_log_set_callback                                 (pvg_qvt->log_set_callback)
#define qmu_log_category_name                                (pvg_qvt->log_category_name)
#define qmu_log_level_name                                   (pvg_qvt->log_level_name)
#define qmu_mmio_read                                        (pvg_qvt->mmio_read)
#define qmu_mmio_write                                       (pvg_qvt->mmio_write)
#define qmu_session_quiesce_host_callback_producers_deferred (pvg_qvt->session_quiesce_host_callback_producers_deferred)
#define qmu_session_rethrow_quiesce                          (pvg_qvt->session_rethrow_quiesce)
#define qmu_session_finish_retirement_for_exit               (pvg_qvt->session_finish_retirement_for_exit)
#define qmu_session_get_vulkan                               (pvg_qvt->session_get_vulkan)
#define qmu_session_acquire_host_work                        (pvg_qvt->session_acquire_host_work)
#define qmu_session_current_host_work                        (pvg_qvt->session_current_host_work)
#define qmu_session_invoke_host_work                         (pvg_qvt->session_invoke_host_work)
#define qmu_session_release_host_work                        (pvg_qvt->session_release_host_work)
#define qmu_session_retain_host_work                         (pvg_qvt->session_retain_host_work)
#define qmu_get_private_mapped_transport_v1                  (pvg_qvt->get_private_mapped_transport_v1)
#define qmu_get_private_guest_ram_region_v1                  (pvg_qvt->get_private_guest_ram_region_v1)
#define qmu_get_private_physical_gpu_v1                      (pvg_qvt->get_private_physical_gpu_v1)
#define qmu_get_private_ordinary_physical_capture_v2         (pvg_qvt->get_private_ordinary_physical_capture_v2)
#define qmu_get_private_ordinary_physical_comparison_v1      (pvg_qvt->get_private_ordinary_physical_comparison_v1)
#define qmu_get_private_ordinary_task_memory_v1              (pvg_qvt->get_private_ordinary_task_memory_v1)
#define qmu_iosfc_present_tick                               (pvg_qvt->iosfc_present_tick)
#define qmu_display_copy_selected_current_target             (pvg_qvt->display_copy_selected_current_target)
#define qmu_display_publish_mode_target                      (pvg_qvt->display_publish_mode_target)
#define qmu_display_target_release                           (pvg_qvt->display_target_release)
#define qmu_get_display_cursor_position                      (pvg_qvt->get_display_cursor_position)
#define qmu_owned_display_frame_release                      (pvg_qvt->owned_display_frame_release)
#define qmu_vk_consume_current_frame_signal                  (pvg_qvt->vk_consume_current_frame_signal)
#define qmu_vk_encode_submit_owned_display_frame             (pvg_qvt->vk_encode_submit_owned_display_frame)
#define qmu_vk_prepare_owned_display_frame                   (pvg_qvt->vk_prepare_owned_display_frame)
#define qmu_display_set_mode_list                            (pvg_qvt->display_set_mode_list)
#define qmu_display_attach                                   (pvg_qvt->display_attach)
#define qmu_display_detach                                   (pvg_qvt->display_detach)
#define qmu_display_get_attached                             (pvg_qvt->display_get_attached)
#define qmu_session_reset_for_device_reset                   (pvg_qvt->session_reset_for_device_reset)

/* ------------------------------------------------------------ atomics */
#define pvg_atomic_read(p)        __atomic_load_n((p), __ATOMIC_SEQ_CST)
#define pvg_atomic_set(p, v)      __atomic_store_n((p), (v), __ATOMIC_SEQ_CST)
#define pvg_atomic_inc(p)         ((void)__atomic_fetch_add((p), 1, __ATOMIC_SEQ_CST))
#define pvg_atomic_dec(p)         ((void)__atomic_fetch_sub((p), 1, __ATOMIC_SEQ_CST))
#define pvg_atomic_fetch_inc(p)   __atomic_fetch_add((p), 1, __ATOMIC_SEQ_CST)
#define pvg_atomic_fetch_dec(p)   __atomic_fetch_sub((p), 1, __ATOMIC_SEQ_CST)
#define pvg_atomic_load_acquire(p) __atomic_load_n((p), __ATOMIC_ACQUIRE)

static inline uint64_t pvg_page_size(void)
{
    static uint64_t page;
    if (!page) {
        page = (uint64_t)sysconf(_SC_PAGESIZE);
    }
    return page;
}

/* ------------------------------------------------------------ guest RAM */

/* One DMA region of the client (DMA_MAP), mapped by the plugin itself from a
 * dup of the region fd. It lives while the table or any pin references it:
 * the plugin analogue of the fork's MemoryRegion reference. */
typedef struct PvgRegion {
    unsigned refs;          /* under PvgMemory.live_lock */
    uint64_t iova;
    uint64_t len;
    int fd;                 /* own dup; -1: no fd (message-DMA only region) */
    uint64_t fd_offset;     /* file offset of iova */
    uint32_t prot;
    uint8_t *map;           /* own MAP_SHARED mapping of [iova, iova + len) */
    bool in_table;
    uint64_t serial;
} PvgRegion;

typedef struct PvgMemory {
    pthread_rwlock_t tab_lock;   /* lookup table; writers: host thread only */
    PvgRegion **tab;             /* sorted by iova */
    unsigned ntab;
    pthread_mutex_t live_lock;   /* refcounts and the live list */
    GPtrArray *live;             /* every region with refs > 0 */
    uint64_t next_serial;
    /* Topology publication seqlock (fork: AgfxTopologySeq): odd while the
     * host is changing the map (quiesce .. resume, or one register). */
    uint64_t topology_seq;
    bool quiesced;               /* host thread only: tab_lock held for write */
    uint64_t refused;            /* non-RAM accesses refused (logged) */
} PvgMemory;

/* ------------------------------------------------------------ device */

typedef struct PvgJob PvgJob;
typedef struct PvgRenderJob PvgRenderJob;
typedef struct PvgPresentCommand PvgPresentCommand;
typedef struct PvgLogEntry PvgLogEntry;
typedef struct AgfxEeeeProviderState AgfxEeeeProviderState;
typedef struct AgfxEeeeNativeContext AgfxEeeeNativeContext;
typedef struct AgfxOrdinaryPhysicalContext AgfxOrdinaryPhysicalContext;
typedef struct AgfxOrdinaryPhysicalOrigin AgfxOrdinaryPhysicalOrigin;

/* Fork AgfxHostWork: an accepted QMetal Session operation (or none, for
 * work outside a Session). */
typedef struct PvgHostWork {
    struct PvgState *state;
    qmu_session_work *work;
} PvgHostWork;

/* qmu_display_destination_release v1 (QMetal qmu_owned_display_frame.h), mirrored so the plugin builds against an
 * older QMetal include.  PVG_D1_FINAL_RELEASE: this plugin returns DISP-D1 destinations at the frame's final release. */
#define PVG_D1_FINAL_RELEASE 1
#define PVG_D1_FINAL_RELEASE_R2 1   /* the notification only posts; a final-release thread settles */
typedef struct PvgDestRelease {
    uint32_t size;
    uint32_t flags;
    void (*released)(void *context);
    void *context;
} PvgDestRelease;
#ifdef QMU_DISPLAY_DESTINATION_RELEASE_V1_SIZE
G_STATIC_ASSERT(sizeof(PvgDestRelease) == QMU_DISPLAY_DESTINATION_RELEASE_V1_SIZE &&
                offsetof(PvgDestRelease, released) == offsetof(qmu_display_destination_release, released) &&
                offsetof(PvgDestRelease, context) == offsetof(qmu_display_destination_release, context));
#endif

typedef struct PvgScanout {
    pthread_mutex_t lock;
    int fd;
    uint8_t *map;
    size_t slot_size;            /* bytes per buffer, page aligned */
    unsigned nslots;
    uint32_t width, height, stride;
    uint32_t fetched_width, fetched_height; /* last scanout returned to the host */
    int front;                   /* last published buffer */
    uint32_t reserved;           /* DISP-D1: buffers a frame in flight reads back into (bit per slot) */
    int dmabuf_fd;               /* DISP-D1: udmabuf over the whole memfd (RADV import path), -1 if none */
    /* KMS-ZC-CACHE-01 R2: one udmabuf per slot of the current generation (-1: none), the dma-buf the plugin's CPU writes
     * of that slot are bracketed on (DMA_BUF_IOCTL_SYNC START|WRITE before the first byte, END|WRITE after the last, both
     * before the slot is published), so a display that is not IO-coherent reads the written bytes; sync_refused: a
     * refused or impossible bracket was reported once (the write and the publication then go ahead as before). */
    int slot_sync_fd[8];
    bool sync_refused;
    int held;                    /* buffer the host fetched last */
    int prev_held;               /* KMS-ZC-FLIP-01: the one it fetched before (zero-copy may scan it until a flip completes) */
    /* KMS-ZC-FLIP-01 no-free-buffer delivery (device loop owns all but owed_wait): the latest completed frame
     * (owed_frame, bytes in owed, owed_w x owed_h, owed_stride) or the mode's black surface (owed_mode) that found
     * every buffer shown, fetched or in flight; published as soon as one is free.  owed_wait (under lock): the
     * device loop found none and the host's next get_scanout() that frees one queues the delivery. */
    uint8_t *owed;
    size_t owed_cap;
    uint32_t owed_w, owed_h, owed_stride;
    bool owed_frame, owed_mode, owed_wait;
    /* KMS-ZC-FLIP-01 r3/r4, growth keeps QDP_F_SCANOUT_RETAIN2: a larger mode gets a NEW memfd generation (fd, map);
     * the old one (its bytes untouched) is retired and freed only when nothing refers to it any more: held or
     * prev_held of that generation, or a destination reservation made in it (r4: res_gen[i] is the generation
     * reservation bit i was made in, so a reservation pins exactly its own generation).  At most 2 + nslots old
     * generations can be referred to at once, so retired[] (8 >= 2 + PVG_SCANOUT_SLOTS, checked at build) never
     * refuses a growth.  gen numbers the current generation; held_gen / prev_held_gen the generation of held /
     * prev_held.  returning: reservations whose job was dropped; they become free on a device-loop job queued behind
     * that job's terminal release (pvg_scanout_settle_bh), never before.  gens_freed / last_freed_gen: receipts,
     * logged outside sc->lock. */
    uint32_t gen, held_gen, prev_held_gen;
    uint32_t returning;
    uint32_t res_gen[8];
    uint32_t gens_freed, last_freed_gen;
    uint64_t attach_log_count;   /* receipt lines of attached DISP-D1 destinations (rate-limited) */
    uint64_t settle_log_count;   /* receipt lines of returned destinations (rate-limited) */
    struct { uint32_t gen; int fd; uint8_t *map; size_t len; bool used; } retired[8];
    uint64_t seq;
    /* L178 OUTPUT-ON-DEMAND (qdp v8 output_wanted, under lock).  unwatched: the host said that nobody takes port 0's
     * picture: the guest's new-frame signals start no copy; output_skipped counts them.  wakes: how often somebody came
     * after nobody.  A copy remembers the value it began under (PvgFrameJob.wake, owed_wake with owed_frame, begun_wake:
     * the last copy begun), and its pixels take it to the front (front_wake; 0: a black mode surface, or a picture whose
     * begin is not known).  front_wake == wakes: the front was copied after the last "somebody": what the host waits for.
     * A failed or discarded copy changes nothing of this, so the host is still owed one. */
    bool unwatched;
    uint32_t wakes, begun_wake, owed_wake, front_wake;
    uint64_t output_skipped, output_log_count;
    /* DISP-SLEEP-HANDLER-01 R3: QMetal delivered the PGDisplay sleepHandler (mode_change 0x0) and no wake (a nonzero
     * mode_change) since; get_scanout() reads as disabled meanwhile (the reference VZ client shows no surface).  Frames
     * published meanwhile become the front but do not end it.  Written on the device loop under lock. */
    bool sleeping;
    /* D-DISPD1-FINAL-RELEASE r2 (rulings 1331Z/1335Z): QMetal's final-release notification must not block, so it only
     * sets its slot's bit in final_bits (atomic) and posts final_sem; dest[i] is slot i's pre-allocated notification
     * context (no allocation in the callback).  The final-release thread (final_thread; started after the device
     * loop, stopped before it, draining pending bits) hands the bits to the device loop's settle, which takes the
     * locks.  Lifetime: PvgState and both threads live until process exit (pvg_teardown destroys nothing); the slot
     * stays reserved, so neither the bytes nor its generation can be reused before that settle. */
    struct PvgDestRecord { struct PvgState *state; int idx; } dest[8];
    uint32_t final_bits;
    uint64_t final_posted, final_handed;   /* notifications posted / handed to the loop (atomic receipts) */
    bool final_stop;
    bool final_started;
    /* D-TEARDOWN (consultation 184735Z item 3): DISP-D1 destination calls closed around a Session destroy (reload) or
     * a QMetal device reset, which may destroy or replace the Vulkan context; device loop only (uniq-vgpu.c
     * pvg_scanout_d1_close_call). */
    bool d1_closed;
    sem_t final_sem;
    pthread_t final_thread;
} PvgScanout;

/* L118 U6b-1 (DISP-SLOT-EXPORT-01): one guest display slot's buffers (port k >= 1), exported to the host through qdp
 * v5 get_scanout_port(k) / frame_ready_port(k).  PVG_SLOT_BUFFERS memfd buffers of one size: the front (last
 * published) and the two the host fetched last (held, prev_held: QDP_F_SCANOUT_RETAIN2) leave at least one free, so a
 * completed frame always has a buffer (no owed delivery as port 0 needs).  A larger mode gets a new memfd generation;
 * an older one is freed once neither held nor prev_held is in it.  Device loop writes (frames, modes), host main loop
 * fetches (get_scanout_port), both under lock. */
#define PVG_SLOT_BUFFERS 4
typedef struct PvgSlotScanout {
    pthread_mutex_t lock;
    int fd;                      /* -1 until the slot's first mode */
    uint8_t *map;
    size_t buf_size;             /* bytes per buffer, page aligned */
    uint32_t gen, held_gen, prev_held_gen;
    int front, held, prev_held;  /* -1: none */
    uint32_t width, height, stride;   /* of the front */
    /* L177 D-SLOT-CURSOR-SPACE: the size of the last scanout get_scanout_port handed the host (0x0: none enabled), the
     * scanout the slot's cursor position is mapped into (as port 0's fetched_width/height).  Host main loop. */
    uint32_t fetched_width, fetched_height;
    bool shown;                  /* a display is connected and has a mode: the front is shown */
    bool sleeping;               /* the guest put the slot's display to sleep (mode_change_port 0x0) */
    uint64_t seq;
    struct { uint32_t gen; int fd; uint8_t *map; size_t len; bool used; } retired[3];
    /* KMS-ZC-CACHE-01 R2 (qdev-host 67e0b339), the same writer-side bracket as port 0's buffers: one udmabuf per
     * buffer of the current generation (-1: none); every CPU write of a buffer lies inside DMA_BUF_IOCTL_SYNC
     * START|WRITE .. END|WRITE, ended before the buffer is published.  Device loop only; sync_refused: reported once. */
    int sync_fd[PVG_SLOT_BUFFERS];
    bool sync_refused;
} PvgSlotScanout;

/* L118 U6b-1: one slot's output, device loop (scan has its own lock). */
typedef struct PvgSlotOut {
    struct qmu_display_target *target;   /* this port's own mode target (one per port, at its size) */
    uint32_t width, height;              /* the mode the guest set on the port (mode_change_port) */
    uint32_t render_w, render_h;         /* the mode when the frame in flight was prepared */
    struct qmu_display_target *render_target;   /* and the target it was prepared on (compared, never released) */
    bool busy;                           /* a frame is in flight */
    bool again;                          /* a signal came meanwhile: one more frame after it (merged) */
    PvgHostWork again_owner;             /* that signal's host work, for the chained frame */
    uint64_t frames, dropped, signals;
    /* L177 SLOT-FRAME-STATS (behaviour-neutral diagnostic): signals that came while a frame was in flight (merged,
     * each one, whether or not it armed `again`), frame jobs started (jobs: busy set by pvg_slot_kick), and the
     * started jobs' kick -> apply / publish decision monotonic time in us (sum, max) and the timed completions
     * (jobs_timed), written on the device loop; R2: ingress, the port's new_frame_signal callback arrivals, written
     * on the QMetal thread before the enqueue.  Relaxed atomics, read by the backend report on the host main loop;
     * R3: except the timing tuple (jobs_timed, job_us_sum, job_us_max), published and read as one under job_lock. */
    uint64_t merged, jobs, ingress;
    pthread_mutex_t job_lock;            /* R3: the timing tuple below only; nothing is called while it is held */
    uint64_t jobs_timed, job_us_sum, job_us_max;
    uint64_t log_count;
    PvgSlotScanout scan;
} PvgSlotOut;

typedef struct PvgCursor {
    pthread_mutex_t lock;
    bool defined;
    bool visible;
    int32_t x, y;                /* pointer position (fork: cursor_x/y) */
    uint32_t hot_x, hot_y, width, height;
    uint32_t *data;              /* ARGB, as the fork's QEMUCursor */
    uint64_t serial;
    uint32_t *host_copy;         /* buffer handed to get_cursor() */
    size_t host_copy_len;
} PvgCursor;

enum { PVG_IRQ_OPEN, PVG_IRQ_HELD, PVG_IRQ_DROP };

/* D-L165-UNAVAILABLE-HOST-INGRESS: the host / VMM entries pvg_ingress_refused gates (uniq-vgpu.c, its name table);
 * from PVG_INGRESS_PRESENT_TICK on, D-L165-AUTONOMOUS-WORK: the plugin's autonomous worker and timer paths */
typedef enum PvgIngress {
    PVG_INGRESS_UI_INFO,
    PVG_INGRESS_DISPLAY_ATTACH,
    PVG_INGRESS_DISPLAY_DETACH,
    PVG_INGRESS_PANEL_ATTACH,
    PVG_INGRESS_SCALER_TRANSFORM,
    PVG_INGRESS_SCALER_HELLO,
    PVG_INGRESS_INTX_RING_RD,
    PVG_INGRESS_PRESENT_TICK,     /* the present queue: the timer's tick, a merged source, a queued command */
    PVG_INGRESS_FRAME_SIGNAL,     /* a new-frame signal (port 0, a slot) and its handler job at its dispatch */
    PVG_INGRESS_RENDER,           /* the next frame a completion would start (port 0's chain, a slot's again), and a
                                   * prepared frame a render worker dequeues (D-L165-DISPATCH-ENVELOPE) */
    PVG_INGRESS_CURSOR,           /* the cursor callbacks (port 0, a slot) and their jobs at their dispatch */
    PVG_INGRESS_ENTRIES
} PvgIngress;

typedef struct PvgState {
    /* configuration (fork qdev properties) */
    uint32_t vram_size_mb;
    uint32_t display_width, display_height;
    uint32_t pci_vendor_id, pci_device_id;
    /* Firmware-phase PCI identity (fw-vendor-id/fw-device-id; both or neither).
     * While armed, config space carries these ids; the first BAR0 access after
     * a device reset switches it to pci_vendor_id/pci_device_id; a device or
     * FLR reset re-arms.  Accessed on the vfu loop thread only. */
    uint32_t fw_vendor_id, fw_device_id;
    bool fw_identity;             /* configured */
    /* guest-page-shift= (ARM64-PVG-PFN-01): the guest's page unit for every guest page number QMetal decodes:
     * 12 = 4 KiB (x86-64 guests, the default), 14 = 16 KiB (arm64 guests). */
    uint32_t guest_page_shift;
    bool fw_identity_armed;
    uint64_t fw_identity_switches;
    bool vsync_enabled;
    uint32_t debug_level;
    bool direct_scanout;
    char *spirv_cache_dir;
    char *gpu_selector;              /* B13-G1-GPU-SELECT-01: gpu= / the live Session's ",gpu=" (NULL: default) */
    char *scaler_sock;               /* D-MIRROR-PANEL-FREEZE B2: scaler-sock= (NULL: no scaler executor listener) */
    struct PvgScaler *scaler;        /* its listener (pvg-scaler.h), NULL when not open */
    /* its admission gate (uniq-vgpu.c pvg_scaler_enter / pvg_scaler_drain_begin; audit 20261219T110736Z finding 1):
     * scaler_lock guards the four below; initialised by the first pvg_scaler_open (scaler_gate_init) */
    pthread_mutex_t scaler_lock;
    pthread_cond_t scaler_cond;      /* CLOCK_MONOTONIC; scaler_inflight reached 0 */
    unsigned scaler_inflight;        /* transforms and hellos past the gate and not yet terminal */
    unsigned scaler_holds;           /* > 0: closed while a reload drains and runs */
    bool scaler_stopping;            /* closed for good: teardown */
    bool scaler_gate_init;
    bool log_to_host;
    bool exit_on_disconnect;
    /* display-modes=follow (default): a UI size request (qdp v3 ui_info)
     * replaces the mode list by that one size; fixed: requests are refused */
    bool display_modes_follow;
    /* display-ppi=: the display's density (pixels per inch, >= 1); 0 = not
     * given, QMetal's default physical size (D-ARM64-DISPLAY-PHYSICAL-SIZE) */
    uint32_t display_ppi;
    /* DISPLAY-RATES-01 (pvg-display-size.h): display-hz= (0 = not given), and with display-ppi the --kms panel's own
     * list as last accepted, from which any timing takes its rate (panel_nrates 0 = no panel; host main loop only) */
    double display_hz;
    uint32_t panel_nrates;
    qdp_display_mode panel_rates[QDP_DISPLAY_MODES_MAX];

    /* last accepted UI size request, as asked: refresh_mhz 0 = the display's rate (host main loop only) */
    bool ui_info_accepted;
    qdp_ui_info ui_info_last;
    /* L130 PANEL-MODES-01: panel-modes=on (default) | off.  The host's description of the primary display's monitor
     * (qdp v5 display_attach on port 0: the --kms panel), as last installed (host main loop only): port 0's list and
     * settings; while panel_have, a UI size request is not followed and a re-created Session gets this list. */
    bool panel_modes;
    bool panel_have;
    uint32_t panel_count;
    qmu_display_mode panel_list[QMU_DISPLAY_MODE_LIST_MAX];
    qmu_display_settings panel_settings;

    /* L118 U6a display-ports=N (1..16, default 1): the device's display port count; ports 1..N-1 are slots whose
     * client display the host connects and disconnects (qdp v5).  The plugin is each slot's client: what it last
     * attached (host main loop only) is applied again to every new Session (realize starts each slot empty; a
     * reload re-attaches or detaches, as setNub: hands the client's list to a new Nub). */
    uint32_t display_ports;
    struct PvgDisplaySlot {
        bool attached;
        uint32_t nmodes;
        qmu_display_mode modes[QDP_DISPLAY_MODES_MAX];
        qmu_display_descriptor desc;
    } slots[16];
    /* D-L165-SLOT-REATTACH (coordinator ruling 2026-12-20, S1): the host's last slot request made while the device was
     * unavailable but recoverable (uniq-vgpu.c pvg_slot_keep_wanted), kept, not refused, for the reload that recovers
     * it: its slot replay (pvg_slots_apply) applies it there as a normal attach / detach, then, at that reload's
     * successful terminal (pvg_slots_kept_settle), slots[k] follows as after one; a reload that ends unavailable leaves
     * it kept.  slot_kept_valid[k]: a request is kept for slot k (the last request wins); slot_kept[k].attached true
     * is an attach of that display, false a detach.  The same thread rule as slots[]: the host main loop, where
     * qdev-host runs the display verbs and the reload too (reload_run, directly or from reload_job_stopped).  No
     * Session call and no change of the slot's output while kept. */
    struct PvgDisplaySlot slot_kept[16];
    bool slot_kept_valid[16];
    /* D-L165-SLOT-REATTACH r2 (audit REWORK 20261220T030727Z): what the current Session's slot replay did with
     * slot k's kept request (PVG_SLOT_KEPT_*: none, detached, attached, refused; slot_kept_status[k] the refusal's
     * status, slot_kept_injected[k] a test-injected one).  The replay changes neither slot_kept[] nor slots[]: the
     * outcome is settled (the request consumed, slots[k] following it, its terminal line) only at a successful
     * reload terminal (pvg_slots_kept_settle), and dropped, the request still kept, when the reload ends unavailable.
     * Reset at every replay.  The same thread rule as slots[]. */
    uint8_t slot_kept_outcome[16];
    int32_t slot_kept_status[16];
    bool slot_kept_injected[16];
    /* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: slot_kept_detach_first[k]: the kept attach replaced a kept detach of the
     * accepted display (directly, or through a kept attach that had it), so the same requests served at once leave the
     * slot empty when the attach is refused: the replay then attaches no fall-back, and the served terminal empties
     * slots[k].  slot_kept_result[k] (PVG_SLOT_RESULT_*): the outcome of slot k's last kept attach as the host reads it
     * (backend report slot<k>_kept=): pending while kept, attached or refused once a served terminal settled it, none
     * after a request the plugin accepts on that slot.  The same thread rule as slots[]. */
    bool slot_kept_detach_first[16];
    uint8_t slot_kept_result[16];
    /* L118 U6b-1: the slots' frames are exported (per-port callbacks registered at the Session's creation: the
     * backend has qmu_vk_prepare_owned_display_frame_port and the host frame_ready_port); slot_out[k], k >= 1 */
    bool slot_frames;
    PvgSlotOut slot_out[16];

    vfu_ctx_t *vfu;
    const qdp_host_ops *host_ops;
    /* qdp v2: host services only between setup() returning and teardown() */
    int host_open;                /* atomic */

    /* QMetal */
    qmu_session *qmu_dev;
    uint8_t *vram;
    uint64_t vram_size;
    AgfxEeeeProviderState *eeee_provider_state;
    AgfxEeeeNativeContext *eeee_native_context;
    AgfxOrdinaryPhysicalContext *ordinary_physical_context;
    const struct qmu_private_ordinary_physical_capture_v2 *ordinary_physical_peer;
    void *ordinary_physical_receipt;
    AgfxEeeeNativeContext *ordinary_task_memory_context;
    const struct qmu_private_ordinary_task_memory_v1 *ordinary_task_memory_peer;
    void *ordinary_task_memory_receipt;
    uint32_t ordinary_task_memory_install_result;
    const struct qmu_private_mapped_transport_v1 *mapped_transport_peer;
    bool mapped_transport_installed;
    const struct qmu_private_guest_ram_region_v1 *guest_ram_region_peer;
    bool guest_ram_region_installed;
    /* B13-G1/G4: the loaded instance's physical-GPU table (NULL: absent), and the selector a reload's new Session is
     * created on (",gpu=SEL"; NULL: the live Session's gpu_selector), set only inside the reload body */
    const struct qmu_private_physical_gpu_v1 *physical_gpu_peer;
    const char *reload_gpu_selector;

    PvgMemory mem;

    /* IRQ (fork: qemu_raise_irq + BH + msi_notify) */
    pthread_mutex_t irq_lock;
    int irq_gate;
    bool irq_pending;
    uint64_t irq_count;
    uint64_t irq_dropped;
    /* D-ARM64-INTX: irq= msi (default: MSI capability only), intx (INTx pin only) or auto (both; MSI once the
     * guest enables it).  irq_line (pvg-intx.h) is under irq_lock. */
    int irq_mode;
    PvgIrqLine irq_line;
    /* D-INTX-EXTERNAL-LEVEL-OVERWRITE B: the timed re-drive worker (irq= intx|auto only), waits on redrive_cond under
     * irq_lock; it ends once the gate is PVG_IRQ_DROP (teardown, lost client) */
    pthread_cond_t redrive_cond;
    pthread_t redrive_thread;
    bool redrive_started;

    /* device loop: the fork's main-loop BH plane */
    pthread_t loop_thread;
    pthread_mutex_t loop_lock;
    pthread_cond_t loop_cond;
    PvgJob *loop_head, *loop_tail;
    bool loop_stop;
    bool loop_started;

    /* render pool (fork: render_pool ThreadPool) */
#define PVG_RENDER_THREADS 2
    pthread_t render_threads[PVG_RENDER_THREADS];
    pthread_mutex_t render_lock;
    pthread_cond_t render_cond;
    PvgRenderJob *render_head, *render_tail;
    bool render_stop;
    bool render_started;

    /* bootstrap present queue (fork: agfx-present, PGEFIPresentQueue) */
    pthread_t present_thread;
    pthread_mutex_t present_lock;
    pthread_cond_t present_cond;
    bool present_worker_stop;
    bool present_roots_stopped;
    bool present_started;
    PvgPresentCommand *present_cmd_head, *present_cmd_tail;
    bool present_timer_active;
    int64_t present_next_fire_us;
    bool present_source_pending;
    PvgHostWork present_source_owner;
    int iosfc_bootstrap_active;

    /* logging (fork: agfx-log) */
    pthread_t log_thread;
    pthread_mutex_t log_lock;
    pthread_cond_t log_cond;
    PvgLogEntry *log_head, *log_tail;
    uint32_t log_depth;
    uint64_t log_dropped;          /* below WARN, refused at AGFX_LOG_QUEUE_LIMIT */
    uint64_t log_dropped_severe;   /* WARN/ERROR, refused at AGFX_LOG_QUEUE_HARD_LIMIT (reported as [ERROR]) */
    bool log_stop;
    bool log_started;

    /* display state, device loop only (fork: BQL) */
    struct qmu_display_target *display_target;
    uint32_t fb_width, fb_height, fb_stride;
    uint32_t rendering_frame_width, rendering_frame_height;
    uint32_t fb_iosurface_pixel_format;
    uint64_t fb_protection_requirements;
    bool display_published;
    int pending_frames;           /* atomic */
    PvgHostWork deferred_frame_owner;
    uint64_t frame_count;
    uint64_t present_count;
    uint64_t frame_completed_log_count;
    uint64_t new_frame_handler_log_count;
    uint64_t new_frame_signal_log_count;
    uint64_t display_completion_count;   /* QMetal display completions scheduled (atomic: any client thread) */
    uint64_t render_worker_log_count;
    uint64_t bootstrap_present_log_count;
    PvgScanout scan;
    PvgCursor cursor;
    uint32_t cursor_display_id;
    int cursor_show;              /* atomic */
    /* L152 DISP-SLOT-CURSOR-01: each slot's cursor plane, slot_cursor[k] for k >= 1 ([0] unused: port 0 is `cursor`),
     * served with qdp v6 get_cursor_port(k).  slot_cursors: QMetal's per-port cursor callbacks are registered (the
     * slots' frames are exported and the host has cursor_changed_port); fixed at the Session's creation */
    bool slot_cursors;
    PvgCursor slot_cursor[16];
    int slot_cursor_show[16];          /* atomic, as cursor_show */
    uint64_t slot_cursor_moves[16];    /* device loop: cursor_move events per slot (counted, logged sparsely) */

    /* lifecycle */
    bool exiting;
    /* D-L165-SLOT-REATTACH: pvg_quit_stop (teardown, a lost client connection) has begun, with or without a Session
     * (exiting needs one); never cleared */
    bool quit_stop_begun;
    bool stop_phase_done;
    bool retired;                 /* after the stop phase: no more MMIO */
    /* D-QDEV-RESET-FAILED-REARM, D-L165-RELOAD-PARTIAL-SESSION: the device does not serve the guest (no MMIO, a guest
     * reset refused without reaching a Session, the firmware identity not re-armed) after a guest-visible reset the
     * Session could not serve (unavailable_reason "reset_failed") or a reload exit other than its two successful
     * terminals ("reload_failed", pvg_reload_unavailable).  Set by pvg_device_unavailable; cleared only at a
     * reload's successful-successor terminal ("RELOAD #n OK" or "ROLLBACK OK", pvg_successor_available), never at a
     * Session's creation, whose setup can still fail; __atomic loads and stores (the reason: a static token) */
    bool device_unavailable;
    const char *unavailable_reason;
    /* D-L165-UNAVAILABLE-HOST-INGRESS: the host / VMM entries refused while the device is unavailable, per entry
     * (PvgIngress, uniq-vgpu.c pvg_ingress_refused: the rate limit of their line); zeroed when it serves again */
    uint64_t ingress_refusals[PVG_INGRESS_ENTRIES];
    bool realized;

    /* warm-swap VARIABLE backing (qdp.h v3 / pvg_backing.h, L-WARMSWAP-2).
     * The FROZEN envelope is the PVG MMIO/FIFO register contract; only the
     * advertised backend identity behind it is swapped under quiesce. */
    pthread_mutex_t backing_lock;
    void  *backing_h;             /* dlopen handle of the active backing .so (NULL = builtin A) */
    char   backing_tag[32];       /* current backing tag, for logging + device-abi               */
    char   backend_version[64];   /* advertised backend identity (the guest ioreg-triplet value) */

    /* in-process REAL-renderer reload (L-WARMSWAP-INPROC-RELOAD): destroy the
     * live Session, dlmopen a new co-resident libmlapi build, re-create the
     * Session from the parked state.  All under backing_lock. */
    struct pvg_qmu_vt qvt_storage; /* storage the global pvg_qvt points at          */
    void  *qmu_ns;                 /* current reload instance handle (NULL = base)   */
    void  *qmu_retired_ns;         /* destroyed + retired copy, unloaded once the next
                                    * instance's vtable is live (NULL = none pending) */
    long    qmu_lmid;              /* its link-map namespace id                      */
    char   *qmu_path;             /* path the active instance was loaded from (g_strdup) */
    bool    report_path_warned;    /* D-L165-PATH-QUOTE: the backend report's path= was "?" because the encoded
                                    * file name exceeded its bound; WARN logged once (under backing_lock) */
    char    last_reload_error[512]; /* why the last reload was refused before any teardown
                                    * (dlopen / entry-point reason; "" after a good one) */
    uint64_t reload_count;         /* successful in-process reloads so far           */
    uint64_t handshake_generation; /* bumped on every reload device-reset: the host- *
                                    * side stand-in for the guest kext's Handshake-  *
                                    * Generation re-handshake (live gate d measures  *
                                    * the real guest bump).                          */
    char   backend_banner[192];    /* last "[qmetal] libmlapi built ... git=.. marker=.." seen */
    uint64_t qmu_error_count;      /* QMU [ERROR] log lines (health gate)            */
    uint64_t qmu_gpu_restart_count;/* QMetal gpuRestart/GPU-hang log lines (health)  */
} PvgState;

/* ------------------------------------------------------------ logging */
void pvg_log(PvgState *s, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
void pvg_log_direct(PvgState *s, const char *text);

/* ------------------------------------------- in-process real-renderer reload */
/* Destroy the live Session, load `new_path` as a co-resident libmlapi via
 * dlmopen(LM_ID_NEWLM), re-bind the backend vtable to it and re-create the
 * Session from the parked PvgState.  reset != 0 arms the firmware identity and
 * bumps handshake_generation (the in-place device-reset re-handshake).  The
 * caller (qdev-host) has already quiesced the device (memory write-lock held,
 * IRQ held) and resumes after.  Returns 0 or -errno; on any failure the prior
 * instance is left torn down and the Session NULL (the caller rolls back by
 * reloading the previous path).  Not thread-safe against MMIO: quiesced only. */
int pvg_backend_reload(PvgState *s, const char *new_path, int reset);

/* ------------------------------------------------------------ pvg-memory.c */
void pvg_memory_init(PvgMemory *m);
void pvg_memory_dma_register(PvgState *s, const qdp_dma_region *r);
void pvg_memory_dma_unregister(PvgState *s, const qdp_dma_region *r);
void pvg_memory_quiesce(PvgState *s);
void pvg_memory_resume(PvgState *s);
void pvg_memory_reopen_after_lost_conn(PvgState *s);

/* table read section (the fork's RCU read section); nests per thread */
void pvg_memory_read_enter(PvgState *s);
void pvg_memory_read_leave(PvgState *s);
/* inside a read section: the region covering gpa, or NULL */
PvgRegion *pvg_memory_lookup_locked(PvgState *s, uint64_t gpa);
/* region of a live mapping (registered or still pinned); NULL if none */
PvgRegion *pvg_memory_region_from_host(PvgState *s, const void *hva,
                                       uint64_t *offset);
void pvg_region_ref(PvgState *s, PvgRegion *r);
void pvg_region_unref(PvgState *s, PvgRegion *r);
void pvg_memory_refuse(PvgState *s, const char *what, uint64_t gpa, uint64_t size,
                       const char *why);

/* QMetal memory callbacks */
void *pvg_map_gpa(void *ctx, uint64_t gpa, size_t size, int writable);
void pvg_unmap_gpa(void *ctx, void *hva, size_t size, int dirty);
int pvg_mark_mapped_memory_dirty(void *ctx, void *hva, size_t size);
int pvg_read_memory(void *ctx, uint64_t gpa, void *buf, size_t size);
int pvg_read_ram_memory(void *ctx, uint64_t gpa, void *buf, size_t size);
int pvg_write_memory(void *ctx, uint64_t gpa, const void *buf, size_t size);
void *pvg_iosfc_map_memory(void *ctx, uint64_t gpa, uint64_t len, int read_only);
int pvg_iosfc_unmap_memory(void *ctx, void *hva, uint64_t len);
uint64_t pvg_topology_sequence(void *ctx);
void *pvg_map_retained(void *ctx, uint64_t gpa, size_t size, int writable,
                       uint64_t *sequence);
/* qmu_guest_ram_region_v1.h: bounds of the mappable region holding gpa; no pin, no log */
int pvg_guest_ram_region(void *ctx, uint64_t gpa, uint64_t *base, uint64_t *length);

/* ------------------------------------------------------------ pvg-process-vm.c */
AgfxEeeeProviderState *agfx_eeee_provider_state_create(void);
bool agfx_eeee_provider_state_destroy(AgfxEeeeProviderState *state);
void agfx_eeee_provider_fill_callbacks(qmu_extended_callbacks *callbacks);

AgfxEeeeNativeContext *agfx_eeee_native_context_create(PvgState *s);
bool agfx_eeee_native_context_acquire(AgfxEeeeNativeContext *context,
                                      qmu_extended_callbacks *callbacks);
void agfx_eeee_native_context_release(void *context);
void agfx_eeee_native_context_stop_acquiring(AgfxEeeeNativeContext *context);
bool agfx_eeee_native_context_retire(AgfxEeeeNativeContext *context);

AgfxOrdinaryPhysicalContext *agfx_ordinary_physical_context_create(PvgState *s);
bool agfx_ordinary_physical_context_acquire(AgfxOrdinaryPhysicalContext *context,
    struct qmu_ordinary_physical_handoff_v2 *handoff);
bool agfx_ordinary_physical_context_stop(void *context);
void agfx_ordinary_physical_context_release(void *context);
void agfx_ordinary_physical_context_retire(AgfxOrdinaryPhysicalContext *context);
uint32_t agfx_ordinary_physical_compare(const void *, const void *, uint64_t,
    uint64_t, const void *, uint64_t, uint64_t);

#endif /* UNIQ_VGPU_H */
