/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_usc_virtq: the uvg-scaler split virtqueue (production usc_virtq.c) on a synthetic ring in a flat guest RAM.
 * Contract: VIRTIO 1.x §2.7 (split virtqueue, indirect descriptors) and the reference chain shape
 * [device-readable request][device-writable response] (catalog SC-VIO-03, S1 0xa270/0xa314/0xa4f8/0xa3bc/0xa464),
 * readable and writable totals as S5 FUN_1001c7998 gathers them (SC-VIO-04).  No libvfio-user, no VM.
 */
#define _GNU_SOURCE
#include "usc_virtq.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static int checks, failures;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

#define RAM_BASE 0x80000000ull
#define RAM_LEN  0x40000ull
static uint8_t ram[RAM_LEN];
static void *flat_map(void *ctx, uint64_t gpa, uint64_t len)
{
    (void)ctx;
    if (!len || gpa < RAM_BASE || gpa + len < gpa || gpa + len > RAM_BASE + RAM_LEN) return NULL;
    return ram + (gpa - RAM_BASE);
}
static uint8_t *G(uint64_t gpa) { return ram + (gpa - RAM_BASE); }

#define QSZ    256u
#define DESC   (RAM_BASE + 0x0000)   /* 16 * 256 */
#define AVAIL  (RAM_BASE + 0x1000)
#define USED   (RAM_BASE + 0x2000)
#define ITAB   (RAM_BASE + 0x3000)   /* an indirect table */
#define BUF    (RAM_BASE + 0x8000)

static usc_vq vq;
static uint16_t avail_idx;

static void reset_ring(void)
{
    memset(ram, 0, sizeof ram);
    memset(&vq, 0, sizeof vq);
    vq.size = QSZ; vq.ready = 1; vq.desc = DESC; vq.avail = AVAIL; vq.used = USED;
    avail_idx = 0;
}
static void desc_at(uint64_t table, unsigned i, uint64_t addr, uint32_t len, uint16_t flags, uint16_t next)
{
    uint8_t *d = G(table + 16ull * i);
    memcpy(d, &addr, 8); memcpy(d + 8, &len, 4); memcpy(d + 12, &flags, 2); memcpy(d + 14, &next, 2);
}
static void post(uint16_t head)
{
    memcpy(G(AVAIL + 4 + 2ull * (avail_idx % QSZ)), &head, 2);
    avail_idx++;
    memcpy(G(AVAIL + 2), &avail_idx, 2);
}
static uint16_t used_idx(void) { uint16_t v; memcpy(&v, G(USED + 2), 2); return v; }
static void used_elem(unsigned slot, uint32_t *id, uint32_t *len) { memcpy(id, G(USED + 4 + 8ull * slot), 4); memcpy(len, G(USED + 8 + 8ull * slot), 4); }

static void test_direct(void)
{
    usc_chain c;
    uint8_t rb[0x40], wb[0x40];
    reset_ring();
    check(usc_vq_pop(&vq, flat_map, NULL, &c) == 0, "empty ring: nothing to pop");
    for (int i = 0; i < 0x20; i++) G(BUF)[i] = (uint8_t)(i + 1);
    desc_at(DESC, 3, BUF, 0x20, USC_VQ_DESC_F_NEXT, 7);
    desc_at(DESC, 7, BUF + 0x100, 0x20, USC_VQ_DESC_F_WRITE, 0);
    post(3);
    int rc = usc_vq_pop(&vq, flat_map, NULL, &c);
    check(rc == 1 && c.head == 3 && c.nseg == 2 && c.rlen == 0x20 && c.wlen == 0x20 && vq.last_avail == 1,
          "T-VQ-2 [readable 0x20][writable 0x20]: head 3, 2 segments, totals 0x20/0x20");
    check(usc_vq_gather(&c, flat_map, NULL, rb, 0x20) == 0 && !memcmp(rb, G(BUF), 0x20), "gather: the request bytes");
    check(usc_vq_gather(&c, flat_map, NULL, rb, 0x21) < 0, "gather beyond the readable total refused");
    for (int i = 0; i < 0x20; i++) wb[i] = (uint8_t)(0x80 + i);
    check(usc_vq_scatter(&c, flat_map, NULL, wb, 0x20) == 0 && !memcmp(G(BUF + 0x100), wb, 0x20), "scatter: the response bytes");
    memset(G(BUF + 0x100), 0, 0x40);
    check(usc_vq_scatter(&c, flat_map, NULL, wb, 0x21) < 0 && G(BUF + 0x100)[0] == 0,
          "scatter beyond the writable total refused, nothing written");
    check(usc_vq_retire(&vq, flat_map, NULL, c.head, 0x20) == 0 && used_idx() == 1, "retire: used idx 1");
    uint32_t id, len;
    used_elem(0, &id, &len);
    check(id == 3 && len == 0x20, "retire: used elem {3, 0x20}");
    check(usc_vq_pop(&vq, flat_map, NULL, &c) == 0, "after the pop the ring is empty again");
}

static void test_split(void)
{
    usc_chain c;
    uint8_t rb[0x610];
    reset_ring();
    for (int i = 0; i < 0x610; i++) G(BUF)[i] = (uint8_t)(i * 3);
    /* a 0x610 request split over three readable segments (page crossing), the response over two */
    desc_at(DESC, 0, BUF, 0x100, USC_VQ_DESC_F_NEXT, 1);
    desc_at(DESC, 1, BUF + 0x100, 0x500, USC_VQ_DESC_F_NEXT, 2);
    desc_at(DESC, 2, BUF + 0x600, 0x10, USC_VQ_DESC_F_NEXT, 3);
    desc_at(DESC, 3, BUF + 0x1000, 0x10, USC_VQ_DESC_F_WRITE | USC_VQ_DESC_F_NEXT, 4);
    desc_at(DESC, 4, BUF + 0x2000, 0x600, USC_VQ_DESC_F_WRITE, 0);
    post(0);
    int rc = usc_vq_pop(&vq, flat_map, NULL, &c);
    check(rc == 1 && c.nseg == 5 && c.rlen == 0x610 && c.wlen == 0x610, "T-VQ-2 split chain: 3 readable + 2 writable segments, 0x610/0x610");
    check(usc_vq_gather(&c, flat_map, NULL, rb, 0x610) == 0 && !memcmp(rb, G(BUF), 0x610), "split gather: contiguous request");
    for (int i = 0; i < 0x610; i++) rb[i] = (uint8_t)~rb[i];
    check(usc_vq_scatter(&c, flat_map, NULL, rb, 0x610) == 0 && !memcmp(G(BUF + 0x1000), rb, 0x10) &&
          !memcmp(G(BUF + 0x2000), rb + 0x10, 0x600), "split scatter: 0x10 into the first writable segment, the rest into the second");
}

static void test_indirect(void)
{
    usc_chain c;
    reset_ring();
    desc_at(ITAB, 0, BUF, 0x10, USC_VQ_DESC_F_NEXT, 1);
    desc_at(ITAB, 1, BUF + 0x10, 0x10, USC_VQ_DESC_F_NEXT, 2);
    desc_at(ITAB, 2, BUF + 0x100, 0x20, USC_VQ_DESC_F_WRITE, 0);
    desc_at(DESC, 9, ITAB, 3 * 16, USC_VQ_DESC_F_INDIRECT, 0);
    post(9);
    int rc = usc_vq_pop(&vq, flat_map, NULL, &c);
    check(rc == 1 && c.head == 9 && c.nseg == 3 && c.rlen == 0x20 && c.wlen == 0x20,
          "T-VQ-2 indirect table at the head: 3 segments, 0x20/0x20, the head index retired");
    /* the indirect descriptor's own WRITE flag is ignored (VIRTIO §2.7.5.3.2) */
    reset_ring();
    desc_at(ITAB, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 1);
    desc_at(ITAB, 1, BUF + 0x100, 0x20, USC_VQ_DESC_F_WRITE, 0);
    desc_at(DESC, 0, ITAB, 2 * 16, USC_VQ_DESC_F_INDIRECT | USC_VQ_DESC_F_WRITE, 0);
    post(0);
    check(usc_vq_pop(&vq, flat_map, NULL, &c) == 1 && c.rlen == 0x20 && c.wlen == 0x20, "indirect: the referring descriptor's WRITE flag ignored");
}

static void expect_bad(const char *what)
{
    usc_chain c;
    uint16_t la = vq.last_avail;
    int rc = usc_vq_pop(&vq, flat_map, NULL, &c);
    check(rc < 0 && vq.last_avail == la, "malformed (%s): refused, last_avail unchanged", what);
}

static void test_malformed(void)
{
    reset_ring();
    desc_at(DESC, 0, BUF + 0x100, 0x20, USC_VQ_DESC_F_WRITE | USC_VQ_DESC_F_NEXT, 1);
    desc_at(DESC, 1, BUF, 0x20, 0, 0);
    post(0); expect_bad("readable after writable");
    reset_ring(); post(QSZ); expect_bad("head index >= queue size");
    reset_ring(); desc_at(DESC, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, QSZ); post(0); expect_bad("next index >= queue size");
    reset_ring(); desc_at(DESC, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 1); desc_at(DESC, 1, BUF, 0x20, USC_VQ_DESC_F_NEXT, 0);
    post(0); expect_bad("a loop 0 -> 1 -> 0");
    reset_ring(); desc_at(DESC, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 1); desc_at(DESC, 1, ITAB, 32, USC_VQ_DESC_F_INDIRECT, 0);
    desc_at(ITAB, 0, BUF + 0x100, 0x20, USC_VQ_DESC_F_WRITE, 0); post(0); expect_bad("an indirect descriptor that is not the head");
    reset_ring(); desc_at(DESC, 0, ITAB, 16, USC_VQ_DESC_F_INDIRECT | USC_VQ_DESC_F_NEXT, 1); desc_at(ITAB, 0, BUF, 0x20, 0, 0);
    post(0); expect_bad("INDIRECT together with NEXT");
    reset_ring(); desc_at(ITAB, 0, ITAB + 0x100, 16, USC_VQ_DESC_F_INDIRECT, 0); desc_at(DESC, 0, ITAB, 16, USC_VQ_DESC_F_INDIRECT, 0);
    post(0); expect_bad("a nested indirect table");
    reset_ring(); desc_at(DESC, 0, ITAB, 24, USC_VQ_DESC_F_INDIRECT, 0); post(0); expect_bad("indirect table length not a multiple of 16");
    reset_ring(); desc_at(DESC, 0, ITAB, 0, USC_VQ_DESC_F_INDIRECT, 0); post(0); expect_bad("indirect table length 0");
    reset_ring(); desc_at(ITAB, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 5); desc_at(DESC, 0, ITAB, 32, USC_VQ_DESC_F_INDIRECT, 0);
    post(0); expect_bad("indirect next index beyond the table");
    reset_ring(); desc_at(ITAB, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 0); desc_at(DESC, 0, ITAB, 16, USC_VQ_DESC_F_INDIRECT, 0);
    post(0); expect_bad("indirect loop");
    reset_ring(); desc_at(DESC, 0, RAM_BASE + RAM_LEN + 0x1000, 16 * 4, USC_VQ_DESC_F_INDIRECT, 0); post(0);
    expect_bad("indirect table not in guest RAM");
    reset_ring(); vq.desc = RAM_BASE + RAM_LEN; post(0); expect_bad("descriptor table not in guest RAM");
    reset_ring(); vq.avail = RAM_BASE + RAM_LEN; expect_bad("available ring not in guest RAM");
    reset_ring(); vq.size = 100; post(0); expect_bad("queue size not a power of two");
    reset_ring(); vq.ready = 0; post(0); expect_bad("queue not enabled");
    reset_ring(); vq.desc = DESC + 8; post(0); expect_bad("descriptor table not 16-aligned");
    reset_ring(); vq.avail = AVAIL + 1; expect_bad("available ring not 2-aligned");
    reset_ring(); vq.used = USED + 2; post(0); expect_bad("used ring not 4-aligned");
    /* the readable/writable segments themselves are resolved at gather/scatter: an unmapped buffer is refused there */
    {
        usc_chain c;
        uint8_t b[0x20];
        reset_ring(); desc_at(DESC, 0, RAM_BASE + RAM_LEN, 0x20, USC_VQ_DESC_F_NEXT, 1); desc_at(DESC, 1, BUF, 0x20, USC_VQ_DESC_F_WRITE, 0);
        post(0);
        check(usc_vq_pop(&vq, flat_map, NULL, &c) == 1 && usc_vq_gather(&c, flat_map, NULL, b, 0x20) < 0,
              "a readable buffer outside guest RAM: popped, gather refused");
        reset_ring(); desc_at(DESC, 0, BUF, 0x20, USC_VQ_DESC_F_NEXT, 1);
        desc_at(DESC, 1, BUF + 0x100, 0x10, USC_VQ_DESC_F_WRITE | USC_VQ_DESC_F_NEXT, 2);
        desc_at(DESC, 2, RAM_BASE + RAM_LEN, 0x10, USC_VQ_DESC_F_WRITE, 0);
        post(0);
        memset(b, 0x77, sizeof b);
        check(usc_vq_pop(&vq, flat_map, NULL, &c) == 1 && usc_vq_scatter(&c, flat_map, NULL, b, 0x20) < 0 && G(BUF + 0x100)[0] == 0,
              "a writable buffer partly outside guest RAM: scatter refused before any byte is written");
    }
}

static void test_wrap(void)
{
    usc_chain c;
    reset_ring();
    vq.last_avail = 0xffff; vq.used_idx = 0xffff; avail_idx = 0xffff;
    memcpy(G(USED + 2), &vq.used_idx, 2);
    desc_at(DESC, 4, BUF, 8, USC_VQ_DESC_F_NEXT, 5);
    desc_at(DESC, 5, BUF + 0x100, 8, USC_VQ_DESC_F_WRITE, 0);
    post(4);   /* slot 0xffff % 256 = 255, idx -> 0 */
    check(usc_vq_pop(&vq, flat_map, NULL, &c) == 1 && c.head == 4 && vq.last_avail == 0, "avail index wraps 0xffff -> 0");
    check(usc_vq_retire(&vq, flat_map, NULL, 4, 8) == 0 && used_idx() == 0 && vq.used_idx == 0, "used index wraps 0xffff -> 0");
    uint32_t id, len;
    used_elem(255, &id, &len);
    check(id == 4 && len == 8, "the wrapped used element is in slot 255");
}

static void test_many_segments(void)
{
    usc_chain c;
    reset_ring();
    for (unsigned i = 0; i < 255; i++) desc_at(DESC, i, BUF + i, 1, USC_VQ_DESC_F_NEXT, (uint16_t)(i + 1));
    desc_at(DESC, 255, BUF + 0x200, 1, USC_VQ_DESC_F_WRITE, 0);
    post(0);
    check(usc_vq_pop(&vq, flat_map, NULL, &c) == 1 && c.nseg == 256 && c.rlen == 255 && c.wlen == 1,
          "a chain of 256 descriptors (the queue size) is accepted");
}

int main(void)
{
    test_direct();
    test_split();
    test_indirect();
    test_malformed();
    test_wrap();
    test_many_segments();
    printf("test_usc_virtq: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
