/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * usc_virtq.h - the split virtqueue of the uvg-scaler device: pop one descriptor chain as a segment list (direct
 * or one indirect table at the head), gather its device-readable bytes, scatter the answer into its device-writable
 * segments, retire it on the used ring.
 *
 * CLEAN-ROOM from the VIRTIO 1.x split-virtqueue rules (§2.7: descriptor table, available and used rings, indirect
 * descriptors).  Why not the VT plugin's vtpv_virtq (the design's D-SC-1 reuse): it refuses indirect descriptors,
 * which this device offers (VIRTIO_F_INDIRECT_DESC, as the VT device) and the design's T-VQ-2 requires; it does
 * not report the writable total that the reference's "Write buffer too small" check needs (S5 FUN_1001c7998); and
 * its used-ring publication has no store fence, which an arm64 host needs between the element and the index.
 * Recorded as DV-SC-IMPL in the receipt; the VT code is untouched.
 *
 * Every guest address is resolved through the caller's map callback at each access, so a chain popped before a
 * guest memory map change is written back by guest-physical address afterwards.
 */
#ifndef USC_VIRTQ_H
#define USC_VIRTQ_H

#include <stddef.h>
#include <stdint.h>

#include "usc_wire.h"   /* usc_map_fn */

#ifdef __cplusplus
extern "C" {
#endif

#define USC_VQ_DESC_F_NEXT     1u
#define USC_VQ_DESC_F_WRITE    2u
#define USC_VQ_DESC_F_INDIRECT 4u
#define USC_VQ_MAX_SIZE        256u   /* the device's queue_size (design §4.2) */
#define USC_VQ_MAX_SEGS        256u   /* segments in one chain (direct, or one indirect table) */

typedef struct usc_vq {
    uint16_t size;        /* queue_size; a power of two <= USC_VQ_MAX_SIZE */
    uint8_t  ready;       /* queue_enable */
    uint64_t desc, avail, used;
    uint16_t last_avail;  /* next available index to consume */
    uint16_t used_idx;    /* the device's used-ring producer index */
} usc_vq;

typedef struct usc_seg {
    uint64_t gpa;
    uint32_t len;
    uint8_t  write;       /* device-writable */
} usc_seg;

typedef struct usc_chain {
    uint16_t head;
    uint32_t nseg;
    uint64_t rlen, wlen;  /* device-readable / device-writable totals */
    usc_seg  seg[USC_VQ_MAX_SEGS];
} usc_chain;

/* Is the queue usable (ready, a power-of-two size, the three ring addresses set)? */
int usc_vq_ready(const usc_vq *vq);

/* Pop the next available chain into *c.  1 = popped (last_avail advanced), 0 = none available, <0 = a malformed
 * ring or chain (an unmapped ring/descriptor, a head or next index out of range, a loop or more than
 * USC_VQ_MAX_SEGS segments, an indirect descriptor that is not the head or is chained, a nested indirect, an
 * indirect table whose length is not a multiple of 16, or a device-readable segment after a device-writable one). */
int usc_vq_pop(usc_vq *vq, usc_map_fn map, void *ctx, usc_chain *c);

/* Copy the first n device-readable bytes of c into buf.  0, or -1 when n > c->rlen or a segment is not mapped. */
int usc_vq_gather(const usc_chain *c, usc_map_fn map, void *ctx, uint8_t *buf, size_t n);

/* Copy src[0..n) into c's device-writable segments, in order.  0, or -1 when n > c->wlen or a segment is not
 * mapped (nothing is written then: every segment is resolved first). */
int usc_vq_scatter(const usc_chain *c, usc_map_fn map, void *ctx, const uint8_t *src, size_t n);

/* Publish {head, len} on the used ring (element, release fence, index).  0, or -1 on an unmapped used ring. */
int usc_vq_retire(usc_vq *vq, usc_map_fn map, void *ctx, uint16_t head, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* USC_VIRTQ_H */
