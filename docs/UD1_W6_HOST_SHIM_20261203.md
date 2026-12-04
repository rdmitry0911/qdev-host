# UD1-W6: uniq-vgpu as a frozen shim plus a reloadable core; qdp v5 control passthrough (L9c)

Status: r4 (rework of ruling 20261203T131554Z, section 8; r3 section 7; r2 section 6), source-complete with tier-1 native evidence and tier 2 with the real libmlapi (QMetal ec9e59932) on the RX 6600 (RADV: r3 430/0, r4 496/0) and the RTX 4080 (NVIDIA 590.48: r4 496/0), plus the VM145 live leg (section 8). Open: the runtime gates of section 5 (step 9 rehearsal, eeee control, eee1 preflight), W6b, W10.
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

- Tier 2: T-HA-LIVE, T-HA-NEST, T-HA-RESIDUE-GPU, T-HA-INFLIGHT, T-HA-MAPPER and T-HA-RB-GPU are written and pass on the
  RX 6600 (r3 430/0, r4 496/0) and the RTX 4080 (r4 496/0, 30 core cycles past NVIDIA's former cycle 26; section 8).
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
   | LOST (`UVG_EXPORT_LOST`) | past willSuspend: finishSuspend failed, a callback producer did not quiesce, the record writer failed | only `retire()`; an OK producer barrier joins workers; on a non-OK barrier the core, Session, backing and workers stay live (`retire` > 0) | no Session state, IDENT flag LOST (a minimal record is retried), or none | never active, never `ok`: successor starts the guest protocol fresh (identity re-armed, handshake +1) and the reply is an error; a refusing successor rolls back to the exporter from the LOST record, also an error; no record = the device is down; resources remain retained where a producer has not quiesced |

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

## 7. r3: rulings 20261203T112705Z and 20261203T114909Z (complete list), the W7K cross-component item, tier 2

Each item, as implemented (tier-1 case ids in `shim_core_test.c`):

1. **Producer ownership.** Only an OK producer barrier authorizes `qmu_destroy` (QMetal ec9e59932). In the export and the
   refused-creation unwind the core does not rethrow mid-reload: a non-OK status keeps the Session, its backing and the
   core's state (stuck list), the reload answers an explicit terminal (device down), and the stored exception is
   rethrown unchanged at process exit: the shim calls `teardown(NULL)` on each retired core it kept mapped (uvg-core.h).
   A failed creation whose Session is stuck returns `-ENOTRECOVERABLE`: the shim marks the record adopted (its backing
   pinned), never rolls back onto it. S6d.1-S6d.9.
2. **Partial worker start.** Render threads are counted when started and joined exactly. S6b.16/17.
3. **DMA replay.** The shim keeps copies of the host's regions; a lost registry entry refuses core reloads; the
   successor maps every replayed region strictly or refuses. S5c.5, S6b.18.
4. **Rollback labels.** "ROLLBACK OK" only for a rollback that resumed saved state; a reset record or a LOST record
   rolls back as a fresh start, reported as such. S3.20/21/27/28, S6b.6/7.
5. **Record identities.** fd/map counts and indices, scanout slots inside the record-owned memfd, front/held, frame
   inside a slot, udmabuf extent, VRAM map length against CONFIG, IRQ index, display geometry, accepted ui_info,
   absolute QMU_INSTANCE path; checked before any creation. S6c.
6. **Load identity.** One read of a donor, flags checked on that snapshot, exactly those bytes written to a private
   `O_EXCL` image that is loaded (boot core too) and checked by inode after `dlopen`. Every libmlapi load keeps its
   image descriptor (the base instance's verified against `/proc/self/maps`); the record carries it (QMU_INSTANCE v1 =
   path + image index) and a rollback loads those bytes, never a reread of the path. S2/S2b/S2c, S6.20, S6b.19.
7. **Display mode.** A failed re-install of the accepted ui_info list refuses a creation and clears the accepted state.
   **W7K cross-component:** before a resume from a libmlapi that exports `qmu_display_attach` (its suspend state carries
   the client's whole list, QMetal UD2-W7K r3 tag 7 format 2) the core re-installs nothing; a fresh Session or an older
   instance re-installs the single accepted mode. Chosen over re-installing the full list: the core holds only the single
   accepted mode, the list is QMetal device state. S6b.8b/c, S6e.
8. **No fake quiesce.** qdev-host refuses `core --quiesced` for a plugin without a quiesce op. S5c.1/2.
9. **Allocations.** Shim allocations are checked (refusals before any hand-over; no silent default-core fallback); the
   Session-state copy is a checked allocation whose failure is LOST; tag lengths qualified before narrowing; the UVGH
   reader checks padded lengths in 64 bits. S5c.3/4, S6b.14/15.
10. **Retirement.** A clean retirement frees the PvgMemory live wrapper and dlcloses a swap's descriptor. S6b.20/21.
11. **Harness.** VT smoke expects ABI 4. The tier-2 selftest uses stamped root commands (CmdMapMemory2 0x39: QMetal
    signals its stamp; NOP 0x03 is the reference CmdDeprecated selector), checks target stamps, held IRQ delivery after
    resume, scanout resource identity (inode), mode and contents, counts private core images in the residue and requires
    >= 30 cycles; a missing nested-reload path fails.

Test seams (never in a shipped build): one-shot faults under `UVG_TEST_FAULT_DIR` in the libmlapi double (with a C++
half for the exact stored exception), the -extra core and the shim's test build `uniq-vgpu-shim-faults.so`; the
test-v2 variant `test-v5-noquiesce.so`; the W7K-shaped double `test-mlapi-w7k`.

Tier 2 (RX 6600, RADV, real libmlapi QMetal ec9e59932; apple-virgl `evidence/runs/ud1-w6-tier2-20261203/`): the selftest
with 30 core reloads (T-HA-LIVE), 15 nested libmlapi reloads (T-HA-NEST), residue flat (T-HA-RESIDUE-GPU), 10d and 10e-m as
core reloads (T-HA-INFLIGHT, T-HA-MAPPER handover) and T-HA-RB-GPU: 430 checks, 0 failures. VM145 (25G342) live: eight
reloads through the shim on both routes (N->N twice, N->N', nested libmlapi, back to N, a refusing successor with ROLLBACK
OK, the v5 route, the v5 reset refusal): WindowServer pid and boot time unchanged, frames advancing after R2-R8.
Open: after R1 (the first reload, ~86 s after boot) no frame was counted in the 6.6 s window (R2-R8 ~40-48 frames/s, v83
control ~46 frames/s idle); unattributed. RTX 4080 tier 2 not run.

## 8. r4: ruling 20261203T131554Z (complete list of 9 items) and the whole-domain sweep

Tier-1 case ids in `shim_core_test.c`; tier 2 in `selftest.c` step 10h.

1. **Live-owner reachability through a non-OK barrier.** A refused creation keeps the record's VRAM and scanout as its
   Session's view until that Session's producer barrier returns: `pvg_read_vram` keeps answering (S6d.10, an admitted
   producer reads VRAM at the barrier, rc 0). After an OK barrier the creator forgets them (never closes or unmaps
   them). On a non-OK barrier (export or refused creation) nothing its callbacks reach is stopped or joined: the backing,
   the device loop and the render/present workers keep serving the retained Session until process exit (S6d.11-13: a
   retained producer reads VRAM and submits `cursor_show`, whose device-loop job runs). Supersedes the r2 table's "own
   workers joined on every path" (section 6 item 2) for a non-OK barrier; with an OK barrier they are joined first.
2. **QMP bracket (qdev-host.c).** The monitor path is refused before connect when empty or longer than `sun_path`;
   every QMP command ends OK, REFUSED, NOT_SENT or LOST; the monitor's identity is its peer pid at the first connect;
   a LOST stop or cont is reconciled on the same path and pid (`query-status`); the v4 job releases `reload_job` and its
   monitor fd before the client's queued lines run. S5b.6-9; outcome table in 8.b.
3. **Admitted library path.** Every libmlapi load (probe `qmu=`, hint, nested reload, rollback) admits one absolute path
   (`pvg_admit_path`: a relative spelling resolved against the working directory once, before the read); the image is
   read from it, `QMU_INSTANCE` carries it, rollbacks load the kept image under it. An explicit `qmu=` option reaches
   synchronous probe without truncation, and the predecessor's qmu hint has room for a full admitted path.
   S6f.1-4, S6f.8-10.
4. **Rollback image before the cut.** `uvg_elf_handle_is_file(handle, fd)`: the mapping of this process that holds the
   object's own dynamic section (its link map's `l_ld`) has the image's device and inode; no pathname spelling takes part.
   It qualifies the base instance (`pvg_open_mapped_image`), every libmlapi copy and every core image. `export_state`
   and a stateful libmlapi reload refuse before willSuspend (nothing changed) when no image is pinned or its descriptor
   (and, nested, the predecessor's and successor's paths) cannot be reserved. S6f.5-7, S6b.19.
5. **v1 framing and geometry in the wire domain.** `uvg_r_check` refuses nonzero footer flags and a nonzero padding byte;
   `pvg_record_identities` bounds every field the creator narrows before adoption (8.d). S6c.11-18.
6. **Display-list continuation.** `pvg_state_carries_display_list`: the resumed state ends in a well-framed QMXT
   extension holding exactly one kExtDisplayAttach (7) record (ported from QMetal 07e0c7e8a
   `src/unified/qmu_suspend_state.cpp` `ext_find` :349 and `crc32_ieee` :318; format in `qmu_suspend_state.h` :140-166).
   The list continues only when the state carries it AND the instance exports `qmu_display_attach` (the consumer). Such a
   Session gets no list before its resume: `pvg_create_session` skips the configured display-ppi list (a construction
   default that QMetal 07e0c7e8a would take for newer client input) and the single accepted mode is not re-installed.
   Every other Session (fresh, a legacy state, an older instance) gets the accepted mode before any resume, and its
   failure refuses the creation on both routes (the nested route's `(void)` is gone: it rolls back to the predecessor
   with the same state, the rollback's producer barrier outcome checked, the predecessor's accepted client state
   restored). S6e.4 (legacy -> W7K: replayed), S6e.5-7 (W7K -> W7K with display-ppi and a differing list: nothing
   installed before the resume, core route, nested route, rollback), S6e.8/9 (nested replay refusal and rollback).
   The W7K-specific branch is isolated in `pvg_resume_continues_display_list`; with a QMetal without tag 7 (the v83
   ec9e59932) it is inactive and the legacy contract (replay before resume) holds.
7. **Boot admission.** The shim admits one absolute core path through snapshot and dlopen (`shim_admit_path`); the
   default core is the shim's own sibling or setup refuses (no other basename); a boot create returning 0 without a
   device is refused as at a reload; the unique core SONAME counter refuses past six hex digits. S2e.1-4.
8. **Exhaustion past the hand-over.** Checked allocations with one qualified outcome (8.a). S6g.1-8.
9. **Contract text and real-GPU assertions.** `uvg-core.h`: a stored producer exception is delivered by `teardown(NULL)`
   at exit, never from `export_state`; the failed-creation and LOST texts name what keeps serving. This document's
   status and section 5 now agree with sections 7 and 8. Tier-2 10h: `scanout_digest` reports validity (an unreadable
   or empty image fails; equal invalid digests never pass); per core handover (and in T-HA-RB-GPU) the guest-visible mode
   list (`IOSFC_CMD` 0/1 -> `IOSFC_DATA`) and the core's accepted ui_info (`core info`) are unchanged against a 1680x1050
   list accepted before the cycles, with no ui_info refusal or plugin [ERROR], and the guest-visible PCI/firmware
   identity is unchanged with no re-arm.

Test seams (test builds only, never shipped): -extra core faults `image_pin`, `image_dup`, the writer's `wide_stride`,
`wide_offset`, `wide_ui`, `wide_fb`, `bad_bool`, `wide_cursor`, `footer_flags`, `entry_pad`, `with_cursor`, and the
allocation faults `probe_state_alloc`, `state_alloc`, `path_alloc`, `cursor_alloc`, `region_alloc`, `live_alloc`,
`table_alloc`, `nested_blob_alloc` (the request made unsatisfiable, SIZE_MAX / 2); libmlapi double faults
`will_resume_vread`, `will_resume_stuck_loop`, `quiesce_producers_loop`; the W7K double's QMXT tag 7 (QMetal
`ext_append`); stub `nullpriv`; the shim test build's `shim_default_alloc`.

### 8.a Allocations on the refusal and terminal paths

| path | acquisition | r4 | outcome on exhaustion |
|---|---|---|---|
| shim setup | EDID copy, args, default core path (asprintf), ShimCore + path | checked | setup refused (S2e.3) |
| shim reload | successor ShimCore + path, control args | checked | refused before any hand-over (S5c.3/4) |
| shim registry | region copy array (realloc) | checked | registry lost: every later core reload refused (S5c.5) |
| core probe | device state (calloc), plugin args (strdup), spirv dir | checked | probe refused, nothing changed (S6g.7) |
| core probe/create | libmlapi snapshot (uvg-elf malloc), private copy | checked | refused |
| core create from a record | device state, plugin args | checked | refused, rollback onto the record (S6g.1) |
| core create from a record | libmlapi path copy | checked, before the instance switch | refused, rollback (S6g.2) |
| core create from a record | cursor image | checked | refused, rollback (S6g.3) |
| core create from a record | strict replay: region, live registry, table (`pvg_memory_reserve`) | checked, reserved before anything is inserted | region refused, creation refused, rollback (S6g.4-6) |
| core export | Session state copy | checked | LOST (S6b.14) |
| core export | record writer (uvg_wbuf realloc) | checked | minimal LOST record, else none (S6b.10, S6c) |
| core export | rollback image descriptor (fcntl dup) | before willSuspend | REFUSED (S6f.7) |
| nested reload | predecessor path, successor path, rollback image | before willSuspend | refused, nothing changed |
| nested reload | Session state copy | checked | a loss as a failed finishSuspend (S6g.8) |
| core log | body/final line formatting, queue entry | checked | the line is dropped and counted (`log_dropped`); QMetal error severity is counted even when formatting fails (S6h) |
| host dma_register (runtime, not a refusal path) | region, live, table | aborting allocator, as on main | out of this domain |
| callback jobs (runtime) | device-loop / render / cursor jobs | aborting allocator, as on main | out of this domain |
| Session construction | `qmu_create_extended` (QMetal C++), the ported owner contexts of `pvg-process-vm.c` | not changed | **hold D-W6-SESSION-ALLOC**: inside QMetal/fork-owned construction; a refusal needs those owners' contracts |
| qdev-host | its log and control replies (GLib) | not changed | host process allocator, outside the shim/core |

### 8.b Outcome codes

| producer | outcome | consumer handling |
|---|---|---|
| core `create` | 0 + priv / 0 + NULL / -errno / -ENOTRECOVERABLE | adopt / refused as -EPROTO (boot and reload) / rollback / pinned, device down |
| core `export_state` | REFUSED / EXPORTED / LOST with record / LOST without | serves / switch / fresh successor, error / device down |
| producer barrier | OK / non-OK (stored exception or not) | teardown / Session, backing, loop and workers kept, rethrow at exit |
| `pvg_reinstall_ui_info_mode_list` | 0 / -errno | continue / creation refused (core and nested routes) |
| nested rollback barrier | OK / non-OK | teardown + load the predecessor / the refused Session kept, device down, error |
| nested predecessor barrier | OK / non-OK | continue handover / Session and callback executors retained, new device operations refused, original exception delivered at exit (S6d.14–28) |
| `retire` | 0 / > 0 | dlclose / kept resident, `teardown(NULL)` at exit |
| host quiesce refusal | connected client / lost request stream | fail the request and keep serving / run plugin teardown and exit instead of retrying a lost connection (S5d.1–3, native socket/stub fixture) |
| QMP connect | path empty or too long / connect, greeting, caps or status fails | definite refusal, nothing stopped |
| QMP stop | OK / REFUSED or NOT_SENT / LOST: found paused / found running / unknown | proceed / definite refusal / refused, cont runs / definite refusal / -EIO "stop outcome unknown, the guest may be paused" |
| QMP cont | OK and status running / OK but non-running / REFUSED / LOST: found running / found paused / unknown | the command's result / -EIO with the reported state / -EIO / the command's result / -EIO VM left paused / -EIO "cont outcome unknown". An unavailable post-cont status is reconciled on the same monitor. |
| v4 job end | any | `reload_job` cleared and the monitor fd closed before the client's queued lines |

### 8.c Identities that come from a name or a symbol

| identity | r4 basis |
|---|---|
| core image loaded | the handle's own mapping = the checked private image (device, inode) |
| libmlapi copy loaded | the same, per copy |
| base libmlapi image | the base handle's mapping = the opened link-map path's file (device, inode); a symlinked spelling qualifies (S6f.5) |
| rollback library | the kept image descriptor (record fd), never a reread of the path |
| default core | the shim's own file's sibling, or refused |
| display-list continuation | the state's QMXT tag 7 (content) AND the instance's `qmu_display_attach` (consumer capability) |
| record owner (free_record) | the exporting copy's cookie address |
| envelope | the frozen string `pvg-envelope-1` (the guest contract itself) |
| QMP monitor | path (whole, bounded) + peer pid at the first connect |
| unique SONAMEs | process-unique counters; already-loaded names skipped (libmlapi) or refused past six hex digits (core) |

### 8.d Numeric bounds of the v1 record (checked in the wire domain before any narrowing)

| tag | field | v1 domain |
|---|---|---|
| footer | flags / body length | 0 / the container |
| every entry | padded length (64 bits) / padding | inside the body / zero |
| IDENT | build id, envelope | fit 160 / 64 bytes, no NUL inside |
| SCANOUT | fd indexes, slot, nslots | record fds; page multiple; 3..32 (front, held and back); slot x nslots inside the memfd (and the udmabuf) |
| SCANOUT | slot offsets | (nslots - 1) x slot <= UINT32_MAX (qdp_scanout.offset) |
| SCANOUT | width, height, stride, front, held | <= 16384; stride <= UINT32_MAX, >= width x 4, <= slot / height; -1 or < nslots |
| IRQ | gate, flags, index | 0..2 (OPEN/HELD/DROP); booleans 0/1; -1..VFU_DEV_NUM_IRQS-1 |
| PCI_ID | armed | 0/1 |
| CURSOR | flags, x, y, hot, glyph, display, show | 0/1; int32; u32; <= 4096 x 4096 with bytes = w x h x 4 or none; u32; 0/1 |
| DISPLAY | client w/h/stride/format, render w/h | <= 16384, stride <= UINT32_MAX and >= w x 4, format u32 |
| DISPLAY | ui_info accepted, w, h, mm, mHz, flags | 0/1; u32, u32, u16, u16, u32, u32, then `pvg_ui_info_refusal` when accepted |
| CONFIG | 11 fields | equal to the creator's args |
| VRAM | map index, length | a record map; = CONFIG MiB << 20 |
| QMU_INSTANCE | path, image index | absolute, fits PATH_MAX, no NUL inside; the record's last fd or none |
| STRINGS | 4 strings | fit their PvgState buffers, no NUL inside |
| COUNTERS | 16 fields | u64 (no narrowing) |

### 8.e Evidence (apple-virgl `evidence/runs/ud-qmac-qdevhost-20261203/w6-r4/`, `evidence/runs/ud1-w6-tier2-20261203/r4/`)

Tier 1 (CT119 build host, gk.sh): RED b0279c1 (item 2) 249/4; RED 8a680c4 (items 1, 3-8) 311/49; GREEN (head) 312/0
plus the VT, intx, pvm, display-size, KMS cursor, scanout flip, ui-info, mapper bridge and reload shell steps.
Tier 2 RX 6600 (pve-asrock, RADV, real libmlapi ec9e59932, no VM, thermal guard): r4a 496 checks, 0 failures: 30 core
handovers each with a valid equal digest, an unchanged UI list and firmware identity; 15 nested reloads; T-HA-RB-GPU.
Tier 2 RTX 4080 (the 4080 host, NVIDIA 590.48.01, the same v83 libmlapi and selftest arguments, no VM, shared boot slot):
r4a 496 checks, 0 failures, residue flat over 30 core cycles (threads 17, GPU fds 2, libmlapi copy maps 5), 0 Xid.
VM145 live (25G342, RX 6600, candidate b0f8e14 = the head's binaries): the first reload after the guest settled (two 6 s
windows of ~295 frames) advanced frames (2657 -> 2928 in 6.6 s): the r3 R1 window (no frame ~86 s after boot) does not
recur in a settled guest; R2-R8 as in r3 (ok x 6 with frames advancing, the R6 rollback, the R8 consent refusal), WS pid
and boot time unchanged, 2 expected ERROR lines (R6), 0 TERMINAL-FAULT, 0 kernel GPU errors; VM145 off, drop-in removed.

### 8.f Audit continuation: selftest log-reader error outcomes

Contract `W6-SELFTEST-READ-01` concerns the native selftest's stderr observer,
not the guest or GPU. Linux `read(2)` may return `-1/EINTR` before reading data;
EOF returns zero. The observer retries interrupted reads, records other read
errors in the existing `stderr_observation_lost` counter, and leaves normal EOF
unchanged. This prevents a terminated observer from leaving the no-loss check
unaware of a permanent read failure.

The native observer fixture injects each return only into `banner_reader`, then
uses a real pipe and the actual line classifier. With the identical fixture
SHA-256 `88b51402792b93d11ab3461080a97f3eaf868240d81ea234c2161431bc4d7b3d`,
`reader-red/` records the EINTR and EIO assertions failing while EOF, the
normal observer and blocked-console controls pass; `reader-green/` records all
five modes passing. Both runs, exact source and binary identities, and gk
receipts are in `apple-virgl/evidence/runs/w6-readonly-review-20261204T0635Z/`.
The injection is a native test boundary, not a guest, GPU, performance or E2E
measurement. The production logger-drain checkpoint, real-core sink and other
W6 acceptance holds remain open.
