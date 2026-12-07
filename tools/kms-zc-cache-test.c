/* kms-zc-cache-test.c - lane L123 (2026-12-07), contract KMS-ZC-CACHE-01: a zero-copy scanout slot the producer wrote
 * through its CPU mapping reaches the display engine only after that CPU write was made visible to the device: before
 * the sink commits a slot to the CRTC (SETCRTC or PAGE_FLIP), a DMA_BUF_IOCTL_SYNC bracket (SYNC_START | WRITE, then
 * SYNC_END | WRITE) on a dma-buf covering the slot follows the slot's last CPU write.
 *
 * Oracle (independent of kms-sink.c):
 *   - Linux dma-buf uapi (include/uapi/linux/dma-buf.h, DMA_BUF_IOCTL_SYNC) and Documentation/driver-api/dma-buf.rst
 *     "CPU Access to DMA Buffer Objects": CPU access through a mapping must be bracketed by SYNC_START / SYNC_END so the
 *     exporter can make it coherent for the devices that read the buffer; udmabuf implements the bracket as
 *     dma_sync_sgtable_for_cpu / _for_device on its pages (a cache clean to the point of coherency on arm64 when the
 *     device is not IO-coherent).
 *   - The device: the laptop's display engine is not IO-coherent (device tree soc@0/display-subsystem@ae00000 and
 *     display-controller@ae01000: no dma-coherent property; ASUS Zenbook A16 UX3607OA, kernel 7.3.5-1-pve).  It maps an
 *     imported dma-buf once (dma_buf_map_attachment at the PRIME import); every later CPU write needs its own sync.
 *   - The producer: the uniq-vgpu plugin writes every frame into a slot of its scanout memfd with the CPU (DISP-D1 off:
 *     QMetal copy_rows / the owed copy / the mode's black fill into a MAP_SHARED cacheable mapping), then publishes it.
 * Symptom this closes (VM 104, 2026-12-07 15:57-16:00Z, panel zero-copy): stale rows of an older frame in the slot,
 * moving from flip to flip ("a sync glitch, a few garbage rows that moved").
 * Preconditions: exact connector mode (zero-copy allowed), a sealable guest memfd, 3 slots of one mode (offset k * 64 KiB),
 * the flip event delivered by the kernel double between frames.
 * Boundary doubles: the established DRM doubles (tools/kms-cursor-test.c via kms-zc-derive-doubles.sh) plus a model of
 * the dma-buf CPU-access state of each 4 KiB page of the guest memfd.  No DRM device, cache, GPU or guest: this is a
 * call-order contract, not native-display or E2E evidence of the stale rows themselves.
 * Production code under test: qdev-host kms-sink.c (compiled in, unchanged).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
static int z_dark, z_setcrtc_fb;
static uint32_t z_next_fb = 1, z_handle_for_fb[1024];

/* ---- the dma-buf CPU-access model (the oracle's state, not the sink's) ---- */
#define ZC_PAGES 1024                       /* 4 MiB guest memfd, 4 KiB pages */
static bool zc_dirty[ZC_PAGES];             /* a CPU write not yet made device-visible */
static struct { int fd; uint64_t off, len; bool started; } zc_buf[64];
static int zc_nbuf;
static struct { uint32_t handle; uint64_t off, len; } zc_gem[64];
static int zc_ngem;
static int zc_syncs, zc_unbracketed, zc_commits, zc_stale_commits, zc_unknown_commits;
static char zc_first_stale[160];

static int zc_buf_of(int fd)
{
    for (int i = zc_nbuf - 1; i >= 0; i--) if (zc_buf[i].fd == fd) return i;
    return -1;
}
static void zc_note_udmabuf(int fd, const struct udmabuf_create *c)
{
    if (zc_nbuf < 64) zc_buf[zc_nbuf++] = (typeof(zc_buf[0])){ fd, c->offset, c->size, false };
}
static void zc_note_prime(int prime, uint32_t handle)
{
    const int b = zc_buf_of(prime);
    if (b >= 0 && zc_ngem < 64) zc_gem[zc_ngem++] = (typeof(zc_gem[0])){ handle, zc_buf[b].off, zc_buf[b].len };
}
/* the producer's CPU write of [off, off + len) through its own mapping */
static void zc_cpu_wrote(uint64_t off, uint64_t len)
{
    for (uint64_t p = off / 4096; p < (off + len + 4095) / 4096 && p < ZC_PAGES; p++) zc_dirty[p] = true;
}
static bool zc_note_ioctl(int fd, unsigned long req, void *arg, int *r)
{
    if (req != DMA_BUF_IOCTL_SYNC) return false;
    const struct dma_buf_sync *s = arg;
    const int b = zc_buf_of(fd);
    *r = 0;
    if (b < 0) { errno = EBADF; *r = -1; return true; }
    zc_syncs++;
    if (s->flags & DMA_BUF_SYNC_END) {
        if (!zc_buf[b].started) { zc_unbracketed++; return true; }   /* udmabuf: END without START is -EINVAL */
        zc_buf[b].started = false;
        if (s->flags & DMA_BUF_SYNC_WRITE)
            for (uint64_t p = zc_buf[b].off / 4096; p < (zc_buf[b].off + zc_buf[b].len + 4095) / 4096 && p < ZC_PAGES; p++)
                zc_dirty[p] = false;
    } else {
        zc_buf[b].started = true;
    }
    return true;
}
/* a commit that makes the display engine read fb: its slot must hold no CPU write that was not made visible */
static int zc_note_commit(uint32_t fb, const char *what)
{
    if (fb < 2000 || fb - 2000 >= 1024) return 0;                 /* not a zero-copy fb (dumb buffer or off) */
    const uint32_t handle = z_handle_for_fb[fb - 2000];
    zc_commits++;
    for (int g = zc_ngem - 1; g >= 0; g--) {
        if (zc_gem[g].handle != handle) continue;
        for (uint64_t p = zc_gem[g].off / 4096; p < (zc_gem[g].off + zc_gem[g].len + 4095) / 4096 && p < ZC_PAGES; p++)
            if (zc_dirty[p]) {
                if (!zc_stale_commits++)
                    snprintf(zc_first_stale, sizeof zc_first_stale, "%s of fb %u (memfd offset %llu): page %llu "
                             "written by the CPU and never synced", what, fb, (unsigned long long)zc_gem[g].off,
                             (unsigned long long)p);
                return 0;
            }
        return 0;
    }
    zc_unknown_commits++;
    return 0;
}
#define KCT_UDMABUF_HOOK(d, c) zc_note_udmabuf(d, c)
#define KCT_PRIME_HOOK(prime, h) zc_note_prime(prime, h)
#define KCT_FLIP_HOOK(fb) zc_note_commit(fb, "PAGE_FLIP")
#define KCT_SETCRTC_HOOK(fb, m) ((void)(m), (void)zc_note_commit(fb, "SETCRTC"))
#define KCT_IOCTL_HOOK(fd, req, arg, r) zc_note_ioctl(fd, req, arg, r)
#include "kct-l19.c"

/* the producer: a new frame into slot off of the guest memfd, through a CPU mapping, then published */
static void zc_frame(kms_t *k, uint32_t off, uint32_t salt)
{
    const size_t len = 48 * 32 * 4;
    uint8_t *m = mmap(NULL, 65536, PROT_READ | PROT_WRITE, MAP_SHARED, zmem, off);
    if (m == MAP_FAILED) { perror("zmem map"); exit(2); }
    for (size_t i = 0; i < len; i++) m[i] = (uint8_t)(i * 7 + salt);
    munmap(m, 65536);
    zc_cpu_wrote(off, len);
    scan(k, 48, 32, true, zmem, off);
}

static void zc_cases(void)
{
    kms_t *k = mk(0, 64);
    exact_modes(k);
    if (ftruncate(zmem, 4 << 20) < 0) { perror("zmem"); exit(2); }
    zc_frame(k, 0, 1);
    settle(k);
    CHECK(kms_zero_copy(k) && T.scan_fb >= 2000, "C-00 precondition: zero-copy scans the guest memfd (fb %u)", T.scan_fb);
    const int commits0 = zc_commits;
    for (int i = 1; i <= 9; i++) {
        zc_frame(k, (uint32_t)(i % 3) * 65536, (uint32_t)i);   /* the producer rewrites a slot no longer scanned */
        settle(k);
    }
    CHECK(zc_commits - commits0 == 9 && zc_unknown_commits == 0,
          "C-01 precondition: 9 slot flips are zero-copy commits of known imports (commits +%d, unknown %d)",
          zc_commits - commits0, zc_unknown_commits);
    CHECK(zc_stale_commits == 0,
          "C-02 every zero-copy commit (the first SETCRTC and 9 PAGE_FLIPs) follows a SYNC_END|WRITE of its slot after "
          "the producer's CPU write: stale commits %d of %d (%s)", zc_stale_commits, zc_commits,
          zc_stale_commits ? zc_first_stale : "none");
    CHECK(zc_unbracketed == 0 && zc_syncs > 0,
          "C-03 each SYNC_END is bracketed by a SYNC_START on the same dma-buf (unbracketed %d, sync calls %d)",
          zc_unbracketed, zc_syncs);
    done(k);
}

/* a refused flip retried later still commits a synced slot, and a frame written while a flip is in flight (latched,
 * zc_want) is synced when it is finally committed */
static void zc_retry_and_latch(void)
{
    kms_t *k = mk(0, 64);
    exact_modes(k);
    if (ftruncate(zmem, 4 << 20) < 0) { perror("zmem"); exit(2); }
    zc_frame(k, 0, 11);
    settle(k);
    const int stale0 = zc_stale_commits, commits0 = zc_commits;
    T.flip_errno = EBUSY;
    zc_frame(k, 65536, 12);                 /* refused: the old slot stays scanned, the new one latched */
    T.flip_errno = 0;
    zc_retry_cb(k);                         /* the sink's own retry */
    zc_frame(k, 131072, 13);                /* published while that flip is in flight: latched for its event */
    settle(k);
    CHECK(zc_commits - commits0 >= 2 && zc_stale_commits == stale0,
          "C-04 a retried flip and a latched slot are committed synced (commits +%d, stale +%d: %s)",
          zc_commits - commits0, zc_stale_commits - stale0, zc_stale_commits > stale0 ? zc_first_stale : "none");
    done(k);
}

int main(void)
{
    zc_cases();
    zc_retry_and_latch();
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
