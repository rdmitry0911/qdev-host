# ADDENDUM 4 to AUDIT_REQUEST_20261212T032535Z (L126 R11, ALLOW_RUNTIME 032958Z / 073704Z): the variable disk-log class G-SANDBOX-MCSD-APFS-PROPS on final bytes, and one more window

- **Lane:** L126. Filed after the coordinator approved the content. This filing carries the final bytes, so the auditor can rule on the exact bytes and on runtime in one step.
- **Addendum to:** `AUDIT_REQUEST_20261212T032535Z_…_R11_REWORK2_VIEWER_PRECEDES_HOST_STOP_SUPERSEDES_031129Z.md`.
- **Rulings:** 032958Z (`6c58ce8e`) conditions 1, 2 and 4; 073704Z (`9d87da20`) part B.
- **Shared with L117 (R5q disk gate):** one class name, one shape and one fixture, so the auditor sees one rule.
  - The shared spec is written by L117: `/srv/project/_l117_products/icons-ab/fixtures/g-sandbox-mcsd-apfs-props-20261212/SPEC-G-SANDBOX-MCSD-APFS-PROPS.txt` (sha256 `998af264fccd3675f2090d5c14f5785bfa14cc888934dc086ac62a003dd44ed6`). It gives E-SHAPE (§2), C-SHAPE (§3), rule G1-G5 (§4) and vectors V1-V9 (§5).
  - The fixtures are L126's: `r11a2-A1-disklog.body` (`7744cf98`) and `r11a1-A1-disklog.body` (`0924c2ad`).
  - L126 adopts the spec unchanged.
- **Error order:**
  - Our host logs: only the gate STOP.
  - Guest logs: the 19 classes below.
  - Captures: none before the STOP.

## What happened

R11 attempt 2 (GO-R11-A2-S1 `b2d4ce1c`) stopped at A1, boot `6684D1D8-68A9-45F3-B6D9-7DE271548433`.
- **STOP:** the per-boot DISK LOG gate STOPped at 07:52:50Z, before any workload. It found 64 entries, 24 classes, 5 qualified, 19 new and 0 faults (`disklog.json` `198c9d59`).
- **Exit:** rc 0 at 07:57:30Z, after a clean in-guest halt. No hard-stop obligation remains. Both STAND-STATE receipts were written at 07:57:24-29Z, the claim was released, and guest.pw was disposed of at 07:57:53Z.
- **Archive:** attempt 2 was archived under GO-R11-A2-ARCH (`38756e63`): `archive-attempt2.sh` `74154fee`, rc 0 at 08:03:20Z, manifests `b788f243` / `af887dce`, both verified.
- **Verdict:** C3 INCONCLUSIVE, zero arm credit.
- **Counters:** harness 5 and root-fix 1/4. The next consultation is due at 8.

## Evidence: a class that varies between boots after the sign-in

Both records are in the lane branch under `window-r11/{a1,a2}-A1-disklog/`.

| | Attempt 1 A1 | Attempt 2 A1 |
| --- | --- | --- |
| Boot | `5A2F5153`, epoch 07:03:44Z | `6684D1D8`, epoch 07:46:36Z |
| Disk-log window | 375 s | 371 s |
| Body | `0924c2ad`: 16 entries, 5 classes | `7744cf98` (raw lines `a77aa5f1`): 64 entries, 24 classes |
| managedcorespotlightd entries | 0 | 47 |
| `gstate-boot` | console dima, loginwindow user 1, finder_session True, witness session:dima | identical |

- **Both boots follow the owner's Apple Account sign-in** (06:43-06:48Z). The class therefore appears on some boots after the sign-in and not on others.
- **Attempt 2's burst:** PID 991, all `deny(1)`, within 2 ms at 09:52:02.947-.949 guest local, 326 s after boot.
- **Reading:** this is consistent with Spotlight indexing after the sign-in, but not proven.
- **What a sandbox `iokit-get-properties` deny is:** a refused read of an IORegistry property. It is not a storage I/O, mount, repair or integrity record. The reviewed `logd … AppleAPFSVolume property:RoleValue` class belongs to the same family.
- **Shape:**
  - 47/47 entries match E-SHAPE.
  - C-SHAPE with L126's suffix matches exactly the 19 new classes, and 0 of attempt 1's classes.
  - Of the 25 pairs in the product, 13 class/property pairs were observed.
  - There is no reload, fsck or replay line and no fault.

## Request (a): admit G-SANDBOX-MCSD-APFS-PROPS as a variable class, on these bytes

- **Monitor:** `l126-mon.py` changes from `81cf303d` to **`e039ac2884f161413b12807d9e7bb8306525b71a83fe7f7974aa82bac4800c2a`** (+25 / −1 lines, all in or beside `disklog()`). It implements the spec's G2 at both levels:
  - **Class level:** one DISK_REVIEWED entry, `hs=False`, label `G-SANDBOX-MCSD-APFS-PROPS`. It is C-SHAPE verbatim (spec l.29) plus L126's pinned empty-codes suffix ` \[codes:  \]`.
  - **Entry level, G2(b)/(c):** a class matching that entry counts only if every raw entry containing `managedcorespotlightd` fullmatches E-SHAPE (`MCSD_E`, spec l.24 verbatim) and at least one such entry exists. Otherwise none is admitted, every such class stays in `new_classes`, and the gate STOPs (G3).
  - **G5 record:** written every boot as `disklog.json` `mcsd` = {`entries`, `eshape`, `cshape_classes`, `admitted`}.
  - **Unchanged:** `DISK_FAULT`, the hard-stop-only reload class and every other gate (settings, viewer/media/Display1, kmutil, armgl, IOSurfaceRoot, C1, C2a, C4). G4 holds.
- **Variable class:** the class is optional per boot. Zero occurrences pass, with nothing to admit (V2).
- **Granularity (to rule):** we propose the closed 5x5 product, as do L117 and the coordinator. A variable indexer class can reach unobserved pairs, and every off-shape entry still STOPs. Narrowing to the 13 observed pairs would change only the two alternations.

## Pin cascade, final bytes

The working copy is `r11b/` on qdev-host `lane/l126-vm102-control-r11-20261212`, commit **`5464763684597d99ed6d9ba6c094882663dc573b`** (pushed; the remote ref reads back the same SHA). The desk copy is `vm102-control/stage-r11b/`, built by `l126-stage-r11b.sh prep`: **CHECK OK 6/6, MON_SHA = l126-mon.py, CTL/INV/WATCH as ruled**.

| File | R11 | Addendum 4 | Change |
| --- | --- | --- | --- |
| `l126-mon.py` | `81cf303d` | `e039ac2884f161413b12807d9e7bb8306525b71a83fe7f7974aa82bac4800c2a` | the class above |
| `l126-seq.sh` | `38658996` | `d300b549535e4a0d6ab417c269edd1a8d4b91fbfe8e05433224f5b7bbf8c476a` | the `MON_SHA` line only |
| S0 call | `l126-s0-r11.sh` `d1e62d2e` | `l126-s0-r11b.sh` `587777326447043549ebfc0242819d5914cfaaa5ba35cf85eded5391591d2357` | the SEQ/MON pins and the r11b names (IN `/root/uvg/l126-in/r11b`, `s0-r11b.out`, `archive-pre-r11b-`) |
| stage wrapper | `l126-stage-r11.sh` `b7e55726` | `l126-stage-r11b.sh` `8ab6b3fd95b6d0ddef98830aa43ba74aa2789a59c5fca540c0b463c24f423cbb` | the pins, `stage-r11b/`, IN r11b, sources from `r11b/` |
| `l125-stand.sh` | `e13fa4c1` | identical (cmp) | none |
| `l125-procinv.py` | `f0bd9745` | identical (cmp) | none |
| `l126-params-r9.sh` | `48744824` | identical (cmp) | none |
| watcher | `06d5d2b5` | the `WATCH_SHA` line is byte-identical | none |

- The R11 IN (`/root/uvg/l126-in/r11`) stays as it is. The new bytes go to a fresh `/root/uvg/l126-in/r11b`, because `send` refuses an existing IN.
- `params` (`6001eca7`, the same ten lines as in both R11 windows) is placed into r11b by `cp -p` from r11 under the GO, with its sha checked. The S0 call re-checks every value against the live files.

## Doubles: byte identity plus targeted cases

Receipt: `r11b/tests/RUN-r11b-mcsd-vectors-and-identity.txt`.

- **Byte identity:** the controller, procinv, params-r9 and watcher lines are unchanged (table above). Their receipts carry forward. The seq diff receipt shows exactly one line: `MON_SHA` `81cf303d…` → `e039ac28…`.
- **V1-V9** (`r11b/tests/run-mcsd-vectors.py` `69460ae3`): the spec's vectors on the shared fixture bytes, with both fixture pins checked by the runner. Result: **new monitor 9/9 as the spec expects; old monitor V1 RED**.
  - V1 (attempt-2 body as it is): STOP with 19 new on `81cf303d`; **PASS** on `e039ac28` (mcsd 47/47, 19 C-SHAPE, admitted).
  - V2 (attempt-1 body): PASS on both.
  - V7 (`deny(2)`): PASS.
  - V3 (`property:BSD Name`), V4 (`file-read-data`), V5 (`mds_stores`), V6 (continuation line), V8 (fsck_apfs line) and V9 (`kernel[5:`): all STOP. The new-class counts left over equal the spec's (19, 19, 1, 19, 1, 19).
- **Harness green on the new bytes:** `run-doubles-r11.sh green` (harness `07a5b45c`, unchanged), with `SEQF`/`MONF` set to the r11b seq and monitor. The receipt header reads `UNDER TEST: seq d300b549535e4a0d mon e039ac2884f16141 GFIX=r6 SHAPE=blockdev EXPECT=green`.
  - **Result:** `SUMMARY pass=38 fail=0`, rc 0, 08:08-08:11Z.
  - **Receipt:** `r11b/tests/RUN-doubles-r11b-green.txt` (`a9ec9e9e`).
  - **Comparison:** its 38 check lines are identical to the green section of the R11 full receipt (`RUN-doubles-R11-full-38658996.txt`). That section includes the per-arm "boot checks before workload (… disk log)" check on L117's real A1 disk-log body.
- **Full run:** the full 73-min default-list re-run is offered only if the auditor requires it for condition 1.

## Request (b): one more window on these bytes

1. **Stage:** `l126-stage-r11b.sh send <GO>` to the fresh `/root/uvg/l126-in/r11b`, then place params as described above.
2. **Check:** `l126-stage-r11b.sh check` must give CHECK OK 6/6.
3. **Window:** a fresh S0 (`l126-s0-r11b.sh`), then s1, cutover and A1 → B1 → A2 → B2. It uses the full 10,500 s window, the 2,440 s and 540 s reserves and every gate, under a fresh coordinator GO and fresh guest.pw custody through osxpve.
4. **Exit:** guest.pw is disposed of by the reviewed `window-r11/dispose-guest-pw.sh` (`adf32f98…`), run as a file (owner rule, AGENTS.md main `d15d4b62dc`).

Attempts 1 and 2 stay C3 INCONCLUSIVE with zero arm credit. The guest's Setup Assistant progress is kept: the owner's sign-in is deliberate and L117 R5q needs it. The class is qualified, not avoided.
