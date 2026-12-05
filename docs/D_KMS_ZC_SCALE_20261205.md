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

## Not changed: the guest's "Default" mode

The guest showed "1440 x 1080 (Default)". The plugin does not mark it.
- uniq-vgpu ignores the KMS EDID. Its mode list is 1920x1080 first (preferred bit), then 1440x1080 and 1280x1024.
- The default physical size is 400 x 300 mm (4:3). arm64 WindowServer takes the 4:3 mode as native and default
  (SMOKE-14 windowserver log; apple-virgl `analysis/20261130-FIX-CANDIDATE-ARM64-DISPLAY-PHYSICAL-SIZE.md`).
- This matches QEMU apple-gfx (400 x 300 mm), but not Virtualization.framework, whose size follows the configured
  pixels and PPI.
- The remedy already exists on main as the uniq-vgpu `display-ppi=` argument (with `xres=2880,yres=1800` for the
  panel's own geometry). It is a launch-configuration item for the coordinator, not part of this unit.
