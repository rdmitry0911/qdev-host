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
 *   N   independent consultation (apple-virgl analysis/20261202-CONSULT-KMS-CURSOR-STATE-MACHINE.md, section 4):
 *      the doubles model the kernel side - the scanned fb (SETCRTC, completed flips, RmFB of the scanned fb), the
 *      queue of flip events (delivered in order whatever the sink believes; EBUSY while a live flip is queued,
 *      EINVAL with no fb on the CRTC; a modeset completes the flips in flight, their events still arrive), frame and
 *      zero-copy (udmabuf, PRIME, AddFB2, GEM_CLOSE) refusals; the picture is read from the kernel's scanned buffer,
 *      not the sink's front index.  N-01 = P-01, N-05 = P-02, N-07 = P-03; N-02..N-22 below; N-23 is policy (no case).
 *   N-02/N-03 a lost software copy while the owner is undecided: no "none drawn" when the plane shows it; one line
 *        naming it when software takes over.  N-04 no plane buffer, a software copy, no plane: drawn in software.
 *   N-05c/N-06 zero-copy off refused, then acknowledged; the clear retried while off.  N-08 flips in flight at off.
 *   N-09/N-10/N-11 both buffers carry the frame after a same-mode re-enable or re-centre.  N-12/N-13 a stale flip
 *        completion after a remode or a zero-copy round trip.  N-14 SETCRTC refused (rolled back, set again).
 *   N-15/N-15b frame CREATE / mmap refused at buf[1].  N-16/N-16b a zero-copy slot swap whose import fails.
 *   N-17 no re-arm per zero-copy slot flip.  N-18 a refused re-arm is retried in the next CRTC configuration.
 *   N-25 at SETCRTC entry (copied and zero-copy) the sink still holds the old geometry; after success the new one,
 *        after a refusal the old one.  E-01 I10: no SETCRTC is ever entered with an unacknowledged mode in the sink.
 *   N-24 a refused mode set: the sink keeps the acknowledged geometry and recovery does not adopt the refused one;
 *        E-01 checks I9 (the sink's mode is the last acknowledged one) after every step and the scanned mode in the tail.
 *   N-19/N-19b a define without pixels leaves no image.  N-20 a refused flip keeps its damage.  N-21 close clears the
 *        plane before restoring the console.  N-22 zero-copy off releases the import.
 *   E-01 (make kms-cursor-e01): every sequence of up to 3 of 13 events x one refusal at one of 12 sites at one step,
 *        on a device with and without a plane; invariants I1-I4, I6, I7 after every step, then a recovery tail with
 *        the strict picture (I5) and the handles after close (I6); each run in a child, so a crash is I8.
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
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/udmabuf.h>

/* Test-only file boundary: park a dump's actual open while the caller models
 * the GLib/BAR0 loop. The production sink is otherwise unchanged. */
static struct {
    pthread_mutex_t mutex;
    pthread_cond_t cv;
    bool armed, entered, release, returned;
} dump_gate = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, false, false, false, false };

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    pthread_mutex_lock(&dump_gate.mutex);
    if (dump_gate.armed && strstr(path, "qmac-kms-dump.")) {
        dump_gate.entered = true;
        pthread_cond_broadcast(&dump_gate.cv);
        while (!dump_gate.release) pthread_cond_wait(&dump_gate.cv, &dump_gate.mutex);
    }
    pthread_mutex_unlock(&dump_gate.mutex);
    return __real_fopen(path, mode);
}
void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
void *t_realloc(void *p, size_t n);
int t_open(const char *path, int flags, ...);
int t_ioctl(int fd, unsigned long req, ...);
#define mmap t_mmap
#define realloc t_realloc
#define open t_open
#define ioctl t_ioctl

#define drmModeSetCursor2 t_drmModeSetCursor2
#define drmModeSetCursor t_drmModeSetCursor
#define drmModeMoveCursor t_drmModeMoveCursor
#define drmModeCreateDumbBuffer t_drmModeCreateDumbBuffer
#define drmModeMapDumbBuffer t_drmModeMapDumbBuffer
#define drmModeDestroyDumbBuffer t_drmModeDestroyDumbBuffer
#define drmModeAddFB t_drmModeAddFB
#ifdef KCT_RMFB_WRAP
#define drmModeRmFB KCT_RMFB_WRAP    /* a including test's observer of RmFB (kms-lessee-test.c); it calls t_drmModeRmFB */
#else
#define drmModeRmFB t_drmModeRmFB
#endif
#define drmModeSetCrtc t_drmModeSetCrtc
#define drmModePageFlip t_drmModePageFlip
#define drmModeGetConnector t_drmModeGetConnector
#define drmModeGetConnectorCurrent t_drmModeGetConnectorCurrent   /* L177 KMS-NOPROBE-01 (a test may bring its own) */
#define drmGetCap t_drmGetCap
#define drmDropMaster t_drmDropMaster
#define drmSetMaster t_drmSetMaster
#define drmPrimeFDToHandle t_drmPrimeFDToHandle
#define drmModeAddFB2 t_drmModeAddFB2
#define drmIoctl t_drmIoctl
#define drmModeGetCrtc t_drmModeGetCrtc
/* L177 D1-RECV-STATS: the sink's diagnostic clock, counted (the same monotonic clock; kms-sink.c KMS_RS_CLOCK) */
static unsigned long kct_rs_clock_reads;
static double kct_rs_clock(void)
{
    struct timespec t;
    kct_rs_clock_reads++;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}
#define KMS_RS_CLOCK() kct_rs_clock()
#include "kms-sink.c"
#undef mmap
#undef realloc
#undef open
#undef ioctl

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) { printf("PASS "); } else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ DRM doubles */
#define SLOT (1u << 20)           /* each dumb buffer at handle * SLOT in the memfd */
#define NSLOT 64
#define CRTC 37
static struct {
    int fd;
    uint8_t *mem;                  /* the test's own view of the dumb-buffer memory */
    uint64_t capw, caph;
    int setcursor2_errno;
    int cursor_create_errno;       /* refuse CreateDumbBuffer for cursor-sized buffers */
    int clear_errno;               /* refuse SetCursor(0) (atomic plane disable -ENOMEM) */
    uint32_t bound;                /* the cursor plane's buffer as the kernel holds it (0: none) */
    int destroyed[NSLOT];          /* DestroyDumbBuffer per handle */
    int map_errno;                 /* refuse MAP_DUMB for cursor-sized buffers */
    int mmap_fail;                 /* refuse that many mmaps of cursor-sized buffers (ENOMEM) */
    int move_errno, getcap_errno;
    int realloc_fail;              /* refuse that many reallocs (the software cursor's image copy) */
    int crtc_off_errno;            /* refuse SETCRTC with fb 0 (disabling the CRTC) */
    /* the kernel side (oracle independent of the sink's beliefs): the CRTC's scanned fb, the queued flip events */
    uint32_t scan_fb;              /* 0: the CRTC shows nothing of ours */
    struct { uint32_t fb; bool stale; } q[16]; int nq;   /* accepted page flips, delivered in order */
    int crtc_errno, flip_errno;    /* refuse SETCRTC with an fb / PageFlip */
    int frame_create_errno, frame_create_skip, frame_mmap_fail, frame_mmap_skip;   /* frame-buffer refusals (after skip) */
    int no_plane;                  /* a device without cursor support: every legacy cursor ioctl is -ENXIO */
    uint32_t bound_sum;            /* checksum of the bound cursor buffer when the kernel took it */
    uint32_t bound_at_restore;     /* the plane's buffer when the console CRTC was restored */
    int ack_w, ack_h;              /* the mode of the last acknowledged SETCRTC with an fb (the initial mode before) */
    struct kms *k;                 /* the sink under test: the SETCRTC double looks at it on entry */
    int early_commit;              /* SETCRTC entered while the sink already held a mode the kernel had not acknowledged */
    int entry_w, entry_h, entry_ox, entry_oy;   /* the sink's geometry at the last SETCRTC entry with an fb */
    int restored;
    /* zero-copy (udmabuf, PRIME, AddFB2, GEM_CLOSE) */
    int udmabuf_errno, prime_errno, addfb2_errno;
    int zc_live; uint8_t zc_handle[NSLOT];
    uint32_t next_handle, bw[NSLOT], bh[NSLOT], bpitch[NSLOT];
    int n_getcap_w, n_getcap_h, n_create, n_setcursor2, n_off, n_move, n_flip;
    int n_conn_forced, n_conn_current;   /* L177 KMS-NOPROBE-01: GETCONNECTOR forced (a probe) / of the current state */
    uint32_t s2_crtc, s2_bo, s2_w, s2_h; int32_t s2_hx, s2_hy;
    int mx, my;
} T;
static uint32_t bo_sum(uint32_t bo)            /* FNV-1a over a dumb buffer, as the device holds it */
{
    uint32_t h = 2166136261u;
    if (!bo || bo >= NSLOT || !T.mem) return 0;
    const uint8_t *p = T.mem + (size_t)bo * SLOT;
    for (size_t i = 0; i < (size_t)T.bpitch[bo] * T.bh[bo]; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* PANEL-HANDOVER-01: a including test's model of DRM master (kms-panel-test.c).  KCT_MASTER_HOOK(fd, op) returns 0
 * when fd may issue the master-only ioctl op ("setcrtc", "flip", "cursor", "move"; drm_ioctl.c DRM_MASTER), else the
 * errno the call fails with (EACCES for a file that does not hold master); by default every caller holds master. */
#ifdef KCT_MASTER_HOOK
#define KCT_MASTER_ONLY(fd, op) do { int e_ = KCT_MASTER_HOOK(fd, op); if (e_) { errno = e_; return -e_; } } while (0)
#else
#define KCT_MASTER_ONLY(fd, op) do { } while (0)
#endif
int t_drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h, int32_t hx, int32_t hy)
{
    KCT_MASTER_ONLY(fd, "cursor");
    T.n_setcursor2++;
    if (T.no_plane) { errno = ENXIO; return -ENXIO; }
    if (T.setcursor2_errno) { errno = T.setcursor2_errno; return -T.setcursor2_errno; }   /* binding unchanged */
    T.s2_crtc = crtc; T.s2_bo = bo; T.s2_w = w; T.s2_h = h; T.s2_hx = hx; T.s2_hy = hy;
    T.bound = bo;
    T.bound_sum = bo_sum(bo);
    return 0;
}
int t_drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h)
{
    KCT_MASTER_ONLY(fd, bo ? "cursor" : "cursor-clear");   /* a CURSOR ioctl either way; the hook may tell them apart */
    if (T.no_plane) { if (!bo) T.n_off++; errno = ENXIO; return -ENXIO; }   /* checked before the handle */
    if (!bo) {
        T.n_off++;
        if (T.clear_errno) { errno = T.clear_errno; return -T.clear_errno; }        /* still bound */
        T.bound = 0;
    }
    return 0;
}
int t_drmModeMoveCursor(int fd, uint32_t crtc, int x, int y)
{
    KCT_MASTER_ONLY(fd, "move");
    T.n_move++;
    if (T.move_errno) { errno = T.move_errno; return -T.move_errno; }
    T.mx = x; T.my = y;
    return 0;
}
int t_drmModeCreateDumbBuffer(int fd, uint32_t width, uint32_t height, uint32_t bpp, uint32_t flags,
                              uint32_t *handle, uint32_t *pitch, uint64_t *size)
{
    if (T.cursor_create_errno && width == T.capw && height == T.caph) { errno = T.cursor_create_errno; return -1; }
    if (T.frame_create_errno && !(width == T.capw && height == T.caph)) {
        if (T.frame_create_skip > 0) T.frame_create_skip--; else { errno = T.frame_create_errno; return -T.frame_create_errno; }
    }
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
int t_drmModeRmFB(int fd, uint32_t id) { if (id && id == T.scan_fb) T.scan_fb = 0; return 0; }   /* the CRTC goes dark */
int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)
{
#ifdef KCT_OTHER_CRTC_HOOK
    /* L118 U5: a including test's model of the card's other CRTCs (kms-panel-test.c: leased CRTCs); this double's state
     * is the sink's own CRTC */
    if (crtc != CRTC) return KCT_OTHER_CRTC_HOOK(fd, crtc, fb);
#endif
    KCT_MASTER_ONLY(fd, fb ? "setcrtc" : "crtc-off");
    if (fb && fb != 777 && T.k) {  /* R3: the candidate stays local until this call acknowledges it */
        T.entry_w = T.k->mode.hdisplay; T.entry_h = T.k->mode.vdisplay; T.entry_ox = T.k->ox; T.entry_oy = T.k->oy;
        if (T.entry_w != T.ack_w || T.entry_h != T.ack_h) T.early_commit++;
    }
    if (!fb && T.crtc_off_errno) { errno = T.crtc_off_errno; return -T.crtc_off_errno; }
    if (fb && T.crtc_errno) { errno = T.crtc_errno; return -T.crtc_errno; }
    if (fb == 777) { T.restored++; T.bound_at_restore = T.bound; }   /* the console's saved fb (N-21) */
    else if (fb && m) { T.ack_w = m->hdisplay; T.ack_h = m->vdisplay; }
    for (int i = 0; i < T.nq; i++) T.q[i].stale = true;   /* the modeset completes the flips in flight; events follow */
    T.scan_fb = fb == 777 ? 0 : fb;
#ifdef KCT_SETCRTC_HOOK
    KCT_SETCRTC_HOOK(fb, m);       /* a including test's kernel model (kms-zc-scale-test.c: the primary plane state) */
#endif
    return 0;                      /* the cursor plane's binding is carried over */
}
int t_drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *ud)
{
    KCT_MASTER_ONLY(fd, "flip");
    T.n_flip++;
    if (T.flip_errno) { errno = T.flip_errno; return -T.flip_errno; }
#ifdef KCT_FLIP_HOOK
    { int e = KCT_FLIP_HOOK(fb); if (e) { errno = e; return -e; } }
#endif
    if (!T.scan_fb) { errno = EINVAL; return -EINVAL; }   /* no fb on the CRTC */
    for (int i = 0; i < T.nq; i++) if (!T.q[i].stale) { errno = EBUSY; return -EBUSY; }
    if (T.nq < 16) { T.q[T.nq].fb = fb; T.q[T.nq].stale = false; T.nq++; }
    return 0;
}
int t_drmPrimeFDToHandle(int fd, int prime, uint32_t *handle)
{
    *handle = 0;
    if (T.prime_errno) { errno = T.prime_errno; return -T.prime_errno; }
    uint32_t h = ++T.next_handle;
    if (h < NSLOT) T.zc_handle[h] = 1;
    T.zc_live++;
#ifdef KCT_PRIME_HOOK
    KCT_PRIME_HOOK(prime, h);      /* a including test's kernel model (kms-zc-scale-test.c: which memfd range it holds) */
#endif
    *handle = h;
    return 0;
}
int t_drmModeAddFB2(int fd, uint32_t w, uint32_t h, uint32_t fmt, const uint32_t bo[4], const uint32_t pitches[4],
                    const uint32_t offsets[4], uint32_t *id, uint32_t flags)
{
    *id = 0;
    if (T.addfb2_errno) { errno = T.addfb2_errno; return -T.addfb2_errno; }
    *id = 2000 + bo[0];
#ifdef KCT_ADDFB2_HOOK
    KCT_ADDFB2_HOOK(*id, w, h);
#endif
    return 0;
}
int t_drmIoctl(int fd, unsigned long req, void *arg)
{
    if (req == DRM_IOCTL_GEM_CLOSE) {
        struct drm_gem_close *c = arg;
        if (c->handle < NSLOT && T.zc_handle[c->handle]) { T.zc_handle[c->handle] = 0; T.zc_live--; }
        return 0;
    }
    errno = EINVAL; return -1;
}
drmModeCrtcPtr t_drmModeGetCrtc(int fd, uint32_t id)
{
#ifdef KCT_GETCRTC_HOOK
    KCT_GETCRTC_HOOK(fd);          /* a including test's kernel model (kms-panel-test.c: a modeset-lock wait) */
#endif
    return NULL;
}
/* the connector's modes: none (NULL: kms_scanout keeps the preferred mode and centers the scanout), or t_modes */
static drmModeModeInfo t_modes[4];
static int t_nmodes;
#ifndef W7H_TEST_CONNECTOR_STATUS
#define W7H_TEST_CONNECTOR_STATUS DRM_MODE_CONNECTED
#endif
/* L177 KMS-NOPROBE-01.  One model of the connector as the kernel holds it, read by both GETCONNECTOR forms: t_modes is
 * connector->modes as the last probe left it (a case that changes t_modes plays the hotplug owner's probe), the status
 * connector->status.  Oracle (not kms-sink.c): Linux drm_connector.c drm_mode_getconnector copies connector->status and
 * connector->modes either way; count_modes 0 from the current master first runs fill_modes - the forced probe
 * (libdrm 2.4.124 xf86drmMode.h: drmModeGetConnector "will do a forced probe", drmModeGetConnectorCurrent "will not do
 * any probing ... only reports what is currently known").  By default the kernel's list already holds the display's
 * modes (t_modes), so the two forms differ only by their counters.
 * R2 (audit REWORK 20261224T182926Z): t_unprobed - a display (t_modes) connected since the last probe: the kernel knows
 * the status (detect: connected) but its list is empty until fill_modes, which only a forced GETCONNECTOR from the
 * current master runs; one from a file that is not (a released or standby sink) is demoted to the read (the same
 * drm_mode_getconnector; drm_auth.c drm_is_current_master).  KCT_IS_MASTER(fd): a including test's master model
 * (kms-panel-test.c); by default every caller holds master. */
static bool t_unprobed;
static drmModeConnectorPtr kct_connector_state(uint32_t id)
{
    if (!t_nmodes) return NULL;
    drmModeConnectorPtr c = calloc(1, sizeof(*c));   /* freed by libdrm's drmModeFreeConnector */
    c->connector_id = id; c->connection = W7H_TEST_CONNECTOR_STATUS;
    if (t_unprobed) return c;                      /* the status, no modes yet */
    c->count_modes = t_nmodes;
    c->modes = calloc(t_nmodes, sizeof(drmModeModeInfo));
    memcpy(c->modes, t_modes, t_nmodes * sizeof(drmModeModeInfo));
    return c;
}
drmModeConnectorPtr t_drmModeGetConnector(int fd, uint32_t id)
{
    T.n_conn_forced++;
#ifdef KCT_IS_MASTER
    if (KCT_IS_MASTER(fd))
#endif
        t_unprobed = false;                        /* fill_modes: the display's modes into the kernel's list */
    drmModeConnectorPtr c = kct_connector_state(id);
#ifdef KCT_CONNECTOR_HOOK
    if (c) KCT_CONNECTOR_HOOK(c);                  /* L124: the card's connector identity (type, encoders) */
#endif
    return c;
}
#ifndef KCT_OWN_CONNECTOR_CURRENT                  /* kms-panel-test.c: its own (the card's identities), the same model */
drmModeConnectorPtr t_drmModeGetConnectorCurrent(int fd, uint32_t id)
{
    T.n_conn_current++;
    return kct_connector_state(id);
}
#endif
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
    if (T.frame_mmap_fail > 0 && hd < NSLOT && !(T.bw[hd] == T.capw && T.bh[hd] == T.caph)) {
        if (T.frame_mmap_skip > 0) T.frame_mmap_skip--; else { T.frame_mmap_fail--; errno = ENOMEM; return MAP_FAILED; }
    }
#ifdef KCT_DEVICE_MEMORY
    fd = T.fd;   /* a including test's sink file is not the memfd (panel-handover-test: it must never poll readable) */
#endif
    return mmap(addr, len, prot, flags, fd, off);
}
void *t_realloc(void *p, size_t n)
{
    if (T.realloc_fail > 0) { T.realloc_fail--; return NULL; }
    return realloc(p, n);
}
/* drm_auth.c: SET_MASTER is EBUSY while another file holds master; DROP_MASTER is EINVAL for a file that does not hold it
 * (a including test's KCT_SET_MASTER_HOOK / KCT_DROP_MASTER_HOOK model that; by default both succeed) */
int t_drmSetMaster(int fd)
{
#ifdef KCT_SET_MASTER_HOOK
    { int e = KCT_SET_MASTER_HOOK(fd); if (e) { errno = e; return -e; } }
#endif
    return 0;
}
int t_drmDropMaster(int fd)
{
#ifdef KCT_DROP_MASTER_HOOK
    { int e = KCT_DROP_MASTER_HOOK(fd); if (e) { errno = e; return -e; } }
#endif
    return 0;
}
int t_open(const char *path, int flags, ...)
{
#ifdef KCT_OPEN_HOOK
    if (KCT_OPEN_MATCH(path)) return KCT_OPEN_HOOK(path);   /* L124 D-KMS-OPEN-BEFORE-VFU: the card (kms_probe) */
#endif
    if (!strcmp(path, "/dev/udmabuf")) {
        if (T.udmabuf_errno == -1) { errno = ENOENT; return -1; }
        return dup(T.fd);
    }
    errno = ENOENT; return -1;
}
int t_ioctl(int fd, unsigned long req, ...)
{
    if (req == UDMABUF_CREATE) {
        if (T.udmabuf_errno > 0) { errno = T.udmabuf_errno; return -1; }
        int d = dup(T.fd);         /* the dma-buf fd (closed by zc_release) */
#ifdef KCT_UDMABUF_HOOK
        { va_list ap; va_start(ap, req); KCT_UDMABUF_HOOK(d, va_arg(ap, const struct udmabuf_create *)); va_end(ap); }
#endif
        return d;
    }
#ifdef KCT_IOCTL_HOOK
    /* a including test's model of another ioctl (kms-lessee-test.c: DMA_BUF_IOCTL_SYNC on a frame buffer's dma-buf);
     * true: handled, the hook's result is returned */
    {
        va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
        int r = 0;
        if (KCT_IOCTL_HOOK(fd, req, arg, &r)) return r;
    }
#endif
    errno = ENOTTY; return -1;
}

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
/* the kernel delivers the oldest queued flip event: a live flip puts its fb on the CRTC, a stale one (completed by a
 * later modeset) does not; the sink's handler runs for every event, whatever it believes is pending */
static bool deliver_one(kms_t *k)
{
    if (!T.nq) return false;
    uint32_t fb = T.q[0].fb; bool stale = T.q[0].stale;
    memmove(&T.q[0], &T.q[1], sizeof(T.q[0]) * (size_t)(--T.nq));
    if (!stale) T.scan_fb = fb;
    page_flip_handler(k->fd, 0, 0, 0, k);
    return true;
}
static void settle(kms_t *k) { for (int i = 0; i < 32 && deliver_one(k); i++) {} }
/* the kernel's scanned dumb buffer (0: none of ours, e.g. a dark CRTC or a zero-copy fb) */
static uint32_t scan_handle(void) { return T.scan_fb > 1000 && T.scan_fb < 1000 + NSLOT ? T.scan_fb - 1000 : 0; }

static kms_t *mk_ex(int setcursor2_errno, uint64_t cap, bool scan)
{
    memset(&T, 0, sizeof(T));
    t_nmodes = 0; t_unprobed = false;
    T.capw = T.caph = cap; T.setcursor2_errno = setcursor2_errno; T.no_plane = setcursor2_errno == ENXIO;
    T.ack_w = MW; T.ack_h = MH;
    T.fd = memfd_create("kms-cursor-test", MFD_CLOEXEC);
    if (T.fd < 0 || ftruncate(T.fd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); exit(2); }
    T.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, T.fd, 0);
    if (T.mem == MAP_FAILED) { perror("mmap"); exit(2); }
    kms_t *k = g_new0(kms_t, 1);
    T.k = k;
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
    T.k = NULL;
    kms_close(k);   /* closes T.fd */
    munmap(T.mem, (size_t)SLOT * NSLOT);
}
/* the mode as the kernel scans it: the scanned buffer's size (MW x MH when none) */
static int kmw(void) { uint32_t h = scan_handle(); return h ? (int)T.bw[h] : MW; }
static int kmh(void) { uint32_t h = scan_handle(); return h ? (int)T.bh[h] : MH; }
static int ox(void) { return (kmw() - (int)SW) / 2; }
static int oy(void) { return (kmh() - (int)SH) / 2; }
/* the cursor buffer as the device sees it, through the test's own mapping */
static uint32_t bo_px(uint32_t bo, uint32_t x, uint32_t y) { return *(uint32_t *)(T.mem + (size_t)bo * SLOT + (size_t)y * T.bpitch[bo] + x * 4); }
/* what the CRTC shows, from the kernel model (not the sink's front index): mode coordinates, RGB only, 0 when dark */
static uint32_t scr_mode(kms_t *k, int mx, int my)
{
    uint32_t h = scan_handle();
    if (!h || mx < 0 || my < 0 || mx >= (int)T.bw[h] || my >= (int)T.bh[h]) return 0;
    return *(uint32_t *)(T.mem + (size_t)h * SLOT + (size_t)my * T.bpitch[h] + (size_t)mx * 4) & 0xffffff;
}
/* ... in scanout coordinates (at the scanout's placement in the scanned mode) */
static uint32_t scr(kms_t *k, int x, int y) { return scr_mode(k, x + ox(), y + oy()); }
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
    for (int my = 0; my < kmh(); my++)
        for (int mx = 0; mx < kmw(); mx++) {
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
static bool log_echo = true;
static void log_begin(void)
{
    fflush(stderr);
    if (log_fd < 0) log_fd = memfd_create("kms-cursor-test-log", MFD_CLOEXEC);
    if (ftruncate(log_fd, 0) < 0 || lseek(log_fd, 0, SEEK_SET) < 0) { perror("log"); exit(2); }
    saved_err = dup(2);
    dup2(log_fd, 2);
}
static const char *log_end(void)
{
    static char buf[16384];
    fflush(stderr);
    ssize_t n = pread(log_fd, buf, sizeof(buf) - 1, 0);
    buf[n > 0 ? n : 0] = 0;
    dup2(saved_err, 2); close(saved_err);
    if (log_echo) fputs(buf, stderr);   /* keep the lines in the run's output */
    return buf;
}
static int front_lit(kms_t *k)     /* pixels of the scanned-out buffer that are not black */
{
    int n = 0;
    for (int my = 0; my < kmh(); my++)
        for (int mx = 0; mx < kmw(); mx++) n += scr_mode(k, mx, my) != 0;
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


/* ------------------------------------------------------------------ N: consultation rows (20261202-CONSULT-KMS-CURSOR) */
static int zmem = -1;                  /* the guest's memfd for zero-copy cases (sealable) */
static drmModeModeInfo mode_of(int w, int h, bool pref)
{
    drmModeModeInfo m = { 0 };
    m.hdisplay = (uint16_t)w; m.vdisplay = (uint16_t)h; m.vrefresh = 60;
    if (pref) m.type = DRM_MODE_TYPE_PREFERRED;
    return m;
}
static void exact_modes(kms_t *k)      /* the connector: 96x64 preferred and 48x32; zero-copy allowed */
{
    t_modes[0] = mode_of(MW, MH, true); t_modes[1] = mode_of(48, 32, false); t_nmodes = 2;
    k->allow_zc = true;
    if (zmem < 0) {
        zmem = memfd_create("kms-cursor-test-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (zmem < 0 || ftruncate(zmem, 1 << 20) < 0) { perror("guest memfd"); exit(2); }
    }
}
static void scan(kms_t *k, int w, int h, bool on, int memfd, uint32_t off)
{
    if ((int)SW != w || (int)SH != h) { SW = (uint32_t)w; SH = (uint32_t)h; fill_src(0); }
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, on, memfd, off);
}
static uint32_t live_frame_handles(void)    /* frame-sized handles created and not destroyed */
{
    uint32_t n = 0;
    for (uint32_t h = 1; h <= T.next_handle && h < NSLOT; h++)
        n += T.bw[h] && !(T.bw[h] == T.capw && T.bh[h] == T.caph) && !T.destroyed[h] && !T.zc_handle[h];
    return n;
}
static int count_of(const char *hay, const char *needle)
{
    int n = 0;
    for (const char *p = hay; (p = strstr(p, needle)); p += strlen(needle)) n++;
    return n;
}
/* a case that may crash the sink runs in a child: a crash is a failed check, not the end of the run */
static void run_isolated(const char *name, void (*fn)(void))
{
    fflush(stdout); fflush(stderr);
    pid_t pid = fork();
    if (pid == 0) { checks = failures = 0; fn(); fflush(stdout); _exit(failures ? 1 : 0); }
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "%s completes with its checks passing (%s %d)", name,
          WIFSIGNALED(st) ? "killed by signal" : "exit", WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
}
static const uint32_t GB = 0xff0000ffu, GG = 0xff00ff00u;

static void n15(int mmap_arm)
{
    kms_t *k = mk(0, 64);
    exact_modes(k); k->allow_zc = false;
    if (mmap_arm) { T.frame_mmap_fail = 1; T.frame_mmap_skip = 1; } else { T.frame_create_errno = ENOMEM; T.frame_create_skip = 1; }
    log_begin();
    scan(k, 48, 32, true, -1, 0);                  /* remode; buf[1] refused */
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 8, 8);
    kms_cursor(k, &GB, 1, 1, 0, 0, true, true, 3, 3);
    if (mmap_arm) { T.frame_mmap_fail = 1; T.frame_mmap_skip = 1; } else T.frame_create_skip = 1;
    scan(k, 48, 32, true, -1, 0);                  /* same size again, refusal still on (at buf[1]) */
    const char *lg = log_end();
    CHECK(live_frame_handles() == 0 && count_of(lg, mmap_arm ? "mmap dumb" : "create dumb") == 1, "N-15%s frame %s refused "
          "at buf[1]: rolled back (live frame handles %u), one line", mmap_arm ? "b" : "", mmap_arm ? "mmap" : "CREATE",
          live_frame_handles());
    T.frame_create_errno = 0; T.frame_mmap_fail = 0;
    scan(k, 48, 32, true, -1, 0);
    settle(k);
    int d = frame_diff(k, NULL, 0, 0, 0, 0);
    CHECK(d == 0 && live_frame_handles() == 2, "N-15%s the next scanout sets the mode again: the full frame (%d differ)",
          mmap_arm ? "b" : "", d);
    done(k);
}
static void n15a(void) { n15(0); }
static void n15b(void) { n15(1); }
static void n16(int arm)
{
    kms_t *k = mk(0, 64);
    exact_modes(k);
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
    scan(k, 48, 32, true, zmem, 0);                /* zero-copy */
    CHECK(kms_zero_copy(k) && T.scan_fb >= 2000, "N-16%s zero-copy is on (fb %u)", arm ? "b" : "", T.scan_fb);
    if (arm) T.udmabuf_errno = EINVAL; else T.addfb2_errno = EINVAL;
    log_begin();
    scan(k, 48, 32, true, zmem, 65536);            /* a slot flip to a new offset: the import fails */
    const char *lg = log_end();
    T.udmabuf_errno = 0; T.addfb2_errno = 0;
    settle(k);
    int d = frame_diff(k, NULL, 0, 0, 0, 0);
    CHECK(!kms_zero_copy(k) && d == 0 && T.zc_live == 0 && count_of(lg, "mode ") == 1, "N-16%s the copied fallback shows "
          "the full frame (%d differ), no import kept (%d)", arm ? "b" : "", d, T.zc_live);
    done(k);
}
static void n16a(void) { n16(0); }
static void n16b(void) { n16(1); }

static void test_consult(void)
{
    make_A();
    /* N-02: PROBE, copied off; define with the software copy lost; on: the plane shows it, no "none drawn" */
    {
        kms_t *k = mk_ex(0, 64, true);
        scan(k, 64, 48, false, -1, 0);
        T.realloc_fail = 1;
        log_begin();
        kms_cursor(k, &GB, 1, 1, 0, 0, true, true, 10, 20);
        scan(k, 64, 48, true, -1, 0);
        settle(k);
        const char *lg = log_end();
        CHECK(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == GB && !strstr(lg, "none drawn"), "N-02 undecided owner, "
              "copy lost: the plane shows the glyph and the log does not say \"none drawn\"");
        done(k);
    }
    /* N-03: no-plane device, copied off; define with the copy lost; on: software, nothing drawn, one line; next drawn */
    {
        kms_t *k = mk(ENXIO, 64);
        scan(k, 64, 48, false, -1, 0);
        T.realloc_fail = 1;
        log_begin();
        kms_cursor(k, &GB, 1, 1, 0, 0, true, true, 10, 20);
        scan(k, 64, 48, true, -1, 0);
        settle(k);
        const char *lg = log_end();
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0 && count_of(lg, "software cursor") == 1 && strstr(lg, "could not be kept"), "N-03 no plane, copy lost: "
              "nothing drawn (%d differ), one software-cursor line naming the lost copy", d);
        kms_cursor(k, &GG, 1, 1, 0, 0, true, true, 12, 22);
        settle(k);
        d = frame_diff(k, &GG, 1, 1, 12, 22);
        CHECK(d == 0, "N-03 the next image is drawn (%d differ)", d);
        done(k);
    }
    /* N-04: no-plane device, the plane buffer refused but the copy kept: the probe finds no plane, software draws it */
    {
        kms_t *k = mk_ex(ENXIO, 64, false);
        T.cursor_create_errno = ENOMEM;
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        T.cursor_create_errno = 0;
        scan(k, 64, 48, true, -1, 0);
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 10, 20);
        settle(k);
        int d = frame_diff(k, A, 16, 16, 10, 20);
        CHECK(d == 0, "N-04 no plane buffer but a software copy on a device without a plane: drawn in software (%d differ)", d);
        done(k);
    }
    /* N-05c (continues P-02's sequence): the next scanout-off blanks, once */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, &GB, 1, 1, 0, 0, true, true, 10, 20);
        k->zero_copy = true;
        T.clear_errno = ENOMEM; T.crtc_off_errno = ENOMEM;
        log_begin();
        scan(k, 64, 48, false, -1, 0);
        const char *lg = log_end();
        CHECK(T.scan_fb != 0 && strstr(lg, "refused") && !strstr(lg, "screen blanked"), "N-05 the refused disable is "
              "logged as refused, not as blanked");
        T.clear_errno = 0; T.crtc_off_errno = 0;
        log_begin();
        scan(k, 64, 48, false, -1, 0);
        lg = log_end();
        CHECK(T.scan_fb == 0 && T.bound == 0 && count_of(lg, "screen blanked") == 1, "N-05c the next scanout-off blanks "
              "(scan fb %u, bound %u), \"screen blanked\" once", T.scan_fb, T.bound);
        done(k);
    }
    /* N-06: zero-copy off acknowledged, the clear refused once; a move while off retries it */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, &GB, 1, 1, 0, 0, true, true, 10, 20);
        k->zero_copy = true;
        T.clear_errno = ENOMEM;
        scan(k, 64, 48, false, -1, 0);
        T.clear_errno = 0;
        kms_cursor(k, NULL, 1, 1, 0, 0, false, true, 11, 21);
        CHECK(T.scan_fb == 0 && T.bound == 0, "N-06 zero-copy off acknowledged, clear refused: a move while off clears the "
              "plane (bound %u)", T.bound);
        done(k);
    }
    /* N-08: guest flips in flight (one pending, more damage queued) at scanout off */
    {
        kms_t *k = mk(0, 64);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 64, 48);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 8, 8);
        int nf = T.n_flip;
        scan(k, 64, 48, false, -1, 0);
        settle(k);
        int lit = front_lit(k);
        CHECK(lit == 0 && T.n_flip == nf, "N-08 flips in flight at scanout off: blank after they complete (%d lit), no flip "
              "after off (%d)", lit, T.n_flip - nf);
        done(k);
    }
    /* N-09: software cursor after a same-mode re-enable: both buffers carry the frame */
    {
        kms_t *k = mk(ENXIO, 64);
        scan(k, 64, 48, false, -1, 0);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        scan(k, 64, 48, true, -1, 0);
        settle(k);
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 30, 10);
        settle(k);
        int d = frame_diff(k, A, 16, 16, 30, 10);
        CHECK(d == 0, "N-09 same-mode re-enable, then a software move: the full frame with the cursor (%d differ)", d);
        done(k);
    }
    /* N-10: plane device, re-centred in the same mode, then a small guest update: both buffers carry the frame */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        scan(k, 48, 32, true, -1, 0);              /* no exact mode: re-centred in 96x64 */
        settle(k);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 4, 4);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0, "N-10 re-centred in the same mode, then a 4x4 update: the full frame, border black (%d differ)", d);
        done(k);
    }
    /* N-11: off and on again in the same mode while a flip is in flight */
    {
        kms_t *k = mk(0, 64);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 64, 48);
        scan(k, 64, 48, false, -1, 0);
        scan(k, 64, 48, true, -1, 0);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0, "N-11 off and on with a flip in flight: the full frame after it settles (%d differ)", d);
        done(k);
    }
    /* N-12: a guest flip in flight across a remode: its completion arrives after the new SETCRTC */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k); k->allow_zc = false;
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 64, 48);
        log_begin();
        scan(k, 48, 32, true, -1, 0);
        int i4 = 0;
        for (int i = 0; i < 3; i++) {
            deliver_one(k);
            i4 += k->buf[k->front].fb != T.scan_fb && !T.nq;
            kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 48, 32);
        }
        settle(k);
        const char *lg = log_end();
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(k->buf[k->front].fb == T.scan_fb && !i4 && d == 0 && !strstr(lg, "page flip:"), "N-12 a stale completion "
              "after a remode: the sink's front is the kernel's (fb %u / %u), full frame (%d differ), no flip error",
              k->buf[k->front].fb, T.scan_fb, d);
        done(k);
    }
    /* N-13: copied flip in flight -> zero-copy -> copied again; the stale completion arrives late */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 64, 48);
        scan(k, 48, 32, true, zmem, 0);
        k->allow_zc = false;
        log_begin();
        scan(k, 48, 32, true, -1, 0);
        settle(k);
        const char *lg = log_end();
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(k->buf[k->front].fb == T.scan_fb && d == 0 && !strstr(lg, "page flip:") && T.zc_live == 0, "N-13 copied -> "
              "zero-copy -> copied with a stale completion: consistent front, full frame (%d differ), import released", d);
        done(k);
    }
    /* N-14: the new mode's SETCRTC refused; updates and moves meanwhile; then set again */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k); k->allow_zc = false;
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        int mv = T.n_move, s2 = T.n_setcursor2;
        T.crtc_errno = EINVAL;
        log_begin();
        scan(k, 48, 32, true, -1, 0);
        for (int i = 0; i < 3; i++) {
            kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 48, 32);
            kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 6 + i, 7);
        }
        const char *lg = log_end();
        CHECK(count_of(lg, "setcrtc") == 1 && !strstr(lg, "page flip:") && T.n_move == mv, "N-14 SETCRTC refused: one "
              "\"setcrtc\" line, no flip errors, no MoveCursor at the unacknowledged placement (+%d)", T.n_move - mv);
        T.crtc_errno = 0;
        scan(k, 48, 32, true, -1, 0);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0 && T.n_setcursor2 > s2 && T.bound && T.mx == 8 && T.my == 7, "N-14 set again: full frame (%d differ), "
              "the cursor re-armed at 8,7 (%d,%d)", d, T.mx, T.my);
        done(k);
    }
    run_isolated("N-15 (frame CREATE refused at buf[1])", n15a);
    run_isolated("N-15b (frame mmap refused at buf[1])", n15b);
    run_isolated("N-16 (zero-copy slot swap, AddFB2 refused)", n16a);
    run_isolated("N-16b (zero-copy slot swap, UDMABUF_CREATE refused)", n16b);
    /* N-17: ten same-mode zero-copy slot flips: no cursor re-arm */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        scan(k, 48, 32, true, zmem, 0);
        int s2 = T.n_setcursor2;
        for (int i = 1; i <= 10; i++) scan(k, 48, 32, true, zmem, (uint32_t)(i % 2) * 65536);
        CHECK(T.n_setcursor2 == s2 && T.bound, "N-17 ten zero-copy slot flips: no re-arm (SetCursor2 +%d)", T.n_setcursor2 - s2);
        done(k);
    }
    /* N-18: a re-arm refused in one CRTC configuration is tried again in the next */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k); k->allow_zc = false;
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        T.setcursor2_errno = EIO;
        scan(k, 48, 32, true, -1, 0);
        T.setcursor2_errno = 0;
        CHECK(T.bound == 0, "N-18 re-arm refused after a remode: the plane is cleared (bound %u)", T.bound);
        scan(k, 48, 32, false, -1, 0);
        scan(k, 48, 32, true, -1, 0);
        CHECK(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == A[0], "N-18 off/on (a new configuration) re-arms the same "
              "glyph without a new image (bound %u)", T.bound);
        done(k);
    }
    /* N-19 / N-19b: a define without pixels (qdev-host drops absent or oversized images) leaves no image */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        kms_cursor(k, NULL, 2048, 2048, 0, 0, true, true, 5, 6);
        CHECK(T.bound == 0, "N-19 a define without pixels on the plane: the old glyph is not kept (bound %u)", T.bound);
        done(k);
        k = mk(ENXIO, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        kms_cursor(k, NULL, 2048, 2048, 0, 0, true, true, 10, 20);
        settle(k);
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(d == 0, "N-19b ... in software: nothing drawn (%d differ)", d);
        done(k);
    }
    /* N-20: a refused flip keeps its damage; the next event shows the cursor where it is */
    {
        kms_t *k = mk(ENXIO, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 10, 20);
        settle(k);
        T.flip_errno = EINVAL;
        log_begin();
        kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 30, 10);
        T.flip_errno = 0;
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, 1, 1);
        settle(k);
        const char *lg = log_end();
        int d = frame_diff(k, A, 16, 16, 30, 10);
        CHECK(d == 0 && count_of(lg, "page flip:") == 1, "N-20 a refused flip: the next one shows the cursor at its new "
              "place (%d differ), one flip line", d);
        done(k);
    }
    /* N-21: close clears the plane before the console CRTC is restored */
    {
        kms_t *k = mk(0, 64);
        kms_cursor(k, A, 16, 16, 3, 4, true, true, 5, 6);
        drmModeCrtc *sv = calloc(1, sizeof(*sv));
        sv->crtc_id = CRTC; sv->buffer_id = 777; sv->mode_valid = 1; sv->mode = mode_of(MW, MH, true);
        k->saved = sv;
        done(k);
        CHECK(T.restored == 1 && T.bound_at_restore == 0, "N-21 close: the plane is clear when the console is restored "
              "(bound then %u)", T.bound_at_restore);
    }
    /* N-24 (ruling 20261202T141626Z): a refused mode set leaves the acknowledged geometry; recovery does not adopt it */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k); k->allow_zc = false;
        T.crtc_errno = EINVAL;
        scan(k, 48, 32, true, -1, 0);              /* exact 48x32: refused */
        T.crtc_errno = 0;
        CHECK(k->mode.hdisplay == 96 && k->mode.vdisplay == 64, "N-24 after the refused 48x32 mode set the sink keeps the "
              "acknowledged 96x64 (%ux%u)", k->mode.hdisplay, k->mode.vdisplay);
        log_begin();
        scan(k, 64, 48, true, -1, 0);              /* no exact mode: the acknowledged one */
        settle(k);
        const char *lg = log_end();
        int d = frame_diff(k, NULL, 0, 0, 0, 0);
        CHECK(kmw() == 96 && kmh() == 64 && scr_mode(k, 16, 8) == (src[0] & 0xffffff) && d == 0 && !strstr(lg, "48x32"),
              "N-24 recovery with no exact match scans the acknowledged 96x64 (scanned %dx%d, pixel 16,8 0x%06x, %d differ)",
              kmw(), kmh(), scr_mode(k, 16, 8), d);
        done(k);
    }
    /* N-25 (ruling 20261202T143043Z): at SETCRTC entry the sink still holds the old geometry (copied and zero-copy),
     * after success the new one, after a refusal the old one */
    for (int zc = 0; zc < 2; zc++) {
        for (int refuse = 0; refuse < 2; refuse++) {
            kms_t *k = mk(0, 64);
            exact_modes(k); k->allow_zc = zc;
            int ox0 = k->ox, oy0 = k->oy;
            T.early_commit = 0;
            if (refuse) T.crtc_errno = EINVAL;
            scan(k, 48, 32, true, zc ? zmem : -1, 0);
            T.crtc_errno = 0;
            settle(k);
            bool entry_old = T.entry_w == 96 && T.entry_h == 64 && T.entry_ox == ox0 && T.entry_oy == oy0 && !T.early_commit;
            bool after = refuse ? (k->mode.hdisplay == 96 && k->ox == ox0 && k->oy == oy0)
                                : (k->mode.hdisplay == 48 && k->mode.vdisplay == 32 && k->ox == 0 && k->oy == 0 &&
                                   (zc ? kms_zero_copy(k) : (kmw() == 48 && frame_diff(k, NULL, 0, 0, 0, 0) == 0)));
            CHECK(entry_old && after, "N-25 %s mode set %s: at SETCRTC entry the sink holds the old %dx%d +%d+%d; "
                  "afterwards %ux%u +%d+%d", zc ? "zero-copy" : "copied", refuse ? "refused" : "acknowledged",
                  T.entry_w, T.entry_h, T.entry_ox, T.entry_oy, k->mode.hdisplay, k->mode.vdisplay, k->ox, k->oy);
            done(k);
        }
    }
    /* N-22: zero-copy off releases the import; a copied on later does not keep it */
    {
        kms_t *k = mk(0, 64);
        exact_modes(k);
        scan(k, 48, 32, true, zmem, 0);
        CHECK(T.zc_live == 1, "N-22 zero-copy on: one import (%d)", T.zc_live);
        scan(k, 48, 32, false, -1, 0);
        CHECK(T.zc_live == 0, "N-22 zero-copy off acknowledged: the import is released (%d)", T.zc_live);
        k->allow_zc = false;
        scan(k, 48, 32, true, -1, 0);
        CHECK(T.zc_live == 0 && !kms_zero_copy(k), "N-22 copied on: no import (%d)", T.zc_live);
        done(k);
    }
}

/* ------------------------------------------------------------------ E-01: every event sequence up to length 3 */
/* Each run: a device with or without a cursor plane, up to three events, at most one injected refusal at one step,
 * the invariants I1-I4, I6, I7 after every step; then a recovery tail (refusals off, copied scanout on, a new visible
 * glyph, a move, settle) with the strict picture and plane state (I5), then close and the handle count (I6).
 * I8 (no crash, no memory error) is the ASan/UBSan build of the same run. */
enum { EV_DEFINE, EV_DEFINE_EMPTY, EV_HIDE, EV_SHOW, EV_MOVE, EV_OFF, EV_ON_SAME, EV_ON_REMODE, EV_RECENTRE, EV_ZC_ON,
       EV_ZC_FLIP, EV_DELIVER, EV_CLOSE, EV_N };
enum { F_NONE, F_SC2, F_CLR, F_MOVE, F_CCREATE, F_CMAP, F_CMMAP, F_REALLOC, F_FCREATE, F_CRTC, F_CRTC0, F_FLIP, F_ADDFB2, F_N };
static const char *const ev_name[EV_N] = { "define", "define-empty", "hide", "show", "move", "off", "on-same", "on-remode",
                                           "re-centre", "zc-on", "zc-slot-flip", "deliver-one", "close" };
static const char *const f_name[F_N] = { "-", "SetCursor2", "SetCursor(0)", "MoveCursor", "cursor CREATE", "cursor MAP",
                                         "cursor mmap", "realloc", "frame CREATE", "SETCRTC(fb)", "SETCRTC(0)", "PageFlip",
                                         "AddFB2" };
static const uint32_t G1[2 * 2] = { 0xff0000ffu, 0xff0000ffu, 0xff0000ffu, 0xff0000ffu };
static const uint32_t G2[3 * 3] = { 0xff00ff00u, 0xff00ff00u, 0xff00ff00u, 0xff00ff00u, 0xff00ff00u, 0xff00ff00u,
                                    0xff00ff00u, 0xff00ff00u, 0xff00ff00u };
static struct { bool on, visible; int x, y, g, flips_at_off; uint32_t zoff; } E;
static void e_fault(int f, bool on)
{
    int v = on ? 1 : 0;
    switch (f) {
    case F_SC2: T.setcursor2_errno = v ? EIO : 0; break;
    case F_CLR: T.clear_errno = v ? ENOMEM : 0; break;
    case F_MOVE: T.move_errno = v ? EIO : 0; break;
    case F_CCREATE: T.cursor_create_errno = v ? ENOMEM : 0; break;
    case F_CMAP: T.map_errno = v ? ENOSPC : 0; break;
    case F_CMMAP: T.mmap_fail = v; break;
    case F_REALLOC: T.realloc_fail = v; break;
    case F_FCREATE: T.frame_create_errno = v ? ENOMEM : 0; T.frame_create_skip = 0; break;
    case F_CRTC: T.crtc_errno = v ? EINVAL : 0; break;
    case F_CRTC0: T.crtc_off_errno = v ? ENOMEM : 0; break;
    case F_FLIP: T.flip_errno = v ? EINVAL : 0; break;
    case F_ADDFB2: T.addfb2_errno = v ? EINVAL : 0; break;
    }
}
static bool e_event(kms_t *k, int e)          /* false: the sink was closed */
{
    switch (e) {
    case EV_DEFINE:
        E.g ^= 1;
        kms_cursor(k, E.g ? G1 : G2, E.g ? 2 : 3, E.g ? 2 : 3, 0, 0, true, E.visible, E.x, E.y); break;
    case EV_DEFINE_EMPTY: kms_cursor(k, NULL, 2048, 2048, 0, 0, true, E.visible, E.x, E.y); break;
    case EV_HIDE: E.visible = false; kms_cursor(k, NULL, 1, 1, 0, 0, false, false, E.x, E.y); break;
    case EV_SHOW: E.visible = true; kms_cursor(k, NULL, 1, 1, 0, 0, false, true, E.x, E.y); break;
    case EV_MOVE: E.x = (E.x + 5) % 40; E.y = (E.y + 3) % 28; kms_cursor(k, NULL, 1, 1, 0, 0, false, E.visible, E.x, E.y); break;
    case EV_OFF: E.on = false; scan(k, (int)SW, (int)SH, false, -1, 0); E.flips_at_off = T.n_flip; break;
    case EV_ON_SAME: E.on = true; scan(k, (int)SW, (int)SH, true, -1, 0); break;
    case EV_ON_REMODE: E.on = true; if (SW == 48) scan(k, 64, 48, true, -1, 0); else scan(k, 48, 32, true, -1, 0); break;
    case EV_RECENTRE: E.on = true; if (SW == 56) scan(k, 64, 48, true, -1, 0); else scan(k, 56, 40, true, -1, 0); break;
    case EV_ZC_ON: E.on = true; E.zoff = 0; scan(k, 48, 32, true, zmem, 0); break;
    case EV_ZC_FLIP: E.on = true; E.zoff ^= 65536; scan(k, 48, 32, true, zmem, E.zoff); break;
    case EV_DELIVER: deliver_one(k); break;
    case EV_CLOSE: T.k = NULL; kms_close(k); munmap(T.mem, (size_t)SLOT * NSLOT); return false;
    }
    return true;
}
static int scanned_glyph_pixels(void)      /* glyph colours (r == 0, not black) cannot occur in the frame (r = 37y + 5) */
{
    uint32_t h = scan_handle();
    int n = 0;
    if (!h) return 0;
    for (int my = 0; my < (int)T.bh[h]; my++)
        for (int mx = 0; mx < (int)T.bw[h]; mx++) {
            uint32_t v = *(uint32_t *)(T.mem + (size_t)h * SLOT + (size_t)my * T.bpitch[h] + (size_t)mx * 4) & 0xffffff;
            n += v && !(v >> 16);
        }
    return n;
}
static int scanned_lit(void)
{
    uint32_t h = scan_handle();
    int n = 0;
    if (!h) return 0;
    for (int my = 0; my < (int)T.bh[h]; my++)
        for (int mx = 0; mx < (int)T.bw[h]; mx++)
            n += (*(uint32_t *)(T.mem + (size_t)h * SLOT + (size_t)my * T.bpitch[h] + (size_t)mx * 4) & 0xffffff) != 0;
    return n;
}
static const char *e_inv(kms_t *k, const char *lg, bool plane)
{
    if (!plane && T.bound) return "I1 a device without a plane has a bound cursor buffer";
    if (plane && scanned_glyph_pixels()) return "I1 a plane device shows glyph pixels in the copied frame";
    if (T.bound && bo_sum(T.bound) != T.bound_sum) return "I2 the bound cursor buffer changed while bound";
    if (!E.on && T.n_flip != E.flips_at_off) return "I3 a page flip after scanout off";
    if (!E.on && !T.nq && scanned_lit()) return "I3 the scanned copy is not black after off";
    if (E.on && !T.nq && k->mode_set && !k->zero_copy && scan_handle() && k->buf[k->front].fb != T.scan_fb)
        return "I4 the sink's front buffer is not the one the kernel scans";
    if (k->mode.hdisplay != T.ack_w || k->mode.vdisplay != T.ack_h)
        return "I9 the sink's mode is not the last one the kernel acknowledged";
    if (T.early_commit) return "I10 SETCRTC was entered with an unacknowledged mode already in the sink";
    if (live_cursor_handles() > 2) return "I6 more than two cursor handles";
    if (live_frame_handles() > 2) return "I6 more than two frame handles";
    /* KMS-ZC-FLIP-01 (L19, for the auditor's ruling): a page flip keeps the scanned fb and the pending one imported until
     * its event, and each slot of one mode keeps its import (made once); the bound is the sink's slot cache, not 1 */
    if (T.zc_live > (int)(sizeof(k->zc) / sizeof(k->zc[0]))) return "I6 more zero-copy imports than the slot cache holds";
    if (strstr(lg, "screen blanked") && scanned_lit() && !T.nq) return "I7 \"screen blanked\" while the screen is lit";
    if (plane && strstr(lg, "none drawn")) return "I7 \"none drawn\" on a plane device";
    if (plane && strstr(lg, "software cursor")) return "I7 \"software cursor\" on a plane device";
    if (strstr(lg, "the plane is cleared") && T.bound) return "I7 \"cleared\" while a buffer is bound";
    if (count_of(lg, "page flip:") > 1) return "I7 the flip error repeated within one call";
    return NULL;
}
static int e01_fail, e01_runs;
static void e01_report(bool plane, const int *seq, int len, int fpos, int f, int step, const char *what)
{
    e01_fail++;
    if (e01_fail > 25) return;
    printf("FAIL E-01 %s device:", plane ? "plane" : "no-plane");
    for (int i = 0; i < len; i++) printf(" %s%s", ev_name[seq[i]], i == fpos && f ? "[!]" : "");
    printf(" | refused: %s | at %s: %s\n", f ? f_name[f] : "-", step < 0 ? "tail" : ev_name[seq[step]], what);
}
static void e01_run(bool plane, const int *seq, int len, int fpos, int f)
{
    kms_t *k = mk(plane ? 0 : ENXIO, 64);
    exact_modes(k);
    memset(&E, 0, sizeof(E));
    E.on = true; E.visible = true; E.x = 10; E.y = 10;
    for (int i = 0; i < len; i++) {
        if (i == fpos) e_fault(f, true);
        log_begin();
        bool alive = e_event(k, seq[i]);
        const char *lg = log_end();
        if (i == fpos) e_fault(f, false);
        if (!alive) {                              /* closed: only the handles are left to check */
            uint32_t lc = live_cursor_handles();
            if (lc > (i == fpos && f == F_CLR ? 1u : 0u) || live_frame_handles() || T.zc_live)
                e01_report(plane, seq, len, fpos, f, i, "I6 handles left after close");
            return;
        }
        const char *bad = e_inv(k, lg, plane);
        if (bad) { e01_report(plane, seq, len, fpos, f, i, bad); done(k); return; }
    }
    /* recovery tail: no refusals; copied scanout 64x48 on, a new visible glyph G1 at 7,9, settle */
    log_begin();
    E.on = true; E.visible = true; E.x = 7; E.y = 9;
    scan(k, 64, 48, true, -1, 0);
    E.g = 0;
    e_event(k, EV_DEFINE);                         /* G1 */
    settle(k);
    const char *lg = log_end();
    const char *bad = e_inv(k, lg, plane);
    if (!bad) {
        if (plane && !(is_cursor_bo(T.bound) && bo_px(T.bound, 0, 0) == G1[0])) bad = "I5 the plane does not show the glyph";
        else if (plane && frame_diff(k, NULL, 0, 0, 0, 0)) bad = "I5 the copied frame is not the guest frame";
        else if (!plane && frame_diff(k, G1, 2, 2, 7, 9)) bad = "I5 the copied frame is not the guest frame with the glyph";
        else if (k->buf[k->front].fb != T.scan_fb) bad = "I4 the sink's front buffer is not the one the kernel scans";
        else if (kmw() != T.ack_w || kmh() != T.ack_h) bad = "I9 the scanned buffer is not of the acknowledged mode";
    }
    if (bad) { e01_report(plane, seq, len, fpos, f, -1, bad); done(k); return; }
    done(k);
    if (live_cursor_handles() || live_frame_handles() || T.zc_live) e01_report(plane, seq, len, fpos, f, -1, "I6 handles left after close");
}
/* each run in a child: a crash (I8) is reported with its sequence and the enumeration goes on */
static void e01_fork(bool plane, const int *seq, int len, int fpos, int f)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) { e01_fail = 0; e01_run(plane, seq, len, fpos, f); fflush(stdout); _exit(e01_fail ? 1 : 0); }
    int st = 0;
    waitpid(pid, &st, 0);
    e01_runs++;
    if (WIFEXITED(st) && WEXITSTATUS(st) == 1) e01_fail++;
    else if (!WIFEXITED(st) || WEXITSTATUS(st)) {
        char what[64];
        snprintf(what, sizeof(what), "I8 crashed (%s %d)", WIFSIGNALED(st) ? "signal" : "exit",
                 WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
        e01_report(plane, seq, len, fpos, f, -1, what);
    }
}
static int e01(const char *which)
{
    log_echo = false;
    int devnull = open("/dev/null", O_WRONLY);
    if (devnull >= 0) { dup2(devnull, 2); close(devnull); }   /* the sink's own lines; each step's are captured */
    for (int plane = 0; plane < 2; plane++) {
        if (which && strcmp(which, plane ? "plane" : "no-plane")) continue;
        int seq[3];
        for (int len = 1; len <= 3; len++) {
            int n = 1;
            for (int i = 0; i < len; i++) n *= EV_N;
            for (int c = 0; c < n; c++) {
                for (int i = 0, v = c; i < len; i++, v /= EV_N) seq[i] = v % EV_N;
                e01_fork(plane, seq, len, -1, F_NONE);
                for (int pos = 0; pos < len; pos++)
                    for (int f = 1; f < F_N; f++) e01_fork(plane, seq, len, pos, f);
            }
        }
    }
    printf("E-01: %d runs, %d failed\n", e01_runs, e01_fail);
    return e01_fail ? 1 : 0;
}

struct dump_call {
    kms_t *sink;
    const char *path;
    bool accepted;
};

static void *dump_call_on_loop(void *opaque)
{
    struct dump_call *call = opaque;
    call->accepted = kms_dump_front(call->sink, call->path);
    pthread_mutex_lock(&dump_gate.mutex);
    dump_gate.returned = true;
    pthread_cond_broadcast(&dump_gate.cv);
    pthread_mutex_unlock(&dump_gate.mutex);
    return NULL;
}

/* Caller holds dump_gate.mutex. The timeout is only a safety bound: the wait
 * ends as soon as the named event arrives. */
static bool dump_wait_flag(const bool *flag, unsigned seconds)
{
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += seconds;
    while (!*flag) {
        int rc = pthread_cond_timedwait(&dump_gate.cv, &dump_gate.mutex, &deadline);
        if (rc == ETIMEDOUT) break;
    }
    return *flag;
}

/* D-QDEV-KMS-DUMP-BLOCKS-BAR0: an output filesystem may block indefinitely.
 * A front-buffer capture has to return control before its file is opened, and
 * its completed P6 must retain the actual front pixels even if that KMS sink
 * and its backing are destroyed in the meantime. The kernel scanout model
 * supplies the independent pixel oracle; its pitch has 64 bytes of padding.
 * This is a deterministic memfd/DRM and file-boundary double, not a VM or GPU. */
static void test_dump_nonblocking(void)
{
    kms_t *k = mk(0, 64);
    char dir[] = "/tmp/qmac-kms-dump.XXXXXX";
    if (!mkdtemp(dir)) { CHECK(false, "dump fixture creates a temporary directory"); done(k); return; }
    char path[256];
    snprintf(path, sizeof(path), "%s/front.ppm", dir);
    CHECK(k->mode_set && !k->zero_copy && k->buf[k->front].pitch > MW * 4,
          "dump fixture has a copied front buffer with padded pitch");
    k->zero_copy = true;
    CHECK(!kms_dump_front(k, path), "zero-copy front has no KMS buffer to dump");
    k->zero_copy = false;
    k->mode_set = false;
    CHECK(!kms_dump_front(k, path), "unset mode has no KMS buffer to dump");
    k->mode_set = true;

    uint8_t expected[MW * MH * 3];
    for (int y = 0; y < MH; ++y) for (int x = 0; x < MW; ++x) {
        uint32_t rgb = scr_mode(k, x, y);
        size_t i = ((size_t)y * MW + x) * 3;
        expected[i] = rgb >> 16; expected[i + 1] = rgb >> 8; expected[i + 2] = rgb;
    }
    struct dump_call call = { .sink = k, .path = path };
    pthread_t caller;
    pthread_mutex_lock(&dump_gate.mutex);
    dump_gate.armed = true; dump_gate.entered = false; dump_gate.release = false; dump_gate.returned = false;
    pthread_mutex_unlock(&dump_gate.mutex);
    int rc = pthread_create(&caller, NULL, dump_call_on_loop, &call);
    if (rc) { CHECK(false, "dump fixture starts its caller (%d)", rc); done(k); rmdir(dir); return; }
    pthread_mutex_lock(&dump_gate.mutex);
    bool entered = dump_wait_flag(&dump_gate.entered, 2);
    bool returned = entered && dump_wait_flag(&dump_gate.returned, 1);
    pthread_mutex_unlock(&dump_gate.mutex);
    CHECK(entered, "dump reaches the intentionally held file-open boundary");
    CHECK(returned, "KMS dump returns control while its file output is held");
    if (returned) {
        /* A correct asynchronous job owns its snapshot, not k or its mapping. */
        memset(k->buf[k->front].map, 0, k->buf[k->front].size);
        done(k); k = NULL;
    }
    pthread_mutex_lock(&dump_gate.mutex);
    dump_gate.release = true; dump_gate.armed = false;
    pthread_cond_broadcast(&dump_gate.cv);
    pthread_mutex_unlock(&dump_gate.mutex);
    pthread_join(caller, NULL);
    CHECK(call.accepted, "the valid captured front is accepted");

    FILE *f = NULL;
    for (int n = 0; n < 3000 && !f; ++n) {
        f = fopen(path, "rb");
        if (!f) usleep(1000);
    }
    char header[64], actual_header[64];
    int header_len = snprintf(header, sizeof(header), "P6\n%d %d\n255\n", MW, MH);
    uint8_t actual[sizeof(expected)];
    bool pixels = f && fread(actual_header, 1, (size_t)header_len, f) == (size_t)header_len &&
        !memcmp(header, actual_header, (size_t)header_len) &&
        fread(actual, 1, sizeof(actual), f) == sizeof(actual) && !memcmp(actual, expected, sizeof(actual)) &&
        fgetc(f) == EOF;
    if (f) fclose(f);
    CHECK(pixels, "completed P6 contains the original front's exact RGB bytes and no padding");
    if (k) done(k);
    unlink(path); rmdir(dir);
}

/* M: the guest's mode changes between a centered copy and an exact zero-copy scanout (owner report 2026-12-05, VM 102:
 * 1440x1080 centered at +720+360 in 2880x1800 -> 1440x900 HiDPI = 2880x1800 exact; the cursor was seen only inside the
 * old rectangle).  Here at the fixture's scale: the connector has one mode, 96x64 (preferred); 64x48 is centered at
 * +16+8 (no exact mode), 96x64 is exact.  The plane cursor must sit 1:1 at the guest position plus the CURRENT
 * placement, anywhere in the mode, after each change. */
static uint32_t MG[16 * 16];
static void test_mode_switch(void)
{
    for (int i = 0; i < 16 * 16; i++) MG[i] = 0xff000000u | (uint32_t)(i * 2654435761u >> 8 & 0xffffff);
    kms_t *k = mk(0, 64);                          /* copied 64x48 centered in 96x64 */
    exact_modes(k);
    t_modes[0] = mode_of(MW, MH, true); t_nmodes = 1;
    scan(k, 64, 48, true, -1, 0); settle(k);
    kms_cursor(k, MG, 16, 16, 3, 4, true, true, 10, 10);
    CHECK(T.bound && T.mx == 26 && T.my == 18, "M-01 centered 64x48 at +16+8: the cursor at guest 10,10 is at 26,18 (%d,%d)",
          T.mx, T.my);
    static uint32_t full[MW * MH];                 /* (src holds only 64x48; the zero-copy path does not read pix) */
    kms_scanout(k, (const uint8_t *)full, MW, MH, MW * 4, true, zmem, 0);   /* the panel's own size: exact zero-copy */
    settle(k);
    CHECK(kms_zero_copy(k) && T.scan_fb >= 2000 && T.bound && T.mx == 10 && T.my == 10,
          "M-02 exact 96x64 zero-copy: the cursor re-placed at once, 1:1 at 10,10 (%d,%d), plane holding it (%u)", T.mx, T.my,
          T.bound);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 2, 2);
    bool tl = T.bound && T.mx == 2 && T.my == 2;
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 90, 60);
    CHECK(tl && T.bound && T.mx == 90 && T.my == 60,
          "M-03 exact: guest 2,2 and 90,60 (outside the old 16..80 x 8..56 rectangle) are at 2,2 and %d,%d, plane bound (%u)",
          T.mx, T.my, T.bound);
    scan(k, 64, 48, true, -1, 0); settle(k);       /* and back: centered copy */
    CHECK(!kms_zero_copy(k) && T.bound && T.mx == 90 + 16 && T.my == 60 + 8,
          "M-04 back to centered 64x48: the last pointer 90,60 re-placed at once with the new placement, 106,68 (%d,%d)",
          T.mx, T.my);
    kms_cursor(k, NULL, 16, 16, 3, 4, false, true, 60, 44);
    CHECK(T.bound && T.mx == 76 && T.my == 52, "M-04 centered: guest 60,44 at 76,52 (%d,%d)", T.mx, T.my);
    done(k);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--e01")) return e01(argc > 2 ? argv[2] : NULL);
    if (argc > 1 && !strcmp(argv[1], "--dump")) {
        test_dump_nonblocking();
        printf("%d checks, %d failed\n", checks, failures);
        return failures ? 1 : 0;
    }
    test_hw();
    test_sw();
    test_owner();
    test_r7();
    test_consult();
    test_mode_switch();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
