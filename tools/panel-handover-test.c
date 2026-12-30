/* panel-handover-test - PANEL-HANDOVER-01 across processes: several qdev-host instances on one --kms connector, moved
 * by qdev-panelctl.
 *
 * Production code under test: qdev-host.c (compiled in, main renamed: the kms start-up kms_attach, the control socket
 * with its "panel" verbs, the display-owner writes, the clean exit on_term/host_exit), panel-owner.c, kms-sink.c (from
 * tools/kms-panel-test.c built with -DKPT_LIB), and the qdev-panelctl binary given as argv[1].
 * Each instance is a forked process with its own main loop and a real control socket in a temporary directory laid out
 * as the unit convention (<dir>/<vmid>-<dev>/control.sock); the display-owner file is in that directory
 * (QDEV_PANEL_OWNER_FILE, QDEV_PANEL_SOCKETS).  Boundary doubles: the DRM device (kms-cursor-test.c doubles) with a
 * DRM-master model in shared memory, one identity per process; a process that dies loses master as the kernel releases
 * a closed file's master (modelled by the test when it reaps the process).  No plugin, guest, QEMU or panel: not E2E.
 *
 * Contract (the oracle): the owner interface (coordinator brief L84, v-aux #vaux-1796547242-3359829):
 *   display-owner: one line "<vmid>" or "none", written atomically by the holder on acquire, release and clean exit;
 *   "panel release" -> "ok released"; "panel take" -> "ok taken WxH@Hz" or "err <reason>"; "panel status" -> "owner" |
 *   "standby"; qdev-panelctl switch <vmid>: release by the recorded owner, then take by the target, bounded, the
 *   previous owner takes the panel back when the take fails; a start with --kms takes the panel (asking the recorded
 *   owner to release first: the last to take wins - the owner's rule, v-aux request item 3, "the one that took it last
 *   owns it"; R3: a start takes once its main loop runs, so overlapping starts are ordered by readiness, not launch),
 *   --kms-standby starts without it; an owner with no live
 *   instance (stale record, dead process) is skipped.  L80 composition: a take presents while the guest shows no
 *   surface.  Linux drm_auth.c: SET_MASTER EBUSY while another file holds master.
 *
 *   PH-01 first start with --kms and no display-owner: takes the panel, display-owner "102", status owner, it scans
 *   PH-02 a non-panel device of the same VM (no --kms) answers status with err and is not taken for the VM's panel
 *   PH-03 --kms-standby start: master and display-owner stay with 102; status standby; no master-only ioctl by 103
 *   PH-04 switch 103: exit 0; ordered release (drop by 102) then take (set by 103); display-owner "103"; 103 scans
 *   PH-05 switch 102: back; 102 presents its kept frame
 *   PH-06 switch to the owner itself: exit 0, nothing moves
 *   PH-07 a take refused at SET_MASTER: exit 1, the panel returned to 102 (display-owner "102", 102 scans)
 *   PH-08 a take whose mode set is refused: exit 1, the taker dropped master again, the panel returned to 102
 *   PH-09 a switch to a VM with no panel instance: exit 1 and nothing is touched
 *   PH-10 the verbs: release on a standby instance "ok released"; take on the owner "ok taken WxH@Hz"; bad sub-verb err
 *   PH-11 take while the guest shows no surface (display asleep): "ok taken 96x64@60", the mode lit
 *   PH-12 a stale owner (the owner process killed): switch takes the panel directly; display-owner names the taker
 *   PH-13 two --kms starts on one connector: the later start asks the owner to release and takes the panel
 *   PH-14 clean exit (SIGTERM) of a standby instance leaves display-owner alone; of the owner writes "none" and drops
 *         master
 *   R2 (audit HOLD 20261206T094409Z):
 *   PH-15 overlapping start: a --kms start while the recorded owner holds the panel but does not answer yet (its main
 *         loop busy 1.5 s) waits for it (alive: not stale; no take is tried against it) and then takes the panel: the
 *         last to take wins
 *   PH-19 a --kms start refused with EBUSY by a holder with no record (yet) tries again within its bound and takes it
 *   PH-20 over the whole run: no instance is granted master before its control socket exists (the start's take runs
 *         from the main loop, so the holder can always be asked to release)
 *   R3 (audit HOLD 20261206T102321Z):
 *   PH-21 readiness order (the slow-earlier-start control): an earlier start that is slow before its main loop takes
 *         the panel after a later start that was ready first - the last to take wins; a start with no surface lights
 *         the mode black, as "panel take" does
 *   PH-22 a start whose mode set is refused (an enabled initial scanout): released again and the panel handed back to
 *         the owner that released it (the take path of "panel take" and of a failed switch)
 *   PH-23 "panel take" with the mode set refused, then the CRTC off refused: the reply names crtc-off
 *   PH-24 "panel release" with the cursor clear refused: "err cursor-clear", master, output and record kept
 *   R4 (audit HOLD 20261206T105349Z):
 *   PH-25 a start whose release request is acted on but answered with an error (the owner's record clear timed out),
 *         and whose take then fails: the panel is handed back to that owner anyway (any outcome but "ok released" may
 *         follow a release that happened - as a failed switch treats a refused or lost release)
 *   PH-26 a start whose present is refused and whose compensating release is refused (CRTC off): the instance holds
 *         the panel, the record names it, its log says "panel held (degraded: crtc-off)", not standby; a switch recovers
 *   PH-27 "panel take" whose record write fails and whose compensating release is refused (DROP_MASTER): the reply says
 *         held and why the record cannot name it; recoverable once the record can be written
 *   R5 (audit HOLD 20261206T113914Z):
 *   PH-28 local work in the start's take (a 5.3 s mode set) uses up the start's budget while the record's lock is
 *         held elsewhere: the lock is not waited for past the start's deadline - a: the held path, b: the normal
 *         publication (L118 residual part 1: that mode set runs on the start's thread: the instance answers meanwhile,
 *         and the start's outcome line is timed)
 *   L118 U5 PANEL-LEASE-01:
 *   PH-30 "panel lease HDMI-A-1" on the owner: "ok lease <id> connector HDMI-A-1 crtc 39" with the lessee's DRM fd
 *         (SCM_RIGHTS, panel_request_fd); a standby instance "err not-master" and the panel's own connector
 *         "err own-connector", neither with an fd
 *   PH-31 "panel release" with a lease out: the leased CRTC off, revoked, off again, then DROP_MASTER
 *   PH-29 an instance with no panel id, held after a refused compensating release: its log says held, unrecorded
 *         (no panel id), recovered by "panel release" on its own control socket - no record name, no switch claim
 *   PH-16 "panel take" whose display-owner write fails: "err ...", the panel released again (truthful, recoverable)
 *   PH-17 "panel release" whose display-owner clear fails: "err ..."; the record recoverable by the next switch
 *   PH-18 "panel take" whose mode set is refused and whose release is then refused at DROP_MASTER: "err ... still held"
 *   L124 QDEVHOST-PANEL-BAR0-01 (stand, VM 102 boot series 02-05, 2026-12-08: "panel take" left the main loop 7-28 s in
 *   drm_modeset_lock - GETCRTC, OBJ_GETPROPERTIES - and no guest BAR0 access was served; reference: -[_PGDevice
 *   mmioReadAtOffset:] / mmioWriteAtOffset:value: never wait for display work).  The guest is tools/vfu-test-client on
 *   the instance's real vfio-user socket (test-v2 plugin, 30 frames/s, a moving cursor); the kernel's lock wait is the
 *   model's latch (kms-panel-test.c): one ioctl stops until the test opens it.  Once it has entered and while it holds
 *   (auditor consultation 20261207T232525Z): the guest's 10 BAR0 reads (each answered within 250 ms) and writes finish
 *   within 3 s, "panel status" answers within 250 ms, another transition request "err busy" within 250 ms, and the
 *   instance issues no master-only ioctl (its frames and cursor are owed, not concurrent); then the latch opens and
 *   every actor is joined, also on RED:
 *   PH-32 "panel take", the first take's GETCRTC latched (the stand's run-03/12 stack): status "standby"; then
 *         "ok taken WxH@Hz", master, scan, display-owner
 *   PH-33 "panel release", its CRTC off latched: status "owner"; then "ok released", master dropped, display-owner none
 *   PH-34 "panel lease", its CREATE_LEASE latched: status "owner"; the lessee fd arrives with the deferred reply
 *   PH-35 the start's take (--kms), its SET_MASTER latched: status "standby"; then the start holds the panel
 *   PH-36 D-PANELCTL-TIMEOUT: qdev-panelctl switch to a take that waits 4 s (beyond the 3 s request bound) waits for
 *         its answer and exits 0; one refused after that wait exits 1 with the instance's reason, not "no reply"
 *   PH-37 a KMS call on the main loop that takes over 100 ms is logged (debug) with its name and duration
 *         (D-KMS-OWNER-FRAME-IOCTLS: the frame path stays on the loop); L118 residual part 1: the take's present with a
 *         300 ms SETCRTC is the take's thread's (logged as its time on its own thread), not a main-loop call
 *   PH-38 the deferred reply's client, the take's SET_MASTER latched: (a) a half-closed client gets the answer; (b) a
 *         client gone before it: the take completes and is recorded, the instance serves on; (c) SIGTERM meanwhile:
 *         the instance waits for the transition, exits 0, master dropped with the close, display-owner not naming it
 *   PH-39 one failed pthread_create for a panel transition: do not run the transition on the BAR0-serving loop; reply
 *         with an error or log startup/hand-back failure, unhold the sink and retain the actual owner state.
 *   L124 PANEL-FAILOVER-01 (owner decision 2026-12-08, coordinator design and conditions; panel-owner.h): the panel of
 *   an owner that goes away goes to (a) the immediate previous owner, if it runs and is in v-aux-seat's ring (R2, audit
 *   finding 1: an older owner is never considered), else (b) the ring's next guest (its ascending order; a crashed
 *   owner has left the ring: its place in that order), else (c) none.  The ring double: QDEV_PANEL_RING_CMD prints
 *   <dir>/ring in v-aux-seat's "status" format.
 *   PH-40 SIGTERM of the owner 140 (ring 140 141 142, history 140 142 140): 142 takes the panel, not 141; exit < 5 s
 *   PH-44 then the device unit's ExecStopPost (the line of pve/qdev-host-device@.service, run as systemd would) is a
 *         no-op: exit 2 "skipped" in < 50 ms, display-owner unchanged (host_exit and ExecStopPost idempotent)
 *   PH-41 the immediate previous owner, running but outside the ring, is passed over; the ring's next after the owner
 *         wraps around
 *   PH-42 no ring ("guests:" missing): display-owner none, nobody takes, exit < 5 s
 *   PH-43 the target's SET_MASTER waits in the kernel: the owner's exit still ends < 5 s; the take completes later
 *   PH-45 SIGKILL of the owner (no host_exit): the unit's ExecStopPost clears the stale record and hands the panel to
 *         the next guest after the dead owner's place (its immediate predecessor 144 has exited; the older owner 142,
 *         in the ring, is not considered)
 *   PH-46 6 concurrent "failover ID" (all units of a stopping VM): one exits 0, five exit 2; one take, one owner write
 *   PH-47 the no-op paths (another VM; the owner's VM alive; already handed off): < 50 ms each, no socket connected
 *         (deaf listeners), no ring command run (it would sleep 3 s)
 *   PH-48 the bound: slow ring (1.5 s), a deaf first candidate, a target whose take waits in SET_MASTER: the verb
 *         ends < 5 s; R2: its outcome is "pending: 149 accepted the take" (exit 4), not "handed"; the take completes on
 *         its own
 *   R2 (audit HOLD 20261208T062222Z finding 3; coordinator 2026-12-08): "panel take notify" - the next candidate is
 *   asked only after a proven terminal outcome; a take that may go on ends the search (no competing take)
 *   PH-52 a take not sent (the candidate answered its probe, then its listener's backlog is full): the next takes it
 *   PH-54 a take that failed clean ("accepted", mode set refused, master dropped, no record; "err clean:"): the first
 *         candidate's DROP precedes the second's SET_MASTER; it never wrote the record nor entered the history
 *   PH-54b a take that failed unproven (its release refused: it holds the panel): pending, the next is not asked
 *   (the refused-before-start case, a first "err" with no take begun, is PO-18's: socket peers)
 *   PH-55 (mixed versions) an instance of the previous protocol ("err usage" to "panel take notify") gets the panel by
 *         one legacy "panel take"; exactly one take, the ring's next not asked (PO-19: the legacy outcomes)
 *   PH-56 a target already taking the panel answers busy: failover stays pending and does not ask the next target,
 *         with both the current protocol and the previous-protocol proxy
 *   L118 D-KMS-OWNER-FRAME-IOCTLS (stand SMOKE-22 runs B/C, 2026-12-08: the guest's wake mode set held the main loop
 *   0.48 s, twice):
 *   PH-50n (R4 coverage) "panel take notify" while that mode set is latched: a 500 ms first-line bound ends PENDING
 *         (not refused); a waiting caller's call has not returned after 1.5 s (its helper still running), then it
 *         gets "accepted" and "ok taken" once the latch opened
 *   L118 D-KMS-OWNER-FRAME-IOCTLS-RESIDUAL part 1 (the take's present: every Ctrl+Alt+Win panel switch ran its mode set
 *   on the target VM's BAR0 loop):
 *   PH-57 "panel take", its present's SETCRTC latched: bounded as PH-32 (status "standby", "err busy"); then "ok taken"
 *   PH-57b the start's take, its present's SETCRTC latched: bounded as PH-35; then the start holds the panel
 *   PH-58a (take-present R6) an owner-origin take (master held and recorded, no mode: a release whose DROP_MASTER was
 *          refused; the copy-path model cannot reach the zero-copy display-off), its
 *          present's SETCRTC latched: status "owner", qdev-panelctl status exits 0, a same-owner switch succeeds
 *   PH-58b/c (take-present R6) an owner-origin take whose thread cannot start, the record stale and the owner unrecorded:
 *          failover is pending and never asks the ring's next; the legacy take is classified pending
 *   PH-59a (take-present R7, audit HOLD 20261208T135224Z) the owner-origin take (PH-58a's state) whose present is
 *          refused: its compensating release paused right after a successful DROP_MASTER (the holder changed, the
 *          thread not done): "panel status" is not answered (no "owner"), qdev-panelctl status and a same-owner switch
 *          report no held success; the guest's BAR0 and "frame" stay served; then the take's error, the deferred
 *          status "standby", standby; then a real retake
 *   PH-59b control: the same with that DROP_MASTER refused: no answer but "owner" meanwhile; then the take's error
 *          naming the failed release, status "owner", master kept, a same-owner switch "already has the panel".
 *          L124 review F1, meanwhile: a failover with no record asks 120 first - pending, a live standby 135 never
 *          asked; a switch to 135 (the record naming 120) - refused, nothing changed, 135 never asked.  PH-59a/c: the
 *          waiting instance reads as timed out (live), never "gone".  PH-59a/b/c: a one-line status client reads the
 *          interim "waiting: " line at once (the deferral is signalled; a deaf socket stays skipped, PH-48)
 *   PH-59c an explicit "panel release" paused right after its successful DROP_MASTER: the same as PH-59a meanwhile;
 *          then "ok released", the deferred status "standby" (PH-33 keeps "owner" while its CRTC off is latched)
 *   PH-63 (D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE) the owner's owner-origin take whose present is refused releases
 *          master: the panel is re-offered (ring 180 181: 181 takes, display-owner 181).  PH-63b (R2): the same take as
 *          "take notify" whose requester went after "accepted": re-offered too.  PH-63c control: a requested release:
 *          no re-offer
 *   PH-63d..h (R2, audit HOLD 20261208T165520Z): d, the re-offer's target accepts, is still in its mode set when the
 *          re-offer's bound ends (PENDING), then fails clean: the next ring guest is asked only then, and takes; e, a
 *          notified owner-origin take whose requester stays for its outcome: answered not "clean", the owner re-offers;
 *          f, the target fails clean within the bound: the re-offer's own call goes on, the target does not; h, a
 *          same-id instance took the panel while the owner's failed take was dropping master: its record stays, no
 *          ring guest is asked
 *   PH-63i..k (R3, audit HOLD 20261208T174321Z): i (finding 1), ring 180 181 182 183: 181 fails clean within the
 *          re-offer's first call, 182 accepts and is still in its mode set past the bound, then fails clean: 183 is not
 *          asked meanwhile; then 183 is asked and takes, 181 asked once only.  j, k (finding 2), ring 180 181 182: the
 *          re-offer's thread is held after its whole "panel take notify" went to 181, before its first read, past the
 *          first answer's deadline (the main loop answers meanwhile); j: 181 fails clean meanwhile ("accepted" and its
 *          terminal coalesced in the socket), k: 181 is still in its mode set when the thread goes on (the lines split),
 *          then fails clean: 182 takes once, 181 does not re-offer as well
 *   PH-63l..n (R4, audit HOLD 20261209T071307Z): ring 180 181 182, 181 the previous owner and an instance of the
 *          previous protocol (old_proxy2: "err usage" to "panel take notify", 981 behind it); the re-offer's thread is
 *          held after its whole "panel take notify" went to 181, past the first answer's deadline (PH-63j/k's gate), so
 *          the usage line is read late, by the re-offer's watcher: 181 is still asked once with the legacy "panel take"
 *          before anyone else (PO-19's legacy outcomes): l, answered (981 takes; 182 not asked); m, sent but not
 *          answered (pending: nobody else is asked, the panel stays free); n, refused before a take began ("err busy: a
 *          panel release is under way": 182 takes).  Each: one notify and one legacy take reached 181
 *   PH-51 a failed KX_SCANOUT worker creation must not run a blocked mode set on the BAR0-serving loop, and the mode
 *         must eventually reach the screen after the failure clears
 *   PH-50 the owner's guest sets a 64x64 scanout (test-v2 BAR0 0x4c; an exact connector mode: a mode set), its SETCRTC
 *         latched: the guest's BAR0, "panel status" and "frame" answer within 250 ms, no frame fetched, no master-only
 *         ioctl; a "panel release" sent meanwhile waits for the mode set (no "err busy"); then the mode set, the
 *         release answered, the frames going on
 *   L124 D-KMS-OPEN-BEFORE-VFU (laptop journal 2026-12-07/08: the --kms open's connector probe waited 16-27 s in the
 *   kernel before the vfio-user socket was made; the VM's start waited for it):
 *   PH-58 main's start (host_main_start, the production order) with --kms-standby while the card's open (kms_probe) waits in
 *         the kernel model: the vfio-user and control sockets exist within 250 ms, "panel status" answers "standby" within
 *         1 s of the latch (the plugin's setup waits at most 500 ms for the EDID), then a guest's 5 BAR0 reads are
 *         answered within 250 ms each, no master-only ioctl; a "panel take" sent
 *         meanwhile waits for the open, then takes; the plugin was set up without the EDID (bound 0.5 s), the card opened
 *   PH-58b the same start with --kms: once its card is open it takes the panel from the recorded owner
 *   PH-58c (coordinator 2026-12-08, decision (b)) the same start whose card's open fails after its sockets exist: the
 *         instance serves its guest without a panel - one error record (level 0) naming the target and the refusal,
 *         "panel status"/"panel take" answer "err no kms output: probe failed: REASON", BAR0 served, no SET_MASTER,
 *         display-owner and master unchanged
 *   PH-58d the same start whose probe worker cannot be created (3 times): the card is never opened on the BAR0-serving
 *         loop - retried on a timer; meanwhile status "standby", BAR0 served, a "panel take" waits and ends "ok taken"
 *   PH-58e no probe worker ever: after its bounded tries, degraded as PH-58c with "probe failed: no probe thread: ..."
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#include <ftw.h>
#include <sys/wait.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/mman.h>
#include <poll.h>
#include <fcntl.h>
#include "panel-owner.h"

struct kp_model {   /* tools/kms-panel-test.c */
    int holder, denied, last, scan, refuse_set, refuse_set_errno, refuse_setcrtc, nev;
    struct { char op; int id; } ev[128];
    int refuse_drop, refuse_drop_errno;
    int refuse_crtc_off, refuse_cursor_clear;
    int slow_setcrtc, slow_setcrtc_ms;
    /* L118 U5 (tools/kms-panel-test.c): the card's other objects and DRM leases */
    int universal, universal_at_lease, nlease;
    struct { uint32_t lessee; int lessor; uint32_t obj[8]; int nobj; bool revoked, gone; } lease[8];
    uint32_t next_lessee;
    uint32_t lit[2];
    int refuse_lease_errno, refuse_revoke_errno;
    uint32_t refuse_off_crtc;
    int relight_in_revoke;
    int nlev;
    struct { char op; uint32_t id; } lev[64];
    uint32_t refuse_off_after_revoke;   /* U5 R2 */
    int slow_id, slow_set_master_ms;                                        /* L124 PANEL-BAR0-01 */
    int latch_op, latch_entered, latch_release, during_latch;
};
enum { KP_LATCH_NONE, KP_LATCH_GETCRTC, KP_LATCH_SET_MASTER, KP_LATCH_CRTC_OFF, KP_LATCH_LEASE, KP_LATCH_SETCRTC,
       KP_LATCH_DROP_DONE, KP_LATCH_PROBE, KP_LATCH_PROBE_CONN };   /* as tools/kms-panel-test.c (R7: right after
                                                                         * DROP_MASTER's outcome; R8: the probe's two) */
struct kp_model *kpt_shared_init(void);
kms_t *kpt_sink(void);
void kpt_ctl_probe(const char *path);
void kpt_mode(int w, int h);
void kpt_device(const char *card);
void kpt_card_fail(int e);

static unsigned checks, failures;
static void check(bool ok, const char *what, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *what, ...)
{
    va_list ap; va_start(ap, what);
    printf("%s ", ok ? "PASS" : "FAIL"); vprintf(what, ap); printf("\n");
    va_end(ap); fflush(stdout);
    checks++; failures += !ok;
}

static char dir[256], owner_file[300], panelctl[512];
static struct kp_model *M;

/* Fault boundary for PH-39 and PH-58d/e only: fail the next `armed` transition worker creations of one kind (PH-39: one)
 * in one child.  All other thread creation, including the production host logger, goes to libc.  The shared latch lets
 * the parent wait for the injected failure. */
typedef struct { int target_pid, kind, armed, entered; } thread_failure_t;
static thread_failure_t *thread_failure;
static bool fail_worker_take(void)                 /* one of the armed failures, if any is left */
{
    int a = __atomic_load_n(&thread_failure->armed, __ATOMIC_SEQ_CST);
    while (a > 0 && !__atomic_compare_exchange_n(&thread_failure->armed, &a, a - 1, false, __ATOMIC_SEQ_CST,
                                                 __ATOMIC_SEQ_CST)) {}
    return a > 0;
}
int __real_pthread_create(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *);
int __wrap_pthread_create(pthread_t *thread, const pthread_attr_t *attr, void *(*start)(void *), void *arg)
{
    if (thread_failure && start == kx_thread && thread_failure->kind == (int)kx.kind &&
        (thread_failure->target_pid == -2 || thread_failure->target_pid == getpid()) && fail_worker_take()) {
        __atomic_store_n(&thread_failure->entered, 1, __ATOMIC_SEQ_CST);
        return EAGAIN;
    }
    return __real_pthread_create(thread, attr, start, arg);
}
/* L124 D-KMS-OPEN-BEFORE-VFU R9 (OBV audit HOLD 20261208T214606Z): test-only order markers in the DRM model's event log
 * (M->ev), for PH-64 only.  An instance spawned while ev_marks is set (ev_mark_self, its own copy) records, in the one
 * shared sequence of its master events ('O' 'S' 's' 'D'):
 *   'T' its control read that holds a "panel take" / "panel release" line (the request is in the instance);
 *   'R' / 'E' right before it sends a reply line "ok released" / "ok taken ..." / "err ..." (the reply's emission;
 *       "accepted" is not marked: it is sent while the take's thread may record its own events);
 *   'W' / 'C' its display-owner publication (panel_owner_write_within) / clear (panel_owner_clear_if_within) that
 *       succeeded.
 * Linked with --wrap (tools/run-panel-handover-test.sh); every call passes through unchanged.  Every other test and
 * the orchestrator record nothing (ev_mark_self false).  One slot is reserved by compare-and-swap, never past the
 * log's 128 entries */
static bool ev_marks, ev_mark_self;
static void mark_ev(char op)
{
    if (!ev_mark_self || !M) return;
    int n = __atomic_load_n(&M->nev, __ATOMIC_SEQ_CST);
    do { if (n >= 128) return; } while (!__atomic_compare_exchange_n(&M->nev, &n, n + 1, false, __ATOMIC_SEQ_CST,
                                                                      __ATOMIC_SEQ_CST));
    M->ev[n].id = (int)getpid();
    __atomic_store_n(&M->ev[n].op, op, __ATOMIC_SEQ_CST);
}
/* R9: the logs are reset only while no instance acts; their entries are zeroed first, so a slot reserved (kp_ev,
 * kp_lev, mark_ev: its count advanced) but not yet written reads op 0 - no event - never an earlier case's entry */
static void ev_reset(void) { memset(M->ev, 0, sizeof(M->ev)); __atomic_store_n(&M->nev, 0, __ATOMIC_SEQ_CST); }
static void lev_reset(void) { memset(M->lev, 0, sizeof(M->lev)); __atomic_store_n(&M->nlev, 0, __ATOMIC_SEQ_CST); }
static bool has_prefix(const void *b, size_t n, const char *p) { size_t l = strlen(p); return n >= l && !memcmp(b, p, l); }
/* L118 fault boundary for PH-63j/k only (R3 finding 2): one instance's "panel take notify" request, sent whole, then its
 * sending thread held (one-shot) before it reads the first answer, until the test releases it (20 s cap).  Every other
 * send, and every other process's, goes to libc unchanged (after R9's markers, which come first: "right before it
 * sends"). */
typedef struct { int target_pid, armed, entered, release; } send_gate_t;
static send_gate_t *send_gate;
ssize_t __real_send(int fd, const void *buf, size_t n, int flags);
ssize_t __wrap_send(int fd, const void *buf, size_t n, int flags)
{
    static const char req[] = "panel take notify\n";
    if (ev_mark_self) {
        if (has_prefix(buf, n, "ok released") || has_prefix(buf, n, "ok taken")) mark_ev('R');
        else if (has_prefix(buf, n, "err ")) mark_ev('E');
    }
    const ssize_t w = __real_send(fd, buf, n, flags);
    if (send_gate && w == (ssize_t)n && n == sizeof(req) - 1 && !memcmp(buf, req, n) &&
        send_gate->target_pid == getpid() && __atomic_exchange_n(&send_gate->armed, 0, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&send_gate->entered, 1, __ATOMIC_SEQ_CST);
        for (int i = 0; i < 2000 && !__atomic_load_n(&send_gate->release, __ATOMIC_SEQ_CST); i++) usleep(10000);
    }
    return w;
}
ssize_t __real_read(int fd, void *buf, size_t n);
ssize_t __wrap_read(int fd, void *buf, size_t n)
{
    ssize_t r = __real_read(fd, buf, n);
    if (ev_mark_self && r > 0 && (memmem(buf, (size_t)r, "panel take", 10) || memmem(buf, (size_t)r, "panel release", 13)))
        mark_ev('T');
    return r;
}
int __real_panel_owner_write_within(const char *file, const char *id, int lock_ms);
int __wrap_panel_owner_write_within(const char *file, const char *id, int lock_ms)
{
    int r = __real_panel_owner_write_within(file, id, lock_ms);
    if (r == 0 && id) mark_ev('W');
    return r;
}
int __real_panel_owner_clear_if_within(const char *file, const char *id, int lock_ms);
int __wrap_panel_owner_clear_if_within(const char *file, const char *id, int lock_ms)
{
    int r = __real_panel_owner_clear_if_within(file, id, lock_ms);
    if (r == 0) mark_ev('C');
    return r;
}

/* ------------------------------------------------------------------ an instance (child process) */
static int stall_ms;                               /* PH-15: the instance's main loop is busy this long once it runs */
static gboolean stall_once(gpointer data) { (void)data; usleep((useconds_t)stall_ms * 1000); return G_SOURCE_REMOVE; }
static int init_ms;                                /* PH-21/22: a slow start (as plugin setup) before the main loop */
static bool with_cursor;                           /* PH-24: the guest shows a cursor */
static uint32_t glyph[8 * 8];
static char log_to[320];                           /* PH-25/26: the instance's log (stderr) into this file */
static char vfu_plugin[512], vfu_client[512];      /* PH-32..: the test-v2 plugin and tools/vfu-test-client */
static bool with_vfu;                              /* PH-32..: the instance serves a guest's BAR0 (setup_vfu) */
static bool with_mode64;                           /* PH-50: the connector also lists 64x64 (kpt_mode) */
static bool real_start;                            /* PH-58: the instance starts as main does (host_main_start) */
static int real_start_fail;                        /* PH-58c: its card's open fails with this errno */
static _Noreturn void instance(const char *id, const char *dev, int kms_mode_arg, bool surface)
{
    static char ctl[400], name[64];
    ev_mark_self = ev_marks;                       /* R9: PH-64's order markers (mark_ev) */
    if (log_to[0]) {
        int lfd = open(log_to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (lfd < 0 || dup2(lfd, STDERR_FILENO) < 0) _exit(3);
        close(lfd);
    }
    snprintf(ctl, sizeof(ctl), "%s/%s-%s", dir, id, dev);
    mkdir(ctl, 0750);
    snprintf(ctl, sizeof(ctl), "%s/%s-%s/control.sock", dir, id, dev);
    snprintf(name, sizeof(name), "VM%s-%s", id, dev);
    host_log_bootstrap();
    host_log_activate();
    opt.control = ctl; opt.vm_name = name;
    kpt_ctl_probe(ctl);                            /* PH-20: a master granted before the socket exists is recorded */
    if (real_start) {                              /* PH-58: main's own start (host_main_start); its card opened by kms_probe */
        static char vsock[400];
        snprintf(vsock, sizeof(vsock), "%s/%s-%s/dev.sock", dir, id, dev);
        opt.kms = "/dev/dri/test-card:eDP-1"; opt.kms_standby = kms_mode_arg == 2;
        opt.plugin = vfu_plugin; opt.plugin_args = "fps=30,mode=128x128"; opt.socket = vsock;
        kpt_device("/dev/dri/test-card");
        if (real_start_fail) kpt_card_fail(real_start_fail);
        host_main_start();
        GMainLoop *loop = g_main_loop_new(NULL, FALSE);
        g_main_loop_run(loop);
        _exit(4);
    }
    listeners = g_ptr_array_new(); exports = g_ptr_array_new(); disp.sinks = g_ptr_array_new();
    if (kms_mode_arg) {                            /* 1: --kms; 2: --kms --kms-standby */
        opt.kms = "/dev/dri/test-card:Test-1";
        opt.kms_standby = kms_mode_arg == 2;
        kms = kpt_sink();
        if (with_mode64) kpt_mode(64, 64);
        kms_attach();
    }
    if (with_vfu) {                                /* PH-32..: as main: the plugin, its BAR0 on this main loop, frames */
        static char vsock[400];
        snprintf(vsock, sizeof(vsock), "%s/%s-%s/dev.sock", dir, id, dev);
        opt.plugin = vfu_plugin; opt.plugin_args = "fps=30,mode=128x128"; opt.socket = vsock;
        dma_map = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
        wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        if (wake_fd < 0) _exit(3);
        g_unix_fd_add(wake_fd, G_IO_IN, wake_cb, NULL);
        load_plugin();
        kms_negotiate_zero_copy();
        setup_vfu();
        disp_initial();
    }
    if (surface) {                                 /* the guest's current frame: a 64x48 XRGB slot */
        int fd = memfd_create("panel-handover-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0 || ftruncate(fd, 16384) < 0) _exit(3);
        qdp_scanout now = { .enabled = true, .fd = fd, .offset = 0, .width = 64, .height = 48, .stride = 256,
                            .pixman_format = 0x20020888u };
        disp_set_mode(&now);
    }
    if (with_cursor && kms) {                      /* recorded while standby; the take shows it */
        for (int i = 0; i < 64; i++) glyph[i] = 0xff00ff00u;
        kms_cursor(kms, glyph, 8, 8, 1, 1, true, true, 4, 4);
    }
    if (init_ms) usleep((useconds_t)init_ms * 1000);   /* main: plugin setup and the rest run before setup_control */
    setup_control();
    g_unix_signal_add(SIGTERM, on_term, NULL);
    /* PH-15: after everything the start queued on the main loop (the panel's start included), the loop is busy: the
     * instance holds the panel and its record but answers no request for stall_ms */
    if (stall_ms) g_idle_add_full(G_PRIORITY_DEFAULT, stall_once, NULL, NULL);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    _exit(4);
}
/* the test's mkdtemp directory (tmpfs: RAM) is removed at the end, failed runs included; QDEV_TEST_KEEP_DIR=1 keeps it
 * for a post-mortem.  Only a /tmp/panel-handover-XXXXXX path is ever removed */
static int rm_entry(const char *p, const struct stat *s, int t, struct FTW *f)
{
    (void)s; (void)t; (void)f;
    remove(p);
    return 0;
}
static void rm_test_dir(void)
{
    const char *keep = getenv("QDEV_TEST_KEEP_DIR");
    if (keep && *keep && strcmp(keep, "0")) { printf("test directory kept: %s\n", dir); return; }
    if (strncmp(dir, "/tmp/panel-handover-", 20) || strlen(dir) != 26) return;
    nftw(dir, rm_entry, 16, FTW_DEPTH | FTW_PHYS);
}

static pid_t spawn(const char *id, const char *dev, int kms_mode_arg, bool surface)
{
    fflush(NULL);
    pid_t p = fork();
    if (p < 0) { perror("fork"); exit(2); }
    if (p == 0) instance(id, dev, kms_mode_arg, surface);
    return p;
}

/* ------------------------------------------------------------------ the orchestrator (this process) */
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static bool request(const char *id, const char *dev, const char *line, char *reply, size_t n)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/%s-%s/control.sock", dir, id, dev);
    return panel_request(path, line, reply, n, 3000) == 0;
}
static bool wait_answer(const char *id, const char *dev)
{
    char r[PANEL_REPLY_MAX];
    for (double t0 = now_ms(); now_ms() - t0 < 5000; usleep(20000)) if (request(id, dev, "frame", r, sizeof(r))) return true;
    return false;
}
static const char *status(const char *id)
{
    static char r[PANEL_REPLY_MAX];
    if (!request(id, "gpu0r", "panel status", r, sizeof(r))) snprintf(r, sizeof(r), "(no answer)");
    return r;
}
static const char *owner(void)
{
    static char buf[64];
    FILE *f = fopen(owner_file, "r");
    if (!f) return "(missing)";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}
static int tmp_files(void)                     /* leftovers of the atomic writes */
{
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) n += strstr(e->d_name, ".tmp") != NULL;
    if (d) closedir(d);
    return n;
}
/* qdev-panelctl ARGS..., its exit status and its stdout+stderr */
static int panelctl_run(char *out, size_t n, const char *a1, const char *a2)
{
    int p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c == 0) {
        dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
        execl(panelctl, panelctl, a1, a2, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    size_t got = 0;
    for (ssize_t r; got + 1 < n && (r = read(p[0], out + got, n - 1 - got)) > 0;) got += (size_t)r;
    out[got] = 0;
    close(p[0]);
    int st;
    waitpid(c, &st, 0);
    if (got && out[got - 1] == '\n') out[got - 1] = 0;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
/* PH-25/26: whether an instance's log (log_to) shows needle within wait_ms (the log is written by a worker thread) */
static bool log_has(const char *path, const char *needle, int wait_ms)
{
    static char buf[65536];
    for (double t0 = now_ms();; usleep(20000)) {
        FILE *f = fopen(path, "r");
        size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
        if (f) fclose(f);
        buf[n] = 0;
        if (strstr(buf, needle)) return true;
        if (now_ms() - t0 >= wait_ms) return false;
    }
}
static int log_count(const char *path, const char *needle);   /* PH-37 (L124's, defined with the failover cases) */
/* ------------------------------------------------------------------ L124 QDEVHOST-PANEL-BAR0-01 (PH-32..PH-37) */
static bool request_within(const char *id, const char *line, char *reply, size_t n, int ms)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/%s-gpu0r/control.sock", dir, id);
    return panel_request(path, line, reply, n, ms) == 0;
}
static bool wait_path(const char *path, int ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(10000)) if (access(path, F_OK) == 0) return true;
    return false;
}
/* a guest on the instance's BAR0 (tools/vfu-test-client, its output into out): after start_ms, rounds of a read that
 * must be answered within bound_ms and a write, gap_ms apart; last, the plugin's host-rule violations (0x34) must be 0 */
static pid_t bar0_guest(const char *id, int start_ms, int rounds, int bound_ms, int gap_ms, const char *out)
{
    char sock[400], s0[16], b[16], g[16];
    snprintf(sock, sizeof(sock), "%s/%s-gpu0r/dev.sock", dir, id);
    snprintf(s0, sizeof(s0), "%d", start_ms); snprintf(b, sizeof(b), "%d", bound_ms); snprintf(g, sizeof(g), "%d", gap_ms);
    char **av = calloc((size_t)(16 + rounds * 10), sizeof(char *));
    int n = 0;
    av[n++] = vfu_client; av[n++] = sock; av[n++] = "sleep"; av[n++] = s0;
    for (int i = 0; i < rounds; i++) {
        av[n++] = "r32max"; av[n++] = "bar0"; av[n++] = "0x0"; av[n++] = b;
        av[n++] = "w32"; av[n++] = "bar0"; av[n++] = "0x4"; av[n++] = "0";
        av[n++] = "sleep"; av[n++] = g;
    }
    av[n++] = "expect32"; av[n++] = "bar0"; av[n++] = "0x34"; av[n++] = "0";
    av[n] = NULL;
    fflush(NULL);
    pid_t p = fork();
    if (p == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (fd < 0) _exit(3);
        dup2(fd, 1); dup2(fd, 2);
        execv(vfu_client, av);
        _exit(127);
    }
    free(av);
    return p;
}
/* the guest writes a register of its test-v2 device (BAR0) through tools/vfu-test-client; its exit status */
static int guest_write(const char *id, const char *reg, uint32_t v, const char *out)
{
    char sock[400], val[24], at[16];
    snprintf(sock, sizeof(sock), "%s/%s-gpu0r/dev.sock", dir, id);
    snprintf(val, sizeof(val), "%#x", v);
    snprintf(at, sizeof(at), "%s", reg);
    char *av[] = { vfu_client, sock, "w32", "bar0", at, val, NULL };
    fflush(NULL);
    pid_t p = fork();
    if (p == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (fd < 0) _exit(3);
        dup2(fd, 1); dup2(fd, 2);
        execv(vfu_client, av);
        _exit(127);
    }
    int st = 0;
    bool done = false;
    for (int i = 0; i < 300 && !(done = waitpid(p, &st, WNOHANG) == p); i++) usleep(10000);
    if (!done) { kill(p, SIGKILL); waitpid(p, &st, 0); return 128; }
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
/* PH-50: the guest sets its scanout (0x4c: W << 16 | H) */
static int guest_scanout(const char *id, uint32_t w, uint32_t h, const char *out)
{
    return guest_write(id, "0x4c", w << 16 | h, out);
}
static unsigned long long frame_seq(const char *reply)   /* "ok SEQ ..." of "frame" */
{
    unsigned long long s = 0;
    return sscanf(reply, "ok %llu", &s) == 1 ? s : 0;
}
/* the guest's result: its exit status, reads answered in time, failed checks, the slowest read */
typedef struct { int rc, reads, fails; double max_ms; } guest_t;
static guest_t bar0_result(pid_t p, const char *out)
{
    guest_t g = { -1, 0, 0, 0 };
    int st = 0;
    if (p > 0) {                                   /* else reaped by the caller already */
        waitpid(p, &st, 0);
        g.rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
    }
    FILE *f = fopen(out, "r");
    char line[512];
    while (f && fgets(line, sizeof(line), f)) {
        double ms;
        const char *a = strstr(line, "answered in ");
        if (a && sscanf(a, "answered in %lf ms", &ms) == 1) { if (ms > g.max_ms) g.max_ms = ms; g.reads += !strncmp(line, "PASS", 4); }
        g.fails += !strncmp(line, "FAIL", 4);
    }
    if (f) fclose(f);
    return g;
}
/* a control request from another process, sent after delay_ms; its answer time and reply (async_result) */
typedef struct { pid_t pid; int fd; } areq_t;
/* half_close: the request written, then the socket half-closed (as socat does), then its answer read (one line) */
static bool hc_request(const char *id, const char *line, char *reply, size_t n, int bound_ms)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s/%s-gpu0r/control.sock", dir, id);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) return false;
    char l[256];
    snprintf(l, sizeof(l), "%s\n", line);
    if (write(fd, l, strlen(l)) != (ssize_t)strlen(l) || shutdown(fd, SHUT_WR) < 0) { close(fd); return false; }
    size_t got = 0;
    for (double t0 = now_ms(); got + 1 < n && now_ms() - t0 < bound_ms;) {
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        if (poll(&pf, 1, 50) <= 0) continue;
        ssize_t r = read(fd, reply + got, 1);
        if (r <= 0) break;
        if (reply[got] == '\n') break;
        got++;
    }
    reply[got] = 0;
    close(fd);
    return got > 0;
}
static areq_t async_request_hc(const char *id, const char *line, int delay_ms, int bound_ms, bool half_close)
{
    int p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        usleep((useconds_t)delay_ms * 1000);
        char r[PANEL_REPLY_MAX], path[400];
        double t0 = now_ms();
        bool ok;
        int lfd = -1;
        if (half_close) ok = hc_request(id, line, r, sizeof(r), bound_ms);
        else if (!strncmp(line, "panel lease", 11)) {      /* the lessee fd comes with the reply (SCM_RIGHTS) */
            snprintf(path, sizeof(path), "%s/%s-gpu0r/control.sock", dir, id);
            ok = panel_request_fd(path, line, r, sizeof(r), &lfd, bound_ms) == 0;
        } else ok = request_within(id, line, r, sizeof(r), bound_ms);
        dprintf(p[1], "%.0f %s%s", now_ms() - t0, ok ? r : "(no answer)", lfd >= 0 ? " [fd]" : "");
        _exit(0);
    }
    close(p[1]);
    return (areq_t){ c, p[0] };
}
static areq_t async_request(const char *id, const char *line, int delay_ms, int bound_ms)
{
    return async_request_hc(id, line, delay_ms, bound_ms, false);
}
static double async_result(areq_t a, char *reply, size_t n)
{
    char buf[PANEL_REPLY_MAX + 32] = "";
    size_t got = 0;
    for (ssize_t r; got + 1 < sizeof(buf) && (r = read(a.fd, buf + got, sizeof(buf) - 1 - got)) > 0;) got += (size_t)r;
    buf[got] = 0;
    close(a.fd);
    waitpid(a.pid, NULL, 0);
    double ms = -1;
    int off = 0;
    if (sscanf(buf, "%lf %n", &ms, &off) < 1) ms = -1;
    snprintf(reply, n, "%s", buf + off);
    return ms;
}
/* the kernel model's latch (kms-panel-test.c): armed for identity id (-2: any) at ioctl op; entered; opened */
static void latch_arm(int id, int op)
{
    __atomic_store_n(&M->latch_release, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&M->latch_entered, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&M->during_latch, 0, __ATOMIC_SEQ_CST);
    M->slow_id = id;
    __atomic_store_n(&M->latch_op, op, __ATOMIC_SEQ_CST);
}
static bool latch_wait_entered(int ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(5000))
        if (__atomic_load_n(&M->latch_entered, __ATOMIC_SEQ_CST)) return true;
    return false;
}
static void latch_open(void) { __atomic_store_n(&M->latch_release, 1, __ATOMIC_SEQ_CST); }
/* the next n creations of a `kind` worker fail (PH-39: 1) */
static void fail_worker_arm_n(int pid, kx_kind_t kind, int n)
{
    thread_failure->target_pid = pid; thread_failure->kind = kind;
    __atomic_store_n(&thread_failure->entered, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&thread_failure->armed, n, __ATOMIC_SEQ_CST);
}
static void fail_worker_arm(int pid, kx_kind_t kind) { fail_worker_arm_n(pid, kind, 1); }
static bool fail_worker_wait(int ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(5000))
        if (__atomic_load_n(&thread_failure->entered, __ATOMIC_SEQ_CST)) return true;
    return false;
}
static bool wait_exit(pid_t p, int ms, int *st)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(10000)) if (waitpid(p, st, WNOHANG) == p) return true;
    return false;
}
/* PH-32..35: the transition (line on id's control socket; NULL: the instance's start, already under way) stops at the
 * armed latch.  Once it is there and while it stays: a guest on BAR0 (10 rounds of a read bound by 250 ms and a write;
 * it must finish within 3 s), "panel status" and a second transition request (sec_line), each bound by 1 s; the master-
 * only ioctls of the identity meanwhile (during_latch).  Then the latch opens and every actor is joined (also on RED). */
typedef struct {
    bool entered, guest_done;
    guest_t g;
    double st_ms, sec_ms, req_ms;
    char st[PANEL_REPLY_MAX], sec[PANEL_REPLY_MAX], reply[PANEL_REPLY_MAX + 8];
    int during;
} latched_t;
static latched_t latched_run(const char *id, const char *line, const char *sec_line, const char *tag)
{
    latched_t L = { 0 };
    char gout[400];
    areq_t req = { -1, -1 };
    double t0 = now_ms();
    if (line) req = async_request(id, line, 0, 20000);
    L.entered = latch_wait_entered(5000);
    snprintf(gout, sizeof(gout), "%s/%s-guest.log", dir, tag);
    pid_t g = bar0_guest(id, 0, 10, 250, 30, gout);
    areq_t st = async_request(id, "panel status", 0, 1000);
    areq_t sec = async_request(id, sec_line, 50, 1000);
    int gst = 0;
    L.guest_done = wait_exit(g, 3000, &gst);
    L.st_ms = async_result(st, L.st, sizeof(L.st));
    L.sec_ms = async_result(sec, L.sec, sizeof(L.sec));
    L.during = __atomic_load_n(&M->during_latch, __ATOMIC_SEQ_CST);
    latch_open();
    if (!L.guest_done) waitpid(g, &gst, 0);
    /* bar0_result reaps; here the child is reaped already: read its output with the status kept */
    L.g = bar0_result(-1, gout);
    L.g.rc = WIFEXITED(gst) ? WEXITSTATUS(gst) : 128;
    if (line) {
        async_result(req, L.reply, sizeof(L.reply));
        L.req_ms = now_ms() - t0;
    }
    return L;
}
static void check_latched(const latched_t *L, const char *ph, const char *what, const char *status_during, bool pre)
{
    check(pre && L->entered && L->guest_done && L->g.rc == 0 && L->g.fails == 0 && L->g.reads == 10 && L->g.max_ms <= 250,
          "%s the guest's BAR0 while the %s is latched in the kernel: done in time %d, %d of 10 reads answered (slowest "
          "%.1f ms, bound 250), %d failed checks, exit %d", ph, what, L->guest_done, L->g.reads, L->g.max_ms, L->g.fails,
          L->g.rc);
    check(L->st_ms >= 0 && L->st_ms <= 250 && !strcmp(L->st, status_during), "%s panel status while the %s is latched: "
          "'%s' in %.0f ms (expected '%s')", ph, what, L->st, L->st_ms, status_during);
    check(L->sec_ms >= 0 && L->sec_ms <= 250 && !strncmp(L->sec, "err busy", 8), "%s another transition request while "
          "the %s is latched: '%s' in %.0f ms", ph, what, L->sec, L->sec_ms);
    check(L->during == 0, "%s no master-only ioctl of the instance while its %s is latched (frames and cursor of the guest "
          "keep coming): %d", ph, what, L->during);
}

/* take-present R7 (PH-59): the owner's transition (line on id's control socket) paused by the model right after its
 * DROP_MASTER's outcome (KP_LATCH_DROP_DONE: dropped, or refused), its thread not done.  While it stays: the holder and
 * the record; "panel status" sent (bound 15 s) and whether it is still unanswered when the latch opens; a guest on BAR0
 * (10 rounds bound by 250 ms) and "frame" (bound 1 s); with panelctl, qdev-panelctl status (--timeout 500) and a
 * same-owner switch (the record names id).  Then the latch opens and every actor is joined (also on RED) */
typedef struct {
    bool entered, st_pending, guest_done;
    guest_t g;
    int holder_during, rc_st, rc_sw;
    double fr_ms, st_ms;
    char owner_during[64], fr[PANEL_REPLY_MAX + 32], st[PANEL_REPLY_MAX + 32], reply[PANEL_REPLY_MAX + 8];
    char pst[1024], psw[1024];
    char raw[PANEL_REPLY_MAX];                     /* F1: the first line a one-line client reads for its status */
    double raw_ms;
} dropped_t;
/* a one-line client (as a script that reads one line): connect, the line, its first reply line within bound_ms; then
 * it closes (the final answer, if any, is sent to a closed socket) */
static double raw_first_line(const char *id, const char *line, char *reply, size_t n, int bound_ms)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s/%s-gpu0r/control.sock", dir, id);
    reply[0] = 0;
    double t0 = now_ms();
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) { if (fd >= 0) close(fd); return -1; }
    char l[256];
    snprintf(l, sizeof(l), "%s\n", line);
    if (write(fd, l, strlen(l)) != (ssize_t)strlen(l)) { close(fd); return -1; }
    size_t got = 0;
    while (got + 1 < n && now_ms() - t0 < bound_ms) {
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        if (poll(&pf, 1, 20) <= 0) continue;
        if (read(fd, reply + got, 1) != 1 || reply[got] == '\n') break;
        got++;
    }
    reply[got] = 0;
    close(fd);
    return now_ms() - t0;
}
static bool areq_pending(areq_t a) { struct pollfd p = { .fd = a.fd, .events = POLLIN }; return poll(&p, 1, 0) == 0; }
static int panelctl_run3(char *out, size_t n, double *ms, const char *a1, const char *a2, const char *a3);
static dropped_t dropped_run_ex(const char *id, int pid, const char *line, bool panelctl_too, const char *tag,
                                void (*during)(void *), void *ctx);
static dropped_t dropped_run(const char *id, int pid, const char *line, bool panelctl_too, const char *tag)
{
    return dropped_run_ex(id, pid, line, panelctl_too, tag, NULL, NULL);
}
/* during(ctx): more actors while the latch holds (after status, the guest and "frame" were started) */
static dropped_t dropped_run_ex(const char *id, int pid, const char *line, bool panelctl_too, const char *tag,
                                void (*during)(void *), void *ctx)
{
    dropped_t D = { .rc_st = -1, .rc_sw = -1 };
    char gout[400];
    latch_arm(pid, KP_LATCH_DROP_DONE);
    areq_t req = async_request(id, line, 0, 20000);
    D.entered = latch_wait_entered(5000);
    D.holder_during = M->holder;
    snprintf(D.owner_during, sizeof(D.owner_during), "%s", owner());
    areq_t st = async_request(id, "panel status", 0, 15000);
    D.raw_ms = raw_first_line(id, "panel status", D.raw, sizeof(D.raw), 1000);
    snprintf(gout, sizeof(gout), "%s/%s-guest.log", dir, tag);
    pid_t g = bar0_guest(id, 0, 10, 250, 30, gout);
    areq_t fr = async_request(id, "frame", 0, 1000);
    if (panelctl_too) {
        D.rc_st = panelctl_run3(D.pst, sizeof(D.pst), NULL, "--timeout", "500", "status");
        D.rc_sw = panelctl_run3(D.psw, sizeof(D.psw), NULL, "switch", id, NULL);
    } else usleep(600000);
    if (during) during(ctx);
    int gst = 0;
    D.guest_done = wait_exit(g, 3000, &gst);
    D.fr_ms = async_result(fr, D.fr, sizeof(D.fr));
    D.st_pending = areq_pending(st);
    latch_open();
    if (!D.guest_done) waitpid(g, &gst, 0);
    D.g = bar0_result(-1, gout);
    D.g.rc = WIFEXITED(gst) ? WEXITSTATUS(gst) : 128;
    async_result(req, D.reply, sizeof(D.reply));
    D.st_ms = async_result(st, D.st, sizeof(D.st));
    latch_arm(-1, KP_LATCH_NONE);
    return D;
}
/* PH-59b (L124 review F1): while 120's compensating DROP_MASTER is refused and paused (120 keeps master): a failover
 * from 139 with no record (PH-27's unrecorded owner: the record written "none" here) and the ring "120 135" - 120 is
 * asked first; then, the record naming 120 again, "qdev-panelctl switch 135".  135 (a live standby) must never be
 * asked to take: no SET_MASTER of it in the model (events from ev0) */
static void put_text(const char *path, const char *text);
typedef struct { int fr, rc_sw, ev0, ev1, wr0, wr1; char fmsg[1024], psw[1024]; } ph59b_t;
static void ph59b_during(void *a)
{
    ph59b_t *x = a;
    char ringp[400];
    snprintf(ringp, sizeof(ringp), "%s/ring", dir);
    x->ev0 = M->nev;
    x->wr0 = panel_owner_write(owner_file, NULL);
    put_text(ringp, "guests: 120 135\n");
    x->fr = panel_failover(panel_owner_file(), panel_sockets_template(), panel_ring_command(), "139", false, 4000,
                           x->fmsg, sizeof(x->fmsg));
    put_text(ringp, "");
    x->wr1 = panel_owner_write(owner_file, "120");
    x->rc_sw = panelctl_run3(x->psw, sizeof(x->psw), NULL, "switch", "135", NULL);
    x->ev1 = M->nev;
}
static void check_dropped_served(const dropped_t *D, const char *ph)
{
    check(D->guest_done && D->g.rc == 0 && D->g.fails == 0 && D->g.reads == 10 && D->g.max_ms <= 250 &&
          D->fr_ms >= 0 && D->fr_ms <= 250 && strncmp(D->fr, "(no answer)", 11),
          "%s while paused after DROP_MASTER: the guest's BAR0 done in time %d, %d of 10 reads (slowest %.1f ms, bound "
          "250), %d failed checks, exit %d; another control request ('frame') answered '%s' in %.0f ms", ph,
          D->guest_done, D->g.reads, D->g.max_ms, D->g.fails, D->g.rc, D->fr, D->fr_ms);
    /* L124 review F1 (coordinator 2026-12-08): the deferral is signalled at once with the exact interim prefix */
    check(!strncmp(D->raw, "waiting: ", 9) && D->raw_ms >= 0 && D->raw_ms < 250,
          "%s while paused after DROP_MASTER: a one-line status client reads '%s' after %.0f ms (expected the interim "
          "'waiting: ...' line at once, < 250 ms)", ph, D->raw, D->raw_ms);
}

/* A single worker-create failure while its modeled KMS call would block. The test opens the latch on RED as well. */
static void check_worker_failure(const char *id, pid_t pid, kx_kind_t kind, const char *line,
                                 int latch_op, const char *expected_status, int expected_holder,
                                 const char *expected_owner, const char *tag)
{
    char guest_log[400], reply[PANEL_REPLY_MAX], st_reply[PANEL_REPLY_MAX];
    latch_arm(pid, latch_op);
    fail_worker_arm(pid, kind);
    areq_t req = async_request_hc(id, line, 0, 5000, true); /* reply after half-close */
    bool injected = fail_worker_wait(2000);
    snprintf(guest_log, sizeof(guest_log), "%s/%s-guest.log", dir, tag);
    pid_t g = bar0_guest(id, 0, 3, 250, 10, guest_log);
    areq_t st = async_request(id, "panel status", 0, 500);
    int gst = 0;
    bool guest_done = wait_exit(g, 1500, &gst);
    double st_ms = async_result(st, st_reply, sizeof(st_reply));
    bool entered = __atomic_load_n(&M->latch_entered, __ATOMIC_SEQ_CST);
    int holder_during = M->holder;
    char owner_during[64]; snprintf(owner_during, sizeof(owner_during), "%s", owner());
    latch_open();
    if (!guest_done) waitpid(g, &gst, 0);
    guest_t gr = bar0_result(-1, guest_log);
    gr.rc = WIFEXITED(gst) ? WEXITSTATUS(gst) : 128;
    double req_ms = async_result(req, reply, sizeof(reply));
    check(injected && !entered && guest_done && gr.rc == 0 && gr.fails == 0 && gr.reads == 3 &&
          gr.max_ms <= 250 && st_ms <= 500 && !strcmp(st_reply, expected_status) &&
          holder_during == expected_holder && !strcmp(owner_during, expected_owner) &&
          !strncmp(reply, "err ", 4) && strstr(reply, "thread") && req_ms <= 1000,
          "%s create failure: injected %d, ioctl-entered %d, guest %d/%d reads rc %d, status '%s' %.0f ms, "
          "holder %d owner '%s', reply '%s' %.0f ms", tag, injected, entered, guest_done, gr.reads, gr.rc,
          st_reply, st_ms, holder_during, owner_during, reply, req_ms);
}

/* the index of the last master event (op, id) at or after from; -1 none */
static int ev_find(int from, char op, int id)
{
    int at = -1;
    for (int i = from; i < M->nev; i++) if (M->ev[i].op == op && M->ev[i].id == id) at = i;
    return at;
}
/* ------------------------------------------------------------------ L124 PANEL-FAILOVER-01 (PH-40..PH-48) */
static int ev_count(int from, char op, int id)
{
    int n = 0;
    for (int i = from; i < M->nev; i++) n += M->ev[i].op == op && M->ev[i].id == id;
    return n;
}
static void put_text(const char *path, const char *text)    /* the test's own files: the ring double's output */
{
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0 || fclose(f) != 0) { perror(path); exit(2); }
}
/* qdev-panelctl with up to three arguments (NULL ends), its exit status, its output and its wall time */
static int panelctl_run3(char *out, size_t n, double *ms, const char *a1, const char *a2, const char *a3)
{
    int p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    double t0 = now_ms();
    pid_t c = fork();
    if (c == 0) {
        dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
        execl(panelctl, panelctl, a1, a2, a3, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    size_t got = 0;
    for (ssize_t r; got + 1 < n && (r = read(p[0], out + got, n - 1 - got)) > 0;) got += (size_t)r;
    out[got] = 0;
    close(p[0]);
    int st;
    waitpid(c, &st, 0);
    if (ms) *ms = now_ms() - t0;
    if (got && out[got - 1] == '\n') out[got - 1] = 0;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
/* a control socket nobody answers: bound and listening, never accepted; POLLIN on it = somebody connected */
static int deaf_listener(const char *path)
{
    char d[400];
    snprintf(d, sizeof(d), "%s", path);
    char *slash = strrchr(d, '/');
    if (slash) { *slash = 0; mkdir(d, 0750); }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) { perror(path); exit(2); }
    return fd;
}
static bool deaf_touched(int fd) { struct pollfd p = { .fd = fd, .events = POLLIN }; return poll(&p, 1, 0) > 0; }
/* R2 PH-52: a panel instance whose control socket answers one "panel status" ("standby", as a live instance) and then
 * stops accepting: it fills its own backlog, so a later connect waits (as a stuck instance's listener does).  A child
 * process (killed by the caller); it reports each line it read on its stdout pipe (*rd: the read end). */
static pid_t fill_peer(const char *path, int *rd)
{
    int fd = deaf_listener(path), p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c < 0) { perror("fork"); exit(2); }
    if (c == 0) {
        close(p[0]);
        int s = accept(fd, NULL, NULL);
        char line[128]; size_t n = 0;
        while (s >= 0 && n + 1 < sizeof(line) && read(s, line + n, 1) == 1 && line[n] != '\n') n++;
        line[n] = 0;
        (void)!write(p[1], line, n); (void)!write(p[1], "\n", 1);
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
        for (int i = 0; i < 64; i++) {             /* before the answer: listen(8), 9 pending fill it; never accepted */
            int k = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            if (k < 0 || (connect(k, (struct sockaddr *)&a, sizeof(a)) < 0 && errno == EAGAIN)) break;
        }
        if (s >= 0) { (void)!write(s, "standby\n", 8); close(s); }
        for (;;) pause();
    }
    close(p[1]); close(fd);
    *rd = p[0];
    return c;
}
/* R2 PH-55 (coordinator 2026-12-08, mixed versions): an instance of the previous protocol - qdev-host before R2 answers
 * "panel take notify" with its usage line - in front of a real instance: every other line goes to the real instance's
 * control socket and its reply comes back.  A child process (killed by the caller).  R4 PH-63l..n: legacy - its
 * legacy "panel take": 0 forwarded (as every other line), 1 read and never answered (the connection kept open: the
 * proxy answers nothing more), 2 answered "err busy: a panel release is under way" (no take began); proxy_cnt (shared)
 * counts the notify requests [0] and the legacy takes [1] it read */
static int *proxy_cnt;
static pid_t old_proxy2(const char *path, const char *real, int legacy)
{
    int fd = deaf_listener(path);
    fflush(NULL);
    pid_t c = fork();
    if (c < 0) { perror("fork"); exit(2); }
    if (c == 0) {
        for (;;) {
            int s = accept(fd, NULL, NULL);
            if (s < 0) _exit(0);
            char line[128], rep[PANEL_REPLY_MAX];
            size_t n = 0;
            while (n + 1 < sizeof(line) && read(s, line + n, 1) == 1 && line[n] != '\n') n++;
            line[n] = 0;
            const bool take = !strcmp(line, "panel take");
            if (proxy_cnt && (take || !strcmp(line, "panel take notify")))
                __atomic_add_fetch(&proxy_cnt[take ? 1 : 0], 1, __ATOMIC_SEQ_CST);
            if (take && legacy == 1) for (;;) pause();   /* sent, never answered */
            if (take && legacy == 2) dprintf(s, "err busy: a panel release is under way\n");
            else if (!strcmp(line, "panel take notify"))
                dprintf(s, "err usage: panel take | panel release | panel status | panel lease CONNECTOR\n");
            else if (panel_request(real, line, rep, sizeof(rep), 10000) == 0)
                dprintf(s, "%s\n", rep);
            close(s);
        }
    }
    close(fd);
    return c;
}
static pid_t old_proxy(const char *path, const char *real) { return old_proxy2(path, real, 0); }
/* the device units' ExecStopPost (pve/qdev-host-device@.service) as systemd would run it for instance inst: the "-"
 * prefix dropped, the bare qdev-panelctl replaced by the built one, %i by inst; -1 when the template has no such line */
static int unit_stop_post(const char *tmplpath, const char *inst, char *out, size_t n, double *ms)
{
    char line[512], a[3][64] = { "", "", "" };
    FILE *f = fopen(tmplpath, "r");
    if (!f) return -1;
    bool found = false;
    while (!found && fgets(line, sizeof(line), f))
        found = !strncmp(line, "ExecStopPost=", 13);
    fclose(f);
    if (!found) return -1;
    char *s = line + 13, *save = NULL;
    if (*s == '-') s++;
    char *cmd = strtok_r(s, " \t\n", &save);
    if (!cmd || strcmp(strrchr(cmd, '/') ? strrchr(cmd, '/') + 1 : cmd, "qdev-panelctl")) return -1;
    for (int i = 0; i < 3; i++) {
        char *t = strtok_r(NULL, " \t\n", &save);
        if (!t) break;
        snprintf(a[i], sizeof(a[i]), "%s", strcmp(t, "%i") ? t : inst);
    }
    return panelctl_run3(out, n, ms, a[0], a[1][0] ? a[1] : NULL, a[2][0] ? a[2] : NULL);
}
static int log_count(const char *path, const char *needle)
{
    static char buf[65536];
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    int c = 0;
    for (const char *s = buf; (s = strstr(s, needle)); s += strlen(needle)) c++;
    return c;
}
static bool wait_owner(const char *want, int ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(10000)) if (!strcmp(owner(), want)) return true;
    return false;
}

/* take-present R8 (PH-60..62): a stand-in for another VM's panel instance at path, a child process (killed by the
 * caller).  Its answer to "panel status" is `first` until it has accepted after_conns connections or after_ms passed
 * (0: never), then `later`; written exactly (the script's own newlines; NULL: nothing).  A connection whose answer has
 * no final line (none, or only an interim "waiting: " line) is held 1.5 s, as an instance whose status waits; each
 * connection runs in its own process, so a held one never delays the next.  "panel release": "ok released". */
static pid_t script_peer(const char *path, const char *first, const char *later, int after_conns, int after_ms)
{
    int fd = deaf_listener(path);
    fflush(NULL);
    pid_t c = fork();
    if (c < 0) { perror("fork"); exit(2); }
    if (c == 0) {
        signal(SIGCHLD, SIG_IGN);                  /* the connections' processes are not waited for */
        const double t0 = now_ms();
        for (int n = 0;; n++) {
            int s = accept(fd, NULL, NULL);
            if (s < 0) _exit(0);
            const bool switched = (after_conns && n >= after_conns) || (after_ms && now_ms() - t0 >= after_ms);
            if (fork() == 0) {
                char line[128];
                size_t k = 0;
                while (k + 1 < sizeof(line) && read(s, line + k, 1) == 1 && line[k] != '\n') k++;
                line[k] = 0;
                const char *a = !strcmp(line, "panel status") ? (switched ? later : first)
                              : !strcmp(line, "panel release") ? "ok released\n" : "err usage: (test peer)\n";
                if (a) (void)!write(s, a, strlen(a));
                if (!a || !strncmp(a, "waiting: ", 9)) usleep(1500 * 1000);
                close(s);
                _exit(0);
            }
            close(s);
        }
    }
    close(fd);
    return c;
}
static void reap(pid_t p, bool killed_model)
{
    int st;
    waitpid(p, &st, 0);
    if (killed_model) {                            /* the kernel releases a closed file's master and its frame buffers */
        if (M->holder == p) M->holder = -1;
        if (M->scan == p) M->scan = -1;
    }
}
/* ------------------------------------------------------------------ R9 (PH-64): order in the model's event log */
/* the first event (op, id) at or after from; -1 none */
static int ev_first(int from, char op, int id)
{
    for (int i = from; i < M->nev; i++) if (M->ev[i].op == op && M->ev[i].id == id) return i;
    return -1;
}
static bool wait_ev(char op, int id, int ms)
{
    for (double t0 = now_ms(); now_ms() - t0 < ms; usleep(2000)) if (ev_first(0, op, id) >= 0) return true;
    return false;
}
/* whether path shows any of needles (NULL-ended) within wait_ms */
static bool log_has_any(const char *path, const char *const *needles, int wait_ms)
{
    for (double t0 = now_ms();; usleep(20000)) {
        for (int i = 0; needles[i]; i++) if (log_has(path, needles[i], 0)) return true;
        if (now_ms() - t0 >= wait_ms) return false;
    }
}
/* the bounded drain: until the event log has not grown for quiet_ms (at most bound_ms); whether it went quiet */
static bool ev_drain(int quiet_ms, int bound_ms)
{
    int n = M->nev;
    double t0 = now_ms(), since = t0;
    while (now_ms() - t0 < bound_ms) {
        usleep(20000);
        if (M->nev != n) { n = M->nev; since = now_ms(); }
        else if (now_ms() - since >= quiet_ms) return true;
    }
    return false;
}
/* qdev-panelctl A1 A2 run by another process (as a unit's ExecStopPost), its exit, wall time and output later */
static areq_t async_panelctl(const char *a1, const char *a2)
{
    int p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c == 0) {
        close(p[0]);
        char o[1024];
        double ms = 0;
        int rc = panelctl_run3(o, sizeof(o), &ms, a1, a2, NULL);
        dprintf(p[1], "%d %.0f %s", rc, ms, o);
        _exit(0);
    }
    close(p[1]);
    return (areq_t){ c, p[0] };
}
static int async_panelctl_result(areq_t a, char *out, size_t n, double *ms)
{
    char buf[1100] = "";
    size_t got = 0;
    for (ssize_t r; got + 1 < sizeof(buf) && (r = read(a.fd, buf + got, sizeof(buf) - 1 - got)) > 0;) got += (size_t)r;
    buf[got] = 0;
    close(a.fd);
    waitpid(a.pid, NULL, 0);
    int rc = -1, off = 0;
    *ms = -1;
    if (sscanf(buf, "%d %lf %n", &rc, ms, &off) < 2) { rc = -1; off = 0; }
    snprintf(out, n, "%s", buf + off);
    return rc;
}
/* the instance's events from `from` as text ("S201 D201 ..."), for the reports */
static const char *ev_text(int from, char *buf, size_t n)
{
    size_t at = 0;
    buf[0] = 0;
    for (int i = from; i < M->nev && at + 16 < n; i++)
        at += (size_t)snprintf(buf + at, n - at, "%s%d:%c%d", at ? " " : "", i, M->ev[i].op ? M->ev[i].op : '?',
                               M->ev[i].id);
    return buf;
}

/* the number of id's latest frame (control "frame"), 0: no answer, or not the plugin's picture yet (test-v2's 128x128;
 * before it a fixture surface of another size) */
static unsigned long long plugin_frame(const char *id)
{
    char r[PANEL_REPLY_MAX] = "";
    return request_within(id, "frame", r, sizeof(r), 3000) && strstr(r, " 128x128 ") ? frame_seq(r) : 0;
}
/* id's instance p without a mode, master kept: its "panel release" with DROP_MASTER refused (reply in rel).  A frame
 * fetched while the release runs is owed to the sink, which rightly lights the mode again after the refusal.  So the
 * plugin's first picture is awaited (a change of size, owed as a mode set), and the guest (test-v2, 30 frames/s, BAR0
 * 0x2c) pauses for the release.  A frame that was still on its way is told by its number, not by time: the release is
 * asked again until the "frame" before it and the one after it are the same.  The later one is answered after kx_done,
 * where owed frames go to the sink, and a release waits for such a mode set under way. */
static void refused_release(const char *id, pid_t p, char *rel, size_t n)
{
    char log[400];
    snprintf(log, sizeof(log), "%s/%s-pause.log", dir, id);
    for (double t0 = now_ms(); now_ms() - t0 < 10000 && !plugin_frame(id); usleep(5000)) {}
    if (guest_write(id, "0x2c", 0, log)) printf("NOTE %s's guest did not pause (%s)\n", id, log);
    bool quiet = false;
    for (double t0 = now_ms(); now_ms() - t0 < 10000 && !quiet;) {
        const unsigned long long before = plugin_frame(id);
        M->refuse_drop = p; M->refuse_drop_errno = EACCES;
        request_within(id, "panel release", rel, n, 5000);
        M->refuse_drop = -1;
        quiet = before && plugin_frame(id) == before;
    }
    if (guest_write(id, "0x2c", 30, log)) printf("NOTE %s's guest did not go on (%s)\n", id, log);
}
/* D-PANEL-REOFFER R2 (PH-63d..h): id's instance p in the owner-origin state of PH-63 (master held and recorded, no
 * mode): its "panel release" with DROP_MASTER refused */
static bool owner_origin_state(const char *id, pid_t p)
{
    char rel[PANEL_REPLY_MAX] = "", want[PANEL_ID_MAX + 2];
    refused_release(id, p, rel, sizeof(rel));
    snprintf(want, sizeof(want), "%s\n", id);
    return !strncmp(rel, "err ", 4) && M->scan == -1 && M->holder == p && !strcmp(owner(), want);
}
/* a request line sent to a control socket without waiting for its reply: the connected socket, or -1 */
static int send_only(const char *path, const char *line)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    char l[128];
    int k = snprintf(l, sizeof(l), "%s\n", line);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || write(fd, l, (size_t)k) != k) { close(fd); return -1; }
    return fd;
}
/* its one reply line within ms; the socket is closed */
static bool read_reply(int fd, char *buf, size_t n, int ms)
{
    size_t got = 0;
    bool ok = false;
    for (double t0 = now_ms(); fd >= 0 && now_ms() - t0 < ms;) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 50) <= 0) continue;
        char c;
        if (read(fd, &c, 1) != 1) break;
        if (c == '\n') { ok = true; break; }
        if (got + 1 < n) buf[got++] = c;
    }
    buf[got] = 0;
    if (fd >= 0) close(fd);
    return ok;
}
/* the record's pid sidecar (panel-owner.h: "<id> <pid>"), "(none)" when there is none */
static const char *owner_pid_line(void)
{
    static char buf[64];
    char path[400];
    snprintf(path, sizeof(path), "%s.pid", owner_file);
    FILE *f = fopen(path, "r");
    if (!f) return "(none)";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) { fprintf(stderr, "usage: panel-handover-test QDEV-PANELCTL [VFU-TEST-CLIENT TEST-V2-PLUGIN]\n"); return 2; }
    snprintf(panelctl, sizeof(panelctl), "%s", argv[1]);
    if (argc >= 4) {                               /* PH-32..: VFU-TEST-CLIENT TEST-V2-PLUGIN */
        snprintf(vfu_client, sizeof(vfu_client), "%s", argv[2]);
        snprintf(vfu_plugin, sizeof(vfu_plugin), "%s", argv[3]);
    }
    snprintf(dir, sizeof(dir), "/tmp/panel-handover-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(owner_file, sizeof(owner_file), "%s/display-owner", dir);
    char tmpl[400];
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
    setenv("QDEV_PANEL_OWNER_FILE", owner_file, 1);
    setenv("QDEV_PANEL_SOCKETS", tmpl, 1);
    char ring_cmd[500];                            /* PANEL-FAILOVER-01: v-aux-seat's double; no <dir>/ring: no ring */
    snprintf(ring_cmd, sizeof(ring_cmd), "cat %s/ring 2>/dev/null", dir);
    setenv("QDEV_PANEL_RING_CMD", ring_cmd, 1);
    M = kpt_shared_init();
    thread_failure = mmap(NULL, sizeof(*thread_failure), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (thread_failure == MAP_FAILED) { perror("mmap thread failure"); return 2; }
    send_gate = mmap(NULL, sizeof(*send_gate), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (send_gate == MAP_FAILED) { perror("mmap send gate"); return 2; }
    proxy_cnt = mmap(NULL, 2 * sizeof(int), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (proxy_cnt == MAP_FAILED) { perror("mmap proxy counters"); return 2; }
    char r[PANEL_REPLY_MAX], out[1024];

    /* PH-01 */
    pid_t p102 = spawn("102", "gpu0r", 1, true);
    /* a --kms start takes the panel on its own thread: "frame" is answered meanwhile, the record names 102 once it is
     * done (here and at every start whose take a case builds on) */
    bool up = wait_answer("102", "gpu0r") && wait_owner("102\n", 8000);
    check(up && !strcmp(status("102"), "owner") && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102,
          "PH-01 first --kms start: status %s, display-owner '%s', master %d (102 is %d), scan %d", status("102"),
          owner(), M->holder, p102, M->scan);
    /* PH-02 */
    pid_t p102kb = spawn("102", "kb0", 0, false);
    bool up_kb = wait_answer("102", "kb0");
    request("102", "kb0", "panel status", r, sizeof(r));
    check(up_kb && !strncmp(r, "err", 3), "PH-02 a device without --kms answers panel status with an error: '%s'", r);
    /* PH-03 */
    pid_t p103 = spawn("103", "gpu0r", 2, true);
    up = wait_answer("103", "gpu0r");
    check(up && !strcmp(status("103"), "standby") && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 &&
          M->denied == 0, "PH-03 --kms-standby start: status %s, display-owner '%s', master with 102, denied %d",
          status("103"), owner(), M->denied);
    /* PH-04 */
    int ev0 = M->nev;
    double t0 = now_ms();
    int rc = panelctl_run(out, sizeof(out), "switch", "103");
    double dt = now_ms() - t0;
    int d102 = ev_find(ev0, 'D', p102), s103 = ev_find(ev0, 'S', p103);
    check(rc == 0 && !strcmp(owner(), "103\n") && !strcmp(status("103"), "owner") && !strcmp(status("102"), "standby"),
          "PH-04 switch 103: exit %d '%s', display-owner '%s', %.0f ms", rc, out, owner(), dt);
    check(d102 >= 0 && s103 > d102 && M->holder == p103 && M->scan == p103 && M->denied == 0,
          "PH-04 ordered: 102 dropped master (event %d) before 103 set it (event %d); 103 scans", d102, s103);
    /* PH-05 */
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    check(rc == 0 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && M->denied == 0,
          "PH-05 switch 102: exit %d '%s', display-owner '%s', 102 scans its kept frame", rc, out, owner());
    /* PH-06 */
    ev0 = M->nev;
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    check(rc == 0 && M->nev == ev0 && M->holder == p102, "PH-06 switch to the owner: exit %d '%s', no master event", rc,
          out);
    /* PH-07 */
    M->refuse_set = p103; M->refuse_set_errno = EACCES;
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    M->refuse_set = -1;
    check(rc == 1 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && !strcmp(status("103"), "standby"),
          "PH-07 take refused at SET_MASTER: exit %d '%s', the panel returned to 102 (display-owner '%s')", rc, out,
          owner());
    /* PH-08 */
    ev0 = M->nev;
    M->refuse_setcrtc = p103;
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    M->refuse_setcrtc = -1;
    check(rc == 1 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && ev_find(ev0, 'D', p103) >= 0,
          "PH-08 mode set refused after SET_MASTER: exit %d '%s'; 103 dropped master, the panel returned to 102", rc, out);
    /* PH-09 */
    ev0 = M->nev;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 1 && M->nev == ev0 && M->holder == p102 && !strcmp(owner(), "102\n"),
          "PH-09 switch to a VM without a panel instance: exit %d '%s', nothing touched", rc, out);
    /* PH-10 */
    char r2[PANEL_REPLY_MAX], r3[PANEL_REPLY_MAX];
    request("103", "gpu0r", "panel release", r, sizeof(r));
    request("102", "gpu0r", "panel take", r2, sizeof(r2));
    request("102", "gpu0r", "panel sideways", r3, sizeof(r3));
    check(!strcmp(r, "ok released") && !strcmp(r2, "ok taken 96x64@60") && !strncmp(r3, "err", 3) &&
          M->holder == p102 && !strcmp(owner(), "102\n"), "PH-10 standby release '%s', owner take '%s', bad verb '%s'",
          r, r2, r3);
    /* PH-11 */
    pid_t p104 = spawn("104", "gpu0r", 2, false);  /* a guest with no surface (its display asleep) */
    up = wait_answer("104", "gpu0r");
    rc = panelctl_run(out, sizeof(out), "switch", "104");
    check(up && rc == 0 && !strcmp(owner(), "104\n") && M->holder == p104 && M->scan == p104,
          "PH-11 take while the guest shows no surface: exit %d '%s', the mode lit by 104", rc, out);
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    /* PH-12 */
    kill(p102, SIGKILL);
    reap(p102, true);
    check(!strcmp(owner(), "102\n") && M->holder == -1, "PH-12 fixture: owner 102 killed, display-owner stale '%s'", owner());
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    check(rc == 0 && !strcmp(owner(), "103\n") && M->holder == p103 && M->scan == p103,
          "PH-12 stale owner: switch 103 exit %d '%s', display-owner '%s'", rc, out, owner());
    /* PH-13 */
    ev0 = M->nev;
    pid_t p105 = spawn("105", "gpu0r", 1, true);
    up = wait_answer("105", "gpu0r") && wait_owner("105\n", 8000);
    int d103 = ev_find(ev0, 'D', p103), s105 = ev_find(ev0, 'S', p105);
    check(up && !strcmp(owner(), "105\n") && M->holder == p105 && M->scan == p105 && !strcmp(status("103"), "standby") &&
          d103 >= 0 && s105 > d103, "PH-13 a second --kms start: 103 released (event %d) before 105 took (event %d); "
          "display-owner '%s'", d103, s105, owner());
    /* PH-14 */
    kill(p103, SIGTERM);
    reap(p103, false);
    check(!strcmp(owner(), "105\n") && M->holder == p105, "PH-14 clean exit of a standby instance: display-owner '%s'",
          owner());
    kill(p105, SIGTERM);
    reap(p105, false);
    check(!strcmp(owner(), "none\n") && M->holder == -1 && ev_find(0, 'D', p105) >= 0 && tmp_files() == 0,
          "PH-14 clean exit of the owner: display-owner '%s', master released, no temporary file left", owner());

    /* PH-15 (R2, audit finding 2): an overlapping start.  106 starts with --kms, takes the panel and publishes, but its
     * main loop is then busy for 1.5 s (it answers nothing); 107 starts with --kms in that window.  107 must not take
     * 106 for a stale record: 106 is alive.  107 takes last and ends with the panel. */
    stall_ms = 1500;
    pid_t p106 = spawn("106", "gpu0r", 1, true);
    stall_ms = 0;
    bool rec106 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 5000 && !(rec106 = !strcmp(owner(), "106\n")); usleep(5000)) {}
    ev0 = M->nev;
    t0 = now_ms();
    pid_t p107 = spawn("107", "gpu0r", 1, true);
    bool rec107 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !(rec107 = !strcmp(owner(), "107\n")); usleep(20000)) {}
    dt = now_ms() - t0;
    wait_answer("107", "gpu0r");
    int d106 = ev_find(ev0, 'D', p106), s107 = ev_find(ev0, 'S', p107), refused107 = ev_find(ev0, 's', p107);
    check(rec106 && rec107 && M->holder == p107 && M->scan == p107 && !strcmp(status("106"), "standby") &&
          !strcmp(status("107"), "owner") && d106 >= 0 && s107 > d106, "PH-15 overlapping start: 107 started while 106 "
          "held the panel but did not answer yet; 106 released (event %d) before 107 took (event %d) after %.0f ms; "
          "display-owner '%s'", d106, s107, dt, owner());
    check(rec107 && refused107 < 0, "PH-15 the live owner was waited for, not taken as stale: no refused SET_MASTER by "
          "107 (event %d)", refused107);

    /* PH-16 / PH-17 (R2, audit finding 3): the record cannot be written (its path is a directory) */
    char saved[320];
    snprintf(saved, sizeof(saved), "%s.saved", owner_file);
    rename(owner_file, saved);
    mkdir(owner_file, 0750);
    request("107", "gpu0r", "panel release", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "display-owner") && !strcmp(status("107"), "standby") && M->holder == -1,
          "PH-17 release whose record clear fails: '%s'; 107 %s, master free", r, status("107"));
    request("106", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "display-owner") && !strcmp(status("106"), "standby") && M->holder == -1,
          "PH-16 take whose record write fails: '%s'; 106 released the panel again (%s, master %d)", r, status("106"),
          M->holder);
    rmdir(owner_file);
    rc = panelctl_run(out, sizeof(out), "switch", "107");
    check(rc == 0 && !strcmp(owner(), "107\n") && M->holder == p107 && M->scan == p107, "PH-17 recoverable: once the "
          "record can be written, switch 107 exit %d '%s', display-owner '%s'", rc, out, owner());

    /* PH-18 (R2, audit finding 6): a take whose mode set is refused, and whose release again is refused at DROP_MASTER:
     * the reply says the panel is still held */
    request("107", "gpu0r", "panel release", r, sizeof(r));
    M->refuse_setcrtc = p106;
    M->refuse_drop = p106; M->refuse_drop_errno = EACCES;
    request("106", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "still held") && !strcmp(status("106"), "owner") && M->holder == p106,
          "PH-18 mode set refused, then DROP_MASTER refused: '%s'; 106 %s (master %d)", r, status("106"), M->holder);
    M->refuse_setcrtc = -1; M->refuse_drop = -1;
    request("106", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "107");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p107 && !strcmp(owner(), "107\n"), "PH-18 then: 106 "
          "releases '%s', switch 107 exit %d '%s'", r2, rc, out);

    /* PH-19 (R2, audit finding 2): a --kms start refused with EBUSY by a holder that has no record yet (here a foreign
     * master that lets go after 0.8 s) tries again within its bound and takes the panel */
    request("107", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    M->holder = 99999;
    pid_t p108 = spawn("108", "gpu0r", 1, true);
    usleep(800 * 1000);
    if (M->holder == 99999) M->holder = -1;
    bool rec108 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !(rec108 = !strcmp(owner(), "108\n")); usleep(20000)) {}
    int refused108 = ev_find(ev0, 's', p108), s108 = ev_find(ev0, 'S', p108);
    check(rec108 && M->holder == p108 && M->scan == p108 && refused108 >= 0 && s108 > refused108, "PH-19 a start refused "
          "with EBUSY (event %d) tries again and takes the panel (event %d); display-owner '%s'", refused108, s108,
          owner());

    /* PH-21 (R3, audit R2 finding 1; the owner's rule, v-aux request item 3: "the one that took it last owns it"):
     * overlapping starts are ordered by readiness, not by launch.  109 starts first but is slow before its main loop
     * (1.2 s, as plugin setup); 110 starts 0.1 s later and is ready first: it takes the panel, then 109 becomes ready,
     * asks 110 to release and takes it - the last to take wins.  109's guest shows no surface: its start lights the
     * mode black, as "panel take" does. */
    request("108", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 1200;
    pid_t p109 = spawn("109", "gpu0r", 1, false);
    init_ms = 0;
    usleep(100 * 1000);
    pid_t p110 = spawn("110", "gpu0r", 1, true);
    bool rec110 = false, rec109 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !rec109; usleep(5000)) {
        const char *o = owner();
        if (!strcmp(o, "110\n")) rec110 = true;
        if (!strcmp(o, "109\n")) rec109 = true;
    }
    wait_answer("109", "gpu0r");
    int s110 = ev_find(ev0, 'S', p110), d110 = ev_find(ev0, 'D', p110), s109 = ev_find(ev0, 'S', p109);
    check(rec110 && rec109 && M->holder == p109 && s110 >= 0 && d110 > s110 && s109 > d110 &&
          !strcmp(status("110"), "standby"), "PH-21 readiness order: 110 (started 0.1 s after 109, ready first) took "
          "(event %d) and released (event %d) before 109 took (event %d): the last to take wins; display-owner '%s'",
          s110, d110, s109, owner());
    check(rec109 && M->holder == p109 && M->scan == p109, "PH-21 109's start with no surface lit the mode (black), as "
          "\"panel take\" does (the CRTC scans %d's frame buffer)", M->scan);

    /* PH-22 (R3, audit R2 finding 2): a --kms start whose mode set is refused while its guest shows a frame goes the way
     * of "panel take" and of a failed switch: released again, and the panel handed back to the owner that released it
     * (109), which presents again and records itself */
    ev0 = M->nev;
    init_ms = 600;
    pid_t p111 = spawn("111", "gpu0r", 1, true);
    init_ms = 0;
    M->refuse_setcrtc = p111;
    bool back109 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !back109; usleep(20000)) {
        int dd = ev_find(ev0, 'D', p111);
        back109 = dd >= 0 && ev_find(ev0, 'S', p109) > dd;
    }
    wait_answer("111", "gpu0r");
    int d109 = ev_find(ev0, 'D', p109), s111 = ev_find(ev0, 'S', p111), d111 = ev_find(ev0, 'D', p111);
    s109 = ev_find(ev0, 'S', p109);
    check(back109 && d109 >= 0 && s111 > d109 && d111 > s111 && s109 > d111 && M->holder == p109 && M->scan == p109 &&
          !strcmp(owner(), "109\n") && !strcmp(status("111"), "standby"), "PH-22 start with the mode set refused: 109 "
          "released (event %d), 111 took (event %d), released again (event %d), 109 took back (event %d) and shows its "
          "frame; display-owner '%s', 111 %s", d109, s111, d111, s109, owner(), status("111"));
    M->refuse_setcrtc = -1;

    /* PH-23 (R3, audit R2 finding 4): "panel take" whose mode set is refused and whose release again is refused at the
     * CRTC off: the reply names the operation that failed (crtc-off), not a master drop that was never tried */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    M->refuse_setcrtc = p111; M->refuse_crtc_off = p111;
    request("111", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "crtc-off") && !strstr(r, "drop-master") && !strstr(r, "drmDropMaster") &&
          M->holder == p111 && !strcmp(status("111"), "owner"), "PH-23 mode set refused, then the CRTC off refused: '%s'; "
          "111 %s (master %d)", r, status("111"), M->holder);
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    request("111", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-23 then: 111 "
          "releases '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-24 (R3, audit R2 finding 3): "panel release" whose cursor plane clear is refused fails ("err cursor-clear"):
     * the instance keeps master, its output and its record; released once a clear is acknowledged */
    with_cursor = true;
    pid_t p112 = spawn("112", "gpu0r", 1, true);
    with_cursor = false;
    bool rec112 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !(rec112 = !strcmp(owner(), "112\n")); usleep(20000)) {}
    wait_answer("112", "gpu0r");
    M->refuse_cursor_clear = p112;
    request("112", "gpu0r", "panel release", r, sizeof(r));
    check(rec112 && !strncmp(r, "err cursor-clear", 16) && M->holder == p112 && M->scan == p112 &&
          !strcmp(status("112"), "owner") && !strcmp(owner(), "112\n"), "PH-24 release with the cursor clear refused: "
          "'%s'; 112 %s (master %d, scanned %d), display-owner '%s'", r, status("112"), M->holder, M->scan, owner());
    M->refuse_cursor_clear = -1;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n") && !strcmp(status("112"), "standby"), "PH-24 then: "
          "switch 109 exit %d '%s'", rc, out);

    /* PH-25 (R4, audit HOLD 20261206T105349Z finding 1): a release that happened but was not acknowledged.  113 starts
     * with --kms while 109 holds the panel; the record's lock is held elsewhere, so 109 releases (drops master) and
     * then answers "err display-owner ..." (its record clear timed out).  113's take then fails (its mode set refused):
     * the panel is handed back to 109 anyway ("panel take" within the start's budget), as a failed switch does after a
     * refused or lost release */
    char log113[320], log114[320];
    snprintf(log113, sizeof(log113), "%s/113.log", dir);
    snprintf(log114, sizeof(log114), "%s/114.log", dir);
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log113);
    pid_t p113 = spawn("113", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = p113;
    char lockf[320];
    snprintf(lockf, sizeof(lockf), "%s.lock", owner_file);
    int lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    bool locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    int d113 = -1;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && d113 < 0; usleep(5000)) {
        int ss = ev_find(ev0, 'S', p113);
        d113 = ss >= 0 ? ev_find(ss, 'D', p113) : -1;
    }
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }  /* 113's take has failed: the record can be written again */
    bool back = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !back; usleep(20000))
        back = d113 >= 0 && ev_find(d113, 'S', p109) > d113;
    wait_answer("113", "gpu0r");
    M->refuse_setcrtc = -1;
    d109 = ev_find(ev0, 'D', p109);
    int s113 = ev_find(ev0, 'S', p113);
    s109 = ev_find(ev0, 'S', p109);
    bool err_reply = log_has(log113, "the panel's owner 109", 2000) && log_has(log113, "panel release: err display-owner", 0);
    check(locked && err_reply && d109 >= 0 && s113 > d109 && d113 > s113,
          "PH-25 fixture: 109 released (event %d) but answered an error (its record clear timed out: %s); 113 took "
          "(event %d) and, its mode set refused, released again (event %d)", d109, err_reply ? "in 113's log" : "not seen",
          s113, d113);
    check(back && s109 > d113 && M->holder == p109 && M->scan == p109 && !strcmp(owner(), "109\n") &&
          !strcmp(status("113"), "standby") && log_has(log113, "the panel back to 109", 2000),
          "PH-25 the hand-back is requested after an unacknowledged release: 109 took back (event %d) and shows its "
          "frame; display-owner '%s', 113 %s", s109, owner(), status("113"));

    /* PH-26 (R4, audit HOLD 20261206T105349Z finding 2): a start whose present is refused and whose compensating
     * release is refused too (the CRTC off) still holds the panel: the record names it, its log says held (degraded),
     * not standby; a later switch recovers */
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log114);
    pid_t p114 = spawn("114", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = p114; M->refuse_crtc_off = p114;
    bool rec114 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !(rec114 = !strcmp(owner(), "114\n")); usleep(20000)) {}
    wait_answer("114", "gpu0r");
    bool held_log = log_has(log114, "panel held (degraded: crtc-off", 3000);
    bool standby_log = log_has(log114, "; standby (", 0);
    check(rec114 && M->holder == p114 && !strcmp(status("114"), "owner") && !strcmp(status("109"), "standby") &&
          ev_find(ev0, 'D', p109) >= 0 && ev_find(ev0, 'S', p114) > ev_find(ev0, 'D', p109),
          "PH-26 start with the present refused and the compensating release refused (CRTC off): 114 holds the panel "
          "(master %d, 114 is %d) and the record names it: display-owner '%s', 114 %s", M->holder, p114, owner(),
          status("114"));
    check(held_log && !standby_log, "PH-26 114's log says held (degraded: crtc-off) (%s), not standby (%s)",
          held_log ? "yes" : "no", standby_log ? "said" : "not said");
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && M->scan == p109 && !strcmp(owner(), "109\n") &&
          !strcmp(status("114"), "standby"), "PH-26 then: recoverable, switch 109 exit %d '%s'", rc, out);

    /* PH-27 (R4, finding 2's other path): a take whose record write fails and whose compensating release is refused
     * (DROP_MASTER) still holds the panel: the reply says held and why the record cannot name it (its path is a
     * directory); a release once the record can be written recovers it.  Independent of PH-26's outcome: 114 and 109
     * release first (a no-op on a standby instance) */
    request("114", "gpu0r", "panel release", r, sizeof(r));
    request("109", "gpu0r", "panel release", r, sizeof(r));
    rename(owner_file, saved);
    mkdir(owner_file, 0750);
    M->refuse_drop = p113; M->refuse_drop_errno = EACCES;
    request("113", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err display-owner", 17) && strstr(r, "drop-master") &&
          strstr(r, "held by this instance, display-owner") && M->holder == p113 && !strcmp(status("113"), "owner"),
          "PH-27 record write failed, then DROP_MASTER refused: '%s'; 113 %s (master %d)", r, status("113"), M->holder);
    M->refuse_drop = -1;
    rmdir(owner_file);
    request("113", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-27 then: 113 "
          "releases '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-28 (R5, audit HOLD 20261206T113914Z finding 1): the record-lock waits of a start are bounded by the start's
     * absolute deadline, taken right before each wait.  Local work inside the take (a mode set that takes 5.3 s, past
     * the start's 5 s) uses up the budget while the record's lock is held elsewhere: the start's lock wait must not
     * add to it (one try, no wait).  a: the held path (mode set refused, then the CRTC off refused: panel_held);
     * b: the normal publication (mode set accepted, the record's write).  Measured: from the start's SET_MASTER to the
     * instance answering again (its main loop runs the start).  The test holds no lock during the recoveries. */
    const int slow = 5300;
    char log115[320], log116[320], lognoid[320], path115[400], path116[400];
    snprintf(log115, sizeof(log115), "%s/115.log", dir);
    snprintf(log116, sizeof(log116), "%s/116.log", dir);
    snprintf(lognoid, sizeof(lognoid), "%s/noid.log", dir);
    snprintf(path115, sizeof(path115), "%s/115-gpu0r/control.sock", dir);
    snprintf(path116, sizeof(path116), "%s/116-gpu0r/control.sock", dir);
    /* a */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log115);
    pid_t p115 = spawn("115", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->slow_setcrtc = p115; M->slow_setcrtc_ms = slow; M->refuse_setcrtc = p115; M->refuse_crtc_off = p115;
    lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    /* L118 D-KMS-OWNER-FRAME-IOCTLS-RESIDUAL part 1: the start's present (the slow mode set) runs on its thread, so
     * the instance answers meanwhile (tq); the start's outcome - its log line - is what is timed (ta) */
    double ts = -1, ta = -1, tq = -1;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && ts < 0; usleep(2000)) if (ev_find(ev0, 'S', p115) >= 0) ts = now_ms();
    char rq[PANEL_REPLY_MAX] = "";
    if (ts >= 0 && panel_request(path115, "panel status", rq, sizeof(rq), 1000) == 0) tq = now_ms() - ts;
    for (double t1 = now_ms(); ts >= 0 && now_ms() - t1 < slow + 3000 && ta < 0; usleep(2000))
        if (log_has(log115, "panel held (degraded: crtc-off", 0)) ta = now_ms() - ts;
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }
    M->slow_setcrtc = -1; M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    if (panel_request(path115, "panel status", r, sizeof(r), 2000) != 0) snprintf(r, sizeof(r), "(no answer)");
    check(locked && ts >= 0 && tq >= 0 && tq <= 250 && !strcmp(rq, "standby") && ta >= slow - 100 && ta < slow + 1500 &&
          !strcmp(r, "owner") && log_has(log115, "Connection timed out", 0),
          "PH-28a held path: the start ended %.0f ms after its SET_MASTER (the mode set alone %d ms, past the 5000 ms "
          "start; a lock wait from a stale snapshot would add up to its budget), answering meanwhile ('%s' in %.0f ms); "
          "status '%s', held, the record's lock not waited for (timed out)", ta, slow, rq, tq, r);
    request("115", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"),
          "PH-28a then: 115 releases '%s', switch 109 exit %d '%s'", r2, rc, out);
    /* b */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log116);
    pid_t p116 = spawn("116", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->slow_setcrtc = p116; M->slow_setcrtc_ms = slow;
    lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    ts = ta = tq = -1;
    rq[0] = 0;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && ts < 0; usleep(2000)) if (ev_find(ev0, 'S', p116) >= 0) ts = now_ms();
    if (ts >= 0 && panel_request(path116, "panel status", rq, sizeof(rq), 1000) == 0) tq = now_ms() - ts;
    for (double t1 = now_ms(); ts >= 0 && now_ms() - t1 < slow + 3000 && ta < 0; usleep(2000))
        if (log_has(log116, "Connection timed out; the panel is released again", 0)) ta = now_ms() - ts;
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }
    M->slow_setcrtc = -1;
    if (panel_request(path116, "panel status", r, sizeof(r), 2000) != 0) snprintf(r, sizeof(r), "(no answer)");
    int d116 = ev_find(ev0, 'D', p116);
    check(locked && ts >= 0 && tq >= 0 && tq <= 250 && !strcmp(rq, "standby") && ta >= slow - 100 && ta < slow + 1500 &&
          !strcmp(r, "standby") && d116 >= 0,
          "PH-28b normal publication: the start ended %.0f ms after its SET_MASTER (the mode set alone %d ms), answering "
          "meanwhile ('%s' in %.0f ms); the record's lock not waited for past the start's deadline, the panel released "
          "again (event %d), status '%s'", ta, slow, rq, tq, d116, r);
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-28b then: switch 109 exit %d '%s'", rc, out);

    /* PH-29 (R5, audit HOLD 20261206T113914Z finding 2): an instance with no panel id (no --panel-id, a control path
     * and VM name without a VMID) whose start is held after a refused compensating release: its log says held and
     * unrecorded (no panel id), and recovery by "panel release" on its own control socket - not that the record names
     * it, nor that a switch recovers it (a switch cannot find an unrecorded holder) */
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", lognoid);
    pid_t pnoid = spawn("noid", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = pnoid; M->refuse_crtc_off = pnoid;
    bool heldnoid = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !heldnoid; usleep(20000)) heldnoid = M->holder == pnoid;
    wait_answer("noid", "gpu0r");
    bool unrec = log_has(lognoid, "unrecorded (no panel id)", 3000);
    bool names = log_has(lognoid, "display-owner names", 0), sw = log_has(lognoid, "qdev-panelctl switch", 0);
    bool own = log_has(lognoid, "\"panel release\" on this instance's control socket", 0);
    check(heldnoid && !strcmp(status("noid"), "owner") && !strcmp(owner(), "none\n") && unrec && own && !names && !sw,
          "PH-29 no panel id, held: master %d (noid is %d), display-owner '%s'; log: unrecorded %s, own-socket recovery "
          "%s, 'display-owner names' %s, 'qdev-panelctl switch' %s", M->holder, pnoid, owner(), unrec ? "yes" : "no",
          own ? "yes" : "no", names ? "said" : "not said", sw ? "said" : "not said");
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    request("noid", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-29 then: "
          "\"panel release\" on its socket '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-30 (L118 U5 PANEL-LEASE-01): "panel lease CONNECTOR" on the owner's control socket answers with the lease and
     * the lessee's DRM fd (SCM_RIGHTS), received by panel_request_fd; a standby instance and the panel's own connector
     * are refused, with no fd */
    char lpath[400], path[400];
    int lfd = -1, nfd = -1, ofd = -1;
    snprintf(lpath, sizeof(lpath), "%s/109-gpu0r/control.sock", dir);
    lev_reset();                                   /* the lease event log is read only from here on (no instance is busy) */
    int lr = panel_request_fd(lpath, "panel lease HDMI-A-1", r, sizeof(r), &lfd, 3000);
    struct stat lst;
    bool lfd_ok = lfd >= 0 && fstat(lfd, &lst) == 0;
    check(lr == 0 && !strncmp(r, "ok lease ", 9) && strstr(r, " connector HDMI-A-1 crtc 39") && lfd_ok && M->nlease >= 1 &&
          M->lease[M->nlease - 1].lessor == p109, "PH-30 owner 109: panel lease HDMI-A-1 -> '%s' (%d), lessee fd %d", r, lr,
          lfd);
    char nr[PANEL_REPLY_MAX], orr[PANEL_REPLY_MAX];
    snprintf(path, sizeof(path), "%s/noid-gpu0r/control.sock", dir);
    int nrr = panel_request_fd(path, "panel lease HDMI-A-1", nr, sizeof(nr), &nfd, 3000);
    int orc = panel_request_fd(lpath, "panel lease eDP-1", orr, sizeof(orr), &ofd, 3000);
    check(nrr == 0 && !strcmp(nr, "err not-master") && nfd < 0 && orc == 0 && !strcmp(orr, "err own-connector") && ofd < 0,
          "PH-30 standby noid: '%s' (fd %d); the panel's own connector: '%s' (fd %d)", nr, nfd, orr, ofd);
    /* PH-31: "panel release" with the lease out: the leased CRTC off, revoked, off again, then master dropped */
    M->lit[0] = 9000;
    int lv0 = M->nlev;
    request("109", "gpu0r", "panel release", r2, sizeof(r2));
    int lo1 = -1, lrv = -1, lo2 = -1, ld = -1;
    for (int i = lv0; i < M->nlev; i++) {
        if (M->lev[i].op == 'O' && M->lev[i].id == 39) { if (lo1 < 0) lo1 = i; else if (lrv >= 0 && lo2 < 0) lo2 = i; }
        if (M->lev[i].op == 'R' && lrv < 0 && lo1 >= 0) lrv = i;
        if (M->lev[i].op == 'D' && M->lev[i].id == (uint32_t)p109 && ld < 0) ld = i;
    }
    check(!strcmp(r2, "ok released") && lo1 >= 0 && lrv > lo1 && lo2 > lrv && ld > lo2 && M->lit[0] == 0 &&
          M->holder == -1, "PH-31 panel release with a lease out: '%s'; off %d, revoke %d, off %d, DROP_MASTER %d; leased "
          "output fb %u", r2, lo1, lrv, lo2, ld, M->lit[0]);
    if (lfd >= 0) close(lfd);
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109, "PH-31 then switch 109 again: exit %d '%s'", rc, out);

    check(M->denied == 0, "PH-all no master-only ioctl by a process without master (%d)", M->denied);
    /* PH-20 (R2, coordinator direction for finding 2): an instance holds the panel only once its control socket is
     * there to be asked for it (the start's take runs from the main loop, after setup_control) */
    int early = 0, early_at = -1;
    for (int i = 0; i < M->nev; i++) if (M->ev[i].op == 'x') { early++; if (early_at < 0) early_at = i; }
    check(M->nev < 128 && early == 0, "PH-20 every take of the run came after the taker's control socket existed: %d "
          "before it (first at event %d of %d)", early, early_at, M->nev);

    kill(pnoid, SIGTERM); reap(pnoid, false);
    kill(p116, SIGTERM); reap(p116, false);
    kill(p115, SIGTERM); reap(p115, false);
    kill(p114, SIGTERM); reap(p114, false);
    kill(p113, SIGTERM); reap(p113, false);
    kill(p112, SIGTERM); reap(p112, false);
    kill(p111, SIGTERM); reap(p111, false);
    kill(p110, SIGTERM); reap(p110, false);
    kill(p109, SIGTERM); reap(p109, false);
    kill(p108, SIGTERM); reap(p108, false);
    kill(p106, SIGTERM); reap(p106, false);
    kill(p107, SIGTERM); reap(p107, false);
    kill(p104, SIGTERM); reap(p104, false);
    kill(p102kb, SIGTERM); reap(p102kb, false);

    /* L124 PANEL-FAILOVER-01 (owner decision 2026-12-08, coordinator design + conditions): the panel of an owner that
     * goes away goes to (a) the immediate previous owner if it runs and is in the seat ring, else (b) the ring's next
     * guest, else (c) none.  The ring is v-aux-seat's "guests:" line; here its double prints <dir>/ring
     * (QDEV_PANEL_RING_CMD, set before every spawn; no file: no ring, as for PH-01..39). */
    {
        char ring[400], unit_tmpl[400], o2[1024];
        double ms;
        snprintf(ring, sizeof(ring), "%s/ring", dir);
        const char *ut = getenv("QDEV_TEST_UNIT_TEMPLATE");
        snprintf(unit_tmpl, sizeof(unit_tmpl), "%s", ut && *ut ? ut : "pve/qdev-host-device@.service");
        ev_reset();                                /* the model's event list (128) is this section's */
        log_to[0] = 0;

        /* PH-40/44 SIGTERM of the owner: the previous owner (142), not the ring's next (141), takes it */
        pid_t p140 = spawn("140", "gpu0r", 1, true);
        bool up40 = wait_answer("140", "gpu0r") && wait_owner("140\n", 8000);
        pid_t p141 = spawn("141", "gpu0r", 2, true);
        pid_t p142 = spawn("142", "gpu0r", 2, true);
        up40 = up40 && wait_answer("141", "gpu0r") && wait_answer("142", "gpu0r");
        int rc1 = panelctl_run(out, sizeof(out), "switch", "142");
        int rc2 = panelctl_run(out, sizeof(out), "switch", "140");
        put_text(ring, "active guest: 140\nmode: auto\ndisplay owner: 140 (display-owner)\nguests: 140 141 142 \n");
        int ev0 = M->nev;
        double t0 = now_ms();
        kill(p140, SIGTERM);
        int st140 = 0;
        bool exited = wait_exit(p140, 6000, &st140);
        double dt = now_ms() - t0;
        if (!exited) { kill(p140, SIGKILL); waitpid(p140, NULL, 0); }
        check(up40 && rc1 == 0 && rc2 == 0 && exited && dt < 5000 && wait_owner("142\n", 3000) && M->holder == p142 &&
              M->scan == p142 && ev_count(ev0, 'S', p142) == 1 && ev_count(ev0, 'S', p141) == 0 &&
              !strcmp(status("142"), "owner") && !strcmp(status("141"), "standby"),
              "PH-40 SIGTERM of the owner 140: the previous owner 142 takes the panel (display-owner '%s', master %d, 142 "
              "is %d, takes 142 %d 141 %d; exit after %.0f ms, exited %d)", owner(), M->holder, p142,
              ev_count(ev0, 'S', p142), ev_count(ev0, 'S', p141), dt, exited);
        /* PH-44 idempotent with the units' ExecStopPost: after the orderly hand-off it finds the record naming 142 */
        int rs = unit_stop_post(unit_tmpl, "140-gpu0r", o2, sizeof(o2), &ms);
        check(rs == PANEL_FAILOVER_SKIPPED && strstr(o2, "failover 140: skipped") && ms < 50 && !strcmp(owner(), "142\n") &&
              M->holder == p142, "PH-44 the unit's ExecStopPost (%s) after 140's orderly exit: exit %d '%s' in %.1f ms; "
              "display-owner '%s'", unit_tmpl, rs, o2, ms, owner());

        /* PH-41 a previous owner outside the ring (143, running) is passed over; the ring's next after 142 wraps: 141 */
        pid_t p143 = spawn("143", "gpu0r", 2, true);
        bool up41 = wait_answer("143", "gpu0r");
        rc1 = panelctl_run(out, sizeof(out), "switch", "143");
        rc2 = panelctl_run(out, sizeof(out), "switch", "142");
        put_text(ring, "guests: 141 142\n");
        ev0 = M->nev;
        kill(p142, SIGTERM);
        exited = wait_exit(p142, 6000, &st140);
        if (!exited) { kill(p142, SIGKILL); waitpid(p142, NULL, 0); }
        check(up41 && rc1 == 0 && rc2 == 0 && exited && wait_owner("141\n", 3000) && M->holder == p141 &&
              ev_count(ev0, 'S', p143) == 0 && !strcmp(status("143"), "standby"),
              "PH-41 the previous owner 143 is not in the ring: the ring's next after 142 (141) takes it (display-owner "
              "'%s', master %d, 141 is %d, takes by 143 %d)", owner(), M->holder, p141, ev_count(ev0, 'S', p143));

        /* PH-42 no ring (v-aux-seat answers without a guests line): none; 143 stays standby */
        put_text(ring, "active guest: 141\nmode: auto\n");
        ev0 = M->nev;
        t0 = now_ms();
        kill(p141, SIGTERM);
        exited = wait_exit(p141, 6000, &st140);
        dt = now_ms() - t0;
        if (!exited) { kill(p141, SIGKILL); waitpid(p141, NULL, 0); }
        check(exited && dt < 5000 && !strcmp(owner(), "none\n") && M->holder == -1 && ev_count(ev0, 'S', p143) == 0 &&
              !strcmp(status("143"), "standby"), "PH-42 no ring: display-owner '%s', master %d, 143 %s, exit after %.0f ms",
              owner(), M->holder, status("143"), dt);

        /* PH-43 the target's SET_MASTER latched: the owner's exit stays bounded; the take completes on its own */
        pid_t p144 = spawn("144", "gpu0r", 1, true);
        bool up43 = wait_answer("144", "gpu0r") && wait_owner("144\n", 3000);
        put_text(ring, "guests: 143 144\n");
        latch_arm(p143, KP_LATCH_SET_MASTER);
        t0 = now_ms();
        kill(p144, SIGTERM);
        exited = wait_exit(p144, 8000, &st140);
        dt = now_ms() - t0;
        bool entered = latch_wait_entered(100);
        if (!exited) { kill(p144, SIGKILL); waitpid(p144, NULL, 0); }
        latch_open();
        check(up43 && exited && dt < 5000 && entered && wait_owner("143\n", 3000) && M->holder == p143 &&
              !strcmp(status("143"), "owner"), "PH-43 SIGTERM of 144 while 143's take waits in SET_MASTER: exit after %.0f "
              "ms (bound 5000, latch entered %d); then display-owner '%s', master %d (143 is %d)", dt, entered, owner(),
              M->holder, p143);
        latch_arm(-1, KP_LATCH_NONE);

        /* PH-45 SIGKILL of the owner 143 (no host_exit): the unit's ExecStopPost hands the panel on.  143 has left
         * v-aux-seat's ring (its --kms process is gone); 142 (in the history and the ring) does not run; the next
         * after 143's place in the ascending ring: 145 */
        pid_t p145 = spawn("145", "gpu0r", 2, true);
        bool up45 = wait_answer("145", "gpu0r");
        put_text(ring, "guests: 142 145 146\n");
        ev0 = M->nev;
        kill(p143, SIGKILL);
        reap(p143, true);
        bool stale = !strcmp(owner(), "143\n");
        rs = unit_stop_post(unit_tmpl, "143-gpu0r", o2, sizeof(o2), &ms);
        check(up45 && stale && rs == PANEL_FAILOVER_HANDED && strstr(o2, "failover 143: ok 145 has the panel") &&
              ms < 5000 && !strcmp(owner(), "145\n") && M->holder == p145 && ev_count(ev0, 'S', p145) == 1,
              "PH-45 SIGKILL of 143, then the unit's ExecStopPost: exit %d '%s' in %.0f ms; display-owner '%s' (stale "
              "before: %d), master %d (145 is %d)", rs, o2, ms, owner(), stale, M->holder, p145);

        /* PH-46 every unit of a stopping VM runs the ExecStopPost at once: 6 concurrent "failover 145" after 145's
         * SIGKILL - exactly one take, one owner write; the others do nothing */
        char log146[400];
        snprintf(log146, sizeof(log146), "%s/146.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log146);
        pid_t p146 = spawn("146", "gpu0r", 2, true);
        log_to[0] = 0;
        bool up46 = wait_answer("146", "gpu0r");
        put_text(ring, "guests: 146\n");
        char hist0[PANEL_HISTORY_MAX][PANEL_ID_MAX];
        ev0 = M->nev;
        kill(p145, SIGKILL);
        reap(p145, true);
        pid_t vp[6];
        int vrc[6], handed = 0, skipped = 0;
        char vout[6][300];
        int vfd[6];
        fflush(NULL);
        for (int i = 0; i < 6; i++) {
            int p[2];
            if (pipe(p) < 0) { perror("pipe"); exit(2); }
            vp[i] = fork();
            if (vp[i] == 0) {
                dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
                execl(panelctl, panelctl, "failover", "145", (char *)NULL);
                _exit(127);
            }
            close(p[1]);
            vfd[i] = p[0];
        }
        t0 = now_ms();
        for (int i = 0; i < 6; i++) {
            ssize_t k = read(vfd[i], vout[i], sizeof(vout[i]) - 1);
            vout[i][k > 0 ? k : 0] = 0;
            close(vfd[i]);
            int st;
            waitpid(vp[i], &st, 0);
            vrc[i] = WIFEXITED(st) ? WEXITSTATUS(st) : 128;
            handed += vrc[i] == PANEL_FAILOVER_HANDED;
            skipped += vrc[i] == PANEL_FAILOVER_SKIPPED;
        }
        dt = now_ms() - t0;
        int nh = panel_owner_history(owner_file, hist0, PANEL_HISTORY_MAX);
        log_has(log146, "display-owner", 1000);    /* the log is written by a thread */
        int writes = log_count(log146, "display-owner ");
        check(up46 && handed == 1 && skipped == 5 && ev_count(ev0, 'S', p146) == 1 && !strcmp(owner(), "146\n") &&
              M->holder == p146 && dt < 5000 && writes == 1 && nh > 0 && !strcmp(hist0[0], "146"),
              "PH-46 6 concurrent failover 145: handed %d, skipped %d (exits %d %d %d %d %d %d), takes by 146 %d, owner "
              "writes by 146 %d, display-owner '%s', history first '%s', %.0f ms", handed, skipped, vrc[0], vrc[1], vrc[2],
              vrc[3], vrc[4], vrc[5], ev_count(ev0, 'S', p146), writes, owner(), nh > 0 ? hist0[0] : "-", dt);

        /* PH-47 the no-op path is one read of display-owner: under 50 ms, no socket, no ring command.  Every socket a
         * probe could reach is deaf (a connection shows as POLLIN) and the ring double sleeps 3 s first */
        char deaf_tmpl[400], dpath[400], ring_slow[500];
        int deaf[3];
        const char *dids[3] = { "145", "146", "147" };
        for (int i = 0; i < 3; i++) {
            snprintf(dpath, sizeof(dpath), "%s/deaf-%s/control.sock", dir, dids[i]);
            deaf[i] = deaf_listener(dpath);
        }
        snprintf(deaf_tmpl, sizeof(deaf_tmpl), "%s/deaf-%%v/control.sock", dir);
        snprintf(ring_slow, sizeof(ring_slow), "sleep 3; cat %s", ring);
        setenv("QDEV_PANEL_SOCKETS", deaf_tmpl, 1);
        setenv("QDEV_PANEL_RING_CMD", ring_slow, 1);
        double m1, m2, m3;
        char o1[300], o3[300];
        int r1 = panelctl_run3(o1, sizeof(o1), &m1, "failover", "147", NULL);              /* not the owner's VM */
        int r2 = panelctl_run3(o2, sizeof(o2), &m2, "failover", "--instance", "146-kb0"); /* the owner's VM, alive */
        int r3 = panelctl_run3(o3, sizeof(o3), &m3, "failover", "145", NULL);              /* handed off already */
        setenv("QDEV_PANEL_SOCKETS", tmpl, 1);
        snprintf(ring_slow, sizeof(ring_slow), "cat %s 2>/dev/null", ring);
        setenv("QDEV_PANEL_RING_CMD", ring_slow, 1);
        bool touched = deaf_touched(deaf[0]) || deaf_touched(deaf[1]) || deaf_touched(deaf[2]);
        check(r1 == PANEL_FAILOVER_SKIPPED && r2 == PANEL_FAILOVER_SKIPPED && r3 == PANEL_FAILOVER_SKIPPED && m1 < 50 &&
              m2 < 50 && m3 < 50 && !touched && !strcmp(owner(), "146\n") && M->holder == p146,
              "PH-47 no-op: failover 147 %d %.1f ms '%s'; --instance 146-kb0 %d %.1f ms '%s'; failover 145 %d %.1f ms "
              "'%s'; a deaf socket touched %d", r1, m1, o1, r2, m2, o2, r3, m3, o3, touched);
        for (int i = 0; i < 3; i++) close(deaf[i]);

        /* PH-48 the bound of the whole verb (< 5 s, TimeoutStopSec 10 s): a slow ring (1.5 s), a deaf candidate (147,
         * first in ring order), then 149 whose take waits in SET_MASTER: the verb ends within the budget naming its
         * outcome; 149's take completes on its own */
        pid_t p149 = spawn("149", "gpu0r", 2, true);
        bool up48 = wait_answer("149", "gpu0r");
        snprintf(dpath, sizeof(dpath), "%s/147-deaf/control.sock", dir);
        int deaf147 = deaf_listener(dpath);
        put_text(ring, "guests: 147 149\n");
        snprintf(ring_slow, sizeof(ring_slow), "sleep 1.5; cat %s", ring);
        setenv("QDEV_PANEL_RING_CMD", ring_slow, 1);
        kill(p146, SIGKILL);
        reap(p146, true);
        latch_arm(p149, KP_LATCH_SET_MASTER);
        int r48 = panelctl_run3(o2, sizeof(o2), &ms, "failover", "146", NULL);
        entered = latch_wait_entered(100);
        latch_open();
        snprintf(ring_slow, sizeof(ring_slow), "cat %s 2>/dev/null", ring);
        setenv("QDEV_PANEL_RING_CMD", ring_slow, 1);
        /* R2 (audit finding 3): 149 accepted the take and has not finished it: pending, not "handed" */
        check(up48 && r48 == PANEL_FAILOVER_PENDING && strstr(o2, "pending: 149 accepted the take") && ms < 5000 &&
              entered && deaf_touched(deaf147) && wait_owner("149\n", 3000) && M->holder == p149,
              "PH-48 bounded: exit %d '%s' after %.0f ms (bound 5000; latch entered %d, deaf 147 probed %d); then "
              "display-owner '%s', master %d (149 is %d)", r48, o2, ms, entered, deaf_touched(deaf147), owner(), M->holder,
              p149);
        latch_arm(-1, KP_LATCH_NONE);
        close(deaf147);
        put_text(ring, "");
        kill(p149, SIGTERM); reap(p149, false);

        /* R2 (audit HOLD 20261208T062222Z finding 3; coordinator 2026-12-08): the next candidate is asked only after a
         * proven terminal outcome of the first.
         * PH-52 a take not sent: 155 answers its status probe, then its listener's backlog is full (a connect waits):
         * the take is not sent within its accept bound; 156 takes the panel; exactly one take */
        ev_reset();
        pid_t p154 = spawn("154", "gpu0r", 1, true);
        bool up52 = wait_answer("154", "gpu0r") && wait_owner("154\n", 3000);
        pid_t p156 = spawn("156", "gpu0r", 2, true);
        up52 = up52 && wait_answer("156", "gpu0r");
        int prd = -1;
        snprintf(dpath, sizeof(dpath), "%s/155-peer/control.sock", dir);
        pid_t pp155 = fill_peer(dpath, &prd);
        put_text(ring, "guests: 155 156\n");
        ev0 = M->nev;
        kill(p154, SIGKILL);
        reap(p154, true);
        int r52 = panelctl_run3(o2, sizeof(o2), &ms, "failover", "154", NULL);
        char pl[128] = "";
        struct pollfd pfd = { .fd = prd, .events = POLLIN };
        if (poll(&pfd, 1, 0) > 0) { ssize_t k = read(prd, pl, sizeof(pl) - 1); pl[k > 0 ? k : 0] = 0; }
        check(up52 && r52 == PANEL_FAILOVER_HANDED && strstr(o2, "ok 156 has the panel") && strstr(o2, "155: not sent") &&
              !strcmp(pl, "panel status\n") && ms < 5000 && M->holder == p156 && ev_count(ev0, 'S', p156) == 1 &&
              wait_owner("156\n", 1000) && !strcmp(status("156"), "owner"),
              "PH-52 155's take not sent (its backlog full; it read '%.*s'): exit %d '%s' in %.0f ms; master %d (156 is %d, "
              "its takes %d), display-owner '%s'", (int)strcspn(pl, "\n"), pl, r52, o2, ms, M->holder, p156,
              ev_count(ev0, 'S', p156), owner());
        kill(pp155, SIGKILL); waitpid(pp155, NULL, 0); close(prd);

        /* PH-54 a take that failed clean: 157 accepted it, its mode set was refused, it dropped master again and wrote
         * no record ("err clean:"); only then is 158 asked, and takes it */
        char log157[400], hist54[PANEL_HISTORY_MAX][PANEL_ID_MAX];
        snprintf(log157, sizeof(log157), "%s/157.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log157);
        pid_t p157 = spawn("157", "gpu0r", 2, true);
        log_to[0] = 0;
        pid_t p158 = spawn("158", "gpu0r", 2, true);
        bool up54 = wait_answer("157", "gpu0r") && wait_answer("158", "gpu0r");
        put_text(ring, "guests: 157 158\n");
        M->refuse_setcrtc = p157;
        ev0 = M->nev;
        kill(p156, SIGKILL);
        reap(p156, true);
        int r54 = panelctl_run3(o2, sizeof(o2), &ms, "failover", "156", NULL);
        M->refuse_setcrtc = -1;
        int s157 = ev_find(ev0, 'S', p157), d157 = ev_find(ev0, 'D', p157), s158 = ev_find(ev0, 'S', p158);
        int nh54 = panel_owner_history(owner_file, hist54, PANEL_HISTORY_MAX);
        bool hist157 = false;
        for (int i = 0; i < nh54; i++) hist157 |= !strcmp(hist54[i], "157");
        check(up54 && r54 == PANEL_FAILOVER_HANDED && strstr(o2, "ok 158 has the panel") && strstr(o2, "157: err clean:") &&
              ms < 5000 && s157 >= 0 && d157 > s157 && s158 > d157 && ev_count(ev0, 'S', p157) == 1 &&
              M->holder == p158 && log_count(log157, "display-owner ") == 0 && !hist157 && wait_owner("158\n", 1000) &&
              !strcmp(status("157"), "standby"),
              "PH-54 157's take failed clean, then 158 took it: exit %d '%s' in %.0f ms; events 157 set %d, dropped %d, "
              "then 158 set %d; master %d (158 is %d); 157's record writes %d, in the history %d; display-owner '%s', 157 "
              "%s", r54, o2, ms, s157, d157, s158, M->holder, p158, log_count(log157, "display-owner "), hist157, owner(),
              status("157"));

        /* PH-54b a take that failed unproven: 159's mode set refused and its release refused (DROP_MASTER): it holds
         * the panel ("err ... releasing it again failed"): pending; 160 is not asked */
        pid_t p159 = spawn("159", "gpu0r", 2, true);
        pid_t p160 = spawn("160", "gpu0r", 2, true);
        bool up54b = wait_answer("159", "gpu0r") && wait_answer("160", "gpu0r");
        put_text(ring, "guests: 157 159 160\n");       /* after 158's place: 159, 160, then 157 */
        M->refuse_setcrtc = p159; M->refuse_drop = p159; M->refuse_drop_errno = EACCES;
        ev0 = M->nev;
        kill(p158, SIGKILL);
        reap(p158, true);
        int r54b = panelctl_run3(o2, sizeof(o2), &ms, "failover", "158", NULL);
        M->refuse_setcrtc = -1; M->refuse_drop = -1;
        check(up54b && r54b == PANEL_FAILOVER_PENDING && strstr(o2, "pending: 159") && ms < 5000 &&
              ev_count(ev0, 'S', p160) == 0 && ev_count(ev0, 'S', p157) == 0 && M->holder == p159,
              "PH-54b 159's take failed unproven (it holds the panel): exit %d '%s' in %.0f ms; takes by 160 %d, by 157 "
              "%d; master %d (159 is %d)", r54b, o2, ms, ev_count(ev0, 'S', p160), ev_count(ev0, 'S', p157), M->holder,
              p159);
        put_text(ring, "");
        kill(p160, SIGTERM); reap(p160, false);
        kill(p159, SIGTERM); reap(p159, false);
        kill(p157, SIGTERM); reap(p157, false);

        /* PH-55 (coordinator 2026-12-08, mixed versions: never none while the other guest still runs the previous
         * package): 164 is an instance of the previous protocol (old_proxy: "err usage" to "panel take notify", the
         * real instance 964 behind it for every other line).  After the owner 162's SIGKILL the failover asks 164,
         * then once more with the legacy "panel take": 964 takes the panel; 165 (the ring's next) is not asked */
        pid_t p162 = spawn("162", "gpu0r", 1, true);
        bool up55 = wait_answer("162", "gpu0r") && wait_owner("162\n", 3000);
        pid_t p964 = spawn("964", "gpu0r", 2, true);
        pid_t p165 = spawn("165", "gpu0r", 2, true);
        up55 = up55 && wait_answer("964", "gpu0r") && wait_answer("165", "gpu0r");
        char real964[400];
        snprintf(real964, sizeof(real964), "%s/964-gpu0r/control.sock", dir);
        snprintf(dpath, sizeof(dpath), "%s/164-old/control.sock", dir);
        pid_t pp164 = old_proxy(dpath, real964);
        put_text(ring, "guests: 164 165\n");
        ev0 = M->nev;
        kill(p162, SIGKILL);
        reap(p162, true);
        int r55 = panelctl_run3(o2, sizeof(o2), &ms, "failover", "162", NULL);
        check(up55 && r55 == PANEL_FAILOVER_HANDED && strstr(o2, "ok 164 has the panel") && strstr(o2, "legacy") &&
              ms < 5000 && ev_count(ev0, 'S', p964) == 1 && ev_count(ev0, 'S', p165) == 0 && M->holder == p964 &&
              wait_owner("964\n", 1000) && !strcmp(status("964"), "owner") && !strcmp(status("165"), "standby"),
              "PH-55 an instance of the previous protocol (164, 964 behind it) gets the panel by the legacy take: exit %d "
              "'%s' in %.0f ms; takes by 964 %d, by 165 %d; master %d (964 is %d); display-owner '%s'", r55, o2, ms,
              ev_count(ev0, 'S', p964), ev_count(ev0, 'S', p165), M->holder, p964, owner());
        put_text(ring, "");
        kill(pp164, SIGKILL); waitpid(pp164, NULL, 0);
        kill(p165, SIGTERM); reap(p165, false);
        kill(p964, SIGTERM); reap(p964, false);

        /* PH-56: the target has an independent take latched in SET_MASTER before failover probes it.  A busy reply
         * refuses only this new request; it does not terminate the outstanding take.  The old-protocol proxy makes
         * the second case go through the legacy fallback while using the same real target transition. */
        for (int legacy56 = 0; legacy56 < 2; legacy56++) {
            const char *from56 = legacy56 ? "203" : "200";
            const char *target56 = legacy56 ? "904" : "201";
            const char *candidate56 = legacy56 ? "204" : "201";
            const char *next56 = legacy56 ? "205" : "202";
            char owner56[32], ring56[80], real56[400], proxy56[400], reply56[PANEL_REPLY_MAX], st56[PANEL_REPLY_MAX];
            snprintf(owner56, sizeof(owner56), "%s\n", from56);
            pid_t pfrom56 = spawn(from56, "gpu0r", 1, true);
            bool up56 = wait_answer(from56, "gpu0r") && wait_owner(owner56, 3000);
            pid_t ptarget56 = spawn(target56, "gpu0r", 2, true);
            pid_t pnext56 = spawn(next56, "gpu0r", 2, true);
            up56 = up56 && wait_answer(target56, "gpu0r") && wait_answer(next56, "gpu0r");
            pid_t proxy_pid56 = -1;
            if (legacy56) {
                snprintf(real56, sizeof(real56), "%s/%s-gpu0r/control.sock", dir, target56);
                snprintf(proxy56, sizeof(proxy56), "%s/%s-old/control.sock", dir, candidate56);
                proxy_pid56 = old_proxy(proxy56, real56);
            }
            snprintf(ring56, sizeof(ring56), "guests: %s %s\n", candidate56, next56);
            put_text(ring, ring56);
            kill(pfrom56, SIGKILL); reap(pfrom56, true);
            latch_arm(ptarget56, KP_LATCH_SET_MASTER);
            areq_t take56 = async_request(target56, "panel take", 0, 20000);
            bool entered56 = latch_wait_entered(3000);
            snprintf(st56, sizeof(st56), "%s", status(target56));
            int ev56 = M->nev;
            int r56 = panelctl_run3(o2, sizeof(o2), &ms, "failover", from56, NULL);
            int next_attempts56 = ev_count(ev56, 'S', pnext56) + ev_count(ev56, 's', pnext56);
            latch_open();
            double take_ms56 = async_result(take56, reply56, sizeof(reply56));
            bool target_owned56 = wait_owner(legacy56 ? "904\n" : "201\n", 1000) && M->holder == ptarget56;
            check(up56 && entered56 && !strcmp(st56, "standby") && r56 == PANEL_FAILOVER_PENDING &&
                  strstr(o2, "pending:") && next_attempts56 == 0 && !strncmp(reply56, "ok taken", 8) && target_owned56,
                  "PH-56%s already-running take: entered %d, status '%s', failover %d '%s' in %.0f ms, next attempts %d; "
                  "original take '%s' in %.0f ms, target owns %d", legacy56 ? "b legacy" : "a notify", entered56, st56,
                  r56, o2, ms, next_attempts56, reply56, take_ms56, target_owned56);
            latch_arm(-1, KP_LATCH_NONE);
            put_text(ring, "");
            if (proxy_pid56 > 0) { kill(proxy_pid56, SIGKILL); waitpid(proxy_pid56, NULL, 0); }
            kill(pnext56, SIGTERM); reap(pnext56, false);
            kill(ptarget56, SIGTERM); reap(ptarget56, false);
        }

        /* PH-58b/c (take-present R6, audit HOLD 20261208T132555Z finding 2): an owner-origin take whose worker cannot
         * start.  166 owns the panel and is SIGKILLed: the record still names it (stale).  167 holds master without a
         * mode and is not recorded - PH-27's supported state: its take's record write failed (the path a directory) and
         * its compensating DROP_MASTER was refused; the record file is then restored, naming 166.  167's KX_TAKE thread
         * cannot start: 167 still holds the panel, so a take of it is pending, never a free-panel refusal.
         *   b "failover 166" (take notify): 167 is asked first: pending, 168 (the ring's next) never asked
         *   c the legacy "panel take" (panel_take_legacy, as failover's mixed-version path): pending, not refused */
        {
            char r58[PANEL_REPLY_MAX] = "", lr58[PANEL_REPLY_MAX] = "";
            pid_t p166 = spawn("166", "gpu0r", 1, true);
            bool up58 = wait_answer("166", "gpu0r") && wait_owner("166\n", 3000);
            pid_t p167 = spawn("167", "gpu0r", 2, true);
            pid_t p168 = spawn("168", "gpu0r", 2, true);
            up58 = up58 && wait_answer("167", "gpu0r") && wait_answer("168", "gpu0r");
            kill(p166, SIGKILL);
            reap(p166, true);
            rename(owner_file, saved);
            mkdir(owner_file, 0750);
            M->refuse_drop = p167; M->refuse_drop_errno = EACCES;
            request("167", "gpu0r", "panel take", r58, sizeof(r58));
            M->refuse_drop = -1;
            rmdir(owner_file);
            rename(saved, owner_file);
            bool held58 = M->holder == p167 && strstr(r58, "held by this instance") && !strcmp(owner(), "166\n") &&
                          !strcmp(status("167"), "owner");
            check(up58 && held58, "PH-58b setup: 167 holds master unrecorded after '%s' (master %d, 167 is %d); "
                  "display-owner '%s' (stale: 166 is gone); 167 %s", r58, M->holder, p167, owner(), status("167"));
            put_text(ring, "guests: 167 168\n");
            ev0 = M->nev;
            fail_worker_arm(p167, KX_TAKE);
            int r58b = panelctl_run3(o2, sizeof(o2), &ms, "failover", "166", NULL);
            bool inj58b = fail_worker_wait(100);
            check(inj58b && r58b == PANEL_FAILOVER_PENDING && strstr(o2, "pending: 167") && !strstr(o2, "168") &&
                  ev_count(ev0, 'S', p168) == 0 && ev_count(ev0, 's', p168) == 0 && M->holder == p167 &&
                  !strcmp(status("167"), "owner"),
                  "PH-58b failover 166 with 167's owner-origin take unable to start its thread (injected %d): exit %d "
                  "(pending is %d) '%s'; 168 asked: %d set, %d refused (expected none); master %d (167 is %d); 167 %s",
                  inj58b, r58b, PANEL_FAILOVER_PENDING, o2, ev_count(ev0, 'S', p168), ev_count(ev0, 's', p168),
                  M->holder, p167, status("167"));
            char sock167[400];
            snprintf(sock167, sizeof(sock167), "%s/167-gpu0r/control.sock", dir);
            fail_worker_arm(p167, KX_TAKE);
            int q58c = panel_take_legacy(sock167, 5000, lr58, sizeof(lr58));
            bool inj58c = fail_worker_wait(100);
            check(inj58c && q58c == PANEL_TAKE_PENDING && !strncmp(lr58, "err ", 4) && M->holder == p167,
                  "PH-58c the legacy take of 167, its owner-origin thread failing (injected %d): '%s' classified %d "
                  "(pending is %d, refused %d); master %d (167 is %d)", inj58c, lr58, q58c, PANEL_TAKE_PENDING,
                  PANEL_TAKE_REFUSED, M->holder, p167);
            __atomic_store_n(&thread_failure->armed, 0, __ATOMIC_SEQ_CST);
            put_text(ring, "");
            request("167", "gpu0r", "panel release", r58, sizeof(r58));
            kill(p168, SIGTERM); reap(p168, false);
            kill(p167, SIGTERM); reap(p167, false);
        }
        (void)p140;
    }

    /* L124 QDEVHOST-PANEL-BAR0-01: the panel's transitions never hold the main loop that serves the guest's BAR0.
     * Stand evidence (VM 102, boot series 02-05, 2026-12-08): "panel take" left the main loop in drm_modeset_lock (GETCRTC,
     * OBJ_GETPROPERTIES) 7-28 s; no BAR0 access was served meanwhile and the guest's GPU timed out.  Reference:
     * -[_PGDevice mmioReadAtOffset:] / mmioWriteAtOffset:value: never wait for display work.  The guest here is
     * tools/vfu-test-client on the instance's real vfio-user socket (test-v2 plugin, 30 frames/s); the lock wait is the
     * model's (slow_*).  Bound of one guest access: 250 ms (stock QEMU gives up at 5 s). */
    if (vfu_plugin[0]) {
        char vs[400];
        double t0;
        with_vfu = true;
        log_to[0] = 0;
        /* PH-32 "panel take": the first take's GETCRTC latched in the kernel model */
        pid_t p120 = spawn("120", "gpu0r", 2, false);
        snprintf(vs, sizeof(vs), "%s/120-gpu0r/dev.sock", dir);
        bool up120 = wait_answer("120", "gpu0r") && wait_path(vs, 3000);
        latch_arm(p120, KP_LATCH_GETCRTC);
        latched_t L = latched_run("120", "panel take", "panel take", "ph32");
        check(up120 && L.entered && !strncmp(L.reply, "ok taken ", 9) && M->holder == p120 && M->scan == p120 &&
              !strcmp(owner(), "120\n"), "PH-32 panel take, its GETCRTC latched (entered %d): '%s' after %.0f ms; master "
              "%d (120 is %d), scan %d, display-owner '%s'", L.entered, L.reply, L.req_ms, M->holder, p120, M->scan,
              owner());
        check_latched(&L, "PH-32", "take", "standby", true);

        /* PH-33 "panel release": its CRTC off latched; the owner's frames (30/s) and cursor keep coming meanwhile */
        latch_arm(p120, KP_LATCH_CRTC_OFF);
        L = latched_run("120", "panel release", "panel take", "ph33");
        check(L.entered && !strcmp(L.reply, "ok released") && M->holder == -1 && !strcmp(owner(), "none\n"),
              "PH-33 panel release, its CRTC off latched (entered %d): '%s' after %.0f ms; master %d, display-owner '%s'",
              L.entered, L.reply, L.req_ms, M->holder, owner());
        check_latched(&L, "PH-33", "release", "owner", true);

        /* PH-34 "panel lease": its CREATE_LEASE latched; the lessee fd arrives with the deferred reply */
        request_within("120", "panel take", r, sizeof(r), 5000);
        latch_arm(p120, KP_LATCH_LEASE);
        L = latched_run("120", "panel lease DP-1", "panel release", "ph34");
        check(L.entered && !strncmp(L.reply, "ok lease ", 9) && strstr(L.reply, " connector DP-1 ") &&
              strstr(L.reply, " [fd]"), "PH-34 panel lease, its CREATE_LEASE latched (entered %d): '%s' after %.0f ms",
              L.entered, L.reply, L.req_ms);
        check_latched(&L, "PH-34", "lease", "owner", true);
        request_within("120", "panel release", r, sizeof(r), 5000);
        check(!strcmp(r, "ok released") && M->holder == -1, "PH-34 then panel release (the lease ended first): '%s'", r);

        /* PH-57 (L118 D-KMS-OWNER-FRAME-IOCTLS-RESIDUAL part 1): "panel take", its present's SETCRTC latched (the take
         * shows the guest's current scanout: the mode set that every Ctrl+Alt+Win panel switch runs on the target VM).
         * The guest's BAR0 and the control socket stay bounded meanwhile (status "standby", another request "err
         * busy"); the reply waits for that present: "ok taken WxH@Hz" only once the latch opened */
        latch_arm(p120, KP_LATCH_SETCRTC);
        L = latched_run("120", "panel take", "panel take", "ph57");
        check(L.entered && !strncmp(L.reply, "ok taken ", 9) && M->holder == p120 && M->scan == p120 &&
              !strcmp(owner(), "120\n"), "PH-57 panel take, its present's SETCRTC latched (entered %d): '%s' after "
              "%.0f ms; master %d (120 is %d), scan %d, display-owner '%s'", L.entered, L.reply, L.req_ms, M->holder,
              p120, M->scan, owner());
        check_latched(&L, "PH-57", "take's present (SETCRTC)", "standby", true);
        request_within("120", "panel release", r, sizeof(r), 5000);
        check(!strcmp(r, "ok released") && M->holder == -1, "PH-57 then panel release: '%s'", r);

        /* PH-58a (take-present R6, audit HOLD 20261208T132555Z finding 1): an owner-origin take - the instance holds
         * master and the record but has no mode.  The ruling's route is a zero-copy display-off (kms-sink.c scanout_off);
         * this model's plugin (test-v2) does not retain two buffers (no QDP_F_SCANOUT_RETAIN2), so its sink is copy-path
         * and that route is unreachable here.  The same sink state (kms_is_owner, !kms_mode, the record naming it) comes
         * from a release whose DROP_MASTER is refused: kms_release has turned the CRTC off and cleared the mode, master
         * stays, the record is untouched.  The next "panel take" sets a mode again on the take's thread (KX_TAKE); its
         * SETCRTC latched.  Meanwhile 120 is still the recorded owner holding master: "panel status" says owner,
         * qdev-panelctl status exits 0, and a same-owner switch is a no-op success (not "err busy"); then "ok taken",
         * 120 recorded and scanning */
        {
            char st58[PANEL_REPLY_MAX] = "", tk58[PANEL_REPLY_MAX] = "", rel58[PANEL_REPLY_MAX] = "", pst[1024] = "",
                 psw[1024] = "";
            double st58_ms = -1, pst_ms = 0, psw_ms = 0;
            request_within("120", "panel take", r, sizeof(r), 5000);
            bool own58 = !strncmp(r, "ok taken", 8) && M->holder == p120 && M->scan == p120;
            refused_release("120", p120, rel58, sizeof(rel58));
            const int wrc58 = strncmp(rel58, "err ", 4);   /* 0: the release refused */
            bool off58 = M->scan == -1;
            bool still58 = M->holder == p120 && !strcmp(owner(), "120\n") && !strcmp(status("120"), "owner");
            latch_arm(p120, KP_LATCH_SETCRTC);
            areq_t tk = async_request("120", "panel take", 0, 20000);
            bool ent58 = latch_wait_entered(3000);
            areq_t st = async_request("120", "panel status", 0, 1000);
            st58_ms = async_result(st, st58, sizeof(st58));
            int rc_st = panelctl_run3(pst, sizeof(pst), &pst_ms, "status", NULL, NULL);
            int rc_sw = panelctl_run3(psw, sizeof(psw), &psw_ms, "switch", "120", NULL);
            latch_open();
            async_result(tk, tk58, sizeof(tk58));
            check(own58 && wrc58 == 0 && off58 && still58 && ent58,
                  "PH-58a setup: 120 took the panel (%d); its release with DROP_MASTER refused ('%s') turned the CRTC off "
                  "(%d) and 120 still holds master and the record (%d); its next take entered the latched SETCRTC (%d)",
                  own58, rel58, off58, still58, ent58);
            check(!strcmp(st58, "owner") && st58_ms >= 0 && st58_ms <= 250 && rc_st == 0 && strstr(pst, "instance=owner") &&
                  rc_sw == 0 && strstr(psw, "already has the panel"),
                  "PH-58a while the owner-origin take is latched: panel status '%s' in %.0f ms (expected owner); "
                  "qdev-panelctl status exit %d '%s'; qdev-panelctl switch 120 exit %d '%s'", st58, st58_ms, rc_st, pst,
                  rc_sw, psw);
            check(!strncmp(tk58, "ok taken", 8) && M->holder == p120 && M->scan == p120 && wait_owner("120\n", 1000),
                  "PH-58a then the take ends: '%s'; master %d (120 is %d), scan %d, display-owner '%s'", tk58, M->holder,
                  p120, M->scan, owner());
            latch_arm(-1, KP_LATCH_NONE);
            request_within("120", "panel release", r, sizeof(r), 5000);
            check(!strcmp(r, "ok released") && M->holder == -1, "PH-58a then panel release: '%s'", r);
        }

        /* PH-59a (take-present R7, audit HOLD 20261208T135224Z): PH-58a's owner-origin take (120 holds master and the
         * record, no mode) whose present is refused (SETCRTC with an fb: EIO): kx_take_present releases the panel again
         * on the take's thread.  The model pauses that release right after DROP_MASTER succeeded - master gone, the
         * thread not done (kx_done not run, the record still naming 120).  Meanwhile no answer may report the panel
         * held: "panel status" is not answered, qdev-panelctl status fails, a same-owner switch is no "already has the
         * panel"; the guest's BAR0 and another control request are served.  Then the take's error, the status deferred
         * meanwhile answered "standby", standby; then a real retake */
        {
            char rel[PANEL_REPLY_MAX] = "";
            request_within("120", "panel take", r, sizeof(r), 5000);
            bool own59 = !strncmp(r, "ok taken", 8) && M->holder == p120 && M->scan == p120;
            refused_release("120", p120, rel, sizeof(rel));
            bool nomode59 = !strncmp(rel, "err ", 4) && M->scan == -1 && M->holder == p120 && !strcmp(owner(), "120\n") &&
                            !strcmp(status("120"), "owner");
            M->refuse_setcrtc = p120;
            dropped_t D = dropped_run("120", p120, "panel take", true, "ph59a");
            M->refuse_setcrtc = -1;
            check(own59 && nomode59 && D.entered && D.holder_during == -1 && !strcmp(D.owner_during, "120\n"),
                  "PH-59a setup: 120 took the panel (%d), its refused-drop release left master without a mode ('%s', %d); "
                  "its next take's present refused and the compensating release paused after DROP_MASTER (entered %d): "
                  "master %d, display-owner '%s'", own59, rel, nomode59, D.entered, D.holder_during, D.owner_during);
            check(D.st_pending && D.rc_st != 0 && !strstr(D.pst, "instance=owner") && D.rc_sw != 0 &&
                  !strstr(D.psw, "already has the panel") && strstr(D.psw, "nothing changed") &&
                  strstr(D.psw, "timed out") && strstr(D.pst, "timed out"),   /* F1: a live, silent instance, not gone */
                  "PH-59a while paused after DROP_MASTER: panel status not answered (%d; no 'owner'); qdev-panelctl status "
                  "exit %d '%s'; qdev-panelctl switch 120 exit %d '%s' (no held success, nothing changed)", D.st_pending,
                  D.rc_st, D.pst, D.rc_sw, D.psw);
            check_dropped_served(&D, "PH-59a");
            check(!strncmp(D.reply, "err ", 4) && strstr(D.reply, "the panel is released") && !strcmp(D.st, "standby") &&
                  M->holder == -1 && !strcmp(status("120"), "standby"),
                  "PH-59a then the take ends: '%s'; the status asked meanwhile '%s' (after %.0f ms; expected standby); "
                  "master %d; status now '%s'", D.reply, D.st, D.st_ms, M->holder, status("120"));
            request_within("120", "panel take", r, sizeof(r), 5000);
            check(!strncmp(r, "ok taken", 8) && M->holder == p120 && M->scan == p120 && wait_owner("120\n", 1000),
                  "PH-59a then a real retake: '%s'; master %d (120 is %d), scan %d, display-owner '%s'", r, M->holder, p120,
                  M->scan, owner());
        }
        /* PH-59b control: the same owner-origin take, its present refused and its compensating DROP_MASTER refused
         * (paused right after the refusal): the owner keeps master.  Meanwhile only "owner" may be answered; then the
         * take's error names the failed release, the status asked meanwhile and now say "owner", master is 120's, a
         * same-owner switch is "already has the panel" (true).  L124 review F1, meanwhile (ph59b_during): a failover
         * with no record asks 120 first - pending, 135 (a live standby) never asked; a switch to 135 while the record
         * names 120 - refused, nothing changed, 135 never asked */
        {
            char rel[PANEL_REPLY_MAX] = "", psw[1024] = "";
            pid_t p135 = spawn("135", "gpu0r", 2, false);
            bool up135 = wait_answer("135", "gpu0r");
            refused_release("120", p120, rel, sizeof(rel));
            M->refuse_drop = p120; M->refuse_drop_errno = EACCES;   /* for the take's compensating release too */
            bool nomode59 = !strncmp(rel, "err ", 4) && M->scan == -1 && M->holder == p120 && !strcmp(status("120"), "owner");
            M->refuse_setcrtc = p120;
            ph59b_t X = { .fr = -1, .rc_sw = -1 };
            dropped_t D = dropped_run_ex("120", p120, "panel take", false, "ph59b", ph59b_during, &X);
            M->refuse_setcrtc = -1; M->refuse_drop = -1;
            int rc_sw = panelctl_run3(psw, sizeof(psw), NULL, "switch", "120", NULL);
            check(up135 && nomode59 && D.entered && D.holder_during == p120, "PH-59b setup: 135 standby up (%d); master "
                  "without a mode ('%s', %d); the take's present refused, its compensating DROP_MASTER refused and paused "
                  "(entered %d): master %d (120 is %d)", up135, rel, nomode59, D.entered, D.holder_during, p120);
            check_dropped_served(&D, "PH-59b");
            const int s135 = ev_count(X.ev0, 'S', p135), r135 = ev_count(X.ev0, 's', p135);
            check(X.wr0 == 0 && X.wr1 == 0 && X.ev1 < 128 && X.fr == PANEL_FAILOVER_PENDING && strstr(X.fmsg, "pending: 120") &&
                  !strstr(X.fmsg, "135") && X.rc_sw == PANEL_SWITCH_FAILED && strstr(X.psw, "nothing changed") &&
                  s135 == 0 && r135 == 0,
                  "PH-59b while paused after the refused DROP_MASTER (120 holds master): failover from 139 with no record "
                  "%d (pending is %d) '%s'; qdev-panelctl switch 135 exit %d '%s'; 135 asked to take: %d set, %d refused "
                  "(expected none; events %d..%d of 128; record writes %d %d)", X.fr, PANEL_FAILOVER_PENDING, X.fmsg,
                  X.rc_sw, X.psw, s135, r135, X.ev0, X.ev1, X.wr0, X.wr1);
            kill(p135, SIGTERM);
            reap(p135, false);
            check(!strncmp(D.reply, "err ", 4) && strstr(D.reply, "releasing it again failed") && !strcmp(D.st, "owner") &&
                  M->holder == p120 && !strcmp(status("120"), "owner") && rc_sw == 0 && strstr(psw, "already has the panel"),
                  "PH-59b then the take ends: '%s'; the status asked meanwhile '%s' (unanswered while paused %d); master "
                  "%d; status now '%s'; qdev-panelctl switch 120 exit %d '%s'", D.reply, D.st, D.st_pending, M->holder,
                  status("120"), rc_sw, psw);
            request_within("120", "panel take", r, sizeof(r), 5000);
            check(!strncmp(r, "ok taken", 8) && M->holder == p120 && M->scan == p120, "PH-59b then the owner's take sets its "
                  "mode: '%s'; master %d, scan %d", r, M->holder, M->scan);
        }
        /* PH-59c: an explicit "panel release" (KX_RELEASE) paused right after its successful DROP_MASTER: as PH-59a
         * meanwhile (PH-33 keeps "owner" while its CRTC off, before the drop, is latched); then "ok released", the
         * status asked meanwhile "standby", the record "none" */
        {
            dropped_t D = dropped_run("120", p120, "panel release", true, "ph59c");
            check(D.entered && D.holder_during == -1, "PH-59c setup: panel release paused after its DROP_MASTER (entered "
                  "%d): master %d", D.entered, D.holder_during);
            check(D.st_pending && D.rc_st != 0 && !strstr(D.pst, "instance=owner") && D.rc_sw != 0 &&
                  !strstr(D.psw, "already has the panel") && strstr(D.psw, "nothing changed") &&
                  strstr(D.psw, "timed out") && strstr(D.pst, "timed out"),   /* F1: a live, silent instance, not gone */
                  "PH-59c while paused after DROP_MASTER: panel status not answered (%d); qdev-panelctl status exit %d "
                  "'%s'; qdev-panelctl switch 120 exit %d '%s' (no held success, nothing changed)", D.st_pending, D.rc_st,
                  D.pst, D.rc_sw, D.psw);
            check_dropped_served(&D, "PH-59c");
            check(!strcmp(D.reply, "ok released") && !strcmp(D.st, "standby") && M->holder == -1 &&
                  wait_owner("none\n", 1000), "PH-59c then: '%s'; the status asked meanwhile '%s' (after %.0f ms); master "
                  "%d; display-owner '%s'", D.reply, D.st, D.st_ms, M->holder, owner());
        }

        /* PH-39: a returned pthread_create failure must never fall back to the main loop, for either a take or a
         * release.  The real vfio-user client and a half-closed control client are observed before opening the latch.
         * Restore the setup even after RED, when the old synchronous fallback completed after the latch opened. */
        check_worker_failure("120", p120, KX_TAKE, "panel take", KP_LATCH_SET_MASTER, "standby", -1, "none\n", "PH-39a");
        if (M->holder == p120) request_within("120", "panel release", r, sizeof(r), 5000);
        request_within("120", "panel take", r, sizeof(r), 5000);
        check(M->holder == p120 && !strcmp(owner(), "120\n"), "PH-39a a later normal take works: '%s'", r);
        check_worker_failure("120", p120, KX_LEASE, "panel lease DP-1", KP_LATCH_LEASE, "owner", p120, "120\n", "PH-39e");
        check_worker_failure("120", p120, KX_RELEASE, "panel release", KP_LATCH_CRTC_OFF, "owner", p120, "120\n", "PH-39b");
        if (M->holder == p120) request_within("120", "panel release", r, sizeof(r), 5000);

        /* Startup has no control client to answer. A failed worker must leave the new instance standby and serving
         * BAR0; it must not enter the modeled SET_MASTER. Open the latch before collecting actors on RED. */
        char log123[400], guest123[400], stat123[PANEL_REPLY_MAX] = "(no answer)";
        snprintf(log123, sizeof(log123), "%s/123.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log123);
        latch_arm(-2, KP_LATCH_SET_MASTER);
        fail_worker_arm(-2, KX_START);
        pid_t p123 = spawn("123", "gpu0r", 1, false);
        log_to[0] = 0;
        snprintf(vs, sizeof(vs), "%s/123-gpu0r/dev.sock", dir);
        bool sock123 = wait_path(vs, 3000), fail123 = fail_worker_wait(3000);
        snprintf(guest123, sizeof(guest123), "%s/ph39c-guest.log", dir);
        pid_t g123 = bar0_guest("123", 0, 3, 250, 10, guest123);
        bool st123 = request_within("123", "panel status", stat123, sizeof(stat123), 500);
        int gs123 = 0;
        bool gd123 = wait_exit(g123, 1500, &gs123);
        bool entered123 = __atomic_load_n(&M->latch_entered, __ATOMIC_SEQ_CST);
        int holder123 = M->holder;
        char owner123[64]; snprintf(owner123, sizeof(owner123), "%s", owner());
        latch_open();
        if (!gd123) waitpid(g123, &gs123, 0);
        guest_t gr123 = bar0_result(-1, guest123);
        gr123.rc = WIFEXITED(gs123) ? WEXITSTATUS(gs123) : 128;
        check(sock123 && fail123 && !entered123 && st123 && !strcmp(stat123, "standby") && gd123 &&
              gr123.rc == 0 && gr123.reads == 3 && gr123.fails == 0 && holder123 == -1 &&
              !strcmp(owner123, "none\n") && log_has(log123, "thread", 500),
              "PH-39c start: failed %d, ioctl-entered %d, status '%s', guest %d/%d rc %d, holder %d owner '%s'",
              fail123, entered123, stat123, gd123, gr123.reads, gr123.rc, holder123, owner123);
        for (double tw = now_ms(); M->holder != p123 && now_ms() - tw < 300;) usleep(10000);
        if (M->holder == p123) request_within("123", "panel release", r, sizeof(r), 5000);
        request_within("123", "panel take", r, sizeof(r), 5000);
        check(M->holder == p123 && !strcmp(owner(), "123\n"), "PH-39c a later normal take works: '%s'", r);
        request_within("123", "panel release", r, sizeof(r), 5000);
        kill(p123, SIGTERM); reap(p123, false);

        /* Failed hand-back creation follows a start whose previous owner released and whose own present was refused.
         * Latch the previous owner's SET_MASTER: on RED the synchronous socket wait blocks this instance's BAR0. */
        request_within("120", "panel take", r, sizeof(r), 5000);
        char log124[400], guest124[400], stat124[PANEL_REPLY_MAX] = "(no answer)";
        snprintf(log124, sizeof(log124), "%s/124.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log124);
        latch_arm(p120, KP_LATCH_SET_MASTER);
        fail_worker_arm(-2, KX_HANDBACK);
        init_ms = 600;
        pid_t p124 = spawn("124", "gpu0r", 1, false);
        init_ms = 0; log_to[0] = 0;
        M->refuse_setcrtc = p124;
        snprintf(vs, sizeof(vs), "%s/124-gpu0r/dev.sock", dir);
        bool sock124 = wait_path(vs, 3000), fail124 = fail_worker_wait(6000);
        snprintf(guest124, sizeof(guest124), "%s/ph39d-guest.log", dir);
        pid_t g124 = bar0_guest("124", 0, 3, 250, 10, guest124);
        bool st124 = request_within("124", "panel status", stat124, sizeof(stat124), 500);
        int gs124 = 0;
        bool gd124 = wait_exit(g124, 1500, &gs124);
        bool entered124 = __atomic_load_n(&M->latch_entered, __ATOMIC_SEQ_CST);
        int holder124 = M->holder;
        char owner124[64]; snprintf(owner124, sizeof(owner124), "%s", owner());
        latch_open();
        if (!gd124) waitpid(g124, &gs124, 0);
        guest_t gr124 = bar0_result(-1, guest124);
        gr124.rc = WIFEXITED(gs124) ? WEXITSTATUS(gs124) : 128;
        check(sock124 && fail124 && !entered124 && st124 && !strcmp(stat124, "standby") && gd124 &&
              gr124.rc == 0 && gr124.reads == 3 && gr124.fails == 0 && holder124 == -1 &&
              !strcmp(owner124, "none\n") && log_has(log124, "hand-back", 500) && log_has(log124, "thread", 0),
              "PH-39d hand-back: failed %d, previous ioctl-entered %d, status '%s', guest %d/%d rc %d, holder %d owner '%s'",
              fail124, entered124, stat124, gd124, gr124.reads, gr124.rc, holder124, owner124);
        M->refuse_setcrtc = -1;
        for (double tw = now_ms(); M->holder != p120 && now_ms() - tw < 300;) usleep(10000);
        if (M->holder != p120) request_within("120", "panel take", r, sizeof(r), 5000);
        kill(p124, SIGTERM); reap(p124, false);

        /* PH-35 the start's take (--kms): its SET_MASTER latched */
        latch_arm(-2, KP_LATCH_SET_MASTER);
        pid_t p121 = spawn("121", "gpu0r", 1, false);
        snprintf(vs, sizeof(vs), "%s/121-gpu0r/dev.sock", dir);
        bool sock121 = wait_path(vs, 3000);
        L = latched_run("121", NULL, "panel take", "ph35");
        (void)wait_owner("121\n", 8000);           /* the take is over once the record names it */
        check_latched(&L, "PH-35", "start's take", "standby", sock121);
        check(M->holder == p121 && M->scan == p121 && !strcmp(status("121"), "owner") && !strcmp(owner(), "121\n"),
              "PH-35 then the start holds the panel: master %d (121 is %d), scan %d, display-owner '%s'", M->holder, p121,
              M->scan, owner());

        /* PH-57b (residual part 1): the start's take (--kms), its present's SETCRTC latched: the new instance asks 121
         * to release, takes the panel and presents its scanout; bounded as PH-35.  Then 121 takes the panel back. */
        latch_arm(-2, KP_LATCH_SETCRTC);
        pid_t p127 = spawn("127", "gpu0r", 1, false);
        snprintf(vs, sizeof(vs), "%s/127-gpu0r/dev.sock", dir);
        bool sock127 = wait_path(vs, 3000);
        L = latched_run("127", NULL, "panel take", "ph57b");
        (void)wait_owner("127\n", 8000);
        check_latched(&L, "PH-57b", "start's present (SETCRTC)", "standby", sock127);
        check(L.entered && M->holder == p127 && M->scan == p127 && !strcmp(status("127"), "owner") &&
              !strcmp(owner(), "127\n"), "PH-57b then the start holds the panel (entered %d): master %d (127 is %d), "
              "scan %d, display-owner '%s'", L.entered, M->holder, p127, M->scan, owner());
        latch_arm(-1, KP_LATCH_NONE);
        request_within("127", "panel release", r, sizeof(r), 5000);
        request_within("121", "panel take", r, sizeof(r), 5000);
        kill(p127, SIGTERM); reap(p127, false);
        check(M->holder == p121 && !strcmp(owner(), "121\n"), "PH-57b 121 takes the panel back: '%s' (master %d)", r,
              M->holder);

        /* PH-36 (D-PANELCTL-TIMEOUT) qdev-panelctl switch to a take that waits 4 s (beyond the 3 s request bound): it
         * waits for the take's answer, exit 0; and a take refused after that wait: exit 1 with the instance's reason */
        snprintf(log_to, sizeof(log_to), "%s/122.log", dir);
        setenv("KPT_VERBOSE", "1", 1);
        pid_t p122 = spawn("122", "gpu0r", 2, false);
        log_to[0] = 0;
        unsetenv("KPT_VERBOSE");
        bool up122 = wait_answer("122", "gpu0r");
        M->slow_id = p122; M->slow_set_master_ms = 4000;
        t0 = now_ms();
        rc = panelctl_run(out, sizeof(out), "switch", "122");
        double sw_ms = now_ms() - t0;
        check(up122 && rc == 0 && strstr(out, "ok 122 has the panel") && M->holder == p122 && !strcmp(owner(), "122\n"),
              "PH-36 switch 122 whose take waits 4 s: exit %d '%s' after %.0f ms; master %d (122 is %d)", rc, out, sw_ms,
              M->holder, p122);
        rc = panelctl_run(out, sizeof(out), "switch", "121");
        M->refuse_set = p122; M->refuse_set_errno = EPERM;
        rc = panelctl_run(out, sizeof(out), "switch", "122");
        M->refuse_set = -1; M->slow_set_master_ms = 0; M->slow_id = -1;
        check(rc == 1 && strstr(out, "err 122 did not take the panel: err ") && strstr(out, "returned to 121") &&
              !strstr(out, "no reply") && M->holder == p121, "PH-36 switch 122 whose take waits 4 s and is refused: exit %d "
              "'%s'; master %d (121 is %d)", rc, out, M->holder, p121);

        /* PH-37 a KMS call on the main loop that takes over 100 ms is logged (debug) with its name and duration.
         * L118 residual part 1: the take's present (its SETCRTC 300 ms) is no longer one: it runs on the take's thread,
         * logged as the transition's time on its own thread, never as a main-loop call */
        snprintf(vs, sizeof(vs), "%s/122.log", dir);
        int thr0 = log_count(vs, "kms: panel take: ");
        M->slow_setcrtc = p122; M->slow_setcrtc_ms = 300;
        rc = panelctl_run(out, sizeof(out), "switch", "122");
        M->slow_setcrtc = -1;
        int thr1 = thr0;
        for (double tw = now_ms(); thr1 == thr0 && now_ms() - tw < 2000; usleep(20000))
            thr1 = log_count(vs, "kms: panel take: ");
        check(rc == 0 && thr1 == thr0 + 1 && !log_has(vs, "kms: slow: scanout ", 0), "PH-37 the take's present with a "
              "300 ms SETCRTC runs on the take's thread (one more \"panel take: N ms on its own thread\" line: %d -> %d; "
              "none of it logged as a main-loop call): switch exit %d, log %s", thr0, thr1, rc, vs);

        /* PH-38 the deferred reply's client: (a) a client that half-closed after "panel take" still gets the answer;
         * (b) a client gone before the answer: the take completes, holds and is recorded, the instance keeps serving;
         * (c) SIGTERM during the transition: the instance waits for it, then exits cleanly (master dropped with the
         * close, display-owner not naming it) */
        rc = panelctl_run(out, sizeof(out), "switch", "121");              /* 122 releases; 120 standby, its own take */
        latch_arm(p120, KP_LATCH_SET_MASTER);
        request_within("121", "panel release", r2, sizeof(r2), 5000);
        areq_t hc = async_request_hc("120", "panel take", 0, 20000, true);
        bool ent = latch_wait_entered(3000);
        latch_open();
        char hc_r[PANEL_REPLY_MAX];
        async_result(hc, hc_r, sizeof(hc_r));
        check(rc == 0 && ent && !strncmp(hc_r, "ok taken ", 9) && M->holder == p120, "PH-38a a half-closed client of "
              "\"panel take\" (latched, entered %d) gets '%s'; master %d (120 is %d)", ent, hc_r, M->holder, p120);
        request_within("120", "panel release", r2, sizeof(r2), 5000);
        latch_arm(p120, KP_LATCH_SET_MASTER);
        areq_t gone = async_request("120", "panel take", 0, 300);       /* gives up and closes while latched */
        ent = latch_wait_entered(3000);
        char gone_r[PANEL_REPLY_MAX];
        async_result(gone, gone_r, sizeof(gone_r));
        latch_open();
        (void)wait_owner("120\n", 8000);
        check(ent && !strcmp(gone_r, "(no answer)") && M->holder == p120 && !strcmp(status("120"), "owner") &&
              !strcmp(owner(), "120\n"), "PH-38b a client gone during the take ('%s'): master %d (120 is %d), status %s, "
              "display-owner '%s'", gone_r, M->holder, p120, status("120"), owner());
        request_within("120", "panel release", r2, sizeof(r2), 5000);
        latch_arm(p120, KP_LATCH_SET_MASTER);
        areq_t term = async_request("120", "panel take", 0, 20000);
        ent = latch_wait_entered(3000);
        kill(p120, SIGTERM);
        usleep(300000);
        latch_open();
        int st120 = -1;
        bool exited = wait_exit(p120, 5000, &st120);
        char term_r[PANEL_REPLY_MAX];
        async_result(term, term_r, sizeof(term_r));
        if (!exited) { kill(p120, SIGKILL); waitpid(p120, NULL, 0); }
        check(ent && exited && WIFEXITED(st120) && WEXITSTATUS(st120) == 0 && M->holder != p120 &&
              strcmp(owner(), "120\n"), "PH-38c SIGTERM during the take: exited %d (status %#x), master %d (120 was %d), "
              "display-owner '%s', the client got '%s'", exited, st120, M->holder, p120, owner(), term_r);
        if (M->holder == p120) M->holder = -1;

        /* PH-50 (L118 D-KMS-OWNER-FRAME-IOCTLS; stand SMOKE-22 runs B/C 2026-12-08: the guest's wake mode set held the
         * main loop 0.48 s, twice): the owner's guest sets a 64x64 scanout - an exact mode of the connector, so a mode
         * set - whose SETCRTC waits in the kernel (the model's latch).  Meanwhile the guest's BAR0 (10 reads, each within
         * 250 ms), "panel status" and "frame" answer within 250 ms, no frame is fetched (the frame's seq stays: display
         * frames wait, the device does not) and the instance issues no master-only ioctl; a "panel release" sent
         * meanwhile waits for the mode set (no "err busy") and is answered after it.  Then the mode is the guest's and
         * the frames go on. */
        with_mode64 = true;
        char log125[sizeof(log_to)], wlog[400], glog[400];
        snprintf(log125, sizeof(log125), "%s/125.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log125);
        pid_t p125 = spawn("125", "gpu0r", 1, false);
        log_to[0] = 0;
        with_mode64 = false;
        snprintf(vs, sizeof(vs), "%s/125-gpu0r/dev.sock", dir);
        /* the record: the start's take is over (as PH-13), so the latch below meets the guest's mode set, not its own */
        bool up125 = wait_answer("125", "gpu0r") && wait_path(vs, 3000) && wait_owner("125\n", 8000);
        bool held125 = M->holder == p125;
        latch_arm(p125, KP_LATCH_SETCRTC);
        snprintf(wlog, sizeof(wlog), "%s/ph50-scanout.log", dir);
        int wrc = guest_scanout("125", 64, 64, wlog);
        bool ent50 = latch_wait_entered(3000);
        double t_rel = now_ms();
        areq_t rel = async_request("125", "panel release", 0, 20000);
        snprintf(glog, sizeof(glog), "%s/ph50-guest.log", dir);
        pid_t g50 = bar0_guest("125", 0, 10, 250, 30, glog);
        areq_t st50 = async_request("125", "panel status", 0, 1000);
        areq_t fa50 = async_request("125", "frame", 0, 1000);
        int gst50 = 0;
        bool gdone50 = wait_exit(g50, 3000, &gst50);
        areq_t fb50 = async_request("125", "frame", 0, 1000);
        char s50[PANEL_REPLY_MAX] = "", fa[PANEL_REPLY_MAX] = "", fb[PANEL_REPLY_MAX] = "", rel_r[PANEL_REPLY_MAX] = "";
        double st50_ms = async_result(st50, s50, sizeof(s50));
        double fa_ms = async_result(fa50, fa, sizeof(fa)), fb_ms = async_result(fb50, fb, sizeof(fb));
        int during50 = __atomic_load_n(&M->during_latch, __ATOMIC_SEQ_CST);
        double open_ms = now_ms() - t_rel;
        latch_open();
        if (!gdone50) waitpid(g50, &gst50, 0);
        guest_t g50r = bar0_result(-1, glog);
        g50r.rc = WIFEXITED(gst50) ? WEXITSTATUS(gst50) : 128;
        double rel_ms = async_result(rel, rel_r, sizeof(rel_r));
        check(up125 && held125 && wrc == 0 && ent50 && gdone50 && g50r.rc == 0 && g50r.fails == 0 && g50r.reads == 10 &&
              g50r.max_ms <= 250, "PH-50 the guest's BAR0 while its 64x64 mode set is latched in the kernel (owner %d, "
              "scanout write exit %d, entered %d): done in time %d, %d of 10 reads answered (slowest %.1f ms, bound 250), "
              "%d failed checks, exit %d", held125, wrc, ent50, gdone50, g50r.reads, g50r.max_ms, g50r.fails, g50r.rc);
        check(st50_ms >= 0 && st50_ms <= 250 && !strcmp(s50, "owner") && fa_ms >= 0 && fa_ms <= 250 && fb_ms >= 0 &&
              fb_ms <= 250 && !strncmp(fa, "ok ", 3) && frame_seq(fa) == frame_seq(fb) && during50 == 0,
              "PH-50 meanwhile: panel status '%s' in %.0f ms; frame '%s' / '%s' in %.0f / %.0f ms (the same seq: no fetch "
              "while the mode set runs); master-only ioctls of the instance %d", s50, st50_ms, fa, fb, fa_ms, fb_ms,
              during50);
        char fc[PANEL_REPLY_MAX] = "";
        for (double tw = now_ms(); now_ms() - tw < 2000; usleep(50000))
            if (request("125", "gpu0r", "frame", fc, sizeof(fc)) && frame_seq(fc) > frame_seq(fb)) break;
        check(!strcmp(rel_r, "ok released") && rel_ms >= open_ms - 50 && M->holder != p125 &&
              log_has(log125, "mode 64x64@60 on Test-1 (exact", 2000) && strstr(fc, " 64x64 ") &&
              frame_seq(fc) > frame_seq(fb), "PH-50 the \"panel release\" sent meanwhile waited for the mode set: '%s' "
              "after %.0f ms (the latch opened at %.0f ms); master %d (125 is %d); the guest's 64x64 mode set (log %s); "
              "then the frames went on: '%s'", rel_r, rel_ms, open_ms, M->holder, p125, log125, fc);
        kill(p125, SIGTERM); reap(p125, false);

        /* PH-50n (L118 R4; audit HOLD 20261208T114832Z coverage note): "panel take notify" (L124 failover R2) arriving
         * while the guest's mode set (a KX_SCANOUT) is latched in the kernel waits behind it like "panel take": a
         * caller whose first-line bound (500 ms) ends first gets PANEL_TAKE_PENDING ("sent; no answer in time"), not a
         * refusal (so a failover caller asks no other target); a caller that waits has not returned after 1.5 s (its
         * helper process is still running: WNOHANG; this shows no completed call, not which lines it read), then
         * gets "accepted" and "ok taken" (the owner's own mode, the 64x64 the transition set) once the latch opened. */
        latch_arm(-1, KP_LATCH_NONE);
        with_mode64 = true;
        char log128[sizeof(log_to)], wlog128[400];
        snprintf(log128, sizeof(log128), "%s/128.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log128);
        pid_t p128 = spawn("128", "gpu0r", 1, false);
        log_to[0] = 0;
        with_mode64 = false;
        snprintf(vs, sizeof(vs), "%s/128-gpu0r/dev.sock", dir);
        bool up128 = wait_answer("128", "gpu0r") && wait_path(vs, 3000) && wait_owner("128\n", 8000);   /* as 125 */
        bool held128 = M->holder == p128;
        latch_arm(p128, KP_LATCH_SETCRTC);
        snprintf(wlog128, sizeof(wlog128), "%s/ph50n-scanout.log", dir);
        int wrc128 = guest_scanout("128", 64, 64, wlog128);
        bool ent128 = latch_wait_entered(3000);
        char sock128[400];
        snprintf(sock128, sizeof(sock128), "%s/128-gpu0r/control.sock", dir);
        int pn[2][2];
        pid_t nc[2];
        const int accept_ms[2] = { 500, 20000 };
        for (int i = 0; i < 2; i++) {               /* 0: a short first-line bound; 1: one that waits */
            if (pipe(pn[i]) < 0) { perror("pipe"); exit(2); }
            fflush(NULL);
            nc[i] = fork();
            if (nc[i] == 0) {
                close(pn[i][0]);
                char r[PANEL_REPLY_MAX] = "";
                bool acc = false;
                double t0 = now_ms();
                int rc = panel_take_notify(sock128, accept_ms[i], 20000, r, sizeof(r), &acc);
                dprintf(pn[i][1], "%d %d %.0f %s", rc, acc, now_ms() - t0, r);
                _exit(0);
            }
            close(pn[i][1]);
        }
        usleep(1500 * 1000);                        /* the short bound has ended; the latch still holds */
        int st_n = 0;
        bool waiting = waitpid(nc[1], &st_n, WNOHANG) == 0;
        latch_open();
        int rc_n[2] = { -99, -99 }, acc_n[2] = { 0, 0 };
        double ms_n[2] = { -1, -1 };
        char rep_n[2][PANEL_REPLY_MAX];
        for (int i = 0; i < 2; i++) {
            char buf[PANEL_REPLY_MAX + 64] = "";
            size_t got = 0;
            for (ssize_t r; got + 1 < sizeof(buf) && (r = read(pn[i][0], buf + got, sizeof(buf) - 1 - got)) > 0;)
                got += (size_t)r;
            close(pn[i][0]);
            waitpid(nc[i], NULL, 0);
            int off = 0;
            rep_n[i][0] = 0;
            if (sscanf(buf, "%d %d %lf %n", &rc_n[i], &acc_n[i], &ms_n[i], &off) >= 3)
                snprintf(rep_n[i], sizeof(rep_n[i]), "%s", buf + off);
        }
        check(up128 && held128 && wrc128 == 0 && ent128 && rc_n[0] == PANEL_TAKE_PENDING && !acc_n[0] && waiting,
              "PH-50n \"panel take notify\" while the guest's mode set is latched (owner %d, entered %d): the 500 ms "
              "caller got PENDING (%d, accepted %d, '%s' after %.0f ms), not a refusal; the waiting caller's call had "
              "not returned after 1.5 s (%d)", held128, ent128, rc_n[0], acc_n[0], rep_n[0], ms_n[0], waiting);
        check(rc_n[1] == PANEL_TAKE_TAKEN && acc_n[1] && !strcmp(rep_n[1], "ok taken 64x64@60") && M->holder == p128,
              "PH-50n then, the latch opened: the waiting caller got \"accepted\" and '%s' (%d, accepted %d, after %.0f "
              "ms); master %d (128 is %d)", rep_n[1], rc_n[1], acc_n[1], ms_n[1], M->holder, p128);
        kill(p128, SIGTERM); reap(p128, false);

        /* PH-51: the same guest-driven mode set with the first KX_SCANOUT pthread_create refused.  The modeled
         * SETCRTC remains latched while the guest and control client run.  On RED the latch is also opened and the
         * children collected.  A later successful worker must present the 64x64 frame, not lose the mode change. */
        latch_arm(-1, KP_LATCH_NONE);
        with_mode64 = true;
        char log126[sizeof(log_to)], wlog126[400], glog126[400];
        snprintf(log126, sizeof(log126), "%s/126.log", dir);
        snprintf(log_to, sizeof(log_to), "%s", log126);
        pid_t p126 = spawn("126", "gpu0r", 1, false);
        log_to[0] = 0;
        with_mode64 = false;
        snprintf(vs, sizeof(vs), "%s/126-gpu0r/dev.sock", dir);
        bool up126 = wait_answer("126", "gpu0r") && wait_path(vs, 3000) &&
                     log_has(log126, "guest 128x128", 3000);
        for (double tw = now_ms(); (M->holder != p126 || strcmp(owner(), "126\n")) && now_ms() - tw < 3000;)
            usleep(20000);
        up126 = up126 && M->holder == p126 && !strcmp(owner(), "126\n");
        latch_arm(p126, KP_LATCH_SETCRTC);
        fail_worker_arm(p126, KX_SCANOUT);
        snprintf(wlog126, sizeof(wlog126), "%s/ph51-scanout.log", dir);
        int wrc126 = guest_scanout("126", 64, 64, wlog126);
        bool failed126 = fail_worker_wait(2000);
        bool entered126 = latch_wait_entered(2000);
        snprintf(glog126, sizeof(glog126), "%s/ph51-guest.log", dir);
        pid_t g126 = bar0_guest("126", 0, 3, 250, 10, glog126);
        areq_t st126 = async_request("126", "panel status", 0, 500);
        int gst126 = 0;
        bool done126 = wait_exit(g126, 1500, &gst126);
        char status126[PANEL_REPLY_MAX] = "";
        double status_ms126 = async_result(st126, status126, sizeof(status126));
        latch_open();
        if (!done126) waitpid(g126, &gst126, 0);
        guest_t gr126 = bar0_result(-1, glog126);
        gr126.rc = WIFEXITED(gst126) ? WEXITSTATUS(gst126) : 128;
        check(up126 && wrc126 == 0 && failed126 && entered126 && done126 && gr126.rc == 0 &&
              gr126.fails == 0 && gr126.reads == 3 && gr126.max_ms <= 250 &&
              status_ms126 >= 0 && status_ms126 <= 250 && !strcmp(status126, "owner"),
              "PH-51 scanout worker creation failure: injected %d, SETCRTC entered %d; guest done %d, %d/3 reads, "
              "slowest %.1f ms, status '%s' in %.0f ms", failed126, entered126, done126, gr126.reads,
              gr126.max_ms, status126, status_ms126);
        char frame126[PANEL_REPLY_MAX] = "";
        bool presented126 = log_has(log126, "mode 64x64@60 on Test-1 (exact", 3000) &&
                            request_within("126", "frame", frame126, sizeof(frame126), 1000) &&
                            strstr(frame126, " 64x64 ") && M->holder == p126 && M->scan == p126;
        check(presented126, "PH-51 after the failure clears: 64x64 presented (frame '%s', holder %d, scan %d, 126 is %d)",
              frame126, M->holder, M->scan, p126);
        kill(p126, SIGTERM); reap(p126, false);

        latch_arm(-1, KP_LATCH_NONE);
        kill(p122, SIGTERM); reap(p122, false);
        kill(p121, SIGTERM); reap(p121, false);

        /* PH-58 L124 D-KMS-OPEN-BEFORE-VFU: main's start (host_main_start) while the card's probe waits in the kernel.
         * R8: the wait is the probe's GETCONNECTOR (KP_LATCH_PROBE_CONN, after the open's master is dropped: the
         * laptop's 16-27 s); the open's own window before that drop is PH-63 */
        {
            char log151[400], g51[400], st51[PANEL_REPLY_MAX], take51[PANEL_REPLY_MAX];
            snprintf(log151, sizeof(log151), "%s/151.log", dir);
            snprintf(g51, sizeof(g51), "%s/151.guest", dir);
            snprintf(vs, sizeof(vs), "%s/151-gpu0r/dev.sock", dir);
            int holder0 = M->holder;
            latch_arm(-2, KP_LATCH_PROBE_CONN);
            snprintf(log_to, sizeof(log_to), "%s", log151);
            real_start = true;
            pid_t p151 = spawn("151", "gpu0r", 2, false);
            real_start = false; log_to[0] = 0;
            bool entered = latch_wait_entered(5000);
            t0 = now_ms();
            char cs[400];
            snprintf(cs, sizeof(cs), "%s/151-gpu0r/control.sock", dir);
            bool socks = wait_path(vs, 1000) && wait_path(cs, 1000);
            double sock_ms = now_ms() - t0;
            /* the main loop serves both once the plugin is set up: at most the EDID bound (500 ms) after the latch */
            bool st_ok = request_within("151", "panel status", st51, sizeof(st51), 1000);
            double st_ms = now_ms() - t0;
            areq_t take = async_request("151", "panel take", 0, 10000);
            pid_t gp = bar0_guest("151", 0, 5, 250, 20, g51);
            guest_t g = bar0_result(gp, g51);
            bool still = !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST);
            while (now_ms() - t0 < 1600) usleep(10000);   /* past the plugin setup's EDID bound (500 ms) */
            int during = __atomic_load_n(&M->during_latch, __ATOMIC_SEQ_CST);
            check(entered && socks && sock_ms <= 250 && st_ok && !strcmp(st51, "standby") && st_ms <= 1000 &&
                  g.rc == 0 && g.reads == 5 && g.max_ms <= 250 && still && during == 0 && M->holder == holder0,
                  "PH-58 the card's open latched (entered %d): the vfio-user and control sockets within %.0f ms (bound "
                  "250; made %d), panel status '%s' %.0f ms after the latch (bound 1000: the EDID's 500), the guest's "
                  "BAR0 %d of 5 reads (slowest %.1f ms, exit %d), master-only ioctls meanwhile %d, master %d (before %d)",
                  entered, sock_ms, socks, st_ok ? st51 : "(no answer)", st_ms, g.reads, g.max_ms, g.rc, during,
                  M->holder, holder0);
            latch_open();
            double take_ms = async_result(take, take51, sizeof(take51));
            /* the latched open has seen the release (it polls every 10 ms) before the latch is re-armed below: once
             * 151's control socket answers, its start went on */
            char st51b[PANEL_REPLY_MAX];
            for (double t1 = now_ms(); now_ms() - t1 < 5000 && !request_within("151", "panel status", st51b,
                                                                              sizeof(st51b), 250);) usleep(20000);
            check(!strncmp(take51, "ok taken", 8) && M->holder == p151 && !strcmp(owner(), "151\n") &&
                  !strcmp(status("151"), "owner") && log_has(log151, "the panel's EDID is not known", 1000) &&
                  log_has(log151, "eDP-1: crtc 37", 1000),
                  "PH-58 then: the \"panel take\" sent meanwhile waited for the open: '%s' after %.0f ms; master %d (151 "
                  "is %d), display-owner '%s'; the plugin set up without the EDID and the card opened (log %s)", take51,
                  take_ms, M->holder, p151, owner(), log151);
            latch_arm(-1, KP_LATCH_NONE);
            /* PH-58b the same start with --kms (no latch): once open, it takes the panel from the recorded owner */
            real_start = true;
            pid_t p152 = spawn("152", "gpu0r", 1, false);
            real_start = false;
            bool took = false;
            for (double t1 = now_ms(); now_ms() - t1 < 5000 && !took; usleep(20000))
                took = M->holder == p152 && !strcmp(owner(), "152\n");
            check(took && !strcmp(status("152"), "owner") && !strcmp(status("151"), "standby"),
                  "PH-58b the start with --kms takes the panel once its card is open: master %d (152 is %d), display-owner "
                  "'%s', 151 %s", M->holder, p152, owner(), status("151"));

            /* PH-58c (coordinator 2026-12-08, decision (b): a panel fault never costs the guest its device) the start
             * with --kms whose card's open fails (ENOENT) after its sockets exist: the instance goes on without a
             * panel - one error record naming the target and the refusal; "panel status" and "panel take" answer
             * "err no kms output: probe failed: ..."; the guest's BAR0 is served; no SET_MASTER, no record write:
             * display-owner and master stay 152's */
            {
                static const char want53[] = "no card: open /dev/dri/test-card: No such file or directory";
                char log153[400], g53[400], cs53[400], own53[64], st53[PANEL_REPLY_MAX] = "", tk53[PANEL_REPLY_MAX] = "";
                char want_st[200];
                snprintf(want_st, sizeof(want_st), "err no kms output: probe failed: %s", want53);
                snprintf(log153, sizeof(log153), "%s/153.log", dir);
                snprintf(g53, sizeof(g53), "%s/153.guest", dir);
                snprintf(vs, sizeof(vs), "%s/153-gpu0r/dev.sock", dir);
                snprintf(cs53, sizeof(cs53), "%s/153-gpu0r/control.sock", dir);
                snprintf(own53, sizeof(own53), "%s", owner());
                int holder53 = M->holder, ev53 = M->nev;
                latch_arm(-2, KP_LATCH_PROBE);
                snprintf(log_to, sizeof(log_to), "%s", log153);
                real_start = true; real_start_fail = ENOENT;
                pid_t p153 = spawn("153", "gpu0r", 1, false);
                real_start = false; real_start_fail = 0; log_to[0] = 0;
                bool ent53 = latch_wait_entered(5000);
                bool socks53 = wait_path(vs, 1000) && wait_path(cs53, 1000);
                latch_open();
                for (double t1 = now_ms(); now_ms() - t1 < 3000 && strcmp(st53, want_st); usleep(20000))
                    if (!request_within("153", "panel status", st53, sizeof(st53), 250)) st53[0] = 0;
                latch_arm(-1, KP_LATCH_NONE);
                request_within("153", "panel take", tk53, sizeof(tk53), 1000);
                pid_t gp53 = bar0_guest("153", 0, 5, 250, 20, g53);
                guest_t g3 = bar0_result(gp53, g53);
                char errline[300];
                snprintf(errline, sizeof(errline), "qdev-host: error: kms: --kms /dev/dri/test-card:eDP-1: probe failed: %s",
                         want53);
                bool logged = log_has(log153, errline, 1000) && log_has(log153, "[W6 host level=0", 0);
                bool alive = waitpid(p153, NULL, WNOHANG) == 0;
                check(ent53 && socks53 && !strcmp(st53, want_st) && !strcmp(tk53, want_st) && g3.rc == 0 &&
                      g3.reads == 5 && g3.max_ms <= 250 && logged && alive && !strcmp(owner(), own53) &&
                      M->holder == holder53 && ev_count(ev53, 'S', p153) == 0 &&
                      log_count(log153, "kms: display-owner ") == 0,   /* panel_publish's line (a record write) */
                      "PH-58c the card's open failed after the sockets (entered %d, sockets %d): panel status '%s', panel "
                      "take '%s'; the guest's BAR0 %d of 5 (slowest %.1f ms, exit %d); the error record %d; alive %d; "
                      "display-owner '%s' (was '%s'), master %d (was %d), SET_MASTER by 153 %d, record writes %d (log %s)",
                      ent53, socks53, st53, tk53, g3.reads, g3.max_ms, g3.rc, logged, alive, owner(), own53, M->holder,
                      holder53, ev_count(ev53, 'S', p153), log_count(log153, "kms: display-owner "), log153);
                kill(p153, SIGTERM); reap(p153, false);
            }

            /* PH-58d (the KX_SCANOUT HOLD 20261208T065545Z finding 2, applied to KX_PROBE) the start whose probe
             * worker cannot be created (3 creations fail): the card is never opened on the BAR0-serving loop - its
             * open is tried again on a timer; meanwhile status answers "standby", the guest's BAR0 is served and a
             * "panel take" waits for the open (not run on the unopened card); once the worker runs (its probe latched,
             * then released) the take ends "ok taken".  R8: latched at the probe's GETCONNECTOR (after the open's
             * implicit master on the free panel was dropped; the window before the drop is PH-63) */
            {
                char log154[400], g54[400], cs54[400], st54[PANEL_REPLY_MAX] = "", tk54[PANEL_REPLY_MAX] = "";
                char rel54[PANEL_REPLY_MAX] = "";
                request_within("152", "panel release", rel54, sizeof(rel54), 2000);   /* a free panel to take */
                snprintf(log154, sizeof(log154), "%s/154.log", dir);
                snprintf(g54, sizeof(g54), "%s/154.guest", dir);
                snprintf(vs, sizeof(vs), "%s/154-gpu0r/dev.sock", dir);
                snprintf(cs54, sizeof(cs54), "%s/154-gpu0r/control.sock", dir);
                latch_arm(-2, KP_LATCH_PROBE_CONN);
                fail_worker_arm_n(-2, KX_PROBE, 3);
                snprintf(log_to, sizeof(log_to), "%s", log154);
                real_start = true;
                pid_t p154 = spawn("154", "gpu0r", 2, false);
                real_start = false; log_to[0] = 0;
                bool socks54 = wait_path(vs, 1000) && wait_path(cs54, 1000);
                areq_t take54 = async_request("154", "panel take", 0, 10000);
                bool failed54 = fail_worker_wait(3000);
                bool ent54 = latch_wait_entered(5000);
                bool st_ok54 = request_within("154", "panel status", st54, sizeof(st54), 1000);
                pid_t gp54 = bar0_guest("154", 0, 5, 250, 20, g54);
                guest_t g4 = bar0_result(gp54, g54);
                bool still54 = !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST);
                int left54 = __atomic_load_n(&thread_failure->armed, __ATOMIC_SEQ_CST);
                latch_open();
                double tk54_ms = async_result(take54, tk54, sizeof(tk54));
                char st54b[PANEL_REPLY_MAX];
                for (double t1 = now_ms(); now_ms() - t1 < 5000 && !request_within("154", "panel status", st54b,
                                                                                  sizeof(st54b), 250);) usleep(20000);
                latch_arm(-1, KP_LATCH_NONE);
                check(!strcmp(rel54, "ok released") && socks54 && failed54 && ent54 && left54 == 0 && st_ok54 &&
                      !strcmp(st54, "standby") && still54 &&
                      g4.rc == 0 && g4.reads == 5 && g4.max_ms <= 250 && !strncmp(tk54, "ok taken", 8) &&
                      M->holder == p154 && !strcmp(owner(), "154\n") &&
                      log_count(log154, "kms: panel open: cannot start thread") == 3 &&
                      log_has(log154, "eDP-1: crtc 37", 1000),
                      "PH-58d (152 released: '%s') the probe worker's creation failed 3 times (sockets %d, failed %d, "
                      "armed left %d): its open "
                      "on the worker after all (entered %d); meanwhile panel status '%s', the guest's BAR0 %d of 5 (slowest "
                      "%.1f ms, exit %d), latch still held %d; the take sent meanwhile '%s' after %.0f ms; master %d (154 "
                      "is %d), display-owner '%s'; creation failures logged %d (log %s)",
                      rel54, socks54, failed54, left54, ent54, st_ok54 ? st54 : "(no answer)", g4.reads, g4.max_ms, g4.rc,
                      still54, tk54, tk54_ms, M->holder, p154, owner(), log_count(log154, "kms: panel open: cannot start thread"),
                      log154);
                kill(p154, SIGTERM); reap(p154, false);
            }

            /* PH-58e the probe worker can never be created (every try fails): after its bounded tries the instance
             * degrades as PH-58c (decision (b)) - the error record names the target and the reason, panel status
             * answers "err no kms output: probe failed: no probe thread: ...", the guest's BAR0 is served, no
             * SET_MASTER, display-owner and master unchanged */
            {
                char log155[400], g55[400], own55[64], st55[PANEL_REPLY_MAX] = "";
                static const char want55[] = "err no kms output: probe failed: no probe thread: cannot start thread "
                                             "(Resource temporarily unavailable) in ";
                snprintf(log155, sizeof(log155), "%s/155.log", dir);
                snprintf(g55, sizeof(g55), "%s/155.guest", dir);
                snprintf(own55, sizeof(own55), "%s", owner());
                int holder55 = M->holder, ev55 = M->nev;
                fail_worker_arm_n(-2, KX_PROBE, 1000);
                snprintf(log_to, sizeof(log_to), "%s", log155);
                real_start = true;
                pid_t p155 = spawn("155", "gpu0r", 1, false);
                real_start = false; log_to[0] = 0;
                for (double t1 = now_ms(); now_ms() - t1 < 5000 && strncmp(st55, want55, sizeof(want55) - 1);
                     usleep(20000))
                    if (!request_within("155", "panel status", st55, sizeof(st55), 250)) st55[0] = 0;
                int left55 = __atomic_load_n(&thread_failure->armed, __ATOMIC_SEQ_CST);
                __atomic_store_n(&thread_failure->armed, 0, __ATOMIC_SEQ_CST);
                pid_t gp55 = bar0_guest("155", 0, 5, 250, 20, g55);
                guest_t g5 = bar0_result(gp55, g55);
                bool logged55 = log_has(log155, "qdev-host: error: kms: --kms /dev/dri/test-card:eDP-1: probe failed: "
                                                "no probe thread: cannot start thread", 1000);
                bool alive55 = waitpid(p155, NULL, WNOHANG) == 0;
                int tries55 = 1000 - left55;
                check(!strncmp(st55, want55, sizeof(want55) - 1) && tries55 >= 2 && tries55 <= 20 && g5.rc == 0 &&
                      g5.reads == 5 && g5.max_ms <= 250 && logged55 && alive55 && !strcmp(owner(), own55) &&
                      M->holder == holder55 && ev_count(ev55, 'S', p155) == 0 &&
                      log_count(log155, "kms: display-owner ") == 0,
                      "PH-58e no probe worker ever (%d creations tried, bound 20): panel status '%s'; the guest's BAR0 %d "
                      "of 5 (slowest %.1f ms, exit %d); the error record %d; alive %d; display-owner '%s' (was '%s'), "
                      "master %d (was %d), SET_MASTER by 155 %d, record writes %d (log %s)",
                      tries55, st55, g5.reads, g5.max_ms, g5.rc, logged55, alive55, owner(), own55, M->holder, holder55,
                      ev_count(ev55, 'S', p155), log_count(log155, "kms: display-owner "), log155);
                kill(p155, SIGTERM); reap(p155, false);
            }
            kill(p152, SIGTERM); reap(p152, false);
            kill(p151, SIGTERM); reap(p151, false);
        }
        check(M->denied == 0, "PH-32..38 no master-only ioctl by a process without master (%d)", M->denied);
    }
    /* PH-60..62 (take-present R8; R7 audit HOLD 20261208T145402Z finding 2; design rev 2 matrix rows C7 and C6): the
     * recorded owner is a stand-in (script_peer) for another VM's panel instance, so whatever master event follows is
     * the starting instance's own.  No instance holds master here (checked), so a take would succeed and be seen. */
    {
        const char *WAIT = "waiting: a panel take is under way: the panel's master may be going\n";
        char ring_file[320], sp170[400], log171[400], sc[320];
        snprintf(ring_file, sizeof(ring_file), "%s/ring", dir);
        unlink(ring_file);                         /* no ring: an exit's failover asks nobody */
        snprintf(sp170, sizeof(sp170), "%s/170-gpu0r/control.sock", dir);
        snprintf(sc, sizeof(sc), "%s.pid", owner_file);
        static const char *const side[] = { "missing", "stale", "live" };
        for (int v = 0; v < 3; v++) {
            /* PH-60a/b/c: the recorded owner 170 only says "waiting: " (its status never resolves); its pid sidecar
             * missing / stale / live: the new --kms instance 171 must not set master; its start ends unresolved */
            const bool pre = M->holder == -1;
            int wr = panel_owner_write(owner_file, "170");
            if (v == 0) unlink(sc);
            if (v == 1) {
                pid_t d = fork();
                if (d == 0) _exit(0);
                waitpid(d, NULL, 0);
                char line[64];
                snprintf(line, sizeof(line), "170 %d\n", (int)d);
                put_text(sc, line);
            }
            pid_t peer = script_peer(sp170, WAIT, WAIT, 0, 0);
            snprintf(log171, sizeof(log171), "%s/171-ph60-%d.log", dir, v);
            snprintf(log_to, sizeof(log_to), "%s", log171);
            int ev0 = M->nev;
            pid_t p171 = spawn("171", "gpu0r", 1, true);
            log_to[0] = 0;
            bool ended = log_has(log171, "kms: panel take", 9000);   /* "taken at start" or "take at start: ..." */
            bool unresolved = log_has(log171, "unresolved", 0);
            int set171 = ev_find(ev0, 'S', p171);
            const char *st171 = status("171");
            char st[PANEL_REPLY_MAX];
            snprintf(st, sizeof(st), "%s", st171);
            check(wr == 0 && pre && ended && unresolved && set171 < 0 && !strcmp(st, "standby") && !strcmp(owner(), "170\n"),
                  "PH-60%c C7 the recorded owner 170 waiting, sidecar %s: 171's start ended (%d), unresolved (%d); no "
                  "SET_MASTER by 171 (event %d), status '%s', display-owner '%s' (want 170); no holder before (%d)",
                  'a' + v, side[v], ended, unresolved, set171, st, owner(), pre);
            kill(peer, SIGKILL); waitpid(peer, NULL, 0);
            kill(p171, SIGTERM); reap(p171, false);
            unlink(sp170);
        }
        /* PH-60b2 control: 170 answers "waiting: " for 1 s, then "standby" (its transition ended without master): 171
         * asks it to release, then takes (SET_MASTER by 171, display-owner 171) */
        {
            const bool pre = M->holder == -1;
            int wr = panel_owner_write(owner_file, "170");          /* sidecar live: this process */
            pid_t peer = script_peer(sp170, WAIT, "standby\n", 0, 1000);
            snprintf(log171, sizeof(log171), "%s/171-ph60b2.log", dir);
            snprintf(log_to, sizeof(log_to), "%s", log171);
            int ev0 = M->nev;
            pid_t p171 = spawn("171", "gpu0r", 1, true);
            log_to[0] = 0;
            bool took = log_has(log171, "kms: panel taken at start", 9000) && wait_owner("171\n", 2000);
            int set171 = ev_find(ev0, 'S', p171);
            check(wr == 0 && pre && took && set171 >= 0 && M->holder == p171,
                  "PH-60b2 control C7 170 waiting, then standby: 171 released it and took (%d): SET_MASTER event %d, "
                  "master %d (171 is %d), display-owner '%s'", took, set171, M->holder, p171, owner());
            kill(peer, SIGKILL); waitpid(peer, NULL, 0);
            kill(p171, SIGTERM); reap(p171, false);
            unlink(sp170);
            wait_owner("none\n", 2000);
        }
        /* PH-61 C7 (MED-3): 170 says "waiting: " once, then accepts and stays silent (its loop stalled mid-transition);
         * sidecar live: a silent answer never clears the hold - no SET_MASTER by 171, unresolved */
        {
            const bool pre = M->holder == -1;
            int wr = panel_owner_write(owner_file, "170");
            pid_t peer = script_peer(sp170, WAIT, NULL, 1, 0);
            snprintf(log171, sizeof(log171), "%s/171-ph61.log", dir);
            snprintf(log_to, sizeof(log_to), "%s", log171);
            int ev0 = M->nev;
            pid_t p171 = spawn("171", "gpu0r", 1, true);
            log_to[0] = 0;
            bool ended = log_has(log171, "kms: panel take", 9000);
            bool unresolved = log_has(log171, "unresolved", 0);
            int set171 = ev_find(ev0, 'S', p171);
            check(wr == 0 && pre && ended && unresolved && set171 < 0 && !strcmp(owner(), "170\n"),
                  "PH-61 C7 170 waiting once, then silent (live sidecar): 171's start ended (%d), unresolved (%d); no "
                  "SET_MASTER by 171 (event %d); display-owner '%s'", ended, unresolved, set171, owner());
            kill(peer, SIGKILL); waitpid(peer, NULL, 0);
            kill(p171, SIGTERM); reap(p171, false);
            unlink(sp170);
        }
        /* PH-62 C6 rows: qdev-panelctl status against a waiting owner, two answering sockets (owner + standby), a gone
         * owner, and a socket template that cannot be formed for the id */
        {
            char o[1024], sa[400], sb[400];
            snprintf(sa, sizeof(sa), "%s/196-gpu0r/control.sock", dir);
            pid_t w196 = script_peer(sa, WAIT, WAIT, 0, 0);
            panel_owner_write(owner_file, "196");
            int e1 = panelctl_run(o, sizeof(o), "status", NULL);
            bool c1 = e1 == 1 && strstr(o, "instance=waiting (") && strstr(o, "timed out");
            char o1[1024]; snprintf(o1, sizeof(o1), "%s", o);
            kill(w196, SIGKILL); waitpid(w196, NULL, 0);
            snprintf(sa, sizeof(sa), "%s/197-gpu0r/control.sock", dir);
            snprintf(sb, sizeof(sb), "%s/197-gpu1r/control.sock", dir);
            pid_t a197 = script_peer(sa, "owner\n", "owner\n", 0, 0), b197 = script_peer(sb, "standby\n", "standby\n", 0, 0);
            panel_owner_write(owner_file, "197");
            int e2 = panelctl_run(o, sizeof(o), "status", NULL);
            bool c2 = e2 == 1 && strstr(o, "instance=ambiguous");
            char o2[1024]; snprintf(o2, sizeof(o2), "%s", o);
            kill(a197, SIGKILL); waitpid(a197, NULL, 0);
            kill(b197, SIGKILL); waitpid(b197, NULL, 0);
            panel_owner_write(owner_file, "198");
            int e3 = panelctl_run(o, sizeof(o), "status", NULL);
            bool c3 = e3 == 1 && strstr(o, "instance=gone");
            char o3[1024]; snprintf(o3, sizeof(o3), "%s", o);
            static char ltmpl[1400];
            int lo = snprintf(ltmpl, sizeof(ltmpl), "%s/", dir);
            for (int i = 0; i < 400 && lo + 3 < (int)sizeof(ltmpl); i++) lo += snprintf(ltmpl + lo, sizeof(ltmpl) - lo, "%%v");
            panel_owner_write(owner_file, "1990000000000000000000000000000");
            int e4 = panelctl_run3(o, sizeof(o), NULL, "--sockets", ltmpl, "status");
            bool c4 = e4 == 1 && strstr(o, "instance=error (");
            check(c1 && c2 && c3 && c4,
                  "PH-62 C6 qdev-panelctl status: waiting exit %d '%s'; two answering exit %d '%s'; gone exit %d '%s'; an "
                  "unformable socket pattern exit %d '%.160s'", e1, o1, e2, o2, e3, o3, e4, o);
            panel_owner_write(owner_file, NULL);
        }
    }

    /* L124 D-KMS-OPEN-BEFORE-VFU R8 (OBV audit HOLD 20261208T172240Z) PH-63/64: main's start (host_main_start) with
     * its card's probe on the transition thread.  No instance holds master and no display-owner is recorded here */
    if (vfu_plugin[0]) {
        const char *WAITP = PANEL_STATUS_WAITING;
        unlink(owner_file);
        for (double t1 = now_ms(); now_ms() - t1 < 3000 && M->holder != -1;) usleep(20000);
        /* PH-63 (finding 2): the first open of the card while no file holds master is master (the DRM double: Linux
         * drm_master_open) until kms_probe's drop.  In that window (KP_LATCH_PROBE: after the acquisition, before the
         * drop) "panel status" must not answer a proof of free: (a) 190's own status is the interim "waiting: " line,
         * not "standby"; (b) with 190's two sockets (its gpu0r instance and a stand-in 190-gpu1r answering "standby")
         * the take-present R8 decision of a starting --kms instance 191 must not conclude free (no SET_MASTER by 191
         * while 190 holds master) */
        {
            char sp[400], st[PANEL_REPLY_MAX] = "", log190[400], log191[400];
            const bool pre = M->holder == -1;
            snprintf(sp, sizeof(sp), "%s/190-gpu1r/control.sock", dir);
            snprintf(log190, sizeof(log190), "%s/190-ph63.log", dir);
            snprintf(log191, sizeof(log191), "%s/191-ph63.log", dir);
            int wr = panel_owner_write(owner_file, "190");
            pid_t peer = script_peer(sp, "standby\n", "standby\n", 0, 0);
            latch_arm(-2, KP_LATCH_PROBE);
            snprintf(log_to, sizeof(log_to), "%s", log190);
            int ev0 = M->nev;
            real_start = true;
            pid_t p190 = spawn("190", "gpu0r", 2, false);
            real_start = false; log_to[0] = 0;
            bool ent = latch_wait_entered(5000);
            bool implicit = M->holder == p190 && ev_find(ev0, 'O', p190) >= 0;
            char cs[400];
            snprintf(cs, sizeof(cs), "%s/190-gpu0r/control.sock", dir);
            bool sock = wait_path(cs, 1000);
            /* the first line as sent (hc_request): panel_request reads on past the interim line to the final one */
            bool st_ok = hc_request("190", "panel status", st, sizeof(st), 1000);
            check(pre && wr == 0 && ent && implicit && sock && st_ok && !strncmp(st, WAITP, strlen(WAITP)),
                  "PH-63a the card's open made 190 master (entered %d, master %d, 190 is %d, open event %d) and its drop "
                  "is not done: panel status '%s' (want the interim \"%s\" line, never \"standby\"); no holder before %d",
                  ent, M->holder, p190, ev_find(ev0, 'O', p190), st_ok ? st : "(no answer)", WAITP, pre);
            int ev1 = M->nev;
            snprintf(log_to, sizeof(log_to), "%s", log191);
            pid_t p191 = spawn("191", "gpu0r", 1, true);
            log_to[0] = 0;
            for (double t1 = now_ms(); now_ms() - t1 < 1500;) usleep(20000);
            int s191 = ev_find(ev1, 's', p191), S191 = ev_find(ev1, 'S', p191);
            bool still = !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST) && M->holder == p190;
            check(still && s191 < 0 && S191 < 0,
                  "PH-63b with 190 master in its open (still %d) and 190's two sockets (gpu0r, gpu1r standby): 191's start "
                  "made no SET_MASTER (refused event %d, granted event %d) - it did not conclude free (log %s)",
                  still, s191, S191, log191);
            latch_open();
            latch_arm(-1, KP_LATCH_NONE);
            kill(p191, SIGTERM); reap(p191, true);
            kill(p190, SIGTERM); reap(p190, true);
            kill(peer, SIGKILL); waitpid(peer, NULL, 0);
            unlink(sp);
            unlink(owner_file);
            for (double t1 = now_ms(); now_ms() - t1 < 3000 && M->holder != -1;) usleep(20000);
        }
        /* PH-64 (finding 1): a --kms start (not standby) whose probe is under way (latched at its GETCONNECTOR, after
         * the open's master was dropped) queues the panel commands sent meanwhile; once the card is open, the start's
         * own take and those commands have one order: the startup take completes first, then each queued command runs
         * against its outcome.  (a) a queued "panel release": its reply must be the final state - after "ok released"
         * the instance never takes the panel again without a request; (b) a queued "panel take notify" whose own take
         * worker cannot be created: a refusal must not be followed by this instance's own startup take (the failover
         * that sent it would ask the next candidate while that take was still possible).  Controls: (c) a queued
         * "panel take" ends "ok taken" with this instance master; (d) the start with no command takes the panel.
         * R9 (OBV audit HOLD 20261208T214606Z): the order is read from one sequence - the model's event log with the
         * instance's own markers (mark_ev: 'T' its request read, 'R'/'E' its reply's emission, 'W'/'C' its
         * display-owner publication/clear) among its master events - never from a sample taken after the client read
         * the reply.  The request is sent once the probe is latched and the latch opens only after the instance has
         * read it ('T').  After the reply: a bounded drain (the start's outcome line in the instance's log within 3 s,
         * then no new event for 300 ms within 2 s), then:
         *   (a) the start's take ('S', then its publication 'W'), the release's DROP_MASTER ('D') and record clear ('C')
         *       all precede the emission of "ok released"; no SET_MASTER and no publication by 200 after it; standby,
         *       display-owner "none", no holder;
         *   (b) the real failover path (qdev-panelctl failover 199, as the ExecStopPost of the crashed owner 199; ring
         *       "201 205"): 201 is the first candidate and its "panel take notify" is read while its probe is latched.
         *       201's start has a modelled outcome that ends in standby - its SET_MASTER refused (EACCES, as PH-07) - and
         *       then the queued take's KX_TAKE worker cannot be created (the injected failure must be consumed: armed 0,
         *       entered 1): its refusal "err panel take: cannot start thread: ..." is emitted after the start's refused
         *       SET_MASTER; the failover classifies it refused and asks the following live ring candidate 205, which
         *       takes the panel ("ok 205 has the panel ...; before it; 201: err ..."); after 201's refusal: no
         *       SET_MASTER (granted or refused) by 201, no publication by 201 at all, no DROP_MASTER by 205 after its
         *       take; 205 holds master and the record;
         *   (c), (d): the controls as R8 (they hold in either order): (c) "ok taken" emitted after this instance's
         *       SET_MASTER, none after it; a publication after it names this instance again (both take for it), so it
         *       is reported, not a failure */
        static const char *const what[] = { "release", "take notify", "take", NULL };
        static const char *const start_end[] = { "panel taken at start", "standby (\"panel take\" on the control socket",
                                                 "panel held (degraded", NULL };
        char ringp[400];
        snprintf(ringp, sizeof(ringp), "%s/ring", dir);
        for (int v = 0; v < 4; v++) {
            char id[8], log64[400], rep[PANEL_REPLY_MAX] = "", st[PANEL_REPLY_MAX] = "", fo[1024] = "", evs[1600];
            snprintf(id, sizeof(id), "%d", 200 + v);
            snprintf(log64, sizeof(log64), "%s/%s-ph64.log", dir, id);
            pid_t p199 = -1, p205 = -1;
            bool setup = true;
            if (v == 1) {                          /* the crashed owner 199 (its record stale), the live standby 205 */
                p199 = spawn("199", "gpu0r", 1, false);
                setup = wait_answer("199", "gpu0r") && wait_owner("199\n", 3000) && M->holder == p199;
                kill(p199, SIGKILL);
                reap(p199, true);
                ev_marks = true;
                p205 = spawn("205", "gpu0r", 2, false);
                ev_marks = false;
                setup = setup && wait_answer("205", "gpu0r") && !strcmp(status("205"), "standby") &&
                        !strcmp(owner(), "199\n");
                put_text(ringp, "guests: 201 205\n");
            }
            const bool pre = M->holder == -1;
            ev_reset();                            /* R9: this case's log from here; nothing acts now (checked < 128) */
            latch_arm(-2, KP_LATCH_PROBE_CONN);
            snprintf(log_to, sizeof(log_to), "%s", log64);
            real_start = true; ev_marks = true;
            pid_t p = spawn(id, "gpu0r", 1, false);
            real_start = false; ev_marks = false; log_to[0] = 0;
            bool ent = latch_wait_entered(5000);
            char cs[400];
            snprintf(cs, sizeof(cs), "%s/%s-gpu0r/control.sock", dir, id);
            bool sock = wait_path(cs, 1000);
            /* the main loop serves the control socket (the plugin's setup may hold it up to its 500 ms EDID wait): a
             * status answer first, so the request below is read at once (and failover's 500 ms bounds are not spent) */
            char st0[PANEL_REPLY_MAX] = "";
            bool serving = false;
            const double t_st0 = now_ms();
            while (!serving && now_ms() - t_st0 < 8000) {   /* (a loaded machine: no bound of the product's) */
                serving = request_within(id, "panel status", st0, sizeof(st0), 3000) && !strcmp(st0, "standby");
                if (!serving) usleep(20000);
            }
            const double st0_ms = now_ms() - t_st0;
            areq_t a = { -1, -1 };
            if (v == 1) {
                M->refuse_set = p; M->refuse_set_errno = EACCES;   /* the start's modelled outcome: standby */
                fail_worker_arm(p, KX_TAKE);
                a = async_panelctl("failover", "199");
            } else if (what[v]) {
                char line[64];
                snprintf(line, sizeof(line), "panel %s", what[v]);
                a = async_request(id, line, 0, 10000);
            }
            const bool queued = !what[v] || wait_ev('T', p, 3000);   /* read by p, behind its latched probe */
            const bool still_latched = !__atomic_load_n(&M->latch_release, __ATOMIC_SEQ_CST);
            latch_open();
            double ms = 0;
            int frc = -1;
            if (v == 1) frc = async_panelctl_result(a, fo, sizeof(fo), &ms);
            else if (what[v]) ms = async_result(a, rep, sizeof(rep));
            /* the bounded drain */
            const bool started = log_has_any(log64, start_end, 3000);
            const bool quiet = ev_drain(300, 2000);
            latch_arm(-1, KP_LATCH_NONE);
            const int armed_left = __atomic_load_n(&thread_failure->armed, __ATOMIC_SEQ_CST);
            const int injected = __atomic_load_n(&thread_failure->entered, __ATOMIC_SEQ_CST);
            __atomic_store_n(&thread_failure->armed, 0, __ATOMIC_SEQ_CST);
            M->refuse_set = -1;
            snprintf(st, sizeof(st), "%s", status(id));
            char own[64];
            snprintf(own, sizeof(own), "%s", owner());
            own[strcspn(own, "\n")] = 0;
            const int nev = M->nev;
            const bool fits = nev < 128;
            const int T = ev_first(0, 'T', p), S = ev_first(0, 'S', p), W = ev_first(0, 'W', p);
            const int R = ev_first(0, 'R', p), E = ev_first(0, 'E', p), s = ev_first(0, 's', p);
            const int D = S >= 0 ? ev_first(S + 1, 'D', p) : -1, C = W >= 0 ? ev_first(W + 1, 'C', p) : -1;
            const int rep_at = v == 1 ? E : R;     /* the reply's emission */
            const int set_after = rep_at >= 0 ? ev_count(rep_at + 1, 'S', p) : -1;
            const int refused_after = rep_at >= 0 ? ev_count(rep_at + 1, 's', p) : -1;
            const int pub_after = rep_at >= 0 ? ev_count(rep_at + 1, 'W', p) : -1;
            const bool common = pre && setup && ent && sock && serving && queued && still_latched && started && quiet &&
                                fits;
            /* (b) the next candidate's take ('S' by 205) and a DROP_MASTER by 205 after it (a release asked of it) */
            const int S205 = p205 > 0 ? ev_first(0, 'S', p205) : -1;
            const int d205 = S205 >= 0 ? ev_count(S205 + 1, 'D', p205) : -1;
            bool ok;
            if (v == 0)
                ok = !strcmp(rep, "ok released") && T >= 0 && S > T && W > S && D > S && C > W && R > D && R > C &&
                     set_after == 0 && pub_after == 0 && M->holder != p && !strcmp(st, "standby") && !strcmp(own, "none");
            else if (v == 1) {
                ok = frc == PANEL_FAILOVER_HANDED && strstr(fo, "ok 205 has the panel") &&
                     strstr(fo, "; before it; 201: err panel take: cannot start thread") && armed_left == 0 &&
                     injected == 1 && T >= 0 && s > T && E > s && S205 > E && ev_count(0, 'S', p) == 0 &&
                     refused_after == 0 && ev_count(0, 'W', p) == 0 && d205 == 0 &&
                     log_has(log64, "standby (\"panel take\" on the control socket", 0) && M->holder == p205 &&
                     !strcmp(own, "205") && !strcmp(st, "standby");
            } else if (v == 2)
                ok = !strncmp(rep, "ok taken", 8) && T >= 0 && S > T && W > S && R > S && set_after == 0 &&
                     M->holder == p && !strcmp(st, "owner") && !strcmp(own, "202");
            else
                ok = S >= 0 && W > S && M->holder == p && !strcmp(st, "owner") && !strcmp(own, "203");
            char b205[160] = "";
            if (v == 1) snprintf(b205, sizeof(b205), "; 205 (%d) SET_MASTER %d, its DROP_MASTER after that %d; SET_MASTER "
                                 "by 201 at all %d, publication by 201 at all %d", p205, S205, d205, ev_count(0, 'S', p),
                                 ev_count(0, 'W', p));
            char req[200];
            if (v == 1) snprintf(req, sizeof(req), "qdev-panelctl failover 199 exit %d (handed is %d), its output",
                                 frc, PANEL_FAILOVER_HANDED);
            else snprintf(req, sizeof(req), "queued '%s' replied", what[v] ? what[v] : "-");
            check(common && ok,
                  "PH-64%c %s: %s '%s' after %.0f ms; events (index:op pid, %s is %d%s): request read %d, "
                  "start SET_MASTER %d (refused %d), publication %d, release DROP_MASTER %d, record clear %d, reply "
                  "emitted %d (err %d); after the reply: SET_MASTER %d, refused SET_MASTER %d, publication %d%s; master %d, "
                  "panel status '%s', display-owner '%s'%s (setup %d, entered %d, socket %d, serving %d after %.0f ms "
                  "('%s'), still latched %d, no holder before %d, start ended %d, drained %d, %d events (< 128); log %s) [%s]",
                  'a' + v, v == 0 ? "a queued release is the final state" : v == 1 ? "a refused queued take is not "
                  "followed by the startup take; the failover asks the next candidate" : v == 2 ? "control: a queued take"
                  : "control: the start alone", req, v == 1 ? fo : rep, ms, id, p,
                  v == 1 ? ", 205 is the next candidate" : "", T, S, s, W, D, C, R, E, set_after, refused_after, pub_after,
                  b205, M->holder, st, own,
                  v == 1 ? (armed_left == 0 && injected == 1 ? "; the KX_TAKE worker's injected failure consumed"
                                                             : "; the KX_TAKE worker's injected failure NOT consumed") : "",
                  setup, ent, sock, serving, st0_ms, st0, still_latched, pre, started, quiet, nev, log64,
                  ev_text(0, evs, sizeof(evs)));
            if (v == 1) {
                printf("     PH-64b pids: 201 is %d, 205 is %d, 199 (crashed) was %d\n", p, p205, p199);
                unlink(ringp);                     /* no ring: the exits below fail over to nobody */
                kill(p205, SIGTERM); reap(p205, true);
            }
            kill(p, SIGTERM); reap(p, true);
            unlink(owner_file);
            for (double t1 = now_ms(); now_ms() - t1 < 3000 && M->holder != -1;) usleep(20000);
        }
    }

    /* PH-63 (D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE; owner rule 2026-12-08: the panel's owner failing moves the panel
     * to the previous owner if running, else another running VM of the ring - never none): the owner 180 (ring
     * "180 181", 181 a live standby) is in the owner-origin state (master held and recorded, no mode: its release's
     * DROP_MASTER refused); its next "panel take" has its present refused, so its compensating release drops master.
     * The panel must be re-offered: 181 takes (master 181, display-owner 181), 180's log names the re-offer.
     * PH-63b (R2, audit HOLD 20261208T165520Z finding 1; was a no-re-offer control): the same take as "panel take
     * notify" from a requester that read "accepted" and went (as a failover that returned PENDING): the owner itself
     * re-offers (its notified owner-origin take is never answered "clean", so a requester never goes on as well): 181
     * takes.  PH-63c control: a requested "panel release" (its requester takes next): no re-offer */
    {
        char ringf[320], log180[400], r63[PANEL_REPLY_MAX];
        snprintf(ringf, sizeof(ringf), "%s/ring", dir);
        const bool pre = M->holder == -1;
        panel_owner_write(owner_file, NULL);
        put_text(ringf, "guests: 180 181\n");
        static const char *const how[] = { "panel take", "panel take notify", "panel release" };
        static const char *const name[] = { "PH-63", "PH-63b", "PH-63c control" };
        for (int v = 0; v < 3; v++) {
            snprintf(log180, sizeof(log180), "%s/180-ph63-%d.log", dir, v);
            snprintf(log_to, sizeof(log_to), "%s", log180);
            pid_t p180 = spawn("180", "gpu0r", 1, true);
            log_to[0] = 0;
            bool up = wait_answer("180", "gpu0r") && wait_owner("180\n", 5000) && M->holder == p180;
            pid_t p181 = spawn("181", "gpu0r", 2, false);
            up = wait_answer("181", "gpu0r") && up;
            char rel[PANEL_REPLY_MAX] = "";
            bool origin = true;
            if (v < 2) {                           /* the owner-origin state: master held and recorded, no mode */
                refused_release("180", p180, rel, sizeof(rel));
                origin = !strncmp(rel, "err ", 4) && M->scan == -1 && M->holder == p180 && !strcmp(owner(), "180\n");
            }
            const int ev0 = M->nev;
            if (v < 2) M->refuse_setcrtc = p180;   /* the take's present refused: its compensating release drops master */
            r63[0] = 0;
            request_within("180", how[v], r63, sizeof(r63), 8000);
            for (double t0 = now_ms(); now_ms() - t0 < 5000 && M->holder == p180; usleep(10000)) {}
            M->refuse_setcrtc = -1;
            const bool freed = M->holder != p180;
            /* the re-offer: within the failover's bound (PANEL_FAILOVER_TOTAL_MS); a control waits 2 s for none */
            for (double t0 = now_ms(); now_ms() - t0 < (v ? 2000 : 6000) && M->holder != p181; usleep(20000)) {}
            const bool took181 = M->holder == p181 && ev_find(ev0, 'S', p181) >= 0;
            const bool said = log_has(log180, "re-offer", 0);
            char rec[64];
            snprintf(rec, sizeof(rec), "%s", owner());
            if (v < 2)
                check(pre && up && origin && freed &&
                      (v == 0 ? !strncmp(r63, "err ", 4) && strstr(r63, "the panel is released") : !strcmp(r63, "accepted")) &&
                      took181 && wait_owner("181\n", 2000) && said,
                      "%s the owner 180's refused take released the panel (setup %d, owner-origin %d '%s'; take '%s', "
                      "master freed %d): re-offered - 181 took %d (master %d, 181 is %d), display-owner '%s', 180's log "
                      "names the re-offer %d", name[v], up, origin, rel, r63, freed, took181, M->holder, p181, owner(), said);
            else
                check(up && origin && freed && !strcmp(r63, v == 1 ? "accepted" : "ok released") && !took181 && !said &&
                      M->holder == -1,
                      "%s %s: '%s' (setup %d, owner-origin %d; master freed %d): no re-offer - 181 took %d, master %d, "
                      "display-owner '%s', 180's log names a re-offer %d", name[v], how[v], r63, up, origin, freed, took181,
                      M->holder, rec, said);
            kill(p180, SIGTERM); reap(p180, false);    /* first: 181's exit (an owner) asks the ring, 180 gone */
            kill(p181, SIGTERM); reap(p181, false);
            wait_owner("none\n", 6000);           /* (RED: PH-63b left the stale record naming 180) */
            panel_owner_write(owner_file, NULL);
        }
        unlink(ringf);
    }

    /* PH-63d..h (D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE R2, audit HOLD 20261208T165520Z).  Finding 1: the re-offer's
     * bounded failover returns PENDING when its target accepted and has not finished; one durable party must go on
     * once that take ends proven free (R2 of PANEL-FAILOVER-01: nobody else is asked while it may still take).
     * Finding 2: the re-offer's clear must not erase a newer same-id owner's record.  Ring 180 181 182 (h: 180 181);
     * 180 in PH-63's owner-origin state, its take's present refused (its compensating release drops master) */
    {
        char ringf[320], l180[400], l181[400], rep[PANEL_REPLY_MAX];
        snprintf(ringf, sizeof(ringf), "%s/ring", dir);
        panel_owner_write(owner_file, NULL);
        for (int v = 0; v < 4; v++) {
            static const char *const name[] = { "PH-63d", "PH-63e", "PH-63f control", "PH-63h" };
            put_text(ringf, v == 3 ? "guests: 180 181\n" : "guests: 180 181 182\n");
            char hist[400];                        /* no previous owner: the candidates are the ring's order after 180 */
            snprintf(hist, sizeof(hist), "%s.history", owner_file);
            unlink(hist);
            M->nev = 0;                            /* the model's event list (128) is this case's */
            snprintf(l180, sizeof(l180), "%s/180-ph63%c.log", dir, "defh"[v]);
            snprintf(l181, sizeof(l181), "%s/181-ph63%c.log", dir, "defh"[v]);
            snprintf(log_to, sizeof(log_to), "%s", l180);
            pid_t p180 = spawn("180", "gpu0r", 1, true);
            log_to[0] = 0;
            bool up = wait_answer("180", "gpu0r") && wait_owner("180\n", 5000) && M->holder == p180;
            snprintf(log_to, sizeof(log_to), "%s", l181);
            pid_t p181 = spawn("181", "gpu0r", 2, false);
            log_to[0] = 0;
            up = wait_answer("181", "gpu0r") && up;
            pid_t p182 = -1, pa2 = -1;
            if (v < 3) { p182 = spawn("182", "gpu0r", 2, false); up = wait_answer("182", "gpu0r") && up; }
            else { pa2 = spawn("180", "gpu0s", 2, false); up = wait_answer("180", "gpu0s") && up; }   /* 180's 2nd socket */
            const bool origin = owner_origin_state("180", p180);
            rep[0] = 0;
            if (v == 0 || v == 2) {
                /* d: 181 accepts the re-offer's take and stays in its mode set (latched) past the re-offer's bound;
                 * f (control): released at once, within the bound.  Then 181's mode set is refused, its DROP_MASTER
                 * succeeds ("err clean:") */
                latch_arm(p181, KP_LATCH_SETCRTC);
                M->refuse_setcrtc = p180;
                request_within("180", "panel take", rep, sizeof(rep), 8000);
                const bool entered = latch_wait_entered(8000);
                const bool pending = v == 0 && log_has(l180, "re-offer from 180: pending", 8000);
                const bool quiet182 = ev_find(0, 'S', p182) < 0 && ev_find(0, 's', p182) < 0 && M->holder == p181;
                M->refuse_setcrtc = p181;
                latch_open();
                for (double t0 = now_ms(); now_ms() - t0 < 8000 && M->holder != p182; usleep(20000)) {}
                const bool took182 = M->holder == p182 && ev_count(0, 'S', p182) == 1 && wait_owner("182\n", 2000);
                const bool freed181 = ev_find(0, 'D', p181) >= 0;
                const bool one = !log_has(l181, "re-offer to the seat ring", 500);   /* 181 did not go on as well */
                if (v == 0)
                    check(up && origin && !strncmp(rep, "err ", 4) && entered && pending && quiet182 && freed181 &&
                          took182 && one,
                          "%s the re-offer's target 181 accepted and was still in its mode set when the re-offer's bound "
                          "ended (setup %d, owner-origin %d, 180's take '%s', 181 latched %d, 180's log: re-offer pending "
                          "%d); 182 not asked meanwhile %d; 181 then refused and dropped master %d: 182 took %d (master %d, "
                          "182 is %d, display-owner '%s'), only one party went on (181's log names no re-offer) %d",
                          name[v], up, origin, rep, entered, pending, quiet182, freed181, took182, M->holder, p182,
                          owner(), one);
                else
                    check(up && origin && !strncmp(rep, "err ", 4) && entered && freed181 && took182 && one &&
                          log_has(l180, "re-offer from 180: ok 182 has the panel", 2000),
                          "%s 181 failed clean within the re-offer's bound (setup %d, owner-origin %d, 180's take '%s', 181 "
                          "latched %d, dropped %d): the re-offer's own call went on - 182 took %d (master %d, display-owner "
                          "'%s'), 181 did not go on as well %d", name[v], up, origin, rep, entered, freed181, took182,
                          M->holder, owner(), one);
                latch_arm(-1, KP_LATCH_NONE);
            } else if (v == 1) {
                /* e: a requester (as a failover) that stays for the outcome of its "take notify" to the owner-origin 180 */
                char path[400];
                snprintf(path, sizeof(path), "%s/180-gpu0r/control.sock", dir);
                M->refuse_setcrtc = p180;
                bool acc = false;
                const int q = panel_take_notify(path, 2000, 8000, rep, sizeof(rep), &acc);
                for (double t0 = now_ms(); now_ms() - t0 < 6000 && M->holder != p181; usleep(20000)) {}
                const bool took181 = M->holder == p181 && ev_find(0, 'S', p181) >= 0 && wait_owner("181\n", 2000);
                check(up && origin && acc && q == PANEL_TAKE_PENDING && !strncmp(rep, "err ", 4) &&
                      strncmp(rep, "err clean:", 10) && took181 && log_has(l180, "re-offer", 0),
                      "%s the owner-origin 180's notified take failed; its requester stayed for the outcome: answered "
                      "not clean (%d: accepted %d, '%s': the requester does not go on), the owner re-offered - 181 took %d "
                      "(master %d, display-owner '%s')", name[v], q, acc, rep, took181, M->holder, owner());
            } else {
                /* h: 180's failed take paused right after its DROP_MASTER; meanwhile 180's other instance (the same id,
                 * socket 180-gpu0s) takes the panel and records itself; then 180 goes on */
                char path[400], a2[PANEL_REPLY_MAX] = "", side[64];
                snprintf(path, sizeof(path), "%s/180-gpu0r/control.sock", dir);
                latch_arm(p180, KP_LATCH_DROP_DONE);
                M->refuse_setcrtc = p180;
                int fd = send_only(path, "panel take");
                const bool entered = latch_wait_entered(8000) && M->holder == -1;
                snprintf(path, sizeof(path), "%s/180-gpu0s/control.sock", dir);
                panel_request(path, "panel take", a2, sizeof(a2), 8000);
                snprintf(side, sizeof(side), "180 %ld\n", (long)pa2);
                const bool a2rec = M->holder == pa2 && !strcmp(owner(), "180\n") && !strcmp(owner_pid_line(), side);
                latch_open();
                read_reply(fd, rep, sizeof(rep), 8000);
                const bool ended = log_has(l180, "re-offer from 180:", 8000);
                const bool kept = !strcmp(owner(), "180\n") && !strcmp(owner_pid_line(), side) && M->holder == pa2;
                const bool none181 = ev_find(0, 'S', p181) < 0 && ev_find(0, 's', p181) < 0;
                check(up && origin && entered && !strncmp(a2, "ok taken", 8) && a2rec && !strncmp(rep, "err ", 4) &&
                      ended && kept && none181,
                      "%s 180's failed take dropped master (latched %d); its same-id instance took the panel ('%s', "
                      "recorded with its pid %d); 180's take '%s', its re-offer ended %d: the record still names the "
                      "newer owner %d (display-owner '%s', sidecar '%s', master %d, it is %d), no ring guest asked %d "
                      "(setup %d, owner-origin %d)", name[v], entered, a2, a2rec, rep, ended, kept, owner(),
                      owner_pid_line(), M->holder, pa2, none181, up, origin);
                latch_arm(-1, KP_LATCH_NONE);
            }
            M->refuse_setcrtc = -1;
            /* the instances without the panel first, its holder last (its exit's failover finds nobody else) */
            pid_t all[] = { p180, p181, p182, pa2 };
            for (int pass = 0; pass < 2; pass++)
                for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
                    if (all[i] > 0 && (pass == 1) == (M->holder == all[i])) { kill(all[i], SIGTERM); reap(all[i], false); all[i] = -1; }
            wait_owner("none\n", 6000);
            panel_owner_write(owner_file, NULL);
        }
        unlink(ringf);
    }

    /* PH-63i..k (D-PANEL-REOFFER R3, audit HOLD 20261208T174321Z).  Finding 1: a resumed re-offer must not ask again a
     * candidate its first bounded call already passed (181 failed clean there), nor ask the next one (183) while the
     * pending target (182) may still take.  Finding 2: a re-offer whose first answer did not come in time (its thread
     * delayed across the deadline after the whole request was sent) still owns the request: the target's "accepted" and
     * terminal, coalesced (j) or split (k), are read and the re-offer goes on (182 takes); the target, whose terminal
     * reached a connected requester, does not re-offer as well.  180 in PH-63's owner-origin state, its take's present
     * refused; no previous owner (the history removed): the candidates are the ring's order after 180 */
    {
        char ringf[320], l180[400], l181[400], rep[PANEL_REPLY_MAX], st[PANEL_REPLY_MAX];
        snprintf(ringf, sizeof(ringf), "%s/ring", dir);
        panel_owner_write(owner_file, NULL);
        for (int v = 0; v < 3; v++) {
            static const char *const name[] = { "PH-63i", "PH-63j", "PH-63k" };
            put_text(ringf, v == 0 ? "guests: 180 181 182 183\n" : "guests: 180 181 182\n");
            char hist[400];
            snprintf(hist, sizeof(hist), "%s.history", owner_file);
            unlink(hist);
            M->nev = 0;
            snprintf(l180, sizeof(l180), "%s/180-ph63%c.log", dir, "ijk"[v]);
            snprintf(l181, sizeof(l181), "%s/181-ph63%c.log", dir, "ijk"[v]);
            snprintf(log_to, sizeof(log_to), "%s", l180);
            pid_t p180 = spawn("180", "gpu0r", 1, true);
            log_to[0] = 0;
            bool up = wait_answer("180", "gpu0r") && wait_owner("180\n", 5000) && M->holder == p180;
            snprintf(log_to, sizeof(log_to), "%s", l181);
            pid_t p181 = spawn("181", "gpu0r", 2, false);
            log_to[0] = 0;
            up = wait_answer("181", "gpu0r") && up;
            pid_t p182 = spawn("182", "gpu0r", 2, false), p183 = -1;
            up = wait_answer("182", "gpu0r") && up;
            if (v == 0) { p183 = spawn("183", "gpu0r", 2, false); up = wait_answer("183", "gpu0r") && up; }
            const bool origin = owner_origin_state("180", p180);
            rep[0] = st[0] = 0;
            if (v == 0) {
                /* 181's SET_MASTER refused (its take fails clean at once, within the first call); 182 accepts and stays
                 * in its mode set (latched) past the bound; then its mode set is refused, its DROP_MASTER succeeds */
                M->refuse_set = p181; M->refuse_set_errno = EACCES;
                latch_arm(p182, KP_LATCH_SETCRTC);
                M->refuse_setcrtc = p180;
                request_within("180", "panel take", rep, sizeof(rep), 8000);
                const bool entered = latch_wait_entered(8000);
                const bool pending = log_has(l180, "re-offer from 180: pending", 8000);
                const bool b_once = ev_count(0, 's', p181) == 1;
                const bool quiet183 = ev_find(0, 'S', p183) < 0 && ev_find(0, 's', p183) < 0 && M->holder == p182;
                M->refuse_setcrtc = p182;
                latch_open();
                for (double t0 = now_ms(); now_ms() - t0 < 8000 && M->holder != p183; usleep(20000)) {}
                const bool took183 = M->holder == p183 && ev_count(0, 'S', p183) == 1 && wait_owner("183\n", 2000);
                const bool freed182 = ev_find(0, 'D', p182) >= 0;
                const int asked181 = ev_count(0, 's', p181) + ev_count(0, 'S', p181);
                check(up && origin && !strncmp(rep, "err ", 4) && b_once && entered && pending && quiet183 && freed182 &&
                      took183 && asked181 == 1,
                      "%s 181 failed clean within the re-offer's first call (%d), 182 accepted and was still in its mode "
                      "set at the bound (latched %d, 180's log: pending %d), 183 not asked meanwhile %d; 182 then failed "
                      "clean (dropped %d): 183 took %d (master %d, 183 is %d, display-owner '%s') and 181 was asked "
                      "%d time(s) in all (1: the resumed re-offer did not ask it again) (setup %d, owner-origin %d, 180's "
                      "take '%s')", name[v], b_once, entered, pending, quiet183, freed182, took183, M->holder, p183,
                      owner(), asked181, up, origin, rep);
                latch_arm(-1, KP_LATCH_NONE);
                M->refuse_set = -1;
            } else {
                /* 180's re-offer thread held after its whole "take notify" to 181 went, before its first read.  j: 181's
                 * SET_MASTER refused (it answers "accepted" and "err clean:" at once, both waiting in the socket); k:
                 * 181 accepts and stays in its mode set (latched) until after 180's thread went on, then fails clean */
                __atomic_store_n(&send_gate->release, 0, __ATOMIC_SEQ_CST);
                __atomic_store_n(&send_gate->entered, 0, __ATOMIC_SEQ_CST);
                send_gate->target_pid = p180;
                __atomic_store_n(&send_gate->armed, 1, __ATOMIC_SEQ_CST);
                if (v == 1) { M->refuse_set = p181; M->refuse_set_errno = EACCES; }
                else latch_arm(p181, KP_LATCH_SETCRTC);
                M->refuse_setcrtc = p180;
                request_within("180", "panel take", rep, sizeof(rep), 8000);
                bool gated = false;
                for (double t0 = now_ms(); now_ms() - t0 < 8000 && !gated; usleep(5000))
                    gated = __atomic_load_n(&send_gate->entered, __ATOMIC_SEQ_CST);
                const double tg = now_ms();
                /* 180's main loop answers while its re-offer's thread is held */
                const double ts = now_ms();
                const bool answered = request_within("180", "panel status", st, sizeof(st), 1000) && now_ms() - ts < 1000;
                bool b_state = false;
                if (v == 1)
                    for (double t0 = now_ms(); now_ms() - t0 < 3000 && !b_state; usleep(5000)) b_state = ev_find(0, 's', p181) >= 0;
                else b_state = latch_wait_entered(3000);
                while (now_ms() - tg < PANEL_FAILOVER_ACCEPT_MS + 500) usleep(10000);   /* past the first deadline */
                M->refuse_setcrtc = v == 2 ? p181 : -1;
                __atomic_store_n(&send_gate->release, 1, __ATOMIC_SEQ_CST);
                if (v == 2) {
                    usleep(300000);                 /* 180's thread has gone on and returned while 181 still takes */
                    latch_open();
                }
                for (double t0 = now_ms(); now_ms() - t0 < 8000 && M->holder != p182; usleep(20000)) {}
                const bool took182 = M->holder == p182 && ev_count(0, 'S', p182) == 1 && wait_owner("182\n", 2000);
                const bool free181 = v == 1 ? ev_count(0, 's', p181) == 1 && ev_find(0, 'S', p181) < 0
                                            : ev_count(0, 'S', p181) == 1 && ev_find(0, 'D', p181) >= 0;
                const bool one = !log_has(l181, "re-offer to the seat ring", 500) &&
                                 !log_has(l181, "its requester went before the outcome", 0);
                check(up && origin && !strncmp(rep, "err ", 4) && gated && answered && b_state && took182 && free181 &&
                      one,
                      "%s 180's re-offer held after its whole take request to 181, past the first answer's deadline "
                      "(held %d; 180's main loop answered '%s' %d); 181 %s meanwhile %d; then: 182 took %d (master %d, "
                      "182 is %d, display-owner '%s'), 181 ended free %d, 181 did not re-offer as well %d (setup %d, "
                      "owner-origin %d, 180's take '%s')", name[v], gated, st, answered,
                      v == 1 ? "failed clean (its lines coalesced)" : "was in its mode set (its lines split)", b_state,
                      took182, M->holder, p182, owner(), free181, one, up, origin, rep);
                send_gate->target_pid = 0;
                __atomic_store_n(&send_gate->armed, 0, __ATOMIC_SEQ_CST);
                __atomic_store_n(&send_gate->release, 1, __ATOMIC_SEQ_CST);
                latch_arm(-1, KP_LATCH_NONE);
                M->refuse_set = -1;
            }
            M->refuse_setcrtc = -1;
            pid_t all[] = { p180, p181, p182, p183 };
            for (int pass = 0; pass < 2; pass++)
                for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
                    if (all[i] > 0 && (pass == 1) == (M->holder == all[i])) { kill(all[i], SIGTERM); reap(all[i], false); all[i] = -1; }
            wait_owner("none\n", 6000);
            panel_owner_write(owner_file, NULL);
        }
        unlink(ringf);
    }

    /* PH-63l..n (D-PANEL-REOFFER R4, audit HOLD 20261209T071307Z): the mixed-version fallback when the usage line is
     * read late.  181, the previous owner (history 180 181 once 180 owns), is an instance of the previous protocol
     * (old_proxy2 in front of the real 981); 182 a ring guest after it.  PH-63j/k's gate holds 180's re-offer thread
     * after its whole "panel take notify" went to 181, past the first answer's deadline; 181's usage line is read by the
     * watcher.  Then 181 is asked once with the legacy "panel take" before anyone else, its outcome classified as PO-19's:
     * l answered "ok taken" (981 takes, 182 not asked), m sent and never answered (pending: nobody else is asked, the
     * panel stays free), n "err busy: a panel release is under way" (no take began: 182 is asked and takes) */
    {
        char ringf[320], hist[400], l180[400], rep[PANEL_REPLY_MAX], real981[400], old181[400];
        snprintf(ringf, sizeof(ringf), "%s/ring", dir);
        snprintf(hist, sizeof(hist), "%s.history", owner_file);
        snprintf(real981, sizeof(real981), "%s/981-gpu0r/control.sock", dir);
        snprintf(old181, sizeof(old181), "%s/181-old/control.sock", dir);
        panel_owner_write(owner_file, NULL);
        for (int v = 0; v < 3; v++) {
            static const char *const name[] = { "PH-63l", "PH-63m", "PH-63n" };
            put_text(ringf, "guests: 180 181 182\n");
            put_text(hist, "181\n");
            M->nev = 0;
            proxy_cnt[0] = proxy_cnt[1] = 0;
            snprintf(l180, sizeof(l180), "%s/180-ph63%c.log", dir, "lmn"[v]);
            snprintf(log_to, sizeof(log_to), "%s", l180);
            pid_t p180 = spawn("180", "gpu0r", 1, true);
            log_to[0] = 0;
            bool up = wait_answer("180", "gpu0r") && wait_owner("180\n", 5000) && M->holder == p180;
            pid_t p981 = spawn("981", "gpu0r", 2, false);
            up = wait_answer("981", "gpu0r") && up;
            pid_t p182 = spawn("182", "gpu0r", 2, false);
            up = wait_answer("182", "gpu0r") && up;
            unlink(old181);
            pid_t pp181 = old_proxy2(old181, real981, v);
            const bool origin = owner_origin_state("180", p180);
            rep[0] = 0;
            __atomic_store_n(&send_gate->release, 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&send_gate->entered, 0, __ATOMIC_SEQ_CST);
            send_gate->target_pid = p180;
            __atomic_store_n(&send_gate->armed, 1, __ATOMIC_SEQ_CST);
            M->refuse_setcrtc = p180;
            request_within("180", "panel take", rep, sizeof(rep), 8000);
            bool gated = false;
            for (double t0 = now_ms(); now_ms() - t0 < 8000 && !gated; usleep(5000))
                gated = __atomic_load_n(&send_gate->entered, __ATOMIC_SEQ_CST);
            const double tg = now_ms();
            while (now_ms() - tg < PANEL_FAILOVER_ACCEPT_MS + 500) usleep(10000);   /* past the first deadline */
            M->refuse_setcrtc = -1;
            __atomic_store_n(&send_gate->release, 1, __ATOMIC_SEQ_CST);
            bool ok = false;
            char what[400] = "";
            const pid_t want = v == 0 ? p981 : v == 2 ? p182 : -1;
            if (v != 1) {
                for (double t0 = now_ms(); now_ms() - t0 < 8000 && M->holder != want; usleep(20000)) {}
                const bool took = M->holder == want && ev_count(0, 'S', want) == 1 &&
                                  wait_owner(v == 0 ? "981\n" : "182\n", 2000);
                const bool other = v == 0 ? ev_find(0, 'S', p182) < 0 && ev_find(0, 's', p182) < 0
                                          : ev_find(0, 'S', p981) < 0 && ev_find(0, 's', p981) < 0;
                ok = took && other;
                snprintf(what, sizeof(what), "%s took %d (master %d, %s is %d, display-owner '%s'); %s not asked %d",
                         v == 0 ? "981 (behind 181)" : "182", took, M->holder, v == 0 ? "981" : "182", want, owner(),
                         v == 0 ? "182" : "981", other);
            } else {
                const bool pend = log_has(l180, "pending: the legacy take of 181", 8000);
                usleep(1000000);
                const bool quiet = ev_find(0, 'S', p182) < 0 && ev_find(0, 's', p182) < 0 && ev_find(0, 'S', p981) < 0 &&
                                   M->holder == -1 && !strcmp(owner(), "none\n");
                ok = pend && quiet;
                snprintf(what, sizeof(what), "180's log: pending, the legacy take of 181 unanswered %d; nobody else asked, "
                         "the panel free %d (master %d, display-owner '%s')", pend, quiet, M->holder, owner());
            }
            const int nn = __atomic_load_n(&proxy_cnt[0], __ATOMIC_SEQ_CST), nl = __atomic_load_n(&proxy_cnt[1], __ATOMIC_SEQ_CST);
            check(up && origin && !strncmp(rep, "err ", 4) && gated && ok && nn == 1 && nl == 1,
                  "%s 180's re-offer held after its whole take request to 181 (an instance without \"take notify\"), past "
                  "the first answer's deadline (held %d): its late usage line, then one legacy take of 181 before anyone "
                  "else: %s; 181 read %d notify and %d legacy take(s) (want 1 each) (setup %d, owner-origin %d, 180's "
                  "take '%s')", name[v], gated, what, nn, nl, up, origin, rep);
            send_gate->target_pid = 0;
            __atomic_store_n(&send_gate->armed, 0, __ATOMIC_SEQ_CST);
            __atomic_store_n(&send_gate->release, 1, __ATOMIC_SEQ_CST);
            kill(pp181, SIGKILL); waitpid(pp181, NULL, 0);
            unlink(old181);
            pid_t all[] = { p180, p981, p182 };
            for (int pass = 0; pass < 2; pass++)
                for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++)
                    if (all[i] > 0 && (pass == 1) == (M->holder == all[i])) { kill(all[i], SIGTERM); reap(all[i], false); all[i] = -1; }
            wait_owner("none\n", 6000);
            panel_owner_write(owner_file, NULL);
            unlink(hist);
        }
        unlink(ringf);
    }

    printf("%u checks, %u failed\n", checks, failures);
    rm_test_dir();
    return failures ? 1 : 0;
}
