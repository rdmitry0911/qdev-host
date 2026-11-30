/*
 * uniq-vgpu plugin: the display's mode lists and its physical size
 * (D-ARM64-DISPLAY-PHYSICAL-SIZE); see pvg-display-size.h.
 *
 * RED state: today's behaviour, extracted unchanged from uniq-vgpu.c. There
 * is no display-ppi (the argument is refused as unknown), a new Session gets
 * nothing beyond qmu_extended_config, and a UI request without mm gets the
 * provisional 4.8 px/mm.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "pvg-display-size.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

bool pvg_display_ppi_parse(const char *v, uint32_t *ppi)
{
    (void)v;
    (void)ppi;
    return false;
}

bool pvg_display_mm_at_ppi(uint32_t px, uint32_t ppi, float *mm)
{
    (void)px;
    (void)ppi;
    (void)mm;
    return false;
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

int pvg_display_configured_install(uint32_t xres, uint32_t yres, uint32_t ppi,
                                   qmu_display_mode *modes, uint32_t *count,
                                   qmu_display_settings *settings)
{
    (void)xres;
    (void)yres;
    (void)ppi;
    (void)modes;
    (void)settings;
    *count = 0;
    return 0;
}

bool pvg_ui_info_mode_list(const qdp_ui_info *req, uint32_t ppi, qmu_display_mode *mode,
                           qmu_display_settings *settings)
{
    const bool mm_given = req->width_mm && req->height_mm;

    (void)ppi;
    memset(mode, 0, sizeof(*mode));
    memset(settings, 0, sizeof(*settings));
    mode->width = req->width;
    mode->height = req->height;
    mode->refresh_hz = req->refresh_mhz / 1000.0;
    mode->flags = 0;
    settings->serial_num = 1;
    settings->size_mm_width = mm_given ? (float)req->width_mm : (float)req->width / 4.8f;
    settings->size_mm_height = mm_given ? (float)req->height_mm : (float)req->height / 4.8f;
    settings->origin_x = 0xffff;
    settings->origin_y = 0xffff;
    settings->scale_factor = 0;
    return true;
}
