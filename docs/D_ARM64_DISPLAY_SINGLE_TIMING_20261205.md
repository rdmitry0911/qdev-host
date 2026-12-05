# D-ARM64-DISPLAY-SINGLE-TIMING (L49, 2026-12-05)

With `display-ppi=` the uniq-vgpu plugin now gives the guest VZ's mode list: the one mode `xres x yres` at 60 Hz.
Before this change it gave the three-timing apple-gfx.m list (`xres x yres`, 1440x1080, 1280x1024). Without
`display-ppi` nothing changes: the apple-gfx.m list and QMetal's 400 x 300 mm stay (the x86 QEMU reference stack).

## FIX_CANDIDATE

**Symptom and stage.** VM 102 (arm64 25G83 guest, stock AppleParavirtGPU kext, main 6bd8949 package, plugin args
`xres=2880,yres=1800`, no `display-ppi`), owner report 2026-12-05. The guest booted in its "Default" 1440x1080 and
the owner switched to 1440x900 HiDPI. After that the cursor is drawn only inside a 1440x1080 px box at the top left;
hover and clicks work everywhere.

**Runtime evidence** (coordinator and L49, 16:52-17:20Z; all host reads were read-only):
- The host follows the guest exactly. The DRM cursor plane tracks the doorbell position (debugfs `crtc-0/status`,
  DMA1 SSPP registers), and the doorbell is shared+0xe00 as the guest wrote it. No `kms-sink` cause; the KMS cursor
  tests M-01..04 pass on main.
- The guest sends real positions only inside about 0..1448 x 0..1102. Outside it sends (10,10)/(5,5), or 0..128
  positions with the glyph cut to a ~128 px box. Correct full-panel positions (2722,1626), (2774,1596), (2774,1586)
  appear only on cursor show events.
- D-B: going to 1344x1008 then 1440x900 HiDPI leaves the box at 1438x1088 (77 doorbells). It does not follow the
  previous mode; it stays at the boot "Default".
- D-C, guest ioreg AppleParavirtDisplay: setid 9 (1440x1080) is DPTimingModeId 1001 at 1440x1080; setid 8 (1440x900
  HiDPI) is 1000 at 2880x1800; setid 7 (1344x1008) is 1001 at 1440x1080 (scaled). No fOnline line. So the timing
  does switch, and the box is the boot timing's pixels kept by guest userspace.

**Reference behaviour.**
- VZ gives one timing. In the Virtualization VM service 25C56 arm64e slice (sha256 f7e6d24b…a80, the binary of the
  H1 receipt, disassembly on 10.7.6.112 `~/Projects/ghidra_output/vzvm25C56_physsize_h1_20261130/objdump.arm64e.txt`):
  - 0x100162cbc `objc_alloc(PGDisplayMode)`, 0x100162cc4 x2 = `(w & 0xffff) | (h << 16)`;
  - 0x100162ccc d0 = 0x404e000000000000 (60.0), 0x100162cd4 `initWithSizeInPixels:refreshRateInHz:`;
  - 0x100162d10 w3 = 1, 0x100162d14 `arrayWithObjects:count:`, 0x100162d2c `setModeList:`.
  - The second site 0x1001641bc-0x10016422c is the same, count 1.
  - Stubs were resolved with that run's `resolve.py stub` (selrefs 0x10046c768, 0x10046c578, 0x10046c9f8).
  `setSupportsEDR:`/`setSupports10bpc:` YES follow only for an HDR display, which `display-ppi` does not describe, so
  flags stay 0.
- On VZ every guest resolution is therefore a scaled mode of the panel timing. The boot timing is always the panel,
  so a box latched at the boot timing covers the whole panel and is never visible.
- The guest kext does nothing host-visible on a mode set. `AppleParavirtDisplay::set_digital_out_mode`'s block
  (AppleParavirtGPUIOGPUFamily 25G83 0xfffffe00084df420) only looks up the timing and colour IDs and sets
  DisplayWidth, DisplayHeight and DPTimingModeId; it sends no command and no MMIO. The kernel IOMFB family
  (IOMobileGraphicsFamily 343.0.0, 25G83, decompile `iomgf_arm64e_25G83_20261205` on 10.7.6.112) carries the cursor
  as swap layer 1 and does not clamp it. The reference PG host sends nothing back for a guest-chosen mode, and
  neither does QMetal.

**Divergence boundary.** The VMM display descriptor in the qdev-host plugin. On the arm64 VZ-shaped configuration
(`display-ppi` given) we published the apple-gfx.m three-timing list where VZ publishes one timing. The stale-box
behaviour itself is in guest WindowServer/SkyLight and is not repaired here. This change removes the input that
exposes it, the same way the reference does. Attribution: `QEMU_VIRTIO_DEVICE` (VMM descriptor).

**Why root cause, not correlation.** The box equals the boot timing's pixels (1440x1080, DPTimingModeId 1001) in
1x and 2x. It does not follow a later scaled mode (1344x1008 on 1001). It exists only after a timing change, which
a single-timing list cannot produce. A host remedy outside the reference, such as a hot-plug or display-changed
notice after a guest timing change, was not chosen: the reference sends none.

**Scope choice.** The change is tied to `display-ppi` and not to the personality. `display-ppi` is the plugin's
"describe the display as VZ does" switch (pixelsPerInch of VZMacGraphicsDisplayConfiguration). The 0xeeee stock
personality also serves the x86 apple-gfx reference stack, whose three-mode list must stay. Not tied to the
`display-modes=follow` UI path: that path already gives a one-mode list (`pvg_ui_info_mode_list`).

## Verification

- Native test `make uniq-vgpu-display-size-test` (pvg_display_size_test, production `pvg-display-size.c`):
  - RED on main's display-size code: 5 of 48 failed. That run used a scratch shim giving main's realize list
    (`pvg_display_configured_modes` whatever the ppi). Failures: 72/80/144 ppi installed 3 modes; 2880x1800 @ 212
    installed 3; realize with ppi created 3.
  - GREEN: 48/0. ASan+UBSan: 48/0.
  - New cases: VM 102 tuple 2880x1800 @ 212 ppi gives one timing at 60 Hz, 345.87170 x 216.16982 mm, guest
    35 x 22 cm; realize gives the one timing with ppi and the apple-gfx list without.
- `uniq-vgpu.c` and `selftest.c` compile clean (`-fsyntax-only -Wall -Wextra`, QMetal main a173fb8b1 headers).
  - Selftest `display-ppi` expectations updated: log line `configured list [1920x1080] (VZ's single timing)`, and
    IOSFC_DATA 1920x1080 then 0. QMetal reads IOSFC_DATA index >= mode_count as 0, qmu_session.cpp:25761.
  - **Not run here:** the selftest needs a main libmlapi; it belongs to the package gate.
- **Runtime, not done (deployment gates):** arm64 package from main, then VM 102 with `display-ppi=212` (and
  retain-two/D1 per the KMS gates). Expected:
  - guest ioreg shows one timing (DPTimingModeId of 2880x1800 only), Default = 1440x900 HiDPI;
  - after setid sweeps (1344x1008, 1440x1080-scaled, 1440x900) the doorbell max-pos reaches ~2800x1700 with no
    (10,10) degeneracy (QMP abs sweeps, the D-B awk);
  - the owner sees the cursor across the whole panel.

## Prediction for `display-ppi=212` alone, on main before this change

- With 2880x1800 @ 212 ppi the guest's size is 35 x 22 cm (16:10). WindowServer's native/Default is the 2880x1800
  timing (1440x900 HiDPI), as `test_configured` already shows for 16:9. So the boot timing is the panel and the
  latched box is the full panel: that config alone avoids the symptom for boot and for every scaled mode.
- What is left without this change: the 1440x1080 and 1280x1024 timings stay selectable. A guest that switches to
  one of them is covered inside it. But if it then switches back to the 2880x1800 timing after a boot in a small
  timing, the box would be the boot timing's pixels again. That is unproven: it needs a boot in a small timing, so
  only a reboot after choosing one, as WindowServer persists the mode. This change removes those timings, so no
  timing switch is possible at all.

## Debt kept

- Guest-side: the WindowServer stale cursor region on a real timing switch stays unexplained. SkyLight arm64e 25G83
  is not decompiled; its cryptex was deleted after the 25G83 pack.
- VZ HDR flags (`setSupportsEDR:`/`setSupports10bpc:` on the mode) are not modelled; `display-ppi` has no HDR input.
- Steelbrain (`/srv/project/_l39_reims/reims-src`, docs/graphics-kext/design.md:453-465, 4880-4905) was read as a
  lead only (clean-room). Its `DISPLAY_CHANGED` hot-plug republish is for host-initiated list changes. Its
  IOHIDSystem `getBoundingRect` is the x86 IOFramebuffer cursor path; IOMobileGraphicsFamily 25G83 has no IOHID
  reference.
