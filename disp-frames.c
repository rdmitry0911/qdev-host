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
    /* L118 U6b-2 R4: the slot custody (disp-frames.h).  rx_gen: the ScanoutMap and Disable calls received on the current
     * listener connection (the producer's generation); said_gen: the last one FetchReady named.  reg: registrations so
     * far; shown_reg: the registration whose frame the sink was last given (0: none, or turned off).  retired: listener
     * connections of earlier registrations kept open while the sink may still scan one of their slots. */
    guint custody_id;
    uint32_t rx_gen, said_gen;
    unsigned reg, shown_reg;
    GPtrArray *retired;
    guint off_retry;
    /* L177 D1-RECV-STATS (behaviour-neutral diagnostic, dframes_stats): mq - the current listener connection's MouseSet
     * arrivals, counted by a message filter on the connection's worker thread (mq_filter its id); mq_handled - those the
     * main loop has handled; the window's handled calls and the largest backlog one of them saw at its start (the
     * received calls not yet handled, itself included) */
    bool stats_on;                        /* dframes_new_ex(.., true): fixed before the first connection; false - none of it */
    struct mouse_q *mq;
    guint mq_filter;
    uint64_t mq_handled, w_mouse_sets;
    unsigned w_backlog_max;
};

/* ------------------------------------------------------------------ L177 D1-RECV-STATS: the MouseSet backlog */
struct mouse_q { gint ref; gint arrived; };
static void mq_unref(gpointer p)
{
    struct mouse_q *q = p;
    if (q && g_atomic_int_dec_and_test(&q->ref)) g_free(q);
}
/* GDBus worker thread: every message received on the listener connection passes here before its dispatch to the main
 * loop; a Listener.MouseSet call of the handler's signature is counted.  The message is returned unchanged. */
static GDBusMessage *mq_filter_cb(GDBusConnection *c, GDBusMessage *m, gboolean incoming, gpointer data)
{
    (void)c;
    struct mouse_q *q = data;
    if (incoming && g_dbus_message_get_message_type(m) == G_DBUS_MESSAGE_TYPE_METHOD_CALL &&
        !g_strcmp0(g_dbus_message_get_member(m), "MouseSet") &&
        !g_strcmp0(g_dbus_message_get_interface(m), "org.qemu.Display1.Listener") &&
        !g_strcmp0(g_dbus_message_get_signature(m), "iii"))
        g_atomic_int_inc(&q->arrived);
    return m;
}
static void mq_attach(dframes_t *f, GDBusConnection *c)
{
    struct mouse_q *q = g_new0(struct mouse_q, 1);
    q->ref = 2;                           /* the receiver's and the filter's (released by its destroy notify) */
    f->mq = q;
    f->mq_handled = 0;
    f->mq_filter = g_dbus_connection_add_filter(c, mq_filter_cb, q, mq_unref);
}
static void mq_detach(dframes_t *f, GDBusConnection *c)
{
    if (f->mq_filter && c) g_dbus_connection_remove_filter(c, f->mq_filter);
    f->mq_filter = 0;
    mq_unref(f->mq);
    f->mq = NULL;
}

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
static void conns_close_free(GPtrArray *a);
static void unref(dframes_t *f)
{
    if (--f->ref) return;
    if (f->retired) conns_close_free(f->retired);   /* none by then: dframes_free closed or handed them on */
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
    f->rx_gen++;                          /* U6b-2 R4: every ScanoutMap received is a generation, also a refused one */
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
    f->shown_reg = f->reg;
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
    f->shown_reg = f->reg;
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
    ((dframes_t *)data)->rx_gen++;        /* U6b-2 R4: a generation */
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
    if (f->stats_on) {                    /* L177 D1-RECV-STATS: the backlog this call saw, itself included */
        if (f->mq) {
            const int64_t backlog = (int64_t)g_atomic_int_get(&f->mq->arrived) - (int64_t)f->mq_handled;
            if (backlog > (int64_t)f->w_backlog_max) f->w_backlog_max = (unsigned)backlog;
            f->mq_handled++;
        }
        f->w_mouse_sets++;
    }
    f->px = x; f->py = y; f->cvisible = on != 0;
    kms_cursor(f->k, NULL, 0, 0, 0, 0, false, f->cvisible, x - f->hot_x, y - f->hot_y);
    qemu_dbus_display1_listener_complete_mouse_set(obj, inv);
    return TRUE;
}

/* ------------------------------------------------------------------ L118 U6b-2 R4: the slot custody (disp-frames.h) */
#define CUSTODY_IFACE "org.uniqvgpu.SlotCustody1"
#define CUSTODY_VERSION 1u
static const char custody_xml[] =
    "<node><interface name='" CUSTODY_IFACE "'>"
    "<signal name='FetchReady'><arg name='generation' type='u'/></signal>"
    "<signal name='Off'><arg name='generation' type='u'/></signal>"
    "<property name='Version' type='u' access='read'/>"
    "</interface></node>";
static GVariant *custody_get(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
                             const gchar *prop, GError **err, gpointer data)
{
    if (!strcmp(prop, "Version")) return g_variant_new_uint32(CUSTODY_VERSION);
    g_set_error(err, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "no property %s", prop);
    return NULL;
}
static const GDBusInterfaceVTable custody_vtable = { NULL, custody_get, NULL, { 0 } };
static GDBusInterfaceInfo *custody_info(void)
{
    static GDBusInterfaceInfo *info;
    if (!info) {
        GDBusNodeInfo *node = g_dbus_node_info_new_for_xml(custody_xml, NULL);   /* a constant: cannot fail */
        info = g_dbus_interface_info_ref(node->interfaces[0]);
        g_dbus_node_info_unref(node);
    }
    return info;
}
/* FetchReady(the generations received) on the current listener connection, once per generation */
static void custody_say(dframes_t *f)
{
    if (!f->lconn || !f->custody_id || f->rx_gen == f->said_gen) return;
    GError *err = NULL;
    if (g_dbus_connection_emit_signal(f->lconn, NULL, LISTENER_PATH, CUSTODY_IFACE, "FetchReady",
                                      g_variant_new("(u)", f->rx_gen), &err))
        f->said_gen = f->rx_gen;
    else                                  /* the connection is going: its close is the producer's release */
        FLOG(f, "FetchReady(%u): %s", f->rx_gen, err->message);
    g_clear_error(&err);
}
static void conns_close(GPtrArray *a)
{
    for (guint i = 0; i < a->len; i++) g_dbus_connection_close(g_ptr_array_index(a, i), NULL, NULL, NULL);
    g_ptr_array_set_size(a, 0);
}
static void conns_close_free(GPtrArray *a) { conns_close(a); g_ptr_array_unref(a); }
/* a close after a FetchReady: GDBus's worker gives a pending close precedence over queued messages (gdbusprivate.c
 * continue_writing), so the signal is flushed first; the connection's reference is the callback's.  R6: flushes_pending
 * counts the flushes whose callback has not run (process-wide, on the thread-default context: dframes_drain) */
static unsigned flushes_pending;
/* L118 D-U6B-DRAIN-ACCOUNTING (ruling 20261208T121107Z): a callback run is not a delivery.  Flushes that did not end on
 * an open connection, and Offs that could not even be queued (off_close), are counted and reported
 * (dframes_flush_failures).  A successful flush_finish alone proves nothing either: GLib 2.84.4 gdbusprivate.c
 * write_message_cb counts a message whose write failed (EPIPE) as written ("TODO: handle"), so the flush waiting on it
 * succeeds; but before that it closes the connection (_g_dbus_worker_emit_disconnected -> gdbusconnection.c
 * on_worker_closed sets FLAG_CLOSED synchronously, in the worker).  Hence: the connection already closed here (only we
 * close it, below) = a write failed or the peer went away = what was queued may not have reached the producer
 * (conservative: a peer close after a delivery also reads as unknown, never as delivered) */
static unsigned flushes_failed, offs_unsent;
static void flushed_close_cb(GObject *src, GAsyncResult *res, gpointer data)
{
    GDBusConnection *c = data;
    GError *err = NULL;
    const bool flushed = g_dbus_connection_flush_finish(c, res, &err);
    if (!flushed || g_dbus_connection_is_closed(c)) {
        flushes_failed++;
        fprintf(stderr, "qdev-disp: frames: an Off/close flush failed or its connection closed (%s): delivery and "
                        "producer custody unknown\n",
                !flushed ? (err ? err->message : "no error given") : "the connection closed under it");
    }
    g_clear_error(&err);
    g_dbus_connection_close(c, NULL, NULL, NULL);
    g_object_unref(c);
    flushes_pending--;
}
void dframes_flush_failures(unsigned *failed, unsigned *unsent)
{
    if (failed) *failed = flushes_failed;
    if (unsent) *unsent = offs_unsent;
}
static void close_flushed(GDBusConnection *c)
{
    flushes_pending++;
    g_dbus_connection_flush(c, NULL, flushed_close_cb, c);
}
static gboolean drain_expired_cb(gpointer data) { *(bool *)data = true; return G_SOURCE_REMOVE; }
unsigned dframes_drain(unsigned ms)
{
    if (!flushes_pending) return 0;
    GMainContext *ctx = g_main_context_ref_thread_default();
    bool expired = false;
    GSource *t = g_timeout_source_new(ms);
    g_source_set_callback(t, drain_expired_cb, &expired, NULL);
    g_source_attach(t, ctx);
    while (flushes_pending && !expired) g_main_context_iteration(ctx, TRUE);
    g_source_destroy(t);
    g_source_unref(t);
    g_main_context_unref(ctx);
    return flushes_pending;
}
/* U6b-2 R5: the sink shows nothing of this listener connection any more (the next registration's frame on screen, or
 * its off acknowledged): Off(its last generation), then its close, flushed.  For the producer (U6b-1 R5) a close alone
 * is no terminal: without Off it keeps the slot held.  The reference is taken over. */
#define CONN_GEN "uniq-vgpu-custody-gen"
static void off_close(dframes_t *f, GDBusConnection *c, uint32_t gen)
{
    GError *err = NULL;
    /* not queued (the connection already closed, or the emit refused): this Off was never sent.  What the producer holds
     * is unknown here: it may already have processed an independent terminal (FetchReady of a Disable's generation,
     * qdev-host.c slot_custody_signal) and released the slot.  D-U6B-DRAIN-ACCOUNTING: counted for the exit's report
     * (dframes_flush_failures), with no custody claim (R2, audit HOLD 20261208T133600Z finding 2) */
    if (g_dbus_connection_is_closed(c)) {
        FLOG(f, "Off(%u): the connection is already closed: not sent", gen);
        offs_unsent++;
    } else if (!g_dbus_connection_emit_signal(c, NULL, LISTENER_PATH, CUSTODY_IFACE, "Off", g_variant_new("(u)", gen),
                                              &err)) {
        FLOG(f, "Off(%u): %s: not sent", gen, err->message);
        offs_unsent++;
    }
    g_clear_error(&err);
    close_flushed(c);
}
/* the retired connections: each with the generation it had when it was retired */
static void retired_off_close(dframes_t *f)
{
    while (f->retired->len) {
        GDBusConnection *c = g_ptr_array_steal_index(f->retired, 0);
        off_close(f, c, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(c), CONN_GEN)));
    }
}
/* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF: the listener connections of receivers freed with their sink's off refused
 * (dframes_free), kept until the caller holds the owning lessor's acknowledged off of the grant their sink used
 * (dframes_parked_off_acknowledged) - process-wide.  Each stays registered on the Listener path as a parked receiver:
 * every call is answered (a ScanoutMap's descriptor closed with its message), nothing is shown and no FetchReady is sent
 * - so the producer sees every later scanout it sends held, not refused (a refused re-pointing call would make it close
 * the connection as an orphan, U6b-1 R5).  R2 (QMAC 20261223T182130Z finding 2): only ScanoutMap and Disable count as
 * generations, as the producer counts them (gen_sent; its inline Scanout fallback sends no new one) and as the active
 * receiver does (U6b-2 R4), so the Off names the producer's generation */
typedef struct { uint32_t gen; guint ids[2]; } parked_rx_t;
static GPtrArray *parked;
static char *parked_tag;
#define PARKED_KEY "uniq-vgpu-parked-rx"
static void parked_call(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
                        const gchar *method, GVariant *params, GDBusMethodInvocation *inv, gpointer data)
{
    parked_rx_t *p = data;
    if (!g_strcmp0(method, "ScanoutMap") || !g_strcmp0(method, "Disable")) p->gen++;
    g_dbus_method_invocation_return_value(inv, NULL);
}
static const GDBusInterfaceVTable parked_vtable = { parked_call, NULL, NULL, { 0 } };
static void park(GDBusConnection *c, uint32_t gen)
{
    if (!parked) parked = g_ptr_array_new_with_free_func(g_object_unref);
    parked_rx_t *p = g_new0(parked_rx_t, 1);
    p->gen = gen;
    GError *err = NULL;
    p->ids[0] = g_dbus_connection_register_object(c, LISTENER_PATH, qemu_dbus_display1_listener_interface_info(),
                                                  &parked_vtable, p, NULL, &err);
    g_clear_error(&err);
    p->ids[1] = g_dbus_connection_register_object(c, LISTENER_PATH, qemu_dbus_display1_listener_unix_map_interface_info(),
                                                  &parked_vtable, p, NULL, &err);
    g_clear_error(&err);
    g_object_set_data_full(G_OBJECT(c), PARKED_KEY, p, g_free);
    g_ptr_array_add(parked, c);
}
unsigned dframes_parked(void) { return parked ? parked->len : 0; }
void dframes_parked_off_acknowledged(void)
{
    if (!parked || !parked->len) return;
    const char *tag = parked_tag ? parked_tag : "";
    fprintf(stderr, "qdev-disp %s: frames: the owning lessor acknowledged the off of the refused-off grant: Off for %u "
                    "listener connection(s) kept since\n", tag, parked->len);
    while (parked->len) {
        GDBusConnection *c = g_ptr_array_steal_index(parked, 0);
        parked_rx_t *p = g_object_get_data(G_OBJECT(c), PARKED_KEY);
        uint32_t gen = 0;
        if (p) {                          /* nothing handled after the Off (D-U6B-ORDERLY-CUSTODY-RACE): exports first */
            for (int i = 0; i < 2; i++) if (p->ids[i]) g_dbus_connection_unregister_object(c, p->ids[i]);
            gen = p->gen;
        }
        GError *err = NULL;
        if (g_dbus_connection_is_closed(c)) {
            fprintf(stderr, "qdev-disp %s: frames: Off(%u): the connection is already closed: not sent\n", tag, gen);
            offs_unsent++;
        } else if (!g_dbus_connection_emit_signal(c, NULL, LISTENER_PATH, CUSTODY_IFACE, "Off",
                                                  g_variant_new("(u)", gen), &err)) {
            fprintf(stderr, "qdev-disp %s: frames: Off(%u): %s: not sent\n", tag, gen, err->message);
            offs_unsent++;
        } else {
            fprintf(stderr, "qdev-disp %s: frames: Off(%u) sent on a listener connection kept since a refused off\n",
                    tag, gen);
        }
        g_clear_error(&err);
        close_flushed(c);
    }
}
static void unexport(gpointer skel, dframes_t *f);
/* the listener connection out of the receiver (no export, no handler of ours on it); the reference is the caller's */
static GDBusConnection *lconn_detach(dframes_t *f)
{
    GDBusConnection *c = f->lconn;
    if (!c) return NULL;
    if (f->custody_id) { g_dbus_connection_unregister_object(c, f->custody_id); f->custody_id = 0; }
    if (f->listener) { unexport(f->listener, f); g_clear_object(&f->listener); }
    if (f->map) { unexport(f->map, f); g_clear_object(&f->map); }
    g_signal_handlers_disconnect_by_data(c, f);
    mq_detach(f, c);                      /* L177 D1-RECV-STATS */
    f->lconn = NULL;
    return c;
}
static gboolean off_retry_cb(gpointer data)
{
    dframes_t *f = data;
    f->off_retry = 0;
    if (!f->on && kms_zero_copy(f->k)) kms_scanout(f->k, NULL, 0, 0, 0, false, -1, 0);
    return G_SOURCE_REMOVE;
}
/* kms-sink's fetch_ready: the sink's acknowledged terminal (kms-sink.c zc_ready: nothing of ours in flight - a later flip
 * completed, the CRTC off acknowledged, a display exit acknowledged, or nothing to wait for).  The only release. */
static void frames_fetch_ready(void *ctx)
{
    dframes_t *f = ctx;
    if (!f->on && kms_zero_copy(f->k)) {  /* the off was refused: the slot is still scanned; the off is retried */
        if (!f->off_retry) f->off_retry = g_timeout_add(DFRAMES_RETRY_SLOW_MS, off_retry_cb, f);
        return;
    }
    /* no earlier slot shown: R5 Off, then the closes */
    if (f->retired->len && (f->shown_reg == f->reg || !f->on)) retired_off_close(f);
    custody_say(f);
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
    /* U6b-2 R4: a listener connection still open while the sink shows a slot of its registration (or an off of it was
     * refused) is kept open, without exports.  It is closed once the sink shows nothing of it (frames_fetch_ready) or
     * at dframes_free; R5: after Off(the generation it has now), the producer's terminal (a close alone is none) */
    if (f->lconn && !f->dead && !g_dbus_connection_is_closed(f->lconn) && f->reg && f->shown_reg == f->reg &&
        (f->on || kms_zero_copy(f->k))) {
        g_object_set_data(G_OBJECT(f->lconn), CONN_GEN, GUINT_TO_POINTER(f->rx_gen));
        g_ptr_array_add(f->retired, lconn_detach(f));
        FLOG(f, "%s: the listener connection kept open until the sink no longer shows its slot", f->path);
    }
    if (f->custody_id) { g_dbus_connection_unregister_object(f->lconn, f->custody_id); f->custody_id = 0; }
    if (f->listener) { unexport(f->listener, f); g_clear_object(&f->listener); }
    if (f->map) { unexport(f->map, f); g_clear_object(&f->map); }
    if (f->lconn) mq_detach(f, f->lconn);   /* L177 D1-RECV-STATS: the connection leaves the receiver below */
    if (f->lconn && !f->dead) {
        /* R5: the sink shows nothing of this registration (never given its frames, or their off acknowledged) */
        g_signal_handlers_disconnect_by_data(f->lconn, f);
        off_close(f, g_steal_pointer(&f->lconn), f->rx_gen);
    }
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
    if (f->stats_on) mq_attach(f, lc);    /* L177 D1-RECV-STATS: before message processing starts; disabled: no filter */
    static const char *const ifaces[] = { "org.qemu.Display1.Listener.Unix.Map", CUSTODY_IFACE, NULL };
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
        !g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(f->map), lc, LISTENER_PATH, &err) ||
        !(f->custody_id = g_dbus_connection_register_object(lc, LISTENER_PATH, custody_info(), &custody_vtable, f, NULL,
                                                            &err))) {
        retry_later(f, "exporting the Listener", err ? err->message : "?");
        g_clear_error(&err);
        unref(f);
        return;
    }
    f->reg++;                             /* U6b-2 R4: the producer counts generations per listener connection */
    f->rx_gen = f->said_gen = 0;
    g_dbus_connection_start_message_processing(lc);
    if (f->attempt_timer) { g_source_remove(f->attempt_timer); f->attempt_timer = 0; }
    g_clear_object(&f->cancel);
    f->registered = true;
    f->first_fail = -1;
    f->fail_said = false;
    FLOG(f, "%s: Listener registered (Unix.Map, SlotCustody1), attempt %u", f->path, f->attempts);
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
dframes_t *dframes_new(const char *socket, kms_t *sink, const char *tag) { return dframes_new_ex(socket, sink, tag, false); }
dframes_t *dframes_new_ex(const char *socket, kms_t *sink, const char *tag, bool recv_stats)
{
    dframes_t *f = g_new0(dframes_t, 1);
    f->ref = 1; f->lsock = -1; f->mfd = -1; f->first_fail = -1;
    f->stats_on = recv_stats;             /* L177 D1-RECV-STATS: before attempt_start, so before any listener connection */
    f->k = sink;
    f->retired = g_ptr_array_new_with_free_func(g_object_unref);
    kms_set_fetch_ready(sink, frames_fetch_ready, f);   /* U6b-2 R4: the sink's terminal, the only release */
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
    if (f->off_retry) { g_source_remove(f->off_retry); f->off_retry = 0; }
    kms_set_fetch_ready(f->k, NULL, NULL);
    /* the sink's scanout off first (it then holds no pointer into our memory), while the listener connection is open */
    if (f->on || kms_zero_copy(f->k)) kms_scanout(f->k, NULL, 0, 0, 0, false, -1, 0);
    f->on = f->mapped = false;
    if (!kms_zero_copy(f->k)) {
        /* acknowledged: nothing of the producer's is scanned.  R5: Off(each connection's generation), then the
         * closes (flushed).  D-U6B-DRAIN-ACCOUNTING R2 (audit HOLD 20261208T133600Z finding 1): also a current
         * connection the worker already marked closed (its "closed" callback not yet dispatched: conn_drop below skips
         * a dead receiver's Off) goes through off_close, which sends nothing on it and counts that Off as not sent */
        retired_off_close(f);
        if (f->lconn) {
            const uint32_t gen = f->rx_gen;
            off_close(f, lconn_detach(f), gen);
        }
    } else {
        /* refused: the slot is still scanned.  No FetchReady, no Off; the listener connections are closed only after the
         * caller's kms_close removed the sink's imports and frame buffers (frames_stop, qdev-disp.c), from the loop
         * after this call returns.  R5: that close releases nothing - the producer (U6b-1 R5) keeps the slot held
         * (an orphan, D-U6B-ORPHAN-TERMINAL): the off this receiver could not establish is no terminal */
        /* L177 D-DISP-RELEASE-AFTER-REFUSED-OFF: parked (answering, showing nothing, no Off) until the caller holds the
         * owning lessor's acknowledged off of this sink's grant (dframes_parked_off_acknowledged); the lessee fd's close
         * alone is none (R2, QMAC 20261223T182130Z finding 1: the kernel's fb removal reports no failed disable).
         * Without it the slot stays held; a process exit closes it (the producer's L124 exit terminal, which itself
         * waits for the lessor's off) */
        g_free(parked_tag);
        parked_tag = g_strdup(f->tag);
        if (f->lconn && !g_dbus_connection_is_closed(f->lconn)) {
            const uint32_t gen = f->rx_gen;
            park(lconn_detach(f), gen);
        }
        while (f->retired->len) {
            GDBusConnection *c = g_ptr_array_steal_index(f->retired, 0);
            park(c, GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(c), CONN_GEN)));
        }
        FLOG(f, "stopped with the slot's scanout off refused: its listener connection is kept, with no Off, until the "
                "owning lessor acknowledges the off");
    }
    conn_drop(f);
    frames_release(f);
    FLOG(f, "stopped");
    unref(f);
}
bool dframes_registered(const dframes_t *f) { return f && f->registered; }
/* L177 D1-RECV-STATS (disp-frames.h) */
void dframes_stats(dframes_t *f, dframes_stats_t *out, bool reset)
{
    if (out) memset(out, 0, sizeof(*out));
    if (!f) return;
    if (out) {
        out->mouse_received = f->mq ? (uint64_t)g_atomic_int_get(&f->mq->arrived) : 0;
        out->mouse_sets = f->w_mouse_sets;
        out->backlog_max = f->w_backlog_max;
    }
    if (reset) { f->w_mouse_sets = 0; f->w_backlog_max = 0; }
}
unsigned dframes_attempts(const dframes_t *f) { return f ? f->attempts : 0; }
