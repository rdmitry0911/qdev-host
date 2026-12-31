/*
 * Native test of the uniq-vgpu display description (D-ARM64-DISPLAY-PHYSICAL-SIZE):
 * production pvg-display-size.c, no VM, GPU or libmlapi (QMetal headers only).
 *
 * Contract (apple-virgl analysis/20261130-FIX-CANDIDATE-ARM64-DISPLAY-PHYSICAL-SIZE.md):
 * - the PG host copies the VMM's sizeInMillimeters into the display page
 *   (-[_PGDisplayNub testUpdateSettings], arm64e 25G83 @0x22c75f754), the guest
 *   reports (u16 + 9) / 10 cm (createDisplayAttributes, 25G83
 *   @0xfffffe00084df748), and an arm64 WindowServer takes the native mode from
 *   that aspect ratio (SMOKE-14: 400 x 300 mm -> native 1440x1080);
 * - display-ppi not given: nothing is installed, QMetal's default (reference
 *   QEMU apple-gfx.m 400 x 300 mm) stands, the UI path keeps its 4.8 px/mm;
 * - display-ppi=N (VZMacGraphicsDisplayConfiguration pixelsPerInch, an integer
 *   >= 1, validateWithError: x86_64 25C56 @0x7ffb165b9eb0): each side is
 *   Virtualization's conversion, float32 throughout and unrounded:
 *   (float)px / ((float)N / 25.46f) (VM service 25C56, arm64e 0x1001626e8,
 *   x86_64 0x1000fd080; hold H1 closed). The first rounding is PG's store,
 *   (int)(mm + 0.5) into the page's u16, which QMetal does.
 * The expected values are the H1 receipt's worked values (apple-virgl
 * evidence/runs/arm64-display-physical-size-h1-20261130/RECEIPT.txt:71-76) or
 * the same float32 sequence where the receipt has none (marked).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "pvg-display-size.h"
#include <errno.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;

static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    checks++;
    if (!ok) {
        failures++;
    }
    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

/* the u16 the PG host stores at +0x14/+0x16, and the guest's whole centimetres */
static unsigned page_mm(float mm) { return (unsigned)(int)(mm + 0.5f); }
static unsigned guest_cm(float mm) { return (page_mm(mm) + 9u) / 10u; }

/* the configured mode whose aspect ratio is nearest the physical one */
static uint32_t nearest_aspect(const qmu_display_mode *modes, uint32_t n, double aspect)
{
    uint32_t best = 0;

    for (uint32_t i = 1; i < n; i++) {
        double a = (double)modes[i].width / modes[i].height;
        double b = (double)modes[best].width / modes[best].height;
        if (fabs(a - aspect) < fabs(b - aspect)) {
            best = i;
        }
    }
    return best;
}

static void test_unset(void)
{
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    qmu_display_settings st;
    uint32_t count = 99, n;
    int r;

    n = pvg_display_configured_modes(1920, 1080, 60.0, modes);
    check(n == 3 && modes[0].width == 1920 && modes[0].height == 1080 && modes[1].width == 1440 &&
          modes[1].height == 1080 && modes[2].width == 1280 && modes[2].height == 1024 &&
          modes[0].refresh_hz == 60.0 && modes[2].refresh_hz == 60.0 && !modes[0].flags,
          "configured list: 1920x1080, 1440x1080, 1280x1024 at 60 Hz (apple-gfx.m:45-49)");
    memset(&st, 0x5a, sizeof(st));
    r = pvg_display_configured_install(1920, 1080, 0, 60.0, modes, &count, &st);
    check(r == 0 && count == 0,
          "display-ppi unset: nothing installed (%d, %u modes): QMetal's 400 x 300 mm stands", r, count);
}

static void test_configured(uint32_t ppi, double want_w, double want_h, unsigned page_w, unsigned page_h,
                            unsigned cm_w, unsigned cm_h)
{
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    qmu_display_settings st;
    uint32_t count = 0;
    int r;

    memset(&st, 0, sizeof(st));
    memset(modes, 0x5a, sizeof(modes));
    r = pvg_display_configured_install(1920, 1080, ppi, 60.0, modes, &count, &st);
    /* D-ARM64-DISPLAY-SINGLE-TIMING: VZ's one mode, the configured pixels at 60 Hz (VM service 25C56
     * arm64e 0x100162cbc-0x100162d2c: one PGDisplayMode initWithSizeInPixels:(w | h << 16)
     * refreshRateInHz:60.0, arrayWithObjects:count:1, setModeList:) */
    check(r == 1 && count == 1 && modes[0].width == 1920 && modes[0].height == 1080 &&
          modes[0].refresh_hz == 60.0 && modes[0].flags == 0,
          "display-ppi=%u: VZ's single timing 1920x1080 @ 60 Hz is installed (%d, %u modes)", ppi, r, count);
    check(fabs(st.size_mm_width - want_w) < 1e-4 && fabs(st.size_mm_height - want_h) < 1e-4,
          "display-ppi=%u: 1920x1080 is %.5f x %.5f mm, unrounded (want %.5f x %.5f)", ppi,
          (double)st.size_mm_width, (double)st.size_mm_height, want_w, want_h);
    check(page_mm(st.size_mm_width) == page_w && page_mm(st.size_mm_height) == page_h &&
          guest_cm(st.size_mm_width) == cm_w && guest_cm(st.size_mm_height) == cm_h,
          "display-ppi=%u: PG's store %u x %u mm, the guest's %u x %u cm (want %u x %u, %u x %u)", ppi,
          page_mm(st.size_mm_width), page_mm(st.size_mm_height), guest_cm(st.size_mm_width),
          guest_cm(st.size_mm_height), page_w, page_h, cm_w, cm_h);
    check(st.serial_num == 1 && st.origin_x == 0xffff && st.origin_y == 0xffff && st.scale_factor == 0,
          "display-ppi=%u: serial 1, origin none, scale 0", ppi);
    check(fabs(st.size_mm_width / st.size_mm_height - 16.0 / 9.0) < 0.01,
          "display-ppi=%u: physical aspect %.4f is 16:9", ppi, (double)(st.size_mm_width / st.size_mm_height));
    check(r == 1 && nearest_aspect(modes, count, (double)guest_cm(st.size_mm_width) / guest_cm(st.size_mm_height)) == 0,
          "display-ppi=%u: the guest's %u x %u cm is nearest mode 0 (1920x1080), not 1440x1080", ppi,
          guest_cm(st.size_mm_width), guest_cm(st.size_mm_height));
}

/* D-ARM64-DISPLAY-SINGLE-TIMING (owner report VM 102 2026-12-05): with the three-timing list the guest boots in
 * the 1440x1080 timing (DPTimingModeId 1001) and, after a switch to the 2880x1800 timing (1000), WindowServer
 * keeps placing the cursor only inside the boot timing's 1440x1080 px. VZ gives one timing, so every guest
 * resolution is a scaled mode of it. The Session's list at realize and the installed one are that single mode
 * whenever display-ppi is given; without it the apple-gfx.m list stays (x86 reference stack). */
static void test_single_timing(void)
{
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    qmu_display_settings st;
    uint32_t count = 0, n;
    int r;

    memset(modes, 0x5a, sizeof(modes));
    memset(&st, 0, sizeof(st));
    r = pvg_display_configured_install(2880, 1800, 212, 60.0, modes, &count, &st);
    /* not in the receipt: the receipt's float32 sequence gives 345.87170 x 216.16982 mm */
    check(r == 1 && count == 1 && modes[0].width == 2880 && modes[0].height == 1800 &&
          modes[0].refresh_hz == 60.0 && modes[0].flags == 0 && fabs(st.size_mm_width - 345.87170) < 1e-4 &&
          fabs(st.size_mm_height - 216.16982) < 1e-4,
          "VM 102 tuple xres=2880,yres=1800,display-ppi=212: one timing 2880x1800 @ 60 Hz, %.5f x %.5f mm "
          "(%d, %u modes)", (double)st.size_mm_width, (double)st.size_mm_height, r, count);
    check(guest_cm(st.size_mm_width) == 35 && guest_cm(st.size_mm_height) == 22,
          "display-ppi=212: the guest's %u x %u cm (want 35 x 22, 16:10)", guest_cm(st.size_mm_width),
          guest_cm(st.size_mm_height));

    memset(modes, 0x5a, sizeof(modes));
    n = pvg_display_session_modes(2880, 1800, 212, 60.0, modes);
    check(n == 1 && modes[0].width == 2880 && modes[0].height == 1800 && modes[0].refresh_hz == 60.0 &&
          modes[0].flags == 0,
          "realize with display-ppi=212: the Session is created with the one timing too (%u modes)", n);
    memset(modes, 0x5a, sizeof(modes));
    n = pvg_display_session_modes(2880, 1800, 0, 60.0, modes);
    check(n == 3 && modes[0].width == 2880 && modes[0].height == 1800 && modes[1].width == 1440 &&
          modes[1].height == 1080 && modes[2].width == 1280 && modes[2].height == 1024,
          "realize without display-ppi: the apple-gfx.m list 2880x1800, 1440x1080, 1280x1024 (%u modes)", n);
}

static void test_reference_default_is_4_3(void)
{
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    uint32_t n = pvg_display_configured_modes(1920, 1080, 60.0, modes);

    /* the SMOKE-14 divergence: 400 x 300 mm (40 x 30 cm) is nearest 1440x1080 */
    check(nearest_aspect(modes, n, 40.0 / 30.0) == 1,
          "control: QMetal's 400 x 300 mm (40 x 30 cm) is nearest mode 1 (1440x1080), as WindowServer chose");
}

static void test_ui(void)
{
    qdp_ui_info req;
    qmu_display_mode m;
    qmu_display_settings st;
    bool ok;

    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.width = 2560;
    req.height = 1440;
    req.refresh_mhz = 60000;
    ok = pvg_ui_info_mode_list(&req, 0, &m, &st);
    check(ok && m.width == 2560 && m.height == 1440 && m.refresh_hz == 60.0 &&
          st.size_mm_width == 2560.0f / 4.8f && st.size_mm_height == 1440.0f / 4.8f,
          "UI 2560x1440, display-ppi unset: %.3f x %.3f mm (4.8 px/mm, unchanged)", (double)st.size_mm_width,
          (double)st.size_mm_height);
    ok = pvg_ui_info_mode_list(&req, 72, &m, &st);
    /* not in the receipt: the receipt's float32 sequence gives 905.24445 x 509.19998 */
    check(ok && m.width == 2560 && m.height == 1440 && fabs(st.size_mm_width - 905.24445) < 1e-4 &&
          fabs(st.size_mm_height - 509.19998) < 1e-4 && st.serial_num == 1 && st.origin_x == 0xffff &&
          st.scale_factor == 0,
          "UI 2560x1440 at display-ppi=72: %.5f x %.5f mm (want 905.24445 x 509.19998)", (double)st.size_mm_width,
          (double)st.size_mm_height);
    req.width_mm = 600;
    req.height_mm = 340;
    ok = pvg_ui_info_mode_list(&req, 72, &m, &st);
    check(ok && st.size_mm_width == 600.0f && st.size_mm_height == 340.0f,
          "UI 2560x1440 with 600 x 340 mm at display-ppi=72: the request's mm (%.1f x %.1f)",
          (double)st.size_mm_width, (double)st.size_mm_height);
    req.width_mm = req.height_mm = 0;
    req.width = 16384;
    req.height = 1024;
    ok = pvg_ui_info_mode_list(&req, 1, &m, &st);
    check(!ok, "UI 16384x1024 at display-ppi=1 (417136.6 mm) is refused: above the page's 65535 mm");
}

static void test_mm_bounds(void)
{
    qmu_display_mode modes[PVG_DISPLAY_CONFIGURED_MODES];
    qmu_display_settings st;
    uint32_t count = 0;
    float mm = -1.0f;
    bool ok;
    int r;

    ok = pvg_display_mm_at_ppi(1, 1, &mm);
    check(ok && fabs(mm - 25.459999) < 1e-5, "1 px at 1 ppi: %.6f mm (receipt :75, 25.459999)", (double)mm);
    /* not in the receipt: the float32 sequence gives 65534.035 for 2574 px, 65559.492 for 2575 px */
    mm = -1.0f;
    ok = pvg_display_mm_at_ppi(2574, 1, &mm);
    check(ok && fabs(mm - 65534.035) < 1e-2, "2574 px at 1 ppi: %.3f mm, the largest that fits the page",
          (double)mm);
    check(!pvg_display_mm_at_ppi(2575, 1, &mm), "2575 px at 1 ppi (65559.5 mm) does not fit the page");
    check(!pvg_display_mm_at_ppi(0, 72, &mm) && !pvg_display_mm_at_ppi(1920, 0, &mm), "0 px or 0 ppi: no size");
    r = pvg_display_configured_install(16384, 1024, 1, 60.0, modes, &count, &st);
    check(r == -ERANGE && count == 0, "display-ppi=1 with 16384x1024: -ERANGE (%d), nothing installed", r);
}

static void test_parse(void)
{
    static const char *bad[] = { "0", "-1", "abc", "", "1.5", "72x", "0x48", " 72", "+72", "4294967296" };
    static const struct { const char *v; uint32_t want; } good[] = {
        { "1", 1 }, { "72", 72 }, { "110", 110 }, { "4294967295", 4294967295u },
    };

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        uint32_t ppi = 7;
        bool ok = pvg_display_ppi_parse(bad[i], &ppi);
        check(!ok && ppi == 7, "display-ppi='%s' refused (VZ: a whole number >= 1)", bad[i]);
    }
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        uint32_t ppi = 0;
        bool ok = pvg_display_ppi_parse(good[i].v, &ppi);
        check(ok && ppi == good[i].want, "display-ppi='%s' accepted as %u", good[i].v, ppi);
    }
}

/* L118 U6a R2 (QMAC 20261207T181846Z items 3 and 4): a slot's descriptor and list from a qdp v5 attach.  Oracle:
 * qmetal_unified.h qmu_display_settings (origin 0xffff,0xffff = none given, as pvg_display_settings_base and QMetal's
 * declared default; QMetal's attach copies the whole settings, U2) and QMetal's display_mode_list_input (a refresh is
 * finite and its floor(Hz * 65536 + 0.5) at most 2147483647; width and height 1..65535; 1..128 modes). */
static void test_slot_attach(void)
{
    qdp_display_mode m[2] = { { 2560, 1440, 59.951 }, { 1920, 1080, 60.0 } };
    qdp_display_attach a = { .size = sizeof(a), .nmodes = 2, .modes = m, .width_mm = 600, .height_mm = 340,
                             .has_serial = true, .serial = 16909060, .name = "DELL U2720Q" };
    qmu_display_mode out[QDP_DISPLAY_MODES_MAX];
    qmu_display_descriptor d;

    int r = pvg_display_slot_attach(&a, 1, out, &d);
    check(r == 0 && d.struct_size == sizeof(d) && out[0].width == 2560 && out[0].height == 1440 &&
          fabs(out[0].refresh_hz - 59.951) < 1e-9 && out[1].width == 1920 && d.settings.serial_num == 16909060u &&
          d.settings.size_mm_width == 600.0f && d.settings.size_mm_height == 340.0f && !strcmp(d.name, "DELL U2720Q"),
          "SA-01 slot attach: list, serial, size and name handed over (%d)", r);
    check(r == 0 && d.settings.origin_x == 0xffff && d.settings.origin_y == 0xffff && d.settings.scale_factor == 0,
          "SA-01 no origin in the request: origin %u,%u (want 0xffff,0xffff: none), scale %u", d.settings.origin_x,
          d.settings.origin_y, d.settings.scale_factor);
    qdp_display_attach bare = { .size = sizeof(bare), .nmodes = 1, .modes = m };
    r = pvg_display_slot_attach(&bare, 2, out, &d);
    check(r == 0 && d.settings.serial_num == 3 && d.settings.size_mm_width == 400.0f &&
          d.settings.size_mm_height == 300.0f && d.name[0] == 0 && d.settings.origin_x == 0xffff &&
          d.settings.origin_y == 0xffff, "SA-01 a bare request on slot 2: serial 1 + port (%u), 400 x 300 mm, no name, "
          "origin none (%u,%u)", d.settings.serial_num, d.settings.origin_x, d.settings.origin_y);

    struct { double hz; int want; const char *what; } hz[] = {
        { INFINITY, -EINVAL, "+inf" }, { -INFINITY, -EINVAL, "-inf" }, { NAN, -EINVAL, "NaN" }, { 0.0, -EINVAL, "0" },
        { -1.0, -EINVAL, "-1" }, { 32768.0, -EINVAL, "32768 (16.16 overflow)" },
        { 32767.99999, 0, "32767.99999 (the largest 16.16 value)" }, { 0.001, 0, "0.001" },
    };
    for (size_t i = 0; i < sizeof(hz) / sizeof(hz[0]); i++) {
        qdp_display_mode one = { 1920, 1080, hz[i].hz };
        qdp_display_attach x = { .size = sizeof(x), .nmodes = 1, .modes = &one };
        r = pvg_display_slot_attach(&x, 1, out, &d);
        check(r == hz[i].want, "SA-02 refresh %s: %d (want %d)", hz[i].what, r, hz[i].want);
    }
    qdp_display_mode wide = { 65536, 1080, 60.0 }, zero = { 1920, 0, 60.0 };
    qdp_display_attach w = { .size = sizeof(w), .nmodes = 1, .modes = &wide }, z = w, n0 = w, small = w;
    z.modes = &zero;
    n0.nmodes = 0;
    small.size = sizeof(small) - 1;
    check(pvg_display_slot_attach(&w, 1, out, &d) == -EINVAL && pvg_display_slot_attach(&z, 1, out, &d) == -EINVAL &&
          pvg_display_slot_attach(&n0, 1, out, &d) == -EINVAL && pvg_display_slot_attach(&small, 1, out, &d) == -EINVAL,
          "SA-03 width 65536, height 0, no mode, a short request: -EINVAL");
}

/* L130 PANEL-MODES-01: port 0's list from the attached panel's (a qdp v5 display_attach(0)).  Oracles:
 * - the guest limits the plugin already applies to a UI size (pvg_ui_info_refusal, from the reference: VZ
 *   validateWithError: 1..16384 per side; 16777216 pixels, the 64 MiB IOFBMemorySize; the guest edidInit pixel clock
 *   ((h+10000)(w+10000)*refresh16 + 0x270fffff) / 0x27100000 <= 0x1000000); every panel size is offered once; on this
 *   60 Hz panel at 60 Hz (faster panels: test_rates);
 * - qmetal_unified.h qmu_display_set_mode_list: the first mode is the preferred one; at most
 *   QMU_DISPLAY_MODE_LIST_MAX (128) are published (-[_PGDisplayNub testUpdateModeList:]: at most 0x80 entries);
 * - the settings: QMetal's declared default serial 1, origin 0xffff,0xffff (none), scale 0 (pvg_display_settings_base,
 *   the primary display's identity is kept); the size the panel's EDID gives (the connector's mm), else the UI path's
 *   4.8 px/mm of the preferred mode. */
static void test_panel_modes(void)
{
    static const qdp_display_mode m[] = {
        { 3840, 2160, 30.0 },  { 3840, 2160, 60.0 }, { 2560, 1440, 59.951 }, { 8192, 4320, 30.0 },
        { 1920, 1080, 60.0 },  { 1920, 1080, 59.94 }, { 1920, 1080, 50.0 }, { 1280, 720, 60.0 }, { 720, 480, 59.94 },
    };
    qdp_display_attach a = { .size = sizeof(a), .nmodes = sizeof(m) / sizeof(m[0]), .modes = m, .width_mm = 600,
                             .height_mm = 340, .has_serial = true, .serial = 16909060, .name = "DELL U2720Q" };
    qmu_display_mode out[QMU_DISPLAY_MODE_LIST_MAX];
    qmu_display_settings st;
    uint32_t n = 0, dropped = 99;
    static const uint32_t want[][2] = { { 3840, 2160 }, { 2560, 1440 }, { 1920, 1080 }, { 1280, 720 }, { 720, 480 } };

    int r = pvg_display_panel_modes(&a, out, &n, &st, &dropped);
    bool ok = r == 0 && n == 5 && dropped == 1;
    for (uint32_t i = 0; ok && i < 5; i++) {
        ok = out[i].width == want[i][0] && out[i].height == want[i][1] && out[i].refresh_hz == 60.0 && out[i].flags == 0;
    }
    check(ok, "PM-01 panel list: each size once, in the panel's order (preferred first), at 60 Hz; 8192x4320 dropped "
          "(%d, %u mode(s), %u dropped; first %ux%u@%g)", r, n, dropped, out[0].width, out[0].height, out[0].refresh_hz);
    check(r == 0 && st.size_mm_width == 600.0f && st.size_mm_height == 340.0f && st.serial_num == 1 &&
          st.origin_x == 0xffff && st.origin_y == 0xffff && st.scale_factor == 0,
          "PM-01 settings: the panel's 600x340 mm (%.1fx%.1f), serial 1 (%u), no origin (%u,%u), scale 0",
          (double)st.size_mm_width, (double)st.size_mm_height, st.serial_num, st.origin_x, st.origin_y);

    qdp_display_attach bare = a;
    bare.width_mm = 0;
    r = pvg_display_panel_modes(&bare, out, &n, &st, &dropped);
    check(r == 0 && st.size_mm_width == 3840.0f / 4.8f && st.size_mm_height == 2160.0f / 4.8f,
          "PM-02 no physical size: the preferred 3840x2160 at 4.8 px/mm, float32 as the UI path (%.1fx%.1f mm)",
          (double)st.size_mm_width, (double)st.size_mm_height);

    static qdp_display_mode many[200];
    for (uint32_t i = 0; i < 200; i++) {
        many[i] = (qdp_display_mode){ 4000 - i, 1000, 60.0 };
    }
    qdp_display_attach big = { .size = sizeof(big), .nmodes = 128, .modes = many };
    static qmu_display_mode out2[QMU_DISPLAY_MODE_LIST_MAX];
    r = pvg_display_panel_modes(&big, out2, &n, &st, &dropped);
    check(r == 0 && n == QMU_DISPLAY_MODE_LIST_MAX && out2[0].width == 4000 && out2[127].width == 3873,
          "PM-03 128 distinct sizes: all %u kept in order (last %u)", n, out2[127].width);

    static const qdp_display_mode none_ok[] = { { 16385, 1024, 60.0 }, { 8192, 4096, 60.0 } };
    qdp_display_attach bad = { .size = sizeof(bad), .nmodes = 2, .modes = none_ok };
    n = 77;
    r = pvg_display_panel_modes(&bad, out, &n, &st, &dropped);
    check(r == -EINVAL && dropped == 2, "PM-04 no size the guest can take: -EINVAL (%d), %u dropped", r, dropped);
    qdp_display_attach empty = a, small = a, nul = a;
    empty.nmodes = 0;
    small.size = sizeof(small) - 1;
    nul.modes = NULL;
    check(pvg_display_panel_modes(&empty, out, &n, &st, &dropped) == -EINVAL &&
          pvg_display_panel_modes(&small, out, &n, &st, &dropped) == -EINVAL &&
          pvg_display_panel_modes(&nul, out, &n, &st, &dropped) == -EINVAL &&
          pvg_display_panel_modes(NULL, out, &n, &st, &dropped) == -EINVAL,
          "PM-04 no mode, a short request, no list, no request: -EINVAL");

    /* the shared guest limits (the UI path's, now pvg_display_mode_refusal) */
    check(!pvg_display_mode_refusal(3840, 2160, 60000) && !pvg_display_mode_refusal(16384, 1024, 60000) &&
          !pvg_display_mode_refusal(1, 1, 60000), "PM-05 3840x2160, 16384x1024, 1x1 at 60 Hz: offered");
    const char *r1 = pvg_display_mode_refusal(16385, 1024, 60000), *r2 = pvg_display_mode_refusal(4097, 4096, 60000),
               *r3 = pvg_display_mode_refusal(16384, 1024, 576820), *r4 = pvg_display_mode_refusal(1920, 1080, 30000);
    check(r1 && strstr(r1, "a side outside 1..16384") && r2 && strstr(r2, "more than 16777216 pixels") && r3 &&
          strstr(r3, "pixel clock above the guest EDID limit") && r4 && strstr(r4, "a refresh rate outside 60..200 Hz"),
          "PM-05 refusals: '%s', '%s', '%s', '%s'", r1 ? r1 : "-", r2 ? r2 : "-", r3 ? r3 : "-", r4 ? r4 : "-");
}

/* DISPLAY-RATES-01 (L177): the rate is the panel's.  Oracles:
 * - kms-sink.c scanout_set: a guest size the connector lists is driven in the fastest mode of that size; any other size
 *   is scaled into the preferred mode;
 * - a 60 Hz panel is offered exactly what it was before (60.0), whatever its 60 Hz modes measure;
 * - both guest drivers take the VBL period from the offered mode: Apple's x86 AppleParavirtFramebuffer::setVBLTimer
 *   (25C56 0x5804), the eee1 kext's updateVBLPeriod (5..40 ms, else 60 Hz), so nothing above 200 Hz. */
static double rate_of(const qdp_display_mode *m, uint32_t n, uint32_t w, uint32_t h)
{
    qdp_display_attach a = { .size = sizeof(a), .nmodes = n, .modes = m };
    double hz = -1.0;

    return pvg_display_panel_hz(&a, w, h, &hz) == 0 ? hz : -2.0;
}

static void test_rates(void)
{
    static const qdp_display_mode fast[] = {     /* a 2880x1800 laptop panel with 60 and 120 Hz, its smaller sizes */
        { 2880, 1800, 60.0 }, { 2880, 1800, 119.99 }, { 1920, 1200, 119.99 }, { 1920, 1200, 60.0 }, { 1920, 1080, 60.0 },
    };
    static const qdp_display_mode slow[] = {
        { 2560, 1440, 59.951 }, { 1920, 1080, 60.0 }, { 1920, 1080, 59.94 }, { 800, 600, 60.317 }, { 1920, 1080, 50.0 },
        { 720, 400, 30.0 },
    };
    static const qdp_display_mode wild[] = {     /* a 240 Hz panel, one with nothing between 60 and 240 at a size */
        { 2560, 1440, 239.97 }, { 2560, 1440, 164.8 }, { 2560, 1440, 59.95 }, { 1920, 1080, 240.0 }, { 1280, 720, NAN },
        { 1024, 768, 200.0 }, { 1280, 1024, 75.025 },
    };
    qdp_display_attach a = { .size = sizeof(a), .nmodes = 5, .modes = fast };
    qmu_display_mode out[QMU_DISPLAY_MODE_LIST_MAX], c[PVG_DISPLAY_CONFIGURED_MODES];
    qmu_display_settings st;
    uint32_t n = 0, dropped = 0, count = 0;
    double hz = 0.0;

    int r = pvg_display_panel_modes(&a, out, &n, &st, &dropped);
    check(r == 0 && n == 3 && out[0].width == 2880 && out[0].refresh_hz == 119.99 && out[1].width == 1920 &&
          out[1].height == 1200 && out[1].refresh_hz == 119.99 && out[2].height == 1080 && out[2].refresh_hz == 60.0,
          "HZ-01 a 120 Hz panel: each size once, at its own fastest rate: %u modes, %g %g %g", n, out[0].refresh_hz,
          out[1].refresh_hz, out[2].refresh_hz);

    a.modes = slow; a.nmodes = 6;
    r = pvg_display_panel_modes(&a, out, &n, &st, &dropped);
    bool sixty = r == 0 && n == 4;
    for (uint32_t i = 0; i < n; i++) sixty = sixty && out[i].refresh_hz == 60.0;
    check(sixty, "HZ-02 a 60 Hz panel (59.951, 59.94, 60.317, 50 and 30 Hz modes): every size at 60 exactly, as before");

    a.modes = wild; a.nmodes = 7;
    r = pvg_display_panel_modes(&a, out, &n, &st, &dropped);
    check(r == 0 && n == 5 && out[0].refresh_hz == 164.8 && out[1].refresh_hz == 60.0 && out[2].refresh_hz == 60.0 &&
          out[3].refresh_hz == 200.0 && out[4].refresh_hz == 75.025, "HZ-03 above 200 Hz is not offered: 2560x1440 at %g "
          "(not 239.97), 1920x1080 with 240 alone at %g; no number: %g; 200: %g; 75.025: %g", out[0].refresh_hz,
          out[1].refresh_hz, out[2].refresh_hz, out[3].refresh_hz, out[4].refresh_hz);

    check(rate_of(fast, 5, 2880, 1800) == 119.99 && rate_of(fast, 5, 1920, 1080) == 60.0,
          "HZ-04 display-ppi's one timing at the panel's size: 2880x1800 %g; a size the panel lists at 60 only: %g",
          rate_of(fast, 5, 2880, 1800), rate_of(fast, 5, 1920, 1080));
    check(rate_of(fast + 1, 4, 1600, 1000) == 119.99 && rate_of(fast, 5, 1600, 1000) == 60.0,
          "HZ-05 a size the panel does not list is scaled into the preferred mode: that mode's rate (%g, %g)",
          rate_of(fast + 1, 4, 1600, 1000), rate_of(fast, 5, 1600, 1000));
    a.nmodes = 0;
    check(pvg_display_panel_hz(&a, 1920, 1080, &hz) == -EINVAL && pvg_display_panel_hz(NULL, 1, 1, &hz) == -EINVAL,
          "HZ-05 a malformed request: -EINVAL");

    r = pvg_display_configured_install(1920, 1080, 110, 120.0, c, &count, &st);
    check(r == 1 && count == 1 && c[0].width == 1920 && c[0].refresh_hz == 120.0,
          "HZ-06 display-ppi with 120 Hz: one timing 1920x1080 @ %g", c[0].refresh_hz);
    r = pvg_display_configured_install(1920, 1080, 0, 120.0, c, &count, &st);
    check(r == 1 && count == 3 && c[0].refresh_hz == 120.0 && c[1].width == 1440 && c[2].refresh_hz == 120.0 &&
          st.size_mm_width == 400.0f && st.size_mm_height == 300.0f && st.serial_num == 1,
          "HZ-06 without display-ppi 120 Hz needs an installed list: 3 modes at %g, QMetal's default %gx%g mm (%d)",
          c[0].refresh_hz, (double)st.size_mm_width, (double)st.size_mm_height, r);

    check(!pvg_display_mode_refusal(1920, 1080, 120000) && !pvg_display_mode_refusal(16384, 1024, 200000) &&
          pvg_display_mode_refusal(1920, 1080, 200001) && pvg_display_mode_refusal(1920, 1080, 59940),
          "HZ-07 a UI request: 120 and 200 Hz taken, 200.001 and 59.94 Hz refused");

    static const struct { const char *v; double want; } p[] = {
        { "60", 60 }, { "120", 120 }, { "200", 200 }, { "59", 0 }, { "201", 0 }, { "0", 0 }, { "120.0", 0 }, { "", 0 },
        { "-120", 0 }, { "120Hz", 0 }, { NULL, 0 },
    };
    for (size_t i = 0; i < sizeof(p) / sizeof(p[0]); i++) {
        hz = 0.0;
        bool ok = pvg_display_hz_parse(p[i].v, &hz);
        check(ok == (p[i].want != 0) && hz == p[i].want, "HZ-08 display-hz='%s': %s", p[i].v ? p[i].v : "(none)",
              ok ? "taken" : "refused");
    }

    qdp_ui_info req = { .size = sizeof(req), .width = 3840, .height = 2160, .refresh_mhz = 120000 };
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, out, &st);
    bool all = n == 14;
    for (uint32_t i = 0; i < n; i++) all = all && out[i].refresh_hz == 120.0;
    check(all, "HZ-09 x86: the request's 13 scaled sizes have its 120 Hz (%u modes)", n);
}

/* X86-SCALED-MODES-01 (L177): an x86 guest's UI list = the request, then the widths of Tahoe 25C56
 * IOGraphicsProperties.plist "scale-resolutions-4k" below it, height (uint32)(w / (W / (float)H)) (CoreDisplay's
 * height for an entry without one), each >= 640x480, largest first. Oracle: the plist (sha256 edca76be...,
 * decoded on the warm build guest 25C56) and x86 CoreDisplay 25C56 IOFBBuildModeList / IOFBInstallScaledResolution;
 * the expected lists were computed apart from the production code (IEEE float32 emulation), literal below. */
static bool list_is(const qmu_display_mode *m, uint32_t n, const uint32_t (*want)[2], uint32_t wn, double hz)
{
    if (n != wn) {
        return false;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (m[i].width != want[i][0] || m[i].height != want[i][1] || m[i].refresh_hz != hz || m[i].flags) {
            printf("  mode %u: %ux%u @%.3f flags %u, want %ux%u\n", i, m[i].width, m[i].height, m[i].refresh_hz,
                   m[i].flags, want[i][0], want[i][1]);
            return false;
        }
    }
    return true;
}

static void test_x86_scaled(void)
{
    qmu_display_mode m[QMU_DISPLAY_MODE_LIST_MAX];
    qmu_display_settings st, st1;
    qdp_ui_info req;
    uint32_t n;

    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.width = 3840; req.height = 2160; req.width_mm = 448; req.height_mm = 252; req.refresh_mhz = 60000;
    static const uint32_t w4k[][2] = {{3840, 2160}, {3360, 1890}, {3200, 1800}, {3008, 1692}, {2560, 1440},
        {2304, 1296}, {2048, 1152}, {1920, 1080}, {1680, 945}, {1600, 900}, {1440, 810}, {1344, 756}, {1280, 720},
        {1024, 576}};
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(list_is(m, n, w4k, 14, 60.0), "XS-01 x86 3840x2160 448x252 mm: the request first, then 13 scaled sizes "
          "3360x1890 .. 1024x576 (got %u)", n);
    check(st.size_mm_width == 448.0f && st.size_mm_height == 252.0f, "XS-01 the request's mm for the whole list");
    check(pvg_ui_info_mode_list(&req, 0, &m[0], &st1) && st1.size_mm_width == st.size_mm_width &&
          st1.size_mm_height == st.size_mm_height && st1.serial_num == st.serial_num && st1.scale_factor == st.scale_factor,
          "XS-01 settings equal the one-mode path's");

    n = pvg_ui_info_mode_list_for_guest(&req, 0, false, m, &st);
    check(n == 1 && m[0].width == 3840 && m[0].height == 2160 && m[0].refresh_hz == 60.0,
          "XS-02 arm64 (not x86): the one mode only (D-ARM64-DISPLAY-SINGLE-TIMING), got %u", n);

    req.width = 2880; req.height = 1800;
    static const uint32_t w1610[][2] = {{2880, 1800}, {2560, 1600}, {2304, 1440}, {2048, 1280}, {1920, 1200},
        {1680, 1050}, {1600, 1000}, {1440, 900}, {1344, 840}, {1280, 800}, {1024, 640}, {800, 500}};
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(list_is(m, n, w1610, 12, 60.0), "XS-03 x86 2880x1800 (16:10): 11 scaled sizes, 640x400 under 480 left out "
          "(got %u)", n);

    req.width = 1024; req.height = 768;
    static const uint32_t w43[][2] = {{1024, 768}, {800, 600}, {640, 480}};
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(list_is(m, n, w43, 3, 60.0), "XS-04 x86 1024x768: 800x600 and the 640x480 floor (got %u)", n);

    req.width = 640; req.height = 480;
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(n == 1 && m[0].width == 640, "XS-05 x86 640x480: nothing smaller to offer, one mode (got %u)", n);

    req.width = 1366; req.height = 768;
    static const uint32_t wodd[][2] = {{1366, 768}, {1344, 755}, {1280, 719}, {1024, 575}};
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(list_is(m, n, wodd, 4, 60.0), "XS-06 x86 1366x768: heights truncated as CoreDisplay's (uint32) "
          "(1344x755, 1280x719, 1024x575; got %u)", n);

    req.width = 16384; req.height = 1024;
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    check(n == 1, "XS-07 x86 16384x1024: every scaled height is under 480, one mode (got %u)", n);

    req.width = 5120; req.height = 2880;
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    bool refused_none = true;
    for (uint32_t i = 0; i < n; i++) {
        refused_none = refused_none && !pvg_display_mode_refusal(m[i].width, m[i].height, 60000);
    }
    check(n == 17 && m[1].width == 4608 && m[1].height == 2592 && m[3].width == 3840 && m[3].height == 2160 &&
          refused_none, "XS-08 x86 5120x2880: 16 scaled sizes, all within the guest limits (got %u)", n);

    /* a size the display page cannot hold at display-ppi: no list (the caller refuses the request) */
    req.width = 16384; req.height = 1024; req.width_mm = 0; req.height_mm = 0;
    n = pvg_ui_info_mode_list_for_guest(&req, 1, true, m, &st);
    check(n == 0, "XS-09 x86 16384x1024 at display-ppi=1 without mm: 0 (the request is refused), got %u", n);

    /* every list stays within QMU_DISPLAY_MODE_LIST_MAX and holds each size once */
    req.width = 7680; req.height = 2160; req.width_mm = 1200; req.height_mm = 338;
    n = pvg_ui_info_mode_list_for_guest(&req, 0, true, m, &st);
    bool unique = n <= QMU_DISPLAY_MODE_LIST_MAX;
    for (uint32_t i = 0; i < n && unique; i++) {
        for (uint32_t j = i + 1; j < n; j++) {
            unique = unique && !(m[i].width == m[j].width && m[i].height == m[j].height);
        }
    }
    check(unique && n == 1 + 14 && m[1].width == 6720 && m[1].height == 1890 && m[n - 1].width == 1920 &&
          m[n - 1].height == 540, "XS-10 x86 7680x2160 (32:9): 14 scaled sizes (6720x1890 .. 1920x540), each once, "
          "<= 128 (got %u)", n);
}

int main(void)
{
    test_panel_modes();
    test_slot_attach();
    test_unset();
    test_reference_default_is_4_3();
    /* receipt :72-74 */
    test_configured(72, 678.93329, 381.89999, 679, 382, 68, 39);
    test_configured(80, 611.03998, 343.70999, 611, 344, 62, 35);
    test_configured(144, 339.46664, 190.95000, 339, 191, 34, 20);
    test_single_timing();
    test_ui();
    test_mm_bounds();
    test_parse();
    test_rates();
    test_x86_scaled();
    printf("SUMMARY pvg_display_size_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
