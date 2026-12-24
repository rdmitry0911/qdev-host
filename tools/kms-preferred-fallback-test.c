/* KMS-PREFERRED-FALLBACK: main-based native contract, no real DRM/GPU/guest.
 *
 * Owner UD2-DISP contract, AppleVirgl 26198c3 analysis/20261203-FIX-CANDIDATE-UD2-DISPLAY-ATTACH.md
 * sections 3-4: absent an exact guest-size connector mode, show the frame centered
 * in the monitor's native mode. The controlled connector offers a single mode
 * marked DRM_MODE_TYPE_PREFERRED, so the current preferred native mode is
 * unambiguous. drm_mode_get_connector describes the current connector modes.
 * The existing kms-cursor-test model supplies independent connector/CRTC/pixel
 * doubles while compiling the real production kms-sink.c. It does not model
 * W7H's binder, monitor notification, or automatic reconnect behavior.
 *
 * L177 KMS-NOPROBE-01 (FIX_CANDIDATE D1-RECV-FORCED-PROBE-PER-FRAME, /srv/project/_l177, 2026-12-24): the frame path
 * picks its mode from the connector's current state and never forces a connector probe.  Oracle (not kms-sink.c):
 * the reference presents a frame without touching the display configuration (QEMU apple-gfx.m / host-lc PGDisplay
 * change modes only on a guest mode set or a host display change; L152 section 2); mode lists are refreshed by the
 * hotplug owner (disp-follow probe, kms_open_lessee, kms_probe at open).  Linux drm_connector.c drm_mode_getconnector:
 * count_modes 0 from the current master runs fill_modes (the forced probe, libdrm drmModeGetConnector); libdrm
 * drmModeGetConnectorCurrent reads connector->status and connector->modes without it.  The doubles count both forms
 * (kms-cursor-test.c kct_connector_state); a case that changes t_modes plays the hotplug owner's probe.
 *   NP-01 copied scanouts, the same geometry repeated, then a change: no forced probe; each scanout reads the current
 *         state; the centred preferred mode, then the exact mode, with the guest frame on screen
 *   NP-02 zero-copy: the first slot's mode set, slot flips of the same geometry, then a geometry change: the same
 *   NP-03 the kernel's list changed (another monitor, as the hotplug owner's probe left it): the next scanout takes its
 *         exact mode, a size it lacks its preferred mode centred; no forced probe
 *   (0 modes / no connector: PREF-08 - the acknowledged mode is kept, as before; disconnected: PREF-05)
 */
#define _GNU_SOURCE
static int connector_disconnected;
static unsigned connector_wrapped;
#define W7H_TEST_CONNECTOR_STATUS (++connector_wrapped, \
    connector_disconnected ? DRM_MODE_DISCONNECTED : DRM_MODE_CONNECTED)
#define main unrun_kms_cursor_main
#include "kms-cursor-test.c"
#undef main

static void set_guest(kms_t *k, uint32_t w, uint32_t h)
{
    SW = w; SH = h; fill_src(0);
    kms_scanout(k, (const uint8_t *)src, SW, SH, SW * 4, true, -1, 0);
    settle(k);
}

static void test_current_preferred(void)
{
    kms_t *k = mk(0, 64);
    t_modes[0] = mode_of(96, 64, true);
    t_modes[1] = mode_of(48, 32, false);
    t_nmodes = 2;
    set_guest(k, 48, 32);
    CHECK(kmw() == 48 && kmh() == 32 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "PREF-01 an exact nonpreferred mode remains selected and shows the frame");

    set_guest(k, 64, 48);
    CHECK(kmw() == 96 && kmh() == 64 && k->ox == 16 && k->oy == 8,
          "PREF-02 unmatched guest geometry selects the advertised preferred mode and placement");
    CHECK(kmw() == 96 && kmh() == 64 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "PREF-03 the scanned pixels are the centered complete guest frame");

    t_modes[0] = mode_of(128, 96, true);
    const unsigned before_wrap = connector_wrapped;
    const int before_w = kmw(), before_h = kmh();
    connector_disconnected = true;
    set_guest(k, 64, 48);
    CHECK(connector_wrapped > before_wrap, "PREF-04 test observes the actual connector query");
    CHECK(kmw() == before_w && kmh() == before_h,
          "PREF-05 a disconnected connector does not select its stale preferred mode");
    connector_disconnected = false;
    set_guest(k, 64, 48);
    CHECK(kmw() == 128 && kmh() == 96 && k->ox == 32 && k->oy == 24,
          "PREF-06 the next explicit scanout uses the connected connector preferred mode");
    CHECK(kmw() == 128 && kmh() == 96 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "PREF-07 the refreshed mode shows the centered guest frame");

    const int old_w = kmw(), old_h = kmh();
    t_nmodes = 0; /* existing test double returns no connector */
    set_guest(k, 48, 32);
    CHECK(kmw() == old_w && kmh() == old_h,
          "PREF-08 unavailable connector observation retains the acknowledged mode");
    done(k);
}

static void test_refused_modeset(void)
{
    kms_t *k = mk(0, 64);
    t_modes[0] = mode_of(96, 64, true);
    t_modes[1] = mode_of(48, 32, false);
    t_nmodes = 2;
    set_guest(k, 48, 32);
    CHECK(kmw() == 48 && kmh() == 32, "PREF-09 refusal fixture starts in the exact mode");
    T.crtc_errno = EIO;
    set_guest(k, 64, 48);
    CHECK(k->mode.hdisplay == 48 && k->mode.vdisplay == 32 && !k->mode_set &&
          T.ack_w == 48 && T.ack_h == 32 && T.early_commit == 0,
          "PREF-10 a refused preferred modeset never claims unacknowledged geometry");
    T.crtc_errno = 0;
    set_guest(k, 64, 48);
    CHECK(kmw() == 96 && kmh() == 64 && k->ox == 16 && k->oy == 8 &&
          frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "PREF-11 a later successful scanout retries the preferred mode and frame");
    done(k);
}

/* ------------------------------------------------------------------ L177 KMS-NOPROBE-01 */
static void test_noprobe_copied(void)
{
    kms_t *k = mk(0, 64);
    t_modes[0] = mode_of(96, 64, true);
    t_modes[1] = mode_of(48, 32, false);
    t_nmodes = 2;
    const int f0 = T.n_conn_forced, c0 = T.n_conn_current;
    bool centred = true, exact = true;
    for (int i = 0; i < 3; i++) {                 /* the same geometry, repeated */
        set_guest(k, 64, 48);
        centred &= kmw() == 96 && kmh() == 64 && k->ox == 16 && k->oy == 8 && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    }
    for (int i = 0; i < 3; i++) {                 /* a geometry change, then repeated */
        set_guest(k, 48, 32);
        exact &= kmw() == 48 && kmh() == 32 && frame_diff(k, NULL, 0, 0, 0, 0) == 0;
    }
    CHECK(T.n_conn_forced == f0, "NP-01 copied: 6 scanouts (3 x 64x48, a change to 48x32, 2 x 48x32) force no connector "
          "probe (%d forced)", T.n_conn_forced - f0);
    CHECK(T.n_conn_current - c0 >= 6, "NP-01 copied: each scanout reads the connector's current state (%d reads)",
          T.n_conn_current - c0);
    CHECK(centred && exact, "NP-01 copied: 64x48 centred +16+8 in the preferred 96x64 (%d), then 48x32 exact (%d), the "
          "guest frame on screen", centred, exact);
    done(k);
}

static void test_noprobe_zero_copy(void)
{
    kms_t *k = mk(0, 64);
    exact_modes(k);                               /* 96x64 preferred and 48x32; zero-copy allowed */
    const int f0 = T.n_conn_forced, c0 = T.n_conn_current;
    scan(k, 48, 32, true, zmem, 0);               /* the first slot: the mode set */
    settle(k);
    const bool set = kms_zero_copy(k) && T.scan_fb >= 2000 && T.ack_w == 48 && T.ack_h == 32;
    const int flips0 = T.n_flip;
    bool flips = true;
    for (int i = 1; i <= 5; i++) {                /* slots of the same geometry: page flips */
        scan(k, 48, 32, true, zmem, (uint32_t)(i % 3) * 65536);
        settle(k);
        flips &= kms_zero_copy(k) && T.scan_fb >= 2000;
    }
    flips &= T.n_flip - flips0 == 5 && T.ack_w == 48 && T.ack_h == 32;
    static uint32_t full[96 * 64];                /* (the zero-copy path does not read pix) */
    kms_scanout(k, (const uint8_t *)full, 96, 64, 96 * 4, true, zmem, 0);   /* a geometry change: 96x64 exact */
    settle(k);
    const bool changed = kms_zero_copy(k) && T.scan_fb >= 2000 && T.ack_w == 96 && T.ack_h == 64 &&
                         k->mode.hdisplay == 96 && k->mode.vdisplay == 64;
    CHECK(T.n_conn_forced == f0, "NP-02 zero-copy: the mode set, 5 slot flips and a geometry change force no connector "
          "probe (%d forced)", T.n_conn_forced - f0);
    CHECK(T.n_conn_current - c0 >= 7, "NP-02 zero-copy: each scanout reads the connector's current state (%d reads)",
          T.n_conn_current - c0);
    CHECK(set && flips && changed, "NP-02 zero-copy: 48x32 exact set (%d), 5 slot flips in it (%d), then 96x64 exact (%d)",
          set, flips, changed);
    done(k);
}

static void test_noprobe_list_change(void)
{
    kms_t *k = mk(0, 64);
    t_modes[0] = mode_of(96, 64, true);
    t_modes[1] = mode_of(48, 32, false);
    t_nmodes = 2;
    set_guest(k, 64, 48);
    const bool before = kmw() == 96 && kmh() == 64 && k->ox == 16 && k->oy == 8;
    const int f0 = T.n_conn_forced;
    /* another monitor: the hotplug owner's probe left 128x96 (preferred) and 64x48 in the kernel's list */
    t_modes[0] = mode_of(128, 96, true);
    t_modes[1] = mode_of(64, 48, false);
    set_guest(k, 64, 48);
    CHECK(before && kmw() == 64 && kmh() == 48 && k->ox == 0 && k->oy == 0 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "NP-03 the kernel's list changed: the next 64x48 scanout takes the new exact mode (%dx%d +%d+%d), frame on screen",
          kmw(), kmh(), k->ox, k->oy);
    set_guest(k, 48, 32);
    CHECK(kmw() == 128 && kmh() == 96 && k->ox == 40 && k->oy == 32 && frame_diff(k, NULL, 0, 0, 0, 0) == 0,
          "NP-03 a size the new list lacks (48x32): its preferred 128x96, centred +40+32 (%dx%d +%d+%d)", kmw(), kmh(),
          k->ox, k->oy);
    CHECK(T.n_conn_forced == f0, "NP-03 the list change reached the frame path without a forced probe (%d forced)",
          T.n_conn_forced - f0);
    done(k);
}

int main(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    test_current_preferred();
    test_refused_modeset();
    test_noprobe_copied();
    test_noprobe_zero_copy();
    test_noprobe_list_change();
    printf("PREFERRED_FALLBACK: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
