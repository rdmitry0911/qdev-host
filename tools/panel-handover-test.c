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
 *   owner to release first: the last one started wins), --kms-standby starts without it; an owner with no live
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
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#include <sys/wait.h>
#include "panel-owner.h"

struct kp_model {   /* tools/kms-panel-test.c */
    int holder, denied, last, scan, refuse_set, refuse_set_errno, refuse_setcrtc, nev;
    struct { char op; int id; } ev[128];
};
struct kp_model *kpt_shared_init(void);
kms_t *kpt_sink(void);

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
static _Noreturn void instance(const char *id, const char *dev, int kms_mode_arg, bool surface)
{
    static char ctl[400], name[64];
    snprintf(ctl, sizeof(ctl), "%s/%s-%s", dir, id, dev);
    mkdir(ctl, 0750);
    snprintf(ctl, sizeof(ctl), "%s/%s-%s/control.sock", dir, id, dev);
    snprintf(name, sizeof(name), "VM%s-%s", id, dev);
    host_log_bootstrap();
    host_log_activate();
    opt.control = ctl; opt.vm_name = name;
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
    setup_control();
    g_unix_signal_add(SIGTERM, on_term, NULL);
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
    check(M->denied == 0, "PH-all no master-only ioctl by a process without master (%d)", M->denied);

    kill(p104, SIGTERM); reap(p104, false);
    kill(p102kb, SIGTERM); reap(p102kb, false);
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
