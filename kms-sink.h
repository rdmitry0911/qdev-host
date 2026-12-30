/* DRM/KMS sink: scan the device framebuffer out on a physical connector.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KMS_SINK_H
#define KMS_SINK_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "screen-dump.h"

typedef struct kms kms_t;

/* spec: "/dev/dri/card0" (first connected connector) or "/dev/dri/card0:eDP-1".  kms_open takes the panel (DRM master)
 * and fails without it; kms_open_standby opens the same connector without it (PANEL-HANDOVER-01), dropping the master
 * role an open of a card nobody holds gives. */
kms_t *kms_open(const char *spec, bool verbose);
kms_t *kms_open_standby(const char *spec, bool verbose);
/* L124 D-KMS-OPEN-BEFORE-VFU (laptop, 2026-12-07/08: the open's connector probe waited 16-27 s in the kernel before
 * qdev-host created its vfio-user socket): kms_open_standby in two steps.  kms_new: the standby sink of spec, no
 * system call (no file, no connector, no EDID yet; its entry points only record, as a standby sink's).  kms_probe: the
 * open and the examination (connector, CRTC, modes, EDID) - the GETCONNECTOR probe may wait for a modeset lock, so the
 * caller runs it where nothing waits for it, and meanwhile calls no other entry point of the sink but the setters of
 * fields the probe does not touch (kms_set_allow_zero_copy, kms_set_dump_done, kms_hold); 0, or -errno with the sink
 * left unopened (logged).  kms_close frees either. */
kms_t *kms_new(const char *spec, bool verbose);
int kms_probe(kms_t *k);
bool kms_opened(kms_t *k);                         /* its card is open (kms_probe, kms_open_standby) */
/* why kms_probe refused ("no card: open PATH: ERRNO", "no KMS device: ...", "no connector: NAME not found on PATH",
 * "no CRTC: ...", or the DRM master drop), NULL when it did not */
const char *kms_probe_failed(kms_t *k);
/* PANEL-HANDOVER-01: several instances may open one connector; the one holding DRM master shows its scanout.
 *   kms_take: drmSetMaster (0, or -errno: -EBUSY while another process holds it), DPMS on.  PANEL-TAKE-FOREIGN-PLANES-01:
 *     every plane another master left bound to this sink's CRTC (not its primary) is switched off first, in one atomic
 *     commit (planes of other CRTCs never); a refusal is logged with the plane ids and the take proceeds.  The CRTC as
 *     found at the first take is what kms_close restores.  Nothing is presented yet: the caller hands the current scanout to
 *     kms_scanout (or kms_blank when it has none), then checks kms_mode.
 *   kms_release: the flips stop (one in flight is abandoned), the cursor plane and the CRTC go off, the imports and
 *     frame buffers are released, a fetch waiting for a flip may go on (fetch_ready, deferred), drmDropMaster.
 *     0, or -errno of the step that was refused, in order (R3); the sink then still holds master:
 *     "cursor-clear" (nothing changed: the output, frame and cursor stay), "crtc-off" (the output and what it scans
 *     stay), "drop-master" (the output is off).  kms_release_failed names that step (NULL after a release that held).
 *   While standby (opened standby, or released) kms_scanout / kms_update / kms_cursor only record the scanout and the
 *     cursor (no DRM mode, flip or cursor call; kms_scanout returns false), so a later take presents the current one.
 *   kms_blank: an owner with nothing on the CRTC lights its mode (the connector's preferred one) black: the take of an
 *     instance whose guest shows no surface (scanout disabled, e.g. its display asleep).  True when a mode is set.
 *   kms_mode: the acknowledged mode (false when none is set). */
int  kms_take(kms_t *k);
int  kms_release(kms_t *k);
/* L118 U5 PANEL-LEASE-01: a DRM lease of another connector of the panel's card, for the per-connector display process
 * of the same VM (<vmid>-disp<k>; apple-virgl analysis/20261207-L118-HOST-EXTRA-DISPLAYS-FOLLOW-GUEST.md section 2).
 * DRM master is per card, so another process can drive another output of it only through a lease from the master
 * (drm_lease.c drm_mode_create_lease_ioctl), and a lessee is current master only while its lessor is (drm_auth.c
 * drm_is_current_master).
 *   kms_lease: the owner leases the connector `name` (the kernel name, e.g. "HDMI-A-1") with one CRTC that one of its
 *     encoders can drive and that is neither the panel's nor already leased.  The lease lists the connector and the
 *     CRTC (PANEL-LEASE-FOREIGN-PLANES-02: first, every non-primary plane another master left bound to that CRTC is
 *     switched off in one atomic commit; a refusal is logged with the plane ids and the lease proceeds); the kernel adds
 *     that CRTC's own primary and cursor planes because the call is made with this file's
 *     universal planes off (drm_lease.c fill_object_idr; a sink that enabled atomic has the cap cleared for the call
 *     and set again after it).  Returns the lessee's DRM fd (O_CLOEXEC: the caller hands it over, then closes its copy)
 *     and fills info, or -errno: -EPERM standby (no master), -ENOENT no such connector, -EINVAL the panel's own
 *     connector, -EBUSY the connector has a live lease, -ENOSPC no free CRTC (or no record left), else the kernel's.
 *     A record whose lessee is gone (drmModeListLessees no longer lists it: its file was closed) is dropped first.
 *   kms_release ends every lease before its own steps, each in this order (coordinator decision 2026-12-07): the leased
 *     CRTC off (as lessor; the owner holds every object), the lease revoked, the CRTC off again (until the revoke the
 *     lessee is current master and may have lit it again).  A refusal fails the release at "lease-off" or
 *     "lease-revoke" (kms_release_failed) with master and the panel's output kept; a lessee already gone at the revoke
 *     (ENOENT) counts as revoked.  kms_close ends them the same way, best effort, before it drops master.
 *   U5 R2 (QMAC 20261207T163236Z): a record whose revoke is done but whose final off was refused stays, with its CRTC,
 *     until that off is done (by a later release or close, or by kms_lease); kms_lease first reconciles the records of
 *     every connector: an owed off is retried (done: the record goes; refused: it stays, -EBUSY for its connector),
 *     before records and CRTCs are counted.  U5 R3: an unrevoked record whose lessee the kernel no longer lists (its
 *     file closed) owes the same off (its CRTC may still scan): it goes only once that off is done.
 *   kms_leases: the number of lease records. */
/* L118 U6b-2 DISP-SLOT-SCANOUT-01: a sink on a DRM lessee's fd, for the per-connector display process (<vmid>-disp<k>)
 * that holds a lease of its connector and one CRTC from its VM's gpu0r (kms_lease below, "panel lease" on the control
 * socket) and scans its guest display slot's frames out there.
 *   kms_open_lessee: lfd is the lessee's DRM fd, borrowed: the sink never closes it (its holder does, after the CRTC off:
 *     disp-follow.c), never calls SET_MASTER or DROP_MASTER (drm_auth.c refuses both to a lessee; a lessee is current
 *     master while its lessor is), and sees only its leased objects (a lessee's GETRESOURCES lists the leased connector
 *     and CRTC; the kernel added that CRTC's own primary and cursor planes to the lease).  connector_id / crtc_id: the
 *     leased ones; 0 takes the lease's only connector / CRTC; one the lease does not list fails the open.  The CRTC's
 *     index (possible_crtcs bit) is its index in the lessee's CRTC list (drm_lease_filter_crtcs).  NULL on failure.
 *   It scans out as an owner sink does: kms_scanout (copy; zero-copy; scaled zero-copy), kms_update, kms_cursor;
 *     kms_scanout(enabled false) is the scanout off.
 *   KMS-ZC-CACHE-01 R2 (lane L123, qdev-host 67e0b33): the writer of a scanout buffer brackets its CPU writes.  A
 *     zero-copy slot is written and bracketed by its producer (the uniq-vgpu plugin) before it is published, so the sink
 *     issues no sync for it.  The lessee sink's own CPU writes - the copy path's frame buffers (the copied damage, the
 *     redraw and black fills, the software cursor) and the cursor plane's buffers - are bracketed by the sink:
 *     DMA_BUF_IOCTL_SYNC START | WRITE before the first byte and END | WRITE after the last, on a dma-buf export of that
 *     dumb buffer (drmPrimeHandleToFD, made once per buffer), both before the commit (SETCRTC, PAGE_FLIP, SetCursor2)
 *     that makes the display read it.  An export or a bracket refused is reported once and the write goes ahead as
 *     before.  (The owner sink of the panel is unchanged: its buffers are outside this lane's scope.)
 *   kms_take: 0, nothing done (no master of its own); kms_release and kms_lease: -EPERM, nothing done.
 *   kms_close: the cursor plane cleared; when anything of the sink's may be on the CRTC, the CRTC off (SETCRTC fb 0 on
 *     lfd; a refusal is logged and the close goes on: the lease holder's off before its close and the lessor's lease
 *     end still owe it); then the imports and frame buffers released.  lfd stays open; no CRTC is restored. */
kms_t *kms_open_lessee(int lfd, uint32_t connector_id, uint32_t crtc_id, bool verbose);
typedef struct { uint32_t lessee_id, connector_id, crtc_id; uint64_t gen; } kms_lease_info_t;   /* gen: R5, kms_lease_held */
int  kms_lease(kms_t *k, const char *name, kms_lease_info_t *info);
int  kms_leases(const kms_t *k);
/* L124 D-U6B-ORPHAN-TERMINAL: whether lease `lessee` of this sink may still hold what its lessee put on screen.  R5
 * (QMAC 20261208T151949Z finding 2): the lease is its record (lessee, gen) - gen: kms_lease_info_t.gen, the sink's own
 * number of that grant, never reused (gen 0: the newest record with that id); the kernel reuses lessee ids (an IDR),
 * so the id alone may name a later lease.
 * Of the records with one id only the newest is unrevoked (kms_lease marks the older ones revoked when the kernel grants
 * the id again: their lessee was destroyed); so a listed id is that record's lessee.
 *   0: no record (this sink ended it - CRTC off acknowledged, revoked, off again - or kms_lease_reconcile put its CRTC
 *      off, and dropped the record; records are dropped only so);
 *   KMS_LEASE_LISTED: the kernel lists it (its lessee file open, not revoked: drm_mode_list_lessees_ioctl lists
 *      un-revoked lessees);
 *   KMS_LEASE_OFF_OWED (R4, QMAC 20261208T144226Z finding 1): its record owes the off of its CRTC - revoked with the
 *      final off owed, or a lessee the kernel no longer lists: its master is destroyed (drm_lease.c drm_lease_destroy,
 *      which drm_file_free does in drm_master_release after drm_fb_release), but drm_fb_release's
 *      drm_framebuffer_remove does not prove the plane went off (atomic_remove_fb may fail, -ENOMEM or a refused
 *      commit, and is only warned about: drm_framebuffer.c v7.0), so what its lessee put on screen may still be
 *      scanned until kms_lease_reconcile has the off acknowledged;
 *   -errno: the query failed (e.g. -EACCES: not master).
 * No ioctl for a missing or revoked record; else one drmModeListLessees call (libdrm: normally two
 * DRM_IOCTL_MODE_LIST_LESSEES, the count and then the list; no modeset lock acquisition established for them).  Main
 * loop only, not between kms_hold and kms_unhold.  kms_lease_recorded: the sink still keeps a record of that lease (no
 * ioctl). */
int  kms_lease_held(kms_t *k, uint32_t lessee, uint64_t gen);
bool kms_lease_recorded(const kms_t *k, uint32_t lessee, uint64_t gen);
#define KMS_LEASE_LISTED 1
#define KMS_LEASE_OFF_OWED 2
/* L124 D-U6B-ORPHAN-TERMINAL R4: the owed offs of every record, as kms_lease does before it counts them (U5 R2/R3): an
 * unrevoked record whose lessee the kernel no longer lists is marked revoked; a revoked record's CRTC is put off
 * (SETCRTC fb 0, as lessor) and only then the record dropped; a refused off keeps the record (logged).  A SETCRTC may
 * wait in the kernel (modeset lock, the commit): a transition's thread, between kms_hold and kms_unhold. */
void kms_lease_reconcile(kms_t *k);
const char *kms_release_failed(const kms_t *k);
bool kms_is_owner(kms_t *k);
bool kms_blank(kms_t *k);
/* L178 OUTPUT-OFF-ASLEEP: the guest's display sleeps: after kms_scanout(enabled false), which leaves the copy path's mode
 * lit black, the CRTC off too, so that the monitor gets no signal and may sleep.  The next scanout sets the mode again.
 * false: the card refused: lit black as before, both buffers kept; ask again later.  true: nothing of the copy path is
 * lit.  Nothing to do in zero-copy (its scanout off is the CRTC off), for a standby sink and while a scanout is on. */
bool kms_sleep(kms_t *k);
bool kms_mode(kms_t *k, uint32_t *w, uint32_t *h, uint32_t *hz);
/* L124 QDEVHOST-PANEL-BAR0-01: every entry point of a sink runs on the main loop, except between kms_hold and kms_unhold
 * (both called on the main loop): then exactly one other thread calls kms_take, kms_release or kms_lease - whose DRM
 * ioctls may wait seconds for a modeset lock another DRM client holds - and the main loop calls nothing of this sink.
 * kms_hold takes the sink's own loop sources (DRM events, flip/park retries, the deferred fetch_ready) off the loop and
 * marks them; one armed by the other thread is marked too; kms_unhold puts every marked one on the loop again.
 * An entry point the main loop runs for over 100 ms is logged (debug) with its name and duration. */
void kms_hold(kms_t *k);
void kms_unhold(kms_t *k);
void   kms_close(kms_t *k);
const uint8_t *kms_edid(kms_t *k, uint32_t *len);
/* L130 PANEL-MODES-01: the connector's guest list (panel-modes.h) as kms_probe read it - its modes, physical size and
 * EDID serial/name; NULL before the probe (or for a NULL sink).  The record stays the probe's: no DRM call here. */
struct panel_list;
const struct panel_list *kms_panel_list(kms_t *k);
const char *kms_connector_name(kms_t *k);
/* new scanout (enabled with pixels/size) or blank (enabled == false).
 * memfd/offset describe the same pixels as a file. The sink may use udmabuf to
 * scan the memfd out directly. Return true when the host must wait for
 * fetch_ready before taking another producer slot. */
bool kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset);
/* L118 KMS-OWNER-FRAME-IOCTLS R2 (audit HOLD 20261208T065545Z finding 1; qdp.h: the plugin's pixels are read on the
 * host main loop only): kms_scanout of a snapshot the caller made of them (a GBytes of at least (h - 1) * stride + w * 4
 * bytes, or NULL when not enabled), for a call off the main loop.  The sink takes its own reference while its source
 * points into the snapshot - every later copy, retry or fallback (the copy path's next flips, a refused zero-copy's
 * copy fallback) reads that - and drops it when a later kms_scanout, kms_update, kms_set_source or kms_close gives it
 * another source; the caller may drop its reference after the call.
 * kms_set_source (main loop, sink not held): the same scanout's pixels, from now on read at pix (the caller's live
 * mapping again, read on the main loop); the snapshot the sink held goes. */
struct _GBytes;
bool kms_scanout_snapshot(kms_t *k, struct _GBytes *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                          int memfd, uint32_t offset);
void kms_set_source(kms_t *k, const uint8_t *pix, uint32_t stride);
bool kms_zero_copy(kms_t *k);
/* KMS-ZC-FLIP-01: zero-copy scans the slot the host fetched only from the vblank of its page flip; until then the
 * previously scanned slot must stay untouched.  ready(ctx) runs (on the main loop) once no flip of ours is in flight
 * any more, i.e. the last slot handed to kms_scanout is on screen or zero-copy ended: then the host may fetch again. */
void kms_set_fetch_ready(kms_t *k, void (*ready)(void *), void *ctx);
/* take-present R7 (audit HOLD 20261208T135224Z): hook(ctx) runs in kms_release, on the releasing thread, after every
 * other release step held and immediately before drmDropMaster (whatever it then returns); NULL: none.  Set and cleared
 * by the sink's user while no kms_release runs (qdev-host: around a KX_RELEASE's thread) */
void kms_set_before_drop(kms_t *k, void (*hook)(void *), void *ctx);
/* L124 D-KMS-OPEN-BEFORE-VFU R8 (OBV audit HOLD 20261208T172240Z finding 2): the first open of a primary node while no
 * file holds DRM master makes the opener master (Linux drm_auth.c drm_master_open) until kms_probe's drmDropMaster.
 * hook(ctx) runs in kms_probe, on the probing thread, once this file holds no master the open may have given: right
 * after the drop's outcome (dropped, or EINVAL: the open gave none), or after the failed probe closed the card, or
 * when the open itself failed; NULL: none.  Set by the sink's user before kms_probe runs */
void kms_set_probe_settled(kms_t *k, void (*hook)(void *), void *ctx);
void kms_set_allow_zero_copy(kms_t *k, bool allow);
/* damage in scanout coordinates; pix is the current scanout base pointer */
void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h);
/* L118 KMS-OWNER-FRAME-IOCTLS R4 (audit HOLD 20261208T114832Z): a zero-copy exit turned the CRTC off (the copied mode
 * set refused, the off acknowledged): the next kms_update sets the copied mode (a SETCRTC) instead of copying damage.
 * kms_update_owes_mode says so; kms_update_snapshot is that update for a call off the main loop, its pixels a snapshot
 * as kms_scanout_snapshot's (the whole recorded scanout: at least (sh - 1) * stride + sw * 4 bytes), copy only (no
 * memfd).  A refused mode set leaves it owed, as kms_update does (tried again by the next update). */
bool kms_update_owes_mode(const kms_t *k);
void kms_update_snapshot(kms_t *k, struct _GBytes *pix, uint32_t stride);
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a): the mode sets the sink's own zero-copy flip refusals escalate to - the
 * SETCRTC (or scaled commit) after 3 refused flips, the scaled exits (copied SETCRTC, then CRTC off) after a refused
 * scaled re-commit or ZC_SCALED_RETRIES transient refusals, and their park retry - may wait in the kernel.  With an
 * owner hook (kms_set_escalate) such a step reached while the sink is not held (the owner's loop: its retry timers, a
 * flip event, the owner's flip) is not run there: it is owed (kms_escalation_owed), the wanted slot stays latched (the
 * fetch gate shut, as while a flip is refused), no retry timer runs, and ask(ctx) is called once - it must not call
 * into the sink; the owner then holds the sink and calls kms_escalate_snapshot on its own thread, pix a snapshot of the
 * current scanout as kms_scanout_snapshot's (read by a copied exit instead of the plugin's mapping; none or too small:
 * that exit shows black).  It runs the owed step with its state checked again; the fetch_ready callback, when the gate
 * opens, is queued for kms_unhold.  A sink held (the owner's thread) or without a hook runs the step at once, as before.
 * kms_release ends an owed step (nothing of ours is scanned any more). */
void kms_set_escalate(kms_t *k, void (*ask)(void *), void *ctx);
bool kms_escalation_owed(const kms_t *k);
void kms_escalate_snapshot(kms_t *k, struct _GBytes *pix, uint32_t stride);
void kms_stats(kms_t *k, FILE *out, bool reset);
/* L177 D1-RECV-STATS (behaviour-neutral diagnostic): the sink's flips and cursor ioctls since the last reset, counted only
 * once kms_set_recv_stats(k, true) enabled them (a new sink: off - no diagnostic clock read, no counter written, the
 * ioctls made as without it; off again clears them).  flips: page flip events of requested flips (copied and zero-copy;
 * an abandoned flip's swallowed event is not one), flip_ms: each one's interval from just before its request ioctl (the
 * submission included) to the event's dispatch on the sink's loop; cursor_*[1]: cursor ioctls (SetCursor2, MoveCursor, the clears)
 * issued while a page flip of the sink was pending, [0]: none pending; cursor_ms: each ioctl's duration.  reset: the
 * window starts again (a flip in flight stays timed from its request). */
typedef struct {
    uint64_t flips;
    double flip_ms_sum, flip_ms_max;
    uint64_t cursor_ioctls[2];
    double cursor_ms_sum[2], cursor_ms_max[2];
} kms_recv_stats_t;
void kms_set_recv_stats(kms_t *k, bool on);
void kms_recv_stats(kms_t *k, kms_recv_stats_t *out, bool reset);
/* Capture the currently scanned-out buffer for asynchronous PPM output. The
 * optional callback reports the completed output, including any I/O failure. */
void kms_set_dump_done(kms_t *k, screen_dump_done_fn done, void *context);
bool kms_dump_front(kms_t *k, const char *path);
/* The guest's cursor on the CRTC's hardware cursor plane (the scanned-out
 * picture never carries it). argb: w*h ARGB8888 pixels when the image changed
 * (define), else NULL; x/y: the image's top-left in scanout coordinates. */
void kms_cursor(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y,
                bool define, bool visible, int32_t x, int32_t y);
/* "connected"/"disconnected"/"unknown" from sysfs for the chosen connector */
const char *kms_connector_status(kms_t *k);
#endif
