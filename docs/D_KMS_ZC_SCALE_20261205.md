# KMS-ZC-SCALE: a non-native guest mode on --kms is zero-copy and scaled to fit (lane L49, 2026-12-05)

## FIX_CANDIDATE

- **Symptom and stage.** The owner ran VM 102 (macOS 25G83, uniq-vgpu, `--kms` on the laptop's eDP-1 2880x1800@120)
  and set the guest to 1440x1080 in System Settings -> Displays. The result was a "small picture". The host logged
  `kms: mode 2880x1800@120 on eDP-1 (centered in preferred), guest 1440x1080 at +720+360`.
  - Stage: the qdev-host KMS sink, `kms-sink.c` `scanout_set` on origin/main 6bd8949. A guest size without an exact
    connector mode leaves zero-copy and takes the copy path, which copies frames into a mode-sized dumb buffer, placed
    1:1 at the centre.
- **Expected behaviour.**
  - Owner brief, 2026-12-05: the guest's own buffer is scanned out zero-copy and scaled to fit, keeping its aspect
    ratio, with black bars. The KMS plane's src rect is the guest size and its crtc rect is the aspect-fit destination.
    Exact modes are unchanged. A refused scaling keeps today's behaviour and is logged once with the reason. The cursor
    position and hotspot are mapped through the same scale.
  - Owner directive, 2026-11-23: no copy of the frame into a surface, universally.
- **Actual behaviour.** The guest frame is copied (`copy_dirty_at`) into a 2880x1800 dumb buffer at +720+360. Nothing
  is scaled, and zero-copy is off for every non-native mode.
- **Divergence boundary.** `scanout_set` gates zero-copy on `exact`, and the only non-exact placement it knows is the
  1:1 centred copy. The KMS plane's scaling is never requested.
- **Runtime evidence.**
  - The owner's host log line above.
  - Read-only debugfs on 172.16.66.180, 2026-12-05, kernel 7.3.5-1-pve, DPU rev 0xc0020000 (12.2 glymur):
    - plane-0, the primary of crtc-0, scans a qdev-host dumb fb of 2880x1800 (`imported=no`, the copy path) on
      `sspp_8` (DMA0).
    - The cursor plane-8 is on `sspp_9` (DMA1).
    - SSPPs 1-4 (VIG) have a `scaler_blk`, version register 0x3004, i.e. QSEED. SSPPs 9-14 (DMA) have none.
    - The CRTC `background_color` is opaque black.
- **Reference: DRM and DPU behaviour** (Linux v7.3 sources):
  - `drm_mode_page_flip_ioctl` flips `crtc->primary`. It keeps that plane's src/crtc rectangles and checks the new fb
    against src (`drm_framebuffer_check_src_coords`).
  - A legacy SETCRTC resets the primary plane to the whole mode (`drm_atomic_helper_set_config`).
  - An atomic commit is all or nothing.
  - DPU limits:
    - Upscale is limited to 20 and downscale to 4 (`dpu_plane_atomic_check_nosspp`).
    - A pipe without a scaler refuses any scaling with -ERANGE (`dpu_plane_atomic_check_pipe`).
    - With `dpu_use_virtual_planes` (default true) a scaled plane is given a VIG SSPP (`dpu_rm_reserve_sspp`). Virtual
      planes are on here: the cursor plane is on DMA1, not on its static DMA4.
    - The filter is bilinear (`_dpu_plane_setup_scaler3`: `DPU_SCALE_BIL`). There is no SCALING_FILTER property.
- **Root cause, not correlation.** The small picture is exactly the 1:1 centred placement that the code computes
  (`ox = (2880 - 1440) / 2 = 720`, `oy = 360`), and that placement is the only non-exact branch. The copy happens
  because zero-copy requires `exact`.
- **Change** (`kms-sink.c` only):
  - Non-exact geometry with zero-copy allowed and a memfd:
    - `aspect_fit()` computes the largest centred rectangle of the guest's aspect inside the preferred mode.
    - `zc_modeset()` makes one atomic commit (`scaled_commit`): connector CRTC_ID; CRTC MODE_ID and ACTIVE; and the
      CRTC's primary plane with FB_ID = the slot import, SRC = the guest size in 16.16, CRTC = the fit rectangle,
      ALLOW_MODESET.
    - The primary plane is the one bound to the CRTC, else the crtc_index-th primary plane. This matches
      `dpu_crtc_init(primary_planes[i])` and `drm_crtc_init_with_planes`.
    - Slot changes stay legacy page flips (KMS-ZC-FLIP-01). The plane keeps its rectangles.
  - Refusal, at any of these points, returns to today's copy path (1:1 centred):
    - the client cap (a non-atomic driver);
    - property or plane lookup;
    - the commit itself (e.g. ERANGE).
    - One line per refused geometry names the geometry and the reason. The refused import is freed.
  - Exact modes keep the legacy SETCRTC path, byte for byte.
  - Cursor (hardware plane only):
    - The guest's glyph is kept and rendered at the scanout's scale into the buffer the plane does not hold, using the
      same bilinear filter as the plane, on premultiplied ARGB with pixel centres.
    - The hotspot is scaled with it.
    - MoveCursor places the scaled pointer (top-left + hotspot) minus the scaled hotspot.
    - A change of scale re-renders the glyph into the other buffer, then SetCursor2. The bound buffer is never
      rewritten.
    - The software cursor (copy path only) is unchanged.
- **Verification plan.**
  - Native tests through the production `kms-sink.c`: `tools/kms-zc-scale-test.c` (SC-01..15), with a kernel-side
    model whose scope is stated in its header.
  - The existing KMS suites must stay green: kms-cursor-test, the E-01 enumeration, the dump test,
    preferred-fallback and kms-zc-flip-test.
  - ASan+UBSan.
  - The stand run on VM 102 is scheduled by the coordinator; the steps are in the audit request.

## R2 (QMAC ruling 20261205T133721Z, CHANGES_REQUESTED)

1. **The primary plane** comes only from the target CRTC's own association, checked in this order:
   - the one primary plane bound to the CRTC now, which is remembered;
   - if the CRTC is unbound, the remembered plane, provided it is still unbound;
   - otherwise the one compatible unbound primary, if there is exactly one.

   A primary plane bound to another CRTC is never taken. If none of these applies, the plane is "not identifiable"
   and the sink falls back to the centred copy.

   Pinned by:
   - SC-16: a dedicated primary of a second CRTC;
   - SC-17: a plane bound to another CRTC that is listed first;
   - SC-18/19: two unbound primaries, without and with a remembered association.
2. **A refused scaled transition is terminal.** It starts when the scaled re-commit after 3 refused flips is refused
   too, or after 64 refused flips including EBUSY. `zc_scaled_to_copy()` then takes the copy path with the wanted
   frame:
   - the imports go only after the copied SETCRTC is acknowledged;
   - if that SETCRTC is refused as well, the old import stays on screen, nothing is wanted, and the host's fetch gate
     opens;
   - one log line per geometry.

   Pinned by:
   - SC-20: the copy path, then the next mode is scaled again;
   - SC-21: the copy is refused too, then the next frame advances;
   - SC-22: EBUSY once is retried; EBUSY without end is bounded.

   Exact modes keep their retry behaviour, covered by the existing Z and E-01 tests.
3. **Cursor at large scale.** A scaled glyph larger than the cursor plane is drawn at the largest uniform scale that
   fits, logged once per image and scale. A valid source hotspot is rounded at that scale and bounded by the drawn
   glyph dimensions. The cursor move subtracts this actual rendered hotspot from the mapped guest pointer. A rescale
   that finds no free buffer keeps the last glyph with its own hotspot, so the pointer still lands right. The new
   scale is retried at the next event without a new DEFINE.

   Pinned by:
   - SC-23: the boundary, a 64x64 glyph exactly at the plane size;
   - SC-24: 17x17 at x4;
   - SC-25: 16x16 and 16x8 at x9;
   - SC-26 checks a failed rescale.
   - SC-27 checks a 128x64 glyph fitted to 64x32, with source hotspot (127,63) mapped to the visible pixel (63,31).

   The R2 audit observed that rounding the last source pixel at half scale placed the hotspot at (64,32), beyond
   the fitted raster. `cursor_render` uses the dimensions returned by `cursor_fill` to bound the rounded hotspot.
   SC-27 checks the full raster and the screen pointer position (618,272) through the native software model.

## R3 (QMAC ruling 20261205T141828Z, CHANGES_REQUESTED)

**Item 2** is taken as is from the auditor's donor `audit-fix/l49-edge-hotspot-20261205T1419Z` @ 52c878f (RED
a3fb864, GREEN 5487757; fast-forward).

**Item 1: the scanned slot stays in the producer's pair.** The contract is `QDP_F_SCANOUT_RETAIN2`: the plugin keeps
only the last two fetched slots unwritten. While a producer slot is on screen, the host's fetch gate must stay shut
until an acknowledged commit takes it off. R2 broke this in one place: after the copied SETCRTC was refused it cleared
the wanted slot, so the host could fetch a third slot while slot A was still scanned. That retired A, and the producer
could write it.

`zc_scaled_exit()` replaces `zc_scaled_to_copy()` and tries the display exits in order. The gate opens only after one
is acknowledged.
1. **The copied mode set.** It carries the wanted frame, centred 1:1. The imports are released after the SETCRTC is
   acknowledged.
2. **The CRTC off** (SETCRTC 0). The imports are released and the screen is dark. `resume_copy` then lets the host's
   next frame, through `kms_update`, set the copied mode again; this is retried per frame.
3. **Both refused: parked, the terminal state.**
   - The scanned import stays on screen and imported.
   - The wanted slot stays latched (`zc_want`), so the gate stays shut and the producer's pair is still {A, wanted}.
   - The exits are retried every `ZC_PARK_RETRY_MS` (1 s) until one is acknowledged. One line is logged.

`zc_ready_cb()`, the queued idle callback, now checks the live state: a flip in flight or a latched slot keeps the
host waiting. Before, a callback queued by an earlier scanout that left nothing in flight could release the wait of a
newer flip.

Pinned by:
- In `tools/kms-zc-scale-test.c`:
  - SC-20/21 now also check that the gate opens only when no import is on screen.
  - SC-21 is rewritten: the copy is refused and the CRTC off acknowledged, then the next frame resumes the copied mode.
    The R2 expectation was an open gate with A still scanned, which the auditor rejected.
  - SC-28: parked, a still-refused retry, then an acknowledged retry.
  - SC-29: a queued callback with a newer flip in flight.
- In the new `tools/kms-zc-scale-host-test.c` (`tools/run-kms-zc-scale-host-test.sh`): the production qdev-host.c
  display dispatch in front of the production kms-sink.c, with a retain-two producer of three same-generation slots.
  At every fetch and every producer write it checks that the slot on screen is one of the last two fetched.
  - SH-01/02: parked, then acknowledged.
  - SH-03: the CRTC off, then resume.
  - SH-04: the guest's scanout goes off and on, the queued callback is still pending, and a newer flip starts before
    it runs.

**Residual, not changed: a pre-existing hazard in the mode-change path.** It is the same in exact modes on main 6bd8949.
- The host does not wait after a mode change (`kms_sink_scanout`).
- If both the new zero-copy commit and the copied SETCRTC are refused, the old import stays on screen while the host
  goes on fetching.
- This is outside the scaled flip path ruled on here and is recorded as debt.

## Owner report 2026-12-05 16:52Z (VM 102, main 6bd8949): cursor only inside the old centred rectangle

**Report.** The guest went from 1440x1080, centred at +720+360, to 1440x900 HiDPI (2880x1800 px). It now scans out
exact and zero-copy, but the cursor was seen only inside about 720..2160 x 360..1440.

**Desk finding: `kms-sink.c` is not the cause**, neither on main 6bd8949 nor on this branch.
- The plane cursor has no clip rectangle; `MoveCursor` is `cursor.x + ox`, `cursor.y + oy`.
- Every acknowledged scanout sets `ox`/`oy` from `(mode - guest) / 2`: the exact zero-copy branch, the copied mode set
  and the same-mode re-placement. For a 2880x1800 guest in a 2880x1800 mode that is 0,0 in every branch.
- Each of those branches calls `cursor_sync`, which moves the plane at once.

**Pinned by `tools/kms-cursor-test.c` M-01..04**, at the fixture's scale (64x48 centred in 96x64, then 96x64 exact
zero-copy, then back). The cursor is re-placed at once and sits 1:1 anywhere in the mode, including outside the old
rectangle. These cases pass with main 6bd8949 `kms-sink.c` and with this branch's.

**Not tested here:** the full 2880x1800 copy path. Its dumb buffers exceed the model's 1 MiB per-buffer memory.

The next discriminators, for the stand, are in the R3 request addendum.

## Not changed: the guest's "Default" mode

The guest showed "1440 x 1080 (Default)". The plugin does not mark it.
- uniq-vgpu ignores the KMS EDID. Its mode list is 1920x1080 first (preferred bit), then 1440x1080 and 1280x1024.
- The default physical size is 400 x 300 mm (4:3). arm64 WindowServer takes the 4:3 mode as native and default
  (SMOKE-14 windowserver log; apple-virgl `analysis/20261130-FIX-CANDIDATE-ARM64-DISPLAY-PHYSICAL-SIZE.md`).
- This matches QEMU apple-gfx (400 x 300 mm), but not Virtualization.framework, whose size follows the configured
  pixels and PPI.
- The remedy already exists on main as the uniq-vgpu `display-ppi=` argument (with `xres=2880,yres=1800` for the
  panel's own geometry). It is a launch-configuration item for the coordinator, not part of this unit.

## R3 audit repairs

- **Refused replacement of an already scaled mode.** A smaller guest mode can use the same producer memfd and
  the same three slots as the old mode. SH-05 reaches production mode dispatch, refuses the new atomic and copied
  commits, and sees the next fetch retire the slot that the old scaled CRTC still scans. The import lives in DRM,
  while producer custody follows the retain-two pair. The sink now tries the existing CRTC-off exit after a refused
  copy setup. An acknowledged disable retires the import. When disable also refuses, the live parked state keeps the
  host fetch gate shut and retries the copy or disable against the same fetched frame. The gate opens only after
  replacement or disable. SH-05 checks the DRM slot, writable set and deferred fetch recovery. A disabled producer
  result carries no slot, so a failed explicit OFF still permits a subsequent ON as before (SH-06).
- **Retained cursor glyph.** If the alternate cursor buffer cannot be created when scaling ends, the last glyph keeps
  its scaled hotspot. Map the guest pointer through the current presentation geometry and subtract the hotspot of
  the glyph that is still bound. This applies to 1:1 placement too. SC-30 checks the old glyph's pointer during the
  allocation refusal and the 1:1 glyph at the same pointer after the next cursor event.
- **Clean host test.** The scaled host test target declares the generated Display1 header. Its existing generator supplies both host test inputs from the committed XML.

The original exact-only mode-change refusal remains debt. The disabled-result control covers a producer result
without a new buffer. An enabled buffer whose userspace mapping and subsequent CRTC disable both refuse remains a
separate failure combination. The arm64 package and the real-panel acceptance run remain deployment gates.
