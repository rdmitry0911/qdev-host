/* kms-lessee-test - L118 U6b-2 DISP-SLOT-SCANOUT-01 at the sink: kms-sink.c on a DRM lessee's fd (kms_open_lessee).
 *
 * The production kms-sink.c with the DRM doubles of tools/kms-cursor-test.c (included below), plus a model of the
 * lessee's view of the device (its GETRESOURCES), of the master-only ioctls' file, of SET_MASTER / DROP_MASTER, of
 * RmFB of a scanned fb, of PRIME export, and of the CPU-access brackets on dma-bufs (content hashes of the dumb buffers
 * at every bracket and commit).  No DRM device, lease, GPU or guest is used: boundary doubles, not panel or E2E
 * evidence.
 *
 * Contract sources (the oracle; not derived from kms-sink.c):
 *   - Linux drm_mode_config.c drm_mode_getresources: a lessee's GETRESOURCES lists only the connectors and CRTCs its
 *     lease holds (drm_lease_held); drm_lease.c drm_lease_filter_crtcs maps a possible_crtcs mask to the lessee's CRTC
 *     list; drm_lease.c fill_object_idr adds a leased CRTC's own primary and cursor planes (the lease of qdev-host U5
 *     kms_lease: the connector and one CRTC); drm_crtc.c drm_mode_setcrtc -> drm_crtc_find with the lease filter: a CRTC
 *     outside the lease is ENOENT for a lessee;
 *   - drm_auth.c drm_setmaster_ioctl / drm_dropmaster_ioctl: EINVAL for a lessee (its master has a lessor); a lessee is
 *     current master only while its lessor is (drm_is_current_master), and the master-only ioctls (SETCRTC, PAGE_FLIP,
 *     CURSOR) are then admitted on the lessee's own file (drm_ioctl.c DRM_MASTER);
 *   - the dma-buf CPU-access rule (include/uapi/linux/dma-buf.h DMA_BUF_IOCTL_SYNC, Documentation/driver-api/dma-buf.rst
 *     "CPU Access to DMA Buffer Objects"): SYNC_START before the first CPU access, SYNC_END after the last; lane L123
 *     KMS-ZC-CACHE-01 R2 (qdev-host 67e0b33, coordinator 2026-12-07): the bracket is the WRITER's - each CPU write of a
 *     scanout buffer lies inside a START | WRITE .. END | WRITE that ends before the buffer is published or committed.
 *     A zero-copy slot is written and bracketed by its producer (the plugin), so the sink issues no sync for it; the
 *     lessee sink's own CPU writes into its dumb buffers (the copy path's frames, the cursor plane's images) are
 *     bracketed by the sink on a dma-buf of that buffer (drm_prime.c: PRIME_HANDLE_TO_FD exports a GEM handle);
 *   - drm.h DRM_IOCTL_MODE_RMFB: removing an fb a CRTC scans disables it, an implicit off the caller did not ask for
 *     (qdev-host U5 R3: no acknowledged disable);
 *   - the U6b-2 brief (coordinator 2026-12-07): the lessee sink uses the given fd, never takes or drops master, uses the
 *     leased connector and CRTC and their planes, scans out by the copy and the zero-copy paths, turns the scanout off;
 *     the fd is the lease holder's, closed by it only after its CRTC off.
 * The bracket oracle: a dumb buffer's content hash is taken at each END on one of its dma-bufs (its last bracketed
 * state; zero at creation).  A START that finds another hash, or a commit (SETCRTC / PAGE_FLIP of its fb, SetCursor2
 * of a cursor buffer) that finds another hash or an open bracket, saw a CPU write outside a bracket.  (A write that leaves
 * the content unchanged is invisible to it: the fixture frames differ from each other.)
 *
 *   KL-01 open from the lessee fd: the fd kept as the sink's file, the lease's one connector and the given (or the one)
 *         CRTC; a CRTC or connector the lease does not list, or two connectors without an id, fail the open; no
 *         SET_MASTER / DROP_MASTER; GETRESOURCES on the lessee's fd only
 *   KL-02 copy scanout on the leased CRTC: the frame centered in the preferred mode, a damage update flipped; every
 *         master-only call on the lessee's fd, none on another CRTC
 *   KL-03 zero-copy on the leased CRTC: the first SETCRTC and every slot flip commit the producer's slot; the sink
 *         issues no DMA_BUF_IOCTL_SYNC on a slot import (the producer brackets its own writes)
 *   KL-09 the copy path's writer bracket: every CPU write of the sink into its frame and cursor buffers (the first
 *         frame, damage updates, the black fill of the off, the cursor image) lies inside START | WRITE .. END | WRITE
 *         on a dma-buf exported from that buffer on the lessee's fd, ended before the commit that scans it
 *   KL-04 scanout off: zero-copy - the CRTC off and the imports released; copy - the CRTC off and no frame buffer kept
 *         (L178), and refused: the mode stays lit, black
 *   KL-05 the guest cursor on the leased CRTC's cursor plane
 *   KL-06 close (copy, zero-copy): the CRTC put off on the lessee's fd before any fb it scans is removed, the frame
 *         buffers and imports released, the lessee's fd left open, no SET_MASTER / DROP_MASTER
 *   KL-07 take is a no-op (no SET_MASTER), release and lease refused (-EPERM) and change nothing
 *   KL-08 close with the CRTC off refused (EACCES: the lease already lost): logged, the close completes, the fd open
 *   L177 KMS-NOPROBE-01 (FIX_CANDIDATE D1-RECV-FORCED-PROBE-PER-FRAME, /srv/project/_l177, 2026-12-24; R2 after the
 *   audit REWORK 20261224T182926Z: the lessee sink only - the owner sink keeps its probe, kms-panel-test.c KP-14):
 *   the lessee sink's frames pick their mode from the connector's current state and never force a connector probe.
 *   Oracle (not kms-sink.c): the reference presents a frame without touching the display configuration (QEMU
 *   apple-gfx.m / host-lc PGDisplay change modes only on a guest mode set or a host display change; L152 section 2);
 *   the lessee's list is refreshed at every lease (disp-follow probe, kms_open_lessee: forced, the lessee being current
 *   master while its lessor is).  Linux drm_connector.c drm_mode_getconnector: count_modes 0 from the current master
 *   runs fill_modes (the forced probe, libdrm drmModeGetConnector); drmModeGetConnectorCurrent reads connector->status
 *   and connector->modes without it.  The doubles count both forms (kms-cursor-test.c kct_connector_state); a case that
 *   changes t_modes plays the probe that refreshed the kernel's list.
 *   NP-01 copied scanouts, the same geometry repeated, then a change: no forced probe; each scanout reads the current
 *         state; the centred preferred mode, then the exact mode, with the guest frame on screen
 *   NP-02 zero-copy: the first slot's mode set, slot flips of the same geometry, then a geometry change: the same
 *   NP-03 the kernel's list changed (another monitor, as the probe left it): the next scanout takes its exact mode, a
 *         size it lacks its preferred mode centred; no forced probe
 *   KL-10 the D1 receiver's sink as qdev-disp opens it - after the open (its probe is the lease's, not the frame path's),
 *         copied scanouts, zero-copy slot flips and a geometry change in one sequence force no connector probe
 *   (0 modes / no connector: kms-preferred-fallback-test PREF-08 - the acknowledged mode is kept, as before)
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>

/* ------------------------------------------------------------------ the lessee's kernel view (the oracle's state) */
#define KL_CONN 2u
#define KL_CRTC 37u                       /* kms-cursor-test.c's CRTC: its doubles model this one */
#define KL_PAGES 1024                     /* the guest memfd's 4 KiB pages (kms-cursor-test.c zmem: 1 MiB) */
static struct {
    int lfd;                              /* the lessee's fd */
    int nconn;                            /* connectors the lessee's GETRESOURCES lists (1; 2 for KL-01) */
    int foreign;                          /* master-only ioctls on another file */
    int set_master, drop_master;
    int getres, getres_foreign;
    int other_crtc;                       /* SETCRTC on a CRTC outside the lease */
    int offs;                             /* acknowledged SETCRTC fb 0 on the leased CRTC */
    int rmfb_scanned;                     /* RmFB of the fb the CRTC scans (an implicit off) */
    /* zero-copy: which memfd range each slot import holds (UDMABUF_CREATE -> its dma-buf fd -> PRIME handle) */
    struct { int fd; uint64_t off, len; } buf[128]; int nbuf;
    struct { uint32_t handle; uint64_t off, len; } gem[128]; int ngem;
    int zc_commits, slot_syncs;           /* zero-copy commits; DMA_BUF_IOCTL_SYNC on a slot import (the sink's: none) */
    /* the sink's own dumb buffers: dma-buf exports and the CPU-access brackets on them (by content hash) */
    struct { int fd; uint32_t handle; } exp[256]; int nexp;
    int exports, exports_foreign;         /* PRIME exports; on another file than the lessee's */
    bool open[64];                        /* a bracket is open on a dma-buf of this handle */
    bool known[64]; uint32_t clean[64];   /* the content hash at its last END (zero content before the first) */
    int starts, ends, unbracketed;        /* SYNC_START / SYNC_END (WRITE) on dumb dma-bufs; END without START, nested */
    int dumb_commits, outside, open_at_commit;   /* commits of a dumb buffer; writes outside a bracket seen; ... */
    char first_outside[160];
} L;
static int kl_master(int fd, const char *op);
static int kl_set_master(int fd) { L.set_master++; return EINVAL; }      /* drm_setmaster_ioctl: a lessee */
static int kl_drop_master(int fd) { L.drop_master++; return EINVAL; }    /* drm_dropmaster_ioctl: a lessee */
static int kl_other_crtc(int fd, uint32_t crtc, uint32_t fb) { L.other_crtc++; errno = ENOENT; return -ENOENT; }
static int kl_buf_of(int fd)
{
    for (int i = L.nbuf - 1; i >= 0; i--) if (L.buf[i].fd == fd) return i;
    return -1;
}
static void kl_udmabuf(int fd, const struct udmabuf_create *c)
{
    if (L.nbuf < 128) { L.buf[L.nbuf].fd = fd; L.buf[L.nbuf].off = c->offset; L.buf[L.nbuf].len = c->size; L.nbuf++; }
}
static void kl_prime(int prime, uint32_t handle)
{
    int b = kl_buf_of(prime);
    if (b >= 0 && L.ngem < 128) { L.gem[L.ngem].handle = handle; L.gem[L.ngem].off = L.buf[b].off;
                                  L.gem[L.ngem].len = L.buf[b].len; L.ngem++; }
}
static bool kl_ioctl(int fd, unsigned long req, void *arg, int *r);   /* after the include: it reads the buffers */
static void kl_commit_dumb(uint32_t handle, const char *what);
static void kl_commit(uint32_t fb)    /* a commit that makes the display read fb */
{
    if (fb >= 2000 && fb < 3000) L.zc_commits++;                       /* a zero-copy slot (2000 + handle) */
    else if (fb > 1000 && fb < 1064) kl_commit_dumb(fb - 1000, "commit of a frame buffer");   /* dumb: 1000 + handle */
}
static void kl_setcrtc(uint32_t fb) { if (!fb) L.offs++; kl_commit(fb); }
static unsigned kl_flip_delay_ms;      /* L177 D1-RECV-STATS DR-10c: the flip ioctl takes this long (0: no delay) */
static int kl_flip(uint32_t fb) { if (kl_flip_delay_ms) usleep(kl_flip_delay_ms * 1000u); kl_commit(fb); return 0; }
int kl_rmfb(int fd, uint32_t id);
#define drmModeGetResources t_drmModeGetResources
#define drmPrimeHandleToFD t_drmPrimeHandleToFD
#define KCT_MASTER_HOOK(fd, op) kl_master(fd, op)
#define KCT_SET_MASTER_HOOK(fd) kl_set_master(fd)
#define KCT_DROP_MASTER_HOOK(fd) kl_drop_master(fd)
#define KCT_OTHER_CRTC_HOOK(fd, crtc, fb) kl_other_crtc(fd, crtc, fb)
#define KCT_SETCRTC_HOOK(fb, m) kl_setcrtc(fb)
#define KCT_FLIP_HOOK(fb) kl_flip(fb)
#define KCT_UDMABUF_HOOK(fd, c) kl_udmabuf(fd, c)
#define KCT_PRIME_HOOK(prime, h) kl_prime(prime, h)
#define KCT_IOCTL_HOOK(fd, req, arg, r) kl_ioctl(fd, req, arg, r)
#define KCT_RMFB_WRAP kl_rmfb
#define main unrun_kms_cursor_main
#include "kms-cursor-test.c"
#undef main

int kl_rmfb(int fd, uint32_t id)
{
    if (id && id == T.scan_fb) L.rmfb_scanned++;
    return t_drmModeRmFB(fd, id);
}
/* ---- the bracket oracle on the sink's dumb buffers (handles of T.mem; content hash: kms-cursor-test.c bo_sum) */
static uint32_t kl_clean(uint32_t h)      /* the hash at its last END; before any, of the zeroed buffer */
{
    if (h >= 64) return 0;
    if (!L.known[h]) {
        uint32_t z = 2166136261u;
        for (size_t i = 0; i < (size_t)T.bpitch[h] * T.bh[h]; i++) z = (z ^ 0) * 16777619u;
        L.clean[h] = z; L.known[h] = true;
    }
    return L.clean[h];
}
static void kl_outside(uint32_t h, const char *what)
{
    if (!L.outside++) snprintf(L.first_outside, sizeof(L.first_outside), "%s (handle %u, %ux%u)", what, h, T.bw[h], T.bh[h]);
}
static void kl_commit_dumb(uint32_t h, const char *what)
{
    if (h >= 64) return;
    L.dumb_commits++;
    if (L.open[h]) L.open_at_commit++;
    if (bo_sum(h) != kl_clean(h)) kl_outside(h, what);
}
/* PRIME_HANDLE_TO_FD (drm_prime.c): a dma-buf of the GEM handle; a dup of the device memory stands in for it */
int t_drmPrimeHandleToFD(int fd, uint32_t handle, uint32_t flags, int *prime)
{
    L.exports++;
    if (fd != L.lfd) L.exports_foreign++;
    int d = dup(T.fd);
    if (d < 0) return -errno;
    if (L.nexp < 256) { L.exp[L.nexp].fd = d; L.exp[L.nexp].handle = handle; L.nexp++; }
    *prime = d;
    return 0;
}
static int kl_exp_of(int fd)
{
    for (int i = L.nexp - 1; i >= 0; i--) if (L.exp[i].fd == fd) return i;
    return -1;
}
static bool kl_ioctl(int fd, unsigned long req, void *arg, int *r)
{
    if (req != DMA_BUF_IOCTL_SYNC) return false;
    const struct dma_buf_sync *s = arg;
    *r = 0;
    int e = kl_exp_of(fd);
    if (e < 0) {                          /* not a dumb buffer's export: a slot import, or unknown */
        if (kl_buf_of(fd) >= 0) L.slot_syncs++;
        else { errno = EBADF; *r = -1; }
        return true;
    }
    uint32_t h = L.exp[e].handle;
    if (h >= 64) return true;
    if (s->flags & DMA_BUF_SYNC_END) {
        L.ends++;
        if (!L.open[h]) { L.unbracketed++; return true; }
        L.open[h] = false;
        L.clean[h] = bo_sum(h); L.known[h] = true;
    } else {
        L.starts++;
        if (L.open[h]) L.unbracketed++;
        if (bo_sum(h) != kl_clean(h)) kl_outside(h, "write before its START");
        L.open[h] = true;
    }
    return true;
}
/* the master-only ioctls: on the lessee's file; a cursor commit reads the cursor buffers */
static int kl_master(int fd, const char *op)
{
    if (fd != L.lfd) L.foreign++;
    if (!strcmp(op, "cursor"))
        for (uint32_t h = 1; h <= T.next_handle && h < 64; h++)
            if (T.bw[h] == T.capw && T.bh[h] == T.caph && !T.destroyed[h]) kl_commit_dumb(h, "SetCursor2 of a cursor buffer");
    return 0;
}
/* a lessee's GETRESOURCES: its leased connector(s) and its one CRTC (libdrm frees with drmFree = free) */
drmModeResPtr t_drmModeGetResources(int fd)
{
    L.getres++;
    if (fd != L.lfd) L.getres_foreign++;
    drmModeResPtr r = calloc(1, sizeof(*r));
    r->count_connectors = L.nconn; r->connectors = calloc(2, sizeof(uint32_t));
    r->connectors[0] = KL_CONN; r->connectors[1] = KL_CONN + 1;
    r->count_crtcs = 1; r->crtcs = calloc(1, sizeof(uint32_t)); r->crtcs[0] = KL_CRTC;
    return r;
}

/* ------------------------------------------------------------------ fixture */
/* the device memory (T.fd, a memfd the doubles map) and the lessee's fd: the memfd itself, or (KCT_DEVICE_MEMORY, a
 * test with a real main loop) the read end of a pipe that never polls readable */
static int kl_pipe[2] = { -1, -1 };
static void kl_device(bool pipe_fd)
{
    memset(&T, 0, sizeof(T));
    memset(&L, 0, sizeof(L));
    T.capw = T.caph = 64; T.ack_w = MW; T.ack_h = MH;
    T.fd = memfd_create("kms-lessee-test-device", MFD_CLOEXEC);
    if (T.fd < 0 || ftruncate(T.fd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); exit(2); }
    T.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, T.fd, 0);
    if (T.mem == MAP_FAILED) { perror("mmap"); exit(2); }
    L.lfd = T.fd;
    if (pipe_fd) {
        if (pipe2(kl_pipe, O_CLOEXEC) < 0) { perror("pipe"); exit(2); }
        L.lfd = kl_pipe[0];
    }
    L.nconn = 1;
    t_modes[0] = mode_of(MW, MH, true); t_modes[1] = mode_of(48, 32, false); t_nmodes = 2;   /* 96x64 preferred */
    SW = 64; SH = 48; fill_src(0);
    if (zmem < 0) {
        zmem = memfd_create("kms-lessee-test-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (zmem < 0 || ftruncate(zmem, 1 << 20) < 0) { perror("guest memfd"); exit(2); }
    }
}
static kms_t *kl_open(bool pipe_fd)
{
    kl_device(pipe_fd);
    kms_t *k = kms_open_lessee(L.lfd, 0, KL_CRTC, false);
    T.k = k;
    return k;
}
/* RED only (no kms_open_lessee yet): a sink built by hand on the lessee's fd as kms_open_standby's caller would see
 * it, so a case can still run its oracle against the existing paths */
static __attribute__((unused)) kms_t *kl_manual(void)
{
    kms_t *k = g_new0(kms_t, 1);
    k->fd = L.lfd; k->zc_memfd = -1; k->zc_dmabuf = -1; k->allow_zc = true;
    k->crtc_id = KL_CRTC; k->conn_id = KL_CONN; snprintf(k->conn_name, sizeof(k->conn_name), "HDMI-A-1");
    k->mode.hdisplay = MW; k->mode.vdisplay = MH; k->mode.vrefresh = 60;
    T.k = k;
    return k;
}
static __attribute__((unused)) bool kl_fd_open(void) { return fcntl(L.lfd, F_GETFD) != -1; }
static void kl_done(kms_t *k)
{
    T.k = NULL;
    if (k) kms_close(k);
    if (kl_pipe[0] >= 0) { close(kl_pipe[0]); close(kl_pipe[1]); kl_pipe[0] = kl_pipe[1] = -1; }
    close(T.fd);                          /* the lessee sink never closes it: the lease holder does */
    munmap(T.mem, (size_t)SLOT * NSLOT);
}
/* the producer published a new frame in slot off of the guest memfd (its own write and bracket, KMS-ZC-CACHE-01 R2:
 * outside the sink's contract) */
static __attribute__((unused)) void kl_frame(kms_t *k, uint32_t off)
{
    scan(k, 48, 32, true, zmem, off);
}

#ifndef KL_LIB
/* ------------------------------------------------------------------ cases */
static void test_open(void)
{
    kms_t *k = kl_open(false);
    CHECK(k && k->fd == L.lfd && k->crtc_id == KL_CRTC && k->conn_id == KL_CONN && k->crtc_index == 0 && !k->standby,
          "KL-01 open: the lessee's fd (%d), CRTC %u, connector %u", k ? k->fd : -1, k ? k->crtc_id : 0,
          k ? k->conn_id : 0);
    CHECK(k && L.set_master == 0 && L.drop_master == 0 && L.getres >= 1 && L.getres_foreign == 0 && kms_is_owner(k),
          "KL-01 no SET_MASTER (%d) / DROP_MASTER (%d); GETRESOURCES on the lessee's fd (%d, other files %d)",
          L.set_master, L.drop_master, L.getres, L.getres_foreign);
    kl_done(k);
    kl_device(false);
    k = kms_open_lessee(L.lfd, KL_CONN, 0, false);
    bool one = k && k->crtc_id == KL_CRTC && k->conn_id == KL_CONN;
    if (k) kms_close(k);
    kms_t *bad_crtc = kms_open_lessee(L.lfd, 0, 41, false);
    kms_t *bad_conn = kms_open_lessee(L.lfd, 5, KL_CRTC, false);
    L.nconn = 2;
    kms_t *ambiguous = kms_open_lessee(L.lfd, 0, KL_CRTC, false);
    CHECK(one && !bad_crtc && !bad_conn && !ambiguous && L.set_master == 0 && L.drop_master == 0 && kl_fd_open(),
          "KL-01 crtc 0: the lease's one CRTC (%d); a CRTC (%d) or connector (%d) outside the lease, two connectors "
          "without an id (%d) refused; the fd open", one, !bad_crtc, !bad_conn, !ambiguous);
    if (bad_crtc) kms_close(bad_crtc);
    if (bad_conn) kms_close(bad_conn);
    if (ambiguous) kms_close(ambiguous);
    kl_done(NULL);
}

static void test_copy(void)
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "KL-02 no lessee sink"); kl_done(NULL); return; }
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    bool first = scan_handle() != 0 && kmw() == MW && kmh() == MH && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    fill_src(0x5a5a5a);
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    settle(k);
    CHECK(first && T.n_flip >= 1 && frame_diff(k, NULL, 0, 0, 0, 0) == 0 && L.foreign == 0 && L.other_crtc == 0,
          "KL-02 copy: the frame centered in the preferred mode on CRTC %u (%d), the update flipped (%d flips); "
          "master-only calls on other files %d, other CRTCs %d", KL_CRTC, first, T.n_flip, L.foreign, L.other_crtc);
    /* KL-04 copy */
    int offs = L.offs;
    kms_scanout(k, NULL, 0, 0, 0, false, -1, 0);
    settle(k);
    CHECK(L.offs == offs + 1 && T.scan_fb == 0 && !k->mode_set && !k->buf[0].fb && !k->buf[1].fb, "KL-04 copy scanout off: "
          "the CRTC off (%d), no frame buffer kept", L.offs - offs);
    fill_src(0x5a5a5a);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    const bool relit = scan_handle() != 0 && front_lit(k) > 0;
    T.crtc_off_errno = EACCES;
    kms_scanout(k, NULL, 0, 0, 0, false, -1, 0);
    T.crtc_off_errno = 0;
    settle(k);
    CHECK(relit && scan_handle() != 0 && front_lit(k) == 0, "KL-04 copy scanout off refused: the mode stays lit, black "
          "(lit before %d, lit pixels now %d)", relit, front_lit(k));
    /* KL-05 */
    make_A();
    fill_src(0);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
    kms_cursor(k, A, 16, 16, 1, 1, true, true, 5, 6);
    CHECK(T.n_setcursor2 >= 1 && T.s2_crtc == KL_CRTC && T.bound != 0 && L.foreign == 0, "KL-05 the cursor on CRTC %u's "
          "plane (SetCursor2 %d, bound %u)", T.s2_crtc, T.n_setcursor2, T.bound);
    /* KL-07 */
    uint32_t lit = T.scan_fb;
    offs = L.offs;
    kms_lease_info_t info;
    int tk = kms_take(k), rl = kms_release(k), ls = kms_lease(k, "DP-1", &info);
    CHECK(tk == 0 && rl == -EPERM && ls == -EPERM && T.scan_fb == lit && L.offs == offs && L.set_master == 0 &&
          L.drop_master == 0 && kms_is_owner(k), "KL-07 take %d (no SET_MASTER), release %d and lease %d refused, "
          "nothing changed (scanned fb kept %d)", tk, rl, ls, T.scan_fb == lit);
    /* KL-06 copy */
    offs = L.offs;
    T.k = NULL;
    kms_close(k);
    CHECK(L.offs == offs + 1 && L.rmfb_scanned == 0 && T.scan_fb == 0 && live_frame_handles() == 0 && T.bound == 0 &&
          kl_fd_open() && L.set_master == 0 && L.drop_master == 0, "KL-06 close (copy): CRTC off on the lessee's fd "
          "(%d) before any scanned fb is removed (%d), frame buffers released (%u live), cursor cleared, the fd open "
          "(%d), no master calls", L.offs - offs, L.rmfb_scanned, live_frame_handles(), kl_fd_open());
    kl_done(NULL);
}

static void test_zero_copy(void)
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "KL-03 no lessee sink"); kl_done(NULL); return; }
    exact_modes(k);                       /* 48x32 exact: zero-copy */
    kl_frame(k, 0);
    settle(k);
    bool zc = kms_zero_copy(k) && T.scan_fb >= 2000;
    for (int i = 1; i <= 6; i++) { kl_frame(k, (uint32_t)(i % 3) * 65536); settle(k); }
    CHECK(zc && L.zc_commits == 7 && L.slot_syncs == 0 && L.foreign == 0 && L.other_crtc == 0, "KL-03 zero-copy on "
          "CRTC %u (%d): %d commits (SETCRTC + 6 flips) of the producer's slots; DMA_BUF_IOCTL_SYNC by the sink on a slot "
          "import: %d (the producer brackets its writes)", KL_CRTC, zc, L.zc_commits, L.slot_syncs);
    /* KL-04 zero-copy */
    int offs = L.offs;
    kms_scanout(k, NULL, 0, 0, 0, false, -1, 0);
    settle(k);
    CHECK(L.offs == offs + 1 && T.scan_fb == 0 && T.zc_live == 0 && !kms_zero_copy(k), "KL-04 zero-copy scanout off: "
          "CRTC off (%d), imports released (%d live)", L.offs - offs, T.zc_live);
    /* KL-06 zero-copy */
    kl_frame(k, 65536);
    settle(k);
    zc = kms_zero_copy(k) && T.scan_fb >= 2000;
    offs = L.offs;
    T.k = NULL;
    kms_close(k);
    CHECK(zc && L.offs == offs + 1 && L.rmfb_scanned == 0 && T.scan_fb == 0 && T.zc_live == 0 && kl_fd_open() &&
          L.set_master == 0 && L.drop_master == 0, "KL-06 close (zero-copy, %d): CRTC off (%d) before any scanned fb is "
          "removed (%d), imports released (%d live), the fd open", zc, L.offs - offs, L.rmfb_scanned, T.zc_live);
    kl_done(NULL);
}

static void test_bracket(void)
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "KL-09 no lessee sink: the oracle runs on a hand-built sink"); k = kl_manual(); }
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* the first frame: SETCRTC of a buffer */
    settle(k);
    for (uint32_t i = 1; i <= 4; i++) {                                   /* damage: copied into the back buffer, flipped */
        fill_src(0x010203u * i);
        kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
        settle(k);
    }
    make_A();
    kms_cursor(k, A, 16, 16, 1, 1, true, true, 5, 6);                     /* a cursor image into a cursor buffer */
    for (int i = 0; i < 16 * 16; i++) A[i] ^= 0x00ffffffu;
    kms_cursor(k, A, 16, 16, 2, 2, true, true, 7, 8);                     /* another image: the other buffer */
    T.crtc_off_errno = EACCES;
    kms_scanout(k, NULL, 0, 0, 0, false, -1, 0);                          /* off, refused: both frame buffers filled black */
    T.crtc_off_errno = 0;
    settle(k);
    fill_src(0x445566);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);   /* on again in the same mode: redrawn whole */
    settle(k);
    fill_src(0x998877);
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    settle(k);
    CHECK(L.dumb_commits >= 7 && L.outside == 0 && L.open_at_commit == 0 && L.unbracketed == 0 && L.starts >= 8 &&
          L.starts == L.ends && L.exports >= 3 && L.exports_foreign == 0 && frame_diff(k, NULL, 0, 0, 0, 0) == 0 &&
          L.slot_syncs == 0, "KL-09 the sink's CPU writes bracketed: %d commits of its buffers, writes outside a bracket "
          "%d (%s), open at a commit %d, START %d / END %d (unbalanced %d), %d exports (other files %d)", L.dumb_commits,
          L.outside, L.outside ? L.first_outside : "none", L.open_at_commit, L.starts, L.ends, L.unbracketed, L.exports,
          L.exports_foreign);
    kl_done(k);
}

static void test_refused_off(void)
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "KL-08 no lessee sink"); kl_done(NULL); return; }
    exact_modes(k);
    kl_frame(k, 0);
    settle(k);
    T.crtc_off_errno = EACCES;            /* the lease is lost: the lessee is not current master any more */
    T.k = NULL;
    log_begin();
    kms_close(k);
    const char *lg = log_end();
    CHECK(strstr(lg, "refused") && T.zc_live == 0 && live_frame_handles() == 0 && kl_fd_open() && L.drop_master == 0,
          "KL-08 close with the CRTC off refused: logged (%d), imports (%d) and frames (%u) released, the fd open",
          strstr(lg, "refused") != NULL, T.zc_live, live_frame_handles());
    kl_done(NULL);
}

/* L177 KMS-NOPROBE-01 */
static void kl_copy(kms_t *k, int w, int h) { scan(k, w, h, true, -1, 0); settle(k); }
static void test_noprobe_copied(void)          /* NP-01 */
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "NP-01 no lessee sink"); kl_done(NULL); return; }
    const int f0 = T.n_conn_forced, c0 = T.n_conn_current;
    bool centred = true, exact = true;
    for (int i = 0; i < 3; i++) {                 /* the same geometry, repeated: 64x48, no exact mode */
        kl_copy(k, 64, 48);
        centred &= kmw() == MW && kmh() == MH && k->ox == 16 && k->oy == 8 && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    }
    for (int i = 0; i < 3; i++) {                 /* a geometry change, then repeated: 48x32 exact (copied: no memfd) */
        kl_copy(k, 48, 32);
        exact &= kmw() == 48 && kmh() == 32 && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    }
    CHECK(T.n_conn_forced == f0, "NP-01 copied: 6 scanouts (3 x 64x48, a change to 48x32, 2 x 48x32) force no connector "
          "probe (%d forced)", T.n_conn_forced - f0);
    CHECK(T.n_conn_current - c0 >= 6, "NP-01 copied: each scanout reads the connector's current state (%d reads)",
          T.n_conn_current - c0);
    CHECK(centred && exact, "NP-01 copied: 64x48 centred +16+8 in the preferred 96x64 (%d), then 48x32 exact (%d), the "
          "guest frame on screen", centred, exact);
    T.k = NULL;
    kms_close(k);
    kl_done(NULL);
}

static void test_noprobe_zero_copy(void)       /* NP-02 */
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "NP-02 no lessee sink"); kl_done(NULL); return; }
    exact_modes(k);                               /* the same list; zero-copy allowed */
    const int f0 = T.n_conn_forced, c0 = T.n_conn_current;
    kl_frame(k, 0);                               /* the first slot: the mode set */
    settle(k);
    const bool set = kms_zero_copy(k) && T.scan_fb >= 2000 && T.ack_w == 48 && T.ack_h == 32;
    const int flips0 = T.n_flip;
    bool flips = true;
    for (int i = 1; i <= 5; i++) {                /* slots of the same geometry: page flips */
        kl_frame(k, (uint32_t)(i % 3) * 65536);
        settle(k);
        flips &= kms_zero_copy(k) && T.scan_fb >= 2000;
    }
    flips &= T.n_flip - flips0 == 5 && T.ack_w == 48 && T.ack_h == 32;
    static uint32_t full[MW * MH];                /* (the zero-copy path does not read pix) */
    kms_scanout(k, (const uint8_t *)full, MW, MH, MW * 4, true, zmem, 0);   /* a geometry change: 96x64 exact */
    settle(k);
    const bool changed = kms_zero_copy(k) && T.scan_fb >= 2000 && T.ack_w == MW && T.ack_h == MH &&
                         k->mode.hdisplay == MW && k->mode.vdisplay == MH;
    CHECK(T.n_conn_forced == f0, "NP-02 zero-copy: the mode set, 5 slot flips and a geometry change force no connector "
          "probe (%d forced)", T.n_conn_forced - f0);
    CHECK(T.n_conn_current - c0 >= 7, "NP-02 zero-copy: each scanout reads the connector's current state (%d reads)",
          T.n_conn_current - c0);
    CHECK(set && flips && changed, "NP-02 zero-copy: 48x32 exact set (%d), 5 slot flips in it (%d), then 96x64 exact (%d)",
          set, flips, changed);
    T.k = NULL;
    kms_close(k);
    kl_done(NULL);
}

static void test_noprobe_list_change(void)     /* NP-03 */
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "NP-03 no lessee sink"); kl_done(NULL); return; }
    kl_copy(k, 64, 48);
    const bool before = kmw() == MW && kmh() == MH && k->ox == 16 && k->oy == 8;
    const int f0 = T.n_conn_forced;
    /* another monitor: a probe left 128x96 (preferred) and 64x48 in the kernel's list */
    t_modes[0] = mode_of(128, 96, true);
    t_modes[1] = mode_of(64, 48, false);
    kl_copy(k, 64, 48);
    CHECK(before && kmw() == 64 && kmh() == 48 && k->ox == 0 && k->oy == 0 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "NP-03 the kernel's list changed: the next 64x48 scanout takes the new exact mode (%dx%d +%d+%d), frame on screen",
          kmw(), kmh(), k->ox, k->oy);
    kl_copy(k, 48, 32);
    CHECK(kmw() == 128 && kmh() == 96 && k->ox == 40 && k->oy == 32 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "NP-03 a size the new list lacks (48x32): its preferred 128x96, centred +40+32 (%dx%d +%d+%d)", kmw(), kmh(),
          k->ox, k->oy);
    CHECK(T.n_conn_forced == f0, "NP-03 the list change reached the frame path without a forced probe (%d forced)",
          T.n_conn_forced - f0);
    T.k = NULL;
    kms_close(k);
    kl_done(NULL);
}

static void test_noprobe(void)                 /* KL-10 */
{
    kms_t *k = kl_open(false);
    if (!k) { CHECK(false, "KL-10 no lessee sink"); kl_done(NULL); return; }
    const int open_forced = T.n_conn_forced, c0 = T.n_conn_current;
    bool copied = true;
    for (int i = 0; i < 3; i++) {                 /* copied 64x48, centred in the preferred 96x64 */
        kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
        settle(k);
        copied &= !kms_zero_copy(k) && kmw() == MW && kmh() == MH && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    }
    exact_modes(k);                               /* the same list; 48x32 exact: zero-copy */
    for (int i = 0; i < 6; i++) { kl_frame(k, (uint32_t)(i % 3) * 65536); settle(k); }   /* the mode set, 5 flips */
    const int zc_commits = L.zc_commits;
    const bool zc = kms_zero_copy(k) && T.scan_fb >= 2000 && zc_commits == 6 && T.ack_w == 48 && T.ack_h == 32;
    static uint32_t full[MW * MH];                /* (the zero-copy path does not read pix) */
    kms_scanout(k, (const uint8_t *)full, MW, MH, MW * 4, true, zmem, 0);   /* a geometry change: 96x64 exact */
    settle(k);
    const bool changed = kms_zero_copy(k) && T.scan_fb >= 2000 && T.ack_w == MW && T.ack_h == MH;
    CHECK(T.n_conn_forced == open_forced, "KL-10 lessee sink: after the open's probe (%d), 10 scanouts (3 copied, a "
          "zero-copy mode set, 5 slot flips, a geometry change) force no connector probe (%d forced)", open_forced,
          T.n_conn_forced - open_forced);
    CHECK(T.n_conn_current - c0 >= 10 && copied && zc && changed, "KL-10 lessee sink: each scanout reads the current "
          "state (%d reads); copied centred (%d), zero-copy 48x32 set and flipped (%d, %d commits), then 96x64 (%d)",
          T.n_conn_current - c0, copied, zc, zc_commits, changed);
    T.k = NULL;
    kms_close(k);
    kl_done(NULL);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_open();
    test_copy();
    test_zero_copy();
    test_bracket();
    test_refused_off();
    test_noprobe_copied();
    test_noprobe_zero_copy();
    test_noprobe_list_change();
    test_noprobe();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
#endif
