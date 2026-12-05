# L49 KMS-ZC-SCALE native receipts (2026-12-05, host CT119 x86_64, cc 14.2.0, libdrm 2.4.124, glib 2.84.4)

These are boundary-double native tests only. There is no DRM device, GPU, panel or guest. The run on the VM 102
stand has not been done and is scheduled by the coordinator.

| Gate | Source | Result |
|---|---|---|
| `make kms-zc-scale-test` (SC-01..15) | RED: test 830b4fd + origin/main 6bd8949 `kms-sink.c` | 47 checks, **34 failed** |
| `make kms-zc-scale-test` | GREEN: 44c7f3e | 47 checks, 0 failed |
| `tools/kms-cursor-test` | 44c7f3e (with the test hooks compiled in, undefined) | 98 / 0 |
| `make kms-cursor-e01` (every 3-event sequence x one refusal) | 44c7f3e | 171366 runs, 0 failed (about 2 min) |
| `make kms-dump-test` | 44c7f3e | 7 / 0 |
| `make kms-preferred-fallback-test` | 44c7f3e | 11 / 0 |
| `tools/run-kms-zc-flip-test.sh` (KMS-ZC-FLIP-01, derived doubles) | 44c7f3e | 16 / 0 |
| ASan+UBSan (`-O1 -fsanitize=address,undefined`): scale / cursor / preferred-fallback | 44c7f3e | 47/0, 98/0, 11/0; no sanitizer report |
| `make qdev-host` (x86_64) | 44c7f3e | builds without warnings |

## R2 (QMAC 20261205T133721Z items 1-3): tests af43a2f, fix 281298a

| Gate | Source | Result |
|---|---|---|
| `make kms-zc-scale-test` (SC-01..26) | RED: R2 tests + R1 `kms-sink.c` 44c7f3e | 69 checks, **14 failed** (SC-16/17/18, SC-20/21 x2 each, SC-22, SC-24, SC-25 x2, SC-26 x2) |
| `make kms-zc-scale-test` | GREEN: 281298a | 69 / 0 |
| `tools/kms-cursor-test`; `--e01`; `--dump`; preferred-fallback; `run-kms-zc-flip-test.sh` | 281298a | 98/0; 171366 runs / 0 failed; 7/0; 11/0; 16/0 |
| ASan+UBSan scale / cursor | 281298a | 69/0, 98/0; no sanitizer report |
| `make qdev-host` (x86_64) | 281298a | builds |
| arm64 `kms-sink.o` object compile (clang `--target=aarch64-linux-gnu`, sysroot `_sysroot-trixie-arm64-20261128`) | 281298a | no warnings. This is not the arm64 package build, which remains a deployment gate. |

The R1 rows above keep their original scope. The R2 GREEN run includes the 47 R1 checks unchanged.

## R3 (QMAC 20261205T141828Z item 1; item 2 = auditor donor 52c878f, see below): tests 8194ef6, fix 66521ae

| Gate | Source | Result |
|---|---|---|
| `make kms-zc-scale-test` (SC-01..29) | RED: R3 tests + R2/donor `kms-sink.c` 52c878f | 79 checks, **10 failed**: SC-21 x4, SC-28 x4, SC-29 x2 |
| `make kms-zc-scale-host-test` (SH-01..04) | RED: the same | 11 checks, **9 failed**. SH-01 had 1 fetch violation and 1 write violation: slot 0 on screen left the pair {1,2} and was written. SH-04 had 1 fetch violation. |
| `make kms-zc-scale-test` | GREEN 66521ae | 79 / 0 |
| `make kms-zc-scale-host-test` | GREEN 66521ae | 11 / 0 (test run 0.04 s) |
| `tools/kms-cursor-test`; `--e01`; `--dump`; preferred-fallback; `run-kms-zc-flip-test.sh` | 66521ae | 98/0; 171366 runs / 0 failed; 7/0; 11/0; 16/0 |
| ASan+UBSan: scale / cursor / host dispatch | 66521ae | 79/0, 98/0, 11/0; no sanitizer report |
| `make qdev-host` (x86_64) | 66521ae | builds |
| arm64 `kms-sink.o` object compile (as in R2) | 66521ae | no warnings. This is not the package build. |

**Changed expectation.** The R2 SC-21 expectation was "copy refused: the old import stays, the gate opens". The
auditor rejected it; SC-21 now pins "CRTC off, then resume", and SC-28 pins the both-refused state. The other R2
expectations are unchanged, and the R2 and R1 rows above keep their scope.

**E-01 wall time.** The run took 10 min 15 s, about 2 min normally, because it ran alongside the sanitizer and
host-test builds.

**Not run: two existing harness scripts.** `tools/run-kms-host-fetch-contract-test.sh` (no link of
`qdp-host-async.c` / `qdp-log-format.c`) and `tools/run-kms-zc-negotiation-test.sh` (its default VFU path has old
headers) do not build. The cause is in the scripts, which this unit does not change (neither are `qdev-host.c` or their
test sources), so they were not run.

## How the RED was built

The RED build uses `git archive origin/main kms-sink.c kms-sink.h screen-dump.[ch] ppm-format.h` together with the
test commit's `tools/kms-cursor-test.c` and `tools/kms-zc-scale-test.c`. The failing rows are SC-01..06 (no atomic
commit; the copy path), SC-07/08 (not scaled), the SC-09 log line and the later scaled retry, SC-10, and SC-11..13
(the cursor is not scaled).

## Read-only stand facts used as model inputs (172.16.66.180, `/sys/kernel/debug/dri/2`)

**Platform.** Kernel 7.3.5-1-pve; `msm_dpu` hardware revision 0xc0020000; the 7.3 catalog for it is
`dpu_12_2_glymur.h`.

**Planes.** plane-0 (the primary plane of crtc-0) scans fb 121: 2880x1800, XR24, allocated by qdev-host, not imported
(the copy path is configured). It uses `sspp_8`, which is DMA0. Cursor plane-8 uses `sspp_9` (DMA1), not its static
DMA4. That shows virtual planes are on.

**Scalers.** SSPPs 1-4 (VIG) have a `scaler_blk` whose register 0x4a00 reads 0x00003004 (QSEED). SSPPs 9-14 (DMA)
have no scaler.

**CRTC.** crtc-0 mode is `"2880x1800": 120 709633`, and `background_color` is ffff000000000000 (opaque black).

## Auditor-owned edge-hotspot repair

SC-27 fits the 128x64 source glyph to 64x32 on the software-model cursor plane. It checks every glyph pixel and
the screen position (618,272) after mapping the last source pixel (127,63) to the visible hotspot (63,31).

| Source | Result | Runner SHA-256 |
|---|---|---|
| RED `a3fb864cfdfa84baf30e081ba0fad86282019551`, test-only on R2 `ec5440d644aa59469e6061d1be795985519f71fb` | 70 checks, 1 failure, exit 1. SC-27 found a correct glyph and hotspot (64,32), outside its visible extent. | `210d68396fec7c7090d49975a5fb633448d9a3259186143447ab262aee0dab5b` |
| GREEN `54877576cfde213db3a5cd84bccd13bcce6c27f2` | 70 checks, 0 failures, exit 0. SC-27 found zero different glyph pixels, hotspot (63,31), and top-left (555,241). | `fd68ec72ac61f1dfa5269402d32967f95167e2fa4ba856022e97c6cf15b7e15d` |

Both runs used the identical test source, SHA-256 `be2509a7a353e738a0df6c96d9c6bb7b706ac424c1227ae688caf12df9cf2b93`,
on x86_64 with cc 14.2.0, libdrm 2.4.124 and glib 2.84.4. The bounded builds used `make tools/kms-zc-scale-test`.
Build plus native test took 1.553 s for RED and 1.578 s for GREEN. The runners, source hashes and logs are retained at
`/srv/project/_audit_l49_edge_hotspot_evidence_20261205T1419Z`.

This verifies the cursor change against the native DRM software model. Producer custody after a refused replacement,
the arm64 package and VM 102 deployment verification remain open.

## QMAC audit fix for R3 mode-change custody

Base candidate `b92ef0a5e42eb613bb721248301c20e96364bb7e`, tree `02af095b17fb4765c8a801f36871e0d544725910`,
on qdev-host main `6bd89490ff7cee35b6fd35184b905c8374fc7764`. Worktree branch
`audit-fix/l49-mode-fetch-custody-20261205`.

| Source | Tree | Native result |
|---|---|---|
| RED `873f298e4ad3656905ed5027d12b1a8a87ad7ca1`, test-only on R3 | `32fa512069ae466c63c98556b4d30f90fe325bb8` | Host 20 checks, **8 failed**, exit 1. SH-05 and SH-08 each report one fetch and one write violation with slot 0 on screen. SH-06 and SH-07 each fail the off and recovery checks. |
| GREEN `13dd1361c2f198d822cc201c177f483420ee3f59` | `d5b25cb35c6dec5dfd0f098367c3448ec781eb43` | Host 20/0, scale 79/0, legacy zero-copy flip 16/0. ASan+UBSan host 20/0 with no report. The x86_64 qdev-host build succeeds. |

| Case | Qualification |
|---|---|
| SH-05 | Shrink from 64x48 to 56x48 within the same memfd. After refusal of the replacement, copy, and off, slot 0 stays scanned and in the retain-two pair across two watchdog retries. Copy acknowledgement releases imports before the queued fetch. |
| SH-06 | The smaller mode's copy is refused and the CRTC off is acknowledged. The old import is released before deferred fetch. The next frame recovers in copied mode. |
| SH-07 | An explicit guest off is refused. The watchdog retries off while the old slot remains protected. An acknowledged off releases the import, and only an explicit on restarts scanout. |
| SH-08 | A second fd for the same memfd takes the host's mode classification while the sink uses an asynchronous flip. Slot 0 stays protected until vblank, which then releases the queued fetch. |

SH-04 still tests an idle callback racing a later flip. When off holds the gate until its deferred acknowledgement
callback, the harness first delivers that callback and leaves the subsequent on callback queued for the race. The
legacy Z-10 through Z-12 checks separately cover a distinct backing identity.

The RED and GREEN host test blob is `cd35f1152d0dbe03cb016d104705ce32acb43fed`. Both runs use Linux x86_64,
Debian cc 14.2.0-19, glib 2.84.4 and libdrm 2.4.124. The host runner uses the local native VFU build from vendored
tree `04dfee741a94d869ad91cfba8c9051731ad8a084` and the generated Display1 files from the same XML input.
Build and test commands use deadlines. The host uses `tools/run-kms-zc-scale-host-test.sh`, the scale uses
`make kms-zc-scale-test`, and the legacy test uses `tools/run-kms-zc-flip-test.sh`. The sanitized host adds
`-fsanitize=address,undefined -fno-omit-frame-pointer`.

Raw logs and binary digests are retained at `/srv/project/_audit_l49_mode_fetch_custody_evidence_20261205`.
The RED and GREEN host runner SHA-256 values are
`c823e137976da835654c8d277613de7dbed3f7cc1b5bb803d8cefc4e47a43d58` and
`a29378cb9c666e6d27e6f328754f62cdbd26595a1c9aa5c080e3110e5f822b82`.
The host test execution took under 0.01 s at the runner's timing resolution, and 0.03 s with sanitizers.

The tests use the production host dispatch and KMS sink with producer and kernel doubles. The physical output,
guest logs, and main-built arm64 package remain deployment gates. Idle recovery after an acknowledged fallback off
remains open.
