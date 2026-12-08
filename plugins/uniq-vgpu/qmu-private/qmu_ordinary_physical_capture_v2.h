/* Complete PRIVATE DMA matched-peer protocol. Public qmu_config/full18 unchanged. */
#ifndef QMU_PRIVATE_ORDINARY_PHYSICAL_CAPTURE_V2_H
#define QMU_PRIVATE_ORDINARY_PHYSICAL_CAPTURE_V2_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct qmu_session qmu_session;
#define QMU_PRIVATE_ORDINARY_PHYSICAL_CAPTURE_V2_VERSION 2u
/* D-ARM64-ALIAS-ROWPAD-TAIL: the capture REQUEST version 3 (the handoff/install/API structs stay version 2) added
 * tail_padding_length: host-owned, sealed scratch bytes (a page multiple, may be 0) that the provider places after
 * allocation_length in the SAME export and mapping.  The described view's allocation_length is then
 * allocation_length + tail_padding_length; the visible span (visible_offset, literal_length) and every guest piece are
 * unchanged.  It keeps a driver's laid-out rows past the guest pages inside the export (lavapipe pads a LINEAR image to
 * 4 rows) without touching guest memory or coherence.
 * D-L125-SHARED-CAPTURE-LIST-ORDER9: the REQUEST is version 4.  It adds `flags` and a zero `reserved`.
 * QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER: the consumer imports the described contiguous mapping by host pointer
 * (VK_EXT_external_memory_host, the NVIDIA policy) and never the dma-buf, as the reference wraps one virtual mapping of
 * the task pages with no copy (-[PGLocalTask newMemoryMapBufferForVirtualPage:length:] + newBufferWithBytesNoCopy).
 * The provider then makes NO export (no UDMABUF_CREATE_LIST, whose one-shot item-list copy is a contiguous kernel
 * allocation that fails on a fragmented host): describe succeeds once the mapping exists and reports dma_buf_fd = -1.
 * Without the flag nothing changes: one export, describe only with fd >= 0.  Any other flag bit or a nonzero reserved
 * is refused with no effect, and a provider of an older version refuses version 4 with no effect (fail closed). */
#define QMU_PRIVATE_ORDINARY_PHYSICAL_REQUEST_VERSION 4u
#define QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER 1u
struct qmu_ordinary_physical_piece_v2 {
    uint64_t gpa, logical_offset, length;
    /* Original map RETURN witness, never an address to reverse-translate. */
    const void *mapped_pointer;
};
struct qmu_ordinary_physical_request_v2 {
    uint32_t version, struct_size;
    uint32_t task_id, resource_id;
    uint64_t task_epoch, object_epoch, source_va;
    /* Every byte of allocation_length is covered by captured pieces. */
    uint64_t allocation_length, visible_offset, literal_length, allocation_alignment;
    uint64_t piece_count;
    const struct qmu_ordinary_physical_piece_v2 *pieces;
    uint64_t tail_padding_length; /* request version 3; see QMU_PRIVATE_ORDINARY_PHYSICAL_REQUEST_VERSION */
    uint32_t flags;               /* request version 4: 0 or QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER */
    uint32_t reserved;            /* request version 4: zero */
};
struct qmu_ordinary_physical_view_v2 {
    void *allocation;
    uint64_t allocation_length;
    void *visible_pointer;
    uint64_t visible_offset, visible_length;
    /* Borrowed real export owned by SAME span until explicit release_span.
     * fd0 is valid. Describe succeeds only after export returned fd >= 0, except for a
     * QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER request: no export, dma_buf_fd = -1. */
    int32_t dma_buf_fd;
    uint32_t reserved; /* zero */
};
struct qmu_ordinary_physical_handoff_v2 {
    uint32_t version, struct_size;
    /* One genuinely acquired reference, consumed only by nonnull prepare. */
    void *acquired_context;
    void *memory_ctx_identity; /* exact ordinary callbacks.user_ctx */
    bool (*stop)(void *);
    void (*release_context)(void *);
    /* V2 selects DMA export before native import, with no HOST fallback (a request version 4 HOST_POINTER request
     * has no export at all: that consumer's import is the host pointer, not a fallback).
     * Publish partial owner BEFORE first MR/FD/mapping/export effect. A false
     * describe leaves that SAME owner for explicit returned retirement. */
    void (*capture)(void *, const struct qmu_ordinary_physical_request_v2 *, void **);
    bool (*describe)(const void *, struct qmu_ordinary_physical_view_v2 *);
    bool (*mark_dirty)(void *, uint64_t, uint64_t);
    void (*release_span)(void *);
};
enum qmu_ordinary_physical_install_result_v2 {
    QMU_ORDINARY_PHYSICAL_V2_INSTALLED = 1,
    QMU_ORDINARY_PHYSICAL_V2_REJECTED = 2,
    QMU_ORDINARY_PHYSICAL_V2_ESCAPE_RETAINED = 3,
    QMU_ORDINARY_PHYSICAL_V2_UNRETURNED = 4
};
struct qmu_private_ordinary_physical_capture_v2 {
    uint32_t version, struct_size;
    void *(*prepare)(qmu_session *, const struct qmu_ordinary_physical_handoff_v2 *);
    uint32_t (*install)(void *);
    /* False preserves original receipt/context/exception. No retry. */
    bool (*dispose_returned)(void *);
    /* Synchronous owned-worker call: true requires actual final delete leaf
     * AND normal qmu_destroy RETURN. Null receipt covers prepare rejection;
     * negotiate this complete getter before creating a Session. False retains
     * Session/receipt/context; it is never permission to retry or free them. */
    bool (*destroy_returned)(void *, qmu_session *);
};
#if defined(__GNUC__)
__attribute__((visibility("default")))
#endif
const struct qmu_private_ordinary_physical_capture_v2 *
qmu_get_private_ordinary_physical_capture_v2(void);
#ifdef __cplusplus
}
#endif
#endif
