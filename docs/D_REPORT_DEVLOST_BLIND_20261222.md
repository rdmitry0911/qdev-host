# D-REPORT-DEVLOST-BLIND: a reload of a device whose native device is lost (lane L176 U1b, 2026-12-22)

Inputs: the L172 evidence of the 2026-12-22 VM103 incident (`/srv/project/_l172/evidence/vm104-hang-20261222/`), the
L175 desk read (`/srv/project/_l175/DESK-VM103-DEVLOST-20261222.md` §2.3-2.5), qdev-host main 6cd1a03, QMetal main
066df582e.

## FIX_CANDIDATE

- **Symptom and stage.** pve-asrock VM103, RX 6600, package qdev e308077 + QMetal 7cecb5d3f. An amdgpu ring timeout
  left QMetal's VkDevice lost (H-DEVLOST on every submit). The operator ran `reload <same libmlapi>`. qdev-host stopped
  the guest's vCPUs over QMP (22 ms), the plugin's suspend failed its flush (rc 3), and the old Session's stop never
  returned after `QUARANTINE_CLOSE where=stop`. The control socket stopped answering and the guest stayed paused until
  an operator sent QMP `cont`. Only a cold restart recovered.
- **What the report said.** The pre-reload `backend` reply (evidence `12-reload-precheck2.txt`) already carried
  `device_lost=1`: the B13-G4 token (qdev 83adade, in e308077) read from QMetal's `query_identity`, which returns
  `ml::Device::hasNativeDeviceLoss()`, the H-DEVLOST latch. `qmu_errors=0` because H-DEVLOST is logged at WARN. So the
  loss was visible in a structured token. The blind spot was the **reload admission**, which never read it, and the
  operator check, which looked at `qmu_errors`.
- **Expected (reference).** The reference never tears down or re-creates the device on a GPU fault. A faulting command
  buffer faults on its channel, and the device and its Session keep serving (desk §2.1). A host operation that cannot
  complete on the current device state must not take the guest down: the reload verb's existing contract is "a refused
  reload touches nothing" (the RELOAD-LIVE-REINIT guard, checked before the quiesce).
- **Actual.** The admission let a reload proceed whose first step, after the QMP stop, is the old Session's stop. On a
  lost device that stop waits for work roots that never reach a terminal (QMetal `qmu_wait_accepted_work_roots`; the
  QMetal-side holder is debt D-RELOAD-DEVLOST-HANG, lane L176 U1, and is RED at unit level as QMetal ctest
  `qmu_ordinary_async_submit_u8_9`).
- **Divergence boundary.** qdev-host `ctl_command` `reload` admission, before `reload_job_start` (the QMP stop) and
  before `reload_run` (quiesce + plugin reload).
- **Why this is the root of the blind admission, not a correlation.** Every reload form (plain hand-over, `--reset`,
  `--allow-guest-gpu-loss`, `--allow-unflushed`, `--vm-paused`) runs `pvg_backend_reload`, which stops the live Session.
  The live library at 066df582e has no lost-device drain, so each form can hang there. A refusal at the admission is
  the only point that leaves the vCPUs running and the Session untouched. This change does not repair the QMetal hang.
  It makes the hang unreachable through `reload`, and it says why.
- **The change.**
  1. qdev-host: a reload is refused, before the QMP stop and without reaching the plugin, when the report's structured
     prefix holds `device_lost=1` (or more than one `device_lost`, failing closed) and does not hold exactly one
     `lost_device_close=1`. The reply and the log name the reason. `device_lost=0`, `device_lost=?` (no identity) or no
     token (a backend without the identity table) is admitted as before.
  2. uniq-vgpu: the report gains `lost_device_close=0|1` right after `device_available`. It is bit 1 of the live
     library's `qmu_suspend_state_capabilities()` (`PVG_QMU_SUSPEND_CAP_LOST_DEVICE_CLOSE`). QMetal sets that bit once
     its Session closes after a device loss (U1 LOST-DEVICE-DRAIN). Until then every library reports 0, so a reload on
     a lost device is refused. After U1 lands, the same reload becomes the operator's recovery, with no further qdev
     change.
  - Not changed: `qmu_errors`/`gpu_restarts` counting (a log-level tap, not a state); no automatic recovery.
- **Verification plan.**
  - RED, then GREEN, on x86 and on aarch64 (qemu-aarch64 user mode):
    - `tools/test-reload-guard.sh` with test-v2-reload `T2_DEVLOST`: every refusal form; no QMP stop under a fake QMP;
      the admitted controls (capability, 0, ?, quoted, in path); the fail-closed duplicates.
    - `pvg_reset_rearm_test` I-R: the production `pvg_backend_report` names `lost_device_close` from capability bit 1,
      once, before `path=`, and bit 0 stays `handover_flush`'s.
  - Regression: `test-reload-vm-pause.sh`, `vfu-log-diag-test`, `run_a64v_guard_test.sh`,
    `tests/pve/test_backend_report.py`, and the uniq-vgpu export test (exactly `qdp_plugin_v1`).

## Remaining debt

- D-RELOAD-DEVLOST-HANG (QMetal U1): the lost Session's stop itself. Guest shutdown and qdev exit on a lost device can
  still hang in the same stop. This change covers only `reload`.
- D-DEVLOST-NO-RECOVERY (QMetal U2 B-LIVE): no in-Session recovery.
- `device_lost=?` (a library without the identity table, or an unavailable device, whose Session is not queried) is
  admitted as before. Whether the stop of an unavailable device's lost Session can hang is not established here.
