/* PANEL-HANDOVER-01: one physical panel (a --kms connector) shared by several qdev-host instances.
 *
 * The holder of the panel (the instance that holds DRM master on the --kms card) records itself in the display-owner
 * file, one line "<id>" or "none", written atomically (a temporary file in the same directory, then rename) when it
 * takes the panel, when it releases it and when it exits cleanly.  Other host services (v-aux-seat) read that file;
 * qdev-panelctl moves the panel with the control-socket verbs "panel release" / "panel take" / "panel status".
 *
 * The id is the Proxmox VMID of the instance's VM.  An instance finds the control socket of another id from a
 * template: every "%v" becomes the id, "%%" a "%", and the result is a glob(3) pattern; of the sockets it matches, the
 * one that answers "panel status" with "owner" or "standby" is that id's panel instance.  The default follows the
 * qdev-host unit convention (pve/qdev_pve.py unit_run_dir/device_control): /run/qdev-host/<vmid>-<devid>/control.sock.
 *
 * Overrides (environment): QDEV_PANEL_OWNER_FILE (the display-owner path), QDEV_PANEL_SOCKETS (the template).
 * This module has no GLib dependency (qdev-panelctl links it alone).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PANEL_OWNER_H
#define PANEL_OWNER_H
#include <stdbool.h>
#include <stddef.h>

#define PANEL_OWNER_FILE_DEFAULT "/run/qdev-host/display-owner"
#define PANEL_SOCKETS_DEFAULT    "/run/qdev-host/%v-*/control.sock"
#define PANEL_ID_MAX             32    /* an id is 1..31 characters of [0-9A-Za-z_.-], and never "none" */
#define PANEL_REPLY_MAX          256

/* the environment's override, else the default */
const char *panel_owner_file(void);
const char *panel_sockets_template(void);

bool panel_id_valid(const char *id);

/* The display-owner file: 0 with id[0] = 0 for "none" or a missing file, 0 with the id, -EINVAL for content that is not
 * one valid id or "none" (an optional final newline), else -errno of the read. */
int panel_owner_read(const char *file, char *id, size_t n);
/* Atomic replacement: id (NULL or "" writes "none") into "<dir>/.<name>.<pid>.tmp", mode 0644, then rename over file.
 * 0 or -errno (the temporary file is removed on failure).
 * R2: every writer serializes on flock(LOCK_EX) of the sidecar "<file>.lock" (created 0644), so a clear_if's
 * read-compare-write is one step against any publication; readers (v-aux, panel_owner_read) take no lock.  With an id,
 * the sidecar "<file>.pid" ("<id> <pid>\n", the writer's pid; replaced atomically before the record) tells a live
 * holder that does not answer yet from a stale record (panel_owner_alive); "none" removes it.  The record's own format
 * is unchanged: one line "<vmid>" or "none".
 * R3: the lock is taken with LOCK_NB, polled until a bound (PANEL_OWNER_LOCK_MS, or lock_ms of the _within forms):
 * then -ETIMEDOUT and the record is left alone - no writer waits for it without a bound. */
#define PANEL_OWNER_LOCK_MS 1000
int panel_owner_write(const char *file, const char *id);
int panel_owner_write_within(const char *file, const char *id, int lock_ms);
/* Write "none" only while the file names id (a release or exit must not erase a newer owner): 0 written, 1 the file
 * names another owner or none (left alone), -errno.  Under the lock above. */
int panel_owner_clear_if(const char *file, const char *id);
int panel_owner_clear_if_within(const char *file, const char *id, int lock_ms);
/* D-PANEL-REOFFER R2 (audit HOLD 20261208T165520Z finding 2): the clear of an ownership the caller itself held and
 * relinquished - two instances may share one id (the default "%v-*" template).  Under the lock above: "none" only while
 * the record names id AND its pid sidecar names id with pid (the process that wrote it).  0: the record is "none" (written
 * now, or it already was); 1: left alone - it names another id, or id written by another process, or id without a
 * readable matching sidecar (not provably pid's: never guessed); -errno (-ETIMEDOUT: the lock). */
int panel_owner_clear_own_within(const char *file, const char *id, long pid, int lock_ms);
/* True when "<file>.pid" names id and that process exists (kill 0: 0 or EPERM).  False: no sidecar, another id, or
 * the process is gone (the record is stale). */
bool panel_owner_alive(const char *file, const char *id);

/* Take-present R7 (L124 review F1; coordinator 2026-12-08): the control protocol's interim status line.  qdev-host
 * answers "panel status" with exactly one final line, "owner" or "standby".  While the owner's master may be going
 * (a take's compensating release, or "panel release", past the point where DROP_MASTER may run: qdev-host
 * kx.owner_changing) the final line waits for the transition's outcome; qdev-host then first sends, at once, one or
 * more interim lines that begin with exactly this prefix (the rest is free text, e.g. "waiting: a panel take is under
 * way: the panel's master may be going").  A status reader skips them and reads on to the final line; a one-line
 * reader sees the interim line.  No final status line ever begins with this prefix; no other verb sends it. */
#define PANEL_STATUS_WAITING "waiting: "

/* One command line to a qdev-host control socket and its one reply line (without the newline), bounded by timeout_ms
 * for the whole exchange.  0; -ENOENT / -ECONNREFUSED: no instance listens there (gone); -ETIMEDOUT; else -errno.
 * For "panel status", interim PANEL_STATUS_WAITING lines are skipped: the reply is the final line (within the same
 * bound; -ETIMEDOUT when it does not come in time). */
int panel_request(const char *socket_path, const char *line, char *reply, size_t n, int timeout_ms);
/* L118 U5: panel_request that also receives a file descriptor sent with the reply (SCM_RIGHTS, "panel lease"): *fd is
 * the received descriptor (O_CLOEXEC, the caller closes it) or -1 when the reply carried none; extra descriptors are
 * closed.  Same returns and bound as panel_request; on an error *fd is -1. */
int panel_request_fd(const char *socket_path, const char *line, char *reply, size_t n, int *fd, int timeout_ms);
/* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2: panel_request_fd that also names the instance that answered: *peer_pid the
 * control socket's creator (SO_PEERCRED; -1 unknown) and *peer_pidfd a pidfd of it (SO_PEERPIDFD, O_CLOEXEC, the caller
 * closes it; -1 unavailable).  Either pointer may be NULL.  On an error both are -1 (and the pidfd closed). */
int panel_request_fd_peer(const char *socket_path, const char *line, char *reply, size_t n, int *fd, int timeout_ms,
                          pid_t *peer_pid, int *peer_pidfd);

/* The control socket of id's panel instance (see above).  Take-present R8: a thin wrapper over panel_probe (below) for
 * the existing API and tests; no production caller decides with it.  0 with the path: exactly one socket answered
 * "owner" or "standby"; -EEXIST: two or more answered; -ENOENT: none answers (silent or gone); -ETIMEDOUT: one is
 * waiting (PANEL_STATUS_WAITING, then no final line in time, or a close); -EAGAIN: not every socket was probed
 * (timeout_ms <= 0, more than PANEL_PROBE_MAX); -EINVAL / -ENAMETOOLONG: a bad id or template; -ENOMEM / -EIO: glob.
 * timeout_ms is one deadline for all the sockets, probed concurrently. */
int panel_resolve(const char *tmpl, const char *id, char *path, size_t n, int timeout_ms);

/* take-present R8 (R7 audit HOLD 20261208T145402Z; design _l118_products/take-present-r8/R8-DESIGN-PANEL-PROBE-MATRIX.md
 * rev 2, reviewed by L119): one probe of an id's panel instances that returns its evidence by value, and one decision
 * every production caller switches on (no caller derives liveness from an int, a reply string or the sidecar alone).
 *
 * The probe: every socket matching the template (at most PANEL_PROBE_MAX; further matches are unprobed) is asked
 * "panel status" concurrently - non-blocking connects, one poll - until one absolute deadline, timeout_ms from the
 * call: each socket gets the whole window.  timeout_ms <= 0: no socket is opened (every match unprobed).  A socket is:
 *   ANSWERED  a final line exactly "owner" or "standby" (after any number of PANEL_STATUS_WAITING lines);
 *   WAITING   a PANEL_STATUS_WAITING line, then no final line by the deadline, or a close/reset (reset counted);
 *   DEAF      no complete line: connect EAGAIN (a full backlog), still connecting/sending, connected and silent, a
 *             partial line at the deadline, or a close/reset before any line - silent, not proof of absence;
 *   GONE      no socket file (ENOENT), ECONNREFUSED, a final line other than owner/standby (not a panel instance),
 *             or a line longer than PANEL_REPLY_MAX (read to its newline; never prefix-matched);
 *   UNPROBED  not asked: no time, beyond PANEL_PROBE_MAX, or a local error before the request was sent.
 * Per id, the first row that holds:
 *   ERROR     bad id or template, expanded name too long (cfg: true), or a glob failure (cfg: false); err = -errno
 *   WAITING   >= 1 socket WAITING (whatever else answered)
 *   AMBIGUOUS >= 2 ANSWERED, >= 1 of them "owner"
 *   UNKNOWN   >= 1 socket UNPROBED
 *   ANSWERED  >= 1 ANSWERED (none "owner" when >= 2): owner, answered; path is the single socket when answered == 1
 *             (the first answering one otherwise)
 *   SILENT    >= 1 DEAF, the rest GONE
 *   GONE      every socket GONE, or none matched */
#define PANEL_PROBE_MAX 16
typedef enum { PANEL_SEEN_GONE, PANEL_SEEN_SILENT, PANEL_SEEN_ANSWERED, PANEL_SEEN_WAITING, PANEL_SEEN_AMBIGUOUS,
               PANEL_SEEN_UNKNOWN, PANEL_SEEN_ERROR } panel_seen_t;
typedef struct {
    panel_seen_t seen;
    bool owner;          /* ANSWERED: an "owner" answer */
    bool cfg;            /* ERROR: the id or template (not a transient glob failure) */
    bool reset;          /* WAITING: every waiting socket closed after its interim line */
    int err;             /* ERROR: -errno */
    int sockets, answered, owners, waiting, deaf, gone, unprobed;
    char path[4096];
} panel_probe_t;
panel_probe_t panel_probe(const char *tmpl, const char *id, int timeout_ms);
/* LIVE: ANSWERED.  GONE: proven (every socket GONE, or none matched).  SILENT: no answer, not proven gone.  HOLD:
 * WAITING, AMBIGUOUS, UNKNOWN - no take of or for it, no clear of its record.  ERROR: per caller (input/template). */
typedef enum { PANEL_GONE, PANEL_SILENT, PANEL_LIVE, PANEL_HOLD, PANEL_ERROR } panel_decision_t;
panel_decision_t panel_decide(const panel_probe_t *p);
/* the reason, for messages and logs (WAITING includes strerror(ETIMEDOUT)); buf, or a constant string */
const char *panel_probe_text(const panel_probe_t *p, char *buf, size_t n);

/* The start's take (qdev-host panel_start_take, matrix row C7), as a pure step: one call per iteration with that
 * iteration's probe of the recorded owner (NULL: no probe could start - less than PANEL_START_PROBE_FLOOR_MS left),
 * whether its pid sidecar is live, and the budget left.  RELEASE_TAKE: ask it to release, then take; TAKE: take
 * directly; WAIT: back off and probe again; UNRESOLVED: end standby without a take (a hold was seen and never resolved
 * by an answer or proof of absence, or nothing could be probed); CONFIG: end standby without a take at once (the socket
 * template or id is invalid: logged).  saw_hold is cleared only by LIVE or proven GONE, never by SILENT. */
#define PANEL_START_PROBE_FLOOR_MS 100
typedef struct { bool probed, saw_hold; } panel_start_state_t;
typedef enum { PANEL_START_RELEASE_TAKE, PANEL_START_TAKE, PANEL_START_WAIT, PANEL_START_UNRESOLVED,
               PANEL_START_CONFIG } panel_start_action_t;
panel_start_action_t panel_start_step(panel_start_state_t *s, const panel_probe_t *p, bool sidecar_live, int left_ms);

/* This instance's id: explicit (--panel-id) if given; else the leading digits of the control socket's directory
 * ("/run/qdev-host/102-gpu0r/control.sock" -> "102"); else the digits after "VM" in the VM name ("VM102-gpu0r").
 * 0 with the id, -ENOENT when none can be derived, -EINVAL for an invalid explicit id. */
int panel_id_derive(const char *explicit_id, const char *control_path, const char *vm_name, char *id, size_t n);

/* qdev-panelctl switch: move the panel to target.
 *   1. The target's instance must answer (else nothing is touched).
 *   2. Already the owner: done.
 *   3. The recorded owner (display-owner) is asked to "panel release"; an owner with no live instance (stale record,
 *      dead process) is skipped and the target takes the panel directly.
 *   4. The target is asked to "panel take".  When that fails after a release, the previous owner is asked to
 *      "panel take" again (rollback); a refused or failed release is rolled back the same way.
 * "panel status" is bounded by timeout_ms; "panel release" and "panel take" by transition_ms (L124 D-PANELCTL-TIMEOUT:
 * an instance answers them once its DRM side ended, and the kernel holds that for as long as another DRM client holds a
 * modeset lock - 3.6-32 s on the stand, boot series 03-09; PANEL_TRANSITION_MS by default).  msg receives one line for
 * the operator.
 * Returns PANEL_SWITCH_OK, PANEL_SWITCH_FAILED (refused; the panel is with its previous owner, or with nobody when
 * there was none), PANEL_SWITCH_ROLLBACK_FAILED (the previous owner did not take the panel back: it may be dark). */
enum { PANEL_SWITCH_OK = 0, PANEL_SWITCH_FAILED = 1, PANEL_SWITCH_ROLLBACK_FAILED = 2 };
#define PANEL_TRANSITION_MS 60000
int panel_switch(const char *owner_file, const char *tmpl, const char *target, int timeout_ms, int transition_ms,
                 char *msg, size_t n);

/* L124 PANEL-FAILOVER-01 (owner decision 2026-12-08): when the instance that holds the panel goes away, the panel goes to
 * another running guest of the v-aux seat ring instead of to nobody; everything that follows display-owner (camera,
 * v-aux-seat) follows it.
 *   History: every write naming an id also puts that id first in "<file>.history" (one id a line, most recent first,
 *   at most PANEL_HISTORY_MAX, under the record's lock; written atomically).  It only orders the candidates.
 *   Ring: the guests v-aux-seat switches between - its "status" verb's "guests:" line (QDEV_PANEL_RING_CMD overrides the
 *   command; empty, missing or unanswered: no ring, no candidate).  No second list is kept here.
 *   Target: (a) the immediately previous owner, other than `from`, if it is in the ring and its panel instance answers;
 *   (b) else the ring's next guest after `from` (the order v-aux-seat's "next" uses), skipping those that do not answer;
 *   (c) else none.  The target is asked to "panel take notify" (panel_take_notify; its take runs on its own transition
 *   thread and completes even when this caller has stopped waiting).  R2 (audit HOLD 20261208T062222Z finding 3): only
 *   an attempt with a proven terminal outcome lets the next candidate be asked - not sent (UNSENT), refused before any
 *   take began (REFUSED), or failed with the target proven clean (FAILED: "err clean:", no master, the record not
 *   naming it).  A take that may still go on (PENDING: sent, unanswered or unproven) ends the search: no competing
 *   take is started.
 * panel_failover's callers:
 *   - the exiting owner (host_exit), after it closed its card and cleared its record: orphan_only false; it does
 *     nothing when the record already names a newer owner;
 *   - "qdev-panelctl failover ID" (the device units' ExecStopPost, after a crash): orphan_only true: only while the
 *     record still names `from` and no panel instance of `from` answers nor is alive (panel_owner_alive); the stale
 *     record is cleared first.  After an orderly exit that handed off, the record no longer names `from`: nothing.
 * Bounds (coordinator 2026-12-08): the first step is one read of the record - when it does not name `from`
 * (orphan_only), nothing else is done (no lock, no pid, no socket; PH-47 < 50 ms).  Concurrent callers for the same
 * `from` serialise on the record's lock in panel_owner_clear_if: exactly one goes on to a take (PH-46).  The whole call,
 * ring, probes and the take's wait included, ends within total_ms (PANEL_FAILOVER_TOTAL_MS < 5 s; the units'
 * TimeoutStopSec is 10 s): a probe gets at most PANEL_FAILOVER_PROBE_MS and starts only while PANEL_FAILOVER_TAKE_MIN_MS
 * would be left for the take; the take gets what is left.
 * Returns PANEL_FAILOVER_HANDED (a target took it), PANEL_FAILOVER_PENDING (a take may still go on: the target accepted
 * and did not finish, the request reached it unanswered, or another take/hand-back was already in progress),
 * PANEL_FAILOVER_NONE (no candidate took it: the
 * record stays "none"), PANEL_FAILOVER_SKIPPED (not orphaned: nothing done), PANEL_FAILOVER_FAILED; msg names the
 * outcome ("ok X has the panel", "pending: ...", "none: ..."). */
#define PANEL_HISTORY_MAX       16
#define PANEL_RING_CMD_DEFAULT  "v-aux-seat status"
#define PANEL_RING_MS           2000
#define PANEL_FAILOVER_TOTAL_MS 4000
#define PANEL_FAILOVER_PROBE_MS 500
#define PANEL_FAILOVER_TAKE_MIN_MS 1000
#define PANEL_FAILOVER_ACCEPT_MS 500
enum { PANEL_FAILOVER_HANDED = 0, PANEL_FAILOVER_NONE = 1, PANEL_FAILOVER_SKIPPED = 2, PANEL_FAILOVER_FAILED = 3,
       PANEL_FAILOVER_PENDING = 4 };
/* L124 PANEL-FAILOVER-01 R2: "panel take notify" to a qdev-host control socket.  The instance answers "accepted" as soon
 * as its take has begun (its transition thread started), then the take's terminal line: "ok taken
 * WxH@Hz", "err clean: REASON" (it ended without the panel: no DRM master, display-owner not naming it), or "err
 * REASON" (anything it cannot prove clean).  A first line "err ..." means this request did not begin.  A busy reply can
 * still name an existing take, startup take or hand-back, which is not a terminal.  accept_ms bounds the connect, the
 * send and the first line; timeout_ms the whole call.
 * Returns:
 *   PANEL_TAKE_TAKEN   "ok taken ..." (first line, or after "accepted");
 *   PANEL_TAKE_UNSENT  not one byte of the request reached the socket (no listener, connect timed out on a full backlog,
 *                      a send that wrote nothing in time);
 *   PANEL_TAKE_REFUSED a first line "err ..." that does not indicate an existing possible take;
 *   PANEL_TAKE_FAILED  "accepted", then "err clean: ...";
 *   PANEL_TAKE_PENDING any other case once a byte was sent: no line in time, "accepted" and no terminal in time, a
 *                      close, a terminal it cannot prove clean, an unknown line, or a busy transition that may take
 *                      (a partial send counts here too);
 *   or -errno for a bad argument.  reply receives the last line, or what happened; *accepted (may be NULL) whether
 *   "accepted" came. */
enum { PANEL_TAKE_TAKEN = 0, PANEL_TAKE_UNSENT = 1, PANEL_TAKE_REFUSED = 2, PANEL_TAKE_FAILED = 3, PANEL_TAKE_PENDING = 4 };
int panel_take_notify(const char *socket_path, int accept_ms, int timeout_ms, char *reply, size_t n, bool *accepted);
/* R2, mixed versions (coordinator 2026-12-08): the previous protocol's "panel take" (an instance that answered the
 * notify verb with its usage line); its one reply comes when the take ended, within timeout_ms.  PANEL_TAKE_TAKEN
 * "ok taken"; PANEL_TAKE_REFUSED an "err" that shows no take began (a release or lease under way, no --kms, no thread,
 * usage); PANEL_TAKE_UNSENT as above; PANEL_TAKE_PENDING a busy transition that may take, any other "err" (the take
 * began: it may hold the panel), no answer in time, a close, an unknown line, a partial send. */
int panel_take_legacy(const char *socket_path, int timeout_ms, char *reply, size_t n);
const char *panel_ring_command(void);
/* the history, most recent first: the number of ids (0: none or no file), or -errno */
int panel_owner_history(const char *file, char ids[][PANEL_ID_MAX], int max);
/* the ring: the number of ids of cmd's "guests:" line in their order (0: no such line), -ETIMEDOUT when cmd does not
 * end within timeout_ms (it is killed), else -errno */
int panel_ring(const char *cmd, char ids[][PANEL_ID_MAX], int max, int timeout_ms);
int panel_failover(const char *owner_file, const char *tmpl, const char *ring_cmd, const char *from, bool orphan_only,
                   int total_ms, char *msg, size_t n);
/* D-PANEL-REOFFER R2 (audit HOLD 20261208T165520Z finding 1): a failover whose caller outlives its bound (qdev-host's
 * re-offer) and owns the continuation.  In/out: skip - the candidates this continuation has passed (R3, audit HOLD
 * 20261208T174321Z finding 1: every candidate a call passed - gone, silent, unprobeable, all standby, or its take proven
 * free - is added, so a resumed call goes on after them in the same order instead of asking them again).  Out: when the
 * result is PANEL_FAILOVER_PENDING because the whole "panel take notify" went to target and its first answer (R3
 * finding 2: stage 0) or, after "accepted", its terminal (stage 1) did not come within the bound, fd is that request's
 * socket (non-blocking, not closed: the caller reads on from it and closes it) and part the bytes of the line already
 * read; else fd is -1.  The caller goes on only after an answer that proves the target free (a first answer
 * panel_take_first PANEL_TAKE_REFUSED, or after "accepted" a terminal panel_take_terminal PANEL_TAKE_FAILED), with the
 * target in skip.  A call that cannot record a candidate it passed (skip full) ends NONE without asking further.
 * R4 (audit HOLD 20261209T071307Z finding 1): a late first answer that is the previous protocol's usage line (an
 * instance without "take notify") is not a proof of free: the caller marks the legacy take owed
 * (panel_failover_cont_legacy) and resumes; the resumed call then asks that target, if still a candidate and not passed
 * and the display-owner record still names nobody, once with the legacy "panel take" on the same socket (sock) before
 * any other candidate, bounded by what is left of the budget of the call that sent the notify (deadline) - as the
 * bounded call does for an early usage line, with the same outcomes (PO-19: taken; refused before a take began - the
 * target passed, the search goes on; anything else, or no answer in time - pending, nobody else is asked). */
#define PANEL_FAILOVER_SKIP_MAX (PANEL_HISTORY_MAX * 5)   /* panel_failover_ex's candidate list */
typedef struct {
    char skip[PANEL_FAILOVER_SKIP_MAX][PANEL_ID_MAX];
    int nskip;
    int fd;
    int stage;                                     /* fd's request: 0 its first answer awaited, 1 accepted: its terminal */
    char target[PANEL_ID_MAX];
    char part[PANEL_REPLY_MAX];
    char sock[108];                                /* R4: target's socket path (sockaddr_un's sun_path) */
    double deadline;                               /* R4: the bound of the call that sent fd's request (its clock) */
    char legacy[PANEL_ID_MAX];                     /* R4 in: the target owed one legacy take ("": none) */
} panel_failover_cont_t;
int panel_failover_ex(const char *owner_file, const char *tmpl, const char *ring_cmd, const char *from, bool orphan_only,
                      int total_ms, panel_failover_cont_t *cont, char *msg, size_t n);
/* R4: the late first answer of cont's request (stage 0, its target and socket known) was the usage line: the resumed
 * panel_failover_ex owes the target one legacy take (cont->legacy).  false: nothing is owed (not such a request) */
bool panel_failover_cont_legacy(panel_failover_cont_t *cont);
/* the terminal line of an accepted "panel take notify" (the line after "accepted", without its newline), classified as
 * panel_take_notify does: PANEL_TAKE_TAKEN "ok taken ...", PANEL_TAKE_FAILED "err clean: ...", else PANEL_TAKE_PENDING */
int panel_take_terminal(const char *line);
/* R3: the first answer to "panel take notify" other than "accepted" (without its newline), classified as
 * panel_take_notify does: PANEL_TAKE_TAKEN "ok taken ...", PANEL_TAKE_REFUSED an "err ..." that shows this request did
 * not begin and names no take that may go on, else PANEL_TAKE_PENDING (a busy transition that may take, unknown) */
int panel_take_first(const char *line);
#endif
