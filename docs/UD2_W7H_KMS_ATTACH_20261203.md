# UD2-W7H: bind, unbind and move a monitor on a running device (UD-2 D1, host side)

Status: source-complete with native tests against a DRM card double. No runtime gate has run.
Design: apple-virgl `analysis/20261203-FIX-CANDIDATE-UD2-DISPLAY-ATTACH.md` sections 3-4 and
`analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md` sections 2.6-2.7. Lane receipt: apple-virgl
`evidence/runs/ud2-w7h-kms-attach-20261203/RECEIPT.md`; hardware inventory `evidence/runs/ud2-hw-inventory-20261203/`.
QMAC gate receipts: apple-virgl `evidence/runs/ud-qmac-qdevhost-20261203/w7h/`.

This range sits on UD1-W6 r2 (`docs/UD1_W6_HOST_SHIM_20261203.md`). The only textual overlap was the control-socket usage
line in `qdev-host.c`, which now lists both the `kms` and the `core` verbs.

## 1. Contract

- **`kms-bind.c` / `kms-bind.h`:** the binding controller, main-loop only, with no qdev-host dependency (it compiles
  into a reloadable core unchanged).
- **`kms attach /dev/dri/cardN:CONNECTOR [copy] [follow|no-follow] [take-console]`:**
  1. sysfs probe before any open (the first opener of a primary node becomes master): the connector exists and is
     connected, and no fbcon console is on the card (card fbdev, a bound frame-buffer vtconsole, `FBIOGET_CON2FBMAP` for
     consoles 1..63; an unreadable map counts as a console). `take-console` overrides.
  2. `kms_open_ex`: open, `drmSetMaster` (EBUSY = another master: refused), connector connected, a CRTC that lights no
     other connector; any failure drops master and closes.
  3. The sink joins the feed; the current scanout and cursor are replayed once; a 1 s connector poll starts; the
     provider event fires; with `follow`, one `ui_info` with the preferred mode and physical size.
- **`kms detach`:** poll stopped, sink leaves the feed first, then `kms_close` (cursor plane cleared, CRTC restored,
  buffers released, DropMaster, close), provider event. The guest is untouched and keeps its size.
- **`kms status` / `kms monitor`:** state, mode, path (`copy|zero-copy|none`), the zero-copy refusal step and errno
  (`zc=addfb2:EINVAL`), flips, generation; connector modes, mm, serial, name, EDID length.
- **S3, size authority (coordinator default: an attached monitor's mode wins over console resize requests):** while a
  monitor bound with `follow` is attached, Display1 SetUIInfo and control `uiinfo` resizes are refused with -EBUSY;
  the control reply names the reason.
- **Core-reload record:** `kmsb_export` records `{spec, opts}` and detaches; `kmsb_import` re-attaches.
- **`--kms`** at start stays a legacy start-time attach with its old behaviour (QH-KMS-13).
- **pve/qdevctl:** `display-attach`, `display-detach`, `display-move` (A detached and confirmed, then B attached with
  A's options; B refusing re-attaches A), `display-status`; `kms=`/`kms_copy` persisted. The verb is `core kms` when the
  device's core answers it, else `kms`; the W6 production core answers `core kms status` with an error, so `kms` is used.

## 2. Provider API for UD2-W7K (D2)

`kmsb_monitor()` snapshot and `feed.monitor_changed` event: generation, attached, connected, card, connector, mm,
EDID serial and 0xFC name, up to 128 modes (refresh from clock/htotal/vtotal, preferred flag), raw EDID.
`kmsb_guest_modes()` gives the guest list (preferred first, progressive only, duplicates removed at the page's
precision). Coordinator default for EDID: only the stock protocol fields (modes, name, serial, physical size) reach the
guest; the guest builds its own EDID.

## 3. Scan-out oracle (amdgpu, Linux v7.0 source)

A foreign (udmabuf) import gets no GTT domain, so `drmModeAddFB2` returns EINVAL and the path falls back to copy; the
same holds on the APU. Observed on VM103: `zero-copy: drmModeAddFB2 3840x2160 pitch 15360 offset 0: Invalid argument`,
then the copy path. A linear scan-out pitch must be a multiple of 256 bytes.

## 4. Evidence identities

| Item | Value |
|---|---|
| base | UD1-W6 r2 head 32c730e (on qdev-host main 41f53da) |
| RED | tests + `kms-bind.h` contract (lane 5f43dc1, rebased) |
| GREEN | lane 5819035, rebased; QH-KMS-01..13 71/0; kms-cursor 98/98; E-01 0 failed; display1-uiinfo 7/7; scanout-flip PASS; python display_move 8/8, reboot_policy 9/9, reboot_relay 11/11 |
| doubles | DRM card double, sysfs fixture tree, CON2FBMAP double, control client: the DRM uAPI and kernel rules only, not GPU, monitor or E2E evidence |

## 5. Holds and debts

- K-core feed adapter (the binding inside the reloadable core behind `core kms`, UVGH tag `KMSB`, core-side display feed,
  S3 inside the core): not written here; debt. Until then the binding lives in qdev-host.
- Runtime gates (not run): R0 eeee control on a free RX 6600 connector, R1 VM145 same-GPU with a move, R1x cross-GPU on
  the Raphael iGPU, K-core 4K DP-2 E2E. For R1x the user decided (D-HW-IGPU, «Консоль на serial») that pve-asrock's
  host console leaves the iGPU (fbcon unbind, `console=ttyS0`), so attach on the iGPU needs no `take-console`.
- Known limits: a different monitor plugged into a bound connector keeps the old centering fallback mode until
  re-attach; attach runs the modeset and one full copy synchronously on the main loop (unmeasured); non-fbcon consoles
  are covered only by the kernel's EBUSY on master.
