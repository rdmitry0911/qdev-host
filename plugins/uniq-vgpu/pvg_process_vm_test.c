/*
 * pvg_process_vm_test.c - off-VM native unit test of the uniq-vgpu process-VM provider
 * (eeee_task_* callbacks) and of the ordinary physical capture V2, run against the
 * production pvg-process-vm.c / pvg-memory.c / pvg-dmabuf.c. No VM, no GPU, no libmlapi.
 *
 * Contract PVM-RANGE-NOHANDLE-01 (D-QDEV-MEMFD-FD-GROWTH, 2026-11-21):
 *   Reference: ParavirtualizedGraphicsGPUTask (x86_64, pvg-reference-truth 20260622)
 *   PGMemoryMap -mapMemoryAtVirtualAddress:ranges:rangeCount:readOnly: (0x1000084e1) and
 *   -newRangeMapping:rangeCount:totalLength:readOnly: (0x1000081ca) map every physical
 *   range with FUN_100008482 = mach_vm_remap(task_self, FIXED|OVERWRITE 0x4000, copy=0,
 *   inherit=1) from the guest-RAM region and keep only the VA/length/writable record
 *   (PGMapMapping). A mapped range owns its VM entry (which references the memory object)
 *   and no per-range handle. Plugin side: one descriptor per DMA region (README "maps each
 *   DMA region itself from a dup of its fd"); the region reference held by each range
 *   pins that region and its descriptor until the range is gone.
 *   Expected (oracle independent of the implementation): after mapping K single-page ranges
 *   (task remap aliases or capture pieces) of one region, the process holds exactly one
 *   descriptor of that region's file, for every K; a complete capture adds exactly its one
 *   udmabuf export; data written through a range is the region's data; the ranges stay
 *   valid after the client unregisters the region (pin), and the region descriptor is
 *   closed exactly when the last range is released.
 *   Preconditions: memfd with F_SEAL_SHRINK|F_SEAL_GROW (QEMU memory-backend-memfd seal=on),
 *   no F_SEAL_WRITE; page-aligned ranges; /dev/udmabuf openable (else the capture-export
 *   cases are reported SKIP, never PASS).
 *
 * Contract PVM-TASK-VA-LAZY-01 (owner SMOKE-8, 2026-11-29: arm64 user DEFINE_TASK 16 GiB):
 *   Reference: ParavirtualizedGraphicsGPUTask (x86_64, pvg-reference-truth 20260622)
 *   -[PGMappingTask initWithSize:memoryMap:] (0x10000b7b3) takes the task VA with
 *   mach_vm_allocate(task_self, &address, size, VM_FLAGS_ANYWHERE) and
 *   -unmapMemoryAtVirtualOffset:length: (0x10000b8e8) re-zeroes a range with
 *   mach_vm_allocate(..., VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE 0x4000).  A Mach allocation is
 *   lazily zero-filled: the size of the address range is not a commitment of memory.
 *   QMetal's LegacyTaskProvider::create takes each task's full length this way (the arm64e
 *   guest's user tasks are 0x400000000 bytes, as on x86).
 *   Expected: a task allocation larger than the host's RAM + swap (2 x (RAM + swap) + 16 GiB;
 *   RAM = the larger of /proc/meminfo and the NUMA nodes' MemTotal) succeeds (overcommit
 *   heuristic, mode 0), the mapping carries no commit charge (/proc/self/smaps VmFlags "nr",
 *   any mode but 2, where Linux ignores MAP_NORESERVE: reported SKIP), its pages read zero and
 *   take writes, a fixed overwrite inside it is zero and uncharged as well, and it deallocates.
 *
 * Contract PVM-CAPTURE-SIZE-01 (D-L33-HOST-UDMABUF-SIZE; GravityMark on warm-4080, apple-virgl
 * evidence/runs/l23-gm-rerun3-20261205: 7x "udmabuf export failed stage=8 errno=22 ... resource=569
 * length=0x10009000", each a TERMINAL-FAULT "Shared buffer ref(569) ... the host cannot wrap the task pages").
 *   Reference: dyld ParavirtualizedGraphics (pvg-reference-truth 20260622-x86_64,
 *   pvg_dyld_pgfifo_full_20260921) -[PGSharedBufferResource ensurePhysical] (0x7ffb17298fd3) asks
 *   -[PGLocalTask newMemoryMapBufferForVirtualPage:length:] (0x7ffb1727d20c) for ONE buffer over the
 *   whole _bufferLength: the task maps the virtual range, then -[MTLDevice
 *   newBufferWithBytesNoCopy:length:options:deallocator:] wraps it.  There is no host-side length cap,
 *   chunking or retry; nil (NSGenericException, completion 2) only when Metal refuses the wrap, whose
 *   bound is the device maxBufferLength.  The guest's own bound is maxBufferLength = 1 GiB
 *   (IOGraphicsAccelerator2::getMaxResourceSize, apple-virgl analysis/20261126-FIX-CANDIDATE-OBJCAP.md).
 *   Expected (oracle independent of the implementation): a capture of any Shared buffer up to 1 GiB,
 *   in one or several guest-RAM pieces, describes as ONE export whose dma-buf is exactly the
 *   allocation length, and the span's bytes at every piece boundary are the guest pages.
 *   Cases: 64 MiB (1 piece), 0x10009000 = GravityMark ref 569 (3 discontiguous pieces), 1 GiB (1 piece).
 *   Host precondition, reported, never assumed: the capture export is one UDMABUF_CREATE_LIST, so the
 *   kernel's udmabuf size_limit_mb (default 64) and list_limit bound it; both are printed.  On a host
 *   with the default size_limit_mb 64 the 0x10009000 and 1 GiB cases fail (stage CREATE_LIST, EINVAL).
 *   Run only with the argument "capture-size" (make uniq-vgpu-capture-size-test): it is the host
 *   qualification for guest Shared buffers, it needs ~1.3 GiB of shmem while the 1 GiB export pins it,
 *   and it must not change the default run's result on a builder.
 *
 * Contract PVM-CAPTURE-HOSTPTR-01 (D-L125-SHARED-CAPTURE-LIST-ORDER9; apple-virgl
 * evidence/runs/l125-smoke26-20261208 on warm-tradebot, RTX 3080 / CT100: 7x "udmabuf export failed stage=8
 * errno=12 ... resource=569 length=0x10009000", each a TERMINAL-FAULT of Shared buffer ref(569); FIX_CANDIDATE
 * apple-virgl analysis/20261208-L125-FIX-CANDIDATE-SHARED-CAPTURE-NO-EXPORT-ON-HOSTPTR.md).
 *   Reference: as PVM-CAPTURE-SIZE-01, ONE no-copy wrap of one virtual mapping of the task pages, with no failure
 *   mode that depends on how scattered the guest pages are or on the host's free contiguous memory.  On NVIDIA the
 *   consumer (QMetal 4d8916633, Buffer::importOrdinaryDmaBufAllocationOwned host-pointer branch) imports the
 *   capture's contiguous mapping by host pointer and never the dma-buf.
 *   Expected: a request version 4 with QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER is described from the mapping
 *   alone: describe true, dma_buf_fd == -1, the view is the whole allocation, the bytes at every piece boundary are
 *   the guest pages, NO UDMABUF_CREATE_LIST is issued and no ERROR line is logged, whatever the piece count; the
 *   release returns every region reference and descriptor.  Without the flag (the DMA-BUF consumer: AMD/RADV,
 *   lavapipe) the behaviour is byte-identical to version 3: exactly one CREATE_LIST whose items are the request's
 *   pieces in order (same file, offsets, sizes), describe only with fd >= 0; a failed export keeps its ERROR level
 *   and names pieces= and list_bytes= (8 + 24 x items, the kernel's one-shot item-list copy).  An unknown flag bit
 *   or a nonzero reserved is refused with no effect; a version-3 request is refused (lockstep, fail closed).
 *
 * Boundary doubles: pvg_log/pvg_log_direct (the plugin's log sink in uniq-vgpu.c) print to
 * stderr (and keep the last ERROR line).  ioctl is wrapped in this test binary only (-Wl,--wrap=ioctl; never in a
 * production object): every call goes to the real ioctl, except a UDMABUF_CREATE_LIST whose item list is above
 * 1 MiB (8 + 24 x count > 2^20, a kmalloc above order 8 on 4 KiB pages), which returns -1 / ENOMEM.  It models the
 * kernel's __GFP_NOWARN contiguous list copy failing on a host with no free order-9 block (CT100's PVE host after
 * SMOKE-26: Normal zone order 8 = 2, order 9 = 0, order 10 = 0); it is not real-kernel evidence.  It also records
 * each CREATE_LIST's item list.  Everything else is production code.
 *
 * Build + run: make QMETAL_INCLUDE=<qmetal>/include uniq-vgpu-pvm-test
 *              make QMETAL_INCLUDE=<qmetal>/include uniq-vgpu-capture-size-test
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "pvg-process-vm.h"
#include <dirent.h>
#include <fcntl.h>
#include <stdarg.h>
#include <errno.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>

#define RAM_NAME "pvm-test-ram"
#define RAM_PAGES 1024u
#define RAM_IOVA 0x100000ull

static int failures, passes, skips;

#define CHECK(c) do { if (c) { passes++; } else { failures++; \
    fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* boundary double: the plugin's log sink (keeps the last ERROR line and counts them) */
static char last_error_line[512];
static unsigned error_lines;

void pvg_log(PvgState *s, const char *fmt, ...)
{
    char line[512];
    va_list ap;

    (void)s;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    fputs(line, stderr);
    if (strstr(line, "[ERROR]")) {
        error_lines++;
        g_strlcpy(last_error_line, line, sizeof(last_error_line));
    }
}

/* boundary double: ioctl in this test binary only (-Wl,--wrap=ioctl).  A UDMABUF_CREATE_LIST whose item list is
 * above 1 MiB fails with ENOMEM while the double is armed (the kernel's order-9+ NOWARN list copy on a host with no
 * such free block); every CREATE_LIST is counted and its items recorded; everything else is the real ioctl. */
int __real_ioctl(int fd, unsigned long request, ...);
int __wrap_ioctl(int fd, unsigned long request, ...);

static bool order9_double_armed;
static unsigned create_list_calls, create_list_refused;
static struct udmabuf_create_item *last_list_items;
static uint32_t last_list_count;

int __wrap_ioctl(int fd, unsigned long request, ...)
{
    va_list ap;
    void *arg;

    va_start(ap, request);
    arg = va_arg(ap, void *);
    va_end(ap);
    if (request == UDMABUF_CREATE_LIST && arg) {
        const struct udmabuf_create_list *list = arg;
        const uint64_t list_bytes = sizeof(*list) + (uint64_t)list->count * sizeof(list->list[0]);

        create_list_calls++;
        g_free(last_list_items);
        last_list_count = list->count;
        last_list_items = g_memdup2(list->list, (gsize)list->count * sizeof(list->list[0]));
        if (order9_double_armed && list_bytes > (1u << 20)) {
            create_list_refused++;
            errno = ENOMEM;
            return -1;
        }
    }
    return __real_ioctl(fd, request, arg);
}

void pvg_log_direct(PvgState *s, const char *text)
{
    (void)s;
    fputs(text, stderr);
}

/* descriptors of this process whose target contains `needle` (NULL: all) */
static int count_fds(const char *needle)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *e;
    int n = 0, self = d ? dirfd(d) : -1;

    if (!d) {
        abort();
    }
    while ((e = readdir(d))) {
        char path[300], target[256];
        ssize_t len;

        if (e->d_name[0] == '.' || atoi(e->d_name) == self) {
            continue;
        }
        if (!needle) {
            n++;
            continue;
        }
        snprintf(path, sizeof(path), "/proc/self/fd/%s", e->d_name);
        len = readlink(path, target, sizeof(target) - 1);
        if (len > 0) {
            target[len] = 0;
            n += strstr(target, needle) != NULL;
        }
    }
    closedir(d);
    return n;
}

static bool udmabuf_available(void)
{
    int fd = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);

    if (fd < 0) {
        return false;
    }
    close(fd);
    return true;
}

static const qdp_dma_region *ram_region_desc(int fd)
{
    static qdp_dma_region desc;

    desc = (qdp_dma_region) {
        .iova = RAM_IOVA, .len = (uint64_t)RAM_PAGES * pvg_page_size(), .vaddr = NULL,
        .fd = fd, .fd_offset = 0, .prot = PROT_READ | PROT_WRITE,
    };
    return &desc;
}

/* The client side: a sealed guest-RAM memfd registered as a DMA region, then the
 * client's own descriptor closed (the plugin keeps its region dup). */
static void register_ram(PvgState *s)
{
    int fd = memfd_create(RAM_NAME, MFD_CLOEXEC | MFD_ALLOW_SEALING);

    if (fd < 0 || ftruncate(fd, (off_t)RAM_PAGES * (off_t)pvg_page_size()) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        perror("memfd fixture");
        abort();
    }
    pvg_memory_dma_register(s, ram_region_desc(fd));
    close(fd);
}

static PvgRegion *ram_region(PvgState *s)
{
    PvgRegion *r;

    pvg_memory_read_enter(s);
    r = pvg_memory_lookup_locked(s, RAM_IOVA);
    pvg_memory_read_leave(s);
    return r;
}

static unsigned region_refs(PvgState *s, PvgRegion *r)
{
    unsigned refs;

    pthread_mutex_lock(&s->mem.live_lock);
    refs = r->refs;
    pthread_mutex_unlock(&s->mem.live_lock);
    return refs;
}

static unsigned live_regions(PvgState *s)
{
    unsigned n;

    pthread_mutex_lock(&s->mem.live_lock);
    n = s->mem.live->len;
    pthread_mutex_unlock(&s->mem.live_lock);
    return n;
}

/* ---------------------------------------------------------------- remap aliases */
static void test_remap_aliases(unsigned k)
{
    PvgState *s = g_new0(PvgState, 1);
    AgfxEeeeNativeContext *context;
    qmu_extended_callbacks cb = { 0 };
    const uint64_t page = pvg_page_size();
    uint64_t task = 0;
    void *region = NULL;
    uint64_t region_offset = 0, covered = 0;
    PvgRegion *r;
    uint8_t *ram;
    const int fds0 = count_fds(NULL);

    fprintf(stderr, "== remap aliases k=%u\n", k);
    pvg_memory_init(&s->mem);
    register_ram(s);
    r = ram_region(s);
    CHECK(r && r->map && r->fd >= 0);
    CHECK(count_fds(RAM_NAME) == 1);
    ram = r->map;
    context = agfx_eeee_native_context_create(s);
    CHECK(context && agfx_eeee_native_context_acquire(context, &cb));
    CHECK(cb.eeee_task_allocate(cb.user_ctx, &task, 2ull * k * page,
                                QMU_EEEE_TASK_ALLOCATE_ANYWHERE) == 1);

    /* LegacyTaskProvider::map: under rcu + task lock, region_ref once, then one remap
     * per physical range; every other guest page, so no two ranges are contiguous. */
    cb.eeee_task_rcu_enter(cb.user_ctx);
    cb.eeee_task_lock(cb.user_ctx);
    CHECK(cb.eeee_task_translate(cb.user_ctx, RAM_IOVA, page, 1, &region,
                                 &region_offset, &covered) == 1);
    CHECK(region == r && region_offset == 0 && covered == page);
    cb.eeee_task_region_ref(cb.user_ctx, region);
    for (unsigned i = 0; i < k; i++) {
        uint64_t target = task + (uint64_t)i * page;
        int cur = 0, max = 0;
        uint64_t source = (uint64_t)(uintptr_t)(ram + (uint64_t)(2 * i) * page);

        CHECK(cb.eeee_task_remap_shared_fixed_overwrite(cb.user_ctx, &target, page,
                                                        page - 1, source, &cur, &max) == 1);
    }
    cb.eeee_task_unlock(cb.user_ctx);
    cb.eeee_task_rcu_leave(cb.user_ctx);

    /* PVM-RANGE-NOHANDLE-01: the region's one descriptor, independent of k */
    fprintf(stderr, "   region-file descriptors after %u remaps: %d (expected 1)\n", k,
            count_fds(RAM_NAME));
    CHECK(count_fds(RAM_NAME) == 1);
    CHECK(count_fds(NULL) == fds0 + 1);
    /* each alias holds its own region pin: table + task region_ref + k aliases */
    CHECK(region_refs(s, r) == 2 + k);

    /* data identity both ways */
    for (unsigned i = 0; i < k; i++) {
        uint8_t *alias = (uint8_t *)(uintptr_t)(task + (uint64_t)i * page);

        ram[(uint64_t)(2 * i) * page + 7] = (uint8_t)(0x40 + i);
        CHECK(alias[7] == (uint8_t)(0x40 + i));
        alias[9] = (uint8_t)(0x80 + i);
        CHECK(ram[(uint64_t)(2 * i) * page + 9] == (uint8_t)(0x80 + i));
    }

    /* LegacyTaskProvider::unmap of the first range: fixed overwrite retires its alias */
    {
        uint64_t first = task;

        CHECK(cb.eeee_task_allocate(cb.user_ctx, &first, page,
                                    QMU_EEEE_TASK_ALLOCATE_FIXED_OVERWRITE) == 1);
        CHECK(((uint8_t *)(uintptr_t)task)[7] == 0);
        CHECK(region_refs(s, r) == 2 + k - 1);
        CHECK(count_fds(RAM_NAME) == 1);
    }

    /* the client unregisters the region while aliases are live: they stay valid (pin) */
    pvg_memory_dma_unregister(s, ram_region_desc(-1));
    CHECK(ram_region(s) == NULL);
    CHECK(live_regions(s) == 1);
    if (k > 1) {
        uint8_t *alias = (uint8_t *)(uintptr_t)(task + page);

        CHECK(alias[7] == (uint8_t)(0x41));
    }
    CHECK(count_fds(RAM_NAME) == 1);

    /* LegacyTaskDeleter: region_unref, then deallocate: the last pin closes the file */
    cb.eeee_task_region_unref(cb.user_ctx, region);
    CHECK(count_fds(RAM_NAME) == (k > 1 ? 1 : 0));
    CHECK(cb.eeee_task_deallocate(cb.user_ctx, task, 2ull * k * page) == 0);
    CHECK(live_regions(s) == 0);
    CHECK(count_fds(RAM_NAME) == 0);
    CHECK(count_fds(NULL) == fds0);

    agfx_eeee_native_context_release(context);
    CHECK(agfx_eeee_native_context_retire(context));
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

/* ---------------------------------------------------------------- capture pieces */
static void *capture_tail(struct qmu_ordinary_physical_handoff_v2 *h, PvgState *s,
                          unsigned k, unsigned first_page, uint64_t tail)
{
    const uint64_t page = pvg_page_size();
    struct qmu_ordinary_physical_piece_v2 *pieces = g_new0(struct qmu_ordinary_physical_piece_v2, k);
    struct qmu_ordinary_physical_request_v2 request = {
        .version = QMU_PRIVATE_ORDINARY_PHYSICAL_REQUEST_VERSION,
        .struct_size = sizeof(request),
        .task_id = 7, .resource_id = 9,
        .allocation_length = (uint64_t)k * page,
        .visible_offset = 0,
        .literal_length = (uint64_t)k * page,
        .allocation_alignment = page,
        .piece_count = k,
        .pieces = pieces,
        .tail_padding_length = tail,
    };
    PvgRegion *r = ram_region(s);
    void *span = NULL;

    for (unsigned i = 0; i < k; i++) {
        uint64_t offset = (uint64_t)(first_page + 2 * i) * page;

        pieces[i] = (struct qmu_ordinary_physical_piece_v2) {
            .gpa = RAM_IOVA + offset, .logical_offset = (uint64_t)i * page,
            .length = page, .mapped_pointer = r->map + offset,
        };
    }
    h->capture(h->acquired_context, &request, &span);
    g_free(pieces);
    return span;
}

static void *capture(struct qmu_ordinary_physical_handoff_v2 *h, PvgState *s,
                     unsigned k, unsigned first_page)
{
    return capture_tail(h, s, k, first_page, 0);
}

/* D-ARM64-ALIAS-ROWPAD-TAIL: a version-3 request with tail padding exports the guest pieces then one host-owned
 * sealed memfd tail in the same CREATE_LIST and mapping; the visible span is unchanged, the tail reads zero, the tail
 * file is closed with the span, and the guest pieces are still the guest pages. */
static void test_capture_tail(unsigned k, unsigned tail_pages)
{
    PvgState *s = g_new0(PvgState, 1);
    AgfxOrdinaryPhysicalContext *context;
    struct qmu_ordinary_physical_handoff_v2 h = { 0 };
    struct qmu_ordinary_physical_view_v2 view = { 0 };
    const uint64_t page = pvg_page_size();
    const uint64_t tail = (uint64_t)tail_pages * page;
    const bool udmabuf = udmabuf_available();
    const int fds0 = count_fds(NULL);
    PvgRegion *r;
    void *span;

    fprintf(stderr, "== capture tail k=%u tail=%u pages (udmabuf %s)\n", k, tail_pages,
            udmabuf ? "available" : "UNAVAILABLE");
    pvg_memory_init(&s->mem);
    register_ram(s);
    r = ram_region(s);
    CHECK(r && r->map);
    context = agfx_ordinary_physical_context_create(s);
    CHECK(context && agfx_ordinary_physical_context_acquire(context, &h));
    span = capture_tail(&h, s, k, 0, tail);
    CHECK(span != NULL);
    if (!udmabuf) {
        skips++;
        fprintf(stderr, "SKIP capture tail cases: /dev/udmabuf not openable\n");
        CHECK(!h.describe(span, &view));
    } else {
        CHECK(h.describe(span, &view));
        CHECK(view.allocation_length == (uint64_t)k * page + tail);
        CHECK(view.visible_offset == 0 && view.visible_length == (uint64_t)k * page);
        CHECK(view.dma_buf_fd >= 0 && view.visible_pointer == view.allocation);
        CHECK(count_fds("uniq-vgpu-alias-tail") == 1);
        for (unsigned i = 0; i < k; i++) {   /* the guest pieces are the guest pages */
            r->map[(uint64_t)(2 * i) * page + 5] = (uint8_t)(0x40 + i);
            CHECK(((uint8_t *)view.allocation)[(uint64_t)i * page + 5] == (uint8_t)(0x40 + i));
        }
        for (uint64_t b = 0; b < tail; b += 512)   /* the tail is zero-filled host scratch */
            CHECK(((uint8_t *)view.allocation)[(uint64_t)k * page + b] == 0);
        ((uint8_t *)view.allocation)[(uint64_t)k * page + 1] = 0x77;   /* writable, never guest memory */
        CHECK(r->map[(uint64_t)(2 * k) * page + 1] != 0x77);
    }
    h.release_span(span);
    CHECK(count_fds("uniq-vgpu-alias-tail") == 0);
    h.release_context(h.acquired_context);
    agfx_ordinary_physical_context_retire(context);
    pvg_memory_dma_unregister(s, ram_region_desc(-1));
    CHECK(count_fds(NULL) == fds0);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

static void test_capture_pieces(unsigned k)
{
    PvgState *s = g_new0(PvgState, 1);
    AgfxOrdinaryPhysicalContext *context;
    struct qmu_ordinary_physical_handoff_v2 h = { 0 };
    struct qmu_ordinary_physical_view_v2 view = { 0 };
    const uint64_t page = pvg_page_size();
    const bool udmabuf = udmabuf_available();
    void *span, *other;
    PvgRegion *r;
    bool described;
    const int fds0 = count_fds(NULL);

    fprintf(stderr, "== capture pieces k=%u (udmabuf %s)\n", k, udmabuf ? "available" : "UNAVAILABLE");
    pvg_memory_init(&s->mem);
    register_ram(s);
    r = ram_region(s);
    CHECK(r && r->map);
    context = agfx_ordinary_physical_context_create(s);
    CHECK(context && agfx_ordinary_physical_context_acquire(context, &h));

    span = capture(&h, s, k, 0);       /* even pages */
    CHECK(span != NULL);
    described = h.describe(span, &view);
    fprintf(stderr, "   region-file descriptors after a %u-piece capture: %d (expected 1)\n", k,
            count_fds(RAM_NAME));
    /* PVM-RANGE-NOHANDLE-01: the region's one descriptor + the one export */
    CHECK(count_fds(RAM_NAME) == 1);
    CHECK(region_refs(s, r) == 1 + k);
    if (!udmabuf) {
        skips++;
        fprintf(stderr, "SKIP capture export/content cases: /dev/udmabuf not openable\n");
        CHECK(!described);
    } else {
        CHECK(described);
        CHECK(count_fds(NULL) == fds0 + 2);              /* region fd + udmabuf export */
        CHECK(count_fds("dmabuf") >= 1);
        CHECK(view.allocation_length == (uint64_t)k * page && view.dma_buf_fd >= 0);
        /* data identity: span page i is guest page 2i */
        for (unsigned i = 0; i < k; i++) {
            uint8_t *v = (uint8_t *)view.visible_pointer + (uint64_t)i * page;

            r->map[(uint64_t)(2 * i) * page + 3] = (uint8_t)(0x20 + i);
            CHECK(v[3] == (uint8_t)(0x20 + i));
        }
        /* comparison identity (fstat of each piece's file): same span overlaps itself,
         * a span of the odd pages is disjoint */
        other = capture(&h, s, k, 1);
        CHECK(other != NULL);
        CHECK(count_fds(RAM_NAME) == 1);
        CHECK(agfx_ordinary_physical_compare(context, span, 0, (uint64_t)k * page,
                                             span, 0, (uint64_t)k * page) ==
              QMU_ORDINARY_PHYSICAL_COMPARISON_OVERLAP);
        CHECK(agfx_ordinary_physical_compare(context, span, 0, (uint64_t)k * page,
                                             other, 0, (uint64_t)k * page) ==
              QMU_ORDINARY_PHYSICAL_COMPARISON_DISJOINT);
        h.release_span(other);
        CHECK(region_refs(s, r) == 1 + k);
    }

    /* the client unregisters the region while the span is live: still valid (pin) */
    pvg_memory_dma_unregister(s, ram_region_desc(-1));
    CHECK(ram_region(s) == NULL);
    CHECK(live_regions(s) == 1);
    CHECK(count_fds(RAM_NAME) == 1);
    if (udmabuf) {
        CHECK(((uint8_t *)view.visible_pointer)[3] == 0x20);
        CHECK(agfx_ordinary_physical_compare(context, span, 0, page, span, 0, page) ==
              QMU_ORDINARY_PHYSICAL_COMPARISON_OVERLAP);
    }

    /* release: export, then the pieces; the last pin closes the region file */
    h.release_span(span);
    CHECK(live_regions(s) == 0);
    CHECK(count_fds(RAM_NAME) == 0);
    CHECK(count_fds(NULL) == fds0);

    h.release_context(h.acquired_context);
    agfx_ordinary_physical_context_retire(context);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

/* ------------------------------------------------------- capture size (PVM-CAPTURE-SIZE-01) */
#define BIG_NAME "pvm-test-big-ram"
#define BIG_IOVA 0x100000000ull

static long read_param(const char *name)
{
    char path[128], text[32] = { 0 };
    FILE *f;
    long value = -1;

    snprintf(path, sizeof(path), "/sys/module/udmabuf/parameters/%s", name);
    f = fopen(path, "r");
    if (f) {
        if (fgets(text, sizeof(text), f)) {
            value = strtol(text, NULL, 10);
        }
        fclose(f);
    }
    return value;
}

static const qdp_dma_region *big_region_desc(int fd, uint64_t length)
{
    static qdp_dma_region desc;

    desc = (qdp_dma_region) {
        .iova = BIG_IOVA, .len = length, .vaddr = NULL,
        .fd = fd, .fd_offset = 0, .prot = PROT_READ | PROT_WRITE,
    };
    return &desc;
}

/* One guest Shared buffer of `length` bytes captured from `n` discontiguous pieces of one sealed guest-RAM region
 * (piece i starts one 16 MiB gap after the end of piece i-1). */
static void test_capture_size(uint64_t length, unsigned n)
{
    const uint64_t page = pvg_page_size(), gap = 16ull << 20;
    PvgState *s = g_new0(PvgState, 1);
    AgfxOrdinaryPhysicalContext *context;
    struct qmu_ordinary_physical_handoff_v2 h = { 0 };
    struct qmu_ordinary_physical_view_v2 view = { 0 };
    struct qmu_ordinary_physical_piece_v2 *pieces = g_new0(struct qmu_ordinary_physical_piece_v2, n);
    uint64_t region_length, base = length / n / page * page, file_offset[8] = { 0 };
    const int fds0 = count_fds(NULL);
    void *span = NULL;
    PvgRegion *r;
    int fd;

    g_assert(n >= 1 && n <= G_N_ELEMENTS(file_offset) && length % page == 0 && base);
    region_length = length + (uint64_t)(n - 1) * gap;
    fprintf(stderr, "== capture size length=0x%" PRIx64 " (%" PRIu64 " MiB + %" PRIu64 " KiB) pieces=%u "
            "(udmabuf size_limit_mb=%ld list_limit=%ld)\n", length, length >> 20, (length & ((1u << 20) - 1)) >> 10,
            n, read_param("size_limit_mb"), read_param("list_limit"));
    pvg_memory_init(&s->mem);
    fd = memfd_create(BIG_NAME, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, (off_t)region_length) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        perror("big memfd fixture");
        abort();
    }
    pvg_memory_dma_register(s, big_region_desc(fd, region_length));
    close(fd);
    pvg_memory_read_enter(s);
    r = pvg_memory_lookup_locked(s, BIG_IOVA);
    pvg_memory_read_leave(s);
    CHECK(r && r->map);
    context = agfx_ordinary_physical_context_create(s);
    CHECK(context && agfx_ordinary_physical_context_acquire(context, &h));
    for (unsigned i = 0; r && i < n; i++) {
        const uint64_t piece_length = i + 1 < n ? base : length - base * (n - 1);   /* the last piece: the rest */

        file_offset[i] = i ? file_offset[i - 1] + pieces[i - 1].length + gap : 0;
        pieces[i] = (struct qmu_ordinary_physical_piece_v2) {
            .gpa = BIG_IOVA + file_offset[i], .logical_offset = base * i,
            .length = piece_length, .mapped_pointer = r->map + file_offset[i],
        };
        /* a marker at the first and the last byte of every piece, in the guest pages */
        r->map[file_offset[i]] = (uint8_t)(0x51 + i);
        r->map[file_offset[i] + piece_length - 1] = (uint8_t)(0x61 + i);
    }
    if (r) {
        struct qmu_ordinary_physical_request_v2 request = {
            .version = QMU_PRIVATE_ORDINARY_PHYSICAL_REQUEST_VERSION,
            .struct_size = sizeof(request),
            .task_id = 3, .resource_id = 569,
            .allocation_length = length, .visible_offset = 0, .literal_length = length,
            .allocation_alignment = page, .piece_count = n, .pieces = pieces,
        };
        bool described;

        h.capture(h.acquired_context, &request, &span);
        CHECK(span != NULL);
        described = span && h.describe(span, &view);
        fprintf(stderr, "   describe=%d dma_buf_fd=%d allocation_length=0x%" PRIx64 "\n", described,
                described ? view.dma_buf_fd : -1, described ? view.allocation_length : 0);
        CHECK(described);
        if (described) {
            const off_t exported = lseek(view.dma_buf_fd, 0, SEEK_END);
            const uint8_t *bytes = view.visible_pointer;

            CHECK(view.dma_buf_fd >= 0);
            CHECK(view.allocation_length == length && view.visible_length == length);
            CHECK(exported >= 0 && (uint64_t)exported == length);   /* ONE export of the whole buffer */
            for (unsigned i = 0; i < n; i++) {
                CHECK(bytes[pieces[i].logical_offset] == (uint8_t)(0x51 + i));
                CHECK(bytes[pieces[i].logical_offset + pieces[i].length - 1] == (uint8_t)(0x61 + i));
            }
        }
        if (span) {
            h.release_span(span);
        }
    }
    h.release_context(h.acquired_context);
    agfx_ordinary_physical_context_retire(context);
    pvg_memory_dma_unregister(s, big_region_desc(-1, region_length));
    CHECK(count_fds(BIG_NAME) == 0);
    CHECK(count_fds(NULL) == fds0);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
    g_free(pieces);
}

/* ---------------------------------------------- host-pointer capture (PVM-CAPTURE-HOSTPTR-01) */
#define SCAT_NAME "pvm-test-scatter-ram"
#define SCAT_IOVA 0x200000000ull

enum { HP_EXPECT_DESCRIBED, HP_EXPECT_EXPORT_REFUSED, HP_EXPECT_REQUEST_REFUSED };

/* One guest Shared buffer of `length` bytes in `n` discontiguous pieces (piece sizes differ by at most one page,
 * one free page between pieces) of one sealed guest-RAM region, captured with request `version` / `flags` /
 * `reserved`. */
static void test_capture_hostptr(const char *name, uint64_t length, unsigned n, uint32_t version, uint32_t flags,
                                 uint32_t reserved, int expect)
{
    const uint64_t page = pvg_page_size(), pages = length / page;
    PvgState *s = g_new0(PvgState, 1);
    AgfxOrdinaryPhysicalContext *context;
    struct qmu_ordinary_physical_handoff_v2 h = { 0 };
    struct qmu_ordinary_physical_view_v2 view = { 0 };
    struct qmu_ordinary_physical_piece_v2 *pieces = g_new0(struct qmu_ordinary_physical_piece_v2, n);
    uint64_t *file_offset = g_new0(uint64_t, n);
    const uint64_t region_length = length + (uint64_t)n * page;
    const uint64_t list_bytes = sizeof(struct udmabuf_create_list) + (uint64_t)n * sizeof(struct udmabuf_create_item);
    const unsigned calls0 = create_list_calls, errors0 = error_lines;
    const int fds0 = count_fds(NULL);
    void *span = NULL;
    PvgRegion *r;
    int fd;

    g_assert(n >= 1 && length % page == 0 && pages >= n);
    fprintf(stderr, "== capture host-pointer %s: length=0x%" PRIx64 " pieces=%u list_bytes=%" PRIu64
            " version=%u flags=0x%x reserved=%u (udmabuf %s)\n", name, length, n, list_bytes, version, flags,
            reserved, udmabuf_available() ? "available" : "UNAVAILABLE");
    last_error_line[0] = 0;
    pvg_memory_init(&s->mem);
    fd = memfd_create(SCAT_NAME, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (fd < 0 || ftruncate(fd, (off_t)region_length) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        perror("scatter memfd fixture");
        abort();
    }
    pvg_memory_dma_register(s, &(qdp_dma_region) {
        .iova = SCAT_IOVA, .len = region_length, .vaddr = NULL,
        .fd = fd, .fd_offset = 0, .prot = PROT_READ | PROT_WRITE,
    });
    close(fd);
    pvg_memory_read_enter(s);
    r = pvg_memory_lookup_locked(s, SCAT_IOVA);
    pvg_memory_read_leave(s);
    CHECK(r && r->map);
    context = agfx_ordinary_physical_context_create(s);
    CHECK(context && agfx_ordinary_physical_context_acquire(context, &h));
    for (unsigned i = 0, logical = 0; r && i < n; i++) {
        const uint64_t piece_pages = pages / n + (i < pages % n ? 1 : 0);

        file_offset[i] = i ? file_offset[i - 1] + pieces[i - 1].length + page : 0;
        pieces[i] = (struct qmu_ordinary_physical_piece_v2) {
            .gpa = SCAT_IOVA + file_offset[i], .logical_offset = (uint64_t)logical * page,
            .length = piece_pages * page, .mapped_pointer = r->map + file_offset[i],
        };
        logical += (unsigned)piece_pages;
        /* a marker at the first and the last byte of every piece, in the guest pages */
        r->map[file_offset[i]] = (uint8_t)(0x51 + i);
        r->map[file_offset[i] + pieces[i].length - 1] = (uint8_t)(0x61 + i);
    }
    if (r) {
        struct qmu_ordinary_physical_request_v2 request = {
            .version = version,
            .struct_size = sizeof(request),
            .task_id = 3, .resource_id = 569,
            .allocation_length = length, .visible_offset = 0, .literal_length = length,
            .allocation_alignment = page, .piece_count = n, .pieces = pieces,
            .flags = flags, .reserved = reserved,
        };
        bool described;

        h.capture(h.acquired_context, &request, &span);
        described = span && h.describe(span, &view);
        fprintf(stderr, "   span=%d describe=%d dma_buf_fd=%d create_list_calls=%u error_lines=%u last_error: %s",
                span != NULL, described, described ? view.dma_buf_fd : -2, create_list_calls - calls0,
                error_lines - errors0, last_error_line[0] ? last_error_line : "(none)\n");
        if (expect == HP_EXPECT_REQUEST_REFUSED) {
            /* refused before any owner, fd, mapping or export effect */
            CHECK(span == NULL);
            CHECK(create_list_calls == calls0);
        } else if (flags & QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER) {
            unsigned mismatches = 0;

            CHECK(span != NULL);
            CHECK(described);
            CHECK(create_list_calls == calls0);          /* no UDMABUF_CREATE_LIST at all */
            CHECK(error_lines == errors0);
            if (described) {
                const uint8_t *bytes = view.visible_pointer;

                CHECK(view.dma_buf_fd == -1);
                CHECK(view.allocation_length == length && view.visible_length == length &&
                      view.visible_offset == 0 && view.visible_pointer == view.allocation &&
                      (uintptr_t)view.allocation % page == 0);
                CHECK(count_fds(NULL) == fds0 + 1);      /* the region's descriptor only: no export */
                for (unsigned i = 0; i < n; i++) {        /* data identity at every piece boundary */
                    mismatches += bytes[pieces[i].logical_offset] != (uint8_t)(0x51 + i);
                    mismatches += bytes[pieces[i].logical_offset + pieces[i].length - 1] != (uint8_t)(0x61 + i);
                }
                CHECK(mismatches == 0);
                /* the mapping is the guest pages, not a copy */
                ((uint8_t *)view.visible_pointer)[pieces[n - 1].logical_offset + 1] = 0x7e;
                CHECK(r->map[file_offset[n - 1] + 1] == 0x7e);
                CHECK(h.mark_dirty(span, 0, length));
            }
        } else {
            unsigned item_mismatches = 0;

            /* the DMA-BUF consumer: exactly one CREATE_LIST over the request's pieces, in order */
            CHECK(span != NULL);
            CHECK(create_list_calls == calls0 + 1);
            CHECK(last_list_count == n);
            for (unsigned i = 0; last_list_items && last_list_count == n && i < n; i++) {
                item_mismatches += last_list_items[i].offset != file_offset[i];
                item_mismatches += last_list_items[i].size != pieces[i].length;
                item_mismatches += last_list_items[i].memfd != last_list_items[0].memfd;
            }
            CHECK(item_mismatches == 0);
            if (expect == HP_EXPECT_EXPORT_REFUSED) {
                char want[128];

                CHECK(!described);
                CHECK(error_lines == errors0 + 1);
                CHECK(g_str_has_prefix(last_error_line, "[uniq-vgpu-ml][memory][ERROR] udmabuf export failed stage=8 "
                                                        "errno=12 "));
                snprintf(want, sizeof(want), " pieces=%u list_bytes=%" PRIu64 " ", n, list_bytes);
                CHECK(strstr(last_error_line, want) != NULL);
                CHECK(strstr(last_error_line, "resource=569 ") != NULL);
            } else if (!udmabuf_available()) {
                skips++;
                fprintf(stderr, "SKIP capture host-pointer export control: /dev/udmabuf not openable\n");
                CHECK(!described);
            } else {
                CHECK(described);
                CHECK(described && view.dma_buf_fd >= 0);
                CHECK(described && lseek(view.dma_buf_fd, 0, SEEK_END) == (off_t)length);
                CHECK(error_lines == errors0);
            }
        }
        if (span) {
            h.release_span(span);
        }
    }
    h.release_context(h.acquired_context);
    agfx_ordinary_physical_context_retire(context);
    pvg_memory_dma_unregister(s, &(qdp_dma_region) { .iova = SCAT_IOVA, .len = region_length, .fd = -1 });
    CHECK(live_regions(s) == 0);
    CHECK(count_fds(SCAT_NAME) == 0);
    CHECK(count_fds(NULL) == fds0);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
    g_free(pieces);
    g_free(file_offset);
}

/* ref 569 = 0x10009000 bytes = 65,545 pages.  43,691 pieces = the smallest item list above 1 MiB
 * (8 + 24 x 43,691 = 1,048,592 bytes, order 9). */
static void test_capture_hostptr_all(void)
{
    const uint64_t ref569 = 0x10009000ull;
    const uint32_t v = QMU_PRIVATE_ORDINARY_PHYSICAL_REQUEST_VERSION, hp = QMU_ORDINARY_PHYSICAL_REQUEST_HOST_POINTER;

    order9_double_armed = true;
    /* RED-HP-1: scattered above order 8, host-pointer consumer: described from the mapping, no CREATE_LIST */
    test_capture_hostptr("RED-HP-1 order9 host-pointer", ref569, 43691, v, hp, 0, HP_EXPECT_DESCRIBED);
    /* RED-HP-2: the same capture for a DMA-BUF consumer: one CREATE_LIST, refused, ERROR names pieces/list_bytes */
    test_capture_hostptr("RED-HP-2 order9 dma-buf", ref569, 43691, v, 0, 0, HP_EXPECT_EXPORT_REFUSED);
    /* GREEN-control-1 (AMD/RADV, lavapipe path): 3 pieces, no flag: one exact CREATE_LIST, real export */
    test_capture_hostptr("GREEN-control-1 3-piece dma-buf", ref569, 3, v, 0, 0, HP_EXPECT_DESCRIBED);
    /* GREEN-control-2: 3 pieces, host-pointer consumer: no CREATE_LIST, fd -1 */
    test_capture_hostptr("GREEN-control-2 3-piece host-pointer", ref569, 3, v, hp, 0, HP_EXPECT_DESCRIBED);
    /* fail closed: an unknown flag bit, a nonzero reserved, the previous request version */
    test_capture_hostptr("RED-HP-3 unknown flag bit", 16 * pvg_page_size(), 2, v, hp | 2u, 0, HP_EXPECT_REQUEST_REFUSED);
    test_capture_hostptr("RED-HP-4 nonzero reserved", 16 * pvg_page_size(), 2, v, hp, 1, HP_EXPECT_REQUEST_REFUSED);
    test_capture_hostptr("control version 3", 16 * pvg_page_size(), 2, 3, 0, 0, HP_EXPECT_REQUEST_REFUSED);
    order9_double_armed = false;
    g_free(last_list_items);
    last_list_items = NULL;
}

/* ------------------------------------------------------------- task VA lazy (PVM-TASK-VA-LAZY-01) */
static uint64_t meminfo_bytes(const char *key)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[256];
    unsigned long long kib = 0;
    const size_t n = strlen(key);

    if (!f) {
        abort();
    }
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, key, n) && line[n] == ':') {
            kib = strtoull(line + n + 1, NULL, 10);
            break;
        }
    }
    fclose(f);
    return (uint64_t)kib * 1024u;
}

static int overcommit_mode(void)
{
    FILE *f = fopen("/proc/sys/vm/overcommit_memory", "r");
    int mode = -1;

    if (f) {
        if (fscanf(f, "%d", &mode) != 1) {
            mode = -1;
        }
        fclose(f);
    }
    return mode;
}

/* The kernel's own RAM: /proc/meminfo is per-container under lxcfs; the NUMA nodes are not. */
static uint64_t node_ram_bytes(void)
{
    uint64_t total = 0;

    for (unsigned node = 0; node < 1024; node++) {
        char path[96], line[256];
        FILE *f;

        snprintf(path, sizeof(path), "/sys/devices/system/node/node%u/meminfo", node);
        f = fopen(path, "r");
        if (!f) {
            break;
        }
        while (fgets(line, sizeof(line), f)) {
            const char *at = strstr(line, "MemTotal:");

            if (at) {
                total += (uint64_t)strtoull(at + 9, NULL, 10) * 1024u;
                break;
            }
        }
        fclose(f);
    }
    return total;
}

/* /proc/self/smaps VmFlags of the mapping holding `address` (an overwrite of a range may merge
 * with its neighbours): "nr" = VM_NORESERVE */
static bool mapping_noreserve(uint64_t address)
{
    FILE *f = fopen("/proc/self/smaps", "r");
    char line[512];
    bool in = false, nr = false;

    if (!f) {
        abort();
    }
    while (fgets(line, sizeof(line), f)) {
        unsigned long long lo, hi;

        if (sscanf(line, "%llx-%llx ", &lo, &hi) == 2 && strchr(line, '-') < strchr(line, ' ')) {
            in = lo <= address && address < hi;
            continue;
        }
        if (in && !strncmp(line, "VmFlags:", 8)) {
            nr = strstr(line, " nr") != NULL;
            break;
        }
    }
    fclose(f);
    return nr;
}

static void test_task_va_lazy(void)
{
    PvgState *s = g_new0(PvgState, 1);
    AgfxEeeeNativeContext *context;
    qmu_extended_callbacks cb = { 0 };
    const uint64_t page = pvg_page_size(), gib = 1ull << 30;
    const uint64_t ram = MAX(meminfo_bytes("MemTotal"), node_ram_bytes());
    const uint64_t backed = ram + meminfo_bytes("SwapTotal");
    /* twice RAM + swap: also above a host swap the container's /proc/meminfo does not show */
    const uint64_t size = (2 * backed + 16 * gib + gib - 1) / gib * gib;
    const int mode = overcommit_mode();
    uint64_t task = 0;
    int ok;

    fprintf(stderr, "== task VA lazy: RAM+swap %llu MiB, task %llu MiB, vm.overcommit_memory=%d\n",
            (unsigned long long)(backed >> 20), (unsigned long long)(size >> 20), mode);
    if (mode == 2 || mode < 0) {
        fprintf(stderr, "SKIP task VA lazy: overcommit mode %d (Linux ignores MAP_NORESERVE in mode 2)\n", mode);
        skips++;
        g_free(s);
        return;
    }
    pvg_memory_init(&s->mem);
    context = agfx_eeee_native_context_create(s);
    CHECK(context && agfx_eeee_native_context_acquire(context, &cb));
    ok = cb.eeee_task_allocate(cb.user_ctx, &task, size, QMU_EEEE_TASK_ALLOCATE_ANYWHERE);
    /* mode 0: a charged mapping larger than RAM + swap is refused (the owner's 16 GiB task) */
    CHECK(ok == 1);
    if (ok == 1) {
        uint8_t *va = (uint8_t *)(uintptr_t)task;
        const uint64_t offsets[] = { 0, size / 2, size - page };
        uint64_t middle = task + (size / 2 / gib) * gib;

        CHECK(mapping_noreserve(task));
        for (unsigned i = 0; i < G_N_ELEMENTS(offsets); i++) {
            CHECK(va[offsets[i]] == 0 && va[offsets[i] + page - 1] == 0);
            va[offsets[i] + 5] = (uint8_t)(0x30 + i);
            CHECK(va[offsets[i] + 5] == (uint8_t)(0x30 + i));
        }
        /* LegacyTaskProvider::unmap: a fixed overwrite re-zeroes, uncharged as well */
        CHECK(cb.eeee_task_allocate(cb.user_ctx, &middle, gib,
                                    QMU_EEEE_TASK_ALLOCATE_FIXED_OVERWRITE) == 1);
        CHECK(va[size / 2 + 5] == 0);
        CHECK(mapping_noreserve(middle));
        CHECK(va[5] == 0x30 && va[size - page + 5] == 0x32);
        CHECK(cb.eeee_task_deallocate(cb.user_ctx, task, size) == 0);
    }
    agfx_eeee_native_context_release(context);
    CHECK(agfx_eeee_native_context_retire(context));
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

/* -------------------------------------- guest-RAM mapping populated at registration (PVM-RAM-PREFAULT-01) */
/* Contract PVM-RAM-PREFAULT-01 (L124, coordinator 2026-12-16; apple-virgl analysis 20261215-FIX-CANDIDATE-STARTUP-P0-
 * STALL-CONDITIONAL §16.10-16.11): sprof45's first-frame Exec spent ~24 % of its 469 ms host-pointer chunk imports in
 * minor faults that bring existing guest-RAM pages into this process's own mapping of the region (pin_user_pages ->
 * handle_mm_fault -> shmem_fault -> filemap_get_entry).  In the reference the guest RAM the no-copy buffers wrap is the
 * VMM process's own, already-mapped memory; PG's per-buffer mapping (PGMemoryMap newRangeMapping, mach_vm_remap copy=0)
 * itself does not populate (partial basis, stated in §16.11).  QMetal-owned host contract, not a reference oracle:
 *   Expected: after pvg_memory_dma_register of an fd-backed region, every page of the plugin's mapping is present in
 *   this process's page tables (/proc/self/pagemap bit 63), for a writable and for a read-only region; the region's data
 *   is unchanged (pages the VMM wrote keep their bytes, holes read zero); unregister still releases the region.
 *   Preconditions: Linux >= 5.14 (MADV_POPULATE_READ / _WRITE); pagemap readable (present bit needs no privilege). */
static bool page_present(const void *address)
{
    static int fd = -1;
    uint64_t entry = 0;

    if (fd < 0) {
        fd = open("/proc/self/pagemap", O_RDONLY | O_CLOEXEC);
    }
    if (fd < 0 || pread(fd, &entry, sizeof(entry),
                        (off_t)((uintptr_t)address / pvg_page_size() * sizeof(entry))) != (ssize_t)sizeof(entry)) {
        abort();
    }
    return (entry >> 63) & 1;
}

static unsigned present_pages(const uint8_t *map, uint64_t pages)
{
    unsigned n = 0;

    for (uint64_t i = 0; i < pages; i++) {
        n += page_present(map + i * pvg_page_size());
    }
    return n;
}

/* A sealed guest-RAM memfd of `pages` pages whose even pages the VMM (its own mapping) wrote; odd pages stay holes. */
static int vmm_ram(const char *name, uint64_t pages, bool touch_even)
{
    const uint64_t page = pvg_page_size();
    int fd = memfd_create(name, MFD_CLOEXEC | MFD_ALLOW_SEALING);
    uint8_t *vmm;

    if (fd < 0 || ftruncate(fd, (off_t)(pages * page)) != 0 ||
        fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) != 0) {
        perror("vmm memfd fixture");
        abort();
    }
    if (touch_even) {
        vmm = mmap(NULL, pages * page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (vmm == MAP_FAILED) {
            abort();
        }
        for (uint64_t i = 0; i < pages; i += 2) {
            vmm[i * page + 3] = (uint8_t)(0x40 + i);
        }
        munmap(vmm, pages * page);
    }
    return fd;
}

static void test_ram_populated(int prot)
{
    PvgState *s = g_new0(PvgState, 1);
    const uint64_t page = pvg_page_size();
    const qdp_dma_region desc = {
        .iova = RAM_IOVA, .len = (uint64_t)RAM_PAGES * page, .vaddr = NULL,
        .fd = -1, .fd_offset = 0, .prot = prot,
    };
    qdp_dma_region in = desc;
    PvgRegion *r;
    unsigned present, data_ok = 0;

    fprintf(stderr, "== guest-RAM mapping populated at registration (%s)\n", (prot & PROT_WRITE) ? "rw" : "r");
    pvg_memory_init(&s->mem);
    in.fd = vmm_ram(RAM_NAME, RAM_PAGES, true);
    pvg_memory_dma_register(s, &in);
    close(in.fd);
    r = ram_region(s);
    CHECK(r && r->map);
    if (r && r->map) {
        present = present_pages(r->map, RAM_PAGES);
        fprintf(stderr, "   present %u of %u pages after dma_register\n", present, RAM_PAGES);
        CHECK(present == RAM_PAGES);
        for (unsigned i = 0; i < RAM_PAGES; i++) {
            data_ok += r->map[(uint64_t)i * page + 3] == ((i & 1) ? 0 : (uint8_t)(0x40 + i));
        }
        CHECK(data_ok == RAM_PAGES);
    }
    pvg_memory_dma_unregister(s, &desc);
    CHECK(live_regions(s) == 0);
    CHECK(count_fds(RAM_NAME) == 0);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

/* PVM-RAM-PREFAULT-01 latency (host qualification, `populate-latency [MiB]`): dma_register of one region of `mib` MiB,
 * (a) every page already written by the VMM's own mapping (a booted guest's RAM), (b) a fresh memfd (holes: the RAM of a
 * VMM that has not started its guest; populating allocates and zero-fills).  Prints wall ms and ms/GiB. */
static void test_populate_latency(uint64_t mib)
{
    const uint64_t page = pvg_page_size(), len = mib << 20;
    const char *what[2] = { "vmm-written", "holes" };

    for (int k = 0; k < 2; k++) {
        PvgState *s = g_new0(PvgState, 1);
        qdp_dma_region in = { .iova = RAM_IOVA, .len = len, .vaddr = NULL, .fd = -1, .fd_offset = 0,
                              .prot = PROT_READ | PROT_WRITE };
        struct timespec t0, t1;
        PvgRegion *r;
        double ms;

        pvg_memory_init(&s->mem);
        in.fd = vmm_ram("pvm-populate-latency", len / page, false);
        if (k == 0) {
            uint8_t *vmm = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, in.fd, 0);

            if (vmm == MAP_FAILED) {
                abort();
            }
            for (uint64_t i = 0; i < len; i += page) {
                vmm[i] = 1;
            }
            munmap(vmm, len);
        }
        clock_gettime(CLOCK_MONOTONIC, &t0);
        pvg_memory_dma_register(s, &in);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        close(in.fd);
        ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
        r = ram_region(s);
        CHECK(r && r->map);
        fprintf(stderr, "POPULATE_LATENCY kind=%s mib=%llu dma_register_ms=%.2f ms_per_gib=%.1f present_first=%d present_last=%d\n",
                what[k], (unsigned long long)mib, ms, ms * 1024.0 / (double)mib,
                r && r->map ? page_present(r->map) : -1, r && r->map ? page_present(r->map + len - page) : -1);
        pvg_memory_dma_unregister(s, &in);
        g_ptr_array_free(s->mem.live, true);
        g_free(s->mem.tab);
        g_free(s);
    }
}

/* ------------------------------------------------- guest-RAM region bounds (ML-SGR-2) */
/* qmu_guest_ram_region_v1.h: the bounds of the region holding a GPA, taken without a pin and
 * without a log.  QMetal maps a 4 MiB chunk only when it lies inside the answer; the 4 GiB A/B
 * (2026-11-23) logged "map_gpa ... crosses the end of its DMA region" from a chunk probe. */
static void test_guest_ram_region(void)
{
    PvgState *s = g_new0(PvgState, 1);
    const uint64_t page = pvg_page_size(), len = (uint64_t)RAM_PAGES * page, chunk = 4ull << 20;
    uint64_t base = 7, length = 9, chunk_start;
    PvgRegion *r;
    unsigned refs;

    fprintf(stderr, "== guest-RAM region bounds\n");
    pvg_memory_init(&s->mem);
    CHECK(pvg_guest_ram_region(s, RAM_IOVA, &base, &length) == 0);  /* nothing registered */
    register_ram(s);
    r = ram_region(s);
    CHECK(r && r->map);
    refs = region_refs(s, r);
    CHECK(pvg_guest_ram_region(s, RAM_IOVA + page, &base, &length) == 1);
    CHECK(base == RAM_IOVA && length == len);
    CHECK(region_refs(s, r) == refs);                                /* no pin */
    base = 7; length = 9;
    CHECK(pvg_guest_ram_region(s, RAM_IOVA - page, &base, &length) == 0);
    CHECK(pvg_guest_ram_region(s, RAM_IOVA + len, &base, &length) == 0);
    CHECK(base == 7 && length == 9);                                 /* untouched on a miss */
    CHECK(pvg_guest_ram_region(NULL, RAM_IOVA, &base, &length) == 0);
    CHECK(pvg_guest_ram_region(s, RAM_IOVA, NULL, &length) == 0);

    /* The chunk holding the last RAM page crosses the region end: the bounds say so and the
     * query logged nothing; the old probe (a map of the whole chunk) is refused AND logged. */
    chunk_start = (RAM_IOVA + len - page) / chunk * chunk;
    CHECK(pvg_guest_ram_region(s, chunk_start < RAM_IOVA ? RAM_IOVA : chunk_start, &base, &length) == 1);
    CHECK(!(base <= chunk_start && chunk_start + chunk <= base + length));
    CHECK(pvg_atomic_read(&s->mem.refused) == 0);
    CHECK(pvg_map_gpa(s, chunk_start, chunk, 0) == NULL);
    CHECK(pvg_atomic_read(&s->mem.refused) == 1);
    CHECK(region_refs(s, r) == refs);

    pvg_memory_dma_unregister(s, ram_region_desc(-1));
    CHECK(pvg_guest_ram_region(s, RAM_IOVA + page, &base, &length) == 0);
    CHECK(live_regions(s) == 0);
    g_ptr_array_free(s->mem.live, true);
    g_free(s->mem.tab);
    g_free(s);
}

int main(int argc, char **argv)
{
    const unsigned ks[] = { 1, 16, 256 };

    if (argc == 2 && strcmp(argv[1], "capture-size") == 0) {   /* PVM-CAPTURE-SIZE-01 only (host qualification) */
        test_capture_size(64ull << 20, 1);
        test_capture_size(0x10009000ull, 3);   /* GravityMark ref 569 */
        test_capture_size(1ull << 30, 1);      /* the guest maxBufferLength */
        fprintf(stderr, "pvg_process_vm_test capture-size: %d checks passed, %d failed\n", passes, failures);
        printf("%s\n", failures ? "FAIL" : "PASS");
        return failures ? 1 : 0;
    }
    if (argc >= 2 && argc <= 3 && strcmp(argv[1], "populate-latency") == 0) { /* PVM-RAM-PREFAULT-01 qualification */
        test_populate_latency(argc == 3 ? strtoull(argv[2], NULL, 0) : 1024);
        fprintf(stderr, "pvg_process_vm_test populate-latency: %d checks passed, %d failed\n", passes, failures);
        printf("%s\n", failures ? "FAIL" : "PASS");
        return failures ? 1 : 0;
    }
    if (argc != 1) {
        fprintf(stderr, "usage: %s [capture-size | populate-latency [MiB]]\n", argv[0]);
        return 2;
    }

    for (unsigned i = 0; i < G_N_ELEMENTS(ks); i++) {
        test_remap_aliases(ks[i]);
    }
    for (unsigned i = 0; i < G_N_ELEMENTS(ks); i++) {
        if (ks[i] * 2 <= RAM_PAGES) {
            test_capture_pieces(ks[i]);
        }
    }
    test_capture_tail(1, 1);
    test_capture_tail(4, 2);
    test_capture_hostptr_all();
    test_guest_ram_region();
    test_ram_populated(PROT_READ | PROT_WRITE);
    test_ram_populated(PROT_READ);
    test_task_va_lazy();
    fprintf(stderr, "pvg_process_vm_test: %d checks passed, %d failed, %d skipped groups\n",
            passes, failures, skips);
    printf("%s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
