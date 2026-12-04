/*
 * uvg-core.h - the frozen shim <-> reloadable core ABI of the uniq-vgpu plugin (UD-1 H-A, W6a).
 *
 * qdev-host loads uniq-vgpu.so, the SHIM, once per process and never unloads it; it copies the shim's qdp ops once
 * and libvfio-user keeps the BAR0 and INTx callback pointers the device registered for the life of the context.
 * Everything else lives in a CORE, uniq-vgpu-core.so, which the shim loads (a unique-SONAME copy, RTLD_NOW |
 * RTLD_LOCAL) and can replace under a live guest:
 *
 *   qdev-host --qdp ops--> shim (frozen) --uvg_core_ops--> core N (reloadable) --vtable--> libmlapi copy
 *   libvfio-user --BAR0 / INTx callbacks--> shim trampolines --> active core
 *
 * A core reload ("reload core:PATH" on the qdev-host control socket, or the shim's control verb "reload core:PATH")
 * runs inside the host's quiesce bracket with the guest's vCPUs stopped:
 *   1. the shim loads the new core and checks its ops (major == 1, size >= v1, envelope equal);
 *   2. the new core's probe() checks the old core's describe() tag list (every must-understand tag adoptable) and
 *      preloads its own libmlapi; nothing of the old core has changed yet;
 *   3. the old core's export_state() suspends its Session (willSuspend first: a refusal changes nothing), stops and
 *      joins every thread of its own and serializes the device state into a UVGH record;
 *   4. the new core's create() builds the device from the record, quiesced (the host resumes after reload returns);
 *   5. success: the shim switches its active core, the old core frees its record and retires (dlclose when retire()
 *      returns 0); failure: the new core retires and the OLD core is re-created from the same record (rollback).
 *
 * Frozen: this header's v1 surface, the shim and the UVGH container.  A later core may add ops (minor bump, appended,
 * read only when `size` covers them); it gets no new shim service without a cold restart.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef UVG_CORE_H
#define UVG_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include "qdp.h"

#define UVG_CORE_SYMBOL     "uvg_core_v1"
#define UVG_CORE_ABI_MAJOR  1
#define UVG_CORE_ABI_MINOR  0
#define UVG_CORE_ABI_MINOR_LOG_QUEUE 1 /* core uses the optional queue service below */
#define UVG_SHIM_ABI_MAJOR  1
#define UVG_SHIM_ABI_MINOR  1
#define UVG_SHIM_ABI_MINOR_LOG_QUEUE 1

/* ------------------------------------------------------------------------------------------------ record
 * The state a core hands to its successor.  bytes: a UVGH v1 container (uvg-record.h).  fds and maps are process
 * resources the record OWNS until a create() from it succeeds (the shim then sets `adopted`): fds stay open with the
 * same numbers (qdev-host keeps reading the scanout memfd it was given), maps are mmap()ed ranges (no allocator).
 * The exporting core allocates the record and frees it (free_record), whether or not it was adopted: a record that was
 * never adopted also closes its fds and unmaps its maps. */
#define UVG_RECORD_MAX_FDS   8
#define UVG_RECORD_MAX_MAPS  4

typedef struct uvg_record_map {
    void  *addr;
    size_t len;
} uvg_record_map;

typedef struct uvg_record {
    uint32_t       size;                       /* sizeof(uvg_record) of the writer */
    uint8_t       *bytes;                      /* UVGH v1, allocated by the exporter */
    size_t         len;
    int            fds[UVG_RECORD_MAX_FDS];    /* referenced by index from the tags */
    uint32_t       nfds;
    uvg_record_map maps[UVG_RECORD_MAX_MAPS];  /* referenced by index from the tags */
    uint32_t       nmaps;
    bool           adopted;                    /* the shim: a create() from this record succeeded */
    void          *owner;                      /* the exporter's cookie for free_record */
} uvg_record;

/* export_state() flags */
#define UVG_EXPORT_RESET  1u   /* "reload core:X --reset": no state hand-over, the successor starts the guest protocol
                                * fresh (firmware identity re-armed, handshake generation bumped) */

/* export_state() result LOST (positive; see uvg_core_ops.export_state) and the IDENT flag of such a record */
#define UVG_EXPORT_LOST   2

/* Optional per-core logging service. A caller copies enqueue and cookie while
 * services are live. The shim retains the cookie for the process lifetime,
 * including for queued records and producers retained by a resident core.
 * enqueue never waits for the queue or its output; a NULL text reports a
 * formatting failure as a dropped message of the supplied severity. */
enum { UVG_LOG_STDERR = 0, UVG_LOG_HOST = 1 };
#define UVG_LOG_QUEUE_V1 1u
typedef struct uvg_log_queue_v1 {
    uint32_t size;
    uint32_t version;
    void *cookie;
    void (*enqueue)(void *cookie, unsigned sink, int level, const char *text);
    /* Update the current selection even if no record follows an option. */
    void (*select_sink)(void *cookie, unsigned sink);
} uvg_log_queue_v1;

/* ------------------------------------------------------------------------------------------------ shim services v1
 * What the shim gives a core. Valid from create()/probe() until retirement.
 * The v1 prefix through log is frozen; optional tail fields are size-gated. */
typedef struct uvg_shim_services {
    uint32_t                 size;          /* sizeof(uvg_shim_services) of the shim */
    uint16_t                 abi_major;     /* UVG_SHIM_ABI_MAJOR */
    uint16_t                 abi_minor;
    vfu_ctx_t               *vfu;           /* the device's libvfio-user context (qdev-host owns it) */
    const qdp_host_ops      *host_ops;      /* qdev-host's services (irq_trigger, frame_ready, cursor_changed, log) */
    const uint8_t           *edid;          /* the KMS sink's EDID at setup (shim-owned copy), NULL without one */
    uint32_t                 edid_len;
    const char              *args;          /* plugin args without the shim's own core= option */
    const char              *core_path;     /* the file this core was loaded from: the absolute path the shim
                                              * admitted (a relative spelling resolved once, r4 item 7) */
    /* The callbacks a core registers with libvfio-user (vfu_setup_region BAR0, the INTx IRQ-state callback):
     * never its own functions, which go away with it.  They reach the active core's bar0_access/intx_state. */
    vfu_region_access_cb_t  *bar0_access;
    vfu_dev_irq_state_cb_t  *intx_state;
    /* true between the host's quiesce() and resume(): a core created now must come up quiesced (guest-memory
     * lookups blocked, IRQs held): the host's resume() follows the reload. */
    bool (*quiesced)(void);
    /* every guest RAM region the host has registered and not unregistered, in registration order: the shim's copy of
     * each qdp_dma_region (valid during the call; its fd and vaddr are the host's, valid until that region's
     * dma_unregister, qdp.h v2).  A core created from a record replays them through it. */
    void (*region_foreach)(void (*fn)(void *opaque, const qdp_dma_region *region), void *opaque);
    /* the shim's log line (qdev-host log, "uniq-vgpu: [shim] ..."); level as qdp_host_ops.log */
    void (*log)(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
    const uvg_log_queue_v1  *log_queue;      /* optional, only when size includes this field */
} uvg_shim_services;

#define UVG_SHIM_SERVICES_V1_SIZE offsetof(uvg_shim_services, log_queue)

/* ------------------------------------------------------------------------------------------------ core ops v1 */
typedef struct uvg_core_ops {
    uint32_t    size;                /* sizeof(uvg_core_ops) of the core */
    uint16_t    abi_major;           /* UVG_CORE_ABI_MAJOR: another major is refused */
    uint16_t    abi_minor;
    const char *name;                /* "uniq-vgpu-core" */
    const char *build_id;            /* identity of the build (version, git, marker) */
    const char *envelope;            /* frozen guest envelope (PCI shape, PVG MMIO/FIFO contract): must equal the running
                                      * core's, else the reload is refused */

    /* -------------------------------------------------------------- lifecycle */
    /* The record tags export_state() will write (tag ids with UVG_TAG_MUST_UNDERSTAND) into tags[0..max), the count
     * returned; plus a hint line ("key=value ...", e.g. "qmu=/path/libmlapi.so") for the successor's probe. */
    size_t (*describe)(void *priv, uint32_t *tags, size_t max, char *hint, size_t hintlen);
    /* Before anything of the running core changes: can this core adopt a record with these tags?  opts: the operator's
     * "core:PATH,opts" options (may be ""), hint: the old core's describe() hint.  Loads what create() needs (its
     * libmlapi copy) so create() cannot fail on a missing library.  0, or -errno with the reason in why. */
    int    (*probe)(const uvg_shim_services *svc, const char *opts, const char *hint, const uint32_t *tags,
                    size_t ntags, char *why, size_t whylen);
    /* rec == NULL: the device's first creation (qdev-host setup(): PCI config space, regions, IRQs on svc->vfu, before
     * vfu_realize_ctx).  rec != NULL: from a predecessor's record (the context is realized and serving; config space
     * is untouched), quiesced when svc->quiesced().  The record's fds and maps become the core's only on success
     * (the shim then marks it adopted).  0 and a non-NULL *priv (0 with a NULL *priv is refused as a failure, at boot
     * as at a reload), or -errno with the reason in why: the record's fds and maps were not kept (a rollback may create
     * from it again).  Until a failed creation's Session passes an OK producer barrier its callbacks keep the record's
     * backing in view (read_vram, the scanout) and its device loop; only then does the creator forget them.
     * -ENOTRECOVERABLE only: the failed creation's own Session could not prove its callback producers ceased, so it was
     * not destroyed and the record's backing stays reachable by it, with its device loop and workers serving them until
     * process exit: the shim never rolls back onto that backing and never releases it (it marks the record adopted);
     * the device goes down.  A stored producer exception of that Session is delivered by teardown(NULL) at exit. */
    int    (*create)(const uvg_shim_services *svc, const uvg_record *rec, void **priv, char *why, size_t whylen);
    /* Suspend and serialize (quiesced, vCPUs stopped).  Exactly one of three terminal outcomes:
     *   < 0 (-errno)       REFUSED: only before the point of no return (the Session's willSuspend refused, a
     *                      precondition failed, the rollback image of the running libmlapi could not be reserved).
     *                      Nothing changed, *out holds nothing (no bytes, fds, maps or owner) and the core keeps
     *                      serving.
     *   0                  EXPORTED: every thread of the core is joined, every callback producer of its Session has
     *                      ceased and the Session is destroyed; *out is the complete record (with the Session state,
     *                      or with UVG_EXPORT_RESET written as asked) and always carries the exact image of the
     *                      running libmlapi (QMU_INSTANCE: absolute path + fd index), reserved before willSuspend, from
     *                      which a creator rolls back.  priv takes no device op any more (only retire()).
     *   UVG_EXPORT_LOST    LOST: past the point of no return the guest GPU state could not be handed over (finishSuspend
     *                      failed, the record writer failed, a callback producer did not quiesce).  With an OK producer
     *                      barrier threads and producers are handled as for EXPORTED; priv takes only retire().  *out owns every device resource it carries (fds,
     *                      maps; owner set, free_record releases them); out->bytes is a complete record whose IDENT flags
     *                      carry UVG_EXPORT_LOST (a successor starts the guest protocol fresh, as for --reset), or NULL
     *                      when not even that could be written (no core can be created from it: the device goes down).
     *                      A Session whose callback producers did not reach their terminal barrier is never destroyed
     *                      and its backing never moves: *out is then empty (no bytes, fds or maps), the core keeps them
     *                      and stays mapped (retire > 0), and everything those producers can still reach keeps serving
     *                      them until process exit: the backing (VRAM, scanout memfd and udmabuf), the device loop that
     *                      runs the jobs they submit and the workers those jobs feed (none is stopped or joined).  A
     *                      producer exception QMetal stored is NOT propagated from export_state: it is delivered at
     *                      process exit by teardown(NULL), unchanged, on the main thread before the PCI parent goes.
     *                      The shim never keeps a LOST core active and never reports the reload as ok.
     * Every control request the core accepted (control() returned 0) is answered (reply->fn exactly once) before
     * export_state returns, whatever the outcome. */
    int    (*export_state)(void *priv, uint32_t flags, uvg_record *out, char *why, size_t whylen);
    void   (*free_record)(uvg_record *rec);
    /* priv: an exported priv (freed here), or NULL (a core that was only probed, or whose create failed).  Returns 0
     * when nothing references the core's code any more (the shim may dlclose it), > 0 when it must stay mapped. */
    int    (*retire)(void *priv);
    /* qdp teardown (process exit): the quit stop phase.  teardown(NULL): called at process exit on every retired core
     * whose retire() returned > 0 (kept mapped): it delivers what it still owns at exit (a Session kept because its
     * callback producers never reached their barrier rethrows the producer's stored exception here, on the main
     * thread before the PCI parent goes, QMetal ec9e59932 qmetal_unified.h) */
    void   (*teardown)(void *priv);

    /* -------------------------------------------------------------- device (qdp semantics; host main loop) */
    ssize_t (*bar0_access)(void *priv, char *buf, size_t count, loff_t off, bool is_write);
    void    (*intx_state)(void *priv, uint32_t start, uint32_t count, bool mask);
    int     (*reset)(void *priv, vfu_reset_type_t type);
    int     (*quiesce)(void *priv);
    void    (*resume)(void *priv);
    void    (*dma_register)(void *priv, const qdp_dma_region *region);
    void    (*dma_unregister)(void *priv, const qdp_dma_region *region);
    bool    (*get_scanout)(void *priv, qdp_scanout *out);
    bool    (*get_cursor)(void *priv, qdp_cursor *out);
    int     (*ui_info)(void *priv, const qdp_ui_info *info);

    /* -------------------------------------------------------------- control */
    int         (*swap)(void *priv, const char *arg);                          /* qdp v3 warm swap */
    int         (*reload_backend)(void *priv, const char *path, uint32_t flags); /* qdp v4 libmlapi reload */
    const char *(*backend_report)(void *priv, char *buf, size_t len);         /* qdp v4 */
    /* qdp v5 control: every verb the shim does not handle itself ("reload", "status", "abi") */
    int         (*control)(void *priv, const char *line, uint32_t flags, const qdp_control_reply *reply);
} uvg_core_ops;

typedef const uvg_core_ops *(*uvg_core_v1_fn)(void);

/* Optional symbol from the admitted core image (the frozen v1 ops table does
 * not grow). Its output follows the request-associated QDP v1 outcome
 * contract. An old core lacking this symbol cannot report nested outcomes. */
#define UVG_CORE_RELOAD_OUTCOME_SYMBOL "uvg_core_reload_outcome_v1"
typedef int (*uvg_core_reload_outcome_v1_fn)(void *priv, const char *path, uint32_t flags, uint64_t request_id,
                                             qdp_reload_outcome_v1 *result);

#endif /* UVG_CORE_H */
