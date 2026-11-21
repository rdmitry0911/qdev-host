/* vt_land.h - pure landing rules of the apple-videotoolbox device (header-only,
 * natively tested in test_vt_land.c):
 *  - how many bytes a sample takes when a decoded picture lands in a lent guest
 *    surface, and whether that surface's pixel format can take the picture at all;
 *  - how a Dbuf reply's mapping id is resolved: through the uniq-vgpu mapper
 *    bridge, the legacy GPA bring-up shortcut, or not at all (drop).
 * GVA cycle 3 (apple-virgl analysis/20261121-APPLEGVA-RESUME-PLAN.md section 13). */
#ifndef VT_LAND_H
#define VT_LAND_H

#include <stdint.h>
#include "vtpv_proto.h"

/* Bytes per sample for a frame of `frame_pixfmt` (VTPV_PIXFMT_*) landing in a
 * lent surface of CoreVideo format `surface_fmt` (VTPV_CV_*; 0 = unknown, the
 * legacy no-bridge path, taken as '420v'): 1 for NV12 into 420v/420f, 2 for
 * P010 into x420/xf20, -1 when the surface cannot hold the picture (8-bit into
 * a 10-bit pool or the reverse, or any other format) - the frame then fails
 * instead of being written in a layout the guest reads differently. */
static inline int vt_land_bpp(uint32_t frame_pixfmt, uint32_t surface_fmt)
{
    if (frame_pixfmt == VTPV_PIXFMT_NV12)
        return (surface_fmt == 0 || surface_fmt == VTPV_CV_420V || surface_fmt == VTPV_CV_420F) ? 1 : -1;
    if (frame_pixfmt == VTPV_PIXFMT_P010)
        return (surface_fmt == VTPV_CV_X420 || surface_fmt == VTPV_CV_XF20) ? 2 : -1;
    return -1;
}

/* Row bytes of a 4:2:0 biplanar picture of width w at bpp bytes per sample:
 * luma w samples, CbCr ceil(w/2) pairs. */
static inline uint64_t vt_land_luma_row(uint32_t w, int bpp) { return (uint64_t)w * (uint64_t)bpp; }
static inline uint64_t vt_land_chroma_row(uint32_t w, int bpp) { return ((uint64_t)w + 1) / 2 * 2 * (uint64_t)bpp; }

/* How to resolve a lent buffer's mapping id. */
enum vt_resolve_route {
    VT_ROUTE_DROP   = 0, /* no usable surface: fail the frame (Demt error, no buffer) */
    VT_ROUTE_BRIDGE = 1, /* the uniq-vgpu mapper bridge resolved the id              */
    VT_ROUTE_GPA    = 2, /* legacy bring-up: the id is a guest-physical address      */
};

/* bridge_configured: the launcher named a bridge (PVG_MAPPER_BRIDGE_SHM set) -
 * production; bridge_hit: the id resolved through the bridge with pages.
 * The GPA shortcut is ONLY for runs without a configured bridge: in production
 * a mapping id is an opaque mapper token, and treating a missed one as a
 * guest-physical address would write the frame over unrelated guest RAM. */
static inline enum vt_resolve_route vt_resolve_route_for(uint64_t mapping_id, int bridge_configured,
                                                         int bridge_hit)
{
    if (mapping_id == 0) return VT_ROUTE_DROP;
    if (bridge_hit) return VT_ROUTE_BRIDGE;
    return bridge_configured ? VT_ROUTE_DROP : VT_ROUTE_GPA;
}

#endif /* VT_LAND_H */
