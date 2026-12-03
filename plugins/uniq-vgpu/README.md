# uniq-vgpu plugin

A GPU for `qdev-host` on the Apple ParavirtualizedGraphics (PVG) protocol: the
macOS guest's stock `AppleParavirtGPU` binds it as on Apple's hypervisor.
Out-of-process port of the `apple-gfx-ml` device of the uniq-vgpu QEMU fork
(`hw/display/apple-gfx-ml.c` at `c43589029b`), without the fork's env-gated
guest-scheduler diagnostics (they read vCPU state). Rendering, FIFOs and the
guest protocol are in QMetal (`libmlapi.so`, unchanged); the plugin is the
device glue. Needs a qdp v2 host.

Guest view: PCI `106b:eeee` rev 0 (or `eee1`), no subsystem IDs, class 03.80,
PCIe config space with one capability, MSI (1 vector, 64-bit, no mask), no
INTx (`irq=intx|auto` add INTA#, level); BAR0 = 16 KiB MMIO, 32-bit, non-prefetchable, every access trapped (the
two read-and-clear status registers must stay trapped). The option ROM is the
client's: `-device vfio-user-pci,socket=...,romfile=ApplePVG-stock-eeee.rom`
(the ROM's PCIR IDs must match the personality; cold-plug for the EFI GOP).

Plugin args (`--plugin-args`; the fork's property names are accepted):

| Key | Default | Meaning |
|---|---|---|
| `xres=`, `yres=` | 1920, 1080 | primary mode (mode 0; modes 1, 2 are 1440x1080 and 1280x1024) |
| `vram_size_mb=` (`vram=`) | 512 | internal VRAM for QMetal (not a BAR); production uses 256 |
| `debug=` | 0 | QMetal debug level |
| `vsync=`, `direct_scanout=` | on, off | passed to QMetal |
| `spirv_cache_dir=` | none | SPIR-V / VkPipelineCache directory |
| `device-id=` (`x-pci-device-id=`), `vendor-id=` (`x-pci-vendor-id=`) | 0xeeee, 0x106b | personality, e.g. `device-id=0xeee1` |
| `guest-page-shift=` | 12 | the guest's page unit for guest page numbers: 12 = 4 KiB (x86-64), 14 = 16 KiB (arm64 guests); 14 needs a QMetal header with `qmu_extended_config::guest_page_shift` |
| `irq=` | `msi` | the interrupt line (D-ARM64-INTX): `msi` = the MSI capability, 1 vector, no INTx pin (unchanged); `intx` = INTA# only, level, no MSI capability; `auto` = both, MSI once the guest enables it, INTx otherwise. INTx is level: the device re-asserts after the client's UNMASK (QEMU's EOI) while a raise is unacknowledged, the acknowledgement being the guest handlers' reads of 0x1014/0x1018 (GPU) and 0x1250 RING_RD (mapper); see `pvg-intx.h`, test `make uniq-vgpu-intx-test` |
| `log=` | `stderr` | device log sink: `stderr` writes the device's `[uniq-vgpu-ml]` lines (the fork's `[apple-gfx-ml]` tag until 2026-11-19, HOST-LOG-TAG-01); `host` routes them through `qdp_host_ops.log` |
| `exit-on-disconnect=` | on | when the client goes away: run the quit stop phase, then exit the process (GPU state refers to the lost guest's memory) |
| `display-modes=` | `follow` | `follow`: a UI size request (qdp v3 `ui_info`) makes the guest's mode list that one size; `fixed`: requests are refused |
| `display-ppi=` | none | the display's density in pixels per inch, a whole number >= 1, as Virtualization's `VZMacGraphicsDisplayConfiguration.pixelsPerInch` (D-ARM64-DISPLAY-PHYSICAL-SIZE). Given, the guest's physical size is the preferred mode's pixels at that density, converted as Virtualization does: `(float)px / ((float)ppi / 25.46f)` mm per side, unrounded (QMetal applies PG's `(int)(mm + 0.5)` store). It applies to the configured list at every Session creation and to a UI request without mm. With it, realize refuses a libmlapi without `qmu_display_set_mode_list`, and a reload to such a library is refused before any suspend or teardown (the live Session keeps serving); without it the export stays optional. An arm64 guest's WindowServer takes its native mode from that aspect ratio, so set it on arm64 as a VZ VM is configured, e.g. to the physical panel's ppi. Not given: QMetal's 400 x 300 mm (reference QEMU `apple-gfx.m`, 4:3: an arm64 guest then defaults to 1440x1080) and 4.8 px/mm for a UI request without mm. Test: `make uniq-vgpu-display-size-test`; `selftest ... --display-ppi 72` |

Build (QMetal headers and the libmlapi to link against):

    make QMETAL_INCLUDE=<qmetal>/include QMETAL_LIBDIR=<dir of libmlapi.so> \
        plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/uniq-vgpu-core.so

Shim and core (UD-1 H-A, 2026-12-03; apple-virgl analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md).
`uniq-vgpu.so` is a frozen SHIM (`uvg-shim.c`, libc only): the qdp ops table,
the BAR0/INTx libvfio-user trampolines, the guest RAM region registry, the core
loader and the core-reload orchestrator.  The device is the CORE
`uniq-vgpu-core.so` (everything else, `uvg-core.h` ABI v1), loaded from the
shim arg `core=PATH` (default: next to the shim; every other arg goes to the
core).  The core can be replaced under a live guest:

    reload core:/opt/.../uniq-vgpu-core.so[,qmu=LIBMLAPI] [--reset]     (qdev-host control socket; the
                                     attached-guest guard, vCPU stop and quiesce bracket of reload apply)
    core --vm-stopped --quiesced reload core:PATH                       (the same through qdp v5 control)

The old core suspends its Session and hands the device over in a UVGH record
(`uvg-record.h`): scanout memfd (qdev-host keeps its fd), VRAM, IRQ line,
PCI identity, cursor, display client, counters, the QMetal suspend blob; the
new core resumes it on a fresh libmlapi copy.  A refusing successor is
refused before anything changes; one that fails at creation rolls back to the
old core from the same record.  `reload PATH` without `core:` stays the
core's libmlapi reload.  `core status` / `core abi` are the shim's, other
`core ...` lines go to the core (`core info`).  Tier-1 tests without a GPU
(the qdev-host binary + the shim with stub cores, and the production core
over a libmlapi double): `make QMETAL_INCLUDE=... QMETAL_LIBDIR=... uniq-vgpu-shim-test`.
Tier 2 (real libmlapi on a GPU): `selftest SHIM --core-reload 30 CORE [--core-reload-nest]`.

The plugin was called `apple-pvg` before. The one-release compatibility alias
`apple-pvg.so` was removed on 2026-11-19 (RENAME-UNIQ-VGPU): load `uniq-vgpu.so`.
Old package directories may still hold the symlink; nothing loads it.

The plugin gets `QMETAL_LIBDIR` as rpath (`QMETAL_RPATH=` to override or drop).
`libmlapi.so` itself needs `libair2spirv.so.1`: start qdev-host with the
package's `LD_LIBRARY_PATH` (`PKG/runtime/lib:PKG/lib`), its Vulkan ICD
variables, the `QMU_DIAG_*` variables and, for production speed, jemalloc
(`LD_PRELOAD=libjemalloc.so.2`), as the fork's QEMU had them.

Guest memory: QEMU must give fd-backed RAM (`-object memory-backend-memfd,
share=on` as machine memory, seal=on default; no vIOMMU). The plugin maps each
DMA region itself from a dup of its fd, so a mapping QMetal holds stays valid
after the client unmaps it (the fork's MemoryRegion reference). Targets that
are not fd-backed RAM fail and are logged as `[uniq-vgpu-ml][memory][ERROR]`;
there is no message-DMA fallback. udmabuf exports (`/dev/udmabuf`) are built
over the same memfds. Process-VM task remaps and ordinary-capture pieces borrow
that one region fd under a region reference (as the reference's mach_vm_remap,
no descriptor per mapped range): the plugin holds one fd per DMA region plus one
per live udmabuf export, however many guest pages are mapped
(`make QMETAL_INCLUDE=... uniq-vgpu-pvm-test`, no GPU needed).

Threads: MMIO runs on the host's vfio-user thread; `agfx-main` runs what the
fork ran in QEMU main-loop BHs (display completions, frame chain, mode, cursor),
in order; `agfx-render` x2 encode owned display frames; `agfx-present` is the
100 ms EFI present timer; `agfx-log` writes the device log. quiesce() holds IRQs
and lookups until resume(); a held IRQ is delivered by resume().

Display: QMetal reads each presented frame into one of three buffers of a memfd
(`x8r8g8b8`, stride = 4 x width); `frame_ready()` announces it
(`QDP_F_PLUGIN_DAMAGE`, whole-frame damage). A buffer is not rewritten while it
is the front one or the one the host fetched last with `get_scanout()`. The
cursor (`get_cursor()`) is the fork's ARGB conversion of the guest glyph.

Self-test without a VM (real libmlapi on the GPU; lavapipe cannot open QMetal):

    make QMETAL_INCLUDE=... QMETAL_LIBDIR=... plugins/uniq-vgpu/uniq-vgpu.so plugins/uniq-vgpu/selftest
    LD_LIBRARY_PATH=PKG/runtime/lib:PKG/lib VK_ICD_FILENAMES=PKG/runtime/amd/radv-icd.json \
        plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so
    ... plugins/uniq-vgpu/selftest plugins/uniq-vgpu/uniq-vgpu.so --personality 0xeee1

It loads the plugin on a libvfio-user context with a host-services double,
checks config space, drives BAR0 (init registers, FIFO setup, a root-FIFO NOP
whose stamp QMetal writes back to guest memory with an MSI), non-RAM refusals,
quiesce/resume, scanout, reset, the quit stop phase and the lost-connection exit.
