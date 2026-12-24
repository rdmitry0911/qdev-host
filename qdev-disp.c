/* qdev-disp: the per-connector display process of a VM (<vmid>-disp<k>, L118 U4): runs disp-follow.c (see
 * disp-follow.h) from a GLib main loop on the kernel's uevent socket (NETLINK_KOBJECT_UEVENT) and the next-pass timer.
 *
 *   qdev-disp --vmid ID --connector NAME --card cardN --slot K [--control SOCKET] [--owner-file PATH] [--sysfs-root DIR]
 *             [--display-socket PATH] [--kms-copy]
 *
 * --control defaults to this VM's gpu0r control socket /run/qdev-host/<vmid>-gpu0r/control.sock; --owner-file to
 * panel_owner_file() (QDEV_PANEL_OWNER_FILE or /run/qdev-host/display-owner).  SIGTERM / SIGINT: "display <k> detach"
 * if attached, the lease closed, exit 0.  Without a uevent socket the status poll (DISP_POLL_MS) alone sees hotplug.
 *
 * L118 U6b-2 DISP-SLOT-SCANOUT-01: while disp-follow holds the lease and the slot is attached, the guest display slot's
 * frames are scanned out on the leased CRTC: a lessee sink on the lessee's fd (kms-sink.h kms_open_lessee: the CRTC of
 * the grant, never SET/DROP_MASTER) fed by the slot's Display1 receiver (disp-frames.h) on --display-socket, by default
 * display<K>.sock in the control socket's directory (the gpu0r's per-slot export, U6b-1).  --kms-copy: the copy path
 * only (no udmabuf zero-copy of the received slots).  Both stop when the slot is no longer attached, and at every lease
 * close before the fd goes (cfg.lease_closing): the receiver first, then the sink, whose close puts the CRTC off when
 * it lit it; then disp-follow puts the leased CRTC off itself and closes the fd (disp-follow.h "the lease close").
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <linux/netlink.h>
#include <sys/socket.h>
#include <glib.h>
#include <glib-unix.h>
#include "disp-follow.h"
#include "disp-frames.h"
#include "kms-sink.h"
#include "panel-owner.h"

typedef struct {
    disp_cfg_t cfg;
    disp_t *d;
    char tag[96];
    const char *display_socket;
    bool kms_copy;
    kms_t *k;                             /* the lessee sink of lease fd k_fd (NULL none) */
    dframes_t *f;                         /* its slot receiver */
    int k_fd;
    bool open_said;
    /* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2: the grant whose sink's off was refused while the slot's frames were on
     * it (dframes_parked): its serial, its lessor (pid, a dup of the grant's pidfd); unprovable: no proof can come */
    bool parked_pending, parked_unprovable, parked_other_said;
    uint64_t parked_serial;
    pid_t parked_pid;
    int parked_pidfd;
    GMainLoop *loop;
    guint step_src;                       /* the next-pass timer */
    disp_status_t last;
    int nl;
    guint nl_src;                         /* its watch */
    unsigned stats_s;                     /* L177 D1-RECV-STATS: --stats-interval (0: off) */
    guint stats_src;
    gint64 stats_t0;                      /* the window's start (monotonic us) */
} app_t;

static void usage(void)
{
    fprintf(stderr, "usage: qdev-disp --vmid ID --connector NAME --card cardN --slot K [--control SOCKET] "
                    "[--owner-file PATH] [--sysfs-root DIR] [--display-socket PATH] [--kms-copy] [--stats-interval S]\n");
    exit(2);
}

/* the receiver first (no frame reaches the sink after it), then the sink (its close puts the CRTC off when it lit it) */
static void frames_stop(app_t *a, const char *why)
{
    if (!a->k && !a->f) return;
    if (a->f) { dframes_free(a->f); a->f = NULL; }
    if (a->k) { kms_close(a->k); a->k = NULL; }
    a->k_fd = -1;
    fprintf(stderr, "qdev-disp %s: frames stopped (%s)\n", a->tag, why);
}
/* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF R2 (QMAC 20261223T182130Z finding 1): the slot's receivers parked at a refused
 * off (disp-frames.h) get their Off only with the owning lessor's acknowledged off of the grant their sink used.  The
 * proof read here: a later grant for this process's connector (fixed: --connector) from the same lessor process, alive
 * from that grant to the check (its pidfd not readable; a pid is not reused while its process lives).  That lessor's
 * kms_lease (qdev-host U5, kms-sink.c) reconciles its records first and refuses a connector that still has one, and a
 * record leaves only once its CRTC off was acknowledged (lease_end "off, revoke, off", or lease_reconcile's owed off;
 * the lessor's kms_t lives as long as its process); so the old grant's CRTC is off.  No such grant, another lessor, a
 * lessor gone or unknown: the hold stays (the producer's L124 exit terminal remains at this process's exit) */
static void parked_note(app_t *a, const disp_grant_t *g)
{
    if (!g || g->lessor_pid <= 0 || g->lessor_pidfd < 0) {
        if (!a->parked_unprovable)
            fprintf(stderr, "qdev-disp %s: frames: the refused-off grant's lessor is not known: the slot stays held until "
                            "this process exits\n", a->tag);
        a->parked_pending = a->parked_unprovable = true;
        return;
    }
    if (a->parked_pending && a->parked_pid != g->lessor_pid) {
        fprintf(stderr, "qdev-disp %s: frames: refused-off grants of two lessors (pid %d, %d): the slot stays held until "
                        "this process exits\n", a->tag, (int)a->parked_pid, (int)g->lessor_pid);
        a->parked_unprovable = true;
        return;
    }
    if (!a->parked_pending) {
        a->parked_pidfd = fcntl(g->lessor_pidfd, F_DUPFD_CLOEXEC, 0);
        if (a->parked_pidfd < 0) { a->parked_pending = true; parked_note(a, NULL); return; }
        a->parked_pid = g->lessor_pid;
    }
    a->parked_pending = true;
    a->parked_other_said = false;
    if (g->serial > a->parked_serial) a->parked_serial = g->serial;
    fprintf(stderr, "qdev-disp %s: frames: the slot is held until lessor pid %d acknowledges the off of grant %llu "
                    "(a later grant of this connector from it)\n", a->tag, (int)a->parked_pid,
            (unsigned long long)a->parked_serial);
}
static void parked_check(app_t *a)
{
    if (!a->parked_pending || a->parked_unprovable) return;
    disp_grant_t g;
    if (!disp_lease_grant(a->d, &g) || g.serial <= a->parked_serial) return;
    if (g.lessor_pid != a->parked_pid) {
        if (!a->parked_other_said)
            fprintf(stderr, "qdev-disp %s: frames: grant %llu is another lessor's (pid %d, not %d): no proof for the "
                            "refused-off grant; the slot stays held\n", a->tag, (unsigned long long)g.serial,
                    (int)g.lessor_pid, (int)a->parked_pid);
        a->parked_other_said = true;
        return;
    }
    struct pollfd p = { .fd = a->parked_pidfd, .events = POLLIN };
    if (poll(&p, 1, 0) != 0) {
        fprintf(stderr, "qdev-disp %s: frames: lessor pid %d exited (or is not observable) since the refused-off grant: "
                        "the slot stays held until this process exits\n", a->tag, (int)a->parked_pid);
        a->parked_unprovable = true;
        return;
    }
    fprintf(stderr, "qdev-disp %s: frames: grant %llu of this connector from lessor pid %d: the refused-off grant's off "
                    "acknowledged (its record reconciled)\n", a->tag, (unsigned long long)g.serial, (int)g.lessor_pid);
    dframes_parked_off_acknowledged();
    close(a->parked_pidfd);
    a->parked_pidfd = -1;
    a->parked_pending = false;
    a->parked_serial = 0;
}
/* disp-follow.h cfg.lease_closing: called at every lease close, before the CRTC off and the close of lfd */
static void on_lease_closing(void *ctx, int lfd, uint32_t crtc)
{
    app_t *a = ctx;
    disp_grant_t g;
    const bool have = a->d && disp_lease_grant(a->d, &g);   /* the closing lease's grant (still held in the hook) */
    const unsigned before = dframes_parked();
    frames_stop(a, "the lease closes");
    if (dframes_parked() > before) parked_note(a, have ? &g : NULL);
}
/* after every pass: the frames run exactly while the slot is attached on a held lease */
static void frames_sync(app_t *a)
{
    const int lfd = disp_lease_fd(a->d);
    if (disp_status(a->d) != DISP_ATTACHED || lfd < 0) { frames_stop(a, "not attached"); return; }
    if (a->k && a->k_fd == lfd) return;
    frames_stop(a, "another lease");
    a->k = kms_open_lessee(lfd, 0, disp_lease_crtc(a->d), false);
    if (!a->k) {
        if (!a->open_said) fprintf(stderr, "qdev-disp %s: no lessee sink on the lease (%s): tried again at every pass\n",
                                   a->tag, strerror(errno));
        a->open_said = true;
        return;
    }
    a->open_said = false;
    kms_set_allow_zero_copy(a->k, !a->kms_copy);
    kms_set_recv_stats(a->k, a->stats_s > 0);   /* L177 D1-RECV-STATS: each new sink, before any frame reaches it */
    a->k_fd = lfd;
    a->f = dframes_new_ex(a->display_socket, a->k, a->tag, a->stats_s > 0);
}

/* One wakeup of the loop.  Whether it runs a pass is disp_wakeup's rule (disp-follow.h, U4 R8/R9): a relevant hotplug
 * event at once, anything else only once the next pass is due; the pass reads the schedule clock itself (U4 R6).  After
 * a pass the frames follow its outcome.  The next-pass timer is then armed at disp_next_ms(), whether or not a pass ran
 * (a timer that fired before the due time runs none and keeps the schedule). */
static gboolean step_cb(gpointer data);
static void wake(app_t *a, bool hotplug)
{
    if (disp_wakeup(a->d, hotplug)) {
        const disp_status_t st = disp_status(a->d);
        if (st != a->last) fprintf(stderr, "qdev-disp %s: status %s\n", a->tag, disp_status_name(st));
        a->last = st;
        parked_check(a);                  /* before frames_sync may register a receiver on a new lease */
        frames_sync(a);
    }
    if (a->step_src) g_source_remove(a->step_src);
    a->step_src = g_timeout_add((guint)disp_next_ms(a->d), step_cb, a);
}
static gboolean step_cb(gpointer data)
{
    app_t *a = data;
    a->step_src = 0;                      /* this source ends on return; wake arms the next one */
    wake(a, false);
    return G_SOURCE_REMOVE;
}
/* a relevant hotplug event (disp_uevent_is_hotplug) wakes the loop with hotplug; any other uevent is no wakeup of the
 * follower at all: the timer keeps the schedule */
static gboolean uevent_cb(gint fd, GIOCondition cond, gpointer data)
{
    app_t *a = data;
    char buf[8192];
    ssize_t n = recv(fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (n > 0 && disp_uevent_is_hotplug(a->d, buf, (size_t)n)) wake(a, true);
    return G_SOURCE_CONTINUE;
}
/* L177 D1-RECV-STATS (behaviour-neutral diagnostic, --stats-interval S): every S s one line with the window's flips
 * (request -> event), cursor ioctls (no flip pending / a flip pending) and the MouseSet backlog of the current sink and
 * receiver (kms_recv_stats, dframes_stats), then a new window; nothing while no sink is open */
static gboolean stats_cb(gpointer data)
{
    app_t *a = data;
    const gint64 now = g_get_monotonic_time();
    const double dt = (now - a->stats_t0) / 1e6;
    a->stats_t0 = now;
    if (!a->k) return G_SOURCE_CONTINUE;
    kms_recv_stats_t r;
    dframes_stats_t m;
    kms_recv_stats(a->k, &r, true);
    dframes_stats(a->f, &m, true);
    fprintf(stderr, "qdev-disp %s: recv-stats %.1f s: flips %llu (%.1f/s) req->event avg %.2f max %.2f ms; cursor ioctls "
                    "idle %llu avg %.2f max %.2f ms, flip-pending %llu avg %.2f max %.2f ms; mouse_set %llu backlog max %u "
                    "(received %llu)\n", a->tag, dt, (unsigned long long)r.flips, dt > 0 ? r.flips / dt : 0.0,
            r.flips ? r.flip_ms_sum / r.flips : 0.0, r.flip_ms_max,
            (unsigned long long)r.cursor_ioctls[0], r.cursor_ioctls[0] ? r.cursor_ms_sum[0] / r.cursor_ioctls[0] : 0.0,
            r.cursor_ms_max[0],
            (unsigned long long)r.cursor_ioctls[1], r.cursor_ioctls[1] ? r.cursor_ms_sum[1] / r.cursor_ioctls[1] : 0.0,
            r.cursor_ms_max[1], (unsigned long long)m.mouse_sets, m.backlog_max, (unsigned long long)m.mouse_received);
    return G_SOURCE_CONTINUE;
}
static gboolean signal_cb(gpointer data)
{
    app_t *a = data;
    g_main_loop_quit(a->loop);
    return G_SOURCE_CONTINUE;             /* a second signal while exiting is absorbed */
}

int main(int argc, char **argv)
{
    static const struct option o[] = {
        { "vmid", 1, 0, 'v' }, { "connector", 1, 0, 'c' }, { "card", 1, 0, 'k' }, { "slot", 1, 0, 's' },
        { "control", 1, 0, 'C' }, { "owner-file", 1, 0, 'o' }, { "sysfs-root", 1, 0, 'r' },
        { "display-socket", 1, 0, 'D' }, { "kms-copy", 0, 0, 'K' }, { "stats-interval", 1, 0, 'S' }, { 0, 0, 0, 0 } };
    static app_t app = { .cfg = { .sysfs_root = "/sys" }, .k_fd = -1, .last = DISP_IDLE, .nl = -1, .parked_pid = -1,
                         .parked_pidfd = -1 };
    app_t *a = &app;
    char control[256] = "", dsock[300] = "";
    long slot = -1;
    for (int ch; (ch = getopt_long(argc, argv, "", o, NULL)) != -1;) {
        switch (ch) {
        case 'v': a->cfg.vmid = optarg; break;
        case 'c': a->cfg.connector = optarg; break;
        case 'k': a->cfg.card = optarg; break;
        case 's': slot = strtol(optarg, NULL, 10); break;
        case 'C': a->cfg.control = optarg; break;
        case 'o': a->cfg.owner_file = optarg; break;
        case 'r': a->cfg.sysfs_root = optarg; break;
        case 'D': a->display_socket = optarg; break;
        case 'K': a->kms_copy = true; break;
        case 'S': {
            char *end = NULL;
            const long v = strtol(optarg, &end, 10);
            if (!end || *end || v < 0 || v > 3600) usage();
            a->stats_s = (unsigned)v;
            break;
        }
        default: usage();
        }
    }
    if (!a->cfg.vmid || !panel_id_valid(a->cfg.vmid) || !a->cfg.connector || !a->cfg.card || slot < 1 || slot > 15) usage();
    a->cfg.slot = (unsigned)slot;
    if (!a->cfg.control) {
        snprintf(control, sizeof(control), "/run/qdev-host/%s-gpu0r/control.sock", a->cfg.vmid);
        a->cfg.control = control;
    }
    if (!a->cfg.owner_file) a->cfg.owner_file = panel_owner_file();
    if (!a->display_socket) {             /* display<K>.sock beside the control socket (the gpu0r's run directory) */
        const char *sl = strrchr(a->cfg.control, '/');
        snprintf(dsock, sizeof(dsock), "%.*s/display%u.sock", sl ? (int)(sl - a->cfg.control) : 1,
                 sl ? a->cfg.control : ".", a->cfg.slot);
        a->display_socket = dsock;
    }
    snprintf(a->tag, sizeof(a->tag), "%s-disp%u %s", a->cfg.vmid, a->cfg.slot, a->cfg.connector);
    a->cfg.lease_closing = on_lease_closing;
    a->cfg.lease_ctx = a;

    a->loop = g_main_loop_new(NULL, FALSE);
    g_unix_signal_add(SIGTERM, signal_cb, a);
    g_unix_signal_add(SIGINT, signal_cb, a);
    a->nl = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_KOBJECT_UEVENT);
    struct sockaddr_nl sa = { .nl_family = AF_NETLINK, .nl_groups = 1 };
    if (a->nl >= 0 && bind(a->nl, (struct sockaddr *)&sa, sizeof(sa)) < 0) { close(a->nl); a->nl = -1; }
    if (a->nl < 0) fprintf(stderr, "qdev-disp: no uevent socket (%s): hotplug seen by the %d ms status poll only\n",
                           strerror(errno), DISP_POLL_MS);
    else a->nl_src = g_unix_fd_add(a->nl, G_IO_IN, uevent_cb, a);
    fprintf(stderr, "qdev-disp %s: frames from %s%s\n", a->tag, a->display_socket, a->kms_copy ? " (copy path only)" : "");

    a->d = disp_new(&a->cfg);
    if (!a->d) return 1;
    wake(a, false);                       /* the first pass is due at once (a new follower's due time is 0) */
    if (a->stats_s) { a->stats_t0 = g_get_monotonic_time(); a->stats_src = g_timeout_add_seconds(a->stats_s, stats_cb, a); }
    g_main_loop_run(a->loop);
    if (a->stats_src) { g_source_remove(a->stats_src); a->stats_src = 0; }
    if (a->step_src) { g_source_remove(a->step_src); a->step_src = 0; }
    if (a->nl_src) { g_source_remove(a->nl_src); a->nl_src = 0; }   /* R6: no wakeup of the follower after disp_free */
    disp_free(a->d);                      /* detach, the hook (frames stop), the CRTC off, the lease closed */
    frames_stop(a, "exit");
    /* L118 U6b-2 R6 (audit HOLD 20261208T073354Z): the receiver's Off after an acknowledged off is flushed
     * asynchronously; the process waits, bounded, until no such flush has its callback pending.  A callback run is no
     * delivery (D-U6B-DRAIN-ACCOUNTING); nothing here claims what reached the producer or what it holds */
    const unsigned left = dframes_drain(DFRAMES_EXIT_DRAIN_MS);
    if (left) fprintf(stderr, "qdev-disp %s: %u Off/close flush(es) still pending after %d ms: exiting; delivery and "
                              "producer custody unknown\n", a->tag, left, DFRAMES_EXIT_DRAIN_MS);
    /* D-U6B-DRAIN-ACCOUNTING (ruling 20261208T121107Z): a callback run is not a delivery - the failures are reported */
    unsigned failed = 0, unsent = 0;
    dframes_flush_failures(&failed, &unsent);
    if (failed) fprintf(stderr, "qdev-disp %s: %u Off/close flush(es) failed or connection closed: delivery and producer "
                        "custody unknown\n", a->tag, failed);
    /* R2 (audit HOLD 20261208T133600Z finding 2): an Off not sent proves only that; the producer may have released the
     * slot on an earlier terminal (FetchReady of a Disable's generation), and the count is process-wide */
    if (unsent) fprintf(stderr, "qdev-disp %s: %u Off(s) not sent; producer custody unknown\n", a->tag, unsent);
    if (a->nl >= 0) close(a->nl);
    g_main_loop_unref(a->loop);
    return 0;
}
