# UD2-W7H: bind, unbind and move a monitor on a running device (UD-2 D1, host side)

Status: r4 under audit; the r3 review identified ten outstanding source issues. The node identity repair below
addresses only the pathname replacement part of item 1. No W7H runtime gate has run.
Design: apple-virgl `analysis/20261203-FIX-CANDIDATE-UD2-DISPLAY-ATTACH.md` sections 3-4 and
`analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md` sections 2.6-2.7. Hardware inventory: apple-virgl
`evidence/runs/ud2-hw-inventory-20261203/`.
The original r3 receipts are in apple-virgl `evidence/runs/ud-qmac-qdevhost-20261203/w7h-r3/`. The filed r4 receipts
are at AppleVirgl `e5249cc973:evidence/runs/ud-qmac-qdevhost-20261203/w7h-r4/`; they retain their original source
and run identities. The `w7h/` (r1) and `w7h-r2/` directories hold superseded receipts.

The filed r4 is `fe30ab9..a9d8967` on UD1-W6 r4; that W6 candidate is also under audit. The r3 W7H range and r4 have
the same stable patch ID. The final stack and its evidence must be checked against the accepted W6 head.

## 1. Contract

- **`kms-bind.c` / `kms-bind.h`:** the binding controller, main-loop only, with no qdev-host dependency (it compiles
  into a reloadable core unchanged).
- **`kms attach /dev/dri/cardN:CONNECTOR [copy] [follow|no-follow] [take-console] [gen=N]`:**
  1. The card probe obtains an `O_PATH` handle without opening the DRM device. `fstat` must show a DRM character
     device (major 226); its card name is the sysfs name of that device number (`/sys/dev/char/226:M`), which must
     be a primary `cardN` node. Every later check uses that name; the handle stays open through the probe.
  2. The connector exists and is connected.
  3. The console probe, before a master-capable DRM open (the first opener of a primary node becomes master): the card's fbdev
     nodes (`device/graphics/fbN`; no graphics directory under a readable device directory means no fbdev), a bound
     frame-buffer vtconsole, and `FBIOGET_CON2FBMAP` for consoles 1..63. A console on the card refuses. So does a
     state that cannot be read: no device directory, no vtconsole list, an unreadable vtconsole entry, an unreadable
     map, or more than 8 fbdev nodes. `take-console` overrides both.
  4. `kms_open_ex`: open `/proc/self/fd/N` for the pinned node; the path handle is then closed. If reopening is
     unavailable the attach refuses. The opened file must still have the probed `fstat` rdev. Then `drmSetMaster`
     (EBUSY = another master: refused) and the connector connected. The pin removes a pathname replacement race;
     device re-registration and console or connector changes during the probe are separate, unqualified cases.
  5. The CRTC comes from a qualified inventory: every other connector and its encoder are read; one that cannot be
     read refuses (`-EIO`). Occupancy is kept per CRTC index, with no cap on connectors or clones. The pick is the
     connector's own CRTC when no other connector shares it, else the first CRTC one of its encoders can drive
     (`possible_crtcs` bit i < 32) that lights no connector (`-EBUSY` when none). The route before any change is
     kept: the connector's CRTC, that CRTC's mode, fb and position, every connector it lights, and DPMS. Any failure
     restores DPMS, drops master and closes.
  6. The sink joins the feed and the device's current scanout is replayed. When the device has a picture and the
     mode cannot be set (dumb buffers, SetCrtc), the attach is undone (sink removed, `kms_close_ex`) and refused with
     the step and errno; nothing is bound and no event fires. When the device has no picture yet, the reply is
     `ok attached ... no-scanout` and the mode is set with the first frame.
  7. Cursor replay, the 1 s connector poll, the provider event.
  8. With `follow`: one `ui_info` of the preferred progressive mode (`kmsb_guest_modes` first: never an interlaced or
     doublescan mode), with its physical size and its refresh in mHz. The monitor owns the guest size only when the
     device answers queued or unchanged. A refusal (no ui_info, `display-modes=fixed`, a refused mode such as non-60
     Hz on uniq-vgpu) leaves the size free and the reply says `refused: ...`. `status` reports `follow=` (requested)
     and `size_owner=` (accepted).
  9. The status reports the canonical spec `PATH:CONNECTOR`, also for a card-only start-time `--kms`.
- **`kms detach [gen=N]`:** poll stopped, then the sink leaves the feed first, then `kms_close_ex`:
  1. The cursor plane is cleared.
  2. The route comes back. When we used another CRTC than the connector's own, ours is switched off and the
     original CRTC gets its mode, fb and all its connectors again (a clone included). When we used the connector's
     own CRTC, that CRTC gets its saved state.
  3. DPMS is restored, the buffers are released, then DropMaster and close.
  4. The provider event fires. A step the kernel refuses makes the reply `ok detached-degraded CARD:CONN restore
     refused: cursor=E crtc=E dpms=E` (return `KMSB_DETACH_DEGRADED`). The binding is still released (master
     dropped, fd closed).
- **`gen=N`:** a mutation is refused (`err stale`) unless the binding is at generation N (the status's `gen=`).
- **Grammar bounds:** at most 8 words (`err too many arguments`). A repeated or conflicting option is refused.
  Replies are appended within the caller's buffer.
- **Connector poll:** a sysfs status change is published only with one coherent connector read: connection, modes,
  size and EDID from the same `GetConnector` and property read. A read that fails publishes nothing, keeps the old
  status and is retried on the next poll.
- **S3, size authority (user decision: an attached monitor's mode wins over console resize requests):** while the
  monitor owns the size, Display1 SetUIInfo and control `uiinfo` are refused with host code
  `UI_INFO_MONITOR_OWNED` (`ui-info-reply.h`), which lies outside the errno range. A plugin's own `-EBUSY` stays a
  plugin refusal in both replies.
- **Core-reload record:** `kmsb_export` records `{size, spec, opts}` and detaches. `kmsb_import` re-attaches from a
  record of exactly that size with a terminated, non-empty spec. A detached record must name no output. Anything
  else is `-EINVAL`, with nothing touched.
- **`--kms` at start:**
  - Without `--kms-policy`: the legacy start-time attach with its old behaviour (QH-KMS-13; configs saved before r3).
  - With `--kms-policy strict[,follow|,no-follow][,take-console]` (written by qdevctl): the same probe and refusals
    as `kms attach`. A refusal leaves the device running without a monitor. `follow` is asked again after the
    plugin's setup (`kmsb_follow_retry`).
- **pve/qdevctl:** `display-attach`, `display-detach`, `display-move`, `display-status`.
  - An explicit `--id` must be a device that takes a monitor.
  - `kms=`, `kms_copy` and `kms_policy` are persisted. `build_args` passes `--kms-policy` only when it is saved.
  - Move qualifies both ends before any change: both take a monitor, A drives a canonical `/dev/dri/cardN:CONNECTOR`
    (a card-only legacy spec is refused untouched), B drives none, and both generations are read. Then it detaches
    A and attaches B, each pinned to its generation. Replies are typed: a delivered `err` is a refusal; a lost or
    malformed reply (a bare `ok` included) is reconciled from the device's status. A refusal by B attaches A again.
  - Move saves B's config before clearing A's, so every partial failure leaves at least one saved owner and the
    error names the next step. `save_conf` writes through a private temporary file in the config directory.
  - The verb is `core kms` when the device's core answers it, else `kms`. The W6 production core answers
    `core kms status` with an error, so `kms` is used.

## 2. Provider API for UD2-W7K (D2)

`kmsb_monitor()` snapshot and `feed.monitor_changed` event: generation, attached, connected (from the same DRM read as
the modes), card, connector, mm, EDID serial and 0xFC name, up to 128 modes (refresh from clock/htotal/vtotal,
preferred flag), raw EDID. `kmsb_guest_modes()` gives the guest list (preferred first, progressive only, duplicates
removed at the page's precision). Coordinator default for EDID: only the stock protocol fields (modes, name, serial,
physical size) reach the guest; the guest builds its own EDID.

## 3. Scan-out oracle (amdgpu, Linux v7.0 source)

A foreign (udmabuf) import gets no GTT domain, so `drmModeAddFB2` returns EINVAL and the path falls back to copy; the
same holds on the APU. Observed on VM103: `zero-copy: drmModeAddFB2 3840x2160 pitch 15360 offset 0: Invalid argument`,
then the copy path. A linear scan-out pitch must be a multiple of 256 bytes.

## 4. r3: the complete defect list of ruling 20261203T115254Z

| item | change | native / python cases |
|---|---|---|
| 1 console and card identity, persisted policy | device-number card probe, opened-file rdev check, tri-state console probe, `--kms-policy`, `kms_policy` saved | QH-KMS-08h-k, 14a-f; python strict policy saved/replayed, older config legacy |
| 2 CRTC inventory and route | qualified inventory, per-index occupancy, route + DPMS kept and restored | QH-KMS-15a-f |
| 3 failed display operations | replay must set up or the attach is undone; `detached-degraded` | QH-KMS-01b-d, 03b-c |
| 4 follow owner | preferred progressive mode with refresh; owner only after acceptance; `UI_INFO_MONITOR_OWNED` | QH-KMS-06e-j; display1-uiinfo 15/0 |
| 5 move | qualified ends, canonical spec, gen pins, typed replies with reconciliation, B-first config, private temporary file, `--id` qualified | python DisplayMoveR3 (13 cases) |
| 6 connector refresh | one coherent read or nothing published, retried | QH-KMS-10b |
| 7 bounds | bounded append, 8-word limit, conflicting options, exact KMSB record checks | QH-KMS-11b-f, 12b-d |
| 8 evidence identity | this section and the header name `w7h-r3/`; the request names the committed files | - |

### Auditor follow-up: degraded-detach operation errors

Each refused cursor, CRTC or DPMS restoration now retains the errno at that operation's return. The route still
attempts both CRTC operations for a moved clone and reports the first CRTC failure. Previously a `-1` return could be
interpreted after a later call had replaced `errno`, causing the detached-degraded reply and cursor log to name the
wrong failure. Cleanup, master release and the degraded terminal are unchanged.

The production sink and binding were exercised with the native DRM/sysfs double: QH-KMS-03d sets a cursor failure
to `EPERM`, a CRTC failure to `EACCES` and a DPMS failure to `EIO`; QH-KMS-03e gives the two clone-route operations
different `-1`/errno failures. On the prior source `078871d` the unchanged test had 146 checks and two failures,
reporting the later `EIO` for both earlier cases. After the repair it passed 146/146, preserving `EPERM`, `EACCES`
and `EIO` independently and retaining the first CRTC error. Test source SHA-256 for both runs:
`d86936d0cef78afff2139c1e4ee6fdb1f8067768ac4636dad6c22145d4ed9617`. Exact source, commands and logs are in
AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/errno-red/` and `errno-green/`. These are component-double
observations, not real DRM, monitor, guest or E2E evidence.

An errno without a symbolic name is reported as its decimal number; `0` is reserved for success. Separate buffers
keep simultaneous unnamed errors distinct in the attach-cleanup and detach replies. QH-KMS-01f, 03f and 09b use
synthetic DRM errors to check both replies and status: the unchanged native test returned 170 pass / 3 fail on
`291ae0b` and 173/173 after the repair; qdev-host also built. The identical test source SHA-256 is
`78e11f5faac4ad128bffaeaa527f5cfc9af337045b42fdbd474ed3320164e8eb`. The bounded source and run receipts are in
AppleVirgl `evidence/runs/audit-w7h-review-holds-20261203T225232Z/errno-red/` and `errno-green/`. These synthetic
numbers do not establish that a real DRM device has returned them.

### Auditor follow-up: a failed scanout map is not an absent picture

qdev-host now retains the errno when an enabled plugin scanout cannot be mapped. Its internal KMS feed carries that
failure as a positive `map_errno`; the binding refuses the attach, removes the sink and releases ownership before an
unavailable pixel pointer reaches the sink. An actually absent or disabled picture still permits `no-scanout`. A
successful retry or an explicit disable clears the error, including after a failed slot flip. This changes the internal
`kmsb_scanout` callback record; the future K-core adapter and any binary/version-skew handling remain separate gates.

The production `disp_set_mode` and `kms_feed_scanout` run in a native test with a scoped map double, including normal,
failed and recovered maps, a failed slot flip and explicit disable. A real `mmap` failure checks the errno around
logging. The binding's QH-KMS-01e uses a DRM/sysfs double and suppresses only the invalid null-pixel sink call on RED;
GREEN must refuse before that call and release the card. With an added declaration for the test record and otherwise
unmodified production at `bed8397`, the feed test was 6 pass / 2 fail and the binding test 147 pass / 1 fail. The
same tests passed 8/0 and 148/0 after the repair; qdev-host compiled and the existing scanout-flip suite passed 22/0.
Exact test and source hashes, scaffold, commands and logs are in AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/scanout-red2/` and `scanout-green2/`. This is CPU component evidence, not
real DRM, GPU, monitor or E2E evidence.

### Auditor follow-up: cold-start failure cleanup

qdev-host registers its existing binding detach/restore path before attempting cold monitor admission. Ordinary process
exit on a later loader or VFU/plugin setup refusal now releases the binding; if registering cleanup itself fails, the
unadmitted binding is freed and startup stops before taking a monitor. `host_exit` uses the same one-owner release and
clears the pointer first, so a later normal exit callback does not free it twice; ABI-v2 `_exit` still follows the
explicit release. Uncatchable termination is outside this mechanism.

A native child-process test calls the real qdev-host startup and exit paths with binding, loader and VFU boundary
doubles. The unchanged test on `65ad964` passed the two existing `host_exit` controls and failed four cases: loader,
VFU creation and plugin setup refusals after cold admission did not free the binding, and a simulated cleanup-handler
registration refusal did not stop admission. After the repair it passed 6/0, and qdev-host compiled. The test source
SHA-256 for both runs is `c211b655c97d0f74dc75483cb8823c239c8cd40a4ec7f52b4765d549d0aa01a3`; the bounded commands,
scoped source and outputs are in AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/startup-red2/`, `startup-green/`
and `startup-green2/`. This test does not open a DRM device; the existing binding tests separately exercise detach and
restore with their DRM double. Real monitor restoration and E2E behavior remain unmeasured.

### Auditor follow-up: strict DPMS admission failures

Strict admission now refuses when the connector property list or a property descriptor cannot be read, or when the
requested DPMS-on operation is refused. It returns the first actual errno before publishing a sink. If DPMS-on already
succeeded before a later metadata failure, open cleanup attempts to restore the saved value; a refused restore is
reported separately while the original error remains the return value. The legacy admission path retains its earlier
behavior, and failure to read an EDID blob alone is not treated as unknown DPMS metadata.

QH-KMS-16a–h use the production binding and sink with a DRM/sysfs double: unreadable property lists and descriptors,
`-1`/errno and negative-errno setter refusals, restoration success and failure, error ordering, the legacy no-picture
control and an EDID-only failure. The unchanged test at `106b850` returned 150 pass / 6 fail; the repair returned
156/0. Test SHA-256 `c9d9e80f5f26ead881507ce998b3a09569097c8ab63989cc9d84c6f8d41b1ccf`; qdev-host built and the
cursor suite passed 98/0 on the same production sources before the final test-only expansion. The exact source,
commands and logs are in AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/dpms-red2/`, `dpms-green/` and
`dpms-green2/`. This is component-double evidence, not a real DRM or E2E run.

When a strict property-read error is already known, a later DPMS entry is no longer switched on. QH-KMS-16i places
an unreadable descriptor before the DPMS property and configures a refused restore: on `200c30b` the unnecessary
DPMS-on left the connector on after restore failed; the repair refuses without changing DPMS or publishing a sink.
The identical native test was 168/169 before and 169/169 after, and the qdev-host build passed. Its test source
SHA-256 is `281eebfc316b826540a5e4291ea33bf8ee10583ce67be79eee832dd35339938e`; source identities and bounded
receipts are in AppleVirgl `evidence/runs/audit-w7h-review-holds-20261203T225232Z/dpms-red/` and `dpms-green/`.
The existing DPMS-first restore and restore-refusal cases remain passing. This is a DRM-boundary double, not a
real connector or E2E measurement.

### Auditor follow-up: one connection status per provider generation

The sysfs poll remains a change trigger. A refresh is committed only when its DRM connector connection agrees with
that trigger; otherwise the prior status, provider snapshot and generation remain intact for retry. The hook and status
are then published with that accepted connection. Initial legacy attach likewise reports the connection of the DRM
connector actually admitted. Connected, disconnected and unknown remain distinct status values.

The production binding and sink were exercised with a DRM/sysfs double. QH-KMS-10c–e cover a successful but
disagreeing pair of reads, its matching retry, an unknown DRM connection and an initial legacy disagreement. The
unchanged test on `f7184c5` returned 157 pass / 3 fail; after the repair it returned 160/0 and qdev-host compiled.
Test source SHA-256 `0f6776968c2bb942547916df15b4553da26e33fcebb14d94031ee7059235b4a1`; exact source identities,
bounded commands and logs are in AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/status-red/` and `status-green/`.
The EDID identity follow-up is below; this test is not real hotplug, GPU or E2E evidence.

### Auditor follow-up: EDID ID from the connector snapshot

Initial admission and refresh now fetch the EDID blob using the property ID/value returned with the same DRM connector
observation as its connection and modes. The separate open-time property query remains responsible for DPMS admission;
its later EDID value is no longer combined with the earlier mode list. If the captured blob disappears before a
refresh can read it, no new snapshot or generation is published and the next poll can retry. Open retains its prior
partial-EDID behavior.

QH-KMS-10f–i exercise the production binding and sink with a DRM/sysfs double: a blob change after GetConnector at open
and at reconnect, disappearance of the captured blob and a subsequent retry, and invalid property-array/count results.
The unchanged test on `9827aea` returned 163 pass / 5 fail; after the repair it returned 168/0. Test SHA-256
`23349658fab714ed4931e00507f4ac7b657d1ddeefcd4e8f5085d3d27fb19e1e`; qdev-host compiled on the same production sources
before the final test-only expansion. Linux `drm_mode_get_connector` in the installed `/usr/include/libdrm/drm_mode.h`
is the UAPI basis for the returned mode/property arrays. Source identities, bounded commands and logs are in AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/edid-red2/`, `edid-green/` and `edid-green2/`. This double does not prove a
real hotplug or E2E result.

## 5. Holds and debts

- The independent r3 ruling `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261203T134142Z_QDEVHOST_UD2_W7H_KMS_ATTACH_R3.md`
  lists the remaining DPMS admission/restoration qualification, hotplug snapshot, control framing,
  move reconciliation/legacy rollback/persistence, cursor visibility and KMSB export defects. The r4 restack
  alone did not repair them. See the ruling for the exact preconditions and source locations.
- The pathname pin is checked in native QH-KMS-14a/c/g/i/j with a DRM boundary double, including refusal and handle
  cleanup. QH-KMS-14h separately verifies procfd inode identity on the real local filesystem after the old name is
  replaced and the pinned name unlinked. It does not exercise a DRM device or prove hotplug-generation identity.
  RED and GREEN receipts are under apple-virgl `evidence/runs/audit-ud2-w7h-r4-20261203/` and identify their own
  source and test inputs.
- A connector with no readable DPMS property, and legacy restoration when a later modeset can change DPMS after a
  refused explicit DPMS-on, remain unqualified. The strict cases above do not establish those outcomes.
- The libdrm GETCONNECTOR retry implementation and possible reuse of a numeric blob ID after the captured blob's
  lifetime ends remain qualification holds. The scoped double covers an old blob that remains available or disappears,
  not ID reuse or real kernel hotplug.
- K-core feed adapter: the binding inside the reloadable core behind `core kms` (UVGH tag `KMSB`, core-side display
  feed, S3 inside the core) is not written here; it is a debt. Until then the binding lives in qdev-host. Its
  production handover must qualify the provider's event count/rate bounds and callback reentrancy (the feed callbacks
  run on the main loop and must not re-enter `kmsb_*`).
- Runtime gates, not run: R0 eeee control on a free RX 6600 connector; R1 VM145 same-GPU with a move; R1x
  cross-GPU on the Raphael iGPU; K-core 4K DP-2 E2E. For R1x the user decided (D-HW-IGPU, «Консоль на serial») that
  pve-asrock's host console leaves the iGPU (fbcon unbind, `console=ttyS0`), so attach on the iGPU needs no
  `take-console`.
- Kept as holds:
  - real DRM, first-frame and K-core W7K interop;
  - EDID changes while the sampled status does not change;
  - follow on hotplug;
  - a different monitor plugged into a bound connector keeps the old centering fallback mode until re-attach.
- Known limits:
  - attach runs the modeset and one full copy synchronously on the main loop (unmeasured);
  - non-fbcon consoles are covered only by the kernel's EBUSY on master;
  - uniq-vgpu offers only 60 Hz, so follow on a monitor whose preferred mode is not 60 Hz is refused and the size
    stays free (eee1 VBL port E1).
