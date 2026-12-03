# UD1 GL pair auditor-owned work, 2026-12-03

## Baselines and scope
- Published qdev-host origin/main `41f53da34afe38aaaa6e00d5d9b14c4ae09a262a`; local main checkout is stale `18caa5a` and must not be used as integration authority without reconciliation.
- Other published main/build tuple at last admitted v84: QMetal `37ac7106c`, air2spirv `58b5e74`, AppleVirgl build `d69e0ed14`; x86 receipt AppleVirgl `443b542bef:evidence/runs/main-v84-prep/MAIN-E2E-RECEIPT-v84.md`. Arm64 SMOKE-17PRE receipt `70cc627a0:evidence/runs/arm64-package-20261128/smoke17pre-20261203/RECEIPT.md`; alias errors and GPU restarts remain.
- GL trust r2 `0771413` is the exact prefix of stacked GL-only r2 `2216e54`; exact former rulings are QMetal status files `...134936Z_QDEVHOST_UD1_W1_GL_TRUST_R2.md` and `...135856Z_QDEVHOST_UD1_W2_GL_ONLY_R2.md`. Worktree `/srv/project/_audit_ud1_gl_pair_r2_20261203T2132Z`, branch `audit-fix/ud1-gl-pair-r2-20261203T2132Z`; no lane worktree changed.

## Blocker ordering and cycle
1. Host logs: arm64 alias refusals observed on SMOKE-17PRE; parent owns ALIAS r7, no interference.
2. Guest logs: arm64 GPU restart storm observed; causal repair under parent.
3. Visible: black toolbar blobs observed, attribution remains open.
4. Independent GL source audit: seven W1 and thirteen W2 ruling items; these include observed filesystem and interface defects, plus live trust and runtime holds. No new runtime claim.

Selected independent repair: W1 publication outcomes and destination aliasing (ruling W1 items 1 and 2). Hypothesis: a single opened parent-directory identity, dirfd-relative serialization, staging and rename prevent conflicting aliases from using different locks; explicit post-rename durability-unknown outcome distinguishes a visible update from a pre-rename refusal. This is a shared boundary for the stacked candidate and needs only deterministic filesystem tests, no guest/GPU. Decision and Pareto: it has direct reproduction, a small coherent scope and no contention with parent's critical path. Encode tests against the old candidate, then repair and run the same tests and applicable regression checks under `gk.sh`.

Retain unmodified earlier source receipts: AppleVirgl `4a284c9f33:evidence/runs/ud-qmac-qdevhost-20261203/{w1-trust-r2,w2-glonly-r2}/`; their original results apply only to their named trees and unchanged cases. Candidate runtime, actual IORegistry rendering and gate consumption are not established by those component doubles. Baseline for remaining defects: all W1 items 1-7 and W2 items 1-13 remain open until individually evidenced.

Counter: unsuccessful root-localization / root-fix runtime attempts in this audit: 0. No runtime attempted.

### Cycle result, publication
- Identical test file SHA-256 `37e2e9535feaf96ebf97bf79b426af0b33531ceefddb50810aa098553d72a758` against old production 2216e54: 4 tests, 2 expected failures (directory-sync outcome and alias serialization); RED log `trust-publication-final-RED.log`, gk receipt `trust-publication-final-RED-2216e54`, 0.2 s, no leftovers.
- Same test against repair: 4/4 pass, including pre-rename fsync failure and temp-name collision; GREEN `trust-publication-final-GREEN.log`, receipt `trust-publication-final-GREEN-working`, 0.7 s, no leftovers.
- Source and tests in one commit `1e2e56b` on candidate `2216e54`. The behavioral repair addresses W1 items 1 and 2, not the remaining W1 identity, namespace and I/O defects or W2 transition defects. Documentation also corrects the empty-block description (W1 item 7); runtime remains a hold.
- Next: bounded full applicable trust/wrapper component regressions with existing qdev-gate/gk tools, monitoring the build filesystem and project floor; independent parent review and any subsequent integration remain with parent. The two target failures are reproduced and repaired, but this is not an approval to merge the full stacked candidate.

### New cycle: input and package path identity
- Blockers remain host alias errors, guest restarts, visible defects, and the independent GL audit, in that order. Parent owns the first three; this source-only path issue does not consume its resources.
- Gap: on `1e2e56b`, `cdhash_of_bundle` and `add_gl` call `abspath` before the kernel follows a parent symlink followed by `..`. A disposable two-bundle check (gk `trust-input-alias-observation`, `bundle-alias-observation.log`) showed the trust writer publishing the identity of B even though the supplied path resolves to A; the packager refused A's matching SHA while reporting B's. Its output directory is normalized in the same manner, an additional path-identity risk to check.
- Hypothesis: leave supplied paths for the kernel to resolve, as with the directory-FD publication repair, rather than first normalizing them lexically. Encode a CLI test for the actual resolved object and package destination, verify RED on exact old production and GREEN on the repaired code. This is a separate, directly demonstrated identity boundary and needs no GPU.
- `00d7921` adds the independently reproduced input/output path identity repair with the identical four-case test RED on `2216e54` and GREEN on the working repair. The final clean-tree gate passed 4 publication + 4 path + 153 trust + 207 bundle checks in 25.2 s, 0 group leftovers. See `HANDOFF.md` for exact SHA identities, per-ruling debt and the real guest/gate hold.
