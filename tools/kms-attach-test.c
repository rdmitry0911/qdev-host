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
 * r3 (ruling 20261203T115254Z, the complete list):
 *   QH-KMS-01b-d a replayed scanout that cannot be set up (dumb buffer, SetCrtc refused) undoes the attach and refuses
 *             it (no ownership, no event, master dropped, fd closed); no picture yet stays "ok ... no-scanout"
 *   QH-KMS-03b-c a refused CRTC restore or cursor clear makes detach "detached-degraded" (released, named, return 1)
 *   QH-KMS-06e-h follow owns the size only after the device accepted (refused -> size free, unchanged -> owner); the
 *             request carries the mode's refresh (a progressive non-60 Hz mode as is); an interlaced preferred mode is
 *             never requested
 *   QH-KMS-08h-l console state that cannot be read (no vtconsole list, an unreadable vtcon entry, no device directory)
 *             refuses before open; no graphics directory under a readable device directory is no fbdev
 *   QH-KMS-10b a connector re-read that fails publishes nothing (generation, status, snapshot unchanged) and is retried
 *   QH-KMS-11b-f too many arguments, conflicting options, gen=N pins, a bounded reply, a canonical spec for a card-only
 *             start-time attach
 *   QH-KMS-12b-d a record of another size, an unterminated spec, a detached record naming an output: refused untouched
 *   QH-KMS-14 the card is the device: its name from sysfs for the path's device number; a render node refused; an
 *             opened file that is not the probed device closed again; --kms-policy grammar; a strict cold replay
 *             refuses as a runtime attach does, take-console from the saved policy; follow retried after setup
 *   QH-KMS-15 the CRTC inventory: an unreadable connector or encoder refuses; occupancy past 32 connectors; a clone
 *             route restored exactly (both connectors back on their CRTC, its fb and mode); DPMS restored; own CRTC
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/udmabuf.h>


#include <glib.h>

void *t_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off);
int t_open(const char *path, int flags, ...);
int t_close(int fd);
int t_ioctl(int fd, unsigned long req, ...);
int t_stat(const char *path, struct stat *st);
int t_fstat(int fd, struct stat *st);
#define stat(p, s) t_stat(p, s)
#define fstat(f, s) t_fstat(f, s)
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
/* A failed enabled mapping has no pixels. Suppress that invalid call only in the RED fixture so the binding's
 * response and cleanup can be observed without dereferencing NULL. All qualified scanouts reach the real sink. */
static int null_scanout_calls;
static void t_binding_scanout(kms_t *k, const uint8_t *pix, uint32_t w, uint32_t h, uint32_t stride, bool enabled,
                              int fd, uint32_t offset)
{
    if (enabled && !pix) { null_scanout_calls++; return; }
    kms_scanout(k, pix, w, h, stride, enabled, fd, offset);
}
enum { ENUM_NONE, ENUM_GRAPHICS, ENUM_VTCONSOLE };
static struct { DIR *dir; int target, fail_after, seen, failures, reads; bool poison_success; } enum_probe;
static DIR *t_opendir(const char *path);
static struct dirent *t_readdir(DIR *dir);
static int t_closedir(DIR *dir);
#define opendir t_opendir
#define readdir t_readdir
#define closedir t_closedir
#define kms_scanout t_binding_scanout
#include "kms-bind.c"
#undef kms_scanout
#undef opendir
#undef readdir
#undef closedir
#undef mmap
#undef open
#undef close
#undef ioctl
#undef stat
#undef fstat
#include <sys/sysmacros.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) { printf("PASS "); } else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* Scoped directory boundary: other directories retain the real libc behavior. */
static DIR *t_opendir(const char *path)
{
    DIR *d = opendir(path);
    if (d && ((enum_probe.target == ENUM_GRAPHICS && strstr(path, "/device/graphics")) ||
              (enum_probe.target == ENUM_VTCONSOLE && strstr(path, "/sys/class/vtconsole")))) enum_probe.dir = d;
    return d;
}
static struct dirent *t_readdir(DIR *dir)
{
    if (dir == enum_probe.dir && enum_probe.fail_after >= 0 && enum_probe.seen >= enum_probe.fail_after) {
        enum_probe.failures++; errno = EIO; return NULL;
    }
    struct dirent *e = readdir(dir);
    if (dir == enum_probe.dir && e) {
        enum_probe.reads++;
        if ((enum_probe.target == ENUM_GRAPHICS && !strncmp(e->d_name, "fb", 2)) ||
            (enum_probe.target == ENUM_VTCONSOLE && !strncmp(e->d_name, "vtcon", 5))) enum_probe.seen++;
        if (enum_probe.poison_success) errno = EACCES;
    }
    return e;
}
static int t_closedir(DIR *dir)
{
    if (dir == enum_probe.dir) enum_probe.dir = NULL;
    return closedir(dir);
}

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
enum { PROP_EDID = 61, PROP_DPMS = 62, BLOB_EDID = 71, BLOB_EDID_ALT = 72 };
typedef struct { const char *name; int import_scanout; uint32_t pitch_align; } profile_t;
static const profile_t P_AMDGPU_DGPU = { "amdgpu dGPU (RX 6600, card1)", 0, 256 };
static const profile_t P_AMDGPU_APU = { "amdgpu APU (Raphael iGPU 11:00.0)", 0, 256 };
static const profile_t P_IMPORT_OK = { "an importer that scans out system memory", 1, 256 };

typedef struct { uint32_t id, type, type_id, enc, possible_enc; bool connected; uint16_t mmw, mmh;
                 int nmodes; drmModeModeInfo modes[8]; } tconn_t;
#define MAXC 40                        /* connectors of the card double (3 named + extras for the inventory cases) */
static struct {
    int memfd; uint8_t *mem;            /* dumb-buffer memory */
    int card_fds[8]; int ncard_fds;     /* open card files */
    int opens, closes, render_opens, fb_opens;
    int master_fd;                      /* the file that is master (-1 none) */
    int other_master;                   /* another process holds master */
    tconn_t conn[MAXC]; int nconn;
    uint32_t enc_crtc[MAXC], enc_possible[MAXC];      /* per connector index: its encoder's CRTC and possible mask */
    uint32_t crtc_fb[2]; bool crtc_valid[2]; drmModeModeInfo crtc_mode[2];
    uint32_t crtc_conns[2][MAXC]; int crtc_nconns[2];  /* the connectors each CRTC drives (kernel: set by SetCrtc) */
    uint64_t dpms;                                    /* the connector DPMS property value */
    uint64_t rdev_path, rdev_open;                    /* before and after the pathname changes */
    uint64_t pinned_rdev, active_rdev, forced_open_rdev;
    int path_fd, path_opens, path_closes, wrong_master_opens, fail_proc_open, fail_path_open, fail_path_fstat;
    /* faults: GetConnector/GetEncoder NULL for an id (count: how many times, -1 always); the Nth dumb create; SetCrtc
     * with a frame buffer (a mode set) or without (off/restore); SetCursor(0); DPMS restore; ObjectGetProperties */
    uint32_t fail_conn_id; int fail_conn_n; uint32_t fail_enc_id, unknown_conn_id;
    int fail_dumb_at, dumbs; int fail_setcrtc_on, fail_setcrtc_off, fail_cursor_clear, fail_dpms_set, fail_props;
    int fail_dpms_on, fail_prop_id, fail_blob, dpms_first, unknown_zc_errno;
    bool modeset_updates_dpms; /* scoped atomic-helper model: enabling/disabling the target can change DPMS */
    int cursor_submit_errno, cursor_move_errno, pageflip_errno;
    int fail_restore_console_errno; /* return -1 with this errno during the second CRTC restore */
    uint8_t edid[256], edid_alt[256]; uint32_t edid_len, current_edid_blob;
    bool swap_edid_after_connector, expire_old_edid;
    int invalid_connector_props; /* 1: missing arrays, 2: invalid negative count */
    profile_t prof;
    uint32_t next_handle, bw[NSLOT], bh[NSLOT], bpitch[NSLOT];
    int zc_live; uint8_t zc_handle[NSLOT]; int udmabuf_src;   /* the memfd the last udmabuf was made of */
    int udmabuf_open_errno, udmabuf_ioctl_errno, udmabuf_close_errno, udmabuf_fd;
    struct { uint32_t fb; bool stale; } q[8]; int nq;
    uint64_t capw, caph;
    int s2, moves, mx, my, bound;
    int con2fb[64]; int con2fb_unreadable;
} D;

static uint32_t crtc_index(uint32_t id) { return id == CRTC0 ? 0 : id == CRTC1 ? 1 : 9; }
static uint32_t enc_of(int i) { return i == 0 ? ENC_DP1 : i == 1 ? ENC_DP2 : i == 2 ? ENC_HDMI : 100u + (uint32_t)i; }
static int enc_index(uint32_t id)
{
    if (id == ENC_DP1) return 0;
    if (id == ENC_DP2) return 1;
    if (id == ENC_HDMI) return 2;
    return id >= 103 && id < 100 + MAXC && (int)(id - 100) < D.nconn ? (int)(id - 100) : -1;
}
static int conn_index(uint32_t id) { for (int i = 0; i < D.nconn; i++) if (D.conn[i].id == id) return i; return -1; }
static bool crtc_has(int c, uint32_t conn) { for (int i = 0; i < D.crtc_nconns[c]; i++) if (D.crtc_conns[c][i] == conn) return true; return false; }
/* the kernel's legacy SetCrtc: connectors given to a CRTC leave the CRTC they were on; off clears the CRTC */
static void route(uint32_t crtc, const uint32_t *conns, int n, bool on)
{
    int c = (int)crtc_index(crtc);
    for (int i = 0; i < D.crtc_nconns[c]; i++) { int x = conn_index(D.crtc_conns[c][i]); if (x >= 0) D.enc_crtc[x] = 0; }
    D.crtc_nconns[c] = 0;
    if (!on) return;
    for (int j = 0; j < n; j++) {
        for (int o = 0; o < 2; o++) {
            if (o == c) continue;
            for (int i = 0; i < D.crtc_nconns[o]; i++)
                if (D.crtc_conns[o][i] == conns[j]) { D.crtc_conns[o][i] = D.crtc_conns[o][--D.crtc_nconns[o]]; i--; }
        }
        D.crtc_conns[c][D.crtc_nconns[c]++] = conns[j];
        int x = conn_index(conns[j]); if (x >= 0) D.enc_crtc[x] = crtc;
    }
}
static bool card_fd(int fd) { for (int i = 0; i < D.ncard_fds; i++) if (D.card_fds[i] == fd) return true; return false; }

int t_open(const char *path, int flags, ...)
{
    if ((flags & O_PATH) && !strncmp(path, "/dev/dri/", 9)) {
        uint64_t dev;
        if (D.fail_path_open) { errno = EACCES; return -1; }
        if (!strcmp(path, "/dev/dri/card7")) dev = D.rdev_path;
        else if (!strcmp(path, "/dev/dri/renderD128")) dev = makedev(226, 128);
        else { errno = ENOENT; return -1; }
        D.path_fd = eventfd(0, EFD_CLOEXEC);
        if (D.path_fd >= 0) { D.pinned_rdev = dev; D.path_opens++; }
        return D.path_fd;
    }
    char procfd[64];
    snprintf(procfd, sizeof(procfd), "/proc/self/fd/%d", D.path_fd);
    bool pinned = D.path_fd >= 0 && !strcmp(path, procfd);
    if (pinned && D.fail_proc_open) { errno = ENOENT; return -1; }
    if (pinned || !strncmp(path, "/dev/dri/card", 13)) {
        int fd = eventfd(0, EFD_CLOEXEC);          /* a real fd that never polls readable */
        D.active_rdev = pinned ? (D.forced_open_rdev ? D.forced_open_rdev : D.pinned_rdev) : D.rdev_open;
        D.card_fds[D.ncard_fds++] = fd; D.opens++;
        if (D.master_fd < 0 && !D.other_master) {
            D.master_fd = fd;                      /* the first opener becomes master, before fstat */
            if (D.active_rdev != D.rdev_path) D.wrong_master_opens++;
        }
        TR("open %s", path);
        return fd;
    }
    if (!strncmp(path, "/dev/dri/renderD", 16)) { D.render_opens++; errno = EACCES; return -1; }
    if (!strcmp(path, "/dev/udmabuf")) {
        if (D.udmabuf_open_errno) { errno = D.udmabuf_open_errno; return -1; }
        D.udmabuf_fd = eventfd(0, EFD_CLOEXEC);
        return D.udmabuf_fd;
    }
    if (!strncmp(path, "/dev/fb", 7)) {
        D.fb_opens++;
        if (D.con2fb_unreadable) { errno = EACCES; return -1; }
        return eventfd(0, EFD_CLOEXEC);
    }
    errno = ENOENT; return -1;
}
int t_close(int fd)
{
    if (fd == D.udmabuf_fd) {
        D.udmabuf_fd = -1;
        int rc = close(fd);
        if (D.udmabuf_close_errno) errno = D.udmabuf_close_errno;
        return rc;
    }
    if (fd == D.path_fd) { D.path_fd = -1; D.path_closes++; return close(fd); }
    if (card_fd(fd)) {
        TR("close");
        D.closes++;
        if (D.master_fd == fd) D.master_fd = -1;     /* a closed file drops master */
        for (int i = 0; i < D.ncard_fds; i++) if (D.card_fds[i] == fd) { D.card_fds[i] = D.card_fds[--D.ncard_fds]; break; }
    }
    return close(fd);
}
int t_stat(const char *path, struct stat *st)
{
    if (!strncmp(path, "/dev/dri/", 9)) {
        memset(st, 0, sizeof(*st));
        if (!strcmp(path, "/dev/dri/card7")) { st->st_mode = S_IFCHR | 0660; st->st_rdev = (dev_t)D.rdev_path; return 0; }
        if (!strcmp(path, "/dev/dri/renderD128")) { st->st_mode = S_IFCHR | 0666; st->st_rdev = makedev(226, 128); return 0; }
        errno = ENOENT; return -1;
    }
    return stat(path, st);
}
int t_fstat(int fd, struct stat *st)
{
    if (fd == D.path_fd && D.fail_path_fstat) { errno = EIO; return -1; }
    if (fd == D.path_fd || card_fd(fd)) {
        memset(st, 0, sizeof(*st)); st->st_mode = S_IFCHR | 0660;
        st->st_rdev = (dev_t)(fd == D.path_fd ? D.pinned_rdev : D.active_rdev);
        return 0;
    }
    return fstat(fd, st);
}
int t_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    if (req == UDMABUF_CREATE) {
        if (D.udmabuf_ioctl_errno) { errno = D.udmabuf_ioctl_errno; return -1; }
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
    r->count_connectors = D.nconn; r->connectors = calloc((size_t)D.nconn, sizeof(uint32_t));
    for (int i = 0; i < D.nconn; i++) r->connectors[i] = D.conn[i].id;
    r->count_encoders = D.nconn; r->encoders = calloc((size_t)D.nconn, sizeof(uint32_t));
    for (int i = 0; i < D.nconn; i++) r->encoders[i] = enc_of(i);
    r->count_crtcs = 2; r->crtcs = calloc(2, sizeof(uint32_t)); r->crtcs[0] = CRTC0; r->crtcs[1] = CRTC1;
    return r;
}
drmModeConnectorPtr t_drmModeGetConnector(int fd, uint32_t id)
{
    if (D.fail_conn_id == id && D.fail_conn_n) { if (D.fail_conn_n > 0) D.fail_conn_n--; TR("getconn %u NULL", id); return NULL; }
    for (int i = 0; i < D.nconn; i++) {
        tconn_t *t = &D.conn[i];
        if (t->id != id) continue;
        drmModeConnectorPtr c = calloc(1, sizeof(*c));
        c->connector_id = id; c->connector_type = t->type; c->connector_type_id = t->type_id;
        c->connection = id == D.unknown_conn_id ? DRM_MODE_UNKNOWNCONNECTION :
                        (t->connected ? DRM_MODE_CONNECTED : DRM_MODE_DISCONNECTED);
        c->mmWidth = t->mmw; c->mmHeight = t->mmh; c->encoder_id = D.enc_crtc[i] ? enc_of(i) : t->enc;
        c->count_modes = t->connected ? t->nmodes : 0;
        c->modes = calloc(8, sizeof(drmModeModeInfo));
        memcpy(c->modes, t->modes, sizeof(drmModeModeInfo) * (size_t)c->count_modes);
        c->count_props = D.invalid_connector_props == 2 ? -1 : 2;
        if (!D.invalid_connector_props) {
            c->props = calloc(2, sizeof(uint32_t)); c->prop_values = calloc(2, sizeof(uint64_t));
            const int d = D.dpms_first ? 0 : 1, e = 1 - d;
            c->props[e] = PROP_EDID; c->prop_values[e] = D.edid_len ? D.current_edid_blob : 0;
            c->props[d] = PROP_DPMS; c->prop_values[d] = D.dpms;
        }
        c->count_encoders = 1; c->encoders = calloc(1, sizeof(uint32_t)); c->encoders[0] = t->possible_enc;
        if (id == CONN_DP1 && D.swap_edid_after_connector) {
            D.swap_edid_after_connector = false;
            D.current_edid_blob = BLOB_EDID_ALT;
        }
        return c;
    }
    return NULL;
}
drmModeEncoderPtr t_drmModeGetEncoder(int fd, uint32_t id)
{
    int i = enc_index(id);
    if (i < 0 || id == D.fail_enc_id) return NULL;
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
    if (D.fail_props) { D.fail_props--; errno = EIO; return NULL; }
    drmModeObjectPropertiesPtr p = calloc(1, sizeof(*p));
    p->count_props = 2; p->props = calloc(2, sizeof(uint32_t)); p->prop_values = calloc(2, sizeof(uint64_t));
    const int d = D.dpms_first ? 0 : 1, e = 1 - d;
    p->props[e] = PROP_EDID; p->prop_values[e] = D.edid_len ? D.current_edid_blob : 0;
    p->props[d] = PROP_DPMS; p->prop_values[d] = D.dpms;
    return p;
}
drmModePropertyPtr t_drmModeGetProperty(int fd, uint32_t id)
{
    if (D.fail_prop_id == (int)id) { errno = EACCES; return NULL; }
    drmModePropertyPtr p = calloc(1, sizeof(*p));
    p->prop_id = id;
    if (id == PROP_EDID) { snprintf(p->name, sizeof(p->name), "EDID"); p->flags = DRM_MODE_PROP_BLOB; }
    else { snprintf(p->name, sizeof(p->name), "DPMS"); p->flags = DRM_MODE_PROP_ENUM; }
    return p;
}
drmModePropertyBlobPtr t_drmModeGetPropertyBlob(int fd, uint32_t id)
{
    if (D.fail_blob) { errno = EIO; return NULL; }
    if (id == BLOB_EDID && D.expire_old_edid && D.current_edid_blob == BLOB_EDID_ALT) { errno = ENOENT; return NULL; }
    if ((id != BLOB_EDID && id != BLOB_EDID_ALT) || !D.edid_len) return NULL;
    drmModePropertyBlobPtr b = calloc(1, sizeof(*b));
    b->id = id; b->length = D.edid_len; b->data = malloc(D.edid_len);
    memcpy(b->data, id == BLOB_EDID ? D.edid : D.edid_alt, D.edid_len);
    return b;
}
int t_drmModeConnectorSetProperty(int fd, uint32_t conn, uint32_t prop, uint64_t v)
{
    TR("dpms %llu", (unsigned long long)v);
    if (prop == PROP_DPMS && v == DRM_MODE_DPMS_ON && D.fail_dpms_on == 2) { errno = EIO; return -EACCES; }
    if (prop == PROP_DPMS && v == DRM_MODE_DPMS_ON && D.fail_dpms_on) { errno = EPERM; return -1; }
    if (prop == PROP_DPMS && v != DRM_MODE_DPMS_ON && D.fail_dpms_set == 2) { errno = EIO; return -514; }
    if (prop == PROP_DPMS && v != DRM_MODE_DPMS_ON && D.fail_dpms_set) { errno = EIO; return -EIO; }
    if (prop == PROP_DPMS) D.dpms = v;
    return 0;
}
int t_drmModeSetCursor2(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h, int32_t hx, int32_t hy)
{
    TR("setcursor2"); D.s2++;
    if (D.cursor_submit_errno) { errno = EIO; return -D.cursor_submit_errno; }
    D.bound = (int)bo; return 0;
}
int t_drmModeSetCursor(int fd, uint32_t crtc, uint32_t bo, uint32_t w, uint32_t h)
{
    TR("setcursor %u", bo);
    if (!bo && D.fail_cursor_clear == 3) { errno = EIO; return -512; }
    if (!bo && D.fail_cursor_clear == 2) { errno = EPERM; return -1; }
    if (!bo && D.fail_cursor_clear) { errno = ENOMEM; return -ENOMEM; }
    if (!bo) D.bound = 0;
    return 0;
}
int t_drmModeMoveCursor(int fd, uint32_t crtc, int x, int y)
{
    TR("movecursor"); D.moves++; D.mx = x; D.my = y;
    if (D.cursor_move_errno) { errno = D.cursor_move_errno; return -D.cursor_move_errno; }
    return 0;
}
int t_drmModeCreateDumbBuffer(int fd, uint32_t w, uint32_t h, uint32_t bpp, uint32_t fl, uint32_t *hd, uint32_t *pitch, uint64_t *size)
{
    uint32_t n = ++D.next_handle, p = w * (bpp / 8) + 64;
    if (D.fail_dumb_at && ++D.dumbs == D.fail_dumb_at) { TR("createdumb ENOMEM"); errno = ENOMEM; return -ENOMEM; }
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
    if (imported && D.unknown_zc_errno) { errno = EIO; return -D.unknown_zc_errno; }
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
    if (fb && D.fail_setcrtc_on) { errno = EINVAL; return -EINVAL; }
    if (!fb && D.fail_setcrtc_off == 3) { errno = EIO; return -513; }
    if (!fb && D.fail_setcrtc_off == 2) { errno = EACCES; return -1; }
    if (!fb && D.fail_setcrtc_off) { errno = EACCES; return -EACCES; }
    if (fb == CONSOLE_FB && D.fail_restore_console_errno) { errno = D.fail_restore_console_errno; return -1; }
    if (fb && D.fail_setcrtc_off && fb == CONSOLE_FB) { errno = EACCES; return -EACCES; }   /* restores refused too */
    if (D.modeset_updates_dpms) {
        bool had_target = crtc_has((int)i, CONN_DP1), has_target = false;
        for (int j = 0; fb && j < n; j++) if (conn[j] == CONN_DP1) has_target = true;
        if (had_target && !has_target) D.dpms = DRM_MODE_DPMS_OFF;
        if (has_target) D.dpms = DRM_MODE_DPMS_ON;
    }
    for (int k = 0; k < D.nq; k++) D.q[k].stale = true;
    D.crtc_fb[i] = fb; D.crtc_valid[i] = fb && m; if (m) D.crtc_mode[i] = *m;
    route(crtc, conn, n, fb != 0);
    return 0;
}
int t_drmModePageFlip(int fd, uint32_t crtc, uint32_t fb, uint32_t flags, void *ud)
{
    TR("pageflip");
    if (D.pageflip_errno) { errno = EIO; return -D.pageflip_errno; }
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
    /* totals rounded so that htotal * vtotal is a multiple of 1000: the clock (kHz) gives exactly hz */
    m.hdisplay = w; m.vdisplay = h; m.htotal = (uint16_t)((w + 16 + 49) / 50 * 50); m.vtotal = (uint16_t)((h + 8 + 19) / 20 * 20);
    m.vrefresh = hz;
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
                int sink_adds, sink_removes, map_errno; kms_t *sink; int ui_calls; uint32_t ui_w, ui_h; uint16_t ui_wmm, ui_hmm;
                int mon_events; kmsb_monitor_info last; int status_events; char last_status[32]; bool no_ui;
                int ui_ret; uint32_t ui_mhz; } F;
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
    *o = (kmsb_scanout){ .enabled = true, .pix = F.map_errno ? NULL : F.pix, .width = F.w, .height = F.h,
                         .stride = F.stride, .fd = F.fd, .offset = 0, .map_errno = F.map_errno };
    return true;
}
static bool f_get_cursor(void *ctx, kmsb_cursor *o) { if (!F.cur.have) return false; *o = F.cur; return true; }
static void f_sink_add(void *ctx, kms_t *k) { TR("sink_add"); F.sink_adds++; F.sink = k; }
static void f_sink_remove(void *ctx, kms_t *k) { TR("sink_remove"); F.sink_removes++; F.sink = NULL; }
static int f_ui_info(void *ctx, uint32_t w, uint32_t h, uint16_t wmm, uint16_t hmm, uint32_t mhz)
{
    TR("ui_info"); F.ui_calls++; F.ui_w = w; F.ui_h = h; F.ui_wmm = wmm; F.ui_hmm = hmm; F.ui_mhz = mhz; return F.ui_ret;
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
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + D.edid[i]);
    D.edid[127] = (uint8_t)(0 - sum);
    memcpy(D.edid_alt, D.edid, D.edid_len);
    D.edid_alt[12]++; D.edid_alt[127]--; /* distinct, checksum-correct serial */
    D.current_edid_blob = BLOB_EDID;
}

/* a fresh card7: DP-1 connected (preferred 96x64@60, 64x48@60 exact, 64x48@50, 64x48@60 dup, 1920x1080i), DP-2
 * connected and lit by the console on CRTC0, HDMI-A-1 disconnected; no console mapped to card7; free master */
static void reset(const profile_t *prof)
{
    memset(&enum_probe, 0, sizeof(enum_probe)); enum_probe.fail_after = -1;
    for (int i = 0; i < D.ncard_fds; i++) close(D.card_fds[i]);
    int memfd = D.memfd; uint8_t *mem = D.mem;
    memset(&D, 0, sizeof(D));
    D.memfd = memfd; D.mem = mem;
    D.master_fd = -1; D.path_fd = -1; D.udmabuf_fd = -1; D.prof = *prof; D.capw = D.caph = 64; D.nconn = 3;
    D.rdev_path = D.rdev_open = makedev(226, 7); D.dpms = DRM_MODE_DPMS_OFF;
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
    D.crtc_conns[0][0] = CONN_DP2; D.crtc_nconns[0] = 1;
    D.crtc_fb[0] = CONSOLE_FB; D.crtc_valid[0] = true; D.crtc_mode[0] = D.conn[1].modes[0];
    edid_make();
    ntrace = 0;
    memset(&F.sink_adds, 0, sizeof(F) - offsetof(typeof(F), sink_adds));
    feed.ui_info = f_ui_info;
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
    /* the device numbers: 226:7 is card7, 226:1 card1, 226:128 renderD128 (/sys/dev/char links) */
    put("sys/dev/char", NULL);
    char l[512];
    snprintf(l, sizeof(l), "%s/sys/dev/char/226:7", sysroot); if (symlink("../../devices/pci0000:00/0000:00:02.0/drm/card7", l)) {}
    snprintf(l, sizeof(l), "%s/sys/dev/char/226:1", sysroot); if (symlink("../../devices/pci0000:00/0000:00:03.0/drm/card1", l)) {}
    snprintf(l, sizeof(l), "%s/sys/dev/char/226:128", sysroot); if (symlink("../../devices/pci0000:00/0000:00:02.0/drm/renderD128", l)) {}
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
/* Pass an actual binding reply into a real PVE client path with scoped socket/config doubles. */
static bool pve_client_accepts(const char *driver, const char *scenario, const char *reply, const char *expected,
                               bool exact)
{
    int p[2];
    if (pipe(p)) return false;
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return false; }
    if (!pid) {
        close(p[0]);
        if (dup2(p[1], STDOUT_FILENO) < 0) _exit(80);
        close(p[1]);
        setenv("PYTHONDONTWRITEBYTECODE", "1", 1);
        if (scenario) execlp("python3", "python3", driver, scenario, reply, (char *)NULL);
        else execlp("python3", "python3", driver, reply, (char *)NULL);
        _exit(81);
    }
    close(p[1]);
    char out[1024] = {0}; size_t used = 0;
    while (used < sizeof(out) - 1) {
        ssize_t n = read(p[0], out + used, sizeof(out) - used - 1);
        if (n <= 0) break;
        used += (size_t)n;
    }
    close(p[0]);
    int st;
    return waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
           (exact ? !strcmp(out, expected) : !strncmp(out, expected, strlen(expected)));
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
static bool nothing_held(void);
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

/* A visible replay must have a viable presentation path before attach can acknowledge it. */
static void qh07_visible_result(void)
{
    char m[512]; kmsb_attach_opts opts = {0};
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xffff0000u;
    const kmsb_cursor visible = { .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 10, .y = 20 };

    reset(&P_IMPORT_OK); F.cur = visible; D.cursor_submit_errno = ENXIO;
    kmsb_t *b = mkb();
    int rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == -ENXIO && strstr(m, "cursor") && !kmsb_kms(b) && F.sink_adds == 1 && F.sink_removes == 1 &&
          F.mon_events == 0 && nothing_held(), "QH-KMS-07b zero-copy and no plane refuse, restore and release: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; D.cursor_submit_errno = EACCES; D.fail_dpms_set = 1;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == -EACCES && strstr(m, "cursor") && strstr(m, "restore degraded") && strstr(m, "dpms=EIO") &&
          !kmsb_kms(b) && F.mon_events == 0 && nothing_held(),
          "QH-KMS-07c refused submit retains EACCES and separately reports restoration EIO: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; D.cursor_move_errno = EPERM;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == -EPERM && strstr(m, "cursor") && !kmsb_kms(b) && F.mon_events == 0 && nothing_held(),
          "QH-KMS-07d refused cursor move retains EPERM and releases: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; D.fail_dumb_at = 1;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == -ENOMEM && strstr(m, "cursor") && !kmsb_kms(b) && F.mon_events == 0 && nothing_held(),
          "QH-KMS-07e unavailable cursor buffer retains ENOMEM and releases: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU); F.cur = visible; D.cursor_submit_errno = ENXIO;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == 0 && kmsb_kms(b) && kmsb_kms(b)->cursor.owner == CUR_SW && !kms_zero_copy(kmsb_kms(b)) &&
          !kmsb_kms(b)->flip_failed, "QH-KMS-07f no plane with copied frame submits software cursor: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU); F.cur = visible; D.cursor_submit_errno = ENXIO; D.pageflip_errno = ENOSPC;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == -ENOSPC && strstr(m, "cursor") && !kmsb_kms(b) && F.mon_events == 0 && nothing_held(),
          "QH-KMS-07g refused software cursor flip retains ENOSPC and releases: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; F.cur.visible = false; D.cursor_submit_errno = EIO;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == 0 && kmsb_kms(b) && D.s2 == 0, "QH-KMS-07h hidden cursor does not require presentation: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; F.cur.argb = NULL; F.cur.w = F.cur.h = 0; D.cursor_submit_errno = EIO;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == 0 && kmsb_kms(b) && D.s2 == 0, "QH-KMS-07i empty cursor image remains a valid no-image state: %d %s", rc, m);
    kmsb_free(b);

    reset(&P_IMPORT_OK); F.cur = visible; F.have_scan = false; D.cursor_submit_errno = EIO;
    b = mkb(); rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, m, sizeof(m));
    CHECK(rc == 0 && kmsb_kms(b) && !D.s2 && strstr(m, "no-scanout"),
          "QH-KMS-07j no scanout defers cursor presentation without a false refusal: %d %s", rc, m);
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
    /* A synthetic unnamed errno remains distinct from success in the public status. */
    reset(&P_IMPORT_OK);
    D.unknown_zc_errno = 512;
    kmsb_t *probe = mkb();
    int prc = attach(probe, "", r, sizeof(r));
    kmsb_control(probe, "status", r, sizeof(r));
    CHECK(prc == 0 && strstr(r, "zc=addfb2:512") && !strstr(r, "zc=addfb2:0"),
          "QH-KMS-09b unnamed zero-copy refusal is reported numerically: %s", r);
    kmsb_free(probe);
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
/* A failed operation owns its errno even when a later successful close or failed log changes errno. */
static void qh09_zc_refusal_errno(void)
{
    static const struct { const char *name, *step, *terminal, *logdev; int expected; } cases[] = {
        { "seal with failed log", "seal", "zc=seal:EPERM", "/dev/full", EPERM },
        { "open with failed log", "udmabuf", "zc=udmabuf:EACCES", "/dev/full", EACCES },
        { "ioctl with failed log", "udmabuf", "zc=udmabuf:EINVAL", "/dev/full", EINVAL },
        { "ioctl with close errno change", "udmabuf", "zc=udmabuf:EINVAL", "/dev/null", EINVAL },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        reset(&P_IMPORT_OK);
        make_frame(FW, FH); /* the seal case needs a fresh, as-yet unsealed frame */
        bool setup = true;
        if (i == 0) setup = fcntl(F.fd, F_ADD_SEALS, F_SEAL_SEAL) == 0;
        if (i == 1) D.udmabuf_open_errno = EACCES;
        if (i >= 2) D.udmabuf_ioctl_errno = EINVAL;
        if (i == 3) D.udmabuf_close_errno = EIO;
        kmsb_t *b = mkb();
        int saved = dup(STDERR_FILENO), logfd = open(cases[i].logdev, O_WRONLY | O_CLOEXEC);
        if (!setup || saved < 0 || logfd < 0 || dup2(logfd, STDERR_FILENO) < 0) {
            if (saved >= 0) close(saved);
            if (logfd >= 0) close(logfd);
            CHECK(false, "QH-KMS-09c %s: test setup", cases[i].name);
            kmsb_free(b);
            continue;
        }
        close(logfd);
        clearerr(stderr);
        char reply[512], status[1024];
        int rc = attach(b, "", reply, sizeof(reply));
        fflush(stderr);
        bool restored = dup2(saved, STDERR_FILENO) >= 0;
        close(saved);
        clearerr(stderr);
        kmsb_status st; kmsb_get_status(b, &st);
        kmsb_control(b, "status", status, sizeof(status));
        CHECK(restored && rc == 0 && !st.zero_copy && st.zc_errno == cases[i].expected &&
              !strcmp(st.zc_step, cases[i].step) && strstr(status, cases[i].terminal) &&
              frame_diff_on(CRTC1, 0, 0) == 0,
              "QH-KMS-09c %s retains the original refusal and copied picture: errno=%d status=%s",
              cases[i].name, st.zc_errno, status);
        kmsb_free(b);
    }
}

/* A host-owned ticket must identify one executed command or prevent a delayed cancelled command from running. */
static unsigned long long qh_op_reserve(kmsb_t *b, char *reply, size_t n)
{
    unsigned long long id = 0;
    char tail;
    kmsb_control(b, "op reserve", reply, n);
    return sscanf(reply, "ok op %llu%c", &id, &tail) == 1 ? id : 0;
}
static void qh_operation_identity(void)
{
    char r[1024], line[256], terminal[1024], expected[1050];
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    unsigned long long first = qh_op_reserve(b, r, sizeof(r));
    unsigned long long second = qh_op_reserve(b, r, sizeof(r));
    CHECK(first && second && first != second, "QH-KMS-17a reservations get distinct process-lifetime tickets (%s)", r);
    if (!first) first = 1;
    if (!second) second = 2;
    snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-1 gen=0 op=%llu", first);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err op stale", 12) && D.opens == 0, "QH-KMS-17b an overwritten ticket cannot mutate (%s)", r);
    snprintf(line, sizeof(line), "op cancel %llu", second);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strcmp(r, "ok op cancelled"), "QH-KMS-17c an unexecuted reservation is cancelled (%s)", r);
    snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-1 gen=0 op=%llu", second);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err op stale", 12) && D.opens == 0, "QH-KMS-17d a delayed cancelled command cannot mutate (%s)", r);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb();
    unsigned long long own = qh_op_reserve(b, r, sizeof(r));
    if (!own) own = 3;
    snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-1 gen=0 op=%llu", own);
    kmsb_control(b, line, terminal, sizeof(terminal));
    snprintf(line, sizeof(line), "op cancel %llu", own);
    kmsb_control(b, line, r, sizeof(r));
    snprintf(expected, sizeof(expected), "ok op result %s", terminal);
    CHECK(!strncmp(terminal, "ok attached ", 12) && !strcmp(r, expected) && kmsb_kms(b),
          "QH-KMS-17e a completed ticket retains its exact attach terminal (%s)", r);
    snprintf(line, sizeof(line), "attach /dev/dri/card7:DP-1 gen=0 op=%llu", own);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err op stale", 12) && D.opens == 1,
          "QH-KMS-17f a completed ticket cannot execute a second time (%s)", r);
    unsigned long long detach_id = qh_op_reserve(b, r, sizeof(r));
    if (!detach_id) detach_id = 4;
    D.fail_dpms_set = 1;
    kmsb_status st; kmsb_get_status(b, &st);
    snprintf(line, sizeof(line), "detach gen=%llu op=%llu", (unsigned long long)st.generation, detach_id);
    kmsb_control(b, line, terminal, sizeof(terminal));
    snprintf(line, sizeof(line), "op cancel %llu", detach_id);
    kmsb_control(b, line, r, sizeof(r));
    snprintf(expected, sizeof(expected), "ok op result %s", terminal);
    CHECK(strstr(terminal, "detached-degraded") && strstr(terminal, "dpms=EIO") && !strcmp(r, expected) && nothing_held(),
          "QH-KMS-17g a completed ticket retains the exact degraded detach terminal (%s)", r);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb();
    unsigned long long stale = qh_op_reserve(b, r, sizeof(r));
    if (!stale) stale = 5;
    attach(b, "", terminal, sizeof(terminal)); /* an independent untagged actor advances the generation */
    snprintf(line, sizeof(line), "detach gen=0 op=%llu", stale);
    kmsb_control(b, line, terminal, sizeof(terminal));
    snprintf(line, sizeof(line), "op cancel %llu", stale);
    kmsb_control(b, line, r, sizeof(r));
    snprintf(expected, sizeof(expected), "ok op result %s", terminal);
    CHECK(!strncmp(terminal, "err stale:", 10) && !strcmp(r, expected) && kmsb_kms(b),
          "QH-KMS-17h a competing generation yields its own retained refusal and keeps the owner (%s)", r);
    unsigned long long old_instance = qh_op_reserve(b, r, sizeof(r));
    if (!old_instance) old_instance = 6;
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    unsigned long long new_instance = qh_op_reserve(b, r, sizeof(r));
    snprintf(line, sizeof(line), "op cancel %llu", old_instance);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(new_instance && new_instance != old_instance && !strncmp(r, "err op unknown", 14),
          "QH-KMS-17i replacement bindings do not reuse tickets or claim old outcomes (%s)", r);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb();
    uint64_t saved_issuer = next_operation;
    next_operation = UINT64_MAX - 1;
    unsigned long long last = qh_op_reserve(b, r, sizeof(r));
    kmsb_control(b, "op reserve", r, sizeof(r));
    CHECK(last == UINT64_MAX && !strcmp(r, "err op exhausted"),
          "QH-KMS-17j ticket issuer refuses wrap (%s)", r);
    snprintf(line, sizeof(line), "op cancel %llu", last);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strcmp(r, "ok op cancelled"), "QH-KMS-17k exhaustion preserves the last reservation (%s)", r);
    next_operation = saved_issuer;
    struct { char before; char out[1]; char after; } tiny = { 'A', { 'X' }, 'Z' };
    kmsb_control(b, "op reserve", tiny.out, sizeof(tiny.out));
    CHECK(tiny.before == 'A' && tiny.out[0] == 0 && tiny.after == 'Z',
          "QH-KMS-17l a short reservation reply is terminated without overwriting adjacent bytes");
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb();
    b->generation = UINT64_MAX - 1;
    kmsb_control(b, "attach /dev/dri/card7:DP-1 gen=18446744073709551614", r, sizeof(r));
    unsigned long long at_limit = qh_op_reserve(b, r, sizeof(r));
    snprintf(line, sizeof(line), "detach gen=18446744073709551615 op=%llu", at_limit);
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err gen exhausted", 17) && kmsb_kms(b),
          "QH-KMS-17m a generation-pinned mutation refuses at exhaustion (%s)", r);
    kmsb_control(b, "detach", r, sizeof(r));
    kmsb_status exhausted; kmsb_get_status(b, &exhausted);
    CHECK(!kmsb_kms(b) && exhausted.generation == UINT64_MAX,
          "QH-KMS-17n untagged cleanup releases the card without wrapping its generation (%llu)",
          (unsigned long long)exhausted.generation);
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
    D.conn[0].connected = false;                            /* sysfs and the DRM connector say the same */
    kmsb_poll(b);
    CHECK(F.status_events == 1 && !strcmp(F.last_status, "disconnected") && F.mon_events == 2 && F.last.attached &&
          !F.last.connected && F.last.generation == g0 + 2, "QH-KMS-10 disconnected: one status event, one provider event "
          "(connected 0, generation %llu)", (unsigned long long)F.last.generation);
    kmsb_poll(b);
    CHECK(F.status_events == 1 && F.mon_events == 2, "QH-KMS-10 an unchanged status raises nothing");
    put("sys/class/drm/card7-DP-1/status", "connected\n");
    D.conn[0].connected = true;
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

/* Adapt the old void and new status-returning exports without invoking either through the wrong function type. */
static int export_void(void (*fn)(kmsb_t *, kmsb_record *), kmsb_t *b, kmsb_record *r)
{
    fn(b, r); return 0; /* the old API cannot report a degraded detach */
}
static int export_int(int (*fn)(kmsb_t *, kmsb_record *), kmsb_t *b, kmsb_record *r)
{
    return fn(b, r);
}
#define export_outcome(b, r) _Generic(&kmsb_export, \
    void (*)(kmsb_t *, kmsb_record *): export_void, int (*)(kmsb_t *, kmsb_record *): export_int)(&kmsb_export, (b), (r))

static void qh12_export_outcomes(void)
{
    char msg[512]; kmsb_record rec; int rc;
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    attach(b, "copy", msg, sizeof(msg));
    rc = export_outcome(b, &rec);
    CHECK(rc == 0 && rec.attached && rec.opts.copy && !strcmp(rec.spec, "/dev/dri/card7:DP-1") &&
          !kmsb_kms(b) && nothing_held(), "QH-KMS-12e normal export returns 0, keeps the record and releases: %d", rc);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb(); attach(b, "copy", msg, sizeof(msg));
    D.fail_setcrtc_off = 1; D.fail_dpms_set = 1;
    rc = export_outcome(b, &rec);
    CHECK(rc == KMSB_DETACH_DEGRADED, "QH-KMS-12f degraded restoration is an explicit export terminal: %d", rc);
    CHECK(rec.attached && rec.opts.copy && !strcmp(rec.spec, "/dev/dri/card7:DP-1") && !kmsb_kms(b) &&
          F.sink_removes == 1 && F.mon_events == 2 && nothing_held(),
          "QH-KMS-12f degraded export keeps the record, emits detach and releases the device");
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb(); memset(&rec, 0xa5, sizeof(rec));
    rc = export_outcome(b, &rec);
    CHECK(rc == 0 && rec.size == sizeof(rec) && !rec.attached && !rec.spec[0] && F.mon_events == 0 && nothing_held(),
          "QH-KMS-12g already-detached export returns 0 with an empty record: %d", rc);
    kmsb_free(b);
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

/* ------------------------------------------------------------------ r3 cases (ruling 20261203T115254Z) */
static const char *st_line(kmsb_t *b) { static char r[640]; kmsb_control(b, "status", r, sizeof(r)); return r; }
static bool nothing_held(void) { return D.ncard_fds == 0 && D.master_fd < 0 && D.zc_live == 0; }

/* item 3: the replayed scanout must reach the CRTC; no picture yet is its own accepted terminal */
static void qh01_setup_failures(void)
{
    char r[512];
    for (int which = 0; which < 2; which++) {
        reset(&P_AMDGPU_DGPU);
        if (which == 0) D.fail_dumb_at = 2; else D.fail_setcrtc_on = 1;
        kmsb_t *b = mkb();
        int rc = attach(b, "", r, sizeof(r));
        kmsb_status st; kmsb_get_status(b, &st);
        CHECK(rc < 0 && strstr(r, "could not be set up") && strstr(r, which ? "setcrtc" : "create dumb") &&
              !kmsb_kms(b) && !st.attached && st.attaches == 0 && st.generation == 0,
              "QH-KMS-01%c %s refused during the replay: the attach is refused, nothing is bound (%s)", which ? 'c' : 'b',
              which ? "SetCrtc" : "a dumb buffer", r);
        CHECK(F.sink_adds == 1 && F.sink_removes == 1 && F.mon_events == 0 && F.ui_calls == 0 && nothing_held() &&
              D.opens == D.closes && tr_first("dropmaster", 0) >= 0,
              "QH-KMS-01%c the sink left the feed again, no provider event, master dropped, fd closed (adds %d removes %d "
              "events %d fds %d)", which ? 'c' : 'b', F.sink_adds, F.sink_removes, F.mon_events, D.ncard_fds);
        CHECK(D.crtc_fb[0] == CONSOLE_FB && crtc_has(0, CONN_DP2) && !D.crtc_valid[1] && D.dpms == DRM_MODE_DPMS_OFF,
              "QH-KMS-01%c the card is as before (DP-2 on CRTC0, CRTC1 off, DP-1 DPMS off)", which ? 'c' : 'b');
        kmsb_free(b);
    }
    reset(&P_AMDGPU_DGPU);
    F.have_scan = false;                                    /* the device has no picture yet */
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && strstr(r, "no-scanout") && kmsb_kms(b) && tr_count("setcrtc") == 0,
          "QH-KMS-01d no picture yet: attached, \"no-scanout\" (the mode is set with the first frame): %s", r);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    F.map_errno = ENOMEM;
    null_scanout_calls = 0;
    b = mkb();
    kmsb_attach_opts opts = {0};
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &opts, r, sizeof(r));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(rc == -ENOMEM && strstr(r, "scanout map") && !kmsb_kms(b) && !st.attached &&
          st.attaches == 0 && st.generation == 0 && null_scanout_calls == 0,
          "QH-KMS-01e failed enabled scanout mapping refuses with ENOMEM before the sink: rc %d, null calls %d, %s",
          rc, null_scanout_calls, r);
    CHECK(F.sink_adds == 1 && F.sink_removes == 1 && F.mon_events == 0 && nothing_held() && D.opens == D.closes,
          "QH-KMS-01e failed mapping removes the sink and releases ownership without an event");
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.fail_dumb_at = 1; D.fail_dpms_set = 2;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "restore degraded: cursor=0 crtc=0 dpms=514") &&
          !kmsb_kms(b) && F.mon_events == 0 && nothing_held(),
          "QH-KMS-01f unnamed restore error stays nonzero on failed attach: rc %d, %s", rc, r);
    kmsb_free(b);
}

/* item 3: a refused restore step is a degraded detach, released and named */
static void qh03_degraded(void)
{
    char r[512];
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    attach(b, "", r, sizeof(r));
    D.fail_setcrtc_off = 1;
    char m[512];
    int rc = kmsb_detach(b, m, sizeof(m));
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(m, "detached-degraded card7:DP-1") && strstr(m, "crtc=EACCES") &&
          !kmsb_kms(b) && nothing_held(), "QH-KMS-03b a refused CRTC restore: detached-degraded, crtc=EACCES, released "
          "(rc %d): %s", rc, m);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xff00ff00u;
    F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 3, .y = 4 };
    b = mkb();
    attach(b, "", r, sizeof(r));
    D.fail_cursor_clear = 1; D.fail_dpms_set = 1;
    kmsb_control(b, "detach", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached-degraded card7:DP-1", 31) && strstr(r, "cursor=ENOMEM") && strstr(r, "dpms=EIO") &&
          strstr(r, "crtc=0") && nothing_held(), "QH-KMS-03c a refused cursor clear and DPMS restore: %s", r);
    kmsb_control(b, "status", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached", 11), "QH-KMS-03c the binding is released: %s", r);
    kmsb_free(b);

    /* A -1/errno result must be captured at each call, before later DRM calls change errno. */
    reset(&P_AMDGPU_DGPU);
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xff00ff00u;
    F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 3, .y = 4 };
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && D.bound && kmsb_kms(b), "QH-KMS-03d precondition: an attached visible hardware cursor (%s)", r);
    D.fail_cursor_clear = 2; D.fail_setcrtc_off = 2; D.fail_dpms_set = 1;
    rc = kmsb_detach(b, m, sizeof(m));
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(m, "cursor=EPERM") && strstr(m, "crtc=EACCES") &&
          strstr(m, "dpms=EIO") && !kmsb_kms(b) && nothing_held(),
          "QH-KMS-03d distinct cursor, CRTC and DPMS failures retain their own errno; released: %s", m);
    kmsb_free(b);

    /* In a clone route the first CRTC-off failure survives a different failure restoring the original CRTC. */
    reset(&P_AMDGPU_DGPU);
    D.enc_crtc[0] = CRTC0; D.crtc_conns[0][D.crtc_nconns[0]++] = CONN_DP1;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && crtc_has(1, CONN_DP1), "QH-KMS-03e precondition: the clone uses CRTC1 (%s)", r);
    int mark = ntrace;
    D.fail_setcrtc_off = 2; D.fail_restore_console_errno = EIO;
    rc = kmsb_detach(b, m, sizeof(m));
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(m, "cursor=0") && strstr(m, "crtc=EACCES") &&
          strstr(m, "dpms=0") && tr_first("setcrtc 52 fb 0", mark) >= 0 &&
          tr_first("setcrtc 51 fb 777", mark) >= 0 && !kmsb_kms(b) && nothing_held(),
          "QH-KMS-03e both route calls run, first failure EACCES retained; released: %s", m);
    kmsb_free(b);

    /* Different unnamed errors must not alias each other or the zero-success marker. */
    reset(&P_AMDGPU_DGPU);
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xff00ff00u;
    F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 3, .y = 4 };
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && D.bound && kmsb_kms(b), "QH-KMS-03f precondition: an attached visible hardware cursor (%s)", r);
    D.fail_cursor_clear = 3; D.fail_setcrtc_off = 3; D.fail_dpms_set = 2;
    rc = kmsb_detach(b, m, sizeof(m));
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(m, "cursor=512") && strstr(m, "crtc=513") &&
          strstr(m, "dpms=514") && !kmsb_kms(b) && nothing_held(),
          "QH-KMS-03f distinct unnamed errors remain distinct and nonzero: %s", m);
    kmsb_free(b);

    /* Feed an actual numeric kmsb_control terminal into the production PVE detach client. */
    reset(&P_AMDGPU_DGPU);
    for (int i = 0; i < 64; i++) F.glyph[i] = 0xff00ff00u;
    F.cur = (kmsb_cursor){ .have = true, .visible = true, .argb = F.glyph, .w = 8, .h = 8, .x = 3, .y = 4 };
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    D.fail_cursor_clear = 3; D.fail_setcrtc_off = 3; D.fail_dpms_set = 2;
    kmsb_control(b, "detach", r, sizeof(r));
    CHECK(rc == 0 && strstr(r, "cursor=512") && strstr(r, "crtc=513") && strstr(r, "dpms=514") &&
          !kmsb_kms(b) && nothing_held(), "QH-KMS-03g binding emits its actual numeric terminal and releases: %s", r);
    CHECK(pve_client_accepts("tests/pve/control_terminal_driver.py", "actual_detach", r, "OK ok detached-degraded ", false),
          "QH-KMS-03g PVE accepts the actual numeric degraded terminal");
    kmsb_free(b);
}

/* Strict admission requires readable DPMS metadata and a successful requested DPMS-on operation. */
static void qh_strict_dpms_admission(void)
{
    char msg[512];
    kmsb_attach_opts strict = {0}, legacy = { .legacy = true };
    reset(&P_AMDGPU_DGPU);
    F.have_scan = false;
    D.fail_props = 1;
    kmsb_t *b = mkb();
    int rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EIO && strstr(msg, "connector properties") && !kmsb_kms(b) && F.sink_adds == 0 &&
          F.mon_events == 0 && nothing_held() && D.opens == D.closes,
          "QH-KMS-16a unreadable property list refuses strict attach and releases ownership: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.fail_dpms_on = 1;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EPERM && strstr(msg, "connector properties") && !kmsb_kms(b) && F.sink_adds == 0 &&
          tr_count("setcrtc") == 0 && D.dpms == DRM_MODE_DPMS_OFF && nothing_held(),
          "QH-KMS-16b refused DPMS-on returns EPERM before scanout and releases ownership: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.dpms_first = 1; D.fail_prop_id = PROP_EDID;  /* the later unreadable name could be another DPMS property */
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EACCES && strstr(msg, "connector properties") && !kmsb_kms(b) && F.sink_adds == 0 &&
          D.dpms == DRM_MODE_DPMS_OFF && tr_count("dpms 0") == 1 && tr_count("dpms 3") == 1 && nothing_held(),
          "QH-KMS-16c unreadable descriptor refuses and restores the earlier DPMS-on: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.dpms_first = 1; D.fail_prop_id = PROP_EDID; D.fail_dpms_set = 1;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EACCES && strstr(msg, "restore refused") && strstr(msg, strerror(EIO)) && !kmsb_kms(b) &&
          F.sink_adds == 0 && D.dpms == DRM_MODE_DPMS_ON && nothing_held(),
          "QH-KMS-16d reports both metadata and restore errors while releasing ownership: rc %d, %s", rc, msg);
    kmsb_free(b);

    /* A descriptor error already disqualifies strict admission; a later DPMS entry must not be changed. */
    reset(&P_AMDGPU_DGPU);
    D.fail_prop_id = PROP_EDID; D.fail_dpms_set = 1; /* descriptor first, with restore refusal if attempted */
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EACCES && !kmsb_kms(b) && F.sink_adds == 0 && F.mon_events == 0 &&
          D.dpms == DRM_MODE_DPMS_OFF && tr_count("dpms ") == 0 && nothing_held() && D.opens == D.closes,
          "QH-KMS-16i an earlier metadata failure leaves DPMS unchanged and releases ownership: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    F.have_scan = false; D.fail_props = 1;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &legacy, msg, sizeof(msg));
    CHECK(rc == 0 && kmsb_kms(b) && strstr(msg, "no-scanout"),
          "QH-KMS-16e legacy no-picture admission retains its prior property-read behavior: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    F.have_scan = false; D.fail_blob = 1;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == 0 && kmsb_kms(b) && strstr(msg, "no-scanout"),
          "QH-KMS-16f EDID blob refusal alone does not make readable DPMS metadata unknown: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.dpms_first = 1; D.fail_dpms_on = 1; D.fail_prop_id = PROP_EDID;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EPERM && strstr(msg, "connector properties") && !kmsb_kms(b) && F.sink_adds == 0 &&
          D.dpms == DRM_MODE_DPMS_OFF && nothing_held(),
          "QH-KMS-16g the first DPMS-on EPERM survives a later metadata EACCES: rc %d, %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.fail_dpms_on = 2;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == -EACCES && strstr(msg, "connector properties") && !kmsb_kms(b) && F.sink_adds == 0 &&
          D.dpms == DRM_MODE_DPMS_OFF && nothing_held(),
          "QH-KMS-16h negative errno return beats unrelated errno: rc %d, %s", rc, msg);
    kmsb_free(b);
}

/* A SetCrtc may alter connector DPMS even when the explicit open-time setter did not. */
static void qh_dpms_after_modeset(void)
{
    char msg[512];
    kmsb_attach_opts legacy = { .legacy = true }, strict = {0};
    kmsb_t *b;
    int rc;

    reset(&P_AMDGPU_DGPU);
    D.fail_dpms_on = 1; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &legacy, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_ON && kmsb_kms(b),
          "QH-KMS-16j legacy refused DPMS-on followed by a modeset changes the captured OFF state: %d %s", rc, msg);
    rc = kmsb_detach(b, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_OFF && tr_count("dpms 3") == 1 && nothing_held(),
          "QH-KMS-16j detach restores the captured OFF state after the modeset: %d %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    F.have_scan = false; D.fail_dpms_on = 1; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &legacy, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_OFF && strstr(msg, "no-scanout"),
          "QH-KMS-16k legacy no-scanout starts with the captured OFF state: %d %s", rc, msg);
    rc = kmsb_detach(b, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_OFF && tr_count("dpms 3") == 1 && nothing_held(),
          "QH-KMS-16k route restoration cannot leave the captured OFF state changed: %d %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.fail_dpms_on = 1; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &legacy, msg, sizeof(msg));
    D.fail_dpms_set = 1;
    rc = rc == 0 ? kmsb_detach(b, msg, sizeof(msg)) : rc;
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(msg, "dpms=EIO") && D.dpms == DRM_MODE_DPMS_ON && nothing_held(),
          "QH-KMS-16l refused restoration is reported as degraded while ownership is released: %d %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.dpms = DRM_MODE_DPMS_ON; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_ON, "QH-KMS-16m strict admission starts ON: %d %s", rc, msg);
    rc = kmsb_detach(b, msg, sizeof(msg));
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_ON && tr_count("dpms 0") == 1 && nothing_held(),
          "QH-KMS-16m a route disable restores the captured ON state: %d %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    D.dpms = DRM_MODE_DPMS_ON; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    D.fail_dpms_on = 1;
    rc = rc == 0 ? kmsb_detach(b, msg, sizeof(msg)) : rc;
    CHECK(rc == KMSB_DETACH_DEGRADED && strstr(msg, "dpms=EPERM") && D.dpms == DRM_MODE_DPMS_OFF && nothing_held(),
          "QH-KMS-16o refused ON restoration reports its own error and releases ownership: %d %s", rc, msg);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    F.have_scan = false; D.dpms = DRM_MODE_DPMS_ON; D.modeset_updates_dpms = true;
    b = mkb();
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &strict, msg, sizeof(msg));
    rc = rc == 0 ? kmsb_detach(b, msg, sizeof(msg)) : rc;
    CHECK(rc == 0 && D.dpms == DRM_MODE_DPMS_ON && tr_count("dpms ") == 0 && nothing_held(),
          "QH-KMS-16n strict no-scanout with no route change needs no redundant DPMS setter: %d %s", rc, msg);
    kmsb_free(b);
}

/* item 4: the follow owner only after acceptance; the request is the preferred progressive mode with its refresh */
static void qh06_follow_outcomes(void)
{
    char r[512], why[256];
    const int rets[3] = { -ENOTSUP, -EINVAL, KMSB_UI_UNCHANGED };
    for (int i = 0; i < 3; i++) {
        reset(&P_AMDGPU_DGPU);
        F.ui_ret = rets[i];
        kmsb_t *b = mkb();
        int rc = attach(b, "follow", r, sizeof(r));
        bool owner = rets[i] == KMSB_UI_UNCHANGED;
        bool free_ = kmsb_ui_info_allowed(b, "Display1", why, sizeof(why));
        kmsb_status st; kmsb_get_status(b, &st);
        CHECK(rc == 0 && F.ui_calls == 1 && st.opts.follow && st.size_owner == owner && free_ == !owner &&
              strstr(r, owner ? "unchanged" : "refused") && strstr(st_line(b), owner ? "size_owner=1" : "size_owner=0"),
              "QH-KMS-06%c ui_info %d: attached, the monitor %s the guest size (%s)", "efg"[i], rets[i],
              owner ? "owns" : "does not own", r);
        kmsb_free(b);
    }
    /* a progressive non-60 Hz preferred mode: requested with its own refresh */
    reset(&P_AMDGPU_DGPU);
    D.conn[0].modes[0].clock = 864;                         /* 150 x 80 totals: 864 kHz = 72.000 Hz */
    kmsb_t *b = mkb();
    attach(b, "follow", r, sizeof(r));
    CHECK(F.ui_calls == 1 && F.ui_w == 96 && F.ui_h == 64 && F.ui_mhz == 72000 && strstr(r, "96x64@72.000 queued"),
          "QH-KMS-06h a 72 Hz preferred mode: ui_info(96x64, %u mHz) (%s)", F.ui_mhz, r);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    attach(b, "follow", r, sizeof(r));
    CHECK(F.ui_mhz == 60000, "QH-KMS-06h the 60 Hz preferred mode: %u mHz", F.ui_mhz);
    kmsb_free(b);
    /* an interlaced preferred mode is never requested: the first progressive mode is */
    reset(&P_AMDGPU_DGPU);
    D.conn[0].modes[0] = mode(1920, 1080, 60, DRM_MODE_TYPE_PREFERRED, DRM_MODE_FLAG_INTERLACE);
    D.conn[0].modes[4] = mode(96, 64, 60, 0, 0);
    b = mkb();
    attach(b, "follow", r, sizeof(r));
    CHECK(F.ui_calls == 1 && F.ui_w == 64 && F.ui_h == 48 && F.ui_mhz == 60000,
          "QH-KMS-06i interlaced preferred 1920x1080i: the request is the first progressive mode %ux%u", F.ui_w, F.ui_h);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    D.conn[0].nmodes = 1;
    D.conn[0].modes[0] = mode(1920, 1080, 60, DRM_MODE_TYPE_PREFERRED, DRM_MODE_FLAG_INTERLACE);
    F.have_scan = false;
    b = mkb();
    int rc = attach(b, "follow", r, sizeof(r));
    CHECK(rc == 0 && F.ui_calls == 0 && strstr(r, "no progressive mode") && kmsb_ui_info_allowed(b, "control", why, sizeof(why)),
          "QH-KMS-06j only an interlaced mode: no ui_info, the size stays free (%s)", r);
    kmsb_free(b);
}

/* item 1: console state that cannot be read refuses before open */
static void qh08_unknown_console(void)
{
    char r[512];
    struct { const char *what, *rm; bool refuse; } cases[] = {
        { "no vtconsole list", "sys/class/vtconsole", true },
        { "an unreadable vtcon1/bind", "sys/class/vtconsole/vtcon1/bind", true },
        { "no device directory for card7", "sys/class/drm/card7/device", true },
        { "no graphics directory under a readable device directory (no fbdev)", "sys/class/drm/card7/device/graphics", false },
    };
    for (int i = 0; i < 4; i++) {
        reset(&P_AMDGPU_APU);
        char p[512]; snprintf(p, sizeof(p), "%s/%s", sysroot, cases[i].rm); rm_rf(p);
        if (i == 3) put("sys/class/drm/card7/device", NULL);
        kmsb_t *b = mkb();
        int rc = attach(b, "", r, sizeof(r));
        if (cases[i].refuse)
            CHECK(rc < 0 && strstr(r, "unknown") && strstr(r, "take-console") && D.opens == 0,
                  "QH-KMS-08%c %s: refused before open (%s)", "hijk"[i], cases[i].what, r);
        else
            CHECK(rc == 0, "QH-KMS-08%c %s: attached (%s)", "hijk"[i], cases[i].what, r);
        kmsb_free(b);
        if (cases[i].refuse) {
            reset(&P_AMDGPU_APU);
            rm_rf(p);
            b = mkb();
            CHECK(attach(b, "take-console", r, sizeof(r)) == 0, "QH-KMS-08%c take-console overrides (%s)", "hijk"[i], r);
            kmsb_free(b);
        }
    }
}

/* A partial directory listing cannot establish absence of the relevant console. */
static void qh08_enumeration_errors(void)
{
    char r[512];
    for (int target = ENUM_GRAPHICS; target <= ENUM_VTCONSOLE; target++) {
        for (int after = 0; after <= 1; after++) {
            for (int consent = 0; consent <= 1; consent++) {
                reset(&P_AMDGPU_APU);
                if (target == ENUM_VTCONSOLE) put("sys/class/vtconsole/vtcon1/bind", "0\n");
                enum_probe.target = target; enum_probe.fail_after = after;
                kmsb_t *b = mkb();
                int rc = attach(b, consent ? "take-console" : "", r, sizeof(r));
                if (consent) {
                    CHECK(enum_probe.failures == 1 && rc == 0 && D.opens == 1,
                          "QH-KMS-08m %s read error after %d entry: explicit consent attaches (%s)",
                          target == ENUM_GRAPHICS ? "graphics" : "vtconsole", after, r);
                } else {
                    CHECK(enum_probe.failures == 1 && rc < 0 && strstr(r, "unknown") && D.opens == 0 &&
                          D.path_opens == D.path_closes,
                          "QH-KMS-08m %s read error after %d entry: unknown, no DRM open or pin leak (%s)",
                          target == ENUM_GRAPHICS ? "graphics" : "vtconsole", after, r);
                }
                kmsb_free(b);
            }
        }
        reset(&P_AMDGPU_APU);
        if (target == ENUM_GRAPHICS) {
            char path[512]; snprintf(path, sizeof(path), "%s/sys/class/drm/card7/device/graphics/fb1", sysroot);
            unlink(path);
        } else {
            put("sys/class/vtconsole/vtcon1/bind", "0\n");
        }
        enum_probe.target = target; enum_probe.poison_success = true;
        kmsb_t *b = mkb();
        int rc = attach(b, "", r, sizeof(r));
        CHECK(enum_probe.reads > 0 && !enum_probe.failures && rc == 0,
              "QH-KMS-08m %s normal EOF after stale errno attaches (%s)",
              target == ENUM_GRAPHICS ? "graphics" : "vtconsole", r);
        kmsb_free(b);
    }
    reset(&P_AMDGPU_APU);
    put("sys/class/vtconsole/vtcon0/name", "(M) frame buffer device\n");
    put("sys/class/vtconsole/vtcon0/bind", "1\n");
    enum_probe.target = ENUM_VTCONSOLE; enum_probe.fail_after = 1;
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(enum_probe.failures == 1 && rc == 0 && D.fb_opens > 0,
          "QH-KMS-08m a known bound fbcon still qualifies its map after a later read error (%s)", r);
    kmsb_free(b);
}

/* item 6: a status change is published only with a coherent connector read */
static void qh10_refresh_failure(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512];
    attach(b, "", r, sizeof(r));
    uint64_t g = F.last.generation; int ev = F.mon_events;
    put("sys/class/drm/card7-DP-1/status", "disconnected\n");
    D.conn[0].connected = false;
    D.fail_conn_id = CONN_DP1; D.fail_conn_n = 1;           /* the re-read fails once */
    kmsb_poll(b);
    kmsb_monitor_info m; kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev && F.status_events == 0 && m.generation == g && m.connected && m.nmodes == 5 &&
          strstr(st_line(b), "status=connected"), "QH-KMS-10b the re-read fails: nothing published (events %d, generation "
          "%llu, status kept)", F.mon_events - ev, (unsigned long long)m.generation);
    D.fail_blob = 1;                                        /* the EDID read fails once */
    kmsb_poll(b);
    D.fail_blob = 0;
    kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev && m.generation == g, "QH-KMS-10b the EDID read fails: nothing published");
    kmsb_poll(b);
    kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev + 1 && F.status_events == 1 && m.generation == g + 1 && !m.connected && m.nmodes == 0 &&
          strstr(st_line(b), "status=disconnected"), "QH-KMS-10b retried: one coherent snapshot (connected 0, modes %u, "
          "generation %llu)", m.nmodes, (unsigned long long)m.generation);
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb(); attach(b, "", r, sizeof(r));
    g = F.last.generation; ev = F.mon_events;
    put("sys/class/drm/card7-DP-1/status", "disconnected\n"); /* later DRM read still says connected */
    kmsb_poll(b); kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev && F.status_events == 0 && m.generation == g && m.connected &&
          strstr(st_line(b), "status=connected"),
          "QH-KMS-10c disagreeing successful sysfs/DRM reads publish nothing and keep the prior generation");
    D.conn[0].connected = false;
    kmsb_poll(b); kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev + 1 && F.status_events == 1 && !strcmp(F.last_status, "disconnected") &&
          m.generation == g + 1 && !m.connected && strstr(st_line(b), "status=disconnected"),
          "QH-KMS-10c matching retry publishes one consistent disconnect");
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    b = mkb(); attach(b, "", r, sizeof(r));
    g = F.last.generation; ev = F.mon_events;
    put("sys/class/drm/card7-DP-1/status", "unknown\n");
    D.unknown_conn_id = CONN_DP1;
    kmsb_poll(b); kmsb_monitor(b, &m);
    CHECK(F.mon_events == ev + 1 && F.status_events == 1 && !strcmp(F.last_status, "unknown") &&
          m.generation == g + 1 && !m.connected && strstr(st_line(b), "status=unknown"),
          "QH-KMS-10d a matching DRM unknown remains an unknown status");
    kmsb_free(b);

    reset(&P_AMDGPU_DGPU);
    put("sys/class/drm/card7-DP-1/status", "disconnected\n");
    F.have_scan = false;
    kmsb_attach_opts legacy = { .legacy = true };
    b = mkb();
    int rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &legacy, r, sizeof(r));
    kmsb_monitor(b, &m);
    CHECK(rc == 0 && m.connected && strstr(st_line(b), "status=connected"),
          "QH-KMS-10e legacy initial status uses the admitted DRM connector: rc %d, %s", rc, st_line(b));
    kmsb_free(b);
}

/* A connector snapshot's mode list and EDID blob ID must not be mixed with a later property observation. */
static void qh10_edid_identity(void)
{
    char r[512]; kmsb_monitor_info m;
    reset(&P_AMDGPU_DGPU);
    F.have_scan = false; D.swap_edid_after_connector = true;
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && D.current_edid_blob == BLOB_EDID_ALT && F.last.connected && F.last.nmodes == 5 &&
          F.last.edid_serial == 0x12345678u,
          "QH-KMS-10f initial connector modes use the captured EDID ID, not the later one: rc %d, serial %08x", rc,
          F.last.edid_serial);
    kmsb_free(b);

    for (int expire = 0; expire < 2; expire++) {
        reset(&P_AMDGPU_DGPU);
        F.have_scan = false;
        b = mkb(); attach(b, "", r, sizeof(r));
        put("sys/class/drm/card7-DP-1/status", "disconnected\n"); D.conn[0].connected = false;
        kmsb_poll(b);
        uint64_t g = F.last.generation; int ev = F.mon_events;
        put("sys/class/drm/card7-DP-1/status", "connected\n"); D.conn[0].connected = true;
        D.swap_edid_after_connector = true; D.expire_old_edid = expire;
        kmsb_poll(b); kmsb_monitor(b, &m);
        if (!expire) {
            CHECK(D.current_edid_blob == BLOB_EDID_ALT && F.mon_events == ev + 1 && m.generation == g + 1 &&
                  m.connected && m.nmodes == 5 && m.edid_serial == 0x12345678u,
                  "QH-KMS-10g reconnect publishes the captured blob with its modes: serial %08x", m.edid_serial);
        } else {
            CHECK(D.current_edid_blob == BLOB_EDID_ALT && F.mon_events == ev && m.generation == g && !m.connected,
                  "QH-KMS-10h expired captured blob leaves the prior generation intact");
            kmsb_poll(b); kmsb_monitor(b, &m);
            CHECK(F.mon_events == ev + 1 && m.generation == g + 1 && m.connected &&
                  m.edid_serial == 0x12345679u,
                  "QH-KMS-10h next refresh publishes the new blob and its connector snapshot");
        }
        kmsb_free(b);
    }

    for (int invalid = 1; invalid <= 2; invalid++) {
        reset(&P_AMDGPU_DGPU);
        F.have_scan = false;
        b = mkb(); attach(b, "", r, sizeof(r));
        uint64_t g = F.last.generation; int ev = F.mon_events;
        put("sys/class/drm/card7-DP-1/status", "disconnected\n"); D.conn[0].connected = false;
        D.invalid_connector_props = invalid;
        kmsb_poll(b); kmsb_monitor(b, &m);
        CHECK(F.mon_events == ev && m.generation == g && m.connected,
              "QH-KMS-10i invalid connector property arrays/count %d retain the previous snapshot", invalid);
        D.invalid_connector_props = 0;
        kmsb_poll(b); kmsb_monitor(b, &m);
        CHECK(F.mon_events == ev + 1 && m.generation == g + 1 && !m.connected,
              "QH-KMS-10i valid retry after invalid property arrays/count %d publishes once", invalid);
        kmsb_free(b);
    }
}

/* item 7 and the canonical spec of item 5 */
static void qh11_bounds(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[640];
    char line[512] = "attach /dev/dri/card7:DP-1";
    for (int i = 0; i < 15; i++) strcat(line, " copy");
    kmsb_control(b, line, r, sizeof(r));
    CHECK(!strncmp(r, "err too many arguments", 22) && D.opens == 0, "QH-KMS-11b 17 words: refused, no open (%.40s)", r);
    kmsb_control(b, "attach /dev/dri/card7:DP-1 a b c d e f g", r, sizeof(r));
    CHECK(!strncmp(r, "err too many arguments", 22) && D.opens == 0, "QH-KMS-11b 9 words: refused (%.40s)", r);
    kmsb_control(b, "attach /dev/dri/card7:DP-1 follow no-follow", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9) && D.opens == 0, "QH-KMS-11c follow and no-follow together: refused");
    kmsb_control(b, "attach /dev/dri/card7:DP-1 copy copy", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9) && D.opens == 0, "QH-KMS-11c a repeated option: refused");
    kmsb_control(b, "attach /dev/dri/card7:DP-1 gen=5", r, sizeof(r));
    CHECK(!strncmp(r, "err stale", 9) && D.opens == 0, "QH-KMS-11d attach gen=5 while at gen=0: %s", r);
    kmsb_control(b, "attach /dev/dri/card7:DP-1 gen=0", r, sizeof(r));
    CHECK(!strncmp(r, "ok attached", 11), "QH-KMS-11d attach gen=0: %s", r);
    kmsb_control(b, "detach gen=0", r, sizeof(r));
    CHECK(!strncmp(r, "err stale", 9) && kmsb_kms(b), "QH-KMS-11d detach gen=0 while at gen=1: refused, still attached");
    kmsb_control(b, "detach gen=x", r, sizeof(r));
    CHECK(!strncmp(r, "err usage", 9) && kmsb_kms(b), "QH-KMS-11d detach gen=x: usage");
    kmsb_control(b, "detach gen=1", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached", 11) && !kmsb_kms(b), "QH-KMS-11d detach gen=1: %s", r);
    /* bounded replies: a reply buffer shorter than the text */
    char small[32 + 16];
    memset(small, 'Z', sizeof(small));
    kmsb_control(b, "attach /dev/dri/card7:DP-1 follow", small, 32);
    bool intact = true;
    for (int i = 32; i < (int)sizeof(small); i++) intact &= small[i] == 'Z';
    CHECK(intact && strlen(small) == 31 && !strncmp(small, "ok attached card7:DP-1", 22), "QH-KMS-11e a 32-byte reply: "
          "truncated in place (%zu bytes), nothing written past it", strlen(small));
    char tiny[24 + 8]; memset(tiny, 'Z', sizeof(tiny));
    int rc = kmsb_detach(b, tiny, 24);
    intact = true;
    for (int i = 24; i < (int)sizeof(tiny); i++) intact &= tiny[i] == 'Z';
    CHECK(rc >= 0 && intact && strlen(tiny) == 23, "QH-KMS-11e detach into 24 bytes: bounded");
    kmsb_free(b);
    /* a card-only start-time spec reports the connector it drives */
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    kmsb_attach_opts o = { .legacy = true };
    char m[256];
    kmsb_attach(b, "/dev/dri/card7", &o, m, sizeof(m));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(!strcmp(st.spec, "/dev/dri/card7:DP-1") && strstr(st_line(b), "ok attached /dev/dri/card7:DP-1 "),
          "QH-KMS-11f a card-only --kms reports the canonical spec %s", st.spec);
    kmsb_free(b);
}

static void qh12_records(void)
{
    reset(&P_AMDGPU_DGPU);
    kmsb_t *b = mkb();
    char r[512];
    kmsb_record rec = { .size = sizeof(rec) - 1 };
    int rc = kmsb_import(b, &rec, r, sizeof(r));
    CHECK(rc == -EINVAL && strstr(r, "refused") && !kmsb_kms(b), "QH-KMS-12b a record of another size: refused (%s)", r);
    rec = (kmsb_record){ .size = sizeof(rec), .attached = true };
    memset(rec.spec, 'A', sizeof(rec.spec));
    rc = kmsb_import(b, &rec, r, sizeof(r));
    CHECK(rc == -EINVAL && D.opens == 0 && ntrace == 0, "QH-KMS-12c an unterminated spec: refused untouched (%s)", r);
    rec = (kmsb_record){ .size = sizeof(rec), .attached = false };
    snprintf(rec.spec, sizeof(rec.spec), "/dev/dri/card7:DP-1");
    rc = kmsb_import(b, &rec, r, sizeof(r));
    CHECK(rc == -EINVAL && D.opens == 0, "QH-KMS-12d a detached record naming an output: refused (%s)", r);
    CHECK(kmsb_import(b, NULL, r, sizeof(r)) == -EINVAL, "QH-KMS-12d no record: refused");

    rc = attach(b, "copy follow", r, sizeof(r));
    CHECK(rc == 0 && kmsb_kms(b) && D.master_fd >= 0,
          "QH-KMS-12h precondition: an attached destination owns the output (%s)", r);
    kmsb_status before, after;
    kmsb_get_status(b, &before);
    kms_t *owner = kmsb_kms(b);
    int events = F.mon_events, removes = F.sink_removes, opens = D.opens;
    rec = (kmsb_record){ .size = sizeof(rec) };
    rc = kmsb_import(b, &rec, r, sizeof(r));
    CHECK(rc == -EALREADY && strstr(r, "already attached"),
          "QH-KMS-12h a detached record cannot claim an occupied destination is detached: rc %d, %s", rc, r);
    kmsb_get_status(b, &after);
    CHECK(kmsb_kms(b) == owner && after.attached && after.generation == before.generation &&
          !strcmp(after.spec, before.spec) && after.opts.copy == before.opts.copy &&
          after.opts.follow == before.opts.follow && after.opts.take_console == before.opts.take_console &&
          after.opts.legacy == before.opts.legacy && F.mon_events == events && F.sink_removes == removes &&
          D.opens == opens && D.master_fd >= 0,
          "QH-KMS-12h the occupied binding, options, generation and callbacks stay unchanged");
    rec.attached = true;
    snprintf(rec.spec, sizeof(rec.spec), "%s", before.spec);
    rc = kmsb_import(b, &rec, r, sizeof(r));
    CHECK(rc == -EALREADY && kmsb_kms(b) == owner && strstr(r, "already attached"),
          "QH-KMS-12h an attached record retains the existing occupied-destination refusal: rc %d, %s", rc, r);
    kmsb_free(b);
}

/* item 1: the card is the device; the saved policy replays strictly */
static void qh14_card_identity(void)
{
    char r[512], m[512];
    /* the path's device number is 226:1: its sysfs name is card1, which has no DP-1 */
    reset(&P_AMDGPU_DGPU);
    D.rdev_path = makedev(226, 1);
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "card1-DP-1") && D.opens == 0 && D.path_opens == 1 && D.path_closes == 1 && D.path_fd < 0,
          "QH-KMS-14a /dev/dri/card7 that is 226:1: card1's missing connector refuses, path handle closed (%s)", r);
    kmsb_free(b);
    /* a console on card1's fbdev while the path says card7: refused for the device's console */
    reset(&P_AMDGPU_DGPU);
    D.rdev_path = makedev(226, 1);
    put("sys/class/drm/card1-DP-1/status", "connected\n");
    put("sys/class/drm/card1/device/graphics/fb2", NULL);
    D.con2fb[1] = 2;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "fb2 of card1") && D.opens == 0 && D.path_opens == 1 && D.path_closes == 1 && D.path_fd < 0,
          "QH-KMS-14a the console of the device behind the path refuses, path handle closed (%s)", r);
    kmsb_free(b);
    /* a render node */
    reset(&P_AMDGPU_DGPU);
    b = mkb();
    kmsb_control(b, "attach /dev/dri/renderD128:DP-1", r, sizeof(r));
    CHECK(!strncmp(r, "err", 3) && strstr(r, "not a primary card node") && D.opens == 0, "QH-KMS-14b a render node: %s", r);
    kmsb_control(b, "attach /dev/dri/card9:DP-1", r, sizeof(r));
    CHECK(!strncmp(r, "err", 3) && D.opens == 0, "QH-KMS-14b a path that does not exist: %s", r);
    kmsb_free(b);
    /* A pathname switches to another card after its policy probe.  Opening it must not even briefly make the
     * replacement card master: fstat after open alone is too late.  The original node may safely be used. */
    reset(&P_AMDGPU_DGPU);
    D.rdev_open = makedev(226, 1);
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(D.wrong_master_opens == 0, "QH-KMS-14c a replacement card never becomes master, even briefly (wrong=%d)",
          D.wrong_master_opens);
    CHECK(rc == 0 && D.active_rdev == D.rdev_path && D.opens == 1 && D.path_opens == D.path_closes,
          "QH-KMS-14c the qualified original card attaches and its path handle is released (%s)", r);
    kmsb_free(b);
    CHECK(nothing_held() && D.path_fd < 0, "QH-KMS-14c detach releases master and both kinds of fd");
    /* Preserve the pre-existing post-open fstat guard even if the opened device reports another rdev.  This double
     * checks refusal and release; it cannot prove that a re-registered device did not briefly acquire master. */
    reset(&P_AMDGPU_DGPU);
    D.rdev_open = D.forced_open_rdev = makedev(226, 1);
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "not the probed device") && D.opens == 1 && nothing_held() && D.path_fd < 0 &&
          D.path_opens == D.path_closes && tr_count("setmaster") == 0 && tr_count("setcrtc") == 0,
          "QH-KMS-14c an opened rdev mismatch is refused and both handles are released (%s)", r);
    kmsb_free(b);
    /* Unavailable procfd must refuse before any master-capable open and release the path handle. */
    reset(&P_AMDGPU_DGPU);
    D.fail_proc_open = 1;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && D.opens == 0 && D.wrong_master_opens == 0 && D.path_opens == 1 && D.path_closes == 1 &&
          D.path_fd < 0 && nothing_held(), "QH-KMS-14g failed procfd reopen refuses without ownership or fd leak (%s)", r);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    D.fail_path_open = 1;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && D.opens == 0 && D.path_opens == 0 && D.path_fd < 0 && nothing_held(),
          "QH-KMS-14i failed path handle open refuses without master (%s)", r);
    kmsb_free(b);
    reset(&P_AMDGPU_DGPU);
    D.fail_path_fstat = 1;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && D.opens == 0 && D.path_opens == 1 && D.path_closes == 1 && D.path_fd < 0 && nothing_held(),
          "QH-KMS-14j failed path handle fstat refuses and closes the handle (%s)", r);
    kmsb_free(b);
    /* --kms-policy */
    kmsb_attach_opts o = { .legacy = true };
    CHECK(kmsb_policy_parse("strict,follow,take-console", &o) == 0 && !o.legacy && o.follow && o.take_console,
          "QH-KMS-14d policy strict,follow,take-console");
    const char *bad[] = { "follow", "strict,bogus", "strict,follow,no-follow", "strict,copy", "", "strict,,follow",
                          "strict,strict" };
    int nbad = 0;
    for (int i = 0; i < 7; i++) { kmsb_attach_opts t = { .legacy = true }; nbad += kmsb_policy_parse(bad[i], &t) == -EINVAL && t.legacy; }
    CHECK(nbad == 7, "QH-KMS-14d 7 bad policies refused, the options untouched (%d)", nbad);
    /* a cold replay of a strict saved attachment: the runtime refusals hold; take-console comes from the saved policy */
    reset(&P_AMDGPU_APU);
    D.con2fb[1] = 1;                                        /* the console is on card7 */
    b = mkb();
    o = (kmsb_attach_opts){ .legacy = true };
    kmsb_policy_parse("strict,no-follow", &o);
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &o, m, sizeof(m));
    CHECK(rc == -EBUSY && strstr(m, "console") && D.opens == 0, "QH-KMS-14e strict cold replay on a console card: refused "
          "before open (%s)", m);
    o = (kmsb_attach_opts){ .legacy = true };
    kmsb_policy_parse("strict,take-console", &o);
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &o, m, sizeof(m));
    CHECK(rc == 0 && strstr(st_line(b), "take_console=1") && strstr(st_line(b), "legacy=0"),
          "QH-KMS-14e strict,take-console replays: %s", m);
    kmsb_free(b);
    /* follow saved: refused before the plugin can take ui_info, retried after its setup */
    reset(&P_AMDGPU_DGPU);
    F.ui_ret = -ENOTSUP;
    F.have_scan = false;
    b = mkb();
    o = (kmsb_attach_opts){ .legacy = true };
    kmsb_policy_parse("strict,follow", &o);
    rc = kmsb_attach(b, "/dev/dri/card7:DP-1", &o, m, sizeof(m));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(rc == 0 && st.opts.follow && !st.size_owner, "QH-KMS-14f cold strict follow before the plugin: attached, size "
          "free (%s)", m);
    F.ui_ret = 0;
    rc = kmsb_follow_retry(b, m, sizeof(m));
    kmsb_get_status(b, &st);
    CHECK(rc == 0 && st.size_owner && F.ui_calls == 2 && F.ui_mhz == 60000, "QH-KMS-14f retried after setup: the monitor "
          "owns the size (%s)", m);
    CHECK(kmsb_follow_retry(b, m, sizeof(m)) == 0 && F.ui_calls == 2, "QH-KMS-14f a further retry asks nothing");
    kmsb_free(b);
}

/* Linux O_PATH + procfd identity is exercised on the real filesystem, without opening a DRM device. */
static void qh14_alias_reply(void)
{
    reset(&P_AMDGPU_DGPU);
    D.rdev_path = makedev(226, 1); /* /dev/dri/card7 is a second name for the real card1 device */
    put("sys/class/drm/card1-DP-1/status", "connected\n");
    put("sys/class/drm/card1/device/graphics/fb2", NULL);
    kmsb_t *b = mkb();
    char r[640];
    int rc = attach(b, "", r, sizeof(r));
    kmsb_status st; kmsb_get_status(b, &st);
    CHECK(rc == 0 && D.active_rdev == makedev(226, 1) && !strcmp(F.last.card, "card1") &&
          !strcmp(F.last.connector, "DP-1") && !strcmp(st.spec, "/dev/dri/card7:DP-1"),
          "QH-KMS-14k alias binds the probed actual card1 and stores the admitted card7 path (%s)", r);
    CHECK(!strncmp(r, "ok attached card7:DP-1 ", strlen("ok attached card7:DP-1 ")),
          "QH-KMS-14k attach reply names the admitted path (%s)", r);
    CHECK(pve_client_accepts("tests/pve/alias_reply_driver.py", NULL, r, "SAVED 145 pvg0 /dev/dri/card7:DP-1\n", true),
          "QH-KMS-14k PVE accepts the actual reply and saves the admitted VM, device and output once");
    kmsb_control(b, "detach", r, sizeof(r));
    CHECK(!strncmp(r, "ok detached card7:DP-1", strlen("ok detached card7:DP-1")) && nothing_held(),
          "QH-KMS-14k detach names the admitted path and releases the actual device (%s)", r);
    kmsb_free(b);
}

static void qh14_procfd_identity(void)
{
    char name[384], old[400] = "", proc[64], byte = 0;
    int made = -1, pin = -1, replacement = -1, reopened = -1;
    bool ok = false;
    snprintf(name, sizeof(name), "%s/procfd-XXXXXX", sysroot);
    made = mkstemp(name);
    if (made < 0 || write(made, "A", 1) != 1) goto out;
    close(made); made = -1;
    pin = open(name, O_PATH | O_CLOEXEC);
    if (pin < 0) goto out;
    snprintf(old, sizeof(old), "%s.old", name);
    if (rename(name, old) || unlink(old)) goto out;
    replacement = open(name, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (replacement < 0 || write(replacement, "B", 1) != 1) goto out;
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", pin);
    reopened = open(proc, O_RDONLY | O_CLOEXEC);
    if (reopened < 0 || read(reopened, &byte, 1) != 1) goto out;
    struct stat pinned_st, reopened_st;
    ok = byte == 'A' && fstat(pin, &pinned_st) == 0 && fstat(reopened, &reopened_st) == 0 &&
         pinned_st.st_dev == reopened_st.st_dev && pinned_st.st_ino == reopened_st.st_ino;
out:
    if (made >= 0) close(made);
    if (pin >= 0) close(pin);
    if (replacement >= 0) close(replacement);
    if (reopened >= 0) close(reopened);
    unlink(name);
    if (old[0]) unlink(old);
    CHECK(ok, "QH-KMS-14h procfd reopens the unlinked pinned inode after pathname replacement");
}

/* item 2: the CRTC inventory and the exact route back */
static void qh15_crtc_route(void)
{
    char r[512];
    /* (a) another connector or its encoder cannot be read */
    for (int i = 0; i < 2; i++) {
        reset(&P_AMDGPU_DGPU);
        if (i == 0) { D.fail_conn_id = CONN_DP2; D.fail_conn_n = -1; } else D.fail_enc_id = ENC_DP2;
        kmsb_t *b = mkb();
        int rc = attach(b, "", r, sizeof(r));
        CHECK(rc < 0 && strstr(r, "cannot be read") && tr_count("setcrtc") == 0 && nothing_held() &&
              D.dpms == DRM_MODE_DPMS_OFF, "QH-KMS-15a the %s of DP-2 cannot be read: refused, nothing changed (%s)",
              i ? "encoder" : "connector", r);
        kmsb_free(b);
    }
    /* (b) 33 more connectors: 32 clones of DP-2 on CRTC0, the 33rd lit on CRTC1 */
    reset(&P_AMDGPU_DGPU);
    for (int i = 3; i < 3 + 33; i++) {
        D.conn[i] = (tconn_t){ 200u + (uint32_t)i, DRM_MODE_CONNECTOR_VIRTUAL, (uint32_t)i, 0, enc_of(i), true, 0, 0, 1, { { 0 } } };
        D.conn[i].modes[0] = mode(128, 96, 60, DRM_MODE_TYPE_PREFERRED, 0);
        D.enc_possible[i] = 0x3;
        uint32_t c = i < 3 + 32 ? CRTC0 : CRTC1;
        D.enc_crtc[i] = c;
        D.crtc_conns[crtc_index(c)][D.crtc_nconns[crtc_index(c)]++] = D.conn[i].id;
    }
    D.nconn = 36;
    D.crtc_fb[1] = CONSOLE_FB; D.crtc_valid[1] = true; D.crtc_mode[1] = D.conn[35].modes[0];
    kmsb_t *b = mkb();
    int rc = attach(b, "", r, sizeof(r));
    CHECK(rc < 0 && strstr(r, "no free CRTC") && tr_count("setcrtc") == 0 && D.crtc_fb[1] == CONSOLE_FB,
          "QH-KMS-15b 33 clones on CRTC0 and one connector on CRTC1: both occupied, refused (%.120s)", r);
    kmsb_free(b);
    /* (c) DP-1 is a clone of DP-2 on CRTC0: the free CRTC1 is used; detach puts both back on CRTC0 */
    reset(&P_AMDGPU_DGPU);
    D.enc_crtc[0] = CRTC0; D.crtc_conns[0][D.crtc_nconns[0]++] = CONN_DP1;
    D.dpms = DRM_MODE_DPMS_STANDBY;
    b = mkb();
    rc = attach(b, "", r, sizeof(r));
    CHECK(rc == 0 && crtc_has(1, CONN_DP1) && !crtc_has(0, CONN_DP1) && crtc_has(0, CONN_DP2) && D.dpms == DRM_MODE_DPMS_ON,
          "QH-KMS-15c clone DP-1 of DP-2 on CRTC0: attached on CRTC1, DP-2 stays on CRTC0, DPMS on (%s)", r);
    char m[512]; int mark = ntrace;
    rc = kmsb_detach(b, m, sizeof(m));
    int ioff = tr_first("setcrtc 52 fb 0", mark), ion = tr_first("setcrtc 51 fb 777", mark);
    CHECK(rc == 0 && ioff >= 0 && ion > ioff && crtc_has(0, CONN_DP1) && crtc_has(0, CONN_DP2) && D.crtc_nconns[0] == 2 &&
          D.crtc_fb[0] == CONSOLE_FB && D.crtc_mode[0].hdisplay == 128 && !D.crtc_valid[1] && D.crtc_nconns[1] == 0,
          "QH-KMS-15c detach: CRTC1 off, then CRTC0 = console fb, 128x96, {DP-1, DP-2} again (%s)", m);
    CHECK(D.dpms == DRM_MODE_DPMS_STANDBY && tr_first("dpms 1", mark) > ion, "QH-KMS-15d DPMS back to standby after the "
          "route (%llu)", (unsigned long long)D.dpms);
    kmsb_free(b);
    /* (e) DP-1 alone on its own CRTC1 (lit by the console): taken and given back */
    reset(&P_AMDGPU_DGPU);
    D.enc_crtc[0] = CRTC1; D.crtc_conns[1][0] = CONN_DP1; D.crtc_nconns[1] = 1;
    D.crtc_fb[1] = CONSOLE_FB; D.crtc_valid[1] = true; D.crtc_mode[1] = D.conn[0].modes[0];
    b = mkb();
    attach(b, "", r, sizeof(r));
    CHECK(crtc_has(1, CONN_DP1) && D.crtc_fb[1] != CONSOLE_FB, "QH-KMS-15e DP-1 on its own CRTC1: taken (%s)", r);
    kmsb_detach(b, m, sizeof(m));
    CHECK(crtc_has(1, CONN_DP1) && D.crtc_fb[1] == CONSOLE_FB && D.crtc_mode[1].hdisplay == 96 && crtc_has(0, CONN_DP2),
          "QH-KMS-15e detach: CRTC1 = console fb with DP-1 again");
    kmsb_free(b);
    /* (f) an encoder mask bit past the CRTC count is not an index */
    reset(&P_AMDGPU_DGPU);
    D.enc_possible[0] = 0x80000002u;
    b = mkb();
    CHECK(attach(b, "", r, sizeof(r)) == 0 && crtc_has(1, CONN_DP1), "QH-KMS-15f possible_crtcs 0x80000002: CRTC1 (%s)", r);
    kmsb_free(b);
}

int main(int argc, char **argv)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    D.memfd = memfd_create("kms-attach-test", MFD_CLOEXEC);
    if (D.memfd < 0 || ftruncate(D.memfd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); return 2; }
    D.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, D.memfd, 0);
    snprintf(sysroot, sizeof(sysroot), "/tmp/kms-attach-test-%d", getpid());
    const char *t = getenv("TMPDIR");
    if (t && *t) snprintf(sysroot, sizeof(sysroot), "%s/kms-attach-test-%d", t, getpid());
    qh01(); qh02(); qh03(); qh04(); qh05(); qh06(); qh07(); qh07_visible_result(); qh08(); qh09(); qh09_zc_refusal_errno(); qh10(); qh11(); qh12(); qh12_export_outcomes(); qh13();
    qh01_setup_failures(); qh03_degraded(); qh_strict_dpms_admission(); qh_dpms_after_modeset(); qh06_follow_outcomes(); qh08_unknown_console(); qh08_enumeration_errors(); qh10_refresh_failure(); qh10_edid_identity();
    qh11_bounds(); qh12_records(); qh14_card_identity(); qh14_alias_reply(); qh14_procfd_identity(); qh15_crtc_route(); qh_operation_identity();
    rm_rf(sysroot);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
