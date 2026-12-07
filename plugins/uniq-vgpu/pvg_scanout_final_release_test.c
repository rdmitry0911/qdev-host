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
 *
 * Caller-side gates of QMetal's producer contract (consultation 184735Z items 2, 4, 5; qmu_owned_display_frame.h at
 * QMetal R8 11571b7dc), the production grow/attach/settle/reap with these doubles:
 *   F-09 D-LOCKORDER: while QMetal's attach holds its import, and while its forget waits, the plugin holds none of its
 *        locks (scanout, device loop, render), and a final-release notification and a device-loop enqueue complete
 *        (header: forget may block for a bounded import or drop; released() must take no lock an attach or forget
 *        holder may hold - so the caller must hold none QMetal's progress needs);
 *   F-10 D-SEAL / D-ALIAS: a generation's mapping is unmapped only after a forget of exactly its range returned and
 *        after every frame attached into it was finally released (header: "the bytes may be unmapped then"); no attach
 *        enters a range after its forget (the admission seal through unmap); one virtual range per backing page, and
 *        a range attached again after its unmap names new backing only then.
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* uniq-vgpu.c's own; these system headers now come first */
#endif
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <pthread.h>
/* F-10 ledger: QMetal-boundary events and the plugin's unmaps, in order (only while ev_on) */
typedef struct { char kind; uintptr_t lo, hi; uint64_t ino, off; } SealEv;
static SealEv seal_ev[256];
static unsigned seal_n;
static bool ev_on;
static pthread_mutex_t seal_lock = PTHREAD_MUTEX_INITIALIZER;
static void seal_add(char kind, uintptr_t lo, uintptr_t hi, uint64_t ino, uint64_t off)
{
    if (!ev_on) return;
    pthread_mutex_lock(&seal_lock);
    if (seal_n < sizeof(seal_ev) / sizeof(seal_ev[0])) seal_ev[seal_n++] = (SealEv){ kind, lo, hi, ino, off };
    pthread_mutex_unlock(&seal_lock);
}
static int seal_munmap(void *addr, size_t len)
{
    seal_add('U', (uintptr_t)addr, (uintptr_t)addr + len, 0, 0);
    return munmap(addr, len);
}
#define munmap seal_munmap
#include "uniq-vgpu.c"
#undef munmap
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
    size_t len;
    unsigned notified;
} FakeFrame;
#define H(ff) ((qmu_owned_display_frame *)(void *)(ff))
static unsigned ready_calls;
static void test_frame_ready(void *host, const qdp_frame_info *f) { (void)host; (void)f; ready_calls++; }
static void fake_drop(FakeFrame *ff)      /* one reference; the last is the final release */
{
    if (--ff->refs == 0 && ff->has_release) {
        ff->notified++;
        seal_add('R', (uintptr_t)ff->bytes, (uintptr_t)ff->bytes + ff->len, 0, 0);   /* released() runs now */
        ff->rel.released(ff->rel.context);
    }
}
static void test_release(qmu_owned_display_frame *frame) { fake_drop((FakeFrame *)(void *)frame); }
static int attach_result = 1;      /* what QMetal's attach returns: 1 attached, 0 refused, -1 error */
static PvgState *ev_state;         /* F-10: the state whose backing identity an attach records */
static void (*attach_hold)(void);  /* F-09: runs inside the attach, as QMetal's held import would */
static int test_attach_notify(qmu_owned_display_frame *f, void *bytes, size_t length, uint32_t stride, int fd,
                              uint64_t off, const void *release)
{
    FakeFrame *ff = (FakeFrame *)(void *)f;
    (void)stride; (void)fd; (void)off;
    if (attach_hold) attach_hold();
    if (attach_result != 1) return attach_result;   /* not attached: QMetal never notifies (header) */
    if (ev_on && ev_state) {   /* the device loop: the current generation's memfd and offset are the backing */
        struct stat st;
        fstat(ev_state->scan.fd, &st);
        seal_add('A', (uintptr_t)bytes, (uintptr_t)bytes + length, (uint64_t)st.st_ino,
                 (uint64_t)((uint8_t *)bytes - ev_state->scan.map));
    }
    ff->bytes = bytes;
    ff->len = length;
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
static struct qmu_vulkan_ctx *vk_ret;   /* NULL except in F-09/F-10, which need the grow's forget */
static struct qmu_vulkan_ctx *test_get_vulkan(qmu_session *s) { (void)s; return vk_ret; }
static void (*forget_hold)(void);       /* F-09: runs inside the forget, as QMetal's wait for a held import would */
static unsigned forgets;
static void test_forget(struct qmu_vulkan_ctx *vk, const void *base, size_t length)
{
    (void)vk;
    forgets++;
    if (forget_hold) forget_hold();
    seal_add('F', (uintptr_t)base, (uintptr_t)base + length, 0, 0);   /* recorded as it returns */
}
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
#ifdef PVG_D1_FINAL_RELEASE_R2
/* F-09 D-LOCKORDER: a helper thread, started from inside QMetal's attach (its held import) or forget (its wait), must
 * find every plugin lock free, complete a final-release notification and a device-loop enqueue, within 2 s.  With
 * -DL125_LOCKORDER_NEGATIVE_CONTROL the hold itself keeps the scanout lock (a caller that held it across the call):
 * the helper's check must then fail - the oracle's discriminating control. */
static PvgState *lk_state;
static FakeFrame *lk_other;
static bool lk_ok;
static unsigned lk_runs;
static void lk_noop(void *opaque) { (void)opaque; }
static void *lk_helper(void *opaque)
{
    PvgState *s = opaque;
    bool ok = true;
    if (pthread_mutex_trylock(&s->scan.lock) == 0) pthread_mutex_unlock(&s->scan.lock); else ok = false;
    if (pthread_mutex_trylock(&s->loop_lock) == 0) pthread_mutex_unlock(&s->loop_lock); else ok = false;
    if (pthread_mutex_trylock(&s->render_lock) == 0) pthread_mutex_unlock(&s->render_lock); else ok = false;
    if (lk_other && lk_other->refs > 0) fake_drop(lk_other);   /* a QMetal thread's final release, meanwhile */
    PvgJob *job = g_new0(PvgJob, 1);
    job->fn = lk_noop;
    pvg_loop_enqueue(s, job);                                   /* a device-loop enqueue, meanwhile */
    lk_ok = ok;
    return NULL;
}
static void lk_hold(void)
{
    pthread_t t;
    lk_runs++;
#ifdef L125_LOCKORDER_NEGATIVE_CONTROL
    pthread_mutex_lock(&lk_state->scan.lock);
#endif
    if (pthread_create(&t, NULL, lk_helper, lk_state)) { perror("pthread_create"); exit(2); }
    struct timespec until; clock_gettime(CLOCK_REALTIME, &until); until.tv_sec += 2;
    if (pthread_timedjoin_np(t, NULL, &until) != 0) { lk_ok = false; pthread_detach(t); }   /* a wait cycle */
#ifdef L125_LOCKORDER_NEGATIVE_CONTROL
    pthread_mutex_unlock(&lk_state->scan.lock);
#endif
}
static void grow_call(void *opaque);
static void test_lock_order(void)
{
    PvgState *s = create_state(true);
    vt.display_forget_destinations = test_forget;
    vk_ret = (struct qmu_vulkan_ctx *)(uintptr_t)1; forgets = 0;
    frame_w(s, 0xA1, 32); fetch(s);
    FakeFrame other = { 0 };
    PvgFrameJob *ojob = attach(s, &other);   /* a destination whose final release comes during the next calls */
    int oc = ojob->dest_slot1 - 1;
    if (oc < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    other.refs = 1;
    lk_state = s; lk_other = &other; lk_ok = false; lk_runs = 0;
    FakeFrame ff = { 0 };
    attach_hold = lk_hold;
    PvgFrameJob *job = attach(s, &ff);       /* the production attach on the device loop; QMetal holds its import */
    attach_hold = NULL;
    check(lk_runs == 1 && lk_ok && other.notified == 1 && job->dest_slot1 != 0,
          "F-09a during QMetal's held import (attach) the plugin holds no scanout, loop or render lock; a final "
          "release and a loop enqueue made meanwhile complete");
    SlotState ko = { oc, 0, 0, &other };
    check(settle_until(s, p_returned, &ko), "F-09b that final release returns its slot after the attach");
    ff.refs = 1; lk_other = &ff; lk_ok = false; lk_runs = 0;
    forget_hold = lk_hold;
    pvg_loop_run_sync(s, grow_call, s);      /* the production grow: forget of the retiring generation */
    forget_hold = NULL;
    check(forgets == 1 && lk_runs == 1 && lk_ok && ff.notified == 1,
          "F-09c while QMetal's forget waits (grow) the plugin holds no scanout, loop or render lock; a final release "
          "and a loop enqueue made meanwhile complete");
    vk_ret = NULL; lk_state = NULL; lk_other = NULL;
    g_free(job); g_free(ojob);
    destroy_state(s);
}

/* F-10 D-SEAL / D-ALIAS: the ledger of attaches (A), forgets (F, at their return), final releases (R, released()
 * entry) and the plugin's unmaps (U) across two grows */
static int ev_find(char kind, uintptr_t lo, uintptr_t hi, int from)
{
    for (unsigned i = (unsigned)from; i < seal_n; i++)
        if (seal_ev[i].kind == kind && seal_ev[i].lo == lo && seal_ev[i].hi == hi) return (int)i;
    return -1;
}
static bool ev_overlap(const SealEv *a, const SealEv *b) { return a->lo < b->hi && b->lo < a->hi; }
static bool unmapped_between(const SealEv *range, unsigned from, unsigned to)
{
    for (unsigned k = from + 1; k < to; k++)
        if (seal_ev[k].kind == 'U' && seal_ev[k].lo <= range->lo && range->hi <= seal_ev[k].hi) return true;
    return false;
}
static void grow128_call(void *opaque) { pvg_publish_display_mode(opaque, 128, 128, 0, 0); }
static void test_seal(void)
{
    PvgState *s = create_state(true);
    vt.display_forget_destinations = test_forget;
    vk_ret = (struct qmu_vulkan_ctx *)(uintptr_t)1;
#ifdef L125_SEAL_NEGATIVE_CONTROL
    vk_ret = NULL;   /* the control: the grow then unmaps generations it never forgot - F-10a/F-10c must fail */
#endif
    ev_state = s; seal_n = 0; ev_on = true;
    frame_w(s, 0xA1, 32); fetch(s);
    const uintptr_t g1lo = (uintptr_t)s->scan.map, g1hi = g1lo + s->scan.slot_size * s->scan.nslots;
    const int gen1_fd = s->scan.fd;
    FakeFrame a = { 0 };
    PvgFrameJob *ja = attach(s, &a);
    if (!ja->dest_slot1) { fprintf(stderr, "invalid fixture: no gen1 destination\n"); exit(2); }
    a.refs = 1;                                               /* held across the grow */
    pvg_loop_run_sync(s, grow_call, s);                       /* gen2: forget of gen1 */
    s->rendering_frame_width = s->rendering_frame_height = 64;
    const uintptr_t g2lo = (uintptr_t)s->scan.map, g2hi = g2lo + s->scan.slot_size * s->scan.nslots;
    const int gen2_fd = s->scan.fd;
    FakeFrame b = { 0 };
    PvgFrameJob *jb = attach(s, &b);   /* a later attach, after gen1's forget while gen1 is still mapped (held) */
    if (!jb->dest_slot1) { fprintf(stderr, "invalid fixture: no gen2 destination\n"); exit(2); }
    b.refs = 1;
    fake_drop(&b);                                            /* gen2's frame released BEFORE gen2 retires */
    SlotState kb = { jb->dest_slot1 - 1, 0, 0, &b };
    const bool b_back = settle_until(s, p_returned, &kb);
    fetch(s); frame_w(s, 0xB2, 64); fetch(s);                 /* both fetched buffers in gen2: only a pins gen1 */
    const bool kept = s->scan.held_gen == s->scan.gen && s->scan.prev_held_gen == s->scan.gen &&
                      holds(s, p_gen1_kept, &gen1_fd);
    fake_drop(&a);                                            /* gen1's frame: its final release */
    const bool freed1 = settle_until(s, p_gen1_freed, &gen1_fd);
    pvg_loop_run_sync(s, grow128_call, s);                    /* gen3: forget of gen2 */
    s->rendering_frame_width = s->rendering_frame_height = 128;
    fetch(s); frame_w(s, 0xC3, 128); fetch(s);
    const bool freed2 = settle_until(s, p_gen1_freed, &gen2_fd);
    ev_on = false;

    const int a_at = ev_find('A', (uintptr_t)a.bytes, (uintptr_t)a.bytes + a.len, 0);
    const int f1 = ev_find('F', g1lo, g1hi, 0), r_a = ev_find('R', (uintptr_t)a.bytes, (uintptr_t)a.bytes + a.len, 0);
    const int u1 = ev_find('U', g1lo, g1hi, 0);
    check(kept && freed1 && a_at >= 0 && f1 > a_at && r_a > f1 && u1 > r_a && ev_find('U', g1lo, g1hi, u1 + 1) < 0,
          "F-10a a generation holding a frame's destination is forgotten at its grow, stays mapped until that frame's "
          "final release, and is unmapped once, after it (A < F < R < U)");
    bool late = false;
    for (unsigned i = (unsigned)(f1 >= 0 ? f1 : 0) + 1; i < seal_n; i++) {
        const SealEv g1 = { 'U', g1lo, g1hi, 0, 0 };
        if (seal_ev[i].kind == 'A' && ev_overlap(&seal_ev[i], &g1) && !unmapped_between(&g1, (unsigned)f1, i))
            late = true;
    }
    check(f1 >= 0 && !late && (uintptr_t)b.bytes >= g2lo && (uintptr_t)b.bytes + b.len <= g2hi,
          "F-10b no attach enters a forgotten generation's range while it is mapped (admission seal through unmap): "
          "the later attach takes the new generation");
    const int r_b = ev_find('R', (uintptr_t)b.bytes, (uintptr_t)b.bytes + b.len, 0);
    const int f2 = ev_find('F', g2lo, g2hi, 0), u2 = ev_find('U', g2lo, g2hi, 0);
    check(b_back && freed2 && r_b >= 0 && f2 > r_b && u2 > f2,
          "F-10c a generation whose frames were all released first is unmapped only after its forget returned "
          "(R < F < U)");
    bool alias = false;
    for (unsigned i = 0; i < seal_n; i++) {
        if (seal_ev[i].kind != 'A') continue;
        for (unsigned j = i + 1; j < seal_n; j++) {
            if (seal_ev[j].kind != 'A') continue;
            const bool same_backing = seal_ev[i].ino == seal_ev[j].ino;
            const bool va_overlap = ev_overlap(&seal_ev[i], &seal_ev[j]);
            const uint64_t li = seal_ev[i].hi - seal_ev[i].lo, lj = seal_ev[j].hi - seal_ev[j].lo;
            const bool page_overlap = same_backing && seal_ev[i].off < seal_ev[j].off + lj &&
                                      seal_ev[j].off < seal_ev[i].off + li;
            if (va_overlap && !(same_backing && seal_ev[i].off == seal_ev[j].off) &&
                !unmapped_between(&seal_ev[i], i, j))
                alias = true;    /* one virtual range naming other backing while the first is still mapped */
            if (page_overlap && seal_ev[i].lo - seal_ev[i].off != seal_ev[j].lo - seal_ev[j].off)
                alias = true;    /* the same backing pages attached at a second virtual address */
        }
    }
    check(!alias && seal_n < sizeof(seal_ev) / sizeof(seal_ev[0]),
          "F-10d non-aliasing: every attached virtual range names one backing (memfd, offset), and backing pages are "
          "attached at one virtual address only, until their unmap");
    vk_ret = NULL; ev_state = NULL;
    g_free(ja); g_free(jb);
    destroy_state(s);
}

/* F-11 D-TEARDOWN (consultation 184735Z item 3): while the reload's qmu_destroy runs (the production
 * pvg_reload_teardown; QMetal's destroy is a double), the device loop makes no DISP-D1 destination call - neither the
 * forget of an owed delivery's grow (a loop job holding no Session work) nor an attach - and what waited is delivered
 * after it.  The double queues both from inside the destroy, as a release path and a kick would, and waits (2 s at
 * most) until the loop ran them. */
void agfx_eeee_native_context_stop_acquiring(AgfxEeeeNativeContext *context) { (void)context; }   /* host owners: */
bool agfx_ordinary_physical_context_stop(void *context) { (void)context; return true; }           /* none here */
static PvgState *td_state;
static volatile bool td_in_destroy, td_marker;
static unsigned td_calls_in_destroy, td_destroys;
static void td_note_call(void) { if (td_in_destroy) td_calls_in_destroy++; }
static void td_forget(struct qmu_vulkan_ctx *vk, const void *base, size_t length)
{
    td_note_call();
    test_forget(vk, base, length);
}
static void td_marker_call(void *opaque) { (void)opaque; td_marker = true; }
static FakeFrame td_frame;
static PvgFrameJob td_job;
static void td_attach_call(void *opaque) { pvg_attach_scanout_destination(opaque, H(&td_frame), &td_job); }
static void td_attach_hold(void) { td_note_call(); }
static void td_destroy(qmu_session *session)
{
    PvgState *s = td_state;
    (void)session;
    td_destroys++;
    td_in_destroy = true; td_marker = false;
    pthread_mutex_lock(&s->scan.lock);
    s->scan.owed_wait = true;                 /* a release path meanwhile: the owed (larger) mode is retried */
    pvg_scanout_queue_owed_locked(s);
    pthread_mutex_unlock(&s->scan.lock);
    PvgJob *kick = g_new0(PvgJob, 1);         /* a frame's attach meanwhile */
    kick->fn = td_attach_call; kick->opaque = s;
    pvg_loop_enqueue(s, kick);
    PvgJob *marker = g_new0(PvgJob, 1);
    marker->fn = td_marker_call;
    pvg_loop_enqueue(s, marker);
    for (int i = 0; i < 2000 && !td_marker; i++) { struct timespec ms = { 0, 1000000 }; nanosleep(&ms, NULL); }
    td_in_destroy = false;
}
/* the state a mode change leaves when its larger backing could not be made yet: 64x64 published, owed */
static void td_owed_mode_call(void *opaque)
{
    PvgState *s = opaque;
    s->fb_width = s->fb_height = 64; s->fb_stride = 256;
    s->rendering_frame_width = s->rendering_frame_height = 64;
    pthread_mutex_lock(&s->scan.lock);
    s->scan.owed_mode = true;
    pthread_mutex_unlock(&s->scan.lock);
}
static bool p_owed_delivered(PvgState *s, const void *x)
{
    (void)x;
    return !s->scan.owed_mode && s->scan.slot_size >= 64u * 64u * 4u && s->scan.front >= 0;
}
static void test_teardown_seal(void)
{
    PvgState *s = create_state(true);
    vt.display_forget_destinations = td_forget;
    vt.destroy = td_destroy;
    vk_ret = (struct qmu_vulkan_ctx *)(uintptr_t)1;
    td_state = s; td_calls_in_destroy = 0; td_destroys = 0; forgets = 0;
    memset(&td_frame, 0, sizeof(td_frame)); memset(&td_job, 0, sizeof(td_job));
    td_job.state = s;
    s->loop_started = true;                    /* as pvg_setup records it once the device loop runs */
    frame_w(s, 0xA1, 32); fetch(s);
    pvg_loop_run_sync(s, td_owed_mode_call, s);
    attach_hold = td_attach_hold;
    pvg_reload_teardown(s);                    /* the production reload teardown: qmu_destroy, then qmu_dev = NULL */
    attach_hold = NULL;
    check(td_destroys == 1 && td_marker && td_calls_in_destroy == 0,
          "F-11a while the Session is destroyed (reload) the device loop makes no DISP-D1 destination call: neither "
          "the owed grow's forget nor a frame's attach");
    const unsigned forgets_at_teardown = forgets;
    check(settle_until(s, p_owed_delivered, NULL) && !s->qmu_dev && forgets == forgets_at_teardown,
          "F-11b what waited is delivered after the destroy (the larger mode published), with no forget: the context "
          "is gone");
    if (td_frame.has_release) { td_frame.refs = 1; fake_drop(&td_frame); }
    vt.destroy = NULL; vk_ret = NULL; td_state = NULL;
    destroy_state(s);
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
    test_lock_order();
    test_seal();
    test_teardown_seal();
#else
    check(false, "F-08 needs the final-release thread's drain at stop (PVG_D1_FINAL_RELEASE_R2)");
#endif
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
