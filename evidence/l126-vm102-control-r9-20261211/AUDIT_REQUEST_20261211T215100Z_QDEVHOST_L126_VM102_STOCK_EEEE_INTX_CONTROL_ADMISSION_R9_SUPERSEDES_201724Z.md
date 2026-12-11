# AUDIT REQUEST R9 (supersedes R8 201724Z): L126 B″ runtime part 1, VM 102 stock-0xeeee INTx control — the three R8 findings of 202703Z

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T215100Z.
- **Supersedes:** `AUDIT_REQUEST_20261211T201724Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R8_ADDENDUM.md` (sha `adcdc18f…f847`).
- **Answers:** REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T202703Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R8_ADDENDUM_REWORK.md` (sha `9cd4fbcf…32bd6`), all three findings in one round, each with RED on the filed R8 bytes and GREEN on the R9 bytes.
- **Base:** R8 stays the addendum to ALLOW_RUNTIME `…185927Z…R7_ALLOW_RUNTIME.md` (sha `55a6f0e5…5d54`). Everything the three findings do not touch is R8's text and receipts, reused as they stand ("Reused unchanged" below). The ruling's retained scope is kept: the OFF plus real asleep-edge branch, the STOP on a fresh valid capture at the sleep check, the ON plus fresh capture plus awake-edge wake gate, the display-on checks before bursts and pre-sleep captures, the display filter on relative C2a, the exclusion for unreadable display telemetry, and the R7 C3 corroboration.
- **Counters:** admission rework, not a root attempt. Root-fix counter 1/4, harness counter 2 (unchanged).
- **Preserved at:** qdev-host lane branch `lane/l126-vm102-control-r9-20261211`, commit `6aeec89ca9644462a51e753ed7e1406111985c8f` (tree `661aafe70fe0df27e1457ee5a93f40cfd89333c2`), first parent the R8 lane head `b69c077bebec4934ecd065859285caed4e288c81`; qdev-host origin main unchanged at `e3d392a1…`; pushed, `git ls-remote` shows the same SHA; directory `evidence/l126-vm102-control-r9-20261211/` (72 files). Evidence only, no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for the R9 bytes for the same single VM 102 part-1 window, under the 185927Z conditions 1–4 with R8's two named deltas (unchanged) and the pins below.
- **GO precondition (coordinator):** L117's live settings record shows `displaysleep` 0 on every `pmset -g` line, `idleTime=[0]` from `-currentHost`, and `screen_locked=no`. L117 R5n's window closed with the guest booting locked (see F2, observation). The record is therefore expected from **L117 R5o's A1**: R5o clears `autoLoginUserScreenLocked` in its A0 settings boot and verifies at A1, and this window follows R5o. R9's lock witness is the same code as L117's (F2), so that live record also qualifies R9's parser on the live registry format.
- **Owner approval:** the owner's standing approval for VM 102 work, `/srv/project/qmetal/commit-approval/status/OWNER_DECISION_20261211T2115Z_VM102_STANDING_APPROVAL.md` (sha256 `eaa8aa57b0a259a743fdc6a0af2d21187a6176ca041f6ccf73241c8daee97f1b`). This window therefore no longer waits on a fresh owner OK. It still needs this ALLOW, the coordinator's GO and L117's live settings record (the GO precondition above); every stand gate, lock, snapshot, credential and exit rule is unchanged, and VM 104, VM 101 and VM 100 are not touched.
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout. R9 changes no guest setting.

## Conditions carried forward (185927Z 1–4 with R8's deltas; pins updated)

Unchanged from R8's request except the pins in condition 1: stage the reviewed **R9** sequence `249cc6a08b50f1c348ce07ef5e46bc39177495311310b3a6db4b67139be755d6` and monitor `57a8282d62fd67161c824362b85e6c9c69f490fa2166d9259bac39d674b46eea` and verify their full digests (`MON_SHA` binds the monitor). The controller `086b140a…`, inventory `f0bd9745…`, watcher `06d5d2b5…`, S0 bindings, per-arm tuple checks, pinned-controller hard-stop fallback, handoff reconciliation (condition 2), viewer absence and capture gates (condition 3, with R8 delta (a)), four-arm, scoring and restoration gates (condition 4, with R8 (c), (d), (U)) are as filed in R8. The `pending`, publisher and exit code are byte-identical to R7 and R8; S0's code is unchanged from R8, and its printed monitor digest is the new `MON_SHA`.

## Finding 1: the live absolute latch no longer waits for the display read

**Monitor** (`ArmMon.live_check`, `violation`):
- A closed phase is scored at its **first valid bracketing poll**, and its **absolute** rule (`ABS_RATE` 3.0) is evaluated there, whatever the state of the end display receipt. A violation latches the STOP at that poll (`MON.STOP`), which the sequence's `runstep`/`monchk` reads before its next step.
- Only the **relative** comparison (B arms, R8 (c)) waits, up to 30 s after the end mark, for `disp-<phase>-end.json`. While it waits the phase's record carries `rel_pending`.
- At **MON.END** (`live_check(final=True)`) every pending comparison is resolved at once. With the display still unresolved it is recorded unscored (`rel_display: "unresolved or not steady …"`), never passed; `mon-arm.json` lists these under `end.relative_unscored`.
- `violation(..., rules=)` evaluates `"a"` (absolute), `"r"` (relative) or both; the open-phase check is unchanged (both rules).

**Sequence** (`pmark`): the phase-mark display read is now a gate. A read that fails (rc ≠ 0), is cut by its cap, or meets a monitor STOP while it runs is a STOP at the mark (`triage`), naming the read: no step and no workload runs after a mark whose display state is unread. R7 (W) had made the read "recorded, not a gate"; that sentence is replaced. The dry print says so.

## Finding 2: the lock witness is L117's corrected witness, copied byte-identically

- **Reader** (`G_DSET`): `ioreg -w0 -n Root -d1`, then every `"IOConsoleUsers" = …` line and every `"IOConsoleLocked" = …` line, with no `head` and no `cut`, and `true` last so that an absent line reaches the parser instead of failing the transport. This is L117's `LOCKREAD` with absolute paths. The pmset and idleTime reads are unchanged.
- **Parser and decision:** the 73 lines `lockparse()` / `lockstate()` with their comments are a **byte-identical copy** of `/srv/project/_l117_products/icons-ab/l117-icons-arm.sh` (sha256 `1c747968be0d1392da82d1b68148284c66d57de6160a7bd79e91d462d06ce9fc`, lines 157–229; L117's rework 2 of ruling 203149Z, GREEN 337/0 per the coordinator). One parser serves both lanes, so the gx dset gate and L117's SETREAD/LOCKREAD agree by construction. In short:
  - awk recursive descent over the whole value: an array closes only with `)`, a dictionary only with `}`, so crossed delimiters are `parse=bad`; a duplicate session key, an entry without a key, an escape, trailing text or any other token is `parse=bad`;
  - the user and the lock key come from **the one** session whose `kCGSSessionOnConsoleKey` is `Yes`, and the user is compared to `GUSER` inside awk on the exact quoted value (`user_match`; `"dima "` is not dima);
  - `screen_locked` is `yes` or `no` only with ioreg rc 0, `parse=ok`, exactly one console session, `user_match=yes` and exactly one `"IOConsoleLocked" = Yes|No` line; `no` only if the key is `No` or absent **and** IOConsoleLocked is `No`; everything else is `unknown`. The source for "absent = not locked" is xnu-12377.121.6 `IOService::updateConsoleUsers` (`IOService.cpp:7511–7576`), as in L117's request.
- **Observation (coordinator 2026-12-11, after L117 R5n's window):** the same boot read also runs `defaults read /Library/Preferences/com.apple.loginwindow autoLoginUserScreenLocked` and prints `autolock rc=<rc> value=[<output>]`. `dset` records it as `autologin_screen_locked {rc, value}` in `guest-dset.json`. It is an **observation, not a gate**: the lock witness alone decides. Background: L117's read-only lockdiag on the live A1 boot (`/srv/project/_l117_receipts/icons-r5n-window-20261211/lockdiag-A1-20261211T213345Z.payload`) found the guest booted **locked**. With `autoLoginUserScreenLocked=1`, loginwindow's `-[Login1 lockScreenIfNeeded]` locks at autologin (reason `kLWLockFromCookieFile`, 13 s after boot, before any display-off) and writes the flag again, so the lock persists across clean halts. `screenLock` off does not cover this path. R9's gate would have STOPped that boot before any workload, as designed. Clearing the flag is L117 R5o's A0 settings step; this window follows R5o and changes no guest setting.
- **Gate:** `gx dset` runs `lockstate` on the body (on the stand host, whose `awk` is mawk 1.3.4 20250131) and passes its one-line record to `l126-mon.py dset --lock`. `dset` takes only the decision field `screen_locked` and passes only `no`; a record not in lockstate's exact shape is `unknown`. The record is kept in `guest-dset.json` (`lock_record` and its fields). The STOP before workload and A1's recovery-receipt ordering are unchanged. R8's Python lock regex is removed.

## Finding 3: the acceptance record carries the sleep and wake receipts

`score` records per cycle (`wakes.<c>`) the four receipts the sequence writes, each as `{file, receipt}`: `sleep<c>-frame.json` (must be ok, state `off`), `sleep<c>-edge.json` (ok, want `off`), `wake<c>-pre-frame.json` (ok, state `on`), `wake<c>-edge.json` (ok, want `on`), plus the `wake<c>.ok` marker, the round trip and the WS reports. A missing, unreadable or failed receipt is listed in `wakes.<c>.unresolved` and in `acceptance.outside_part1_acceptance.unresolved_sleep_wake`, and the arm's `part1_credit` is then `partial`, never `full`. `wakes.<c>.ok` is true only with all four receipts and the marker. The retired `sleep<c>.kind` and `wake<c>-frame.json` reads are gone. The capture and STOP sequence is unchanged.

## Products

The directory `/srv/project/_l126_vm104hang/vm102-control/` and the lane-branch copies are byte-identical.

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | 249cc6a08b50f1c348ce07ef5e46bc39177495311310b3a6db4b67139be755d6 | The R9 sequence (diff vs R8 −10/+105, of which 73 lines are the ported witness). `MON_SHA` binds the monitor below. |
| `l126-mon.py` | 57a8282d62fd67161c824362b85e6c9c69f490fa2166d9259bac39d674b46eea | The R9 monitor (diff vs R8 −43/+123): `live_check(final=)`, `violation(rules=)`, `wcycle`/`SW_RECEIPTS`, `lockrec`, `dset --lock`, the autologin-lock observation. |
| `DRY-R9.txt` | 7c3716f85a04f9024647ddfb027b5e6174ade46c0b8eeb0ced330c33aebc0d87 | `SEQ_DRY=1` output (= `bash tests/dry-r9.sh`): regenerated twice byte-identical, 341 lines, all 7 phases rc 0. Against DRY-R8 it differs only in the header, the bound monitor digest and the phase-mark text. |
| `tests/dry-r9.sh` | 03f5740af52c302a333669ad0728a663c54e3eeeed04f1e15541fc41f922d70c | Its generator (stdout only). |
| `tests/r9-red-green.py` | d51e9eb0af087fe64752688cca1e6a03940c869670d81d17590f43340389eb1d | Focused cases on production code, R8 (`r8/`) versus R9. |
| `tests/RUN-red-green-R9.txt` | b236abb4485639fd06642a1a0c40d15862295101053824df8ca9ab2ca76a1ee6 | On the final R9 bytes: **RG 16/16, G 18/18** (below). |
| `tests/RUN-red-green-R8-on-R9.txt` | 14f614f96e6930afc85eecd3053bc1c8431d7486b4d834e1a48cef74f9ea3d30 | R8's filed cases (`r8-red-green.py` `feec2944`) on the final R9 bytes: **RG 6/6, G 4/5**. The one miss is R8's `dset` case, which calls `dset` without `--lock`: superseded by F2 (the gate now takes lockstate's record), and replaced by the F2 cases above. |
| `tests/run-doubles-r9.sh` + `tests/doubles/` (51 files) | bb9331a70a327b0faef656e03a1c9983b82acb532a96816455d4808c815b899f; doubles tree 52e6cc77986af02dc83edf4b0862daa164a202ae0de54c5e6318b6af79fd3deb | The R8 harness with the regression set kept, adapted only where R9 changed a contract, plus the R9 scenarios. |
| `tests/RUN-doubles-R9.txt` | a9a260c01a4f9005695691fd0047444747bfb549692be7de4bc8b8429020e0ce | GREEN on the **final** R9 bytes (`UNDER TEST: seq 249cc6a0… mon 57a8282d…`), scenarios `green dset endframe dset9`: **51 pass / 0 fail**. |
| `tests/RUN-doubles-R9-full-r9a.txt` | 844cb13d2c81b74a34e05b82089f0f620fcb7b8841ba51c02877dd950a35ed8d | GREEN, **whole harness, 169 pass / 0 fail**, on the R9 bytes before the observation (`r9a/`: seq `d3badab1…`, mon `38d543bd…`, with the previous `run-doubles-r9.sh` `57b64af2…` and doubles tree `00b15858…`). The final bytes differ from `r9a/` only by the observation: in the sequence, the comment lines, `MON_SHA` and one added read in `G_DSET`; in the monitor, the docstring and one recorded field in `dset`. In the doubles, one `autolock` line in each dset body. The targeted run above covers every path that change touches (`gx dset` in both arms of `green`, the three R8 `dset` variants and the three R9 ones). The other scenarios run the same `gx dset` step and are not re-run. |
| `tests/RUN-doubles-R9-RED.txt` | 35bc6428c86bfc0c24cd068a2e8e4db41e161ca401c4e091593901b0e9236a5c | RED on the R8 bytes (`SEQF/MONF=r8/…`, `EXPECT=red`), the R9 scenarios `endframe dset9`, with the final harness and doubles bytes: **8 pass / 0 fail** = 3 RED + 4 premises + 1 check that holds on both (`dsetspace`: R8 also refuses `"dima "`). The R8 arms of `endframe`, `dsetklock` and `dsetcross` complete with rc 0. |
| `r8/` | seq 213a91b1…, mon 339a8ae9…, DRY-R8 7f4d7c2e… | The filed R8 bytes, unchanged (RED inputs). `r7/` is kept for `r8-red-green.py`. |
| `r9a/` | seq d3badab1…f193, mon 38d543bd…b896, DRY 4bf4fb22… | The R9 bytes before the observation: the inputs of the full-harness receipt. |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum`, run from the evidence directory. Every product has 0 trailing-whitespace lines; `bash -n` and `ast.parse` pass.

**Doubles changed for R9:**
- New `awk`: `exec /usr/bin/mawk "$@"` (mawk 1.3.4 20250131, the stand's awk), first in the harness PATH; `setup` refuses unless `awk -W version` is mawk 1.3.4. The whole sequence, `lockparse` included, runs under it.
- `standin-server.py`: hook `frame.fail` (the next `frame` gets an error reply and the file is removed).
- `guest/dset` and `guest-dset/{sleep10,idlenone}`: plus the root line `"IOConsoleLocked" = No`; `guest-dset/locked`: plus `"IOConsoleLocked" = Yes`.
- Every dset body has the observation line: `autolock rc=1 value=[… does not exist ]` (key absent), and `autolock rc=0 value=[1]` in `locked` and `klock`.
- New `guest-dset/klock` (key absent, IOConsoleLocked Yes), `guest-dset/crossed` (Codex 203149Z body 1: `"kCGSessionNestedKey"=({"x"=1)}` in dima's console session), `guest-dset/spaceuser` (body 2: `"kCGSSessionUserNameKey"="dima "`). Codex's probe bytes were not filed; these, like L117's, are reconstructions from the ruling's description.
- `ssh` is byte-identical to R7/R8.

## Evidence

**F1, `RUN-red-green-R9.txt`** (production `ArmMon.live_check` on fixture arm directories; the instance is built without its constructor, a boundary scope as in R7/R8):
- **RG, A1 and B1:** a closed phase at **4.000 assertions per raise** with **no end display receipt**, evaluated 3.0 s after its end mark (just after its first bracketing poll). R8: no STOP; R8 latches only once the wait expired (end + 30.5 s). R9: STOP `C2a absolute (closed phase, at its bracketing poll): burst1 dA/dN 4.000 > 3.0 (dN 6000)` and `MON.STOP` written at that poll.
- **G:** B1 at 1.6× A1 (relative only): no STOP while the end read is due (`rel_pending`), the relative STOP once the steady end state is read (R8 (c) kept).
- **G:** at MON.END (`final`) with the end display unresolved, the relative comparison is recorded unscored, not passed and not a STOP.
- **G:** an A arm's closed phase is scored at its first bracketing poll with nothing pending.
- **Harness `endframe` (GREEN on R9, RED on R8):** the stand-in fails burst1's end-mark read once. R9: arm rc 4, the latched STOP is `the display read at the end mark of burst1 failed: [frame --expect any --out …/disp-burst1-end.json] -> rc 3`; no `idle1` mark; no `sleep1`, `wake1` or `burst2` guest call. R8: the arm logs the failed read, runs the rest of both cycles and completes with rc 0.

Together these give the ordering the ruling asks for: an absolute violation latches at the first bracketing poll (≤ one 5 s poll after the end mark), and no step after a mark runs until its display read has succeeded.

**F2, `RUN-red-green-R9.txt`** (the sequence's own `G_DSET` text in bash and in dash with stubbed `pmset`/`defaults`/`ioreg` and gssh's exact wrapper → R8: `r8/l126-mon.py dset`; R9: the sequence's own `lockstate` under mawk and under gawk, records compared, → `dset --lock`):
- **RG, the reader:** R8 has no `-w0`, cuts the first IOConsoleUsers line at 3000 bytes and reads no IOConsoleLocked; R9's reader ends `ioreg -w0 -n Root -d1 …; grep -o IOConsoleUsers; grep -o IOConsoleLocked; true` with no head/cut.
- **G, the port:** the 73 lines equal L117's lines 157–229 (file sha `1c747968…`), and R8 has no such block.
- **RG (R8 gate passes, rc 0, `screen_locked no`; R9 refuses, rc 3):** L117's `split`, `odd`, `trunc`, `two`, `long` (key after > 3000 bytes: R8's own reader cut it away), `crossed` (Codex body 1); plus key absent with IOConsoleLocked `Yes`, IOConsoleLocked missing, IOConsoleLocked `Maybe`, crossed closers three levels down, a dictionary entry without a key.
- **G (R9 passes, `screen_locked no`):** L117's `no`, `keyno`, `nestedok`, a deep well-nested control, and `otherfirst` (another user's session first, not on console; R8 refused it).
- **G (both refuse; R9's outcome named):** `userspace` (Codex body 2, `"dima "`: `user_match=no`, unknown), a name carrying ` screen_locked=no ` (unknown), `other`, `none` (no IOConsoleUsers line), key Yes without the root line (unknown, not yes), `yes` (yes), ioreg rc 1 (unknown).
- In every case bash = dash, gssh's END line is rc 0, and mawk's record = gawk's record.
- **G, the observation:** with the stubbed key at `1`, the body carries `autolock rc=0 value=[1]` and `guest-dset.json` has `autologin_screen_locked {"rc": 0, "value": "1"}`, while the unlocked witness still passes (not a gate). R8's reader has no such read.
- **Harness:** `dsetklock` and `dsetcross` STOP at the arm's boot before any workload on R9 and run the whole arm with rc 0 on R8; `dsetspace` STOPs on both. Green's settings check reads lockstate's record in `guest-dset.json` in both arms (`… user_match=yes lock_key=absent console_locked=No parse=ok`), the observation (`rc 1`, key absent) and one line of each root key in the body.

**F3, `RUN-red-green-R9.txt`** (production `score` on a completed A1 arm with both cycles' receipts as the sequence writes them):
- **RG:** R8's `wakes.1` = `ok true, sleep_evidence null, wake_frame null`, no edge records. R9's `wakes.<c>` carry `sleep<c>-frame.json` (off), `sleep<c>-edge.json` (off), `wake<c>-pre-frame.json` (on), `wake<c>-edge.json` (on), `ok true`, `part1_credit full`.
- **RG:** `sleep1-edge.json` missing. R8: `part1_credit full`. R9: `partial`, `unresolved_sleep_wake {"1": ["sleep1-edge.json: missing or unreadable"]}`.
- **G:** `wake2-edge.json` with ok false: `partial`, cycle 2 unresolved, cycle 1 ok.
- **Harness green:** each cycle's four receipts in `score.json` in both arms, nothing unresolved, `part1_credit full`.

**Harness regression set (GREEN on R9):** the whole R4–R8 set, adapted only by the three green checks above (F1: every phase closed and scored at MON.END, none pending, `relative_unscored []`; F2; F3). It passed in full (169/0) on `r9a/`; the observation's paths passed again on the final bytes (51/0), as scoped in the table.

## Reused unchanged

- **R8 (a)–(d), (U):** code untouched by the three findings is byte-identical, and R8's focused cases re-run on the R9 bytes (`RUN-red-green-R8-on-R9.txt`) give RG 6/6 and G 4/5 (the miss is R8's `dset` case, superseded by F2). R8's harness scenarios (sleepshot, nojournal, nowakeedge, repeatasleep, bootsleep, dset ×3) are in the R9 GREEN.
- **R7 F1/F2, the R6/R5/R4 receipts:** byte-identical code; their scope as ruled is unchanged; the whole regression set is in the R9 GREEN.
- **The A/rollback tar `776416db…be80` and B tar `4c1c4dd1…b014`:** at their original build identities. The prior working E2E packages and receipts are preserved.
- **The L117 R5l discriminator** (180942Z wake observation): original scope.

## Residual risks and limits

- **Live registry format and the boot lock.** This lane has no live sample of the witness yet. It fails closed: `unknown` or `yes` is a STOP at the arm's boot, about 13 min into A1. L117 R5n's window showed that this guest boots locked while `autoLoginUserScreenLocked=1`. Until L117 R5o has cleared the flag and its A1 record is unlocked, this window's arms would STOP at boot. That is why the GO precondition now reads from R5o's record.
- **The guest's shell and tools.** The reader was exercised under bash and dash with stubbed pmset/defaults/ioreg and the host's GNU grep/sed; the guest's zsh and BSD tools are not exercised (as in L117's holds).
- **The pmark gate makes a transient display-read failure a STOP** (fail-closed; costs the window's remaining arms).
- Unchanged from R8: settings drift mid-arm (caught by the display-on checks), the lock screen after a forced sleep (no frame-content gate), the `displaysleepnow` / 5 s `caffeinate` ordering.
