# apple-videotoolbox — AppleGVA host backend (increments 1-2)

Host side of Apple's paravirtualized **VideoToolbox** codec device
(PCI `106b:1a03`), as a qdev-host plugin. Lane L-M2V03, 2026-11-16.

A multi-increment effort. Increment 1 brought up the host device skeleton +
the VA-API decode backend; increment 2 implemented the virtio split-virtqueue
ring state machine (the E2E connector the guest kext binds). All buildable and
unit-tested without a VM.

## Clean-room

Every file here is original, written from:
- the device/ABI contract in
  `analysis/20261115-APPLEGVA-VIDEO-HOST-CONTRACT.md` (apple-virgl commits
  `47f5ef89`, `18a6501c`; §7 is the F0-GVA verdict);
- the qdev-host plugin ABI (`qdp.h`) and libvfio-user headers;
- the H.264 / HEVC and libva (`<va/va.h>`, `<va/va_drm.h>`) specifications.

It does **not** copy, port or transcribe code from the reims reference
(`research/reims/**`, GPL/LGPL) or its QEMU `apple-videotoolbox-pci.c`. The
reims *docs* were read for the device **contract** (what Apple's host does)
only — the PCI identity, the two-queue transport, the 256-descriptor cap and
the >1 MiB sample limiter are facts about Apple's device, not reims's code.

## F0-GVA / why the guest half is blocked

Per §7 of the contract: on x86_64 Tahoe the VideoToolbox paravirt **userspace
ships** and the IOKit integration hook is Apple-defined, but the **kernel
kext** that binds PCI `0x1a03106b` is arm64e-only. So there is no x86_64
guest consumer yet; lane C must write that kext. Consequently **nothing here
runs end-to-end**, and this increment is unit-tested in isolation, as the lead
scoped it.

## Architecture (the three modules)

| file | role | state |
|---|---|---|
| `vtpv_proto.{h,c}` | codec-session **protocol handler**: parse submission messages (QUERY_CAPS / SESSION_CREATE / DECODE_FRAME / SESSION_END), enforce the transport limits, dispatch to a decoder-backend vtable, emit completions | **complete + unit-tested** (`test_proto.c`, 13 cases) |
| `vtpv_vaapi.{h,c}` + `vtpv_h264.{h,c}` | **VA-API decode backend** over libva on a DRM render node: display open, capability enumeration (→ D-GVA-2), decode config/context/surface pool, **real H.264 decode** (SPS/PPS/slice parse → VA parameter buffers → `vaBeginPicture`/`RenderPicture`/`EndPicture`), surface readback | **complete + tested live** on `/dev/dri/renderD128`: `test_vaapi.c` (lifecycle + caps) and `test_h264.c` (a minimal I\_PCM I-frame decoded and its luma verified byte-exact, 0/101376 mismatches on radeonsi) |
| `vtpv_virtq.{h,c}` | **virtio 1.x split-virtqueue mechanics**: desc table / available ring / used ring walk, chain gather (readable) + scatter (writable), retire, over a caller guest-memory map callback | **complete + unit-tested** (`test_virtq.c`): a synthetic ring drives a full submission -> handler -> completion round-trip, plus malformed-chain refusal |
| `apple-videotoolbox.c` | **qdp plugin**: presents PCI `106b:1a03` as a virtio-1.x device; BAR0 **common-config register file** (feature negotiation, queue select/size/enable, desc/avail/used programming), ISR, notify, MSI-X; tracks guest **DMA regions** (`dma_register`/`unregister`); on a submission-queue notify drains the ring into the protocol handler and emits completions onto the completion queue with the per-queue MSI-X | **complete + loadable** (`test_plugin.c` ABI smoke); E2E (guest kext + real decode) is the separate guest session's |

### The wire (D-GVA-2)

The host→guest **video-capability advertisement** (decision D-GVA-2) is a new
device-feature report, **not** a METAL_FEATURES bit (video is a separate
device). It lives in the completion of `VTPV_MSG_QUERY_CAPS` as a `vtpv_caps`
record: per codec, decode/encode flags, max dimensions, output pixel format.
`vtpv_vaapi` fills it from the live driver (here: H.264 + HEVC decode).

### Surface handoff

`DECODE_FRAME` completes with a `vtpv_decoded_desc` (surface id + dimensions +
`NV12`). That is the hand-off point to the GPU path; QMetal owns the
decoded-surface ⇄ GPU sharing (IOSurface / DMA-BUF) in a later increment. The
backend owns the surface and names it by id; `vtpv_vaapi_read_luma` is the
test's readback of it.

## Scope boundary — what is NOT in increment 1 (tracked)

1. **The virtio ring state machine** — avail/used rings, descriptor-chain walk,
   feature negotiation beyond VERSION_1. The BAR register map and queue
   semantics are laid out in `apple-videotoolbox.c`; walking a live guest's
   rings is guest-blocked (no guest consumer). The message protocol the rings
   carry is already complete and tested.
2. **HEVC per-frame decode** — H.264 decode is real and pixel-verified (above).
   HEVC's session lifecycle + surface hand-off are wired, but the HEVC
   access-unit → VA-buffer parse (`vtpv_h264.c`'s HEVC sibling) is the next
   codec increment.
3. **Encode** (this GPU exposes `VAEntrypointEncSlice` for H.264/HEVC),
   **NVDEC/NVENC** and **VideoToolbox** backends, the **M2 scaler** device
   (`106b:1a0b`), and the **conformance** suite — all later increments.

## Decisions

- **D-GVA-1 (reuse vs build):** the contract recommended adopting reims's
  device+backends. The lead directed **clean-room**, so this is built fresh
  from the contract — no Rust video stack, no GPL dependency, one C plugin in
  qdev-host's own model.
- **D-GVA-2 (capability advertisement):** see above — `vtpv_caps` in the
  QUERY_CAPS completion.

## PCI identity and interrupt line (plugin args, 2026-11-28)

| Arg | Default | Meaning |
|---|---|---|
| `vendor-id=`, `device-id=` | `0x1b36`, `0xeee2` | PCI identity (subsystem the same). The x86 eee1 guest kext matches 0xEEE21B36. The stock **arm64e** `AppleVideoToolboxParavirtualization` (25G83) binds Apple's `AppleVirtIOPCITransport` on `IOPCIPrimaryMatch 0x1a03106b`, so arm64 guests take `vendor-id=0x106b,device-id=0x1a03` |
| `irq=` | `msix` | `msix`: MSI-X, 3 vectors (unchanged). `intx`: INTA# only, no MSI-X capability. `auto`: both; MSI-X once the guest enables it, INTx otherwise. INTx is virtio's: the ISR status bit (0x1 queue, 0x2 config) plus the level line of `../uniq-vgpu/pvg-intx.h`. The driver's ISR read (read-to-clear, BAR0 0x1000) is the acknowledgement |

Test: `build/test-vt-identity` (in `make test`). The real `.so` runs on a real libvfio-user context with an
in-process vfio-user client. The test checks identity and capabilities per mode, the eventfd types each mode accepts,
the ISR reads and arg refusals; it needs no GPU. INTx assert/deassert itself is the shared state machine,
`make uniq-vgpu-intx-test`. A video INTx raise end to end (through the virtqueues) is not covered yet: the E1-4 runtime
check.

## backend=v4l2: a V4L2 stateful hardware decoder (arm64 iris VPU, L22 B1, 2026-12-04)

`backend=v4l2[,v4l2_dev=/dev/videoN]` (default `/dev/video0`; an empty value is the default) decodes on a V4L2
stateful mem2mem decoder (`vtpv_v4l2.c`), e.g. the Qualcomm iris VPU of the arm64 laptop. It is H.264 only and NV12
only, and it is never a fallback: an unusable node leaves the device without codecs, and `force_h264=1` is ignored
with it. A non-empty `v4l2_dev=` is accepted with `backend=v4l2` only.

**Served domain and terminal outcomes (B1 r2/r3, the QMAC rulings 20261204T144715Z and T153354Z).** `vtpv_v4l2.h` is
the contract:
- the device's enumerated CODED H.264 frame-size range with its step (H.264 selected on OUTPUT before NV12 is
  looked for on CAPTURE), capped at 4096 and published 16-aligned; a device without a range, or with a step that
  leaves 16-aligned coded sizes off the grid, is refused; descriptions are checked by their coded size;
- the CAPTURE compose rectangle at its origin and the plane `data_offset`, with the payload checked per picture;
- the old sequence drained to its LAST buffer on a resolution change; (B1 r5) a LAST is classified before its
  buffer is held or requeued, no buffer of the retired CAPTURE generation is held, requeued or published (the unit's
  picture there fails the unit), and the new pool is queued only after CAPTURE STREAMON;
- (B1 r5) an ERROR CAPTURE buffer fails its unit at once (VT-V4L2-ERR-01); a drain the firmware drops across a
  resolution change ends at the unit's bound with a clean reset (qualification hold, never a hang);
- a picture the decoder holds is drained (`V4L2_DEC_CMD_STOP`, then START only once the LAST buffer and every
  OUTPUT buffer queued before the STOP are dequeued) within the unit's bound;
- a fatal condition (POLLERR, a failing dequeue on either queue) reopens the instance, which first receives every
  held parameter set (avcC and later in-band, latest per id), and recovery waits for an IDR;
- carried non-picture units are bounded at 64 KiB; nothing of a refused unit is stored, and after a discarded
  carry the next picture unit gets the whole store; a picture unit refused (oversized, or an inter unit waiting for an
  IDR) empties the carry, whose SEI was its own;
- a refused parameter change (SPS outside the admission, a parameter set over 1 KiB, one after a slice -
  V4L2-ADMIT-03) fails its unit and every following unit until an admitted SPS, then decoding resumes at an IDR
  (VT-V4L2-RESYNC-01); a unit malformed only by its framing does not start that, and the parameter sets of an inter
  unit waiting for an IDR are committed (VT-V4L2-IDR-01).

**Admission (V4L2-ADMIT-01).** The Apple contract wants each unit's picture before the next unit, in decode order. A
stateful V4L2 decoder outputs display order, and the shipped iris has no decode-order control (apple-virgl
`evidence/runs/l22-laptop-hwvideo-20261204/b0/RESULT.md`). So only streams whose every SPS has
`pic_order_cnt_type == 2` are admitted (output order = decoding order, H.264 8.2.1.3), in 4:2:0, 8-bit, progressive.

**Decode-order output (V4L2-ADMIT-02, B1b r2, the QMAC ruling 20261204T154028Z).** Served only for the Qualcomm iris
driver (`VIDIOC_QUERYCAP` driver `iris_driver`) with the apple-virgl decode-order patch (2c33f88daf; the laptop module
srcversion `DC927330716BE35E391ABBF`, the osx-over-proxmox build of that patch); any other driver's controls are never
touched. The backend requests `V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE=1` with `..._DISPLAY_DELAY=0` before
OUTPUT STREAMON and reads both back with `VIDIOC_G_CTRL` (S_CTRL's value is write-only): ON (1/0) admits
`pic_order_cnt_type` 0 too (type 1 stays held); otherwise ENABLE 0 is requested and must read back 0; an instance whose
state is neither is refused and demotes the device for the rest of the handle's life (no reordering stream is admitted
again; B1b r3). The driver name is necessary, not sufficient (B1b r3): the probe touches the controls only when the
device also drains (TRY_DECODER_CMD STOP/START) and `VIDIOC_QUERYCTRL` describes both as the patched source creates
them (ENABLE boolean 0..1, DELAY integer with 0 in range, neither disabled, read-only nor write-only). Up-line: "decode
order yes (iris_driver, confirmed by G_CTRL)" / "no (iris_driver, control state unproved: refused)" / "no (iris_driver,
not confirmed)" / "no". The `vtpv_v4l2.h` contract cites the iris source for the control path and for CAPTURE-buffer
ownership (split mode: references in driver-internal DPB buffers, the CAPTURE buffer is the output copy; the guest gets
a copy). One picture per unit is still checked per unit (its own timestamp within the bound), not inferred. A
reordering session is never decoded in display order (its units fail instead); the shipped module has no such controls,
and there everything stays as above. `test-v4l2-payload DEV DIR:reorder` checks such a stream (decode
order, no drain); `gva-payload DIR annexb FILE.h264` turns an existing Annex-B stream into a payload with the oracle.
Any other stream is refused at open with `VTPV_ERR_UNSUPPORTED`, and the guest decodes it itself. An in-band SPS that
the admission refuses fails its unit.

Built wherever `<linux/videodev2.h>` exists; `VT_V4L2=0` leaves it out. Tests:

- `test-v4l2-admit`: SPS admission against spec-syntax fixtures, no device.
- `test-vt-identity`: selection and refusals; with V4L2 it installs the V4L2 boundary double into the plugin
  (its `vtpv_v4l2_set_sys`) for the plugin-level open, the up-line and the cleanup of a refused setup.
- `test-v4l2-engine [DEV PAYLOAD_A [PAYLOAD_B]]`: the production backend against `test_v4l2_double.c` (a
  deterministic V4L2 stateful-decoder boundary double: geometry, domain, resolution change, fatal and OUTPUT-dequeue
  reset, deferred pictures, carry bound, each with landed-pixel checks) and through the session engine + decode worker
  with the device's direct landing (two interleaved sessions, terminal outcomes); with a device, the engine part runs
  live on recorded payloads. Also built with ASan/UBSan. The double is not evidence of real decoder behaviour.
- `test-v4l2-payload DEV DIR... DIR:refuse`, live: MD5 against the x86 software oracle per decode index, through the
  vtable and the device's direct landing; also in-band parameter sets and two interleaved sessions. Payloads come from
  `gva-payload ... h264nob|h264nobhigh`.

## Build & test

Host dependency: `libva-dev` (VA-API headers; the runtime `libva2` +
`radeonsi_drv_video.so` were already present). Installed 2.22.0-3 to match.

```
# module unit tests (no VM): protocol handler, VA-API backend (live), H.264
# I_PCM decode (live, pixel-verified), plugin ABI smoke
make -C plugins/apple-videotoolbox test        # or: make apple-videotoolbox-test

# build the plugin into the qdev-host tree (needs the vendored libvfio-user)
make VIDEOTOOLBOX=1
```

The default `make` does not build this plugin (gated on `VIDEOTOOLBOX=1`), so
other lanes' qdev-host builds are unaffected.
