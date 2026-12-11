# AUDIT REQUEST R4: L126 B″ runtime part 1, the bounded VM 102 stock-0xeeee INTx control (admission refile)

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T12:31:14Z.
- **Refiles:** `AUDIT_REQUEST_20261211T105100Z_…_ADMISSION_R3.md` (sha `6a26064e…4c4d`). It answers every finding of REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T110108Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R3_REWORK.md`, findings 1–6, and its refile note: the focused affected off-stand cases RED-first, a failed and a missing burst terminal in the cancellation receipt, and a regenerated dry transcript.
- **Preserved at:** qdev-host lane branch `lane/l126-vm102-control-r4-20261211`, commit `ce178a54b0231c524dfb684fc6cb882159e4e8b9` (first parent qdev-host main `e3d392a14964bc963b3bd4ce590346b20f9a7ea4`; pushed, `git ls-remote` shows the same SHA), directory `evidence/l126-vm102-control-r4-20261211/`. Evidence only: no production source change. A copy of this request follows in a separate commit on the same branch.
- **Asked:** ALLOW_RUNTIME for part 1, effective only when all of these hold:
  - **Controller (met, unchanged):** AppleVirgl main `36e3bb49fa` `evidence/runs/l125-hdmi-display1-stand/l125-stand.sh` `086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04` and its `l125-procinv.py` `f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1`, full-digest constants, re-verified before every step and controller call. No other controller, no fallback.
  - **Fresh coordinator GO** in the actual guest state for scope C as the ruling applies it: the identified persistent VM 102 disks (efidisk0 and virtio0 zvols, the ESP and aux raw files) and the signed-in auto-login Finder state, including a possible iCloud re-sign-in; the guarded VM 102 hard-stop fallback at the four arm restarts and the final `restart stopped`.
  - **Stand order:** after the L117 icons window has handed over VM 102 stopped and released the stand; then a fresh S0. If L117 leaves its final hard-stop check pending, L126 A1 discharges it before any workload (finding 5).
- **Not asked:** 1b; VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 gate; rollout.
- **Reused unchanged (the ruling's credit):** the A/rollback tar `776416db…be80` and B tar `4c1c4dd1…b014` at their main-build identities and component scopes (B: 290 s build, 166/0 native, 6/0 model), SMOKE-20 as the historical comparator, the v84 and arm64 SMOKE-17 E2E receipts at their origin; the R3 RED/GREEN receipt (36 cases, mixed scope) and the 53/0 doubles receipt through A1/B1 and exit for the R3 cases this refile does not affect.

## Products

Directory: `/srv/project/_l126_vm104hang/vm102-control/` (the copies on the lane branch are byte-identical). R3's filed files are archived unchanged in `r3/`.

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | 29a7a29ca1fe704bced301f42a7caeb415bcc0218d3f379b9fd4c0ae1b50719c | The R4 sequence: `s0 \| s1 \| cutover \| arm A1\|B1\|A2\|B2 \| exit \| final`, plus `ctl`, `gx`, and two R4 step entry points `own` (ownership cleanup) and `jc` (the bound PID's journal). `MON_SHA` binds the monitor below. |
| `l126-mon.py` | 5eebdf0f12c12aea932188ed42908d43044ec00df45a7504ae734aaa2aaa2562 | The R4 monitor and parsers. New modes: `pending`, `gstate`, `disklog`; `logcount --gnow`; `ready --intid`; `tuple-pin`/`tuple-check` with the disk, readconfig, scope-C and hook-chain records. |
| `DRY-R4.txt` | 992ed46dd87b4a8f091f8905843cade49716527035c089062ec94fd8f783f4d1 | `SEQ_DRY=1` output (= `bash tests/dry-r4.sh`, regenerated twice byte-identical): s0, s1, cutover, A1, B1, exit and final in full; A2/B2 as diffs against A1/B1. |
| `tests/dry-r4.sh` | e7655be0ad98647a576af06d0d15e597af771ae34d223d0c85cd9b569b93f42b | Its generator (stdout only). |
| `tests/r4-red-green.py` | 4b91e1df989f9cd40db86a86bec42f9e8b03645a5fe021c685c26d57cf4e31b0 | Executable cases on production code: each RG case runs R3's filed bytes (`r3/`) to show the defect and R4's bytes on the same input; G cases exercise R4-only modes (their R3 RED is the named harness scenario). |
| `tests/RUN-red-green-R4.txt` | bd43c714c75c9babf3759f574c0536041c28ac28f5fcabb48316626d2b04d5c0 | Its receipt: **RG 10/10 RED on R3 and GREEN on R4; G 21/21.** |
| `tests/run-doubles-r4.sh` + `tests/doubles/` (37 files) | 4d0b39f8a46c472d0518aeb6dcf990e47b361770c3a0885ace2daaab223a55b8; doubles tree 757262761cc5482db3ea7a310ec8df83dc303a6e1b7ff032ddcbaa5381c3c561 | The off-stand end-to-end harness: the real sequence and monitor against doubles (scope below). `EXPECT=red` with `SEQF/MONF=r3/…` runs a scenario on R3's bytes and passes a RED check only when R3 fails it. |
| `tests/RUN-doubles-R4.txt` | da9179f6ebbcda6555093db9babe2b69db10dc33aa06555da277e0d2e8aa33fb | GREEN on the R4 bytes (`seq 29a7a29c mon 5eebdf0f`), the whole harness: **94 pass / 0 fail**. That is the R3 regression scenarios (green, foreign, ownstop, reinv, trigger/jeof/panic/omit, the five sleep/wake refusals, partial, budget, hostkey, tuple, nodisk, wrongvol), the 7 R4 checks added to `green`, the same 16 finding checks GREEN, and the R4 premise and coverage checks. |
| `tests/RUN-doubles-R4-RED.txt` | 403e36e5bde5414c41c0bdd0c89ebc84ee1b25ef5952ff9f8501185f011e3705 | RED on the R3 bytes (`seq f618e43b mon 25e28da1`), same harness, the 17 R4 scenario setups: **34 pass / 0 fail**. That is **16 of 16 RED checks** where R3 fails the finding's check, plus 18 premise and coverage checks that hold on R3 too: the arm stops, burstfail/burstnoterm, the first exits. The `usage:` block in it is R3's monitor, which has no `pending` mode (priorpend's second check). |

The doubles tree hash is `find tests/doubles -type f | LC_ALL=C sort | xargs sha256sum | sha256sum` from the evidence directory.

**What the harness is and is not (R4 additions to R3's scope).**
- **Real:** `l126-seq.sh` and `l126-mon.py` as filed, with only the `host constants` block substituted (temp paths, the doubles' digests, phases of seconds, small XC_/TC_ caps, `RT_MAX_MS` 3000 in `rtslow`); bash, coreutils (`timeout --foreground`), setsid, socat, flock, ssh-keygen, qemu-img, python3.
- **Fixtures:** VM 102's real command-line shape from the L117 scope-C capture (`/srv/project/_l117_receipts/SCOPEC-CAPTURE-R5E-20261211T1055Z.txt`): `-blockdev` pflash and the throttle→raw→host_device zvol chains of efidisk0/virtio0, the `-drive if=none` ESP/aux raw files, both `-readconfig` files, the hookscript volume; the L125 host snapshot on AppleVirgl main `36e3bb49fa` (unchanged from R3).
- **Doubles added or changed:** `pvesm path`; systemctl's loaded-unit snapshot (`NeedDaemonReload`, `DropInPaths`, updated only by `daemon-reload`); the controller double's `restart` now creates `restarts/<RID>` with `086b140a`'s stop record, `qm-shutdown.txt`/`qm-stop.txt` and log lines, its `daemon-reload` checks `NeedDaemonReload=no`, and `lock-take` can fail its STAND-STATE append after the claim (`die 4`); the ssh double records its pid per call; guest payloads `gstate`, `disklog`, `tboot`/`tfinal` with `GNOW=`, the F5 route `<2500000001000000>`, 21 tool digests.
- **Not evidence of:** the stand, the guest, the GPU, the real controller against a live host, or timing at the filed durations.

## Finding 1: STOP terminates the owned work and preserves the trigger snapshot

- **Cancellation on either latch.** `runstep` (the one step runner) cancels a kind-`c` step when `MON.STOP` is non-empty **or** the bound monitor is no longer the exact pid and start time recorded at launch (`malive`), polled every 0.25 s. Harness `mondeath` (SIGKILL to the monitor mid-burst, no STOP file): **RED on R3** (the burst ran on, 29 s from the kill to the arm's end), **GREEN** (0 s; STOP names the monitor).
- **Cancellation custody.** Every step is its own session (`setsid`). A cut step is reaped by session id: TERM to every member, 5 s, KILL, then a re-scan that must be empty (`killsess`; a survivor is logged and named in the STOP). `gssh` runs `timeout --foreground -k 5 ssh …`, so ssh stays in the step's session, and GNU `timeout`'s own process group no longer hides it. A step also ends only when its whole session has ended, so a separately grouped producer is waited for under the same cap and cancellation (also finding 3). The monitor's guest probe runs in its own session and is reaped the same way on STOP and at MON.END. Harness `nestedssh` (STOP during the burst; the ssh double's pid log): **RED on R3** (`burst1` ssh alive after the step was killed), **GREEN** (none alive). RG F1 "a cancelled live probe leaves no ssh client": RED/GREEN.
- **Journal collection under the step runner.** Boot and end `jcollect` are steps (`jc ARMDIR TAG`, cap 70 s, cancellable). Triage's journal collection runs in a session under the triage budget and yields first (below).
- **The workload terminal.** `gx burst` must exit 0 **and** print `BURST_DONE n=<N>`. Harness `burstfail` (failed terminal, rc ≠ 0) and `burstnoterm` (rc 0, no `BURST_DONE`): STOP rc 4 and no wake evidence, the monitor and both owned units ended. These are coverage in both directions, as the ruling asked; they are not counted as RED.
- **A fired watcher keeps its snapshot.** Triage order: latch → the monitor ends (TC_MON 20 s; then TERM to its exact pid) → **snapshot window**: if the arm's watcher wrote `trigger.txt` and has not published `TRIGGERED`, wait up to `TC_SNAP` (60 s, cut to what the must-run items after it leave). Then record `triage-snapshot.txt`, whose `TRIGGERED: present|ABSENT: partial snapshot kept` line lists size and sha256 of every file. Only after that are the recorded invocations stopped. Harness `earlytrig` (the double watcher writes `trigger.txt` during the burst, then takes 8 s for its snapshot and `TRIGGERED`): **RED on R3** (the watcher was stopped before `TRIGGERED` and the marker), **GREEN**.
- **MON.END after the final checks.** On `MON.END` the monitor joins its in-flight probe (≤ `END_PROBE_WAIT_S`), takes one more poll (host stats and serial), evaluates the closed phases (`live_check`), closes the journal record and writes `end` into `mon-arm.json`, and only then exits 0. A phase still open is a STOP. The sequence waits for that exit (≤ 90 s, budget-checked) before `jc end`. Harness `green` checks the end record.

## Finding 2: a confirmed C2a violation stops progression; C3 binds to completed arms

- **Live latch at phase close.** `live_check` also evaluates every closed phase at its bracketing poll: the first stats sample after the end mark. A violation writes `MON.STOP` ("C2a absolute (closed phase, at its bracketing poll)…") and the arm stops before the next restart. RG F2 "a C2a violation first visible when its phase closes is latched live": RED/GREEN.
- **Offline backstop.** `score` returns rc 4 on an absolute or relative violation, which makes the step fail and the arm STOP (RG F2: RED rc 0 on R3, GREEN rc 4). `score` runs last: after `jc end`, ownership cleanup, the trigger check and `state 104` (DRY-R4 arm tail).
- **C3 over completed arms.** `final` counts only arms with `arm-X.done`, a score file, no `L126.STOP`, no `PANEL.STOP` and no monitor latch. Any latch makes C3 INCONCLUSIVE. RG F2 final ×3 (a latch; B2 without `arm-B2.done`; B2 stopped after its score file exists): RED (R3 prints PASS)/GREEN; G "four completed, unstopped arms" still scores PASS.
- **Explicit exposure.** Thin burst exposure (ΔN < 1000), unscored phases and unscored relative comparisons are listed under `acceptance.outside_part1_acceptance`, and `part1_credit` is then `partial`; those items never enter C3, which uses only the valid phases common to the completed arms. A violation or a STOP gives `none`. The common-phase calculation and the package-scope cost limits are unchanged.

## Finding 3: the reserved exit and partial-claim recovery are real

- **One deadline.** `s1` writes the deadline (write-once) **before** `lock-take`. Work steps are capped at deadline − `EXIT_RESERVE_S` (2040) − `TRIAGE_RESERVE_S` (540). Triage items are capped at deadline − `EXIT_RESERVE_S`. The must-run items (monitor end, ownership cleanup, the pending-boot publication) keep their caps; the evidence items (snapshot window, journal, read-only controller facts) get what remains after the must-run items still to come and are skipped and recorded when nothing is left (`tcap`). Every triage item runs in its own session (`RAVAIL=tavail runstep`), so a cut item is reaped with its producers.
- **Measured exit reserve.** `XPLAN` lists every exit step with its cap: own 100, stop-show 20, state 150, pre-read 60, restart `EXIT_RESTART_S`+60, publication 10, terminal 30, inventory 120, mf-show 30, three rollbacks of 120 each, reload 60, unit check 20, pin 30, state 150, final check 20, restoration 10, release 60, record 10, mark 10. Total `XSUM` 2010 ≤ 2040; `TSUM` 540 ≤ 540. A shortfall refuses every phase (`CONFIG`). Before each exit step, `xat` keeps the caps of all later steps (`XREM`). The guarded stop gets `min(700, left − XREM − 60)` and needs at least 480. Harness `reserveedge` (the work budget ends 18 s into the arm, so a step is cut there; triage's `state 104` and `inventory` each take 30 s): **RED on R3** (triage ended 14 s past deadline − exit reserve), **GREEN**.
- **Separately bounded producers.** `runstep` returns only when the step's session is empty (finding 1), so a controller child in its own `timeout` group is accounted for before the next step.
- **Partial claim.** If `lock-take` wrote and read back the claim and then failed its STAND-STATE append, `exit` finds the deadline and a positively identified live claim (`lock.claim` = `lock.owner` "L126 <claim>", `lock.state` held). It records `claim-partial-<attempt>.txt` and runs the clear-controller exit. A deadline with no live claim is refused, with facts. Harness `heldclaim`: **RED on R3** (exit refused the live claim), **GREEN** (recovered and released, rc 0).
- **Reload verified on every attempt.** Whenever the controller's manifest has *any* `units` entry, whether open or already rolled back, the exit runs `daemon-reload` and verifies the loaded unit. `systemctl show` must give `NeedDaemonReload=no`, the 62 drop-in among `DropInPaths` and the 63 drop-in absent. Harness `reloadfail` (reload fails after the units rollback, then a retry): **RED on R3** (released with the stale loaded unit), **GREEN**. Harness `exitretry` (after an arm: guarded stop done, reload fails, retry): **RED on R3**. R3's retry issued a second `restart stopped` and released with the 63 drop-in still loaded. **GREEN**: one guarded stop, reloaded, verified, released. The retry reuses the confirmed join of the first guarded stop when VM 102 is checked stopped. It does not issue a second `restart stopped`, which would need the seat hold that the first attempt rolled back. It reloads, verifies and releases.
- **Latched or drifted.** `PANEL.STOP`, a bound-object change, a 104 drift or any STOP inside `exit` keeps the claim. It writes `exit-remaining-<UTC>-<pid>.txt` with the reason, the current step, the remaining exit steps with caps, both latches, the facts and a read-only `mf-show`.

## Finding 4: the admitted disk, stock-driver and route identities are proven before credit

- **Disks by full path.** S0 resolves every configured VM 102 disk with `pvesm path` (efidisk0, virtio0 → `/dev/zvol/rpool/data/vm-102-disk-N`). It binds each to the running command line's `host_device`/`file` path, including the `-blockdev` throttle→raw→host_device chain, by path and rdev/inode. Harness `altvol` (a same-basename volume of another storage): **RED on R3** (accepted), **GREEN** (refused). Harness `realshape`: R3 cannot S0 on VM 102's real `-blockdev` shape (**RED**: its basename check finds no configured disk); R4 binds it (**GREEN**). This is a real-shape defect that R3's synthetic `-drive` fixture hid.
- **Readconfig stanzas.** Each `-readconfig` file is parsed by stanza (`rc_review`). `device` stanzas without `drive`/`romfile` and memory-backend `object`s without `mem-path` are recorded as storage-free. A `drive` stanza is returned as a disk for the scope-C binding below. Any other stanza fails the pin, and the content hash stays pinned. Harness `rcdrive` (a `[drive]` with a file outside VM 102's image dir appended to the tb cfg): **RED on R3** (accepted), **GREEN** ("outside scope C").
- **Scope C and the hook chain.** Every writable input of the command line must be a configured VM 102 disk bound by key and full path, or a drive named in VM 102's `args:` or a readconfig drive stanza under `/var/lib/vz/images/102` (`scope_c`). Anything else fails S0. The hook chain is the `hookscript:` volume (`local:snippets/qdev-host-hook.pl`), resolved by `pvesm path` to the reviewed digest `91c19acd…`, then `/usr/sbin/qdevctl` at `3d9f27c7…`, then `/etc/qdev-host/vms/102.json`, which must carry `previous_hookscript: null`. These are pinned at S0 and re-checked at every arm (`tuple-check --vmjson`). Harness `hookchain`: **RED on R3**, **GREEN**.
- **Stock driver.** `drv` requires `kmutil` loaded records with both the bundle and its UUID for every stock bundle. RG F4 "a loaded-bundle line without its UUID": RED (R3 rc 0, null UUID), GREEN.
- **Route.** `irqs` requires both nubs `shared` true behind one controller with the F5 specifier cells `[0x25, 1]`. RG F4 irqs ×2 (edge route; not shared): RED/GREEN; G "both nubs share <0x25 1>": PASS.
- **Host INTID.** `ready --intid 37` requires the watcher's start record for INTID 37. RG F4 "INTID 38": RED/GREEN.
- **Kept:** the on-disk stock boot and the exact live QEMU (argv token-for-token and `/usr/bin/kvm` content) checks.

## Finding 5: scope-C boot recovery and C4 through the credited interval

- **Prior pending check.** S0 reads both STAND-STATE files (`pending`). They must agree; if not, S0 refuses. Harness `pendagree`: **RED on R3**, **GREEN**. G pending ×4.
- **A1 discharges it.** A1 does this before any workload. It collects the positive console witness (console user `dima`, logged in, Finder running; `gstate boot`) and the guest clock within 60 s of the host, newer than the restart. It also collects a boot-scoped disk log with no fault record and no I/O error (`disklog`; the class set is A1's baseline). Then it writes "L126 A1 boot-check receipt for the prior VM 102 hard stop(s) <RIDs>: passed before any workload …" into both files and verifies it. Harness `priorpend`: **RED on R3**, **GREEN**. The receipt is in both handoffs, and the disk-log read precedes `burst1` in the call log. G gstate ×7, disklog ×6.
- **L126's own restarts.** Each restart is `rstep`, ported from L117 R5e `l117-icons-seq.sh` `rstep`/`pubpend`/`restored` and `l117-icons-arm.sh` `iso-gstate`, sha `4a708d85…` and `ce64f853…`. `rstep` takes before/after scans of `restarts/` and joins the sole new restart dir in `join-<phase>-<UTC>-<pid>.txt`. It copies the restart-specific `stop` record, `qm-shutdown.txt` and `qm-stop.txt`, and labels each shared output (guard, journal, l125.log/state.log lines) as produced, carried or unavailable before any reuse. It classifies the stop record as `hard-stop: no|yes|possible|unknown`, which covers "attempted" and a failed call after submission. It also attaches the pre-stop observation: B1/A2/B2 use the previous arm's `gstate pre`, and the exit uses a best-effort `gstate exit-<attempt>`, kept as an explicit UNAVAILABLE record if absent. Harness `green` checks the join of B1's running-branch restart.
- **Final hard stop.** When the exit's guarded stop needed `qm stop`, the exit publishes "PENDING BOOT CHECK" with the restart ID into both handoffs. The accountable party is the coordinator (86c833ac), who assigns the next VM 102 boot; the next lock holder runs the check. The publication comes before the restoration line and the release. No extra boot is taken. Harness `exithard`: **RED on R3**, **GREEN**.
- **C4 from the boot.** Right after the authenticated boot identity, `tboot` runs a boot-wide timeout query from the boot epoch (`logcount --gnow --max 0`) before the settle and the workload, so the settle gap is covered. The final query `tfinal` runs at the credited cutoff: `GNOW` is recorded as `cutoff_guest_epoch`, before `MON.END`, while the live probe and the panic terminal still run. G logcount `--gnow` ×2. Disk and graphics classes stay separate from the timeout count.

## Finding 6: the timed wake witness is enforced

- `gssh` times the authenticated ssh call itself (`date +%s%N` around `timeout --foreground ssh`) and records `<tag>.ssh_ms`. `gx rt` fails unless the round trip is ≤ `RT_MAX_MS` (10000). The step writes `ssh_rt_ms=` and, separately, `fence_and_step_ms=` into `wake<c>-rt.txt`. Harness `rtslow` (a 4 s round trip against a 3000 ms harness limit): **RED on R3** (accepted), **GREEN** (rc 4 at `gx rt`).
- **Kept:** distinct fresh sleep and wake captures or parsed off→on evidence, and successful WindowServer report collection (the R3 `sleepfail`, `samecap`, `badwake`, `wsfind`, `rtfail` scenarios are in the R4 GREEN run).

## Self-review pass (same defect classes, whole sequence and monitor)

Classes checked over every phase, triage, the exit and every monitor mode:
- processes outside cancellation custody (plain `timeout`, background children, nested groups);
- waits or collections outside the deadline accounting;
- retries that skip a verification because a record says "done";
- absence checks without a proven capture;
- non-deterministic dry output.

Found and fixed during R4:
1. **Triage's ownership cleanup, journal and controller reads ran under plain `timeout`.** A cut item could leave the controller's own `timeout`-grouped child running. All now run in sessions under the triage budget.
2. **An exit retry after a confirmed guarded stop** would have issued a second `restart stopped`. The first attempt's seat rollback had already removed the hold that call requires, so the retry could never complete. It now reuses the confirmed join when VM 102 is checked stopped (`exitretry`).
3. **The session scan parsed `/proc/<pid>/stat` by field position.** A `comm` with spaces or parentheses shifts the fields. It now splits after the last `)`.
4. **The dry exit printed a wall-clock attempt id.** It now prints `<attempt>`, and DRY-R4 regenerates byte-identical.
5. **Harness:** sub-second `bc` output broke two timing assertions. The harness also caught a regression from item 1: triage skipped items whose cap was 5 s or less (`foreign`, `ownstop`). Both are fixed, and all three receipts were re-run on the final bytes.

Remaining deliberate uses:
- The arm restart's 60 s kill margin above `RESTART_S` is the controller's own bound, the same value as `XC_KILL`.
- `ctlx 20 mf-show` in the exit-remaining record is a read-only manifest print under `timeout`, after the STOP.

## Known stand-side risks (each fails closed)

- R3's list stands: argv equality, `/usr/bin/kvm` content, content-pinned readconfigs, zvol and raw identities, the Finder session.
- **Step session custody:** if a controller child stays in a step's session without daemonizing, it holds the step to its cap and is then reaped, and the window STOPs. On PVE, QEMU daemonizes (`-daemonize`, setsid) and the units belong to systemd.
- **Disk-log baseline:** B1/A2/B2 compare their boot's disk-log classes with A1's. A new benign class stops that arm before workload, without credit.
- **Console witness:** it needs the `dima` console session with Finder. An iCloud re-sign-in prompt is within scope C and does not replace the Finder session. A login window without Finder STOPs before workload.
- **Guest clock:** more than 60 s off the host STOPs before workload.
- **`pvesm path`** must resolve `local-zfs:` volumes and `local:snippets/qdev-host-hook.pl`.

## Workload and time

The per-arm workload is unchanged from R3: restart, bind, watcher, readiness, monitor, boot checks (`tboot`, `gstate boot`, `disklog`, about 1 min, before the settle and the workload), 60 s settle, then two cycles of burst 70 s / idle 120 s / sleep 110 s / wake checks / post-wake 60 s; then collect, ownership cleanup, checks and score.

| Budget item | Value |
|---|---|
| Arm, typical | about 21 min |
| Arm, with the 900 s restart cap | ≤ 30 min (`ARM_NEED_S=1800`, checked above both reserves) |
| Triage reserve | 540 s (`TSUM`) |
| Exit reserve | 2040 s (`XSUM` 2010: guarded stop 700 + 60, measured per-step caps) |
| Window | 10500 s (four arms + S0/s1/cutover + both reserves) |

The window grows from R3's 9600 s by the triage reserve and the measured exit plan (finding 3).

## Retained debt

- D1–D3 and M3d.
- Mapper teardown with an unread completion (D-ARM64-MAPPER-TEARDOWN-SHARED-SPI, XD1/XD5): off-stand qualification parked on `lane/l126-mapper-teardown-qual-20261211` `b4e54fff`; not changed here.
- F5's shared level SPI versus VZ's edge SPIs.
- The 1b soak.
- Part 2: suspend/resume, owner only.
- VM 104 rollout.
- The eee1 gate.
- Host-side terminal mapper completions are unobservable (coverage gap, both packages).
- Root-fix attempts for this layer: 1/4. Stand measurement-harness counter: 2 (unchanged; no stand contact in R4).
