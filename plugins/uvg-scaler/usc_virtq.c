/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * usc_virtq.c - split virtqueue of the uvg-scaler device (see usc_virtq.h).  CLEAN-ROOM from VIRTIO 1.x §2.7.
 */
#include "usc_virtq.h"

#include <string.h>

#include <stdint.h>

static uint16_t ld16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

/* VIRTIO §2.7 alignment: descriptor table 16, available ring 2, used ring 4.  The ring indices are then accessed
 * as aligned 16-bit atomics (an unaligned atomic faults on arm64). */
int usc_vq_ready(const usc_vq *vq)
{
    return vq->ready && vq->size && vq->size <= USC_VQ_MAX_SIZE && !(vq->size & (vq->size - 1)) &&
           vq->desc && vq->avail && vq->used && !(vq->desc & 15) && !(vq->avail & 1) && !(vq->used & 3);
}

typedef struct rdesc { uint64_t addr; uint32_t len; uint16_t flags, next; } rdesc;

static void rd_desc(const uint8_t *d, rdesc *r)
{
    r->addr = usc_ld64(d);
    r->len = usc_ld32(d + 8);
    r->flags = ld16(d + 12);
    r->next = ld16(d + 14);
}

static int add_seg(usc_chain *c, const rdesc *r)
{
    const uint8_t w = (r->flags & USC_VQ_DESC_F_WRITE) != 0;
    if (c->nseg >= USC_VQ_MAX_SEGS) return -1;
    if (!w && c->wlen) return -1;                       /* readable after writable (VIRTIO §2.7.4.2) */
    c->seg[c->nseg].gpa = r->addr;
    c->seg[c->nseg].len = r->len;
    c->seg[c->nseg].write = w;
    c->nseg++;
    if (w) c->wlen += r->len; else c->rlen += r->len;
    return 0;
}

/* Walk n descriptors of table (one direct table of the queue, or an indirect table); first = the start index.
 * An INDIRECT descriptor met here is refused: it is only valid as the head of a direct chain (handled by the
 * caller), never inside a chain or inside an indirect table (VIRTIO §2.7.5.3.1). */
static int walk(usc_chain *c, const uint8_t *table, uint32_t n, uint16_t first)
{
    uint16_t i = first;
    for (uint32_t steps = 0;; steps++) {
        rdesc r;
        if (i >= n || steps >= n) return -1;            /* out of range, or a loop */
        rd_desc(table + 16u * i, &r);
        if (r.flags & USC_VQ_DESC_F_INDIRECT) return -1;
        if (add_seg(c, &r) < 0) return -1;
        if (!(r.flags & USC_VQ_DESC_F_NEXT)) return 0;
        i = r.next;
    }
}

int usc_vq_pop(usc_vq *vq, usc_map_fn map, void *ctx, usc_chain *c)
{
    const uint8_t *avail, *desc;
    uint16_t aidx, head;

    if (!usc_vq_ready(vq)) return -1;
    avail = map(ctx, vq->avail, 4u + 2u * vq->size);
    desc = map(ctx, vq->desc, 16u * vq->size);
    if (!avail || !desc || ((uintptr_t)avail & 1)) return -1;
    aidx = __atomic_load_n((const uint16_t *)(const void *)(avail + 2), __ATOMIC_ACQUIRE);   /* LE host */
    if (aidx == vq->last_avail) return 0;
    head = ld16(avail + 4 + 2u * (vq->last_avail % vq->size));
    if (head >= vq->size) return -1;
    memset(c, 0, offsetof(usc_chain, seg));
    c->head = head;

    {
        rdesc h;
        rd_desc(desc + 16u * head, &h);
        if (h.flags & USC_VQ_DESC_F_INDIRECT) {
            const uint8_t *itab;
            /* VIRTIO §2.7.5.3.1: not together with NEXT; a whole number of descriptors; the table's own flags are
             * the only ones read (the referring descriptor's WRITE is ignored) */
            if (h.flags & USC_VQ_DESC_F_NEXT) return -1;
            if (!h.len || h.len % 16u || h.len / 16u > USC_VQ_MAX_SEGS) return -1;
            itab = map(ctx, h.addr, h.len);
            if (!itab) return -1;
            if (walk(c, itab, h.len / 16u, 0) != 0) return -1;
        } else if (walk(c, desc, vq->size, head) != 0) {
            return -1;
        }
    }
    vq->last_avail++;
    return 1;
}

int usc_vq_gather(const usc_chain *c, usc_map_fn map, void *ctx, uint8_t *buf, size_t n)
{
    size_t done = 0;
    if (n > c->rlen) return -1;
    for (uint32_t i = 0; i < c->nseg && done < n; i++) {
        const usc_seg *s = &c->seg[i];
        size_t take;
        const uint8_t *p;
        if (s->write) break;
        if (!s->len) continue;
        take = n - done < s->len ? n - done : s->len;
        p = map(ctx, s->gpa, take);
        if (!p) return -1;
        memcpy(buf + done, p, take);
        done += take;
    }
    return done == n ? 0 : -1;
}

int usc_vq_scatter(const usc_chain *c, usc_map_fn map, void *ctx, const uint8_t *src, size_t n)
{
    uint8_t *dst[USC_VQ_MAX_SEGS];
    size_t left = n;
    if (n > c->wlen) return -1;
    /* resolve every target first: nothing is written unless all of it is mapped */
    for (uint32_t i = 0; i < c->nseg; i++) {
        const usc_seg *s = &c->seg[i];
        size_t take;
        dst[i] = NULL;
        if (!s->write || !s->len || !left) continue;
        take = left < s->len ? left : s->len;
        dst[i] = map(ctx, s->gpa, take);
        if (!dst[i]) return -1;
        left -= take;
    }
    left = n;
    for (uint32_t i = 0; i < c->nseg && left; i++) {
        const usc_seg *s = &c->seg[i];
        size_t take;
        if (!dst[i]) continue;
        take = left < s->len ? left : s->len;
        memcpy(dst[i], src + (n - left), take);
        left -= take;
    }
    return 0;
}

int usc_vq_retire(usc_vq *vq, usc_map_fn map, void *ctx, uint16_t head, uint32_t len)
{
    uint8_t *used = map(ctx, vq->used, 4u + 8u * vq->size);
    uint8_t *e;
    if (!used || !vq->size || ((uintptr_t)used & 3)) return -1;
    e = used + 4 + 8u * (vq->used_idx % vq->size);
    usc_st32(e, head);
    usc_st32(e + 4, len);
    vq->used_idx++;
    /* the element before the index (VIRTIO §2.7.8; a release store orders both on an arm64 host) */
    __atomic_store_n((uint16_t *)(void *)(used + 2), vq->used_idx, __ATOMIC_RELEASE);   /* LE host */
    return 0;
}
