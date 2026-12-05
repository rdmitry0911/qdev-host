/*
 * Native test of the configured binary-version ceiling (pvg-protocol.h, apple-virgl L50 piece 6, ARM64-PVG-CEILING-01).
 * Oracle: the personality condition of ARM64-PVG-CHANNEL-01 (uniq-vgpu.c: device 0xeeee with 16 KiB guest pages is the
 * arm64e stock driver) and the L50 ceilings (arm64 stock 31, every other personality 10).  No VM, GPU or libmlapi.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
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

int main(void)
{
    check(0xeeeeu, 14, 31, "arm64e stock driver (0xeeee, 16 KiB pages)");
    check(0xeeeeu, 12, 10, "x86 stock driver (0xeeee, 4 KiB pages)");
    check(0xeee1u, 12, 10, "eee1 (uniq-vgpu kext)");
    check(0xeee1u, 14, 10, "eee1 with 16 KiB pages (not the stock personality)");
    printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
