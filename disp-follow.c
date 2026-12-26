/* disp-follow: the per-connector display process of a VM (L118 U4); see disp-follow.h.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include "disp-follow.h"
#include "panel-modes.h"
#include "panel-owner.h"

#define DLOG(d, fmt, ...) fprintf(stderr, "qdev-disp %s-disp%u %s: " fmt "\n", (d)->vmid, (d)->slot, (d)->connector, \
                                  ##__VA_ARGS__)

struct disp {
    char vmid[PANEL_ID_MAX], connector[32], card[32], control[256], owner_file[256], status_path[512];
    unsigned slot;
    disp_status_t status;
    int lfd;                          /* the lessee's DRM fd (-1 none) */
    bool attached;                    /* "display <k> attach" acknowledged */
    bool kept;                        /* SLOT-REPLAY-REFUSED: that attach answered "ok kept ..." and its outcome not
                                       * yet read ("display <k> status"); attached stays true meanwhile (every removal
                                       * rule treats it as attached) */
    bool status_said;                 /* SLOT-REPLAY-REFUSED log latch: one line per failed-status streak */
    bool sink_held;                   /* D-DISP-HPD-SLEEP-01 F-A (owner ruling 2026-12-26 «1 - A»): attached, and the
                                       * monitor is not connected; the guest display stays attached (no detach) until
                                       * the monitor is back, the owner changes or this process exits */
    char *att_line;                   /* F-A: the acknowledged attach line (the guest's descriptor), compared when the
                                       * monitor is back; NULL while nothing is attached */
    bool detach_owed;                 /* U4 R2: a "display <k> detach" not yet acknowledged (a refused or unanswered
                                       * detach, an unanswered attach, an attach of a lost lease): nothing new is
                                       * attached before it is */
    bool detach_said;                 /* log latch: one line per owed streak */
    bool query_said;                  /* U4 R3 log latch: one line per failed-lease-query streak */
    bool hotplug_pending;             /* U4 R4: a hotplug event a pass did not act on (kept for the next pass) */
    double next_probe;                /* U4 R5: probe-empty is probed again from this time on (paced) */
    unsigned exit_budget_ms;          /* U4 R3: disp_free's budget (cfg, else DISP_EXIT_MS) */
    double deadline;                  /* U4 R3: monotonic ms; requests end by then (0: none) */
    bool have_view, was_active, was_connected;
    double next_lease;                /* no lease request before this time */
    double first_fail;                /* the first refusal of this attempt (-1 none) */
    bool probe_due;                   /* probe at the next pass (a fresh lease) */
    bool waiting_said, empty_said;    /* log latches: one line per streak */
    bool blocked;                    /* U4 R7: the last pass ended without acting (an unknown lease, an unacknowledged
                                       * owed detach, a probe that could not allocate): what was due stays due ... */
    double retry_at;                  /* ... and the next pass is due at this time: DISP_POLL_MS after the outcome that
                                       * stopped the pass, read when that outcome arrived */
    bool alloc_said;                  /* U4 R7 log latch: one line per probe-allocation failure streak */
    double due_at;                    /* U4 R8: the next pass is due at this schedule-clock time, set at the end of
                                       * every pass (0: at once); always after that pass's end */
    double (*clock_ms)(void *ctx);    /* U4 R6: the schedule clock (NULL: CLOCK_MONOTONIC) */
    void *clock_ctx;
    uint32_t crtc;                    /* U6b-2: the leased CRTC (the grant's "crtc <id>", else the lessee's one) */
    void (*lease_closing)(void *ctx, int lfd, uint32_t crtc);   /* U6b-2: cfg.lease_closing */
    void *lease_ctx;
    /* L177 R2: the held lease's grant (disp-follow.h disp_lease_grant): its serial and lessor, valid while lfd >= 0 */
    uint64_t grant_serial;
    pid_t lessor_pid;
    int lessor_pidfd;
};

disp_t *disp_new(const disp_cfg_t *cfg)
{
    disp_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;
    d->lessor_pid = -1;
    d->lessor_pidfd = -1;
    snprintf(d->vmid, sizeof(d->vmid), "%s", cfg->vmid ? cfg->vmid : "");
    snprintf(d->connector, sizeof(d->connector), "%s", cfg->connector ? cfg->connector : "");
    snprintf(d->card, sizeof(d->card), "%s", cfg->card ? cfg->card : "");
    snprintf(d->control, sizeof(d->control), "%s", cfg->control ? cfg->control : "");
    snprintf(d->owner_file, sizeof(d->owner_file), "%s", cfg->owner_file ? cfg->owner_file : panel_owner_file());
    snprintf(d->status_path, sizeof(d->status_path), "%s/class/drm/%s-%s/status", cfg->sysfs_root ? cfg->sysfs_root : "/sys",
             d->card, d->connector);
    d->slot = cfg->slot;
    d->exit_budget_ms = cfg->exit_budget_ms ? cfg->exit_budget_ms : DISP_EXIT_MS;
    d->clock_ms = cfg->clock_ms;
    d->clock_ctx = cfg->clock_ctx;
    d->lease_closing = cfg->lease_closing;
    d->lease_ctx = cfg->lease_ctx;
    d->lfd = -1;
    d->first_fail = -1;
    return d;
}

/* U4 R2 (QMAC 20261207T163236Z finding 2): "display <k> detach"; true once acknowledged: "ok ..." or "err not-attached"
 * (the slot holds nothing: the outcome a detach wants).  Any other reply, or none, leaves it owed. */
static double disp_mono_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}
/* U4 R6: the schedule clock (cfg clock_ms, else CLOCK_MONOTONIC) */
static double disp_now(const disp_t *d)
{
    return d->clock_ms ? d->clock_ms(d->clock_ctx) : disp_mono_ms();
}
/* the bound of the next request: DISP_REQUEST_MS, capped by the deadline when one is set (U4 R3); 0 = none left */
static int request_ms(const disp_t *d)
{
    if (d->deadline <= 0) return DISP_REQUEST_MS;
    double left = d->deadline - disp_mono_ms();
    return left <= 0 ? 0 : left < DISP_REQUEST_MS ? (int)ceil(left) : DISP_REQUEST_MS;
}
static bool send_detach(disp_t *d, const char *why)
{
    char line[64], reply[PANEL_REPLY_MAX] = "";
    snprintf(line, sizeof(line), "display %u detach", d->slot);
    int ms = request_ms(d);
    if (ms <= 0) return false;                     /* the exit budget is spent */
    int r = panel_request(d->control, line, reply, sizeof(reply), ms);
    bool acked = r == 0 && (!strncmp(reply, "ok", 2) || !strcmp(reply, "err not-attached"));
    if (acked || !d->detach_said)
        DLOG(d, "%s: %s: %s%s", why, line, r ? strerror(-r) : reply, acked ? "" : " (owed: retried at every pass)");
    d->detach_said = !acked;
    return acked;
}

/* L118 U6b-2: the lease close (disp-follow.h), at every site that closes the lessee's fd: the hook (what uses the fd
 * stops), the leased CRTC off on the lessee's fd, then the close.  A refused off is logged and the fd closed anyway (the
 * lessor's lease end owes its own off, qdev-host U5). */
static void lease_close(disp_t *d, const char *why)
{
    if (d->lfd < 0) return;
    if (d->lease_closing) d->lease_closing(d->lease_ctx, d->lfd, d->crtc);
    if (d->crtc) {
        errno = 0;
        int r = drmModeSetCrtc(d->lfd, d->crtc, 0, 0, 0, NULL, 0, NULL);
        if (r < 0)
            DLOG(d, "%s: CRTC %u off refused (%s): the lease is closed anyway; the gpu0r's lease end owes its off", why,
                 d->crtc, strerror(r < -1 ? -r : errno ? errno : EIO));
    } else {
        DLOG(d, "%s: no leased CRTC known: nothing put off before the close", why);
    }
    close(d->lfd);
    d->lfd = -1;
    d->crtc = 0;
    if (d->lessor_pidfd >= 0) close(d->lessor_pidfd);
    d->lessor_pidfd = -1;
    d->lessor_pid = -1;
}
bool disp_lease_grant(const disp_t *d, disp_grant_t *g)
{
    if (!d || d->lfd < 0) return false;
    if (g) { g->serial = d->grant_serial; g->lessor_pid = d->lessor_pid; g->lessor_pidfd = d->lessor_pidfd; }
    return true;
}
/* "ok lease <lessee> connector <name> crtc <id>" (U5); a grant that names none: the lessee's one CRTC (a lessee's
 * GETRESOURCES lists only its leased objects) */
static uint32_t grant_crtc(int lfd, const char *reply)
{
    const char *c = strstr(reply, " crtc ");
    unsigned long v = c ? strtoul(c + 6, NULL, 10) : 0;
    if (v && v <= UINT32_MAX) return (uint32_t)v;
    drmModeRes *res = drmModeGetResources(lfd);
    uint32_t id = res && res->count_crtcs == 1 ? res->crtcs[0] : 0;
    if (res) drmModeFreeResources(res);
    return id;
}

static void forget_attach(disp_t *d)   /* F-A: the guest display is no longer attached by this process */
{
    d->sink_held = false;
    free(d->att_line);
    d->att_line = NULL;
}
/* "display <k> detach" if attached or owed (an unacknowledged one stays owed), then the lease closed at once, its CRTC
 * put off first (U6b-2: lease_close) */
static void go_idle(disp_t *d, const char *why)
{
    if (d->attached) {
        d->attached = false;
        d->detach_owed = true;
    }
    forget_attach(d);
    d->kept = false;                  /* SLOT-REPLAY-REFUSED: the owed detach withdraws a kept attach */
    if (d->detach_owed && send_detach(d, why)) d->detach_owed = false;
    if (d->lfd >= 0) {
        lease_close(d, why);
        DLOG(d, "%s: lease closed", why);
    }
    d->status = DISP_IDLE;
    d->first_fail = -1;
    d->next_lease = 0;
    d->probe_due = false;
    d->hotplug_pending = false;
    d->waiting_said = d->empty_said = false;
}

void disp_free(disp_t *d)
{
    if (!d) return;
    /* U4 R3 (QMAC 20261207T172726Z finding 2): one monotonic deadline for the whole exit, the first detach attempt
     * included; every request and pause is capped by what is left; an owed detach still unacknowledged at the deadline
     * is logged.  The lease is closed after the first attempt, as go_idle always does. */
    d->deadline = disp_mono_ms() + d->exit_budget_ms;
    go_idle(d, "exit");
    while (d->detach_owed) {
        double left = d->deadline - disp_mono_ms();
        if (left <= 0) break;
        usleep((useconds_t)((left < DISP_RETRY_FAST_MS ? left : DISP_RETRY_FAST_MS) * 1000));
        if (send_detach(d, "exit")) d->detach_owed = false;
    }
    if (d->detach_owed)
        DLOG(d, "exit: display %u detach still unacknowledged after %u ms", d->slot, d->exit_budget_ms);
    free(d);
}

/* U4 R2 (QMAC 20261207T163236Z finding 1): the lease still holds its objects.  GET_LEASE on the lessee's fd lists them
 * (drm_lease.c drm_mode_get_lease_ioctl); a revoked lease lists none (_drm_lease_revoke), and so do the lessees of a
 * released master (drm_auth.c drm_master_release: a gpu0r that gave the panel up, exited or was replaced); GET_LEASE is
 * DRM_MASTER (drm_ioctl.c), so a lessee whose lease owner is no longer the device's master is refused.  Lost either way. */
/* U4 R3 (QMAC 20261207T172726Z finding 1): libdrm's drmModeGetLease returns NULL also when its allocation or the ioctl
 * fails for another reason; only an empty list (revoked) or EACCES (drm_ioctl_permit: the lessee is not current master;
 * U5's release ends every lease before the panel's DROP_MASTER, and drm_master_release revokes a released master's
 * lessees) are a lost lease.  Any other failure is unknown: the lease is kept and asked again at the next pass. */
typedef enum { LEASE_HELD, LEASE_LOST, LEASE_UNKNOWN } lease_state_t;
static lease_state_t lease_state(const disp_t *d, int *err)
{
    errno = 0;
    drmModeObjectListPtr l = drmModeGetLease(d->lfd);
    if (!l) {
        *err = errno ? errno : EIO;
        return *err == EACCES ? LEASE_LOST : LEASE_UNKNOWN;
    }
    bool held = l->count > 0;
    drmFree(l);
    *err = 0;
    return held ? LEASE_HELD : LEASE_LOST;
}

static bool read_connected(const disp_t *d)
{
    char buf[32] = "";
    FILE *f = fopen(d->status_path, "r");
    if (!f) return false;
    if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
    fclose(f);
    return !strncmp(buf, "connected", 9);
}

/* ------------------------------------------------------------------ the probe (as lessee) and the guest list
 * The refresh, the EDID fields and the guest list rule (transferred from the UD2-W7H kms-bind provider, qdev-host
 * 61b532e) are panel-modes.h's since L130 PANEL-MODES-01, shared with the --kms panel's probe (kms-sink.c): unchanged. */
typedef panel_list_t probe_t;

/* GETCONNECTOR with count_modes 0 from the lessee: a forced probe (drm_mode_getconnector; the lessee is current master
 * while its lessor is).  0, or -errno (the connector is not in the lease) */
static int probe(disp_t *d, probe_t *p)
{
    memset(p, 0, sizeof(*p));
    drmModeRes *res = drmModeGetResources(d->lfd);
    if (!res) return -(errno ? errno : ENODEV);
    int r = -ENOENT;
    for (int i = 0; i < res->count_connectors && r == -ENOENT; i++) {
        drmModeConnector *c = drmModeGetConnector(d->lfd, res->connectors[i]);
        if (!c) continue;
        char nm[32];
        snprintf(nm, sizeof(nm), "%s-%u", drmModeGetConnectorTypeName(c->connector_type) ?: "Unknown", c->connector_type_id);
        if (!strcmp(nm, d->connector)) {
            r = 0;
            panel_list_modes(p, c);
            p->mm_w = c->mmWidth; p->mm_h = c->mmHeight;
            for (int j = 0; j < c->count_props && !p->edid; j++) {
                drmModePropertyRes *pr = drmModeGetProperty(d->lfd, c->props[j]);
                if (!pr) continue;
                if (!strcmp(pr->name, "EDID") && c->prop_values[j]) {
                    drmModePropertyBlobRes *b = drmModeGetPropertyBlob(d->lfd, (uint32_t)c->prop_values[j]);
                    if (b) { panel_list_edid(p, b->data, b->length); drmModeFreePropertyBlob(b); }
                }
                drmModeFreeProperty(pr);
            }
        }
        drmModeFreeConnector(c);
    }
    drmModeFreeResources(res);
    return r;
}

/* "display <k> attach <W>x<H>@<Hz>,... [mm=WxH] [serial=N] [name=<percent-encoded>]" */
static char *attach_line(const disp_t *d, const probe_t *p)
{
    size_t cap = 64 + (size_t)p->n * 48 + 128;
    char *s = malloc(cap);
    if (!s) return NULL;
    size_t o = (size_t)snprintf(s, cap, "display %u attach ", d->slot);
    for (uint32_t i = 0; i < p->n; i++)
        o += (size_t)snprintf(s + o, cap - o, "%s%ux%u@%.6f", i ? "," : "", p->modes[i].w, p->modes[i].h, p->modes[i].hz);
    if (p->mm_w && p->mm_h) o += (size_t)snprintf(s + o, cap - o, " mm=%ux%u", p->mm_w, p->mm_h);
    if (p->edid) o += (size_t)snprintf(s + o, cap - o, " serial=%u", p->serial);
    if (p->name[0]) {
        o += (size_t)snprintf(s + o, cap - o, " name=");
        for (const char *c = p->name; *c; c++) {
            unsigned char u = (unsigned char)*c;
            bool keep = (u >= '0' && u <= '9') || (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == '.' ||
                        u == '-' || u == '_';
            o += (size_t)snprintf(s + o, cap - o, keep ? "%c" : "%%%02X", u);
        }
    }
    return s;
}

/* U4 R7: the pass ends without acting on what is due (kept); the next one is due DISP_POLL_MS after `at`, the time the
 * outcome that stopped it arrived */
static void block(disp_t *d, double at)
{
    d->blocked = true;
    d->retry_at = at + DISP_POLL_MS;
}

/* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: an attach the gpu0r kept ("ok kept ..."; its device stopped but recoverable)
 * ends as the same attach served at once would have: "display <k> status" at each active pass, until its outcome:
 *   pending   no change (asked again at the next pass, the status poll);
 *   attached  attached (the recovering reload applied it);
 *   refused   attach-refused: the lease close, retried at the next hotplug event (a refused attach's terminal);
 *   none      the gpu0r holds no outcome for it (replaced, restarted): uncertain, as an unanswered attach - a detach
 *             owed, then the probe and the attach again once it is acknowledged;
 *   any other reply, a timeout or a transport failure: no change; the pass is blocked (retried DISP_POLL_MS later). */
static disp_status_t kept_check(disp_t *d)
{
    char line[64], want[48], reply[PANEL_REPLY_MAX] = "";
    snprintf(line, sizeof(line), "display %u status", d->slot);
    snprintf(want, sizeof(want), "ok status %u ", d->slot);
    const int r = panel_request(d->control, line, reply, sizeof(reply), DISP_REQUEST_MS);
    const char *w = r == 0 && !strncmp(reply, want, strlen(want)) ? reply + strlen(want) : NULL;
    if (w && !strcmp(w, "pending")) {
        d->status_said = false;
        return d->status;
    }
    if (w && (!strcmp(w, "attached") || !strcmp(w, "refused") || !strcmp(w, "none"))) {
        DLOG(d, "%s: %s", line, reply);
        d->kept = false;
        d->status_said = false;
        if (!strcmp(w, "attached")) {
            d->status = DISP_ATTACHED;
        } else if (!strcmp(w, "refused")) {
            d->attached = false;
            forget_attach(d);
            d->status = DISP_ATTACH_REFUSED;
            lease_close(d, disp_status_name(d->status));
            DLOG(d, "%s: the kept attach was refused when the device recovered: lease closed, retried at the next "
                 "hotplug event", disp_status_name(d->status));
        } else {
            DLOG(d, "the kept attach has no outcome at the gpu0r: reconciled by a detach before anything else");
            forget_attach(d);
            d->attached = false;
            d->detach_owed = true;
            d->probe_due = true;
            d->status = DISP_IDLE;
        }
        return d->status;
    }
    if (!d->status_said) DLOG(d, "%s: %s: the kept attach stays kept, asked again in %d ms", line,
                              r ? strerror(-r) : reply, DISP_POLL_MS);
    d->status_said = true;
    block(d, disp_now(d));
    return d->status;
}

/* D-DISP-HPD-SLEEP-01 F-A (owner ruling 2026-12-26 «1 - A»; analysis apple-virgl _display/ANALYSIS-VM104-DISPLAY-
 * FREEZE-20261226.md section 10): the monitor's connection is not the guest's display set.  The reference host changes a
 * guest display only at its client's request: arm64e 25G83 ParavirtualizedGraphics detachDisplay:port: is reached only
 * from -[_PGDisplay unplug]/dealloc, and the VZ VM service 25C56 (arm64e) unplugs only in its client's remove and
 * reconfigure handlers (the reconfigure: unplug, newDisplayWithDescriptor and setModeList back to back in one block); it
 * has no physical-display input.  So a monitor that disconnects (a TV in standby drops HPD) while attached keeps the
 * guest display attached: its frames stop and the lease closes (as before), no "display <k> detach" is sent.  When it is
 * connected again, the lease and the probe run again; the same attach line means the same display (no guest event),
 * another one is attached by a detach and an attach back to back in that pass (the reference's reconfigure shape). */
static void hold_sink(disp_t *d)
{
    if (!d->sink_held)
        DLOG(d, "disconnected: display %u stays attached (F-A: the monitor's connection is not the guest's display set)",
             d->slot);
    d->sink_held = true;
    if (d->lfd >= 0) {
        lease_close(d, "disconnected");
        DLOG(d, "disconnected: lease closed");
    }
    if (!d->kept) d->status = DISP_ATTACHED;
    d->first_fail = -1;
    d->next_lease = 0;
    d->probe_due = false;
    d->hotplug_pending = false;
    d->waiting_said = d->empty_said = false;
}

/* One pass of the state machine of disp-follow.h, in its order: (1) observe activity and connection; (2) observe the
 * lease (re-evaluated at every active pass, whatever is owed); (3) the owed detach; (4) progress (lease, probe,
 * attach).  U4 R6: every deadline is read from the schedule clock at the event it measures (disp_now at that point),
 * never from a time sampled earlier in the pass.  U4 R8: every pass, the inactive one included, decides its own retry
 * (blocked is cleared first), and disp_step then fixes when the next pass is due (schedule_next). */
static disp_status_t step_pass(disp_t *d, bool hotplug)
{
    d->blocked = false;
    char owner[PANEL_ID_MAX] = "";
    bool active = panel_owner_read(d->owner_file, owner, sizeof(owner)) == 0 && owner[0] && !strcmp(owner, d->vmid);
    bool connected = read_connected(d);
    if (!d->have_view || active != d->was_active || connected != d->was_connected)
        DLOG(d, "%s, %s", active ? "active (display-owner names this VM)" : "inactive", connected ? "connected" : "not connected");
    d->have_view = true; d->was_active = active; d->was_connected = connected;
    if (active && !connected && d->attached && !d->detach_owed) {
        hold_sink(d);
        return d->status;
    }
    if (!active || !connected) {
        go_idle(d, active ? "disconnected" : "the panel is not with this VM");
        /* U4 R8 (QMAC 20261207T191124Z finding 1): an owed detach still unacknowledged after this pass's attempt is
         * retried DISP_POLL_MS after that attempt, read when it returned (paced reconciliation while inactive) */
        if (d->detach_owed) block(d, disp_now(d));
        return d->status;
    }
    /* U4 R2 finding 1: a lease revoked under an unchanged owner (the gpu0r gave the panel up and took it again between
     * passes, or was replaced) is closed and acquired again; an attach made under it is detached first */
    int qerr = 0;
    lease_state_t ls = d->lfd >= 0 ? lease_state(d, &qerr) : LEASE_HELD;
    const double queried_at = disp_now(d);   /* U4 R7: the query's outcome, read when it arrived */
    if (ls == LEASE_UNKNOWN) {
        if (!d->query_said) DLOG(d, "lease query failed (%s): the lease is kept, asked again at the next pass",
                                 strerror(qerr));
        d->query_said = true;
    } else if (d->lfd >= 0) {
        d->query_said = false;
    }
    if (ls == LEASE_LOST) {
        /* U4 R6: a loss confirmed while a detach is already owed (an uncertain attach) closes the fd the same way; the
         * detach stays owed and no new lease is asked until it is acknowledged */
        DLOG(d, "lease lost (%s): closed, acquired again%s", qerr == EACCES ? "not current master: the gpu0r released "
             "the panel" : "revoked: the gpu0r released the panel or was replaced",
             d->attached || d->detach_owed ? " after the owed detach is acknowledged" : "");
        if (d->attached) {
            d->attached = false;
            d->detach_owed = true;
        }
        forget_attach(d);
        d->kept = false;
        lease_close(d, "lease lost");
        d->status = DISP_IDLE;
        d->first_fail = -1;
        d->next_lease = 0;
        d->probe_due = false;
        d->empty_said = false;
    }
    /* U4 R4: a hotplug event that this pass does not act on (an unknown lease, an unacknowledged owed detach) is kept
     * for the next pass, so it is never lost */
    bool hp = hotplug || d->hotplug_pending;
    d->hotplug_pending = false;
    /* U4 R2 finding 2: nothing is attached before an owed detach is acknowledged (the old attach never outlives a new
     * one).  U4 R4 precedence: an owed detach is retried at every pass, an unknown lease observation included (the
     * detach only removes a state; it needs no lease) */
    if (d->detach_owed) {
        if (!send_detach(d, "owed")) { d->hotplug_pending = hp; block(d, disp_now(d)); return d->status; }
        d->detach_owed = false;
    }
    /* U4 R4 (QMAC 20261207T173754Z finding 1): an unknown lease observation changes nothing: no probe, no attach, no
     * lease request or close; the pass ends and the lease is asked again at the next one.  U4 R7 (QMAC
     * 20261207T184945Z finding 1): that next pass is DISP_POLL_MS after the failed query, whatever was due (an overdue
     * re-probe stays due and runs once the lease is known again) */
    if (ls == LEASE_UNKNOWN) { d->hotplug_pending = hp; block(d, queried_at); return d->status; }
    if (d->status == DISP_NO_SLOT) return d->status;              /* until the owner or the connection changes */
    if (d->status == DISP_ATTACH_REFUSED) {
        if (!hp) return d->status;                                /* retried on the next hotplug event */
        d->status = DISP_IDLE;
    }
    if (d->kept) return kept_check(d);
    if (d->attached && !d->sink_held) return d->status;
    if (d->lfd < 0) {
        if (disp_now(d) < d->next_lease) return d->status;
        char line[64], reply[PANEL_REPLY_MAX];
        int fd = -1;
        snprintf(line, sizeof(line), "panel lease %s", d->connector);
        pid_t lpid = -1;
        int lpidfd = -1;
        int r = panel_request_fd_peer(d->control, line, reply, sizeof(reply), &fd, DISP_REQUEST_MS, &lpid, &lpidfd);
        if (r == 0 && !strncmp(reply, "ok lease ", 9) && fd >= 0) {
            d->lfd = fd;
            d->grant_serial++;                        /* L177 R2: this grant and the instance that made it */
            d->lessor_pid = lpid;
            d->lessor_pidfd = lpidfd;
            d->crtc = grant_crtc(fd, reply);          /* U6b-2: the CRTC put off before this lease is closed */
            d->first_fail = -1;
            d->next_lease = 0;
            d->probe_due = true;
            d->waiting_said = false;
            DLOG(d, "%s", reply);
        } else {
            if (fd >= 0) close(fd);
            if (lpidfd >= 0) close(lpidfd);
            /* U4 R6: the retry is scheduled from the refusal (the reply, or the request's failure), read now; the fast
             * window from the first refusal of this attempt */
            const double refused_at = disp_now(d);
            if (d->first_fail < 0) d->first_fail = refused_at;
            d->next_lease = refused_at + (refused_at - d->first_fail < DISP_RETRY_FAST_FOR_MS ? DISP_RETRY_FAST_MS
                                                                                            : DISP_RETRY_SLOW_MS);
            d->status = DISP_WAITING_LEASE;
            if (!d->waiting_said) DLOG(d, "waiting-lease: %s: %s", line, r ? strerror(-r) : reply);
            d->waiting_said = true;
            return d->status;
        }
    }
    /* U4 R5 (QMAC 20261207T175527Z finding 2): probe-empty with a held lease is probed again at a bounded pace
     * (DISP_REPROBE_MS) whether or not a hotplug event arrives: without an event socket (qdev-disp's 250 ms status poll)
     * a connector that stays connected while its modes appear has no event at all */
    const bool reprobe = d->status == DISP_PROBE_EMPTY && disp_now(d) >= d->next_probe;
    if (!d->probe_due && !hp && !reprobe) return d->status;
    probe_t *p = calloc(1, sizeof(*p));
    if (!p) {
        /* U4 R7 (QMAC 20261207T184945Z finding 2): the probe did not run, so what made it due stays (the fresh lease's
         * probe_due, the hotplug event, the overdue re-probe); the next pass is DISP_POLL_MS after the failure */
        if (!d->alloc_said) DLOG(d, "probe: %s: tried again in %d ms", strerror(ENOMEM), DISP_POLL_MS);
        d->alloc_said = true;
        d->hotplug_pending = hp;
        block(d, disp_now(d));
        return d->status;
    }
    d->alloc_said = false;
    d->probe_due = false;   /* U4 R7: cleared only once the probe runs */
    int pr = probe(d, p);
    if (pr < 0 || p->n == 0) {
        if (!d->empty_said) DLOG(d, "probe-empty: %s", pr < 0 ? strerror(-pr) : "no mode; probed again on a hotplug event "
                                 "or every 1 s");
        d->empty_said = true;
        d->status = DISP_PROBE_EMPTY;
        d->next_probe = disp_now(d) + DISP_REPROBE_MS;   /* U4 R6: from the empty probe's return, read now */
        free(p);
        return d->status;
    }
    d->empty_said = false;
    char *line = attach_line(d, p);
    free(p);
    if (d->sink_held && d->attached) {
        if (!line) {                      /* no descriptor to compare: still held, probed again after DISP_POLL_MS */
            d->probe_due = true;
            block(d, disp_now(d));
            return d->status;
        }
        if (d->att_line && !strcmp(line, d->att_line)) {
            DLOG(d, "connected again: the same display (its attach line unchanged): no guest event");
            free(line);
            d->sink_held = false;
            d->status = d->kept ? DISP_ATTACH_KEPT : DISP_ATTACHED;
            return d->status;
        }
        DLOG(d, "connected again with another descriptor: display %u detached and attached back to back", d->slot);
        d->attached = false;
        d->kept = false;
        forget_attach(d);
        if (!send_detach(d, "reconfigure")) {
            /* the owed detach rule (U4 R2): nothing is attached before it is acknowledged */
            d->detach_owed = true;
            d->probe_due = true;
            d->status = DISP_IDLE;
            free(line);
            block(d, disp_now(d));
            return d->status;
        }
    }
    char reply[PANEL_REPLY_MAX] = "";
    int r = line ? panel_request(d->control, line, reply, sizeof(reply), DISP_REQUEST_MS) : -ENOMEM;
    DLOG(d, "%s: %s", line ? line : "display attach", r ? strerror(-r) : reply);
    if (r == 0 && !strncmp(reply, "ok", 2)) {    /* F-A: the guest's descriptor, compared when the monitor is back */
        free(d->att_line);
        d->att_line = line;
        line = NULL;
    }
    free(line);
    if (r == 0 && !strncmp(reply, "ok kept ", 8)) {
        /* SLOT-REPLAY-REFUSED: the gpu0r kept it (its device is stopped); its outcome is read at the next passes */
        d->attached = true;
        d->kept = true;
        d->status_said = false;
        d->status = DISP_ATTACH_KEPT;
    } else if (r == 0 && !strncmp(reply, "ok", 2)) {
        d->attached = true;
        d->status = DISP_ATTACHED;
    } else if (r != 0 || strncmp(reply, "err ", 4)) {
        /* U4 R2 finding 2: unanswered (timeout, transport error, no reply) or, U4 R4, answered with neither "ok..."
         * nor "err ...": the gpu0r may have applied it.  A detach is owed (at the next pass while active, at once on
         * deactivation); the lease stays, and after the detach's acknowledgement the probe and the attach run again */
        DLOG(d, "attach %s: reconciled by a detach before anything else", r ? "unanswered" : "answered malformed");
        d->detach_owed = true;
        d->probe_due = true;
        d->status = DISP_IDLE;
    } else {
        d->status = r == 0 && !strcmp(reply, "err no-slot") ? DISP_NO_SLOT : DISP_ATTACH_REFUSED;
        lease_close(d, disp_status_name(d->status));
        DLOG(d, "%s: lease closed", disp_status_name(d->status));
    }
    return d->status;
}

/* U4 R8 (QMAC 20261207T191124Z): when the next pass is due, fixed at the end of every pass from that pass's own state,
 * read at its end.  U4 R9 (QMAC 20261207T192340Z finding 1): the earliest pending deadline, and one already due (it came
 * due while the pass ran: a slow request, preemption) means at once.  The pending deadlines: a blocked pass's retry (U4
 * R7; it replaces the others, which that pass could not act on), else the lease retry of waiting-lease and the paced
 * re-probe of probe-empty; and the status poll DISP_POLL_MS after the pass, the only spacing, for a pass that left
 * nothing due sooner.  Every deadline was set at an event at least DISP_RETRY_FAST_MS before it (a refusal, an empty
 * probe's return, a blocked outcome) and a pass at a deadline acts on it, so passes without a hotplug event stay at
 * most 1000 / DISP_RETRY_FAST_MS + 1 in any second. */
static void schedule_next(disp_t *d)
{
    const double end = disp_now(d);
    double due = end + DISP_POLL_MS;     /* the status poll */
    if (d->blocked) {
        if (d->retry_at < due) due = d->retry_at;
    } else {
        if (d->status == DISP_WAITING_LEASE && d->lfd < 0 && d->next_lease < due) due = d->next_lease;
        if (d->status == DISP_PROBE_EMPTY && d->lfd >= 0 && d->next_probe < due) due = d->next_probe;   /* U4 R6 */
    }
    if (due < end) due = end;            /* already due: the next pass at once */
    d->due_at = due;
}

disp_status_t disp_step(disp_t *d, bool hotplug)
{
    const disp_status_t st = step_pass(d, hotplug);
    schedule_next(d);
    return st;
}

/* U4 R8 (QMAC 20261207T191124Z finding 2): the loop rule of disp-follow.h.  A relevant hotplug event runs a pass at
 * once; any other wakeup runs one only once the next pass is due (disp_next_ms() has elapsed), so an unrelated uevent,
 * a signal interruption or an early poll return keeps the schedule (a blocked pass's retry included). */
bool disp_wakeup(disp_t *d, bool hotplug)
{
    if (!hotplug && disp_now(d) < d->due_at) return false;
    (void)disp_step(d, hotplug);
    return true;
}

int disp_next_ms(const disp_t *d)
{
    /* U4 R8: the time until the next pass is due (schedule_next), at most DISP_POLL_MS; 0 only once it is due */
    double w = ceil(d->due_at - disp_now(d));
    if (w < 0) w = 0;
    return w < DISP_POLL_MS ? (int)w : DISP_POLL_MS;
}

/* "ACTION@DEVPATH\0KEY=VALUE\0..." (kobject_uevent; drm_sysfs_hotplug_event: SUBSYSTEM=drm, HOTPLUG=1) */
bool disp_uevent_is_hotplug(const disp_t *d, const char *msg, size_t len)
{
    bool change = false, drm = false, hp = false;
    const char *devpath = NULL;
    for (size_t i = 0; i < len;) {
        const char *s = msg + i;
        size_t n = strnlen(s, len - i);
        if (i == 0) {
            const char *at = memchr(s, '@', n);
            if (at) { change = (size_t)(at - s) == 6 && !strncmp(s, "change", 6); devpath = at + 1; }
        } else if (!strncmp(s, "ACTION=", 7)) change = !strcmp(s + 7, "change");
        else if (!strncmp(s, "SUBSYSTEM=", 10)) drm = !strcmp(s + 10, "drm");
        else if (!strncmp(s, "HOTPLUG=", 8)) hp = !strcmp(s + 8, "1");
        else if (!strncmp(s, "DEVPATH=", 8)) devpath = s + 8;
        i += n + 1;
    }
    if (!change || !drm || !hp || !devpath) return false;
    const char *base = strrchr(devpath, '/');
    return !strcmp(base ? base + 1 : devpath, d->card);
}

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
    case DISP_ATTACH_KEPT: return "attach-kept";
    }
    return "?";
}
int disp_lease_fd(const disp_t *d) { return d->lfd; }
uint32_t disp_lease_crtc(const disp_t *d) { return d->lfd >= 0 ? d->crtc : 0; }
