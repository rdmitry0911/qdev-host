# UD1-W6: uniq-vgpu as a frozen shim plus a reloadable core; qdp v5 control passthrough (L9c)

Status: r2 (rework of audit ruling 20261203T104337Z, section 6), source-complete with tier-1 native evidence. Tier 2 (real libmlapi on a GPU) and every runtime gate are open.
Design: apple-virgl `analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md` (H-A); plan `analysis/20261203-UD1-PLAN-LOCKED.md`
sections 2-7.1. Lane receipt: apple-virgl `evidence/runs/ud1-w6-host-shim-20261203/RECEIPT.md`. QMAC gate receipts:
apple-virgl `evidence/runs/ud-qmac-qdevhost-20261203/w6/`.

## 1. Why

After VM103's last reboot (the LRP), any change to `uniq-vgpu.so` would cost a VM restart. qdev-host loads the plugin
NODELETE, copies its ops once, and libvfio-user keeps the callbacks the plugin registered. The replaceability boundary
therefore moves inside the plugin.

## 2. Contract

- **qdp.h ABI v5:** `control(priv, line, flags, const qdp_control_reply *reply)`. The reply may come from any thread,
  before or after `control()` returns; it is bounded to `QDP_CONTROL_REPLY_MAX` (4 KiB, one line, cut at 4095 bytes).
  Flags `QDP_CONTROL_QUIESCED`, `_VM_STOPPED`, `_ATTACHED` name the bracket the call runs in.
- **qdev-host verb** `core [--vm-stopped|--vm-paused] [--quiesced] LINE`: LINE goes to the plugin unparsed. One request
  in flight per control client; other clients and the device keep being served. `--quiesced` covers the synchronous
  call; `--vm-stopped` stops the vCPUs over `--vm-qmp` (shared and exclusive with the reload job) until the reply.
- **`plugins/uniq-vgpu/uvg-core.h`, shim<->core ABI v1** (`uvg_core_ops`, `uvg_shim_services`, `uvg_record`). It is
  frozen with the LRP: a later core gets no new shim service without a cold restart.
- **UVGH v1 record** (`uvg-record.[ch]`): tag/len/payload padded to 8, footer magic/version/len/CRC-32, must-understand
  (MU) bit per tag. An unknown MU tag refuses the successor at probe; an unknown optional tag is logged and skipped.
- **Shim (`uvg-shim.c`, libc only, frozen):** the qdp ops table (every op forwards to the active core), BAR0 and INTx
  trampolines, the guest RAM region registry, the core loader (unique-SONAME copy per reload, `RTLD_NOW|RTLD_LOCAL`;
  refuses DF_STATIC_TLS, DF_1_NODELETE, another ABI major, ops below the v1 size, a missing mandatory op, another
  envelope, before anything changes), the orchestrator with rollback, the shim's own control verbs (`status`, `abi`,
  `reload`), the report suffix.
- **Reload verbs:** `reload core:PATH[,qmu=LIB] [--reset]` goes through qdp v4 reload, so qdev-host's attached-guest
  guard, vCPU stop and quiesce bracket apply unchanged. `reload PATH` without `core:` stays the core's libmlapi reload.
- **Core (`uniq-vgpu-core.so`, reloadable):** today's plugin with `uvg_core_v1` instead of `qdp_plugin_v1`. Export
  writes every MU tag; create (boot or from a record) pulls the region replay through `svc->region_foreach`.
- tb-vga and apple-videotoolbox keep declaring qdp ABI 4 (their value at base), so a rebuild is not refused by an ABI-4
  qdev-host.

## 3. Implementation choices that differ from the FIX_CANDIDATE text (for review)

1. No `RTLD_DEEPBIND` for the core: its symbols are hidden; DEEPBIND would put the core's DT_NEEDED scope ahead of the
   process for malloc/free and libvfio-user. libmlapi copies stay DEEPBIND as before.
2. PCI config, MSI/INTx and BAR0 registration run in the core's boot creation (unchanged `pvg_pci_setup`) with the
   shim's trampolines. A successor never re-runs them; the record's CONFIG tag must equal the successor's args.
3. The region replay is pulled by the core inside create.
4. `describe()` returns a hint (`qmu=<libmlapi path>`) so the successor's probe preloads the predecessor's libmlapi.
5. The DISP-D1 dmabuf fd crosses as a record fd.
6. Residue: a reloaded core whose libmlapi copy retired cleanly is dlclosed; the boot core stays mapped
   (`core_resident=1`) until T-HA-RESIDUE-GPU decides otherwise.
7. qdp v5 `control` carries the bracket flags; replies are marshalled with `g_idle_add`.
8. The boot core never captures its libmlapi banner (pre-existing), so the optional STRINGS tag is excepted when a boot
   core's export is compared with a reloaded core's.

Bug found by T-HA-OUT and fixed: `pvg_stamp_unique_soname_copy` counted in a static of the core copy, so a reloaded
core named its first libmlapi copy like its predecessor's and dlopen returned the predecessor's instance. Every id
whose path or SONAME is already loaded (`RTLD_NOLOAD`) is now skipped.

## 4. Evidence identities

| Item | Value |
|---|---|
| base | qdev-host main 41f53da |
| RED | 92e0a52 (tests + contract headers; the monolith refuses `core=`, `core status` = unknown command) |
| GREEN | 81cf018, 4867bac, 0de8628, 602fb1f, 26331db, 2ef42d2, fe64410; tier 1 123/123 |
| doubles | in-test vfio-user client, 12 stub cores, a libmlapi double, a QMP double: boundary only, never E2E |

## 5. Holds and debts (not closed here)

- Tier 2 (`selftest --core-reload 30 ... --core-reload-nest`) on a GPU host other than CT119/hz-main: T-HA-LIVE,
  T-HA-NEST, T-HA-RESIDUE-GPU. Not yet written: T-HA-INFLIGHT, T-HA-MAPPER, T-HA-RB-GPU.
- Runtime step 9: cold start from a main package, ten bounded reloads on warm-4080, then VM145.
- Packaging (W10): the shim declares qdp ABI 5, so it ships with this qdev-host binary; `uniq-vgpu-core.so` goes outside
  `/usr/lib/qdev-host/plugins` (pve/qdev_pve.py lists every `*.so` there); the package lib dir must be writable for the
  unique core copy.
- W6b (apple-videotoolbox on the same pattern) needs the `uvg-core.h` region-trampoline extension before the freeze.
  Coordinator default D-VT-SESSIONS: a video core reload is deferred while decode sessions are live, with a timeout and
  an explicit refusal reply; live sessions are never dropped.
- Every core must answer or cancel pending asynchronous control replies before `export_state` returns.

## 6. r2: the four audit blockers (ruling 20261203T104337Z)

1. **One admission on both reload routes.** `core --quiesced [--vm-paused|--vm-stopped] reload core:X --reset` under
   an attached guest needs `--allow-guest-gpu-loss`, as qdev-host's `reload` verb does; the check comes before anything
   is loaded. qdev-host refuses every bracketed `core` line (`--quiesced`, `--vm-stopped`, `--vm-paused`) while a reload
   or a `--vm-stopped` job holds the guest's QMP stop; a plain line passes.
2. **Export terminal outcomes** (`uvg-core.h` `export_state`):

   | outcome | when | core afterwards | record | shim |
   |---|---|---|---|---|
   | REFUSED (< 0) | before willSuspend accepted (willSuspend refused, preconditions, a libmlapi without suspend and no `--reset`) | keeps serving, unchanged | none | successor retired; error |
   | EXPORTED (0) | state handed over, or `--reset` | only `retire()`; workers joined, producers ceased, Session destroyed | complete | successor created; `ok` (or rollback from the same record: "ROLLBACK OK" only when that restored the state) |
   | LOST (`UVG_EXPORT_LOST`) | past willSuspend: finishSuspend failed, a callback producer did not quiesce, the record writer failed | only `retire()`; own workers joined on every path; producers not quiescing = the core and its state stay mapped (`retire` > 0) | no Session state, IDENT flag LOST (a minimal record is retried), or none | never active, never `ok`: successor starts the guest protocol fresh (identity re-armed, handshake +1) and the reply is an error; a refusing successor rolls back to the exporter from the LOST record, also an error; no record = the device is down, resources freed once |

   Every control request a core accepted is answered before `export_state` returns.
3. **Record qualification.** The core refuses a repeated tag id, checks the record against the frozen v1 schema
   (`pvg_record_schema`) before it creates anything, and reads required fields with `uvg_f_req_*`; only fields a later
   version appends get versioned defaults. Required tags: IDENT (`ssu`), CONFIG (11 u), QMU_INSTANCE (`s`), SCANOUT
   (9 u), IRQ (11 u), PCI_ID (`u`), CURSOR (8 u, image bytes = width x height x 4 or empty, 2 u), DISPLAY (14 u),
   COUNTERS (16 u: reload count, handshake generation, cursor serial, scanout sequence, core generation, ...), VRAM
   (2 u). Optional: QMU_STATE (present exactly when IDENT's flags declare neither reset nor lost), STRINGS (4 s,
   default ""). Ownership: the record's fds (scanout memfd, DISP-D1 udmabuf) and maps (VRAM) become a creator's only on
   success; a refused creation leaves them to the record, and the rollback re-creates the exporter on the same ones.
   The core generation grows by one per reload.
4. **Private loader files.** `uvg-elf.c` (shim and core) checks the whole object before writing or loading anything
   (ELF64, host byte order and machine, ET_DYN, `e_phentsize == sizeof(Elf64_Phdr)`, program headers inside the file,
   one PT_DYNAMIC terminated by DT_NULL, DT_STRTAB/DT_STRSZ inside one PT_LOAD, DT_SONAME a string inside DT_STRSZ)
   and writes the copy to a private file created with `O_EXCL` beside the source (`<src>.uvgc-XXXXXX`,
   `<src>.pvgns-XXXXXX`): `$ORIGIN` still resolves, the per-process SONAME rule stays, and no other process's or earlier
   load's file is truncated, overwritten or unlinked.

r2 identities: RED 9fed2da (186 checks, 45 failures on the r1 implementation), test adjustments 9cb2fc6, GREEN 198b95e
(tier 1 187/0). New seams (test builds and the libmlapi double only): one-shot faults under `UVG_TEST_FAULT_DIR`.
