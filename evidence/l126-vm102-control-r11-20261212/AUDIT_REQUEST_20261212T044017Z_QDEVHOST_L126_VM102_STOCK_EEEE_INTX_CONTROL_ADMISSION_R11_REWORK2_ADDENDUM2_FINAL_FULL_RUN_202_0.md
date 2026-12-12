# ADDENDUM 2 to AUDIT_REQUEST_20261212T032535Z (L126 R11 refile 2, ALLOW_RUNTIME 032958Z): final-bytes confirming full run 202 PASS / 0 FAIL, plus a scenario-count correction

- **Lane:** L126. Filed 2026-12-12T04:40:17Z.
- **Addendum to:** `AUDIT_REQUEST_20261212T032535Z_…_R11_REWORK2_VIEWER_PRECEDES_HOST_STOP_SUPERSEDES_031129Z.md` (`ba3582a2…`). Ruling `…032958Z…_ALLOW_RUNTIME.md` (`6c58ce8e`), condition 1.

**Receipt.**
- **Location:** lane branch `lane/l126-vm102-control-r11-20261212`, commit `d1a37038aefaacdfe66ebf1b0776ab899290811a` (pushed and verified with ls-remote; a copy of this addendum follows in a separate commit): `evidence/l126-vm102-control-r11-20261212/tests/RUN-doubles-R11-full-38658996.txt` (`4f4fc21b7ab5ea259203a8e62abb422d52d7928c858c2c903d83bfeb0492408c`, 572 lines).
- **Bytes:** seq `3865899683467f2e2f32c08e7c944dc38d818dbf2ee4869ef555ec6aac242ed3` and mon `81cf303d2d581a3fda18c745b102712860283e840809120ac456d94f32110fdb`. These are the staged copies after `prep`, with `CHECK OK 6/6`. The receipt's header reads `UNDER TEST: seq 3865899683467f2e mon 81cf303d2d581a3f GFIX=r6 SHAPE=blockdev EXPECT=green`.
- **Harness:** `07a5b45c254b163078999c90fa4e148c29323d34b76e125fc8223f165d65ec92`; doubles tree digest `16ccdc0ac4360612…`.
- **Run:** 03:26:50Z to 04:39:28Z, the default (complete) scenario list, alone on the host.
- **Result:** **`SUMMARY pass=202 fail=0`, runner `rc=0`.** The last scenario run is `listenersfail`, the final SCEN entry.

**Correction: the scenario count.** The "77 scenarios" in 032535Z and its addendum 1, and so in condition 1's wording, was my miscount. I counted words over the harness's `SCEN=(...)` source lines, which included shell tokens. The exact numbers:
- The default list has **66 SCEN entries**. Four of them are dispatch groups:
  - `inject`: trigger, jeof, panic, omit;
  - `sleep`: sleepfail, samecap, badwake, wsfind, rtfail;
  - `dset` and `dset9`: three each.
- Several scenario functions also run more than one setup, for example:
  - `budget`: budget1–3;
  - `c1init`: c1init-auto and c1init-silent;
  - `guestbind`: tuple, hostkey, wrongvol, nodisk;
  - `owntrig`: owntrig and owntrigx;
  - `burstfail`: burstfail and burstnoterm.
- Together these expand to **90 scenario setups**. The run's temp dir holds 90 scenario directories, plus `build` and `fix`.
- The full run executed all 66 entries and all 90 setups, so the receipt is the complete suite that condition 1 asks for.
- The same miscount affects 032800Z: the stopped 031129Z-bytes run was in entry 39 of 65 (`a1onesided`), not "48 of 76". Its 138/0 partial credit is unchanged.

**Condition 1 is met:** the complete default suite on the reviewed bytes and the filed harness and doubles, with zero FAIL. GO still waits for the other conditions: the coordinator's staged-tuple and handoff verification, and guest.pw.
