/*
 * DRM/KMS sink for qdev-host: a real monitor as the output of the guest device.
 *
 * Two dumb buffers of the connector's mode size; the guest scanout is copied
 * (damage rectangles only) into the back buffer and page-flipped at vblank.
 * The connector's EDID is exported so the plugin can hand it to the guest, which
 * then picks a mode the monitor really has.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <glib.h>
#include <glib-unix.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include "kms-sink.h"
#include "panel-modes.h"

#define LOG(...) do { fprintf(stderr, "kms: " __VA_ARGS__); fputc('\n', stderr); } while (0)

typedef struct { int x0, y0, x1, y1; bool any; } rect_t;
/* has_sync / sync_fd (L118 U6b-2, a lessee sink): the dma-buf export of the buffer its CPU writes are bracketed on */
typedef struct { uint32_t handle, pitch, fb; uint64_t size; uint8_t *map; rect_t dirty; uint64_t epoch;
                 bool has_sync; int sync_fd; } dumb_t;
/* who presents the cursor: undecided until the first acknowledged SetCursor2 (plane) or the no-plane ENXIO (software) */
enum { CUR_PROBE, CUR_PLANE, CUR_SW };

struct kms {
    int fd;
    char *spec;                    /* L124 D-KMS-OPEN-BEFORE-VFU: "CARD[:CONNECTOR]" (kms_new), opened by kms_probe */
    char probe_why[256];           /* kms_probe's refusal ("no card: ...", "no connector: ...", "no CRTC: ..."), or "" */
    bool verbose;
    /* PANEL-HANDOVER-01: standby = this file does not hold DRM master (opened standby, or released): the entry points only
     * record the scanout and the cursor.  took = a take has captured saved (the CRTC as found then, kms_close restores it). */
    bool standby, took;
    bool lessee;                   /* L118 U6b-2: opened on a DRM lessee's fd (kms_open_lessee): the fd is borrowed, no
                                    * master of its own, no CRTC to restore; its CPU writes are bracketed (cpu_begin) */
    bool sync_said;                /* L118 U6b-2: a refused export or bracket was reported once */
    const char *release_failed;    /* R3: the step the last kms_release was refused at ("cursor-clear", "crtc-off",
                                    * "drop-master"), NULL after one that held */
    void (*before_drop)(void *); void *before_drop_ctx;   /* take-present R7: kms_set_before_drop */
    void (*probe_settled)(void *); void *probe_settled_ctx;   /* L124 OBV R8: kms_set_probe_settled */
    char card[32], conn_name[32];
    uint32_t conn_id, crtc_id;
    drmModeModeInfo mode;
    drmModeCrtc *saved;
    uint8_t *edid; uint32_t edid_len;
    bool panel_probed; panel_list_t panel;  /* L130 PANEL-MODES-01: the connector's guest list as kms_probe read it */
    dumb_t buf[2];
    int front;
    screen_dump_done_fn dump_done;
    void *dump_context;
    bool mode_set, flip_pending, enabled, damage_while_pending;
    /* zero-copy: the plugin memfd imported as a dma-buf and scanned out directly.  KMS-ZC-FLIP-01: every published
     * slot of one geometry keeps its own import and fb (zc[], made once, cached by memfd identity + offset); the mode is
     * set once (SETCRTC) and a slot change is a vblank-synchronised page flip, one in flight (zc_pend), a newer slot
     * latched for after its event (zc_want).  An fb that is scanned (zc_scan) or pending is never removed: RmFB of a
     * scanned fb disables the plane (drm.h DRM_IOCTL_MODE_RMFB), a dark vblank on the panel.  fetch_ready tells the host
     * that the slot it asked for is on screen, so it may fetch (and the plugin may reuse) older slots again. */
    bool allow_zc, zero_copy;
    int zc_memfd, zc_dmabuf;                       /* unused (-1): the per-slot imports below replaced them */
    struct zc_slot { bool used; dev_t dev; ino_t ino; uint32_t offset, w, h, stride; int dmabuf; uint32_t handle, fb; } zc[4];
    int zc_scan, zc_pend, zc_want;                 /* zc[] index + 1; 0: none (a zeroed sink holds no slot) */
    guint zc_retry, zc_ready_idle;                 /* refused-flip retry timer; deferred fetch_ready */
    guint zc_park;                                 /* KMS-ZC-SCALE: both display exits refused, retried (zc_scaled_exit) */
    bool resume_copy;                              /* the CRTC was turned off by zc_scaled_exit: kms_update sets it again */
    unsigned zc_refusals;                          /* consecutive refused flips of zc_want */
    unsigned zc_retry_ms;                          /* L124 D-KX-REFUSED-FLIP-RETRY-RATE: the interval zc_retry was armed
                                                    * with (16, or ZC_PARK_RETRY_MS after a refused escalation): what
                                                    * kms_unhold arms it with again; set only by zc_retry_set (R2) */
    /* R2 (QMAC 20261208T150215Z finding 2): the unscaled refusals other than EBUSY of the wanted slot zc_hard_slot (a
     * zc_want; another wanted slot counts afresh) - the slow retry's entry (the third) and its one notice
     * (zc_slow_noted); zc_refusals (all refusals, EBUSY too) still decides the escalation itself, as before */
    unsigned zc_hard;
    int zc_hard_slot;
    bool zc_slow_noted;
    /* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a) (kms-sink.h kms_set_escalate): the mode set a refused flip escalates to
     * (ZC_ESC_*), owed to the owner's thread; 0 none.  While owed the fetch gate stays shut (zc_fetch_blocked) */
    int esc_step, esc_err; const char *esc_why;
    void (*esc_ask)(void *); void *esc_ctx;
    void (*fetch_ready)(void *); void *fetch_ready_ctx;
    /* current guest scanout geometry and placement in the mode */
    uint32_t sw, sh, sstride; int ox, oy;
    const uint8_t *spix;
    /* L118 KMS-OWNER-FRAME-IOCTLS R2: spix points into spix_ref (a reference the sink holds) when it is a snapshot the
     * caller handed over (kms_scanout_snapshot: spix_in during that call); NULL when spix is the caller's own pointer */
    GBytes *spix_ref, *spix_in;
    /* KMS-ZC-SCALE: a zero-copy scanout of a size the connector has no mode for is scanned out by the CRTC's primary plane
     * scaled into the aspect-fit rectangle of the preferred mode (one atomic commit: src = the guest size, crtc = that
     * rectangle; the rest of the CRTC is background, black bars).  geo is the acknowledged placement: scaled only after
     * the kernel accepted the commit.  A refused commit leaves today's copy path (guest centered 1:1), logged once per
     * refused geometry (scale_refused). */
    bool atomic_cap;                               /* L118 U5: DRM_CLIENT_CAP_ATOMIC set (scaled_commit): universal planes on */
    /* L118 U5: the leases this file made (kms_lease), ended by lease_end before a release or close.  revoked (U5 R2): the
     * lease is revoked (or its lessee was already gone at the revoke) and only the final off of its CRTC is owed */
    /* L124 D-U6B-ORPHAN-TERMINAL R5 (QMAC 20261208T151949Z finding 2): gen - this sink's own number of the record
     * (lease_gen, never reused): the kernel's lessee ids are an IDR's, reused once a lessee is destroyed, so a record is
     * named by (lessee, gen); of the records with one lessee id only the newest can be the kernel's current lessee (the
     * older ones are marked revoked when the id is granted again: kms_lease) */
    struct { uint32_t lessee, conn, crtc; char name[32]; bool revoked; uint64_t gen; } lease[4];
    uint64_t lease_gen;
    int nlease;
    uint32_t crtc_index;                           /* the CRTC's index in drmModeRes.crtcs (possible_crtcs bit) */
    uint32_t primary_id;                           /* the primary plane last seen bound to this CRTC (0: never seen) */
    struct { bool scaled; uint32_t sw, sh; int dx, dy; uint32_t dw, dh; uint32_t plane; } geo;
    struct { uint32_t w, h, mw, mh; } scale_refused;
    guint ev_watch;
    /* L124 QDEVHOST-PANEL-BAR0-01: held (kms_hold .. kms_unhold) = one other thread runs a panel transition on this
     * sink and the main loop runs none of its code: its loop sources are off the loop, marked SRC_HELD */
    bool held;
    /* Entry points (kms_scanout, kms_update, kms_cursor) only record the desired state; the checked commits below change
     * the acknowledged fields (mode_set, zero_copy, mode, front, the cursor's on/bound) and say so in the log.
     * crtc_epoch: ++ on every acknowledged CRTC configuration (mode set, zero-copy switch, scanout off->on).
     * scan_epoch: ++ on every geometry or on/off change; a buffer of an older epoch is redrawn whole before it is shown.
     * flips_abandoned: completions still owed for flips a transition stopped waiting for (swallowed on arrival). */
    uint64_t crtc_epoch, scan_epoch;
    uint32_t flips_abandoned;
    bool flip_failed, off_failed, setup_failed;   /* log latches: one line per failure streak */
    /* hardware cursor: two buffers of the driver's cursor size, alternated per image */
    /* the cursor: desired (have/cur/hot, visible, x, y) and acknowledged (on, bound, epoch) plane state */
    struct { dumb_t bo[2]; int cur; uint32_t cw, ch, w, h, hot_x, hot_y; int32_t x, y; bool have, visible, on; uint64_t sets, moves;
             int owner;                  /* CUR_PROBE, CUR_PLANE or CUR_SW; never leaves PLANE or SW */
             bool refused;               /* the plane refused the current image in CRTC configuration refused_epoch */
             uint64_t refused_epoch;
             int bound;                  /* while on: the buffer the plane holds (kernel-acknowledged), never rewritten */
             uint64_t epoch;             /* crtc_epoch of the last acknowledged SetCursor2 */
             bool clear_failed;          /* the last clear was refused: the plane still holds bo[bound]; retried */
             int clear_err;              /* R3: the errno of that refusal */
             bool move_failed;           /* the last MoveCursor was refused (logged once) */
             bool probed;                /* PROBE without a plane buffer: the no-plane probe was made for this image */
             bool copy_lost;             /* PROBE: the software copy of the current image could not be kept */
             /* software cursor (no cursor plane, e.g. simpledrm): its own copy, blended into the copied frames at x, y */
             uint32_t *img, iw, ih; int32_t dx, dy; uint32_t dw, dh;
             /* KMS-ZC-SCALE: the glyph as the guest defined it (for the plane; NULL for the software owner) and the
              * scale it is rendered at in bo[cur] (rk: dw, sw, dh, sh of the scanout geometry, 1/1 when 1:1); hot_x,
              * hot_y above are the rendered (scaled) hotspot, ohx, ohy the guest's */
             uint32_t *orig, ow, oh, ohx, ohy, rk[4];
             bool rescale_failed;                /* the last re-render for a new scale found no buffer (logged once) */
             uint32_t fit_w, fit_h, fit_key[4];  /* the last image/scale logged as drawn smaller to fit the plane */ } cursor;
    /* stats */
    struct { uint64_t flips, bytes; double lat_sum, lat_max, copy_sum, copy_max; double t_first_damage; double t_last_print; } st;
    /* L177 D1-RECV-STATS (behaviour-neutral diagnostic, kms_recv_stats): on - kms_set_recv_stats (off by default: no
     * diagnostic clock read, no counter written); t_flip_req - the monotonic time just before the request of the page
     * flip in flight (0: none, or abandoned); the window's completed flips and their request -> event dispatch time;
     * the cursor ioctls and their duration, [1] issued while a page flip was pending, [0] not */
    struct { bool on; double t_flip_req; kms_recv_stats_t w; } rs;
};

static void cursor_sync(kms_t *k);
static bool cursor_clear(kms_t *k);
static void sw_cursor_blend(kms_t *k, dumb_t *b);
static void sw_cursor_place(kms_t *k);
static int drm_err(int r);
static void flip_abandon(kms_t *k);
static int lease_end(kms_t *k, int i, const char **step);

#define ZC_N ((int)(sizeof(((kms_t *)0)->zc) / sizeof(((kms_t *)0)->zc[0])))

/* L124 QDEVHOST-PANEL-BAR0-01: the sink's main-loop sources (DRM events, the refused-flip retry, the park retry, the
 * deferred fetch_ready).  While the sink is held, a source is not on the loop: its id is SRC_HELD (true, as an armed
 * one: zc_fetch_blocked and the park checks read it so), one armed meanwhile is marked the same, and kms_unhold puts
 * every marked one on the loop again.  src_drop ends one either way. */
#define SRC_HELD G_MAXUINT
#define SRC_ARM(k, expr) ((k)->held ? SRC_HELD : (expr))
static void src_drop(guint *id) { if (*id && *id != SRC_HELD) g_source_remove(*id); *id = 0; }

/* L124 QDEVHOST-PANEL-BAR0-01 (D-KMS-OWNER-FRAME-IOCTLS): an entry of this sink that the main loop ran for over 100 ms -
 * DRM ioctls waiting for a modeset lock another DRM client holds, while the guest's BAR0 waits for the loop too - is
 * logged (debug, -v) with its name and duration.  A held sink's entries run on the transition's thread: not logged. */
static double now_s(void);
typedef struct { kms_t *k; const char *what; double t0; } slow_t;
static void slow_end(slow_t *s)
{
    if (s->k->held || !s->k->verbose) return;
    double ms = (now_s() - s->t0) * 1e3;
    if (ms > 100) LOG("slow: %s took %.0f ms on the main loop (%s %s)", s->what, ms, s->k->card, s->k->conn_name);
}
#define SLOW_NOTE(k, what) slow_t slow_ __attribute__((cleanup(slow_end))) = { (k), (what), now_s() }

/* L177 D1-RECV-STATS: the diagnostic's clock (a test may count its reads; the same monotonic clock as now_s) */
#ifndef KMS_RS_CLOCK
#define KMS_RS_CLOCK() now_s()
#endif
/* one cursor ioctl of duration since t0, issued with a page flip pending or not (counters only; enabled sinks only) */
static void rs_cursor_note(kms_t *k, bool pending, double t0)
{
    const double ms = (KMS_RS_CLOCK() - t0) * 1e3;
    const int i = pending ? 1 : 0;
    k->rs.w.cursor_ioctls[i]++;
    k->rs.w.cursor_ms_sum[i] += ms;
    if (ms > k->rs.w.cursor_ms_max[i]) k->rs.w.cursor_ms_max[i] = ms;
}
/* the call is made exactly as before (once, its result returned); a disabled sink only makes it, an enabled one also
 * records its duration and the flip state at its issue */
#define RS_CURSOR(k, call) __extension__ ({ int rs_r_;                                                               \
        if (!(k)->rs.on) rs_r_ = (call);                                                                          \
        else { const bool rs_p_ = (k)->flip_pending; const double rs_t_ = KMS_RS_CLOCK(); rs_r_ = (call);         \
               rs_cursor_note((k), rs_p_, rs_t_); }                                                               \
        rs_r_; })

static void zc_slot_free(kms_t *k, int i)
{
    struct zc_slot *z = &k->zc[i];
    if (!z->used) return;
    if (z->fb) drmModeRmFB(k->fd, z->fb);
    if (z->handle) { struct drm_gem_close c = { .handle = z->handle }; drmIoctl(k->fd, DRM_IOCTL_GEM_CLOSE, &c); }
    if (z->dmabuf >= 0) close(z->dmabuf);
    memset(z, 0, sizeof(*z));
}

/* L124 D-KX-REFUSED-FLIP-RETRY-RATE R2 (QMAC 20261208T150215Z finding 1): the one place the refused-flip retry is
 * armed or dropped.  ms > 0: a retry of zc_want wanted every ms - an armed one of that interval is kept (its deadline
 * not postponed by another attempt), one of another interval replaced; ms 0: none wanted (the wanted slot shown, in
 * flight, or no longer wanted) - dropped.  On a held sink (a transition's thread) zc_retry is only 0 or SRC_HELD (kms_hold
 * took every source off the loop): only the interval is recorded, kms_unhold arms it; no GLib call. */
static gboolean zc_retry_cb(gpointer data);
static void zc_retry_set(kms_t *k, unsigned ms)
{
    if (ms && k->zc_retry && k->zc_retry_ms == ms) return;
    src_drop(&k->zc_retry);                        /* SRC_HELD: forgotten only */
    k->zc_retry_ms = ms;
    if (ms) k->zc_retry = SRC_ARM(k, g_timeout_add(ms, zc_retry_cb, k));
}
static void zc_hard_reset(kms_t *k) { k->zc_hard = 0; k->zc_hard_slot = 0; k->zc_slow_noted = false; }

/* only once nothing of ours scans the imports (after SETCRTC to another fb or off, or at close) */
static void zc_release(kms_t *k)
{
    zc_retry_set(k, 0);
    src_drop(&k->zc_park);
    if (k->zc_pend) flip_abandon(k);              /* the commit that replaced it completed it; its event is swallowed */
    for (int i = 0; i < ZC_N; i++) zc_slot_free(k, i);
    k->zc_scan = k->zc_pend = k->zc_want = 0;
    k->zc_refusals = 0;
    zc_hard_reset(k);
    k->zero_copy = false;
    k->geo.scaled = false;
}

static bool zc_slot_busy(kms_t *k, int i) { return i + 1 == k->zc_scan || i + 1 == k->zc_pend || i + 1 == k->zc_want; }

/* the slot's fb, imported and added once per (memfd identity, offset, geometry); -1 on refusal (nothing scanned is
 * touched: only free or idle cache entries are reused) */
static int zc_slot_get(kms_t *k, int memfd, uint32_t off, uint32_t w, uint32_t h, uint32_t stride)
{
    struct stat st;
    if (fstat(memfd, &st) < 0) { LOG("zero-copy: fstat: %s", strerror(errno)); return -1; }
    for (int i = 0; i < ZC_N; i++) {
        struct zc_slot *z = &k->zc[i];
        if (z->used && z->dev == st.st_dev && z->ino == st.st_ino && z->offset == off && z->w == w && z->h == h &&
            z->stride == stride) return i;
    }
    int n = -1;
    for (int i = 0; i < ZC_N && n < 0; i++) if (!k->zc[i].used) n = i;
    for (int i = 0; i < ZC_N && n < 0; i++) if (!zc_slot_busy(k, i)) { zc_slot_free(k, i); n = i; }
    if (n < 0) { LOG("zero-copy: no free slot entry"); return -1; }
    long page = sysconf(_SC_PAGESIZE);
    uint64_t len = (uint64_t)stride * h;
    uint64_t aoff = off & ~(uint64_t)(page - 1), alen = ((off + len + page - 1) & ~(uint64_t)(page - 1)) - aoff;
    if (aoff + alen > (uint64_t)st.st_size) { LOG("zero-copy: scanout beyond the memfd"); return -1; }
    int seals = fcntl(memfd, F_GET_SEALS);
    if (seals < 0 || !(seals & F_SEAL_SHRINK)) {
        if (fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) { LOG("zero-copy: memfd cannot be sealed (F_SEAL_SHRINK): %s", strerror(errno)); return -1; }
    }
    int ufd = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    if (ufd < 0) { LOG("zero-copy: /dev/udmabuf: %s", strerror(errno)); return -1; }
    /* only the slot: udmabuf refuses buffers above its size_limit_mb (64 MB by default) */
    struct udmabuf_create c = { .memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = aoff, .size = alen };
    int dmabuf = ioctl(ufd, UDMABUF_CREATE, &c);
    close(ufd);
    if (dmabuf < 0) { LOG("zero-copy: UDMABUF_CREATE (offset %llu, %llu bytes): %s", (unsigned long long)aoff, (unsigned long long)alen, strerror(errno)); return -1; }
    uint32_t handle;
    if (drmPrimeFDToHandle(k->fd, dmabuf, &handle) < 0) { LOG("zero-copy: drmPrimeFDToHandle: %s", strerror(errno)); close(dmabuf); return -1; }
    uint32_t handles[4] = { handle }, pitches[4] = { stride }, offsets[4] = { (uint32_t)(off - aoff) }, fb;
    if (drmModeAddFB2(k->fd, w, h, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &fb, 0) < 0) {
        LOG("zero-copy: drmModeAddFB2 %ux%u pitch %u offset %u: %s", w, h, stride, offsets[0], strerror(errno));
        struct drm_gem_close gc = { .handle = handle }; drmIoctl(k->fd, DRM_IOCTL_GEM_CLOSE, &gc); close(dmabuf);
        return -1;
    }
    k->zc[n] = (struct zc_slot){ .used = true, .dev = st.st_dev, .ino = st.st_ino, .offset = off, .w = w, .h = h,
                                 .stride = stride, .dmabuf = dmabuf, .handle = handle, .fb = fb };
    return n;
}

/* KMS-ZC-SCALE: the aspect-fit placement of a sw x sh scanout in a mw x mh mode - the largest rectangle of the scanout's
 * aspect inside the mode, rounded to whole pixels, centered (a 4:3 scanout on a 16:10 mode: full height, bars left and
 * right; 16:9 on 16:10: full width, bars above and below) */
typedef struct { int x, y; uint32_t w, h; } fit_t;
static fit_t aspect_fit(uint32_t mw, uint32_t mh, uint32_t sw, uint32_t sh)
{
    fit_t f;
    if ((uint64_t)sw * mh <= (uint64_t)sh * mw) {  /* as tall or taller than the mode: full height */
        f.h = mh; f.w = (uint32_t)(((uint64_t)sw * mh * 2 + sh) / (2 * (uint64_t)sh));
    } else {                                        /* wider: full width */
        f.w = mw; f.h = (uint32_t)(((uint64_t)sh * mw * 2 + sw) / (2 * (uint64_t)sw));
    }
    if (f.w < 1) f.w = 1;
    if (f.h < 1) f.h = 1;
    if (f.w > mw) f.w = mw;
    if (f.h > mh) f.h = mh;
    f.x = (int)(mw - f.w) / 2; f.y = (int)(mh - f.h) / 2;
    return f;
}

/* a property's id on a KMS object by name (0: none) and, optionally, its current value */
static uint32_t obj_prop(kms_t *k, uint32_t obj, uint32_t type, const char *name, uint64_t *value)
{
    drmModeObjectProperties *props = drmModeObjectGetProperties(k->fd, obj, type);
    uint32_t id = 0;
    for (uint32_t i = 0; props && i < props->count_props && !id; i++) {
        drmModePropertyRes *p = drmModeGetProperty(k->fd, props->props[i]);
        if (p && !strcmp(p->name, name)) { id = p->prop_id; if (value) *value = props->prop_values[i]; }
        if (p) drmModeFreeProperty(p);
    }
    if (props) drmModeFreeObjectProperties(props);
    return id;
}

/* The CRTC's primary plane - the one a legacy page flip of the slots uses (drm_mode_page_flip_ioctl takes crtc->primary;
 * a legacy SETCRTC binds exactly that plane).  Only an association the kernel shows is admitted (QMAC R1 item 1):
 *   - the one primary plane bound to this CRTC now (remembered: k->primary_id);
 *   - this CRTC unbound: the remembered plane if it is still unbound and can drive it, else the one compatible unbound
 *     primary plane if there is exactly one.
 * A primary plane bound to another CRTC is never taken.  0: not identifiable (the caller keeps the centered copy). */
static uint32_t primary_plane(kms_t *k)
{
    drmModePlaneRes *pr = drmModeGetPlaneResources(k->fd);
    uint32_t bound = 0, nbound = 0, unbound = 0, nunbound = 0, remembered = 0;
    for (uint32_t i = 0; pr && i < pr->count_planes; i++) {
        uint64_t type = 0;
        if (!obj_prop(k, pr->planes[i], DRM_MODE_OBJECT_PLANE, "type", &type) || type != DRM_PLANE_TYPE_PRIMARY) continue;
        drmModePlane *p = drmModeGetPlane(k->fd, pr->planes[i]);
        if (!p) continue;
        if (p->crtc_id == k->crtc_id) { bound = p->plane_id; nbound++; }
        else if (!p->crtc_id && (p->possible_crtcs & (1u << k->crtc_index))) {
            unbound = p->plane_id; nunbound++;
            if (p->plane_id == k->primary_id) remembered = p->plane_id;
        }
        drmModeFreePlane(p);
    }
    if (pr) drmModeFreePlaneResources(pr);
    if (nbound) { if (nbound == 1) k->primary_id = bound; return nbound == 1 ? bound : 0; }
    if (remembered) return remembered;
    return nunbound == 1 ? unbound : 0;
}

/* One atomic commit: the mode on the CRTC, the connector on it, and the primary plane scanning fb (sw x sh) scaled into f.
 * 0 or the kernel's errno; *why names the step that failed.  All or nothing (an atomic commit that fails changes
 * nothing): the old picture stays. */
static int scaled_commit(kms_t *k, uint32_t fb, const drmModeModeInfo *mode, uint32_t sw, uint32_t sh, const fit_t *f,
                         uint32_t *plane_out, const char **why)
{
    int r = drmSetClientCap(k->fd, DRM_CLIENT_CAP_ATOMIC, 1);
    if (r < 0) { *why = "no atomic modesetting (DRM_CLIENT_CAP_ATOMIC)"; return drm_err(r); }
    k->atomic_cap = true;                          /* L118 U5: universal planes are on for this file from now on */
    uint32_t plane = primary_plane(k);
    if (!plane) { *why = "the CRTC's primary plane is not identifiable"; return ENOENT; }
    static const char *const pn[] = { "FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H", "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H" };
    const uint64_t pv[] = { fb, k->crtc_id, 0, 0, (uint64_t)sw << 16, (uint64_t)sh << 16, (uint64_t)(int64_t)f->x,
                            (uint64_t)(int64_t)f->y, f->w, f->h };
    uint32_t pid[10];
    for (int i = 0; i < 10; i++)
        if (!(pid[i] = obj_prop(k, plane, DRM_MODE_OBJECT_PLANE, pn[i], NULL))) { *why = "plane property missing"; return ENOENT; }
    uint32_t mode_id = obj_prop(k, k->crtc_id, DRM_MODE_OBJECT_CRTC, "MODE_ID", NULL);
    uint32_t active = obj_prop(k, k->crtc_id, DRM_MODE_OBJECT_CRTC, "ACTIVE", NULL);
    uint32_t conn_crtc = obj_prop(k, k->conn_id, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", NULL);
    if (!mode_id || !active || !conn_crtc) { *why = "CRTC/connector property missing"; return ENOENT; }
    uint32_t blob = 0;
    r = drmModeCreatePropertyBlob(k->fd, mode, sizeof(*mode), &blob);
    if (r < 0) { *why = "mode blob"; return drm_err(r); }
    int e = 0;
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    if (!req) { *why = "atomic request"; e = ENOMEM; goto out; }
    bool ok = drmModeAtomicAddProperty(req, k->conn_id, conn_crtc, k->crtc_id) >= 0 &&
              drmModeAtomicAddProperty(req, k->crtc_id, mode_id, blob) >= 0 &&
              drmModeAtomicAddProperty(req, k->crtc_id, active, 1) >= 0;
    for (int i = 0; i < 10 && ok; i++) ok = drmModeAtomicAddProperty(req, plane, pid[i], pv[i]) >= 0;
    if (!ok) { *why = "atomic request"; e = ENOMEM; goto out; }
    r = drmModeAtomicCommit(k->fd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, NULL);
    if (r < 0) { e = drm_err(r); *why = "atomic commit"; }
out:
    if (req) drmModeAtomicFree(req);
    drmModeDestroyPropertyBlob(k->fd, blob);      /* the committed state keeps its own reference */
    if (!e) *plane_out = plane;
    return e;
}

/* PANEL-TAKE-FOREIGN-PLANES-01 (apple-virgl _display FIX_CANDIDATE-PANEL-TAKE-FOREIGN-PLANES-20261227; coordinator
 * decision 2026-12-27: a refused switch-off is logged and the take proceeds).  At the take, every plane another master
 * left bound to the CRTC we present on (k->crtc_id, and only that CRTC) is switched off in one atomic commit, before our
 * first present: atomic commits are incremental and a legacy SETCRTC rebinds crtc->primary only, so nothing of ours would
 * ever replace such a plane.  Evidence: A16 debugfs dri/2 state 20261227T202007Z - after the rescue kwin had the panel,
 * plane 98 (cursor-type, fb "allocated by = kwin_wayland", no kwin process alive: its fb outlives its file) stayed on the
 * panel's CRTC next to our primary: two cursors.  Kept: the CRTC's primary plane (primary_plane; when that is not
 * identifiable, every primary-type plane - our present replaces the primary's fb in this take).  Our own cursor is never
 * up at a take (kms_release clears it; cursor_sync does not run in standby): cursor_sync sets it again after the present.
 * Switching a plane off needs no modeset (flags 0, blocking).  No foreign plane: no commit and no line.
 * PANEL-LEASE-FOREIGN-PLANES-02 (coordinator 2026-12-27): the same for the CRTC kms_lease is about to lease (the lessor,
 * top-level master, owns it until the grant; debugfs 20261227T202007Z: kwin's plane 104 stayed on the HDMI lessee's
 * CRTC 111) - there `own` is false: every primary-type plane is kept (the lessee's mode set rebinds that CRTC's primary;
 * which plane that is, is the kernel's knowledge) and the lease proceeds on a refusal.
 * what: the line's step ("panel take", "lease HDMI-A-1"); goes_on: what proceeds on a refusal ("take", "lease"). */
static void foreign_planes_off(kms_t *k, uint32_t crtc, bool own, const char *what, const char *goes_on)
{
    int r = drmSetClientCap(k->fd, DRM_CLIENT_CAP_ATOMIC, 1);
    if (r < 0) {
        LOG("%s %s: %s: no atomic modesetting (%s): planes another master left on CRTC %u are not checked",
            k->card, k->conn_name, what, strerror(drm_err(r)), crtc);
        return;
    }
    k->atomic_cap = true;                          /* as scaled_commit: universal planes are on for this file from now on */
    drmModePlaneRes *pr = drmModeGetPlaneResources(k->fd);
    if (!pr) {
        LOG("%s %s: %s: the plane list is not readable (%s): planes another master left on CRTC %u are not checked",
            k->card, k->conn_name, what, strerror(errno), crtc);
        return;
    }
    const uint32_t keep = own ? primary_plane(k) : 0;
    uint32_t *ids = calloc(pr->count_planes ? pr->count_planes : 1, sizeof(uint32_t));
    char names[256] = "";
    size_t nl = 0;
    int n = 0;
    for (uint32_t i = 0; ids && i < pr->count_planes; i++) {
        drmModePlane *p = drmModeGetPlane(k->fd, pr->planes[i]);
        if (!p) continue;
        const bool ours_crtc = p->crtc_id == crtc;
        drmModeFreePlane(p);
        if (!ours_crtc || pr->planes[i] == keep) continue;
        uint64_t type = DRM_PLANE_TYPE_OVERLAY;
        obj_prop(k, pr->planes[i], DRM_MODE_OBJECT_PLANE, "type", &type);
        if (!keep && type == DRM_PLANE_TYPE_PRIMARY) continue;
        ids[n++] = pr->planes[i];
        if (nl < sizeof(names))
            nl += (size_t)snprintf(names + nl, sizeof(names) - nl, "%s%u %s", n > 1 ? ", " : "", pr->planes[i],
                                   type == DRM_PLANE_TYPE_CURSOR ? "cursor" : type == DRM_PLANE_TYPE_PRIMARY ? "primary" : "overlay");
    }
    drmModeFreePlaneResources(pr);
    if (!n) { free(ids); return; }
    drmModeAtomicReq *req = drmModeAtomicAlloc();
    bool ok = req != NULL;
    for (int i = 0; i < n && ok; i++) {
        uint32_t fb_prop = obj_prop(k, ids[i], DRM_MODE_OBJECT_PLANE, "FB_ID", NULL);
        uint32_t crtc_prop = obj_prop(k, ids[i], DRM_MODE_OBJECT_PLANE, "CRTC_ID", NULL);
        ok = fb_prop && crtc_prop && drmModeAtomicAddProperty(req, ids[i], fb_prop, 0) >= 0 &&
             drmModeAtomicAddProperty(req, ids[i], crtc_prop, 0) >= 0;
    }
    int e = ok ? 0 : ENOMEM;
    if (ok) { r = drmModeAtomicCommit(k->fd, req, 0, NULL); if (r < 0) e = drm_err(r); }
    if (req) drmModeAtomicFree(req);
    free(ids);
    if (e)
        LOG("%s %s: %s: switching off %d plane(s) another master left on CRTC %u (%s) refused: %s; they stay visible, "
            "the %s proceeds", k->card, k->conn_name, what, n, crtc, names, strerror(e), goes_on);
    else
        LOG("%s %s: %s: %d plane(s) another master left on CRTC %u switched off (%s)", k->card, k->conn_name, what, n,
            crtc, names);
}

/* the mode set that starts (or re-places) zero-copy: SETCRTC straight to the slot's fb, or with f (KMS-ZC-SCALE) the
 * atomic commit scaling it into f (the old picture, ours or not, stays until this commit replaces it); the sink's mode is
 * the caller's to commit after this acknowledgement.  A refused scaled commit is the caller's to log (*why, *err). */
static bool zc_modeset(kms_t *k, int i, const drmModeModeInfo *mode, const fit_t *f, const char **why, int *err)
{
    uint32_t plane = 0;
    if (f) {
        const char *w = NULL;
        int e = scaled_commit(k, k->zc[i].fb, mode, k->zc[i].w, k->zc[i].h, f, &plane, &w);
        if (e) { if (why) *why = w; if (err) *err = e; return false; }
    } else if (drmModeSetCrtc(k->fd, k->crtc_id, k->zc[i].fb, 0, 0, &k->conn_id, 1, (drmModeModeInfoPtr)mode) < 0) {
        LOG("zero-copy: drmModeSetCrtc: %s", strerror(errno)); return false;
    }
    flip_abandon(k);                               /* any flip in flight (copied or ours) is completed by this commit */
    k->zc_scan = i + 1; k->zc_pend = k->zc_want = 0; k->zc_refusals = 0;
    zc_hard_reset(k); zc_retry_set(k, 0);          /* R2: the wanted slot is shown: no retry of it */
    k->zero_copy = true; k->mode_set = true;
    k->geo.scaled = f != NULL;                     /* SETCRTC puts the primary plane back to the whole mode */
    if (f) {
        k->geo.sw = k->zc[i].w; k->geo.sh = k->zc[i].h; k->geo.dx = f->x; k->geo.dy = f->y;
        k->geo.dw = f->w; k->geo.dh = f->h; k->geo.plane = plane;
    }
    drmModeCrtc *c = drmModeGetCrtc(k->fd, k->crtc_id);
    if (f)
        LOG("zero-copy: %s scans out the device memfd directly, scaled: primary plane %u fb %u, %ux%u pitch %u offset %u "
            "-> %ux%u at +%d+%d in %ux%u", k->conn_name, plane, k->zc[i].fb, k->zc[i].w, k->zc[i].h, k->zc[i].stride,
            k->zc[i].offset, f->w, f->h, f->x, f->y, mode->hdisplay, mode->vdisplay);
    else
        LOG("zero-copy: %s scans out the device memfd directly: CRTC fb %u (ours %u), %ux%u pitch %u offset %u",
            k->conn_name, c ? c->buffer_id : 0, k->zc[i].fb, k->zc[i].w, k->zc[i].h, k->zc[i].stride, k->zc[i].offset);
    if (c) drmModeFreeCrtc(c);
    return true;
}

static bool zc_fetch_blocked(const kms_t *k)
{
    return k->zc_pend || k->zc_want || k->zc_park || k->esc_step;
}

static gboolean zc_ready_cb(gpointer data)
{
    kms_t *k = data;
    k->zc_ready_idle = 0;
    /* the live state, not the one when it was queued (QMAC R2 item 1): a flip requested since then is in flight, or a
     * wanted slot is latched - the host's wait for it is released by its own completion, not by this older one */
    if (k->fetch_ready && !zc_fetch_blocked(k)) k->fetch_ready(k->fetch_ready_ctx);
    return G_SOURCE_REMOVE;
}
/* the last requested slot is on screen (or zero-copy ended): the host may fetch again.  From the DRM event handler the
 * callback runs at once; from inside kms_scanout (the host's own call) it is deferred to the main loop. */
static void zc_ready(kms_t *k, bool now)
{
    if (!k->fetch_ready || zc_fetch_blocked(k)) return;
    if (now) { src_drop(&k->zc_ready_idle); k->fetch_ready(k->fetch_ready_ctx); }
    else if (!k->zc_ready_idle) k->zc_ready_idle = SRC_ARM(k, g_idle_add(zc_ready_cb, k));
}

static gboolean zc_retry_cb(gpointer data);
static void scanout_set(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                        int memfd, uint32_t offset);
#define ZC_SCALED_RETRIES 64                       /* refused flips of a scaled scanout before the copy path (~1 s) */
#define ZC_PARK_RETRY_MS 1000                      /* both display exits refused: how often they are tried again */

static void zc_unpark(kms_t *k) { src_drop(&k->zc_park); }
static gboolean zc_park_cb(gpointer data);

/* The copied setup refused and the previous import is still scanned. Disable it or hold both producer slots. */
static void zc_off_or_park(kms_t *k, bool report)
{
    int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    if (r == 0) {
        zc_release(k);
        k->mode_set = false;
        k->crtc_epoch++; k->scan_epoch++;
        k->resume_copy = true;
        LOG("zero-copy: the copied mode set was refused: CRTC off, screen blanked; the next frame sets the copied mode again");
        return;
    }
    if (report) LOG("zero-copy: the copied mode set and CRTC off both refused (%s): the device memfd stays on screen, no new "
                    "frame is fetched; retried every %d ms", strerror(drm_err(r)), ZC_PARK_RETRY_MS);
    k->zc_refusals = 0;
    zc_hard_reset(k);
    k->zc_park = SRC_ARM(k, g_timeout_add(ZC_PARK_RETRY_MS, zc_park_cb, k));
}

/* KMS-ZC-SCALE (QMAC R1 item 2, R2 item 1): a scaled scanout whose slot flips stay refused, and whose scaled re-commit is
 * refused too, ends here - not in the 16 ms flip retry.  The host's fetch gate opens only once nothing of ours that the
 * producer may write is on screen; until then the scanned slot and the wanted one are the two last fetched slots, which
 * the producer keeps unwritten (QDP_F_SCANOUT_RETAIN2), so the wanted slot stays latched (zc_want: the gate stays shut).
 * The display exits, in order:
 *   1. the copied mode set: the wanted frame (the last scanout's pixels) centered 1:1 replaces the scanned import; the
 *      imports go only after SETCRTC acknowledged it (scanout_set);
 *   2. the CRTC off (SETCRTC 0): acknowledged, the imports go and the screen is dark; the next frame from the host
 *      (kms_update) sets the copied mode again (resume_copy).
 * Both refused (parked, the terminal state): the import stays scanned and imported, the wanted slot stays latched, so
 * the gate stays shut and the producer keeps both slots; the exits are tried again every ZC_PARK_RETRY_MS until one is
 * acknowledged.  One line for the transition (per geometry), one when parked. */
static void zc_scaled_exit(kms_t *k, const char *why, int err)
{
    zc_retry_set(k, 0);
    zc_unpark(k);
    if (why) {
        if (!(k->scale_refused.w == k->sw && k->scale_refused.h == k->sh && k->scale_refused.mw == k->mode.hdisplay &&
              k->scale_refused.mh == k->mode.vdisplay))
            LOG("zero-copy: the scaled scanout %ux%u -> %ux%u on %s cannot be presented (%s: %s): copy path, guest centered 1:1",
                k->sw, k->sh, k->geo.dw, k->geo.dh, k->conn_name, why, strerror(err));
        k->scale_refused.w = k->sw; k->scale_refused.h = k->sh; k->scale_refused.mw = k->mode.hdisplay; k->scale_refused.mh = k->mode.vdisplay;
    }
    scanout_set(k, k->spix, k->sw, k->sh, k->sstride, true, -1, 0);         /* exit 1 */
    if (k->zero_copy) zc_off_or_park(k, why != NULL);                      /* exit 2 */
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a): the mode sets a refused flip escalates to - the SETCRTC (or scaled commit)
 * after 3 refusals, the scaled exits (copied SETCRTC, CRTC off), their park retry - may wait in the kernel.  Reached on
 * the owner's main loop (the retry timers, a flip event, the host's flip), the step is owed instead: no retry timer, the
 * wanted slot latched (the fetch gate shut, zc_fetch_blocked), and the owner asked once to run it on its own thread
 * (kms_escalate_snapshot, the sink held).  Held (already that thread) or with no owner hook: here, as before. */
enum { ZC_ESC_FLIP = 1, ZC_ESC_EXIT, ZC_ESC_PARK };
static bool zc_defer(kms_t *k, int step, const char *why, int err)
{
    if (k->held || !k->esc_ask) return false;
    zc_retry_set(k, 0);                            /* (L124 R2: the retry only through zc_retry_set; zc_hard kept) */
    zc_unpark(k);
    if (!k->esc_step) {
        k->esc_step = step; k->esc_why = why; k->esc_err = err;
        k->esc_ask(k->esc_ctx);
    }
    return true;
}
static gboolean zc_park_cb(gpointer data)
{
    kms_t *k = data;
    SLOW_NOTE(k, "zero-copy park retry");
    k->zc_park = 0;
    if (k->zero_copy && !k->zc_pend && !zc_defer(k, ZC_ESC_PARK, NULL, 0)) zc_scaled_exit(k, NULL, 0);
    zc_ready(k, true);
    return G_SOURCE_REMOVE;
}

/* R2 (QMAC 20261208T150215Z findings 2, 3): the retry interval once an unscaled flip and its SETCRTC were both refused.
 * The first two refusals other than EBUSY of the wanted slot keep the flip rate (16 ms); from the third (zc_hard) the
 * retry is ZC_PARK_RETRY_MS, the scaled exits' accepted park interval - an owner choice that bounds the modeset retries
 * of a refusal that persists, not a kernel property: a refusal other than EBUSY can be transient (drm_plane.c
 * drm_mode_page_flip_ioctl: ENOMEM allocating the event; drm_atomic_helper.c: ENOMEM allocating the state), and such a
 * transient refusal is then retried up to one nominal interval later (a held sink starts the interval afresh at
 * kms_unhold; the loop and the ioctls add their own time).  A new scanout or a flip event still tries at once.  One line
 * when the slow retry is entered for that slot, naming the refusals seen. */
static unsigned zc_refused_retry_ms(kms_t *k, int flip_err)
{
    if (k->zc_hard < 3) return 16;
    if (!k->zc_slow_noted)
        LOG("zero-copy: the flip to the wanted slot (%s; %u refusals other than EBUSY of it) and the mode set to it (its "
            "error above) refused: the old frame stays; retried every %d ms (nominal), or at once on a new scanout or "
            "flip event", strerror(flip_err), k->zc_hard, ZC_PARK_RETRY_MS);
    k->zc_slow_noted = true;
    return ZC_PARK_RETRY_MS;
}
/* after 3 refused flips (not EBUSY) of zc_want: the acknowledged placement; a scaled scanout is re-committed scaled
 * (SETCRTC cannot scan a smaller fb), refused: the scaled exits.  L124 D-KX-REFUSED-FLIP-RETRY-RATE: an unscaled one
 * refused (the flip and its SETCRTC): the old frame stays and the slot latched; the retry's interval:
 * zc_refused_retry_ms.  Residual (a): on the owner's thread (kms_escalate_snapshot, the sink held) zc_retry_set only
 * records that interval (SRC_HELD) and kms_unhold arms it */
static void zc_flip_escalate(kms_t *k, int e)
{
    fit_t f = { k->geo.dx, k->geo.dy, k->geo.dw, k->geo.dh };
    const char *why = "page flip"; int err = e;
    if (zc_modeset(k, k->zc_want - 1, &k->mode, k->geo.scaled ? &f : NULL, &why, &err)) { k->flip_failed = false; return; }
    if (k->geo.scaled) { zc_scaled_exit(k, why, err); return; }
    zc_retry_set(k, zc_refused_retry_ms(k, e));
}

/* flip to zc_want when nothing is in flight; a refusal keeps the old fb scanned and zc_want latched (retried by a timer,
 * after 3 refusals by a SETCRTC to it - still no dark frame, the old fb is removed only after the switch; that SETCRTC
 * refused too: retried at zc_refused_retry_ms).  R2: the retry's interval through zc_retry_set only */
static void zc_try_flip(kms_t *k)
{
    if (k->zc_pend || !k->zc_want) return;
    if (k->zc_want == k->zc_scan) { k->zc_want = 0; k->zc_refusals = 0; zc_hard_reset(k); zc_retry_set(k, 0); return; }
    const double rs_t = k->rs.on ? KMS_RS_CLOCK() : 0;   /* L177 D1-RECV-STATS: just before the request */
    int r = drmModePageFlip(k->fd, k->crtc_id, k->zc[k->zc_want - 1].fb, DRM_MODE_PAGE_FLIP_EVENT, k);
    if (r == 0) {
        if (k->rs.on) k->rs.t_flip_req = rs_t;    /* kept only for a request the kernel took */
        k->zc_pend = k->zc_want; k->zc_want = 0; k->zc_refusals = 0;
        zc_hard_reset(k); zc_retry_set(k, 0);      /* R2: in flight: its event, not a timer, goes on */
        k->flip_pending = true; k->flip_failed = false;
        return;
    }
    int e = drm_err(r);
    if (!k->flip_failed) LOG("zero-copy page flip: %s (the old frame stays; retried)", strerror(e));
    k->flip_failed = true;
    if (e != EBUSY && !k->geo.scaled) {            /* R2: counted for the slot it was for */
        if (k->zc_hard_slot != k->zc_want) { zc_hard_reset(k); k->zc_hard_slot = k->zc_want; }
        k->zc_hard++;
    }
    if (++k->zc_refusals >= 3 && e != EBUSY) {
        if (!zc_defer(k, ZC_ESC_FLIP, "page flip", e)) zc_flip_escalate(k, e);
        return;
    } else if (k->geo.scaled && k->zc_refusals >= ZC_SCALED_RETRIES) {
        /* a transient refusal is retried, but not without end */
        if (!zc_defer(k, ZC_ESC_EXIT, "page flip", e)) zc_scaled_exit(k, "page flip", e);
        return;
    }
    zc_retry_set(k, 16);
}
static gboolean zc_retry_cb(gpointer data)
{
    kms_t *k = data;
    SLOW_NOTE(k, "zero-copy flip retry");
    k->zc_retry = 0;
    zc_try_flip(k);
    zc_ready(k, true);
    return G_SOURCE_REMOVE;
}

bool kms_zero_copy(kms_t *k) { return k && k->zero_copy; }
void kms_set_allow_zero_copy(kms_t *k, bool allow) { k->allow_zc = allow; }

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void rect_add(rect_t *r, int x, int y, int w, int h)
{
    if (!r->any) { r->x0 = x; r->y0 = y; r->x1 = x + w; r->y1 = y + h; r->any = true; return; }
    if (x < r->x0) r->x0 = x;
    if (y < r->y0) r->y0 = y;
    if (x + w > r->x1) r->x1 = x + w;
    if (y + h > r->y1) r->y1 = y + h;
}

/* L118 U6b-2, KMS-ZC-CACHE-01 R2 (lane L123, qdev-host 67e0b33: the writer brackets its CPU writes of a scanout buffer;
 * the dma-buf rule, uapi DMA_BUF_IOCTL_SYNC and driver-api "CPU Access to DMA Buffer Objects").  A zero-copy slot is
 * written and bracketed by its producer (the uniq-vgpu plugin) before it is published: the sink never syncs it.  A lessee
 * sink brackets its own CPU writes into its dumb buffers - the copy path's frames (the first frame, damage, redraw and
 * black fills, the software cursor) and the cursor plane's images: START | WRITE before the first byte, END | WRITE
 * after the last, on a dma-buf export of that buffer (PRIME_HANDLE_TO_FD, made once per buffer), both before the commit
 * (SETCRTC, PAGE_FLIP, SetCursor2) that makes the display read it.  A refused export or bracket is reported once and the
 * write goes ahead as before.  An owner sink (the panel) is unchanged: outside this lane's scope. */
static void sync_refused(kms_t *k, const char *step, int err)
{
    if (k->sync_said) return;
    k->sync_said = true;
    LOG("%s: no CPU-write bracket on a frame or cursor buffer (%s: %s); a display that is not IO-coherent may show stale "
        "rows (reported once)", k->conn_name, step, strerror(err));
}
static bool dumb_sync(dumb_t *b, uint64_t flags)
{
    struct dma_buf_sync s = { .flags = flags };
    int r, tries = 0;
    while ((r = ioctl(b->sync_fd, DMA_BUF_IOCTL_SYNC, &s)) < 0 && (errno == EINTR || errno == EAGAIN) && ++tries < 8) {}
    return r == 0;
}
/* before the first CPU byte into b: true when a bracket is open (cpu_end closes it) */
static bool cpu_begin(kms_t *k, dumb_t *b)
{
    if (!k->lessee || !b->handle) return false;
    if (!b->has_sync) {
        int fd = -1;
        errno = 0;
        int r = drmPrimeHandleToFD(k->fd, b->handle, DRM_CLOEXEC | DRM_RDWR, &fd);
        if (r < 0 || fd < 0) { sync_refused(k, "PRIME export", r < -1 ? -r : errno ? errno : EIO); return false; }
        b->sync_fd = fd; b->has_sync = true;
    }
    if (!dumb_sync(b, DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE)) { sync_refused(k, "SYNC_START", errno); return false; }
    return true;
}
/* after the last CPU byte into b, before the commit that scans it */
static void cpu_end(kms_t *k, dumb_t *b, bool begun)
{
    if (begun && !dumb_sync(b, DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE)) sync_refused(k, "SYNC_END", errno);
}

/* a frame buffer of the mode's size; on failure *why names the step (the caller rolls the whole mode set back) */
static bool dumb_create(kms_t *k, dumb_t *b, uint32_t w, uint32_t h, const char **why)
{
    uint64_t off;
    if (drmModeCreateDumbBuffer(k->fd, w, h, 32, 0, &b->handle, &b->pitch, &b->size) < 0) { *why = "create dumb"; return false; }
    if (drmModeAddFB(k->fd, w, h, 24, 32, b->pitch, b->handle, &b->fb) < 0) { *why = "addfb"; return false; }
    if (drmModeMapDumbBuffer(k->fd, b->handle, &off) < 0) { *why = "map dumb"; return false; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) { b->map = NULL; *why = "mmap dumb"; return false; }
    const bool begun = cpu_begin(k, b);
    memset(b->map, 0, b->size);
    cpu_end(k, b, begun);
    b->dirty.any = false;
    return true;
}

static void dumb_destroy(kms_t *k, dumb_t *b)
{
    if (b->has_sync) close(b->sync_fd);
    if (b->map) munmap(b->map, b->size);
    if (b->fb) drmModeRmFB(k->fd, b->fb);
    if (b->handle) drmModeDestroyDumbBuffer(k->fd, b->handle);
    memset(b, 0, sizeof(*b));
}

static void find_edid(kms_t *k, drmModeConnector *c)
{
    drmModeObjectProperties *props = drmModeObjectGetProperties(k->fd, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) return;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyRes *p = drmModeGetProperty(k->fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "EDID") && (p->flags & DRM_MODE_PROP_BLOB)) {
            drmModePropertyBlobRes *b = drmModeGetPropertyBlob(k->fd, props->prop_values[i]);
            if (b && b->length >= 128) { k->edid = g_memdup2(b->data, b->length); k->edid_len = b->length; }
            if (b) drmModeFreePropertyBlob(b);
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

/* DPMS on, as the master-holding open always did (a property set is a DRM_MASTER ioctl: done at the take) */
static void connector_dpms_on(kms_t *k)
{
    drmModeObjectProperties *props = drmModeObjectGetProperties(k->fd, k->conn_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) return;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyRes *p = drmModeGetProperty(k->fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "DPMS")) drmModeConnectorSetProperty(k->fd, k->conn_id, p->prop_id, DRM_MODE_DPMS_ON);
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

kms_t *kms_open(const char *spec, bool verbose)
{
    kms_t *k = kms_open_standby(spec, verbose);
    if (!k) return NULL;
    int r = kms_take(k);
    if (r < 0) {
        LOG("drmSetMaster %s: %s (another compositor/X server holds the device?)", spec, strerror(-r));
        kms_close(k);
        return NULL;
    }
    return k;
}

/* PANEL-HANDOVER-01: the connector without DRM master.  The first file opened on a primary node with no master
 * becomes master (drm_auth.c drm_master_open); that role is dropped here, so only kms_take makes this sink the owner.
 * Everything below is allowed without master (GETRESOURCES, GETCONNECTOR, GETENCODER, the EDID blob). */
kms_t *kms_open_standby(const char *spec, bool verbose)
{
    kms_t *k = kms_new(spec, verbose);
    if (kms_probe(k) < 0) { kms_close(k); return NULL; }
    return k;
}

/* L124 D-KMS-OPEN-BEFORE-VFU: the sink before its device is opened - no system call, standby, nothing of the device
 * known yet; kms_probe opens and examines it (see kms-sink.h) */
kms_t *kms_new(const char *spec, bool verbose)
{
    kms_t *k = g_new0(kms_t, 1);
    k->verbose = verbose; k->allow_zc = true; k->zc_memfd = -1; k->zc_dmabuf = -1;   /* zc_scan/pend/want 0: none */
    k->standby = true;
    k->fd = -1;
    k->spec = g_strdup(spec);
    return k;
}

bool kms_opened(kms_t *k) { return k && k->fd >= 0; }

int kms_probe(kms_t *k)
{
    g_autofree char *path = g_strdup(k->spec);
    char *want = strchr(path, ':');
    if (want) *want++ = 0;
    int err = EINVAL;                              /* the probe's own refusals (no resources, connector or CRTC) */
    /* L124 D-KMS-OPEN-BEFORE-VFU (coordinator 2026-12-08): each refusal is logged and kept (kms_probe_failed) */
#define PROBE_FAIL(...) do { snprintf(k->probe_why, sizeof(k->probe_why), __VA_ARGS__); LOG("%s", k->probe_why); } while (0)
    k->probe_why[0] = 0;
    bool settled = false;                          /* R8: kms_set_probe_settled's hook has run */
    k->fd = open(path, O_RDWR | O_CLOEXEC);
    if (k->fd < 0) { err = errno; PROBE_FAIL("no card: open %s: %s", path, strerror(err)); goto fail; }
    snprintf(k->card, sizeof(k->card), "%s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    /* EINVAL (drm_dropmaster_ioctl): the open did not make this file master - nothing to drop.  Any other refusal
     * (R2: qualified, not observed) may leave this file master: then it is not standby, and the open fails */
    int dr = drmDropMaster(k->fd);
    if (dr < 0 && drm_err(dr) != EINVAL) {
        err = drm_err(dr);
        PROBE_FAIL("%s: dropping the DRM master the open gave: %s; not opened standby", path, strerror(err));
        goto fail;
    }
    /* R8: the open's implicit master (if any) is gone - before the slow examination (GETCONNECTOR, 16-27 s) */
    settled = true;
    if (k->probe_settled) k->probe_settled(k->probe_settled_ctx);
    drmModeRes *res = drmModeGetResources(k->fd);
    if (!res) { PROBE_FAIL("no KMS device: %s has no mode resources", path); goto fail; }
    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(k->fd, res->connectors[i]);
        if (!c) continue;
        char name[32];
        snprintf(name, sizeof(name), "%s-%u", drmModeGetConnectorTypeName(c->connector_type) ?: "Unknown", c->connector_type_id);
        bool match = want ? !strcmp(name, want) : (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0);
        if (match) { conn = c; snprintf(k->conn_name, sizeof(k->conn_name), "%s", name); }
        else drmModeFreeConnector(c);
    }
    if (!conn) {
        PROBE_FAIL("no connector: %s not found on %s", want ? want : "(any connected)", path);
        drmModeFreeResources(res);
        goto fail;
    }
    if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes == 0) LOG("%s: %s is not connected (yet)", path, k->conn_name);
    k->conn_id = conn->connector_id;
    /* crtc: the connector's current encoder, else the first possible one */
    drmModeEncoder *enc = conn->encoder_id ? drmModeGetEncoder(k->fd, conn->encoder_id) : NULL;
    if (enc && enc->crtc_id) k->crtc_id = enc->crtc_id;
    if (!k->crtc_id) {
        for (int i = 0; i < conn->count_encoders && !k->crtc_id; i++) {
            drmModeEncoder *e = drmModeGetEncoder(k->fd, conn->encoders[i]);
            if (!e) continue;
            for (int c = 0; c < res->count_crtcs; c++) if (e->possible_crtcs & (1u << c)) { k->crtc_id = res->crtcs[c]; break; }
            drmModeFreeEncoder(e);
        }
    }
    if (enc) drmModeFreeEncoder(enc);
    if (!k->crtc_id) {
        PROBE_FAIL("no CRTC: none for %s on %s", k->conn_name, path);
        drmModeFreeConnector(conn);
        drmModeFreeResources(res);
        goto fail;
    }
    for (int c = 0; c < res->count_crtcs; c++) if (res->crtcs[c] == k->crtc_id) k->crtc_index = (uint32_t)c;
    find_edid(k, conn);                            /* saved (the CRTC kms_close restores) is captured by the first take */
    panel_list_from_connector(&k->panel, conn, k->edid, k->edid_len);   /* L130 PANEL-MODES-01 */
    k->panel_probed = true;
    if (conn->count_modes) k->mode = conn->modes[0];   /* preferred first */
    for (int i = 0; i < conn->count_modes; i++) if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) { k->mode = conn->modes[i]; break; }
    LOG("%s %s: crtc %u, %d modes, preferred %ux%u@%u, EDID %u bytes", k->card, k->conn_name, k->crtc_id,
        conn->count_modes, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->edid_len);
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
    return 0;
fail:
#undef PROBE_FAIL
    if (k->fd >= 0) close(k->fd);                  /* the kernel releases a closed file's master */
    k->fd = -1;
    if (!settled && k->probe_settled) k->probe_settled(k->probe_settled_ctx);   /* R8 */
    return -err;
}
const char *kms_probe_failed(kms_t *k) { return k && k->probe_why[0] ? k->probe_why : NULL; }

/* L118 U6b-2 DISP-SLOT-SCANOUT-01 (kms-sink.h): a sink on a DRM lessee's fd.  Only the leased objects exist for it
 * (drm_mode_getresources lists what drm_lease_held admits); its CRTC's index, the possible_crtcs bit of its planes, is
 * the index in that list (drm_lease_filter_crtcs).  Nothing master-related is done here or later: a lessee is current
 * master while its lessor is (drm_is_current_master), and SET_MASTER / DROP_MASTER are refused to it (drm_auth.c). */
kms_t *kms_open_lessee(int lfd, uint32_t connector_id, uint32_t crtc_id, bool verbose)
{
    if (lfd < 0) { errno = EBADF; return NULL; }
    errno = 0;
    drmModeRes *res = drmModeGetResources(lfd);
    if (!res) {
        int e = errno ? errno : ENODEV;
        LOG("lessee fd %d: no mode resources: %s", lfd, strerror(e));
        errno = e;
        return NULL;
    }
    uint32_t conn_id = 0, crtc = 0, index = 0;
    for (int i = 0; i < res->count_connectors; i++)
        if (connector_id ? res->connectors[i] == connector_id : res->count_connectors == 1) conn_id = res->connectors[i];
    for (int c = 0; c < res->count_crtcs; c++)
        if (crtc_id ? res->crtcs[c] == crtc_id : res->count_crtcs == 1) { crtc = res->crtcs[c]; index = (uint32_t)c; }
    int ncon = res->count_connectors, ncrtc = res->count_crtcs;
    drmModeFreeResources(res);
    if (!conn_id || !crtc) {
        LOG("lessee fd %d: connector %u / CRTC %u not in the lease (it lists %d connector(s), %d CRTC(s))", lfd,
            connector_id, crtc_id, ncon, ncrtc);
        errno = ENOENT;
        return NULL;
    }
    drmModeConnector *conn = drmModeGetConnector(lfd, conn_id);
    if (!conn) {
        int e = errno ? errno : ENOENT;
        LOG("lessee fd %d: connector %u: %s", lfd, conn_id, strerror(e));
        errno = e;
        return NULL;
    }
    kms_t *k = g_new0(kms_t, 1);
    k->verbose = verbose; k->allow_zc = true; k->zc_memfd = -1; k->zc_dmabuf = -1;   /* zc_scan/pend/want 0: none */
    k->fd = lfd; k->lessee = true;                 /* not standby: it scans out while its lessor holds master */
    snprintf(k->card, sizeof(k->card), "lessee");
    snprintf(k->conn_name, sizeof(k->conn_name), "%s-%u", drmModeGetConnectorTypeName(conn->connector_type) ?: "Unknown",
             conn->connector_type_id);
    k->conn_id = conn_id; k->crtc_id = crtc; k->crtc_index = index;
    find_edid(k, conn);
    if (conn->count_modes) k->mode = conn->modes[0];   /* preferred first */
    for (int i = 0; i < conn->count_modes; i++) if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) { k->mode = conn->modes[i]; break; }
    LOG("lessee fd %d %s: crtc %u, %d modes, preferred %ux%u@%u, EDID %u bytes", lfd, k->conn_name, k->crtc_id,
        conn->count_modes, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->edid_len);
    drmModeFreeConnector(conn);
    return k;
}

const uint8_t *kms_edid(kms_t *k, uint32_t *len) { *len = k->edid_len; return k->edid; }
const struct panel_list *kms_panel_list(kms_t *k) { return k && k->panel_probed ? &k->panel : NULL; }
const char *kms_connector_name(kms_t *k) { return k->conn_name; }

const char *kms_connector_status(kms_t *k)
{
    static char buf[32];
    g_autofree char *p = g_strdup_printf("/sys/class/drm/%s-%s/status", k->card, k->conn_name);
    FILE *f = fopen(p, "r");
    if (!f) return "unknown";
    if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
    fclose(f);
    g_strstrip(buf);
    return buf[0] ? buf : "unknown";
}

/* copy the dirty part of the scanout into buffer b, placed at ox/oy in a mode of mw x mh */
static uint64_t copy_dirty_at(kms_t *k, dumb_t *b, int ox, int oy, int mw, int mh)
{
    if (!b->dirty.any || !k->spix) return 0;
    int x0 = MAX(b->dirty.x0, 0), y0 = MAX(b->dirty.y0, 0);
    int x1 = MIN(b->dirty.x1, (int)k->sw), y1 = MIN(b->dirty.y1, (int)k->sh);
    uint64_t bytes = 0;
    for (int y = y0; y < y1; y++) {
        int dy = y + oy; if (dy < 0 || dy >= mh) continue;
        int dx0 = x0 + ox, dx1 = x1 + ox;
        if (dx0 < 0) { x0 -= dx0; dx0 = 0; }
        if (dx1 > mw) dx1 = mw;
        if (dx1 <= dx0) continue;
        size_t n = (size_t)(dx1 - dx0) * 4;
        memcpy(b->map + (size_t)dy * b->pitch + (size_t)dx0 * 4, k->spix + (size_t)y * k->sstride + (size_t)x0 * 4, n);
        bytes += n;
    }
    b->dirty.any = false;
    return bytes;
}
/* ... with the acknowledged geometry */
static uint64_t copy_dirty(kms_t *k, dumb_t *b) { return copy_dirty_at(k, b, k->ox, k->oy, k->mode.hdisplay, k->mode.vdisplay); }

static void do_flip(kms_t *k)
{
    int back = 1 - k->front;
    dumb_t *b = &k->buf[back];
    double t0 = now_s();
    const bool begun = cpu_begin(k, b);           /* L118 U6b-2: the writer's bracket (a lessee sink) */
    if (b->epoch != k->scan_epoch) {              /* geometry or on/off changed since b was drawn: redraw it whole */
        memset(b->map, 0, b->size);
        rect_add(&b->dirty, 0, 0, (int)k->sw, (int)k->sh);
        b->epoch = k->scan_epoch;
    }
    if (k->cursor.owner == CUR_SW && k->cursor.dw) rect_add(&b->dirty, k->cursor.dx, k->cursor.dy, (int)k->cursor.dw, (int)k->cursor.dh);
    uint64_t bytes = copy_dirty(k, b);
    sw_cursor_blend(k, b);
    cpu_end(k, b, begun);                         /* before the flip that scans it */
    double tc = now_s() - t0;
    k->st.copy_sum += tc; if (tc > k->st.copy_max) k->st.copy_max = tc; k->st.bytes += bytes;
    const double rs_t = k->rs.on ? KMS_RS_CLOCK() : 0;   /* L177 D1-RECV-STATS: just before the request */
    int r = drmModePageFlip(k->fd, k->crtc_id, b->fb, DRM_MODE_PAGE_FLIP_EVENT, k);
    if (r < 0) {                                  /* not shown: b keeps its damage for the next flip */
        if (!k->flip_failed) LOG("page flip: %s (retried on the next update)", strerror(drm_err(r)));
        k->flip_failed = true;
        rect_add(&b->dirty, 0, 0, (int)k->sw, (int)k->sh);
        return;
    }
    k->flip_failed = false;
    k->flip_pending = true;
    if (k->rs.on) k->rs.t_flip_req = rs_t;        /* L177 D1-RECV-STATS: kept only for a request the kernel took */
}

/* every flip goes through here: none while scanout is off, not set up, or zero-copy */
static void flip_sync(kms_t *k)
{
    if (!k->enabled || !k->mode_set || k->zero_copy) return;
    if (k->st.t_first_damage == 0) k->st.t_first_damage = now_s();
    if (k->flip_pending) k->damage_while_pending = true; else do_flip(k);
}

/* a transition stops waiting for a pending flip: its completion still arrives and is swallowed */
static void flip_abandon(kms_t *k)
{
    k->flips_abandoned += k->flip_pending;
    k->flip_pending = false;
    if (k->rs.on) k->rs.t_flip_req = 0;           /* L177 D1-RECV-STATS: its completion is swallowed, not timed */
    k->damage_while_pending = false;
}

static void page_flip_handler(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
    kms_t *k = data;
    if (k->flips_abandoned) { k->flips_abandoned--; return; }
    if (k->rs.on && k->rs.t_flip_req > 0) {       /* L177 D1-RECV-STATS: request -> this event's dispatch */
        const double ms = (KMS_RS_CLOCK() - k->rs.t_flip_req) * 1e3;
        k->rs.w.flips++;
        k->rs.w.flip_ms_sum += ms;
        if (ms > k->rs.w.flip_ms_max) k->rs.w.flip_ms_max = ms;
        k->rs.t_flip_req = 0;
    }
    if (k->zero_copy) {                           /* KMS-ZC-FLIP-01: the pending slot is on screen from this vblank */
        k->flip_pending = false;
        if (k->zc_pend) { k->zc_scan = k->zc_pend; k->zc_pend = 0; }
        k->st.flips++;
        zc_try_flip(k);                           /* a newer slot latched while this one was in flight */
        zc_ready(k, true);
        return;
    }
    k->flip_pending = false;
    k->front = 1 - k->front;
    k->st.flips++;
    if (k->st.t_first_damage > 0) {
        double lat = (sec + usec / 1e6) - k->st.t_first_damage;   /* DRM timestamps are CLOCK_MONOTONIC */
        k->st.lat_sum += lat; if (lat > k->st.lat_max) k->st.lat_max = lat;
        k->st.t_first_damage = 0;
    }
    if (k->damage_while_pending) {
        k->damage_while_pending = false;
        k->st.t_first_damage = now_s();
        flip_sync(k);
    }
}

static gboolean drm_event_cb(gint fd, GIOCondition cond, gpointer data)
{
    SLOW_NOTE((kms_t *)data, "drm-event");
    drmEventContext ev = { .version = DRM_EVENT_CONTEXT_VERSION, .page_flip_handler = page_flip_handler };
    drmHandleEvent(fd, &ev);
    return G_SOURCE_CONTINUE;
}

/* a mode set that did not complete: drop every frame buffer and the flips in flight, so nothing is drawn into or
 * flipped on a CRTC we do not hold; the next kms_scanout sets the mode again */
static void scanout_drop(kms_t *k, const char *what, int err)
{
    if (!k->setup_failed) LOG("%s: %s: no scanout until the mode is set again", what, strerror(err));
    k->setup_failed = true;
    src_drop(&k->ev_watch);
    flip_abandon(k);
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
    k->mode_set = false;
}

static void scanout_off(kms_t *k)
{
    k->enabled = false;
    cursor_sync(k);                                /* clears the plane (checked) */
    if (k->zero_copy) {
        int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
        if (r < 0) {                               /* the monitor still shows the memfd: retried on the next call */
            if (!k->off_failed)
                LOG("scanout off refused: %s; the monitor still shows the device memfd", strerror(drm_err(r)));
            k->off_failed = true;
            return;
        }
        k->off_failed = false;
        zc_release(k);                             /* the import goes with the CRTC */
        k->mode_set = false;
        k->crtc_epoch++; k->scan_epoch++;
        LOG("scanout off, screen blanked");
    } else if (k->mode_set) {
        /* both buffers black and no further flip: a completion still pending lands on black */
        for (int i = 0; i < 2; i++) {
            const bool begun = cpu_begin(k, &k->buf[i]);   /* L118 U6b-2: the writer's bracket (a lessee sink) */
            memset(k->buf[i].map, 0, k->buf[i].size);
            cpu_end(k, &k->buf[i], begun);
            k->buf[i].dirty.any = false;
        }
        k->damage_while_pending = false;
        k->scan_epoch++;
        LOG("scanout off, screen blanked");
    }
}

/* L118 KMS-OWNER-FRAME-IOCTLS R2: the source pointer, and the snapshot it points into kept alive as long as it does: the
 * sink's own reference follows spix (a later copy, retry or fallback - copy_dirty_at, zc_scaled_exit - reads it) */
static void spix_assign(kms_t *k, const uint8_t *pix)
{
    GBytes *keep = NULL;
    if (k->spix_ref && pix && pix == g_bytes_get_data(k->spix_ref, NULL)) keep = k->spix_ref;
    else if (k->spix_in && pix && pix == g_bytes_get_data(k->spix_in, NULL)) keep = g_bytes_ref(k->spix_in);
    if (keep != k->spix_ref) {
        if (k->spix_ref) g_bytes_unref(k->spix_ref);
        k->spix_ref = keep;
    }
    k->spix = pix;
}

static void scanout_set(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                        int memfd, uint32_t offset)
{
    spix_assign(k, pix); k->sw = w; k->sh = h; k->sstride = stride;
    k->resume_copy = false;                        /* an explicit scanout supersedes it */
    if (!enabled) { scanout_off(k); return; }
    bool was_on = k->enabled && !k->off_failed;
    k->enabled = true;
    /* pick the connector mode: exact size match if available, else keep the preferred one and center.
     * L177 KMS-NOPROBE-01 R2: a lessee sink reads the connector's current state - its frames never force a probe
     * (drmModeGetConnector's fill_modes under mode_config.mutex: 155-303 ms on A16 HDMI-A-1, stamps of the open's
     * probes); its list is the last probe's, made at every lease (disp-follow probe, kms_open_lessee).  The owner sink
     * keeps the forced probe: its open reads without master (kms_probe) and may find no modes, a take probes nothing,
     * so this is where it learns a monitor connected after its open.  No connector or no modes: the acknowledged mode */
    drmModeConnector *conn = k->lessee ? drmModeGetConnectorCurrent(k->fd, k->conn_id)
                                       : drmModeGetConnector(k->fd, k->conn_id);
    drmModeModeInfo best = k->mode; bool exact = false, preferred = false;
    if (conn) {
        for (int i = 0; i < conn->count_modes; i++) {
            drmModeModeInfo *m = &conn->modes[i];
            /* k->mode is the last acknowledged mode, which can be a previous
             * exact guest match. Refresh the fallback from this connected
             * connector's preferred mode before choosing an exact match. */
            if (!exact && !preferred && conn->connection == DRM_MODE_CONNECTED &&
                (m->type & DRM_MODE_TYPE_PREFERRED)) {
                best = *m;
                preferred = true;
            }
            if (m->hdisplay == w && m->vdisplay == h && (!exact || m->vrefresh > best.vrefresh || (m->type & DRM_MODE_TYPE_PREFERRED))) { best = *m; exact = true; }
        }
        drmModeFreeConnector(conn);
    }
    bool remode = !k->mode_set || memcmp(&best, &k->mode, sizeof(best)) != 0;
    int ox = ((int)best.hdisplay - (int)w) / 2, oy = ((int)best.vdisplay - (int)h) / 2;
    bool was_zc = k->zero_copy;
    if (!was_zc) zc_release(k);                    /* imports of a zero-copy start that never reached the CRTC */
    /* zero-copy needs a sealable memfd and a mode of exactly the guest size, or (KMS-ZC-SCALE) the primary plane scaling
     * the guest size into the aspect-fit rectangle of the preferred mode */
    bool scale = !exact && w && h && best.hdisplay && best.vdisplay;
    fit_t fit = scale ? aspect_fit(best.hdisplay, best.vdisplay, w, h) : (fit_t){ 0 };
    if (k->allow_zc && (exact || scale) && memfd >= 0) {
        int i = zc_slot_get(k, memfd, offset, w, h, stride);
        const struct zc_slot *cur = k->zc_scan ? &k->zc[k->zc_scan - 1] : NULL;
        if (i >= 0 && was_zc && !remode && was_on && k->mode_set && cur && cur->w == w && cur->h == h && cur->stride == stride &&
            k->geo.scaled == !exact) {
            /* KMS-ZC-FLIP-01: another slot of the same mode is a page flip at vblank; the scanned fb stays until its
             * event, a slot published while one is in flight is latched and flipped on that event */
            k->zc_want = i + 1;
            zc_try_flip(k);
            /* (a scaled scanout that ended in the copy path set its own state there; a refused copied mode set keeps
             * its setup_failed latch) */
            if (k->mode_set) { k->off_failed = false; k->setup_failed = false; }
            cursor_sync(k);
            return;
        }
        const char *why = NULL; int err = 0;
        if (i >= 0 && zc_modeset(k, i, &best, exact ? NULL : &fit, &why, &err)) {
            k->crtc_epoch++;
            k->mode = best;                                    /* acknowledged */
            if (exact) { k->ox = ox; k->oy = oy; } else { k->ox = fit.x; k->oy = fit.y; }
            memset(&k->scale_refused, 0, sizeof(k->scale_refused));
            if (!k->ev_watch) k->ev_watch = SRC_ARM(k, g_unix_fd_add(k->fd, G_IO_IN, drm_event_cb, k));
            for (int j = 0; j < 2; j++) dumb_destroy(k, &k->buf[j]);   /* no longer scanned */
            for (int j = 0; j < ZC_N; j++)             /* fbs of another geometry are not scanned any more either */
                if (j != i && k->zc[j].used && (k->zc[j].w != w || k->zc[j].h != h || k->zc[j].stride != stride)) zc_slot_free(k, j);
            k->off_failed = false; k->setup_failed = false;
            cursor_sync(k);
            return;
        }
        if (why) {
            /* the explicit fallback: the copy path below, the guest centered 1:1 in the preferred mode; one line per refused
             * geometry.  The refused import is not kept (nothing scans it). */
            if (!zc_slot_busy(k, i)) zc_slot_free(k, i);
            if (!(k->scale_refused.w == w && k->scale_refused.h == h && k->scale_refused.mw == best.hdisplay &&
                  k->scale_refused.mh == best.vdisplay))
                LOG("zero-copy: scaling %ux%u -> %ux%u at +%d+%d in %ux%u on %s refused: %s: %s; copy path, guest centered 1:1",
                    w, h, fit.w, fit.h, fit.x, fit.y, best.hdisplay, best.vdisplay, k->conn_name, why, strerror(err));
            k->scale_refused.w = w; k->scale_refused.h = h; k->scale_refused.mw = best.hdisplay; k->scale_refused.mh = best.vdisplay;
        }
    }
    /* the copy path from here.  Leaving zero-copy: the copied mode set below replaces the scanned import first, the
     * imports go only after SETCRTC acknowledged it (no dark vblank in between); a refusal keeps them */
    if (was_zc) { k->mode_set = false; remode = true; }
    if (remode) {
        const char *why = NULL;
        /* the candidate geometry (best, ox, oy) stays local until SetCrtc acknowledges it: buffers of its size, the
         * first frame placed with it; only then does the sink take it (a refusal leaves the acknowledged geometry) */
        src_drop(&k->ev_watch);
        flip_abandon(k);
        for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
        k->mode_set = false;                       /* until SetCrtc acknowledges the new buffers */
        int r = 0;
        for (int i = 0; i < 2 && !why; i++) if (!dumb_create(k, &k->buf[i], best.hdisplay, best.vdisplay, &why)) r = -errno;
        if (!why) {
            k->scan_epoch++;
            rect_add(&k->buf[0].dirty, 0, 0, w, h);
            const bool begun = cpu_begin(k, &k->buf[0]);   /* L118 U6b-2: the writer's bracket, before the SETCRTC */
            copy_dirty_at(k, &k->buf[0], ox, oy, best.hdisplay, best.vdisplay);
            cpu_end(k, &k->buf[0], begun);
            k->buf[0].epoch = k->scan_epoch;
            r = drmModeSetCrtc(k->fd, k->crtc_id, k->buf[0].fb, 0, 0, &k->conn_id, 1, &best);
            if (r < 0) why = "setcrtc";
        }
        if (why) { scanout_drop(k, why, drm_err(r)); return; }
        k->mode = best; k->ox = ox; k->oy = oy;    /* acknowledged */
        k->front = 0;
        k->mode_set = true;
        if (was_zc) zc_release(k);                 /* the copied buffer is on screen now */
        k->crtc_epoch++;
        k->ev_watch = SRC_ARM(k, g_unix_fd_add(k->fd, G_IO_IN, drm_event_cb, k));
        LOG("mode %ux%u@%u on %s (%s), guest %ux%u at +%d+%d", k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh,
            k->conn_name, exact ? "exact" : "centered in preferred", w, h, k->ox, k->oy);
    } else {
        /* the same mode: the scanout may be placed anew (ox/oy) or come back after off; both buffers are redrawn
         * whole on their next flip (scan_epoch), the visible one keeps its picture until then */
        k->ox = ox; k->oy = oy;
        k->scan_epoch++;
        if (!was_on) k->crtc_epoch++;
    }
    k->off_failed = false; k->setup_failed = false;
    cursor_sync(k);
    flip_sync(k);
}

bool kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset)
{
    SLOW_NOTE(k, "scanout");
    if (k->standby) {                              /* PANEL-HANDOVER-01: recorded only; the take presents the current one */
        spix_assign(k, pix); k->sw = w; k->sh = h; k->sstride = stride; k->enabled = enabled;
        return false;
    }
    bool was_zc = k->zero_copy;
    scanout_set(k, pix, w, h, stride, enabled, memfd, offset);
    /* A refused replacement can still scan the old slot without a pending flip, for exact and scaled modes alike. */
    if (was_zc && enabled && k->zero_copy && !k->mode_set && !k->zc_park)
        zc_off_or_park(k, true);
    zc_ready(k, false);                            /* nothing in flight: the host may fetch again (deferred) */
    return zc_fetch_blocked(k);
}

/* L118 KMS-OWNER-FRAME-IOCTLS R2 (kms-sink.h) */
bool kms_scanout_snapshot(kms_t *k, GBytes *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled, int memfd,
                          uint32_t offset)
{
    k->spix_in = pix;
    bool r = kms_scanout(k, pix ? g_bytes_get_data(pix, NULL) : NULL, w, h, stride, enabled, memfd, offset);
    k->spix_in = NULL;
    return r;
}
void kms_set_source(kms_t *k, const uint8_t *pix, uint32_t stride)
{
    spix_assign(k, pix);
    k->sstride = stride;
}

void kms_set_fetch_ready(kms_t *k, void (*ready)(void *), void *ctx)
{
    k->fetch_ready = ready; k->fetch_ready_ctx = ctx;
}
void kms_set_probe_settled(kms_t *k, void (*hook)(void *), void *ctx)
{
    k->probe_settled = hook; k->probe_settled_ctx = ctx;
}
void kms_set_before_drop(kms_t *k, void (*hook)(void *), void *ctx)
{
    if (!k) return;
    k->before_drop = hook; k->before_drop_ctx = ctx;
}

/* ---------------------------------------------------------- PANEL-HANDOVER-01: take / release (kms-sink.h) */
bool kms_is_owner(kms_t *k) { return k && !k->standby; }

int kms_take(kms_t *k)
{
    SLOW_NOTE(k, "take");
    if (k->lessee) return 0;                       /* L118 U6b-2: no master of its own to take */
    if (!k->standby) return 0;
    int r = drmSetMaster(k->fd);
    if (r < 0) return -drm_err(r);
    k->standby = false;
    if (!k->took) {                                /* the CRTC as found at the first take: what kms_close restores */
        k->saved = drmModeGetCrtc(k->fd, k->crtc_id);
        k->took = true;
    }
    foreign_planes_off(k, k->crtc_id, true, "panel take", "take");   /* PANEL-TAKE-FOREIGN-PLANES-01: all of its planes ours */
    connector_dpms_on(k);
    LOG("%s %s: panel taken (DRM master)", k->card, k->conn_name);
    return 0;
}

/* Nothing of ours stays on the CRTC: the cursor plane first (as scanout_off and kms_close), then the CRTC off (the
 * zero-copy branch of scanout_off); once off is acknowledged the imports go with it (zc_release), a flip in flight is
 * abandoned (its completion is swallowed), the frame buffers are released (scanout_drop's teardown).  The recorded
 * scanout and cursor stay for the next take.
 * The acknowledged-terminal rules already here, step by step; a refused step fails the release (-errno, named by
 * kms_release_failed) and the sink keeps master:
 *   - cursor_clear (R3, audit HOLD 20261206T102321Z finding 3: the clear before success): only an acknowledged clear
 *     ends the plane's ownership, and the panel is not handed over while the plane may still bind bo[bound]: a refused
 *     clear fails the release before anything else, so the output, the frame and the cursor stay as they are;
 *   - scanout_off / zc_off_or_park (R2): a refused CRTC off leaves what is scanned on screen, so nothing is torn down:
 *     the frame buffers, the imports, the slot in flight (the host keeps waiting for its completion) and master stay;
 *     the cursor shows again;
 *   - the zero-copy wait ends with the output (zc_ready, R2), also when DROP_MASTER is then refused: master still held
 *     with the output off. */
const char *kms_release_failed(const kms_t *k) { return k ? k->release_failed : NULL; }
int kms_release(kms_t *k)
{
    SLOW_NOTE(k, "release");
    k->release_failed = NULL;
    if (k->lessee) return -EPERM;                  /* L118 U6b-2: no master of its own to release; nothing done */
    if (k->standby) return 0;
    /* L118 U5: every lease ends before the panel's own steps (kms-sink.h): a refusal keeps master and the output */
    while (k->nlease) {
        const char *step = NULL;
        int lr = lease_end(k, 0, &step);
        if (lr < 0) {
            k->release_failed = step;
            LOG("panel release: %s of lease %u (%s, CRTC %u) refused: %s; %s keeps the panel and its output", step,
                k->lease[0].lessee, k->lease[0].name, k->lease[0].crtc, strerror(-lr), k->conn_name);
            return lr;
        }
    }
    if (!cursor_clear(k)) {
        int e = k->cursor.clear_err ? k->cursor.clear_err : EIO;
        k->release_failed = "cursor-clear";
        LOG("panel release: clearing the cursor plane refused: %s; %s keeps the panel, its output and its cursor",
            strerror(e), k->conn_name);
        return -e;
    }
    int rr = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    if (rr < 0) {
        int e = drm_err(rr);
        k->release_failed = "crtc-off";
        LOG("panel release: CRTC off refused: %s; %s keeps its output and the panel", strerror(e), k->conn_name);
        cursor_sync(k);
        return -e;
    }
    k->resume_copy = false;
    k->esc_step = 0;                               /* residual (a): nothing of ours left to escalate */
    zc_release(k);
    flip_abandon(k);
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
    k->mode_set = false;
    k->crtc_epoch++; k->scan_epoch++;
    k->off_failed = false; k->setup_failed = false; k->flip_failed = false;
    zc_ready(k, false);                            /* a fetch that waited for a flip of ours goes on (deferred) */
    if (k->before_drop) k->before_drop(k->before_drop_ctx);   /* R7: published before the master may go */
    int dr = drmDropMaster(k->fd);
    if (dr < 0) {
        k->release_failed = "drop-master";
        LOG("panel release: drmDropMaster: %s; %s off, master still held", strerror(drm_err(dr)), k->conn_name);
        return -drm_err(dr);
    }
    k->standby = true;
    LOG("%s %s: panel released (output off, DRM master dropped)", k->card, k->conn_name);
    return 0;
}

/* ------------------------------------------------------------------ L118 U5 PANEL-LEASE-01 (kms-sink.h) */
static void lease_forget(kms_t *k, int i) { k->lease[i] = k->lease[--k->nlease]; }
/* the leased CRTC off, as lessor (the owner holds every object of its leases: drm_lease.c _drm_lease_held_master) */
static int lease_crtc_off(kms_t *k, int i)
{
    int r = drmModeSetCrtc(k->fd, k->lease[i].crtc, 0, 0, 0, NULL, 0, NULL);
    return r < 0 ? -drm_err(r) : 0;
}
/* End lease i: off, revoke, off again (until the revoke the lessee is current master and may have lit the CRTC again).
 * 0 and the record forgotten; else -errno with *step "lease-off" / "lease-revoke" and the record kept, so a later
 * release, close or kms_lease (lease_reconcile) completes it.  U5 R2 (QMAC 20261207T163236Z finding 1): once the revoke
 * is done (ENOENT, a lessee already gone, counts as done) the record is marked revoked: the lessee holds nothing, can
 * light nothing, and only the final off is owed; it is never revoked again. */
static int lease_end(kms_t *k, int i, const char **step)
{
    const char *how = "revoked earlier";
    if (!k->lease[i].revoked) {
        int r = lease_crtc_off(k, i);
        if (r) { *step = "lease-off"; return r; }
        int rv = drmModeRevokeLease(k->fd, k->lease[i].lessee);
        if (rv < 0 && drm_err(rv) != ENOENT) { *step = "lease-revoke"; return -drm_err(rv); }
        k->lease[i].revoked = true;
        how = rv < 0 ? "off, lessee already gone" : "off, revoked";
    }
    int r = lease_crtc_off(k, i);
    if (r) {
        *step = "lease-off";
        LOG("%s: lease %u of %s: the off of CRTC %u after the revoke refused: %s; the record keeps the CRTC until it is off",
            k->card, k->lease[i].lessee, k->lease[i].name, k->lease[i].crtc, strerror(-r));
        return r;
    }
    LOG("%s: lease %u of %s on CRTC %u ended (%s, off)", k->card, k->lease[i].lessee, k->lease[i].name,
        k->lease[i].crtc, how);
    lease_forget(k, i);
    return 0;
}
/* the kernel still lists the lessee (its file is open); a refused query keeps the record (true) */
static bool lessee_alive(kms_t *k, uint32_t lessee)
{
    drmModeLesseeListPtr l = drmModeListLessees(k->fd);
    if (!l) return true;
    bool alive = false;
    for (uint32_t i = 0; i < l->count; i++) if (l->lessees[i] == lessee) alive = true;
    drmFree(l);
    return alive;
}
/* U5 R2 (QMAC 20261207T163236Z): the records of every connector, before a request counts records or CRTCs.  A revoked
 * record owes the final off of its CRTC: put it off now, and only then drop the record (a refused off keeps the record,
 * its CRTC and its place).  U5 R3 (QMAC 20261207T165836Z): an unrevoked record whose lessee the kernel no longer lists
 * (its file closed) holds no lease any more, but its CRTC may still scan (drm_fb_release's drm_framebuffer_remove does
 * not guarantee an acknowledged disable): it owes the same off, so it is marked revoked and takes the same path. */
static void lease_reconcile(kms_t *k)
{
    for (int i = 0; i < k->nlease;) {
        if (!k->lease[i].revoked && !lessee_alive(k, k->lease[i].lessee)) {
            LOG("%s: lease %u of %s: the lessee is gone (its file closed); the off of CRTC %u is owed", k->card,
                k->lease[i].lessee, k->lease[i].name, k->lease[i].crtc);
            k->lease[i].revoked = true;
        }
        if (k->lease[i].revoked) {
            int r = lease_crtc_off(k, i);
            if (r) {
                LOG("%s: lease %u of %s: the owed off of CRTC %u still refused (%s); the record keeps it", k->card,
                    k->lease[i].lessee, k->lease[i].name, k->lease[i].crtc, strerror(-r));
                i++;
                continue;
            }
            LOG("%s: lease %u of %s: the owed off of CRTC %u done; record dropped", k->card, k->lease[i].lessee,
                k->lease[i].name, k->lease[i].crtc);
            lease_forget(k, i);
            continue;
        }
        i++;
    }
}

int kms_lease(kms_t *k, const char *name, kms_lease_info_t *info)
{
    SLOW_NOTE(k, "lease");
    if (k->standby || k->lessee) return -EPERM;    /* L118 U6b-2: a lessee leases nothing on */
    if (!name || !*name) return -ENOENT;
    drmModeRes *res = drmModeGetResources(k->fd);
    if (!res) return -(errno ? errno : ENODEV);
    int r = 0;
    drmModeConnector *c = NULL;
    for (int i = 0; i < res->count_connectors && !c; i++) {
        drmModeConnector *x = drmModeGetConnectorCurrent(k->fd, res->connectors[i]);   /* no forced probe: the lessee's */
        if (!x) continue;
        char nm[32];
        snprintf(nm, sizeof(nm), "%s-%u", drmModeGetConnectorTypeName(x->connector_type) ?: "Unknown", x->connector_type_id);
        if (!strcmp(nm, name)) c = x;
        else drmModeFreeConnector(x);
    }
    if (!c) { r = -ENOENT; goto out; }
    if (c->connector_id == k->conn_id) { r = -EINVAL; goto out; }
    lease_reconcile(k);                            /* every connector's records, before they count (U5 R2) */
    for (int i = 0; i < k->nlease; i++) if (k->lease[i].conn == c->connector_id) { r = -EBUSY; goto out; }
    if (k->nlease == (int)(sizeof(k->lease) / sizeof(k->lease[0]))) { r = -ENOSPC; goto out; }
    uint32_t possible = 0;
    for (int e = 0; e < c->count_encoders; e++) {
        drmModeEncoder *enc = drmModeGetEncoder(k->fd, c->encoders[e]);
        if (enc) { possible |= enc->possible_crtcs; drmModeFreeEncoder(enc); }
    }
    uint32_t crtc = 0;
    for (int ci = 0; ci < res->count_crtcs && ci < 32 && !crtc; ci++) {
        uint32_t id = res->crtcs[ci];
        if (!(possible & (1u << ci)) || id == k->crtc_id) continue;   /* never the panel's own CRTC */
        bool leased = false;
        for (int i = 0; i < k->nlease; i++) leased |= k->lease[i].crtc == id;
        if (!leased) crtc = id;
    }
    if (!crtc) { r = -ENOSPC; goto out; }
    {   /* PANEL-LEASE-FOREIGN-PLANES-02: the CRTC is handed over with no plane another master left on it */
        char what[48];
        snprintf(what, sizeof(what), "lease %s", name);
        foreign_planes_off(k, crtc, false, what, "lease");
    }
    /* fill_object_idr adds a leased CRTC's own primary and cursor planes only while the lessor's universal planes are
     * off (with them on, validate_lease wants the planes listed, and which plane is that CRTC's primary is the kernel's
     * knowledge): an atomic sink clears the cap for the call (drm_setclientcap: independent of ATOMIC) */
    if (k->atomic_cap) {
        int cr = drmSetClientCap(k->fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 0);
        if (cr < 0) { r = -drm_err(cr); goto out; }
    }
    uint32_t objs[2] = { c->connector_id, crtc }, lessee = 0;
    int lfd = drmModeCreateLease(k->fd, objs, 2, O_CLOEXEC, &lessee);
    if (k->atomic_cap) {
        int cr = drmSetClientCap(k->fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
        if (cr < 0) LOG("%s: setting universal planes again after the lease: %s; the scaled path's plane lookup may fail",
                        k->card, strerror(drm_err(cr)));
    }
    if (lfd < 0) { r = lfd; goto out; }
    /* R5 (QMAC 20261208T151949Z finding 2): the kernel granted an id an older record still has - that lessee was
     * destroyed (drm_lease.c: the id leaves the lessor's IDR at drm_lease_destroy and idr_alloc reuses the lowest free
     * one), whatever the liveness query before said: the older record holds no lease any more but still owes its
     * CRTC's off (lease_reconcile), and is never revoked by that id again (a revoked record only gets its off) */
    for (int j = 0; j < k->nlease; j++)
        if (k->lease[j].lessee == lessee && !k->lease[j].revoked) {
            LOG("%s: lease %u of %s: its id granted again (its lessee gone): the off of CRTC %u is owed", k->card,
                lessee, k->lease[j].name, k->lease[j].crtc);
            k->lease[j].revoked = true;
        }
    int i = k->nlease++;
    k->lease[i].lessee = lessee; k->lease[i].conn = c->connector_id; k->lease[i].crtc = crtc;
    k->lease[i].revoked = false;
    k->lease[i].gen = ++k->lease_gen;
    snprintf(k->lease[i].name, sizeof(k->lease[i].name), "%s", name);
    if (info) { info->lessee_id = lessee; info->connector_id = c->connector_id; info->crtc_id = crtc; info->gen = k->lease[i].gen; }
    LOG("%s: lease %u: %s with CRTC %u (and its own planes) for a display process", k->card, lessee, name, crtc);
    r = lfd;
out:
    if (c) drmModeFreeConnector(c);
    drmModeFreeResources(res);
    return r;
}
int kms_leases(const kms_t *k) { return k->nlease; }
void kms_lease_reconcile(kms_t *k) { if (k && !k->standby && !k->lessee) lease_reconcile(k); }
/* L124 D-U6B-ORPHAN-TERMINAL (kms-sink.h kms_lease_held, kms_lease_recorded) */
/* R5: the record (lessee, gen); gen 0: the newest record with that id; -1: none */
static int lease_find(const kms_t *k, uint32_t lessee, uint64_t gen)
{
    int f = -1;
    for (int i = 0; k && i < k->nlease; i++)
        if (k->lease[i].lessee == lessee && (gen ? k->lease[i].gen == gen : f < 0 || k->lease[i].gen > k->lease[f].gen))
            f = i;
    return f;
}
bool kms_lease_recorded(const kms_t *k, uint32_t lessee, uint64_t gen) { return lease_find(k, lessee, gen) >= 0; }
int kms_lease_held(kms_t *k, uint32_t lessee, uint64_t gen)
{
    if (!k) return -EINVAL;
    const int i = lease_find(k, lessee, gen);
    if (i < 0) return 0;                           /* ended by this sink: its CRTC off acknowledged, record dropped */
    if (k->lease[i].revoked) return KMS_LEASE_OFF_OWED;   /* its final off still owed */
    drmModeLesseeListPtr l = drmModeListLessees(k->fd);
    if (!l) return -(errno ? errno : EIO);
    /* R4 (QMAC 20261208T144226Z finding 1): not listed - its master destroyed - but its CRTC may still scan (the fb
     * removal's commit may have failed): the off is owed until kms_lease_reconcile has it acknowledged */
    int held = KMS_LEASE_OFF_OWED;
    for (uint32_t j = 0; j < l->count; j++) if (l->lessees[j] == lessee) held = KMS_LEASE_LISTED;
    drmFree(l);
    return held;
}

bool kms_blank(kms_t *k)
{
    SLOW_NOTE(k, "blank");
    if (k->standby) return false;
    if (k->mode_set) return true;
    scanout_set(k, NULL, 0, 0, 0, true, -1, 0);    /* the copied mode set of an empty scanout: the mode, black */
    if (k->mode_set) scanout_off(k);               /* ... and the sink's copied off state in it */
    return k->mode_set;
}

bool kms_sleep(kms_t *k)
{
    SLOW_NOTE(k, "sleep");
    if (k->standby || k->zero_copy || k->enabled || !k->mode_set) return true;
    int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    if (r < 0) {
        if (!k->off_failed) LOG("output off refused: %s; the monitor stays on, black", strerror(drm_err(r)));
        k->off_failed = true;
        return false;
    }
    k->off_failed = false;
    flip_abandon(k);                               /* one in flight: its completion is swallowed */
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);   /* no longer scanned */
    k->mode_set = false;
    k->crtc_epoch++; k->scan_epoch++;
    LOG("output off: the guest's display sleeps");
    return true;
}

bool kms_mode(kms_t *k, uint32_t *w, uint32_t *h, uint32_t *hz)
{
    if (!k->mode_set) return false;
    *w = k->mode.hdisplay; *h = k->mode.vdisplay; *hz = k->mode.vrefresh;
    return true;
}

/* the cursor buffer in the driver's cursor size (DRM_CAP_CURSOR_WIDTH/HEIGHT;
 * the legacy cursor ioctls want the whole buffer, the image in its top-left) */
static bool cursor_bo(kms_t *k, dumb_t *b, bool quiet)
{
    if (b->map) return true;
    uint64_t off;
    if (drmModeCreateDumbBuffer(k->fd, k->cursor.cw, k->cursor.ch, 32, 0, &b->handle, &b->pitch, &b->size) < 0) {
        if (!quiet) LOG("cursor: create %ux%u: %s", k->cursor.cw, k->cursor.ch, strerror(errno));
        memset(b, 0, sizeof(*b));
        return false;
    }
    /* all or nothing: a handle that cannot be mapped is destroyed, so a later attempt never orphans it */
    if (drmModeMapDumbBuffer(k->fd, b->handle, &off) < 0) { if (!quiet) LOG("cursor: map: %s", strerror(errno)); goto undo; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) { if (!quiet) LOG("cursor: mmap: %s", strerror(errno)); b->map = NULL; goto undo; }
    return true;
undo:
    drmModeDestroyDumbBuffer(k->fd, b->handle);
    memset(b, 0, sizeof(*b));
    return false;
}

/* libdrm's mode wrappers return -errno (2.4.124: DRM_IOCTL), older releases -1 with errno set */
static int drm_err(int r) { return r < -1 ? -r : errno; }

/* Take the plane's buffer off.  Only an acknowledged clear ends the ownership: a refused one (the atomic plane disable
 * can fail, e.g. -ENOMEM) leaves bo[bound] scanned out, so it stays owned, is never rewritten or freed, and the clear
 * is retried on the next cursor event.  True when the plane holds no buffer of ours. */
static bool cursor_clear(kms_t *k)
{
    if (!k->cursor.on) return true;
    if (k->standby) return false;                  /* PANEL-HANDOVER-01: no master; retried once the panel is taken */
    int r = RS_CURSOR(k, drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0));
    if (r < 0) {
        if (!k->cursor.clear_failed)
            LOG("cursor: clearing the plane: %s: it keeps cursor buffer %d, retried on the next event", strerror(drm_err(r)),
                k->cursor.bound);
        k->cursor.clear_failed = true;
        k->cursor.clear_err = drm_err(r);
        return false;
    }
    k->cursor.on = false; k->cursor.clear_failed = false;
    return true;
}

/* PROBE -> SW: the device has no cursor plane; the plane buffers are not needed, the software copy takes over */
static void cursor_to_sw(kms_t *k, int e)
{
    LOG("cursor: %s (no hardware cursor on %s): software cursor in the copied frames%s%s", strerror(e), k->conn_name,
        k->zero_copy ? " - but this scanout is zero-copy, so it stays invisible (use --kms-copy)" : "",
        k->cursor.copy_lost ? "; the saved glyph could not be kept (no memory): none drawn until the next image" : "");
    k->cursor.owner = CUR_SW;
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->cursor.bo[i]);   /* never bound: nothing was acknowledged */
    k->cursor.have = false;
    free(k->cursor.orig); k->cursor.orig = NULL;   /* the plane's glyph: the software copy (img) is the one drawn */
    sw_cursor_place(k);                          /* drawn by the caller's flip */
}

/* KMS-ZC-SCALE: the scale of the acknowledged scanout (dw/sw, dh/sh of the scaled primary plane; 1/1 when 1:1), at which
 * the plane's glyph is rendered */
static void cursor_key(const kms_t *k, uint32_t key[4])
{
    if (k->zero_copy && k->geo.scaled) { key[0] = k->geo.dw; key[1] = k->geo.sw; key[2] = k->geo.dh; key[3] = k->geo.sh; }
    else key[0] = key[1] = key[2] = key[3] = 1;
}

/* round(a * num / den), halves up, for den > 0 and a of either sign */
static int64_t scale_round(int64_t a, uint32_t num, uint32_t den)
{
    int64_t n = 2 * a * (int64_t)num + den, d = 2 * (int64_t)den;
    return n >= 0 ? n / d : -((-n + d - 1) / d);
}

/* The glyph (w x h premultiplied ARGB8888) into plane buffer b at the scale key: 1:1 the image as it is, else resampled
 * to round(w * dw / sw) x round(h * dh / sh) with the filter the plane applies to the scaled picture (bilinear, DPU
 * QSEED DPU_SCALE_BIL): pixel centres mapped, edges clamped, premultiplied channels interpolated alike; in the top-left,
 * clipped to the plane, the rest clear.  *gw, *gh: the rendered glyph's size before clipping. */
static void cursor_fill(kms_t *k, dumb_t *b, const uint32_t *argb, uint32_t w, uint32_t h, const uint32_t key[4],
                        uint32_t *gw, uint32_t *gh)
{
    memset(b->map, 0, b->size);
    uint32_t ow = w, oh = h;
    if (key[0] != key[1] || key[2] != key[3]) {
        int64_t sx = scale_round(w, key[0], key[1]), sy = scale_round(h, key[2], key[3]);
        ow = sx < 1 ? 1 : (uint32_t)sx; oh = sy < 1 ? 1 : (uint32_t)sy;
    }
    uint32_t cw = MIN(ow, k->cursor.cw), ch = MIN(oh, k->cursor.ch);
    if (ow == w && oh == h) {
        for (uint32_t r = 0; r < ch; r++) memcpy(b->map + (size_t)r * b->pitch, argb + (size_t)r * w, (size_t)cw * 4);
    } else {
        for (uint32_t Y = 0; Y < ch; Y++) {
            /* source position of the destination pixel centre, 16.16: (Y + 1/2) * h / oh - 1/2, clamped */
            int64_t v = (((int64_t)(2 * Y + 1) * h) << 16) / (2 * (int64_t)oh) - 32768;
            v = v < 0 ? 0 : v > ((int64_t)(h - 1) << 16) ? (int64_t)(h - 1) << 16 : v;
            uint32_t y0 = (uint32_t)(v >> 16), y1 = MIN(y0 + 1, h - 1);
            uint64_t fy = (uint64_t)(v & 0xffff);
            uint32_t *dst = (uint32_t *)(b->map + (size_t)Y * b->pitch);
            for (uint32_t X = 0; X < cw; X++) {
                int64_t u = (((int64_t)(2 * X + 1) * w) << 16) / (2 * (int64_t)ow) - 32768;
                u = u < 0 ? 0 : u > ((int64_t)(w - 1) << 16) ? (int64_t)(w - 1) << 16 : u;
                uint32_t x0 = (uint32_t)(u >> 16), x1 = MIN(x0 + 1, w - 1);
                uint64_t fx = (uint64_t)(u & 0xffff);
                uint32_t p00 = argb[(size_t)y0 * w + x0], p01 = argb[(size_t)y0 * w + x1];
                uint32_t p10 = argb[(size_t)y1 * w + x0], p11 = argb[(size_t)y1 * w + x1], o = 0;
                for (int s = 0; s < 32; s += 8) {
                    uint64_t c = ((p00 >> s) & 0xff) * (65536 - fx) * (65536 - fy) + ((p01 >> s) & 0xff) * fx * (65536 - fy) +
                                 ((p10 >> s) & 0xff) * (65536 - fx) * fy + ((p11 >> s) & 0xff) * fx * fy;
                    o |= (uint32_t)((c + (1ull << 31)) >> 32) << s;
                }
                dst[X] = o;
            }
        }
    }
    if (ow > k->cursor.cw || oh > k->cursor.ch) LOG("cursor: image %ux%u clipped to the %ux%u plane", ow, oh, k->cursor.cw, k->cursor.ch);
    *gw = ow; *gh = oh;
}

/* the glyph into the plane buffer the plane does not hold, at the acknowledged scanout's scale; have on success (false:
 * no buffer, nothing changed; quiet: the buffer's failure is not logged again) */
static bool cursor_render(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y, bool quiet)
{
    if (!k->cursor.cw) {
        uint64_t cw = 64, ch = 64;
        drmGetCap(k->fd, DRM_CAP_CURSOR_WIDTH, &cw);
        drmGetCap(k->fd, DRM_CAP_CURSOR_HEIGHT, &ch);
        k->cursor.cw = (uint32_t)cw; k->cursor.ch = (uint32_t)ch;
    }
    /* never the buffer the plane holds (it stays untouched until the kernel switched away from it) */
    int next = k->cursor.on ? 1 - k->cursor.bound : 1 - k->cursor.cur;
    dumb_t *b = &k->cursor.bo[next];
    if (!cursor_bo(k, b, quiet)) return false;
    uint32_t key[4], rkey[4], gw, gh;
    cursor_key(k, key);
    memcpy(rkey, key, sizeof(key));
    const bool scaled = key[0] != key[1] || key[2] != key[3];
    if (scaled) {
        /* QMAC R1 item 3: a scaled glyph larger than the cursor plane would be clipped and could lose its hotspot.  The
         * explicit fallback: the largest uniform scale at which the whole glyph (and so its hotspot) fits the plane */
        int64_t sx = scale_round(w, key[0], key[1]), sy = scale_round(h, key[2], key[3]);
        if (sx > k->cursor.cw || sy > k->cursor.ch) {
            if ((uint64_t)k->cursor.cw * h <= (uint64_t)k->cursor.ch * w) { rkey[0] = rkey[2] = k->cursor.cw; rkey[1] = rkey[3] = w; }
            else { rkey[0] = rkey[2] = k->cursor.ch; rkey[1] = rkey[3] = h; }
            if (!(k->cursor.fit_w == w && k->cursor.fit_h == h && !memcmp(k->cursor.fit_key, key, sizeof(key))))
                LOG("cursor: the %ux%u image at the scanout's scale would be %lldx%lld, more than the %ux%u plane: drawn "
                    "at the largest scale that fits", w, h, (long long)sx, (long long)sy, k->cursor.cw, k->cursor.ch);
            k->cursor.fit_w = w; k->cursor.fit_h = h; memcpy(k->cursor.fit_key, key, sizeof(key));
        }
    }
    const bool begun = cpu_begin(k, b);           /* L118 U6b-2: the writer's bracket (a lessee sink), before SetCursor2 */
    cursor_fill(k, b, argb, w, h, rkey, &gw, &gh);
    cpu_end(k, b, begun);
    k->cursor.cur = next; k->cursor.w = gw; k->cursor.h = gh;
    k->cursor.hot_x = (uint32_t)scale_round(hot_x, rkey[0], rkey[1]); k->cursor.hot_y = (uint32_t)scale_round(hot_y, rkey[2], rkey[3]);
    if (scaled && hot_x < w && hot_y < h) {
        /* Rounding a valid edge hotspot can land one pixel beyond the fitted glyph. */
        k->cursor.hot_x = MIN(k->cursor.hot_x, gw - 1);
        k->cursor.hot_y = MIN(k->cursor.hot_y, gh - 1);
    }
    k->cursor.ohx = hot_x; k->cursor.ohy = hot_y;
    memcpy(k->cursor.rk, key, sizeof(key));        /* the scanout scale it was rendered for */
    k->cursor.have = true;
    return true;
}

/* KMS-ZC-SCALE: the scanout's scale changed under a rendered glyph (a scaled zero-copy scanout started, was re-placed or
 * ended): the guest's glyph again, at the new scale, into the other buffer (the bound one stays untouched).  If that
 * buffer cannot be had, the last glyph stays (with its own hotspot, so the pointer still lands right) and the new scale
 * is tried again at the next cursor or scanout event - no new image needed; the failure is logged once (QMAC R1 item 3). */
static void cursor_rescale(kms_t *k)
{
    uint32_t key[4];
    cursor_key(k, key);
    if (k->cursor.owner == CUR_SW || !k->cursor.have || !k->cursor.orig || !memcmp(key, k->cursor.rk, sizeof(key))) return;
    bool ok = cursor_render(k, k->cursor.orig, k->cursor.ow, k->cursor.oh, k->cursor.ohx, k->cursor.ohy, k->cursor.rescale_failed);
    if (!ok && !k->cursor.rescale_failed) LOG("cursor: no buffer for the image at the new scale: the last image stays, retried");
    k->cursor.rescale_failed = !ok;
}

/* The one cursor commit: compare the desired cursor with what the plane holds and issue checked calls.  Clears are
 * not gated on the CRTC state (a held buffer is always released); a submit needs a scanned-out CRTC.  A refusal
 * belongs to its image and its CRTC configuration (refused_epoch). */
static void cursor_sync(kms_t *k)
{
    if (k->cursor.owner == CUR_SW) { sw_cursor_place(k); return; }
    cursor_rescale(k);
    bool refused = k->cursor.refused && k->cursor.refused_epoch == k->crtc_epoch;
    bool live = k->mode_set && k->enabled && k->cursor.visible;
    if (!live || !k->cursor.have || refused) {
        cursor_clear(k);
        /* PROBE with a software copy but no plane buffer: a disable tells a device without a cursor plane (ENXIO,
         * checked before the handle) from one that has it; once per image */
        if (live && k->cursor.owner == CUR_PROBE && !k->cursor.have && k->cursor.img && !k->cursor.probed) {
            k->cursor.probed = true;
            int r = RS_CURSOR(k, drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0));
            if (r < 0 && drm_err(r) == ENXIO) cursor_to_sw(k, ENXIO);
        }
        return;
    }
    if (!k->cursor.on || k->cursor.bound != k->cursor.cur || k->cursor.epoch != k->crtc_epoch) {
        dumb_t *b = &k->cursor.bo[k->cursor.cur];
        int r = RS_CURSOR(k, drmModeSetCursor2(k->fd, k->crtc_id, b->handle, k->cursor.cw, k->cursor.ch,
                                               (int32_t)k->cursor.hot_x, (int32_t)k->cursor.hot_y));
        if (r < 0) {
            int e = drm_err(r);
            if (e == ENXIO && k->cursor.owner == CUR_PROBE) { cursor_to_sw(k, e); return; }
            /* any other refusal, or ENXIO once the plane worked: the plane keeps what it held (the kernel did not
             * switch); it stays the only owner and is cleared, never left on the previous image */
            k->cursor.refused = true; k->cursor.refused_epoch = k->crtc_epoch;
            if (cursor_clear(k))
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane is cleared until the next image or mode",
                    k->cursor.cw, k->cursor.ch, strerror(e));
            else
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane still holds cursor buffer %d", k->cursor.cw,
                    k->cursor.ch, strerror(e), k->cursor.bound);
            return;
        }
        if (k->cursor.owner == CUR_PROBE) {      /* the plane exists: the software copy is not needed any more */
            k->cursor.owner = CUR_PLANE;
            free(k->cursor.img); k->cursor.img = NULL;
            LOG("cursor: hardware plane %ux%u on %s", k->cursor.cw, k->cursor.ch, k->conn_name);
        }
        k->cursor.on = true; k->cursor.bound = k->cursor.cur; k->cursor.epoch = k->crtc_epoch; k->cursor.sets++;
        k->cursor.clear_failed = false;
    }
    /* Place the bound glyph's hotspot at the mapped guest pointer, even if a failed rescale kept the old glyph. */
    int64_t px = (int64_t)k->cursor.x + k->cursor.ohx;
    int64_t py = (int64_t)k->cursor.y + k->cursor.ohy;
    if (k->zero_copy && k->geo.scaled) {
        px = scale_round(px, k->geo.dw, k->geo.sw);
        py = scale_round(py, k->geo.dh, k->geo.sh);
    }
    int32_t mx = (int32_t)(k->ox + px - k->cursor.hot_x);
    int32_t my = (int32_t)(k->oy + py - k->cursor.hot_y);
    int r = RS_CURSOR(k, drmModeMoveCursor(k->fd, k->crtc_id, mx, my));
    if (r < 0 && !k->cursor.move_failed)
        LOG("cursor: drmModeMoveCursor: %s: the plane stays where it was until a move is accepted", strerror(drm_err(r)));
    k->cursor.move_failed = r < 0;
    k->cursor.moves++;
}

static void sw_cursor_damage(kms_t *k, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    rect_add(&k->buf[0].dirty, x, y, (int)w, (int)h);
    rect_add(&k->buf[1].dirty, x, y, (int)w, (int)h);
}

/* premultiplied ARGB8888 over the XRGB8888 copy of the frame, clipped to the scanout and the mode */
static void sw_cursor_blend(kms_t *k, dumb_t *b)
{
    if (k->cursor.owner != CUR_SW || !k->cursor.dw || !k->cursor.img || !b->map) return;
    for (uint32_t r = 0; r < k->cursor.dh; r++) {
        int gy = k->cursor.dy + (int)r, py = gy + k->oy;
        if (gy < 0 || gy >= (int)k->sh || py < 0 || py >= k->mode.vdisplay) continue;
        uint32_t *dst = (uint32_t *)(b->map + (size_t)py * b->pitch);
        const uint32_t *src = k->cursor.img + (size_t)r * k->cursor.iw;
        for (uint32_t c = 0; c < k->cursor.dw; c++) {
            int gx = k->cursor.dx + (int)c, px = gx + k->ox;
            if (gx < 0 || gx >= (int)k->sw || px < 0 || px >= k->mode.hdisplay) continue;
            uint32_t sp = src[c], a = sp >> 24;
            if (!a) continue;
            if (a == 255) { dst[px] = sp; continue; }
            uint32_t d = dst[px], o = 0xff000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                uint32_t v = ((sp >> sh) & 0xff) + ((((d >> sh) & 0xff) * (255 - a) + 127) / 255);
                o |= (v > 255 ? 255 : v) << sh;
            }
            dst[px] = o;
        }
    }
}

/* the software cursor's rectangle for the current state: the old one and the new one are damaged in both buffers
 * (re-copied from the guest frame, then blended); x, y is the image's top-left (qdp.h) */
static void sw_cursor_place(kms_t *k)
{
    if (k->cursor.dw) sw_cursor_damage(k, k->cursor.dx, k->cursor.dy, k->cursor.dw, k->cursor.dh);
    k->cursor.dw = k->cursor.dh = 0;
    if (k->cursor.visible && k->cursor.img) {
        k->cursor.dx = k->cursor.x; k->cursor.dy = k->cursor.y;
        k->cursor.dw = k->cursor.iw; k->cursor.dh = k->cursor.ih;
        sw_cursor_damage(k, k->cursor.dx, k->cursor.dy, k->cursor.dw, k->cursor.dh);
    }
    k->cursor.moves++;
}

/* a new glyph, stored only for the owner(s) that may present it: the plane buffer (PROBE, PLANE) and the software copy
 * (PROBE, SW).  A define without pixels (qdev-host drops absent or oversized images) leaves no image to show. */
static void cursor_define(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y)
{
    k->cursor.refused = false; k->cursor.probed = false;
    k->cursor.have = false;
    free(k->cursor.orig); k->cursor.orig = NULL;
    if (!argb || !w || !h) { free(k->cursor.img); k->cursor.img = NULL; k->cursor.copy_lost = false; return; }
    if (k->cursor.owner != CUR_SW) {
        /* KMS-ZC-SCALE: the guest's glyph is kept to render it again when the scanout's scale changes; without memory
         * for it the glyph keeps the scale it is rendered at now until the next image */
        k->cursor.orig = malloc((size_t)w * h * 4);
        if (k->cursor.orig) { memcpy(k->cursor.orig, argb, (size_t)w * h * 4); k->cursor.ow = w; k->cursor.oh = h; }
        else LOG("cursor: no memory to keep a %ux%u image: it is not re-rendered when the scanout's scale changes", w, h);
        k->cursor.rescale_failed = false;
        cursor_render(k, argb, w, h, hot_x, hot_y, false);
    }
    if (k->cursor.owner != CUR_PLANE) {
        uint32_t *n = realloc(k->cursor.img, (size_t)w * h * 4);
        if (n) { memcpy(n, argb, (size_t)w * h * 4); k->cursor.img = n; k->cursor.iw = w; k->cursor.ih = h; k->cursor.copy_lost = false; }
        else {
            free(k->cursor.img); k->cursor.img = NULL; k->cursor.copy_lost = true;
            if (k->cursor.owner == CUR_SW) LOG("cursor: no memory for a %ux%u image: the software cursor draws none until the next image", w, h);
        }
    }
}

void kms_cursor(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y,
                bool define, bool visible, int32_t x, int32_t y)
{
    if (!k) return;
    SLOW_NOTE(k, "cursor");
    k->cursor.visible = visible; k->cursor.x = x; k->cursor.y = y;
    if (define) cursor_define(k, argb, w, h, hot_x, hot_y);
    cursor_sync(k);
    if (k->cursor.owner == CUR_SW) flip_sync(k);   /* the software cursor shows with the next flip */
}

void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h)
{
    SLOW_NOTE(k, "update");
    if (k->resume_copy && !k->mode_set && k->enabled && !k->zero_copy) {
        /* KMS-ZC-SCALE: zc_scaled_exit turned the CRTC off; this frame sets the copied mode (tried again per frame) */
        scanout_set(k, pix, k->sw, k->sh, stride, true, -1, 0);
        k->resume_copy = !k->mode_set;
        return;
    }
    if (!k->mode_set || !k->enabled || k->zero_copy) return;   /* zero-copy: the panel reads the memfd itself */
    spix_assign(k, pix); k->sstride = stride;
    rect_add(&k->buf[0].dirty, x, y, w, h);
    rect_add(&k->buf[1].dirty, x, y, w, h);
    flip_sync(k);
}
/* L118 KMS-OWNER-FRAME-IOCTLS R4 (kms-sink.h) */
bool kms_update_owes_mode(const kms_t *k)
{
    return k && !k->standby && k->resume_copy && !k->mode_set && k->enabled && !k->zero_copy;
}
void kms_update_snapshot(kms_t *k, GBytes *pix, uint32_t stride)
{
    if (!kms_update_owes_mode(k) || !pix || !k->sw || !k->sh) return;
    if (g_bytes_get_size(pix) < (size_t)(k->sh - 1) * stride + (size_t)k->sw * 4) {
        LOG("zero-copy: the copied mode set owed: the snapshot is smaller than the %ux%u scanout (stride %u): not set "
            "(owed to the next update)", k->sw, k->sh, stride);
        return;
    }
    k->spix_in = pix;
    kms_update(k, g_bytes_get_data(pix, NULL), stride, 0, 0, (int)k->sw, (int)k->sh);
    k->spix_in = NULL;
}

/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a) (kms-sink.h) */
void kms_set_escalate(kms_t *k, void (*ask)(void *), void *ctx) { if (k) { k->esc_ask = ask; k->esc_ctx = ctx; } }
bool kms_escalation_owed(const kms_t *k) { return k && k->esc_step; }
void kms_escalate_snapshot(kms_t *k, GBytes *pix, uint32_t stride)
{
    if (!k || !k->esc_step) return;
    const int step = k->esc_step, err = k->esc_err;
    const char *why = k->esc_why;
    k->esc_step = 0;
    if (!k->standby && k->zero_copy) {
        /* the scaled exits copy the wanted frame (spix): here the snapshot of it, never the plugin's mapping (R2) */
        if (pix && k->sw && k->sh && g_bytes_get_size(pix) >= (size_t)(k->sh - 1) * stride + (size_t)k->sw * 4) {
            k->spix_in = pix;
            spix_assign(k, g_bytes_get_data(pix, NULL));
            k->sstride = stride;
        } else {
            LOG("zero-copy: the refused flip's mode set: no snapshot of the %ux%u scanout: a copied exit shows black",
                k->sw, k->sh);
            spix_assign(k, NULL);
        }
        switch (step) {
        case ZC_ESC_FLIP:                          /* zc_try_flip's escalation, its state checked again */
            if (k->zc_want && !k->zc_pend) {
                if (k->zc_want == k->zc_scan) { k->zc_want = 0; k->zc_refusals = 0; zc_hard_reset(k); zc_retry_set(k, 0); }
                else zc_flip_escalate(k, err);   /* (as zc_try_flip's: L124 R2) */
            }
            break;
        case ZC_ESC_EXIT: if (k->zc_want && !k->zc_pend) zc_scaled_exit(k, why, err); break;
        case ZC_ESC_PARK: if (!k->zc_pend) zc_scaled_exit(k, NULL, 0); break;
        }
        k->spix_in = NULL;
    }
    zc_ready(k, false);                            /* held: queued for kms_unhold, on the owner's loop */
}

/* L177 D1-RECV-STATS (kms-sink.h) */
void kms_set_recv_stats(kms_t *k, bool on)
{
    if (!k) return;
    if (!on) memset(&k->rs, 0, sizeof(k->rs));
    k->rs.on = on;
}
void kms_recv_stats(kms_t *k, kms_recv_stats_t *out, bool reset)
{
    if (!k) { if (out) memset(out, 0, sizeof(*out)); return; }
    if (out) *out = k->rs.w;
    if (reset) memset(&k->rs.w, 0, sizeof(k->rs.w));
}

void kms_stats(kms_t *k, FILE *out, bool reset)
{
    double now = now_s(), dt = k->st.t_last_print ? now - k->st.t_last_print : 0;
    fprintf(out, "kms: %s %ux%u@%u%s: flips %llu (%.1f/s), damage->vblank avg %.2f ms max %.2f ms, copy avg %.3f ms max %.3f ms, %.1f MB copied\n",
            k->conn_name, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->zero_copy ? " zero-copy" : "", (unsigned long long)k->st.flips,
            dt > 0 ? k->st.flips / dt : 0.0, k->st.flips ? k->st.lat_sum / k->st.flips * 1e3 : 0.0, k->st.lat_max * 1e3,
            k->st.flips ? k->st.copy_sum / k->st.flips * 1e3 : 0.0, k->st.copy_max * 1e3, k->st.bytes / 1e6);
    if (k->cursor.owner == CUR_PLANE)
        fprintf(out, "kms: cursor %ux%u plane: %llu images, %llu moves\n", k->cursor.cw, k->cursor.ch,
                (unsigned long long)k->cursor.sets, (unsigned long long)k->cursor.moves);
    else if (k->cursor.owner == CUR_SW)
        fprintf(out, "kms: cursor in the copied frames (no plane): %llu moves\n", (unsigned long long)k->cursor.moves);
    if (reset) { memset(&k->st, 0, sizeof(k->st)); }
    k->st.t_last_print = now;
}

void kms_set_dump_done(kms_t *k, screen_dump_done_fn done, void *context)
{
    k->dump_done = done;
    k->dump_context = context;
}

bool kms_dump_front(kms_t *k, const char *path)
{
    if (!k->mode_set || k->zero_copy) { errno = ENODATA; return false; } /* zero-copy: VRAM is the screen */
    dumb_t *b = &k->buf[k->front];
    size_t size = (size_t)b->size;
    if ((uint64_t)size != b->size) { errno = EOVERFLOW; return false; }
    return screen_dump_submit(path, b->map, size, k->mode.hdisplay, k->mode.vdisplay, b->pitch,
                              2, 1, 0, k->dump_done, k->dump_context);
}

/* L124 QDEVHOST-PANEL-BAR0-01 (kms-sink.h): the sink's loop sources off the loop while one other thread uses it */
void kms_hold(kms_t *k)
{
    if (!k || k->held) return;
    guint *src[] = { &k->ev_watch, &k->zc_retry, &k->zc_park, &k->zc_ready_idle };
    for (size_t i = 0; i < sizeof(src) / sizeof(src[0]); i++)
        if (*src[i]) { g_source_remove(*src[i]); *src[i] = SRC_HELD; }
    k->held = true;
}
void kms_unhold(kms_t *k)
{
    if (!k || !k->held) return;
    k->held = false;
    if (k->ev_watch == SRC_HELD) k->ev_watch = g_unix_fd_add(k->fd, G_IO_IN, drm_event_cb, k);
    if (k->zc_retry == SRC_HELD)                   /* L124 D-KX-REFUSED-FLIP-RETRY-RATE: at the interval last wanted
                                                    * (zc_retry_set, R2: also while held); a fresh nominal interval */
        k->zc_retry = g_timeout_add(k->zc_retry_ms ? k->zc_retry_ms : 16, zc_retry_cb, k);
    if (k->zc_park == SRC_HELD) k->zc_park = g_timeout_add(ZC_PARK_RETRY_MS, zc_park_cb, k);
    if (k->zc_ready_idle == SRC_HELD) k->zc_ready_idle = g_idle_add(zc_ready_cb, k);
}

void kms_close(kms_t *k)
{
    if (!k) return;
    src_drop(&k->ev_watch);
    src_drop(&k->zc_ready_idle);
    src_drop(&k->zc_park);
    /* L118 U5: the leases first (off, revoke, off), best effort: the kernel revokes them with this file anyway, but a
     * lessee's frame would stay on its CRTC until that lessee closes */
    while (!k->standby && k->nlease) {
        const char *step = NULL;
        int lr = lease_end(k, 0, &step);
        if (lr < 0) {
            LOG("close: %s of lease %u (%s, CRTC %u): %s", step, k->lease[0].lessee, k->lease[0].name, k->lease[0].crtc,
                strerror(-lr));
            lease_forget(k, 0);
        }
    }
    /* the plane first, so the restored console never shows the guest's glyph.  PANEL-HANDOVER-01: a standby sink holds
     * nothing on the CRTC (released, or never taken) and may not touch it: the owner of the panel restores nothing of it */
    int cr = !k->standby && k->cursor.on ? drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0) : 0;
    /* R2: a standby sink whose release could not clear the plane (cursor.on kept, cursor_clear's rule) cannot clear it
     * now either: the still-bound buffer is left to the kernel, as after a refused clear (H-15) */
    bool keep_bound = k->cursor.on && (cr < 0 || k->standby);
    int rr = 0;
    if (k->standby) rr = 0;
    else if (k->lessee) {
        /* L118 U6b-2: a lessee has no console CRTC of its own to restore: its CRTC off when anything of ours may be on
         * it (any acknowledged configuration), before the frame buffers and imports go (RmFB of a scanned fb would be an
         * unacknowledged implicit disable).  A refusal (EACCES: the lessor is no longer master; ENOENT: the lease was
         * revoked) is logged and the close goes on: the lease holder's off and the lessor's lease end still owe it. */
        if (k->mode_set || k->zero_copy || k->crtc_epoch) rr = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
        if (rr < 0) LOG("close: the lessee's CRTC %u off refused: %s; the lease holder's off and the lessor's lease end "
                        "owe it", k->crtc_id, strerror(drm_err(rr)));
        rr = 0;
    }
    else if (k->saved && k->saved->mode_valid)
        rr = drmModeSetCrtc(k->fd, k->saved->crtc_id, k->saved->buffer_id, k->saved->x, k->saved->y, &k->conn_id, 1, &k->saved->mode);
    else if (k->mode_set)
        rr = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    if (rr < 0) LOG("close: restoring the CRTC: %s", strerror(drm_err(rr)));
    if (k->saved) drmModeFreeCrtc(k->saved);
    if (cr < 0)   /* terminal: the handle of the still-bound buffer is left to the kernel, released with the fd */
        LOG("cursor: close: clearing the plane: %s: cursor buffer %d stays bound; its handle is released with the device",
            strerror(drm_err(cr)), k->cursor.bound);
    else if (keep_bound)
        LOG("cursor: close (standby): the plane's clear was never acknowledged: cursor buffer %d stays bound; its handle "
            "is released with the device", k->cursor.bound);
    for (int i = 0; i < 2; i++) {
        dumb_t *b = &k->cursor.bo[i];
        if (keep_bound && i == k->cursor.bound) {   /* our mapping goes regardless; the GEM handle stays */
            if (b->has_sync) close(b->sync_fd);      /* L118 U6b-2: its bracket export */
            if (b->map) munmap(b->map, b->size);
            memset(b, 0, sizeof(*b));
        } else {
            dumb_destroy(k, b);
        }
    }
    free(k->cursor.img);
    free(k->cursor.orig);
    zc_release(k);
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
    if (!k->standby && !k->lessee) drmDropMaster(k->fd);
    /* L118 U6b-2: a lessee's fd is its holder's (closed after its off); L124: a sink never probed (kms_new) has none */
    if (!k->lessee && k->fd >= 0) close(k->fd);
    g_free(k->edid);
    spix_assign(k, NULL);                          /* R2: a snapshot the sink still held */
    g_free(k->spec);
    g_free(k);
}
