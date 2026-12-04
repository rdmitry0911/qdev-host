/*
 * qdp.h - qdev-host plugin ABI, versions 1 to 5
 *
 * A plugin implements one PCI device for a stock QEMU through vfio-user.
 * The host owns the libvfio-user context, the socket, the main loop and the
 * optional display export (org.qemu.Display1 compatible, used by QSM Direct).
 * The plugin configures the device on the context in setup() and serves
 * region accesses through the callbacks it registers there.
 *
 * ABI rules: this header only; the plugin links against libvfio-user and
 * nothing of the host. New fields are appended; abi_version bumps on
 * incompatible changes. The host loads plugins of every version it knows
 * (1 to 5) and touches only the fields of the plugin's version.
 *
 * Version 2 (GPU plugins) adds:
 *  - guest RAM regions with their backing fd and file offset (dma_register /
 *    dma_unregister), so a plugin can mmap them itself or build dma-bufs
 *    (udmabuf) over guest memory;
 *  - a synchronous quiesce request before the guest memory map changes;
 *  - host services usable from the plugin's own threads (qdp_host_ops):
 *    IRQ trigger, frame-ready notification, cursor change, log;
 *  - plugin-driven damage (no shadow comparison) and a cursor plane.
 *
 * Version 3 adds an optional ui_info() operation: the display size a UI asks
 * for (window resized, fullscreen entered or left), from Display1 SetUIInfo
 * or the control socket. A v2 plugin is loaded and served as before.
 *
 * Version 4 adds reload() and backend_report() (in-process backend reload).
 *
 * Version 5 adds control(): a generic command line for the plugin with an
 * asynchronous reply (UD-1 L9c), from the control socket verb
 * "core [--vm-stopped|--vm-paused] [--quiesced] LINE". The host parses no
 * verb of LINE.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef QDP_H
#define QDP_H

#include <stdbool.h>
#include <stdint.h>
#include "libvfio-user.h"

#define QDP_ABI_VERSION 5
#define QDP_ABI_VERSION_MIN 1

/* Optional paired plugin lifecycle symbols. The host resolves both from the
 * plugin itself and sets the capability only when it will call both. These do
 * not change any qdp_device_ops or qdp_host_ops layout. */
#define QDP_HOST_LIFECYCLE_HOOKS 1u
#define QDP_SETUP_COMPLETE_SYMBOL "qdp_setup_complete_v1"
#define QDP_PREPARE_TEARDOWN_SYMBOL "qdp_prepare_teardown_v1"
typedef void (*qdp_setup_complete_fn)(void *priv);
typedef int (*qdp_prepare_teardown_fn)(void *priv);

/* v4 reload() flags */
#define QDP_RELOAD_RESET 1u    /* trigger the in-place device-reset re-handshake */

/* Optional per-request reload outcome v1. A refusal before handover has
 * attempted=0 and no outcome; an attempted operation has exactly one of the
 * three outcomes below. State loss/reset is a separate detail, not evidence
 * that the old state was restored. The producer must fill size, version and
 * the caller's nonzero request_id on every reply. */
#define QDP_RELOAD_OUTCOME_VERSION 1u
#define QDP_RELOAD_OUTCOME_SYMBOL "qdp_reload_request_v1"
#define QDP_RELOAD_QUARANTINE_SYMBOL "qdp_reload_quarantine_v1"
#define QDP_RELOAD_RELOADED   1u
#define QDP_RELOAD_ROLLED_BACK 2u
#define QDP_RELOAD_DOWN       3u
#define QDP_RELOAD_DETAIL_LOST           (1u << 0)
#define QDP_RELOAD_DETAIL_RESET          (1u << 1)
#define QDP_RELOAD_DETAIL_PROTOCOL_ERROR (1u << 2)
typedef struct qdp_reload_outcome_v1 {
    uint32_t size;
    uint32_t version;
    uint64_t request_id;
    uint32_t attempted;
    uint32_t outcome;   /* one of QDP_RELOAD_* above only when attempted=1 */
    uint32_t details;
    uint32_t reserved;
} qdp_reload_outcome_v1;

static inline bool qdp_reload_outcome_v1_valid(const qdp_reload_outcome_v1 *r, uint64_t request_id)
{
    const uint32_t known = QDP_RELOAD_DETAIL_LOST | QDP_RELOAD_DETAIL_RESET | QDP_RELOAD_DETAIL_PROTOCOL_ERROR;

    if (!r || r->size < sizeof(*r) || r->version != QDP_RELOAD_OUTCOME_VERSION || !request_id ||
        r->request_id != request_id || r->attempted > 1 || r->reserved || (r->details & ~known)) return false;
    if (!r->attempted) return r->outcome == 0 && !(r->details & (QDP_RELOAD_DETAIL_LOST | QDP_RELOAD_DETAIL_PROTOCOL_ERROR));
    if (r->outcome < QDP_RELOAD_RELOADED || r->outcome > QDP_RELOAD_DOWN) return false;
    return !(r->details & QDP_RELOAD_DETAIL_PROTOCOL_ERROR) || r->outcome == QDP_RELOAD_DOWN;
}

static inline const char *qdp_reload_outcome_name(uint32_t outcome)
{
    switch (outcome) {
    case QDP_RELOAD_RELOADED: return "RELOADED";
    case QDP_RELOAD_ROLLED_BACK: return "ROLLED_BACK";
    case QDP_RELOAD_DOWN: return "DOWN";
    default: return "";
    }
}

/* An optional symbol in the plugin's own image. It runs in the same quiesce
 * bracket as v4 reload and returns its status; the disposition is in result. */
typedef int (*qdp_reload_outcome_v1_fn)(void *priv, const char *path, uint32_t flags, uint64_t request_id,
                                        qdp_reload_outcome_v1 *result);

/* A host requires this same-image companion before using the outcome
 * channel. On a bad plugin result it gates further device operations and
 * preserves the quiesce owner, producer-reachable state and exit ownership;
 * it must not roll back or retire an unproven device. */
typedef int (*qdp_reload_quarantine_v1_fn)(void *priv, uint64_t request_id);

/* v5 control() flags: the host state the command runs in */
#define QDP_CONTROL_QUIESCED   1u  /* the host quiesced the device around the call (core --quiesced) */
#define QDP_CONTROL_VM_STOPPED 2u  /* the guest's vCPUs are stopped (core --vm-stopped/--vm-paused), or no
                                      vfio-user client is attached */
#define QDP_CONTROL_ATTACHED   4u  /* a vfio-user client (guest) is attached */
/* the longest reply text the host passes on (bytes, without the "ok "/"err " prefix, NUL included) */
#define QDP_CONTROL_REPLY_MAX  4096u

/* Current scanout of a display plugin. fd is a memfd/shm fd the host may dup
 * and pass to display listeners (ScanoutMap); the plugin keeps it open. */
typedef struct qdp_scanout {
    bool     enabled;
    int      fd;
    uint32_t offset;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t pixman_format;      /* e.g. 0x20020888 = PIXMAN_x8r8g8b8 */
} qdp_scanout;

/* ---------------------------------------------------------------- ABI v2 */

/* One guest RAM region as mapped by the vfio-user client (DMA_MAP).
 * iova equals the guest-physical address when the VM has no vIOMMU.
 * vaddr is the host's own mapping of [iova, iova + len), NULL when the region
 * has no fd (message-based DMA: the plugin must not use such a region from its
 * threads). fd stays owned by the host and is valid until dma_unregister of
 * this region returns; a plugin that needs it longer dup()s it. A region
 * without an fd arrives with fd == -1 and vaddr == NULL. Regions backed
 * by the same file may carry the same fd (descriptors are de-duplicated), so
 * do not key anything by fd alone. vaddr may also be NULL with fd >= 0 if the
 * client asked for file I/O access (QEMU does not). fd_offset is the file
 * offset that corresponds to iova. */
typedef struct qdp_dma_region {
    uint64_t iova;
    uint64_t len;
    void    *vaddr;
    int      fd;
    uint64_t fd_offset;
    uint32_t prot;               /* PROT_READ | PROT_WRITE */
} qdp_dma_region;

/* A new frame is in the scanout returned by get_scanout(). seq increases by
 * one per presented frame; a rectangle with w == 0 means the whole scanout. */
typedef struct qdp_frame_info {
    uint64_t seq;
    uint32_t x, y, w, h;
} qdp_frame_info;

/* Cursor plane. pixels: width*height premultiplied ARGB8888 (host byte order),
 * valid until the next get_cursor() call; serial changes when the image
 * changes, so the host can skip unchanged images. x, y: position of the
 * image's top-left corner in scanout pixels, i.e. the pointer position minus
 * the hotspot (the host reports x + hot_x, y + hot_y as the pointer).
 * A new serial with pixels == NULL (or with a size the host does not take;
 * qdev-host drops images above 1024x1024) means the cursor has no image: the
 * host presents nothing - a KMS cursor plane is cleared and a software cursor
 * composites nothing - until a later serial brings pixels.  visible, x and y
 * keep their meaning and apply to that next image (KMS-CURSOR R7, C7). */
typedef struct qdp_cursor {
    bool            visible;
    int32_t         x, y;
    uint32_t        hot_x, hot_y;
    uint32_t        width, height;
    const uint32_t *pixels;
    uint64_t        serial;
} qdp_cursor;

/* Services the host provides to a v2 plugin. Unless noted, every function may
 * be called from any thread of the plugin, at any time between setup()
 * returning and teardown() being called. */
typedef struct qdp_host_ops {
    uint32_t size;               /* sizeof(qdp_host_ops) */
    void    *host;               /* first argument of every call */

    /* Raise MSI/MSI-X vector (or INTx when subindex == 0 and no MSI) of the
     * device. Returns 0, or -errno (e.g. -EINVAL when the guest has not
     * enabled the interrupt; the event is then dropped, as on real PCI).
     * It takes only a lock internal to libvfio-user that the host never holds
     * while it calls into the plugin (quiesce, resume, reset, dma_register,
     * dma_unregister, region and IRQ-state callbacks), and never waits for the
     * main loop: a plugin may hold its own mutex across irq_trigger() and take
     * that mutex in any of those callbacks. */
    int  (*irq_trigger)(void *host, uint32_t subindex);

    /* The plugin has presented a new frame (QDP_F_PLUGIN_DAMAGE plugins). */
    void (*frame_ready)(void *host, const qdp_frame_info *frame);

    /* The cursor changed (shape, visibility or position); the host calls
     * get_cursor() from its main loop soon after. */
    void (*cursor_changed)(void *host);

    /* Log through the host (stderr, with the host's prefix and verbosity).
     * level: 0 error, 1 warning, 2 info, 3 debug. Each call is one line
     * "qdev-host: <name>: [error: |warning: |debug: ]<text>"; level 3 only
     * with -v. A plugin may also write to stderr itself: the host neither
     * captures nor rewrites fd 2, so the plugin's own lines pass through
     * unchanged. */
    void (*log)(void *host, int level, const char *fmt, ...)
        __attribute__((format(printf, 3, 4)));
} qdp_host_ops;

/* ---------------------------------------------------------------- ABI v3 */

/* A display size request from a UI: the size in pixels the UI would show
 * 1:1 (device pixels, after the UI's own scale factor) and, when known, the
 * physical size it stands for. The plugin decides what the guest is offered
 * (it may offer exactly this size, ignore it, or refuse it); the size of the
 * scanout changes only when the guest presents at a new size. */
typedef struct qdp_ui_info {
    uint32_t size;               /* sizeof(qdp_ui_info) of the host */
    uint32_t width, height;      /* pixels */
    uint16_t width_mm, height_mm;/* physical size; 0 = unknown (plugin policy) */
    uint32_t refresh_mhz;        /* refresh in millihertz; 0 = plugin default */
    uint32_t flags;              /* none defined yet: 0 */
} qdp_ui_info;

/* ui_info() result: the request equals the last one accepted, nothing to do. */
#define QDP_UI_INFO_UNCHANGED 1

/* Plugin flags (qdp_device_ops.flags, v2). */
#define QDP_F_PLUGIN_DAMAGE  (1u << 0)   /* frames are announced with frame_ready();
                                            the host does not poll/compare */

/* v2: returned by reset(VFU_RESET_LOST_CONN) when the device cannot serve
 * another client. The host then calls teardown() (not resume()) and exits
 * with status 0 instead of waiting for the next client. */
#define QDP_RESET_EXIT 1

/* What the host knows that a plugin may want: the EDID of the physical
 * display attached through the KMS sink (NULL without one). v2 appends the
 * host services. */
typedef struct qdp_host_env {
    uint32_t        size;          /* sizeof(qdp_host_env) of the host */
    const uint8_t  *edid;
    uint32_t        edid_len;
    /* v2 */
    const qdp_host_ops *host_ops;  /* never NULL for a v2 plugin */
    /* Optional, present only when size covers it. If HOOKS is set the host
     * calls setup_complete after setup returns, and prepare_teardown before
     * any host resource destruction or teardown; a nonzero prepare result
     * requires immediate failure exit without resource destruction. */
    uint32_t host_lifecycle_caps;
} qdp_host_env;

/* ---------------------------------------------------------------- ABI v5 */

/* The reply channel of one control() call.  fn(host, status, text): status 0
 * is success ("ok <text>"), < 0 a failure (-errno; "err <text>", or the errno
 * text when text is empty or NULL).  text is one line; the host turns
 * newlines into spaces and cuts it at QDP_CONTROL_REPLY_MAX - 1 bytes. */
typedef struct qdp_control_reply {
    uint32_t size;               /* sizeof(qdp_control_reply) of the host */
    void    *host;               /* first argument of fn */
    void   (*fn)(void *host, int status, const char *text);
} qdp_control_reply;

/* Extended host-owned channel. The original by-value reply layout stays
 * frozen: cast only when base.size covers this whole extension and version
 * is supported. Outcome replies use fn_outcome in place of base.fn. */
typedef struct qdp_control_reply_outcome_v1 {
    qdp_control_reply base;
    uint32_t version;
    uint64_t request_id;
    void (*fn_outcome)(void *host, int status, const char *text, const qdp_reload_outcome_v1 *result);
} qdp_control_reply_outcome_v1;

typedef struct qdp_device_ops {
    uint32_t    abi_version;     /* QDP_ABI_VERSION the plugin was built for */
    const char *name;            /* "tb-vga" */
    const char *version;         /* plugin's own version string */

    /* Configure PCI identity, capabilities, regions, IRQs, DMA on ctx.
     * Called before vfu_realize_ctx(). args: plugin-specific option string
     * (may be NULL), env: host environment (never NULL). Returns 0 or -errno.
     * *priv is handed back to all ops. A v2 plugin must not call
     * vfu_setup_device_dma() or vfu_setup_device_quiesce_cb(): the host owns
     * them and forwards the events below. v2: right after setup() returns
     * the host calls get_scanout() once, on the main loop and before it serves
     * the client, to pick up the initial scanout. */
    int  (*setup)(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv);
    /* The last call into the plugin (on SIGTERM/SIGINT or after
     * QDP_RESET_EXIT); no host service may be called after it starts. The
     * host never dlclose()s a plugin, and after the teardown of a v2 plugin it
     * leaves with _exit() (stdio flushed): threads the plugin could not join
     * keep running until the process ends and do not race library
     * destructors. */
    void (*teardown)(void *priv);

    /* Device reset requested by the client (or connection lost). Returns 0
     * or -errno. v2 with a quiesce op: reset() runs quiesced. On a lost
     * connection the order is quiesce(), reset(VFU_RESET_LOST_CONN) while
     * the guest RAM regions are still mapped, dma_unregister() of every
     * region, the IRQ eventfds are closed, then resume() and the host waits
     * for the next client; reset(LOST_CONN) may return QDP_RESET_EXIT. */
    int  (*reset)(void *priv, vfu_reset_type_t type);

    /* Optional: called from the host main loop every tick_ms (0 = never). */
    uint32_t tick_ms;
    void (*tick)(void *priv);

    /* Optional display: fill *out with the current scanout. Return false if
     * the plugin has no display. Without QDP_F_PLUGIN_DAMAGE the host polls
     * this and detects damage by comparing the framebuffer contents; with it
     * the host calls it once after setup() and after each batch of
     * frame_ready() calls. Always on the host main loop.
     * Scanout custody: the host reads only the buffer of its latest
     * get_scanout() result, and all its reads (inline Display1 Scanout/Update,
     * PPM dumps and screendumps, the KMS copy path) happen on the main loop,
     * so when it calls get_scanout() again it is done with the previous buffer
     * (a different buffer is unmapped before that call returns to the main
     * loop). Not covered: a Display1 listener that took the memfd with
     * ScanoutMap reads it on its own, asynchronously, until the next
     * ScanoutMap, and the zero-copy KMS sink scans the memfd out until it
     * switches to the new buffer; a plugin that reuses an older buffer may
     * show torn frames there. */
    bool (*get_scanout)(void *priv, qdp_scanout *out);

    /* ------------------------------------------------------------ v2 */
    uint32_t flags;              /* QDP_F_* */

    /* Guest memory map changes, called on the host main loop, in client
     * order. Before any unregister (and before a register that replaces a
     * range) the host calls quiesce(): the plugin must stop every access to
     * guest memory and every irq_trigger() and return 0 once it has (it may
     * block for that), or -errno to refuse (the host then fails the client
     * request). resume() follows the map change. All four are optional.
     * The host may quiesce more often than that: with libvfio-user it asks
     * before every DMA_MAP and DMA_UNMAP, before a device reset or FLR and
     * before dropping a lost client, so dma_register() and reset() also run
     * between quiesce() and resume(). */
    int  (*quiesce)(void *priv);
    void (*resume)(void *priv);
    void (*dma_register)(void *priv, const qdp_dma_region *region);
    void (*dma_unregister)(void *priv, const qdp_dma_region *region);

    /* Optional cursor plane (host main loop). Return false without one. */
    bool (*get_cursor)(void *priv, qdp_cursor *out);

    /* ------------------------------------------------------------ v3 */
    /* Optional: a UI asks for a display size (host main loop; the host calls
     * it only for abi_version >= 3). Returns 0 when the request was accepted
     * (handed to the device; the guest may follow later),
     * QDP_UI_INFO_UNCHANGED when it equals the last accepted one, or -errno:
     * -EINVAL out of the plugin's bounds, -ENOTSUP the plugin's policy does
     * not follow UI sizes, -ENODEV the device is stopped. */
    int  (*ui_info)(void *priv, const qdp_ui_info *info);

    /* ------------------------------------------------------------ v3 (warm-swap)
     * Warm-swap of the plugin's VARIABLE backing under a live, un-rebooted
     * guest (the "fixed resident kext / variable host backend" model). The
     * guest-visible ENVELOPE -- message framing, virtqueue layout, the
     * handshake and the capability-negotiation MECHANISM -- is frozen; only
     * the backing behind it changes. Both optional; the host reads them only
     * when abi_version >= 3. */

    /* Report the FROZEN envelope/transport version string (NOT the feature
     * command set). An updater compares this across a bundle swap: an equal
     * envelope means a warm swap is safe even if the new backing ADDS
     * commands/capabilities; a changed envelope means the guest must reboot. */
    const char *(*abi_tag)(void *priv);

    /* Swap the VARIABLE backing in process (dlopen a new backing .so/bundle,
     * or a built-in tag). Runs quiesced if the plugin has a quiesce op. `arg`
     * is plugin-specific (a path or a tag). Returns 0 or -errno. The device's
     * envelope state (queues, PCI config) is left intact: the guest picks up
     * the new backing on its next capability re-negotiation, which a device
     * reset (FLR / virtio reset / hot-replug) triggers. */
    int (*swap)(void *priv, const char *arg);

    /* ------------------------------------------------------------ v4
     * In-process REAL-backend reload (the host reads these only when
     * abi_version >= 4).  Unlike v3 swap -- which only repoints a descriptor
     * the guest picks up on its next re-handshake -- reload() tears the live
     * backend down IN PROCESS and re-creates it on a freshly loaded,
     * co-resident backend build, re-adopting the device state.  The guest-
     * visible ENVELOPE (abi_tag) is still frozen; the reload is survivable
     * because the device stays bound and only a device-reset re-handshake is
     * used (no PCIe surprise-removal).  Both optional. */

    /* Reload the backend in process from `path` (a new backend .so/bundle).
     * Runs quiesced if the plugin has a quiesce op.  flags: QDP_RELOAD_RESET
     * triggers the in-place device-reset re-handshake.  Returns 0 or -errno; on
     * failure the device may be left down and the caller should reload the
     * previous backend (auto-rollback). */
    int (*reload)(void *priv, const char *path, uint32_t flags);

    /* Backend health/identity for the reload health-gate, written into `buf`
     * (NUL-terminated) as a "key=value ..." line and returned.  Keys include
     * the build banner, reload count, handshake generation, and error / GPU-
     * restart counters.  Returns buf, or NULL if unsupported. */
    const char *(*backend_report)(void *priv, char *buf, size_t len);

    /* ------------------------------------------------------------ v5
     * A command line for the plugin (host main loop; the host reads it only
     * when abi_version >= 5).  Returns 0 when the plugin took the request:
     * reply->fn is then called exactly once, from any thread, before or
     * after control() returns, and *reply stays valid until then.  Returns
     * -errno to refuse it (reply->fn is never called).  flags: QDP_CONTROL_*.
     * With QDP_CONTROL_QUIESCED the host's quiesce bracket covers this call
     * only (quiesce before, resume right after it returns, as for reload),
     * so a command that needs the device quiesced does that work before it
     * returns; its reply may still come later.  With --vm-stopped the guest's
     * vCPUs stay stopped until the reply has arrived.  One request per
     * control-socket client is in flight at a time. */
    int (*control)(void *priv, const char *line, uint32_t flags, const qdp_control_reply *reply);
} qdp_device_ops;

/* The single exported symbol of a plugin shared object. */
typedef const qdp_device_ops *(*qdp_plugin_v1_fn)(void);
#define QDP_PLUGIN_SYMBOL "qdp_plugin_v1"   /* kept for every ABI version */

#endif /* QDP_H */
