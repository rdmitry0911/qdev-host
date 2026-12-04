/* UD2-DISP reconnect-mode qualification, test only.
 *
 * Reference contract: AppleVirgl 26198c3:analysis/20261203-FIX-CANDIDATE-UD2-DISPLAY-ATTACH.md
 * sections 3 and 4 require the attached output to display a picture at the monitor's native mode;
 * the connector GETCONNECTOR UAPI (/usr/include/libdrm/drm_mode.h, drm_mode_get_connector)
 * supplies its current modes.  This fixture presents exactly one current connector mode,
 * marked preferred, and a smaller guest frame with no exact match.  Consequently that
 * mode is the only connector-supplied native mode and the frame must be centered in it.
 *
 * Production kms-bind.c and kms-sink.c are exercised through the existing kms-attach-test
 * libdrm/sysfs boundary double; no real DRM device, GPU, guest, or end-to-end result is
 * represented.  A status-only reconnect is modeled; stable-status EDID replacement and
 * follow ownership semantics are explicitly outside this fixture.
 */
#define main w7h_unrun_existing_suite_main
#include "kms-attach-test.c"
#undef main

static void reconnect_single_mode(void)
{
    char reply[512];
    kmsb_monitor_info monitor;
    reset(&P_AMDGPU_DGPU);
    D.conn[0].nmodes = 1;
    D.conn[0].modes[0] = mode(96, 64, 60, DRM_MODE_TYPE_PREFERRED, 0);
    kmsb_t *b = mkb();
    const int rc = attach(b, "copy no-follow", reply, sizeof(reply));
    CHECK(rc == 0 && F.sink && D.crtc_valid[1] && D.crtc_mode[1].hdisplay == 96 &&
          D.crtc_mode[1].vdisplay == 64 && frame_diff_on(CRTC1, 16, 8) == 0,
          "RECONNECT-MODE-01: initial sole preferred 96x64 mode centers the 64x48 frame (%s)", reply);
    if (rc != 0 || !F.sink) { kmsb_free(b); return; }
    const uint64_t before = F.last.generation;
    put("sys/class/drm/card7-DP-1/status", "disconnected\n");
    D.conn[0].connected = false;
    kmsb_poll(b);
    CHECK(kmsb_monitor(b, &monitor) && !monitor.connected && monitor.generation == before + 1,
          "RECONNECT-MODE-02: disconnect publishes its own generation");

    D.conn[0].nmodes = 1;
    D.conn[0].modes[0] = mode(128, 96, 60, DRM_MODE_TYPE_PREFERRED, 0);
    D.conn[0].connected = true;
    put("sys/class/drm/card7-DP-1/status", "connected\n");
    kmsb_poll(b);
    CHECK(kmsb_monitor(b, &monitor) && monitor.connected && monitor.generation == before + 2 &&
          monitor.nmodes == 1 && monitor.modes[0].preferred && monitor.modes[0].width == 128 &&
          monitor.modes[0].height == 96,
          "RECONNECT-MODE-03: reconnect snapshot has only the new preferred 128x96 mode");

    const int mark = ntrace;
    kms_scanout(F.sink, F.pix, F.w, F.h, F.stride, true, -1, 0);
    const bool new_mode = D.crtc_valid[1] && D.crtc_mode[1].hdisplay == 128 && D.crtc_mode[1].vdisplay == 96;
    CHECK(new_mode && tr_first("setcrtc 52", mark) >= 0,
          "RECONNECT-MODE-04: next scanout applies current connector mode (observed %ux%u)",
          D.crtc_mode[1].hdisplay, D.crtc_mode[1].vdisplay);
    CHECK(new_mode && frame_diff_on(CRTC1, 32, 24) == 0,
          "RECONNECT-MODE-05: frame is centered at +32,+24 on the new mode");
    kmsb_free(b);
}

int main(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    D.memfd = memfd_create("kms-reconnect-mode-contract", MFD_CLOEXEC);
    if (D.memfd < 0 || ftruncate(D.memfd, (off_t)SLOT * NSLOT) < 0) { perror("memfd"); return 2; }
    D.mem = mmap(NULL, (size_t)SLOT * NSLOT, PROT_READ | PROT_WRITE, MAP_SHARED, D.memfd, 0);
    if (D.mem == MAP_FAILED) { perror("mmap"); return 2; }
    const char *tmp = getenv("TMPDIR");
    snprintf(sysroot, sizeof(sysroot), "%s/kms-reconnect-mode-%d", tmp && *tmp ? tmp : "/tmp", getpid());
    reconnect_single_mode();
    rm_rf(sysroot);
    printf("RECONNECT_MODE_CONTRACT: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
