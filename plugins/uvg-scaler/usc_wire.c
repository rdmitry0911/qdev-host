/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * usc_wire.c - the uvg-scaler wire layer (see usc_wire.h).  CLEAN-ROOM ports of the recovered reference code;
 * each function names its origin (binary, version, address, local decompile path).
 */
#include "usc_wire.h"

#include <string.h>

/* ---- usc_decide ----
 * Origin: S5 VirtualMachine.arm64e (macOS 26.2 25C56, sha256 f7e6d24b...a478a80) FUN_1001c7998, the scaler
 * device's queue handler; decompile /srv/project/_l156/ghidra/host_xpc_VirtualMachine_25C56_arm64e/functions/
 * 0x1001c7998_FUN_1001c7998.c (Ghidra run l156_scaler_20261219).  The order of its checks on a popped element:
 *     if (local_118 == 0)        "Invalid buffer size"  -> FUN_10026a764 (needs reset)
 *     malloc + gather the whole readable chain (uVar5 = L)
 *     if (local_f8 < uVar5)      "Write buffer too small" -> reset      (local_f8 = writable total)
 *     else if (uVar5 < 8)        "Invalid header" -> reset
 *     else if (*piVar7 == 1)     L == 0x20 ? map caps : "Invalid capabilities request" -> FUN_10025ae2c
 *     else if (*piVar7 != 2)     "Invalid payload type: %u", echo (LAB_1001c9784), used.len = L
 *     else                       L == 0x610 ? transform : "Invalid transform request" -> FUN_10025ae2c */
usc_decision usc_decide(const uint8_t *req, uint64_t len, uint64_t wcap)
{
    usc_decision d = { USC_ACT_RESET, NULL, 0 };
    if (len == 0) { d.reason = "Invalid buffer size"; return d; }
    if (wcap < len) { d.reason = "Write buffer too small"; return d; }
    if (len < USC_HDR_LEN) { d.reason = "Invalid header"; return d; }
    d.type = usc_ld32(req);
    if (d.type == USC_TYPE_CAPS) {
        if (len == USC_T1_LEN) d.act = USC_ACT_CAPS;
        else d.reason = "Invalid capabilities request";
        return d;
    }
    if (d.type != USC_TYPE_TRANSFORM) { d.act = USC_ACT_ECHO; return d; }
    if (len == USC_T2_LEN) d.act = USC_ACT_TRANSFORM;
    else d.reason = "Invalid transform request";
    return d;
}

/* ---- usc_serve_caps ----
 * Origin, three pieces of the reference chain the device replaces:
 *   S5 FUN_1001c7998 type-1 arm: lVar12 = mapper->map(GPA [+8], size [+0x18]) (guest memory mapper vtable+0x40);
 *       NULL -> "Invalid capabilities address", "Invalid capabilities request", FUN_10025ae2c (reset);
 *       else [+0x10] = host pointer, ProcessGuestData(conn, buf, 0x20), echo.
 *   S4 _IOSurfaceAcceleratorParavirtProcessGuestData 0x1a08bce80 (DSC 25G83; decompile
 *       /srv/project/_l156/ghidra/dsc_IOSurfaceAccelerator_25G83_arm64e/all_decompiled.c): type 1 with [+0x10] != 0
 *       -> IOConnectCallStructMethod(conn, 0xb, NULL, 0, [+0x10], &[+0x18]); the return -> [+4].
 *   S3 AppleM2ScalerCSC 26.3 IOSurfaceAcceleratorClient::user_get_capabilities 0xd060c (decompile
 *       /srv/project/_l156/ghidra/guest_kext_AppleM2ScalerCSC_26.3_arm64e/all_decompiled.c):
 *       if (*size == 0x288) { memmove(out, getScalerPropertiesAndExtents(drv, 8), *size); return 0; }
 *       else return 0xe00002c2.
 * The host CSC's properties are replaced by this device's own blob (usc_caps_encode). */
int usc_serve_caps(uint8_t req[USC_T1_LEN], usc_map_fn map, void *ctx)
{
    const uint64_t gpa = usc_ld64(req + USC_T1_GPA_OFF), size = usc_ld64(req + USC_T1_SIZE_OFF);
    uint8_t *p = map(ctx, gpa, size);
    if (!p) return -1;
    usc_st64(req + USC_T1_HOSTPTR_OFF, 0);                 /* DV-SC-1: VZ leaves its host pointer here */
    if (size != USC_CAPS_LEN) {
        usc_set_status(req, USC_IORET_BAD_ARGUMENT);
        return 0;
    }
    usc_caps_encode(p);
    usc_set_status(req, USC_IORET_SUCCESS);
    return 0;
}

/* ---- usc_caps_encode ----
 * Layout: the comm area the guest decodes (S1 AppleM2ScalerParavirtDriver 26.3 handleGuestToHostQueueEvents
 * 0x7978, driver offset = comm offset + 0xc8; L156 TSV SC-CAPS-02).  Values: design §4.5 (policy H-CAPS:
 * advertise only what the executor implements).  Reference encodings, from the real-chip table the host CSC copies
 * out (S3 __ZL23scalerPropertiesExtents @0x338c8: 42 entries of 0x288 bytes, {SOC, HwVersion, ...},
 * AppleM2ScalerCSCHal::initScalerPropertiesAndExtents 0xf2504): the scale limits are integer factors (4 / 8);
 * the In and Out format keys of one format read the same byte.
 * Fields S1 zeroes itself before it exports them (DirectionalScaling 0x181, 0x182..0x183, DirectionalScalingRatio
 * 0x188, ASE ratios 0x190 / 0x194 / 0x198 / 0x1a4) are 0 here too.
 * HOLD H-CAPS: ScalerVersion (comm+4; the real table's HwVersion, e.g. 0x10001 .. 0x100007) stays 0 until the owner
 * picks a host chip's value: no consumer was found in S4/S6.  comm+0 (the table's SOC id) is not exported by S1. */
#define CAPS_U32(o, v) usc_st32(out + (o), (uint32_t)(v))
void usc_caps_encode(uint8_t out[USC_CAPS_LEN])
{
    memset(out, 0, USC_CAPS_LEN);
    CAPS_U32(0x004, 0);          /* IOSurfaceAcceleratorScalerVersion  [H-CAPS] */
    out[0x00d] = 1;              /* Format{In,Out}ARGB8888 = BGRA8 '\BGRA', the executor's only format [H-FMT] */
    CAPS_U32(0x028, 16);         /* MinSourceWidth / MinSourceHeight */
    CAPS_U32(0x02c, 16);         /* MinAseSourceWidth / MinAseSourceHeight */
    CAPS_U32(0x030, 16384);      /* MaxSourceWidth */
    CAPS_U32(0x034, 16384);      /* MaxSourceHeight */
    CAPS_U32(0x040, 4);          /* MinDestWidth / MinDestHeight */
    CAPS_U32(0x044, 8192);       /* MaxDestWidth (4K and 5K mirrors) */
    CAPS_U32(0x048, 8192);       /* MaxDestHeight */
    CAPS_U32(0x128, 4);          /* MaxHUpscale    (factor; executor range 0.25..4, design §6.3) */
    CAPS_U32(0x12c, 4);          /* MaxHDownscale */
    CAPS_U32(0x130, 4);          /* MaxVUpscale */
    CAPS_U32(0x134, 4);          /* MaxVDownscale */
    /* everything else 0: HDR/HDREnable 0x184, CommApi 0x1b2, Histogram 0x150.., FilmGrain 0x208, MMR 0x1ff,
     * Interchange 0x1f1.., DirectionalScaling 0x181, Enhancement 0x182, VRA 0x1b3 */
}
#undef CAPS_U32

/* ---- usc_prepare_transform ----
 * Origin:
 *   S5 FUN_1001c7998 type-2 arm (0x1001c7b44..0x1001c7d54): retainSurfaceWithMappingID: [+0x1b8] and [+0x1c0];
 *       TSD+0 / TSD+4 (request ints [2], [3]) = the HOST IOSurface IDs (IOSurfaceGetID 0x1001c7b80 / 0x1001c7b8c);
 *       `if ((char)piVar7[0x182] == '\x01')` -> comm-param segments copied in; ProcessGuestData(conn, buf, 0x610).
 *   S4 _IOSurfaceAcceleratorParavirtProcessGuestData 0x1a08bce80, type 2:
 *       if (*(long *)(param_2 + 4) != 0) { *(long *)(param_2 + 4) = 0; param_2[6..9] = 0; }    async ref
 *       param_2[0x20] = 0; param_2[0x22..0x26] = 0; param_2[0x28..0x2b] = 0;                     shared events
 *       IOConnectCallStructMethod(conn, 1, param_2 + 2, 0x1b0, 0, 0); the return -> [+4].
 * Ours: no host IOSurface exists here, so TSD+0 / +4 are 0 (DV-SC-2); the IDs travel to the executor as the
 * mapping IDs.  The refusals are design §4.4 / §4.8 choices (holds named in usc_wire.h). */
uint32_t usc_prepare_transform(uint8_t req[USC_T2_LEN], usc_transform *out)
{
    const uint64_t src = usc_ld64(req + USC_T2_SRC_ID_OFF), dst = usc_ld64(req + USC_T2_DST_ID_OFF);
    uint8_t *tsd = req + USC_T2_TSD_OFF;
    if (src < USC_MAPPING_ID_MIN || src > USC_MAPPING_ID_MAX || dst < USC_MAPPING_ID_MIN || dst > USC_MAPPING_ID_MAX) {
        usc_set_status(req, USC_IORET_BAD_ARGUMENT);          /* [ours] H-VZ-NIL */
        return USC_IORET_BAD_ARGUMENT;
    }
    if (req[USC_T2_HAS_COMM_OFF] == 1) {
        /* [ours] debt: comm params not served.  The guest packs them only when the caps HDREnable byte (0x184 ->
         * driver +0x24c) is set, which usc_caps_encode never does.  26.4.1 (S1' validateAndInitializeCommAPI
         * 0x8ce0) packs one more hcuApi unit than 26.3 ('aset' 0x61736574, 4 bytes, optional) - unreachable here. */
        usc_set_status(req, USC_IORET_UNSUPPORTED);
        return USC_IORET_UNSUPPORTED;
    }
    memset(tsd + 0x00, 0, 8);                                 /* DV-SC-2: VZ's host IOSurface IDs */
    if (usc_ld64(tsd + 0x08) != 0) memset(tsd + 0x08, 0, 0x18);  /* request bytes 0x10..0x27 */
    memset(tsd + 0x78, 0, 0x04);                              /* request int [0x20] */
    memset(tsd + 0x80, 0, 0x14);                              /* request ints [0x22..0x26] */
    memset(tsd + 0x98, 0, 0x10);                              /* request ints [0x28..0x2b] */
    out->src_id = (uint32_t)src;
    out->dst_id = (uint32_t)dst;
    memcpy(out->tsd, tsd, USC_TSD_LEN);
    return USC_IORET_SUCCESS;
}

void usc_set_status(uint8_t *req, uint32_t status)
{
    usc_st32(req + 4, status);
}
