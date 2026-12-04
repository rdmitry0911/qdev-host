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
 */
#define _GNU_SOURCE
#include <sys/wait.h>
#include "uniq-vgpu.c"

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
    check(s->scan.nslots >= 4, "S-01 four slots support front, two fetched, and a back");
    s->scan.front = 0;
    check(pvg_get_scanout(s, &first) && first.enabled && first.offset == 0,
          "S-02 fetch first complete frame");
    s->scan.front = 1;
    check(pvg_get_scanout(s, &second) && second.enabled && second.offset == s->scan.slot_size,
          "S-03 fetch second complete frame");
    s->scan.front = 2;
    int back = pvg_scanout_back(s);
    check(back >= 0 && back != 0 && back != 1 && back != 2,
          "S-04 direct back excludes both fetched slots and current front");
    int reserve = pvg_scanout_reserve(s);
    check(reserve >= 0 && reserve != 0 && reserve != 1 && reserve != 2,
          "S-05 DISP-D1 reservation excludes both fetched slots and current front");
    if (reserve >= 0) pvg_scanout_unreserve(s, reserve);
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
    check(before.st_dev != after.st_dev || before.st_ino != after.st_ino,
          "G-03 growth switches backing identity while old frame remains held");
    int back = pvg_scanout_back(s);
    if (back >= 0) memset(pvg_scanout_buffer(s, back), 0x11, 8192);
    unsigned char byte = 0;
    check(pread(oldfd, &byte, 1, old.offset) == 1 && byte == 0x5a,
          "G-04 new-generation write cannot alter old scanned backing");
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
int main(void)
{
    unsetenv("UVG_DISP_D1_DEST");
    test_recent_slots(); test_exhaustion(); test_growth(); test_reserved_growth();
    printf("%u checks, %u failed\n", checks, failures);
    return failures ? 1 : 0;
}
