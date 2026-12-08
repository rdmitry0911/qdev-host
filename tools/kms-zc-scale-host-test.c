/* kms-zc-scale-host-test - KMS-ZC-SCALE (lane L49, QMAC R2 ruling 20261205T141828Z item 1): the scanned slot stays out
 * of the producer's reuse while a scaled zero-copy scanout leaves the screen.
 *
 * Production code under test, together: qdev-host.c's display dispatch (compiled in below with only its main renamed:
 * disp_initial, wake_cb, disp_take_frame, disp_set_mode, kms_sink_flip, disp_fetch_ready, kms_negotiate_zero_copy) and
 * kms-sink.c (linked from tools/kms-zc-scale-test.c built with -DKZS_LIB: its kernel model and DRM doubles).
 *
 * Contract (the oracle):
 *   - qdp.h QDP_F_SCANOUT_RETAIN2: the plugin keeps the LAST TWO buffers the host fetched unwritten; any other slot it may
 *     write.  The producer double below implements exactly that promise for three slots of one generation (one mode, one
 *     memfd, offsets 0 / 16 KiB / 32 KiB) - a TEST PRECONDITION, not a claim about a real plugin.
 *   - DRM: a refused page flip / SETCRTC changes nothing on screen; a slot stays on screen until an acknowledged commit
 *     replaces it or turns the CRTC off (the kernel model in kms-zc-scale-test.c, not the sink's beliefs).
 *   - So: whenever a producer slot is on screen it must be one of the last two fetched.  Checked at every fetch (the new
 *     pair) and at every producer write (the slot written is not on screen).
 *
 * Boundary double scope: the plugin (producer) and the kernel are doubles; no DRM device, GPU, plugin DSO, QEMU or guest.
 * The sink's timers and its idle callback are fired by hand (the DRM-fd watch of a real main loop would read the memfd
 * double).  Not native-GPU, panel or E2E evidence.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#define main qdev_host_unused_main
/* L124 D-U6B-ORPHAN-TERMINAL R5 SH-17c: the KX_LEASE_OFF thread's reconciliation, latched by this test (sh_lease_off_
 * damage) as a lessor's CRTC off waiting in the kernel would hold it; then the real one (kms-sink.c, in kzs.o) */
#define kms_lease_reconcile sh_lease_reconcile
#include "qdev-host.c"
#undef kms_lease_reconcile
#undef main
void kms_lease_reconcile(kms_t *k);

/* kms-zc-scale-test.c -DKZS_LIB */
kms_t *kzs_sink(void);
void kzs_exact_mode(uint32_t w, uint32_t h);
bool kzs_scaled(void);
uint32_t kzs_front_pixel(unsigned x, unsigned y);
void kzs_refuse(int flip, int commit, int crtc, int off);
int64_t kzs_scanned_offset(void);
void kzs_events(void);
int kzs_fire_timers(void);
bool kzs_idle_queued(void);
void kzs_fire_idle(void);
bool kzs_parked(void);
bool kzs_flip_pending(void);
bool kzs_scaled_at(int x, int y, uint32_t w, uint32_t h);
int kzs_imports_live(void);
void kzs_log_begin(void);
const char *kzs_log_end(void);
int kzs_count(const char *s, const char *what);
void kzs_done(void);
void kzs_latch_crtc_off(void);
void kzs_latch_op(const char *op);
bool kzs_latch_entered(void);
void kzs_latch_open(void);
unsigned kzs_retry_ms(void);
bool kzs_retry_held(void);
long kzs_retry_due_ms(void);

static unsigned checks, failures;
static void check(bool ok, const char *what, ...)
{
    va_list ap; va_start(ap, what);
    printf("%s ", ok ? "PASS" : "FAIL"); vprintf(what, ap); printf("\n");
    va_end(ap); fflush(stdout);
    checks++; failures += !ok;
}

/* ------------------------------------------------------------------ the producer (QDP_F_SCANOUT_RETAIN2, 3 slots) */
#define PSLOT 16384u
#define GW 64
#define GH 48
static int pfd = -1;
static int front, held = -1, prev = -1;        /* the slot of the next fetch; the last two fetched */
static uint32_t p_width;
static int fetches, fetch_violations, write_violations;
static uint64_t pseq;
/* the producer slot on screen; -1 dark; -2 a dumb buffer of the sink (the copy path) */
static int on_screen(void) { int64_t o = kzs_scanned_offset(); return o >= 0 ? (int)(o / PSLOT) : (int)o; }
static bool p_off_once;                        /* the next fetch: the scanout disabled (no buffer: the pair stays) */
static bool p_get_scanout(void *c, qdp_scanout *out)
{
    (void)c;
    fetches++;
    if (p_off_once) { p_off_once = false; *out = (qdp_scanout){ .enabled = false }; return true; }
    prev = held; held = front;
    int s = on_screen();
    if (s >= 0 && s != held && s != prev) fetch_violations++;   /* the slot on screen left the producer's pair */
    *out = (qdp_scanout){ .enabled = true, .fd = pfd, .offset = (uint32_t)front * PSLOT, .width = p_width, .height = GH,
                          .stride = p_width * 4, .pixman_format = 0x20020888u };
    return true;
}
static bool p_cursor_available;
static unsigned p_cursor_reads;
static bool p_get_cursor(void *c, qdp_cursor *out)
{
    (void)c;
    if (!p_cursor_available) return false;
    p_cursor_reads++;
    *out = (qdp_cursor){ .visible = true, .x = (int32_t)p_width, .y = 7, .serial = 1 };
    return true;
}
static const qdp_device_ops p_plugin = {
    .abi_version = 4, .name = "retain2-producer", .version = "test",
    .get_scanout = p_get_scanout, .get_cursor = p_get_cursor,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2,
};
/* the main loop's part of the transitions (kx_done), for up to s seconds; false: a transition still ran (joined).  Only
 * while one runs is the loop iterated: the sink is held then, so its DRM-fd watch (the memfd double) is not on it. */
static bool kx_pump(double s)
{
    const double end = now_s() + s;
    while (kx.kind != KX_NONE && now_s() < end) {
        g_main_context_iteration(NULL, FALSE);
        usleep(1000);
    }
    if (kx.kind != KX_NONE && kx.threaded) {
        pthread_join(kx.thread, NULL);
        kx.threaded = false;
        return false;
    }
    return kx.kind == KX_NONE;
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS: a guest scanout change (mode, on, off) is presented on the KX_SCANOUT thread; the cases
 * observe its outcome, so the main loop's part runs right after the frame's dispatch - but for SH-11/12 (p_no_pump),
 * which observe the dispatch while that mode set waits in the kernel, and while another transition holds the sink */
static bool p_no_pump;
static void scanout_settle(void) { if (!p_no_pump && kx.kind != KX_NONE) kx_pump(2.0); }

/* qdp.h's get_scanout contract: KMS copy reads of a plugin mapping are on the host main loop.  Watch only that
 * mapping, leaving the real host and sink code untouched.  A non-main read is paused just before memcpy, allowing a
 * modeled main-loop producer write to the same memfd; the 2s ceiling prevents an instrumentation-induced hang. */
static bool p_copy_audit_mode;
static bool p_poll_retain2;                     /* L118 R3 SH-16: a RETAIN2 producer without plugin damage (polled) */
static pthread_t copy_main;
static uintptr_t copy_base;
static size_t copy_len;
static int copy_active, copy_entered, copy_release, copy_main_reads, copy_worker_reads, copy_timed_out;
void *__real_memcpy(void *dst, const void *src, size_t n);
void *__wrap_memcpy(void *dst, const void *src, size_t n)
{
    uintptr_t p = (uintptr_t)src;
    if (__atomic_load_n(&copy_active, __ATOMIC_ACQUIRE) && p >= copy_base && p - copy_base < copy_len) {
        if (pthread_equal(pthread_self(), copy_main)) {
            __atomic_add_fetch(&copy_main_reads, 1, __ATOMIC_RELAXED);
        } else {
            int count = __atomic_add_fetch(&copy_worker_reads, 1, __ATOMIC_RELAXED);
            if (count == 1) {
                __atomic_store_n(&copy_entered, 1, __ATOMIC_RELEASE);
                double limit = now_s() + 2.0;
                while (!__atomic_load_n(&copy_release, __ATOMIC_ACQUIRE) && now_s() < limit) usleep(1000);
                if (!__atomic_load_n(&copy_release, __ATOMIC_ACQUIRE))
                    __atomic_store_n(&copy_timed_out, 1, __ATOMIC_RELAXED);
            }
        }
    }
    return __real_memcpy(dst, src, n);
}
static void copy_watch_scanout(sink_t *s)
{
    (void)s;
    if (!disp.cur.enabled || !disp.pix) return;
    copy_base = (uintptr_t)disp.pix;
    copy_len = (size_t)disp.cur.stride * disp.cur.height;
    __atomic_store_n(&copy_active, 1, __ATOMIC_RELEASE);
}
static sink_t copy_watch_sink = { "test-copy-watch", copy_watch_scanout, NULL, NULL, NULL };
/* the producer renders its next frame into a slot it may write (not one of the last two fetched) and announces it */
static int produce(void)
{
    int s = -1;
    for (int i = 0; i < 3 && s < 0; i++) if (i != held && i != prev) s = i;
    if (s == on_screen()) write_violations++;
    uint8_t px[GW * 4];
    size_t row_bytes = p_width * 4;
    memset(px, (int)(0x10 + ++pseq), sizeof(px));
    for (int y = 0; y < GH; y++)
        if (pwrite(pfd, px, row_bytes, (off_t)s * PSLOT + (off_t)y * row_bytes) != (ssize_t)row_bytes) { perror("pwrite"); exit(2); }
    front = s;
    qdp_frame_info f = { .seq = pseq, .x = 0, .y = 0, .w = p_width, .h = GH };
    host_frame_ready(NULL, &f);
    wake_cb(wake_fd, G_IO_IN, NULL);               /* the main loop's wake */
    scanout_settle();
    return s;
}

/* ------------------------------------------------------------------ the host fixture */
static sink_t kms_sink_under_test = { "kms", kms_sink_scanout, kms_sink_update, NULL, kms_sink_flip };
static void fixture_init_mode(bool exact)
{
    memset(&disp, 0, sizeof(disp)); memset(&hs, 0, sizeof(hs)); memset(&hstat, 0, sizeof(hstat)); memset(&v2, 0, sizeof(v2));
    memset(&kx, 0, sizeof(kx));
    front = 0; held = prev = -1; fetches = fetch_violations = write_violations = 0; pseq = 0;
    p_cursor_available = false; p_cursor_reads = 0;
    p_width = GW;
    pfd = memfd_create("kms-zc-scale-host-producer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (pfd < 0 || ftruncate(pfd, 3 * PSLOT) < 0) { perror("memfd"); exit(2); }
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) { perror("eventfd"); exit(2); }
    ops = &p_plugin; priv = NULL; abi = 4; v2.get_cursor = p_get_cursor;
    v2.flags = p_copy_audit_mode ? 0 : p_poll_retain2 ? QDP_F_SCANOUT_RETAIN2 : p_plugin.flags; /* no RETAIN2 or
                                                                                    damage, like tb-vga; R3: polled */
    opt.idle_fps = 0; opt.fps = 30; opt.kms_copy = false; listeners = g_ptr_array_new();
    kms = kzs_sink();
    if (exact) kzs_exact_mode(GW, GH);
    kms_negotiate_zero_copy();                     /* RETAIN2 permits zero-copy; otherwise the copy path */
    disp.sinks = g_ptr_array_new();
    if (p_copy_audit_mode) g_ptr_array_add(disp.sinks, &copy_watch_sink);
    g_ptr_array_add(disp.sinks, &kms_sink_under_test);
    disp_initial();                                /* slot 0 fetched and the first mode set dispatched */
    scanout_settle();
}
static void fixture_init(void) { fixture_init_mode(false); }
/* R2 fixture fix (L124's crash after SH-07 once struct kms grew a field): a case must end with no panel transition in
 * flight.  One left running (SH-07's deferred fetch began a KX_SCANOUT and the case ended) keeps its thread on the sink
 * that kzs_done frees, and that thread then reaches the next fixture's kernel double (its memfd number reused): a use
 * after free.  Reported as a failure, then the transition is ended (joined, its loop part run) before the sink goes. */
static unsigned fixture_no;
static void fixture_finish(void)
{
    fixture_no++;
    if (kx.kind != KX_NONE || kx.retry_src) {
        check(false, "fixture %u ends with a panel transition in flight (kind %d, thread %d, retry %u): the case must "
              "run its loop part first", fixture_no, (int)kx.kind, (int)kx.threaded, kx.retry_src);
        if (kx.retry_src) {                        /* as host_exit: no thread to wait for */
            g_source_remove(kx.retry_src); kx.retry_src = 0;
            if (kx.held) { kms_unhold(kms); kx.held = false; }
            g_clear_pointer(&kx.snap, g_bytes_unref);
            kx.kind = KX_NONE;
        }
        kx_pump(2.0);
        for (int i = 0; i < 100 && kx.kind != KX_NONE; i++) g_main_context_iteration(NULL, FALSE);   /* its kx_done */
        if (kx.kind != KX_NONE) { fprintf(stderr, "transition not ended\n"); exit(2); }
    }
    kzs_done();
    disp_unmap(); g_ptr_array_free(disp.sinks, TRUE); g_ptr_array_free(listeners, TRUE);
    close(wake_fd); close(pfd); wake_fd = pfd = -1; kms = NULL;
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a): the owner's main-loop callbacks queued by the sink's own timers (its ask
 * to begin a transition, when it has one), run with the sink's loop sources off the loop - held, as kx_pump's: its
 * DRM-fd watch would read the memfd double and its timers are fired by hand.  A transition begun there holds the sink
 * itself (its kx_done releases it); true then.  No owner callback queued: nothing runs, the sink as it was. */
static bool owner_idle(void)
{
    if (kx.kind != KX_NONE) return false;
    kms_hold(kms);
    for (int i = 0; i < 4 && kx.kind == KX_NONE; i++) g_main_context_iteration(NULL, FALSE);
    bool began = kx.kind != KX_NONE;
    if (!began) kms_unhold(kms);
    return began;
}
/* the sink's timer fired on this loop, then what the owner began from it - its thread, its loop part (kx_done), the
 * fetch callback the sink queued for kms_unhold - as a real main loop would run them next */
static void owner_settle(void)
{
    if (!owner_idle()) return;
    kx_pump(2.0);
    if (kzs_idle_queued()) kzs_fire_idle();
}
static int fire_timers(int max) { int n = 0; while (n < max && kzs_fire_timers()) { n++; owner_settle(); } return n; }

/* SH-01/02: both display exits refused (parked), then acknowledged; SH-03: the copied mode set refused, the CRTC off
 * acknowledged */
static void sh_exits(bool off_refused)
{
    const char *id = off_refused ? "SH-01" : "SH-03";
    fixture_init();
    kzs_fire_idle();                               /* the initial mode set's callback (no wait registered yet) */
    check(on_screen() == 0 && kzs_scaled_at(5, 0, 85, 64) && fetches == 1, "%s precondition: slot 0 scanned scaled "
          "zero-copy through the host dispatch", id);
    kzs_refuse(EINVAL, EINVAL, EINVAL, off_refused ? EINVAL : 0);
    kzs_log_begin();
    produce();                                     /* slot 1: fetched (pair 0,1), its flip refused */
    produce();                                     /* slot 2: written, held back by the host's wait */
    int fired = fire_timers(8);                    /* the flip retries, the exits, (parked) their retries */
    produce();                                     /* the producer goes on */
    const char *lg = kzs_log_end();
    int n_both = kzs_count(lg, "both refused"), n_off = kzs_count(lg, "CRTC off, screen blanked");
    if (off_refused) {
        check(fetches == 2 && fetch_violations == 0 && write_violations == 0 && on_screen() == 0 && disp.zc_wait,
              "SH-01 both exits refused: slot 0 stays on screen and in the producer's pair (fetches %d, pair %d,%d), the "
              "host keeps waiting, no slot on screen written (%d fetch / %d write violations)", fetches, prev, held,
              fetch_violations, write_violations);
        check(kzs_parked() && kzs_imports_live() > 0 && n_both == 1 && fired >= 4,
              "SH-01 parked: the exits' retry armed, the import alive, one line (%d)", n_both);
        kzs_refuse(0, 0, 0, 0);
        fire_timers(1);                            /* the exits again: the copied mode set acknowledged */
        kzs_events();
        check(on_screen() == -2 && kzs_imports_live() == 0 && !kzs_parked() && !disp.zc_wait && fetches == 3 &&
              disp.seq == pseq && fetch_violations == 0, "SH-02 acknowledged: the copied frame on screen (%d), imports "
              "released (%d), then the host fetched the waiting frame (fetches %d, seq %llu of %llu)", on_screen(),
              kzs_imports_live(), fetches, (unsigned long long)disp.seq, (unsigned long long)pseq);
        produce(); produce();
        check(fetch_violations == 0 && write_violations == 0 && disp.seq == pseq && on_screen() == -2,
              "SH-02 the copy path goes on: every frame fetched at once (seq %llu), no violation", (unsigned long long)disp.seq);
    } else {
        check(fetch_violations == 0 && write_violations == 0 && on_screen() == -1 && kzs_imports_live() == 0 && n_off == 1 &&
              !disp.zc_wait && fetches == 4 && disp.seq == pseq, "SH-03 the copied mode set refused, the CRTC off "
              "acknowledged: dark (%d), imports released (%d), one line (%d), only then the waiting frame fetched (fetches "
              "%d, %d/%d violations)", on_screen(), kzs_imports_live(), n_off, fetches, fetch_violations, write_violations);
        kzs_refuse(0, 0, 0, 0);
        produce();
        kzs_events();
        check(on_screen() == -2 && disp.seq == pseq && fetch_violations == 0 && write_violations == 0,
              "SH-03 the next frame sets the copied mode (on screen %d: -2 the copy path)", on_screen());
    }
    fixture_finish();
}

/* SH-04: a scanout that ends with nothing in flight (the guest's scanout off, then on again: same memfd and slots) queues
 * the sink's idle callback; the host's next flip starts before it runs.  It must not release the wait for that flip. */
static void sh_stale_ready(void)
{
    fixture_init();
    kzs_fire_idle();
    produce(); kzs_events();                       /* slot 1 flipped in: the host's wait callback registered */
    p_off_once = true;
    produce();                                     /* the scanout off: CRTC off, nothing in flight, the callback queued */
    produce();                                     /* slot 2 (pair 1,2): on again, the scaled mode set */
    bool queued = kzs_idle_queued();
    int on = on_screen();
    produce();                                     /* slot 0 (pair 2,0): a flip, in flight; slot 2 on screen */
    kzs_fire_idle();                               /* the older callback runs now */
    produce();                                     /* slot 1 written: must wait */
    check(queued && on == 2 && kzs_flip_pending() && disp.zc_wait && fetches == 5 && fetch_violations == 0 &&
          write_violations == 0, "SH-04 the queued callback (%d) with a newer flip in flight (%d) keeps the host waiting "
          "(%d; fetches %d, %d/%d violations)", queued, kzs_flip_pending(), disp.zc_wait, fetches, fetch_violations,
          write_violations);
    kzs_events();                                  /* the vblanks: slot 0 on screen, then the waiting slot 1 fetched and flipped in */
    check(on_screen() == 1 && fetches == 6 && fetch_violations == 0 && disp.seq == pseq && kzs_scaled_at(5, 0, 85, 64),
          "SH-04 the flip's completion releases it: the waiting slot 1 fetched and flipped in (on screen %d, fetches %d, seq "
          "%llu)", on_screen(), fetches, (unsigned long long)disp.seq);
    produce(); kzs_events(); produce(); kzs_events();
    check(fetch_violations == 0 && write_violations == 0 && disp.seq == pseq,
          "SH-04 steady flips: no slot on screen leaves the pair or is written");
    fixture_finish();
}

static void sh_mode_exit(void)
{
    fixture_init();
    kzs_fire_idle();
    check(on_screen() == 0 && kzs_scaled_at(5, 0, 85, 64) && fetches == 1,
          "SH-05 the old geometry is still a scaled scanout when the mode changes");
    /* A smaller frame fits the same producer allocation so the old slot can be reused. */
    p_width = 48;
    kzs_refuse(0, EINVAL, EINVAL, EINVAL);
    produce();
    kzs_fire_idle();
    produce();
    produce();
    check(on_screen() == 0 && fetches == 2 && disp.zc_wait && kzs_parked() &&
          fetch_violations == 0 && write_violations == 0,
          "SH-05 refused new geometry: slot 0 stays protected (fetches %d, violations %d/%d)",
          fetches, fetch_violations, write_violations);
    kzs_refuse(0, EINVAL, 0, EINVAL);
    fire_timers(1);
    kzs_events();
    check(on_screen() == -2 && fetches == 3 && !disp.zc_wait && !kzs_parked() && kzs_imports_live() == 0 &&
          fetch_violations == 0 && write_violations == 0 && disp.seq == pseq,
          "SH-05 acknowledged copy of new geometry releases the import then fetches the queued frame (fetches %d)",
          fetches);
    fixture_finish();
}

static void sh_mode_off_refused(void)
{
    fixture_init();
    kzs_fire_idle();
    kzs_refuse(0, 0, 0, EINVAL);
    p_off_once = true;
    produce();
    kzs_fire_idle();
    check(on_screen() == 0 && fetches == 2 && held == 0 && !disp.zc_wait && !kzs_parked(),
          "SH-06 a disabled result advanced no producer buffer, so after a refused OFF the ON fetch remains admissible");
    produce();
    kzs_events();
    check(on_screen() == front && fetches == 3 && !disp.zc_wait && !kzs_parked() &&
          fetch_violations == 0 && write_violations == 0 && disp.seq == pseq,
          "SH-06 a new ON restores scaled scanout after a refused OFF without exposing the old slot (fetches %d)", fetches);
    kzs_refuse(0, 0, 0, 0);
    fixture_finish();
}

/* A stationary cursor may map to a different position in each scanout geometry.
 * The host must refresh it when the frame is fetched, including after a deferred fetch. */
static void sh_cursor_geometry(void)
{
    fixture_init();
    kzs_fire_idle();
    memset(&cur, 0, sizeof(cur));
    p_cursor_available = true;
    host_cursor_changed(NULL);
    wake_cb(wake_fd, G_IO_IN, NULL);
    check(cur.have && cur.x == 64 && p_cursor_reads == 1,
          "SH-07 initial cursor fetched in the first geometry (x %d, reads %u)", cur.x, p_cursor_reads);

    const int before_same_mode = fetches;
    produce();
    kzs_events();
    check(fetches > before_same_mode && cur.x == 64 && p_cursor_reads == 1,
          "SH-07 a fetched same-geometry frame does not refresh the cursor (fetches %d, reads %u)",
          fetches, p_cursor_reads);

    p_width = 48;
    produce();
    check(cur.x == 48 && p_cursor_reads == 2,
          "SH-07 geometry change refreshes a stationary cursor (x %d, reads %u)", cur.x, p_cursor_reads);

    disp.zc_wait = true;
    p_width = 40;
    produce();
    check(cur.x == 48 && p_cursor_reads == 2,
          "SH-07 a deferred geometry does not refresh before its scanout is fetched (x %d, reads %u)",
          cur.x, p_cursor_reads);
    disp_fetch_ready(NULL);
    check(cur.x == 40 && p_cursor_reads == 3,
          "SH-07 the deferred fetch refreshes the stationary cursor (x %d, reads %u)", cur.x, p_cursor_reads);
    scanout_settle();                              /* R2 fixture fix: that fetch's geometry change is a KX_SCANOUT */

    p_cursor_available = false;
    fixture_finish();
}

/* A real host transition runs against the production sink, with the CRTC-off ioctl latched in the kernel double.
 * This checks the RETAIN2 producer's observable custody of the scanned slot, not a real GPU or guest. */
static void sh_panel_hold(bool refuse_off, bool resize)
{
    const char *id = resize ? (refuse_off ? "SH-08R" : "SH-08S") : "SH-09";
    fixture_init();
    kzs_fire_idle();
    check(on_screen() == 0 && kms_zero_copy(kms) && fetches == 1,
          "%s precondition: slot A is scanned zero-copy after its first modeset", id);
    if (refuse_off) kzs_refuse(0, 0, 0, EIO);
    kzs_latch_crtc_off();
    kx_begin(KX_RELEASE, NULL);
    p_no_pump = true;                              /* the frames below arrive while the release holds the sink */
    const double limit = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < limit) usleep(1000);
    bool entered = kzs_latch_entered();
    if (resize) p_width = 48;                      /* MODE instead of FLIP, same generation/allocation */
    produce();                                     /* fetch B; A is still physically scanned */
    produce();                                     /* C is announced and must stay queued */
    produce();                                     /* the producer continues while the ioctl is latched */
    check(entered && on_screen() == 0 && fetches == 2 && disp.zc_wait &&
          fetch_violations == 0 && write_violations == 0 && (held == 0 || prev == 0),
          "%s while release is latched: A stays in the retained pair and unwritten (entered %d, screen %d, "
          "fetches %d, pair %d/%d, wait %d, violations %d/%d)", id, entered, on_screen(),
          fetches, prev, held, disp.zc_wait, fetch_violations, write_violations);
    kzs_latch_open();                              /* always release and join, including on RED */
    p_no_pump = false;
    const double done = now_s() + 2.0;
    while (kx.kind != KX_NONE && now_s() < done) {
        g_main_context_iteration(NULL, FALSE);
        usleep(1000);
    }
    if (kx.kind != KX_NONE && kx.threaded) {
        pthread_join(kx.thread, NULL);
        kx.threaded = false;
    }
    if (kzs_idle_queued()) kzs_fire_idle();
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    check(kx.kind == KX_NONE && !disp.zc_wait && fetches >= 3 &&
          fetch_violations == 0 && write_violations == 0 &&
          (refuse_off ? on_screen() != 0 : on_screen() == -1),
          "%s after %s: the acknowledged off/replacement releases the queued frame (screen %d, fetches %d, "
          "wait %d, violations %d/%d)", id, refuse_off ? "off refusal" : "release",
          on_screen(), fetches, disp.zc_wait, fetch_violations, write_violations);
    if (refuse_off) kzs_refuse(0, 0, 0, 0);
    fixture_finish();
}

/* A panel release and both replacement paths can be refused together.  The old exact-mode slot remains scanned until an
 * acknowledged CRTC off or replacement; merely finishing the transition does not return the producer's custody. */
static void sh_panel_exact_refused(void)
{
    fixture_init_mode(true);
    kzs_fire_idle();
    check(on_screen() == 0 && kms_zero_copy(kms) && !kzs_scaled() && fetches == 1,
          "SH-10 precondition: slot A is scanned zero-copy in an exact mode");
    kzs_refuse(0, EINVAL, EINVAL, EIO);             /* release off, scaled replacement and copied replacement refuse */
    kzs_latch_crtc_off();
    kx_begin(KX_RELEASE, NULL);
    p_no_pump = true;                              /* the frames below arrive while the release holds the sink */
    const double limit = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < limit) usleep(1000);
    bool entered = kzs_latch_entered();
    p_width = 48;                                  /* same allocation, new mode */
    produce();                                     /* fetch B, still scanning A */
    produce();                                     /* C is queued */
    check(entered && on_screen() == 0 && fetches == 2 && disp.zc_wait &&
          fetch_violations == 0 && write_violations == 0,
          "SH-10 while held: A stays scanned and in the retained pair");
    kzs_latch_open();
    p_no_pump = false;
    const double done = now_s() + 2.0;
    while (kx.kind != KX_NONE && now_s() < done) {
        g_main_context_iteration(NULL, FALSE);
        usleep(1000);
    }
    if (kx.kind != KX_NONE && kx.threaded) {
        pthread_join(kx.thread, NULL);
        kx.threaded = false;
    }
    if (kzs_idle_queued()) kzs_fire_idle();
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    produce(); produce();
    check(kx.kind == KX_NONE && on_screen() == 0 && fetches == 2 && disp.zc_wait && kzs_parked() &&
          fetch_violations == 0 && write_violations == 0,
          "SH-10 refused off and replacements: keep A retained and unwritten (fetches %d, violations %d/%d)",
          fetches, fetch_violations, write_violations);
    kzs_refuse(0, EINVAL, 0, EIO);                 /* copied replacement is now acknowledged */
    fire_timers(1);
    kzs_events();
    check(on_screen() == -2 && fetches >= 3 && !disp.zc_wait && !kzs_parked() &&
          fetch_violations == 0 && write_violations == 0,
          "SH-10 acknowledged replacement releases custody and fetches the queued frame");
    kzs_refuse(0, 0, 0, 0);
    fixture_finish();
}

/* L118 D-KMS-OWNER-FRAME-IOCTLS (stand SMOKE-22 runs B/C, 2026-12-08: the guest's wake mode set held the BAR0 loop
 * 0.48 s, twice; its scanout off 0.16 s).  The guest's display sleeps (scanout off: the CRTC off) and wakes (scanout on:
 * a zero-copy mode set - an atomic commit when scaled (SH-11), a SETCRTC in an exact mode (SH-12)), that mode set waiting
 * in the kernel double.  Meanwhile the host's dispatch of the guest's frame returns at once (the main loop that serves
 * BAR0 goes on), it fetches nothing (the snapshot the mode set presents stays mapped and the producer's pair stays
 * intact) and the guest goes on: a 48-wide and then a 40-wide scanout.  Once the mode set ends, only the newest one is
 * fetched (the 48-wide never: newest wins), set, and on screen, with the last frame's seq (no completion lost).  On RED
 * a guard thread opens the latch after 1.5 s, so the dispatch's duration is measured, not hung. */
static int guard_stop;
static void *latch_guard(void *a)
{
    (void)a;
    for (int i = 0; i < 150 && !__atomic_load_n(&guard_stop, __ATOMIC_SEQ_CST); i++) usleep(10000);
    kzs_latch_open();
    return NULL;
}
static void sh_wake_latched(bool exact)
{
    const char *id = exact ? "SH-12" : "SH-11";
    fixture_init_mode(exact);
    kzs_fire_idle();
    check(on_screen() == 0 && kms_zero_copy(kms) && fetches == 1 && kzs_scaled() == !exact,
          "%s precondition: slot 0 scanned zero-copy (%s)", id, exact ? "exact" : "scaled");
    p_off_once = true;
    produce();                                     /* the guest's display sleeps: scanout off, the CRTC off */
    bool off_done = kx_pump(2.0);
    if (kzs_idle_queued()) kzs_fire_idle();
    check(off_done && on_screen() == -1 && !disp.cur.enabled && fetches == 2,
          "%s the scanout off: the CRTC off (screen %d, fetches %d)", id, on_screen(), fetches);
    kzs_latch_op(exact ? "setcrtc" : "modeset-commit");
    __atomic_store_n(&guard_stop, 0, __ATOMIC_SEQ_CST);
    pthread_t guard;
    pthread_create(&guard, NULL, latch_guard, NULL);
    p_no_pump = true;
    double t0 = now_s();
    produce();                                     /* the wake: the next slot fetched, its mode set latched */
    double took_ms = (now_s() - t0) * 1e3;
    const double lim = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < lim) usleep(1000);
    bool entered = kzs_latch_entered();
    int f_wake = fetches, s_wake = held;
    p_width = 48; produce();                       /* the guest goes on: another geometry */
    p_width = 40; produce();                       /* and a newer one: only this one is to be shown */
    check(entered && took_ms <= 250 && fetches == f_wake && f_wake == 3 && on_screen() == -1 &&
          fetch_violations == 0 && write_violations == 0 && (held == s_wake || prev == s_wake),
          "%s while the wake's mode set is latched: the frame's dispatch returned in %.0f ms (bound 250), no further "
          "fetch (%d -> %d), the screen dark (%d), the presented slot %d retained (pair %d,%d), violations %d/%d", id,
          took_ms, f_wake, fetches, on_screen(), s_wake, prev, held, fetch_violations, write_violations);
    kzs_latch_open();
    p_no_pump = false;
    bool done = false;
    for (int i = 0; i < 8; i++) {                  /* the transitions, the sink's callbacks and vblanks, until quiet */
        done = kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    __atomic_store_n(&guard_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(guard, NULL);
    check(done && fetches == f_wake + 1 && disp.cur.enabled && disp.cur.width == 40 && held == front &&
          on_screen() == front && disp.seq == pseq && !hs.frame && fetch_violations == 0 && write_violations == 0,
          "%s after the mode set: one fetch of the newest scanout (fetches %d, width %u), it is set and on screen (slot "
          "%d, front %d), the last frame's seq %llu of %llu, nothing left batched (%d), violations %d/%d", id, fetches,
          disp.cur.width, on_screen(), front, (unsigned long long)disp.seq, (unsigned long long)pseq, hs.frame,
          fetch_violations, write_violations);
    fixture_finish();
}

/* A single-buffer producer without RETAIN2 may write from the host main loop, as tb-vga's BAR0 callback does.
 * The host mapping aliases the producer memfd.  Hold the first off-main read of that mapping at the production
 * sink's memcpy, then write the same byte from the dispatching thread before releasing it. */
static void sh_copy_main_thread(void)
{
    p_copy_audit_mode = true; p_no_pump = true; copy_main = pthread_self();
    copy_active = copy_entered = copy_release = copy_main_reads = copy_worker_reads = copy_timed_out = 0;
    double start = now_s();
    fixture_init_mode(true);
    double dispatch_ms = (now_s() - start) * 1e3;
    double limit = now_s() + 0.5;
    while (!__atomic_load_n(&copy_entered, __ATOMIC_ACQUIRE) && now_s() < limit) usleep(1000);
    bool entered = __atomic_load_n(&copy_entered, __ATOMIC_ACQUIRE);
    bool held = kx.kind == KX_SCANOUT && kx.threaded;
    uint8_t byte = 0x5a;
    bool wrote = entered && held && pwrite(pfd, &byte, 1, 0) == 1;
    bool aliased = wrote && disp.pix[0] == byte;
    __atomic_store_n(&copy_release, 1, __ATOMIC_RELEASE);
    p_no_pump = false;
    bool done = kx_pump(2.0);
    __atomic_store_n(&copy_active, 0, __ATOMIC_RELEASE);
    int main_reads = __atomic_load_n(&copy_main_reads, __ATOMIC_RELAXED);
    int worker_reads = __atomic_load_n(&copy_worker_reads, __ATOMIC_RELAXED);
    int timed_out = __atomic_load_n(&copy_timed_out, __ATOMIC_RELAXED);
    check(done && on_screen() == -2 && !kms_zero_copy(kms) && !(v2.flags & QDP_F_SCANOUT_RETAIN2),
          "SH-13 precondition: a non-RETAIN2 scanout completed through the production KMS copy path (screen %d)", on_screen());
    check(!entered || (held && wrote && aliased && !timed_out && dispatch_ms <= 250),
          "SH-13 modeled main-loop write while a worker read was paused: entered %d, held %d, wrote %d, mapping sees "
          "write %d, timed out %d, dispatch %.1f ms", entered, held, wrote, aliased, timed_out, dispatch_ms);
    check(worker_reads == 0,
          "SH-13 qdp.h main-loop read contract: plugin mapping reads on main %d, worker %d", main_reads, worker_reads);
    p_copy_audit_mode = false;
    fixture_finish();
}

/* L118 KMS-OWNER-FRAME-IOCTLS R2 (audit HOLD 20261208T065545Z: "exercise creation failure with the modeled ioctl held
 * ... also exercise a held KX_SCANOUT off as well as wake-on").  The guest's display sleeps (scanout off) while the
 * zero-copy CRTC off waits in the kernel double: SH-14 with its KX_SCANOUT thread, SH-14b with the first creation of
 * that thread refused (EAGAIN, -Wl,--wrap=pthread_create, one-shot).  The frame's dispatch returns within 250 ms, the
 * CRTC off is entered off the dispatching thread (SH-14b: after a retry), the slot stays scanned and nothing is fetched
 * while it is held; once the latch opens the off is applied.  On RED a guard thread opens the latch after 1.5 s. */
static int fail_create_once;
static int p_write_after_snapshot;
static int p_write_after_snapshot_ok;
static uint32_t p_after_snapshot_color;
int __real_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg);
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*fn)(void *), void *arg)
{
    if (p_write_after_snapshot) {
        uint32_t pixels[GW * GH];
        for (size_t i = 0; i < GW * GH; ++i) pixels[i] = p_after_snapshot_color;
        p_write_after_snapshot = 0;
        p_write_after_snapshot_ok = pwrite(pfd, pixels, sizeof(pixels), (off_t)front * PSLOT) == (ssize_t)sizeof(pixels);
    }
    if (__atomic_exchange_n(&fail_create_once, 0, __ATOMIC_SEQ_CST)) return EAGAIN;
    return __real_pthread_create(t, a, fn, arg);
}
/* A polling producer can write through the shared BAR0 mapping while the host is in disp_tick.  Put the write
 * deterministically after the main-loop snapshot but before that tick's comparison, then check the actual scanned
 * dumb buffer after another polling tick.  Neither color may be lost, including the 0xff shadow sentinel value. */
static void sh_poll_snapshot_change(uint32_t color, const char *id)
{
    p_copy_audit_mode = true;
    fixture_init_mode(true);
    p_off_once = true;
    disp_tick(NULL);
    scanout_settle();
    kzs_events();                                 /* L118 R3: no flip left pending (its completion would redraw) */
    uint32_t pixels[GW * GH] = {0};
    bool black = pwrite(pfd, pixels, sizeof(pixels), (off_t)front * PSLOT) == (ssize_t)sizeof(pixels);
    p_after_snapshot_color = color;
    p_write_after_snapshot_ok = 0;
    p_write_after_snapshot = 1;
    disp_tick(NULL);                              /* off -> on: snapshot black, injected write follows */
    bool injected = p_write_after_snapshot_ok && !p_write_after_snapshot;
    scanout_settle();
    kzs_events();
    disp_tick(NULL);                              /* no further producer write */
    scanout_settle();
    kzs_events();
    uint32_t actual = kzs_front_pixel(0, 0);
    check(black && injected && actual == color,
          "%s polling snapshot change reaches the scanned pixel: injected %d, actual %08x expected %08x",
          id, injected, actual, color);
    p_copy_audit_mode = false;
    fixture_finish();
}
/* L118 R3 SH-16 (audit HOLD 20261208T082104Z: the zero-copy-to-copy fallback, the 0xff shadow sentinel and the
 * shadow_stale path must not hide a change).  A polled RETAIN2 producer (no plugin damage) is scanned zero-copy: its
 * ticks leave the shadow stale.  Its next slot's zero-copy flip is refused until the sink falls back to the copy path.
 * Then the producer writes its next slot all 0xffffffff (the sentinel value) and the host polls it: the copy on screen
 * must become that frame, by the following tick at the latest (no further producer write). */
static void produce_poll(uint32_t color)
{
    int s = -1;
    for (int i = 0; i < 3 && s < 0; i++) if (i != held && i != prev) s = i;
    if (s == on_screen()) write_violations++;
    static uint32_t px[GW * GH];
    for (size_t i = 0; i < (size_t)p_width * GH; i++) px[i] = color;
    size_t n = (size_t)p_width * 4 * GH;
    if (pwrite(pfd, px, n, (off_t)s * PSLOT) != (ssize_t)n) { perror("pwrite"); exit(2); }
    front = s; pseq++;
    disp_tick(NULL);
    scanout_settle();
}
static void sh_poll_fallback_sentinel(void)
{
    p_poll_retain2 = true;
    fixture_init();                                /* scaled zero-copy; its copy path: the guest 1:1 at +16+8 */
    kzs_fire_idle();
    bool zc0 = kms_zero_copy(kms) && on_screen() == 0;
    disp_tick(NULL);                               /* zero-copy, nobody else: the shadow goes stale */
    bool stale = disp.shadow_stale;
    kzs_refuse(EINVAL, EINVAL, 0, 0);              /* zero-copy flips and commits refused; the copied mode set not */
    produce_poll(0x11223344u);                     /* the next slot: its zero-copy flip refused */
    for (int i = 0; i < 8 && kms_zero_copy(kms); i++) { fire_timers(1); kzs_events(); }
    kzs_refuse(0, 0, 0, 0);
    kzs_events();
    scanout_settle();
    bool copy = !kms_zero_copy(kms) && on_screen() == -2;
    uint32_t before = copy ? kzs_front_pixel(17, 9) : 0;  /* the guest's (1,1); zero-copy: no copy-path buffer */
    produce_poll(0xffffffffu);                     /* the sentinel value */
    kzs_events();
    disp_tick(NULL);                               /* no further producer write */
    scanout_settle();
    kzs_events();
    uint32_t actual = !kms_zero_copy(kms) ? kzs_front_pixel(17, 9) : 0;
    check(zc0 && stale && copy && actual == 0xffffffffu && write_violations == 0,
          "SH-16 zero-copy (%d), a stale shadow (%d), the fallback to the copy path (%d, screen %d): an all-0xffffffff "
          "frame reaches the copied screen (pixel %08x before, %08x after; %d write violations)", zc0, stale, copy,
          on_screen(), before, actual, write_violations);
    p_poll_retain2 = false;
    fixture_finish();
}
/* L118 R4 SH-17 (audit HOLD 20261208T114832Z): a polled RETAIN2 producer (no plugin damage) scanned zero-copy, its
 * shadow stale.  The guest changes its scanout (a KX_SCANOUT): the zero-copy replacement and the copied mode set are
 * refused, the CRTC off is acknowledged - dark, the copied mode owed to the next update (resume_copy).  The next poll of
 * the unchanged all-white source is R3's forced full-frame refresh, so an update: that copied mode set's SETCRTC is
 * latched in the kernel double.  The poll must return at once (the main loop that serves BAR0 and the control socket
 * goes on), and once the latch opens the white frame is on the copied screen.  On RED a guard thread opens the latch
 * after 1.5 s, so the poll's duration is measured, not hung. */
static void sh_poll_resume_latched(void)
{
    p_poll_retain2 = true;
    fixture_init();
    kzs_fire_idle();
    bool zc0 = kms_zero_copy(kms) && on_screen() == 0;
    disp_tick(NULL);                               /* zero-copy, nobody else: the shadow goes stale */
    bool stale = disp.shadow_stale;
    kzs_refuse(EINVAL, EINVAL, EINVAL, 0);         /* zero-copy and copied mode sets refused; the CRTC off not */
    p_width = 48;
    p_no_pump = true;
    produce_poll(0xffffffffu);                     /* the guest's scanout change, all white: a KX_SCANOUT */
    p_no_pump = false;
    bool kx_began = kx.kind == KX_SCANOUT;
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    const int scr_dark = on_screen();
    bool dark = kx.kind == KX_NONE && !kms_zero_copy(kms) && scr_dark == -1 && disp.cur.width == 48;
    kzs_refuse(0, 0, 0, 0);
    kzs_latch_op("setcrtc");
    __atomic_store_n(&guard_stop, 0, __ATOMIC_SEQ_CST);
    pthread_t guard;
    pthread_create(&guard, NULL, latch_guard, NULL);
    double t0 = now_s();
    disp_tick(NULL);                               /* the unchanged white source: R3's forced refresh */
    double took_ms = (now_s() - t0) * 1e3;
    const double lim = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < lim) usleep(1000);
    bool entered = kzs_latch_entered();
    bool off_loop = kx.kind == KX_SCANOUT;
    check(zc0 && stale && kx_began && dark && entered && took_ms <= 250 && off_loop,
          "SH-17 zero-copy (%d), a stale shadow (%d); the scanout change (KX_SCANOUT %d) refused to dark (%d, screen %d); "
          "the next poll's copied mode set latched (entered %d): the poll returned in %.0f ms (bound 250), the mode set "
          "on a transition's thread (%d)", zc0, stale, kx_began, dark, scr_dark, entered, took_ms, off_loop);
    kzs_latch_open();
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    __atomic_store_n(&guard_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(guard, NULL);
    disp_tick(NULL);
    scanout_settle();
    kzs_events();
    uint32_t actual = on_screen() == -2 ? kzs_front_pixel(48, 32) : 0;
    check(kx.kind == KX_NONE && on_screen() == -2 && actual == 0xffffffffu && write_violations == 0,
          "SH-17 once the latch opened: the copied mode set (screen %d), the white frame on it (pixel %08x), %d write "
          "violations", on_screen(), actual, write_violations);
    p_poll_retain2 = false;
    fixture_finish();
}
/* L124 D-U6B-ORPHAN-TERMINAL R5 SH-17c (QMAC 20261208T151949Z finding 1): the same dark state (the copied mode owed:
 * kms_update_owes_mode).  An orphan's owed lease off runs (lease_off_begin: a KX_LEASE_OFF), its reconciliation latched
 * on the transition's thread; meanwhile the producer writes a new frame and the host polls it (port-0 damage: owed to
 * the held sink).  Once the reconciliation ends, the owed scanout is the owed copied mode set - kms_update's resume, a
 * KX_SCANOUT from the frame's snapshot, copy only - whose SETCRTC (latched) runs on the transition's thread: the loop's
 * part of the lease off returns at once, no zero-copy mode set is tried, and once the latch opens the new frame is on
 * the copied screen, no slot written while scanned.  The latch double: sh_lease_reconcile (the thread's duration only;
 * the reconciliation itself: kms-panel-test.c LS-16/LS-17). */
static int lo_arm, lo_entered, lo_open;
static pid_t lo_tid;
void sh_lease_reconcile(kms_t *k)
{
    if (__atomic_exchange_n(&lo_arm, 0, __ATOMIC_SEQ_CST)) {
        lo_tid = gettid();
        __atomic_store_n(&lo_entered, 1, __ATOMIC_SEQ_CST);
        for (int i = 0; i < 500 && !__atomic_load_n(&lo_open, __ATOMIC_SEQ_CST); ++i) usleep(10000);
    }
    kms_lease_reconcile(k);
}
static void sh_lease_off_damage(void)
{
    p_poll_retain2 = true;
    fixture_init();
    kzs_fire_idle();
    disp_tick(NULL);
    kzs_refuse(EINVAL, EINVAL, EINVAL, 0);         /* the scanout change refused to dark, as SH-17 */
    p_width = 48;
    produce_poll(0xffffffffu);
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    const bool dark = kx.kind == KX_NONE && !kms_zero_copy(kms) && on_screen() == -1 && kms_update_owes_mode(kms);
    kzs_refuse(0, 0, 0, 0);
    __atomic_store_n(&lo_entered, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&lo_open, 0, __ATOMIC_SEQ_CST);
    __atomic_store_n(&lo_arm, 1, __ATOMIC_SEQ_CST);
    lease_off_begin();                             /* an orphan's owed lease off */
    const bool began = kx.kind == KX_LEASE_OFF;
    for (double lim = now_s() + 2.0; !__atomic_load_n(&lo_entered, __ATOMIC_SEQ_CST) && now_s() < lim;) usleep(1000);
    const bool lo_in = __atomic_load_n(&lo_entered, __ATOMIC_SEQ_CST) && lo_tid != gettid();
    p_no_pump = true;
    produce_poll(0x13572468u);                     /* port-0 damage while the lease off holds the sink */
    p_no_pump = false;
    const bool owed = kx.kind == KX_LEASE_OFF && kx.scanout_owed;
    kzs_latch_op("setcrtc");
    __atomic_store_n(&guard_stop, 0, __ATOMIC_SEQ_CST);
    pthread_t guard;
    pthread_create(&guard, NULL, latch_guard, NULL);
    __atomic_store_n(&lo_open, 1, __ATOMIC_SEQ_CST);
    const double t0 = now_s();
    double took_ms = -1;
    while (now_s() < t0 + 2.0) {                   /* the loop's part of the lease off (kx_done) */
        g_main_context_iteration(NULL, FALSE);
        if (kx.kind != KX_LEASE_OFF) { took_ms = (now_s() - t0) * 1e3; break; }
        usleep(1000);
    }
    for (double lim = now_s() + 2.0; !kzs_latch_entered() && now_s() < lim;) usleep(1000);
    const bool entered = kzs_latch_entered(), off_loop = kx.kind == KX_SCANOUT && kx.threaded;
    const bool zc_mid = kms_zero_copy(kms);
    check(dark && began && lo_in && owed && took_ms >= 0 && took_ms <= 250 && entered && off_loop && !zc_mid,
          "SH-17c the copied mode owed (dark %d); a lease off (KX_LEASE_OFF %d) latched on its thread (%d) while port-0 "
          "damage came (owed %d): its end returned in %.0f ms (bound 250), the owed copied mode set latched (entered %d) "
          "on a transition's thread (%d), no zero-copy (%d)", dark, began, lo_in, owed, took_ms, entered, off_loop,
          zc_mid);
    kzs_latch_open();
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    __atomic_store_n(&guard_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(guard, NULL);
    disp_tick(NULL);
    scanout_settle();
    kzs_events();
    const uint32_t actual = on_screen() == -2 ? kzs_front_pixel(48, 32) : 0;
    check(kx.kind == KX_NONE && !kms_zero_copy(kms) && on_screen() == -2 && actual == 0x13572468u &&
          write_violations == 0, "SH-17c once the latch opened: the copied screen (%d, zero-copy %d), the new frame on it "
          "(pixel %08x), %d write violations", on_screen(), kms_zero_copy(kms), actual, write_violations);
    p_poll_retain2 = false;
    fixture_finish();
}
/* SH-17b: the same dark state; the owed copied mode set refused again: it stays owed (dark, nothing fetched beyond the
 * current frame), it is not retried by every poll of an unchanged source, and the producer's next write sets it (the
 * whole new frame on the copied screen).  The refusal/retry outcome of kms_update's resume, now off the loop. */
static void sh_poll_resume_refused(void)
{
    p_poll_retain2 = true;
    fixture_init();
    kzs_fire_idle();
    disp_tick(NULL);
    kzs_refuse(EINVAL, EINVAL, EINVAL, 0);
    p_width = 48;
    produce_poll(0xffffffffu);
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    bool dark = kx.kind == KX_NONE && !kms_zero_copy(kms) && on_screen() == -1;
    disp_tick(NULL);                               /* the forced refresh: the copied mode set, refused again */
    int set1 = kx.kind == KX_SCANOUT;              /* begun on a transition's thread */
    for (int i = 0; i < 4 && kx.kind != KX_NONE; i++) { kx_pump(2.0); g_main_context_iteration(NULL, FALSE); }
    bool still_dark = kx.kind == KX_NONE && on_screen() == -1;
    int set2 = 0;
    for (int i = 0; i < 3; i++) { disp_tick(NULL); if (kx.kind != KX_NONE) { set2++; kx_pump(2.0); } }
    bool no_kx = kx.kind == KX_NONE;           /* the unchanged source: no retry per poll */
    kzs_refuse(0, 0, 0, 0);
    produce_poll(0x55667788u);                     /* the producer's next write: the update sets the mode */
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    disp_tick(NULL);
    scanout_settle();
    kzs_events();
    uint32_t actual = on_screen() == -2 ? kzs_front_pixel(48, 32) : 0;
    check(dark && set1 >= 1 && still_dark && no_kx && set2 == 0 && kx.kind == KX_NONE && on_screen() == -2 &&
          actual == 0x55667788u && write_violations == 0,
          "SH-17b dark (%d); the owed copied mode set refused again (on a transition %d, still dark %d); unchanged polls "
          "retry nothing (%d, %d transitions); the next write sets it (screen %d, pixel %08x), %d write violations", dark,
          set1, still_dark, no_kx, set2, on_screen(), actual, write_violations);
    p_poll_retain2 = false;
    fixture_finish();
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a): the mode sets the sink's own zero-copy flip refusals escalate to, each
 * latched in the kernel double while the sink's timer fires on this (the BAR0 and control) loop:
 *   SH-18  an exact (unscaled) scanout: its 3rd refused flip's SETCRTC to the wanted slot;
 *   SH-18b a scaled scanout: the 3rd refused flip's scaled re-commit refused, the scaled exit's copied SETCRTC;
 *   SH-18c both exits refused (parked): the park retry, the copied mode set refused again, its CRTC off.
 * Each timer callback must return within 250 ms with that step on a transition's thread (kx.kind KX_SCANOUT; the
 * fetch gate shut meanwhile: nothing fetched), and once the latch opens: SH-18 the wanted slot scanned, SH-18b the
 * wanted frame on the copied screen, SH-18c dark; then the waiting frame fetched, no slot on screen written.  On RED a
 * guard thread opens the latch after 1.5 s, so the callback's duration is measured, not hung. */
static void sh_flip_escalation_latched(int variant)
{
    static const char *ids[] = { "SH-18", "SH-18b", "SH-18c" };
    const char *id = ids[variant];
    fixture_init_mode(variant == 0);
    kzs_fire_idle();
    bool pre = kms_zero_copy(kms) && on_screen() == 0 && kzs_scaled() == (variant != 0) && fetches == 1;
    if (variant == 0) kzs_refuse(EINVAL, 0, 0, 0);          /* flips refused; the SETCRTC acknowledged */
    else if (variant == 1) kzs_refuse(EINVAL, EINVAL, 0, 0); /* flips and the scaled re-commit refused */
    else kzs_refuse(EINVAL, EINVAL, EINVAL, EINVAL);       /* both exits refused too: parked */
    produce();                                     /* slot 1 fetched, its flip refused (the retry armed) */
    int f1 = fetches;
    if (variant == 2) {
        fire_timers(3);                            /* the flip retries, the escalation, the exits: parked */
        pre = pre && kzs_parked() && on_screen() == 0 && kx.kind == KX_NONE;
        kzs_refuse(EINVAL, EINVAL, EINVAL, 0);     /* the copied mode set still refused; the CRTC off not */
    }
    kzs_latch_op(variant == 2 ? "crtc-off" : "setcrtc");
    __atomic_store_n(&guard_stop, 0, __ATOMIC_SEQ_CST);
    pthread_t guard;
    pthread_create(&guard, NULL, latch_guard, NULL);
    double worst = 0;
    int fired = 0;
    for (int i = 0; i < 4 && kx.kind == KX_NONE && !kzs_latch_entered(); i++) {
        double t0 = now_s();
        int f = kzs_fire_timers();                 /* the sink's retry (or park) timer on this loop */
        double ms = (now_s() - t0) * 1e3;
        if (!f) break;
        fired++;
        if (ms > worst) worst = ms;
        t0 = now_s();
        owner_idle();                              /* the owner's callback it queued, on this loop */
        ms = (now_s() - t0) * 1e3;
        if (ms > worst) worst = ms;
    }
    const double lim = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < lim) usleep(1000);
    bool entered = kzs_latch_entered();
    bool off_loop = kx.kind == KX_SCANOUT;
    bool gate = disp.zc_wait && fetches == f1;
    check(pre && entered && worst <= 250 && off_loop && gate,
          "%s zero-copy %s (%d); %s latched (entered %d): the sink's timer callbacks (%d) returned within %.0f ms "
          "(bound 250), the step on a transition's thread (%d), nothing fetched meanwhile (%d)", id,
          variant ? "scaled" : "exact", pre, variant == 0 ? "the 3rd refused flip's SETCRTC" : variant == 1 ?
          "the scaled exit's copied SETCRTC" : "the park retry's CRTC off", entered, fired, worst, off_loop, gate);
    kzs_latch_open();
    for (int i = 0; i < 8; i++) {
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    __atomic_store_n(&guard_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(guard, NULL);
    uint32_t mw = 0, mh = 0, hz = 0;
    kms_mode(kms, &mw, &mh, &hz);
    uint32_t px = on_screen() == -2 ? kzs_front_pixel(mw / 2, mh / 2) : 0;
    bool shown = variant == 0 ? on_screen() == 1 && kms_zero_copy(kms) :
                 variant == 1 ? on_screen() == -2 && px == 0x11111111u && kzs_imports_live() == 0 :
                                on_screen() == -1 && kzs_imports_live() == 0 && !kzs_parked();
    check(kx.kind == KX_NONE && shown && !disp.zc_wait && fetch_violations == 0 && write_violations == 0,
          "%s once the latch opened: on screen %d (pixel %08x, imports %d), the gate open (%d), %d fetch / %d write "
          "violations", id, on_screen(), px, kzs_imports_live(), !disp.zc_wait, fetch_violations, write_violations);
    kzs_refuse(0, 0, 0, 0);
    produce();                                     /* the producer goes on */
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    check(disp.seq == pseq && fetch_violations == 0 && write_violations == 0 && kx.kind == KX_NONE,
          "%s the next frame fetched (seq %llu of %llu, screen %d), no violation", id, (unsigned long long)disp.seq,
          (unsigned long long)pseq, on_screen());
    fixture_finish();
}
/* L118 residual (a) R2 (audit HOLD 20261208T151004Z): the sink's owed escalation is the sink's own state (esc_step),
 * which a transition's worker writes (kms_release's accepted CRTC off cancels it).  The owner may ask for it only while
 * no transition runs (it is this loop's then).  Both queries are observed at the link boundary (-Wl,--wrap), by state,
 * not by timing: owed_active counts owed queries made while kx.kind was not KX_NONE (every case; checked at the end
 * too); esc_runs counts the escalations a transition's thread ran. */
static int owed_calls, owed_active, esc_runs, esc_done;
bool __real_kms_escalation_owed(const kms_t *k);
bool __wrap_kms_escalation_owed(const kms_t *k)
{
    owed_calls++;
    if (kx.kind != KX_NONE) owed_active++;
    return __real_kms_escalation_owed(k);
}
void __real_kms_escalate_snapshot(kms_t *k, GBytes *pix, uint32_t stride);
void __wrap_kms_escalate_snapshot(kms_t *k, GBytes *pix, uint32_t stride)
{
    __atomic_add_fetch(&esc_runs, 1, __ATOMIC_SEQ_CST);
    __real_kms_escalate_snapshot(k, pix, stride);
    __atomic_add_fetch(&esc_done, 1, __ATOMIC_SEQ_CST);   /* R3: returned (what it left in the sink is readable) */
}
/* SH-19 / SH-19b: a refused flip's escalation queued (the sink's ask: the owner's idle), then a panel release begins
 * before that idle runs, its CRTC off latched in the kernel double (its worker owns the sink).  The idle is dispatched
 * meanwhile: it must not ask the sink (no owed query while the release runs), only record the escalation as owed; the
 * scanned slot stays in the producer's retained pair, nothing fetched.  Once the latch opens and the release joins:
 *   SH-19  the CRTC off acknowledged: the release cancelled the step - no escalation runs, the panel is off and released,
 *          the fetch gate open;
 *   SH-19b the CRTC off refused: the panel is kept and the step still owed - it runs only after the join (one
 *          escalation, on a KX_SCANOUT), its SETCRTC scans the wanted slot, the fetch gate open.
 * Then the producer's next frame is fetched, with no fetch or write violation. */
static void sh_escalation_during_release(bool off_refused)
{
    const char *id = off_refused ? "SH-19b" : "SH-19";
    fixture_init_mode(true);
    kzs_fire_idle();
    bool pre = kms_zero_copy(kms) && on_screen() == 0 && !kzs_scaled() && fetches == 1;
    kzs_refuse(EINVAL, 0, 0, 0);                   /* flips refused; a SETCRTC acknowledged */
    produce();                                     /* slot 1 fetched, its flip refused (the retry armed) */
    const int f1 = fetches;
    for (int i = 0; i < 4 && !kx.esc_src; i++)     /* the flip retries, until the sink asks for its escalation */
        if (!kzs_fire_timers()) break;
    const bool queued = kx.esc_src != 0 && kx.kind == KX_NONE && !kx.esc_owed;
    const int runs0 = __atomic_load_n(&esc_runs, __ATOMIC_SEQ_CST), active0 = owed_active, calls0 = owed_calls;
    if (off_refused) kzs_refuse(EINVAL, 0, 0, EIO);
    kzs_latch_crtc_off();
    kx_begin(KX_RELEASE, NULL);                    /* the panel release, before the escalation's idle */
    p_no_pump = true;
    const double lim = now_s() + 2.0;
    while (!kzs_latch_entered() && now_s() < lim) usleep(1000);
    const bool entered = kzs_latch_entered();
    for (int i = 0; i < 20 && kx.esc_src; i++) g_main_context_iteration(NULL, FALSE);   /* the idle, on this loop */
    produce();                                     /* the producer goes on meanwhile */
    const bool during = kx.kind == KX_RELEASE && !kx.esc_src && kx.esc_owed && !kx.escalate;
    check(pre && queued && entered && during && owed_active == active0 && on_screen() == 0 && fetches == f1 &&
          disp.zc_wait && fetch_violations == 0 && write_violations == 0,
          "%s the escalation's idle while the release's CRTC off is latched (pre %d, queued %d, entered %d): recorded "
          "owed without asking the sink (%d, owed queries meanwhile %d), slot 0 still scanned (%d), nothing fetched "
          "(%d -> %d, wait %d), violations %d/%d", id, pre, queued, entered, during, owed_active - active0,
          on_screen(), f1, fetches, disp.zc_wait, fetch_violations, write_violations);
    kzs_latch_open();
    p_no_pump = false;
    for (int i = 0; i < 8; i++) {                  /* the release's kx_done, then what it began */
        kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    const int runs = __atomic_load_n(&esc_runs, __ATOMIC_SEQ_CST) - runs0;
    /* the gate opened: the frame produced while the release ran is fetched (SH-19b: once the escalation scanned the
     * wanted slot; that frame's own flip is still refused here - flips stay refused - and waits for its retry) */
    const bool shown = off_refused ? on_screen() == 1 && kms_zero_copy(kms) && kms_is_owner(kms)
                                   : on_screen() == -1 && !kms_is_owner(kms) && !disp.zc_wait;
    check(kx.kind == KX_NONE && !kx.esc_owed && !kx.esc_src && owed_active == active0 && owed_calls > calls0 &&
          runs == (off_refused ? 1 : 0) && shown && fetches == f1 + 1 && fetch_violations == 0 &&
          write_violations == 0,
          "%s after the release joined (CRTC off %s): the owed query asked after it (%d, none while active %d), "
          "escalations run %d (want %d), screen %d (owner %d), the waiting frame fetched (%d -> %d, wait %d), "
          "violations %d/%d", id, off_refused ? "refused" : "acknowledged", owed_calls - calls0, owed_active == active0,
          runs, off_refused ? 1 : 0, on_screen(), kms_is_owner(kms), f1, fetches, disp.zc_wait, fetch_violations,
          write_violations);
    kzs_refuse(0, 0, 0, 0);
    fire_timers(4);                                /* SH-19b: that frame's flip retried, now acknowledged */
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    produce();
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    check(disp.seq == pseq && fetch_violations == 0 && write_violations == 0 && kx.kind == KX_NONE,
          "%s the next frame fetched (seq %llu of %llu, screen %d), no violation", id, (unsigned long long)disp.seq,
          (unsigned long long)pseq, on_screen());
    fixture_finish();
}
/* L118 residual (a) R3 (the 151004Z ruling's controls for the combined restack, after L124 D-KX-REFUSED-FLIP-RETRY-RATE
 * R2 on main): an exact zero-copy scanout whose flips and whose escalation's SETCRTC are refused.
 *   SH-20  the third refusal other than EBUSY defers the escalation (no retry wanted meanwhile) to the owner's
 *          KX_SCANOUT; on that thread (the sink held) the SETCRTC is refused, so the retry wanted is the slow one
 *          (ZC_PARK_RETRY_MS), recorded held (SRC_HELD: no GLib call off the loop) and armed by kms_unhold in kx_done at
 *          that interval - due 500..1000 ms ahead, not at the 16 ms flip rate; the wanted slot latched, nothing fetched.
 *   SH-20b that slow retry firing: the flip refused again, deferred again, one more escalation on the owner's thread,
 *          its SETCRTC refused: held and re-armed at the slow interval again (one KX_SCANOUT per slow retry), the slow
 *          notice logged once for the slot; then the SETCRTC acknowledged: the next slow retry's escalation scans the
 *          wanted slot, the gate opens, the next frame is fetched, no fetch/write violation.
 * The retry is fired by hand (kzs_fire_timers) and its armed source's ready time observed: nominal timers, not a
 * wall-clock rate measurement. */
static bool sh20_escalate(int *done0, unsigned *held_ms, bool *held)
{
    *done0 = __atomic_load_n(&esc_done, __ATOMIC_SEQ_CST);
    if (!owner_idle()) return false;               /* the owner's KX_SCANOUT, its thread on the held sink */
    const double lim = now_s() + 2.0;
    while (__atomic_load_n(&esc_done, __ATOMIC_SEQ_CST) == *done0 && now_s() < lim) usleep(1000);
    bool ran = __atomic_load_n(&esc_done, __ATOMIC_SEQ_CST) == *done0 + 1 && kx.kind == KX_SCANOUT;
    *held_ms = kzs_retry_ms(); *held = kzs_retry_held();   /* before kx_done's kms_unhold */
    kx_pump(2.0);
    if (kzs_idle_queued()) kzs_fire_idle();
    return ran && kx.kind == KX_NONE;
}
static void sh_refused_escalation_slow(void)
{
    fixture_init_mode(true);
    kzs_fire_idle();
    bool pre = kms_zero_copy(kms) && on_screen() == 0 && !kzs_scaled() && fetches == 1;
    kzs_refuse(EINVAL, 0, EINVAL, 0);              /* every flip and every SETCRTC refused */
    kzs_log_begin();
    produce();                                     /* slot 1 fetched, its flip refused: refusal 1 (the 16 ms retry) */
    const int f1 = fetches;
    long due16 = kzs_retry_due_ms();
    for (int i = 0; i < 4 && !kx.esc_src; i++) if (!kzs_fire_timers()) break;   /* refusals 2, 3: the 3rd deferred */
    bool deferred = kx.esc_src != 0 && kzs_retry_ms() == 0 && !kzs_retry_held() && kx.kind == KX_NONE;
    int d0 = 0; unsigned hms = 0; bool hsrc = false;
    bool ran = sh20_escalate(&d0, &hms, &hsrc);
    long due = kzs_retry_due_ms();
    check(pre && due16 >= 0 && due16 <= 16 && deferred && ran && hsrc && hms == 1000 && due > 500 && due <= 1000 &&
          on_screen() == 0 && fetches == f1 && disp.zc_wait && fetch_violations == 0 && write_violations == 0,
          "SH-20 the flip refused 3 times (first retry %ld ms ahead), the escalation deferred (%d), on the owner's thread "
          "its SETCRTC refused (ran %d): the retry held (%d) at %u ms, armed by kms_unhold %ld ms ahead (want 500..1000); "
          "slot 0 scanned (%d), nothing fetched (%d -> %d, wait %d), violations %d/%d", due16, deferred, ran, hsrc, hms,
          due, on_screen(), f1, fetches, disp.zc_wait, fetch_violations, write_violations);
    kzs_fire_timers();                             /* that slow retry: the flip refused again (refusal 4), deferred */
    bool deferred2 = kx.esc_src != 0 && kzs_retry_ms() == 0;
    unsigned hms2 = 0; bool hsrc2 = false;
    bool ran2 = sh20_escalate(&d0, &hms2, &hsrc2);
    long due2 = kzs_retry_due_ms();
    const char *lg = kzs_log_end();
    int notices = kzs_count(lg, "retried every 1000 ms");
    check(deferred2 && ran2 && hsrc2 && hms2 == 1000 && due2 > 500 && due2 <= 1000 && notices == 1 && on_screen() == 0 &&
          fetches == f1 && disp.zc_wait,
          "SH-20b the slow retry fired: deferred again (%d), one more escalation on the owner's thread (%d), its SETCRTC "
          "refused: held (%d) at %u ms, re-armed %ld ms ahead (want 500..1000); the slow notice %d time(s) (want 1); "
          "nothing fetched (%d)", deferred2, ran2, hsrc2, hms2, due2, notices, fetches);
    kzs_refuse(EINVAL, 0, 0, 0);                   /* the SETCRTC acknowledged now (flips still refused) */
    kzs_fire_timers();                             /* the next slow retry: deferred, its escalation scans the slot */
    unsigned hms3 = 0; bool hsrc3 = false;
    bool ran3 = sh20_escalate(&d0, &hms3, &hsrc3);
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    bool shown = on_screen() == 1 && kms_zero_copy(kms) && !disp.zc_wait && kzs_retry_ms() == 0;
    kzs_refuse(0, 0, 0, 0);
    produce();
    kzs_events();
    if (kzs_idle_queued()) kzs_fire_idle();
    check(ran3 && shown && disp.seq == pseq && fetch_violations == 0 && write_violations == 0 && kx.kind == KX_NONE,
          "SH-20b then the SETCRTC acknowledged: the next slow retry's escalation (%d) scans the wanted slot (screen %d, "
          "gate open %d, retry %u ms); the next frame fetched (seq %llu of %llu), violations %d/%d", ran3, on_screen(),
          !disp.zc_wait, kzs_retry_ms(), (unsigned long long)disp.seq, (unsigned long long)pseq, fetch_violations,
          write_violations);
    fixture_finish();
}
static void sh_off_latched(bool fail_create)
{
    const char *id = fail_create ? "SH-14b" : "SH-14";
    fixture_init_mode(true);
    kzs_fire_idle();
    check(on_screen() == 0 && kms_zero_copy(kms) && fetches == 1, "%s precondition: slot 0 scanned zero-copy", id);
    kzs_latch_op("crtc-off");
    __atomic_store_n(&guard_stop, 0, __ATOMIC_SEQ_CST);
    pthread_t guard;
    pthread_create(&guard, NULL, latch_guard, NULL);
    p_no_pump = true;
    __atomic_store_n(&fail_create_once, fail_create ? 1 : 0, __ATOMIC_SEQ_CST);
    p_off_once = true;
    double t0 = now_s();
    produce();                                     /* the guest's display sleeps: its CRTC off latched */
    double took_ms = (now_s() - t0) * 1e3;
    bool refused = fail_create && !__atomic_load_n(&fail_create_once, __ATOMIC_SEQ_CST);
    const double lim = now_s() + 2.0;              /* this loop goes on (a retry is its timer) */
    while (!kzs_latch_entered() && now_s() < lim) { g_main_context_iteration(NULL, FALSE); usleep(1000); }
    bool entered = kzs_latch_entered();
    bool held_on = kx.kind == KX_SCANOUT && on_screen() == 0;
    int f_off = fetches;
    produce();                                     /* a frame meanwhile: batched, not fetched */
    check((!fail_create || refused) && entered && took_ms <= 250 && held_on && fetches == f_off && f_off == 2 &&
          fetch_violations == 0 && write_violations == 0,
          "%s while the guest's scanout off is latched%s: the dispatch returned in %.0f ms (bound 250), the CRTC off "
          "entered %d, slot 0 still scanned %d, nothing fetched (%d -> %d), violations %d/%d", id,
          fail_create ? " and its first thread refused" : "", took_ms, entered, held_on, f_off, fetches,
          fetch_violations, write_violations);
    kzs_latch_open();
    p_no_pump = false;
    bool done = false;
    for (int i = 0; i < 8; i++) {                  /* the off, then the batched frame (a wake), until quiet */
        done = kx_pump(2.0);
        if (kzs_idle_queued()) kzs_fire_idle();
        kzs_events();
        if (kzs_idle_queued()) kzs_fire_idle();
        if (kx.kind == KX_NONE && !kzs_idle_queued()) break;
    }
    __atomic_store_n(&guard_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(guard, NULL);
    check(done && fetches == f_off + 1 && disp.cur.enabled && on_screen() == front && front != 0 &&
          fetch_violations == 0 && write_violations == 0,
          "%s once the latch opened: the off applied, then one fetch of the batched frame (fetches %d -> %d), it is on "
          "screen (slot %d, front %d), violations %d/%d", id, f_off, fetches, on_screen(), front, fetch_violations,
          write_violations);
    fixture_finish();
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sh_exits(true);
    sh_exits(false);
    sh_stale_ready();
    sh_mode_exit();
    sh_mode_off_refused();
    sh_cursor_geometry();
    sh_panel_hold(false, true);
    sh_panel_hold(true, true);
    sh_panel_hold(false, false);                   /* first FLIP after first modeset; release must wake the fetch gate */
    sh_panel_exact_refused();
    sh_wake_latched(false);
    sh_wake_latched(true);
    sh_copy_main_thread();
    sh_poll_snapshot_change(0xeeeeeeeeu, "SH-15");
    sh_poll_snapshot_change(0xffffffffu, "SH-15 white");
    sh_poll_fallback_sentinel();                   /* R3 */
    sh_poll_resume_latched();                      /* R4 */
    sh_poll_resume_refused();
    sh_lease_off_damage();                         /* L124 orphan R5 */
    sh_off_latched(false);                        /* R2 */
    sh_off_latched(true);
    for (int v = 0; v < 3; v++) sh_flip_escalation_latched(v);   /* residual (a) */
    sh_escalation_during_release(false);           /* residual (a) R2 */
    sh_escalation_during_release(true);
    sh_refused_escalation_slow();                  /* residual (a) R3: with L124's refused-flip rate on main */
    check(owed_active == 0 && owed_calls > 0, "SH-19 all cases: the sink's owed escalation asked %d times, %d of them "
          "while a transition ran (want 0)", owed_calls, owed_active);
    printf("KMS-ZC-SCALE-HOST: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
