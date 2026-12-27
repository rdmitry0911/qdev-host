/* kms-zc-scale-test - KMS-ZC-SCALE (lane L49, 2026-12-05): a guest mode the --kms connector has no mode for is scanned out
 * zero-copy by the CRTC's primary plane, scaled to the aspect-fit rectangle of the preferred mode (black bars); exact
 * modes stay as they are; a refused scaling keeps today's copy path (guest centered 1:1), logged once with the reason;
 * the hardware cursor's position and hotspot map through the same scale.
 *
 * Production code under test: qdev-host kms-sink.c, compiled in through tools/kms-cursor-test.c (its DRM doubles,
 * unchanged apart from three test-only hooks into this file's kernel model).
 *
 * Contract sources (the oracles below are derived from these, not from kms-sink.c):
 *   - Owner report and brief 2026-12-05 (VM 102, eDP-1 2880x1800@120, guest 1440x1080 shown 1:1 "small picture"):
 *     scale to fit keeping the aspect ratio, 4:3 on 16:10 = pillarbox, bars black; src rect = the guest size, crtc rect =
 *     the aspect-fit destination; exact-size modes unchanged; refusal = today's behaviour, logged once with the reason;
 *     cursor position and hotspot through the same scale.
 *   - Owner directive 2026-11-23: no copy of the frame into a surface (universal): the scaled scanout is the guest's own
 *     buffer (the imported memfd slot), no frame-sized dumb buffer.
 *   - DRM uAPI (Linux v7.3 drm_mode.h, drm_plane.c, drm_atomic_helper.c, drm_atomic_uapi.c): plane SRC_X/Y/W/H are 16.16
 *     fixed point in fb pixels, CRTC_X/Y/W/H integers in CRTC pixels; an atomic commit is all or nothing and needs
 *     DRM_CLIENT_CAP_ATOMIC; a mode change needs DRM_MODE_ATOMIC_ALLOW_MODESET; a legacy PAGE_FLIP on an atomic driver
 *     uses crtc->primary, keeps that plane's src/crtc rectangles and refuses an fb smaller than the src rectangle
 *     (drm_mode_page_flip_ioctl -> drm_framebuffer_check_src_coords, ENOSPC); a legacy SETCRTC puts the primary plane
 *     back to the whole mode (drm_atomic_helper_set_config); areas of the CRTC no plane covers show the CRTC background.
 *   - msm DPU (v7.3 dpu_plane.c, dpu_rm.c; laptop kernel 7.3.5-1-pve, DPU 12.2 "glymur", read-only debugfs 2026-12-05):
 *     scale limits upscale <= 20 (MAX_UPSCALE_RATIO), downscale <= 4 (MAX_DOWNSCALE_RATIO) via
 *     drm_atomic_helper_check_plane_state (ERANGE beyond); an SSPP without a scaler refuses any scaling with -ERANGE
 *     (dpu_plane_atomic_check_pipe); with virtual planes (default on) a scaled plane gets a VIG SSPP (QSEED, bilinear,
 *     DPU_SCALE_BIL); the plane may be positioned (can_position = true); background black (debugfs background_color).
 *   - The glyph filter: the cursor plane does not scale, so the sink resamples the glyph like the plane resamples the
 *     picture - bilinear, pixel centres ((X + 1/2) * w / gw - 1/2), edges clamped, premultiplied channels; the oracle
 *     below is a separate double-precision implementation of that rule (tolerance 1 per channel).
 *
 * Geometry oracle (computed by hand, aspect fit = largest rectangle of the guest's aspect inside the mode, rounded, centered):
 *   2880x1800 mode: 1440x1080 (4:3) -> 2400x1800 +240+0; 1920x1080 (16:9) -> 2880x1620 +0+90; 1440x900 (16:10, smaller)
 *   -> 2880x1800 +0+0; 3840x2400 (larger) -> 2880x1800 +0+0; 3840x2160 (larger 16:9) -> 2880x1620 +0+90; 320x200 (x9)
 *   -> 2880x1800 +0+0.  96x64 mode: 64x48 -> 85x64 +5+0 (64*64/48 = 85.33).
 *   Cursor, 1440x1080 in 2400x1800 +240+0 (x 5/3): a 16x16 glyph -> 27x27 (26.67), hotspot 3,4 -> 5,7 (5, 6.67); image
 *   top-left 100,200 -> pointer 103,204 -> 240 + 171.67 = 412, 340 -> top-left 407,333; top-left -10,-4 -> pointer -7,0 ->
 *   240 - 11.67 = 228 (rounded 240 - 12), 0 -> top-left 223,-7.
 *
 * Boundary double scope: a deterministic model of the kernel side only - the atomic uAPI as above (client cap, property
 * lookup, mode blob, commit checks: the CRTC's primary plane, ALLOW_MODESET for a mode change, src within the fb, the
 * destination inside the mode, the DPU scale limits, a plane without a scaler), legacy SETCRTC/PAGE_FLIP effects on the
 * primary plane, plus the established cursor/udmabuf/PRIME doubles.  No DRM device, GPU, display controller or guest:
 * this is not native-GPU, panel or E2E evidence; the stand run on VM 102 is separate.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <math.h>

#define drmSetClientCap t_drmSetClientCap
#define drmModeGetPlaneResources t_drmModeGetPlaneResources
#define drmModeGetPlane t_drmModeGetPlane
#define drmModeObjectGetProperties t_drmModeObjectGetProperties
#define drmModeGetProperty t_drmModeGetProperty
#define drmModeCreatePropertyBlob t_drmModeCreatePropertyBlob
#define drmModeDestroyPropertyBlob t_drmModeDestroyPropertyBlob
#define drmModeAtomicAlloc t_drmModeAtomicAlloc
#define drmModeAtomicFree t_drmModeAtomicFree
#define drmModeAtomicAddProperty t_drmModeAtomicAddProperty
#define drmModeAtomicCommit t_drmModeAtomicCommit
static void s_setcrtc(uint32_t fb, const void *m);
static int s_flip(uint32_t fb);
static void s_addfb2(uint32_t id, uint32_t w, uint32_t h);
#include <linux/udmabuf.h>
static void s_udmabuf(int fd, const struct udmabuf_create *c);
static void s_prime(int prime, uint32_t handle);
#define KCT_SETCRTC_HOOK(fb, m) s_setcrtc(fb, m)
#define KCT_FLIP_HOOK(fb) s_flip(fb)
#define KCT_ADDFB2_HOOK(id, w, h) s_addfb2(id, w, h)
#define KCT_UDMABUF_HOOK(fd, c) s_udmabuf(fd, c)
#define KCT_PRIME_HOOK(prime, h) s_prime(prime, h)
#ifdef KZS_LIB
/* Test-only: stop the production release at its CRTC-off ioctl, before the kernel changes scanout. */
static int s_master_hook(int fd, const char *op);
#define KCT_MASTER_HOOK(fd, op) s_master_hook(fd, op)
#endif
#define main kms_cursor_test_main_unused
#include "kms-cursor-test.c"
#undef main
#ifdef KZS_LIB
/* one-shot: the armed op ("crtc-off", "setcrtc": a SETCRTC with a frame buffer, "modeset-commit": an atomic commit with
 * ALLOW_MODESET) waits until opened (5 s cap) */
static int s_latch_arm, s_latch_entered, s_latch_release;
static const char *s_latch_op = "crtc-off";
static void s_latch(const char *op)
{
    if (!strcmp(op, s_latch_op) && __atomic_exchange_n(&s_latch_arm, 0, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&s_latch_entered, 1, __ATOMIC_SEQ_CST);
        for (int i = 0; i < 500 && !__atomic_load_n(&s_latch_release, __ATOMIC_SEQ_CST); ++i) usleep(10000);
    }
}
static int s_master_hook(int fd, const char *op)
{
    (void)fd;
    s_latch(op);
    return 0;
}
void kzs_latch_op(const char *op)
{
    __atomic_store_n(&s_latch_arm, 0, __ATOMIC_SEQ_CST);
    s_latch_op = op;
    __atomic_store_n(&s_latch_entered, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_latch_release, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&s_latch_arm, 1, __ATOMIC_SEQ_CST);
}
void kzs_latch_crtc_off(void) { kzs_latch_op("crtc-off"); }
bool kzs_latch_entered(void) { return __atomic_load_n(&s_latch_entered, __ATOMIC_SEQ_CST); }
void kzs_latch_open(void) { __atomic_store_n(&s_latch_release, 1, __ATOMIC_SEQ_CST); }
#endif
/* which memfd range each import holds, as the kernel was told (UDMABUF_CREATE offset -> dma-buf fd -> PRIME handle ->
 * AddFB2 fb 2000 + handle): the oracle for "which producer slot is on screen" (kms-zc-scale-host-test.c) */
static int64_t fd_off[1024], h_off[NSLOT];
static void s_udmabuf(int fd, const struct udmabuf_create *c) { if (fd >= 0 && fd < 1024) fd_off[fd] = (int64_t)c->offset; }
static void s_prime(int prime, uint32_t handle) { if (handle < NSLOT) h_off[handle] = prime >= 0 && prime < 1024 ? fd_off[prime] : -1; }
/* the libdrm free functions stay real: the doubles allocate with calloc as libdrm does (drmFree = free) */

/* ------------------------------------------------------------------ the kernel model */
#define P_PRIMARY 50               /* crtc->primary of CRTC 37 (index 0) */
#define P_PRIMARY2 56              /* the primary plane of CRTC 39 (index 1), bound there */
#define P_OVERLAY 62
#define P_CURSOR 98
#define CRTC2 39
enum { PR_TYPE = 300, PR_FB_ID, PR_CRTC_ID, PR_SRC_X, PR_SRC_Y, PR_SRC_W, PR_SRC_H, PR_CRTC_X, PR_CRTC_Y, PR_CRTC_W, PR_CRTC_H,
       PR_MODE_ID = 320, PR_ACTIVE };
static const struct { uint32_t id; const char *name; } prop_names[] = {
    { PR_TYPE, "type" }, { PR_FB_ID, "FB_ID" }, { PR_CRTC_ID, "CRTC_ID" }, { PR_SRC_X, "SRC_X" }, { PR_SRC_Y, "SRC_Y" },
    { PR_SRC_W, "SRC_W" }, { PR_SRC_H, "SRC_H" }, { PR_CRTC_X, "CRTC_X" }, { PR_CRTC_Y, "CRTC_Y" }, { PR_CRTC_W, "CRTC_W" },
    { PR_CRTC_H, "CRTC_H" }, { PR_MODE_ID, "MODE_ID" }, { PR_ACTIVE, "ACTIVE" } };
struct t_req { int n; struct { uint32_t obj, prop; uint64_t v; } p[64]; };
static struct {
    int cap_errno, atomic;         /* DRM_CLIENT_CAP_ATOMIC refused (a non-atomic driver) / granted */
    int no_scaler;                 /* the plane has no scaler (DPU DMA SSPP): any src != dst is ERANGE */
    int commit_errno;              /* refuse the commit (after the checks) */
    int n_commit, n_commit_ok, n_setcrtc_fb, wrong_plane, stolen, no_modeset_flag, bad_flip, outside, blobs_live;
    /* PANEL-TAKE-FOREIGN-PLANES-01: disable-only commits (planes CRTC_ID 0 + FB_ID 0) and their refusal; presents of ours
     * (an acknowledged commit or SETCRTC with a frame buffer) while another master's plane is still on the target CRTC */
    int disable_errno, n_disable, n_disable_ok, present_foreign, disabled_own_primary;
    uint32_t mw, mh;               /* the CRTC's mode */
    /* the primary plane of CRTC 37 as the kernel holds it (its fb is T.scan_fb) */
    uint32_t sx, sy, sw, sh;       /* src, whole pixels */
    int cx, cy; uint32_t cw, ch;   /* crtc rectangle */
    drmModeModeInfo blob[16]; bool blob_used[16];
    uint32_t fbw[1024], fbh[1024]; /* fb id - 2000 -> its size */
} S;
static bool s_scaled(void) { return S.sw != S.cw || S.sh != S.ch; }
static void pl_default(void);
static int foreign_on_target(void);
static void s_reset(void) { memset(&S, 0, sizeof(S)); S.mw = MW; S.mh = MH; S.sw = S.cw = MW; S.sh = S.ch = MH; pl_default(); }

static void s_setcrtc(uint32_t fb, const void *mv)    /* legacy SETCRTC: the primary plane covers the whole mode */
{
    const drmModeModeInfo *m = mv;
    if (fb && fb != 777 && m) {
        S.n_setcrtc_fb++;
        if (foreign_on_target()) S.present_foreign++;
        S.mw = m->hdisplay; S.mh = m->vdisplay;
        S.sx = S.sy = 0; S.sw = S.cw = m->hdisplay; S.sh = S.ch = m->vdisplay; S.cx = S.cy = 0;
    }
}
static int s_flip(uint32_t fb)                         /* legacy PAGE_FLIP: the src rectangle must lie in the new fb */
{
    if (fb >= 2000 && fb - 2000 < 1024 && S.fbw[fb - 2000] &&
        (S.fbw[fb - 2000] < S.sx + S.sw || S.fbh[fb - 2000] < S.sy + S.sh)) { S.bad_flip++; return ENOSPC; }
    return 0;
}
static void s_addfb2(uint32_t id, uint32_t w, uint32_t h) { if (id >= 2000 && id - 2000 < 1024) { S.fbw[id - 2000] = w; S.fbh[id - 2000] = h; } }

int t_drmSetClientCap(int fd, uint64_t cap, uint64_t v)
{
    if (cap != DRM_CLIENT_CAP_ATOMIC) { errno = EINVAL; return -1; }
    if (S.cap_errno) { errno = S.cap_errno; return -1; }
    S.atomic = (int)v;
    return 0;
}
/* The planes (QMAC R1 item 1: configurable).  Each CRTC's crtc->primary is fixed (drm_crtc_init_with_planes); a legacy
 * SETCRTC/PAGE_FLIP drives exactly that plane, so the target CRTC's primary is bound to it while the CRTC scans (T.scan_fb).
 * Default (DPU virtual planes): primaries 50 (CRTC 37) and 56 (CRTC 39, bound there), every plane can drive every CRTC. */
static struct { uint32_t id; uint64_t type; uint32_t possible; uint32_t bound; } PL[6];
static int NPL;
static uint32_t prim_of(uint32_t crtc) { return crtc == CRTC ? P_PRIMARY : crtc == CRTC2 ? P_PRIMARY2 : 0; }
static void pl_default(void)
{
    NPL = 4;
    PL[0].id = P_PRIMARY;  PL[0].type = DRM_PLANE_TYPE_PRIMARY; PL[0].possible = 3; PL[0].bound = 0;
    PL[1].id = P_PRIMARY2; PL[1].type = DRM_PLANE_TYPE_PRIMARY; PL[1].possible = 3; PL[1].bound = CRTC2;
    PL[2].id = P_OVERLAY;  PL[2].type = DRM_PLANE_TYPE_OVERLAY; PL[2].possible = 3; PL[2].bound = 0;
    PL[3].id = P_CURSOR;   PL[3].type = DRM_PLANE_TYPE_CURSOR;  PL[3].possible = 3; PL[3].bound = 0;
}
static uint32_t target_crtc(void) { return T.k ? T.k->crtc_id : CRTC; }
static uint32_t pl_crtc(int i)                         /* the CRTC a plane is bound to as the kernel holds it */
{
    if (PL[i].id == prim_of(target_crtc())) return T.scan_fb ? target_crtc() : 0;
    return PL[i].bound;
}
drmModePlaneResPtr t_drmModeGetPlaneResources(int fd)
{
    drmModePlaneResPtr r = calloc(1, sizeof(*r));
    r->count_planes = (uint32_t)NPL; r->planes = calloc(6, sizeof(uint32_t));
    for (int i = 0; i < NPL; i++) r->planes[i] = PL[i].id;
    return r;
}
drmModePlanePtr t_drmModeGetPlane(int fd, uint32_t id)
{
    for (int i = 0; i < NPL; i++)
        if (PL[i].id == id) {
            drmModePlanePtr p = calloc(1, sizeof(*p));
            p->plane_id = id; p->possible_crtcs = PL[i].possible; p->crtc_id = pl_crtc(i);
            /* the target CRTC's primary scans ours (T.scan_fb); any other bound plane holds another master's fb, which
             * outlives its file (CLOSEFB, or the plane's own reference: debugfs 20261227T202007Z, "allocated by =
             * kwin_wayland" with no kwin process alive) */
            p->fb_id = p->crtc_id ? (PL[i].id == prim_of(target_crtc()) ? T.scan_fb : 4321) : 0;
            return p;
        }
    return NULL;
}
/* another master's plane (not the target CRTC's primary, which is ours) bound to the target CRTC */
static int foreign_on_target(void)
{
    int n = 0;
    for (int i = 0; i < NPL; i++) if (PL[i].id != prim_of(target_crtc()) && PL[i].bound == target_crtc()) n++;
    return n;
}
static uint64_t pl_type(uint32_t id) { for (int i = 0; i < NPL; i++) if (PL[i].id == id) return PL[i].type; return DRM_PLANE_TYPE_OVERLAY; }
drmModeObjectPropertiesPtr t_drmModeObjectGetProperties(int fd, uint32_t id, uint32_t type)
{
    drmModeObjectPropertiesPtr r = calloc(1, sizeof(*r));
    r->props = calloc(16, sizeof(uint32_t)); r->prop_values = calloc(16, sizeof(uint64_t));
    if (type == DRM_MODE_OBJECT_PLANE) {
        for (uint32_t p = PR_TYPE; p <= PR_CRTC_H; p++) r->props[r->count_props++] = p;
        r->prop_values[0] = pl_type(id);
    } else if (type == DRM_MODE_OBJECT_CRTC) {
        r->props[r->count_props++] = PR_ACTIVE; r->props[r->count_props++] = PR_MODE_ID;
    } else if (type == DRM_MODE_OBJECT_CONNECTOR) {
        r->props[r->count_props++] = PR_CRTC_ID;
    }
    return r;
}
drmModePropertyPtr t_drmModeGetProperty(int fd, uint32_t id)
{
    for (size_t i = 0; i < sizeof(prop_names) / sizeof(prop_names[0]); i++)
        if (prop_names[i].id == id) {
            drmModePropertyPtr p = calloc(1, sizeof(*p));
            p->prop_id = id; snprintf(p->name, sizeof(p->name), "%s", prop_names[i].name);
            return p;
        }
    return NULL;
}
int t_drmModeCreatePropertyBlob(int fd, const void *data, size_t len, uint32_t *id)
{
    if (len != sizeof(drmModeModeInfo)) return -EINVAL;
    for (int i = 0; i < 16; i++)
        if (!S.blob_used[i]) { S.blob_used[i] = true; memcpy(&S.blob[i], data, len); *id = 500 + (uint32_t)i; S.blobs_live++; return 0; }
    return -ENOMEM;
}
int t_drmModeDestroyPropertyBlob(int fd, uint32_t id)
{
    if (id < 500 || id >= 516 || !S.blob_used[id - 500]) return -ENOENT;
    S.blob_used[id - 500] = false; S.blobs_live--;
    return 0;
}
drmModeAtomicReqPtr t_drmModeAtomicAlloc(void) { return (drmModeAtomicReqPtr)calloc(1, sizeof(struct t_req)); }
void t_drmModeAtomicFree(drmModeAtomicReqPtr r) { free(r); }
int t_drmModeAtomicAddProperty(drmModeAtomicReqPtr rq, uint32_t obj, uint32_t prop, uint64_t v)
{
    struct t_req *r = (struct t_req *)rq;
    if (r->n >= 64) return -ENOMEM;
    r->p[r->n].obj = obj; r->p[r->n].prop = prop; r->p[r->n].v = v;
    return ++r->n;
}
static bool rq_get(const struct t_req *r, uint32_t obj, uint32_t prop, uint64_t *v)
{
    for (int i = 0; i < r->n; i++) if (r->p[i].obj == obj && r->p[i].prop == prop) { *v = r->p[i].v; return true; }
    return false;
}
/* the last commit's request, for the checks */
static struct { uint32_t plane, fb, mw, mh; uint64_t sx, sy, sw, sh; int64_t cx, cy; uint64_t cw, ch; uint32_t flags; } L;
int t_drmModeAtomicCommit(int fd, drmModeAtomicReqPtr rq, uint32_t flags, void *ud)
{
    const struct t_req *r = (const struct t_req *)rq;
#ifdef KZS_LIB
    if (flags & DRM_MODE_ATOMIC_ALLOW_MODESET) s_latch("modeset-commit");   /* L118: a mode set waiting in the kernel */
#endif
    S.n_commit++;
    /* PANEL-TAKE-FOREIGN-PLANES-01: a disable-only request - every property a plane's FB_ID or CRTC_ID, every value 0.
     * Oracle: Linux v7.3 drm_atomic_uapi.c / drm_atomic.c drm_atomic_plane_check - a plane with a CRTC needs an FB and
     * one with an FB needs a CRTC (EINVAL otherwise); both 0 = the plane disabled; switching a plane off on an active CRTC
     * is no modeset (no ALLOW_MODESET); all or nothing.  Applied to the plane model (PL[].bound); the target CRTC's
     * primary going off would blank our own scanout (counted: disabled_own_primary). */
    {
        bool dis = r->n > 0;
        for (int i = 0; i < r->n && dis; i++) {
            bool isplane = false;
            for (int j = 0; j < NPL; j++) isplane |= PL[j].id == r->p[i].obj;
            dis = isplane && (r->p[i].prop == PR_FB_ID || r->p[i].prop == PR_CRTC_ID) && r->p[i].v == 0;
        }
        if (dis) {
            S.n_disable++;
            if (!S.atomic) return -EINVAL;
            uint64_t v;
            for (int i = 0; i < r->n; i++)
                if (!rq_get(r, r->p[i].obj, PR_FB_ID, &v) || !rq_get(r, r->p[i].obj, PR_CRTC_ID, &v)) return -EINVAL;
            if (S.disable_errno) return -S.disable_errno;
            for (int i = 0; i < r->n; i++)
                for (int j = 0; j < NPL; j++)
                    if (PL[j].id == r->p[i].obj) {
                        if (PL[j].id == prim_of(target_crtc())) { if (T.scan_fb) S.disabled_own_primary++; T.scan_fb = 0; }
                        else PL[j].bound = 0;
                    }
            S.n_disable_ok++;
            return 0;
        }
    }
    if (T.k && (T.k->mode.hdisplay != T.ack_w || T.k->mode.vdisplay != T.ack_h)) T.early_commit++;   /* I10 */
    if (!S.atomic) return -EINVAL;                       /* drm_mode_atomic_ioctl without the client cap */
    memset(&L, 0, sizeof(L)); L.flags = flags;
    uint32_t plane = 0;
    for (int i = 0; i < r->n; i++) if (r->p[i].prop == PR_FB_ID) plane = r->p[i].obj;
    uint64_t v, fb = 0, pc = 0, blob = 0, act = 0, cc = 0;
    L.plane = plane;
    uint32_t tc = target_crtc();
    if (!plane || !rq_get(r, plane, PR_FB_ID, &fb) || !rq_get(r, plane, PR_CRTC_ID, &pc) || pc != tc) return -EINVAL;
    if (!rq_get(r, plane, PR_SRC_X, &L.sx) || !rq_get(r, plane, PR_SRC_Y, &L.sy) || !rq_get(r, plane, PR_SRC_W, &L.sw) ||
        !rq_get(r, plane, PR_SRC_H, &L.sh) || !rq_get(r, plane, PR_CRTC_X, &v)) return -EINVAL;
    L.cx = (int64_t)v;
    if (!rq_get(r, plane, PR_CRTC_Y, &v)) return -EINVAL;
    L.cy = (int64_t)v;
    if (!rq_get(r, plane, PR_CRTC_W, &L.cw) || !rq_get(r, plane, PR_CRTC_H, &L.ch)) return -EINVAL;
    if (!rq_get(r, tc, PR_MODE_ID, &blob) || blob < 500 || blob >= 516 || !S.blob_used[blob - 500]) return -EINVAL;
    if (!rq_get(r, tc, PR_ACTIVE, &act) || act != 1 || !rq_get(r, 1, PR_CRTC_ID, &cc) || cc != tc) return -EINVAL;
    const drmModeModeInfo *m = &S.blob[blob - 500];
    L.fb = (uint32_t)fb; L.mw = m->hdisplay; L.mh = m->vdisplay;
    /* the legacy flips go to crtc->primary; a plane bound to another CRTC would be taken away from it */
    for (int i = 0; i < NPL; i++) if (PL[i].id == plane && pl_crtc(i) && pl_crtc(i) != tc) S.stolen++;
    if (plane != prim_of(tc)) { S.wrong_plane++; return -EINVAL; }
    if ((m->hdisplay != S.mw || m->vdisplay != S.mh || !T.scan_fb) && !(flags & DRM_MODE_ATOMIC_ALLOW_MODESET)) {
        S.no_modeset_flag++; return -EINVAL;
    }
    uint32_t fi = (uint32_t)fb - 2000;
    if (fb < 2000 || fi >= 1024 || !S.fbw[fi]) return -ENOENT;
    if (((L.sx + L.sw) >> 16) > S.fbw[fi] || ((L.sy + L.sh) >> 16) > S.fbh[fi]) return -ENOSPC;
    if (L.cx < 0 || L.cy < 0 || L.cx + (int64_t)L.cw > m->hdisplay || L.cy + (int64_t)L.ch > m->vdisplay || !L.cw || !L.ch) {
        S.outside++; return -EINVAL;
    }
    bool scaled = (L.sw >> 16) != L.cw || (L.sh >> 16) != L.ch;
    if (scaled && S.no_scaler) return -ERANGE;
    /* drm_calc_scale: src (16.16) / dst; min 1/20 (upscale 20), max 4 << 16 (downscale 4) */
    uint64_t hs = L.sw / L.cw, vs = L.sh / L.ch;
    if (hs < 65536 / 20 || vs < 65536 / 20 || hs > (4u << 16) || vs > (4u << 16)) return -ERANGE;
    if (S.commit_errno) return -S.commit_errno;
    /* acknowledged: a blocking commit completes the flips in flight (their events still arrive) */
    for (int i = 0; i < T.nq; i++) T.q[i].stale = true;
    T.scan_fb = (uint32_t)fb; T.ack_w = m->hdisplay; T.ack_h = m->vdisplay;
    S.mw = m->hdisplay; S.mh = m->vdisplay;
    S.sx = (uint32_t)(L.sx >> 16); S.sy = (uint32_t)(L.sy >> 16); S.sw = (uint32_t)(L.sw >> 16); S.sh = (uint32_t)(L.sh >> 16);
    S.cx = (int)L.cx; S.cy = (int)L.cy; S.cw = (uint32_t)L.cw; S.ch = (uint32_t)L.ch;
    S.n_commit_ok++;
    if (foreign_on_target()) S.present_foreign++;
    return 0;
}

/* ------------------------------------------------------------------ fixture */
#define PW 2880
#define PH 1800
static int gmem = -1;               /* the guest's memfd: 3 slots of up to 3840x2400 (sparse) */
#define GSLOT (40u << 20)
static uint8_t *gpix;               /* a pixel buffer for the copy path (never read on the zero-copy path) */
static kms_t *mkp(uint32_t pw, uint32_t ph)
{
    s_reset();
    kms_t *k = mk(0, 64);           /* a copied 96x64 scanout of 64x48 */
    s_reset();
    S.n_setcrtc_fb = 0;
    t_modes[0] = mode_of((int)pw, (int)ph, true); t_nmodes = 1;
    k->allow_zc = true;
    if (gmem < 0) {
        gmem = memfd_create("kms-zc-scale-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (gmem < 0 || ftruncate(gmem, (off_t)GSLOT * 3) < 0) { perror("guest memfd"); exit(2); }
        gpix = calloc(1, (size_t)3840 * 2400 * 4);
    }
    return k;
}
static void gscan(kms_t *k, uint32_t w, uint32_t h, int slot)
{
    kms_scanout(k, gpix, w, h, w * 4, true, gmem, (uint32_t)slot * GSLOT);
}
static bool zc_scanned(void) { return T.scan_fb >= 2000; }     /* the CRTC scans an import of the guest memfd */
static bool rect_is(int x, int y, uint32_t w, uint32_t h) { return S.cx == x && S.cy == y && S.cw == w && S.ch == h; }

/* ------------------------------------------------------------------ SC: geometry */
static void sc_geometry(void)
{
    static const struct { uint32_t w, h; int x, y; uint32_t dw, dh; const char *what; } c[] = {
        { 1440, 1080, 240, 0, 2400, 1800, "4:3 (owner's 1440x1080): pillarbox" },
        { 1920, 1080, 0, 90, 2880, 1620, "16:9: letterbox" },
        { 1440, 900, 0, 0, 2880, 1800, "16:10 smaller: full panel" },
        { 3840, 2400, 0, 0, 2880, 1800, "16:10 larger: downscaled to the panel" },
        { 3840, 2160, 0, 90, 2880, 1620, "16:9 larger: downscaled, letterbox" },
        { 320, 200, 0, 0, 2880, 1800, "x9 upscale (within the DPU's 20)" },
    };
    for (size_t i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        kms_t *k = mkp(PW, PH);
        int creates = T.n_create;
        log_begin();
        gscan(k, c[i].w, c[i].h, 0);
        settle(k);
        const char *lg = log_end();
        CHECK(S.n_commit_ok == 1 && L.plane == P_PRIMARY && L.mw == PW && L.mh == PH && (L.flags & DRM_MODE_ATOMIC_ALLOW_MODESET) &&
              L.sx == 0 && L.sy == 0 && L.sw == (uint64_t)c[i].w << 16 && L.sh == (uint64_t)c[i].h << 16 &&
              rect_is(c[i].x, c[i].y, c[i].dw, c[i].dh),
              "SC-0%zu %ux%u %s: one atomic commit, primary plane %u, src %ux%u, crtc %ux%u+%d+%d (want %ux%u+%d+%d) in %ux%u",
              i + 1, c[i].w, c[i].h, c[i].what, L.plane, (unsigned)(L.sw >> 16), (unsigned)(L.sh >> 16), S.cw, S.ch, S.cx, S.cy,
              c[i].dw, c[i].dh, c[i].x, c[i].y, L.mw, L.mh);
        CHECK(kms_zero_copy(k) && zc_scanned() && T.n_create == creates && live_frame_handles() == 0 &&
              S.n_setcrtc_fb == 0 && !strstr(lg, "refused"),
              "SC-0%zu the panel scans the guest's own buffer (fb %u), no frame buffer created (+%d) or kept (%u), no SETCRTC",
              i + 1, T.scan_fb, T.n_create - creates, live_frame_handles());
        CHECK(S.blobs_live == 0 && T.early_commit == 0 && k->mode.hdisplay == PW && k->mode.vdisplay == PH,
              "SC-0%zu the mode blob is released (%d live), the sink takes the mode only after the commit (I10 %d)", i + 1,
              S.blobs_live, T.early_commit);
        done(k);
    }
}

/* SC-07: exact modes stay as they are; exact <-> scaled transitions */
static void sc_exact(void)
{
    kms_t *k = mkp(PW, PH);
    gscan(k, PW, PH, 0); settle(k);
    CHECK(S.n_commit == 0 && S.n_setcrtc_fb == 1 && kms_zero_copy(k) && zc_scanned() && !s_scaled() && rect_is(0, 0, PW, PH),
          "SC-07 an exact guest mode is SETCRTC zero-copy as before (atomic commits %d, SETCRTC %d, plane %ux%u)", S.n_commit,
          S.n_setcrtc_fb, S.cw, S.ch);
    gscan(k, 1440, 1080, 0); settle(k);
    CHECK(S.n_commit_ok == 1 && zc_scanned() && rect_is(240, 0, 2400, 1800), "SC-07 exact -> 4:3: scaled zero-copy +240+0 2400x1800 "
          "(%ux%u+%d+%d)", S.cw, S.ch, S.cx, S.cy);
    gscan(k, PW, PH, 1); settle(k);
    CHECK(S.n_setcrtc_fb == 2 && zc_scanned() && !s_scaled() && rect_is(0, 0, PW, PH) && S.bad_flip == 0,
          "SC-07 4:3 -> exact: SETCRTC puts the plane back to the whole mode (%ux%u, refused flips %d)", S.cw, S.ch, S.bad_flip);
    done(k);
}

/* SC-08: slot changes of a scaled mode are page flips; the plane keeps its rectangles */
static void sc_flips(void)
{
    kms_t *k = mkp(PW, PH);
    gscan(k, 1440, 1080, 0); settle(k);
    int commits = S.n_commit, sc = S.n_setcrtc_fb, pf = T.n_flip;
    for (int i = 1; i <= 6; i++) { gscan(k, 1440, 1080, i % 3); settle(k); }
    CHECK(S.n_commit == commits && S.n_setcrtc_fb == sc && T.n_flip - pf == 6 && S.bad_flip == 0 && zc_scanned() &&
          rect_is(240, 0, 2400, 1800), "SC-08 6 slot changes of the scaled 1440x1080: 6 page flips, no commit or SETCRTC (+%d/+%d), "
          "the plane stays 2400x1800+240+0 (%ux%u+%d+%d)", S.n_commit - commits, S.n_setcrtc_fb - sc, S.cw, S.ch, S.cx, S.cy);
    /* a guest that stays 4:3 at another size is a new commit, not a flip */
    gscan(k, 1024, 768, 0); settle(k);
    CHECK(S.n_commit_ok == 2 && rect_is(240, 0, 2400, 1800) && S.sw == 1024 && S.bad_flip == 0,
          "SC-08 1024x768 after 1440x1080: a new scaled commit (src %ux%u)", S.sw, S.sh);
    /* off and on again in the same geometry */
    kms_scanout(k, gpix, 1024, 768, 1024 * 4, false, -1, 0);
    CHECK(T.scan_fb == 0 && !kms_zero_copy(k), "SC-08 scanout off blanks the scaled scanout (fb %u)", T.scan_fb);
    gscan(k, 1024, 768, 1); settle(k);
    CHECK(S.n_commit_ok == 3 && zc_scanned() && rect_is(240, 0, 2400, 1800), "SC-08 on again: scaled (the plane bound to no CRTC "
          "-> the CRTC's own primary plane %u)", L.plane);
    done(k);
}

/* SC-09: refusals keep today's copy path, one line per refused geometry with the reason */
static void sc_refusal(int how)
{
    static const char *const name[] = { "no scaler (DPU DMA pipe, ERANGE)", "non-atomic driver (client cap refused)",
                                        "commit refused (EBUSY)" };
    kms_t *k = mkp(MW, MH);
    if (how == 0) S.no_scaler = 1; else if (how == 1) S.cap_errno = EOPNOTSUPP; else S.commit_errno = EBUSY;
    log_begin();
    scan(k, 64, 48, true, gmem, 0);                /* 64x48 in 96x64: would be 85x64 +5+0 */
    settle(k);
    const char *lg = log_end();
    int d = frame_diff(k, NULL, 0, 0, 0, 0);
    CHECK(!kms_zero_copy(k) && kmw() == MW && kmh() == MH && k->ox == 16 && k->oy == 8 && d == 0 && T.zc_live == 0,
          "SC-09%c %s: the copy path, guest centered 1:1 at +16+8 (%d px differ), no import kept (%d)", 'a' + how, name[how], d,
          T.zc_live);
    CHECK(count_of(lg, "refused") == 1 && strstr(lg, "64x48") && strstr(lg, "85x64") &&
          strstr(lg, how == 0 ? "Numerical result out of range" : how == 1 ? "Operation not supported" : "busy"),
          "SC-09%c one log line names the geometry and the reason", 'a' + how);
    log_begin();
    scan(k, 64, 48, false, -1, 0);
    scan(k, 64, 48, true, gmem, 0);                /* the same geometry again: no second line */
    settle(k);
    lg = log_end();
    CHECK(count_of(lg, "refused") == 0 && frame_diff(k, NULL, 0, 0, 0, 0) == 0, "SC-09%c the same refused geometry again: no new "
          "line, the copied frame", 'a' + how);
    S.no_scaler = 0; S.cap_errno = 0; S.commit_errno = 0;
    scan(k, 64, 48, false, -1, 0);
    scan(k, 64, 48, true, gmem, 0); settle(k);
    CHECK(kms_zero_copy(k) && zc_scanned() && rect_is(5, 0, 85, 64), "SC-09%c once the kernel accepts it, the next scanout is "
          "scaled zero-copy 85x64+5+0 (%ux%u+%d+%d)", 'a' + how, S.cw, S.ch, S.cx, S.cy);
    done(k);
}
static void sc_limits(void)
{
    kms_t *k = mkp(MW, MH);
    log_begin();
    kms_scanout(k, gpix, 480, 320, 480 * 4, true, gmem, 0);   /* 480x320 into 96x64: downscale 5 > 4 */
    settle(k);
    const char *lg = log_end();
    CHECK(!kms_zero_copy(k) && kmw() == MW && count_of(lg, "refused") == 1 && strstr(lg, "out of range"),
          "SC-10 a downscale beyond the plane's limit (5 > 4) is refused: copy path, one line");
    done(k);
}

/* ------------------------------------------------------------------ SC: cursor */
static uint32_t bil(const uint32_t *img, int w, int h, int gw, int gh, int X, int Y)   /* the glyph filter's oracle */
{
    double u = (X + 0.5) * w / gw - 0.5, v = (Y + 0.5) * h / gh - 0.5;
    u = u < 0 ? 0 : u > w - 1 ? w - 1 : u; v = v < 0 ? 0 : v > h - 1 ? h - 1 : v;
    int x0 = (int)floor(u), y0 = (int)floor(v), x1 = x0 + 1 < w ? x0 + 1 : w - 1, y1 = y0 + 1 < h ? y0 + 1 : h - 1;
    double fx = u - x0, fy = v - y0;
    uint32_t o = 0;
    for (int s = 0; s < 32; s += 8) {
        double c = ((img[y0 * w + x0] >> s) & 0xff) * (1 - fx) * (1 - fy) + ((img[y0 * w + x1] >> s) & 0xff) * fx * (1 - fy) +
                   ((img[y1 * w + x0] >> s) & 0xff) * (1 - fx) * fy + ((img[y1 * w + x1] >> s) & 0xff) * fx * fy;
        o |= (uint32_t)lround(c) << s;
    }
    return o;
}
static int glyph_bad(uint32_t bo, const uint32_t *img, int w, int h, int gw, int gh)
{
    int bad = 0;
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            uint32_t got = bo_px(bo, (uint32_t)x, (uint32_t)y), want = x < gw && y < gh ? bil(img, w, h, gw, gh, x, y) : 0;
            for (int s = 0; s < 32; s += 8) { int dv = (int)((got >> s) & 0xff) - (int)((want >> s) & 0xff); if (dv > 1 || dv < -1) { bad++; break; } }
        }
    return bad;
}
static uint32_t G[16 * 16];
static void make_G(void)                    /* a premultiplied glyph with gradients (r, g vary, half transparent rows) */
{
    for (int y = 0; y < 16; y++)
        for (int x = 0; x < 16; x++) {
            uint32_t a = y < 8 ? 255 : 128, r = (uint32_t)(x * 16) * a / 255, g = (uint32_t)(y * 16) * a / 255, b = a / 2;
            G[y * 16 + x] = a << 24 | r << 16 | g << 8 | b;
        }
}
static void sc_cursor(void)
{
    make_G();
    /* SC-11: defined on the copied scanout (1:1), then the scaled scanout starts: the glyph is rendered again at 5/3 */
    kms_t *k = mkp(PW, PH);
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);
    uint32_t bo0 = T.s2_bo;
    CHECK(T.s2_hx == 3 && T.s2_hy == 4 && bo_px(bo0, 0, 0) == G[0] && bo_px(bo0, 15, 15) == G[255] && bo_px(bo0, 16, 0) == 0,
          "SC-11 precondition: 1:1 the glyph as defined, hotspot 3,4");
    gscan(k, 1440, 1080, 0); settle(k);
    int bad = glyph_bad(T.s2_bo, G, 16, 16, 27, 27);
    CHECK(T.s2_bo != bo0 && is_cursor_bo(T.s2_bo) && bad == 0 && T.s2_hx == 5 && T.s2_hy == 7,
          "SC-11 scaled 1440x1080 -> 2400x1800: the glyph rendered again at 27x27 into the other buffer (%u, %d px off the "
          "bilinear oracle), hotspot 5,7 (%d,%d)", T.s2_bo, bad, T.s2_hx, T.s2_hy);
    CHECK(T.mx == 407 && T.my == 333, "SC-11 pointer 103,204 -> 412,340 on the panel: image top-left 407,333 (%d,%d)", T.mx, T.my);
    CHECK(T.bound_sum == bo_sum(T.bound), "SC-11 the bound cursor buffer was never rewritten while bound");
    /* SC-12: moves map through the scale, also partly off the left/top edge */
    int s2 = T.n_setcursor2;
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, -10, -4);
    CHECK(T.n_setcursor2 == s2 && T.mx == 223 && T.my == -7, "SC-12 a move is MoveCursor only: top-left -10,-4 -> 223,-7 (%d,%d)",
          T.mx, T.my);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 1437, 1076);   /* the pointer at the guest's last pixel 1440,1080 */
    CHECK(T.mx == 240 + 2400 - 5 && T.my == 1800 - 7, "SC-12 pointer at the guest's corner 1440,1080 -> 2640,1800 (top-left %d,%d)",
          T.mx, T.my);
    /* SC-13: a new glyph while scaled is rendered scaled at once; hotspot from the new define */
    uint32_t B[8 * 8];
    for (int i = 0; i < 64; i++) B[i] = 0xff00ff00u;
    kms_cursor(k, B, 8, 8, 0, 0, true, true, 100, 200);
    CHECK(T.s2_hx == 0 && T.s2_hy == 0 && bo_px(T.s2_bo, 12, 12) == 0xff00ff00u && bo_px(T.s2_bo, 13, 0) == 0 &&
          bo_px(T.s2_bo, 0, 13) == 0 && T.mx == 240 + 167 && T.my == 333,
          "SC-13 an 8x8 glyph defined while scaled: 13x13 (13.33), hotspot 0,0, top-left 100,200 -> %d,%d (want 407,333)", T.mx, T.my);
    /* SC-14: back to an exact mode: the glyph 1:1 again, positions 1:1 */
    gscan(k, PW, PH, 1); settle(k);
    CHECK(bo_px(T.s2_bo, 7, 7) == 0xff00ff00u && bo_px(T.s2_bo, 8, 0) == 0 && bo_px(T.s2_bo, 0, 8) == 0 && T.mx == 100 && T.my == 200 &&
          T.bound_sum == bo_sum(T.bound), "SC-14 exact again: the glyph 8x8 1:1, top-left 100,200 (%d,%d)", T.mx, T.my);
    done(k);
    /* SC-15: an exact zero-copy mode leaves the cursor exactly as before (no rescale, 1:1 position) */
    k = mkp(PW, PH);
    gscan(k, PW, PH, 0); settle(k);
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);
    bad = 0;
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) bad += bo_px(T.s2_bo, x, y) != (x < 16 && y < 16 ? G[y * 16 + x] : 0);
    CHECK(bad == 0 && T.s2_hx == 3 && T.s2_hy == 4 && T.mx == 100 && T.my == 200, "SC-15 exact zero-copy: the glyph as defined "
          "(%d wrong), hotspot 3,4, top-left 100,200 (%d,%d)", bad, T.mx, T.my);
    done(k);
}

/* ------------------------------------------------------------------ R2 (QMAC ruling 20261205T133721Z) */
/* item 1: only the target CRTC's own primary association is admitted.  The CRTC is made unbound by an exact zero-copy
 * scanout turned off (SETCRTC 0), so no association was ever seen bound by the sink. */
static kms_t *mk_unbound(uint32_t crtc, uint32_t index)
{
    kms_t *k = mkp(MW, MH);
    t_modes[1] = mode_of(48, 32, false); t_nmodes = 2;
    k->crtc_id = crtc; k->crtc_index = index;
    scan(k, 48, 32, true, gmem, 0); settle(k);           /* exact: SETCRTC */
    scan(k, 48, 32, false, -1, 0);                       /* off: SETCRTC 0, the CRTC's primary unbound */
    return k;
}
static void sc_primary(void)
{
    /* SC-16: a second CRTC with its own dedicated primary (possible_crtcs = its bit only), the first CRTC lit */
    s_reset();
    kms_t *k = mk_unbound(CRTC2, 1);
    PL[0].possible = 1; PL[0].bound = CRTC; PL[1].possible = 2; PL[1].bound = 0;
    log_begin();
    scan(k, 64, 48, true, gmem, 0); settle(k);
    const char *lg = log_end();
    CHECK(kms_zero_copy(k) && zc_scanned() && L.plane == P_PRIMARY2 && rect_is(5, 0, 85, 64) && !S.wrong_plane && !S.stolen &&
          !strstr(lg, "refused"), "SC-16 CRTC 39 (index 1), unbound, with its dedicated primary 56: scaled on plane %u (wrong %d, "
          "taken from another CRTC %d)", L.plane, S.wrong_plane, S.stolen);
    done(k);
    /* SC-17: a compatible primary bound to another CRTC listed first: never taken; the one compatible unbound primary is */
    s_reset();
    k = mk_unbound(CRTC, 0);
    PL[0].id = P_PRIMARY2; PL[0].bound = CRTC2; PL[1].id = P_PRIMARY; PL[1].bound = 0;   /* order 56 (bound to 39), 50 */
    scan(k, 64, 48, true, gmem, 0); settle(k);
    CHECK(kms_zero_copy(k) && L.plane == P_PRIMARY && !S.stolen && !S.wrong_plane && rect_is(5, 0, 85, 64),
          "SC-17 plane 56 bound to CRTC 39 is listed first: not taken (taken %d); the unbound primary 50 scans scaled", S.stolen);
    done(k);
    /* SC-18: two compatible unbound primaries and no association ever seen: not identifiable, the centered copy */
    s_reset();
    k = mk_unbound(CRTC, 0);
    NPL = 5; PL[4].id = 58; PL[4].type = DRM_PLANE_TYPE_PRIMARY; PL[4].possible = 3; PL[4].bound = 0;
    log_begin();
    scan(k, 64, 48, true, gmem, 0); settle(k);
    lg = log_end();
    CHECK(!kms_zero_copy(k) && S.n_commit == 0 && k->ox == 16 && k->oy == 8 && frame_diff(k, NULL, 0, 0, 0, 0) == 0 &&
          count_of(lg, "not identifiable") == 1, "SC-18 primaries 50 and 58 both unbound, none seen bound: no commit (%d), the "
          "centered copy, one line", S.n_commit);
    done(k);
    /* SC-19: the same ambiguity after the association was seen (bound while the CRTC scanned): the remembered plane */
    s_reset();
    k = mkp(MW, MH);                                     /* the copied scanout: 50 bound to CRTC 37 */
    NPL = 5; PL[4].id = 58; PL[4].type = DRM_PLANE_TYPE_PRIMARY; PL[4].possible = 3; PL[4].bound = 0;
    scan(k, 64, 48, true, gmem, 0); settle(k);
    scan(k, 64, 48, false, -1, 0);                       /* zero-copy off: SETCRTC 0, 50 unbound */
    scan(k, 64, 48, true, gmem, 0); settle(k);
    CHECK(kms_zero_copy(k) && S.n_commit_ok == 2 && L.plane == P_PRIMARY && rect_is(5, 0, 85, 64),
          "SC-19 50 seen bound to CRTC 37 before: after off it is taken again although 58 is unbound too (plane %u)", L.plane);
    done(k);
}

/* item 2: a refused scaled transition ends in the copy path, never in an endless retry with the fetch gate shut */
static int ready_calls;
static uint32_t ready_scan_fb;                           /* the kernel's scanned fb when the host's gate was opened */
static void count_ready(void *ctx) { ready_calls++; ready_scan_fb = T.scan_fb; }
#ifdef ZC_PARK_RETRY_MS                                  /* a sink with the parked state (R3); older ones have none */
#define SINK_PARK(k) ((k)->zc_park)
static void fire_park(kms_t *k)                          /* the parked exits' retry timer firing */
{
    if (!k->zc_park) return;
    g_source_remove(k->zc_park);
    zc_park_cb(k);
}
#else
#define SINK_PARK(k) 0u
static void fire_park(kms_t *k) { (void)k; }
#endif
static void fire_retry(kms_t *k)                         /* the 16 ms retry timer firing (no main loop: no DRM fd polling) */
{
    if (!k->zc_retry) return;
    g_source_remove(k->zc_retry);
    zc_retry_cb(k);
}
static void fire_idle(kms_t *k) { if (k->zc_ready_idle) { g_source_remove(k->zc_ready_idle); zc_ready_cb(k); } }
static kms_t *mk_scaled(void)
{
    kms_t *k = mkp(MW, MH);
    kms_set_fetch_ready(k, count_ready, NULL);
    scan(k, 64, 48, true, gmem, 0); settle(k); fire_idle(k);
    return k;
}
/* exits: 0 the copied mode set acknowledged (SC-20); 1 it is refused, the CRTC off acknowledged (SC-21); 2 both refused:
 * parked (SC-28, QMAC R2 item 1).  The host's fetch gate may open only once no import is on screen (ready_scan_fb). */
static void sc_terminal(int exits)
{
    static const char *const id[] = { "SC-20", "SC-21", "SC-28" };
    kms_t *k = mk_scaled();
    uint32_t old = T.scan_fb, oldh = old >= 2000 && old - 2000 < 1024 ? old - 2000 : 0;
    CHECK(kms_zero_copy(k) && rect_is(5, 0, 85, 64), "%s precondition: scaled zero-copy", id[exits]);
    T.flip_errno = EINVAL; S.commit_errno = EINVAL;      /* every flip and every scaled re-commit refused */
    if (exits >= 1) T.crtc_errno = EINVAL;               /* the copied mode set refused */
    if (exits >= 2) T.crtc_off_errno = EINVAL;           /* the CRTC off refused */
    fill_src(0x5a5a5a);                                  /* the wanted frame */
    int ready0 = ready_calls;
    ready_scan_fb = 0xffffffffu;
    log_begin();
    scan(k, 64, 48, true, gmem, GSLOT);                  /* slot 1: refused flip 1 */
    int fires = 0;
    while (k->zc_retry && fires < 200) { fire_retry(k); fires++; }
    fire_idle(k);
    const char *lg = log_end();
    CHECK(count_of(lg, "cannot be presented") == 1, "%s one line names the transition", id[exits]);
    if (exits < 2) {
        T.flip_errno = 0; S.commit_errno = 0;
        CHECK(k->zc_retry == 0 && SINK_PARK(k) == 0 && k->zc_want == 0 && fires <= 3 && ready_calls > ready0 && ready_scan_fb < 2000,
              "%s the refused scaled scanout ends after %d retries: no timer, nothing wanted, the host's fetch gate opened (%d) "
              "with no import on screen (fb %u)", id[exits], fires, ready_calls - ready0, ready_scan_fb);
    }
    if (exits == 0) {
        settle(k);
        CHECK(!kms_zero_copy(k) && kmw() == MW && k->ox == 16 && k->oy == 8 && frame_diff(k, NULL, 0, 0, 0, 0) == 0 && T.zc_live == 0,
              "SC-20 the copy path shows the wanted frame centered 1:1 (%d differ); the imports released after its SETCRTC (%d)",
              frame_diff(k, NULL, 0, 0, 0, 0), T.zc_live);
        scan(k, 64, 48, false, -1, 0);
        scan(k, 64, 48, true, gmem, 0); settle(k);       /* the next mode change */
        CHECK(kms_zero_copy(k) && zc_scanned() && rect_is(5, 0, 85, 64), "SC-20 the next scanout is scaled zero-copy again");
    } else if (exits == 1) {
        CHECK(T.scan_fb == 0 && T.zc_live == 0 && !kms_zero_copy(k) && count_of(lg, "CRTC off, screen blanked") == 1,
              "SC-21 the copied mode set refused: the CRTC off acknowledged first (fb %u), then the imports released (%d), one line",
              T.scan_fb, T.zc_live);
        fill_src(0x3c3c3c);
        kms_update(k, (const uint8_t *)src, 64 * 4, 0, 0, 64, 48);   /* the host's next frame, still refused */
        CHECK(T.scan_fb == 0 && !kms_zero_copy(k), "SC-21 the next frame while the copied mode set is still refused: dark");
        T.crtc_errno = 0;
        kms_update(k, (const uint8_t *)src, 64 * 4, 0, 0, 64, 48);   /* the next one */
        settle(k);
        CHECK(kmw() == MW && k->ox == 16 && k->oy == 8 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
              "SC-21 the next frame sets the copied mode: shown centered 1:1 (%d differ)", frame_diff(k, NULL, 0, 0, 0, 0));
    } else {
        CHECK(k->zc_retry == 0 && SINK_PARK(k) != 0 && k->zc_want == 2 && ready_calls == ready0 && fires <= 3,
              "SC-28 both display exits refused: no flip retry, the exits' retry armed, the wanted slot latched, the host's "
              "fetch gate shut (%d opens)", ready_calls - ready0);
        CHECK(T.scan_fb == old && oldh && T.zc_handle[oldh] && kms_zero_copy(k) && count_of(lg, "both refused") == 1,
              "SC-28 the scanned import stays on screen and imported (fb %u), one line", T.scan_fb);
        log_begin();
        fire_park(k);                                    /* still refused */
        lg = log_end();
        CHECK(SINK_PARK(k) != 0 && ready_calls == ready0 && T.scan_fb == old && !strstr(lg, "both refused") &&
              !strstr(lg, "cannot be presented"), "SC-28 a retry still refused: parked, gate shut, no new line");
        T.flip_errno = 0; S.commit_errno = 0; T.crtc_errno = 0; T.crtc_off_errno = 0;
        fire_park(k);                                    /* the copied mode set is acknowledged now */
        settle(k);
        CHECK(!kms_zero_copy(k) && T.zc_live == 0 && SINK_PARK(k) == 0 && ready_calls == ready0 + 1 && ready_scan_fb < 2000 &&
              kmw() == MW && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
              "SC-28 the next retry is acknowledged: the wanted frame centered 1:1 (%d differ), the imports released, then the "
              "gate opened once (fb %u)", frame_diff(k, NULL, 0, 0, 0, 0), ready_scan_fb);
    }
    T.crtc_errno = 0; T.crtc_off_errno = 0;
    done(k);
}

/* SC-29 (QMAC R2 item 1): an idle fetch_ready queued by a scanout that ended with nothing in flight must not release a
 * newer flip's wait: the callback looks at the live state */
static void sc_stale_ready(void)
{
    kms_t *k = mkp(MW, MH);
    kms_set_fetch_ready(k, count_ready, NULL);
    scan(k, 64, 48, true, gmem, 0); settle(k);           /* the scaled mode set: nothing in flight, the idle is queued */
    bool queued = k->zc_ready_idle != 0;
    int ready0 = ready_calls;
    scan(k, 64, 48, true, gmem, GSLOT);                  /* the host's newer flip, before the idle ran */
    fire_idle(k);
    CHECK(queued && k->zc_pend && ready_calls == ready0,
          "SC-29 the queued callback with a newer flip in flight: the host's wait is not released (%d)", ready_calls - ready0);
    settle(k);
    CHECK(ready_calls == ready0 + 1 && !k->zc_pend && zc_scanned(),
          "SC-29 the newer flip's completion releases it (%d)", ready_calls - ready0);
    done(k);
}
static void sc_transient(void)
{
    kms_t *k = mk_scaled();
    T.flip_errno = EBUSY;
    scan(k, 64, 48, true, gmem, GSLOT);
    uint32_t old = T.scan_fb;
    T.flip_errno = 0;
    fire_retry(k); settle(k);
    CHECK(kms_zero_copy(k) && T.scan_fb != old && zc_scanned() && rect_is(5, 0, 85, 64) && k->zc_retry == 0,
          "SC-22 a transient refusal (EBUSY once) is retried and the slot flips in, still scaled");
    /* EBUSY for ever: the retry is finite */
    T.flip_errno = EBUSY;
    int pf = T.n_flip, fires = 0;
    scan(k, 64, 48, true, gmem, 2 * GSLOT);
    while (k->zc_retry && fires < 200) { fire_retry(k); fires++; }
    T.flip_errno = 0;
    settle(k);
    CHECK(!kms_zero_copy(k) && k->zc_retry == 0 && fires < 100 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "SC-22 EBUSY without end: after %d refused flips the copy path (centered frame), no timer left", T.n_flip - pf);
    done(k);
}

/* L124 D-KX-REFUSED-FLIP-RETRY-RATE (FIX_CANDIDATE in /srv/project/_l124_products/kx-refused-flip-retry-rate/).
 * Oracle (not kms-sink.c): Linux v7.0 drivers/gpu/drm/drm_plane.c drm_mode_page_flip_ioctl - EBUSY is the "not now"
 * answer (drm_atomic_helper.c stall_checks: a nonblocking commit behind an uncompleted one); a refusal other than EBUSY
 * may be a check of the request against the current state, or transient (R2, QMAC 20261208T150215Z finding 3: ENOMEM
 * allocating the flip's event or the atomic state).  SETCRTC is a blocking commit.  mutter retries EBUSY after one
 * refresh period and, on EINVAL, makes one mode-set fallback and no timed retry of it; Xorg modesetting and wlroots
 * retry no refused modeset on a timer.  The owner's choice (not a kernel property): from the third refusal other than
 * EBUSY of the wanted slot whose escalation is refused too, the retry is the slow safety one (ZC_PARK_RETRY_MS, the
 * scaled exits' accepted park) - a transient refusal is then retried up to one nominal interval later.  The ready time
 * of the retry's GLib source is observed; a nominal timer, no wall-clock measurement. */
static long retry_due_ms(kms_t *k)
{
    if (!k->zc_retry || k->zc_retry == G_MAXUINT) return -1;
    GSource *s = g_main_context_find_source_by_id(NULL, k->zc_retry);
    if (!s) return -1;
    return (long)((g_source_get_ready_time(s) - g_get_monotonic_time()) / 1000);
}
static kms_t *mk_exact_zc(void)
{
    kms_t *k = mkp(PW, PH);
    kms_set_fetch_ready(k, count_ready, NULL);
    gscan(k, PW, PH, 0); settle(k); fire_idle(k);
    return k;
}
static void sc_refused_rate(void)
{
    kms_t *k = mk_exact_zc();
    const uint32_t old = T.scan_fb, oldh = old >= 2000 && old - 2000 < 1024 ? old - 2000 : 0;
    CHECK(kms_zero_copy(k) && zc_scanned() && !s_scaled(), "SC-31 precondition: exact-mode zero-copy (fb %u)", old);
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;      /* every flip and the escalation's SETCRTC refused */
    const int ready0 = ready_calls;
    log_begin();
    gscan(k, PW, PH, 1);                               /* the next slot: refused flip 1 */
    const long d1 = retry_due_ms(k);
    fire_retry(k);                                     /* refused flip 2 */
    const long d2 = retry_due_ms(k);
    fire_retry(k);                                     /* refused flip 3: the escalation, refused */
    const long d3 = retry_due_ms(k);
    const char *lg = log_end();
    const int esc3 = count_of(lg, "zero-copy: drmModeSetCrtc:"), said3 = count_of(lg, "retried every");
    CHECK(d1 >= 0 && d1 <= 16 && d2 >= 0 && d2 <= 16, "SC-31 the first two refused flips are retried at the flip rate "
          "(%ld, %ld ms ahead)", d1, d2);
    CHECK(esc3 == 1 && d3 > 500 && d3 <= 1000 && said3 == 1, "SC-31 the escalation's SETCRTC refused too (%d attempt): the "
          "retry is the slow one, %ld ms ahead (expected about %d, not the 16 ms flip rate), said once (%d)", esc3, d3, 1000,
          said3);
    CHECK(T.scan_fb == old && oldh && T.zc_handle[oldh] && k->zc_want == 2 && ready_calls == ready0,
          "SC-31 meanwhile the old frame stays scanned and imported (fb %u), the slot latched (%u), the gate shut (%d)",
          T.scan_fb, k->zc_want, ready_calls - ready0);
    log_begin();
    fire_retry(k);                                     /* still refused */
    const long d4 = retry_due_ms(k);
    lg = log_end();
    const int esc4 = count_of(lg, "zero-copy: drmModeSetCrtc:"), said4 = count_of(lg, "retried every");
    CHECK(esc4 == 1 && d4 > 500 && said4 == 0 && T.scan_fb == old, "SC-31 the slow retry, still refused: one SETCRTC "
          "attempt (%d), again %ld ms ahead, no new line (%d), the old frame scanned", esc4, d4, said4);
    kms_hold(k); kms_unhold(k);                        /* a panel transition held the sink meanwhile */
    const long d5 = retry_due_ms(k);
    CHECK(d5 > 500, "SC-31d a hold and unhold meanwhile keep the slow retry (%ld ms ahead)", d5);
    T.flip_errno = 0; T.crtc_errno = 0;                /* the refusal ends */
    fire_retry(k); settle(k); fire_idle(k);
    CHECK(zc_scanned() && T.scan_fb != old && T.scan_fb != 0 && k->zc_want == 0 && ready_calls > ready0,
          "SC-31b once it is no longer refused the slow retry shows the wanted slot (fb %u -> %u), no dark frame; the gate "
          "opened (%d)", old, T.scan_fb, ready_calls - ready0);
    done(k);

    /* SC-31c: while slowed, a new scanout (a state change) is tried at once, not at the timer */
    k = mk_exact_zc();
    const uint32_t old_c = T.scan_fb;
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    gscan(k, PW, PH, 1);
    fire_retry(k); fire_retry(k);
    const long dc = retry_due_ms(k);
    T.flip_errno = 0; T.crtc_errno = 0;
    gscan(k, PW, PH, 2);                               /* the producer's next slot */
    settle(k);
    CHECK(dc > 500 && zc_scanned() && T.scan_fb != old_c && k->zc_want == 0,
          "SC-31c slowed (%ld ms ahead), a new scanout is flipped in at once (fb %u -> %u)", dc, old_c, T.scan_fb);
    done(k);
}
/* SC-32 control: EBUSY is "not now" - it keeps the flip-rate retry and never escalates (mutter: one refresh period) */
static void sc_busy_rate(void)
{
    kms_t *k = mk_exact_zc();
    const uint32_t old = T.scan_fb;
    T.flip_errno = EBUSY;
    log_begin();
    gscan(k, PW, PH, 1);
    long dmax = retry_due_ms(k);
    for (int i = 0; i < 10; i++) {
        fire_retry(k);
        long d = retry_due_ms(k);
        if (d < 0) d = 9999;                           /* no retry armed: not the flip rate either */
        if (d > dmax) dmax = d;
    }
    const char *lg = log_end();
    CHECK(dmax >= 0 && dmax <= 16 && count_of(lg, "zero-copy: drmModeSetCrtc:") == 0 && !strstr(lg, "retried every") &&
          T.scan_fb == old, "SC-32 control: EBUSY 11 times: retried at the flip rate (at most %ld ms ahead), no escalation, "
          "the old frame scanned", dmax);
    T.flip_errno = 0;
    fire_retry(k); settle(k);
    CHECK(zc_scanned() && T.scan_fb != old, "SC-32 the EBUSY passes: the slot flips in (fb %u)", T.scan_fb);
    done(k);
}

/* R2 (QMAC 20261208T150215Z finding 1): the armed retry follows the interval the current result wants - a pending slow
 * or fast source does not outlive a change of it, also across a hold (the owner's thread) - and no retry outlives the
 * wanted slot shown or in flight.  slow_zc: the SC-31 state (three refused flips of slot 1, the escalation refused). */
static kms_t *slow_zc(uint32_t *old)
{
    kms_t *k = mk_exact_zc();
    *old = T.scan_fb;
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    gscan(k, PW, PH, 1);
    fire_retry(k); fire_retry(k);
    return k;
}
static void sc_retry_transitions(void)
{
    /* SC-33 slow -> a new scanout whose flip is EBUSY: the flip rate, then recovery */
    uint32_t old = 0;
    kms_t *k = slow_zc(&old);
    const long ds = retry_due_ms(k);
    const int ready0 = ready_calls;
    T.flip_errno = EBUSY; T.crtc_errno = 0;
    gscan(k, PW, PH, 2);
    const long d1 = retry_due_ms(k);
    CHECK(ds > 500 && d1 >= 0 && d1 <= 16 && k->zc_retry_ms == 16 && k->zc_want == 3 && T.scan_fb == old &&
          ready_calls == ready0, "SC-33 slowed (%ld ms ahead), a new scanout's flip EBUSY: retried at the flip rate (%ld ms "
          "ahead, interval %u), slot 2 latched (%d), the old frame scanned, the gate shut", ds, d1, k->zc_retry_ms,
          k->zc_want);
    T.flip_errno = 0;
    fire_retry(k); settle(k); fire_idle(k);
    CHECK(zc_scanned() && T.scan_fb != old && k->zc_want == 0 && k->zc_retry == 0 && ready_calls > ready0,
          "SC-33 the EBUSY passes: slot 2 flips in (fb %u -> %u), no retry left (%u), the gate opened (%d)", old, T.scan_fb,
          k->zc_retry, ready_calls - ready0);
    done(k);

    /* SC-34 slow -> a new scanout flipped at once: the slow retry dropped; after its event a later EBUSY: the flip rate */
    k = slow_zc(&old);
    T.flip_errno = 0; T.crtc_errno = 0;
    gscan(k, PW, PH, 2);
    const unsigned left = k->zc_retry;
    settle(k); fire_idle(k);
    const uint32_t mid = T.scan_fb;
    T.flip_errno = EBUSY;
    gscan(k, PW, PH, 1);                               /* slot 1 again (no longer scanned; the guest memfd has 3) */
    const long d2 = retry_due_ms(k);
    CHECK(left == 0 && mid != old && d2 >= 0 && d2 <= 16 && k->zc_retry_ms == 16 && k->zc_want == 2,
          "SC-34 slowed, a new scanout flipped at once: no retry left (%u); after its event a new scanout's EBUSY is "
          "retried at the flip rate (%ld ms ahead, interval %u)", left, d2, k->zc_retry_ms);
    T.flip_errno = 0;
    fire_retry(k); settle(k);
    CHECK(zc_scanned() && T.scan_fb != mid && k->zc_want == 0 && k->zc_retry == 0, "SC-34 then slot 1 flips in (fb %u -> "
          "%u)", mid, T.scan_fb);
    done(k);

    /* SC-35 fast -> a refused escalation reached by an immediate attempt (the same slot scanned out again): slow */
    k = mk_exact_zc();
    old = T.scan_fb;
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    gscan(k, PW, PH, 1);
    fire_retry(k);                                     /* refusal 2: the fast retry armed */
    const long df = retry_due_ms(k);
    log_begin();
    gscan(k, PW, PH, 1);                               /* refusal 3 at once, its escalation refused */
    const long d3 = retry_due_ms(k);
    const char *lg = log_end();
    CHECK(df >= 0 && df <= 16 && d3 > 500 && k->zc_retry_ms == 1000 && count_of(lg, "retried every") == 1 &&
          T.scan_fb == old, "SC-35 a fast retry pending (%ld ms ahead), the third refusal reached at once with its "
          "escalation refused: the slow retry replaces it (%ld ms ahead, interval %u), said once", df, d3, k->zc_retry_ms);
    T.flip_errno = 0; T.crtc_errno = 0;
    fire_retry(k); settle(k);
    CHECK(zc_scanned() && T.scan_fb != old && k->zc_want == 0 && k->zc_retry == 0, "SC-35 then it passes (fb %u)",
          T.scan_fb);
    done(k);

    /* SC-36 held: the interval wanted while held is the one kms_unhold arms (slow -> EBUSY; fast -> refused escalation) */
    k = slow_zc(&old);
    kms_hold(k);
    T.flip_errno = EBUSY; T.crtc_errno = 0;
    gscan(k, PW, PH, 2);                               /* on the transition's thread (the sink held) */
    const unsigned held_ms = k->zc_retry_ms, held_src = k->zc_retry;
    kms_unhold(k);
    const long d4 = retry_due_ms(k);
    CHECK(held_src == G_MAXUINT && held_ms == 16 && d4 >= 0 && d4 <= 16, "SC-36 slowed, then while held a new scanout's "
          "EBUSY: held at %u ms (source %s), armed at unhold %ld ms ahead", held_ms, held_src == G_MAXUINT ? "held" : "?",
          d4);
    T.flip_errno = 0;
    fire_retry(k); settle(k);
    CHECK(T.scan_fb != old && k->zc_want == 0 && k->zc_retry == 0, "SC-36 then slot 2 flips in (fb %u)", T.scan_fb);
    done(k);
    k = mk_exact_zc();
    old = T.scan_fb;
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    gscan(k, PW, PH, 1);
    fire_retry(k);                                     /* a fast retry pending */
    kms_hold(k);
    gscan(k, PW, PH, 1);                               /* while held: refusal 3, its escalation refused */
    const unsigned held2 = k->zc_retry_ms;
    kms_unhold(k);
    const long d5 = retry_due_ms(k);
    CHECK(held2 == 1000 && d5 > 500, "SC-36 fast, then while held the escalation refused: held at %u ms, armed at unhold "
          "%ld ms ahead", held2, d5);
    T.flip_errno = 0; T.crtc_errno = 0;
    fire_retry(k); settle(k);
    CHECK(T.scan_fb != old && k->zc_want == 0, "SC-36 then it passes (fb %u)", T.scan_fb);
    done(k);
}
/* R2 (QMAC 20261208T150215Z finding 2): EBUSY is not counted toward the slow retry: the first two refusals other than
 * EBUSY of the wanted slot stay at the flip rate (16 / 16 / 1000 ms on the first three), its one notice comes at the
 * third, also after more than three EBUSYs; another wanted slot counts afresh; then it passes */
static void mixed_case(int busy, const char *tag)
{
    kms_t *k = mk_exact_zc();
    const uint32_t old = T.scan_fb;
    T.flip_errno = EBUSY;
    gscan(k, PW, PH, 1);
    for (int i = 1; i < busy; i++) fire_retry(k);
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    long d[3]; int said[3];
    for (int i = 0; i < 3; i++) {
        log_begin();
        fire_retry(k);
        d[i] = retry_due_ms(k);
        said[i] = count_of(log_end(), "retried every");
    }
    CHECK(d[0] >= 0 && d[0] <= 16 && d[1] >= 0 && d[1] <= 16 && d[2] > 500 && said[0] == 0 && said[1] == 0 &&
          said[2] == 1 && T.scan_fb == old, "SC-37%s %d EBUSY, then refusals other than EBUSY with the escalation refused: "
          "%ld / %ld / %ld ms ahead (want 16 / 16 / 1000), the notice at the third only (%d %d %d)", tag, busy, d[0], d[1],
          d[2], said[0], said[1], said[2]);
    T.flip_errno = 0; T.crtc_errno = 0;
    fire_retry(k); settle(k);
    CHECK(zc_scanned() && T.scan_fb != old && k->zc_want == 0 && k->zc_retry == 0, "SC-37%s then it passes (fb %u)", tag,
          T.scan_fb);
    done(k);
}
static void sc_mixed_refusals(void)
{
    mixed_case(2, "a");
    mixed_case(5, "b");                                /* the total refusal count already above three */
    /* SC-37c another wanted slot: two refusals of slot 1, then slot 2: it counts afresh (16 / 16 / 1000) */
    kms_t *k = mk_exact_zc();
    const uint32_t old = T.scan_fb;
    T.flip_errno = EINVAL; T.crtc_errno = EINVAL;
    gscan(k, PW, PH, 1);
    fire_retry(k);
    long d[3]; int said = 0;
    for (int i = 0; i < 3; i++) {
        log_begin();
        if (i == 0) gscan(k, PW, PH, 2); else fire_retry(k);
        d[i] = retry_due_ms(k);
        said += count_of(log_end(), "retried every");
    }
    CHECK(d[0] >= 0 && d[0] <= 16 && d[1] >= 0 && d[1] <= 16 && d[2] > 500 && said == 1 && k->zc_want == 3,
          "SC-37c two refusals of slot 1, then slot 2 wanted: %ld / %ld / %ld ms ahead (want 16 / 16 / 1000), one notice "
          "(%d)", d[0], d[1], d[2], said);
    T.flip_errno = 0; T.crtc_errno = 0;
    fire_retry(k); settle(k);
    CHECK(zc_scanned() && T.scan_fb != old && k->zc_want == 0, "SC-37c then slot 2 passes (fb %u)", T.scan_fb);
    done(k);
}

/* item 3: the scaled glyph always fits the cursor plane whole, with its hotspot */
static uint32_t H17[17 * 17], W168[16 * 8];
static void sc_cursor_fit(void)
{
    make_G();
    for (int i = 0; i < 17 * 17; i++) H17[i] = 0xff000000u | (uint32_t)(i * 2654435761u >> 8 & 0xffffff);
    for (int i = 0; i < 16 * 8; i++) W168[i] = 0xff000000u | (uint32_t)(i * 40503u & 0xffffff);
    /* SC-23: x4 (720x450 -> 2880x1800): a 16x16 glyph is 64x64, exactly the plane: drawn whole at x4, hotspot 12,16 */
    kms_t *k = mkp(PW, PH);
    gscan(k, 720, 450, 0); settle(k);
    log_begin();
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);
    const char *lg = log_end();
    int bad = glyph_bad(T.s2_bo, G, 16, 16, 64, 64);
    CHECK(rect_is(0, 0, PW, PH) && bad == 0 && T.s2_hx == 12 && T.s2_hy == 16 && T.mx == 412 - 12 && T.my == 816 - 16 &&
          !strstr(lg, "fits") && !strstr(lg, "clipped"), "SC-23 x4: 16x16 -> 64x64 = the plane (%d off), hotspot 12,16, pointer "
          "103,204 -> 412,816 (top-left %d,%d)", bad, T.mx, T.my);
    /* SC-24: x4, a 17x17 glyph would be 68x68: drawn at 64/17, whole, hotspot inside */
    log_begin();
    kms_cursor(k, H17, 17, 17, 3, 4, true, true, 100, 200);
    lg = log_end();
    bad = glyph_bad(T.s2_bo, H17, 17, 17, 64, 64);
    CHECK(bad == 0 && T.s2_hx == 11 && T.s2_hy == 15 && T.mx == 412 - 11 && T.my == 816 - 15 && count_of(lg, "largest scale") == 1 &&
          !strstr(lg, "clipped"), "SC-24 x4: 17x17 would be 68x68 > 64: drawn 64x64 (%d off), hotspot 3,4 -> 11,15 (%d,%d), the "
          "pointer still at 412,816 (top-left %d,%d), one line", bad, T.s2_hx, T.s2_hy, T.mx, T.my);
    kms_cursor(k, H17, 17, 17, 3, 4, true, true, 100, 200);   /* the same image again: no second line */
    done(k);
    /* SC-25: x9 (320x200): 16x16 would be 144x144: x4 (64x64), hotspot 12,16; 16x8 -> 64x32 */
    k = mkp(PW, PH);
    gscan(k, 320, 200, 0); settle(k);
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 100);
    bad = glyph_bad(T.s2_bo, G, 16, 16, 64, 64);
    CHECK(bad == 0 && T.s2_hx == 12 && T.s2_hy == 16 && T.mx == 927 - 12 && T.my == 936 - 16,
          "SC-25 x9: 16x16 drawn 64x64 (%d off), hotspot 12,16, pointer 103,104 -> 927,936 (top-left %d,%d)", bad, T.mx, T.my);
    kms_cursor(k, W168, 16, 8, 3, 4, true, true, 100, 100);
    bad = glyph_bad(T.s2_bo, W168, 16, 8, 64, 32);
    CHECK(bad == 0 && T.s2_hx == 12 && T.s2_hy == 16, "SC-25 x9: 16x8 would be 144x72: drawn 64x32 (%d off), hotspot 12,16", bad);
    done(k);
    /* SC-26: the alternate buffer cannot be had at a scale change: the last glyph stays and is re-armed with its own
     * hotspot; the new scale follows at the next event without a new image */
    k = mkp(PW, PH);
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);      /* 1:1 on the copied scanout */
    uint32_t bo0 = T.s2_bo;
    T.cursor_create_errno = ENOMEM;
    log_begin();
    gscan(k, 1440, 1080, 0); settle(k);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 100, 200);  /* a move while it still fails */
    lg = log_end();
    CHECK(T.bound == bo0 && T.s2_bo == bo0 && T.s2_hx == 3 && T.s2_hy == 4 && T.mx == 412 - 3 && T.my == 340 - 4 &&
          T.bound_sum == bo_sum(T.bound) && count_of(lg, "the last image stays") == 1 && count_of(lg, "cursor: create") == 1,
          "SC-26 no buffer for the x5/3 glyph: the 1:1 glyph stays bound (%u), hotspot 3,4, its pointer at 412,340 (top-left "
          "%d,%d); one line each", T.bound, T.mx, T.my);
    T.cursor_create_errno = 0;
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 100, 200);  /* the next event, no DEFINE */
    bad = glyph_bad(T.s2_bo, G, 16, 16, 27, 27);
    CHECK(T.s2_bo != bo0 && is_cursor_bo(T.s2_bo) && bad == 0 && T.s2_hx == 5 && T.s2_hy == 7 && T.mx == 407 && T.my == 333,
          "SC-26 the next move re-renders at x5/3: 27x27 (%d off), hotspot 5,7, top-left 407,333 (%d,%d)", bad, T.mx, T.my);

    /* SC-27: fitting a 128x64 glyph to 64x32 keeps its bottom-right pixel as the pointer anchor. */
    static uint32_t edge_glyph[128 * 64];
    for (size_t i = 0; i < G_N_ELEMENTS(edge_glyph); i++)
        edge_glyph[i] = 0xff000000u | ((uint32_t)i * 40503u & 0x00ffffffu);
    kms_cursor(k, edge_glyph, 128, 64, 127, 63, true, true, 100, 100);
    bad = glyph_bad(T.s2_bo, edge_glyph, 128, 64, 64, 32);
    CHECK(bad == 0 && T.s2_hx == 63 && T.s2_hy == 31 && T.mx + T.s2_hx == 618 && T.my + T.s2_hy == 272,
          "SC-27 fitted edge hotspot at 63,31 anchors the pointer at 618,272 (glyph %d off, hotspot %d,%d, top-left %d,%d)",
          bad, T.s2_hx, T.s2_hy, T.mx, T.my);
    done(k);
}

static void sc_cursor_reverse_rescale(void)
{
    kms_t *k = mkp(PW, PH);
    gscan(k, 1440, 1080, 0); settle(k);
    kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);
    uint32_t scaled_bo = T.bound;
    CHECK(scaled_bo && T.s2_hx == 5 && T.s2_hy == 7 &&
          glyph_bad(scaled_bo, G, 16, 16, 27, 27) == 0,
          "SC-30 before the change: the scaled glyph and its hotspot 5,7 are bound");

    T.cursor_create_errno = ENOMEM;
    gscan(k, PW, PH, 1); settle(k);
    CHECK(kms_zero_copy(k) && !k->geo.scaled && T.bound == scaled_bo &&
          T.s2_hx == 5 && T.s2_hy == 7 && T.mx + T.s2_hx == 103 && T.my + T.s2_hy == 204,
          "SC-30 scaled to exact with no alternate buffer: the old hotspot still points to 103,204 (actual %d,%d)",
          T.mx + T.s2_hx, T.my + T.s2_hy);

    T.cursor_create_errno = 0;
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 100, 200);
    CHECK(T.bound != scaled_bo && T.s2_hx == 3 && T.s2_hy == 4 && T.mx == 100 && T.my == 200 &&
          glyph_bad(T.bound, G, 16, 16, 16, 16) == 0,
          "SC-30 the next exact move restores the 1:1 glyph at the same pointer");
    done(k);
}

#ifdef KZS_LIB
/* Linked into kms-zc-scale-host-test (the production qdev-host.c display dispatch in front of this production kms-sink.c
 * and kernel model): this file's own cases are not run there; the functions below are its view of the model. */
#define main kzs_scale_main_unused
kms_t *kzs_sink(void) { return mkp(MW, MH); }      /* the copied 96x64 scanout of the fixture; zero-copy allowed */
/* Add a real connector mode matching the host fixture's initial producer size. */
void kzs_exact_mode(uint32_t w, uint32_t h) { t_modes[1] = mode_of((int)w, (int)h, false); t_nmodes = 2; }
bool kzs_scaled(void) { return T.k && T.k->geo.scaled; }
uint32_t kzs_front_pixel(unsigned x, unsigned y)
{
    if (!T.k || !T.k->mode_set || x >= T.k->mode.hdisplay || y >= T.k->mode.vdisplay) return 0;
    dumb_t *b = &T.k->buf[T.k->front];
    uint32_t v;
    memcpy(&v, b->map + (size_t)y * b->pitch + (size_t)x * 4, sizeof(v));
    return v;
}
void kzs_refuse(int flip, int commit, int crtc, int off) { T.flip_errno = flip; S.commit_errno = commit; T.crtc_errno = crtc; T.crtc_off_errno = off; }
/* the CRTC as the kernel holds it: the memfd offset of the scanned import; -1 dark; -2 a dumb buffer (the copy path) */
int64_t kzs_scanned_offset(void)
{
    if (T.scan_fb >= 2000 && T.scan_fb - 2000 < NSLOT) return h_off[T.scan_fb - 2000];
    return T.scan_fb ? -2 : -1;
}
void kzs_events(void) { if (T.k) settle(T.k); }                /* the queued page-flip events, delivered */
int kzs_fire_timers(void)                                       /* the sink's retry timers firing once; how many fired */
{
    int n = 0;
    if (T.k && T.k->zc_retry) { fire_retry(T.k); n++; }
    if (T.k && SINK_PARK(T.k)) { fire_park(T.k); n++; }
    return n;
}
bool kzs_idle_queued(void) { return T.k && T.k->zc_ready_idle; }
/* the queued idle callback running (by hand: no main loop, whose DRM-fd watch would read the memfd double) */
void kzs_fire_idle(void) { if (T.k) fire_idle(T.k); }
bool kzs_parked(void) { return T.k && SINK_PARK(T.k); }
bool kzs_flip_pending(void) { return T.k && T.k->zc_pend; }
/* L118 residual (a) R3: the refused-flip retry as the owner sees it - the interval last wanted (zc_retry_set), whether
 * it is held (a transition's thread: SRC_HELD, armed by kms_unhold), and how far ahead its armed source is due */
unsigned kzs_retry_ms(void) { return T.k ? T.k->zc_retry_ms : 0; }
bool kzs_retry_held(void) { return T.k && T.k->zc_retry == G_MAXUINT; }
long kzs_retry_due_ms(void) { return T.k ? retry_due_ms(T.k) : -1; }
bool kzs_scaled_at(int x, int y, uint32_t w, uint32_t h) { return rect_is(x, y, w, h); }
int kzs_imports_live(void) { return T.zc_live; }
void kzs_log_begin(void) { log_begin(); }
const char *kzs_log_end(void) { return log_end(); }
int kzs_count(const char *s, const char *what) { return count_of(s, what); }
void kzs_done(void) { if (T.k) done(T.k); }
#endif
/* ------------------------------------------------------------------ FP: PANEL-TAKE-FOREIGN-PLANES-01
 * Contract (apple-virgl/_display FIX_CANDIDATE-PANEL-TAKE-FOREIGN-PLANES-20261227, coordinator decision 2026-12-27): the
 * panel take owns the full plane state of the CRTC it presents on - every plane another master left bound to that CRTC
 * is switched off (one disable-only atomic commit, before our first present); planes on other CRTCs are never touched;
 * no foreign plane, no commit; a refused switch-off is logged with the plane ids and the take proceeds (it presents).
 * Runtime evidence (A16 debugfs dri/2 state 20261227T202007Z): plane 98 (cursor-type, 512x512, fb "allocated by =
 * kwin_wayland", no kwin process alive) on crtc-0 with the panel's primary (qdev-host fb), plane 104 likewise on crtc-1
 * (the HDMI lessee's CRTC).  Oracles: DRM uAPI only (atomic commits are incremental: a plane the commit does not name
 * keeps its CRTC_ID/FB_ID; legacy SETCRTC rebinds crtc->primary only) - not kms-sink.c.  Model: a foreign plane is
 * PL[].bound = the target CRTC with fb 4321 and no owner file (it is never released by the model). */
static void fp_take(int exact, int other_crtc, int refuse, int none)
{
    const char *tag = none ? "FP-3" : refuse ? "FP-4" : other_crtc ? "FP-2" : exact ? "FP-1b" : "FP-1";
    const uint32_t gw = exact ? PW : 1440, gh = exact ? PH : 1080;
    kms_t *k = mkp(PW, PH);
    gscan(k, gw, gh, 0); settle(k);
    int r = kms_release(k);
    CHECK(r == 0 && !kms_is_owner(k), "%s precondition: the panel released (%d)", tag, r);
    /* another master (the rescue kwin) took the panel, put its cursor on our CRTC (and, FP-2, an overlay on the other
     * CRTC), then exited: its planes stay with no owner (FP-3: it left none) */
    if (!none) {
        PL[3].bound = CRTC;                                   /* P_CURSOR (98) on the panel's CRTC */
        PL[2].bound = other_crtc ? CRTC2 : CRTC;              /* P_OVERLAY (62): ours too, or the other CRTC's */
    }
    if (refuse) S.disable_errno = EINVAL;
    int commits = S.n_commit, dis = S.n_disable, pf = S.present_foreign, sc = S.n_setcrtc_fb;
    log_begin();
    r = kms_take(k);
    int take_commits = S.n_commit - commits;
    gscan(k, gw, gh, 1); settle(k);
    const char *lg = log_end();
    CHECK(r == 0 && kms_is_owner(k) && zc_scanned() && (exact ? S.n_setcrtc_fb == sc + 1 : L.plane == P_PRIMARY),
          "%s the take succeeds and presents the guest's own buffer (%s, fb %u)", tag, exact ? "SETCRTC" : "scaled commit",
          T.scan_fb);
    CHECK(S.disabled_own_primary == 0, "%s our primary plane is never switched off (%d)", tag, S.disabled_own_primary);
    if (none) {
        CHECK(take_commits == 0 && S.n_disable == dis && !strstr(lg, "another master"),
              "%s no foreign plane: the take makes no commit (+%d, disable requests +%d) and logs nothing about planes", tag,
              take_commits, S.n_disable - dis);
    } else if (refuse) {
        CHECK(PL[3].bound == CRTC && PL[2].bound == CRTC && S.n_disable == dis + 1 && S.n_disable_ok == 0,
              "%s the refused switch-off changes nothing (all or nothing): 98 on %u, 62 on %u", tag, PL[3].bound, PL[2].bound);
        CHECK(count_of(lg, "refused") == 1 && strstr(lg, "98") && strstr(lg, "62") && strstr(lg, "Invalid argument"),
              "%s one log line names the refusal, its reason and the planes left visible", tag);
        CHECK(S.present_foreign == pf + 1, "%s the present goes ahead with the foreign planes still up (the named debt, %d)",
              tag, S.present_foreign - pf);
    } else {
        CHECK(PL[3].bound == 0 && (other_crtc ? PL[2].bound == CRTC2 : PL[2].bound == 0) && S.n_disable_ok == 1 &&
              take_commits == 1,
              "%s one disable-only commit in the take (+%d) switches off the foreign plane(s) on our CRTC: 98 -> %u, 62 -> %u",
              tag, take_commits, PL[3].bound, PL[2].bound);
        CHECK(S.present_foreign == pf, "%s no frame of ours is presented while a foreign plane is on our CRTC (+%d)", tag,
              S.present_foreign - pf);
        CHECK(PL[1].bound == CRTC2, "%s the other CRTC's own primary (56) stays bound there (%u)", tag, PL[1].bound);
        CHECK(count_of(lg, "another master") == 1 && strstr(lg, "98") && (other_crtc ? !strstr(lg, " 62") : !!strstr(lg, "62")),
              "%s one log line names the plane(s) switched off%s", tag, other_crtc ? " (98 only, not the other CRTC's 62)" : "");
        make_G();
        kms_cursor(k, G, 16, 16, 3, 4, true, true, 100, 200);
        CHECK(T.s2_crtc == CRTC && is_cursor_bo(T.s2_bo), "%s our own cursor is set on our CRTC after the take (%u)", tag,
              T.s2_crtc);
    }
    S.disable_errno = 0;
    done(k);
}
static void sc_take_foreign_planes(void)
{
    fp_take(0, 0, 0, 0);        /* FP-1: scaled present, cursor + overlay of a gone master on our CRTC */
    fp_take(1, 0, 0, 0);        /* FP-1b: exact present (SETCRTC) */
    fp_take(0, 1, 0, 0);        /* FP-2: a foreign plane on the other CRTC is never touched */
    fp_take(0, 0, 0, 1);        /* FP-3: no foreign plane: no commit */
    fp_take(0, 0, 1, 0);        /* FP-4: the switch-off refused: logged, the take proceeds */
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sc_geometry();
    sc_exact();
    sc_flips();
    sc_refusal(0); sc_refusal(1); sc_refusal(2);
    sc_limits();
    sc_cursor();
    sc_primary();
    sc_terminal(0); sc_terminal(1);
    sc_transient();
    sc_cursor_fit();
    sc_terminal(2);
    sc_stale_ready();
    sc_cursor_reverse_rescale();
    sc_refused_rate();
    sc_busy_rate();
    sc_retry_transitions();
    sc_mixed_refusals();
    sc_take_foreign_planes();
    printf("KMS-ZC-SCALE: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
