# DRAFT (not filed) - ADDENDUM 5 to AUDIT_REQUEST_20261212T032535Z (L126 R11): two harness defects and a sleep-phase sufficiency gap from the R11b window

- **Lane:** L126. Drafted 2026-12-12 ~08:55Z for the coordinator. Not filed.
- **Rulings:** 082049Z (addendum 4, ALLOW_RUNTIME) and GO-R11B (`31484c1b`).
- **Error order:**
  1. Our host logs: the B1 pre-submit STOP (a) and the first exit's inventory refusal (b).
  2. Guest logs: none new. A1's disk log was OK with 16 entries, 0 new and mcsd entries 0.
  3. Captures: A1's four captures are fresh. The two sleep shots are the ruled R8(a) negative.
- **Counters:** harness 6 (the B1 STOP consumed the window). Root-fix 1/4. The next consultation is due at 8.

## The R11b window

The records are in `window-r11b/` on the lane branch.

| Step | Time (Z) | Result |
| --- | --- | --- |
| stage send | 08:22:20 | rc 0, CHECK OK 6/6, remote pins OK |
| params | 08:22:26 | 6001eca7 |
| S0 | 08:23:25 | rc 0. It differs from attempt 2's S0 only in the seq/mon pins. |
| s1 | 08:23:56 | rc 0. Claim `20261212T082351Z-1936435`, deadline 11:18:51Z |
| cutover | 08:24:13 | rc 0 |
| A1 | 08:46:43 | rc 0, BOOT PASS on boot `6DB9805B`. Disk log OK, mcsd entries 0. C1 INTID 37, intx_fail 0. Wakes OK, WS reports 0. Seven phases pass. sleep2 is unscored ("dN 540 < 600", see (c)), so part-1 credit is partial. Clean halt 12 s after the request. |
| B1 | 08:47:40 | PHASE-RC 4, pre-submit STOP "refs differs from the S0 pin" (see (a)). Nothing was submitted. |
| exit 1 | 08:48:49 | rc 4. The restart inventory gave rc 2: `UNINSPECTABLE pid=1995948 … /proc/1995948/exe ENOENT` (see (b)). |
| exit 2 | 08:50:00 | rc 0, run per the seq's own guidance ("next: 'exit' if the controller is clear and 104 KNOWN"). The controller's terminal line confirms the halt. Exit handoff at 08:49:54, restoration at 08:49:59, claim released. |
| guest.pw | 08:50:07 | disposed by `dispose-guest-pw.sh` (`adf32f98`), run as a file |

Verdict: C3 INCONCLUSIVE. A1 has partial credit and B1 was not submitted.

## (a) cfg refs compared by inode in the pre-submit check

- **Evidence.** The S0 pin holds `/var/lib/qdev-host/tb/102.cfg` (ino 275481) and `mem/102.cfg` (ino 275483) as role `cfg`, identity `content`. A1's restart rewrote both files at 08:24:36Z.
  - The bytes are identical: sha `6eacdfe6…` and `fd9228ea…`.
  - The inodes and mtime_ns are new: 275856 and 275638.
  - Every other ref kept its identity: AAVMF_CODE, both zvols (ino 603/662), and the esp and aux raw files.
- **Defect.** `tuple-pin --against` compares each key whole, through `stable()`, which drops only `actual-size` and `dirty-flag`. For the cfg role, `ref_id` calls `immut_id`, which records `dev`, `ino` and `mtime_ns`. So a content-identity ref drifts on every restart.
  - The running-tuple check (`tuple`, l.1480-1500) already compares `identity == "content"` refs by `real`, `kind`, `size` and `sha256` only. The two checks disagree about the same pin.
  - The S0 pin is always taken before A1's restart. B1, A2 and B2 would therefore always STOP. A1 passed only because its pre-submit runs before its own restart.
- **Fix (monitor only).** The pre-submit compares `refs` with the same per-identity key sets as the running check, by calling one shared helper.
  - Content identity: `real`, `kind`, `size`, `sha256`.
  - Immutable and mutable refs: unchanged (dev, ino and so on, plus the backing chain).
  - No other key changes.
- **Doubles.**
  - A new harness scenario `cfgrewrite`: the restart double rewrites both cfg files with identical bytes via a new inode (write a temp file, then `mv`). It is RED on `e039ac28` (B1 STOP "refs differs") and GREEN on the fix (B1 submitted).
  - A new scenario `cfgchange`: one byte changes in tb/102.cfg after A1. It must STOP on both monitors, through the pre-submit refs check and through the `--rc-pin` post-change sha.
  - The `green` scenario is re-run.
- **Audit of other inode/mtime fields.** Every `st_ino` and `mtime_ns` use in `l126-mon.py` is in `immut_id` and `ref_id`, plus the two key lists at l.1487 and l.1496.
  - The other pre-submit keys stayed equal across A1's restart and halt: `qm_config`, `argv`, `qemu_sha256`, `readconfig_review`, `rc_disks`, `conf_disks`, `scope_c_writable` and `hook_chain`. Only `refs` failed.
  - Immutable fw and mutable disk refs keep dev/ino on purpose; a restart does not change them, as verified above.
  - The seq's `idn()` (`stat -c '%i %s %y'`, l.918) is the restart-join change detector. Detecting change is its purpose, so it is not a pin.
  - The pinned controller and procinv have no inode/mtime pin comparison.
  - No other identity field can make a later arm stop the same way.

## (b) procinv: a process caught mid-exit counted as uninspectable

- **Evidence.** The exit's restart inventory (`inventory-084846.362838910.txt`) listed `UNINSPECTABLE pid=1995948 why=…'/proc/1995948/exe'` ENOENT, `END rc=2`. The inventories at 08:48:44 and 08:48:48 were rc 0, and the second exit passed.
- **Defect.** In `l125-procinv.py` (`f0bd9745`), `inspect()` reads `stat`, then `readlink exe`. On FileNotFoundError it treats the pid as gone only if `/proc/<pid>` is already absent. A task past `exit_mm()` but not yet a zombie has no exe link while its `/proc` dir still exists, so it is reported as a live, uninspectable process and the call refuses.
- **Fix, as the coordinator specified.** On ENOENT for `exe`, `cmdline` or `environ`, do a bounded immediate re-read: up to 10 re-reads of `/proc/<pid>/stat`, 20 ms apart, 200 ms in total.
  - If the dir is gone, or the state is `Z` or `X`, the process is gone and `inspect` returns None.
  - Otherwise, a persistent ENOENT on a live non-zombie still raises (UNINSPECTABLE, rc 2), and the call still refuses.
- **Ownership and pin cascade.** The file is AppleVirgl main's `evidence/runs/l125-hdmi-display1-stand/l125-procinv.py` (L125's tool), pinned through AVREV `0278973b9e`.
  - The change needs an AppleVirgl lane commit, then a coordinator merge to main so that AVREV can name it.
  - Then the cascade: `INV_SHA` in the seq, the seq sha, the S0 `SEQ` and `INV` constants (the S0 binds `INV_SHA`, l.53), and the stage wrapper's AVREV, PINS and S0SHA.
  - L125 shares the file, so its owner should agree.
- **Doubles (python, with the module imported and its `/proc` read boundary stubbed).**
  - (1) exe ENOENT, then the stat re-read finds the dir gone: None, inventory rc 0.
  - (2) exe ENOENT, then state `Z` on re-read: None.
  - (3) exe ENOENT persisting for the whole re-read budget on a live `R` task: UNINSPECTABLE, rc 2.
  - (4) The existing procinv cases are re-run unchanged.

## (c) sleep-phase dN shortfall: systematic

- **Desk check** (A1 `journal-raw.txt`; a raise sample is logged every 60 raises):
  - While asleep, raises arrive in sparse bursts. Each burst is 4-6 samples (240-360 raises), and bursts are separated by gaps of 28-49 s.
  - sleep1 (109.7 s): 13 samples, dN 720. Gaps 0.6, 0.0, 0.8, 1.6, 7.9, **49.1**, 0.0, 0.3, 0.3, 1.6, 1.3, **30.6** s.
  - sleep2 (110.7 s): 10 samples, dN 540. Gaps **13.6**, 0.6, 1.0, 1.5, **29.2**, **28.2**, 0.3, 1.2, 9.3 s.
  - The awake phases sample about every second: idle1 150 samples and dN 8,940; postwake1 63 samples and dN 3,720.
- **Answer to the coordinator's question:** this is not a post-wake ramp, and the raise rate after the second sleep is not lower (postwake2 dN 3,840 vs postwake1 3,720). The difference is how the bursty asleep pattern falls inside a 110 s window, against the `MIN_N = 600` floor ("ten sampled intervals").
- **Scope:** no earlier window reached a scored sleep phase; the lane archives hold no earlier sleep records. These two phases are the only data, which is thin.
- **Expectation:** each sleep phase of B1, A2 and B2 sits near the floor and could fall on either side. Losing one or more of the remaining six sleep phases is likely. The failure is systematic in mechanism; its rate is not quantified.
- **Options to rule:**
  - (c1) **Lengthen `PH_SLEEP` from 110 to 240 s** in the seq. This is a constant at l.190; the gate is unchanged.
    - At the observed cadence, 240 s holds about 5-7 bursts, so dN is about 1,200-2,000, well over 600.
    - Cost: +130 s × 2 cycles × 4 arms ≈ 17 min.
    - Budget: A1 took 22.3 min, so four arms come to about 107 min against roughly 125 min of arm time (10,500 − 2,440 − 540 s), plus S0 and cutover. Tight but inside the budget.
    - The relative rule is unaffected, since every arm uses the same constant.
  - (c2) A sleep-specific floor, such as `MIN_N` 240 for display-off phases. This weakens the sufficiency gate and needs an explicit ruling.
  - (c3) Keep sleep phases outside part-1 C2a credit: they are recorded but not required. The R8 sleep evidence (endpoint OFF, edges, wakes) is already scored separately. This narrows acceptance.
- **Proposal:** (c1). It preserves the gate and is a one-constant seq change.
  - Seq doubles: re-run the `green` scenario plus the R8 sleep scenarios. Only phase timing changes.
  - Check the budget arithmetic against the inherited 10,500 s window before filing.

## Pin cascade if (a), (b) and (c1) are accepted

- monitor: `e039ac28` → new ((a) only).
- seq: `d300b549` → new (`MON_SHA`, `INV_SHA`, `PH_SLEEP`).
- procinv: `f0bd9745` → new ((b)), with AVREV moving to the AppleVirgl main merge.
- S0 call and stage wrapper: new pins and the r11c names (IN `/root/uvg/l126-in/r11c`).
- Unchanged and byte-identical: the controller `e13fa4c1`, the watcher `06d5d2b5`, params-r9 `48744824` and staged params `6001eca7`.

## Request (to rule)

1. Accept (a), (b) and (c1) or another (c) option on final bytes, with the doubles above.
2. Then one more window, `R11c`, under a fresh GO and fresh guest.pw custody, with the same order and budgets as R11b.
3. Attempts 1, 2 and R11b stay C3 INCONCLUSIVE with zero arm credit.
