/* KMS-ZC-FLIP-01: production scanout producer ownership contract.
 *
 * This compiles the actual uniq-vgpu.c functions; there is no GPU, guest,
 * QMetal Session or DRM device. A duplicated memfd represents the reference
 * held by an already imported framebuffer; it is not a DRM lifetime test.
 *
 * Oracle: DRM_MODE_PAGE_FLIP_EVENT keeps the old FB scanning until the flip
 * event (drm_mode.h); the QEMU apple-gfx.m present path exposes complete
 * frames. Thus the last two fetched slots stay immutable until the host has
 * stopped using them, a mode generation cannot overwrite old backing, and
 * exhaustion returns refusal instead of asserting. Host fetch deferral is a
 * separately required integration contract, not exercised by this fixture.
 *
 * T-SCANOUT-3SLOT-FIXTURE (L124, 2026-12-08): the slot count is the accepted
 * three-slot contract, not the four of the auditor's preserved branch
 * (9eec422, carried by 86d9cbf).  Ruling 1055Z item 1 (KMS-ZC-FLIP-01): four
 * whole-memfd 2880x1800 slots are 82,952,192 bytes, past the default 64 MiB
 * udmabuf limit, so DISP-D1's direct path no longer fit (D-00b); f2eb1fa
 * answered with PVG_SCANOUT_SLOTS 3 and delivers a frame that finds the front
 * and the two fetched slots taking every buffer through the owed staging copy
 * (pvg_scanout_owe_frame, published on the host's next freeing fetch; the
 * owed-delivery fixture W-00..W-10 proves the eventual publication).  So:
 * S-01/D-01 three slots (the front plus the two fetched); S-04/S-05 no back
 * and no reservation may be the front or a fetched slot - with three slots
 * there is none, and the frame goes to the staging copy (S-04b); D-02/D-03
 * no fourth destination - the fourth frame gets none and is copied.  D-00,
 * D-00b and every other case are unchanged.
 */
#define _GNU_SOURCE
#include <sys/wait.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/sysmacros.h>
#include <stdarg.h>
static int scanout_test_open(const char *, int, ...);
static int scanout_test_ioctl(int, unsigned long, ...);
static int scanout_test_ftruncate(int, off_t);
static void *scanout_test_mmap(void *, size_t, int, int, int, off_t);
#define open scanout_test_open
#define ioctl scanout_test_ioctl
#define ftruncate scanout_test_ftruncate
#define mmap scanout_test_mmap
#include "uniq-vgpu.c"
#undef open
#undef ioctl
#undef ftruncate
#undef mmap

/* A size-limited udmabuf boundary double: it validates each requested range,
 * models the documented 64 MiB per-buffer limit, and creates a size-bearing
 * ordinary memfd in place of a dma-buf. It does NOT model shared pages, Vulkan
 * imports, GPU execution, device-specific limits, or real udmabuf behavior. */
static size_t test_udmabuf_calls, test_udmabuf_rejected;
static bool test_fail_truncate, test_fail_map;
static int scanout_test_ftruncate(int fd, off_t length)
{
    if (test_fail_truncate) { test_fail_truncate = false; errno = ENOSPC; return -1; }
    return ftruncate(fd, length);
}
static void *scanout_test_mmap(void *address, size_t length, int prot, int flags, int fd, off_t offset)
{
    if (test_fail_map) { test_fail_map = false; errno = ENOMEM; return MAP_FAILED; }
    return mmap(address, length, prot, flags, fd, offset);
}
static int scanout_test_open(const char *path, int flags, ...)
{
    if (!strcmp(path, "/dev/udmabuf")) return open("/dev/null", flags);
    errno = ENOENT; return -1;
}
static int scanout_test_ioctl(int fd, unsigned long request, ...)
{
    va_list ap; va_start(ap, request);
    struct udmabuf_create *c = va_arg(ap, struct udmabuf_create *);
    va_end(ap); (void)fd;
    struct stat st;
    if (request != UDMABUF_CREATE || !c || fstat((int)c->memfd, &st) ||
        c->offset > (uint64_t)st.st_size || c->size > (uint64_t)st.st_size - c->offset ||
        c->size > 64u * 1024u * 1024u) {
        test_udmabuf_rejected++; errno = EINVAL; return -1;
    }
    test_udmabuf_calls++;
    int out = memfd_create("udmabuf-size-double", MFD_CLOEXEC);
    if (out < 0 || ftruncate(out, (off_t)c->size)) { if (out >= 0) close(out); return -1; }
    return out;
}

/* The grow path reaches QMetal only in the independently enabled DISP-D1
 * path; these tests keep that knob off and never create a QMetal Session. */

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout);
    checks++; failures += !ok;
}
static PvgState *create_state(void)
{
    PvgState *s = calloc(1, sizeof(*s));
    if (!s || pvg_scanout_init(s, 4096)) { perror("pvg_scanout_init"); exit(2); }
    s->scan.width = 32; s->scan.height = 32; s->scan.stride = 128;
    return s;
}
static void destroy_state(PvgState *s)
{
    if (s->scan.map) munmap(s->scan.map, s->scan.slot_size * s->scan.nslots);
    if (s->scan.dmabuf_fd >= 0) close(s->scan.dmabuf_fd);
    close(s->scan.fd);
    pthread_mutex_destroy(&s->scan.lock);
    free(s);
}
static void test_recent_slots(void)
{
    PvgState *s = create_state(); qdp_scanout first, second;
    check(s->scan.nslots == 3, "S-01 three slots: the front plus the two fetched (ruling 1055Z item 1, f2eb1fa)");
    s->scan.front = 0;
    check(pvg_get_scanout(s, &first) && first.enabled && first.offset == 0,
          "S-02 fetch first complete frame");
    s->scan.front = 1;
    check(pvg_get_scanout(s, &second) && second.enabled && second.offset == s->scan.slot_size,
          "S-03 fetch second complete frame");
    s->scan.front = 2;
    int back = pvg_scanout_back(s);
    check(back == -1 && s->scan.held == 1 && s->scan.prev_held == 0,
          "S-04 no direct back may be the front (2) or a fetched slot (1, 0): none is left "
          "(ruling 1055Z item 1, f2eb1fa)");
    int reserve = pvg_scanout_reserve(s);
    check(reserve == -1 && s->scan.reserved == 0,
          "S-05 no DISP-D1 reservation may be the front or a fetched slot: none is made, the frame stays on the staged "
          "path (ruling 1055Z item 1, f2eb1fa)");
    if (reserve >= 0) pvg_scanout_unreserve(s, reserve);
    /* S-04b: a completed frame then goes to the owed staging copy (f2eb1fa item 2): the front, the two fetched slots
     * and their bytes stay as they are; the frame waits for the host's next freeing fetch (owed_wait) */
    for (unsigned i = 0; i < s->scan.nslots; i++) memset(s->scan.map + i * s->scan.slot_size, 0xa0 + i, 4096);
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1; /* compatibility payload does not call QMetal */
    uint8_t pixels[4096]; memset(pixels, 0x11, sizeof(pixels));
    PvgFrameJob job = { .state=s, .pixels=pixels, .width=32, .height=32, .stride=128 };
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        bool applied = pvg_apply_staged_frame(s, &job);
        bool slots_kept = true;
        for (unsigned i = 0; i < s->scan.nslots; i++) slots_kept &= s->scan.map[i * s->scan.slot_size] == 0xa0 + i;
        _exit(applied && s->scan.owed_frame && s->scan.owed && s->scan.owed[0] == 0x11 && s->scan.owed_wait &&
              s->scan.front == 2 && s->scan.held == 1 && s->scan.prev_held == 0 && slots_kept ? 0 : 3);
    }
    int status; if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "S-04b the completed frame goes to the owed staging copy; front, fetched slots and their bytes unchanged "
          "(ruling 1055Z item 1, f2eb1fa)");
    destroy_state(s);
}
static void test_exhaustion(void)
{
    PvgState *s = create_state();
    s->scan.front = s->scan.held = -1;
    s->scan.reserved = (1u << s->scan.nslots) - 1;
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) _exit(pvg_scanout_back(s) == -1 ? 0 : 3);
    int status; if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "S-06 no-free back returns -1 without abort or invalid index");
    check(pvg_scanout_reserve(s) == -1, "S-07 no-free DISP-D1 reservation returns -1");
    destroy_state(s);
}
static void test_growth(void)
{
    PvgState *s = create_state(); qdp_scanout old;
    s->scan.front = 1;
    memset(s->scan.map + s->scan.slot_size, 0x5a, 4096);
    check(pvg_get_scanout(s, &old) && old.enabled, "G-01 old generation fetched for scanout");
    int oldfd = dup(s->scan.fd);
    if (oldfd < 0) { perror("dup"); exit(2); }
    struct stat before, after;
    check(fstat(oldfd, &before) == 0 && pvg_scanout_ensure(s, 8192) &&
          fstat(s->scan.fd, &after) == 0, "G-02 mode growth publishes usable backing");
    struct stat returned_fd;
    check(fstat(old.fd, &returned_fd) == 0 && returned_fd.st_dev == before.st_dev && returned_fd.st_ino == before.st_ino,
          "G-02b returned scanout fd stays open on its original backing until the next host fetch");
    check(before.st_dev != after.st_dev || before.st_ino != after.st_ino,
          "G-03 growth switches backing identity while old frame remains held");
    int back = pvg_scanout_back(s);
    if (back >= 0) memset(pvg_scanout_buffer(s, back), 0x11, 8192);
    unsigned char byte = 0;
    check(pread(oldfd, &byte, 1, old.offset) == 1 && byte == 0x5a,
          "G-04 new-generation write cannot alter old scanned backing");
    uint8_t *late = mmap(NULL, 4096, PROT_READ, MAP_SHARED, old.fd, old.offset);
    check(late != MAP_FAILED && late[0] == 0x5a,
          "G-05 delayed host mapping sees the fetched backing after growth and new write");
    if (late != MAP_FAILED) munmap(late, 4096);
    close(oldfd);
    destroy_state(s);
}
static void test_reserved_growth(void)
{
    PvgState *s = create_state();
    int reserved = pvg_scanout_reserve(s);
    check(reserved >= 0, "R-01 prepared frame reserves an actual destination slot");
    uint8_t *old_map = s->scan.map;
    unsigned char residency = 0;
    check(pvg_scanout_ensure(s, 8192), "R-02 a larger mode obtains backing");
    check(mincore(old_map, 4096, &residency) == 0,
          "R-03 in-flight destination mapping remains valid across growth");
    /* A reserved slot is not eligible for a new job until its original owner
     * returns; the actual QMetal operation is deliberately not simulated. */
    int next = pvg_scanout_reserve(s);
    check(next >= 0 && next != reserved, "R-04 new reservation cannot alias an in-flight owner");
    if (reserved >= 0) pvg_scanout_unreserve(s, reserved);
    if (next >= 0) pvg_scanout_unreserve(s, next);
    destroy_state(s);
}
static void test_growth_failures(void)
{
    PvgState *s = create_state(); struct stat before, after;
    s->scan.front = 0; s->scan.held = 0;
    memset(s->scan.map, 0x5a, 4096);
    size_t old_slot = s->scan.slot_size; uint8_t *old_map = s->scan.map;
    if (fstat(s->scan.fd, &before)) { perror("fstat"); exit(2); }
    test_fail_truncate = true;
    bool grown = pvg_scanout_ensure(s, 8192);
    check(!grown && !fstat(s->scan.fd, &after) && before.st_ino == after.st_ino &&
          before.st_dev == after.st_dev && s->scan.slot_size == old_slot &&
          s->scan.map == old_map && s->scan.front == 0 && s->scan.held == 0 && old_map[0] == 0x5a,
          "F-01 failed backing growth preserves the fetched generation and front bytes");
    test_fail_map = true;
    grown = pvg_scanout_ensure(s, 8192);
    check(!grown && !fstat(s->scan.fd, &after) && before.st_ino == after.st_ino &&
          before.st_dev == after.st_dev && s->scan.slot_size == old_slot &&
          s->scan.map == old_map && s->scan.front == 0 && s->scan.held == 0 && old_map[0] == 0x5a,
          "F-02 failed mapping leaves the prior fetched generation usable");
    destroy_state(s);
}
static uint8_t *terminal_old_map;
static bool terminal_release_called, terminal_mapping_valid_at_release;
static struct stat terminal_old_identity;
static void test_terminal_release(qmu_owned_display_frame *frame)
{
    (void)frame;
    terminal_release_called = true;
    /* A reused virtual address is not proof of the old mapping: inspect the
     * kernel's map identity and compare it with a duplicate held old fd. */
    FILE *maps = fopen("/proc/self/maps", "r");
    char line[1024], perms[8];
    unsigned long lo, hi, offset; unsigned major_id, minor_id; unsigned long long inode;
    while (maps && fgets(line, sizeof(line), maps)) {
        if (sscanf(line, "%lx-%lx %7s %lx %x:%x %llu", &lo, &hi, perms, &offset,
                   &major_id, &minor_id, &inode) == 7 && (uintptr_t)terminal_old_map >= lo &&
            (uintptr_t)terminal_old_map < hi && inode == terminal_old_identity.st_ino &&
            makedev(major_id, minor_id) == terminal_old_identity.st_dev && offset == 0) {
            terminal_mapping_valid_at_release = true;
            break;
        }
    }
    if (maps) fclose(maps);
}
static void test_terminal_release_order(void)
{
    PvgState *s = create_state();
    int reserved = pvg_scanout_reserve(s);
    if (reserved < 0) { fprintf(stderr, "invalid terminal-release fixture: no slot\n"); exit(2); }
    terminal_old_map = s->scan.map;
    int retained_fd = dup(s->scan.fd);
    if (retained_fd < 0 || fstat(retained_fd, &terminal_old_identity)) { perror("retain old identity"); exit(2); }
    test_terminal_release((qmu_owned_display_frame *)(uintptr_t)1);
    check(terminal_mapping_valid_at_release,
          "T-00 observer recognizes the exact live old mapping before growth");
    terminal_release_called = terminal_mapping_valid_at_release = false;
    check(pvg_scanout_ensure(s, 8192), "T-01 grow with an outstanding terminal destination");
    struct pvg_qmu_vt vt = { 0 }; vt.owned_display_frame_release = test_terminal_release; pvg_qvt = &vt;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    PvgFrameJob *frame = g_new0(PvgFrameJob, 1);
    frame->state = s; frame->dest_slot1 = reserved + 1; frame->frame_expected = false;
    PvgJob *envelope = g_new0(PvgJob, 1);
    envelope->fn = pvg_frame_completed_bh; envelope->opaque = frame;
    envelope->terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1;
    pthread_t thread;
    if (pthread_create(&thread, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    pvg_loop_enqueue(s, envelope);
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    if (pthread_join(thread, NULL)) { perror("pthread_join"); exit(2); }
    check(terminal_release_called, "T-02 the actual device loop releases the owned terminal after its callback");
    check(terminal_mapping_valid_at_release,
          "T-03 exact old destination mapping survives to terminal release callback entry");
    pthread_cond_destroy(&s->loop_cond); pthread_mutex_destroy(&s->loop_lock);
    close(retained_fd); pvg_qvt = NULL; destroy_state(s);
}
static qmu_status test_terminal_copy(qmu_owned_display_frame *frame, qmu_display_target *target,
                                     void *pixels, uint32_t width, uint32_t height, uint32_t stride,
                                     qmu_render_frame_completion *out)
{
    (void)frame; (void)target;
    memset(pixels, 0x33, (size_t)height * stride);
    memset(out, 0, sizeof(*out));
    out->pixels = pixels; out->width = width; out->height = height; out->stride = stride;
    out->frame_expected = 1;
    return QMU_OK;
}
static void test_no_free_producers(void)
{
    PvgState *s = create_state();
    s->scan.front = 0; s->scan.held = 1;
    s->scan.reserved = (1u << s->scan.nslots) - 1;
    memset(s->scan.map, 0x5a, 4096);
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1; /* compatibility payload does not call QMetal */
    uint8_t pixels[4096]; memset(pixels, 0x11, sizeof(pixels));
    PvgFrameJob job = { .state=s, .pixels=pixels, .width=32, .height=32, .stride=128 };
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        (void)pvg_apply_staged_frame(s, &job);
        _exit(s->scan.map[0] == 0x5a && s->scan.front == 0 ? 0 : 3);
    }
    int status; if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "N-01 compatibility producer handles exhaustion without abort or overwriting front");
    pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        s->display_published = false;
        pvg_publish_display_mode(s, 32, 32, 0, 0);
        _exit(s->scan.map[0] == 0x5a && s->scan.front == 0 ? 0 : 3);
    }
    if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "N-02 mode publication handles exhaustion without abort or overwriting front");
    struct pvg_qmu_vt vt = { 0 };
    vt.display_copy_selected_current_target = test_terminal_copy; pvg_qvt = &vt;
    pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        job.terminal_frame = (qmu_owned_display_frame *)(uintptr_t)1; job.pixels = NULL;
        (void)pvg_apply_staged_frame(s, &job);
        _exit(s->scan.map[0] == 0x5a && s->scan.front == 0 ? 0 : 3);
    }
    if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "N-03 terminal-frame producer handles exhaustion without abort or overwriting front");
    /* A job which owns a reserved slot may complete even when no other slot is
     * available. QMetal is a synchronous boundary double here; native/GPU
     * destination lifetime needs a separate test.
     * D-DISPD1-FINAL-RELEASE (ruling 1331Z item 2): the front/byte clauses are
     * unchanged; the reservation is held through the frame's final release
     * (QMetal may read into the destination until then, after its done()
     * returned), and that release - the production notification, its
     * final-release thread and the device loop's settle - returns it. */
    s->scan.reserved = 1u << 2;
    PvgFrameJob owned = { .state=s, .terminal_frame=(qmu_owned_display_frame *)(uintptr_t)1,
                          .dest_slot1=3 };
    bool applied = pvg_apply_staged_frame(s, &owned);
    check(applied && s->scan.front == 2 && s->scan.map[0] == 0x5a &&
          s->scan.map[2 * s->scan.slot_size] == 0x33 && (s->scan.reserved & (1u << 2)),
          "N-04 reserved terminal destination completes without touching the old front; it stays reserved "
          "after its publish, until the frame's final release");
#ifdef PVG_D1_FINAL_RELEASE
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    pthread_t n04_loop;
    if (pthread_create(&n04_loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    if (pvg_scanout_final_start(s)) { perror("pvg_scanout_final_start"); exit(2); }
    pvg_scanout_destination_released(&s->scan.dest[2]);   /* QMetal's final-release notification, slot 2 */
    pvg_scanout_final_stop(s);                           /* drained: slot 2's settle is queued on the loop */
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    if (pthread_join(n04_loop, NULL)) { perror("pthread_join"); exit(2); }   /* the loop runs every queued job first */
    check(!(s->scan.reserved & (1u << 2)) && s->scan.front == 2 && s->scan.map[0] == 0x5a &&
          s->scan.map[2 * s->scan.slot_size] == 0x33,
          "N-04b the frame's final release returns the reservation; the front and both buffers' bytes are unchanged");
    pthread_cond_destroy(&s->loop_cond); pthread_mutex_destroy(&s->loop_lock);
#else
    check(false, "N-04b the frame's final release returns the reservation (no final-release boundary in this build)");
#endif
    pvg_qvt = NULL;
    /* This only tests safe refusal. Eventual latest-frame/mode publication is
     * a separate host/producer liveness contract and is not proved here. */
    destroy_state(s);
}
static unsigned attached, valid_attach;
static int test_attach_destination_fd(qmu_owned_display_frame *frame, void *bytes,
                                      size_t length, uint32_t stride, int fd, uint64_t offset)
{
    (void)frame; (void)bytes; (void)stride;
    off_t size = fd >= 0 ? lseek(fd, 0, SEEK_END) : -1;
    attached++;
    if (size > 0 && (uint64_t)size <= 64u * 1024u * 1024u && offset <= (uint64_t)size &&
        length <= (uint64_t)size - offset) valid_attach++;
    return size > 0 && offset <= (uint64_t)size && length <= (uint64_t)size - offset;
}
/* D-DISPD1-FINAL-RELEASE (ruling 1331Z item 2): the producer attaches only through the notifying entry point; this
 * double applies the same size/offset/64 MiB oracle as the _fd double above (the notification is not exercised). */
static int test_attach_destination_notify(qmu_owned_display_frame *frame, void *bytes, size_t length,
                                          uint32_t stride, int fd, uint64_t offset, const void *release)
{
    (void)release;
    return test_attach_destination_fd(frame, bytes, length, stride, fd, offset);
}
static void test_d1_limit_child(void)
{
    setenv("UVG_DISP_D1_DEST", "1", 1);
    PvgState *s = calloc(1, sizeof(*s));
    size_t bytes = (size_t)2880 * 1800 * 4;
    size_t slot = (bytes + 4095) & ~(size_t)4095;
    int whole = memfd_create("four-slot-limit-control", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (whole < 0 || ftruncate(whole, (off_t)(4 * slot))) { perror("limit control"); _exit(2); }
    int too_large = pvg_scanout_dmabuf(whole, 4 * slot);
    check(too_large < 0 && test_udmabuf_rejected > 0,
          "D-00 size-limited double refuses one four-slot udmabuf");
    if (too_large >= 0) close(too_large);
    close(whole);
    if (!s || pvg_scanout_init(s, bytes)) { perror("pvg_scanout_init large mode"); _exit(2); }
    s->fb_width = 2880; s->fb_height = 1800; s->fb_stride = 2880 * 4;
    struct pvg_qmu_vt vt = { 0 };
    vt.display_frame_attach_destination_fd = test_attach_destination_fd;
#ifdef PVG_D1_FINAL_RELEASE
    vt.display_frame_attach_destination_notify = test_attach_destination_notify;
#endif
    pvg_qvt = &vt;
    PvgFrameJob jobs[4] = { 0 };
    for (unsigned i = 0; i < 4; ++i)
        pvg_attach_scanout_destination(s, (qmu_owned_display_frame *)(uintptr_t)1, &jobs[i]);
    check(attached >= 3 && attached == valid_attach,
          "D-00b three existing destinations remain within the modeled limit");
    check(s->scan.nslots == 3,
          "D-01 the large direct-destination mode keeps the three producer slots (ruling 1055Z item 1, f2eb1fa)");
    bool three = true;
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < i; ++j) three &= jobs[i].dest_slot1 && jobs[i].dest_slot1 != jobs[j].dest_slot1;
    check(attached == 3 && valid_attach == 3 && three && jobs[0].dest_slot1 && jobs[3].dest_slot1 == 0,
          "D-02 no fourth destination: three frames get one each, the fourth gets none and is copied "
          "(ruling 1055Z item 1, f2eb1fa)");
    for (unsigned i = 0; i < 4; ++i)
        if (jobs[i].dest_slot1) pvg_scanout_unreserve(s, jobs[i].dest_slot1 - 1);
    destroy_state(s);
    _exit(failures ? 1 : 0);
}
static void test_d1_limit(void)
{
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) test_d1_limit_child();
    int status; if (waitpid(pid, &status, 0) < 0) { perror("waitpid"); exit(2); }
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
          "D-03 large mode: three direct destinations within the limit, no fourth, the fourth frame copied "
          "(ruling 1055Z item 1, f2eb1fa)");
}
int main(void)
{
    test_d1_limit();
    unsetenv("UVG_DISP_D1_DEST");
    test_recent_slots(); test_exhaustion(); test_growth(); test_reserved_growth(); test_growth_failures();
    test_terminal_release_order();
    test_no_free_producers();
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
