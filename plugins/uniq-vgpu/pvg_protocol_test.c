/*
 * Native test of the configured binary-version ceiling (pvg-protocol.h, apple-virgl L50 piece 6, ARM64-PVG-CEILING-01).
 * Oracle: the personality condition of ARM64-PVG-CHANNEL-01 (uniq-vgpu.c: device 0xeeee with 16 KiB guest pages is the
 * arm64e stock driver) and the L50 ceilings (arm64 stock 31, every other personality 10).  No VM, GPU or libmlapi.
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#include <stdbool.h>
#include <stdio.h>
#include "pvg-protocol.h"

#define ML_DEVICE_ID 0xeeeeu   /* uniq-vgpu.c UNIQ_VGPU_ML_DEVICE_ID */

static int failures;

static void check(uint32_t device, uint32_t shift, uint32_t want, const char *what)
{
    const uint32_t got = pvg_max_protocol_version(device, ML_DEVICE_ID, shift);
    printf("%s %s: device 0x%04x page shift %u -> %u (want %u)\n", got == want ? "PASS" : "FAIL", what, device, shift,
           got, want);
    if (got != want) failures++;
}

/* F1-P1-B: the IOSurface-mapper window placement QMetal applies (QMetal src/unified/qmu_iosurface_mapper.h WINDOW_BASE
 * 0x1230, ARM64_WINDOW_BASE 0x3000, 0x38 bytes of 64-bit registers; qmu_session.cpp qmu_iosfc_mapper_window_base: the
 * arm64 stock personality configured for 0xee or above), because the 25G342 guest reads GPU register 0x1234
 * (configureDevice 0x153f0, under feature byte 0x39) inside the 0x1230 window.  The BAR0 glue's mapper decisions (one
 * 64-bit register access, INTx RING_RD acknowledgement and observation) are taken on the register a BAR0 offset names:
 * its legacy (0x1230-window) offset, or 0 for an offset that is no mapper register. */
static void check_u32(uint32_t got, uint32_t want, const char *what)
{
    printf("%s %s: 0x%x (want 0x%x)\n", got == want ? "PASS" : "FAIL", what, got, want);
    if (got != want) failures++;
}

static void window_rows(void)
{
#ifdef PVG_MAPPER_WINDOW_ARM64_BASE
    const uint32_t legacy = PVG_MAPPER_WINDOW_LEGACY_BASE, arm = PVG_MAPPER_WINDOW_ARM64_BASE;

    check_u32(legacy, 0x1230u, "legacy window base");
    check_u32(arm, 0x3000u, "arm64 window base");
    check_u32(pvg_mapper_window_base(0xf5u, true), arm, "arm64 stock, ceiling 0xf5 -> arm64 window");
    check_u32(pvg_mapper_window_base(0xeeu, true), arm, "arm64 stock, ceiling 0xee -> arm64 window");
    check_u32(pvg_mapper_window_base(31u, true), legacy, "arm64 stock, ceiling 31 -> legacy window");
    check_u32(pvg_mapper_window_base(0xf5u, false), legacy, "other personality, 0xf5 -> legacy window");
    check_u32(pvg_mapper_window_base(10u, false), legacy, "other personality, 10 -> legacy window");
    check_u32(pvg_mapper_window_base(pvg_max_protocol_version(0xeeeeu, ML_DEVICE_ID, 14), true), arm,
              "the configured arm64 stock ceiling selects the arm64 window");
    /* legacy placement: registers name themselves; 0x3000+ is no mapper register */
    check_u32(pvg_mapper_register(0x1230u, legacy), 0x1230u, "legacy: RING_BASE");
    check_u32(pvg_mapper_register(0x1250u, legacy), 0x1250u, "legacy: RING_RD");
    check_u32(pvg_mapper_register(0x1260u, legacy), 0x1260u, "legacy: DESC_ENABLE");
    check_u32(pvg_mapper_register(0x1268u, legacy), 0u, "legacy: one past the window");
    check_u32(pvg_mapper_register(0x3020u, legacy), 0u, "legacy: 0x3020 is no mapper register");
    /* arm64 placement */
    check_u32(pvg_mapper_register(0x3000u, arm), 0x1230u, "arm64: 0x3000 = RING_BASE");
    check_u32(pvg_mapper_register(0x3020u, arm), 0x1250u, "arm64: 0x3020 = RING_RD");
    check_u32(pvg_mapper_register(0x3030u, arm), 0x1260u, "arm64: 0x3030 = DESC_ENABLE");
    check_u32(pvg_mapper_register(0x3038u, arm), 0u, "arm64: one past the window");
    check_u32(pvg_mapper_register(0x1234u, arm), 0u, "arm64: 0x1234 is the GPU's connection types, no mapper register");
    check_u32(pvg_mapper_register(0x1250u, arm), 0u, "arm64: 0x1250 is no mapper register");
    check_u32(pvg_mapper_register(0x1014u, arm), 0u, "arm64: GPU register 0x1014 is no mapper register");
    /* the register name the BAR0 glue's INTx and 64-bit decisions use: the mapper's legacy offset, 0 for the legacy
     * window under the arm64 placement (GPU register span), any other offset itself */
    check_u32(pvg_bar0_register(0x1014u, arm), 0x1014u, "bar0 arm64: DISPLAY_IRQ ack stays 0x1014");
    check_u32(pvg_bar0_register(0x1018u, arm), 0x1018u, "bar0 arm64: EVENT_STAMPS ack stays 0x1018");
    check_u32(pvg_bar0_register(0x3020u, arm), 0x1250u, "bar0 arm64: 0x3020 acts as RING_RD");
    check_u32(pvg_bar0_register(0x1250u, arm), 0u, "bar0 arm64: 0x1250 is no RING_RD");
    check_u32(pvg_bar0_register(0x1234u, arm), 0u, "bar0 arm64: 0x1234 is no mapper register");
    check_u32(pvg_bar0_register(0x1250u, legacy), 0x1250u, "bar0 legacy: 0x1250 is RING_RD");
    check_u32(pvg_bar0_register(0x3020u, legacy), 0x3020u, "bar0 legacy: 0x3020 is itself");
#else
    printf("FAIL pvg-protocol.h provides no mapper window placement (PVG_MAPPER_WINDOW_ARM64_BASE)\n");
    failures++;
#endif
}

int main(void)
{
    /* F1-P7 (apple-virgl L118 PLAN-F1-V0xEE-LADDER): -[_PGDevice setBinaryVersion:] (host ParavirtualizedGraphics 25G83
     * arm64e 0x22c75a814) clamps at 0xf5 for deviceFeatureLevel 0/4 (Max); the arm64 stock personality is configured
     * there.  The 25G342 guest asks for 0xf5 first. */
    check(0xeeeeu, 14, 0xf5, "arm64e stock driver (0xeeee, 16 KiB pages)");
    check(0xeeeeu, 12, 10, "x86 stock driver (0xeeee, 4 KiB pages)");
    check(0xeee1u, 12, 10, "eee1 (uniq-vgpu kext)");
    check(0xeee1u, 14, 10, "eee1 with 16 KiB pages (not the stock personality)");
    window_rows();
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
