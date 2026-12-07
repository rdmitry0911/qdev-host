/* disp-frames: the Display1 receiver of a display process's guest display slot (L118 U6b-2); see disp-frames.h.
 *
 * The client side of the protocol qdev-host's --display-p2p server speaks (qdev-host.c handle_register_listener,
 * listener_send_scanout, listener_send_update, listener_send_cursor): a p2p connection (authentication client) to the
 * slot's socket, Console_0.RegisterListener with one end of a socket pair, and on that end a connection (authentication
 * client, the display is the server) exporting the Listener object with Interfaces = [Listener.Unix.Map].
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include "dbus/dbus-display1.h"
#include "disp-frames.h"

#define FLOG(f, fmt, ...) fprintf(stderr, "qdev-disp %s: frames: " fmt "\n", (f)->tag, ##__VA_ARGS__)
#define CONSOLE_PATH "/org/qemu/Display1/Console_0"
#define LISTENER_PATH "/org/qemu/Display1/Listener"
#define ERR_INVALID "org.qemu.Display1.Error.Invalid"
#define MAX_SIDE 16384u
#define MAX_CURSOR 1024

struct dframes {
    int ref;                              /* the owner's and one per async operation in flight */
    bool dead;                            /* dframes_free was called: callbacks only release what they got */
    char *path, *addr, *tag;
    kms_t *k;
    /* the connection: one attempt at a time (gen: callbacks of an older attempt are stale) */
    unsigned gen, attempts;
    GCancellable *cancel;
    guint attempt_timer, retry_src;
    GDBusConnection *conn, *lconn;        /* the console connection; the listener connection */
    int lsock;                            /* our end of the socket pair until the listener connection owns it */
    QemuDBusDisplay1Listener *listener;
    QemuDBusDisplay1ListenerUnixMap *map;
    bool registered;
    gint64 first_fail;                    /* the first failure of this streak (monotonic us), -1 none */
    bool fail_said;
    /* the frames: the mapped memfd of the ScanoutMap slots, or the inline scanout's copy */
    int mfd; dev_t mdev; ino_t mino; size_t msize; uint8_t *mbase;
    uint8_t *buf;
    const uint8_t *pix;                   /* the current scanout's pixels as handed to the sink */
    uint32_t w, h, stride;
    bool on, mapped, invalid_said;
    /* the cursor: the hotspot of the last image, the pointer of the last MouseSet */
    int32_t hot_x, hot_y, px, py;
    bool cvisible;
};

/* ------------------------------------------------------------------ lifetime of the async operations */
typedef struct { dframes_t *f; unsigned gen; } op_t;
static op_t *op_new(dframes_t *f)
{
    op_t *o = g_new(op_t, 1);
    o->f = f; o->gen = f->gen; f->ref++;
    return o;
}
/* the op's receiver (its reference is the caller's to drop) and whether its attempt is still the current one */
static dframes_t *op_take(op_t *o, bool *current)
{
    dframes_t *f = o->f;
    *current = !f->dead && o->gen == f->gen;
    g_free(o);
    return f;
}
static void unref(dframes_t *f)
{
    if (--f->ref) return;
    g_free(f->path); g_free(f->addr); g_free(f->tag);
    g_free(f);
}

/* ------------------------------------------------------------------ the frames */
static bool fmt_ok(guint fmt) { return fmt == DFRAMES_PIXMAN_X8R8G8B8 || fmt == DFRAMES_PIXMAN_A8R8G8B8; }
static bool geometry_ok(guint w, guint h, guint stride)
{
    return w && h && w <= MAX_SIDE && h <= MAX_SIDE && (uint64_t)stride >= (uint64_t)w * 4;
}
static uint64_t bytes_of(guint w, guint h, guint stride) { return (uint64_t)(h - 1) * stride + (uint64_t)w * 4; }
/* the receiver's frame memory (the sink must not point into it any more) */
static void frames_release(dframes_t *f)
{
    if (f->mbase) { munmap(f->mbase, f->msize); f->mbase = NULL; }
    if (f->mfd >= 0) { close(f->mfd); f->mfd = -1; }
    g_free(f->buf); f->buf = NULL;
    f->pix = NULL;
}
/* the sink's scanout off, then the frame memory released */
static void frames_off(dframes_t *f)
{
    kms_scanout(f->k, NULL, 0, 0, 0, false, -1, 0);
    f->on = f->mapped = false;
    frames_release(f);
}
static gboolean invalid(dframes_t *f, GDBusMethodInvocation *inv, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static gboolean invalid(dframes_t *f, GDBusMethodInvocation *inv, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *msg = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    if (!f->invalid_said) FLOG(f, "%s: the output off", msg);
    f->invalid_said = true;
    frames_off(f);
    g_dbus_method_invocation_return_dbus_error(inv, ERR_INVALID, msg);
    g_free(msg);
    return TRUE;
}
/* the rectangle clipped to the scanout; false: nothing left */
static bool clip(const dframes_t *f, gint *x, gint *y, gint *w, gint *h)
{
    int64_t x0 = MAX(*x, 0), y0 = MAX(*y, 0);
    int64_t x1 = MIN((int64_t)*x + *w, (int64_t)f->w), y1 = MIN((int64_t)*y + *h, (int64_t)f->h);
    if (*w <= 0 || *h <= 0 || x1 <= x0 || y1 <= y0) return false;
    *x = (gint)x0; *y = (gint)y0; *w = (gint)(x1 - x0); *h = (gint)(y1 - y0);
    return true;
}

/* ScanoutMap: the slot read-only from the memfd (one mapping per memfd identity), to the sink with the memfd (zero-copy
 * imports the range; the copy path reads the mapping) */
static gboolean on_scanout_map(QemuDBusDisplay1ListenerUnixMap *obj, GDBusMethodInvocation *inv, GUnixFDList *fdl,
                               GVariant *handle, guint offset, guint w, guint h, guint stride, guint fmt, gpointer data)
{
    dframes_t *f = data;
    GError *err = NULL;
    int fd = fdl ? g_unix_fd_list_get(fdl, g_variant_get_handle(handle), &err) : -1;
    if (fd < 0) {
        gboolean r = invalid(f, inv, "ScanoutMap: no descriptor (%s)", err ? err->message : "no fd list");
        g_clear_error(&err);
        return r;
    }
    struct stat st;
    if (!fmt_ok(fmt)) { close(fd); return invalid(f, inv, "ScanoutMap: pixman format 0x%x is not x8r8g8b8/a8r8g8b8", fmt); }
    if (!geometry_ok(w, h, stride)) { close(fd); return invalid(f, inv, "ScanoutMap: %ux%u stride %u", w, h, stride); }
    if (fstat(fd, &st) < 0) { int e = errno; close(fd); return invalid(f, inv, "ScanoutMap: fstat: %s", strerror(e)); }
    if ((uint64_t)offset + bytes_of(w, h, stride) > (uint64_t)st.st_size) {
        close(fd);
        return invalid(f, inv, "ScanoutMap: %ux%u stride %u at offset %u is beyond its memfd (%lld bytes)", w, h, stride,
                       offset, (long long)st.st_size);
    }
    const bool same = f->mbase && st.st_dev == f->mdev && st.st_ino == f->mino && (size_t)st.st_size == f->msize;
    uint8_t *base = f->mbase;
    if (same) {
        close(fd);                        /* the kept descriptor is the same file */
    } else {
        base = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0);
        if (base == MAP_FAILED) { int e = errno; close(fd); return invalid(f, inv, "ScanoutMap: mmap: %s", strerror(e)); }
    }
    const uint8_t *pix = base + offset;
    kms_scanout(f->k, pix, w, h, stride, true, same ? f->mfd : fd, offset);
    if (!same) {                          /* the sink scans the new one: the old mapping and descriptor go */
        if (f->mbase) munmap(f->mbase, f->msize);
        if (f->mfd >= 0) close(f->mfd);
        f->mfd = fd; f->mdev = st.st_dev; f->mino = st.st_ino; f->msize = (size_t)st.st_size; f->mbase = base;
    }
    g_free(f->buf); f->buf = NULL;        /* an inline scanout before it is no longer the sink's */
    f->pix = pix; f->w = w; f->h = h; f->stride = stride;
    f->on = f->mapped = true; f->invalid_said = false;
    qemu_dbus_display1_listener_unix_map_complete_scanout_map(obj, inv, NULL);
    return TRUE;
}
static gboolean on_update_map(QemuDBusDisplay1ListenerUnixMap *obj, GDBusMethodInvocation *inv, gint x, gint y, gint w,
                              gint h, gpointer data)
{
    dframes_t *f = data;
    if (f->on && f->mapped && clip(f, &x, &y, &w, &h)) kms_update(f->k, f->pix, f->stride, x, y, w, h);
    qemu_dbus_display1_listener_unix_map_complete_update_map(obj, inv);
    return TRUE;
}
/* Scanout: the pixels copied into the receiver's buffer (the sink's copy path) */
static gboolean on_scanout(QemuDBusDisplay1Listener *obj, GDBusMethodInvocation *inv, guint w, guint h, guint stride,
                           guint fmt, GVariant *pixels, gpointer data)
{
    dframes_t *f = data;
    gsize n = 0;
    const guint8 *p = g_variant_get_fixed_array(pixels, &n, 1);
    if (!fmt_ok(fmt)) return invalid(f, inv, "Scanout: pixman format 0x%x is not x8r8g8b8/a8r8g8b8", fmt);
    if (!geometry_ok(w, h, stride)) return invalid(f, inv, "Scanout: %ux%u stride %u", w, h, stride);
    if ((uint64_t)n < bytes_of(w, h, stride))
        return invalid(f, inv, "Scanout: %zu bytes for %ux%u stride %u", (size_t)n, w, h, stride);
    const size_t len = (size_t)stride * h;
    uint8_t *nb = g_malloc0(len);
    memcpy(nb, p, MIN((size_t)n, len));
    kms_scanout(f->k, nb, w, h, stride, true, -1, 0);
    if (f->mbase) { munmap(f->mbase, f->msize); f->mbase = NULL; }   /* the sink scans the copy now */
    if (f->mfd >= 0) { close(f->mfd); f->mfd = -1; }
    g_free(f->buf);
    f->buf = nb; f->pix = nb; f->w = w; f->h = h; f->stride = stride;
    f->on = true; f->mapped = false; f->invalid_said = false;
    qemu_dbus_display1_listener_complete_scanout(obj, inv);
    return TRUE;
}
/* Update: the rectangle (rows of stride bytes) into the inline copy, then to the sink */
static gboolean on_update(QemuDBusDisplay1Listener *obj, GDBusMethodInvocation *inv, gint x, gint y, gint w, gint h,
                          guint stride, guint fmt, GVariant *pixels, gpointer data)
{
    dframes_t *f = data;
    if (!f->on || f->mapped || !f->buf) { qemu_dbus_display1_listener_complete_update(obj, inv); return TRUE; }
    gsize n = 0;
    const guint8 *p = g_variant_get_fixed_array(pixels, &n, 1);
    if (!fmt_ok(fmt)) return invalid(f, inv, "Update: pixman format 0x%x is not x8r8g8b8/a8r8g8b8", fmt);
    if (w <= 0 || h <= 0 || !geometry_ok((guint)w, (guint)h, stride) || (uint64_t)n < bytes_of((guint)w, (guint)h, stride))
        return invalid(f, inv, "Update: %dx%d stride %u with %zu bytes", w, h, stride, (size_t)n);
    gint cx = x, cy = y, cw = w, ch = h;
    if (clip(f, &cx, &cy, &cw, &ch)) {
        for (gint r = 0; r < ch; r++)
            memcpy(f->buf + (size_t)(cy + r) * f->stride + (size_t)cx * 4,
                   p + (size_t)(cy - y + r) * stride + (size_t)(cx - x) * 4, (size_t)cw * 4);
        kms_update(f->k, f->buf, f->stride, cx, cy, cw, ch);
    }
    qemu_dbus_display1_listener_complete_update(obj, inv);
    return TRUE;
}
static gboolean on_disable(QemuDBusDisplay1Listener *obj, GDBusMethodInvocation *inv, gpointer data)
{
    frames_off(data);
    qemu_dbus_display1_listener_complete_disable(obj, inv);
    return TRUE;
}
/* CursorDefine: w x h ARGB8888, the hotspot; the image's top-left = the pointer - the hotspot (qdp.h qdp_cursor) */
static gboolean on_cursor_define(QemuDBusDisplay1Listener *obj, GDBusMethodInvocation *inv, gint w, gint h, gint hx,
                                 gint hy, GVariant *pixels, gpointer data)
{
    dframes_t *f = data;
    gsize n = 0;
    const guint8 *p = g_variant_get_fixed_array(pixels, &n, 1);
    if (w < 1 || h < 1 || w > MAX_CURSOR || h > MAX_CURSOR || (uint64_t)n < (uint64_t)w * h * 4) {
        g_dbus_method_invocation_return_dbus_error(inv, ERR_INVALID, "CursorDefine: bad image");
        return TRUE;
    }
    uint32_t *img = g_malloc((size_t)w * h * 4);   /* aligned for the sink */
    memcpy(img, p, (size_t)w * h * 4);
    f->hot_x = hx < 0 ? 0 : hx; f->hot_y = hy < 0 ? 0 : hy;
    kms_cursor(f->k, img, (uint32_t)w, (uint32_t)h, (uint32_t)f->hot_x, (uint32_t)f->hot_y, true, f->cvisible,
               f->px - f->hot_x, f->py - f->hot_y);
    g_free(img);
    qemu_dbus_display1_listener_complete_cursor_define(obj, inv);
    return TRUE;
}
static gboolean on_mouse_set(QemuDBusDisplay1Listener *obj, GDBusMethodInvocation *inv, gint x, gint y, gint on,
                             gpointer data)
{
    dframes_t *f = data;
    f->px = x; f->py = y; f->cvisible = on != 0;
    kms_cursor(f->k, NULL, 0, 0, 0, 0, false, f->cvisible, x - f->hot_x, y - f->hot_y);
    qemu_dbus_display1_listener_complete_mouse_set(obj, inv);
    return TRUE;
}

/* ------------------------------------------------------------------ the connection */
static void attempt_start(dframes_t *f);
static void unexport(gpointer skel, dframes_t *f)
{
    g_signal_handlers_disconnect_by_data(skel, f);
    if (g_dbus_interface_skeleton_get_connection(G_DBUS_INTERFACE_SKELETON(skel)))
        g_dbus_interface_skeleton_unexport(G_DBUS_INTERFACE_SKELETON(skel));
}
static void close_conn(GDBusConnection **c, dframes_t *f)
{
    if (!*c) return;
    g_signal_handlers_disconnect_by_data(*c, f);
    g_dbus_connection_close(*c, NULL, NULL, NULL);
    g_clear_object(c);
}
/* everything of the current attempt or registration goes; its callbacks in flight become stale */
static void conn_drop(dframes_t *f)
{
    f->gen++;
    if (f->cancel) { g_cancellable_cancel(f->cancel); g_clear_object(&f->cancel); }
    if (f->attempt_timer) { g_source_remove(f->attempt_timer); f->attempt_timer = 0; }
    if (f->listener) { unexport(f->listener, f); g_clear_object(&f->listener); }
    if (f->map) { unexport(f->map, f); g_clear_object(&f->map); }
    close_conn(&f->lconn, f);
    close_conn(&f->conn, f);
    if (f->lsock >= 0) { close(f->lsock); f->lsock = -1; }
    f->registered = false;
}
static gboolean retry_cb(gpointer data)
{
    dframes_t *f = data;
    f->retry_src = 0;
    attempt_start(f);
    return G_SOURCE_REMOVE;
}
/* a failed attempt or a lost connection: the next attempt, paced (disp-frames.h) */
static void retry_later(dframes_t *f, const char *what, const char *why)
{
    conn_drop(f);
    const gint64 now = g_get_monotonic_time();
    if (f->first_fail < 0) f->first_fail = now;
    const guint ms = now - f->first_fail < (gint64)DFRAMES_RETRY_FAST_FOR_MS * 1000 ? DFRAMES_RETRY_FAST_MS
                                                                                     : DFRAMES_RETRY_SLOW_MS;
    if (!f->fail_said)
        FLOG(f, "%s: %s%s%s (retried every %d ms for %d ms, then every %d ms)", f->path, what, why ? ": " : "",
             why ? why : "", DFRAMES_RETRY_FAST_MS, DFRAMES_RETRY_FAST_FOR_MS, DFRAMES_RETRY_SLOW_MS);
    f->fail_said = true;
    if (!f->retry_src) f->retry_src = g_timeout_add(ms, retry_cb, f);
}
static gboolean attempt_timeout_cb(gpointer data)
{
    dframes_t *f = data;
    f->attempt_timer = 0;
    retry_later(f, "no answer", "the attempt's bound passed");
    return G_SOURCE_REMOVE;
}
static void on_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    dframes_t *f = data;
    if (f->dead) return;
    if (f->registered) { f->first_fail = -1; f->fail_said = false; }   /* a new streak */
    retry_later(f, c == f->lconn ? "the listener connection closed" : "the connection closed", err ? err->message : NULL);
}

static void lconn_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    bool cur;
    dframes_t *f = op_take(data, &cur);
    GError *err = NULL;
    GDBusConnection *lc = g_dbus_connection_new_finish(res, &err);
    if (!cur || !lc) {
        if (lc) { g_dbus_connection_close(lc, NULL, NULL, NULL); g_object_unref(lc); }
        if (cur) retry_later(f, "the listener connection", err ? err->message : "?");
        g_clear_error(&err);
        unref(f);
        return;
    }
    f->lconn = lc;
    g_signal_connect(lc, "closed", G_CALLBACK(on_closed), f);
    static const char *const ifaces[] = { "org.qemu.Display1.Listener.Unix.Map", NULL };
    f->listener = qemu_dbus_display1_listener_skeleton_new();
    qemu_dbus_display1_listener_set_interfaces(f->listener, ifaces);
    g_signal_connect(f->listener, "handle-scanout", G_CALLBACK(on_scanout), f);
    g_signal_connect(f->listener, "handle-update", G_CALLBACK(on_update), f);
    g_signal_connect(f->listener, "handle-disable", G_CALLBACK(on_disable), f);
    g_signal_connect(f->listener, "handle-cursor-define", G_CALLBACK(on_cursor_define), f);
    g_signal_connect(f->listener, "handle-mouse-set", G_CALLBACK(on_mouse_set), f);
    f->map = qemu_dbus_display1_listener_unix_map_skeleton_new();
    g_signal_connect(f->map, "handle-scanout-map", G_CALLBACK(on_scanout_map), f);
    g_signal_connect(f->map, "handle-update-map", G_CALLBACK(on_update_map), f);
    if (!g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(f->listener), lc, LISTENER_PATH, &err) ||
        !g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(f->map), lc, LISTENER_PATH, &err)) {
        retry_later(f, "exporting the Listener", err ? err->message : "?");
        g_clear_error(&err);
        unref(f);
        return;
    }
    g_dbus_connection_start_message_processing(lc);
    if (f->attempt_timer) { g_source_remove(f->attempt_timer); f->attempt_timer = 0; }
    g_clear_object(&f->cancel);
    f->registered = true;
    f->first_fail = -1;
    f->fail_said = false;
    FLOG(f, "%s: Listener registered (Unix.Map), attempt %u", f->path, f->attempts);
    unref(f);
}
static void register_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    bool cur;
    dframes_t *f = op_take(data, &cur);
    GError *err = NULL;
    GVariant *ret = g_dbus_connection_call_with_unix_fd_list_finish(G_DBUS_CONNECTION(src), NULL, res, &err);
    if (ret) g_variant_unref(ret);
    if (!cur || !ret) {
        if (cur) retry_later(f, "RegisterListener", err ? err->message : "?");
        g_clear_error(&err);
        unref(f);
        return;
    }
    GSocket *sock = g_socket_new_from_fd(f->lsock, &err);
    if (!sock) {                          /* the descriptor stays ours: conn_drop closes it */
        retry_later(f, "the listener socket", err->message);
        g_clear_error(&err);
        unref(f);
        return;
    }
    f->lsock = -1;                        /* the socket owns it */
    GSocketConnection *sc = g_socket_connection_factory_create_connection(sock);
    g_object_unref(sock);
    g_dbus_connection_new(G_IO_STREAM(sc), NULL, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                          G_DBUS_CONNECTION_FLAGS_DELAY_MESSAGE_PROCESSING, NULL, f->cancel, lconn_ready, op_new(f));
    g_object_unref(sc);
    unref(f);
}
static void conn_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    bool cur;
    dframes_t *f = op_take(data, &cur);
    GError *err = NULL;
    GDBusConnection *c = g_dbus_connection_new_for_address_finish(res, &err);
    if (!cur || !c) {
        if (c) { g_dbus_connection_close(c, NULL, NULL, NULL); g_object_unref(c); }
        if (cur) retry_later(f, "connect", err ? err->message : "?");
        g_clear_error(&err);
        unref(f);
        return;
    }
    f->conn = c;
    g_signal_connect(c, "closed", G_CALLBACK(on_closed), f);
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) {
        retry_later(f, "socketpair", strerror(errno));
        unref(f);
        return;
    }
    GUnixFDList *fds = g_unix_fd_list_new();
    int idx = g_unix_fd_list_append(fds, sv[1], &err);   /* a duplicate */
    close(sv[1]);
    f->lsock = sv[0];
    if (idx < 0) {
        retry_later(f, "the descriptor list", err ? err->message : "?");
        g_clear_error(&err);
        g_object_unref(fds);
        unref(f);
        return;
    }
    g_dbus_connection_call_with_unix_fd_list(c, NULL, CONSOLE_PATH, "org.qemu.Display1.Console", "RegisterListener",
                                             g_variant_new("(h)", idx), NULL, G_DBUS_CALL_FLAGS_NONE, DFRAMES_ATTEMPT_MS,
                                             fds, f->cancel, register_ready, op_new(f));
    g_object_unref(fds);
    unref(f);
}
static void attempt_start(dframes_t *f)
{
    conn_drop(f);
    f->attempts++;
    f->cancel = g_cancellable_new();
    f->attempt_timer = g_timeout_add(DFRAMES_ATTEMPT_MS, attempt_timeout_cb, f);
    g_dbus_connection_new_for_address(f->addr, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, NULL, f->cancel, conn_ready,
                                      op_new(f));
}

/* ------------------------------------------------------------------ API */
dframes_t *dframes_new(const char *socket, kms_t *sink, const char *tag)
{
    dframes_t *f = g_new0(dframes_t, 1);
    f->ref = 1; f->lsock = -1; f->mfd = -1; f->first_fail = -1;
    f->k = sink;
    f->path = g_strdup(socket);
    f->tag = g_strdup(tag ? tag : "");
    char *esc = g_dbus_address_escape_value(socket);
    f->addr = g_strdup_printf("unix:path=%s", esc);
    g_free(esc);
    FLOG(f, "receiving the slot's frames from %s", socket);
    attempt_start(f);
    return f;
}
void dframes_free(dframes_t *f)
{
    if (!f) return;
    f->dead = true;
    if (f->retry_src) { g_source_remove(f->retry_src); f->retry_src = 0; }
    conn_drop(f);
    if (f->on) kms_scanout(f->k, NULL, 0, 0, 0, false, -1, 0);   /* the sink holds no pointer into our memory */
    f->on = f->mapped = false;
    frames_release(f);
    FLOG(f, "stopped");
    unref(f);
}
bool dframes_registered(const dframes_t *f) { return f && f->registered; }
unsigned dframes_attempts(const dframes_t *f) { return f ? f->attempts : 0; }
