/* panel-handover-test - PANEL-HANDOVER-01 across processes: several qdev-host instances on one --kms connector, moved
 * by qdev-panelctl.
 *
 * Production code under test: qdev-host.c (compiled in, main renamed: the kms start-up kms_attach, the control socket
 * with its "panel" verbs, the display-owner writes, the clean exit on_term/host_exit), panel-owner.c, kms-sink.c (from
 * tools/kms-panel-test.c built with -DKPT_LIB), and the qdev-panelctl binary given as argv[1].
 * Each instance is a forked process with its own main loop and a real control socket in a temporary directory laid out
 * as the unit convention (<dir>/<vmid>-<dev>/control.sock); the display-owner file is in that directory
 * (QDEV_PANEL_OWNER_FILE, QDEV_PANEL_SOCKETS).  Boundary doubles: the DRM device (kms-cursor-test.c doubles) with a
 * DRM-master model in shared memory, one identity per process; a process that dies loses master as the kernel releases
 * a closed file's master (modelled by the test when it reaps the process).  No plugin, guest, QEMU or panel: not E2E.
 *
 * Contract (the oracle): the owner interface (coordinator brief L84, v-aux #vaux-1796547242-3359829):
 *   display-owner: one line "<vmid>" or "none", written atomically by the holder on acquire, release and clean exit;
 *   "panel release" -> "ok released"; "panel take" -> "ok taken WxH@Hz" or "err <reason>"; "panel status" -> "owner" |
 *   "standby"; qdev-panelctl switch <vmid>: release by the recorded owner, then take by the target, bounded, the
 *   previous owner takes the panel back when the take fails; a start with --kms takes the panel (asking the recorded
 *   owner to release first: the last to take wins - the owner's rule, v-aux request item 3, "the one that took it last
 *   owns it"; R3: a start takes once its main loop runs, so overlapping starts are ordered by readiness, not launch),
 *   --kms-standby starts without it; an owner with no live
 *   instance (stale record, dead process) is skipped.  L80 composition: a take presents while the guest shows no
 *   surface.  Linux drm_auth.c: SET_MASTER EBUSY while another file holds master.
 *
 *   PH-01 first start with --kms and no display-owner: takes the panel, display-owner "102", status owner, it scans
 *   PH-02 a non-panel device of the same VM (no --kms) answers status with err and is not taken for the VM's panel
 *   PH-03 --kms-standby start: master and display-owner stay with 102; status standby; no master-only ioctl by 103
 *   PH-04 switch 103: exit 0; ordered release (drop by 102) then take (set by 103); display-owner "103"; 103 scans
 *   PH-05 switch 102: back; 102 presents its kept frame
 *   PH-06 switch to the owner itself: exit 0, nothing moves
 *   PH-07 a take refused at SET_MASTER: exit 1, the panel returned to 102 (display-owner "102", 102 scans)
 *   PH-08 a take whose mode set is refused: exit 1, the taker dropped master again, the panel returned to 102
 *   PH-09 a switch to a VM with no panel instance: exit 1 and nothing is touched
 *   PH-10 the verbs: release on a standby instance "ok released"; take on the owner "ok taken WxH@Hz"; bad sub-verb err
 *   PH-11 take while the guest shows no surface (display asleep): "ok taken 96x64@60", the mode lit
 *   PH-12 a stale owner (the owner process killed): switch takes the panel directly; display-owner names the taker
 *   PH-13 two --kms starts on one connector: the later start asks the owner to release and takes the panel
 *   PH-14 clean exit (SIGTERM) of a standby instance leaves display-owner alone; of the owner writes "none" and drops
 *         master
 *   R2 (audit HOLD 20261206T094409Z):
 *   PH-15 overlapping start: a --kms start while the recorded owner holds the panel but does not answer yet (its main
 *         loop busy 1.5 s) waits for it (alive: not stale; no take is tried against it) and then takes the panel: the
 *         last to take wins
 *   PH-19 a --kms start refused with EBUSY by a holder with no record (yet) tries again within its bound and takes it
 *   PH-20 over the whole run: no instance is granted master before its control socket exists (the start's take runs
 *         from the main loop, so the holder can always be asked to release)
 *   R3 (audit HOLD 20261206T102321Z):
 *   PH-21 readiness order (the slow-earlier-start control): an earlier start that is slow before its main loop takes
 *         the panel after a later start that was ready first - the last to take wins; a start with no surface lights
 *         the mode black, as "panel take" does
 *   PH-22 a start whose mode set is refused (an enabled initial scanout): released again and the panel handed back to
 *         the owner that released it (the take path of "panel take" and of a failed switch)
 *   PH-23 "panel take" with the mode set refused, then the CRTC off refused: the reply names crtc-off
 *   PH-24 "panel release" with the cursor clear refused: "err cursor-clear", master, output and record kept
 *   R4 (audit HOLD 20261206T105349Z):
 *   PH-25 a start whose release request is acted on but answered with an error (the owner's record clear timed out),
 *         and whose take then fails: the panel is handed back to that owner anyway (any outcome but "ok released" may
 *         follow a release that happened - as a failed switch treats a refused or lost release)
 *   PH-26 a start whose present is refused and whose compensating release is refused (CRTC off): the instance holds
 *         the panel, the record names it, its log says "panel held (degraded: crtc-off)", not standby; a switch recovers
 *   PH-27 "panel take" whose record write fails and whose compensating release is refused (DROP_MASTER): the reply says
 *         held and why the record cannot name it; recoverable once the record can be written
 *   R5 (audit HOLD 20261206T113914Z):
 *   PH-28 local work in the start's take (a 5.3 s mode set) uses up the start's budget while the record's lock is
 *         held elsewhere: the lock is not waited for past the start's deadline - a: the held path, b: the normal
 *         publication
 *   L118 U5 PANEL-LEASE-01:
 *   PH-30 "panel lease HDMI-A-1" on the owner: "ok lease <id> connector HDMI-A-1 crtc 39" with the lessee's DRM fd
 *         (SCM_RIGHTS, panel_request_fd); a standby instance "err not-master" and the panel's own connector
 *         "err own-connector", neither with an fd
 *   PH-31 "panel release" with a lease out: the leased CRTC off, revoked, off again, then DROP_MASTER
 *   PH-29 an instance with no panel id, held after a refused compensating release: its log says held, unrecorded
 *         (no panel id), recovered by "panel release" on its own control socket - no record name, no switch claim
 *   PH-16 "panel take" whose display-owner write fails: "err ...", the panel released again (truthful, recoverable)
 *   PH-17 "panel release" whose display-owner clear fails: "err ..."; the record recoverable by the next switch
 *   PH-18 "panel take" whose mode set is refused and whose release is then refused at DROP_MASTER: "err ... still held"
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#include <sys/wait.h>
#include <sys/file.h>
#include <fcntl.h>
#include "panel-owner.h"

struct kp_model {   /* tools/kms-panel-test.c */
    int holder, denied, last, scan, refuse_set, refuse_set_errno, refuse_setcrtc, nev;
    struct { char op; int id; } ev[128];
    int refuse_drop, refuse_drop_errno;
    int refuse_crtc_off, refuse_cursor_clear;
    int slow_setcrtc, slow_setcrtc_ms;
    /* L118 U5 (tools/kms-panel-test.c): the card's other objects and DRM leases */
    int universal, universal_at_lease, nlease;
    struct { uint32_t lessee; int lessor; uint32_t obj[8]; int nobj; bool revoked, gone; } lease[8];
    uint32_t next_lessee;
    uint32_t lit[2];
    int refuse_lease_errno, refuse_revoke_errno;
    uint32_t refuse_off_crtc;
    int relight_in_revoke;
    int nlev;
    struct { char op; uint32_t id; } lev[64];
    uint32_t refuse_off_after_revoke;   /* U5 R2 */
};
struct kp_model *kpt_shared_init(void);
kms_t *kpt_sink(void);
void kpt_ctl_probe(const char *path);

static unsigned checks, failures;
static void check(bool ok, const char *what, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *what, ...)
{
    va_list ap; va_start(ap, what);
    printf("%s ", ok ? "PASS" : "FAIL"); vprintf(what, ap); printf("\n");
    va_end(ap); fflush(stdout);
    checks++; failures += !ok;
}

static char dir[256], owner_file[300], panelctl[512];
static struct kp_model *M;

/* ------------------------------------------------------------------ an instance (child process) */
static int stall_ms;                               /* PH-15: the instance's main loop is busy this long once it runs */
static gboolean stall_once(gpointer data) { (void)data; usleep((useconds_t)stall_ms * 1000); return G_SOURCE_REMOVE; }
static int init_ms;                                /* PH-21/22: a slow start (as plugin setup) before the main loop */
static bool with_cursor;                           /* PH-24: the guest shows a cursor */
static uint32_t glyph[8 * 8];
static char log_to[320];                           /* PH-25/26: the instance's log (stderr) into this file */
static _Noreturn void instance(const char *id, const char *dev, int kms_mode_arg, bool surface)
{
    static char ctl[400], name[64];
    if (log_to[0]) {
        int lfd = open(log_to, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (lfd < 0 || dup2(lfd, STDERR_FILENO) < 0) _exit(3);
        close(lfd);
    }
    snprintf(ctl, sizeof(ctl), "%s/%s-%s", dir, id, dev);
    mkdir(ctl, 0750);
    snprintf(ctl, sizeof(ctl), "%s/%s-%s/control.sock", dir, id, dev);
    snprintf(name, sizeof(name), "VM%s-%s", id, dev);
    host_log_bootstrap();
    host_log_activate();
    opt.control = ctl; opt.vm_name = name;
    kpt_ctl_probe(ctl);                            /* PH-20: a master granted before the socket exists is recorded */
    listeners = g_ptr_array_new(); exports = g_ptr_array_new(); disp.sinks = g_ptr_array_new();
    if (kms_mode_arg) {                            /* 1: --kms; 2: --kms --kms-standby */
        opt.kms = "/dev/dri/test-card:Test-1";
        opt.kms_standby = kms_mode_arg == 2;
        kms = kpt_sink();
        kms_attach();
    }
    if (surface) {                                 /* the guest's current frame: a 64x48 XRGB slot */
        int fd = memfd_create("panel-handover-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd < 0 || ftruncate(fd, 16384) < 0) _exit(3);
        qdp_scanout now = { .enabled = true, .fd = fd, .offset = 0, .width = 64, .height = 48, .stride = 256,
                            .pixman_format = 0x20020888u };
        disp_set_mode(&now);
    }
    if (with_cursor && kms) {                      /* recorded while standby; the take shows it */
        for (int i = 0; i < 64; i++) glyph[i] = 0xff00ff00u;
        kms_cursor(kms, glyph, 8, 8, 1, 1, true, true, 4, 4);
    }
    if (init_ms) usleep((useconds_t)init_ms * 1000);   /* main: plugin setup and the rest run before setup_control */
    setup_control();
    g_unix_signal_add(SIGTERM, on_term, NULL);
    /* PH-15: after everything the start queued on the main loop (the panel's start included), the loop is busy: the
     * instance holds the panel and its record but answers no request for stall_ms */
    if (stall_ms) g_idle_add_full(G_PRIORITY_DEFAULT, stall_once, NULL, NULL);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    _exit(4);
}
static pid_t spawn(const char *id, const char *dev, int kms_mode_arg, bool surface)
{
    fflush(NULL);
    pid_t p = fork();
    if (p < 0) { perror("fork"); exit(2); }
    if (p == 0) instance(id, dev, kms_mode_arg, surface);
    return p;
}

/* ------------------------------------------------------------------ the orchestrator (this process) */
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
static bool request(const char *id, const char *dev, const char *line, char *reply, size_t n)
{
    char path[400];
    snprintf(path, sizeof(path), "%s/%s-%s/control.sock", dir, id, dev);
    return panel_request(path, line, reply, n, 3000) == 0;
}
static bool wait_answer(const char *id, const char *dev)
{
    char r[PANEL_REPLY_MAX];
    for (double t0 = now_ms(); now_ms() - t0 < 5000; usleep(20000)) if (request(id, dev, "frame", r, sizeof(r))) return true;
    return false;
}
static const char *status(const char *id)
{
    static char r[PANEL_REPLY_MAX];
    if (!request(id, "gpu0r", "panel status", r, sizeof(r))) snprintf(r, sizeof(r), "(no answer)");
    return r;
}
static const char *owner(void)
{
    static char buf[64];
    FILE *f = fopen(owner_file, "r");
    if (!f) return "(missing)";
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}
static int tmp_files(void)                     /* leftovers of the atomic writes */
{
    int n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) n += strstr(e->d_name, ".tmp") != NULL;
    if (d) closedir(d);
    return n;
}
/* qdev-panelctl ARGS..., its exit status and its stdout+stderr */
static int panelctl_run(char *out, size_t n, const char *a1, const char *a2)
{
    int p[2];
    if (pipe(p) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c == 0) {
        dup2(p[1], 1); dup2(p[1], 2); close(p[0]); close(p[1]);
        execl(panelctl, panelctl, a1, a2, (char *)NULL);
        _exit(127);
    }
    close(p[1]);
    size_t got = 0;
    for (ssize_t r; got + 1 < n && (r = read(p[0], out + got, n - 1 - got)) > 0;) got += (size_t)r;
    out[got] = 0;
    close(p[0]);
    int st;
    waitpid(c, &st, 0);
    if (got && out[got - 1] == '\n') out[got - 1] = 0;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
/* PH-25/26: whether an instance's log (log_to) shows needle within wait_ms (the log is written by a worker thread) */
static bool log_has(const char *path, const char *needle, int wait_ms)
{
    static char buf[65536];
    for (double t0 = now_ms();; usleep(20000)) {
        FILE *f = fopen(path, "r");
        size_t n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
        if (f) fclose(f);
        buf[n] = 0;
        if (strstr(buf, needle)) return true;
        if (now_ms() - t0 >= wait_ms) return false;
    }
}
/* the index of the last master event (op, id) at or after from; -1 none */
static int ev_find(int from, char op, int id)
{
    int at = -1;
    for (int i = from; i < M->nev; i++) if (M->ev[i].op == op && M->ev[i].id == id) at = i;
    return at;
}
static void reap(pid_t p, bool killed_model)
{
    int st;
    waitpid(p, &st, 0);
    if (killed_model) {                            /* the kernel releases a closed file's master and its frame buffers */
        if (M->holder == p) M->holder = -1;
        if (M->scan == p) M->scan = -1;
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc < 2) { fprintf(stderr, "usage: panel-handover-test QDEV-PANELCTL\n"); return 2; }
    snprintf(panelctl, sizeof(panelctl), "%s", argv[1]);
    snprintf(dir, sizeof(dir), "/tmp/panel-handover-XXXXXX");
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(owner_file, sizeof(owner_file), "%s/display-owner", dir);
    char tmpl[400];
    snprintf(tmpl, sizeof(tmpl), "%s/%%v-*/control.sock", dir);
    setenv("QDEV_PANEL_OWNER_FILE", owner_file, 1);
    setenv("QDEV_PANEL_SOCKETS", tmpl, 1);
    M = kpt_shared_init();
    char r[PANEL_REPLY_MAX], out[1024];

    /* PH-01 */
    pid_t p102 = spawn("102", "gpu0r", 1, true);
    bool up = wait_answer("102", "gpu0r");
    check(up && !strcmp(status("102"), "owner") && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102,
          "PH-01 first --kms start: status %s, display-owner '%s', master %d (102 is %d), scan %d", status("102"),
          owner(), M->holder, p102, M->scan);
    /* PH-02 */
    pid_t p102kb = spawn("102", "kb0", 0, false);
    bool up_kb = wait_answer("102", "kb0");
    request("102", "kb0", "panel status", r, sizeof(r));
    check(up_kb && !strncmp(r, "err", 3), "PH-02 a device without --kms answers panel status with an error: '%s'", r);
    /* PH-03 */
    pid_t p103 = spawn("103", "gpu0r", 2, true);
    up = wait_answer("103", "gpu0r");
    check(up && !strcmp(status("103"), "standby") && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 &&
          M->denied == 0, "PH-03 --kms-standby start: status %s, display-owner '%s', master with 102, denied %d",
          status("103"), owner(), M->denied);
    /* PH-04 */
    int ev0 = M->nev;
    double t0 = now_ms();
    int rc = panelctl_run(out, sizeof(out), "switch", "103");
    double dt = now_ms() - t0;
    int d102 = ev_find(ev0, 'D', p102), s103 = ev_find(ev0, 'S', p103);
    check(rc == 0 && !strcmp(owner(), "103\n") && !strcmp(status("103"), "owner") && !strcmp(status("102"), "standby"),
          "PH-04 switch 103: exit %d '%s', display-owner '%s', %.0f ms", rc, out, owner(), dt);
    check(d102 >= 0 && s103 > d102 && M->holder == p103 && M->scan == p103 && M->denied == 0,
          "PH-04 ordered: 102 dropped master (event %d) before 103 set it (event %d); 103 scans", d102, s103);
    /* PH-05 */
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    check(rc == 0 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && M->denied == 0,
          "PH-05 switch 102: exit %d '%s', display-owner '%s', 102 scans its kept frame", rc, out, owner());
    /* PH-06 */
    ev0 = M->nev;
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    check(rc == 0 && M->nev == ev0 && M->holder == p102, "PH-06 switch to the owner: exit %d '%s', no master event", rc,
          out);
    /* PH-07 */
    M->refuse_set = p103; M->refuse_set_errno = EACCES;
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    M->refuse_set = -1;
    check(rc == 1 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && !strcmp(status("103"), "standby"),
          "PH-07 take refused at SET_MASTER: exit %d '%s', the panel returned to 102 (display-owner '%s')", rc, out,
          owner());
    /* PH-08 */
    ev0 = M->nev;
    M->refuse_setcrtc = p103;
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    M->refuse_setcrtc = -1;
    check(rc == 1 && !strcmp(owner(), "102\n") && M->holder == p102 && M->scan == p102 && ev_find(ev0, 'D', p103) >= 0,
          "PH-08 mode set refused after SET_MASTER: exit %d '%s'; 103 dropped master, the panel returned to 102", rc, out);
    /* PH-09 */
    ev0 = M->nev;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 1 && M->nev == ev0 && M->holder == p102 && !strcmp(owner(), "102\n"),
          "PH-09 switch to a VM without a panel instance: exit %d '%s', nothing touched", rc, out);
    /* PH-10 */
    char r2[PANEL_REPLY_MAX], r3[PANEL_REPLY_MAX];
    request("103", "gpu0r", "panel release", r, sizeof(r));
    request("102", "gpu0r", "panel take", r2, sizeof(r2));
    request("102", "gpu0r", "panel sideways", r3, sizeof(r3));
    check(!strcmp(r, "ok released") && !strcmp(r2, "ok taken 96x64@60") && !strncmp(r3, "err", 3) &&
          M->holder == p102 && !strcmp(owner(), "102\n"), "PH-10 standby release '%s', owner take '%s', bad verb '%s'",
          r, r2, r3);
    /* PH-11 */
    pid_t p104 = spawn("104", "gpu0r", 2, false);  /* a guest with no surface (its display asleep) */
    up = wait_answer("104", "gpu0r");
    rc = panelctl_run(out, sizeof(out), "switch", "104");
    check(up && rc == 0 && !strcmp(owner(), "104\n") && M->holder == p104 && M->scan == p104,
          "PH-11 take while the guest shows no surface: exit %d '%s', the mode lit by 104", rc, out);
    rc = panelctl_run(out, sizeof(out), "switch", "102");
    /* PH-12 */
    kill(p102, SIGKILL);
    reap(p102, true);
    check(!strcmp(owner(), "102\n") && M->holder == -1, "PH-12 fixture: owner 102 killed, display-owner stale '%s'", owner());
    rc = panelctl_run(out, sizeof(out), "switch", "103");
    check(rc == 0 && !strcmp(owner(), "103\n") && M->holder == p103 && M->scan == p103,
          "PH-12 stale owner: switch 103 exit %d '%s', display-owner '%s'", rc, out, owner());
    /* PH-13 */
    ev0 = M->nev;
    pid_t p105 = spawn("105", "gpu0r", 1, true);
    up = wait_answer("105", "gpu0r");
    int d103 = ev_find(ev0, 'D', p103), s105 = ev_find(ev0, 'S', p105);
    check(up && !strcmp(owner(), "105\n") && M->holder == p105 && M->scan == p105 && !strcmp(status("103"), "standby") &&
          d103 >= 0 && s105 > d103, "PH-13 a second --kms start: 103 released (event %d) before 105 took (event %d); "
          "display-owner '%s'", d103, s105, owner());
    /* PH-14 */
    kill(p103, SIGTERM);
    reap(p103, false);
    check(!strcmp(owner(), "105\n") && M->holder == p105, "PH-14 clean exit of a standby instance: display-owner '%s'",
          owner());
    kill(p105, SIGTERM);
    reap(p105, false);
    check(!strcmp(owner(), "none\n") && M->holder == -1 && ev_find(0, 'D', p105) >= 0 && tmp_files() == 0,
          "PH-14 clean exit of the owner: display-owner '%s', master released, no temporary file left", owner());

    /* PH-15 (R2, audit finding 2): an overlapping start.  106 starts with --kms, takes the panel and publishes, but its
     * main loop is then busy for 1.5 s (it answers nothing); 107 starts with --kms in that window.  107 must not take
     * 106 for a stale record: 106 is alive.  107 takes last and ends with the panel. */
    stall_ms = 1500;
    pid_t p106 = spawn("106", "gpu0r", 1, true);
    stall_ms = 0;
    bool rec106 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 5000 && !(rec106 = !strcmp(owner(), "106\n")); usleep(5000)) {}
    ev0 = M->nev;
    t0 = now_ms();
    pid_t p107 = spawn("107", "gpu0r", 1, true);
    bool rec107 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !(rec107 = !strcmp(owner(), "107\n")); usleep(20000)) {}
    dt = now_ms() - t0;
    wait_answer("107", "gpu0r");
    int d106 = ev_find(ev0, 'D', p106), s107 = ev_find(ev0, 'S', p107), refused107 = ev_find(ev0, 's', p107);
    check(rec106 && rec107 && M->holder == p107 && M->scan == p107 && !strcmp(status("106"), "standby") &&
          !strcmp(status("107"), "owner") && d106 >= 0 && s107 > d106, "PH-15 overlapping start: 107 started while 106 "
          "held the panel but did not answer yet; 106 released (event %d) before 107 took (event %d) after %.0f ms; "
          "display-owner '%s'", d106, s107, dt, owner());
    check(rec107 && refused107 < 0, "PH-15 the live owner was waited for, not taken as stale: no refused SET_MASTER by "
          "107 (event %d)", refused107);

    /* PH-16 / PH-17 (R2, audit finding 3): the record cannot be written (its path is a directory) */
    char saved[320];
    snprintf(saved, sizeof(saved), "%s.saved", owner_file);
    rename(owner_file, saved);
    mkdir(owner_file, 0750);
    request("107", "gpu0r", "panel release", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "display-owner") && !strcmp(status("107"), "standby") && M->holder == -1,
          "PH-17 release whose record clear fails: '%s'; 107 %s, master free", r, status("107"));
    request("106", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "display-owner") && !strcmp(status("106"), "standby") && M->holder == -1,
          "PH-16 take whose record write fails: '%s'; 106 released the panel again (%s, master %d)", r, status("106"),
          M->holder);
    rmdir(owner_file);
    rc = panelctl_run(out, sizeof(out), "switch", "107");
    check(rc == 0 && !strcmp(owner(), "107\n") && M->holder == p107 && M->scan == p107, "PH-17 recoverable: once the "
          "record can be written, switch 107 exit %d '%s', display-owner '%s'", rc, out, owner());

    /* PH-18 (R2, audit finding 6): a take whose mode set is refused, and whose release again is refused at DROP_MASTER:
     * the reply says the panel is still held */
    request("107", "gpu0r", "panel release", r, sizeof(r));
    M->refuse_setcrtc = p106;
    M->refuse_drop = p106; M->refuse_drop_errno = EACCES;
    request("106", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "still held") && !strcmp(status("106"), "owner") && M->holder == p106,
          "PH-18 mode set refused, then DROP_MASTER refused: '%s'; 106 %s (master %d)", r, status("106"), M->holder);
    M->refuse_setcrtc = -1; M->refuse_drop = -1;
    request("106", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "107");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p107 && !strcmp(owner(), "107\n"), "PH-18 then: 106 "
          "releases '%s', switch 107 exit %d '%s'", r2, rc, out);

    /* PH-19 (R2, audit finding 2): a --kms start refused with EBUSY by a holder that has no record yet (here a foreign
     * master that lets go after 0.8 s) tries again within its bound and takes the panel */
    request("107", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    M->holder = 99999;
    pid_t p108 = spawn("108", "gpu0r", 1, true);
    usleep(800 * 1000);
    if (M->holder == 99999) M->holder = -1;
    bool rec108 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !(rec108 = !strcmp(owner(), "108\n")); usleep(20000)) {}
    int refused108 = ev_find(ev0, 's', p108), s108 = ev_find(ev0, 'S', p108);
    check(rec108 && M->holder == p108 && M->scan == p108 && refused108 >= 0 && s108 > refused108, "PH-19 a start refused "
          "with EBUSY (event %d) tries again and takes the panel (event %d); display-owner '%s'", refused108, s108,
          owner());

    /* PH-21 (R3, audit R2 finding 1; the owner's rule, v-aux request item 3: "the one that took it last owns it"):
     * overlapping starts are ordered by readiness, not by launch.  109 starts first but is slow before its main loop
     * (1.2 s, as plugin setup); 110 starts 0.1 s later and is ready first: it takes the panel, then 109 becomes ready,
     * asks 110 to release and takes it - the last to take wins.  109's guest shows no surface: its start lights the
     * mode black, as "panel take" does. */
    request("108", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 1200;
    pid_t p109 = spawn("109", "gpu0r", 1, false);
    init_ms = 0;
    usleep(100 * 1000);
    pid_t p110 = spawn("110", "gpu0r", 1, true);
    bool rec110 = false, rec109 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !rec109; usleep(5000)) {
        const char *o = owner();
        if (!strcmp(o, "110\n")) rec110 = true;
        if (!strcmp(o, "109\n")) rec109 = true;
    }
    wait_answer("109", "gpu0r");
    int s110 = ev_find(ev0, 'S', p110), d110 = ev_find(ev0, 'D', p110), s109 = ev_find(ev0, 'S', p109);
    check(rec110 && rec109 && M->holder == p109 && s110 >= 0 && d110 > s110 && s109 > d110 &&
          !strcmp(status("110"), "standby"), "PH-21 readiness order: 110 (started 0.1 s after 109, ready first) took "
          "(event %d) and released (event %d) before 109 took (event %d): the last to take wins; display-owner '%s'",
          s110, d110, s109, owner());
    check(rec109 && M->holder == p109 && M->scan == p109, "PH-21 109's start with no surface lit the mode (black), as "
          "\"panel take\" does (the CRTC scans %d's frame buffer)", M->scan);

    /* PH-22 (R3, audit R2 finding 2): a --kms start whose mode set is refused while its guest shows a frame goes the way
     * of "panel take" and of a failed switch: released again, and the panel handed back to the owner that released it
     * (109), which presents again and records itself */
    ev0 = M->nev;
    init_ms = 600;
    pid_t p111 = spawn("111", "gpu0r", 1, true);
    init_ms = 0;
    M->refuse_setcrtc = p111;
    bool back109 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !back109; usleep(20000)) {
        int dd = ev_find(ev0, 'D', p111);
        back109 = dd >= 0 && ev_find(ev0, 'S', p109) > dd;
    }
    wait_answer("111", "gpu0r");
    int d109 = ev_find(ev0, 'D', p109), s111 = ev_find(ev0, 'S', p111), d111 = ev_find(ev0, 'D', p111);
    s109 = ev_find(ev0, 'S', p109);
    check(back109 && d109 >= 0 && s111 > d109 && d111 > s111 && s109 > d111 && M->holder == p109 && M->scan == p109 &&
          !strcmp(owner(), "109\n") && !strcmp(status("111"), "standby"), "PH-22 start with the mode set refused: 109 "
          "released (event %d), 111 took (event %d), released again (event %d), 109 took back (event %d) and shows its "
          "frame; display-owner '%s', 111 %s", d109, s111, d111, s109, owner(), status("111"));
    M->refuse_setcrtc = -1;

    /* PH-23 (R3, audit R2 finding 4): "panel take" whose mode set is refused and whose release again is refused at the
     * CRTC off: the reply names the operation that failed (crtc-off), not a master drop that was never tried */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    M->refuse_setcrtc = p111; M->refuse_crtc_off = p111;
    request("111", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err ", 4) && strstr(r, "crtc-off") && !strstr(r, "drop-master") && !strstr(r, "drmDropMaster") &&
          M->holder == p111 && !strcmp(status("111"), "owner"), "PH-23 mode set refused, then the CRTC off refused: '%s'; "
          "111 %s (master %d)", r, status("111"), M->holder);
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    request("111", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-23 then: 111 "
          "releases '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-24 (R3, audit R2 finding 3): "panel release" whose cursor plane clear is refused fails ("err cursor-clear"):
     * the instance keeps master, its output and its record; released once a clear is acknowledged */
    with_cursor = true;
    pid_t p112 = spawn("112", "gpu0r", 1, true);
    with_cursor = false;
    bool rec112 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !(rec112 = !strcmp(owner(), "112\n")); usleep(20000)) {}
    wait_answer("112", "gpu0r");
    M->refuse_cursor_clear = p112;
    request("112", "gpu0r", "panel release", r, sizeof(r));
    check(rec112 && !strncmp(r, "err cursor-clear", 16) && M->holder == p112 && M->scan == p112 &&
          !strcmp(status("112"), "owner") && !strcmp(owner(), "112\n"), "PH-24 release with the cursor clear refused: "
          "'%s'; 112 %s (master %d, scanned %d), display-owner '%s'", r, status("112"), M->holder, M->scan, owner());
    M->refuse_cursor_clear = -1;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n") && !strcmp(status("112"), "standby"), "PH-24 then: "
          "switch 109 exit %d '%s'", rc, out);

    /* PH-25 (R4, audit HOLD 20261206T105349Z finding 1): a release that happened but was not acknowledged.  113 starts
     * with --kms while 109 holds the panel; the record's lock is held elsewhere, so 109 releases (drops master) and
     * then answers "err display-owner ..." (its record clear timed out).  113's take then fails (its mode set refused):
     * the panel is handed back to 109 anyway ("panel take" within the start's budget), as a failed switch does after a
     * refused or lost release */
    char log113[320], log114[320];
    snprintf(log113, sizeof(log113), "%s/113.log", dir);
    snprintf(log114, sizeof(log114), "%s/114.log", dir);
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log113);
    pid_t p113 = spawn("113", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = p113;
    char lockf[320];
    snprintf(lockf, sizeof(lockf), "%s.lock", owner_file);
    int lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    bool locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    int d113 = -1;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && d113 < 0; usleep(5000)) {
        int ss = ev_find(ev0, 'S', p113);
        d113 = ss >= 0 ? ev_find(ss, 'D', p113) : -1;
    }
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }  /* 113's take has failed: the record can be written again */
    bool back = false;
    for (double t1 = now_ms(); now_ms() - t1 < 6000 && !back; usleep(20000))
        back = d113 >= 0 && ev_find(d113, 'S', p109) > d113;
    wait_answer("113", "gpu0r");
    M->refuse_setcrtc = -1;
    d109 = ev_find(ev0, 'D', p109);
    int s113 = ev_find(ev0, 'S', p113);
    s109 = ev_find(ev0, 'S', p109);
    bool err_reply = log_has(log113, "the panel's owner 109", 2000) && log_has(log113, "panel release: err display-owner", 0);
    check(locked && err_reply && d109 >= 0 && s113 > d109 && d113 > s113,
          "PH-25 fixture: 109 released (event %d) but answered an error (its record clear timed out: %s); 113 took "
          "(event %d) and, its mode set refused, released again (event %d)", d109, err_reply ? "in 113's log" : "not seen",
          s113, d113);
    check(back && s109 > d113 && M->holder == p109 && M->scan == p109 && !strcmp(owner(), "109\n") &&
          !strcmp(status("113"), "standby") && log_has(log113, "the panel back to 109", 2000),
          "PH-25 the hand-back is requested after an unacknowledged release: 109 took back (event %d) and shows its "
          "frame; display-owner '%s', 113 %s", s109, owner(), status("113"));

    /* PH-26 (R4, audit HOLD 20261206T105349Z finding 2): a start whose present is refused and whose compensating
     * release is refused too (the CRTC off) still holds the panel: the record names it, its log says held (degraded),
     * not standby; a later switch recovers */
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log114);
    pid_t p114 = spawn("114", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = p114; M->refuse_crtc_off = p114;
    bool rec114 = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !(rec114 = !strcmp(owner(), "114\n")); usleep(20000)) {}
    wait_answer("114", "gpu0r");
    bool held_log = log_has(log114, "panel held (degraded: crtc-off", 3000);
    bool standby_log = log_has(log114, "; standby (", 0);
    check(rec114 && M->holder == p114 && !strcmp(status("114"), "owner") && !strcmp(status("109"), "standby") &&
          ev_find(ev0, 'D', p109) >= 0 && ev_find(ev0, 'S', p114) > ev_find(ev0, 'D', p109),
          "PH-26 start with the present refused and the compensating release refused (CRTC off): 114 holds the panel "
          "(master %d, 114 is %d) and the record names it: display-owner '%s', 114 %s", M->holder, p114, owner(),
          status("114"));
    check(held_log && !standby_log, "PH-26 114's log says held (degraded: crtc-off) (%s), not standby (%s)",
          held_log ? "yes" : "no", standby_log ? "said" : "not said");
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && M->scan == p109 && !strcmp(owner(), "109\n") &&
          !strcmp(status("114"), "standby"), "PH-26 then: recoverable, switch 109 exit %d '%s'", rc, out);

    /* PH-27 (R4, finding 2's other path): a take whose record write fails and whose compensating release is refused
     * (DROP_MASTER) still holds the panel: the reply says held and why the record cannot name it (its path is a
     * directory); a release once the record can be written recovers it.  Independent of PH-26's outcome: 114 and 109
     * release first (a no-op on a standby instance) */
    request("114", "gpu0r", "panel release", r, sizeof(r));
    request("109", "gpu0r", "panel release", r, sizeof(r));
    rename(owner_file, saved);
    mkdir(owner_file, 0750);
    M->refuse_drop = p113; M->refuse_drop_errno = EACCES;
    request("113", "gpu0r", "panel take", r, sizeof(r));
    check(!strncmp(r, "err display-owner", 17) && strstr(r, "drop-master") &&
          strstr(r, "held by this instance, display-owner") && M->holder == p113 && !strcmp(status("113"), "owner"),
          "PH-27 record write failed, then DROP_MASTER refused: '%s'; 113 %s (master %d)", r, status("113"), M->holder);
    M->refuse_drop = -1;
    rmdir(owner_file);
    request("113", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-27 then: 113 "
          "releases '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-28 (R5, audit HOLD 20261206T113914Z finding 1): the record-lock waits of a start are bounded by the start's
     * absolute deadline, taken right before each wait.  Local work inside the take (a mode set that takes 5.3 s, past
     * the start's 5 s) uses up the budget while the record's lock is held elsewhere: the start's lock wait must not
     * add to it (one try, no wait).  a: the held path (mode set refused, then the CRTC off refused: panel_held);
     * b: the normal publication (mode set accepted, the record's write).  Measured: from the start's SET_MASTER to the
     * instance answering again (its main loop runs the start).  The test holds no lock during the recoveries. */
    const int slow = 5300;
    char log115[320], log116[320], lognoid[320], path115[400], path116[400];
    snprintf(log115, sizeof(log115), "%s/115.log", dir);
    snprintf(log116, sizeof(log116), "%s/116.log", dir);
    snprintf(lognoid, sizeof(lognoid), "%s/noid.log", dir);
    snprintf(path115, sizeof(path115), "%s/115-gpu0r/control.sock", dir);
    snprintf(path116, sizeof(path116), "%s/116-gpu0r/control.sock", dir);
    /* a */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log115);
    pid_t p115 = spawn("115", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->slow_setcrtc = p115; M->slow_setcrtc_ms = slow; M->refuse_setcrtc = p115; M->refuse_crtc_off = p115;
    lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    double ts = -1, ta = -1;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && ts < 0; usleep(2000)) if (ev_find(ev0, 'S', p115) >= 0) ts = now_ms();
    if (ts >= 0 && panel_request(path115, "panel status", r, sizeof(r), 20000) == 0) ta = now_ms() - ts;
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }
    M->slow_setcrtc = -1; M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    check(locked && ts >= 0 && ta >= slow - 100 && ta < slow + 1500 && !strcmp(r, "owner") &&
          log_has(log115, "panel held (degraded: crtc-off", 2000) && log_has(log115, "Connection timed out", 0),
          "PH-28a held path: the start answered %.0f ms after its SET_MASTER (the mode set alone %d ms, past the 5000 ms "
          "start; a lock wait from a stale snapshot would add up to its budget); status '%s', held, the record's lock "
          "not waited for (timed out)", ta, slow, r);
    request("115", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"),
          "PH-28a then: 115 releases '%s', switch 109 exit %d '%s'", r2, rc, out);
    /* b */
    request("109", "gpu0r", "panel release", r, sizeof(r));
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", log116);
    pid_t p116 = spawn("116", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->slow_setcrtc = p116; M->slow_setcrtc_ms = slow;
    lk = open(lockf, O_RDWR | O_CREAT | O_CLOEXEC, 0640);
    locked = lk >= 0 && flock(lk, LOCK_EX) == 0;
    ts = ta = -1;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && ts < 0; usleep(2000)) if (ev_find(ev0, 'S', p116) >= 0) ts = now_ms();
    if (ts >= 0 && panel_request(path116, "panel status", r, sizeof(r), 20000) == 0) ta = now_ms() - ts;
    if (lk >= 0) { flock(lk, LOCK_UN); close(lk); }
    M->slow_setcrtc = -1;
    int d116 = ev_find(ev0, 'D', p116);
    check(locked && ts >= 0 && ta >= slow - 100 && ta < slow + 1500 && !strcmp(r, "standby") && d116 >= 0 &&
          log_has(log116, "Connection timed out; the panel is released again", 2000),
          "PH-28b normal publication: the start answered %.0f ms after its SET_MASTER (the mode set alone %d ms); the "
          "record's lock not waited for past the start's deadline, the panel released again (event %d), status '%s'",
          ta, slow, d116, r);
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-28b then: switch 109 exit %d '%s'", rc, out);

    /* PH-29 (R5, audit HOLD 20261206T113914Z finding 2): an instance with no panel id (no --panel-id, a control path
     * and VM name without a VMID) whose start is held after a refused compensating release: its log says held and
     * unrecorded (no panel id), and recovery by "panel release" on its own control socket - not that the record names
     * it, nor that a switch recovers it (a switch cannot find an unrecorded holder) */
    ev0 = M->nev;
    init_ms = 600;
    snprintf(log_to, sizeof(log_to), "%s", lognoid);
    pid_t pnoid = spawn("noid", "gpu0r", 1, true);
    init_ms = 0; log_to[0] = 0;
    M->refuse_setcrtc = pnoid; M->refuse_crtc_off = pnoid;
    bool heldnoid = false;
    for (double t1 = now_ms(); now_ms() - t1 < 8000 && !heldnoid; usleep(20000)) heldnoid = M->holder == pnoid;
    wait_answer("noid", "gpu0r");
    bool unrec = log_has(lognoid, "unrecorded (no panel id)", 3000);
    bool names = log_has(lognoid, "display-owner names", 0), sw = log_has(lognoid, "qdev-panelctl switch", 0);
    bool own = log_has(lognoid, "\"panel release\" on this instance's control socket", 0);
    check(heldnoid && !strcmp(status("noid"), "owner") && !strcmp(owner(), "none\n") && unrec && own && !names && !sw,
          "PH-29 no panel id, held: master %d (noid is %d), display-owner '%s'; log: unrecorded %s, own-socket recovery "
          "%s, 'display-owner names' %s, 'qdev-panelctl switch' %s", M->holder, pnoid, owner(), unrec ? "yes" : "no",
          own ? "yes" : "no", names ? "said" : "not said", sw ? "said" : "not said");
    M->refuse_setcrtc = -1; M->refuse_crtc_off = -1;
    request("noid", "gpu0r", "panel release", r2, sizeof(r2));
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(!strcmp(r2, "ok released") && rc == 0 && M->holder == p109 && !strcmp(owner(), "109\n"), "PH-29 then: "
          "\"panel release\" on its socket '%s', switch 109 exit %d '%s'", r2, rc, out);

    /* PH-30 (L118 U5 PANEL-LEASE-01): "panel lease CONNECTOR" on the owner's control socket answers with the lease and
     * the lessee's DRM fd (SCM_RIGHTS), received by panel_request_fd; a standby instance and the panel's own connector
     * are refused, with no fd */
    char lpath[400], path[400];
    int lfd = -1, nfd = -1, ofd = -1;
    snprintf(lpath, sizeof(lpath), "%s/109-gpu0r/control.sock", dir);
    M->nlev = 0;                                   /* the lease event log is read only from here on (no instance is busy) */
    int lr = panel_request_fd(lpath, "panel lease HDMI-A-1", r, sizeof(r), &lfd, 3000);
    struct stat lst;
    bool lfd_ok = lfd >= 0 && fstat(lfd, &lst) == 0;
    check(lr == 0 && !strncmp(r, "ok lease ", 9) && strstr(r, " connector HDMI-A-1 crtc 39") && lfd_ok && M->nlease >= 1 &&
          M->lease[M->nlease - 1].lessor == p109, "PH-30 owner 109: panel lease HDMI-A-1 -> '%s' (%d), lessee fd %d", r, lr,
          lfd);
    char nr[PANEL_REPLY_MAX], orr[PANEL_REPLY_MAX];
    snprintf(path, sizeof(path), "%s/noid-gpu0r/control.sock", dir);
    int nrr = panel_request_fd(path, "panel lease HDMI-A-1", nr, sizeof(nr), &nfd, 3000);
    int orc = panel_request_fd(lpath, "panel lease eDP-1", orr, sizeof(orr), &ofd, 3000);
    check(nrr == 0 && !strcmp(nr, "err not-master") && nfd < 0 && orc == 0 && !strcmp(orr, "err own-connector") && ofd < 0,
          "PH-30 standby noid: '%s' (fd %d); the panel's own connector: '%s' (fd %d)", nr, nfd, orr, ofd);
    /* PH-31: "panel release" with the lease out: the leased CRTC off, revoked, off again, then master dropped */
    M->lit[0] = 9000;
    int lv0 = M->nlev;
    request("109", "gpu0r", "panel release", r2, sizeof(r2));
    int lo1 = -1, lrv = -1, lo2 = -1, ld = -1;
    for (int i = lv0; i < M->nlev; i++) {
        if (M->lev[i].op == 'O' && M->lev[i].id == 39) { if (lo1 < 0) lo1 = i; else if (lrv >= 0 && lo2 < 0) lo2 = i; }
        if (M->lev[i].op == 'R' && lrv < 0 && lo1 >= 0) lrv = i;
        if (M->lev[i].op == 'D' && M->lev[i].id == (uint32_t)p109 && ld < 0) ld = i;
    }
    check(!strcmp(r2, "ok released") && lo1 >= 0 && lrv > lo1 && lo2 > lrv && ld > lo2 && M->lit[0] == 0 &&
          M->holder == -1, "PH-31 panel release with a lease out: '%s'; off %d, revoke %d, off %d, DROP_MASTER %d; leased "
          "output fb %u", r2, lo1, lrv, lo2, ld, M->lit[0]);
    if (lfd >= 0) close(lfd);
    rc = panelctl_run(out, sizeof(out), "switch", "109");
    check(rc == 0 && M->holder == p109, "PH-31 then switch 109 again: exit %d '%s'", rc, out);

    check(M->denied == 0, "PH-all no master-only ioctl by a process without master (%d)", M->denied);
    /* PH-20 (R2, coordinator direction for finding 2): an instance holds the panel only once its control socket is
     * there to be asked for it (the start's take runs from the main loop, after setup_control) */
    int early = 0, early_at = -1;
    for (int i = 0; i < M->nev; i++) if (M->ev[i].op == 'x') { early++; if (early_at < 0) early_at = i; }
    check(M->nev < 128 && early == 0, "PH-20 every take of the run came after the taker's control socket existed: %d "
          "before it (first at event %d of %d)", early, early_at, M->nev);

    kill(pnoid, SIGTERM); reap(pnoid, false);
    kill(p116, SIGTERM); reap(p116, false);
    kill(p115, SIGTERM); reap(p115, false);
    kill(p114, SIGTERM); reap(p114, false);
    kill(p113, SIGTERM); reap(p113, false);
    kill(p112, SIGTERM); reap(p112, false);
    kill(p111, SIGTERM); reap(p111, false);
    kill(p110, SIGTERM); reap(p110, false);
    kill(p109, SIGTERM); reap(p109, false);
    kill(p108, SIGTERM); reap(p108, false);
    kill(p106, SIGTERM); reap(p106, false);
    kill(p107, SIGTERM); reap(p107, false);
    kill(p104, SIGTERM); reap(p104, false);
    kill(p102kb, SIGTERM); reap(p102kb, false);
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
