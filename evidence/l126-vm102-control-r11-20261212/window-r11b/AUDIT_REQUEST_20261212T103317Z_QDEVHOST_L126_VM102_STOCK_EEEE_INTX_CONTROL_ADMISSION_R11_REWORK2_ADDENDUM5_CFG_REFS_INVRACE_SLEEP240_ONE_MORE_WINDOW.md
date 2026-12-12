# ADDENDUM 5 to AUDIT_REQUEST_20261212T032535Z (L126 R11): fixes for two harness defects and the sleep-phase gap found in the R11b window, on final bytes, and one more window

- **Lane:** L126. Filed after the coordinator agreed on the content: (a) as drafted; (b) by the seq-side route with procinv unchanged; (c1) PH_SLEEP 240 s.
- **Addendum to:** `AUDIT_REQUEST_20261212T032535Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R11_REWORK2_VIEWER_PRECEDES_HOST_STOP_SUPERSEDES_031129Z.md`. Addendum 4 is `AUDIT_REQUEST_20261212T081231Z_…_ADDENDUM4_G_SANDBOX_MCSD_APFS_PROPS_ONE_MORE_WINDOW.md`.
- **Rulings:** 082049Z (addendum 4, ALLOW_RUNTIME) and GO-R11B (`31484c1b`).
- **Bytes:** qdev-host `lane/l126-vm102-control-r11-20261212`, under `evidence/l126-vm102-control-r11-20261212/r11c/`.
  - Commit `91e4edf4bc2d475c31ac35fc17bff7bb69a4d3ee` holds the bytes and tests. A later commit on the same branch adds the full-run receipt and this filed text; the bytes in it are unchanged.
  - Receipts: `r11c/tests/RUN-r11c-receipts.txt`.
  - Window records: `window-r11b/`.
- **Error order:**
  1. Our host logs: the B1 pre-submit STOP (a) and the first exit's inventory refusal (b).
  2. Guest logs: none new. A1's disk log was OK with 16 entries, 0 new and mcsd entries 0.
  3. Captures: A1's four captures are fresh. The two sleep shots are the ruled R8(a) negative.
- **Counters:** harness 6 (the B1 STOP consumed the R11b window). Root-fix 1/4. The next consultation is due at 8.

## The R11b window (GO-R11B)

| Step | Time (Z) | Result |
| --- | --- | --- |
| stage, params, S0, s1, cutover | 08:22-08:24 | All rc 0. S0 differs from attempt 2's only in the seq/mon pins. Claim `20261212T082351Z-1936435`. |
| A1 | 08:46:43 | rc 0, BOOT PASS on boot `6DB9805B`. Disk log OK. C1 INTID 37, intx_fail 0. Wakes OK, WS reports 0. Seven phases pass. sleep2 is unscored ("dN 540 < 600", see (c)), so part-1 credit is partial. Clean halt. |
| B1 | 08:47:40 | PHASE-RC 4, pre-submit "refs differs from the S0 pin" (see (a)). Nothing was submitted. |
| exit 1 | 08:48:49 | rc 4. The restart's drain inventory gave rc 2: `UNINSPECTABLE pid=1995948 … /proc/1995948/exe` ENOENT (see (b)). |
| exit 2 | 08:50:00 | rc 0, per the seq's guidance ("next: 'exit' if the controller is clear and 104 KNOWN"). The controller's terminal line confirms the halt. Handoff at 08:49:54, restoration at 08:49:59, claim released. |
| guest.pw | 08:50:07 | disposed by `dispose-guest-pw.sh` (`adf32f98`), run as a file |

Verdict: C3 INCONCLUSIVE with zero arm credit, like attempts 1 and 2.

## (a) The pre-submit check compares cfg refs by content

- **Defect.** A1's restart rewrote `/var/lib/qdev-host/tb/102.cfg` and `mem/102.cfg`.
  - The bytes are identical: `6eacdfe6…` and `fd9228ea…`.
  - The inodes are new: 275481→275856 and 275483→275638, with a new `mtime_ns`.
  - `tuple-pin --against` compared `refs` whole, and the cfg role's record carries `dev`, `ino` and `mtime_ns`. So every arm after A1 would STOP.
  - The running check (`tuple`) already compared content refs by `real`, `kind`, `size` and `sha256`.
- **Fix (`l126-mon.py` `e039ac28` → `bdccef93`, +20 / −2 lines).**
  - `CONTENT_KEYS = ["real", "kind", "size", "sha256"]` is the one key set for content refs, now used by both checks.
  - `ref_cmp()` reduces a content-identity ref to `path`, `role`, `identity` and `CONTENT_KEYS`. Every other ref is still compared whole, including immutable fw, mutable disks and backing chains.
  - The pre-submit loop compares `refs` in that form. No other key changes.
- **Other inode/mtime fields:** none left that a restart changes. The other eight pre-submit keys stayed equal across A1's restart and halt. Immutable fw and mutable disks keep dev/ino on purpose and were verified unchanged. The seq's `idn()` is the restart-join change detector, not a pin.
- **Tests.**
  - `run-refcmp.py` runs 9 cases on the real R11b S0 refs: 9/9 as expected. A rewrite with the same bytes and a new ino, mtime or dev shows no drift. A change of sha, size or real, or of ino or mtime on fw or disks, is still a drift.
  - Harness `cfgrewrite` rewrites both cfg files with identical bytes under new inodes after A1. It is RED on r11b (B1 STOP) and GREEN on r11c (B1 submitted, rc 0).
  - Harness `cfgchange` adds one line to tb/102.cfg. It STOPs B1 before submission on both, through the readconfig pin, which tuple-pin checks first.

## (b) The procinv mid-exit race: one bounded re-check in the seq; procinv unchanged

- **Defect.** In procinv `f0bd9745`, `inspect()` reports a task past `exit_mm()` as UNINSPECTABLE: its `/proc/<pid>/exe` is gone while its `/proc` dir still exists. The controller's `needinv` then dies 4, "STOP restart: inventory incomplete: rc=2, …", inside `drain`, before the op acts.
  - Every `needinv` in the ops this seq calls comes before the op's first change: restart/panel/stop-clear `drain`, `halted`, `mf-rollback client`, `s0-pin104` and `s0-pin102`.
  - `state` reports NOT KNOWN, rc 4, with no status traffic sent.
  - `inventory` gives rc 4 with END rc=2.
- **Fix (seq only; procinv `f0bd9745` and controller `e13fa4c1` byte-identical; no AppleVirgl merge).** The `ctl` dispatch now runs `ctlrun` instead of `exec`.
  - Exactly that outcome gets one bounded re-check. All of these must hold:
    - rc is 4 and there is no `PANEL.STOP`;
    - this call's last `l125.log` line is that op's needinv STOP, `state` NOT KNOWN from the inventory alone, or the `inventory` op's "rc=1" whose file ends "END rc=2" with no parse error;
    - every UNINSPECTABLE entry is `[Errno_2]_No_such_file_or_directory:_'/proc/<its own pid>/(exe|cmdline|environ)'`;
    - the first run took ≤ 10 s.
  - The re-check: a 0.2 s pause, then the controller's read-only `inventory` must be rc 0 with "END rc=0". Then the op runs once more, with `RESTART_S` reduced by the time already used, and that rc is final.
  - The `inventory` op itself simply runs once more; only the output whose rc is returned is printed, and the first is kept aside.
  - Anything else returns the first rc unchanged, refused as today, including a second race, another reason, another rc, a latch or a failed re-check.
  - Diagnostics go to stderr.
  - The code is `r11c/l126-seq.sh` l.686-731, quoted in the receipts file.
- **Tests.**
  - `run-invrace.sh` runs 15 classifier cases: 15/15. The verbatim R11b `l125.log:53` line is classified as a race.
  - Harness scenarios, RED on r11b and GREEN on r11c:

    | Scenario | Injected | r11c result | r11b result |
    | --- | --- | --- | --- |
    | invrace1 | race once | `restart RACE inventory restart`, A1 rc 0 | A1 STOP |
    | invrace2 | race twice | exactly 2 restart calls, then rc 4 | rc 4 |
    | invreinv | race, then the re-check inventory is incomplete | rc 4, no second restart | rc 4 |
    | invstate | `state` NOT KNOWN from the race | re-check, A1 rc 0 | A1 STOP |
    | invinv | S0's `inventory` op | runs once more, S0 rc 0 | S0 STOP |

  - Refused on both, with 1 restart call and no re-check:
    - invother: another reason, Errno 13;
    - invrc3: the race text with rc 3.
- **Deferred debt (L125's file):** the procinv-internal fix stays open. It is a bounded re-read in `inspect()` on exe/cmdline/environ ENOENT: gone, Z or X counts as gone; a persistent ENOENT is still UNINSPECTABLE. It is recorded for L125 and AppleVirgl main. Until it lands, the seq-side re-check covers only the outcomes above.

## (c1) PH_SLEEP 110 → 240 s

- **Desk check (R11b A1):** while the guest sleeps, raises come in bursts of 4-6 samples (240-360 raises), with 28-49 s gaps between bursts.
  - sleep1 had 13 samples, dN 720; sleep2 had 10 samples, dN 540, against `MIN_N` 600.
  - It is not a ramp: postwake2 dN 3,840 vs postwake1 3,720.
- **Change:** one seq constant, l.190, with a comment. `MIN_N` and every gate are unchanged.
  - At the observed cadence, 240 s gives dN ≈ 1,200-2,000.
  - The dry plan differs from r11b only in "WAIT 110 s" → "WAIT 240 s" for sleep1 and sleep2, plus the MON_SHA pin.
  - The harness replaces the host-constants block (its PH_SLEEP is 3), so the doubles cannot see this change; the diff and the dry plan are its receipts.
- **Budget:** +260 s per arm. A1 took about 1,340 s (cutover end 08:24:13Z to A1 PHASE-RC 08:46:43Z), so an arm is now about 1,600 s, still under `ARM_NEED_S` 1,800.
  - Four arms ≈ 6,400 s against about 7,500 s of arm time: the claim deadline (claim + 10,500 s) less the 2,440 s exit reserve and the 540 s triage reserve, counted from the cutover's end.
  - B2 starts with about 2,700 s available, above `ARM_NEED_S` 1,800.

## Pins (final bytes)

| File | R11b | R11c |
| --- | --- | --- |
| `l126-mon.py` | `e039ac28` | `bdccef93c0bf7727947749517038f00a2e462dd0c692e6ca2a0897bff633b2a9` |
| `l126-seq.sh` | `d300b549` | `c9e8f33b662eb7da4f2d3eeb6ec5b70cc8dd093ed3aa4b43039a406f546b0aa3` |
| S0 call | `l126-s0-r11b.sh` `58777732` | `l126-s0-r11c.sh` `58d4efc4f2344b6a89e29f276344c586fdba1e9aa98687bb154bd07fa33cb792` |
| stage wrapper | `l126-stage-r11b.sh` `8ab6b3fd` | `l126-stage-r11c.sh` `ae1b46c43273b4a526d048fac8a27d40cace75ba87b55735d8ba09afe2e8148f` |
| controller | `e13fa4c1` | identical |
| procinv | `f0bd9745` | identical |
| watcher | `06d5d2b5` | identical |
| params-r9 | `48744824` | identical |
| staged params | `6001eca7` | identical |
| dispose script | `adf32f98` | identical |

- Desk `prep` gives CHECK OK 6/6, with the MON, CTL, INV and WATCH bindings verified.
- IN is `/root/uvg/l126-in/r11c`. The R11 and R11b INs are left as they are.

## Doubles on the final bytes

- **Full default list, r11c** (`run-doubles-r11c.sh`, EXPECT=green, 09:12-10:32:47Z): `RUN-doubles-r11c-full-green.txt` (`a75ec809`), **SUMMARY pass=216 fail=0**, rc 0.
  - That is the R11 full run's 202 checks (`RUN-doubles-R11-full-38658996.txt`, 202/0) plus 14 new R11c checks.
  - The `ctl` dispatch changed from `exec` to `ctlrun`, so every controller call in every scenario exercised the new path.
- **New scenarios RED on r11b** (SEQF/MONF = r11b): `RUN-r11c-new-scenarios-RED-on-r11b.txt` (`f6359a3e`), 14/0. RED: cfgrewrite, invrace1, invrace2, invreinv, invstate and invinv. Refused on both: cfgchange, invother and invrc3.
- **Unit and fixture checks:**
  - `run-refcmp.py` 9/9; `run-invrace.sh` 15/15.
  - R11 component fixtures on the r11c bytes: mon fixture GREEN legs 27/27, as in R11; s0-gate 12/12.
  - The C4 fixture's path (tboot, G_TFINAL, logcount) is outside the diff, so R11's receipt (32/0) applies unchanged.
- **Harness changes:**
  - `run-doubles-r11c.sh` is `run-doubles-r11.sh` plus the 8 new scenarios and the `cfgnew`, `race` and `ops` helpers.
  - `doubles-r11/` is unchanged except for the new `race-hook.sh`. It is sourced as the controller double's `hook.ctl`. It injects the controller's real STOP, NOT KNOWN or inventory text with rc 4 (or rc 3), and logs `RACE op=<OP>` to the call log without counting it as a call.

## Request (to rule)

1. Accept (a), (b) and (c1) on these bytes.
2. Then one more window, R11c, under a fresh GO and fresh guest.pw custody, with the R11b order and budgets:
   - stage send to `/root/uvg/l126-in/r11c`, `cp -p` of params, CHECK 6/6 and the remote pin check;
   - a fresh S0, then s1, cutover and A1 → B1 → A2 → B2;
   - exit with `dispose-guest-pw.sh`.
3. The archive of the R11b outputs (K and IN r11b) is a separate GO step, before the R11c S0.
   - The script is `window-r11b/archive-r11b.sh`, committed but not run. It follows the steps of `archive-attempt2.sh` (run 08:03:20Z, rc 0): mv -n by exact names, with manifests, and removes nothing.
   - Its 85 K names match a read-only listing taken at 09:2xZ.
   - One precondition differs: L126's `exit.done` must exist and the lock must not be L126's. Attempt 2 required "released and VM 102 stopped", but L117 has held the stand since 09:14:49Z. The script touches only L126's K and IN r11b.
4. Attempts 1, 2 and R11b stay C3 INCONCLUSIVE with zero arm credit.
