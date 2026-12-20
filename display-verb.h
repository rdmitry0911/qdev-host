/* display-verb: the control-socket "display <k> attach|detach" verb of a VM's gpu0r (lane L118 U6a).
 *
 * The per-connector display process of the VM (U4, disp-follow.h) sends, on its gpu0r's control socket:
 *   display <k> attach <W>x<H>@<Hz>[,<W>x<H>@<Hz>...] [mm=<W>x<H>] [serial=<n>] [name=<percent-encoded>]
 *   display <k> detach
 * k is the guest display port (a slot, 1..15; port 0 is the device's primary display); the modes are the guest list,
 * the preferred one first (refresh in Hz, at most QDP_DISPLAY_MODES_MAX); mm the physical size; serial and name come
 * from the monitor's EDID (the name percent-encoded: any byte but [0-9A-Za-z._-] as %XX, at most 13 bytes decoded).
 * gpu0r hands the request to its plugin (qdp v5 display_attach / display_detach) and answers one line:
 *   "ok attached <k> <n> mode(s)" | "ok detached <k>"
 *   "err no-slot"        no such slot on this device (k = 0, or k at or above its display port count)
 *   "err not-attached"   detach: nothing is connected on the slot (the outcome a detach wants: U4 counts it as done)
 *   "err unsupported"    the plugin has no display slots (qdp ABI < 5 or no backend support)
 *   "err stopped" | "err invalid" | "err <reason>"
 *   "err usage: ..."     the line does not parse; the plugin is not called
 * D-L165-SLOT-REPLAY-REFUSED-HOST-STATE (lane L165): a plugin may keep an attach made while its device is stopped but
 * recoverable, answer 0, and apply it when the device serves again (uniq-vgpu D-L165-SLOT-REATTACH); its backend report
 * (qdp v4) then names the slot's kept-attach outcome in the structured part: slot<k>_kept=pending|attached|refused.
 *   an attach answered 0 whose report names slot<k>_kept=pending: "ok kept <k> <n> mode(s)" (the outcome follows)
 *   display <k> status   read-only, no plugin operation, no log record: "ok status <k> pending|attached|refused|none"
 *                        (none: no such token); "err no-slot" for k = 0; "err status: ..." for a token there twice or
 *                        with another value; "err unsupported" without a report (ABI < 5 for the display verb)
 * A client that reads "ok kept ..." as "ok ..." treats it as attached (the behaviour before this unit).
 * No GLib: the parser is shared with its native test.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DISPLAY_VERB_H
#define DISPLAY_VERB_H
#include <stdbool.h>
#include <stddef.h>
#include "qdp.h"

#define DISPLAY_VERB_SLOT_MAX 15

typedef struct {
    unsigned slot;
    bool attach;                                   /* attach, else detach (or status) */
    bool status;                                   /* "display <k> status" (SLOT-REPLAY-REFUSED) */
    qdp_display_attach a;                          /* attach: a.modes points at modes[] */
    qdp_display_mode modes[QDP_DISPLAY_MODES_MAX];
} display_verb_t;

/* Parses the words after "display" (e.g. "1 attach 1920x1080@60.000000 mm=600x340").  0, or -EINVAL with *why a short
 * reason (static text). */
int display_verb_parse(const char *args, display_verb_t *v, const char **why);
/* The reply text for a plugin result r (0 or -errno) of the parsed request v; written into buf (at least 64 bytes). */
const char *display_verb_reply(const display_verb_t *v, int r, char *buf, size_t len);
/* "ok kept <k> <n> mode(s)" for an attach v the plugin kept (buf at least 64 bytes) */
const char *display_verb_kept_reply(const display_verb_t *v, char *buf, size_t len);
/* the status word of a slot<k>_kept value (VAL, VLEN bytes): "pending", "attached" or "refused"; NULL for any other */
const char *display_verb_status_word(const char *val, size_t vlen);
#define DISPLAY_VERB_USAGE "display K attach WxH@HZ[,WxH@HZ...] [mm=WxH] [serial=N] [name=PCT] | display K detach | " \
                           "display K status"
#endif
