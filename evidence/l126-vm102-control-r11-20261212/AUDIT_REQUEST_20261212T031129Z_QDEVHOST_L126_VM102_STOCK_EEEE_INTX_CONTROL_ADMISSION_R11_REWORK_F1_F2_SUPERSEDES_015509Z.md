# AUDIT REQUEST R11 refile (REWORK 020817Z F1, F2; supersedes 015509Z): L126 VM 102 stock-0xeeee INTx control

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-12T03:11:29Z.
- **Supersedes:** `AUDIT_REQUEST_20261212T015509Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R11_C4_HALT_CONSULT_P0_SUPERSEDES_230453Z.md` (sha `662da0bb…`). It was ruled REWORK by `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261212T020817Z_…_R11_…_REWORK.md`.
- **Asked:** ALLOW_RUNTIME for one VM 102 part-1 window, under 215548Z conditions 1–4 and the ruling's retained gates, with the pins below.
  - The two findings are corrected.
  - Everything else is 015509Z's text, unchanged and credited by the ruling: C4, the halt paths, the consultation, the drv armgl rule and anisette exception, H3/H5/H7–H11, P0 and cycle 0, and the window arithmetic.
- **Filed on the targeted pass, as the coordinator decided.** The confirming full doubles run on these final bytes follows as an addendum. **A FAIL there means an immediate addendum and a hold on the GO.**
- **Counters (ruling):** harness 4 (consultation recorded); root-fix 1/4.
- **Preserved at:** qdev-host lane branch `lane/l126-vm102-control-r11-20261212`, commit `3ca84fd250a44af4c614c633842064732cbb5dfa` (first parent `0dca8be5`, the 015509Z head). Pushed and verified with ls-remote. A copy of this request follows in a separate commit.
- **Needed before S0 (coordinator → osxpve):** `guest.pw` at `/root/uvg/l126/guest.pw` (root:root 0600).

## F1: a live Display1 viewer takes the durable panel STOP path

**Monitor** (`l126-mon.py`, `poll_once`).
- On `listeners != 0` at any poll after readiness, the monitor first writes the durable panel latch `$K/PANEL.STOP` (`--panelstop`, the controller's `LATCH`). The write uses the controller's `latch()` line form: `<UTC> L126 arm <ARM> monitor: listeners=N: a Display1 viewer is attached (ruling condition 3); the claim stays held for coordinator recovery`, appended, the line fsynced, then its directory fsynced.
- Only then does it record `MON.STOP`.
- If the write fails, the failure is named in the STOP reason.

```python
        if k["listeners"] != "0":
            why = f"listeners={k['listeners']}: a Display1 viewer is attached (ruling condition 3)"
            try:
                platch(self.a.panelstop, f"L126 arm {self.a.arm} monitor: {why}; the claim stays held for coordinator recovery")
            except OSError as e:
                why += f" (the PANEL.STOP write FAILED: {e})"
            return self.stop(why)
```

**Effect:**
- The sequence's `entry` refuses `exit` (and every work phase) on `PANEL.STOP`, so nothing is submitted:
  - no `ghalt exit`;
  - no controller stop;
  - no release.
- The pinned controller (`e13fa4c1`) refuses every mutating op and `lock-release` while its latch exists. Recovery (`stop-clear`) is the coordinator's.
- The arm's own triage is unchanged: read-only controller ops (`stop-show`, `inventory`, `state 104`), the owned watcher/serial cleanup, and the pending-boot publication. It has no stop or release.
- Every other monitor STOP keeps the ordinary guarded exit.

**Sequence guard (belt and braces).** `entry` also refuses when any arm's `MON.STOP` names a live viewer. This covers a lost `PANEL.STOP` write:

```bash
  local v; v=$(grep -l -s -F 'a Display1 viewer is attached' "$AD"/*/MON.STOP 2>/dev/null | head -n 1)
  [ -z "$v" ] || { [ "$1" = exit ] && [ -d "$PD" ] && xremaining "refused: a live-viewer STOP ($v) takes the panel STOP path"
    echo "REFUSE $PH: a live-viewer STOP in $v ($(head -1 "$v")): the panel STOP path; the claim and evidence stay for coordinator recovery"; exit 3; }
```

**Test `listeners`** (doubles):
- **Setup.** The viewer attaches AFTER `mon.ready`. Before that, `listeners` is unset (0), so the initial absence is clean.
- **Expected:**
  - A1 is a STOP (rc 4).
  - `PANEL.STOP`'s first line names the viewer and is no newer than `MON.STOP`.
  - `exit` refuses (rc 3, `REFUSE exit: … PANEL.STOP exists`).
  - `lock.state` stays `held` and `lock.claim` is kept.
  - After the STOP there are no new controller calls and no new guest calls: no `ssh halt`, no `halt*.txt`.
- **The guard.** With `PANEL.STOP` moved away, `exit` still refuses (rc 3, `a live-viewer STOP in …MON.STOP`), again with nothing submitted.

## F2: cycle 0 re-authenticates the guest boot before any measured action

- **The new step.** Cycle 0 now ends, in every arm, with `step 20 c "$SELF gx rt 0 > $A/c0-rt.txt"`, after the re-sleep watch and before the first `gx uwake 1b` and the first phase mark (`pmark burst`).
- **What it reuses.** `gx rt` is the bounded authenticated round trip already gating each measured wake:
  - the pinned host key;
  - `RT_MAX_MS`;
  - `kern.bootsessionuuid` equal to gx id's authenticated `boot_uuid`, else exit 3, which is a STOP.
- The cycle validation now admits `rt 0`. The DRY shows the step in each arm.

**Test `rtboot` (the boot-drift double, extended).** The guest's running boot is another UUID on the same QEMU/qdev-host stand-in processes.
- Cycle 0's evidence is positive: the `sleep0`/`wake0` OFF/ON reads and journal edges are `ok`, and the re-sleep watch is recorded.
- A1 then STOPs (rc 4) at `gx rt 0` (`is not the arm's authenticated boot`).
- There is no `uwake1b` or `burst1` guest call, and `phases.tsv` has no mark.

**Test `rtboot1`.** H9 at the measured wake is kept. `gx rt 0` passes. A per-call fixture (`guest/at.rt1`, a new ssh-double hook) gives another boot at `gx rt 1`, which is a STOP at wake 1 before the wake capture.

## Pins (condition 1)

| Object | Pin |
|---|---|
| sequence R11 | `83b1dec14f446fd0258d02acc51df290c37844c233247f99f9207a43b363aca4` |
| monitor R11 (`MON_SHA`) | `6c0e392f49cab0d80af7a5c27df7eae48c85c4730665b0ee6bf70fa11f795cc5` |
| S0 call | `673e8da2d326274b82090271a450d21dbc0be2bf6bd2cee5e846edfbc5049549` |
| staging wrapper | `6a9527e81819713e2e617090cb713ebb9931125354c68e1c869bfbb1ad184381` |
| controller, inventory, watcher, params | unchanged: `e13fa4c1…`, `f0bd9745…`, `06d5d2b5…`, `48744824…` |
| `DRY-R11.txt` | `771a4f11b1c96f2dd1a69a56d52ae1d37c16207d09cb0afe1f3d67bba9c01aff` |

- `l126-stage-r11.sh check` passes: `CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA (0278973b9e), INV_SHA, WATCH_SHA as ruled`.
- **`diff` against 015509Z's DRY** shows only:
  - the header;
  - the s0 bound-object line (the monitor pin);
  - the `ENTRY` lines (`or an arm's MON.STOP names a live viewer`);
  - one `gx rt 0` line per arm.
- **The S0 call** differs from 015509Z's only in its `SEQ`/`MON` pins.

## Receipts (lane branch, `tests/`)

- **`RUN-doubles-R11-targeted2.txt`** (`0ae8bea9…`, **58 PASS / 0 FAIL**), on the final bytes, harness `b2489991…`, doubles tree digest `0b226697…`.
  - The final harness `eb35bb2a…` differs from `b2489991…` in one line: in `rtboot`, the green-only precondition (cycle 0's positive evidence) is skipped under `EXPECT=red`, because R10 runs no cycle 0. The green path runs the same check, so this receipt applies to the final harness. The full run on `eb35bb2a…` (the addendum) re-runs every scenario. Scenarios:
  - the two findings: `listeners`, `rtboot`, `rtboot1`;
  - cycle 0's neighbourhood: `green`, `c0nojournal`, `c0nowake`, `resleep`, `bootsleep`, `nojournal`, `nowakeedge`, `repeatasleep`, `sleepshot`.
- **`RUN-doubles-R11-RED3.txt`** (`16cbf7b3…`, **23 PASS / 0 FAIL**, on the final harness `eb35bb2a…`): the R10 bytes (`GFIX=r10`, `log.noself`) on all 16 R11 scenarios, the new ones included. Each R11 defect check fails on R10 as expected:
  - in `listeners`, R10 completes the arm and exits;
  - in `rtboot` and `rtboot1`, R10 has no boot re-read.
- **Native fixtures on the final bytes:**
  - `RUN-c4-fixture-R11.txt` 32/0;
  - `RUN-mon-fixture-R11.txt` 30/0;
  - `RUN-s0-gate-R11.txt` 12/0.
- **Credited by the ruling and reused at their identities:**
  - the 186/6 full run (`941548af…`);
  - the 12/0 targeted run (`2558c8d7…`);
  - R10 RED 17/0 (`863ac73b…`).
- **Confirming full run on these bytes:** in progress; it follows as an addendum.

## Retained (ruling "Evidence and retained gates")

- The live L117 R5o settings witness and both handoffs are reconciled before GO.
- A1 discharges `restart-20261211T224738Z-1540846` (pre-stop `18D28B29-3585-4DB7-9C85-25FFEB9792F6`) and `restart-20261211T232036Z-1580110` (pre-stop `C871A1E5-DB37-48FF-B546-6E3DDF9F0EFB`). The discharge needs `hardstop=yes`, the raw disk-log gate, and the recovery receipt read back in both handoffs.
- These are preserved:
  - the stopped-and-released tuple;
  - the viewer absence checks;
  - 104 ownership and 103 isolation;
  - the four-arm order;
  - the 10,500 s window and the filed reserves;
  - the guarded restoration.
- **The coordinator** places `guest.pw` and shreds it at exit. sudo stdin custody is kept.
- **P0's live checks:** P0 still needs the real VM 102 kmutil records and the IOSurfaceRoot control. These remain unverified:
  - the Graft system-extension inventory;
  - VM 102 log persistence;
  - errlog timing.
- **The 600-raise gate** stays. Sleep rows below it are unscored, so part-1 credit is partial, and C3 is INCONCLUSIVE with fewer than three common eligible phases.
- **Named limits:**
  - H10 qualifies visual evidence;
  - an empty serial capture gives no panic coverage.
