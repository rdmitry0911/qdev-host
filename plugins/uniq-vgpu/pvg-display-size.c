/*
 * uniq-vgpu plugin: the display's mode lists and its physical size
 * (D-ARM64-DISPLAY-PHYSICAL-SIZE); see pvg-display-size.h.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvg-display-size.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

bool pvg_display_ppi_parse(const char *v, uint32_t *ppi)
{
    char *end = NULL;
    unsigned long n;

    if (!v || *v < '0' || *v > '9') {
        return false;
    }
    errno = 0;
    n = strtoul(v, &end, 10);
    if (errno || *end || n < 1 || n > UINT32_MAX) {
        return false;
    }
    *ppi = (uint32_t)n;
    return true;
}

/* Virtualization's conversion (hold H1 closed: VM service 25C56, arm64e
 * 0x1001626e8, x86_64 0x1000fd080; apple-virgl evidence/runs/
 * arm64-display-physical-size-h1-20261130/RECEIPT.txt), float32 throughout:
 *   px_per_mm = (float)ppi / 25.46f;   (0x41CBAE14, not 25.4)
 *   mm        = (float)px / px_per_mm;
 * widened to double for the CGSize, so the float is the value PG stores at
 * +0x24/+0x28. No rounding and no clamp in VZ: the first rounding is PG's
 * store (int)(mm + 0.5) into +0x14/+0x16, which QMetal does
 * (setupSharedState, testUpdateSettings). The one bound here is the API's:
 * qmu_display_set_mode_list refuses more than 65535 mm, which the page's u16
 * cannot hold (VZ would let PG's store wrap). */
bool pvg_display_mm_at_ppi(uint32_t px, uint32_t ppi, float *mm)
{
    float px_per_mm, v;

    if (!px || !ppi) {
        return false;
    }
    px_per_mm = (float)ppi / 25.46f;
    v = (float)px / px_per_mm;
    if (!(v <= (float)PVG_DISPLAY_PAGE_MM_MAX)) {
        return false;
    }
    *mm = v;
    return true;
}

uint32_t pvg_display_configured_modes(uint32_t xres, uint32_t yres, qmu_display_mode *modes)
{
    static const uint32_t fixed[PVG_DISPLAY_CONFIGURED_MODES - 1][2] = { { 1440, 1080 }, { 1280, 1024 } };

    memset(modes, 0, sizeof(*modes) * PVG_DISPLAY_CONFIGURED_MODES);
    modes[0].width = xres;
    modes[0].height = yres;
    for (uint32_t i = 1; i < PVG_DISPLAY_CONFIGURED_MODES; i++) {
        modes[i].width = fixed[i - 1][0];
        modes[i].height = fixed[i - 1][1];
    }
    for (uint32_t i = 0; i < PVG_DISPLAY_CONFIGURED_MODES; i++) {
        modes[i].refresh_hz = 60.0;   /* QMetal's configured rate, 60 << 16 */
        modes[i].flags = 0;
    }
    return PVG_DISPLAY_CONFIGURED_MODES;
}

/* VM service 25C56 arm64e 0x100162cbc: objc_alloc(PGDisplayMode); x2 = (w & 0xffff) | (h << 16);
 * d0 = 0x404e000000000000 (60.0); initWithSizeInPixels:refreshRateInHz:; arrayWithObjects:count: with
 * w3 = 1; setModeList: (0x100162d2c). The same at 0x1001641bc-0x10016422c. setSupportsEDR:/
 * setSupports10bpc: YES follow only for an HDR display (not described by display-ppi): flags 0. */
uint32_t pvg_display_vz_modes(uint32_t xres, uint32_t yres, qmu_display_mode *modes)
{
    memset(modes, 0, sizeof(*modes));
    modes[0].width = xres;
    modes[0].height = yres;
    modes[0].refresh_hz = 60.0;
    modes[0].flags = 0;
    return 1;
}

uint32_t pvg_display_session_modes(uint32_t xres, uint32_t yres, uint32_t ppi, qmu_display_mode *modes)
{
    return ppi ? pvg_display_vz_modes(xres, yres, modes) : pvg_display_configured_modes(xres, yres, modes);
}

/* serial 1, no origin, scale 0: what QMetal's default and the UI path use */
static void pvg_display_settings_base(qmu_display_settings *settings)
{
    memset(settings, 0, sizeof(*settings));
    settings->serial_num = 1;
    settings->origin_x = 0xffff;
    settings->origin_y = 0xffff;
    settings->scale_factor = 0;
}

static bool pvg_display_settings_at_ppi(uint32_t width, uint32_t height, uint32_t ppi,
                                        qmu_display_settings *settings)
{
    float w, h;

    if (!pvg_display_mm_at_ppi(width, ppi, &w) || !pvg_display_mm_at_ppi(height, ppi, &h)) {
        return false;
    }
    pvg_display_settings_base(settings);
    settings->size_mm_width = w;
    settings->size_mm_height = h;
    return true;
}

int pvg_display_configured_install(uint32_t xres, uint32_t yres, uint32_t ppi,
                                   qmu_display_mode *modes, uint32_t *count,
                                   qmu_display_settings *settings)
{
    *count = 0;
    if (!ppi) {
        return 0;
    }
    if (!pvg_display_settings_at_ppi(xres, yres, ppi, settings)) {
        return -ERANGE;
    }
    *count = pvg_display_vz_modes(xres, yres, modes);
    return 1;
}

bool pvg_ui_info_mode_list(const qdp_ui_info *req, uint32_t ppi, qmu_display_mode *mode,
                           qmu_display_settings *settings)
{
    const bool mm_given = req->width_mm && req->height_mm;

    memset(mode, 0, sizeof(*mode));
    mode->width = req->width;
    mode->height = req->height;
    mode->refresh_hz = req->refresh_mhz / 1000.0;
    mode->flags = 0;
    if (!mm_given && ppi) {
        return pvg_display_settings_at_ppi(req->width, req->height, ppi, settings);
    }
    pvg_display_settings_base(settings);
    settings->size_mm_width = mm_given ? (float)req->width_mm : (float)req->width / 4.8f;
    settings->size_mm_height = mm_given ? (float)req->height_mm : (float)req->height / 4.8f;
    return true;
}
