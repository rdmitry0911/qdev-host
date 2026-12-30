/* output-on-demand-test - L178 OUTPUT-ON-DEMAND: port 0's picture is brought to host memory only while a viewer, the
 * --kms panel or a dump takes it, and whoever comes gets the guest's current picture first.
 *
 * Production code under test: qdev-host.c compiled in (through tools/display1-slot-test.c, whose Display1 client - a
 * forked GDBus process -, plugin double's buffers and host start are used), with its Display1 server, control socket,
 * dumps and panel transitions; kms-sink.c on the DRM doubles of tools/kms-panel-test.c.  In front of it a qdp v7 plugin
 * double.  No GPU, guest, monitor or vfio-user: not E2E evidence.
 * The guest is one number, its current frame's pixel value.  The double brings each frame while it is wanted; while it is
 * not, it only counts it.  A copy the host asks for ends when the case says so (copy_end) or after auto_ms.
 *
 * Oracle (not derived from qdev-host.c): qdp.h v7 (output_wanted: false: no frame is brought, *frames counts them all;
 * -ENOTSUP: always brought; 1: brought whatever the host says.  output_bring: 1 the scanout has it, 0 under way, a copy
 * that failed or that a new mode discarded is made again only when asked again, -ESHUTDOWN stopped.  qdp_scanout.gen),
 * and the unit's requirement (apple-virgl L178, 2026-12-30): no copy while there is no viewer, no panel in use and no
 * waiting screenshot; when one of them appears, one fresh picture at once, before that viewer gets its first frame; never
 * an older picture as the current one; one test-only setting keeps the copy on, and the state is readable (control
 * "stats").  Ruling 20261230T104905Z: each taker has its own need and its own deadline (3 s); what is there is taken
 * before a wait is ended as too long.
 *
 *  OD-01 nobody: the plugin is told so once; 100 guest frames: none brought, none fetched; stats output=idle
 *        output_by=none
 *  OD-02 a viewer registers: the plugin is asked for the guest's current frame; until it is there the viewer is sent
 *        nothing, also when a frame that was still under way (older) is announced; its first picture is the current one,
 *        then the cursor
 *  OD-03 the next guest frames reach the viewer as always; stats output=on output_by=viewer
 *  OD-04 the viewer goes: nobody, frames are not brought; back at once with no guest frame between: served at once, no
 *        copy; back after guest frames: again the current picture first
 *  OD-05 a second viewer while one is there: served at once, no copy
 *  OD-06 a screendump without a viewer: the guest's newest frame in the file, not the older scanout; then nobody again
 *  OD-07 a screendump whose copies all fail: an error within 3..4.5 s, no file, asked for again meanwhile; then nobody
 *        again.  Two copies that fail and one that does not: the dump holds the current frame
 *  OD-08 a mode change while nobody looks: the console's Width / Height follow without a viewer; a viewer then gets the
 *        new geometry with the current picture
 *  OD-09 a stopped device: a viewer gets the newest there is within 1 s, a screendump an error that says so
 *  OD-10 SIGUSR1 without a viewer: the dump holds the current picture
 *  OD-11 QDEV_HOST_OUTPUT_ALWAYS=1: never told "nobody", every frame brought; stats output=always
 *  OD-12 a plugin that cannot (ABI 6; or -ENOTSUP): as before, stats output=fixed
 *  OD-13 a panel in standby is nobody; "panel take": the panel shows the guest's current frame, never the older one; the
 *        panel counts as in use; "panel release": nobody
 *  OD-14 "panel take notify" when no copy ends: "accepted" within 500 ms, the panel is black - never the older picture -
 *        and shows the current one when it comes
 *  OD-15 a --kms panel from the start: the plugin is never told "nobody"
 *  OD-16 a viewer goes and another comes while the picture the first one asked for is in the plugin's scanout, not fetched
 *        yet (its frame_ready held): the second one's first picture is that one, never the host's older one
 *  OD-17 a new mode discards the copy a viewer waits for, no guest frame follows: asked for again, the viewer gets the
 *        guest's frame in the new mode, never the mode's black surface
 *  OD-18 two dumps that begin 1.5 s apart, no copy ends: each fails 3..4.5 s after its own begin
 *  OD-19 the picture is ready (no frame_ready seen) when the look that finds the time over comes: it is given, no error
 *  OD-20 the picture is there at the deadline and only the fetch is shut (a flip in flight): given when it opens
 *  OD-21 a viewer whose copies fail for over 3 s is shown the newest there is, and the current one once a copy ends, with
 *        no new guest frame
 *  OD-22 "panel take" with no copy ending, and "panel release" beside it: after the release the panel stays released, also
 *        when the picture comes
 *  OD-23 a plugin that brings every frame for its own diagnostics: stats output=always
 *  OD-24 a connected viewer and a still guest: no question to the plugin and no fetch in 1.2 s
 *  OD-25 a take back from standby with the current picture not there yet: one mode set, in the guest's mode, one look at
 *        the connector, as before v7; the picture is on the panel at the first vblank after its copy ended
 *  OD-26 the same take with the current picture already there: the mode set shows it
 *  OD-27 a panel that may scan the plugin's buffers (zero-copy): the current picture is shown in the guest's mode
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define D1S_LIB
#include "display1-slot-test.c"
#include <sys/un.h>

struct kp_model;
struct kp_model *kpt_shared_init(void);
kms_t *kpt_sink(void);
void kpt_mode(int w, int h);
uint32_t kpt_middle_px(void);
void kpt_modesets(int *sets, int *w, int *h, int *probes);
void kpt_vblank(kms_t *k);

#if QDP_ABI_VERSION >= 7
#define V7 1
#else
#define V7 0                               /* a host before v7: the double can only bring every frame */
#endif

/* ------------------------------------------------------------------ the qdp v7 plugin double (port 0) */
static struct {
    bool wanted, unable, force, dead;
    uint32_t guest;                        /* the guest's current frame */
    uint64_t signalled, front_gen;         /* the guest's frames so far; the front picture's */
    uint64_t making;                       /* the copy under way: its generation, 0: none */
    uint32_t making_v;
    int auto_ms;                           /* a copy ends by itself after so long; < 0: not */
    int fail;                              /* so many copies fail (they end after 10 ms, with nothing) */
    bool stuck;                            /* the guest's own frames are not brought either: no copy ends */
    bool mute;                             /* pictures get into the scanout without their frame_ready */
    unsigned brought, copies, told, asked;
    GString *said;                         /* the host's changes of mind: 'F' nobody, 'T' somebody, 'E' refused */
} o;
static void present(uint32_t v, uint64_t gen)   /* a picture into the scanout, announced */
{
    pport_t *p = &pp[0];
    int buf;
    for (buf = 0; buf == p->front || buf == p->held || buf == p->prev; buf++) {}
    p_fill(p, buf, v);
    p->front = buf;
    o.front_gen = gen;
    o.brought++;
    qdp_frame_info f = { .seq = ++p->seq };
    if (!o.mute) host_ops.frame_ready(host_ops.host, &f);
}
static void copy_end(void)
{
    const uint64_t gen = o.making;
    if (!gen) return;
    o.making = 0;
    if (o.fail) o.fail--; else present(o.making_v, gen);
}
static gboolean copy_end_cb(gpointer d) { if (o.making == GPOINTER_TO_UINT(d)) copy_end(); return G_SOURCE_REMOVE; }
static void guest_frame(uint32_t v)
{
    o.guest = v;
    o.signalled++;
    if ((o.wanted || o.force) && !o.stuck) { o.making = 0; present(v, o.signalled); }
}
static void new_mode(uint32_t w, uint32_t h)    /* the copy under way is discarded, the new black surface announced */
{
    pp[0].w = w; pp[0].h = h;
    o.making = 0;
    present(0, 0);
}
#if V7
static bool d_get_scanout7(void *c, qdp_scanout *s) { bool r = d_get_scanout(c, s); s->gen = o.front_gen; return r; }
static int d_output_wanted(void *c, uint32_t port, bool w, uint64_t *frames)
{
    (void)c;
    if (o.unable || port != 0) { g_string_append_c(o.said, 'E'); return -ENOTSUP; }
    if (w != o.wanted) g_string_append_c(o.said, w ? 'T' : 'F');
    o.wanted = w;
    o.told++;
    *frames = o.signalled;
    return o.force;
}
static int d_output_bring(void *c, uint32_t port, uint64_t gen)
{
    (void)c;
    if (port != 0 || !o.wanted) { fprintf(stderr, "output_bring: not wanted\n"); exit(2); }
    o.asked++;
    if (o.front_gen >= gen) return 1;
    if (o.dead) return -ESHUTDOWN;
    if (o.making && o.making >= gen) return 0;
    o.making = o.signalled; o.making_v = o.guest;
    o.copies++;
    if (o.fail || o.auto_ms >= 0) g_timeout_add(o.fail ? 10 : (guint)o.auto_ms, copy_end_cb, GUINT_TO_POINTER((guint)o.making));
    return 0;
}
#define V7_OPS .output_wanted = d_output_wanted, .output_bring = d_output_bring, .get_scanout = d_get_scanout7
#else
#define V7_OPS .get_scanout = d_get_scanout
#endif
static const qdp_device_ops dplugin7 = {
    .abi_version = QDP_ABI_VERSION, V7_OPS, .name = "output-double", .version = "test",
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_cursor = d_get_cursor,
};
static const qdp_device_ops dplugin7_as6 = {   /* an older plugin; the members behind its version are not the host's to read */
    .abi_version = 6, V7_OPS, .name = "output-double-v6", .version = "test",
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_cursor = d_get_cursor,
};

/* ------------------------------------------------------------------ fixture */
static char ctl_path[300];
static bool sealable;
enum { PANEL_NONE, PANEL_STANDBY, PANEL_OWNER };
static void od_start(const qdp_device_ops *p, int panel)
{
    static char p0[300], owner[300], socks[300];
    alarm(60);
    plugin_init();
    p_r2(&pp[0]);
    if (sealable) {                        /* as the plugin's scanout memfd: a panel may scan it itself */
        pp[0].fd = memfd_create("output-on-demand-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (pp[0].fd < 0 || ftruncate(pp[0].fd, 4 * PSLOT) < 0) { perror("memfd"); exit(2); }
        p_fill(&pp[0], 0, pp[0].value);
    }
    o.wanted = true; o.auto_ms = -1; o.said = g_string_new(NULL); o.guest = pp[0].value;
    /* the panel's files are the case's own, never the host's */
    snprintf(owner, sizeof(owner), "%s/display-owner", dir);
    snprintf(socks, sizeof(socks), "%s/none-%%v/control.sock", dir);
    setenv("QDEV_PANEL_OWNER_FILE", owner, 1); setenv("QDEV_PANEL_SOCKETS", socks, 1); setenv("QDEV_PANEL_RING_CMD", "true", 1);
    snprintf(p0, sizeof(p0), "%s/port0.sock", dir);
    snprintf(ctl_path, sizeof(ctl_path), "%s/control.sock", dir);
    opt.display_p2p = p0; opt.vm_name = "VM901-gpu0r"; opt.control = ctl_path; opt.dump_dir = dir;
    display_init();
    if (panel) {
        kpt_shared_init();
        opt.kms = "/dev/dri/test-card:Test-1"; opt.kms_standby = panel == PANEL_STANDBY;
        kms = kpt_sink();
        kms_attach();
    }
    adopt_plugin_ops(p);
    priv = NULL;
    disp_initial();
    setup_display1();
    setup_control();
    pump(panel == PANEL_OWNER ? 300 : 60);
}
/* one control request from this process: sent, then (the main loop running meanwhile) its first `lines` answer lines */
typedef struct { int fd; double t0; } req_t;
static req_t ctl_send(const char *line)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (g_strlcpy(a.sun_path, ctl_path, sizeof(a.sun_path)) >= sizeof(a.sun_path)) { fprintf(stderr, "path\n"); exit(2); }
    req_t r = { .fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0), .t0 = now_ms() };
    if (r.fd < 0 || connect(r.fd, (struct sockaddr *)&a, sizeof(a)) < 0 || dprintf(r.fd, "%s\n", line) < 0) { perror("control"); exit(2); }
    return r;
}
static char *ctl_wait(req_t q, int lines, int bound_ms, double *ms)
{
    GString *r = g_string_new(NULL);
    while (lines > 0 && now_ms() - q.t0 < bound_ms) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        struct pollfd pf = { .fd = q.fd, .events = POLLIN };
        char ch;
        if (poll(&pf, 1, 2) <= 0) continue;
        while (lines > 0 && read(q.fd, &ch, 1) == 1) { if (ch == '\n') lines--; else g_string_append_c(r, ch); }
    }
    if (ms) *ms = now_ms() - q.t0;
    close(q.fd);
    pump(30);
    return g_string_free(r, FALSE);
}
static char *ctl_ask(const char *line, int lines, int bound_ms, double *ms) { return ctl_wait(ctl_send(line), lines, bound_ms, ms); }
static req_t shot_send(const char *name)
{
    g_autofree char *l = g_strdup_printf("screendump %s/%s", dir, name);
    return ctl_send(l);
}
/* the first pixel of the P6 file dir/name as 0xRRGGBB; UINT32_MAX: no such file */
static uint32_t ppm_px(const char *name)
{
    g_autofree char *path = g_strdup_printf("%s/%s", dir, name), *b = NULL;
    gsize n = 0;
    int w, h, off = 0;
    if (!g_file_get_contents(path, &b, &n, NULL) || sscanf(b, "P6 %d %d 255%n", &w, &h, &off) != 2 || !off || (gsize)off + 4 > n)
        return UINT32_MAX;
    const uint8_t *p = (const uint8_t *)b + off + 1;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}
static char *viewer(const char *label) { return ask("\n", "connect %s unix:path=%s/port0.sock", label, dir); }
/* a dump of the client's events, for a message */
static const char *sent(const char *dump) { return !strcmp(dump, "end\n") ? "nothing sent" : dump; }
static bool said_ends(char c) { return o.said->len && o.said->str[o.said->len - 1] == c; }
static bool failed_in_time(const char *r, double ms) { return !strncmp(r, "err no picture", 14) && ms >= 2950 && ms < 4500; }
static int done(const char *name)
{
    client_stop();
    printf("SUMMARY %s: %u checks, %u failures\n", name, checks, failures);
    return failures ? 1 : 0;
}

/* the main loop with the panel's vblanks: what the panel shows then (kpt_middle_px) */
static uint32_t panel_px(int ms)
{
    for (; ms > 0; ms -= 20) { pump(20); if (!kx.held) kpt_vblank(kms); }
    return kpt_middle_px();
}

/* ------------------------------------------------------------------ cases */
static int case_viewer(void)
{
    od_start(&dplugin7, PANEL_NONE);
    check(!strcmp(o.said->str, "F"), "OD-01 nobody after the start: the plugin is told once (\"%s\")", o.said->str);
    unsigned g0 = get0_calls;
    for (uint32_t i = 0; i < 100; i++) { guest_frame(0x00a10000 + i); if (i % 10 == 9) pump(5); }
    g_autofree char *s0 = ctl_ask("stats", 1, 2000, NULL);
    check(o.brought == 0 && get0_calls == g0, "OD-01 nobody: 100 guest frames: %u brought, %u fetched", o.brought,
          get0_calls - g0);
    check(has(s0, " output=idle output_by=none "), "OD-01 stats: output=idle output_by=none (%s)", s0);

    pc_set(0, 4, 3, 1, 2, 10, 20, 0xff112233);
    cursor_announce(0, true);
    client_start();
    g_autofree char *c0 = viewer("p0");
    pump(100);
    g_autofree char *d0 = ask("end\n", "dump");
    check(o.making == 100 && said_ends('T') && !strcmp(d0, "end\n"), "OD-02 a viewer: the current frame (100) is asked for "
          "(%u), nothing is sent until it is there: %s", (unsigned)o.making, sent(d0));
    present(0x00bad001, 50);               /* under way since before: older than the guest's current frame */
    cursor_announce(0, true);
    g_autofree char *d1 = ask("end\n", "dump");
    check(!strcmp(d1, "end\n"), "OD-02 an older frame still under way: nothing sent: %s", sent(d1));
    copy_end();
    pump(60);
    g_autofree char *d2 = ask("end\n", "dump");
    const char *sm = strstr(d2, "p0 ScanoutMap"), *cd = strstr(d2, "p0 CursorDefine");
    check(!strncmp(d2, "p0 ScanoutMap", 13) && has(d2, "px=00a10063") && !has(d2, "bad001") && !has(d2, "00a00000"),
          "OD-02 the first picture is the guest's newest frame (00a10063): %s", d2);
    check(sm && cd && cd > sm && has(d2, "MouseSet x=11 y=22 on=1") && occurrences(d2, "CursorDefine") == 1 &&
          occurrences(d2, "ScanoutMap") == 1, "OD-02 once, and then the cursor");

    guest_frame(0x00a20001); pump(60);
    g_autofree char *d3 = ask("end\n", "dump");
    g_autofree char *s1 = ctl_ask("stats", 1, 2000, NULL);
    check(has(d3, "px=00a20001") && has(s1, " output=on output_by=viewer output_waits=1 "), "OD-03 the next guest frame as "
          "always; stats output=on output_by=viewer output_waits=1: %s", d3);
    /* OD-05 */
    const unsigned k0 = o.copies;
    g_autofree char *c1 = viewer("p1");
    pump(60);
    g_autofree char *d4 = ask("end\n", "dump");
    g_autofree char *p1 = only(d4, "p1");
    check(!strncmp(p1, "ScanoutMap", 10) && has(p1, "px=00a20001") && o.copies == k0, "OD-05 a second viewer: served at "
          "once, no copy (%u): %s", o.copies - k0, p1);
    /* OD-24 */
    pump(300);
    const unsigned a0 = o.asked, t0 = o.told, f0 = get0_calls;
    pump(1200);
    check(o.asked == a0 && o.told == t0 && get0_calls == f0, "OD-24 two viewers and a still guest, 1.2 s: %u questions to the "
          "plugin, %u fetches", o.asked - a0 + o.told - t0, get0_calls - f0);
    /* OD-04 */
    g_autofree char *x0 = ask("\n", "close p0"), *x1 = ask("\n", "close p1");
    pump(60);
    unsigned b0 = o.brought;
    check(said_ends('F'), "OD-04 the last viewer gone: the plugin is told (\"%s\")", o.said->str);
    g_autofree char *c2 = viewer("p2");
    pump(60);
    g_autofree char *d5 = ask("end\n", "dump");
    check(has(d5, "p2 ScanoutMap") && has(d5, "px=00a20001") && o.brought == b0 && o.copies == k0, "OD-04 back at once, no "
          "guest frame between: served at once with the picture there is, none made (%u): %s", o.brought - b0, d5);
    g_autofree char *x2 = ask("\n", "close p2");
    pump(60);
    for (uint32_t i = 1; i <= 5; i++) guest_frame(0x00a30000 + i);
    check(o.brought == b0, "OD-04 gone again: 5 guest frames, %u brought", o.brought - b0);
    o.auto_ms = 30;
    g_autofree char *c3 = viewer("p3");
    pump(150);
    g_autofree char *d6 = ask("end\n", "dump");
    g_autofree char *p3 = only(d6, "p3");
    check(!strncmp(p3, "ScanoutMap", 10) && has(p3, "px=00a30005") && !has(p3, "00a20001"), "OD-04 back after guest frames: "
          "the current picture first: %s", p3);
    return done("viewer");
}

static int case_reconnect(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00a40001);
    g_autofree char *c0 = viewer("p0");
    pump(60);
    o.mute = true;                         /* the picture gets into the scanout; its announcement is held */
    copy_end();
    g_autofree char *x0 = ask("\n", "close p0");
    pump(20);
    g_autofree char *c1 = viewer("p1");
    pump(100);
    g_autofree char *d = ask("end\n", "dump");
    g_autofree char *p1 = only(d, "p1");
    check(!strncmp(p1, "ScanoutMap", 10) && has(p1, "px=00a40001") && !has(p1, "00a00000"), "OD-16 another viewer while the "
          "picture for the first is in the plugin's scanout, not fetched: its first picture is that one: %s", p1);

    /* OD-21 */
    o.mute = false;
    g_autofree char *x1 = ask("\n", "close p1");
    pump(60);
    guest_frame(0x00a40002);
    o.fail = 1000;
    g_autofree char *c2 = viewer("p2");
    pump(2600);
    g_autofree char *e0 = ask("end\n", "dump");
    g_autofree char *q0 = only(e0, "p2");
    pump(900);
    g_autofree char *e1 = ask("end\n", "dump");
    g_autofree char *q1 = only(e1, "p2");
    check(!*q0 && !strncmp(q1, "ScanoutMap", 10) && has(q1, "px=00a40001"), "OD-21 the copies fail for over 3 s (%u so far): "
          "nothing before (%s), then the newest there is (00a40001): %s", o.copies, q0, q1);
    o.fail = 0; o.auto_ms = 20;
    pump(500);
    g_autofree char *e2 = ask("end\n", "dump");
    g_autofree char *q2 = only(e2, "p2");
    const unsigned k0 = o.asked;
    pump(700);
    check(has(q2, "px=00a40002") && o.asked == k0, "OD-21 a copy ends: the viewer gets the current one with no new guest frame, "
          "then no question any more (%u): %s", o.asked - k0, q2);
    return done("reconnect");
}

static int case_dump(void)
{
    od_start(&dplugin7, PANEL_NONE);
    guest_frame(0x00b10001); guest_frame(0x00b10002);
    pump(20);
    o.auto_ms = 40;
    double ms;
    g_autofree char *r = ctl_wait(shot_send("a.ppm"), 1, 5000, &ms);
    pump(60);
    check(!strncmp(r, "ok ", 3) && ppm_px("a.ppm") == 0xb10002, "OD-06 a screendump without a viewer: \"%s\" after %.0f ms, "
          "the guest's newest frame (b10002): %06x", r, ms, ppm_px("a.ppm"));
    check(V7 && said_ends('F'), "OD-06 then nobody again (\"%s\")", o.said->str);
    unsigned b0 = o.brought;
    for (uint32_t i = 0; i < 10; i++) guest_frame(0x00b20000 + i);
    pump(20);
    check(o.brought == b0, "OD-06 10 guest frames after it: %u brought", o.brought - b0);

    o.fail = 1000;
    unsigned k0 = o.copies;
    g_autofree char *r2 = ctl_wait(shot_send("b.ppm"), 1, 8000, &ms);
    pump(60);
    check(failed_in_time(r2, ms) && ppm_px("b.ppm") == UINT32_MAX && o.copies - k0 >= 8, "OD-07 every copy fails (%u): \"%s\" "
          "after %.0f ms, no file", o.copies - k0, r2, ms);
    check(V7 && said_ends('F'), "OD-07 then nobody again (\"%s\")", o.said->str);
    o.fail = 2;
    g_autofree char *r3 = ctl_wait(shot_send("c.ppm"), 1, 8000, &ms);
    check(!strncmp(r3, "ok ", 3) && ppm_px("c.ppm") == 0xb20009 && ms < 1500, "OD-07 two copies fail, the third ends: \"%s\" "
          "after %.0f ms, the current frame (b20009): %06x", r3, ms, ppm_px("c.ppm"));

    guest_frame(0x00b30007);
    on_sigusr1(NULL);
    pump(300);
    g_autofree char *f3 = g_strdup_printf("qdev-fb-%u.ppm", dump_count - 1);
    check(ppm_px(f3) == 0xb30007 && (!V7 || said_ends('F')), "OD-10 SIGUSR1 without a viewer: the dump holds the guest's "
          "newest frame (b30007): %06x; then nobody (\"%s\")", ppm_px(f3), o.said->str);
    return done("dump");
}

static int case_deadline(void)
{
    od_start(&dplugin7, PANEL_NONE);
    double ms1, ms2;
    o.stuck = true;
    guest_frame(0x00b40001);
    req_t q1 = shot_send("a.ppm");
    pump(1500);
    guest_frame(0x00b40002);
    req_t q2 = shot_send("b.ppm");
    g_autofree char *r1 = ctl_wait(q1, 1, 8000, &ms1), *r2 = ctl_wait(q2, 1, 8000, &ms2);
    check(failed_in_time(r1, ms1) && failed_in_time(r2, ms2), "OD-18 two dumps 1.5 s apart, no copy ends: %.0f ms (\"%s\") and "
          "%.0f ms (\"%s\") after their own begin", ms1, r1, ms2, r2);

    o.making = 0;
    o.mute = true;
    req_t q3 = shot_send("c.ppm");
    pump(2900);
    const unsigned a0 = o.asked;
    copy_end();                            /* in the scanout, not announced: seen by the next look, which is past 3 s */
    pump(60);
    const bool unseen = o.asked == a0;
    g_autofree char *r3 = ctl_wait(q3, 1, 8000, &ms1);
    check(unseen && ms1 >= 2950 && !strncmp(r3, "ok ", 3) && ppm_px("c.ppm") == 0xb40002, "OD-19 the picture is there when the "
          "time is over (%d): \"%s\" after %.0f ms: %06x", unseen, r3, ms1, ppm_px("c.ppm"));

    guest_frame(0x00b40003);
    o.mute = false;
    disp.zc_wait = true;                   /* a zero-copy flip in flight: nothing is fetched until its vblank */
    req_t q4 = shot_send("d.ppm");
    pump(1000);
    copy_end();
    pump(2600);
    disp_fetch_ready(NULL);
    g_autofree char *r4 = ctl_wait(q4, 1, 8000, &ms1);
    check(!strncmp(r4, "ok ", 3) && ppm_px("d.ppm") == 0xb40003, "OD-20 the picture is there, the fetch shut beyond the 3 s: "
          "\"%s\" after %.0f ms: %06x", r4, ms1, ppm_px("d.ppm"));
    return done("deadline");
}

static int case_mode(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00c10001);
    pump(20);
    unsigned b0 = o.brought;
    new_mode(48, 40);                      /* announced, not the guest's frame */
    guest_frame(0x00c10002);
    pump(60);
    const uint32_t cw = disp.cur.width, ch = disp.cur.height;
    check(cw == 48 && ch == 40 && o.brought == b0 + 1, "OD-08 a mode change while nobody looks: the console is %ux%u, %u "
          "picture(s) (the black surface)", cw, ch, o.brought - b0);
    g_autofree char *c0 = viewer("p0");
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    copy_end();
    pump(60);
    g_autofree char *d1 = ask("end\n", "dump");
    check(has(c0, "w=48 h=40") && !strcmp(d0, "end\n") && !strncmp(d1, "p0 ScanoutMap", 13) && has(d1, "w=48 h=40") &&
          has(d1, "px=00c10002"), "OD-08 a viewer then waits (%s) for the new geometry with the current picture: %s", sent(d0),
          d1);
    /* OD-17 */
    g_autofree char *x0 = ask("\n", "close p0");
    pump(60);
    guest_frame(0x00c10003);
    g_autofree char *c1 = viewer("p1");
    pump(60);
    const unsigned k0 = o.copies;
    o.auto_ms = 20;
    new_mode(40, 20);
    pump(500);
    g_autofree char *e1 = ask("end\n", "dump");
    g_autofree char *q1 = only(e1, "p1");
    check(!strncmp(q1, "ScanoutMap", 10) && has(q1, "w=40 h=20") && has(q1, "px=00c10003") && !has(q1, "px=00000000") &&
          o.copies == k0 + 1, "OD-17 a new mode discards the copy a viewer waits for: made again (%u), nothing of the black "
          "surface: %s", o.copies - k0, q1);
    return done("mode");
}

static int case_stopped(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00d10001);
    pump(20);
    g_autofree char *c0 = viewer("p0");
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    o.dead = true; o.making = 0;           /* no frame_ready any more */
    pump(700);
    g_autofree char *d1 = ask("end\n", "dump");
    check(V7 && !strcmp(d0, "end\n") && !strncmp(d1, "p0 ScanoutMap", 13) && has(d1, "px=00a00000"), "OD-09 the device stops "
          "while a viewer waits: it gets the newest there is (00a00000): %s", d1);
    double ms;
    g_autofree char *r = ctl_wait(shot_send("a.ppm"), 1, 8000, &ms);
    check(!strncmp(r, "err no picture", 14) && has(r, "stopped") && ms < 1000 && ppm_px("a.ppm") == UINT32_MAX, "OD-09 a "
          "screendump then: \"%s\" after %.0f ms", r, ms);
    return done("stopped");
}

static int case_always(void)
{
    setenv("QDEV_HOST_OUTPUT_ALWAYS", "1", 1);
    od_start(&dplugin7, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e10000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!strchr(o.said->str, 'F') && o.brought == 10 && has(s, " output=always output_by=none "), "OD-11 "
          "QDEV_HOST_OUTPUT_ALWAYS=1: never told \"nobody\" (\"%s\"), %u of 10 brought, stats: %s", o.said->str, o.brought, s);
    return done("always");
}
static int case_forced(void)
{
    o.force = true;
    od_start(&dplugin7, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e40000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(o.brought == 10 && has(s, " output=always output_by=none "), "OD-23 the plugin's own diagnostics: %u of 10 brought "
          "with nobody (\"%s\"), stats: %s", o.brought, o.said->str, s);
    return done("forced");
}

static int case_unable(void)
{
    od_start(&dplugin7_as6, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e20000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!o.said->len && !o.asked && o.brought == 10 && has(s, " output=fixed output_by=none "), "OD-12 an ABI-6 plugin: "
          "never asked (\"%s\", %u), %u of 10 brought, stats: %s", o.said->str, o.asked, o.brought, s);
    return done("abi6");
}
static int case_enotsup(void)
{
    o.unable = true;
    od_start(&dplugin7, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e30000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!strcmp(o.said->str, "E") && o.brought == 10 && has(s, " output=fixed "), "OD-12 a plugin that answers -ENOTSUP: "
          "asked once (\"%s\"), %u of 10 brought, stats: %s", o.said->str, o.brought, s);
    client_start();
    g_autofree char *c0 = viewer("p0");
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "p0 ScanoutMap") && has(d0, "px=00e30009") && !o.asked, "OD-12 its viewer is served at once: %s", d0);
    return done("enotsup");
}

static int case_panel(void)
{
    od_start(&dplugin7, PANEL_STANDBY);
    guest_frame(0x00f10001); guest_frame(0x00f10002);
    pump(20);
    g_autofree char *st = ctl_ask("panel status", 1, 2000, NULL);
    check(!strcmp(st, "standby") && !strcmp(o.said->str, "F") && o.brought == 0, "OD-13 a panel in %s is nobody (\"%s\"), %u "
          "brought", st, o.said->str, o.brought);
    o.auto_ms = 80;
    double ms;
    g_autofree char *r = ctl_ask("panel take", 1, 5000, &ms);
    const uint32_t first = kpt_middle_px(), px = panel_px(200);
    check(!strncmp(r, "ok taken", 8) && (first == 0 || first == 0xf10002) && px == 0xf10002, "OD-13 panel take: \"%s\" after "
          "%.0f ms, the panel then %06x; it shows the guest's current frame (f10002): %06x", r, ms, first, px);
    guest_frame(0x00f10003);
    const uint32_t next = panel_px(100);
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(next == 0xf10003 && has(s, " output=on output_by=panel "), "OD-13 the panel is in use: the next guest "
          "frame is on it (f10003): %06x; stats output_by=panel", next);
    g_autofree char *rel = ctl_ask("panel release", 1, 5000, NULL);
    pump(60);
    unsigned b0 = o.brought;
    guest_frame(0x00f10004); guest_frame(0x00f10005);
    pump(20);
    check(!strncmp(rel, "ok released", 11) && said_ends('F') && o.brought == b0, "OD-13 panel release: nobody (\"%s\"), %u "
          "brought", o.said->str, o.brought - b0);

    o.auto_ms = -1;
    /* the first line only: "accepted" */
    g_autofree char *r2 = ctl_ask("panel take notify", 1, 5000, &ms);
    const uint32_t black = panel_px(300);
    g_autofree char *st2 = ctl_ask("panel status", 1, 2000, NULL);
    check(!strcmp(r2, "accepted") && ms < 500, "OD-14 panel take notify with no copy ending: \"%s\" after %.0f ms", r2, ms);
    check(!strcmp(st2, "owner") && black == 0, "OD-14 the panel (%s) is black, not the older picture (f10003): %06x", st2,
          black);
    present(0x00bad002, 1);                /* an older frame still under way */
    const uint32_t old = panel_px(100);
    check(old == 0, "OD-14 an older frame ends meanwhile: still black: %06x", old);
    copy_end();
    const uint32_t f1 = panel_px(300);
    check(f1 == 0xf10005, "OD-14 the current picture comes: the panel shows it (f10005): %06x", f1);
    guest_frame(0x00f10006);
    const uint32_t f2 = panel_px(100);
    check(f2 == 0xf10006, "OD-14 and the next guest frame (f10006): %06x", f2);

    /* OD-22 */
    g_autofree char *rel2 = ctl_ask("panel release", 1, 5000, NULL);
    pump(60);
    guest_frame(0x00f10007);
    pump(20);
    req_t qt = ctl_send("panel take");
    pump(10);
    g_autofree char *rr = ctl_ask("panel release", 1, 5000, NULL);
    g_autofree char *rt = ctl_wait(qt, 1, 5000, NULL);
    if (!strncmp(rr, "err busy", 8)) { g_free(rr); rr = ctl_ask("panel release", 1, 5000, NULL); }   /* beside the take */
    const bool under_way = o.making != 0;
    copy_end();
    const uint32_t dark = panel_px(400);
    g_autofree char *st3 = ctl_ask("panel status", 1, 2000, NULL);
    check(!strncmp(rel2, "ok released", 11) && !strncmp(rt, "ok taken", 8) && !strncmp(rr, "ok released", 11) && under_way &&
          !strcmp(st3, "standby") && dark == UINT32_MAX && said_ends('F'), "OD-22 take (\"%s\") and release (\"%s\") with the "
          "copy still under way (%d): when it ends the panel stays released: %s, dark (%08x), nobody (\"%s\")", rt, rr,
          under_way, st3, dark, o.said->str);
    return done("panel");
}
/* the take back from standby (coordinator 2026-12-30: not dark longer than before v7).  Before v7 the scanout is the
 * guest's current frame throughout: its mode set shows it */
static int take_back(bool there, bool zero_copy)
{
    int s0, s1, s2, w, h, p0, p1, p2;
    const char *id = zero_copy ? "OD-27" : there ? "OD-26" : "OD-25";
    opt.kms_copy = !zero_copy;
    sealable = zero_copy;
    od_start(&dplugin7, PANEL_STANDBY);
    kpt_mode(32, 24);                      /* the guest's size is a mode of the connector beside its preferred one */
    kms_negotiate_zero_copy();
    guest_frame(0x00f30001);
    if (there) { o.auto_ms = 0; g_autofree char *r = ctl_wait(shot_send("t.ppm"), 1, 5000, NULL); o.auto_ms = -1; }
    pump(20);
    kpt_modesets(&s0, &w, &h, &p0);
    g_autofree char *r = ctl_ask("panel take", 1, 5000, NULL);
    kpt_modesets(&s1, &w, &h, &p1);
    const uint32_t first = kpt_middle_px();
    check(!strncmp(r, "ok taken 32x24", 14) && s1 - s0 == 1 && p1 - p0 == 1 && w == 32 && h == 24, "%s the take: \"%s\", %d mode "
          "set(s), the last %dx%d, %d look(s) at the connector", id, r, s1 - s0, w, h, p1 - p0);
    if (there || !V7) {
        check(first == 0xf30001, "%s the mode set shows the guest's current frame (f30001): %06x", id, first);
        return done("take-back");
    }
    copy_end();
    pump(6);                               /* the fetch; no vblank yet */
    if (!zero_copy) kpt_vblank(kms);
    const uint32_t px = kpt_middle_px();
    pump(100);
    kpt_modesets(&s2, &w, &h, &p2);
    if (!zero_copy) {
        check(first == 0 && px == 0xf30001, "%s black (%06x) until the copy ends, the picture at the first vblank after it: "
              "%06x", id, first, px);
        check(s2 == s1 && p2 == p1, "%s no other mode set (%d), no other look at the connector (%d)", id, s2 - s1, p2 - p1);
    } else      /* (the DRM double does not show a plugin double's own buffer: its pixels are not read here) */
        check(first == 0 && s2 - s1 == 1 && kms_zero_copy(kms) && w == 32 && h == 24 && !out.panel.open, "%s black (%06x), then "
              "the plugin's buffer itself in the same mode: %d SETCRTC to it, %dx%d, zero-copy %d", id, first, s2 - s1, w, h,
              kms_zero_copy(kms));
    return done("take-back");
}
static int case_take_back(void) { return take_back(false, false); }
static int case_take_there(void) { return take_back(true, false); }
static int case_take_zc(void) { return take_back(false, true); }
static int case_panel_start(void)
{
    od_start(&dplugin7, PANEL_OWNER);
    guest_frame(0x00f20001); (void)panel_px(40); guest_frame(0x00f20002);
    const uint32_t px = panel_px(100);
    g_autofree char *st = ctl_ask("panel status", 1, 2000, NULL);
    check(!strcmp(st, "owner") && !strchr(o.said->str, 'F') && o.brought == 2 && px == 0xf20002, "OD-15 a panel "
          "from the start (%s): the plugin is never told \"nobody\" (\"%s\"), %u of 2 brought, on the panel: %06x", st,
          o.said->str, o.brought, px);
    return done("panel-start");
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    static const struct { const char *name; int (*fn)(void); } c[] = {
        { "viewer", case_viewer }, { "reconnect", case_reconnect }, { "dump", case_dump }, { "deadline", case_deadline },
        { "mode", case_mode }, { "stopped", case_stopped }, { "always", case_always }, { "forced", case_forced },
        { "abi6", case_unable }, { "enotsup", case_enotsup }, { "panel", case_panel }, { "take-back", case_take_back },
        { "take-there", case_take_there }, { "take-zc", case_take_zc }, { "panel-start", case_panel_start },
    };
    const char *only_one = getenv("OUTPUT_ON_DEMAND_TEST_ONLY");
    int r = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(c); i++)
        if (!only_one || !strcmp(only_one, c[i].name)) r |= run(c[i].name, c[i].fn);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
