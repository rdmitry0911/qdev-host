/* disp-frames-test - L118 U6b-2 DISP-SLOT-SCANOUT-01: the Display1 receiver (disp-frames.c) into the lessee sink.
 *
 * The production disp-frames.c receives from a fake gpu0r slot export: a GDBus peer-to-peer server on a unix socket,
 * run on its own thread and main context, exporting /org/qemu/Display1/Console_0 whose RegisterListener does what
 * qdev-host's --display-p2p server does (qdev-host.c handle_register_listener: the listener connection on the passed
 * socket as authentication server, a Listener proxy and, when its Interfaces name it, a Listener.Unix.Map proxy) and
 * then calls the listener as the test directs, with frames in memfds.  The receiver drives the production kms-sink.c
 * opened by kms_open_lessee on the DRM doubles of tools/kms-lessee-test.c (included: the lessee's view, the master and
 * dma-buf models), whose lessee fd is a pipe that never polls readable (KCT_DEVICE_MEMORY: the main loop never reads
 * the device memory as DRM events; flip completions are delivered by the test, settle()).  No DRM device, gpu0r, GPU or
 * guest: boundary doubles, not panel or E2E evidence.
 *
 * Contract sources (the oracle; not derived from disp-frames.c):
 *   - dbus/dbus-display1.xml (QEMU's org.qemu.Display1): Console.RegisterListener(h) - the listener end of a socket
 *     pair, the display the authentication server on it; Listener.Scanout(u w, u h, u stride, u pixman_format, ay data),
 *     Update(i x, i y, i w, i h, u stride, u pixman_format, ay data), Disable(), CursorDefine(i w, i h, i hot_x,
 *     i hot_y, ay data), MouseSet(i x, i y, i on) (the pointer position); Listener.Unix.Map.ScanoutMap(h memfd,
 *     u offset, u w, u h, u stride, u pixman_format) and UpdateMap(i x, i y, i w, i h); Listener.Interfaces lists the
 *     extra interfaces implemented;
 *   - qdev-host.c (handle_register_listener, listener_send_scanout, listener_send_update): the server's sequence
 *     (ScanoutMap then UpdateMap of the whole slot; a new ScanoutMap per slot flip; inline Scanout + Update when the
 *     listener has no Unix.Map), x8r8g8b8 = 0x20020888 (qdp.h);
 *   - the U6b-2 brief: frames to the lessee sink (copy and zero-copy), Disable turns the output off, a connection that
 *     is absent or lost is retried bounded and paced;
 *   - kms-lessee-test.c's DRM and dma-buf oracle for what the sink then does on the leased CRTC; lane L123
 *     KMS-ZC-CACHE-01 R2 (qdev-host 67e0b33): the writer brackets its CPU writes - the gpu0r's plugin its slots before it
 *     publishes them, the sink its own buffers; the receiver writes no scanout buffer (its mapping is read-only, its
 *     inline copy is the sink's source, not a scanned buffer) and syncs nothing.
 *
 *   DR-01 an absent socket: no registration, paced attempts (DFRAMES_RETRY_FAST_MS); once the server exists the
 *         Listener is registered with Unix.Map
 *   DR-02 ScanoutMap of a slot of an exact mode: zero-copy of that memfd range on the leased CRTC, no sync of the
 *         received slot (its producer bracketed it); UpdateMap answered; ScanoutMap of the next slot: flipped to it
 *   DR-03 ScanoutMap with zero-copy off: the mapped slot copied (centered in the preferred mode); UpdateMap of a
 *         rectangle copies the changed pixels
 *   DR-04 inline Scanout and Update: the frame and the changed rectangle shown; the sink's copies into its own buffers
 *         bracketed
 *   DR-05 the cursor: CursorDefine + MouseSet on the leased CRTC's cursor plane, the hotspot at the pointer
 *   DR-06 Disable: copy - lit black; zero-copy - CRTC off, imports released
 *   DR-07 an unsupported format, a slot beyond its memfd: org.qemu.Display1.Error.Invalid, the output off
 *   DR-08 the listener connection closed by the server, then the server gone and back: registered again, paced
 *   DR-09 dframes_free: the listener connection closed; free during a pending attempt is safe; no master calls
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define KCT_DEVICE_MEMORY 1
#define KL_LIB 1
#include "kms-lessee-test.c"
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include "dbus/dbus-display1.h"
#include "disp-frames.h"

#define LISTENER_PATH "/org/qemu/Display1/Listener"
#define X8R8G8B8 0x20020888u

/* ------------------------------------------------------------------ the fake gpu0r slot export (its own thread) */
static struct {
    GMainContext *ctx;
    GMainLoop *loop;
    GThread *th;
    char path[300];
    GDBusServer *srv;                     /* server thread only */
    GPtrArray *conns;                     /* the console connections and their console skeletons */
    GDBusConnection *lconn;               /* the last registered listener connection */
    QemuDBusDisplay1Listener *proxy;
    QemuDBusDisplay1ListenerUnixMap *map;
    gint registered, can_map, closed;     /* atomics read by the main thread */
} S;
/* one action at a time, run on the server thread; the main thread iterates its own context until done */
typedef enum { A_START, A_STOP, A_SCANOUT_MAP, A_UPDATE_MAP, A_SCANOUT, A_UPDATE, A_DISABLE, A_CURSOR, A_MOUSE,
               A_CLOSE_LISTENER } act_kind_t;
static struct {
    act_kind_t kind;
    int fd; uint32_t off, w, h, stride, fmt; int x, y, on;
    GBytes *data;
    gint done;
    bool ok;
    char err[256];
} ACT;

static void s_listener_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    g_atomic_int_inc(&S.closed);
}
static gboolean s_register(QemuDBusDisplay1Console *o, GDBusMethodInvocation *inv, GUnixFDList *fdl, GVariant *h,
                           gpointer data)
{
    GError *err = NULL;
    int fd = g_unix_fd_list_get(fdl, g_variant_get_handle(h), &err);
    if (fd < 0) { g_dbus_method_invocation_return_gerror(inv, err); g_error_free(err); return TRUE; }
    GSocket *sock = g_socket_new_from_fd(fd, &err);
    if (!sock) { close(fd); g_dbus_method_invocation_return_gerror(inv, err); g_error_free(err); return TRUE; }
    GSocketConnection *sc = g_socket_connection_factory_create_connection(sock);
    g_object_unref(sock);
    qemu_dbus_display1_console_complete_register_listener(o, inv, NULL);
    gchar *guid = g_dbus_generate_guid();
    GDBusConnection *conn = g_dbus_connection_new_sync(G_IO_STREAM(sc), guid, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER,
                                                       NULL, NULL, &err);
    g_free(guid);
    g_object_unref(sc);
    if (!conn) { fprintf(stderr, "fake server: listener connection: %s\n", err->message); g_error_free(err); return TRUE; }
    QemuDBusDisplay1Listener *proxy = qemu_dbus_display1_listener_proxy_new_sync(conn, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START,
                                                                                  NULL, LISTENER_PATH, NULL, &err);
    if (!proxy) { fprintf(stderr, "fake server: listener proxy: %s\n", err->message); g_error_free(err); g_object_unref(conn); return TRUE; }
    QemuDBusDisplay1ListenerUnixMap *map = NULL;
    const gchar *const *ifaces = qemu_dbus_display1_listener_get_interfaces(proxy);
    if (ifaces && g_strv_contains(ifaces, "org.qemu.Display1.Listener.Unix.Map"))
        map = qemu_dbus_display1_listener_unix_map_proxy_new_sync(conn, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, NULL,
                                                                   LISTENER_PATH, NULL, &err);
    if (err) { g_error_free(err); err = NULL; }
    g_signal_connect(conn, "closed", G_CALLBACK(s_listener_closed), NULL);
    g_clear_object(&S.map); g_clear_object(&S.proxy); g_clear_object(&S.lconn);
    S.lconn = conn; S.proxy = proxy; S.map = map;
    g_atomic_int_set(&S.can_map, map != NULL);
    g_atomic_int_inc(&S.registered);
    return TRUE;
}
static gboolean s_new_connection(GDBusServer *srv, GDBusConnection *conn, gpointer data)
{
    QemuDBusDisplay1Console *con = qemu_dbus_display1_console_skeleton_new();
    g_signal_connect(con, "handle-register-listener", G_CALLBACK(s_register), NULL);
    GError *err = NULL;
    if (!g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(con), conn, "/org/qemu/Display1/Console_0", &err)) {
        fprintf(stderr, "fake server: export: %s\n", err->message); g_error_free(err);
    }
    g_ptr_array_add(S.conns, g_object_ref(conn));
    g_ptr_array_add(S.conns, con);
    return TRUE;
}
static void s_fail(GError *err) { ACT.ok = false; snprintf(ACT.err, sizeof(ACT.err), "%s", err ? err->message : "?"); }
static gboolean s_act(gpointer data)
{
    GError *err = NULL;
    ACT.ok = true; ACT.err[0] = 0;
    switch (ACT.kind) {
    case A_START: {
        unlink(S.path);
        gchar *addr = g_strdup_printf("unix:path=%s", S.path), *guid = g_dbus_generate_guid();
        S.srv = g_dbus_server_new_sync(addr, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &err);
        g_free(addr); g_free(guid);
        if (!S.srv) { s_fail(err); break; }
        g_signal_connect(S.srv, "new-connection", G_CALLBACK(s_new_connection), NULL);
        g_dbus_server_start(S.srv);
        break;
    }
    case A_STOP:
        if (S.srv) { g_dbus_server_stop(S.srv); g_clear_object(&S.srv); }
        for (guint i = 0; i < S.conns->len; i += 2) g_dbus_connection_close_sync(g_ptr_array_index(S.conns, i), NULL, NULL);
        g_ptr_array_set_size(S.conns, 0);
        if (S.lconn) g_dbus_connection_close_sync(S.lconn, NULL, NULL);
        g_clear_object(&S.map); g_clear_object(&S.proxy); g_clear_object(&S.lconn);
        unlink(S.path);
        break;
    case A_CLOSE_LISTENER:
        if (S.lconn) g_dbus_connection_close_sync(S.lconn, NULL, NULL);
        g_clear_object(&S.map); g_clear_object(&S.proxy); g_clear_object(&S.lconn);
        break;
    case A_SCANOUT_MAP: {
        GUnixFDList *fds = g_unix_fd_list_new();
        g_unix_fd_list_append(fds, ACT.fd, NULL);
        if (!S.map || !qemu_dbus_display1_listener_unix_map_call_scanout_map_sync(S.map, g_variant_new_handle(0), ACT.off,
                ACT.w, ACT.h, ACT.stride, ACT.fmt, G_DBUS_CALL_FLAGS_NONE, 5000, fds, NULL, NULL, &err))
            s_fail(err);
        g_object_unref(fds);
        break;
    }
    case A_UPDATE_MAP:
        if (!S.map || !qemu_dbus_display1_listener_unix_map_call_update_map_sync(S.map, ACT.x, ACT.y, (gint)ACT.w, (gint)ACT.h,
                G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_SCANOUT:
        if (!S.proxy || !qemu_dbus_display1_listener_call_scanout_sync(S.proxy, ACT.w, ACT.h, ACT.stride, ACT.fmt,
                g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, ACT.data, TRUE), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_UPDATE:
        if (!S.proxy || !qemu_dbus_display1_listener_call_update_sync(S.proxy, ACT.x, ACT.y, (gint)ACT.w, (gint)ACT.h, ACT.stride,
                ACT.fmt, g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, ACT.data, TRUE), G_DBUS_CALL_FLAGS_NONE, 5000,
                NULL, &err))
            s_fail(err);
        break;
    case A_DISABLE:
        if (!S.proxy || !qemu_dbus_display1_listener_call_disable_sync(S.proxy, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_CURSOR:
        if (!S.proxy || !qemu_dbus_display1_listener_call_cursor_define_sync(S.proxy, (gint)ACT.w, (gint)ACT.h, ACT.x, ACT.y,
                g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, ACT.data, TRUE), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_MOUSE:
        if (!S.proxy || !qemu_dbus_display1_listener_call_mouse_set_sync(S.proxy, ACT.x, ACT.y, ACT.on, G_DBUS_CALL_FLAGS_NONE,
                5000, NULL, &err))
            s_fail(err);
        break;
    }
    if (err) {
        gchar *remote = g_dbus_error_get_remote_error(err);
        if (remote) snprintf(ACT.err, sizeof(ACT.err), "%s", remote);
        g_free(remote);
        g_error_free(err);
    }
    g_atomic_int_set(&ACT.done, 1);
    return G_SOURCE_REMOVE;
}
static gpointer s_thread(gpointer p)
{
    g_main_context_push_thread_default(S.ctx);
    g_main_loop_run(S.loop);
    g_main_context_pop_thread_default(S.ctx);
    return NULL;
}

/* ------------------------------------------------------------------ the main thread (the receiver's context) */
static double now_ms(void) { return g_get_monotonic_time() / 1000.0; }
static int i_registered(void) { return g_atomic_int_get(&S.registered); }
/* iterate the receiver's context until cond or ms passed */
static bool run_until(bool (*cond)(void), double ms)
{
    double end = now_ms() + ms;
    while (!cond()) {
        if (now_ms() > end) return false;
        while (g_main_context_iteration(NULL, FALSE)) {}
        g_usleep(1000);
    }
    return true;
}
static void run_for(double ms)
{
    double end = now_ms() + ms;
    while (now_ms() < end) { while (g_main_context_iteration(NULL, FALSE)) {} g_usleep(1000); }
}
static bool a_done(void) { return g_atomic_int_get(&ACT.done) != 0; }
static bool act(act_kind_t kind)
{
    ACT.kind = kind;
    g_atomic_int_set(&ACT.done, 0);
    g_main_context_invoke(S.ctx, s_act, NULL);
    if (!run_until(a_done, 8000)) { snprintf(ACT.err, sizeof(ACT.err), "action %d never completed", kind); return false; }
    if (ACT.data) { g_bytes_unref(ACT.data); ACT.data = NULL; }
    return ACT.ok;
}
static bool scanout_map(int fd, uint32_t off, uint32_t w, uint32_t h, uint32_t stride, uint32_t fmt)
{
    ACT.fd = fd; ACT.off = off; ACT.w = w; ACT.h = h; ACT.stride = stride; ACT.fmt = fmt;
    return act(A_SCANOUT_MAP);
}
static bool update_map(int x, int y, uint32_t w, uint32_t h) { ACT.x = x; ACT.y = y; ACT.w = w; ACT.h = h; return act(A_UPDATE_MAP); }

static int reg_target;
static bool reg_reached(void) { return i_registered() >= reg_target; }
static bool wait_registered(int n, double ms) { reg_target = n; return run_until(reg_reached, ms); }
static int closed_target;
static bool closed_reached(void) { return g_atomic_int_get(&S.closed) >= closed_target; }

/* the guest frames: a memfd the producer writes through its own mapping (sealable, as the plugin's) */
static int fmem = -1;
static uint8_t *fmap;
static void put_src(uint32_t off, uint32_t stride)    /* src (SW x SH) into the memfd at off */
{
    for (uint32_t y = 0; y < SH; y++) memcpy(fmap + off + (size_t)y * stride, src + (size_t)y * SW, (size_t)SW * 4);
}
/* which memfd offset the scanned zero-copy fb imports (kms-lessee-test.c's model), -1 none */
static int64_t scanned_offset(void)
{
    if (T.scan_fb < 2000 || T.scan_fb >= 3000) return -1;
    for (int g = L.ngem - 1; g >= 0; g--) if (L.gem[g].handle == T.scan_fb - 2000) return (int64_t)L.gem[g].off;
    return -1;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    char dir[] = "/tmp/disp-frames-XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(S.path, sizeof(S.path), "%s/display1.sock", dir);
    S.ctx = g_main_context_new();
    S.loop = g_main_loop_new(S.ctx, FALSE);
    S.conns = g_ptr_array_new_with_free_func(g_object_unref);
    S.th = g_thread_new("fake-gpu0r", s_thread, NULL);
    fmem = memfd_create("disp-frames-test-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fmem < 0 || ftruncate(fmem, 1 << 20) < 0) { perror("frames memfd"); return 2; }
    fmap = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, fmem, 0);
    if (fmap == MAP_FAILED) { perror("frames map"); return 2; }

    kms_t *k = kl_open(true);
    CHECK(k != NULL, "DR-00 fixture: a lessee sink on a pipe fd (%s)", k ? "opened" : strerror(errno));
    if (!k) k = kl_manual();              /* no kms_open_lessee: the sink built by hand, so the receiver is still tested */

    /* DR-01 */
    dframes_t *f = dframes_new(S.path, k, "test");
    double t0 = now_ms();
    run_for(1100);
    unsigned tries = dframes_attempts(f);
    bool none = i_registered() == 0 && !dframes_registered(f);
    act(A_START);
    bool reg = wait_registered(1, 1000);
    double took = now_ms() - t0;
    run_for(50);
    CHECK(none && tries >= 4 && tries <= 6 && reg && dframes_registered(f) && g_atomic_int_get(&S.can_map),
          "DR-01 absent socket: %u attempts in 1.1 s (pace %d ms), not registered (%d); with the server: registered "
          "(%d, %.0f ms from the start) with Unix.Map (%d)", tries, DFRAMES_RETRY_FAST_MS, none, reg, took,
          g_atomic_int_get(&S.can_map));

    /* DR-02 (the producer wrote and bracketed the slots before publishing them: KMS-ZC-CACHE-01 R2) */
    bool m1 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool zc1 = kms_zero_copy(k) && scanned_offset() == 0;
    bool u1 = update_map(0, 0, 48, 32);
    bool m2 = scanout_map(fmem, 65536, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    CHECK(m1 && zc1 && u1 && m2 && kms_zero_copy(k) && scanned_offset() == 65536 && L.zc_commits == 2 &&
          L.slot_syncs == 0 && L.foreign == 0 && L.other_crtc == 0, "DR-02 ScanoutMap: zero-copy of offset 0 (%d), "
          "UpdateMap (%d), the next slot flipped (offset %lld); %d commits; no sync of the received slots by the receiver "
          "or the sink (%d); %s", zc1, u1, (long long)scanned_offset(), L.zc_commits, L.slot_syncs, ACT.err);

    /* DR-03 */
    kms_set_allow_zero_copy(k, false);
    SW = 64; SH = 48; fill_src(0x123456);
    put_src(131072, 64 * 4);
    bool m3 = scanout_map(fmem, 131072, 64, 48, 64 * 4, X8R8G8B8);
    settle(k);
    bool shown3 = !kms_zero_copy(k) && scan_handle() != 0 && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    for (uint32_t y = 7; y < 17; y++) for (uint32_t x = 5; x < 15; x++) src[y * SW + x] = 0xff00ff;
    put_src(131072, 64 * 4);
    bool u3 = update_map(5, 7, 10, 10);
    settle(k);
    CHECK(m3 && shown3 && u3 && frame_diff(k, NULL, 0, 0, 0, 0) == 0, "DR-03 ScanoutMap, zero-copy off: the slot copied "
          "centered (%d); UpdateMap of a rectangle shows it (%d differing pixels); %s", shown3,
          frame_diff(k, NULL, 0, 0, 0, 0), ACT.err);

    /* DR-04 */
    fill_src(0x777777);
    ACT.w = 64; ACT.h = 48; ACT.stride = 64 * 4; ACT.fmt = X8R8G8B8; ACT.data = g_bytes_new(src, sizeof(uint32_t) * 64 * 48);
    bool s4 = act(A_SCANOUT);
    settle(k);
    bool shown4 = frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    uint32_t rect[8 * 6];
    for (uint32_t y = 0; y < 6; y++) for (uint32_t x = 0; x < 8; x++) {
        rect[y * 8 + x] = 0x00abcdef ^ (x * 3 + y * 5);
        src[(4 + y) * SW + 3 + x] = rect[y * 8 + x];
    }
    ACT.x = 3; ACT.y = 4; ACT.w = 8; ACT.h = 6; ACT.stride = 8 * 4; ACT.fmt = X8R8G8B8; ACT.data = g_bytes_new(rect, sizeof(rect));
    bool u4 = act(A_UPDATE);
    settle(k);
    CHECK(s4 && shown4 && u4 && frame_diff(k, NULL, 0, 0, 0, 0) == 0 && L.dumb_commits > 0 && L.outside == 0 &&
          L.open_at_commit == 0, "DR-04 inline Scanout shown (%d), Update of a rectangle shown (%d differing pixels); the "
          "sink's copies into its buffers bracketed (outside %d, open at a commit %d, of %d commits); %s", shown4,
          frame_diff(k, NULL, 0, 0, 0, 0), L.outside, L.open_at_commit, L.dumb_commits, ACT.err);

    /* DR-05 */
    make_A();
    ACT.w = 16; ACT.h = 16; ACT.x = 1; ACT.y = 1; ACT.data = g_bytes_new(A, sizeof(A));   /* kms-cursor-test.c's image A */
    bool c5 = act(A_CURSOR);
    ACT.x = 10; ACT.y = 12; ACT.on = 1;
    bool p5 = act(A_MOUSE);
    CHECK(c5 && p5 && T.n_setcursor2 >= 1 && T.s2_crtc == KL_CRTC && T.bound != 0 && T.mx == k->ox + 9 &&
          T.my == k->oy + 11, "DR-05 CursorDefine + MouseSet(10, 12): the plane of CRTC %u (bound %u), placed at %d,%d "
          "(want %d,%d); %s", T.s2_crtc, T.bound, T.mx, T.my, k->ox + 9, k->oy + 11, ACT.err);

    /* DR-06 */
    bool d6 = act(A_DISABLE);
    settle(k);
    bool black = scan_handle() != 0 && front_lit(k) == 0;
    kms_set_allow_zero_copy(k, true);
    bool m6 =scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool zc6 = kms_zero_copy(k);
    int offs = L.offs;
    bool d6b = act(A_DISABLE);
    settle(k);
    CHECK(d6 && black && m6 && zc6 && d6b && L.offs == offs + 1 && T.scan_fb == 0 && T.zc_live == 0,
          "DR-06 Disable: copy lit black (%d); zero-copy (%d): CRTC off (%d), imports released (%d live); %s", black, zc6,
          L.offs - offs, T.zc_live, ACT.err);

    /* DR-07 */
    scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool lit7 = T.scan_fb != 0;
    bool bad_fmt = scanout_map(fmem, 0, 48, 32, 48 * 4, 0x20020565u);
    char err1[256];
    snprintf(err1, sizeof(err1), "%s", ACT.err);
    bool off7 = T.scan_fb == 0;
    scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool beyond = scanout_map(fmem, (1 << 20) - 4096, 48, 32, 48 * 4, X8R8G8B8);
    CHECK(lit7 && !bad_fmt && strstr(err1, "org.qemu.Display1.Error.Invalid") && off7 && !beyond &&
          strstr(ACT.err, "org.qemu.Display1.Error.Invalid") && T.scan_fb == 0, "DR-07 an unsupported format (%s) and a "
          "slot beyond its memfd (%s): Invalid, the output off (%d, %d)", err1, ACT.err, off7, T.scan_fb == 0);

    /* DR-08 */
    int before = i_registered();
    act(A_CLOSE_LISTENER);
    bool again = wait_registered(before + 1, 1500);
    unsigned tries_before = dframes_attempts(f);
    act(A_STOP);
    run_for(600);
    unsigned tries8 = dframes_attempts(f) - tries_before;
    bool lost = !dframes_registered(f);
    act(A_START);
    bool back = wait_registered(before + 2, 1500);
    run_for(50);
    CHECK(again && lost && tries8 >= 2 && back && dframes_registered(f), "DR-08 the listener connection closed: "
          "registered again (%d); the server gone (%d) and back: registered again (%d), %u attempts", again, lost, back,
          tries8);

    /* DR-09 */
    int closed0 = g_atomic_int_get(&S.closed);
    dframes_free(f);
    closed_target = closed0 + 1;
    bool closed = run_until(closed_reached, 1000);
    dframes_t *g = dframes_new(S.path, k, "test-free");
    dframes_free(g);                       /* an attempt in flight */
    act(A_STOP);
    dframes_t *h = dframes_new(S.path, k, "test-absent");
    run_for(30);
    dframes_free(h);
    run_for(300);
    CHECK(closed && L.set_master == 0 && L.drop_master == 0 && L.foreign == 0, "DR-09 dframes_free: the listener "
          "connection closed (%d); free during an attempt and with no server: no crash; no master calls (%d, %d), "
          "other files %d", closed, L.set_master, L.drop_master, L.foreign);

    kl_done(k);
    g_main_loop_quit(S.loop);
    g_thread_join(S.th);
    unlink(S.path);
    rmdir(dir);
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
