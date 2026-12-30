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
 *   - dbus/qdev-display1.xml (org.qemu.Display1): Console.RegisterListener(h) - the listener end of a socket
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
 *   DR-06 Disable: copy - CRTC off (L178); zero-copy - CRTC off, imports released
 *   DR-07 an unsupported format, a slot beyond its memfd: org.qemu.Display1.Error.Invalid, the output off
 *   DR-08 the listener connection closed by the server, then the server gone and back: registered again, paced
 *   DR-09 dframes_free: the listener connection closed; free during a pending attempt is safe; no master calls
 *   DR-10 L177 D1-RECV-STATS (behaviour-neutral diagnostic; disp-frames.h dframes_stats, kms-sink.h kms_recv_stats):
 *         (a) one MouseSet: handled 1, backlog max 1, received +1, the cursor placed as DR-05; (b) a burst of 5 MouseSet
 *         received while the receiver's context is not iterated: handled 5, backlog max 5, the last one placed;
 *         (c) DR-02's zero-copy slot flip, its ioctl made to take 25 ms: one flip counted, request -> event >= 25 ms
 *         (the submission included).  DR-10 runs with --stats (every receiver and the sink enabled; the other cases too)
 *   DR-11 L177 D1-RECV-STATS, the default run (disabled, as qdev-disp without --stats-interval): the same MouseSet and
 *         burst traffic through the real handlers places the cursor as DR-10 does, with no message filter installed
 *         (-Wl,--wrap=g_dbus_connection_add_filter), no counter, no sink sample and no diagnostic clock read
 *         (kms-cursor-test.c KMS_RS_CLOCK), over the whole run's receivers; with --stats: the filter per connection
 *
 * L118 U6b-2 R4 (the U6b-2 R3 HOLD ruling, finding 2; design analysis/20261208-L118-U6B-R4-NONBLOCKING-CUSTODY-DESIGN.md,
 * GO by the coordinator; the custody rule agreed with L124's panel R2/R3): the receiver's half of the slot custody.  The
 * producer (U6b-1 R4, qdev-host.c slot_custody_fetch_ready / listener_closed) keeps every scanout it sent to a listener
 * that names org.uniqvgpu.SlotCustody1 until FetchReady(generation) - generation = the ScanoutMap and Disable calls sent
 * on that listener connection - or until the listener closes the connection itself.  Oracle (not derived from
 * disp-frames.c): the release is the sink's acknowledged terminal only (kms-sink.c zc_ready -> fetch_ready: a later
 * flip completed, a CRTC off acknowledged, a display exit acknowledged, nothing in flight), never the ScanoutMap reply,
 * an error or a refused off; a connection closed by the receiver releases, so the receiver closes it only once its sink
 * scans nothing of the producer's.
 *   DC-01 the Listener's Interfaces name org.uniqvgpu.SlotCustody1 (with Unix.Map)
 *   DC-02 the ruling's counterexample: A scanned, B's flip pending, C sent while B is pending: no FetchReady for B or C
 *         while either flip is in flight; once C is on screen, FetchReady(C's generation), and only that one
 *   DC-03 the copy path: FetchReady(generation) for a ScanoutMap without a flip to wait for
 *   DC-04 Disable with the zero-copy CRTC off refused: no FetchReady; the off retried (DFRAMES_RETRY_SLOW_MS); once it is
 *         acknowledged, FetchReady(Disable's generation)
 *   DC-05 the console connection lost while a slot of that registration is scanned: the listener connection stays open
 *         (no release) until the next registration's frame is on screen, then it is closed by the receiver
 *   DC-06 dframes_free with the off acknowledged: FetchReady(the last generation) reaches the producer before the close
 *   DC-07 dframes_free with the off refused: no FetchReady and the listener connection is not closed before the caller's
 *         kms_close (the sink's imports and frame buffers removed); closed after it
 * L118 U6b-2 R5 (the U6b-2 R4 HOLD 20261208T060321Z finding 2; the producer is U6b-1 R5, qdev-host b4d0518): for the
 * producer a connection's close is no terminal: it releases that connection's slot only when its output was
 * acknowledged off first - SlotCustody1.Off(its last generation), or FetchReady of a Disable's generation - otherwise
 * the slot stays held (an orphan).  The fake producer classifies each close by the receiver that way.  Oracle: the
 * receiver says Off only from an acknowledged terminal of the sink for that connection (its frames no longer shown:
 * the next registration's frame on screen, or the off acknowledged), never after a refused off.
 *   DC-05 R5 the old listener connection: Off(its last generation), then the close: released, no orphan
 *   DC-06 R5 dframes_free, off acknowledged: Off(the last generation) before the close: released
 *   DC-07 R5 dframes_free, off refused: no Off either (superseded by R6 below for the connection's fate)
 *   DC-07 R6 L177 D-DISP-RELEASE-AFTER-REFUSED-OFF (R2): the connection is kept, held (no FetchReady, no Off),
 *         through the caller's kms_close and lessee fd close, answering a ScanoutMap and an inline Scanout; once the
 *         owning lessor's acknowledged off is reported (dframes_parked_off_acknowledged) Off(the producer's generation:
 *         the inline Scanout counts none) and the close follow: no orphan
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define KCT_DEVICE_MEMORY 1
#define KL_LIB 1
#include "kms-lessee-test.c"
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include "dbus/dbus-display1.h"
#include "disp-frames.h"
/* L177 DC-07 R6: the parked receivers (disp-frames.h), weak - absent before D-DISP-RELEASE-AFTER-REFUSED-OFF */
unsigned dframes_parked(void) __attribute__((weak));
void dframes_parked_off_acknowledged(void) __attribute__((weak));
void dframes_lessee_closed(void) __attribute__((weak));       /* R1 only (lane 6e19c7db), for its RED exposure */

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
    /* U6b-2 R4: the custody side as the producer sees it (atomics read by the main thread) */
    GPtrArray *old;                       /* earlier listener connections, kept open on this side */
    gint custody;                         /* the last registration's Interfaces name SlotCustody1 */
    gint sent_gen;                        /* ScanoutMap + Disable calls sent on the current listener connection */
    gint fr_count, fr_last;               /* FetchReady signals received (any connection), the last generation */
    gint closed_remote;                   /* listener connections closed by the receiver */
    /* U6b-2 R5: as U6b-1 R5's producer (qdev-host.c b4d0518 slot_custody_signal / listener_closed): a connection's close
     * releases its slot only after its output was acknowledged off - Off(its last generation), or FetchReady of the
     * generation of a Disable - else the slot stays held (an orphan).  Per connection (object data, server thread):
     * "sent" its generation, "dis" the generation of its last Disable, "off" the generation acknowledged off */
    gint off_count, off_last;             /* Off signals received (any connection), the last generation */
    gint closed_released, closed_orphan;  /* receiver closes after an acknowledged off / without one */
} S;
/* one action at a time, run on the server thread; the main thread iterates its own context until done */
typedef enum { A_START, A_STOP, A_SCANOUT_MAP, A_UPDATE_MAP, A_SCANOUT, A_UPDATE, A_DISABLE, A_CURSOR, A_MOUSE,
               A_CLOSE_LISTENER, A_CLOSE_CONSOLE, A_MOUSE_BURST } act_kind_t;
static struct {
    act_kind_t kind;
    int fd; uint32_t off, w, h, stride, fmt; int x, y, on;
    GBytes *data;
    gint done;
    bool ok;
    char err[256];
} ACT;

static gint c_get(GDBusConnection *c, const char *k) { return GPOINTER_TO_INT(g_object_get_data(G_OBJECT(c), k)); }
static void c_set(GDBusConnection *c, const char *k, gint v) { g_object_set_data(G_OBJECT(c), k, GINT_TO_POINTER(v)); }
/* a ScanoutMap or Disable sent on the current listener connection: its generation */
static void s_sent(bool disable)
{
    gint g = g_atomic_int_add(&S.sent_gen, 1) + 1;
    c_set(S.lconn, "sent", g);
    if (disable) c_set(S.lconn, "dis", g);
}
static void s_listener_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    if (remote) {
        g_atomic_int_inc(&S.closed_remote);
        /* U6b-2 R5: the producer's view of this close (U6b-1 R5): released only after an acknowledged off */
        if (c_get(c, "sent") == 0 || c_get(c, "off") == c_get(c, "sent")) g_atomic_int_inc(&S.closed_released);
        else g_atomic_int_inc(&S.closed_orphan);
    }
    g_atomic_int_inc(&S.closed);
}
/* U6b-2 R4: org.uniqvgpu.SlotCustody1.FetchReady(u) from the receiver, as U6b-1 R4's producer subscribes to it;
 * R5: and Off(u) (U6b-1 R5): for the connection's current generation, its output acknowledged off */
static void s_fetch_ready(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
                          const gchar *sig, GVariant *p, gpointer data)
{
    if (!g_variant_is_of_type(p, G_VARIANT_TYPE("(u)"))) return;
    guint32 g;
    g_variant_get(p, "(u)", &g);
    const bool cur = (gint)g == c_get(c, "sent");
    if (!strcmp(sig, "Off")) {
        if (cur) c_set(c, "off", (gint)g);
        g_atomic_int_set(&S.off_last, (gint)g);
        g_atomic_int_inc(&S.off_count);
        return;
    }
    if (cur && (gint)g == c_get(c, "dis")) c_set(c, "off", (gint)g);
    g_atomic_int_set(&S.fr_last, (gint)g);
    g_atomic_int_inc(&S.fr_count);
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
    g_dbus_connection_signal_subscribe(conn, NULL, "org.uniqvgpu.SlotCustody1", NULL, LISTENER_PATH, NULL,
                                       G_DBUS_SIGNAL_FLAGS_NONE, s_fetch_ready, NULL, NULL);
    g_clear_object(&S.map); g_clear_object(&S.proxy);
    if (S.lconn) g_ptr_array_add(S.old, S.lconn);   /* not closed from this side: only the receiver closes it */
    S.lconn = conn; S.proxy = proxy; S.map = map;
    g_atomic_int_set(&S.custody, ifaces && g_strv_contains(ifaces, "org.uniqvgpu.SlotCustody1"));
    g_atomic_int_set(&S.sent_gen, 0);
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
        for (guint i = 0; i < S.old->len; i++) g_dbus_connection_close_sync(g_ptr_array_index(S.old, i), NULL, NULL);
        g_ptr_array_set_size(S.old, 0);
        unlink(S.path);
        break;
    case A_CLOSE_CONSOLE:                 /* U6b-2 R4 DC-05: the console connections only; the listener's stays */
        for (guint i = 0; i < S.conns->len; i += 2) g_dbus_connection_close_sync(g_ptr_array_index(S.conns, i), NULL, NULL);
        g_ptr_array_set_size(S.conns, 0);
        break;
    case A_CLOSE_LISTENER:
        if (S.lconn) g_dbus_connection_close_sync(S.lconn, NULL, NULL);
        g_clear_object(&S.map); g_clear_object(&S.proxy); g_clear_object(&S.lconn);
        break;
    case A_SCANOUT_MAP: {
        if (S.map) s_sent(false);                       /* the producer's count: every call sent */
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
        if (S.proxy) s_sent(true);
        if (!S.proxy || !qemu_dbus_display1_listener_call_disable_sync(S.proxy, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_CURSOR:
        if (!S.proxy || !qemu_dbus_display1_listener_call_cursor_define_sync(S.proxy, (gint)ACT.w, (gint)ACT.h, ACT.x, ACT.y,
                g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, ACT.data, TRUE), G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &err))
            s_fail(err);
        break;
    case A_MOUSE_BURST:                   /* L177 D1-RECV-STATS DR-10: ACT.w MouseSet calls, sent without waiting */
        if (!S.proxy) { ACT.ok = false; snprintf(ACT.err, sizeof(ACT.err), "no listener"); break; }
        for (guint i = 0; i < ACT.w; i++)
            qemu_dbus_display1_listener_call_mouse_set(S.proxy, ACT.x + (gint)i, ACT.y, ACT.on, G_DBUS_CALL_FLAGS_NONE, 5000,
                                                       NULL, NULL, NULL);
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
/* U6b-2 R4: the FetchReady signals the fake producer received */
static int fr_count(void) { return g_atomic_int_get(&S.fr_count); }
static int fr_last(void) { return g_atomic_int_get(&S.fr_last); }
static int sent_gen(void) { return g_atomic_int_get(&S.sent_gen); }
static int fr_want, fr_after;
static bool fr_reached(void) { return fr_count() > fr_after && fr_last() == fr_want; }
/* FetchReady(want) received after the count was `after` */
static bool wait_fr(int want, int after, double ms) { fr_want = want; fr_after = after; return run_until(fr_reached, ms); }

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

/* L177 D1-RECV-STATS: the run's mode (--stats: every receiver and the sink with the diagnostic enabled; default: off, as
 * production without --stats-interval) and the receiver's message-filter installs (-Wl,--wrap) */
static bool rs_mode;
static int rs_filter_installs;
guint __real_g_dbus_connection_add_filter(GDBusConnection *c, GDBusMessageFilterFunction fn, gpointer data,
                                          GDestroyNotify destroy);
guint __wrap_g_dbus_connection_add_filter(GDBusConnection *c, GDBusMessageFilterFunction fn, gpointer data,
                                          GDestroyNotify destroy)
{
    g_atomic_int_inc(&rs_filter_installs);
    return __real_g_dbus_connection_add_filter(c, fn, data, destroy);
}
static dframes_t *mkf(const char *path, kms_t *k, const char *tag) { return dframes_new_ex(path, k, tag, rs_mode); }

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    rs_mode = argc > 1 && !strcmp(argv[1], "--stats");
    printf("mode: recv stats %s\n", rs_mode ? "enabled (--stats)" : "disabled (the default)");
    char dir[] = "/tmp/disp-frames-XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    snprintf(S.path, sizeof(S.path), "%s/display1.sock", dir);
    S.ctx = g_main_context_new();
    S.loop = g_main_loop_new(S.ctx, FALSE);
    S.conns = g_ptr_array_new_with_free_func(g_object_unref);
    S.old = g_ptr_array_new_with_free_func(g_object_unref);
    S.th = g_thread_new("fake-gpu0r", s_thread, NULL);
    fmem = memfd_create("disp-frames-test-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fmem < 0 || ftruncate(fmem, 1 << 20) < 0) { perror("frames memfd"); return 2; }
    fmap = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_SHARED, fmem, 0);
    if (fmap == MAP_FAILED) { perror("frames map"); return 2; }

    kms_t *k = kl_open(true);
    CHECK(k != NULL, "DR-00 fixture: a lessee sink on a pipe fd (%s)", k ? "opened" : strerror(errno));
    if (!k) k = kl_manual();              /* no kms_open_lessee: the sink built by hand, so the receiver is still tested */

    /* DR-01 */
    kms_set_recv_stats(k, rs_mode);       /* L177 D1-RECV-STATS: as qdev-disp frames_sync, before any frame */
    dframes_t *f = mkf(S.path, k, "test");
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

    kms_recv_stats(k, NULL, true);        /* L177 D1-RECV-STATS DR-10c: a window from here */
    /* DR-02 (the producer wrote and bracketed the slots before publishing them: KMS-ZC-CACHE-01 R2) */
    bool m1 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool zc1 = kms_zero_copy(k) && scanned_offset() == 0;
    bool u1 = update_map(0, 0, 48, 32);
    kl_flip_delay_ms = 25;                /* L177 D1-RECV-STATS DR-10c: the slot flip's ioctl takes 25 ms */
    bool m2 = scanout_map(fmem, 65536, 48, 32, 48 * 4, X8R8G8B8);
    kl_flip_delay_ms = 0;
    settle(k);
    CHECK(m1 && zc1 && u1 && m2 && kms_zero_copy(k) && scanned_offset() == 65536 && L.zc_commits == 2 &&
          L.slot_syncs == 0 && L.foreign == 0 && L.other_crtc == 0, "DR-02 ScanoutMap: zero-copy of offset 0 (%d), "
          "UpdateMap (%d), the next slot flipped (offset %lld); %d commits; no sync of the received slots by the receiver "
          "or the sink (%d); %s", zc1, u1, (long long)scanned_offset(), L.zc_commits, L.slot_syncs, ACT.err);

    if (rs_mode) {                        /* L177 D1-RECV-STATS DR-10c */
        kms_recv_stats_t r;
        kms_recv_stats(k, &r, true);
        CHECK(r.flips == 1 && r.flip_ms_max >= 25.0 && r.flip_ms_max < 2000.0, "DR-10c DR-02's zero-copy slot flip, its "
              "ioctl 25 ms: 1 flip counted (%llu; the zero-copy entry is a mode set, no flip), request -> event %.2f ms "
              "(want >= 25: the submission included)", (unsigned long long)r.flips, r.flip_ms_max);
    }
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

    /* DR-10 L177 D1-RECV-STATS: the receiver's MouseSet backlog (dframes_stats), counted on arrival by the listener
     * connection's message filter, handled on the receiver's loop.  Oracle: dframes_stats' definition (disp-frames.h);
     * the burst's calls are all received (worker thread) while the receiver's context is not iterated, so the first one
     * handled sees all of them (backlog = the burst, itself included) */
    if (rs_mode) {
        dframes_stats_t m0, m;
        dframes_stats(f, &m0, true);
        ACT.x = 20; ACT.y = 12; ACT.on = 1;
        bool one = act(A_MOUSE);
        dframes_stats(f, &m, true);
        CHECK(one && m.mouse_sets == 1 && m.backlog_max == 1 && m.mouse_received == m0.mouse_received + 1 &&
              T.mx == k->ox + 19 && T.my == k->oy + 11, "DR-10a one MouseSet: handled 1 (%llu), backlog max 1 (%u), "
              "received +1 (%llu -> %llu), placed %d,%d; %s", (unsigned long long)m.mouse_sets, m.backlog_max,
              (unsigned long long)m0.mouse_received, (unsigned long long)m.mouse_received, T.mx, T.my, ACT.err);
        const uint64_t base = m.mouse_received;
        ACT.w = 5; ACT.x = 30; ACT.y = 12; ACT.on = 1; ACT.data = NULL;
        ACT.kind = A_MOUSE_BURST;
        g_atomic_int_set(&ACT.done, 0);
        g_main_context_invoke(S.ctx, s_act, NULL);
        bool sent = false, arrived = false;
        for (int i = 0; i < 4000 && !(sent && arrived); i++) {   /* the receiver's context is NOT iterated here */
            sent = a_done();
            dframes_stats(f, &m, false);
            arrived = m.mouse_received >= base + 5;
            g_usleep(500);
        }
        run_for(200);
        dframes_stats(f, &m, true);
        CHECK(sent && arrived && ACT.ok && m.mouse_sets == 5 && m.backlog_max == 5 && m.mouse_received == base + 5 &&
              T.mx == k->ox + 33 && T.my == k->oy + 11, "DR-10b a burst of 5 received before the loop runs: handled 5 "
              "(%llu), backlog max 5 (%u), received %llu (want %llu); the last placed %d,%d (want %d,%d); %s",
              (unsigned long long)m.mouse_sets, m.backlog_max, (unsigned long long)m.mouse_received,
              (unsigned long long)(base + 5), T.mx, T.my, k->ox + 33, k->oy + 11, ACT.err);
    }

    /* DR-11 L177 D1-RECV-STATS, disabled (the default): the same MouseSet traffic through the real handlers - placed as
     * with the diagnostic, but no message filter, no MouseSet counter, no sink sample and no diagnostic clock read */
    if (!rs_mode) {
        dframes_stats_t m;
        kms_recv_stats_t r;
        ACT.x = 20; ACT.y = 12; ACT.on = 1;
        bool one = act(A_MOUSE);
        bool p1 = T.mx == k->ox + 19 && T.my == k->oy + 11;
        ACT.w = 5; ACT.x = 30; ACT.y = 12; ACT.on = 1; ACT.data = NULL;
        bool burst = act(A_MOUSE_BURST);
        run_for(200);
        dframes_stats(f, &m, false);
        kms_recv_stats(k, &r, false);
        CHECK(one && p1 && burst && T.mx == k->ox + 33 && T.my == k->oy + 11 && g_atomic_int_get(&rs_filter_installs) == 0 &&
              m.mouse_received == 0 && m.mouse_sets == 0 && m.backlog_max == 0 && r.flips == 0 &&
              r.cursor_ioctls[0] == 0 && r.cursor_ioctls[1] == 0 && kct_rs_clock_reads == 0,
              "DR-11 disabled: MouseSet and a burst of 5 placed as enabled (%d, last %d,%d want %d,%d); filter installs %d, "
              "received %llu, handled %llu, backlog %u, flips %llu, cursor ioctls %llu/%llu, diagnostic clock reads %lu "
              "(want all 0); %s", p1, T.mx, T.my, k->ox + 33, k->oy + 11, g_atomic_int_get(&rs_filter_installs),
              (unsigned long long)m.mouse_received, (unsigned long long)m.mouse_sets, m.backlog_max,
              (unsigned long long)r.flips, (unsigned long long)r.cursor_ioctls[0], (unsigned long long)r.cursor_ioctls[1],
              kct_rs_clock_reads, ACT.err);
    } else {
        CHECK(g_atomic_int_get(&rs_filter_installs) >= 1 && kct_rs_clock_reads > 0, "DR-11 enabled: the filter installed "
              "(%d) and the diagnostic clock read (%lu)", g_atomic_int_get(&rs_filter_installs), kct_rs_clock_reads);
    }

    /* DR-06 */
    int offs6 = L.offs;
    bool d6 = act(A_DISABLE);
    settle(k);
    bool off6 = L.offs == offs6 + 1 && T.scan_fb == 0;
    kms_set_allow_zero_copy(k, true);
    bool m6 =scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    bool zc6 = kms_zero_copy(k);
    int offs = L.offs;
    bool d6b = act(A_DISABLE);
    settle(k);
    CHECK(d6 && off6 && m6 && zc6 && d6b && L.offs == offs + 1 && T.scan_fb == 0 && T.zc_live == 0,
          "DR-06 Disable: copy: CRTC off (%d); zero-copy (%d): CRTC off (%d), imports released (%d live); %s", off6, zc6,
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

    /* ---- U6b-2 R4: the receiver's half of the slot custody (DC-01 .. DC-05; DC-06/07 at the teardown) */
    CHECK(g_atomic_int_get(&S.custody), "DC-01 the Listener's Interfaces name org.uniqvgpu.SlotCustody1 (%d)",
          g_atomic_int_get(&S.custody));

    /* DC-02: A scanned; B sent, its flip pending; C sent while B is pending */
    bool a2 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    const int gA = sent_gen();
    bool frA = wait_fr(gA, 0, 1000);
    const int c2 = fr_count();
    bool b2 = scanout_map(fmem, 65536, 48, 32, 48 * 4, X8R8G8B8);
    run_for(100);
    bool noB = fr_count() == c2 && T.nq > 0 && scanned_offset() == 0;
    bool cc2 = scanout_map(fmem, 196608, 48, 32, 48 * 4, X8R8G8B8);
    const int gC = sent_gen();
    run_for(100);
    bool noC = fr_count() == c2;
    deliver_one(k);                       /* B on screen; C's flip is requested */
    run_for(100);
    bool noBC = fr_count() == c2 && scanned_offset() == 65536;
    deliver_one(k);                       /* C on screen */
    bool frC = wait_fr(gC, c2, 1000);
    run_for(50);
    CHECK(a2 && frA && b2 && noB && cc2 && noC && noBC && frC && fr_count() == c2 + 1 && scanned_offset() == 196608,
          "DC-02 A on screen: FetchReady(%d) (%d); B pending: none (%d); C sent while B pending: none (%d); B on screen, "
          "C pending: none (%d); C on screen: FetchReady(%d) (%d, last %d), %d signal(s) after A, offset %lld", gA, frA,
          noB, noC, noBC, gC, frC, fr_last(), fr_count() - c2, (long long)scanned_offset());

    /* DC-03: the copy path */
    kms_set_allow_zero_copy(k, false);
    const int c3 = fr_count();
    bool m3c = scanout_map(fmem, 131072, 64, 48, 64 * 4, X8R8G8B8);
    const int g3 = sent_gen();
    bool fr3 = wait_fr(g3, c3, 1000);
    CHECK(m3c && fr3 && !kms_zero_copy(k), "DC-03 copy path: FetchReady(%d) (%d, last %d)", g3, fr3, fr_last());
    kms_set_allow_zero_copy(k, true);

    /* DC-04: Disable with the zero-copy CRTC off refused, then acknowledged */
    bool m4 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    bool zc4 = kms_zero_copy(k) && wait_fr(sent_gen(), 0, 1000);
    const int c4 = fr_count();
    T.crtc_off_errno = EACCES;
    bool d4 = act(A_DISABLE);
    const int g4 = sent_gen();
    run_for(300);
    bool held4 = fr_count() == c4 && kms_zero_copy(k) && T.scan_fb != 0;
    T.crtc_off_errno = 0;
    bool fr4 = wait_fr(g4, c4, DFRAMES_RETRY_SLOW_MS + 1000);
    CHECK(m4 && zc4 && d4 && held4 && fr4 && T.scan_fb == 0 && !kms_zero_copy(k) && fr_count() == c4 + 1,
          "DC-04 Disable, off refused: no FetchReady, the import scanned (%d); off acknowledged on a retry: "
          "FetchReady(%d) (%d, last %d), CRTC fb %u", held4, g4, fr4, fr_last(), T.scan_fb);

    /* DC-05: the console connection lost while a slot of that registration is scanned */
    bool m5 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    bool fr5a = wait_fr(sent_gen(), 0, 1000);
    const int reg5 = i_registered(), cl5 = g_atomic_int_get(&S.closed), rem5 = g_atomic_int_get(&S.closed_remote);
    const int rel5 = g_atomic_int_get(&S.closed_released), orp5 = g_atomic_int_get(&S.closed_orphan);
    act(A_CLOSE_CONSOLE);
    bool again5 = wait_registered(reg5 + 1, 2000);
    run_for(100);
    bool kept5 = g_atomic_int_get(&S.closed) == cl5 && scanned_offset() == 0;
    const int fc5 = fr_count();
    bool m5b = scanout_map(fmem, 65536, 48, 32, 48 * 4, X8R8G8B8);
    run_for(100);
    bool kept5b = g_atomic_int_get(&S.closed) == cl5;
    deliver_one(k);
    closed_target = cl5 + 1;
    bool closed5 = run_until(closed_reached, 1000);
    bool fr5 = wait_fr(1, fc5, 1000);
    CHECK(m5 && fr5a && again5 && kept5 && m5b && kept5b && closed5 &&
          g_atomic_int_get(&S.closed_remote) == rem5 + 1 && fr5, "DC-05 console lost while slot 0 scanned: registered "
          "again (%d); the old listener connection kept open (%d), also with the new slot's flip pending (%d); closed "
          "by the receiver once it is on screen (%d, by the receiver %d); FetchReady(1) on the new one (%d)", again5,
          kept5, kept5b, closed5, g_atomic_int_get(&S.closed_remote) - rem5, fr5);
    CHECK(closed5 && g_atomic_int_get(&S.closed_released) == rel5 + 1 && g_atomic_int_get(&S.closed_orphan) == orp5,
          "DC-05 R5: the old listener connection got Off(its last generation) before the receiver closed it: the "
          "producer releases it (released %d, orphaned %d)", g_atomic_int_get(&S.closed_released) - rel5,
          g_atomic_int_get(&S.closed_orphan) - orp5);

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

    /* DR-09, with DC-06: a slot on screen, the next one's flip pending, then dframes_free (the off acknowledged) */
    const int b6 = fr_count();             /* a new connection counts its generations from 1 again: an older signal may
                                              carry the same number */
    bool m6c = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    bool fr6a = wait_fr(sent_gen(), b6, 1000);
    bool m6d = scanout_map(fmem, 65536, 48, 32, 48 * 4, X8R8G8B8);
    const int g6 = sent_gen(), o6 = g_atomic_int_get(&S.off_count);
    const int rel6 = g_atomic_int_get(&S.closed_released), orp6 = g_atomic_int_get(&S.closed_orphan);
    int closed0 = g_atomic_int_get(&S.closed);
    dframes_free(f);
    closed_target = closed0 + 1;
    bool closed = run_until(closed_reached, 1000);
    CHECK(m6c && fr6a && m6d && closed && g_atomic_int_get(&S.off_count) == o6 + 1 &&
          g_atomic_int_get(&S.off_last) == g6 && g_atomic_int_get(&S.closed_released) == rel6 + 1 &&
          g_atomic_int_get(&S.closed_orphan) == orp6 && T.scan_fb == 0 && T.zc_live == 0,
          "DC-06 R5 dframes_free, off acknowledged: Off(%d) before the close (%d signal(s), last %d): the producer "
          "releases it (released %d, orphaned %d); CRTC fb %u, %d imports live", g6,
          g_atomic_int_get(&S.off_count) - o6, g_atomic_int_get(&S.off_last),
          g_atomic_int_get(&S.closed_released) - rel6, g_atomic_int_get(&S.closed_orphan) - orp6, T.scan_fb,
          T.zc_live);
    dframes_t *g = mkf(S.path, k, "test-free");
    dframes_free(g);                       /* an attempt in flight */
    act(A_STOP);
    dframes_t *h = mkf(S.path, k, "test-absent");
    run_for(30);
    dframes_free(h);
    run_for(300);
    CHECK(closed && L.set_master == 0 && L.drop_master == 0 && L.foreign == 0, "DR-09 dframes_free: the listener "
          "connection closed (%d); free during an attempt and with no server: no crash; no master calls (%d, %d), "
          "other files %d", closed, L.set_master, L.drop_master, L.foreign);

    /* DC-07: dframes_free with the off refused; the caller's kms_close then removes the sink's imports */
    act(A_START);
    const int r7 = i_registered();
    dframes_t *g7 = mkf(S.path, k, "test-held");
    bool reg7 = wait_registered(r7 + 1, 2000);
    const int b7 = fr_count();             /* as b6 */
    bool m7 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    settle(k);
    bool fr7a = wait_fr(sent_gen(), b7, 1000);
    const int c7 = fr_count(), cl7 = g_atomic_int_get(&S.closed), o7 = g_atomic_int_get(&S.off_count);
    const int orp7 = g_atomic_int_get(&S.closed_orphan);
    T.crtc_off_errno = EACCES;
    dframes_free(g7);
    g_usleep(300 * 1000);                 /* the producer's thread runs; the receiver's context is not iterated */
    bool kept7 = g_atomic_int_get(&S.closed) == cl7 && fr_count() == c7 && T.zc_live > 0;
    kl_done(k);                           /* the caller's lease close: kms_close (its off refused, logged; imports and
                                             fbs removed), then the lessee's fd closed */
    T.crtc_off_errno = 0;
    /* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF (DC-07 R6, R2 QMAC 20261223T182130Z): the refused off sends nothing - no
     * FetchReady, no Off - and neither the caller's kms_close nor the lessee fd's close is an acknowledged off (the
     * kernel's fb removal reports no failed disable): the connection stays parked, held, answering what the producer
     * sends - a ScanoutMap (a generation) and its inline Scanout fallback (none: the producer does not count it) -
     * until the caller holds the owning lessor's acknowledged off (dframes_parked_off_acknowledged); then
     * Off(the producer's generation) and the close: released, no orphan */
    run_for(300);
    bool kept7b = g_atomic_int_get(&S.closed) == cl7 && fr_count() == c7 && g_atomic_int_get(&S.off_count) == o7;
    const int sg7 = sent_gen();
    bool pm7 = scanout_map(fmem, 0, 48, 32, 48 * 4, X8R8G8B8);
    uint32_t px7[16 * 8] = { 0 };
    ACT.w = 16; ACT.h = 8; ACT.stride = 16 * 4; ACT.fmt = X8R8G8B8; ACT.data = g_bytes_new(px7, sizeof(px7));
    bool ps7 = act(A_SCANOUT) && ACT.ok;
    run_for(300);
    bool kept7c = g_atomic_int_get(&S.closed) == cl7 && fr_count() == c7 && g_atomic_int_get(&S.off_count) == o7;
    const unsigned np7 = dframes_parked ? dframes_parked() : 0;
    if (dframes_parked_off_acknowledged) dframes_parked_off_acknowledged();
    else if (dframes_lessee_closed) dframes_lessee_closed();   /* R1's report (6e19c7db): exposes finding 2 there */
    closed_target = cl7 + 1;
    bool closed7 = run_until(closed_reached, 1000);
    CHECK(reg7 && m7 && fr7a && kept7 && kept7b && kept7c && pm7 && ps7 && sent_gen() == sg7 + 1 && fr_count() == c7,
          "DC-07 dframes_free, off refused: no FetchReady, the listener connection open, with no Off, through the "
          "caller's kms_close and lessee fd close (%d, %d) and while it answers a ScanoutMap (%d, generation %d) and an "
          "inline Scanout (%d) (%d); %d FetchReady signal(s)", kept7, kept7b, pm7, sent_gen(), ps7, kept7c,
          fr_count() - c7);
    CHECK(np7 == 1 && closed7 && g_atomic_int_get(&S.off_count) == o7 + 1 && g_atomic_int_get(&S.off_last) == sent_gen()
          && g_atomic_int_get(&S.closed_orphan) == orp7 && (!dframes_parked || dframes_parked() == 0),
          "DC-07 R6: parked %u (expected 1); once the lessor's acknowledged off is reported: Off %d (expected 1) of "
          "generation %d (expected the producer's %d: the inline Scanout counts none) and the close (%d); orphaned %d "
          "(expected 0); parked after it %u", np7, g_atomic_int_get(&S.off_count) - o7, g_atomic_int_get(&S.off_last),
          sent_gen(), closed7, g_atomic_int_get(&S.closed_orphan) - orp7, dframes_parked ? dframes_parked() : 0);
    act(A_STOP);

    g_main_loop_quit(S.loop);
    g_thread_join(S.th);
    unlink(S.path);
    rmdir(dir);
    /* DR-11 (whole run): every receiver of this run, its reconnections and frees included */
    if (!rs_mode)
        CHECK(g_atomic_int_get(&rs_filter_installs) == 0 && kct_rs_clock_reads == 0, "DR-11 disabled, the whole run: filter "
              "installs %d, diagnostic clock reads %lu (want 0, 0)", g_atomic_int_get(&rs_filter_installs), kct_rs_clock_reads);
    else
        CHECK(g_atomic_int_get(&rs_filter_installs) >= 2, "DR-11 enabled, the whole run: a filter per listener connection "
              "(%d installs over the re-registrations)", g_atomic_int_get(&rs_filter_installs));
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
