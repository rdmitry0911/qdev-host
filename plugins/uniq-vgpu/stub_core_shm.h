/*
 * stub_core_shm.h - TEST ONLY: the shared counter file of stub_core.c copies (UVG_STUB_SHM), read by shim_core_test.c.
 * One slot per loaded copy (assigned by its constructor).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef STUB_CORE_SHM_H
#define STUB_CORE_SHM_H
#include <stdint.h>

#define STUB_MAX_SLOTS 256
#define STUB_LOG_BURST_COUNT 8192u

typedef struct stub_slot {
    char     id[16];
    uint32_t slot, loaded, unloaded, alive;
    uint64_t describe, probe, create, create_failed, export_calls, records_made, records_freed, free_record_calls,
             foreign_free, retire_calls, teardown;
    uint64_t bar0, intx, reset, quiesce, resume, dma_reg, dma_unreg, scanout, cursor, ui_info, swap, reload_backend,
             report, control, irq_delivered;
    uint64_t scan_ino;
    uint32_t created_quiesced, replayed, refuse_quiesce;
    uint32_t service_attempts; /* independent attempts, not forwards */
    int32_t service_irq_result;
    uint32_t frame_done, watch_closed, watch_done, stderr_locked, shim_log_attempts;
    char     from[16];          /* STUB_ID of the record this copy was created from */
    char     skipped[32];       /* the last optional tag it skipped */
    char     probe_hint[256];   /* "opts|hint" its probe got */
    char     replay[1024];      /* "iova:len:dev:ino:fd_offset:prot;" per region replayed at create */
} stub_slot;

typedef struct stub_shm {
    uint32_t  next;
    uint32_t  pad;
    stub_slot slot[STUB_MAX_SLOTS];
    uint64_t  service_frame_sequence; /* shared across test-core generations */
    uint32_t  irq_a_done, irq_b_done;
    int32_t   irq_a_result, irq_b_result;
} stub_shm;

#endif
