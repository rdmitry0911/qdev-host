/*
 * DRM/KMS sink for qdev-host: a real monitor as the output of the guest device.
 *
 * Two dumb buffers of the connector's mode size; the guest scanout is copied
 * (damage rectangles only) into the back buffer and page-flipped at vblank.
 * The connector's EDID is exported so the plugin can hand it to the guest, which
 * then picks a mode the monitor really has.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <time.h>
#include <sys/mman.h>
#include <glib.h>
#include <glib-unix.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/udmabuf.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include "kms-sink.h"

#define LOG(...) do { fprintf(stderr, "kms: " __VA_ARGS__); fputc('\n', stderr); } while (0)

typedef struct { int x0, y0, x1, y1; bool any; } rect_t;
typedef struct { uint32_t handle, pitch, fb; uint64_t size; uint8_t *map; rect_t dirty; } dumb_t;

struct kms {
    int fd;
    bool verbose;
    char card[32], conn_name[32];
    uint32_t conn_id, crtc_id;
    drmModeModeInfo mode;
    drmModeCrtc *saved;
    uint8_t *edid; uint32_t edid_len;
    dumb_t buf[2];
    int front;
    bool mode_set, flip_pending, enabled, damage_while_pending;
    /* zero-copy: the plugin memfd imported as a dma-buf and scanned out directly */
    bool allow_zc, zero_copy;
    int zc_memfd, zc_dmabuf; uint32_t zc_handle, zc_fb; uint64_t zc_off, zc_len;
    /* current guest scanout geometry and placement in the mode */
    uint32_t sw, sh, sstride; int ox, oy;
    const uint8_t *spix;
    guint ev_watch;
    /* hardware cursor: two buffers of the driver's cursor size, alternated per image */
    struct { dumb_t bo[2]; int cur; uint32_t cw, ch, w, h, hot_x, hot_y; int32_t x, y; bool have, visible, on; uint64_t sets, moves;
             bool refused;               /* the plane refused the current image: cleared until the next image */
             int bound;                  /* while on: the buffer the plane holds (kernel-acknowledged), never rewritten */
             bool clear_failed;          /* the last clear was refused: the plane still holds bo[bound]; retried */
             bool move_failed;           /* the last MoveCursor was refused (logged once) */
             /* software cursor (no cursor plane, e.g. simpledrm): blended into the copied frames */
             bool sw; uint32_t *img, iw, ih; int32_t dx, dy; uint32_t dw, dh;
             uint32_t ihx, ihy;          /* hotspot of the kept image */
             uint32_t gx, gy; } cursor;  /* hotspot of the guest's latest glyph (position = top-left + it) */
    /* stats */
    struct { uint64_t flips, bytes; double lat_sum, lat_max, copy_sum, copy_max; double t_first_damage; double t_last_print; } st;
};

static void cursor_apply(kms_t *k, bool image);
static bool cursor_clear(kms_t *k);
static void sw_cursor_blend(kms_t *k, dumb_t *b);
static void sw_cursor_place(kms_t *k, bool visible, int32_t x, int32_t y);

static void zc_release(kms_t *k)
{
    if (k->zc_fb) { drmModeRmFB(k->fd, k->zc_fb); k->zc_fb = 0; }
    if (k->zc_handle) { struct drm_gem_close c = { .handle = k->zc_handle }; drmIoctl(k->fd, DRM_IOCTL_GEM_CLOSE, &c); k->zc_handle = 0; }
    if (k->zc_dmabuf >= 0) { close(k->zc_dmabuf); k->zc_dmabuf = -1; }
    k->zc_memfd = -1; k->zero_copy = false;
}

/* wrap the memfd into a dma-buf (udmabuf) and import it as a GEM handle */
static bool zc_import(kms_t *k, int memfd, uint64_t off, uint64_t len)
{
    long page = sysconf(_SC_PAGESIZE);
    uint64_t aoff = off & ~(uint64_t)(page - 1), alen = ((off + len + page - 1) & ~(uint64_t)(page - 1)) - aoff;
    if (k->zc_memfd == memfd && k->zc_handle && k->zc_off == aoff && k->zc_len == alen) return true;
    zc_release(k);
    struct stat st;
    if (fstat(memfd, &st) < 0) return false;
    if (aoff + alen > (uint64_t)st.st_size) { LOG("zero-copy: scanout beyond the memfd"); return false; }
    int seals = fcntl(memfd, F_GET_SEALS);
    if (seals < 0 || !(seals & F_SEAL_SHRINK)) {
        if (fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) { LOG("zero-copy: memfd cannot be sealed (F_SEAL_SHRINK): %s", strerror(errno)); return false; }
    }
    int ufd = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    if (ufd < 0) { LOG("zero-copy: /dev/udmabuf: %s", strerror(errno)); return false; }
    /* only the scanout region: udmabuf refuses buffers above its size_limit_mb (64 MB by default) */
    struct udmabuf_create c = { .memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = aoff, .size = alen };
    int dmabuf = ioctl(ufd, UDMABUF_CREATE, &c);
    close(ufd);
    if (dmabuf < 0) { LOG("zero-copy: UDMABUF_CREATE (offset %llu, %llu bytes): %s", (unsigned long long)aoff, (unsigned long long)alen, strerror(errno)); return false; }
    uint32_t handle;
    if (drmPrimeFDToHandle(k->fd, dmabuf, &handle) < 0) { LOG("zero-copy: drmPrimeFDToHandle: %s", strerror(errno)); close(dmabuf); return false; }
    k->zc_memfd = memfd; k->zc_dmabuf = dmabuf; k->zc_handle = handle; k->zc_off = aoff; k->zc_len = alen;
    return true;
}

static bool zc_setup_fb(kms_t *k, uint32_t w, uint32_t h, uint32_t stride, uint32_t offset)
{
    uint32_t handles[4] = { k->zc_handle }, pitches[4] = { stride }, offsets[4] = { offset }, fb;
    if (drmModeAddFB2(k->fd, w, h, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &fb, 0) < 0) {
        LOG("zero-copy: drmModeAddFB2 %ux%u pitch %u offset %u: %s", w, h, stride, offset, strerror(errno)); return false;
    }
    if (drmModeSetCrtc(k->fd, k->crtc_id, fb, 0, 0, &k->conn_id, 1, &k->mode) < 0) {
        LOG("zero-copy: drmModeSetCrtc: %s", strerror(errno)); drmModeRmFB(k->fd, fb); return false;
    }
    if (k->zc_fb) drmModeRmFB(k->fd, k->zc_fb);
    k->zc_fb = fb; k->zero_copy = true; k->mode_set = true;
    drmModeCrtc *c = drmModeGetCrtc(k->fd, k->crtc_id);
    LOG("zero-copy: %s scans out the device memfd directly: CRTC fb %u (ours %u), %ux%u pitch %u offset %u",
        k->conn_name, c ? c->buffer_id : 0, fb, w, h, stride, offset);
    if (c) drmModeFreeCrtc(c);
    return true;
}

bool kms_zero_copy(kms_t *k) { return k && k->zero_copy; }
void kms_set_allow_zero_copy(kms_t *k, bool allow) { k->allow_zc = allow; }

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static void rect_add(rect_t *r, int x, int y, int w, int h)
{
    if (!r->any) { r->x0 = x; r->y0 = y; r->x1 = x + w; r->y1 = y + h; r->any = true; return; }
    if (x < r->x0) r->x0 = x;
    if (y < r->y0) r->y0 = y;
    if (x + w > r->x1) r->x1 = x + w;
    if (y + h > r->y1) r->y1 = y + h;
}

static bool dumb_create(kms_t *k, dumb_t *b, uint32_t w, uint32_t h)
{
    uint64_t off;
    if (drmModeCreateDumbBuffer(k->fd, w, h, 32, 0, &b->handle, &b->pitch, &b->size) < 0) { LOG("create dumb: %s", strerror(errno)); return false; }
    if (drmModeAddFB(k->fd, w, h, 24, 32, b->pitch, b->handle, &b->fb) < 0) { LOG("addfb: %s", strerror(errno)); return false; }
    if (drmModeMapDumbBuffer(k->fd, b->handle, &off) < 0) { LOG("map dumb: %s", strerror(errno)); return false; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) { LOG("mmap dumb: %s", strerror(errno)); b->map = NULL; return false; }
    memset(b->map, 0, b->size);
    b->dirty.any = false;
    return true;
}

static void dumb_destroy(kms_t *k, dumb_t *b)
{
    if (b->map) munmap(b->map, b->size);
    if (b->fb) drmModeRmFB(k->fd, b->fb);
    if (b->handle) drmModeDestroyDumbBuffer(k->fd, b->handle);
    memset(b, 0, sizeof(*b));
}

static void find_edid(kms_t *k, drmModeConnector *c)
{
    drmModeObjectProperties *props = drmModeObjectGetProperties(k->fd, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) return;
    for (uint32_t i = 0; i < props->count_props; i++) {
        drmModePropertyRes *p = drmModeGetProperty(k->fd, props->props[i]);
        if (!p) continue;
        if (!strcmp(p->name, "EDID") && (p->flags & DRM_MODE_PROP_BLOB)) {
            drmModePropertyBlobRes *b = drmModeGetPropertyBlob(k->fd, props->prop_values[i]);
            if (b && b->length >= 128) { k->edid = g_memdup2(b->data, b->length); k->edid_len = b->length; }
            if (b) drmModeFreePropertyBlob(b);
        }
        if (!strcmp(p->name, "DPMS")) drmModeConnectorSetProperty(k->fd, c->connector_id, p->prop_id, DRM_MODE_DPMS_ON);
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
}

kms_t *kms_open(const char *spec, bool verbose)
{
    g_autofree char *path = g_strdup(spec);
    char *want = strchr(path, ':');
    if (want) *want++ = 0;
    kms_t *k = g_new0(kms_t, 1);
    k->verbose = verbose; k->allow_zc = true; k->zc_memfd = -1; k->zc_dmabuf = -1;
    k->fd = open(path, O_RDWR | O_CLOEXEC);
    if (k->fd < 0) { LOG("open %s: %s", path, strerror(errno)); goto fail; }
    snprintf(k->card, sizeof(k->card), "%s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    if (drmSetMaster(k->fd) < 0) { LOG("drmSetMaster %s: %s (another compositor/X server holds the device?)", path, strerror(errno)); goto fail; }
    drmModeRes *res = drmModeGetResources(k->fd);
    if (!res) { LOG("%s: no mode resources (not a KMS device?)", path); goto fail; }
    drmModeConnector *conn = NULL;
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(k->fd, res->connectors[i]);
        if (!c) continue;
        char name[32];
        snprintf(name, sizeof(name), "%s-%u", drmModeGetConnectorTypeName(c->connector_type) ?: "Unknown", c->connector_type_id);
        bool match = want ? !strcmp(name, want) : (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0);
        if (match) { conn = c; snprintf(k->conn_name, sizeof(k->conn_name), "%s", name); }
        else drmModeFreeConnector(c);
    }
    if (!conn) { LOG("%s: connector %s not found", path, want ? want : "(any connected)"); drmModeFreeResources(res); goto fail; }
    if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes == 0) LOG("%s: %s is not connected (yet)", path, k->conn_name);
    k->conn_id = conn->connector_id;
    /* crtc: the connector's current encoder, else the first possible one */
    drmModeEncoder *enc = conn->encoder_id ? drmModeGetEncoder(k->fd, conn->encoder_id) : NULL;
    if (enc && enc->crtc_id) k->crtc_id = enc->crtc_id;
    if (!k->crtc_id) {
        for (int i = 0; i < conn->count_encoders && !k->crtc_id; i++) {
            drmModeEncoder *e = drmModeGetEncoder(k->fd, conn->encoders[i]);
            if (!e) continue;
            for (int c = 0; c < res->count_crtcs; c++) if (e->possible_crtcs & (1u << c)) { k->crtc_id = res->crtcs[c]; break; }
            drmModeFreeEncoder(e);
        }
    }
    if (enc) drmModeFreeEncoder(enc);
    if (!k->crtc_id) { LOG("no CRTC for %s", k->conn_name); drmModeFreeConnector(conn); drmModeFreeResources(res); goto fail; }
    k->saved = drmModeGetCrtc(k->fd, k->crtc_id);
    find_edid(k, conn);
    if (conn->count_modes) k->mode = conn->modes[0];   /* preferred first */
    for (int i = 0; i < conn->count_modes; i++) if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) { k->mode = conn->modes[i]; break; }
    LOG("%s %s: crtc %u, %d modes, preferred %ux%u@%u, EDID %u bytes", k->card, k->conn_name, k->crtc_id,
        conn->count_modes, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->edid_len);
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
    return k;
fail:
    if (k->fd >= 0) close(k->fd);
    g_free(k);
    return NULL;
}

const uint8_t *kms_edid(kms_t *k, uint32_t *len) { *len = k->edid_len; return k->edid; }
const char *kms_connector_name(kms_t *k) { return k->conn_name; }

const char *kms_connector_status(kms_t *k)
{
    static char buf[32];
    g_autofree char *p = g_strdup_printf("/sys/class/drm/%s-%s/status", k->card, k->conn_name);
    FILE *f = fopen(p, "r");
    if (!f) return "unknown";
    if (!fgets(buf, sizeof(buf), f)) buf[0] = 0;
    fclose(f);
    g_strstrip(buf);
    return buf[0] ? buf : "unknown";
}

/* copy the dirty part of the scanout into buffer b (with the centering offset) */
static uint64_t copy_dirty(kms_t *k, dumb_t *b)
{
    if (!b->dirty.any || !k->spix) return 0;
    int x0 = MAX(b->dirty.x0, 0), y0 = MAX(b->dirty.y0, 0);
    int x1 = MIN(b->dirty.x1, (int)k->sw), y1 = MIN(b->dirty.y1, (int)k->sh);
    uint64_t bytes = 0;
    for (int y = y0; y < y1; y++) {
        int dy = y + k->oy; if (dy < 0 || dy >= k->mode.vdisplay) continue;
        int dx0 = x0 + k->ox, dx1 = x1 + k->ox;
        if (dx0 < 0) { x0 -= dx0; dx0 = 0; }
        if (dx1 > k->mode.hdisplay) dx1 = k->mode.hdisplay;
        if (dx1 <= dx0) continue;
        size_t n = (size_t)(dx1 - dx0) * 4;
        memcpy(b->map + (size_t)dy * b->pitch + (size_t)dx0 * 4, k->spix + (size_t)y * k->sstride + (size_t)x0 * 4, n);
        bytes += n;
    }
    b->dirty.any = false;
    return bytes;
}

static void do_flip(kms_t *k)
{
    int back = 1 - k->front;
    double t0 = now_s();
    if (k->cursor.sw && k->cursor.dw) rect_add(&k->buf[back].dirty, k->cursor.dx, k->cursor.dy, (int)k->cursor.dw, (int)k->cursor.dh);
    uint64_t bytes = copy_dirty(k, &k->buf[back]);
    sw_cursor_blend(k, &k->buf[back]);
    double tc = now_s() - t0;
    k->st.copy_sum += tc; if (tc > k->st.copy_max) k->st.copy_max = tc; k->st.bytes += bytes;
    if (drmModePageFlip(k->fd, k->crtc_id, k->buf[back].fb, DRM_MODE_PAGE_FLIP_EVENT, k) < 0) {
        LOG("page flip: %s", strerror(errno));
        return;
    }
    k->flip_pending = true;
}

static void page_flip_handler(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
    kms_t *k = data;
    k->flip_pending = false;
    k->front = 1 - k->front;
    k->st.flips++;
    if (k->st.t_first_damage > 0) {
        double lat = (sec + usec / 1e6) - k->st.t_first_damage;   /* DRM timestamps are CLOCK_MONOTONIC */
        k->st.lat_sum += lat; if (lat > k->st.lat_max) k->st.lat_max = lat;
        k->st.t_first_damage = 0;
    }
    if (k->damage_while_pending) {
        k->damage_while_pending = false;
        k->st.t_first_damage = now_s();
        do_flip(k);
    }
}

static gboolean drm_event_cb(gint fd, GIOCondition cond, gpointer data)
{
    drmEventContext ev = { .version = DRM_EVENT_CONTEXT_VERSION, .page_flip_handler = page_flip_handler };
    drmHandleEvent(fd, &ev);
    return G_SOURCE_CONTINUE;
}

void kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset)
{
    k->spix = pix; k->sw = w; k->sh = h; k->sstride = stride; k->enabled = enabled;
    if (!enabled) {
        cursor_clear(k);
        if (k->zero_copy) { drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL); k->zero_copy = false; k->mode_set = false; }
        else if (k->mode_set) { memset(k->buf[k->front].map, 0, k->buf[k->front].size); k->buf[1 - k->front].dirty.any = false; }
        LOG("scanout off, screen blanked");
        return;
    }
    /* pick the connector mode: exact size match if available, else keep the preferred one and center */
    drmModeConnector *conn = drmModeGetConnector(k->fd, k->conn_id);
    drmModeModeInfo best = k->mode; bool exact = false;
    if (conn) {
        for (int i = 0; i < conn->count_modes; i++) {
            drmModeModeInfo *m = &conn->modes[i];
            if (m->hdisplay == w && m->vdisplay == h && (!exact || m->vrefresh > best.vrefresh || (m->type & DRM_MODE_TYPE_PREFERRED))) { best = *m; exact = true; }
        }
        drmModeFreeConnector(conn);
    }
    bool remode = !k->mode_set || memcmp(&best, &k->mode, sizeof(best)) != 0;
    k->mode = best;
    k->ox = ((int)k->mode.hdisplay - (int)w) / 2; k->oy = ((int)k->mode.vdisplay - (int)h) / 2;
    /* zero-copy needs a mode of exactly the guest size and a sealable memfd */
    if (k->allow_zc && exact && memfd >= 0 && zc_import(k, memfd, offset, (uint64_t)stride * h) &&
        zc_setup_fb(k, w, h, stride, (uint32_t)(offset - k->zc_off))) {
        if (k->ev_watch) { g_source_remove(k->ev_watch); k->ev_watch = 0; }
        for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
        k->flip_pending = false;
        cursor_apply(k, true);   /* SETCRTC may carry the plane's binding over: re-arm, or clear what it holds */
        return;
    }
    if (k->zero_copy) { zc_release(k); k->mode_set = false; remode = true; }
    if (remode) {
        if (k->ev_watch) { g_source_remove(k->ev_watch); k->ev_watch = 0; }
        for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
        for (int i = 0; i < 2; i++) if (!dumb_create(k, &k->buf[i], k->mode.hdisplay, k->mode.vdisplay)) return;
        k->front = 0; k->flip_pending = false;
        rect_add(&k->buf[0].dirty, 0, 0, w, h);
        copy_dirty(k, &k->buf[0]);
        if (drmModeSetCrtc(k->fd, k->crtc_id, k->buf[0].fb, 0, 0, &k->conn_id, 1, &k->mode) < 0) { LOG("setcrtc: %s", strerror(errno)); return; }
        k->mode_set = true;
        k->ev_watch = g_unix_fd_add(k->fd, G_IO_IN, drm_event_cb, k);
        LOG("mode %ux%u@%u on %s (%s), guest %ux%u at +%d+%d", k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh,
            k->conn_name, exact ? "exact" : "centered in preferred", w, h, k->ox, k->oy);
        cursor_apply(k, true);   /* SETCRTC may carry the plane's binding over: re-arm, or clear what it holds */
    } else {
        memset(k->buf[0].map, 0, k->buf[0].size); memset(k->buf[1].map, 0, k->buf[1].size);
        cursor_apply(k, false);   /* the same mode, but the scanout may be placed anew (ox/oy): the plane follows */
    }
    rect_add(&k->buf[1 - k->front].dirty, 0, 0, w, h);
    if (!k->flip_pending) { k->st.t_first_damage = now_s(); do_flip(k); }
}

/* the cursor buffer in the driver's cursor size (DRM_CAP_CURSOR_WIDTH/HEIGHT;
 * the legacy cursor ioctls want the whole buffer, the image in its top-left) */
static bool cursor_bo(kms_t *k, dumb_t *b)
{
    if (b->map) return true;
    uint64_t off;
    if (drmModeCreateDumbBuffer(k->fd, k->cursor.cw, k->cursor.ch, 32, 0, &b->handle, &b->pitch, &b->size) < 0) {
        LOG("cursor: create %ux%u: %s", k->cursor.cw, k->cursor.ch, strerror(errno));
        memset(b, 0, sizeof(*b));
        return false;
    }
    /* all or nothing: a handle that cannot be mapped is destroyed, so a later attempt never orphans it */
    if (drmModeMapDumbBuffer(k->fd, b->handle, &off) < 0) { LOG("cursor: map: %s", strerror(errno)); goto undo; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) { LOG("cursor: mmap: %s", strerror(errno)); b->map = NULL; goto undo; }
    return true;
undo:
    drmModeDestroyDumbBuffer(k->fd, b->handle);
    memset(b, 0, sizeof(*b));
    return false;
}

/* libdrm's mode wrappers return -errno (2.4.124: DRM_IOCTL), older releases -1 with errno set */
static int drm_err(int r) { return r < -1 ? -r : errno; }

/* Take the plane's buffer off.  Only an acknowledged clear ends the ownership: a refused one (the atomic plane disable
 * can fail, e.g. -ENOMEM) leaves bo[bound] scanned out, so it stays owned, is never rewritten or freed, and the clear
 * is retried on the next cursor event.  True when the plane holds no buffer of ours. */
static bool cursor_clear(kms_t *k)
{
    if (!k->cursor.on) return true;
    int r = drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0);
    if (r < 0) {
        if (!k->cursor.clear_failed)
            LOG("cursor: clearing the plane: %s: it keeps cursor buffer %d, retried on the next event", strerror(drm_err(r)),
                k->cursor.bound);
        k->cursor.clear_failed = true;
        return false;
    }
    k->cursor.on = false; k->cursor.clear_failed = false;
    return true;
}

static void cursor_apply(kms_t *k, bool image)
{
    if (!k->mode_set || k->cursor.sw) return;
    if (!k->cursor.visible || !k->cursor.have || !k->enabled) { cursor_clear(k); return; }
    if (k->cursor.refused) { cursor_clear(k); return; }   /* this image was refused: off until the next image */
    /* submit unless the plane already holds the desired image (bo[cur]); a remode re-arms it anyway */
    if (image || !k->cursor.on || k->cursor.bound != k->cursor.cur) {
        dumb_t *b = &k->cursor.bo[k->cursor.cur];
        int r = drmModeSetCursor2(k->fd, k->crtc_id, b->handle, k->cursor.cw, k->cursor.ch,
                                  (int32_t)k->cursor.hot_x, (int32_t)k->cursor.hot_y);
        if (r < 0) {
            int e = drm_err(r);
            if (e == ENXIO && !k->cursor.sets) {
                /* the device has no cursor plane (simpledrm): the one case handed to the software cursor */
                LOG("cursor: drmModeSetCursor2 %ux%u: %s (no hardware cursor on %s): software cursor in the copied frames%s",
                    k->cursor.cw, k->cursor.ch, strerror(e), k->conn_name,
                    k->zero_copy ? " - but this scanout is zero-copy, so it stays invisible (use --kms-copy)" : "");
                k->cursor.sw = true;
                /* hand the saved glyph over now: the transition may come from kms_scanout (a copied scanout starting
                 * or resuming), where no cursor event follows; its own flip, or kms_cursor's, draws it */
                sw_cursor_place(k, k->cursor.visible, k->cursor.x, k->cursor.y);
                return;
            }
            /* any other refusal, or ENXIO after the plane worked: the plane keeps what it held (the kernel did not
             * switch); it stays the cursor's only owner and is cleared, never left on the previous image; the next
             * image is tried again */
            k->cursor.refused = true;
            if (cursor_clear(k))
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane is cleared until the next image", k->cursor.cw,
                    k->cursor.ch, strerror(e));
            else
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane still holds cursor buffer %d", k->cursor.cw, k->cursor.ch,
                    strerror(e), k->cursor.bound);
            return;
        }
        k->cursor.on = true; k->cursor.bound = k->cursor.cur; k->cursor.sets++;
        k->cursor.refused = false; k->cursor.clear_failed = false;
    }
    int r = drmModeMoveCursor(k->fd, k->crtc_id, k->cursor.x + k->ox, k->cursor.y + k->oy);
    if (r < 0 && !k->cursor.move_failed)
        LOG("cursor: drmModeMoveCursor: %s: the plane stays where it was until a move is accepted", strerror(drm_err(r)));
    k->cursor.move_failed = r < 0;
    k->cursor.moves++;
}

/* the arrow drawn when the guest's glyph is empty and no earlier glyph was good
 * ('#' black, 'W' white, ' ' clear), doubled for a HiDPI scanout */
static const char *const arrow_rows[] = {
    "W", "WW", "W#W", "W##W", "W###W", "W####W", "W#####W", "W######W", "W#######W", "W########W",
    "W#####WWWWW", "W##W##W", "W#W W##W", "WW  W##W", "W    W##W", "     W##W", "      WW",
};
static void sw_cursor_builtin(kms_t *k)
{
    const uint32_t S = 2, W = 11 * S, H = 17 * S;
    uint32_t *img = calloc((size_t)W * H, 4);
    if (!img) return;
    for (uint32_t r = 0; r < 17; r++)
        for (uint32_t c = 0; arrow_rows[r][c]; c++) {
            uint32_t v = arrow_rows[r][c] == '#' ? 0xff000000u : arrow_rows[r][c] == 'W' ? 0xffffffffu : 0;
            for (uint32_t i = 0; i < S * S; i++) img[(r * S + i / S) * W + c * S + i % S] = v;
        }
    free(k->cursor.img);
    k->cursor.img = img; k->cursor.iw = W; k->cursor.ih = H; k->cursor.ihx = S; k->cursor.ihy = S;
    LOG("cursor: the guest's glyph is empty: drawing a built-in %ux%u arrow", W, H);
}

static void sw_cursor_damage(kms_t *k, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    rect_add(&k->buf[0].dirty, x, y, (int)w, (int)h);
    rect_add(&k->buf[1].dirty, x, y, (int)w, (int)h);
}

/* premultiplied ARGB8888 over the XRGB8888 copy of the frame, clipped to the scanout and the mode */
static void sw_cursor_blend(kms_t *k, dumb_t *b)
{
    if (!k->cursor.sw || !k->cursor.dw || !k->cursor.img || !b->map) return;
    for (uint32_t r = 0; r < k->cursor.dh; r++) {
        int gy = k->cursor.dy + (int)r, py = gy + k->oy;
        if (gy < 0 || gy >= (int)k->sh || py < 0 || py >= k->mode.vdisplay) continue;
        uint32_t *dst = (uint32_t *)(b->map + (size_t)py * b->pitch);
        const uint32_t *src = k->cursor.img + (size_t)r * k->cursor.iw;
        for (uint32_t c = 0; c < k->cursor.dw; c++) {
            int gx = k->cursor.dx + (int)c, px = gx + k->ox;
            if (gx < 0 || gx >= (int)k->sw || px < 0 || px >= k->mode.hdisplay) continue;
            uint32_t sp = src[c], a = sp >> 24;
            if (!a) continue;
            if (a == 255) { dst[px] = sp; continue; }
            uint32_t d = dst[px], o = 0xff000000u;
            for (int sh = 0; sh < 24; sh += 8) {
                uint32_t v = ((sp >> sh) & 0xff) + ((((d >> sh) & 0xff) * (255 - a) + 127) / 255);
                o |= (v > 255 ? 255 : v) << sh;
            }
            dst[px] = o;
        }
    }
}

/* new state for the software cursor: the old rectangle and the new one are damaged (re-copied, then blended) */
static void sw_cursor_place(kms_t *k, bool visible, int32_t x, int32_t y)
{
    if (k->cursor.dw) sw_cursor_damage(k, k->cursor.dx, k->cursor.dy, k->cursor.dw, k->cursor.dh);
    k->cursor.visible = visible; k->cursor.x = x; k->cursor.y = y;
    k->cursor.dw = k->cursor.dh = 0;
    if (visible && k->cursor.img) {
        k->cursor.dx = x + (int32_t)k->cursor.gx - (int32_t)k->cursor.ihx;
        k->cursor.dy = y + (int32_t)k->cursor.gy - (int32_t)k->cursor.ihy;
        k->cursor.dw = k->cursor.iw; k->cursor.dh = k->cursor.ih;
        sw_cursor_damage(k, x, y, k->cursor.dw, k->cursor.dh);
    }
    k->cursor.moves++;
}

/* ... and shown: a flip now, or after the pending one */
static void sw_cursor_set(kms_t *k, bool visible, int32_t x, int32_t y)
{
    sw_cursor_place(k, visible, x, y);
    if (!k->mode_set || !k->enabled || k->zero_copy) return;
    if (k->st.t_first_damage == 0) k->st.t_first_damage = now_s();
    if (!k->flip_pending) do_flip(k); else k->damage_while_pending = true;
}

void kms_cursor(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y,
                bool define, bool visible, int32_t x, int32_t y)
{
    if (!k) return;
    if (define && argb && w && h) {               /* the software cursor's copy of the image */
        bool any = false;
        for (size_t i = 0; i < (size_t)w * h && !any; i++) any = (argb[i] >> 24) != 0;
        k->cursor.gx = hot_x; k->cursor.gy = hot_y;
        if (any) {
            uint32_t *n = realloc(k->cursor.img, (size_t)w * h * 4);
            if (n) { memcpy(n, argb, (size_t)w * h * 4); k->cursor.img = n; k->cursor.iw = w; k->cursor.ih = h;
                     k->cursor.ihx = hot_x; k->cursor.ihy = hot_y; }
            else { free(k->cursor.img); k->cursor.img = NULL; LOG("cursor: no memory for a %ux%u image: none drawn", w, h); }
        } else if (!k->cursor.img) {
            sw_cursor_builtin(k);
        }
    }
    if (k->cursor.sw) { sw_cursor_set(k, visible, x, y); return; }
    if (!k->cursor.cw) {
        uint64_t cw = 64, ch = 64;
        drmGetCap(k->fd, DRM_CAP_CURSOR_WIDTH, &cw);
        drmGetCap(k->fd, DRM_CAP_CURSOR_HEIGHT, &ch);
        k->cursor.cw = (uint32_t)cw; k->cursor.ch = (uint32_t)ch;
        LOG("cursor: hardware plane %ux%u on %s", k->cursor.cw, k->cursor.ch, k->conn_name);
    }
    if (define && argb && w && h) {
        /* never the buffer the plane holds (it stays untouched until the kernel switched away from it) */
        int next = k->cursor.on ? 1 - k->cursor.bound : 1 - k->cursor.cur;
        dumb_t *b = &k->cursor.bo[next];
        k->cursor.refused = false;                  /* a refusal belongs to its image: this one gets its own attempt */
        if (!cursor_bo(k, b)) {                      /* no buffer for this image: no image to show until the next */
            k->cursor.have = false;
            k->cursor.visible = visible; k->cursor.x = x; k->cursor.y = y;
            cursor_clear(k);
            return;
        }
        memset(b->map, 0, b->size);
        uint32_t cw = MIN(w, k->cursor.cw), ch = MIN(h, k->cursor.ch);
        for (uint32_t r = 0; r < ch; r++) memcpy(b->map + (size_t)r * b->pitch, argb + (size_t)r * w, (size_t)cw * 4);
        if (w > k->cursor.cw || h > k->cursor.ch) LOG("cursor: image %ux%u clipped to the %ux%u plane", w, h, k->cursor.cw, k->cursor.ch);
        k->cursor.cur = next; k->cursor.w = w; k->cursor.h = h; k->cursor.hot_x = hot_x; k->cursor.hot_y = hot_y;
        k->cursor.have = true;
    }
    k->cursor.visible = visible; k->cursor.x = x; k->cursor.y = y;
    cursor_apply(k, define && argb);
    if (k->cursor.sw) sw_cursor_set(k, visible, x, y);   /* the plane just failed: from now on in software */
}

void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h)
{
    if (!k->mode_set || !k->enabled || k->zero_copy) return;   /* zero-copy: the panel reads the memfd itself */
    k->spix = pix; k->sstride = stride;
    rect_add(&k->buf[0].dirty, x, y, w, h);
    rect_add(&k->buf[1].dirty, x, y, w, h);
    if (k->st.t_first_damage == 0) k->st.t_first_damage = now_s();
    if (!k->flip_pending) do_flip(k); else k->damage_while_pending = true;
}

void kms_stats(kms_t *k, FILE *out, bool reset)
{
    double now = now_s(), dt = k->st.t_last_print ? now - k->st.t_last_print : 0;
    fprintf(out, "kms: %s %ux%u@%u%s: flips %llu (%.1f/s), damage->vblank avg %.2f ms max %.2f ms, copy avg %.3f ms max %.3f ms, %.1f MB copied\n",
            k->conn_name, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->zero_copy ? " zero-copy" : "", (unsigned long long)k->st.flips,
            dt > 0 ? k->st.flips / dt : 0.0, k->st.flips ? k->st.lat_sum / k->st.flips * 1e3 : 0.0, k->st.lat_max * 1e3,
            k->st.flips ? k->st.copy_sum / k->st.flips * 1e3 : 0.0, k->st.copy_max * 1e3, k->st.bytes / 1e6);
    if (k->cursor.cw)
        fprintf(out, "kms: cursor %ux%u plane: %llu images, %llu moves%s\n", k->cursor.cw, k->cursor.ch,
                (unsigned long long)k->cursor.sets, (unsigned long long)k->cursor.moves, k->cursor.sw ? " (no plane: software cursor)" : "");
    if (reset) { memset(&k->st, 0, sizeof(k->st)); }
    k->st.t_last_print = now;
}

bool kms_dump_front(kms_t *k, const char *path)
{
    if (!k->mode_set || k->zero_copy) return false;   /* zero-copy: the VRAM dump is the screen */
    dumb_t *b = &k->buf[k->front];
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%u %u\n255\n", k->mode.hdisplay, k->mode.vdisplay);
    for (uint32_t y = 0; y < k->mode.vdisplay; y++) {
        const uint8_t *row = b->map + (size_t)y * b->pitch;
        for (uint32_t x = 0; x < k->mode.hdisplay; x++) { fputc(row[x*4+2], f); fputc(row[x*4+1], f); fputc(row[x*4], f); }
    }
    fclose(f);
    return true;
}

void kms_close(kms_t *k)
{
    if (!k) return;
    if (k->ev_watch) g_source_remove(k->ev_watch);
    if (k->saved && k->saved->mode_valid)
        drmModeSetCrtc(k->fd, k->saved->crtc_id, k->saved->buffer_id, k->saved->x, k->saved->y, &k->conn_id, 1, &k->saved->mode);
    else if (k->mode_set)
        drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    if (k->saved) drmModeFreeCrtc(k->saved);
    int cr = k->cursor.on ? drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0) : 0;
    if (cr < 0)   /* terminal: the handle of the still-bound buffer is left to the kernel, released with the fd */
        LOG("cursor: close: clearing the plane: %s: cursor buffer %d stays bound; its handle is released with the device",
            strerror(drm_err(cr)), k->cursor.bound);
    for (int i = 0; i < 2; i++) {
        dumb_t *b = &k->cursor.bo[i];
        if (cr < 0 && i == k->cursor.bound) {   /* our mapping goes regardless; the GEM handle stays */
            if (b->map) munmap(b->map, b->size);
            memset(b, 0, sizeof(*b));
        } else {
            dumb_destroy(k, b);
        }
    }
    free(k->cursor.img);
    zc_release(k);
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
    drmDropMaster(k->fd);
    close(k->fd);
    g_free(k->edid);
    g_free(k);
}
