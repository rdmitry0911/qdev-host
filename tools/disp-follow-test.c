/* disp-follow-test - L118 U4: the per-connector display process (disp-follow.c) against a stand-in gpu0r.
 *
 * Production disp-follow.c (and panel-owner.c's panel_request_fd) with:
 *   - a stand-in gpu0r: a real unix control socket served by a thread of this process, answering "panel lease" with a
 *     lessee descriptor (a memfd) attached by SCM_RIGHTS as U5's qdev-host does, or with a configured refusal, and
 *     recording the "display <k> attach|detach" lines (whose gpu0r side is U6);
 *   - doubles of the lessee's DRM probe (GETRESOURCES, GETCONNECTOR, the EDID property blob);
 *   - a display-owner file and a sysfs tree in a temporary directory, and the step clock given by the test.
 * No DRM device, monitor, gpu0r process or guest: boundary doubles, not panel or E2E evidence.
 *
 * Contract sources (the oracle; not derived from disp-follow.c):
 *   - design apple-virgl analysis/20261207-L118-HOST-EXTRA-DISPLAYS-FOLLOW-GUEST.md 4.3-4.6 and the coordinator's U4
 *     brief (2026-12-07): follow display-owner (the v-aux rule: active while it names this VM), hotplug on the card,
 *     lease from this VM's gpu0r, retry 20 ms for 3 s then 1 s (v-aux ACTIVE.md policy), detach then close the lease when
 *     inactive or disconnected, no-slot terminal;
 *   - Linux drm_connector.c drm_mode_getconnector: count_modes 0 by the current master forces a probe (a lessee is
 *     current master while its lessor is, drm_auth.c); kobject uevent: "ACTION@DEVPATH\0KEY=VALUE\0...", the DRM
 *     hotplug event carries SUBSYSTEM=drm and HOTPLUG=1 (drm_sysfs.c drm_sysfs_hotplug_event);
 *   - DRM refresh (drm_modes.c drm_mode_vrefresh): clock * 1000 / (htotal * vtotal), x2 interlace, /2 doublescan;
 *     EDID 1.4: serial at bytes 12..15 little-endian, display product name descriptor tag 0xFC in the four 18-byte
 *     descriptors at 54, text ended by 0x0A and padded with spaces;
 *   - the guest mode rule of the UD2-W7H provider (qdev-host 61b532e): no interlace/doublescan, preferred first, equal
 *     (w, h, floor(Hz * 65536 + 0.5)) dropped.
 *
 *   DF-53 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2: a held lease's grant names its serial (1, 2, ... per disp_t) and its
 *         lessor (the control socket's creator: pid and a live pidfd); no lease held, no grant
 *   DF-01 owner = this VM and connected: one "panel lease HDMI-A-1", a probe on the lessee's fd, one
 *         "display 1 attach ..." with the guest list, mm, serial and name; status attached
 *   DF-02 the owner changes to another VM: "display 1 detach", then the lease closed; status idle; no lease asked
 *   DF-03 (owner ruling 2026-12-26 «1 - A», D-DISP-HPD-SLEEP-01 F-A; replaces "detach, lease closed") the connector
 *         disconnects (a hotplug event) while attached: no detach (the guest display stays attached), the lease closed;
 *         a second disconnected pass changes nothing
 *   DF-54 (F-A) the same monitor connects again (identical probe): a new lease and probe, no detach and no second
 *         attach; status attached on the new lease
 *   DF-55 (F-A) it connects again with another descriptor: exactly one detach immediately followed by one attach in the
 *         same pass (the reference's reconfigure shape: VZ unplug + newDisplay + setModeList in one block), the new
 *         descriptor attached
 *   DF-56 (F-A) the owner changes while the guest display is held without its monitor: one detach, status idle
 *   DF-04 a connect while another VM owns the panel: nothing asked
 *   DF-05 "err no-slot": status no-slot, the lease closed, no further request until the owner changes
 *   DF-06 the lease refused: retried every 20 ms for 3 s, then every 1 s; the next grant attaches
 *   DF-07 uevent: a drm change of this card with HOTPLUG=1 is a hotplug; another card, no HOTPLUG, another subsystem
 *         are not
 *   DF-08 connected with no mode: status probe-empty, the lease held, no attach; re-probed on a hotplug event
 *   DF-09 the panel back with this VM: a new lease and attach
 *   DF-10 another attach refusal: status attach-refused, lease closed; retried on the next hotplug event
 *   DF-11 disp_free while attached: detach, lease closed
 * U4 R2 (QMAC 20261207T163236Z HOLD).  Oracle additions: Linux drm_lease.c drm_mode_get_lease_ioctl (a lessee's
 * GET_LEASE lists its leased objects; _drm_lease_revoke empties them), drm_auth.c drm_master_release (a released real
 * master revokes its lessees' leases), drm_ioctl.c (GET_LEASE is DRM_MASTER; a lessee is current master only while its
 * lease owner is the device's master, drm_is_current_master_locked); the U4 follow contract (active and connected:
 * attached with a lease; inactive or disconnected: detached, the lease closed).
 *   DF-12 attached, the lease revoked (the gpu0r released and re-took the panel, or was replaced) while the owner and
 *         the connection stay: the old attach is detached, a new lease asked, probed and attached
 *   DF-13 probe-empty with a revoked lease and no hotplug: a new lease is asked; its probe attaches
 *   DF-14 a refused detach ("err busy") at deactivation: the lease is closed, the detach retried until acknowledged,
 *         then nothing more; the next activation attaches after it
 *   DF-15 a detach whose reply is lost: retried; an activation while it is still owed attaches only after its
 *         acknowledgement (the new attach is never followed by the old detach)
 *   DF-16 an attach applied by the gpu0r whose reply is lost: a deactivation detaches it; while still active it is
 *         detached and attached again
 * U4 R3 (QMAC 20261207T172726Z HOLD).  Oracle additions: libdrm drmModeGetLease (xf86drmMode.c, 2.4.123) returns NULL
 * when its GET_LEASE ioctl or its allocation fails (errno from either); drm_ioctl.c answers a DRM_MASTER ioctl of a
 * file that is not current master with EACCES (drm_ioctl_permit); qdev-host U5 ends every lease before the panel's
 * DROP_MASTER (kms_release), and drm_master_release revokes a released master's lessees.
 *   DF-17 attached; GET_LEASE fails transiently (ENOMEM) for several passes, then succeeds: no detach, no new lease,
 *         the same lease fd, still attached
 *   DF-18 attached; GET_LEASE answers EACCES (the lessee is no longer current master: the lease is lost): detached,
 *         a new lease and attach
 * U4 R4 (QMAC 20261207T173754Z HOLD; the class-wide table is in the R4 request):
 *   DF-20 probe-empty, a hotplug event while GET_LEASE fails transiently: no probe or attach that pass, the lease kept;
 *         the next pass with an answered query probes (the hotplug is not lost) and attaches
 *   DF-21 an unanswered attach owes a detach; GET_LEASE then fails transiently: the owed detach is retried
 *         (acknowledged) but nothing is probed or attached that pass; the next answered pass re-attaches
 *   DF-22 an attach answered with a malformed line is uncertain like an unanswered one: detached, attached again
 *   DF-23 an attach the gpu0r leaves unanswered until the request's bound (silent): uncertain, as DF-22
 *   DF-24 a detach answered with a malformed line stays owed; "err not-attached" acknowledges it
 *   DF-25 "ok lease ..." without a descriptor is no lease: waiting-lease, retried; the next grant attaches
 *   DF-26 disp_free with a gpu0r whose detach reply never ends and is always readable: within the exit budget, lease
 *         closed
 * U4 R5 (QMAC 20261207T175527Z HOLD):
 *   DF-27 active, an uncertain (unanswered) attach keeps its lease; the owed detach is then refused ("err busy"): the
 *         same fd is kept, nothing is attached while it is owed; once acknowledged the same lease is probed and
 *         attached again
 *   DF-28 attached, the lease confirmed lost (revoked); the owed detach is refused: the old fd is closed, no new lease
 *         is asked while it is owed; once acknowledged a new lease is asked and attached
 *   DF-29 the no-uevent fallback: connected, owner unchanged, no hotplug event ever; the first probe finds no mode,
 *         modes appear later: a paced re-probe (DISP_REPROBE_MS) attaches once, and nothing is probed or attached
 *         again after it
 *   DF-19 disp_free with an owed detach to a gpu0r that accepts and stays silent: the lease is closed and disp_free
 *         returns within its exit budget (300 ms here), the initial attempt included
 * U4 R6 (lane L124, QMAC 20261207T182431Z HOLD; the state machine is in disp-follow.h).  The schedule clock is
 * injected (cfg.clock_ms): a case sets each pass's time, and the stand-in's lease reply and the probe double can
 * advance it while the pass is inside them.
 *   DF-29 (strengthened) no probe at all before DISP_REPROBE_MS after the empty probe; the re-probe exactly at it
 *   DF-30 the lease state re-evaluated at every pass while a detach is owed: an uncertain attach owes a detach;
 *         a) held, refused: the same fd, nothing attached or asked; b) unknown (ENOMEM), refused: the same;
 *         c) lost (revoked), refused: the old fd closed, no lease asked, nothing attached; d) no lease, refused: the
 *         same; e) acknowledged: a new lease (a new file), probed on it and attached in that pass, after the detach
 *   DF-31 the lease grant answers 900 ms into the pass and the probe is empty: no re-probe before 900 + 1000 ms, the
 *         re-probe and the single attach at it, nothing after; disp_next_ms points at it
 *   DF-32 an empty probe returning 300 ms after it began: no re-probe before 1300 ms, re-probed and attached at it
 *   DF-33 a lease refusal answered 500 ms into the pass: the retry DISP_RETRY_FAST_MS after the refusal, not earlier
 *   DF-34 the lease request cannot reach the gpu0r (transport): waiting-lease on the fast schedule
 *
 * U4 R7 (QMAC 20261207T184945Z HOLD).  Oracle: the state machine of disp-follow.h (a pass that cannot act on a due
 * event keeps it pending and is retried DISP_POLL_MS after the outcome that stopped it, read when that outcome arrived;
 * disp_next_ms never reports a deadline the last pass could not act on as due; a probe that did not run stays due).
 *   DF-35 probe-empty with a held lease, the re-probe deadline elapsed, GET_LEASE failing with EIO (classified unknown)
 *         and answering 100 ms into the pass: no probe; the next pass DISP_POLL_MS after the failed query (a bounded,
 *         nonzero wait, not 0); still unknown at it: the same; then the query recovers: one probe and one attach in
 *         that pass, nothing after (finding 1)
 *   DF-36 a) the first probe of a fresh lease cannot allocate its probe state (ENOMEM, the libc boundary double): no
 *         probe that pass, the lease kept, the next pass DISP_POLL_MS later; with no hotplug event the probe runs then
 *         and attaches on the same lease (finding 2); b) probe-empty, a hotplug event whose probe cannot allocate: the
 *         event is kept and the next pass, before the paced re-probe, probes and attaches
 *
 * U4 R8 (QMAC 20261207T191124Z HOLD).  Oracle: the loop invariant of disp-follow.h (disp_wakeup): no pass runs before
 * disp_next_ms() has elapsed, except for a relevant hotplug event; every pass leaves a nonzero wait.  The loop is
 * driven through disp_wakeup, the rule qdev-disp's poll loop calls for every wakeup.
 *   DF-37 a) blocked (unknown lease), then the panel goes to another VM before the retry: the idle pass past the retry
 *         leaves DISP_POLL_MS, and 8 more loop wakeups at the reported deadlines never see a zero wait; reactivated
 *         later: a new lease and an attach (finding 1); b) an owed detach refused while blocked, the owner leaves, the
 *         detach refused again on every inactive pass: one detach per paced pass, no zero wait; acknowledged, then
 *         reactivated and attached
 *   DF-38 48 unrelated wakeups during an unknown-lease streak run no pass and no query; the retry at its deadline runs
 *         (fails again), recovery at the next one probes and attaches; separately, a relevant hotplug before the
 *         paced re-probe runs a pass at once (finding 2)
 *   DF-39 the class: 6 seeded random sequences of 400 wakeups changing activity, connection, lease reply, attach and
 *         detach replies, GET_LEASE failures (EIO / EACCES), probe modes, probe allocation and revocation, with
 *         wakeup kinds timeout-at-deadline / unrelated-early / relevant-hotplug-early: a pass runs exactly when due or
 *         on a relevant hotplug; no zero wait after a pass; at most 1000 / DISP_RETRY_FAST_MS + 1 non-hotplug passes in
 *         any simulated second
 *
 * L118 U6b-2 DISP-SLOT-SCANOUT-01: the leased CRTC off before every lease close.  Oracle additions: the U6b-2 brief
 * (coordinator 2026-12-07: at every close site the lessee puts its CRTC off - SETCRTC fb 0 on the lessee fd, the CRTC
 * of the "ok lease ... crtc <id>" reply - and only then closes the fd; a refused off is logged and the fd closed anyway;
 * the lessor's lease end owes its own off, qdev-host U5); Linux drm_crtc.c drm_mode_setcrtc (fb 0 and no mode: the CRTC
 * off; drm_crtc_find with the lease filter: ENOENT for a CRTC of a revoked lease), drm_ioctl.c (SETCRTC is DRM_MASTER:
 * EACCES for a lessee whose lessor is not master).  The doubles record, per lessee file (its inode): the hook
 * (cfg.lease_closing), the SETCRTC, the close.  (Filed as DF-30..DF-37 on U4 R5; numbered DF-40..DF-47 since U4 R6..R9
 * took DF-30..DF-39.)
 *   DF-40 deactivation: the hook, then the off of CRTC 39 on the lease's fd, then its close
 *   DF-41 disconnection (no hook configured): the off, then the close
 *   DF-42 a lost lease (revoked): the off is refused (ENOENT), logged; the fd closed after it; a new lease attached
 *   DF-43 "err no-slot": the off before the close
 *   DF-44 a refused attach: the off before the close
 *   DF-45 exit (disp_free): the off before the close
 *   DF-46 a refused off at deactivation (EACCES: not current master): logged, the fd closed anyway, status idle
 *   DF-47 a grant reply that names no CRTC: the lessee's one CRTC (GETRESOURCES) is the one put off
 *
 * D-L165-SLOT-REPLAY-REFUSED-HOST-STATE (lane L165).  Oracle: the FIX_CANDIDATE (AUDIT-DRAFT-SLOT-REPLAY-REFUSED-HOST-
 * STATE.md section 4 K1): a kept attach ends as the same request served at once ends - disp-follow.h's terminals of an
 * attach reply ("ok": attached; another "err": attach-refused, the lease close, retried at the next hotplug event; no
 * outcome: uncertain, a detach owed, then probed and attached again) - and qdev-host's lines "ok kept <k> <n> mode(s)"
 * and "display <k> status" -> "ok status <k> pending|attached|refused|none".  A kept attach counts as attached for
 * every removal rule.
 *   DF-48 "ok kept": status attach-kept, the lease held; pending at three passes: one status request per pass, no
 *         attach, lease or detach, the next pass within DISP_POLL_MS; then attached: status attached, no more status
 *         requests, the same lease
 *   DF-49 refused: attach-refused, the lease close (the hook, CRTC 39 off, the close), nothing until a hotplug event;
 *         that event: a new lease and attach
 *   DF-50 none: a detach, then probed and attached again
 *   DF-51 a deactivation while kept: a detach, the lease close, no status request
 *   DF-52 a status unanswered, malformed, "err unknown" (an older gpu0r), another slot's or with extra words: still
 *         attach-kept with the same lease, the next pass within DISP_POLL_MS, no detach; then attached
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#define drmModeGetResources t_drmModeGetResources
#define drmModeGetConnector t_drmModeGetConnector
#define drmModeGetProperty t_drmModeGetProperty
#define drmModeGetPropertyBlob t_drmModeGetPropertyBlob
#define drmModeGetLease t_drmModeGetLease
/* L118 U6b-2: the lessee's SETCRTC and disp-follow.c's close(), recorded per lessee file (doubles below) */
#define drmModeSetCrtc t_drmModeSetCrtc
int t_close(int fd);
/* U4 R7 (DF-36): the libc allocation boundary of disp-follow.c.  T_calloc_fail allocations of T_calloc_fail_size bytes
 * fail with ENOMEM (the probe state's size; disp_new's state has another size); every other one is libc's. */
static int T_calloc_fail;
static size_t T_calloc_fail_size;
static void *t_calloc(size_t n, size_t size)
{
    if (T_calloc_fail > 0 && size == T_calloc_fail_size) {
        T_calloc_fail--;
        errno = ENOMEM;
        return NULL;
    }
    return calloc(n, size);
}
#define calloc t_calloc
#define close t_close
#include "disp-follow.c"
/* L177 R2: the grant API (disp-follow.h DISP_LEASE_GRANT); before it the tests still build and its cases fail */
#ifdef DISP_LEASE_GRANT
#define DL_GRANT(d, g) disp_lease_grant(d, g)
#else
typedef struct { uint64_t serial; pid_t lessor_pid; int lessor_pidfd; } disp_grant_t;
#define DL_GRANT(d, g) ((void)(d), (void)(g), false)
#endif
#undef close
#undef calloc

/* U4 R6: the injected schedule clock (cfg.clock_ms).  Each case still states a pass's time: disp_step(d, t, hp) below
 * sets the clock to t and runs one pass, and the doubles may advance it while the pass is inside them (a slow lease
 * reply, a slow probe), so a deadline read at an event inside the pass sees the event's time.  (disp_step) and
 * (disp_next_ms) in parentheses are the production functions. */
static pthread_mutex_t T_mu = PTHREAD_MUTEX_INITIALIZER;
static double T_now;
/* U4 R9 (DF-39): time passing inside a pass.  While disp_wakeup runs (t_wakeup), every schedule-clock read after its
 * first (the due check, at the wakeup's own time) moves the clock by 0 .. T_jitter_max ms (seeded), so deadlines come
 * due while a pass runs.  Off (0) elsewhere. */
static unsigned T_jitter_max;
static uint64_t T_jitter_rs = 1;
static bool T_in_wakeup;
static int T_reads;
static double t_clock(void *ctx)
{
    (void)ctx;
    pthread_mutex_lock(&T_mu);
    if (T_in_wakeup && T_jitter_max && T_reads++ > 0) {
        T_jitter_rs = T_jitter_rs * 6364136223846793005ULL + 1442695040888963407ULL;
        T_now += (double)((T_jitter_rs >> 33) % (T_jitter_max + 1));
    }
    double t = T_now;
    pthread_mutex_unlock(&T_mu);
    return t;
}
static void t_set(double t) { pthread_mutex_lock(&T_mu); T_now = t; pthread_mutex_unlock(&T_mu); }
static void t_advance(double ms) { pthread_mutex_lock(&T_mu); T_now += ms; pthread_mutex_unlock(&T_mu); }
static disp_status_t t_step(disp_t *d, double t, bool hp) { t_set(t); return (disp_step)(d, hp); }
static int t_next_ms(const disp_t *d, double t) { t_set(t); return (disp_next_ms)(d); }
static bool t_wakeup(disp_t *d, double t, bool hp)   /* U4 R8; R9: the jitter applies inside it only */
{
    t_set(t);
    T_reads = 0;
    T_in_wakeup = true;
    const bool ran = (disp_wakeup)(d, hp);
    T_in_wakeup = false;
    return ran;
}
#define disp_step(d, t, hp) t_step((d), (t), (hp))
#define disp_next_ms(d, t) t_next_ms((d), (t))
#define disp_wakeup(d, t, hp) t_wakeup((d), (t), (hp))

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ the lessee's DRM probe (doubles) */
static struct {
    int nmodes;
    drmModeModeInfo modes[8];
    uint32_t mm_w, mm_h;
    uint8_t edid[128];
    bool with_edid;
    int probes;                       /* GETCONNECTOR calls (forced probes) */
    int probe_fd;                     /* the fd of the last one */
    double probe_advance_ms;          /* U4 R6: each probe takes this long on the schedule clock */
} P;
drmModeResPtr t_drmModeGetResources(int fd)
{
    drmModeResPtr r = calloc(1, sizeof(*r));      /* a lessee sees its leased objects only */
    r->count_connectors = 1; r->connectors = calloc(1, sizeof(uint32_t)); r->connectors[0] = 2;
    r->count_crtcs = 1; r->crtcs = calloc(1, sizeof(uint32_t)); r->crtcs[0] = 39;
    return r;
}
drmModeConnectorPtr t_drmModeGetConnector(int fd, uint32_t id)
{
    if (id != 2) { errno = ENOENT; return NULL; }
    P.probes++; P.probe_fd = fd;
    if (P.probe_advance_ms > 0) t_advance(P.probe_advance_ms);
    drmModeConnectorPtr c = calloc(1, sizeof(*c));
    c->connector_id = 2; c->connector_type = DRM_MODE_CONNECTOR_HDMIA; c->connector_type_id = 1;
    c->connection = P.nmodes ? DRM_MODE_CONNECTED : DRM_MODE_CONNECTED;
    c->mmWidth = P.mm_w; c->mmHeight = P.mm_h;
    c->count_modes = P.nmodes;
    c->modes = calloc(P.nmodes ? (size_t)P.nmodes : 1, sizeof(drmModeModeInfo));
    memcpy(c->modes, P.modes, sizeof(drmModeModeInfo) * (size_t)P.nmodes);
    c->count_props = 1; c->props = calloc(1, sizeof(uint32_t)); c->prop_values = calloc(1, sizeof(uint64_t));
    c->props[0] = 700; c->prop_values[0] = P.with_edid ? 800 : 0;
    return c;
}
drmModePropertyPtr t_drmModeGetProperty(int fd, uint32_t id)
{
    if (id != 700) return NULL;
    drmModePropertyPtr p = calloc(1, sizeof(*p));
    p->prop_id = 700; snprintf(p->name, sizeof(p->name), "EDID"); p->flags = DRM_MODE_PROP_BLOB;
    return p;
}
drmModePropertyBlobPtr t_drmModeGetPropertyBlob(int fd, uint32_t id)
{
    if (id != 800 || !P.with_edid) return NULL;
    drmModePropertyBlobPtr b = calloc(1, sizeof(*b));
    b->id = 800; b->length = sizeof(P.edid); b->data = malloc(sizeof(P.edid));
    memcpy(b->data, P.edid, sizeof(P.edid));
    return b;
}
static drmModeModeInfo mode(uint16_t w, uint16_t h, uint32_t clock, uint16_t ht, uint16_t vt, uint32_t flags, bool pref)
{
    drmModeModeInfo m = { 0 };
    m.hdisplay = w; m.vdisplay = h; m.clock = clock; m.htotal = ht; m.vtotal = vt; m.flags = flags;
    m.type = DRM_MODE_TYPE_DRIVER | (pref ? DRM_MODE_TYPE_PREFERRED : 0);
    return m;
}
/* the monitor: DRM order puts 1920x1080 first; the preferred 2560x1440 second; an interlaced and a duplicate entry */
static void monitor(void)
{
    memset(&P, 0, sizeof(P));
    P.nmodes = 5;
    P.modes[0] = mode(1920, 1080, 148500, 2200, 1125, 0, false);                        /* 60 Hz */
    P.modes[1] = mode(2560, 1440, 244800, 2720, 1500, 0, true);                         /* 60 Hz, preferred */
    P.modes[2] = mode(1920, 1080, 74250, 2200, 1125, DRM_MODE_FLAG_INTERLACE, false);   /* 60 Hz interlaced */
    P.modes[3] = mode(1920, 1080, 148500, 2200, 1125, 0, false);                        /* the same as [0] */
    P.modes[4] = mode(1280, 720, 90000, 1600, 750, 0, false);                           /* 75 Hz */
    P.mm_w = 600; P.mm_h = 340;
    P.with_edid = true;
    P.edid[0] = 0x00; for (int i = 1; i < 7; i++) P.edid[i] = 0xff; P.edid[7] = 0x00;
    P.edid[12] = 0x04; P.edid[13] = 0x03; P.edid[14] = 0x02; P.edid[15] = 0x01;            /* serial 0x01020304 */
    uint8_t *dsc = P.edid + 54 + 18;                                                    /* the second descriptor */
    dsc[0] = 0; dsc[1] = 0; dsc[2] = 0; dsc[3] = 0xFC; dsc[4] = 0;
    const char *nm = "DELL U2720Q\n";
    memset(dsc + 5, ' ', 13);
    memcpy(dsc + 5, nm, strlen(nm));
}
static const char *kExpectedModes = "2560x1440@60.000000,1920x1080@60.000000,1280x720@75.000000";

/* ------------------------------------------------------------------ the stand-in gpu0r */
static struct {
    pthread_mutex_t mu;
    char path[300];
    int lfd;
    volatile bool stop;
    char lease_reply[128];            /* "" = grant */
    char attach_reply[128];           /* "" = "ok attached"; "(drop)" = applied, the connection closed without a reply */
    char detach_reply[128];           /* "" = "ok detached"; "(drop)" = the connection closed without a reply */
    int leases, attaches, detaches, granted;
    char last_attach[1024];
    char lines[64][160]; int nlines;
    struct { ino_t ino; bool revoked; } grant[256];  /* each lessee memfd (its inode) and whether its lease is revoked */
    int ngrant;
    int query_errno, query_fails;     /* U4 R3: the next query_fails GET_LEASE calls fail with query_errno */
    double silent_until;              /* U4 R3: "(silent)" detach: accepted, unanswered, until this monotonic time */
    int held[16]; int nheld;          /* the silent connections, closed at reset_gpu */
    double lease_advance_ms;          /* U4 R6: a "panel lease" reply (grant or refusal) takes this long on the
                                       * schedule clock */
    double query_fail_advance_ms;     /* U4 R7: a failing GET_LEASE returns this long after it began (schedule clock) */
    int queries;                      /* U4 R8: GET_LEASE calls since reset_gpu */
    bool grant_no_crtc;               /* U6b-2: the grant names no CRTC ("ok lease <n> connector <name>") */
    char status_reply[128];           /* SLOT-REPLAY: "display <k> status": "" = "err unknown" (an older gpu0r);
                                       * "(drop)" = the connection closed without a reply */
    int statuses;                     /* SLOT-REPLAY: "display <k> status" requests */
} G = { .mu = PTHREAD_MUTEX_INITIALIZER };
static double mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
/* U4 R2: GET_LEASE on a lessee's fd (drm_mode_get_lease_ioctl): its leased objects (HDMI-A-1 and CRTC 39), none once
 * revoked (_drm_lease_revoke; drm_master_release revokes a released master's lessees) */
drmModeObjectListPtr t_drmModeGetLease(int fd)
{
    struct stat st;
    if (fstat(fd, &st) < 0) return NULL;
    pthread_mutex_lock(&G.mu);
    G.queries++;
    if (G.query_fails > 0) {                       /* libdrm: the ioctl or its allocation failed */
        G.query_fails--;
        int e = G.query_errno;
        const double late = G.query_fail_advance_ms;
        pthread_mutex_unlock(&G.mu);
        if (late > 0) t_advance(late);             /* U4 R7: the failure is answered this much later */
        errno = e;
        return NULL;
    }
    pthread_mutex_unlock(&G.mu);
    int found = -1;
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < G.ngrant; i++) if (G.grant[i].ino == st.st_ino) found = G.grant[i].revoked ? 0 : 1;
    pthread_mutex_unlock(&G.mu);
    if (found < 0) { errno = EACCES; return NULL; }
    drmModeObjectListPtr l = calloc(1, sizeof(*l) + 2 * sizeof(uint32_t));   /* as libdrm: one block, drmFree */
    if (found) { l->count = 2; l->objects[0] = 2; l->objects[1] = 39; }
    return l;
}
static void revoke_all(void)          /* the gpu0r revoked every lease it granted (released the panel, or went away) */
{
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < G.ngrant; i++) G.grant[i].revoked = true;
    pthread_mutex_unlock(&G.mu);
}
static void g_send_fd(int c, const char *line, int fd)
{
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    memset(&u, 0, sizeof(u));
    struct iovec iov = { .iov_base = (void *)line, .iov_len = strlen(line) };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS; h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof(int));
    if (sendmsg(c, &m, MSG_NOSIGNAL) < 0) perror("stand-in sendmsg");
}
/* U4 R4: a reply that never ends and is always readable: 4 KiB blocks of 'x', no newline, sent as fast as the client
 * reads them (blocking sends keep the socket buffer full) for 2 s (a bound for an unbounded client) */
static void *g_stream(void *arg)
{
    int c = *(int *)arg;
    free(arg);
    static const char blk[4096] = { [0 ... 4095] = 'x' };
    struct timeval tv = { .tv_sec = 0, .tv_usec = 100000 };
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    double end = mono_ms() + 2000;
    while (mono_ms() < end) {
        if (send(c, blk, sizeof(blk), MSG_NOSIGNAL) < 0 && errno != EAGAIN && errno != EWOULDBLOCK) break;   /* gone */
    }
    close(c);
    return NULL;
}
static void *g_serve(void *arg)
{
    (void)arg;
    while (!G.stop) {
        struct pollfd p = { .fd = G.lfd, .events = POLLIN };
        if (poll(&p, 1, 50) <= 0) continue;
        int c = accept4(G.lfd, NULL, NULL, SOCK_CLOEXEC);
        if (c < 0) continue;
        char line[1024]; size_t n = 0; char ch;
        while (n + 1 < sizeof(line) && recv(c, &ch, 1, 0) == 1 && ch != '\n') line[n++] = ch;
        line[n] = 0;
        pthread_mutex_lock(&G.mu);
        if (G.nlines < 64) snprintf(G.lines[G.nlines++], sizeof(G.lines[0]), "%.150s", line);
        if (!strncmp(line, "panel lease ", 12)) {
            G.leases++;
            if (G.lease_advance_ms > 0) t_advance(G.lease_advance_ms);   /* U4 R6: the reply arrives this much later */
            if (G.lease_reply[0]) { char r[160]; snprintf(r, sizeof(r), "%s\n", G.lease_reply); send(c, r, strlen(r), MSG_NOSIGNAL); }
            else {
                int fd = memfd_create("stand-in-lessee", MFD_CLOEXEC);
                struct stat st;
                if (fd >= 0 && fstat(fd, &st) == 0 && G.ngrant < 256) {
                    G.grant[G.ngrant].ino = st.st_ino; G.grant[G.ngrant].revoked = false; G.ngrant++;
                }
                char r[1100]; snprintf(r, sizeof(r), "ok lease %d connector %s%s\n", ++G.granted, line + 12,
                                       G.grant_no_crtc ? "" : " crtc 39");
                g_send_fd(c, r, fd);
                close(fd);
            }
        } else if (strstr(line, " attach ") && !strcmp(G.attach_reply, "(silent)") && G.nheld < 16) {
            G.attaches++;                          /* U4 R4: applied, never answered (closed at reset_gpu) */
            snprintf(G.last_attach, sizeof(G.last_attach), "%s", line);
            G.held[G.nheld++] = c;
            c = -1;
        } else if (strstr(line, " detach") && !strcmp(G.detach_reply, "(stream)")) {
            G.detaches++;                          /* U4 R4: an endless reply with no newline (its own thread) */
            pthread_t t;
            int *cp = malloc(sizeof(int));
            *cp = c;
            c = -1;
            pthread_create(&t, NULL, g_stream, cp);
            pthread_detach(t);
        } else if (strstr(line, " attach ")) {
            G.attaches++;
            snprintf(G.last_attach, sizeof(G.last_attach), "%s", line);
            if (strcmp(G.attach_reply, "(drop)")) {
                char r[160]; snprintf(r, sizeof(r), "%s\n", G.attach_reply[0] ? G.attach_reply : "ok attached");
                send(c, r, strlen(r), MSG_NOSIGNAL);
            }
        } else if (strstr(line, " detach") && !strcmp(G.detach_reply, "(silent)") && mono_ms() < G.silent_until &&
                   G.nheld < 16) {
            G.detaches++;
            G.held[G.nheld++] = c;                 /* accepted and read, never answered (closed at reset_gpu) */
            c = -1;
        } else if (strstr(line, " detach")) {
            G.detaches++;
            if (strcmp(G.detach_reply, "(drop)")) {      /* "(silent)" past silent_until answers normally */
                const bool plain = !G.detach_reply[0] || !strcmp(G.detach_reply, "(silent)");
                char r[160]; snprintf(r, sizeof(r), "%s\n", plain ? "ok detached" : G.detach_reply);
                send(c, r, strlen(r), MSG_NOSIGNAL);
            }
        } else if (!strncmp(line, "display ", 8) && strstr(line, " status") && G.status_reply[0]) {
            G.statuses++;
            if (strcmp(G.status_reply, "(drop)")) {
                char r[160]; snprintf(r, sizeof(r), "%s\n", G.status_reply);
                send(c, r, strlen(r), MSG_NOSIGNAL);
            }
        } else {
            if (!strncmp(line, "display ", 8) && strstr(line, " status")) G.statuses++;
            send(c, "err unknown\n", 12, MSG_NOSIGNAL);
        }
        pthread_mutex_unlock(&G.mu);
        if (c >= 0) close(c);
    }
    return NULL;
}
static int nth_line(const char *prefix)   /* the index of the last recorded line starting with prefix; -1 none */
{
    int at = -1;
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < G.nlines; i++) if (!strncmp(G.lines[i], prefix, strlen(prefix))) at = i;
    pthread_mutex_unlock(&G.mu);
    return at;
}

/* ------------------------------------------------------------------ U6b-2: the lease close, per lessee file */
/* the event log (main thread only): 'H' the hook, 'O' a SETCRTC (crtc, fb, the errno it got), 'C' a close; ino the
 * lessee file's inode (the stand-in's memfd), 0 for a file that is no lessee's */
static struct { char op; ino_t ino; uint32_t crtc, fb; int err; int hook_fd; } EV[256];
static int nev;
static int off_errno;                 /* SETCRTC answers this (EACCES: the lessee is not current master); 0: by lease */
static ino_t lessee_ino(int fd)
{
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) return 0;
    ino_t ino = 0;
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < G.ngrant; i++) if (G.grant[i].ino == st.st_ino) ino = st.st_ino;
    pthread_mutex_unlock(&G.mu);
    return ino;
}
static bool lessee_revoked(ino_t ino)
{
    bool r = false;
    pthread_mutex_lock(&G.mu);
    for (int i = 0; i < G.ngrant; i++) if (G.grant[i].ino == ino) r = G.grant[i].revoked;
    pthread_mutex_unlock(&G.mu);
    return r;
}
static void ev_add(char op, ino_t ino, uint32_t crtc, uint32_t fb, int err, int hook_fd)
{
    if (nev < 256) { EV[nev].op = op; EV[nev].ino = ino; EV[nev].crtc = crtc; EV[nev].fb = fb; EV[nev].err = err;
                     EV[nev].hook_fd = hook_fd; nev++; }
}
/* drm_mode_setcrtc on a lessee's file: ENOENT for the CRTC of a revoked lease (drm_crtc_find), else off_errno */
int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conns, int n,
                     drmModeModeInfoPtr mode)
{
    ino_t ino = lessee_ino(fd);
    int e = off_errno ? off_errno : ino && lessee_revoked(ino) ? ENOENT : ino ? 0 : EBADF;
    ev_add('O', ino, crtc, fb, e, -1);
    if (e) { errno = e; return -e; }
    return 0;
}
int t_close(int fd)
{
    ino_t ino = lessee_ino(fd);
    if (ino) ev_add('C', ino, 0, 0, 0, -1);
    return close(fd);
}
static int hook_calls;
static void on_lease_closing(void *ctx, int lfd, uint32_t crtc)
{
    hook_calls++;
    ev_add('H', lessee_ino(lfd), crtc, 0, 0, lfd);
}
/* the close of lessee file ino: "ok" when it is [the hook with its fd and CRTC 39, then] the off of CRTC 39 (fb 0) on
 * it, then one close, nothing of it after; else what is wrong */
static const char *close_order(ino_t ino, bool hook, int want_err)
{
    int h = -1, o = -1, c = -1, closes = 0, after = 0;
    for (int i = 0; i < nev; i++) {
        if (EV[i].ino != ino || !ino) continue;
        if (EV[i].op == 'H' && h < 0) h = i;
        if (EV[i].op == 'O' && o < 0 && EV[i].fb == 0) o = i;
        if (EV[i].op == 'C') { if (c < 0) c = i; closes++; }
        if (c >= 0 && i > c) after++;
    }
    if (!ino) return "no lessee file";
    if (hook && h < 0) return "no hook";
    if (hook && EV[h].crtc != 39) return "the hook got another CRTC";
    if (o < 0) return "no CRTC off";
    if (EV[o].crtc != 39) return "the off of another CRTC";
    if (EV[o].err != want_err) return "the off answered otherwise";
    if (c < 0) return "not closed";
    if (closes != 1) return "closed more than once";
    if (hook && !(h < o)) return "the off before the hook";
    if (!(o < c)) return "closed before the off";
    if (after) return "used after its close";
    return "ok";
}
static ino_t lease_ino_now(const disp_t *d) { return lessee_ino(disp_lease_fd(d)); }
static ino_t last_grant_ino(void)
{
    pthread_mutex_lock(&G.mu);
    ino_t ino = G.ngrant ? G.grant[G.ngrant - 1].ino : 0;
    pthread_mutex_unlock(&G.mu);
    return ino;
}
/* disp-follow.c's log lines (stderr) during a call sequence */
static int lg_fd = -1, lg_saved = -1;
static void lg_begin(void)
{
    fflush(stderr);
    if (lg_fd < 0) lg_fd = memfd_create("disp-follow-test-log", MFD_CLOEXEC);
    if (ftruncate(lg_fd, 0) < 0 || lseek(lg_fd, 0, SEEK_SET) < 0) { perror("log"); exit(2); }
    lg_saved = dup(2);
    dup2(lg_fd, 2);
}
static const char *lg_end(void)
{
    static char buf[16384];
    fflush(stderr);
    ssize_t n = pread(lg_fd, buf, sizeof(buf) - 1, 0);
    buf[n > 0 ? n : 0] = 0;
    dup2(lg_saved, 2); close(lg_saved);
    fputs(buf, stderr);
    return buf;
}

/* ------------------------------------------------------------------ the files */
static char dir[256], owner_file[300], status_file[400];
static void put(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}
static void set_owner(const char *id) { char b[64]; snprintf(b, sizeof(b), "%s\n", id); put(owner_file, b); }
static void set_status(const char *s) { char b[64]; snprintf(b, sizeof(b), "%s\n", s); put(status_file, b); }
static disp_cfg_t cfg;
static void reset_gpu(void)
{
    pthread_mutex_lock(&G.mu);
    G.lease_reply[0] = 0; G.attach_reply[0] = 0; G.detach_reply[0] = 0;
    G.query_fails = 0; G.query_errno = 0; G.silent_until = 0; G.lease_advance_ms = 0; G.query_fail_advance_ms = 0;
    G.queries = 0;
    G.status_reply[0] = 0; G.statuses = 0;
    for (int i = 0; i < G.nheld; i++) close(G.held[i]);
    G.nheld = 0;
    G.leases = G.attaches = G.detaches = 0; G.last_attach[0] = 0; G.nlines = 0;
    pthread_mutex_unlock(&G.mu);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(dir, sizeof(dir), "/tmp/disp-follow-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(owner_file, sizeof(owner_file), "%s/display-owner", dir);
    char p[400];
    snprintf(p, sizeof(p), "%s/class", dir); mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/class/drm", dir); mkdir(p, 0755);
    snprintf(p, sizeof(p), "%s/class/drm/card2-HDMI-A-1", dir); mkdir(p, 0755);
    snprintf(status_file, sizeof(status_file), "%s/class/drm/card2-HDMI-A-1/status", dir);
    snprintf(p, sizeof(p), "%s/101-gpu0r", dir); mkdir(p, 0755);
    snprintf(G.path, sizeof(G.path), "%s/101-gpu0r/control.sock", dir);
    G.lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(G.path) >= sizeof(a.sun_path)) { fprintf(stderr, "socket path too long\n"); return 2; }
    memcpy(a.sun_path, G.path, strlen(G.path) + 1);
    if (G.lfd < 0 || bind(G.lfd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(G.lfd, 8) < 0) { perror("stand-in"); return 2; }
    pthread_t th;
    pthread_create(&th, NULL, g_serve, NULL);
    cfg = (disp_cfg_t){ .vmid = "101", .connector = "HDMI-A-1", .card = "card2", .control = G.path, .slot = 1,
                        .owner_file = owner_file, .sysfs_root = dir, .clock_ms = t_clock };

    /* DF-01 */
    monitor(); reset_gpu(); set_owner("101"); set_status("connected");
    disp_t *d = disp_new(&cfg);
    disp_status_t st = disp_step(d, 0, false);
    char want[512];
    snprintf(want, sizeof(want), "display 1 attach %s mm=600x340 serial=16909060 name=DELL%%20U2720Q", kExpectedModes);
    CHECK(G.leases == 1 && nth_line("panel lease HDMI-A-1") == 0 && disp_lease_fd(d) >= 0 && P.probes == 1 &&
          P.probe_fd == disp_lease_fd(d), "DF-01 one lease asked (%d), held (fd %d), probed on the lessee's fd (%d probes)",
          G.leases, disp_lease_fd(d), P.probes);
    CHECK(G.attaches == 1 && !strcmp(G.last_attach, want) && st == DISP_ATTACHED, "DF-01 one attach: '%s' (status %s)",
          G.last_attach, disp_status_name(st));
    /* DF-53 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2: the grant names its lessor - the instance whose control socket
     * answered (here this process: the stand-in serves on a thread of it) - and its serial */
    disp_grant_t g15 = { 0 };
    const bool have15 = DL_GRANT(d, &g15);
    struct pollfd pf15 = { .fd = g15.lessor_pidfd, .events = POLLIN };
    const bool live15 = have15 && g15.lessor_pidfd >= 0 && poll(&pf15, 1, 0) == 0;
    CHECK(have15 && g15.serial == 1 && g15.lessor_pid == getpid() && live15, "DF-53 the grant: held %d, serial %llu "
          "(expected 1), lessor pid %d (expected this process, %d), its pidfd %d (live %d)", have15,
          (unsigned long long)g15.serial, (int)g15.lessor_pid, (int)getpid(), g15.lessor_pidfd, live15);
    /* DF-02 */
    set_owner("102");
    st = disp_step(d, 300, false);
    int det = nth_line("display 1 detach");
    const bool no_grant15 = DL_GRANT(d, (disp_grant_t *)NULL);
    CHECK(G.detaches == 1 && det > nth_line("display 1 attach") && disp_lease_fd(d) < 0 && st == DISP_IDLE &&
          G.leases == 1, "DF-02 owner 102: detach (%d), lease closed (fd %d), status %s, no lease asked (%d)", G.detaches,
          disp_lease_fd(d), disp_status_name(st), G.leases);
    /* DF-04 */
    st = disp_step(d, 600, true);
    CHECK(G.leases == 1 && G.attaches == 1 && st == DISP_IDLE, "DF-04 connected while 102 owns the panel: nothing asked "
          "(leases %d, attaches %d)", G.leases, G.attaches);
    /* DF-09 */
    set_owner("101");
    st = disp_step(d, 900, false);
    CHECK(G.leases == 2 && G.attaches == 2 && disp_lease_fd(d) >= 0 && st == DISP_ATTACHED, "DF-09 the panel back with "
          "101: a new lease (%d) and attach (%d)", G.leases, G.attaches);
    {
        disp_grant_t g = { 0 };
        const bool have = DL_GRANT(d, &g);
        CHECK(!no_grant15 && have && g.serial == 2 && g.lessor_pid == getpid() && g.lessor_pidfd >= 0, "DF-53 after the "
              "lease closed no grant is reported (%d); the next lease's grant: serial %llu (expected 2), lessor pid %d, "
              "pidfd %d", no_grant15, (unsigned long long)g.serial, (int)g.lessor_pid, g.lessor_pidfd);
    }
    /* DF-03 (owner ruling «1 - A»: F-A) */
    set_status("disconnected");
    st = disp_step(d, 1000, true);
    const int leases03 = G.leases;
    disp_status_t st03b = disp_step(d, 1250, false);
    CHECK(G.detaches == 1 && disp_lease_fd(d) < 0 && st == DISP_ATTACHED && st03b == DISP_ATTACHED &&
          G.leases == leases03 && G.detaches == 1, "DF-03 disconnected: no detach (%d), lease closed (fd %d), the guest "
          "display kept (status %s, then %s), no lease asked while disconnected (%d)", G.detaches, disp_lease_fd(d),
          disp_status_name(st), disp_status_name(st03b), G.leases - leases03);
    /* DF-54 */
    {
        const int probes = P.probes, attaches = G.attaches;
        set_status("connected");
        st = disp_step(d, 1500, true);
        CHECK(G.leases == leases03 + 1 && P.probes == probes + 1 && disp_lease_fd(d) >= 0 && G.attaches == attaches &&
              G.detaches == 1 && st == DISP_ATTACHED, "DF-54 the same monitor back: a new lease (%d) and probe (%d), no "
              "attach (%d) and no detach (%d), status %s", G.leases - leases03, P.probes - probes, G.attaches - attaches,
              G.detaches - 1, disp_status_name(st));
    }
    /* DF-11 */
    int dets = G.detaches;
    disp_free(d);
    CHECK(st == DISP_ATTACHED && G.detaches == dets + 1, "DF-11 freed while attached: detach (%d -> %d)", dets, G.detaches);

    /* DF-55 (F-A) */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    set_status("disconnected");
    disp_step(d, 250, true);
    P.mm_w = 700;                                   /* the monitor comes back with another descriptor */
    set_status("connected");
    {
        const int lines0 = G.nlines, det0 = G.detaches, att0 = G.attaches;
        st = disp_step(d, 500, true);
        char want55[512];
        snprintf(want55, sizeof(want55), "display 1 attach %s mm=700x340 serial=16909060 name=DELL%%20U2720Q",
                 kExpectedModes);
        const int det = nth_line("display 1 detach"), att = nth_line("display 1 attach");
        CHECK(G.detaches == det0 + 1 && G.attaches == att0 + 1 && det >= lines0 && att == det + 1 &&
              !strcmp(G.last_attach, want55) && st == DISP_ATTACHED, "DF-55 another descriptor: one detach (%d) then "
              "one attach (%d) in the same pass, back to back (lines %d, %d from %d): '%s', status %s",
              G.detaches - det0, G.attaches - att0, det, att, lines0, G.last_attach, disp_status_name(st));
    }
    disp_free(d);

    /* DF-56 (F-A) */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    set_status("disconnected");
    disp_step(d, 250, true);
    set_owner("102");
    st = disp_step(d, 500, false);
    CHECK(G.detaches == 1 && st == DISP_IDLE && disp_lease_fd(d) < 0, "DF-56 held without its monitor, the owner "
          "changes: one detach (%d), status %s", G.detaches, disp_status_name(st));
    disp_free(d);
    CHECK(G.detaches == 1, "DF-56 freed after that: no second detach (%d)", G.detaches);

    /* DF-05 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    snprintf(G.attach_reply, sizeof(G.attach_reply), "err no-slot");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    disp_step(d, 250, false); disp_step(d, 500, true);
    CHECK(st == DISP_NO_SLOT && disp_status(d) == DISP_NO_SLOT && G.leases == 1 && G.attaches == 1 &&
          disp_lease_fd(d) < 0, "DF-05 no-slot: status %s, one lease (%d) and attach (%d), lease closed",
          disp_status_name(disp_status(d)), G.leases, G.attaches);
    set_owner("102"); disp_step(d, 750, false);
    set_owner("101"); disp_step(d, 1000, false);
    CHECK(G.leases == 2 && G.attaches == 2, "DF-05 tried again once the owner changed (leases %d, attaches %d)", G.leases,
          G.attaches);
    disp_free(d);

    /* DF-06 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    snprintf(G.lease_reply, sizeof(G.lease_reply), "err not-master");
    d = disp_new(&cfg);
    int fast_next = -1;
    for (int t = 0; t < 3000; t += 20) {
        st = disp_step(d, t, false);
        if (t == 0) fast_next = disp_next_ms(d, 0);
    }
    int at_fast = G.leases;
    disp_step(d, 3000, false);
    disp_step(d, 3250, false);
    disp_step(d, 3500, false);
    disp_step(d, 3750, false);
    int at_3750 = G.leases;
    disp_step(d, 4000, false);
    CHECK(st == DISP_WAITING_LEASE && fast_next == 20 && at_fast == 150, "DF-06 refused: status %s, retried every %d ms "
          "for 3 s (%d requests)", disp_status_name(st), fast_next, at_fast);
    CHECK(at_3750 == 151 && G.leases == 152, "DF-06 then every 1 s: %d requests up to 3.75 s (polls at 3.25/3.5/3.75 s ask "
          "nothing), %d at 4 s", at_3750, G.leases);
    pthread_mutex_lock(&G.mu); G.lease_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 5000, false);
    CHECK(st == DISP_ATTACHED && G.attaches == 1 && disp_next_ms(d, 5000) <= DISP_POLL_MS, "DF-06 granted at 5 s: "
          "attached (%s)", disp_status_name(st));
    disp_free(d);

    /* DF-07 */
    d = disp_new(&cfg);
    static const char ev_yes[] = "change@/devices/platform/soc/ae00000.display/drm/card2\0ACTION=change\0"
                                 "DEVPATH=/devices/platform/soc/ae00000.display/drm/card2\0SUBSYSTEM=drm\0HOTPLUG=1\0"
                                 "DEVNAME=dri/card2\0SEQNUM=4242\0";
    static const char ev_other[] = "change@/devices/platform/soc/drm/card1\0ACTION=change\0"
                                   "DEVPATH=/devices/platform/soc/drm/card1\0SUBSYSTEM=drm\0HOTPLUG=1\0";
    static const char ev_nohp[] = "change@/devices/platform/soc/drm/card2\0ACTION=change\0"
                                  "DEVPATH=/devices/platform/soc/drm/card2\0SUBSYSTEM=drm\0";
    static const char ev_sub[] = "change@/devices/platform/soc/input/card2\0ACTION=change\0SUBSYSTEM=input\0HOTPLUG=1\0";
    bool y = disp_uevent_is_hotplug(d, ev_yes, sizeof(ev_yes)), o = disp_uevent_is_hotplug(d, ev_other, sizeof(ev_other));
    bool n = disp_uevent_is_hotplug(d, ev_nohp, sizeof(ev_nohp)), s = disp_uevent_is_hotplug(d, ev_sub, sizeof(ev_sub));
    CHECK(y && !o && !n && !s, "DF-07 uevent: card2 hotplug %d, card1 %d, no HOTPLUG %d, other subsystem %d", y, o, n, s);
    disp_free(d);

    /* DF-08 */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    disp_step(d, 250, false);
    CHECK(st == DISP_PROBE_EMPTY && disp_lease_fd(d) >= 0 && G.attaches == 0 && P.probes == 1, "DF-08 no mode: status %s, "
          "lease held, no attach, one probe until a hotplug event (%d)", disp_status_name(st), P.probes);
    monitor();
    st = disp_step(d, 300, true);
    CHECK(st == DISP_ATTACHED && G.attaches == 1 && G.leases == 1, "DF-08 the hotplug event's probe attaches (%s)",
          disp_status_name(st));
    disp_free(d);

    /* DF-10 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    snprintf(G.attach_reply, sizeof(G.attach_reply), "err port busy");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    disp_step(d, 250, false);
    CHECK(st == DISP_ATTACH_REFUSED && disp_lease_fd(d) < 0 && G.leases == 1 && G.attaches == 1, "DF-10 refused attach: "
          "status %s, lease closed, nothing more without a change (%d, %d)", disp_status_name(st), G.leases, G.attaches);
    pthread_mutex_lock(&G.mu); G.attach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 500, true);
    CHECK(st == DISP_ATTACHED && G.leases == 2 && G.attaches == 2, "DF-10 retried on the hotplug event: %s",
          disp_status_name(st));
    disp_free(d);

    /* DF-12 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    bool pre = st == DISP_ATTACHED && G.leases == 1 && G.attaches == 1;
    revoke_all();                                  /* owner and connection unchanged */
    for (int t = 250; t <= 1000; t += 250) st = disp_step(d, t, false);
    CHECK(pre && G.leases == 2 && G.detaches == 1 && G.attaches == 2 && st == DISP_ATTACHED &&
          nth_line("display 1 detach") < nth_line("display 1 attach") && disp_lease_fd(d) >= 0,
          "DF-12 attached, lease revoked, owner unchanged: detach %d, new lease %d, attach %d after it, status %s",
          G.detaches, G.leases, G.attaches, disp_status_name(st));
    disp_free(d);

    /* DF-13 */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    pre = st == DISP_PROBE_EMPTY && G.leases == 1;
    revoke_all();
    monitor();                                     /* modes again, but no hotplug event */
    for (int t = 250; t <= 1000; t += 250) st = disp_step(d, t, false);
    CHECK(pre && G.leases == 2 && G.attaches == 1 && G.detaches == 0 && st == DISP_ATTACHED,
          "DF-13 probe-empty, lease revoked, no hotplug: new lease %d, attach %d, detach %d, status %s", G.leases,
          G.attaches, G.detaches, disp_status_name(st));
    disp_free(d);

    /* DF-14 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "err busy"); pthread_mutex_unlock(&G.mu);
    set_owner("102");
    st = disp_step(d, 250, false);
    int closed = disp_lease_fd(d) < 0;
    disp_step(d, 500, false); disp_step(d, 750, false);
    int refused = G.detaches;
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    for (int t = 1000; t <= 3000; t += 250) disp_step(d, t, false);
    int acked = G.detaches;
    CHECK(closed && refused >= 3 && acked == refused + 1, "DF-14 detach refused: lease closed at once (%d), retried "
          "(%d requests while refused), one more acknowledged, then none (%d)", closed, refused, acked);
    set_owner("101");
    st = disp_step(d, 3250, false);
    CHECK(st == DISP_ATTACHED && G.detaches == acked && G.attaches == 2 && nth_line("display 1 detach") <
          nth_line("display 1 attach"), "DF-14 the next activation attaches after it (%s, detaches %d)",
          disp_status_name(st), G.detaches);
    disp_free(d);

    /* DF-15 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    set_owner("102");
    disp_step(d, 250, false);
    set_owner("101");                              /* back while the detach is still owed */
    for (int t = 500; t <= 1000; t += 250) st = disp_step(d, t, false);
    int owed_attaches = G.attaches, owed_detaches = G.detaches;
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    for (int t = 1250; t <= 2000; t += 250) st = disp_step(d, t, false);
    CHECK(owed_attaches == 1 && owed_detaches >= 2 && st == DISP_ATTACHED && G.attaches == 2 &&
          G.detaches == owed_detaches + 1 && nth_line("display 1 detach") < nth_line("display 1 attach"),
          "DF-15 lost detach reply: retried (%d) and no attach while it is owed (%d); then acknowledged, attached after "
          "it (attaches %d, detaches %d, status %s)", owed_detaches, owed_attaches, G.attaches, G.detaches,
          disp_status_name(st));
    disp_free(d);

    /* DF-16 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    int applied = G.attaches;
    set_owner("102");
    st = disp_step(d, 250, false);
    CHECK(applied == 1 && G.detaches == 1 && disp_lease_fd(d) < 0 && st == DISP_IDLE, "DF-16 attach applied, reply lost, "
          "then deactivated: detach %d, lease closed, status %s", G.detaches, disp_status_name(st));
    disp_free(d);
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    pthread_mutex_lock(&G.mu); G.attach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    for (int t = 250; t <= 1000; t += 250) st = disp_step(d, t, false);
    CHECK(st == DISP_ATTACHED && G.detaches == 1 && G.attaches == 2 && nth_line("display 1 detach") <
          nth_line("display 1 attach"), "DF-16 still active: the unanswered attach detached (%d), attached again (%d), "
          "status %s", G.detaches, G.attaches, disp_status_name(st));
    disp_free(d);

    /* DF-17 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    int fd17 = disp_lease_fd(d);
    pre = st == DISP_ATTACHED && fd17 >= 0 && G.leases == 1 && G.attaches == 1;
    pthread_mutex_lock(&G.mu); G.query_errno = ENOMEM; G.query_fails = 3; pthread_mutex_unlock(&G.mu);
    for (int t = 250; t <= 750; t += 250) st = disp_step(d, t, false);
    bool during = st == DISP_ATTACHED && disp_lease_fd(d) == fd17 && G.leases == 1 && G.detaches == 0;
    for (int t = 1000; t <= 1500; t += 250) st = disp_step(d, t, false);
    CHECK(pre && during && st == DISP_ATTACHED && disp_lease_fd(d) == fd17 && G.leases == 1 && G.detaches == 0 &&
          G.attaches == 1 && G.query_fails == 0, "DF-17 GET_LEASE failed (ENOMEM) three passes, then answered: no "
          "detach (%d), no new lease (%d), the same fd (%d), status %s", G.detaches, G.leases, disp_lease_fd(d) == fd17,
          disp_status_name(st));
    disp_free(d);

    /* DF-18 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    pre = st == DISP_ATTACHED && G.leases == 1;
    pthread_mutex_lock(&G.mu); G.query_errno = EACCES; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    for (int t = 250; t <= 750; t += 250) st = disp_step(d, t, false);
    CHECK(pre && st == DISP_ATTACHED && G.detaches == 1 && G.leases == 2 && G.attaches == 2 &&
          nth_line("display 1 detach") < nth_line("display 1 attach"), "DF-18 GET_LEASE EACCES (not current master: "
          "lost): detach %d, new lease %d, attach %d, status %s", G.detaches, G.leases, G.attaches,
          disp_status_name(st));
    disp_free(d);

    /* DF-19 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    disp_cfg_t cfg19 = cfg;
    cfg19.exit_budget_ms = 300;
    d = disp_new(&cfg19);
    st = disp_step(d, 0, false);
    int lfd19 = disp_lease_fd(d);
    pthread_mutex_lock(&G.mu);
    snprintf(G.detach_reply, sizeof(G.detach_reply), "(silent)");
    G.silent_until = mono_ms() + 2000;             /* then the stand-in answers: a bound for an unbounded client */
    pthread_mutex_unlock(&G.mu);
    double t19 = mono_ms();
    disp_free(d);
    double took = mono_ms() - t19;
    char link[64], target[256] = "";
    snprintf(link, sizeof(link), "/proc/self/fd/%d", lfd19);
    ssize_t tl = readlink(link, target, sizeof(target) - 1);
    if (tl > 0) target[tl] = 0;
    CHECK(st == DISP_ATTACHED && G.detaches >= 1 && took >= 250 && took <= 600 && !strstr(target, "stand-in-lessee"),
          "DF-19 disp_free with a silent gpu0r: %.0f ms (budget 300), %d detach request(s), the lease closed (fd %d "
          "now '%s')", took, G.detaches, lfd19, target);

    /* DF-20 */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    int fd20 = disp_lease_fd(d);
    pre = st == DISP_PROBE_EMPTY && fd20 >= 0;
    monitor();                                     /* modes again (monitor() also zeroes the probe count) */
    int probes20 = P.probes;
    pthread_mutex_lock(&G.mu); G.query_errno = ENOMEM; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 250, true);                  /* the hotplug arrives on the failed query's pass */
    bool held20 = disp_lease_fd(d) == fd20 && G.attaches == 0 && P.probes == probes20 && G.leases == 1;
    st = disp_step(d, 500, false);                 /* answered; no new hotplug event */
    CHECK(pre && held20 && st == DISP_ATTACHED && G.attaches == 1 && G.leases == 1 && disp_lease_fd(d) == fd20,
          "DF-20 probe-empty + hotplug on a failed query: lease kept, nothing probed or attached (%d); the next pass "
          "probes and attaches (%s, attaches %d)", held20, disp_status_name(st), G.attaches);
    disp_free(d);

    /* DF-21 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    disp_step(d, 0, false);                        /* unanswered attach: a detach is owed */
    int fd21 = disp_lease_fd(d);
    pthread_mutex_lock(&G.mu); G.attach_reply[0] = 0; G.query_errno = ENOMEM; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 250, false);
    int det21 = G.detaches, att21 = G.attaches;
    st = disp_step(d, 500, false);
    CHECK(fd21 >= 0 && det21 == 1 && att21 == 1 && st == DISP_ATTACHED && G.attaches == 2 && G.detaches == 1 &&
          disp_lease_fd(d) == fd21, "DF-21 owed detach on a failed query: retried (%d) with no attach (%d attaches); "
          "the next pass re-attaches (%s, attaches %d, the same lease)", det21, att21, disp_status_name(st), G.attaches);
    disp_free(d);

    /* DF-22 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "huh"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    pthread_mutex_lock(&G.mu); G.attach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    disp_step(d, 250, false);
    st = disp_step(d, 500, false);
    CHECK(G.detaches == 1 && G.attaches == 2 && st == DISP_ATTACHED && nth_line("display 1 detach") <
          nth_line("display 1 attach"), "DF-22 a malformed attach reply is uncertain: detach %d, attaches %d, %s",
          G.detaches, G.attaches, disp_status_name(st));
    disp_free(d);

    /* DF-23 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(silent)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    double t23 = mono_ms();
    st = disp_step(d, 0, false);                   /* the attach waits out the request's bound */
    double took23 = mono_ms() - t23;
    pthread_mutex_lock(&G.mu); G.attach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    disp_step(d, 1250, false);
    st = disp_step(d, 1500, false);
    CHECK(took23 >= 900 && took23 <= 1500 && G.detaches == 1 && G.attaches == 2 && st == DISP_ATTACHED,
          "DF-23 a silent attach (%.0f ms, the request's bound) is uncertain: detach %d, attaches %d, %s", took23,
          G.detaches, G.attaches, disp_status_name(st));
    disp_free(d);

    /* DF-24 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "huh"); pthread_mutex_unlock(&G.mu);
    set_owner("102");
    disp_step(d, 250, false); disp_step(d, 500, false);
    int malformed = G.detaches;
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "err not-attached"); pthread_mutex_unlock(&G.mu);
    disp_step(d, 750, false);
    int acked24 = G.detaches;
    disp_step(d, 1000, false); disp_step(d, 1250, false);
    CHECK(malformed == 2 && acked24 == 3 && G.detaches == 3 && disp_lease_fd(d) < 0, "DF-24 a malformed detach reply "
          "stays owed (%d requests), 'err not-attached' acknowledges it (%d), then none (%d)", malformed, acked24,
          G.detaches);
    disp_free(d);

    /* DF-25 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu);
    snprintf(G.lease_reply, sizeof(G.lease_reply), "ok lease 9 connector HDMI-A-1 crtc 39");   /* no descriptor */
    pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    bool wait25 = st == DISP_WAITING_LEASE && disp_lease_fd(d) < 0 && G.attaches == 0;
    pthread_mutex_lock(&G.mu); G.lease_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 250, false);
    CHECK(wait25 && st == DISP_ATTACHED && G.leases == 2 && G.attaches == 1, "DF-25 'ok lease' without a descriptor: "
          "waiting-lease (%d); the next grant attaches (%s)", wait25, disp_status_name(st));
    disp_free(d);

    /* DF-26 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg19);
    st = disp_step(d, 0, false);
    int lfd26 = disp_lease_fd(d);
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "(stream)"); pthread_mutex_unlock(&G.mu);
    double t26 = mono_ms();
    disp_free(d);
    double took26 = mono_ms() - t26;
    snprintf(link, sizeof(link), "/proc/self/fd/%d", lfd26);
    target[0] = 0;
    tl = readlink(link, target, sizeof(target) - 1);
    if (tl > 0) target[tl] = 0;
    CHECK(st == DISP_ATTACHED && G.detaches >= 1 && took26 <= 600 && !strstr(target, "stand-in-lessee"),
          "DF-26 disp_free with an endless, always readable detach reply: %.0f ms (budget 300), %d request(s), the lease "
          "closed (fd %d now '%s')", took26, G.detaches, lfd26, target);
    usleep(2100 * 1000);                           /* the stand-in's stream thread ends */

    /* DF-27 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    disp_step(d, 0, false);                        /* the attach goes unanswered: uncertain, the lease kept */
    int fd27 = disp_lease_fd(d);
    pthread_mutex_lock(&G.mu);
    G.attach_reply[0] = 0;
    snprintf(G.detach_reply, sizeof(G.detach_reply), "err busy");
    pthread_mutex_unlock(&G.mu);
    disp_step(d, 250, false); disp_step(d, 500, false);
    bool owed27 = disp_lease_fd(d) == fd27 && G.attaches == 1 && G.detaches == 2 && G.leases == 1;
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 750, false);
    CHECK(fd27 >= 0 && owed27 && st == DISP_ATTACHED && G.detaches == 3 && G.attaches == 2 && G.leases == 1 &&
          disp_lease_fd(d) == fd27, "DF-27 uncertain attach, owed detach refused: the same fd kept and nothing attached "
          "while owed (%d); acknowledged: attached again on the same lease (%s, attaches %d, leases %d)", owed27,
          disp_status_name(st), G.attaches, G.leases);
    disp_free(d);

    /* DF-28 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    disp_step(d, 0, false);
    int fd28 = disp_lease_fd(d);
    char fdlink[64], fdtarget[256] = "";
    snprintf(fdlink, sizeof(fdlink), "/proc/self/fd/%d", fd28);
    pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "err busy"); pthread_mutex_unlock(&G.mu);
    revoke_all();
    disp_step(d, 250, false); disp_step(d, 500, false);
    ssize_t fl = readlink(fdlink, fdtarget, sizeof(fdtarget) - 1);
    if (fl > 0) fdtarget[fl] = 0;
    bool owed28 = disp_lease_fd(d) < 0 && !strstr(fdtarget, "stand-in-lessee") && G.leases == 1 && G.detaches == 2 &&
                  G.attaches == 1;
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 750, false);
    CHECK(owed28 && st == DISP_ATTACHED && G.detaches == 3 && G.leases == 2 && G.attaches == 2,
          "DF-28 lease lost, owed detach refused: the old fd closed, no new lease while owed (%d); acknowledged: a new "
          "lease and attach (%s, leases %d, attaches %d)", owed28, disp_status_name(st), G.leases, G.attaches);
    disp_free(d);

    /* DF-29 */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    pre = st == DISP_PROBE_EMPTY && disp_lease_fd(d) >= 0;
    monitor();                                     /* modes appear; no hotplug event (no uevent socket) */
    int attached_at = -1, early29 = 0;
    for (int t = 250; t <= 3000; t += 250) {
        st = disp_step(d, t, false);
        if (t < DISP_REPROBE_MS) early29 += P.probes;   /* U4 R6: no re-probe before the pace has elapsed */
        if (st == DISP_ATTACHED && attached_at < 0) attached_at = t;
    }
    CHECK(pre && early29 == 0 && attached_at == DISP_REPROBE_MS && G.attaches == 1 && P.probes == 1 &&
          st == DISP_ATTACHED, "DF-29 no event: no probe before %d ms (%d), probe-empty re-probed at %d ms, one attach "
          "(%d), no probe after it (%d)", DISP_REPROBE_MS, early29, attached_at, G.attaches, P.probes);
    disp_free(d);

    /* ------------------------------------------------------------------ U4 R6 (QMAC 20261207T182431Z HOLD) */
    /* DF-30: the lease state is re-evaluated at every pass while a detach is owed (finding 1) */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    disp_step(d, 0, false);                        /* uncertain attach: a detach owed, the lease kept */
    int fd30 = disp_lease_fd(d);
    struct stat st30;
    const ino_t ino30 = fd30 >= 0 && fstat(fd30, &st30) == 0 ? st30.st_ino : 0;
    pthread_mutex_lock(&G.mu);
    G.attach_reply[0] = 0;
    snprintf(G.detach_reply, sizeof(G.detach_reply), "err busy");
    pthread_mutex_unlock(&G.mu);
    disp_step(d, 250, false);                      /* held x owed x refused */
    CHECK(ino30 && disp_lease_fd(d) == fd30 && G.detaches == 1 && G.attaches == 1 && G.leases == 1,
          "DF-30a lease held, detach owed, refused: the same fd kept (%d), nothing attached or asked (attaches %d, "
          "leases %d)", disp_lease_fd(d) == fd30, G.attaches, G.leases);
    pthread_mutex_lock(&G.mu); G.query_errno = ENOMEM; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    disp_step(d, 500, false);                      /* unknown x owed x refused */
    CHECK(disp_lease_fd(d) == fd30 && G.detaches == 2 && G.attaches == 1 && G.leases == 1, "DF-30b lease unknown, "
          "detach owed, refused: retried (%d), the same fd kept (%d), nothing attached or asked", G.detaches,
          disp_lease_fd(d) == fd30);
    revoke_all();
    disp_step(d, 750, false);                      /* lost x owed x refused */
    struct stat st30b;
    const bool closed30 = fstat(fd30, &st30b) != 0 || st30b.st_ino != ino30;
    CHECK(disp_lease_fd(d) < 0 && closed30 && G.detaches == 3 && G.attaches == 1 && G.leases == 1, "DF-30c lease lost "
          "while the detach is owed, refused again: the old fd closed (%d), no new lease (%d) and no attach (%d)",
          closed30, G.leases, G.attaches);
    disp_step(d, 1000, false);                     /* no lease x owed x refused */
    CHECK(disp_lease_fd(d) < 0 && G.detaches == 4 && G.attaches == 1 && G.leases == 1, "DF-30d no lease, detach owed, "
          "refused: still nothing asked or attached (leases %d, attaches %d)", G.leases, G.attaches);
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 1250, false);                /* no lease x owed x acknowledged: recovery in the same pass */
    struct stat st30c;
    const int fd30n = disp_lease_fd(d);
    const bool fresh30 = fd30n >= 0 && fstat(fd30n, &st30c) == 0 && st30c.st_ino != ino30;
    CHECK(st == DISP_ATTACHED && G.detaches == 5 && G.leases == 2 && G.attaches == 2 && fresh30 && P.probe_fd == fd30n &&
          nth_line("display 1 detach") < nth_line("display 1 attach"), "DF-30e acknowledged: a new lease (%d, a new "
          "file %d), probed on it and attached after the detach (%s)", G.leases, fresh30, disp_status_name(st));
    disp_free(d);

    /* DF-31: the re-probe pace is measured from the empty probe, a slow lease grant before it included (finding 2) */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); G.lease_advance_ms = 900; pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);                   /* the grant answers at 900 ms; the empty probe is at 900 ms */
    pre = st == DISP_PROBE_EMPTY && P.probes == 1 && t_clock(NULL) == 900;
    pthread_mutex_lock(&G.mu); G.lease_advance_ms = 0; pthread_mutex_unlock(&G.mu);
    monitor();                                     /* modes appear; no hotplug event */
    int early31 = 0;
    for (int t = 1150; t < 1900; t += 250) { disp_step(d, t, false); early31 += P.probes; }   /* 1150, 1400, 1650 */
    const int next31 = disp_next_ms(d, 1800);
    disp_step(d, 1899, false);
    early31 += P.probes;
    st = disp_step(d, 1900, false);
    const int at31 = P.probes;
    for (int t = 2150; t <= 3000; t += 250) disp_step(d, t, false);
    CHECK(pre && early31 == 0 && at31 == 1 && st == DISP_ATTACHED && G.attaches == 1 && P.probes == 1,
          "DF-31 a grant answered at 900 ms, empty probe then: no re-probe before 1900 ms (%d), re-probed and attached "
          "at 1900 ms (%s), nothing after (probes %d)", early31, disp_status_name(st), P.probes);
    CHECK(next31 == 100, "DF-31 the next pass is due at the re-probe: %d ms from 1800 ms (want 100)", next31);
    disp_free(d);

    /* DF-32: a slow empty probe: the pace starts when the probe returns */
    reset_gpu(); monitor(); P.nmodes = 0; P.probe_advance_ms = 300; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);                   /* the probe runs from 0 to 300 ms */
    pre = st == DISP_PROBE_EMPTY && P.probes == 1;
    monitor();
    disp_step(d, 1000, false); disp_step(d, 1299, false);
    const int early32 = P.probes;
    st = disp_step(d, 1300, false);
    CHECK(pre && early32 == 0 && st == DISP_ATTACHED && P.probes == 1 && G.attaches == 1, "DF-32 an empty probe "
          "returning at 300 ms: no re-probe at 1000 or 1299 ms (%d), re-probed and attached at 1300 ms (%s)", early32,
          disp_status_name(st));
    disp_free(d);

    /* DF-33: a lease refusal is retried DISP_RETRY_FAST_MS after the refusal arrived, not after the pass began */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu);
    snprintf(G.lease_reply, sizeof(G.lease_reply), "err not-master");
    G.lease_advance_ms = 500;
    pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);                   /* refused, the reply at 500 ms */
    const int next33 = disp_next_ms(d, 500);
    disp_step(d, 510, false);
    const int leases33 = G.leases;
    pthread_mutex_lock(&G.mu); G.lease_reply[0] = 0; G.lease_advance_ms = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 520, false);
    CHECK(next33 == DISP_RETRY_FAST_MS && leases33 == 1 && G.leases == 2 && st == DISP_ATTACHED, "DF-33 a refusal "
          "answered at 500 ms: next pass in %d ms, none asked at 510 ms (%d), asked and attached at 520 ms (%s)", next33,
          leases33, disp_status_name(st));
    disp_free(d);

    /* DF-34: the "panel lease" request cannot reach the gpu0r (transport): waiting-lease on the fast schedule */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    disp_cfg_t cfg34 = cfg;
    char nosock[400];
    snprintf(nosock, sizeof(nosock), "%s/101-gpu0r/absent.sock", dir);
    cfg34.control = nosock;
    d = disp_new(&cfg34);
    st = disp_step(d, 0, false);
    const int next34 = disp_next_ms(d, 0);
    CHECK(st == DISP_WAITING_LEASE && disp_lease_fd(d) < 0 && next34 == DISP_RETRY_FAST_MS && G.attaches == 0,
          "DF-34 no gpu0r socket: status %s, next try in %d ms", disp_status_name(st), next34);
    disp_free(d);

    /* DF-35 (R7 finding 1): an unknown lease across the elapsed re-probe deadline is paced, then recovers */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);                   /* empty probe at 0: the re-probe is due at 1000 ms */
    const int fd35 = disp_lease_fd(d);
    pre = st == DISP_PROBE_EMPTY && fd35 >= 0 && P.probes == 1;
    monitor();                                     /* modes appear; no hotplug event */
    pthread_mutex_lock(&G.mu); G.query_errno = EIO; G.query_fails = 2; G.query_fail_advance_ms = 100;
    pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 1500, false);                /* the re-probe is overdue; GET_LEASE fails at 1600 ms */
    const bool kept35 = disp_lease_fd(d) == fd35 && P.probes == 0 && G.attaches == 0 && st == DISP_PROBE_EMPTY;
    const int next35a = disp_next_ms(d, 1600);     /* want DISP_POLL_MS: the retry from the failed query */
    const int next35b = disp_next_ms(d, 1700);     /* 150 left */
    st = disp_step(d, 1850, false);                /* still unknown, failing at 1950 ms */
    const int next35c = disp_next_ms(d, 1950);
    const bool kept35b = disp_lease_fd(d) == fd35 && P.probes == 0 && G.attaches == 0;
    pthread_mutex_lock(&G.mu); G.query_fail_advance_ms = 0; pthread_mutex_unlock(&G.mu);
    st = disp_step(d, 2200, false);                /* the query answers: the pending re-probe runs */
    const int probes35 = P.probes, attaches35 = G.attaches;
    for (int t = 2450; t <= 3500; t += 250) disp_step(d, t, false);
    CHECK(pre && kept35 && kept35b && next35a == DISP_POLL_MS && next35b == 150 && next35c == DISP_POLL_MS,
          "DF-35 probe-empty, re-probe overdue, GET_LEASE EIO answered 100 ms into the pass: lease kept, nothing probed "
          "(%d %d); next pass in %d ms at the failure, %d ms 100 ms later, %d ms after the second failure (want %d, 150, "
          "%d)", kept35, kept35b, next35a, next35b, next35c, DISP_POLL_MS, DISP_POLL_MS);
    CHECK(st == DISP_ATTACHED && probes35 == 1 && attaches35 == 1 && P.probes == 1 && G.attaches == 1 &&
          G.leases == 1 && disp_lease_fd(d) == fd35, "DF-35 recovered: one probe and one attach on the same lease in "
          "that pass (%d, %d), nothing after (probes %d, attaches %d, leases %d)", probes35, attaches35, P.probes,
          G.attaches, G.leases);
    disp_free(d);

    /* DF-36a (R7 finding 2): the first probe of a fresh lease cannot allocate; no hotplug event follows */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    CHECK(sizeof(probe_t) != sizeof(disp_t), "DF-36 the allocation double tells the probe state (%zu bytes) from the "
          "follower's (%zu)", sizeof(probe_t), sizeof(disp_t));
    d = disp_new(&cfg);
    T_calloc_fail_size = sizeof(probe_t);
    T_calloc_fail = 1;
    st = disp_step(d, 0, false);                   /* granted; the probe's allocation fails */
    const int fd36 = disp_lease_fd(d);
    const bool kept36 = fd36 >= 0 && P.probes == 0 && G.attaches == 0 && G.leases == 1 && T_calloc_fail == 0;
    const int next36 = disp_next_ms(d, 0);
    st = disp_step(d, 250, false);                 /* no hotplug: the unperformed probe is still due */
    CHECK(kept36 && next36 == DISP_POLL_MS && st == DISP_ATTACHED && P.probes == 1 && G.attaches == 1 &&
          G.leases == 1 && disp_lease_fd(d) == fd36, "DF-36a a fresh lease whose probe could not allocate: lease kept, "
          "nothing probed (%d), next pass in %d ms (want %d); then probed and attached on the same lease without a "
          "hotplug event (%s, probes %d, attaches %d, leases %d)", kept36, next36, DISP_POLL_MS, disp_status_name(st),
          P.probes, G.attaches, G.leases);
    disp_free(d);

    /* DF-36b: probe-empty, a hotplug event whose probe cannot allocate: the event is kept */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);                   /* empty at 0: the paced re-probe at 1000 ms */
    pre = st == DISP_PROBE_EMPTY && P.probes == 1;
    monitor();
    T_calloc_fail = 1;
    st = disp_step(d, 100, true);                  /* the hotplug's probe cannot allocate */
    const bool none36b = P.probes == 0 && G.attaches == 0;
    st = disp_step(d, 350, false);                 /* before the paced re-probe; no new event */
    CHECK(pre && none36b && st == DISP_ATTACHED && P.probes == 1 && G.attaches == 1, "DF-36b a hotplug event whose "
          "probe could not allocate is kept: nothing at 100 ms (%d), probed and attached at 350 ms (%s, probes %d)",
          none36b, disp_status_name(st), P.probes);
    T_calloc_fail = 0;
    disp_free(d);

    /* DF-37 (R8 finding 1): a blocked pass, then the panel goes elsewhere before its retry */
    disp_cfg_t cfg37 = cfg;
    cfg37.exit_budget_ms = 50;                     /* disp_free's detach budget: real time */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg37);
    st = disp_step(d, 0, false);                   /* probe-empty, the lease held */
    pthread_mutex_lock(&G.mu); G.query_errno = EIO; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    disp_step(d, 100, false);                      /* blocked: unknown lease, retry at 350 ms */
    set_owner("102");                              /* the panel goes to another VM before the retry */
    bool ran37 = disp_wakeup(d, 400, false);       /* past the retry: the idle pass */
    int t37 = 400, zero37 = 0, passes37 = ran37 ? 1 : 0, first37 = disp_next_ms(d, 400);
    for (int i = 0; i < 8; i++) {                  /* the loop: every wakeup at the reported deadline */
        const int n = disp_next_ms(d, t37);
        if (n <= 0) zero37++;
        t37 += n;
        passes37 += disp_wakeup(d, t37, false) ? 1 : 0;
    }
    CHECK(st == DISP_PROBE_EMPTY && disp_lease_fd(d) < 0 && disp_status(d) == DISP_IDLE && first37 == DISP_POLL_MS &&
          zero37 == 0 && passes37 == 9 && t37 == 400 + 8 * DISP_POLL_MS, "DF-37a blocked (unknown lease), then inactive "
          "past the retry: idle, the lease closed, next pass in %d ms (want %d), no zero wait in 8 more passes (%d "
          "zero, %d passes over %d ms)", first37, DISP_POLL_MS, zero37, passes37, t37 - 400);
    set_owner("101"); monitor();
    st = disp_step(d, t37 + DISP_POLL_MS, false);  /* reactivated: a new lease, probe and attach */
    CHECK(st == DISP_ATTACHED && G.leases == 2 && G.attaches == 1, "DF-37a reactivated later: %s (leases %d, "
          "attaches %d)", disp_status_name(st), G.leases, G.attaches);
    disp_free(d);

    /* DF-37b: an owed detach refused while blocked, the owner leaves, the detach refused again while inactive */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "(drop)");
    snprintf(G.detach_reply, sizeof(G.detach_reply), "err busy"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg37);
    disp_step(d, 0, false);                        /* the attach got no answer: a detach is owed */
    disp_step(d, 100, false);                      /* the owed detach refused: blocked, retry at 350 ms */
    set_owner("102");
    const int det37 = G.detaches;
    t37 = 400; zero37 = 0; passes37 = 0;
    passes37 += disp_wakeup(d, t37, false) ? 1 : 0;   /* inactive: the detach refused again */
    for (int i = 0; i < 8; i++) {
        const int n = disp_next_ms(d, t37);
        if (n <= 0) zero37++;
        t37 += n;
        passes37 += disp_wakeup(d, t37, false) ? 1 : 0;
    }
    const int sent37 = G.detaches - det37;
    CHECK(zero37 == 0 && passes37 == 9 && sent37 == 9 && t37 == 400 + 8 * DISP_POLL_MS, "DF-37b an owed detach refused "
          "across the owner change: one detach per paced pass (%d detaches in %d passes over %d ms), no zero wait (%d)",
          sent37, passes37, t37 - 400, zero37);
    pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; G.attach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    t37 += disp_next_ms(d, t37);
    disp_wakeup(d, t37, false);                    /* acknowledged while inactive */
    set_owner("101");
    st = disp_step(d, t37 + DISP_POLL_MS, false);
    CHECK(st == DISP_ATTACHED && G.attaches == 2, "DF-37b the detach acknowledged, then reactivated: %s (attaches %d)",
          disp_status_name(st), G.attaches);
    disp_free(d);

    /* DF-38 (R8 finding 2): unrelated wakeups during a failure streak run no pass; a real hotplug does */
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg37);
    disp_step(d, 0, false);                        /* probe-empty: the re-probe due at 1000 ms */
    monitor();
    pthread_mutex_lock(&G.mu); G.query_errno = EIO; G.query_fails = 2; pthread_mutex_unlock(&G.mu);
    disp_wakeup(d, 1500, false);                   /* the overdue re-probe's pass: the query fails, retry at 1750 */
    const int q38 = G.queries;
    int early38 = 0;
    for (int t = 1510; t < 1750; t += 10) early38 += disp_wakeup(d, t, false) ? 1 : 0;   /* unrelated uevents */
    const int q38b = G.queries;
    const bool due38 = disp_wakeup(d, 1750, false);    /* at the retry: the query fails again, retry at 2000 */
    int early38b = 0;
    for (int t = 1760; t < 2000; t += 10) early38b += disp_wakeup(d, t, false) ? 1 : 0;
    const int q38c = G.queries;
    st = disp_status(d);
    const bool rec38 = disp_wakeup(d, 2000, false);    /* the query answers: probed and attached */
    CHECK(early38 == 0 && early38b == 0 && q38b == q38 && due38 && q38c == q38 + 1 && rec38 &&
          disp_status(d) == DISP_ATTACHED && G.attaches == 1, "DF-38 48 unrelated wakeups in a failure streak: %d + %d "
          "passes and %d extra queries before the retries; the retry at 1750 ms ran (%d), recovered at 2000 ms (%s, "
          "attaches %d)", early38, early38b, q38c - q38 - 1, due38, disp_status_name(disp_status(d)), G.attaches);
    disp_free(d);
    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg37);
    disp_step(d, 0, false);                        /* probe-empty: the re-probe due at 1000 ms */
    monitor();
    const bool hp38 = disp_wakeup(d, 100, true);   /* a real hotplug: a pass at once, probed and attached */
    CHECK(hp38 && disp_status(d) == DISP_ATTACHED && G.attaches == 1, "DF-38 a relevant hotplug at 100 ms runs a pass "
          "at once (%d): %s", hp38, disp_status_name(disp_status(d)));
    disp_free(d);

    /* DF-40 (R9 finding 1): a deadline that came due while a pass ran makes the next pass due at once.  The pass is
     * disp_step's two production halves, step_pass then schedule_next, with the clock moved between them: the end of
     * the pass delayed (preempted, a slow log write) past the deadline. */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected");
    pthread_mutex_lock(&G.mu); snprintf(G.lease_reply, sizeof(G.lease_reply), "err not-master"); pthread_mutex_unlock(&G.mu);
    d = disp_new(&cfg37);
    t_set(0); (void)step_pass(d, false);           /* refused at 0 ms: the fast retry is due at 20 ms */
    t_set(30); schedule_next(d);                   /* the pass ends at 30 ms */
    const int next40a = disp_next_ms(d, 30);
    pthread_mutex_lock(&G.mu); G.lease_reply[0] = 0; pthread_mutex_unlock(&G.mu);
    const bool ran40a = disp_wakeup(d, 30, false);
    const int after40a = disp_next_ms(d, 30);
    CHECK(next40a == 0 && ran40a && G.leases == 2 && disp_status(d) == DISP_ATTACHED && after40a == DISP_POLL_MS,
          "DF-40a a lease refusal at 0 ms (retry due at 20 ms), the pass ending at 30 ms: next pass in %d ms (want 0), "
          "the retry runs at 30 ms (%d, leases %d, %s); then %d ms (nothing due)", next40a, ran40a, G.leases,
          disp_status_name(disp_status(d)), after40a);
    disp_free(d);

    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg37);
    disp_step(d, 0, false);                        /* probe-empty: the re-probe due at 1000 ms */
    monitor();                                     /* modes appear; no hotplug event */
    t_set(900); (void)step_pass(d, false);         /* before the re-probe: nothing probed */
    const int probes40b = P.probes;
    t_set(1050); schedule_next(d);                 /* the pass ends at 1050 ms, past the re-probe */
    const int next40b = disp_next_ms(d, 1050);
    const bool ran40b = disp_wakeup(d, 1050, false);
    CHECK(probes40b == 0 && next40b == 0 && ran40b && P.probes == 1 && disp_status(d) == DISP_ATTACHED, "DF-40b the "
          "re-probe due at 1000 ms, a pass from 900 to 1050 ms: nothing probed in it (%d), next pass in %d ms (want 0), "
          "re-probed and attached at 1050 ms (%s)", probes40b, next40b, disp_status_name(disp_status(d)));
    disp_free(d);

    reset_gpu(); monitor(); P.nmodes = 0; set_owner("101"); set_status("connected");
    d = disp_new(&cfg37);
    disp_step(d, 0, false);                        /* probe-empty, the lease held */
    pthread_mutex_lock(&G.mu); G.query_errno = EIO; G.query_fails = 1; pthread_mutex_unlock(&G.mu);
    t_set(100); (void)step_pass(d, false);         /* unknown lease at 100 ms: the blocked retry due at 350 ms */
    const int q40c = G.queries;
    t_set(400); schedule_next(d);                  /* the pass ends at 400 ms, past its retry */
    const int next40c = disp_next_ms(d, 400);
    const bool ran40c = disp_wakeup(d, 400, false);
    CHECK(next40c == 0 && ran40c && G.queries == q40c + 1 && disp_lease_fd(d) >= 0, "DF-40c a blocked retry due at "
          "350 ms, the blocked pass ending at 400 ms: next pass in %d ms (want 0), the query asked again at 400 ms "
          "(%d)", next40c, G.queries - q40c);
    disp_free(d);

    /* DF-39 (R8: the class): random sequences of activity, connection, lease outcome, reply outcome, probe and
     * allocation outcome, and wakeup kind (the poll's timeout at the reported deadline; an unrelated wakeup or a
     * relevant hotplug at a random time up to it).  Invariant: a pass runs exactly when disp_next_ms() has elapsed or a
     * relevant hotplug woke the loop; a pass leaves a zero wait only when a deadline came due while it ran (the clock
     * moved during it); no spin: at most 1000 / DISP_RETRY_FAST_MS + 1 passes without a hotplug in every rolling
     * simulated second (t - 1000, t] ending at a pass (U4 R9: rolling, not disjoint buckets).  U4 R9: the doubles also
     * move the clock inside a pass at random (a slow lease reply, a slow failing GET_LEASE, a slow probe), so deadlines
     * come due during passes. */
    static const char *const lease39[] = { "", "", "err not-master" };
    static const char *const attach39[] = { "", "", "err no-slot", "err port busy", "(drop)" };
    static const char *const detach39[] = { "", "", "err busy", "(drop)" };
    static const double slow39[] = { 0, 0, 5, 30 };
    int early39 = 0, late39 = 0, zero39 = 0, spin39 = 0, passes39 = 0, hps39 = 0, wakes39 = 0, maxwin39 = 0;
    int nowait39 = 0;                              /* passes that left a zero wait because a deadline came due in them */
    for (uint64_t seed = 1; seed <= 6; seed++) {
        uint64_t rs = seed * 0x9E3779B97F4A7C15ULL;
#define RND(n) ((rs = rs * 6364136223846793005ULL + 1442695040888963407ULL), (uint32_t)((rs >> 33) % (uint32_t)(n)))
        reset_gpu(); monitor(); set_owner("101"); set_status("connected"); T_calloc_fail = 0;
        T_calloc_fail_size = sizeof(probe_t);
        T_jitter_max = seed <= 2 ? 0u : seed <= 4 ? 3u : 12u;   /* time passing inside passes (seeds 3-6) */
        T_jitter_rs = seed;
        d = disp_new(&cfg37);
        double t = 0, due = 0;
        double starts[400];                        /* the start of every non-hotplug pass, in order */
        int nstarts = 0;
        for (int i = 0; i < 400; i++) {
            switch (RND(17)) {
            case 0: set_owner(RND(3) ? "101" : "102"); break;
            case 1: set_status(RND(4) ? "connected" : "disconnected"); break;
            case 2: pthread_mutex_lock(&G.mu); snprintf(G.lease_reply, sizeof(G.lease_reply), "%s", lease39[RND(3)]);
                    pthread_mutex_unlock(&G.mu); break;
            case 3: pthread_mutex_lock(&G.mu); snprintf(G.attach_reply, sizeof(G.attach_reply), "%s", attach39[RND(5)]);
                    pthread_mutex_unlock(&G.mu); break;
            case 4: pthread_mutex_lock(&G.mu); snprintf(G.detach_reply, sizeof(G.detach_reply), "%s", detach39[RND(4)]);
                    pthread_mutex_unlock(&G.mu); break;
            case 5: pthread_mutex_lock(&G.mu); G.query_errno = RND(3) ? EIO : EACCES; G.query_fails = (int)RND(4);
                    pthread_mutex_unlock(&G.mu); break;
            case 6: if (RND(2)) monitor(); else P.nmodes = 0; break;
            case 7: T_calloc_fail = (int)RND(2); break;
            case 8: revoke_all(); break;
            case 9: pthread_mutex_lock(&G.mu); G.lease_advance_ms = slow39[RND(4)]; pthread_mutex_unlock(&G.mu); break;
            case 10: pthread_mutex_lock(&G.mu); G.query_fail_advance_ms = slow39[RND(4)]; pthread_mutex_unlock(&G.mu);
                     break;
            case 11: P.probe_advance_ms = slow39[RND(4)]; break;
            default: break;
            }
            const uint32_t kind = RND(10);         /* 0-5 the poll's timeout, 6-8 unrelated, 9 a relevant hotplug */
            const bool hp = kind == 9;
            double at = kind <= 5 ? due : t + RND(1 + (uint32_t)(due > t ? due - t : 0));
            if (at < t) at = t;
            const bool ran = disp_wakeup(d, at, hp);
            wakes39++;
            const bool want = hp || at >= due;
            if (ran && !want) early39++;
            if (!ran && want) late39++;
            t = t_clock(NULL);                     /* the clock after the pass (the doubles may have moved it) */
            if (ran) {
                passes39++;
                if (hp) hps39++;
                else {
                    starts[nstarts++] = at;        /* rolling window (at - 1000, at] over the passes so far */
                    int inwin = 0;
                    for (int j = nstarts - 1; j >= 0 && starts[j] > at - 1000; j--) inwin++;
                    if (inwin > 1000 / DISP_RETRY_FAST_MS + 1) spin39++;
                    if (inwin > maxwin39) maxwin39 = inwin;
                }
            }
            const int next = disp_next_ms(d, t);
            if (ran && next <= 0) {
                if (t > at) nowait39++;            /* a deadline came due while the pass ran: at once */
                else zero39++;                     /* a zero wait with nothing come due in the pass */
            }
            due = t + next;
        }
#undef RND
        pthread_mutex_lock(&G.mu); G.detach_reply[0] = 0; pthread_mutex_unlock(&G.mu);
        T_calloc_fail = 0;
        T_jitter_max = 0;
        disp_free(d);
    }
    CHECK(early39 == 0 && late39 == 0 && zero39 == 0 && spin39 == 0 && passes39 > 0 && hps39 > 0 && nowait39 > 0,
          "DF-39 %d random wakeups (6 seeds; slow doubles and, seeds 3-6, 0-3 / 0-12 ms per clock read inside passes): "
          "%d passes (%d by a hotplug); a pass before the deadline "
          "without a hotplug %d, a due wakeup without a pass %d, a zero wait with nothing come due %d (zero waits for a "
          "deadline come due in the pass: %d), passes over the bound in a rolling second %d (busiest rolling second %d "
          "passes, bound %d)", wakes39, passes39, hps39, early39, late39, zero39, nowait39, spin39, maxwin39,
          1000 / DISP_RETRY_FAST_MS + 1);
    reset_gpu();

    /* ---------------------------------------------------------------- U6b-2: the CRTC off before every lease close */
    disp_cfg_t cfgh = cfg;
    cfgh.lease_closing = on_lease_closing;
    /* DF-40 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0; off_errno = 0;
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    ino_t i40 = lease_ino_now(d);
    set_owner("102");
    disp_step(d, 250, false);
    const char *o40 = close_order(i40, true, 0);
    CHECK(st == DISP_ATTACHED && !strcmp(o40, "ok") && disp_lease_fd(d) < 0, "DF-40 deactivation: the hook, CRTC 39 off "
          "on the lease's fd, then its close: %s", o40);
    disp_free(d);
    /* DF-41 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    int hooks41 = hook_calls;
    d = disp_new(&cfg);
    st = disp_step(d, 0, false);
    ino_t i41 = lease_ino_now(d);
    set_status("disconnected");
    disp_step(d, 250, true);
    const char *o41 = close_order(i41, false, 0);
    CHECK(st == DISP_ATTACHED && !strcmp(o41, "ok") && hook_calls == hooks41 && disp_lease_fd(d) < 0,
          "DF-41 disconnection, no hook configured: CRTC 39 off, then the close: %s", o41);
    disp_free(d);
    /* DF-42 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    ino_t i42 = lease_ino_now(d);
    revoke_all();
    lg_begin();
    disp_status_t st42 = disp_step(d, 250, false);
    const char *lg42 = lg_end();
    const char *o42 = close_order(i42, true, ENOENT);
    CHECK(st == DISP_ATTACHED && !strcmp(o42, "ok") && strstr(lg42, "refused") && st42 == DISP_ATTACHED &&
          lease_ino_now(d) && lease_ino_now(d) != i42, "DF-42 lost lease: the hook, the off refused (ENOENT, logged: %d), "
          "then the close: %s; a new lease attached (%s)", strstr(lg42, "refused") != NULL, o42, disp_status_name(st42));
    disp_free(d);
    /* DF-43 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    snprintf(G.attach_reply, sizeof(G.attach_reply), "err no-slot");
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    const char *o43 = close_order(last_grant_ino(), true, 0);
    CHECK(st == DISP_NO_SLOT && !strcmp(o43, "ok"), "DF-43 no-slot: the hook, CRTC 39 off, then the close: %s", o43);
    disp_free(d);
    /* DF-44 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    snprintf(G.attach_reply, sizeof(G.attach_reply), "err port busy");
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    const char *o44 = close_order(last_grant_ino(), true, 0);
    CHECK(st == DISP_ATTACH_REFUSED && !strcmp(o44, "ok"), "DF-44 refused attach: the hook, CRTC 39 off, then the close: "
          "%s", o44);
    disp_free(d);
    /* DF-45 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    ino_t i45 = lease_ino_now(d);
    disp_free(d);
    const char *o45 = close_order(i45, true, 0);
    CHECK(st == DISP_ATTACHED && !strcmp(o45, "ok"), "DF-45 exit: the hook, CRTC 39 off, then the close: %s", o45);
    /* DF-46 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    ino_t i46 = lease_ino_now(d);
    off_errno = EACCES;
    set_owner("102");
    lg_begin();
    disp_status_t st46 = disp_step(d, 250, false);
    const char *lg46 = lg_end();
    off_errno = 0;
    const char *o46 = close_order(i46, true, EACCES);
    CHECK(st == DISP_ATTACHED && !strcmp(o46, "ok") && strstr(lg46, "refused") && st46 == DISP_IDLE &&
          disp_lease_fd(d) < 0, "DF-46 the off refused (EACCES, logged: %d): the fd closed anyway: %s, status %s",
          strstr(lg46, "refused") != NULL, o46, disp_status_name(st46));
    disp_free(d);
    /* DF-47 */
    reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;
    G.grant_no_crtc = true;
    d = disp_new(&cfgh);
    st = disp_step(d, 0, false);
    ino_t i47 = lease_ino_now(d);
    set_owner("102");
    disp_step(d, 250, false);
    G.grant_no_crtc = false;
    const char *o47 = close_order(i47, true, 0);
    CHECK(st == DISP_ATTACHED && !strcmp(o47, "ok"), "DF-47 a grant naming no CRTC: the lessee's one CRTC (39) is put "
          "off before the close: %s", o47);
    disp_free(d);

    /* DF-48 .. DF-52 (D-L165-SLOT-REPLAY-REFUSED-HOST-STATE) */
#define KEPT_SETUP()                                                                                                  \
    do {                                                                                                              \
        reset_gpu(); monitor(); set_owner("101"); set_status("connected"); nev = 0;                                   \
        snprintf(G.attach_reply, sizeof(G.attach_reply), "ok kept 1 3 mode(s)");                                      \
        snprintf(G.status_reply, sizeof(G.status_reply), "ok status 1 pending");                                      \
        d = disp_new(&cfgh);                                                                                          \
        st = disp_step(d, 0, false);                                                                                  \
        G.attach_reply[0] = 0;   /* a later attach is applied at once */                                              \
    } while (0)
    /* DF-48 */
    KEPT_SETUP();
    ino_t i48 = lease_ino_now(d);
    CHECK(!strcmp(disp_status_name(st), "attach-kept") && i48 && G.attaches == 1 && G.leases == 1 && G.detaches == 0,
          "DF-48 'ok kept': status %s (want attach-kept), the lease held (%d), one attach (%d)", disp_status_name(st),
          i48 != 0, G.attaches);
    disp_status_t s48[3];
    for (int i = 0; i < 3; i++) s48[i] = disp_step(d, 250.0 * (i + 1), false);
    CHECK(!strcmp(disp_status_name(s48[0]), "attach-kept") && !strcmp(disp_status_name(s48[2]), "attach-kept") &&
          G.statuses == 3 && G.attaches == 1 && G.leases == 1 && G.detaches == 0 && lease_ino_now(d) == i48 &&
          disp_next_ms(d, 750) > 0 && disp_next_ms(d, 750) <= DISP_POLL_MS,
          "DF-48 pending at three passes: still %s, one status request per pass (%d), no attach/lease/detach (%d %d %d), "
          "the same lease, next pass in %d ms", disp_status_name(s48[2]), G.statuses, G.attaches, G.leases, G.detaches,
          disp_next_ms(d, 750));
    snprintf(G.status_reply, sizeof(G.status_reply), "ok status 1 attached");
    st = disp_step(d, 1000, false);
    disp_status_t s48b = disp_step(d, 1250, false);
    CHECK(st == DISP_ATTACHED && s48b == DISP_ATTACHED && G.statuses == 4 && G.attaches == 1 && G.leases == 1 &&
          lease_ino_now(d) == i48, "DF-48 applied: status %s, then no more status requests (%d), no new attach (%d) or "
          "lease (%d), the same lease", disp_status_name(st), G.statuses, G.attaches, G.leases);
    disp_free(d);
    /* DF-49 */
    KEPT_SETUP();
    ino_t i49 = lease_ino_now(d);
    snprintf(G.status_reply, sizeof(G.status_reply), "ok status 1 refused");
    st = disp_step(d, 250, false);
    const char *o49 = close_order(i49, true, 0);
    disp_status_t s49b = disp_step(d, 500, false);
    disp_status_t s49c = disp_step(d, 750, false);
    CHECK(st == DISP_ATTACH_REFUSED && disp_lease_fd(d) < 0 && !strcmp(o49, "ok") && s49b == DISP_ATTACH_REFUSED &&
          s49c == DISP_ATTACH_REFUSED && G.leases == 1 && G.attaches == 1 && G.statuses == 1 && G.detaches == 0,
          "DF-49 refused: status %s, the lease close (%s), then nothing until a hotplug event (leases %d, attaches %d, "
          "status requests %d, detaches %d)", disp_status_name(st), o49, G.leases, G.attaches, G.statuses, G.detaches);
    st = disp_step(d, 1000, true);
    CHECK(st == DISP_ATTACHED && G.leases == 2 && G.attaches == 2, "DF-49 the hotplug event: a new lease (%d) and "
          "attach (%d): %s", G.leases, G.attaches, disp_status_name(st));
    disp_free(d);
    /* DF-50 */
    KEPT_SETUP();
    snprintf(G.status_reply, sizeof(G.status_reply), "ok status 1 none");
    disp_step(d, 250, false);
    st = disp_step(d, 500, false);
    CHECK(st == DISP_ATTACHED && G.detaches == 1 && G.attaches == 2 && G.statuses == 1 &&
          nth_line("display 1 detach") >= 0 && nth_line("display 1 detach") < nth_line("display 1 attach"),
          "DF-50 none (the gpu0r holds no outcome): a detach (%d), then probed and attached again (%d attaches): %s",
          G.detaches, G.attaches, disp_status_name(st));
    disp_free(d);
    /* DF-51 */
    KEPT_SETUP();
    ino_t i51 = lease_ino_now(d);
    set_owner("102");
    st = disp_step(d, 250, false);
    const char *o51 = close_order(i51, true, 0);
    CHECK(st == DISP_IDLE && G.detaches == 1 && disp_lease_fd(d) < 0 && !strcmp(o51, "ok") && G.statuses == 0,
          "DF-51 deactivation while kept: a detach (%d), the lease close (%s), no status request (%d): %s", G.detaches,
          o51, G.statuses, disp_status_name(st));
    disp_free(d);
    /* DF-52 */
    KEPT_SETUP();
    ino_t i52 = lease_ino_now(d);
    static const char *const bad52[] = { "(drop)", "ok whatever", "", "ok status 2 refused", "ok status 1 refused x" };
    bool kept52 = true;
    for (int i = 0; i < 5; i++) {
        snprintf(G.status_reply, sizeof(G.status_reply), "%s", bad52[i]);
        st = disp_step(d, 250.0 * (i + 1), false);
        const int nx = disp_next_ms(d, 250.0 * (i + 1));
        kept52 &= !strcmp(disp_status_name(st), "attach-kept") && lease_ino_now(d) == i52 && nx > 0 &&
                  nx <= DISP_POLL_MS;
        if (strcmp(disp_status_name(st), "attach-kept")) printf("DF-52 reply '%s': status %s\n", bad52[i],
                                                                disp_status_name(st));
    }
    CHECK(kept52 && G.statuses == 5 && G.detaches == 0 && G.attaches == 1 && G.leases == 1,
          "DF-52 a status unanswered, malformed, unknown or another slot's: still attach-kept with the same lease, the "
          "next pass within DISP_POLL_MS, no detach (%d), attach (%d) or lease (%d); %d status requests", G.detaches,
          G.attaches, G.leases, G.statuses);
    snprintf(G.status_reply, sizeof(G.status_reply), "ok status 1 attached");
    st = disp_step(d, 1500, false);
    CHECK(st == DISP_ATTACHED, "DF-52 then answered attached: %s", disp_status_name(st));
    disp_free(d);
#undef KEPT_SETUP
    reset_gpu();

    G.stop = true;
    pthread_join(th, NULL);
    close(G.lfd);
    unlink(G.path);
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
