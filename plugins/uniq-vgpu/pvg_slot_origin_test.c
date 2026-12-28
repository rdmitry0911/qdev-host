/* CPU-only control for the U6a qdp-to-QMetal origin boundary.
 *
 * The expected omitted-origin pair comes from qmetal_unified.h's display
 * settings contract.  Run the production slot attach, replacement, and
 * new-session replay routines with a QMetal boundary double that captures the
 * descriptor actually passed to display_attach.  UA-15 separately tests
 * QMetal's real attach and publication of both origin fields to the guest page.
 * This double does not claim a real Session, GPU, guest, or end-to-end run.
 *
 * SLOT-TIMING-01 (apple-virgl L177 D-SLOT-CURSOR-SPACE part 1): under the VZ single-timing shape (display-ppi, which
 * already gives port 0 one timing, D-ARM64-DISPLAY-SINGLE-TIMING) a slot is one timing too, as VZ configures every
 * display (VZMacGraphicsDisplayConfiguration: one width x height at one ppi): the attach list's first mode (qdev-disp
 * puts the connector's preferred mode first, panel-modes.h panel_list_modes; kms-sink scales a non-exact scanout into
 * the same preferred mode) with the attach's size, serial and name, in the attach and in a new Session's replay.
 * Without display-ppi (the reference-QEMU shape) the whole list is installed, as before.  Reason: the stock arm64
 * guest's cursor word is in the selected timing's pixels and the guest never reports which timing it selected
 * (apple-virgl analysis/20261223-L177-HDMI-SCALED-CURSOR-FIX-CANDIDATE.md section 1).
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "uniq-vgpu.c"

static unsigned char session_token, work_token;
static bool attached[16];
static qmu_display_descriptor observed[16];
static unsigned calls[16];
static uint32_t observed_n[16];
static qmu_display_mode observed_first[16];

static qmu_session_work *test_acquire(qmu_session *s)
{
    (void)s;
    return (qmu_session_work *)&work_token;
}
static qmu_session_work *test_current(qmu_session *s) { return test_acquire(s); }
static qmu_session_work *test_retain(qmu_session_work *w) { return w; }
static void test_release(qmu_session_work *w) { (void)w; }
static void test_invoke(qmu_session_work *w, void (*fn)(void *), void *ctx)
{
    (void)w;
    fn(ctx);
}
static qmu_status test_get(qmu_session *s, uint32_t port, bool *out)
{
    (void)s;
    if (port >= 16) return QMU_INVALID_ARGUMENT;
    *out = attached[port];
    return QMU_OK;
}
static qmu_status test_detach(qmu_session *s, uint32_t port)
{
    (void)s;
    if (port >= 16 || !attached[port]) return QMU_ERROR;
    attached[port] = false;
    return QMU_OK;
}
static qmu_status test_attach(qmu_session *s, uint32_t port, const qmu_display_mode *modes,
                              uint32_t nmodes, const qmu_display_descriptor *desc)
{
    (void)s;
    if (port >= 16 || attached[port] || !modes || !nmodes || !desc) return QMU_ERROR;
    observed[port] = *desc;
    observed_n[port] = nmodes;
    observed_first[port] = modes[0];
    calls[port]++;
    attached[port] = true;
    return QMU_OK;
}

static unsigned failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

int main(void)
{
    struct pvg_qmu_vt vt = {
        .session_acquire_host_work = test_acquire,
        .session_current_host_work = test_current,
        .session_retain_host_work = test_retain,
        .session_release_host_work = test_release,
        .session_invoke_host_work = test_invoke,
        .display_get_attached = test_get,
        .display_detach = test_detach,
        .display_attach = test_attach,
    };
    PvgState *s = calloc(1, sizeof(*s));
    if (!s) return 2;
    s->qmu_dev = (qmu_session *)&session_token;
    s->display_ports = 3;
    pvg_qvt = &vt;
    qdp_display_mode mode = { 1920, 1080, 60.0 };
    qdp_display_attach a = { .size = sizeof(a), .nmodes = 1, .modes = &mode,
                             .width_mm = 600, .height_mm = 340, .has_serial = true,
                             .serial = 7, .name = "BOUNDARY" };

    /* Port zero is an independent primary display; port one's previous
     * values are distinguishable from the expected omitted-origin pair. */
    attached[0] = true;
    observed[0].settings.origin_x = 321;
    observed[0].settings.origin_y = 654;
    observed[1].settings.origin_x = 1920;
    observed[1].settings.origin_y = 0;
    int r = pvg_display_attach(s, 1, &a);
    printf("OBSERVED initial %u,%u\n", observed[1].settings.origin_x, observed[1].settings.origin_y);
    check(r == 0 && calls[1] == 1 && observed[1].settings.origin_x == 0xffff &&
          observed[1].settings.origin_y == 0xffff, "initial attach passes both omitted-origin fields");
    check(observed[1].settings.serial_num == 7 && observed[1].settings.size_mm_width == 600 &&
          observed[1].settings.size_mm_height == 340 && !strcmp(observed[1].name, "BOUNDARY"),
          "initial attach preserves serial, size and name");

    observed[1].settings.origin_x = 1920;
    observed[1].settings.origin_y = 0;
    r = pvg_display_attach(s, 1, &a);
    printf("OBSERVED replacement %u,%u\n", observed[1].settings.origin_x, observed[1].settings.origin_y);
    check(r == 0 && calls[1] == 2 && observed[1].settings.origin_x == 0xffff &&
          observed[1].settings.origin_y == 0xffff, "replacement passes both omitted-origin fields");

    /* A successor Session starts with its ports attached.  Replay must empty
     * them and send the saved descriptor again, even from a distinct prior. */
    attached[1] = attached[2] = true;
    observed[1].settings.origin_x = 1920;
    observed[1].settings.origin_y = 0;
    r = pvg_slots_apply(s, "origin-control successor");
    printf("OBSERVED replay %u,%u\n", observed[1].settings.origin_x, observed[1].settings.origin_y);
    check(r == 0 && calls[1] == 3 && observed[1].settings.origin_x == 0xffff &&
          observed[1].settings.origin_y == 0xffff, "replay passes both saved omitted-origin fields");
    check(!attached[2], "successor's empty second slot is detached");
    check(attached[0] && calls[0] == 0 && observed[0].settings.origin_x == 321 && observed[0].settings.origin_y == 654,
          "primary display is unaffected");

    /* SLOT-TIMING-01: a TV's EDID list, preferred first */
    qdp_display_mode tv[3] = { { 3840, 2160, 60.0 }, { 1920, 1080, 60.0 }, { 3840, 2160, 30.0 } };
    qdp_display_attach t = { .size = sizeof(t), .nmodes = 3, .modes = tv, .width_mm = 1210, .height_mm = 680,
                             .has_serial = true, .serial = 9, .name = "TV" };
    unsigned c2 = calls[2];
    r = pvg_display_attach(s, 2, &t);
    check(r == 0 && calls[2] == c2 + 1 && observed_n[2] == 3 && s->slots[2].nmodes == 3,
          "SLOT-TIMING-01a without display-ppi a slot installs the whole attach list (3 modes)");
    s->display_ppi = 212;
    r = pvg_display_attach(s, 2, &t);
    printf("OBSERVED single timing n=%u first %ux%u@%.1f installed n=%u\n", observed_n[2], observed_first[2].width,
           observed_first[2].height, observed_first[2].refresh_hz, s->slots[2].nmodes);
    check(r == 0 && calls[2] == c2 + 2 && observed_n[2] == 1 && observed_first[2].width == 3840 &&
          observed_first[2].height == 2160 && observed_first[2].refresh_hz == 60.0 && s->slots[2].nmodes == 1,
          "SLOT-TIMING-01b with display-ppi a slot installs one timing: the attach list's first (preferred) mode");
    check(observed[2].settings.serial_num == 9 && observed[2].settings.size_mm_width == 1210 &&
          observed[2].settings.size_mm_height == 680 && !strcmp(observed[2].name, "TV"),
          "SLOT-TIMING-01c the single timing keeps the attach's size, serial and name");
    attached[1] = attached[2] = true;
    r = pvg_slots_apply(s, "single-timing successor");
    check(r == 0 && calls[2] == c2 + 3 && observed_n[2] == 1 && observed_first[2].width == 3840,
          "SLOT-TIMING-01d a new Session's replay attaches the slot with the one timing again");

    printf("SUMMARY plugin slot origin: %u failure(s)\n", failures);
    free(s);
    return failures ? 1 : 0;
}
