/* panel-modes: the guest list of a DRM connector (L130 PANEL-MODES-01).
 *
 * One rule for every monitor qdev-host hands to a guest: the --kms panel of the primary display (kms-sink.c's probe,
 * qdev-host.c's display_attach(0)) and an extra monitor of a display slot (disp-follow.c, U4).  Transferred unchanged
 * from disp-follow.c (U4), which took it from the UD2-W7H kms-bind provider (qdev-host 61b532e):
 *   - refresh = clock * 1000 / (htotal * vtotal), x2 interlace, x1/2 doublescan, /vscan (vrefresh without totals);
 *   - the list: no interlaced or doublescan mode, the connector's DRM_MODE_TYPE_PREFERRED mode first, then the
 *     connector's order, (w, h, floor(Hz * 65536 + 0.5)) duplicates dropped, at most PANEL_MODES_MAX
 *     (QMU_DISPLAY_MODE_LIST_MAX, qdp.h QDP_DISPLAY_MODES_MAX);
 *   - the physical size: the connector's mmWidth x mmHeight; from the EDID (EDID 1.4, at least 128 bytes) the ID
 *     serial number (bytes 12..15, little-endian) and the product name (display descriptor tag 0xFC, up to 13 bytes,
 *     ended by 0x0A, trailing spaces dropped).
 * What a guest port then makes of the list (e.g. port 0: each size once, at the panel's fastest rate for it) is the plugin's.
 * Header only, no GLib and no qdp.h: shared by qdev-host, qdev-disp and their native tests.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PANEL_MODES_H
#define PANEL_MODES_H
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <xf86drmMode.h>

#define PANEL_MODES_MAX 128

typedef struct { uint32_t w, h; double hz; } panel_mode_t;
typedef struct panel_list {
    uint32_t n;                          /* 0: no mode (no connector, or one without modes) */
    panel_mode_t modes[PANEL_MODES_MAX]; /* the preferred mode first */
    uint32_t mm_w, mm_h;                 /* 0 x 0: unknown */
    bool edid;                           /* the EDID was read: serial and name below */
    uint32_t serial;
    char name[14];                       /* NUL-terminated; "" = none */
} panel_list_t;

static inline double panel_mode_hz(const drmModeModeInfo *m)
{
    if (!m->htotal || !m->vtotal) return m->vrefresh;
    double num = m->clock * 1000.0, den = (double)m->htotal * m->vtotal;
    if (m->flags & DRM_MODE_FLAG_INTERLACE) num *= 2;
    if (m->flags & DRM_MODE_FLAG_DBLSCAN) den *= 2;
    if (m->vscan > 1) den *= m->vscan;
    return num / den;
}

static inline void panel_list_edid(panel_list_t *p, const uint8_t *e, uint32_t len)
{
    if (!e || len < 128) return;
    p->edid = true;
    p->serial = (uint32_t)e[12] | (uint32_t)e[13] << 8 | (uint32_t)e[14] << 16 | (uint32_t)e[15] << 24;
    for (int d = 0; d < 4; d++) {
        const uint8_t *q = e + 54 + 18 * d;
        if (q[0] || q[1] || q[3] != 0xFC) continue;
        int n = 0;
        for (int i = 5; i < 18 && q[i] != 0x0A && n < (int)sizeof(p->name) - 1; i++) p->name[n++] = (char)q[i];
        while (n > 0 && p->name[n - 1] == ' ') n--;
        p->name[n] = 0;
        break;
    }
}

static inline void panel_list_modes(panel_list_t *p, const drmModeConnector *c)
{
    int pref = -1;
    for (int i = 0; i < c->count_modes && pref < 0; i++)
        if ((c->modes[i].type & DRM_MODE_TYPE_PREFERRED) &&
            !(c->modes[i].flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN))) pref = i;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < c->count_modes && p->n < PANEL_MODES_MAX; i++) {
            const drmModeModeInfo *m = &c->modes[i];
            if ((pass == 0) != (i == pref)) continue;
            if (m->flags & (DRM_MODE_FLAG_INTERLACE | DRM_MODE_FLAG_DBLSCAN)) continue;
            double hz = panel_mode_hz(m);
            uint32_t q = (uint32_t)floor(hz * 65536.0 + 0.5);
            bool dup = false;
            for (uint32_t j = 0; j < p->n && !dup; j++)
                dup = p->modes[j].w == m->hdisplay && p->modes[j].h == m->vdisplay &&
                      (uint32_t)floor(p->modes[j].hz * 65536.0 + 0.5) == q;
            if (!dup) p->modes[p->n++] = (panel_mode_t){ m->hdisplay, m->vdisplay, hz };
        }
}

/* The whole record: cleared, then the connector's modes and size (c may be NULL: none) and the EDID's fields. */
static inline void panel_list_from_connector(panel_list_t *p, const drmModeConnector *c, const uint8_t *edid,
                                             uint32_t edid_len)
{
    memset(p, 0, sizeof(*p));
    if (c && c->modes) {
        panel_list_modes(p, c);
        p->mm_w = c->mmWidth;
        p->mm_h = c->mmHeight;
    }
    panel_list_edid(p, edid, edid_len);
}
#endif
