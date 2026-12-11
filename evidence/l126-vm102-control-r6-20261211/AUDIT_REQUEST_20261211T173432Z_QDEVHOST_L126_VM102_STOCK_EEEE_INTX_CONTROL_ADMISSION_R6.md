# AUDIT REQUEST R6: L126 B″ runtime part 1, the bounded VM 102 stock-0xeeee INTx control (admission refile)

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T17:34:32Z.
- **Refiles:** `AUDIT_REQUEST_20261211T162430Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R5.md` (sha `d173ce0e…2a86d`). It answers REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T163246Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R5_REWORK.md` (sha `a61d0e85…966a`), findings 1–4. Per its refile note, R6 changes only the wrapper and the monitor, with refreshed pins, a regenerated dry transcript and focused checks for the four findings.
- **Counters:** this is an admission rework, not a root attempt. The root-fix counter stays at 1/4 and the harness counter at 2.
- **Preserved at:**
  - qdev-host lane branch `lane/l126-vm102-control-r6-20261211`, commit `18d524d4c27fd3df56afdf3c6b533ecc2d5dc038` (tree `c057131e7b92750fa17196b0dd3879e1f66b8919`);
  - first parent: qdev-host main `e3d392a14964bc963b3bd4ce590346b20f9a7ea4` (origin main unchanged since R5);
  - pushed; `git ls-remote` shows the same SHA;
  - directory `evidence/l126-vm102-control-r6-20261211/`.

  This is evidence only, with no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for part 1, effective only when all of these hold:
  - **Controller (met, unchanged):** AppleVirgl main `36e3bb49fa` `l125-stand.sh` `086b140a…aa04`, `l125-procinv.py` `f0bd9745…6db1`, and the pinned watcher `scripts/stand/intx-watch/intx-watch.py` `06d5d2b5…4931` (R6 does not modify or wrap it).
  - **The owner-approved 8 GB tuple (unchanged from R5):** `102.conf` `f9d2b457…34f3` (`CONF102_S0`), `mem/102.cfg` `fd9228ea…9a15` (`RCMEM_S0`), `tb/102.cfg` `6eacdfe6…409d` (`RC_TB`), `102.json` `bf1febf1…`, kernel `40AB8DEA`, ESP kernelcache `42270349…98e1`.
  - **Fresh coordinator GO** as the ruling lists it: the stopped-and-released handoff; scope-C disks; signed-in Finder (possible iCloud re-sign-in); 104 ownership; 103 isolation; the four-arm and restoration gates.
  - **No-viewer GO condition (carried, as ruled; no code in R6).** VM 102 qsm-pve-direct tabs are closed before the window, and after each arm boot the coordinator records the absence of both qsm signals for vmid 102. These are the coordinator's identification (`qsm-pve-direct-terminal.service`, daemon `/usr/lib/qsm-pve-direct/direct_terminal/qsm_direct_terminal.py`, package qsm-pve-direct 0.4.0+20261020-0exp1+arm64.13218e8.1):
    1. a per-VM media transport process for vmid 102;
    2. in the 102-gpu0r session or journal, `listener registered (Unix.Map: yes)` followed by `ui_info WxH … from Display1: queued`, then `set_mode_list`.

    A positive takes the panel STOP path. R5k showed neither signal after the owner's tab was closed at 16:20:45Z (the guest stayed at 2880x1800 @212).
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout.

## Products

The directory `/srv/project/_l126_vm104hang/vm102-control/` and the lane-branch copies are byte-identical. R5's filed bytes are archived unchanged in `r5/` (seq `1d76e3dc`, mon `ae9d72a2`, DRY-R5 `6c6ef5bc`); `r4/` is not repeated (it is on the R5 branch).

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | bbe803457cd9e835c072801aa69d48549c126d0452c3bcdccd0dab52674fa644 | The R6 sequence (172 diff lines against R5). `MON_SHA` binds the monitor below. |
| `l126-mon.py` | 8d4ca41a6c0db38042d0af3104b49278878cc448bd3623f21dbb93132fec37e6 | The R6 monitor (83 diff lines): `pending` boot identities across both files; `bootpass --id --c4`; `logcount --idrec`. |
| `DRY-R6.txt` | 825f962e7aac55076321606787890ab85c088a1e5a6eccf0176e2cd06d10d7f6 | `SEQ_DRY=1` output (= `bash tests/dry-r6.sh`, regenerated twice byte-identical, 316 lines). |
| `tests/dry-r6.sh` | e3d212c24528305bcb2e7b25e0e273af5d3c448b12b33262af1cb34099f7badf | Its generator (stdout only). |
| `tests/r6-red-green.py` | cfcb374834fe024ef603f543328d5b733e50870aca02a6a08936cebfdf786fef | Monitor-level cases on production code: each RG case runs R5's filed monitor (`r5/`), expecting the defect, then R6's on the same input. Inputs are synthetic records and L117 R5k's real W7 line (`w7-exit.out` line 53, read-only). |
| `tests/RUN-red-green-R6.txt` | 0ef602713d97b39b39ac21986adfd9b04bcd6b7b265c945c96c0328cb8363c85 | **RG 4/4 RED on R5 and GREEN on R6; G 9/9.** |
| `tests/run-doubles-r6.sh` + `tests/doubles/` (42 files) | 692912fba9a51d0297a997251fed870f6ce362de30016d40edba2311118de21e; doubles tree c77ec97c8fbeefd7fa7f49c7065d99cd0da91f26e40ef172624cb2fa28035e1b | R5's off-stand harness: the R4/R5 regression set is kept, adapted only where R6 changed a contract, plus 7 R6 scenarios (9 setups: owntrig, owntrigx, slowpre, slowmin, exitpub, exitrec, exitfacts, a1onesided, pendunread). |
| `tests/RUN-doubles-R6.txt` | 24458bae31fb34089aa93cbea99e4e52e6fc0b1875acdab0b33c4766b640e8c2 | GREEN on the R6 bytes, the whole harness: **135 pass / 0 fail**. That is the R4/R5 regression set with R6 adaptations (stop order watcher-first; new checks: DISARMED on both arms, `id_sha` and the C4 boot binding on both arms) plus the 9 R6 setups. |
| `tests/RUN-doubles-R6-RED.txt` | 3ec6b65ac7c0bccde866f440da80d4641ddf5fd7209ea40bcc61c5936a75d9a7 | RED on the R5 bytes (`SEQF/MONF=r5/…`, `GFIX=r5`, `EXPECT=red`), the 9 R6 setups: **20 pass / 0 fail = 9 of 9 RED checks** (owntrig, owntrigx, slowpre, slowmin, exitpub, exitrec, exitfacts, a1onesided, pendunread) **+ 11 premise checks** that hold on R5 too (the trigger came inside cleanup, the stop or refusal happened, the claim state). |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum`, run from the evidence directory.

**Doubles changed for R6.** Two are fidelity changes; the rest are opt-in hooks.
- Fidelity:
  - `watch-double.py` installs `intx-watch.py:568-569`'s handlers (`SIGTERM` → `sys.exit(143)` at once, inside a snapshot too).
  - `systemctl stop` sends SIGCONT right after SIGTERM, as systemd does (systemd.kill(5)). Without it a SIGSTOPped watcher would never see the TERM in the double.
- Hooks:
  - The watcher double writes a harness marker `watch.fired` after `trigger.txt`. It is not part of the watcher's output and the sequence never reads it.
  - `systemctl show` of an owned watcher with `owntrig.arm` present fires the watcher and returns once `trigger.txt` exists.
  - `qm`: `delay1.qm.<verb>` (one-shot sleep) and `hook.qm`.
  - The controller double: `hook.ctl`.
- `guest-r6/tboot` and `tfinal` carry the new payload shape `GNOW= BOOT= BOOTUUID=`.

The harness scope is unchanged from R4/R5: these runs are not stand, guest, GPU or live-controller evidence, and not timing at the filed durations.

**Re-run scope.** The ruling asks to re-run only the affected doubles. In practice every arm and exit path is affected:
- F1 changes the ownership cleanup that every arm end and every triage runs.
- F2 changes arm submission, triage order and every exit publication.
- F4 changes the C4 payload and the boot terminal of every arm.

So the whole harness was re-run GREEN on the R6 bytes. RED was run for the R6 scenarios only. The R4/R5 RED receipts stay on the R5 branch.

## Finding 1: the watcher is quiesced before it is stopped

The pinned watcher cannot be changed or disarmed: it writes `trigger.txt` first and `TRIGGERED` last (`:329`), and its SIGTERM handler exits at once (`:568`). So R6 never signals it to stop while it may fire.

- **`wquiesce`, inside `ownstop`.** Ownership cleanup now handles the watcher record first; the serial unit comes after it.
  1. SIGSTOP goes to the recorded invocation's MainPID, and every thread is confirmed in state T (`/proc/PID/task/*/stat`, ≤ 3 s).
  2. The fired state is then read from what the watcher wrote: a `TRIGGER` line in `watch.log`, `trigger.txt` or `TRIGGERED`.
  3. **Not fired:** DISARMED. The watcher is stopped as it is; systemd's SIGCONT after SIGTERM lets the handler exit.
  4. **Fired:** SIGCONT, then a drain of `L126_WDRAIN` s for `TRIGGERED` or the watcher's own exit.
  5. Otherwise the result is "drain bound reached, TRIGGERED ABSENT: partial snapshot kept (file list)" or "ended without TRIGGERED". The unit is then stopped; the partial files stay.
  6. **Unconfirmed stop** (a thread not in T): it is labelled and goes down the fired path, recorded as "NOT confirmed disarmed" if nothing fired.
  7. A watcher that ended by itself after its snapshot has an unloaded transient unit (no invocation). That is recorded as "ended by itself", not as a foreign invocation.
- **The record.** Each result is one line in `$A/watch-stop.txt`, also in `seq.log`. The triage snapshot inventory cites that line.
- **The drain is charged.**
  - At the arm end, `WD = min(TC_SNAP, avail − TC_OWN − KG)`, and the own step's cap is `TC_OWN + WD`.
  - In triage, `c = tcap(TC_SNAP, TC_OWN + TC_PUB)` and cap `TC_OWN + c`.
  - R5's separate pre-own drain is folded into this. The trigger check after `own` stays.
- **Limit (by design).** An event that the watcher holds in memory with no TRIGGER line yet at the SIGSTOP instant is counted as disarmed. After the stop, a pending SIGTERM runs at the interpreter's next check, so at most a few bytecodes run before the exit.
- **Harness `owntrig`.** The watcher fires at the systemd query of its unit inside `own` (after MON.END, the monitor's exit and `jc end`: past the last pre-stop check), with a 4 s snapshot.
  - **RED on R5:** `TRIGGERED` absent (SIGTERM mid-snapshot).
  - **GREEN:** `TRIGGERED` present; `watch-stop.txt` says "FIRED: resumed; TRIGGERED present after 4 s"; the arm stops on the trigger check (rc 4).
- **Harness `owntrigx`.** The same trigger with a 40 s snapshot, beyond the drain bound.
  - **RED on R5:** no `watch-stop.txt`, no cleanup result.
  - **GREEN:** "drain bound N s reached, TRIGGERED ABSENT: partial snapshot kept (… trigger.txt …)", and `triage-snapshot.txt` says ABSENT and cites the cleanup line.
- **GREEN regression.** Both arms of the green run record "DISARMED: every thread of pid N stopped". The stop order is now watcher, then serial (`green` and `ownstop` checks re-targeted).

## Finding 2: budgets

- **The restart budget is computed at submission.**
  - `RS = min(900, avail − 60)` is computed after the pre-submit `tuple-pin` step.
  - The restart is refused before the call ("the restart needs N s inside the budget at submission; M s remain after the pre-submit check") when `RS < RESTART_MIN_S`.
  - `RSC = RS + 60`: KG and the join allowance. The producer therefore gets ≥ `RS + 54` s.
  - Harness `slowpre`: the pre-submit check takes 62 s (`qm config` and `showcmd` 31 s each) and passes.
    - **RED on R5:** `RESTART_S=539` was submitted against a producer budget of 530 − 6 s.
    - **GREEN:** `RESTART_S=476` against cap 530 (producer 524 s).
  - Harness `slowmin`: the deadline drops during the check, so about 48 s remain at submission.
    - **RED on R5:** the restart was called.
    - **GREEN:** refused before the call (no `restart` in the controller call log).
- **Exit publications inside the plan.**
  - Both exit `pubstep` branches (the guarded stop's and the no-restart branch) and the `rstep` exit publication run after `xat pub` with `RAVAIL=avail`, so the caps of the later exit steps stay reserved.
  - `recstep` uses `avail` after `xat restored`.
  - Harness `exitpub`: the deadline drops to 100 s at `state 104`, below the 150 s of exit-step caps after `pub`.
    - **RED on R5:** the exit handoff line was written.
    - **GREEN:** refused at `pub` (rc 125, not started); no line; claim kept.
  - Harness `exitrec`: the deadline drops to 30 s inside the check step, below the release/ust/mark caps.
    - **RED on R5:** the restoration line was written.
    - **GREEN:** STOP at the record, no restoration line, claim kept.
- **Triage order.** The order is now `monkill` → ownership cleanup (with the watcher drain) → the pending record → the optional snapshot inventory → `jc` → controller items. The inventory runs only with more than KG+2 s of `tcap(10, 0)`, else it is skipped with a pointer to `watch-stop.txt`.
- **Exit refusals.**
  - "deadline written but no live claim" and "a bound object changed" call only `xremaining`, which runs `facts`/`mf-show` inside the remaining deadline and says so when skipped. They no longer call `facts` directly.
  - Harness `exitfacts`: the controller copy's hash differs and the deadline has passed.
    - **RED on R5:** a `FACTS` block in `seq.log`.
    - **GREEN:** no `FACTS`; one `exit-remaining` record with "facts: skipped".
- **Retained.** `cutalive`, `monkill9`, `relfail` (×2), `heldclaim` and `exitretry` pass GREEN unchanged: the credited TERM/KILL and released-claim recovery behavior.

## Finding 3: the hard-stop obligation is carried until both handoffs hold the qualifying receipt

- **Discharge (`a1disch`).** The inherited obligation is discharged only when all of these hold:
  - `bootok A1` holds;
  - the write-once `a1-receipt.txt` is one line containing A1's BOOT PASS line;
  - that exact line is read back (`grep -x -F`) from both handoffs.

  A local `boot-pass.txt` alone discharges nothing. A1's receipt step appends and reads back in both files; then `a1disch` must hold, else STOP before workload. The guarded exit stays available.
- **Carried identity.**
  - Until discharge, every publication carries the prior RIDs and their pre-stop boots as `bootuuid=<UUID>` (the form `pending` reads).
  - Every L126 restart join records `pre-stop boot: bootuuid=<UUID>`, or "unknown", from the attached pre-read. Each join entry of a publication prints it.
  - `pending` also reads the JSON-field form (`"bootuuid": "X"`): a G case.
- **Fail closed.** If `prior-pending.json` is unreadable or not ok after a claim, the publication carries "prior obligation UNKNOWN … every obligation of the earlier handoffs stays pending" as a PENDING BOOT CHECK with no RID. The next S0's `pending` refuses it: "a PENDING BOOT CHECK without a restart ID".
  - Harness `pendunread` (truncated JSON after the claim):
    - **RED on R5:** "no hard-stop obligation is pending".
    - **GREEN:** the UNKNOWN obligation is in both handoffs, and the next read fails closed.
- **Harness `a1onesided`.** Both handoffs are seeded with L117 R5k's real line (`w7-exit.out` line 53: RID `restart-20261211T154416Z-1230148`, pre-stop boot `E7909CCD-3EDA-4B54-8958-D03CE351AC39`). S0 reads it from both. During A1 the uvg handoff path is a directory, so A1 passes its boot check but its receipt reaches only the lane handoff; A1 stops before workload. The guarded exit then completes (rc 0, released), and `pending` runs on both final files.
  - **RED on R5:** "none pending": the obligation was dropped on the local `bootok A1`.
  - **GREEN:** pending, RID `…154416Z-1230148` and boot `E7909CCD…` retained in both.

## Finding 4: one boot across the inherited obligation and its recovery evidence

- **`pending`** compares the decision, the RIDs and the prior boot set across both files; any difference fails closed.
  - RG: the real R5k line paired with a copy naming another boot for the same RID.
    - **R5:** pending, boots taken from the first file.
    - **R6:** rc 3, "the two stand handoffs disagree".
  - G: both files with the real line agree on RID `…154416Z-1230148` and boot `E7909CCD…`.
- **`bootpass`** now takes `--id` (the arm's `guest-id.json`: boot epoch and session UUID read over the pinned key) and `--c4` (`c4-boot.json`), and refuses unless all of these hold:
  - the console record names the same boot UUID and epoch;
  - the disk-log window is exactly [that epoch, the console record's guest clock];
  - the boot-wide C4 record is ok, read in the same boot (epoch and UUID) from that epoch;
  - for A1, the boot is not one of the inherited pre-stop boots.

  The line adds `id_sha=`, and `bootok` re-hashes `guest-id.json`.
  - RG, repeated prior UUID (A1 boot = `E7909CCD…`): **R5** BOOT PASS; **R6** rc 3, "repeats an inherited pre-stop boot".
  - RG, mismatched disk interval (the window starts 1000 s before the authenticated epoch): **R5** BOOT PASS; **R6** rc 3.
  - G cases: a window that ends before the console clock; a console record of another boot; a C4 record of another boot (each refused); and the positive line verified by the R6 sequence's own `bootok`.
- **C4 is bound to the arm identity.** `tboot`/`tfinal` print `GNOW= BOOT= BOOTUUID=` from one guest query (`kern.boottime`, `kern.bootsessionuuid`). `logcount --gnow` requires `--idrec` and refuses a read whose boot differs from `guest-id.json` or `--boot-epoch`. Both C4 records therefore carry the same epoch and UUID.
  - RG: **R5** credits a read that carries no boot identity; **R6** refuses one that ran in another boot.
  - G: the R5 F6 refusals hold in the R6 format (stale cutoff, cutoff not after the prior, partial read, no `--err`).
  - GREEN harness: on both arms, `c4-boot` and `c4-final` carry `guest-id`'s epoch and UUID.
- **Preserved.** The disk class list (`DISK_REVIEWED`, fail-closed) is unchanged, as are the cutoff and partial-read checks.

## L117 R5l iso-hold (Pareto note; read only, nothing imported)

`/srv/project/_l117_products/icons-ab/l117-icons-arm.sh` `iso-hold` (line 509) holds A1 before workload for up to 900 s. It waits for a coordinator-written receipt `RECOVERY QUALIFYING arm= bootuuid=<this boot> join=<JOIN>`. R6 does not adopt it, for three reasons:
- it puts a coordinator action and up to 900 s on the critical path of every window with an inherited obligation;
- it does not answer finding 4: the cross-file boot comparison, the repeated-UUID check, and the disk-window and C4 binding;
- finding 3 asks for read-back of A1's exact receipt in both handoffs, which the sequence can do itself.

No harness or product code from L117 is used. One observation, not used: R5l pins `display-modes=fixed` through a qdev-host plugin argument (qdev-host `ea1ad23`). That would need a package outside the pinned A/B tars, so the viewer stays a GO condition as ruled.

## Unchanged from R5 (reused)

The following are unchanged and carried forward:
- the packages and their receipts: A/rollback `776416db…be80` and B `4c1c4dd1…b014`, with B's 290-second build, 166/0 native and 6/0 model results;
- the four-arm A/B/A/B design and C1–C4, and the controller and watcher digests;
- R5's scoped fixes: session reaping, the guest burst bound, C3 eligibility, pre-submit tuple identity, failed-join attribution, and C4 stale/partial interval handling;
- the R5 receipts for everything outside the four findings: RG 6/6, G 10/10, GREEN 113/0, RED 8 + 6 premises, on the R5 branch.

The current obligation is unchanged: RID `restart-20261211T154416Z-1230148`, pre-stop boot `E7909CCD…`. The 12:34:50Z clearing applies only to the older RID. SMOKE-20 stays the historical comparator; the v84 and arm64 SMOKE-17 tuples stay at their scopes; C2b stays model-scoped. Open: terminal mapper-completion exposure, D1–D3/M3d, mapper teardown, shared-SPI parity, 1b, suspend/resume, the native-driver gate and rollout.
