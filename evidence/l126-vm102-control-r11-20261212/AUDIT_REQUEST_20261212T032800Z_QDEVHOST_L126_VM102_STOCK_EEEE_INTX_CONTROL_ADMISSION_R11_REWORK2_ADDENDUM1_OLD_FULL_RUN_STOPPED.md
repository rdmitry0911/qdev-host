# ADDENDUM 1 to AUDIT_REQUEST_20261212T032535Z (L126 R11 refile 2): 031129Z-bytes full run stopped at 138/0 (superseded), partial credit only

- **Lane:** L126. Filed 2026-12-12T03:28Z, at the coordinator's direction.
- **Addendum to:** `AUDIT_REQUEST_20261212T032535Z_…_R11_REWORK2_VIEWER_PRECEDES_HOST_STOP_SUPERSEDES_031129Z.md` (`ba3582a2…`).

**What was stopped and why.**
- The confirming full doubles run on the superseded 031129Z bytes (seq `83b1dec1`, mon `6c0e392f`, harness `eb35bb2a`) ran from 02:48:07Z.
- At 03:26Z it stood at **138 PASS / 0 FAIL**: 48 of its 76 scenarios, the last complete one being `a1onesided`.
- It was stopped because its bytes are superseded and the final-bytes run gates GO. Only my own process groups were stopped, by exact PID.
- It earns **partial credit only**, for the superseded bytes. It is not evidence for the 032535Z pins.

**Receipt.** Lane branch, `evidence/l126-vm102-control-r11-20261212/tests/RUN-doubles-R11-full-83b1dec1-STOPPED.txt` (`8d8c66e3178c812f8fade660699d0c40d348eb1d525b0657ef7fc76e0dc56ec4`). It has no SUMMARY line, because the run was stopped.

**Staging (owed by 032535Z).**
- After the stop, `l126-stage-r11.sh prep` and `check` ran on the 032535Z pins: `CHECK OK: 6/6 pinned; MON_SHA = l126-mon.py; CTL_SHA (0278973b9e), INV_SHA, WATCH_SHA as ruled`.
- The staged copies hash to seq `3865899683467f2e…` and mon `81cf303d2d581a3f…`.
- `tests/` now holds the 032535Z harness `07a5b45c…` and the doubles tree `16ccdc0a…`.

**Next.**
- The final-bytes confirming full run (seq `38658996`, mon `81cf303d`, harness `07a5b45c`, all 77 scenarios) started at 03:26:50Z, alone on the host. ETA is about 04:30Z.
- Its receipt follows as addendum 2. A FAIL means an immediate addendum and a hold on the GO.
