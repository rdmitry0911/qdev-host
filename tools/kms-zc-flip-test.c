/* kms_zc_flip_red.c - lane L19 (2026-12-04), contract KMS-ZC-FLIP-01: a zero-copy slot change of the same mode is a
 * vblank-synchronised page flip between complete published frames; the panel never shows a dark vblank between frames and
 * the old slot stays scanned (and imported) until the flip event.
 *
 * Oracle (independent of kms-sink.c):
 *   - DRM uapi (libdrm drm.h, DRM_IOCTL_MODE_RMFB): "removing a framebuffer currently in-use on an enabled plane will
 *     disable that plane" -> an RmFB of the scanned fb is a dark vblank on the panel.
 *   - DRM uapi DRM_IOCTL_MODE_PAGE_FLIP: the new fb is latched at vblank; the old one is scanned until the event.
 *   - Reference present (QEMU hw/display/apple-gfx.m, the PVG host the uniq-vgpu plugin forks): newFrameEventHandler ->
 *     encodeCurrentFrameToCommandBuffer -> getBytes into the console surface -> dpy_gfx_update_full: the console only ever
 *     shows complete frames; the surface is replaced once per mode (dpy_gfx_replace_surface), frames update it.
 *   - Our own accepted IDLE-PATH-1a contract (qdev-host scanout-flip.h, f30ac03): a slot change of the same mode is a FLIP,
 *     not a mode change; a slot seen before maps nothing.
 * Preconditions: exact connector mode (zero-copy allowed), a sealable guest memfd, 3 slots of one mode (offset k * 64 KiB),
 * the flip event delivered by the kernel double (deliver_one) between frames.
 * Boundary doubles: the production test's DRM doubles (qdev-host tools/kms-cursor-test.c @6ecf45b) with two observation
 * counters (derive-doubles.sh). No DRM device, GPU or guest: this is not native-GPU or E2E evidence.
 * Production code under test: qdev-host kms-sink.c (compiled in, unchanged).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <stdint.h>
static int z_dark, z_setcrtc_fb;
static uint32_t z_next_fb = 1, z_handle_for_fb[1024];
#include "kct-l19.c"

static void z_cases(void)
{
    kms_t *k = mk(0, 64);
    exact_modes(k);
    if (ftruncate(zmem, 4 << 20) < 0) { perror("zmem"); exit(2); }
    scan(k, 48, 32, true, zmem, 0);
    settle(k);
    CHECK(kms_zero_copy(k) && T.scan_fb >= 2000, "Z-00 precondition: zero-copy scans the guest memfd (fb %u)", T.scan_fb);
    int flips = 0, dark0 = z_dark, sc0 = z_setcrtc_fb, pf0 = T.n_flip, imports0 = T.zc_live, prime0 = (int)T.next_handle;
    int old_scanned_during_flip = 0, old_import_alive = 0;
    for (int i = 1; i <= 9; i++) {
        uint32_t before = T.scan_fb;
        uint32_t before_handle = before >= 2000 && before - 2000 < 1024 ? z_handle_for_fb[before - 2000] : 0;
        scan(k, 48, 32, true, zmem, (uint32_t)(i % 3) * 65536);   /* the plugin published the next slot */
        flips++;
        /* until the flip event the kernel still scans the previous frame, and its import must stay alive */
        old_scanned_during_flip += T.scan_fb == before;
        old_import_alive += before_handle && before_handle < NSLOT && T.zc_handle[before_handle];
        settle(k);
    }
    CHECK(z_dark - dark0 == 0, "Z-01 %d same-mode zero-copy slot flips leave the panel dark for 0 vblanks (RmFB of the scanned fb: %d)",
          flips, z_dark - dark0);
    CHECK(T.n_flip - pf0 == flips && z_setcrtc_fb - sc0 == 0, "Z-02 each slot flip is one vblank-synchronised PAGE_FLIP, no modeset "
          "(PAGE_FLIP +%d, SETCRTC with fb +%d, want +%d / +0)", T.n_flip - pf0, z_setcrtc_fb - sc0, flips);
    CHECK(old_scanned_during_flip == flips && old_import_alive == flips, "Z-03 the previous slot stays scanned and imported until "
          "the flip event (%d/%d scanned, %d/%d imports alive)", old_scanned_during_flip, flips, old_import_alive, flips);
    CHECK((int)T.next_handle - prime0 <= 3, "Z-04 3 slots of one mode are imported at most once each (PRIME imports +%d, "
          "live %d -> %d)", (int)T.next_handle - prime0, imports0, T.zc_live);
    done(k);
}

/* Oracle: a refused PageFlip leaves the old framebuffer scanned; no new
 * framebuffer owns the CRTC until a successful flip or a modeset. */
static void z_flip_refusal(void)
{
    kms_t *k = mk(0, 64); exact_modes(k);
    scan(k, 48, 32, true, zmem, 0); settle(k);
    uint32_t previous = T.scan_fb;
    uint32_t handle = previous >= 2000 && previous - 2000 < 1024 ? z_handle_for_fb[previous - 2000] : 0;
    int dark = z_dark, modes = z_setcrtc_fb;
    T.flip_errno = EBUSY;
    scan(k, 48, 32, true, zmem, 65536);
    CHECK(T.scan_fb == previous && handle && T.zc_handle[handle] && z_dark == dark && z_setcrtc_fb == modes,
          "Z-05 refused same-mode flip retains the old scanned framebuffer and its import");
    T.flip_errno = 0;
    scan(k, 48, 32, true, zmem, 65536); settle(k);
    CHECK(T.scan_fb != 0 && T.scan_fb != previous && z_dark == dark,
          "Z-06 retry presents the pending complete frame without a dark vblank");
    done(k);
}

/* A refused disable has no effect; a successful SetCrtc off completes any
 * queued flip before resources may be removed. Its event may arrive later. */
static void z_disable_pending(void)
{
    kms_t *k = mk(0, 64); exact_modes(k);
    scan(k, 48, 32, true, zmem, 0); settle(k);
    scan(k, 48, 32, true, zmem, 65536);
    uint32_t previous = T.scan_fb;
    uint32_t queued = T.nq ? T.q[0].fb : 0;
    int live = T.zc_live;
    T.crtc_off_errno = EBUSY;
    scan(k, 48, 32, false, -1, 0);
    CHECK(T.nq == 1 && queued && T.scan_fb == previous && T.zc_live == live,
          "Z-07 refused off retains scanned and pending framebuffer ownership");
    T.crtc_off_errno = 0;
    scan(k, 48, 32, false, -1, 0);
    CHECK(T.scan_fb == 0, "Z-08 acknowledged off blanks before releasing imports");
    settle(k);
    CHECK(T.scan_fb == 0, "Z-09 delayed flip event cannot resurrect disabled scanout");
    done(k);
}

/* A failed new import/FB creation must not disable the currently scanned
 * framebuffer. A replacement may be published only after it is accepted by
 * the kernel; holding the previous picture is also a valid failure result. */
static void z_import_refusal(int site)
{
    kms_t *k = mk(0, 64); exact_modes(k);
    scan(k, 48, 32, true, zmem, 0); settle(k);
    uint32_t previous = T.scan_fb;
    uint32_t handle = previous >= 2000 && previous - 2000 < 1024 ? z_handle_for_fb[previous - 2000] : 0;
    int dark = z_dark;
    if (site == 0) T.udmabuf_errno = ENOMEM;
    else if (site == 1) T.prime_errno = ENOMEM;
    else T.addfb2_errno = ENOMEM;
    scan(k, 48, 32, true, zmem, 65536);
    CHECK(T.scan_fb != 0 && z_dark == dark &&
          (T.scan_fb != previous || (handle && T.zc_handle[handle])),
          "Z-13%c refused %s cannot remove the currently scanned FB before safe replacement",
          'a' + site, site == 0 ? "UDMABUF_CREATE" : site == 1 ? "PRIME import" : "AddFB2");
    T.udmabuf_errno = T.prime_errno = T.addfb2_errno = 0;
    done(k);
}

/* A numeric descriptor can be closed and reused for a different memfd while
 * the old FB still retains its own imported backing. File identity is not fd
 * number, offset or geometry; preserve the old kernel-held import until the
 * successful switch and import the new object's bytes. */
static void z_fd_reuse(void)
{
    kms_t *k = mk(0, 64); exact_modes(k);
    int first = memfd_create("zc-first", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    int second = memfd_create("zc-second", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (first < 0 || second < 0 || ftruncate(first, 1 << 20) || ftruncate(second, 1 << 20)) {
        perror("reuse memfd"); exit(2);
    }
    struct stat one, two;
    if (fstat(first, &one) || fstat(second, &two) || one.st_ino == two.st_ino) {
        perror("reuse identity"); exit(2);
    }
    scan(k, 48, 32, true, first, 0); settle(k);
    uint32_t previous = T.scan_fb;
    uint32_t old_handle = previous >= 2000 && previous - 2000 < 1024 ? z_handle_for_fb[previous - 2000] : 0;
    int imports = (int)T.next_handle, dark = z_dark;
    if (dup2(second, first) != first) { perror("dup2"); exit(2); }
    scan(k, 48, 32, true, first, 0);
    CHECK((int)T.next_handle > imports, "Z-10 recycled fd imports the new backing identity");
    CHECK(T.scan_fb == previous && z_dark == dark,
          "Z-11 old backing stays scanned until new backing is presented");
    settle(k);
    uint32_t new_handle = T.scan_fb >= 2000 && T.scan_fb - 2000 < 1024 ? z_handle_for_fb[T.scan_fb - 2000] : 0;
    CHECK(T.scan_fb != 0 && T.scan_fb != previous && new_handle && new_handle != old_handle && (int)T.next_handle > imports,
          "Z-12 event presents the new backing, not merely a new fb id for the old handle");
    close(first); close(second); done(k);
}

int main(void)
{
    z_cases();
    z_flip_refusal();
    z_disable_pending();
    z_import_refusal(0); z_import_refusal(1); z_import_refusal(2);
    z_fd_reuse();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
