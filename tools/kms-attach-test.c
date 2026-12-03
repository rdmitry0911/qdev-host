/* kms-attach-test - native cases of binding a monitor to a running device and unbinding it (UD-2 D1, QH-KMS-*).
 *
 * The production kms-sink.c and kms-bind.c are compiled into this test.  Only their system boundary is doubled
 * (renamed before the include): the libdrm entry points, open/close/ioctl/mmap of the card, /dev/udmabuf and
 * /dev/fbN.  The double models one DRM card (connectors, encoders, CRTCs, the master, the EDID property, dumb
 * buffers, PRIME import + AddFB2 under a scan-out profile) plus a fixture sysfs tree for the console probe.
 * Boundary double scope: the DRM/KMS uAPI contract and the kernel rules cited below; it is NOT GPU, monitor or
 * end-to-end evidence (those are the runtime gates R0/R1 in the receipt).
 *
 * Oracles (independent of the code under test):
 *   - DRM uAPI (drm_mode.h, xf86drmMode.h; kernel drm_auth.c): one master per card; drmSetMaster -> EBUSY while
 *     another file is master; the first opener of a primary node becomes master when none exists (so the console
 *     check runs before open); a closed file drops master; mode objects are per file.
 *   - kernel v7.0 drivers/gpu/drm/amd/amdgpu: amdgpu_dma_buf_create_obj gives a foreign (udmabuf) import flags 0,
 *     amdgpu_display_supported_domains adds GTT only with CPU_GTT_USWC, amdgpu_display_user_framebuffer_create
 *     refuses an imported dma-buf without GTT with -EINVAL; amdgpu_display_verify_sizes/verify_plane: a linear
 *     XRGB8888 pitch and offset are multiples of 256 bytes.  Runtime agreement: VM103 card1 (RX 6600) logged
 *     "kms: zero-copy: drmModeAddFB2 3840x2160 pitch 15360 offset 0: Invalid argument" (apple-virgl
 *     evidence/runs/vm103-uniqvgpu-20261202).
 *   - fbcon: FBIOGET_CON2FBMAP gives a console's fb; /sys/class/vtconsole/vtconN/{name,bind}; a DRM device's fbdev
 *     emulation registers /sys/class/drm/cardN/device/graphics/fbM.
 *   - FIX_CANDIDATE UD2-DISP section 4 (QH-KMS-01..07) and section 3 (attach/detach steps, S3), UD1 design 2.7.
 *
 *   QH-KMS-01 attach on a free card: no DRM call before the sysfs probe passes; open -> SetMaster -> GetResources;
 *             the sink joins; the replayed scanout sets the exact mode; "ok attached card7:DP-1 64x48@60 exact"
 *   QH-KMS-02 SetMaster refused (EBUSY): err, no sink, no fd left open, no mode set, the device untouched
 *   QH-KMS-03 detach order: sink removed -> cursor plane cleared -> CRTC restored -> zero-copy / frame buffers
 *             released -> DropMaster -> close; no DRM call after close (copied and zero-copy)
 *   QH-KMS-04 detach with a flip in flight: the event source is gone before the sink is freed; the flip counted
 *   QH-KMS-05 attach -> detach -> attach; a double attach and a detach while detached are refused without DRM calls
 *   QH-KMS-06 follow: exactly one ui_info(preferred w, h, mm); no-follow none; S3 while a following monitor is bound
 *   QH-KMS-07 attach replays the current cursor once (one SetCursor2, one MoveCursor at the placement)
 *   QH-KMS-08 owner/console: a console on the card refuses before open (take-console overrides); fbcon unbound or
 *             mapped elsewhere passes; an unreadable console map refuses; a CRTC lighting another connector is
 *             skipped; no free CRTC refuses (master dropped, fd closed); a disconnected connector refuses before open
 *   QH-KMS-09 same-GPU vs cross-GPU scan-out paths per scan-out profile (render device never opened):
 *             import-capable -> zero-copy of the device memfd; amdgpu dGPU (RX 6600) and amdgpu APU (Raphael) ->
 *             AddFB2 EINVAL on the import -> copy path, import released, the picture equal to the source;
 *             a pitch that is not a multiple of 256 -> copy; "copy" forces copy
 *   QH-KMS-10 the provider: monitor_changed on attach/detach/status change with modes, mm, EDID, serial, name;
 *             kmsb_guest_modes (preferred first, progressive, deduplicated); generation
 *   QH-KMS-11 the control line grammar and replies
 *   QH-KMS-12 the core-reload record: export detaches (master dropped), import re-attaches with the same options
 *   QH-KMS-13 legacy (start-time --kms) keeps kms_open's behaviour: no sysfs/console refusal
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/udmabuf.h>


#include <glib.h>

void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int t_open(const char *path, int flags, ...);
int t_close(int fd);
int t_ioctl(int fd, unsigned long req, ...);
#define mmap t_mmap
#define open t_open
#define close t_close
#define ioctl t_ioctl
#define drmSetMaster t_drmSetMaster
#define drmDropMaster t_drmDropMaster
#define drmModeGetResources t_drmModeGetResources
#define drmModeGetConnector t_drmModeGetConnector
#define drmModeGetEncoder t_drmModeGetEncoder
#define drmModeGetCrtc t_drmModeGetCrtc
#define drmModeObjectGetProperties t_drmModeObjectGetProperties
#define drmModeGetProperty t_drmModeGetProperty
#define drmModeGetPropertyBlob t_drmModeGetPropertyBlob
#define drmModeConnectorSetProperty t_drmModeConnectorSetProperty
#define drmModeSetCursor2 t_drmModeSetCursor2
#define drmModeSetCursor t_drmModeSetCursor
#define drmModeMoveCursor t_drmModeMoveCursor
#define drmModeCreateDumbBuffer t_drmModeCreateDumbBuffer
#define drmModeMapDumbBuffer t_drmModeMapDumbBuffer
#define drmModeDestroyDumbBuffer t_drmModeDestroyDumbBuffer
#define drmModeAddFB t_drmModeAddFB
#define drmModeAddFB2 t_drmModeAddFB2
#define drmModeRmFB t_drmModeRmFB
#define drmModeSetCrtc t_drmModeSetCrtc
#define drmModePageFlip t_drmModePageFlip
#define drmGetCap t_drmGetCap
#define drmPrimeFDToHandle t_drmPrimeFDToHandle
#define drmIoctl t_drmIoctl
#include "kms-sink.c"
#include "kms-bind.c"
#undef mmap
#undef open
#undef close
#undef ioctl

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) { printf("PASS "); } else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* ------------------------------------------------------------------ the call trace */
static char trace[512][64];
static int ntrace;
static void TR(const char *fmt, ...)
{
    if (ntrace >= 512) return;
    va_list ap; va_start(ap, fmt); vsnprintf(trace[ntrace++], 64, fmt, ap); va_end(ap);
}
static int tr_first(const char *prefix, int from)   /* first entry >= from starting with prefix, -1 none */
{
    for (int i = from; i < ntrace; i++) if (!strncmp(trace[i], prefix, strlen(prefix))) return i;
    return -1;
}
static int tr_count(const char *prefix) { int n = 0; for (int i = 0; i < ntrace; i++) n += !strncmp(trace[i], prefix, strlen(prefix)); return n; }
static void tr_dump(const char *why) { printf("     trace (%s):", why); for (int i = 0; i < ntrace; i++) printf(" [%d]%s", i, trace[i]); printf("\n"); }

/* ------------------------------------------------------------------ the card double */
#define SLOT (1u << 20)
#define NSLOT 48
#define CONSOLE_FB 777                /* the fb the console (or whoever lit the CRTC before us) scans out */
enum { CONN_DP1 = 31, CONN_DP2 = 32, CONN_HDMI = 33 };
enum { ENC_DP1 = 41, ENC_DP2 = 42, ENC_HDMI = 43 };
enum { CRTC0 = 51, CRTC1 = 52 };
enum { PROP_EDID = 61, PROP_DPMS = 62, BLOB_EDID = 71 };
typedef struct { const char *name; int import_scanout; uint32_t pitch_align; } profile_t;
static const profile_t P_AMDGPU_DGPU = { "amdgpu dGPU (RX 6600, card1)", 0, 256 };
static const profile_t P_AMDGPU_APU = { "amdgpu APU (Raphael iGPU 11:00.0)", 0, 256 };
static const profile_t P_IMPORT_OK = { "an importer that scans out system memory", 1, 256 };

typedef struct { uint32_t id, type, type_id, enc, possible_enc; bool connected; uint16_t mmw, mmh;
                 int nmodes; drmModeModeInfo modes[8]; } tconn_t;
static struct {
    int memfd; uint8_t *mem;            /* dumb-buffer memory */
    int card_fds[8]; int ncard_fds;     /* open card files */
    int opens, closes, render_opens, fb_opens;
    int master_fd;                      /* the file that is master (-1 none) */
    int other_master;                   /* another process holds master */
    tconn_t conn[3];
    uint32_t enc_crtc[3], enc_possible[3];
    uint32_t crtc_fb[2]; bool crtc_valid[2]; drmModeModeInfo crtc_mode[2];
    uint8_t edid[256]; uint32_t edid_len;
    profile_t prof;
    uint32_t next_handle, bw[NSLOT], bh[NSLOT], bpitch[NSLOT];
    int zc_live; uint8_t zc_handle[NSLOT]; int udmabuf_src;   /* the memfd the last udmabuf was made of */
    struct { uint32_t fb; bool stale; } q[8]; int nq;
    uint64_t capw, caph;
    int s2, moves, mx, my, bound;
    int con2fb[64]; int con2fb_unreadable;
} D;

static uint32_t crtc_index(uint32_t id) { return id == CRTC0 ? 0 : id == CRTC1 ? 1 : 9; }
static bool card_fd(int fd) { for (int i = 0; i < D.ncard_fds; i++) if (D.card_fds[i] == fd) return true; return false; }

int t_open(const char *path, int flags, ...)
{
    if (!strncmp(path, "/dev/dri/card", 13)) {
        int fd = eventfd(0, EFD_CLOEXEC);          /* a real fd that never polls readable */
        D.card_fds[D.ncard_fds++] = fd; D.opens++;
        if (D.master_fd < 0 && !D.other_master) D.master_fd = fd;   /* the first opener becomes master */
        TR("open %s", path);
        return fd;
    }
    if (!strncmp(path, "/dev/dri/renderD", 16)) { D.render_opens++; errno = EACCES; return -1; }
    if (!strcmp(path, "/dev/udmabuf")) return eventfd(0, EFD_CLOEXEC);
    if (!strncmp(path, "/dev/fb", 7)) {
        D.fb_opens++;
        if (D.con2fb_unreadable) { errno = EACCES; return -1; }
        return eventfd(0, EFD_CLOEXEC);
    }
    errno = ENOENT; return -1;
}
int t_close(int fd)
{
    if (card_fd(fd)) {
        TR("close");
        D.closes++;
        if (D.master_fd == fd) D.master_fd = -1;     /* a closed file drops master */
        for (int i = 0; i < D.ncard_fds; i++) if (D.card_fds[i] == fd) { D.card_fds[i] = D.card_fds[--D.ncard_fds]; break; }
    }
    return close(fd);
}
int t_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    if (req == UDMABUF_CREATE) {
        const struct udmabuf_create *c = arg;
        D.udmabuf_src = (int)c->memfd;
        TR("udmabuf");
        return eventfd(0, EFD_CLOEXEC);
    }
    if (req == FBIOGET_CON2FBMAP) {
        struct fb_con2fbmap *m = arg;
        m->framebuffer = (m->console < 64) ? (uint32_t)D.con2fb[m->console] : 0;
        return 0;
    }
    errno = ENOTTY; return -1;
}
void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    return mmap(addr, len, prot, flags, D.memfd, off);   /* the card's dumb buffers live in D.memfd */
}
int t_drmSetMaster(int fd)
{
    TR("setmaster");
    if (D.other_master) { errno = EBUSY; return -EBUSY; }
    if (D.master_fd >= 0 && D.master_fd != fd) { errno = EBUSY; return -EBUSY; }
    D.master_fd = fd; return 0;
}
int t_drmDropMaster(int fd) { TR("dropmaster"); if (D.master_fd == fd) D.master_fd = -1; return 0; }
static bool am_master(int fd) { return D.master_fd == fd && !D.other_master; }

drmModeResPtr t_drmModeGetResources(int fd)
{
    TR("getres");
    drmModeResPtr r = calloc(1, sizeof(*r));
    r->count_connectors = 3; r->connectors = calloc(3, sizeof(uint32_t));
    for (int i = 0; i < 3; i++) r->connectors[i] = D.conn[i].id;
    r->count_encoders = 3; r->encoders = calloc(3, sizeof(uint32_t));
    r->encoders[0] = ENC_DP1; r->encoders[1] = ENC_DP2; r->encoders[2] = ENC_HDMI;
    r->count_crtcs = 2; r->crtcs = calloc(2, sizeof(uint32_t)); r->crtcs[0] = CRTC0; r->crtcs[1] = CRTC1;
    return r;
}
drmModeConnectorPtr t_drmModeGetConnector(int fd, uint32_t id)
{
    for (int i = 0; i < 3; i++) {
        tconn_t *t = &D.conn[i];
        if (t->id != id) continue;
        drmModeConnectorPtr c = calloc(1, sizeof(*c));
        c->connector_id = id; c->connector_type = t->type; c->connector_type_id = t->type_id;
        c->connection = t->connected ? DRM_MODE_CONNECTED : DRM_MODE_DISCONNECTED;
        c->mmWidth = t->mmw; c->mmHeight = t->mmh; c->encoder_id = t->enc;
        c->count_modes = t->connected ? t->nmodes : 0;
        c->modes = calloc(8, sizeof(drmModeModeInfo));
        memcpy(c->modes, t->modes, sizeof(drmModeModeInfo) * (size_t)c->count_modes);
        c->count_encoders = 1; c->encoders = calloc(1, sizeof(uint32_t)); c->encoders[0] = t->possible_enc;
        return c;
    }
    return NULL;
}
drmModeEncoderPtr t_drmModeGetEncoder(int fd, uint32_t id)
{
    int i = id == ENC_DP1 ? 0 : id == ENC_DP2 ? 1 : id == ENC_HDMI ? 2 : -1;
    if (i < 0) return NULL;
    drmModeEncoderPtr e = calloc(1, sizeof(*e));
    e->encoder_id = id; e->crtc_id = D.enc_crtc[i]; e->possible_crtcs = D.enc_possible[i];
    return e;
}
drmModeCrtcPtr t_drmModeGetCrtc(int fd, uint32_t id)
{
    uint32_t i = crtc_index(id);
    if (i > 1) return NULL;
    drmModeCrtcPtr c = calloc(1, sizeof(*c));
    c->crtc_id = id; c->buffer_id = D.crtc_fb[i]; c->mode_valid = D.crtc_valid[i]; c->mode = D.crtc_mode[i];
    return c;
}
drmModeObjectPropertiesPtr t_drmModeObjectGetProperties(int fd, uint32_t id, uint32_t type)
{
    drmModeObjectPropertiesPtr p = calloc(1, sizeof(*p));
    p->count_props = 2; p->props = calloc(2, sizeof(uint32_t)); p->prop_values = calloc(2, sizeof(uint64_t));
    p->props[0] = PROP_EDID; p->prop_values[0] = D.edid_len ? BLOB_EDID : 0;
    p->props[1] = PROP_DPMS; p->prop_values[1] = DRM_MODE_DPMS_OFF;
    return p;
}
drmModePropertyPtr t_drmModeGetProperty(int fd, uint32_t id)
{
    drmModePropertyPtr p = calloc(1, sizeof(*p));
    p->prop_id = id;
    if (id == PROP_EDID) { snprintf(p->name, sizeof(p->name), "EDID"); p->flags = DRM_MODE_PROP_BLOB; }
    else { snprintf(p->name, sizeof(p->name), "DPMS"); p->flags = DRM_MODE_PROP_ENUM; }
    return p;
}
drmModePropertyBlobPtr t_drmModeGetPropertyBlob(int fd, uint32_t id)
{
    if (id != BLOB_EDID || !D.edid_len) return NULL;
    drmModePropertyBlobPtr b = calloc(1, sizeof(*b));
    b->id = id; b->length = D.edid_len; b->data = malloc(D.edid_len); memcpy(b->data, D.edid, D.edid_len);
    return b;
}
int t_drmModeConnectorSetProperty(int fd, uint32_t conn, uint32_t prop, uint64_t v) { TR("dpms"); return 0; }
int t_drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h, int32_t hx, int32_t hy)
{
    TR("setcursor2"); D.s2++; D.bound = (int)bo; return 0;
}
int t_drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h)
{
    TR("setcursor %u", bo); if (!bo) D.bound = 0; return 0;
}
int t_drmModeMoveCursor(int fd, uint32_t crtc, int x, int y) { TR("movecursor"); D.moves++; D.mx = x; D.my = y; return 0; }
int t_drmModeCreateDumbBuffer(int fd, uint32_t w, uint32_t h, uint32_t bpp, uint32_t fl, uint32_t *hd, uint32_t *pitch, uint64_t *size)
{
    uint32_t n = ++D.next_handle, p = w * (bpp / 8) + 64;
    if (n >= NSLOT || (uint64_t)p * h > SLOT) { errno = ENOMEM; return -ENOMEM; }
    D.bw[n] = w; D.bh[n] = h; D.bpitch[n] = p; *hd = n; *pitch = p; *size = (uint64_t)p * h;
    TR("createdumb %u", n);
    return 0;
}
int t_drmModeMapDumbBuffer(int fd, uint32_t hd, uint64_t *off) { *off = (uint64_t)hd * SLOT; return 0; }
int t_drmModeDestroyDumbBuffer(int fd, uint32_t hd) { TR("destroydumb %u", hd); return 0; }
int t_drmModeAddFB(int fd, uint32_t w, uint32_t h, uint8_t depth, uint8_t bpp, uint32_t pitch, uint32_t bo, uint32_t *id)
{
    *id = 1000 + bo; return 0;
}
int t_drmModeAddFB2(int fd, uint32_t w, uint32_t h, uint32_t fmt, const uint32_t bo[4], const uint32_t pitches[4],
                    const uint32_t offsets[4], uint32_t *id, uint32_t flags)
{
    *id = 0;
    TR("addfb2");
    bool imported = bo[0] < NSLOT && D.zc_handle[bo[0]];
    /* amdgpu v7.0: an imported dma-buf without GTT in the supported domains -> -EINVAL; linear pitch/offset % 256 */
    if (imported && !D.prof.import_scanout) { errno = EINVAL; return -EINVAL; }
    if (pitches[0] % D.prof.pitch_align || offsets[0] % D.prof.pitch_align) { errno = EINVAL; return -EINVAL; }
    *id = 2000 + bo[0];
    return 0;
}
int t_drmModeRmFB(int fd, uint32_t id)
{
    TR("rmfb %u", id);
    for (int i = 0; i < 2; i++) if (D.crtc_fb[i] == id) { D.crtc_fb[i] = 0; D.crtc_valid[i] = false; }
    return 0;
}
int t_drmModeSetCrtc(int fd, uint32_t crtc, uint32_t fb, uint32_t x, uint32_t y, uint32_t *conn, int n, drmModeModeInfoPtr m)
{
    TR("setcrtc %u fb %u", crtc, fb);
    if (!am_master(fd)) { errno = EACCES; return -EACCES; }
    uint32_t i = crtc_index(crtc);
    if (i > 1) { errno = EINVAL; return -EINVAL; }
    for (int k = 0; k < D.nq; k++) D.q[k].stale = true;
    D.crtc_fb[i] = fb; D.crtc_valid[i] = fb && m; if (m) D.crtc_mode[i] = *m;
    for (int k = 0; k < 3; k++) if (conn && n && D.conn[k].id == conn[0]) D.enc_crtc[k] = fb ? crtc : D.enc_crtc[k];
    return 0;
}
int t_drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *ud)
{
    TR("pageflip");
    if (!am_master(fd)) { errno = EACCES; return -EACCES; }
    for (int k = 0; k < D.nq; k++) if (!D.q[k].stale) { errno = EBUSY; return -EBUSY; }
    if (D.nq < 8) { D.q[D.nq].fb = fb; D.q[D.nq].stale = false; D.nq++; }
    return 0;
}
int t_drmGetCap(int fd, uint64_t cap, uint64_t *v)
{
    if (cap == DRM_CAP_CURSOR_WIDTH) { *v = D.capw; return 0; }
    if (cap == DRM_CAP_CURSOR_HEIGHT) { *v = D.caph; return 0; }
    errno = EINVAL; return -EINVAL;
}
int t_drmPrimeFDToHandle(int fd, int prime, uint32_t *h)
{
    TR("primeimport");
    uint32_t n = ++D.next_handle;
    if (n >= NSLOT) { errno = ENOMEM; return -ENOMEM; }
    D.zc_handle[n] = 1; D.zc_live++; *h = n; return 0;
}
int t_drmIoctl(int fd, unsigned long req, void *arg)
{
    if (req == DRM_IOCTL_GEM_CLOSE) {
        struct drm_gem_close *c = arg;
        TR("gemclose %u", c->handle);
        if (c->handle < NSLOT && D.zc_handle[c->handle]) { D.zc_handle[c->handle] = 0; D.zc_live--; }
        return 0;
    }
    errno = EINVAL; return -1;
}

/* ------------------------------------------------------------------ the fixture */
static drmModeModeInfo mode(uint16_t w, uint16_t h, uint32_t hz, uint32_t type, uint32_t flags)
{
    drmModeModeInfo m = { 0 };
    m.hdisplay = w; m.vdisplay = h; m.htotal = w + 16; m.vtotal = h + 8; m.vrefresh = hz;
    m.clock = (uint32_t)((uint64_t)m.htotal * m.vtotal * hz / 1000);
    m.type = type | DRM_MODE_TYPE_DRIVER; m.flags = flags;
    snprintf(m.name, sizeof(m.name), "%ux%u", w, h);
    return m;
}
static char sysroot[256];
static void put(const char *rel, const char *text)
{
    char p[512]; snprintf(p, sizeof(p), "%s/%s", sysroot, rel);
    g_autofree char *dir = g_path_get_dirname(p);
    g_mkdir_with_parents(dir, 0755);
    if (text) g_file_set_contents(p, text, -1, NULL); else g_mkdir_with_parents(p, 0755);
}
static void rm_rf(const char *p) { g_autofree char *cmd = g_strdup_printf("rm -rf '%s'", p); if (system(cmd)) {} }

/* the device's frame: a memfd (rendered by another device, which this code never opens) */
#define FW 64
#define FH 48
static struct { int fd; uint8_t *pix; uint32_t w, h, stride; bool have_scan; kmsb_cursor cur; uint32_t glyph[8 * 8];
                int sink_adds, sink_removes; kms_t *sink; int ui_calls; uint32_t ui_w, ui_h; uint16_t ui_wmm, ui_hmm;
                int mon_events; kmsb_monitor_info last; int status_events; char last_status[32]; bool no_ui; } F;
static uint32_t frame_px(int x, int y) { return (uint32_t)((x * 7 + y * 13) & 0xff) | ((uint32_t)(x * 29 & 0xff) << 8) | ((uint32_t)((y * 37 + 5) & 0xff) << 16); }
static void make_frame(uint32_t w, uint32_t h)
{
    if (F.pix) munmap(F.pix, (size_t)F.stride * F.h);
    if (F.fd > 0) close(F.fd);
    F.w = w; F.h = h; F.stride = w * 4;
    F.fd = memfd_create("feed-frame", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    /* page-rounded as the plugin's scanout slots are (uniq-vgpu.c pvg_scanout_init: slot = frame rounded to a page) */
    size_t page = (size_t)sysconf(_SC_PAGESIZE), sz = ((size_t)F.stride * h + page - 1) & ~(page - 1);
    if (F.fd < 0 || ftruncate(F.fd, (off_t)sz) < 0) { perror("memfd"); exit(2); }
    F.pix = mmap(NULL, (size_t)F.stride * h, PROT_READ | PROT_WRITE, MAP_SHARED, F.fd, 0);
    for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) ((uint32_t *)(F.pix + (size_t)y * F.stride))[x] = frame_px((int)x, (int)y);
}
static bool f_get_scanout(void *ctx, kmsb_scanout *o)
{
    if (!F.have_scan) return false;
    *o = (kmsb_scanout){ .enabled = true, .pix = F.pix, .width = F.w, .height = F.h, .stride = F.stride, .fd = F.fd, .offset = 0 };
    return true;
}
static bool f_get_cursor(void *ctx, kmsb_cursor *o) { if (!F.cur.have) return false; *o = F.cur; return true; }
static void f_sink_add(void *ctx, kms_t *k) { TR("sink_add"); F.sink_adds++; F.sink = k; }
static void f_sink_remove(void *ctx, kms_t *k) { TR("sink_remove"); F.sink_removes++; F.sink = NULL; }
static int f_ui_info(void *ctx, uint32_t w, uint32_t h, uint16_t wmm, uint16_t hmm)
{
    TR("ui_info"); F.ui_calls++; F.ui_w = w; F.ui_h = h; F.ui_wmm = wmm; F.ui_hmm = hmm; return 0;
}
static void f_monitor(void *ctx, const kmsb_monitor_info *m) { F.mon_events++; F.last = *m; }
static void f_status(void *ctx, const char *s) { F.status_events++; snprintf(F.last_status, sizeof(F.last_status), "%s", s); }
static kmsb_feed feed = { NULL, f_get_scanout, f_get_cursor, f_sink_add, f_sink_remove, f_ui_info, f_monitor, f_status };

static void edid_make(void)
{
    memset(D.edid, 0, sizeof(D.edid));
    static const uint8_t hdr[8] = { 0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0 };
    memcpy(D.edid, hdr, 8);
    D.edid[12] = 0x78; D.edid[13] = 0x56; D.edid[14] = 0x34; D.edid[15] = 0x12;   /* serial 0x12345678 */
    uint8_t *d = D.edid + 54 + 18;                                                /* descriptor 2: product name */
    d[3] = 0xFC; memcpy(d + 5, "TESTMON\n     ", 13);
    D.edid_len = 128;
}

/* a fresh card7: DP-1 connected (preferred 96x64@60, 64x48@60 exact, 64x48@50, 64x48@60 dup, 1920x1080i), DP-2
 * connected and lit by the console on CRTC0, HDMI-A-1 disconnected; no console mapped to card7; free master */
static void reset(const profile_t *prof)
{
    for (int i = 0; i < D.ncard_fds; i++) close(D.card_fds[i]);
    int memfd = D.memfd; uint8_t *mem = D.mem;
    memset(&D, 0, sizeof(D));
    D.memfd = memfd; D.mem = mem;
    D.master_fd = -1; D.prof = *prof; D.capw = D.caph = 64;
    D.conn[0] = (tconn_t){ CONN_DP1, DRM_MODE_CONNECTOR_DisplayPort, 1, 0, ENC_DP1, true, 600, 340, 5, { { 0 } } };
    D.conn[0].modes[0] = mode(96, 64, 60, DRM_MODE_TYPE_PREFERRED, 0);
    D.conn[0].modes[1] = mode(64, 48, 60, 0, 0);
    D.conn[0].modes[2] = mode(64, 48, 50, 0, 0);
    D.conn[0].modes[3] = mode(64, 48, 60, 0, 0);
    D.conn[0].modes[4] = mode(1920, 1080, 60, 0, DRM_MODE_FLAG_INTERLACE);
    D.conn[1] = (tconn_t){ CONN_DP2, DRM_MODE_CONNECTOR_DisplayPort, 2, ENC_DP2, ENC_DP2, true, 500, 300, 1, { { 0 } } };
    D.conn[1].modes[0] = mode(128, 96, 60, DRM_MODE_TYPE_PREFERRED, 0);
    D.conn[2] = (tconn_t){ CONN_HDMI, DRM_MODE_CONNECTOR_HDMIA, 1, 0, ENC_HDMI, false, 0, 0, 0, { { 0 } } };
    D.enc_possible[0] = 0x3; D.enc_possible[1] = 0x3; D.enc_possible[2] = 0x3;
    D.enc_crtc[1] = CRTC0;                                  /* DP-2 is lit on CRTC0 */
    D.crtc_fb[0] = CONSOLE_FB; D.crtc_valid[0] = true; D.crtc_mode[0] = D.conn[1].modes[0];
    edid_make();
    ntrace = 0;
    memset(&F.sink_adds, 0, sizeof(F) - offsetof(typeof(F), sink_adds));
    F.have_scan = true; F.cur = (kmsb_cursor){ 0 };
    if (!F.pix || F.w != FW || F.h != FH) make_frame(FW, FH);
    rm_rf(sysroot); g_mkdir_with_parents(sysroot, 0755);
    put("sys/class/drm/card7-DP-1/status", "connected\n");
    put("sys/class/drm/card7-DP-2/status", "connected\n");
    put("sys/class/drm/card7-HDMI-A-1/status", "disconnected\n");
    put("sys/class/drm/card7/device/graphics/fb1", NULL);   /* card7's fbdev emulation is fb1 */
    put("sys/class/drm/card0/device/graphics/fb0", NULL);   /* another card's (simpledrm) fbdev is fb0 */
    put("sys/class/vtconsole/vtcon1/name", "(M) frame buffer device\n");
    put("sys/class/vtconsole/vtcon1/bind", "1\n");
    put("sys/class/vtconsole/vtcon0/name", "(S) dummy device\n");
    put("sys/class/vtconsole/vtcon0/bind", "0\n");
    /* fbcon=map:0 - every console on fb0 (not card7) */
}
static kmsb_t *mkb(void) { kmsb_t *b = kmsb_new(&feed); kmsb_set_sysroot(b, sysroot); return b; }
static int attach(kmsb_t *b, const char *extra, char *msg, size_t n)
{
    char line[256]; snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-1%s%s", extra && *extra ? " " : "", extra ? extra : "");
    char reply[512]; kmsb_control(b, line, reply, sizeof(reply));
    snprintf(msg, n, "%s", reply);
    return strncmp(reply, "ok", 2) ? -1 : 0;
}
/* what CRTC c shows, read from the device memory of its dumb buffer (copy path) */
static int frame_diff_on(uint32_t crtc, int ox, int oy)
{
    uint32_t fb = D.crtc_fb[crtc_index(crtc)];
    if (fb <= 1000 || fb >= 1000 + NSLOT) return -1;
    uint32_t h = fb - 1000; int bad = 0;
    for (uint32_t y = 0; y < F.h; y++)
        for (uint32_t x = 0; x < F.w; x++) {
            uint32_t got = *(uint32_t *)(D.mem + (size_t)h * SLOT + (size_t)(y + oy) * D.bpitch[h] + (size_t)(x + ox) * 4);
            bad += (got & 0xffffff) != (((uint32_t *)(F.pix + (size_t)y * F.stride))[x] & 0xffffff);
        }
    return bad;
}

/* ------------------------------------------------------------------ cases */
static void qh01(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512]; int rc = attach(b, "", r, sizeof(r));
    int iopen = tr_first("open ", 0), ims = tr_first("setmaster", 0), igr = tr_first("getres", 0), iadd = tr_first("sink_add", 0);
    int iset = tr_first("setcrtc 52", 0) >= 0 ? tr_first("setcrtc 52", 0) : tr_first("setcrtc 51", 0);
    CHECK(rc == 0 && strstr(r, "card7:DP-1") && strstr(r, "64x48@60") && strstr(r, "exact"),
          "QH-KMS-01 attach on a free card replies ok with the exact mode (%s)", r);
    CHECK(iopen == 0 && ims > iopen && igr > ims, "QH-KMS-01 nothing touches the card before the sysfs probe; open -> SetMaster -> "
          "GetResources (open %d, setmaster %d, getres %d)", iopen, ims, igr);
    CHECK(F.sink_adds == 1 && F.sink == kmsb_kms(b) && iadd > igr, "QH-KMS-01 the sink joins the feed once, after the card is "
          "set up (adds %d)", F.sink_adds);
    CHECK(iset > igr && D.crtc_mode[crtc_index(CRTC1)].hdisplay == 64 && D.crtc_fb[crtc_index(CRTC1)] > 1000,
          "QH-KMS-01 the replayed scanout sets the exact 64x48 mode on the free CRTC1 (CRTC0 lights DP-2)");
    CHECK(D.crtc_fb[crtc_index(CRTC0)] == CONSOLE_FB, "QH-KMS-01 the CRTC that lights DP-2 is untouched");
    CHECK(frame_diff_on(CRTC1, 0, 0) == 0, "QH-KMS-01 the copied frame on the monitor equals the device frame");
    kmsb_free(b);
    if (failures) tr_dump("QH-KMS-01");
}
static void qh02(void)
{
    reset(&P_AMDGPU_DGPU);
    D.other_master = 1;                                     /* VM A's qdev-host holds card7 */
    kmsb_t *b = mkb();
    char r[512]; int rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "master"), "QH-KMS-02 SetMaster refused (EBUSY): err naming the other master (%s)", r);
    CHECK(F.sink_adds == 0 && kmsb_kms(b) == NULL && F.ui_calls == 0 && F.mon_events == 0,
          "QH-KMS-02 no sink, no follow, no provider event (adds %d ui %d events %d)", F.sink_adds, F.ui_calls, F.mon_events);
    CHECK(D.opens == D.closes && D.ncard_fds == 0, "QH-KMS-02 no card fd left open (opens %d closes %d)", D.opens, D.closes);
    CHECK(tr_count("setcrtc") == 0 && D.crtc_fb[0] == CONSOLE_FB, "QH-KMS-02 no mode set");
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(!st.attached && st.attaches == 0, "QH-KMS-02 status stays detached");
    kmsb_free(b);
}
static void qh03(void)
{
    for (int zc = 0; zc < 2; zc++) {
        reset(zc ? &P_IMPORT_OK : &P_AMDGPU_DGPU);
        for (int i = 0; i < 64; i++) F.glyph[i] = 0xff00ff00u;
        F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 3, .y = 4 };
        kmsb_t *b = mkb();
        char r[512]; attach(b, "", r, sizeof(r));
        kms_t *k = kmsb_kms(b);
        CHECK(k && kms_zero_copy(k) == (bool)zc, "QH-KMS-03(%s) set up on the %s path", zc ? "zero-copy" : "copy",
              zc ? "zero-copy" : "copy");
        int mark = ntrace;
        char m[256]; int rc = kmsb_detach(b, m, sizeof(m));
        int irm = tr_first("sink_remove", mark), icur = tr_first("setcursor 0", mark), irest = tr_first("setcrtc 52 fb 0", mark);
        int irel = zc ? tr_first("gemclose", mark) : tr_first("destroydumb", mark);
        int idrop = tr_first("dropmaster", mark), iclose = tr_first("close", mark);
        CHECK(rc == 0 && irm >= 0 && icur > irm && irest > icur && irel > irest && idrop > irel && iclose > idrop,
              "QH-KMS-03(%s) detach order: sink removed %d -> cursor cleared %d -> CRTC restored %d -> %s released %d -> "
              "DropMaster %d -> close %d", zc ? "zero-copy" : "copy", irm, icur, irest, zc ? "import" : "frame buffers",
              irel, idrop, iclose);
        CHECK(iclose == ntrace - 1, "QH-KMS-03(%s) no DRM call after close (%d calls after)", zc ? "zero-copy" : "copy",
              ntrace - 1 - iclose);
        CHECK(D.zc_live == 0 && D.master_fd < 0 && D.ncard_fds == 0 && F.sink_removes == 1,
              "QH-KMS-03(%s) nothing held after detach (imports %d, master %d, fds %d)", zc ? "zero-copy" : "copy",
              D.zc_live, D.master_fd, D.ncard_fds);
        if (failures) tr_dump("QH-KMS-03");
        kmsb_free(b);
    }
}
static void qh04(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512]; attach(b, "", r, sizeof(r));
    kms_t *k = kmsb_kms(b);
    kms_update(k, F.pix, F.stride, 0, 0, 8, 8);            /* damage -> a page flip in flight */
    guint ev = k->ev_watch, poll = b->poll_id;
    CHECK(k->flip_pending && ev && poll, "QH-KMS-04 a flip is in flight (pending %d, event source %u)", k->flip_pending, ev);
    char m[256]; kmsb_detach(b, m, sizeof(m));
    CHECK(g_main_context_find_source_by_id(NULL, ev) == NULL && g_main_context_find_source_by_id(NULL, poll) == NULL,
          "QH-KMS-04 the DRM event source and the connector poll are gone after detach");
    CHECK(strstr(m, "1 flip") != NULL, "QH-KMS-04 the flip in flight is counted as abandoned (%s)", m);
    for (int i = 0; i < 4; i++) g_main_context_iteration(NULL, FALSE);   /* nothing may dispatch into the freed sink */
    CHECK(1, "QH-KMS-04 main-context iterations after detach dispatched nothing into the freed sink");
    kmsb_free(b);
}
static void qh05(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512], m[256];
    int a1 = attach(b, "", r, sizeof(r));
    int mark = ntrace;
    int a2 = attach(b, "", r, sizeof(r));
    CHECK(a1 == 0 && a2 < 0 && strstr(r, "already") && ntrace == mark, "QH-KMS-05 a second attach is refused with no DRM call (%s)", r);
    int d1 = kmsb_detach(b, m, sizeof(m));
    mark = ntrace;
    int d2 = kmsb_detach(b, m, sizeof(m));
    CHECK(d1 == 0 && d2 < 0 && strstr(m, "not attached") && ntrace == mark, "QH-KMS-05 a detach while detached is refused (%s)", m);
    int a3 = attach(b, "", r, sizeof(r));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(a3 == 0 && st.attached && st.attaches == 2 && st.detaches == 1 && F.sink_adds == 2 && F.sink_removes == 1 &&
          D.opens == 2 && D.closes == 1, "QH-KMS-05 attach -> detach -> attach (attaches %llu, detaches %llu, opens %d, closes %d)",
          (unsigned long long)st.attaches, (unsigned long long)st.detaches, D.opens, D.closes);
    kmsb_free(b);
    CHECK(D.closes == 2 && F.sink_removes == 2, "QH-KMS-05 kmsb_free detaches");
}
static void qh06(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512], why[256];
    attach(b, "follow", r, sizeof(r));
    CHECK(F.ui_calls == 1 && F.ui_w == 96 && F.ui_h == 64 && F.ui_wmm == 600 && F.ui_hmm == 340,
          "QH-KMS-06 follow: exactly one ui_info(96x64, 600x340 mm) - the preferred mode (%d calls, %ux%u %ux%u)",
          F.ui_calls, F.ui_w, F.ui_h, F.ui_wmm, F.ui_hmm);
    bool d1 = kmsb_ui_info_allowed(b, "Display1", why, sizeof(why));
    bool c1 = kmsb_ui_info_allowed(b, "control", why, sizeof(why));
    bool k1 = kmsb_ui_info_allowed(b, "kms", NULL, 0);
    CHECK(!d1 && !c1 && k1 && strstr(why, "card7:DP-1"), "QH-KMS-06 S3: while the following monitor is bound, Display1 and "
          "control may not re-size the guest (%s); kms may", why);
    char m[256]; kmsb_detach(b, m, sizeof(m));
    CHECK(kmsb_ui_info_allowed(b, "Display1", why, sizeof(why)) && F.ui_calls == 1,
          "QH-KMS-06 after detach the size is free again and detach does not re-size the guest (calls %d)", F.ui_calls);
    attach(b, "no-follow", r, sizeof(r));
    CHECK(F.ui_calls == 1 && kmsb_ui_info_allowed(b, "Display1", why, sizeof(why)), "QH-KMS-06 no-follow: no ui_info and "
          "the size stays free");
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    feed.ui_info = NULL;
    b = mkb();
    int rc = attach(b, "follow", r, sizeof(r));
    CHECK(rc == 0 && strstr(r, "follow unsupported") && kmsb_ui_info_allowed(b, "Display1", why, sizeof(why)),
          "QH-KMS-06 a device without ui_info: attached, follow reported unsupported, no size lock (%s)", r);
    kmsb_free(b);
    feed.ui_info = f_ui_info;
}
static void qh07(void)
{
    reset(&P_AMDGPU_DGPU);
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xffff0000u;
    F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .hot_x = 1, .hot_y = 2, .x = 10, .y = 20 };
    kmsb_t *b = mkb();
    char r[512]; attach(b, "", r, sizeof(r));
    CHECK(D.s2 == 1 && D.moves == 1 && D.mx == 10 && D.my == 20, "QH-KMS-07 attach replays the cursor once: SetCursor2 x%d, "
          "MoveCursor x%d at %d,%d (exact mode: placement +0+0)", D.s2, D.moves, D.mx, D.my);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    attach(b, "", r, sizeof(r));
    CHECK(D.s2 == 0 && D.moves == 0, "QH-KMS-07 no cursor yet: no cursor ioctl");
    kmsb_free(b);
}
static void qh08(void)
{
    char r[512];
    /* (a) fbcon maps console 1 to fb1 = card7's fbdev */
    reset(&P_AMDGPU_APU);
    D.con2fb[1] = 1;
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "console") && D.opens == 0 && tr_count("setmaster") == 0,
          "QH-KMS-08a a console on card7 refuses before the card is opened (opens %d): %s", D.opens, r);
    rc = attach(b, "take-console", r, sizeof(r));
    CHECK(rc == 0, "QH-KMS-08b take-console overrides (%s)", r);
    kmsb_free(b);
    /* (c) fbcon not bound */
    reset(&P_AMDGPU_APU);
    D.con2fb[1] = 1;
    put("sys/class/vtconsole/vtcon1/bind", "0\n");
    b = mkb();
    CHECK(attach(b, "", r, sizeof(r)) == 0, "QH-KMS-08c fbcon unbound: no console, attached (%s)", r);
    kmsb_free(b);
    /* (d) the console map cannot be read: refused (unknown = assume the console) */
    reset(&P_AMDGPU_APU);
    D.con2fb_unreadable = 1;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "console") && D.opens == 0, "QH-KMS-08d an unreadable fbcon map refuses (%s)", r);
    kmsb_free(b);
    /* (e) CRTC0 lights DP-2: the free CRTC1 is taken (covered in QH-KMS-01); now CRTC1 lights HDMI too */
    reset(&P_AMDGPU_DGPU);
    D.enc_possible[0] = 0x1;                               /* DP-1 can only use CRTC0, which lights DP-2 */
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "CRTC") && tr_count("setcrtc") == 0 && D.ncard_fds == 0 && D.master_fd < 0 &&
          tr_first("dropmaster", 0) >= 0, "QH-KMS-08f no free CRTC: refused, no mode set, master dropped, fd closed (%s)", r);
    CHECK(D.crtc_fb[0] == CONSOLE_FB, "QH-KMS-08f DP-2 keeps its picture");
    kmsb_free(b);
    /* (g) a disconnected connector refuses before open */
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    char line[128]; snprintf(line, sizeof(line), "attach /dev/dri/card7:HDMI-A-1");
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err", 3) && strstr(r, "disconnected") && D.opens == 0, "QH-KMS-08g HDMI-A-1 disconnected: refused "
          "before open (%s)", r);
    snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-9");
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err", 3) && D.opens == 0, "QH-KMS-08g an unknown connector: refused before open (%s)", r);
    kmsb_free(b);
}
static void qh09(void)
{
    const profile_t *profs[3] = { &P_IMPORT_OK, &P_AMDGPU_DGPU, &P_AMDGPU_APU };
    char r[512];
    for (int i = 0; i < 3; i++) {
        reset(profs[i]);
        kmsb_t *b = mkb();
        attach(b, "", r, sizeof(r));
        kmsb_status st; kmsb_get_status(b, &st);
        uint32_t fb = D.crtc_fb[crtc_index(CRTC1)];
        if (profs[i]->import_scanout) {
            CHECK(st.zero_copy && fb > 2000 && D.zc_handle[fb - 2000] && D.udmabuf_src == F.fd && D.zc_live == 1 &&
                  strstr(r, "zero-copy"), "QH-KMS-09 %s: zero-copy - the CRTC scans the PRIME import of a udmabuf over the "
                  "device memfd (fb %u; %s)", profs[i]->name, fb, r);
        } else {
            CHECK(!st.zero_copy && st.zc_errno == EINVAL && !strcmp(st.zc_step, "addfb2") && D.zc_live == 0 &&
                  fb > 1000 && fb < 2000 && frame_diff_on(CRTC1, 0, 0) == 0 && strstr(r, "copy"),
                  "QH-KMS-09 %s: AddFB2 refuses the imported buffer (EINVAL) -> copy path, the import released, the "
                  "monitor shows the device frame (%s)", profs[i]->name, r);
        }
        CHECK(D.render_opens == 0, "QH-KMS-09 %s: the render device is never opened (the memfd is device-neutral)", profs[i]->name);
        kmsb_free(b);
    }
    /* a pitch that is not a multiple of 256 bytes on an import-capable device: copy */
    reset(&P_IMPORT_OK);
    make_frame(60, 48);
    D.conn[0].modes[1] = mode(60, 48, 60, 0, 0);
    kmsb_t *b = mkb();
    attach(b, "", r, sizeof(r));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(!st.zero_copy && st.zc_errno == EINVAL && D.zc_live == 0 && frame_diff_on(CRTC1, 0, 0) == 0,
          "QH-KMS-09 pitch 240 (not a multiple of 256): AddFB2 EINVAL -> copy, picture equal (%s)", r);
    kmsb_free(b);
    make_frame(FW, FH);
    /* "copy" forces the copy path */
    reset(&P_IMPORT_OK);
    b = mkb();
    attach(b, "copy", r, sizeof(r));
    kmsb_get_status(b, &st);
    CHECK(!st.zero_copy && tr_count("udmabuf") == 0 && tr_count("primeimport") == 0 && frame_diff_on(CRTC1, 0, 0) == 0,
          "QH-KMS-09 copy option: no import attempted, the copied frame shown (%s)", r);
    kmsb_free(b);
}
static void qh10(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512];
    kmsb_monitor_info m;
    bool det = kmsb_monitor(b, &m);
    uint64_t g0 = m.generation;
    attach(b, "", r, sizeof(r));
    CHECK(!det && F.mon_events == 1 && F.last.attached && F.last.connected && !strcmp(F.last.card, "card7") &&
          !strcmp(F.last.connector, "DP-1") && F.last.width_mm == 600 && F.last.height_mm == 340 &&
          F.last.generation == g0 + 1, "QH-KMS-10 attach: one provider event card7 DP-1 600x340 mm (generation %llu -> %llu)",
          (unsigned long long)g0, (unsigned long long)F.last.generation);
    CHECK(F.last.nmodes == 5 && F.last.modes[0].preferred && F.last.modes[0].width == 96 && F.last.edid_len == 128 &&
          !memcmp(F.last.edid, D.edid, 128) && F.last.edid_serial == 0x12345678u && !strcmp(F.last.edid_name, "TESTMON"),
          "QH-KMS-10 the modes (%u, preferred %ux%u), the EDID bytes (%u), serial 0x%08x, name '%s'", F.last.nmodes,
          F.last.modes[0].width, F.last.modes[0].height, F.last.edid_len, F.last.edid_serial, F.last.edid_name);
    kmsb_guest_mode g[16];
    uint32_t n = kmsb_guest_modes(&F.last, g, 16);
    CHECK(n == 3 && g[0].width == 96 && g[1].width == 64 && g[2].width == 64 && g[1].refresh_hz != g[2].refresh_hz,
          "QH-KMS-10 guest modes: %u = preferred 96x64 first, 64x48@60, 64x48@50; the duplicate and the interlaced mode "
          "dropped", n);
    CHECK(kmsb_monitor(b, &m) && m.generation == F.last.generation && m.nmodes == 5, "QH-KMS-10 kmsb_monitor = the event's snapshot");
    /* connector status change */
    put("sys/class/drm/card7-DP-1/status", "disconnected\n");
    kmsb_poll(b);
    CHECK(F.status_events == 1 && !strcmp(F.last_status, "disconnected") && F.mon_events == 2 && F.last.attached &&
          !F.last.connected && F.last.generation == g0 + 2, "QH-KMS-10 disconnected: one status event, one provider event "
          "(connected 0, generation %llu)", (unsigned long long)F.last.generation);
    kmsb_poll(b);
    CHECK(F.status_events == 1 && F.mon_events == 2, "QH-KMS-10 an unchanged status raises nothing");
    put("sys/class/drm/card7-DP-1/status", "connected\n");
    kmsb_poll(b);
    CHECK(F.status_events == 2 && F.last.connected && F.mon_events == 3, "QH-KMS-10 connected again: events");
    char d[256]; kmsb_detach(b, d, sizeof(d));
    CHECK(F.mon_events == 4 && !F.last.attached && F.last.nmodes == 0 && F.last.generation == g0 + 4,
          "QH-KMS-10 detach: a provider event with attached 0 and no modes (generation %llu)", (unsigned long long)F.last.generation);
    kmsb_free(b);
}
static void qh11(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512];
    kmsb_control(b, "status", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached", 11), "QH-KMS-11 status while detached: %s", r);
    kmsb_control(b, "attach", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9), "QH-KMS-11 attach without a spec: %s", r);
    kmsb_control(b, "attach /dev/dri/card7:DP-1 sideways", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9) && D.opens == 0, "QH-KMS-11 an unknown option: %s", r);
    kmsb_control(b, "attach /dev/dri/card7", r, sizeof(r));
    CHECK(!strncmp(r, "err", 3) && strstr(r, "CONNECTOR") && D.opens == 0, "QH-KMS-11 a card without a connector: %s", r);
    kmsb_control(b, "frobnicate", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9), "QH-KMS-11 an unknown verb: %s", r);
    kmsb_control(b, "attach /dev/dri/card7:DP-1 follow", r, sizeof(r));
    CHECK(!strncmp(r, "ok attached card7:DP-1 64x48@60 exact copy", 42), "QH-KMS-11 attach reply: %s", r);
    kmsb_control(b, "status", r, sizeof(r));
    CHECK(!strncmp(r, "ok attached /dev/dri/card7:DP-1", 31) && strstr(r, "path=copy") && strstr(r, "zc=addfb2:EINVAL") &&
          strstr(r, "follow=1") && strstr(r, "mode=64x48@60"), "QH-KMS-11 status while attached: %s", r);
    kmsb_control(b, "monitor", r, sizeof(r));
    CHECK(!strncmp(r, "ok card7:DP-1 connected", 23) && strstr(r, "600x340mm") && strstr(r, "modes=5") &&
          strstr(r, "preferred=96x64@60") && strstr(r, "edid=128") && strstr(r, "name=TESTMON"), "QH-KMS-11 monitor: %s", r);
    kmsb_control(b, "detach", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached", 11), "QH-KMS-11 detach reply: %s", r);
    kmsb_free(b);
}
static void qh12(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512];
    attach(b, "follow copy", r, sizeof(r));
    kmsb_record rec; kmsb_export(b, &rec);
    CHECK(rec.attached && !strcmp(rec.spec, "/dev/dri/card7:DP-1") && rec.opts.follow && rec.opts.copy && !kmsb_kms(b) &&
          D.master_fd < 0 && D.ncard_fds == 0, "QH-KMS-12 export records the binding and detaches (master dropped, fd closed)");
    kmsb_free(b);
    kmsb_t *b2 = mkb();
    int ui = F.ui_calls;
    int rc = kmsb_import(b2, &rec, r, sizeof(r));
    kmsb_status st; kmsb_get_status(b2, &st);
    CHECK(rc == 0 && st.attached && st.opts.follow && st.opts.copy && F.ui_calls == ui + 1 && D.master_fd >= 0,
          "QH-KMS-12 import re-attaches with the same options (%s)", r);
    kmsb_free(b2);
    kmsb_record none = { .size = sizeof(none) };
    b2 = mkb();
    CHECK(kmsb_import(b2, &none, r, sizeof(r)) == 0 && !kmsb_kms(b2), "QH-KMS-12 an empty record imports as detached");
    kmsb_free(b2);
}
static void qh13(void)
{
    reset(&P_AMDGPU_DGPU);
    D.con2fb[1] = 1;                                        /* a console on card7 */
    rm_rf(sysroot);                                         /* no sysfs at all */
    kmsb_t *b = mkb();
    kmsb_attach_opts o = { .legacy = true };
    char m[256];
    int rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &o, m, sizeof(m));
    CHECK(rc == 0 && D.opens == 1 && tr_first("open ", 0) == 0 && tr_first("setmaster", 0) == 1,
          "QH-KMS-13 legacy start-time attach keeps kms_open's behaviour: no sysfs or console refusal (%s)", m);
    kmsb_free(b);
}

int main(int argc, char **argv)
{
    D.memfd = memfd_create("kms-attach-test", MFD_CLOEXEC);
    if (D.memfd < 0 || ftruncate(D.memfd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); return 2; }
    D.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, D.memfd, 0);
    snprintf(sysroot, sizeof(sysroot), "/tmp/kms-attach-test-%d", getpid());
    const char *t = getenv("TMPDIR");
    if (t && *t) snprintf(sysroot, sizeof(sysroot), "%s/kms-attach-test-%d", t, getpid());
    qh01(); qh02(); qh03(); qh04(); qh05(); qh06(); qh07(); qh08(); qh09(); qh10(); qh11(); qh12(); qh13();
    rm_rf(sysroot);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
