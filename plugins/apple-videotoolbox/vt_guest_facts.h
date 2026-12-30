/*
 * vt_guest_facts.h - VT-SYNC-WAIT-REPORT, guest to host: what the guest's video driver knows about its guest, told to
 * the host's video plugin in each `dsta` (start of a decode session).
 *
 * The 48-byte vtpv header (contract B section 3) has a reserved 8-byte word at 0x28, which Apple's framework sends as 0.
 * The UniqVGPU video driver owns it in a `dsta`: VT_FACTS_SYNC_WAIT (big-endian: 'uqgf', version 1, fact 1) or 0. The host
 * compares all 64 bits with that one value; anything else, another version included, says nothing. A host without this
 * file never read the word. A guest without it (an older driver, Apple's own on arm64) sends 0.
 *
 * The same file, byte for byte, is in apple-virgl AppleVideoToolboxParavirtualization/core/ and in qdev-host
 * plugins/apple-videotoolbox/. Each side's tests check the same fixed bytes.
 */
#ifndef VT_GUEST_FACTS_H
#define VT_GUEST_FACTS_H

#include <stddef.h>
#include <stdint.h>

#define VT_FACTS_OFF 0x28u  /* of the vtpv header */
#define VT_FACTS_HDR 48u    /* the header */

/* The guest's synchronous VideoToolbox wait lasts as long as the client asked (x86_64: PVGPluginFix VTWAIT-01 is active). */
#define VT_FACTS_SYNC_WAIT 0x7571676600010001ull

static inline uint32_t vt_facts_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* 1 when msg starts with the vtpv header of a `dsta`. */
static inline int vt_facts_is_dsta(const uint8_t *msg, size_t len)
{
    return msg && len >= VT_FACTS_HDR && vt_facts_be32(msg + 4) == 0x76747076u /* 'vtpv' */ &&
           vt_facts_be32(msg + 8) == 0x64737461u /* 'dsta' */;
}

/* Guest: writes the word of a `dsta` (whatever it held before) and returns 1; leaves any other message alone, returns 0. */
static inline int vt_facts_stamp(uint8_t *msg, size_t len, int sync_wait_repaired)
{
    if (!vt_facts_is_dsta(msg, len)) {
        return 0;
    }
    const uint64_t word = sync_wait_repaired ? VT_FACTS_SYNC_WAIT : 0u;
    for (unsigned i = 0; i < 8; i++) {
        msg[VT_FACTS_OFF + i] = (uint8_t)(word >> (56 - 8 * i));
    }
    return 1;
}

/* Host: 1 when this `dsta` header says that the guest's synchronous wait is repaired. */
static inline int vt_facts_sync_wait(const uint8_t *hdr, size_t len)
{
    return vt_facts_is_dsta(hdr, len) &&
           ((uint64_t)vt_facts_be32(hdr + VT_FACTS_OFF) << 32 | vt_facts_be32(hdr + VT_FACTS_OFF + 4)) == VT_FACTS_SYNC_WAIT;
}

#endif /* VT_GUEST_FACTS_H */
