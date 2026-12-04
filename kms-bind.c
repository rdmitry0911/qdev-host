/*
 * kms-bind: a monitor bound to and unbound from a running device at runtime (UD-2 D1; FIX_CANDIDATE UD2-DISP
 * section 3, UD-1 design 2.7 K-core).  See kms-bind.h for the contract.
 *
 * attach SPEC: the card probe (the path is a DRM character device; its card name comes from sysfs for that device
 *   number, not from the path) -> connector present and connected -> no fbcon console on that card, where a state
 *   that cannot be read counts as a console, unless take-console -> kms_open_ex (open the pinned node, SetMaster -
 *   EBUSY while another master holds the card -, a CRTC from a qualified inventory that lights no
 *   other connector, the original route kept) -> the sink joins the feed -> the current scanout is replayed and must
 *   set up, else everything is undone and the attach refused -> the cursor -> the 1 s connector poll -> the provider
 *   event -> follow (ui_info of the preferred progressive mode with its refresh; the monitor owns the guest size only
 *   once the device accepted it).
 * detach: the poll stops, the sink leaves the feed (no frame, cursor or flip reaches it afterwards), kms_close_ex
 *   (cursor plane cleared, the original route and DPMS restored, imports and buffers released, DropMaster, close), the
 *   provider event.  A restore step the kernel refuses makes it "detached-degraded" (released, named).  The device
 *   and the guest are untouched; the guest keeps its current size (S3, recommended default).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <linux/fb.h>
#include <glib.h>
#include <xf86drmMode.h>
#include "kms-bind.h"

#define BLOG(...) do { fprintf(stderr, "kms: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define CON_MAX 63                  /* MAX_NR_CONSOLES: FBIOGET_CON2FBMAP takes consoles 1..63 */
#define DRM_CHAR_MAJOR 226          /* include/uapi/drm/drm.h DRM_MAJOR */
#define FB_MAX_SCAN 8               /* fbdev nodes of one card considered (more: the console state is unknown) */

enum { OP_EMPTY, OP_RESERVED, OP_CANCELLED, OP_DONE };
/* Host-owned bindings are called on the host main loop.  This issuer remains live across binding replacements. */
static uint64_t next_operation;
struct kmsb {
    kmsb_feed feed;
    char sysroot[256];
    kms_t *k;
    char spec[KMSB_SPEC_MAX], card[32], conn[32];
    kmsb_attach_opts opts;
    bool follow_active;             /* follow accepted by the device: the monitor owns the guest size */
    bool refresh_failed;            /* the last status change could not be re-read (logged once, retried) */
    guint poll_id;
    char status[32];                /* the connector's last published sysfs status */
    uint64_t generation, attaches, detaches;
    uint64_t operation;
    int operation_state;
    char operation_terminal[704];
    kmsb_monitor_info mon;          /* the last provider snapshot */
};

/* A saturated generation cannot identify later mutations.  Keep it saturated
 * so a wrapped value is never mistaken for a previously admitted state. */
static void advance_generation(kmsb_t *b)
{
    if (b->generation != UINT64_MAX) b->generation++;
}

/* bounded append: *w never passes n - 1, whatever vsnprintf would have written */
static void app(char *buf, size_t n, size_t *w, const char *fmt, ...)
{
    if (!n || *w >= n - 1) return;
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf(buf + *w, n - *w, fmt, ap);
    va_end(ap);
    if (r > 0) *w = MIN(*w + (size_t)r, n - 1);
}

/* Replies use the admitted path spelling, as status and the requesting client do.  b->card still names the actual
 * sysfs card behind the pinned device and is used for policy and provider information. */
static const char *reply_spec(const kmsb_t *b)
{
    const char *slash = strrchr(b->spec, '/');
    return slash ? slash + 1 : b->spec;
}

/* ---------------------------------------------------------------- sysfs */
static bool read_line(const kmsb_t *b, const char *rel, char *buf, size_t n)
{
    g_autofree char *p = g_strdup_printf("%s%s", b->sysroot, rel);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    bool ok = fgets(buf, (int)n, f) != NULL;
    fclose(f);
    if (ok) g_strstrip(buf);
    return ok;
}

/* "connected", "disconnected", "unknown"; false when the connector does not exist in sysfs */
static bool connector_status(const kmsb_t *b, const char *card, const char *conn, char *out, size_t n)
{
    g_autofree char *rel = g_strdup_printf("/sys/class/drm/%s-%s/status", card, conn);
    return read_line(b, rel, out, n);
}

/* Pin the node without a DRM open (and thus without acquiring master).  The sysfs policy and later master-capable
 * open must address this same node even if the caller's pathname is changed while the policy is checked. */
static int probe_card(const kmsb_t *b, const char *path, char *card, size_t cn, uint64_t *rdev, int *path_fd,
                      char *why, size_t n)
{
    struct stat st;
    int fd = open(path, O_PATH | O_CLOEXEC);
    if (fd < 0) { int e = errno; snprintf(why, n, "%s: %s", path, strerror(e)); return -e; }
    if (fstat(fd, &st) < 0) {
        int e = errno; snprintf(why, n, "%s: %s", path, strerror(e)); close(fd); return -e;
    }
    if (!S_ISCHR(st.st_mode) || major(st.st_rdev) != DRM_CHAR_MAJOR) {
        snprintf(why, n, "%s is not a DRM device", path);
        close(fd);
        return -ENODEV;
    }
    g_autofree char *lnk = g_strdup_printf("%s/sys/dev/char/%u:%u", b->sysroot, major(st.st_rdev), minor(st.st_rdev));
    char target[512];
    ssize_t l = readlink(lnk, target, sizeof(target) - 1);
    if (l <= 0) {
        int e = l < 0 ? errno : EIO;
        snprintf(why, n, "%s (%u:%u): its sysfs entry cannot be read (%s): which card it is is unknown", path,
                 major(st.st_rdev), minor(st.st_rdev), strerror(e));
        close(fd);
        return -ENODEV;
    }
    target[l] = 0;
    const char *base = strrchr(target, '/') ? strrchr(target, '/') + 1 : target;
    unsigned num; char tail;
    if (sscanf(base, "card%u%c", &num, &tail) != 1 || strlen(base) >= cn) {
        snprintf(why, n, "%s (%u:%u) is %.40s, not a primary card node", path, major(st.st_rdev), minor(st.st_rdev), base);
        close(fd);
        return -ENODEV;
    }
    snprintf(card, cn, "%s", base);
    *rdev = (uint64_t)st.st_rdev;
    *path_fd = fd;
    return 0;
}

/* Is an fbcon console on this card?  1 yes, 0 no, -1 unknown (why says which for 1 and -1); the caller refuses on
 * both 1 and -1 (the console must not be disturbed).  The card's fbdev emulation registers
 * /sys/class/drm/CARD/device/graphics/fbN (no graphics directory under a readable device directory: no fbdev); fbcon
 * draws only when a frame-buffer vtconsole is bound (/sys/class/vtconsole/vtconN/{name,bind}, every entry readable);
 * which fb each console uses is fbcon's con2fb map (FBIOGET_CON2FBMAP, consoles 1..63). */
static int console_on_card(const kmsb_t *b, const char *card, char *why, size_t n)
{
    g_autofree char *ddir = g_strdup_printf("%s/sys/class/drm/%s/device", b->sysroot, card);
    g_autofree char *gdir = g_strdup_printf("%s/graphics", ddir);
    int fbs[FB_MAX_SCAN], nfb = 0;
    DIR *d = opendir(gdir);
    if (!d) {
        int e = errno;
        struct stat st;
        if (e == ENOENT && stat(ddir, &st) == 0 && S_ISDIR(st.st_mode)) return 0;   /* no fbdev on this card */
        snprintf(why, n, "the fbdev nodes of %s cannot be listed (%s)", card, strerror(e));
        return -1;
    }
    struct dirent *e;
    bool over = false;
    int read_error = 0;
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (!e) { read_error = errno; break; }
        int idx; char tail;
        if (sscanf(e->d_name, "fb%d%c", &idx, &tail) != 1) continue;
        if (nfb == FB_MAX_SCAN) { over = true; break; }
        fbs[nfb++] = idx;
    }
    closedir(d);
    if (over) { snprintf(why, n, "%s has more than %d fbdev nodes", card, FB_MAX_SCAN); return -1; }
    if (read_error) { snprintf(why, n, "the fbdev nodes of %s cannot be listed (%s)", card, strerror(read_error)); return -1; }
    if (!nfb) return 0;                                       /* no fbdev on this card: no console can be on it */
    bool bound = false;
    g_autofree char *vdir = g_strdup_printf("%s/sys/class/vtconsole", b->sysroot);
    d = opendir(vdir);
    if (!d) { snprintf(why, n, "the vtconsoles cannot be listed (%s)", strerror(errno)); return -1; }
    int unknown = 0;
    read_error = 0;
    for (;;) {
        errno = 0;
        e = readdir(d);
        if (!e) { read_error = errno; break; }
        if (strncmp(e->d_name, "vtcon", 5)) continue;
        char name[128] = "", bind[8] = "";
        g_autofree char *rn = g_strdup_printf("/sys/class/vtconsole/%s/name", e->d_name);
        g_autofree char *rb = g_strdup_printf("/sys/class/vtconsole/%s/bind", e->d_name);
        if (!read_line(b, rn, name, sizeof(name)) || !read_line(b, rb, bind, sizeof(bind))) {
            if (!unknown++) snprintf(why, n, "%.64s cannot be read", e->d_name);
            continue;
        }
        bound |= strstr(name, "frame buffer") && !strcmp(bind, "1");
    }
    closedir(d);
    if (read_error && !bound) {
        snprintf(why, n, "the vtconsoles cannot be listed (%s)", strerror(read_error));
        return -1;
    }
    if (unknown && !bound) {
        char tmp[96]; snprintf(tmp, sizeof(tmp), "%s", why);
        snprintf(why, n, "whether fbcon is bound is unknown (%s)", tmp);
        return -1;
    }
    if (!bound) return 0;                                     /* fbcon is not drawing on any frame buffer */
    for (int i = 0; i < nfb; i++) {
        char dev[32]; snprintf(dev, sizeof(dev), "/dev/fb%d", fbs[i]);
        int fd = open(dev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            snprintf(why, n, "fbcon's console map cannot be read (%s: %s): assuming the console is on %s", dev,
                     strerror(errno), card);
            return -1;
        }
        for (uint32_t c = 1; c <= CON_MAX; c++) {
            struct fb_con2fbmap m = { .console = c };
            if (ioctl(fd, FBIOGET_CON2FBMAP, &m) < 0) {
                snprintf(why, n, "fbcon's console map cannot be read (FBIOGET_CON2FBMAP on %s: %s): assuming the console "
                         "is on %s", dev, strerror(errno), card);
                close(fd);
                return -1;
            }
            if ((int)m.framebuffer == fbs[i]) {
                snprintf(why, n, "the host console (tty%u) is on fb%d of %s", c, fbs[i], card);
                close(fd);
                return 1;
            }
        }
        close(fd);
    }
    return 0;
}

/* ---------------------------------------------------------------- the provider */
static double mode_hz(const drmModeModeInfo *m)
{
    if (!m->htotal || !m->vtotal) return m->vrefresh;
    double num = m->clock * 1000.0, den = (double)m->htotal * m->vtotal;
    if (m->flags & DRM_MODE_FLAG_INTERLACE) num *= 2;
    if (m->flags & DRM_MODE_FLAG_DBLSCAN) den *= 2;
    if (m->vscan > 1) den *= m->vscan;
    return num / den;
}

static void edid_fields(kmsb_monitor_info *m)
{
    if (m->edid_len < 128) return;
    m->edid_serial = (uint32_t)m->edid[12] | (uint32_t)m->edid[13] << 8 | (uint32_t)m->edid[14] << 16 | (uint32_t)m->edid[15] << 24;
    for (int d = 0; d < 4; d++) {
        const uint8_t *p = m->edid + 54 + 18 * d;
        if (p[0] || p[1] || p[3] != 0xFC) continue;          /* a display descriptor with the product name tag */
        int n = 0;
        for (int i = 5; i < 18 && p[i] != 0x0A && n < (int)sizeof(m->edid_name) - 1; i++) m->edid_name[n++] = (char)p[i];
        while (n > 0 && m->edid_name[n - 1] == ' ') n--;
        m->edid_name[n] = 0;
        break;
    }
}

static void snapshot(kmsb_t *b)
{
    kmsb_monitor_info *m = &b->mon;
    memset(m, 0, sizeof(*m));
    m->size = sizeof(*m);
    m->generation = b->generation;
    if (!b->k) return;
    m->attached = true;
    m->connected = kms_connected(b->k);                     /* the same DRM read as the modes and EDID */
    snprintf(m->card, sizeof(m->card), "%s", b->card);
    snprintf(m->connector, sizeof(m->connector), "%s", b->conn);
    kms_mm(b->k, &m->width_mm, &m->height_mm);
    const drmModeModeInfo *modes;
    int n = kms_modes(b->k, (const struct _drmModeModeInfo **)&modes);
    m->modes_truncated = n > KMSB_MAX_MODES;
    for (int i = 0; i < n && i < KMSB_MAX_MODES; i++) {
        kmsb_mode *o = &m->modes[m->nmodes++];
        o->width = modes[i].hdisplay; o->height = modes[i].vdisplay; o->refresh_hz = mode_hz(&modes[i]);
        o->clock_khz = modes[i].clock; o->drm_flags = modes[i].flags; o->drm_type = modes[i].type;
        o->preferred = (modes[i].type & DRM_MODE_TYPE_PREFERRED) != 0;
    }
    uint32_t len = 0;
    const uint8_t *e = kms_edid(b->k, &len);
    if (e && len) {
        m->edid_truncated = len > KMSB_EDID_MAX;
        m->edid_len = MIN(len, KMSB_EDID_MAX);
        memcpy(m->edid, e, m->edid_len);
        edid_fields(m);
    }
}

static void announce(kmsb_t *b)
{
    snapshot(b);
    if (b->feed.monitor_changed) b->feed.monitor_changed(b->feed.ctx, &b->mon);
}

uint32_t kmsb_guest_modes(const kmsb_monitor_info *m, kmsb_guest_mode *out, uint32_t cap)
{
    uint32_t n = 0;
    int pref = -1;
    for (uint32_t i = 0; i < m->nmodes && pref < 0; i++)
        if (m->modes[i].preferred && !(m->modes[i].drm_flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN))) pref = (int)i;
    for (int pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < m->nmodes && n < cap; i++) {
            const kmsb_mode *x = &m->modes[i];
            if ((pass == 0) != ((int)i == pref)) continue;
            if (x->drm_flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)) continue;
            uint32_t q = (uint32_t)floor(x->refresh_hz * 65536.0 + 0.5);
            bool dup = false;
            for (uint32_t j = 0; j < n && !dup; j++)
                dup = out[j].width == x->width && out[j].height == x->height &&
                      (uint32_t)floor(out[j].refresh_hz * 65536.0 + 0.5) == q;
            if (dup) continue;
            out[n++] = (kmsb_guest_mode){ x->width, x->height, x->refresh_hz };
        }
    }
    return n;
}

/* ---------------------------------------------------------------- binding */
kmsb_t *kmsb_new(const kmsb_feed *feed)
{
    kmsb_t *b = g_new0(kmsb_t, 1);
    b->feed = *feed;
    return b;
}

void kmsb_set_sysroot(kmsb_t *b, const char *root) { snprintf(b->sysroot, sizeof(b->sysroot), "%s", root ? root : ""); }
kms_t *kmsb_kms(kmsb_t *b) { return b->k; }

#define ERRNAME_BUFSIZE 16
static const char *errname(int e, char buf[ERRNAME_BUFSIZE])
{
    if (!e) return "0";
    const char *s = strerrorname_np(e);
    if (s) return s;
    snprintf(buf, ERRNAME_BUFSIZE, "%d", e);
    return buf;
}

static gboolean poll_cb(gpointer data) { kmsb_poll(data); return G_SOURCE_CONTINUE; }

/* A status change is published only with a connector read of the same moment (modes, size, EDID, connection); a read
 * that fails publishes nothing and leaves the old status, so the next poll tries again. */
void kmsb_poll(kmsb_t *b)
{
    if (!b->k) return;
    char st[32];
    if (!connector_status(b, b->card, b->conn, st, sizeof(st))) snprintf(st, sizeof(st), "unknown");
    if (!strcmp(st, b->status)) return;
    if (!kms_refresh_connector_if_status(b->k, st)) {
        if (!b->refresh_failed)
            BLOG("%s:%s: %s -> %s, but the connector cannot be matched and re-read: nothing published, retried in 1 s", b->card, b->conn,
                 b->status[0] ? b->status : "?", st);
        b->refresh_failed = true;
        return;
    }
    b->refresh_failed = false;
    BLOG("%s:%s: %s -> %s", b->card, b->conn, b->status[0] ? b->status : "?", st);
    snprintf(b->status, sizeof(b->status), "%s", st);
    if (b->feed.connector_status) b->feed.connector_status(b->feed.ctx, st);
    advance_generation(b);
    announce(b);
}

static bool parse_spec(const char *spec, char *path, size_t pn, char *card, size_t cn, char *conn, size_t on)
{
    const char *colon = strchr(spec, ':');
    size_t plen = colon ? (size_t)(colon - spec) : strlen(spec);
    if (!plen || plen >= pn) return false;
    if (colon && strlen(colon + 1) >= on) return false;
    if (colon && strchr(colon + 1, ':')) return false;
    memcpy(path, spec, plen); path[plen] = 0;
    const char *slash = strrchr(path, '/');
    snprintf(card, cn, "%.31s", slash ? slash + 1 : path);
    snprintf(conn, on, "%s", colon ? colon + 1 : "");
    return card[0] != 0;
}

/* follow: the preferred progressive mode (kmsb_guest_modes' first) with its refresh; the monitor owns the guest
 * size only when the device accepted (0) or already has (KMSB_UI_UNCHANGED) that request.  Returns 0 or -errno. */
static int follow_step(kmsb_t *b, char *msg, size_t n, size_t *w)
{
    b->follow_active = false;
    if (!b->opts.follow) return 0;
    if (!b->feed.ui_info) { app(msg, n, w, " follow unsupported (the device has no ui_info)"); return -ENOTSUP; }
    kmsb_guest_mode g;
    if (!kmsb_guest_modes(&b->mon, &g, 1)) { app(msg, n, w, " follow refused: the monitor lists no progressive mode"); return -ENOENT; }
    double mhz_d = floor(g.refresh_hz * 1000.0 + 0.5);
    if (!(mhz_d >= 1.0 && mhz_d <= 4294967295.0)) {
        app(msg, n, w, " follow %ux%u refused: refresh %.3f Hz out of range", g.width, g.height, g.refresh_hz);
        return -ERANGE;
    }
    uint32_t mhz = (uint32_t)mhz_d;
    int r = b->feed.ui_info(b->feed.ctx, g.width, g.height, b->mon.width_mm, b->mon.height_mm, mhz);
    if (r == 0 || r == KMSB_UI_UNCHANGED) {
        b->follow_active = true;
        app(msg, n, w, " follow %ux%u@%u.%03u %s", g.width, g.height, mhz / 1000, mhz % 1000, r ? "unchanged" : "queued");
        return 0;
    }
    app(msg, n, w, " follow %ux%u@%u.%03u refused: %s (the guest size stays free)", g.width, g.height, mhz / 1000,
        mhz % 1000, r < 0 ? strerror(-r) : "unexpected result");
    return r < 0 ? r : -EPROTO;
}

int kmsb_attach(kmsb_t *b, const char *spec, const kmsb_attach_opts *o, char *msg, size_t n)
{
    char path[96], card[32], conn[32], st[32] = "", why[256] = "";
    uint64_t rdev = 0;
    int path_fd = -1;
    size_t w = 0;
    if (n) msg[0] = 0;
    if (b->k) { snprintf(msg, n, "already attached to %s (detach first)", b->spec); return -EALREADY; }
    if (!spec || !parse_spec(spec, path, sizeof(path), card, sizeof(card), conn, sizeof(conn))) {
        snprintf(msg, n, "bad output %.100s: give /dev/dri/cardN:CONNECTOR", spec ? spec : "(none)");
        return -EINVAL;
    }
    if (!o->legacy) {
        if (!conn[0]) { snprintf(msg, n, "bad output %s: give /dev/dri/cardN:CONNECTOR", spec); return -EINVAL; }
        int r = probe_card(b, path, card, sizeof(card), &rdev, &path_fd, why, sizeof(why));
        if (r < 0) { snprintf(msg, n, "%s", why); return r; }
        if (!connector_status(b, card, conn, st, sizeof(st))) {
            snprintf(msg, n, "no connector %s-%s on this host", card, conn);
            close(path_fd);
            return -ENOENT;
        }
        if (strcmp(st, "connected")) {
            snprintf(msg, n, "%s:%s is %s", card, conn, st); close(path_fd); return -ENOTCONN;
        }
        int c = console_on_card(b, card, why, sizeof(why));
        if (c && !o->take_console) {
            snprintf(msg, n, "%s%s: refused before opening %s (DRM master is per card and would stop the console); "
                     "take-console overrides", c < 0 ? "the host console's state is unknown: " : "", why, card);
            close(path_fd);
            return -EBUSY;
        }
    }
    kms_open_opts ko = { .verbose = o->verbose, .require_connected = !o->legacy, .free_crtc = !o->legacy,
                         .strict_dpms = !o->legacy,
                         .check_rdev = !o->legacy, .rdev = rdev, .card_name = o->legacy ? NULL : card,
                         .use_path_fd = !o->legacy, .path_fd = path_fd };
    char err[256] = "";
    int code = 0;
    kms_t *k = kms_open_ex(spec, &ko, err, sizeof(err), &code);
    if (path_fd >= 0) close(path_fd);
    if (!k) { snprintf(msg, n, "%s", err[0] ? err : "kms open failed"); return code ? code : -EIO; }
    kms_set_allow_zero_copy(k, !o->copy);
    /* the sink joins the feed, then the device's current picture is replayed into it: it must reach the CRTC */
    if (b->feed.sink_add) b->feed.sink_add(b->feed.ctx, k);
    kmsb_scanout s = {0};
    bool have_scan = b->feed.get_scanout && b->feed.get_scanout(b->feed.ctx, &s);
    int map_error = have_scan && s.enabled && s.map_errno > 0 ? s.map_errno : 0;
    if (have_scan && !map_error) kms_scanout(k, s.pix, s.width, s.height, s.stride, s.enabled, s.fd, s.offset);
    kms_state ks; kms_get_state(k, &ks);
    if (have_scan && s.enabled && (map_error || !ks.mode_set)) {
        int e = map_error ? map_error : (ks.setup_errno ? ks.setup_errno : EIO);
        char kc[32], kn[32];
        snprintf(kc, sizeof(kc), "%s", kms_card_name(k)); snprintf(kn, sizeof(kn), "%s", kms_connector_name(k));
        if (b->feed.sink_remove) b->feed.sink_remove(b->feed.ctx, k);
        kms_close_report rep;
        kms_close_ex(k, &rep);                                     /* the route back, DropMaster, close */
        app(msg, n, &w, "%s:%s: the scan-out could not be set up (%s: %s); nothing is bound", kc, kn,
            map_error ? "scanout map" : (ks.setup_step[0] ? ks.setup_step : "setup"), strerror(e));
        if (rep.cursor_err || rep.crtc_err || rep.dpms_err) {
            char errors[3][ERRNAME_BUFSIZE];
            app(msg, n, &w, " (restore degraded: cursor=%s crtc=%s dpms=%s)", errname(rep.cursor_err, errors[0]),
                errname(rep.crtc_err, errors[1]), errname(rep.dpms_err, errors[2]));
        }
        BLOG("attach %s refused: %s", spec, msg);
        return -e;
    }
    kmsb_cursor c;
    if (b->feed.get_cursor && b->feed.get_cursor(b->feed.ctx, &c) && c.have) {
        kms_cursor(k, c.argb, c.w, c.h, c.hot_x, c.hot_y, true, c.visible, c.x, c.y);
        /* An empty or hidden image, or no scanout yet, needs no visible cursor presentation at admission. */
        int cr = have_scan && s.enabled && c.visible && c.argb && c.w && c.h ? kms_cursor_replay_error(k) : 0;
        if (cr < 0) {
            char kc[32], kn[32], errors[3][ERRNAME_BUFSIZE];
            snprintf(kc, sizeof(kc), "%s", kms_card_name(k)); snprintf(kn, sizeof(kn), "%s", kms_connector_name(k));
            if (b->feed.sink_remove) b->feed.sink_remove(b->feed.ctx, k);
            kms_close_report rep;
            kms_close_ex(k, &rep);
            app(msg, n, &w, "%s:%s: the cursor replay could not be presented (%s); nothing is bound", kc, kn,
                strerror(-cr));
            if (rep.cursor_err || rep.crtc_err || rep.dpms_err)
                app(msg, n, &w, " (restore degraded: cursor=%s crtc=%s dpms=%s)", errname(rep.cursor_err, errors[0]),
                    errname(rep.crtc_err, errors[1]), errname(rep.dpms_err, errors[2]));
            BLOG("attach %s refused: %s", spec, msg);
            return cr;
        }
    }
    /* Bound: retain the admitted path and selected connector (also for a card-only start-time spec). */
    b->k = k;
    b->opts = *o;
    snprintf(b->card, sizeof(b->card), "%s", kms_card_name(k));
    snprintf(b->conn, sizeof(b->conn), "%s", kms_connector_name(k));
    snprintf(b->spec, sizeof(b->spec), "%s:%s", path, b->conn);
    snprintf(b->status, sizeof(b->status), "%s", kms_observed_status(k));
    b->refresh_failed = false;
    b->attaches++;
    advance_generation(b);
    b->poll_id = g_timeout_add(1000, poll_cb, b);
    announce(b);
    /* the reply: the mode and path the CRTC acknowledged, or no-scanout (the mode is set with the first frame) */
    app(msg, n, &w, "attached %s", reply_spec(b));
    if (ks.mode_set) app(msg, n, &w, " %ux%u@%u %s %s", ks.mode_w, ks.mode_h, ks.mode_hz, ks.exact ? "exact" : "centered",
                         ks.zero_copy ? "zero-copy" : "copy");
    else app(msg, n, &w, " no-scanout (mode set with the first frame)");
    follow_step(b, msg, n, &w);
    BLOG("%s", msg);
    return 0;
}

int kmsb_follow_retry(kmsb_t *b, char *msg, size_t n)
{
    size_t w = 0;
    if (n) msg[0] = 0;
    if (!b->k) { snprintf(msg, n, "not attached"); return -ENOENT; }
    if (!b->opts.follow) { snprintf(msg, n, "%s:%s: no follow requested", b->card, b->conn); return -ENOENT; }
    if (b->follow_active) { snprintf(msg, n, "%s:%s: the monitor already owns the guest size", b->card, b->conn); return 0; }
    app(msg, n, &w, "%s:%s:", b->card, b->conn);
    int r = follow_step(b, msg, n, &w);
    BLOG("%s", msg);
    return r;
}

int kmsb_detach(kmsb_t *b, char *msg, size_t n)
{
    size_t w = 0;
    if (n) msg[0] = 0;
    if (!b->k) { snprintf(msg, n, "not attached"); return -ENOENT; }
    kms_t *k = b->k;
    if (b->poll_id) { g_source_remove(b->poll_id); b->poll_id = 0; }
    if (b->feed.sink_remove) b->feed.sink_remove(b->feed.ctx, k);   /* nothing reaches k after this */
    kms_state ks; kms_get_state(k, &ks);
    kms_close_report rep;
    kms_close_ex(k, &rep);                                         /* plane, route and DPMS, releases, DropMaster, close */
    b->k = NULL;
    b->follow_active = false;
    b->refresh_failed = false;
    b->detaches++;
    advance_generation(b);
    b->status[0] = 0;
    bool degraded = rep.cursor_err || rep.crtc_err || rep.dpms_err;
    app(msg, n, &w, "%s %s", degraded ? "detached-degraded" : "detached", reply_spec(b));
    if (degraded) {
        char errors[3][ERRNAME_BUFSIZE];
        app(msg, n, &w, " restore refused: cursor=%s crtc=%s dpms=%s (master dropped, the card is free)",
            errname(rep.cursor_err, errors[0]), errname(rep.crtc_err, errors[1]), errname(rep.dpms_err, errors[2]));
    }
    if (ks.flips_in_flight)
        app(msg, n, &w, " (%u flip%s in flight abandoned)", ks.flips_in_flight, ks.flips_in_flight == 1 ? "" : "s");
    BLOG("%s", msg);
    announce(b);
    return degraded ? KMSB_DETACH_DEGRADED : 0;
}

void kmsb_free(kmsb_t *b)
{
    if (!b) return;
    char m[256];
    if (b->k) kmsb_detach(b, m, sizeof(m));
    g_free(b);
}

void kmsb_get_status(kmsb_t *b, kmsb_status *st)
{
    memset(st, 0, sizeof(*st));
    st->attached = b->k != NULL;
    st->attaches = b->attaches; st->detaches = b->detaches; st->generation = b->generation;
    if (!b->k) return;
    snprintf(st->spec, sizeof(st->spec), "%s", b->spec);
    st->opts = b->opts;
    st->size_owner = b->follow_active;
    kms_state ks; kms_get_state(b->k, &ks);
    st->mode_set = ks.mode_set; st->mode_w = ks.mode_w; st->mode_h = ks.mode_h; st->mode_hz = ks.mode_hz;
    st->exact = ks.exact; st->zero_copy = ks.zero_copy; st->zc_errno = ks.zc_errno;
    snprintf(st->zc_step, sizeof(st->zc_step), "%s", ks.zc_step);
    st->setup_errno = ks.setup_errno; snprintf(st->setup_step, sizeof(st->setup_step), "%s", ks.setup_step);
    st->flips_in_flight = ks.flips_in_flight;
}

bool kmsb_monitor(kmsb_t *b, kmsb_monitor_info *out)
{
    if (!b->k) { memset(out, 0, sizeof(*out)); out->size = sizeof(*out); out->generation = b->generation; return false; }
    *out = b->mon;
    return true;
}

bool kmsb_ui_info_allowed(kmsb_t *b, const char *from, char *why, size_t n)
{
    if (!b->k || !b->follow_active || (from && !strcmp(from, "kms"))) return true;
    if (why && n)
        snprintf(why, n, "the guest size follows the monitor %s:%s (kms attach ... follow); detach it or attach with "
                 "no-follow to re-size from %s", b->card, b->conn, from ? from : "elsewhere");
    return false;
}

int kmsb_export(kmsb_t *b, kmsb_record *rec)
{
    memset(rec, 0, sizeof(*rec));
    rec->size = sizeof(*rec);
    if (!b->k) return 0;
    rec->attached = true;
    snprintf(rec->spec, sizeof(rec->spec), "%s", b->spec);
    rec->opts = b->opts;
    char m[256];
    return kmsb_detach(b, m, sizeof(m));
}

int kmsb_import(kmsb_t *b, const kmsb_record *rec, char *msg, size_t n)
{
    if (!rec) { snprintf(msg, n, "no record"); return -EINVAL; }
    if (rec->size != sizeof(*rec)) {
        snprintf(msg, n, "record of %u bytes, this binding reads %zu: refused", rec->size, sizeof(*rec));
        return -EINVAL;
    }
    bool term = memchr(rec->spec, 0, sizeof(rec->spec)) != NULL;
    if (!rec->attached) {
        if (!term || rec->spec[0]) { snprintf(msg, n, "a detached record that names an output: refused"); return -EINVAL; }
        if (b->k) { snprintf(msg, n, "already attached to %s (detach first)", b->spec); return -EALREADY; }
        snprintf(msg, n, "detached");
        return 0;
    }
    if (!term || !rec->spec[0]) { snprintf(msg, n, "the record's output is not a terminated name: refused"); return -EINVAL; }
    return kmsb_attach(b, rec->spec, &rec->opts, msg, n);
}

/* ---------------------------------------------------------------- the control line */
#define KMSB_USAGE "usage: kms attach /dev/dri/cardN:CONNECTOR [copy] [follow|no-follow] [take-console] [gen=N] | " \
                   "kms detach [gen=N] | kms status | kms monitor"

static bool parse_gen(const char *a, uint64_t *g)
{
    if (strncmp(a, "gen=", 4) || !a[4]) return false;
    char *end; errno = 0;
    unsigned long long v = strtoull(a + 4, &end, 10);
    if (errno || *end || a[4] == '-' || a[4] == '+') return false;
    *g = v;
    return true;
}

static bool parse_operation(const char *a, uint64_t *op)
{
    if (strncmp(a, "op=", 3) || a[3] < '1' || a[3] > '9') return false;
    char *end; errno = 0;
    unsigned long long v = strtoull(a + 3, &end, 10);
    if (errno || *end) return false;
    *op = v;
    return true;
}

static void operation_finish(kmsb_t *b, bool tagged, const char *terminal, char *reply, size_t n)
{
    if (tagged) {
        snprintf(b->operation_terminal, sizeof(b->operation_terminal), "%s", terminal);
        b->operation_state = OP_DONE;
    }
    snprintf(reply, n, "%s", terminal);
}

/* the attach options of the control line and of --kms-policy: 0, or -EINVAL for an unknown, repeated or conflicting
 * word; gen (if not NULL) takes gen=N */
static int parse_opts(const char *const *a, int na, kmsb_attach_opts *o, bool allow_strict, bool *strict,
                      uint64_t *gen, bool *have_gen, uint64_t *op, bool *have_op)
{
    bool seen_follow = false, seen_copy = false, seen_take = false, seen_verbose = false, seen_strict = false;
    for (int i = 0; i < na; i++) {
        bool *seen = NULL;
        if (!strcmp(a[i], "copy")) { seen = &seen_copy; o->copy = true; }
        else if (!strcmp(a[i], "follow")) { seen = &seen_follow; o->follow = true; }
        else if (!strcmp(a[i], "no-follow")) { seen = &seen_follow; o->follow = false; }
        else if (!strcmp(a[i], "take-console")) { seen = &seen_take; o->take_console = true; }
        else if (!strcmp(a[i], "verbose")) { seen = &seen_verbose; o->verbose = true; }
        else if (allow_strict && !strcmp(a[i], "strict")) { seen = &seen_strict; *strict = true; }
        else if (gen && parse_gen(a[i], gen)) { if (*have_gen) return -EINVAL; *have_gen = true; continue; }
        else if (op && parse_operation(a[i], op)) { if (*have_op) return -EINVAL; *have_op = true; continue; }
        else return -EINVAL;
        if (*seen) return -EINVAL;
        *seen = true;
    }
    return 0;
}

int kmsb_policy_parse(const char *csv, kmsb_attach_opts *o)
{
    g_auto(GStrv) tok = g_strsplit(csv ? csv : "", ",", -1);
    int na = (int)g_strv_length(tok);
    if (na < 1 || na > KMSB_MAX_ARGS) return -EINVAL;
    for (int i = 0; i < na; i++) if (!tok[i][0]) return -EINVAL;
    kmsb_attach_opts t = { 0 };
    bool strict = false;
    if (parse_opts((const char *const *)tok, na, &t, true, &strict, NULL, NULL, NULL, NULL) < 0 || !strict || t.copy) return -EINVAL;
    o->legacy = false; o->follow = t.follow; o->take_console = t.take_console;
    if (t.verbose) o->verbose = true;
    return 0;
}

void kmsb_control(kmsb_t *b, const char *line, char *reply, size_t n)
{
    g_auto(GStrv) tok = g_strsplit_set(line ? line : "", " \t", -1);
    const char *argv[KMSB_MAX_ARGS]; int argc = 0;
    for (int i = 0; tok[i]; i++) {
        if (!tok[i][0]) continue;
        if (argc == KMSB_MAX_ARGS) { snprintf(reply, n, "err too many arguments; " KMSB_USAGE); return; }
        argv[argc++] = tok[i];
    }
    char msg[640] = "", terminal[704];
    uint64_t gen = 0, op = 0; bool have_gen = false, have_op = false;
    if (argc == 2 && !strcmp(argv[0], "op") && !strcmp(argv[1], "reserve")) {
        if (next_operation == UINT64_MAX) { snprintf(reply, n, "err op exhausted"); return; }
        b->operation = ++next_operation;
        b->operation_state = OP_RESERVED;
        b->operation_terminal[0] = 0;
        snprintf(reply, n, "ok op %llu", (unsigned long long)b->operation);
        return;
    }
    if (argc == 3 && !strcmp(argv[0], "op") && !strcmp(argv[1], "cancel")) {
        char arg[40];
        snprintf(arg, sizeof(arg), "op=%s", argv[2]);
        if (!parse_operation(arg, &op) || op != b->operation || b->operation_state == OP_EMPTY) {
            snprintf(reply, n, "err op unknown"); return;
        }
        if (b->operation_state == OP_DONE) snprintf(reply, n, "ok op result %s", b->operation_terminal);
        else { b->operation_state = OP_CANCELLED; snprintf(reply, n, "ok op cancelled"); }
        return;
    }
    if (argc >= 1 && !strcmp(argv[0], "attach")) {
        if (argc < 2) { snprintf(reply, n, "err " KMSB_USAGE); return; }
        kmsb_attach_opts o = { 0 };
        if (parse_opts(argv + 2, argc - 2, &o, false, NULL, &gen, &have_gen, &op, &have_op) < 0) { snprintf(reply, n, "err " KMSB_USAGE); return; }
        if (have_op && (op != b->operation || b->operation_state != OP_RESERVED)) { snprintf(reply, n, "err op stale"); return; }
        if (have_op && !have_gen) { operation_finish(b, true, "err op requires gen", reply, n); return; }
        if (have_gen && b->generation == UINT64_MAX) {
            operation_finish(b, have_op, "err gen exhausted", reply, n); return;
        }
        if (have_gen && gen != b->generation) {
            snprintf(terminal, sizeof(terminal), "err stale: the binding is at gen=%llu, not %llu (read kms status again)",
                     (unsigned long long)b->generation, (unsigned long long)gen);
            operation_finish(b, have_op, terminal, reply, n);
            return;
        }
        int r = kmsb_attach(b, argv[1], &o, msg, sizeof(msg));
        snprintf(terminal, sizeof(terminal), "%s %s", r ? "err" : "ok", msg);
        operation_finish(b, have_op, terminal, reply, n);
    } else if (argc >= 1 && !strcmp(argv[0], "detach")) {
        if (argc > 3) { snprintf(reply, n, "err " KMSB_USAGE); return; }
        for (int i = 1; i < argc; i++) {
            if (parse_gen(argv[i], &gen)) { if (have_gen) { snprintf(reply, n, "err " KMSB_USAGE); return; } have_gen = true; }
            else if (parse_operation(argv[i], &op)) { if (have_op) { snprintf(reply, n, "err " KMSB_USAGE); return; } have_op = true; }
            else { snprintf(reply, n, "err " KMSB_USAGE); return; }
        }
        if (have_op && (op != b->operation || b->operation_state != OP_RESERVED)) { snprintf(reply, n, "err op stale"); return; }
        if (have_op && !have_gen) { operation_finish(b, true, "err op requires gen", reply, n); return; }
        if (have_gen && b->generation == UINT64_MAX) {
            operation_finish(b, have_op, "err gen exhausted", reply, n); return;
        }
        if (have_gen && gen != b->generation) {
            snprintf(terminal, sizeof(terminal), "err stale: the binding is at gen=%llu, not %llu (read kms status again)",
                     (unsigned long long)b->generation, (unsigned long long)gen);
            operation_finish(b, have_op, terminal, reply, n);
            return;
        }
        int r = kmsb_detach(b, msg, sizeof(msg));
        snprintf(terminal, sizeof(terminal), "%s %s", r < 0 ? "err" : "ok", msg);
        operation_finish(b, have_op, terminal, reply, n);
    } else if (argc == 1 && !strcmp(argv[0], "status")) {
        kmsb_status st; kmsb_get_status(b, &st);
        if (!st.attached) {
            snprintf(reply, n, "ok detached gen=%llu attaches=%llu detaches=%llu", (unsigned long long)st.generation,
                     (unsigned long long)st.attaches, (unsigned long long)st.detaches);
            return;
        }
        char mode[48], zc[48], setup[48], error[ERRNAME_BUFSIZE];
        if (st.mode_set) snprintf(mode, sizeof(mode), "%ux%u@%u", st.mode_w, st.mode_h, st.mode_hz);
        else snprintf(mode, sizeof(mode), "none");
        if (st.zc_errno) snprintf(zc, sizeof(zc), "%s:%s", st.zc_step, errname(st.zc_errno, error));
        else snprintf(zc, sizeof(zc), "none");
        if (st.setup_errno) snprintf(setup, sizeof(setup), "%s:%s", st.setup_step, errname(st.setup_errno, error));
        else snprintf(setup, sizeof(setup), "none");
        for (char *p = setup; *p; p++) if (*p == ' ') *p = '-';
        snprintf(reply, n, "ok attached %s status=%s mode=%s exact=%d path=%s zc=%s setup=%s follow=%d size_owner=%d copy=%d "
                 "take_console=%d legacy=%d flips=%u gen=%llu attaches=%llu detaches=%llu", st.spec, b->status, mode,
                 st.exact, st.zero_copy ? "zero-copy" : st.mode_set ? "copy" : "none", zc, setup, st.opts.follow,
                 st.size_owner, st.opts.copy, st.opts.take_console, st.opts.legacy, st.flips_in_flight,
                 (unsigned long long)st.generation, (unsigned long long)st.attaches, (unsigned long long)st.detaches);
    } else if (argc == 1 && !strcmp(argv[0], "monitor")) {
        if (!b->k) { snprintf(reply, n, "ok detached gen=%llu", (unsigned long long)b->generation); return; }
        const kmsb_monitor_info *m = &b->mon;
        const kmsb_mode *p = NULL;
        for (uint32_t i = 0; i < m->nmodes && !p; i++) if (m->modes[i].preferred) p = &m->modes[i];
        char pref[48] = "none";
        if (p) snprintf(pref, sizeof(pref), "%ux%u@%.0f", p->width, p->height, p->refresh_hz);
        snprintf(reply, n, "ok %s:%s %s %ux%umm serial=0x%08x name=%s modes=%u%s preferred=%s edid=%u%s gen=%llu", m->card,
                 m->connector, m->connected ? "connected" : "disconnected", m->width_mm, m->height_mm, m->edid_serial,
                 m->edid_name[0] ? m->edid_name : "-", m->nmodes, m->modes_truncated ? "+" : "", pref, m->edid_len,
                 m->edid_truncated ? "+" : "", (unsigned long long)m->generation);
    } else {
        snprintf(reply, n, "err " KMSB_USAGE);
    }
}
