# AUDIT REQUEST R5: L126 B″ runtime part 1, the bounded VM 102 stock-0xeeee INTx control (admission refile)

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T16:24:30Z.
- **Refiles:** `AUDIT_REQUEST_20261211T123114Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R4.md` (sha `064de2b1…81d9`). It answers REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T123856Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R4_REWORK.md`, findings 1–6. Per its refile note, R5 brings the smallest wrapper and monitor corrections, renewed pins, a regenerated dry transcript, and focused off-stand cases for the affected gates, each RED on the R4 bytes first.
- **Counter:** this is an admission rework, not a root attempt. The root-fix counter stays at 1/4.
- **Preserved at:**
  - qdev-host lane branch `lane/l126-vm102-control-r5-20261211`, commit `f2ee3870b11c121333880a4262b58aee4ef3c38b`;
  - first parent: qdev-host main `e3d392a14964bc963b3bd4ce590346b20f9a7ea4`;
  - pushed; `git ls-remote` shows the same SHA;
  - directory `evidence/l126-vm102-control-r5-20261211/`.

  This is evidence only, with no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for part 1. It takes effect only when all of the following hold:
  - **Controller (met, unchanged):** AppleVirgl main `36e3bb49fa` `l125-stand.sh` `086b140a…aa04` and `l125-procinv.py` `f0bd9745…6db1`, full-digest constants.
  - **Fresh coordinator GO:** scope C as in R4.
  - **Stand order:** as in R4, plus the coordinator's `$K/params` for the changed VM 102 below.
- **VM 102 changed at the owner's request (coordinator 15:15Z/15:19Z).** These are the new pins:

  | Input | Value | Pinned as |
  |---|---|---|
  | memory | 12288 → 8192 | in `102.conf` `f9d2b457af9655298b7e4c985092de6bfd0248614a45b63ce1a5bee4f3b334f3` = the coordinator's `CONF102_S0` |
  | `tb/102.cfg` | `6eacdfe6915f534b4f204d0ac479059b8c5866c4feba7c4e40d52c35a7ef409d` (unchanged) | constant `RC_TB` |
  | `mem/102.cfg` | `fd9228eacb76187dadbcd8c7e4b84c0d7f38f891b75d8cc23528d30035349a15`, final: the coordinator re-read it at 15:58Z, stable through two qdev-host starts (15:17Z, 15:36Z) | the new param `RCMEM_S0` |
  | `102.json` | `bf1febf1…` (unchanged) | pinned at S0 by content and re-checked before every arm restart (F4) |

  The `tuple-pin --rc-pin PATH=SHA` option fails S0 unless each readconfig is on the command line and hashes to its value. Because the mem value is a parameter, the seq bytes do not change when it is confirmed.
- **VM 102 now runs VM 104's kernel.** The ESP kernelcache is `42270349…`, kernel `40AB8DEA`, the same kernel as VM 104. That makes the stock-0xeeee VM 102 a closer control for the VM 104 INTx hang question than R1–R4 assumed: a kernel difference is no longer a confound between the control and the hang VM.
- **Prior obligation (finding 5 stand context, updated by the coordinator at 15:58Z).**
  - **The pending obligation now** is L117 R5k's W7 handoff: gl-arm64 STAND-STATE line 702 (15:45:50Z, `join-exit-20261211T154415Z-1229677.txt`), in both files. It names `restart-20261211T154416Z-1230148`, the W7 hard stop (ACPI timeout, then `qm stop`) of R5k A1 boot `E7909CCD-3EDA-4B54-8958-D03CE351AC39`.
  - **The coordinator's 15:46:37Z line 705** carries no parser phrase, so it does not mask line 702.
  - **G case on that history:** `pending` on the 12:32:47Z W7 line, a clearing line, the real 15:45:50Z line (receipts `icons-r5k-window-20261211/w7-exit.out` line 53) and a phrase-free coordinator line after it (a synthetic stand-in for line 705, whose text is not in the receipts). Result: pending, RID `…154416Z-1230148`, prior boot `E7909CCD…`.
  - **A1's job:** the witness work for that RID before any workload. Its BOOT PASS line names the RID and that boot. The A1 boot is expected to carry the APFS reload class, which is admitted only because the obligation records a hard stop.
  - **`PRIOR_CLEARED`** cites the coordinator's 12:34:50Z clearing of `restart-20261211T122242Z-1115506`, as asked at the time. Under the current history that RID is no longer in the pending line, so the citation is only a true historical note in A1's receipt and credits nothing. It is a host constant, and the coordinator may have it emptied at S0 time without changing any gate.
- **Viewer finding (coordinator 15:58Z).** The qsm-pve-direct WebRTC console (`qsm-pve-direct-terminal.service`) starts a VM media transport and a Display1 listener only when VM 102 starts. An already-open browser tab then reattaches and sends ui_info, which changes the guest mode. The INTx criteria C1–C4 are not display-mode gates, but the sleep/wake captures are display-dependent.
  - R5 adds no code for this: the transport and listener identity is not specified, and the coordinator asked to keep R5 narrow.
  - It is a GO condition instead: during the window, no qsm-pve-direct browser tab is open for VM 102, and the coordinator checks for the absence of a qsm transport or listener for vmid 102 after each arm boot. A positive is a STOP via the panel latch.
  - If a per-boot in-sequence check is wanted, it needs that identity and becomes an R6 item.
- **Simplified (Pareto, fewer producers):**
  - the live guest probe and its producer are removed from the monitor (C4 = `tboot` + `tfinal`);
  - the probe-only guest payload `tprobe` is removed;
  - the A1 "baseline" disk-class gate is replaced by one reviewed class list.

  The arm count and the exit reserve are unchanged: C3's verdict needs both A arms (the A spread) and both B arms, and the exit's guarded stop is the reserve's largest item. Per AGENTS.md, the window ends early once the named evidence exists.
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout.

## Products

The directory `/srv/project/_l126_vm104hang/vm102-control/` and the lane-branch copies are byte-identical. R4's filed bytes are archived unchanged in `r4/` (seq `29a7a29c`, mon `5eebdf0f`, DRY-R4 `992ed46d`).

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | 1d76e3dc8839628370b90a9f8be49c80c0a6e112e1e52da652c4a77c96dbe83a | The R5 sequence. New entry points `pub` and `rec`: the handoff publication and the restoration record as bounded steps. `MON_SHA` binds the monitor below. |
| `l126-mon.py` | ae9d72a2122fe949caf822d7e2337fd02ade48c1769b95d0d878f120e71383db | The R5 monitor and parsers. The live probe is removed. New: `bootpass`, `tuple-pin --against/--rc-pin`, `disklog --hardstop` with the reviewed list, `logcount --boot-epoch/--prior-cutoff/--err`, and `pending` prior boot identities. |
| `DRY-R5.txt` | 6c6ef5bcc5d6422c1d22926a0ed06aff0e1cfe531652658969a5b9005f186499 | `SEQ_DRY=1` output (= `bash tests/dry-r5.sh`, regenerated twice byte-identical, 311 lines). |
| `tests/dry-r5.sh` | 28c244f41677c2ad5d1a53ad113cf652e44fdcae3d4e643b2fdc6cc4dbc633ee | Its generator (stdout only). |
| `tests/r5-red-green.py` | fa9ef64918efaa5b70ce0efa772c34a2f47c425b6b007f72973c69ad6ada4a92 | Monitor-level cases on production code. Each RG case runs R4's filed bytes (`r4/`), expecting the defect, then R5's bytes on the same input. G cases cover R5-only behaviour on synthetic records and on L117's real disk bodies and W7 line (read-only). |
| `tests/RUN-red-green-R5.txt` | ca0837d8c8f3fb93f3ab8d45890774e6b8cb5f8a2cbb9b00cbee253dbdf7d5a5 | **RG 6/6 RED on R4 and GREEN on R5; G 10/10.** |
| `tests/run-doubles-r5.sh` + `tests/doubles/` (40 files) | b2eae8fe991fe2da079ce3225f33cfb6bab2334204ee8a8f126e93f607d9dbf3; doubles tree 5fec91173abf294fd69cd023ce84652e09abb578c727021bf51985613016b9c8 | R4's off-stand harness with the R4 regression set kept, plus 8 R5 scenarios. The doubles added only opt-in failure hooks: `comm` (fails a join comparison), ssh `<tag>.ignterm`, journalctl `journal.delay`, controller `fail.lock-release-append` (after `lock.state=released`, like line 571) and `restart.failafter`. The guest overlay `guest-r5` holds the tools set with perl and L117's real A1 disk body. |
| `tests/RUN-doubles-R5.txt` | 5d397fc4e03f49822566f71eeb6a070992490476ccc7a79196787783f94a5b2a | GREEN on the R5 bytes, the whole harness: **113 pass / 0 fail**. This is the R4 regression set with R5 adaptations (the live-probe check replaced by the tboot/tfinal check; BOOT PASS, pre-submit and monitor-session checks added; `priorpend` and `tuple` re-targeted) plus the 8 R5 scenarios. |
| `tests/RUN-doubles-R5-RED.txt` | 275376d92b676049e3b97781a71a0878e391f281691e206615ae90bea75114b1 | RED on the R4 bytes (`SEQF/MONF=r4/…`, `GFIX=r4`), the 7 R5 scenario setups: **14 pass / 0 fail = 8 of 8 RED checks** (monkill9, endtrig, cutalive, relfail ×2, drift, joinfail, a1review) **+ 6 premise checks** that hold on R4 too (the arm stops; the first exit). |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum`, run from the evidence directory. The harness scope is unchanged from R4: these runs are not stand, guest, GPU or live-controller evidence, and not timing at the filed durations.

## Finding 1: producers in cancellation custody; a trigger survives normal arm shutdown

- **No live probe.**
  - The monitor no longer starts any guest session; C4 comes from the sequence's two boot-wide queries (F6).
  - Its only child is the journal follower, a plain `Popen` that stays in the monitor's session.
- **Monitor session custody.**
  - The sequence starts the monitor with `setsid`, so the monitor PID is its session leader.
  - `monreap` reaps that whole session by session ID with the same bounded `killsess`, and the session must be empty. It runs on every path: after MON.END, in triage (`monkill`), and after a monitor death including SIGKILL. A survivor is recorded and fails the step.
  - Harness `monkill9`: SIGKILL to the monitor during an active burst; for a probing monitor, also during an in-flight 20 s probe.
    - **RED on R4:** the monitor's probe ssh (`tprobe…`, its own session) survived the arm's STOP. The R4 follower happened to end by SIGPIPE in the double.
    - **GREEN:** no follower and no ssh is left; the green run logs "monitor session N: no member left" on both arms.
- **The guest Finder producer has its own bound.**
  - The burst runs as `perl -e 'alarm shift; exec @ARGV' <BURST_S+15> osascript …`. The alarm survives the exec, so the guest-side producer ends by itself even when the host side was cancelled.
  - The bound (`burst<N>.bound`) is recorded before the call, and `/usr/bin/perl` joined the tool-digest set.
- **Trigger drain on the normal end path.**
  - After MON.END is acknowledged, the session is reaped and `jc end` runs. Then, before `own` stops the watcher, a present `trigger.txt` gets a bounded drain: `min(TC_SNAP, work budget − 6)` s for `TRIGGERED`.
  - The snapshot state is recorded as a bounded step; a partial snapshot is kept and labelled ABSENT.
  - Then STOP → triage. The trigger check after `own` stays as the backstop.
  - Harness `endtrig`: the watcher fires after the monitor ended, while `jc end` runs (4 s), and needs 8 s for its snapshot.
    - **RED on R4:** `TRIGGERED` absent; the watcher was stopped first.
    - **GREEN:** `TRIGGERED` present, and `triage-snapshot.txt` says present.

## Finding 2: teardown and the exit's inline work charged to the real deadline

- **A cap covers its teardown.**
  - `runstep` gives the producer `CAP − KG` s (KG = 6), and `killsess` is bounded at about 5 s: TERM, ≤ 3 s, KILL, ≤ 2 s.
  - The leader is waited for only once it is no longer alive (no second unbounded wait). A cap below KG+2 is refused, not run.
  - Harness `cutalive`: a burst producer that ignores TERM is alive at the cut boundary (the deadline moved so the work budget ends during the burst).
    - **RED on R4:** the STOP latched about 5 s after the budget end.
    - **GREEN:** the STOP latched before the budget end (−3 s in RUN-doubles-R5).
- **Survivors.** A session member that outlives KILL is written to `$K/survivors-*.txt` (pid and cmdline), and the step fails. While a recorded survivor lives, the exit refuses the lock release: recovery custody stays with the held claim.
- **Triage.**
  - `monkill`'s wait is charged to `tcap(TC_MON, TC_OWN+TC_PUB+KG)`.
  - The snapshot inventory is a bounded step.
  - The pending publication is a bounded step (`pub`, cap `TC_PUB`).
  - `facts` runs only with more than 70 s of triage budget.
- **Exit.**
  - The hard-stop publication (both branches) and the restoration record are bounded steps under `XC_PUB`, charged to the exit plan.
  - `xremaining` runs `facts`/`mf-show` only inside the remaining deadline and says so when skipped.
- **Released vs held.**
  - Every STOP and refusal record now prints the observed claim state (`claimstate`): KEPT (live L126 claim), RELEASED (lock.state released) or NOT LIVE.
  - The release attempt is recorded first (`phase/release-<attempt>.txt`).
  - A later `exit` that finds lock.state released, no owner, no claim and no live survivor does only the remaining lane records. It does not stop, roll back or release again.
  - Harness `relfail`: the controller's handoff append fails after `lock.state=released`.
    - **RED on R4:** the STOP says "claim kept", and the retry refuses "the L126 claim is not live".
    - **GREEN:** the STOP says "claim RELEASED (…)"; the retry completes with rc 0, `exit.done`, exactly one `lock-release` call, and a "post-release retry" record in the uvg STAND-STATE.

## Finding 3: C3 eligibility

`final` selects per arm only phases with `valid` **and** `exposure` ok, before the intersection.
- RG `final: a thin burst …`: a burst of 900 raises that is valid but not exposure-ok changes the verdict.
- **R4:** PASS, with burst1 in the pooled sums (R_B 0.1075 ≤ 1.10·R_A).
- **R5:** EXCEEDED over idle1–3 only (R_B 0.13).

## Finding 4: the writable VM 102 tuple revalidated before each arm restart

- Right before each arm's `rstep … restart`, `tuple-pin --against $K/s0-tuple.json` re-resolves and compares with S0:
  - the config text and command line;
  - the readconfig review and the `rc_disks`;
  - every referenced object's identity (only qemu-img `actual-size`/`dirty-flag` excluded);
  - the configured volume resolutions (`conf_disks`);
  - the scope-C writable set;
  - the hook chain.
- New: the hook chain pins the VM json's content (`vmjson_sha256`), and both readconfigs are pinned (`--rc-pin`).
- Any difference fails the step before the controller is called.
- Harness `drift`: VM 102's `102.json`, a hook input, changes after S0.
  - **RED on R4:** the restart was submitted (`ctl restart` in the call log).
  - **GREEN:** rc 4 and no restart call.
- The R4 regression check `tuple` (a changed immutable backing after S0) now stops at the pre-submit step ("refs differs from the S0 pin") with no restart call, instead of at R4's post-boot `tuple-check`. This is the only R4 regression check whose expected location changed. The post-boot `tuple-check` stays in place.

## Finding 5: an ambiguous restart stays pending; only a completed boot review clears it

- **L117 R5f join defects fixed in `rstep`:**
  - the comparison's own status is recorded ("new: N … (comparison rc R)"), and a failed comparison is "JOIN FAILED … no fallback credit" (n = x, hard stop unknown);
  - "call epoch: T0" is recorded;
  - the ACPI wording for a capture without the progress line is "capture setup observed; submission unverified";
  - the terminal is confirmed only from `rc=0`, a non-empty RID and the line `grep -F "$RID stop record ["`, and is recorded as "confirmed by the controller terminal line of $RID […]";
  - the body is copied to `join-body.txt` and compared first; the ONE verdict line is written last;
  - the separate `join.txt` copy is gone.

  Harness `joinfail`: B1's restart hard-stops (ACPI expired, `qm stop`), then the controller fails (rc 4) and the join comparison fails.
  - **RED on R4:** "no new restart dir … nothing submitted"; no PENDING line.
  - **GREEN:** "hard-stop: unknown"; PENDING BOOT CHECK in both handoffs.
- **The boot-check credit is ONE line.**
  - `bootpass` writes `BOOT PASS arm= bootuuid= boot= restart= call= join= join_sha= gstate_sha= disklog_sha= hardstop= prior= prior_boots=`, and only when all of these hold:
    - the join's last line is `join result: complete (strict=1)`;
    - the join has one RID, one call epoch and a RID-bound confirmed terminal;
    - the boot epoch ≥ the call epoch;
    - gstate passed with the Finder session;
    - the disk log passed with no unreviewed class;
    - the hard-stop admission matches the joined restart (A1: the prior obligation read at S0).
  - `bootok` accepts only that line, and only while the join, gstate and disklog files still hash as written. The pending logic clears an arm's join only through `bootok ARM JOIN` naming that very join.
  - RG `bootok`: two `"ok": true` fragments inside failed records.
    - **R4:** credited (rc 0).
    - **R5:** rc 1.
  - G cases: bootpass refuses an INCOMPLETE join, a generic terminal without the RID, a mismatched admission, and a boot older than the call. Its line is verified by the sequence's own `bootok`.
- **A1 discharge.**
  - A1's receipt line in both handoffs carries its BOOT PASS line verbatim: the boot UUID, A1's joined RID, the prior RIDs, the prior boot identities from the W7 line (`bootuuid=` values, which include `5C13A8E5…` and `C91D160A…`), and the `PRIOR_CLEARED` citation.
  - G `pending` on L117's real 12:32:47Z W7 line: pending, both RIDs, boots `5C13A8E5-DBB4-42BE-BF1B-E85BD8570D4F` and `C91D160A-7224-42BB-8A86-7ACF17888833`.
- **Disk log: positive qualification, no unreviewed baseline.**
  - `disklog` qualifies every class (A1 included) against `DISK_REVIEWED`, the classes of L117's real raw bodies and their reviews:
    - virtio storage region probe;
    - keybag err 2;
    - no volume group error 2;
    - the logd sandbox deny;
    - the APFS nx_mount "reloading after unclean unmount" class, admitted only with `--hardstop yes`.
  - The admission comes from the arm's own joined restart (yes/possible), and for A1 from the pending prior obligation. Any other class is "a raw-disk review is needed; no boot-check terminal" (rc 3).
  - RG `A1 disk log`: an A1 compact E record with error −5.
    - **R4:** accepted as the A1 baseline.
    - **R5:** rc 3.
  - G (L117's real bodies, A1 `6082de4c`, B1 `9b7a8d5c`): A1 passes with yes and no; B1 passes with yes and refuses with no.
  - Harness `a1review`:
    - **RED on R4:** the receipt was published and the workload ran.
    - **GREEN:** STOP before burst1, no receipt.
  - Harness `a1reload` (G): A1 after the pending prior hard stop passes the real B1 body (hardstop yes, receipt with BOOT PASS and the clearing citation); B1, whose own restart recorded no hard stop, refuses the same class before workload.
  - Harness `priorpend` (R4 scenario, updated text): A1's receipt carries `hardstop=yes prior=restart-…-4242`, and the exit ends on "no hard-stop obligation is pending".

## Finding 6: the C4 interval

- **`logcount --gnow` now refuses:**
  - a query start after the authenticated boot epoch;
  - a cutoff ≤ that epoch (stale);
  - a cutoff ≤ `--prior-cutoff`;
  - a missing `--err`;
  - any partial-read warning in the captured stderr.
- `tboot` passes `--err $A/g/tboot.err --boot-epoch <the arm's authenticated guest boot epoch>`. `tfinal` passes the same, plus `--prior-cutoff` read from `c4-boot.json`.
- RG cases:
  - stale cutoff: **R4** accepted, **R5** "not after the authenticated boot epoch: stale";
  - final cutoff ≤ the prior: **R4** accepted, **R5** refused;
  - header-only read with a stderr "incomplete (partial)" warning: **R4** accepted (it never read the stderr), **R5** refused.
- G cases: missing `--err` is refused; a complete read is credited. The green run checks `c4-final.cutoff > c4-boot.cutoff` on both arms.
- **Correction of the R4 request's wording.** R4 said `tboot` runs "before the settle". It does not. The dry transcript places `tboot` after the 60 s settle and before the workload. The settle interval is covered by that boot-wide query: its window starts at the guest boot epoch and ends at its own guest clock. There is no live probe in R5.

## Unchanged from R4 (reused)

The packages and their identities (A `776416db…be80`, B `4c1c4dd1…b014`), the four-arm A/B/A/B design and its C1–C4 criteria, the controller and its digests, the readiness and route evidence (INTID 37, `<0x25 1>`), the sleep/wake witnesses, and the R4 receipts for everything outside the six findings. The R4 regression set is re-run GREEN on the R5 bytes in `RUN-doubles-R5.txt`.
