/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * usc_wire.h - the paravirt scaler wire protocol of the uvg-scaler device (block B1 of apple-virgl lane L156's
 * design, /srv/project/_l156/20261219-L156-ARM64-PARAVIRT-SCALER-DESIGN.md §4.4, §4.5, §4.8): the request
 * decision, the type-1 capabilities answer and the type-2 transform preparation.  Pure functions over byte buffers
 * (no virtqueue, no libvfio-user, no executor), so the native tests exercise them directly.
 *
 * CLEAN-ROOM, from the decompiles cited at each function (L156 contract catalog
 * /srv/project/_l156/20261219-L156-SCALER-CONTRACT-CATALOG.md, Ghidra run l156_scaler_20261219 on the decompile
 * host, local copies /srv/project/_l156/ghidra/<program>/).  Sources:
 *   S1  guest AppleM2ScalerParavirtDriver.kext, KDK 26.3 25D5087c arm64e, UUID A7D146EE-4BC6-3474-83EC-3A1D6AE146CF
 *   S3  guest AppleM2ScalerCSC.kext, KDK 26.3, 265.0.0, UUID 3CB6F1CC-0F2F-3F09-B944-57E541CFFD0A
 *       (file sha256 0537ff7fc19745057a18167eb67d9c164470a452ab1ffab3f55810f08bda4ea3)
 *   S4  IOSurfaceAccelerator.framework, DSC 25G83 arm64e
 *   S5  VirtualMachine.arm64e XPC service (host VZ), macOS 26.2 25C56, sha256 f7e6d24b...a478a80
 *
 * H1c CLOSED (2026-12-19): the constants were taken from the 26.3 guest driver (S1); VM102's Boot KC carries the
 * KDK 26.4.1 (25E253) build S1', LC_UUID F8D630A8-E48A-3BAD-BF13-0EA9F70534B1, executable sha256
 * 0a398ef769c2557d38ebee22472d1d5d6593cb29af2026ba57556dc9caf9b6dd (Ghidra run l157_scaler_2641_20261219, 327/327
 * functions).  Diffed against S1: request sizes 0x20 / 0x610 / TSD 0x1b0, the 0x288 caps layout (138 keys in order,
 * every blob offset), start / probe / initializeDevice, the 12-entry user-client selector table, every IOReturn code
 * and the timeouts are identical; S1' addresses: start 0x704c, handleGuestToHostQueueEvents 0x778c,
 * submitTransformTransaction 0x8940.  One difference, outside this device's reach: see USC_T2_HAS_COMM_OFF.
 * Constants marked [H1c] are the ones that diff confirmed.
 */
#ifndef USC_WIRE_H
#define USC_WIRE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- request shapes (S1 0x71c0 / 0x8ba4, S5 0x1001c7998) [H1c] ---- */
#define USC_HDR_LEN          8u      /* {u32 type; u32 status}; S5 "Invalid header" below this */
#define USC_TYPE_CAPS        1u
#define USC_TYPE_TRANSFORM   2u
#define USC_T1_LEN           0x20u   /* type 1: {type; status; u64 caps GPA; u64 host-pointer slot; u64 size} */
#define USC_T1_GPA_OFF       0x08u
#define USC_T1_HOSTPTR_OFF   0x10u
#define USC_T1_SIZE_OFF      0x18u
#define USC_CAPS_LEN         0x288u  /* S3 user_get_capabilities 0xd060c requires *size == 0x288 */
#define USC_T2_LEN           0x610u
#define USC_T2_TSD_OFF       0x008u  /* the raw 0x1b0 TransformSurfaceData */
#define USC_TSD_LEN          0x1b0u
#define USC_T2_SRC_ID_OFF    0x1b8u  /* u64 src paravirt mapping ID */
#define USC_T2_DST_ID_OFF    0x1c0u  /* u64 dst paravirt mapping ID */
#define USC_T2_COMM_OFF      0x1c8u  /* 0x440 iosaCommParamSegments */
#define USC_T2_HAS_COMM_OFF  0x608u  /* u8 hasCommParams */

/* TSD fields (S4 0x1a08bb0c4 / 0x1a08bb0a8; design §3.2) */
#define USC_TSD_FLAGS_OFF    0x20u   /* u64 flags */

/* paravirt IOSurface mapper IDs (QMetal qmu::iosfc_mapper registry: 1..8191).  Outside -> our refusal
 * 0xe00002c2: the reference behaviour on an unknown ID is HOLD H-VZ-NIL (S5 0x1001c7b44..b8c has no nil check). */
#define USC_MAPPING_ID_MIN   1u
#define USC_MAPPING_ID_MAX   8191u

/* IOReturn status values written at +4 */
#define USC_IORET_SUCCESS       0x00000000u
#define USC_IORET_BAD_ARGUMENT  0xe00002c2u  /* S4 ProcessGuestData default; S3 size != 0x288 */
#define USC_IORET_UNSUPPORTED   0xe00002c7u
#define USC_IORET_TIMEOUT       0xe00002d6u  /* design §4.3 (b): no executor answer within T_ans */
#define USC_IORET_NOT_READY     0xe00002d8u  /* design §4.3 (4): executor not connected */

/* A guest-physical range -> host pointer, or NULL when [gpa, gpa+len) is not all in guest RAM (or len == 0). */
typedef void *(*usc_map_fn)(void *ctx, uint64_t gpa, uint64_t len);

/* ---- the decision on one popped chain (S5 FUN_1001c7998, in its order) ----
 * req: the gathered device-readable bytes (L of them, L >= 1 when req[0..3] are read); wcap: the chain's
 * device-writable total. */
typedef enum usc_action {
    USC_ACT_RESET = 0,      /* device-needs-reset (S5 FUN_10026a764 / FUN_10025ae2c); reason names the S5 string */
    USC_ACT_CAPS,           /* type 1 with L == 0x20: usc_serve_caps() */
    USC_ACT_TRANSFORM,      /* type 2 with L == 0x610: usc_prepare_transform() */
    USC_ACT_ECHO,           /* another type: "Invalid payload type: %u", the request echoed unchanged */
} usc_action;

typedef struct usc_decision {
    usc_action  act;
    const char *reason;     /* USC_ACT_RESET: the S5 reason string */
    uint32_t    type;       /* the request type when L >= 8 */
} usc_decision;

usc_decision usc_decide(const uint8_t *req, uint64_t len, uint64_t wcap);

/* ---- type 1 (S5 type-1 arm, S4 ProcessGuestData selector 0xb, S3 user_get_capabilities 0xd060c) ----
 * Maps [GPA +8, +[+0x18]) through map.  Not mapped -> -1 (needs reset: "Invalid capabilities address" /
 * "Invalid capabilities request").  Mapped: when [+0x18] == 0x288 the caps blob (usc_caps_encode) is written there
 * and +4 = 0; otherwise nothing is written and +4 = 0xe00002c2 (S3).  +0x10 (VZ: the host pointer it mapped) is
 * written 0 here: deliberate divergence DV-SC-1 (no host address leaks to the guest; the guest reads only type and
 * status).  Returns 0 when served (the request echoed with used.len 0x20). */
int usc_serve_caps(uint8_t req[USC_T1_LEN], usc_map_fn map, void *ctx);

/* The 0x288 capabilities blob the device advertises (design §4.5, policy H-CAPS), in the comm-area layout the
 * guest decodes (S1 handleGuestToHostQueueEvents 0x7978; TSV SC-CAPS-02). */
void usc_caps_encode(uint8_t out[USC_CAPS_LEN]);

/* ---- type 2 (S5 type-2 arm, S4 ProcessGuestData type-2 zeroing 0x1a08bce80) ----
 * The executor request built from a 0x610 request. */
typedef struct usc_transform {
    uint32_t src_id, dst_id;          /* paravirt mapping IDs (+0x1b8 / +0x1c0) */
    uint8_t  tsd[USC_TSD_LEN];        /* the processed TSD: the guest-local fields zeroed (SC-WIRE-T2c) */
} usc_transform;

/* Validates the mapping IDs and hasCommParams, then zeroes the guest-local fields IN req (the processed request
 * is what the device echoes, as VZ echoes its processed buffer) and fills *out.  Returns USC_IORET_SUCCESS (send
 * *out to the executor) or the IOReturn to answer at once (also written at +4):
 *   - a mapping ID outside 1..8191: 0xe00002c2 (our choice, HOLD H-VZ-NIL);
 *   - hasCommParams == 1 (S5 tests the byte == 1): 0xe00002c7 (debt: VZ copies the comm segments in and out; with
 *     HDREnable advertised 0 the guest never sets it, SC-WIRE-T2e). */
uint32_t usc_prepare_transform(uint8_t req[USC_T2_LEN], usc_transform *out);

/* +4 = status */
void usc_set_status(uint8_t *req, uint32_t status);

static inline uint32_t usc_ld32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static inline uint64_t usc_ld64(const uint8_t *p) { return (uint64_t)usc_ld32(p) | (uint64_t)usc_ld32(p + 4) << 32; }
static inline void usc_st32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static inline void usc_st64(uint8_t *p, uint64_t v) { usc_st32(p, (uint32_t)v); usc_st32(p + 4, (uint32_t)(v >> 32)); }

#ifdef __cplusplus
}
#endif

#endif /* USC_WIRE_H */
