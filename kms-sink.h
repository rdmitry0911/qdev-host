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
/* PANEL-HANDOVER-01: several instances may open one connector; the one holding DRM master shows its scanout.
 *   kms_take: drmSetMaster (0, or -errno: -EBUSY while another process holds it), DPMS on.  The CRTC as found at the
 *     first take is what kms_close restores.  Nothing is presented yet: the caller hands the current scanout to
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
const char *kms_release_failed(const kms_t *k);
bool kms_is_owner(kms_t *k);
bool kms_blank(kms_t *k);
bool kms_mode(kms_t *k, uint32_t *w, uint32_t *h, uint32_t *hz);
void   kms_close(kms_t *k);
const uint8_t *kms_edid(kms_t *k, uint32_t *len);
const char *kms_connector_name(kms_t *k);
/* new scanout (enabled with pixels/size) or blank (enabled == false).
 * memfd/offset describe the same pixels as a file. The sink may use udmabuf to
 * scan the memfd out directly. Return true when the host must wait for
 * fetch_ready before taking another producer slot. */
bool kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset);
bool kms_zero_copy(kms_t *k);
/* KMS-ZC-FLIP-01: zero-copy scans the slot the host fetched only from the vblank of its page flip; until then the
 * previously scanned slot must stay untouched.  ready(ctx) runs (on the main loop) once no flip of ours is in flight
 * any more, i.e. the last slot handed to kms_scanout is on screen or zero-copy ended: then the host may fetch again. */
void kms_set_fetch_ready(kms_t *k, void (*ready)(void *), void *ctx);
void kms_set_allow_zero_copy(kms_t *k, bool allow);
/* damage in scanout coordinates; pix is the current scanout base pointer */
void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h);
void kms_stats(kms_t *k, FILE *out, bool reset);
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
