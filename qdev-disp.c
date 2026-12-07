/* qdev-disp: the per-connector display process of a VM (<vmid>-disp<k>, L118 U4): runs disp-follow.c (see
 * disp-follow.h) from a poll loop on the kernel's uevent socket (NETLINK_KOBJECT_UEVENT) and the next-pass timer.
 *
 *   qdev-disp --vmid ID --connector NAME --card cardN --slot K [--control SOCKET] [--owner-file PATH] [--sysfs-root DIR]
 *
 * --control defaults to this VM's gpu0r control socket /run/qdev-host/<vmid>-gpu0r/control.sock; --owner-file to
 * panel_owner_file() (QDEV_PANEL_OWNER_FILE or /run/qdev-host/display-owner).  SIGTERM / SIGINT: "display <k> detach"
 * if attached, the lease closed, exit 0.  Without a uevent socket the status poll (DISP_POLL_MS) alone sees hotplug.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/netlink.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include "disp-follow.h"
#include "panel-owner.h"

static double mono_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void usage(void)
{
    fprintf(stderr, "usage: qdev-disp --vmid ID --connector NAME --card cardN --slot K [--control SOCKET] "
                    "[--owner-file PATH] [--sysfs-root DIR]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    static const struct option o[] = {
        { "vmid", 1, 0, 'v' }, { "connector", 1, 0, 'c' }, { "card", 1, 0, 'k' }, { "slot", 1, 0, 's' },
        { "control", 1, 0, 'C' }, { "owner-file", 1, 0, 'o' }, { "sysfs-root", 1, 0, 'r' }, { 0, 0, 0, 0 } };
    disp_cfg_t cfg = { .sysfs_root = "/sys" };
    char control[256] = "";
    long slot = -1;
    for (int ch; (ch = getopt_long(argc, argv, "", o, NULL)) != -1;) {
        switch (ch) {
        case 'v': cfg.vmid = optarg; break;
        case 'c': cfg.connector = optarg; break;
        case 'k': cfg.card = optarg; break;
        case 's': slot = strtol(optarg, NULL, 10); break;
        case 'C': cfg.control = optarg; break;
        case 'o': cfg.owner_file = optarg; break;
        case 'r': cfg.sysfs_root = optarg; break;
        default: usage();
        }
    }
    if (!cfg.vmid || !panel_id_valid(cfg.vmid) || !cfg.connector || !cfg.card || slot < 1 || slot > 15) usage();
    cfg.slot = (unsigned)slot;
    if (!cfg.control) {
        snprintf(control, sizeof(control), "/run/qdev-host/%s-gpu0r/control.sock", cfg.vmid);
        cfg.control = control;
    }
    if (!cfg.owner_file) cfg.owner_file = panel_owner_file();

    sigset_t ss;
    sigemptyset(&ss); sigaddset(&ss, SIGTERM); sigaddset(&ss, SIGINT);
    sigprocmask(SIG_BLOCK, &ss, NULL);
    int sfd = signalfd(-1, &ss, SFD_CLOEXEC);
    int nl = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (nl >= 0 && bind(nl, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(nl); nl = -1; }
    if (nl < 0) fprintf(stderr, "qdev-disp: no uevent socket (%s): hotplug seen by the %d ms status poll only\n",
                        strerror(errno), DISP_POLL_MS);

    disp_t *d = disp_new(&cfg);
    if (!d) return 1;
    disp_status_t last = DISP_IDLE;
    bool hotplug = false;
    for (;;) {
        double now = mono_ms();
        disp_status_t st = disp_step(d, now, hotplug);
        hotplug = false;
        if (st != last) fprintf(stderr, "qdev-disp %s-disp%u %s: status %s\n", cfg.vmid, cfg.slot, cfg.connector,
                                disp_status_name(st));
        last = st;
        struct pollfd p[2] = { { .fd = sfd, .events = POLLIN }, { .fd = nl, .events = POLLIN } };
        int r = poll(p, nl >= 0 ? 2 : 1, disp_next_ms(d, mono_ms()));
        if (r < 0 && errno != EINTR) break;
        if (r > 0 && (p[0].revents & POLLIN)) break;
        if (r > 0 && nl >= 0 && (p[1].revents & POLLIN)) {
            char buf[8192];
            ssize_t n = recv(nl, buf, sizeof(buf), MSG_DONTWAIT);
            if (n > 0 && disp_uevent_is_hotplug(d, buf, (size_t)n)) hotplug = true;
        }
    }
    disp_free(d);
    if (nl >= 0) close(nl);
    return 0;
}
