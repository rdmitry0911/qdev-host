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
 *  - org.qemu.Display1 (QEMU ui/dbus-display1.xml = dbus/dbus-display1.xml): VM.ConsoleIDs, Console Head / Width /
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
 * Boundary doubles: the plugin and the Display1 client; no device, guest, QEMU, GPU or monitor: not E2E evidence.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
#include "qdev-host.c"
#undef main
#include <sys/stat.h>
#include <sys/wait.h>
#include <poll.h>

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
typedef struct { int fd; uint32_t w, h; int front; bool enabled; uint32_t value; uint64_t seq; } pport_t;
static pport_t pp[3];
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
static bool d_get_scanout(void *c, qdp_scanout *out) { (void)c; get0_calls++; return p_out(&pp[0], out); }
static bool d_get_scanout_port(void *c, uint32_t port, qdp_scanout *out)
{
    (void)c;
    if (port < G_N_ELEMENTS(asked)) asked[port]++;
    memset(out, 0, sizeof(*out));
    if (port == 0 || port >= 3) return false;
    return p_out(&pp[port], out);
}
static int d_ui_info(void *c, const qdp_ui_info *i) { (void)c; (void)i; ui_info_calls++; return 0; }
static const qdp_device_ops dplugin = {
    .abi_version = 5, .name = "slot-double", .version = "test", .get_scanout = d_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2, .ui_info = d_ui_info, .get_scanout_port = d_get_scanout_port,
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
    int buf = p->front ^ 1;
    p_fill(p, buf, v);
    p->front = buf;
    qdp_frame_info f = { .seq = ++p->seq, .x = x, .y = y, .w = w, .h = h };
    if (port == 0) host_ops.frame_ready(host_ops.host, &f);
    else if (host_ops.size >= offsetof(qdp_host_ops, frame_ready_port) + sizeof(void *) && host_ops.frame_ready_port)
        host_ops.frame_ready_port(host_ops.host, port, &f);
    pump(60);
}

/* ------------------------------------------------------------------ the Display1 client (child process) */
typedef struct {
    char label[16];
    GDBusConnection *c, *lc;
    QemuDBusDisplay1Console *con;
    uint8_t *base; size_t len; uint32_t delta, stride;
} cli_t;
static cli_t cl[4];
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
    if (!strcmp(method, "ScanoutMap")) {
        gint32 h; guint32 off, w, hh, stride, fmt;
        g_variant_get(p, "(huuuuu)", &h, &off, &w, &hh, &stride, &fmt);
        GUnixFDList *fl = g_dbus_message_get_unix_fd_list(g_dbus_method_invocation_get_message(inv));
        int fd = fl ? g_unix_fd_list_get(fl, h, NULL) : -1;
        if (c->base) munmap(c->base, c->len);
        c->base = NULL;
        if (fd >= 0) {
            size_t al = off & ~(size_t)(sysconf(_SC_PAGESIZE) - 1);
            c->len = (off - al) + (size_t)stride * hh;
            void *m = mmap(NULL, c->len, PROT_READ, MAP_SHARED, fd, (off_t)al);
            if (m != MAP_FAILED) { c->base = m; c->delta = off - al; c->stride = stride; }
            close(fd);
        }
        ev(c, "ScanoutMap off=%u w=%u h=%u stride=%u fmt=0x%x px=%08x", off, w, hh, stride, fmt, px_at(c, 0, 0));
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
    } else {
        ev(c, "%s", method);
    }
    g_dbus_method_invocation_return_value(inv, NULL);
}
static GVariant *on_get(GDBusConnection *conn, const gchar *sender, const gchar *path, const gchar *iface,
                        const gchar *prop, GError **err, gpointer data)
{
    static const char *const map_iface[] = { "org.qemu.Display1.Listener.Unix.Map", NULL };
    if (!strcmp(prop, "Interfaces")) return g_variant_new_strv(map_iface, -1);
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
static void cli_connect(const char *label, const char *addr)
{
    g_autoptr(GError) err = NULL;
    cli_t *c = &cl[ncl];
    snprintf(c->label, sizeof(c->label), "%s", label);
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
    if (n == 3 && !strcmp(argv[0], "connect")) {
        cli_connect(argv[1], argv[2]);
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
            while (g_main_context_iteration(NULL, FALSE)) {}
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
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_unix_fd_add(fd, G_IO_IN | G_IO_HUP, cli_in, NULL);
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
        if (pp[k].fd < 0 || ftruncate(pp[k].fd, 2 * PSLOT) < 0) { perror("memfd"); exit(2); }
        pp[k].w = W[k]; pp[k].h = H[k]; pp[k].front = 0; pp[k].enabled = true; pp[k].seq = 0;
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

static int run(const char *name, int (*fn)(void))
{
    snprintf(dir, sizeof(dir), "/tmp/display1-slot-test-%d-%s", getpid(), name);
    if (mkdir(dir, 0700) < 0) { perror("mkdir"); return 1; }
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) _exit(fn());
    int st = 0;
    waitpid(p, &st, 0);
    char cmd[400];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    if (system(cmd)) {}
    if (!WIFEXITED(st)) printf("FAIL scenario %s: ended by signal %d\n", name, WIFSIGNALED(st) ? WTERMSIG(st) : -1);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    int r = 0;
    r |= run("slots", scenario_slots);
    r |= run("no-option", scenario_no_option);
    r |= run("abi4", scenario_v4);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
