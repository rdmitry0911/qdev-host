/* KMS-ZC-FLIP-01 revisions 2-5: no-free-buffer delivery contract of the uniq-vgpu scanout producer.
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
 * - KMS-ZC-FLIP-01 1130Z ruling, item 2 (revision 3, W-11..W-14): the source-derived sequence fetch A, B; QMetal
 *   destination reserved in C; smaller mode (no growth); the old-mode completion is dropped by the start-mode guard
 *   and its terminal frame released.  The owed surface must be published and announced with no later guest frame or
 *   fetch, and C must not be written before the device loop's terminal release of its destination returned.
 *   Item 1 (W-15..W-16): a growth keeps the fetched generation (fd, bytes) until two later distinct fetches.
 * - KMS-ZC-FLIP-01 1202Z ruling (revision 4): one DISP-D1 destination of the first generation held through more than
 *   four increasing mode callbacks (W-17..W-19): every mode is published and announced, the destination's bytes
 *   survive to its terminal release, and its generation is freed after it; a mode whose backing could not be made
 *   is owed and retried by a same-size callback (W-20) and by a release path (W-21), with no later guest frame.
 *   Backing-creation failure is injected at ftruncate (the scope of this double: the call fails with ENOSPC).
 * - D-DISPD1-FINAL-RELEASE (1254Z ruling): a destination returns only through QMetal's final-release notification;
 *   where these fixtures hold a destination, the double's terminal release is the final one and makes it.
 * - KMS-ZC-FLIP-01 1237Z ruling (revision 5): a host fetch (a release) made while the producer's allocation runs
 *   outside sc->lock and then fails must still lead to the owed mode's publication with no later event (W-22; the
 *   fetch runs from the ftruncate double, i.e. exactly in that window).  Every readiness predicate and every
 *   assertion on state the device loop changes is evaluated ON the device loop (on_loop: a synchronous loop job,
 *   after every job queued before it); settle_until repeats that at most 16 rounds, each round running the jobs
 *   queued meanwhile (the chains here are finite: completion -> settle -> owed delivery), no sleep.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <unistd.h>
static bool test_fail_truncate;   /* every ftruncate fails while set */
static void (*truncate_hook)(void);   /* runs once inside the next ftruncate, which then fails (W-22) */
static int owed_test_ftruncate(int fd, off_t length)
{
    if (truncate_hook) { void (*h)(void) = truncate_hook; truncate_hook = NULL; h(); errno = ENOSPC; return -1; }
    if (test_fail_truncate) { errno = ENOSPC; return -1; }
    return ftruncate(fd, length);
}
#define ftruncate owed_test_ftruncate
#include "uniq-vgpu.c"
#include <time.h>
#undef ftruncate

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout);
    checks++; failures += !ok;
}

static unsigned ready_calls, release_calls;
static uint64_t ready_seq;
static void test_frame_ready(void *host, const qdp_frame_info *f) { (void)host; ready_calls++; ready_seq = f->seq; }
static const uint8_t *release_watch;   /* the destination's bytes as its owner sees them at its release */
static unsigned ready_at_release; static bool watch_untouched_at_release;
/* D-DISPD1-FINAL-RELEASE: in these fixtures the device loop's terminal release is the frame's final one (no native
 * reference outlives it; pvg_scanout_final_release_test.c covers that case), so the double makes QMetal's
 * final-release notification for the destination slot here, after the watch. */
static struct PvgDestRecord *release_notify;
static void test_release(qmu_owned_display_frame *frame)
{
    (void)frame; release_calls++;
    if (release_watch) {
        ready_at_release = ready_calls;
        watch_untouched_at_release = true;
        for (size_t k = 0; k < 4096; k++) {
            watch_untouched_at_release &= release_watch[k] == 0x5c;
        }
    }
    if (release_notify) {
        struct PvgDestRecord *r = release_notify;
        release_notify = NULL;
        pvg_scanout_destination_released(r);   /* QMetal's notification (non-blocking; the final-release thread settles) */
    }
}
static struct PvgDestRecord *dest_return(PvgState *s, int slot) { return &s->scan.dest[slot]; }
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
    if (pvg_scanout_final_start(s)) { perror("pvg_scanout_final_start"); exit(2); }
    ready_calls = release_calls = 0;
    return s;
}
static void noop(void *opaque) { (void)opaque; }
static void barrier(PvgState *s) { pvg_loop_run_sync(s, noop, NULL); }   /* every job queued before has run */
/* pred evaluated on the device loop, after every job queued before; the result is read after the sync handshake */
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
static void destroy_state(PvgState *s)
{
    pvg_scanout_final_stop(s);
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
static void apply_call(void *opaque) { PvgFrameJob *j = opaque; (void)pvg_apply_staged_frame(j->state, j); }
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

static int reserved_slot;
typedef struct { int slot; uint32_t width; unsigned ready; } RRExpect;
static bool mode_published(PvgState *s, const void *arg)   /* front, geometry and announcement as expected */
{
    const RRExpect *e = arg;
    return (e->slot < 0 || s->scan.front == e->slot) && s->scan.width == e->width && ready_calls >= e->ready;
}
static bool p_exact(PvgState *s, const void *arg)          /* geometry and exactly this many announcements */
{
    const RRExpect *e = arg;
    return s->scan.width == e->width && ready_calls == e->ready;
}
static void reserve_call(void *opaque) { reserved_slot = pvg_scanout_reserve(opaque); }
typedef struct { int a, b, c; unsigned before; int fetched; } RCtx;
static bool p_w11(PvgState *s, const void *x)
{
    const RCtx *k = x;
    return s->scan.front == k->b && s->scan.width == 32 && ready_calls == k->before && slot_is(s, k->c, 0x5c, 4096);
}
static bool p_w12(PvgState *s, const void *x)
{
    const RCtx *k = x; (void)s;
    return release_calls == 1 && watch_untouched_at_release && ready_at_release == k->before;
}
static bool p_w13(PvgState *s, const void *x)
{
    const RCtx *k = x;
    return s->scan.front == k->c && s->scan.width == 16 && s->scan.height == 16 && s->scan.stride == 64 &&
           slot_is(s, k->c, 0, 16 * 64) && ready_calls == k->before + 1;
}
static bool p_w14(PvgState *s, const void *x)
{
    const RCtx *k = x;
    return k->fetched == k->c && slot_is(s, k->a, 0xA1, 4096) && slot_is(s, k->b, 0xB2, 4096) &&
           s->scan.held == k->c && s->scan.prev_held == k->b;
}
static void test_reservation_release(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); int a = fetch(s);
    frame(s, 0xB2); int b = fetch(s);     /* held = B, prev_held = A */
    pvg_loop_run_sync(s, reserve_call, s); /* the remaining buffer C: a QMetal destination of a 32x32 frame */
    int c = reserved_slot;
    if (a < 0 || b < 0 || c < 0 || a == b || c == a || c == b) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    memset(pvg_scanout_buffer(s, c), 0x5c, 4096);   /* the destination's bytes while QMetal owns it */
    RCtx k = { a, b, c, ready_calls, -1 };
    pvg_loop_run_sync(s, mode_call, s);  /* 16x16: smaller, no growth, no free buffer */
    check(on_loop(s, p_w11, &k),
          "W-11 a smaller mode with A, B fetched and C reserved owes its surface and writes no taken buffer");
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);   /* the frame that reserved C, started in the old 32x32 mode */
    job->state = s; job->frame_expected = true; job->dest_slot1 = c + 1;
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    job->terminal_frame = envelope->terminal_frame;
    terminal_value = 0x7e;
    release_watch = pvg_scanout_buffer(s, c);
    release_notify = dest_return(s, c);
    pvg_loop_enqueue(s, envelope);         /* no guest frame and no host fetch from here on */
    bool settled = settle_until(s, p_w13, &k);
    check(on_loop(s, p_w12, &k),
          "W-12 the dropped old-mode completion's destination C is neither written nor published before its "
          "terminal release returned");
    check(settled && on_loop(s, p_w13, &k),
          "W-13 after that release the owed 16x16 black surface is published into C and announced, "
          "with no later guest frame or fetch");
    k.fetched = fetch(s);                 /* the host's fetch (its own thread's call) */
    check(on_loop(s, p_w14, &k),
          "W-14 the host's next fetch returns that surface; A and B keep their bytes");
    release_watch = NULL;
    destroy_state(s);
}

static void grow_call(void *opaque) { pvg_publish_display_mode(opaque, 64, 64, 0, 0); }
static void test_growth_generation(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);
    frame(s, 0xB2);
    qdp_scanout old;
    if (!pvg_get_scanout(s, &old) || !old.enabled) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    struct stat before, now;
    if (fstat(old.fd, &before)) { perror("fstat"); exit(2); }
    pvg_loop_run_sync(s, grow_call, s);   /* 64x64 needs more than a slot: a new generation */
    qdp_scanout first;
    bool got = pvg_get_scanout(s, &first) && first.enabled && first.width == 64;
    unsigned char byte = 0;
    check(got && first.fd != old.fd && fstat(old.fd, &now) == 0 && now.st_ino == before.st_ino &&
          pread(old.fd, &byte, 1, old.offset) == 1 && byte == 0xB2,
          "W-15 after growth the last fetched old-generation buffer keeps its fd, backing and bytes while it is "
          "prev_held (the host may still scan it until its flip away completes)");
    s->fb_width = 64; s->fb_height = 64; s->fb_stride = 256;
    s->rendering_frame_width = 64; s->rendering_frame_height = 64;
    uint8_t px[64 * 256]; memset(px, 0xC3, sizeof(px));
    PvgFrameJob j = { .state = s, .pixels = px, .width = 64, .height = 64, .stride = 256 };
    pvg_loop_run_sync(s, apply_call, &j);
    qdp_scanout second;
    got = pvg_get_scanout(s, &second) && second.enabled && second.offset != first.offset;
    barrier(s);
    errno = 0;
    check(got && fcntl(old.fd, F_GETFD) == -1 && errno == EBADF,
          "W-16 the old generation is closed once neither of the last two fetched buffers is of it");
    destroy_state(s);
}

typedef struct { PvgState *s; uint32_t w, h; } ModeArg;
static void mode_size_call(void *opaque) { ModeArg *m = opaque; pvg_publish_display_mode(m->s, m->w, m->h, 0, 0); }
static void unreserve_call(void *opaque) { PvgState *s = opaque; pvg_scanout_unreserve(s, reserved_slot); }
typedef struct { uint32_t w; unsigned ready; int gen1_fd; } GCtx;
static bool p_mode_now(PvgState *s, const void *x)   /* the mode w x w is published and announced ready times */
{
    const GCtx *k = x;
    return s->scan.width == k->w && s->scan.height == k->w && s->scan.front >= 0 && ready_calls == k->ready;
}
static bool p_w18(PvgState *s, const void *x) { (void)s; (void)x; return release_calls == 1 && watch_untouched_at_release; }
static bool p_w19(PvgState *s, const void *x)
{
    const GCtx *k = x;
    errno = 0;
    return fcntl(k->gen1_fd, F_GETFD) == -1 && errno == EBADF && p_mode_now(s, x);
}
static void test_growths_with_held_destination(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);
    pvg_loop_run_sync(s, reserve_call, s);   /* a DISP-D1 destination of the first generation, owned by a frame */
    int c = reserved_slot;
    if (c < 0) { fprintf(stderr, "invalid fixture\n"); exit(2); }
    uint8_t *cbuf = pvg_scanout_buffer(s, c);
    memset(cbuf, 0x5c, 4096);
    int gen1_fd = s->scan.fd;
    static const uint32_t sizes[] = { 48, 64, 80, 96, 112, 128 };   /* six increasing modes: six growths */
    unsigned before = ready_calls;
    bool all = true;
    for (unsigned k = 0; k < G_N_ELEMENTS(sizes); k++) {
        ModeArg m = { s, sizes[k], sizes[k] };
        GCtx g = { sizes[k], before + k + 1, gen1_fd };
        pvg_loop_run_sync(s, mode_size_call, &m);
        all &= on_loop(s, p_mode_now, &g);
        all &= fetch(s) >= 0;              /* the host fetches each new surface */
    }
    check(all, "W-17 six increasing mode callbacks while one first-generation DISP-D1 destination is held: every "
               "mode is published and announced at once");
    PvgFrameJob *job = g_new0(PvgFrameJob, 1);   /* the destination's owner: a 32x32 frame, dropped as a mode change */
    job->state = s; job->frame_expected = true; job->dest_slot1 = c + 1;
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = job;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    job->terminal_frame = envelope->terminal_frame;
    release_watch = cbuf;
    release_notify = dest_return(s, c);
    GCtx last = { 128, before + G_N_ELEMENTS(sizes), gen1_fd };
    pvg_loop_enqueue(s, envelope);        /* no guest frame from here on */
    bool settled = settle_until(s, p_w19, &last);
    check(on_loop(s, p_w18, NULL),
          "W-18 the held destination's first-generation bytes are intact when its owner's terminal release runs");
    check(settled && on_loop(s, p_w19, &last),
          "W-19 after the owner returns its generation is freed; the latest 128x128 mode stays the published, "
          "announced surface with no later guest frame");
    release_watch = NULL;
    destroy_state(s);
}

static void test_mode_retry_same_size(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);
    unsigned before = ready_calls;
    ModeArg m = { s, 64, 64 };
    test_fail_truncate = true;
    pvg_loop_run_sync(s, mode_size_call, &m);
    RRExpect was = { -1, 32, before };
    bool owed = on_loop(s, p_exact, &was);
    test_fail_truncate = false;
    pvg_loop_run_sync(s, mode_size_call, &m);   /* the same 64x64 again: replace is false */
    RRExpect want = { -1, 64, before + 1 };
    check(owed && settle_until(s, mode_published, &want),
          "W-20 a mode whose backing failed is owed; a repeated same-size mode callback retries, publishes and "
          "announces it");
    destroy_state(s);
}

static void test_mode_retry_on_release(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);
    pvg_loop_run_sync(s, reserve_call, s);
    unsigned before = ready_calls;
    ModeArg m = { s, 64, 64 };
    test_fail_truncate = true;
    pvg_loop_run_sync(s, mode_size_call, &m);
    RRExpect was = { -1, 32, before };
    bool owed = on_loop(s, p_exact, &was);
    test_fail_truncate = false;
    pvg_loop_run_sync(s, unreserve_call, s);   /* a release path: the destination comes back; no frame, no fetch */
    RRExpect want = { -1, 64, before + 1 };
    check(owed && reserved_slot >= 0 && settle_until(s, mode_published, &want),
          "W-21 a mode whose backing failed is retried when a reservation returns, and published and announced "
          "with no later guest frame or fetch");
    destroy_state(s);
}

static PvgState *race_state;
static int race_fetched = -2;
static void race_fetch(void)              /* the host main loop's fetch, inside the allocation's unlocked window */
{
    race_fetched = fetch(race_state);
}
static void test_mode_retry_race(void)
{
    PvgState *s = create_state();
    frame(s, 0xA1); fetch(s);              /* held = A */
    frame(s, 0xB2);                        /* front = B, not fetched yet */
    int b = s->scan.front;
    unsigned before = ready_calls;
    ModeArg m = { s, 64, 64 };
    race_state = s;
    truncate_hook = race_fetch;           /* the growth's allocation: a host fetch of B (a release), then ENOSPC */
    pvg_loop_run_sync(s, mode_size_call, &m);
    RRExpect want = { -1, 64, before + 1 };
    bool raced = race_fetched == b && truncate_hook == NULL;
    check(raced && settle_until(s, mode_published, &want),
          "W-22 a host fetch (release) made while the mode's allocation runs unlocked and then fails still leads to "
          "the mode's publication and announcement, with no later event");
    destroy_state(s);
}

int main(void)
{
    test_slots(); test_final_frame(); test_newer_frame(); test_terminal_lease();
    test_mode_surface(); test_mode_supersedes_frame(); test_reservation_release(); test_growth_generation();
    test_growths_with_held_destination(); test_mode_retry_same_size(); test_mode_retry_on_release();
    test_mode_retry_race();
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
