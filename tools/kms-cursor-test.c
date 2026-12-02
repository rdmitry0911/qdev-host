/* kms-cursor-test - native cases of the guest cursor on a --kms monitor (kms-sink.c, KMS-CURSOR).
 *
 * The production kms-sink.c is compiled into this test; only the DRM entry points it calls are test doubles
 * (renamed before the include), over a memfd that stands in for the DRM device's dumb-buffer memory.  No DRM
 * device, GPU or guest is used.  The doubles record the legacy cursor ioctls; the test reads the cursor buffers
 * and the scanned-out frame buffers through its own mapping of that memfd.
 *
 * Contract sources (the oracles below are derived from these, not from kms-sink.c):
 *   - qdp.h qdp_cursor: pixels are width*height premultiplied ARGB8888; x, y are the image's top-left in scanout
 *     pixels, the pointer is x + hot_x, y + hot_y.  kms-sink places the scanout at (ox, oy) in the CRTC mode.
 *   - DRM legacy cursor uAPI (drm_mode.h struct drm_mode_cursor2, xf86drmMode.h): drmModeSetCursor2(crtc, bo,
 *     width, height, hot_x, hot_y) shows a cursor buffer, handle 0 (drmModeSetCursor) turns it off, and
 *     drmModeMoveCursor(crtc, x, y) places the buffer's top-left in CRTC coordinates; the buffer has the driver's
 *     cursor size DRM_CAP_CURSOR_WIDTH x DRM_CAP_CURSOR_HEIGHT.  A device without a cursor plane (simpledrm)
 *     refuses SetCursor2 with ENXIO (owner stand, 2026-12-02: "drmModeSetCursor2 64x64: No such device or address").
 *   - Porter-Duff "over" for a premultiplied source: out = src + dst * (1 - src_alpha), per channel, rounded.
 *
 *   H  hardware plane (feat KMS-CURSOR-HW)
 *   H-01 define + show: a cap-sized buffer, the image in its top-left and the rest clear, SetCursor2 with the
 *        hotspot, MoveCursor to the image's top-left plus the scanout placement
 *   H-02 a move is MoveCursor only
 *   H-03 a new image goes to the other buffer (the shown one stays untouched), two buffers alternate
 *   H-04 hide = SetCursor(0) once; show again re-arms SetCursor2 with the current buffer
 *   H-05 an image larger than the plane is clipped to it
 *   H-06 scanout off takes the cursor off; the next cursor event re-arms it
 *   H-07 a new mode (remode) re-arms the cursor at the new placement
 *   H-08 SetCursor2 refused (ENXIO): no further cursor ioctls
 *   H-09 the scanout changes size inside the same CRTC mode (centered): the plane follows the new placement
 *   H-10 the active plane refuses a new image (EIO; also ENXIO once a plane was up): one owner - the plane is cleared,
 *        the copied frame stays bare (no software cursor), moves issue no ioctls, the next image is tried again
 *   H-11 no buffer for a new image: the plane is cleared, the frame stays bare, moves issue no ioctl
 *   The plane's binding is modelled as the kernel keeps it (libdrm 2.4.124: the wrappers return -errno): a refused
 *   SetCursor2 leaves the bound buffer, a refused SetCursor(0) (the atomic disable can fail with -ENOMEM) leaves it
 *   bound, and SETCRTC carries the cursor binding over.  Ruling 20261202T124301Z:
 *   H-12 refusal on a new image and the clear refused too: the plane keeps the old buffer (still owned); a later
 *        hide clears it
 *   H-13 while the plane still holds a buffer, a new image never goes into that buffer
 *   H-14 a new CRTC mode whose re-arm is refused: the carried-over binding is cleared (and kept, then cleared later,
 *        when that clear is refused too)
 *   H-15 close with the clear refused: the still-bound buffer is not destroyed, but the sink's mapping of it is gone
 *   O   the cursor state machine row by row (ruling 20261202T130107Z; the table is in the KMS-CURSOR R6 request):
 *   O-01 map-offset (MAP_DUMB) refused for a new image: the created handle is destroyed, the slot left empty, no image
 *        shown; the next image allocates afresh - no handle outlives its slot
 *   O-02 the same for a refused mmap
 *   O-03 a glyph defined while hidden, its clear refused, then show only: the new glyph and hotspot go to the plane
 *   O-04 a refused glyph, then a valid glyph defined while hidden, then show only: the new glyph is submitted
 *   O-05 MoveCursor refused: binding unchanged; the next move is issued again and lands
 *   O-06 scanout off with the clear refused: the plane keeps its buffer; the next event retries the clear
 *   O-07 DRM_CAP_CURSOR_* refused: the 64x64 default
 *   S-11 no memory for a new software-cursor image: the old image is not drawn in its place; the next image is drawn
 *   P   ruling 20261202T131711Z (KMS-CURSOR R6), RED for R7:
 *   P-01 the plane owns the cursor and only the software copy's allocation fails: the plane takes the new glyph and
 *        the log does not claim "none drawn" (the copy's failure is not the presentation outcome)
 *   P-02 zero-copy scanout off with both the cursor clear and the CRTC disable refused: no "screen blanked" claim, and
 *        the next cursor event while off retries until the plane is clear
 *   P-03 a software-cursor flip still pending when scanout goes off: the blank screen stays blank after it completes
 *   S  no cursor plane: the cursor in the copied frames (feat KMS-CURSOR-SW); every check compares the whole
 *      scanned-out buffer with the oracle frame (the guest frame, the cursor image "over" it at its top-left)
 *   S-01 SetCursor2 refused with ENXIO: the cursor is composited into the next copied frame
 *   S-02 opaque, half-transparent (premultiplied) and clear cursor pixels
 *   S-03 a cursor partly outside the scanout is clipped to it; the mode's border outside the scanout stays black
 *   S-04 moves: the old position shows the guest frame again, in both page-flipped buffers
 *   S-05 hide restores the guest frame; show draws the cursor again
 *   S-06 a guest frame update under the cursor: the new frame with the cursor over it
 *   S-07 a new image replaces the drawn one
 *   S-08 no cursor-plane ioctls after the refusal
 *   S-09 a visible glyph defined before the first copied modeset is in the first settled frame (no new cursor event)
 *   S-10 likewise when a disabled copied scanout is enabled again in the same mode
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
void *t_realloc(void *p, size_t n);
#define mmap t_mmap
#define realloc t_realloc

#define drmModeSetCursor2 t_drmModeSetCursor2
#define drmModeSetCursor t_drmModeSetCursor
#define drmModeMoveCursor t_drmModeMoveCursor
#define drmModeCreateDumbBuffer t_drmModeCreateDumbBuffer
#define drmModeMapDumbBuffer t_drmModeMapDumbBuffer
#define drmModeDestroyDumbBuffer t_drmModeDestroyDumbBuffer
#define drmModeAddFB t_drmModeAddFB
#define drmModeRmFB t_drmModeRmFB
#define drmModeSetCrtc t_drmModeSetCrtc
#define drmModePageFlip t_drmModePageFlip
#define drmModeGetConnector t_drmModeGetConnector
#define drmGetCap t_drmGetCap
#define drmDropMaster t_drmDropMaster
#include "kms-sink.c"
#undef mmap
#undef realloc

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) { printf("PASS "); } else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ DRM doubles */
#define SLOT (1u << 20)           /* each dumb buffer at handle * SLOT in the memfd */
#define NSLOT 48
#define CRTC 37
static struct {
    int fd;
    uint8_t *mem;                  /* the test's own view of the dumb-buffer memory */
    uint64_t capw, caph;
    int setcursor2_errno;
    int cursor_create_errno;       /* refuse CreateDumbBuffer for cursor-sized buffers */
    int clear_errno;               /* refuse SetCursor(0) (atomic plane disable -ENOMEM) */
    uint32_t bound;                /* the cursor plane's buffer as the kernel holds it (0: none) */
    int destroyed[48];             /* DestroyDumbBuffer per handle */
    int map_errno;                 /* refuse MAP_DUMB for cursor-sized buffers */
    int mmap_fail;                 /* refuse that many mmaps of cursor-sized buffers (ENOMEM) */
    int move_errno, getcap_errno;
    int realloc_fail;              /* refuse that many reallocs (the software cursor's image copy) */
    int crtc_off_errno;            /* refuse SETCRTC with fb 0 (disabling the CRTC) */
    uint32_t next_handle, bw[NSLOT], bh[NSLOT], bpitch[NSLOT];
    int n_getcap_w, n_getcap_h, n_create, n_setcursor2, n_off, n_move, n_flip;
    uint32_t s2_crtc, s2_bo, s2_w, s2_h; int32_t s2_hx, s2_hy;
    int mx, my;
} T;

int t_drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h, int32_t hx, int32_t hy)
{
    T.n_setcursor2++;
    if (T.setcursor2_errno) { errno = T.setcursor2_errno; return -T.setcursor2_errno; }   /* binding unchanged */
    T.s2_crtc = crtc; T.s2_bo = bo; T.s2_w = w; T.s2_h = h; T.s2_hx = hx; T.s2_hy = hy;
    T.bound = bo;
    return 0;
}
int t_drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h)
{
    if (!bo) {
        T.n_off++;
        if (T.clear_errno) { errno = T.clear_errno; return -T.clear_errno; }        /* still bound */
        T.bound = 0;
    }
    return 0;
}
int t_drmModeMoveCursor(int fd, uint32_t crtc, int x, int y)
{
    T.n_move++;
    if (T.move_errno) { errno = T.move_errno; return -T.move_errno; }
    T.mx = x; T.my = y;
    return 0;
}
int t_drmModeCreateDumbBuffer(int fd, uint32_t width, uint32_t height, uint32_t bpp, uint32_t flags,
                              uint32_t *handle, uint32_t *pitch, uint64_t *size)
{
    if (T.cursor_create_errno && width == T.capw && height == T.caph) { errno = T.cursor_create_errno; return -1; }
    uint32_t hd = ++T.next_handle, p = width * (bpp / 8) + 64;   /* a pitch wider than the row, as real drivers may */
    if (hd >= NSLOT || (uint64_t)p * height > SLOT) { errno = ENOMEM; return -1; }
    T.bw[hd] = width; T.bh[hd] = height; T.bpitch[hd] = p; T.n_create++;
    *handle = hd; *pitch = p; *size = (uint64_t)p * height;
    return 0;
}
int t_drmModeMapDumbBuffer(int fd, uint32_t handle, uint64_t *offset)
{
    if (T.map_errno && handle < NSLOT && T.bw[handle] == T.capw && T.bh[handle] == T.caph) {
        errno = T.map_errno; return -T.map_errno;
    }
    *offset = (uint64_t)handle * SLOT;
    return 0;
}
int t_drmModeDestroyDumbBuffer(int fd, uint32_t handle) { if (handle < 48) T.destroyed[handle]++; return 0; }
int t_drmModeAddFB(int fd, uint32_t w, uint32_t h, uint8_t depth, uint8_t bpp, uint32_t pitch, uint32_t bo, uint32_t *id)
{
    *id = 1000 + bo;
    return 0;
}
int t_drmModeRmFB(int fd, uint32_t id) { return 0; }
int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)
{
    if (!fb && T.crtc_off_errno) { errno = T.crtc_off_errno; return -T.crtc_off_errno; }
    return 0;                      /* the cursor plane's binding is carried over */
}
int t_drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *ud) { T.n_flip++; return 0; }
/* the connector's modes: none (NULL: kms_scanout keeps the preferred mode and centers the scanout), or t_modes */
static drmModeModeInfo t_modes[4];
static int t_nmodes;
drmModeConnectorPtr t_drmModeGetConnector(int fd, uint32_t id)
{
    if (!t_nmodes) return NULL;
    drmModeConnectorPtr c = calloc(1, sizeof(*c));   /* freed by libdrm's drmModeFreeConnector */
    c->connector_id = id; c->connection = DRM_MODE_CONNECTED; c->count_modes = t_nmodes;
    c->modes = calloc(t_nmodes, sizeof(drmModeModeInfo));
    memcpy(c->modes, t_modes, t_nmodes * sizeof(drmModeModeInfo));
    return c;
}
int t_drmGetCap(int fd, uint64_t cap, uint64_t *v)
{
    if (cap == DRM_CAP_CURSOR_WIDTH) { T.n_getcap_w++; if (T.getcap_errno) goto refuse; *v = T.capw; return 0; }
    if (cap == DRM_CAP_CURSOR_HEIGHT) { T.n_getcap_h++; if (T.getcap_errno) goto refuse; *v = T.caph; return 0; }
    errno = EINVAL; return -1;
refuse:
    errno = T.getcap_errno; return -T.getcap_errno;
}
void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    uint32_t hd = (uint32_t)(off / SLOT);
    if (T.mmap_fail > 0 && hd < NSLOT && T.bw[hd] == T.capw && T.bh[hd] == T.caph) {
        T.mmap_fail--; errno = ENOMEM; return MAP_FAILED;
    }
    return mmap(addr, len, prot, flags, fd, off);
}
void *t_realloc(void *p, size_t n)
{
    if (T.realloc_fail > 0) { T.realloc_fail--; return NULL; }
    return realloc(p, n);
}
int t_drmDropMaster(int fd) { return 0; }

/* ------------------------------------------------------------------ fixture */
#define MW 96                      /* the CRTC mode */
#define MH 64
static uint32_t SW = 64, SH = 48;  /* the guest scanout, centered: ox = (MW - SW) / 2, oy = (MH - SH) / 2 */
static uint32_t src[64 * 48];      /* XRGB8888, stride SW * 4 */

static uint32_t frame_px(int x, int y) { return ((uint32_t)(x * 7 + y * 13) & 0xff) | (((uint32_t)(x * 29) & 0xff) << 8) | (((uint32_t)(y * 37 + 5) & 0xff) << 16); }
static void fill_src(uint32_t salt)
{
    for (uint32_t y = 0; y < SH; y++)
        for (uint32_t x = 0; x < SW; x++) src[y * SW + x] = frame_px(x, y) ^ salt;
}
static void settle(kms_t *k) { for (int i = 0; i < 8 && k->flip_pending; i++) page_flip_handler(k->fd, 0, 0, 0, k); }

static kms_t *mk_ex(int setcursor2_errno, uint64_t cap, bool scan)
{
    memset(&T, 0, sizeof(T));
    t_nmodes = 0;
    T.capw = T.caph = cap; T.setcursor2_errno = setcursor2_errno;
    T.fd = memfd_create("kms-cursor-test", MFD_CLOEXEC);
    if (T.fd < 0 || ftruncate(T.fd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); exit(2); }
    T.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, T.fd, 0);
    if (T.mem == MAP_FAILED) { perror("mmap"); exit(2); }
    kms_t *k = g_new0(kms_t, 1);
    k->fd = T.fd; k->zc_memfd = -1; k->zc_dmabuf = -1; k->allow_zc = false;
    k->crtc_id = CRTC; k->conn_id = 1; snprintf(k->conn_name, sizeof(k->conn_name), "Test-1");
    k->mode.hdisplay = MW; k->mode.vdisplay = MH; k->mode.vrefresh = 60;
    SW = 64; SH = 48; fill_src(0);
    if (scan) {
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
        settle(k);
    }
    return k;
}
static kms_t *mk(int setcursor2_errno, uint64_t cap) { return mk_ex(setcursor2_errno, cap, true); }
static void done(kms_t *k)
{
    kms_close(k);   /* closes T.fd */
    munmap(T.mem, (size_t)SLOT * NSLOT);
}
static int ox(void) { return (MW - (int)SW) / 2; }
static int oy(void) { return (MH - (int)SH) / 2; }
/* the cursor buffer as the device sees it, through the test's own mapping */
static uint32_t bo_px(uint32_t bo, uint32_t x, uint32_t y) { return *(uint32_t *)(T.mem + (size_t)bo * SLOT + (size_t)y * T.bpitch[bo] + x * 4); }
/* the scanned-out picture in scanout coordinates (the front buffer at the scanout's placement), RGB only */
static uint32_t scr(kms_t *k, int x, int y)
{
    dumb_t *b = &k->buf[k->front];
    return *(uint32_t *)(T.mem + (size_t)b->handle * SLOT + (size_t)(y + oy()) * b->pitch + (size_t)(x + ox()) * 4) & 0xffffff;
}
static uint32_t scr_mode(kms_t *k, int mx, int my)
{
    dumb_t *b = &k->buf[k->front];
    return *(uint32_t *)(T.mem + (size_t)b->handle * SLOT + (size_t)my * b->pitch + (size_t)mx * 4) & 0xffffff;
}
/* Porter-Duff "over", premultiplied source on an opaque destination, per channel rounded half up:
 * out = s + d * (255 - a) / 255  (computed as (2 d (255 - a) + 255) / 510) */
static uint32_t over(uint32_t s, uint32_t d)
{
    uint32_t a = s >> 24, o = 0;
    for (int sh = 0; sh < 24; sh += 8) {
        uint32_t v = ((s >> sh) & 0xff) + (2 * ((d >> sh) & 0xff) * (255 - a) + 255) / 510;
        o |= (v > 255 ? 255 : v) << sh;
    }
    return o;
}
/* pixels of the scanned-out buffer that differ from the oracle frame: the guest frame with img (iw x ih, NULL: no
 * cursor) over it at top-left (tx, ty), clipped to the scanout; the mode outside the scanout black */
static int frame_diff(kms_t *k, const uint32_t *img, int iw, int ih, int tx, int ty)
{
    int bad = 0;
    for (int my = 0; my < MH; my++)
        for (int mx = 0; mx < MW; mx++) {
            int x = mx - ox(), y = my - oy();
            uint32_t want = 0;
            if (x >= 0 && y >= 0 && x < (int)SW && y < (int)SH) {
                want = src[y * SW + x] & 0xffffff;
                if (img && x >= tx && y >= ty && x < tx + iw && y < ty + ih) want = over(img[(y - ty) * iw + (x - tx)], want);
            }
            bad += scr_mode(k, mx, my) != want;
        }
    return bad;
}
static bool is_cursor_bo(uint32_t bo) { return bo && bo < NSLOT && T.bw[bo] == T.capw && T.bh[bo] == T.caph; }

/* 16x16 test image A: opaque top half, half-transparent premultiplied bottom-left quarter, clear bottom-right */
static uint32_t A[16 * 16];
static void make_A(void)
{
    for (int r = 0; r < 16; r++)
        for (int c = 0; c < 16; c++) A[r * 16 + c] = r < 8 ? 0xff112233u : c < 8 ? 0x80402010u : 0;
}

/* ------------------------------------------------------------------ H: hardware plane */
static void test_hw(void)
{
    make_A();
    /* H-01 */
    kms_t *k = mk(0, 64);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
    CHECK(T.n_getcap_w >= 1 && T.n_getcap_h >= 1, "H-01 the plane size comes from DRM_CAP_CURSOR_WIDTH/HEIGHT (%d/%d queries)",
          T.n_getcap_w, T.n_getcap_h);
    CHECK(T.n_setcursor2 == 1 && T.s2_crtc == CRTC && is_cursor_bo(T.s2_bo) && T.s2_w == 64 && T.s2_h == 64 &&
          T.s2_hx == 3 && T.s2_hy == 4, "H-01 SetCursor2(crtc %u, a 64x64 buffer %u, %ux%u, hot %d,%d)", T.s2_crtc, T.s2_bo,
          T.s2_w, T.s2_h, T.s2_hx, T.s2_hy);
    CHECK(T.n_move == 1 && T.mx == 10 + ox() && T.my == 20 + oy(), "H-01 MoveCursor to the image's top-left on the CRTC "
          "(%d,%d, want %d,%d)", T.mx, T.my, 10 + ox(), 20 + oy());
    uint32_t bo1 = T.s2_bo, bad = 0;
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) bad += bo_px(bo1, x, y) != (x < 16 && y < 16 ? A[y * 16 + x] : 0);
    CHECK(bad == 0, "H-01 the buffer holds the image in its top-left and is clear elsewhere (%u wrong pixels)", bad);
    /* H-02 */
    int creates = T.n_create;
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 11, 21);
    CHECK(T.n_setcursor2 == 1 && T.n_create == creates && T.n_move == 2 && T.mx == 11 + ox() && T.my == 21 + oy(),
          "H-02 a move is MoveCursor only (SetCursor2 %d, creates +%d, move to %d,%d)", T.n_setcursor2, T.n_create - creates,
          T.mx, T.my);
    /* H-03 */
    uint32_t B[8 * 8], C[4 * 4];
    for (int i = 0; i < 64; i++) B[i] = 0xff00ff00u;
    for (int i = 0; i < 16; i++) C[i] = 0xffff0000u;
    kms_cursor(k, B, 8, 8, 1, 1, true, true, 11, 21);
    uint32_t bo2 = T.s2_bo;
    bad = 0;
    for (uint32_t y = 0; y < 16; y++)
        for (uint32_t x = 0; x < 16; x++) bad += bo_px(bo1, x, y) != A[y * 16 + x];
    CHECK(T.n_setcursor2 == 2 && is_cursor_bo(bo2) && bo2 != bo1 && bad == 0 && bo_px(bo2, 0, 0) == 0xff00ff00u &&
          bo_px(bo2, 8, 0) == 0 && bo_px(bo2, 0, 8) == 0 && T.s2_hx == 1 && T.s2_hy == 1,
          "H-03 a new image goes to the other buffer %u (the shown buffer %u unchanged: %u wrong)", bo2, bo1, bad);
    kms_cursor(k, C, 4, 4, 0, 0, true, true, 11, 21);
    int cur_creates = 0;
    for (uint32_t h = 1; h <= T.next_handle; h++) cur_creates += is_cursor_bo(h);
    CHECK(T.n_setcursor2 == 3 && T.s2_bo == bo1 && bo_px(bo1, 0, 0) == 0xffff0000u && bo_px(bo1, 4, 0) == 0 &&
          bo_px(bo1, 15, 15) == 0 && bo_px(bo2, 0, 0) == 0xff00ff00u && cur_creates == 2,
          "H-03 the next image reuses the first buffer (%u), cleared; two cursor buffers in all (%d)", T.s2_bo, cur_creates);
    /* H-04 */
    int s2 = T.n_setcursor2;
    kms_cursor(k, NULL, 4, 4, 0, 0, false, false, 11, 21);
    kms_cursor(k, NULL, 4, 4, 0, 0, false, false, 12, 22);
    CHECK(T.n_off == 1 && T.n_setcursor2 == s2, "H-04 hide turns the cursor off once (SetCursor(0) x%d)", T.n_off);
    kms_cursor(k, NULL, 4, 4, 0, 0, false, true, 13, 23);
    CHECK(T.n_setcursor2 == s2 + 1 && T.s2_bo == bo1 && T.mx == 13 + ox() && T.my == 23 + oy(),
          "H-04 show re-arms SetCursor2 with the current buffer (%u) at %d,%d", T.s2_bo, T.mx, T.my);
    /* H-05 */
    static uint32_t big[80 * 70];
    for (int y = 0; y < 70; y++)
        for (int x = 0; x < 80; x++) big[y * 80 + x] = 0xff000000u | (uint32_t)(y << 8) | (uint32_t)x;
    kms_cursor(k, big, 80, 70, 2, 2, true, true, 0, 0);
    bad = 0;
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) bad += bo_px(T.s2_bo, x, y) != big[y * 80 + x];
    CHECK(T.s2_w == 64 && T.s2_h == 64 && bad == 0, "H-05 an 80x70 image is clipped to the 64x64 plane (%u wrong pixels)", bad);
    /* H-06 */
    int off = T.n_off;
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);
    CHECK(T.n_off == off + 1, "H-06 scanout off takes the cursor off the CRTC (SetCursor(0) +%d)", T.n_off - off);
    s2 = T.n_setcursor2;
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    kms_cursor(k, NULL, 80, 70, 2, 2, false, true, 5, 6);
    CHECK(T.n_setcursor2 == s2 + 1 && T.mx == 5 + ox() && T.my == 6 + oy(), "H-06 after scanout on the cursor is shown again "
          "(SetCursor2 +%d) at its position (%d,%d)", T.n_setcursor2 - s2, T.mx, T.my);
    /* H-07: the guest takes a size the monitor has, so the CRTC gets that mode (scanout at +0+0) */
    s2 = T.n_setcursor2;
    uint32_t shown = T.s2_bo;
    t_modes[0] = k->mode; t_modes[0].type |= DRM_MODE_TYPE_PREFERRED;
    t_modes[1] = k->mode; t_modes[1].hdisplay = 48; t_modes[1].vdisplay = 32; t_modes[1].type = 0;
    t_nmodes = 2;
    SW = 48; SH = 32; fill_src(0);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    CHECK(k->mode.hdisplay == 48 && T.n_setcursor2 == s2 + 1 && T.s2_bo == shown && T.mx == 5 && T.my == 6,
          "H-07 a new CRTC mode (%ux%u) re-arms the cursor with the shown buffer at the new placement (%d,%d, want 5,6)",
          k->mode.hdisplay, k->mode.vdisplay, T.mx, T.my);
    done(k);
    /* H-08 */
    k = mk(ENXIO, 64);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 12, 20);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 14, 20);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, false, 14, 20);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 14, 20);
    CHECK(T.n_setcursor2 == 1 && T.n_move == 0 && T.n_off == 0, "H-08 after SetCursor2 is refused (ENXIO) no further "
          "cursor ioctls (SetCursor2 %d, MoveCursor %d, off %d)", T.n_setcursor2, T.n_move, T.n_off);
    done(k);
    /* H-09: no mode of the new size, so the CRTC keeps its mode and the smaller scanout is centered anew */
    k = mk(0, 64);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
    SW = 48; SH = 32; fill_src(0);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    CHECK(k->mode.hdisplay == MW && T.mx == 5 + ox() && T.my == 6 + oy(), "H-09 the scanout is re-centered in the same "
          "mode (+%d+%d): the plane follows without a cursor event (%d,%d, want %d,%d)", ox(), oy(), T.mx, T.my,
          5 + ox(), 6 + oy());
    done(k);
    /* H-10: the active plane refuses a new image */
    const int refusals[2] = { EIO, ENXIO };
    for (int i = 0; i < 2; i++) {
        uint32_t G1 = 0xff00ff00u, C[2 * 2] = { 0xff0000ffu, 0xff0000ffu, 0xff0000ffu, 0xff0000ffu };
        k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        uint32_t shown = T.s2_bo;
        T.setcursor2_errno = refusals[i];
        kms_cursor(k, &G1, 1, 1, 0, 0, true, true, 25, 30);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(T.n_setcursor2 == 2 && T.n_off == 1 && d == 0, "H-10 %s on a new image after the plane showed buffer %u: "
              "the plane is cleared (SetCursor(0) x%d) and the copied frame stays bare (%d pixels differ)",
              refusals[i] == EIO ? "EIO" : "ENXIO", shown, T.n_off, d);
        int moves = T.n_move;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 26, 31);
        settle(k);
        d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(T.n_setcursor2 == 2 && T.n_move == moves && d == 0, "H-10 %s: a move while the image is refused issues no "
              "cursor ioctl and draws nothing (SetCursor2 %d, moves +%d, %d differ)", refusals[i] == EIO ? "EIO" : "ENXIO",
              T.n_setcursor2, T.n_move - moves, d);
        T.setcursor2_errno = 0;
        kms_cursor(k, C, 2, 2, 0, 0, true, true, 27, 32);
        settle(k);
        d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(T.n_setcursor2 == 3 && is_cursor_bo(T.s2_bo) && T.mx == 27 + ox() && T.my == 32 + oy() && d == 0,
              "H-10 %s: the next image is accepted on the plane again (SetCursor2 x%d, at %d,%d), the frame stays bare",
              refusals[i] == EIO ? "EIO" : "ENXIO", T.n_setcursor2, T.mx, T.my);
        done(k);
    }
    /* H-11: no buffer for a new image */
    {
        uint32_t G1 = 0xff00ff00u;
        k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        T.cursor_create_errno = ENOMEM;
        kms_cursor(k, &G1, 1, 1, 0, 0, true, true, 25, 30);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0), s2 = T.n_setcursor2, mv = T.n_move;
        CHECK(T.n_off == 1 && d == 0, "H-11 no buffer for a new image: the plane is cleared (SetCursor(0) x%d), the frame "
              "stays bare (%d differ)", T.n_off, d);
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 26, 31);
        CHECK(T.n_setcursor2 == s2 && T.n_move == mv && T.n_off == 1 && T.bound == 0, "H-11 then a move issues no cursor "
              "ioctl and the plane stays clear");
        done(k);
    }
    /* H-12 / H-13: the clear is refused too */
    {
        uint32_t Gn = 0xff00ff00u, Bl = 0xff0000ffu, Rd = 0xffff0000u;
        k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        uint32_t h1 = T.bound;
        T.setcursor2_errno = EIO; T.clear_errno = ENOMEM;
        kms_cursor(k, &Gn, 1, 1, 0, 0, true, true, 25, 30);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(is_cursor_bo(h1) && T.bound == h1 && bo_px(h1, 0, 0) == A[0] && d == 0, "H-12 refused image, refused clear: "
              "the plane keeps buffer %u with the old image (0x%08x), still owned; the frame stays bare (%d differ)",
              T.bound, bo_px(h1, 0, 0), d);
        /* H-13 */
        kms_cursor(k, &Bl, 1, 1, 0, 0, true, true, 27, 32);
        settle(k);
        CHECK(T.bound == h1 && bo_px(h1, 0, 0) == A[0], "H-13 a newer image while the plane still holds buffer %u is not "
              "written into it (first pixel 0x%08x, want 0x%08x)", h1, bo_px(h1, 0, 0), A[0]);
        int offs = T.n_off;
        T.clear_errno = 0;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, false, 27, 32);
        CHECK(T.n_off == offs + 1 && T.bound == 0, "H-12 a later hide retries the clear: the plane holds no buffer "
              "(SetCursor(0) +%d, bound %u)", T.n_off - offs, T.bound);
        T.setcursor2_errno = 0;
        kms_cursor(k, &Rd, 1, 1, 0, 0, true, true, 28, 33);
        CHECK(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == Rd, "H-12 the next image is shown on the plane again "
              "(buffer %u, 0x%08x)", T.bound, is_cursor_bo(T.bound) ? bo_px(T.bound, 0, 0) : 0);
        done(k);
    }
    /* H-14: SETCRTC carries the binding over; the re-arm is refused */
    for (int i = 0; i < 2; i++) {
        k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        settle(k);
        uint32_t h1 = T.bound;
        t_modes[0] = k->mode; t_modes[0].type |= DRM_MODE_TYPE_PREFERRED;
        t_modes[1] = k->mode; t_modes[1].hdisplay = 48; t_modes[1].vdisplay = 32; t_modes[1].type = 0;
        t_nmodes = 2;
        T.setcursor2_errno = ENOMEM; T.clear_errno = i ? ENOMEM : 0;
        int offs = T.n_off;
        SW = 48; SH = 32; fill_src(0);
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
        settle(k);
        if (!i) {
            CHECK(k->mode.hdisplay == 48 && T.n_off == offs + 1 && T.bound == 0, "H-14 new CRTC mode, re-arm refused: the "
                  "carried-over binding is cleared (SetCursor(0) +%d, bound %u)", T.n_off - offs, T.bound);
        } else {
            CHECK(k->mode.hdisplay == 48 && T.n_off == offs + 1 && T.bound == h1 && bo_px(h1, 0, 0) == A[0],
                  "H-14 new CRTC mode, re-arm and clear refused: buffer %u stays bound and untouched", T.bound);
            T.clear_errno = 0;
            kms_cursor(k, NULL, 16, 16, 3, 4, false, false, 5, 6);
            CHECK(T.bound == 0, "H-14 the clear is retried on the next cursor event (bound %u)", T.bound);
        }
        done(k);
    }
    /* H-15: close while the clear is refused */
    {
        k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        uint32_t h1 = T.bound;
        void *bmap = k->cursor.bo[k->cursor.bound].map;
        size_t bsz = k->cursor.bo[k->cursor.bound].size;
        T.clear_errno = ENOMEM;
        done(k);
        unsigned char vec[16];
        int mc = bmap ? mincore(bmap, bsz, vec) : 0, mce = errno;
        CHECK(is_cursor_bo(h1) && T.destroyed[h1] == 0, "H-15 close with the clear refused: the still-bound buffer %u is "
              "not destroyed (%d)", h1, T.destroyed[h1]);
        CHECK(bmap && mc < 0 && mce == ENOMEM, "H-15 ... but the sink's mapping of it is gone after close (mincore rc %d, "
              "errno %d)", mc, mce);
    }
}

/* ------------------------------------------------------------------ S: software cursor */
static void test_sw(void)
{
    make_A();
    kms_t *k = mk(ENXIO, 64);
    int flips = T.n_flip;
    /* S-01 */
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
    settle(k);
    int d = frame_diff(k, A, 16, 16, 10, 20);
    CHECK(T.n_flip > flips && d == 0, "S-01 SetCursor2 refused (ENXIO): the cursor is in the next copied frame (%d pixels "
          "differ from the oracle frame, %d flips)", d, T.n_flip - flips);
    /* S-02 */
    CHECK(scr(k, 10, 20) == 0x112233 && scr(k, 10 + 2, 20 + 9) == over(0x80402010u, src[29 * SW + 12]) &&
          scr(k, 10 + 12, 20 + 12) == (src[32 * SW + 22] & 0xffffff), "S-02 opaque 0x%06x, half-transparent 0x%06x (want "
          "0x%06x over 0x%06x), clear 0x%06x (the frame)", scr(k, 10, 20), scr(k, 12, 29), over(0x80402010u, src[29 * SW + 12]),
          src[29 * SW + 12] & 0xffffff, scr(k, 22, 32));
    /* S-03 */
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, -5, -6);
    settle(k);
    d = frame_diff(k, A, 16, 16, -5, -6);
    CHECK(d == 0 && scr_mode(k, ox() - 1, oy() - 1) == 0 && scr_mode(k, ox() - 1, oy() + 2) == 0,
          "S-03 a cursor over the top-left edge is clipped to the scanout, the border stays black (%d differ)", d);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, SW - 4, SH - 3);
    settle(k);
    d = frame_diff(k, A, 16, 16, SW - 4, SH - 3);
    CHECK(d == 0, "S-03 a cursor over the bottom-right edge is clipped to the scanout (%d differ)", d);
    /* S-04 */
    int worst = 0;
    const int path[][2] = { { 30, 10 }, { 31, 12 }, { 33, 12 }, { 2, 30 }, { 3, 31 } };
    for (unsigned i = 0; i < sizeof(path) / sizeof(path[0]); i++) {
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, path[i][0], path[i][1]);
        settle(k);
        d = frame_diff(k, A, 16, 16, path[i][0], path[i][1]);
        if (d > worst) worst = d;
    }
    CHECK(worst == 0, "S-04 five moves: every flipped frame is the guest frame with the cursor only at its new position "
          "(worst %d differ)", worst);
    /* S-05 */
    kms_cursor(k, NULL, 16, 16, 3, 4, false, false, 3, 31);
    settle(k);
    d = frame_diff(k, NULL, 0, 0, 0, 0);
    CHECK(d == 0, "S-05 hide: the guest frame alone (%d differ)", d);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 31, 12);
    settle(k);
    d = frame_diff(k, A, 16, 16, 31, 12);
    CHECK(d == 0, "S-05 show: the cursor again (%d differ)", d);
    /* S-06 */
    for (int y = 8; y < 30; y++)
        for (int x = 28; x < 48; x++) src[y * SW + x] = 0x00a5a5a5u ^ (uint32_t)(x * 3 + y);
    kms_update(k, (const uint8_t *)src, SW * 4, 28, 8, 20, 22);
    settle(k);
    d = frame_diff(k, A, 16, 16, 31, 12);
    CHECK(d == 0, "S-06 a frame update under the cursor: the new frame with the cursor over it (%d differ)", d);
    /* S-07 */
    uint32_t B[8 * 8];
    for (int i = 0; i < 64; i++) B[i] = 0xff00ff00u;
    kms_cursor(k, B, 8, 8, 1, 1, true, true, 31, 12);
    settle(k);
    d = frame_diff(k, B, 8, 8, 31, 12);
    CHECK(d == 0, "S-07 a new image replaces the drawn one (%d differ)", d);
    /* S-08 */
    CHECK(T.n_setcursor2 == 1 && T.n_move == 0 && T.n_off == 0, "S-08 no cursor-plane ioctls after the refusal "
          "(SetCursor2 %d, MoveCursor %d, off %d)", T.n_setcursor2, T.n_move, T.n_off);
    done(k);
    /* S-09: the glyph arrives before the first copied modeset */
    k = mk_ex(ENXIO, 64, false);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    d = frame_diff(k, A, 16, 16, 10, 20);
    CHECK(T.n_setcursor2 == 1 && d == 0, "S-09 a glyph defined before the first copied modeset is in the first settled "
          "frame (SetCursor2 %d, %d pixels differ)", T.n_setcursor2, d);
    done(k);
    /* S-10: the glyph arrives while the copied scanout is disabled; enabled again in the same mode */
    k = mk(ENXIO, 64);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    d = frame_diff(k, A, 16, 16, 10, 20);
    CHECK(T.n_setcursor2 == 1 && d == 0, "S-10 a glyph defined while the copied scanout was off is in the first settled "
          "frame after it is on again in the same mode (SetCursor2 %d, %d pixels differ)", T.n_setcursor2, d);
    done(k);
}

/* ------------------------------------------------------------------ O: the state machine, row by row */
static uint32_t live_cursor_handles(void)   /* cursor-sized handles created and not destroyed */
{
    uint32_t n = 0;
    for (uint32_t h = 1; h <= T.next_handle && h < NSLOT; h++) n += is_cursor_bo(h) && !T.destroyed[h];
    return n;
}
static void test_owner(void)
{
    uint32_t Gn = 0xff00ff00u, Bl = 0xff0000ffu, Rd = 0xffff0000u;
    make_A();
    /* O-01 / O-02: a refused MAP_DUMB or mmap for a new image */
    for (int i = 0; i < 2; i++) {
        const char *what = i ? "mmap" : "MAP_DUMB";
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        uint32_t h1 = T.bound, l0 = live_cursor_handles();
        for (int n = 0; n < 2; n++) {
            if (i) T.mmap_fail = 1; else T.map_errno = ENOSPC;
            kms_cursor(k, &Gn, 1, 1, 0, 0, true, true, 25, 30);
            settle(k);
        }
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(l0 == 1 && live_cursor_handles() == 1 && T.bound == 0 && d == 0, "O-0%d %s refused twice for a new image: each "
              "created handle is destroyed (live cursor handles %u, want 1: buffer %u), the plane is cleared (bound %u) "
              "and nothing is drawn (%d differ)", i + 1, what, live_cursor_handles(), h1, T.bound, d);
        T.map_errno = 0; T.mmap_fail = 0;
        kms_cursor(k, &Rd, 1, 1, 0, 0, true, true, 26, 31);
        CHECK(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == Rd && live_cursor_handles() == 2, "O-0%d then the next "
              "image allocates afresh and is shown (buffer %u, live cursor handles %u)", i + 1, T.bound, live_cursor_handles());
        done(k);
        CHECK(live_cursor_handles() == 0, "O-0%d close destroys every cursor handle (%u left)", i + 1, live_cursor_handles());
    }
    /* O-03: a glyph defined while hidden, its clear refused, then show only */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        uint32_t h1 = T.bound;
        T.clear_errno = ENOMEM;
        kms_cursor(k, NULL, 16, 16, 3, 4, false, false, 10, 20);
        kms_cursor(k, &Bl, 1, 1, 0, 0, true, false, 27, 32);
        T.clear_errno = 0;
        int s2 = T.n_setcursor2;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 27, 32);
        CHECK(T.n_setcursor2 == s2 + 1 && T.bound != h1 && is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == Bl &&
              T.s2_hx == 0 && T.s2_hy == 0 && bo_px(h1, 0, 0) == A[0], "O-03 show after a hidden define whose clear was "
              "refused: the new glyph goes to the plane (buffer %u, pixel 0x%08x, hot %d,%d); the old buffer %u untouched",
              T.bound, is_cursor_bo(T.bound) ? bo_px(T.bound, 0, 0) : 0, T.s2_hx, T.s2_hy, h1);
        done(k);
    }
    /* O-04: a refused glyph, then a valid glyph defined while hidden, then show only */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        T.setcursor2_errno = EIO;
        kms_cursor(k, &Gn, 1, 1, 0, 0, true, true, 25, 30);
        T.setcursor2_errno = 0;
        kms_cursor(k, &Bl, 1, 1, 0, 0, true, false, 27, 32);
        int s2 = T.n_setcursor2;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 27, 32);
        CHECK(T.n_setcursor2 == s2 + 1 && is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == Bl, "O-04 a refusal belongs to "
              "its image: the next glyph, defined while hidden, is submitted on show (SetCursor2 +%d, buffer %u, 0x%08x)",
              T.n_setcursor2 - s2, T.bound, is_cursor_bo(T.bound) ? bo_px(T.bound, 0, 0) : 0);
        done(k);
    }
    /* O-05: MoveCursor refused */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        uint32_t h1 = T.bound;
        int mv = T.n_move;
        T.move_errno = EIO;
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 11, 21);
        T.move_errno = 0;
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 12, 22);
        CHECK(T.n_move == mv + 2 && T.bound == h1 && T.mx == 12 + ox() && T.my == 22 + oy(), "O-05 a refused move leaves the "
              "binding; the next move is issued and lands (%d,%d)", T.mx, T.my);
        done(k);
    }
    /* O-06: scanout off with the clear refused */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        uint32_t h1 = T.bound;
        T.clear_errno = ENOMEM;
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);
        CHECK(T.bound == h1, "O-06 scanout off, clear refused: the plane keeps buffer %u (still owned)", T.bound);
        T.clear_errno = 0;
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 11, 21);
        CHECK(T.bound == 0, "O-06 the next cursor event while off retries the clear (bound %u)", T.bound);
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
        settle(k);
        CHECK(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == A[0] && T.mx == 11 + ox(), "O-06 scanout on shows it again "
              "(buffer %u at %d,%d)", T.bound, T.mx, T.my);
        done(k);
    }
    /* O-07: DRM_CAP_CURSOR_* refused */
    {
        kms_t *k = mk(0, 64);
        T.getcap_errno = EINVAL;
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        CHECK(T.n_getcap_w == 1 && T.s2_w == 64 && T.s2_h == 64 && is_cursor_bo(T.bound), "O-07 cursor caps refused: the "
              "64x64 default (%ux%u)", T.s2_w, T.s2_h);
        done(k);
    }
    /* S-11: no memory for a new software-cursor image */
    {
        uint32_t B[8 * 8];
        for (int i = 0; i < 64; i++) B[i] = 0xff00ff00u;
        kms_t *k = mk(ENXIO, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        T.realloc_fail = 1;
        kms_cursor(k, B, 8, 8, 1, 1, true, true, 30, 10);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0, "S-11 no memory for a new image: the old image is not drawn in its place (%d differ from the bare "
              "frame)", d);
        kms_cursor(k, B, 8, 8, 1, 1, true, true, 30, 10);
        settle(k);
        d = frame_diff(k, B, 8, 8, 30, 10);
        CHECK(d == 0, "S-11 the next image is drawn (%d differ)", d);
        done(k);
    }
}

/* ------------------------------------------------------------------ P: R6 findings (RED for R7) */
/* the sink's log lines (stderr) during a call sequence */
static int log_fd = -1, saved_err = -1;
static void log_begin(void)
{
    fflush(stderr);
    log_fd = memfd_create("kms-cursor-test-log", MFD_CLOEXEC);
    saved_err = dup(2);
    dup2(log_fd, 2);
}
static const char *log_end(void)
{
    static char buf[8192];
    fflush(stderr);
    dup2(saved_err, 2); close(saved_err);
    ssize_t n = pread(log_fd, buf, sizeof(buf) - 1, 0);
    buf[n > 0 ? n : 0] = 0;
    close(log_fd);
    fputs(buf, stderr);            /* keep the lines in the run's output */
    return buf;
}
static int front_lit(kms_t *k)     /* pixels of the scanned-out buffer that are not black */
{
    int n = 0;
    for (int my = 0; my < MH; my++)
        for (int mx = 0; mx < MW; mx++) n += scr_mode(k, mx, my) != 0;
    return n;
}
static void test_r7(void)
{
    uint32_t Rd = 0xffff0000u, Bl = 0xff0000ffu;
    /* P-01 */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, &Rd, 1, 1, 0, 0, true, true, 10, 20);
        uint32_t h1 = T.bound;
        T.realloc_fail = 1;
        log_begin();
        kms_cursor(k, &Bl, 1, 1, 0, 0, true, true, 11, 21);
        const char *lg = log_end();
        CHECK(is_cursor_bo(T.bound) && T.bound != h1 && bo_px(T.bound, 0, 0) == Bl && !strstr(lg, "none drawn"),
              "P-01 the plane takes the new glyph (buffer %u, 0x%08x) and the log does not say \"none drawn\" for the "
              "software copy's allocation failure", T.bound, is_cursor_bo(T.bound) ? bo_px(T.bound, 0, 0) : 0);
        done(k);
    }
    /* P-02 */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, &Rd, 1, 1, 0, 0, true, true, 10, 20);
        uint32_t h1 = T.bound;
        k->zero_copy = true;       /* the scanout as zero-copy (the fixture has no dma-buf import) */
        T.clear_errno = ENOMEM; T.crtc_off_errno = ENOMEM;
        log_begin();
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);
        const char *lg = log_end();
        CHECK(T.bound == h1 && !strstr(lg, "screen blanked"), "P-02 zero-copy off with the clear and the CRTC disable "
              "refused: buffer %u stays bound and the log does not claim \"screen blanked\"", T.bound);
        T.clear_errno = 0; T.crtc_off_errno = 0;
        int offs = T.n_off;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 11, 21);
        CHECK(T.n_off == offs + 1 && T.bound == 0, "P-02 the next cursor event while off retries the clear (SetCursor(0) "
              "+%d, bound %u)", T.n_off - offs, T.bound);
        done(k);
    }
    /* P-03 */
    {
        kms_t *k = mk(ENXIO, 64);
        kms_cursor(k, &Bl, 1, 1, 0, 0, true, true, 10, 20);    /* a cursor-only flip is now pending */
        int pending = k->flip_pending;
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);
        settle(k);
        int lit = front_lit(k);
        CHECK(pending && lit == 0, "P-03 a cursor flip pending at scanout off: the screen stays blank after it completes "
              "(%d lit pixels, cursor pixel 0x%06x)", lit, scr(k, 10, 20));
        done(k);
    }
}

int main(void)
{
    test_hw();
    test_sw();
    test_owner();
    test_r7();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
