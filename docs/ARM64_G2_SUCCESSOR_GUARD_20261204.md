# ARM64-G2 reload successor guard: receipt (2026-12-04, lane L31 of coordinator b633b730)

## Unit

- Branch `lane/l31-g2-successor-guard-20261204`, base qdev-host main `b97c920`.
- RED `596b47b` (tests only), GREEN `ecb85f1` (production + README), this receipt.
- Contract:
  - D-W6-G2-SCOPE (coordinator 2026-12-04 00:11Z, W6 handoff). The unsupported-successor guard is a G2 merge gate at
    the qdev-host reload boundary, before predecessor teardown. It uses side-effect-free queries of the predecessor's
    armed-page state and the successor library's G2 capability. The unarmed path is unchanged.
  - D-G2-HANDOVER-REFUSE (2026-12-03 23:11Z).
  - DEC-3 (2026-12-04): the API bound here is QMetal ARM64-G2 r2's
    `qmu_a64_verdict_query(qmu_session*, uint32_t *armed, uint64_t *gpa, uint32_t *slots)` and the exported
    `uint32_t qmu_a64_verdict_abi(void)` (>= 1).
- Explicit debt, not in this unit (DEC-2 / D-G2-ROLLBACK): qdev-host still continues the guest's vCPUs (QMP `cont`)
  after a reload *and* its rollback have both failed (ruling 231230Z item 2). This stays W6 debt.

## Change

- `pvg.h` and `pvg_qmu_vt_bind` gain two optional peers, `a64_verdict_query` and `a64_verdict_abi`. Each is NULL when
  the library does not export it.
- `pvg_reload_preload` now calls `pvg_reload_a64v_guard` after binding the successor and before any suspend or
  teardown. This is the same refusal point as 778b7278b and 116b5ca. The guard refuses with -ENOSYS when all of these
  hold:
  - a live Session exists;
  - its library exports the query;
  - the successor's `qmu_a64_verdict_abi` is absent or below 1;
  - the Session reports the page **armed**, or its state cannot be read (fail closed).
- On a refusal:
  - `last_reload_error` carries the reason first: "...verdict page is armed (gpa, slots) and the successor cannot keep
    it (...)", then the path;
  - the reason is logged as `[uniq-vgpu-ml][reload][ERROR]`;
  - the live Session keeps serving.
- The guard also applies to `--reset`: the re-created Session would start unarmed under a guest that still holds its
  page.
- **Ordering proof (source).**
  - The page state changes only through BAR0 writes (PAGE_HI arms; the version handshake disarms) and the device reset.
  - libvfio-user delivers both from `vfu_run_ctx` in `vfu_io_cb`, which `g_unix_fd_add` places on the default context.
  - qdev-host runs every reload on that same context (`reload_run`: `quiesce_cb` -> `v2.reload` -> resume). It is
    reached from the control-socket watch or from the `--vm-qmp` job's `g_idle_add` callback.
  - `g_main_loop_run` drives that context on one thread.
  - So no BAR0 access is served between the guard's read and the teardown. No path was found where the reload runs
    concurrently with BAR0 service.

## Tests: `plugins/uniq-vgpu/run_a64v_guard_test.sh` (production path, boundary doubles)

**What the test drives.**
- `pvg_a64v_guard_test.c` compiles in the production `uniq-vgpu.c` and links it as the plugin is linked: the other
  `UNIQ_VGPU_SRC` files plus libvfio-user.
- It drives the plugin's qdp v4 reload op: `pvg_reload_op` -> `pvg_backend_reload` -> `pvg_reload_preload`.
- The predecessor and successor are real shared objects (`stub_a64v_lib.c` variants):
  - the predecessor is bound by `pvg_qmu_vt_bind`;
  - the successor goes through `pvg_reload_preload`'s unique-SONAME copy and dlopen.

**Scope of the doubles.**
- The qmu_* exports are stand-ins.
- `qmu_session_will_suspend` and the stop phase's first Session call are counted and refuse. A reload that the guard
  lets through therefore stops at the first state-changing step, with nothing torn down.
- No GPU, guest, Session or qdev-host process is involved. This is not E2E evidence.

**Cases:**

| Case | Predecessor | Successor | Expected |
|---|---|---|---|
| G-1 | armed | no `qmu_a64_verdict_abi` | -ENOSYS; willSuspend and stop phase not entered; the Session keeps serving; reason names `qmu_a64_verdict_abi` and "armed" |
| G-2 | armed | `qmu_a64_verdict_abi()` = 0 | the same as G-1 |
| G-3 | armed | `qmu_a64_verdict_abi()` = 1 | proceeds (reaches willSuspend), no refusal recorded |
| G-4 | unarmed | no abi | proceeds (unchanged) |
| G-5 | no `qmu_a64_verdict_query` (pre-G2) | no abi | proceeds (unchanged) |
| G-6 | query fails | no abi | refused (fail closed); reason names the query and the abi |
| G-7 | armed | no abi, `--reset` | refused; stop phase not entered |
| G-8 | armed | no abi, 534-byte successor path | refused; the reason survives the 512-byte field |

**Results** (`cc` Debian 14.2.0-19, glib 2.84.4; QMetal include from `/srv/project/qmetal-wt-v49pkg-17f8d719e`, the
neighbouring tests' default; libvfio-user from the v83 qdev build):

| Run | Source | Binary sha256 | Result |
|---|---|---|---|
| RED | tests 596b47b on b97c920 code | 7e0069bf… | **5 of 8 cases FAIL** (G-1, G-2, G-6, G-7, G-8). The reload reaches willSuspend (rc -EBUSY), or in G-7 the stop phase (rc -EIO), and no reason is recorded. G-3, G-4 and G-5 PASS. Output sha256 dea89db6… |
| GREEN | ecb85f1 | a5e42b9e… | **8/8 cases, 32/32 checks PASS**. Output sha256 7f3cd1f8… |

**Fixture sha256s (GREEN build):**

| Variant | sha256 |
|---|---|
| pred_armed | 69546459… |
| pred_unarmed | ceac6116… |
| pred_error | f43ed6fc… |
| pred_noquery | d5673872… |
| succ_noabi | 9c4f3d08… |
| succ_abi0 | 8d1453a6… |
| succ_abi1 | b4744212… |

**Unchanged neighbours** (same compile-in pattern; results identical line for line on b97c920 and on ecb85f1):
- `run_scanout_owed_delivery_test.sh` 23/23 PASS.
- `run_scanout_ownership_contract_test.sh` 26 PASS. It also has 6 FAILs that are **pre-existing on main b97c920**:
  D-01..D-03 and S-01, S-04, S-05. Each expects four producer slots, while KMS-ZC-FLIP-01 r2+ uses three. This is
  recorded, not attributed to this unit.
- The plugin source compiles with `-Wall -Wextra` with no warnings on both base and GREEN.

## Holds and open items

- **H-QMETAL-API.** The test binds the DEC-3 API through stand-in libraries. Binding the real QMetal r2 libmlapi, and
  showing that current QMetal main (no `qmu_a64_verdict_abi`) is refused as a successor of an armed r2 Session, needs
  the r2 build. The guard therefore merges together with, or after, the QMetal ARM64-G2 r2 request.
- **H-SELFTEST.** Not run: the full `selftest --reload` against a real GOLDEN libmlapi + lavapipe. Nothing in that
  path changed for a library without the query: the guard returns before any call.
- **Open item, not fixed here (report only).** After a reload has already failed (the device is down, with no Session)
  or when `finishSuspend` fails after `willSuspend` accepted (the legacy re-create), the new Session starts without
  the carried page, even with a G2-capable successor. These are pre-existing state-loss paths ("guest GPU state lost").
  The guard does not cover them: with no live Session there is nothing to query, and the second happens after the
  guard has passed.
- **Debt (W6, D-G2-ROLLBACK).** qdev-host continues the vCPUs (QMP `cont`) even after both the reload and the
  rollback failed.
