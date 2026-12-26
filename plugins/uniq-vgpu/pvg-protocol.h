/*
 * uniq-vgpu plugin: the PVG binary-version ceiling a Session is configured
 * with (qmu_extended_config::max_protocol_version).
 *
 * The x86 personalities (the stock x86 AppleParavirtGPU on device 0xeeee with
 * 4 KiB pages, and eee1) keep 10 (PVG-V10-UPLIFT, mapper_io_surfaces era).
 * Apple's arm64e AppleParavirtGPU (device 0xeeee, 16 KiB guest pages: the
 * same condition as ARM64-PVG-CHANNEL-01's arm64_stock_flags) gets 0xf5
 * (apple-virgl L118 F1-P7): -[_PGDevice setBinaryVersion:] (host
 * ParavirtualizedGraphics arm64e 25G83 @0x22c75a814) clamps at 0xf5 for
 * deviceFeatureLevel 0/4 (Max), and the 25G342 guest asks for 0xf5 first.
 * (It was 31 from apple-virgl L50.)  QMetal admits a version above 10 only
 * for that personality (ARM64-PVG-CEILING-01).
 *
 * The IOSurface-mapper window (F1-P1-B): QMetal serves the mapper's 64-bit
 * registers at BAR0 0x1230..0x1267, except for the arm64 stock personality
 * configured for 0xee or above, whose guest reads GPU register 0x1234
 * (guestDisplayPortConnectionTypes; AppleParavirtGPU::configureDevice 25G342
 * @0x153f0, under feature byte 0x39) inside that window: there the window is
 * 0x3000..0x3037 (QMetal qmu_iosurface_mapper.h ARM64_WINDOW_BASE,
 * qmu_session.cpp qmu_iosfc_mapper_window_base) and the uniq-vgpu arm bridge
 * places the stock mapper nub on it (uvab_core.h kHostMapperWindowBase).
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#ifndef PVG_PROTOCOL_H
#define PVG_PROTOCOL_H

#include <stdbool.h>
#include <stdint.h>

#define PVG_PROTOCOL_CEILING_X86   10u
#define PVG_PROTOCOL_CEILING_ARM64 0xf5u

static inline uint32_t pvg_max_protocol_version(uint32_t pci_device_id, uint32_t ml_device_id,
                                                uint32_t guest_page_shift)
{
    return pci_device_id == ml_device_id && guest_page_shift == 14 ? PVG_PROTOCOL_CEILING_ARM64
                                                                   : PVG_PROTOCOL_CEILING_X86;
}

#define PVG_MAPPER_WINDOW_LEGACY_BASE 0x1230u
#define PVG_MAPPER_WINDOW_ARM64_BASE  0x3000u
#define PVG_MAPPER_WINDOW_SPAN        0x38u   /* RING_BASE .. DESC_ENABLE, 64-bit registers at an 8-byte stride */
#define PVG_PROTOCOL_DISPLAY_PORT_TYPES_FIRST 0xeeu   /* the first version whose features set byte 0x39 */

/* The window base QMetal uses for a Session configured with this ceiling (arm64_stock: device 0xeeee, 16 KiB pages). */
static inline uint32_t pvg_mapper_window_base(uint32_t max_protocol_version, bool arm64_stock)
{
    return arm64_stock && max_protocol_version >= PVG_PROTOCOL_DISPLAY_PORT_TYPES_FIRST ? PVG_MAPPER_WINDOW_ARM64_BASE
                                                                                       : PVG_MAPPER_WINDOW_LEGACY_BASE;
}

/* The mapper register a BAR0 offset names in the window at base, in legacy-window terms (0x1230..0x1267), or 0. */
static inline uint32_t pvg_mapper_register(uint32_t off, uint32_t base)
{
    return off >= base && off - base < PVG_MAPPER_WINDOW_SPAN ? off - base + PVG_MAPPER_WINDOW_LEGACY_BASE : 0u;
}

/* The register name the BAR0 glue decides on (INTx acknowledgements, RING_RD observations, 64-bit accesses): a mapper
 * register's legacy offset; 0 for the legacy window under another base (there it is the GPU register span, no mapper
 * register); any other offset itself. */
static inline uint32_t pvg_bar0_register(uint32_t off, uint32_t base)
{
    const uint32_t reg = pvg_mapper_register(off, base);

    if (reg) {
        return reg;
    }
    return base != PVG_MAPPER_WINDOW_LEGACY_BASE && pvg_mapper_register(off, PVG_MAPPER_WINDOW_LEGACY_BASE) ? 0u : off;
}

#endif
