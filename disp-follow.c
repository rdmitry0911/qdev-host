/* disp-follow: the per-connector display process of a VM (L118 U4); see disp-follow.h.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "disp-follow.h"
#include "panel-owner.h"

struct disp {
    disp_cfg_t cfg;
    disp_status_t status;
    int lfd;
};

/* L118 U4 RED phase: the entry points exist, the rule is not implemented */
disp_t *disp_new(const disp_cfg_t *cfg)
{
    disp_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->cfg = *cfg;
    d->lfd = -1;
    return d;
}
void disp_free(disp_t *d) { free(d); }
disp_status_t disp_step(disp_t *d, double now_ms, bool hotplug) { (void)now_ms; (void)hotplug; return d->status; }
int disp_next_ms(const disp_t *d, double now_ms) { (void)d; (void)now_ms; return DISP_POLL_MS; }
bool disp_uevent_is_hotplug(const disp_t *d, const char *msg, size_t len) { (void)d; (void)msg; (void)len; return false; }
disp_status_t disp_status(const disp_t *d) { return d->status; }
const char *disp_status_name(disp_status_t s)
{
    switch (s) {
    case DISP_IDLE: return "idle";
    case DISP_WAITING_LEASE: return "waiting-lease";
    case DISP_PROBE_EMPTY: return "probe-empty";
    case DISP_ATTACHED: return "attached";
    case DISP_NO_SLOT: return "no-slot";
    case DISP_ATTACH_REFUSED: return "attach-refused";
    }
    return "?";
}
int disp_lease_fd(const disp_t *d) { return d->lfd; }
