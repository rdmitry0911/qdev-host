/* output-on-demand-test - L178 OUTPUT-ON-DEMAND: port 0's picture is brought to host memory only while a viewer, the
 * --kms panel or a dump takes it, and whoever comes gets the guest's current picture first.
 *
 * Production code under test: qdev-host.c compiled in (through tools/display1-slot-test.c, whose Display1 client - a
 * forked GDBus process -, plugin double's buffers and host start are used), with its Display1 server, control socket,
 * dumps and panel transitions; kms-sink.c on the DRM doubles of tools/kms-panel-test.c.  In front of it a qdp v8 plugin
 * double. No GPU, guest, monitor or vfio-user: not E2E evidence.
 * The guest is one number, its current frame's pixel value.  The double copies each frame while it is wanted; while it is
 * not, it only counts it.  A copy the host asks for ends when the case says so (copy_end) or after auto_ms.
 *
 * Oracle (not derived from qdev-host.c): qdp.h v8 (output_wanted: false: no frame is copied; true: FRESH, the scanout has
 * a picture whose copy began after somebody came; NOT_YET, a frame_ready follows it; a copy that failed or was discarded
 * is made again when asked again; ALWAYS, every frame is copied whatever the host says; -ENOTSUP the same;
 * -ESHUTDOWN stopped; get_scanout_state: what the fetched buffer is, whatever was answered before), and the unit's
 * requirement (apple-virgl L178, 2026-12-30): no copy while there is no viewer, no panel in use and no waiting
 * screenshot; when one of them appears, one fresh picture at once, before that viewer gets
 * its first frame; never an older picture as the current one; a panel take that waits in vain takes the monitor after
 * 3 s all the same and shows what there is; one test-only setting keeps the copy on, and the state is readable (control
 * "stats").  Rulings 20261230T104905Z and T115206Z: each taker has its own deadline (3 s), begun once; what is there is
 * taken before a wait is ended as too long; a dump names its own frame; a picture that could not be mapped is not
 * delivered; a stopped device brings nothing again and again; the log says what the plugin does.  Ruling 20261230T130219Z:
 * a picture is given as the current one only by what came with its buffer; one that is ready is retried until it is
 * mapped, also after the 3 s, and counts as delivered only then; only a picture proved ready, whose fetch is held, is
 * waited for longer; a device that stops is noticed whoever holds the fetch.
 *
 *  OD-01 nobody: the plugin is told so once; 100 guest frames: none copied, none fetched; stats output=idle
 *        output_by=none
 *  OD-02 a viewer registers: a copy is asked for; until it is there the viewer is sent nothing, also when a copy that was
 *        still under way (older) is announced; its first picture is the current one, then the cursor
 *  OD-03 the next guest frames reach the viewer as always; stats output=on output_by=viewer
 *  OD-04 the viewer goes: nobody, frames are not copied; the next viewer waits for one copy, also with no guest frame
 *        between
 *  OD-05 a second viewer while one is there: served at once, no copy
 *  OD-06 a screendump without a viewer: the guest's newest frame in the file, not the older scanout, under its own
 *        sequence number; then nobody again
 *  OD-07 a screendump whose copies all fail: an error within 3..4.5 s, no file, asked for again meanwhile; then nobody
 *        again.  Two copies that fail and one that does not: the dump holds the current frame
 *  OD-08 a mode change while nobody looks: the console's Width / Height follow without a viewer; a viewer then gets the
 *        new geometry with the current picture
 *  OD-09 a stopped device: a viewer gets the newest there is within 1 s, once, a screendump an error that says so; then
 *        nothing is fetched, sent or counted as a frame any more
 *  OD-10 SIGUSR1 without a viewer: the dump holds the current picture.  A second signal while it waits does not begin its
 *        3 s again
 *  OD-11 QDEV_HOST_OUTPUT_ALWAYS=1: never told "nobody", every frame copied; stats output=always
 *  OD-12 a plugin that cannot (ABI 6; or -ENOTSUP): as before, stats output=always
 *  OD-13 a panel in standby is nobody; "panel take" lights it with the guest's current frame, never an older one; it
 *        counts as in use; "panel release": nobody
 *  OD-14 "panel take notify" when no copy ends: "accepted" within 500 ms, the monitor stays with its owner (standby), a
 *        second take or a release answers "err busy"; the picture comes: taken, it is on the panel, also when the one who
 *        asked has gone meanwhile
 *  OD-15 a --kms panel from the start: the plugin is never told "nobody"
 *  OD-16 the picture comes and cannot be mapped at first: nothing is sent; it is fetched again without a new copy or a
 *        new frame_ready, and sent
 *  OD-17 a new mode discards the copy a viewer waits for, no guest frame follows: asked for again, the viewer gets the
 *        guest's frame in the new mode, never the mode's black surface
 *  OD-18 two dumps that begin 1.5 s apart, no copy ends but an older one: each fails 3..4.5 s after its own begin
 *  OD-19 the picture is announced and not taken yet when the time is over: it is given, no error
 *  OD-20 the picture is there at the deadline and only the fetch is shut (a flip in flight): given when it opens
 *  OD-21 a viewer whose copies fail for over 3 s is shown the newest there is, and the current one once a copy ends, with
 *        no new guest frame
 *  OD-22 "panel release" after a take that waited in vain: it stays released, also when the picture comes
 *  OD-23 a plugin that copies every frame for its own diagnostics: stats output=always, and the log never says that
 *        nothing is copied
 *  OD-24 a connected viewer and a still guest: no question to the plugin and no fetch in 1.2 s
 *  OD-25 a take from standby: one mode set, in the guest's mode, one look at the connector, as before v8; the mode set
 *        shows the guest's current frame
 *  OD-27 the same with a panel that may scan the plugin's buffers (zero-copy)
 *  OD-28 "panel take" with a card that hangs (no copy ever ends): after 3..4.5 s the monitor is taken all the same and
 *        shows the last picture there is; with a stopped device within 1 s
 *  OD-29 the guest's display sleeps (copy path): the panel gets no signal and stays this guest's.  The wake in the same
 *        mode is one mode set that shows the guest's newest picture, nothing older and no black before it.  The wake in
 *        another mode shows what the plugin publishes for it: its black surface, then the guest's picture
 *  OD-30 a new mode puts its black surface over the picture after "fresh" was said and before the fetch, for a viewer, for
 *        a dump, and with both announced late: never given as the current picture; that one follows
 *  OD-31 the picture is in the scanout and its frame_ready has not come when the 3 s are over: given, under its own number;
 *        the frame_ready that comes then delivers nothing twice
 *  OD-32 the picture cannot be mapped for over 3 s, a viewer and a panel take wait, the guest is still: the panel is taken
 *        after 3 s; once it can be mapped both get it, with no new copy or announcement; one frame is counted, not before;
 *        the tries in between tell the viewer and the log once
 *  OD-33 the fetch is held throughout.  No picture: 3 s, not longer.  The device stops: noticed within 1 s.  The picture is
 *        ready: 6 s, then given up
 *  OD-34 a plugin with the ABI number 7 is not loaded
 *  OD-36 the guest's display sleeps, nobody looks: a panel take, a viewer and a screendump do not wait for a picture there
 *        cannot be: taken, told that there is nothing, "err scanout off", each within 1 s.  The wake: all get the guest's
 *        newest picture, and who comes later waits for his copy again.  The same with a guest that has shown nothing yet
 *  OD-37 the guest's display goes to sleep while a panel take and a screendump wait: answered within 1 s of that
 *  OD-39 the guest's display is on and its scanout cannot be mapped: the panel stays on, black; then the picture is back.
 *        If the guest goes to sleep meanwhile, the panel gets no signal
 *  OD-40 the card refuses the off: the panel stays on, black, and with no further word from the guest it is asked again
 *        after about 1 s: no signal.  Not asked again once the guest has woken, nor of a panel released and taken since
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
void kpt_refuse_own_off(int e);

#if QDP_ABI_VERSION >= 7
#define V7 1
#else
#define V7 0                               /* main before this unit (ABI 6): the double can only bring every frame */
#endif

/* ------------------------------------------------------------------ the qdp v8 plugin double (port 0) */
static struct {
    bool wanted, unable, force, dead;
    uint32_t guest;                        /* the guest's current frame */
    unsigned wakes, front;                 /* how often somebody came; the front picture is of this one (0: older) */
    unsigned making;                       /* the copy under way was asked for by this one, 0: none */
    uint32_t making_v;
    int auto_ms;                           /* a copy ends by itself after so long; < 0: not */
    bool disabled_retains_mode;            /* a plugin may keep the previous descriptor fields when disabling */
    int fail;                              /* so many copies fail (they end after 10 ms, with nothing) */
    bool stuck;                            /* the guest's own frames are not copied either: no copy ends */
    bool quiet;                            /* what gets into the scanout is not announced yet: announce() does it */
    bool cover;                            /* a new mode puts its black surface over the next fresh picture: right after the
                                            * plugin said "fresh", or right before the fetch of it, whichever is first */
    unsigned brought, copies, told, asked;
    GString *said;                         /* the host's changes of mind: 'F' nobody, 'T' somebody, 'E' refused */
} o;
static void announce(void)
{
    qdp_frame_info f = { .seq = pp[0].seq };
    host_ops.frame_ready(host_ops.host, &f);
}
static void present(uint32_t v, unsigned wake)   /* a picture into the scanout, announced */
{
    pport_t *p = &pp[0];
    int buf;
    for (buf = 0; buf == p->front || buf == p->held || buf == p->prev; buf++) {}
    p_fill(p, buf, v);
    p->front = buf;
    o.front = wake;
    o.brought++;
    p->seq++;
    if (!o.quiet) announce();
}
static void copy_end(void)
{
    const unsigned wake = o.making;
    if (!wake) return;
    o.making = 0;
    if (o.fail) o.fail--; else present(o.making_v, wake);
}
static gboolean copy_end_cb(gpointer d) { if (o.making == GPOINTER_TO_UINT(d)) copy_end(); return G_SOURCE_REMOVE; }
static void guest_frame(uint32_t v)
{
    o.guest = v;
    if ((o.wanted || o.force) && !o.stuck) { o.making = 0; present(v, o.wakes); }
}
static void new_mode(uint32_t w, uint32_t h)    /* the copy under way is discarded, the new black surface announced */
{
    pp[0].w = w; pp[0].h = h;
    o.making = 0;
    present(0, 0);
}
static void cover(void) { if (o.cover && o.front == o.wakes) { o.cover = false; new_mode(40, 20); } }
#if V7
static int d_output_wanted(void *c, uint32_t port, bool w)
{
    (void)c;
    if (o.unable || port != 0) { g_string_append_c(o.said, 'E'); return -ENOTSUP; }
    if (w != o.wanted) { g_string_append_c(o.said, w ? 'T' : 'F'); o.wakes += w; o.told++; } else o.asked++;
    o.wanted = w;
    if (o.force) return QDP_OUTPUT_ALWAYS;
    if (!w) return 0;
    if (o.dead) return -ESHUTDOWN;
    if (o.front == o.wakes) { cover(); return pp[0].enabled ? QDP_OUTPUT_FRESH : QDP_OUTPUT_NOT_YET; }
    if (o.making == o.wakes) return QDP_OUTPUT_NOT_YET;
    o.making = o.wakes; o.making_v = o.guest;
    o.copies++;
    if (o.fail || o.auto_ms >= 0) g_timeout_add(o.fail ? 10 : (guint)o.auto_ms, copy_end_cb, GUINT_TO_POINTER(o.making));
    return QDP_OUTPUT_NOT_YET;
}
#if QDP_ABI_VERSION >= 8
static bool d_get_scanout_state(void *c, qdp_scanout *s, qdp_scanout_state *st)
{
    cover();
    const bool r = d_get_scanout(c, s);
    if (r && !s->enabled && o.disabled_retains_mode) {
        const pport_t *p = &pp[0];
        s->offset = (uint32_t)p->front * PSLOT;
        s->width = p->w; s->height = p->h;
        s->stride = p->w * 4; s->pixman_format = FMT;
    }
    *st = (qdp_scanout_state){ .seq = pp[0].seq, .fresh = pp[0].enabled && o.front == o.wakes };
    return r;
}
#define V7_OPS .output_wanted = d_output_wanted, .get_scanout = d_get_scanout, .get_scanout_state = d_get_scanout_state
#else                                      /* the third version (experimental ABI 7): the answer and the fetch are two calls */
#define V7_OPS .output_wanted = d_output_wanted, .get_scanout = d_get_scanout
#endif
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
static char ctl_path[300], log_path[300];
/* the host's log (its stderr, written by its own thread), in a file from here on */
static void log_begin(void)
{
    snprintf(log_path, sizeof(log_path), "%s/host.log", dir);
    int fd = open(log_path, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) { perror("log"); exit(2); }
    close(fd);
    host_log_bootstrap();
    host_log_activate();
}
static char *log_text(void)
{
    char *b = NULL;
    g_usleep(20000);
    return g_file_get_contents(log_path, &b, NULL, NULL) ? b : g_strdup("");
}
static bool log_has(const char *t) { g_autofree char *b = log_text(); return strstr(b, t) != NULL; }
static bool sealable, starts_dark;
enum { PANEL_NONE, PANEL_STANDBY, PANEL_OWNER };
static void od_start(const qdp_device_ops *p, int panel)
{
    static char p0[300], owner[300], socks[300];
    alarm(60);
    log_begin();
    plugin_init();
    p_r2(&pp[0]);
    if (sealable) {                        /* as the plugin's scanout memfd: a panel may scan it itself */
        pp[0].fd = memfd_create("output-on-demand-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (pp[0].fd < 0 || ftruncate(pp[0].fd, 4 * PSLOT) < 0) { perror("memfd"); exit(2); }
        p_fill(&pp[0], 0, pp[0].value);
    }
    if (starts_dark) pp[0].enabled = false;
    o.wanted = true; o.wakes = o.front = 1; o.auto_ms = -1; o.said = g_string_new(NULL); o.guest = pp[0].value;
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
static char *ctl_lines(req_t q, int lines, int bound_ms, double *ms)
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
    return g_string_free(r, FALSE);
}
static char *ctl_wait(req_t q, int lines, int bound_ms, double *ms)
{
    char *r = ctl_lines(q, lines, bound_ms, ms);
    close(q.fd);
    pump(30);
    return r;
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
static bool failed_in_time(const char *r, double ms) { return !strncmp(r, "err no current picture", 22) && ms >= 2950 && ms < 4500; }
/* "ok <seq> WxH" with the sequence number of the picture announced last */
static bool own_seq(const char *r) { return !strncmp(r, "ok ", 3) && strtoull(r + 3, NULL, 10) == pp[0].seq; }
static int done(const char *name)
{
    client_stop();
    if (failures) { g_autofree char *l = log_text(); printf("---- the host's log\n%s----\n", l); }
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
    check(o.making == 2 && o.copies == 1 && said_ends('T') && !strcmp(d0, "end\n"), "OD-02 a viewer: one copy is asked for "
          "(%u), nothing is sent until it is there: %s", o.copies, sent(d0));
    present(0x00bad001, 1);                /* under way since before: older than the guest's current frame */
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
    check(said_ends('F'), "OD-04 the last viewer gone: the plugin is told (\"%s\")", o.said->str);
    g_autofree char *c2 = viewer("p2");
    pump(60);
    g_autofree char *d5w = ask("end\n", "dump");
    copy_end();
    pump(60);
    g_autofree char *d5 = ask("end\n", "dump");
    check(!has(d5w, "ScanoutMap") && has(d5, "p2 ScanoutMap") && has(d5, "px=00a20001") && o.copies == k0 + 1, "OD-04 back at "
          "once, no guest frame between: one copy (%u), then the picture: %s", o.copies - k0, d5);
    g_autofree char *x2 = ask("\n", "close p2");
    pump(60);
    unsigned b0 = o.brought;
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

static int map_fail;                       /* so many times the scanout is not mapped */
static void *map_or_not(void *ud, int fd, size_t aligned, size_t len)
{
    if (!map_fail) return disp_mmap(ud, fd, aligned, len);
    map_fail--;
    return NULL;
}
static int case_unmapped(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    guest_frame(0x00a40001);
    g_autofree char *c0 = viewer("p1");
    pump(60);
    disp.maps.map = map_or_not;
    map_fail = 1000;
    copy_end();
    pump(900);
    g_autofree char *d0 = ask("end\n", "dump");
    const unsigned c1 = o.copies, b0 = o.brought;
    const int tried = 1000 - map_fail;
    map_fail = 0;
    pump(400);
    g_autofree char *d = ask("end\n", "dump");
    check(tried >= 4 && !has(d0, "ScanoutMap") && !strncmp(d, "p1 ScanoutMap", 13) && has(d, "px=00a40001") &&
          occurrences(d, "ScanoutMap") == 1 && o.copies == c1 && o.brought == b0, "OD-16 the picture is there and cannot be "
          "mapped (%d times): %s; then with no new copy (%u) and no new announcement (%u): %s", tried, sent(d0),
          o.copies - c1, o.brought - b0, d);
    guest_frame(0x00a40002);
    pump(60);
    g_autofree char *d2 = ask("end\n", "dump");
    check(has(d2, "px=00a40002"), "OD-16 then as always: %s", d2);

    /* OD-21 */
    g_autofree char *x1 = ask("\n", "close p1");
    pump(60);
    guest_frame(0x00a40003);
    o.fail = 1000;
    g_autofree char *c2 = viewer("p2");
    pump(2600);
    g_autofree char *e0 = ask("end\n", "dump");
    g_autofree char *q0 = only(e0, "p2");
    pump(900);
    g_autofree char *e1 = ask("end\n", "dump");
    g_autofree char *q1 = only(e1, "p2");
    check(!*q0 && !strncmp(q1, "ScanoutMap", 10) && has(q1, "px=00a40002"), "OD-21 the copies fail for over 3 s (%u so far): "
          "nothing before (%s), then the newest there is (00a40002): %s", o.copies, q0, q1);
    o.fail = 0; o.auto_ms = 20;
    pump(500);
    g_autofree char *e2 = ask("end\n", "dump");
    g_autofree char *q2 = only(e2, "p2");
    const unsigned k0 = o.asked;
    pump(700);
    check(has(q2, "px=00a40003") && o.asked == k0, "OD-21 a copy ends: the viewer gets the current one with no new guest frame, "
          "then no question any more (%u): %s", o.asked - k0, q2);
    return done("unmapped");
}
/* OD-32: the picture is ready and cannot be mapped before the time is over; then it can, and the guest is still */
static int case_late_map(void)
{
    od_start(&dplugin7, PANEL_STANDBY);
    client_start();
    guest_frame(0x00a50001);
    disp.maps.map = map_or_not;
    map_fail = 100000;
    g_autofree char *c0 = viewer("p1");
    req_t q = ctl_send("panel take");
    pump(60);
    const uint64_t f0 = hstat.frames;
    copy_end();
    double ms;
    g_autofree char *r = ctl_wait(q, 1, 8000, &ms);
    pump(700);
    g_autofree char *d0 = ask("end\n", "dump");
    const unsigned c1 = o.copies, b0 = o.brought;
    const uint64_t f1 = hstat.frames;
    const int tried = 100000 - map_fail;
    map_fail = 0;
    const uint32_t px = panel_px(700);
    g_autofree char *d1 = ask("end\n", "dump");
    check(!strncmp(r, "ok taken", 8) && ms >= 2950 && ms < 4500 && !has(d0, "px=00a50001"), "OD-32 the picture cannot be mapped "
          "for over 3 s: the panel is taken all the same (\"%s\" after %.0f ms), the viewer: %s", r, ms, sent(d0));
    check(has(d1, "px=00a50001") && px == 0xa50001 && o.copies == c1 && o.brought == b0, "OD-32 it can be mapped now, no new copy "
          "(%u) and no new announcement (%u): the viewer gets it: %s; the panel too: %06x", o.copies - c1, o.brought - b0, d1, px);
    check(f1 == f0 && hstat.frames == f0 + 1, "OD-32 only the delivery counts as a frame: %u before it, %u with it",
          (unsigned)(f1 - f0), (unsigned)(hstat.frames - f0));
    g_autofree char *log = log_text();
    check(tried >= 10 && occurrences(d0, "Disable") == 1 && occurrences(log, "scanout off 32x24") == 1 &&
          occurrences(log, "screen blanked") == 1, "OD-32 tried %d times: the viewer was told once that there is nothing (%u), the "
          "log says it once (%u), the panel was blanked once (%u)", tried, occurrences(d0, "Disable"),
          occurrences(log, "scanout off 32x24"), occurrences(log, "screen blanked"));
    return done("late-map");
}
/* the answer "fresh", the buffer and its announcement come from two threads: every order of them */
static int case_orders(void)
{
    od_start(&dplugin7, PANEL_NONE);
    client_start();
    double ms;
    guest_frame(0x00e50001);
    g_autofree char *c0 = viewer("p1");
    pump(60);
    o.cover = true;
    copy_end();
    pump(400);
    g_autofree char *d0 = ask("end\n", "dump");
    copy_end();
    pump(100);
    g_autofree char *d1 = ask("end\n", "dump");
    check(!o.cover && !has(d0, "ScanoutMap") && !strncmp(d1, "p1 ScanoutMap", 13) && has(d1, "w=40 h=20") &&
          has(d1, "px=00e50001") && !has(d1, "px=00000000"), "OD-30 a new mode's black surface between \"fresh\" and the fetch, a "
          "viewer: %s; then: %s", sent(d0), d1);
    g_autofree char *x0 = ask("\n", "close p1");
    pump(60);
    guest_frame(0x00e50002);
    o.cover = true;
    req_t q = shot_send("a.ppm");
    pump(60);
    copy_end();
    pump(400);
    copy_end();
    g_autofree char *r = ctl_wait(q, 1, 8000, &ms);
    check(!o.cover && own_seq(r) && ppm_px("a.ppm") == 0xe50002, "OD-30 the same, a dump: \"%s\" (%u), %06x", r,
          (unsigned)pp[0].seq, ppm_px("a.ppm"));
    pump(60);
    guest_frame(0x00e50012);
    o.cover = o.quiet = true;              /* the picture and the surface over it: neither is announced yet */
    req_t qq = shot_send("aq.ppm");
    pump(60);
    copy_end();
    pump(400);
    o.quiet = false;
    announce();
    pump(300);
    copy_end();
    g_autofree char *rq = ctl_wait(qq, 1, 8000, &ms);
    check(!o.cover && own_seq(rq) && ppm_px("aq.ppm") == 0xe50012, "OD-30 the same, and both are announced late: \"%s\" (%u), "
          "%06x", rq, (unsigned)pp[0].seq, ppm_px("aq.ppm"));
    pump(60);

    guest_frame(0x00e50003);
    o.quiet = true;
    req_t q1 = shot_send("b.ppm");
    pump(2800);
    g_usleep(400000);
    copy_end();                            /* in the scanout; the plugin's thread has not called frame_ready() yet */
#if V7
    output_tick(NULL);
#endif
    g_autofree char *r1 = ctl_wait(q1, 1, 8000, &ms);
    const uint64_t f1 = hstat.frames;
    o.quiet = false;
    announce();
    pump(60);
    check(hstat.frames == f1, "OD-31 its announcement comes after it was given: no second delivery (%u)",
          (unsigned)(hstat.frames - f1));
    check(ms >= 2950 && own_seq(r1) && ppm_px("b.ppm") == 0xe50003, "OD-31 the picture is ready and not announced yet when the "
          "time is over: \"%s\" (%u) after %.0f ms: %06x", r1, (unsigned)pp[0].seq, ms, ppm_px("b.ppm"));

    o.stuck = true;
    guest_frame(0x00e50004);
    disp.zc_wait = true;                   /* a flip in flight that does not end: nothing can be fetched */
    g_autofree char *c1 = viewer("p2");
    req_t q2 = shot_send("c.ppm");
    g_autofree char *r2 = ctl_wait(q2, 1, 8000, &ms);
    pump(100);
    g_autofree char *d2 = ask("end\n", "dump");
    g_autofree char *p2 = only(d2, "p2");
    check(failed_in_time(r2, ms) && !strncmp(p2, "ScanoutMap", 10) && has(p2, "px=00e50003"), "OD-33 no picture, and the fetch is "
          "shut: the dump ends after %.0f ms (\"%s\"), the viewer has the last one there is: %s", ms, r2, p2);
    g_autofree char *x1 = ask("\n", "close p2");
    pump(60);
    req_t q3 = shot_send("d.ppm");
    pump(400);
    o.dead = true; o.making = 0;
    g_autofree char *r3 = ctl_wait(q3, 1, 8000, &ms);
    check(!strncmp(r3, "err no current picture", 22) && has(r3, "stopped") && ms < 1000, "OD-33 the device stops while the fetch "
          "is shut: \"%s\" after %.0f ms", r3, ms);
    o.dead = false;
    req_t q4 = shot_send("e.ppm");
    pump(100);
    copy_end();
    g_autofree char *r4 = ctl_wait(q4, 1, 9000, &ms);
    check(!strncmp(r4, "err no current picture", 22) && ms >= 5950 && ms < 7500 && ppm_px("e.ppm") == UINT32_MAX, "OD-33 the "
          "picture is ready and the fetch stays shut: given up after %.0f ms (\"%s\")", ms, r4);
    disp_fetch_ready(NULL);
    return done("orders");
}

static int case_old_notice(void)
{
    od_start(&dplugin7, PANEL_NONE);
    req_t shot = shot_send("old-notice.ppm");
    pump(60);
    guest_frame(0x00e60001);
    o.quiet = true;
    guest_frame(0x00e60002);
#if V7
    output_tick(NULL);
#endif
    g_autofree char *reply = ctl_wait(shot, 1, 2000, NULL);
    const uint64_t delivered = hstat.frames;
    o.quiet = false;
    announce();
    pump(60);
    check(own_seq(reply) && ppm_px("old-notice.ppm") == 0xe60002 && hstat.frames == delivered,
          "OD-35 an older notice fetches the latest picture (%s); its own notice adds %u frames",
          reply, (unsigned)(hstat.frames - delivered));
    return done("old-notice");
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
    check(own_seq(r) && ppm_px("a.ppm") == 0xb10002, "OD-06 a screendump without a viewer: \"%s\" after %.0f ms, "
          "the guest's newest frame (b10002): %06x, its own number (%u)", r, ms, ppm_px("a.ppm"), (unsigned)pp[0].seq);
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
    o.stuck = true; o.auto_ms = -1;
    const double t0 = now_ms();
    on_sigusr1(NULL);
    pump(2000);
    const bool waits = !log_has("dump: no current picture");
    on_sigusr1(NULL);
    while (!log_has("dump: no current picture") && now_ms() - t0 < 8000) pump(20);
    ms = now_ms() - t0;
    check(waits && ms >= 2950 && ms < 4500, "OD-10 no copy ends, a second signal after 2 s: given up %.0f ms after the first",
          ms);
    pump(60);
    check(V7 && said_ends('F'), "OD-10 then nobody again (\"%s\")", o.said->str);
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
    present(0x00bad001, 1);                /* an older copy ends: not what the dump waits for */
    guest_frame(0x00b40002);
    req_t q2 = shot_send("b.ppm");
    g_autofree char *r1 = ctl_wait(q1, 1, 8000, &ms1), *r2 = ctl_wait(q2, 1, 8000, &ms2);
    check(failed_in_time(r1, ms1) && failed_in_time(r2, ms2) && ppm_px("a.ppm") == UINT32_MAX, "OD-18 two dumps 1.5 s apart, "
          "no copy ends but an older one: %.0f ms (\"%s\") and "
          "%.0f ms (\"%s\") after their own begin", ms1, r1, ms2, r2);

    req_t q3 = shot_send("c.ppm");
    pump(2800);
    g_usleep(400000);
    copy_end();                            /* announced, not taken yet; the look that finds the 3 s over comes first */
#if V7
    output_tick(NULL);
#endif
    g_autofree char *r3 = ctl_wait(q3, 1, 8000, &ms1);
    check(ms1 >= 2950 && own_seq(r3) && ppm_px("c.ppm") == 0xb40002, "OD-19 the picture is there, not taken yet, when the time "
          "is over: \"%s\" after %.0f ms: %06x", r3, ms1, ppm_px("c.ppm"));

    guest_frame(0x00b40003);
    disp.zc_wait = true;                   /* a zero-copy flip in flight: nothing is fetched until its vblank */
    req_t q4 = shot_send("d.ppm");
    pump(1000);
    copy_end();
    pump(2600);
    disp_fetch_ready(NULL);
    g_autofree char *r4 = ctl_wait(q4, 1, 8000, &ms1);
    check(own_seq(r4) && ppm_px("d.ppm") == 0xb40003, "OD-20 the picture is there, the fetch shut beyond the 3 s: "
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
    check(!strncmp(r, "err no current picture", 22) && has(r, "stopped") && ms < 1000 && ppm_px("a.ppm") == UINT32_MAX, "OD-09 a "
          "screendump then: \"%s\" after %.0f ms", r, ms);
    /* a viewer stays, the guest is still and the device stopped: nothing happens again and again */
    g_autofree char *e0 = ask("end\n", "dump");
    const unsigned g0 = get0_calls;
    const uint64_t f0 = hstat.frames;
    const double p0 = last_present_t;
    pump(1200);
    g_autofree char *e1 = ask("end\n", "dump");
    check(!strcmp(e1, "end\n") && get0_calls == g0 && hstat.frames == f0 && last_present_t == p0, "OD-09 1.2 s later: %s, %u "
          "fetches, %u frames counted, idle_s goes on (%d)", sent(e1), get0_calls - g0, (unsigned)(hstat.frames - f0),
          last_present_t == p0);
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
    check(log_has("the plugin copies every frame") && !log_has("not copied"), "OD-23 and the log says so");
    return done("forced");
}

static int case_unable(void)
{
    od_start(&dplugin7_as6, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e20000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!o.said->len && !o.asked && o.brought == 10 && has(s, " output=always output_by=none "), "OD-12 an ABI-6 plugin: "
          "never asked (\"%s\", %u), %u of 10 brought, stats: %s", o.said->str, o.asked, o.brought, s);
#if QDP_ABI_VERSION >= 8
    const bool only7 = plugin_abi_known(1) && plugin_abi_known(6) && !plugin_abi_known(7) && plugin_abi_known(8) &&
                       !plugin_abi_known(9) && !plugin_abi_known(0);
#else
    const bool only7 = false;
#endif
    check(only7, "OD-34 the ABI numbers 1..6 and 8 are taken at load, 7 (experiments with two layouts) is refused");
    return done("abi6");
}
static int case_enotsup(void)
{
    o.unable = true;
    od_start(&dplugin7, PANEL_NONE);
    for (uint32_t i = 0; i < 10; i++) { guest_frame(0x00e30000 + i); pump(5); }
    g_autofree char *s = ctl_ask("stats", 1, 2000, NULL);
    check(!strcmp(o.said->str, "E") && o.brought == 10 && has(s, " output=always "), "OD-12 a plugin that answers -ENOTSUP: "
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
    check(!strncmp(r, "ok taken", 8) && first == 0xf10002 && px == 0xf10002, "OD-13 panel take: \"%s\" after %.0f ms, the panel "
          "is lit with the guest's current frame (f10002): %06x, %06x", r, ms, first, px);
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
    req_t q2 = ctl_send("panel take notify");
    g_autofree char *r2 = ctl_lines(q2, 1, 5000, &ms);
    const uint32_t dark = panel_px(300);
    g_autofree char *st2 = ctl_ask("panel status", 1, 2000, NULL), *t2 = ctl_ask("panel take", 1, 2000, NULL);
    g_autofree char *u2 = ctl_ask("panel release", 1, 2000, NULL);
    check(!strcmp(r2, "accepted") && ms < 500 && !strcmp(st2, "standby") && dark == UINT32_MAX, "OD-14 panel take notify with no "
          "copy ending: \"%s\" after %.0f ms; the monitor is not touched yet (%s, %08x)", r2, ms, st2, dark);
    check(!strncmp(t2, "err busy", 8) && !strncmp(u2, "err busy", 8), "OD-14 a second take (\"%s\"), a release (\"%s\")", t2, u2);
    present(0x00bad002, 1);                /* an older copy ends meanwhile */
    const uint32_t old = panel_px(100);
    copy_end();
    g_autofree char *r3 = ctl_wait(q2, 1, 5000, &ms);
    const uint32_t f1 = kpt_middle_px();
    check(old == UINT32_MAX && !strncmp(r3, "ok taken", 8) && f1 == 0xf10005, "OD-14 not for an older one (%08x); the current "
          "one comes: \"%s\", it is on the panel (f10005): %06x", old, r3, f1);
    guest_frame(0x00f10006);
    const uint32_t f2 = panel_px(100);
    check(f2 == 0xf10006, "OD-14 and the next guest frame (f10006): %06x", f2);

    g_autofree char *rel2 = ctl_ask("panel release", 1, 5000, NULL);
    pump(60);
    guest_frame(0x00f10007);
    req_t q4 = ctl_send("panel take");
    pump(60);
    close(q4.fd);
    pump(60);
    copy_end();
    const uint32_t f3 = panel_px(300);
    check(!strncmp(rel2, "ok released", 11) && f3 == 0xf10007, "OD-14 the one who asked goes while the take waits: the panel is "
          "taken all the same (f10007): %06x", f3);
    return done("panel");
}
/* the card hangs or the device is stopped: the monitor is taken all the same */
static int case_hang(void)
{
    od_start(&dplugin7, PANEL_STANDBY);
    o.stuck = true;
    guest_frame(0x00f50001);
    pump(20);
    double ms;
    g_autofree char *r = ctl_ask("panel take", 1, 8000, &ms);
    const uint32_t px = kpt_middle_px();
    g_autofree char *st = ctl_ask("panel status", 1, 2000, NULL);
    check(!strncmp(r, "ok taken", 8) && ms >= 2950 && ms < 4500 && !strcmp(st, "owner") && px == 0xa00000, "OD-28 panel take, no "
          "copy ever ends: \"%s\" after %.0f ms, %s, the last picture there is (a00000): %06x", r, ms, st, px);
    copy_end();
    const uint32_t f1 = panel_px(300);
    check(f1 == 0xf50001, "OD-28 the card goes on after all: the current one (f50001): %06x", f1);

    /* OD-22 */
    g_autofree char *rel = ctl_ask("panel release", 1, 5000, NULL);
    pump(60);
    guest_frame(0x00f50002);
    g_autofree char *r2 = ctl_ask("panel take", 1, 8000, &ms), *rel2 = ctl_ask("panel release", 1, 5000, NULL);
    const bool under_way = o.making != 0;
    copy_end();
    const uint32_t dark = panel_px(400);
    g_autofree char *st2 = ctl_ask("panel status", 1, 2000, NULL);
    check(!strncmp(rel, "ok released", 11) && !strncmp(r2, "ok taken", 8) && !strncmp(rel2, "ok released", 11) && under_way &&
          !strcmp(st2, "standby") && dark == UINT32_MAX && said_ends('F'), "OD-22 a take in vain (\"%s\"), a release (\"%s\"), "
          "then the copy ends (%d): %s, dark (%08x), nobody (\"%s\")", r2, rel2, under_way, st2, dark, o.said->str);

    o.dead = true;
    guest_frame(0x00f50003);
    g_autofree char *r3 = ctl_ask("panel take", 1, 8000, &ms);
    const uint32_t last = kpt_middle_px();
    check(!strncmp(r3, "ok taken", 8) && ms < 1000 && last == 0xf50002, "OD-28 a stopped device: \"%s\" after %.0f ms, the last "
          "picture there is (f50002): %06x", r3, ms, last);
    return done("hang");
}
/* the take from standby (coordinator 2026-12-30: not dark longer than before v8): one mode set, which shows the picture */
static int take_back(bool zero_copy)
{
    int s0, s1, s2, w, h, p0, p1, p2;
    const char *id = zero_copy ? "OD-27" : "OD-25";
    opt.kms_copy = !zero_copy;
    sealable = zero_copy;
    od_start(&dplugin7, PANEL_STANDBY);
    kpt_mode(32, 24);                      /* the guest's size is a mode of the connector beside its preferred one */
    kms_negotiate_zero_copy();
    guest_frame(0x00f30001);
    pump(20);
    kpt_modesets(&s0, &w, &h, &p0);
    req_t q = ctl_send("panel take");
    pump(200);
    kpt_modesets(&s1, &w, &h, &p1);
    copy_end();
    g_autofree char *r = ctl_wait(q, 1, 5000, NULL);
    kpt_modesets(&s2, &w, &h, &p2);
    const uint32_t first = kpt_middle_px();
    check(!strncmp(r, "ok taken 32x24", 14) && s2 - s0 == 1 && p2 - p0 == 1 && w == 32 && h == 24, "%s the take: \"%s\", %d mode "
          "set(s), the last %dx%d, %d look(s) at the connector", id, r, s2 - s0, w, h, p2 - p0);
    check(!V7 || (s1 == s0 && p1 == p0), "%s none of them before the picture is there (%d, %d)", id, s1 - s0, p1 - p0);
    /* (zero-copy: the DRM double does not show a plugin double's own buffer) */
    if (zero_copy) check(kms_zero_copy(kms), "%s the plugin's buffer itself is on the panel", id);
    else check(first == 0xf30001, "%s the mode set shows the guest's current frame (f30001): %06x", id, first);
    return done("take-back");
}
static int case_take_back(void) { return take_back(false); }
static int case_take_zc(void) { return take_back(true); }
static int case_asleep(void)
{
    double t, v, d;
    opt.kms_copy = true;
    od_start(&dplugin7, PANEL_STANDBY);
    client_start();
    o.auto_ms = 10;
    guest_frame(0x00f70001);
    pp[0].enabled = false;
    present(0x00f70001, o.front);
    pump(60);
    g_autofree char *r = ctl_ask("panel take", 1, 9000, &t);
    g_autofree char *st = ctl_ask("panel status", 1, 2000, NULL);
    const uint32_t px = panel_px(100);
    check(!strncmp(r, "ok taken", 8) && t < 1000 && !strcmp(st, "owner") && (px == 0 || px == UINT32_MAX), "OD-36 the guest's "
          "display sleeps: \"%s\" after %.0f ms, %s, nothing on the panel (%08x)", r, t, st, px);
    const double t0 = now_ms();
    g_autofree char *c0 = viewer("p0"), *d0 = NULL;
    do { pump(20); g_free(d0); d0 = ask("end\n", "dump"); } while (!strcmp(d0, "end\n") && now_ms() - t0 < 5000);
    v = now_ms() - t0;
    check(occurrences(d0, "Disable") == 1 && !has(d0, "px=") && v < 1000, "OD-36 a viewer is told that there is nothing, after "
          "%.0f ms: %s", v, sent(d0));
    g_autofree char *e = ctl_wait(shot_send("asleep.ppm"), 1, 9000, &d);
    check(!strcmp(e, "err scanout off") && d < 1500 && ppm_px("asleep.ppm") == UINT32_MAX, "OD-36 a screendump: \"%s\" after %.0f ms",
          e, d);
    /* the wake as the plugin shows it: the mode's black surface first.  The display that was off ended no wait: a screendump
     * now gets the guest's picture, not the black one */
    disp.zc_wait = true;                           /* a sink still holds the preceding scanout */
    g_autofree char *held_off = ctl_wait(shot_send("held-asleep.ppm"), 1, 2000, &d);
    check(!strcmp(held_off, "err scanout off") && d < 1500,
          "OD-36 holding a known-off scanout with no new publication leaves the quick response: %s", held_off);
    pp[0].enabled = true;
    o.guest = 0x00f70002;
    o.auto_ms = -1;
    present(0, 0);
    req_t wake_shot = shot_send("awake.ppm");
    pump(350);
    check(ctl_shots_pending(), "OD-36 the dump waits while the wake mode's scanout cannot yet be fetched");
    disp_fetch_ready(NULL);
    copy_end();
    g_autofree char *e1 = ctl_wait(wake_shot, 1, 4000, NULL);
    const uint32_t up = panel_px(200);
    g_autofree char *d1 = ask("end\n", "dump");
    check(up == 0xf70002 && has(d1, "px=00f70002") && own_seq(e1) && ppm_px("awake.ppm") == 0xf70002, "OD-36 the wake: the panel "
          "%06x, the viewer %s, a screendump \"%s\"", up, sent(d1), e1);
    client_stop();
    g_autofree char *rel = ctl_ask("panel release", 1, 5000, NULL);
    pump(100);
    o.auto_ms = 700;                               /* longer than the host's next look */
    guest_frame(0x00f70003);
    const bool nobody = said_ends('F');
    g_autofree char *e2 = ctl_wait(shot_send("later.ppm"), 1, 9000, NULL);
    check(nobody && own_seq(e2) && ppm_px("later.ppm") == 0xf70003, "OD-36 then nobody (%d, \"%s\"); a screendump waits for its "
          "copy as always: \"%s\", %06x", nobody, rel, e2, ppm_px("later.ppm"));
    return done("asleep");
}
static int case_starts_dark(void)
{
    double t, d;
    starts_dark = true;
    od_start(&dplugin7, PANEL_STANDBY);
    g_autofree char *r = ctl_ask("panel take", 1, 9000, &t), *e = ctl_wait(shot_send("dark.ppm"), 1, 9000, &d);
    check(!strncmp(r, "ok taken", 8) && t < 1000 && !strcmp(e, "err scanout off") && d < 1500, "OD-36 a guest that has shown "
          "nothing yet: \"%s\" after %.0f ms, \"%s\" after %.0f ms", r, t, e, d);
    return done("starts-dark");
}
static int case_falls_asleep(void)
{
    double t, d;
    od_start(&dplugin7, PANEL_STANDBY);
    guest_frame(0x00f80001);
    req_t take = ctl_send("panel take"), shot = shot_send("falls-asleep.ppm");
    pump(400);
    const bool waits = o.making != 0;              /* no copy ends */
    const double t0 = now_ms();
    o.making = 0;
    pp[0].enabled = false;
    present(0x00f80001, 0);
    g_autofree char *r = ctl_wait(take, 1, 9000, NULL);
    t = now_ms() - t0;
    g_autofree char *e = ctl_wait(shot, 1, 9000, NULL);
    d = now_ms() - t0;
    check(waits && !strncmp(r, "ok taken", 8) && t < 1000 && !strcmp(e, "err scanout off") && d < 1000, "OD-37 the guest's display "
          "goes to sleep while they wait (%d): \"%s\" after %.0f ms, \"%s\" after %.0f ms", waits, r, t, e, d);
    return done("falls-asleep");
}
static int case_wake_held(void)
{
    starts_dark = true;
    od_start(&dplugin7, PANEL_NONE);
    disp.zc_wait = true;
    req_t shot = shot_send("wake-held.ppm");
    on_sigusr1(NULL);
    pp[0].enabled = true;
    guest_frame(0x00f90001);
    pump(350);
    check(o.front == o.wakes && out.usr1 && ctl_shots_pending(),
          "OD-38 a ready wake frame remains pending for the control and signal dumps while fetch is held");
    disp_fetch_ready(NULL);
    g_autofree char *r = ctl_wait(shot, 1, 4000, NULL);
    pump(100);
    check(own_seq(r) && ppm_px("wake-held.ppm") == 0xf90001 && ppm_px("qdev-fb-0.ppm") == 0xf90001,
          "OD-38 both dumps receive the fresh frame when fetch opens, shot reply: %s", r);
    return done("wake-held");
}
/* L178 OUTPUT-OFF-ASLEEP: the guest says that its display sleeps (QMetal: the zero-size mode; the plugin: a disabled
 * scanout, announced), or wakes */
#define DARK UINT32_MAX
static void guest_display(bool on) { pp[0].enabled = on; present(o.guest, o.front); }
static int modesets(void) { int s, w, h, p; kpt_modesets(&s, &w, &h, &p); return s; }
static uint32_t first_px(void)              /* the first thing on a dark panel */
{
    uint32_t px = DARK;
    for (int i = 0; i < 500 && px == DARK; i++) { pump(1); px = kpt_middle_px(); }   /* no vblank handled yet */
    return px;
}
static int case_sleep(void)
{
    opt.kms_copy = true;
    od_start(&dplugin7, PANEL_OWNER);
    guest_frame(0x00f40001);
    const uint32_t before = panel_px(100);
    const int s0 = modesets();
    guest_display(false);
    const uint32_t off = panel_px(200);
    guest_frame(0x00f40002);               /* a last frame ends in the sleep: the plugin's front, not shown */
    const uint32_t still_off = panel_px(100);
    const int s1 = modesets();
    g_autofree char *st = ctl_ask("panel status", 1, 2000, NULL);
    check(before == 0xf40001 && off == DARK && still_off == DARK && s1 == s0 && !strcmp(st, "owner"), "OD-29 the "
          "guest's display sleeps: the panel showed %06x, then no signal (%08x), also when a last frame ends (%08x), and stays "
          "this guest's (%s)", before, off, still_off, st);
    guest_display(true);
    const uint32_t first = first_px();
    pump(100);
    const int s2 = modesets();
    check(first == 0xf40002 && s2 - s1 == 1, "OD-29 the wake: the first thing on the panel is the guest's newest picture "
          "(f40002): %06x, with the one mode set (%d) that brings the signal back", first, s2 - s1);
    guest_frame(0x00f40003);
    const uint32_t next = panel_px(100);
    check(next == 0xf40003, "OD-29 then the next guest frame (f40003): %06x", next);
    guest_display(false);
    const uint32_t off2 = panel_px(200);
    pp[0].enabled = true;
    new_mode(48, 24);                      /* the plugin's own black surface first: not fresh */
    const uint32_t first2 = first_px();
    guest_frame(0x00f40004);
    const uint32_t then = panel_px(200);
    check(off2 == DARK && first2 == 0 && then == 0xf40004, "OD-29 asleep (%08x), the wake in another mode: the plugin's black "
          "surface (%06x), then the guest's picture (f40004): %06x", off2, first2, then);
    return done("sleep");
}
static int case_not_mapped(void)
{
    opt.kms_copy = true;
    od_start(&dplugin7, PANEL_OWNER);
    guest_frame(0x00f50001);
    const uint32_t before = panel_px(100);
    const int s0 = modesets();
    disp.maps.map = map_or_not;
    map_fail = 100000;
    new_mode(40, 20);
    guest_frame(0x00f50002);
    const uint32_t lit = panel_px(1500);
    const int tried = 100000 - map_fail;
    check(before == 0xf50001 && tried > 0 && lit == 0 && modesets() == s0, "OD-39 the guest's display is on, its new scanout not "
          "mapped (%d tries): the panel stays on, black: %08x", tried, lit);
    map_fail = 0;
    guest_frame(0x00f50003);
    const uint32_t back = panel_px(300);
    check(back == 0xf50003, "OD-39 it can be mapped again: the guest's picture (f50003): %06x", back);
    map_fail = 100000;
    new_mode(32, 24);
    const uint32_t lit2 = panel_px(300);
    pp[0].enabled = false;
    o.disabled_retains_mode = true;
    announce();
    const uint32_t off = panel_px(1500);
    o.disabled_retains_mode = false;
    check(lit2 == 0 && off == DARK, "OD-39 not mapped again: %08x; then the guest's display sleeps: no signal (%08x)", lit2, off);
    map_fail = 0;
    pp[0].enabled = true;
    guest_frame(0x00f50004);
    const uint32_t up = panel_px(300);
    check(up == 0xf50004, "OD-39 the wake (f50004): %06x", up);
    return done("not-mapped");
}
static int case_off_refused(void)
{
    opt.kms_copy = true;
    od_start(&dplugin7, PANEL_OWNER);
    guest_frame(0x00f60001); (void)panel_px(100);
    const unsigned b0 = o.brought + 1;
    kpt_refuse_own_off(EBUSY);
    guest_display(false);
    const uint32_t lit = panel_px(400);
    kpt_refuse_own_off(0);
    const uint32_t off = panel_px(1200);
    g_autofree char *l1 = log_text();
    check(lit == 0 && off == DARK && o.brought == b0 && occurrences(l1, "output off refused") == 1, "OD-40 the card refuses the "
          "off: the panel stays on, black (%08x); asked again with no further word from the guest: no signal (%08x)", lit, off);
    guest_display(true); (void)panel_px(200);
    kpt_refuse_own_off(EBUSY);
    guest_display(false);
    const uint32_t lit2 = panel_px(300);
    kpt_refuse_own_off(0);
    guest_display(true);
    guest_frame(0x00f60002);
    const uint32_t up = panel_px(200), later = panel_px(1500);
    check(lit2 == 0 && up == 0xf60002 && later == 0xf60002, "OD-40 refused (%08x), then the guest wakes: its picture (%06x), "
          "and it stays (%06x)", lit2, up, later);
    kpt_refuse_own_off(EBUSY);
    guest_display(false);
    const uint32_t lit3 = panel_px(100);
    kpt_refuse_own_off(0);
    const double t0 = now_ms();
    g_autofree char *rel = ctl_ask("panel release", 1, 5000, NULL);
    const uint32_t gone = panel_px(20);
    g_autofree char *take = ctl_ask("panel take", 1, 9000, NULL);
    const double t = now_ms() - t0;                /* the next question to the card was due 1 s after the refusal */
    const uint32_t taken = panel_px(1500);
    check(lit3 == 0 && !strcmp(rel, "ok released") && gone == DARK && !strncmp(take, "ok taken", 8) && t < 850 && taken == 0,
          "OD-40 refused (%08x), then released (\"%s\", %08x) and taken again (\"%s\", %.0f ms): lit, black, and it stays (%08x)",
          lit3, rel, gone, take, t, taken);
    /* it refuses for longer: asked after 1 s, 2 s, 4 s, one line in the log */
    guest_display(true); (void)panel_px(200);
    g_autofree char *l2 = log_text();
    const unsigned r0 = occurrences(l2, "output off refused");
    kpt_refuse_own_off(EBUSY);
    guest_display(false);
    const uint32_t lit4 = panel_px(3600);
    kpt_refuse_own_off(0);
    const uint32_t still = panel_px(1500), off4 = panel_px(2600);
    g_autofree char *l3 = log_text();
    check(lit4 == 0 && still == 0 && off4 == DARK && occurrences(l3, "output off refused") == r0 + 1, "OD-40 refused for 3.6 s "
          "(%08x): asked ever more seldom (%08x), then no signal (%08x), one line in the log", lit4, still, off4);
    /* the panel asked back to another instance (a hand-back: a transition that holds no sink) */
    guest_display(true); (void)panel_px(200);
    kx.kind = KX_HANDBACK;
    guest_display(false);
    const uint32_t busy = panel_px(1500);
    kx.kind = KX_NONE;
    const uint32_t off5 = panel_px(1300);
    check(busy == 0 && off5 == DARK, "OD-40 the guest goes to sleep during a hand-back: lit, black (%08x); after it, no signal "
          "(%08x)", busy, off5);
    return done("off-refused");
}
static int case_sleep_pending_wake(void)
{
    opt.kms_copy = true;
    od_start(&dplugin7, PANEL_OWNER);
    guest_frame(0x00fa0001);
    check(panel_px(150) == 0xfa0001, "OD-41 a valid frame on the panel");
    kpt_refuse_own_off(EBUSY);
    guest_display(false);
    check(panel_px(350) == 0, "OD-41 a refused CRTC off leaves the panel lit black");
    listener_t hold = { .busy = true, .map_held = true };
    g_ptr_array_add(listeners, &hold);
    guest_display(true);
    guest_frame(0x00fa0002);
    kpt_refuse_own_off(0);
    const uint32_t px = panel_px(1100);
    check(hs.frame && px == 0, "OD-41 a pending wake held by Display1 postpones the old CRTC off: %08x", px);
    g_ptr_array_remove(listeners, &hold);
    disp_take_frame();
    check(panel_px(300) == 0xfa0002, "OD-41 the fresh wake frame is visible after custody opens");
    return done("sleep-pending-wake");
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
        { "viewer", case_viewer }, { "unmapped", case_unmapped }, { "late-map", case_late_map }, { "orders", case_orders },
        { "old-notice", case_old_notice },
        { "dump", case_dump },{ "deadline", case_deadline },
        { "mode", case_mode }, { "stopped", case_stopped }, { "always", case_always }, { "forced", case_forced },
        { "abi6", case_unable }, { "enotsup", case_enotsup }, { "panel", case_panel }, { "hang", case_hang },
        { "take-back", case_take_back }, { "take-zc", case_take_zc }, { "panel-start", case_panel_start },
        { "asleep", case_asleep }, { "falls-asleep", case_falls_asleep }, { "starts-dark", case_starts_dark },
        { "wake-held", case_wake_held }, { "sleep", case_sleep }, { "not-mapped", case_not_mapped },
        { "off-refused", case_off_refused }, { "sleep-pending-wake", case_sleep_pending_wake },
    };
    const char *only_one = getenv("OUTPUT_ON_DEMAND_TEST_ONLY");
    int r = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(c); i++)
        if (!only_one || !strcmp(only_one, c[i].name)) r |= run(c[i].name, c[i].fn);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
