/* qdev-panelctl - move the --kms panel between qdev-host instances (PANEL-HANDOVER-01; panel-owner.h).
 *
 *   qdev-panelctl [OPTIONS] switch VMID   release by the owner recorded in display-owner, then take by VMID's instance;
 *                                         the previous owner takes the panel back when that fails
 *   qdev-panelctl [OPTIONS] status        the recorded owner and what its instance says
 *   qdev-panelctl [OPTIONS] failover VMID | failover --instance VMID-DEVID
 *                                         L124 PANEL-FAILOVER-01 (panel-owner.h panel_failover, orphan_only): when
 *                                         display-owner still names VMID and its panel instance is gone (a crash), the
 *                                         record is cleared and the panel goes to the seat ring's previous owner or next
 *                                         guest (QDEV_PANEL_RING_CMD, default "v-aux-seat status").  Otherwise nothing
 *                                         (one read of display-owner).  Within PANEL_FAILOVER_TOTAL_MS.  The device
 *                                         units run it as ExecStopPost=-... --instance %i.  Exit: 0 handed, 1 no ring
 *                                         guest took it (display-owner none), 2 nothing to do, 3 failed, 4 pending (a
 *                                         take may still go on: accepted and unfinished, unanswered, or already active;
 *                                         R2).
 * Options:
 *   --owner-file PATH   display-owner (default $QDEV_PANEL_OWNER_FILE, else /run/qdev-host/display-owner)
 *   --sockets TEMPLATE  where a VMID's control socket is: %v = the VMID, a glob(3) pattern; the socket of that VM which
 *                       answers "panel status" is its panel instance (default $QDEV_PANEL_SOCKETS, else
 *                       PANEL_SOCKETS_DEFAULT: any device of the VM in the qdev-host unit layout
 *                       /run/qdev-host/<vmid>-<devid>/control.sock; /run/qdev-host/%v-gpu0r/control.sock names the GPU
 *                       device only)
 *   --timeout MS        bound of a "panel status" probe, at most 1000 (default 3000: 1000); "status" prints the probe's
 *                       instance=owner|standby|waiting|ambiguous|unknown|gone|error (take-present R8 C6)
 *   --transition-timeout MS  bound of a "panel release" / "panel take" request (default PANEL_TRANSITION_MS, 60000):
 *                       the instance answers once its DRM side ended, which the kernel holds while another DRM client
 *                       holds a modeset lock (L124 D-PANELCTL-TIMEOUT: 3.6-32 s on the stand)
 * Exit: 0 done; 1 refused or failed, the panel with its previous owner (or with nobody when it had none); 2 the previous
 * owner did not take the panel back (it may be dark); 64 usage.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "panel-owner.h"

static int usage(void)
{
    fprintf(stderr, "usage: qdev-panelctl [--owner-file PATH] [--sockets TEMPLATE] [--timeout MS] [--transition-timeout MS] "
            "switch VMID | status | failover VMID | failover --instance VMID-DEVID\n");
    return 64;
}

int main(int argc, char **argv)
{
    const char *file = panel_owner_file(), *tmpl = panel_sockets_template();
    int timeout = 3000, transition = PANEL_TRANSITION_MS, i = 1;
    for (; i < argc && !strncmp(argv[i], "--", 2); i++) {
        if (i + 1 >= argc) return usage();
        if (!strcmp(argv[i], "--owner-file")) file = argv[++i];
        else if (!strcmp(argv[i], "--sockets")) tmpl = argv[++i];
        else if (!strcmp(argv[i], "--timeout") || !strcmp(argv[i], "--transition-timeout")) {
            bool t = !strcmp(argv[i], "--transition-timeout");
            char *end; long v = strtol(argv[++i], &end, 10);
            if (*end || v < 1 || v > 600000) return usage();
            *(t ? &transition : &timeout) = (int)v;
        } else return usage();
    }
    if (i < argc && !strcmp(argv[i], "switch") && i + 2 == argc) {
        char msg[1024];
        int r = panel_switch(file, tmpl, argv[i + 1], timeout, transition, msg, sizeof(msg));
        fprintf(r ? stderr : stdout, "%s\n", msg);
        return r;
    }
    /* L124 PANEL-FAILOVER-01: "failover VMID" | "failover --instance VMID-DEVID" (the device units' ExecStopPost, %i) */
    if (i < argc && !strcmp(argv[i], "failover") && (i + 2 == argc || (i + 3 == argc && !strcmp(argv[i + 1], "--instance")))) {
        char id[PANEL_ID_MAX], ctl[4096], msg[1024];
        if (i + 3 == argc) {                       /* the id qdev-host derives from its default control path */
            int len = snprintf(ctl, sizeof(ctl), "/run/qdev-host/%s/control.sock", argv[i + 2]);
            if (len < 0 || (size_t)len >= sizeof(ctl) || strchr(argv[i + 2], '/') ||
                panel_id_derive(NULL, ctl, NULL, id, sizeof(id)) < 0) {
                printf("failover %s: skipped: no VMID in the instance name\n", argv[i + 2]);
                return PANEL_FAILOVER_SKIPPED;
            }
        } else {
            snprintf(id, sizeof(id), "%s", argv[i + 1]);
        }
        int r = panel_failover(file, tmpl, panel_ring_command(), id, true, PANEL_FAILOVER_TOTAL_MS, msg, sizeof(msg));
        printf("failover %s: %s\n", id, msg);
        return r;
    }
    if (i < argc && !strcmp(argv[i], "status") && i + 1 == argc) {
        char id[PANEL_ID_MAX], why[400];
        int r = panel_owner_read(file, id, sizeof(id));
        if (r < 0) { printf("display-owner=? (%s: %s)\n", file, strerror(-r)); return 1; }
        if (!id[0]) { printf("display-owner=none\n"); return 0; }
        /* take-present R8 C6: one probe (no second request); its answer is the status */
        panel_probe_t p = panel_probe(tmpl, id, timeout < 1000 ? timeout : 1000);
        switch (panel_decide(&p)) {
        case PANEL_LIVE:
            if (p.answered == 1) {
                printf("display-owner=%s instance=%s socket=%s\n", id, p.owner ? "owner" : "standby", p.path);
                return p.owner ? 0 : 1;
            }
            printf("display-owner=%s instance=ambiguous (more than one panel instance answers)\n", id);
            return 1;
        case PANEL_GONE:
        case PANEL_SILENT:
            printf("display-owner=%s instance=gone\n", id);
            return 1;
        case PANEL_HOLD:
            if (p.seen == PANEL_SEEN_WAITING)
                printf("display-owner=%s instance=waiting (%s: a panel transition is under way)\n", id, strerror(ETIMEDOUT));
            else if (p.seen == PANEL_SEEN_AMBIGUOUS)
                printf("display-owner=%s instance=ambiguous (more than one panel instance answers)\n", id);
            else
                printf("display-owner=%s instance=unknown (%s)\n", id, panel_probe_text(&p, why, sizeof(why)));
            return 1;
        case PANEL_ERROR:
            printf("display-owner=%s instance=error (%s)\n", id, panel_probe_text(&p, why, sizeof(why)));
            return 1;
        }
        return 1;
    }
    return usage();
}
