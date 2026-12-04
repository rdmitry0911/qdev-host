/* KMS-ZC-FLIP-01 revision 2: no-free-buffer delivery contract of the uniq-vgpu scanout producer.
 *
 * The production uniq-vgpu.c is compiled in (as pvg_scanout_ownership_contract_test.c does).  Boundary doubles,
 * explicit in scope: QMetal's terminal read (display_copy_selected_current_target fills the destination with a
 * value), QMetal's terminal release (counted), and the host's frame_ready (counted).  The device loop is the
 * production pvg_loop_thread.  No GPU, guest, Session, DRM device or host process is used; this is not E2E evidence.
 *
 * Oracle (independent of this implementation):
 * - reference QEMU hw/display/apple-gfx.m @ae7f3f939f, apple_gfx_render_frame_completed_bh (1152-1190): a completed
 *   frame whose render mode is still the surface's (1166) is copied into the surface (1168) and, when the console
 *   has not asked yet, kept as new_frame_ready (1183); apple_gfx_fb_update_display (1192-1206) presents it at the
 *   console's next update (1197).  set_mode (1215-1243) replaces the surface at once (1242).  So a completed frame of
 *   the current mode, and a new mode's surface, reach the consumer at its next fetch without any later guest frame;
 *   a newer completed frame replaces an unpresented older one (one surface); a mode change replaces an older frame.
 * - DRM_MODE_PAGE_FLIP_EVENT (drm_mode.h): the scanned buffer stays scanned until the flip event, so neither of
 *   the last two buffers the host fetched is written (QDP_F_SCANOUT_RETAIN2, qdp.h).
 * - KMS-ZC-FLIP-01 1055Z ruling, item 1: three buffers, so the whole-memfd DISP-D1 udmabuf stays within 64 MiB.
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout);
    checks++; failures += !ok;
}

static unsigned ready_calls, release_calls;
static uint64_t ready_seq;
static void test_frame_ready(void *host, const qdp_frame_info *f) { (void)host; ready_calls++; ready_seq = f->seq; }
static void test_release(qmu_owned_display_frame *frame) { (void)frame; release_calls++; }
static unsigned char terminal_value;
static qmu_status test_terminal_copy(qmu_owned_display_frame *frame, qmu_display_target *target, void *pixels,
                                     uint32_t width, uint32_t height, uint32_t stride, qmu_render_frame_completion *out)
{
    (void)frame; (void)target;
    memset(pixels, terminal_value, (size_t)height * stride);
    memset(out, 0, sizeof(*out));
    out->pixels = pixels; out->width = width; out->height = height; out->stride = stride; out->frame_expected = 1;
    return QMU_OK;
}
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = test_frame_ready };
static struct pvg_qmu_vt vt;
static pthread_t loop;

static PvgState *create_state(void)
{
    PvgState *s = calloc(1, sizeof(*s));
    if (!s || pvg_scanout_init(s, 32 * 128)) { perror("pvg_scanout_init"); exit(2); }
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;   /* the compatibility producer and these paths never call QMetal */
    s->host_ops = &hops; pvg_atomic_set(&s->host_open, 1);
    vt.display_copy_selected_current_target = test_terminal_copy;
    vt.owned_display_frame_release = test_release;
    pvg_qvt = &vt;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    ready_calls = release_calls = 0;
    return s;
}
static void noop(void *opaque) { (void)opaque; }
static void barrier(PvgState *s) { pvg_loop_run_sync(s, noop, NULL); }   /* every job queued before has run */
static void destroy_state(PvgState *s)
{
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots); close(s->scan.fd);
    pvg_qvt = NULL; free(s);   /* the producer's staging copy, if any, ends with the process */
}
/* a completed compatibility-producer frame, applied on the device loop as pvg_frame_completed_bh does */
typedef struct { PvgState *s; unsigned char v; } FrameArg;
static void compat_frame_call(void *opaque)
{
    FrameArg *a = opaque;
    uint8_t px[32 * 128]; memset(px, a->v, sizeof(px));
    PvgFrameJob job = { .state = a->s, .pixels = px, .width = 32, .height = 32, .stride = 128 };
    (void)pvg_apply_staged_frame(a->s, &job);
}
static void frame(PvgState *s, unsigned char v) { FrameArg a = { s, v }; pvg_loop_run_sync(s, compat_frame_call, &a); }
/* the host's fetch (main loop) */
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
/* production sequence to the all-taken state: A fetched (scanned), B fetched (flip pending), C published */
static void exhaust(PvgState *s)
{
    frame(s, 0xA1); fetch(s);
    frame(s, 0xB2); fetch(s);
    frame(s, 0xC3);
}

static void test_slots(void)
{
    size_t slot = ((size_t)2880 * 1800 * 4 + 4095) & ~(size_t)4095;
    check(PVG_SCANOUT_SLOTS == 3 && PVG_SCANOUT_SLOTS * slot <= 64u * 1024u * 1024u,
          "W-00 three buffers: the whole-memfd DISP-D1 backing of a 2880x1800 mode fits the 64 MiB udmabuf limit");
    check(qdp_plugin_v1()->flags & QDP_F_SCANOUT_RETAIN2,
          "W-01 the plugin advertises QDP_F_SCANOUT_RETAIN2 (it keeps the last two fetched buffers)");
}

static void test_final_frame(void)
{
    PvgState *s = create_state();
    exhaust(s);
    int a = s->scan.prev_held, b = s->scan.held, c = s->scan.front;
    bool taken = a >= 0 && b >= 0 && c >= 0 && a != b && b != c && a != c;
    unsigned before = ready_calls;
    frame(s, 0xD4);
    check(taken && s->scan.front == c && ready_calls == before && slot_is(s, a, 0xA1, 4096) &&
          slot_is(s, b, 0xB2, 4096) && slot_is(s, c, 0xC3, 4096),
          "W-02 a frame completing with every buffer taken writes none of them and is not announced yet");
    int got = fetch(s);                    /* the host fetches C: A is free; no later guest frame follows */
    barrier(s);
    check(got == c && s->scan.front == a && slot_is(s, a, 0xD4, 4096) && ready_calls == before + 1,
          "W-03 the final frame is published into the freed buffer and announced, with no later guest frame");
    check(fetch(s) == a && slot_is(s, b, 0xB2, 4096) && slot_is(s, c, 0xC3, 4096),
          "W-04 the host's next fetch returns that final frame; the two buffers it fetched before are untouched");
    destroy_state(s);
}

static void test_newer_frame(void)
{
    PvgState *s = create_state();
    exhaust(s);
    int a = s->scan.prev_held;
    frame(s, 0xE5); frame(s, 0xF6);       /* two frames complete while every buffer is taken */
    unsigned before = ready_calls;
    fetch(s); barrier(s);
    check(s->scan.front == a && slot_is(s, a, 0xF6, 4096) && ready_calls == before + 1,
          "W-05 the latest of two waiting frames is the one published (a newer frame replaces an unpresented one)");
    destroy_state(s);
}

static void test_terminal_lease(void)
{
    PvgState *s = create_state();
    exhaust(s);
    int a = s->scan.prev_held, c = s->scan.front;
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);
    job->state = s; job->frame_expected = true;
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    job->terminal_frame = envelope->terminal_frame;
    terminal_value = 0x7e;
    unsigned before = ready_calls;
    pvg_loop_enqueue(s, envelope); barrier(s);
    check(release_calls == 1 && s->scan.front == c && ready_calls == before,
          "W-06 a terminal frame with no free buffer is read and its QMetal reference released at completion");
    fetch(s); barrier(s);
    check(s->scan.front == a && slot_is(s, a, 0x7e, 4096) && release_calls == 1,
          "W-07 that terminal frame is published at the host's next fetch from the plugin's own copy");
    destroy_state(s);
}

static void mode_call(void *opaque) { pvg_publish_display_mode(opaque, 16, 16, 0, 0); }
static void test_mode_surface(void)
{
    PvgState *s = create_state();
    exhaust(s);
    int a = s->scan.prev_held, c = s->scan.front;
    unsigned before = ready_calls;
    pvg_loop_run_sync(s, mode_call, s);
    check(s->scan.front == c && s->scan.width == 32 && ready_calls == before,
          "W-08 a mode surface with no free buffer writes none of the taken ones");
    fetch(s); barrier(s);
    check(s->scan.front == a && s->scan.width == 16 && s->scan.height == 16 && s->scan.stride == 64 &&
          slot_is(s, a, 0, 16 * 64) && ready_calls == before + 1,
          "W-09 the new mode's black surface is published at the host's next fetch");
    destroy_state(s);
}

static void test_mode_supersedes_frame(void)
{
    PvgState *s = create_state();
    exhaust(s);
    int a = s->scan.prev_held;
    frame(s, 0x99);                       /* a 32x32 frame waits ... */
    pvg_loop_run_sync(s, mode_call, s);   /* ... then the mode changes to 16x16 */
    fetch(s); barrier(s);
    check(s->scan.front == a && s->scan.width == 16 && slot_is(s, a, 0, 16 * 64),
          "W-10 a mode change replaces a waiting frame of the old mode by the new mode's surface");
    destroy_state(s);
}

int main(void)
{
    test_slots(); test_final_frame(); test_newer_frame(); test_terminal_lease();
    test_mode_surface(); test_mode_supersedes_frame();
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
