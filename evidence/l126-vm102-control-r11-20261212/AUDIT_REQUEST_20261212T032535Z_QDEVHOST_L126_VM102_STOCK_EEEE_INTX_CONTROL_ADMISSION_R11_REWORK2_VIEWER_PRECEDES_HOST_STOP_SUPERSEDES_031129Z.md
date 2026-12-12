# AUDIT REQUEST R11 refile 2 (REWORK 031607Z: a viewer in a reply that also carries an INTx STOP): L126 VM 102 stock-0xeeee INTx control

- **Lane:** L126. Filed 2026-12-12T03:25:35Z.
- **Supersedes:** `AUDIT_REQUEST_20261212T031129Z_…_R11_REWORK_F1_F2_SUPERSEDES_015509Z.md` (`402dda64…`) and its `ADDENDUM1_OBLIGATIONS_DISCHARGED` (`7f12d4e7…`, accepted: obligation set NONE). That request was ruled REWORK by `…20261212T031607Z…` (`6f1fe281`), which credited F2, the viewer-only F1 and the NONE obligation set.
- **Asked:** ALLOW_RUNTIME for one VM 102 part-1 window, with the pins below.
  - The one item is fixed.
  - Everything else is 031129Z's text plus addendum 1, unchanged. That includes the retained gates, with the obligation set **NONE (discharged by L117 R5p A0, receipt `11f41fa3`)**.
- **Filed on the targeted pass.**
  - The confirming full doubles run on these bytes starts once the 031129Z-bytes full run ends; it follows as an addendum.
  - The 031129Z-bytes full run (in progress) also gets its own addendum.
  - A FAIL in either means an immediate addendum and a hold on the GO.
- **Counters:** harness 4, root-fix 1/4 (unchanged).
- **Preserved at:** lane branch `lane/l126-vm102-control-r11-20261212`, commit `4f1f8320fb2c143be416443e4bbf9984ae8ace6b` (parent `96a20d00`, addendum 1), pushed and verified with ls-remote. A copy of this request follows in a separate commit.
- **Needed before S0 (coordinator → osxpve):** `guest.pw`.

## The fix (`l126-mon.py`, `poll_once`)

**Before.** Every reply from the bound endpoint returned on C1, C2a or unusable stats BEFORE the viewer branch. So `intx_fail_total=1 listeners=1` wrote only the C2a reason, there was no PANEL.STOP, and the ordinary exit ran.
- **Reproduced:** RED on the filed 031129Z bytes, scenario `listenersfail`: `MON.STOP` = `A1: intx_fail_total=1 (C2a)`, no `PANEL.STOP`, `exit` rc 0, `lock.state` released.

**Now.**
- `viewer` is taken from the parsed reply first: the `listeners` field of any reply from the bound endpoint, including one that later fails the stats validation.
- The host error of the same reply (C1, C2a or unusable stats) is computed into `host` without returning.
- When there is a viewer:
  - `PANEL.STOP` is written first (the controller's latch line, fsynced with its directory);
  - then `MON.STOP` gets the reason `listeners=N: a Display1 viewer is attached (ruling condition 3); the same reply also: <host error>`. It starts with the viewer text that the sequence's fallback guard reads.
- Without a viewer, `host` returns as before, through the ordinary guarded exit. The poll record (`polls.tsv`) and the window stats are written exactly as before.

```python
        viewer = k.get("listeners") not in (None, "0")
        host = None     # the host error this same reply carries (C1, C2a, unusable stats), kept in the STOP reason
        ...  # stats validation and the polls record as before; C1 / C2a / unusable set `host` instead of returning
        if viewer:
            why = f"listeners={k['listeners']}: a Display1 viewer is attached (ruling condition 3)"
            if host:
                why += f"; the same reply also: {host}"
            try:
                platch(self.a.panelstop, f"L126 arm {self.a.arm} monitor: {why}; the claim stays held for coordinator recovery")
            except OSError as e:
                why += f" (the PANEL.STOP write FAILED: {e})"
            return self.stop(why)
        if host:
            return self.stop(host)
```

**Test `listenersfail`** (new). The stand-in gets a new atomic `stats.both` hook, so ONE reply carries both values.
- **Setup:** the initial absence check is clean (no listeners or fail hooks until `mon.ready`). Then the first post-ready reply is `intx_fail_total=1 listeners=1`.
- **Expected:**
  - A1 is a STOP (rc 4);
  - `PANEL.STOP` reads `… listeners=1: a Display1 viewer is attached (ruling condition 3); the same reply also: intx_fail_total=1 (C2a); the claim stays held …`;
  - `MON.STOP` starts with the viewer text;
  - `exit` refuses (rc 3, PANEL.STOP);
  - `lock.state` stays held and `lock.claim` is kept;
  - there is no ssh halt and no halt record;
  - only read-only controller and host calls follow the STOP.
- **`ownstop`** (a C2a STOP with no viewer) keeps its ordinary exit, which this run re-checks.

## Pins

| Object | Pin |
|---|---|
| sequence (only `MON_SHA` and a header note changed) | `3865899683467f2e2f32c08e7c944dc38d818dbf2ee4869ef555ec6aac242ed3` |
| monitor (`MON_SHA`) | `81cf303d2d581a3fda18c745b102712860283e840809120ac456d94f32110fdb` |
| S0 call (`SEQ`/`MON` pins only) | `d1e62d2e1fb2fec75d330bfc278e8d1f9c506936880429feddd305cf3f4f2bea` |
| staging wrapper | `b7e557268a4aa5eda80249e7322bba27ae6935b0a1bae1b3610c2b266c23dc50` |
| controller, inventory, watcher, params | unchanged |
| `DRY-R11.txt` | `01684c2397d6e8975e98d0f1ae67461a9ff634831a44cb70cf7e4a748792e552` |

- **DRY diff against 031129Z's** shows only the header `seq` sha and the s0 bound-object line (the monitor pin).
- **`l126-stage-r11.sh prep` + `check`** wait for the 031129Z-bytes full run, which still reads the staged copies; I don't touch files a running harness uses. Their output line goes into the first addendum.
- **The binding it checks, verified on the sources now:**
  - the `r11w/` files hash to the PINS above;
  - the sequence's `MON_SHA` equals the monitor's sha;
  - the controller, inventory and params pins are unchanged.

## Receipts (lane branch, `tests/`)

- **`RUN-doubles-R11-targeted3.txt`** (`b734c4ce…`, **54 PASS / 0 FAIL**) on the new bytes, harness `07a5b45c…`, doubles tree digest `16ccdc0a…`. Scenarios:
  - `listenersfail` (new);
  - `listeners` (viewer only);
  - `ownstop` (C2a, ordinary exit);
  - `c1silent` and `nestedssh` (the other C1/C2a/stats users);
  - `green`.
- **`RUN-doubles-R11-RED-031129Z-listenersfail.txt`** (`5ea269d7…`, RED 3/0): the filed 031129Z bytes (seq `83b1dec1`, mon `6c0e392f`) fail both `listenersfail` defect checks, as quoted above.
- **Fixtures:** `RUN-mon-fixture-R11.txt` 30/0 and `RUN-c4-fixture-R11.txt` 32/0 on the new bytes; `RUN-s0-gate-R11.txt` 12/0 on the new S0 call.
- **Reused** at their identities, because their inputs are untouched by this change (the monitor's poll order for a viewer reply only):
  - targeted2 58/0 (`0ae8bea9…`);
  - RED3 23/0 (`16cbf7b3…`).
- **The harness change** is additive: the `listenersfail` scenario, its SCEN entry and header note, and the stand-in's `stats.both` hook. With no `stats.both` file present, the hook leaves the stats reply byte-identical.
