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
#define KCT_SETCRTC_HOOK(fb, m) s_setcrtc(fb, m)
#define KCT_FLIP_HOOK(fb) s_flip(fb)
#define KCT_ADDFB2_HOOK(id, w, h) s_addfb2(id, w, h)
#define main kms_cursor_test_main_unused
#include "kms-cursor-test.c"
#undef main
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
    int n_commit, n_commit_ok, n_setcrtc_fb, wrong_plane, no_modeset_flag, bad_flip, outside, blobs_live;
    uint32_t mw, mh;               /* the CRTC's mode */
    /* the primary plane of CRTC 37 as the kernel holds it (its fb is T.scan_fb) */
    uint32_t sx, sy, sw, sh;       /* src, whole pixels */
    int cx, cy; uint32_t cw, ch;   /* crtc rectangle */
    drmModeModeInfo blob[16]; bool blob_used[16];
    uint32_t fbw[1024], fbh[1024]; /* fb id - 2000 -> its size */
} S;
static bool s_scaled(void) { return S.sw != S.cw || S.sh != S.ch; }
static void s_reset(void) { memset(&S, 0, sizeof(S)); S.mw = MW; S.mh = MH; S.sw = S.cw = MW; S.sh = S.ch = MH; }

static void s_setcrtc(uint32_t fb, const void *mv)    /* legacy SETCRTC: the primary plane covers the whole mode */
{
    const drmModeModeInfo *m = mv;
    if (fb && fb != 777 && m) {
        S.n_setcrtc_fb++;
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
drmModePlaneResPtr t_drmModeGetPlaneResources(int fd)
{
    drmModePlaneResPtr r = calloc(1, sizeof(*r));
    r->count_planes = 4; r->planes = calloc(4, sizeof(uint32_t));
    r->planes[0] = P_PRIMARY; r->planes[1] = P_PRIMARY2; r->planes[2] = P_OVERLAY; r->planes[3] = P_CURSOR;
    return r;
}
drmModePlanePtr t_drmModeGetPlane(int fd, uint32_t id)
{
    drmModePlanePtr p = calloc(1, sizeof(*p));
    p->plane_id = id; p->possible_crtcs = 3;            /* DPU virtual planes: every plane can drive every CRTC */
    if (id == P_PRIMARY) { p->crtc_id = T.scan_fb ? CRTC : 0; p->fb_id = T.scan_fb; }
    if (id == P_PRIMARY2) { p->crtc_id = CRTC2; p->fb_id = 4321; }
    return p;
}
drmModeObjectPropertiesPtr t_drmModeObjectGetProperties(int fd, uint32_t id, uint32_t type)
{
    drmModeObjectPropertiesPtr r = calloc(1, sizeof(*r));
    r->props = calloc(16, sizeof(uint32_t)); r->prop_values = calloc(16, sizeof(uint64_t));
    if (type == DRM_MODE_OBJECT_PLANE) {
        for (uint32_t p = PR_TYPE; p <= PR_CRTC_H; p++) r->props[r->count_props++] = p;
        r->prop_values[0] = id == P_CURSOR ? DRM_PLANE_TYPE_CURSOR : id == P_OVERLAY ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_PRIMARY;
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
    S.n_commit++;
    if (T.k && (T.k->mode.hdisplay != T.ack_w || T.k->mode.vdisplay != T.ack_h)) T.early_commit++;   /* I10 */
    if (!S.atomic) return -EINVAL;                       /* drm_mode_atomic_ioctl without the client cap */
    memset(&L, 0, sizeof(L)); L.flags = flags;
    uint32_t plane = 0;
    for (int i = 0; i < r->n; i++) if (r->p[i].prop == PR_FB_ID) plane = r->p[i].obj;
    uint64_t v, fb = 0, pc = 0, blob = 0, act = 0, cc = 0;
    L.plane = plane;
    if (!plane || !rq_get(r, plane, PR_FB_ID, &fb) || !rq_get(r, plane, PR_CRTC_ID, &pc) || pc != CRTC) return -EINVAL;
    if (!rq_get(r, plane, PR_SRC_X, &L.sx) || !rq_get(r, plane, PR_SRC_Y, &L.sy) || !rq_get(r, plane, PR_SRC_W, &L.sw) ||
        !rq_get(r, plane, PR_SRC_H, &L.sh) || !rq_get(r, plane, PR_CRTC_X, &v)) return -EINVAL;
    L.cx = (int64_t)v;
    if (!rq_get(r, plane, PR_CRTC_Y, &v)) return -EINVAL;
    L.cy = (int64_t)v;
    if (!rq_get(r, plane, PR_CRTC_W, &L.cw) || !rq_get(r, plane, PR_CRTC_H, &L.ch)) return -EINVAL;
    if (!rq_get(r, CRTC, PR_MODE_ID, &blob) || blob < 500 || blob >= 516 || !S.blob_used[blob - 500]) return -EINVAL;
    if (!rq_get(r, CRTC, PR_ACTIVE, &act) || act != 1 || !rq_get(r, 1, PR_CRTC_ID, &cc) || cc != CRTC) return -EINVAL;
    const drmModeModeInfo *m = &S.blob[blob - 500];
    L.fb = (uint32_t)fb; L.mw = m->hdisplay; L.mh = m->vdisplay;
    if (plane != P_PRIMARY) { S.wrong_plane++; return -EINVAL; }   /* the legacy flips would go to crtc->primary */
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

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sc_geometry();
    sc_exact();
    sc_flips();
    sc_refusal(0); sc_refusal(1); sc_refusal(2);
    sc_limits();
    sc_cursor();
    printf("KMS-ZC-SCALE: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
