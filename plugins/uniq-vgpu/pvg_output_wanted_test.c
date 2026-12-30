/* L178 OUTPUT-ON-DEMAND: port 0's picture is brought to host memory only while the host says somebody takes it (qdp v7
 * output_wanted).
 *
 * The production uniq-vgpu.c is compiled in.  Boundary doubles: QMetal's owned display frames (prepare, encode, the
 * terminal copy), its host work and frame-signal acknowledgement, and the host's frame_ready.  The device loop and the
 * render workers are the production threads.  No GPU, guest, Session or host process: not E2E evidence.
 * The guest is one number, the value of every pixel of its current frame: guest_present(v) makes v current and signals
 * it through the production new_frame_signal callback, as QMetal does.  The prepare double takes the frame that is
 * current at that moment, the copy double writes its value.
 *
 * Oracle (not derived from this implementation):
 *  - qdp.h v7 output_wanted: starts wanted; false: no copy and no frame_ready for a guest frame, a new mode still
 *    published; true: 1 while the scanout is older than the guest's current frame, a frame_ready follows the fresh
 *    picture; after 0 a get_scanout gives the guest's current picture or the newest that can be made; -ENOTSUP for a
 *    port it is not done for.
 *  - The guest notices nothing.  QMetal include/qmu/qmetal_unified.h: qmu_vk_consume_current_frame_signal must finish
 *    in every delivery of new_frame_signal; the guest's own completions (schedule_display_completion) run in order.
 *  - Reference QEMU hw/display/apple-gfx.m: a new frame is encoded, or dropped at two pending frames: a frame that is
 *    not brought is an outcome the guest already has.
 *  - QMetal host work: qmu_session_current_host_work exists only inside a Session scope; a call from outside takes a
 *    root (qmu_session_acquire_host_work).
 *
 *  OW-01 a device starts wanted: every frame is brought, as before v7
 *  OW-02 nobody: 100 frames: none prepared, copied or announced; all 100 signals acknowledged, 100 guest completions
 *        run in order; the report counts output_skipped=100
 *  OW-03 somebody again: 1, exactly one picture is made, announced; then 0 and the scanout shows the guest's newest frame
 *  OW-04 somebody, with nothing skipped since: 0, no picture made
 *  OW-05 a viewer comes in the middle of a frame: the frame under way is announced but is not the fresh one (still 1);
 *        the next one is: 0 and the newest value
 *  OW-06 gone and back at once, three times: ends at 0 with the newest frame, nothing stays pending
 *  OW-07 a mode change while nobody looks: the new (black) surface is announced with its size, it is not the fresh
 *        picture (1); then the guest's frame in the new size, 0
 *  OW-08 the fresh picture cannot be made (QMetal rejects the prepare): announced, 0, the newest picture stays
 *  OW-09 a stopped device: 0 at once, no host work taken, nothing made
 *  OW-10 a device reset: the old display's skipped frames are owed to nobody: 0, nothing made
 *  OW-11 no free buffer for the fresh picture (KMS-ZC-FLIP-01, it waits in the staging copy): 1 until it is published
 *  OW-12 a guest slot's port: -ENOTSUP, port 0 unchanged
 *  OW-13 the plugin's own frame diagnostics (AGFX_FRAME_CONTENT) read every picture: brought with nobody looking
 *  OW-14 a frame under way when the last viewer goes ends as usual: announced, its references returned
 *  OW-15 a sleeping guest (its frames have stopped) and a mode change while nobody looks: a viewer still gets a defined
 *        picture in the new size: the guest's last frame, or the mode's black surface when no frame was skipped
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#define _GNU_SOURCE
#include "uniq-vgpu.c"
#include <sys/wait.h>

static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt); vprintf(fmt, ap); va_end(ap);
    printf("\n"); fflush(stdout);
    checks++; failures += !ok;
}

/* ------------------------------------------------------------------ doubles */
typedef struct { bool terminal; uint32_t value; qmu_owned_display_done done; void *ctx; } tframe;
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static unsigned ready, prepares, copies, live_frames, consumes, roots;
static uint32_t guest_value;
static bool hold, reject;
static tframe *held[8];
static unsigned nheld;
static __thread int scope;                 /* inside a Session's host work */

static void d_ready(void *h, const qdp_frame_info *f) { (void)h; (void)f; pthread_mutex_lock(&qlock); ready++; pthread_mutex_unlock(&qlock); }
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = d_ready };
static unsigned q(unsigned *v) { pthread_mutex_lock(&qlock); unsigned n = *v; pthread_mutex_unlock(&qlock); return n; }

static struct qmu_vulkan_ctx *d_vulkan(qmu_session *s) { (void)s; return (struct qmu_vulkan_ctx *)0x1000; }
static qmu_session_work *d_current(qmu_session *s) { (void)s; return scope ? (qmu_session_work *)0x2000 : NULL; }
static qmu_session_work *d_acquire(qmu_session *s)
{
    (void)s; pthread_mutex_lock(&qlock); roots++; pthread_mutex_unlock(&qlock); return (qmu_session_work *)0x2000;
}
static qmu_session_work *d_retain(qmu_session_work *w) { return w; }
static void d_release_work(qmu_session_work *w) { (void)w; }
static void d_invoke(qmu_session_work *w, void (*fn)(void *), void *ctx) { (void)w; scope++; fn(ctx); scope--; }
static void d_consume(struct qmu_vulkan_ctx *vk) { (void)vk; pthread_mutex_lock(&qlock); consumes++; pthread_mutex_unlock(&qlock); }
static qmu_status d_publish(qmu_vulkan_ctx *vk, uint32_t w, uint32_t h, qmu_display_target **next)
{
    (void)vk; (void)w; (void)h; *next = (qmu_display_target *)0x3000; return QMU_OK;
}
static void d_target_release(qmu_display_target *t) { (void)t; }
static int d_prepare(qmu_vulkan_ctx *vk, qmu_display_target *t, qmu_owned_display_done done, void *ctx,
                     qmu_owned_display_frame **out)
{
    (void)vk; (void)t;
    pthread_mutex_lock(&qlock);
    prepares++;
    const bool no = reject;
    tframe *f = no ? NULL : g_new0(tframe, 1);
    if (f) { f->value = guest_value; f->done = done; f->ctx = ctx; live_frames++; }
    pthread_mutex_unlock(&qlock);
    *out = (qmu_owned_display_frame *)f;
    return no ? 0 : 1;
}
static void complete(tframe *p)
{
    tframe *t = g_new0(tframe, 1);
    qmu_render_frame_completion c = { .frame_expected = 1 };

    t->terminal = true; t->value = p->value;
    pthread_mutex_lock(&qlock); live_frames++; pthread_mutex_unlock(&qlock);
    scope++; p->done(p->ctx, (qmu_owned_display_frame *)t, &c); scope--;
}
static int d_encode(qmu_owned_display_frame *f)
{
    tframe *p = g_memdup2((tframe *)f, sizeof(tframe));

    pthread_mutex_lock(&qlock);
    const bool h = hold;
    if (h) held[nheld++] = p;
    pthread_mutex_unlock(&qlock);
    if (!h) { complete(p); g_free(p); }
    return 1;
}
static void complete_held(void)
{
    tframe *l[8]; unsigned n;

    pthread_mutex_lock(&qlock); n = nheld; memcpy(l, held, sizeof(l)); nheld = 0; hold = false; pthread_mutex_unlock(&qlock);
    for (unsigned i = 0; i < n; i++) { complete(l[i]); g_free(l[i]); }
}
static qmu_status d_copy(qmu_owned_display_frame *f, qmu_display_target *t, void *pixels, uint32_t w, uint32_t h,
                         uint32_t stride, qmu_render_frame_completion *out)
{
    (void)t;
    for (size_t i = 0; i < (size_t)h * stride / 4; i++) ((uint32_t *)pixels)[i] = ((tframe *)f)->value;
    memset(out, 0, sizeof(*out));
    out->pixels = pixels; out->width = w; out->height = h; out->stride = stride; out->frame_expected = 1;
    pthread_mutex_lock(&qlock); copies++; pthread_mutex_unlock(&qlock);
    return QMU_OK;
}
static void d_frame_release(qmu_owned_display_frame *f)
{
    if (!f) return;
    pthread_mutex_lock(&qlock); live_frames--; pthread_mutex_unlock(&qlock);
    g_free(f);
}

/* ------------------------------------------------------------------ fixture */
static struct pvg_qmu_vt vt;
static PvgState *create_state(void)
{
    static pthread_t loop, render[PVG_RENDER_THREADS];
    PvgState *s = calloc(1, sizeof(*s));

    if (!s || pvg_scanout_init(s, 64 * 64 * 4)) { perror("pvg_scanout_init"); exit(2); }
    s->display_ports = 2;
    s->display_published = true; s->fb_width = s->fb_height = 32; s->fb_stride = 128;
    s->display_width = s->display_height = 32;
    s->rendering_frame_width = s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;
    s->display_target = (struct qmu_display_target *)0x3000;
    s->host_ops = &hops; pvg_atomic_set(&s->host_open, 1);
    vt.session_get_vulkan = d_vulkan; vt.session_current_host_work = d_current; vt.session_acquire_host_work = d_acquire;
    vt.session_retain_host_work = d_retain; vt.session_release_host_work = d_release_work;
    vt.session_invoke_host_work = d_invoke; vt.vk_consume_current_frame_signal = d_consume;
    vt.display_publish_mode_target = d_publish; vt.display_target_release = d_target_release;
    vt.vk_prepare_owned_display_frame = d_prepare; vt.vk_encode_submit_owned_display_frame = d_encode;
    vt.display_copy_selected_current_target = d_copy; vt.owned_display_frame_release = d_frame_release;
    pvg_qvt = &vt;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    pthread_mutex_init(&s->render_lock, NULL); pthread_cond_init(&s->render_cond, NULL);
    pvg_slots_output_init(s);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    s->loop_started = true;
    for (int i = 0; i < PVG_RENDER_THREADS; i++)
        if (pthread_create(&render[i], NULL, pvg_render_thread, s)) { perror("pthread_create"); exit(2); }
    return s;                              /* threads and memfds end with the case's process */
}
static void noop_call(void *o) { (void)o; }
/* the frames under way ended (none held): the loop and the render workers hand work to each other, so more than once */
static void settle(PvgState *s)
{
    for (int i = 0; i < 400; i++) {
        pvg_loop_run_sync(s, noop_call, NULL);
        if (pvg_atomic_read(&s->pending_frames) == 0 && q(&live_frames) == 0) break;
        g_usleep(2000);
    }
    pvg_loop_run_sync(s, noop_call, NULL);
}
/* The host: it fetches after every announcement (which frees the buffer a newer frame may wait for, KMS-ZC-FLIP-01),
 * until nothing more is announced. */
static void follow(PvgState *s)
{
    qdp_scanout o;
    unsigned r;

    do {
        settle(s);
        r = q(&ready);
        (void)pvg_get_scanout(s, &o);
        settle(s);
    } while (q(&ready) != r);
}
/* until n frames are held in flight */
static void wait_held(PvgState *s, unsigned n)
{
    for (int i = 0; i < 400 && q(&nheld) < n; i++) { pvg_loop_run_sync(s, noop_call, NULL); g_usleep(2000); }
}
static void guest_signal(PvgState *s) { scope++; pvg_new_frame_signal(s); scope--; }
static void guest_present(PvgState *s, uint32_t v)
{
    pthread_mutex_lock(&qlock); guest_value = v; pthread_mutex_unlock(&qlock);
    guest_signal(s);
}
typedef struct { PvgState *s; uint32_t w, h; } ModeArg;
static void mode_call(void *o) { ModeArg *a = o; pvg_mode_change(a->s, a->w, a->h, 0, 0); }
/* the host's side: its word, and what it would fetch now */
#define HAVE_OP (QDP_ABI_VERSION >= 7)
static int wanted(PvgState *s, uint32_t port, bool w)
{
#if QDP_ABI_VERSION >= 7
    return qdp_plugin_v1()->output_wanted(s, port, w);
#else
    (void)s; (void)port; (void)w;
    return -ENOSYS;                        /* before v7 the host has no way to say it */
#endif
}
static uint32_t shown(PvgState *s, qdp_scanout *o)
{
    uint32_t v = 0xdeadbeef;
    if (pvg_get_scanout(s, o) && o->enabled && pread(o->fd, &v, 4, o->offset) != 4) v = 0xdeadbeef;
    return v;
}
static bool report_has(PvgState *s, const char *t)
{
    static char b[16384];
    return pvg_backend_report(s, b, sizeof(b)) && strstr(b, t);
}

/* ------------------------------------------------------------------ cases */
/* the guest's own completions: each runs once, in order */
struct done { unsigned i; };
static unsigned n_done, done_bad;
static void done_fn(void *arg) { done_bad += ((struct done *)arg)->i != n_done; n_done++; }

static void case_nobody(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); (void)shown(s, &o); }
    check(q(&copies) == 3 && q(&ready) == 3 && shown(s, &o) == 3, "OW-01 starts wanted: 3 frames, %u copied, %u announced, "
          "shown %u", q(&copies), q(&ready), shown(s, &o));

    const unsigned p0 = q(&prepares), c0 = q(&copies), r0 = q(&ready), a0 = q(&consumes);
    const int no = wanted(s, 0, false);
    struct done *d = g_new0(struct done, 100);
    for (uint32_t i = 0; i < 100; i++) {
        guest_present(s, 100 + i);
        d[i].i = i;
        scope++; pvg_schedule_display_completion(s, done_fn, &d[i]); scope--;
        if (i % 10 == 9) follow(s);
    }
    follow(s);
    check(no == 0 && q(&prepares) == p0 && q(&copies) == c0 && q(&ready) == r0, "OW-02 nobody (%d): 100 guest frames: %u "
          "prepared, %u copied, %u announced", no, q(&prepares) - p0, q(&copies) - c0, q(&ready) - r0);
    check(q(&consumes) == a0 + 100 && n_done == 100 && !done_bad, "OW-02 the guest notices nothing: %u of 100 signals "
          "acknowledged, %u of 100 completions run, %u out of order", q(&consumes) - a0, n_done, done_bad);
    check(report_has(s, " output_skipped=100 "), "OW-02 the report counts output_skipped=100");

    const unsigned roots0 = q(&roots);
    const int again = wanted(s, 0, true);
    follow(s);
    const int after = wanted(s, 0, true);
    check(again == 1 && q(&prepares) == p0 + 1 && q(&copies) == c0 + 1 && q(&ready) == r0 + 1 && q(&roots) == roots0 + 1,
          "OW-03 somebody: %d, one picture made: %u prepared, %u copied, %u announced", again, q(&prepares) - p0,
          q(&copies) - c0, q(&ready) - r0);
    check(after == 0 && shown(s, &o) == 199, "OW-03 then %d and the guest's newest frame (199): %u", after, shown(s, &o));
    check(report_has(s, " output_skipped=100 "), "OW-03 the fresh picture is no skipped frame");

    const unsigned p1 = q(&prepares);
    const int off = wanted(s, 0, false), on = wanted(s, 0, true);
    follow(s);
    check(off == 0 && on == 0 && q(&prepares) == p1, "OW-04 off and on with no guest frame between: %d, %u made", on,
          q(&prepares) - p1);
    guest_present(s, 500); follow(s);
    check(shown(s, &o) == 500 && q(&prepares) == p1 + 1, "OW-04 the next guest frame is brought as usual: %u", shown(s, &o));
    check(wanted(s, 1, false) == -ENOTSUP && wanted(s, 7, true) == -ENOTSUP, "OW-12 a slot's port: -ENOTSUP");
    guest_present(s, 501); follow(s);
    check(shown(s, &o) == 501, "OW-12 port 0 unchanged by it: %u", shown(s, &o));
}

static void case_mid_frame(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    pthread_mutex_lock(&qlock); hold = true; pthread_mutex_unlock(&qlock);
    guest_present(s, 2);                   /* under way */
    wait_held(s, 1);
    const unsigned r0 = q(&ready);
    (void)wanted(s, 0, false);
    guest_present(s, 3);                   /* nobody looks */
    pvg_loop_run_sync(s, noop_call, NULL);
    const int in = wanted(s, 0, true);     /* a viewer, with frame 2 still under way */
    pvg_loop_run_sync(s, noop_call, NULL);
    /* frame 2 ends; the one after it is held, so that the host can look in between */
    tframe *f2;
    pthread_mutex_lock(&qlock); f2 = nheld ? held[0] : NULL; nheld = 0; pthread_mutex_unlock(&qlock);
    if (f2) { complete(f2); g_free(f2); }
    wait_held(s, 1);
    const int mid = wanted(s, 0, true);
    const uint32_t v = shown(s, &o);
    check(in == 1 && mid == 1 && v == 2 && q(&ready) == r0 + 1, "OW-05 a viewer in the middle of a frame: %d; that frame "
          "(%u) is announced but is not the fresh one: still %d", in, v, mid);
    complete_held(); follow(s);
    const int end = wanted(s, 0, true);
    check(end == 0 && shown(s, &o) == 3, "OW-05 the next one is: %d, shown %u (3)", end, shown(s, &o));

    pthread_mutex_lock(&qlock); hold = true; pthread_mutex_unlock(&qlock);
    guest_present(s, 4);
    wait_held(s, 1);
    const unsigned r1 = q(&ready);
    (void)wanted(s, 0, false);
    complete_held(); follow(s);
    check(q(&ready) == r1 + 1 && shown(s, &o) == 4 && q(&live_frames) == 0 && pvg_atomic_read(&s->pending_frames) == 0,
          "OW-14 the last viewer goes in the middle of a frame: it ends as usual (announced %u, shown %u, %u reference(s) "
          "left, %d pending)", q(&ready) - r1, shown(s, &o), q(&live_frames), pvg_atomic_read(&s->pending_frames));

    uint32_t last = 0;
    const unsigned p0 = q(&prepares);
    for (uint32_t i = 0; i < 3; i++) {
        (void)wanted(s, 0, false);
        guest_present(s, last = 10 + i);
        (void)wanted(s, 0, true); (void)wanted(s, 0, false); (void)wanted(s, 0, true);
    }
    follow(s);
    const int fin = wanted(s, 0, true);
    check(HAVE_OP && fin == 0 && shown(s, &o) == last && pvg_atomic_read(&s->pending_frames) == 0 &&
          !s->deferred_frame_owner.state, "OW-06 gone and back at once, three times: %d, shown %u (%u), %d pending, %u made",
          fin, shown(s, &o), last, pvg_atomic_read(&s->pending_frames), q(&prepares) - p0);
}

static void case_mode(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)wanted(s, 0, false);
    const unsigned r0 = q(&ready), p0 = q(&prepares);
    ModeArg m = { s, 48, 40 };
    pvg_loop_run_sync(s, mode_call, &m);
    guest_present(s, 0x77); follow(s);
    const uint32_t black = shown(s, &o);
    check(q(&ready) == r0 + 1 && q(&prepares) == p0 && o.enabled && o.width == 48 && o.height == 40 && black == 0,
          "OW-07 a mode change while nobody looks: announced (%u), %ux%u, black (%u), %u picture(s) made", q(&ready) - r0,
          o.width, o.height, black, q(&prepares) - p0);
    const int in = wanted(s, 0, true);
    follow(s);
    const int end = wanted(s, 0, true);
    const uint32_t v = shown(s, &o);
    check(in == 1 && end == 0 && v == 0x77 && o.width == 48 && o.height == 40, "OW-07 a viewer: the black surface is not the "
          "fresh picture (%d); then %d, %ux%u, the guest's frame %x", in, end, o.width, o.height, v);
}

/* a guest whose display sleeps: its frames stop, and a viewer that comes gets no new one from it */
static void case_asleep(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)wanted(s, 0, false);
    guest_present(s, 0x55); follow(s);                 /* the last frame before the sleep; nobody took it */
    ModeArg m = { s, 48, 40 };
    pvg_loop_run_sync(s, mode_call, &m);
    follow(s);
    const unsigned p0 = q(&prepares);
    const int in = wanted(s, 0, true);
    follow(s);
    const int end = wanted(s, 0, true);
    uint32_t v = shown(s, &o);
    check(in == 1 && end == 0 && v == 0x55 && o.width == 48 && o.height == 40 && q(&prepares) == p0 + 1,
          "OW-15 a mode change and no guest frame after it: %d, then %d: the guest's last frame (%x) in %ux%u, %u made", in,
          end, v, o.width, o.height, q(&prepares) - p0);

    (void)wanted(s, 0, false);
    m.w = 64; m.h = 32;
    pvg_loop_run_sync(s, mode_call, &m);
    follow(s);
    const int none = wanted(s, 0, true);
    follow(s);
    v = shown(s, &o);
    check(HAVE_OP && none == 0 && v == 0 && o.enabled && o.width == 64 && o.height == 32 && q(&prepares) == p0 + 1,
          "OW-15 the same with no frame skipped before it: %d, the new mode's black surface (%x) in %ux%u, as before v7", none,
          v, o.width, o.height);
}

static void case_failures(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)wanted(s, 0, false);
    guest_present(s, 2); follow(s);
    pthread_mutex_lock(&qlock); reject = true; pthread_mutex_unlock(&qlock);
    const unsigned r0 = q(&ready);
    const int in = wanted(s, 0, true);
    follow(s);
    const int end = wanted(s, 0, true);
    check(in == 1 && end == 0 && q(&ready) == r0 + 1 && shown(s, &o) == 1, "OW-08 the picture is refused by QMetal: %d, "
          "then announced (%u) and %d: the newest there is (%u) stays", in, q(&ready) - r0, end, shown(s, &o));
    pthread_mutex_lock(&qlock); reject = false; pthread_mutex_unlock(&qlock);
    guest_present(s, 3); follow(s);
    check(shown(s, &o) == 3, "OW-08 the next guest frame is brought again: %u", shown(s, &o));

    (void)wanted(s, 0, false);
    guest_present(s, 4); follow(s);
    __atomic_store_n(&s->unavailable_reason, "test", __ATOMIC_RELEASE);
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
    const unsigned p1 = q(&prepares), w1 = q(&roots);
    const int stopped = wanted(s, 0, true);
    follow(s);
    check(stopped == 0 && q(&prepares) == p1 && q(&roots) == w1, "OW-09 a stopped device: %d at once, %u made, %u host work "
          "taken", stopped, q(&prepares) - p1, q(&roots) - w1);
    __atomic_store_n(&s->device_unavailable, false, __ATOMIC_RELEASE);

    (void)wanted(s, 0, false);
    guest_present(s, 5); follow(s);
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    const unsigned p2 = q(&prepares);
    const int reset = wanted(s, 0, true);
    follow(s);
    check(reset == 0 && q(&prepares) == p2, "OW-10 after a device reset nothing of the old display is owed: %d, %u made",
          reset, q(&prepares) - p2);
}

static void deliver_call(void *o) { pvg_scanout_deliver_owed(o); }
static void case_no_buffer(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); settle(s); (void)shown(s, &o); }
    (void)wanted(s, 0, false);
    guest_present(s, 4); settle(s);
    pthread_mutex_lock(&s->scan.lock);
    const uint32_t kept = s->scan.reserved;
    s->scan.reserved = (1u << s->scan.nslots) - 1;
    pthread_mutex_unlock(&s->scan.lock);
    const int in = wanted(s, 0, true);
    settle(s);
    const int waits = wanted(s, 0, true);
    const uint32_t old = shown(s, &o);
    check(in == 1 && waits == 1 && old == 3, "OW-11 no free buffer: the fresh picture waits in the staging copy: %d, %d "
          "(shown still %u)", in, waits, old);
    pthread_mutex_lock(&s->scan.lock); s->scan.reserved = kept; pthread_mutex_unlock(&s->scan.lock);
    pvg_loop_run_sync(s, deliver_call, s);
    const int end = wanted(s, 0, true);
    check(end == 0 && shown(s, &o) == 4, "OW-11 published once a buffer is free: %d, %u", end, shown(s, &o));
}

static void case_diagnostics(void)
{
    setenv("AGFX_FRAME_CONTENT", "1", 1);
    PvgState *s = create_state();
    qdp_scanout o;

    const int no = wanted(s, 0, false);
    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); (void)shown(s, &o); }
    check(no == 0 && q(&copies) == 3, "OW-13 frame diagnostics on: %u of 3 frames brought with nobody looking (%d)",
          q(&copies), no);
}

static int run(void (*fn)(void))
{
    int st = 0;
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) { alarm(60); fn(); fflush(stdout); _exit(failures ? 1 : 0); }
    waitpid(p, &st, 0);
    if (!WIFEXITED(st)) printf("FAIL a case ended by signal %d\n", WTERMSIG(st));
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : 1;
}

int main(void)
{
    int r = run(case_nobody) | run(case_mid_frame) | run(case_mode) | run(case_asleep) | run(case_failures) |
            run(case_no_buffer) | run(case_diagnostics);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
