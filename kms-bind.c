/*
 * kms-bind: a monitor bound to and unbound from a running device at runtime (UD-2 D1; FIX_CANDIDATE UD2-DISP
 * section 3, UD-1 design 2.7 K-core).  See kms-bind.h for the contract.
 *
 * attach SPEC: sysfs probe (connector present and connected; no fbcon console on the card unless take-console) ->
 *   kms_open_ex (open, SetMaster - EBUSY while another master holds the card -, a CRTC that lights no other
 *   connector) -> the sink joins the feed -> the current scanout and cursor are replayed -> the 1 s connector poll ->
 *   the provider event -> follow (ui_info of the preferred size).
 * detach: the poll stops, the sink leaves the feed (no frame, cursor or flip reaches it afterwards), kms_close
 *   (cursor plane cleared, CRTC restored, imports and buffers released, DropMaster, close), the provider event.
 *   The device and the guest are untouched; the guest keeps its current size (S3, recommended default).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/fb.h>
#include <glib.h>
#include <xf86drmMode.h>
#include "kms-bind.h"

#define BLOG(...) do { fprintf(stderr, "kms: " __VA_ARGS__); fputc('\n', stderr); } while (0)
#define CON_MAX 63                  /* MAX_NR_CONSOLES: FBIOGET_CON2FBMAP takes consoles 1..63 */

struct kmsb {
    kmsb_feed feed;
    char sysroot[256];
    kms_t *k;
    char spec[96], card[32], conn[32];
    kmsb_attach_opts opts;
    bool follow_active;             /* follow asked and the device has ui_info: the monitor owns the guest size */
    guint poll_id;
    char status[32];                /* the connector's last sysfs status */
    uint64_t generation, attaches, detaches;
    kmsb_monitor_info mon;          /* the last provider snapshot */
};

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

/* Is an fbcon console on this card?  1 yes (why says which), 0 no, never "unknown": a map that cannot be read
 * counts as yes (the console must not be disturbed).  The card's fbdev emulation registers
 * /sys/class/drm/CARD/device/graphics/fbN; fbcon draws only when a frame-buffer vtconsole is bound; which fb each
 * console uses is fbcon's con2fb map (FBIOGET_CON2FBMAP, consoles 1..63). */
static int console_on_card(const kmsb_t *b, const char *card, char *why, size_t n)
{
    g_autofree char *gdir = g_strdup_printf("%s/sys/class/drm/%s/device/graphics", b->sysroot, card);
    int fbs[8], nfb = 0;
    DIR *d = opendir(gdir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && nfb < 8) {
            int idx; char tail;
            if (sscanf(e->d_name, "fb%d%c", &idx, &tail) == 1) fbs[nfb++] = idx;
        }
        closedir(d);
    }
    if (!nfb) return 0;                                       /* no fbdev on this card: no console can be on it */
    bool bound = false;
    g_autofree char *vdir = g_strdup_printf("%s/sys/class/vtconsole", b->sysroot);
    d = opendir(vdir);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) && !bound) {
            if (strncmp(e->d_name, "vtcon", 5)) continue;
            char name[128] = "", bind[8] = "";
            g_autofree char *rn = g_strdup_printf("/sys/class/vtconsole/%s/name", e->d_name);
            g_autofree char *rb = g_strdup_printf("/sys/class/vtconsole/%s/bind", e->d_name);
            if (read_line(b, rn, name, sizeof(name)) && read_line(b, rb, bind, sizeof(bind)))
                bound = strstr(name, "frame buffer") && !strcmp(bind, "1");
        }
        closedir(d);
    }
    if (!bound) return 0;                                     /* fbcon is not drawing on any frame buffer */
    for (int i = 0; i < nfb; i++) {
        char dev[32]; snprintf(dev, sizeof(dev), "/dev/fb%d", fbs[i]);
        int fd = open(dev, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            snprintf(why, n, "fbcon's console map cannot be read (%s: %s): assuming the console is on %s", dev,
                     strerror(errno), card);
            return 1;
        }
        for (uint32_t c = 1; c <= CON_MAX; c++) {
            struct fb_con2fbmap m = { .console = c };
            if (ioctl(fd, FBIOGET_CON2FBMAP, &m) < 0) {
                snprintf(why, n, "fbcon's console map cannot be read (FBIOGET_CON2FBMAP on %s: %s): assuming the console "
                         "is on %s", dev, strerror(errno), card);
                close(fd);
                return 1;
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
    m->connected = !strcmp(b->status, "connected");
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

static gboolean poll_cb(gpointer data) { kmsb_poll(data); return G_SOURCE_CONTINUE; }

void kmsb_poll(kmsb_t *b)
{
    if (!b->k) return;
    char st[32];
    if (!connector_status(b, b->card, b->conn, st, sizeof(st))) snprintf(st, sizeof(st), "unknown");
    if (!strcmp(st, b->status)) return;
    BLOG("%s:%s: %s -> %s", b->card, b->conn, b->status[0] ? b->status : "?", st);
    snprintf(b->status, sizeof(b->status), "%s", st);
    if (b->feed.connector_status) b->feed.connector_status(b->feed.ctx, st);
    kms_refresh_connector(b->k);
    b->generation++;
    announce(b);
}

static bool parse_spec(const char *spec, char *path, size_t pn, char *card, size_t cn, char *conn, size_t on)
{
    const char *colon = strchr(spec, ':');
    size_t plen = colon ? (size_t)(colon - spec) : strlen(spec);
    if (!plen || plen >= pn) return false;
    memcpy(path, spec, plen); path[plen] = 0;
    const char *slash = strrchr(path, '/');
    snprintf(card, cn, "%.31s", slash ? slash + 1 : path);
    snprintf(conn, on, "%s", colon ? colon + 1 : "");
    return card[0] != 0;
}

int kmsb_attach(kmsb_t *b, const char *spec, const kmsb_attach_opts *o, char *msg, size_t n)
{
    char path[96], card[32], conn[32], st[32] = "";
    if (b->k) { snprintf(msg, n, "already attached to %s (detach first)", b->spec); return -EALREADY; }
    if (!spec || strlen(spec) >= sizeof(b->spec) || !parse_spec(spec, path, sizeof(path), card, sizeof(card), conn, sizeof(conn))) {
        snprintf(msg, n, "bad output %s: give /dev/dri/cardN:CONNECTOR", spec ? spec : "(none)");
        return -EINVAL;
    }
    if (!o->legacy) {
        if (!conn[0]) { snprintf(msg, n, "bad output %s: give /dev/dri/cardN:CONNECTOR", spec); return -EINVAL; }
        if (!connector_status(b, card, conn, st, sizeof(st))) {
            snprintf(msg, n, "no connector %s-%s on this host", card, conn);
            return -ENOENT;
        }
        if (strcmp(st, "connected")) { snprintf(msg, n, "%s:%s is %s", card, conn, st); return -ENOTCONN; }
        char why[256] = "";
        if (!o->take_console && console_on_card(b, card, why, sizeof(why))) {
            snprintf(msg, n, "%s: refused before opening %s (DRM master is per card and would stop the console); "
                     "take-console overrides", why, card);
            return -EBUSY;
        }
    }
    kms_open_opts ko = { .verbose = o->verbose, .require_connected = !o->legacy, .free_crtc = !o->legacy };
    char err[256] = "";
    int code = 0;
    kms_t *k = kms_open_ex(spec, &ko, err, sizeof(err), &code);
    if (!k) { snprintf(msg, n, "%s", err[0] ? err : "kms open failed"); return code ? code : -EIO; }
    kms_set_allow_zero_copy(k, !o->copy);
    b->k = k;
    b->opts = *o;
    snprintf(b->spec, sizeof(b->spec), "%s", spec);
    snprintf(b->card, sizeof(b->card), "%s", kms_card_name(k));
    snprintf(b->conn, sizeof(b->conn), "%s", kms_connector_name(k));
    if (!st[0] && !connector_status(b, b->card, b->conn, st, sizeof(st))) snprintf(st, sizeof(st), "unknown");
    snprintf(b->status, sizeof(b->status), "%s", st);
    b->attaches++;
    b->generation++;
    /* the sink joins the feed, then the device's current picture and cursor are replayed into it */
    if (b->feed.sink_add) b->feed.sink_add(b->feed.ctx, k);
    kmsb_scanout s;
    bool have_scan = b->feed.get_scanout && b->feed.get_scanout(b->feed.ctx, &s);
    if (have_scan) kms_scanout(k, s.pix, s.width, s.height, s.stride, s.enabled, s.fd, s.offset);
    kmsb_cursor c;
    if (b->feed.get_cursor && b->feed.get_cursor(b->feed.ctx, &c) && c.have)
        kms_cursor(k, c.argb, c.w, c.h, c.hot_x, c.hot_y, true, c.visible, c.x, c.y);
    b->poll_id = g_timeout_add(1000, poll_cb, b);
    announce(b);
    /* the reply: the mode and path the CRTC acknowledged */
    kms_state ks; kms_get_state(k, &ks);
    int w = snprintf(msg, n, "attached %s:%s", b->card, b->conn);
    if (ks.mode_set) w += snprintf(msg + w, n > (size_t)w ? n - w : 0, " %ux%u@%u %s %s", ks.mode_w, ks.mode_h, ks.mode_hz,
                                   ks.exact ? "exact" : "centered", ks.zero_copy ? "zero-copy" : "copy");
    else w += snprintf(msg + w, n > (size_t)w ? n - w : 0, " %s", have_scan ? "no-mode" : "no-scanout (mode set with the first frame)");
    /* follow: the guest is asked for the monitor's preferred size; while it follows, the size is the monitor's (S3) */
    b->follow_active = false;
    if (o->follow) {
        if (!b->feed.ui_info) {
            w += snprintf(msg + w, n > (size_t)w ? n - w : 0, " follow unsupported (the device has no ui_info)");
        } else {
            const kmsb_mode *p = NULL;
            for (uint32_t i = 0; i < b->mon.nmodes && !p; i++) if (b->mon.modes[i].preferred) p = &b->mon.modes[i];
            if (!p && b->mon.nmodes) p = &b->mon.modes[0];
            if (p) {
                b->follow_active = true;
                int r = b->feed.ui_info(b->feed.ctx, p->width, p->height, b->mon.width_mm, b->mon.height_mm, 0);
                w += snprintf(msg + w, n > (size_t)w ? n - w : 0, " follow %ux%u %s", p->width, p->height,
                              r == 0 ? "queued" : r > 0 ? "unchanged" : strerror(-r));
            } else {
                w += snprintf(msg + w, n > (size_t)w ? n - w : 0, " follow: the monitor lists no mode");
            }
        }
    }
    BLOG("%s", msg);
    return 0;
}

int kmsb_detach(kmsb_t *b, char *msg, size_t n)
{
    if (!b->k) { snprintf(msg, n, "not attached"); return -ENOENT; }
    kms_t *k = b->k;
    if (b->poll_id) { g_source_remove(b->poll_id); b->poll_id = 0; }
    if (b->feed.sink_remove) b->feed.sink_remove(b->feed.ctx, k);   /* nothing reaches k after this */
    kms_state ks; kms_get_state(k, &ks);
    kms_close(k);                                                  /* plane, CRTC restore, releases, DropMaster, close */
    b->k = NULL;
    b->follow_active = false;
    b->detaches++;
    b->generation++;
    b->status[0] = 0;
    int w = snprintf(msg, n, "detached %s:%s", b->card, b->conn);
    if (ks.flips_in_flight)
        snprintf(msg + w, n > (size_t)w ? n - w : 0, " (%u flip%s in flight abandoned)", ks.flips_in_flight,
                 ks.flips_in_flight == 1 ? "" : "s");
    BLOG("%s", msg);
    announce(b);
    return 0;
}

void kmsb_free(kmsb_t *b)
{
    if (!b) return;
    char m[128];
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
    kms_state ks; kms_get_state(b->k, &ks);
    st->mode_set = ks.mode_set; st->mode_w = ks.mode_w; st->mode_h = ks.mode_h; st->mode_hz = ks.mode_hz;
    st->exact = ks.exact; st->zero_copy = ks.zero_copy; st->zc_errno = ks.zc_errno;
    snprintf(st->zc_step, sizeof(st->zc_step), "%s", ks.zc_step);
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

void kmsb_export(kmsb_t *b, kmsb_record *rec)
{
    memset(rec, 0, sizeof(*rec));
    rec->size = sizeof(*rec);
    if (!b->k) return;
    rec->attached = true;
    snprintf(rec->spec, sizeof(rec->spec), "%s", b->spec);
    rec->opts = b->opts;
    char m[160];
    kmsb_detach(b, m, sizeof(m));
}

int kmsb_import(kmsb_t *b, const kmsb_record *rec, char *msg, size_t n)
{
    if (!rec || rec->size < sizeof(*rec) || !rec->attached) { snprintf(msg, n, "detached"); return 0; }
    return kmsb_attach(b, rec->spec, &rec->opts, msg, n);
}

/* RED r3: the interface only (the behaviour is in the GREEN commit) */
int kmsb_policy_parse(const char *csv, kmsb_attach_opts *o) { (void)csv; (void)o; return -ENOSYS; }
int kmsb_follow_retry(kmsb_t *b, char *msg, size_t n) { (void)b; snprintf(msg, n, "not implemented"); return -ENOSYS; }

/* ---------------------------------------------------------------- the control line */
#define KMSB_USAGE "usage: kms attach /dev/dri/cardN:CONNECTOR [copy] [follow|no-follow] [take-console] | kms detach | " \
                   "kms status | kms monitor"

static const char *errname(int e)
{
    const char *s = e ? strerrorname_np(e) : NULL;
    return s ? s : "0";
}

void kmsb_control(kmsb_t *b, const char *line, char *reply, size_t n)
{
    g_auto(GStrv) tok = g_strsplit_set(line ? line : "", " \t", -1);
    const char *argv[16]; int argc = 0;
    for (int i = 0; tok[i] && argc < 16; i++) if (tok[i][0]) argv[argc++] = tok[i];
    char msg[512] = "";
    if (argc >= 1 && !strcmp(argv[0], "attach")) {
        if (argc < 2) { snprintf(reply, n, "err " KMSB_USAGE); return; }
        kmsb_attach_opts o = { 0 };
        for (int i = 2; i < argc; i++) {
            if (!strcmp(argv[i], "copy")) o.copy = true;
            else if (!strcmp(argv[i], "follow")) o.follow = true;
            else if (!strcmp(argv[i], "no-follow")) o.follow = false;
            else if (!strcmp(argv[i], "take-console")) o.take_console = true;
            else if (!strcmp(argv[i], "verbose")) o.verbose = true;
            else { snprintf(reply, n, "err " KMSB_USAGE); return; }
        }
        int r = kmsb_attach(b, argv[1], &o, msg, sizeof(msg));
        snprintf(reply, n, "%s %s", r ? "err" : "ok", msg);
    } else if (argc == 1 && !strcmp(argv[0], "detach")) {
        int r = kmsb_detach(b, msg, sizeof(msg));
        snprintf(reply, n, "%s %s", r ? "err" : "ok", msg);
    } else if (argc == 1 && !strcmp(argv[0], "status")) {
        kmsb_status st; kmsb_get_status(b, &st);
        if (!st.attached) {
            snprintf(reply, n, "ok detached gen=%llu attaches=%llu detaches=%llu", (unsigned long long)st.generation,
                     (unsigned long long)st.attaches, (unsigned long long)st.detaches);
            return;
        }
        char mode[48], zc[48];
        if (st.mode_set) snprintf(mode, sizeof(mode), "%ux%u@%u", st.mode_w, st.mode_h, st.mode_hz);
        else snprintf(mode, sizeof(mode), "none");
        if (st.zc_errno) snprintf(zc, sizeof(zc), "%s:%s", st.zc_step, errname(st.zc_errno));
        else snprintf(zc, sizeof(zc), "none");
        snprintf(reply, n, "ok attached %s status=%s mode=%s exact=%d path=%s zc=%s follow=%d copy=%d take_console=%d "
                 "flips=%u gen=%llu attaches=%llu detaches=%llu", st.spec, b->status, mode, st.exact,
                 st.zero_copy ? "zero-copy" : st.mode_set ? "copy" : "none", zc, b->follow_active, st.opts.copy,
                 st.opts.take_console, st.flips_in_flight, (unsigned long long)st.generation,
                 (unsigned long long)st.attaches, (unsigned long long)st.detaches);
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
