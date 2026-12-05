# FIX_CANDIDATE D-VFU-INTX-RESAMPLEFD: accept the KVM client's INTx resamplefd (qdev-host libvfio-user)

Lane L45, 2026-12-05. Assigned by the coordinator. Base qdev-host main 5a90f62.
Branch `lane/l45-vfu-intx-resamplefd-20261205`.

## Ordered blockers at selection
1. Our logs: at every VM 102 / VM 145 start, QEMU logs
   `Failed to set up UNMASK eventfd signaling for interrupt INTX-0: VFIO_DEVICE_SET_IRQS failure`. It is an error line
   in our run logs (apple-virgl `analysis/20261204-L34-VM103-GPU0R-ERRORS.md` 1d;
   `evidence/runs/l11-iconservices-20261204/vm145/run/up-20261204T073531Z/controller.log:13`).
2. Guest logs: none attributed to this.
3. Visible: none.
Selected: 1, assigned. It also takes INTx off QEMU's userspace path, where EOI is the "first BAR access" heuristic
(`vfio_pci_intx_eoi`) and every assertion toggles the BAR mmaps off (`vfio_intx_interrupt`).

## Symptom and stage
QEMU's `vfio_intx_enable_kvm` (hw/vfio/pci.c, QEMU 11.1; local tree /srv/project/qemu :165-223) gets the KVM
resample irqfd, then sends `SET_IRQS(INTx, UNMASK, DATA_EVENTFD, resamplefd)`. qdev-host's vendored libvfio-user
refuses it with EINVAL (`third_party/libvfio-user/lib/irq.c` validator, commit 06328b1 D-ARM64-INTX, a deliberate
refusal with this debt named). QEMU then logs the warning and takes its fail path: userspace INTx.

## Expected behaviour (reference)
- Client (QEMU hw/vfio/pci.c): enable_kvm = MASK, the resamplefd as UNMASK/DATA_EVENTFD, UNMASK. disable_kvm = MASK,
  remove the irqfd, close its own copy of the fd, UNMASK. `vfio_intx_disable` (also run before every reset by
  `vfio_pci_pre_reset` -> `vfio_disable_interrupts`) disables the INTx index. An invalid fd is sent as count 1 with no
  fd (hw/vfio-user/device.c `vfio_user_device_io_set_irqs`).
- Device side (Linux vfio-pci `vfio_pci_set_intx_unmask`): UNMASK with DATA_EVENTFD fd >= 0 installs a virqfd whose
  signal runs the INTx unmask handler; fd -1 removes it; `vfio_intx_disable` removes it; MASK with DATA_EVENTFD is
  not supported. A device reset does not touch it.
- So a resamplefd signal must do exactly what `SET_IRQS(INTx, UNMASK, DATA_NONE)` does today: the IRQ state callback
  with mask = false (uniq-vgpu: `pvg_intx_set_mask(false)`, re-assert while a raise is unacknowledged).

## Actual
The UNMASK/DATA_EVENTFD request is refused; no fd is kept.

## Divergence boundary
`third_party/libvfio-user/lib/irq.c` (validator and SET_IRQS handling) and qdev-host's main loop, which must poll the
fd (`qdev-host.c` `vfu_io_cb`).

## Why root cause
The warning text is QEMU's error for exactly this request's failure, and the refusal is in our server by design. The
laptop's kernel (7.3.5-1-pve, arm64 vGICv3) passes `kvm_irqchip_add_irqfd_notifier_gsi` with a resamplefd: QEMU
only sends the request after that succeeds (osx-over-proxmox analysis). Nothing else in the chain refuses.

## Change (R1; superseded in part by R2 below)
- libvfio-user (qdev-host patch): accept UNMASK/DATA_EVENTFD for INTx (start 0, count 1); keep the fd (close on
  fd -1, on INTx disable and on a lost client; a device reset keeps it); MASK/DATA_EVENTFD and non-INTx
  UNMASK/DATA_EVENTFD stay EINVAL. R1 replaced a live registration with a new fd; that was a VFIO-user choice, not
  Linux behaviour (Linux: EBUSY), and R2 drops it. New API `vfu_irq_intx_unmask_fd(ctx, &gen)` and
  `vfu_irq_intx_unmask_signalled(ctx)` (drain the eventfd, run the INTx state callback with mask = false).
- qdev-host.c: after every `vfu_run_ctx()`, re-sync a GLib watch on that fd (generation-checked); on readability call
  `vfu_irq_intx_unmask_signalled()`. Plugin-agnostic: uniq-vgpu and apple-videotoolbox get the same callback as for
  the UNMASK message. MSI and `irq=msi` are unchanged (no INTx index, the request stays EINVAL).

## R2 (audit 2026-12-05T12:07:40Z CHANGES_REQUESTED)
1. Route-only retirement. QEMU's route notifier (`vfio_intx_update` -> `vfio_intx_disable_kvm`, hw/vfio/pci.c
   :255-305) masks, removes the KVM irqfd, closes only its own copy, resumes userspace delivery and unmasks; Linux
   drops the virqfd on the eventfd's last close, which the vfio-user server cannot see (its SCM_RIGHTS copy keeps it
   open). Paired client checked (/srv/project/qemu ae7f3f939f): it sends nothing explicit on that path; its only
   INTx MASK sends are :178 (`vfio_intx_enable_kvm`, before registering) and :266 (`vfio_intx_disable_kvm`, before
   the irqfd removal). VFIO-user policy, server side: the client's INTx MASK retires the resample registration (closes
   the fd, generation bump; the qdev-host watch is re-synced right after that request). So the old route's fd ends
   before userspace delivery resumes, and an EOI still queued on it is never read. No QEMU change: the deployed
   client is the stock pve-qemu-kvm vfio-user client (VM 102: pve-qemu-kvm 11.1.3-4 recorded, apple-virgl merge
   4c63f1518a), which a server-side
   policy covers as is; a QEMU deassign would also need a patched pve-qemu on every host.
2. Admission, as Linux where it can be (vfio_pci_set_intx_unmask, vfio_virqfd_enable, v6.8): accepted only while
   INTx is the trigger index (EINVAL otherwise), only a non-blocking eventfd (EINVAL; `/proc/self/fd` link
   `anon_inode:[eventfd]` + O_NONBLOCK; QEMU's event notifiers are EFD_NONBLOCK, util/event_notifier-posix.c:43), a
   second fd while one is live is EBUSY; a refused fd keeps the prior registration. The drain is one non-blocking
   read under the lock every retirement takes (O_NONBLOCK re-checked), so it is bounded and cannot race a close.
   Removal forms: TRIGGER/DATA_NONE count 0 (vfio_intx_disable) and TRIGGER/DATA_EVENTFD without an fd both clear
   libvfio-user's trigger index and close the resamplefd (Linux keeps INTx mode on the second form; here INTx
   delivery has no trigger left, documented in libvfio-user.h).
3. Asynchronous plugin quiesce: the resamplefd is opt-in (`vfu_setup_irq_intx_unmask_fd`, default EINVAL).
   qdev-host opts in only when it installed its own synchronous quiesce wrapper (`v2.quiesce`; it never returns
   EBUSY), so every request, reset and quiesce completion runs on the main loop that owns the watch. ABI-1 plugins or
   ones without v2 quiesce keep the UNMASK message path (and QEMU's warning). The synchronous lost-client reset
   receipt is kept (R23, H13).

## R3 (audit 2026-12-05T12:29:09Z CHANGES_REQUESTED)
1. Owner transfer: an accepted MSI/MSI-X trigger eventfd (`irqs_set_data_eventfd`, which moves the trigger index)
   now retires the INTx resamplefd under the same lock. Registration needs INTx as the trigger index, so the fd
   must not outlive INTx ownership. vfio-pci refuses an MSI/MSI-X trigger while INTx is enabled, and stock QEMU
   disables INTx first; the library accepts the transfer. A watch still on the old fd drains nothing and makes no
   INTx callback. Tests: R25-R27 (native: queued EOI on the old watch, then the drain makes no callback) and H18
   (real qdev-host: watch dropped).
2. Test independence: R24/H17 establish the old route on its own (MASK, deassign, register, UNMASK) and verify it
   positively (EOI served; native also counts the UNMASK callback) before R9/H5 test the MASK. Against the R1
   implementation, R9/R11 and H5 now fail even though R6-R8/H4 fail first. R7 uses a non-blocking pipe, so it is
   refused by the eventfd-type check, not the O_NONBLOCK one.
3. Return semantics: `vfu_irq_intx_unmask_signalled` returns 1 when a signal was consumed; the INTx state callback
   is optional (no callback when none is registered, as for SET_IRQS(INTx, UNMASK, DATA_NONE)). Documented in
   libvfio-user.h; behaviour unchanged. This was chosen over requiring the callback at admission: the message path
   has the same optional callback, and the test-v2 real-binary fixture has none.

## Verification plan
- Native: `plugins/uniq-vgpu/pvg_intx_test.c` on the real libvfio-user context with the production pvg-intx.c, the
  server looping like qdev-host (non-blocking context; poll socket + resamplefd). B17/B18 change from "refused" to the
  KVM contract; R1-R15: accept, re-assert only while a raise is unacknowledged, no storm, replacement, fd -1 clear,
  the UNMASK message path after clearing, reset keeps, INTx disable closes, lost client closes. RED on main, GREEN
  after. ASan run.
- Build qdev-host and the plugins from the committed revision.
- Runtime (owner-approved restart, after L44's pack_rgb10a2 rollout, or combined): QEMU start without the warning,
  INTx on the KVM path (no `vfio_intx_interrupt` mmap toggling), no GPU-restart or TERMINAL regression.
  osx-over-proxmox pre-check on VM 103 with the main-built artifact (handoff note).
