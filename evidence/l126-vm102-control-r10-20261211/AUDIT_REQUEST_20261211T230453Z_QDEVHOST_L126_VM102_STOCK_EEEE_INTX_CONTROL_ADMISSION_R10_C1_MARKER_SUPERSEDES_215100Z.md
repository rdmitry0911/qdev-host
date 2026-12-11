# AUDIT REQUEST R10 (supersedes R9 215100Z): L126 VM 102 stock-0xeeee INTx control — C1 route marker after the R9 window's A1 STOP

- **Lane:** L126 (D-ARM64-WAKE-WS-HANG). Filed 2026-12-11T230453Z.
- **Supersedes:** `AUDIT_REQUEST_20261211T215100Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R9_SUPERSEDES_201724Z.md` (sha `2bf220a8…c611`). It was ruled ALLOW_RUNTIME by `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261211T215548Z_…_R9_…_ALLOW_RUNTIME.md` (sha `cf6bcb0e…67e1`). That window has been spent.
- **Asked:** ALLOW_RUNTIME for the R10 sequence for one VM 102 part-1 window, under 215548Z conditions 1–4 with only the pins below changed. The one delta is the C1 route marker. Everything else is R9's ruled text and receipts, unchanged.
- **Counters (coordinator-agreed):** harness 3 (the A1 STOP consumed a boot without a graphics result); root-fix 1/4. No consultation is due.
- **Owner approval:** `/srv/project/qmetal/commit-approval/status/OWNER_DECISION_20261211T2115Z_VM102_STANDING_APPROVAL.md` (sha256 `eaa8aa57b0a259a743fdc6a0af2d21187a6176ca041f6ccf73241c8daee97f1b`). VM 104, 101 and 100 are not touched.
- **Preserved at:** qdev-host lane branch `lane/l126-vm102-control-r10-20261211`, commit `bdb9906b80ee4bd27fe2a756cd239adeb37f4aaa` (tree `7ab0ae86f8ef69fa321ff79787aa779ad52d773a`). Its first parent is the R9 lane head `68e42acd`. The commit is pushed and verified with ls-remote. Directory: `evidence/l126-vm102-control-r10-20261211/`.
- **Not asked:** the in-guest halt (R11 follows separately); 1b; any user VM; host suspend/resume; any guest change; eee1; rollout.

## What the R9 window showed (attempt 2, GO2 136b0f13)

- **Run:** S0, s1 and cutover all returned rc 0. Arm A1: the restart took 253 s. qdev-host 1525880 ran exe `d4bfa4a8…` (package A, qdev-host `ea1ad23`); QEMU was 1526041.
- **`ready` passed** at 22:46:01Z: `start … intid=37 (gpu0r: pcie.0 slot 0x2 INTA -> SPI 5 -> INTID 37)` and `hb irqs=39617 dropped=0 intx_fail_total=0 intx_fail_open=0`.
- **The C1 step then STOPped** at 22:46:02Z: `grep -c -F 'irq: the client now triggers intx' …/journal-pid1525880-boot.txt` gave 0. No guest step had run.
- **The boot journal** (3963 lines, since the restart slot, `_PID=1525880`) contains:
  - line 7: `[uniq-vgpu-ml] intx_init OK, INTA# level (irq=intx, no MSI capability)`;
  - from line 144: `raise_irq #1: intx asserts=1 …`, 1084 `raise_irq #N: intx` lines in all;
  - no route line.
- **Cause, from source (qdev-host `ea1ad23`):**
  - The route line is printed only in `uniq-vgpu.c` l.700–715. That happens when the raise path's `pvg_irq_line_is_intx(&line, &changed)` sees the trigger index change from its initial −1 (`pvg-intx.c` l.115, l.137–159).
  - Two other callers set the index with `changed=NULL` and print nothing: `pvg-intx.c` l.193 and l.272 (`pvg_irq_line_mask`, the client's INTx unmask).
  - So if the unmask comes before the first raise, the one-shot line never appears.
  - This makes the STOP a measurement-harness negative, not a routing failure.
- **Exit:** rc 0. The ACPI request expired after 90 s, so the guarded `qm stop` ran. The PENDING BOOT CHECK is published with `restart-20261211T224738Z-1540846`, and the coordinator's reconciliation line (22:55:21Z) is in both handoffs. R9's S0 `pending` reader, run on copies of both files, returns PENDING for that RID with pre-stop boot `18D28B29-…`. R9's A1 rule discharges it: hardstop=yes, the disk-log gate, and a boot ≠ the pre-stop boot. Nothing changes here.
- **Records:** archived on the stand at `/root/uvg/l126/archive-r9-attempt2-20261211T225010Z` (manifests verified). Copies are in `window-r9-20261211/` (`a1/`, `in-r9-attempt2/`).

## The delta: C1 (sequence only)

The arm's C1 step is now `step 20 c "$SELF c1 $A $PID $INTID_EXP"`, a new bounded verb `c1` → `c1chk`:

```bash
c1chk(){ # ARMDIR PID INTID (R10 C1): the bound PID's INTx init and raise lines in its boot journal, and its ready record
  local d=$1 p=$2 i=$3 j ni nr h; j="$d/journal-pid$p-boot.txt"
  [[ $p =~ ^[0-9]+$ ]] && [[ $i =~ ^[0-9]+$ ]] && [ -f "$j" ] || { echo "C1: pid [$p] / INTID [$i] / journal $j"; return 1; }
  ni=$(grep -c -F "qdev-host[$p]: [uniq-vgpu-ml] intx_init OK, INTA# level (irq=intx, no MSI capability)" "$j")
  [ "$ni" -ge 1 ] 2>/dev/null || { echo "C1: no INTx-only init line of qdev-host[$p] in $j"; return 1; }
  nr=$(grep -c -E "qdev-host\[$p\]: \[uniq-vgpu-ml\] raise_irq #[0-9]+: intx asserts=[0-9]+ " "$j")
  [ "$nr" -ge 1 ] 2>/dev/null || { echo "C1: no INTx raise line of qdev-host[$p] in $j"; return 1; }
  h=$(python3 -I -c '… ok is True, pid == PID, intid_expected == start.intid == INTID,
       hb ~ ^\S+ hb irqs=\d+ dropped=\d+ intx_fail_total=0 intx_fail_open=0 …' "$d/ready.json" "$p" "$i" 2>&1) \
    || { echo "C1: $h"; return 1; }
  echo "init=$ni raise=$nr intid=$i hb=[$h]" > "$d/c1-route.n" || return 3; echo "C1: init=$ni raise=$nr intid=$i"; }
```

- **Init line.** Both pinned plugins print it, with the same text, when the unit's `irq=intx` option is set. A prints it at `ea1ad23` l.3598. B (`3188f8e`) prints it at l.3678. `irq=intx` is in the shared 102-gpu0r env, and the 63-A and 63-B drop-ins differ only in the executable line. The auto-mode text (`irq=auto: MSI once …`) does not match, so C1 also asserts INTx-only.
- **Raise line.** A prints it at l.723 and B at l.739; B appends ` mapper_reasserts=M` last, and the prefix still matches. Raises 1–10 are always logged (`AGFX_LOG_INITIAL_COUNT` 10), so the marker holds on both arms.
- **Bound PID.** Both patterns carry `qdev-host[<PID>]:`. The journal is already `_PID`-filtered.
- **Watcher.** C1 restates the `ready` gate in its own record. Nothing new is gated: the step re-reads `ready.json`.
- `c1-route.n` now holds `init=… raise=… intid=… hb=[…]`. The monitor's `final` records it as text (`route_lines`) and scores nothing from it. The monitor is unchanged.

## Pins (condition 1)

| Object | Pin |
|---|---|
| sequence R10 | `415b4dd322b39eda1871a6bab263b8c6ac675365d4de54f5f5e7f699a0d3767d` |
| monitor (R9, unchanged; the sequence's `MON_SHA`) | `57a8282d62fd67161c824362b85e6c9c69f490fa2166d9259bac39d674b46eea` |
| controller, inventory, watcher | R9's: `086b140a…`, `f0bd9745…`, `06d5d2b5…` (AppleVirgl `36e3bb49fa`) |
| `DRY-R10.txt` | `2e94aaa803bd79d341c07b489811e02d61ada50cc1da911863c8f84ca252efa7` |

- `diff DRY-R9 DRY-R10` shows only the header and the two C1 lines (A1, B1).
- Staging is `l126-stage-r10.sh` (`1ddc29da…`) into laptop IN `/root/uvg/l126-in/r10`.
- The S0 call is `stage-r10/l126-s0-r10.sh` (`0f204fb9…`). It equals the R9 S0 call that ran in the window except for the sequence pin and the r10 names. Check: `sed 's/r10/r9/g; s/R10/R9/g'`, drop the `SEQ=` line and the two new header lines, and the diff to R9's is empty apart from the `(R9 text:)` comment prefix.
- The params draft `l126-params-r9.sh` (`48744824…`) is unchanged.

## Receipts (lane branch, `tests/`)

- **Fixture, on the real A1 records:** `RUN-c1-fixture-R10.txt` (`2f51acde…`, 15/0, from `r10-c1-fixture.sh`). The A1 journal (`f5fb7f0a…`) and `ready.json` (`c91516d9…`) are pinned. Cases:
  - **RED:** R9's command, taken verbatim from the ruled R9 sequence, counts 0 lines (the 22:46:02Z STOP).
  - **GREEN:** `init=1 raise=1084 intid=37 hb=[… intx_fail_total=0 intx_fail_open=0 …]`. B's line shape (mapper_reasserts appended) also passes.
  - **Negatives, each rc 1 with no record written:**
    - no raise_irq line (the coordinator's negative);
    - MSI-form raises only;
    - held-form raises only;
    - no init line;
    - auto-mode init line;
    - another PID;
    - INTID 38;
    - a heartbeat with failures;
    - `ok` false;
    - a ready.json of another PID;
    - no journal.
- **Doubles, on the R10 bytes:** `RUN-doubles-R10.txt` (`6398cec9…`, 42/0).
  - `c1silent`: the R9 window's journal shape, init and raises without the route line. A1 passes C1 and completes with rc 0.
  - `c1noraise` and `c1init-silent` / `c1init-auto`: each is a STOP (rc 4) at the C1 step, before any guest step.
  - The full `green` set (A1, B1, exit) also passes.
- **Doubles RED, on the R9 bytes:** `RUN-doubles-R10-RED.txt` (`3d387daf…`, 5/0). R9 STOPs the c1silent shape at C1, and admits the no-raise and no-init boots (rc 0).
- **Doubles changed:** only `standin-server.py`. The stand-in writes the plugin's init line first, with the hooks `init.silent`, `init.mode` and `route.silent`. Doubles tree digest: `234988ae…`.
- **Full harness on the final R10 bytes:** R9's regression set plus R10's scenarios are running. The receipt will be added to the lane branch and cited to the coordinator. A failure there would be a refile.

## Reused unchanged

- R9's receipts for everything C1 does not touch, re-run in full on the final bytes as described above:
  - RG 16/16, G 18/18;
  - doubles 169/0 on the R9 bytes;
  - S0 stage test 35/0;
  - the monitor offline test.
- The monitor bytes, the controller and inventory pins, the watcher pin and the params draft.
- Conditions 2–4 of 215548Z as written.
