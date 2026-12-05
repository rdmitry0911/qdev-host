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
#include "qdev-host.c"
#undef main

/* kms-zc-scale-test.c -DKZS_LIB */
kms_t *kzs_sink(void);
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
static int pfd = -1, p_scanout_fd = -1;
static uint32_t p_width, p_height;             /* geometry may change while this memfd still has capacity */
static int front, held = -1, prev = -1;        /* the slot of the next fetch; the last two fetched */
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
    if (held != front) { prev = held; held = front; }
    int s = on_screen();
    if (s >= 0 && s != held && s != prev) fetch_violations++;   /* the slot on screen left the producer's pair */
    *out = (qdp_scanout){ .enabled = true, .fd = p_scanout_fd, .offset = (uint32_t)front * PSLOT,
                          .width = p_width, .height = p_height, .stride = p_width * 4, .pixman_format = 0x20020888u };
    return true;
}
static bool p_get_cursor(void *c, qdp_cursor *out) { (void)c; (void)out; return false; }
static const qdp_device_ops p_plugin = {
    .abi_version = 4, .name = "retain2-producer", .version = "test",
    .get_scanout = p_get_scanout, .get_cursor = p_get_cursor,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2,
};
/* the producer renders its next frame into a slot it may write (not one of the last two fetched) and announces it */
static int produce(void)
{
    int s = -1;
    for (int i = 0; i < 3 && s < 0; i++) if (i != held && i != prev) s = i;
    if (s == on_screen()) write_violations++;
    uint8_t px[GW * 4];
    memset(px, (int)(0x10 + ++pseq), sizeof(px));
    size_t stride = p_width * 4;
    for (uint32_t y = 0; y < p_height; y++) {
        if (pwrite(pfd, px, stride, (off_t)s * PSLOT + (off_t)y * stride) != (ssize_t)stride) {
            perror("pwrite");
            exit(2);
        }
    }
    front = s;
    qdp_frame_info f = { .seq = pseq, .x = 0, .y = 0, .w = p_width, .h = p_height };
    host_frame_ready(NULL, &f);
    wake_cb(wake_fd, G_IO_IN, NULL);               /* the main loop's wake */
    return s;
}

/* ------------------------------------------------------------------ the host fixture */
static sink_t kms_sink_under_test = { "kms", kms_sink_scanout, kms_sink_update, NULL, kms_sink_flip };
static void fixture_init(void)
{
    memset(&disp, 0, sizeof(disp)); memset(&hs, 0, sizeof(hs)); memset(&hstat, 0, sizeof(hstat)); memset(&v2, 0, sizeof(v2));
    front = 0; held = prev = -1; fetches = fetch_violations = write_violations = 0; pseq = 0;
    p_width = GW; p_height = GH; p_off_once = false;
    pfd = memfd_create("kms-zc-scale-host-producer", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (pfd < 0 || ftruncate(pfd, 3 * PSLOT) < 0) { perror("memfd"); exit(2); }
    p_scanout_fd = pfd;
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) { perror("eventfd"); exit(2); }
    ops = &p_plugin; priv = NULL; abi = 4; v2.get_cursor = p_get_cursor; v2.flags = p_plugin.flags;
    opt.idle_fps = 0; opt.fps = 30; opt.kms_copy = false; listeners = g_ptr_array_new();
    kms = kzs_sink();
    kms_negotiate_zero_copy();                     /* RETAIN2: zero-copy allowed */
    disp.sinks = g_ptr_array_new(); g_ptr_array_add(disp.sinks, &kms_sink_under_test);
    disp_initial();                                /* slot 0 fetched: the scaled mode set (64x48 in 96x64) */
}
static void fixture_finish(void)
{
    kzs_refuse(0, 0, 0, 0);
    kzs_done();
    disp_unmap(); g_ptr_array_free(disp.sinks, TRUE); g_ptr_array_free(listeners, TRUE);
    if (p_scanout_fd != pfd) close(p_scanout_fd);
    close(wake_fd); close(pfd); wake_fd = pfd = -1; kms = NULL;
}
static int fire_timers(int max) { int n = 0; while (n < max && kzs_fire_timers()) n++; return n; }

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
    produce();                                     /* slot 2 (pair 1,2): on again */
    if (disp.zc_wait) kzs_fire_idle();              /* finish the acknowledged off, allowing on to queue its own idle */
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

/* The old scaled import remains on screen if both commits for a smaller geometry fail. The producer
 * keeps using the same three memfd slots, so a third distinct fetch would let it write the old slot. */
static void sh_mode_change(void)
{
    fixture_init();
    kzs_fire_idle();
    p_width = GW - 8;
    kzs_refuse(0, EINVAL, EINVAL, EINVAL);
    produce();
    produce();                                     /* a frame waiting in the third slot */
    int fired = fire_timers(2);
    produce();                                     /* still parked, or a write to the old slot if it escaped */
    check(on_screen() == 0 && kzs_imports_live() > 0 && disp.cur.width == p_width &&
          disp.zc_wait && kzs_parked() && fired == 2 && fetches == 2 &&
          fetch_violations == 0 && write_violations == 0,
          "SH-05 remode refused: old slot 0 stays protected while the newer geometry waits "
          "(screen %d, fetches %d, retries %d, violations %d/%d)",
          on_screen(), fetches, fired, fetch_violations, write_violations);
    kzs_refuse(0, EINVAL, 0, EINVAL);
    fire_timers(1);
    kzs_events();
    check(on_screen() == -2 && kzs_imports_live() == 0 && !disp.zc_wait && !kzs_parked() &&
          fetches == 3 && disp.seq == pseq && !fetch_violations && !write_violations,
          "SH-05 remode retry: copied mode acknowledged and imports gone before the queued fetch "
          "(screen %d, fetches %d, violations %d/%d)",
          on_screen(), fetches, fetch_violations, write_violations);
    fixture_finish();
}

static void sh_mode_change_off(void)
{
    fixture_init();
    kzs_fire_idle();
    p_width = GW - 8;
    kzs_refuse(0, EINVAL, EINVAL, 0);
    produce();
    check(on_screen() == -1 && kzs_imports_live() == 0 && fetches == 2 && disp.zc_wait,
          "SH-06 remode: acknowledged CRTC off clears the old import before deferred fetch "
          "(screen %d, fetches %d, waiting %d)", on_screen(), fetches, disp.zc_wait);
    kzs_fire_idle();
    kzs_refuse(0, EINVAL, 0, 0);
    produce();
    kzs_events();
    check(on_screen() == -2 && !disp.zc_wait && !kzs_parked() && fetches == 3 &&
          disp.seq == pseq && !fetch_violations && !write_violations,
          "SH-06 remode: next frame restores copied mode after acknowledged off (screen %d, fetches %d)",
          on_screen(), fetches);
    fixture_finish();
}

/* An explicit off is different from the temporary CRTC-off exit from an enabled mode. */
static void sh_off_refused(void)
{
    fixture_init();
    kzs_fire_idle();
    kzs_refuse(0, 0, 0, EINVAL);                     /* copying would succeed, but the guest wants off */
    p_off_once = true;
    produce();
    kzs_fire_idle();
    int fired = fire_timers(2);
    check(on_screen() == 0 && !disp.cur.enabled && disp.zc_wait && kzs_parked() && fired == 2,
          "SH-07 guest off refused: only retry off, keeping the old import and gate (screen %d, retries %d)",
          on_screen(), fired);
    kzs_refuse(0, 0, 0, 0);
    fire_timers(1);
    check(on_screen() == -1 && kzs_imports_live() == 0 && !disp.cur.enabled && !disp.zc_wait && !kzs_parked(),
          "SH-07 guest off acknowledged: release imports and wait for an explicit on (screen %d)", on_screen());
    produce();
    kzs_events();
    check(kzs_scaled_at(5, 0, 85, 64) && on_screen() >= 0 && !fetch_violations && !write_violations,
          "SH-07 explicit on restores scaled zero-copy");
    fixture_finish();
}

/* The host sees a MODE when the descriptor fd changes. An alias of the same memfd keeps the
 * producer's three-slot oracle unchanged, and the same KMS geometry still chooses a page flip. */
static void sh_mode_classified_flip(void)
{
    fixture_init();
    kzs_fire_idle();
    p_scanout_fd = dup(pfd);
    if (p_scanout_fd < 0) { perror("dup memfd"); exit(2); }
    produce();
    produce();
    kzs_fire_idle();
    produce();
    check(kzs_flip_pending() && disp.zc_wait && on_screen() == 0 && fetches == 2 &&
          !fetch_violations && !write_violations,
          "SH-08 fd change still flips asynchronously: keep slot 0 protected until vblank "
          "(screen %d, fetches %d, violations %d/%d)", on_screen(), fetches, fetch_violations, write_violations);
    kzs_events();
    check(on_screen() == 2 && !disp.zc_wait && fetches == 3 && disp.seq == pseq &&
          !fetch_violations && !write_violations,
          "SH-08 vblank releases the queued fetch once (screen %d, fetches %d)", on_screen(), fetches);
    fixture_finish();
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    sh_exits(true);
    sh_exits(false);
    sh_stale_ready();
    sh_mode_change();
    sh_mode_change_off();
    sh_off_refused();
    sh_mode_classified_flip();
    printf("KMS-ZC-SCALE-HOST: %u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
