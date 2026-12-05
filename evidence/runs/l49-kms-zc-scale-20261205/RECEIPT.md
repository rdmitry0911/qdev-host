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

The R1 rows below keep their original scope. The R2 GREEN run includes the 47 R1 checks unchanged.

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
