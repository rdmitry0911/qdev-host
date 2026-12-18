/* Private matched-peer interface: the physical GPU of a Session (B13-G1-GPU-SELECT-01 / B13-G4-PHYS-IDENTITY-01, lane
 * L130; apple-virgl analysis/20261218-B13-G1G4-GPU-SELECT-DESK.md; coordinator 2026-12-18: one reviewed additive
 * export, the selector passed explicitly, never through the process environment).
 *
 * set_thread_selector(sel): the selector for every ml::Device the CALLING thread constructs until it is changed or
 * cleared (sel NULL or "").  Grammar as QMU_GPU (ml_device_gpu_select_internal.h): "dddd:bb:dd.f" / "bb:dd.f" (PCI
 * address, hex) or a deviceUUID (32 hex digits, plain or 8-4-4-4-12).  It takes precedence over QMU_GPU.  Returns 0, or
 * -EINVAL for a malformed selector (the thread's previous selector is kept).  Thread-scoped: no process-global and no
 * environment write, so it cannot race another thread's getenv.  A Session created while a selector is set records
 * it: a later rebuild of its lost native layer (qmu_session_reset_for_device_reset), on whatever thread, re-opens the
 * GPU that selector names, or fails closed; it never moves to another GPU.  A selector that names no GPU, or more than
 * one, refuses the Session (qmu_create* returns NULL): there is no fallback.
 *
 * probe_selector(sel): whether a Session created with this selector would find its GPU, without creating one: 0 when
 * sel is none (NULL / "") or names exactly one physical device of a fresh VkInstance (created and destroyed here; no
 * Device, no Session); -ENODEV when it names none or more than one (or no instance can be created); -EINVAL when it
 * is malformed.  A host checks a reload target with it BEFORE it suspends or tears down the live Session, so a wrong
 * selector never takes the guest's GPU down; the creation still decides (the device set may change in between).
 *
 * query_identity(s, out): the Session's current physical device and its loss state.  The caller sets out->version =
 * QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION and out->struct_size = sizeof(*out); any other prefix, a NULL argument, or a
 * Session without a native layer returns -EINVAL and leaves *out untouched.  device_lost is the Device's native loss
 * latch (a VK_ERROR_DEVICE_LOST observed by any native operation).  Callable from any thread: it reads an immutable
 * identity snapshot and the latch under the Session's identity mutex, which every native-layer destruction takes
 * before the Device is destroyed; it takes no other Session lock, pins nothing and never logs. */
#ifndef QMU_PRIVATE_PHYSICAL_GPU_V1_H
#define QMU_PRIVATE_PHYSICAL_GPU_V1_H
#include "qmu/qmetal_unified.h"
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define QMU_PRIVATE_PHYSICAL_GPU_V1_VERSION 1u
struct qmu_physical_identity_v1 {
    uint32_t version, struct_size;
    uint8_t device_uuid[16];      /* VkPhysicalDeviceIDProperties::deviceUUID */
    uint8_t driver_uuid[16];      /* VkPhysicalDeviceIDProperties::driverUUID */
    uint32_t vendor_id, device_id;/* VkPhysicalDeviceProperties */
    uint32_t driver_id;           /* VkPhysicalDeviceDriverProperties::driverID */
    uint32_t driver_version;      /* VkPhysicalDeviceProperties::driverVersion */
    uint32_t has_pci;             /* 1: the device lists VK_EXT_pci_bus_info and pci_* hold its address */
    uint32_t pci_domain, pci_bus, pci_device, pci_function;
    uint32_t device_lost;         /* 1: the Session's Device latched a native device loss */
};
struct qmu_private_physical_gpu_v1 {
    uint32_t version, struct_size;
    int (*set_thread_selector)(const char *sel);
    int (*probe_selector)(const char *sel);
    int (*query_identity)(qmu_session *s, struct qmu_physical_identity_v1 *out);
};
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
const struct qmu_private_physical_gpu_v1 *
qmu_get_private_physical_gpu_v1(void);
#ifdef __cplusplus
}
#endif
#endif
