/* L178 OUTPUT-ON-DEMAND: port 0's picture is copied to host memory only while the host says somebody takes it, and once
 * more, without a new guest frame, when somebody comes (qdp v8 output_wanted, get_scanout_state).
 *
 * The production uniq-vgpu.c is compiled in.  Boundary doubles: QMetal's owned display frames (prepare, encode, the
 * terminal copy), its host work and frame-signal acknowledgement, and the host's frame_ready.  The device loop and the
 * render workers are the production threads.  No GPU, guest, Session or host process: not E2E evidence.
 * The guest is one number, the value of every pixel of its current frame: guest_present(v) makes v current and signals
 * it through the production new_frame_signal callback, as QMetal does.  The encode double takes the frame that is
 * current when it runs, as QMetal does (qmu_vulkan.cpp qmu_vk_encode_submit_owned_display_frame_body), the copy double
 * writes its value.
 *
 * Oracle (not derived from this implementation):
 *  - qdp.h v8: a device starts wanted; not wanted: no copy and no frame_ready for a guest frame, a new mode still
 *    published; wanted after not wanted: the current frame is copied once more; FRESH: the scanout has a picture whose
 *    copy began after that; NOT_YET: a frame_ready follows it; a copy that failed or was discarded is made again when
 *    the host asks again; -ESHUTDOWN a stopped device; -ENOTSUP a port it is not done for; ALWAYS from the first call.
 *    get_scanout_state: the buffer, the number its frame_ready has and whether it is that picture, of one instant.
 *  - "told FRESH" and "an old value shown" never go together: every case looks at both (told()).
 *  - The guest notices nothing.  QMetal include/qmu/qmetal_unified.h: qmu_vk_consume_current_frame_signal must finish
 *    in every delivery of new_frame_signal; the guest's own completions (schedule_display_completion) run in order.
 *  - Reference QEMU hw/display/apple-gfx.m: a new frame is encoded, or dropped at two pending frames: a frame that is
 *    not copied is an outcome the guest already has.
 *  - QMetal host work: qmu_session_current_host_work exists only inside a Session scope; a call from outside takes a
 *    root (qmu_session_acquire_host_work).  A nonpositive encode owes no callback.
 *
 *  OW-01 a device starts wanted: every frame is copied, as before v8; FRESH at once
 *  OW-02 nobody: 100 frames: none prepared, copied or announced; all 100 signals acknowledged, 100 guest completions
 *        run in order; the report counts output_skipped=100
 *  OW-03 somebody again: NOT_YET, exactly one picture is made and announced, FRESH, the guest's newest frame
 *  OW-04 off and on with no guest frame between: the same, one picture; the guest's next frame is copied as usual
 *  OW-05 somebody comes in the middle of an older copy: that one is announced but not FRESH; the one behind it is
 *  OW-06 gone and back at once, three times: ends with the newest frame, nothing stays pending
 *  OW-07 a mode change while nobody looks: the new (black) surface is announced with its size and is not FRESH; then the
 *        guest's frame in the new size
 *  OW-08 QMetal rejects the prepare: the front keeps its picture, not FRESH; asked again without a guest frame: made
 *  OW-09 a stopped device: -ESHUTDOWN, no host work taken, nothing made; running again: asked again, made
 *  OW-10 a device reset while nobody looks, every buffer held: the old picture that still is the front is never FRESH
 *  OW-11 no free buffer (KMS-ZC-FLIP-01, the picture waits in the staging copy): NOT_YET; FRESH once it is published
 *  OW-12 a guest slot's port: -ENOTSUP, port 0 unchanged
 *  OW-13 the plugin's own frame diagnostics (AGFX_FRAME_CONTENT) read every picture: ALWAYS, all copied
 *  OW-14 a copy under way when the last viewer goes ends as usual: announced, its references returned
 *  OW-15 a mode change while nobody looks and no guest frame after it: the guest's last frame in the new size
 *  OW-16 the encode of an older frame is rejected, before and after somebody came back: not FRESH, the newer one is made
 *  OW-17 the fresh picture waits in the staging copy and a new mode discards it: asked again, made in the new mode
 *  OW-18 a read that gives no pixels: the front keeps its picture, not FRESH; asked again, it is made
 *  OW-19 the last viewer goes before the asked copy began: nothing is made, and it is no skipped frame
 *  OW-20 the display is asleep: the copy is made and FRESH, the scanout is off; after the wake the newest frame
 *  OW-21 a compatibility producer's picture is of no known age: never FRESH
 *  OW-22 a signal is acknowledged and its handler has not run yet when somebody comes: FRESH only with that frame
 *  OW-23 somebody comes, goes and comes back while the first copy runs: that copy does not answer the second
 *  OW-24 one fetch brings the buffer, its number and whether it is fresh: before its frame_ready arrived (the same number
 *        then), after a new mode (the black surface, the next number, not fresh), with an older picture in front
 *  OW-25 a guest that changes mode and draws all the time, 1.5 s of fetches: what is called fresh is always a whole frame
 *        of the guest in the fetched geometry, and one number is one picture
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
static bool ready_gate;                    /* the host's frame_ready() is on its way and has not arrived */
static unsigned announcing;                /* the seq it was called with last */
static void d_ready(void *h, const qdp_frame_info *f)
{
    (void)h;
    pthread_mutex_lock(&qlock); announcing = (unsigned)f->seq; pthread_mutex_unlock(&qlock);
    while (is(&ready_gate)) g_usleep(500);
    pthread_mutex_lock(&qlock); ready++; pthread_mutex_unlock(&qlock);
}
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
    if (f) { f->done = done; f->ctx = ctx; live_frames++; }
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
    p->value = guest_value;                /* selected here, not at the prepare */
    const bool h = hold, no = encode_reject;
    if (h && !no) held[nheld++] = p;
    pthread_mutex_unlock(&qlock);
    if (no) { g_free(p); return -1; }      /* definitely unsubmitted: no callback will come */
    if (!h) { complete(p); g_free(p); }
    return 1;
}
/* the copies held in flight end; the ones behind them are held again if again */
static void complete_held(bool again)
{
    tframe *l[8]; unsigned n;

    pthread_mutex_lock(&qlock); n = nheld; memcpy(l, held, sizeof(l)); nheld = 0; hold = again; pthread_mutex_unlock(&qlock);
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

/* the host's side.  Before v8 (and the experiments under the number 7) it cannot say or ask anything */
#if QDP_ABI_VERSION >= 7
#define FRESH QDP_OUTPUT_FRESH
#define NOT_YET QDP_OUTPUT_NOT_YET
#define ALWAYS QDP_OUTPUT_ALWAYS
static int wanted(PvgState *s, uint32_t port, bool w) { return qdp_plugin_v1()->output_wanted(s, port, w); }
#else
enum { NOT_YET, FRESH, ALWAYS };
static int wanted(PvgState *s, uint32_t port, bool w) { (void)s; (void)port; (void)w; return -ENOSYS; }
#endif
static int nobody(PvgState *s) { turn(s); return wanted(s, 0, false); }     /* (the guest's signals so far are handled) */
static int somebody(PvgState *s) { return wanted(s, 0, true); }             /* and asked again */
static uint32_t shown(PvgState *s, qdp_scanout *o)
{
    uint32_t v = 0xdeadbeef;
    if (pvg_get_scanout(s, o) && o->enabled && pread(o->fd, &v, 4, o->offset) != 4) v = 0xdeadbeef;
    return v;
}
/* the host waits, as qdev-host does: it asks, and fetches when told FRESH.  The value it shows; 0xbad: never told */
static uint32_t told(PvgState *s, int *asked)
{
    qdp_scanout o;

    for (*asked = 1; *asked <= 4; ++*asked) {
        const int r = somebody(s);
        if (r == FRESH) return shown(s, &o);
        if (r != NOT_YET) break;
        follow(s);
    }
    return 0xbad;
}
/* the fetch that says what it brings.  Before v8 there is none: the answer, then the fetch, no number */
typedef struct { qdp_scanout o; uint64_t seq; bool fresh; uint32_t v; } fetched_t;
static fetched_t fetched(PvgState *s)
{
    fetched_t f = { .v = 0xdeadbeef };
#if QDP_ABI_VERSION >= 8
    qdp_scanout_state st;
    qdp_plugin_v1()->get_scanout_state(s, &f.o, &st);
    f.seq = st.seq; f.fresh = st.fresh;
#else
    f.fresh = somebody(s) == FRESH;
    pvg_get_scanout(s, &f.o);
#endif
    if (f.o.enabled && pread(f.o.fd, &f.v, 4, f.o.offset) != 4) f.v = 0xdeadbeef;
    return f;
}
static bool report_has(PvgState *s, const char *t)
{
    static char b[16384];
    return pvg_backend_report(s, b, sizeof(b)) && strstr(b, t);
}
static bool nothing_left(PvgState *s)
{
    return q(&live_frames) == 0 && pvg_atomic_read(&s->pending_frames) == 0 && !s->deferred_frame_owner.state;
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
    int n;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); }
    check(q(&copies) == 3 && q(&ready) == 3 && shown(s, &o) == 3, "OW-01 starts wanted: 3 frames, %u copied, %u announced, "
          "shown %u", q(&copies), q(&ready), shown(s, &o));
    check(somebody(s) == FRESH, "OW-01 the host need not wait for anything");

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
    const int in = somebody(s);
    follow(s);
    check(in == NOT_YET && q(&prepares) == p0 + 1 && q(&copies) == c0 + 1 && q(&ready) == r0 + 1 && q(&roots) == roots0 + 1,
          "OW-03 somebody: %d, one picture made without a new guest frame: %u prepared, %u copied, %u announced", in,
          q(&prepares) - p0, q(&copies) - c0, q(&ready) - r0);
    check(told(s, &n) == 199 && n == 1 && q(&prepares) == p0 + 1, "OW-03 then FRESH, the guest's newest frame (199): %u",
          shown(s, &o));
    check(report_has(s, " output_skipped=100 "), "OW-03 the fresh picture is no skipped frame");

    const unsigned p1 = q(&prepares);
    (void)nobody(s);
    const uint32_t v = told(s, &n);
    check(v == 199 && n == 2 && q(&prepares) == p1 + 1, "OW-04 off and on with no guest frame between: %u, asked %d times, %u "
          "made", v, n, q(&prepares) - p1);
    guest_present(s, 500); follow(s);
    check(shown(s, &o) == 500 && q(&prepares) == p1 + 2, "OW-04 the next guest frame is copied as usual: %u", shown(s, &o));
    check(wanted(s, 1, false) == -ENOTSUP && wanted(s, 7, true) == -ENOTSUP, "OW-12 a slot's port: -ENOTSUP");
    guest_present(s, 501); follow(s);
    check(shown(s, &o) == 501, "OW-12 port 0 unchanged by it: %u", shown(s, &o));
}

static void case_mid_frame(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    set(&hold, true);
    guest_present(s, 2);                   /* under way */
    wait_for(s, &nheld, 1);
    const unsigned r0 = q(&ready), p0 = q(&prepares);
    (void)nobody(s);
    guest_present(s, 3);                   /* nobody looks */
    turn(s);
    const int in = somebody(s), twice = somebody(s);   /* a viewer, with frame 2 still under way */
    turn(s);
    complete_held(true);                   /* frame 2 ends; the one behind it is held */
    wait_for(s, &nheld, 1);
    const unsigned behind = q(&nheld);     /* without being asked for again */
    const int mid = somebody(s);
    const uint32_t v = shown(s, &o);
    check(in == NOT_YET && twice == NOT_YET && mid == NOT_YET && v == 2 && q(&ready) == r0 + 1, "OW-05 a viewer in the middle "
          "of a copy: %d; that one (%u) is announced (%u), still %d", in, v, q(&ready) - r0, mid);
    complete_held(false); follow(s);
    check(behind == 1 && told(s, &n) == 3 && n == 1 && q(&prepares) == p0 + 1, "OW-05 the next one, right behind it (%u), is "
          "FRESH: %u; asked three times, %u made", behind, shown(s, &o), q(&prepares) - p0);

    set(&hold, true);
    guest_present(s, 4);
    wait_for(s, &nheld, 1);
    const unsigned r1 = q(&ready);
    (void)nobody(s);
    complete_held(false); follow(s);
    check(q(&ready) == r1 + 1 && shown(s, &o) == 4 && nothing_left(s), "OW-14 the last viewer goes in the middle of a copy: it "
          "ends as usual (announced %u, shown %u, %u reference(s) left)", q(&ready) - r1, shown(s, &o), q(&live_frames));

    uint32_t last = 0;
    const unsigned p1 = q(&prepares);
    for (uint32_t i = 0; i < 3; i++) {
        (void)nobody(s);
        guest_present(s, last = 10 + i);
        turn(s);
        (void)somebody(s); (void)nobody(s); (void)somebody(s);
    }
    follow(s);
    check(told(s, &n) == last && nothing_left(s), "OW-06 gone and back at once, three times: shown %u (%u), %u made",
          shown(s, &o), last, q(&prepares) - p1);

    /* OW-23 */
    (void)nobody(s);
    guest_present(s, 20); turn(s);
    set(&hold, true);
    (void)somebody(s);
    wait_for(s, &nheld, 1);                /* the first one's copy, of frame 20 */
    (void)nobody(s);
    guest_present(s, 21); turn(s);
    const int back = somebody(s);
    turn(s);
    complete_held(true);
    wait_for(s, &nheld, 1);
    const int first = somebody(s);
    const uint32_t v20 = shown(s, &o);
    complete_held(false); follow(s);
    check(back == NOT_YET && first == NOT_YET && v20 == 20 && told(s, &n) == 21 && n == 1 && nothing_left(s), "OW-23 gone and "
          "back during the first copy: that one (%u) does not answer (%d, %d); then %u", v20, back, first, shown(s, &o));
}

static void case_mode(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    const unsigned r0 = q(&ready), p0 = q(&prepares);
    set_mode(s, 48, 40);
    guest_present(s, 0x77); follow(s);
    const uint32_t black = shown(s, &o);
    check(q(&ready) == r0 + 1 && q(&prepares) == p0 && o.enabled && o.width == 48 && o.height == 40 && black == 0,
          "OW-07 a mode change while nobody looks: announced (%u), %ux%u, black (%u), %u picture(s) made", q(&ready) - r0,
          o.width, o.height, black, q(&prepares) - p0);
    const uint32_t v = told(s, &n);
    (void)shown(s, &o);
    check(v == 0x77 && n == 2 && o.width == 48 && o.height == 40, "OW-07 a viewer: the black surface is not FRESH (asked %d "
          "times); then %ux%u, the guest's frame %x", n, o.width, o.height, v);

    /* the fresh picture is there, and before the host fetched it a larger mode puts a black surface in its place */
    (void)nobody(s);
    (void)somebody(s);
    settle(s);
    set_mode(s, 128, 64);
    set(&hold, true);                                  /* the copy asked for now does not end before the look at the front */
    const int over = somebody(s);
    const uint32_t now = shown(s, &o);
    turn(s);
    complete_held(false);
    check(over == NOT_YET && now == 0 && told(s, &n) == 0x77, "OW-07 a new mode covers a fresh picture nobody fetched: %d with "
          "the black one (%u), then the guest's frame", over, now);
}

static bool racing;
static void *modes_thread(void *p)          /* the guest changes its mode and draws, again and again */
{
    PvgState *s = p;
    for (uint32_t i = 1; is(&racing); i++) {
        set_mode(s, i & 1 ? 48 : 32, 40);
        guest_present(s, i & 1 ? 0x480000 + i : 0x320000 + i);
        g_usleep(300);
    }
    return NULL;
}
static void case_one_fetch(void)
{
    PvgState *s = create_state();
    fetched_t f;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    guest_present(s, 5);
    set(&ready_gate, true);
    const unsigned a0 = q(&announcing);
    unsigned a = a0;
    const int in = somebody(s);
    for (int i = 0; i < 2000 && a == a0; i++) { g_usleep(1000); a = q(&announcing); }
    const int look = somebody(s);
    f = fetched(s);
    check(in == NOT_YET && look == FRESH && f.fresh && f.v == 5 && f.seq == a && a == a0 + 1, "OW-24 the picture is published "
          "(%u) and its frame_ready has not arrived: FRESH (%d), the fetch brings %u, number %u, fresh %d", a, look, f.v,
          (unsigned)f.seq, f.fresh);
    set(&ready_gate, false);
    settle(s);
    check(q(&announcing) == a, "OW-24 the frame_ready that arrives then has the same number (%u)", q(&announcing));

    set_mode(s, 48, 40);
    turn(s);
    f = fetched(s);
    check(!f.fresh && f.v == 0 && f.o.width == 48 && f.seq == q(&announcing) && f.seq == a + 1, "OW-24 a new mode since: the "
          "fetch brings the black surface (%u, %u wide), its own number %u, fresh %d", f.v, f.o.width, (unsigned)f.seq, f.fresh);
    (void)told(s, &n);
    (void)nobody(s);
    set(&hold, true);
    (void)somebody(s);
    turn(s);
    f = fetched(s);
    const bool old = f.fresh;
    complete_held(false);
    follow(s);
    f = fetched(s);
    check(!old && f.fresh && f.v == 5 && f.seq == q(&announcing), "OW-24 somebody new while the older picture is in front: "
          "fresh %d; then %d", old, f.fresh);

    pthread_t t;
    unsigned fresh = 0, stale = 0, bad = 0, moved = 0;
    fetched_t was = f;
    set(&racing, true);
    if (pthread_create(&t, NULL, modes_thread, s)) { perror("pthread_create"); exit(2); }
    for (const gint64 end = g_get_monotonic_time() + 1500000; g_get_monotonic_time() < end;) {
        (void)wanted(s, 0, false);
        (void)somebody(s);
        for (int i = 0; i < 40; i++) {
            f = fetched(s);
            if (f.fresh) fresh++; else stale++;
            /* fresh: a frame of the guest (its last one in the new size too, OW-15), never the black surface, whole in
             * the fetched geometry; one number: one picture */
            uint32_t end = 0;
            if (pread(f.o.fd, &end, 4, f.o.offset + (off_t)f.o.stride * (f.o.height - 1) + 4 * (f.o.width - 1)) != 4) end = 0;
            bad += f.fresh && (!f.v || f.v == 0xdeadbeef || f.v != end);
            moved += f.seq == was.seq && (f.v != was.v || f.o.offset != was.o.offset || f.o.width != was.o.width);
            moved += f.seq < was.seq;
            was = f;
            g_usleep(100);
        }
    }
    set(&racing, false);
    pthread_join(t, NULL);
    check(fresh > 100 && stale > 20 && !bad && !moved && was.seq > 100, "OW-25 modes and frames race with %u fetches: %u fresh, "
          "%u of them not a whole frame of the guest; %u with another picture under the same number", fresh + stale, fresh,
          bad, moved);
}

/* a guest whose display sleeps: its frames stop, and a viewer that comes gets no new one from it */
static void case_asleep(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    guest_present(s, 0x55); follow(s);                 /* the last frame before the sleep; nobody took it */
    set_mode(s, 48, 40);
    follow(s);
    const unsigned p0 = q(&prepares);
    const uint32_t v = told(s, &n);
    (void)shown(s, &o);
    check(v == 0x55 && o.width == 48 && o.height == 40 && q(&prepares) == p0 + 1, "OW-15 a mode change and no guest frame after "
          "it: the guest's last frame (%x) in %ux%u, %u made", v, o.width, o.height, q(&prepares) - p0);

    /* OW-20: the guest's driver says so (QMetal's sleepHandler: mode 0x0) */
    (void)nobody(s);
    guest_present(s, 0x66);
    pvg_loop_run_sync(s, mode_call, &(ModeArg){ s, 0, 0 });
    const unsigned r1 = q(&ready);
    const int in = somebody(s);
    follow(s);
    const int dark = somebody(s);
    const fetched_t asleep = fetched(s);
    check(in == NOT_YET && dark == NOT_YET && !asleep.o.enabled && !asleep.fresh && q(&ready) == r1 + 1,
          "OW-20 asleep: %d, then %d with its frame_ready (%u); enabled %d, fresh %d",
          in, dark, q(&ready) - r1, asleep.o.enabled, asleep.fresh);
    set_mode(s, 64, 32);                               /* the wake: the mode again, then the current frame's signal */
    guest_signal(s); follow(s);
    check(shown(s, &o) == 0x66 && o.enabled, "OW-20 after the wake: the guest's newest frame (%x)", shown(s, &o));
}

static uint32_t hold_buffers(PvgState *s, uint32_t bits)
{
    pthread_mutex_lock(&s->scan.lock);
    const uint32_t was = s->scan.reserved;
    s->scan.reserved = bits;
    pthread_mutex_unlock(&s->scan.lock);
    return was;
}
static void deliver_call(void *o) { pvg_scanout_deliver_owed(o); }

static void case_failures(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    guest_present(s, 2); follow(s);
    set(&reject, true);
    const int in = somebody(s);
    follow(s);
    const int still = somebody(s);
    settle(s);
    const uint32_t v = shown(s, &o);
    set(&reject, false);
    check(in == NOT_YET && still == NOT_YET && v == 1, "OW-08 the picture is rejected by QMetal: %d, the front keeps its picture "
          "(%u), it is not told as FRESH: %d", in, v, still);
    check(told(s, &n) == 2 && n == 2, "OW-08 asked again, with no new guest frame: made (%u)", shown(s, &o));

    (void)nobody(s);
    guest_present(s, 3); follow(s);
    set(&no_pixels, true);
    (void)somebody(s);
    follow(s);
    const int empty = wanted(s, 0, true);
    settle(s);
    const uint32_t v18 = shown(s, &o);
    set(&no_pixels, false);
    check(empty == NOT_YET && v18 == 2 && told(s, &n) == 3, "OW-18 a read without pixels: %d, the front keeps %u; asked again: %u",
          empty, v18, shown(s, &o));

    (void)nobody(s);
    guest_present(s, 4); follow(s);
    __atomic_store_n(&s->unavailable_reason, "test", __ATOMIC_RELEASE);
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
    const unsigned p1 = q(&prepares), w1 = q(&roots);
    const int stopped = somebody(s), again = somebody(s);
    follow(s);
    check(stopped == -ESHUTDOWN && again == -ESHUTDOWN && q(&prepares) == p1 && q(&roots) == w1 && shown(s, &o) == 3,
          "OW-09 a stopped device: %d at once, the last picture (%u) stays; %u made, %u host work taken", stopped, shown(s, &o),
          q(&prepares) - p1, q(&roots) - w1);
    __atomic_store_n(&s->device_unavailable, false, __ATOMIC_RELEASE);
    check(told(s, &n) == 4, "OW-09 it runs again: asked again, made (%u)", shown(s, &o));
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
    const int stopped_with_front = somebody(s);
    const fetched_t fallback = fetched(s);
    check(stopped_with_front == -ESHUTDOWN && !fallback.fresh && fallback.o.enabled && fallback.v == 4,
          "OW-09 a published front stays available for fallback after stop: status %d, fresh %d, pixels %u",
          stopped_with_front, fallback.fresh, fallback.v);
    __atomic_store_n(&s->device_unavailable, false, __ATOMIC_RELEASE);

    /* OW-10: the display is torn down and made again in the same mode; every buffer is held, so the old picture still is
     * the front, and the new Session has not presented yet when the viewer comes */
    (void)nobody(s);
    guest_present(s, 5); follow(s);
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    const uint32_t kept = hold_buffers(s, (1u << s->scan.nslots) - 1);
    set_mode(s, 32, 32);
    const int r1 = somebody(s);
    settle(s);
    const int r2 = somebody(s);
    settle(s);
    const uint32_t old = shown(s, &o);
    hold_buffers(s, kept);
    pvg_loop_run_sync(s, deliver_call, s);
    follow(s);
    check(r1 == NOT_YET && r2 == NOT_YET && old == 4 && told(s, &n) == 5, "OW-10 a device reset with every buffer held: the old "
          "picture (%u) is the front and never FRESH (%d, %d); then %u", old, r1, r2, shown(s, &o));
}

/* OW-16: frame A's encode is rejected in its worker, frame B was signalled while nobody looked */
static void case_late_rejection(void)
{
    for (int back_first = 0; back_first < 2; back_first++) {
        PvgState *s = create_state();
        qdp_scanout o;
        int n, at = NOT_YET;

        guest_present(s, 1); follow(s);
        set(&encode_gate, true); set(&encode_reject, true);
        guest_present(s, 2);               /* A */
        wait_for(s, &encoding, 1);
        (void)nobody(s);
        guest_present(s, 3);               /* B, skipped */
        turn(s);
        if (back_first) { at = somebody(s); turn(s); }
        set(&encode_gate, false);          /* A is rejected now */
        for (int i = 0; i < 500 && q(&encoding); i++) g_usleep(1000);
        g_usleep(20000);
        set(&encode_reject, false);
        if (!back_first) settle(s);
        const uint32_t v = shown(s, &o);
        if (!back_first) at = somebody(s);
        const uint32_t end = told(s, &n);
        check(at == NOT_YET && (v == 1 || back_first) && end == 3 && nothing_left(s), "OW-16 an older frame's rejected encode, "
              "the viewer back %s it: %d with %u; then %u", back_first ? "before" : "after", at, v, end);
    }
}

static void case_no_buffer(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); settle(s); (void)shown(s, &o); }
    (void)nobody(s);
    guest_present(s, 4); settle(s);
    uint32_t kept = hold_buffers(s, (1u << s->scan.nslots) - 1);
    const int in = somebody(s);
    settle(s);
    const int waits = somebody(s);
    settle(s);
    const uint32_t old = shown(s, &o);
    check(in == NOT_YET && waits == NOT_YET && old == 3 && s->scan.owed_frame, "OW-11 no free buffer: the fresh picture waits in "
          "the staging copy: %d, %d (shown still %u)", in, waits, old);
    hold_buffers(s, kept);
    const unsigned r0 = q(&ready);
    pvg_loop_run_sync(s, deliver_call, s);
    const int end = somebody(s);
    check(end == FRESH && shown(s, &o) == 4 && q(&ready) == r0 + 1, "OW-11 published once a buffer is free: %d, %u, announced %u",
          end, shown(s, &o), q(&ready) - r0);

    /* OW-17 */
    (void)nobody(s);
    guest_present(s, 5); settle(s);
    kept = hold_buffers(s, (1u << s->scan.nslots) - 1);
    (void)somebody(s);
    settle(s);                                         /* frame 5 is in the staging copy */
    const bool staged = s->scan.owed_frame;
    set_mode(s, 48, 40);                               /* discards it; the new surface waits for a buffer as well */
    hold_buffers(s, kept);
    pvg_loop_run_sync(s, deliver_call, s);
    const uint32_t black = shown(s, &o);
    const int over = somebody(s);
    const uint32_t v = told(s, &n);
    (void)shown(s, &o);
    check(staged && black == 0 && over == NOT_YET && v == 5 && o.width == 48 && o.height == 40, "OW-17 a new mode discards the "
          "staged picture (%d): %d with the black surface; asked again with no new guest frame: %u in %ux%u", staged, over, v,
          o.width, o.height);
}

static bool loop_gate;
static void gate_call(void *o) { (void)o; while (is(&loop_gate)) g_usleep(500); }
static void shut_loop(PvgState *s)                     /* the device loop is busy until loop_gate is cleared */
{
    set(&loop_gate, true);
    scope++; pvg_schedule_host_bh(s, gate_call, NULL); scope--;
}
static void case_loop_latch(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    guest_present(s, 2); follow(s);
    const unsigned p0 = q(&prepares);
    shut_loop(s);
    const int in = somebody(s);
    (void)wanted(s, 0, false);
    set(&loop_gate, false);
    follow(s);
    check(in == NOT_YET && q(&prepares) == p0 && report_has(s, " output_skipped=1 "), "OW-19 the viewer goes before its picture "
          "began (%d): %u made, and only the guest's own frame counts as skipped", in, q(&prepares) - p0);

    /* OW-22: frame 3 is signalled and acknowledged, its handler waits behind the gate; then somebody comes */
    const unsigned a0 = q(&consumes);
    shut_loop(s);
    guest_present(s, 3);
    const unsigned acked = q(&consumes) - a0;
    const int latch = somebody(s);
    const uint32_t v = shown(s, &o);
    set(&loop_gate, false);
    const uint32_t end = told(s, &n);
    check(acked == 1 && latch == NOT_YET && v == 1 && end == 3 && nothing_left(s), "OW-22 a signal acknowledged (%u) and not yet "
          "handled: %d with %u in front; then %u", acked, latch, v, end);
}

static void case_compat_picture(void)
{
    PvgState *s = create_state();
    qdp_scanout o;
    int n;

    guest_present(s, 1); follow(s);
    (void)nobody(s);
    set(&reject, true);                                /* no copy of the plugin's own for now */
    (void)somebody(s);
    settle(s);
    const uint32_t w = s->fb_width, h = s->fb_height;
    uint32_t *px = g_new(uint32_t, (size_t)w * h);
    for (size_t i = 0; i < (size_t)w * h; i++) px[i] = 0x77;
    const qmu_render_frame_completion c = { .pixels = px, .width = w, .height = h, .stride = w * 4, .frame_expected = 1 };
    scope++; pvg_render_frame_complete(s, &c); scope--;
    follow(s);
    g_free(px);
    const uint32_t v = shown(s, &o);
    const int in = somebody(s);
    settle(s);
    set(&reject, false);
    const uint32_t then = told(s, &n);
    check(v == 0x77 && in == NOT_YET && then == 1, "OW-21 a picture QMetal brought by itself (%x) does not answer (%d): then a "
          "copy of the plugin's own: %x", v, in, then);
}

static void case_diagnostics(void)
{
    setenv("AGFX_FRAME_CONTENT", "1", 1);
    PvgState *s = create_state();

    const int no = nobody(s);
    for (uint32_t v = 1; v <= 3; v++) { guest_present(s, v); follow(s); }
    check(no == ALWAYS && somebody(s) == ALWAYS && q(&copies) == 3 && report_has(s, " output_skipped=0 "), "OW-13 frame "
          "diagnostics on: the host is told (%d), %u of 3 frames copied with nobody looking, none skipped", no, q(&copies));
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
            run(case_late_rejection) | run(case_no_buffer) | run(case_loop_latch) | run(case_compat_picture) |
            run(case_diagnostics) | run(case_one_fetch);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
