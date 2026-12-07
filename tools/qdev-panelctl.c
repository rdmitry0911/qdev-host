/* qdev-panelctl - move the --kms panel between qdev-host instances (PANEL-HANDOVER-01; panel-owner.h).
 *
 *   qdev-panelctl [OPTIONS] switch VMID   release by the owner recorded in display-owner, then take by VMID's instance;
 *                                         the previous owner takes the panel back when that fails
 *   qdev-panelctl [OPTIONS] status        the recorded owner and what its instance says
 * Options:
 *   --owner-file PATH   display-owner (default $QDEV_PANEL_OWNER_FILE, else /run/qdev-host/display-owner)
 *   --sockets TEMPLATE  where a VMID's control socket is: %v = the VMID, a glob(3) pattern; the socket of that VM which
 *                       answers "panel status" is its panel instance (default $QDEV_PANEL_SOCKETS, else
 *                       PANEL_SOCKETS_DEFAULT: any device of the VM in the qdev-host unit layout
 *                       /run/qdev-host/<vmid>-<devid>/control.sock; /run/qdev-host/%v-gpu0r/control.sock names the GPU
 *                       device only)
 *   --timeout MS        bound of a "panel status" request (default 3000)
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
            "switch VMID | status\n");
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
    if (i < argc && !strcmp(argv[i], "status") && i + 1 == argc) {
        char id[PANEL_ID_MAX], sock[4096], rep[PANEL_REPLY_MAX];
        int r = panel_owner_read(file, id, sizeof(id));
        if (r < 0) { printf("display-owner=? (%s: %s)\n", file, strerror(-r)); return 1; }
        if (!id[0]) { printf("display-owner=none\n"); return 0; }
        r = panel_resolve(tmpl, id, sock, sizeof(sock), timeout < 1000 ? timeout : 1000);
        if (r) { printf("display-owner=%s instance=%s\n", id, r == -ENOENT ? "gone" : strerror(-r)); return 1; }
        r = panel_request(sock, "panel status", rep, sizeof(rep), timeout);
        printf("display-owner=%s instance=%s socket=%s\n", id, r ? strerror(-r) : rep, sock);
        return !r && !strcmp(rep, "owner") ? 0 : 1;
    }
    return usage();
}
