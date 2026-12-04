/* D-DISPD1-FINAL-RELEASE (KMS-ZC-FLIP-01 1254Z ruling): a DISP-D1 destination returns to the scanout producer only at
 * its frame's FINAL release.
 *
 * The production uniq-vgpu.c is compiled in (as the other scanout tests do), with UVG_DISP_D1_DEST=1; the device loop
 * is the production pvg_loop_thread and the attach is the production pvg_attach_scanout_destination.  Boundary
 * doubles, explicit in scope: QMetal's owned display frame (FakeFrame: a reference count and the registered
 * notification), its attach entry points (record the bytes and notification, return 1), its terminal read (fills the
 * destination with a value), its frame release (drops one reference; the last one calls the notification), and the
 * host's frame_ready (counted).  The double models QMetal f3010b4/de8b41df's owner semantics, it is not QMetal: the
 * real ordering is covered by QMetal's own DISP-D1-05..08 on a real device.  No GPU, guest, Session, DRM device or
 * host process is used here; this is not E2E evidence.
 *
 * Oracle (independent of the plugin): QMetal include/qmu/qmu_owned_display_frame.h (f3010b4) - "While attached, the
 * caller must not write or unmap the bytes until the frame's final release"; "Exactly one pre-established frame
 * reference transfers at callback invocation.  The original native owner separately protects the full callback
 * through RETURN" - so the device loop's release of the transferred reference need not be the final one; QMetal
 * qmu_vulkan.cpp:14341-14353 (native reference released after done() RETURN on QMetal's thread) and :15803-15850
 * (a non-final release returns early; the destination is returned only by the final release).
 *   F-01 a published destination (now the front) is neither written nor reused while the native reference is held,
 *        and an owed frame reaches it after the final release with no later event;
 *   F-02 a dropped destination of a retired generation keeps that generation mapped until the final release;
 *   F-03 an unsubmitted frame's destination returns only at the release of the caller's last reference;
 *   F-04 without the notifying entry point nothing is attached (the copy path);
 *   F-05 a final release made by the device loop itself (native reference already gone) returns the slot.
 */
#include "uniq-vgpu.c"
#include <time.h>
#ifndef PVG_D1_FINAL_RELEASE   /* a producer without the final-release return (the RED build): same double, no notify */
typedef struct PvgDestRelease { uint32_t size, flags; void (*released)(void *); void *context; } PvgDestRelease;
#endif

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    checks++; failures += !ok;
}

typedef struct FakeFrame {
    int refs;                   /* QMetal frame references the double models */
    bool has_release;
    PvgDestRelease rel;
    void *bytes;
    unsigned notified;
} FakeFrame;
#define H(ff) ((qmu_owned_display_frame *)(void *)(ff))
static unsigned ready_calls;
static void test_frame_ready(void *host, const qdp_frame_info *f) { (void)host; (void)f; ready_calls++; }
static void fake_drop(FakeFrame *ff)      /* one reference; the last is the final release */
{
    if (--ff->refs == 0 && ff->has_release) {
        ff->notified++;
        ff->rel.released(ff->rel.context);
    }
}
static void test_release(qmu_owned_display_frame *frame) { fake_drop((FakeFrame *)(void *)frame); }
static int attach_result = 1;      /* what QMetal's attach returns: 1 attached, 0 refused, -1 error */
static int test_attach_notify(qmu_owned_display_frame *f, void *bytes, size_t length, uint32_t stride, int fd,
                              uint64_t off, const void *release)
{
    FakeFrame *ff = (FakeFrame *)(void *)f;
    (void)length; (void)stride; (void)fd; (void)off;
    if (attach_result != 1) return attach_result;   /* not attached: QMetal never notifies (header) */
    ff->bytes = bytes;
    if (release) { ff->rel = *(const PvgDestRelease *)release; ff->has_release = true; }
    return 1;
}
static int test_attach_fd(qmu_owned_display_frame *f, void *bytes, size_t length, uint32_t stride, int fd,
                          uint64_t off)
{
    return test_attach_notify(f, bytes, length, stride, fd, off, NULL);
}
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
static struct qmu_vulkan_ctx *test_get_vulkan(qmu_session *s) { (void)s; return NULL; }
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = test_frame_ready };
static struct pvg_qmu_vt vt;
static pthread_t loop;

static PvgState *create_state(bool notify)
{
    PvgState *s = calloc(1, sizeof(*s));
    if (!s || pvg_scanout_init(s, 32 * 128)) { perror("pvg_scanout_init"); exit(2); }
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;
    s->host_ops = &hops; pvg_atomic_set(&s->host_open, 1);
    memset(&vt, 0, sizeof(vt));
    vt.display_copy_selected_current_target = test_terminal_copy;
    vt.owned_display_frame_release = test_release;
    vt.session_get_vulkan = test_get_vulkan;
    vt.display_frame_attach_destination_fd = test_attach_fd;      /* the older entry point: present in both builds */
#ifdef PVG_D1_FINAL_RELEASE
    if (notify) vt.display_frame_attach_destination_notify = test_attach_notify;
#endif
    pvg_qvt = &vt;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
#ifdef PVG_D1_FINAL_RELEASE_R2
    if (pvg_scanout_final_start(s)) { perror("pvg_scanout_final_start"); exit(2); }
#endif
    ready_calls = 0;
    attach_result = 1;
    return s;
}
static void destroy_state(PvgState *s)
{
#ifdef PVG_D1_FINAL_RELEASE_R2
    pvg_scanout_final_stop(s);    /* before the loop: pending final releases are handed to it first */
#endif
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots); close(s->scan.fd);
    pvg_qvt = NULL; free(s);
}
/* predicates run ON the device loop (a synchronous loop job after every job queued before) */
typedef bool (*LoopPred)(PvgState *, const void *);
typedef struct { PvgState *s; LoopPred pred; const void *arg; bool result; } LoopEval;
static void loop_eval(void *opaque) { LoopEval *e = opaque; e->result = e->pred(e->s, e->arg); }
static bool on_loop(PvgState *s, LoopPred pred, const void *arg)
{
    LoopEval e = { s, pred, arg, false };
    pvg_loop_run_sync(s, loop_eval, &e);
    return e.result;
}
/* every final-release notification posted so far has been handed to the device loop (its settle job queued); the
 * final-release thread is the one asynchronous hop, bounded here at 2 s */
static bool final_handed(PvgState *s)
{
#ifdef PVG_D1_FINAL_RELEASE_R2
    for (int i = 0; i < 2000; i++) {
        if (__atomic_load_n(&s->scan.final_handed, __ATOMIC_ACQUIRE) ==
            __atomic_load_n(&s->scan.final_posted, __ATOMIC_ACQUIRE)) return true;
        struct timespec ms = { 0, 1000000 }; nanosleep(&ms, NULL);
    }
    return false;
#else
    (void)s; return true;
#endif
}
/* on_loop until pred holds, at most 16 rounds; each round first waits for the final-release hand-over, then runs
 * every job queued before it */
static bool settle_until(PvgState *s, LoopPred pred, const void *arg)
{
    for (int i = 0; i < 16; i++) {
        if (!final_handed(s)) return false;
        if (on_loop(s, pred, arg)) return true;
    }
    return false;
}
/* pred holds on the device loop in each of 4 rounds: every job a round's jobs queue (completion -> settle -> owed)
 * runs before the next round, so a premature return would be seen */
static bool holds(PvgState *s, LoopPred pred, const void *arg)
{
    for (int i = 0; i < 4; i++) if (!final_handed(s) || !on_loop(s, pred, arg)) return false;
    return true;
}
typedef struct { PvgState *s; unsigned char v; uint32_t w; } FrameArg;
static void compat_frame_call(void *opaque)
{
    FrameArg *a = opaque;
    size_t n = (size_t)a->w * a->w * 4;
    uint8_t *px = malloc(n); memset(px, a->v, n);
    PvgFrameJob job = { .state = a->s, .pixels = px, .width = a->w, .height = a->w, .stride = a->w * 4 };
    (void)pvg_apply_staged_frame(a->s, &job);
    free(px);
}
static void frame_w(PvgState *s, unsigned char v, uint32_t w) { FrameArg a = { s, v, w }; pvg_loop_run_sync(s, compat_frame_call, &a); }
static int fetch(PvgState *s)
{
    qdp_scanout out;
    if (!pvg_get_scanout(s, &out) || !out.enabled) return -1;
    return (int)(out.offset / s->scan.slot_size);
}
static bool bytes_are(const uint8_t *p, unsigned char v, size_t n)
{
    for (size_t k = 0; k < n; k++) if (p[k] != v) return false;
    return true;
}
/* the production attach on the device loop, for one frame job and one fake QMetal frame */
typedef struct { PvgState *s; FakeFrame *ff; PvgFrameJob *job; } AttachArg;
static void attach_call(void *opaque) { AttachArg *a = opaque; pvg_attach_scanout_destination(a->s, H(a->ff), a->job); }
static PvgFrameJob *attach(PvgState *s, FakeFrame *ff)
{
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);
    job->state = s; job->frame_expected = true;
    AttachArg a = { s, ff, job };
    pvg_loop_run_sync(s, attach_call, &a);
    return job;
}
/* QMetal's done(): the transferred reference goes to the envelope the device loop runs and releases */
static void complete(PvgState *s, FakeFrame *ff, PvgFrameJob *job)
{
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = H(ff);
    job->terminal_frame = H(ff);
    pvg_loop_enqueue(s, envelope);
}
typedef struct { int slot; unsigned char v; unsigned ready; FakeFrame *ff; } SlotState;
static bool p_reserved_unwritten(PvgState *s, const void *x)
{
    const SlotState *k = x;
    return (s->scan.reserved & (1u << k->slot)) && bytes_are(pvg_scanout_buffer(s, k->slot), k->v, 4096) &&
           k->ff->notified == 0;
}
static bool p_returned(PvgState *s, const void *x)
{
    const SlotState *k = x;
    return !(s->scan.reserved & (1u << k->slot)) && !(s->scan.returning & (1u << k->slot));
}

static void test_published_destination(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); int a = fetch(s);                  /* held = A */
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (a < 0 || c < 0 || c == a) { fprintf(stderr, "invalid fixture a=%d c=%d\n", a, c); exit(2); }
    ff.refs = 2;                     /* done(): the transferred reference + the native one held through RETURN */
    terminal_value = 0x7e;
    complete(s, &ff, job);           /* the loop applies (C becomes the front) and releases ONE reference */
    SlotState k = { c, 0x7e, 0, &ff };
    bool published = holds(s, p_reserved_unwritten, &k) && s->scan.front == c && ff.refs == 1;
    frame_w(s, 0xB2, 32); int x = fetch(s);                   /* held = X, prev_held = A, C is not front any more */
    frame_w(s, 0xD4, 32);                                     /* no buffer is free unless C is reused */
    check(published && x >= 0 && x != c && holds(s, p_reserved_unwritten, &k),
          "F-01a a published DISP-D1 destination stays reserved and unwritten while QMetal's native reference "
          "outlives the device loop's release (a later frame is owed instead of written into it)");
    unsigned before = ready_calls;
    fake_drop(&ff);                  /* QMetal's thread: the native reference after done() RETURN: final */
    SlotState r = { c, 0, before, &ff };
    bool returned = settle_until(s, p_returned, &r);
    check(returned && ff.notified == 1 && on_loop(s, p_returned, &r),
          "F-01b the final release (on another thread) returns the slot exactly once");
    check(s->scan.front == c && bytes_are(pvg_scanout_buffer(s, c), 0xD4, 4096) && ready_calls == before + 1,
          "F-01c the owed frame is published into it after that release, with no later guest frame or fetch");
    destroy_state(s);
}

static void grow_call(void *opaque) { pvg_publish_display_mode(opaque, 64, 64, 0, 0); }
static bool p_gen1_kept(PvgState *s, const void *x)
{
    const int *fd = x;
    for (unsigned i = 0; i < G_N_ELEMENTS(s->scan.retired); i++)
        if (s->scan.retired[i].used && s->scan.retired[i].fd == *fd) return true;
    return false;
}
static bool p_gen1_freed(PvgState *s, const void *x) { return !p_gen1_kept(s, x); }
static void test_dropped_retired_generation(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    int gen1_fd = s->scan.fd;
    uint8_t *cbuf = pvg_scanout_buffer(s, c);
    memset(cbuf, 0x5c, 4096);
    pvg_loop_run_sync(s, grow_call, s);                       /* growth: generation 2 */
    s->rendering_frame_width = s->rendering_frame_height = 64;   /* the guest renders in the new mode */
    fetch(s); frame_w(s, 0xB2, 64);
    fetch(s);                                                 /* held/prev_held both in generation 2 */
    ff.refs = 2;
    complete(s, &ff, job);           /* dropped (its destination's generation retired); the loop releases ONE ref */
    if (s->scan.held_gen != s->scan.gen || s->scan.prev_held_gen != s->scan.gen) {
        fprintf(stderr, "invalid fixture: a fetched buffer is still of generation 1\n"); exit(2);
    }
    bool kept = holds(s, p_gen1_kept, &gen1_fd) && ff.refs == 1 && ff.notified == 0;
    check(kept && fcntl(gen1_fd, F_GETFD) != -1 && bytes_are(cbuf, 0x5c, 4096),
          "F-02a a dropped destination of a retired generation keeps that generation mapped and unwritten while "
          "QMetal's native reference is held");
    fake_drop(&ff);
    check(settle_until(s, p_gen1_freed, &gen1_fd) && ff.notified == 1,
          "F-02b the final release frees that generation");
    destroy_state(s);
}

static void free_call(void *opaque) { pvg_free_frame_job(opaque); }
static void test_unsubmitted(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    memset(pvg_scanout_buffer(s, c), 0x5c, 4096);
    ff.refs = 1;                                              /* the caller's prepare reference */
    pvg_loop_run_sync(s, free_call, job);                     /* the unsubmitted completion is discarded first */
    SlotState k = { c, 0x5c, 0, &ff };
    check(holds(s, p_reserved_unwritten, &k),
          "F-03a an unsubmitted frame's destination stays reserved while the caller's reference is held");
    fake_drop(&ff);                                           /* the render worker's release: final */
    check(settle_until(s, p_returned, &k) && ff.notified == 1,
          "F-03b it returns at that release");
    destroy_state(s);
}

static void test_no_notify(void)
{
    PvgState *s = create_state(false);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    check(job->dest_slot1 == 0 && s->scan.reserved == 0 && ff.bytes == NULL,
          "F-04 old-symbol fallback: a QMetal without the notifying export gets nothing attached (copy path)");
    g_free(job);
    destroy_state(s);
}

static void test_loop_final(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    ff.refs = 2;
    fake_drop(&ff);                                           /* the native reference already returned */
    terminal_value = 0x7e;
    complete(s, &ff, job);                                    /* the loop's release is the final one */
    SlotState k = { c, 0, 0, &ff };
    check(settle_until(s, p_returned, &k) && ff.notified == 1 && s->scan.front == c,
          "F-05 a final release made on the device loop itself returns the slot (no deadlock, once)");
    destroy_state(s);
}

#ifdef PVG_D1_FINAL_RELEASE
/* F-06 (1331Z): the notification must not block - called while the scanout lock and the device loop's lock are held
 * by another thread, it returns; the slot is returned once they are released. */
typedef struct { void *ctx; volatile bool returned; } CallArg;
static void *call_released(void *opaque)
{
    CallArg *a = opaque;
    pvg_scanout_destination_released(a->ctx);
    a->returned = true;
    return NULL;
}
static void test_callback_under_contention(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    ff.refs = 1;
    pthread_mutex_lock(&s->scan.lock);
    pthread_mutex_lock(&s->loop_lock);
    CallArg a = { ff.rel.context, false };
    pthread_t t;
    if (pthread_create(&t, NULL, call_released, &a)) { perror("pthread_create"); exit(2); }
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_sec += 2;
    bool returned = pthread_timedjoin_np(t, NULL, &until) == 0 && a.returned;
    pthread_mutex_unlock(&s->loop_lock);
    pthread_mutex_unlock(&s->scan.lock);
    if (!returned) pthread_join(t, NULL);
    check(returned, "F-06a the final-release notification returns while the scanout and device-loop locks are held "
                    "elsewhere (no wait, no allocation)");
    SlotState k = { c, 0, 0, &ff };
    check(settle_until(s, p_returned, &k), "F-06b the slot is returned on the device loop once they are released");
    g_free(job);
    destroy_state(s);
}
/* F-07: an attach QMetal refuses (0) or rejects (-1) reserves nothing and is never notified */
static void test_attach_refused(void)
{
    for (int r = 0; r >= -1; r--) {
        PvgState *s = create_state(true);
        frame_w(s, 0xA1, 32); fetch(s);
        attach_result = r;
        FakeFrame ff = { 0 };
        PvgFrameJob *job = attach(s, &ff);
        check(job->dest_slot1 == 0 && s->scan.reserved == 0 && !ff.has_release,
              r == 0 ? "F-07a a refused attach (0) reserves nothing: copy path, no notification"
                     : "F-07b a rejected attach (-1) reserves nothing: copy path, no notification");
        g_free(job);
        destroy_state(s);
    }
}
#endif
#ifdef PVG_D1_FINAL_RELEASE_R2
/* F-08: a final release notified just before stop is settled: the final-release thread drains into the loop, the
 * loop drains its jobs before stopping */
static void test_drained_at_stop(void)
{
    PvgState *s = create_state(true);
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame ff = { 0 };
    PvgFrameJob *job = attach(s, &ff);
    int c = job->dest_slot1 - 1;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    ff.refs = 1;
    fake_drop(&ff);                           /* the notification, then stop at once */
    pvg_scanout_final_stop(s);
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    check(!(s->scan.reserved & (1u << c)) && !(s->scan.returning & (1u << c)) && s->scan.final_bits == 0,
          "F-08 a final release notified just before stop is settled before the device loop stops");
    g_free(job);
    munmap(s->scan.map, s->scan.slot_size * s->scan.nslots); close(s->scan.fd);
    pvg_qvt = NULL; free(s);
}
#endif

int main(void)
{
    setenv("UVG_DISP_D1_DEST", "1", 1);
    test_published_destination(); test_dropped_retired_generation(); test_unsubmitted(); test_no_notify();
    test_loop_final();
#ifdef PVG_D1_FINAL_RELEASE
    test_callback_under_contention(); test_attach_refused();
#endif
#ifdef PVG_D1_FINAL_RELEASE_R2
    test_drained_at_stop();
#else
    check(false, "F-08 needs the final-release thread's drain at stop (PVG_D1_FINAL_RELEASE_R2)");
#endif
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
