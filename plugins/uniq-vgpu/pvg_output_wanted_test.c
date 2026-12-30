/* L178 OUTPUT-ON-DEMAND: port 0's picture is brought to host memory only while the host says somebody takes it (qdp v7
 * output_wanted), and a picture that is new enough is made when the host needs one (output_bring, qdp_scanout.gen).
 *
 * The production uniq-vgpu.c is compiled in.  Boundary doubles: QMetal's owned display frames (prepare, encode, the
 * terminal copy), its host work and frame-signal acknowledgement, and the host's frame_ready.  The device loop and the
 * render workers are the production threads.  No GPU, guest, Session or host process: not E2E evidence.
 * The guest is one number, the value of every pixel of its current frame: guest_present(v) makes v current and signals
 * it through the production new_frame_signal callback, as QMetal does.  The prepare double takes the frame that is
 * current at that moment, the copy double writes its value.
 *
 * Oracle (not derived from this implementation):
 *  - qdp.h v7: a device starts wanted; not wanted: no copy and no frame_ready for a guest frame, a new mode still
 *    published; *frames counts the guest's signalled frames, brought or not; a picture's gen is that count when its copy
 *    began, a surface that is no guest picture has a lower one; output_bring: 1 the scanout has it, 0 under way (a
 *    frame_ready follows), a copy that failed or was discarded is made again when the host asks again, -ESHUTDOWN a
 *    stopped device; -ENOTSUP for a port it is not done for.
 *  - The guest notices nothing.  QMetal include/qmu/qmetal_unified.h: qmu_vk_consume_current_frame_signal must finish
 *    in every delivery of new_frame_signal; the guest's own completions (schedule_display_completion) run in order.
 *  - Reference QEMU hw/display/apple-gfx.m: a new frame is encoded, or dropped at two pending frames: a frame that is
 *    not brought is an outcome the guest already has.
 *  - QMetal host work: qmu_session_current_host_work exists only inside a Session scope; a call from outside takes a
 *    root (qmu_session_acquire_host_work).  A nonpositive encode owes no callback.
 *
 *  OW-01 a device starts wanted: every frame is brought, as before v7; each picture's gen is its frame's number
 *  OW-02 nobody: 100 frames: none prepared, copied or announced; all 100 signals acknowledged, 100 guest completions
 *        run in order; the report counts output_skipped=100, *frames counts them all
 *  OW-03 somebody again: exactly one picture is made, announced; the scanout has the guest's newest frame and its gen
 *  OW-04 somebody, with nothing signalled since: 1 at once, no picture made
 *  OW-05 a viewer comes in the middle of a frame: that frame is announced with its own lower gen; the next one has it
 *  OW-06 gone and back at once, three times: ends with the newest frame, nothing stays pending
 *  OW-07 a mode change while nobody looks: the new (black) surface is announced with its size, its gen is lower than the
 *        guest's frames; then the guest's frame in the new size
 *  OW-08 QMetal rejects the prepare: the front keeps its picture AND its gen (never told as the new one); asked again
 *        without any new guest frame, it is made
 *  OW-09 a stopped device: -ESHUTDOWN, no host work taken, nothing made; what the scanout has already is still 1
 *  OW-10 a device reset: the old display's frames are owed to nobody: 1, nothing made
 *  OW-11 no free buffer (KMS-ZC-FLIP-01, the picture waits in the staging copy): 0, asked again no second copy; 1 once
 *        it is published
 *  OW-12 a guest slot's port: -ENOTSUP, port 0 unchanged
 *  OW-13 the plugin's own frame diagnostics (AGFX_FRAME_CONTENT) read every picture: brought with nobody looking, and
 *        output_wanted says so (1)
 *  OW-14 a frame under way when the last viewer goes ends as usual: announced, its references returned
 *  OW-15 a sleeping guest (its frames have stopped) and a mode change while nobody looks: a viewer gets the guest's last
 *        frame in the new size
 *  OW-16 (ruling 20261230T104905Z finding 2) the encode of an older frame is rejected after newer frames were skipped,
 *        before and after a viewer came back: it never counts as the newer picture, which is then made
 *  OW-17 (finding 2) the fresh picture waits in the staging copy and a new mode discards it, all buffers held, no
 *        further guest frame: asked again, it is made in the new mode
 *  OW-18 a read that gives no pixels: the front keeps its picture and its gen; asked again, it is made
 *  OW-19 (finding 6) the last viewer goes before the asked copy began: nothing is made, and it is no skipped frame
 *  OW-21 a compatibility producer's picture has no number: it never counts as the one somebody needs
 *  OW-20 the display is asleep: 1 at once (nothing shown is its current state), nothing made; after the wake the newest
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
static unsigned ready, prepares, copies, live_frames, consumes, roots, encoding;
static uint32_t guest_value;
static bool hold, reject;                  /* encoded frames stay in flight; the prepare is rejected */
static bool encode_gate, encode_reject;    /* the encode waits in its worker; it is rejected */
static bool no_pixels;                     /* the terminal read gives none */
static tframe *held[8];
static unsigned nheld;
static __thread int scope;                 /* inside a Session's host work */

static void set(bool *v, bool to) { pthread_mutex_lock(&qlock); *v = to; pthread_mutex_unlock(&qlock); }
static bool is(bool *v) { pthread_mutex_lock(&qlock); bool b = *v; pthread_mutex_unlock(&qlock); return b; }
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

    pthread_mutex_lock(&qlock); encoding++; pthread_mutex_unlock(&qlock);
    while (is(&encode_gate)) g_usleep(500);
    pthread_mutex_lock(&qlock);
    encoding--;
    const bool h = hold, no = encode_reject;
    if (h && !no) held[nheld++] = p;
    pthread_mutex_unlock(&qlock);
    if (no) { g_free(p); return -1; }      /* definitely unsubmitted: no callback will come */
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
    memset(out, 0, sizeof(*out));
    out->frame_expected = 1;
    pthread_mutex_lock(&qlock); copies++; pthread_mutex_unlock(&qlock);
    if (is(&no_pixels)) return QMU_OK;     /* a nil receiver: nothing written */
    for (size_t i = 0; i < (size_t)h * stride / 4; i++) ((uint32_t *)pixels)[i] = ((tframe *)f)->value;
    out->pixels = pixels; out->width = w; out->height = h; out->stride = stride;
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
static void turn(PvgState *s) { pvg_loop_run_sync(s, noop_call, NULL); }   /* the device loop's jobs so far have run */
/* the frames under way ended (none held): the loop and the render workers hand work to each other, so more than once */
static void settle(PvgState *s)
{
    for (int i = 0; i < 400; i++) {
        turn(s);
        if (pvg_atomic_read(&s->pending_frames) == 0 && q(&live_frames) == 0) break;
        g_usleep(2000);
    }
    turn(s);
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
static void wait_for(PvgState *s, unsigned *v, unsigned n)
{
    for (int i = 0; i < 1000 && q(v) < n; i++) { turn(s); g_usleep(2000); }
}
static void guest_signal(PvgState *s) { scope++; pvg_new_frame_signal(s); scope--; }
static void guest_present(PvgState *s, uint32_t v)
{
    pthread_mutex_lock(&qlock); guest_value = v; pthread_mutex_unlock(&qlock);
    guest_signal(s);
}
typedef struct { PvgState *s; uint32_t w, h; } ModeArg;
static void mode_call(void *o) { ModeArg *a = o; pvg_mode_change(a->s, a->w, a->h, 0, 0); }
static void set_mode(PvgState *s, uint32_t w, uint32_t h) { ModeArg m = { s, w, h }; pvg_loop_run_sync(s, mode_call, &m); }

/* the host's side: its word, what it needs, and what it would fetch now.  Before v7 it cannot say or ask anything */
#if QDP_ABI_VERSION >= 7
#define GEN(o) ((unsigned)(o).gen)
static int wanted_port(PvgState *s, uint32_t port, bool w, uint64_t *n) { return qdp_plugin_v1()->output_wanted(s, port, w, n); }
static int bring(PvgState *s, uint64_t gen) { return qdp_plugin_v1()->output_bring(s, 0, gen); }
#else
#define GEN(o) 0u
static int wanted_port(PvgState *s, uint32_t port, bool w, uint64_t *n) { (void)s; (void)port; (void)w; *n = 0; return -ENOSYS; }
static int bring(PvgState *s, uint64_t gen) { (void)s; (void)gen; return -ENOSYS; }
#endif
static int nobody(PvgState *s) { uint64_t n; turn(s); return wanted_port(s, 0, false, &n); }
static uint64_t somebody(PvgState *s)      /* the gen a picture needs now (the guest's signals so far are counted) */
{
    uint64_t n = 0;
    turn(s);
    (void)wanted_port(s, 0, true, &n);
    return n;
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
    bool gens = true;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); (void)shown(s, &o); gens = gens && GEN(o) == v; }
    check(q(&copies) == 3 && q(&ready) == 3 && shown(s, &o) == 3, "OW-01 starts wanted: 3 frames, %u copied, %u announced, "
          "shown %u", q(&copies), q(&ready), shown(s, &o));
    check(gens, "OW-01 each picture carries its frame's number (the last %u)", GEN(o));

    const unsigned p0 = q(&prepares), c0 = q(&copies), r0 = q(&ready), a0 = q(&consumes);
    const int no = nobody(s);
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
    const uint64_t need = somebody(s);
    const int again = bring(s, need);
    follow(s);
    const int after = bring(s, need);
    check(need == 103 && again == 0 && q(&prepares) == p0 + 1 && q(&copies) == c0 + 1 && q(&ready) == r0 + 1 &&
          q(&roots) == roots0 + 1, "OW-03 somebody needs frame %u (103): %d, one picture made: %u prepared, %u copied, %u "
          "announced", (unsigned)need, again, q(&prepares) - p0, q(&copies) - c0, q(&ready) - r0);
    check(after == 1 && shown(s, &o) == 199 && GEN(o) == 103, "OW-03 then %d, the guest's newest frame (199): %u, number %u",
          after, shown(s, &o), GEN(o));
    check(report_has(s, " output_skipped=100 "), "OW-03 the fresh picture is no skipped frame");

    const unsigned p1 = q(&prepares);
    (void)nobody(s);
    const int on = bring(s, somebody(s));
    follow(s);
    check(on == 1 && q(&prepares) == p1, "OW-04 off and on with no guest frame between: %d, %u made", on, q(&prepares) - p1);
    guest_present(s, 500); follow(s);
    check(shown(s, &o) == 500 && q(&prepares) == p1 + 1, "OW-04 the next guest frame is brought as usual: %u", shown(s, &o));
    uint64_t n;
    check(wanted_port(s, 1, false, &n) == -ENOTSUP && wanted_port(s, 7, true, &n) == -ENOTSUP, "OW-12 a slot's port: -ENOTSUP");
    guest_present(s, 501); follow(s);
    check(shown(s, &o) == 501, "OW-12 port 0 unchanged by it: %u", shown(s, &o));
}

static void case_mid_frame(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    set(&hold, true);
    guest_present(s, 2);                   /* under way */
    wait_for(s, &nheld, 1);
    const unsigned r0 = q(&ready), p0 = q(&prepares);
    (void)nobody(s);
    guest_present(s, 3);                   /* nobody looks */
    const uint64_t need = somebody(s);     /* a viewer, with frame 2 still under way */
    const int in = bring(s, need), twice = bring(s, need);
    turn(s);
    /* frame 2 ends; the one after it is held, so that the host can look in between */
    tframe *f2;
    pthread_mutex_lock(&qlock); f2 = nheld ? held[0] : NULL; nheld = 0; pthread_mutex_unlock(&qlock);
    if (f2) { complete(f2); g_free(f2); }
    wait_for(s, &nheld, 1);
    const int mid = bring(s, need);
    const uint32_t v = shown(s, &o);
    check(need == 3 && in == 0 && twice == 0 && mid == 0 && v == 2 && GEN(o) == 2 && q(&ready) == r0 + 1, "OW-05 a viewer in "
          "the middle of a frame needs %u: %d; that frame (%u) is announced as number %u: still %d", (unsigned)need, in, v,
          GEN(o), mid);
    complete_held(); follow(s);
    const int end = bring(s, need);
    check(end == 1 && shown(s, &o) == 3 && GEN(o) == 3 && q(&prepares) == p0 + 1, "OW-05 the next one has it: %d, shown %u, "
          "number %u; asked three times, %u made", end, shown(s, &o), GEN(o), q(&prepares) - p0);

    set(&hold, true);
    guest_present(s, 4);
    wait_for(s, &nheld, 1);
    const unsigned r1 = q(&ready);
    (void)nobody(s);
    complete_held(); follow(s);
    check(q(&ready) == r1 + 1 && shown(s, &o) == 4 && q(&live_frames) == 0 && pvg_atomic_read(&s->pending_frames) == 0,
          "OW-14 the last viewer goes in the middle of a frame: it ends as usual (announced %u, shown %u, %u reference(s) "
          "left, %d pending)", q(&ready) - r1, shown(s, &o), q(&live_frames), pvg_atomic_read(&s->pending_frames));

    uint32_t last = 0;
    uint64_t n = 0;
    const unsigned p1 = q(&prepares);
    for (uint32_t i = 0; i < 3; i++) {
        (void)nobody(s);
        guest_present(s, last = 10 + i);
        n = somebody(s); (void)bring(s, n); (void)nobody(s); n = somebody(s); (void)bring(s, n);
    }
    follow(s);
    const int fin = bring(s, n);
    check(fin == 1 && shown(s, &o) == last && GEN(o) == n && pvg_atomic_read(&s->pending_frames) == 0 &&
          !s->deferred_frame_owner.state, "OW-06 gone and back at once, three times: %d, shown %u (%u), %d pending, %u made",
          fin, shown(s, &o), last, pvg_atomic_read(&s->pending_frames), q(&prepares) - p1);
}

static void case_mode(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)nobody(s);
    const unsigned r0 = q(&ready), p0 = q(&prepares);
    set_mode(s, 48, 40);
    guest_present(s, 0x77); follow(s);
    const uint32_t black = shown(s, &o);
    check(q(&ready) == r0 + 1 && q(&prepares) == p0 && o.enabled && o.width == 48 && o.height == 40 && black == 0,
          "OW-07 a mode change while nobody looks: announced (%u), %ux%u, black (%u), %u picture(s) made", q(&ready) - r0,
          o.width, o.height, black, q(&prepares) - p0);
    const uint64_t need = somebody(s);
    const bool lower = GEN(o) < need;
    const int in = bring(s, need);
    follow(s);
    const int end = bring(s, need);
    const uint32_t v = shown(s, &o);
    check(lower && in == 0 && end == 1 && v == 0x77 && GEN(o) == need && o.width == 48 && o.height == 40, "OW-07 a viewer: "
          "the black surface is no guest picture (%d, %d); then %d, %ux%u, the guest's frame %x", lower, in, end, o.width,
          o.height, v);
}

/* a guest whose display sleeps: its frames stop, and a viewer that comes gets no new one from it */
static void case_asleep(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)nobody(s);
    guest_present(s, 0x55); follow(s);                 /* the last frame before the sleep; nobody took it */
    set_mode(s, 48, 40);
    follow(s);
    for (int round = 0; round < 2; round++) {          /* the second: no frame was skipped before the mode change */
        const unsigned p0 = q(&prepares);
        const uint64_t need = somebody(s);
        const int in = bring(s, need);
        follow(s);
        const int end = bring(s, need);
        const uint32_t v = shown(s, &o), w = round ? 64 : 48, h = round ? 32 : 40;
        check(in == 0 && end == 1 && v == 0x55 && o.width == w && o.height == h && q(&prepares) == p0 + 1,
              "OW-15 a mode change%s and no guest frame after it: %d, then %d: the guest's last frame (%x) in %ux%u, %u made",
              round ? " with no frame skipped before it" : "", in, end, v, o.width, o.height, q(&prepares) - p0);
        (void)nobody(s);
        set_mode(s, 64, 32);
        follow(s);
    }

    /* OW-20: the guest's driver says so (QMetal's sleepHandler: mode 0x0) */
    (void)nobody(s);
    guest_present(s, 0x66);
    pvg_loop_run_sync(s, mode_call, &(ModeArg){ s, 0, 0 });
    const unsigned p1 = q(&prepares);
    const uint64_t need = somebody(s);
    const int dark = bring(s, need);
    follow(s);
    (void)shown(s, &o);
    check(dark == 1 && !o.enabled && GEN(o) >= need && q(&prepares) == p1, "OW-20 asleep: %d, nothing shown (%d) is the "
          "current state, %u made", dark, o.enabled, q(&prepares) - p1);
    set_mode(s, 64, 32);                               /* the wake: the mode again, then the current frame's signal */
    guest_signal(s); follow(s);
    check(shown(s, &o) == 0x66 && o.enabled, "OW-20 after the wake: the guest's newest frame (%x)", shown(s, &o));
}

static void case_failures(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)nobody(s);
    guest_present(s, 2); follow(s);
    set(&reject, true);
    uint64_t need = somebody(s);
    const int in = bring(s, need);
    follow(s);
    const uint32_t v = shown(s, &o);
    const unsigned g = GEN(o);
    const int still = bring(s, need);
    settle(s);
    check(in == 0 && still == 0 && v == 1 && g == 1 && g < need, "OW-08 the picture is rejected by QMetal: %d, the front keeps "
          "its picture (%u) and its number (%u), it is not told as the needed %u: %d", in, v, g, (unsigned)need, still);
    set(&reject, false);
    const int retry = bring(s, need);
    follow(s);
    check(retry == 0 && bring(s, need) == 1 && shown(s, &o) == 2 && GEN(o) == 2, "OW-08 asked again, with no new guest frame: "
          "made (%u, number %u)", shown(s, &o), GEN(o));

    (void)nobody(s);
    guest_present(s, 3); follow(s);
    set(&no_pixels, true);
    need = somebody(s);
    (void)bring(s, need);
    follow(s);
    const uint32_t v18 = shown(s, &o);
    const unsigned g18 = GEN(o);
    set(&no_pixels, false);
    const int again = bring(s, need);
    follow(s);
    check(v18 == 2 && g18 == 2 && again == 0 && shown(s, &o) == 3 && GEN(o) == 3, "OW-18 a read without pixels: the front "
          "keeps %u, number %u; asked again (%d): %u, number %u", v18, g18, again, shown(s, &o), GEN(o));

    (void)nobody(s);
    guest_present(s, 4); follow(s);
    need = somebody(s);
    __atomic_store_n(&s->unavailable_reason, "test", __ATOMIC_RELEASE);
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
    const unsigned p1 = q(&prepares), w1 = q(&roots);
    const int stopped = bring(s, need), has = bring(s, need - 1);
    follow(s);
    check(stopped == -ESHUTDOWN && has == 1 && q(&prepares) == p1 && q(&roots) == w1, "OW-09 a stopped device: %d at once, "
          "what it has is still %d; %u made, %u host work taken", stopped, has, q(&prepares) - p1, q(&roots) - w1);
    __atomic_store_n(&s->device_unavailable, false, __ATOMIC_RELEASE);

    (void)nobody(s);
    guest_present(s, 5); follow(s);
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    const unsigned p2 = q(&prepares);
    const int reset = bring(s, somebody(s));
    follow(s);
    check(reset == 1 && q(&prepares) == p2, "OW-10 after a device reset nothing of the old display is owed: %d, %u made",
          reset, q(&prepares) - p2);
}

/* OW-16: frame A's encode is rejected in its worker, frame B was signalled while nobody looked */
static void case_late_rejection(void)
{
    for (int back_first = 0; back_first < 2; back_first++) {
        PvgState *s = create_state();
        qdp_scanout o;

        guest_present(s, 1); follow(s); (void)shown(s, &o);
        set(&encode_gate, true); set(&encode_reject, true);
        guest_present(s, 2);               /* A */
        wait_for(s, &encoding, 1);
        (void)nobody(s);
        guest_present(s, 3);               /* B, skipped */
        uint64_t need = 0;
        if (back_first) { need = somebody(s); (void)bring(s, need); turn(s); }
        set(&encode_gate, false);          /* A is rejected now */
        for (int i = 0; i < 500 && q(&encoding); i++) g_usleep(1000);
        g_usleep(20000);
        set(&encode_reject, false);
        if (!back_first) { settle(s); need = somebody(s); }
        const uint32_t v = shown(s, &o);
        const unsigned g = GEN(o);
        const int at = bring(s, need);
        follow(s);
        const int end = bring(s, need) == 1 ? 1 : (follow(s), bring(s, need));
        check(need == 3 && (at == 0 || (back_first && v == 3)) && !(v == 1 && g > 1) && end == 1 && shown(s, &o) == 3 &&
              GEN(o) == 3, "OW-16 an older frame's rejected encode, the viewer back %s it: the front kept %u as number %u, "
              "%d; then %u, number %u", back_first ? "before" : "after", v, g, at, shown(s, &o), GEN(o));
        check(q(&live_frames) == 0 && pvg_atomic_read(&s->pending_frames) == 0 && !s->deferred_frame_owner.state,
              "OW-16 nothing left: %u reference(s), %d pending", q(&live_frames), pvg_atomic_read(&s->pending_frames));
    }
}

static void deliver_call(void *o) { pvg_scanout_deliver_owed(o); }
static uint32_t hold_buffers(PvgState *s, uint32_t bits)
{
    pthread_mutex_lock(&s->scan.lock);
    const uint32_t was = s->scan.reserved;
    s->scan.reserved = bits;
    pthread_mutex_unlock(&s->scan.lock);
    return was;
}
static void case_no_buffer(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); settle(s); (void)shown(s, &o); }
    (void)nobody(s);
    guest_present(s, 4); settle(s);
    const unsigned p0 = q(&prepares);
    uint32_t kept = hold_buffers(s, (1u << s->scan.nslots) - 1);
    uint64_t need = somebody(s);
    const int in = bring(s, need);
    settle(s);
    const int waits = bring(s, need);
    settle(s);
    const uint32_t old = shown(s, &o);
    check(in == 0 && waits == 0 && old == 3 && GEN(o) == 3 && q(&prepares) == p0 + 1, "OW-11 no free buffer: the fresh picture "
          "waits in the staging copy: %d, %d (shown still %u, number %u), %u made", in, waits, old, GEN(o), q(&prepares) - p0);
    hold_buffers(s, kept);
    pvg_loop_run_sync(s, deliver_call, s);
    const int end = bring(s, need);
    check(end == 1 && shown(s, &o) == 4 && GEN(o) == 4, "OW-11 published once a buffer is free: %d, %u, number %u", end,
          shown(s, &o), GEN(o));

    /* OW-17 */
    (void)nobody(s);
    guest_present(s, 5); settle(s);
    kept = hold_buffers(s, (1u << s->scan.nslots) - 1);
    need = somebody(s);
    (void)bring(s, need);
    settle(s);                                         /* frame 5 is in the staging copy */
    const bool staged = s->scan.owed_frame;
    set_mode(s, 48, 40);                               /* discards it; the new surface waits for a buffer as well */
    hold_buffers(s, kept);
    pvg_loop_run_sync(s, deliver_call, s);
    follow(s);
    const uint32_t black = shown(s, &o);
    const unsigned g = GEN(o), p1 = q(&prepares);
    const int again = bring(s, need);
    follow(s);
    check(staged && black == 0 && g < need && o.width == 48 && again == 0 && bring(s, need) == 1 && shown(s, &o) == 5 &&
          GEN(o) == need && o.width == 48 && q(&prepares) == p1 + 1, "OW-17 a new mode discards the staged picture (%d): the "
          "black surface is number %u; asked again (%d) with no new guest frame: %u, number %u, %ux%u", staged, g, again,
          shown(s, &o), GEN(o), o.width, o.height);
}

static bool loop_gate;
static void gate_call(void *o) { (void)o; while (is(&loop_gate)) g_usleep(500); }
static void case_gone_before(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    uint64_t n = 0;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    (void)nobody(s);
    guest_present(s, 2); follow(s);
    const unsigned p0 = q(&prepares);
    const uint64_t need = somebody(s);
    set(&loop_gate, true);                             /* the device loop is busy */
    scope++; pvg_schedule_host_bh(s, gate_call, NULL); scope--;
    const int in = bring(s, need);
    (void)wanted_port(s, 0, false, &n);
    set(&loop_gate, false);
    follow(s);
    check(in == 0 && q(&prepares) == p0 && report_has(s, " output_skipped=1 "), "OW-19 the viewer goes before its picture "
          "began (%d): %u made, and only the guest's own frame counts as skipped", in, q(&prepares) - p0);
}

static void case_compat_picture(void)
{
    PvgState *s = create_state();
    qdp_scanout o;

    guest_present(s, 1); follow(s); (void)shown(s, &o);
    const uint32_t w = s->fb_width, h = s->fb_height;
    uint32_t *px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) px[i] = 0x77;
    const qmu_render_frame_completion c = { .pixels = px, .width = w, .height = h, .stride = w * 4, .frame_expected = 1 };
    scope++; pvg_render_frame_complete(s, &c); scope--;
    follow(s);
    g_free(px);
    const uint32_t v = shown(s, &o);
    const unsigned g = GEN(o), p0 = q(&prepares);
    (void)nobody(s);
    const uint64_t need = somebody(s);
    const int in = bring(s, need);
    follow(s);
    const uint32_t then = shown(s, &o);
    check(v == 0x77 && g == 0 && need == 1 && in == 0 && then == 1 && GEN(o) == 1 && q(&prepares) == p0 + 1,
          "OW-21 a picture QMetal brought by itself (%x) is number %u: a viewer who needs %u gets a copy of its own (%d): %x, "
          "number %u", v, g, (unsigned)need, in, then, GEN(o));
}

static void case_diagnostics(void)
{
    setenv("AGFX_FRAME_CONTENT", "1", 1);
    PvgState *s = create_state();
    qdp_scanout o;

    const int no = nobody(s);
    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); (void)shown(s, &o); }
    check(no == 1 && q(&copies) == 3 && report_has(s, " output_skipped=0 "), "OW-13 frame diagnostics on: the host is told "
          "(%d), %u of 3 frames brought with nobody looking, none skipped", no, q(&copies));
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
            run(case_late_rejection) | run(case_no_buffer) | run(case_gone_before) | run(case_compat_picture) |
            run(case_diagnostics);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
