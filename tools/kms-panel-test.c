/* kms-panel-test - PANEL-HANDOVER-01 at the sink: several qdev-host instances on one --kms connector (kms-sink.c).
 *
 * The production kms-sink.c with the DRM doubles of tools/kms-cursor-test.c (included below), plus a model of DRM master
 * the doubles consult (KCT_MASTER_HOOK, KCT_SET_MASTER_HOOK, KCT_DROP_MASTER_HOOK).  Two sinks on one device are two
 * files (fds) of it.  No DRM device, GPU or guest is used: boundary doubles, not panel or E2E evidence.
 *
 * Contract sources (the oracle; not derived from kms-sink.c):
 *   - Linux drm_auth.c (v6.x-7.0) drm_setmaster_ioctl: EBUSY while another file is the device's master;
 *     drm_dropmaster_ioctl: EINVAL unless the caller is the current master.  drm_ioctl.c: SETCRTC, PAGE_FLIP, CURSOR,
 *     CURSOR2 are DRM_MASTER ioctls (EACCES for any other file); CREATE_DUMB, MAP_DUMB, ADDFB, GETCONNECTOR are not.
 *   - The owner interface (coordinator brief L84, v-aux #vaux-1796547242-3359829): "panel release" = flips stop, KMS
 *     output off, drmDropMaster, the guest keeps running with no output and its last frame is kept; "panel take" =
 *     drmSetMaster, a modeset to its own mode, the current frame presented again.
 *   - Coordination with DISP-SLEEP-HANDLER-01 (L80): a release wins over the guest's display sleep (no output while
 *     released whatever the guest does); a take presents even while the guest display sleeps (no surface: the mode lit
 *     black), without waiting for a guest frame.
 *
 *   KP-01 a standby sink records scanout, damage and cursor and issues no master-only ioctl
 *   KP-02 a take while another file holds master is refused (EBUSY); the holder keeps the panel
 *   KP-03 release: the cursor plane and the CRTC off, master dropped, the sink's buffers gone; then (release wins over
 *         sleep/wake) scanout off/on, damage and cursor issue no master-only ioctl
 *   KP-04 take by the other sink after the release: master, the recorded frame and cursor presented (master events in
 *         order: drop by the holder, then set by the taker)
 *   KP-05 the first sink takes the panel back: its current frame (not a stale one) and its cursor are presented
 *   KP-06 zero-copy: a release with a page flip in flight abandons it, releases the imports and lets the host fetch
 *         again; the late flip event is swallowed; the take scans the current slot directly again
 *   KP-07 take while the guest shows no surface (display asleep): the mode lit black, kms_mode reports it; the wake's
 *         frame is then shown
 *   KP-08 a take whose re-present is refused reports no mode; releasing again frees master so the previous owner can
 *         take the panel back (the rollback)
 *   KP-09 close: a standby sink issues no master-only ioctl and no DROP_MASTER; the owner's close drops master
 *   R2 (audit HOLD 20261206T094409Z): the release's refusals, by the acknowledged-terminal rules already in kms-sink.c
 *   (scanout_off / zc_off_or_park: a refused CRTC off keeps what is scanned and the producer's slots; cursor_clear: a
 *   refused clear keeps the bound buffer owned; kms-cursor-test.c N-05/N-06, H-15):
 *   KP-10 CRTC off refused (copy path; zero-copy with a flip in flight): the release fails, master, the scanned buffers
 *         and the slot in flight are kept, the host waits for that flip as before; released once off is acknowledged
 *   KP-11 (R3: the clear before success; audit R2 finding 3) cursor clear refused: the release fails before the CRTC
 *         off - master, the frame and the bound cursor buffer stay; released once a clear is acknowledged; a close
 *         while the clear is still refused does not destroy the bound buffer (H-15)
 *   KP-12 DROP_MASTER refused after the CRTC went off with a flip in flight: the release fails (master kept) and the
 *         host may fetch again (the zero-copy wait ended with the output)
 *   KP-13 (R3) two sinks, the next holder with no cursor of its own: a refused clear keeps the panel with the holder
 *         (the other's take EBUSY); once acknowledged, the other takes a plane that binds no buffer of the first
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

/* ------------------------------------------------------------------ the DRM master model */
struct kp_model {
    int holder;                 /* identity holding master; -1: none */
    int denied;                 /* master-only ioctls issued by an identity that does not hold master */
    int last;                   /* identity of the last admitted SETCRTC */
    int scan;                   /* identity whose fb the CRTC scans; -1 dark; -2 the console's saved fb */
    int refuse_set, refuse_set_errno;     /* identity whose SET_MASTER is refused, and the errno */
    int refuse_setcrtc;         /* identity whose SETCRTC with an fb is refused (EIO) */
    int nev;
    struct { char op; int id; } ev[128];  /* 'S' set, 's' set refused, 'D' drop, in order; 'x' (before an 'S'): the
                                           * set came while the process's control socket did not exist yet */
    int refuse_drop, refuse_drop_errno;   /* R2: identity whose DROP_MASTER is refused (it keeps master), and the errno */
    int refuse_crtc_off;        /* R3: identity whose SETCRTC with no fb (the CRTC off) is refused (EIO) */
    int refuse_cursor_clear;    /* R3: identity whose cursor plane clear (SetCursor with no buffer) is refused (ENOMEM) */
    int slow_setcrtc, slow_setcrtc_ms;    /* R5: identity whose SETCRTC with an fb takes this long (local work) */
};
static struct kp_model kp_local, *M = &kp_local;
static bool kp_shared;          /* identity = the process (panel-handover-test, one sink per process); else the file */
static int kp_ident(int fd) { return kp_shared ? (int)getpid() : fd; }
static void kp_ev(char op, int id) { if (M->nev < 128) { M->ev[M->nev].op = op; M->ev[M->nev].id = id; M->nev++; } }
static const char *kp_ctl_probe;   /* panel-handover-test: this process's control socket (kpt_ctl_probe) */
static void kp_reset(void)
{
    memset(M, 0, sizeof(*M));
    M->holder = M->last = M->scan = M->refuse_set = M->refuse_setcrtc = M->refuse_drop = -1;
    M->refuse_crtc_off = M->refuse_cursor_clear = M->slow_setcrtc = -1;
}
static int kp_master_hook(int fd, const char *op)
{
    int id = kp_ident(fd);
    if (M->holder != id) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); return EACCES; }
    if (!strcmp(op, "setcrtc") && M->slow_setcrtc == id) usleep((useconds_t)M->slow_setcrtc_ms * 1000);
    if (!strcmp(op, "setcrtc") && M->refuse_setcrtc == id) return EIO;
    if (!strcmp(op, "crtc-off") && M->refuse_crtc_off == id) return EIO;
    if (!strcmp(op, "cursor-clear") && M->refuse_cursor_clear == id) return ENOMEM;
    M->last = id;
    return 0;
}
static int kp_set_master(int fd)
{
    int id = kp_ident(fd);
    if (M->refuse_set == id) { kp_ev('s', id); return M->refuse_set_errno; }
    if (M->holder != -1 && M->holder != id) { kp_ev('s', id); return EBUSY; }
    M->holder = id;
    if (kp_ctl_probe && access(kp_ctl_probe, F_OK) != 0) kp_ev('x', id);   /* master before its control socket existed */
    kp_ev('S', id);
    return 0;
}
static int kp_drop_master(int fd)
{
    int id = kp_ident(fd);
    if (M->holder != id) return EINVAL;
    if (M->refuse_drop == id) return M->refuse_drop_errno;   /* refused: the file still holds master */
    M->holder = -1;
    kp_ev('D', id);
    return 0;
}
static void kp_setcrtc(uint32_t fb) { M->scan = !fb ? -1 : fb == 777 ? -2 : M->last; }
#define KCT_MASTER_HOOK(fd, op) kp_master_hook(fd, op)
#define KCT_SET_MASTER_HOOK(fd) kp_set_master(fd)
#define KCT_DROP_MASTER_HOOK(fd) kp_drop_master(fd)
#define KCT_SETCRTC_HOOK(fb, m) kp_setcrtc(fb)
#ifdef KPT_LIB
#define KCT_DEVICE_MEMORY 1
#endif
#define main unrun_kms_cursor_main
#include "kms-cursor-test.c"
#undef main

/* ------------------------------------------------------------------ fixture */
/* a second file of the same device, the same connector and CRTC, opened standby (as kms_open_standby leaves it) */
static kms_t *mk_peer(const kms_t *a)
{
    kms_t *b = g_new0(kms_t, 1);
    b->fd = dup(T.fd); b->zc_memfd = -1; b->zc_dmabuf = -1; b->allow_zc = a->allow_zc;
    b->crtc_id = CRTC; b->conn_id = 1; snprintf(b->conn_name, sizeof(b->conn_name), "Test-1");
    b->mode = a->mode;
    b->standby = true;
    return b;
}
/* the owner sink: built as the cursor test builds it, master given to its file, then the frame presented */
static kms_t *mk_owner(void)
{
    kp_reset();
    kms_t *k = mk_ex(0, 64, false);
    M->holder = k->fd;
    return k;
}
static void present(kms_t *k) { kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0); settle(k); }
/* the kernel scans one of k's frame buffers (copied or zero-copy) */
static bool scans(const kms_t *k)
{
    if (!T.scan_fb) return false;
    for (int i = 0; i < 2; i++) if (k->buf[i].fb && T.scan_fb == k->buf[i].fb) return true;
    for (int i = 0; i < ZC_N; i++) if (k->zc[i].used && T.scan_fb == k->zc[i].fb) return true;
    return false;
}
static int black_px(void)               /* pixels of the scanned mode that are not black */
{
    int bad = 0;
    for (int y = 0; y < kmh(); y++) for (int x = 0; x < kmw(); x++) bad += scr_mode(NULL, x, y) != 0;
    return bad;
}
static void kp_fire_idle(kms_t *k) { if (k->zc_ready_idle) { g_source_remove(k->zc_ready_idle); zc_ready_cb(k); } }
static int kp_ready;
static void kp_count_ready(void *ctx) { (void)ctx; kp_ready++; }
static uint32_t G[8 * 8];

#ifndef KPT_LIB
/* ------------------------------------------------------------------ cases */
static void test_two_sinks(void)
{
    for (int i = 0; i < 64; i++) G[i] = 0xff00ff00u;
    kms_t *a = mk_owner();
    present(a);
    kms_cursor(a, G, 8, 8, 1, 1, true, true, 5, 6);
    CHECK(scans(a) && frame_diff(a, NULL, 0, 0, 0, 0) == 0 && T.bound != 0, "KP-00 fixture: A shows its frame and cursor");

    /* KP-01 */
    kms_t *b = mk_peer(a);
    int flips = T.n_flip, s2 = T.n_setcursor2;
    bool wait = kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    kms_update(b, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    kms_cursor(b, G, 8, 8, 2, 2, true, true, 9, 9);
    CHECK(!wait && M->denied == 0 && !kms_is_owner(b) && !b->mode_set, "KP-01 a standby sink records the scanout, damage "
          "and cursor without a master-only ioctl (denied %d, fetch wait %d)", M->denied, wait);
    CHECK(scans(a) && T.n_flip == flips && T.n_setcursor2 == s2, "KP-01 the holder's picture and cursor are untouched");

    /* KP-02 */
    int r = kms_take(b);
    CHECK(r == -EBUSY && !kms_is_owner(b) && M->holder == a->fd && scans(a),
          "KP-02 take while A holds master: -EBUSY (%d), B stays standby, A keeps the panel", r);

    /* KP-03 */
    int nev0 = M->nev;
    r = kms_release(a);
    CHECK(r == 0 && !kms_is_owner(a) && M->holder == -1, "KP-03 release: master dropped (%d)", r);
    CHECK(T.scan_fb == 0 && T.bound == 0, "KP-03 release: the CRTC is off (fb %u) and the cursor plane clear (bo %u)",
          T.scan_fb, T.bound);
    CHECK(!a->mode_set && !a->buf[0].fb && !a->buf[1].fb, "KP-03 release: no frame buffer of the sink is kept");
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);   /* the guest display sleeps */
    wait = kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* ... and wakes */
    kms_update(a, (const uint8_t *)src, SW * 4, 0, 0, 4, 4);
    kms_cursor(a, NULL, 0, 0, 0, 0, false, true, 11, 12);
    CHECK(!wait && M->denied == 0 && T.scan_fb == 0, "KP-03 released: sleep, wake, damage and cursor issue no master-only "
          "ioctl and light nothing (denied %d)", M->denied);

    /* KP-04 */
    fill_src(0x5a5a5a);
    r = kms_take(b);
    kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* the host presents its current scanout */
    settle(b);
    uint32_t w = 0, h = 0, hz = 0;
    bool lit = kms_mode(b, &w, &h, &hz);
    CHECK(r == 0 && kms_is_owner(b) && M->holder == b->fd, "KP-04 B takes the panel (%d)", r);
    CHECK(lit && w == MW && h == MH && hz == 60, "KP-04 kms_mode reports B's mode %ux%u@%u", w, h, hz);
    CHECK(scans(b) && frame_diff(b, NULL, 0, 0, 0, 0) == 0, "KP-04 B's current frame is on the panel");
    CHECK(T.bound != 0 && T.s2_crtc == CRTC && T.s2_hx == 2 && T.s2_hy == 2, "KP-04 B's cursor (recorded while standby) "
          "is on the plane");
    CHECK(M->nev >= nev0 + 2 && M->ev[nev0].op == 'D' && M->ev[nev0].id == a->fd && M->ev[M->nev - 1].op == 'S' &&
          M->ev[M->nev - 1].id == b->fd, "KP-04 order: A dropped master before B set it");
    CHECK(M->denied == 0, "KP-04 no master-only ioctl by a file without master (denied %d)", M->denied);

    /* KP-05 */
    r = kms_release(b);
    fill_src(0x123456);
    int r2 = kms_take(a);
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(a);
    CHECK(r == 0 && r2 == 0 && kms_is_owner(a) && !kms_is_owner(b) && M->holder == a->fd,
          "KP-05 B releases (%d), A takes back (%d)", r, r2);
    CHECK(scans(a) && frame_diff(a, NULL, 0, 0, 0, 0) == 0, "KP-05 A presents its current frame, not the one before "
          "the release");
    CHECK(T.bound != 0 && T.s2_hx == 1 && T.s2_hy == 1, "KP-05 A's cursor is on the plane again");

    /* KP-09 */
    int ev = M->nev;
    T.k = a;
    kms_close(b);
    CHECK(M->denied == 0 && M->nev == ev && M->holder == a->fd && scans(a), "KP-09 closing a standby sink: no master-only "
          "ioctl, no DROP_MASTER, the owner keeps the panel");
    done(a);
    CHECK(M->holder == -1 && M->nev == ev + 1 && M->ev[ev].op == 'D', "KP-09 closing the owner drops master");
}

static void test_zero_copy(void)
{
    kms_t *a = mk_owner();
    a->allow_zc = true;
    t_modes[0] = mode_of(64, 48, true); t_nmodes = 1;
    int pfd = memfd_create("kms-panel-test-slots", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (pfd < 0 || ftruncate(pfd, 2 * 16384) < 0) { perror("memfd"); exit(2); }
    kp_ready = 0;
    kms_set_fetch_ready(a, kp_count_ready, NULL);
    kms_scanout(a, NULL, 64, 48, 256, true, pfd, 0); settle(a); kp_fire_idle(a);
    bool zc = kms_zero_copy(a) && scans(a);
    bool blocked = kms_scanout(a, NULL, 64, 48, 256, true, pfd, 16384);   /* a page flip to slot 1 in flight */
    CHECK(zc && blocked && a->zc_pend, "KP-06 fixture: zero-copy, a page flip in flight, the host waits for it");
    kp_ready = 0;
    int r = kms_release(a);
    kp_fire_idle(a);
    CHECK(r == 0 && T.scan_fb == 0 && T.zc_live == 0 && !kms_zero_copy(a), "KP-06 release: CRTC off, imports released "
          "(%d live)", T.zc_live);
    CHECK(kp_ready == 1, "KP-06 release: the host may fetch again (fetch_ready %d)", kp_ready);
    settle(a);                                     /* the abandoned flip's completion arrives now */
    CHECK(T.scan_fb == 0 && !a->zc_scan && !a->flip_pending, "KP-06 the late flip event is swallowed");
    blocked = kms_scanout(a, NULL, 64, 48, 256, true, pfd, 16384);
    CHECK(!blocked && M->denied == 0, "KP-06 released: a new slot is recorded, no wait, no master-only ioctl");
    r = kms_take(a);
    blocked = kms_scanout(a, NULL, 64, 48, 256, true, pfd, 16384);
    CHECK(r == 0 && kms_zero_copy(a) && scans(a) && T.scan_fb >= 2000 && !blocked, "KP-06 take: the current slot is "
          "scanned directly again (fb %u)", T.scan_fb);
    t_nmodes = 0;
    done(a);
    close(pfd);
}

static void test_asleep_and_rollback(void)
{
    kms_t *a = mk_owner();
    present(a);
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, false, -1, 0);   /* A's guest display sleeps (L80) */
    kms_t *b = mk_peer(a);
    kms_scanout(b, NULL, 0, 0, 0, false, -1, 0);                            /* B's guest shows no surface either */
    kms_release(a);

    /* KP-07 */
    int r = kms_take(b);
    kms_scanout(b, NULL, 0, 0, 0, false, -1, 0);                            /* the host presents what it has: nothing */
    bool lit = kms_blank(b);
    settle(b);
    uint32_t w = 0, h = 0, hz = 0;
    bool mode = kms_mode(b, &w, &h, &hz);
    CHECK(r == 0 && lit && mode && w == MW && h == MH && scans(b), "KP-07 take with no surface: the mode %ux%u@%u is "
          "lit (scanned %d)", w, h, hz, scans(b));
    CHECK(black_px() == 0, "KP-07 ... black (%d pixels not black)", black_px());
    fill_src(0x0f0f0f);
    kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);     /* the guest wakes: its frame */
    settle(b);
    CHECK(scans(b) && frame_diff(b, NULL, 0, 0, 0, 0) == 0, "KP-07 the wake's frame is shown");

    /* KP-08 */
    kms_release(b);
    M->refuse_setcrtc = a->fd;
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);     /* recorded while standby */
    r = kms_take(a);
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    mode = kms_mode(a, &w, &h, &hz);
    CHECK(r == 0 && !mode && T.scan_fb == 0, "KP-08 a take whose mode set is refused reports no mode (dark panel)");
    int r2 = kms_release(a);
    M->refuse_setcrtc = -1;
    int r3 = kms_take(b);
    kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(b);
    CHECK(r2 == 0 && M->holder == b->fd && r3 == 0 && scans(b) && frame_diff(b, NULL, 0, 0, 0, 0) == 0,
          "KP-08 the failed taker releases master and the previous owner takes the panel back with its frame");
    T.k = b;
    kms_close(a);
    T.k = NULL;
    kms_close(b);
    munmap(T.mem, (size_t)SLOT * NSLOT);
    CHECK(M->denied == 0, "KP-08 no master-only ioctl by a file without master in the whole sequence (%d)", M->denied);
}

/* R2 (audit HOLD 20261206T094409Z findings 4-6): the release's refusals keep the acknowledged-terminal rules of
 * scanout_off / zc_off_or_park (a refused CRTC off keeps the scanned buffers, the slot in flight and master) and of
 * cursor_clear (a refused clear keeps the bound cursor buffer owned until a clear is acknowledged), and a refused
 * DROP_MASTER keeps the guest's frames flowing */
static void zc_fixture(kms_t **pa, int *ppfd)
{
    kms_t *a = mk_owner();
    a->allow_zc = true;
    t_modes[0] = mode_of(64, 48, true); t_nmodes = 1;
    int pfd = memfd_create("kms-panel-test-slots", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (pfd < 0 || ftruncate(pfd, 2 * 16384) < 0) { perror("memfd"); exit(2); }
    kms_set_fetch_ready(a, kp_count_ready, NULL);
    kms_scanout(a, NULL, 64, 48, 256, true, pfd, 0); settle(a); kp_fire_idle(a);
    kms_scanout(a, NULL, 64, 48, 256, true, pfd, 16384);   /* a page flip to slot 1 in flight */
    *pa = a; *ppfd = pfd;
}
static void test_release_refusals(void)
{
    /* KP-10 copy path */
    kms_t *a = mk_owner();
    present(a);
    uint32_t fb0 = T.scan_fb;
    T.crtc_off_errno = EIO;
    int r = kms_release(a);
    CHECK(r < 0 && kms_is_owner(a) && M->holder == a->fd, "KP-10 copy: CRTC off refused (EIO): the release fails (%d), "
          "A still holds master", r);
    CHECK(T.scan_fb == fb0 && scans(a) && a->mode_set && a->buf[0].fb && a->buf[1].fb, "KP-10 copy: its frame buffers "
          "are kept and still scanned (fb %u)", T.scan_fb);
    fill_src(0x333333);
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(a);
    CHECK(scans(a) && frame_diff(a, NULL, 0, 0, 0, 0) == 0, "KP-10 copy: the guest's next frame is still shown");
    T.crtc_off_errno = 0;
    r = kms_release(a);
    CHECK(r == 0 && !kms_is_owner(a) && T.scan_fb == 0 && M->holder == -1, "KP-10 copy: released once the CRTC off is "
          "acknowledged (%d)", r);
    done(a);

    /* KP-10 zero-copy, a page flip in flight */
    int pfd;
    zc_fixture(&a, &pfd);
    uint32_t fb = T.scan_fb;
    int live = T.zc_live;
    bool pend = a->zc_pend != 0;
    kp_ready = 0;
    T.crtc_off_errno = EIO;
    r = kms_release(a);
    kp_fire_idle(a);
    CHECK(pend && r < 0 && kms_is_owner(a) && M->holder == a->fd && T.scan_fb == fb && T.zc_live == live && a->zc_pend &&
          kp_ready == 0, "KP-10 zero-copy: CRTC off refused with a flip in flight: the release fails (%d), master kept, "
          "the scanned import and the slot in flight kept (%d of %d live), the host still waits (fetch_ready %d)", r,
          T.zc_live, live, kp_ready);
    settle(a);                                     /* the flip in flight completes */
    CHECK(kp_ready == 1 && !a->zc_pend && scans(a), "KP-10 zero-copy: the flip completes on screen and lets the host "
          "fetch (fetch_ready %d)", kp_ready);
    T.crtc_off_errno = 0;
    r = kms_release(a);
    CHECK(r == 0 && T.scan_fb == 0 && T.zc_live == 0 && M->holder == -1, "KP-10 zero-copy: released once the CRTC off is "
          "acknowledged (%d, %d live)", r, T.zc_live);
    t_nmodes = 0;
    done(a);
    close(pfd);

    /* KP-11 (R3, audit R2 finding 3: the clear before success) a refused cursor clear fails the release before anything
     * else: master, the output, the frame and the cursor stay; released once a clear is acknowledged */
    for (int i = 0; i < 64; i++) G[i] = 0xff00ff00u;
    a = mk_owner();
    present(a);
    kms_cursor(a, G, 8, 8, 1, 1, true, true, 5, 6);
    uint32_t h1 = T.bound, sum1 = T.bound_sum, fbc = T.scan_fb;
    T.clear_errno = ENOMEM;
    r = kms_release(a);
    CHECK(is_cursor_bo(h1) && r < 0 && kms_is_owner(a) && M->holder == a->fd && T.scan_fb == fbc && scans(a) &&
          T.bound == h1 && bo_sum(h1) == sum1 && T.destroyed[h1] == 0, "KP-11 cursor clear refused (ENOMEM): the release "
          "fails (%d) before the CRTC off; A keeps master, its frame (fb %u) and its cursor (buffer %u)", r, T.scan_fb,
          T.bound);
    T.clear_errno = 0;
    r = kms_release(a);
    CHECK(r == 0 && !kms_is_owner(a) && M->holder == -1 && T.scan_fb == 0 && T.bound == 0, "KP-11 released once the "
          "clear is acknowledged (%d): the plane binds nothing (%u)", r, T.bound);
    done(a);

    /* KP-11 close after a refused release, the clear still refused */
    a = mk_owner();
    present(a);
    kms_cursor(a, G, 8, 8, 1, 1, true, true, 5, 6);
    h1 = T.bound;
    T.clear_errno = ENOMEM;
    r = kms_release(a);
    int den = M->denied;
    done(a);
    CHECK(is_cursor_bo(h1) && r < 0 && T.destroyed[h1] == 0 && M->denied == den, "KP-11 close of the owner whose release "
          "failed (%d), the clear still refused: the still-bound buffer %u is not destroyed (its handle goes with the "
          "file, as H-15)", r, h1);
    T.clear_errno = 0;

    /* KP-13 (R3, audit R2 finding 3) two sinks: the next holder has no cursor of its own (absent).  A refused clear keeps
     * the panel with A (B's take is refused); once the clear is acknowledged B takes a plane that binds nothing */
    a = mk_owner();
    present(a);
    kms_cursor(a, G, 8, 8, 1, 1, true, true, 5, 6);
    h1 = T.bound;
    kms_t *b = mk_peer(a);
    kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* B's guest frame, no cursor */
    T.clear_errno = ENOMEM;
    r = kms_release(a);
    int rb = kms_take(b);
    CHECK(r < 0 && kms_is_owner(a) && M->holder == a->fd && scans(a) && T.bound == h1 && rb == -EBUSY && !kms_is_owner(b),
          "KP-13 refused clear: A's release fails (%d) and A keeps the panel with its cursor (%u); B's take is refused (%d)",
          r, T.bound, rb);
    T.clear_errno = 0;
    r = kms_release(a);
    rb = kms_take(b);
    kms_scanout(b, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(b);
    CHECK(r == 0 && rb == 0 && kms_is_owner(b) && scans(b) && T.bound == 0 && M->denied == 0, "KP-13 clear acknowledged: "
          "A released (%d), B took (%d) and shows its frame; the plane binds no buffer of A's (%u)", r, rb, T.bound);
    T.k = b;
    kms_close(a);
    done(b);

    /* KP-12 DROP_MASTER refused after the output went off, a page flip in flight */
    zc_fixture(&a, &pfd);
    kp_ready = 0;
    M->refuse_drop = a->fd; M->refuse_drop_errno = EACCES;
    r = kms_release(a);
    kp_fire_idle(a);
    CHECK(r < 0 && kms_is_owner(a) && M->holder == a->fd && T.scan_fb == 0 && kp_ready == 1, "KP-12 DROP_MASTER refused "
          "(EACCES): the release fails (%d), A still holds master, the CRTC is off and the host may fetch again "
          "(fetch_ready %d)", r, kp_ready);
    settle(a);
    M->refuse_drop = -1;
    r = kms_release(a);
    CHECK(r == 0 && !kms_is_owner(a) && M->holder == -1, "KP-12 released once the drop is accepted (%d)", r);
    t_nmodes = 0;
    done(a);
    close(pfd);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_two_sinks();
    test_zero_copy();
    test_asleep_and_rollback();
    test_release_refusals();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
#else
/* ------------------------------------------------------------------ library for tools/panel-handover-test.c */
/* the model in shared memory (one identity per process): call before the instances fork */
struct kp_model *kpt_shared_init(void)
{
    void *m = mmap(NULL, sizeof(struct kp_model), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); exit(2); }
    M = m; kp_shared = true;
    kp_reset();
    return M;
}
/* R2: the path of this process's control socket; a SET_MASTER granted while it does not exist records 'x' */
void kpt_ctl_probe(const char *path) { kp_ctl_probe = path; }
/* a sink opened standby, in this process: the device memory is a memfd of its own, the sink's file a pipe that never
 * polls readable (so a real main loop never reads the memfd as DRM events; no flip completion is ever delivered) */
kms_t *kpt_sink(void)
{
    memset(&T, 0, sizeof(T));
    t_nmodes = 0;
    T.capw = T.caph = 64; T.ack_w = MW; T.ack_h = MH;
    T.fd = memfd_create("panel-handover-device", MFD_CLOEXEC);
    if (T.fd < 0 || ftruncate(T.fd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); exit(2); }
    T.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, T.fd, 0);
    if (T.mem == MAP_FAILED) { perror("mmap"); exit(2); }
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) { perror("pipe"); exit(2); }
    kms_t *k = g_new0(kms_t, 1);
    k->fd = p[0];                                 /* p[1] stays open: never readable */
    k->zc_memfd = -1; k->zc_dmabuf = -1; k->allow_zc = false;
    k->crtc_id = CRTC; k->conn_id = 1; snprintf(k->conn_name, sizeof(k->conn_name), "Test-1");
    k->mode.hdisplay = MW; k->mode.vdisplay = MH; k->mode.vrefresh = 60;
    k->standby = true;
    return k;
}
#endif
