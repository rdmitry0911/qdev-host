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
 *   KP-14 L177 KMS-NOPROBE-01 R2 (audit REWORK 20261224T182926Z), the primary sink's cold start: opened standby on a
 *         named connector with a CRTC and no modes (kms_probe keeps such a connector, its read made without master,
 *         k->mode zero); the monitor then connects - the kernel knows it connected, its modes come only with a forced
 *         probe by the current master (kms-cursor-test.c t_unprobed).  After the take and a scanout: the monitor's
 *         preferred mode acknowledged and the guest frame on it.  Oracle: the owner interface above ("panel take" =
 *         drmSetMaster, a modeset to its own mode, the current frame presented again); Linux drm_mode_getconnector
 *         (fill_modes only for count_modes 0 from the current master).
 *   KP-15 L178 OUTPUT-OFF-ASLEEP, kms_sleep in the copy path: refused - lit black, both frame buffers kept; accepted -
 *         the CRTC off, so the monitor may sleep, master stays, damage and cursor meanwhile light nothing; the wake is
 *         one mode set with the guest's frame.  Nothing done while a scanout is on and for a standby sink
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
    /* L118 U5 PANEL-LEASE-01: the card's other display objects and DRM leases (drm_lease.c).  CRTCs 37 (the sink's), 39,
     * 41 with their own primary/cursor planes 50/60, 56/62, 58/-; connectors 1 eDP-1 (the sink's), 2 HDMI-A-1, 3 DP-1,
     * one encoder each (possible CRTCs 0b001, 0b111, 0b010). */
    int universal;              /* the sink file's DRM_CLIENT_CAP_UNIVERSAL_PLANES (ATOMIC sets it too) */
    int universal_at_lease;     /* its value when the last CREATE_LEASE ran */
    int nlease;
    struct { uint32_t lessee; int lessor; uint32_t obj[8]; int nobj; bool revoked, gone; } lease[8];
    uint32_t next_lessee;
    uint32_t lit[2];            /* the fb CRTC 39 / 41 scans (0: dark), the kernel side */
    int refuse_lease_errno, refuse_revoke_errno;
    uint32_t refuse_off_crtc;   /* the lessor's SETCRTC off of this CRTC is refused (EIO) */
    int relight_in_revoke;      /* the lessee lights its CRTC again just before the revoke lands (the window) */
    int nlev;
    struct { char op; uint32_t id; } lev[64];   /* 'L' lease made (lessee), 'O' a leased CRTC off by the lessor (crtc),
                                                 * 'X' the lessee lit it again (crtc), 'R' revoked (lessee), 'P' the
                                                 * sink's own CRTC off, 'D' master dropped (identity) */
    uint32_t refuse_off_after_revoke;   /* U5 R2: from a revoke on, the lessor's off of this CRTC is refused (EIO) */
    /* L124 QDEVHOST-PANEL-BAR0-01: the kernel's wait for a modeset lock another DRM client holds (stand, boot series
     * 03-09: GETCRTC and OBJ_GETPROPERTIES of the take waited 3.6-32 s in drm_modeset_lock behind the fbdev client's DP
     * hotplug probe).  Identity slow_id (-2: any): its SET_MASTER takes slow_set_master_ms; its ioctl latch_op
     * (KP_LATCH_*) stops until the test opens the latch (latch_release; one-shot), latch_entered says it is there, and
     * every master-only ioctl of that identity meanwhile (necessarily from another thread of it) counts in
     * during_latch */
    int slow_id, slow_set_master_ms;
    int latch_op, latch_entered, latch_release, during_latch;
    /* L124 D-U6B-ORPHAN-TERMINAL R4: the thread that issued the last leased-CRTC off.  Last: tools/panel-handover-test.c
     * mirrors the fields above (its shared model) */
    pid_t off_tid;
    /* R5 (QMAC 20261208T151949Z finding 2): lessee ids as drm_lease.c allocates them - idr_alloc(lessor's lessee_idr,
     * 1, 0): the lowest id no lessee holds, an id freed when its lessee is destroyed (gone); otherwise ever-increasing.
     * gone_in_create: this lessee's file closes inside the next CREATE_LEASE, before its id is allocated (between the
     * request's liveness query and the grant) */
    int idr_ids;
    uint32_t gone_in_create;
};
/* KP_LATCH_DROP_DONE (take-present R7): right after DROP_MASTER's outcome - dropped (the holder changed) or refused.
 * L124 D-KMS-OPEN-BEFORE-VFU R8: KP_LATCH_PROBE in the card's open (after the open's implicit master, before the
 * caller's drop); KP_LATCH_PROBE_CONN in the probe's first GETCONNECTOR (after the drop: the laptop's 16-27 s wait) */
enum { KP_LATCH_NONE, KP_LATCH_GETCRTC, KP_LATCH_SET_MASTER, KP_LATCH_CRTC_OFF, KP_LATCH_LEASE, KP_LATCH_SETCRTC,
       KP_LATCH_DROP_DONE, KP_LATCH_PROBE, KP_LATCH_PROBE_CONN };
static struct kp_model kp_local, *M = &kp_local;
static bool kp_shared;          /* identity = the process (panel-handover-test, one sink per process); else the file */
static int kp_ident(int fd) { return kp_shared ? (int)getpid() : fd; }
/* L124 D-KMS-OPEN-BEFORE-VFU R9: a slot of an event log is reserved by compare-and-swap on its count (never past cap; -1
 * full), as panel-handover-test.c's order markers (mark_ev) reserve theirs: writers in several processes (the shared
 * model) or threads lose no entry.  The id is written first and the op last (an atomic store): a reader that scans the
 * count sees a reserved slot as op 0 until it is written (the log is zeroed when it is reset), which matches no event.
 * One writer at a time (kms-panel-test itself): the same entries in the same order as before */
static int kp_slot(int *count, int cap)
{
    int n = __atomic_load_n(count, __ATOMIC_SEQ_CST);
    do { if (n >= cap) return -1; } while (!__atomic_compare_exchange_n(count, &n, n + 1, false, __ATOMIC_SEQ_CST,
                                                                        __ATOMIC_SEQ_CST));
    return n;
}
static void kp_ev(char op, int id)
{
    int i = kp_slot(&M->nev, 128);
    if (i < 0) return;
    M->ev[i].id = id;
    __atomic_store_n(&M->ev[i].op, op, __ATOMIC_SEQ_CST);
}
static void kp_lev(char op, uint32_t id)
{
    int i = kp_slot(&M->nlev, 64);
    if (i < 0) return;
    M->lev[i].id = id;
    __atomic_store_n(&M->lev[i].op, op, __ATOMIC_SEQ_CST);
}
static const char *kp_ctl_probe;   /* panel-handover-test: this process's control socket (kpt_ctl_probe) */
/* PANEL-LEASE-FOREIGN-PLANES-02: the card's planes beyond the CRTCs' own (as the A16's DPU virtual planes: any plane
 * can drive any CRTC; debugfs 20261227T202007Z) - 64 an overlay and 70 a cursor-type plane that is no CRTC's
 * crtc->cursor, both possible on every CRTC - and what other masters left bound (fb 4321, no owner file).  Kept per
 * process (panel-handover-test's instances each see none bound). */
struct kp_planes {
    int atomic;                 /* the sink file's DRM_CLIENT_CAP_ATOMIC */
    uint32_t bound[128];        /* plane id -> the CRTC another master left it on (0: none) */
    int disable_errno;          /* refuse the disable-only commit (after its checks) */
    int n_disable, n_disable_ok, other_commit, at_lev;   /* at_lev: M->nlev when the last disable was acknowledged */
};
static struct kp_planes KPL;
static void kp_reset(void)
{
    memset(M, 0, sizeof(*M));
    memset(&KPL, 0, sizeof(KPL));
    M->holder = M->last = M->scan = M->refuse_set = M->refuse_setcrtc = M->refuse_drop = -1;
    M->refuse_crtc_off = M->refuse_cursor_clear = M->slow_setcrtc = -1;
    M->slow_id = -1;
}
/* L124 PANEL-BAR0-01: the lock wait of one ioctl of identity id */
static bool kp_slow_id(int id) { return M->slow_id == id || M->slow_id == -2; }
static void kp_slow(int id, int ms) { if (ms > 0 && kp_slow_id(id)) usleep((useconds_t)ms * 1000); }
static bool kp_latched(int id)
{
    return kp_slow_id(id) && __atomic_load_n(&M->latch_entered, __ATOMIC_SEQ_CST) &&
           !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST);
}
static void kp_latch(int id, int op)
{
    if (__atomic_load_n(&M->latch_op, __ATOMIC_SEQ_CST) != op || !kp_slow_id(id)) return;
    __atomic_store_n(&M->latch_op, KP_LATCH_NONE, __ATOMIC_SEQ_CST);      /* one-shot */
    __atomic_store_n(&M->latch_entered, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < 2000 && !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST); i++) usleep(10000);   /* 20 s cap */
}
static void kp_getcrtc(int fd) { kp_latch(kp_ident(fd), KP_LATCH_GETCRTC); }
#define KCT_GETCRTC_HOOK(fd) kp_getcrtc(fd)
static int kp_master_hook(int fd, const char *op)
{
    int id = kp_ident(fd);
    if (kp_latched(id)) __atomic_fetch_add(&M->during_latch, 1, __ATOMIC_SEQ_CST);
    if (M->holder != id) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); return EACCES; }
    if (!strcmp(op, "crtc-off")) kp_latch(id, KP_LATCH_CRTC_OFF);
    if (!strcmp(op, "setcrtc")) kp_latch(id, KP_LATCH_SETCRTC);   /* L118: a mode set waiting in drm_modeset_lock */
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
    if (kp_latched(id)) __atomic_fetch_add(&M->during_latch, 1, __ATOMIC_SEQ_CST);
    kp_slow(id, M->slow_set_master_ms);
    kp_latch(id, KP_LATCH_SET_MASTER);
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
    if (kp_latched(id)) __atomic_fetch_add(&M->during_latch, 1, __ATOMIC_SEQ_CST);
    if (M->holder != id) return EINVAL;
    if (M->refuse_drop == id) {                /* refused: the file still holds master */
        kp_latch(id, KP_LATCH_DROP_DONE);
        return M->refuse_drop_errno;
    }
    M->holder = -1;
    kp_ev('D', id);
    kp_lev('D', (uint32_t)id);
    kp_latch(id, KP_LATCH_DROP_DONE);          /* R7: master gone, the caller not yet returned */
    return 0;
}
static int kp_setcrtcs;                            /* L178: this process's, with a picture (kpt_modesets) */
static void kp_setcrtc(uint32_t fb)
{
    kp_setcrtcs += fb != 0;
    M->scan = !fb ? -1 : fb == 777 ? -2 : M->last;
    if (!fb) kp_lev('P', 37);
}
/* L118 U5: the lessor's SETCRTC on another CRTC (the owner holds every object, drm_lease.c _drm_lease_held_master) */
static int kp_other_crtc(int fd, uint32_t crtc, uint32_t fb)
{
    if (crtc != 39 && crtc != 41) { errno = EINVAL; return -EINVAL; }
    if (M->holder != kp_ident(fd)) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); errno = EACCES; return -EACCES; }
    if (!fb) M->off_tid = gettid();
    if (!fb && M->refuse_off_crtc == crtc) { errno = EIO; return -EIO; }
    M->lit[crtc == 39 ? 0 : 1] = fb;
    if (!fb) kp_lev('O', crtc);
    return 0;
}
#define KCT_OTHER_CRTC_HOOK(fd, crtc, fb) kp_other_crtc(fd, crtc, fb)
/* L118 U5: the lease/resource entry points kms_lease uses (doubles below the include) */
#define drmModeGetResources t_drmModeGetResources
#define drmModeGetConnectorCurrent t_drmModeGetConnectorCurrent
#define KCT_OWN_CONNECTOR_CURRENT 1                /* L177 KMS-NOPROBE-01: this file's (the card's identities), below */
#define drmModeGetEncoder t_drmModeGetEncoder
#define drmSetClientCap t_drmSetClientCap
#define drmModeCreateLease t_drmModeCreateLease
#define drmModeRevokeLease t_drmModeRevokeLease
#define drmModeListLessees t_drmModeListLessees
/* PANEL-LEASE-FOREIGN-PLANES-02: the planes and the disable-only atomic commit (doubles below the include) */
#define drmModeGetPlaneResources t_drmModeGetPlaneResources
#define drmModeGetPlane t_drmModeGetPlane
#define drmModeObjectGetProperties t_drmModeObjectGetProperties
#define drmModeGetProperty t_drmModeGetProperty
#define drmModeAtomicAlloc t_drmModeAtomicAlloc
#define drmModeAtomicFree t_drmModeAtomicFree
#define drmModeAtomicAddProperty t_drmModeAtomicAddProperty
#define drmModeAtomicCommit t_drmModeAtomicCommit
#define KCT_MASTER_HOOK(fd, op) kp_master_hook(fd, op)
#define KCT_IS_MASTER(fd) (M->holder == kp_ident(fd))   /* L177 KMS-NOPROBE-01 R2: whose GETCONNECTOR is a forced probe */
#define KCT_SET_MASTER_HOOK(fd) kp_set_master(fd)
#define KCT_DROP_MASTER_HOOK(fd) kp_drop_master(fd)
#define KCT_SETCRTC_HOOK(fb, m) kp_setcrtc(fb)
#ifdef KPT_LIB
#define KCT_DEVICE_MEMORY 1
/* L124 D-KMS-OPEN-BEFORE-VFU: the card a production kms_probe opens (kpt_device): its open is a pipe that never polls
 * readable (as kpt_sink's file); KP_LATCH_PROBE stops the open as the kernel's GETCONNECTOR probe waits for a modeset
 * lock (laptop 2026-12-07/08: 16-27 s); its connectors are the model's (1 eDP-1, 2 HDMI-A-1, 3 DP-1, one encoder each) */
static const char *kp_card_path;
static int kp_open(const char *path);              /* below the include (its types) */
static void kp_connector(void *c);
#define KCT_OPEN_MATCH(path) (kp_card_path && !strcmp((path), kp_card_path))
#define KCT_OPEN_HOOK(path) kp_open(path)
#define KCT_CONNECTOR_HOOK(c) kp_connector(c)
#endif
#define main unrun_kms_cursor_main
#include "kms-cursor-test.c"
#undef main
#ifdef KPT_LIB
static int kp_card_errno;                          /* PH-58c: the card's open fails with this (after the latch) */
static bool kp_card_opened;                        /* this process opened the card (kp_open): its probe's GETCONNECTOR */
/* R8 (OBV audit HOLD 20261208T172240Z finding 2).  Oracle: Linux drivers/gpu/drm/drm_auth.c (torvalds master, read
 * 2026-12-08) drm_master_open: "if there is no current master make this fd it" (if (!dev->master)
 * drm_new_set_master(dev, file_priv): is_master = 1, drm_set_master), called for a primary node's open
 * (drm_file.c drm_open_helper); drm_dropmaster_ioctl: -EINVAL unless drm_is_current_master_locked.  So the first open
 * of the card while no file holds master is master (event 'O') until its DROP_MASTER (kp_drop_master) or close; the
 * latch KP_LATCH_PROBE comes after that acquisition, before the caller's drop.  A refused open acquires nothing. */
static int kp_open(const char *path)
{
    (void)path;
    if (!kp_card_errno && M->holder == -1) { M->holder = (int)getpid(); kp_ev('O', (int)getpid()); }
    kp_latch((int)getpid(), KP_LATCH_PROBE);
    if (kp_card_errno) { errno = kp_card_errno; return -1; }
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) return -1;
    kp_card_opened = true;
    return p[0];                                   /* p[1] stays open: never readable */
}
static void kp_connector(void *cv)
{
    static const uint32_t type[] = { 0, DRM_MODE_CONNECTOR_eDP, DRM_MODE_CONNECTOR_HDMIA, DRM_MODE_CONNECTOR_DisplayPort };
    drmModeConnectorPtr c = cv;
    /* R8: the probe's GETCONNECTOR waits for a modeset lock (laptop 2026-12-07/08: 16-27 s), after its drop */
    if (kp_card_opened) kp_latch((int)getpid(), KP_LATCH_PROBE_CONN);
    if (c->connector_id < 1 || c->connector_id > 3) return;
    c->connector_type = type[c->connector_id]; c->connector_type_id = 1;
    c->count_encoders = 1; c->encoders = calloc(1, sizeof(uint32_t)); c->encoders[0] = 100u + c->connector_id;
}
#endif

/* ------------------------------------------------------------------ L118 U5: the card's display objects and leases */
/* Oracle: Linux drm_lease.c (v7.x) drm_mode_create_lease_ioctl / fill_object_idr / validate_lease / drm_lease_create /
 * drm_mode_revoke_lease_ioctl / drm_mode_list_lessees_ioctl, drm_ioctl.c (CREATE_LEASE, LIST_LESSEES, REVOKE_LEASE and
 * SETCRTC are DRM_MASTER; drm_setclientcap: UNIVERSAL_PLANES 0/1 independently of ATOMIC, ATOMIC sets universal planes
 * too), drm_auth.c drm_is_current_master (a lessee is master only while its lessor is). */
static uint32_t kp_primary_of(uint32_t crtc) { return crtc == 37 ? 50 : crtc == 39 ? 56 : crtc == 41 ? 58 : 0; }
static uint32_t kp_cursor_of(uint32_t crtc) { return crtc == 37 ? 60 : crtc == 39 ? 62 : 0; }
/* PANEL-LEASE-FOREIGN-PLANES-02: the planes.  Oracle: Linux v7.3 drm_plane.c (GETPLANERESOURCES lists cursor and primary
 * planes only with universal planes on; GETPLANE crtc_id/fb_id = the plane's current state), drm_atomic_uapi.c /
 * drm_atomic.c drm_atomic_plane_check (CRTC_ID without FB_ID or FB_ID without CRTC_ID: EINVAL; both 0 = disabled; no
 * modeset needed; all or nothing; DRM_MASTER and the client cap ATOMIC required).  A CRTC's own primary is bound while
 * that CRTC scans (37: the sink's frame, 39/41: M->lit); its own cursor 60 while the sink's cursor buffer is bound; any
 * plane may also hold another master's fb (KPL.bound, fb 4321). */
enum { KP_PR_TYPE = 700, KP_PR_FB_ID, KP_PR_CRTC_ID };
static const uint32_t kp_planes[] = { 50, 56, 58, 60, 62, 64, 70 };
#define KP_NPLANES ((int)(sizeof(kp_planes) / sizeof(kp_planes[0])))
static uint64_t kp_plane_type(uint32_t id)
{
    return id == 50 || id == 56 || id == 58 ? DRM_PLANE_TYPE_PRIMARY : id == 64 ? DRM_PLANE_TYPE_OVERLAY : DRM_PLANE_TYPE_CURSOR;
}
static uint32_t kp_plane_crtc(uint32_t id)
{
    if (id < 128 && KPL.bound[id]) return KPL.bound[id];
    if (id == 50) return T.scan_fb ? CRTC : 0;
    if (id == 56) return M->lit[0] ? 39 : 0;
    if (id == 58) return M->lit[1] ? 41 : 0;
    if (id == 60) return T.bound ? CRTC : 0;
    return 0;
}
drmModePlaneResPtr t_drmModeGetPlaneResources(int fd)
{
    drmModePlaneResPtr r = calloc(1, sizeof(*r));
    r->planes = calloc(KP_NPLANES, sizeof(uint32_t));
    for (int i = 0; i < KP_NPLANES; i++)
        if (M->universal || kp_plane_type(kp_planes[i]) == DRM_PLANE_TYPE_OVERLAY) r->planes[r->count_planes++] = kp_planes[i];
    return r;
}
drmModePlanePtr t_drmModeGetPlane(int fd, uint32_t id)
{
    for (int i = 0; i < KP_NPLANES; i++)
        if (kp_planes[i] == id) {
            drmModePlanePtr p = calloc(1, sizeof(*p));
            p->plane_id = id;
            p->possible_crtcs = id == 50 || id == 60 ? 1 : id == 56 || id == 62 ? 2 : id == 58 ? 4 : 7;
            p->crtc_id = kp_plane_crtc(id);
            p->fb_id = !p->crtc_id ? 0 : id < 128 && KPL.bound[id] ? 4321 : id == 50 ? T.scan_fb : 9000;
            return p;
        }
    errno = ENOENT; return NULL;
}
drmModeObjectPropertiesPtr t_drmModeObjectGetProperties(int fd, uint32_t id, uint32_t type)
{
    if (type != DRM_MODE_OBJECT_PLANE) { errno = EINVAL; return NULL; }   /* connectors/CRTCs: as before (no props) */
    drmModeObjectPropertiesPtr r = calloc(1, sizeof(*r));
    r->props = calloc(3, sizeof(uint32_t)); r->prop_values = calloc(3, sizeof(uint64_t));
    r->props[0] = KP_PR_TYPE; r->prop_values[0] = kp_plane_type(id);
    r->props[1] = KP_PR_FB_ID; r->props[2] = KP_PR_CRTC_ID;
    r->count_props = 3;
    return r;
}
drmModePropertyPtr t_drmModeGetProperty(int fd, uint32_t id)
{
    const char *n = id == KP_PR_TYPE ? "type" : id == KP_PR_FB_ID ? "FB_ID" : id == KP_PR_CRTC_ID ? "CRTC_ID" : NULL;
    if (!n) { errno = ENOENT; return NULL; }
    drmModePropertyPtr p = calloc(1, sizeof(*p));
    p->prop_id = id; snprintf(p->name, sizeof(p->name), "%s", n);
    return p;
}
struct kp_req { int n; struct { uint32_t obj, prop; uint64_t v; } p[32]; };
drmModeAtomicReqPtr t_drmModeAtomicAlloc(void) { return (drmModeAtomicReqPtr)calloc(1, sizeof(struct kp_req)); }
void t_drmModeAtomicFree(drmModeAtomicReqPtr r) { free(r); }
int t_drmModeAtomicAddProperty(drmModeAtomicReqPtr rq, uint32_t obj, uint32_t prop, uint64_t v)
{
    struct kp_req *r = (struct kp_req *)rq;
    if (r->n >= 32) return -ENOMEM;
    r->p[r->n].obj = obj; r->p[r->n].prop = prop; r->p[r->n].v = v;
    return ++r->n;
}
int t_drmModeAtomicCommit(int fd, drmModeAtomicReqPtr rq, uint32_t flags, void *ud)
{
    const struct kp_req *r = (const struct kp_req *)rq;
    if (M->holder != kp_ident(fd)) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); errno = EACCES; return -EACCES; }
    if (!KPL.atomic) return -EINVAL;
    bool dis = r->n > 0;
    for (int i = 0; i < r->n && dis; i++) dis = (r->p[i].prop == KP_PR_FB_ID || r->p[i].prop == KP_PR_CRTC_ID) && r->p[i].v == 0;
    if (!dis) { KPL.other_commit++; return -EINVAL; }      /* this model knows disable-only requests */
    KPL.n_disable++;
    for (int i = 0; i < r->n; i++) {                       /* drm_atomic_plane_check: both properties, per plane */
        bool fb = false, crtc = false;
        for (int j = 0; j < r->n; j++)
            if (r->p[j].obj == r->p[i].obj) { fb |= r->p[j].prop == KP_PR_FB_ID; crtc |= r->p[j].prop == KP_PR_CRTC_ID; }
        if (!fb || !crtc) return -EINVAL;
    }
    if (KPL.disable_errno) return -KPL.disable_errno;
    for (int i = 0; i < r->n; i++) if (r->p[i].obj < 128) KPL.bound[r->p[i].obj] = 0;
    KPL.n_disable_ok++;
    KPL.at_lev = M->nlev;
    return 0;
}
drmModeResPtr t_drmModeGetResources(int fd)
{
    drmModeResPtr r = calloc(1, sizeof(*r));
    r->count_crtcs = 3; r->crtcs = calloc(3, sizeof(uint32_t));
    r->crtcs[0] = CRTC; r->crtcs[1] = 39; r->crtcs[2] = 41;
    r->count_connectors = 3; r->connectors = calloc(3, sizeof(uint32_t));
    r->count_encoders = 3; r->encoders = calloc(3, sizeof(uint32_t));
    for (int i = 0; i < 3; i++) { r->connectors[i] = (uint32_t)i + 1; r->encoders[i] = 101u + (uint32_t)i; }
    return r;
}
drmModeConnectorPtr t_drmModeGetConnectorCurrent(int fd, uint32_t id)
{
    static const uint32_t type[] = { 0, DRM_MODE_CONNECTOR_eDP, DRM_MODE_CONNECTOR_HDMIA, DRM_MODE_CONNECTOR_DisplayPort };
    T.n_conn_current++;
    if (id < 1 || id > 3) { errno = ENOENT; return NULL; }
    /* L177 KMS-NOPROBE-01: the kernel's current status and modes of the connector are the cursor test's one model, which
     * its forced GETCONNECTOR reads too (kct_connector_state); with no list yet, the identity alone, connected */
    drmModeConnectorPtr c = kct_connector_state(id);
    if (!c) { c = calloc(1, sizeof(*c)); c->connector_id = id; c->connection = DRM_MODE_CONNECTED; }
    c->connector_type = type[id]; c->connector_type_id = 1;
    c->count_encoders = 1; c->encoders = calloc(1, sizeof(uint32_t)); c->encoders[0] = 100u + id;
    return c;
}
drmModeEncoderPtr t_drmModeGetEncoder(int fd, uint32_t id)
{
    if (id < 101 || id > 103) { errno = ENOENT; return NULL; }
    drmModeEncoderPtr e = calloc(1, sizeof(*e));
    e->encoder_id = id; e->possible_crtcs = id == 101 ? 0x1u : id == 102 ? 0x7u : 0x2u;
    return e;
}
int t_drmSetClientCap(int fd, uint64_t cap, uint64_t v)
{
    if (cap == DRM_CLIENT_CAP_ATOMIC) KPL.atomic = (int)v;
    if (cap == DRM_CLIENT_CAP_UNIVERSAL_PLANES || cap == DRM_CLIENT_CAP_ATOMIC) { M->universal = (int)v; return 0; }
    errno = EINVAL; return -EINVAL;
}
/* R5: lessee id `lessee` is listed and not revoked (the kernel's current holder of that id) */
static bool kp_lessee_live(uint32_t lessee)
{
    for (int i = 0; i < M->nlease; i++) if (M->lease[i].lessee == lessee && !M->lease[i].gone) return !M->lease[i].revoked;
    return false;
}
static bool kp_leased(uint32_t obj)               /* held by a live lease (drm_lease_create: EBUSY) */
{
    for (int i = 0; i < M->nlease; i++)
        if (!M->lease[i].revoked && !M->lease[i].gone)
            for (int o = 0; o < M->lease[i].nobj; o++) if (M->lease[i].obj[o] == obj) return true;
    return false;
}
int t_drmModeCreateLease(int fd, const uint32_t *objects, int num_objects, int flags, uint32_t *lessee_id)
{
    int id = kp_ident(fd);
    kp_latch(id, KP_LATCH_LEASE);
    if (M->holder != id) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); errno = EACCES; return -EACCES; }
    if (M->refuse_lease_errno) { errno = M->refuse_lease_errno; return -M->refuse_lease_errno; }
    if (flags & ~(O_CLOEXEC | O_NONBLOCK) || M->nlease == 8 || num_objects > 4) { errno = EINVAL; return -EINVAL; }
    bool conn = false, crtc = false, plane = false;
    uint32_t obj[8]; int n = 0;
    for (int o = 0; o < num_objects; o++) {
        uint32_t x = objects[o];
        if (x >= 1 && x <= 3) conn = true;
        else if (x == 37 || x == 39 || x == 41) crtc = true;
        else if (x == 50 || x == 56 || x == 58 || x == 60 || x == 62) plane = true;
        else { errno = ENOENT; return -ENOENT; }           /* fill_object_idr: no such object */
        obj[n++] = x;
    }
    if (!conn || !crtc || (M->universal && !plane)) { errno = EINVAL; return -EINVAL; }   /* validate_lease */
    for (int o = 0; o < num_objects; o++)                  /* fill_object_idr: a CRTC brings its own planes */
        if (!M->universal && (objects[o] == 37 || objects[o] == 39 || objects[o] == 41)) {
            obj[n++] = kp_primary_of(objects[o]);
            if (kp_cursor_of(objects[o])) obj[n++] = kp_cursor_of(objects[o]);
        }
    for (int o = 0; o < n; o++) if (kp_leased(obj[o])) { errno = EBUSY; return -EBUSY; }   /* drm_lease_create */
    int lfd = memfd_create("kp-lessee", MFD_CLOEXEC);   /* the lessee's DRM file */
    if (lfd < 0) return -errno;
    M->universal_at_lease = M->universal;
    if (M->gone_in_create) {
        for (int j = 0; j < M->nlease; j++) if (M->lease[j].lessee == M->gone_in_create) M->lease[j].gone = true;
        M->gone_in_create = 0;
    }
    uint32_t nid = ++M->next_lessee;
    if (M->idr_ids)                                /* R5: the lowest id no live lessee holds */
        for (nid = 1;; nid++) {
            bool held = false;
            for (int j = 0; j < M->nlease; j++) held |= M->lease[j].lessee == nid && !M->lease[j].gone;
            if (!held) break;
        }
    int i = M->nlease++;
    memset(&M->lease[i], 0, sizeof(M->lease[i]));
    M->lease[i].lessee = nid; M->lease[i].lessor = id; M->lease[i].nobj = n;
    memcpy(M->lease[i].obj, obj, sizeof(uint32_t) * (size_t)n);
    *lessee_id = M->lease[i].lessee;
    kp_lev('L', M->lease[i].lessee);
    return lfd;
}
int t_drmModeRevokeLease(int fd, uint32_t lessee_id)
{
    if (M->holder != kp_ident(fd)) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); errno = EACCES; return -EACCES; }
    for (int i = 0; i < M->nlease; i++) {
        if (M->lease[i].lessee != lessee_id || M->lease[i].gone) continue;
        /* U5 R2 (QMAC 20261207T163236Z finding 1): an open revoked lessee stays in the lessor's lessee_idr until its
         * last file closes (drm_lease_destroy); a repeated revoke finds it and _drm_lease_revoke empties nothing: 0.
         * A closed one (gone) is no longer found: ENOENT below. */
        if (M->lease[i].revoked) return 0;
        if (M->refuse_revoke_errno) { errno = M->refuse_revoke_errno; return -M->refuse_revoke_errno; }
        if (M->relight_in_revoke)                  /* until now the lessee is current master: it lights its CRTC again */
            for (int o = 0; o < M->lease[i].nobj; o++)
                if (M->lease[i].obj[o] == 39 || M->lease[i].obj[o] == 41) {
                    M->lit[M->lease[i].obj[o] == 39 ? 0 : 1] = 9000;
                    kp_lev('X', M->lease[i].obj[o]);
                }
        M->lease[i].revoked = true;
        kp_lev('R', lessee_id);
        if (M->refuse_off_after_revoke) M->refuse_off_crtc = M->refuse_off_after_revoke;
        return 0;
    }
    errno = ENOENT; return -ENOENT;
}
drmModeLesseeListPtr t_drmModeListLessees(int fd)
{
    if (M->holder != kp_ident(fd)) { __atomic_fetch_add(&M->denied, 1, __ATOMIC_SEQ_CST); errno = EACCES; return NULL; }
    drmModeLesseeListPtr l = calloc(1, sizeof(*l) + 8 * sizeof(uint32_t));
    for (int i = 0; i < M->nlease; i++)
        if (!M->lease[i].revoked && !M->lease[i].gone) l->lessees[l->count++] = M->lease[i].lessee;
    return l;
}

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

/* KP-15 (L178) */
static void test_sleep_off(void)
{
    kms_t *a = mk_owner();
    present(a);
    CHECK(kms_sleep(a) && scans(a) && frame_diff(a, NULL, 0, 0, 0, 0) == 0, "KP-15 a scanout is on: kms_sleep does nothing");
    kms_cursor(a, G, 8, 8, 1, 1, true, true, 5, 6);
    kms_update(a, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);   /* a flip in flight, more damage behind it */
    kms_update(a, (const uint8_t *)src, SW * 4, 0, 0, 4, 4);
    const bool flying = a->flip_pending;
    kms_scanout(a, NULL, 0, 0, 0, false, -1, 0);                           /* the guest shows nothing */
    T.crtc_off_errno = EIO;
    const bool refused = !kms_sleep(a), again = !kms_sleep(a);
    CHECK(refused && again && scans(a) && black_px() == 0 && a->buf[0].fb && a->buf[1].fb && a->buf[0].map && a->buf[1].map,
          "KP-15 the off refused, twice: the monitor stays on, black (%d pixels not black), both frame buffers kept", black_px());
    T.crtc_off_errno = 0;
    const int flips = T.n_flip;
    const bool off = kms_sleep(a);
    settle(a);                                                              /* the flip's completion arrives late */
    uint32_t w = 0, h = 0, hz = 0;
    CHECK(flying && off && T.scan_fb == 0 && T.bound == 0 && !kms_mode(a, &w, &h, &hz) && !a->buf[0].fb && !a->buf[1].fb &&
          T.n_flip == flips, "KP-15 then accepted, a flip in flight (%d): the CRTC off (fb %u), the cursor plane clear, no "
          "frame buffer kept, no further flip", flying, T.scan_fb);
    CHECK(kms_is_owner(a) && M->holder == a->fd && kms_sleep(a), "KP-15 the panel stays this sink's");
    kms_update(a, (const uint8_t *)src, SW * 4, 0, 0, 4, 4);
    kms_cursor(a, NULL, 0, 0, 0, 0, false, true, 11, 12);
    settle(a);
    CHECK(T.scan_fb == 0 && T.n_flip == flips && T.bound == 0, "KP-15 damage and cursor meanwhile light nothing");
    const int sets0 = kp_setcrtcs;
    fill_src(0x334455);
    kms_scanout(a, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);    /* ... and wakes */
    settle(a);
    CHECK(kp_setcrtcs - sets0 == 1 && kms_mode(a, &w, &h, &hz) && w == MW && h == MH && scans(a) &&
          frame_diff(a, NULL, 0, 0, 0, 0) == 0 && T.bound != 0, "KP-15 the wake: %d mode set, %ux%u, the guest's frame and "
          "cursor", kp_setcrtcs - sets0, w, h);
    const int flips1 = T.n_flip;
    kms_update(a, (const uint8_t *)src, SW * 4, 0, 0, 4, 4);
    settle(a);
    CHECK(T.n_flip == flips1 + 1, "KP-15 then the guest's updates flip again (%d)", T.n_flip - flips1);
    kms_scanout(a, NULL, 0, 0, 0, false, -1, 0);
    const bool off2 = kms_sleep(a), lit = kms_blank(a);
    CHECK(off2 && lit && scans(a) && black_px() == 0, "KP-15 kms_blank after it (a take while the guest sleeps): lit, black");
    kms_release(a);
    CHECK(kms_sleep(a) && T.scan_fb == 0 && M->denied == 0, "KP-15 a standby sink: nothing done, no master-only ioctl");
    done(a);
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

/* ------------------------------------------------------------------ L118 U5 PANEL-LEASE-01 */
/* The owner leases another connector of its card to a per-connector display process; the release ends every lease
 * first, each as: the leased CRTC off (as lessor), the lease revoked, the CRTC off again (until the revoke the lessee is
 * current master and may light it again; coordinator decision 2026-12-07), then the panel's own steps.
 *   LS-01 owner leases HDMI-A-1: a lessee fd and id; the lease is {HDMI-A-1, a CRTC it can drive other than the panel's}
 *         and the kernel adds that CRTC's own primary and cursor plane (the call made with universal planes off); the
 *         panel keeps its output and master
 *   LS-02 a standby sink (no master) is refused (EPERM) without a CREATE_LEASE
 *   LS-03 an unknown connector ENOENT, the panel's own connector EINVAL, a connector with a live lease EBUSY, a connector
 *         whose only CRTC is leased ENOSPC; nothing is leased
 *   LS-04 a lease whose lessee is gone (its file closed: the kernel destroyed it) does not block a new lease
 *   LS-05 the panel's CRTC (37) and its planes (50, 60) are in no lease, though HDMI-A-1's encoder can drive CRTC 37
 *   LS-06 an atomic sink (universal planes on): the cap is cleared for the call and set again after it
 *   LS-07 release: leased CRTC off, revoke, off again, then the panel's CRTC off and DROP_MASTER, in that order; the
 *         leased output dark
 *   LS-08 the window: a lessee that lights its CRTC again before the revoke lands is dark after the release
 *   LS-09 the first leased-CRTC off refused: the release fails at "lease-off", nothing revoked, master and the panel's
 *         output kept; released once the off is acknowledged
 *   LS-10 the revoke refused: the release fails at "lease-revoke", master and the panel's output kept; then released
 *   LS-11 a lessee already gone at the release (revoke ENOENT): its CRTC is still put off and the release holds
 *   LS-12 the owner's close ends its leases (off, revoke, off) before dropping master */
static int lev_at(int from, char op, uint32_t id)   /* the first such event at or after from; -1 none */
{
    for (int i = from; i < M->nlev; i++) if (M->lev[i].op == op && M->lev[i].id == id) return i;
    return -1;
}
static bool lease_has(int i, uint32_t obj)
{
    for (int o = 0; o < M->lease[i].nobj; o++) if (M->lease[i].obj[o] == obj) return true;
    return false;
}
/* an owner that has leased HDMI-A-1 (CRTC 39), whose lessee scans a frame there */
static kms_t *mk_leased(int *lfd, kms_lease_info_t *li)
{
    kms_t *a = mk_owner();
    present(a);
    *lfd = kms_lease(a, "HDMI-A-1", li);
    M->lit[0] = 9000;
    return a;
}
static void test_leases(void)
{
    kms_lease_info_t li = {0};
    int lfd = -1;
    kms_t *a = mk_leased(&lfd, &li);
    /* LS-01 */
    CHECK(lfd >= 0 && li.connector_id == 2 && li.crtc_id == 39 && M->nlease == 1 && li.lessee_id == M->lease[0].lessee &&
          kms_leases(a) == 1, "LS-01 owner leases HDMI-A-1: fd %d, lessee %u, connector %u, CRTC %u", lfd, li.lessee_id,
          li.connector_id, li.crtc_id);
    CHECK(M->nlease == 1 && M->lease[0].nobj == 4 && lease_has(0, 2) && lease_has(0, 39) && lease_has(0, 56) &&
          lease_has(0, 62) && M->universal_at_lease == 0, "LS-01 the lease is {HDMI-A-1, CRTC 39} with CRTC 39's own primary "
          "56 and cursor 62 added by the kernel (universal planes at the call: %d)", M->universal_at_lease);
    CHECK(scans(a) && M->holder == a->fd && M->denied == 0, "LS-01 the panel keeps its output and master");
    /* LS-02 */
    kms_t *b = mk_peer(a);
    int nl = M->nlease, r = kms_lease(b, "DP-1", NULL);
    CHECK(r == -EPERM && M->nlease == nl && M->denied == 0, "LS-02 a standby sink is refused (%d) with no CREATE_LEASE", r);
    T.k = a;
    kms_close(b);
    /* LS-03 */
    int e1 = kms_lease(a, "DP-9", NULL), e2 = kms_lease(a, "eDP-1", NULL), e3 = kms_lease(a, "HDMI-A-1", NULL),
        e4 = kms_lease(a, "DP-1", NULL);
    CHECK(e1 == -ENOENT && e2 == -EINVAL && e3 == -EBUSY && e4 == -ENOSPC && M->nlease == 1 && kms_leases(a) == 1,
          "LS-03 unknown connector %d (ENOENT), own connector %d (EINVAL), live lease %d (EBUSY), only CRTC leased %d "
          "(ENOSPC); nothing leased", e1, e2, e3, e4);
    /* LS-04 */
    M->lease[0].gone = true;                       /* the display process closed its lessee file */
    close(lfd);
    lfd = kms_lease(a, "HDMI-A-1", &li);
    CHECK(lfd >= 0 && M->nlease == 2 && li.lessee_id == M->lease[1].lessee && li.crtc_id == 39 && kms_leases(a) == 1,
          "LS-04 a gone lessee does not block: new lease %u on CRTC %u (records %d)", li.lessee_id, li.crtc_id, kms_leases(a));
    /* LS-05 */
    bool panel_free = true;
    for (int i = 0; i < M->nlease; i++) panel_free &= !lease_has(i, CRTC) && !lease_has(i, 50) && !lease_has(i, 60);
    CHECK(panel_free, "LS-05 the panel's CRTC %d and its planes 50/60 are in no lease", CRTC);
    /* LS-07 */
    M->lit[0] = 9000;
    int l0 = M->nlev;
    r = kms_release(a);
    int o1 = lev_at(l0, 'O', 39), rv = lev_at(l0, 'R', li.lessee_id), o2 = o1 >= 0 ? lev_at(o1 + 1, 'O', 39) : -1;
    int p = lev_at(l0, 'P', 37), d = lev_at(l0, 'D', (uint32_t)a->fd);
    CHECK(r == 0 && o1 >= 0 && rv > o1 && o2 > rv && p > o2 && d > p, "LS-07 release order: leased CRTC off (event %d), "
          "revoke (%d), off again (%d), the panel's CRTC off (%d), DROP_MASTER (%d); release %d", o1, rv, o2, p, d, r);
    CHECK(M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0 && M->lease[1].revoked, "LS-07 the leased output is "
          "dark (fb %u), master dropped, no lease record left", M->lit[0]);
    close(lfd);
    done(a);

    /* LS-08 */
    a = mk_leased(&lfd, &li);
    M->relight_in_revoke = 1;
    l0 = M->nlev;
    r = kms_release(a);
    int x = lev_at(l0, 'X', 39);
    o1 = lev_at(l0, 'O', 39); rv = lev_at(l0, 'R', li.lessee_id); o2 = o1 >= 0 ? lev_at(o1 + 1, 'O', 39) : -1;
    CHECK(r == 0 && x > o1 && rv > x && o2 > rv && M->lit[0] == 0, "LS-08 the lessee lit CRTC 39 again before the revoke "
          "(event %d): the off after the revoke (%d) leaves it dark (fb %u)", x, o2, M->lit[0]);
    M->relight_in_revoke = 0;
    close(lfd);
    done(a);

    /* LS-09 */
    a = mk_leased(&lfd, &li);
    M->refuse_off_crtc = 39;
    l0 = M->nlev;
    r = kms_release(a);
    const char *step = kms_release_failed(a);
    CHECK(r == -EIO && step && !strcmp(step, "lease-off") && lev_at(l0, 'R', li.lessee_id) < 0 && M->holder == a->fd &&
          scans(a) && kms_is_owner(a) && kms_leases(a) == 1 && M->lit[0] == 9000, "LS-09 leased-CRTC off refused: release "
          "%d at '%s', nothing revoked, master and the panel's output kept", r, step ? step : "(none)");
    M->refuse_off_crtc = 0;
    r = kms_release(a);
    CHECK(r == 0 && M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0, "LS-09 then released (%d)", r);
    close(lfd);
    done(a);

    /* LS-10 */
    a = mk_leased(&lfd, &li);
    M->refuse_revoke_errno = EPERM;
    r = kms_release(a);
    step = kms_release_failed(a);
    CHECK(r == -EPERM && step && !strcmp(step, "lease-revoke") && M->holder == a->fd && scans(a) && kms_leases(a) == 1,
          "LS-10 revoke refused: release %d at '%s', master and the panel's output kept", r, step ? step : "(none)");
    M->refuse_revoke_errno = 0;
    r = kms_release(a);
    CHECK(r == 0 && M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0, "LS-10 then released (%d)", r);
    close(lfd);
    done(a);

    /* LS-11 */
    a = mk_leased(&lfd, &li);
    M->lease[M->nlease - 1].gone = true;           /* the lessee closed its file before the release */
    close(lfd);
    r = kms_release(a);
    CHECK(r == 0 && M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0, "LS-11 a lessee gone at the release: its CRTC "
          "put off, the release holds (%d)", r);
    done(a);

    /* LS-06 */
    a = mk_owner();
    present(a);
    a->atomic_cap = true;                          /* the scaled path's DRM_CLIENT_CAP_ATOMIC (universal planes on) */
    M->universal = 1;
    lfd = kms_lease(a, "HDMI-A-1", &li);
    CHECK(lfd >= 0 && M->universal_at_lease == 0 && M->universal == 1 && lease_has(M->nlease - 1, 56),
          "LS-06 atomic sink: universal planes off for the call (%d), on again after (%d), the kernel added CRTC 39's "
          "planes", M->universal_at_lease, M->universal);
    /* LS-12 */
    M->lit[0] = 9000;
    l0 = M->nlev;
    uint32_t lessee = li.lessee_id;
    done(a);
    o1 = lev_at(l0, 'O', 39); rv = lev_at(l0, 'R', lessee); o2 = o1 >= 0 ? lev_at(o1 + 1, 'O', 39) : -1;
    int dd = -1;
    for (int i = l0; i < M->nlev; i++) if (M->lev[i].op == 'D') { dd = i; break; }
    CHECK(o1 >= 0 && rv > o1 && o2 > rv && dd > o2 && M->lit[0] == 0, "LS-12 the owner's close ends the lease (off %d, "
          "revoke %d, off %d) before DROP_MASTER (%d)", o1, rv, o2, dd);
    if (lfd >= 0) close(lfd);
}

/* U5 R2 (QMAC 20261207T163236Z):
 *   LS-13 finding 1: the lessee lights CRTC 39 again before the revoke lands, the revoke succeeds, the final off is
 *         refused: the release fails with the record and master kept; an intervening HDMI-A-1 request while that off is
 *         still refused neither drops the record nor grants a lease; the retried release puts CRTC 39 off before the
 *         panel's off and DROP_MASTER.  a: the revoked lessee's file still open (a repeated revoke answers 0); b: closed
 *         after the refused off (ENOENT).
 *   LS-14 finding 2: a closed HDMI-A-1 lessee's record does not hold CRTC 39 against DP-1 (whose encoder drives only
 *         CRTC 39): the request reconciles every connector's records first.
 *   (The four-record limit is checked after the same reconciliation; with one record per connector and two leasable
 *   connectors the fixture cannot fill it, as before.) */
static void ls13(bool closed)
{
    const char *v = closed ? "LS-13b (lessee closed after the refused off)" : "LS-13a (revoked lessee still open)";
    kms_lease_info_t li = {0}, li2 = {0};
    int lfd = -1;
    kms_t *a = mk_leased(&lfd, &li);
    M->relight_in_revoke = 1;
    M->refuse_off_after_revoke = 39;
    int l0 = M->nlev;
    int r = kms_release(a);
    const char *step = kms_release_failed(a);
    CHECK(r == -EIO && step && !strcmp(step, "lease-off") && lev_at(l0, 'X', 39) >= 0 && lev_at(l0, 'R', li.lessee_id) >= 0 &&
          M->lit[0] == 9000 && M->holder == a->fd && kms_is_owner(a) && kms_leases(a) == 1,
          "%s relit, revoked, final off refused: release %d at '%s', the record (%d) and master kept, CRTC 39 lit (fb %u)",
          v, r, step ? step : "(none)", kms_leases(a), M->lit[0]);
    M->relight_in_revoke = 0;
    M->refuse_off_after_revoke = 0;
    if (closed) {
        M->lease[M->nlease - 1].gone = true;
        close(lfd);
        lfd = -1;
    }
    int nl = M->nlease;
    int g = kms_lease(a, "HDMI-A-1", &li2);
    CHECK(g < 0 && M->nlease == nl && kms_leases(a) == 1 && M->lit[0] == 9000 && M->holder == a->fd,
          "%s an HDMI-A-1 request while the off is still refused: %d, no new lease (%d made), the record kept (%d), "
          "CRTC 39 lit (fb %u)", v, g, M->nlease - nl, kms_leases(a), M->lit[0]);
    if (g >= 0) close(g);
    M->refuse_off_crtc = 0;
    l0 = M->nlev;
    r = kms_release(a);
    int o = lev_at(l0, 'O', 39), p = lev_at(l0, 'P', 37), d = lev_at(l0, 'D', (uint32_t)a->fd);
    CHECK(r == 0 && o >= 0 && p > o && d > p && M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0,
          "%s the retried release: CRTC 39 off (event %d) before the panel's off (%d) and DROP_MASTER (%d); release %d, "
          "CRTC 39 dark (fb %u), records %d", v, o, p, d, r, M->lit[0], kms_leases(a));
    if (lfd >= 0) close(lfd);
    done(a);
}
/* LS-16 (L124 D-U6B-ORPHAN-TERMINAL, kms-sink.h kms_lease_held).  Oracle: drm_lease.c drm_mode_list_lessees_ioctl
 * lists the un-revoked lessees of the caller's master (DRM_MASTER: drm_ioctl.c); drm_lease_destroy takes a lessee off
 * that list when its master is destroyed, which drm_file_free (drm_file.c) does after drm_fb_release, whose
 * drm_framebuffer_remove does not prove the plane went off (atomic_remove_fb may fail: drm_framebuffer.c v7.0); this
 * sink drops a record only once the CRTC of the lease is off (kms-sink.h U5, U5 R2, U5 R3), so a record not listed
 * owes that off until it is acknowledged (R4, QMAC 20261208T144226Z finding 1). */
static void test_lease_held(void)
{
    kms_lease_info_t li = {0};
    int lfd = -1;
    kms_t *a = mk_leased(&lfd, &li);
    int listed = kms_lease_held(a, li.lessee_id, li.gen), other = kms_lease_held(a, li.lessee_id + 100, li.gen);
    CHECK(lfd >= 0 && listed == KMS_LEASE_LISTED && other == 0, "LS-16 a live lease (its lessee file open) is held (%d); a lessee this "
          "sink has no record of is not (%d)", listed, other);
    M->holder = -1;                                /* master gone: LIST_LESSEES refused */
    int refused = kms_lease_held(a, li.lessee_id, li.gen);
    M->holder = a->fd;
    CHECK(refused == -EACCES, "LS-16 the query refused (not master): %d (want -EACCES), nothing assumed", refused);
    /* R4 (QMAC 20261208T144226Z finding 1): its lessee file closed - the kernel no longer lists it - while CRTC 39 still
     * scans its fb (mk_leased lit it; drm_framebuffer_remove's atomic_remove_fb may fail, -ENOMEM or a refused commit,
     * and only warns: drm_framebuffer.c v7.0), the lessor's off refused: off owed, not "not held" */
    M->lease[M->nlease - 1].gone = true;
    close(lfd);
    M->refuse_off_crtc = 39;
    int gone = kms_lease_held(a, li.lessee_id, li.gen);
    kms_lease_reconcile(a);
    int still = kms_lease_held(a, li.lessee_id, li.gen);
    CHECK(gone == KMS_LEASE_OFF_OWED && still == KMS_LEASE_OFF_OWED && kms_leases(a) == 1 && M->lit[0] == 9000,
          "LS-16 its lessee file closed (no longer listed), CRTC 39 still lit (fb %u), the off refused: off owed (%d; "
          "after a reconcile whose off is refused %d, want %d), the record kept (%d)", M->lit[0], gone, still,
          KMS_LEASE_OFF_OWED, kms_leases(a));
    M->refuse_off_crtc = 0;
    kms_lease_reconcile(a);
    int acked = kms_lease_held(a, li.lessee_id, li.gen);
    CHECK(acked == 0 && kms_leases(a) == 0 && M->lit[0] == 0, "LS-16 the off acknowledged (CRTC 39 dark: fb %u): the "
          "record dropped (%d), not held (%d)", M->lit[0], kms_leases(a), acked);
    done(a);

    a = mk_leased(&lfd, &li);
    M->refuse_off_after_revoke = 39;               /* revoked, the final off refused: the record stays, revoked */
    int r = kms_release(a);
    int owed = kms_lease_held(a, li.lessee_id, li.gen);
    M->refuse_off_after_revoke = 0;
    M->refuse_off_crtc = 0;
    CHECK(r < 0 && kms_leases(a) == 1 && owed == KMS_LEASE_OFF_OWED, "LS-16 revoked with its final off refused (release "
          "%d): off owed (%d, want %d) - a revoked lessee is not listed (drm_mode_list_lessees_ioctl), so the off owed "
          "decides", r, owed, KMS_LEASE_OFF_OWED);
    r = kms_release(a);
    int ended = kms_lease_held(a, li.lessee_id, li.gen);
    CHECK(r == 0 && kms_leases(a) == 0 && ended == 0, "LS-16 the lease ended (release %d, its off acknowledged, record "
          "dropped): not held (%d)", r, ended);
    close(lfd);
    done(a);
}
/* LS-17 (R5, QMAC 20261208T151949Z finding 2).  Oracle: drm_lease.c drm_lease_create allocates the lessee id with
 * idr_alloc(&lessor->lessee_idr, lessee, 1, 0) - the lowest free id - and drm_lease_destroy removes it, so a later
 * lessee can get a destroyed one's id.  A DP-1 lease (CRTC 39) is listed at the HDMI-A-1 request's reconciliation, its
 * file closes before CREATE_LEASE (CRTC 39 still lit, the lessor's off refused) and the new HDMI-A-1 lease (CRTC 41) gets
 * the same id: the old record owes its off - not mistaken for the new live lease - until its own off is acknowledged;
 * the new lease stays listed and is never revoked by the old record's id. */
static void test_lease_id_reuse(void)
{
    kms_lease_info_t lo = {0}, ln = {0};
    kms_t *a = mk_owner();
    present(a);
    M->idr_ids = 1;
    int lfo = kms_lease(a, "DP-1", &lo);
    M->lit[0] = 9000;
    M->refuse_off_crtc = 39;
    M->gone_in_create = lo.lessee_id;
    int lfn = kms_lease(a, "HDMI-A-1", &ln);
    int old = kms_lease_held(a, lo.lessee_id, lo.gen), nw = kms_lease_held(a, ln.lessee_id, ln.gen);
    CHECK(lfo >= 0 && lfn >= 0 && ln.lessee_id == lo.lessee_id && ln.gen != lo.gen && lo.crtc_id == 39 &&
          ln.crtc_id == 41 && kms_leases(a) == 2 && old == KMS_LEASE_OFF_OWED && nw == KMS_LEASE_LISTED,
          "LS-17 DP-1's lessee %u gone before CREATE_LEASE, HDMI-A-1 granted the same id %u (CRTC %u): the old record "
          "owes its off (%d, want %d), the new one is listed (%d), records %d", lo.lessee_id, ln.lessee_id, ln.crtc_id,
          old, KMS_LEASE_OFF_OWED, nw, kms_leases(a));
    kms_lease_reconcile(a);
    old = kms_lease_held(a, lo.lessee_id, lo.gen); nw = kms_lease_held(a, ln.lessee_id, ln.gen);
    CHECK(old == KMS_LEASE_OFF_OWED && nw == KMS_LEASE_LISTED && M->lit[0] == 9000 && kp_lessee_live(ln.lessee_id),
          "LS-17 the old off still refused: still owed (%d), CRTC 39 lit (fb %u); the new lease listed (%d) and not revoked "
          "(%d)", old, M->lit[0], nw, kp_lessee_live(ln.lessee_id));
    M->refuse_off_crtc = 0;
    kms_lease_reconcile(a);
    old = kms_lease_held(a, lo.lessee_id, lo.gen); nw = kms_lease_held(a, ln.lessee_id, ln.gen);
    CHECK(old == 0 && nw == KMS_LEASE_LISTED && M->lit[0] == 0 && kms_leases(a) == 1 && kp_lessee_live(ln.lessee_id),
          "LS-17 the old off acknowledged (CRTC 39 dark: fb %u): its record dropped (%d), the new lease still listed (%d), "
          "not revoked (%d), records %d", M->lit[0], old, nw, kp_lessee_live(ln.lessee_id), kms_leases(a));
    if (lfo >= 0) close(lfo);
    if (lfn >= 0) close(lfn);
    done(a);
}
static void test_lease_obligations(void)
{
    ls13(false);
    ls13(true);
    /* LS-14 */
    kms_lease_info_t li = {0}, li2 = {0};
    int lfd = -1;
    kms_t *a = mk_leased(&lfd, &li);
    M->lease[M->nlease - 1].gone = true;           /* the HDMI-A-1 display process closed its lessee file */
    close(lfd);
    int l0 = M->nlev;
    int dfd = kms_lease(a, "DP-1", &li2);
    CHECK(dfd >= 0 && li.crtc_id == 39 && li2.connector_id == 3 && li2.crtc_id == 39 && kms_leases(a) == 1,
          "LS-14 after HDMI-A-1's lessee (CRTC %u) closed, DP-1 is leased on CRTC %u (%d; records %d)", li.crtc_id,
          li2.crtc_id, dfd, kms_leases(a));
    /* U5 R3 (QMAC 20261207T165836Z): the closed lessee's CRTC is put off (acknowledged) before its record goes */
    int o14 = lev_at(l0, 'O', 39), L14 = lev_at(l0, 'L', li2.lessee_id);
    CHECK(o14 >= 0 && L14 > o14, "LS-14 CRTC 39 off (event %d) before DP-1's lease (%d)", o14, L14);
    if (dfd >= 0) close(dfd);
    done(a);

    /* LS-15 (U5 R3, QMAC 20261207T165836Z): HDMI-A-1's lessee closes with CRTC 39 still lit; the lessor's off of CRTC 39
     * is refused.  A DP-1 request keeps the record and its CRTC (DP-1, CRTC 39 only: -ENOSPC, no CREATE_LEASE); a release
     * fails at "lease-off" with master and the panel kept; once the off succeeds, the release puts CRTC 39 off before
     * the panel's off and DROP_MASTER. */
    a = mk_leased(&lfd, &li);
    M->lease[M->nlease - 1].gone = true;
    close(lfd);
    M->refuse_off_crtc = 39;
    int nl = M->nlease;
    dfd = kms_lease(a, "DP-1", &li2);
    CHECK(dfd == -ENOSPC && M->nlease == nl && kms_leases(a) == 1 && M->lit[0] == 9000,
          "LS-15 HDMI-A-1's lessee gone, CRTC 39 still lit, its off refused: DP-1 %d (want -ENOSPC), no lease made (%d), "
          "the record kept (%d), CRTC 39 lit (fb %u)", dfd, M->nlease - nl, kms_leases(a), M->lit[0]);
    if (dfd >= 0) close(dfd);
    int r = kms_release(a);
    const char *step = kms_release_failed(a);
    CHECK(r == -EIO && step && !strcmp(step, "lease-off") && M->holder == a->fd && scans(a) && kms_leases(a) == 1 &&
          M->lit[0] == 9000, "LS-15 the release fails at '%s' (%d): master, the panel's output and the record kept",
          step ? step : "(none)", r);
    M->refuse_off_crtc = 0;
    l0 = M->nlev;
    r = kms_release(a);
    int o = lev_at(l0, 'O', 39), p = lev_at(l0, 'P', 37), d = lev_at(l0, 'D', (uint32_t)a->fd);
    CHECK(r == 0 && o >= 0 && p > o && d > p && M->lit[0] == 0 && M->holder == -1 && kms_leases(a) == 0,
          "LS-15 then released: CRTC 39 off (event %d) before the panel's off (%d) and DROP_MASTER (%d); CRTC 39 dark "
          "(fb %u)", o, p, d, M->lit[0]);
    done(a);
}

/* KP-14 (L177 KMS-NOPROBE-01 R2) */
static void test_cold_start(void)
{
    kp_reset();                                    /* no file holds master */
    kms_t *k = mk_ex(0, 64, false);                /* connector 1, CRTC 37 */
    memset(&k->mode, 0, sizeof(k->mode));          /* kms_probe found no mode on the named connector */
    k->standby = true;                             /* ... and left the sink standby (master dropped) */
    t_modes[0] = mode_of(MW, MH, true); t_nmodes = 1;   /* the monitor connects: 96x64 preferred, */
    t_unprobed = true;                             /* not yet in the kernel's list */
    T.ack_w = T.ack_h = 0;                         /* no mode set of this sink acknowledged yet */
    const int f0 = T.n_conn_forced;
    const bool wait = kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* standby: recorded */
    const int r = kms_take(k);
    present(k);
    uint32_t w = 0, h = 0, hz = 0;
    const bool lit = kms_mode(k, &w, &h, &hz);
    CHECK(!wait && r == 0 && kms_is_owner(k) && M->holder == k->fd && M->denied == 0, "KP-14 cold start: the take (%d) "
          "makes the standby sink the owner (denied %d)", r, M->denied);
    CHECK(lit && w == MW && h == MH && hz == 60 && T.ack_w == MW && T.ack_h == MH, "KP-14 cold start: the monitor's "
          "preferred mode is acknowledged (kms_mode %d %ux%u@%u, SETCRTC %dx%d; %d forced probe(s))", lit, w, h, hz,
          T.ack_w, T.ack_h, T.n_conn_forced - f0);
    const uint32_t sh = scan_handle();
    CHECK(scans(k) && sh && T.bw[sh] == MW && T.bh[sh] == MH && frame_diff(k, NULL, 0, 0, 0, 0) == 0, "KP-14 cold start: "
          "the guest frame is on it, centred (scanned buffer %u: %ux%u)", sh, sh ? T.bw[sh] : 0, sh ? T.bh[sh] : 0);
    t_unprobed = false; t_nmodes = 0;
    done(k);
}

/* PANEL-LEASE-FOREIGN-PLANES-02 (coordinator 2026-12-27; FIX_CANDIDATE-PANEL-TAKE-FOREIGN-PLANES-20261227 section R):
 * the lessor hands the CRTC over with no plane another master left on it.  Evidence: A16 debugfs dri/2 state
 * 20261227T202007Z - kwin's cursor plane 104 (fb "allocated by = kwin_wayland", no kwin alive) stayed on crtc-1 (111),
 * the HDMI lessee's CRTC, with qdev-disp's primary.  Oracles: the DRM uAPI only (above) - atomic commits are incremental
 * and the lessee's mode set rebinds crtc->primary only, so nothing the lessee does removes such a plane, and a plane that
 * is not that CRTC's own cursor (70) is not even in its lease (fill_object_idr adds crtc->primary/cursor only).
 *   LS-13 the rescue master left its cursor on CRTC 39's own cursor plane 62 and on the any-CRTC cursor plane 70, plus
 *         an overlay 64 on CRTC 41: the lease of HDMI-A-1 (CRTC 39) switches 62 and 70 off in one disable-only commit
 *         before CREATE_LEASE; 64 on the other CRTC and the panel's own planes stay; the primaries are not in the
 *         request; the lease is made as before (universal planes off at the call, {HDMI-A-1, 39, 56, 62})
 *   LS-14 the switch-off refused: one line names the refusal and the planes, nothing half-applied, the lease is made
 *   LS-15 no plane left by another master: the lease makes no commit and logs nothing about planes */
static void test_lease_foreign_planes(void)
{
    for (int c = 13; c <= 15; c++) {
        kms_t *a = mk_owner();
        present(a);
        if (c != 15) { KPL.bound[62] = 39; KPL.bound[70] = 39; KPL.bound[64] = 41; }
        if (c == 14) KPL.disable_errno = EINVAL;
        kms_lease_info_t li = {0};
        const int lev0 = M->nlev, oc = KPL.other_commit;
        log_begin();
        int lfd = kms_lease(a, "HDMI-A-1", &li);
        const char *lg = log_end();
        const int lev_lease = lev_at(lev0, 'L', li.lessee_id);
        CHECK(lfd >= 0 && li.crtc_id == 39 && lev_lease >= 0 && M->universal_at_lease == 0 && M->lease[0].nobj == 4 &&
              lease_has(0, 39) && lease_has(0, 56) && lease_has(0, 62) && scans(a) && M->denied == 0 &&
              KPL.other_commit == oc,
              "LS-%d the lease of HDMI-A-1 is made as before (fd %d, CRTC %u, universal planes at the call %d, %d objects), "
              "the panel keeps its output", c, lfd, li.crtc_id, M->universal_at_lease, M->nlease ? M->lease[0].nobj : -1);
        if (c == 13) {
            CHECK(KPL.bound[62] == 0 && KPL.bound[70] == 0 && KPL.n_disable == 1 && KPL.n_disable_ok == 1 &&
                  KPL.at_lev <= lev_lease, "LS-13 one disable-only commit before CREATE_LEASE (at event %d, lease at %d) "
                  "switches off 62 and 70 on CRTC 39 (%u, %u)", KPL.at_lev, lev_lease, KPL.bound[62], KPL.bound[70]);
            CHECK(KPL.bound[64] == 41 && kp_plane_crtc(50) == CRTC, "LS-13 the other CRTC's plane 64 (%u) and the panel's "
                  "primary 50 (%u) are untouched", KPL.bound[64], kp_plane_crtc(50));
            CHECK(count_of(lg, "another master") == 1 && strstr(lg, "lease HDMI-A-1") && strstr(lg, "62 cursor") &&
                  strstr(lg, "70 cursor") && !strstr(lg, "64") && !strstr(lg, "56 ") && !strstr(lg, "refused"),
                  "LS-13 one line names the lease and the planes switched off (62, 70; not 64 or a primary)");
        } else if (c == 14) {
            CHECK(KPL.bound[62] == 39 && KPL.bound[70] == 39 && KPL.bound[64] == 41 && KPL.n_disable == 1 &&
                  KPL.n_disable_ok == 0, "LS-14 the refused switch-off changes nothing (62 on %u, 70 on %u)",
                  KPL.bound[62], KPL.bound[70]);
            CHECK(count_of(lg, "refused") == 1 && strstr(lg, "lease HDMI-A-1") && strstr(lg, "62") && strstr(lg, "70") &&
                  strstr(lg, "Invalid argument") && strstr(lg, "the lease proceeds"),
                  "LS-14 one line names the refusal, its reason and the planes left; the lease proceeds");
        } else {
            CHECK(KPL.n_disable == 0 && !strstr(lg, "another master"), "LS-15 nothing left by another master: no commit "
                  "(%d disable requests) and no line", KPL.n_disable);
        }
        T.k = a;
        kms_close(a);
        if (lfd >= 0) close(lfd);
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_two_sinks();
    test_zero_copy();
    test_cold_start();
    test_asleep_and_rollback();
    test_sleep_off();
    test_release_refusals();
    test_leases();
    test_lease_obligations();
    test_lease_held();
    test_lease_id_reuse();
    test_lease_foreign_planes();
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
/* L124 D-U6B-ORPHAN-TERMINAL (tools/display1-slot-test.c): an owner sink of this process's model (not shared, no frame
 * presented, so nothing of it is on a main loop) that has leased connector `name` (kms_lease: *lfd, *li);
 * kpt_lessee_gone: that lessee's last file closed (the kernel no longer lists it: drm_lease_destroy) */
kms_t *kpt_owner_lease(const char *name, kms_lease_info_t *li, int *lfd)
{
    kms_t *k = mk_owner();
    *lfd = kms_lease(k, name, li);
    return k;
}
void kpt_lessee_gone(uint32_t lessee)
{
    for (int i = 0; i < M->nlease; i++) if (M->lease[i].lessee == lessee) M->lease[i].gone = true;
}
/* L124 D-U6B-ORPHAN-TERMINAL R4: what CRTC 39 / 41 scans (kpt_lit: the lessee lit it; a gone lessee's fb may still be
 * scanned: atomic_remove_fb may fail), the lessor's off of a CRTC refused (0: none), the thread of the last such off */
void kpt_lit(uint32_t crtc, uint32_t fb) { M->lit[crtc == 39 ? 0 : 1] = fb; }
uint32_t kpt_lit_fb(uint32_t crtc) { return M->lit[crtc == 39 ? 0 : 1]; }
void kpt_refuse_off(uint32_t crtc) { M->refuse_off_crtc = crtc; }
pid_t kpt_off_tid(void) { return M->off_tid; }
/* R5: lessee ids reused as the kernel's IDR reuses them; whether that lessee is listed and not revoked (the kernel) */
void kpt_idr_ids(int on) { M->idr_ids = on; }
bool kpt_lessee_live(uint32_t lessee) { return kp_lessee_live(lessee); }
void kpt_gone_in_create(uint32_t lessee) { M->gone_in_create = lessee; }
/* R2: the path of this process's control socket; a SET_MASTER granted while it does not exist records 'x' */
void kpt_ctl_probe(const char *path) { kp_ctl_probe = path; }
/* L118 D-KMS-OWNER-FRAME-IOCTLS: this process's connector lists its preferred mode and w x h (after kpt_sink), so a
 * guest scanout of w x h is an exact mode: a mode set (SETCRTC) */
void kpt_mode(int w, int h) { t_modes[0] = mode_of(MW, MH, true); t_modes[1] = mode_of(w, h, false); t_nmodes = 2; }
/* a sink opened standby, in this process: the device memory is a memfd of its own, the sink's file a pipe that never
 * polls readable (so a real main loop never reads the memfd as DRM events; no flip completion is ever delivered) */
static void kpt_memory(void)
{
    memset(&T, 0, sizeof(T));
    t_nmodes = 0;
    T.capw = T.caph = 64; T.ack_w = MW; T.ack_h = MH;
    T.fd = memfd_create("panel-handover-device", MFD_CLOEXEC);
    if (T.fd < 0 || ftruncate(T.fd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); exit(2); }
    T.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, T.fd, 0);
    if (T.mem == MAP_FAILED) { perror("mmap"); exit(2); }
}
/* L124 D-KMS-OPEN-BEFORE-VFU: the device of this process for a production open (kms_new + kms_probe of card:eDP-1):
 * the same memory and file as kpt_sink's; the connector lists one mode, MW x MH, preferred */
void kpt_device(const char *card)
{
    kpt_memory();
    t_modes[0] = mode_of(MW, MH, true); t_nmodes = 1;
    kp_card_path = card;
}
/* L124 D-KMS-OPEN-BEFORE-VFU PH-58c: this process's card open fails with e (0: opens) */
void kpt_card_fail(int e) { kp_card_errno = e; }
/* L178 (tools/output-on-demand-test.c): the pixel in the middle of what this process's CRTC scans; UINT32_MAX: dark */
/* kpt_vblank: the page flips queued so far complete (this process's main loop only; no transition under way) */
void kpt_vblank(kms_t *k) { settle(k); }
uint32_t kpt_middle_px(void) { return T.scan_fb ? scr_mode(NULL, kmw() / 2, kmh() / 2) & 0xffffff : UINT32_MAX; }
/* this process's CRTC off is refused with e (0: accepted) */
void kpt_refuse_own_off(int e) { T.crtc_off_errno = e; }
/* the SETCRTCs with a picture so far, the last one's mode, and the looks at the connector that probe it */
void kpt_modesets(int *sets, int *w, int *h, int *probes)
{
    *sets = kp_setcrtcs; *w = T.ack_w; *h = T.ack_h; *probes = T.n_conn_forced;
}
kms_t *kpt_sink(void)
{
    kpt_memory();
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) { perror("pipe"); exit(2); }
    kms_t *k = g_new0(kms_t, 1);
    k->fd = p[0];                                 /* p[1] stays open: never readable */
    k->zc_memfd = -1; k->zc_dmabuf = -1; k->allow_zc = false;
    k->crtc_id = CRTC; k->conn_id = 1; snprintf(k->conn_name, sizeof(k->conn_name), "Test-1");
    k->mode.hdisplay = MW; k->mode.vdisplay = MH; k->mode.vrefresh = 60;
    k->standby = true;
    k->verbose = getenv("KPT_VERBOSE") != NULL;   /* L124 PANEL-BAR0-01: as qdev-host -v (the debug lines) */
    return k;
}
#endif
