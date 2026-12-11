# AUDIT REQUEST R3: L126 B″ runtime part 1, the bounded VM 102 stock-0xeeee INTx control (admission refile)

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T10:51:00Z.
- **Refiles:** `AUDIT_REQUEST_20261211T092035Z_…_ADMISSION_R2.md`. It answers every finding of REWORK `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T092719Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R2_REWORK.md`, findings 1–6, and the refile request (focused off-stand receipt, RED-first per finding).
- **Asked:** ALLOW_RUNTIME for part 1, effective only when all of these hold:
  - **Controller (met):** the ACPI-stop successor is on AppleVirgl main `36e3bb49fa`. The sequence binds `evidence/runs/l125-hdmi-display1-stand/l125-stand.sh` at `086b140a34073acaebb25c22b75c27728e51e7788af416cc1fc5877d0944aa04` and its `l125-procinv.py` at `f0bd97456307dcf080e4217f987cce9915173385b9a93df95fa139817f2e6db1` as full-digest constants. Both are copied to `$K/bin` and re-verified before every step and every controller call. There is no other controller and no fallback to `8ab212bd`, for arms, rollback or recovery.
  - **Fresh coordinator GO** covering the guarded VM 102 hard-stop fallback (the controller's `restart`) at each transition (four arm restarts) and at the final exit (`restart stopped`), in the actual guest state. **The burst drives Finder through `osascript` in the auto-login user session, so the GO must admit the Finder session.** Without that admission the login-window restriction applies and this window cannot run as filed.
  - **Stand order:** after the L117 icons window on VM 102 (owner priority 1).
- **Not asked:** 1b (filed separately, after two valid B arms and a fresh GO); VM 104 or any user VM; host suspend/resume; any guest install, DT or ESP change; the eee1 native-driver gate; rollout.
- **Reused unchanged from R1/R2 and the ruling:** both packages and their checks, with the identities the ruling carries:
  - **A/rollback** tar `776416db…be80` (qdev-host `ea1ad237`, QMetal `971c11d5b`, AIR `5979063c`, AppleVirgl recipe `fa4c6236`);
  - **B** tar `4c1c4dd1…b014` (packaged qdev-host `3188f8ec`, QMetal `4bb0eab1f`, AIR `f10ea3ab`, recipe `64b27456`);
  - the B link-clean result, the 290 s build, 166/0 native, 6/0 model, the selftest debts closed at fixture scope (qdev-host main `e3d392a`), the SMOKE-20 comparator;
  - the R2-credited counter basis (C2a = ΔA/ΔN, ΔR and ΔM reported separately), the narrowed burst gate ΔN ≥ 1000, C2b at model scope without host tracing, C3 at package scope, and the S0/hold order, manifest switches, single status client and known-terminal restoration of the dry print.

## Products

Directory: `/srv/project/_l126_vm104hang/vm102-control/`. R2's filed files are archived unchanged in `r2/`.

| File | sha256 | What it is |
|---|---|---|
| `l126-seq.sh` | f618e43b8a54b06e49d00725c707ba9c98a18a631ea34856fc7668fc92ff9cff | The R3 sequence: `s0 \| s1 \| cutover \| arm A1\|B1\|A2\|B2 \| exit \| final`, plus `ctl` (the checked controller dispatch) and `gx` (fixed guest actions over the pinned `gssh`). Its `MON_SHA` constant is the monitor below. |
| `l126-mon.py` | 25e28da160195f3ef63f953e084e7dceb3012fa27fa0dfecf4fd968d8d6b21bb | The R3 arm-long monitor and record parsers (modes `arm ready score final tuple-pin tuple-check argv gid drv irqs tools logcount wsrep errclasses frame pngok`). |
| `DRY-R3.txt` | 4ff1e13a48f0dec00d65741982a67191fc7aaaee7ca106b7803ed8aee173e4bc | `SEQ_DRY=1` output: s0, s1, cutover, A1, B1, exit and final in full; A2/B2 as diffs against A1/B1. `<NAME>` marks a value bound at the fresh S0 or at the boot. Byte-identical to `bash tests/dry-r3.sh` (5fc7a86a…). |
| `tests/r3-red-green.py` | 9d73692ce8db7b9a598f5fd47a0109e80501a612b92e1bd7bfcd81299de78fd9 | RED-first cases per finding element. Each runs R2's filed code (`r2/`: seq 80fbc41b, monitor 05f92d12, DRY-R2 step lines) to show the defect, then R3's code on the same input to show the correction. |
| `tests/RUN-red-green-R3.txt` | 59a4c643adf56787b31aeb6aacda71263e900dff59f646cb9543fe6317086fa2 | Its receipt: **36/36 RED on R2 and GREEN on R3**, two runs. 11 cases are source checks on one side, and each names its executable harness coverage. |
| `tests/run-doubles-r3.sh` + `tests/doubles/` (29 files) | 63c2faa1918c2a17314cd394067134f11097e3b0a099da72744162b96588ac0a; doubles tree 0bf0e9d05405038f63bdd803a37f3c96af3be5fb5b1b428c52bf49063819267f | The off-stand end-to-end harness: the real sequence and monitor through s0 → s1 → cutover → A1 → B1 → exit → final, with the controller's output shape. |
| `tests/RUN-doubles-R3.txt` | 1ae665fd0d86f5b3923848c2d98ff16892192f544af63cd2cf86e4ff39269841 | Its receipt: **53/0 on the filed bytes**, with the history of the earlier runs and what each one found. |

**What the harness is and is not.**
- **Real:** `l126-seq.sh` as filed, with only the block between its `host constants` markers substituted (temp paths, the doubles' digests, phases of seconds instead of minutes); `l126-mon.py` as filed; bash, coreutils, socat, flock, setsid, ssh-keygen, qemu-img (temp images), python3.
- **Fixtures:** the L125 host snapshot of 2026-12-09 on AppleVirgl main `36e3bb49fa` (62 drop-in, 102.conf, 102/104 env files), read with `git show`.
- **Doubles:**
  - The controller double reproduces `086b140a`'s interface and output shapes: the `log` line format, `die` codes, the inventory `BOOT`/`QDEV`/`SOCK`/`END rc=0` lines and `inventory -> F rc=0`, `mf-show` with its `open <g>:` lines, `shot` writing `run-<T>-half.png` or exit 3, `restart` honouring `RESTART_S`, and the `state 104` latch without a pin.
  - Also doubled: systemctl (InvocationID, MainPID), systemd-run, qm, journalctl (`--no-tail` follower), ssh with a macOS-shaped guest, ssh-keyscan, ip, ping, dpkg-query, intx-watch (the `06d5d2b5` start/hb/trigger shapes).
  - Compiled stand-ins act as the qdev-host and QEMU processes: the control socket `stats`/`frame`, the raise journal lines, and a serial panic.
  - The guest payloads are synthetic in standard macOS output shapes.
- **Not evidence of:** the stand, the guest, the GPU, the real controller's behaviour against a live host, or timing at the filed durations.

## Finding 1: STOP and cleanup inside ownership and the window

- **Ownership.**
  - L126 starts only per-arm units `l126-iw-102-<ARM>` (watcher) and `l126-ser-102-<ARM>` (serial reader), each with `RuntimeMaxSec=3000`.
  - Right after each launch, `ownrec` records `unit InvocationID MainPID` under the arm (`own-watch`, `own-serial`; active required).
  - `ownstop` stops a unit only while its current InvocationID is the recorded one. Any other invocation is logged and left alone.
  - The shared `intx-watch-102` is never started or stopped.
  - S0 requires no unit matching `intx-watch-102*` or `l126-*`. Finding one is a conflict: S0 ends in read-only triage.
- **Triage.**
  - Order: latch `L126.STOP` → end the monitor (MON.END, then TERM to its exact PID) → `ownstop` of recorded invocations → collect the bound PID's journal → `stop-show`, `inventory`.
  - `state 104` runs only once `104.pin` exists, because the controller latches `PANEL.STOP` without a pin.
  - The claim is kept and the exit code is 4.
  - Nested triage exits at once.
- **Bounded steps.**
  - Every step runs in its own process group (`setsid bash -o pipefail`) and is polled every 0.25 s.
  - Kind `c` (evidence, waits, guest actions) is cancelled at once on a monitor STOP.
  - Every cap is cut to the budget; reaching the cap kills the group and triages.
- **Budget.**
  - The deadline is written in the same step as `lock-take` (T0 read just before it), with `WINDOW_S=9600`.
  - Before exit, every step's cap is `min(cap, deadline − 1500 − now)`.
  - An arm starts only with ≥ 1800 s left after the 1500 s exit reserve.
  - Each arm restart gets `RESTART_S = min(900, avail − 60)` and is refused before submit below 600 s.
  - The exit restart gets `min(700, left − 300)` and is refused below 480 s.
- **Exit after a STOP or a partial s1/cutover.**
  - `exit` refuses on `PANEL.STOP`. It runs after an `L126.STOP`, and needs `claim.done` and a live claim.
  - It runs `ownstop`, then `restart stopped` only if an arm restart slot exists; otherwise it verifies the stopped terminal directly.
  - It checks that the 102 control socket is gone from the inventory, then rolls back only the manifest groups that `mf-show` lists as open (units + daemon-reload, client, seat).
  - It finishes with `pin-client <S0> pre`, `state 104`, the known terminal, `lock-release` and the companion line.
- **Tests.**
  - RED/GREEN F1 (4 cases): R2's triage stops a foreign watcher and latches PANEL.STOP without a pin, while R3 leaves it running, returns rc 4, sets no latch and runs `stop-show` and `inventory` with rc 0; an uncapped R2 step against R3's 2 s cut; R2's exit preconditions; no RESTART_S in R2.
  - Harness:
    - `foreign` (S0 conflict: refused, foreign watcher still running, no PANEL.STOP, `state 104` not called, bounded < 20 s, s1 and exit refused);
    - `ownstop` (a monitor STOP during a 30 s burst ends the step in < 15 s; only `l126-iw-102-A1`/`l126-ser-102-A1` stopped; foreign watcher runs; journal collected; exit rc 0 with guarded stop, rollback, release);
    - `reinv` (an invocation that is not the recorded one is never stopped);
    - `partial` (an s1 STOP, then exit without any restart);
    - `budget1–3`:
      - an arm without `ARM_NEED_S` is refused at its first step;
      - an in-flight step is cut to the budget and latched in < 25 s, and triage's bounded read-only calls ran;
      - a restart is refused before submit.

## Finding 2: host STOP live from readiness through collection

- **Readiness** (`mon.py ready`, bounded at 200 s) requires, on the bound boot:
  - exactly one watcher start record naming this QEMU PID, this qdev-host PID and an INTID;
  - then a heartbeat after it with the `intx_fail_total` token, `journal_lines ≥ 1` (a live journal follower) and E=1 on the INTID row.
  - A start record for another boot or PID refuses.
- **The arm monitor** is the sequence's own child, started after readiness and ended by `MON.END` after collection. Before and after every step and every second of every wait, the sequence checks that it is alive (PID and start time) and that `MON.STOP` is empty.
- **Each poll (every 5 s) checks:**
  - the bound qdev-host PID and start time, and the bound QEMU;
  - every required stats token (`irqs`, `intx_trigger_index`, `intx_line_gen`, `intx_fail_total`; a missing token is a STOP, never a 0) and the route `intx`;
  - the owned watcher and serial invocations;
  - `trigger.txt`, `TRIGGERED` and the marker, each on its own (the watcher writes `trigger.txt` first);
  - both latches.
- **Every 12th poll** also checks that the bound PID still holds the control endpoint.
- **Journal follower:** EOF or exit of the follower is a STOP.
- **Guest probe:** it runs in its own thread (subprocess cap 55 s; `gssh` inside 40 s), so a blocking probe never delays a host STOP.
- **The burst** is its own cancellable step. It needs rc 0 and a final `BURST_DONE n≥1` line.
- **Journal collection:** the bound PID's journal is collected by `_SYSTEMD_UNIT` + `_PID` since the arm's restart slot, with an arm identity header, at boot, at end and at STOP.
- **Tests.**
  - RED/GREEN F2 (7 cases): another boot's start record; a missing `intx_fail_total`; `trigger.txt` before the marker; journal EOF; a blocking guest probe (R2 stopped 40 s late, R3 within 0.1 s of `fail_total=1`); R2's `wait $M1` masking a failed workload; R2's `ourlog` scope.
  - Harness `inject`: trigger, journal EOF, serial panic and an omitted counter each STOP within 10 s, arm rc 4.

## Finding 3: only validated windows are scored

- **Window validity.** A phase window [first, last raise sample] is valid only if all of these hold:
  - a successful stats poll at or before its first sample and one at or after its last;
  - every poll in between successful, with one known `intx_line_gen`, and every sample tagged with it;
  - no journal-follower loss inside it.
- **Live relative decisions** are suppressed when the last two poll intervals have no successful poll (stale).
- **Relative match.** The matched A phase is the first usable positive rate: B1 → A1; B2 → A2, then A1. The selected arm is recorded, or an explicitly unscored relative comparison.
- **The acceptance record** (`score.json`) carries:
  - the STOP status (monitor and sequence latch);
  - c2a absolute and relative;
  - burst exposure;
  - C1, the tuple, guest identity and drivers, C4, the wakes and panic telemetry.
- **C3** (`final`) uses the intersection of phases valid in all four arms, with process CPU from the same raise windows.
- **VM 103 guard.** VM 103 is positively stopped: `qm status` exactly `stopped`, and the unit shows exactly `ActiveState=inactive|failed`, `MainPID=0` and `Job=` (all three keys present). A failed query fails the guard.
- **Tests.**
  - RED/GREEN F3 (9 cases): a generation change seen only by a poll; a failed poll inside; no boundary poll; journal loss; stale live data; A2-zero hiding A1; C3 pooling against the intersection; a failing VM 103 unit query; the acceptance-record fields.
  - Harness `green`: A1 has all eight phases valid; B1 is matched to A1 on every phase; dM is reported for B only; final is INCONCLUSIVE with two arms.

## Finding 4: the boot tuple and the guest session bound before workload

- **S0 `tuple-pin`** (write-once) records the following, each input with its own status; any failure fails the pin:
  - `qm config` and `qm showcmd`;
  - the QEMU realpath and sha256 (the `dpkg-query -S` owner is recorded, not gating);
  - every `-bios/-dtb/-kernel/-initrd`, readonly pflash, ROM (`romfile`, resolved through `-L`, `/usr/share/kvm` or `/usr/share/qemu`, an unresolved one fails) and read-only drive by content sha256;
  - each `-readconfig` file by content sha256;
  - mutable disks and vars by identity, with the `qemu-img info -U --backing-chain` chain and every backing by content.
- **Missing disks fail the pin.**
  - A command line without a disk fails.
  - **New in the self-review:** every disk the qm config attaches (`efidiskN`, `virtioN`, `scsiN`, `sataN`, `ideN`; not cdrom) must be the command line's `id=drive-<key>` with the volume's own file name, so a command line missing VM 102's `virtio0`, or serving it from another volume, fails.
- **Per arm, before any workload:** `tuple-check` compares the running QEMU (`/proc/<qpid>/exe` content, the exact argv against the pinned showcmd, every pinned input again) with the pin.
- **Guest session:** only `gssh` reaches the guest:
  - `ssh -F /dev/null`, `StrictHostKeyChecking=yes` against the window file `guest.known_hosts` pinned at S0 from the coordinator's `GUEST_HOSTKEY` (fingerprint = `GUEST_FP`);
  - the presented key is compared again at every arm (`keyseen`);
  - payloads are delimited by `L126-BEGIN`/`L126-END rc=<guest rc>`, and every parser reads only the lines between them;
  - the controller's `g` op is not admitted;
  - no guest password is used, read or printed.
- **The guest fence before every guest action:** both latches, bound objects, the live claim, display-owner 104, the live 102 equal to the arm pin, VM 102's configured MAC on `vmbr1` equal to the pinned MAC and the neighbour entry of `10.99.0.131`, and the known_hosts pin.
- **Guest identity (`gid`):**
  - the build equals `GUEST_BUILD`;
  - a non-empty configured MAC is present on a live interface;
  - the boot session UUID is new per arm (a fresh boot);
  - `kern.boottime` gives the boot epoch.
- **Stock driver (`drv`):** read from the `kmutil showloaded` records (exactly one entry each for `AppleParavirtGPUIOGPUFamily` and `AppleParavirtIOSurface`, UUIDs pinned at A1, no uniq-vgpu/virgl bundle), never from the command echo.
- **F5 route inputs:** read from `ioreg` interrupt specifiers.
- **Guest tools:** compared as parsed digests pinned at A1.
- **Tests.**
  - RED/GREEN F4 (9 cases): a missing firmware file; no disk; the configured virtio0 missing; the running argv differing; an empty MAC; a repeated boot UUID; an echo-only driver capture (and R2's `device-id = <eeee` grep failing F5-shaped nodes); identical tools with a different echo; R2's `StrictHostKeyChecking=no` path.
  - Harness: `hostkey` (another host key refuses before any session), `tuple` (a changed immutable backing stops the arm before workload), `nodisk`, `wrongvol`.

## Finding 5: C4 over the whole boot

- **Cursor and failure count:**
  - one boot-bound cursor (`log show --start <guest boot epoch>`) and one failure count per arm, in the arm-long monitor;
  - probes run from settle through the tail of the last phase, across sleep and wake;
  - three consecutive failed probes are a STOP.
- **The probe's producer status counts:** the guest command ends with `log show`, so its rc is the `L126-END rc`, and a header is required.
- **End of arm:**
  - `tfinal`: the same timeout predicate since boot, through a successful query, with zero matches required;
  - `errlog`: graphics error/fault classes kept separately;
  - `pred`: the positive control (a header and ≥ 1 kernel Paravirt line since boot, producer rc 0).
- **Serial:** with `serial0: socket` (VM 102's config), the owned `socat -u` reader is checked by the monitor; a panic line or a dead capture is a STOP. With no socket, panic telemetry is recorded as unavailable.
- **Tests.**
  - RED/GREEN F5 (3 cases): R2 counted failures across two phases with no STOP; R2's `log | awk` probe returned rc 0 when `log show` failed, while R3 ends `END rc=1`; R2 had no zero-timeout check since boot.
  - Harness `green`: C4 probes ran from the boot epoch, none failed. Harness `inject panic`: STOP.

## Finding 6: positive sleep, wake and WindowServer evidence

- **Sleep frame:**
  - a fresh, valid `shot` (`pngok`: a regular file with the PNG signature, more than 8 bytes, mtime not before the step start);
  - otherwise `frame --expect off`, which needs a parsed `ok <seq> off` from the endpoint the bound PID holds.
- **Wake:**
  - a fresh valid `shot`;
  - against a shot sleep frame, `cmp -s` with status exactly 1;
  - against an off sleep frame, `frame --expect on` with a parsed mode reply;
  - the round trip `gx rt` and `NEW_WS_REPORTS` from `wsrep`, which parses `DIR`/`FINDRC` lines per directory (a failed `find` is a failed collection, not zero).
- **Tests.**
  - RED/GREEN F6 (4 cases): R2 accepted an `on` reply as the sleep fallback; another PID's endpoint is refused; R2's `! cmp` passed with no sleep capture, while R3 refuses identical captures, a missing capture and an absent PNG; R2's `find | wc` hid find failures.
  - Harness `sleep`: `sleepfail`, `samecap`, `badwake`, `wsfind`, `rtfail` each refuse with rc 4. `green`: A1 valid capture pair (cmp 1); B1 parsed off reply, then enabled scanout.

## Self-review pass (same defect classes, whole sequence and monitor)

Classes checked over every phase and every monitor mode:
- statuses masked by pipelines, `|| true`, `2>/dev/null` or a later command;
- negations that pass on a failed query (`!=`, `! cmp`, `! grep`);
- greps whose pattern can be empty;
- loops that drop an item's failure;
- stops of objects not recorded as owned;
- unbounded waits;
- defaults that turn a missing value into 0;
- windows or counts reset between phases.

Also checked: shell functions run under `timeout` or in a step's separate `bash -c`, where they do not exist.

Found and fixed (items 1–3 surfaced in the harness runs, item 4 in the reading pass):
1. **Triage's read-only controller calls never ran.** `timeout 150 ctlx …` ran a shell function under `timeout` (rc 127), so `stop-show` and `inventory` were silently missing from every triage. The bound now lives inside `ctlx` (`timeout` runs the controller itself). Harness `foreign` and RED/GREEN F1 now require both calls with rc 0, and `state 104` not run before the pin.
2. **Missing-disk binding was vacuous on VM 102's real shape.** "No disk at all" failed, but a command line without the OS disk passed while the ESP raw disk remained. Fixed with the qm-config disk binding (finding 4); harness `nodisk`, `wrongvol`.
3. **The endpoint check decoded `/proc/net/unix` as strict UTF-8.** A non-UTF-8 socket path anywhere on the host would have made every endpoint check a STOP (a measurement-harness negative). It is now read with `surrogateescape`.
4. **The exit's "102 control socket gone" was an absence check without a proven capture.** A truncated or reformatted inventory would have passed, and the `SOCK path=` form was not checked. Now the check requires the helper's `BOOT` and `END rc=0` lines first, then neither `control=` nor `SOCK path=` for 102's socket. The controller double now emits the helper's `BOOT`/`SOCK` lines. Only the green exit path covers this; there is no dedicated negative case.

Remaining deliberate uses:
- `ping … || true` refreshes the neighbour entry only; the positive `ip neigh` MAC match follows.
- `2>/dev/null` appears only on reads whose empty result fails the comparison that follows.
- `[ $? = 1 ]` is used for grep/cmp absence tests.

## Known stand-side risks (each fails closed, before workload)

- `qm showcmd 102` must equal the running argv token for token, and `/usr/bin/kvm` must resolve to the running executable's content.
- The `-readconfig` files (`/var/lib/qdev-host/tb/102.cfg`, `mem/102.cfg`) are content-pinned: a rewrite between S0 and an arm stops that arm.
- VM 102's disks are zvols (`efidisk0`, `virtio0`) and raw files: identities by rdev/inode, with no qcow2 backing. `rombar:0` means there is no romfile.
- The burst needs the auto-login Finder session (GO above). Without it, `gx burst` fails, so the arm stops.
- The guest output parsers were exercised on synthetic macOS-shaped payloads. A real-shape mismatch fails closed at the first boot of A1, before any burst.

## Workload and time

The per-arm workload is unchanged from R2: restart, bind, watcher, readiness, monitor, 60 s settle, boot checks, then two cycles of burst 70 s / idle 120 s / sleep 110 s / wake checks / post-wake 60 s; then collect, score and ownstop.

| Budget item | Value |
|---|---|
| Arm, typical | about 20 min |
| Arm, with the 900 s restart cap | ≤ 30 min (`ARM_NEED_S=1800`) |
| Exit reserve | 1500 s (guarded stop 700 s + rollback + release) |
| Window | 9600 s (four arms + S0/s1/cutover + exit reserve) |

The window replaces R2's 7200 s. Finding 1 keeps cleanup inside the admitted window, which needs the per-restart RESTART_S and the exit reserve.

## Retained debt

- D1–D3 and M3d.
- Mapper teardown with an unread completion: off-stand qualification parked on `lane/l126-mapper-teardown-qual-20261211` `b4e54fff`, resumed after this filing.
- F5's shared level SPI versus VZ's edge SPIs.
- The 1b soak.
- Part 2: suspend/resume, owner only.
- VM 104 rollout.
- The eee1 gate.
- Host-side terminal mapper completions are unobservable (coverage gap, both packages).
- Root-fix attempts for this layer: 1/4. Stand measurement-harness counter: 2.
