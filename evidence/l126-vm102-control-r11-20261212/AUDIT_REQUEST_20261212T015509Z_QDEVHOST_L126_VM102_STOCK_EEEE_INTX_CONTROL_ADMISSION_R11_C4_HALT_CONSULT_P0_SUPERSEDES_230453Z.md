# AUDIT REQUEST R11 (supersedes R10 230453Z): L126 VM 102 stock-0xeeee INTx control — C4 self-record fix, in-guest halt, consultation findings, P0

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-12T015509Z.
- **Supersedes:** `AUDIT_REQUEST_20261211T230453Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R10_C1_MARKER_SUPERSEDES_215100Z.md`. It was ruled ALLOW_RUNTIME by `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T231026Z_…_ALLOW_RUNTIME.md`. That window has been spent: A1 STOPped at C4, see below.
- **Asked:** ALLOW_RUNTIME for the R11 sequence for one VM 102 part-1 window, under 215548Z conditions 1–4 with the pins below. This is the ONE R11 filing the coordinator asked for. It contains:
  - the C4 fix;
  - the in-guest halt;
  - every consultation finding the coordinator accepted;
  - P0, a read-only pre-measurement phase on the window's first boot.
- **Filed on the targeted pass, as the coordinator decided.** The sequence, monitor, S0 and staging bytes and their pins are final. The confirming full doubles run on the final harness/doubles is still IN PROGRESS (started 01:49:16Z, about 70 min). Its receipt, and the RED re-run on the same tree, will be appended here as an addendum. **A FAIL there means an immediate addendum and a hold on the GO.**
- **Needed before S0 (coordinator → osxpve):** `guest.pw` at `/root/uvg/l126/guest.pw` (root:root 0600). L126 never places, reads or prints it.
- **Pending boot checks:** the R9 and R10 exits each left one (RIDs `restart-20261211T224738Z-1540846` and `restart-20261211T232036Z-1580110`). R9's A1 rule discharges them unchanged: hardstop=yes, the disk-log gate, and a boot ≠ the pre-stop boot.
- **Counters (coordinator-agreed):**
  - Harness counter: 4. The R10 A1 STOP (C4, MEASUREMENT_HARNESS) consumed a boot without a graphics result.
  - Root-fix: 1/4.
  - **Consultation recorded.** The independent read-only consultation fell due at harness counter 4 and is done: `CONSULT-R11-HARNESS-20261211.md` (sha256 `0ef1057a…f40d`, 11 findings H1–H11). It is in the lane directory. The next consultation is due at counter 8.
- **Owner approval:** `OWNER_DECISION_20261211T2115Z_VM102_STANDING_APPROVAL.md` (sha256 `eaa8aa57…`). VM 104, 101 and 100 are not touched.
- **Preserved at:** qdev-host lane branch `lane/l126-vm102-control-r11-20261212`, commit `76314bbbcc3bab8e89817da3bd5f6edea6d0cda6` (tree `2a4922a2a4925240d1787dbb9fb5a9a2ed33e4c9`). Its first parent is the R10 lane head `48c1ba7f`. The commit is pushed and verified with ls-remote. Directory: `evidence/l126-vm102-control-r11-20261212/`.
- **Not asked:** 1b; any user VM; host suspend/resume; any guest change (P0 and the arms only read and use the forced sleep/wake already ruled); eee1; rollout.

## What the R10 window showed

- **Run:** S0, s1 and cutover all returned rc 0.
- **A1:**
  - restart 253 s;
  - `ready` passed;
  - C1 PASS (`init=1 raise=997`).
- **The C4 STOP.** At `gx tboot` (23:18:45Z), C4 counted 1 match for `Host command timeout`. The matching line is `log show`'s own invocation record: `Df log[PID:TID] [com.apple.log:] log run noninteractively, parent: …, args: '/usr/bin/log' 'show' … '--predicate' '<P>'`. The unrestricted CONTAINS predicate matches that record through its own args. Classified MEASUREMENT_HARNESS.
- **Exit:** rc 0. ACPI rc 255 after 90 s, then `qm stop`. New RID `restart-20261211T232036Z-1580110`, pre-stop boot `C871A1E5-…`. Records are archived at `/root/uvg/l126/archive-r10-attempt1-20261211T232256Z` (lane commit `48c1ba7f`).

## Deltas

### 1. C4 (consultation H1)

- **The predicate.** `C4_PRED='eventMessage CONTAINS "Host command timeout" AND NOT (process == "log" AND subsystem == "com.apple.log")'` is defined once. tboot and tfinal send it through `G_TFINAL`.
- **The monitor's count.** Both C4 reads count with `--self-pred "$C4_PRED" --proc kernel --strict`:
  - `--self-pred` drops only the tool's exact self-record shape. That is `Df log[…] [com.apple.log:] log run noninteractively, parent: …, args: '/usr/bin/log' 'show' …`, and its args must contain `'--predicate' '<C4_PRED>'`.
  - `--proc kernel` counts only process-`kernel` compact entries. The stock driver and the IOSurfaceParavirtMapperDevice kext both log as `kernel`.
  - `--strict` makes any body line that is neither the header nor a compact entry fail closed.
- **Fixture `RUN-c4-fixture-R11.txt` (32/0)**, on the real R10 `a1-arch/g/tboot.body` (`dd70ef82…`):
  - **RED:** the R10 monitor gives rc 3, equal to the stand's `c4-boot.json`.
  - **GREEN:** the real body with the sent predicate gives 0/0, with the self record dropped.
  - **tfinal shape:** TWO self records (tboot's and tfinal's, R11 predicate) are both dropped. The two plus the real-form IOSurfaceParavirtMapperDevice kernel line still fail C4.
  - A non-kernel entry with the text does not count. An unparseable line fails closed.
  - **Self-drop negatives (each still counts):**
    - a different type;
    - a different subsystem;
    - no `--predicate`;
    - args holding a different predicate;
    - another `log` line.
  - An empty `--self-pred` is refused.

### 2. The in-guest halt (`ghalt`, L117 iso-halt port; controller `halted` op)

- **When it runs.** Before the B1/A2/B2 restart, `l126-seq.sh ghalt` runs as a bounded step `[cap 400s]`. It halts the arm's checked boot (the BOOT PASS UUID).
  - **CLEAN** (VM 102 stopped within `HALT_S=120`, qmeventd cleanup within `HSETTLE_S=60`, `ctl halted EPOCH` accepted): the next restart takes its stopped branch (hard-stop no).
  - **FALLBACK:** R9's ACPI → guarded `qm stop` path.
  - **STOP:** VM 102 not re-stageable, another boot, or another host key.
- **The exit** runs `ghalt exit ATTEMPT` before its guarded stop when an arm slot exists and VM 102 runs. After an early STOP with no BOOT PASS, it halts gx id's authenticated boot (the `haltearly` scenario). That is the R10 shape, so R10's exit would have been CLEAN.
- **The password.** `guest.pw` (root 0600, placed by osxpve) reaches the guest on sudo's stdin only. It is never in argv and never printed. The harness checks this with a secret.
- **Failure modes (coordinator's list):**
  - **Wrong password.** A complete reply (its `L126-END` line) without `op halt-scheduled rc=0` is a FALLBACK at once, with no HALT_S wait (`haltbadpw`).
  - **Reply cut before END.** The request is unconfirmed, and the stop wait decides (`haltcut`).
  - **Stalled shutdown.** FALLBACK at HALT_S (`haltfb`).
  - **Stale staging.** The controller pin is `e13fa4c1`, which carries `halted`. A refused `halted` or a surviving 102-gpu0r is a STOP (`haltleave`).
- **Budget:** `EXIT_RESERVE_S` 2040 → 2440; the B1/A2/B2 gate NEED 1800 → 2200 (`XC_HALT=400`).

### 3. Stock-driver check (H2, plus the coordinator's live ESP read)

- **The rule.** `drv` admits exactly one loaded-kext record of `dev.uniqvgpu.armgl` (UniqVGPUArmGL). VM 102's ESP enables it, and qdev-host's interrupt model counts it as the third INTID 0x25 consumer.
- **The anisette kext is recorded, not gated.** The exact record `org.applevirgl.VmmHideAnisette` at version `0.1.0` is recorded (0 or 1 record).
  - Its id contains "virgl", so without this exception drv would STOP A1 on it.
  - It is an anisette-hiding kext. By name and purpose it is not a GPU or interrupt consumer, and P0's recorded kmutil body (`g/drv.body`) is the evidence.
  - These cases fail:
    - another version;
    - two records;
    - another `org.applevirgl.*` id;
    - a non-record line naming it.
- **What fails, apart from those cases:**
  - any other line naming uniq-vgpu, virgl or Graft: armbridge, armaccel, a second armgl, a kmutil warning, a `*virgl*` bundle, a Graft kext;
  - armgl absent;
  - a missing stock bundle.
- **The pin.** A1's `drv` (P0) writes `guest-drv.pin` with armgl's version and UUID, and the anisette kext's presence and UUID. Every later arm must match it. No real VM 102 kmutil record exists desk-side; I searched L117 R5f–R5p.
- **Fixture:** `RUN-mon-fixture-R11.txt` (30/0). It includes RED on the R10 monitor, for armgl and for the anisette record.
- **The ESP (coordinator's live read-only read, 2026-12-12, VM 102 stopped, mtools, nothing written):**
  - **Image:** `/var/lib/vz/images/102/vm-102-esp.raw` sha `1225204c…`, equal to the S0 stand-drift pin.
  - **Config:** `/EFI/OC/config.plist` sha `d5051275…`. Kernel>Add has 10 entries: VirtPlatform (no Enabled key), VAuxBattery, VAuxTrackpad, **UniqVGPUArmGL**, VAuxKeyboard, VAuxBacklight, VAPBluetooth, vAirport, VAuxAudio, **VmmHideAnisette**. All are Enabled except VirtPlatform.
  - **Kexts:** `/EFI/OC/Kexts` holds the same 10 plus `VmmHideAnisette.kext.bak-v01`.
  - **The anisette kext's Info.plist** (`/EFI/OC/Kexts/VmmHideAnisette.kext/Contents/Info.plist`, sha `150714f4…`): CFBundleIdentifier `org.applevirgl.VmmHideAnisette`, CFBundleVersion `0.1.0`.
  - **No Graft and no armaccel are on the ESP.**
  - **The other ids, from VM 104's serial AuxKC load lines:**
    - `org.v-aux.VAux*`;
    - `org.v-airport.VAPBluetooth` / `org.v-airport.takt`;
    - `com.osxpve.driver.VirtPlatform`.
    - None of them matches a reject pattern.
  - **The 12-09 L117 copy** (`icons-r4-s0-20261209T2216Z/esp-config.plist`, `efce3456…`) had the same 9 entries without VmmHideAnisette.
- **armaccel / Graft: still unproven.** A 12-11 boot (kern.boottime 10:36:30 local) "still carries the dormant G0 probe: Graft-arm64e 0.4.0 (active) + dev.uniqvgpu.armaccel" (L117 R5f `s0.out` l.5). The ESP does not load it.
  - A disk-level install (/Library/Extensions or AuxKC, or a Graft system extension) is unproven: there is the zvol snapshot `@pre-g0-20261203T081443Z`, and no record of removal.
  - The allow-list is NOT widened. If armaccel or a Graft kext is loaded, A1's `drv` STOPs before any measurement: one boot, no window, and the exit's halt follows.
  - **Named debt:** a Graft *system extension* (not a kext) is invisible to `kmutil showloaded`.
- **Debt for the kext's owner, not for R11:** the id `org.applevirgl.*` breaks the no-"apple"-in-our-names rule.

### 4. Display re-sleep (H3)

- **The fix.** `gx uwake` (`caffeinate -u -t 2`, recorded) runs before each Burst's and each pre-Sleep capture's display-ON read, in both cycles and in every arm, unconditionally. Using it in cycle 1 too keeps the cycles alike.
- **The header comment** "display stays on … until the forced sleep" was wrong and is corrected.
- **Doubles `resleep`:** a display that re-sleeps 4 s after every wake. A1 completes, and cycle 0's watch records the off read.

### 5. Positive control (H5)

- `PRED_LINE='IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface'`, counted as process `kernel`, `--min 1`. The guest query is `process == "kernel" AND (eventMessage CONTAINS[c] "paravirt" OR eventMessage CONTAINS "IOSurfaceRoot")`, so a failed P0 names the real kernel producers.
- **Provenance.** No real VM 102 kernel record holds a paravirt line:
  - L117's lockdiag lines are process loginwindow;
  - the R9/R10 journals are host-side.
- The line is on VM 104's serial log (`evidence-20261210/vm104-serial.log` l.251, sha `ff3cfc35…`; armgl at l.29, loaded via AuxKC). R10's invented fixture line `AppleParavirtGPU::start` is gone. P0 confirms the line on VM 102.

### 6. P0 and cycle 0 (coordinator decision; "cycle 0 in every arm" accepted)

- **P0** is A1's pre-measurement block on the window's first boot:
  - `drv` (writes the pin);
  - `pred` (the control line);
  - cycle 0.
- **Cycle 0:**
  1. Endpoint ON.
  2. `gx sleep 0`, then the endpoint OFF and the journal asleep edge.
  3. A 20 s gap.
  4. `gx wake 0`, then the endpoint ON and the journal awake edge.
  5. A 90 s record-only re-sleep watch (`rewatch`: 5 s reads into `c0-rewatch.tsv`; it judges nothing).
  - It has no phase marks and nothing is scored.
- **A contradiction is a STOP** before any measured phase, and the exit's in-guest halt follows. One boot is burned, not a window.
- **Cycle 0 runs in every arm**, so B1 (scored against A1) sees the same history.

### 7. Cheap safety items (H7, H8, H9, H11)

- **H7:** errlog is bounded by `--end` at the guest's clock.
- **H8:** the monitor STOPs when `listeners != 0` at any poll after readiness. Both packages print `listeners=` (ea1ad23 l.2321, 3188f8e l.2546). Scenario: `listeners`.
- **H9:**
  - `gx rt` reads `kern.bootsessionuuid` and must equal gx id's authenticated boot. A panic reboot inside the same QEMU is a STOP at the wake (`rtboot`).
  - The score says "panic telemetry unavailable (serial empty)" when the owned serial capture has 0 bytes.
- **H11:** the tool digest adds `defaults head cut shasum` (26 tools).

### Named debt (not taken)

- **H6:** the sleep phases probably fall under MIN_N=600 raises, so part-1 credit is "partial" in every arm. A ruling question; it is not a STOP.
- **H10:** the shot gate trusts ppm2png, not the screendump reply. Very low.

## Window arithmetic

- **Constants:** `WINDOW_S=10500`, `EXIT_RESERVE_S=2440`, `TRIAGE_RESERVE_S=540`, gate NEED 2200 for B1/A2/B2. So B2 must start by T0+5320 s.
- **Per-arm estimate**, from R10's measured A1 path (T0 → A1 entry 31 s, restart 253 s, T0 → tboot 6.9 min) and the DRY waits (705 s, +35 s over R10):
  - A1 about 25 min;
  - B1/A2/B2 about 26.5 min each, including the halt.
- **Result:** B2 starts at about T0+79 min (≈4740 s), a margin of about 10 min.
- **Worst case:** the caps sum for A1 is 5360 s (R10: 4910). They are ceilings, not durations. The NEED gate refuses an arm that cannot fit.

## Pins (condition 1)

| Object | Pin |
|---|---|
| sequence R11 | `8a21a38b7e35d1a7248e19197f99c19560f19cd613b3d14674c5b8965fc8598e` |
| monitor R11 (the sequence's `MON_SHA`) | `b9a2a25e8eba4f0c052884359f8d8d23e8508499e853f8abc59e776adf7031a1` |
| controller `l125-stand.sh` (AppleVirgl main `0278973b9e`, S102 R3 + `halted`) | `e13fa4c160f2b680331163d42c096ff915899cfdc5e23dc9c04c442a5a4bfbe9` |
| inventory, watcher | unchanged: `f0bd9745…`, `06d5d2b5…` |
| S0 call `stage-r11/l126-s0-r11.sh` | `e027cb7be2a3ea8f5e70f2d478b3dd0eea1fe1ec65ccb451cd57c1921cb463b5` |
| staging `l126-stage-r11.sh` (laptop IN `/root/uvg/l126-in/r11`) | `07faaf2fdf4722f4d275757de07cf1f727d5b4d8c158405d0c227929e965f57e` |
| params draft | unchanged: `l126-params-r9.sh` `48744824…` |
| `DRY-R11.txt` | `f2ca09cddf7c661887f7b1b1e59157378a19168b8169f9b6a158979a67adda9b` |

- **The S0 call** is R10's except for the pins, the r11 names, and one gate: `$K/guest.pw` must be a regular file, not a symlink, 600 root root, non-empty, and admitted in the K listing. It is checked by stat only (`RUN-s0-gate-R11.txt`, 12/0).
- **`l126-stage-r11.sh check`:** `CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA (0278973b9e), INV_SHA, WATCH_SHA as ruled`.
- **`diff DRY-R10 DRY-R11`** shows only:
  - the header;
  - the s0 bound-object line (the monitor pin);
  - EXIT_RESERVE 2440 and NEED 2200;
  - the `ghalt` step and its IF line;
  - the exit-plan `halt:400` and `ghalt exit` lines;
  - cycle 0's ten lines and the four `gx uwake` lines per arm.
- **Before S0:** osxpve places `guest.pw` at `/root/uvg/l126/guest.pw` (root:root 0600) on the coordinator's request. L126 never places, reads or prints it.

## Receipts (lane branch, `tests/`)

All doubles runs use the staged final sequence and monitor (`8a21a38b` / `b9a2a25e`) unless marked R10. Between the first full run and the final harness, only the harness and doubles moved.

- **The confirming full run on the final harness/doubles is IN PROGRESS** (`run-doubles-r11.sh` `5511f546…`, doubles `aea06595…`; started 01:49:16Z; the first full run took 71 min). Its receipt `RUN-doubles-R11-full-final.txt`, and the RED re-run on the same tree, will be appended as an addendum when they end. A FAIL there means an immediate addendum and a hold on the GO.
- **`RUN-doubles-R11-full-bc082f46.txt`** (`941548af…`, 00:31:56–01:42:40Z): pass=186 fail=6. This is the first full run on the final bytes, with the previous harness (`25013318…`) and doubles (`bc082f46…`). It covers:
  - the R4–R10 regression set;
  - the R11 scenarios: haltclean, haltfb, haltboot, haltnopw, haltleave, haltkey, haltearly, haltbadpw, haltcut, c4self, resleep, listeners, rtboot. All of them pass.
- **Its 6 FAILs** are 4 R8 regression scenarios whose checks cycle 0 legitimately moved. None is a defect in the R11 bytes:
  - **bootsleep:** the STOP is now at `c0-pre-frame`, the first ON read, still before any guest display action. The check expected `burst1-pre-frame`.
  - **nojournal and nowakeedge:** the stand-in drops every asleep/awake edge, so the STOP comes at cycle 0's `sleep0`/`wake0` gate instead of cycle 1's.
  - **repeatasleep:** `display.tsv` holds `off on off on off on`, cycle 0's pair added. The check expected two pairs. The phase results themselves passed: sleep1 and sleep2 steady OFF with no transition.
- **The fix** (harness and doubles only):
  - the stand-in's `display.nojournal` gains `off@K` / `on@K` (dropped from that state's K-th edge on), so nojournal and nowakeedge test cycle 1's gates again (`off@2`, `on@2`);
  - two new P0 scenarios: `c0nojournal` and `c0nowake`. Each is a STOP at cycle 0's gate before any measured phase. This is the P0-contradiction rule;
  - bootsleep's and repeatasleep's checks, and nojournal's edge count (cycle 0's one asleep edge), follow the cycle-0 order.
- **`RUN-doubles-R11-targeted.txt`** (`2558c8d7…`, 12/0): bootsleep, nojournal, nowakeedge, repeatasleep, c0nojournal, c0nowake and sleepshot, on the final harness/doubles.
- **`RUN-doubles-R11-RED.txt`** (`863ac73b…`, 17/0, harness `25013318…` / doubles `bc082f46…`; the later harness/doubles changes do not touch these scenarios' paths): the R10 bytes (`SEQF/MONF=r10`, `GFIX=r10` = R10's own drv/pred/tools/rt fixtures) on the R11 scenarios. The R10 bytes:
  - run B1 by R9's path with no halt (haltclean, haltfb, haltbadpw, haltcut);
  - restart another boot without a STOP (haltboot);
  - run on without a password (haltnopw);
  - leave a surviving 102-gpu0r unrefused (haltleave);
  - send no halt at the exit after an early STOP (haltearly);
  - STOP at C4 on the self record (c4self);
  - STOP at the first ON read after a re-sleep (resleep);
  - complete with a listener attached (listeners) and across a boot change (rtboot);
  - in haltkey, STOP at R9's `gx gstate pre` key check, with no halt step.
- **Native fixtures, on the final bytes:**
  - `RUN-c4-fixture-R11.txt` (`79682ebf…`, 32/0);
  - `RUN-mon-fixture-R11.txt` (`24111b61…`, 30/0);
  - `RUN-s0-gate-R11.txt` (`31d88d9b…`, 12/0).
- **The RED device.** On the R10 bytes the doubles would return the self record, so R10 STOPs at C4 in every scenario before reaching the tested step. The RED run therefore sets the ssh double's `log.noself` hook (GFIX=r10 only, every scenario but `c4self`). The `pwonly` password check is a `dchk`: the R10 bytes send no halt call.
- **Harness:** `run-doubles-r11.sh` `5511f546…` (final).
- **Doubles changed** (final tree digest `aea06595…`, same method as R10's `234988ae`):
  - **ssh double:**
    - the halt call (password on stdin, boot compare, wrong-password and `halt.cut` hooks);
    - the `log show` self-record model;
    - the tag bases `sleep0`/`wake0`/`uwake*`;
    - `display.resleep_s`;
    - `log.noself` (RED only).
  - **Other doubles:**
    - journalctl without `_PID`;
    - the controller double's `halted`;
    - the stand-in's `listeners=`, and its `display.nojournal` `state@K` form.
  - **Guest fixtures:**
    - `pred` (the IOSurfaceRoot kernel line);
    - `rt` (`@BOOTUUID@`);
    - `drv` (+ armgl and the anisette record);
    - `guest-r5/tools` (26);
    - `uwake`;
    - `guest-r10`.

## Reused unchanged

- The inventory and watcher pins, the params draft, and conditions 2–4 of 215548Z.
- R10's C1 marker (re-run inside the full harness).
