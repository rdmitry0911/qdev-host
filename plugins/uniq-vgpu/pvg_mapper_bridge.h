/* pvg_mapper_bridge.h — the uniq-vgpu <-> apple-videotoolbox IOSurface-mapper bridge.
 *
 * Increment 2, item 3 (the lead's decided architecture). reims co-locates the GPU device, the
 * IOSurface host device (mapper) and the video device in ONE process and resolves a mapping id by
 * an in-process call into the GPU-populated registry. Our stack runs uniq-vgpu (GPU + the mapper
 * ring, see QMetal qmu_iosurface_mapper) and apple-videotoolbox (video) as TWO independent
 * vfio-user host processes with no shared address space. This bridge is the cross-process registry
 * that replaces reims's in-process call: a small shared-memory table of mapping_id -> {guest
 * physical pages + authoritative NV12 plane layout}. uniq-vgpu's mapper ring WRITES it as the guest
 * registers each decode-output IOSurface; apple-videotoolbox READS it to resolve a Dbuf reply's
 * mapping id, maps those guest pages through its OWN view of the shared guest-RAM memfd (vt_map /
 * the qdp DMA-region table), and lands the decoded NV12 there.
 *
 * Header-only + lock-free (a per-slot seqlock) so both plugins share it with no extra TU and no
 * cross-process mutex. Backed by a POSIX shm object both processes open by a VM-scoped name
 * (pvg_mapper_bridge_object_name).
 *
 * The object lies in a tmpfs whose space can run out. There, touching a page that was never given out ends the process
 * (SIGBUS), and that holds for reading through a mapping, too. So nobody touches such a page: the head is given out
 * before the region counts as valid, and a slot before its room[] entry says so.
 */
#ifndef PVG_MAPPER_BRIDGE_H
#define PVG_MAPPER_BRIDGE_H

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __cplusplus
#include <atomic>
#define PVG_ATOMIC_U64 std::atomic<uint64_t>
#define PVG_ATOMIC_LOAD(p)      (p)->load(std::memory_order_acquire)
#define PVG_ATOMIC_STORE(p, v)  (p)->store((v), std::memory_order_release)
#define PVG_THREAD_FENCE()      std::atomic_thread_fence(std::memory_order_seq_cst)
#else
#include <stdatomic.h>
#define PVG_ATOMIC_U64 _Atomic uint64_t
#define PVG_ATOMIC_LOAD(p)      atomic_load_explicit((p), memory_order_acquire)
#define PVG_ATOMIC_STORE(p, v)  atomic_store_explicit((p), (v), memory_order_release)
#define PVG_THREAD_FENCE()      atomic_thread_fence(memory_order_seq_cst)
#endif

#define PVG_BRIDGE_MAGIC     0x50564742524447ULL /* "PVGBRDG" */
/* v2 (GVA cycle 3): 8192 pages a slot. A 3840x2160 'x420' 10-bit surface (two bytes a sample, the
 * HEVC Main 10 aerial wallpaper's pool) needs 6075 4 KiB pages; v1's 4096 (a 4K NV12 surface, ~3038)
 * made the writer refuse its publish. The slot layout changes, so the version does: a reader and a
 * writer of different versions see each other's region as invalid (no bridge), never as slots.
 * v3 (MAPPER-BRIDGE-FULL-IS-SILENT): one slot for every mapping number of the guest (QMetal MAPPING_ID_COUNT), found by
 * the number.  v2 had 64 slots for any number; the 65th surface found no place and its pictures were lost.  The region
 * is about 540 MiB of address space, but memory only where a slot was used: about 50 KiB for a 4K surface.
 * From v3 on, the version is also part of the object's name: a v2 writer cuts the object of the agreed name to its own
 * size, under the feet of a v3 reader or writer that has it mapped. */
#define PVG_BRIDGE_VERSION   3u
#define PVG_BRIDGE_SLOTS     8192u  /* slots[mapping_id]; slot 0 stays empty */
#define PVG_BRIDGE_MAX_PAGES 8192u  /* up to 32 MiB: a 4K x420 surface (6075 4 KiB pages) */
#define PVG_BRIDGE_MAX_PLANES 4u

/* One plane's authoritative layout, straight from the guest IOSurface descriptor the mapper ring
 * walked (so the video side stops guessing the stride — the L-GVA-STRIDE fix). */
typedef struct pvg_bridge_plane {
    uint64_t offset;         /* byte offset of the plane within the surface allocation */
    uint64_t size;
    uint64_t bytes_per_row;  /* the authoritative rowBytes */
    uint64_t width;
    uint64_t height;
} pvg_bridge_plane;

typedef struct pvg_bridge_slot {
    PVG_ATOMIC_U64 generation; /* seqlock: odd = write in progress, even = stable */
    uint32_t mapping_id;       /* 0 = empty */
    uint32_t state;            /* 0 = empty, 1 = mapped */
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t plane_count;
    uint64_t alloc_size;
    uint64_t base_offset;      /* the surface's offset within its allocation */
    pvg_bridge_plane planes[PVG_BRIDGE_MAX_PLANES];
    uint32_t page_count;
    uint32_t contiguous;       /* 1 = gpa pages are contiguous (gpa_base + i*page) */
    uint64_t gpa_base;         /* pages[0] (valid for the contiguous fast path) */
    uint64_t gpa_pages[PVG_BRIDGE_MAX_PAGES];
} pvg_bridge_slot;

typedef struct pvg_mapper_bridge {
    uint64_t magic;
    uint32_t version;
    uint32_t slot_count;
    uint64_t page_size;
    PVG_ATOMIC_U64 room[PVG_BRIDGE_SLOTS]; /* 0 = this slot has no memory yet, do not touch it; n+1 = for n pages */
    pvg_bridge_slot slots[PVG_BRIDGE_SLOTS];
} pvg_mapper_bridge;
#define PVG_BRIDGE_HEAD_BYTES offsetof(pvg_mapper_bridge, slots)

/* The resolved view a reader gets back. */
typedef struct pvg_bridge_resolved {
    uint32_t mapping_id;
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t plane_count;
    uint64_t alloc_size;
    uint64_t base_offset;
    pvg_bridge_plane planes[PVG_BRIDGE_MAX_PLANES];
    uint32_t page_count;
    uint32_t contiguous;
    uint64_t gpa_base;
    uint64_t gpa_pages[PVG_BRIDGE_MAX_PAGES];
} pvg_bridge_resolved;

/* What the writer (uniq-vgpu, from the mapper ring's Surface) hands publish. */
typedef struct pvg_bridge_publish_info {
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t plane_count;
    uint64_t alloc_size;
    uint64_t base_offset;
    pvg_bridge_plane planes[PVG_BRIDGE_MAX_PLANES];
    uint32_t page_count;
    const uint64_t *gpa_pages; /* page_count entries */
    uint64_t page_size;
} pvg_bridge_publish_info;

static inline size_t pvg_mapper_bridge_bytes(void) { return sizeof(pvg_mapper_bridge); }

/* The shm object's name for the name that the launcher gave both processes: "/x" -> "/x.v3".  -1: it does not fit. */
static inline int pvg_mapper_bridge_object_name(char *out, size_t size, const char *agreed) {
    const int n = snprintf(out, size, "%s.v%u", agreed, PVG_BRIDGE_VERSION);
    return n > 0 && (size_t)n < size ? 0 : -1;
}

/* Writer: one-time init of a region that reads as zero (a new shm object, or one whose pages were given back) and whose
 * head has memory.  Only the head is written, so that the empty slots take none.  The magic last: it makes it valid. */
static inline void pvg_mapper_bridge_init(pvg_mapper_bridge *b, uint64_t page_size) {
    b->version = PVG_BRIDGE_VERSION;
    b->slot_count = PVG_BRIDGE_SLOTS;
    b->page_size = page_size;
    PVG_THREAD_FENCE();
    b->magic = PVG_BRIDGE_MAGIC;
}

static inline int pvg_mapper_bridge_valid(const pvg_mapper_bridge *b) {
    return b && b->magic == PVG_BRIDGE_MAGIC && b->version == PVG_BRIDGE_VERSION &&
           b->slot_count == PVG_BRIDGE_SLOTS;
}

/* Memory for [offset, offset + length) of the object; 1 = it is there and stays, 0 = none, errno says why. */
static inline int pvg_bridge_give(int fd, size_t offset, size_t length) {
    int e;
    do e = posix_fallocate(fd, (off_t)offset, (off_t)length); while (e == EINTR);
    if (e) errno = e;
    return e == 0;
}

/* Is the object behind fd a valid region?  Asked with a read, which also answers where no page was given out. */
static inline int pvg_mapper_bridge_fd_valid(int fd) {
    struct { uint64_t magic; uint32_t version, slot_count; } h;
    struct stat st;
    return fstat(fd, &st) == 0 && (size_t)st.st_size >= pvg_mapper_bridge_bytes() &&
           pread(fd, &h, sizeof h, 0) == (ssize_t)sizeof h && h.magic == PVG_BRIDGE_MAGIC &&
           h.version == PVG_BRIDGE_VERSION && h.slot_count == PVG_BRIDGE_SLOTS;
}

/* Reader: the region under the agreed name, or NULL as long as no writer has made it. */
static inline const pvg_mapper_bridge *pvg_mapper_bridge_open_reader(const char *agreed) {
    char name[256];
    if (pvg_mapper_bridge_object_name(name, sizeof name, agreed) != 0) return NULL;
    const int fd = shm_open(name, O_RDONLY, 0);
    if (fd < 0) return NULL;
    void *p = pvg_mapper_bridge_fd_valid(fd)
                  ? mmap(NULL, pvg_mapper_bridge_bytes(), PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    close(fd);
    return p == MAP_FAILED ? NULL : (const pvg_mapper_bridge *)p;
}

/* The slot holding mapping_id, or -1. */
static inline int pvg_bridge_find(const pvg_mapper_bridge *b, uint32_t mapping_id) {
    if (mapping_id == 0 || mapping_id >= PVG_BRIDGE_SLOTS || PVG_ATOMIC_LOAD(&b->room[mapping_id]) == 0) return -1;
    const pvg_bridge_slot *s = &b->slots[mapping_id];
    return s->state == 1 && s->mapping_id == mapping_id ? (int)mapping_id : -1;
}

/* Writer: retract a mapping_id (on unmap / teardown). */
static inline void pvg_mapper_bridge_retract(pvg_mapper_bridge *b, uint32_t mapping_id) {
    if (!pvg_mapper_bridge_valid(b)) return;
    int idx = pvg_bridge_find(b, mapping_id);
    if (idx < 0) return;
    pvg_bridge_slot *s = &b->slots[idx];
    uint64_t g = PVG_ATOMIC_LOAD(&s->generation);
    PVG_ATOMIC_STORE(&s->generation, g | 1ull);
    PVG_THREAD_FENCE();
    s->state = 0;
    s->mapping_id = 0;
    PVG_THREAD_FENCE();
    PVG_ATOMIC_STORE(&s->generation, (g | 1ull) + 1ull);
}

/* VT-ARM64-BRIDGE-SCOPE-01: the bridge holds decode-output surfaces only, the biplanar 4:2:0
 * formats the video device lands into ('420v'/'420f' 8-bit, 'x420'/'xf20' 10-bit:
 * apple-videotoolbox vt_land_bpp; Apple's host asks for its pool in these, Dpba). The mapper
 * publishes every surface the guest maps; on an arm64 guest that is every IOSurface (the stock
 * driver maps all of them), which filled v2's 64 slots and left the video pool's surfaces out. */
static inline int pvg_mapper_bridge_decode_output_format(uint32_t pixel_format) {
    return pixel_format == 0x34323076u /* '420v' */ || pixel_format == 0x34323066u /* '420f' */ ||
           pixel_format == 0x78343230u /* 'x420' */ || pixel_format == 0x78663230u /* 'xf20' */;
}

/* Writer: makes sure that publish will find a place for this surface, and memory for it in the object behind fd (which b
 * maps).  1 = yes, also for a surface that is not stored because the video device never writes into it, even if there is
 * no table (b NULL); 0 = no, errno says why.  Asked before the guest is told that its MAP worked.  What was given out
 * stays with the slot: the next surface of that number finds it. */
static inline int pvg_mapper_bridge_reserve(pvg_mapper_bridge *b, int fd, uint32_t mapping_id,
                                            uint32_t pixel_format, uint32_t page_count) {
    errno = EINVAL;
    if (mapping_id == 0 || mapping_id >= PVG_BRIDGE_SLOTS) return 0;
    if (!pvg_mapper_bridge_decode_output_format(pixel_format)) return 1;
    errno = EFAULT;             /* a surface without guest pages (a host-only one): nobody can write a picture into it */
    if (page_count == 0) return 0;
    errno = EFBIG;
    if (page_count > PVG_BRIDGE_MAX_PAGES) return 0;
    errno = ENODEV;
    if (!pvg_mapper_bridge_valid(b)) return 0;
    if (PVG_ATOMIC_LOAD(&b->room[mapping_id]) > page_count) return 1;
    if (!pvg_bridge_give(fd, offsetof(pvg_mapper_bridge, slots) + mapping_id * sizeof(pvg_bridge_slot),
                         offsetof(pvg_bridge_slot, gpa_pages) + page_count * sizeof(uint64_t))) return 0;
    PVG_ATOMIC_STORE(&b->room[mapping_id], page_count + 1ull);
    return 1;
}

/* Writer: publish mapping_id -> info. Returns 0 (stored), 1 (not a decode-output surface: not
 * stored), or -1 (no table, no such number, no pages or no list of them, or nothing reserved for
 * that many pages). In the last two cases a surface that the id held before is dropped: the id names another surface now.
 * Idempotent on the mapping_id (re-publish updates in place). */
static inline int pvg_mapper_bridge_publish(pvg_mapper_bridge *b, uint32_t mapping_id,
                                            const pvg_bridge_publish_info *info) {
    if (!pvg_mapper_bridge_valid(b) || mapping_id == 0 || mapping_id >= PVG_BRIDGE_SLOTS) return -1;
    if (!pvg_mapper_bridge_decode_output_format(info->pixel_format)) {
        pvg_mapper_bridge_retract(b, mapping_id);
        return 1;
    }
    if (info->page_count == 0 || !info->gpa_pages || PVG_ATOMIC_LOAD(&b->room[mapping_id]) <= info->page_count) {
        pvg_mapper_bridge_retract(b, mapping_id);
        return -1;
    }
    pvg_bridge_slot *s = &b->slots[mapping_id];

    /* VT-ARM64-BRIDGE-PAGESIZE-01: the region's page_size is the size of the pages in gpa_pages,
     * which readers use for every slot (apple-videotoolbox's coverage check and landing). The
     * writer creates the region before it knows the guest; a publish that states its page size
     * (QMetal MAPPER-01: the guest page size, 16 KiB for an arm64 guest) sets it, ahead of the
     * slot's generation release below. One guest, one page size: a region's slots never mix. */
    if (info->page_size && info->page_size != b->page_size) {
        b->page_size = info->page_size;
        PVG_THREAD_FENCE();
    }

    uint64_t g = PVG_ATOMIC_LOAD(&s->generation);
    PVG_ATOMIC_STORE(&s->generation, g | 1ull); /* odd: write in progress */
    PVG_THREAD_FENCE();

    s->mapping_id = mapping_id;
    s->pixel_format = info->pixel_format;
    s->width = info->width;
    s->height = info->height;
    s->plane_count = info->plane_count > PVG_BRIDGE_MAX_PLANES ? PVG_BRIDGE_MAX_PLANES
                                                              : info->plane_count;
    s->alloc_size = info->alloc_size;
    s->base_offset = info->base_offset;
    memset(s->planes, 0, sizeof s->planes);
    for (uint32_t i = 0; i < s->plane_count; i++) s->planes[i] = info->planes[i];
    s->page_count = info->page_count;
    uint64_t ps = info->page_size ? info->page_size : b->page_size;
    int contiguous = info->page_count > 0;
    for (uint32_t i = 0; i < info->page_count; i++) {
        s->gpa_pages[i] = info->gpa_pages[i];
        if (i > 0 && info->gpa_pages[i] != info->gpa_pages[0] + (uint64_t)i * ps) contiguous = 0;
    }
    s->contiguous = (uint32_t)contiguous;
    s->gpa_base = info->page_count > 0 ? info->gpa_pages[0] : 0;
    s->state = 1;

    PVG_THREAD_FENCE();
    PVG_ATOMIC_STORE(&s->generation, (g | 1ull) + 1ull); /* even again: stable */
    return 0;
}

/* Reader: resolve mapping_id into *out. Returns 0 on a stable hit, -1 on miss. Retries the seqlock
 * a bounded number of times if the writer is mid-publish. */
static inline int pvg_mapper_bridge_lookup(const pvg_mapper_bridge *b, uint32_t mapping_id,
                                           pvg_bridge_resolved *out) {
    if (!pvg_mapper_bridge_valid(b) || mapping_id == 0) return -1;
    for (int tries = 0; tries < 64; tries++) {
        int idx = pvg_bridge_find(b, mapping_id);
        if (idx < 0) return -1;
        const pvg_bridge_slot *s = &b->slots[idx];
        uint64_t g1 = PVG_ATOMIC_LOAD(&s->generation);
        if (g1 & 1ull) continue; /* writer busy */
        PVG_THREAD_FENCE();
        out->mapping_id = s->mapping_id;
        out->pixel_format = s->pixel_format;
        out->width = s->width;
        out->height = s->height;
        out->plane_count = s->plane_count;
        out->alloc_size = s->alloc_size;
        out->base_offset = s->base_offset;
        memcpy(out->planes, s->planes, sizeof out->planes);
        out->page_count = s->page_count;
        out->contiguous = s->contiguous;
        out->gpa_base = s->gpa_base;
        uint32_t n = s->page_count <= PVG_BRIDGE_MAX_PAGES ? s->page_count : PVG_BRIDGE_MAX_PAGES;
        memcpy(out->gpa_pages, s->gpa_pages, (size_t)n * sizeof(uint64_t));
        PVG_THREAD_FENCE();
        uint64_t g2 = PVG_ATOMIC_LOAD(&s->generation);
        if (g1 == g2 && s->state == 1 && s->mapping_id == mapping_id) return 0;
    }
    return -1;
}

#endif /* PVG_MAPPER_BRIDGE_H */
