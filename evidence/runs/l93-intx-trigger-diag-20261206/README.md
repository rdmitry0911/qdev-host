# L93: INTx trigger-failure diagnostics (candidate (c) made observable)

## R2 (answers audit HOLD `AIR2SPIRV_REVIEW_DECISION_WRITTEN_20261206T151626Z_QDEV_L93_INTX_TRIGGER_DIAG_HOLD.md`)

Commits on `bd0b3b0` (base unchanged, `1c331b5`):
- RED `87db1bc25bc0857b1a7b6954be560543f4e27457`: the tests, the API declarations and stubs that record nothing.
- GREEN `eacd9168ad36b0264cf554205bbbaefe99ea04c0` (tree `79984ef4`).

The section "R1" below stays as filed. In R2 the process-wide limiter of change 1 is replaced, as follows.

| Finding | Change | Test |
|---|---|---|
| 1: the release of an IRQ held over a guest memory map change (`pvg_resume` → `pvg_irq_release`) discarded its trigger result | `pvg_irq_release` calls the new line seam `pvg_irq_line_release_pending()` (path RELEASE), then takes the due log under `irq_lock` and logs it after unlocking. The recording sits in `pvg-intx.c`, inside every INTx trigger caller (`pvg_irq_line_raise_from` for raise/release, `pvg_irq_line_mask` for UNMASK), so every INTx trigger made through `PvgIrqLine` is covered by construction | `pvg_intx_test` F1a-F1e: held pending raise, production release seam, failing trigger (-EBADF): rc returned; total 1, episode 1, open, path release, errno 9, log due once; asserted and masked as before |
| 2: the process-wide first-10 limiter could hide the failure that leaves the line stuck | Per-line failure state `PvgIrqLine.fail` (`PvgIntxFail`). An episode is a run of failures with no successful INTx trigger and no line reset in between; the first failure of every episode is always due, then failures 1-10 and every 60th. History (total, episode, last errno/path/seq/asserts) is kept. Durable, queryable receipt: `intx_*` tokens in the uniq-vgpu backend report, which qdev-host appends to the control `stats` reply and logs in its stats (SIGUSR2, `--stats-interval`, every orderly exit). The `backend` verb returns the whole report | `pvg_intx_test` F2a1-F2a4: 11 failures in one episode, due for 1-10 and not 11; a success closes the episode (history kept); the next failure is episode 2, failure 1, due, seq/asserts 13/13 vs 11/11. F2b1-F2b3: failures, line reset, failure = episode 2 due. `vfu-log-diag-test` D5-D7 |

**Report tokens** (field names fixed for the laptop intx-watch): `intx_fail_total intx_fail_episode intx_fail_open
intx_fail_in_episode intx_fail_last_errno intx_fail_last_path(raise|unmask|release|none) intx_fail_last_seq
intx_fail_last_asserts intx_asserted intx_masked`.
- They are snapshot under `irq_lock`, which is released before `backing_lock`, so no new lock nesting.
- Every `backend_report` caller runs on the qdev-host main loop. So do the plugin's other `backing_lock` holders
  (reload via `reload_run`, `swap`). The 1 Hz `stats` therefore never waits for another thread's `backing_lock`.

**Buffer size.** The host report buffers grew from 512 (`backend` verb, reload hand-over check) and 2048
(`reload_reply`) to `BACKEND_REPORT_MAX` = 4096. RED showed the `backend` reply cut at 514 bytes (`ok ` + 511).
- uniq-vgpu's report is about 330 bytes of fixed text, plus the path, banner (≤ 191), reload error (≤ 511) and
  `intx_*` (≤ about 330): it fits 4096 unless `qmu_path` exceeds about 2.6 KB.
- The `intx_*` tokens are quote-free, so `reload_reply`'s `strrchr` for the closing quote of `last_reload_error` is
  unaffected.

**Delivery limit, stated.** The plugin's `intx: <path> trigger failed: <err> (episode=E failure K of episode,
total=T, seq=S asserts=A; the line stays asserted)` line is best effort: `pvg_log` enqueues, and
`pvg_enqueue_log_owned` drops at its queue limit. The durable receipt is the `intx_*` state, queryable at any time
through control `stats`/`backend`, and printed with the stats at exit. The host stats are sampled at the start of
`host_exit`, before plugin teardown: they are a point-in-time count.

**Causal ledger.** The release edge is now included: guest memory map change → `pvg_quiesce` hold → raise or deferred
UNMASK latched in `irq_pending` → `pvg_resume` → `pvg_irq_release` → `pvg_irq_line_release_pending` → INTx assert →
host trigger, with a failure recorded per episode.

| R2 gate (x86_64, Debian cc 14.2.0) | Result | Log |
|---|---|---|
| `pvg_intx_test` RED `87db1bc` / GREEN `eacd916` | 87/9 (F1b-F2b3) / **87/0** | `r2/red-87db1bc.log`, `r2/green-eacd916.log` |
| `vfu-log-diag-test` RED `87db1bc` / GREEN `eacd916` | 7/3 (D5-D7) / **7/0** | same |
| `intx-resamplefd-test` | 19/0 | `r2/green-eacd916.log` |
| `control-dump-test` | control 17/0, SIGUSR1 7/0 | `r2/green-eacd916.log` |
| `tools/test-reload-guard.sh` (reload report buffers changed) | overall PASS (7 rows) | `r2/green-eacd916.log` |
| `uniq-vgpu.c` and `pvg-intx.c` compile check against QMetal `89f209e91` `include/` | `-Wall` clean; `-Wextra` nothing on the changed ranges; every new `pvg_*` symbol the object needs is defined in `pvg-intx.c` | `r2/green-eacd916.log` |

**Boundary doubles:**
- `pvg_intx_test` `Dev.fail_rc` makes the stand-in for qdev-host's `host_irq_trigger` return a failure. The line, the
  INTx state and the libvfio-user context with the client's INTx index are production.
- test-v2-reload's `backend_report` under `T2_INTX_REPORT=1` emits `intx_*` tokens among others, a 1000-byte token
  and a quoted `intx_` word. It is not the uniq-vgpu report.

**Not covered:**
- the uniq-vgpu entries end to end (they need the full plugin, `libmlapi` and a failing trigger);
- an arm64 build;
- the stand.

## R1 (as filed)

Lane L93, 2026-12-06. Code commit `5e450fd6b691ed28a0ea009b3190fff66289957d` (tree `5f9dd378`) on base `1c331b5`
(= origin/main at branch creation). Behaviour-neutral diagnostic. It is allowed under AGENTS.md "Causal-Layer Closure
Before Diagnostics": apple-virgl `analysis/20261206-MAPPER-MAP-HANG.md` (branch `lane/l93-mapper-map-hang-20261206`,
`2079ad1965`) closed the INTx layer up to one named runtime-unobservable branch. Candidate (c) of that branch is a
failed trigger that leaves the line asserted, and until now it left no receipt.

Each change:
1. **`plugins/uniq-vgpu/uniq-vgpu.c`.** The INTx-path trigger result is no longer discarded:
   - the raise assert in `pvg_raise_irq`;
   - the UNMASK re-assert in `pvg_intx_state_cb` (previously `(void)pvg_irq_line_mask(...)`).
   A failure logs `[uniq-vgpu-ml] intx: <path> trigger failed: <err> (failures=N, asserts= held=; the line stays
   asserted)`, rate-limited to the first 10, then every 60th. The state is unchanged. Clearing `asserted` on failure
   would be a behaviour fix (direction only, not done).
2. **`qdev-host.c`: libvfio-user log routing.** `vfu_setup_log(vfu, vfu_log_cb, LOG_WARNING)` runs right after
   `vfu_create_ctx`. Messages appear as `qdev-host: libvfio-user error|warning: <msg>`. Rate limit: the first 20, then
   at most one per 60 s, carrying the number suppressed before it (atomics; plugin threads call it).
3. **`qdev-host.c`: stats at exit.** `print_stats(false)` at the top of `host_exit()`, so every orderly exit prints
   the stats lines including `irqs N (dropped M)`. That covers the exit-on-disconnect (`QDP_RESET_EXIT`) and SIGTERM.

**Reading the receipts on the stand.**
- `irqs dropped` counts every failed `irq_trigger`, including raises while the client has no trigger fd at all. That
  can happen at early boot before the guest enables INTx, and it is not candidate (c).
- The uniq-vgpu `intx: ... trigger failed` lines are specific to the INTx path, so they are the (c) receipt.

## Gates (x86_64, Debian cc 14.2.0, `make` in the lane worktree, vendored libvfio-user built by `make`)

| Gate | Result | Log |
|---|---|---|
| New `tools/vfu-log-diag-test` (real qdev-host + test-v2 `irq_hz=500,exit_on_disconnect=1`, no trigger fd) on `5e450fd` | 4/0. D1 exit 0 by exit-on-disconnect; D2 "no fd for interrupt 0" routed; D3 exactly 21 routed lines for 503 failed triggers; D4 stats after the exit line, irqs 0 dropped 503 | `green-vfu-log-diag-test.log` |
| Same test against base `1c331b5` qdev-host (`QMAC_TEST_HOST`, built in a detached worktree) | 4/3. D2, D3 and D4 FAIL (0 routed, no stats at exit); D1 PASS | `red-vfu-log-diag-test-on-1c331b5.log` |
| `tools/intx-resamplefd-test` (regression) | 19/0. The refused requests (H4 EBUSY, H10/H15 EINVAL) now appear as routed `libvfio-user error: msg..: cmd 8 failed` lines; H16 is unaffected; stats printed at the SIGTERM exit | `green-regressions.log` |
| `plugins/uniq-vgpu/pvg_intx_test` (regression; pvg-intx.c unchanged) | 72/0 | `green-regressions.log` |
| `make control-dump-test` (regression) | control 17/0, SIGUSR1 7/0 | `green-regressions.log` |
| `uniq-vgpu.c` compile check against QMetal `89f209e91` `include/` (the SMOKE-18 QMetal) | `-Wall` clean; `-Wextra` shows nothing on the changed lines. Not linked: no `libmlapi.so` build was made. No uniq-vgpu runtime test of change 1: it needs the full plugin plus QMetal and a failing trigger | `green-regressions.log` |

## libvfio-user LOG_ERR / LOG_WARNING sites reachable on a hot path

These come from reading the vendored `third_party/libvfio-user/lib`. A healthy run emits none of them: successful
triggers, region accesses and DMA map/unmap do not log at these levels.

| Path | Message | Condition |
|---|---|---|
| per raise | `irq.c:667` "no fd for interrupt %d" | `vfu_irq_trigger` while the client has no trigger eventfd (also before INTx/MSI is enabled) |
| per raise | `irq.c:550` "bad IRQ %d, max=%d" | subindex >= max_ivs |
| per request | `libvfio-user.c:1412` "msg..: cmd %d failed: %m" | any failed request, including a region access whose callback returns an error |
| per config write | `pci.c:226/351/401` and `pci_caps.c:146/165` | unhandled config-space writes |
| per lost client | `libvfio-user.c:1451` "failed to receive request" and the WARNING "failed to reset context" | lost client |

The 20 + 1/60 s limiter bounds all of them.
