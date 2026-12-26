/* disp-follow: the per-connector display process of a VM (<vmid>-disp<k>, lane L118 U4).
 *
 * An extra host monitor (a connector of the panel's card other than the panel) goes to the guest that owns the panel and
 * moves with it (owner request 2026-12-07; design apple-virgl analysis/20261207-L118-HOST-EXTRA-DISPLAYS-FOLLOW-GUEST.md
 * section 4.3).  One process per VM per connector: it is active while display-owner names its VM (the v-aux rule), it
 * watches the connector's hotplug (NETLINK_KOBJECT_UEVENT, HOTPLUG=1 on its card, then the sysfs status; a 1 s poll
 * as fallback), and it drives the connector only through a DRM lease from its own VM's gpu0r (U5: "panel lease").
 *
 * The rule, at every step (disp_step):
 *   - active and connected, no lease: "panel lease <connector>" on its gpu0r's control socket; a refusal is retried
 *     every 20 ms for 3 s, then every 1 s (the v-aux policy) - status waiting-lease;
 *   - lease held, not attached: a forced probe as lessee (GETCONNECTOR with count_modes 0: the lessee is master while
 *     its lessor is) gives the modes, the physical size and the EDID; no mode: status probe-empty, retried on the next
 *     hotplug event or the paced re-probe (U4 R5); else "display <k> attach ..." (below) on the gpu0r - "ok": status
 *     attached; "err no-slot":
 *     status no-slot, the lease closed, logged once, nothing more until the owner or the connection changes; any other
 *     refusal: status attach-refused, the lease closed, retried at the next change or hotplug event;
 *   - inactive: "display <k> detach" if attached (the guest sees a real disconnect), then the lease is closed (status
 *     idle).  U4 lit nothing on the leased CRTC; U6b-2's frames do, so every lease close puts it off first (the lease
 *     close, below);
 *   - D-DISP-HPD-SLEEP-01 F-A (owner ruling 2026-12-26 «1 - A», replacing L118 4.3's "disconnected: detach"): active
 *     and disconnected while attached: NO detach - the guest display stays attached (the reference host changes a
 *     guest display only at its client's request: PG detachDisplay:port: only from -[_PGDisplay unplug]/dealloc; the VZ
 *     VM service unplugs only in its client's remove and reconfigure handlers and has no physical-display input); its
 *     frames stop and the lease is closed (status attached).  Connected again: lease and probe as usual; the same
 *     attach line is the same display (no guest event), another one is a "display <k> detach" and "display <k> attach"
 *     back to back in that pass (the reference's reconfigure shape).  Disconnected while not attached, or with a detach
 *     owed: as inactive.
 *   U4 R2 (QMAC 20261207T163236Z):
 *   - a held lease is checked at every active pass (GET_LEASE lists its objects; a revoked lease, or one whose owner is
 *     no longer the device's master, does not): a lost lease is closed and acquired again, probed and attached again,
 *     even though display-owner still names this VM (the gpu0r gave the panel up and took it again between passes,
 *     restarted, or was replaced);
 *   - a detach is owed until it is acknowledged ("ok ..." or "err not-attached"): a refused or unanswered one is retried
 *     at every pass, and nothing is attached before it is acknowledged; an attach that got no answer (the gpu0r may have
 *     applied it) and the attach of a lost lease owe one too.  What happens to the lease meanwhile is decided by the
 *     lease state AT EACH PASS (U4 R6, the state machine below), not when the detach became owed.
 *   U4 R5 (QMAC 20261207T175527Z): probe-empty with a held lease is probed again every DISP_REPROBE_MS, event or not
 *     (the no-uevent status poll has no event for a connector that stays connected while its modes appear).
 *
 * U4 R6 (QMAC 20261207T182431Z; lane L124): the state machine.  Every pass re-evaluates, in this order:
 *   1. activity: active (display-owner names this VM) and connected, or not;
 *   2. the lease NOW (active only, at every pass, whatever is owed): none (no fd), held (GET_LEASE lists objects),
 *      lost (an empty list, or EACCES: not current master), unknown (any other failed query);
 *   3. the obligation: nothing; an owed detach (from an uncertain attach, a lost lease while attached, a refused or
 *      unanswered detach); attached;
 *   4. the reply of each request the pass makes, in order: an owed detach, then "panel lease", then "display <k> attach",
 *      each only after the one before it succeeded (one pass may make all three): ok / err-kind / malformed / timeout /
 *      transport or no reply.
 *   Inactive, or disconnected while not held by F-A (above): an attach becomes an owed detach; the owed detach is sent (acknowledged: cleared; any
 *     other outcome: still owed, retried at every inactive pass); the lease is closed after that attempt; idle.  A
 *     reactivation attaches nothing before the owed detach is acknowledged.
 *   Active, lease lost: the fd is closed in that pass, whatever is owed; an attach becomes an owed detach.
 *   Active, then (whatever the lease state, lost included) an owed detach is sent first:
 *     acknowledged: cleared; the pass goes on;
 *     any other outcome: still owed; the pass ends: no lease request, probe or attach (the fd is kept if the lease is
 *     held or unknown, it was closed above if lost, there is none if none); blocked (below).
 *   Active, lease unknown: the pass ends here (fd, state and an unacted hotplug event kept); blocked, measured from the
 *     failed query.
 *   Active, nothing owed: no-slot waits for a change of owner or connection; attach-refused waits for a hotplug event;
 *     attached: nothing; no lease: "panel lease" (granted with a descriptor: held, probe due; any other outcome:
 *     waiting-lease); held, not attached: probe when due (a fresh lease, a hotplug event, or the paced re-probe of
 *     probe-empty; a probe that cannot allocate its state does not run: blocked, what made it due kept, U4 R7), then
 *     "display <k> attach" (ok: attached; "err no-slot": no-slot, lease closed; other err:
 *     attach-refused, lease closed; malformed, timeout, transport or no reply: uncertain: the lease kept, a detach owed,
 *     the probe due again after its acknowledgement).
 *   Exit (disp_free): as inactive, under one monotonic exit deadline (DISP_EXIT_MS by default) that bounds the first
 *     detach attempt, its retries and their pauses; the lease is closed after the first attempt.
 * Deadlines, each read from the schedule clock (cfg.clock_ms, CLOCK_MONOTONIC by default) at the event it measures:
 *   the lease retry: DISP_RETRY_FAST_MS after a refusal, DISP_RETRY_SLOW_MS once DISP_RETRY_FAST_FOR_MS have passed
 *     since the first refusal of the attempt (both read when the refusal arrives);
 *   the paced re-probe: DISP_REPROBE_MS after an empty probe returned (read when it returned); a hotplug event probes at
 *     once;
 *   U4 R7 (QMAC 20261207T184945Z), a blocked pass: one that ends without acting on what is due (an unknown lease, an
 *     unacknowledged owed detach, a probe that could not allocate its state) keeps it due (an overdue re-probe, a fresh
 *     lease's probe, a hotplug event) and the next pass is DISP_POLL_MS after the outcome that stopped it (read when that
 *     outcome arrived); disp_next_ms then reports that time, never an elapsed deadline the pass could not act on;
 *   U4 R8 (QMAC 20261207T191124Z), the loop: every pass, the inactive one included, decides its own blocked retry (an
 *     owed detach still refused on an inactive pass is retried DISP_POLL_MS after that attempt; no earlier pass's retry
 *     survives a pass), and at its end fixes when the next pass is due.  U4 R9 (QMAC 20261207T192340Z): the earliest
 *     pending deadline: the blocked retry (which replaces the others), else the lease retry and the paced re-probe; and
 *     the status poll DISP_POLL_MS after the pass, the only spacing, when nothing is due sooner.  A deadline already
 *     due at the pass's end (it came due while the pass ran: a slow request, preemption) makes the next pass due at
 *     once, and that pass acts on it.  The loop runs a pass only then, or at once for a relevant hotplug event
 *     (disp_wakeup): an unrelated wakeup keeps the schedule.  Every deadline is set at least DISP_RETRY_FAST_MS after
 *     the event that set it, so without hotplug events there are at most 1000 / DISP_RETRY_FAST_MS + 1 passes in any
 *     rolling second;
 *   the request bound (DISP_REQUEST_MS, panel_request's one deadline from the request's start) and the exit deadline
 *     (from disp_free's start) bound real waits and use CLOCK_MONOTONIC.
 *   U4 R4 (QMAC 20261207T173754Z): an unknown lease observation changes nothing that pass (no probe, attach, lease
 *     request or close); an owed detach is still retried first (precedence: it only removes a state); a hotplug event a
 *     pass does not act on is kept for the next one; an attach answered with neither "ok..." nor "err ..." is uncertain
 *     like an unanswered one.  panel_request checks its one monotonic deadline at every write and read iteration.
 *   U4 R3 (QMAC 20261207T172726Z): only an empty GET_LEASE list or EACCES (not current master) is a lost lease; any
 *     other failed query (libdrm's allocation or ioctl failure) keeps the lease and asks again at the next pass.  At
 *     exit (disp_free) one monotonic deadline (exit_budget_ms, default DISP_EXIT_MS) bounds the first detach attempt and
 *     its retries, every request capped by what is left; an owed detach still unacknowledged then is logged.
 *   L118 U6b-2 (DISP-SLOT-SCANOUT-01): the lease close.  qdev-disp scans its guest display slot's frames out on the
 *     leased CRTC, so every close of the lessee's fd is, in this order:
 *       1. cfg.lease_closing(ctx, lfd, crtc): whatever uses the fd stops (qdev-disp: the frames, then the lessee sink,
 *          whose close puts the CRTC off itself when it lit it);
 *       2. the leased CRTC off on the lessee's fd (SETCRTC fb 0 on the CRTC the grant named, "ok lease <lessee>
 *          connector <name> crtc <id>", else the lessee's one CRTC); a refused off (EACCES: the lessee is no longer
 *          current master; ENOENT: the lease was revoked) is logged and the close goes on: the lessor's lease end
 *          (qdev-host U5 kms_release / lease_reconcile: off, revoke, off) owes its own off;
 *       3. close(lfd).
 *     The sites: deactivation, disconnection and exit (go_idle), a lost lease, the "err no-slot" and the refused attach.
 *
 * D-L165-SLOT-REPLAY-REFUSED-HOST-STATE (lane L165): a gpu0r whose device is stopped but recoverable may keep an attach
 * and answer "ok kept <k> <n> mode(s)" (display-verb.h): status attach-kept.  It counts as attached for every removal
 * rule above (deactivation, disconnection, a lost lease, exit: a detach owed; the gpu0r's detach withdraws it).  At
 * each active pass while kept (the status poll), "display <k> status": "ok status <k> pending" no change; "attached":
 * attached; "refused": the refused-attach terminal (attach-refused, the lease close, retried at the next hotplug
 * event); "none" (no outcome held): the uncertain-attach terminal (a detach owed, then probed and attached again); any
 * other reply, a timeout or no reply: no change, the pass blocked (U4 R7).  A hotplug event while kept is not acted on,
 * as while attached.
 *
 * The gpu0r side of "display <k> attach|detach" is U6; this file fixes the client's lines:
 *   display <k> attach <W>x<H>@<Hz>[,<W>x<H>@<Hz>...] [mm=<W>x<H>] [serial=<n>] [name=<percent-encoded>]
 *     the guest modes (refresh in Hz, "%.6f"), preferred first; mm from the connector; serial and name from the EDID
 *     (bytes 12..15 little-endian; the product name descriptor 0xFC); answered "ok ..." or "err <reason>"
 *   display <k> detach      answered "ok ..." or "err <reason>"; "err not-attached" (the slot holds no attach) counts
 *     as acknowledged
 * The guest mode list: the connector's modes without interlace or doublescan, the preferred one first, entries equal
 * at the page's precision (w, h, floor(Hz * 65536 + 0.5)) dropped (transferred from the UD2-W7H kms-bind provider,
 * qdev-host 61b532e).
 *
 * No GLib here: the binary (qdev-disp.c) runs it from its GLib main loop (L118 U6b-2), every wakeup through disp_wakeup
 * (the next-pass timer at disp_next_ms(), a relevant hotplug event at once).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DISP_FOLLOW_H
#define DISP_FOLLOW_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define DISP_MAX_MODES 128            /* QMU_DISPLAY_MODE_LIST_MAX */
#define DISP_RETRY_FAST_MS 20         /* v-aux: a contended resource is retried every 20 ms ... */
#define DISP_RETRY_FAST_FOR_MS 3000   /* ... for 3 s ... */
#define DISP_RETRY_SLOW_MS 1000       /* ... then every 1 s */
#define DISP_POLL_MS 250              /* display-owner and the connector status are read at least this often */
#define DISP_REQUEST_MS 1000          /* the bound of one control request */

typedef struct {
    const char *vmid;                 /* this VM's panel id (display-owner names it while the VM has the panel) */
    const char *connector;            /* the kernel connector name, e.g. "HDMI-A-1" */
    const char *card;                 /* the card's sysfs name, e.g. "card2" */
    const char *control;              /* this VM's gpu0r control socket */
    unsigned slot;                    /* the guest display port k (>= 1) */
    const char *owner_file;           /* display-owner (panel_owner_file()) */
    const char *sysfs_root;           /* "/sys" (a test's directory) */
    unsigned exit_budget_ms;          /* U4 R3: disp_free's whole budget for an owed detach; 0 = DISP_EXIT_MS */
    /* U4 R6: the schedule clock, monotonic milliseconds, read at every event a schedule deadline measures (NULL:
     * CLOCK_MONOTONIC).  The request and exit bounds, which bound real waits, always use CLOCK_MONOTONIC. */
    double (*clock_ms)(void *ctx);
    void *clock_ctx;
    /* L118 U6b-2: called at every lease close, first (see "the lease close" above): whatever uses the lessee's fd lfd
     * (qdev-disp's frames and lessee sink) stops; crtc is the leased CRTC (0: none known).  NULL: nothing to stop. */
    void (*lease_closing)(void *ctx, int lfd, uint32_t crtc);
    void *lease_ctx;
} disp_cfg_t;
#define DISP_EXIT_MS 3000             /* U4 R3: the v-aux fast window, as one monotonic deadline at exit */
#define DISP_REPROBE_MS 1000          /* U4 R5: probe-empty with a lease is probed again at this pace, event or not */

typedef enum { DISP_IDLE, DISP_WAITING_LEASE, DISP_PROBE_EMPTY, DISP_ATTACHED, DISP_NO_SLOT, DISP_ATTACH_REFUSED,
               DISP_ATTACH_KEPT } disp_status_t;

typedef struct disp disp_t;
disp_t *disp_new(const disp_cfg_t *cfg);
/* "display <k> detach" if attached, then the lease closed */
void disp_free(disp_t *d);
/* One pass of the state machine above.  hotplug: a hotplug event of this card arrived since the last pass (a
 * probe-empty or attach-refused state is retried).  U4 R6: the pass reads the schedule clock itself, at each decision
 * and at each event a deadline measures (no caller-sampled time).  Returns the status after the pass. */
disp_status_t disp_step(disp_t *d, bool hotplug);
/* the milliseconds until the next pass is due on the schedule clock (DISP_POLL_MS at most; a lease retry or a paced
 * re-probe may be sooner; U4 R7: after a blocked pass, its retry deadline).  U4 R8/R9: the due time is fixed at the
 * end of every pass (the earliest pending deadline, else the status poll); 0 only when a pending deadline is due:
 * one that came due while the last pass ran, or once the wait has elapsed. */
int disp_next_ms(const disp_t *d);
/* U4 R8 (QMAC 20261207T191124Z): the follower loop's rule for one wakeup of qdev-disp's poll; hotplug: a relevant
 * hotplug event (disp_uevent_is_hotplug) woke it.  Invariant: no pass runs before disp_next_ms() has elapsed, except
 * for a relevant hotplug event; any other wakeup (an unrelated uevent, a signal interruption) runs none and keeps the
 * schedule.  Returns true when a pass (disp_step) ran. */
bool disp_wakeup(disp_t *d, bool hotplug);
/* A NETLINK_KOBJECT_UEVENT message: true for a "change" of this card in the drm subsystem with HOTPLUG=1. */
bool disp_uevent_is_hotplug(const disp_t *d, const char *msg, size_t len);
disp_status_t disp_status(const disp_t *d);
const char *disp_status_name(disp_status_t s);
int disp_lease_fd(const disp_t *d);   /* the lessee's DRM fd, -1 none */
/* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2: the grant of the lease held now.  serial: 1, 2, ... per disp_t, a new one
 * for every lease granted; lessor_pid / lessor_pidfd: the instance whose control socket answered "ok lease"
 * (panel_request_fd_peer: SO_PEERCRED, SO_PEERPIDFD; -1 unknown / unavailable), the pidfd owned by d and valid only
 * while that lease is held (the cfg.lease_closing hook included).  false: no lease held */
#define DISP_LEASE_GRANT 1
typedef struct { uint64_t serial; pid_t lessor_pid; int lessor_pidfd; } disp_grant_t;
bool disp_lease_grant(const disp_t *d, disp_grant_t *g);
uint32_t disp_lease_crtc(const disp_t *d);   /* U6b-2: the leased CRTC of that fd, 0 none */
#endif
