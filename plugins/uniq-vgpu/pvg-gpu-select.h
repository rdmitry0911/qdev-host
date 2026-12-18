/*
 * uniq-vgpu plugin: the physical GPU of the backend Session (B13-G1-GPU-SELECT-01, lane L130,
 * apple-virgl analysis/20261218-B13-G1G4-GPU-SELECT-DESK.md; coordinator 2026-12-18: plugin-side ",gpu=SEL"
 * reload suffix, no qdp ABI change, QEMU stock).
 *
 * QMetal (Device::_pick_physical, ml_device_gpu_select_internal.h) opens the GPU named by the process environment
 * QMU_GPU: "dddd:bb:dd.f" / "bb:dd.f" (PCI address, hex) or a device UUID (32 hex digits, plain or 8-4-4-4-12);
 * unset/empty = its default choice; a malformed selector or one that matches no GPU refuses the Session (no fallback).
 *
 * - Plugin argument gpu=SEL: the selector of the first Session (applied in setup, before any QMetal thread exists).
 * - Reload: the qdev-host verb "reload PATH ..." forwards PATH unchanged; PATH may end in ",gpu=SEL" (the LAST
 *   ",gpu=" of the token).  The plugin splits it, loads PATH and creates the new Session with QMU_GPU=SEL.  A reload
 *   without the suffix keeps the live Session's selector.  A refused or rolled-back reload restores the previous
 *   selector before the rollback Session is created.
 * - The plugin checks the selector's GRAMMAR before any teardown (a malformed one refuses the reload with nothing torn
 *   down); whether it MATCHES a GPU is QMetal's answer at Session creation (a refusal then takes the reload rollback).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PVG_GPU_SELECT_H
#define PVG_GPU_SELECT_H

#include <stdbool.h>

/* true: sel is empty or follows the QMetal QMU_GPU grammar. */
bool pvg_gpu_selector_valid(const char *sel);

/* Splits a reload target token.  0: *path_out = the library path (g_malloc'd, never empty), *gpu_out = the selector
 * (g_malloc'd) or NULL when the token has no ",gpu=" suffix.  -EINVAL: NULL/empty token, empty path, or an empty or
 * malformed selector after ",gpu="; nothing is returned then. */
int pvg_reload_target_split(const char *token, char **path_out, char **gpu_out);

/* Sets QMU_GPU to sel (unsets it for NULL or ""), returning the previous value (g_malloc'd, NULL when unset) in
 * *prev_out when prev_out is not NULL.  Caller-serialized: only at setup and inside the reload, with the old Session
 * quiesced. */
void pvg_gpu_selector_apply(const char *sel, char **prev_out);

#endif
