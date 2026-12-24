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

int main(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    test_current_preferred();
    test_refused_modeset();
    printf("PREFERRED_FALLBACK: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
