/* pvg_mapper_bridge_test.c — off-VM unit test for the uniq-vgpu<->apple-videotoolbox bridge.
 *
 * Operates on a memfd standing in for the shared-memory object: publishes a surface as
 * uniq-vgpu's mapper ring would, then resolves it as apple-videotoolbox's resolve_buffer would,
 * checking the authoritative layout and the gpa pages survive the round trip (contiguous +
 * scattered), plus retract and miss.
 *
 * Build + run:
 *   gcc -std=c11 -O1 -Wall -Wextra -o /tmp/bridge_test pvg_mapper_bridge_test.c  (run /tmp/bridge_test)
 */
#define _GNU_SOURCE
#include "pvg_mapper_bridge.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
    return 1; } } while (0)

/* A region as uniq-vgpu makes it, in an object of its own; g_fd belongs to the latest one. */
static int g_fd = -1;
static pvg_mapper_bridge *table(void) {
    if (g_fd >= 0) close(g_fd);
    g_fd = memfd_create("bridge-test", 0);
    if (g_fd < 0 || ftruncate(g_fd, (off_t)pvg_mapper_bridge_bytes()) != 0) return NULL;
    void *p = mmap(NULL, pvg_mapper_bridge_bytes(), PROT_READ | PROT_WRITE, MAP_SHARED, g_fd, 0);
    return p == MAP_FAILED ? NULL : p;
}
static void drop(pvg_mapper_bridge *b) { munmap(b, pvg_mapper_bridge_bytes()); }
/* uniq-vgpu's order: reserve, then publish */
static int put(pvg_mapper_bridge *b, uint32_t id, const pvg_bridge_publish_info *info) {
    (void)pvg_mapper_bridge_reserve(b, g_fd, id, info->pixel_format, info->page_count);
    return pvg_mapper_bridge_publish(b, id, info);
}

static int test_contiguous_round_trip(pvg_mapper_bridge *b) {
    /* a 2-page 420v surface: Y plane then interleaved UV, contiguous gpa */
    uint64_t pages[2] = { 0x200000, 0x201000 };
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x34323076; /* '420v' */
    info.width = 64; info.height = 64;
    info.plane_count = 2;
    info.alloc_size = 2 * 4096;
    info.planes[0].offset = 0;    info.planes[0].bytes_per_row = 64; info.planes[0].size = 64 * 64;
    info.planes[1].offset = 4096; info.planes[1].bytes_per_row = 64; info.planes[1].size = 64 * 32;
    info.page_count = 2;
    info.gpa_pages = pages;
    info.page_size = 4096;
    CHECK(put(b, 7, &info) == 0);

    pvg_bridge_resolved r;
    CHECK(pvg_mapper_bridge_lookup(b, 7, &r) == 0);
    CHECK(r.mapping_id == 7);
    CHECK(r.pixel_format == 0x34323076);
    CHECK(r.width == 64 && r.height == 64);
    CHECK(r.plane_count == 2);
    CHECK(r.planes[0].bytes_per_row == 64);     /* authoritative stride (not a guess) */
    CHECK(r.planes[1].offset == 4096);
    CHECK(r.page_count == 2);
    CHECK(r.contiguous == 1);                   /* fast path: vt_map(gpa_base, size)   */
    CHECK(r.gpa_base == 0x200000);
    CHECK(r.gpa_pages[1] == 0x201000);
    printf("ok  contiguous publish -> resolve (authoritative layout)\n");
    return 0;
}

static int test_scattered_and_retract(pvg_mapper_bridge *b) {
    uint64_t pages[3] = { 0x400000, 0x409000, 0x402000 }; /* non-contiguous */
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x34323076;
    info.width = 96; info.height = 32; info.plane_count = 2;
    info.alloc_size = 3 * 4096;
    info.planes[0].bytes_per_row = 96;
    info.page_count = 3; info.gpa_pages = pages; info.page_size = 4096;
    CHECK(put(b, 42, &info) == 0);

    pvg_bridge_resolved r;
    CHECK(pvg_mapper_bridge_lookup(b, 42, &r) == 0);
    CHECK(r.contiguous == 0);                   /* scatter path: walk gpa_pages[]       */
    CHECK(r.page_count == 3);
    CHECK(r.gpa_pages[0] == 0x400000 && r.gpa_pages[1] == 0x409000 && r.gpa_pages[2] == 0x402000);

    /* the first surface is still resolvable alongside */
    CHECK(pvg_mapper_bridge_lookup(b, 7, &r) == 0);

    /* retract 42 -> miss; 7 still there */
    pvg_mapper_bridge_retract(b, 42);
    CHECK(pvg_mapper_bridge_lookup(b, 42, &r) == -1);
    CHECK(pvg_mapper_bridge_lookup(b, 7, &r) == 0);
    printf("ok  scattered publish, coexistence, retract -> miss\n");
    return 0;
}

static int test_misses_and_limits(pvg_mapper_bridge *b) {
    pvg_bridge_resolved r;
    CHECK(pvg_mapper_bridge_lookup(b, 0, &r) == -1);       /* id 0 never resolves (honest drop) */
    CHECK(pvg_mapper_bridge_lookup(b, 9999, &r) == -1);    /* unmapped id */

    pvg_bridge_publish_info info; memset(&info, 0, sizeof info);
    uint64_t one = 0x500000; info.gpa_pages = &one; info.page_count = 1; info.page_size = 4096;
    info.plane_count = 1; info.planes[0].bytes_per_row = 4;
    CHECK(put(b, 0, &info) == -1);   /* publishing id 0 refused */

    info.pixel_format = 0x34323076; /* '420v' */
    info.page_count = PVG_BRIDGE_MAX_PAGES + 1;            /* too many pages for a slot */
    CHECK(put(b, 5, &info) == -1);
    printf("ok  id-0 and unmapped miss, publish limits\n");
    return 0;
}

/* BRIDGE-4K-P010 (GVA cycle 3): a 3840x2160 'x420' (10-bit, two bytes a sample) decode-output
 * surface - luma 7680 B/row x 2160, CbCr 7680 B/row x 1080 = 24883200 B = 6075 pages - round
 * trips with every scattered page; the v1 4096-page slot refused it, so the guest's 10-bit lend
 * never reached the video device. */
static int test_4k_p010(pvg_mapper_bridge *b) {
    const uint32_t n = 6075;
    uint64_t *pages = malloc(n * sizeof *pages);
    if (!pages) return 1;
    for (uint32_t i = 0; i < n; i++) pages[i] = 0x100000000ull + (uint64_t)((i * 7919u) % n) * 4096u;
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x78343230; /* 'x420' */
    info.width = 3840; info.height = 2160; info.plane_count = 2;
    info.alloc_size = (uint64_t)n * 4096;
    info.planes[0].offset = 0;        info.planes[0].bytes_per_row = 7680; info.planes[0].size = 7680ull * 2160;
    info.planes[1].offset = 16588800; info.planes[1].bytes_per_row = 7680; info.planes[1].size = 7680ull * 1080;
    info.page_count = n; info.gpa_pages = pages; info.page_size = 4096;
    CHECK(PVG_BRIDGE_MAX_PAGES >= n);
    CHECK(put(b, 4321, &info) == 0);
    pvg_bridge_resolved *r = malloc(sizeof *r);
    if (!r) { free(pages); return 1; }
    CHECK(pvg_mapper_bridge_lookup(b, 4321, r) == 0);
    CHECK(r->pixel_format == 0x78343230 && r->page_count == n && r->contiguous == 0);
    CHECK(r->planes[1].offset == 16588800 && r->planes[1].bytes_per_row == 7680);
    CHECK(memcmp(r->gpa_pages, pages, n * sizeof *pages) == 0);
    pvg_mapper_bridge_retract(b, 4321);
    CHECK(pvg_mapper_bridge_lookup(b, 4321, r) == -1);
    free(r); free(pages);
    printf("ok  4K x420 surface (6075 scattered pages) round trip\n");
    return 0;
}

/* BRIDGE-VERSION-01: a region written by a writer of another layout version (a stale shm of the
 * 4096-page v1 bridge) is not valid for this reader (the reader then must not trust its slots). */
static int test_version(void) {
    pvg_mapper_bridge *b = table();
    if (!b) return 1;
    pvg_mapper_bridge_init(b, 4096);
    CHECK(PVG_BRIDGE_VERSION == 3u && pvg_mapper_bridge_valid(b));
    for (uint32_t old = 1; old < 3; old++) {
        b->version = old;
        CHECK(!pvg_mapper_bridge_valid(b));
    }
    drop(b);
    printf("ok  layout version 3; a v1 or v2 region is refused\n");
    return 0;
}

/* VT-ARM64-BRIDGE-PAGESIZE-01: the region's page_size is the size of the pages in gpa_pages. The
 * writer (uniq-vgpu) creates the region at 4096 before it knows the guest; the mapper publishes
 * guest pages (QMetal MAPPER-01: pub.page_size = the guest page size, 16 KiB for an arm64 guest).
 * The stand case (laptop VM 102, 2026-12-02): a 1920x1080 '420v' surface of 3114784 B in 191
 * scattered 16 KiB pages; the reader saw page_size 4096 (191 x 4096 = 782336 B) and dropped every
 * lent surface ("191 scattered pages cover less than the 3114784 B surface"). After the publish the
 * reader must see 16384, so the pages cover the surface; an x86 publish (4096) or one that does
 * not state its page size (0) leaves 4096. */
static int test_guest_page_size(void) {
    pvg_mapper_bridge *b = table();
    if (!b) return 1;
    pvg_mapper_bridge_init(b, 4096);                     /* as uniq-vgpu's pvg_bridge_get */
    enum { N = 191 };
    uint64_t pages[N];
    for (uint32_t i = 0; i < N; i++) pages[i] = 0x80000000ull + (uint64_t)((i * 37u) % N) * 16384u;
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x34323076; /* '420v' */
    info.width = 1920; info.height = 1080; info.plane_count = 2;
    info.alloc_size = 3114784;
    info.planes[0].offset = 0;       info.planes[0].bytes_per_row = 1920; info.planes[0].size = 1920u * 1080u;
    info.planes[1].offset = 2073600; info.planes[1].bytes_per_row = 1920; info.planes[1].size = 1920u * 540u;
    info.page_count = N; info.gpa_pages = pages; info.page_size = 16384;
    CHECK(put(b, 20, &info) == 0);
    pvg_bridge_resolved *r = malloc(sizeof *r);
    if (!r) { drop(b); return 1; }
    CHECK(pvg_mapper_bridge_lookup(b, 20, r) == 0);
    CHECK(r->page_count == N && r->contiguous == 0);
    CHECK(b->page_size == 16384);                         /* what apple-videotoolbox reads */
    CHECK((uint64_t)r->page_count * b->page_size >= r->alloc_size);
    /* a publish that does not state its page size keeps the region's */
    info.page_size = 0;
    CHECK(put(b, 21, &info) == 0 && b->page_size == 16384);
    /* x86: 4 KiB guest pages keep 4096 */
    pvg_mapper_bridge_init(b, 4096);
    info.page_size = 4096; info.page_count = 1; info.alloc_size = 4096;
    CHECK(put(b, 22, &info) == 0 && b->page_size == 4096);
    free(r); drop(b);
    printf("ok  arm64 16 KiB guest pages: the region states 16384 after the publish (191 pages cover 3114784 B)\n");
    return 0;
}

/* VT-ARM64-BRIDGE-SCOPE-01: the bridge holds decode-output surfaces only - the biplanar 4:2:0 formats the video
 * device lands into ('420v'/'420f' 8-bit, 'x420'/'xf20' 10-bit; apple-videotoolbox vt_land_bpp). On an arm64 guest
 * the stock driver maps EVERY IOSurface through the mapper (laptop VM 102, 2026-12-02: 29 RGhA/BGRA/x420 slots live
 * at an idle desktop, 102 MAPs in a minute), so with every surface published the 64 slots filled and the video
 * pool's '420v' surface id 70 (MAP logged 13:24:33.051) was never stored: "mapper id 70 is not in the mapper
 * bridge: frame not landed" x10. Here: 64 non-video publishes take no slot, the '420v' one resolves; every in-scope
 * format is stored; an id re-published as another format no longer resolves (it names another surface now). */
static int test_scope(void) {
    pvg_mapper_bridge *b = table();
    if (!b) return 1;
    pvg_mapper_bridge_init(b, 4096);
    uint64_t pages[191];
    for (uint32_t i = 0; i < 191; i++) pages[i] = 0x90000000ull + (uint64_t)i * 16384u;
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.width = 352; info.height = 352; info.plane_count = 1; info.alloc_size = 61 * 16384;
    info.page_count = 61; info.gpa_pages = pages; info.page_size = 16384;
    const uint32_t other[2] = { 0x52476841 /* 'RGhA' */, 0x42475241 /* 'BGRA' */ };
    for (uint32_t i = 0; i < 64; i++) {
        info.pixel_format = other[i & 1];
        CHECK(put(b, 100 + i, &info) == 1);     /* not a decode-output surface: not stored */
    }
    pvg_bridge_resolved *r = malloc(sizeof *r);
    if (!r) { drop(b); return 1; }
    CHECK(pvg_mapper_bridge_lookup(b, 100, r) == -1);
    info.pixel_format = 0x34323076; /* '420v' 1920x1080, the stand's pool surface */
    info.width = 1920; info.height = 1080; info.plane_count = 2; info.alloc_size = 3114784; info.page_count = 191;
    CHECK(put(b, 70, &info) == 0);
    CHECK(pvg_mapper_bridge_lookup(b, 70, r) == 0 && r->pixel_format == 0x34323076 && r->page_count == 191);
    const uint32_t in_scope[3] = { 0x34323066 /* '420f' */, 0x78343230 /* 'x420' */, 0x78663230 /* 'xf20' */ };
    for (uint32_t i = 0; i < 3; i++) {
        info.pixel_format = in_scope[i];
        CHECK(put(b, 71 + i, &info) == 0 && pvg_mapper_bridge_lookup(b, 71 + i, r) == 0);
    }
    info.pixel_format = 0x42475241; /* id 70 unmapped and mapped again as a BGRA surface */
    CHECK(put(b, 70, &info) == 1);
    CHECK(pvg_mapper_bridge_lookup(b, 70, r) == -1);
    free(r); drop(b);
    printf("ok  decode-output scope: 64 RGhA/BGRA publishes take no slot, '420v'/'420f'/'x420'/'xf20' resolve, a re-used id drops\n");
    return 0;
}

/* MAPPER-BRIDGE-FULL-IS-SILENT: the guest has 8191 mapping numbers and may use any of them, all at the same time; the
 * 65th surface used to find no place, and its pictures were dropped while the guest was told that the MAP had worked.
 * Every number has its own place now.  What cannot be stored (a surface of more pages than a place holds: an 8K film)
 * is known beforehand, so that the MAP can be refused. */
static int test_every_number_has_a_place(void) {
    pvg_mapper_bridge *b = table();
    pvg_bridge_resolved *r = malloc(sizeof *r);
    uint64_t *pages = calloc(PVG_BRIDGE_MAX_PAGES + 1, sizeof *pages);
    if (!b || !r || !pages) return 1;
    pvg_mapper_bridge_init(b, 4096);
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x34323076; info.width = 32; info.height = 32; info.plane_count = 2; info.alloc_size = 4096;
    info.page_count = 1; info.gpa_pages = pages;
    for (uint32_t id = 1; id < 8192; id += id < 300 ? 1 : 263) {
        pages[0] = 0x100000ull + (uint64_t)id * 4096u;
        CHECK(pvg_mapper_bridge_reserve(b, g_fd, id, info.pixel_format, 1) == 1);
        CHECK(put(b, id, &info) == 0);
    }
    for (uint32_t id = 1; id < 8192; id += id < 300 ? 1 : 263)
        CHECK(pvg_mapper_bridge_lookup(b, id, r) == 0 && r->mapping_id == id && r->gpa_pages[0] == 0x100000ull + (uint64_t)id * 4096u);
    pvg_mapper_bridge_retract(b, 150);
    CHECK(pvg_mapper_bridge_lookup(b, 150, r) == -1 && pvg_mapper_bridge_lookup(b, 151, r) == 0);

    /* reserve says beforehand what publish will do */
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 0, info.pixel_format, 1) == 0);
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 8192, info.pixel_format, 1) == 0 && put(b, 8192, &info) == -1);
    CHECK(pvg_mapper_bridge_lookup(b, 8192, r) == -1);
    /* A host-only surface has no guest pages.  A QMetal that nobody asks before a MAP says so with a count but no list. */
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 5, info.pixel_format, 0) == 0 && errno == EFAULT);
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 5, 0x42475241, 0) == 1);
    info.gpa_pages = NULL;
    CHECK(put(b, 5, &info) == -1 && pvg_mapper_bridge_lookup(b, 5, r) == -1);
    info.gpa_pages = pages; info.page_count = 0;
    CHECK(put(b, 6, &info) == -1 && pvg_mapper_bridge_lookup(b, 6, r) == -1);
    info.page_count = 12150;                                         /* 7680x4320 '420v' in 4 KiB pages */
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 7, info.pixel_format, info.page_count) == 0);
    CHECK(put(b, 7, &info) == -1);
    CHECK(pvg_mapper_bridge_lookup(b, 7, r) == -1);                   /* the number names another surface now */
    info.pixel_format = 0x42475241;                                   /* BGRA is never stored, so its size does not matter */
    CHECK(pvg_mapper_bridge_reserve(b, g_fd, 8, info.pixel_format, info.page_count) == 1);
    CHECK(put(b, 8, &info) == 1 && pvg_mapper_bridge_lookup(b, 8, r) == -1);
    /* no table at all: only the surfaces that belong into it are refused */
    CHECK(pvg_mapper_bridge_reserve(NULL, -1, 1, 0x34323076, 1) == 0);
    CHECK(pvg_mapper_bridge_reserve(NULL, -1, 1, 0x42475241, 1) == 1);
    CHECK(put(NULL, 1, &info) == -1);
    free(pages); free(r); drop(b);
    printf("ok  every mapping number has a place of its own; a surface that is too large is known beforehand\n");
    return 0;
}

/* Memory is given out before it is touched, and only what was given out is touched: neither a look for a number that was
 * never used nor its retract takes a page.  Without a reservation nothing is stored; a larger surface needs a new one. */
static int test_memory_first(void) {
    pvg_mapper_bridge *b = table();
    pvg_bridge_resolved *r = malloc(sizeof *r);
    uint64_t *pages = calloc(6075, sizeof *pages);
    struct stat before, after;
    if (!b || !r || !pages) return 1;
    CHECK(pvg_bridge_give(g_fd, 0, PVG_BRIDGE_HEAD_BYTES));
    CHECK(!pvg_mapper_bridge_fd_valid(g_fd));
    pvg_mapper_bridge_init(b, 4096);
    CHECK(pvg_mapper_bridge_fd_valid(g_fd));
    CHECK(fstat(g_fd, &before) == 0);
    for (uint32_t id = 0; id < 8200; id++) {
        CHECK(pvg_mapper_bridge_lookup(b, id, r) == -1);
        pvg_mapper_bridge_retract(b, id);
    }
    pvg_bridge_publish_info info;
    memset(&info, 0, sizeof info);
    info.pixel_format = 0x34323076; info.width = 64; info.height = 64; info.plane_count = 2;
    info.page_count = 2; info.gpa_pages = pages;
    CHECK(pvg_mapper_bridge_publish(b, 4000, &info) == -1);
    CHECK(fstat(g_fd, &after) == 0 && after.st_blocks == before.st_blocks);

    CHECK(put(b, 4000, &info) == 0);
    info.page_count = 3;    /* one page more than there is room for */
    CHECK(put(b, 4000, &info) == 0 && pvg_mapper_bridge_lookup(b, 4000, r) == 0 && r->page_count == 3);
    info.page_count = 6075;
    CHECK(pvg_mapper_bridge_publish(b, 4000, &info) == -1 && pvg_mapper_bridge_lookup(b, 4000, r) == -1);
    CHECK(put(b, 4000, &info) == 0 && pvg_mapper_bridge_lookup(b, 4000, r) == 0 && r->page_count == 6075);
    CHECK(fstat(g_fd, &after) == 0 && (after.st_blocks - before.st_blocks) * 512 <= 14 * 4096);
    /* the memory stays with the number: used again without the object */
    pvg_mapper_bridge_retract(b, 4000);
    CHECK(pvg_mapper_bridge_reserve(b, -1, 4000, info.pixel_format, 6075) == 1);
    CHECK(pvg_mapper_bridge_reserve(b, -1, 4001, info.pixel_format, 1) == 0 && errno == EBADF);
    char name[16];
    CHECK(pvg_mapper_bridge_object_name(name, sizeof name, "/x-mapper") == 0 && strcmp(name, "/x-mapper.v3") == 0);
    const char *volatile too_long = "/x-mapper-long";   /* volatile: no compiler warning about what is tested here */
    CHECK(pvg_mapper_bridge_object_name(name, sizeof name, too_long) == -1);
    free(pages); free(r); drop(b);
    printf("ok  memory is given out before it is touched, and looking takes none\n");
    return 0;
}

int main(void) {
    pvg_mapper_bridge *b = table();
    if (!b) return 2;
    pvg_mapper_bridge_init(b, 4096);
    int rc = 0;
    rc |= test_contiguous_round_trip(b);
    rc |= test_scattered_and_retract(b);
    rc |= test_misses_and_limits(b);
    rc |= test_4k_p010(b);
    rc |= test_version();
    rc |= test_guest_page_size();
    rc |= test_scope();
    rc |= test_every_number_has_a_place();
    rc |= test_memory_first();
    drop(b);
    if (rc == 0) printf("ALL BRIDGE TESTS PASSED\n");
    return rc;
}
