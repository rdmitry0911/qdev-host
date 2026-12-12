#!/bin/bash
# dry-r11.sh - prints DRY-R11.txt; dry-r10.sh with the R11 name, the R11 notes and the sequence in r11w/ (stdout only).
# (R10 text:) dry-r10.sh - prints DRY-R10.txt; dry-r9.sh with the R10 name and the R10 C1 line only.
# (R9 text:) dry-r9.sh - prints DRY-R9.txt (stdout only): the SEQ_DRY=1 print of every l126-seq.sh phase; A2 and B2 as diffs against
# A1 and B1 with the arm name normalised (they differ only in the arm name, A2's 63-A replace, the pre-read source and
# B2's match order).  Same layout as dry-r8.sh.
cd "$(dirname "$0")/../r11w" || exit 1
echo "# DRY-R11: SEQ_DRY=1 output of l126-seq.sh $(sha256sum < l126-seq.sh | cut -c1-64) (regenerate: bash tests/dry-r11.sh)"
echo "# R11 halt: before the B1/A2/B2 restart \`l126-seq.sh ghalt\` (the in-guest halt of the arm's checked boot, L117 iso-halt);"
echo "#         CLEAN -> the restart's stopped branch (the dry print shows the IF line and the qm-status check); FALLBACK -> R9's path;"
echo "#         the exit runs \`ghalt exit ATTEMPT\` before its guarded stop when an arm slot exists and VM 102 runs"
echo "# R11 C4: tboot/tfinal send C4_PRED (the R10 predicate AND NOT the log tool's own record) and count with --self-pred"
echo "#         --proc kernel --strict (the tool's exact self record dropped; only process-kernel compact entries counted)"
echo "# R11 consultation: P0 = A1's drv (stock pair + exactly one dev.uniqvgpu.armgl, pinned), pred (IOSurfaceRoot kernel line)"
echo "#         and cycle 0 (sleep 0 / wake 0 with OFF/ON gates + a 90 s record-only re-sleep watch; in every arm);"
echo "#         gx uwake before each Burst's and pre-Sleep capture's ON read; gx rt re-reads the boot; errlog --end"
echo "# R11 REWORK 020817Z: cycle 0 ends with gx rt 0 (the authenticated boot re-read) before any measured action or mark;"
echo "#         a live viewer after readiness writes PANEL.STOP (the monitor: no dry line), so exit refuses for the coordinator"
echo "# R10 C1: the arm's C1 step is \`l126-seq.sh c1 ARMDIR PID INTID\` (c1chk: the bound PID's INTx-only init line and >= 1"
echo "#         raise_irq intx line in its boot journal, and ready.json's PID/INTID/failure-free heartbeat)"
echo "# <NAME> = bound at the fresh S0 (\$K/params) or at the boot (PID, QPID, PSTART); [cap Ns c|m] = step cap and kind"
echo "# (R5: a cap covers the step's 6 s teardown reserve: the producer runs CAP-6 s at most)"
echo "# an arm's first step compares the arm with the next arm computed from the phase records: with no records (dry) it is A1"
echo "# the dry exit prints the guarded-stop branch (an arm slot exists); its retry, post-release and no-slot branches are in the harness"
echo "# C4 interval (R5 F6): tboot runs AFTER the settle and before workload; the settle is covered by that boot-wide query"
echo "# R6: the restart budget is computed after the pre-submit check; ownership cleanup quiesces the watcher first (WD drain)"
echo "# R7 F1: each watcher cleanup writes one checked DISPOSITION to watch-stop.txt; the arm gate credits DISARMED only"
echo "# R7 (W): frame --expect on before each wake capture; every PHASE-MARK records the endpoint's display state"
echo "#         (frame --expect any)"
echo "# R8 (b): gx dset (the owner's settings: displaysleep 0, idleTime 0, dima unlocked) at each arm's boot before workload;"
echo "#         frame --expect on before each burst and each pre-sleep capture, no guest action (R7's gx dwake is gone)"
echo "# R8 (a): <T_SLEEPc>/<T_WAKEc> = the epoch taken just before the call; a sleep capture that succeeds exits 9 (STOP);"
echo "#         sleep = frame --expect off + dedge off since <T_SLEEPc>; wake = frame on + capture + dedge on since <T_WAKEc>"
echo "# R9 F1: a PHASE-MARK's display read that fails, is cut or meets a monitor STOP is a STOP before the next step"
echo "# R9 F2: gx dset's reader is ioreg -w0 with every IOConsoleUsers/IOConsoleLocked line; the gate is lockstate()'s"
echo "#         record (L117's witness, ported byte-identically) passed to l126-mon.py dset --lock (not shown in the dry print)"
for p in s0 s1 cutover "arm A1" "arm B1" exit final; do
  echo "===== SEQ_DRY=1 l126-seq.sh $p"; SEQ_DRY=1 bash l126-seq.sh $p 2>&1; echo "===== rc=$?"
done
echo "===== arm A2: diff against arm A1 (arm name normalised to AX)"
diff <(SEQ_DRY=1 bash l126-seq.sh arm A1 2>&1 | sed 's/A1/AX/g') <(SEQ_DRY=1 bash l126-seq.sh arm A2 2>&1 | sed 's/A2/AX/g')
echo "===== arm B2: diff against arm B1 (arm name normalised to BX)"
diff <(SEQ_DRY=1 bash l126-seq.sh arm B1 2>&1 | sed 's/B1/BX/g') <(SEQ_DRY=1 bash l126-seq.sh arm B2 2>&1 | sed 's/B2/BX/g')
echo "===== end"
