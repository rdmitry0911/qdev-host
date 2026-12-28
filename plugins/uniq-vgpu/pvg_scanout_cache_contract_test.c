/* KMS-ZC-CACHE-01 R2 (lane L123, 2026-12-07): the uniq-vgpu scanout producer brackets every CPU write of a scanout slot
 * with the dma-buf CPU-access protocol before the slot is published.
 *
 * Oracle (independent of the implementation; Linux uapi include/uapi/linux/dma-buf.h DMA_BUF_IOCTL_SYNC and
 * Documentation/driver-api/dma-buf.rst "CPU Access to DMA Buffer Objects"): CPU access to a dma-buf's pages is bracketed
 * by SYNC_START before the first access and SYNC_END after the last, so the exporter can make the bytes coherent for
 * the devices that read the buffer.  Model used here: a page of a slot is device-visible at the slot's publication
 * (frame_ready, after which the host may fetch and scan it) only if EVERY CPU write to it since its last publication
 * fell inside a START..END pair on a dma-buf covering that page, and that pair ended before the publication.
 *
 * How a write is observed (the MMU, not the implementation): the producer's own mapping of the scanout memfd is kept
 * read-only by this test; a START | WRITE on a dma-buf covering a slot makes that slot writable, its END makes it
 * read-only again.  A CPU write outside an open bracket faults; the fault handler records the slot as written outside
 * the bracket, makes it writable and lets the write complete.  So a write followed by START / END (the R1 ordering at
 * the consumer) is recorded as unbracketed: case K-05 shows the model rejects it.
 *
 * Production code under test: plugins/uniq-vgpu/uniq-vgpu.c (compiled in): the compatibility producer copy, QMetal's
 * terminal read into a slot, the owed copy and a mode's black fill, all on the production device loop.  Boundary
 * doubles, explicit in scope: QMetal's terminal read (fills the destination with a value), its terminal release, the
 * host's frame_ready; /dev/udmabuf and DMA_BUF_IOCTL_SYNC are the REAL kernel's (passed through and observed).  No GPU,
 * guest, Session, DRM device or display: this is a call-order / access-interval contract, not evidence that a display
 * shows the bytes.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
static int cache_test_ioctl(int fd, unsigned long req, ...);
#define ioctl cache_test_ioctl
#include "uniq-vgpu.c"
#undef ioctl

static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    printf("%s ", ok ? "PASS" : "FAIL"); vprintf(fmt, ap); printf("\n"); fflush(stdout);
    va_end(ap);
    checks++; failures += !ok;
}

/* ---- the access model ---- */
#define MAXSLOT 8
static uint8_t *g_map;                     /* the producer's mapping of the scanout memfd (current generation) */
static size_t g_slot;
static unsigned g_nslots;
static int g_memfd = -1;
static volatile int g_open[MAXSLOT];       /* open START..END brackets covering the slot */
static volatile bool g_unbracketed[MAXSLOT];   /* a CPU write outside any bracket since the slot's last publication */
static volatile unsigned g_faults;         /* CPU writes caught outside a bracket */
static unsigned g_starts, g_ends, g_end_without_start, g_published, g_stale, g_slot_bufs;
static int g_stale_slot = -1;
static struct { int fd; uint64_t off, len; } g_bufs[64];
static int g_nbufs;

static void protect_slot(unsigned i, bool writable)
{
    if (mprotect(g_map + (size_t)i * g_slot, g_slot, writable ? PROT_READ | PROT_WRITE : PROT_READ) != 0) {
        perror("mprotect"); _exit(2);
    }
}
static void on_segv(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    uint8_t *a = si->si_addr;
    if (g_map && a >= g_map && a < g_map + (size_t)g_nslots * g_slot) {
        unsigned i = (unsigned)((size_t)(a - g_map) / g_slot);
        g_unbracketed[i] = true;
        g_faults++;
        protect_slot(i, true);             /* let the write complete; the slot is already recorded */
        return;
    }
    signal(sig, SIG_DFL);                  /* not ours: the default action when the access re-executes */
}
/* the slots a dma-buf covers */
static void bracket(int b, int delta)
{
    for (unsigned i = 0; i < g_nslots; i++) {
        const uint64_t s0 = (uint64_t)i * g_slot, s1 = s0 + g_slot;
        if (g_bufs[b].off < s1 && g_bufs[b].off + g_bufs[b].len > s0) {
            g_open[i] += delta;
            protect_slot(i, g_open[i] > 0 || g_unbracketed[i]);
        }
    }
}
static int cache_test_ioctl(int fd, unsigned long req, ...)
{
    va_list ap; va_start(ap, req); void *arg = va_arg(ap, void *); va_end(ap);
    if (req == UDMABUF_CREATE) {
        const struct udmabuf_create *c = arg;
        int r = ioctl(fd, req, arg);
        if (r >= 0 && g_nbufs < 64) {
            g_bufs[g_nbufs].fd = r; g_bufs[g_nbufs].off = c->offset; g_bufs[g_nbufs].len = c->size; g_nbufs++;
            if ((int)c->memfd == g_memfd || g_memfd < 0) g_slot_bufs++;
        }
        return r;
    }
    if (req == DMA_BUF_IOCTL_SYNC) {
        const struct dma_buf_sync *sy = arg;
        int b = -1;
        for (int i = g_nbufs - 1; i >= 0 && b < 0; i--) if (g_bufs[i].fd == fd) b = i;
        if (b >= 0 && g_map) {
            if (sy->flags & DMA_BUF_SYNC_END) {
                g_ends++;
                bool any = false;
                for (unsigned i = 0; i < g_nslots; i++) any |= g_open[i] > 0;
                if (!any) g_end_without_start++;
                else bracket(b, -1);
            } else {
                g_starts++;
                bracket(b, +1);
            }
        }
    }
    return ioctl(fd, req, arg);
}
/* the model's verdict for slot i at a publication; resets the slot's record */
static bool visible_and_reset(unsigned i)
{
    const bool ok = !g_unbracketed[i] && g_open[i] == 0;
    g_unbracketed[i] = false;
    if (g_open[i] == 0) protect_slot(i, false);
    return ok;
}

/* ---- the producer's boundary doubles and the device loop (as pvg_scanout_owed_delivery_test.c) ---- */
static PvgState *g_s;
static void test_frame_ready(void *host, const qdp_frame_info *f)
{
    (void)host; (void)f;
    const int front = g_s ? g_s->scan.front : -1;
    if (front < 0 || !g_map) return;
    g_published++;
    if (!visible_and_reset((unsigned)front) && !g_stale++) g_stale_slot = front;
}
static void test_release(qmu_owned_display_frame *frame) { (void)frame; }
static unsigned char terminal_value;
static qmu_status test_terminal_copy(qmu_owned_display_frame *frame, qmu_display_target *target, void *pixels,
                                     uint32_t width, uint32_t height, uint32_t stride, qmu_render_frame_completion *out)
{
    (void)frame; (void)target;
    memset(pixels, terminal_value, (size_t)height * stride);   /* QMetal's copy_rows: a CPU write of the destination */
    memset(out, 0, sizeof(*out));
    out->pixels = pixels; out->width = width; out->height = height; out->stride = stride; out->frame_expected = 1;
    return QMU_OK;
}
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = test_frame_ready };
static struct pvg_qmu_vt vt;
static pthread_t loop;

static void model_reset(PvgState *s)
{
    g_map = s->scan.map; g_slot = s->scan.slot_size; g_nslots = s->scan.nslots; g_memfd = s->scan.fd;
    for (unsigned i = 0; i < MAXSLOT; i++) { g_open[i] = 0; g_unbracketed[i] = false; }
    g_faults = g_starts = g_ends = g_end_without_start = g_published = g_stale = 0; g_stale_slot = -1;
    for (unsigned i = 0; i < g_nslots; i++) protect_slot(i, false);
}
static PvgState *create_state(void)
{
    PvgState *s = calloc(1, sizeof(*s));
    g_memfd = -1; g_slot_bufs = 0;
    if (!s || pvg_scanout_init(s, 32 * 128)) { perror("pvg_scanout_init"); exit(2); }
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;
    s->host_ops = &hops; pvg_atomic_set(&s->host_open, 1);
    vt.display_copy_selected_current_target = test_terminal_copy;
    vt.owned_display_frame_release = test_release;
    pvg_qvt = &vt;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    g_s = s;
    model_reset(s);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    return s;
}
static void noop(void *opaque) { (void)opaque; }
static void barrier(PvgState *s) { pvg_loop_run_sync(s, noop, NULL); }
static void destroy_state(PvgState *s)
{
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    g_s = NULL; g_map = NULL;
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots); close(s->scan.fd);
    pvg_qvt = NULL; free(s);
}
typedef struct { PvgState *s; unsigned char v; } FrameArg;
static void compat_frame_call(void *opaque)
{
    FrameArg *a = opaque;
    uint8_t px[32 * 128]; memset(px, a->v, sizeof(px));
    PvgFrameJob job = { .state = a->s, .pixels = px, .width = 32, .height = 32, .stride = 128 };
    (void)pvg_apply_staged_frame(a->s, &job);
}
static void frame(PvgState *s, unsigned char v) { FrameArg a = { s, v }; pvg_loop_run_sync(s, compat_frame_call, &a); }
static int fetch(PvgState *s)
{
    qdp_scanout out;
    if (!pvg_get_scanout(s, &out) || !out.enabled) return -1;
    return (int)(out.offset / s->scan.slot_size);
}
static bool slot_is(PvgState *s, int i, unsigned char v, size_t n)
{
    for (size_t k = 0; k < n; k++) if (pvg_scanout_buffer(s, i)[k] != v) return false;
    return true;
}
static void mode_call(void *opaque) { pvg_publish_display_mode(opaque, 16, 16, 0, 0); }
static void terminal_frame(PvgState *s, unsigned char v)
{
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);
    job->state = s; job->frame_expected = true;
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    job->terminal_frame = envelope->terminal_frame;
    terminal_value = v;
    pvg_loop_enqueue(s, envelope); barrier(s);
}
static void report(const char *name, unsigned published0, bool content)
{
    check(g_published > published0 && content,
          "%s precondition: the producer published %u slot(s) holding the written bytes", name, g_published - published0);
    check(g_stale == 0 && g_faults == 0,
          "%s every published slot was written only inside a START..END bracket that ended before its publication "
          "(stale publications %u of %u, first slot %d; CPU writes outside a bracket %u; START %u, END %u)",
          name, g_stale, g_published, g_stale_slot, g_faults, g_starts, g_ends);
    check(g_end_without_start == 0, "%s no END without an open START (%u)", name, g_end_without_start);
}

static void test_compat_frames(void)
{
    PvgState *s = create_state();
    bool content = true;
    for (unsigned i = 0; i < 6; i++) {
        frame(s, (unsigned char)(0x10 + i));
        content &= s->scan.front >= 0 && slot_is(s, s->scan.front, (unsigned char)(0x10 + i), 32 * 128);
        fetch(s); barrier(s);
    }
    report("K-01 compatibility producer, 6 frames:", 0, content);
    destroy_state(s);
}
static void test_terminal_frames(void)
{
    PvgState *s = create_state();
    bool content = true;
    for (unsigned i = 0; i < 4; i++) {
        terminal_frame(s, (unsigned char)(0x40 + i));
        content &= s->scan.front >= 0 && slot_is(s, s->scan.front, (unsigned char)(0x40 + i), 32 * 128);
        fetch(s); barrier(s);
    }
    report("K-02 QMetal terminal read into a slot, 4 frames:", 0, content);
    destroy_state(s);
}
static void test_owed_copy(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);
    frame(s, 0xB2); fetch(s);
    frame(s, 0xC3);                        /* every buffer taken: front C, held B, prev_held A */
    const int a = s->scan.prev_held;
    const unsigned published0 = g_published;
    frame(s, 0xD4);                        /* waits in the staging copy (owed) */
    fetch(s); barrier(s);                  /* the fetch frees A: the owed copy is published into it */
    report("K-03 owed copy into a freed slot:", published0, s->scan.front == a && slot_is(s, a, 0xD4, 32 * 128));
    destroy_state(s);
}
static void test_black_fill(void)
{
    PvgState *s = create_state();
    frame(s, 0x55); fetch(s); barrier(s);
    const unsigned published0 = g_published;
    pvg_loop_run_sync(s, mode_call, s);    /* a 16x16 mode with a free buffer: its black surface */
    barrier(s);
    report("K-04 a mode's black fill:", published0,
           s->scan.width == 16 && s->scan.front >= 0 && slot_is(s, s->scan.front, 0, 16 * 64));
    destroy_state(s);
}
/* the model rejects the R1 ordering: a CPU write, then START and END on a dma-buf of the slot (at the consumer) */
static void test_post_write_bracket_rejected(void)
{
    PvgState *s = create_state();
    const unsigned slot = 1;
    int dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
    struct udmabuf_create c = { .memfd = (uint32_t)s->scan.fd, .flags = UDMABUF_FLAGS_CLOEXEC,
                                .offset = (uint64_t)slot * s->scan.slot_size, .size = s->scan.slot_size };
    const int buf = dev >= 0 ? cache_test_ioctl(dev, UDMABUF_CREATE, &c) : -1;
    if (dev >= 0) close(dev);
    memset(s->scan.map + (size_t)slot * s->scan.slot_size, 0x77, 4096);   /* the write, before any START */
    struct dma_buf_sync st = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE };
    struct dma_buf_sync en = { .flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE };
    const int r1 = buf >= 0 ? cache_test_ioctl(buf, DMA_BUF_IOCTL_SYNC, &st) : -1;
    const int r2 = buf >= 0 ? cache_test_ioctl(buf, DMA_BUF_IOCTL_SYNC, &en) : -1;
    const bool visible = visible_and_reset(slot);
    check(buf >= 0 && r1 == 0 && r2 == 0 && g_faults == 1 && !visible,
          "K-05 the oracle: a CPU write followed by START and END (the R1 consumer-side ordering) leaves the page not "
          "device-visible (udmabuf %d, kernel START %d END %d, write caught outside a bracket %u, visible %d)",
          buf, r1, r2, g_faults, visible);
    if (buf >= 0) close(buf);
    destroy_state(s);
}

#ifdef PVG_D1_FINAL_RELEASE_R2
/* K-06 (lane L125, D-DISPD1 GPU-write cache discipline; KMS-ZC-CACHE-01 R2 H2): with DISP-D1 on, a destination is
 * written by the device (QMetal's readback through its import), not by the CPU.  The model: the device's write goes to
 * the pages through another mapping of the memfd (not the producer's, so it is never a CPU write the MMU traps), and
 * QMetal's terminal read then copies nothing into its own destination.  Checks, on the production attach, completion,
 * publication, final release and the slot's later CPU reuse: the producer makes no CPU write of the slot outside a
 * START..END (so no dirty CPU line of it can be written back over the device's bytes), the published slot holds the
 * device's bytes at its publication and up to its final release (no CPU write while attached), and its later CPU reuse
 * is bracketed.  The device side - QMetal making its writes visible to the display on a non-coherent GPU - is
 * QMetal's (not this test's).  With -DL125_K06_NEGATIVE_CONTROL the "device" write is made through the producer's
 * own mapping, a CPU write outside any bracket: K-06c must fail. */
static void *d1_bytes;
static PvgDestRelease d1_release;
static int k06_attach(qmu_owned_display_frame *f, void *bytes, size_t length, uint32_t stride, int fd, uint64_t off,
                      const void *release)
{
    (void)f; (void)length; (void)stride; (void)fd; (void)off;
    d1_bytes = bytes;
    d1_release = *(const PvgDestRelease *)release;
    return 1;
}
static qmu_status k06_terminal_copy(qmu_owned_display_frame *frame, qmu_display_target *target, void *pixels,
                                    uint32_t width, uint32_t height, uint32_t stride, qmu_render_frame_completion *out)
{
    if (pixels != d1_bytes) return test_terminal_copy(frame, target, pixels, width, height, stride, out);
    memset(out, 0, sizeof(*out));   /* its own destination: the readback is already there, nothing is copied */
    out->pixels = pixels; out->width = width; out->height = height; out->stride = stride; out->frame_expected = 1;
    return QMU_OK;
}
typedef struct { PvgState *s; PvgFrameJob *job; } K06Arg;
static void k06_attach_call(void *opaque)
{
    K06Arg *a = opaque;
    pvg_attach_scanout_destination(a->s, (qmu_owned_display_frame *)(uintptr_t)1, a->job);
}
static int k06_child(void)
{
    PvgState *s = create_state();
    vt.display_copy_selected_current_target = k06_terminal_copy;
    vt.display_frame_attach_destination_notify = k06_attach;
    if (pvg_scanout_final_start(s)) { perror("pvg_scanout_final_start"); return 2; }
    frame(s, 0x11); fetch(s); barrier(s);
    const unsigned published0 = g_published;
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);
    job->state = s; job->frame_expected = true;
    K06Arg a = { s, job };
    pvg_loop_run_sync(s, k06_attach_call, &a);
    const int d = job->dest_slot1 - 1;
    check(d >= 0 && d1_bytes == pvg_scanout_buffer(s, d) && d1_release.released,
          "K-06a precondition: the production attach gave QMetal slot %d with a final-release notification", d);
    if (d < 0) return 1;
    uint8_t *dev = mmap(NULL, s->scan.slot_size * s->scan.nslots, PROT_READ | PROT_WRITE, MAP_SHARED, s->scan.fd, 0);
    if (dev == MAP_FAILED) { perror("device mapping"); return 2; }
#ifdef L125_K06_NEGATIVE_CONTROL
    memset(pvg_scanout_buffer(s, d), 0x6d, 32 * 128);          /* the control: a CPU write of the producer's mapping */
#else
    memset(dev + (size_t)d * s->scan.slot_size, 0x6d, 32 * 128);   /* the device's readback into the destination */
#endif
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    job->terminal_frame = envelope->terminal_frame;
    pvg_loop_enqueue(s, envelope); barrier(s);
    const bool shown = s->scan.front == d && slot_is(s, d, 0x6d, 32 * 128);
    fetch(s); barrier(s);
    const bool kept = slot_is(s, d, 0x6d, 32 * 128) && (s->scan.reserved & (1u << d));
    d1_release.released(d1_release.context);                    /* QMetal's final release */
    pvg_scanout_final_stop(s);                                  /* handed to the loop */
    barrier(s); barrier(s);
    for (unsigned i = 0; i < 4; i++) { frame(s, (unsigned char)(0x20 + i)); fetch(s); barrier(s); }   /* CPU reuse */
    check(shown && kept, "K-06b the published destination holds the device's bytes at its publication and up to its "
          "final release (no CPU write of it while attached)");
    report("K-06c DISP-D1 destination: attach, device write, publication, final release, CPU reuse:", published0,
           !(s->scan.reserved & (1u << d)));
    munmap(dev, s->scan.slot_size * s->scan.nslots);
    destroy_state(s);
    return failures ? 1 : 0;
}
#endif

int main(void)
{
    struct sigaction sa = { 0 };
    sa.sa_sigaction = on_segv; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    if (access("/dev/udmabuf", R_OK | W_OK) != 0) {
        printf("SKIP /dev/udmabuf is not usable here (%s): the kernel's dma-buf CPU-access path cannot be exercised\n",
               strerror(errno));
        return 77;
    }
#ifdef PVG_D1_FINAL_RELEASE_R2
    {   /* DISP-D1 is opt-in per process (cached at its first read): its case runs in a child forked first */
        fflush(stdout);
        pid_t pid = fork();
        if (pid < 0) { perror("fork"); return 2; }
        if (!pid) { setenv("UVG_DISP_D1_DEST", "1", 1); _exit(k06_child()); }
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); return 2; }
        check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "K-06 every DISP-D1 check (child process) passed");
    }
#endif
    test_post_write_bracket_rejected();
    test_compat_frames(); test_terminal_frames(); test_owed_copy(); test_black_fill();
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
