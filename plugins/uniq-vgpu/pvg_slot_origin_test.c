/* CPU-only control for the U6a qdp-to-QMetal origin boundary.
 *
 * The expected omitted-origin pair comes from qmetal_unified.h's display
 * settings contract.  Run the production slot attach, replacement, and
 * new-session replay routines with a QMetal boundary double that captures the
 * descriptor actually passed to display_attach.  UA-15 separately tests
 * QMetal's real attach and publication of both origin fields to the guest page.
 * This double does not claim a real Session, GPU, guest, or end-to-end run.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "uniq-vgpu.c"

static unsigned char session_token, work_token;
static bool attached[16];
static qmu_display_descriptor observed[16];
static unsigned calls[16];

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
    printf("SUMMARY plugin slot origin: %u failure(s)\n", failures);
    free(s);
    return failures ? 1 : 0;
}
