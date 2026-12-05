/*
 * uniq-vgpu plugin: the PVG binary-version ceiling a Session is configured
 * with (qmu_extended_config::max_protocol_version).
 *
 * The x86 personalities (the stock x86 AppleParavirtGPU on device 0xeeee with
 * 4 KiB pages, and eee1) keep 10 (PVG-V10-UPLIFT, mapper_io_surfaces era).
 * Apple's arm64e AppleParavirtGPU (device 0xeeee, 16 KiB guest pages: the
 * same condition as ARM64-PVG-CHANNEL-01's arm64_stock_flags) gets 31
 * (apple-virgl L50, debt D-REPLAYD-V31-DEFER): v31 is the lowest binary
 * version whose getAPVFeaturesForVersion vector sets byte 0x0c (host
 * ParavirtualizedGraphics arm64e 25G83 @0x22c75aacc), the guest plugin's
 * supportsNonPrivateDepthStencilTextures.  QMetal admits a version above 10
 * only for that personality (ARM64-PVG-CEILING-01).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PVG_PROTOCOL_H
#define PVG_PROTOCOL_H

#include <stdint.h>

#define PVG_PROTOCOL_CEILING_X86   10u
#define PVG_PROTOCOL_CEILING_ARM64 31u

static inline uint32_t pvg_max_protocol_version(uint32_t pci_device_id, uint32_t ml_device_id,
                                                uint32_t guest_page_shift)
{
    return pci_device_id == ml_device_id && guest_page_shift == 14 ? PVG_PROTOCOL_CEILING_ARM64
                                                                   : PVG_PROTOCOL_CEILING_X86;
}

#endif
