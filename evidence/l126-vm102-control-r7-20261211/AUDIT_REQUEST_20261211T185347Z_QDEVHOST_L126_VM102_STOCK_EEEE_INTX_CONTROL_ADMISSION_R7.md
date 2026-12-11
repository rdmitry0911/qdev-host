# AUDIT REQUEST R7: L126 B″ runtime part 1, the bounded VM 102 stock-0xeeee INTx control (admission refile)

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T18:53:47Z.
- **Refiles:** `AUDIT_REQUEST_20261211T173432Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R6.md` (sha `bc746ea2…0b93`).
  - It answers REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T174006Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R6_REWORK.md` (sha `feeff32c…4913`), findings 1–2.
  - Per its refile note, R7 is a narrow wrapper and parser refile: refreshed pins, a new dry transcript, focused RED/GREEN checks for the two findings, and reuse of the unaffected receipts.
  - It also carries the display branch **(W)**, chosen by the coordinator from the L117 R5l display-wake discriminator:
    - admitted by ruling `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T174200Z_QMETAL_L117_R5L_ADDENDUM_DISPLAY_WAKE_DISCRIMINATOR_ALLOW.md` (sha `9b720db9…5c81`);
    - receipt `/srv/project/_l117_receipts/icons-r5l-window-20261211/display-wake-discriminator.txt` (sha `1143ae97…1c8f`);
    - classified **WAKE OBSERVED** in `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T180942Z_QMETAL_L117_ICONS_R5M_DISPLAY_WAKE_WARM_CLOSE_ALLOW_RUNTIME.md` (sha `5a443be9…1e93`), section "R5l discriminator classification".
- **Counters:** this is an admission rework, not a root attempt. The root-fix counter stays at 1/4 and the harness counter at 2.
- **Preserved at:**
  - qdev-host lane branch `lane/l126-vm102-control-r7-20261211`, commit `3c858a8c9dbad6c646c5bc642d364bdf6ece9510` (tree `4e98f37094938bb6f5962b819c7b5c55b01514e3`);
  - first parent: qdev-host main `e3d392a14964bc963b3bd4ce590346b20f9a7ea4` (origin main unchanged since R5);
  - pushed; `git ls-remote` shows the same SHA;
  - directory `evidence/l126-vm102-control-r7-20261211/`.

  This is evidence only, with no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for part 1, effective only when all of these hold:
  - **Controller: stage and verify the exact reviewed controller (as ruled).**
    - AppleVirgl main has moved to `0278973b`, whose `l125-stand.sh` is `e13fa4c1…bfbe9` (L117's `halted EPOCH`).
    - The L126 path keeps the reviewed pin `086b140a…aa04`, which resolves at `36e3bb49fa`. The coordinator stages `git -C /srv/project/apple-virgl show 36e3bb49fa:evidence/runs/l125-hdmi-display1-stand/l125-stand.sh` (and `l125-procinv.py` from the same revision) into `$K/bin`.
    - S0 refuses any other bytes (`CTL_SHA`, step 10), and `cok` re-verifies before every controller call.
    - Checked on the host now: at `36e3bb49fa` the files hash to `086b140a…aa04`, inventory `f0bd9745…6db1` and watcher `06d5d2b5…4931`. At `0278973b` the controller is `e13fa4c1…` and the other two are unchanged.
  - **The owner-approved 8 GB tuple (unchanged):** `102.conf` `f9d2b457…34f3` (`CONF102_S0`), `mem/102.cfg` `fd9228ea…9a15` (`RCMEM_S0`), `tb/102.cfg` `6eacdfe6…409d` (`RC_TB`), `102.json` `bf1febf1…`, kernel `40AB8DEA`, ESP kernelcache `42270349…98e1`.
  - **Fresh coordinator GO** as ruled: the stopped-and-released handoff; scope-C disks; signed-in Finder (possible iCloud re-sign-in); 104 ownership; 103 isolation; the four-arm and restoration gates.
  - **Reconciled handoffs (new with F2).** If either stand handoff's last obligation line carries `prior obligation UNKNOWN`, `restart UNATTRIBUTED` or `UNJOINED controller call`, the coordinator writes a reconciliation line in both handoffs before the GO. That line restates the inherited RIDs and their `bootuuid=` in the parser phrase (`PENDING BOOT CHECK …` or `no hard-stop obligation is pending`). S0's `pending` refuses until then.
  - **No-viewer GO condition (carried, unchanged).** VM 102 qsm-pve-direct tabs are closed before the window. After each arm boot the coordinator records the absence of both qsm signals for vmid 102:
    1. a per-VM media transport process for vmid 102;
    2. in the 102-gpu0r session or journal, `listener registered (Unix.Map: yes)` followed by `ui_info WxH … from Display1: queued`, then `set_mode_list`.

    A positive takes the panel STOP path. The (W) wake below needs no listener and does not change this condition.
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout.

## Products

The directory `/srv/project/_l126_vm104hang/vm102-control/` and the lane-branch copies are byte-identical. R6's filed bytes are archived unchanged in `r6/` (seq `bbe80345`, mon `8d4ca41a`, DRY-R6 `825f962e`). `r5/` and `r4/` are not repeated; they are on the R5 and R6 branches.

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | 727aa8ae2b9745d3c3fa6151003b191fa203dff017a9845e7589cfe94f4678fb | The R7 sequence (133 diff lines against R6). `MON_SHA` binds the monitor below. |
| `l126-mon.py` | 6958a905c3ffb0cc257ace320c13e8aaca63d0be880cb1f56702acce1c2db212 | The R7 monitor (81 diff lines): `pending` refuses unlinked obligations; `score`/`final` carry the watcher cleanup disposition and the per-phase display state; `frame --expect any`; the live follower records display-sleep transitions. |
| `DRY-R7.txt` | 07573450acdd2b56838731fb78d1decd76311d645fcfbcd6a377fa957c516826 | `SEQ_DRY=1` output (= `bash tests/dry-r7.sh`, regenerated twice byte-identical, 331 lines, 7 phases rc 0). |
| `tests/dry-r7.sh` | 92e7fea9ac80f7924d23e453a01c1d8388aa3c70f7a4e686503cfcfb42374eda | Its generator (stdout only). |
| `tests/r7-red-green.py` | 0fe78b53a193c28168dd0a2f4d77c526e4870037e4c6bf94f1b87f6bd2f545e0 | Function-level cases on production code. F1 extracts the sequences' own shell functions (R6's `wquiesce` and its filed arm-gate command from `r6/l126-seq.sh`; R7's `wquiesce`/`wterm`/`wrec`/`wdisp`/`wgate`/`wsnap`) and runs them with `bash -c` on fixture watcher directories, with a `sleep` process as the watcher PID. The only non-production line is the unconfirmed-stop case's `tstates` boundary stub (a thread that does not reach state T). F2 runs both monitors' `pending` on L117 R5k's real W7 line (`w7-exit.out` line 53, read-only) followed by a publisher-shaped line. W runs R7's `final` on fixture score records. |
| `tests/RUN-red-green-R7.txt` | 069c8a2658fddf08a755f17df1dbfadacaae6177d235b8088ba4b3b92d9fffc0 | **RG 4/4 RED on R6 and GREEN on R7; G 11/11.** |
| `tests/run-doubles-r7.sh` + `tests/doubles/` (43 files) | 9b97d67e2582fc729fe62e9d7b228f175078e03ecbbed45aded8e39081bc79e2; doubles tree 47c32c3418d152ed57409d73d5e9bffe362a470f8656818264aa4bfabd11fca2 | R6's off-stand harness. The regression set is kept, adapted only where R7 changed a contract: the checked disposition wording; the inventory's `terminal: COMPLETE` in earlytrig and endtrig; the UNKNOWN refusal wording; and each check now runs in a subshell, so an `exit 1` inside a check fails that check instead of ending the harness. Added: 3 R7 scenarios (owntriglog, pendunrid, bootsleep) and one R7 check on the green run. |
| `tests/RUN-doubles-R7.txt` | b97b18417448746ea78baee5a27241c0ba7b3704d8cc971f0cc3a37cc920c04a | GREEN on the R7 bytes, the whole harness: **142 pass / 0 fail**. That is R6's 135 checks (with the adaptations above) plus 7 new ones: the green run's (W) check and the 6 checks of the 3 R7 scenarios. |
| `tests/RUN-doubles-R7-RED.txt` | 1f124514a80f2b7085b977a9622c1dddfab3f9c401632ffac1125a52d5ceccd7 | RED on the R6 bytes (`SEQF/MONF=r6/…`, `GFIX=r6`, `EXPECT=red`), the 3 R7 scenarios, with the same harness and doubles bytes: **6 pass / 0 fail = 3 of 3 RED checks + 3 premise checks** that hold on R6 too. |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum`, run from the evidence directory.

**Doubles changed for R7.**
- `watch-double.py` (fidelity): on a trigger it now follows the pinned watcher's order (`intx-watch.py` 36e3bb49fa: `:85`/`:105` log, `:329` `trigger.txt`, `:439` `TRIGGERED`):
  1. the flushed `TRIGGER` log line;
  2. `trigger.txt`;
  3. the snapshot;
  4. `TRIGGERED` opened ("w"), then written;
  5. the marker;
  6. `snapshot done in X s`.

  Two window hooks (default 0): `watch.logonly_s` (between the log line and `trigger.txt`) and `watch.termgap_s` (between opening `TRIGGERED` and writing it).
- `standin-server.py` (fidelity): a change of the stand-in display state is logged in the plugin's `display_sleep` asleep/awake line shapes (`plugins/uniq-vgpu/uniq-vgpu.c` `pvg_log`). `git grep` confirms the lines at both `ea1ad23` (A) and `3188f8e` (B).
- `ssh`: `dwake` sets the stand-in display on, as `wake` does; `guest/dwake` is its empty fixture.
- `systemctl`: comment only.

The harness scope is unchanged: these runs are not stand, guest, GPU or live-controller evidence, and not timing at the filed durations.

**Re-run scope.** F1 changes every arm end and every triage (the gate, the record, the inventory), and (W) changes every arm's capture order and phase marks. So the whole harness was re-run GREEN on the R7 bytes. RED was run for the R7 scenarios only; the R6 RED receipts stay on the R6 branch.

## Finding 1: the cleanup disposition is carried through the gate, the STOP, the score and the inventory

- **One checked disposition per cleanup.** Every watcher cleanup writes exactly one line `<ts> watcher <pid>: DISPOSITION=<D> <detail>` to `$A/watch-stop.txt` (also in `seq.log`). `D` is one of:
  - `DISARMED`: every thread was confirmed in state T and nothing was logged or written (no `TRIGGER` line, no `trigger.txt`, no `TRIGGERED`). This is the only disposition that permits arm credit.
  - `FIRED_TERMINAL`: resumed, and the complete terminal appeared within the drain.
  - `FIRED_PARTIAL`: resumed, but the drain bound was reached, or the watcher ended, without the complete terminal. The files are kept and listed, and the detail says `TRIGGERED incomplete: N bytes` or `absent`.
  - `UNCONFIRMED`: a thread did not reach T and nothing was seen; resumed and stopped, "NOT confirmed disarmed". Also written when the record is unreadable, the unit query fails, or an owned watcher has no MainPID.
  - `ENDED`: the watcher was gone before its stop, or its unit was already inactive or unloaded.
- **A log-only trigger now reaches the gate and the inventory.** `wfired` is unchanged: `trigger.txt` or `TRIGGERED` exists, or `watch.log` has a `^<ts> TRIGGER ` line. R6 used it only inside `wquiesce`; R7 also uses it in the gate and to decide whether the inventory runs.
- **The complete terminal (`wterm`).** `TRIGGERED` must be exactly one newline-terminated line matching `<ts> INTX-WATCH TRIGGERED vm=102 … snapshot=/<path>`, and `watch.log` must have the later `snapshot done in` line.
  - A zero-byte or cut `TRIGGERED` no longer ends the drain.
  - The drain runs to its charged bound (`L126_WDRAIN`, unchanged from R6), and the result is `FIRED_PARTIAL`.
- **The arm gate after cleanup (`wgate`)** replaces R6's three-path check.
  - It credits the arm only when the last record is `DISARMED` and no trigger artifact (a log line, `trigger.txt`, `TRIGGERED`, the marker) exists after it.
  - Otherwise it fails with the disposition line, and the arm STOPs with `no arm credit: watcher cleanup disposition <D>: <line>` in `L126.STOP`. No `arm-X.done` and no `score.json` are written.
- **Scoring.** `score` records `watcher_cleanup` (disposition and line) and sets `part1_credit` to `none (watcher cleanup <D>)` unless the disposition is `DISARMED`. `final` re-reads each arm's `watch-stop.txt` and returns C3 INCONCLUSIVE, naming every arm whose cleanup is not `DISARMED`.
- **Triage inventory.** `snaprec` runs whenever a trigger is seen or the disposition is anything other than `DISARMED` or absent. It calls `l126-seq.sh wsnap ARMDIR` as a bounded step, which prints:
  - the cleanup line and the disposition;
  - `terminal: COMPLETE`, or `terminal: INCOMPLETE (TRIGGERED N bytes|absent): partial snapshot kept`;
  - the count of logged `TRIGGER` lines, with up to 5 shown;
  - each file's size and hash.
- **RG cases (R6 RED, R7 GREEN), `RUN-red-green-R7.txt`:**
  - Log-only trigger at drain bound 0:
    - **R6:** records "FIRED … TRIGGERED ABSENT", and its gate returns 0 (credited).
    - **R7:** `FIRED_PARTIAL`, gate 1, inventory "logged trigger lines: 1".
  - Unconfirmed stop (thread states `S T`), nothing fired:
    - **R6:** "NOT confirmed disarmed" and gate 0.
    - **R7:** `UNCONFIRMED`, gate 1, inventory "logged trigger lines: 0".
  - Zero-byte `TRIGGERED` with drain bound 3 s:
    - **R6:** "TRIGGERED present after 0 s".
    - **R7:** `FIRED_PARTIAL` "drain bound 3 s reached … TRIGGERED incomplete: 0 bytes", inventory `terminal: INCOMPLETE (TRIGGERED 0 bytes)`, gate 1.
- **G cases:**
  - a cut `TRIGGERED` line (51 bytes, no newline) is partial;
  - the complete terminal gives `FIRED_TERMINAL`, and still no credit;
  - a clean watcher is `DISARMED` (gate 0), and a `TRIGGER` line appended after that record withdraws the credit (gate 1);
  - no record gives `NONE`, gate 1;
  - `final` withholds C3 when B1's cleanup is `FIRED_PARTIAL`.
- **Harness `owntriglog`** (new): the trigger fires at the watcher query inside `own`, after MON.END and the monitor's exit. `watch.logonly_s` = 30 s widens the real window between the log line and `trigger.txt` beyond the drain bound.
  - Premise (holds on both): only the `TRIGGER` line exists (no `trigger.txt`, `TRIGGERED` or marker).
  - **RED on R6:** arm rc 0 in 57 s, credited: `arm-A1.done` and `score.json` exist, with the record "FIRED: resumed; drain bound 10 s reached, TRIGGERED ABSENT: partial snapshot kept (watch.log)".
  - **GREEN:** rc 4; `L126.STOP` has "no arm credit: watcher cleanup disposition FIRED_PARTIAL"; no `arm-A1.done`, no `score.json`; `triage-snapshot.txt` has "logged trigger lines: 1".
- **Harness `owntrig`/`owntrigx` (re-targeted).** GREEN now checks:
  - `DISPOSITION=FIRED_TERMINAL … the complete terminal`;
  - `DISPOSITION=FIRED_PARTIAL … drain bound N s reached without the complete terminal (TRIGGERED absent): partial snapshot kept`;
  - the inventory's `terminal: INCOMPLETE` and `cleanup: … FIRED_PARTIAL`.

  The green run checks `DISPOSITION=DISARMED` and `"disposition": "DISARMED"` in both arms' `score.json`.
- **Limit (unchanged by design):** as in R6, an event the watcher holds in memory with no `TRIGGER` line yet at the SIGSTOP instant counts as disarmed.

## Finding 2: an unlinked inherited obligation is a refusal in either handoff

- **`pending`** now checks first, before the agreement check, whether either file's last parser-phrase line contains `prior obligation UNKNOWN`, `restart UNATTRIBUTED` or `UNJOINED controller call`. If so, it returns rc 3, "an inherited obligation that names no restart ID (…): the coordinator reconciles both handoffs before any S0", whatever other RIDs the same line names.
- **Reconciliation** is a later coordinator line in both handoffs with a parser phrase that restates the RIDs and their `bootuuid=`. The next S0 reads that line; nothing else is accepted.
- **The guarded exit is preserved.** The publisher is unchanged: it still writes the UNKNOWN entry and the joined exit terminal on the same line. The exit runs and releases as before.
- **RG case:** both files hold the real R5k line, then "… prior obligation UNKNOWN … Exit VM 102 terminal: confirmed by the controller terminal line of restart-20261211T180000Z-777 … PENDING BOOT CHECK …".
  - **R6:** rc 0, pending with RID `…180000Z-777` only and boots `[]`. The `…154416Z-1230148` / `E7909CCD…` obligation is lost.
  - **R7:** rc 3, "names no restart ID".
- **G cases:**
  - `UNATTRIBUTED` and `UNJOINED` entries beside a RID are refused;
  - UNKNOWN in one handoff only is refused as such;
  - after a reconciliation line in both files, `pending` returns the restated RID `…154416Z-1230148` and boot `E7909CCD…`;
  - the R5k line alone still reads as pending (no regression).
- **Harness `pendunrid`** (pendunread extended with the clean-stop case):
  1. Both handoffs are seeded with the R5k line.
  2. The S0 record is truncated after the claim.
  3. A1 restarts VM 102 and stops ("prior-pending.json unreadable").
  4. The guarded exit runs a clean ACPI stop (join: `hard-stop: no (stop record: not submitted)`), rc 0, released.
  5. Both last lines carry `prior obligation UNKNOWN` plus `Exit VM 102 terminal: confirmed by the controller terminal line of restart-…`.

  - **RED on R6:** rc 0, pending with only the exit's RID `restart-20261211T181837Z-1366900` and boots `[]`. The inherited `…154416Z-1230148` / `E7909CCD…` obligation is lost.
  - **GREEN:** rc 3, "names no restart ID".
- **Retained:** `pendunread` (GREEN with the new wording) and `a1onesided` (the one-sided-receipt regression) pass in the full GREEN run.

## Display branch (W): a recorded wake and a display-state check before every capture

**Why.** With no Display1 listener, VM 102's display sleeps about 46–50 s after boot. L117 R5l showed `[QMU] displaySleepState: display=0 sleeping=1` and `display_sleep: display 0 asleep (front 2): scanout disabled until the wake`, and the controller `shot` returned `err scanout off`. So R6's pre-sleep capture (≥ 5 min after boot) would STOP every arm, and C3's phases would mix display-on and display-off traffic.

**The discriminator.** L117 R5l, ruling 174200Z, receipt sha `1143ae97…`; classified WAKE OBSERVED by 180942Z (sha `5a443be9…`). On B1's slept boot:
- baseline: shot `err scanout off` at 17:47:50Z, journal asleep since 17:37:37Z, no listener;
- wake: `caffeinate -u -t 5` as `dima` over the pinned key (no sudo, no credential) at 17:47:51.065Z, guest rc 0;
- at 17:47:51.190Z the same qdev-host process logged `displaySleepState: display=0 sleeping=0`, `display 0 awake (mode 2880x1800, front 2): scanout enabled again` and `scanout on 2880x1800`, with 0 listener lines;
- the follow-up shot 3 s after the call was `ok 1212 2880x1800`, nonblack 1.000.

The classification gives no A/B, visual or E2E credit. It leaves open how long the display stays awake after the assertion expires.

**What R7 does.**
1. **Recorded wake before the pre-sleep capture.** Each cycle now runs `gx dwake <c>` (cap 40 s, cancellable):
   - the command is the reviewed `G_WAKE`, `/usr/bin/caffeinate -u -t 5`, over the same pinned `gssh` as `dima`;
   - its payload `$A/g/dwake<c>.payload` is write-once, with `L126-BEGIN/END … rc=0`;
   - it is a work-level guest action behind the same fence as `gx wake`.
2. **Display-state check before every capture.**
   - `frame --pid $PID --ctl $C102 --expect on` (cap 20 s) runs on the bound endpoint before the pre-sleep capture (`pre-sleep<c>-frame.json`) and before the wake capture (`wake<c>-pre-frame.json`).
   - A display still off is a STOP: a measurement-harness negative, not a result.
   - The wake capture itself still follows R6's `gx wake` (the same `caffeinate -u -t 5`) and `gx rt`.
   - The sleep capture is unchanged: a fresh capture, else the parsed `ok <seq> off` (positive sleep evidence).
3. **Per-phase display state for C3.**
   - Each phase mark (begin and end) records the bound endpoint's state with `frame --expect any` (`disp-<phase>-<begin|end>.json`, cap 20 s, cancellable). This is recorded, not a gate: a failed read leaves that phase without a state.
   - The monitor's live journal follower (already bound to the qdev-host PID) now also keeps the plugin's `display_sleep: display 0 asleep|awake` lines in `display.tsv`, with the follower's timestamps.
   - `score` stores per phase `display: {begin, end, transitions}`, where transitions are those inside the phase window.
   - `final` admits a phase to C3 only when its display is steady in every arm (begin = end, no transition inside) and the state is the same in all four arms. Excluded phases are listed in `c3.display_excluded` with each arm's state; admitted ones in `c3.display_states`. `C3_MIN_PHASES` (3) is unchanged, so too few steady phases give INCONCLUSIVE.
- **Not changed:** the no-viewer GO condition (the wake needs no listener); C1/C2a/C4; the A/B tars; no qdev-host argument (no `display-modes=fixed`).
- **Cost per arm:** two `dwake` calls (about 5–6 s each, cap 40 s) and 20 frame reads (sub-second, cap 20 s each), inside `ARM_NEED_S` 1800 (unchanged).
- **Evidence:**
  - G (`RUN-red-green-R7.txt`): `final` admits burst1, idle1 and sleep1 (off in all arms). It excludes idle2 (B1 on, the others off), postwake1 (A2's end read failed) and burst2 (two transitions inside the phase in B2).
  - Harness `bootsleep` (new): the stand-in display is off from the monitor's readiness on, as after the real ~50 s sleep.
    - Premise: the arm reached its first capture with the display asleep.
    - **RED on R6:** arm rc 4 after 18 s: STOP at the pre-sleep capture (`ctl shot A1-pre-sleep1 … pngok` rc 3, the display asleep); no frame or display records.
    - **GREEN:** rc 0; `dwake1`/`dwake2` payloads exist; every `pre-sleep<c>-frame` and `wake<c>-pre-frame` is on; `display.tsv` is `off on off on off on`; `score.json` has eight phases, with burst1, idle1 and sleep1 `off/off/0` and postwake1 `on/on/0`.
  - The green run checks the `dwake` payloads, the frame records and the eight per-phase display records in both arms.
- **Residual risk (the open point 180942Z names).** The discriminator's shot was taken during the 5 s assertion. R7's check and capture come after the assertion ends, because the `ssh` returns after about 5 s; L117 R5m also samples after the SSH call returns.
  - The display should stay on through the guest's idle period (about 46–50 s was observed after boot).
  - If it does not, the `--expect on` check turns the miss into a STOP rather than a bad capture.
  - The first window's records (`dwake<c>.payload`, `pre-sleep<c>-frame.json`, `display.tsv`) measure that duration.
- **(L) fallback, if the wake stops working at runtime:** a separate ruling on one of: a capture-free display-asleep regime; a `display-modes=fixed` package outside the A/B tars; or the no-viewer condition.

## Unchanged from R6 (reused)

- The packages and their receipts: A/rollback `776416db…be80` (SMOKE-28, qdev-host `ea1ad23`) and B `4c1c4dd1…b014` (qdev-host `3188f8e`), with B's 290-second build, 166/0 native and 6/0 model results.
- The four-arm A/B/A/B design, C1–C4, the inventory and watcher digests, and the controller pin (staged from `36e3bb49fa` as above).
- R6's F2–F4 code and receipts, which these two findings do not affect, are reused:
  - the restart budget at submission (`slowpre`/`slowmin`);
  - exit publications inside the plan (`exitpub`/`exitrec`);
  - deadline-aware exit refusals (`exitfacts`);
  - the released-claim recovery (`relfail`, `heldclaim`, `exitretry`);
  - the A1 receipt read-back (`a1onesided`);
  - the boot binding (`bootpass --id --c4`, `logcount --idrec`).

  R6 receipts, on the R6 branch: RG 4/4 + G 9/9 (`RUN-red-green-R6.txt` `0ef60271…`), GREEN 135/0 (`24458bae…`), RED 9 + 11 premises (`3ec6b65a…`). These scenarios also pass in R7's full GREEN run.
- The 8 GB tuple, the GO conditions, the qsm no-viewer check and the A/B tars.

The current obligation is unchanged: RID `restart-20261211T154416Z-1230148`, pre-stop boot `E7909CCD…`.

Open: terminal mapper-completion exposure, D1–D3/M3d, mapper teardown, shared-SPI parity, 1b, suspend/resume, the native-driver gate and rollout.
