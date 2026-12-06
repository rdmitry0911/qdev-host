/* DISP-SLEEP-HANDLER-01 R3 (apple-virgl lane L80): the uniq-vgpu plugin as the PGDisplay client of QMetal's sleep and
 * wake, carried over the existing qmu_extended ABI (version 5) - coordinator decision O1b after audit HOLD
 * 20261206T095119Z, which removes R1/R2's ABI 6 display_sleep callback and with it the unreviewed ABI negotiation scope.
 *
 * The production uniq-vgpu.c is compiled in (as pvg_scanout_owed_delivery_test.c does).  Boundary doubles, explicit in
 * scope: QMetal's terminal read and release (the compatibility producer's frame path, as in the owed-delivery test), its
 * mode-target calls (no physical target) and the host's frame_ready (counted).  The device loop is the production
 * pvg_loop_thread, and mode_change runs on it, as QMetal's client queue (pvg_schedule_display_completion) runs it.  No
 * GPU, guest, Session, DRM device or host process is used; this is not E2E evidence.  The checks read only what the
 * host can observe (get_scanout, frame_ready, buffer bytes) and the scanout bookkeeping that exists on qdev-host main.
 *
 * Oracle (independent of this implementation; apple-virgl analysis/20261206-L80-DISPLAY-SLEEP-CONTRACT.md):
 * - arm64e 25G83 ParavirtualizedGraphics -[_PGDisplayNub _sleepState:] block 0x22c75e684: state 1 calls the client's
 *   sleepHandler; any other state calls [client signalCurrentFrame] (newFrameEventHandler).
 * - VZ VirtualMachine 25C56 (the reference client): setSleepHandler: @0x1000fd6b6, block 0x1000fde90 forwards an empty
 *   surface (std::optional<IOSurfaceRef> nullopt) to its view: the display shows no surface.
 * - R3 carriage (QMetal sleep05-12): the sleepHandler arrives as mode_change(0, 0, 0, 0); the wake as mode_change(the
 *   mode last delivered), then new_frame_signal (signalCurrentFrame).  Coordinator rule B: only that explicit wake ends
 *   the sleep; frames completing during it are kept as the latest front, dark, and the wake presents the latest one.
 *   Device reset, display release and the initial mode start awake, as a fresh session.  A frame-coupled nonzero mode
 *   during sleep also reads as the wake (debt D-L80-SLEEP-SIZECHANGE-WAKES, S-15 pins it).
 * - qdev-host core: enabled <-> disabled is a mode change (scanout-flip.h qdp_scanout_classify -> QDP_SC_MODE: "scanout
 *   off|on", Display1 Disable / a new scanout, KMS enabled flag).
 * - QDP_F_SCANOUT_RETAIN2 (qdp.h, KMS-ZC-FLIP-01): the last two buffers the host fetched are not written; a disabled
 *   fetch is no newer fetch, so it releases neither.  A front published but never fetched is under no custody while the
 *   display sleeps (R2 audit finding 2, kept), so a frame during sleep may take its buffer.
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"
#include "scanout-flip.h"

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
/* QMetal's mode target: none (a nil physical owner, as after an allocation failure) */
static struct qmu_vulkan_ctx *test_get_vulkan(qmu_session *session) { (void)session; return NULL; }
static qmu_status test_publish_target(qmu_vulkan_ctx *vk, uint32_t width, uint32_t height, qmu_display_target **next)
{
    (void)vk; (void)width; (void)height;
    *next = NULL;
    return QMU_OK;
}
static void test_target_release(qmu_display_target *target) { (void)target; }
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = test_frame_ready };
static struct pvg_qmu_vt vt;
static pthread_t loop;

static PvgState *create_state(void)
{
    PvgState *s = calloc(1, sizeof(*s));
    if (!s || pvg_scanout_init(s, 32 * 128)) { perror("pvg_scanout_init"); exit(2); }
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->display_width = 32; s->display_height = 32;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;   /* reaches QMetal only through the doubles in vt */
    s->host_ops = &hops; pvg_atomic_set(&s->host_open, 1);
    vt.display_copy_selected_current_target = test_terminal_copy;
    vt.owned_display_frame_release = test_release;
    vt.session_get_vulkan = test_get_vulkan;
    vt.display_publish_mode_target = test_publish_target;
    vt.display_target_release = test_target_release;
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
typedef struct { PvgState *s; unsigned char v; uint32_t w, h; } FrameArg;
static void compat_frame_call(void *opaque)
{
    FrameArg *a = opaque;
    uint8_t px[32 * 128]; memset(px, a->v, sizeof(px));
    PvgFrameJob job = { .state = a->s, .pixels = px, .width = a->w, .height = a->h, .stride = a->w * 4u };
    (void)pvg_apply_staged_frame(a->s, &job);
}
static void frame_wh(PvgState *s, unsigned char v, uint32_t w, uint32_t h)
{
    FrameArg a = { s, v, w, h };
    pvg_loop_run_sync(s, compat_frame_call, &a);
}
static void frame(PvgState *s, unsigned char v) { frame_wh(s, v, 32, 32); }
/* QMetal's client queue delivers mode_change as a device-loop job (the production callback, pvg_mode_change) */
typedef struct { PvgState *s; uint32_t w, h; } ModeArg;
static void mode_call(void *opaque)
{
    ModeArg *a = opaque;
    pvg_mode_change(a->s, a->w, a->h, a->w || a->h ? a->s->fb_iosurface_pixel_format : 0,
                    a->w || a->h ? a->s->fb_protection_requirements : 0);
    if (a->w && a->h) {   /* rendering then in that mode */
        a->s->rendering_frame_width = a->w; a->s->rendering_frame_height = a->h;
    }
}
static void qmetal_mode(PvgState *s, uint32_t w, uint32_t h) { ModeArg a = { s, w, h }; pvg_loop_run_sync(s, mode_call, &a); }
/* QMetal's sleepHandler (state 1): mode_change(0, 0, 0, 0) */
static void qmetal_sleep(PvgState *s) { qmetal_mode(s, 0, 0); }
/* QMetal's wake (state != 1), first half: the mode last delivered, re-sent (its signalCurrentFrame follows as a frame) */
static void qmetal_wake_mode(PvgState *s) { qmetal_mode(s, 32, 32); }
/* a DISP-D1 destination reserved for a frame in flight, and its return (which retries an owed delivery) */
typedef struct { PvgState *s; int idx; } SlotArg;
static void reserve_call(void *opaque) { SlotArg *a = opaque; a->idx = pvg_scanout_reserve(a->s); }
static void unreserve_call(void *opaque) { SlotArg *a = opaque; pvg_scanout_unreserve(a->s, a->idx); }
static void noop_call(void *opaque) { (void)opaque; }
/* device reset, host side: teardownDisplays (pvg_display_release_call), then the initial mode (pvg_initial_mode_call),
 * as pvg_qmetal_device_reset -> pvg_restart_workers_ex runs them on the device loop */
static void initial_mode_call(void *opaque) { PvgModeCall m = { .state = opaque }; pvg_initial_mode_call(&m); }
static void device_reset(PvgState *s)
{
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    pvg_loop_run_sync(s, initial_mode_call, s);
}
static bool slot_is(PvgState *s, int i, unsigned char v, size_t n)
{
    if (i < 0) return false;
    for (size_t k = 0; k < n; k++) if (pvg_scanout_buffer(s, i)[k] != v) return false;
    return true;
}
static uint32_t offset_of(PvgState *s, int i) { return (uint32_t)((size_t)i * s->scan.slot_size); }

static void test_zero_mode_dark(void)
{
    PvgState *s = create_state();
    qdp_scanout on_a, on_b, same, off, again;
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &on_a);
    frame(s, 0xB2);
    (void)pvg_get_scanout(s, &on_b);
    const int a = s->scan.prev_held, b = s->scan.held;
    unsigned before = ready_calls;
    qmetal_mode(s, 0, 16);
    check(ready_calls == before && pvg_get_scanout(s, &same) && same.enabled &&
              qdp_scanout_classify(&on_b, &same) == QDP_SC_SAME,
          "S-01 control: a partly zero mode is still ignored (no announcement, the scanout unchanged)");
    before = ready_calls;
    qmetal_sleep(s);
    check(ready_calls == before + 1, "S-02 the zero mode (sleepHandler) announces the unchanged front once, so the "
          "host fetches now");
    check(pvg_get_scanout(s, &off) && !off.enabled && off.width == 0 && off.height == 0,
          "S-03 the fetch after the zero mode reads as no surface (enabled 0, no geometry)");
    check(on_b.enabled && qdp_scanout_classify(&on_b, &off) == QDP_SC_MODE,
          "S-04 enabled -> disabled is a mode change for qdev-host (\"scanout off\", Display1 Disable, KMS off)");
    check(s->scan.held == b && s->scan.prev_held == a && slot_is(s, a, 0xA1, 4096) && slot_is(s, b, 0xB2, 4096),
          "S-05 the disabled fetch keeps the custody of both fetched buffers (QDP_F_SCANOUT_RETAIN2), bytes untouched");
    qmetal_sleep(s);
    check(pvg_get_scanout(s, &again) && !again.enabled && qdp_scanout_classify(&off, &again) == QDP_SC_SAME,
          "S-06 a second sleep (no dedupe in the Nub) keeps the display dark (no change)");
    (void)on_a;
    destroy_state(s);
}

/* rule B: frames completing during sleep are kept as the latest front, dark; the explicit wake presents the latest */
static void test_frames_during_sleep_then_wake(void)
{
    PvgState *s = create_state();
    qdp_scanout out, off, still, dark, on, on_e;
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &out);
    frame(s, 0xB2);
    (void)pvg_get_scanout(s, &out);
    const int a = s->scan.prev_held, b = s->scan.held;
    qmetal_sleep(s);
    (void)pvg_get_scanout(s, &off);
    frame(s, 0xC3);   /* in flight at the sleep: its render completes after it */
    const int c = s->scan.front;
    check(c >= 0 && c != a && c != b && slot_is(s, c, 0xC3, 4096) && pvg_get_scanout(s, &still) && !still.enabled &&
              qdp_scanout_classify(&off, &still) == QDP_SC_SAME && s->scan.held == b && s->scan.prev_held == a,
          "S-07 an in-flight frame completing after the sleep is kept as the front but stays dark (disabled, no change; "
          "custody kept)");
    frame(s, 0xD4);   /* a later same-size frame during sleep */
    check(s->scan.front == c && !s->scan.owed_frame && slot_is(s, c, 0xD4, 4096) && slot_is(s, a, 0xA1, 4096) &&
              slot_is(s, b, 0xB2, 4096) && pvg_get_scanout(s, &dark) && !dark.enabled &&
              qdp_scanout_classify(&still, &dark) == QDP_SC_SAME,
          "S-08 a same-size frame during sleep stays dark; it takes the never-fetched front's buffer (not owed), and "
          "both fetched buffers stay unwritten");
    const unsigned before = ready_calls;
    qmetal_wake_mode(s);
    check(ready_calls > before && pvg_get_scanout(s, &on) && on.enabled && on.width == 32 && on.height == 32 &&
              on.offset == offset_of(s, c) && slot_is(s, c, 0xD4, 4096) &&
              qdp_scanout_classify(&dark, &on) == QDP_SC_MODE && s->scan.held == c && s->scan.prev_held == b,
          "S-09 the wake's re-sent mode presents the latest frame (announced; fetched enabled at its buffer: disabled "
          "-> enabled, a mode change; custody rotates)");
    frame(s, 0xE5);   /* the wake's signalCurrentFrame -> new_frame_signal -> the current frame */
    const int e = s->scan.front;
    check(e >= 0 && e != c && e != b && slot_is(s, e, 0xE5, 4096) && slot_is(s, c, 0xD4, 4096) &&
              pvg_get_scanout(s, &on_e) && on_e.enabled && on_e.offset == offset_of(s, e) &&
              qdp_scanout_classify(&on, &on_e) == QDP_SC_FLIP,
          "S-10 the signalled frame after the wake is shown normally (a flip into the free buffer)");
    destroy_state(s);
}

/* an owed frame first staged after the sleep and delivered when a reservation returns */
static void test_owed_after_sleep(void)
{
    PvgState *s = create_state();
    qdp_scanout out, off, still, on;
    SlotArg r = { s, -1 };
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &out);
    pvg_loop_run_sync(s, reserve_call, &r);   /* a frame in flight reads back into this buffer */
    frame(s, 0xB2);
    (void)pvg_get_scanout(s, &out);
    const int a = s->scan.prev_held, b = s->scan.held;
    qmetal_sleep(s);
    (void)pvg_get_scanout(s, &off);
    frame(s, 0xD4);                           /* staged after the sleep: every buffer fetched or in flight */
    const bool owed = r.idx >= 0 && r.idx != a && r.idx != b && s->scan.front == b && s->scan.owed_frame &&
                      s->scan.owed_wait && !off.enabled;
    check(owed, "S-11 precondition: asleep, front == held; the frame staged after the sleep is owed");
    pvg_loop_run_sync(s, unreserve_call, &r); /* the in-flight destination returns: the owed retry is queued */
    pvg_loop_run_sync(s, noop_call, NULL);    /* ... and has run (the device loop is FIFO) */
    check(!s->scan.owed_frame && s->scan.front == r.idx && slot_is(s, r.idx, 0xD4, 4096) &&
              pvg_get_scanout(s, &still) && !still.enabled && qdp_scanout_classify(&off, &still) == QDP_SC_SAME &&
              s->scan.held == b && s->scan.prev_held == a,
          "S-12 the owed frame is delivered into the returned buffer when it returns, and stays dark (disabled, no "
          "change; custody kept)");
    qmetal_wake_mode(s);
    check(pvg_get_scanout(s, &on) && on.enabled && on.offset == offset_of(s, r.idx) && slot_is(s, r.idx, 0xD4, 4096) &&
              slot_is(s, a, 0xA1, 4096) && slot_is(s, b, 0xB2, 4096),
          "S-13 the wake presents that frame (fetched enabled at the returned buffer)");
    destroy_state(s);
}

/* device reset after sleep: the display starts awake with its initial surface */
static void test_reset_after_sleep(void)
{
    PvgState *s = create_state();
    qdp_scanout out, off, init;
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &out);
    qmetal_sleep(s);
    check(pvg_get_scanout(s, &off) && !off.enabled, "S-14 precondition: asleep (fetch disabled)");
    device_reset(s);
    const int f = s->scan.front;
    check(f >= 0 && slot_is(s, f, 0x00, 4096) && pvg_get_scanout(s, &init) && init.enabled && init.width == 32 &&
              init.height == 32 && init.offset == offset_of(s, f) && qdp_scanout_classify(&off, &init) == QDP_SC_MODE,
          "S-15 after the device reset (display release, initial mode) the display is awake: the initial black surface "
          "is fetched enabled");
    destroy_state(s);
}

/* debt D-L80-SLEEP-SIZECHANGE-WAKES: a frame with a new size during sleep carries a nonzero mode, which is the wake */
static void test_size_change_wakes(void)
{
    PvgState *s = create_state();
    qdp_scanout out, off, black, on;
    frame(s, 0xA1);
    (void)pvg_get_scanout(s, &out);
    qmetal_sleep(s);
    check(pvg_get_scanout(s, &off) && !off.enabled, "S-16 precondition: asleep (fetch disabled)");
    qmetal_mode(s, 32, 16);   /* QMetal's frame-coupled mode publication of a 32x16 frame */
    check(pvg_get_scanout(s, &black) && black.enabled && black.width == 32 && black.height == 16,
          "S-17 (debt D-L80-SLEEP-SIZECHANGE-WAKES) the size change during sleep wakes the display (its black 32x16 "
          "surface is fetched enabled)");
    frame_wh(s, 0xC3, 32, 16);
    const int c = s->scan.front;
    check(slot_is(s, c, 0xC3, 2048) && pvg_get_scanout(s, &on) && on.enabled && on.width == 32 && on.height == 16 &&
              on.offset == offset_of(s, c),
          "S-18 ... and its frame is shown (fetched enabled 32x16)");
    destroy_state(s);
}

/* a sleep before the first frame: no fault; the first frame stays dark until the wake */
static void test_sleep_before_first_frame(void)
{
    PvgState *s = create_state();
    qdp_scanout out, dark, on;
    qmetal_sleep(s);
    check(pvg_get_scanout(s, &out) && !out.enabled && ready_calls == 0,
          "S-19 a sleep before the first frame: no announcement (no front), the scanout stays disabled, no fault");
    frame(s, 0x11);
    const int a = s->scan.front;
    check(a >= 0 && slot_is(s, a, 0x11, 4096) && pvg_get_scanout(s, &dark) && !dark.enabled,
          "S-20 the first frame during that sleep is kept as the front, dark");
    qmetal_wake_mode(s);
    check(pvg_get_scanout(s, &on) && on.enabled && on.offset == offset_of(s, a) && on.width == 32,
          "S-21 the wake presents it (fetched enabled)");
    destroy_state(s);
}

int main(void)
{
    check(QMU_EXTENDED_ABI_VERSION == 5u, "S-00 built against the unchanged version-5 qmu_extended ABI (no "
          "display_sleep callback: sleep and wake arrive through mode_change and new_frame_signal)");
    test_zero_mode_dark();
    test_frames_during_sleep_then_wake();
    test_owed_after_sleep();
    test_reset_after_sleep();
    test_size_change_wakes();
    test_sleep_before_first_frame();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
