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
#include <sys/sysmacros.h>
#include <linux/udmabuf.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <drm_fourcc.h>
#include "kms-sink.h"

#define LOG(...) do { fprintf(stderr, "kms: " __VA_ARGS__); fputc('\n', stderr); } while (0)

typedef struct { int x0, y0, x1, y1; bool any; } rect_t;
typedef struct { uint32_t handle, pitch, fb; uint64_t size; uint8_t *map; rect_t dirty; uint64_t epoch; } dumb_t;
/* who presents the cursor: undecided until the first acknowledged SetCursor2 (plane) or the no-plane ENXIO (software) */
enum { CUR_PROBE, CUR_PLANE, CUR_SW };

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
    /* the connector as last read (kms_open_ex / kms_refresh_connector): its modes and physical size (the provider) */
    drmModeModeInfo *modes; int nmodes; uint16_t mm_w, mm_h; bool connected; drmModeConnection connection;
    /* the last zero-copy refusal: the step that refused and its errno (kms_get_state; the cross-GPU comparison) */
    int zc_errno; char zc_step[24];
    /* the last scan-out setup the kernel refused (kms_get_state; a runtime attach refuses on it), 0: none */
    int setup_errno; char setup_step[16];
    /* the route before this sink changed anything (kms_open_ex with free_crtc), restored by kms_close:
     * orig_crtc lit the connector (0: it was dark) together with orig_conns (the connector and its clones) in
     * orig_saved's mode/fb; crtc_touched: a SetCrtc of ours put the connector on crtc_id.  DPMS: the connector's value
     * before open (dpms_prop 0: no DPMS property; dpms_set: open changed it). */
    bool route_kept, crtc_touched;
    uint32_t orig_crtc; drmModeCrtc *orig_saved; uint32_t *orig_conns; int norig_conns;
    uint32_t dpms_prop; uint64_t dpms_orig; bool dpms_set;
    /* Entry points (kms_scanout, kms_update, kms_cursor) only record the desired state; the checked commits below change
     * the acknowledged fields (mode_set, zero_copy, mode, front, the cursor's on/bound) and say so in the log.
     * crtc_epoch: ++ on every acknowledged CRTC configuration (mode set, zero-copy switch, scanout off->on).
     * scan_epoch: ++ on every geometry or on/off change; a buffer of an older epoch is redrawn whole before it is shown.
     * flips_abandoned: completions still owed for flips a transition stopped waiting for (swallowed on arrival). */
    uint64_t crtc_epoch, scan_epoch;
    uint32_t flips_abandoned;
    bool flip_failed, off_failed, setup_failed;   /* log latches: one line per failure streak */
    int flip_errno;                              /* the most recent refused flip */
    /* hardware cursor: two buffers of the driver's cursor size, alternated per image */
    /* the cursor: desired (have/cur/hot, visible, x, y) and acknowledged (on, bound, epoch) plane state */
    struct { dumb_t bo[2]; int cur; uint32_t cw, ch, w, h, hot_x, hot_y; int32_t x, y; bool have, visible, on; uint64_t sets, moves;
             int owner;                  /* CUR_PROBE, CUR_PLANE or CUR_SW; never leaves PLANE or SW */
             bool refused;               /* the plane refused the current image in CRTC configuration refused_epoch */
             uint64_t refused_epoch;
             int bound;                  /* while on: the buffer the plane holds (kernel-acknowledged), never rewritten */
             uint64_t epoch;             /* crtc_epoch of the last acknowledged SetCursor2 */
             bool clear_failed;          /* the last clear was refused: the plane still holds bo[bound]; retried */
             bool move_failed;           /* the last MoveCursor was refused (logged once) */
             bool probed;                /* PROBE without a plane buffer: the no-plane probe was made for this image */
             bool copy_lost;             /* PROBE: the software copy of the current image could not be kept */
             int error;                  /* last failed cursor allocation, submit or move */
             /* software cursor (no cursor plane, e.g. simpledrm): its own copy, blended into the copied frames at x, y */
             uint32_t *img, iw, ih; int32_t dx, dy; uint32_t dw, dh; } cursor;
    /* stats */
    struct { uint64_t flips, bytes; double lat_sum, lat_max, copy_sum, copy_max; double t_first_damage; double t_last_print; } st;
};

static void cursor_sync(kms_t *k);
static bool cursor_clear(kms_t *k);
static void sw_cursor_blend(kms_t *k, dumb_t *b);
static void sw_cursor_place(kms_t *k);
static int drm_err(int r);

static void zc_refused(kms_t *k, const char *step, int err)
{
    k->zc_errno = err;
    snprintf(k->zc_step, sizeof(k->zc_step), "%s", step);
}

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
    if (fstat(memfd, &st) < 0) { zc_refused(k, "fstat", errno); return false; }
    if (aoff + alen > (uint64_t)st.st_size) { LOG("zero-copy: scanout beyond the memfd"); zc_refused(k, "range", ERANGE); return false; }
    int seals = fcntl(memfd, F_GET_SEALS);
    if (seals < 0 || !(seals & F_SEAL_SHRINK)) {
        if (fcntl(memfd, F_ADD_SEALS, F_SEAL_SHRINK) < 0) {
            int e = errno;
            LOG("zero-copy: memfd cannot be sealed (F_SEAL_SHRINK): %s", strerror(e)); zc_refused(k, "seal", e); return false;
        }
    }
    int ufd = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    if (ufd < 0) {
        int e = errno;
        LOG("zero-copy: /dev/udmabuf: %s", strerror(e)); zc_refused(k, "udmabuf", e); return false;
    }
    /* only the scanout region: udmabuf refuses buffers above its size_limit_mb (64 MB by default) */
    struct udmabuf_create c = { .memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .offset = aoff, .size = alen };
    int dmabuf = ioctl(ufd, UDMABUF_CREATE, &c);
    int e = dmabuf < 0 ? errno : 0;
    close(ufd);
    if (dmabuf < 0) {
        LOG("zero-copy: UDMABUF_CREATE (offset %llu, %llu bytes): %s", (unsigned long long)aoff, (unsigned long long)alen, strerror(e));
        zc_refused(k, "udmabuf", e); return false;
    }
    uint32_t handle;
    int pr = drmPrimeFDToHandle(k->fd, dmabuf, &handle);
    if (pr < 0) {
        int e = drm_err(pr);
        LOG("zero-copy: drmPrimeFDToHandle: %s", strerror(e)); zc_refused(k, "prime-import", e); close(dmabuf); return false;
    }
    k->zc_memfd = memfd; k->zc_dmabuf = dmabuf; k->zc_handle = handle; k->zc_off = aoff; k->zc_len = alen;
    return true;
}

/* scans the import out in `mode`; the sink's mode is the caller's to commit after this acknowledgement */
static bool zc_setup_fb(kms_t *k, uint32_t w, uint32_t h, uint32_t stride, uint32_t offset, const drmModeModeInfo *mode)
{
    uint32_t handles[4] = { k->zc_handle }, pitches[4] = { stride }, offsets[4] = { offset }, fb;
    int ar = drmModeAddFB2(k->fd, w, h, DRM_FORMAT_XRGB8888, handles, pitches, offsets, &fb, 0);
    if (ar < 0) {
        int e = drm_err(ar);
        LOG("zero-copy: drmModeAddFB2 %ux%u pitch %u offset %u: %s", w, h, stride, offset, strerror(e));
        zc_refused(k, "addfb2", e); return false;
    }
    int sr = drmModeSetCrtc(k->fd, k->crtc_id, fb, 0, 0, &k->conn_id, 1, (drmModeModeInfoPtr)mode);
    if (sr < 0) {
        int e = drm_err(sr);
        LOG("zero-copy: drmModeSetCrtc: %s", strerror(e)); zc_refused(k, "setcrtc", e); drmModeRmFB(k->fd, fb); return false;
    }
    if (k->zc_fb) drmModeRmFB(k->fd, k->zc_fb);
    k->crtc_touched = true;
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

/* a frame buffer of the mode's size; on failure *why names the step (the caller rolls the whole mode set back) */
static bool dumb_create(kms_t *k, dumb_t *b, uint32_t w, uint32_t h, const char **why)
{
    uint64_t off;
    if (drmModeCreateDumbBuffer(k->fd, w, h, 32, 0, &b->handle, &b->pitch, &b->size) < 0) { *why = "create dumb"; return false; }
    if (drmModeAddFB(k->fd, w, h, 24, 32, b->pitch, b->handle, &b->fb) < 0) { *why = "addfb"; return false; }
    if (drmModeMapDumbBuffer(k->fd, b->handle, &off) < 0) { *why = "map dumb"; return false; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) { b->map = NULL; *why = "mmap dumb"; return false; }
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

/* Open-time DPMS metadata and transition. A missing property descriptor could itself have been the DPMS property. */
static bool read_open_dpms(kms_t *k, drmModeConnector *c, int *dpms_error)
{
    if (dpms_error) *dpms_error = 0;
    errno = 0;
    drmModeObjectProperties *props = drmModeObjectGetProperties(k->fd, c->connector_id, DRM_MODE_OBJECT_CONNECTOR);
    if (!props) {
        if (dpms_error) *dpms_error = errno ? errno : EIO;
        return false;
    }
    for (uint32_t i = 0; i < props->count_props; i++) {
        errno = 0;
        drmModePropertyRes *p = drmModeGetProperty(k->fd, props->props[i]);
        if (!p) {
            if (dpms_error && !*dpms_error) *dpms_error = errno ? errno : EIO;
            continue;
        }
        if (!strcmp(p->name, "DPMS")) {
            k->dpms_prop = p->prop_id; k->dpms_orig = props->prop_values[i];
            /* A strict attach with a prior metadata error is already refused; do not change DPMS afterward. */
            if (k->dpms_orig != DRM_MODE_DPMS_ON && (!dpms_error || !*dpms_error)) {
                errno = 0;
                int r = drmModeConnectorSetProperty(k->fd, c->connector_id, p->prop_id, DRM_MODE_DPMS_ON);
                if (r == 0) k->dpms_set = true;
                else if (dpms_error && !*dpms_error) {
                    int e = r < 0 ? drm_err(r) : EIO;
                    *dpms_error = e ? e : EIO;
                }
            }
        }
        drmModeFreeProperty(p);
    }
    drmModeFreeObjectProperties(props);
    return true;
}

/* The EDID ID comes from the same GetConnector result as the connection and modes. The blob may disappear before it
 * is fetched; refresh then retains the prior snapshot, while open keeps any partial EDID as before. */
static bool read_connector_edid(kms_t *k, drmModeConnector *c, uint8_t **out, uint32_t *len)
{
    *out = NULL; *len = 0;
    if (c->count_props < 0 || (c->count_props && (!c->props || !c->prop_values))) return false;
    bool ok = true;
    for (int i = 0; i < c->count_props; i++) {
        drmModePropertyRes *p = drmModeGetProperty(k->fd, c->props[i]);
        if (!p) { ok = false; continue; }
        if (!strcmp(p->name, "EDID") && (p->flags & DRM_MODE_PROP_BLOB) && c->prop_values[i]) {
            drmModePropertyBlobRes *b = drmModeGetPropertyBlob(k->fd, c->prop_values[i]);
            if (!b) ok = false;
            else if (b->length >= 128) { g_free(*out); *out = g_memdup2(b->data, b->length); *len = b->length; }
            if (b) drmModeFreePropertyBlob(b);
        }
        drmModeFreeProperty(p);
    }
    return ok;
}
/* open: the EDID as far as it can be read (the start-time --kms behaviour), DPMS on */
static int find_edid(kms_t *k, drmModeConnector *c, bool strict_dpms)
{
    uint8_t *e = NULL; uint32_t n = 0;
    int dpms_error = 0;
    if (read_open_dpms(k, c, strict_dpms ? &dpms_error : NULL))
        (void)read_connector_edid(k, c, &e, &n);
    g_free(k->edid); k->edid = e; k->edid_len = n;
    return dpms_error;
}

/* the connector's modes, physical size and connection as the provider reports them */
static void keep_connector(kms_t *k, drmModeConnector *c)
{
    g_free(k->modes);
    k->modes = c->count_modes > 0 ? g_memdup2(c->modes, sizeof(drmModeModeInfo) * (size_t)c->count_modes) : NULL;
    k->nmodes = c->count_modes > 0 ? c->count_modes : 0;
    k->mm_w = (uint16_t)MIN(c->mmWidth, 0xffffu); k->mm_h = (uint16_t)MIN(c->mmHeight, 0xffffu);
    k->connection = c->connection;
    k->connected = c->connection == DRM_MODE_CONNECTED;
}

static const char *connection_name(drmModeConnection c)
{
    if (c == DRM_MODE_CONNECTED) return "connected";
    if (c == DRM_MODE_DISCONNECTED) return "disconnected";
    return "unknown";
}

/* A CRTC this connector may take, from a qualified inventory: every other connector and every encoder that lights
 * something must be read, else the occupancy is unknown and nothing is taken (*code -EIO).  A CRTC is occupied when
 * another connector's encoder drives it (several connectors may share one: clones).  The pick is the connector's
 * current CRTC when no other connector shares it, else the first CRTC that one of its encoders can drive
 * (possible_crtcs: bit i = res->crtcs[i], i < 32) and that lights no connector (*code -EBUSY when none).
 * The route before any change is kept for kms_close: the current CRTC, its state and every connector it lights. */
static int crtc_index_of(drmModeRes *res, uint32_t id)
{
    for (int i = 0; i < res->count_crtcs; i++) if (res->crtcs[i] == id) return i;
    return -1;
}
static uint32_t free_crtc_for(kms_t *k, drmModeRes *res, drmModeConnector *conn, char *why, size_t n, int *code)
{
    int nc = res->count_crtcs > 0 ? res->count_crtcs : 0;
    uint32_t *lit = g_new0(uint32_t, nc ? nc : 1);           /* per CRTC index: how many other connectors it lights */
    g_autofree char *first = g_new0(char, (size_t)(nc ? nc : 1) * 32);   /* per CRTC index: the first of them */
    uint32_t *peers = g_new0(uint32_t, res->count_connectors + 1);       /* other connectors and their CRTC */
    uint32_t *peer_crtc = g_new0(uint32_t, res->count_connectors + 1);
    int npeers = 0;
    uint32_t pick = 0, cur_crtc = 0;
    *code = -EIO;
    for (int i = 0; i < res->count_connectors; i++) {
        if (res->connectors[i] == conn->connector_id) continue;
        drmModeConnector *o = drmModeGetConnector(k->fd, res->connectors[i]);
        if (!o) { snprintf(why, n, "connector %u cannot be read: which CRTCs are free is unknown", res->connectors[i]); goto out; }
        uint32_t crtc = 0;
        if (o->encoder_id) {
            drmModeEncoder *e = drmModeGetEncoder(k->fd, o->encoder_id);
            if (!e) {
                snprintf(why, n, "encoder %u of connector %u cannot be read: which CRTCs are free is unknown", o->encoder_id,
                         o->connector_id);
                drmModeFreeConnector(o);
                goto out;
            }
            crtc = e->crtc_id;
            drmModeFreeEncoder(e);
        }
        if (crtc) {
            int x = crtc_index_of(res, crtc);
            if (x < 0) {
                snprintf(why, n, "connector %u is lit by CRTC %u, which the card does not list", o->connector_id, crtc);
                drmModeFreeConnector(o);
                goto out;
            }
            if (!lit[x]++)
                snprintf(first + (size_t)x * 32, 32, "%s-%u", drmModeGetConnectorTypeName(o->connector_type) ?: "Unknown",
                         o->connector_type_id);
            peers[npeers] = o->connector_id; peer_crtc[npeers] = crtc; npeers++;
        }
        drmModeFreeConnector(o);
    }
    if (conn->encoder_id) {
        drmModeEncoder *cur = drmModeGetEncoder(k->fd, conn->encoder_id);
        if (!cur) { snprintf(why, n, "the current encoder %u of %s cannot be read", conn->encoder_id, k->conn_name); goto out; }
        cur_crtc = cur->crtc_id;
        drmModeFreeEncoder(cur);
    }
    if (cur_crtc) {
        int x = crtc_index_of(res, cur_crtc);
        if (x < 0) { snprintf(why, n, "%s is lit by CRTC %u, which the card does not list", k->conn_name, cur_crtc); goto out; }
        if (!lit[x]) pick = cur_crtc;
    }
    for (int i = 0; i < conn->count_encoders && !pick; i++) {
        drmModeEncoder *e = drmModeGetEncoder(k->fd, conn->encoders[i]);
        if (!e) continue;                                     /* an encoder that cannot be read is not used */
        for (int c = 0; c < nc && c < 32 && !pick; c++)
            if ((e->possible_crtcs & (1u << c)) && !lit[c]) pick = res->crtcs[c];
        drmModeFreeEncoder(e);
    }
    if (!pick) {
        GString *g = g_string_new(NULL);
        for (int c = 0; c < nc; c++)
            if (lit[c]) g_string_append_printf(g, "%s%s%s on CRTC %u", g->len ? ", " : "", first + (size_t)c * 32,
                                               lit[c] > 1 ? " and clones" : "", res->crtcs[c]);
        snprintf(why, n, "no free CRTC for %s: every CRTC it can use lights another connector (%s)", k->conn_name,
                 g->len ? g->str : "none listed");
        g_string_free(g, TRUE);
        *code = -EBUSY;
        goto out;
    }
    /* the route to restore: the current CRTC (if any), its state and every connector it lights */
    k->route_kept = true;
    k->orig_crtc = cur_crtc;
    if (cur_crtc) {
        k->orig_saved = drmModeGetCrtc(k->fd, cur_crtc);
        if (!k->orig_saved) { snprintf(why, n, "CRTC %u cannot be read: the route to restore is unknown", cur_crtc); pick = 0; goto out; }
        k->orig_conns = g_new0(uint32_t, npeers + 1);
        k->orig_conns[k->norig_conns++] = conn->connector_id;
        for (int i = 0; i < npeers; i++) if (peer_crtc[i] == cur_crtc) k->orig_conns[k->norig_conns++] = peers[i];
    }
    *code = 0;
out:
    g_free(lit); g_free(peers); g_free(peer_crtc);
    return pick;
}

kms_t *kms_open(const char *spec, bool verbose)
{
    kms_open_opts o = { .verbose = verbose };
    return kms_open_ex(spec, &o, NULL, 0, NULL);
}

kms_t *kms_open_ex(const char *spec, const kms_open_opts *o, char *err, size_t errlen, int *code)
{
#define OPEN_FAIL(c, ...) do { char m_[256]; snprintf(m_, sizeof(m_), __VA_ARGS__); LOG("%s", m_); \
                               if (err && errlen) { snprintf(err, errlen, "%s", m_); } \
                               if (code) { *code = (c); } \
                               goto fail; } while (0)
    g_autofree char *path = g_strdup(spec);
    char *want = strchr(path, ':');
    if (want) *want++ = 0;
    kms_t *k = g_new0(kms_t, 1);
    bool master = false;
    drmModeRes *res = NULL;
    drmModeConnector *conn = NULL;
    k->verbose = o->verbose; k->allow_zc = true; k->zc_memfd = -1; k->zc_dmabuf = -1;
    char procfd[64];
    const char *open_path = path;
    if (o->use_path_fd) {
        snprintf(procfd, sizeof(procfd), "/proc/self/fd/%d", o->path_fd);
        open_path = procfd;
    }
    k->fd = open(open_path, O_RDWR | O_CLOEXEC);
    if (k->fd < 0) { int e = errno; OPEN_FAIL(-e, "open %s: %s", path, strerror(e)); }
    if (o->check_rdev) {   /* retain the final device-number check on the opened file */
        struct stat st;
        if (fstat(k->fd, &st) < 0 || !S_ISCHR(st.st_mode) || (uint64_t)st.st_rdev != o->rdev)
            OPEN_FAIL(-ENODEV, "%s is not the probed device %s (%u:%u)", path, o->card_name ? o->card_name : "",
                      major((dev_t)o->rdev), minor((dev_t)o->rdev));
    }
    if (o->card_name && o->card_name[0]) snprintf(k->card, sizeof(k->card), "%s", o->card_name);
    else snprintf(k->card, sizeof(k->card), "%s", strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
    int mr = drmSetMaster(k->fd);
    if (mr < 0) {
        int e = drm_err(mr);
        OPEN_FAIL(-e, "drmSetMaster %s: %s (another DRM master - a compositor, X server or qdev-host - holds the device?)",
                  path, strerror(e));
    }
    master = true;
    res = drmModeGetResources(k->fd);
    if (!res) OPEN_FAIL(-ENODEV, "%s: no mode resources (not a KMS device?)", path);
    for (int i = 0; i < res->count_connectors && !conn; i++) {
        drmModeConnector *c = drmModeGetConnector(k->fd, res->connectors[i]);
        if (!c) continue;
        char name[32];
        snprintf(name, sizeof(name), "%s-%u", drmModeGetConnectorTypeName(c->connector_type) ?: "Unknown", c->connector_type_id);
        bool match = want ? !strcmp(name, want) : (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0);
        if (match) { conn = c; snprintf(k->conn_name, sizeof(k->conn_name), "%s", name); }
        else drmModeFreeConnector(c);
    }
    if (!conn) OPEN_FAIL(-ENOENT, "%s: connector %s not found", path, want ? want : "(any connected)");
    if (conn->connection != DRM_MODE_CONNECTED || conn->count_modes == 0) {
        if (o->require_connected) OPEN_FAIL(-ENOTCONN, "%s: %s is disconnected", path, k->conn_name);
        LOG("%s: %s is not connected (yet)", path, k->conn_name);
    }
    k->conn_id = conn->connector_id;
    if (o->free_crtc) {
        char why[256] = "";
        int fc = 0;
        k->crtc_id = free_crtc_for(k, res, conn, why, sizeof(why), &fc);
        if (!k->crtc_id) OPEN_FAIL(fc ? fc : -EBUSY, "%s", why);
    } else {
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
        if (!k->crtc_id) OPEN_FAIL(-ENODEV, "no CRTC for %s", k->conn_name);
    }
    k->saved = drmModeGetCrtc(k->fd, k->crtc_id);
    int property_error = find_edid(k, conn, o->strict_dpms);
    if (property_error) OPEN_FAIL(-property_error, "%s: %s: connector properties or DPMS-on: %s",
                                  path, k->conn_name, strerror(property_error));
    keep_connector(k, conn);
    if (conn->count_modes) k->mode = conn->modes[0];   /* preferred first */
    for (int i = 0; i < conn->count_modes; i++) if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) { k->mode = conn->modes[i]; break; }
    LOG("%s %s: crtc %u, %d modes, preferred %ux%u@%u, EDID %u bytes", k->card, k->conn_name, k->crtc_id,
        conn->count_modes, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->edid_len);
    drmModeFreeConnector(conn);
    drmModeFreeResources(res);
    if (code) *code = 0;
    return k;
fail:
    if (conn) drmModeFreeConnector(conn);
    if (res) drmModeFreeResources(res);
    if (k->dpms_set) {
        int r = drmModeConnectorSetProperty(k->fd, k->conn_id, k->dpms_prop, k->dpms_orig);
        if (r < 0) {
            int e = drm_err(r);
            LOG("open: restoring DPMS %llu: %s", (unsigned long long)k->dpms_orig, strerror(e));
            if (err && errlen) {
                size_t used = strnlen(err, errlen);
                if (used < errlen) snprintf(err + used, errlen - used, " (DPMS restore refused: %s)", strerror(e));
            }
        }
    }
    if (master) drmDropMaster(k->fd);
    if (k->fd >= 0) close(k->fd);
    if (k->orig_saved) drmModeFreeCrtc(k->orig_saved);
    if (k->saved) drmModeFreeCrtc(k->saved);
    g_free(k->orig_conns);
    g_free(k->edid);
    g_free(k->modes);
    g_free(k);
    return NULL;
#undef OPEN_FAIL
}

bool kms_refresh_connector_if_status(kms_t *k, const char *expected)
{
    drmModeConnector *c = drmModeGetConnector(k->fd, k->conn_id);
    if (!c) return false;
    if (expected && strcmp(connection_name(c->connection), expected)) { drmModeFreeConnector(c); return false; }
    uint8_t *e; uint32_t n;
    if (!read_connector_edid(k, c, &e, &n)) { g_free(e); drmModeFreeConnector(c); return false; }
    g_free(k->edid); k->edid = e; k->edid_len = n;   /* one probe: connection, modes, size and EDID together */
    keep_connector(k, c);
    drmModeFreeConnector(c);
    return true;
}
bool kms_refresh_connector(kms_t *k) { return kms_refresh_connector_if_status(k, NULL); }
int kms_modes(kms_t *k, const struct _drmModeModeInfo **modes) { *modes = k->modes; return k->nmodes; }
void kms_mm(kms_t *k, uint16_t *w, uint16_t *h) { *w = k->mm_w; *h = k->mm_h; }
const char *kms_card_name(kms_t *k) { return k->card; }
bool kms_connected(kms_t *k) { return k->connected; }
const char *kms_observed_status(kms_t *k) { return connection_name(k->connection); }
void kms_get_state(kms_t *k, kms_state *st)
{
    memset(st, 0, sizeof(*st));
    st->mode_set = k->mode_set; st->enabled = k->enabled; st->zero_copy = k->zero_copy;
    st->mode_w = k->mode.hdisplay; st->mode_h = k->mode.vdisplay; st->mode_hz = k->mode.vrefresh;
    st->exact = k->mode_set && k->mode.hdisplay == k->sw && k->mode.vdisplay == k->sh;
    st->ox = k->ox; st->oy = k->oy;
    st->zc_errno = k->zc_errno; snprintf(st->zc_step, sizeof(st->zc_step), "%s", k->zc_step);
    st->flips_in_flight = (uint32_t)k->flip_pending + k->flips_abandoned;
    st->crtc_id = k->crtc_id;
    st->setup_errno = k->setup_errno; snprintf(st->setup_step, sizeof(st->setup_step), "%s", k->setup_step);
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

/* copy the dirty part of the scanout into buffer b, placed at ox/oy in a mode of mw x mh */
static uint64_t copy_dirty_at(kms_t *k, dumb_t *b, int ox, int oy, int mw, int mh)
{
    if (!b->dirty.any || !k->spix) return 0;
    int x0 = MAX(b->dirty.x0, 0), y0 = MAX(b->dirty.y0, 0);
    int x1 = MIN(b->dirty.x1, (int)k->sw), y1 = MIN(b->dirty.y1, (int)k->sh);
    uint64_t bytes = 0;
    for (int y = y0; y < y1; y++) {
        int dy = y + oy; if (dy < 0 || dy >= mh) continue;
        int dx0 = x0 + ox, dx1 = x1 + ox;
        if (dx0 < 0) { x0 -= dx0; dx0 = 0; }
        if (dx1 > mw) dx1 = mw;
        if (dx1 <= dx0) continue;
        size_t n = (size_t)(dx1 - dx0) * 4;
        memcpy(b->map + (size_t)dy * b->pitch + (size_t)dx0 * 4, k->spix + (size_t)y * k->sstride + (size_t)x0 * 4, n);
        bytes += n;
    }
    b->dirty.any = false;
    return bytes;
}
/* ... with the acknowledged geometry */
static uint64_t copy_dirty(kms_t *k, dumb_t *b) { return copy_dirty_at(k, b, k->ox, k->oy, k->mode.hdisplay, k->mode.vdisplay); }

static void do_flip(kms_t *k)
{
    int back = 1 - k->front;
    dumb_t *b = &k->buf[back];
    double t0 = now_s();
    if (b->epoch != k->scan_epoch) {              /* geometry or on/off changed since b was drawn: redraw it whole */
        memset(b->map, 0, b->size);
        rect_add(&b->dirty, 0, 0, (int)k->sw, (int)k->sh);
        b->epoch = k->scan_epoch;
    }
    if (k->cursor.owner == CUR_SW && k->cursor.dw) rect_add(&b->dirty, k->cursor.dx, k->cursor.dy, (int)k->cursor.dw, (int)k->cursor.dh);
    uint64_t bytes = copy_dirty(k, b);
    sw_cursor_blend(k, b);
    double tc = now_s() - t0;
    k->st.copy_sum += tc; if (tc > k->st.copy_max) k->st.copy_max = tc; k->st.bytes += bytes;
    int r = drmModePageFlip(k->fd, k->crtc_id, b->fb, DRM_MODE_PAGE_FLIP_EVENT, k);
    if (r < 0) {                                  /* not shown: b keeps its damage for the next flip */
        k->flip_errno = drm_err(r);
        if (!k->flip_errno) k->flip_errno = EIO;
        if (!k->flip_failed) LOG("page flip: %s (retried on the next update)", strerror(k->flip_errno));
        k->flip_failed = true;
        rect_add(&b->dirty, 0, 0, (int)k->sw, (int)k->sh);
        return;
    }
    k->flip_failed = false;
    k->flip_errno = 0;
    k->flip_pending = true;
}

/* every flip goes through here: none while scanout is off, not set up, or zero-copy */
static void flip_sync(kms_t *k)
{
    if (!k->enabled || !k->mode_set || k->zero_copy) return;
    if (k->st.t_first_damage == 0) k->st.t_first_damage = now_s();
    if (k->flip_pending) k->damage_while_pending = true; else do_flip(k);
}

/* a transition stops waiting for a pending flip: its completion still arrives and is swallowed */
static void flip_abandon(kms_t *k)
{
    k->flips_abandoned += k->flip_pending;
    k->flip_pending = false;
    k->damage_while_pending = false;
}

static void page_flip_handler(int fd, unsigned seq, unsigned sec, unsigned usec, void *data)
{
    kms_t *k = data;
    if (k->flips_abandoned) { k->flips_abandoned--; return; }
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
        flip_sync(k);
    }
}

static gboolean drm_event_cb(gint fd, GIOCondition cond, gpointer data)
{
    drmEventContext ev = { .version = DRM_EVENT_CONTEXT_VERSION, .page_flip_handler = page_flip_handler };
    drmHandleEvent(fd, &ev);
    return G_SOURCE_CONTINUE;
}

/* a mode set that did not complete: drop every frame buffer and the flips in flight, so nothing is drawn into or
 * flipped on a CRTC we do not hold; the next kms_scanout sets the mode again */
static void scanout_drop(kms_t *k, const char *what, int err)
{
    if (!k->setup_failed) LOG("%s: %s: no scanout until the mode is set again", what, strerror(err));
    k->setup_failed = true;
    k->setup_errno = err ? err : EIO; snprintf(k->setup_step, sizeof(k->setup_step), "%s", what);
    if (k->ev_watch) { g_source_remove(k->ev_watch); k->ev_watch = 0; }
    flip_abandon(k);
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
    k->mode_set = false;
}

static void scanout_off(kms_t *k)
{
    k->enabled = false;
    cursor_sync(k);                                /* clears the plane (checked) */
    if (k->zero_copy) {
        int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
        if (r < 0) {                               /* the monitor still shows the memfd: retried on the next call */
            if (!k->off_failed)
                LOG("scanout off refused: %s; the monitor still shows the device memfd", strerror(drm_err(r)));
            k->off_failed = true;
            return;
        }
        k->off_failed = false;
        zc_release(k);                             /* the import goes with the CRTC */
        k->mode_set = false;
        k->crtc_epoch++; k->scan_epoch++;
        LOG("scanout off, screen blanked");
    } else if (k->mode_set) {
        /* both buffers black and no further flip: a completion still pending lands on black */
        for (int i = 0; i < 2; i++) { memset(k->buf[i].map, 0, k->buf[i].size); k->buf[i].dirty.any = false; }
        k->damage_while_pending = false;
        k->scan_epoch++;
        LOG("scanout off, screen blanked");
    }
}

void kms_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                 int memfd, uint32_t offset)
{
    k->spix = pix; k->sw = w; k->sh = h; k->sstride = stride;
    if (!enabled) { scanout_off(k); return; }
    bool was_on = k->enabled && !k->off_failed;
    k->enabled = true;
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
    int ox = ((int)best.hdisplay - (int)w) / 2, oy = ((int)best.vdisplay - (int)h) / 2;
    bool was_zc = k->zero_copy;                    /* zc_import may release the old import before it fails */
    /* zero-copy needs a mode of exactly the guest size and a sealable memfd */
    if (k->allow_zc && exact && memfd >= 0) {
        if (zc_import(k, memfd, offset, (uint64_t)stride * h) &&
            zc_setup_fb(k, w, h, stride, (uint32_t)(offset - k->zc_off), &best)) {
            if (!was_zc || remode || !was_on) k->crtc_epoch++;   /* a same-mode slot swap is not a new configuration */
            k->mode = best; k->ox = ox; k->oy = oy;            /* acknowledged */
            if (k->ev_watch) { g_source_remove(k->ev_watch); k->ev_watch = 0; }
            flip_abandon(k);
            for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
            k->off_failed = false; k->setup_failed = false; k->setup_errno = 0; k->setup_step[0] = 0;
            cursor_sync(k);
            return;
        }
    }
    if (was_zc || k->zc_handle) {                  /* the copy path from here: no import stays behind */
        zc_release(k);
        if (was_zc) { k->mode_set = false; remode = true; }
    }
    if (remode) {
        const char *why = NULL;
        /* the candidate geometry (best, ox, oy) stays local until SetCrtc acknowledges it: buffers of its size, the
         * first frame placed with it; only then does the sink take it (a refusal leaves the acknowledged geometry) */
        if (k->ev_watch) { g_source_remove(k->ev_watch); k->ev_watch = 0; }
        flip_abandon(k);
        for (int i = 0; i < 2; i++) dumb_destroy(k, &k->buf[i]);
        k->mode_set = false;                       /* until SetCrtc acknowledges the new buffers */
        int r = 0;
        for (int i = 0; i < 2 && !why; i++) if (!dumb_create(k, &k->buf[i], best.hdisplay, best.vdisplay, &why)) r = -errno;
        if (!why) {
            k->scan_epoch++;
            rect_add(&k->buf[0].dirty, 0, 0, w, h);
            copy_dirty_at(k, &k->buf[0], ox, oy, best.hdisplay, best.vdisplay);
            k->buf[0].epoch = k->scan_epoch;
            r = drmModeSetCrtc(k->fd, k->crtc_id, k->buf[0].fb, 0, 0, &k->conn_id, 1, &best);
            if (r < 0) why = "setcrtc";
        }
        if (why) { scanout_drop(k, why, drm_err(r)); return; }
        k->mode = best; k->ox = ox; k->oy = oy;    /* acknowledged */
        k->front = 0;
        k->mode_set = true;
        k->crtc_touched = true;
        k->crtc_epoch++;
        k->ev_watch = g_unix_fd_add(k->fd, G_IO_IN, drm_event_cb, k);
        LOG("mode %ux%u@%u on %s (%s), guest %ux%u at +%d+%d", k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh,
            k->conn_name, exact ? "exact" : "centered in preferred", w, h, k->ox, k->oy);
    } else {
        /* the same mode: the scanout may be placed anew (ox/oy) or come back after off; both buffers are redrawn
         * whole on their next flip (scan_epoch), the visible one keeps its picture until then */
        k->ox = ox; k->oy = oy;
        k->scan_epoch++;
        if (!was_on) k->crtc_epoch++;
    }
    k->off_failed = false; k->setup_failed = false; k->setup_errno = 0; k->setup_step[0] = 0;
    cursor_sync(k);
    flip_sync(k);
}

/* the cursor buffer in the driver's cursor size (DRM_CAP_CURSOR_WIDTH/HEIGHT;
 * the legacy cursor ioctls want the whole buffer, the image in its top-left) */
static bool cursor_bo(kms_t *k, dumb_t *b)
{
    if (b->map) return true;
    uint64_t off;
    int r = drmModeCreateDumbBuffer(k->fd, k->cursor.cw, k->cursor.ch, 32, 0, &b->handle, &b->pitch, &b->size);
    if (r < 0) {
        k->cursor.error = drm_err(r); if (!k->cursor.error) k->cursor.error = EIO;
        LOG("cursor: create %ux%u: %s", k->cursor.cw, k->cursor.ch, strerror(k->cursor.error));
        memset(b, 0, sizeof(*b));
        return false;
    }
    /* all or nothing: a handle that cannot be mapped is destroyed, so a later attempt never orphans it */
    r = drmModeMapDumbBuffer(k->fd, b->handle, &off);
    if (r < 0) {
        k->cursor.error = drm_err(r); if (!k->cursor.error) k->cursor.error = EIO;
        LOG("cursor: map: %s", strerror(k->cursor.error)); goto undo;
    }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, k->fd, off);
    if (b->map == MAP_FAILED) {
        k->cursor.error = errno ? errno : EIO;
        LOG("cursor: mmap: %s", strerror(k->cursor.error)); b->map = NULL; goto undo;
    }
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

/* PROBE -> SW: the device has no cursor plane; the plane buffers are not needed, the software copy takes over */
static void cursor_to_sw(kms_t *k, int e)
{
    LOG("cursor: %s (no hardware cursor on %s): software cursor in the copied frames%s%s", strerror(e), k->conn_name,
        k->zero_copy ? " - but this scanout is zero-copy, so it stays invisible (use --kms-copy)" : "",
        k->cursor.copy_lost ? "; the saved glyph could not be kept (no memory): none drawn until the next image" : "");
    k->cursor.owner = CUR_SW;
    for (int i = 0; i < 2; i++) dumb_destroy(k, &k->cursor.bo[i]);   /* never bound: nothing was acknowledged */
    k->cursor.have = false;
    sw_cursor_place(k);                          /* drawn by the caller's flip */
}

/* The one cursor commit: compare the desired cursor with what the plane holds and issue checked calls.  Clears are
 * not gated on the CRTC state (a held buffer is always released); a submit needs a scanned-out CRTC.  A refusal
 * belongs to its image and its CRTC configuration (refused_epoch). */
static void cursor_sync(kms_t *k)
{
    if (k->cursor.owner == CUR_SW) { sw_cursor_place(k); return; }
    bool refused = k->cursor.refused && k->cursor.refused_epoch == k->crtc_epoch;
    bool live = k->mode_set && k->enabled && k->cursor.visible;
    if (!live || !k->cursor.have || refused) {
        cursor_clear(k);
        /* PROBE with a software copy but no plane buffer: a disable tells a device without a cursor plane (ENXIO,
         * checked before the handle) from one that has it; once per image */
        if (live && k->cursor.owner == CUR_PROBE && !k->cursor.have && k->cursor.img && !k->cursor.probed) {
            k->cursor.probed = true;
            int r = drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0);
            if (r < 0) {
                int e = drm_err(r);
                if (e == ENXIO) cursor_to_sw(k, e);
                else if (!k->cursor.error) k->cursor.error = e ? e : EIO;
            }
        }
        return;
    }
    if (!k->cursor.on || k->cursor.bound != k->cursor.cur || k->cursor.epoch != k->crtc_epoch) {
        dumb_t *b = &k->cursor.bo[k->cursor.cur];
        int r = drmModeSetCursor2(k->fd, k->crtc_id, b->handle, k->cursor.cw, k->cursor.ch,
                                  (int32_t)k->cursor.hot_x, (int32_t)k->cursor.hot_y);
        if (r < 0) {
            int e = drm_err(r);
            k->cursor.error = e ? e : EIO;
            if (e == ENXIO && k->cursor.owner == CUR_PROBE) { cursor_to_sw(k, e); return; }
            /* any other refusal, or ENXIO once the plane worked: the plane keeps what it held (the kernel did not
             * switch); it stays the only owner and is cleared, never left on the previous image */
            k->cursor.refused = true; k->cursor.refused_epoch = k->crtc_epoch;
            if (cursor_clear(k))
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane is cleared until the next image or mode",
                    k->cursor.cw, k->cursor.ch, strerror(e));
            else
                LOG("cursor: drmModeSetCursor2 %ux%u: %s: the plane still holds cursor buffer %d", k->cursor.cw,
                    k->cursor.ch, strerror(e), k->cursor.bound);
            return;
        }
        if (k->cursor.owner == CUR_PROBE) {      /* the plane exists: the software copy is not needed any more */
            k->cursor.owner = CUR_PLANE;
            free(k->cursor.img); k->cursor.img = NULL;
            LOG("cursor: hardware plane %ux%u on %s", k->cursor.cw, k->cursor.ch, k->conn_name);
        }
        k->cursor.on = true; k->cursor.bound = k->cursor.cur; k->cursor.epoch = k->crtc_epoch; k->cursor.sets++;
        k->cursor.clear_failed = false;
    }
    int r = drmModeMoveCursor(k->fd, k->crtc_id, k->cursor.x + k->ox, k->cursor.y + k->oy);
    if (r < 0) {
        k->cursor.error = drm_err(r); if (!k->cursor.error) k->cursor.error = EIO;
        if (!k->cursor.move_failed)
            LOG("cursor: drmModeMoveCursor: %s: the plane stays where it was until a move is accepted", strerror(k->cursor.error));
    } else k->cursor.error = 0;
    k->cursor.move_failed = r < 0;
    k->cursor.moves++;
}

static void sw_cursor_damage(kms_t *k, int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    rect_add(&k->buf[0].dirty, x, y, (int)w, (int)h);
    rect_add(&k->buf[1].dirty, x, y, (int)w, (int)h);
}

/* premultiplied ARGB8888 over the XRGB8888 copy of the frame, clipped to the scanout and the mode */
static void sw_cursor_blend(kms_t *k, dumb_t *b)
{
    if (k->cursor.owner != CUR_SW || !k->cursor.dw || !k->cursor.img || !b->map) return;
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

/* the software cursor's rectangle for the current state: the old one and the new one are damaged in both buffers
 * (re-copied from the guest frame, then blended); x, y is the image's top-left (qdp.h) */
static void sw_cursor_place(kms_t *k)
{
    if (k->cursor.dw) sw_cursor_damage(k, k->cursor.dx, k->cursor.dy, k->cursor.dw, k->cursor.dh);
    k->cursor.dw = k->cursor.dh = 0;
    if (k->cursor.visible && k->cursor.img) {
        k->cursor.dx = k->cursor.x; k->cursor.dy = k->cursor.y;
        k->cursor.dw = k->cursor.iw; k->cursor.dh = k->cursor.ih;
        sw_cursor_damage(k, k->cursor.dx, k->cursor.dy, k->cursor.dw, k->cursor.dh);
    }
    k->cursor.moves++;
}

/* a new glyph, stored only for the owner(s) that may present it: the plane buffer (PROBE, PLANE) and the software copy
 * (PROBE, SW).  A define without pixels (qdev-host drops absent or oversized images) leaves no image to show. */
static void cursor_define(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y)
{
    k->cursor.refused = false; k->cursor.probed = false;
    k->cursor.error = 0;
    k->cursor.have = false;
    if (!argb || !w || !h) { free(k->cursor.img); k->cursor.img = NULL; k->cursor.copy_lost = false; return; }
    if (k->cursor.owner != CUR_SW) {
        if (!k->cursor.cw) {
            uint64_t cw = 64, ch = 64;
            drmGetCap(k->fd, DRM_CAP_CURSOR_WIDTH, &cw);
            drmGetCap(k->fd, DRM_CAP_CURSOR_HEIGHT, &ch);
            k->cursor.cw = (uint32_t)cw; k->cursor.ch = (uint32_t)ch;
        }
        /* never the buffer the plane holds (it stays untouched until the kernel switched away from it) */
        int next = k->cursor.on ? 1 - k->cursor.bound : 1 - k->cursor.cur;
        dumb_t *b = &k->cursor.bo[next];
        if (cursor_bo(k, b)) {
            memset(b->map, 0, b->size);
            uint32_t cw = MIN(w, k->cursor.cw), ch = MIN(h, k->cursor.ch);
            for (uint32_t r = 0; r < ch; r++) memcpy(b->map + (size_t)r * b->pitch, argb + (size_t)r * w, (size_t)cw * 4);
            if (w > k->cursor.cw || h > k->cursor.ch) LOG("cursor: image %ux%u clipped to the %ux%u plane", w, h, k->cursor.cw, k->cursor.ch);
            k->cursor.cur = next; k->cursor.w = w; k->cursor.h = h; k->cursor.hot_x = hot_x; k->cursor.hot_y = hot_y;
            k->cursor.have = true;
        }
    }
    if (k->cursor.owner != CUR_PLANE) {
        uint32_t *n = realloc(k->cursor.img, (size_t)w * h * 4);
        if (n) { memcpy(n, argb, (size_t)w * h * 4); k->cursor.img = n; k->cursor.iw = w; k->cursor.ih = h; k->cursor.copy_lost = false; }
        else {
            if (!k->cursor.error) k->cursor.error = errno ? errno : ENOMEM;
            free(k->cursor.img); k->cursor.img = NULL; k->cursor.copy_lost = true;
            if (k->cursor.owner == CUR_SW) LOG("cursor: no memory for a %ux%u image: the software cursor draws none until the next image", w, h);
        }
    }
}

void kms_cursor(kms_t *k, const uint32_t *argb, uint32_t w, uint32_t h, uint32_t hot_x, uint32_t hot_y,
                bool define, bool visible, int32_t x, int32_t y)
{
    if (!k) return;
    k->cursor.visible = visible; k->cursor.x = x; k->cursor.y = y;
    if (define) cursor_define(k, argb, w, h, hot_x, hot_y);
    cursor_sync(k);
    if (k->cursor.owner == CUR_SW) flip_sync(k);   /* the software cursor shows with the next flip */
}

int kms_cursor_replay_error(kms_t *k)
{
    if (!k || !k->mode_set || !k->enabled || !k->cursor.visible) return 0;
    if (k->cursor.owner == CUR_SW) {
        if (k->zero_copy) return -ENXIO;           /* software composition cannot modify the imported frame */
        if (k->cursor.copy_lost || !k->cursor.img) return -(k->cursor.error ? k->cursor.error : ENOMEM);
        if (k->flip_failed) return -(k->flip_errno ? k->flip_errno : EIO);
        return 0;                                 /* a software flip is submitted or queued behind one */
    }
    if (!k->cursor.on || k->cursor.refused || k->cursor.move_failed)
        return -(k->cursor.error ? k->cursor.error : EIO);
    return 0;
}

void kms_update(kms_t *k, const uint8_t *pix, uint32_t stride, int x, int y, int w, int h)
{
    if (!k->mode_set || !k->enabled || k->zero_copy) return;   /* zero-copy: the panel reads the memfd itself */
    k->spix = pix; k->sstride = stride;
    rect_add(&k->buf[0].dirty, x, y, w, h);
    rect_add(&k->buf[1].dirty, x, y, w, h);
    flip_sync(k);
}

void kms_stats(kms_t *k, FILE *out, bool reset)
{
    double now = now_s(), dt = k->st.t_last_print ? now - k->st.t_last_print : 0;
    fprintf(out, "kms: %s %ux%u@%u%s: flips %llu (%.1f/s), damage->vblank avg %.2f ms max %.2f ms, copy avg %.3f ms max %.3f ms, %.1f MB copied\n",
            k->conn_name, k->mode.hdisplay, k->mode.vdisplay, k->mode.vrefresh, k->zero_copy ? " zero-copy" : "", (unsigned long long)k->st.flips,
            dt > 0 ? k->st.flips / dt : 0.0, k->st.flips ? k->st.lat_sum / k->st.flips * 1e3 : 0.0, k->st.lat_max * 1e3,
            k->st.flips ? k->st.copy_sum / k->st.flips * 1e3 : 0.0, k->st.copy_max * 1e3, k->st.bytes / 1e6);
    if (k->cursor.owner == CUR_PLANE)
        fprintf(out, "kms: cursor %ux%u plane: %llu images, %llu moves\n", k->cursor.cw, k->cursor.ch,
                (unsigned long long)k->cursor.sets, (unsigned long long)k->cursor.moves);
    else if (k->cursor.owner == CUR_SW)
        fprintf(out, "kms: cursor in the copied frames (no plane): %llu moves\n", (unsigned long long)k->cursor.moves);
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

/* The route back: the cursor plane first (the restored picture never shows the guest's glyph), then the CRTCs:
 *   - kms_open_ex with free_crtc (route_kept): if our SetCrtc moved the connector off its own CRTC (a clone, or it was
 *     dark), the CRTC we took is switched off and the original CRTC gets its mode, frame buffer and every connector it
 *     lit before (orig_conns); if we used the connector's own CRTC, that CRTC gets its saved state back;
 *   - otherwise (start-time --kms) the CRTC we used gets its saved state, or is switched off;
 * then DPMS as it was, the buffers, DropMaster, close.  Every refused step is reported (rep), none stops the rest. */
static int restore_route(kms_t *k, bool *attempted)
{
    int error = 0;
    *attempted = false;
    if (k->route_kept) {
        if (!k->crtc_touched) return 0;                       /* nothing of ours reached a CRTC */
        if (k->orig_crtc != k->crtc_id) {
            *attempted = true;
            int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
            if (r < 0) {
                error = drm_err(r);
                LOG("close: switching CRTC %u off: %s", k->crtc_id, strerror(error));
            }
        }
        if (k->orig_crtc && k->orig_saved && k->orig_saved->mode_valid) {
            *attempted = true;
            int r = drmModeSetCrtc(k->fd, k->orig_crtc, k->orig_saved->buffer_id, k->orig_saved->x, k->orig_saved->y,
                                   k->orig_conns, k->norig_conns, &k->orig_saved->mode);
            if (r < 0) {
                int e = drm_err(r);
                LOG("close: restoring CRTC %u with %d connector%s: %s", k->orig_crtc, k->norig_conns,
                    k->norig_conns == 1 ? "" : "s", strerror(e));
                if (!error) error = e;                          /* report the first refused route operation */
            }
        } else if (k->orig_crtc == k->crtc_id) {              /* our own CRTC was dark: dark again */
            *attempted = true;
            int r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
            if (r < 0) {
                error = drm_err(r);
                LOG("close: switching CRTC %u off: %s", k->crtc_id, strerror(error));
            }
        }
        return error;
    }
    int r = 0;
    if (k->saved && k->saved->mode_valid) {
        *attempted = true;
        r = drmModeSetCrtc(k->fd, k->saved->crtc_id, k->saved->buffer_id, k->saved->x, k->saved->y, &k->conn_id, 1, &k->saved->mode);
    } else if (k->mode_set) {
        *attempted = true;
        r = drmModeSetCrtc(k->fd, k->crtc_id, 0, 0, 0, NULL, 0, NULL);
    }
    if (r < 0) {
        error = drm_err(r);
        LOG("close: restoring the CRTC: %s", strerror(error));
    }
    return error;
}

void kms_close(kms_t *k) { kms_close_ex(k, NULL); }

void kms_close_ex(kms_t *k, kms_close_report *rep)
{
    if (rep) memset(rep, 0, sizeof(*rep));
    if (!k) return;
    if (k->ev_watch) g_source_remove(k->ev_watch);
    /* the plane first, so the restored console never shows the guest's glyph */
    int cr = k->cursor.on ? drmModeSetCursor(k->fd, k->crtc_id, 0, 0, 0) : 0;
    int cursor_err = cr < 0 ? drm_err(cr) : 0;
    bool route_attempted;
    int crtc_err = restore_route(k, &route_attempted);
    int dpms_err = 0;
    /* A successful modeset or a route restore can change DPMS even when the open-time setter did not. */
    if (k->dpms_prop && (k->dpms_set || k->crtc_touched || route_attempted)) {
        int dr = drmModeConnectorSetProperty(k->fd, k->conn_id, k->dpms_prop, k->dpms_orig);
        if (dr < 0) {
            dpms_err = drm_err(dr);
            LOG("close: restoring DPMS %llu: %s", (unsigned long long)k->dpms_orig, strerror(dpms_err));
        }
    }
    if (rep) {
        rep->cursor_err = cursor_err;
        rep->crtc_err = crtc_err;
        rep->dpms_err = dpms_err;
    }
    if (k->saved) drmModeFreeCrtc(k->saved);
    if (k->orig_saved) drmModeFreeCrtc(k->orig_saved);
    g_free(k->orig_conns);
    if (cr < 0)   /* terminal: the handle of the still-bound buffer is left to the kernel, released with the fd */
        LOG("cursor: close: clearing the plane: %s: cursor buffer %d stays bound; its handle is released with the device",
            strerror(cursor_err), k->cursor.bound);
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
    g_free(k->modes);
    g_free(k);
}
