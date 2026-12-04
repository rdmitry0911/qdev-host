# B1b control audit — mains and preserved runtime first

- Local remote-tracking refs observed 2026-12-04: AppleVirgl `5baa25299fb410b5ecd3aae784d31df1b902c8b4`, qdev-host
  `b97c9204fc7a30c24256d84d40f3c56a01c9836d`, QMetal `96622ecceba2b6ab0e56835100bfa5c3013f52c6`, air2spirv
  `58b5e74ad4c853776cf4d255d8f6a23efaa415a9`. The coordinator's 15:40Z handoff records QEMU
  `8db57b2a3dda84a1234f1c1cb243bab3a6886a07`. Recheck origins before any integration.
- Preserved E2E-related package: arm64 f280/b97/AIR58 package SHA256
  `1c8190611c5e60a7cba8e5dd90296c7396f9b073e9d8b0373e7abe43e002cd5d` is **not** an asserted new run here; see coordinator's
  `AIR2SPIRV_INFO_CORRECTION_20261204T1510Z_QMETAL_MAIN_F280_RUNTIME_EVIDENCE.md`. That evidence is not a current-main
  tuple or a video E2E result. Preserve SMOKE-17 `757e7abd03d5108c7ff3a391a94ab3d7fdf41c8681e6c492f8919831e637d8f3`
  and the x86 v85 receipts at their original tuples. No VM, GPU or VPU run occurred in this lane.
- Code under test: qdev-host `12b33e60dcc0c009b7e9acef3c04319f6f386bdd`, tree
  `5af59352134dc5d79d387a695b43c67c4a8a2867`; branch `audit-fix/vt-v4l2-b1b-20261204T1548Z`, independently pushed
  and remote-verified. Its preserved parent is B1b `c7684af24d551e979942fad98a038586f88598dd`, on the unaccepted B1 R2
  `cd1b895d3e1efef5a2f81e4d905d4e3a0744c865`. Artifact hashes are in `BUILD-SHA256SUMS`; the plugin was built with
  `VT_LAVC=0` for a no-GPU plugin identity test, not for deployment. Receipts and exact bounded commands are `gk.tsv`.

## Decision and ordered blockers

1. Our log errors: AIR WG repair is active in another lane.
2. Guest-log errors: independent and not attributed to this video item.
3. Visible image defects: independent.
4. Hardware video: select B1b independently, behind B1 R2. The selected smallest coherent step is native readback and
   state-withdrawal closure, while leaving the driver/firmware and buffer-lifetime question open.

**HOLD / NON-DEPLOYABLE.** The current code still admits POC type 0 based on readback of a generic V4L2 control pair.
The pair alone does not establish one decode-order picture per submitted unit or ownership of returned reference
buffers. Do not merge this branch or use it for a guest/VPU run until the parent is accepted, the branch rebased and
the separately qualified admission/ownership contract reviewed. The code and log explicitly identify this hold.

The owner-installed iris `DC927330716BE35E391ABBF` receipts report 60/60 and 30/30 matching pictures for the named
clips on original candidate `c7684af`. They are positive evidence for that observed tuple, not proof for every driver,
stream or buffer lifetime. The executed binary/plugin hashes were not captured in that run. Preserve those results
with their original identities; no real-driver result is claimed for the audit fixes.

## Cycle, evidence and remaining decision

- Gap: `S_CTRL` input echo was mistaken for a returned effective value; partial control state could escape after failed
  withdrawal; type 1 was admitted without qualifying evidence; a test assumed success after a rejected SPS.
- Choice: use Linux control readback in the existing production path; add source-derived, deterministic boundary
  cases rather than a live device run. The double keeps the input structure unchanged while modeling adjusted state.
- RED: initial admission `21/22`; engine `65/72`, including adjusted ENABLE/DELAY and failed or ineffective
  withdrawal. A later probe-restoration discriminator was `68/71` before its correction (`probe-red.log`).
- GREEN: `final-admit.log` 22/22, `final-engine.log` 71/71, `final-asan.log` 71/71, plugin `final-identity.log` 37/0.
  These are CPU-only boundary / plugin checks; the test double is not driver, firmware, GPU or E2E evidence. The first
  identity link against the pre-existing root-tree VFU library failed because it lacked `vfu_irq_trigger_index`; the
  vendored VFU was then built in this isolated worktree and the identity build passed. Both outcomes are in `gk.tsv`.
- The probe reads before writing; it does not touch unreadable controls and confirms ENABLE withdrawn before close.
  An instance with unconfirmed control state is closed before STREAMON. POC type 1 is explicitly held in the shared
  SPS parser, including avcC and in-band entry paths. The rejected-SPS fixture ends at the rejected transition; it
  makes no claim about the next picture. The separately owned B1 R2 repair determines parameter recovery.
- Limitation: the probe verifies ENABLE disabled but does not restore the previous DELAY value. Whether the controls
  can have cross-fd/global effects is part of the unqualified driver-domain question; the generic candidate is not
  deployable on that basis.
- Wall time: the work began about 15:48Z; the initial shared-slot RED build took 168.3 s including memory/slot wait.
  The successful focused build took 7.4 s, the final CPU-only tests finished by 16:05Z; no parallel durations are
  added. The existing laptop receipts were reused, not rerun or relabeled.

**Owner/design choice:** (A) define and independently qualify a narrowly identified owner-installed iris driver,
firmware and stream domain, including reliable runtime identity, per-unit ordering and CAPTURE reference lifetime;
explicitly refuse reorder admission when that contract is not established; or (B) explicitly defer reordered type-0
streams and use the accepted type-2 baseline while that contract is obtained. The current branch implements neither
choice and must remain held. Do not invent an iris allowlist or infer a generic Linux guarantee.

**Next step:** after the separate B1 R2 parent is independently accepted, rebase this branch onto its exact accepted
head, reconcile its parameter-set behavior and rerun only affected native gates. Then resolve the owner/design choice,
obtain the corresponding source and runtime identity evidence, and request a fresh independent review. Main has not
been moved.
