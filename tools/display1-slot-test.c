/* display1-slot-test - L118 U6b-1 DISP-SLOT-EXPORT-01: each guest display slot's frames on its own org.qemu.Display1
 * peer-to-peer socket.
 *
 * Production code under test: qdev-host.c compiled in (main renamed): display_init, adopt_plugin_ops, disp_initial,
 * slots_initial, setup_display1 (the p2p servers and their Display1 objects), the host services host_ops.frame_ready
 * and host_ops.frame_ready_port and the main loop's wake_cb.  In front of it a qdp v5 plugin double serves three ports
 * (port 0 and slots 1, 2) from three memfds of two buffers each.  The Display1 client is a forked process speaking
 * GDBus with the generated org.qemu.Display1 code (dbus/dbus-display1.c): it connects to the sockets, reads the VM and
 * Console objects, registers a Listener with Listener.Unix.Map and reports every call it receives (ScanoutMap with the
 * first pixel read through the memfd it was handed, UpdateMap with the pixel at the rectangle's corner).
 *
 * Contract (the oracle; not derived from qdev-host.c):
 *  - qdp.h v5 (this unit's ABI): get_scanout_port(port) is false for a port that is not an exported slot; true with
 *    enabled false while the slot shows nothing; frame_ready_port(port) announces a new frame in that slot; the host
 *    asks every port 1..QDP_DISPLAY_PORTS_MAX-1 once after setup and exports one Display1 server per slot it learns
 *    (--display-slot-p2p DIR: DIR/display<k>.sock); port 0 stays frame_ready() / get_scanout() / --display-p2p.
 *  - org.qemu.Display1 (dbus/qdev-display1.xml): VM.ConsoleIDs, Console Head / Width /
 *    Height / Interfaces / RegisterListener / SetUIInfo, Listener Scanout / Update / Disable, Listener.Unix.Map
 *    ScanoutMap(fd, offset, width, height, stride, format) / UpdateMap(x, y, width, height).  QEMU's console answers
 *    SetUIInfo it cannot serve with org.qemu.Display1.Error.Unsupported "SetUIInfo is not supported"
 *    (ui/dbus-console.c, ui-info-reply.h).
 *  - unit brief U6b-1: a slot export is one Console (head 0) whose scanout is that slot's (ScanoutMap of its memfd +
 *    UpdateMap; Disable while the slot has no frame); slots export no input interface; --display-p2p unchanged.
 *
 *  DS-01 --display-slot-p2p DIR, slots 1 and 2: DIR/display1.sock and DIR/display2.sock exist, display0.sock and
 *        display3.sock do not; get_scanout_port was asked once for each port 1..15, never for 0
 *  DS-02 display1.sock: VM.ConsoleIDs [0]; Console_0 Head 0, Width x Height of slot 1, no Keyboard / Mouse interface;
 *        port 0's console keeps Keyboard and Mouse
 *  DS-03 a listener on display1.sock: ScanoutMap of slot 1's memfd at slot 1's front (slot 1's bytes, not port 0's),
 *        slot 1's geometry, then UpdateMap of the whole scanout
 *  DS-04 frame_ready_port(1) with a damage rectangle: display1's listener gets the new buffer (ScanoutMap at its
 *        offset, the new bytes) and an UpdateMap covering the rectangle; display2's and port 0's listeners get nothing
 *  DS-05 frame_ready_port(2): only display2's listener, slot 2's bytes and geometry
 *  DS-06 frame_ready (port 0): only port 0's listener (its path unchanged); no slot listener
 *  DS-07 slot 2 shows nothing at start-up: its listener's first call is Disable, Console Width x Height 0 x 0
 *  DS-08 slot 1 without a frame (enabled false) + frame_ready_port(1): Disable on display1 and Console 0 x 0; enabled
 *        again: ScanoutMap again
 *  DS-09 frame_ready_port(0) and frame_ready_port(3) (nothing exported there): no listener gets anything, no
 *        get_scanout() / get_scanout_port() call follows
 *  DS-10 SetUIInfo on a slot console: org.qemu.Display1.Error.Unsupported, the plugin's ui_info not called; port 0's
 *        SetUIInfo still reaches ui_info
 *  DS-11 without --display-slot-p2p: no slot socket, get_scanout_port never called; frame_ready_port dropped
 *  DS-12 a plugin without get_scanout_port (ABI 4): no slot socket; port 0's listener served as before
 *
 * L152 DISP-SLOT-CURSOR-01 (each slot's cursor plane, qdp v6).  Oracle (not derived from qdev-host.c): the reference
 * (apple-virgl analysis/20261219-L152-HDMI-TV-CURSOR-PRESENT-FIX-CANDIDATE.md section 2; QEMU hw/display/apple-gfx.m):
 * a display port's cursor glyph, visibility and pointer are that port's and presented on that port's output,
 * independent of its frames (cursorMoveHandler / cursorShowHandler -> update_cursor -> dpy_mouse_set alone; a glyph ->
 * dpy_cursor_define + dpy_mouse_set); org.qemu.Display1 Listener CursorDefine(width, height, hot_x, hot_y, data) and
 * MouseSet(x, y, on) carry them (QEMU ui/dbus-listener.c); qdp.h v6: get_cursor_port(port) / cursor_changed_port(port)
 * are a slot's get_cursor() / cursor_changed() (qdp_cursor x, y = the pointer minus the hotspot; a new serial with no
 * pixels: no image, nothing presented), port 0 stays get_cursor() / cursor_changed(); the host reads no v6 member of
 * an older plugin (it touches only the fields of the plugin's version).
 *  DS-C1 cursor_changed_port(1), a v6 plugin double's slot 1 cursor (4x3, hot 1,2, top-left 10,20): display1's listener
 *        gets CursorDefine(4, 3, 1, 2, the image) and MouseSet(11, 22, 1); port 0's and display2's listeners nothing;
 *        get_cursor_port(1) asked once, no get_scanout_port and no get_cursor (port 0) call
 *  DS-C2 a move (same serial): MouseSet only, no CursorDefine
 *  DS-C3 a later listener on display1.sock gets the slot's current cursor (CursorDefine + MouseSet) at registration
 *  DS-C4 a new serial without pixels: no CursorDefine, MouseSet on 0 (nothing presented); a new image: both again
 *  DS-C5 cursor_changed_port(0 / 3 / 16 / UINT32_MAX): no listener gets anything, no get_cursor_port; port 0's
 *        cursor_changed: port 0's listener only (its path unchanged), no slot listener
 *  DS-C6 five cursor_changed_port(1) before the main loop runs: one get_cursor_port(1) (a batch per port)
 *  QC-01 mixed versions: a qdp v5 plugin double whose qdp_device_ops ends at get_scanout_port, the next page
 *        unmapped (PROT_NONE): the host adopts and serves it (reading any v6 member would fault): its slots exported,
 *        its frames delivered, no cursor sent to a slot listener; cursor_changed_port(1) for it reads nothing
 *  QC-02 this host's services: qdp_host_ops covers frame_ready_port (a v5 plugin's check) and cursor_changed_port
 * Boundary doubles: the plugin and the Display1 client; no device, guest, QEMU, GPU or monitor: not E2E evidence.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdbool.h>
#include <sys/socket.h>
/* L124 D-U6B-ORPHAN-TERMINAL SC-14: a kernel without SO_PEERPIDFD (before Linux 6.5: getsockopt ENOPROTOOPT).  R4
 * SC-15: SO_PEERCRED of this one socket refused (the control connection a lease is granted over; -1: none) */
static bool d1s_no_peerpidfd;
static int d1s_peercred_fail_fd = -1;
static int d1s_getsockopt(int fd, int level, int name, void *val, socklen_t *len);
#define getsockopt d1s_getsockopt
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#undef getsockopt
static int d1s_getsockopt(int fd, int level, int name, void *val, socklen_t *len)
{
    if (d1s_no_peerpidfd && level == SOL_SOCKET && name == SO_PEERPIDFD) { errno = ENOPROTOOPT; return -1; }
    if (fd == d1s_peercred_fail_fd && level == SOL_SOCKET && name == SO_PEERCRED) { errno = ENOTCONN; return -1; }
    return getsockopt(fd, level, name, val, len);
}
#include <sys/stat.h>
#include <sys/wait.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>

static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
    fflush(stdout);
    checks++;
    failures += !ok;
}

/* ------------------------------------------------------------------ the qdp v5 plugin double */
#define PSLOT 16384u                       /* bytes per buffer (page aligned, >= every geometry here * 4) */
#define FMT   0x20020888u
/* nbuf: the buffers it rotates through (2; R4 SC-01 uses 3, so a held buffer is not the next one written).
 * R5 r2: the matched plugin's QDP_F_SCANOUT_RETAIN2 rule instead (plugins/uniq-vgpu/uniq-vgpu.c pvg_slot_back and
 * pvg_get_scanout_port, PVG_SLOT_BUFFERS 4): the next frame goes into the lowest buffer that is neither the front nor
 * one of the last two distinct buffers get_scanout_port returned (held, prev) */
typedef struct {
    int fd; uint32_t w, h; int front, nbuf; bool enabled; uint32_t value; uint64_t seq;
    bool r2; int held, prev;
} pport_t;
static pport_t pp[3];
static void p_r2(pport_t *p) { p->r2 = true; p->nbuf = 4; p->held = p->prev = -1; }
static unsigned asked[QDP_DISPLAY_PORTS_MAX + 4], get0_calls, ui_info_calls;

static void p_fill(pport_t *p, int buf, uint32_t v)
{
    uint32_t px[PSLOT / 4];
    for (size_t i = 0; i < PSLOT / 4; i++) px[i] = v;
    if (pwrite(p->fd, px, PSLOT, (off_t)buf * PSLOT) != (ssize_t)PSLOT) { perror("pwrite"); exit(2); }
    p->value = v;
}
static bool p_out(const pport_t *p, qdp_scanout *out)
{
    if (!p->enabled) { *out = (qdp_scanout){ .enabled = false, .fd = p->fd }; return true; }
    *out = (qdp_scanout){ .enabled = true, .fd = p->fd, .offset = (uint32_t)p->front * PSLOT, .width = p->w,
                          .height = p->h, .stride = p->w * 4, .pixman_format = FMT };
    return true;
}
static bool d_get_scanout(void *c, qdp_scanout *out)
{
    (void)c;
    get0_calls++;
    pport_t *p = &pp[0];               /* D-PORT0-SYNC-SCANOUTMAP: port 0 with the RETAIN2 rule too (p_r2) */
    if (p->r2 && p->enabled && p->front != p->held) { p->prev = p->held; p->held = p->front; }
    return p_out(p, out);
}
static bool d_get_scanout_port(void *c, uint32_t port, qdp_scanout *out)
{
    (void)c;
    if (port < G_N_ELEMENTS(asked)) asked[port]++;
    memset(out, 0, sizeof(*out));
    if (port == 0 || port >= 3) return false;
    pport_t *p = &pp[port];
    if (p->r2 && p->enabled && p->front != p->held) { p->prev = p->held; p->held = p->front; }
    return p_out(p, out);
}
static int d_ui_info(void *c, const qdp_ui_info *i) { (void)c; (void)i; ui_info_calls++; return 0; }
/* L152: the double's cursor planes, [0] port 0's (get_cursor), [1], [2] the slots' (qdp v6 get_cursor_port) */
typedef struct { bool visible; int32_t x, y; uint32_t hot_x, hot_y, w, h; uint64_t serial; uint32_t px[16]; bool img; } pcur_t;
static pcur_t pc[3];
static unsigned cur_asked[QDP_DISPLAY_PORTS_MAX + 4], cur0_calls;
static void pc_out(const pcur_t *c, qdp_cursor *out)
{
    *out = (qdp_cursor){ .visible = c->visible, .x = c->x, .y = c->y, .hot_x = c->hot_x, .hot_y = c->hot_y,
                         .width = c->img ? c->w : 0, .height = c->img ? c->h : 0, .pixels = c->img ? c->px : NULL,
                         .serial = c->serial };
}
static bool d_get_cursor(void *c, qdp_cursor *out) { (void)c; cur0_calls++; pc_out(&pc[0], out); return true; }
static G_GNUC_UNUSED bool d_get_cursor_port(void *c, uint32_t port, qdp_cursor *out)
{
    (void)c;
    if (port < G_N_ELEMENTS(cur_asked)) cur_asked[port]++;
    memset(out, 0, sizeof(*out));
    if (port == 0 || port >= 3) return false;
    pc_out(&pc[port], out);
    return true;
}
static const qdp_device_ops dplugin = {
    .abi_version = 5, .name = "slot-double", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_scanout_port = d_get_scanout_port,
};
/* L152: a qdp v6 plugin double (cursor planes: get_cursor and get_cursor_port); built with a v5 header it is a v5 one */
static const qdp_device_ops dplugin6 = {
#if QDP_ABI_VERSION >= 6
    .abi_version = 6, .get_cursor_port = d_get_cursor_port,
#else
    .abi_version = 5,
#endif
    .name = "slot-double-v6", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_scanout_port = d_get_scanout_port,
    .get_cursor = d_get_cursor,
};
static const qdp_device_ops dplugin_v4 = {
    .abi_version = 4, .name = "slot-double-v4", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info,
};

static void pump(int ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_usleep(2000);
    }
}

/* the plugin presents a new frame on `port` (the next of its two buffers) and announces it through the host service */
static void produce(uint32_t port, uint32_t v, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    pport_t *p = &pp[port];
    int buf = (p->front + 1) % p->nbuf;
    if (p->r2) for (buf = 0; buf == p->front || buf == p->held || buf == p->prev; buf++) {}
    p_fill(p, buf, v);
    p->front = buf;
    qdp_frame_info f = { .seq = ++p->seq, .x = x, .y = y, .w = w, .h = h };
    if (port == 0) host_ops.frame_ready(host_ops.host, &f);
    else if (host_ops.size >= offsetof(qdp_host_ops, frame_ready_port) + sizeof(void *) && host_ops.frame_ready_port)
        host_ops.frame_ready_port(host_ops.host, port, &f);
    pump(60);
}

/* L152: the plugin announces a slot's cursor change through the host service (qdp v6), port 0's with cursor_changed */
static void cursor_announce(uint32_t port, bool run)
{
#if QDP_ABI_VERSION >= 6
    if (port != 0 && QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(&host_ops)) host_ops.cursor_changed_port(host_ops.host, port);
#endif
    if (port == 0) host_ops.cursor_changed(host_ops.host);
    if (run) pump(60);
}
static void pc_set(uint32_t port, uint32_t w, uint32_t h, uint32_t hx, uint32_t hy, int32_t x, int32_t y, uint32_t v)
{
    pcur_t *c = &pc[port];
    c->w = w; c->h = h; c->hot_x = hx; c->hot_y = hy; c->x = x; c->y = y; c->visible = true; c->img = true;
    for (uint32_t i = 0; i < w * h && i < G_N_ELEMENTS(c->px); i++) c->px[i] = v + i;
    c->serial++;
}

/* ------------------------------------------------------------------ the Display1 client (child process) */
typedef struct {
    char label[16];
    GDBusConnection *c, *lc;
    QemuDBusDisplay1Console *con;
    uint8_t *base; size_t len; uint32_t delta, stride;
    /* R5: a latched ScanoutMap's buffer, shown only when it is answered (until then it still shows the old one) */
    uint8_t *pbase; size_t plen; uint32_t pdelta, pstride;
    /* R4 (SC-01..SC-05): custody: the listener names org.uniqvgpu.SlotCustody1 in its Interfaces and releases a
     * scanout only with FetchReady(generation), generation = the ScanoutMap + Disable calls it received; latch: its
     * ScanoutMap replies are held (a slow receiver or a DRM call in its handler); fail: ScanoutMap answered with an
     * error; stall_fd: a RegisterListener whose peer never speaks */
    bool custody, latch, fail;
    GPtrArray *held;
    uint32_t gen;
    int stall_fd;
} cli_t;
static cli_t cl[8];
static int ncl, cctl;
static GString *events, *cin;

static void ev(const cli_t *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void ev(const cli_t *c, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_string_append_printf(events, "%s ", c->label);
    g_string_append_vprintf(events, fmt, ap);
    g_string_append_c(events, '\n');
    va_end(ap);
}
static uint32_t px_at(const cli_t *c, int x, int y)
{
    if (!c->base) return 0xdeadbeef;
    return *(const uint32_t *)(c->base + c->delta + (size_t)y * c->stride + (size_t)x * 4);
}
static void on_call(GDBusConnection *conn, const gchar *sender, const gchar *path, const gchar *iface,
                    const gchar *method, GVariant *p, GDBusMethodInvocation *inv, gpointer data)
{
    cli_t *c = data;
    if (!strcmp(method, "ScanoutMap") || !strcmp(method, "Disable")) c->gen++;
    if (!strcmp(method, "ScanoutMap")) {
        gint32 h; guint32 off, w, hh, stride, fmt;
        g_variant_get(p, "(huuuuu)", &h, &off, &w, &hh, &stride, &fmt);
        GUnixFDList *fl = g_dbus_message_get_unix_fd_list(g_dbus_method_invocation_get_message(inv));
        int fd = fl ? g_unix_fd_list_get(fl, h, NULL) : -1;
        uint8_t *nb = NULL; size_t nlen = 0; uint32_t nd = 0;
        if (fd >= 0) {
            size_t al = off & ~(size_t)(sysconf(_SC_PAGESIZE) - 1);
            nlen = (off - al) + (size_t)stride * hh;
            void *m = mmap(NULL, nlen, PROT_READ, MAP_SHARED, fd, (off_t)al);
            if (m != MAP_FAILED) { nb = m; nd = off - al; }
            close(fd);
        }
        ev(c, "ScanoutMap off=%u w=%u h=%u stride=%u fmt=0x%x px=%08x", off, w, hh, stride, fmt,
           nb ? *(const uint32_t *)(nb + nd) : 0xdeadbeef);
        if (c->latch && !c->fail) {    /* R5: shown when answered ("latch LABEL off") */
            if (c->pbase) munmap(c->pbase, c->plen);
            c->pbase = nb; c->plen = nlen; c->pdelta = nd; c->pstride = stride;
        } else {
            if (c->base) munmap(c->base, c->len);
            c->base = nb; c->len = nlen; c->delta = nd; c->stride = stride;
        }
    } else if (!strcmp(method, "UpdateMap")) {
        gint32 x, y, w, hh;
        g_variant_get(p, "(iiii)", &x, &y, &w, &hh);
        ev(c, "UpdateMap x=%d y=%d w=%d h=%d px=%08x", x, y, w, hh, px_at(c, x, y));
    } else if (!strcmp(method, "Scanout")) {
        guint32 w, hh, stride, fmt;
        g_autoptr(GVariant) d = NULL;
        g_variant_get(p, "(uuuu@ay)", &w, &hh, &stride, &fmt, &d);
        gsize n = 0;
        const uint8_t *b = g_variant_get_fixed_array(d, &n, 1);
        ev(c, "Scanout w=%u h=%u stride=%u fmt=0x%x px=%08x", w, hh, stride, fmt, n >= 4 ? *(const uint32_t *)b : 0);
    } else if (!strcmp(method, "Update")) {
        gint32 x, y, w, hh; guint32 stride, fmt;
        g_autoptr(GVariant) d = NULL;
        g_variant_get(p, "(iiiiuu@ay)", &x, &y, &w, &hh, &stride, &fmt, &d);
        gsize n = 0;
        const uint8_t *b = g_variant_get_fixed_array(d, &n, 1);
        ev(c, "Update x=%d y=%d w=%d h=%d px=%08x", x, y, w, hh, n >= 4 ? *(const uint32_t *)b : 0);
    } else if (!strcmp(method, "CursorDefine")) {     /* L152 */
        gint32 w, hh, hx, hy;
        g_autoptr(GVariant) d = NULL;
        g_variant_get(p, "(iiii@ay)", &w, &hh, &hx, &hy, &d);
        gsize n = 0;
        const uint8_t *b = g_variant_get_fixed_array(d, &n, 1);
        ev(c, "CursorDefine w=%d h=%d hx=%d hy=%d n=%zu px=%08x", w, hh, hx, hy, (size_t)n,
           n >= 4 ? *(const uint32_t *)b : 0);
    } else if (!strcmp(method, "MouseSet")) {
        gint32 x, y, on;
        g_variant_get(p, "(iii)", &x, &y, &on);
        ev(c, "MouseSet x=%d y=%d on=%d", x, y, on);
    } else {
        ev(c, "%s", method);
    }
    if (!strcmp(method, "ScanoutMap") && c->fail) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", "refused by the test");
        return;
    }
    /* answered by "latch LABEL off"; R5: a Disable too (the other re-pointing call) */
    if ((!strcmp(method, "ScanoutMap") || !strcmp(method, "Disable")) && c->latch) {
        g_ptr_array_add(c->held, inv);
        return;
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}
static GVariant *on_get(GDBusConnection *conn, const gchar *sender, const gchar *path, const gchar *iface,
                        const gchar *prop, GError **err, gpointer data)
{
    static const char *const map_iface[] = { "org.qemu.Display1.Listener.Unix.Map", NULL };
    static const char *const custody_iface[] = { "org.qemu.Display1.Listener.Unix.Map", "org.uniqvgpu.SlotCustody1",
                                                 NULL };
    const cli_t *c = data;
    if (!strcmp(prop, "Interfaces")) return g_variant_new_strv(c->custody ? custody_iface : map_iface, -1);
    return NULL;
}
static const GDBusInterfaceVTable listener_vt = { on_call, on_get, NULL };

static void cli_reply(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void cli_reply(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *s = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *line = g_strdup_printf("%s\n", s);
    if (write(cctl, line, strlen(line)) < 0) _exit(3);
}
static cli_t *cli_find(const char *label)
{
    for (int i = 0; i < ncl; i++) if (!strcmp(cl[i].label, label)) return &cl[i];
    return NULL;
}
static void cli_props(cli_t *c, const char *verb)
{
    g_autoptr(GError) err = NULL;
    QemuDBusDisplay1Console *con = qemu_dbus_display1_console_proxy_new_sync(c->c, G_DBUS_PROXY_FLAGS_NONE,
        NULL, DISPLAY1_ROOT "/Console_0", NULL, &err);
    if (!con) { cli_reply("%s %s err %s", verb, c->label, err->message); return; }
    const gchar *const *ifs = qemu_dbus_display1_console_get_interfaces(con);
    g_autofree char *ifj = ifs ? g_strjoinv(",", (gchar **)ifs) : g_strdup("");
    cli_reply("%s %s head=%u w=%u h=%u ifaces=[%s]", verb, c->label, qemu_dbus_display1_console_get_head(con),
              qemu_dbus_display1_console_get_width(con), qemu_dbus_display1_console_get_height(con), ifj);
    g_object_unref(con);
}
static void cli_connect(const char *label, const char *addr, bool custody, bool stall, bool latch)
{
    g_autoptr(GError) err = NULL;
    if (ncl >= (int)G_N_ELEMENTS(cl)) { cli_reply("connect %s err too many clients", label); return; }
    cli_t *c = &cl[ncl];
    snprintf(c->label, sizeof(c->label), "%s", label);
    c->custody = custody;
    c->latch = latch;                  /* D-PORT0-SYNC-SCANOUTMAP: its first ScanoutMap held too ("latch L off") */
    c->held = g_ptr_array_new();
    c->stall_fd = -1;
    c->c = g_dbus_connection_new_for_address_sync(addr, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, NULL, NULL, &err);
    if (!c->c) { cli_reply("connect %s err %s", label, err->message); return; }
    ncl++;
    QemuDBusDisplay1VM *vm = qemu_dbus_display1_vm_proxy_new_sync(c->c, G_DBUS_PROXY_FLAGS_NONE, NULL,
        DISPLAY1_ROOT "/VM", NULL, &err);   /* kept for the process's life (a test client) */
    if (!vm) { cli_reply("connect %s err vm %s", label, err->message); return; }
    GVariant *ids = qemu_dbus_display1_vm_get_console_ids(vm);
    g_autofree char *idss = ids ? g_variant_print(ids, FALSE) : g_strdup("none");
    c->con = qemu_dbus_display1_console_proxy_new_sync(c->c, G_DBUS_PROXY_FLAGS_NONE, NULL, DISPLAY1_ROOT "/Console_0",
                                                       NULL, &err);
    if (!c->con) { cli_reply("connect %s err console %s", label, err->message); return; }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) _exit(3);
    g_autoptr(GUnixFDList) fds = g_unix_fd_list_new_from_array(&sv[1], 1);
    if (!qemu_dbus_display1_console_call_register_listener_sync(c->con, g_variant_new_handle(0), G_DBUS_CALL_FLAGS_NONE,
                                                                5000, fds, NULL, NULL, &err)) {
        cli_reply("connect %s err register %s", label, err->message);
        return;
    }
    if (stall) {                       /* SC-05: the peer end stays silent (no D-Bus authentication, no reply) */
        c->stall_fd = sv[0];
        cli_reply("connect %s stalled", label);
        return;
    }
    g_autoptr(GSocket) sock = g_socket_new_from_fd(sv[0], &err);
    g_autoptr(GSocketConnection) sc = g_socket_connection_factory_create_connection(sock);
    c->lc = g_dbus_connection_new_sync(G_IO_STREAM(sc), NULL, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                                       G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING, NULL, NULL, &err);
    if (!c->lc) { cli_reply("connect %s err listener %s", label, err->message); return; }
    g_dbus_connection_register_object(c->lc, DISPLAY1_ROOT "/Listener", qemu_dbus_display1_listener_interface_info(),
                                      &listener_vt, c, NULL, NULL);
    g_dbus_connection_register_object(c->lc, DISPLAY1_ROOT "/Listener",
                                      qemu_dbus_display1_listener_unix_map_interface_info(), &listener_vt, c, NULL, NULL);
    g_dbus_connection_start_message_processing(c->lc);
    const gchar *const *ifs = qemu_dbus_display1_console_get_interfaces(c->con);
    g_autofree char *ifj = ifs ? g_strjoinv(",", (gchar **)ifs) : g_strdup("");
    cli_reply("connect %s ids=%s head=%u w=%u h=%u ifaces=[%s]", label, idss, qemu_dbus_display1_console_get_head(c->con),
              qemu_dbus_display1_console_get_width(c->con), qemu_dbus_display1_console_get_height(c->con), ifj);
}
static void cli_command(char *line)
{
    char *argv[6] = { 0 };
    int n = 0;
    for (char *t = strtok(line, " "); t && n < 6; t = strtok(NULL, " ")) argv[n++] = t;
    if ((n == 3 || n == 4) && !strcmp(argv[0], "connect")) {
        cli_connect(argv[1], argv[2], n == 4 && !strcmp(argv[3], "custody"), n == 4 && !strcmp(argv[3], "stall"),
                    n == 4 && !strcmp(argv[3], "latch"));
    } else if (n == 3 && (!strcmp(argv[0], "latch") || !strcmp(argv[0], "fail")) && cli_find(argv[1])) {
        cli_t *c = cli_find(argv[1]);
        bool on = !strcmp(argv[2], "on");
        unsigned released = 0;
        if (!strcmp(argv[0], "fail")) c->fail = on;
        else {
            c->latch = on;
            if (!on && c->pbase) {     /* R5: the latched ScanoutMap's buffer shown now, before its reply */
                if (c->base) munmap(c->base, c->len);
                c->base = c->pbase; c->len = c->plen; c->delta = c->pdelta; c->stride = c->pstride;
                c->pbase = NULL;
            }
            for (; !on && c->held->len; released++) {
                g_dbus_method_invocation_return_value(g_ptr_array_index(c->held, 0), NULL);
                g_ptr_array_remove_index(c->held, 0);
            }
        }
        cli_reply("%s %s %s released=%u", argv[0], argv[1], argv[2], released);
    } else if ((n == 2 || n == 3) && !strcmp(argv[0], "fetchready") && cli_find(argv[1])) {
        /* the receiver's release terminal: FetchReady(generation) on its listener connection */
        cli_t *c = cli_find(argv[1]);
        uint32_t g = n == 3 ? (uint32_t)strtoul(argv[2], NULL, 0) : c->gen;
        g_autoptr(GError) err = NULL;
        bool ok = c->lc && g_dbus_connection_emit_signal(c->lc, NULL, DISPLAY1_ROOT "/Listener",
                                                         "org.uniqvgpu.SlotCustody1", "FetchReady",
                                                         g_variant_new("(u)", g), &err);
        cli_reply("fetchready %s g=%u %s", argv[1], g, ok ? "sent" : "err");
    } else if ((n == 2 || n == 3) && !strcmp(argv[0], "off") && cli_find(argv[1])) {
        /* R5: the receiver's acknowledged off: SlotCustody1.Off(generation), nothing it was sent is scanned any more */
        cli_t *c = cli_find(argv[1]);
        uint32_t g = n == 3 ? (uint32_t)strtoul(argv[2], NULL, 0) : c->gen;
        g_autoptr(GError) err = NULL;
        bool ok = c->lc && g_dbus_connection_emit_signal(c->lc, NULL, DISPLAY1_ROOT "/Listener",
                                                         "org.uniqvgpu.SlotCustody1", "Off", g_variant_new("(u)", g),
                                                         &err);
        cli_reply("off %s g=%u %s", argv[1], g, ok ? "sent" : "err");
    } else if (n == 2 && !strcmp(argv[0], "probe") && cli_find(argv[1])) {
        /* R5: what the listener's mapping (kept after its connection closed: a scanout still live) reads now */
        cli_reply("probe %s px=%08x", argv[1], px_at(cli_find(argv[1]), 0, 0));
    } else if (n == 2 && !strcmp(argv[0], "gen") && cli_find(argv[1])) {
        cli_reply("gen %s %u", argv[1], cli_find(argv[1])->gen);
    } else if (n == 2 && !strcmp(argv[0], "close") && cli_find(argv[1])) {
        cli_t *c = cli_find(argv[1]);    /* the listener's end closed: its peer sees the connection gone */
        if (c->lc) g_dbus_connection_close_sync(c->lc, NULL, NULL);
        cli_reply("close %s ok", argv[1]);
    } else if (n == 2 && !strcmp(argv[0], "props") && cli_find(argv[1])) {
        cli_props(cli_find(argv[1]), "props");
    } else if (n == 4 && !strcmp(argv[0], "uiinfo") && cli_find(argv[1])) {
        g_autoptr(GError) err = NULL;
        if (qemu_dbus_display1_console_call_set_uiinfo_sync(cli_find(argv[1])->con, 0, 0, 0, 0, atoi(argv[2]),
                                                           atoi(argv[3]), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err)) {
            cli_reply("uiinfo %s ok", argv[1]);
        } else {
            g_autofree char *name = g_dbus_error_get_remote_error(err);
            g_dbus_error_strip_remote_error(err);
            cli_reply("uiinfo %s err %s %s", argv[1], name ? name : "?", err->message);
        }
    } else if (n == 1 && !strcmp(argv[0], "dump")) {
        /* let the calls already sent reach us before the report */
        gint64 end = g_get_monotonic_time() + 150 * 1000;
        while (g_get_monotonic_time() < end) {
            while (g_main_context_iteration(g_main_context_get_thread_default(), FALSE)) {}
            g_usleep(2000);
        }
        cli_reply("%send", events->str);
        g_string_truncate(events, 0);
    } else if (n == 1 && !strcmp(argv[0], "quit")) {
        _exit(0);
    } else {
        cli_reply("err usage");
    }
}
static gboolean cli_in(gint fd, GIOCondition cond, gpointer data)
{
    char buf[512];
    ssize_t r = read(fd, buf, sizeof(buf));
    if (r <= 0) _exit(0);
    g_string_append_len(cin, buf, r);
    char *nl;
    while ((nl = memchr(cin->str, '\n', cin->len))) {
        g_autofree char *line = g_strndup(cin->str, nl - cin->str);
        g_string_erase(cin, 0, nl - cin->str + 1);
        cli_command(line);
    }
    return G_SOURCE_CONTINUE;
}
static G_GNUC_NORETURN void client_main(int fd)
{
    cctl = fd;
    events = g_string_new(NULL);
    cin = g_string_new(NULL);
    /* R4: a context of its own.  The forked copy of the host's default context still holds the host's sources (its
     * wake eventfd, the guest's vfio-user socket): run here, they would consume the host's wakes and messages */
    GMainContext *ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);
    GMainLoop *loop = g_main_loop_new(ctx, FALSE);
    GSource *in = g_unix_fd_source_new(fd, G_IO_IN | G_IO_HUP);
    g_source_set_callback(in, G_SOURCE_FUNC(cli_in), NULL, NULL);
    g_source_attach(in, ctx);
    g_main_loop_run(loop);
    _exit(0);
}

/* ------------------------------------------------------------------ the parent's side of the client channel */
static int pctl = -1;
static pid_t client_pid;
static GString *pin;
static void client_start(void)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { perror("socketpair"); exit(2); }
    client_pid = fork();
    if (client_pid < 0) { perror("fork"); exit(2); }
    if (client_pid == 0) { close(sv[0]); client_main(sv[1]); }
    close(sv[1]);
    pctl = sv[0];
    pin = g_string_new(NULL);
}
static void client_stop(void)
{
    if (pctl >= 0 && write(pctl, "quit\n", 5) < 0) {}
    if (client_pid > 0) waitpid(client_pid, NULL, 0);
    close(pctl); pctl = -1; client_pid = 0;
}
/* send a command; run this process's main loop (the Display1 server under test) until the reply ends with `until` */
static char *ask(const char *until, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static char *ask(const char *until, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    g_autofree char *cmd = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *line = g_strdup_printf("%s\n", cmd);
    if (write(pctl, line, strlen(line)) < 0) { perror("write"); exit(2); }
    g_string_truncate(pin, 0);
    gint64 end = g_get_monotonic_time() + 8 * G_USEC_PER_SEC;
    while (g_get_monotonic_time() < end) {
        while (g_main_context_iteration(NULL, FALSE)) {}
        struct pollfd pfd = { .fd = pctl, .events = POLLIN };
        if (poll(&pfd, 1, 2) > 0) {
            char buf[4096];
            ssize_t r = read(pctl, buf, sizeof(buf));
            if (r <= 0) break;
            g_string_append_len(pin, buf, r);
            const char *u = strstr(pin->str, until);
            if (u && strchr(u, '\n')) return g_strdup(pin->str);
        }
    }
    return g_strdup_printf("TIMEOUT(%s) %s", cmd, pin->str);
}
/* the lines of `dump` for one label, newline separated, without the label */
static char *only(const char *dump, const char *label)
{
    GString *o = g_string_new(NULL);
    g_auto(GStrv) lines = g_strsplit(dump, "\n", -1);
    size_t ll = strlen(label);
    for (int i = 0; lines[i]; i++)
        if (!strncmp(lines[i], label, ll) && lines[i][ll] == ' ') g_string_append_printf(o, "%s\n", lines[i] + ll + 1);
    return g_string_free(o, FALSE);
}
static bool has(const char *s, const char *needle) { return s && strstr(s, needle); }
static void info(const char *what, const char *s) { printf("INFO %s: %s\n", what, s && *s ? s : "(nothing)"); }

/* ------------------------------------------------------------------ scenarios (each in its own process) */
static char dir[256];
static void plugin_init(void)
{
    static const uint32_t W[3] = { 32, 40, 16 }, H[3] = { 24, 20, 12 }, V[3] = { 0x00a00000, 0x0000b100, 0x000000c2 };
    for (int k = 0; k < 3; k++) {
        pp[k].fd = memfd_create("display1-slot-test", MFD_CLOEXEC);
        if (pp[k].fd < 0 || ftruncate(pp[k].fd, 4 * PSLOT) < 0) { perror("memfd"); exit(2); }
        pp[k].w = W[k]; pp[k].h = H[k]; pp[k].front = 0; pp[k].nbuf = 2; pp[k].enabled = true; pp[k].seq = 0;
        pp[k].r2 = false; pp[k].held = pp[k].prev = -1;
        p_fill(&pp[k], 0, V[k]);
    }
    pp[2].enabled = false;                      /* DS-07: slot 2 shows nothing at start-up */
    memset(asked, 0, sizeof(asked));
    get0_calls = ui_info_calls = 0;
}
static void host_start(const qdp_device_ops *o, bool slots)
{
    static char p0[300];
    snprintf(p0, sizeof(p0), "%s/port0.sock", dir);
    opt.display_p2p = p0;
    opt.display_slot_p2p = slots ? dir : NULL;
    opt.vm_name = "display1-slot-test";
    display_init();
    adopt_plugin_ops(o);
    priv = NULL;
    disp_initial();
    slots_initial();
    setup_display1();
}
static bool exists(const char *name)
{
    char p[400];
    struct stat st;
    snprintf(p, sizeof(p), "%s/%s", dir, name);
    return stat(p, &st) == 0;
}

static int scenario_slots(void)
{
    plugin_init();
    host_start(&dplugin, true);
    /* DS-01 */
    bool asked_all = asked[0] == 0;
    for (int k = 1; k < QDP_DISPLAY_PORTS_MAX; k++) asked_all = asked_all && asked[k] == 1;
    check(exists("display1.sock") && exists("display2.sock") && !exists("display0.sock") && !exists("display3.sock"),
          "DS-01 DIR/display1.sock and display2.sock exist, display0.sock and display3.sock do not");
    check(asked_all, "DS-01 get_scanout_port asked once for each port 1..15, never for 0 (port 1: %u, 3: %u, 15: %u, "
          "0: %u)", asked[1], asked[3], asked[15], asked[0]);

    client_start();
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    g_autofree char *c1 = ask("\n", "connect s1 unix:path=%s/display1.sock", dir);
    g_autofree char *c2 = ask("\n", "connect s2 unix:path=%s/display2.sock", dir);
    info("port 0 console", c0); info("slot 1 console", c1); info("slot 2 console", c2);
    /* DS-02 */
    check(has(c1, "ids=[0]") || has(c1, "ids=[uint32 0]"), "DS-02 display1.sock: VM.ConsoleIDs [0]");
    check(has(c1, "head=0 w=40 h=20 ifaces=[]"), "DS-02 display1.sock: Console_0 head 0, 40x20 (slot 1), no input "
          "interface");
    check(has(c0, "w=32 h=24") && has(c0, "org.qemu.Display1.Keyboard") && has(c0, "org.qemu.Display1.Mouse"),
          "DS-02 port 0's console unchanged: 32x24 with Keyboard and Mouse");
    /* DS-03, DS-07 */
    g_autofree char *d = ask("end\n", "dump");
    g_autofree char *e0 = only(d, "p0"), *e1 = only(d, "s1"), *e2 = only(d, "s2");
    info("registration p0", e0); info("registration s1", e1); info("registration s2", e2);
    check(has(e1, "ScanoutMap off=0 w=40 h=20 stride=160 fmt=0x20020888 px=0000b100\nUpdateMap x=0 y=0 w=40 h=20 "
              "px=0000b100\n") && !has(e1, "a00000"),
          "DS-03 slot 1's listener: ScanoutMap of slot 1's buffer (its bytes 0000b100, 40x20, stride 160), UpdateMap "
          "of the whole scanout");
    check(has(e0, "ScanoutMap off=0 w=32 h=24 stride=128 fmt=0x20020888 px=00a00000"),
          "DS-03 port 0's listener: its own ScanoutMap (port 0's bytes 00a00000) as before");
    check(e2 && !strncmp(e2, "Disable\n", 8) && !has(e2, "ScanoutMap"), "DS-07 slot 2 without a frame: its listener's "
          "first call is Disable, no ScanoutMap");
    check(has(c2, "head=0 w=0 h=0"), "DS-07 slot 2's Console is 0x0");

    /* DS-04 */
    produce(1, 0x0000b111, 5, 3, 10, 4);
    g_autofree char *d4 = ask("end\n", "dump");
    g_autofree char *f0 = only(d4, "p0"), *f1 = only(d4, "s1"), *f2 = only(d4, "s2");
    info("frame_ready_port(1) s1", f1);
    check(has(f1, "ScanoutMap off=16384 w=40 h=20 stride=160 fmt=0x20020888 px=0000b111") &&
          (has(f1, "UpdateMap x=5 y=3 w=10 h=4 px=0000b111") || has(f1, "UpdateMap x=0 y=0 w=40 h=20 px=0000b111")),
          "DS-04 frame_ready_port(1): slot 1's listener gets the new buffer (offset 16384, bytes 0000b111) and an "
          "UpdateMap covering the damage");
    check(!*f0 && !*f2, "DS-04 port 0's and slot 2's listeners get nothing (%s|%s)", f0, f2);

    /* DS-05 */
    pp[2].enabled = true;
    produce(2, 0x000000c3, 0, 0, 0, 0);
    g_autofree char *d5 = ask("end\n", "dump");
    g_autofree char *g0 = only(d5, "p0"), *g1 = only(d5, "s1"), *g2 = only(d5, "s2");
    info("frame_ready_port(2) s2", g2);
    check(has(g2, "ScanoutMap off=16384 w=16 h=12 stride=64 fmt=0x20020888 px=000000c3") &&
          has(g2, "UpdateMap x=0 y=0 w=16 h=12 px=000000c3"), "DS-05 frame_ready_port(2): slot 2's listener gets slot "
          "2's buffer (16x12, bytes 000000c3)");
    check(!*g0 && !*g1, "DS-05 port 0's and slot 1's listeners get nothing (%s|%s)", g0, g1);
    g_autofree char *p2 = ask("\n", "props s2");
    check(has(p2, "w=16 h=12"), "DS-05 slot 2's Console is 16x12 now (%s)", p2);

    /* DS-06 */
    unsigned slot_asks = asked[1] + asked[2];
    produce(0, 0x00a00001, 0, 0, 8, 8);
    g_autofree char *d6 = ask("end\n", "dump");
    g_autofree char *h0 = only(d6, "p0"), *h1 = only(d6, "s1"), *h2 = only(d6, "s2");
    info("frame_ready p0", h0);
    check(has(h0, "ScanoutMap off=16384 w=32 h=24") && has(h0, "UpdateMap x=0 y=0 w=8 h=8 px=00a00001"),
          "DS-06 frame_ready (port 0): port 0's listener gets its frame as before");
    check(!*h1 && !*h2 && asked[1] + asked[2] == slot_asks, "DS-06 no slot listener gets anything, no slot is fetched");

    /* DS-08 */
    pp[1].enabled = false;
    produce(1, 0x0000b112, 0, 0, 0, 0);
    g_autofree char *d8 = ask("end\n", "dump");
    g_autofree char *i1 = only(d8, "s1");
    g_autofree char *q1 = ask("\n", "props s1");
    info("slot 1 disabled", i1);
    check(has(i1, "Disable") && !has(i1, "ScanoutMap") && has(q1, "w=0 h=0"),
          "DS-08 slot 1 without a frame: Disable on display1, Console 0x0 (%s)", q1);
    pp[1].enabled = true;
    produce(1, 0x0000b113, 0, 0, 0, 0);
    g_autofree char *d8b = ask("end\n", "dump");
    g_autofree char *j1 = only(d8b, "s1");
    check(has(j1, "ScanoutMap") && has(j1, "w=40 h=20") && has(j1, "px=0000b113"), "DS-08 slot 1 enabled again: "
          "ScanoutMap of its buffer (bytes 0000b113)");

    /* DS-09 */
    unsigned a0 = get0_calls, a3 = asked[3], a1 = asked[1];
    qdp_frame_info f = { .seq = 99 };
    host_ops.frame_ready_port(host_ops.host, 0, &f);
    host_ops.frame_ready_port(host_ops.host, 3, &f);
    host_ops.frame_ready_port(host_ops.host, QDP_DISPLAY_PORTS_MAX, &f);
    pump(60);
    g_autofree char *d9 = ask("end\n", "dump");
    check(!*d9 || !strcmp(d9, "end\n"), "DS-09 frame_ready_port(0 / 3 / 16): no listener gets anything (%s)", d9);
    check(get0_calls == a0 && asked[3] == a3 && asked[1] == a1, "DS-09 no get_scanout / get_scanout_port follows "
          "(get_scanout %u -> %u, port 3 %u -> %u)", a0, get0_calls, a3, asked[3]);

    /* DS-10 */
    unsigned u0 = ui_info_calls;
    g_autofree char *u1 = ask("\n", "uiinfo s1 800 600");
    check(has(u1, "err org.qemu.Display1.Error.Unsupported") && has(u1, "SetUIInfo is not supported") &&
          ui_info_calls == u0, "DS-10 SetUIInfo on slot 1's console: Unsupported, ui_info not called (%s)", u1);
    g_autofree char *u2 = ask("\n", "uiinfo p0 800 600");
    check(has(u2, "uiinfo p0 ok") && ui_info_calls == u0 + 1, "DS-10 port 0's SetUIInfo still reaches ui_info (%s)", u2);

    client_stop();
    printf("SUMMARY slots: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* ------------------------------------------------------------------ R4: zero-copy custody and the device loop
 * Contract (U6b-1 R3 ruling 20261208T004852Z finding 3, U6b-2 R3 ruling 20261208T005440Z finding 2, the custody rule
 * agreed with L124 PANEL-BAR0-01 R2 and approved by the coordinator 2026-12-08, design
 * apple-virgl analysis/20261208-L118-U6B-R4-NONBLOCKING-CUSTODY-DESIGN.md):
 *  - nothing on the main loop that serves the guest's BAR0 waits for a slot listener: not its ScanoutMap / Scanout
 *    reply, not its connection's authentication or properties;
 *  - a listener naming org.uniqvgpu.SlotCustody1 keeps each scanout it was sent (ScanoutMap / Disable, counted per
 *    connection: its generation) until it sends FetchReady(generation) from its terminal (flip completed, output off
 *    acknowledged); until then the host fetches no new frame of that slot (the producer keeps only the last two
 *    fetched buffers, QDP_F_SCANOUT_RETAIN2), the frames stay owed and the newest is taken after the release; a reply,
 *    an error reply, a stale or a future generation releases nothing;
 *  - R5 (ruling 20261208T053729Z finding 2): its connection closing is no terminal (what it was sent outlives the
 *    socket): unless its output was acknowledged off (FetchReady of a Disable's generation, or SlotCustody1.Off of the
 *    current generation) the slot's frames stay owed;
 *  - a listener without it waits for no KMS terminal (the Display1 memfd contract); R5 (finding 1): its buffer is still
 *    its own until the reply to its next re-pointing ScanoutMap or Disable, so no frame is fetched meanwhile;
 *  - while a ScanoutMap / Scanout is in flight newer scanouts of the slot are coalesced: the newest is sent after it.
 *  SC-01 custody: the scanout held (A shown, B and C produced): no get_scanout_port(1) and nothing sent until
 *        FetchReady(1); then one fetch, the newest frame (C) to both listeners, nothing of B
 *  SC-02 a slot listener's ScanoutMap held: the guest's BAR0 reads (each within 250 ms) and a control request are
 *        served meanwhile; released: the held one completes and only the newest scanout follows
 *  SC-03 FetchReady for a stale or a future generation, an error reply: nothing fetched; R5: the listener closing its
 *        connection without an acknowledged off: still nothing fetched
 *  SC-04 a plain listener (no SlotCustody1) that answers: every frame fetched and sent at once
 *  SC-05 a RegisterListener whose peer never authenticates: BAR0 and control served; the slot's other listener too
 *  SC-06 (R5) a plain listener's re-point held, RETAIN2 producer: its old buffer keeps its bytes, nothing fetched until
 *        the reply; then the newest frame, and no wait afterwards
 *  SC-07 (R5) a plain listener's Disable held: likewise
 *  SC-08 (R5) a custody listener scanning A closes its connection, its mapping kept: nothing fetched, A unwritten
 *  SC-09 (R5) a custody listener's acknowledged off (Off), then its close: the slot's frames fetched again; the other
 *        slot's orphan does not hold this one
 *  SC-10 (R5) a custody listener's Disable acknowledged (FetchReady of its generation), then its close: likewise
 * Boundary doubles: the slot plugin double, test-v2 (port 0, BAR0), tools/vfu-test-client (the guest) and the
 * Display1 client process; no device, guest, QEMU, DRM or GPU: not E2E evidence. */
static char vfu_client[512], vfu_plugin[512];
static double now_ms(void) { return (double)g_get_monotonic_time() / 1000.0; }
/* a guest on BAR0 (tools/vfu-test-client, output into out), as L124's PANEL-BAR0-01 PH-32: after start_ms, rounds of a
 * read answered within bound_ms and a write, gap_ms apart; last, test-v2's host-rule violations (0x34) must be 0 */
static pid_t bar0_guest(const char *sock, int start_ms, int rounds, int bound_ms, int gap_ms, const char *out)
{
    char s0[16], b[16], g[16];
    snprintf(s0, sizeof(s0), "%d", start_ms); snprintf(b, sizeof(b), "%d", bound_ms); snprintf(g, sizeof(g), "%d", gap_ms);
    char **av = calloc((size_t)(16 + rounds * 10), sizeof(char *));
    int n = 0;
    av[n++] = vfu_client; av[n++] = (char *)sock; av[n++] = "sleep"; av[n++] = s0;
    for (int i = 0; i < rounds; i++) {
        av[n++] = "r32max"; av[n++] = "bar0"; av[n++] = "0x0"; av[n++] = b;
        av[n++] = "w32"; av[n++] = "bar0"; av[n++] = "0x4"; av[n++] = "0";
        av[n++] = "sleep"; av[n++] = g;
    }
    av[n++] = "expect32"; av[n++] = "bar0"; av[n++] = "0x34"; av[n++] = "0";
    av[n] = NULL;
    fflush(NULL);
    pid_t p = fork();
    if (p == 0) {
        int fd = open(out, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0640);
        if (fd < 0) _exit(3);
        dup2(fd, 1); dup2(fd, 2);
        execv(vfu_client, av);
        _exit(127);
    }
    free(av);
    return p;
}
typedef struct { int rc, reads, fails; double max_ms; } guest_t;
/* the guest's exit status (waited for while this process's main loop keeps running), reads in time, the slowest */
static guest_t bar0_result(pid_t p, const char *out)
{
    guest_t g = { -1, 0, 0, 0 };
    int st = 0;
    for (double t0 = now_ms(); now_ms() - t0 < 20000;) {
        pid_t r = waitpid(p, &st, WNOHANG);
        if (r == p) { g.rc = WIFEXITED(st) ? WEXITSTATUS(st) : 128; break; }
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_usleep(2000);
    }
    if (g.rc < 0) { kill(p, SIGKILL); waitpid(p, NULL, 0); }
    g_autofree char *text = NULL;
    if (!g_file_get_contents(out, &text, NULL, NULL)) return g;
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (int i = 0; lines[i]; i++) {
        double ms;
        const char *a = strstr(lines[i], "answered in ");
        if (a && sscanf(a, "answered in %lf ms", &ms) == 1) {
            if (ms > g.max_ms) g.max_ms = ms;
            g.reads += !strncmp(lines[i], "PASS", 4);
        }
        g.fails += !strncmp(lines[i], "FAIL", 4);
    }
    return g;
}
/* a control request ("LINE\n", one answer line) from another process after delay_ms; its time and answer by pipe */
static pid_t ctl_request(const char *path, const char *line, int delay_ms, int bound_ms, int *rfd)
{
    int pfd[2];
    if (pipe(pfd) < 0) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t c = fork();
    if (c == 0) {
        close(pfd[0]);
        usleep((useconds_t)delay_ms * 1000);
        double t0 = now_ms();
        char rep[256] = "";
        size_t got = 0;
        struct sockaddr_un a = { .sun_family = AF_UNIX };
        snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
        int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0 && connect(fd, (struct sockaddr *)&a, sizeof(a)) == 0 &&
            write(fd, line, strlen(line)) == (ssize_t)strlen(line) && write(fd, "\n", 1) == 1) {
            while (got + 1 < sizeof(rep) && now_ms() - t0 < bound_ms) {
                struct pollfd pf = { .fd = fd, .events = POLLIN };
                if (poll(&pf, 1, 20) <= 0) continue;
                if (read(fd, rep + got, 1) <= 0 || rep[got] == '\n') break;
                got++;
            }
        }
        rep[got] = 0;
        dprintf(pfd[1], "%.0f %s", got ? now_ms() - t0 : -1.0, got ? rep : "(no answer)");
        _exit(0);
    }
    close(pfd[1]);
    *rfd = pfd[0];
    return c;
}
static double ctl_result(pid_t p, int fd, char *reply, size_t n)
{
    char buf[320] = "";
    size_t got = 0;
    for (double t0 = now_ms(); now_ms() - t0 < 20000;) {     /* this process's main loop keeps running meanwhile */
        struct pollfd pf = { .fd = fd, .events = POLLIN };
        if (poll(&pf, 1, 2) > 0) {
            ssize_t r = read(fd, buf + got, sizeof(buf) - 1 - got);
            if (r <= 0) break;
            got += (size_t)r;
        }
        while (g_main_context_iteration(NULL, FALSE)) {}
    }
    buf[got] = 0;
    close(fd);
    kill(p, SIGKILL);
    waitpid(p, NULL, 0);
    double ms = -1;
    int off = 0;
    if (sscanf(buf, "%lf %n", &ms, &off) < 1) ms = -1;
    snprintf(reply, n, "%s", buf + off);
    return ms;
}
static unsigned occurrences(const char *s, const char *needle)
{
    unsigned k = 0;
    for (const char *p = s ? strstr(s, needle) : NULL; p; p = strstr(p + 1, needle)) k++;
    return k;
}

static int scenario_custody(void)
{
    alarm(60);
    plugin_init();
    pp[2].enabled = true;
    pp[1].nbuf = 3;                    /* A, B, C in three buffers: the producer never writes the held one */
    host_start(&dplugin, true);
    client_start();
    g_autofree char *cc = ask("\n", "connect s1c unix:path=%s/display1.sock custody", dir);
    g_autofree char *cp = ask("\n", "connect s1p unix:path=%s/display1.sock", dir);
    g_autofree char *c2 = ask("\n", "connect s2p unix:path=%s/display2.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    g_autofree char *e0c = only(d0, "s1c"), *e0p = only(d0, "s1p");
    info("custody listener registered", e0c);
    check(has(e0c, "ScanoutMap off=0 w=40 h=20") && has(e0p, "ScanoutMap off=0 w=40 h=20"),
          "SC-01 slot 1's custody and plain listeners got its scanout (buffer 0)");

    /* SC-01: buffer 0 (A) is the custody listener's, not released; B and C produced */
    unsigned a1 = asked[1];
    produce(1, 0x0000b301, 0, 0, 0, 0);
    produce(1, 0x0000b302, 0, 0, 0, 0);
    g_autofree char *d1 = ask("end\n", "dump");
    info("B, C produced, A held", d1);
    check(asked[1] == a1 && !has(d1, "ScanoutMap") && !has(d1, "UpdateMap"),
          "SC-01 A held by the custody listener: B and C not fetched (get_scanout_port(1) %u -> %u), nothing sent",
          a1, asked[1]);
    /* SC-03: a stale and a future generation release nothing */
    g_autofree char *f0 = ask("\n", "fetchready s1c 0");
    pump(100);
    g_autofree char *f7 = ask("\n", "fetchready s1c 7");
    pump(100);
    check(asked[1] == a1, "SC-03 FetchReady(0) (stale) and FetchReady(7) (never sent): nothing fetched (%u -> %u)",
          a1, asked[1]);
    /* SC-01: the release */
    g_autofree char *f1 = ask("\n", "fetchready s1c");
    info("FetchReady", f1);
    pump(150);
    g_autofree char *d2 = ask("end\n", "dump");
    g_autofree char *e2c = only(d2, "s1c"), *e2p = only(d2, "s1p");
    info("after FetchReady(1) s1c", e2c);
    check(has(f1, "g=1 sent") && asked[1] == a1 + 1, "SC-01 FetchReady(1): one fetch of slot 1 (%u -> %u)", a1,
          asked[1]);
    check(has(e2c, "px=0000b302") && has(e2p, "px=0000b302") && !has(d2, "px=0000b301") &&
          occurrences(e2c, "ScanoutMap") == 1, "SC-01 the newest frame (C, 0000b302) to both listeners, nothing of B");

    /* SC-03: an error reply releases nothing */
    g_autofree char *x1 = ask("\n", "fail s1c on");
    produce(1, 0x0000b303, 0, 0, 0, 0);
    g_autofree char *f2 = ask("\n", "fetchready s1c");
    pump(150);
    unsigned a2 = asked[1];
    produce(1, 0x0000b304, 0, 0, 0, 0);
    g_autofree char *d3 = ask("end\n", "dump");
    info("error reply", d3);
    check(has(f2, "g=2 sent") && has(d3, "s1c ScanoutMap") && has(d3, "px=0000b303") && asked[1] == a2,
          "SC-03 the custody listener's ScanoutMap of D answered with an error: E not fetched (%u -> %u)", a2,
          asked[1]);
    g_autofree char *x0 = ask("\n", "fail s1c off");
    g_autofree char *cl1 = ask("\n", "close s1c");
    pump(200);
    g_autofree char *d4 = ask("end\n", "dump");
    info("custody listener closed", d4);
    check(asked[1] == a2 && !has(d4, "px=0000b304"),
          "SC-03 R5: the custody listener closed its connection without an acknowledged off: E still not fetched "
          "(%u -> %u)", a2, asked[1]);

    /* SC-04: a plain listener that answers: no wait for any terminal (slot 2; slot 1 stays held by the close above) */
    unsigned b2 = asked[2];
    produce(2, 0x000000c5, 0, 0, 0, 0);
    produce(2, 0x000000c6, 0, 0, 0, 0);
    g_autofree char *d5 = ask("end\n", "dump");
    g_autofree char *e52 = only(d5, "s2p");
    check(asked[2] == b2 + 2 && has(e52, "px=000000c5") && has(e52, "px=000000c6"),
          "SC-04 a plain listener that answers holds nothing beyond its reply: every frame fetched and sent at once "
          "(slot 2 %u -> %u)", b2, asked[2]);
    client_stop();
    printf("SUMMARY custody: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int scenario_liveness(void)
{
    if (!vfu_client[0] || !vfu_plugin[0]) {
        check(false, "SC-02 needs tools/vfu-test-client and the test-v2 plugin (arguments 1 and 2)");
        return 1;
    }
    alarm(60);                         /* a host loop held for good ends the scenario (a FAIL by signal) */
    plugin_init();
    p_r2(&pp[1]);                      /* R5: the matched plugin's RETAIN2 rule, not a two-buffer rotation */
    static char p0[300], vs[300], cs[300], out[300];
    snprintf(p0, sizeof(p0), "%s/port0.sock", dir);
    snprintf(vs, sizeof(vs), "%s/dev.sock", dir);
    snprintf(cs, sizeof(cs), "%s/control.sock", dir);
    opt.display_p2p = p0; opt.display_slot_p2p = dir; opt.vm_name = "display1-slot-test";
    opt.plugin = vfu_plugin; opt.plugin_args = "fps=30,mode=128x128"; opt.socket = vs; opt.control = cs;
    display_init();
    dma_map = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
    load_plugin();                     /* test-v2: port 0 and the guest's BAR0 on this main loop */
    setup_vfu();
    disp_initial();
    v5.get_scanout_port = d_get_scanout_port;   /* the slots: the plugin double's slots 1 and 2 */
    slots_initial();
    setup_display1();
    setup_control();
    client_start();
    g_autofree char *c1 = ask("\n", "connect s1 unix:path=%s/display1.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "s1 ScanoutMap off=0 w=40 h=20"), "SC-02 slot 1's listener registered and got its scanout");

    /* SC-02: its ScanoutMap held while new frames come */
    g_autofree char *l1 = ask("\n", "latch s1 on");
    snprintf(out, sizeof(out), "%s/guest-a.out", dir);
    pid_t g = bar0_guest(vs, 400, 10, 250, 40, out);   /* attached first (this loop serves it), its reads later */
    pump(200);
    int cfd;
    pid_t cr = ctl_request(cs, "frame", 200, 1500, &cfd);
    double t0 = now_ms();
    produce(1, 0x0000b401, 0, 0, 0, 0);
    double took = now_ms() - t0;
    produce(1, 0x0000b402, 0, 0, 0, 0);
    produce(1, 0x0000b403, 0, 0, 0, 0);
    pump(800);
    printf("INFO slot 1 fetched %u times so far\n", asked[1]);
    guest_t ga = bar0_result(g, out);
    char rep[256];
    double cms = ctl_result(cr, cfd, rep, sizeof(rep));
    check(took < 250, "SC-02 frame_ready_port(1) taken without waiting for the listener's reply (%.0f ms)", took);
    check(ga.rc == 0 && ga.reads == 10 && ga.fails == 0 && ga.max_ms < 250, "SC-02 while slot 1's listener holds its "
          "ScanoutMap: the guest's 10 BAR0 reads answered within 250 ms each (rc %d, %d in time, %d failed, slowest "
          "%.1f ms)", ga.rc, ga.reads, ga.fails, ga.max_ms);
    check(cms >= 0 && cms < 1000 && !strncmp(rep, "ok", 2), "SC-02 the control socket answers meanwhile (%.0f ms: %s)",
          cms, rep);
    g_autofree char *l0 = ask("\n", "latch s1 off");
    pump(200);
    g_autofree char *d1 = ask("end\n", "dump");
    info("held, then released", d1);
    g_autofree char *e1 = only(d1, "s1");
    check(has(l0, "released=1") && occurrences(e1, "ScanoutMap") == 2 && has(e1, "px=0000b401") &&
          has(e1, "px=0000b403") && !has(e1, "px=0000b402"),"SC-02 one ScanoutMap was in flight (released %s); after it only the newest "
          "scanout (0000b403), nothing of 0000b402", l0);

    /* SC-05: a RegisterListener whose peer never authenticates */
    snprintf(out, sizeof(out), "%s/guest-b.out", dir);
    g = bar0_guest(vs, 400, 10, 250, 40, out);         /* attached first, its reads after the registration */
    pump(200);
    cr = ctl_request(cs, "frame", 200, 1500, &cfd);
    g_autofree char *st = ask("\n", "connect s1x unix:path=%s/display1.sock stall", dir);
    info("stalled registration", st);
    produce(1, 0x0000b404, 0, 0, 0, 0);
    pump(800);
    guest_t gb = bar0_result(g, out);
    cms = ctl_result(cr, cfd, rep, sizeof(rep));
    check(gb.rc == 0 && gb.reads == 10 && gb.fails == 0 && gb.max_ms < 250, "SC-05 a listener registration whose peer "
          "never authenticates: the guest's 10 BAR0 reads answered within 250 ms each (rc %d, %d in time, %d failed, "
          "slowest %.1f ms)", gb.rc, gb.reads, gb.fails, gb.max_ms);
    check(cms >= 0 && cms < 1000 && !strncmp(rep, "ok", 2), "SC-05 the control socket answers meanwhile (%.0f ms: %s)",
          cms, rep);
    g_autofree char *d2 = ask("end\n", "dump");
    check(has(d2, "s1 ScanoutMap") && has(d2, "px=0000b404"), "SC-05 slot 1's other listener still served (0000b404)");
    client_stop();
    printf("SUMMARY liveness: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* R5 SC-06 / SC-07 (ruling 20261208T053729Z finding 1; design producer item 3): a plain mapped listener, the matched
 * plugin's RETAIN2 rule (p_r2), its re-pointing ScanoutMap and then its Disable held by the listener */
static int scenario_plain_reply(void)
{
    alarm(60);
    plugin_init();
    p_r2(&pp[1]);
    host_start(&dplugin, true);
    client_start();
    g_autofree char *c1 = ask("\n", "connect q1 unix:path=%s/display1.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "q1 ScanoutMap off=0 w=40 h=20") && has(d0, "px=0000b100"),
          "SC-06 slot 1's plain listener mapped buffer 0 (A, 0000b100)");

    /* SC-06: B fetched and re-pointed, its reply held; C, D, E produced */
    g_autofree char *l1 = ask("\n", "latch q1 on");
    unsigned a0 = asked[1];
    produce(1, 0x0000b601, 0, 0, 0, 0);
    produce(1, 0x0000b602, 0, 0, 0, 0);
    produce(1, 0x0000b603, 0, 0, 0, 0);
    produce(1, 0x0000b604, 0, 0, 0, 0);
    g_autofree char *p1 = ask("\n", "probe q1");
    g_autofree char *d1 = ask("end\n", "dump");
    info("B's re-point held, C D E produced", d1);
    check(has(d1, "q1 ScanoutMap off=16384") && has(d1, "px=0000b601"), "SC-06 B (buffer 1) re-pointed, reply held");
    check(has(p1, "px=0000b100"), "SC-06 while B's reply is held the listener's buffer A keeps its bytes (%s)", p1);
    check(asked[1] == a0 + 1, "SC-06 nothing fetched after B until its reply (get_scanout_port(1) %u -> %u)", a0,
          asked[1]);
    g_autofree char *l0 = ask("\n", "latch q1 off");
    pump(200);
    g_autofree char *p2 = ask("\n", "probe q1");
    g_autofree char *d2 = ask("end\n", "dump");
    info("B's reply", d2);
    check(has(l0, "released=1") && asked[1] == a0 + 2 && occurrences(d2, "q1 ScanoutMap") == 1 &&
          has(d2, "px=0000b604") && !has(d2, "px=0000b602") && !has(d2, "px=0000b603"),
          "SC-06 B's reply (%s): one fetch, the newest frame (0000b604) re-pointed, nothing of C or D (%u -> %u)",
          l0, a0, asked[1]);
    check(has(p2, "px=0000b604"), "SC-06 the listener reads the newest frame now (%s)", p2);
    unsigned a1 = asked[1];
    produce(1, 0x0000b605, 0, 0, 0, 0);
    g_autofree char *d3 = ask("end\n", "dump");
    check(asked[1] == a1 + 1 && has(d3, "q1 ScanoutMap") && has(d3, "px=0000b605"),
          "SC-06 a plain listener that answered waits for nothing more: the next frame fetched and sent at once");

    /* SC-07: the slot off, the listener's Disable held; the slot on again with four frames */
    g_autofree char *l2 = ask("\n", "latch q1 on");
    pp[1].enabled = false;
    produce(1, 0x0000b700, 0, 0, 0, 0);
    pp[1].enabled = true;
    unsigned a2 = asked[1];
    produce(1, 0x0000b701, 0, 0, 0, 0);
    produce(1, 0x0000b702, 0, 0, 0, 0);
    produce(1, 0x0000b703, 0, 0, 0, 0);
    produce(1, 0x0000b704, 0, 0, 0, 0);
    g_autofree char *p3 = ask("\n", "probe q1");
    g_autofree char *d4 = ask("end\n", "dump");
    info("Disable held, four frames", d4);
    check(has(d4, "q1 Disable"), "SC-07 the slot off: Disable to the listener, its reply held");
    check(has(p3, "px=0000b605"), "SC-07 while the Disable's reply is held the listener's last buffer keeps its "
          "bytes (%s)", p3);
    check(asked[1] == a2, "SC-07 nothing fetched until the Disable's reply (%u -> %u)", a2, asked[1]);
    g_autofree char *l3 = ask("\n", "latch q1 off");
    pump(200);
    g_autofree char *d5 = ask("end\n", "dump");
    info("Disable's reply", d5);
    check(has(l3, "released=1") && asked[1] == a2 + 1 && has(d5, "q1 ScanoutMap") && has(d5, "px=0000b704") &&
          !has(d5, "px=0000b701") && !has(d5, "px=0000b702") && !has(d5, "px=0000b703"),
          "SC-07 the Disable's reply (%s): one fetch, the newest frame (0000b704), nothing of the others (%u -> %u)",
          l3, a2, asked[1]);
    client_stop();
    printf("SUMMARY plain-reply: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* R5 SC-08 .. SC-10 (ruling 20261208T053729Z finding 2): a custody listener's connection closing is no terminal;
 * an acknowledged off is.  The matched plugin's RETAIN2 rule on both slots */
static int scenario_terminal(void)
{
    alarm(60);
    plugin_init();
    pp[2].enabled = true;
    p_r2(&pp[1]);
    p_r2(&pp[2]);
    host_start(&dplugin, true);
    client_start();
    g_autofree char *c1 = ask("\n", "connect t1c unix:path=%s/display1.sock custody", dir);
    g_autofree char *c2 = ask("\n", "connect t1p unix:path=%s/display1.sock", dir);
    g_autofree char *c3 = ask("\n", "connect t2c unix:path=%s/display2.sock custody", dir);
    g_autofree char *c4 = ask("\n", "connect t2p unix:path=%s/display2.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "t1c ScanoutMap off=0") && has(d0, "t2c ScanoutMap off=0"),
          "SC-08 both slots' custody listeners got their scanout (buffer 0)");
    g_autofree char *f1 = ask("\n", "fetchready t1c");
    g_autofree char *f2 = ask("\n", "fetchready t2c");
    pump(150);

    /* SC-08: t1c scans A (its flip done) and its connection closes; its mapping stays */
    g_autofree char *x1 = ask("\n", "close t1c");
    pump(200);
    unsigned a1 = asked[1];
    produce(1, 0x0000b801, 0, 0, 0, 0);
    produce(1, 0x0000b802, 0, 0, 0, 0);
    produce(1, 0x0000b803, 0, 0, 0, 0);
    g_autofree char *p1 = ask("\n", "probe t1c");
    g_autofree char *d1 = ask("end\n", "dump");
    info("t1c closed while scanning A", d1);
    check(asked[1] == a1, "SC-08 the custody listener's connection closed while it scans A: nothing fetched "
          "(get_scanout_port(1) %u -> %u)", a1, asked[1]);
    check(has(p1, "px=0000b100"), "SC-08 A (its kept mapping) unwritten after three frames (%s)", p1);
    check(!has(d1, "t1p ScanoutMap") && !has(d1, "t1p UpdateMap"), "SC-08 the slot's frames stay owed (its plain "
          "listener gets nothing)");

    /* SC-09: t2c's acknowledged off, then its close: slot 2 goes on (slot 1's hold is its own) */
    g_autofree char *o2 = ask("\n", "off t2c");
    pump(100);
    g_autofree char *x2 = ask("\n", "close t2c");
    pump(200);
    unsigned b1 = asked[2];
    produce(2, 0x000000c9, 0, 0, 0, 0);
    produce(2, 0x000000ca, 0, 0, 0, 0);
    produce(2, 0x000000cb, 0, 0, 0, 0);
    g_autofree char *d2 = ask("end\n", "dump");
    info("t2c off, then closed", d2);
    check(has(o2, "g=1 sent") && asked[2] == b1 + 3 && has(d2, "t2p ScanoutMap") && has(d2, "px=000000cb"),
          "SC-09 an acknowledged off (Off(1)) then the close: every frame of slot 2 fetched, the newest sent "
          "(%u -> %u)", b1, asked[2]);

    /* SC-10: a new custody listener on slot 2; the slot off, its Disable acknowledged by FetchReady, then its close */
    g_autofree char *c5 = ask("\n", "connect t2d unix:path=%s/display2.sock custody", dir);
    g_autofree char *d25 = ask("end\n", "dump");
    g_autofree char *f3 = ask("\n", "fetchready t2d");
    pump(100);
    pp[2].enabled = false;
    produce(2, 0x000000d0, 0, 0, 0, 0);
    g_autofree char *d26 = ask("end\n", "dump");
    info("t2d registered", d25);
    info("t2d FetchReady", f3);
    info("slot 2 off", d26);
    g_autofree char *f4 = ask("\n", "fetchready t2d");
    pump(100);
    g_autofree char *x3 = ask("\n", "close t2d");
    pump(200);
    pp[2].enabled = true;
    unsigned b2 = asked[2];
    produce(2, 0x000000d1, 0, 0, 0, 0);
    produce(2, 0x000000d2, 0, 0, 0, 0);
    g_autofree char *d3 = ask("end\n", "dump");
    info("t2d's Disable acknowledged, then closed", d3);
    check(has(d25, "t2d ScanoutMap") && has(f3, "g=1 sent") && has(d26, "t2d Disable"), "SC-10 the custody listener "
          "got the scanout, released it (FetchReady(1)), then Disable with the slot off (%s)", d26);
    check(has(f4, "g=2 sent") && asked[2] == b2 + 2 && has(d3, "t2p ScanoutMap") && has(d3, "px=000000d2"),
          "SC-10 its Disable acknowledged (FetchReady(2)) then the close: slot 2's frames fetched (%u -> %u)", b2,
          asked[2]);
    check(asked[1] == a1, "SC-10 slot 1 still held (%u -> %u)", a1, asked[1]);
    client_stop();
    printf("SUMMARY terminal: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* L124 D-U6B-ORPHAN-TERMINAL: an orphan's process exit is its slot's terminal once no lease this instance granted to
 * that process is held (qdev-host.c listener_exit_terminal; kms-sink.h kms_lease_held on the DRM double of
 * tools/kms-panel-test.c, KPT_LIB).  The grant is recorded as lease_reply records it (lease_grants, by the requesting
 * process); the listener's process is the client (its socketpair's creator and the registrant).
 *  SC-11 a custody listener closes with its output not acknowledged off (an orphan); its process is SIGKILLed while
 *        the lease granted to it is still listed: the slot stays held (300 ms, frames written, none fetched)
 *  SC-12 (R4, QMAC 20261208T144226Z finding 1) that lessee's file closes (no longer listed) while CRTC 39 still scans
 *        its fb and the lessor's off of CRTC 39 is refused: the orphan stays counted, nothing fetched, the record and
 *        the lit CRTC kept; then the off is acknowledged: the orphan released, the slot's frames fetched, CRTC 39 dark,
 *        the record dropped, and that off issued by another thread than the main loop's (the KX transition thread)
 *  SC-15 (R4 finding 2) a third client's lease granted by the real lease_reply over a control socket whose SO_PEERCRED
 *        read fails after the descriptor went out (the grant's process unknown, pid -1) while the listener's pidfd
 *        is valid: its orphan, its process killed, stays counted and the slot held while that lease is listed; then the
 *        lessee goes with CRTC 39 lit and the off is acknowledged: released, fetched, dark, record dropped
 *  SC-16 (R5, QMAC 20261208T151949Z finding 2 (a); the double's lessee ids reused as drm_lease.c's IDR does) SC-15's
 *        ended grant of unknown process and an unrelated live lease with the same id: a client granted no lease is
 *        released at its exit, the other lease untouched
 *  SC-17 (R5 finding 2 (b)) a client's lease whose lessee goes inside the grant of its id to a new lease, its CRTC lit
 *        and the off refused: its orphan held while the old record owes that off, the new lease listed and live; the
 *        off acknowledged: released, the new lease still listed and live
 *  SC-13 the bound: a second client's orphan, its process killed, its lease still listed past PEER_LEASE_BOUND_MS: the
 *        orphan stays counted and the slot held, also after its lessee goes */
kms_t *kpt_owner_lease(const char *name, kms_lease_info_t *li, int *lfd);
void kpt_lessee_gone(uint32_t lessee);
void kpt_lit(uint32_t crtc, uint32_t fb);
uint32_t kpt_lit_fb(uint32_t crtc);
void kpt_refuse_off(uint32_t crtc);
pid_t kpt_off_tid(void);
void kpt_idr_ids(int on);
bool kpt_lessee_live(uint32_t lessee);
void kpt_gone_in_create(uint32_t lessee);
/* R5: a lease granted by the real lease_reply over a fresh control socketpair of this process (SO_PEERCRED: this
 * process, or - peercred_fail - refused: pid -1); the lessee fd as received (-1: none) */
static int lease_by_reply(kms_t *owner, const char *name, kms_lease_info_t *li, bool peercred_fail)
{
    int cs[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, cs) < 0) { perror("socketpair"); exit(2); }
    const int lfd = kms_lease(owner, name, li);
    ctl_t ctl = { .fd = cs[0] };
    if (peercred_fail) d1s_peercred_fail_fd = cs[0];
    lease_reply(&ctl, lfd, name, li);
    d1s_peercred_fail_fd = -1;
    char rl[128];
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    struct iovec iov = { .iov_base = rl, .iov_len = sizeof(rl) - 1 };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
    const ssize_t rn = recvmsg(cs[1], &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    int rfd = -1;
    struct cmsghdr *h = rn > 0 ? CMSG_FIRSTHDR(&m) : NULL;
    if (h && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS) memcpy(&rfd, CMSG_DATA(h), sizeof(int));
    close(cs[0]); close(cs[1]);
    return rfd;
}
/* R5: lease_reply's record of the grant (lessee, gen); NULL: none (pruned) */
static const lease_grant_t *grant_of(const kms_lease_info_t *li)
{
    for (guint i = 0; lease_grants && i < lease_grants->len; i++) {
        const lease_grant_t *g = &g_array_index(lease_grants, lease_grant_t, i);
        if (g->lessee == li->lessee_id && g->gen == li->gen) return g;
    }
    return NULL;
}
/* pump until the slot's orphans are none (or ms): R4 - the owed off runs on the KX thread, retried at most every
 * PEER_LEASE_OFF_RETRY_MS, the orphan checked every PEER_LEASE_RETRY_MS */
static void pump_released(const slot_disp_t *sd, int ms)
{
    for (int t = 0; t < ms && sd->custody_orphans; t += 10) pump(10);
}
static void client_kill(void)
{
    kill(client_pid, SIGKILL);
    waitpid(client_pid, NULL, 0);
    close(pctl); pctl = -1; client_pid = 0;
}
static int scenario_orphan_lease(void)
{
    alarm(60);
    plugin_init();
    pp[2].enabled = true;
    p_r2(&pp[1]);
    p_r2(&pp[2]);
    host_start(&dplugin, true);
    kms_lease_info_t li = {0}, li2 = {0};
    int lfd = -1;
    kms_t *owner = kpt_owner_lease("HDMI-A-1", &li, &lfd);
    kpt_idr_ids(1);                                /* R5: lessee ids as the kernel's IDR allocates them (reused) */
    check(owner && lfd >= 0 && kms_lease_held(owner, li.lessee_id, li.gen) == 1, "SC-11 fixture: lease %u of HDMI-A-1 made and "
          "listed (fd %d)", li.lessee_id, lfd);
    kms = owner;
    slot_disp_t *sd = slot_disps[1];

    /* both clients forked before this process has a GDBus connection (no worker thread to lose in a fork) */
    client_start();
    const int pctlA = pctl; const pid_t cA = client_pid; GString *inA = pin;
    client_start();
    const int pctlB = pctl; const pid_t cB = client_pid; GString *inB = pin;
    client_start();
    const int pctlC = pctl; const pid_t cC = client_pid; GString *inC = pin;
    client_start();
    const int pctlD = pctl; const pid_t cD = client_pid; GString *inD = pin;
    client_start();
    const int pctlE = pctl; const pid_t cE = client_pid; GString *inE = pin;
    client_start();
    const int pctlF = pctl; const pid_t cF = client_pid; GString *inF = pin;
    const pid_t main_tid = gettid();
    pctl = pctlA; client_pid = cA; pin = inA;
    g_autofree char *c1 = ask("\n", "connect o1c unix:path=%s/display1.sock custody", dir);
    g_autofree char *f1 = ask("\n", "fetchready o1c");
    pump(150);
    lease_grant_t g1 = { client_pid, li.lessee_id, li.gen };          /* lease_reply's record of the grant to that process */
    if (!lease_grants) lease_grants = g_array_new(FALSE, FALSE, sizeof(lease_grant_t));
    g_array_append_val(lease_grants, g1);
    g_autofree char *x1 = ask("\n", "close o1c");
    pump(200);
    const unsigned orph0 = sd->custody_orphans;
    client_kill();
    unsigned a1 = asked[1];
    produce(1, 0x0000e101, 0, 0, 0, 0);
    produce(1, 0x0000e102, 0, 0, 0, 0);
    pump(300);
    check(has(c1, "connect o1c") && has(f1, "sent") && orph0 == 1 && sd->custody_orphans == 1 && asked[1] == a1,
          "SC-11 the orphan (%u) whose process was killed while its lease is listed: still counted (%u), nothing "
          "fetched in 300 ms (%u -> %u)", orph0, sd->custody_orphans, a1, asked[1]);
    /* SC-12 (R4): the lessee gone, its CRTC still lit, the off refused; then acknowledged */
    kpt_lit(39, 9000);
    kpt_refuse_off(39);
    kpt_lessee_gone(li.lessee_id);
    close(lfd);
    pump(200);
    check(sd->custody_orphans == 1 && asked[1] == a1 && kpt_lit_fb(39) == 9000 && kms_leases(owner) == 1,
          "SC-12 its lessee gone (no longer listed), CRTC 39 still lit (fb %u), the off refused: the orphan kept (%u), "
          "nothing fetched (%u -> %u), the record kept (%d)", kpt_lit_fb(39), sd->custody_orphans, a1, asked[1],
          kms_leases(owner));
    kpt_refuse_off(0);
    pump_released(sd, 350);
    pump(20);
    const pid_t off_tid = kpt_off_tid();
    check(sd->custody_orphans == 0 && asked[1] > a1 && kpt_lit_fb(39) == 0 && kms_leases(owner) == 0 && off_tid > 0 &&
          off_tid != main_tid, "SC-12 the off acknowledged (CRTC 39 dark: fb %u, record dropped: %d): the orphan released "
          "(%u) and the slot's frames fetched (%u -> %u); the off issued on thread %d, not the main loop's %d",
          kpt_lit_fb(39), kms_leases(owner), sd->custody_orphans, a1, asked[1], (int)off_tid, (int)main_tid);

    /* SC-15 (R4 finding 2): a grant whose process is unknown, made by the real lease_reply */
    pctl = pctlD; client_pid = cD; pin = inD;
    g_autofree char *c4 = ask("\n", "connect o4c unix:path=%s/display1.sock custody", dir);
    g_autofree char *f4 = ask("\n", "fetchready o4c");
    pump(150);
    kms_lease_info_t li4 = {0};
    int lfd4 = kms_lease(owner, "DP-1", &li4);
    int cs[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, cs) < 0) { perror("socketpair"); exit(2); }
    ctl_t ctl4 = { .fd = cs[0] };
    d1s_peercred_fail_fd = cs[0];
    lease_reply(&ctl4, lfd4, "DP-1", &li4);        /* sends the lessee fd, closes lfd4, then reads SO_PEERCRED */
    d1s_peercred_fail_fd = -1;
    char rl[128] = "";
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u4;
    struct iovec iov4 = { .iov_base = rl, .iov_len = sizeof(rl) - 1 };
    struct msghdr m4 = { .msg_iov = &iov4, .msg_iovlen = 1, .msg_control = u4.buf, .msg_controllen = sizeof(u4.buf) };
    ssize_t rn = recvmsg(cs[1], &m4, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    int rfd4 = -1;
    struct cmsghdr *h4 = rn > 0 ? CMSG_FIRSTHDR(&m4) : NULL;
    if (h4 && h4->cmsg_level == SOL_SOCKET && h4->cmsg_type == SCM_RIGHTS) memcpy(&rfd4, CMSG_DATA(h4), sizeof(int));
    if (rn > 0) rl[rn] = 0;
    const lease_grant_t *g4 = grant_of(&li4);      /* its record (lease_grant_note prunes grants no longer recorded) */
    check(lfd4 >= 0 && rfd4 >= 0 && has(rl, "ok lease") && g4 && g4->lessee == li4.lessee_id && g4->pid == -1 &&
          kms_lease_held(owner, li4.lessee_id, li4.gen) == KMS_LEASE_LISTED, "SC-15 fixture: lease %u of DP-1 sent by lease_reply "
          "(the lessee fd received: %d; \"%.*s\"), its SO_PEERCRED read refused after: the grant's process unknown (pid "
          "%d)", li4.lessee_id, rfd4, (int)strcspn(rl, "\n"), rl, g4 ? (int)g4->pid : 0);
    g_autofree char *x4 = ask("\n", "close o4c");
    pump(200);
    const unsigned orph4 = sd->custody_orphans;
    client_kill();
    const unsigned e1 = asked[1];
    produce(1, 0x0000e401, 0, 0, 0, 0);
    produce(1, 0x0000e402, 0, 0, 0, 0);
    pump(300);
    check(has(c4, "connect o4c") && has(f4, "sent") && orph4 == 1 && sd->custody_orphans == 1 && asked[1] == e1,
          "SC-15 the orphan (%u) whose process was killed while a lease of unknown process is listed: still counted "
          "(%u), nothing fetched in 300 ms (%u -> %u)", orph4, sd->custody_orphans, e1, asked[1]);
    kpt_lit(39, 9001);
    kpt_lessee_gone(li4.lessee_id);
    if (rfd4 >= 0) close(rfd4);
    pump_released(sd, 350);
    pump(20);
    check(sd->custody_orphans == 0 && asked[1] > e1 && kpt_lit_fb(39) == 0 && kms_leases(owner) == 0,
          "SC-15 that lessee gone with CRTC 39 lit, the off acknowledged (fb %u, records %d): the orphan released (%u), "
          "the slot's frames fetched (%u -> %u)", kpt_lit_fb(39), kms_leases(owner), sd->custody_orphans, e1, asked[1]);
    close(cs[0]); close(cs[1]);

    /* SC-16 (R5, QMAC 20261208T151949Z finding 2 (a)): SC-15's ended grant of unknown process (pid -1, lessee li4) and
     * an unrelated live lease granted to this process by lease_reply with the same id (the kernel's IDR reuses it);
     * a fifth client's orphan, granted no lease, is released at its exit */
    kms_lease_info_t li5 = {0};
    const int rfd5 = lease_by_reply(owner, "DP-1", &li5, false);
    check(rfd5 >= 0 && li5.lessee_id == li4.lessee_id && li5.gen != li4.gen && grant_of(&li5) &&
          grant_of(&li5)->pid == getpid() && kms_lease_held(owner, li5.lessee_id, li5.gen) == KMS_LEASE_LISTED,
          "SC-16 fixture: an unrelated lease (granted to this process, pid %d) got the ended lease's id %u (gen %llu, the "
          "ended %llu) and is listed", grant_of(&li5) ? (int)grant_of(&li5)->pid : 0, li5.lessee_id,
          (unsigned long long)li5.gen, (unsigned long long)li4.gen);
    pctl = pctlE; client_pid = cE; pin = inE;
    g_autofree char *c5 = ask("\n", "connect o5c unix:path=%s/display1.sock custody", dir);
    g_autofree char *f5 = ask("\n", "fetchready o5c");
    pump(150);
    g_autofree char *x5 = ask("\n", "close o5c");
    pump(200);
    const unsigned orph5 = sd->custody_orphans;
    client_kill();
    const unsigned h1 = asked[1];
    produce(1, 0x0000e501, 0, 0, 0, 0);
    pump_released(sd, 300);
    pump(20);
    check(has(c5, "connect o5c") && has(f5, "sent") && orph5 == 1 && sd->custody_orphans == 0 && asked[1] > h1 &&
          kpt_lessee_live(li5.lessee_id), "SC-16 the orphan (%u) of a process granted no lease, killed while the reused "
          "id %u is listed for another process: released (%u), the slot's frames fetched (%u -> %u); that lease untouched "
          "(live %d)", orph5, li5.lessee_id, sd->custody_orphans, h1, asked[1], kpt_lessee_live(li5.lessee_id));
    kpt_lessee_gone(li5.lessee_id);                /* that lease ends: its record dropped at the next request */
    if (rfd5 >= 0) close(rfd5);

    /* SC-17 (R5 finding 2 (b)): a sixth client's lease of DP-1 (CRTC 39); its process killed; its lessee's file closes
     * inside the next CREATE_LEASE, which grants the same id to a new HDMI-A-1 lease (CRTC 41), CRTC 39 still lit and its
     * off refused: the old record owes that off - its orphan held - and the new lease is listed, not revoked; then the
     * old off is acknowledged: the orphan released, the new lease still listed and live */
    pctl = pctlF; client_pid = cF; pin = inF;
    g_autofree char *c6 = ask("\n", "connect o6c unix:path=%s/display1.sock custody", dir);
    g_autofree char *f6 = ask("\n", "fetchready o6c");
    pump(150);
    kms_lease_info_t li6 = {0}, li7 = {0};
    const int lfd6 = kms_lease(owner, "DP-1", &li6);
    lease_grant_t g6 = { client_pid, li6.lessee_id, li6.gen };
    g_array_append_val(lease_grants, g6);
    g_autofree char *x6 = ask("\n", "close o6c");
    pump(150);
    const unsigned orph6 = sd->custody_orphans;
    client_kill();
    const unsigned j1 = asked[1];
    produce(1, 0x0000e601, 0, 0, 0, 0);
    pump(100);
    kpt_lit(39, 9002);
    kpt_refuse_off(39);
    kpt_gone_in_create(li6.lessee_id);
    const int lfd7 = kms_lease(owner, "HDMI-A-1", &li7);
    if (lfd6 >= 0) close(lfd6);
    pump(200);
    const int old7 = kms_lease_held(owner, li6.lessee_id, li6.gen), new7 = kms_lease_held(owner, li7.lessee_id, li7.gen);
    check(has(c6, "connect o6c") && has(f6, "sent") && lfd6 >= 0 && lfd7 >= 0 && li6.crtc_id == 39 && li7.crtc_id == 41 &&
          li7.lessee_id == li6.lessee_id && orph6 == 1 && sd->custody_orphans == 1 && asked[1] == j1 &&
          old7 == KMS_LEASE_OFF_OWED && new7 == KMS_LEASE_LISTED && kpt_lit_fb(39) == 9002 &&
          kpt_lessee_live(li7.lessee_id), "SC-17 lease %u (CRTC %u) gone inside the grant of the same id %u to HDMI-A-1 "
          "(CRTC %u), CRTC 39 lit (fb %u), its off refused: the old record owes the off (%d, want %d), the orphan (%u) "
          "kept (%u), nothing fetched (%u -> %u); the new lease listed (%d) and live (%d)", li6.lessee_id, li6.crtc_id,
          li7.lessee_id, li7.crtc_id, kpt_lit_fb(39), old7, KMS_LEASE_OFF_OWED, orph6, sd->custody_orphans, j1, asked[1],
          new7, kpt_lessee_live(li7.lessee_id));
    kpt_refuse_off(0);
    pump_released(sd, 400);
    pump(20);
    check(sd->custody_orphans == 0 && asked[1] > j1 && kpt_lit_fb(39) == 0 && kms_leases(owner) == 1 &&
          kms_lease_held(owner, li6.lessee_id, li6.gen) == 0 &&
          kms_lease_held(owner, li7.lessee_id, li7.gen) == KMS_LEASE_LISTED && kpt_lessee_live(li7.lessee_id),
          "SC-17 the old off acknowledged (CRTC 39 dark: fb %u): the orphan released (%u), the slot's frames fetched "
          "(%u -> %u), the old record dropped (records %d); the new lease still listed and live (%d)", kpt_lit_fb(39),
          sd->custody_orphans, j1, asked[1], kms_leases(owner), kpt_lessee_live(li7.lessee_id));

    /* SC-13 */
    pctl = pctlB; client_pid = cB; pin = inB;
    g_autofree char *c2 = ask("\n", "connect o2c unix:path=%s/display1.sock custody", dir);
    g_autofree char *f2 = ask("\n", "fetchready o2c");
    pump(150);
    int lfd2 = kms_lease(owner, "DP-1", &li2);
    check(lfd2 >= 0 && kms_lease_held(owner, li2.lessee_id, li2.gen) == 1, "SC-13 fixture: lease %u of DP-1 made and listed (fd "
          "%d)", li2.lessee_id, lfd2);
    lease_grant_t g2 = { client_pid, li2.lessee_id, li2.gen };
    g_array_append_val(lease_grants, g2);
    g_autofree char *x2 = ask("\n", "close o2c");
    pump(200);
    const unsigned orph2 = sd->custody_orphans;
    info("o2c connect", c2);
    client_kill();
    unsigned b1 = asked[1];
    produce(1, 0x0000e201, 0, 0, 0, 0);
    pump(1300);
    const unsigned kept = sd->custody_orphans, b2 = asked[1];
    kpt_lessee_gone(li2.lessee_id);
    if (lfd2 >= 0) close(lfd2);
    produce(1, 0x0000e202, 0, 0, 0, 0);
    pump(200);
    check(has(c2, "connect o2c") && has(f2, "sent") && orph2 == 1 && kept == 1 && b2 == b1 &&
          sd->custody_orphans == 1 && asked[1] == b1, "SC-13 the second orphan (%u), its process killed, its lease still "
          "listed %d ms after the exit (bound %d ms): the orphan kept (%u), nothing fetched (%u -> %u); after its lessee "
          "goes it stays kept (%u, fetches %u)", orph2, 1300, 1000 /* qdev-host.c PEER_LEASE_BOUND_MS */, kept, b1, b2,
          sd->custody_orphans,
          asked[1]);

    /* SC-14: no SO_PEERPIDFD (a kernel before 6.5): the listener's process not known, so its exit is no terminal */
    pctl = pctlC; client_pid = cC; pin = inC;
    slot_disp_t *sd2 = slot_disps[2];
    d1s_no_peerpidfd = true;
    g_autofree char *c3 = ask("\n", "connect o3c unix:path=%s/display2.sock custody", dir);
    g_autofree char *f3 = ask("\n", "fetchready o3c");
    pump(150);
    d1s_no_peerpidfd = false;
    g_autofree char *x3 = ask("\n", "close o3c");
    pump(200);
    const unsigned orph3 = sd2->custody_orphans;
    client_kill();
    unsigned d1 = asked[2];
    produce(2, 0x0000e301, 0, 0, 0, 0);
    pump(1300);
    check(has(c3, "connect o3c") && has(f3, "sent") && orph3 == 1 && sd2->custody_orphans == 1 && asked[2] == d1,
          "SC-14 SO_PEERPIDFD refused (ENOPROTOOPT) at the registration: the orphan (%u), its process killed, stays "
          "counted (%u) and slot 2 held for 1.3 s (%u -> %u): no terminal without a known process", orph3,
          sd2->custody_orphans, d1, asked[2]);
    kms = NULL;
    printf("SUMMARY orphan-lease: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* D-PORT0-SYNC-SCANOUTMAP (L118, coordinator 2026-12-08: a PVE web console's QSM attaches to port 0's display.sock):
 * port 0's listeners as the slots' (U6b-1 R4/R5): nothing on the main loop waits for one, newest scanout after the
 * one in flight, and a plain listener's buffer stays its own until the reply to its re-pointing ScanoutMap (port 0
 * fetches nothing meanwhile).  P0-01..03 with the plugin double (port 0 with the RETAIN2 rule); P0-04..06 with test-v2
 * serving the guest's BAR0 on this main loop (setup_vfu), bounds as SC-02. */
static int scenario_port0(void)
{
    alarm(60);
    plugin_init();
    p_r2(&pp[0]);
    host_start(&dplugin, true);
    client_start();
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    check(has(d0, "p0 ScanoutMap off=0 w=32 h=24") && has(d0, "px=00a00000"),
          "P0-01 port 0's listener mapped its buffer 0 (A, 00a00000)");
    /* P0-01: its re-point to B held; C, D, E produced */
    g_autofree char *l1 = ask("\n", "latch p0 on");
    unsigned g0 = get0_calls;
    double t0 = now_ms();
    produce(0, 0x00a00101, 0, 0, 0, 0);
    double took = now_ms() - t0;
    produce(0, 0x00a00102, 0, 0, 0, 0);
    produce(0, 0x00a00103, 0, 0, 0, 0);
    produce(0, 0x00a00104, 0, 0, 0, 0);
    double took4 = now_ms() - t0;
    g_autofree char *p1 = ask("\n", "probe p0");
    g_autofree char *d1 = ask("end\n", "dump");
    info("port 0: B's re-point held, C D E produced", d1);
    check(took < 250 && took4 < 1000, "P0-01 frame_ready with the listener's ScanoutMap held: taken without waiting "
          "for its reply (first %.0f ms, four %.0f ms)", took, took4);
    check(has(d1, "p0 ScanoutMap off=16384") && has(d1, "px=00a00101"), "P0-02 B (buffer 1) re-pointed, reply held");
    check(has(p1, "px=00a00000"), "P0-02 while B's reply is held the listener's buffer A keeps its bytes (%s)", p1);
    check(get0_calls == g0 + 1, "P0-02 nothing fetched after B until its reply (get_scanout %u -> %u)", g0, get0_calls);
    g_autofree char *l0 = ask("\n", "latch p0 off");
    pump(200);
    g_autofree char *p2 = ask("\n", "probe p0");
    g_autofree char *d2 = ask("end\n", "dump");
    info("port 0: B's reply", d2);
    check(has(l0, "released=1") && get0_calls == g0 + 2 && occurrences(d2, "p0 ScanoutMap") == 1 &&
          has(d2, "px=00a00104") && !has(d2, "px=00a00102") && !has(d2, "px=00a00103") && has(p2, "px=00a00104"),
          "P0-03 B's reply (%s): one fetch, only the newest (00a00104) re-pointed and read (%s) (%u -> %u)", l0, p2,
          g0, get0_calls);
    unsigned g1 = get0_calls;
    produce(0, 0x00a00105, 0, 0, 0, 0);
    g_autofree char *d3 = ask("end\n", "dump");
    check(get0_calls == g1 + 1 && has(d3, "px=00a00105"), "P0-03 an answering listener waits for nothing more: the "
          "next frame fetched and sent at once");
    client_stop();
    printf("SUMMARY port0: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int scenario_port0_liveness(void)
{
    if (!vfu_client[0] || !vfu_plugin[0]) {
        check(false, "P0-04 needs tools/vfu-test-client and the test-v2 plugin (arguments 1 and 2)");
        return 1;
    }
    alarm(60);                         /* a host loop held for good ends the scenario (a FAIL by signal) */
    plugin_init();
    static char p0[300], vs[300], cs[300], out[300];
    snprintf(p0, sizeof(p0), "%s/port0.sock", dir);
    snprintf(vs, sizeof(vs), "%s/dev.sock", dir);
    snprintf(cs, sizeof(cs), "%s/control.sock", dir);
    opt.display_p2p = p0; opt.display_slot_p2p = NULL; opt.vm_name = "display1-slot-test";
    opt.plugin = vfu_plugin; opt.plugin_args = "fps=30,mode=128x128"; opt.socket = vs; opt.control = cs;
    display_init();
    dma_map = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
    load_plugin();                     /* test-v2: port 0 (frames at 30/s) and the guest's BAR0 on this main loop */
    setup_vfu();
    disp_initial();
    setup_display1();
    setup_control();
    client_start();

    /* P0-04: a listener that holds its first ScanoutMap's reply (a slow console) while the guest reads BAR0 */
    snprintf(out, sizeof(out), "%s/guest-a.out", dir);
    pid_t g = bar0_guest(vs, 400, 10, 250, 40, out);
    pump(200);
    int cfd;
    pid_t cr = ctl_request(cs, "frame", 300, 1500, &cfd);
    g_autofree char *c1 = ask("\n", "connect q0 unix:path=%s latch", p0);
    info("port 0 listener, first ScanoutMap held", c1);
    pump(900);
    guest_t ga = bar0_result(g, out);
    char rep[256];
    double cms = ctl_result(cr, cfd, rep, sizeof(rep));
    check(ga.rc == 0 && ga.reads == 10 && ga.fails == 0 && ga.max_ms < 250, "P0-04 while port 0's listener holds its "
          "ScanoutMap: the guest's 10 BAR0 reads answered within 250 ms each (rc %d, %d in time, %d failed, slowest "
          "%.1f ms)", ga.rc, ga.reads, ga.fails, ga.max_ms);
    check(cms >= 0 && cms < 1000 && !strncmp(rep, "ok", 2), "P0-04 the control socket answers meanwhile (%.0f ms: %s)",
          cms, rep);
    g_autofree char *l0 = ask("\n", "latch q0 off");
    pump(300);
    g_autofree char *d1 = ask("end\n", "dump");
    info("released", d1);
    check(has(l0, "released=1") && has(d1, "q0 ScanoutMap") && has(d1, "q0 UpdateMap"),
          "P0-05 released (%s): its ScanoutMap completes and port 0's frames follow (UpdateMap)", l0);

    /* P0-06: a RegisterListener on port 0 whose peer never authenticates */
    snprintf(out, sizeof(out), "%s/guest-b.out", dir);
    g = bar0_guest(vs, 400, 10, 250, 40, out);
    pump(200);
    cr = ctl_request(cs, "frame", 300, 1500, &cfd);
    g_autofree char *st = ask("\n", "connect q0x unix:path=%s stall", p0);
    info("stalled port 0 registration", st);
    pump(900);
    guest_t gb = bar0_result(g, out);
    cms = ctl_result(cr, cfd, rep, sizeof(rep));
    check(gb.rc == 0 && gb.reads == 10 && gb.fails == 0 && gb.max_ms < 250, "P0-06 a port 0 listener registration "
          "whose peer never authenticates: the guest's 10 BAR0 reads answered within 250 ms each (rc %d, %d in time, %d "
          "failed, slowest %.1f ms)", gb.rc, gb.reads, gb.fails, gb.max_ms);
    check(cms >= 0 && cms < 1000 && !strncmp(rep, "ok", 2), "P0-06 the control socket answers meanwhile (%.0f ms: %s)",
          cms, rep);
    g_autofree char *d2 = ask("end\n", "dump");
    check(has(d2, "q0 UpdateMap"), "P0-06 port 0's other listener still served");
    client_stop();
    printf("SUMMARY port0-liveness: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int scenario_no_option(void)
{
    plugin_init();
    host_start(&dplugin, false);
    bool none = true;
    for (int k = 0; k < (int)G_N_ELEMENTS(asked); k++) none = none && asked[k] == 0;
    check(!exists("display1.sock") && !exists("display2.sock") && none,
          "DS-11 without --display-slot-p2p: no slot socket, get_scanout_port never called");
    unsigned g0 = get0_calls;
    produce(1, 0x0000b121, 0, 0, 0, 0);
    check(asked[1] == 0 && get0_calls == g0, "DS-11 frame_ready_port(1) dropped: nothing fetched");
    client_start();
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    produce(0, 0x00a00011, 0, 0, 0, 0);
    g_autofree char *d = ask("end\n", "dump");
    check(has(c0, "w=32 h=24") && has(d, "p0 UpdateMap x=0 y=0 w=32 h=24 px=00a00011"), "DS-11 port 0 served as before");
    client_stop();
    printf("SUMMARY no-option: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int scenario_v4(void)
{
    plugin_init();
    host_start(&dplugin_v4, true);
    check(!exists("display1.sock") && !exists("display2.sock") && asked[1] == 0,
          "DS-12 an ABI-4 plugin (no get_scanout_port): no slot socket, nothing asked");
    client_start();
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    produce(0, 0x00a00021, 0, 0, 0, 0);
    g_autofree char *d = ask("end\n", "dump");
    check(has(c0, "w=32 h=24") && has(d, "p0 UpdateMap x=0 y=0 w=32 h=24 px=00a00021"),
          "DS-12 port 0's listener served as before");
    client_stop();
    printf("SUMMARY abi-4: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* L152 DISP-SLOT-CURSOR-01 */
static int scenario_cursor(void)
{
    plugin_init();
    memset(pc, 0, sizeof(pc)); memset(cur_asked, 0, sizeof(cur_asked)); cur0_calls = 0;
    host_start(&dplugin6, true);
    client_start();
    g_autofree char *c0 = ask("\n", "connect p0 unix:path=%s/port0.sock", dir);
    g_autofree char *c1 = ask("\n", "connect s1 unix:path=%s/display1.sock", dir);
    g_autofree char *c2 = ask("\n", "connect s2 unix:path=%s/display2.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");          /* the registrations' scanouts */
    /* DS-C1 */
    const unsigned a1 = asked[1], g0 = get0_calls;
    pc_set(1, 4, 3, 1, 2, 10, 20, 0x80c0ff00);
    cursor_announce(1, true);
    g_autofree char *d1 = ask("end\n", "dump");
    g_autofree char *e0 = only(d1, "p0"), *e1 = only(d1, "s1"), *e2 = only(d1, "s2");
    info("DS-C1 s1", e1);
    check(has(e1, "CursorDefine w=4 h=3 hx=1 hy=2 n=48 px=80c0ff00\nMouseSet x=11 y=22 on=1\n"),
          "DS-C1 cursor_changed_port(1): display1's listener gets CursorDefine(4, 3, 1, 2, the image) and MouseSet(11, "
          "22, 1)");
    check(!has(e0, "Cursor") && !has(e0, "Mouse") && !has(e2, "Cursor") && !has(e2, "Mouse"),
          "DS-C1 port 0's and display2's listeners get no CursorDefine / MouseSet (%s|%s)", e0, e2);
    check(cur_asked[1] == 1 && asked[1] == a1 && get0_calls == g0 && cur0_calls == 0, "DS-C1 get_cursor_port(1) asked "
          "once (%u); no get_scanout_port (%u), get_scanout or get_cursor (port 0) call: no frame", cur_asked[1],
          asked[1] - a1, cur0_calls);
    /* DS-C2 */
    pc[1].x = 30; pc[1].y = 5;
    cursor_announce(1, true);
    g_autofree char *d2 = ask("end\n", "dump");
    g_autofree char *f1 = only(d2, "s1");
    check(has(f1, "MouseSet x=31 y=7 on=1") && !has(f1, "CursorDefine") && asked[1] == a1,
          "DS-C2 a move: MouseSet(31, 7, 1) only, no CursorDefine, no fetch (%s)", f1);
    /* DS-C3 */
    g_autofree char *c3 = ask("\n", "connect s1b unix:path=%s/display1.sock", dir);
    g_autofree char *d3 = ask("end\n", "dump");
    g_autofree char *h3 = only(d3, "s1b");
    info("DS-C3 s1b", h3);
    check(has(h3, "CursorDefine w=4 h=3 hx=1 hy=2 n=48 px=80c0ff00") && has(h3, "MouseSet x=31 y=7 on=1") &&
          !has(only(d3, "p0"), "Cursor"), "DS-C3 a later listener on display1.sock gets the slot's current cursor at "
          "registration (%s)", h3);
    /* DS-C4 */
    pc[1].img = false; pc[1].serial++;
    cursor_announce(1, true);
    g_autofree char *d4 = ask("end\n", "dump");
    g_autofree char *k1 = only(d4, "s1");
    check(has(k1, "MouseSet x=31 y=7 on=0") && !has(k1, "CursorDefine"), "DS-C4 a new serial without pixels: no "
          "CursorDefine, MouseSet on 0 (nothing presented) (%s)", k1);
    pc_set(1, 2, 2, 0, 0, 40, 41, 0x11223300);
    cursor_announce(1, true);
    g_autofree char *d4b = ask("end\n", "dump");
    g_autofree char *k2 = only(d4b, "s1");
    check(has(k2, "CursorDefine w=2 h=2 hx=0 hy=0 n=16 px=11223300\nMouseSet x=40 y=41 on=1"),
          "DS-C4 a new image: CursorDefine and MouseSet again (%s)", k2);
    /* DS-C5 */
    const unsigned q0 = cur_asked[0], q3 = cur_asked[3];
    cursor_announce(3, false);
#if QDP_ABI_VERSION >= 6
    host_ops.cursor_changed_port(host_ops.host, 0);
    host_ops.cursor_changed_port(host_ops.host, 16);
    host_ops.cursor_changed_port(host_ops.host, UINT32_MAX);
#endif
    pump(60);
    g_autofree char *d5 = ask("end\n", "dump");
    check((!*d5 || !strcmp(d5, "end\n")) && cur_asked[0] == q0 && cur_asked[3] == q3 && cur0_calls == 0,
          "DS-C5 cursor_changed_port(0 / 3 / 16 / UINT32_MAX): nothing to any listener, no get_cursor_port / get_cursor "
          "(%s)", d5);
    pc_set(0, 2, 1, 1, 0, 3, 4, 0x0a0b0c00);
    cursor_announce(0, true);
    g_autofree char *d5b = ask("end\n", "dump");
    g_autofree char *m0 = only(d5b, "p0"), *m1 = only(d5b, "s1"), *m1b = only(d5b, "s1b"), *m2 = only(d5b, "s2");
    check(has(m0, "CursorDefine w=2 h=1 hx=1 hy=0 n=8 px=0a0b0c00\nMouseSet x=4 y=4 on=1") && !*m1 && !*m1b && !*m2 &&
          cur0_calls == 1, "DS-C5 port 0's cursor_changed: port 0's listener only, as before (%s); no slot listener "
          "(%s|%s|%s)", m0, m1, m1b, m2);
    /* DS-C6 */
    const unsigned b1 = cur_asked[1];
    pc[1].x = 50;
    for (int i = 0; i < 5; i++) cursor_announce(1, false);
    pump(60);
    g_autofree char *d6 = ask("end\n", "dump");
    check(cur_asked[1] == b1 + 1 && has(only(d6, "s1"), "MouseSet x=50 y=41 on=1"), "DS-C6 five cursor_changed_port(1) "
          "before the loop ran: one get_cursor_port(1) (%u), one MouseSet", cur_asked[1] - b1);
    (void)c0; (void)c1; (void)c2; (void)c3; (void)d0;
    client_stop();
    printf("SUMMARY cursor: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

/* L152 QC: a qdp v5 plugin on this (v6) host */
static int scenario_abi_compat(void)
{
    plugin_init();
    memset(pc, 0, sizeof(pc)); memset(cur_asked, 0, sizeof(cur_asked)); cur0_calls = 0;
    /* the v5 prefix of the ops (a v5 plugin's whole qdp_device_ops) ends at the page end; the next page is unmapped */
#if QDP_ABI_VERSION >= 6
    const size_t v5_size = offsetof(qdp_device_ops, get_cursor_port);
#else
    const size_t v5_size = sizeof(qdp_device_ops);
#endif
    const size_t pg = (size_t)sysconf(_SC_PAGESIZE);
    uint8_t *m = mmap(NULL, 2 * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED || mprotect(m + pg, pg, PROT_NONE) < 0) { perror("mmap"); return 2; }
    qdp_device_ops v5 = dplugin;      /* abi_version 5, get_scanout_port, no cursor */
    v5.get_cursor = d_get_cursor;
    memcpy(m + pg - v5_size, &v5, v5_size);
    const qdp_device_ops *o5 = (const qdp_device_ops *)(m + pg - v5_size);
    host_start(o5, true);
    check(abi == 5 && exists("display1.sock") && exists("display2.sock"), "QC-01 a v5 plugin (its qdp_device_ops ends "
          "at get_scanout_port, the next page unmapped) adopted: ABI %u, its slots exported", abi);
#if QDP_ABI_VERSION >= 6
    check(v6.get_cursor_port == NULL, "QC-01 no v6 member read from it (get_cursor_port not adopted)");
#endif
    client_start();
    g_autofree char *c1 = ask("\n", "connect s1 unix:path=%s/display1.sock", dir);
    g_autofree char *d0 = ask("end\n", "dump");
    produce(1, 0x0000b131, 0, 0, 0, 0);
#if QDP_ABI_VERSION >= 6
    host_ops.cursor_changed_port(host_ops.host, 1);   /* what a v5 plugin cannot call: here it must read nothing */
#endif
    pump(60);
    g_autofree char *d1 = ask("end\n", "dump");
    g_autofree char *e1 = only(d1, "s1");
    check(has(e1, "px=0000b131") && !has(e1, "Cursor") && !has(e1, "Mouse"), "QC-01 its frames delivered to the slot "
          "listener (%s), no cursor sent", e1);
    client_stop();
    /* QC-02 */
#if QDP_ABI_VERSION >= 6
    check(host_ops.size == sizeof(qdp_host_ops) && QDP_HOST_OPS_HAS_FRAME_READY_PORT(&host_ops) &&
          QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(&host_ops), "QC-02 this host's services cover frame_ready_port (a v5 "
          "plugin's check) and cursor_changed_port (size %u)", host_ops.size);
#else
    check(false, "QC-02 this host's qdp_host_ops has no cursor_changed_port (qdp ABI %d)", QDP_ABI_VERSION);
#endif
    (void)c1; (void)d0;
    printf("SUMMARY abi-compat: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int run(const char *name, int (*fn)(void))
{
    snprintf(dir, sizeof(dir), "/tmp/display1-slot-test-%d-%s", getpid(), name);
    if (mkdir(dir, 0700) < 0) { perror("mkdir"); return 1; }
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) { setpgid(0, 0); _exit(fn()); }
    setpgid(p, p);
    int st = 0;
    waitpid(p, &st, 0);
    kill(-p, SIGKILL);                 /* R4: what the scenario left (its client, a guest, a request) ends with it */
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd)) {}
    if (!WIFEXITED(st)) printf("FAIL scenario %s: ended by signal %d\n", name, WIFSIGNALED(st) ? WTERMSIG(st) : -1);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

#ifndef D1S_LIB                        /* tools/output-on-demand-test.c includes this file for its client and doubles */
int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 2) {                    /* R4 SC-02 / SC-05: tools/vfu-test-client and the test-v2 plugin */
        snprintf(vfu_client, sizeof(vfu_client), "%s", argv[1]);
        snprintf(vfu_plugin, sizeof(vfu_plugin), "%s", argv[2]);
    }
    static const struct { const char *name; int (*fn)(void); } sc[] = {
        { "slots", scenario_slots }, { "no-option", scenario_no_option }, { "abi4", scenario_v4 },
        { "custody", scenario_custody }, { "liveness", scenario_liveness },
        { "plain-reply", scenario_plain_reply }, { "terminal", scenario_terminal },
        { "orphan-lease", scenario_orphan_lease },
        { "port0", scenario_port0 }, { "port0-liveness", scenario_port0_liveness },
        { "cursor", scenario_cursor }, { "abi-compat", scenario_abi_compat },   /* L152 DISP-SLOT-CURSOR-01 */
    };
    const char *only_one = getenv("DISPLAY1_SLOT_TEST_ONLY");   /* one scenario by name (local reruns) */
    int r = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(sc); i++)
        if (!only_one || !strcmp(only_one, sc[i].name)) r |= run(sc[i].name, sc[i].fn);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
#endif
