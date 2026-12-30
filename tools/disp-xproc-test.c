/* disp-xproc-test - L118 D-U6B-XPROC-TEST: the production slot producer against the production slot receiver, across
 * processes.
 *
 * Producer: the production qdev-host binary, a separate process, with plugins/slot-test/slot-test.so (a minimal qdp
 * ABI v5 test plugin: one slot, port 1, 4 buffers under the RETAIN2 rule of plugins/uniq-vgpu, driven over a FIFO,
 * logging every fetch and write) and --display-slot-p2p DIR: its slot export (U6b-1 R5, qdev-host.c slot_*) serves
 * DIR/display1.sock.  Receiver: the production disp-frames.c (U6b-2 R5, qdev-disp's receiver) in this process, on the
 * production kms-sink.c opened by kms_open_lessee.  Scope (coordinator 2026-12-08, accepted limit (a)): the DRM device
 * under the receiver's sink is the kms-lessee double of tools/kms-lessee-test.c (no DRM device may be used here: the
 * local card is the wedged AMD iGPU); flip completions are delivered by the test (settle()).  No GPU, guest or panel:
 * not E2E evidence.
 *
 * Oracle (not derived from qdev-host.c or disp-frames.c): the custody contract as agreed for U6b (apple-virgl
 * analysis/20261208-L118-U6B-R4-NONBLOCKING-CUSTODY-DESIGN.md; disp-frames.h): the producer keeps every slot it sent
 * to a SlotCustody1 listener unwritten until FetchReady names its generation, sent only from the sink's terminal (the
 * slot on screen with nothing in flight, or a later flip completed); a listener connection's close releases nothing
 * unless Off(its last generation) came first; the receiver sends Off only once its sink shows nothing of that
 * registration (an acknowledged off), never after a refused off.  With RETAIN2 the plugin writes none of front, held,
 * prev, so a fetch is what lets it reuse a buffer: "no fetch" is the producer's hold, observable in the plugin's log.
 *
 *   XP-01 ScanoutMap -> sink terminal -> FetchReady -> fetch: the receiver registers (Unix.Map, SlotCustody1) and scans
 *         slot A zero-copy; frame B is fetched and its flip is pending; frames C, D, E meanwhile are not fetched (the
 *         producer holds) and no write touches the scanned or pending buffer; once the flip completes (FetchReady),
 *         exactly one fetch follows, of the newest frame E, and E goes on screen
 *   XP-02 orderly close: dframes_free with the off acknowledged: the producer's listener is gone, no orphan is
 *         reported, and the next frame is fetched (progress)
 *   XP-03 refused off: a second receiver registers and shows the current frame; dframes_free with the CRTC off refused,
 *         then the caller's kms_close: the producer reports the close as not acknowledged off and holds the slot - the
 *         frames after it are not fetched and no write touches the buffer that was on screen
 *   XP-12 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF (R2): XP-03's refused off was a lost lease.  The caller's lease close
 *         (kms_close, the lessee's fd closed) is no acknowledged off: for 1 s no Off, no orphan, nothing more fetched;
 *         once the owning lessor's acknowledged off is reported (dframes_parked_off_acknowledged) the receiver sends Off
 *         for the held registration, the producer reports no orphan and fetches again, and a new receiver on a new lease
 *         of the same process shows the newest frame (XP-03 restated: the hold is kept by a closed connection with no
 *         Off, or by one kept open with no Off until that report)
 *   XP-13 L177 (R2), the production qdev-disp gate (the receiver process, HOLD_MS -3, its disp-follow double's grants
 *         naming a lessor): a lease lost with the sink's off refused (ENOENT) and its fd closed, no new grant: held (no
 *         Off, no orphan, nothing more fetched); a new grant from another lessor: still held; that lease closed and a
 *         new grant from the refused-off grant's lessor, alive: Off, no orphan, frames to the new registration
 * L118 (B) D-U6B-ORDERLY-CUSTODY-RACE (ruling 20261208T121107Z lines 27-32), each against a fresh producer and receiver
 * (race_case), retaining XP-03/XP-05 as the refused-off and no-terminal controls:
 *   XP-07 an owed flip at an acknowledged-off exit: B's flip pending (custody held), C owed; dframes_free sends Off(2)
 *         == the generation sent: the producer must not send C to the departing listener, so its close is no orphan
 *         and the slot progresses
 *   XP-08 a generation in flight at an acknowledged-off exit: B's ScanoutMap(2) sent, not handled; dframes_free sends
 *         Off(1): the receiver handles nothing after its Off (its exports are gone first; GLib answers a queued call
 *         to an unregistered object with an error), so 2 is never shown: no orphan, the slot progresses
 *   both: before the Off, C is not fetched and no write touches the scanned or the sent buffer
 *   R2 (audit HOLD 20261208T134507Z): the setup is asserted, not described - XP-07 from the DRM double before
 *         dframes_free (A on the CRTC, a live queued flip importing B's buffer), the producer's answered ScanoutMaps (2;
 *         XP-08 1: B's unanswered, its send in the producer's in-flight Off line) and no in-flight Off line in XP-07;
 *         both cases trace dframes_free's Off at the GDBus call (link --wrap=g_dbus_connection_emit_signal): one Off,
 *         XP-07 Off(2) == the generation sent, XP-08 Off(1); after it the owed C is fetched without a further frame
 *         (XP-07: no send outcome logged after the Off - all its calls were answered before it); each case's host log
 *         is printed on its own failure
 *
 * L118 U6b-2 R6 (audit HOLD 20261208T073354Z): the production qdev-disp exit.  The receiver is the production qdev-disp.c
 * (its main, included as qdev_disp_main) in a child process (this binary re-executed with --xp-receiver: no further fork),
 * on the same DRM double; disp-follow.c is replaced by a double that reports the slot attached on the double's lease and
 * at disp_free calls the lease-closing hook, as disp-follow does at every lease close.  Flip completions are delivered by
 * a 10 ms timer of the child (the kernel's events).  The hold: from disp_free on (the first step of the exit after the
 * main loop quit), every send of the child's GDBus worker thread waits until HOLD ms after that step (send/sendmsg of this
 * binary, which libgio binds to), so the Off the receiver emits is written no earlier than that.  Each case runs against
 * a fresh producer (XP-03 leaves its slot held).
 *   XP-04 orderly exit after an acknowledged off: SIGTERM to the receiver process (hold 300 ms): it exits 0, no earlier
 *         than the hold and within 2.5 s; the producer's listener is gone, no orphan is reported, and the next frame is
 *         fetched (progress): the Off reached the producer before the process ended
 *   XP-05 bounded: the same with a hold (4 s) past any wait for it: the process still exits 0 within 2.5 s, and the
 *         producer reports the close as not acknowledged off (the close is no terminal); the exit reports that flush
 *         still pending: delivery and producer custody unknown.  L124 D-U6B-ORPHAN-TERMINAL (restated): the process has
 *         exited, so the peer-exit terminal releases the slot - reported as such - and the next frame is fetched.  The
 *         close alone still releases nothing: XP-03 (its receiver, this process, lives on) stays held.
 * L118 D-U6B-DRAIN-ACCOUNTING (ruling 20261208T121107Z: the drain counted flush callbacks, not deliveries):
 *   XP-06 every send of the worker fails (EPIPE) from disp_free on: the process exits 0 within 2.5 s and the producer
 *         reports the close as not acknowledged off; the exit must not read as a completed hand-over: it reports the
 *         failed Off/close flush, delivery and producer custody unknown.  L124 (restated as XP-05): the process's exit
 *         is then the slot's terminal - reported - and the next frame is fetched
 *   (XP-04 also: a delivered Off is reported neither failed nor pending)
 * R2 (audit HOLD 20261208T133600Z): HOLD_MS -2: at disp_free the receiver's listener socket is shut down and the worker
 * marks the connection closed while its "closed" callback stays undispatched (the loop has quit); then the teardown:
 *   XP-09 no terminal processed before: the Off is not sent and is accounted for exactly once ("1 Off(s) not sent;
 *         producer custody unknown"); the producer reports the orphan (the close is no terminal).  L124 (restated as
 *         XP-05): the process's exit is then the slot's terminal - reported - and the next frame is fetched
 *   XP-10 control: a Disable acknowledged before (the slot-test plugin's "disable": the producer's FetchReady terminal of
 *         that generation): the same report, no claim that the producer holds; it does not: no orphan, the next frame
 *         is fetched
 *
 * L124 D-U6B-ORPHAN-TERMINAL: a lost receiver.  Oracle (Linux v6.18 source, not qdev-host.c): kernel/exit.c do_exit
 * closes the files (exit_files; the last thread's fput runs in its exit_task_work, fs/file_table.c __fput_deferred) -
 * drm_release -> drm_file_free -> drm_fb_release: every fb of the lessee file removed, the planes scanning one disabled
 * by a blocking commit (drm_framebuffer.c atomic_remove_fb) - before exit_notify; a pidfd of the process (fs/pidfs.c
 * pidfd_poll) is readable only once the thread-group leader is a zombie with no thread left.  So once the receiver's
 * process has exited, nothing it was sent is scanned or read any more: its exit is a terminal, its close is not.
 *   XP-11 SIGKILL (numbered past L118's XP-06..10): the receiver process registered with a frame flipped and released,
 *         then SIGKILL (no Off can come): the producer reports the close as not acknowledged off, then the receiver's
 *         exit as the slot's terminal, and the next frame is fetched
 *
 * L152 DISP-SLOT-CURSOR-01 (qdp v6: a slot's cursor plane).  Oracle (not qdev-host.c or disp-frames.c): the reference
 * (apple-virgl analysis/20261219-L152-HDMI-TV-CURSOR-PRESENT-FIX-CANDIDATE.md section 2; QEMU hw/display/apple-gfx.m):
 * a display port's cursor is presented on that port's output, independent of its frames (a cursor-only change is no
 * frame); qdp.h v6 (get_cursor_port / cursor_changed_port, qdp_cursor: top-left = the pointer - the hotspot); the DRM
 * legacy cursor uAPI (drm_mode.h drm_mode_cursor2: SetCursor2 shows a cursor buffer with its hotspot on the CRTC,
 * MoveCursor places its top-left; the kms-lessee double's leased CRTC has its own cursor plane, drm_lease.c
 * fill_object_idr).  Each case against a fresh producer and a fresh in-process receiver:
 *   XP-C1 the slot test plugin's port-1 cursor ("cursor 20 12": a 16x16 image, hotspot 2,3, cursor_changed_port(1)):
 *         the receiver's sink shows it on the leased CRTC's cursor plane (SetCursor2 on that CRTC, hotspot 2,3) and
 *         MoveCursor places it at the pointer - the hotspot; no frame is fetched or written for it
 *   XP-C2 a receiver that registers later (the first gone) gets the slot's current cursor at once: SetCursor2 and the
 *         MoveCursor of the current pointer without a new cursor event from the plugin
 *   XP-C3 60 pointer moves ("move", one at a time) and no frame: 60 MoveCursor calls, the last at its pointer -
 *         hotspot, no SetCursor2 again, no fetch and no write: the cursor is independent of the slot's frames
 * L152 mixed qdp versions (optional argv 3 and 4: an older qdev-host binary and an older slot-test.so, built from a
 * qdp v5 tree), the production binaries of both versions:
 *   XP-V1 this (v6) qdev-host with the v5 plugin: loaded ("ABI 5"), served: the receiver registers and scans its slot,
 *         a new frame is fetched and scanned; no cursor reaches the sink
 *   XP-V2 the v5 qdev-host with this plugin (qdp v7): refused at load with the defined error
 *         ("ABI 7, host supports 1..5"), exit status 1, no socket served
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define KCT_DEVICE_MEMORY 1
#define KL_LIB 1
#include "kms-lessee-test.c"
#include <gio/gio.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "disp-frames.h"
/* L177 XP-12: the lessee-close report (disp-frames.h), weak - absent before D-DISP-RELEASE-AFTER-REFUSED-OFF */
void dframes_parked_off_acknowledged(void) __attribute__((weak));
#include <pthread.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>

/* ------------------------------------------------------------------ R6: the receiver process (--xp-receiver) */
/* the hold: sends of any thread but the receiver's main thread wait until xp_hold_until (monotonic us, 0: none) */
static pthread_t xp_main_thread;
static gint64 xp_hold_until;
static int xp_hold_ms;
static int xp_fail;                        /* D-U6B-ORDERLY-CUSTODY (drain accounting): sends refused (EPIPE) */
/* false: this send fails (EPIPE), as a socket whose peer is gone */
static bool xp_gate(void)
{
    if (pthread_equal(pthread_self(), xp_main_thread)) return true;
    if (__atomic_load_n(&xp_fail, __ATOMIC_ACQUIRE)) {
        static const char m[] = "xproc gate: a send failed (EPIPE)\n";
        if (write(2, m, sizeof(m) - 1) < 0) {}
        return false;
    }
    const gint64 u = __atomic_load_n(&xp_hold_until, __ATOMIC_ACQUIRE);
    if (!u) return true;
    static const char m[] = "xproc gate: a send held\n";
    if (write(2, m, sizeof(m) - 1) < 0) {}
    for (gint64 n; (n = g_get_monotonic_time()) < u;) g_usleep((gulong)(u - n));
    return true;
}
ssize_t send(int fd, const void *b, size_t n, int fl)
{
    if (!xp_gate()) { errno = EPIPE; return -1; }
    return syscall(SYS_sendto, fd, b, n, fl, NULL, 0);
}
ssize_t sendmsg(int fd, const struct msghdr *m, int fl)
{
    if (!xp_gate()) { errno = EPIPE; return -1; }
    return syscall(SYS_sendmsg, fd, m, fl);
}
/* the disp-follow double: the slot attached on the DRM double's lease; disp_free is the lease close (its hook first) */
#include "disp-follow.h"
#ifndef DISP_LEASE_GRANT
typedef struct { uint64_t serial; pid_t lessor_pid; int lessor_pidfd; } disp_grant_t;
#endif
struct disp { disp_cfg_t cfg; };
static struct disp xp_d;
disp_t *disp_new(const disp_cfg_t *cfg) { xp_d.cfg = *cfg; return &xp_d; }
/* HOLD_MS -2 (D-U6B-DRAIN-ACCOUNTING R2, HOLD 20261208T133600Z finding 1): the receiver's listener connection closed
 * before the acknowledged-off teardown while its "closed" callback is not dispatched: the listener connection's socket
 * is shut down; GLib's worker reads EOF and marks the connection closed (synchronously, gdbusconnection.c
 * on_worker_closed); the main loop has quit, so nothing dispatches the callback before the teardown.  The listener
 * connection is the receiver's end of the socketpair whose other end RegisterListener passed: the only stream socket of
 * this process with an unnamed peer (its connection to the display socket has the socket's path as peer: left open) */
static void xp_shut_listener(void)
{
    int n = 0;
    for (int fd = 3; fd < 1024; fd++) {
        struct sockaddr_un a;
        socklen_t l = sizeof(a);
        int type = 0;
        socklen_t tl = sizeof(type);
        memset(&a, 0, sizeof(a));
        if (getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &tl) == 0 && type == SOCK_STREAM &&
            getpeername(fd, (struct sockaddr *)&a, &l) == 0 && a.sun_family == AF_UNIX &&
            l <= offsetof(struct sockaddr_un, sun_path) && shutdown(fd, SHUT_RDWR) == 0) n++;
    }
    char m[96];
    int k = snprintf(m, sizeof(m), "xproc gate: listener socket shut down (%d)\n", n);
    if (write(2, m, (size_t)k) < 0) {}
    g_usleep(300000);                      /* the worker sees EOF; the callback waits for a loop nobody runs */
}
void disp_free(disp_t *d)
{
    if (xp_hold_ms == -2) xp_shut_listener();
    else if (xp_hold_ms < 0) __atomic_store_n(&xp_fail, 1, __ATOMIC_RELEASE);   /* HOLD_MS -1: every send fails */
    else __atomic_store_n(&xp_hold_until, g_get_monotonic_time() + (gint64)xp_hold_ms * 1000, __ATOMIC_RELEASE);
    if (d && d->cfg.lease_closing) d->cfg.lease_closing(d->cfg.lease_ctx, L.lfd, KL_CRTC);
}
/* HOLD_MS -3 (L177 XP-13 R2): the double's lease and its grants.  A grant names its lessor: the first one and
 * "xp-grant-same" the test's own process (the parent, its pidfd), "xp-grant-other" this process (a live process that is
 * another lessor).  One trigger file of DIR per pass, in this order:
 *   xp-lost         the lease lost: the hook (the sink's off refused as a lost lessee's, ENOENT), then its fd closed; no
 *                   lease held (status waiting-lease)
 *   xp-grant-other  a new lease granted by another lessor
 *   xp-grant-same   that lease closed (its off acknowledged), then a new lease granted by the first grant's lessor */
static const char *xp_dir;
static int xp_step;
static disp_grant_t xp_grant = { .lessor_pid = -1, .lessor_pidfd = -1 };
static void xp_grant_new(pid_t lessor)
{
    if (xp_grant.lessor_pidfd >= 0) close(xp_grant.lessor_pidfd);
    xp_grant.serial++;
    xp_grant.lessor_pid = lessor;
    xp_grant.lessor_pidfd = (int)syscall(SYS_pidfd_open, lessor, 0);
}
static bool xp_trigger(const char *name)
{
    g_autofree char *t = g_strdup_printf("%s/%s", xp_dir, name);
    return access(t, F_OK) == 0;
}
static void xp_lease_close(disp_t *d, int off_errno)
{
    T.crtc_off_errno = off_errno;
    if (d && d->cfg.lease_closing) d->cfg.lease_closing(d->cfg.lease_ctx, L.lfd, KL_CRTC);
    T.crtc_off_errno = 0;
    close(kl_pipe[0]); close(kl_pipe[1]);
    kl_pipe[0] = kl_pipe[1] = -1;
    L.lfd = -1;
}
static void xp_lease_open(pid_t lessor)
{
    if (pipe2(kl_pipe, O_CLOEXEC) < 0) { perror("pipe"); exit(2); }
    L.lfd = kl_pipe[0];
    xp_grant_new(lessor);
}
static void xp_say(const char *m) { if (write(2, m, strlen(m)) < 0) {} }
bool disp_wakeup(disp_t *d, bool hotplug)
{
    (void)hotplug;
    if (xp_hold_ms != -3 || !xp_dir) return true;
    if (xp_grant.serial == 0) xp_grant_new(getppid());          /* the lease qdev-disp started with */
    if (xp_step == 0 && xp_trigger("xp-lost")) {
        xp_step = 1;
        xp_lease_close(d, ENOENT);
        xp_say("xproc gate: lease lost, no lease held\n");
    } else if (xp_step == 1 && xp_trigger("xp-grant-other")) {
        xp_step = 2;
        xp_lease_open(getpid());
        xp_say("xproc gate: lease granted by another lessor\n");
    } else if (xp_step == 2 && xp_trigger("xp-grant-same")) {
        xp_step = 3;
        xp_lease_close(d, 0);
        xp_lease_open(getppid());
        xp_say("xproc gate: lease closed, granted by the first lessor\n");
    }
    return true;
}
bool disp_lease_grant(const disp_t *d, disp_grant_t *g)
{
    (void)d;
    if (L.lfd < 0) return false;
    if (xp_grant.serial == 0) xp_grant_new(getppid());
    if (g) *g = xp_grant;
    return true;
}
int disp_next_ms(const disp_t *d) { (void)d; return 50; }
disp_status_t disp_status(const disp_t *d) { (void)d; return L.lfd >= 0 ? DISP_ATTACHED : DISP_WAITING_LEASE; }
const char *disp_status_name(disp_status_t s) { return s == DISP_ATTACHED ? "attached" : "not attached"; }
int disp_lease_fd(const disp_t *d) { (void)d; return L.lfd; }
uint32_t disp_lease_crtc(const disp_t *d) { (void)d; return KL_CRTC; }
bool disp_uevent_is_hotplug(const disp_t *d, const char *msg, size_t len) { (void)d; (void)msg; (void)len; return false; }
/* the sink qdev-disp opens and closes: the flip-completion timer's (T.k) */
static kms_t *xp_open_lessee(int fd, uint32_t conn, uint32_t crtc, bool v) { return T.k = kms_open_lessee(fd, conn, crtc, v); }
static void xp_kms_close(kms_t *k) { if (T.k == k) T.k = NULL; kms_close(k); }
static gboolean xp_settle_cb(gpointer data) { (void)data; if (T.k) settle(T.k); return G_SOURCE_CONTINUE; }
#define kms_open_lessee xp_open_lessee
#define kms_close xp_kms_close
#define main qdev_disp_main
#include "qdev-disp.c"
#undef main
#undef kms_close
#undef kms_open_lessee
/* argv: --xp-receiver SOCKET HOLD_MS DIR */
static int xp_receiver(char **argv)
{
    xp_main_thread = pthread_self();
    xp_hold_ms = atoi(argv[3]);
    xp_dir = argv[4];
    alarm(30);
    kl_device(true);
    g_timeout_add(10, xp_settle_cb, NULL);
    g_autofree char *ctl = g_strdup_printf("%s/xp-control.sock", argv[4]);
    g_autofree char *own = g_strdup_printf("%s/xp-display-owner", argv[4]);
    char *args[] = { "qdev-disp", "--vmid", "xp1", "--connector", "HDMI-A-1", "--card", "card0", "--slot", "1",
                     "--control", ctl, "--owner-file", own, "--sysfs-root", argv[4], "--display-socket", argv[2], NULL };
    return qdev_disp_main((int)G_N_ELEMENTS(args) - 1, args);
}

#define SPACING 65536u                     /* plugins/slot-test/slot-test.c SLOT_SPACING */

static char dir[] = "/tmp/disp-xproc-XXXXXX";
static char sock[300], fifo[300], plog[300], hlog[300], devsock[300];
static int cmd_fd = -1;
static pid_t host = -1;
static pid_t recv_pid = -1;                /* R6: the receiver process */
static char dlog[300];                     /* its log */

static double now_ms(void) { return g_get_monotonic_time() / 1000.0; }
static bool run_until(bool (*cond)(void), double ms)
{
    for (double t0 = now_ms(); !cond(); ) {
        if (now_ms() - t0 > ms) return false;
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    return true;
}
static void run_for(double ms) { for (double t0 = now_ms(); now_ms() - t0 < ms;) { g_main_context_iteration(NULL, FALSE); g_usleep(1000); } }

/* ------------------------------------------------------------------ the plugin's and the host's logs */
static char *slurp(const char *p) { char *s = NULL; if (!g_file_get_contents(p, &s, NULL, NULL)) s = g_strdup(""); return s; }
static int fetches(void) { g_autofree char *s = slurp(plog); return count_of(s, "fetch buf="); }
static int writes(void) { g_autofree char *s = slurp(plog); return count_of(s, "write buf="); }
/* the n-th "fetch"/"write" line (0-based), its buf and seq; false if absent */
static bool nth(const char *kind, int n, int *buf, unsigned long long *seq)
{
    g_autofree char *s = slurp(plog);
    g_autofree char *key = g_strdup_printf("%s buf=", kind);
    const char *q = s;
    for (int i = 0; (q = strstr(q, key)); q++, i++)
        if (i == n) return sscanf(q + strlen(key), "%d seq=%llu", buf, seq) == 2;
    return false;
}
static bool host_has(const char *needle) { g_autofree char *s = slurp(hlog); return strstr(s, needle) != NULL; }
static int host_count(const char *needle) { g_autofree char *s = slurp(hlog); return count_of(s, needle); }

static void produce(void)
{
    if (write(cmd_fd, "produce\n", 8) != 8) perror("fifo");
}
static int want_fetches, want_writes;
static bool fetched(void) { return fetches() >= want_fetches; }
static bool written(void) { return writes() >= want_writes; }
static bool produce_wait(void)          /* one frame written by the plugin */
{
    want_writes = writes() + 1;
    produce();
    return run_until(written, 2000);
}

/* which memfd buffer a zero-copy fb imports (kms-lessee-test.c's model), -1 none */
static int fb_buf(uint32_t fb)
{
    if (fb < 2000 || fb >= 3000) return -1;
    for (int g = L.ngem - 1; g >= 0; g--) if (L.gem[g].handle == fb - 2000) return (int)(L.gem[g].off / SPACING);
    return -1;
}
/* the kernel's scanned buffer; the first live (not stale) queued page flip's buffer (kms-cursor-test.c T.q), -1 none */
static int scanned_buf(void) { return fb_buf(T.scan_fb); }
static int pending_buf(void)
{
    for (int i = 0; i < T.nq; i++) if (!T.q[i].stale) return fb_buf(T.q[i].fb);
    return -1;
}
/* ORDERLY R2 (audit HOLD 20261208T134507Z): every Off this process emits, traced at the GDBus call (the link wraps
 * g_dbus_connection_emit_signal): the in-process receiver's off_close, independent of the producer's log */
gboolean __real_g_dbus_connection_emit_signal(GDBusConnection *c, const gchar *dest, const gchar *path,
                                              const gchar *iface, const gchar *sig, GVariant *p, GError **err);
static int xp_offs;
static uint32_t xp_off_gen;
gboolean __wrap_g_dbus_connection_emit_signal(GDBusConnection *c, const gchar *dest, const gchar *path,
                                              const gchar *iface, const gchar *sig, GVariant *p, GError **err)
{
    GVariant *v = p ? g_variant_ref_sink(p) : NULL;   /* the real call's sink then only adds a reference */
    if (v && !g_strcmp0(sig, "Off") && g_variant_is_of_type(v, G_VARIANT_TYPE("(u)"))) {
        g_variant_get(v, "(u)", &xp_off_gen);
        xp_offs++;
    }
    const gboolean ok = __real_g_dbus_connection_emit_signal(c, dest, path, iface, sig, v, err);
    if (v) g_variant_unref(v);
    return ok;
}
static int want_scan;
static bool scanning(void) { return scanned_buf() == want_scan; }
static dframes_t *reg_f;
static bool reg_done(void) { return dframes_registered(reg_f); }
static const char *host_want;
static bool host_said(void) { return host_has(host_want); }
static bool wait_host(const char *needle, double ms) { host_want = needle; return run_until(host_said, ms); }

static void host_stop(void)
{
    if (host <= 0) return;
    kill(host, SIGTERM);
    int st;
    for (int i = 0; i < 300 && waitpid(host, &st, WNOHANG) != host; i++) g_usleep(10000);
    if (waitpid(host, &st, WNOHANG) == 0) { kill(host, SIGKILL); waitpid(host, &st, 0); }
    host = -1;
}
static void cleanup(void)
{
    host_stop();
    if (cmd_fd >= 0) close(cmd_fd);
    if (recv_pid > 0) { kill(recv_pid, SIGKILL); waitpid(recv_pid, NULL, 0); recv_pid = -1; }
    const char *f[] = { sock, fifo, plog, hlog, devsock, dlog };
    for (size_t i = 0; i < G_N_ELEMENTS(f); i++) unlink(f[i]);
    rmdir(dir);
}
static void on_alarm(int sig)
{
    (void)sig;
    if (host > 0) kill(host, SIGKILL);
    if (recv_pid > 0) kill(recv_pid, SIGKILL);
    _exit(3);
}

/* the producer: the production qdev-host with the slot test plugin; true once it serves sock */
static const char *qdev_path, *plugin_path;
static bool host_start(void)
{
    g_autofree char *pargs = g_strdup_printf("fifo=%s,log=%s", fifo, plog);
    unlink(sock);
    fflush(NULL);
    host = fork();
    if (host == 0) {
        setenv("DISP_XPROC_CHILD", "1", 1);
        int fd = open(hlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) _exit(126);
        dup2(fd, 1); dup2(fd, 2);
        execl(qdev_path, qdev_path, "--plugin", plugin_path, "--plugin-args", pargs, "--socket", devsock,
              "--display-slot-p2p", dir, "-v", (char *)NULL);
        _exit(127);
    }
    if (host < 0) { perror("fork"); return false; }
    if (cmd_fd >= 0) close(cmd_fd);
    cmd_fd = open(fifo, O_WRONLY | O_CLOEXEC);   /* the plugin holds it open read-write */
    bool up = false;
    for (double t0 = now_ms(); !(up = access(sock, F_OK) == 0) && now_ms() - t0 < 5000;) g_usleep(10000);
    /* L152: the plugin's ABI is its header's (5, or 6 with qdp v6); XP-V1 checks an older one's explicitly */
    return up && cmd_fd >= 0 && host_has("plugin slot-test 0.1 (ABI ");
}

/* R6: the receiver process (the production qdev-disp main), its log, its exit */
static void recv_start(int hold_ms)
{
    char hold[16];
    snprintf(hold, sizeof(hold), "%d", hold_ms);
    fflush(NULL);
    recv_pid = fork();
    if (recv_pid == 0) {
        setenv("DISP_XPROC_RECV", "1", 1);
        int fd = open(dlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) _exit(126);
        dup2(fd, 1); dup2(fd, 2);
        execl("/proc/self/exe", "disp-xproc-test", "--xp-receiver", sock, hold, dir, (char *)NULL);
        _exit(127);
    }
}
/* SIGTERM (L124: or sig), then its exit: the wait status (-1: none within 5 s, killed) and the ms from the signal to the
 * exit */
static int recv_term(double *ms, int sig)
{
    int st = -1;
    const double t0 = now_ms();
    kill(recv_pid, sig);
    while (waitpid(recv_pid, &st, WNOHANG) != recv_pid) {
        if (now_ms() - t0 > 5000) { kill(recv_pid, SIGKILL); waitpid(recv_pid, NULL, 0); st = -1; break; }
        g_main_context_iteration(NULL, FALSE);
        g_usleep(1000);
    }
    *ms = now_ms() - t0;
    recv_pid = -1;
    return st;
}
static bool dlog_has(const char *needle) { g_autofree char *s = slurp(dlog); return strstr(s, needle) != NULL; }
/* one R6 case: a fresh producer, the receiver process registered with a frame flipped and released, SIGTERM; the
 * outcome: exit status, ms, a send held, listener gone, orphans reported, and whether the next frame is fetched */
typedef struct { bool setup, held, gone, progress; int st, orphans, exits; double ms; } xp_exit_t;
#define PEER_EXIT "exited: its terminal"           /* L124: the producer's report of a peer-exit terminal */
static int plog_count(const char *needle) { g_autofree char *s = slurp(plog); return count_of(s, needle); }
/* disable (D-U6B-DRAIN-ACCOUNTING R2): before the exit the guest turns the slot off - the producer sends Disable, the
 * receiver's sink turns off and sends FetchReady of that generation: the producer's off terminal (gen_off == gen_sent).
 * sig (L124): the signal that ends the receiver process (SIGTERM: its orderly exit; SIGKILL: XP-11) */
static xp_exit_t recv_exit_case_d(int hold_ms, bool disable, int sig)
{
    xp_exit_t r = { .st = -1 };
    host_stop();
    if (!host_start()) return r;
    recv_start(hold_ms);
    bool reg = wait_host("slot 1 listener registered (Unix.Map: yes, SlotCustody1: yes)", 5000);
    run_for(300);                          /* the current frame scanned (a mode set: its terminal), FetchReady */
    const int f0 = fetches();
    bool p = produce_wait();
    want_fetches = f0 + 1;
    bool f = run_until(fetched, 2000);    /* released by the receiver's FetchReady */
    run_for(300);                          /* that frame's flip completes in the receiver: FetchReady again */
    bool d = true;
    if (disable) {
        d = write(cmd_fd, "disable\n", 8) == 8;
        double t0 = now_ms();
        while (d && plog_count("fetch off") < 1 && now_ms() - t0 < 2000) run_for(10);
        d = d && plog_count("fetch off") >= 1;
        run_for(500);                      /* Disable reaches the receiver; its sink off: FetchReady of that generation */
    }
    r.setup = recv_pid > 0 && reg && p && f && d;
    const int gone0 = host_count("slot 1 listener gone"), orph0 = host_count("not acknowledged off"),
              exit0 = host_count(PEER_EXIT);
    r.st = recv_term(&r.ms, sig);
    r.gone = wait_host("slot 1 listener gone", 2000) && host_count("slot 1 listener gone") == gone0 + 1;
    run_for(300);
    r.orphans = host_count("not acknowledged off") - orph0;
    r.exits = host_count(PEER_EXIT) - exit0;
    r.held = dlog_has("xproc gate: a send held");
    const int f1 = fetches();
    bool p1 = produce_wait();
    want_fetches = f1 + 1;
    r.progress = p1 && run_until(fetched, 1000);
    return r;
}
static xp_exit_t recv_exit_case(int hold_ms, int sig) { return recv_exit_case_d(hold_ms, false, sig); }
/* the qdev-disp exit report's unsent-Off line, as the receiver printed it */
static bool dlog_unsent(int n)
{
    g_autofree char *want = g_strdup_printf(": %d Off(s) not sent; producer custody unknown", n);
    return dlog_has(want);
}

/* (B) D-U6B-ORDERLY-CUSTODY-RACE (ruling 20261208T121107Z lines 27-32): a fresh producer, a fresh in-process receiver on
 * a fresh sink, registered, slot A (buffer 0) scanned and released (FetchReady(1)).  Then frame B is fetched:
 *   in_flight false (XP-07, the owed flip): B's ScanoutMap(2) is handled, its flip left pending (custody held); C is
 *     written and owed; dframes_free: the off acknowledged, Off(2) == the generation sent
 *   in_flight true (XP-08, the generation in flight): the receiver's loop is not run from B's fetch on, so B's
 *     ScanoutMap(2) is sent but not handled; C is written, not fetched; dframes_free: the off acknowledged, Off(1)
 * the outcome: the listener gone, orphans reported, and whether the next frame is fetched (progress) */
typedef struct {
    bool setup, acked, held_before, clean, seen, gone, progress;
    int orphans, bbuf;
    /* R2 (audit HOLD 20261208T134507Z): the setup observed, not described.  Before dframes_free, from the DRM double:
     * A (buffer 0) still on the CRTC, B's flip queued live (its fb imports B's buffer); the producer's answered
     * ScanoutMaps (its "ScanoutMap sent" line is logged on the successful reply: with none unanswered, = its generation
     * sent; no Disable here).  dframes_free's Offs traced at the GDBus call: their number and the last generation.
     * After: C (owed) fetched before D is produced; the slot's sends after the Off, every outcome the producer logs
     * (a ScanoutMap answered or failed, an inline Scanout failed: none expected) */
    bool a_scanned, b_pending, c_fetched;
    int maps, sends_after, offs;
    unsigned off_gen;
} xp_race_t;
static int want_pending;
static bool b_queued(void) { return pending_buf() == want_pending; }
static int slot_sends(void)
{
    return host_count("slot 1 ScanoutMap sent") + host_count("slot 1 ScanoutMap failed") +
           host_count("slot 1 Scanout failed");
}
/* the plugin's log polled without running this thread's main context (the receiver's handlers stay queued) */
static bool wait_noloop(bool (*cond)(void), double ms)
{
    for (double t0 = now_ms(); !cond(); g_usleep(2000)) if (now_ms() - t0 > ms) return false;
    return true;
}
static xp_race_t race_case(bool in_flight)
{
    xp_race_t r = { .bbuf = -1 };
    host_stop();
    if (!host_start()) return r;
    kms_t *k = kl_open(true);
    if (!k) return r;
    dframes_t *f = dframes_new(sock, k, in_flight ? "xproc-inflight" : "xproc-owed");
    reg_f = f;
    bool reg = run_until(reg_done, 5000);
    want_scan = 0;
    bool a_on = run_until(scanning, 3000);
    bool custody = wait_host("slot 1 listener registered (Unix.Map: yes, SlotCustody1: yes)", 2000);
    run_for(200);                          /* A's terminal: FetchReady(1) reaches the producer */
    const int f0 = fetches(), w0 = writes();
    bool pb, fb;
    if (in_flight) {
        want_writes = w0 + 1;
        produce();
        pb = wait_noloop(written, 2000);
        want_fetches = f0 + 1;
        fb = wait_noloop(fetched, 2000);   /* the producer sends ScanoutMap(2) in the same turn */
        g_usleep(300000);                  /* it reaches this process; its handler waits for this loop */
    } else {
        pb = produce_wait();
        want_fetches = f0 + 1;
        fb = run_until(fetched, 2000);
    }
    unsigned long long bseq = 0;
    nth("fetch", f0, &r.bbuf, &bseq);
    if (!in_flight) {                      /* ScanoutMap(2) handled: B's page flip queued, never completed (no settle) */
        want_pending = r.bbuf;
        (void)run_until(b_queued, 2000);
    }
    const int w1 = writes();
    want_writes = w1 + 1;
    produce();                             /* C */
    bool pc = in_flight ? wait_noloop(written, 2000) : run_until(written, 2000);
    if (in_flight) g_usleep(300000); else run_for(300);
    r.held_before = fetches() == f0 + 1;
    r.clean = true;
    for (int i = w1; i < writes(); i++) {
        int b; unsigned long long s;
        if (nth("write", i, &b, &s) && (b == 0 || b == r.bbuf)) r.clean = false;
    }
    r.setup = reg && a_on && custody && pb && fb && pc && r.bbuf > 0;
    r.a_scanned = scanned_buf() == 0;
    r.b_pending = r.bbuf > 0 && pending_buf() == r.bbuf;
    r.maps = host_count("slot 1 ScanoutMap sent");
    const int sends0 = slot_sends();
    const int gone0 = host_count("slot 1 listener gone"), orph0 = host_count("not acknowledged off"), offs0 = xp_offs;
    dframes_free(f);                       /* the off first: acknowledged on this sink (nothing refused) */
    r.offs = xp_offs - offs0;
    r.off_gen = xp_off_gen;
    r.acked = !kms_zero_copy(k);
    r.gone = wait_host("slot 1 listener gone", 2000) && host_count("slot 1 listener gone") == gone0 + 1;
    run_for(300);
    r.orphans = host_count("not acknowledged off") - orph0;
    r.seen = !in_flight || (host_has("slot 1 Off(1) ") && host_has("scanout 2 sent"));
    want_fetches = f0 + 2;                 /* C, owed at the Off: fetched without a further frame */
    r.c_fetched = run_until(fetched, 1000);
    const int f1 = fetches();
    bool p1 = produce_wait();
    want_fetches = f1 + 1;
    r.progress = p1 && run_until(fetched, 1000);
    r.sends_after = slot_sends() - sends0;
    kl_done(k);
    return r;
}

/* ------------------------------------------------------------------ L152 DISP-SLOT-CURSOR-01 */
static void cmd(const char *fmt, ...) G_GNUC_PRINTF(1, 2);
static void cmd(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *line = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *nl = g_strdup_printf("%s\n", line);
    if (write(cmd_fd, nl, strlen(nl)) != (ssize_t)strlen(nl)) perror("fifo");
}
static int cursor_gets(void) { g_autofree char *s = slurp(plog); return count_of(s, "cursor_get "); }
static int want_gets;
static bool got_cursor(void) { return cursor_gets() >= want_gets; }
/* one cursor command, then the plugin's get_cursor_port for it (the host fetched it) and its calls through the receiver */
static bool cursor_step(const char *verb, int px, int py)
{
    want_gets = cursor_gets() + 1;
    cmd("%s %d %d", verb, px, py);
    bool ok = run_until(got_cursor, 1000);
    run_for(5);
    return ok;
}
#define XP_HX 2                            /* plugins/slot-test/slot-test.c CUR_HX, CUR_HY */
#define XP_HY 3
typedef struct { bool setup, c1, c2, c3; } xp_cursor_t;
static xp_cursor_t cursor_cases(void)
{
    xp_cursor_t r = { 0 };
    host_stop();
    if (!host_start()) return r;
    kms_t *k = kl_open(true);
    if (!k) return r;
    dframes_t *f = dframes_new(sock, k, "xproc-cursor");
    reg_f = f;
    bool reg = run_until(reg_done, 5000);
    want_scan = 0;
    bool a_on = run_until(scanning, 3000);
    run_for(200);
    r.setup = reg && a_on;
    /* XP-C1 */
    const int f0 = fetches(), w0 = writes(), s0 = T.n_setcursor2;
    bool g1 = cursor_step("cursor", 20, 12);
    run_for(200);
    r.c1 = g1 && T.n_setcursor2 > s0 && T.s2_crtc == KL_CRTC && T.bound != 0 && T.s2_hx == XP_HX && T.s2_hy == XP_HY &&
           T.mx == k->ox + 20 - XP_HX && T.my == k->oy + 12 - XP_HY && fetches() == f0 && writes() == w0;
    CHECK(r.setup && r.c1, "XP-C1 the plugin's port-1 cursor (cursor_get seen %d): on the leased CRTC's cursor plane "
          "(SetCursor2 %d -> %d on CRTC %u, bound %u, hotspot %d,%d), MoveCursor at %d,%d (want %d,%d: the pointer 20,12 - "
          "the hotspot); fetches %d -> %d, writes %d -> %d (no frame); setup %d", g1, s0, T.n_setcursor2, T.s2_crtc,
          T.bound, T.s2_hx, T.s2_hy, T.mx, T.my, k->ox + 20 - XP_HX, k->oy + 12 - XP_HY, f0, fetches(), w0, writes(),
          r.setup);
    /* XP-C2 */
    dframes_free(f);
    run_for(300);
    const int gets2 = cursor_gets(), s2 = T.n_setcursor2;
    T.mx = T.my = -1;
    dframes_t *g = dframes_new(sock, k, "xproc-cursor-late");
    reg_f = g;
    bool reg2 = run_until(reg_done, 5000);
    run_for(300);
    r.c2 = reg2 && T.n_setcursor2 > s2 && T.bound != 0 && T.mx == k->ox + 20 - XP_HX && T.my == k->oy + 12 - XP_HY &&
           cursor_gets() == gets2;
    CHECK(r.c2, "XP-C2 a receiver registered later gets the slot's current cursor at once: SetCursor2 %d -> %d (bound "
          "%u), MoveCursor at %d,%d (want %d,%d), no new cursor event from the plugin (cursor_get %d -> %d)", s2,
          T.n_setcursor2, T.bound, T.mx, T.my, k->ox + 20 - XP_HX, k->oy + 12 - XP_HY, gets2, cursor_gets());
    /* XP-C3 */
    const int f3 = fetches(), w3 = writes(), s3 = T.n_setcursor2, m3 = T.n_move;
    int ok = 0, px = 0, py = 0;
    for (int i = 0; i < 60; i++) {
        px = 30 + i; py = 40 + (i % 7);
        if (!cursor_step("move", px, py)) break;
        ok++;
    }
    run_for(200);
    r.c3 = ok == 60 && T.n_move - m3 == 60 && T.n_setcursor2 == s3 && T.mx == k->ox + px - XP_HX &&
           T.my == k->oy + py - XP_HY && fetches() == f3 && writes() == w3;
    CHECK(r.c3, "XP-C3 60 pointer moves (%d fetched by the host) and no frame: MoveCursor +%d (want 60), the last at "
          "%d,%d (want %d,%d), SetCursor2 +%d (want 0), fetches +%d, writes +%d (want 0: independent of the frames)", ok,
          T.n_move - m3, T.mx, T.my, k->ox + px - XP_HX, k->oy + py - XP_HY, T.n_setcursor2 - s3, fetches() - f3,
          writes() - w3);
    dframes_free(g);
    run_for(200);
    kl_done(k);
    host_stop();
    return r;
}

/* L152 XP-V2: start qdev (argv 3's) with plugin p; its exit status within 5 s (-1: still running, killed) */
static int host_exit_status(const char *qdev, const char *p)
{
    g_autofree char *pargs = g_strdup_printf("fifo=%s,log=%s", fifo, plog);
    unlink(sock);
    fflush(NULL);
    pid_t h = fork();
    if (h == 0) {
        setenv("DISP_XPROC_CHILD", "1", 1);
        int fd = open(hlog, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) _exit(126);
        dup2(fd, 1); dup2(fd, 2);
        execl(qdev, qdev, "--plugin", p, "--plugin-args", pargs, "--socket", devsock, "--display-slot-p2p", dir, "-v",
              (char *)NULL);
        _exit(127);
    }
    if (h < 0) return -1;
    int st = -1;
    for (int i = 0; i < 500 && waitpid(h, &st, WNOHANG) != h; i++) g_usleep(10000);
    if (waitpid(h, &st, WNOHANG) == 0) { kill(h, SIGKILL); waitpid(h, NULL, 0); return -1; }
    return st;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (getenv("DISP_XPROC_CHILD")) { fprintf(stderr, "disp-xproc-test: started as its own child\n"); return 2; }
    if (getenv("DISP_XPROC_RECV")) {       /* the receiver process: runs qdev-disp's main, forks nothing */
        if (argc == 5 && !strcmp(argv[1], "--xp-receiver")) return xp_receiver(argv);
        fprintf(stderr, "disp-xproc-test: started as its own receiver child without --xp-receiver\n");
        return 2;
    }
    qdev_path = argc > 1 ? argv[1] : "./qdev-host";
    plugin_path = argc > 2 ? argv[2] : "plugins/slot-test/slot-test.so";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(dlog, sizeof(dlog), "%s/disp.log", dir);
    snprintf(sock, sizeof(sock), "%s/display1.sock", dir);
    snprintf(fifo, sizeof(fifo), "%s/cmd", dir);
    snprintf(plog, sizeof(plog), "%s/plugin.log", dir);
    snprintf(hlog, sizeof(hlog), "%s/host.log", dir);
    snprintf(devsock, sizeof(devsock), "%s/dev.sock", dir);
    if (mkfifo(fifo, 0600) < 0) { perror("mkfifo"); rmdir(dir); return 2; }
    signal(SIGALRM, on_alarm);
    alarm(90);

    /* the producer: the production qdev-host with the slot test plugin */
    bool up = host_start();
    CHECK(up, "XP-00 fixture: the production qdev-host (pid %d) with the slot test plugin serves %s (%d)", (int)host,
          sock, up);
    if (!up) { cleanup(); printf("%d checks, %d failed\n", checks, failures); return 1; }
    kms_t *k = kl_open(true);
    CHECK(k != NULL, "XP-00 fixture: the receiver's lessee sink on the DRM double (%s)", k ? "opened" : strerror(errno));
    if (!k) { cleanup(); printf("%d checks, %d failed\n", checks, failures); return 1; }

    /* XP-01 */
    dframes_t *f = dframes_new(sock, k, "xproc");
    reg_f = f;
    bool reg = run_until(reg_done, 5000);
    want_scan = 0;
    bool a_on = run_until(scanning, 3000);
    bool custody = wait_host("slot 1 listener registered (Unix.Map: yes, SlotCustody1: yes)", 2000);
    run_for(200);                          /* A's terminal (nothing in flight): FetchReady(1) reaches the producer */
    int f0 = fetches();
    bool pb = produce_wait();              /* B: fetched (A released), its flip left pending */
    want_fetches = f0 + 1;
    bool fb = run_until(fetched, 2000);
    int bbuf = -1; unsigned long long bseq = 0;
    nth("fetch", f0, &bbuf, &bseq);
    run_for(200);                          /* B's ScanoutMap reaches the receiver: a page flip, not yet completed */
    bool b_pending = scanned_buf() == 0;
    CHECK(reg && a_on && custody && pb && fb && bbuf > 0 && b_pending, "XP-01 setup: registered with SlotCustody1 (%d, "
          "%d), slot A (buffer 0) scanned zero-copy (%d); frame B fetched (buffer %d, seq %llu), its flip pending (still "
          "scanning %d)", reg, custody, a_on, bbuf, bseq, scanned_buf());
    const int w0 = writes(), fh = fetches();
    bool pc = produce_wait(), pd = produce_wait(), pe = produce_wait();
    run_for(500);                          /* the producer had every chance to fetch */
    int fh2 = fetches();
    bool clean = true;
    for (int i = w0; i < writes(); i++) {
        int b; unsigned long long s;
        if (nth("write", i, &b, &s) && (b == 0 || b == bbuf)) clean = false;
    }
    CHECK(pc && pd && pe && fh2 == fh && clean, "XP-01 while B's flip is pending: frames C, D, E written, none fetched "
          "(fetches %d -> %d), no write into the scanned buffer 0 or the pending buffer %d (%d)", fh, fh2, bbuf, clean);
    int ewbuf = -1; unsigned long long eseq = 0;
    nth("write", writes() - 1, &ewbuf, &eseq);
    settle(k);                             /* B's flip completes: the sink's terminal -> FetchReady(2) */
    want_fetches = fh + 1;
    bool fe = run_until(fetched, 2000);
    run_for(300);
    int febuf = -1; unsigned long long feseq = 0;
    nth("fetch", fh, &febuf, &feseq);
    settle(k);
    want_scan = febuf;
    bool e_on = run_until(scanning, 2000);
    CHECK(fe && fetches() == fh + 1 && febuf == ewbuf && feseq == eseq && e_on, "XP-01 B on screen (FetchReady): "
          "exactly one fetch followed (%d -> %d), of the newest frame E (buffer %d seq %llu; E was buffer %d seq %llu), "
          "and E is scanned (%d)", fh, fetches(), febuf, feseq, ewbuf, eseq, e_on);

    /* XP-02 */
    const int gone0 = host_count("slot 1 listener gone"), orph0 = host_count("not acknowledged off");
    dframes_free(f);
    bool gone = wait_host("slot 1 listener gone", 2000) && host_count("slot 1 listener gone") == gone0 + 1;
    run_for(200);
    const int f2 = fetches();
    bool pf = produce_wait();
    want_fetches = f2 + 1;
    bool ff = run_until(fetched, 2000);
    CHECK(gone && host_count("not acknowledged off") == orph0 && pf && ff, "XP-02 dframes_free with the off acknowledged: "
          "the producer's listener gone (%d), no orphan reported (%d), and the next frame fetched (%d -> %d)", gone,
          host_count("not acknowledged off") - orph0, f2, fetches());

    /* XP-03 */
    dframes_t *g = dframes_new(sock, k, "xproc-held");
    reg_f = g;
    bool reg3 = run_until(reg_done, 5000);
    int fbuf = -1; unsigned long long fseq = 0;
    nth("fetch", fetches() - 1, &fbuf, &fseq);
    want_scan = fbuf;
    bool f_on = run_until(scanning, 3000);
    settle(k);
    run_for(200);
    T.crtc_off_errno = EACCES;
    const int orph3 = host_count("not acknowledged off"), gone3 = host_count("slot 1 listener gone");
    dframes_free(g);
    kl_done(k);                            /* the caller's kms_close: its off refused, imports and fbs removed */
    T.crtc_off_errno = 0;
    run_for(300);                          /* the receiver closes its connections from the loop after the close */
    /* the hold, whichever way the receiver keeps it (L177 XP-12 restatement): its connection closed without Off (an
     * orphan reported), or kept open, without Off, until the lessee's DRM fd close is reported (XP-12): never released */
    run_for(1000);
    const bool orphan_seen = host_count("not acknowledged off") == orph3 + 1;
    const bool kept_open = host_count("slot 1 listener gone") == gone3 && host_count("not acknowledged off") == orph3;
    bool orphan = orphan_seen || kept_open;
    const int f3 = fetches(), w3 = writes();
    bool pg = produce_wait(), ph = produce_wait();
    run_for(1000);
    bool clean3 = true;
    for (int i = w3; i < writes(); i++) {
        int b; unsigned long long s;
        if (nth("write", i, &b, &s) && b == fbuf) clean3 = false;
    }
    /* the hold (restated, L177): nothing released after the refused off.  The receiver had released its scanout
     * (FetchReady) before, so the producer may send it one more (fetched: at most +1); that one is never released, so
     * nothing after it is fetched, and no write touches the buffer that was on screen */
    CHECK(reg3 && f_on && orphan && pg && ph && fetches() - f3 <= 1 && clean3, "XP-03 refused off: the second receiver showed "
          "the current frame (buffer %d, %d); after dframes_free and the caller's kms_close the receiver sends no Off: "
          "its connection closed and reported as not acknowledged off, or kept open with no Off (%d) - the producer holds the slot: frames G, H written, at most one fetched in 1 s and never released (%d -> %d), "
          "none into buffer %d (%d)", fbuf, f_on, orphan, f3, fetches(), fbuf, clean3);

    /* XP-12 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF (VM 104 2026-12-23: the TV black after a hand-over away and back): the
     * refused off of XP-03 was a lease loss - the lessee no longer has the CRTC.  R2 (QMAC 20261223T182130Z finding 1):
     * the caller's lease close (kms_close, then the lessee's DRM fd closed: XP-03's kl_done) is no acknowledged off -
     * the kernel's fb removal on the file's release reports no failed disable - so the hold stays; only the owning
     * lessor's acknowledged off of that grant (qdev-host U5: its record dropped after the CRTC off; qdev-disp reads it
     * from a later grant, XP-13) lets the receiver send Off.  Oracle: for 1 s after the close no Off, no new orphan,
     * nothing more fetched; after the report (dframes_parked_off_acknowledged; weak: absent before the fix) the
     * producer gets Off - traced at the GDBus call -, reports no orphan for that registration, fetches the held frame,
     * and a new receiver on a new lease of the same process shows the newest frame. */
    {
        const int offs12 = xp_offs, orph12 = host_count("not acknowledged off"), f12 = fetches();
        run_for(1000);
        const bool held12 = xp_offs == offs12 && host_count("not acknowledged off") == orph12 && fetches() == f12;
        if (dframes_parked_off_acknowledged) dframes_parked_off_acknowledged();
        /* progress: a frame written after the report is fetched (a frame left over from XP-03 may or may not be
         * pending, depending on whether XP-03's owed fetch took the last one) */
        const bool p12 = produce_wait();
        want_fetches = f12 + 1;
        const bool fetched12 = p12 && run_until(fetched, 2000);
        const bool off12 = xp_offs == offs12 + 1;
        const bool no_orphan12 = host_count("not acknowledged off") == orph12;
        kms_t *k2 = kl_open(true);         /* the next lease: a new lessee sink in the same process */
        dframes_t *h = k2 ? dframes_new(sock, k2, "xproc-relet") : NULL;
        reg_f = h;
        const bool reg12 = h && run_until(reg_done, 5000);
        run_for(300);                      /* the current frame to the new receiver: its terminal, FetchReady */
        const int fb12 = fetches();
        const bool pi = produce_wait();
        int ibuf = -1; unsigned long long iseq = 0;
        want_fetches = fb12 + 1;
        const bool fi = run_until(fetched, 2000);
        nth("fetch", fetches() - 1, &ibuf, &iseq);
        want_scan = ibuf;
        bool i_on = false;                 /* its flip completes when the test delivers the event (settle) */
        for (double t0 = now_ms(); fi && !i_on && now_ms() - t0 < 3000; run_for(20)) { settle(k2); i_on = scanning(); }
        CHECK(held12 && off12 && no_orphan12 && fetched12 && reg12 && pi && fi && i_on, "XP-12 the refused off of a lost "
              "lease and the caller's close of the lessee's DRM fd: held for 1 s (no Off, no orphan, nothing fetched: %d); "
              "then the lessor's acknowledged off reported (%d): Off emitted for the held registration "
              "(%d -> %d, expected +1; Off(%u)), no further orphan reported (%d), a frame written after it fetched (%d -> %d); a "
              "new receiver on a new lease registered (%d) and, after a new frame (%d) is fetched (%d), shows it "
              "zero-copy (buffer %d, %d)", held12, dframes_parked_off_acknowledged != NULL, offs12, xp_offs, xp_off_gen, no_orphan12, f12,
              fetches(), reg12, pi, fi, ibuf, i_on);
        if (h) dframes_free(h);
        if (k2) kl_done(k2);
    }

    /* XP-07 */
    const int fail3 = failures;
    xp_race_t r7 = race_case(false);
    CHECK(r7.setup && r7.a_scanned && r7.b_pending && r7.maps == 2 && r7.held_before && r7.clean, "XP-07 setup "
          "(observed in the DRM double before dframes_free): A still on the CRTC (%d); a live queued page flip whose fb "
          "imports B's buffer %d (%d): B's ScanoutMap handled, its flip pending; 2 ScanoutMaps answered (%d); C "
          "written and owed, not fetched (%d); no write into buffer 0 or %d (%d); setup %d", r7.a_scanned, r7.bbuf,
          r7.b_pending, r7.maps, r7.held_before, r7.bbuf, r7.clean, r7.setup);
    const bool no_inflight7 = !host_has(") with scanout ");
    CHECK(r7.acked && r7.offs == 1 && (int)r7.off_gen == r7.maps && no_inflight7, "XP-07 dframes_free's off acknowledged "
          "(%d) and one Off emitted (%d), traced at the GDBus call: Off(%u) == the generation the producer sent (%d "
          "ScanoutMaps, all answered; C not fetched, so none more); the producer logged no in-flight Off (%d): the "
          "matching-generation Off", r7.acked, r7.offs, r7.off_gen, r7.maps, no_inflight7);
    CHECK(r7.gone && r7.orphans == 0 && r7.c_fetched && r7.sends_after == 0 && r7.progress, "XP-07 after Off(B's "
          "generation) and the close: the producer's listener gone (%d), orphans reported %d (expected 0); the owed C "
          "fetched with no further frame (%d); slot sends logged after the Off (ScanoutMap answered/failed, Scanout "
          "failed) %d (expected 0: every call was answered before the Off, so any is a new send to a listener that sent "
          "Off); the next frame fetched (%d)", r7.gone, r7.orphans, r7.c_fetched, r7.sends_after, r7.progress);
    if (failures > fail3) { g_autofree char *hs = slurp(hlog); printf("---- host log (XP-07)\n%s----\n", hs); }
    /* XP-08 (its own fresh host: the host log above is XP-07's alone) */
    const int fail7 = failures;
    xp_race_t r8 = race_case(true);
    CHECK(r8.setup && r8.acked && r8.held_before && r8.clean && r8.seen && r8.maps == 1 && r8.offs == 1 &&
          r8.off_gen == 1, "XP-08 setup: a generation in flight at an acknowledged-off exit: frame B fetched, its "
          "ScanoutMap sent but not handled by the receiver (its loop not run): %d answered (expected 1, A's); C written, "
          "not fetched (%d), no "
          "write into buffer 0 or %d (%d); the off acknowledged (%d); one Off emitted (%d), Off(%u) (expected 1); the "
          "producer saw Off(1) with scanout 2 sent (%d)", r8.maps, r8.held_before, r8.bbuf, r8.clean, r8.acked, r8.offs,
          r8.off_gen, r8.seen);
    CHECK(r8.gone && r8.orphans == 0 && r8.c_fetched && r8.progress, "XP-08 after Off(1) and the close: the producer's "
          "listener gone (%d), orphans reported %d (expected 0: the receiver handles nothing after its Off, so generation "
          "2 is never shown); C fetched (%d); the next frame fetched (%d); (slot send outcomes logged after the Off: %d - "
          "not gated here, B's call was in flight at the Off)", r8.gone, r8.orphans, r8.c_fetched, r8.progress,
          r8.sends_after);
    if (failures > fail7) { g_autofree char *hs = slurp(hlog); printf("---- host log (XP-08)\n%s----\n", hs); }

    /* XP-04 */
    xp_exit_t e = recv_exit_case(300, SIGTERM);
    bool exit0 = e.st >= 0 && WIFEXITED(e.st) && WEXITSTATUS(e.st) == 0;
    /* D-U6B-DRAIN-ACCOUNTING: delivered, so the exit reports no failed or pending flush (no false alarm) */
    const bool quiet4 = !dlog_has("flush(es) failed") && !dlog_has("still pending");
    CHECK(quiet4, "XP-04 the exit reports no failed and no pending Off/close flush (%d)", quiet4);
    CHECK(e.setup && exit0 && e.held && e.ms >= 300 && e.ms < 2500 && e.gone && e.orphans == 0 && e.exits == 0 &&
          e.progress,
          "XP-04 orderly qdev-disp exit (SIGTERM) after an acknowledged off, its Off's send held 300 ms: setup %d; the "
          "process exits 0 (status 0x%x) in %.0f ms (no earlier than the hold, within 2.5 s), a send was held (%d); the "
          "producer's listener gone (%d), orphans reported %d (expected 0), peer exits reported %d (expected 0: the "
          "Off was the terminal), the next frame fetched (%d)", e.setup, (unsigned)e.st, e.ms, e.held, e.gone,
          e.orphans, e.exits, e.progress);
    if (failures) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-04)\n%s----\n", ds); }
    /* XP-05 */
    const int fail4 = failures;
    xp_exit_t b = recv_exit_case(4000, SIGTERM);
    exit0 = b.st >= 0 && WIFEXITED(b.st) && WEXITSTATUS(b.st) == 0;
    CHECK(b.setup && exit0 && b.ms < 2500 && b.gone && b.orphans == 1 && b.exits == 1 && b.progress, "XP-05 the "
          "Off's send held 4 s, past any wait for it: setup %d; the process still exits 0 (status 0x%x) within 2.5 s "
          "(%.0f ms); the producer's listener gone (%d), reported as not acknowledged off (%d, expected 1: the close is "
          "no terminal); L124 restated: the process's exit reported as the terminal (%d, expected 1) and the next "
          "frame fetched (%d)", b.setup, (unsigned)b.st, b.ms, b.gone, b.orphans, b.exits, b.progress);
    /* D-U6B-DRAIN-ACCOUNTING (ruling 20261208T121107Z): the hold was entered, and a flush still pending at the deadline
     * is reported as such - delivery and the producer's custody unknown, not asserted either way */
    const bool pend5 = dlog_has("still pending") && dlog_has("delivery and producer custody unknown");
    CHECK(b.held && pend5, "XP-05 the send was held (%d); the exit reports its flush still pending, delivery and producer "
          "custody unknown (%d)", b.held, pend5);
    if (failures > fail4) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-05)\n%s----\n", ds); }
    /* XP-06 */
    const int fail5 = failures;
    xp_exit_t c = recv_exit_case(-1, SIGTERM);
    exit0 = c.st >= 0 && WIFEXITED(c.st) && WEXITSTATUS(c.st) == 0;
    const bool refused6 = dlog_has("xproc gate: a send failed (EPIPE)");
    const bool said6 = dlog_has("flush(es) failed") && dlog_has("delivery and producer custody unknown");
    CHECK(c.setup && exit0 && refused6 && c.ms < 2500 && c.gone && c.orphans == 1 && c.exits == 1 && c.progress,
          "XP-06 the Off's send fails (EPIPE) from the exit on: setup %d; the process exits 0 (status 0x%x) within "
          "2.5 s (%.0f ms), a send refused (%d); the producer's listener gone (%d), reported as not acknowledged off (%d, "
          "expected 1: the close is no terminal); L124 restated as XP-05: the process's exit reported as the terminal "
          "(%d, expected 1) and the next frame fetched (%d)", c.setup, (unsigned)c.st, c.ms, refused6, c.gone,
          c.orphans, c.exits, c.progress);
    CHECK(said6, "XP-06 the exit does not report a completed custody hand-over: its failed Off/close flush is reported, "
          "delivery and producer custody unknown (%d)", said6);
    if (failures > fail5) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-06)\n%s----\n", ds); }
    /* XP-09 */
    const int fail6 = failures;
    xp_exit_t s9 = recv_exit_case(-2, SIGTERM);
    exit0 = s9.st >= 0 && WIFEXITED(s9.st) && WEXITSTATUS(s9.st) == 0;
    const bool shut9 = dlog_has("xproc gate: listener socket shut down (1)");
    CHECK(s9.setup && exit0 && shut9 && s9.gone && s9.orphans == 1 && s9.exits == 1 && s9.progress, "XP-09 the "
          "listener connection closed before the acknowledged-off teardown, its callback undispatched: setup %d; exit 0 "
          "(status 0x%x); one listener socket shut down (%d); the producer's listener gone (%d), reported as not "
          "acknowledged off (%d, expected 1: the close is no terminal); L124 restated as XP-05: the process's exit "
          "reported as the terminal (%d, expected 1) and the next frame fetched (%d)", s9.setup, (unsigned)s9.st, shut9,
          s9.gone, s9.orphans, s9.exits, s9.progress);
    const bool said9 = dlog_unsent(1) && !dlog_has("keeps those slots held") && !dlog_has("custody complete");
    CHECK(said9, "XP-09 that Off is accounted for exactly once: the exit reports \"1 Off(s) not sent; producer custody "
          "unknown\" and claims neither delivery nor held custody (%d)", said9);
    if (failures > fail6) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-09)\n%s----\n", ds); }
    /* XP-10 */
    const int fail9 = failures;
    xp_exit_t s10 = recv_exit_case_d(-2, true, SIGTERM);
    exit0 = s10.st >= 0 && WIFEXITED(s10.st) && WEXITSTATUS(s10.st) == 0;
    const bool shut10 = dlog_has("xproc gate: listener socket shut down (1)");
    CHECK(s10.setup && exit0 && shut10 && s10.gone && s10.orphans == 0 && s10.progress, "XP-10 control: a Disable "
          "acknowledged (FetchReady of its generation) before the same closed-listener exit: setup %d; exit 0 (status "
          "0x%x); socket shut down (%d); the producer's listener gone (%d), no orphan (%d, expected 0: its own off "
          "terminal), the next frame fetched (%d)", s10.setup, (unsigned)s10.st, shut10, s10.gone, s10.orphans,
          s10.progress);
    const bool said10 = dlog_unsent(1) && !dlog_has("keeps those slots held");
    CHECK(said10, "XP-10 the unsent Off is reported as \"1 Off(s) not sent; producer custody unknown\", with no claim "
          "that the producer holds the slot - it does not (%d)", said10);
    if (failures > fail9) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-10)\n%s----\n", ds); }
    /* XP-11 (L124 D-U6B-ORPHAN-TERMINAL) */
    const int fail10 = failures;
    xp_exit_t s = recv_exit_case(0, SIGKILL);
    bool killed = s.st >= 0 && WIFSIGNALED(s.st) && WTERMSIG(s.st) == SIGKILL;
    CHECK(s.setup && killed && s.gone && s.orphans == 1 && s.exits == 1 && s.progress, "XP-11 SIGKILL of the receiver "
          "process (no Off can come): setup %d; killed (status 0x%x) in %.0f ms; the producer's listener gone (%d), "
          "reported as not acknowledged off (%d, expected 1), then the process's exit reported as the slot's terminal "
          "(%d, expected 1), and the next frame fetched (%d)", s.setup, (unsigned)s.st, s.ms, s.gone, s.orphans, s.exits,
          s.progress);
    if (failures > fail10) { g_autofree char *ds = slurp(dlog); printf("---- receiver process log (XP-11)\n%s----\n", ds); }

    /* XP-13 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2 (QMAC 20261223T182130Z finding 1), the production qdev-disp gate:
     * its lease lost with the sink's off refused (ENOENT) and the lessee's fd closed - no acknowledged off, the hold
     * stays: no Off, no orphan, nothing more fetched; a new grant from another lessor proves nothing: still held; that
     * lease closed (acknowledged) and a new grant from the refused-off grant's lessor, alive: its kms_lease reconciled
     * the old record (qdev-host U5), the off acknowledged - Off, no orphan, the new registration gets frames */
    {
        host_stop();
        const bool up13 = host_start();
        if (up13) recv_start(-3);
        const bool reg13 = up13 && wait_host("slot 1 listener registered (Unix.Map: yes, SlotCustody1: yes)", 5000);
        run_for(300);
        const int f0 = fetches();
        const bool p0 = produce_wait();
        want_fetches = f0 + 1;
        const bool f13 = run_until(fetched, 2000);
        run_for(300);
        const int orph0 = host_count("not acknowledged off"), gone0 = host_count("slot 1 listener gone");
        const int reg0 = host_count("slot 1 listener registered");
        g_autofree char *t1 = g_strdup_printf("%s/xp-lost", dir);
        g_autofree char *t2 = g_strdup_printf("%s/xp-grant-other", dir);
        g_autofree char *t3 = g_strdup_printf("%s/xp-grant-same", dir);
        /* phase 1: lost, no grant */
        bool lost = g_file_set_contents(t1, "", 0, NULL);
        for (double t0 = now_ms(); lost && !dlog_has("lease lost, no lease held") && now_ms() - t0 < 2000;) run_for(20);
        lost = lost && dlog_has("lease lost, no lease held");
        const int fa = fetches();
        const bool pa = produce_wait();
        run_for(1000);
        const bool held1 = host_count("not acknowledged off") == orph0 && host_count("slot 1 listener gone") == gone0 &&
                           fetches() - fa <= 1;
        /* phase 2: granted by another lessor */
        bool other = g_file_set_contents(t2, "", 0, NULL);
        bool reg2 = false;
        for (double t0 = now_ms(); other && !reg2 && now_ms() - t0 < 3000; run_for(20))
            reg2 = host_count("slot 1 listener registered") >= reg0 + 1;
        const int fb = fetches();
        const bool pb = produce_wait();
        run_for(1000);
        const bool held2 = host_count("not acknowledged off") == orph0 && host_count("slot 1 listener gone") == gone0 &&
                           fetches() == fb && dlog_has("another lessor's");
        /* phase 3: that lease closed, granted by the first lessor */
        bool same = g_file_set_contents(t3, "", 0, NULL);
        bool ack = false;
        for (double t0 = now_ms(); same && !ack && now_ms() - t0 < 3000; run_for(20))
            ack = dlog_has("the refused-off grant's off acknowledged");
        bool reg3 = false;
        for (double t0 = now_ms(); ack && !reg3 && now_ms() - t0 < 3000; run_for(20))
            reg3 = host_count("slot 1 listener registered") >= reg0 + 2;
        run_for(500);
        const int orph13 = host_count("not acknowledged off") - orph0;
        const int f1 = fetches();
        const bool p1 = produce_wait();
        want_fetches = f1 + 1;
        const bool prog13 = run_until(fetched, 2000);
        CHECK(reg13 && p0 && f13 && lost && pa && held1 && other && reg2 && pb && held2 && same && ack && reg3 &&
              orph13 == 0 && p1 && prog13, "XP-13 the production qdev-disp gate: setup (registered %d, a frame produced "
              "%d and fetched %d); the lease lost with the sink's off refused and its fd closed, no grant (%d): held 1 s "
              "with a new frame (%d) - no orphan, the listener not gone, at most the owed frame fetched (%d); a grant "
              "from another lessor (%d, registered %d): still held with a new frame (%d) - nothing fetched, no proof "
              "logged (%d); that lease closed and a grant from the first lessor (%d): the off acknowledged (%d), "
              "registered again (%d), no orphan (%d, expected 0), a new frame (%d) fetched (%d)", reg13, p0, f13, lost,
              pa, held1, other, reg2, pb, held2, same, ack, reg3, orph13, p1, prog13);
        double ms13 = 0;
        recv_term(&ms13, SIGTERM);
    }

    /* XP-C1..3 (L152) */
    const int fail11 = failures;
    xp_cursor_t xc = cursor_cases();
    (void)xc;
    if (failures > fail11) {
        g_autofree char *hs = slurp(hlog), *ps = slurp(plog);
        printf("---- host log (XP-C)\n%s---- plugin log (XP-C)\n%s----\n", hs, ps);
    }
    /* XP-V1, XP-V2 (L152): with an older qdev-host and slot-test.so */
    if (argc > 4) {
        const char *new_plugin = plugin_path;
        const int failc = failures;
        plugin_path = argv[4];
        host_stop();
        bool up1 = host_start();
        bool v5 = host_has("plugin slot-test 0.1 (ABI 5");
        kms_t *kv = up1 ? kl_open(true) : NULL;
        bool served = false, next = false;
        int sv0 = T.n_setcursor2;
        if (kv) {
            dframes_t *fv = dframes_new(sock, kv, "xproc-v5");
            reg_f = fv;
            want_scan = 0;
            served = run_until(reg_done, 5000) && run_until(scanning, 3000);
            run_for(200);
            const int fv0 = fetches();
            bool pv = produce_wait();
            want_fetches = fv0 + 1;
            bool fvb = run_until(fetched, 2000);
            int vb = -1; unsigned long long vs = 0;
            nth("fetch", fv0, &vb, &vs);
            run_for(200);
            settle(kv);
            want_scan = vb;
            next = pv && fvb && vb > 0 && run_until(scanning, 2000);
            cmd("cursor 20 12");              /* the v5 plugin knows no cursor: "cursor unsupported" */
            run_for(300);
            dframes_free(fv);
            run_for(200);
            kl_done(kv);
        }
        CHECK(up1 && v5 && served && next && T.n_setcursor2 == sv0, "XP-V1 this qdev-host (qdp v6) with the v5 plugin %s: "
              "loaded with ABI 5 (%d), served (registered, its slot scanned: %d), a new frame fetched and scanned (%d), "
              "no cursor on the sink (SetCursor2 +%d)", argv[4], v5, served, next, T.n_setcursor2 - sv0);
        host_stop();
        plugin_path = new_plugin;
        int st = host_exit_status(argv[3], new_plugin);
        const char *want_err = "ABI 7, host supports 1..5";      /* (this file is built without qdp.h) */
        bool defined = host_has(want_err);
        CHECK(st >= 0 && WIFEXITED(st) && WEXITSTATUS(st) == 1 && defined && access(sock, F_OK) != 0,
              "XP-V2 the v5 qdev-host %s with this plugin: refused at load with the defined error \"%s\" (%d), exit "
              "status %d (want 1), no socket served", argv[3], want_err, defined,
              st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1);
        if (failures > failc) { g_autofree char *hs = slurp(hlog); printf("---- host log (XP-V)\n%s----\n", hs); }
    }

    if (failures) {
        g_autofree char *hs = slurp(hlog), *ps = slurp(plog);
        printf("---- host log\n%s---- plugin log\n%s----\n", hs, ps);
    }
    cleanup();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
