/*
 * qdp.h - qdev-host plugin ABI, versions 1 to 8 (without 7)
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
 * (1 to QDP_ABI_VERSION) and touches only the fields of the plugin's version.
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
 * Version 5 (unreleased while lane L118 builds it) adds guest display slots: display_attach / display_detach (U6a)
 * and each slot's frames, get_scanout_port() and the host service frame_ready_port() (U6b-1, appended to v5 before
 * any release: a plugin built against the U6a header has no get_scanout_port member and must be rebuilt).
 *
 * Version 6 (lane L152 DISP-SLOT-CURSOR-01) adds each guest display slot's cursor plane: get_cursor_port() and the
 * host service cursor_changed_port(), the per-slot forms of get_cursor() / cursor_changed().  A host of this header
 * loads plugins of versions 1 to 6 and reads no v6 member of an older one; a host of an older header refuses a v6
 * plugin at load ("ABI 6, host supports 1..5") and exits.  A v6 plugin uses cursor_changed_port() only when the host's
 * qdp_host_ops covers it (QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT).
 *
 * Version 7 was never released: two experiments used the number with different layouts.  A host refuses it at load.
 *
 * Version 8 (lane L178 OUTPUT-ON-DEMAND) adds output_wanted(): the host says whether anybody takes the primary display's
 * picture (a viewer, the --kms panel, a screendump), so the plugin copies no pictures to host memory for nobody; and
 * get_scanout_state(): get_scanout() that also says which publication it handed over and whether that is the picture the
 * host waits for.  The host calls them only for abi_version >= 8; an older plugin copies every frame as before.  A host
 * of an older header refuses a v8 plugin at load ("ABI 8, host supports 1..6") and exits.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef QDP_H
#define QDP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "libvfio-user.h"

#define QDP_ABI_VERSION 8
#define QDP_ABI_VERSION_MIN 1
#define QDP_ABI_VERSION_VOID 7   /* never released (above) */

/* ---------------------------------------------------------------- ABI v5
 * Version 5 (lane L118 U6a) adds optional guest display slots: ports 1..N-1 of
 * a device with N display ports, each connected and disconnected at runtime
 * like a cable (the control socket's "display <k> attach|detach", sent by the
 * per-connector display process of the VM).  Port 0 is the device's primary
 * display and is not a slot. */
#define QDP_DISPLAY_MODES_MAX 128        /* QMetal's QMU_DISPLAY_MODE_LIST_MAX */
#define QDP_DISPLAY_NAME_MAX  14         /* with its NUL: QMetal's QMU_DISPLAY_NAME_MAX */
/* v5 (L118 U6b-1): the most display ports a device has (QMetal's kQmuDisplayPortCapacity); slots are 1..15 at most.
 * Each slot's frames are exported like port 0's: get_scanout_port() / frame_ready_port() below, one Display1 server
 * per slot in qdev-host (--display-slot-p2p DIR: DIR/display<k>.sock). */
#define QDP_DISPLAY_PORTS_MAX 16
typedef struct qdp_display_mode {
    uint32_t width, height;              /* pixels */
    double   refresh_hz;                 /* Hz */
} qdp_display_mode;
typedef struct qdp_display_attach {
    uint32_t size;                       /* sizeof(qdp_display_attach) of the host */
    uint32_t nmodes;                     /* 1..QDP_DISPLAY_MODES_MAX */
    const qdp_display_mode *modes;       /* the guest list, the preferred mode first */
    uint16_t width_mm, height_mm;        /* physical size; 0 = unknown */
    bool     has_serial;
    uint32_t serial;                     /* the EDID serial number (has_serial) */
    char     name[QDP_DISPLAY_NAME_MAX]; /* the EDID product name, NUL-terminated; "" = none */
    /* No origin: the plugin gives the guest none (QMetal's 0xffff,0xffff), as for the primary display (U6a R2). */
} qdp_display_attach;

/* v4 reload() flags */
#define QDP_RELOAD_RESET 1u    /* trigger the in-place device-reset re-handshake */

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

/* v8 (L178): the publication that get_scanout_state() handed over */
typedef struct qdp_scanout_state {
    uint64_t seq;                /* its number: the seq of its frame_ready(), which may still be on its way */
    bool     fresh;              /* its copy began after the last output_wanted(false) ended; a mode's black surface: false */
} qdp_scanout_state;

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

    /* ------------------------------------------------------------ v5 (L118 U6b-1)
     * Appended: a plugin uses it only when size covers it (QDP_HOST_OPS_HAS_FRAME_READY_PORT) and it is not NULL;
     * an older host has neither, and the plugin then exports no slot frames (it says so in its log).
     * A new frame is in guest display slot `port`'s scanout, the one get_scanout_port(port) returns: frame_ready()
     * for a slot (port 1 .. the device's port count - 1; port 0 stays frame_ready()'s).  seq counts per port; the
     * rectangle as in frame_ready().  The host batches per port and calls get_scanout_port(port) on its main loop
     * soon after, as it calls get_scanout() after frame_ready().  A port the host exports nothing for is dropped.
     * Any plugin thread, as frame_ready(). */
    void (*frame_ready_port)(void *host, uint32_t port, const qdp_frame_info *frame);

    /* ------------------------------------------------------------ v6 (L152 DISP-SLOT-CURSOR-01)
     * Appended: a plugin uses it only when size covers it (QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT) and it is not NULL;
     * an older host has none, and the plugin then exports no slot cursor (it says so in its log).
     * The cursor of guest display slot `port` changed (shape, visibility or position): cursor_changed() for a slot
     * (port 1 .. the device's port count - 1; port 0 stays cursor_changed()'s).  The host batches per port and calls
     * get_cursor_port(port) on its main loop soon after, as it calls get_cursor() after cursor_changed().  The cursor is
     * independent of the slot's frames: a change needs no frame_ready_port() and causes no get_scanout_port().  A port
     * the host exports nothing for is dropped.  Any plugin thread, as cursor_changed(). */
    void (*cursor_changed_port)(void *host, uint32_t port);
} qdp_host_ops;
#define QDP_HOST_OPS_HAS_FRAME_READY_PORT(o) \
    ((o) && (o)->size >= offsetof(qdp_host_ops, frame_ready_port) + sizeof(void (*)(void)) && (o)->frame_ready_port)
#define QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(o) \
    ((o) && (o)->size >= offsetof(qdp_host_ops, cursor_changed_port) + sizeof(void (*)(void)) && (o)->cursor_changed_port)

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
/* KMS-ZC-FLIP-01 (appended capability, no ABI version change; a host that does not know it ignores it): the
 * plugin never writes either of the last two DISTINCT buffers its get_scanout() returned (the newest one and the
 * one before it), so a host may keep scanning the older one out until a page flip to the newer one completed.
 * A host flips the plugin's memfd directly (zero-copy KMS) only for a plugin that sets this flag, and then
 * calls get_scanout() for a newer buffer only after that flip completed; without the flag it copies. */
#define QDP_F_SCANOUT_RETAIN2 (1u << 1)
/* D-MIRROR-PANEL-FREEZE (appended capability, no ABI version change; audit decision 20261219T135556Z finding 3): the
 * plugin's setup() decides whether the device may be offered at all (uvg-scaler: only once its executor answered
 * READY, design 4.3 (3a)).  The host then publishes the vfio-user socket only after setup() returned 0 and the
 * context is realized: until then the context listens at a private name beside --socket, renamed to --socket at
 * publication, so while setup() runs, and after it refused, nothing is at --socket (no file, nothing to connect to)
 * and the private name is removed on the way out.  A host that does not know the flag publishes before setup(), as
 * for any other plugin; such a plugin is packaged only with a host of the same tree. */
#define QDP_F_PUBLISH_AFTER_SETUP (1u << 2)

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
} qdp_host_env;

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
     * show torn frames there.  The zero-copy sink is used only with
     * QDP_F_SCANOUT_RETAIN2, and then the call after a batch of frame_ready()
     * waits until the page flip in flight completed (the batch is not lost:
     * the host makes the call at that completion). */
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
     * Guest display slots (the host reads these only when abi_version >= 5;
     * both optional, host main loop).  A slot is a port k, 1 <= k < the
     * device's display port count. */

    /* Connect a display on slot `port` with the list and descriptor in `a`;
     * a slot already connected is disconnected first (replaced).  Returns 0,
     * or -ENOENT no such slot, -EINVAL a bad list or descriptor, -ENODEV the
     * device is stopped, -ENOTSUP the backend cannot attach, -EIO refused.
     * A plugin may keep a slot request (attach or detach of port >= 1) made
     * while its device is stopped but recoverable, answer 0, and apply it
     * when the device serves again (uniq-vgpu: at the slot replay of the
     * reload that recovers it, D-L165-SLOT-REATTACH); -ENODEV then means the
     * device is stopped for good, or the plugin keeps nothing.
     * Port 0 (L130 PANEL-MODES-01; an addition to v5, no version change: an
     * older plugin answers -ENOENT): the host's description of the primary
     * display's monitor (qdev-host: the --kms panel's modes, size, EDID serial
     * and name, at start and on "display-reconnect"; refused -ENODEV, once more
     * after the next successful reload, D-L165-PANEL-REOFFER).  The primary display is
     * never disconnected; the plugin decides what of it the guest is offered,
     * or refuses it (-ENOTSUP: not used by its configuration). */
    int (*display_attach)(void *priv, uint32_t port, const qdp_display_attach *a);

    /* Disconnect slot `port`.  Returns 0, or -ENOENT no such slot (port 0
     * included), -ENOTCONN nothing connected on it, -ENODEV, -ENOTSUP, -EIO as
     * above. */
    int (*display_detach)(void *priv, uint32_t port);

    /* (L118 U6b-1, appended to v5; optional, host main loop) get_scanout() for guest display slot `port`: fill *out
     * with that slot's current scanout.  Returns false when `port` is not a slot whose frames the plugin exports (port 0
     * - get_scanout()'s -, a port at or past the device's port count, or a backend or host that cannot export slot
     * frames); true otherwise, with out->enabled false while the slot shows nothing (no display connected, no mode
     * yet, the display asleep).  The host calls it once per port 1 .. QDP_DISPLAY_PORTS_MAX - 1 right after setup()
     * (after the initial get_scanout()) to learn which slots to export, and after each batch of frame_ready_port()
     * calls for that port.  Scanout custody per port as get_scanout()'s, QDP_F_SCANOUT_RETAIN2 included: the host
     * reads only the buffer of its latest get_scanout_port(port) result, on the main loop. */
    bool (*get_scanout_port)(void *priv, uint32_t port, qdp_scanout *out);

    /* ------------------------------------------------------------ v6 (L152 DISP-SLOT-CURSOR-01)
     * (optional, host main loop; the host reads it only when abi_version >= 6) get_cursor() for guest display slot
     * `port`: fill *out with that slot's cursor plane, with get_cursor()'s qdp_cursor semantics in the slot's own
     * scanout pixels (the scanout get_scanout_port(port) returns) and a serial of the slot's own.  Returns false when
     * `port` is not a slot whose cursor the plugin exports (port 0 - get_cursor()'s -, a port at or past the device's
     * port count, or a backend or host that cannot export slot cursors); true otherwise.  The host calls it after each
     * batch of cursor_changed_port(port) calls for a slot it exports (get_scanout_port), and keeps the last state for
     * that slot's later listeners; pixels stay valid until the next get_cursor_port(port) call. */
    bool (*get_cursor_port)(void *priv, uint32_t port, qdp_cursor *out);

    /* ------------------------------------------------------------ v8 (L178 OUTPUT-ON-DEMAND)
     * (both or none; host main loop; the host calls them only when abi_version >= 8 and QDP_F_PLUGIN_DAMAGE is set)
     * output_wanted: whether anybody takes display `port`'s picture.  A device starts with every display wanted.
     * wanted false: the plugin need not copy the guest's new frames into the scanout (no frame_ready()).  The guest
     * notices nothing: its frames are accepted and completed as before.  The scanout stays readable with the last
     * picture there was; a new mode is still published.  The return value says nothing but QDP_OUTPUT_ALWAYS and errors.
     * wanted true: every new frame is copied again.  After a "false" the plugin also copies the guest's current frame
     * once, without waiting for a new one: the picture is then "fresh", its copy began after the last "false" ended.
     * The answer is a look, at any time and without a fetch:
     *   QDP_OUTPUT_FRESH    a fresh picture is in the scanout; it may be fetched before its frame_ready() was seen
     *   QDP_OUTPUT_NOT_YET  not yet: a frame_ready() follows the picture.  A copy that failed, or that a new mode
     *                       discarded, is made again when the host asks again: it does so while it waits
     *   -ESHUTDOWN          the device is stopped and makes no pictures
     * The next publication may come right after the look: what a fetched buffer is, only get_scanout_state() says.
     * QDP_OUTPUT_ALWAYS: the plugin copies every frame whatever it is told (its own diagnostics read them), -ENOTSUP:
     * it cannot do without for this port; either is the answer to the first call already, and stays. */
    int (*output_wanted)(void *priv, uint32_t port, bool wanted);
    /* get_scanout() of the primary display, and in *state, of the same instant, what was handed over */
    bool (*get_scanout_state)(void *priv, qdp_scanout *out, qdp_scanout_state *state);
} qdp_device_ops;

/* output_wanted()'s answers */
#define QDP_OUTPUT_NOT_YET 0
#define QDP_OUTPUT_FRESH 1
#define QDP_OUTPUT_ALWAYS 2

/* The single exported symbol of a plugin shared object. */
typedef const qdp_device_ops *(*qdp_plugin_v1_fn)(void);
#define QDP_PLUGIN_SYMBOL "qdp_plugin_v1"   /* kept for every ABI version */

#endif /* QDP_H */
