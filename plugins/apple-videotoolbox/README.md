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

**Served domain and terminal outcomes (B1 r2, pending the subsequent QMAC changes-requested review).** `vtpv_v4l2.h` is the contract:
the device's enumerated H.264 frame-size range capped at 4096 (a device without a range is refused); the CAPTURE
compose rectangle at its origin and the plane `data_offset`, with the payload checked per picture; the old sequence
drained to its LAST buffer on a resolution change; a picture the decoder holds is drained
(`V4L2_DEC_CMD_STOP/START`) within the unit's bound; a fatal condition (POLLERR, a failing dequeue on either queue)
reopens the instance, which first receives every held parameter set (avcC and later in-band, latest per id), and
recovery waits for an IDR; carried non-picture units are bounded at 64 KiB.

**Baseline admission (V4L2-ADMIT-01).** The Apple contract wants each unit's picture before the next unit, in decode order. A
stateful V4L2 decoder outputs display order, and the shipped iris has no decode-order control (apple-virgl
`evidence/runs/l22-laptop-hwvideo-20261204/b0/RESULT.md`). So only streams whose every SPS has
`pic_order_cnt_type == 2` are admitted (output order = decoding order, H.264 8.2.1.3), in 4:2:0, 8-bit, progressive.

**Decode-order candidate (V4L2-ADMIT-02, B1b): HOLD, not deployable.** The current candidate writes
`V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY_ENABLE=1` and `V4L2_CID_MPEG_VIDEO_DEC_DISPLAY_DELAY=0` and reads both values
back before allowing type-0 SPSs. Type 1 remains held. A partial instance setup must be verified disabled or the
instance is refused. The probe does not write unreadable controls and verifies withdrawal before close. The up-line
reports only whether the pair was read back; it does not prove decode-order output.

Generic V4L2 low-delay controls do not establish one decode-order picture per submitted unit or the lifetime of a
CAPTURE buffer still used as a decoder reference. The candidate therefore requires a separately reviewed driver and
buffer-ownership contract before deployment. An earlier laptop receipt reports 60/60 and 30/30 exact pictures on the
owner-installed iris module with srcversion `DC927330716BE35E391ABBF`; it did not record hashes of the executed
binaries or establish the general reference-buffer lifetime. The shipped module has not been run with B1b, and this
audit revision has not been run live. `test-v4l2-payload DEV DIR:reorder` and `gva-payload ... annexb ...` remain available for an admitted future
verification; the boundary double is not real-driver evidence. An in-band SPS that admission refuses fails its unit;
its later parameter-state recovery is owned by the B1 R2 parent repair.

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
