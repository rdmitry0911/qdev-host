/* panel-modes-test - L130 PANEL-MODES-01: the guest list of a DRM connector (panel-modes.h), as the --kms panel's probe
 * (kms-sink.c) and the per-connector display process (disp-follow.c) build it.
 *
 * Contract sources (the oracle; not derived from panel-modes.h):
 *   - the rule disp-follow.c transferred from the UD2-W7H kms-bind provider (qdev-host 61b532e) and that DF-01..
 *     (tools/disp-follow-test.c) hold: refresh = clock * 1000 / (htotal * vtotal), x2 interlace, x1/2 doublescan,
 *     /vscan; no interlaced or doublescan mode; the connector's DRM_MODE_TYPE_PREFERRED mode first, then the
 *     connector's order; (w, h, floor(Hz * 65536 + 0.5)) duplicates dropped; at most 128 (QMU_DISPLAY_MODE_LIST_MAX);
 *   - EDID 1.4 (VESA E-EDID): the ID serial number at bytes 12..15 little-endian, display descriptors at 54 + 18 k
 *     (k 0..3), the product name descriptor tag 0xFC with up to 13 bytes, ended by 0x0A and padded with spaces;
 *   - the physical size: the connector's mmWidth x mmHeight (drm_connector.c: from the EDID's size).
 * No DRM device: synthetic connector records. */
#include "panel-modes.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL %s:%d: ", __FILE__, __LINE__); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)

/* a CEA/VESA timing: hdisplay vdisplay htotal vtotal clock(kHz) */
static drmModeModeInfo mode(uint16_t w, uint16_t h, uint16_t ht, uint16_t vt, uint32_t clk, uint32_t type, uint32_t flags)
{
    drmModeModeInfo m;
    memset(&m, 0, sizeof(m));
    m.hdisplay = w; m.vdisplay = h; m.htotal = ht; m.vtotal = vt; m.clock = clk; m.type = type; m.flags = flags;
    m.vrefresh = (uint32_t)((clk * 1000.0) / ((double)ht * vt) + 0.5);
    snprintf(m.name, sizeof(m.name), "%ux%u", w, h);
    return m;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    /* a DP monitor modelled on the owner's DP-2 (preferred 3840x2160@30, not first in the list) */
    drmModeModeInfo m[] = {
        mode(3840, 2160, 4400, 2250, 594000, DRM_MODE_TYPE_DRIVER, 0),                          /* 60 Hz */
        mode(3840, 2160, 4400, 2250, 297000, DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED, 0), /* 30 Hz, preferred */
        mode(2560, 1440, 2720, 1481, 241500, DRM_MODE_TYPE_DRIVER, 0),                          /* 59.951 Hz */
        mode(1920, 1080, 2200, 1125, 148500, DRM_MODE_TYPE_DRIVER, 0),                          /* 60 Hz */
        mode(1920, 1080, 2200, 1125, 148352, DRM_MODE_TYPE_DRIVER, 0),                          /* 59.94 Hz */
        mode(1920, 1080, 2200, 1125, 148500, DRM_MODE_TYPE_DRIVER, 0),                          /* exact duplicate */
        mode(1920, 1080, 2200, 1125, 74250, DRM_MODE_TYPE_DRIVER, DRM_MODE_FLAG_INTERLACE),     /* 1080i: dropped */
        mode(320, 200, 400, 262, 12588, DRM_MODE_TYPE_DRIVER, DRM_MODE_FLAG_DBLSCAN),            /* doublescan: dropped */
        mode(720, 480, 858, 525, 27000, DRM_MODE_TYPE_DRIVER, 0),                               /* 59.94 Hz */
    };
    drmModeConnector c;
    memset(&c, 0, sizeof(c));
    c.connection = DRM_MODE_CONNECTED;
    c.count_modes = (int)(sizeof(m) / sizeof(m[0]));
    c.modes = m;
    c.mmWidth = 600; c.mmHeight = 340;

    uint8_t edid[256];
    memset(edid, 0, sizeof(edid));
    static const uint8_t hdr[8] = { 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00 };
    memcpy(edid, hdr, 8);
    edid[12] = 0x04; edid[13] = 0x03; edid[14] = 0x02; edid[15] = 0x01;   /* serial 0x01020304 = 16909060 */
    /* descriptor 0: a detailed timing (pixel clock != 0); descriptor 1: the name "DELL U2720Q" */
    edid[54] = 0x01; edid[55] = 0x1d;
    uint8_t *d = edid + 54 + 18;
    d[3] = 0xFC;
    memcpy(d + 5, "DELL U2720Q\n ", 13);

    panel_list_t p;
    panel_list_from_connector(&p, &c, edid, 256);
    CHECK(p.n == 6, "PL-01 %u guest modes (want 6: 9 minus an exact duplicate, the interlaced and the doublescan)", p.n);
    CHECK(p.modes[0].w == 3840 && p.modes[0].h == 2160 && fabs(p.modes[0].hz - 30.0) < 1e-9,
          "PL-01 the preferred mode first: %ux%u@%.6f", p.modes[0].w, p.modes[0].h, p.modes[0].hz);
    CHECK(p.n == 6 && p.modes[1].w == 3840 && fabs(p.modes[1].hz - 60.0) < 1e-9 && p.modes[2].w == 2560 &&
          fabs(p.modes[2].hz - 241500000.0 / (2720.0 * 1481.0)) < 1e-9 && p.modes[3].w == 1920 &&
          fabs(p.modes[3].hz - 60.0) < 1e-9 && p.modes[4].w == 1920 && fabs(p.modes[4].hz - 148352000.0 / (2200.0 * 1125.0)) < 1e-9 &&
          p.modes[5].w == 720 && p.modes[5].h == 480,
          "PL-01 then the connector's order: %ux%u@%.3f %ux%u@%.3f %ux%u@%.3f %ux%u@%.3f %ux%u@%.3f", p.modes[1].w,
          p.modes[1].h, p.modes[1].hz, p.modes[2].w, p.modes[2].h, p.modes[2].hz, p.modes[3].w, p.modes[3].h,
          p.modes[3].hz, p.modes[4].w, p.modes[4].h, p.modes[4].hz, p.modes[5].w, p.modes[5].h, p.modes[5].hz);
    CHECK(p.mm_w == 600 && p.mm_h == 340, "PL-02 physical size %ux%u mm", p.mm_w, p.mm_h);
    CHECK(p.edid && p.serial == 16909060u && !strcmp(p.name, "DELL U2720Q"), "PL-03 EDID serial %u, name '%s'",
          p.serial, p.name);

    /* no EDID, no size, no preferred mode: the connector's order, nothing else */
    drmModeConnector b = c;
    b.mmWidth = 0; b.mmHeight = 0;
    drmModeModeInfo nm[2] = { mode(1280, 1024, 1688, 1066, 108000, DRM_MODE_TYPE_DRIVER, 0),
                              mode(1024, 768, 1344, 806, 65000, DRM_MODE_TYPE_DRIVER, 0) };
    b.modes = nm; b.count_modes = 2;
    panel_list_from_connector(&p, &b, NULL, 0);
    CHECK(p.n == 2 && p.modes[0].w == 1280 && p.modes[1].w == 1024 && !p.edid && p.name[0] == 0 && p.mm_w == 0,
          "PL-04 without EDID or size: %u modes, first %ux%u, edid %d, name '%s', %ux%u mm", p.n, p.modes[0].w,
          p.modes[0].h, p.edid, p.name, p.mm_w, p.mm_h);
    uint8_t short_edid[100];
    memset(short_edid, 0xAA, sizeof(short_edid));
    panel_list_from_connector(&p, &b, short_edid, sizeof(short_edid));
    CHECK(!p.edid && p.name[0] == 0, "PL-04 an EDID shorter than 128 bytes gives no serial or name");

    /* more than 128 distinct modes: the first 128 */
    static drmModeModeInfo many[140];
    for (int i = 0; i < 140; i++) many[i] = mode((uint16_t)(4000 - i), 1000, 4400, 1100, 290400, DRM_MODE_TYPE_DRIVER, 0);
    drmModeConnector mc = c;
    mc.modes = many; mc.count_modes = 140;
    panel_list_from_connector(&p, &mc, NULL, 0);
    CHECK(p.n == PANEL_MODES_MAX && PANEL_MODES_MAX == 128 && p.modes[127].w == 3873, "PL-05 140 modes: %u kept, the last "
          "%ux%u", p.n, p.modes[p.n - 1].w, p.modes[p.n - 1].h);

    /* a disconnected connector or none: an empty list */
    drmModeConnector none;
    memset(&none, 0, sizeof(none));
    panel_list_from_connector(&p, &none, NULL, 0);
    CHECK(p.n == 0, "PL-06 a connector without modes: an empty list (%u)", p.n);
    panel_list_from_connector(&p, NULL, edid, 256);
    CHECK(p.n == 0 && p.edid, "PL-06 no connector record: no modes (%u), the EDID fields still read", p.n);

    printf("SUMMARY panel-modes-test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
