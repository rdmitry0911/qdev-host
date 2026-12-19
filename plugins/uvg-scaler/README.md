# uvg-scaler

The host side of the paravirt scaler device that the stock arm64 guest kext `AppleM2ScalerParavirtDriver` binds
(apple-virgl lane L156 design, block B1, D-MIRROR-PANEL-FREEZE). A qdev-host plugin: a virtio-1.x modern PCI
device 106b:1a0b with one virtqueue. Type-1 requests (capabilities) are answered here; type-2 requests (transforms)
go to the scaler executor over channel USC1 (block B2, in QMetal). It is not part of `all` or of any package.

Name exception (owner, 2026-12-19): the guest class name and the PCI identity 106b:1a0b are what stock code matches.

## Build and test

    make vfu qdev-host            # top level: the vendored libvfio-user and the host binary (process test)
    make uvg-scaler-test          # top level: every native test + the shipped-object gates
    make -C plugins/uvg-scaler test gates SCRATCH=<dir for test sockets>

Plugin args: `executor-sock=PATH` (mandatory), `connect-ms=0..60000` (default 5000), `irq=msix|intx|auto`.
Without a reachable executor, setup refuses and qdev-host exits 1 before it realizes the device (design §4.3 (a)).

## Origin (clean-room; ported from these decompiles)

| code | origin |
|---|---|
| `usc_decide` (decision order) | S5 VirtualMachine.arm64e (macOS 26.2 25C56) FUN_1001c7998, scaler queue handler |
| `usc_needs_reset` | S5 FUN_10025ae2c (via FUN_10026a764 "needs reset for reason") |
| `usc_serve_caps` | S5 FUN_1001c7998 type-1 arm; S4 IOSurfaceAccelerator 25G83 `_IOSurfaceAcceleratorParavirtProcessGuestData` 0x1a08bce80 selector 0xb; S3 AppleM2ScalerCSC 26.3 `IOSurfaceAcceleratorClient::user_get_capabilities` 0xd060c |
| `usc_caps_encode` layout | S1 AppleM2ScalerParavirtDriver 26.3 `handleGuestToHostQueueEvents` 0x7978 (L156 TSV SC-CAPS-02); encodings from S3 `__ZL23scalerPropertiesExtents` @0x338c8 |
| `usc_prepare_transform` | S5 FUN_1001c7998 type-2 arm 0x1001c7b44..0x1001c7d54; S4 0x1a08bce80 type-2 zeroing |
| virtio transport registers | copied from `plugins/apple-videotoolbox` (debt D-SC-1) |
| `usc_virtq` | VIRTIO 1.x §2.7 (own code: indirect descriptors, writable totals, release fence) |
| `usc_exec` (USC1) | our own channel (debt D-SC-2), outcomes per design §4.3 / §4.6 |

Local decompiles: `/srv/project/_l156/ghidra/<program>/` (Ghidra run l156_scaler_20261219). Test oracle for the
caps layout: `scaler-caps-0x288-map.tsv` (a byte-identical copy of the L156 TSV, sha256 64b7e754...6788).

## Holds

H1c is CLOSED (the 26.4.1 driver VM102 runs has the 26.3 wire contract; usc_wire.h).  Open: H-CAPS (ScalerVersion 0), H-FMT (BGRA8 only),
H-QC-OPTS (TSD flag bits counted, not interpreted), H-SYNC (the executor's), H-VZ-NIL (IDs outside 1..8191 ->
0xe00002c2). Each has a refusal path or a stated choice; see the file headers.
