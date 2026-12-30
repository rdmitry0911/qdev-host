/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_hevc10_builds.c - every macOS build that is given hardware HEVC Main 10 by default (vt_hevc10.h) has a VTWAIT
 * row in PVGPluginFix, i.e. the guest fix repairs the synchronous wait on it.
 *
 * The rows are compiled in from apple-virgl (guest-plugins/PVGPluginFix/pvgc/vtwait_page.h, VTWAIT_DIR in the
 * Makefile). Without that checkout nothing is compared: exit 77, "not run". A row without an entry in the list is no
 * error: it may not have been seen in a guest yet.
 */
#include <stdio.h>
#include <string.h>
#include "vt_hevc10.h"
#ifdef HAVE_VTWAIT_ROWS
#include <stdint.h>
#include "vtwait_page.h"
#endif

int main(void)
{
#ifndef HAVE_VTWAIT_ROWS
    printf("HEVC10-BUILDS not run: no apple-virgl checkout with vtwait_page.h (VTWAIT_DIR)\n");
    return 77;
#else
    int bad = 0;
    for (unsigned i = 0; i < sizeof vt_hevc10_builds / sizeof vt_hevc10_builds[0]; i++) {
        const char *b = vt_hevc10_builds[i];
        size_t n = strlen(b);
        int row = 0;
        for (unsigned k = 0; k < VTWAIT_NBUILDS; k++)       /* row names: "<build> <cache variant>" */
            row |= strncmp(vtwait_builds[k].name, b, n) == 0 && vtwait_builds[k].name[n] == ' ';
        if (!row) { printf("FAIL: %s is in vt_hevc10_builds but has no VTWAIT row\n", b); bad++; }
    }
    if (!bad) printf("OK HEVC10-BUILDS: each listed build has a VTWAIT row\n");
    return bad != 0;
#endif
}
