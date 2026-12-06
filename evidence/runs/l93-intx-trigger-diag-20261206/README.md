# L93: INTx trigger-failure diagnostics (candidate (c) made observable)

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
