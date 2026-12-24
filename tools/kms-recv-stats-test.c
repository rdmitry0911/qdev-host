/* kms-recv-stats-test - L177 D1-RECV-STATS: the receiver sink's behaviour-neutral flip and cursor-ioctl counters
 * (kms-sink.h kms_recv_stats).
 *
 * The production kms-sink.c on the DRM doubles of tools/kms-cursor-test.c (included; its main unused).  The doubles'
 * master hook (KCT_MASTER_HOOK, called at the start of every cursor, move and flip ioctl) is used here only to give an
 * ioctl a known duration (a sleep of the configured ms before the double's own model runs, which then succeeds as in
 * kms-cursor-test).  Flip events are delivered by the test (settle / deliver_one) after a known wait.  No DRM device,
 * GPU, guest or display process: boundary doubles, not panel or E2E evidence.
 *
 * Contract (the counters' definition, kms-sink.h; not derived from the implementation):
 *   - flips: one per page-flip event of a requested flip (copied or zero-copy), request -> event dispatch time; the
 *     swallowed event of a flip a transition abandoned is none;
 *   - cursor_ioctls[1]: cursor ioctls (SetCursor2, MoveCursor, the clears) issued while a page flip of the sink was
 *     pending, [0] with none pending; cursor_ms: each ioctl's duration;
 *   - reset starts a new window (all zero);
 *   - behaviour-neutral: the ioctl sequence the doubles see is the one kms-cursor-test's oracle expects (H-01/H-02:
 *     SetCursor2 then MoveCursor to the placement) whether or not the counters are read.
 *
 *   RS-01 a new sink after its first settled copied frame: one flip counted, no cursor ioctl; reset -> all zero
 *   RS-02 a copied frame flipped, its event delivered 30 ms later: one flip, request -> event >= 30 ms (< 2 s)
 *   RS-03 define + show with no flip pending: SetCursor2 + MoveCursor counted idle (2), none flip-pending; the plane
 *         bound and placed as H-01 wants
 *   RS-04 a move while a copied flip is pending, the MoveCursor taking 20 ms: one flip-pending ioctl, avg and max
 *         >= 20 ms; idle unchanged; the move lands (H-02)
 *   RS-05 a flip abandoned by a remode (a new scanout size with its own connector mode, as N-12): its swallowed event is no flip; the new mode's own flips are
 *         (flips = events delivered - 1)
 *   RS-06 kms_recv_stats(NULL) and a NULL out are safe
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
static int rs_hook(int fd, const char *op);
#define KCT_MASTER_HOOK(fd, op) rs_hook(fd, op)
#define main kms_cursor_test_main_unused
#include "kms-cursor-test.c"
#undef main

static const char *rs_slow_op;   /* the op given a duration, NULL none */
static unsigned rs_slow_ms;
static int rs_hook(int fd, const char *op)
{
    (void)fd;
    if (rs_slow_op && !strcmp(op, rs_slow_op)) usleep(rs_slow_ms * 1000u);
    return 0;
}
static void slow(const char *op, unsigned ms) { rs_slow_op = op; rs_slow_ms = ms; }

int main(void)
{
    kms_recv_stats_t r;

    /* RS-01 */
    kms_t *k = mk(0, 64);
    kms_recv_stats(k, &r, true);
    CHECK(r.flips == 1 && r.cursor_ioctls[0] == 0 && r.cursor_ioctls[1] == 0,
          "RS-01 the first settled copied frame: 1 flip (%llu), no cursor ioctl (%llu/%llu)",
          (unsigned long long)r.flips, (unsigned long long)r.cursor_ioctls[0], (unsigned long long)r.cursor_ioctls[1]);
    kms_recv_stats(k, &r, false);
    CHECK(r.flips == 0 && r.flip_ms_sum == 0 && r.flip_ms_max == 0 && r.cursor_ioctls[0] == 0 && r.cursor_ioctls[1] == 0,
          "RS-01 after a reset: all zero (flips %llu)", (unsigned long long)r.flips);

    /* RS-02 */
    fill_src(0x111111);
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    const bool pend2 = k->flip_pending && T.nq == 1;
    usleep(30000);
    settle(k);
    kms_recv_stats(k, &r, true);
    CHECK(pend2 && r.flips == 1 && r.flip_ms_max >= 30.0 && r.flip_ms_max < 2000.0 && r.flip_ms_sum == r.flip_ms_max,
          "RS-02 a copied flip, its event 30 ms later: 1 flip (%llu, pending %d), request -> event %.2f ms",
          (unsigned long long)r.flips, pend2, r.flip_ms_max);

    /* RS-03 */
    make_A();
    const int n2 = T.n_setcursor2;
    kms_cursor(k, A, 16, 16, 3, 4, true, true, 20, 10);
    kms_recv_stats(k, &r, true);
    CHECK(!k->flip_pending && T.n_setcursor2 == n2 + 1 && T.bound && T.mx == ox() + 20 && T.my == oy() + 10 &&
          r.cursor_ioctls[0] == 2 && r.cursor_ioctls[1] == 0 && r.flips == 0,
          "RS-03 define + show, no flip pending: SetCursor2 + MoveCursor counted idle (%llu), flip-pending %llu; placed "
          "%d,%d (want %d,%d)", (unsigned long long)r.cursor_ioctls[0], (unsigned long long)r.cursor_ioctls[1], T.mx, T.my,
          ox() + 20, oy() + 10);

    /* RS-04 */
    fill_src(0x222222);
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    const bool pend4 = k->flip_pending;
    slow("move", 20);
    kms_cursor(k, NULL, 0, 0, 0, 0, false, true, 30, 12);
    slow(NULL, 0);
    kms_recv_stats(k, &r, true);
    CHECK(pend4 && r.cursor_ioctls[1] == 1 && r.cursor_ioctls[0] == 0 && r.cursor_ms_max[1] >= 20.0 &&
          r.cursor_ms_sum[1] >= 20.0 && r.cursor_ms_max[1] < 2000.0 && T.mx == ox() + 30 && T.my == oy() + 12,
          "RS-04 a 20 ms MoveCursor with a flip pending: flip-pending %llu (avg %.2f, max %.2f ms), idle %llu; the move "
          "landed at %d,%d", (unsigned long long)r.cursor_ioctls[1], r.cursor_ms_sum[1], r.cursor_ms_max[1],
          (unsigned long long)r.cursor_ioctls[0], T.mx, T.my);
    settle(k);
    kms_recv_stats(k, &r, true);
    CHECK(r.flips == 1, "RS-04 that flip's event: 1 flip (%llu)", (unsigned long long)r.flips);

    /* RS-05 */
    exact_modes(k); k->allow_zc = false;  /* the connector also has 48x32: a 48x32 scanout is a new CRTC mode */
    fill_src(0x333333);
    kms_update(k, (const uint8_t *)src, SW * 4, 0, 0, (int)SW, (int)SH);
    const bool pend5 = k->flip_pending && T.nq == 1;
    scan(k, 48, 32, true, -1, 0);         /* the remode (SETCRTC): the pending flip is abandoned (N-12) */
    unsigned events = 0;
    while (events < 32 && deliver_one(k)) events++;
    kms_recv_stats(k, &r, true);
    CHECK(pend5 && events >= 1 && r.flips == events - 1,
          "RS-05 a flip abandoned by a remode: %u event(s) delivered, its swallowed one no flip (flips %llu, pending %d)",
          events, (unsigned long long)r.flips, pend5);
    done(k);

    /* RS-06 */
    memset(&r, 0xff, sizeof(r));
    kms_recv_stats(NULL, &r, true);
    kms_recv_stats(NULL, NULL, true);
    CHECK(r.flips == 0 && r.cursor_ioctls[0] == 0 && r.cursor_ioctls[1] == 0, "RS-06 NULL sink: zeroed out, no crash");

    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
