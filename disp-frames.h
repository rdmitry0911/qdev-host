/* disp-frames: the Display1 receiver of a display process's guest display slot (lane L118 U6b-2 DISP-SLOT-SCANOUT-01).
 *
 * The per-connector display process (qdev-disp, <vmid>-disp<k>) shows its guest display slot k on the connector it holds
 * by a DRM lease from its VM's gpu0r (disp-follow.h).  The gpu0r exports each slot's frames as one org.qemu.Display1
 * peer-to-peer server (U6b-1, DIR/display<k>.sock): one Console (/org/qemu/Display1/Console_0, head 0) whose
 * RegisterListener takes the listener's end of a socket pair; the gpu0r is the authentication server on that connection
 * and calls the Listener object /org/qemu/Display1/Listener (the protocol of qdev-host's --display-p2p server and of
 * QEMU's dbus display; dbus/qdev-display1.xml).
 *
 * dframes_new connects to the socket (GDBus peer-to-peer, authentication client), registers a Listener (the socket pair:
 * our end an authentication client exporting org.qemu.Display1.Listener and org.qemu.Display1.Listener.Unix.Map, the
 * Listener's Interfaces property naming the latter), and hands the frames to the lessee sink k (kms-sink.h
 * kms_open_lessee):
 *   ScanoutMap(memfd, offset, w, h, stride, format)  the slot mapped read-only from the memfd (one mapping per memfd
 *       identity, kept until a newer scanout replaced it in the sink) and kms_scanout(pixels, memfd, offset): the copy
 *       path reads the mapping, zero-copy imports the memfd range (kms-sink.c zc_slot_get);
 *   UpdateMap(x, y, w, h)          kms_update of that rectangle of the mapped slot (zero-copy: nothing to copy);
 *   Scanout(w, h, stride, format, bytes)  the pixels copied into the receiver's buffer, kms_scanout (copy path);
 *   Update(x, y, w, h, stride, format, bytes)  the rectangle copied into that buffer, kms_update;
 *   Disable                        kms_scanout(enabled false): the scanout off (the sink's off);
 *   CursorDefine / MouseSet        kms_cursor (the image's top-left = the pointer minus the hotspot).
 * Accepted formats: PIXMAN_x8r8g8b8 and PIXMAN_a8r8g8b8 (the sink's XRGB8888); any other format, a geometry that does not
 * fit its data or memfd, or an unreadable descriptor is answered org.qemu.Display1.Error.Invalid and turns the scanout
 * off.  Every method is answered at once: a reply means received and latched, never released.
 *
 * Slot custody (L118 U6b-2 R4; the producer half is U6b-1 R4, qdev-host.c slot_custody_*; the rule agreed with L124's
 * panel): the Listener's Interfaces also name org.uniqvgpu.SlotCustody1 (object LISTENER path, signal FetchReady(u
 * generation), property Version = 1).  generation = the ScanoutMap and Disable calls received on this listener
 * connection (each one, also a refused one).  The producer keeps every slot it sent unwritten until FetchReady names its
 * generation.  R5 (U6b-1 R5 producer): our closing a listener connection is no terminal for it; it releases that
 * connection's slots only if Off(u generation) - nothing of this connection is scanned any more - came first for its
 * last generation (or FetchReady of a Disable's), else it keeps them held.  We send Off, then close (flushed), only once
 * the sink shows nothing of that registration: the next registration's frame on screen, or the off acknowledged; never
 * after a refused off.  FetchReady is sent only from the sink's terminal (kms-sink.h
 * kms_set_fetch_ready: a later flip completed, the CRTC off acknowledged, a display exit acknowledged, or nothing in
 * flight), once per generation; never for a reply, an error or a refused off.  A refused zero-copy off sends nothing and
 * is retried every DFRAMES_RETRY_SLOW_MS (no further call can come: the producer fetches nothing meanwhile).  A listener
 * connection is closed by us only when the sink shows nothing of its registration: one still open while its slot is
 * scanned when the console connection is lost is kept (no exports) until the next registration's frame or an
 * acknowledged off is on screen; dframes_free sends Off after an acknowledged off, then closes; after a refused off it
 * sends nothing and keeps the connections (L177 D-DISP-RELEASE-AFTER-REFUSED-OFF: a parked receiver - every call
 * answered, ScanoutMap / Disable counted as generations, nothing shown, no FetchReady), so the producer keeps that slot
 * held; once the caller holds the owning lessor's acknowledged off of that grant (dframes_parked_off_acknowledged) each
 * gets Off(the last generation handled), then its flushed close.
 *
 * Connection: an absent socket, a refused connection, a failed or unanswered (DFRAMES_ATTEMPT_MS) connect or
 * RegisterListener, and a closed connection are retried, paced: every DFRAMES_RETRY_FAST_MS for DFRAMES_RETRY_FAST_FOR_MS
 * from the first failure of a streak, then every DFRAMES_RETRY_SLOW_MS; one log line per streak.  A lost connection
 * changes nothing on the output: the next registration's first scanout (the server sends the current one at once)
 * replaces it.  dframes_free closes both connections and cancels any attempt; when it gave the sink frames it turns the
 * sink's scanout off first (kms_scanout enabled false: the sink then holds no pointer into the receiver's mapping or
 * buffer, which go); the sink stays the caller's and is not touched after dframes_free returns.
 * KMS-ZC-CACHE-01 R2 (lane L123, qdev-host 67e0b33: the writer brackets its CPU writes): the receiver writes no scanout
 * buffer - the slot mapping is read-only, the inline copy is only the sink's source - so it issues no DMA_BUF_IOCTL_SYNC;
 * a received slot was bracketed by its producer before it was published, and the sink brackets its own buffers.
 * GLib: runs on the thread-default main context of the caller of dframes_new.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DISP_FRAMES_H
#define DISP_FRAMES_H
#include <stdbool.h>
#include "kms-sink.h"

#define DFRAMES_RETRY_FAST_MS 250
#define DFRAMES_RETRY_FAST_FOR_MS 3000
#define DFRAMES_RETRY_SLOW_MS 1000
#define DFRAMES_ATTEMPT_MS 5000
#define DFRAMES_PIXMAN_X8R8G8B8 0x20020888u
#define DFRAMES_PIXMAN_A8R8G8B8 0x20028888u

typedef struct dframes dframes_t;
/* socket: the slot's Display1 p2p socket path; sink: the lessee sink (borrowed); tag: the log prefix */
dframes_t *dframes_new(const char *socket, kms_t *sink, const char *tag);
/* L177 D1-RECV-STATS: as dframes_new; recv_stats true also counts the MouseSet backlog (dframes_stats: a message filter on
 * each listener connection, installed before its message processing starts).  false (dframes_new): no filter, no
 * counter - the receiver as without the diagnostic */
dframes_t *dframes_new_ex(const char *socket, kms_t *sink, const char *tag, bool recv_stats);
void dframes_free(dframes_t *f);
/* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF: the listener connections kept since a refused off (process-wide).
 * dframes_parked_off_acknowledged: precondition - the caller holds the owning lessor's acknowledged off of the grant
 * the sinks of those receivers used (their kms_close done, the lessee's fd closed, and the lessor's record of that grant
 * dropped only after its CRTC off was acknowledged: qdev-host U5 lease_end / lease_reconcile, kms_lease_held 0).  R2
 * (QMAC 20261223T182130Z finding 1): the lessee fd's close alone is no such proof.  Each connection then gets
 * Off(the last ScanoutMap / Disable generation it handled), after its exports are gone, and its flushed close: the
 * producer's terminal (U6b-1 R5), so the slot is free for the next registration.  Nothing kept: no-op */
unsigned dframes_parked(void);
void dframes_parked_off_acknowledged(void);
/* the Listener is registered and its connection open */
bool dframes_registered(const dframes_t *f);
/* connection attempts made so far (the first included) */
unsigned dframes_attempts(const dframes_t *f);
/* L177 D1-RECV-STATS (behaviour-neutral diagnostic; all 0 for a receiver made without recv_stats): mouse_received - the Listener.MouseSet calls received on the current
 * listener connection (counted on arrival, before their dispatch; 0 without one); mouse_sets - the MouseSet calls
 * handled since the last reset; backlog_max - the largest number of received, not yet handled MouseSet calls one of them
 * saw at its start (itself included: 1 = no queue).  reset: the window starts again. */
typedef struct { uint64_t mouse_received, mouse_sets; unsigned backlog_max; } dframes_stats_t;
void dframes_stats(dframes_t *f, dframes_stats_t *out, bool reset);
/* L118 U6b-2 R6 (audit HOLD 20261208T073354Z): the Off and the close dframes_free (and a retired connection) sends are
 * flushed asynchronously; the flush completes on the thread-default main context.  A process that exits after
 * dframes_free first runs that context until no such flush (of any receiver) has its callback pending, at most ms:
 * returns how many still have (0: no flush callback pending - not a claim that anything was delivered).  For one still
 * pending at the deadline, delivery and the producer's custody are unknown: it may or may not have reached the socket.
 * L118 D-U6B-DRAIN-ACCOUNTING (ruling 20261208T121107Z): dframes_flush_failures reports, process-wide, the flushes that
 * completed with an error or on a connection already closed (conservative: a peer close after a delivery counts too;
 * what they carried: unknown) and the Offs that could not be queued at all (never sent; the producer's custody is
 * unknown - it may have processed an independent terminal, FetchReady of a Disable's generation, before: R2, audit HOLD
 * 20261208T133600Z); the exit reports both, so a callback run is not read as a completed hand-over.  Nothing here
 * fabricates a producer terminal or asserts what the producer holds. */
#define DFRAMES_EXIT_DRAIN_MS 1000
unsigned dframes_drain(unsigned ms);
void dframes_flush_failures(unsigned *failed, unsigned *unsent);
#endif
