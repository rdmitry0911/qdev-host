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
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>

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
    uint32_t next_handle, bw[NSLOT], bh[NSLOT], bpitch[NSLOT];
    int n_getcap_w, n_getcap_h, n_create, n_setcursor2, n_off, n_move, n_flip;
    uint32_t s2_crtc, s2_bo, s2_w, s2_h; int32_t s2_hx, s2_hy;
    int mx, my;
} T;

int t_drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h, int32_t hx, int32_t hy)
{
    T.n_setcursor2++;
    if (T.setcursor2_errno) { errno = T.setcursor2_errno; return -1; }
    T.s2_crtc = crtc; T.s2_bo = bo; T.s2_w = w; T.s2_h = h; T.s2_hx = hx; T.s2_hy = hy;
    return 0;
}
int t_drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h)
{
    if (!bo) T.n_off++;
    return 0;
}
int t_drmModeMoveCursor(int fd, uint32_t crtc, int x, int y) { T.n_move++; T.mx = x; T.my = y; return 0; }
int t_drmModeCreateDumbBuffer(int fd, uint32_t width, uint32_t height, uint32_t bpp, uint32_t flags,
                              uint32_t *handle, uint32_t *pitch, uint64_t *size)
{
    uint32_t hd = ++T.next_handle, p = width * (bpp / 8) + 64;   /* a pitch wider than the row, as real drivers may */
    if (hd >= NSLOT || (uint64_t)p * height > SLOT) { errno = ENOMEM; return -1; }
    T.bw[hd] = width; T.bh[hd] = height; T.bpitch[hd] = p; T.n_create++;
    *handle = hd; *pitch = p; *size = (uint64_t)p * height;
    return 0;
}
int t_drmModeMapDumbBuffer(int fd, uint32_t handle, uint64_t *offset) { *offset = (uint64_t)handle * SLOT; return 0; }
int t_drmModeDestroyDumbBuffer(int fd, uint32_t handle) { return 0; }
int t_drmModeAddFB(int fd, uint32_t w, uint32_t h, uint8_t depth, uint8_t bpp, uint32_t pitch, uint32_t bo, uint32_t *id)
{
    *id = 1000 + bo;
    return 0;
}
int t_drmModeRmFB(int fd, uint32_t id) { return 0; }
int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)
{
    return 0;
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
    if (cap == DRM_CAP_CURSOR_WIDTH) { T.n_getcap_w++; *v = T.capw; return 0; }
    if (cap == DRM_CAP_CURSOR_HEIGHT) { T.n_getcap_h++; *v = T.caph; return 0; }
    errno = EINVAL; return -1;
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

static kms_t *mk(int setcursor2_errno, uint64_t cap)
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
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    return k;
}
static void done(kms_t *k)
{
    kms_close(k);   /* closes T.fd */
    munmap(T.mem, (size_t)SLOT * NSLOT);
}
static int ox(void) { return (MW - (int)SW) / 2; }
static int oy(void) { return (MH - (int)SH) / 2; }
/* the cursor buffer as the device sees it, through the test's own mapping */
static uint32_t bo_px(uint32_t bo, uint32_t x, uint32_t y) { return *(uint32_t *)(T.mem + (size_t)bo * SLOT + (size_t)y * T.bpitch[bo] + x * 4); }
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
}

int main(void)
{
    test_hw();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
