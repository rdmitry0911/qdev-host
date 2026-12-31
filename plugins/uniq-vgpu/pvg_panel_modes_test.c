/* L130 PANEL-MODES-01: the primary display's list from the attached panel (qdp v5 display_attach on port 0).
 *
 * Production uniq-vgpu.c (pvg_display_attach, pvg_ui_info, pvg_reinstall_ui_info_mode_list, pvg_parse_args) before a
 * capturing QMetal boundary double of qmu_display_set_mode_list and the host-work calls.  No Session, GPU, guest or
 * panel: a boundary double, not E2E evidence.
 *
 * Contract sources (the oracle; not derived from uniq-vgpu.c):
 *   - reference QEMU apple-gfx.m (reference/New rerference logs and driver/apple-gfx.m:2785-2833): a display's mode
 *     list is the configured one ("display-modes" property, else the defaults), set once as PGDisplay.modeList; the
 *     device has no ui_info handler, so a UI window never changes it.  A panel attached through --kms is that
 *     configured display here (its EDID/connector list), so a UI size request is not followed while it is in force;
 *   - -[_PGDisplay setNub:] (26.2 PVG 434CC774, 7ffb1405b4ef): the client keeps its modeList and hands it to every
 *     Nub, so a re-created Session (reload) gets the client's list (D-RELOAD-MODELIST);
 *   - qmetal_unified.h qmu_display_set_mode_list: port 0's list, first = preferred, settings with it;
 *   - qdp.h v5 display_attach(0): the host's description of the primary display's monitor; display_detach(0) stays
 *     refused (-ENOENT: the primary display is not a slot);
 *   - the plugin arguments' documented defaults: display-modes=follow, panel-modes=on, no display-ppi.
 *
 *   PM-10 attach(0) with a panel of 9 modes installs the 5-size list on port 0 once, with the panel's mm
 *   PM-11 a viewer's ui_info while the panel list is in force: -ENOTSUP, nothing installed
 *   PM-12 attach(0) again (the host's display-reconnect): the list is installed again
 *   PM-13 a re-created Session (reload) gets the panel list
 *   PM-14 a ui_info accepted before the panel came is superseded: the panel list, and on reload the panel list
 *   PM-15 display-modes=fixed, display-ppi, panel-modes=off: attach(0) -ENOTSUP, nothing installed; ui_info follows
 *         as before where it did; panel-modes=maybe is refused at parsing
 *   PM-16 QMetal refuses the list: -EIO, no panel list in force (ui_info still followed)
 *   PM-17 port 0 is not a slot: detach(0) -ENOENT; an unusable panel list -EINVAL
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "uniq-vgpu.c"
#include <math.h>

static unsigned char session_token, work_token;
static struct {
    unsigned calls;
    uint32_t port, count;
    qmu_display_mode modes[QMU_DISPLAY_MODE_LIST_MAX];
    qmu_display_settings settings;
    bool have_settings;
    qmu_status ret;
} ML;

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
static qmu_status test_set_mode_list(qmu_session *s, uint32_t port, const qmu_display_mode *modes, uint32_t count,
                                     const qmu_display_settings *settings)
{
    (void)s;
    if (ML.ret != QMU_OK) return ML.ret;
    ML.calls++;
    ML.port = port;
    ML.count = count;
    if (count <= QMU_DISPLAY_MODE_LIST_MAX) memcpy(ML.modes, modes, sizeof(*modes) * count);
    ML.have_settings = settings != NULL;
    if (settings) ML.settings = *settings;
    return QMU_OK;
}

static unsigned failures, checks;
static void check(bool ok, const char *what)
{
    checks++;
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failures++;
}

static struct pvg_qmu_vt vt = {
    .session_acquire_host_work = test_acquire,
    .session_current_host_work = test_current,
    .session_retain_host_work = test_retain,
    .session_release_host_work = test_release,
    .session_invoke_host_work = test_invoke,
    .display_set_mode_list = test_set_mode_list,
};

/* a device as setup leaves it: the defaults, then the arguments */
static PvgState *dev(const char *args)
{
    PvgState *s = calloc(1, sizeof(*s));
    s->display_width = 1920;
    s->display_height = 1080;
    s->vram_size_mb = UNIQ_VGPU_ML_DEFAULT_VRAM_MB;
    s->display_modes_follow = true;
    s->panel_modes = true;
    if (args && pvg_parse_args(s, args) != 0) {
        free(s);
        return NULL;
    }
    s->qmu_dev = (qmu_session *)&session_token;
    s->display_ports = s->display_ports ? s->display_ports : 1;
    return s;
}

static const qdp_display_mode panel_m[] = {
    { 3840, 2160, 30.0 },  { 3840, 2160, 60.0 }, { 2560, 1440, 59.951 }, { 8192, 4320, 30.0 },
    { 1920, 1080, 60.0 },  { 1920, 1080, 59.94 }, { 1920, 1080, 50.0 }, { 1280, 720, 60.0 }, { 720, 480, 59.94 },
};
static const qdp_display_attach panel = { .size = sizeof(qdp_display_attach), .nmodes = 9, .modes = panel_m,
                                           .width_mm = 600, .height_mm = 340, .has_serial = true,
                                           .serial = 16909060, .name = "DP2 PANEL" };

static bool is_panel_list(void)
{
    static const uint32_t want[][2] = { { 3840, 2160 }, { 2560, 1440 }, { 1920, 1080 }, { 1280, 720 }, { 720, 480 } };
    if (ML.port != 0 || ML.count != 5 || !ML.have_settings) return false;
    for (uint32_t i = 0; i < 5; i++)
        if (ML.modes[i].width != want[i][0] || ML.modes[i].height != want[i][1] || ML.modes[i].refresh_hz != 60.0)
            return false;
    return ML.settings.size_mm_width == 600.0f && ML.settings.size_mm_height == 340.0f && ML.settings.serial_num == 1;
}

int main(void)
{
    char what[512];
    setvbuf(stdout, NULL, _IOLBF, 0);
    pvg_qvt = &vt;
    const qdp_ui_info viewer = { .size = sizeof(qdp_ui_info), .width = 828, .height = 386 };

    /* PM-10 */
    PvgState *s = dev(NULL);
    memset(&ML, 0, sizeof(ML));
    int r = pvg_display_attach(s, 0, &panel);
    snprintf(what, sizeof(what), "PM-10 attach(0) with the panel's 9 modes: %d; set_mode_list x%u, port %u, %u mode(s), "
             "first %ux%u@%g, %.0fx%.0f mm", r, ML.calls, ML.port, ML.count, ML.modes[0].width, ML.modes[0].height,
             ML.modes[0].refresh_hz, (double)ML.settings.size_mm_width, (double)ML.settings.size_mm_height);
    check(r == 0 && ML.calls == 1 && is_panel_list(), what);

    /* PM-11 */
    unsigned c0 = ML.calls;
    r = pvg_ui_info(s, &viewer);
    snprintf(what, sizeof(what), "PM-11 a viewer's ui_info 828x386 under the panel list: %d (want -ENOTSUP), "
             "set_mode_list calls +%u", r, ML.calls - c0);
    check(r == -ENOTSUP && ML.calls == c0 && is_panel_list(), what);

    /* PM-12 */
    r = pvg_display_attach(s, 0, &panel);
    snprintf(what, sizeof(what), "PM-12 attach(0) again (display-reconnect): %d, set_mode_list calls +%u", r,
             ML.calls - c0);
    check(r == 0 && ML.calls == c0 + 1 && is_panel_list(), what);

    /* PM-13 */
    memset(&ML, 0, sizeof(ML));
    r = pvg_reinstall_ui_info_mode_list(s, "pm-13 successor");
    snprintf(what, sizeof(what), "PM-13 a re-created Session gets the panel list: %d, x%u, %u mode(s)", r, ML.calls,
             ML.count);
    check(r == 0 && ML.calls == 1 && is_panel_list(), what);
    free(s);

    /* PM-14 */
    s = dev(NULL);
    memset(&ML, 0, sizeof(ML));
    const qdp_ui_info early = { .size = sizeof(qdp_ui_info), .width = 1600, .height = 900 };
    int r0 = pvg_ui_info(s, &early);
    bool early_ok = r0 == 0 && ML.calls == 1 && ML.count == 1 && ML.modes[0].width == 1600;
    r = pvg_display_attach(s, 0, &panel);
    bool attached = r == 0 && ML.calls == 2 && is_panel_list();
    memset(&ML, 0, sizeof(ML));
    int rr = pvg_reinstall_ui_info_mode_list(s, "pm-14 successor");
    snprintf(what, sizeof(what), "PM-14 ui_info 1600x900 first (%d), then the panel (%d): the panel list; a reload "
             "re-installs the panel list (%d, %u mode(s), first %ux%u)", r0, r, rr, ML.count, ML.modes[0].width,
             ML.modes[0].height);
    check(early_ok && attached && rr == 0 && ML.calls == 1 && is_panel_list(), what);
    free(s);

    /* PM-15 */
    static const struct { const char *args; bool follows; } off[] = {
        { "display-modes=fixed", false }, { "panel-modes=off", true }, { "display-ppi=72,panel-modes=off", true },
    };
    for (size_t i = 0; i < sizeof(off) / sizeof(off[0]); i++) {
        s = dev(off[i].args);
        memset(&ML, 0, sizeof(ML));
        r = s ? pvg_display_attach(s, 0, &panel) : -999;
        unsigned calls = ML.calls;
        int ru = s ? pvg_ui_info(s, &viewer) : -999;
        snprintf(what, sizeof(what), "PM-15 %s: attach(0) %d (want -ENOTSUP), no list (%u calls); ui_info %d (%s)",
                 off[i].args, r, calls, ru, off[i].follows ? "followed: 0" : "not followed: -ENOTSUP");
        check(s && r == -ENOTSUP && calls == 0 && (off[i].follows ? ru == 0 : ru == -ENOTSUP), what);
        free(s);
    }
    s = dev("panel-modes=maybe");
    snprintf(what, sizeof(what), "PM-15 panel-modes=maybe refused at parsing (%s)", s ? "accepted" : "refused");
    check(s == NULL, what);
    free(s);
    s = dev("panel-modes=on");
    check(s && s->panel_modes, "PM-15 panel-modes=on accepted");
    free(s);

    /* PM-16 */
    s = dev(NULL);
    memset(&ML, 0, sizeof(ML));
    ML.ret = QMU_ERROR;
    r = pvg_display_attach(s, 0, &panel);
    ML.ret = QMU_OK;
    int ru = pvg_ui_info(s, &viewer);
    snprintf(what, sizeof(what), "PM-16 QMetal refuses the panel list: %d (want -EIO); ui_info then followed: %d "
             "(%u mode(s), %ux%u)", r, ru, ML.count, ML.modes[0].width, ML.modes[0].height);
    check(r == -EIO && ru == 0 && ML.count == 1 && ML.modes[0].width == 828, what);
    free(s);

    /* PM-17 */
    s = dev(NULL);
    memset(&ML, 0, sizeof(ML));
    static const qdp_display_mode unusable[] = { { 16385, 1024, 60.0 } };
    qdp_display_attach bad = panel;
    bad.nmodes = 1;
    bad.modes = unusable;
    int rb = pvg_display_attach(s, 0, &bad), rd0 = pvg_display_detach(s, 0);
    snprintf(what, sizeof(what), "PM-17 detach(0) %d (want -ENOENT); a list with no usable size %d (want -EINVAL), "
             "%u calls", rd0, rb, ML.calls);
    check(rd0 == -ENOENT && rb == -EINVAL && ML.calls == 0, what);
    free(s);

    /* DISPLAY-RATES-01, PM-18..22: the rate of the one timing (display-ppi) and of requests that name none */
    static const qdp_display_mode fast_m[] = { { 2880, 1800, 119.99 }, { 2880, 1800, 60.0 }, { 1920, 1080, 60.0 } };
    qdp_display_attach fast = panel;
    fast.nmodes = 3;
    fast.modes = fast_m;
    s = dev("xres=2880,yres=1800,display-ppi=212");
    memset(&ML, 0, sizeof(ML));
    r = pvg_display_attach(s, 0, &fast);
    snprintf(what, sizeof(what), "PM-18 display-ppi, a 120 Hz panel: %d, x%u, %u mode(s) %ux%u@%g, %.1f mm", r, ML.calls,
             ML.count, ML.modes[0].width, ML.modes[0].height, ML.modes[0].refresh_hz, (double)ML.settings.size_mm_width);
    check(r == 0 && ML.calls == 1 && ML.count == 1 && ML.modes[0].width == 2880 && ML.modes[0].refresh_hz == 119.99 &&
          fabs(ML.settings.size_mm_width - 345.87170) < 1e-4, what);
    r = pvg_display_attach(s, 0, &fast);
    check(r == 0 && ML.calls == 1, "PM-18 the same panel again: nothing installed");
    memset(&ML, 0, sizeof(ML));
    r = pvg_install_configured_mode_list(s);
    check(r >= 0 && ML.count == 1 && ML.modes[0].refresh_hz == 119.99, "PM-19 a re-created Session gets the timing at the panel's rate");
    const qdp_ui_info win = { .size = sizeof(win), .width = 1600, .height = 1000 };
    r = pvg_ui_info(s, &win);
    bool at120 = r == 0 && ML.count == 1 && ML.modes[0].width == 1600 && ML.modes[0].refresh_hz == 119.99;
    r = pvg_ui_info(s, &win);
    check(at120 && r == QDP_UI_INFO_UNCHANGED, "PM-20 a UI request without a rate has the panel's; the same again: unchanged");
    r = pvg_display_attach(s, 0, &panel);        /* now a 60 Hz panel */
    snprintf(what, sizeof(what), "PM-21 the panel is now a 60 Hz one: %d, the UI size in force %ux%u@%g", r,
             ML.modes[0].width, ML.modes[0].height, ML.modes[0].refresh_hz);
    check(r == 0 && ML.modes[0].width == 1600 && ML.modes[0].refresh_hz == 60.0, what);
    free(s);
    s = dev("display-ppi=110,display-hz=120");
    memset(&ML, 0, sizeof(ML));
    r = pvg_install_configured_mode_list(s);
    bool alone = r >= 0 && ML.count == 1 && ML.modes[0].width == 1920 && ML.modes[0].refresh_hz == 120.0;
    r = pvg_display_attach(s, 0, &panel);
    check(alone && r == 0 && ML.modes[0].refresh_hz == 60.0, "PM-22 display-hz=120 without a panel: 120; a 60 Hz panel wins: 60");
    ML.ret = QMU_ERROR;
    r = pvg_display_attach(s, 0, &fast);         /* 1920x1080: 60 there too, nothing to install */
    int rq = pvg_display_attach(s, 0, &(qdp_display_attach){ .size = sizeof(fast), .nmodes = 1, .modes = fast_m });
    ML.ret = QMU_OK;
    check(r == 0 && rq == -EIO && pvg_display_hz(s) == 60.0, "PM-22 QMetal refuses the new rate: -EIO, the old rate stays");
    free(s);
    s = dev(NULL);
    memset(&ML, 0, sizeof(ML));
    r = pvg_install_configured_mode_list(s);
    check(r == 0 && ML.calls == 0, "PM-22 neither: nothing installed, as before");
    free(s);
    s = dev("display-hz=59");
    check(s == NULL, "PM-22 display-hz=59 refused at parsing");
    free(s);

    /* DISPLAY-RATES-01 R2 (QMAC 20261231T012222Z), PM-23..27.  The oracle for a size's rate is the panel's own list
     * read as kms-sink.c scanout_set does: the fastest mode of that size, else the preferred (first) mode. */
    const qdp_ui_info fhd = { .size = sizeof(fhd), .width = 1920, .height = 1080 };
    s = dev("xres=2880,yres=1800,display-ppi=212");
    r = pvg_display_attach(s, 0, &fast);         /* 2880x1800@119.99, 1920x1080@60 */
    memset(&ML, 0, sizeof(ML));
    r = pvg_ui_info(s, &fhd);
    snprintf(what, sizeof(what), "PM-23 a resize to a size the panel lists at 60 only: %d, %ux%u@%g", r,
             ML.modes[0].width, ML.modes[0].height, ML.modes[0].refresh_hz);
    check(r == 0 && ML.modes[0].width == 1920 && ML.modes[0].refresh_hz == 60.0, what);
    r = pvg_ui_info(s, &win);
    check(r == 0 && ML.modes[0].width == 1600 && ML.modes[0].refresh_hz == 119.99,
          "PM-23 a resize to a size the panel does not list: the preferred mode's 119.99");
    r = pvg_ui_info(s, &fhd);

    /* PM-24: the configured size keeps its rate, the UI size in force gets another one */
    static const qdp_display_mode fast2_m[] = { { 2880, 1800, 119.99 }, { 1920, 1080, 60.0 }, { 1920, 1080, 99.9 } };
    qdp_display_attach fast2 = fast;
    fast2.modes = fast2_m;
    memset(&ML, 0, sizeof(ML));
    ML.ret = QMU_ERROR;
    r = pvg_display_attach(s, 0, &fast2);
    ML.ret = QMU_OK;
    rr = pvg_reinstall_ui_info_mode_list(s, "pm-24 successor");
    snprintf(what, sizeof(what), "PM-24 QMetal refuses the reoffered rate of the UI size: %d (want -EIO), a re-created "
             "Session still gets %ux%u@%g", r, ML.modes[0].width, ML.modes[0].height, ML.modes[0].refresh_hz);
    check(r == -EIO && rr == 0 && ML.modes[0].width == 1920 && ML.modes[0].refresh_hz == 60.0, what);
    memset(&ML, 0, sizeof(ML));
    r = pvg_display_attach(s, 0, &fast2);
    snprintf(what, sizeof(what), "PM-24 reoffer, only the UI size's rate changed: %d, x%u, %ux%u@%g", r, ML.calls,
             ML.modes[0].width, ML.modes[0].height, ML.modes[0].refresh_hz);
    check(r == 0 && ML.calls == 1 && ML.modes[0].width == 1920 && ML.modes[0].refresh_hz == 99.9, what);
    r = pvg_display_attach(s, 0, &fast2);
    check(r == 0 && ML.calls == 1, "PM-24 the same reoffer again: nothing installed");
    free(s);

    /* PM-25: "60" and "the display's rate" ask for the same mode on a 60 Hz panel and are not the same request */
    const qdp_ui_info at60 = { .size = sizeof(at60), .width = 1600, .height = 1000, .refresh_mhz = 60000 };
    for (int pin = 0; pin < 2; pin++) {
        s = dev("xres=2880,yres=1800,display-ppi=212");
        r0 = pvg_display_attach(s, 0, &panel);
        r = pvg_ui_info(s, pin ? &win : &at60);
        memset(&ML, 0, sizeof(ML));
        ru = pvg_ui_info(s, pin ? &at60 : &win);
        const unsigned same = ML.calls;
        rr = pvg_display_attach(s, 0, &fast);
        const unsigned n = ML.calls;
        rq = pvg_reinstall_ui_info_mode_list(s, "pm-25 successor");
        snprintf(what, sizeof(what), "PM-25 %s: unchanged (%d, %u calls); a 120 Hz panel then: %u install(s), in force "
                 "@%g", pin ? "the display's rate, then 60" : "60, then the display's rate", ru, same, n,
                 ML.modes[0].refresh_hz);
        check(r0 == 0 && r == 0 && ru == QDP_UI_INFO_UNCHANGED && same == 0 && rr == 0 && rq == 0 &&
              n == (pin ? 0u : 1u) && ML.modes[0].width == 1600 && ML.modes[0].refresh_hz == (pin ? 60.0 : 119.99), what);
        free(s);
    }

    /* PM-26: an x86 guest's scaled sizes: each at the panel's rate for that size, unless the request names one */
    s = dev("xres=2880,yres=1800,display-ppi=212");
    s->guest_page_shift = 12;
    r = pvg_display_attach(s, 0, &fast);
    const qdp_ui_info qhd = { .size = sizeof(qhd), .width = 2560, .height = 1440 };
    r = pvg_ui_info(s, &qhd);
    double hz_fhd = 0, hz_720 = 0;
    for (uint32_t i = 1; i < ML.count; i++) {
        if (ML.modes[i].width == 1920) hz_fhd = ML.modes[i].refresh_hz;
        if (ML.modes[i].width == 1280) hz_720 = ML.modes[i].refresh_hz;
    }
    snprintf(what, sizeof(what), "PM-26 x86 scaled sizes: 2560x1440@%g, 1920x1080@%g (listed at 60), 1280x720@%g",
             ML.modes[0].refresh_hz, hz_fhd, hz_720);
    check(r == 0 && ML.modes[0].refresh_hz == 119.99 && hz_fhd == 60.0 && hz_720 == 119.99, what);
    free(s);

    /* PM-27 distinguishes the guest offer from a panel candidate above the guest cap. */
    static const qdp_display_mode f240[] = { { 2560, 1440, 240.0 }, { 2560, 1440, 144.0 }, { 1920, 1080, 239.8 } };
    qdp_display_attach fast3 = panel;
    fast3.nmodes = 3;
    fast3.modes = f240;
    qdp_display_mode shows = { 0 };
    check(pvg_display_panel_listed_mode(&fast3, 2560, 1440, &shows) == 0 && shows.width == 2560 && shows.refresh_hz == 240.0 &&
          pvg_display_panel_listed_mode(&fast3, 1920, 1080, &shows) == 0 && shows.refresh_hz == 239.8 &&
          pvg_display_panel_listed_mode(&fast3, 1600, 1000, &shows) == 0 && shows.width == 2560 && shows.refresh_hz == 240.0,
          "PM-27 panel candidates for a listed, a listed-above-the-cap-only and an unlisted size");
    s = dev("xres=2560,yres=1440,display-ppi=110");
    memset(&ML, 0, sizeof(ML));
    r = pvg_display_attach(s, 0, &fast3);
    char *line = pvg_panel_rate_text(s, 2560, 1440, 144.0);
    snprintf(what, sizeof(what), "PM-27 offered @%g; log: '%s'", ML.modes[0].refresh_hz, line);
    check(r == 0 && ML.modes[0].refresh_hz == 144.0 &&
          !strcmp(line, "2560x1440 @ 144.000 Hz; panel list candidate 2560x1440 @ 240.000 Hz (above the guest's cap of "
                  "200 Hz)"), what);
    g_free(line);
    free(s);

    /* A request with the same resolved rate cannot change intent while the device is unavailable. */
    s = dev("xres=2880,yres=1800,display-ppi=212");
    memset(&ML, 0, sizeof(ML));
    r0 = pvg_display_attach(s, 0, &panel);
    r = pvg_ui_info(s, &at60);
    const unsigned before_unavailable = ML.calls;
    __atomic_store_n(&s->device_unavailable, true, __ATOMIC_RELEASE);
    ru = pvg_ui_info(s, &win);
    const unsigned after_unavailable = ML.calls;
    __atomic_store_n(&s->device_unavailable, false, __ATOMIC_RELEASE);
    rr = pvg_display_attach(s, 0, &fast);
    rq = pvg_reinstall_ui_info_mode_list(s, "pm-28 successor");
    check(r0 == 0 && r == 0 && ru == -ENODEV && before_unavailable == after_unavailable &&
          rr == 0 && rq == 0 && ML.modes[0].refresh_hz == 60.0,
          "PM-28 unavailable device refuses same-mode intent change and retains 60 Hz on recovery");
    free(s);

    printf("SUMMARY pvg_panel_modes_test: %u checks, %u failure(s)\n", checks, failures);
    return failures ? 1 : 0;
}
