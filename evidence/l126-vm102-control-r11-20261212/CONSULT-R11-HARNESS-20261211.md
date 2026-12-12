# L126 R11 harness consultation (read-only, fresh reviewer), 2026-12-11/12

Scope: the R10 sequence `r10/l126-seq.sh` (sha256 415b4dd3…, the "seq") and the monitor `l126-mon.py`
(sha256 57a8282d…, the "mon"). I looked for every guest-facing and stand-facing check that is likely to fail on the
real VM 102 stand or guest even though the R10 doubles (`tests/doubles`, `guest`, `guest-r4`, `guest-r5` and
`guest-r6` layers) pass. I used only files on this host: no edits, no stand or ssh contact, no builds, and nothing
from `tests/doubles-r11/` or `tests/r11w/`.

This consultation follows the four measurement-harness negatives: the staging miss; R9 A1 C1 (the one-shot
"irq: the client now triggers intx" marker); R10 A1 C4 (the tboot self-match); and the ACPI timeout that turns
every stop into a hard stop.

Terms used below:
- gssh: the seq's guest ssh wrapper. It frames the guest output with `L126-BEGIN`/`L126-END` and requires guest rc 0.
- gx: the seq's guest-action dispatcher.
- G_*: the fixed guest command strings.
- tboot / tfinal: the boot-wide "Host command timeout" queries. C4 is credited from them.
- logcount: the mon's line counter for log bodies.
- STOP: a latched sequence stop. Before workload or during an arm, a STOP ends the window and leads to the exit.
- Ranking: likelihood on the real stand × cost. A STOP that burns a window ranks highest.

## Why the doubles miss this whole class

The ssh double never runs the guest command. It matches the gssh tag and returns a fixture body. So no
command-text, predicate, exit-code, zsh, or guest-behaviour error can turn a double RED. Each guest parser is only
as good as its fixture.

Of the guest fixtures, only these are real records:
- `guest-r5/disklog` (L117's real A1 body);
- the L117-shaped `dset`;
- after R10, the shapes of `tboot` and `id`/`gstate`.

`drv`, `irqgfx`, `irqmap`, `pred`, `errlog`, `wsrep`, `burst`, `sleep`, `wake` and `rt` are invented or empty.

The real guest shell is zsh: the real tboot body shows `parent: 1064 (zsh)`. I checked every G_* string for zsh
hazards: an unmatched unquoted glob is an error under zsh, zsh does no word splitting, and a word that starts with
`=` is expanded. I found none.

## Ranked findings (11)

| # | Finding | Where | Likelihood | Cost if it fires |
|---|---|---|---|---|
| H1 | C4 self-match in BOTH tboot and tfinal | seq 226, 714-715, 729-731; mon 1721 | certain (observed) | STOP before workload (R10 A1); tfinal would STOP every arm at its end |
| H2 | `drv` bridge regex also matches VM 102's GL kext `dev.uniqvgpu.armgl` | mon 159, 1553, 1563-1564; seq 201, 720, 1100 | likely | STOP in A1 before workload |
| H3 | Cycle 2's display-ON gates depend on no re-sleep after wake 1; the forced sleep has never run on this guest | seq 1108 and 1117 (c=2), 1119-1126; comment 25-26; mon 1877 | moderate | STOP in A1 about 20 min in (window) |
| H4 | Every arm transition and the exit is a hard stop (ACPI always times out) | seq 1022-1024 (arm restart), 1220-1223 (exit) | certain | about 70 s more per transition; 4 obligations per window; risk of an unreviewed APFS class STOP at the next arm's disklog |
| H5 | The `pred` positive control rests on an unverified, probably one-shot, kernel line | seq 215-218, 727, 1104 | low to moderate | STOP before workload |
| H6 | The sleep phases probably fall under MIN_N=600 raises | mon 104, 327-328, 884-897 | moderate | not a STOP: C2a INCOMPLETE and part-1 credit "partial" in every arm |
| H7 | `errlog` is an unbounded whole-boot error/fault dump inside a 150 s ssh cap | seq 228-231, 732, 1145 | low to moderate | STOP of a completed arm at its end |
| H8 | The live Display1 listener count is polled but never gated; the absence record is one snapshot | mon 511-588 (poll_once); window-r10 `absence-A1.txt` | low | corrupted sleep evidence (an exit 9 STOP or wrong steady state) |
| H9 | A mid-arm guest panic or reboot is caught only at tfinal; the serial log is empty but the score claims serial panic coverage | seq 333 (G_RT), 1047; mon 873-874 | low | a wasted arm (detected at its end) |
| H10 | The shot gate trusts ppm2png, not the screendump reply (kd-ctl-shot exits 0 on "err scanout off") | seq 1118, 1126, 1137; controller 086b140a 995-999 | very low | a false exit 9 at the sleep check, or a stale image counted as fresh |
| H11 | The tool digest misses tools that G_DSET runs | seq 204 vs 254; mon 162-169 | none (coverage gap) | not a STOP |

---

### H1. C4 self-match: tboot and tfinal share one unfiltered predicate (certain)

**Where.**
- seq 220-227 `G_TFINAL`. Line 226: `--predicate 'eventMessage CONTAINS "Host command timeout"'`, with no process filter.
- tboot uses it at seq 714-715 and tfinal at seq 729-731.
- The mon's logcount counts the text anywhere in the line (mon 1719-1721: `rx.search(x)` over every line after the
  header).

**Real input.** `window-r10-20261211/a1-arch/g/tboot.body`, line 3:
```
2026-12-12 01:18:41.927 Df log[1065:2847] [com.apple.log:] log run noninteractively, parent: 1064 (zsh), args: '/usr/bin/log' 'show' '--style' 'compact' '--start' '2026-12-12 01:12:35' '--predicate' 'eventMessage CONTAINS "Host command timeout"'
```
The result was `c4-boot.json` with `matches 1`, and the window STOPPED.

tfinal runs the same text later in the same boot. It would see two self lines: tboot's invocation and its own. So
a fix that touches only the tboot branch, or the tboot fixture, still STOPs every arm at tfinal (seq 1146), after
all the workload. Both share G_TFINAL, so the predicate fix covers both.

**Why the doubles miss it.** The `guest-r4`/`guest-r6` tboot and tfinal fixtures are header-only. The double cannot
emit the log tool's self line.

**Producer (reference).** Stock `com.apple.iokit.AppleParavirtIOSurface` 25G83,
`IOSurfaceParavirtMapperDevice::do_host_mapping_gated` @0xfffffe0008502530 (decompile
`…/20261128-arm64e-25G83/ghidra_output/…/guest_kext_AppleParavirtIOSurface_25G83_kc_arm64e/functions/0xfffffe0008502530_…c:109-111`).
It logs `"%s: IOSurfaceParavirtMapperDevice: Host command timeout (command=0x%x, …)"` through `os_log` at type
0x10 (error) from a kext. That is process `kernel`; compare the real kext line shape `Df kernel[0:2c7] (apfs) …` in
L117's real disk-log body.

**Minimal fix (keeps C4 fail-closed).**
1. G_TFINAL line 226: `--predicate 'process == "kernel" AND eventMessage CONTAINS "Host command timeout"'`. This is
   the same producer form `pred` and `disk` already use.
2. In logcount, count a match only on a compact-format entry whose process column is `kernel`. Use the regex
   `^\d{4}-\d\d-\d\d [\d:.]+ +\S+ +kernel\[\d+:[0-9a-f]+\] `. Fail closed on any body line that is neither the
   header nor a parseable compact entry, so that a reshaped body cannot hide a match.

Both changes are needed. (1) keeps the self line out of the body. (2) makes the count reference-exact, and it is
what a real-record test can exercise.

**RED/GREEN test.** Fixture: the real `a1-arch/g/tboot.body` (GNOW line, header, self line) with `guest-id.json`
from the same directory.
- Current `logcount --gnow … --pat 'Host command timeout' --max 0` → `1 line(s) match` → FAIL. That is RED, a false
  C4 STOP.
- Fixed → 0 matches → ok. That is GREEN.
- Fail-closed companion, RED-proof in both versions: the same body plus one kernel entry
  `2026-12-12 01:20:00.000 E  kernel[0:1f3] (AppleParavirtIOSurface) IOSurfaceParavirtMapperDevice: Host command timeout (command=0x1, mapping_id=2, timeout=5 seconds)`
  → 1 match → FAIL in both.
- tfinal case: a body with two self lines (tboot's and tfinal's args) → current FAIL, fixed ok.

---

### H2. `drv` rejects any "uniqvgpu" line, but VM 102 loads `dev.uniqvgpu.armgl` (likely)

**Where.**
- mon 159: `BRIDGE_RE = re.compile(r"uniq-?vgpu|virgl", re.I)`.
- mon 1553: every body line is tested.
- mon 1563-1564: any hit fails with "a uniq-vgpu/virgl bundle is loaded".
- seq 201: `G_DRV='/usr/bin/kmutil showloaded --list-only 2>&1'`. Note that stderr is merged into the same body.
- seq 1100: the `drv` step in the arm.

**Real input (configuration records; no real VM 102 kmutil body exists).**
- VM 102's bootloader config (L117 S0 copy) `/srv/project/_l117_receipts/icons-r4-s0-20261209T2216Z/esp-config.plist`.
  Lines 199-207 add `UniqVGPUArmGL.kext`, comment "GL-ARM64: UniqVGPUArmGL (dev.uniqvgpu.armgl) …", with `Enabled`
  true. Lines 110-114 add the `/arm-io/uvg-gl` node it binds to.
- L126's own 07:22Z note (`requests/AUDIT_REQUEST_20261211T072204Z_APPLEVIRGL_L126_BRIDGE_INTX_EDGE_CLIENTS_MERGE_HOLD.md`,
  "VM 102" paragraph) lists three VM 102 nodes, including `/arm-io/uvg-gl`, all with `interrupts = <0x25 0x1>`.
- qdev-host's XNU model (`pvg_intx_xnu_model_test.c`, header) counts "uniq-vgpu-gl" as the third consumer of SPI
  0x25.
- The bundle id string as it appears in an AuxKC listing: `vm104-serial.log:29`
  `AuxKC: kext dev.uniqvgpu.armgl …`.
- "No bridge kext" in the admission (084651Z l.41) means `dev.uniqvgpu.armbridge`, which is indeed absent. The
  regex also catches the GL kext, which the stand config enables.

**Why the doubles miss it.** The `guest/drv` fixture is invented: three lines (kpi.bsd plus the two stock bundles),
with no AuxKC kexts.

**Minimal fix.** A ruling-level choice. Both options keep the gate fail-closed.
- **(a) The admitted F5 tuple includes the GL consumer** (it does in the 07:22Z note and the XNU model). Replace the
  pattern with exact identities:
  - fail on `dev.uniqvgpu.armbridge` and on any bundle whose name matches `virgl`;
  - require `dev.uniqvgpu.armgl` exactly once, as a real KMUTIL_RE record with a UUID;
  - pin its UUID at A1 with the stock UUIDs (the same `guest-drv.pin`);
  - any other `uniq` bundle fails.

  Apply the match to the parsed name column of KMUTIL_RE records only, not to every line, because `2>&1` puts kmutil
  warnings in the body.
- **(b) The control must exclude the GL kext.** That is a stand change (VM 102 ESP config, owner/coordinator) that
  also changes the shared-INTID consumer set. It must be pinned at S0, and it changes the experiment.

(a) is the smaller, reference-consistent change.

**RED/GREEN test.** Fixture: the current `guest/drv` body plus one line in the real kmutil record shape, using the
real bundle id:
```
  175    0 0xfffffe000a120000 0x4000     0x4000     dev.uniqvgpu.armgl (1) 11111111-2222-3333-4444-555555555555 <94 7 6 3 1>
```
- Current `drv` → "a uniq-vgpu/virgl bundle is loaded" → RED.
- Fix (a) → ok, with the armgl UUID pinned → GREEN.
- Negatives under (a): an `armbridge` line → FAIL; two armgl lines → FAIL; a UUID that differs from the A1 pin in a
  later arm → FAIL.

Before R11, the coordinator should replace the invented fixture with a real body (see "Cheapest de-risking" below).

---

### H3. Cycle 2 assumes the display stays on after wake 1; the forced sleep has never run on this guest (moderate)

**Where.**
- seq 1108: `frame --expect on` before `burst$c`.
- seq 1117: `frame --expect on` before `pre-sleep$c`.
- For c=2, both run more than 60 s after wake 1: after wake, rt, the wake shot, wsrep and the 60 s postwake.
- The header comment at seq 25-26 says "(On the owner's settings the display stays on and unlocked until the forced
  sleep; these gates do not depend on that.)" The c=2 ON gates do depend on it.
- The mon's own `dedge` docstring (mon 1877) states the opposite expectation: "the listener-free display re-sleeps
  ~30 s after a wake". seq 1136 says "the woken display shows the lock screen".

**Real input.**
- L117 R5m A1 (`/srv/project/_l117_receipts/icons-r5m-window-20261211/review-A1.txt:9`): "Re-sleep … display 0
  asleep (front 1) … 30.2 s after the cold wake's awake line". Line 10 of the same file: every frame shows the lock
  screen.
- R5o (settings applied: displaysleep 0, idleTime 0, `sysadminctl -screenLock off`) was measured only from boot to
  the first wake: `icons-r5o-window-20261211/w3-a1.out:35`, `state=[never asleep]`, with a caffeinate hold running.
  No forced sleep followed by a hold-free wake has run under the R5o settings.
- No L117 window ever ran `pmset displaysleepnow`: `l117-icons-arm.sh` has no such call.

So G_SLEEP (seq 243) and the 10 s OFF bound (`SLEEP_WAIT_S`, seq 1120-1126) are also unexercised on this guest.

`gx dset` cannot rule this out. It reads displaysleep, idleTime and the boot-time lock state. It does not read the
screen-lock-after-sleep setting, because that needs the password.

**Why the doubles miss it.** The frame and edge doubles return ON or OFF by fixture. No fixture has an off edge
after a wake.

**Minimal fix.** No gate is weakened. Pick one, by evidence first:
1. **Discriminate before R11 (preferred).** Run one bounded read-only discriminator on the running VM 102 under the
   R5o settings, in the style of L117's `dwd.sh` (`icons-r5l-window-20261211/display-wake-discriminator.txt`):
   - `pmset displaysleepnow`;
   - require endpoint OFF and an asleep edge within 10 s;
   - after 20 s, `caffeinate -u -t 5`;
   - poll `frame` every 5 s for 120 s with no hold.

   This takes about 3 min. If the display stays on, R10's cycle 2 is valid as written: record the receipt and change
   the comment at seq 25-26. If it re-sleeps, use option 2.
2. **If it re-sleeps.** Make the post-wake behaviour part of the protocol in both cycles and both packages
   symmetrically:
   - either restore a recorded wake before each burst (R7's `gx dwake`, which the R8 ruling removed, so this needs a
     ruling);
   - or hold the display with `caffeinate -d -u -t N` through postwake and burst, ending before the next forced
     sleep, as L117 R5n's wake hold did.

   In addition, record `IOConsoleLocked` right after each wake capture, with the existing `dset` reader. A cycle-2
   failure is then attributed to a lock-screen wake instead of being an unexplained ON-gate STOP.

**RED/GREEN test.** Double timeline taken from the real R5m record: after the wake-1 awake edge, `display.tsv` gets
an `off` edge 30.2 s later, and the frame double answers `ok <seq> off` from then on.
- Current seq → STOP at `burst2-pre-frame` (rc ≠ 0, arm A1 not completed) → RED.
- Option 2 → cycle 2 completes with the recorded wake or hold, and both packages' arms carry the same receipts →
  GREEN.
- Option 1 has no code test. Its receipt is the discriminator record.

---

### H4. Every arm transition and the exit hard-stops VM 102 (certain): port the in-guest halt

**Where.**
- seq 1022-1024: the arm restart of a running boot (B1, A2, B2) goes through the controller's ACPI → `qm stop` path.
- seq 1220-1223: the exit's guarded stop.

**Real input.** `window-r10-20261211/stop-handoff-exit.txt` records:
- `qm shutdown 102 --timeout 90: rc=255 after 90 s [VM quit/powerdown failed - got timeout]`;
- `restart stopped: VM 102 stopped in 95 s`;
- the outcome: a hard stop and a new pending RID.

R9 ended the same way.

**Cost.**
- About 95 s for each of the three transitions and the exit.
- Four pending boot-check obligations per window.
- Each B1/A2/B2 boot must take the disklog with `--hardstop yes`. A hard stop right after Finder bursts and log
  reads can surface an APFS class outside the reviewed VM 102 list, which is a STOP at that arm's disklog
  (seq 1078).

**Why the doubles miss it.** The qm double answers the ACPI request on cue.

**Fix.** Port L117's iso-halt; see the section "In-guest halt" below. Real record: 9 of 9 real iso-halts were CLEAN,
stopping 6-14 s after the request. Examples:
- `icons-r5o-window-20261211/w4-b1.out:13` (A1 arm);
- `…/w7-exit.out:21` (B1 exit);
- `icons-r5m-window-20261211/w7-exit.out:14`.

The next restart then took the stopped branch: `icons-r5o-window-20261211/b1-stop-triage.txt:50-56`,
"stop record: [not submitted] / hard-stop: no / ACPI request: none".

**RED/GREEN test.** In the doubles, add a qm double whose `shutdown --timeout 90` returns rc 255 after the timeout,
as on the real stand.
- Current seq: every B1/A2/B2 join and the exit join have `hard-stop: yes`, and the final handoff carries 4 RIDs
  (RED for "no obligation from a clean run").
- With the halt: a guest double that accepts the scheduled halt, plus a qm double that reports `stopped`, give joins
  with `stop record: [not submitted]`, `hard-stop: no`, and the exit handoff "no hard-stop obligation is pending"
  (GREEN).
- Fallback case: the halt is not confirmed, so the ACPI path runs unchanged and records `hard-stop: yes`. Same as
  today.

---

### H5. The `pred` positive control rests on an unverified, probably one-shot, kernel line (low to moderate)

**Where.**
- seq 215-218 `G_PRED`: `process == "kernel" AND eventMessage CONTAINS[c] "paravirt"`, default level and above.
- seq 727: `logcount --pat paravirt --icase --min 1`.
- seq 1104: a STOP before workload.

**Evidence.**
- The stock GPU kext logs only through `_APVLog` (subsystem `com.apple.gpusw.AppleParavirtGPU`). All 252 call sites
  are type 0x10 on failure or allocation paths; for example `"%s(%s%u): paravirtDisplayPrefs"` fires on a failed
  allocation (decompile `guest_kext_AppleParavirtGPUIOGPUFamily_25G83_kc_arm64e/all_decompiled.c:13001-13007`).
- The stock IOSurface kext logs only assertions and the timeout.
- So a healthy boot emits no "paravirt" text from the stock drivers.
- The only healthy-boot kernel producer I found is IOSurfaceRoot's one-shot
  `IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface %p`. It is present in the 25G83 kernelcache and the
  BootKC, and seen once per boot on VM 104's serial log (`vm104-serial.log:251`).
- No VM 102 record shows it in `log show`. The fixture line "AppleParavirtGPU::start: device 0xeeee" is invented.

**Why the doubles miss it.** The fixture is invented.

**Minimal fix.** No weakening. Bind the positive control to a named, proven producer: the IOSurfaceRoot line, as
the exact text with `process == "kernel"`, `--min 1`. After H1, this proves that the same kernel predicate form
returns this boot's kernel lines. Prove the producer once, from a real `pred` body on VM 102 (see "Cheapest
de-risking"). If it is absent, choose another per-boot kernel producer that a real record proves, before R11.

**RED/GREEN test.** This needs one real VM 102 `pred` body.
- Until then: fixture A uses the real compact kernel shape with the kernelcache text,
  `… Df kernel[0:1a2] (IOSurface) IOSurfaceRoot using IOSurfaceRootParavirtMapperInterface 0x…` → ok in both
  versions.
- Fixture B is a header-only body, which is the expected healthy boot if IOSurfaceRoot's line is not persisted →
  FAIL in both.

The finding is the unproven premise, not the parser.

---

### H6. The sleep phases are probably invalid by construction (moderate; credit, not STOP)

**Where.**
- mon 104 `MIN_N = 600`; mon 327-328 marks a window invalid when `dN < 600`.
- An invalid phase makes `c2a` "INCOMPLETE" and `part1_credit` "partial" (mon 884-897).
- The sleep phases are 110 s each (seq 150 `PH_SLEEP`), so they need at least 5.5 raises/s while scanout is disabled.

**Real input.** `window-r10-20261211/a1-arch/samples.tsv` gives 65.6 raises/s at idle with the display on. The
cadence of about 60/s matches the refresh rate. In `polls.tsv`, frames rise by only about 2.4/s, so most raises are
display-timed. While the display is asleep, the plugin disables scanout (`display 0 asleep … scanout disabled until
the wake`), so the raise rate is expected to fall sharply. No timed record of the sleeping rate exists: L117's
`probe-journal.txt` is `-o cat`, without times.

**Why the doubles miss it.** The doubles' green asserts "A1 all eight phases valid" on synthetic sleep-phase
samples.

**Fix.** A ruling decision before the window, not a code change: state whether the sleep phases must be scored.
- If yes, a scorable rate needs a duration-based validity rule for sleep phases, set from a real sleeping-rate
  measurement. The H3 discriminator can record `stats irqs` every 5 s.
- If no, name sleep phases as outside part-1 acceptance explicitly, so that a structurally low rate does not make
  every arm "partial".

**Test.** Run `score` on the real idle `samples.tsv`/`polls.tsv` for the on-phases, plus a sleep phase whose samples
carry dN < 600.
- Today: part-1 "partial" (RED for "a clean run can earn full credit").
- After the ruling's rule: full credit, or an explicit exclusion (GREEN).

---

### H7. `errlog` is an unbounded whole-boot dump inside a 150 s cap (low to moderate)

**Where.**
- seq 228-231: `messageType == error OR messageType == fault` since boot, with no `--end`.
- seq 732: gssh 150 s.
- seq 1145: step 180, at the end of the arm.

The result is "recorded, not judged" (mon 1772-1787). A slow read still fails gssh and STOPs an otherwise complete
arm.

**Real input.** None for this predicate on VM 102. For scale:
- R10's tboot, a whole-boot read about 6 min after boot with a no-match predicate, took 3532 ms (`status.log`).
- L117's loginwindow-only query returned 3,670 lines in about 10 min (`lockdiag-A1…payload`, section 10).

An arm runs about 25 min, with two Finder bursts and two display transitions.

**Fix.**
- Bound the interval explicitly: `--end` at the guest clock of the same call, like G_DISK.
- Record the ssh time.
- Set the cap from one real measurement. The de-risking read below gives it.

This keeps fail-closed while making the collection deterministic.

**Test.** A double that delays the errlog reply past 144 s (150 minus KG 6) gives a STOP today. With the measured
cap and `--end` it passes. The real measurement is the receipt.

---

### H8. The live Display1 listener count is polled but never gated (low)

**Where.** mon 526-545 parse every `stats` line. The line carries `listeners=` (real `polls.tsv`: `listeners=0
attached=1`), but poll_once never checks it.

The viewer-absence condition (ruling condition 3) depends on `window-r10-20261211/absence-A1.txt`, a single
coordinator snapshot taken 13 s after boot. Its journal section ends `== end rc=1` with no explicit count: rc 1 means
"grep found nothing" only if the collection itself succeeded.

**Source.** qdev-host ea1ad23 `qdev-host.c:2321,2328`: `listeners=%u` is `listeners->len`, the Display1 listeners.
Controller screendumps are separate (`ctl_shots_pending()`, `qdev-host.c:861`), so a shot does not raise the count.

**Fix.** Make it a monitor STOP on the panel path when `listeners` ≠ 0 at any poll after readiness. For the
coordinator's record, print explicit counts and the collection rc separately.

**RED/GREEN test.** Fixture: the real first row of `a1-arch/polls.tsv`.
- As is → no STOP in either version.
- With `listeners=0` changed to `listeners=1` → current: no STOP (RED); fixed: the panel STOP (GREEN).

---

### H9. A mid-arm guest panic or reboot is caught only at tfinal; serial panic coverage is claimed but empty (low)

**Where.**
- seq 1047: the serial capture.
- mon 873-874: the score says "serial console capture (… panic text is a monitor STOP)".
- seq 333: `G_RT='/usr/bin/true'`.

**Real input.** `window-r10-20261211/a1-arch/serial.log` is 0 bytes for the whole of A1. VM 102's macOS writes
nothing to serial, so the panic regex can never fire.

A guest panic auto-reboots inside the same QEMU process, so the PID checks do not fire either. The first check that
binds the boot is tfinal's BOOTUUID test, at the end of the arm.

**Fix.**
- G_RT: `/usr/sbin/sysctl -n kern.bootsessionuuid`. The rt step then requires the arm's `guest-id.json` UUID (fail
  closed). A reboot is then caught at the next wake, not at the end of the arm.
- When `serial.log` is still empty at MON.END, the score reports panic telemetry as "unavailable (serial empty)".

**RED/GREEN test.** An rt double that returns a UUID other than guest-id's: current passes (RED), fixed STOP (GREEN).
Real fixture for the text: the 0-byte `a1-arch/serial.log` with `own-serial` present → the current score claims
coverage (RED), the fixed score says unavailable (GREEN).

---

### H10. The shot gate trusts ppm2png, not the screendump reply (very low)

**Where.**
- Controller 086b140a, l.995-999: `bounded 70 kd-ctl-shot.py …; r1`, then `bounded 120 kd-ppm2png.py "$P" …; r2;
  rm -f "$P"`. Success means `r1 = 0 && r2 = 0`.
- seq 1118, 1126 and 1137 use it.

**Real input.** `icons-r5l-window-20261211/display-wake-discriminator.txt`: "ctl rc=0 png rc=1" with
`1797011269.9959 1797011270.9966 err scanout off`. kd-ctl-shot exits 0 on a refused screendump. Only the missing PPM
makes the shot fail.

A stale `/var/lib/qdev-host/l125-<tag>.ppm` (the tags repeat across windows, for example `A1-sleep1`) would be
converted into a fresh PNG:
- at the sleep check, that is a false exit 9;
- at the wake, a stale image is credited as fresh.

The `rm -f` makes this rare.

**Fix (seq side; the controller stays pinned).** After `$C shot`, also require that the last line of
`$K/shot-$T.out` from kd-ctl-shot matches `^\S+\t\S+\tok [0-9]+ [0-9]+x[0-9]+$`. At the sleep check, an
`err scanout off` reply is positive OFF evidence.

**Test.** Fixture: the real `shot-dwd-before-B1.out` lines plus a pre-placed stale PPM. Current: exit 9 (RED).
Fixed: OFF, no exit 9 (GREEN).

---

### H11. The tool digest misses tools G_DSET runs (coverage gap; no STOP)

**Where.** seq 204 `G_TOOLS` and mon 162-169 `GUEST_TOOLS` (22 tools). G_DSET (seq 254) also runs
`/usr/bin/defaults`, `/usr/bin/head` and `/usr/bin/cut`, and the digest itself runs `/usr/bin/shasum`. None of these
is digested or pinned across arms.

**Fix.** Add the four tools to both lists.

**Test.** A tools body with 26 entries: the current mon fails ("not the exact set", RED); the fixed mon passes
(GREEN).

---

## Checked against real records: no finding

| Check | Evidence |
|---|---|
| `keyseen`/`khcheck` | The real keyscan has a comment line plus the key line; handled in R10 |
| `gx id` | Real `id.body`; tab-indented ether lines; 213 ms |
| `gid_check` | qm config net0 regex and ip neigh: R10 pass |
| `gstate` (boot/exit) | Real `gstate-exit` body; skew 0; 409 ms |
| `dset` and lockstate | L117's real R5o body (`w2s-a0-settings.out`, `a1-review-evidence.txt`); byte-identical parser |
| `disklog` | L117's real bodies (16 lines, 5 classes); its predicate is process-qualified, so no self-match |
| Time zone and clock | `date -r EPOCH` gives local time, and `log show --start` and `find -newermt` read local time: consistent (R10 tboot covered the boot); `pngok --since` truncates down, so there is no off-by-one |
| zsh | No unquoted globs; no reliance on word splitting; `$?` after a command substitution means the same in zsh |
| Wake | `caffeinate -u -t 5` woke the display 125 ms after the call (L117 R5l dwd); the awake line matches DISP_RE (mon 121) |
| Finder burst over ssh | L117 M5 ran Finder osascript over gssh; the perl alarm bounds it in the guest |
| ioreg `irqs` | Arm64 personalities: `AppleParavirtGPU` on `AppleARMIODevice` (nameMatch `paravirtualizedgraphics,gpu`) and `IOSurfaceParavirtMapperDevice` (`paravirtualizedgraphics,iosurface`); DT `interrupts=<0x25 0x1>` gives `<2500000001000000>`. Consistent, but unverified on a real body: replace the fixture after the de-risking read |
| `wsrep` | dima is admin (L117's `sudo -S` halt works), so `/Library/Logs/DiagnosticReports` is readable; find's stderr goes to `.err`, not the body |
| C1/c1chk, jcollect, ready, argv, tuple | R10 A1 real pass (`c1-route.n` init=1 raise=997; 3,766-line boot journal) |
| Monitor polls, endpoint, stats tokens | 15 real polls with no false STOP; `frame` replies match qdev-host ea1ad23 l.1510-1535 |
| Watcher heartbeat | `HB_MAX_AGE_S` 90 against real heartbeats 60.15 s apart under CPUQuota 10%: about 30 s of margin |
| Budget | Real restart 253 s; each transition about 350 s with ACPI. B2 starts with about 5.5 ks left against the 4,380 s it requires. With the halt, the margin grows |
| `pending`/`pubpend` | Multiple RIDs and the "no hard-stop obligation is pending" phrase are handled (mon 2070-2121, seq 857-894) |

## Cheapest de-risking before R11

H2, H5, H7, the ioreg fixture and part of H3 are all "invented fixture" risks. One bounded read-only preflight on
the running VM 102 (package A, standing approval, coordinator-run, no workload) turns them into real fixtures and a
measured cap:
- run every evidence-level G_* command as the seq sends it: keyseen, id, drv, irqgfx, irqmap, tools, `pred`, dset,
  tboot (with the H1 fix), errlog (timed) and wsrep;
- run the H3/H6 discriminator: displaysleepnow, then caffeinate, then 120 s of `frame` and `stats`;
- end with the in-guest halt.

It costs about 253 s of boot plus about 6 min. Without it, any one of these costs a full window. Copy the bodies
into the doubles as the real fixtures for the R11 RED/GREEN set.

## In-guest halt for L126 (port of L117 iso-halt)

Source: `/srv/project/_l117_products/icons-ab/l117-icons-arm.sh` (f0161fb6), `iso-halt` lines 904-965.

### Minimum requirements

1. **Controller rebind.** The `halted EPOCH` op (an observation-only re-stage of 102 to "absent") exists only in
   controller e13fa4c1, AppleVirgl main 0278973b. That is a fast-forward child of 36e3bb49 that adds 5 files
   (`_l117_receipts/COORD-INTEGRATION-APPLEVIRGL-L117-STAND-102-HALTED-0278973b-20261211.txt`). The 086b140a
   controller pinned by L126 has no `halted)` op. R11 must re-pin the controller (and `CTL_SHA`) to e13fa4c1 and
   re-verify the inventory and watcher pins in that tree.
2. **Password custody.** The halt needs `sudo -S` with the guest password on stdin. The seq header says it "reads no
   guest password" and gssh feeds `/dev/null` (seq 677-680). R11 needs:
   - a root-owned 0600 password file, checked as `stat -c '%a %U'` = `600 root`;
   - a gssh variant that takes that file as stdin;
   - the password never printed;
   - a coordinator statement that L126 may use L117's custody.
3. **Boot identity in the same call.** The guest command prints `pre bootuuid=$(sysctl -n kern.bootsessionuuid)`.
   It schedules `nohup sh -c "sleep 3; /sbin/shutdown -h now"` only if the UUID equals this arm's BOOT PASS UUID
   (seq `bootok`; for exit mode, the gstate-exit UUID). Otherwise it prints `pre FAILED` and schedules nothing. Just
   before the password-bearing call, an ed25519 key scan must equal the window known_hosts.
4. **Order.**
   - Arm transition: `gx gstate pre` (on the previous arm's boot) → halt → wait `qm status` = stopped (at most
     HALT_S, 120 s) → settle: `102-gpu0r` MainPID 0 and qmeventd's "Finished cleanup for 102" since the request (at
     most SETTLE_S, 60 s) → `ctl halted EPOCH` → the existing restart. The restart then takes its stopped branch, and
     the rstep join reads `stop record: [not submitted]` and `hard-stop: no`. R10's join already handles that branch
     (seq 802 and 830).
   - Exit: `gx gstate exit-…` → halt in exit mode → the guarded `restart stopped` (already stopped, so not submitted)
     → `pubpend` writes "no hard-stop obligation is pending".
   - The monitor and watcher must be ended first (MON.END, watcher DISARMED). The watcher's "VM exited" path must
     not fire a snapshot during the halt.
5. **Outcomes, as in L117.**
   - CLEAN: stopped, settled, re-staged.
   - FALLBACK (recorded, rc 0): nothing scheduled, not stopped within HALT_S, key scan failed, or exit-mode errors.
     The controller's ACPI → `qm stop` path then runs unchanged, with hard stop yes.
   - STOP: a stopped VM that cannot be re-staged, or in arm mode a running boot that is not the checked one.
6. **Disklog qualification.** After a CLEAN halt, the next arm's disklog runs with `--hardstop no`. A reload class
   is then a real finding, not an expected one.

### Real-guest failure modes and their mitigations

| Failure mode | Result | Mitigation |
|---|---|---|
| Wrong password, or the password has changed | The reply is complete but lacks `op halt-scheduled rc=0`. L117 still waits the full 120 s before FALLBACK | When the reply is complete and lacks the line, fall back at once; wait HALT_S only when the reply is scheduled or cut |
| The reply is cut before END: the 3 s delay against ssh latency (R10's tboot took 3.5 s round trip) | Today's gssh returns rc 3 and the step would triage | The halt step must treat a cut reply as "unconfirmed" and continue to the stop wait, as L117 does (`RP=…unconfirmed`) |
| Shutdown stalls: an app blocks, or the console session is busy after a Finder burst | 120 s, then FALLBACK and the ACPI path's 90 s | Bounded at about 215 s in the worst case. Real: 9/9 CLEAN in 6-14 s, including runs right after L117 workloads |
| `-no-shutdown` or qmeventd cleanup missing | Stopped but not settled: STOP (cannot be re-staged) | Coordinator recovery; never observed in 9 halts |
| `halted` refused (stale stage, wrong controller) | STOP | Requirement 1: verify that op's presence in the staged controller at S0 |
| The guest host key differs | Nothing is sent; STOP in an arm, FALLBACK at exit | The existing known_hosts pin |
| The guest is unresponsive (hang) | The key scan fails, then FALLBACK | That is the case the controller's stop path is for |

### Benefit

About 70-85 s saved per transition (95 s against 10-20 s). No pending obligation per transition or at the exit. The
APFS reload-class STOP risk in B1, A2 and B2 is removed (H4). The window budget margin grows.

## Suggested R11 contents, in priority order

1. H1: the predicate plus the producer-qualified count, covering both tboot and tfinal.
2. H2: an exact bundle identity rule, or a stand decision.
3. The in-guest halt (H4), with the controller re-pin to e13fa4c1 and password custody.
4. The de-risking preflight, which closes the H3/H5/H6/H7 unknowns and supplies the real fixtures.

Then, by its result: the H3 option, the H5 producer and the H6 ruling. Also the cheap fail-closed additions: H8
(listeners), H9 (rt boot UUID), H10 (reply check) and H11 (tool list).
