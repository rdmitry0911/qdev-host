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
  9. The status reports the admitted `PATH:CONNECTOR`, also for a card-only start-time `--kms`. Its path can be an
     alias; the provider reports the actual sysfs card behind the pinned device.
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
- **Core-reload record:** `kmsb_export` records `{size, spec, opts}` and detaches, returning
  `KMSB_DETACH_DEGRADED` when restoration was refused after release. `kmsb_import` re-attaches from a record of
  exactly that size with a terminated, non-empty spec. A detached record must name no output and requires a detached
  destination; an occupied destination is refused without changing its binding. Other invalid records are `-EINVAL`,
  with nothing touched. The future adapter must carry the export result and qualify its wire encoding.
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
  - Move attempts to save B's config before clearing A's. An unsaved source or a failed save can leave saved
    ownership unconfirmed. Current cooperating qdev-host writers serialize each VM's config transaction; mixed-version
    or other nonparticipating writers, cross-VM crash recovery and a safe persistence retry remain open.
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

### Auditor follow-up: incomplete console enumeration

Strict admission now distinguishes a completed directory listing from a `readdir` failure when inspecting the card's
fbdev nodes and vtconsoles. An incomplete fbdev listing, or an incomplete vtconsole listing without an already-known
bound framebuffer console, yields unknown and refuses before the DRM open unless the caller gave `take-console`.
If a bound framebuffer console is already established, the existing fbcon mapping check still applies. The probe
clears errno before each directory read so that a normal end-of-directory is not confused with an earlier error.

QH-KMS-08m uses a scoped directory seam with the production probe and the existing DRM/sysfs double. The identical
native fixture SHA-256 `41ae588675c45b6060e5bd19dbcfcb17fa90915d6ba6b6245d1381f08a67a3c1` returned 216/220 on
`a2e6105` and 220/220 after repair. It covers errors before and after an entry in each directory, pre-open refusal,
explicit consent, stale errno on normal EOF, and a known-bound console. The production qdev-host build passed.
AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/console-enum-audit-20261204/{red,green}/` retains inputs and
bounded receipts. This is native component-double evidence, not a real DRM, GPU, guest, or E2E run.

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
reported separately while the original error remains the return value. Legacy admission keeps its earlier property-read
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

### Auditor follow-up: DPMS restoration after a modeset

Close now restores a captured DPMS property after either an explicit open-time change or a CRTC operation that could
have changed it. This includes legacy admission after a refused DPMS-on and the route restoration performed without a
scanout. Cursor, route, DPMS and release ordering remains unchanged. A refused DPMS restore is reported through the
existing degraded-detach terminal; a property that was never read remains a separate qualification hold.

The Linux 7.0.0-44 `include/drm/drm_connector.h` and `include/drm/drm_modeset_helper_vtables.h` describe atomic-core
DPMS handling and mode-related enable/disable behavior; the r3 ruling identifies the atomic helper implementation.
QH-KMS-16j–o use a scoped DRM double that models these possible mode effects. They cover initially OFF legacy admission
with and without scanout, initially ON strict admission, both OFF and ON restore refusals, and an untouched strict
no-scanout control. The identical test returned 200 pass / 5 fail on `a2099bc` and 205/0 after repair. Test SHA-256
`98c00607cb6b9d45634ce74ee51c5edfae36fe0fb226924fe27c8d65a16eb27a`. qdev-host built and the cursor suite passed 98/0
on the same production sources before the final test-only expansion. The earlier 171,366/0 E-01 cursor receipt keeps
its original identity: its zero-initialized fixtures never set `dpms_prop`, so the new DPMS restoration branch cannot
run in that fixture. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/dpms-modeset-red2/`, `dpms-modeset-green/`
and `dpms-modeset-green2/` retain exact inputs and logs. These are component-double results, not real DRM or E2E evidence.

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

### Auditor follow-up: qualify the source before a monitor move

Moving a monitor uses a strict attach to restore the source if the destination refuses. A canonical connector whose
source reports `legacy=1` may have been admitted only under the legacy policy, so that strict rollback is not
guaranteed. The move now requires the source to report `legacy=0` before either device is changed; a legacy, missing
or invalid policy is refused. Strict sources retain the existing move and rollback sequence.

A compiled native test drives the production PVE move routine through scoped device-control doubles. With identical
test and driver sources on `200c30b`, its legacy, missing-policy and invalid-policy cases failed while the strict
rollback control passed; after the repair all four passed. The test and driver SHA-256 values were
`c930a08e409413431a03343f638fc1071385efe248ff643b04ef65b2f1211916` and
`26c32fed3376164e294c5bc046f947c2f02238bb4ceaad4a203857e07d03f974`. The existing PVE suite, expanded with the
legacy case, went from 21 pass / 1 fail to 22/0 using the same test source. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/legacy-red2/`, `legacy-green2/`, `legacy-red/` and `legacy-green/` contain
the source identities, bounded commands and logs. These doubles do not establish monitor or guest behavior.

### Auditor follow-up: control reply framing

qdev-host terminates each control reply with a newline. The PVE client now treats EOF before that newline as an
incomplete reply. Mutation callers receive the existing unknown outcome and status callers receive no state. A
complete success or refusal, including a reply split across reads, keeps its existing behavior.

A native Unix-socket peer drove the production client with complete, empty and unterminated replies. The unchanged
test on `6b614b6` returned 4 pass / 3 fail; after the repair it returned 7/0, and the PVE display suite passed 22/22.
The test and driver SHA-256 values were `b386e9d49175ea989b256ab09f88e9ed3171acd5c963a84f20994aa0f65b2101` and
`e15b1eb487da3f4c538dd38602e5796792dad586a644faef9559d66ec0d0c90b`. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/frame-red/` and `frame-green/` contain inputs and bounded logs. The
complete-terminal grammar, typed status, identity and reconciliation findings remain open; this local socket test
does not establish DRM or guest behavior.

### Auditor follow-up: qualify status fields used by a move

The PVE status parser now refuses repeated fields and attempts to overwrite its reserved attached/spec state. A
generation must be an ASCII decimal value representable as the binding's `uint64_t`. Attached status must also name
the follow, copy, take-console and legacy options as `0` or `1`. This prevents a malformed status from supplying a
generation or policy for a move. Other fields, terminal identity and process correlation require separate review.

A compiled native test drives the production status parser with valid states, both ends of the generation range,
duplicate and reserved fields, invalid and missing options, and invalid generations. Identical tests returned
5 pass / 13 fail on `f9d4f49` and 18/0 after the repair. Test and driver SHA-256 values were
`4f54f10ce376a2069e2b152f56e0e2192f54fdf63f06102e61898b12717494f0` and
`f1c8196a25fa5b60c919be5186f6ee228d68f89f2bc1d3b1d2419a460334d044`. The control-framing test passed 7/7 and the
PVE display suite passed 22/22. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/schema-red/` and
`schema-green/` contain inputs and bounded logs. No DRM or guest was exercised.

### Auditor follow-up: complete mutation terminals

The PVE client now checks a complete attach terminal: the requested connector and the reported mode/path or full
no-scanout outcome, plus a follow outcome when requested. A detach terminal must name a card and connector; a degraded
detach must include all three restoration outcomes and the master-release note. The optional in-flight note remains
accepted. Partial or inconsistent lines are unknown outcomes, not successful mutations. The control test double now
uses the follow and degraded reply forms emitted by the binding.

A compiled native test drives the production client through reply doubles for the emitted success alternatives and
for partial, wrong-connector and malformed terminals. The identical test returned 15 pass / 13 fail on `bd8f251` and
28/0 after the repair. Test and driver SHA-256 values were `948a0edac6e38c32dbd4e24e18fb0dbed83860b28fde494f764a7ebb58c20578`
and `e2b91870077ac974012719f6863819f8fba7e147dc439cdfc9d5a9e34f3330fe`. The framing test passed 7/7 and the PVE
display suite passed 22/22. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/terminal-red/` and `terminal-green/`
contain inputs and bounded logs. A valid-looking reply does not identify a process instance; that remains open. No DRM
or guest was exercised.

### Auditor follow-up: reply identity for a primary-node alias

The binding's attach and detach replies now name the admitted pathname and connector, matching status and the client
request. Its console probe, pinned DRM device and monitor provider still use the actual card resolved from the device
number. This lets PVE recognize and persist a successful attach when, for example, `/dev/dri/card7` is an alias for
the card whose sysfs name is `card1`. The recorded path still requires the separate pathname/device-generation
qualification for later reuse.

QH-KMS-14k uses the production binding and a DRM/sysfs double with that rdev mapping, then supplies its actual attach
reply to the production PVE attach/persist path with scoped device and configuration doubles. On `fc10ff1`, the
binding used the correct actual card but three reply, client and detach checks failed; after the repair the expanded
native fixture passed 172/0 and qdev-host compiled. Test and PVE driver SHA-256 values were
`a8a7823e25001612a58eb82222aea0b82d1a0f00024f264c90df6af631a9ceed` and
`c65871024a09e4bcc86b0f55adb9cd00d7e5390e35f390bc14a4e499da2692d1`. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/alias-red/` and `alias-green/` contain inputs and bounded logs. The
unchanged PVE framing/terminal/display receipts retain their original identities. No real DRM or guest was exercised.

The alias persistence observation was later moved into the compiled assertion: the Python boundary driver prints each
recorded call, and C compares the entire VM, device and output tuple and requires exactly one call. The same historical
native fixture and raw-output driver on pre-fix `fc10ff1` returned 169 pass / 3 fail, then 172/0 on `1051e5d`;
`kms-bind.h` differs between those inputs by a comment only. Their test and driver SHA-256 values were
`a829dd6a8e564ca3144daac680c4277f79f259332e727994afe9ea325fbe8427` and
`ac7f0f2008c48a4f695b92663100e9101e324409dd9fdef411300f2b66e7b62a`. The later full fixture, which also includes
subsequent W7H cases, returned 196/0 on the `e573d89` production sources with the same driver. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/alias-native-red/`, `alias-native-green/` and `alias-native-head/` retain
the distinct source and run identities. These are native assertions over scoped DRM and configuration doubles.

### Auditor follow-up: compare a detach reply with the qualified output

Move passes its qualified source spec into the detach reply check. Standalone detach now reads status, pins its
generation and supplies that spec as well. If a complete detach reply names another output, the caller reports an
unknown outcome and does not attach the destination or update the saved configuration. Normal and degraded replies
for the qualified path continue. Process replacement and generic lost-reply reconciliation remain separate holds.

A compiled native test drives the production move and standalone detach functions through scoped control/status
doubles. The unchanged test on `9c6af70` returned 2 pass / 4 fail; the repair returned 6/6. Test and driver SHA-256
values were `70491c5d904d6e13b47dfee3aacd58f14a0cebb88ae0e38ae6c79c3cc6446fc0` and
`da0bdcda10426b036482b64121d0d28ff3862d2d39ef9e007dd4ef3ae5a88682`. The terminal test passed 35/35, the binding
test 179/179, and the PVE display suite 23/23 before the final error-message-only adjustment; the focused test passed
again afterward. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/detachid-red/`, `detachid-green/` and
`detachid-green2/` contain inputs and bounded logs. No real DRM or guest was exercised.

### Auditor follow-up: rollback ownership reporting

When destination attach and source rollback both fail, the client now reports the target monitor's ownership as
unknown and asks for both device statuses. If the rollback reply is lost, it includes the source status it actually
observed, including a different attached output or a detached source. The earlier unconditional claim that no VM
drives the target was unsupported. Mutation ordering is unchanged; correlation of a same-output lost reply with the
requested operation remains open.

A compiled native test drives the production move function with control doubles for a refused rollback and two lost
rollback replies. The unchanged test returned 0/3 on `1051e5d` and 3/3 after the repair. Test and driver SHA-256
values were `7e2fec3cdad2bbff9ad864dfd9d293589194f22f41fa2ff1fd85d71c47a6ea77` and
`27d05b7c4d8590b96445316b36d59651fa31dbff7a3b578cb10baa68de90bcf6`. The existing socket-double PVE suite's false
ownership assertion was corrected: it returned 21/22 before and 22/22 after. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/rollback-red/` and `rollback-green/` contain inputs and bounded logs. No
real monitor or guest was exercised.

### Auditor follow-up: compare options after a lost attach reply

When a destination attach or source rollback reply is lost, the PVE move now requires the status's copy, follow,
console-consent and strict-admission values to match the requested options as well as the output. A differing
attachment is reported with its observed options as an unknown outcome, and the move does not update persistence.
Matching status still does not establish process or operation identity; that remains a separate hold.

A compiled native test drives the production move with scoped status/control/config doubles. Identical tests returned
1 pass / 5 fail on `a1093ad` and 6/6 after repair, including each differing destination option and a differing
rollback option. Test and driver SHA-256 values were `ea0fb22c12fc73d65361527c040c0ae3524c587666c3958da5786b9d71faa98f`
and `7a5098168194f32e926f300f9019ca6231330e14915102a5bcdf363ecba1d70f`. The rollback-report test passed 3/3 and the
PVE display suite 23/23. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/options-red/` and `options-green/`
contain inputs and bounded logs. No real DRM or guest was exercised.

### Auditor follow-up: visible cursor replay at attach

When an enabled scanout has a current nonempty visible cursor, attach now checks whether its replay was accepted or
queued. A missing hardware plane on a zero-copy scanout cannot use software composition and is refused; cursor buffer,
submit, move and software-flip failures are also refused with their captured error. The sink is removed and the
existing route/DPMS restore runs, with any degraded restore reported separately. A no-plane device can use the existing
copied-frame path. Hidden and empty images and a missing scanout do not require a visible cursor at admission.

QH-KMS-07b–j exercise the production binding and sink with a DRM double. Identical tests on `0cb1d49` returned
183 pass / 5 fail; after repair they returned 188/0. Test SHA-256
`a3fb71df817e52818e3503a7a17427a786faa9cbfe1a1ca4f78c6896c29f433f`. The existing cursor suite passed 98/0 and
qdev-host compiled on the same production sources before the final test-double-only correction. The affected E-01
cursor state-machine gate passed 171,366/0 in 74.4 seconds. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/cursor-red3/`, `cursor-green/`, `cursor-green2/` and `cursor-e01/` contain
inputs and bounded logs. A queued flip is not evidence that a physical screen showed it. Cursor changes after an initially
hidden or absent image, and R0/R1 visible-presentation checks, remain open.

### Auditor follow-up: KMSB export restoration outcome

`kmsb_export` now returns the existing detach outcome instead of discarding it. A normal or already-detached export
returns zero; a restore refusal returns `KMSB_DETACH_DEGRADED` after release. In either case the export record is
preserved. The record layout did not change; the future K-core adapter must carry the return value and separately
qualify the wire and version-skew contracts.

QH-KMS-12e–g use the production binding and a DRM double for normal, degraded and already-detached exports, checking
the record, provider event and released master. A typed native test adapter calls the old void export or new
status-returning export without a mismatched function call. Identical tests on `cb3bc17` returned 191 pass / 1 fail;
after repair they returned 192/0, and qdev-host compiled. Test SHA-256
`e6f06ce07d3ad351c9f49c4837d3c8d7cbde23130b752a2b11e222584af3c6c7`; AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/export-red/` and `export-green/` contain inputs and bounded logs. This is
component-double evidence, not a K-core, real DRM or E2E run.

### Auditor follow-up: zero-copy refusal errno

The seal, udmabuf open and udmabuf-create refusal paths now capture the failing call's errno before logging or
closing the temporary udmabuf file. The control status therefore reports that operation's actual errno even if a
later close or log changes `errno`; the existing copied-frame fallback and ownership behavior are unchanged.

QH-KMS-09c exercises the production binding and sink with a DRM boundary double, a real unsealable memfd and scoped
udmabuf failures. Logging to `/dev/full` changes errno after the seal, open and ioctl refusals; a separate case has a
successful close alter errno after an ioctl refusal. The identical native fixture SHA-256
`9788ac4d95e63f247b894db50efa5f1bfd0401723bc5d730b524e5bbee836548` returned 205/209 on `de28c46` and 209/209
after the repair, including the copied-picture and public-status checks. The production qdev-host build also passed.
AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/zc-errno-audit-20261204/{red,green}/` contains the exact
inputs and bounded receipts. This is native component-double evidence, not a real DRM, GPU, guest, or E2E run.

### Auditor follow-up: detached import on an occupied binding

An empty detached record now returns `-EALREADY` if the destination binding already owns an output. It preserves the
owner, options and generation, without sending a monitor event. An empty record on a detached binding remains a
successful detached import; malformed records and attached-record imports keep their previous outcomes.

The compiled QH-KMS-12h fixture attaches an output and then imports a detached record into the same binding. With the
identical test, production `725b8f3` returned `0` and `detached` while the binding remained attached (195 pass / 1
fail); after the repair it returned `-EALREADY` with the original owner unchanged (196/0), and qdev-host built. Test
SHA-256 `1960091a35cedba855ab426e9b2f3c598a2985b622f876cb050440113d385d42`. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/import-occupied-red/` and `import-occupied-green/` contain the exact source
inputs and bounded logs. These are native tests with a DRM double, not K-core, real DRM, guest, or E2E evidence.

### Auditor follow-up: serialize current configuration writers

Current qdev-host configuration writers hold stable per-VM advisory lock files across their complete read, mutation,
and save or unlink. The display commands, device add/update/remove, reboot policy and TB command use the same lock.
A move takes distinct VM locks in numeric order; nested calls on the same thread reuse the held lock. Lock files stay
in the configuration directory so different processes refer to the same inode. Lock failures refuse before the guarded
operation. The lock also covers a `--no-persist` display operation so a concurrent participating device removal does
not pass it midway through the live operation.

A compiled native harness schedules the production writer entry points with temporary real config files and scoped
device/system doubles. The identical C fixture SHA-256 `dc820b0b5211b1a4e65675a024eb6d0527d887a634f70fe84562ddb60e05a73d`
and scheduler SHA-256 `720a6b578f3aaf9e02c56765f25f5b6b2f4cde6519f8a868cf33667d536edb34` returned 0/7 on `f7a750c`
and 7/7 after repair: five threaded add/update/remove/policy/TB schedules, one separate-process update, plus nested,
ordered and failed-acquisition controls. The old source did not have the guard API; its six writer cases each lost a
successful edit or recreated a removed device. Existing native control cases and the binding fixture passed, as did
the display-move and reboot-policy suites. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/config-lock-audit-20261204/`
retains the input hashes and bounded receipts. These are component tests, not real PVE or E2E evidence.

A later native check drives the actual two-VM move while a competing current writer updates B or removes A. With
identical expanded C fixture SHA-256 `242de62c439d71d8f2e4b6bef577dd94b18725a845b757363e3de6ab6c928cfe` and move
scheduler SHA-256 `8dfb8982676d1bccfbc9ba4f5bab187e3319897e2953ed48ae05ca855cd9f5db`, the unlocked `f7a750c`
returned 0/9 and the locked `ac3cc33` returned 9/9. In the two added cases both the move and the competing operation
completed; B's update survived and a later A removal did not disrupt the already-running move. The earlier 7-case
receipt keeps its original fixture identity. The `red5/` and `green4/` directories retain the separate measurements.

Advisory locks only coordinate participating versions and cannot constrain manual or older writers. Deployment must
qualify concurrent legacy processes and update/restart participants. Two config files are still saved separately; a
crash or save failure between them, persistence recovery, and live-operation identity remain independent open gates.

### Auditor follow-up: persistence failure context

After a live move, a failed destination save or source clear now reports the failed operation and unconfirmed saved
ownership, and asks for both configurations to be inspected before a cold restart. It no longer asserts an owner or
recommends live attach/detach retries that the current binding would refuse. If either device disappears from the
configuration, both cross-VM and same-VM paths report a contextual failure rather than losing the live-move context
or dereferencing a missing device. Save ordering is unchanged; safe persistence retries and concurrent config updates
remain open.

A compiled native test drives the production move through scoped device/config doubles for an initially unsaved
source, a failed source clear, a removed destination and same-VM removal. Identical tests returned 0/4 on `241cf89`
and 4/4 after repair. Test and driver SHA-256 values were `26f2829ebfcd487f6ef58d21ec14e5673068f74e966672060f7546aeae50ae29`
and `e3b8120bdf890ae52bd2fb802c3ad98364fe11bfcc9cca4e9a1834ab6e4d814c`. The PVE socket-double suite went from 21/23
to 23/23, including the unsaved-source case. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/persist-red/` and
`persist-green/` contain inputs and bounded logs. No real PVE, DRM or guest was exercised.

Standalone attach and detach now preserve the actual delivered terminal when a subsequent configuration read or save
fails with an I/O error, a removed-device error or invalid JSON. The error says saved ownership is unconfirmed and asks
for the saved configuration and live status to be inspected before a cold restart. A degraded-detach terminal remains
visible; these messages do not provide a persistence retry or serialize concurrent writers.

The compiled persistence harness exercises the production standalone callers through scoped device/config doubles.
With the same tests, `60e60d0` returned 6 pass / 7 fail and the repair returned 13/0, including I/O, missing-device and
invalid-JSON cases for both operations, degraded detach and `persist=False` controls. Test and new driver SHA-256 values
were `b52997acc75b773f3a8b35f2cb6f32fe78e55aa7007cbf1847b9f830528c5b32` and
`e61fd0fc500b0dfe3bcf179779b8e192529fa7ea69d7f5524cae076f9c6c6a82`. The detach-identity fixture passed 6/6, binding
fixture 205/205 and existing display suite 23/23. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/single-persist-red/`
and `single-persist-green/` contain source hashes and bounded logs. This is component-double evidence, not PVE or E2E.

The move path also applies its existing contextual failure report when destination, source or same-VM configuration
loading encounters invalid JSON after the live transition. Three new cases in the same compiled native fixture went
from 13 pass / 3 fail on `d3ab0b2` to 16/0 after the repair; the existing display suite remained 23/23. Test and
move-driver SHA-256 values were `2732a201165dcc1fff94ce60fa1d780bd114a14a90118c2ee8ba2561b7562cbe` and
`2052bba83ac97b0b1f2622f56d600608cfc49d82741e61f1b348dbfb8a5a85cb`. AppleVirgl
`evidence/runs/audit-ud2-w7h-r4-20261203/move-json-red/` and `move-json-green/` retain the inputs and bounded logs.
Configuration concurrency, safe persistence recovery and other malformed schema remain open.

The degraded-detach grammar also accepts canonical positive decimal errno values, as emitted when the binding has no
symbolic name for a nonzero error. Numeric values are bounded to the producer's nonnegative 32-bit C `int` range;
negative, leading-zero and out-of-range forms remain unknown outcomes. A compiled native test of the production PVE
client returned 32 pass / 3 fail on `fc10ff1`, then 35/35 with the repair; the existing display suite passed 22/22.
Test and driver SHA-256 values were `28297dfedee2a2d7872df503b4f97a3e222b40b65c8417288c13eb6ae833574e` and
`3fb6041c1a0f018832d9a062b8ba9236557dc777e652241bbd83d1f55f3dfb8a`. Bounded source and run receipts are in
AppleVirgl `evidence/runs/audit-w7h-review-holds-20261203T225232Z/numeric-red2/` and `numeric-green/`. These are
control-client double results, not real DRM, guest or E2E evidence.

After reconciling the two producers and the client, QH-KMS-03g passes the actual production binding's numeric
degraded-detach control reply to the production PVE client. With the same binding and tests, the pre-numeric client
returned 178 pass / 1 fail; the reconciled client returned 179/179. The binding test and control driver SHA-256 values
were `32afd06bc3caba530fa0b83f6aa59cee3073e2e3792a8e2c53a897d0b3548e18` and
`f2725ca4141d8b17b2d0acde09556c87a582e6a97fb94d1a041dca156c637740`. The standalone terminal test passed 35/35,
the display suite 23/23, and qdev-host compiled. AppleVirgl `evidence/runs/audit-ud2-w7h-r4-20261203/combined-red/`
and `combined-green/` contain inputs and bounded logs. These are still component-double results.

## 5. Holds and debts

- The independent r3 ruling `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261203T134142Z_QDEVHOST_UD2_W7H_KMS_ATTACH_R3.md`
  lists the remaining DPMS admission/restoration qualification, hotplug snapshot, control framing,
  move reconciliation/persistence, cursor visibility and KMSB handover defects. The r4 restack
  alone did not repair them. See the ruling for the exact preconditions and source locations.
- Legacy monitor moves remain unavailable until their rollback policy is qualified; this branch refuses them before
  mutating either device instead of claiming a legacy rollback implementation.
- The pathname pin is checked in native QH-KMS-14a/c/g/i/j with a DRM boundary double, including refusal and handle
  cleanup. QH-KMS-14h separately verifies procfd inode identity on the real local filesystem after the old name is
  replaced and the pinned name unlinked. It does not exercise a DRM device or prove hotplug-generation identity.
  RED and GREEN receipts are under apple-virgl `evidence/runs/audit-ud2-w7h-r4-20261203/` and identify their own
  source and test inputs.
- A connector with no readable DPMS property remains unqualified. Legacy post-modeset DPMS restoration is covered by
  the scoped double above, not by a physical connector or every DRM driver's mode behavior.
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
