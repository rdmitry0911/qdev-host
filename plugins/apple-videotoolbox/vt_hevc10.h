/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * vt_hevc10.h - whether a guest is given hardware HEVC Main 10 (D-GVA-HEVC10-AUTO; plugin `hevc10=0|1|auto`).
 *
 * The x86_64 VideoToolbox framework's synchronous waits expire at once (Apple bug; apple-virgl
 * analysis/20261123-D-GVA-AERIAL-HEVC10.md section 4.2), so a client that decodes synchronously, the aerial wallpaper
 * among them, gets no picture from a hardware decoder and does not come back to the software one: it stays black.
 * PVGPluginFix repairs the wait in the guest, per macOS build (its VTWAIT rows: 25C56 since 1.5.0, 25E253 and 25G342
 * since 1.5.1). Refused at dsta,
 * Main 10 is decoded in software by the guest and plays.
 *
 * auto (the default): Main 10 is given to a guest whose build is one of those rows AND has been seen decoding
 * synchronously with it (the list below), as long as no wait of this device's guest expired early. A build that is
 * not in the list, or that the guest did not name, is refused. Not visible to the host in advance: a listed build
 * without the guest fix; the first wait that expires early ends the admission until the guest resets the device.
 */
#ifndef VT_HEVC10_H
#define VT_HEVC10_H

#include <string.h>

enum { VT_HEVC10_OFF = 0, VT_HEVC10_ON = 1, VT_HEVC10_AUTO = 2 };

/* The mode when the plugin args do not say. */
#ifndef VT_HEVC10_DEFAULT
#define VT_HEVC10_DEFAULT VT_HEVC10_AUTO
#endif

typedef struct vt_hevc10 {
    int mode;           /* VT_HEVC10_* */
    int broken;         /* a synchronous wait of this guest expired early */
} vt_hevc10;

/* macOS 26.2, 26.4.1, 26.7.3: synchronous probe 6 of 6 and the aerial lit with PVGPluginFix 1.5.1 and hevc10=1
 * (apple-virgl evidence/runs/pvgfix151-clones-20261123/RECEIPT.txt; 25C56: the warm guests). Kept by hand: a VTWAIT
 * row says that the repair exists, not that a guest was seen with it. test_hevc10_builds.c checks the one direction
 * that must hold: each build here has a row. */
static const char *const vt_hevc10_builds[] = { "25C56", "25E253", "25G342" };

/* `hevc10=` of the plugin args: 0, 1 or auto; anything else is off (as an unknown value was before). */
static inline int vt_hevc10_mode(const char *args)
{
    const char *q = args ? strstr(args, "hevc10=") : NULL;
    if (!q) return VT_HEVC10_DEFAULT;
    q += strlen("hevc10=");
    return *q == '1' ? VT_HEVC10_ON : strncmp(q, "auto", 4) == 0 ? VT_HEVC10_AUTO : VT_HEVC10_OFF;
}

/* 1: this guest may open Main 10 decoders. `build` is VTGuestBuildVersion, "" or NULL when the guest named none. */
static inline int vt_hevc10_admit(const vt_hevc10 *h, const char *build)
{
    if (h->mode != VT_HEVC10_AUTO) return h->mode == VT_HEVC10_ON;
    if (h->broken || !build) return 0;
    for (unsigned i = 0; i < sizeof vt_hevc10_builds / sizeof vt_hevc10_builds[0]; i++)
        if (strcmp(build, vt_hevc10_builds[i]) == 0) return 1;
    return 0;
}

#endif /* VT_HEVC10_H */
