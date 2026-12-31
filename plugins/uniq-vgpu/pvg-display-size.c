/*
 * uniq-vgpu plugin: the display's mode lists and its physical size
 * (D-ARM64-DISPLAY-PHYSICAL-SIZE); see pvg-display-size.h.
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include "pvg-display-size.h"
#include <errno.h>
#include <math.h>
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

bool pvg_display_hz_parse(const char *v, double *hz)
{
    uint32_t n;

    if (!pvg_display_ppi_parse(v, &n) || n < PVG_DISPLAY_HZ_MIN || n > PVG_DISPLAY_HZ_MAX) {
        return false;
    }
    *hz = n;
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

uint32_t pvg_display_configured_modes(uint32_t xres, uint32_t yres, double hz, qmu_display_mode *modes)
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
        modes[i].refresh_hz = hz;
        modes[i].flags = 0;
    }
    return PVG_DISPLAY_CONFIGURED_MODES;
}

/* VM service 25C56 arm64e 0x100162cbc: objc_alloc(PGDisplayMode); x2 = (w & 0xffff) | (h << 16);
 * d0 = 0x404e000000000000 (60.0); initWithSizeInPixels:refreshRateInHz:; arrayWithObjects:count: with
 * w3 = 1; setModeList: (0x100162d2c). The same at 0x1001641bc-0x10016422c. setSupportsEDR:/
 * setSupports10bpc: YES follow only for an HDR display (not described by display-ppi): flags 0.
 * DISPLAY-RATES-01: hz is 60.0 as VZ's unless the display behind it is known to be faster (pvg-display-size.h). */
uint32_t pvg_display_vz_modes(uint32_t xres, uint32_t yres, double hz, qmu_display_mode *modes)
{
    memset(modes, 0, sizeof(*modes));
    modes[0].width = xres;
    modes[0].height = yres;
    modes[0].refresh_hz = hz;
    modes[0].flags = 0;
    return 1;
}

uint32_t pvg_display_session_modes(uint32_t xres, uint32_t yres, uint32_t ppi, double hz, qmu_display_mode *modes)
{
    return ppi ? pvg_display_vz_modes(xres, yres, hz, modes) : pvg_display_configured_modes(xres, yres, hz, modes);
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

int pvg_display_configured_install(uint32_t xres, uint32_t yres, uint32_t ppi, double hz,
                                   qmu_display_mode *modes, uint32_t *count,
                                   qmu_display_settings *settings)
{
    *count = 0;
    if (!ppi) {
        if (hz == PVG_DISPLAY_HZ_DEFAULT) {
            return 0;
        }
        /* DISPLAY-RATES-01: QMetal's own configured list has no rate field (60 << 16): the same list at hz, with the
         * size QMetal's default states */
        pvg_display_settings_base(settings);
        settings->size_mm_width = 400.0f;
        settings->size_mm_height = 300.0f;
        *count = pvg_display_configured_modes(xres, yres, hz, modes);
        return 1;
    }
    if (!pvg_display_settings_at_ppi(xres, yres, ppi, settings)) {
        return -ERANGE;
    }
    *count = pvg_display_vz_modes(xres, yres, hz, modes);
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

/* X86-SCALED-MODES-01: the distinct widths of Tahoe 25C56 IOGraphicsProperties.plist "scale-resolutions-4k" (sha256
 * edca76be31a62aa0375c26b9fe41ef5f428d188922553771e33719a11d87df80), from its width-only entries and its
 * width-with-height-0 entries (flags 9). The plist's own WxH entries are left out (pvg-display-size.h). */
static const uint32_t pvg_scale_resolutions_4k_widths[] = {
    640, 800, 1024, 1280, 1344, 1440, 1600, 1680, 1920, 2048, 2304, 2560, 3008, 3200, 3360, 3840, 4096, 4608, 5120,
    6016, 6400, 6720,
};

uint32_t pvg_display_x86_scaled_modes(qmu_display_mode *modes)
{
    const uint32_t pw = modes[0].width, ph = modes[0].height;
    const uint32_t mhz = (uint32_t)(modes[0].refresh_hz * 1000.0 + 0.5);
    const size_t nw = sizeof(pvg_scale_resolutions_4k_widths) / sizeof(pvg_scale_resolutions_4k_widths[0]);
    uint32_t n = 1;

    if (!pw || !ph) {
        return 1;
    }
    const float aspect = (float)pw / (float)ph;   /* CoreDisplay's nativeAspect (float) */
    for (size_t i = nw; i-- > 0 && n < QMU_DISPLAY_MODE_LIST_MAX;) {
        const uint32_t w = pvg_scale_resolutions_4k_widths[i];
        const uint32_t h = (uint32_t)((float)w / aspect);
        bool seen = false;

        if (w >= pw || w < 640 || h < 480) {
            continue;
        }
        for (uint32_t j = 0; j < n && !seen; j++) {
            seen = modes[j].width == w && modes[j].height == h;
        }
        if (seen || pvg_display_mode_refusal(w, h, mhz)) {
            continue;
        }
        modes[n++] = (qmu_display_mode){ w, h, modes[0].refresh_hz, 0 };
    }
    return n;
}

uint32_t pvg_ui_info_mode_list_for_guest(const qdp_ui_info *req, uint32_t ppi, bool x86_scaled, qmu_display_mode *modes,
                                         qmu_display_settings *settings)
{
    if (!pvg_ui_info_mode_list(req, ppi, &modes[0], settings)) {
        return 0;
    }
    return x86_scaled ? pvg_display_x86_scaled_modes(modes) : 1;
}

/* num / den to the nearest integer, halves up (as qdev-host kms-sink.c scale_round) */
static int32_t pvg_div_round(int64_t num, uint32_t den)
{
    int64_t n = 2 * num + den, d = 2 * (int64_t)den;

    return (int32_t)(n >= 0 ? n / d : -((-n + d - 1) / d));
}

void pvg_display_mode_point_to_scanout(uint32_t mode_w, uint32_t mode_h, uint32_t scan_w, uint32_t scan_h,
                                       int32_t *x, int32_t *y)
{
    uint32_t fit_w, fit_h;
    int64_t x0, y0;

    if (!mode_w || !mode_h || !scan_w || !scan_h || (mode_w == scan_w && mode_h == scan_h)) {
        return;
    }
    /* the scanout's aspect-fit, centred rectangle in the mode (qdev-host kms-sink.c aspect_fit) */
    if ((uint64_t)scan_w * mode_h <= (uint64_t)scan_h * mode_w) {   /* as tall or taller: full height */
        fit_h = mode_h;
        fit_w = (uint32_t)(((uint64_t)scan_w * mode_h * 2 + scan_h) / (2 * (uint64_t)scan_h));
    } else {                                                        /* wider: full width */
        fit_w = mode_w;
        fit_h = (uint32_t)(((uint64_t)scan_h * mode_w * 2 + scan_w) / (2 * (uint64_t)scan_w));
    }
    fit_w = fit_w < 1 ? 1 : fit_w > mode_w ? mode_w : fit_w;
    fit_h = fit_h < 1 ? 1 : fit_h > mode_h ? mode_h : fit_h;
    x0 = (int64_t)(mode_w - fit_w) / 2;
    y0 = (int64_t)(mode_h - fit_h) / 2;
    *x = pvg_div_round(((int64_t)*x - x0) * scan_w, fit_w);
    *y = pvg_div_round(((int64_t)*y - y0) * scan_h, fit_h);
}

int pvg_display_slot_attach(const qdp_display_attach *a, uint32_t port, qmu_display_mode *modes,
                            qmu_display_descriptor *desc)
{
    if (!a || a->size < sizeof(qdp_display_attach) || !a->modes || a->nmodes == 0 || a->nmodes > QDP_DISPLAY_MODES_MAX) {
        return -EINVAL;
    }
    for (uint32_t i = 0; i < a->nmodes; i++) {
        const qdp_display_mode *m = &a->modes[i];
        /* L118 U6a R2 (QMAC 20261207T181846Z item 4): what QMetal's mode list takes (display_mode_list_input): a finite
         * refresh whose 16.16 value floor(Hz * 65536 + 0.5) is at most 2147483647; checked before anything changes */
        if (m->width < 1 || m->width > 0xffff || m->height < 1 || m->height > 0xffff || !isfinite(m->refresh_hz) ||
            !(m->refresh_hz > 0.0) || floor(m->refresh_hz * 65536.0 + 0.5) > 2147483647.0) {
            return -EINVAL;
        }
        modes[i] = (qmu_display_mode){ m->width, m->height, m->refresh_hz, 0 };
    }
    memset(desc, 0, sizeof(*desc));
    desc->struct_size = sizeof(*desc);
    /* L118 U6a R2 (item 3): a qdp v5 request carries no origin: none (0xffff,0xffff), as QMetal's declared default and
     * this plugin's primary display (pvg_display_settings_base) */
    desc->settings.origin_x = 0xffff;
    desc->settings.origin_y = 0xffff;
    desc->settings.serial_num = a->has_serial ? a->serial : 1 + port;
    desc->settings.size_mm_width = a->width_mm && a->height_mm ? (float)a->width_mm : 400.0f;
    desc->settings.size_mm_height = a->width_mm && a->height_mm ? (float)a->height_mm : 300.0f;
    memcpy(desc->name, a->name, sizeof(desc->name));
    desc->name[sizeof(desc->name) - 1] = 0;
    return 0;
}

const char *pvg_display_mode_refusal(uint32_t w, uint32_t h, uint32_t refresh_mhz)
{
    uint64_t refresh16;
    unsigned __int128 clock;

    if (!w || !h || w > 16384 || h > 16384) {
        return "a side outside 1..16384";
    }
    if ((uint64_t)w * h > 16777216ull) {
        return "more than 16777216 pixels (64 MiB framebuffer)";
    }
    /* testUpdateModeList: floor(Hz * 65536 + 0.5); 128 bits: any u32 mHz */
    refresh16 = ((uint64_t)refresh_mhz * 65536u + 500u) / 1000u;
    clock = (((unsigned __int128)h + 10000) * ((uint64_t)w + 10000) * refresh16 + 0x270fffffu) / 0x27100000u;
    if (clock > 0x1000000u) {
        return "pixel clock above the guest EDID limit";
    }
    if (refresh_mhz < PVG_DISPLAY_HZ_MIN * 1000u || refresh_mhz > PVG_DISPLAY_HZ_MAX * 1000u) {
        return "a refresh rate outside 60..200 Hz";
    }
    return NULL;
}

/* DISPLAY-RATES-01: what a listed rate is offered as for w x h (pvg-display-size.h) */
static double pvg_display_offered_hz(uint32_t w, uint32_t h, double hz)
{
    if (!isfinite(hz) || hz <= PVG_DISPLAY_HZ_60_BELOW || hz > PVG_DISPLAY_HZ_MAX ||
        pvg_display_mode_refusal(w, h, (uint32_t)(hz * 1000.0 + 0.5))) {
        return PVG_DISPLAY_HZ_DEFAULT;
    }
    return hz;
}

/* the fastest rate the list offers for w x h; 0 when it has no such size */
static double pvg_display_size_hz(const qdp_display_attach *a, uint32_t w, uint32_t h)
{
    double best = 0.0;

    for (uint32_t i = 0; i < a->nmodes; i++) {
        if (a->modes[i].width == w && a->modes[i].height == h) {
            const double hz = pvg_display_offered_hz(w, h, a->modes[i].refresh_hz);
            best = hz > best ? hz : best;
        }
    }
    return best;
}

static bool pvg_display_attach_valid(const qdp_display_attach *a)
{
    return a && a->size >= sizeof(qdp_display_attach) && a->modes && a->nmodes != 0 && a->nmodes <= QDP_DISPLAY_MODES_MAX;
}

int pvg_display_panel_hz(const qdp_display_attach *a, uint32_t w, uint32_t h, double *hz)
{
    if (!pvg_display_attach_valid(a)) {
        return -EINVAL;
    }
    *hz = pvg_display_size_hz(a, w, h);
    if (*hz == 0.0) {
        *hz = pvg_display_offered_hz(w, h, a->modes[0].refresh_hz);
    }
    return 0;
}

int pvg_display_panel_listed_mode(const qdp_display_attach *a, uint32_t w, uint32_t h, qdp_display_mode *m)
{
    bool exact = false;

    if (!pvg_display_attach_valid(a)) {
        return -EINVAL;
    }
    *m = a->modes[0];
    for (uint32_t i = 0; i < a->nmodes; i++) {
        if (a->modes[i].width == w && a->modes[i].height == h && (!exact || a->modes[i].refresh_hz > m->refresh_hz)) {
            *m = a->modes[i];
            exact = true;
        }
    }
    return 0;
}

int pvg_display_panel_modes(const qdp_display_attach *a, qmu_display_mode *modes, uint32_t *count,
                            qmu_display_settings *settings, uint32_t *dropped)
{
    uint32_t n = 0, out = 0;

    *count = 0;
    *dropped = 0;
    if (!pvg_display_attach_valid(a)) {
        return -EINVAL;
    }
    for (uint32_t i = 0; i < a->nmodes && n < QMU_DISPLAY_MODE_LIST_MAX; i++) {
        const uint32_t w = a->modes[i].width, h = a->modes[i].height;
        bool seen = false;

        for (uint32_t j = 0; j < n && !seen; j++) {
            seen = modes[j].width == w && modes[j].height == h;
        }
        if (seen) {
            continue;
        }
        if (pvg_display_mode_refusal(w, h, 60000)) {
            out++;
            continue;
        }
        modes[n++] = (qmu_display_mode){ w, h, pvg_display_size_hz(a, w, h), 0 };
    }
    *dropped = out;
    if (!n) {
        return -EINVAL;
    }
    pvg_display_settings_base(settings);
    if (a->width_mm && a->height_mm) {
        settings->size_mm_width = (float)a->width_mm;
        settings->size_mm_height = (float)a->height_mm;
    } else {
        settings->size_mm_width = (float)modes[0].width / 4.8f;
        settings->size_mm_height = (float)modes[0].height / 4.8f;
    }
    *count = n;
    return 0;
}
