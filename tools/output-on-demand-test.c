/* output-on-demand-test - L178 OUTPUT-ON-DEMAND: port 0's picture is brought to host memory only while a viewer, the
 * --kms panel or a dump takes it, and whoever comes gets a fresh picture first.
 *
 * Production code under test: qdev-host.c compiled in (through tools/display1-slot-test.c, whose Display1 client - a
 * forked GDBus process -, plugin double's buffers and host start are used), with its Display1 server, control socket,
 * dumps and panel transitions; kms-sink.c on the DRM doubles of tools/kms-panel-test.c.  In front of it a qdp v7 plugin
 * double.  No GPU, guest, monitor or vfio-user: not E2E evidence.
 * The guest is one number, its current frame's pixel value.  The double brings each frame while it is wanted; while it is
 * not, it only counts it.  The fresh picture after a "wanted" comes when the case says so (fresh_now) or after auto_ms.
 *
 * Oracle (not derived from qdev-host.c): qdp.h v7 output_wanted (false: no frame is brought; true: 1 while the scanout
 * is older than the guest's current frame, 0 once a get_scanout() gives the fresh one; -ENOTSUP: always brought; the
 * host calls it only for abi_version >= 7), and the unit's requirement (apple-virgl L178, 2026-12-30): no copy while
 * there is no viewer, no panel in use and no waiting screenshot; when one of them appears, one fresh picture at once,
 * before that viewer gets its first frame; never an older picture as the current one; one test-only setting keeps the
 * copy on, and the state is readable (control "stats").  qdev-host.c's documented bounds: a screendump ends within 3 s
 * (then an error), a panel take waits at most 300 ms (its asker waits 500 ms for "accepted").
 *
 *  OD-01 nobody: the plugin is told so once; 100 guest frames: none brought, none fetched; stats output=idle
 *        output_by=none
 *  OD-02 a viewer registers: the plugin is asked for a fresh picture; until it is there the viewer is sent nothing, also
 *        when a frame that was still under way (older) is announced; its first picture is the fresh one, then the cursor
 *  OD-03 the next guest frames reach the viewer as always; stats output=on output_by=viewer
 *  OD-04 the viewer goes: nobody, frames are not brought; back at once with no guest frame between: served at once, with
 *        no wait; back after guest frames: again the fresh picture first
 *  OD-05 a second viewer while one is there: served at once, no question to the plugin
 *  OD-06 a screendump without a viewer: the guest's newest frame in the file, not the older scanout; then nobody again
 *  OD-07 a screendump when no fresh picture comes: an error within 3..4.5 s, no file; then nobody again
 *  OD-08 a mode change while nobody looks: the console's Width / Height follow without a viewer; a viewer then gets the
 *        new geometry with the fresh picture
 *  OD-09 the device stops while a viewer waits (0, no frame_ready): the viewer gets the newest there is within 1 s
 *  OD-10 SIGUSR1 without a viewer: the dump holds the fresh picture
 *  OD-11 QDEV_HOST_OUTPUT_ALWAYS=1: never told "nobody", every frame brought; stats output=always
 *  OD-12 a plugin that cannot (ABI 6; or -ENOTSUP): as before, stats output=fixed
 *  OD-13 a panel in standby is nobody; "panel take": the fresh picture is made first and is what the panel shows; the
 *        panel counts as in use; "panel release": nobody
 *  OD-14 "panel take notify" when no fresh picture comes: "accepted" within 500 ms, the panel is black - never the older
 *        picture - and shows the fresh one when it comes
 *  OD-15 a --kms panel from the start: the plugin is never told "nobody"
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define D1S_LIB
#include "display1-slot-test.c"
#include <sys/un.h>

struct kp_model;
struct kp_model *kpt_shared_init(void);
kms_t *kpt_sink(void);
uint32_t kpt_middle_px(void);
void kpt_vblank(kms_t *k);

#if QDP_ABI_VERSION >= 7
#define V7 1
#else
#define V7 0                               /* a host before v7: the double can only bring every frame */
#endif

/* ------------------------------------------------------------------ the qdp v7 plugin double (port 0) */
static struct {
    bool wanted, due, dead, unable;        /* due: a fresh picture was asked for and is not made yet */
    uint32_t guest;                        /* the guest's current frame */
    uint64_t skipped, shown;
    unsigned brought;
    int auto_ms;                           /* the fresh picture comes by itself so long after the question; < 0: not */
    GString *said;                         /* the host's words: 'F' false, and for true the answer '1' or '0' */
} o;
static void present(uint32_t v)            /* a picture into the scanout, announced */
{
    pport_t *p = &pp[0];
    int buf;
    for (buf = 0; buf == p->front || buf == p->held || buf == p->prev; buf++) {}
    p_fill(p, buf, v);
    p->front = buf;
    o.brought++;
    qdp_frame_info f = { .seq = ++p->seq };
    host_ops.frame_ready(host_ops.host, &f);
}
static void fresh_now(void) { if (o.due) { o.due = false; o.shown = o.skipped; present(o.guest); } }
static gboolean fresh_cb(gpointer d) { (void)d; fresh_now(); return G_SOURCE_REMOVE; }
static void guest_frame(uint32_t v)
{
    o.guest = v;
    if (o.wanted && !o.due) present(v); else if (!o.wanted) o.skipped++;
}
static G_GNUC_UNUSED int d_output_wanted(void *c, uint32_t port, bool w)
{
    (void)c;
    if (o.unable || port != 0) { g_string_append_c(o.said, 'E'); return -ENOTSUP; }
    const bool was = o.wanted;
    o.wanted = w;
    if (!w) { g_string_append_c(o.said, 'F'); o.due = false; return 0; }
    const int r = !o.dead && o.skipped != o.shown;
    if (r && !was) {
        o.due = true;
        if (o.auto_ms >= 0) g_timeout_add((guint)o.auto_ms, fresh_cb, NULL);
    }
    if (!was || !r) g_string_append_c(o.said, r ? '1' : '0');   /* (a repeated question with the same answer: once) */
    return r;
}
static const qdp_device_ops dplugin7 = {
#if QDP_ABI_VERSION >= 7
    .abi_version = 7, .output_wanted = d_output_wanted,
#else
    .abi_version = QDP_ABI_VERSION,
#endif
    .name = "output-double", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_cursor = d_get_cursor,
};
static const qdp_device_ops dplugin7_as6 = {   /* an older plugin; the member behind its version is not the host's to read */
    .abi_version = 6,
#if QDP_ABI_VERSION >= 7
    .output_wanted = d_output_wanted,
#endif
    .name = "output-double-v6", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_cursor = d_get_cursor,
};

/* ------------------------------------------------------------------ fixture */
static char ctl_path[300];
enum { PANEL_NONE, PANEL_STANDBY, PANEL_OWNER };
static void od_start(const qdp_device_ops *p, int panel)
{
    static char p0[300], owner[300], socks[300];
    alarm(60);
    plugin_init();
    p_r2(&pp[0]);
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
/* one control request from this process, the main loop running meanwhile: its first `lines` answer lines */
static char *ctl_ask(const char *line, int lines, int bound_ms, double *ms)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (g_strlcpy(a.sun_path, ctl_path, sizeof(a.sun_path)) >= sizeof(a.sun_path)) { fprintf(stderr, "path\n"); exit(2); }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    GString *r = g_string_new(NULL);
    double t0 = now_ms();
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || dprintf(fd, "%s\n", line) < 0) { perror("control"); exit(2); }
    while (lines > 0 && now_ms() - t0 < bound_ms) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        char ch;
        if (poll(&pf, 1, 2) <= 0) continue;
        while (lines > 0 && read(fd, &ch, 1) == 1) { if (ch == '\n') lines--; else g_string_append_c(r, ch); }
    }
    if (ms) *ms = now_ms() - t0;
    close(fd);
    pump(30);
    return g_string_free(r, FALSE);
}
/* the first pixel of a P6 file as 0xRRGGBB; UINT32_MAX: no such file */
static uint32_t ppm_px(const char *path)
{
    g_autofree char *b = NULL;
    gsize n = 0;
    int w, h, off = 0;
    if (!g_file_get_contents(path, &b, &n, NULL) || sscanf(b, "P6 %d %d 255%n", &w, &h, &off) != 2 || !off || (gsize)off + 4 > n)
        return UINT32_MAX;
    const uint8_t *p = (const uint8_t *)b + off + 1;
    return (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2];
}
/* a dump of the client's events, for a message */
static const char *sent(const char *dump) { return !strcmp(dump, "end\n") ? "nothing sent" : dump; }
static bool said_ends(char c) { return o.said->len && o.said->str[o.said->len - 1] == c; }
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
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    pump(100);
    g_autofree char *d0 = ask("end\n", "dump");
    check(said_ends('1') && !strcmp(d0, "end\n"), "OD-02 a viewer: a fresh picture is asked for (\"%s\"), nothing is sent "
          "until it is there: %s", o.said->str, sent(d0));
    present(0x00bad001);                   /* under way since before: older than the guest's current frame */
    cursor_announce(0, true);
    g_autofree char *d1 = ask("end\n", "dump");
    check(!strcmp(d1, "end\n"), "OD-02 an older frame still under way: nothing sent: %s", sent(d1));
    fresh_now();
    pump(60);
    g_autofree char *d2 = ask("end\n", "dump");
    const char *sm = strstr(d2, "p0 ScanoutMap"), *cd = strstr(d2, "p0 CursorDefine");
    check(!strncmp(d2, "p0 ScanoutMap", 13) && has(d2, "px=00a10063") && !has(d2, "bad001") && !has(d2, "00a00000"),
          "OD-02 the first picture is the guest's newest frame (00a10063): %s", d2);
    check(sm && cd && cd > sm && has(d2, "MouseSet x=11 y=22 on=1") && occurrences(d2, "CursorDefine") == 1,
          "OD-02 and then the cursor");

    guest_frame(0x00a20001); pump(60);
    g_autofree char *d3 = ask("end\n", "dump");
    g_autofree char *s1 = ctl_ask("stats", 1, 2000, NULL);
    check(has(d3, "px=00a20001") && has(s1, " output=on output_by=viewer output_waits=1 "), "OD-03 the next guest frame as "
          "always; stats output=on output_by=viewer output_waits=1: %s", d3);
    /* OD-05 */
    gsize n = o.said->len;
    g_autofree char *c1 = ask("\n", "connect p1 unix:path=%s/port0.sock", dir);
    pump(60);
    g_autofree char *d4 = ask("end\n", "dump");
    g_autofree char *p1 = only(d4, "p1");
    check(!strncmp(p1, "ScanoutMap", 10) && has(p1, "px=00a20001") && o.said->len == n, "OD-05 a second viewer: served at "
          "once, the plugin not asked: %s", p1);
    /* OD-04 */
    g_autofree char *x0 = ask("\n", "close p0"), *x1 = ask("\n", "close p1");
    pump(60);
    unsigned b0 = o.brought;
    check(said_ends('F'), "OD-04 the last viewer gone: the plugin is told (\"%s\")", o.said->str);
    g_autofree char *c2 = ask("\n", "connect p2 unix:path=%s/port0.sock", dir);
    pump(60);
    g_autofree char *d5 = ask("end\n", "dump");
    check(has(d5, "p2 ScanoutMap") && has(d5, "px=00a20001") && o.brought == b0 && said_ends('0'), "OD-04 back at once, no "
          "guest frame between: served at once with the picture there is, none made (%u): %s", o.brought - b0, d5);
    g_autofree char *x2 = ask("\n", "close p2");
    pump(60);
    for (uint32_t i = 1; i <= 5; i++) guest_frame(0x00a30000 + i);
    check(o.brought == b0, "OD-04 gone again: 5 guest frames, %u brought", o.brought - b0);
    o.auto_ms = 30;
    g_autofree char *c3 = ask("\n", "connect p3 unix:path=%s/port0.sock", dir);
    pump(150);
    g_autofree char *d6 = ask("end\n", "dump");
    g_autofree char *p3 = only(d6, "p3");
    check(!strncmp(p3, "ScanoutMap", 10) && has(p3, "px=00a30005") && !has(p3, "00a20001"), "OD-04 back after guest frames: "
          "the fresh picture first: %s", p3);
    return done("viewer");
}

static int case_dump(void)
{
    od_start(&dplugin7, PANEL_NONE);
    g_autofree char *f = g_strdup_printf("%s/a.ppm", dir), *l = g_strdup_printf("screendump %s", f);
    guest_frame(0x00b10001); guest_frame(0x00b10002);
    pump(20);
    o.auto_ms = 40;
    double ms;
    g_autofree char *r = ctl_ask(l, 1, 5000, &ms);
    pump(60);
    check(!strncmp(r, "ok ", 3) && ppm_px(f) == 0xb10002, "OD-06 a screendump without a viewer: \"%s\" after %.0f ms, the "
          "guest's newest frame (b10002): %06x", r, ms, ppm_px(f));
    check(V7 && said_ends('F'), "OD-06 then nobody again (\"%s\")", o.said->str);
    unsigned b0 = o.brought;
    for (uint32_t i = 0; i < 10; i++) guest_frame(0x00b20000 + i);
    pump(20);
    check(o.brought == b0, "OD-06 10 guest frames after it: %u brought", o.brought - b0);

    o.auto_ms = -1;
    g_autofree char *f2 = g_strdup_printf("%s/b.ppm", dir), *l2 = g_strdup_printf("screendump %s", f2);
    g_autofree char *r2 = ctl_ask(l2, 1, 8000, &ms);
    pump(60);
    check(!strncmp(r2, "err no fresh picture", 20) && ms >= 2900 && ms < 4500 && ppm_px(f2) == UINT32_MAX,
          "OD-07 no fresh picture comes: \"%s\" after %.0f ms, no file", r2, ms);
    check(V7 && said_ends('F'), "OD-07 then nobody again (\"%s\")", o.said->str);

    guest_frame(0x00b30007);
    o.auto_ms = 40;
    on_sigusr1(NULL);
    pump(300);
    g_autofree char *f3 = g_strdup_printf("%s/qdev-fb-%u.ppm", dir, dump_count - 1);
    check(ppm_px(f3) == 0xb30007 && (!V7 || said_ends('F')), "OD-10 SIGUSR1 without a viewer: the dump holds the guest's "
          "newest frame (b30007): %06x; then nobody (\"%s\")", ppm_px(f3), o.said->str);
    return done("dump");
}

static int case_mode(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00c10001);
    pump(20);
    unsigned b0 = o.brought;
    pp[0].w = 48; pp[0].h = 40;
    present(0);                            /* the new mode's black surface: announced, not the guest's frame */
    guest_frame(0x00c10002);
    pump(60);
    const uint32_t cw = disp.cur.width, ch = disp.cur.height;
    check(cw == 48 && ch == 40 && o.brought == b0 + 1, "OD-08 a mode change while nobody looks: the console is %ux%u, %u "
          "picture(s) (the black surface)", cw, ch, o.brought - b0);
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    fresh_now();
    pump(60);
    g_autofree char *d1 = ask("end\n", "dump");
    check(has(c0, "w=48 h=40") && !strcmp(d0, "end\n") && !strncmp(d1, "p0 ScanoutMap", 13) && has(d1, "w=48 h=40") &&
          has(d1, "px=00c10002"), "OD-08 a viewer then waits (%s) for the new geometry with the fresh picture: %s", sent(d0),
          d1);
    return done("mode");
}

static int case_stopped(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00d10001);
    pump(20);
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    o.dead = true;                         /* no frame_ready any more */
    pump(700);
    g_autofree char *d1 = ask("end\n", "dump");
    check(V7 && !strcmp(d0, "end\n") && !strncmp(d1, "p0 ScanoutMap", 13) && has(d1, "px=00a00000"), "OD-09 the device stops "
          "while a viewer waits: it gets the newest there is (00a00000): %s", d1);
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

static int case_unable(void)
{
    od_start(&dplugin7_as6, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e20000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!o.said->len && o.brought == 10 && has(s, " output=fixed output_by=none "), "OD-12 an ABI-6 plugin: never asked "
          "(\"%s\"), %u of 10 brought, stats: %s", o.said->str, o.brought, s);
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
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    pump(60);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "p0 ScanoutMap") && has(d0, "px=00e30009"), "OD-12 its viewer is served at once: %s", d0);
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
    const uint32_t px = kpt_middle_px();   /* as the take left it: no later frame needed */
    check(!strncmp(r, "ok taken", 8) && px == 0xf10002, "OD-13 panel take: \"%s\" after %.0f ms; it shows the guest's newest "
          "frame (f10002): %06x", r, ms, px);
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
    check(!strcmp(r2, "accepted") && ms < 500, "OD-14 panel take notify with no fresh picture: \"%s\" after %.0f ms", r2, ms);
    check(!strcmp(st2, "owner") && black == 0, "OD-14 the panel (%s) is black, not the older picture (f10003): %06x", st2,
          black);
    fresh_now();
    const uint32_t f1 = panel_px(300);
    check(f1 == 0xf10005, "OD-14 the fresh picture comes: the panel shows it (f10005): %06x", f1);
    guest_frame(0x00f10006);
    const uint32_t f2 = panel_px(100);
    check(f2 == 0xf10006, "OD-14 and the next guest frame (f10006): %06x", f2);
    return done("panel");
}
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
        { "viewer", case_viewer }, { "dump", case_dump }, { "mode", case_mode }, { "stopped", case_stopped },
        { "always", case_always }, { "abi6", case_unable }, { "enotsup", case_enotsup }, { "panel", case_panel },
        { "panel-start", case_panel_start },
    };
    const char *only_one = getenv("OUTPUT_ON_DEMAND_TEST_ONLY");
    int r = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(c); i++)
        if (!only_one || !strcmp(only_one, c[i].name)) r |= run(c[i].name, c[i].fn);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
