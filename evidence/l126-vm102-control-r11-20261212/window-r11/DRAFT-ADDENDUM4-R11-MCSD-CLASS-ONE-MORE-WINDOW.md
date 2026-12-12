# DRAFT (not filed) - ADDENDUM 4 to AUDIT_REQUEST_20261212T032535Z (L126 R11): qualify the variable disk-log class G-SANDBOX-MCSD-APFS-PROPS, and one more window

- **Lane:** L126. Draft 2026-12-12T08:0xZ for the coordinator. Not filed.
- **Rulings:** 032958Z (`6c58ce8e`) condition 4, per-boot gates; 073704Z (`9d87da20`) part B.
- **Shared with L117:** L117 (R5q disk gate) uses the same class name, shape and fixture, so the auditor sees one rule.
  - The shared spec is written by L117: `/srv/project/_l117_products/icons-ab/fixtures/g-sandbox-mcsd-apfs-props-20261212/SPEC-G-SANDBOX-MCSD-APFS-PROPS.txt` (sha256 `998af264fccd3675f2090d5c14f5785bfa14cc888934dc086ac62a003dd44ed6`, 83 lines). It gives E-SHAPE (§2), C-SHAPE (§3), admission rule G1-G5 (§4) and vectors V1-V9 (§5).
  - The fixtures are L126's, copied there with `cp -n`: `r11a2-A1-disklog.body` (`7744cf98`) and `r11a1-A1-disklog.body` (`0924c2ad`).

## What happened

R11 attempt 2, A1 (boot `6684D1D8-68A9-45F3-B6D9-7DE271548433`), stopped at the per-boot DISK LOG gate at 07:52:50Z, before any workload.
- The gate found 19 classes outside DISK_REVIEWED: 64 entries, 24 classes, 5 qualified, 0 faults.
- The exit returned rc 0 at 07:57:30Z after a clean in-guest halt. No hard-stop obligation remains. The claim was released and guest.pw disposed of at 07:57:53Z.
- C3 is INCONCLUSIVE ("a latch exists"). No arm has credit.
- Harness counter: 5. Root-fix: 1/4. The next consultation is due at 8.

## Evidence: the class varies between boots after the sign-in

The fixtures are copied read-only to `window-r11/`:

| | Attempt 1 A1 (`a1-A1-disklog/`) | Attempt 2 A1 (`a2-A1-disklog/`) |
| --- | --- | --- |
| Boot | `5A2F5153`, epoch 07:03:44Z | `6684D1D8`, epoch 07:46:36Z |
| Disk-log window | to 07:09:59Z (375 s) | to 07:52:47Z (371 s) |
| Body | `0924c2ad`: 16 entries, 5 classes, 0 new | `7744cf98` (raw lines `a77aa5f1`): 64 entries, 24 classes, 19 new |
| managedcorespotlightd lines | 0 | 47 |
| Guest session (`gstate-boot.json`) | console dima, loginwindow user 1, finder_session True, witness session:dima | identical |

- **Both boots came after the owner's Apple Account sign-in** (06:48Z, per L117). Attempt 1 had none of these lines over a window as long as attempt 2's, so the lines come and go between boots.
- **The attempt-2 burst:** PID 991, all `deny(1)`, all within 09:52:02.947-.949 guest local, that is 326 s after the boot epoch, in one 2 ms burst.
- **What fits the data:** Spotlight (CoreSpotlight) indexing that is scheduled after the sign-in. This is consistent with the records, not proven by them.
- **Shape:** every one of the 47 lines matches one exact full-line shape (checked by a read-only python desk check, 0 non-matches): `^<ts> E  kernel[0:<hex>] [com.apple.sandbox.reporting:violation] (<n> duplicate report(s) for )?Sandbox: managedcorespotlightd(<pid>) deny(1) iokit-get-properties iokit-class:AppleAPFS{Snapshot|Volume|Container|ContainerScheme|Media} property:{IOClassNameOverride|Protocol Characteristics|IOMediaIcon|Ejectable|Removable}$`.
  - 13 class/property pairs occur. Container, ContainerScheme and Media appear only with IOClassNameOverride; Snapshot and Volume appear with all five properties.
  - No reload, fsck or replay line. No fault (DISK_FAULT).
- **Reading:** a sandbox `iokit-get-properties` deny is a refused read of an IORegistry property by a sandboxed indexer. It is not a storage error. The already reviewed `logd … iokit-get-properties … AppleAPFSVolume property:RoleValue` class belongs to the same family.

## Request (a): admit G-SANDBOX-MCSD-APFS-PROPS as a variable class

- **Change in `l126-mon.py` `disklog`:** the spec's rule G2 exactly, at both levels, so that L126 and L117 give the same outcome on V1-V9.
  - **Class level:** one new DISK_REVIEWED entry, `hs=False`, label `G-SANDBOX-MCSD-APFS-PROPS`. It is C-SHAPE verbatim (spec l.29) followed by L126's pinned empty-codes suffix ` \[codes:  \]` (two spaces, the monitor's form).
  - **Entry level, G2(b)/(c):** the entry-level part of G2 is new code in `disklog`. A class matching that entry is admitted only if every raw entry of the boot that contains `managedcorespotlightd` fullmatches E-SHAPE (spec l.24), and at least one such entry exists. Otherwise no class is admitted under the label, so all of them stay in `new_classes` and STOP (G3).
  - **Why both levels:** the class level alone would pass V9 (`kernel[5:`), which the spec's equivalence note records. Checking G2(b) on entries removes that one difference.
  - **G5 record:** written to `disklog.json` on every boot as `mcsd_entries`, `mcsd_eshape`, `mcsd_new_cshape` and `mcsd_admitted`.
  - **Desk check:** C-SHAPE + suffix matches exactly the 19 managedcorespotlightd classes of `a2-A1-disklog/disk-classes.txt` and 0 of `a1-A1-disklog/disk-classes.txt`. E-SHAPE matches 47/47 entries of the attempt-2 body.
  - **Variable class:** optional per boot. Zero occurrences pass, with nothing to admit (V2).
  - **Faults:** faults=0 stays enforced (`DISK_FAULT`).
  - **Reload:** the APFS reload class stays admitted only after a joined hard stop. G4: this rule depends on neither.
- **Granularity (to rule):** the full 5x5 class/property product, or only the 13 observed pairs.
  - We propose 5x5, as does the coordinator. A variable indexer class can reach pairs not yet observed, and every shape outside the class still STOPs.
  - The 13-pair form risks another STOP when a later boot reads a different property.
- **No other gate changes.** Settings, viewer/media/Display1 absence, kmutil, armgl, IOSurfaceRoot, C1, C2a and C4 are untouched.

## Pin and doubles impact

- **Pins:** the monitor's sha changes, so the seq's `MON_SHA` line changes, so the seq's sha changes. The S0 script's `SEQ`/`MON` constants then change its sha, and the stage wrapper's pin table changes too. The controller, procinv, watcher and params-r9 stay byte-identical.
- **Stand inputs:** the staged `$IN` (`/root/uvg/l126-in/r11`) must be re-staged. `send` refuses an existing `$IN`, so the current `$IN` first moves by `mv -n` into the attempt-2 archive, or a new IN name is used; the latter would change the S0 constant too. Proposal: `mv -n`.
- **Doubles (proposed):** byte identity plus targeted monitor cases.
  - **Byte identity:** the controller (`e13fa4c1`), procinv (`f0bd9745`), watcher (`06d5d2b5`) and params-r9 (`48744824`) stay byte-identical, so their receipts carry forward. The seq's only change is its `MON_SHA` line; a diff receipt shows exactly that.
  - **Targeted `disklog` cases:** the spec's vectors V1-V9 on the shared fixture bytes, with the spec's expected outcomes:
    - V1 (attempt-2 body as it is) is RED on `81cf303d` (19 new, STOP) and GREEN on the new monitor;
    - V2 (attempt-1 body) is GREEN on both;
    - V7 is GREEN;
    - V3-V6, V8 and V9 STOP.
  - The R11 harness's `disklog` scenarios also re-run on the new bytes.
  - **Full run:** the full default-list re-run on the final bytes (about 73 min on CT119 with lavapipe) is offered only if the auditor requires it for condition 1.

## Request (b): one more window

- **Order:**
  1. Attempt 2 is already archived (GO-R11-A2-ARCH `38756e63`): `window-r11/archive-attempt2.sh` (`74154fee…`) ran at 08:03:19Z, rc 0. It moved 66 K entries (176 files) and 5 IN outputs into `/root/uvg/l126/archive-r11-attempt2-20261212T080320Z` (manifests `b788f243` / `af887dce`, both verified). K and IN are clear, IN is 6/6 pinned and params is `6001eca7` (`window-r11/archive-attempt2.out`).
  2. Re-stage the new bytes.
  3. Run CHECK OK 6/6.
  4. Run a fresh S0, then s1, then A1 → B1 → A2 → B2, with the full 10,500 s window, the original reserves and every gate, under a fresh coordinator GO and fresh guest.pw custody through osxpve.
- **guest.pw at the exit:** disposed of by the reviewed `window-r11/dispose-guest-pw.sh` (`adf32f98…`), run as a file. This follows the owner rule (AGENTS.md main `d15d4b62dc`).
- **Credit:** attempts 1 and 2 stay C3 INCONCLUSIVE with zero arm credit.
- **The Setup Assistant pane is not rolled back** (coordinator, 2026-12-12). The owner's sign-in is deliberate and is needed by L117 R5q. The class is qualified, not avoided.
