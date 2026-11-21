/* test_vt_land.c - the pure landing rules (vt_land.h): bytes per sample by the
 * frame / lent-surface format pair, row sizes, and the mapping-id resolve route
 * (GVA cycle 3: 10-bit 'x420' pools; a missed bridge id never becomes a GPA). */
#include <stdio.h>
#include "vt_land.h"

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    /* LAND-FMT-01: NV12 into the 8-bit pools (and the legacy unknown format) */
    CHECK(vt_land_bpp(VTPV_PIXFMT_NV12, VTPV_CV_420V) == 1, "NV12 -> 420v");
    CHECK(vt_land_bpp(VTPV_PIXFMT_NV12, VTPV_CV_420F) == 1, "NV12 -> 420f");
    CHECK(vt_land_bpp(VTPV_PIXFMT_NV12, 0) == 1, "NV12 -> legacy unknown");
    /* LAND-FMT-02: P010 into the 10-bit pools, two bytes a sample */
    CHECK(vt_land_bpp(VTPV_PIXFMT_P010, VTPV_CV_X420) == 2, "P010 -> x420");
    CHECK(vt_land_bpp(VTPV_PIXFMT_P010, VTPV_CV_XF20) == 2, "P010 -> xf20");
    /* LAND-FMT-03: mismatches fail (no lossy or misread landing) */
    CHECK(vt_land_bpp(VTPV_PIXFMT_P010, VTPV_CV_420V) == -1, "P010 -> 420v refused");
    CHECK(vt_land_bpp(VTPV_PIXFMT_P010, 0) == -1, "P010 -> unknown refused");
    CHECK(vt_land_bpp(VTPV_PIXFMT_NV12, VTPV_CV_X420) == -1, "NV12 -> x420 refused");
    CHECK(vt_land_bpp(VTPV_PIXFMT_NV12, 0x42475241u /* 'BGRA' */) == -1, "NV12 -> BGRA refused");
    CHECK(vt_land_bpp(0, VTPV_CV_420V) == -1, "unknown frame format refused");
    /* LAND-ROW-01: row sizes (odd widths round the CbCr pairs up) */
    CHECK(vt_land_luma_row(3840, 2) == 7680 && vt_land_chroma_row(3840, 2) == 7680, "4K P010 rows");
    CHECK(vt_land_luma_row(1921, 1) == 1921 && vt_land_chroma_row(1921, 1) == 1922, "odd NV12 rows");
    CHECK(vt_land_chroma_row(1921, 2) == 3844, "odd P010 chroma row");
    /* LAND-ROUTE-01..04 */
    CHECK(vt_resolve_route_for(0, 1, 0) == VT_ROUTE_DROP, "id 0 drops");
    CHECK(vt_resolve_route_for(0, 0, 0) == VT_ROUTE_DROP, "id 0 drops without a bridge too");
    CHECK(vt_resolve_route_for(7, 1, 1) == VT_ROUTE_BRIDGE, "bridge hit");
    CHECK(vt_resolve_route_for(7, 1, 0) == VT_ROUTE_DROP, "configured bridge, miss -> drop (never a GPA)");
    CHECK(vt_resolve_route_for(0x80000000ull, 0, 0) == VT_ROUTE_GPA, "no bridge configured -> legacy GPA");
    if (g_fail) { printf("FAILED: %d of %d checks\n", g_fail, g_checks); return 1; }
    printf("OK: %d vt_land checks passed\n", g_checks);
    return 0;
}
