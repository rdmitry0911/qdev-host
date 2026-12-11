# AUDIT REQUEST R8 (addendum to ALLOW_RUNTIME 185927Z): L126 B″ runtime part 1, VM 102 stock-0xeeee INTx control — display fold-ins (a)–(d) on the owner's guest settings

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T20:17:24Z.
- **Addendum to:** `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T185927Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R7_ALLOW_RUNTIME.md` (sha `55a6f0e5…5d54`) on request R7 `AUDIT_REQUEST_20261211T185347Z_…_ADMISSION_R7.md` (sha `a9878acb…8fe1`). No window has run on R7: the coordinator decided not to spend one on R7 as filed.
- **Why.** After R7 was filed, the coordinator relayed two facts from L117 R5m A1 and one owner decision:
  1. After `caffeinate -u -t 5`, the listener-free display re-slept at 18:54:58.674Z, 30.2 s after the wake.
  2. The woken display shows the macOS lock screen, whose animated wallpaper changes 54–74 % of the pixels per frame. The guest locks when the display sleeps (about +45 s).
  3. The owner approved two VM 102 guest settings: idle display sleep off (`pmset -a displaysleep 0` plus screen-saver `idleTime` 0) and screen lock off for dima. L117 applies them persistently in its R5n window (a settings boot before its arms), which comes before this window. After R5n, every VM 102 boot keeps an unlocked desktop with the display on until a forced `pmset displaysleepnow`.
- **Desk effect of facts 1 and 2 on R7** (sent to the coordinator before this filing):
  - (i) R7's sleep branch "fresh valid capture, then a sleep-vs-wake `cmp` difference" can credit a display that never slept. On this stack a slept display disables its scanout (`uniq-vgpu.c` `pvg_display_sleep`), so a successful sleep capture means the display did not sleep. The animated lock screen makes `cmp` differ in any case.
  - (ii) R7's bursts run on a sleeping display: R7 wakes it only before the pre-sleep capture. The burst exposure, and with it C3, could then rest on idle and sleep phases only, which risks INCONCLUSIVE.
  - (iii) C2a's relative rule compares a B phase with the matched A phase whatever the display state. A phase that spans a re-sleep, or arms in different display regimes, can give a false relative violation.
  - (iv) The plugin's repeated-sleep line (`, already asleep`) is counted as a transition. This only causes a fail-safe exclusion.
- **Counters:** admission addendum, not a root attempt. Root-fix counter 1/4, harness counter 2 (unchanged).
- **Preserved at:**
  - qdev-host lane branch `lane/l126-vm102-control-r8-20261211`, commit `caa652cbb199bc0184e58551fe66cfd1e67f04f4` (tree `99766758054ccdd6c65b3b8680e5410f4664cf78`);
  - first parent: the R7 lane head `0d9294a18f34ee7f21b11c14da843e747ff80212`, so R7's filed evidence stays in its history;
  - qdev-host origin main is unchanged at `e3d392a1…`;
  - pushed; `git ls-remote` shows the same SHA;
  - directory `evidence/l126-vm102-control-r8-20261211/` (60 files).

  This is evidence only, with no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for the R8 bytes for the same single VM 102 part-1 window, under the 185927Z conditions 1–4 carried forward unchanged (next section). Two named deltas:
  - condition 3's sentence "Keep the existing fresh-image or positive off-reply sleep branch" is replaced by (a);
  - (b) removes R7's pre-capture wake, which condition 3 says needs separate admission, and adds a settings gate.
- **New GO precondition (coordinator, accepted 2026-12-11):** L117 R5n's live `gstate-boot-settings` record shows:
  - `displaysleep` 0 on every `pmset -g` line;
  - `idleTime=[0]` from `-currentHost`;
  - `screen_locked=no`.

  These are the same three reads R8 gates on. R5n will provide the first live sample of them.
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout. R8 changes no guest setting: it only reads the owner's settings.

## Conditions carried forward from 185927Z (unchanged)

1. **Exact staged tuple and fresh GO.**
   - Stage the reviewed **R8** sequence `213a91b1…2072` and monitor `339a8ae9…e145` and verify their full digests. `MON_SHA` binds the monitor.
   - Stage the controller and inventory from AppleVirgl `36e3bb49fad435e1a4b7a45390734a570874a003`: `086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04` and `f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1`. The watcher pin stays `06d5d2b5aceeccf74ff3a29d8ad4d3eeb60e3ba2a0c26c73c3ce402c7e4d4931`. The AppleVirgl main controller `e13fa4c1…bfbe9` is distinct.
   - Fresh coordinator GO and a stopped-and-released handoff for the owner-approved 8 GB stock-driver tuple: scope-C disks; signed-in Finder and possible iCloud re-sign-in; 104 ownership; 103 isolation; the guarded stop fallback.
   - S0 binds the filed `102.conf`, `mem/102.cfg`, `tb/102.cfg`, `102.json`, kernel and ESP kernelcache. The per-arm tuple checks are retained.
   - Only the pinned controller may take the guarded VM 102 hard-stop fallback.
   - The `pending`, publisher and exit code are byte-identical to R7. S0 changes by one printed line only: the settings are read at the boots.
2. **Reconcile the current handoffs before GO.**
   - The R5k record (`restart-20261211T154416Z-1230148`, pre-stop boot `E7909CCD-3EDA-4B54-8958-D03CE351AC39`) is discharged per the R5l coordinator receipt (A1 boot `282C6B68-01FC-4631-8AE2-35FFC300B36C`, strict join, raw disk review; R5l W7 clean stop, both handoffs no-pending, release).
   - Verify the current pair against those receipts and any later window, including L117 R5n.
   - If either handoff is unlinked or disagrees, record the reconciled parser-readable line in both, restating RIDs with `bootuuid=`.
   - If an obligation remains: the qualified A1 recovery witness, raw disk review and exact receipt read back from both handoffs before workload. R8's settings read runs after that receipt, so a settings STOP does not hold back a discharge.
3. **Viewer absent; capture gates enforced.**
   - Close VM 102 qsm-pve-direct tabs.
   - After each arm boot, record the absence of a VM 102 media transport and of the listener/Display1 sequence. A positive takes the panel STOP path.
   - The pinned SSH user/key path carries every guest call, including the recorded five-second `caffeinate` wake after each forced sleep (unchanged) and the new read-only settings read.
   - Credit each pre-sleep or wake capture only after its guest payload succeeds, the bound endpoint check is positive and the image is fresh and valid.
   - **Delta (a):** the sleep branch is now the endpoint OFF plus the journal asleep edge. A capture during the sleep is a STOP.
   - An off, missing or invalid required capture takes the filed STOP path, as a measurement-harness negative.
4. **Four-arm, scoring and restoration gates.**
   - A1 → B1 → A2 → B2 under the filed deadline and reserves.
   - C1/C2a/C4 and positive watcher custody on their filed gates.
   - C3 uses only completed unlatched arms and common eligible phases with both successful display reads, a steady state and an equal state in all four arms. Corroborate boundary ambiguities or an empty transition list against the PID-qualified end journal and phase marks. Unresolved display coverage excludes the phase. Fewer than three phases gives C3 INCONCLUSIVE.
   - R8 (c), (d) and (U) below apply this condition's display language more strictly; nothing is relaxed.
   - Restoration, terminal and release receipts in both handoffs; the filed release and claim-retention rules.

## R8 changes

Diff against R7: sequence −16/+50 lines, monitor −21/+143. R7's bytes are archived unchanged in `r7/` (seq `727aa8ae`, mon `6958a905`, DRY-R7 `07573450`).

**(a) Sleep and wake evidence without image comparison** (`l126-seq.sh` sleep and wake steps of the cycle; `l126-mon.py` `dedge`).
- `TS` (the epoch just before `gx sleep`) and `TW` (just before `gx wake`) are recorded. The dry print shows them as `<T_SLEEPc>` / `<T_WAKEc>`.
- **Sleep step:**
  - If a capture during the sleep succeeds (`shot` and `pngok` both pass), the step exits 9. The latched STOP line shows `-> rc 9`, and its command text names the cause: "a fresh capture during the sleep: the display did not sleep".
  - Otherwise the step requires `frame --expect off` and `dedge --state off --since TS`: the live journal follower's `display.tsv` must hold a real asleep edge at or after the call.
  - A capture that exists but is invalid does not count as evidence either way; it falls through to the OFF checks.
- **Wake step:**
  - `frame --expect on` (R7);
  - then a fresh valid capture;
  - then `dedge --state on --since TW`.
  - There is no `cmp` and no sleep kind. On the owner's settings the woken screen is the unlocked desktop, but no gate depends on that.
- **`dedge`:**
  - It passes when an edge to the requested state exists at or after `--since`. A later edge does not undo it; for example, the 30 s re-sleep seen on the R5m tuple. The current state is the endpoint's, checked in the same step.
  - It fails on an unreadable or malformed `display.tsv`.
- **Window between `TS` and the call:** an edge there (about 1 s: `cok`) can only be the display's own sleep. The state is OFF either way, which is what the sleep phase needs.

**(b) The owner's settings: a per-boot gate, and display-on checks instead of wakes** (`G_DSET`, `gx dset`, the arm step before `gx drv`; `l126-mon.py` `dset`).
- **The read:** `G_DSET` is L117 R5n's `SETREAD` + `LOCKREAD` (`/srv/project/_l117_products/icons-ab/l117-icons-arm.sh` 59591a90, lines 111/114) verbatim, with absolute paths. It runs read-only as dima with no credential:
  - `pmset -g` (raw lines, `P| ` prefix);
  - `defaults -currentHost read com.apple.screensaver idleTime`;
  - `ioreg -n Root -d1`'s `IOConsoleUsers` line.
- **The parser:** `dset` ports L117's `lockstate()` rule (lines 141–148). It passes only when all of these hold:
  - pmset rc is 0, and every `displaysleep` line is 0 (at least one line);
  - idle rc is 0 and the value is `[0]`;
  - ioreg rc is 0, the first console session is dima, on console (`Yes`), and there is no `"CGSSessionScreenIsLocked"=Yes`.

  Anything else, including an unparsed body, fails with the reason in `guest-dset.json`.
- **Placement:** each arm's boot, after the boot checks and A1's receipt, before any workload (`drv`, `irqgfx` … `burst`). A failure is a STOP and a guarded exit, so a missing setting refuses before A1's workload. S0 cannot read the stopped guest. It prints that the first read is A1's boot, as L117 R5n does.
- **Display checks:**
  - R7's `gx dwake` before the pre-sleep capture is removed. Each burst and each pre-sleep capture is now preceded only by `frame --expect on` (`burst<c>-pre-frame.json`, `pre-sleep<c>-frame.json`); a display that is off is a STOP. There is no guest action.
  - The forced `pmset displaysleepnow` and the recorded `caffeinate -u -t 5` wake after it are unchanged.
  - With the settings in effect, every phase except sleep should be steady ON. Expected C3 eligibility: all 8 phases (bursts still need dN ≥ 1000). This replaces the R7 regime of mostly display-off phases on a lock screen, and is closer to VM 104's real case.

**(c) C2a relative rule only for a steady, equal display** (`select_match(..., disp)`, `score`, `ArmMon.violation` / `live_disp`).
- **Score:** a B phase's relative comparison is scored only when that phase is steady (both marks read and equal, no edge inside), and only against an A phase whose `mon-<phase>.json` display is steady in the same state. Otherwise it is `unscored`, with the reason recorded.
- **Live latch:** it uses the same rule. An open phase's state is its begin read plus no live edge since. A closed phase is evaluated once its end read exists, normally under 1 s after the mark and at most 30 s; this also applies to that phase's absolute check.
- **Unchanged:** the absolute rule (`ABS_RATE` 3.0) still applies to every phase.

**(d) A repeated asleep line is no edge** (`disp_edge`). The plugin logs the asleep line on every sleep message, adding `, already asleep` when the display already slept (3188f8e `uniq-vgpu.c:1370`, ea1ad23 `:1353`). The follower now writes only real edges to `display.tsv`. Awake lines are logged only on a change (`:1393`, `:1410`).

**(U) Unreadable display file.** `score` now records `transitions: null` when `display.tsv` is missing or malformed, where R7 recorded `[]`. Such a phase is not steady and is excluded from C3. This is the ruling's condition-4 note "an unreadable transition file can look empty to the scorer".

**Cost per arm:** one `dset` call (about 1 s, cap 40 s), 4 frame reads and 4 `dedge` reads (sub-second each), minus R7's two `dwake` calls. This fits inside `ARM_NEED_S` 1800 (unchanged).

## Products

The directory `/srv/project/_l126_vm104hang/vm102-control/` and the lane-branch copies are byte-identical.

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | 213a91b1eecf320419f5224a542e2e54b49f148672801212b3c18afbc6842072 | The R8 sequence. `MON_SHA` binds the monitor below. |
| `l126-mon.py` | 339a8ae9b25c21ee28f3a532fb634dea5f254b0d7e5122323bdf540b81ade145 | The R8 monitor: `dedge`, `dset`, `disp_edge`, `load_dt`, `dsteady`; display-aware `select_match` / score / live latch. |
| `DRY-R8.txt` | 7f4d7c2ea9279b103ff1b56c9c877c1d7629ac660b3b22161ad1bab1ebbe8e51 | `SEQ_DRY=1` output (= `bash tests/dry-r8.sh`): regenerated twice byte-identical, 338 lines, all 7 phases rc 0. |
| `tests/dry-r8.sh` | 1d48d2291923f6bc0d0472a53e62da8a54986aba033aa9e5bfbd0494a3e4b85b | Its generator (stdout only). |
| `tests/r8-red-green.py` | feec29440f8b9307bd8b830afa9bf71a3995df7c6373b9838f06a682d1b39373 | Function-level cases on production code: R7 `r7/l126-mon.py` versus R8. |
| `tests/RUN-red-green-R8.txt` | df2735084a8eb00c710d3a43c1430e75e4ed78d1e30fb117430734553438e795 | **RG 6/6, G 5/5** (below). |
| `tests/RUN-red-green-R7-on-R8.txt` | 82dbcec9044c01acace82b8cb3d0c04fa9d2b33f8d32a0dd653adc29582b167d | The filed R7 cases (`r7-red-green.py` `0fe78b53`, from the R7 evidence directory) run against the R8 bytes: **RG 4/4, G 11/11**. F1/F2/W hold on R8. |
| `tests/run-doubles-r8.sh` + `tests/doubles/` (47 files) | d06b2221d6614a9c3ff6d97d8f1bba9a5e57976f83dd34b9f7b75d773c95ce5f; doubles tree 9631c88d07bfe9369e53657709051b3a1da6f65dbb6f17ef0431c226404e7128 | The R7 harness with the regression set kept, adapted only where R8 changed a contract (listed below), plus the R8 scenarios. |
| `tests/RUN-doubles-R8.txt` | 15f5f2c7e685740123021037b6c76f65540fe71d848833b5483860164c45fac7 | GREEN on the R8 bytes (`UNDER TEST: seq 213a91b1… mon 339a8ae9…`), whole harness: **158 pass / 0 fail**. That is R7's 142 checks (one green sleep check replaced by three R8 checks, a net +2) plus 14 in the R8 scenarios. |
| `tests/RUN-doubles-R8-RED.txt` | 6a7cbe5725ef77e2196fedf6e4ef3bd4696c4a3c0404a4410caa79a8cefbe868 | RED on the R7 bytes (`SEQF/MONF=r7/…`, `GFIX=r6`, `EXPECT=red`), the 8 R8 scenario runs, same harness and doubles bytes: **16 pass / 0 fail** = 8 RED plus 8 premises. Every R7 arm completes with rc 0. |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum`, run from the evidence directory.

**Doubles changed for R8:**
- `standin-server.py`: hooks `display.nojournal` (drop all display lines, or the on/off edge's line) and `display.repeat` (the plugin's `, already asleep` line every 1 s while asleep).
- New `guest/dset`: the owner's settings in effect, a synthetic body in the shape of L117 R5n's `SETREAD` output. No live sample exists yet; R5n's settings record is the GO precondition above.
- Variants `guest-dset/{sleep10,idlenone,locked}`.
- `ssh` is byte-identical to R7.

## Evidence

**RG (R7 RED, R8 GREEN), `RUN-red-green-R8.txt`:**
- **C score, idle1:** B1 runs at 1.6× A1 with B steady ON and A1 steady OFF. R7 scores `rel fail`; R8 scores `unscored (A1: display off … not the phase's steady on)`.
- **C score, postwake1:** B1 runs at 1.6× with a re-sleep inside the phase. R7 scores `rel fail`; R8 scores `unscored (not steady)`.
- **C live, open phase:** R7 latches STOP `C2a relative (open phase) … 1.600 > 1.5 x A1`; R8 does not latch.
- **C live, closed phase:** R7 latches STOP `C2a relative (closed phase …)`; R8 does not latch.
- **D:** on the plugin's repeated-sleep line, R7's follower writes an `off` row; R8's `disp_edge` returns `None`.
- **U:** with `display.tsv` missing, R7 records `transitions []`, which counts as steady. R8 records `null` and the phase is not steady.

**G (R8 only):**
- The relative rule still applies to a steady display equal to A1's: score `fail` at 1.6× and `pass` at 1.2×; the live latch STOPs at 1.6×.
- `disp_edge` keeps every real edge shape (asleep; awake after a wake; awake after a reset).
- `dedge` cases:
  - a wake edge followed by a re-sleep passes;
  - no edge after the call fails;
  - an edge only before the call fails;
  - a malformed file fails.
- `dset` on 7 bodies: the ok fixture passes. Each of these fails with its reason: `displaysleep 10`, idleTime missing, locked, another console user, a second profile with `displaysleep 2`, ioreg rc 1.

**Harness, R8 scenarios (GREEN on R8; RED on R7, where every R7 arm completes rc 0):**
- `sleepshot`: captures succeed while the display is off. R8 STOPs with step rc 9; R7 credits the arm.
- `nojournal`: no asleep line reaches the journal. R8 STOPs at `dedge off` before the sleep phase.
- `nowakeedge`: no awake line reaches the journal. R8 STOPs at `dedge on`, with no wake credit.
- `repeatasleep`: `sleep1`/`sleep2` are steady OFF with no transition, and `display.tsv` holds the real edges only.
- `bootsleep` (re-targeted): the display is asleep from readiness. R8 STOPs on the endpoint check before `burst1`, with no burst and no guest display action; R7 runs the burst asleep and completes.
- `dset` ×3 (`sleep10`, `idlenone`, `locked`): STOP at the arm's boot with the reason in `guest-dset.json`, with no `drv` read and no burst.

**Harness regression set, adapted where R8 changed a contract:**
- `green`:
  - both arms use the single sleep branch: OFF plus the asleep edge after the call, no sleep capture and no `.kind` file; wake is ON plus capture plus the awake edge;
  - `guest-dset` is ok in both arms, read before `burst1`;
  - there is no `dwake` session;
  - every non-sleep phase is steady ON and both sleep phases steady OFF;
  - B1's relative rule matched A1 on all 8 phases with equal steady displays, and passed.
- `samecap`: now expects the rc 9 sleep-capture STOP.
- R7's (W) green check no longer requires `dwake` payloads.

## Reused R7 receipts (unaffected inputs)

- **F1 (watcher cleanup, gate, inventory) and F2 (`pending`):** the code is byte-identical in R8. The filed R7 cases re-run on the R8 bytes give RG 4/4 and G 11/11, and the whole regression set is in the R8 GREEN.
- **The R6/R5/R4 receipts (restart budget, exit publication and refusal, released-claim recovery, boot binding):** their scope as ruled is unchanged.
- **The A/rollback tar `776416db…be80` and B tar `4c1c4dd1…b014`:** used at their original build identities.
- **The L117 R5l discriminator** (WAKE OBSERVED, 180942Z): it still covers the post-sleep `caffeinate -u -t 5` wake, which R8 keeps.

## Residual risks and limits

- **The settings read has no live sample yet.** The parser fails closed. The coordinator's precondition (L117 R5n's live record with the same three reads) closes this before GO.
- **Settings could drift mid-arm, or a setting could be ineffective.** The display-on checks before each burst and pre-sleep capture catch this as a STOP, and a non-steady phase is excluded. The settings are not re-read mid-arm.
- **Lock screen after the forced sleep.** If the owner's lock-off does not hold, the woken screen could be the lock screen. No gate reads frame content (`pngok` checks freshness and validity only), the regime would be the same in all arms, and the bursts run before the cycle's forced sleep. The settings read at boot shows the session unlocked; it is not re-read after each wake.
- **`pmset displaysleepnow` under the 5 s `caffeinate` wake.** This ordering is unchanged from R7, and the R8 sleep evidence (OFF plus an asleep edge after the call) now proves the sleep took effect, or STOPs.
