/*
 * qdev-host: out-of-process PCI device host for stock QEMU (vfio-user-pci)
 *
 *   plugin (.so, qdp.h ABI) --> libvfio-user --> unix socket --> QEMU vfio-user-pci
 *   plugin scanout (memfd)  --> damage detection --> sinks:
 *        * org.qemu.Display1 (p2p server socket and/or message bus, bus name
 *          org.qemu): what QSM Direct / qemu-display-probe connect to, exactly
 *          like a QEMU started with -display dbus
 *        * PPM dump on SIGUSR1 and on request over the control socket (--control)
 *        * DRM/KMS: a real monitor as the output of the guest device
 *   ABI v2 plugins (GPUs) also get guest RAM regions with fd/offset, a quiesce
 *   before map changes, and host services callable from their own threads
 *   (IRQ trigger, frame-ready with damage, cursor, log).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <unistd.h>
#include <getopt.h>
#include <sys/mman.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/eventfd.h>
#include <inttypes.h>
#include <link.h>
#include <stdarg.h>
#include <pthread.h>
#include <poll.h>
#include <signal.h>
#include <sched.h>
#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <json-c/json.h>
#include "qdp.h"
#include "qdp-stderr.h"
#include "scanout-flip.h" /* IDLE-PATH-1a */
#include "dbus/dbus-display1.h"
#include "kms-sink.h"
#include "ui-info-reply.h"
#include "ppm-format.h"

#define DISPLAY1_ROOT "/org/qemu/Display1"
#define DBUS_TIMEOUT  5000

/* ------------------------------------------------------------------ options */
static struct {
    const char *plugin, *socket, *plugin_args, *display_p2p, *display_bus,
               *display_name, *vm_name, *dump_dir, *kms, *on_connect, *on_disconnect,
               *qemu_display, *qemu_display_dest, *head_origin, *desktop, *control, *qemu_qmp, *vm_qmp;
    int fps, idle_fps, idle_after, qemu_console, stats_interval;
    bool verbose, kms_copy;
} opt = { .display_name = "org.qemu", .vm_name = "qdev-host", .dump_dir = ".", .fps = 30,
          .idle_fps = 10, .idle_after = 2, .qemu_display_dest = "org.qemu" };
static bool poll_idle; static double last_damage_t;

static kms_t *kms;
static struct { double cmp_sum, cmp_max; uint64_t ticks, damaged; } tstat;   /* damage detection cost */
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

#define LOG(...) do { fprintf(stderr, "qdev-host: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define DBG(...) do { if (opt.verbose) LOG(__VA_ARGS__); } while (0)

/* ------------------------------------------------------- plugin + vfio-user */
#if !defined(VFU_DMA_INFO_HAS_FD) || !defined(VFU_IRQ_TRIGGER_THREAD_SAFE)
#error "qdev-host needs the patched libvfio-user of third_party/libvfio-user (make vfu)"
#endif
static vfu_ctx_t *vfu;
static const qdp_device_ops *ops;
static void *priv;
static qdp_setup_complete_fn plugin_setup_complete;
static qdp_prepare_teardown_fn plugin_prepare_teardown;
static qdp_reload_outcome_v1_fn plugin_reload_outcome;
static qdp_reload_quarantine_v1_fn plugin_reload_quarantine;
static bool attached;
static guint vfu_watch;
static int vfu_realized;          /* atomic: vfu_irq_trigger() is usable from plugin threads */

/* v2 fields of the plugin, copied at load time; all zero for a v1 plugin, whose
 * qdp_device_ops ends at get_scanout and must not be read beyond it */
static uint32_t abi;
static struct {
    uint32_t flags;
    int  (*quiesce)(void *);
    void (*resume)(void *);
    void (*dma_register)(void *, const qdp_dma_region *);
    void (*dma_unregister)(void *, const qdp_dma_region *);
    bool (*get_cursor)(void *, qdp_cursor *);
    /* v3: warm-swap of the VARIABLE backing (see qdp.h). */
    const char *(*abi_tag)(void *);
    int  (*swap)(void *, const char *);
    /* v4: in-process REAL-backend reload (see qdp.h). */
    int  (*reload)(void *, const char *, uint32_t);
    const char *(*backend_report)(void *, char *, size_t);
} v2;
#define PLUGIN_DAMAGE (v2.flags & QDP_F_PLUGIN_DAMAGE)
/* v3 fields, likewise zero for an older plugin */
static struct {
    int  (*ui_info)(void *, const qdp_ui_info *);
} v3;
/* v5: the generic control passthrough (control socket "core ..."), NULL for an older plugin */
static struct {
    int  (*control)(void *, const char *, uint32_t, const qdp_control_reply *);
} v5;

/* counters shown by SIGUSR2/--stats-interval and the control socket "stats";
 * the irq ones are bumped from plugin threads (atomics) */
static struct { uint64_t irq_ok, irq_drop, frame_calls, frames, cursor_calls, cursor_sent, quiesce, dma_maps, dma_unmaps; } hstat;

static bool plugin_exit;           /* v2 reset(LOST_CONN) returned QDP_RESET_EXIT */
static int host_drain_finished;
static void *host_drain_watchdog(void *unused);
static void host_exit(int status);
static void host_exitf(int status, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static int reset_cb(vfu_ctx_t *c, vfu_reset_type_t t)
{
    DBG("device reset (type %d)", t);
    int r = ops->reset ? ops->reset(priv, t) : 0;
    if (abi >= 2 && r == QDP_RESET_EXIT) {
        if (t == VFU_RESET_LOST_CONN) plugin_exit = true;
        else LOG("plugin returned QDP_RESET_EXIT for reset type %d (only meaningful for a lost connection)", t);
        return 0;
    }
    return r;
}

/* Guest RAM regions (v2): libvfio-user calls these on the main loop for every
 * DMA_MAP/DMA_UNMAP and for each region still mapped when the client goes away.
 * The identical re-map of a region already mapped is not forwarded again, so the
 * plugin sees one register and one unregister per region. */
static GHashTable *dma_map;       /* &region->iova -> qdp_dma_region*, regions known to the plugin */
static uint64_t dma_bytes;
static void dma_register(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    if (abi < 2) return;
    uint64_t iova = (uintptr_t)i->iova.iov_base;
    if (g_hash_table_lookup(dma_map, &iova)) { DBG("dma: identical re-map of 0x%" PRIx64 " not forwarded", iova); return; }
    qdp_dma_region *r = g_new0(qdp_dma_region, 1);
    *r = (qdp_dma_region){ .iova = iova, .len = i->iova.iov_len, .vaddr = i->vaddr, .fd = i->fd,
                           .fd_offset = i->fd_offset, .prot = i->prot };
    g_hash_table_insert(dma_map, &r->iova, r);
    dma_bytes += r->len; hstat.dma_maps++;
    DBG("dma map iova 0x%" PRIx64 " len 0x%" PRIx64 " fd %d offset 0x%" PRIx64 " vaddr %p prot %x",
        r->iova, r->len, r->fd, r->fd_offset, r->vaddr, r->prot);
    if (v2.dma_register) v2.dma_register(priv, r);
}
static void dma_unregister(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    if (abi < 2) return;
    uint64_t iova = (uintptr_t)i->iova.iov_base;
    qdp_dma_region *r = g_hash_table_lookup(dma_map, &iova);
    if (!r) return;
    DBG("dma unmap iova 0x%" PRIx64 " len 0x%" PRIx64, r->iova, r->len);
    if (v2.dma_unregister) v2.dma_unregister(priv, r);    /* fd and vaddr stay valid until this returns */
    dma_bytes -= r->len; hstat.dma_unmaps++;
    g_hash_table_remove(dma_map, &iova);
}

/* Quiesce (v2 plugins with a quiesce op). libvfio-user asks before every
 * DMA_MAP, DMA_UNMAP, device reset (also FLR) and before dropping a lost
 * client. The plugin's quiesce is synchronous; resume() follows once
 * vfu_run_ctx() has handled the request. A refusal fails the client request
 * (it must not be EBUSY, which would mean "asynchronous" to libvfio-user). */
static bool plugin_quiesced;
static bool plugin_quiesce_refused;
static int quiesce_cb(vfu_ctx_t *c)
{
    if (plugin_quiesced) return 0;           /* a reset after a failed reply, same request */
    int r = v2.quiesce(priv);
    if (r < 0) {
        plugin_quiesce_refused = true;
        LOG("plugin refused to quiesce: %s", strerror(-r));
        errno = r == -EBUSY ? EAGAIN : -r;
        return -1;
    }
    plugin_quiesced = true; hstat.quiesce++;
    return 0;
}
static void plugin_resume(void)
{
    if (!plugin_quiesced) return;
    plugin_quiesced = false;
    if (v2.resume) v2.resume(priv);
}

/* ----------------------------------------------- host services (ABI v2)
 * Called from any plugin thread. irq_trigger goes straight to the eventfd
 * (vfu_irq_trigger is thread-safe in the vendored libvfio-user and never waits
 * for the main loop). frame_ready/cursor_changed record what changed under
 * hs_lock and wake the main loop through an eventfd, once per batch. */
static int wake_fd = -1;
static pthread_mutex_t hs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {                     /* under hs_lock */
    bool frame, cursor, full;
    uint64_t seq;
    uint32_t x0, y0, x1, y1;        /* union of the damage since the last batch */
} hs;

static void wake_main(void) { uint64_t one = 1; if (write(wake_fd, &one, sizeof(one)) < 0 && errno != EAGAIN) LOG("wake: %s", strerror(errno)); }

static int host_irq_trigger(void *h, uint32_t subindex)
{
    if (!__atomic_load_n(&vfu_realized, __ATOMIC_ACQUIRE)) return -EINVAL;
    if (vfu_irq_trigger(vfu, subindex) < 0) {
        int e = errno;
        __atomic_add_fetch(&hstat.irq_drop, 1, __ATOMIC_RELAXED);
        return e == ENOENT ? -EINVAL : -e;  /* ENOENT: the client set no eventfd, i.e. not enabled */
    }
    __atomic_add_fetch(&hstat.irq_ok, 1, __ATOMIC_RELAXED);
    return 0;
}

static void host_frame_ready(void *h, const qdp_frame_info *f)
{
    pthread_mutex_lock(&hs_lock);
    bool kick = !hs.frame && !hs.cursor;
    if (f->w == 0 || f->h == 0) hs.full = true;
    else if (!hs.frame) { hs.x0 = f->x; hs.y0 = f->y; hs.x1 = f->x + f->w; hs.y1 = f->y + f->h; }
    else { hs.x0 = MIN(hs.x0, f->x); hs.y0 = MIN(hs.y0, f->y); hs.x1 = MAX(hs.x1, f->x + f->w); hs.y1 = MAX(hs.y1, f->y + f->h); }
    hs.seq = f->seq; hs.frame = true; __atomic_add_fetch(&hstat.frame_calls, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

static void host_cursor_changed(void *h)
{
    pthread_mutex_lock(&hs_lock);
    bool kick = !hs.frame && !hs.cursor;
    hs.cursor = true; __atomic_add_fetch(&hstat.cursor_calls, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

static void host_log(void *h, int level, const char *fmt, ...)
{
    static const char *pfx[] = { "error: ", "warning: ", "", "debug: " };
    if (level >= 3 && !opt.verbose) return;
    char buf[1024]; va_list ap;
    va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    size_t n = strlen(buf); while (n && buf[n - 1] == '\n') buf[--n] = 0;
    fprintf(stderr, "qdev-host: %s: %s%s\n", ops->name, pfx[level < 0 ? 0 : level > 3 ? 3 : level], buf);   /* one call: one line */
}

static int host_token;
static const qdp_host_ops host_ops = {
    .size = sizeof(qdp_host_ops), .host = &host_token, .irq_trigger = host_irq_trigger,
    .frame_ready = host_frame_ready, .cursor_changed = host_cursor_changed, .log = host_log,
};

static gboolean vfu_io_cb(gint fd, GIOCondition cond, gpointer data)
{
    if (!attached) {
        if (vfu_attach_ctx(vfu) < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return G_SOURCE_CONTINUE;
            host_exitf(1, "vfu_attach_ctx: %s", strerror(errno));
        }
        attached = true;
        LOG("client attached");
    } else {
        plugin_quiesce_refused = false;
        int r = vfu_run_ctx(vfu), e = errno;
        if (plugin_exit) {                /* lost client, and the plugin cannot serve another one */
            host_exitf(0, "client detached; the plugin cannot serve another client (QDP_RESET_EXIT): exiting");
        }
        plugin_resume();                  /* the map change (or reset) of this request is done */
        if (plugin_quiesce_refused) {
            char byte;
            ssize_t n;

            /* A peer may close only its write half: EOF then has no G_IO_HUP.
             * Peek without consuming a live client's next vfio-user request. */
            do {
                n = recv(fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
            } while (n < 0 && errno == EINTR);
            if ((cond & G_IO_HUP) || n == 0) {
                host_exitf(1, "client disconnected and the plugin cannot quiesce: exiting");
            }
        }
        errno = e;
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return G_SOURCE_CONTINUE;
            /* a v1 plugin's own asynchronous quiesce is pending: it calls vfu_device_quiesced() */
            if (errno == EBUSY) return G_SOURCE_CONTINUE;
            if (errno != ENOTCONN) { host_exitf(1, "vfu_run_ctx: %s", strerror(errno)); }
            attached = false;
            LOG("client detached, device state kept, waiting for the next client");
        } else {
            return G_SOURCE_CONTINUE;
        }
    }
    /* the poll fd changes on attach/detach: re-arm on the new one */
    vfu_watch = g_unix_fd_add(vfu_get_poll_fd(vfu), G_IO_IN, vfu_io_cb, NULL);
    return G_SOURCE_REMOVE;
}

static void load_plugin(void)
{
    void *h = dlopen(opt.plugin, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);   /* never unloaded */
    if (!h) { LOG("dlopen %s: %s", opt.plugin, dlerror()); exit(1); }
    qdp_plugin_v1_fn fn = (qdp_plugin_v1_fn)dlsym(h, QDP_PLUGIN_SYMBOL);
    if (!fn) { LOG("%s: no %s symbol", opt.plugin, QDP_PLUGIN_SYMBOL); exit(1); }
    /* A dependency with a same-named symbol is not this plugin's hook. */
    qdp_setup_complete_fn ready = (qdp_setup_complete_fn)dlsym(h, QDP_SETUP_COMPLETE_SYMBOL);
    qdp_prepare_teardown_fn prepare = (qdp_prepare_teardown_fn)dlsym(h, QDP_PREPARE_TEARDOWN_SYMBOL);
    void *outcome = dlsym(h, QDP_RELOAD_OUTCOME_SYMBOL);
    void *quarantine = dlsym(h, QDP_RELOAD_QUARANTINE_SYMBOL);
    Dl_info own, ri, pi;
    if (ready && prepare && dladdr((void *)fn, &own) && dladdr((void *)ready, &ri) &&
        dladdr((void *)prepare, &pi) && own.dli_fbase == ri.dli_fbase && own.dli_fbase == pi.dli_fbase) {
        plugin_setup_complete = ready;
        plugin_prepare_teardown = prepare;
    }
    {
        struct link_map *image = NULL, *outcome_owner = NULL, *quarantine_owner = NULL;
        Dl_info oi, qi;

        if (outcome && quarantine && dlinfo(h, RTLD_DI_LINKMAP, &image) == 0 && image &&
            dladdr1(outcome, &oi, (void **)&outcome_owner, RTLD_DL_LINKMAP) &&
            dladdr1(quarantine, &qi, (void **)&quarantine_owner, RTLD_DL_LINKMAP) &&
            outcome_owner == image && quarantine_owner == image) {
            plugin_reload_outcome = (qdp_reload_outcome_v1_fn)outcome;
            plugin_reload_quarantine = (qdp_reload_quarantine_v1_fn)quarantine;
        }
    }
    ops = fn();
    if (!ops || ops->abi_version < QDP_ABI_VERSION_MIN || ops->abi_version > QDP_ABI_VERSION) {
        LOG("%s: ABI %u, host supports %u..%u", opt.plugin, ops ? ops->abi_version : 0, QDP_ABI_VERSION_MIN, QDP_ABI_VERSION);
        exit(1);
    }
    abi = ops->abi_version;
    if (abi >= 2) {
        v2.flags = ops->flags; v2.quiesce = ops->quiesce; v2.resume = ops->resume;
        v2.dma_register = ops->dma_register; v2.dma_unregister = ops->dma_unregister; v2.get_cursor = ops->get_cursor;
    }
    if (abi >= 3) v3.ui_info = ops->ui_info;
    if (abi >= 3) { v2.abi_tag = ops->abi_tag; v2.swap = ops->swap; }
    if (abi >= 4) { v2.reload = ops->reload; v2.backend_report = ops->backend_report; }
    if (abi >= 5) v5.control = ops->control;
    LOG("plugin %s %s (ABI %u%s)", ops->name, ops->version, abi, PLUGIN_DAMAGE ? ", plugin damage" : "");
}

static void setup_vfu(void)
{
    unlink(opt.socket);
    vfu = vfu_create_ctx(VFU_TRANS_SOCK, opt.socket, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!vfu) { LOG("vfu_create_ctx %s: %s", opt.socket, strerror(errno)); exit(1); }
    qdp_host_env env = { .size = sizeof(env) };
    if (kms) env.edid = kms_edid(kms, &env.edid_len);
    if (abi >= 2) env.host_ops = &host_ops;
    if (plugin_setup_complete && plugin_prepare_teardown) env.host_lifecycle_caps = QDP_HOST_LIFECYCLE_HOOKS;
    int r = ops->setup(vfu, opt.plugin_args, &env, &priv);
    if (r < 0) {
        /* Failed setup may already have left core threads alive. Its priv is
         * not a valid teardown target; never run v2 finalizers in this case. */
        if (abi >= 2) {
            pthread_t watchdog;
            char notice[256];
            __atomic_store_n(&host_drain_finished, 0, __ATOMIC_RELEASE);
            if (pthread_create(&watchdog, NULL, host_drain_watchdog, NULL) != 0) _exit(EXIT_FAILURE);
            pthread_detach(watchdog);
            snprintf(notice, sizeof(notice), "qdev-host: plugin setup failed: %s\n", strerror(-r));
            qdp_stderr_try_write(notice);
            _exit(EXIT_FAILURE);
        }
        LOG("plugin setup failed: %s", strerror(-r));
        exit(1);
    }
    if (plugin_setup_complete) plugin_setup_complete(priv);
    if (vfu_setup_device_reset_cb(vfu, reset_cb) < 0) { host_exitf(1, "reset cb: %s", strerror(errno)); }
    if (vfu_setup_device_dma(vfu, LIBVFIO_USER_MAX_DMA_REGIONS, dma_register, dma_unregister) < 0) {
        host_exitf(1, "dma setup: %s", strerror(errno));
    }
    if (v2.quiesce) vfu_setup_device_quiesce_cb(vfu, quiesce_cb);
    if (vfu_realize_ctx(vfu) < 0) { host_exitf(1, "vfu_realize_ctx: %s", strerror(errno)); }
    __atomic_store_n(&vfu_realized, 1, __ATOMIC_RELEASE);
    vfu_watch = g_unix_fd_add(vfu_get_poll_fd(vfu), G_IO_IN, vfu_io_cb, NULL);
    LOG("vfio-user socket %s", opt.socket);
}

/* ---------------------------------------------------------- display core */
typedef struct sink sink_t;
struct sink {
    const char *name;
    void (*scanout)(sink_t *s);                                       /* mode changed or disabled */
    void (*update)(sink_t *s, int x, int y, int w, int h);            /* damage */
    void *priv;
    /* IDLE-PATH-1a: the plugin moved to another slot of the SAME mode (scanout-flip.h FLIP): only sinks that bind a specific
     * buffer (ScanoutMap listeners, zero-copy KMS) re-point; NULL = nothing to do (they copy from disp.pix on update) */
    void (*flip)(sink_t *s);
};

static GPtrArray *listeners;   /* listener_t*, Display1 listeners (defined below) */
static struct {
    qdp_scanout cur;        /* current scanout (enabled == false: blank) */
    qdp_scanout_maps maps;  /* IDLE-PATH-1a: the mapped slots of the current mode (scanout-flip.h), one map per slot */
    uint8_t *pix;           /* first pixel of the current slot */
    uint64_t flips;         /* slot flips taken without a mode change */
    uint8_t *shadow;        /* last pixels sent (width*4*height, packed); none with plugin damage */
    bool shadow_stale;
    GPtrArray *sinks;
    uint64_t seq;           /* last presented frame: the plugin's seq, or a count of damaged ticks */
} disp;
static void disp_presented(uint64_t seq);
static bool ctl_shots_pending(void);

static void *disp_mmap(void *ud, int fd, size_t aligned, size_t len)
{
    (void)ud;
    uint8_t *m = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, aligned);
    if (m == MAP_FAILED) { LOG("mmap scanout: %s", strerror(errno)); return NULL; }
    return m;
}
static void disp_munmap(void *ud, void *base, size_t len) { (void)ud; munmap(base, len); }
static void disp_maps_init(void)
{
    if (!disp.maps.map) { disp.maps.map = disp_mmap; disp.maps.unmap = disp_munmap; disp.maps.page = sysconf(_SC_PAGESIZE); }
}

static void disp_unmap(void)
{
    disp_maps_init();
    qdp_scanout_maps_clear(&disp.maps);
    disp.pix = NULL;
    g_free(disp.shadow); disp.shadow = NULL;
}

static bool disp_map(const qdp_scanout *s)
{
    disp_maps_init();
    disp.pix = qdp_scanout_maps_get(&disp.maps, s);
    if (!disp.pix) return false;
    if (!PLUGIN_DAMAGE && !disp.shadow) disp.shadow = g_malloc0((size_t)s->width * 4 * s->height);
    return true;
}

/* Compare the live framebuffer with the shadow; return the damage rectangle. */
static bool disp_damage(int *rx, int *ry, int *rw, int *rh)
{
    const qdp_scanout *s = &disp.cur;
    int w = s->width, h = s->height;
    int y0 = -1, y1 = -1, x0 = w, x1 = -1;
    for (int y = 0; y < h; y++) {
        const uint32_t *live = (const uint32_t *)(disp.pix + (size_t)y * s->stride);
        uint32_t *sh = (uint32_t *)(disp.shadow + (size_t)y * w * 4);
        if (memcmp(live, sh, (size_t)w * 4) == 0) continue;
        int a = 0, b = w - 1;
        while (a < w && live[a] == sh[a]) a++;
        while (b > a && live[b] == sh[b]) b--;
        if (y0 < 0) y0 = y;
        y1 = y;
        if (a < x0) x0 = a;
        if (b > x1) x1 = b;
        memcpy(sh, live, (size_t)w * 4);
    }
    if (y0 < 0) return false;
    *rx = x0; *ry = y0; *rw = x1 - x0 + 1; *rh = y1 - y0 + 1;
    return true;
}

static void disp_notify_scanout(void)
{
    for (guint i = 0; i < disp.sinks->len; i++) {
        sink_t *s = g_ptr_array_index(disp.sinks, i);
        if (s->scanout) s->scanout(s);
    }
}

/* Take a new scanout from the plugin; on a mode change tell the sinks. Returns true when the mode changed (the next
 * update must then cover everything).  IDLE-PATH-1a (scanout-flip.h; reference QEMU apple-gfx.m: the console surface is set
 * once per mode, frames update it): a FLIP to another slot of the same mode re-points disp.pix (each slot mapped once per
 * mode), keeps the shadow, logs nothing and only re-points the sinks that bind a buffer; it is not a mode change. */
static bool disp_set_mode(const qdp_scanout *now)
{
    const enum qdp_scanout_change ch = qdp_scanout_classify(&disp.cur, now);
    if (ch == QDP_SC_SAME) return false;
    if (ch == QDP_SC_FLIP && disp_map(now)) {
        disp.cur = *now;
        disp.flips++;
        for (guint i = 0; i < disp.sinks->len; i++) {
            sink_t *s = g_ptr_array_index(disp.sinks, i);
            if (s->flip) s->flip(s);
        }
        return false;
    }
    disp_unmap();
    disp.cur = *now;
    if (now->enabled && !disp_map(now)) disp.cur.enabled = false;
    LOG("scanout %s %ux%u stride %u fmt 0x%x", disp.cur.enabled ? "on" : "off",
        now->width, now->height, now->stride, now->pixman_format);
    disp_notify_scanout();
    return true;
}

static void disp_feed(int x, int y, int w, int h)
{
    for (guint i = 0; i < disp.sinks->len; i++) {
        sink_t *s = g_ptr_array_index(disp.sinks, i);
        if (s->update) s->update(s, x, y, w, h);
    }
}

/* polling path (v1, and v2 without QDP_F_PLUGIN_DAMAGE): damage by comparison */
static gboolean disp_tick(gpointer data)
{
    if (ops->tick && abi < 2) ops->tick(priv);    /* v1 hosts always ticked at the poll rate; v2 honours tick_ms */
    if (!ops->get_scanout) return G_SOURCE_CONTINUE;
    qdp_scanout now;
    if (!ops->get_scanout(priv, &now)) return G_SOURCE_CONTINUE;
    if (disp_set_mode(&now)) {
        if (!disp.cur.enabled) return G_SOURCE_CONTINUE;
        /* first frame: everything is damage */
        memset(disp.shadow, 0xff, (size_t)now.width * 4 * now.height);
    }
    if (!disp.cur.enabled) return G_SOURCE_CONTINUE;
    /* nobody needs damage rectangles: zero-copy KMS reads the memfd itself, no Display1 listener
     * is attached and no screendump waits for a frame */
    if (listeners->len == 0 && !ctl_shots_pending() && (!kms || kms_zero_copy(kms))) { disp.shadow_stale = true; return G_SOURCE_CONTINUE; }
    bool baseline = disp.shadow_stale;   /* the shadow is old: this compare only refreshes it, it is no new frame */
    if (disp.shadow_stale) { memset(disp.shadow, 0xff, (size_t)disp.cur.width * 4 * disp.cur.height); disp.shadow_stale = false; }
    int x, y, w, h;
    double t0 = now_s();
    bool dmg = disp_damage(&x, &y, &w, &h);
    double tc = now_s() - t0;
    tstat.ticks++; tstat.cmp_sum += tc; if (tc > tstat.cmp_max) tstat.cmp_max = tc;
    if (dmg) {
        tstat.damaged++; last_damage_t = t0;
        disp_feed(x, y, w, h);
        if (!baseline) disp_presented(disp.seq + 1);
    }
    /* adaptive polling: drop to --idle-fps after --idle-after seconds without damage */
    if (opt.idle_fps > 0 && opt.idle_fps < opt.fps) {
        bool want_idle = !dmg && (t0 - last_damage_t) > opt.idle_after;
        if (want_idle != poll_idle) {
            poll_idle = want_idle;
            DBG("poll rate -> %d Hz", poll_idle ? opt.idle_fps : opt.fps);
            g_timeout_add(1000 / (poll_idle ? opt.idle_fps : opt.fps), disp_tick, NULL);
            return G_SOURCE_REMOVE;
        }
    }
    return G_SOURCE_CONTINUE;
}

/* plugin damage path (QDP_F_PLUGIN_DAMAGE): one batch of frame_ready() calls */
static void disp_frame(uint64_t seq, bool full, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    qdp_scanout now;
    hstat.frames++;
    if (!ops->get_scanout || !ops->get_scanout(priv, &now)) return;
    if (disp_set_mode(&now)) full = true;
    if (!disp.cur.enabled) return;
    uint32_t W = disp.cur.width, H = disp.cur.height;
    if (full) { x0 = 0; y0 = 0; x1 = W; y1 = H; }
    x1 = MIN(x1, W); y1 = MIN(y1, H);
    if (x0 < x1 && y0 < y1) disp_feed(x0, y0, x1 - x0, y1 - y0);
    disp_presented(seq);
}

/* v2: the initial scanout, once right after setup() (a QDP_F_PLUGIN_DAMAGE
 * plugin is otherwise asked only after frame_ready()) */
static void disp_initial(void)
{
    qdp_scanout now;
    if (abi < 2 || !ops->get_scanout || !ops->get_scanout(priv, &now)) return;
    if (!disp_set_mode(&now) || !disp.cur.enabled) return;
    if (disp.shadow) memset(disp.shadow, 0xff, (size_t)disp.cur.width * 4 * disp.cur.height);   /* polling: first tick sends all */
    else disp_feed(0, 0, disp.cur.width, disp.cur.height);
}

/* v2: plugin tick at its own tick_ms */
static gboolean plugin_tick(gpointer data) { ops->tick(priv); return G_SOURCE_CONTINUE; }

static void print_stats(bool reset)
{
    struct rusage ru; getrusage(RUSAGE_SELF, &ru);
    LOG("stats: ticks %llu (damaged %llu, poll %d Hz), compare avg %.3f ms max %.3f ms, process cpu %.2fs user %.2fs sys",
        (unsigned long long)tstat.ticks, (unsigned long long)tstat.damaged, poll_idle ? opt.idle_fps : opt.fps,
        tstat.ticks ? tstat.cmp_sum / tstat.ticks * 1e3 : 0.0, tstat.cmp_max * 1e3,
        ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6, ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6);
    if (abi >= 2)
        LOG("stats: v2: frames %" PRIu64 " (frame_ready %" PRIu64 "), seq %" PRIu64 ", irqs %" PRIu64 " (dropped %" PRIu64 "), dma %u regions %" PRIu64 " MiB, quiesce %" PRIu64 ", cursor %" PRIu64 "/%" PRIu64 ", flips %" PRIu64,
            hstat.frames, __atomic_load_n(&hstat.frame_calls, __ATOMIC_RELAXED), disp.seq,
            __atomic_load_n(&hstat.irq_ok, __ATOMIC_RELAXED), __atomic_load_n(&hstat.irq_drop, __ATOMIC_RELAXED),
            g_hash_table_size(dma_map), dma_bytes >> 20, hstat.quiesce, hstat.cursor_sent, __atomic_load_n(&hstat.cursor_calls, __ATOMIC_RELAXED), disp.flips);
    if (kms) kms_stats(kms, stderr, reset);
    if (reset) memset(&tstat, 0, sizeof(tstat));
}
static gboolean on_sigusr2(gpointer data) { print_stats(true); return G_SOURCE_CONTINUE; }
static gboolean on_stats_timer(gpointer data) { print_stats(true); return G_SOURCE_CONTINUE; }

/* ---------------------------------------------------------------- KMS sink */
static void kms_sink_scanout(sink_t *s)
{
    kms_scanout(kms, disp.pix, disp.cur.width, disp.cur.height, disp.cur.stride, disp.cur.enabled,
                disp.cur.fd, disp.cur.offset);
}
static void kms_sink_update(sink_t *s, int x, int y, int w, int h)
{
    kms_update(kms, disp.pix, disp.cur.stride, x, y, w, h);
}
/* IDLE-PATH-1a: zero-copy KMS scans the slot itself (fd + offset) -> re-import as on a mode change; copy mode reads disp.pix */
static void kms_sink_flip(sink_t *s)
{
    if (kms_zero_copy(kms)) kms_sink_scanout(s);
}
/* physical connector hot-plug -> run the hooks (e.g. tbctl.py plug/unplug) */
static gboolean kms_hotplug_poll(gpointer data)
{
    static char last[32];
    const char *st = kms_connector_status(kms);
    if (last[0] && strcmp(last, st) != 0) {
        LOG("%s: %s -> %s", kms_connector_name(kms), last, st);
        const char *cmd = !strcmp(st, "connected") ? opt.on_connect : (!strcmp(st, "disconnected") ? opt.on_disconnect : NULL);
        if (cmd) { g_autoptr(GError) err = NULL; if (!g_spawn_command_line_async(cmd, &err)) LOG("hook: %s", err->message); }
    }
    g_strlcpy(last, st, sizeof(last));
    return G_SOURCE_CONTINUE;
}
/* Covers the entire pre-teardown operation, including a stuck service lock or
 * logging path. The limit is the existing 20 s quit-stop watchdog ceiling. */
static void *host_drain_watchdog(void *unused)
{
    struct timespec deadline;
    int ms = 20000;
#ifdef QDEV_HOST_TEST_FAULTS
    if (getenv("UVG_TEST_SIGNAL_WATCHDOG_SHORT")) ms = 300;
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &deadline) != 0) _exit(EXIT_FAILURE);
    deadline.tv_sec += ms / 1000;
    deadline.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (deadline.tv_nsec >= 1000000000L) { deadline.tv_nsec -= 1000000000L; deadline.tv_sec++; }
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &deadline, NULL) == EINTR) {}
    if (!__atomic_load_n(&host_drain_finished, __ATOMIC_ACQUIRE)) _exit(EXIT_FAILURE);
    return NULL;
}

/* Teardown is the last call into the plugin; the plugin is never dlclose()d.
 * After a v2 teardown the process leaves with _exit(): threads the plugin
 * could not join (GPU driver, QMetal) must not race library destructors. */
static void host_exit_common(int status, const char *notice)
{
    /* Admission and every already admitted callback must end before KMS or
     * any other host resource reachable by those callbacks is destroyed. */
    if (plugin_prepare_teardown) {
        pthread_t watchdog;
        int r;
        __atomic_store_n(&host_drain_finished, 0, __ATOMIC_RELEASE);
        if (pthread_create(&watchdog, NULL, host_drain_watchdog, NULL) != 0) _exit(EXIT_FAILURE);
        pthread_detach(watchdog);
        if (notice) qdp_stderr_try_write(notice);
        r = plugin_prepare_teardown(priv);
        if (r != 0) {
            qdp_stderr_try_write("qdev-host: host-service drain failed; exiting without teardown or finalizers\n");
            _exit(EXIT_FAILURE);
        }
        __atomic_store_n(&host_drain_finished, 1, __ATOMIC_RELEASE);
    } else if (notice) {
        qdp_stderr_try_write(notice);
    }
    if (kms) kms_close(kms);
    kms = NULL;
    screen_dump_finish();
    if (ops && ops->teardown) ops->teardown(priv);
    if (abi >= 2) { fflush(NULL); _exit(status); }
    exit(status);
}

static void host_exit(int status)
{
    host_exit_common(status, NULL);
}

static void host_exitf(int status, const char *fmt, ...)
{
    char message[1536], line[1600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(message, sizeof(message), fmt, ap);
    va_end(ap);
    snprintf(line, sizeof(line), "qdev-host: %s\n", message);
    host_exit_common(status, line);
}

/* SIGTERM must arm a deadline even when the main loop is already blocked in
 * an unrelated logger. A signal-safe eventfd write wakes the independent
 * watchdog and the main loop separately; no stdio runs in the handler. */
static volatile sig_atomic_t term_main_fd = -1, term_watch_fd = -1;
static int term_dispatched;

static void term_signal(int signo)
{
    uint64_t one = 1;
    int saved = errno;
    if (term_main_fd >= 0) (void)write((int)term_main_fd, &one, sizeof(one));
    if (term_watch_fd >= 0) (void)write((int)term_watch_fd, &one, sizeof(one));
    errno = saved;
}

static struct timespec term_deadline;

static void *term_hard_guard(void *unused)
{
    int r;
    do { r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &term_deadline, NULL); } while (r == EINTR);
    if (r || !__atomic_load_n(&term_dispatched, __ATOMIC_ACQUIRE)) _exit(EXIT_FAILURE);
    return NULL;
}

static void *term_watchdog(void *unused)
{
    struct pollfd p = { .fd = (int)term_watch_fd, .events = POLLIN };
    struct timespec report_at;
    pthread_t guard;
    uint64_t value;
    int r, ms = 20000;

    do { r = poll(&p, 1, -1); } while (r < 0 && errno == EINTR);
    if (r <= 0 || read((int)term_watch_fd, &value, sizeof(value)) != sizeof(value)) _exit(EXIT_FAILURE);
#ifdef QDEV_HOST_TEST_FAULTS
    if (getenv("UVG_TEST_SIGNAL_WATCHDOG_SHORT")) ms = 50;
#endif
    if (clock_gettime(CLOCK_MONOTONIC, &term_deadline) != 0) _exit(EXIT_FAILURE);
    term_deadline.tv_sec += ms / 1000;
    term_deadline.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (term_deadline.tv_nsec >= 1000000000L) { term_deadline.tv_nsec -= 1000000000L; term_deadline.tv_sec++; }
    /* A notice is best effort; a second thread enforces the absolute deadline
     * even if its raw write itself stalls. */
    if (pthread_create(&guard, NULL, term_hard_guard, NULL) != 0) _exit(EXIT_FAILURE);
    pthread_detach(guard);
    report_at = term_deadline;
    report_at.tv_nsec -= 5000000L;
    if (report_at.tv_nsec < 0) { report_at.tv_nsec += 1000000000L; report_at.tv_sec--; }
    do { r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &report_at, NULL); } while (r == EINTR);
    if (r || !__atomic_load_n(&term_dispatched, __ATOMIC_ACQUIRE)) {
        qdp_stderr_try_write("qdev-host: termination watchdog expired before teardown\n");
        _exit(EXIT_FAILURE);
    }
    return NULL;
}

static gboolean on_term(gint fd, GIOCondition condition, gpointer data)
{
    uint64_t value;
    (void)read(fd, &value, sizeof(value));
    __atomic_store_n(&term_dispatched, 1, __ATOMIC_RELEASE);
    host_exit(0);
    return G_SOURCE_REMOVE;
}

static void setup_term_signals(void)
{
    struct sigaction sa = { 0 };
    pthread_t thread;

    term_main_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    term_watch_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (term_main_fd < 0 || term_watch_fd < 0 ||
        pthread_create(&thread, NULL, term_watchdog, NULL) != 0) _exit(EXIT_FAILURE);
    pthread_detach(thread);
    if (!g_unix_fd_add((int)term_main_fd, G_IO_IN, on_term, NULL)) _exit(EXIT_FAILURE);
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = term_signal;
    if (sigaction(SIGTERM, &sa, NULL) != 0 || sigaction(SIGINT, &sa, NULL) != 0) _exit(EXIT_FAILURE);
}

/* --------------------------------------------------------------- PPM sink */
static unsigned dump_count;
/* Take an owned copy of the current scanout before the loop can change maps.
 * Output, including atomic publication, is performed by the dump worker. */
static bool submit_scanout(const char *path, screen_dump_done_fn done, void *context)
{
    const qdp_scanout *s = &disp.cur;
    if (!s->enabled || !disp.pix) { errno = ENODATA; return false; }
    if (s->height && s->stride > SIZE_MAX / s->height) { errno = EOVERFLOW; return false; }
    int rs, gs, bs;
    if (!ppm_shifts(s->pixman_format, &rs, &gs, &bs)) return false;
    return screen_dump_submit(path, disp.pix, (size_t)s->stride * s->height,
                              s->width, s->height, s->stride, ppm_byte(rs), ppm_byte(gs), ppm_byte(bs),
                              done, context);
}

static void fb_dump_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)context;
    if (error) LOG("dump: %s: %s", path, strerror(error));
    else LOG("dump: %s (%ux%u)", path, width, height);
}

static void kms_dump_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)width; (void)height; (void)context;
    if (error) LOG("dump: %s: %s", path, strerror(error));
    else LOG("dump: %s (scanned-out buffer)", path);
}

static void dump_ppm(void)
{
    const qdp_scanout *s = &disp.cur;
    if (!s->enabled) { LOG("dump: scanout disabled"); return; }
    g_autofree char *name = g_strdup_printf("%s/qdev-fb-%u.ppm", opt.dump_dir, dump_count++);
    if (submit_scanout(name, fb_dump_done, NULL)) return;
    LOG("dump: %s: %s", name, strerror(errno));
}
static gboolean on_sigusr1(gpointer data)
{
    dump_ppm();
    if (kms) {
        g_autofree char *name = g_strdup_printf("%s/qdev-kms-%u.ppm", opt.dump_dir, dump_count);
        if (!kms_dump_front(kms, name) && errno != ENODATA) LOG("dump: %s: %s", name, strerror(errno));
    }
    return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------- UI size requests
 * A UI asks for a display size (Display1 SetUIInfo, control "uiinfo"): handed
 * to a v3 plugin's ui_info(). Returns its result, or -ENOTSUP when the plugin
 * has none. The scanout follows only when the guest presents at a new size. */
static int host_ui_info(uint32_t w, uint32_t h, uint16_t wmm, uint16_t hmm, const char *from)
{
    if (!v3.ui_info) {
        DBG("ui_info %ux%u from %s ignored: plugin ABI %u has no ui_info", w, h, from, abi);
        return -ENOTSUP;
    }
    qdp_ui_info info = { .size = sizeof(info), .width = w, .height = h, .width_mm = wmm, .height_mm = hmm };
    int r = v3.ui_info(priv, &info);
    LOG("ui_info %ux%u %ux%umm from %s: %s", w, h, wmm, hmm, from,
        r == 0 ? "queued" : r == QDP_UI_INFO_UNCHANGED ? "unchanged" : strerror(r < 0 ? -r : EINVAL));
    return r;
}

/* ------------------------------------------------- control socket (--control)
 * Line protocol on a unix stream socket, one reply line per command, for test
 * harnesses (QMP screendump cannot see the display of an external device):
 *   screendump FILE  wait for the next presented frame (at most 1 s), write the
 *                    scanout as PPM P6 -> "ok <seq> <w>x<h>"
 *   frame            -> "ok <seq> <w>x<h> stride <n> format 0x<pixman>" or "ok <seq> off"
 *   stats            -> "ok key=value ..."
 *   uiinfo W H [WMM HMM]  ask for a W x H display (pixels; optional physical
 *                    size in mm) -> "ok queued WxH", "ok unchanged WxH" (same as
 *                    the last accepted request) or "err <reason>"; "frame"
 *                    shows the size once the guest presents at it
 *   core [--vm-stopped|--vm-paused] [--quiesced] LINE  LINE to the plugin's
 *                    qdp v5 control() -> "ok <text>" / "err <text>" (see core_command)
 * Errors: "err <reason>". A client's commands are answered in order: while its
 * screendump waits, its later lines stay queued. */
/* busy: a reload with the guest's vCPUs stopped is answering later (reload_job_t); eof: the client
 * half-closed (as `echo CMD | socat - UNIX-CONNECT:SOCK` does) while a reply was still owed: it is
 * kept until that reply is sent. */
typedef struct ctl_shot_job ctl_shot_job_t;
typedef struct { int fd; guint watch; GString *in; char *shot; guint shot_timer; bool busy, eof; ctl_shot_job_t *shot_job; } ctl_t;
struct ctl_shot_job { ctl_t *client; uint64_t seq; uint32_t width, height; int error; };
static GPtrArray *ctls;
static double last_present_t;

static void ctl_reply(ctl_t *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ctl_reply(ctl_t *c, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    g_autofree char *body = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *line = g_strconcat(body, "\n", NULL);
    if (send(c->fd, line, strlen(line), MSG_NOSIGNAL) < 0) DBG("control: send: %s", strerror(errno));
}
static bool ctl_shots_pending(void)
{
    for (guint i = 0; ctls && i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (c->shot && !c->shot_job) return true;
    }
    return false;
}
static void ctl_process(ctl_t *c);
static void ctl_free(ctl_t *c);
/* after a deferred reply: run the queued lines; a half-closed client goes once nothing is owed */
static void ctl_resume(ctl_t *c)
{
    ctl_process(c);
    if (c->eof && !c->shot && !c->busy) ctl_free(c);
}
/* The worker only fills error and schedules completion; it never touches the
 * client. The loop may forget a disconnected client while the snapshot writes. */
static gboolean ctl_shot_complete(gpointer data)
{
    ctl_shot_job_t *job = data;
    ctl_t *c = job->client;
    if (c) {
        c->shot_job = NULL;
        if (job->error) ctl_reply(c, "err %s: %s", c->shot, strerror(job->error));
        else ctl_reply(c, "ok %" PRIu64 " %ux%u", job->seq, job->width, job->height);
        g_clear_pointer(&c->shot, g_free);
        ctl_resume(c);
    }
    g_free(job);
    return G_SOURCE_REMOVE;
}
static void ctl_shot_worker_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)path; (void)width; (void)height;
    ctl_shot_job_t *job = context;
    job->error = error;
    g_idle_add_full(G_PRIORITY_DEFAULT, ctl_shot_complete, job, NULL);
}
static void ctl_shot_done(ctl_t *c)
{
    const qdp_scanout *s = &disp.cur;
    if (c->shot_timer) { g_source_remove(c->shot_timer); c->shot_timer = 0; }
    if (!s->enabled) ctl_reply(c, "err scanout off");
    else {
        ctl_shot_job_t *job = g_try_new0(ctl_shot_job_t, 1);
        if (job) {
            job->client = c; job->seq = disp.seq; job->width = s->width; job->height = s->height;
            c->shot_job = job;
            if (submit_scanout(c->shot, ctl_shot_worker_done, job)) return;
            int error = errno;
            c->shot_job = NULL;
            g_free(job);
            errno = error;
        } else errno = ENOMEM;
        ctl_reply(c, "err %s: %s", c->shot, strerror(errno));
    }
    g_clear_pointer(&c->shot, g_free);
    ctl_resume(c);
}
static gboolean ctl_shot_timeout(gpointer data)
{
    ctl_t *c = data;
    c->shot_timer = 0;               /* idle: take what is there */
    ctl_shot_done(c);
    return G_SOURCE_REMOVE;
}
/* a frame went to the sinks: complete the screendumps that waited for it */
static void disp_presented(uint64_t seq)
{
    disp.seq = seq; last_present_t = now_s();
    if (!ctls) return;
    g_autoptr(GPtrArray) done = g_ptr_array_new();
    for (guint i = 0; i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (c->shot && !c->shot_job) g_ptr_array_add(done, c);
    }
    for (guint i = 0; i < done->len; i++) ctl_shot_done(g_ptr_array_index(done, i));
}
/* ------------------------------------------- reload with the guest's vCPUs stopped (--vm-qmp)
 * The backend reload runs on this main loop, which also serves the guest's BAR0 (vfu_run_ctx), so
 * every MMIO the running guest issues during the reload waits for it.  Stock QEMU's vfio-user client
 * gives up on a reply after 5 s (x-msg-timeout) and hands the guest all-ones instead: a hand-over
 * that took 6 s under host load turned DISPLAY_IRQ into 0xffffffff and panicked the guest kext
 * (apple-virgl evidence/runs/reload-debts-20261119, debt D-GUEST-ISR-SIGNALDISPLAYS).
 * Reference: the PGDevice suspend/resume this hand-over ports (-[_PGDevice willSuspend]
 * 7ffb1403b340, finishSuspend 7ffb1403b41c, willResumeWithSuspendState:error: 7ffb1403b756,
 * didResume 7ffb1403bad8; ParavirtualizedGraphics 26.2) runs with the VM's vCPUs stopped
 * (Virtualization.framework saves and restores a paused VM), and its register file never waits
 * for it: -[_PGDevice mmioReadAtOffset:] 7ffb1403722a / mmioWriteAtOffset:value: 7ffb14038919 are
 * plain ivar accesses with no _runState gate.  So a reload under an attached guest runs only with
 * the guest's vCPUs stopped: with --vm-qmp this host stops them itself (query-status, stop), keeps
 * serving BAR0 until the stop is answered (a vCPU waiting for an MMIO reply must get it before it
 * can stop), reloads, and continues them (cont) only if they were running; or the caller states
 * that it stopped them (reload ... --vm-paused).  The QMP exchange runs in a worker thread on its
 * own short connection to the monitor (a QEMU QMP socket serves one client at a time, so it must
 * not be the --qemu-qmp input relay's monitor). */
typedef struct core_req core_req_t;
typedef struct {
    ctl_t *c;
    char *path;                      /* the backend path, or the core command line of a --vm-stopped "core" */
    uint32_t flags;
    int fd;
    bool was_running, stopped, cont_ok;
    bool outcome_seen, kept_stopped;
    qdp_reload_outcome_v1 outcome;
    bool stop_lost;                  /* stop sent, its reply lost, the guest then found paused on the same monitor */
    bool stop_unknown, cont_unknown; /* sent, reply lost, and the guest's state could not be established */
    pid_t mon_pid;                   /* the monitor's identity at the first connect (SO_PEERCRED), 0: unknown */
    int r;
    char err[256];
    double t0, t_stopped, t_reloaded;
    char *refusal;                   /* a reload refused after a stop that was applied: answered after the cont */
    core_req_t *core;                /* a "core --vm-stopped" request instead of a reload (qdp v5 control) */
} reload_job_t;
static reload_job_t *reload_job;
/* a "core" request (qdp v5 control; see core_command) */
struct core_req {
    ctl_t *c;                        /* NULL once the client is gone */
    char *line;
    uint32_t flags;                  /* QDP_CONTROL_VM_STOPPED from --vm-paused or a stop job */
    bool quiesce;
    qdp_control_reply_outcome_v1 reply; /* base layout is unchanged; lives through an async reply */
    bool outcome_seen, bad_outcome;
    qdp_reload_outcome_v1 outcome;
    int status;
    char *text;
    reload_job_t *job;               /* the vCPU stop of --vm-stopped */
};

static void reload_job_forget_ctl(ctl_t *c) { if (reload_job && reload_job->c == c) reload_job->c = NULL; }

/* The outcome of one QMP command (UD1-W6 r4, ruling 20261203T131554Z item 2): only a reply or a send that put nothing
 * on the wire is definite; a command that was sent and whose reply never came may have taken effect. */
enum vmqmp_rc {
    VMQMP_OK,          /* "return" */
    VMQMP_REFUSED,     /* "error": the monitor did not apply it */
    VMQMP_NOT_SENT,    /* nothing of it reached the monitor */
    VMQMP_LOST,        /* sent (or partly sent), no reply: applied or not, unknown */
};

G_DEFINE_AUTOPTR_CLEANUP_FUNC(json_object, json_object_put)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(json_tokener, json_tokener_free)

/* A QMP message is one JSON object. Pretty monitors can put newlines inside it. Read only
 * through the end of the object so that the next command can still see the next message. */
static enum vmqmp_rc vmqmp_cmd(reload_job_t *j, const char *cmd, json_object **result)
{
    const char *what = cmd ? cmd : "greeting";
    const char *failure = "cannot allocate JSON decoder";
    g_autoptr(json_tokener) tok = json_tokener_new();
    size_t bytes = 0;
    bool sent = false;

    if (!tok) goto failed;
    json_tokener_set_flags(tok, JSON_TOKENER_STRICT);
    if (cmd) {
        size_t len = strlen(cmd);
        ssize_t w = send(j->fd, cmd, len, MSG_NOSIGNAL);

        sent = w > 0;
        if (w != (ssize_t)len) {
            failure = w < 0 ? strerror(errno) : "short write";
            goto failed;
        }
    }
    while (bytes < 4096) {
        char ch;
        ssize_t r = read(j->fd, &ch, 1);
        enum json_tokener_error error;
        json_object *value;

        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) {
            failure = r < 0 ? strerror(errno) : "monitor closed the connection";
            goto failed;
        }
        bytes++;
        g_autoptr(json_object) message = json_tokener_parse_ex(tok, &ch, 1);
        error = json_tokener_get_error(tok);
        if (error == json_tokener_continue) continue;
        if (error != json_tokener_success || !json_object_is_type(message, json_type_object)) {
            failure = "invalid JSON response";
            goto failed;
        }
        if (json_object_object_get_ex(message, "event", &value)) {
            json_tokener_reset(tok);
            bytes = 0;
            continue;
        }
        if (!cmd && json_object_object_get_ex(message, "QMP", &value) &&
            json_object_is_type(value, json_type_object)) return VMQMP_OK;
        if (cmd && json_object_object_get_ex(message, "error", &value) &&
            json_object_is_type(value, json_type_object)) {
            snprintf(j->err, sizeof(j->err), "QMP %.*s: %.180s", (int)MIN(strcspn(what, "\n"), 40), what,
                     json_object_to_json_string_ext(value, JSON_C_TO_STRING_PLAIN));
            return VMQMP_REFUSED;
        }
        if (cmd && json_object_object_get_ex(message, "return", &value)) {
            if (result) *result = json_object_get(value);
            return VMQMP_OK;
        }
        failure = "unexpected QMP message";
        goto failed;
    }
    failure = "QMP message exceeds 4096 bytes";

failed:
    snprintf(j->err, sizeof(j->err), "QMP %.*s: %s", (int)MIN(strcspn(what, "\n"), 40), what, failure);
    return sent ? VMQMP_LOST : VMQMP_NOT_SENT;
}

/* The monitor's socket path, whole: a path sun_path cannot hold is refused, never truncated (a truncated path names
 * another endpoint).  NULL with the reason in j->err. */
static const char *vmqmp_path(reload_job_t *j, struct sockaddr_un *a)
{
    const char *path = g_str_has_prefix(opt.vm_qmp, "unix:") ? opt.vm_qmp + 5 : opt.vm_qmp;
    size_t len = strlen(path);

    if (!len || len >= sizeof(a->sun_path)) {
        snprintf(j->err, sizeof(j->err), "QMP monitor path '%.120s%s' is %s (a unix socket path holds at most %zu "
                 "bytes): not connected, nothing stopped", path, len > 120 ? "..." : "", len ? "too long" : "empty",
                 sizeof(a->sun_path) - 1);
        return NULL;
    }
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    memcpy(a->sun_path, path, len + 1);
    return path;
}

/* connect (30 s timeouts), greeting, qmp_capabilities; the monitor's peer pid in *pid (0 when unknown).  fd or -1. */
static int vmqmp_open(reload_job_t *j, pid_t *pid)
{
    struct sockaddr_un a;
    struct timeval tv = { .tv_sec = 30 };          /* vCPUs leave KVM_RUN within ms; a stuck monitor fails the reload */
    struct ucred cr;
    socklen_t crl = sizeof(cr);
    const char *path = vmqmp_path(j, &a);
    int fd;

    *pid = 0;
    if (!path) return -1;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        snprintf(j->err, sizeof(j->err), "QMP %s: %s", path, strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &crl) == 0 && crl == sizeof(cr)) *pid = cr.pid;
    int old = j->fd;
    j->fd = fd;
    if (vmqmp_cmd(j, NULL, NULL) != VMQMP_OK ||
        vmqmp_cmd(j, "{\"execute\":\"qmp_capabilities\"}\n", NULL) != VMQMP_OK) {
        j->fd = old;
        close(fd);
        return -1;
    }
    j->fd = old;
    return fd;
}

enum vmqmp_state {
    VMQMP_UNKNOWN, VMQMP_RUNNING, VMQMP_PAUSED, VMQMP_PRELAUNCH, VMQMP_OTHER,
};

/* QEMU qapi/run-state.json: StatusInfo has both a bool and a RunState. Only
 * 'paused' can be the result of our stop. Keep other nonrunning reasons distinct. */
static enum vmqmp_state vmqmp_query_state(reload_job_t *j)
{
    g_autoptr(json_object) result = NULL;
    json_object *running, *status;
    const char *name;
    bool is_running;

    if (vmqmp_cmd(j, "{\"execute\":\"query-status\"}\n", &result) != VMQMP_OK) return VMQMP_UNKNOWN;
    if (!json_object_object_get_ex(result, "running", &running) ||
        !json_object_is_type(running, json_type_boolean) ||
        !json_object_object_get_ex(result, "status", &status) ||
        !json_object_is_type(status, json_type_string)) goto invalid;
    name = json_object_get_string(status);
    is_running = strcmp(name, "running") == 0;
    if (strlen(name) != (size_t)json_object_get_string_len(status) ||
        is_running != (bool)json_object_get_boolean(running)) goto invalid;
    if (is_running) return VMQMP_RUNNING;
    if (strcmp(name, "paused") == 0) return VMQMP_PAUSED;
    snprintf(j->err, sizeof(j->err), "QMP query-status reported VM state %.100s", name);
    return strcmp(name, "prelaunch") == 0 ? VMQMP_PRELAUNCH : VMQMP_OTHER;

invalid:
    snprintf(j->err, sizeof(j->err), "QMP query-status returned invalid StatusInfo");
    return VMQMP_UNKNOWN;
}

/* Reconcile on the original monitor (same path and peer pid). Keep its new connection
 * only for the running or paused states that can close this bracket. */
static enum vmqmp_state vmqmp_reconcile(reload_job_t *j, const char *what)
{
    char lost[256];
    pid_t pid;
    int fd;
    enum vmqmp_state st;

    snprintf(lost, sizeof(lost), "%s", j->err);
    if (j->fd >= 0) { close(j->fd); j->fd = -1; }
    if (!j->mon_pid) {
        snprintf(j->err, sizeof(j->err), "%.24s reply lost (%.120s); the monitor's identity was not known at connect: "
                 "the guest's state cannot be reconciled", what, lost);
        return VMQMP_UNKNOWN;
    }
    fd = vmqmp_open(j, &pid);
    if (fd < 0) {
        char e[256];
        snprintf(e, sizeof(e), "%s", j->err);
        snprintf(j->err, sizeof(j->err), "%.24s reply lost (%.60s); reconnect to the monitor failed (%.100s)", what,
                 lost, e);
        return VMQMP_UNKNOWN;
    }
    if (pid != j->mon_pid) {
        close(fd);
        snprintf(j->err, sizeof(j->err), "%.24s reply lost (%.120s); the monitor now answering is another process (pid %d, "
                 "was %d)", what, lost, (int)pid, (int)j->mon_pid);
        return VMQMP_UNKNOWN;
    }
    j->fd = fd;
    st = vmqmp_query_state(j);
    if (st != VMQMP_RUNNING && st != VMQMP_PAUSED) {
        char e[256];
        snprintf(e, sizeof(e), "%s", j->err);
        snprintf(j->err, sizeof(j->err), "%.24s unconfirmed (%.60s); same monitor: %.100s",
                 what, lost, e);
        close(j->fd);
        j->fd = -1;
        return st;
    }
    snprintf(j->err, sizeof(j->err), "%.200s", lost);
    return st;
}

static gboolean reload_job_done(gpointer data);
static gboolean reload_job_stopped(gpointer data);

/* Only a confirmed 'paused' state after STOP grants continuation ownership. A lost STOP
 * reply still refuses the plugin operation even if reconciliation qualifies the pause. */
static void *reload_job_stop_thread(void *data)
{
    reload_job_t *j = data;
    enum vmqmp_state st;
    enum vmqmp_rc rc;

    j->fd = vmqmp_open(j, &j->mon_pid);
    if (j->fd < 0) goto done;
    st = vmqmp_query_state(j);
    if (st == VMQMP_PAUSED || st == VMQMP_PRELAUNCH) {
        j->err[0] = 0;
        goto done;
    }
    if (st != VMQMP_RUNNING) goto done;

    j->was_running = true;
    rc = vmqmp_cmd(j, "{\"execute\":\"stop\"}\n", NULL);
    if (rc == VMQMP_LOST) {
        st = vmqmp_reconcile(j, "QMP stop");
    } else if (rc == VMQMP_OK) {
        st = vmqmp_query_state(j);
        if (st == VMQMP_UNKNOWN) st = vmqmp_reconcile(j, "QMP status after stop");
    } else {
        goto done;
    }
    if (st == VMQMP_PAUSED) {
        j->stopped = true;
        j->stop_lost = rc == VMQMP_LOST;
        if (j->stop_lost) {
            snprintf(j->err, sizeof(j->err), "the QMP stop reply was lost and the guest was then found paused on "
                     "the same monitor (pid %d)", (int)j->mon_pid);
        } else {
            j->err[0] = 0;
        }
    } else if (st == VMQMP_RUNNING) {
        snprintf(j->err, sizeof(j->err), "the guest still runs after QMP stop (pid %d): not stopped",
                 (int)j->mon_pid);
    } else if (st == VMQMP_UNKNOWN) {
        j->stop_unknown = true;
    }
done:
    g_idle_add(reload_job_stopped, j);
    return NULL;
}

/* A cont reply alone does not establish that the guest runs: for example QEMU
 * accepts cont in the suspended state without starting vCPUs. Qualify an OK
 * reply with query-status, reconnecting to the same monitor if needed. */
static void *reload_job_cont_thread(void *data)
{
    reload_job_t *j = data;
    enum vmqmp_rc rc = j->fd >= 0 ? vmqmp_cmd(j, "{\"execute\":\"cont\"}\n", NULL) : VMQMP_NOT_SENT;
    enum vmqmp_state st;
    bool running_confirmed = false;

    if (rc == VMQMP_NOT_SENT) {
        if (j->fd < 0) snprintf(j->err, sizeof(j->err), "no monitor connection for cont");
        st = vmqmp_reconcile(j, "QMP cont (not sent)");
        if (st == VMQMP_PAUSED) rc = vmqmp_cmd(j, "{\"execute\":\"cont\"}\n", NULL);
        else if (st == VMQMP_RUNNING) { rc = VMQMP_OK; running_confirmed = true; }
    }
    if (rc == VMQMP_LOST) {
        st = vmqmp_reconcile(j, "QMP cont");
        if (st == VMQMP_RUNNING) {
            LOG("%s %s: the QMP cont reply was lost (%s); the guest runs on the same monitor (pid %d)",
                j->core ? "core" : "reload", j->path, j->err, (int)j->mon_pid);
            rc = VMQMP_OK;
            running_confirmed = true;
        } else if (st == VMQMP_PAUSED) {
            char e[256];
            snprintf(e, sizeof(e), "%s", j->err);
            snprintf(j->err, sizeof(j->err), "the QMP cont reply was lost (%.100s) and the guest is still paused on the "
                     "same monitor", e);
        } else if (st == VMQMP_UNKNOWN) {
            j->cont_unknown = true;
        }
    }
    if (rc == VMQMP_OK && !running_confirmed) {
        st = vmqmp_query_state(j);
        if (st == VMQMP_UNKNOWN) st = vmqmp_reconcile(j, "QMP status after cont");
        if (st != VMQMP_RUNNING) {
            if (st == VMQMP_PAUSED)
                snprintf(j->err, sizeof(j->err), "QMP cont replied OK, but the guest is still paused");
            else if (st == VMQMP_UNKNOWN)
                j->cont_unknown = true;
            rc = VMQMP_REFUSED;
        }
    }
    j->cont_ok = rc == VMQMP_OK;
    g_idle_add(reload_job_done, j);
    return NULL;
}

/* Request ids are allocated on the host main loop and never reused. */
static uint64_t reload_request_counter;
static uint64_t reload_request_id(void)
{
    if (reload_request_counter == UINT64_MAX) return 0;
    return ++reload_request_counter;
}

static void reload_protocol_error(qdp_reload_outcome_v1 *result, uint64_t request_id)
{
    int q = plugin_reload_quarantine ? plugin_reload_quarantine(priv, request_id) : -ENOTSUP;

    *result = (qdp_reload_outcome_v1){
        .size = sizeof(*result), .version = QDP_RELOAD_OUTCOME_VERSION, .request_id = request_id,
        .attempted = 1, .outcome = QDP_RELOAD_DOWN, .details = QDP_RELOAD_DETAIL_PROTOCOL_ERROR,
    };
    if (q) LOG("plugin quarantine could not drain (%d); its owners remain retained", q);
}

static void reload_log_outcome(const qdp_reload_outcome_v1 *result)
{
    if (!result || !result->attempted) return;
    LOG("plugin reload request_id=%" PRIu64 " outcome=%s%s", result->request_id,
        qdp_reload_outcome_name(result->outcome),
        (result->details & QDP_RELOAD_DETAIL_PROTOCOL_ERROR) ? " reason=protocol-error" : "");
}

static void reload_outcome_suffix(char *buf, size_t len, const qdp_reload_outcome_v1 *result)
{
    if (!result || !result->attempted) { if (len) buf[0] = 0; return; }
    snprintf(buf, len, " request_id=%" PRIu64 " outcome=%s%s%s%s", result->request_id,
             qdp_reload_outcome_name(result->outcome),
             (result->details & QDP_RELOAD_DETAIL_PROTOCOL_ERROR) ? " reason=protocol-error" : "",
             (result->details & QDP_RELOAD_DETAIL_LOST) ? " state=lost" : "",
             (result->details & QDP_RELOAD_DETAIL_RESET) ? " reset=1" : "");
}

/* quiesce -> plugin reload -> resume, on this loop; > 0: quiesce refused */
static int reload_run(const char *path, uint32_t flags, qdp_reload_outcome_v1 *result, bool *outcome_seen)
{
    bool did_q = false;
    uint64_t id = plugin_reload_outcome ? reload_request_id() : 0;
    int r;

    *outcome_seen = false;
    if (plugin_reload_outcome && !id) return -EOVERFLOW;
    if (v2.quiesce) {
        if (quiesce_cb(vfu) != 0) return 1;
        did_q = true;
    }
    if (plugin_reload_outcome) {
        *result = (qdp_reload_outcome_v1){ .size = sizeof(*result) };
        r = plugin_reload_outcome(priv, path, flags, id, result);
        if (!qdp_reload_outcome_v1_valid(result, id) ||
            (!r && (!result->attempted || result->outcome != QDP_RELOAD_RELOADED))) {
            reload_protocol_error(result, id);
            r = -EPROTO;
        }
        *outcome_seen = true;
        reload_log_outcome(result);
    } else {
        r = v2.reload(priv, path, flags);
    }
    if (did_q) plugin_resume();
    return r == 0 ? 0 : (r < 0 ? r : -r);
}

static void reload_reply(ctl_t *c, int r, const char *path, uint32_t flags, const char *note,
                         const qdp_reload_outcome_v1 *result)
{
    char outcome[256];

    if (!c) return;
    reload_outcome_suffix(outcome, sizeof(outcome), result);
    if (r == 1) ctl_reply(c, "err quiesce refused");
    else if (r == 0) ctl_reply(c, "ok reloaded %s%s%s%s", path, (flags & QDP_RELOAD_RESET) ? " (reset)" : "", note ? note : "", outcome);
    else {
        /* D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK: the plugin's backend report names why a reload was
         * refused (e.g. the dlopen reason); the errno text alone ("No such file or directory")
         * hid it. */
        char rep[2048], why[640] = "";
        const char *e = (v2.backend_report && v2.backend_report(priv, rep, sizeof(rep)))
                        ? strstr(rep, "last_reload_error='") : NULL;
        if (e) {
            e += strlen("last_reload_error='");
            const char *q = strrchr(e, '\'');
            if (q && q > e) snprintf(why, sizeof(why), " (%.*s)", (int)(q - e), e);
        }
        ctl_reply(c, "err reload: %s%s%s%s", strerror(-r), why, note ? note : "", outcome);
    }
}

/* after the work: continue the vCPUs if this job stopped them, then finish */
static gboolean reload_job_continue(reload_job_t *j)
{
    pthread_t t;
    if (j->stopped && j->outcome_seen && j->outcome.attempted && j->outcome.outcome == QDP_RELOAD_DOWN) {
        j->kept_stopped = true;
        return reload_job_done(j);
    }
    if (!j->stopped) return reload_job_done(j);
    if (pthread_create(&t, NULL, reload_job_cont_thread, j) != 0) { j->cont_ok = false; return reload_job_done(j); }
    pthread_detach(t);
    return G_SOURCE_REMOVE;
}

static void core_dispatch(core_req_t *q);
static void core_req_set(core_req_t *q, int status, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

static gboolean reload_job_stopped(gpointer data)
{
    reload_job_t *j = data;
    j->t_stopped = now_s();
    if (j->err[0]) {
        const char *what = j->core ? "core" : "reload";
        const char *nothing = j->core ? "nothing sent to the plugin" : "nothing reloaded";
        /* the refusal text; a stop that was applied is answered once the continuation has run (reload_job_done) */
        g_autofree char *text = j->stop_lost ?
            g_strdup_printf("%s refused: %s; %s", what, j->err, nothing) :
            j->stop_unknown ?
            g_strdup_printf("%s refused: QMP stop outcome unknown, the guest may be paused: %s; %s", what, j->err, nothing) :
            g_strdup_printf("%s refused: the guest's vCPUs could not be stopped over QMP: %s", what, j->err);
        LOG("%s %s refused before the plugin: %s", what, j->path, text);
        if (j->core) core_req_set(j->core, j->stop_unknown ? -EIO : -EBUSY, "%s", text);
        else if (j->c && !j->stopped) ctl_reply(j->c, "err %s", text);
        else if (j->c) { g_free(j->refusal); j->refusal = g_steal_pointer(&text); }
        j->r = 2;
        return reload_job_continue(j);
    }
    LOG("%s %s: guest vCPUs %s (%.0f ms); %s", j->core ? "core" : "reload", j->path,
        j->was_running ? "stopped over QMP" : "already stopped", (j->t_stopped - j->t0) * 1e3,
        j->core ? "sending it to the plugin" : "reloading");
    if (j->core) {
        core_dispatch(j->core);          /* the plugin's reply continues the job (core_reply_main) */
        return G_SOURCE_REMOVE;
    }
    j->r = reload_run(j->path, j->flags, &j->outcome, &j->outcome_seen);
    j->t_reloaded = now_s();
    return reload_job_continue(j);
}

static void core_req_answer(core_req_t *q);
static gboolean reload_job_done(gpointer data)
{
    reload_job_t *j = data;
    /* the continuation's outcome, for a guest this job stopped */
    g_autofree char *cont = NULL;
    if (j->stopped && !j->kept_stopped && !j->cont_ok)
        cont = j->cont_unknown ?
            g_strdup_printf("QMP cont outcome unknown, the guest may still be paused (%s)", j->err) :
            g_strdup_printf("the guest's vCPUs could not be continued over QMP (%s)", j->err);
    if (j->stopped) {
        if (j->kept_stopped) LOG("%s %s: guest vCPUs kept stopped because the device is down", j->core ? "core" : "reload", j->path);
        else if (cont) LOG("%s %s: QMP cont FAILED: %s", j->core ? "core" : "reload", j->path, cont);
        else LOG("%s %s: guest vCPUs continued after %.0f ms stopped", j->core ? "core" : "reload", j->path,
                 (now_s() - j->t_stopped) * 1e3);
    }
    /* the job's ownership of the guest's QMP stop ends here, BEFORE the client's queued lines run (ctl_resume /
     * core_req_answer): a bracketed line behind a completed job must not see it as busy */
    if (reload_job == j) reload_job = NULL;
    if (j->fd >= 0) { close(j->fd); j->fd = -1; }
    if (j->core) {
        core_req_t *q = j->core;
        if (j->kept_stopped) {
            g_autofree char *old = g_strdup(q->text ? q->text : "core failed");
            core_req_set(q, q->status, "%s; vCPUs kept stopped", old);
        } else if (j->r == 2 && j->stopped) {
            /* refused after a stop that was applied (its reply lost): the refusal names the continuation */
            g_autofree char *t = g_strdup_printf("%s; %s", q->text ? q->text : "core refused",
                                                 cont ? cont : "the guest's vCPUs were continued");
            core_req_set(q, cont ? -EIO : q->status, "%s", t);
        } else if (cont && j->r != 2) {
            core_req_set(q, -EIO, "core: %s, but %s", q->status == 0 ? "command done" : "command failed", cont);
        }
        q->job = NULL;
        g_free(j->refusal); g_free(j->path); g_free(j);
        core_req_answer(q);
        return G_SOURCE_REMOVE;
    }
    if (j->r == 2) {
        if (j->c && j->refusal)
            ctl_reply(j->c, "err %s; %s", j->refusal, cont ? cont : "the guest's vCPUs were continued");
    } else if (cont) {
        if (j->c) ctl_reply(j->c, "err reload: %s, but %s", j->r == 0 ? "backend reloaded" : "backend reload failed", cont);
    } else {
        g_autofree char *note = j->kept_stopped ? g_strdup(" (vCPUs kept stopped)") :
            g_strdup_printf(" (vCPUs %s %.0f ms)", j->was_running ? "stopped" : "already stopped",
                            (now_s() - j->t_stopped) * 1e3);
        reload_reply(j->c, j->r, j->path, j->flags, note, j->outcome_seen ? &j->outcome : NULL);
    }
    ctl_t *c = j->c;
    g_free(j->refusal); g_free(j->path); g_free(j);
    if (c) { c->busy = false; ctl_resume(c); }
    return G_SOURCE_REMOVE;
}

static void reload_job_start(ctl_t *c, const char *path, uint32_t flags)
{
    reload_job_t *j = g_new0(reload_job_t, 1);
    pthread_t t;
    j->c = c; j->path = g_strdup(path); j->flags = flags; j->fd = -1; j->t0 = now_s();
    reload_job = j;
    c->busy = true;                          /* this client's later lines wait for the reply */
    if (pthread_create(&t, NULL, reload_job_stop_thread, j) != 0) {
        snprintf(j->err, sizeof(j->err), "thread: %s", strerror(errno));
        reload_job_stopped(j);
        return;
    }
    pthread_detach(t);
}

/* ------------------------------------------- generic control passthrough (qdp v5 control, UD-1 L9c)
 * "core [--vm-stopped|--vm-paused] [--quiesced] LINE": LINE goes to the plugin's control() as it is; this host parses
 * no verb of it.  The plugin replies once, from any thread, before or after control() returns; the reply is moved to
 * this main loop (g_idle_add, thread-safe) and written as "ok TEXT" / "err TEXT", on one line, the text cut at
 * QDP_CONTROL_REPLY_MAX - 1 bytes.  The client's later lines wait for it (one request in flight per client, as for a
 * reload); other clients and the device keep being served meanwhile.  The brackets are opt-in:
 *   --quiesced    quiesce before the call and resume right after it returns, as reload does (the main loop does not
 *                 serve the vfio-user socket inside the call); a quiesced command does its device work in the call;
 *   --vm-stopped  under an attached guest, stop its vCPUs over --vm-qmp first (the reload job's QMP stop) and continue
 *                 them once the reply has arrived; with no guest attached there is nothing to stop;
 *   --vm-paused   the caller states that it stopped the vCPUs itself.
 * The plugin sees the resulting state in its QDP_CONTROL_* flags. */
static GPtrArray *core_reqs;

static void core_req_set(core_req_t *q, int status, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    g_free(q->text);
    q->text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    q->status = status;
}
static void core_req_forget_ctl(ctl_t *c)
{
    for (guint i = 0; core_reqs && i < core_reqs->len; i++) {
        core_req_t *q = g_ptr_array_index(core_reqs, i);
        if (q->c == c) q->c = NULL;
    }
}
static void core_req_free(core_req_t *q)
{
    g_ptr_array_remove(core_reqs, q);
    g_free(q->line); g_free(q->text); g_free(q);
}
/* write the reply and release the client */
static void core_req_answer(core_req_t *q)
{
    ctl_t *c = q->c;
    if (c) {
        char outcome[256];
        reload_outcome_suffix(outcome, sizeof(outcome), q->outcome_seen ? &q->outcome : NULL);
        if (q->status == 0) ctl_reply(c, "ok %s%s", q->text ? q->text : "", outcome);
        else ctl_reply(c, "err %s%s", q->text && *q->text ? q->text : strerror(q->status < 0 ? -q->status : EIO), outcome);
        c->busy = false;
    }
    core_req_free(q);
    if (c) ctl_resume(c);
}
static gboolean core_reply_main(gpointer data)
{
    core_req_t *q = data;
    if (q->bad_outcome) {
        reload_protocol_error(&q->outcome, q->reply.request_id);
        core_req_set(q, -EPROTO, "reload protocol error; device is down");
    }
    if (q->outcome_seen) reload_log_outcome(&q->outcome);
    if (q->job) {                    /* --vm-stopped: continue the vCPUs first */
        q->job->t_reloaded = now_s();
        q->job->outcome_seen = q->outcome_seen;
        q->job->outcome = q->outcome;
        return reload_job_continue(q->job);
    }
    core_req_answer(q);
    return G_SOURCE_REMOVE;
}
/* the plugin's reply, from any of its threads */
static void core_reply_fn(void *host, int status, const char *text)
{
    core_req_t *q = host;
    char *t = g_strndup(text ? text : "", QDP_CONTROL_REPLY_MAX - 1);
    for (char *p = t; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    q->text = t;
    q->status = status > 0 ? -status : status;
    g_idle_add(core_reply_main, q);
}

static void core_reply_outcome_fn(void *host, int status, const char *text, const qdp_reload_outcome_v1 *result)
{
    core_req_t *q = host;

    q->outcome_seen = true;
    q->bad_outcome = !qdp_reload_outcome_v1_valid(result, q->reply.request_id) ||
                     (!status && (!result->attempted || result->outcome != QDP_RELOAD_RELOADED));
    if (!q->bad_outcome) q->outcome = *result;
    core_reply_fn(host, status, text);
}

static void core_dispatch(core_req_t *q)
{
    uint32_t flags = q->flags | (attached ? QDP_CONTROL_ATTACHED : QDP_CONTROL_VM_STOPPED);
    uint64_t id = plugin_reload_outcome ? reload_request_id() : 0;
    int r;

    if (plugin_reload_outcome && !id) {
        core_req_set(q, -EOVERFLOW, "reload request id space exhausted");
        g_idle_add(core_reply_main, q);
        return;
    }
    if (q->quiesce) {
        /* QUIESCED states a quiesce that happened: a plugin without the (optional) quiesce op cannot be bracketed */
        if (!v2.quiesce) {
            core_req_set(q, -ENOTSUP, "--quiesced refused: the plugin has no quiesce operation");
            g_idle_add(core_reply_main, q);
            return;
        }
        if (quiesce_cb(vfu) != 0) {
            core_req_set(q, -EBUSY, "quiesce refused");
            g_idle_add(core_reply_main, q);
            return;
        }
        flags |= QDP_CONTROL_QUIESCED;
    }
    q->reply = (qdp_control_reply_outcome_v1){
        .base = { .size = plugin_reload_outcome ? sizeof(q->reply) : sizeof(q->reply.base), .host = q, .fn = core_reply_fn },
        .version = QDP_RELOAD_OUTCOME_VERSION, .request_id = id, .fn_outcome = core_reply_outcome_fn,
    };
    r = v5.control(priv, q->line, flags, &q->reply.base);
    if (q->quiesce) plugin_resume();
    if (r != 0) {                    /* refused: the plugin never calls the reply */
        core_req_set(q, r < 0 ? r : -r, "%s", strerror(r < 0 ? -r : r));
        g_idle_add(core_reply_main, q);
    }
}
static void core_command(ctl_t *c, char *line)
{
    static const char usage[] = "err usage: core [--vm-stopped|--vm-paused] [--quiesced] LINE";
    bool vm_stop = false, vm_paused = false, quiesce = false;
    char *p = line;
    for (;;) {
        size_t n;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "--", 2)) break;
        n = strcspn(p, " \t");
        if (n == 12 && !strncmp(p, "--vm-stopped", n)) vm_stop = true;
        else if (n == 11 && !strncmp(p, "--vm-paused", n)) vm_paused = true;
        else if (n == 10 && !strncmp(p, "--quiesced", n)) quiesce = true;
        else { ctl_reply(c, "%s (unknown option %.*s)", usage, (int)n, p); return; }
        p += n;
    }
    if (!*p || (vm_stop && vm_paused)) { ctl_reply(c, "%s", usage); return; }
    if (!v5.control) { ctl_reply(c, "err plugin has no control (ABI %u)", abi); return; }
    if (vm_stop && attached && !opt.vm_qmp) {
        LOG("core %s refused: --vm-stopped under an attached guest needs --vm-qmp", p);
        ctl_reply(c, "err core refused: a vfio-user client (guest) is attached and --vm-stopped needs qdev-host's "
                  "--vm-qmp PATH (or stop the VM and give --vm-paused)");
        return;
    }
    /* Reload ownership is exclusive while a reload or a --vm-stopped job holds the guest's QMP stop: a bracketed
     * line (quiesce, vCPU stop or the operator's paused declaration) could reload or quiesce inside another owner's
     * bracket, so it waits for that job like the reload verb does.  A plain line touches no bracket and passes. */
    if ((vm_stop || vm_paused || quiesce) && reload_job) {
        ctl_reply(c, "err core busy: a reload or another --vm-stopped command is in progress");
        return;
    }
    core_req_t *q = g_new0(core_req_t, 1);
    q->c = c; q->line = g_strdup(p); q->quiesce = quiesce;
    if (vm_paused) q->flags |= QDP_CONTROL_VM_STOPPED;
    if (!core_reqs) core_reqs = g_ptr_array_new();
    g_ptr_array_add(core_reqs, q);
    c->busy = true;                  /* this client's later lines wait for the reply */
    if (vm_stop && attached) {
        reload_job_t *j = g_new0(reload_job_t, 1);
        pthread_t t;
        j->core = q; j->path = g_strdup(p); j->fd = -1; j->t0 = now_s();
        q->job = j; q->flags |= QDP_CONTROL_VM_STOPPED;
        reload_job = j;
        if (pthread_create(&t, NULL, reload_job_stop_thread, j) != 0) {
            snprintf(j->err, sizeof(j->err), "thread: %s", strerror(errno));
            reload_job_stopped(j);
            return;
        }
        pthread_detach(t);
        return;
    }
    core_dispatch(q);
}

static void ctl_command(ctl_t *c, char *line)
{
    const qdp_scanout *s = &disp.cur;
    if (!*line) return;
    if (!strncmp(line, "screendump", 10) && (line[10] == ' ' || line[10] == 0)) {
        char *path = g_strstrip(line + 10);
        if (!*path) { ctl_reply(c, "err usage: screendump FILE"); return; }
        c->shot = g_strdup(path);
        c->shot_timer = g_timeout_add(1000, ctl_shot_timeout, c);
    } else if (!strcmp(line, "frame")) {
        if (s->enabled) ctl_reply(c, "ok %" PRIu64 " %ux%u stride %u format 0x%08x", disp.seq, s->width, s->height, s->stride, s->pixman_format);
        else ctl_reply(c, "ok %" PRIu64 " off", disp.seq);
    } else if (!strcmp(line, "stats")) {
        struct rusage ru; getrusage(RUSAGE_SELF, &ru);
        ctl_reply(c, "ok seq=%" PRIu64 " mode=%ux%u frames=%" PRIu64 " frame_calls=%" PRIu64 " ticks=%" PRIu64 " damaged=%" PRIu64
                  " idle_s=%.1f irqs=%" PRIu64 " irqs_dropped=%" PRIu64 " dma_regions=%u dma_mib=%" PRIu64 " dma_maps=%" PRIu64
                  " dma_unmaps=%" PRIu64 " quiesce=%" PRIu64 " cursor_calls=%" PRIu64 " cursor_sent=%" PRIu64 " listeners=%u"
                  " attached=%d cpu_s=%.2f",
                  disp.seq, s->enabled ? s->width : 0, s->enabled ? s->height : 0, hstat.frames,
                  __atomic_load_n(&hstat.frame_calls, __ATOMIC_RELAXED), tstat.ticks, tstat.damaged,
                  last_present_t ? now_s() - last_present_t : -1.0,
                  __atomic_load_n(&hstat.irq_ok, __ATOMIC_RELAXED), __atomic_load_n(&hstat.irq_drop, __ATOMIC_RELAXED),
                  dma_map ? g_hash_table_size(dma_map) : 0, dma_bytes >> 20, hstat.dma_maps, hstat.dma_unmaps, hstat.quiesce,
                  __atomic_load_n(&hstat.cursor_calls, __ATOMIC_RELAXED), hstat.cursor_sent, listeners->len, attached,
                  ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6);
    } else if (!strncmp(line, "uiinfo", 6) && (line[6] == ' ' || line[6] == 0)) {
        uint32_t v[4] = { 0, 0, 0, 0 };
        int n = 0;
        bool ok = true;
        char *save = NULL;
        for (char *t = strtok_r(line + 6, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
            char *end; unsigned long x;
            errno = 0; x = strtoul(t, &end, 10);
            if (n >= 4 || errno || end == t || *end || x > (n < 2 ? 0xffffffffUL : 0xffffUL)) { ok = false; break; }
            v[n++] = (uint32_t)x;
        }
        if (!ok || (n != 2 && n != 4)) { ctl_reply(c, "err usage: uiinfo W H [WMM HMM]"); return; }
        int r = host_ui_info(v[0], v[1], (uint16_t)v[2], (uint16_t)v[3], "control");
        if (r == 0) ctl_reply(c, "ok queued %ux%u", v[0], v[1]);
        else if (r == QDP_UI_INFO_UNCHANGED) ctl_reply(c, "ok unchanged %ux%u", v[0], v[1]);
        else if (r == -ENOTSUP && !v3.ui_info) ctl_reply(c, "err plugin has no ui_info (ABI %u)", abi);
        else ctl_reply(c, "err %ux%u refused: %s", v[0], v[1], strerror(r < 0 ? -r : EINVAL));
    } else if (!strcmp(line, "abi")) {
        /* Report the FROZEN envelope/transport version (qdp.h v3 abi_tag), NOT
         * the feature command set. An updater compares this across a bundle
         * swap to decide warm-swap vs reboot-required. */
        if (abi >= 3 && v2.abi_tag)
            ctl_reply(c, "ok envelope=%s plugin=%s version=%s qdp_abi=%u",
                      v2.abi_tag(priv), ops->name ? ops->name : "?",
                      ops->version ? ops->version : "?", abi);
        else
            ctl_reply(c, "ok envelope=(none) plugin=%s version=%s qdp_abi=%u",
                      ops->name ? ops->name : "?", ops->version ? ops->version : "?", abi);
    } else if (!strncmp(line, "swap", 4) && (line[4] == ' ' || line[4] == 0)) {
        /* Warm-swap the plugin's VARIABLE backing in process (quiesce -> swap
         * -> resume). The vfio-user connection and the device envelope stay
         * up; the guest sees the new backing after its next re-handshake,
         * which a device reset (FLR / virtio reset / hot-replug) triggers. */
        char *arg = g_strstrip(line + 4);
        if (!(abi >= 3 && v2.swap)) { ctl_reply(c, "err swap unsupported by plugin"); return; }
        if (reload_job) { ctl_reply(c, "err swap busy: a reload is in progress"); return; }
        bool did_q = false;
        if (v2.quiesce) {
            if (quiesce_cb(vfu) != 0) { ctl_reply(c, "err quiesce refused"); return; }
            did_q = true;
        }
        int r = v2.swap(priv, arg);
        if (did_q) plugin_resume();
        if (r == 0) ctl_reply(c, "ok swapped %s", *arg ? arg : "(default)");
        else ctl_reply(c, "err swap: %s", strerror(r < 0 ? -r : r));
    } else if (!strncmp(line, "reload", 6) && (line[6] == ' ' || line[6] == 0)) {
        /* In-process REAL-backend reload (v4): quiesce -> destroy the live
         * backend Session and re-create it on a freshly loaded, co-resident
         * backend build, re-adopting device state -> resume.  The vfio-user
         * connection and the device envelope stay up (stock QEMU, device
         * BOUND).  "reload PATH [--reset] [--allow-guest-gpu-loss]"; --reset arms the in-place device-
         * reset re-handshake.  On failure the device may be left down: the
         * caller (qdevctl) rolls back by reloading the previous backend. */
        uint32_t flags = 0;
        bool allow_gpu_loss = false, allow_unflushed = false, vm_paused = false, bad = false;
        char *arg = NULL, *save = NULL;
        for (char *t = strtok_r(line + 6, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
            if (!strcmp(t, "--reset")) flags |= QDP_RELOAD_RESET;
            else if (!strcmp(t, "--allow-guest-gpu-loss")) allow_gpu_loss = true;
            else if (!strcmp(t, "--allow-unflushed")) allow_unflushed = true;
            else if (!strcmp(t, "--vm-paused")) vm_paused = true;
            else if (t[0] == '-' || arg) bad = true;
            else arg = t;
        }
        if (!(abi >= 4 && v2.reload)) { ctl_reply(c, "err reload unsupported by plugin"); return; }
        if (bad || !arg) { ctl_reply(c, "err usage: reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused]"); return; }
        /* Guard (debt RELOAD-LIVE-REINIT): the re-created backend Session does not carry the
         * device state the guest programmed into the old one (protocol, FIFOs, tasks/channels),
         * so a reload under an attached guest leaves the guest GPU hung (IOAccel GPU-restart
         * loop, frozen scanout; apple-virgl evidence/runs/reload-deadlock-20261118T2110Z).
         * Refuse it while a vfio-user client is attached unless the operator accepts that loss
         * explicitly.  Checked before the quiesce: a refused reload touches nothing. */
        /* The backend reports state_handover=1 when its live Session can be suspended and
         * a resuming build re-adopts the guest-programmed device state (PGDevice
         * suspend/resume port, DSGP v2 blob; a refusing new build rolls back to the old
         * one with the same state), and handover_flush=1 once that suspend also writes
         * every GPU-written resource back to its guest backing (reference finishSuspend
         * flushResources).  Only the full hand-over makes a plain transparent reload
         * (no --reset) safe under an attached guest.  A hand-over without the flush may
         * lose GPU-private contents written since the guest's last synchronize: it needs
         * --allow-unflushed (or --allow-guest-gpu-loss, which accepts more). */
        bool handover = false, handover_flush = false;
        if (attached && !(flags & QDP_RELOAD_RESET) && abi >= 4 && v2.backend_report) {
            char rep[2048];
            if (v2.backend_report(priv, rep, sizeof(rep))) {
                handover = strstr(rep, " state_handover=1 ") != NULL;
                handover_flush = handover && strstr(rep, " handover_flush=1 ") != NULL;
            }
        }
        if (attached && handover && !handover_flush && !allow_unflushed && !allow_gpu_loss) {
            LOG("reload %s refused: a vfio-user client (guest) is attached and the backend hands the "
                "device state over without flushing GPU-written resources (GPU-private contents written "
                "since the guest's last synchronize may be lost); --allow-unflushed overrides", arg);
            ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached; the backend state "
                      "hand-over does not flush GPU-written resources yet (GPU-private contents written "
                      "since the last guest synchronize may be lost); add --allow-unflushed to accept that");
            return;
        }
        if (attached && !allow_gpu_loss && !handover) {
            LOG("reload %s refused: a vfio-user client (guest) is attached and an in-process reload "
                "leaves the guest GPU uninitialized (RELOAD-LIVE-REINIT); --allow-guest-gpu-loss overrides", arg);
            ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached; an in-process reload "
                      "leaves the guest GPU uninitialized (RELOAD-LIVE-REINIT); add --allow-guest-gpu-loss to override");
            return;
        }
        if (attached && handover)
            LOG("reload %s under an attached guest: backend state hand-over (suspend/resume)%s", arg,
                handover_flush ? "" : ", UNFLUSHED (--allow-unflushed/--allow-guest-gpu-loss given)");
        if (attached && !handover) LOG("reload %s under an attached guest: --allow-guest-gpu-loss given", arg);
        if (reload_job) { ctl_reply(c, "err reload busy: another reload is in progress"); return; }
        /* The guest's MMIO must never wait for the reload (see reload_job_t): stop its vCPUs first. */
        if (attached && !vm_paused) {
            if (!opt.vm_qmp) {
                LOG("reload %s refused: a vfio-user client (guest) is attached and its vCPUs are running: its MMIO "
                    "would wait for the whole reload (stock vfio-user gives up after 5 s and the guest reads all-ones); "
                    "start qdev-host with --vm-qmp or stop the VM and add --vm-paused", arg);
                ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached and its vCPUs are running "
                          "(its MMIO would wait for the whole reload); start qdev-host with --vm-qmp PATH, or stop the "
                          "VM and add --vm-paused");
                return;
            }
            reload_job_start(c, arg, flags);
            return;
        }
        qdp_reload_outcome_v1 outcome;
        bool outcome_seen;
        int r = reload_run(arg, flags, &outcome, &outcome_seen);
        reload_reply(c, r, arg, flags, NULL, outcome_seen ? &outcome : NULL);
    } else if (!strcmp(line, "backend")) {
        /* Backend health/identity report for the reload health-gate (v4). */
        char buf[4096];
        if (abi >= 4 && v2.backend_report && v2.backend_report(priv, buf, sizeof(buf)))
            ctl_reply(c, "ok %s", buf);
        else
            ctl_reply(c, "err backend report unsupported by plugin");
    } else if (!strncmp(line, "core", 4) && (line[4] == ' ' || line[4] == '\t' || line[4] == 0)) {
        core_command(c, line + 4);
    } else {
        ctl_reply(c, "err unknown command (screendump FILE | frame | stats | uiinfo W H [WMM HMM] | "
                  "abi | swap ARG | reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused] | backend | "
                  "core [--vm-stopped|--vm-paused] [--quiesced] LINE)");
    }
}
static void ctl_process(ctl_t *c)
{
    char *nl;
    while (!c->shot && !c->busy && (nl = memchr(c->in->str, '\n', c->in->len))) {
        size_t len = nl - c->in->str;
        g_autofree char *line = g_strndup(c->in->str, len);
        g_string_erase(c->in, 0, len + 1);
        ctl_command(c, g_strstrip(line));
    }
}
static void reload_job_forget_ctl(ctl_t *c);
static void ctl_free(ctl_t *c)
{
    reload_job_forget_ctl(c);
    if (c->shot_job) c->shot_job->client = NULL;
    core_req_forget_ctl(c);
    if (c->watch) g_source_remove(c->watch);
    if (c->shot_timer) g_source_remove(c->shot_timer);
    close(c->fd); g_string_free(c->in, TRUE); g_free(c->shot);
    g_ptr_array_remove(ctls, c); g_free(c);
}
static gboolean ctl_read(gint fd, GIOCondition cond, gpointer data)
{
    ctl_t *c = data; char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return G_SOURCE_CONTINUE;
    if (n == 0 && (c->shot || c->busy)) { c->eof = true; c->watch = 0; return G_SOURCE_REMOVE; }   /* reply still owed */
    if (n <= 0 || c->in->len + n > 65536) { DBG("control client gone"); c->watch = 0; ctl_free(c); return G_SOURCE_REMOVE; }
    g_string_append_len(c->in, buf, n);
    ctl_process(c);
    return G_SOURCE_CONTINUE;
}
static gboolean ctl_accept(gint fd, GIOCondition cond, gpointer data)
{
    int cfd = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
    if (cfd < 0) { if (errno != EAGAIN && errno != EINTR) LOG("control accept: %s", strerror(errno)); return G_SOURCE_CONTINUE; }
    ctl_t *c = g_new0(ctl_t, 1);
    c->fd = cfd; c->in = g_string_new(NULL);
    c->watch = g_unix_fd_add(cfd, G_IO_IN | G_IO_HUP | G_IO_ERR, ctl_read, c);
    g_ptr_array_add(ctls, c);
    DBG("control client connected");
    return G_SOURCE_CONTINUE;
}
static void setup_control(void)
{
    if (!opt.control) return;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(opt.control) >= sizeof(a.sun_path)) { host_exitf(1, "--control path too long"); }
    strcpy(a.sun_path, opt.control);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(opt.control);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) {
        host_exitf(1, "control socket %s: %s", opt.control, strerror(errno));
    }
    ctls = g_ptr_array_new();
    g_unix_fd_add(fd, G_IO_IN, ctl_accept, NULL);
    LOG("control socket %s", opt.control);
}

/* ------------------------------------------------------ Display1 listener */
typedef struct {
    GDBusConnection *conn;
    QemuDBusDisplay1Listener *proxy;
    QemuDBusDisplay1ListenerUnixMap *map_proxy;
    bool can_map;     /* listener implements org.qemu.Display1.Listener.Unix.Map */
    bool mapped;      /* ScanoutMap of the current scanout succeeded */
    bool scanout_sent;
} listener_t;

static void listener_free(listener_t *l)
{
    g_clear_object(&l->map_proxy);
    g_clear_object(&l->proxy);
    g_clear_object(&l->conn);
    g_free(l);
}

static void listener_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    listener_t *l = data;
    LOG("listener gone");
    g_ptr_array_remove(listeners, l);
    listener_free(l);
}

static GVariant *packed_rect(int x, int y, int w, int h)
{
    const qdp_scanout *s = &disp.cur;
    size_t len = (size_t)w * 4 * h;
    uint8_t *buf = g_malloc(len);
    for (int r = 0; r < h; r++)
        memcpy(buf + (size_t)r * w * 4, disp.pix + (size_t)(y + r) * s->stride + (size_t)x * 4, (size_t)w * 4);
    return g_variant_new_from_data(G_VARIANT_TYPE("ay"), buf, len, TRUE, g_free, buf);
}

static void listener_send_scanout(listener_t *l)
{
    const qdp_scanout *s = &disp.cur;
    g_autoptr(GError) err = NULL;
    l->mapped = false;
    if (!s->enabled) {
        qemu_dbus_display1_listener_call_disable(l->proxy, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
        l->scanout_sent = true;
        return;
    }
    if (l->can_map) {
        g_autoptr(GUnixFDList) fds = g_unix_fd_list_new();
        if (g_unix_fd_list_append(fds, s->fd, &err) < 0) {
            LOG("fd list: %s", err->message); g_clear_error(&err);
        } else if (qemu_dbus_display1_listener_unix_map_call_scanout_map_sync(
                       l->map_proxy, g_variant_new_handle(0), s->offset, s->width, s->height,
                       s->stride, s->pixman_format, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT,
                       fds, NULL, NULL, &err)) {
            l->mapped = true; l->scanout_sent = true;
            DBG("ScanoutMap sent (%ux%u)", s->width, s->height);
            /* the shared mapping already holds the pixels; tell the listener they are valid */
            qemu_dbus_display1_listener_unix_map_call_update_map(l->map_proxy, 0, 0, s->width, s->height,
                G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
            return;
        } else {
            LOG("ScanoutMap failed (%s), falling back to inline Scanout", err->message);
            g_clear_error(&err); l->can_map = false;
        }
    }
    if (!qemu_dbus_display1_listener_call_scanout_sync(l->proxy, s->width, s->height, s->width * 4,
            s->pixman_format, packed_rect(0, 0, s->width, s->height),
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, &err)) {
        LOG("Scanout failed: %s", err->message);
        return;
    }
    l->scanout_sent = true;
    DBG("Scanout sent inline (%ux%u)", s->width, s->height);
}

static void listener_send_update(listener_t *l, int x, int y, int w, int h)
{
    if (!l->scanout_sent) { listener_send_scanout(l); return; }
    if (!disp.cur.enabled) return;
    if (l->mapped) {
        qemu_dbus_display1_listener_unix_map_call_update_map(l->map_proxy, x, y, w, h,
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    } else {
        qemu_dbus_display1_listener_call_update(l->proxy, x, y, w, h, w * 4, disp.cur.pixman_format,
            packed_rect(x, y, w, h), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    }
}

/* Cursor plane (v2 get_cursor): CursorDefine when the image changes (serial),
 * MouseSet with the pointer position, i.e. the image's top-left plus hotspot,
 * when anything changes. The last state is kept for listeners that come later. */
static struct {
    bool have, visible;
    int32_t x, y;
    uint32_t hot_x, hot_y, w, h;
    uint64_t serial;
    GBytes *img;            /* w*h*4 bytes, ARGB8888 host order */
} cur;

static void listener_send_cursor(listener_t *l, bool define)
{
    if (define && cur.img)
        qemu_dbus_display1_listener_call_cursor_define(l->proxy, cur.w, cur.h, cur.hot_x, cur.hot_y,
            g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, cur.img, TRUE),
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    qemu_dbus_display1_listener_call_mouse_set(l->proxy, cur.x + (int32_t)cur.hot_x, cur.y + (int32_t)cur.hot_y,
        cur.visible, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
}

static void cursor_update(void)
{
    qdp_cursor c;
    if (!v2.get_cursor || !v2.get_cursor(priv, &c)) return;
    bool define = !cur.have || c.serial != cur.serial;
    if (define) {
        g_clear_pointer(&cur.img, g_bytes_unref);
        if (c.pixels && c.width && c.height && c.width <= 1024 && c.height <= 1024)
            cur.img = g_bytes_new(c.pixels, (size_t)c.width * c.height * 4);
        cur.w = c.width; cur.h = c.height; cur.hot_x = c.hot_x; cur.hot_y = c.hot_y; cur.serial = c.serial;
    }
    bool changed = define || c.visible != cur.visible || c.x != cur.x || c.y != cur.y;
    cur.visible = c.visible; cur.x = c.x; cur.y = c.y; cur.have = true;
    if (!changed) return;
    /* the monitor (--kms): the CRTC's hardware cursor plane */
    if (kms)
        kms_cursor(kms, define && cur.img ? g_bytes_get_data(cur.img, NULL) : NULL, cur.w, cur.h, cur.hot_x, cur.hot_y,
                   define, cur.visible, cur.x, cur.y);
    for (guint i = 0; i < listeners->len; i++) listener_send_cursor(g_ptr_array_index(listeners, i), define);
    hstat.cursor_sent++;
}

/* main loop side of frame_ready()/cursor_changed() */
static gboolean wake_cb(gint fd, GIOCondition cond, gpointer data)
{
    uint64_t v;
    if (read(wake_fd, &v, sizeof(v)) < 0 && errno != EAGAIN) LOG("wake read: %s", strerror(errno));
    pthread_mutex_lock(&hs_lock);
    bool frame = hs.frame, cursor = hs.cursor, full = hs.full;
    uint64_t seq = hs.seq; uint32_t x0 = hs.x0, y0 = hs.y0, x1 = hs.x1, y1 = hs.y1;
    hs.frame = hs.cursor = hs.full = false;
    pthread_mutex_unlock(&hs_lock);
    if (frame) {
        if (PLUGIN_DAMAGE) disp_frame(seq, full, x0, y0, x1, y1);
        else DBG("frame_ready ignored: the plugin did not set QDP_F_PLUGIN_DAMAGE");
    }
    if (cursor) cursor_update();
    return G_SOURCE_CONTINUE;
}

static void display1_sink_scanout(sink_t *s)
{
    for (guint i = 0; i < listeners->len; i++) listener_send_scanout(g_ptr_array_index(listeners, i));
}
static void display1_sink_update(sink_t *s, int x, int y, int w, int h)
{
    for (guint i = 0; i < listeners->len; i++) listener_send_update(g_ptr_array_index(listeners, i), x, y, w, h);
}
/* IDLE-PATH-1a: a ScanoutMap listener maps the memfd at the slot's offset -> send it the new slot; inline listeners get the
 * pixels with the next update from disp.pix */
static void display1_sink_flip(sink_t *s)
{
    for (guint i = 0; i < listeners->len; i++) {
        listener_t *l = g_ptr_array_index(listeners, i);
        if (l->mapped) listener_send_scanout(l);
    }
}

/* ------------------------------------------------ Display1 server objects */
typedef struct {
    GDBusConnection *conn;
    GDBusObjectManagerServer *mgr;
    QemuDBusDisplay1Console *console;
    QemuDBusDisplay1Mouse *mouse;
    QemuDBusDisplay1VM *vm;      /* borrowed: lives as long as mgr exports it */
} export_t;
static GPtrArray *exports;   /* export_t*, one per connection serving the objects */

static gboolean handle_register_listener(QemuDBusDisplay1Console *object, GDBusMethodInvocation *inv,
                                         GUnixFDList *fd_list, GVariant *arg_listener, gpointer data)
{
    g_autoptr(GError) err = NULL;
    int fd = g_unix_fd_list_get(fd_list, g_variant_get_handle(arg_listener), &err);
    if (err) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", err->message);
        return TRUE;
    }
    g_autoptr(GSocket) sock = g_socket_new_from_fd(fd, &err);
    if (!sock) {
        close(fd);
        g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", err->message);
        return TRUE;
    }
    g_autoptr(GSocketConnection) sconn = g_socket_connection_factory_create_connection(sock);
    qemu_dbus_display1_console_complete_register_listener(object, inv, NULL);

    g_autofree char *guid = g_dbus_generate_guid();
    GDBusConnection *conn = g_dbus_connection_new_sync(G_IO_STREAM(sconn), guid,
        G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER, NULL, NULL, &err);
    if (!conn) { LOG("listener connection: %s", err->message); return TRUE; }

    listener_t *l = g_new0(listener_t, 1);
    l->conn = conn;
    l->proxy = qemu_dbus_display1_listener_proxy_new_sync(conn, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
        NULL, DISPLAY1_ROOT "/Listener", NULL, &err);
    if (!l->proxy) { LOG("listener proxy: %s", err->message); listener_free(l); return TRUE; }
    const gchar *const *ifaces = qemu_dbus_display1_listener_get_interfaces(l->proxy);
    if (ifaces && g_strv_contains(ifaces, "org.qemu.Display1.Listener.Unix.Map")) {
        l->map_proxy = qemu_dbus_display1_listener_unix_map_proxy_new_sync(conn,
            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, NULL, DISPLAY1_ROOT "/Listener", NULL, &err);
        l->can_map = l->map_proxy != NULL;
        if (!l->map_proxy) { LOG("map proxy: %s", err->message); g_clear_error(&err); }
    }
    g_signal_connect(conn, "closed", G_CALLBACK(listener_closed), l);
    g_ptr_array_add(listeners, l);
    LOG("listener registered (Unix.Map: %s)", l->can_map ? "yes" : "no");
    listener_send_scanout(l);
    if (cur.have) listener_send_cursor(l, true);
    return TRUE;
}

static gboolean handle_set_uiinfo(QemuDBusDisplay1Console *o, GDBusMethodInvocation *inv, guint16 wmm, guint16 hmm,
                                  gint xoff, gint yoff, guint w, guint h, gpointer data)
{
    /* Forwarded to a v3 plugin (it may offer the guest this size). Its result
     * is the reply (ui-info-reply.h): accepted or unchanged complete the call;
     * no ui_info / not followed -> Display1.Error.Unsupported as QEMU's own
     * console answers, a refused size -> Display1.Error.Invalid, a stopped or
     * failed device -> Display1.Error.Failed. A zero side (no size) completes
     * without asking the plugin, as before. */
    if (!w || !h) {
        DBG("SetUIInfo %ux%u ignored (no size)", w, h);
        qemu_dbus_display1_console_complete_set_uiinfo(o, inv);
        return TRUE;
    }
    char msg[160];
    const char *err = ui_info_dbus_error(host_ui_info(w, h, wmm, hmm, "Display1"), w, h, msg, sizeof(msg));
    if (err) g_dbus_method_invocation_return_dbus_error(inv, err, msg);
    else qemu_dbus_display1_console_complete_set_uiinfo(o, inv);
    return TRUE;
}
/* Input forwarding: Keyboard/Mouse of the exported console are relayed to the
 * VM's own QEMU Display1 console (--qemu-display), where the real input
 * devices live. Absolute pointer positions are rescaled from this display's
 * size to that console's size. Without --qemu-display events are dropped. */
static struct {
    GDBusConnection *conn;
    QemuDBusDisplay1VM *vm;
    QemuDBusDisplay1Console *console;
    QemuDBusDisplay1Keyboard *kbd;
    QemuDBusDisplay1Mouse *mouse;
    QemuDBusDisplay1Audio *audio;             /* VM's Audio (NULL if absent) */
    QemuDBusDisplay1Clipboard *clip_to_qemu;  /* VM's Clipboard (NULL if absent) */
    QemuDBusDisplay1Clipboard *clip_from_qemu;/* our Clipboard object on the VM connection: QEMU calls us here */
    uint64_t forwarded;
} fwd;
/* the one Display1 client (QSM worker) that registered for clipboard events */
static struct { GDBusConnection *conn; char *name; QemuDBusDisplay1Clipboard *proxy; bool registered; } clip_client;

/* QEMU does not list Audio/Clipboard in VM.Interfaces; ask the object itself */
static bool vm_has(const char *iface)
{
    const char *dest = (opt.qemu_display_dest && *opt.qemu_display_dest) ? opt.qemu_display_dest : NULL;
    g_autofree char *path = g_strdup_printf(DISPLAY1_ROOT "/%s", strrchr(iface, '.') + 1);
    g_autoptr(GVariant) r = g_dbus_connection_call_sync(fwd.conn, dest, path, "org.freedesktop.DBus.Introspectable",
        "Introspect", NULL, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL);
    if (!r) return false;
    const char *xml; g_variant_get(r, "(&s)", &xml);
    return strstr(xml, iface) != NULL;
}

/* All relays are asynchronous: QEMU answers a Register with a GetAll on our
 * object, and a Request may bounce back to us, so our main loop must never
 * block on a call to QEMU (or to the client). */
typedef struct { GDBusMethodInvocation *inv; gpointer obj; } relay_t;
static relay_t *relay_new(gpointer obj, GDBusMethodInvocation *inv) { relay_t *r = g_new0(relay_t, 1); r->obj = obj; r->inv = inv; return r; }

static void relay_done_void(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
    if (!v) { LOG("relay %s: %s", g_dbus_method_invocation_get_method_name(r->inv), err->message);
              g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else g_dbus_method_invocation_return_value(r->inv, NULL);
    g_free(r);
}
static void relay_done_request(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL; g_autofree char *mime = NULL; GVariant *d = NULL;
    if (!qemu_dbus_display1_clipboard_call_request_finish(QEMU_DBUS_DISPLAY1_CLIPBOARD(src), &mime, &d, res, &err)) {
        LOG("relay Request: %s", err->message);
        g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message);
    } else qemu_dbus_display1_clipboard_complete_request(r->obj, r->inv, mime, d);
    g_free(r);
}
#define RELAY_FAIL(inv, msg) do { g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", msg); return TRUE; } while (0)

/* ---- clipboard: QEMU -> client (callbacks QEMU makes on our object on the VM bus) */
static gboolean qclip_grab(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, guint serial, const gchar *const *mimes, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_grab(clip_client.proxy, sel, serial, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean qclip_release(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_release(clip_client.proxy, sel, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean qclip_request(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, const gchar *const *mimes, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_request(clip_client.proxy, sel, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_request, relay_new(o, inv));
    return TRUE;
}
/* QEMU also calls Register/Unregister on its peer's object: acknowledge */
static gboolean qclip_noop(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{ g_dbus_method_invocation_return_value(inv, NULL); return TRUE; }

/* ---- clipboard: client -> QEMU (our exported Clipboard object) */
static void clip_client_set(GDBusMethodInvocation *inv)
{
    GDBusConnection *c = g_dbus_method_invocation_get_connection(inv);
    const char *sender = g_dbus_method_invocation_get_sender(inv);
    if (clip_client.conn == c && !g_strcmp0(clip_client.name, sender)) return;
    g_clear_object(&clip_client.proxy); g_clear_object(&clip_client.conn); g_clear_pointer(&clip_client.name, g_free);
    clip_client.conn = g_object_ref(c); clip_client.name = g_strdup(sender);
    clip_client.proxy = qemu_dbus_display1_clipboard_proxy_new_sync(c, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, sender, DISPLAY1_ROOT "/Clipboard", NULL, NULL);
}
static void relay_done_register(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
    if (!v) { LOG("clipboard Register at the VM: %s", err->message); g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else { clip_client.registered = true; LOG("clipboard client registered, relayed to the VM"); g_dbus_method_invocation_return_value(r->inv, NULL); }
    g_free(r);
}
static gboolean cclip_register(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{
    clip_client_set(inv);
    if (clip_client.registered) { qemu_dbus_display1_clipboard_complete_register(o, inv); return TRUE; }
    qemu_dbus_display1_clipboard_call_register(fwd.clip_to_qemu, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_register, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_unregister(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{
    if (clip_client.registered) { qemu_dbus_display1_clipboard_call_unregister(fwd.clip_to_qemu, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); clip_client.registered = false; }
    g_clear_object(&clip_client.proxy); g_clear_object(&clip_client.conn); g_clear_pointer(&clip_client.name, g_free);
    qemu_dbus_display1_clipboard_complete_unregister(o, inv); return TRUE;
}
static gboolean cclip_grab(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, guint serial, const gchar *const *mimes, gpointer d)
{
    qemu_dbus_display1_clipboard_call_grab(fwd.clip_to_qemu, sel, serial, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_release(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, gpointer d)
{
    qemu_dbus_display1_clipboard_call_release(fwd.clip_to_qemu, sel, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_request(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, const gchar *const *mimes, gpointer d)
{
    qemu_dbus_display1_clipboard_call_request(fwd.clip_to_qemu, sel, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_request, relay_new(o, inv));
    return TRUE;
}

/* ---- audio: the listener fd is handed straight to the VM's QEMU, which then talks to the client directly */
static void relay_done_audio(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_with_unix_fd_list_finish(G_DBUS_PROXY(src), NULL, res, &err);
    if (!v) { LOG("audio listener relay: %s", err->message); g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else { LOG("audio listener relayed to the VM"); g_dbus_method_invocation_return_value_with_unix_fd_list(r->inv, NULL, NULL); }
    g_free(r);
}
static gboolean audio_reg(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, bool out)
{
    if (out) qemu_dbus_display1_audio_call_register_out_listener(fwd.audio, h, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, fds, NULL, relay_done_audio, relay_new(o, inv));
    else qemu_dbus_display1_audio_call_register_in_listener(fwd.audio, h, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, fds, NULL, relay_done_audio, relay_new(o, inv));
    return TRUE;
}
static gboolean audio_reg_out(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, gpointer d) { return audio_reg(o, inv, fds, h, true); }
static gboolean audio_reg_in(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, gpointer d) { return audio_reg(o, inv, fds, h, false); }

static void setup_input_forwarding(void)
{
    if (!opt.qemu_display) return;
    g_autoptr(GError) err = NULL;
    const char *dest = (opt.qemu_display_dest && *opt.qemu_display_dest) ? opt.qemu_display_dest : NULL;
    GDBusConnectionFlags fl = G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | (dest ? G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION : 0);
    fwd.conn = g_dbus_connection_new_for_address_sync(opt.qemu_display, fl, NULL, NULL, &err);
    if (!fwd.conn) { host_exitf(1, "qemu display %s: %s", opt.qemu_display, err->message); }
    g_autofree char *path = g_strdup_printf(DISPLAY1_ROOT "/Console_%d", opt.qemu_console);
    fwd.console = qemu_dbus_display1_console_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.console) { host_exitf(1, "qemu console proxy: %s", err->message); }
    fwd.kbd = qemu_dbus_display1_keyboard_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.kbd) { host_exitf(1, "qemu keyboard proxy: %s", err->message); }
    fwd.mouse = qemu_dbus_display1_mouse_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.mouse) { host_exitf(1, "qemu mouse proxy: %s", err->message); }
    fwd.vm = qemu_dbus_display1_vm_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, DISPLAY1_ROOT "/VM", NULL, &err);
    if (!fwd.vm) { LOG("qemu VM proxy: %s", err->message); g_clear_error(&err); }
    if (vm_has("org.qemu.Display1.Audio")) {
        fwd.audio = qemu_dbus_display1_audio_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, DISPLAY1_ROOT "/Audio", NULL, &err);
        if (!fwd.audio) { LOG("qemu audio proxy: %s", err->message); g_clear_error(&err); }
    }
    if (vm_has("org.qemu.Display1.Clipboard")) {
        fwd.clip_to_qemu = qemu_dbus_display1_clipboard_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, dest, DISPLAY1_ROOT "/Clipboard", NULL, &err);
        if (!fwd.clip_to_qemu) { LOG("qemu clipboard proxy: %s", err->message); g_clear_error(&err); }
        /* QEMU calls back the sender's /org/qemu/Display1/Clipboard: export ours on this connection */
        fwd.clip_from_qemu = qemu_dbus_display1_clipboard_skeleton_new();
        g_signal_connect(fwd.clip_from_qemu, "handle-grab", G_CALLBACK(qclip_grab), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-release", G_CALLBACK(qclip_release), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-request", G_CALLBACK(qclip_request), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-register", G_CALLBACK(qclip_noop), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-unregister", G_CALLBACK(qclip_noop), NULL);
        if (!g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(fwd.clip_from_qemu), fwd.conn, DISPLAY1_ROOT "/Clipboard", &err)) {
            LOG("export clipboard on the VM bus: %s", err->message); g_clear_error(&err);
        }
    }
    LOG("VM interfaces: audio %s, clipboard %s", fwd.audio ? "proxied" : "none", fwd.clip_to_qemu ? "proxied" : "none");
    LOG("input forwarded to %s %s%s (console %ux%u, %s pointer)", opt.qemu_display, dest ? dest : "p2p", path,
        qemu_dbus_display1_console_get_width(fwd.console), qemu_dbus_display1_console_get_height(fwd.console),
        qemu_dbus_display1_mouse_get_is_absolute(fwd.mouse) ? "absolute" : "relative");
}

/* Input relay through QMP (--qemu-qmp, used when there is no --qemu-display):
 * for VMs whose only display is this device, so QEMU has no graphic console to
 * relay to. Events go to QEMU's input layer with input-send-event (no console:
 * the default keyboard/pointer handlers). Display1 key codes are QEMU key
 * numbers, which is also what a QMP KeyValue of type "number" carries; buttons
 * map to InputButton names; absolute positions are scaled to 0..0x7fff over the
 * guest desktop (this display unless --head-origin/--desktop say otherwise).
 * Mouse.IsAbsolute is true when QEMU has any absolute mouse (query-mice).
 * The connection is asynchronous and retried every second: a cold-plugged
 * device needs qdev-host listening before QEMU starts, and QEMU answers QMP
 * only once its main loop runs, after the device has been realized. Events
 * before the handshake is done are dropped. Replies are read and dropped,
 * errors logged. */
enum { QMP_DOWN, QMP_CAPS, QMP_MICE, QMP_READY };
static struct { int fd, state; GString *in; bool abs, warned; uint64_t sent, errors; } qmp = { .fd = -1, .abs = true };
static void exports_set_absolute(bool abs);
static void qaudio_query(void);
static void qaudio_reply(const char *line);

static void qmp_send(const char *json)
{
    if (qmp.fd < 0) return;
    size_t len = strlen(json);
    if (send(qmp.fd, json, len, MSG_NOSIGNAL) != (ssize_t)len) { LOG("qmp send: %s", strerror(errno)); return; }
    qmp.sent++;
}
static void qmp_events(const char *events)
{
    if (qmp.state != QMP_READY) return;
    g_autofree char *j = g_strdup_printf("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[%s]}}\n", events);
    qmp_send(j);
}
static void qmp_key(guint k, bool down)
{
    g_autofree char *e = g_strdup_printf("{\"type\":\"key\",\"data\":{\"down\":%s,\"key\":{\"type\":\"number\",\"data\":%u}}}",
                                         down ? "true" : "false", k);
    qmp_events(e);
}
static void qmp_btn(guint b, bool down)
{
    static const char *names[] = { "left", "middle", "right", "wheel-up", "wheel-down", "side", "extra", "wheel-left", "wheel-right" };
    if (b >= G_N_ELEMENTS(names)) { DBG("qmp: button %u not mapped", b); return; }
    g_autofree char *e = g_strdup_printf("{\"type\":\"btn\",\"data\":{\"down\":%s,\"button\":\"%s\"}}", down ? "true" : "false", names[b]);
    qmp_events(e);
}
/* one JSON line from QEMU (greeting, reply or event) */
static void qmp_line(const char *line)
{
    bool ret = strstr(line, "\"return\"") != NULL, err = strstr(line, "\"error\"") != NULL;
    if (strstr(line, "\"id\": \"qdev-dbus-")) { qaudio_reply(line); return; }
    if (err) { qmp.errors++; if (qmp.errors <= 10 || opt.verbose) LOG("qmp: %s", line); }
    if (qmp.state == QMP_CAPS && (ret || err)) {
        qmp.state = QMP_MICE;
        qmp_send("{\"execute\":\"query-mice\"}\n");
    } else if (qmp.state == QMP_MICE && (ret || err)) {
        /* absolute if any mouse is (usb-tablet etc.): input-send-event hands abs events to the first
         * handler that takes them, whatever query-mice calls "current" (before the guest activates the
         * tablet that is the PS/2 mouse) */
        DBG("qmp: %s", line);
        if (ret && strstr(line, "\"name\"")) qmp.abs = strstr(line, "\"absolute\": true") != NULL;
        qmp.state = QMP_READY;
        exports_set_absolute(qmp.abs);
        LOG("input forwarded to QEMU QMP %s with input-send-event (%s pointer)", opt.qemu_qmp, qmp.abs ? "absolute" : "relative");
        qaudio_query();
    }
}
static gboolean qmp_read(gint fd, GIOCondition cond, gpointer data)
{
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return G_SOURCE_CONTINUE;
    if (n <= 0) {
        LOG("qmp: QEMU closed the connection; input is dropped until it is back");
        close(qmp.fd); qmp.fd = -1; qmp.state = QMP_DOWN; qmp.warned = false;
        return G_SOURCE_REMOVE;
    }
    g_string_append_len(qmp.in, buf, n);
    char *nl;
    while ((nl = memchr(qmp.in->str, '\n', qmp.in->len))) {
        g_autofree char *line = g_strndup(qmp.in->str, nl - qmp.in->str);
        g_string_erase(qmp.in, 0, nl - qmp.in->str + 1);
        qmp_line(g_strstrip(line));
    }
    return G_SOURCE_CONTINUE;
}
static gboolean qmp_connect(gpointer data)
{
    if (qmp.fd >= 0) return G_SOURCE_CONTINUE;
    const char *path = g_str_has_prefix(opt.qemu_qmp, "unix:") ? opt.qemu_qmp + 5 : opt.qemu_qmp;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    g_strlcpy(a.sun_path, path, sizeof(a.sun_path));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        if (!qmp.warned) { LOG("qemu qmp %s: %s (retrying every second)", path, strerror(errno)); qmp.warned = true; }
        if (fd >= 0) close(fd);
        return G_SOURCE_CONTINUE;
    }
    struct timeval tv = { .tv_sec = 1 };   /* a stuck QEMU must not hold the main loop for long */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    qmp.fd = fd; qmp.state = QMP_CAPS;
    if (!qmp.in) qmp.in = g_string_new(NULL);
    g_string_truncate(qmp.in, 0);
    g_unix_fd_add(fd, G_IO_IN | G_IO_HUP | G_IO_ERR, qmp_read, NULL);
    qmp_send("{\"execute\":\"qmp_capabilities\"}\n");   /* queued until QEMU's monitor runs */
    DBG("qmp: connected to %s", path);
    return G_SOURCE_CONTINUE;
}
/* QEMU's Display1 Audio while the input goes through QMP. The dbus audiodev
 * exists only with QEMU's -display dbus; with p2p=yes that display has no
 * address of its own and takes its one client through QMP add_client
 * (protocol @dbus-display, an fd passed with getfd), as libvirt does. A VM
 * whose only display is this device runs QEMU with
 *   -audiodev dbus,id=ID ... -display dbus,p2p=yes,audiodev=ID
 * (no graphic console there: VM.ConsoleIDs is empty), and this process is
 * that client: it exports QEMU's Audio next to its own console. A client's
 * Register{Out,In}Listener fd is handed to QEMU (audio_reg), which then
 * streams to the client directly. Without a p2p dbus display nothing is
 * attached and no Audio is exported, as before. All steps are asynchronous:
 * QEMU may call into this process (vfio-user) while we wait. */
static struct { GDBusConnection *conn; bool pending; } qaudio;
static void export_audio(export_t *e);
static void export_vm_interfaces(QemuDBusDisplay1VM *vm);

static void qaudio_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    if (c != qaudio.conn) return;
    LOG("QEMU display1 (p2p) closed: Audio no longer exported");
    g_clear_object(&fwd.audio);
    for (guint i = 0; exports && i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        g_dbus_object_manager_server_unexport(e->mgr, DISPLAY1_ROOT "/Audio");
        if (e->vm) export_vm_interfaces(e->vm);
    }
    g_clear_object(&qaudio.conn);
}
static void qaudio_proxy_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) err = NULL;
    QemuDBusDisplay1Audio *au = qemu_dbus_display1_audio_proxy_new_finish(res, &err);
    qaudio.pending = false;
    if (!au) { LOG("QEMU display1 Audio proxy: %s", err->message); return; }
    g_auto(GStrv) props = g_dbus_proxy_get_cached_property_names(G_DBUS_PROXY(au));
    if (!props || !props[0]) {   /* GetAll failed: the display has no audiodev */
        LOG("QEMU display1 (p2p) has no Audio object (no audiodev= on -display dbus): nothing exported");
        g_object_unref(au);
        return;
    }
    g_clear_object(&fwd.audio);
    fwd.audio = au;
    for (guint i = 0; exports && i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        export_audio(e);
        if (e->vm) export_vm_interfaces(e->vm);
    }
    LOG("VM interfaces: audio proxied from QEMU's p2p display (nsamples %u)", qemu_dbus_display1_audio_get_nsamples(au));
}
static void qaudio_conn_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) err = NULL;
    GDBusConnection *c = g_dbus_connection_new_finish(res, &err);
    if (!c) { qaudio.pending = false; LOG("QEMU display1 p2p connection: %s", err->message); return; }
    qaudio.conn = c;
    g_signal_connect(c, "closed", G_CALLBACK(qaudio_closed), NULL);
    qemu_dbus_display1_audio_proxy_new(c, G_DBUS_PROXY_FLAGS_NONE, NULL, DISPLAY1_ROOT "/Audio", NULL, qaudio_proxy_ready, NULL);
}
static void qaudio_attach(void)
{
    if (qaudio.conn || qaudio.pending || qmp.fd < 0) return;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { LOG("QEMU display1 socketpair: %s", strerror(errno)); return; }
    static const char getfd[] = "{\"execute\":\"getfd\",\"arguments\":{\"fdname\":\"qdev-host-display1\"},\"id\":\"qdev-dbus-getfd\"}\n";
    char cbuf[CMSG_SPACE(sizeof(int))] = { 0 };
    struct iovec iov = { .iov_base = (void *)getfd, .iov_len = sizeof(getfd) - 1 };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof(cbuf) };
    struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &sv[1], sizeof(int));
    if (sendmsg(qmp.fd, &mh, MSG_NOSIGNAL) != (ssize_t)iov.iov_len) {
        LOG("QEMU display1 getfd: %s", strerror(errno)); close(sv[0]); close(sv[1]); return;
    }
    close(sv[1]);
    qmp_send("{\"execute\":\"add_client\",\"arguments\":{\"protocol\":\"@dbus-display\",\"fdname\":\"qdev-host-display1\"},"
             "\"id\":\"qdev-dbus-add\"}\n");
    g_autoptr(GError) err = NULL;
    g_autoptr(GSocket) sock = g_socket_new_from_fd(sv[0], &err);
    if (!sock) { LOG("QEMU display1 socket: %s", err->message); close(sv[0]); return; }
    g_autoptr(GSocketConnection) sc = g_socket_connection_factory_create_connection(sock);
    qaudio.pending = true;
    g_dbus_connection_new(G_IO_STREAM(sc), NULL, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, NULL, NULL, qaudio_conn_ready, NULL);
}
static void qaudio_query(void)
{
    if (opt.qemu_display || qaudio.conn || qaudio.pending) return;
    qmp_send("{\"execute\":\"query-display-options\",\"id\":\"qdev-dbus-display\"}\n");
}
static void qaudio_reply(const char *line)
{
    if (strstr(line, "\"error\"")) { LOG("qmp (display1 audio): %s", line); return; }
    if (!strstr(line, "\"id\": \"qdev-dbus-display\"")) return;
    if (strstr(line, "\"type\": \"dbus\"") && strstr(line, "\"p2p\": true")) { qaudio_attach(); return; }
    DBG("qmp: QEMU has no p2p dbus display (%s): no Audio", line);
}

static void setup_qmp(void)
{
    if (!opt.qemu_qmp) return;
    if (opt.qemu_display) { LOG("--qemu-display given: input goes to its Display1 console, --qemu-qmp is not used"); return; }
    const char *path = g_str_has_prefix(opt.qemu_qmp, "unix:") ? opt.qemu_qmp + 5 : opt.qemu_qmp;
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) { host_exitf(1, "--qemu-qmp path too long"); }
    qmp_connect(NULL);
    g_timeout_add_seconds(1, qmp_connect, NULL);
}

static gboolean kbd_press(QemuDBusDisplay1Keyboard *o, GDBusMethodInvocation *inv, guint k, gpointer d)
{
    if (fwd.kbd) { qemu_dbus_display1_keyboard_call_press(fwd.kbd, k, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_key(k, true); fwd.forwarded++; }
    qemu_dbus_display1_keyboard_complete_press(o, inv); return TRUE;
}
static gboolean kbd_release(QemuDBusDisplay1Keyboard *o, GDBusMethodInvocation *inv, guint k, gpointer d)
{
    if (fwd.kbd) { qemu_dbus_display1_keyboard_call_release(fwd.kbd, k, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_key(k, false); fwd.forwarded++; }
    qemu_dbus_display1_keyboard_complete_release(o, inv); return TRUE;
}
static gboolean mouse_press(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint b, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_press(fwd.mouse, b, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_btn(b, true); fwd.forwarded++; }
    qemu_dbus_display1_mouse_complete_press(o, inv); return TRUE;
}
static gboolean mouse_release(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint b, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_release(fwd.mouse, b, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_btn(b, false); fwd.forwarded++; }
    qemu_dbus_display1_mouse_complete_release(o, inv); return TRUE;
}
/* Absolute pointer on a second head. The VM's tablet spans the whole guest
 * desktop, and QEMU scales Console_N coordinates by that console's size. So a
 * point (x, y) on this display maps to desktop (ox + x, oy + y), which is sent as
 * (ox + x) * vmW / desktopW. Layout from --head-origin/--desktop, default: this
 * display to the right of the VM console. */
static void head_layout(guint vw, guint vh, int *ox, int *oy, guint *dw, guint *dh)
{
    *ox = vw; *oy = 0; *dw = vw + disp.cur.width; *dh = MAX(vh, disp.cur.height);
    if (opt.head_origin && strcmp(opt.head_origin, "auto")) sscanf(opt.head_origin, "%d,%d", ox, oy);
    if (opt.desktop && strcmp(opt.desktop, "auto")) sscanf(opt.desktop, "%ux%u", dw, dh);
}
static gboolean mouse_abs(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint x, guint y, gpointer d)
{
    if (fwd.mouse) {
        guint vw = qemu_dbus_display1_console_get_width(fwd.console), vh = qemu_dbus_display1_console_get_height(fwd.console);
        if (disp.cur.enabled && disp.cur.width && disp.cur.height && vw && vh) {
            int ox, oy; guint dw, dh;
            head_layout(vw, vh, &ox, &oy, &dw, &dh);
            int64_t X = (int64_t)ox + x, Y = (int64_t)oy + y;
            X = X < 0 ? 0 : X; Y = Y < 0 ? 0 : Y;
            x = (guint)MIN((uint64_t)X * vw / (dw ? dw : 1), vw - 1); y = (guint)MIN((uint64_t)Y * vh / (dh ? dh : 1), vh - 1);
        }
        qemu_dbus_display1_mouse_call_set_abs_position(fwd.mouse, x, y, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
        fwd.forwarded++;
    } else if (qmp.state == QMP_READY && disp.cur.enabled && disp.cur.width && disp.cur.height) {
        /* no VM console: the desktop is this display, or what --head-origin/--desktop describe */
        int ox, oy; guint dw, dh;
        head_layout(0, 0, &ox, &oy, &dw, &dh);
        int64_t X = MAX((int64_t)ox + x, 0), Y = MAX((int64_t)oy + y, 0);
        uint64_t ax = MIN((uint64_t)X * 0x7fff / (dw ? dw : 1), 0x7fff), ay = MIN((uint64_t)Y * 0x7fff / (dh ? dh : 1), 0x7fff);
        g_autofree char *e = g_strdup_printf("{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":%" PRIu64 "}},"
                                             "{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":%" PRIu64 "}}", ax, ay);
        qmp_events(e);
        fwd.forwarded++;
    }
    qemu_dbus_display1_mouse_complete_set_abs_position(o, inv); return TRUE;
}
static gboolean mouse_rel(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, gint dx, gint dy, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_rel_motion(fwd.mouse, dx, dy, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) {
        g_autofree char *e = g_strdup_printf("{\"type\":\"rel\",\"data\":{\"axis\":\"x\",\"value\":%d}},"
                                             "{\"type\":\"rel\",\"data\":{\"axis\":\"y\",\"value\":%d}}", dx, dy);
        qmp_events(e);
        fwd.forwarded++;
    }
    qemu_dbus_display1_mouse_complete_rel_motion(o, inv); return TRUE;
}

static void export_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    export_t *e = data;
    DBG("display client connection closed");
    g_ptr_array_remove(exports, e);
    g_clear_object(&e->mgr);
    g_clear_object(&e->console);
    g_clear_object(&e->mouse);
    g_clear_object(&e->conn);
    g_free(e);
}

static void export_vm_interfaces(QemuDBusDisplay1VM *vm)
{
    const char *vm_ifaces[3] = { NULL }; int nvi = 0;
    if (fwd.clip_to_qemu) vm_ifaces[nvi++] = "org.qemu.Display1.Clipboard";
    if (fwd.audio) vm_ifaces[nvi++] = "org.qemu.Display1.Audio";
    qemu_dbus_display1_vm_set_interfaces(vm, vm_ifaces);
}

static void export_audio(export_t *e)
{
    QemuDBusDisplay1Audio *au = qemu_dbus_display1_audio_skeleton_new();
    static const char *none[] = { NULL };
    qemu_dbus_display1_audio_set_interfaces(au, none);
    qemu_dbus_display1_audio_set_nsamples(au, qemu_dbus_display1_audio_get_nsamples(fwd.audio));
    g_signal_connect(au, "handle-register-out-listener", G_CALLBACK(audio_reg_out), NULL);
    g_signal_connect(au, "handle-register-in-listener", G_CALLBACK(audio_reg_in), NULL);
    GDBusObjectSkeleton *auo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Audio");
    g_dbus_object_skeleton_add_interface(auo, G_DBUS_INTERFACE_SKELETON(au));
    g_dbus_object_manager_server_export(e->mgr, auo);
    g_object_unref(au); g_object_unref(auo);
}

static void export_display1(GDBusConnection *conn)
{
    static const char *con_ifaces[] = { "org.qemu.Display1.Keyboard", "org.qemu.Display1.Mouse", NULL };
    export_t *e = g_new0(export_t, 1);
    e->conn = g_object_ref(conn);
    e->mgr = g_dbus_object_manager_server_new(DISPLAY1_ROOT);

    QemuDBusDisplay1VM *vm = qemu_dbus_display1_vm_skeleton_new();
    guint32 ids[] = { 0 };
    g_autofree char *uuid = g_uuid_string_random();
    g_object_set(vm, "name", opt.vm_name, "uuid", uuid,
                 "console-ids", g_variant_new_fixed_array(G_VARIANT_TYPE("u"), ids, 1, sizeof(guint32)), NULL);
    export_vm_interfaces(vm);
    e->vm = vm;
    GDBusObjectSkeleton *vmo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/VM");
    g_dbus_object_skeleton_add_interface(vmo, G_DBUS_INTERFACE_SKELETON(vm));
    g_dbus_object_manager_server_export(e->mgr, vmo);
    g_object_unref(vm); g_object_unref(vmo);

    e->console = qemu_dbus_display1_console_skeleton_new();
    g_object_set(e->console, "label", ops->name, "type", "Graphic", "head", 0u,
                 "width", disp.cur.enabled ? disp.cur.width : 0u,
                 "height", disp.cur.enabled ? disp.cur.height : 0u,
                 "device-address", "", "interfaces", con_ifaces, NULL);
    g_signal_connect(e->console, "handle-register-listener", G_CALLBACK(handle_register_listener), NULL);
    g_signal_connect(e->console, "handle-set-uiinfo", G_CALLBACK(handle_set_uiinfo), NULL);
    QemuDBusDisplay1Keyboard *kbd = qemu_dbus_display1_keyboard_skeleton_new();
    g_signal_connect(kbd, "handle-press", G_CALLBACK(kbd_press), NULL);
    g_signal_connect(kbd, "handle-release", G_CALLBACK(kbd_release), NULL);
    QemuDBusDisplay1Mouse *mouse = qemu_dbus_display1_mouse_skeleton_new();
    qemu_dbus_display1_mouse_set_is_absolute(mouse, fwd.mouse ? qemu_dbus_display1_mouse_get_is_absolute(fwd.mouse) :
                                                    opt.qemu_qmp ? qmp.abs : TRUE);
    g_signal_connect(mouse, "handle-press", G_CALLBACK(mouse_press), NULL);
    g_signal_connect(mouse, "handle-release", G_CALLBACK(mouse_release), NULL);
    g_signal_connect(mouse, "handle-set-abs-position", G_CALLBACK(mouse_abs), NULL);
    g_signal_connect(mouse, "handle-rel-motion", G_CALLBACK(mouse_rel), NULL);
    GDBusObjectSkeleton *co = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Console_0");
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(e->console));
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(kbd));
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(mouse));
    g_dbus_object_manager_server_export(e->mgr, co);
    e->mouse = mouse;
    g_object_unref(kbd); g_object_unref(co);

    if (fwd.clip_to_qemu) {
        QemuDBusDisplay1Clipboard *cl = qemu_dbus_display1_clipboard_skeleton_new();
        static const char *none[] = { NULL };
        qemu_dbus_display1_clipboard_set_interfaces(cl, none);
        g_signal_connect(cl, "handle-register", G_CALLBACK(cclip_register), NULL);
        g_signal_connect(cl, "handle-unregister", G_CALLBACK(cclip_unregister), NULL);
        g_signal_connect(cl, "handle-grab", G_CALLBACK(cclip_grab), NULL);
        g_signal_connect(cl, "handle-release", G_CALLBACK(cclip_release), NULL);
        g_signal_connect(cl, "handle-request", G_CALLBACK(cclip_request), NULL);
        GDBusObjectSkeleton *clo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Clipboard");
        g_dbus_object_skeleton_add_interface(clo, G_DBUS_INTERFACE_SKELETON(cl));
        g_dbus_object_manager_server_export(e->mgr, clo);
        g_object_unref(cl); g_object_unref(clo);
    }
    if (fwd.audio) export_audio(e);

    g_dbus_object_manager_server_set_connection(e->mgr, conn);
    g_signal_connect(conn, "closed", G_CALLBACK(export_closed), e);
    g_ptr_array_add(exports, e);
}

/* keep Console.Width/Height in sync with the mode */
static void exports_sink_scanout(sink_t *s)
{
    for (guint i = 0; i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        qemu_dbus_display1_console_set_width(e->console, disp.cur.enabled ? disp.cur.width : 0);
        qemu_dbus_display1_console_set_height(e->console, disp.cur.enabled ? disp.cur.height : 0);
    }
}

static void exports_set_absolute(bool abs)
{
    for (guint i = 0; exports && i < exports->len; i++)
        qemu_dbus_display1_mouse_set_is_absolute(((export_t *)g_ptr_array_index(exports, i))->mouse, abs);
}

static gboolean on_new_connection(GDBusServer *srv, GDBusConnection *conn, gpointer data)
{
    LOG("display client connected (p2p)");
    export_display1(conn);
    return TRUE;
}

static void setup_display1(void)
{
    g_autoptr(GError) err = NULL;
    if (opt.display_p2p) {
        unlink(opt.display_p2p);
        g_autofree char *addr = g_strdup_printf("unix:path=%s", opt.display_p2p);
        g_autofree char *guid = g_dbus_generate_guid();
        GDBusServer *srv = g_dbus_server_new_sync(addr, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &err);
        if (!srv) { host_exitf(1, "display p2p server: %s", err->message); }
        g_signal_connect(srv, "new-connection", G_CALLBACK(on_new_connection), NULL);
        g_dbus_server_start(srv);
        LOG("Display1 p2p: %s", addr);
    }
    if (opt.display_bus) {
        GDBusConnection *bus = g_dbus_connection_new_for_address_sync(opt.display_bus,
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
            NULL, NULL, &err);
        if (!bus) { host_exitf(1, "display bus %s: %s", opt.display_bus, err->message); }
        export_display1(bus);
        g_bus_own_name_on_connection(bus, opt.display_name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
        LOG("Display1 bus: %s as %s", opt.display_bus, opt.display_name);
    }
}

/* ------------------------------------------------------------------ main */
static void usage(void)
{
    fprintf(stderr,
        "usage: qdev-host --plugin FILE.so --socket PATH [options]\n"
        "  --plugin-args STR        plugin options (e.g. edid=file,vram=16)\n"
        "  --display-p2p PATH       org.qemu.Display1 peer-to-peer server socket\n"
        "  --display-bus ADDR       join a message bus (unix:path=...) and own --display-name\n"
        "  --display-name NAME      bus name (default org.qemu, what QSM Direct expects)\n"
        "  --vm-name NAME           Display1.VM.Name\n"
        "  --dump-dir DIR           where SIGUSR1 writes qdev-fb-N.ppm (default .)\n"
        "  --fps N                  damage poll rate while the picture changes (default 30)\n"
        "  --idle-fps N             poll rate after --idle-after seconds without changes (default 10; 0 = off)\n"
        "  --idle-after S           seconds without changes before dropping to --idle-fps (default 2)\n"
        "  --kms /dev/dri/cardN[:CONNECTOR]  scan the device out on a real monitor (DRM master needed)\n"
        "  --on-connect CMD / --on-disconnect CMD  run when the KMS connector's status changes\n"
        "  --qemu-display ADDR      the VM's own Display1 (unix:path=...) to forward keyboard/mouse to\n"
        "  --qemu-display-dest NAME bus name there (default org.qemu; empty for p2p)\n"
        "  --qemu-console N         console index there (default 0)\n"
        "  --head-origin X,Y|auto   where this display sits on the guest desktop (default: right of the VM console)\n"
        "  --desktop WxH|auto       guest desktop size for pointer mapping (default: VM console + this display)\n"
        "  --qemu-qmp PATH          the VM's QMP socket: forward keyboard/mouse with input-send-event\n"
        "  --vm-qmp PATH            a QMP socket of the VM (not the --qemu-qmp one): a control-socket reload\n"
        "                           under an attached guest stops its vCPUs (stop .. cont) around the reload\n"
        "                           (for VMs without a graphic console; --qemu-display wins if both are given)\n"
        "  --control PATH           control socket for automation: screendump FILE | frame | stats |\n"
        "                           uiinfo W H [WMM HMM] | abi | swap ARG | reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused] | backend\n"
        "  --kms-copy               force the copy path (no udmabuf zero-copy)\n"
        "  --stats-interval S       print stats every S seconds (SIGUSR2 prints them once)\n"
        "  -v                       verbose\n"
        "env QDEV_CPU_AFFINITY=off|CPULIST: hybrid Intel CPUs default to the P-cores (see README)\n");
    exit(2);
}

/* The device process takes over QEMU's role for the device: raise the soft
 * NOFILE limit to the hard one as QEMU does at startup (os-posix.c
 * os_setup_limits). A GPU plugin keeps an fd per guest-RAM alias and per
 * imported buffer; with a 1024 soft limit it runs out where the same device
 * inside QEMU did not. */
static void setup_limits(void)
{
    struct rlimit nofile;

    if (getrlimit(RLIMIT_NOFILE, &nofile) < 0) {
        LOG("unable to query NOFILE limit: %s", strerror(errno));
        return;
    }
    if (nofile.rlim_cur == nofile.rlim_max) {
        return;
    }
    nofile.rlim_cur = nofile.rlim_max;
    if (setrlimit(RLIMIT_NOFILE, &nofile) < 0) {
        LOG("unable to set NOFILE limit: %s", strerror(errno));
    }
}

/* "0-11" / "0-5,8,10-11", the kernel's cpulist format; false if malformed or empty */
static bool parse_cpulist(const char *s, cpu_set_t *set)
{
    CPU_ZERO(set);
    while (*s && *s != '\n') {
        char *end;
        unsigned long a = strtoul(s, &end, 10), b = a;
        if (end == s) return false;
        if (*end == '-') {
            s = end + 1;
            b = strtoul(s, &end, 10);
            if (end == s || b < a) return false;
        }
        if (b >= CPU_SETSIZE) return false;
        for (unsigned long c = a; c <= b; c++) CPU_SET(c, set);
        s = end;
        if (*s == ',') s++;
        else if (*s && *s != '\n') return false;
    }
    return CPU_COUNT(set) > 0;
}

static void format_cpulist(const cpu_set_t *set, char *buf, size_t len)
{
    size_t n = 0;
    buf[0] = 0;
    for (int c = 0; c < CPU_SETSIZE && n < len; c++) {
        if (!CPU_ISSET(c, set)) continue;
        int e = c;
        while (e + 1 < CPU_SETSIZE && CPU_ISSET(e + 1, set)) e++;
        if (e > c) n += snprintf(buf + n, len - n, "%s%d-%d", n ? "," : "", c, e);
        else       n += snprintf(buf + n, len - n, "%s%d", n ? "," : "", c);
        c = e;
    }
}

/* On a hybrid Intel CPU, run the device process on the performance cores. A GPU
 * plugin's translator thread (uniq-vgpu's P0) is on the guest's per-frame
 * critical path, and under load the scheduler puts it and the plugin's other
 * threads on the E-cores for a large share of their time. Called before any
 * thread exists, so every host and plugin thread inherits the set. A process
 * that is already restricted (taskset, a launcher, a cgroup cpuset) keeps its
 * set; other CPUs are left alone. QDEV_CPU_AFFINITY=off disables this,
 * QDEV_CPU_AFFINITY=CPULIST sets that list on any host. */
static void setup_cpu_affinity(void)
{
    const char *env = getenv("QDEV_CPU_AFFINITY"), *why = "QDEV_CPU_AFFINITY";
    char list[256] = "", have[256];
    cpu_set_t cur, want;

    if (env && !strcmp(env, "off")) {
        LOG("cpu affinity unchanged (QDEV_CPU_AFFINITY=off)");
        return;
    }
    if (sched_getaffinity(0, sizeof(cur), &cur) < 0) {
        LOG("unable to query cpu affinity: %s", strerror(errno));
        return;
    }
    if (env && *env) {
        snprintf(list, sizeof(list), "%s", env);
    } else {
        FILE *f = fopen("/sys/devices/cpu_core/cpus", "r");   /* P-cores; only on a hybrid CPU */
        if (!f) return;
        bool ok = fgets(list, sizeof(list), f) != NULL;
        fclose(f);
        if (!ok) return;
        list[strcspn(list, "\n")] = 0;
        if (CPU_COUNT(&cur) < sysconf(_SC_NPROCESSORS_ONLN)) {
            format_cpulist(&cur, have, sizeof(have));
            LOG("cpu affinity %s kept (already restricted; P-cores %s)", have, list);
            return;
        }
        why = "P-cores, /sys/devices/cpu_core/cpus";
    }
    if (!parse_cpulist(list, &want)) {
        LOG("cpu affinity unchanged: bad cpu list '%s' (%s)", list, why);
        return;
    }
    if (sched_setaffinity(0, sizeof(want), &want) < 0 || sched_getaffinity(0, sizeof(cur), &cur) < 0) {
        LOG("cpu affinity %s (%s): %s", list, why, strerror(errno));
        return;
    }
    format_cpulist(&cur, have, sizeof(have));
    LOG("cpu affinity %s (%s)", have, why);
}

/* In-process REAL-renderer reload (uniq-vgpu: `reload <libmlapi.so> --reset`)
 * dlmopen(LM_ID_NEWLM)s a new libmlapi into a fresh link-map namespace.  When a
 * drop-in malloc (mimalloc/jemalloc/tcmalloc) is LD_PRELOADed -- as the shipped
 * bundles do -- it interposes malloc ONLY in the base namespace.  The dlmopen
 * also grows the process TLS module count; glibc's pthread stack cache then holds
 * exited threads whose dtv was allocated by the preloaded malloc, and on the next
 * pthread_create (the new libmlapi's vkCreateDevice spawning RADV threads) glibc
 * reuses such a cached stack and frees that stale dtv through its own INTERNAL
 * free (__GI___libc_free, not routed through the preload) -> the preloaded
 * allocator's chunk reaches glibc's free() -> "free(): invalid pointer" SIGABRT.
 * (This is the live-only gate-(d) crash: reproduced off-VM only with the bundle's
 * mimalloc preload, never under plain glibc.)  Disabling the glibc thread-stack
 * cache (glibc.pthread.stack_cache_size=0) removes the reuse, so each exited
 * thread's stack+dtv is released by the allocator that made it and nothing
 * crosses the dlmopen boundary.  The tunable is parsed once at libc init, before
 * main(), so set it and re-exec BEFORE any thread or allocation that matters.
 * Scoped to a preloaded foreign allocator so an ordinary launch is untouched. */
static void ensure_reload_safe_allocator_env(char **argv)
{
    static const char KEY[] = "glibc.pthread.stack_cache_size";
    const char *preload = getenv("LD_PRELOAD");
    const char *tun = getenv("GLIBC_TUNABLES");
    char buf[4096];

    if (!preload || !(strstr(preload, "mimalloc") || strstr(preload, "jemalloc") ||
                      strstr(preload, "tcmalloc"))) {
        return;   /* no foreign allocator interposed: glibc stack cache is safe */
    }
    if (tun && strstr(tun, KEY)) {
        return;   /* already set (incl. our own re-exec): do not loop */
    }
    if (tun && *tun) {
        snprintf(buf, sizeof(buf), "%s:%s=0", tun, KEY);
    } else {
        snprintf(buf, sizeof(buf), "%s=0", KEY);
    }
    setenv("GLIBC_TUNABLES", buf, 1);
    execv("/proc/self/exe", argv);
    /* execv returns only on failure: run on without it (reload may then abort). */
    fprintf(stderr, "[qdev-host][WARN] re-exec to set %s=0 failed: %s; the "
            "in-process renderer reload can abort under the preloaded allocator\n",
            KEY, strerror(errno));
}

int main(int argc, char **argv)
{
    ensure_reload_safe_allocator_env(argv);
    static const struct option lopts[] = {
        { "plugin", 1, 0, 'p' }, { "socket", 1, 0, 's' }, { "plugin-args", 1, 0, 'a' },
        { "display-p2p", 1, 0, 'P' }, { "display-bus", 1, 0, 'B' }, { "display-name", 1, 0, 'N' },
        { "vm-name", 1, 0, 'V' }, { "dump-dir", 1, 0, 'D' }, { "fps", 1, 0, 'f' }, { "verbose", 0, 0, 'v' },
        { "kms", 1, 0, 'K' }, { "on-connect", 1, 0, 1 }, { "on-disconnect", 1, 0, 2 },
        { "qemu-display", 1, 0, 'Q' }, { "qemu-display-dest", 1, 0, 3 }, { "qemu-console", 1, 0, 4 },
        { "stats-interval", 1, 0, 'S' }, { "idle-fps", 1, 0, 5 }, { "idle-after", 1, 0, 6 },
        { "head-origin", 1, 0, 7 }, { "desktop", 1, 0, 8 }, { "kms-copy", 0, 0, 9 }, { "control", 1, 0, 10 },
        { "qemu-qmp", 1, 0, 11 }, { "vm-qmp", 1, 0, 12 }, { "help", 0, 0, 'h' }, { 0 }
    };
    setup_limits();
    setup_cpu_affinity();
    int c;
    while ((c = getopt_long(argc, argv, "p:s:a:P:B:N:V:D:f:K:Q:S:vh", lopts, NULL)) != -1) {
        switch (c) {
        case 'p': opt.plugin = optarg; break;      case 's': opt.socket = optarg; break;
        case 'a': opt.plugin_args = optarg; break; case 'P': opt.display_p2p = optarg; break;
        case 'B': opt.display_bus = optarg; break; case 'N': opt.display_name = optarg; break;
        case 'V': opt.vm_name = optarg; break;     case 'D': opt.dump_dir = optarg; break;
        case 'f': opt.fps = atoi(optarg); break;   case 'v': opt.verbose = true; break;
        case 'K': opt.kms = optarg; break;         case 1: opt.on_connect = optarg; break;
        case 2: opt.on_disconnect = optarg; break; case 'Q': opt.qemu_display = optarg; break;
        case 3: opt.qemu_display_dest = optarg; break; case 4: opt.qemu_console = atoi(optarg); break;
        case 'S': opt.stats_interval = atoi(optarg); break;
        case 5: opt.idle_fps = atoi(optarg); break; case 6: opt.idle_after = atoi(optarg); break;
        case 7: opt.head_origin = optarg; break;   case 8: opt.desktop = optarg; break;
        case 9: opt.kms_copy = true; break;
        case 10: opt.control = optarg; break;      case 11: opt.qemu_qmp = optarg; break;
        case 12: opt.vm_qmp = optarg; break;
        default: usage();
        }
    }
    if (!opt.plugin || !opt.socket || opt.fps < 1 || opt.fps > 240) usage();

    listeners = g_ptr_array_new();
    exports = g_ptr_array_new();
    disp.sinks = g_ptr_array_new();
    static sink_t display1_sink = { "display1", display1_sink_scanout, display1_sink_update, NULL, display1_sink_flip };
    static sink_t console_props_sink = { "console-props", exports_sink_scanout, NULL };
    g_ptr_array_add(disp.sinks, &console_props_sink);
    g_ptr_array_add(disp.sinks, &display1_sink);

    static sink_t kms_sink = { "kms", kms_sink_scanout, kms_sink_update, NULL, kms_sink_flip };
    if (opt.kms) {
        kms = kms_open(opt.kms, opt.verbose);
        if (!kms) exit(1);
        kms_set_dump_done(kms, kms_dump_done, NULL);
        kms_set_allow_zero_copy(kms, !opt.kms_copy);
        g_ptr_array_add(disp.sinks, &kms_sink);
        g_timeout_add(1000, kms_hotplug_poll, NULL);
    }
    dma_map = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd < 0) { LOG("eventfd: %s", strerror(errno)); exit(1); }
    g_unix_fd_add(wake_fd, G_IO_IN, wake_cb, NULL);
    load_plugin();
    setup_vfu();
    disp_initial();
    setup_input_forwarding();
    setup_qmp();
    setup_display1();
    setup_control();
    if (!PLUGIN_DAMAGE) g_timeout_add(1000 / opt.fps, disp_tick, NULL);   /* else frame_ready() drives the sinks */
    if (abi >= 2 && ops->tick && ops->tick_ms) g_timeout_add(ops->tick_ms, plugin_tick, NULL);
    g_unix_signal_add(SIGUSR1, on_sigusr1, NULL);
    g_unix_signal_add(SIGUSR2, on_sigusr2, NULL);
    setup_term_signals();
    if (opt.stats_interval > 0) g_timeout_add_seconds(opt.stats_interval, on_stats_timer, NULL);

    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    return 0;
}
