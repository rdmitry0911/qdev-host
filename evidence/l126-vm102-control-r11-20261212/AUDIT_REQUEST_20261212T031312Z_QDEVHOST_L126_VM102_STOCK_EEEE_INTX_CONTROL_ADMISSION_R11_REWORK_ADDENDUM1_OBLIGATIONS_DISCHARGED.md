# ADDENDUM 1 to AUDIT_REQUEST_20261212T031129Z (L126 R11 REWORK refile): the inherited hard-stop obligations are discharged: NONE pending

- **Lane:** L126. Filed 2026-12-12T03:13:12Z, at the coordinator's request.
- **Addendum to:** `AUDIT_REQUEST_20261212T031129Z_QDEVHOST_L126_VM102_STOCK_EEEE_INTX_CONTROL_ADMISSION_R11_REWORK_F1_F2_SUPERSEDES_015509Z.md` (sha `402dda64…`).

**Correction.** The 031129Z request's "Retained" section says A1 must discharge `restart-20261211T224738Z-1540846` (pre-stop `18D28B29-3585-4DB7-9C85-25FFEB9792F6`) and `restart-20261211T232036Z-1580110` (pre-stop `C871A1E5-DB37-48FF-B546-6E3DDF9F0EFB`). That is out of date. Both obligations are **NONE, discharged by L117 R5p A0**, so A1 discharges nothing.

**Evidence.** I checked this on read-only copies taken from the stand at 2026-12-12T03:12:35Z (ssh `cat`, nothing written there):
- **Recovery receipt** `/root/uvg/l117/recovery-A0.receipt` (sha `11f41fa37d2507058bb4981a250fa8ffb7d0f41d90aebb59a544a20987711516`, written 23:38Z):
  - `RECOVERY QUALIFYING arm=A0 bootuuid=6465A3CA-D463-46BF-9E19-5C9C30B26A97 join=join-settings-A0-20261211T233159Z-1594330.txt`
  - `DISCHARGES rid=restart-20261211T224738Z-1540846,restart-20261211T232036Z-1580110 prestop_bootuuid=18D28B29-3585-4DB7-9C85-25FFEB9792F6,C871A1E5-DB37-48FF-B546-6E3DDF9F0EFB`
- **Both STAND-STATE files** hold the same two lines:
  - `/root/gl-arm64-lane/STAND-STATE.txt`: 768 lines, copy sha `97599f91…`.
  - `/root/uvg/STAND-STATE.txt`: 90 lines, copy sha `9e25206c…`.
  - The two lines:
    - the L117 R5p W7 handoff at `2026-12-12T00:26:57Z`, "no hard-stop obligation is pending from this window";
    - the coordinator's done line at `2026-12-12T00:27:43Z`, "A0 receipt 11f41fa3 discharged restart-20261211T224738Z-1540846 and restart-20261211T232036Z-1580110".
- **The pinned S0 reader agrees.** I ran the pinned monitor (`6c0e392f`) `pending --ss <copy1> --ss <copy2>` on those copies. It printed `PRIOR BOOT CHECK: none pending (both handoffs agree)`, with `ok: true`, `pending: false` and `prior_bootuuids: []`. Its only `restart_ids` entry is the R5p W7 terminal restart `restart-20261212T002657Z-1653895`, which is not pending.

**What this means for the run.** With these files, S0 records no prior pending boot (`prior-pending.json`: `pending: false`), so A1's boot check has no prior obligation to discharge. There are no code or pin changes. The rest of the 031129Z request is unchanged. That includes the reconciliation of both handoffs before GO, which this addendum's reading feeds. If the files change before S0, the reader in S0 is the authority.
