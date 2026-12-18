/*
 * uniq-vgpu plugin: the physical GPU of the backend Session (B13-G1-GPU-SELECT-01, lane L130,
 * apple-virgl analysis/20261218-B13-G1G4-GPU-SELECT-DESK.md; coordinator 2026-12-18: plugin-side ",gpu=SEL"
 * reload suffix, no qdp ABI change, QEMU stock).
 *
 * QMetal (Device::_pick_physical, ml_device_gpu_select_internal.h) opens the GPU named by the process environment
 * QMU_GPU: "dddd:bb:dd.f" / "bb:dd.f" (PCI address, hex) or a device UUID (32 hex digits, plain or 8-4-4-4-12);
 * unset/empty = its default choice; a malformed selector or one that matches no GPU refuses the Session (no fallback).
 *
 * G1-R-HOLD-1 (closed 2026-12-18): the plugin never writes the process environment (QMetal worker threads, driver and
 * host threads read it concurrently); the selector reaches QMetal explicitly through the loaded instance's
 * qmu_get_private_physical_gpu_v1 table (qmu-private/qmu_physical_gpu_v1.h): set as the creating thread's selector
 * around qmu_create*, cleared right after.  QMetal records it in the Session (a lost-layer rebuild re-opens that GPU).
 * - Plugin argument gpu=SEL: the selector of the first Session.
 * - Reload: the qdev-host verb "reload PATH ..." forwards PATH unchanged; PATH may end in ",gpu=SEL" (the LAST
 *   ",gpu=" of the token).  The plugin splits it, loads PATH and creates the new Session on SEL.  A reload without the
 *   suffix creates the new Session on the live Session's selector.  A refused or rolled-back reload re-creates the
 *   previous Session on its own selector.
 * - A selector given to an instance that does not export the table is refused (no fallback to the default GPU).
 * - G4: the backend report carries the Session's physical identity and loss latch (query_identity).
 * - The plugin checks the selector's GRAMMAR before any teardown (a malformed one refuses the reload with nothing torn
 *   down); whether it MATCHES a GPU is QMetal's answer at Session creation (a refusal then takes the reload rollback).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PVG_GPU_SELECT_H
#define PVG_GPU_SELECT_H

#include <stdbool.h>
#include <stddef.h>

#include "qmu-private/qmu_physical_gpu_v1.h"

/* true: sel is empty or follows the QMetal QMU_GPU grammar. */
bool pvg_gpu_selector_valid(const char *sel);

/* Splits a reload target token.  0: *path_out = the library path (g_malloc'd, never empty), *gpu_out = the selector
 * (g_malloc'd) or NULL when the token has no ",gpu=" suffix.  -EINVAL: NULL/empty token, empty path, or an empty or
 * malformed selector after ",gpu="; nothing is returned then. */
int pvg_reload_target_split(const char *token, char **path_out, char **gpu_out);

/* Superseded (G1-R-HOLD-1): still called by uniq-vgpu.c until the GREEN change; removed there. */
void pvg_gpu_selector_apply(const char *sel, char **prev_out);

/* Creates a Session on the GPU of sel: api->set_thread_selector(sel), *out = create(arg), set_thread_selector(NULL)
 * (also when create returns NULL), all on the calling thread.  sel NULL or "": create(arg) alone, api not used.
 * Returns 0 (*out = create's result), -ENOTSUP when sel is given and api is NULL (the instance has no explicit
 * selector: no fallback), or -EINVAL when api refuses sel; create is not called then and *out is NULL. */
int pvg_gpu_create_with_selector(const struct qmu_private_physical_gpu_v1 *api, const char *sel,
                                 void *(*create)(void *arg), void *arg, void **out);

/* The backend-report tokens of the Session's physical GPU (G4), space-separated, no quote:
 *   "gpu_uuid=<8-4-4-4-12> gpu_pci=<dddd:bb:dd.f|none> gpu_vendor=0x%04x gpu_device=0x%04x gpu_driver=<id>/0x%08x
 *    device_lost=<0|1>"
 * and for id NULL (no table, no Session, or query refused) "gpu_uuid=? gpu_pci=? device_lost=?". */
void pvg_gpu_report_tokens(const struct qmu_physical_identity_v1 *id, char *buf, size_t len);

#endif
