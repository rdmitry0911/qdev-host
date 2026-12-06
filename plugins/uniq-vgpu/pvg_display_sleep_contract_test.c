/* DISP-SLEEP-HANDLER-01 (apple-virgl lane L80): the uniq-vgpu plugin as the PGDisplay client of QMetal's sleepHandler.
 *
 * The production uniq-vgpu.c is compiled in (as pvg_scanout_owed_delivery_test.c does).  Boundary doubles, explicit in
 * scope: QMetal's terminal read and release (the compatibility producer's frame path, as in the owed-delivery test)
 * and the host's frame_ready (counted).  The device loop is the production pvg_loop_thread, and display_sleep runs on
 * it, as QMetal's client queue (pvg_schedule_display_completion) runs it.  No GPU, guest, Session, DRM device or host
 * process is used; this is not E2E evidence.
 *
 * Oracle (independent of this implementation; apple-virgl analysis/20261206-L80-DISPLAY-SLEEP-CONTRACT.md):
 * - arm64e 25G83 ParavirtualizedGraphics -[_PGDisplayNub _sleepState:] block 0x22c75e684: state 1 calls the client's
 *   sleepHandler; any other state calls [client signalCurrentFrame] (newFrameEventHandler), which announces the
 *   current frame again.
 * - VZ VirtualMachine 25C56 (the reference client): setSleepHandler: @0x1000fd6b6, block 0x1000fde90 forwards an empty
 *   surface (std::optional<IOSurfaceRef> nullopt) to its view: the display shows no surface; the next frame installs a
 *   surface again.
 * - qdev-host core (this repository): a scanout that turns from enabled to disabled, or back, is a mode change
 *   (scanout-flip.h qdp_scanout_classify -> QDP_SC_MODE): disp_set_mode logs "scanout off|on", Display1 listeners get
 *   Disable / a new scanout, KMS gets kms_scanout(enabled).
 * - QDP_F_SCANOUT_RETAIN2 (qdp.h, KMS-ZC-FLIP-01): the last two buffers the host fetched are not written; a disabled
 *   fetch is no newer fetch, so it releases neither.
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"
#include "scanout-flip.h"

#ifndef QMU_EXTENDED_CALLBACKS_HAS_DISPLAY_SLEEP
#error "DISP-SLEEP-HANDLER-01: build against the version-6 QMetal header (qmu_extended_callbacks.display_sleep)"
#endif

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout);
    checks++; failures += !ok;
}

static unsigned ready_calls;
static void test_frame_ready(void *host, const qdp_frame_info *f) { (void)host; (void)f; ready_calls++; }
static void test_release(qmu_owned_display_frame *frame) { (void)frame; }
static qmu_status test_terminal_copy(qmu_owned_display_frame *frame, qmu_display_target *target, void *pixels,
                                     uint32_t width, uint32_t height, uint32_t stride, qmu_render_frame_completion *out)
{
    (void)frame; (void)target;
    memset(pixels, 0, (size_t)height * stride);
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
    ready_calls = 0;
    return s;
}
static void destroy_state(PvgState *s)
{
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots); close(s->scan.fd);
    pvg_qvt = NULL; free(s);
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
/* QMetal's client queue runs display_sleep as a device-loop job */
typedef struct { PvgState *s; uint32_t display; } SleepArg;
static void sleep_call(void *opaque) { SleepArg *a = opaque; pvg_display_sleep(a->s, a->display); }
static void display_sleep(PvgState *s, uint32_t display) { SleepArg a = { s, display }; pvg_loop_run_sync(s, sleep_call, &a); }
static void reannounce_call(void *opaque) { pvg_scanout_publish(opaque, -1); }
static bool slot_is(PvgState *s, int i, unsigned char v, size_t n)
{
    for (size_t k = 0; k < n; k++) if (pvg_scanout_buffer(s, i)[k] != v) return false;
    return true;
}

static void test_sleep_before_first_frame(void)
{
    PvgState *s = create_state();
    qdp_scanout out;
    display_sleep(s, 0);
    check(pvg_get_scanout(s, &out) && !out.enabled && ready_calls == 0,
          "D-01 a sleep before the first frame: no announcement (no front), the scanout stays disabled, no fault");
    frame(s, 0x11);
    const int a = s->scan.front;
    check(a >= 0 && !s->scan.sleeping && ready_calls == 1 && pvg_get_scanout(s, &out) && out.enabled &&
              out.offset == (uint32_t)((size_t)a * s->scan.slot_size) && out.width == 32 && out.height == 32,
          "D-02 the first frame after it installs a surface: announced once, the host fetches it enabled");
    destroy_state(s);
}

static void test_sleep_and_wake(void)
{
    PvgState *s = create_state();
    qdp_scanout on_a, on_b, off, again, on_c;
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &on_a);
    frame(s, 0xB2);
    (void)pvg_get_scanout(s, &on_b);
    const int a = s->scan.prev_held, b = s->scan.held;
    const unsigned before = ready_calls;
    display_sleep(s, 0);
    check(ready_calls == before + 1 && s->scan.sleeping,
          "D-03 display_sleep announces the unchanged front once (frame_ready), so the host fetches now");
    const bool fetched = pvg_get_scanout(s, &off);
    check(fetched && !off.enabled && off.width == 0 && off.height == 0 && s->scan.fetched_width == 0 &&
              s->scan.fetched_height == 0,
          "D-04 the fetch after display_sleep reads as no surface (enabled 0, no geometry)");
    check(on_b.enabled && qdp_scanout_classify(&on_b, &off) == QDP_SC_MODE,
          "D-05 enabled -> disabled is a mode change for qdev-host (\"scanout off\", Display1 Disable, KMS off)");
    check(s->scan.held == b && s->scan.prev_held == a && slot_is(s, a, 0xA1, 4096) && slot_is(s, b, 0xB2, 4096),
          "D-06 the disabled fetch keeps the custody of both fetched buffers (QDP_F_SCANOUT_RETAIN2), bytes untouched");
    pvg_loop_run_sync(s, reannounce_call, s);
    display_sleep(s, 0);
    check(pvg_get_scanout(s, &again) && !again.enabled && qdp_scanout_classify(&off, &again) == QDP_SC_SAME &&
              s->scan.held == b && s->scan.prev_held == a,
          "D-07 a re-announcement of the unchanged front and a second sleep do not install a surface (no change)");
    frame(s, 0xC3);
    const int c = s->scan.front;
    check(c >= 0 && c != a && c != b && !s->scan.sleeping && slot_is(s, a, 0xA1, 4096) && slot_is(s, b, 0xB2, 4096),
          "D-08 the next frame (wake: signalCurrentFrame -> new frame) goes to a free buffer and ends the sleep");
    check(pvg_get_scanout(s, &on_c) && on_c.enabled && on_c.offset == (uint32_t)((size_t)c * s->scan.slot_size) &&
              on_c.width == 32 && qdp_scanout_classify(&again, &on_c) == QDP_SC_MODE && s->scan.held == c &&
              s->scan.prev_held == b,
          "D-09 the host fetches that frame enabled (disabled -> enabled: a mode change, full damage); custody rotates");
    (void)on_a;
    destroy_state(s);
}

static void test_other_display(void)
{
    PvgState *s = create_state();
    qdp_scanout out;
    frame(s, 0x21);
    const unsigned before = ready_calls;
    display_sleep(s, 1);
    check(!s->scan.sleeping && ready_calls == before && pvg_get_scanout(s, &out) && out.enabled,
          "D-10 display_sleep for display 1 (this plugin configures one display port) changes nothing");
    destroy_state(s);
}

int main(void)
{
    check(QMU_EXTENDED_ABI_VERSION == 6u, "D-00 built against the version-6 qmu_extended ABI (display_sleep)");
    test_sleep_before_first_frame();
    test_sleep_and_wake();
    test_other_display();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
