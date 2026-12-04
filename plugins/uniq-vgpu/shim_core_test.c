/*
 * shim_core_test.c - tier-1 native tests of the uniq-vgpu shim / reloadable core split (UD-1 H-A, W6a;
 * apple-virgl analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md section 4).  No GPU, no VM, no QMetal.
 *
 * Production code under test: the qdev-host binary (control socket, qdp v5 control + the "core" verb, reload, quiesce
 * bracket, DMA table), the shim uniq-vgpu.so (ops table, trampolines, core loader, orchestrator with rollback, region
 * registry, control dispatch) and, in T-HA-OUT, the production core uniq-vgpu-core.so.  Doubles (boundary, never E2E
 * evidence): the vfio-user client (this program, vfu_mini_client.h), the stub cores (stub_core.c variants) and, for
 * T-HA-OUT, a libmlapi double (mlapi_double.c, found first through LD_LIBRARY_PATH).
 *
 * Oracle: the contracts of FIX_CANDIDATE sections 2.2-2.6 and 4 (T-HA-ABI, -SCHEMA, -ROUTE, -DMA, -QUIESCE, -RB,
 * -RESIDUE, -CTL, -OUT), qdp.h v4/v5 and the UVGH container (uvg-record.h); no expectation comes from the shim.
 *
 * Usage: shim_core_test QDEV_HOST SHIM.so STUBDIR [REAL_CORE.so REAL_CORE_EXTRA.so MLAPI_DOUBLE_DIR]
 * STUBDIR holds stub_<variant>.so (see the Makefile).  Exit 0 only when every check passed.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "qdp.h"
#include "uvg-record.h"
#include "stub_core_shm.h"
#include "vfu_mini_client.h"
#include <dirent.h>
#include <elf.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>

static int failures, checks;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    printf("%s ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    fflush(stdout);
    va_end(ap);
    checks++;
    failures += !ok;
}

static double now_s(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static const char *qdev_host, *shim, *stubdir, *real_core, *real_core_extra, *mlapi_dir;
static char rundir[64];
static stub_shm *shm;

static char *stub(const char *variant)
{
    static char paths[16][512];
    static int n;
    char *p = paths[n++ % 16];

    snprintf(p, 512, "%s/stub_%s.so", stubdir, variant);
    return p;
}

/* ------------------------------------------------------------------------------------------------ host */
typedef struct Host {
    pid_t pid;
    char sock[96], ctl[96], log[160];
} Host;

static const char *host_extra[4];   /* extra qdev-host args of the next host_start (NULL-terminated) */
static const char *host_env[4];     /* extra "K=V" environment of the next host_start (NULL-terminated) */
static const char *host_cwd;        /* the working directory of the next host_start (NULL: the test's) */

static void host_start(Host *h, const char *name, const char *plugin_args, const char *ld_path)
{
    snprintf(h->sock, sizeof(h->sock), "%s/%s.vfu", rundir, name);
    snprintf(h->ctl, sizeof(h->ctl), "%s/%s.ctl", rundir, name);
    snprintf(h->log, sizeof(h->log), "%s/%s.log", rundir, name);
    unlink(h->sock);
    unlink(h->ctl);
    h->pid = fork();
    if (h->pid == 0) {
        int fd = open(h->log, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        char shmpath[128];

        dup2(fd, 1);
        dup2(fd, 2);
        snprintf(shmpath, sizeof(shmpath), "%s/stub.shm", rundir);
        setenv("UVG_STUB_SHM", shmpath, 1);
        if (ld_path) {
            setenv("LD_LIBRARY_PATH", ld_path, 1);
        }
        for (int i = 0; i < 4 && host_env[i]; i++) {
            putenv((char *)host_env[i]);
        }
        if (host_cwd && chdir(host_cwd) != 0) {
            _exit(126);
        }
        {
            const char *argv[16] = { qdev_host, "--plugin", shim, "--plugin-args", plugin_args, "--socket", h->sock,
                                     "--control", h->ctl, "-v" };
            int n = 10;

            for (int i = 0; i < 4 && host_extra[i]; i++) {
                argv[n++] = host_extra[i];
            }
            argv[n] = NULL;
            execv(qdev_host, (char *const *)argv);
        }
        _exit(127);
    }
    for (int i = 0; i < 200; i++) {
        struct stat st;
        int status;

        if (stat(h->sock, &st) == 0 && stat(h->ctl, &st) == 0) {
            return;
        }
        if (waitpid(h->pid, &status, WNOHANG) == h->pid) {
            h->pid = 0;
            return;
        }
        usleep(50 * 1000);
    }
}

static int host_stop(Host *h)
{
    int status = -1;

    if (h->pid <= 0) {
        return -1;
    }
    kill(h->pid, SIGTERM);
    for (int i = 0; i < 200; i++) {
        if (waitpid(h->pid, &status, WNOHANG) == h->pid) {
            h->pid = 0;
            return status;
        }
        usleep(50 * 1000);
    }
    kill(h->pid, SIGKILL);
    waitpid(h->pid, &status, 0);
    h->pid = 0;
    return status;
}

static bool host_alive(Host *h)
{
    int status;

    return h->pid > 0 && waitpid(h->pid, &status, WNOHANG) == 0;
}

static bool log_has(Host *h, const char *needle)
{
    FILE *f = fopen(h->log, "r");
    char line[8192];
    bool found = false;

    if (!f) {
        return false;
    }
    while (!found && fgets(line, sizeof(line), f)) {
        found = strstr(line, needle) != NULL;
    }
    fclose(f);
    return found;
}

static int log_count(Host *h, const char *needle)
{
    FILE *f = fopen(h->log, "r");
    char line[8192];
    int n = 0;

    if (!f) {
        return 0;
    }
    while (fgets(line, sizeof(line), f)) {
        n += strstr(line, needle) != NULL;
    }
    fclose(f);
    return n;
}

/* Count complete host-log lines containing every supplied fragment. */
static int log_count_all(Host *h, const char *a, const char *b, const char *c)
{
    FILE *f = fopen(h->log, "r");
    char line[8192];
    int n = 0;

    if (!f) return 0;
    while (fgets(line, sizeof(line), f))
        n += strstr(line, a) && strstr(line, b) && strstr(line, c);
    fclose(f);
    return n;
}

/* Host callbacks and the shim sink share this file after the logger switch.
 * Count only complete lines from the named source, with the expected text. */
static int log_count_source(Host *h, const char *prefix, const char *needle)
{
    FILE *f = fopen(h->log, "r");
    char line[8192];
    size_t n = strlen(prefix);
    int count = 0;

    if (!f) return 0;
    while (fgets(line, sizeof(line), f))
        if (!strncmp(line, prefix, n) && strchr(line, '\n') && strstr(line + n, needle)) count++;
    fclose(f);
    return count;
}

/* ------------------------------------------------------------------------------------------------ control socket */
static int ctl_open(Host *h)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);

    snprintf(a.sun_path, sizeof(a.sun_path), "%s", h->ctl);
    if (connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void ctl_send(int fd, const char *text)
{
    size_t n = strlen(text);

    if (write(fd, text, n) != (ssize_t)n) {
        perror("ctl write");
    }
}

/* one reply line (without the newline) within timeout_ms; false on timeout or EOF */
static bool ctl_read_line(int fd, char *out, size_t max, int timeout_ms)
{
    size_t n = 0;
    double end = now_s() + timeout_ms / 1000.0;

    out[0] = '\0';
    for (;;) {
        struct pollfd p = { .fd = fd, .events = POLLIN };
        int left = (int)((end - now_s()) * 1000);
        char c;

        if (left <= 0 || poll(&p, 1, left) <= 0) {
            return false;
        }
        if (read(fd, &c, 1) != 1) {
            return false;
        }
        if (c == '\n') {
            out[n] = '\0';
            return true;
        }
        if (n + 1 < max) {
            out[n++] = c;
        }
    }
}

static char reply[16384];
static const char *ctl(Host *h, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static const char *ctl(Host *h, const char *fmt, ...)
{
    char cmd[2048];
    va_list ap;
    int fd = ctl_open(h);

    va_start(ap, fmt);
    vsnprintf(cmd, sizeof(cmd) - 1, fmt, ap);
    va_end(ap);
    strcat(cmd, "\n");
    reply[0] = '\0';
    if (fd < 0) {
        snprintf(reply, sizeof(reply), "(no control socket)");
        return reply;
    }
    ctl_send(fd, cmd);
    if (!ctl_read_line(fd, reply, sizeof(reply), 30000)) {
        snprintf(reply + strlen(reply), sizeof(reply) - strlen(reply), "(timeout)");
    }
    close(fd);
    return reply;
}

static bool starts(const char *s, const char *prefix)
{
    return !strncmp(s, prefix, strlen(prefix));
}

/* the unsigned value of "key=" in a reply line (UINT64_MAX when absent) */
static uint64_t kv_u64(const char *line, const char *key)
{
    const char *p = line;
    size_t kl = strlen(key);

    while ((p = strstr(p, key))) {
        if ((p == line || p[-1] == ' ') && p[kl] == '=') {
            return strtoull(p + kl + 1, NULL, 0);
        }
        p += kl;
    }
    return UINT64_MAX;
}

/* needle appears in the host log after the first line containing marker */
static bool log_after(Host *h, const char *marker, const char *needle)
{
    FILE *f = fopen(h->log, "r");
    char line[4096];
    bool seen = false, found = false;

    if (!f) {
        return false;
    }
    while (fgets(line, sizeof(line), f)) {
        if (!seen) {
            seen = strstr(line, marker) != NULL;
        } else if (strstr(line, needle)) {
            found = true;
            break;
        }
    }
    fclose(f);
    return found;
}

/* After the LAST line containing `marker`: `first` appears (and then `then`, when given, on a later line), and `absent`
 * (when given) appears on no line between the marker and `first`. */
static bool log_seq(Host *h, const char *marker, const char *absent, const char *first, const char *then)
{
    FILE *f = fopen(h->log, "r");
    char line[4096];
    long last = -1, n = 0;
    int state = 0;

    if (!f) {
        return false;
    }
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, marker)) {
            last = n;
        }
        n++;
    }
    if (last < 0) {
        fclose(f);
        return false;
    }
    rewind(f);
    for (n = 0; fgets(line, sizeof(line), f); n++) {
        if (n <= last) {
            continue;
        }
        if (state == 0) {
            if (strstr(line, first)) {
                state = then ? 1 : 2;
            } else if (absent && strstr(line, absent)) {
                break;
            }
        } else if (state == 1 && strstr(line, then)) {
            state = 2;
        }
        if (state == 2) {
            break;
        }
    }
    fclose(f);
    return state == 2;
}

/* wait up to ms for a log line */
static bool log_wait(Host *h, const char *needle, int ms)
{
    for (int i = 0; i < ms / 50; i++) {
        if (log_has(h, needle)) {
            return true;
        }
        usleep(50 * 1000);
    }
    return log_has(h, needle);
}

/* a mapping of the process whose path is exactly `path` (no suffix) */
static bool maps_path_exact(pid_t pid, const char *path)
{
    char mp[64], line[4096];
    FILE *f;
    bool hit = false;
    size_t pl = strlen(path);

    snprintf(mp, sizeof(mp), "/proc/%d/maps", (int)pid);
    f = fopen(mp, "r");
    if (!f) {
        return false;
    }
    while (fgets(line, sizeof(line), f)) {
        char *p = strchr(line, '/');
        size_t l;

        if (!p) {
            continue;
        }
        l = strcspn(p, "\n");
        if (l == pl && !strncmp(p, path, pl)) {
            hit = true;
        }
    }
    fclose(f);
    return hit;
}

/* wait up to ms for the host process to end; its wait status, or -1 if it is still running */
static int host_wait_exit(Host *h, int ms)
{
    int status;

    for (int i = 0; i < ms / 50; i++) {
        if (waitpid(h->pid, &status, WNOHANG) == h->pid) {
            h->pid = 0;
            return status;
        }
        usleep(50 * 1000);
    }
    return -1;
}

/* Stop waiting as soon as a lost-client retry loop is evident. */
static int host_wait_exit_or_quiesce_loop(Host *h)
{
    int status;

    for (int i = 0; i < 100; i++) {
        if (waitpid(h->pid, &status, WNOHANG) == h->pid) {
            h->pid = 0;
            return status;
        }
        if (log_count(h, "plugin refused to quiesce:") > 20) return -1;
        usleep(10 * 1000);
    }
    return -1;
}

/* a one-shot fault for the next pass through POINT (UVG_TEST_FAULT_DIR = rundir/faults) */
static void arm_fault(const char *point)
{
    char path[256];
    int fd;

    snprintf(path, sizeof(path), "%s/faults/%s", rundir, point);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd >= 0) {
        close(fd);
    }
}

static bool fault_consumed(const char *point)
{
    char path[256];
    struct stat st;

    snprintf(path, sizeof(path), "%s/faults/%s", rundir, point);
    return stat(path, &st) != 0;
}

/* whole-file contents equal */
static bool file_is(const char *path, const char *content)
{
    char buf[256];
    FILE *f = fopen(path, "r");
    size_t n;

    if (!f) {
        return false;
    }
    n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    return !strcmp(buf, content);
}

static void file_put(const char *path, const char *content)
{
    FILE *f = fopen(path, "w");

    if (f) {
        fputs(content, f);
        fclose(f);
    }
}

/* ------------------------------------------------------------------------------------------------ vfio-user client */
static void wr32(int region, uint64_t off, uint32_t v)
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 8];
    struct vfio_user_region_access *a = (void *)buf;

    a->offset = off;
    a->region = (uint32_t)region;
    a->count = 4;
    memcpy(a->data, &v, 4);
    if (xfer(VFIO_USER_REGION_WRITE, buf, sizeof(*a) + 4, NULL, 0, buf, sizeof(buf)) < 0) {
        fprintf(stderr, "client: write: %s\n", strerror(errno));
        exit(2);
    }
}

static int dma_map_fd(uint64_t iova, uint64_t size, int fd, uint64_t offset)
{
    struct vfio_user_dma_map dm = { .argsz = sizeof(dm),
                                    .flags = VFIO_USER_F_DMA_REGION_READ | VFIO_USER_F_DMA_REGION_WRITE,
                                    .offset = offset, .addr = iova, .size = size };

    return xfer(VFIO_USER_DMA_MAP, &dm, sizeof(dm), fd >= 0 ? &fd : NULL, fd >= 0 ? 1 : 0, NULL, 0);
}

static int dma_unmap(uint64_t iova, uint64_t size)
{
    struct vfio_user_dma_unmap du = { .argsz = sizeof(du), .addr = iova, .size = size };

    return xfer(VFIO_USER_DMA_UNMAP, &du, sizeof(du), NULL, 0, &du, sizeof(du));
}

static void client_connect(Host *h)
{
    vfu_mini_connect(h->sock);
}

static void client_close(void)
{
    if (sock >= 0) {
        close(sock);
        sock = -1;
    }
}

static uint32_t bar0(uint64_t off)
{
    return rd(VFU_PCI_DEV_BAR0_REGION_IDX, off, 4);
}

/* ------------------------------------------------------------------------------------------------ stub slots */
static stub_slot *slot_of(uint32_t bar0_value)
{
    uint32_t n = bar0_value & 0xffff;

    if ((bar0_value & 0xffff0000u) != 0xC0DE0000u || n >= STUB_MAX_SLOTS) {
        return NULL;
    }
    return &shm->slot[n];
}

static stub_slot *last_slot(void)
{
    uint32_t n = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);

    return n ? &shm->slot[n - 1] : NULL;
}

/* the counters a retired core must not see move */
typedef struct Calls {
    uint64_t bar0, intx, reset, quiesce, resume, dma_reg, dma_unreg, scanout, cursor, ui_info, swap, reload_backend,
             report, control, export_calls, create;
} Calls;

static Calls calls_of(const stub_slot *s)
{
    Calls c = { s->bar0, s->intx, s->reset, s->quiesce, s->resume, s->dma_reg, s->dma_unreg, s->scanout, s->cursor,
                s->ui_info, s->swap, s->reload_backend, s->report, s->control, s->export_calls, s->create };
    return c;
}

/* ------------------------------------------------------------------------------------------------ /proc */
static int count_dir(const char *path)
{
    DIR *d = opendir(path);
    struct dirent *e;
    int n = 0;

    if (!d) {
        return -1;
    }
    while ((e = readdir(d))) {
        n += e->d_name[0] != '.';
    }
    closedir(d);
    return n;
}

static int threads_of(pid_t pid)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/task", (int)pid);
    return count_dir(p);
}

static int threads_named(pid_t pid, const char *name)
{
    char p[96], comm[64];
    DIR *d;
    struct dirent *e;
    int n = 0;

    snprintf(p, sizeof(p), "/proc/%d/task", (int)pid);
    d = opendir(p);
    if (!d) {
        return -1;
    }
    while ((e = readdir(d))) {
        FILE *f;

        if (e->d_name[0] == '.') {
            continue;
        }
        snprintf(p, sizeof(p), "/proc/%d/task/%.32s/comm", (int)pid, e->d_name);
        f = fopen(p, "r");
        if (f && fgets(comm, sizeof(comm), f) && !strncmp(comm, name, strlen(name))) {
            n++;
        }
        if (f) {
            fclose(f);
        }
    }
    closedir(d);
    return n;
}

static int fds_of(pid_t pid)
{
    char p[64];

    snprintf(p, sizeof(p), "/proc/%d/fd", (int)pid);
    return count_dir(p);
}

/* distinct mapped files whose name contains needle */
static int maps_with(pid_t pid, const char *needle)
{
    char p[64], line[1024], seen[64][256];
    int n = 0;
    FILE *f;

    snprintf(p, sizeof(p), "/proc/%d/maps", (int)pid);
    f = fopen(p, "r");
    if (!f) {
        return -1;
    }
    while (fgets(line, sizeof(line), f)) {
        char *path = strchr(line, '/');
        bool dup = false;

        if (!path || !strstr(path, needle)) {
            continue;
        }
        path[strcspn(path, "\n")] = '\0';
        for (int i = 0; i < n; i++) {
            dup |= !strcmp(seen[i], path);
        }
        if (!dup && n < 64) {
            snprintf(seen[n++], sizeof(seen[0]), "%s", path);
        }
    }
    fclose(f);
    return n;
}

/* ================================================================================================ S0 codec */
static void test_codec(void)
{
    uvg_wbuf w;
    uint8_t *rec = NULL;
    size_t len = 0, body = 0, off = 0;
    char why[256];
    uvg_tag_view t;
    uvg_fields f;
    char s[32];

    printf("== S0 UVGH container (uvg-record.c)\n");
    check(uvg_crc32("123456789", 9) == 0xCBF43926u, "S0.1 crc32 IEEE check value 0xCBF43926 (0x%08x)",
          uvg_crc32("123456789", 9));
    uvg_w_init(&w);
    uvg_w_begin(&w, 1u | UVG_TAG_MUST_UNDERSTAND);
    uvg_p_u64(&w, 0x1122334455667788ull);
    uvg_p_str(&w, "hello");
    uvg_w_end(&w);
    uvg_w_tag(&w, 0x70, "abc", 3);
    {
        int fr = uvg_w_finish(&w, &rec, &len);

        /* tag 1: 8 header + 17 payload -> 32; tag 0x70: 8 + 3 -> 16; footer 16 */
        check(fr == 0 && len == 32 + 16 + UVGH_FOOTER_LEN, "S0.2 writer: two tags padded to 8, footer (%zu bytes)", len);
    }
    check(uvg_r_check(rec, len, &body, why, sizeof(why)) == 0 && body == len - UVGH_FOOTER_LEN,
          "S0.3 reader accepts its own record");
    check(uvg_r_next(rec, body, &off, &t) == 1 && t.tag == (1u | UVG_TAG_MUST_UNDERSTAND), "S0.4 first entry MU tag 1");
    uvg_f_init(&f, &t);
    check(uvg_f_u64(&f, 0) == 0x1122334455667788ull && uvg_f_str(&f, s, sizeof(s)) && !strcmp(s, "hello") &&
          uvg_f_u64(&f, 77) == 77 && !f.bad, "S0.5 fields read back; a field past the end reads as absent");
    check(uvg_r_next(rec, body, &off, &t) == 1 && t.tag == 0x70 && t.len == 3 && uvg_r_next(rec, body, &off, &t) == 0,
          "S0.6 second entry optional tag 0x70, then the end");
    rec[3] ^= 0x01;
    check(uvg_r_check(rec, len, &body, why, sizeof(why)) == -EPROTO && strstr(why, "CRC"),
          "S0.7 a flipped body bit is refused (%s)", why);
    rec[3] ^= 0x01;
    rec[len - UVGH_FOOTER_LEN + 4] = 2;
    check(uvg_r_check(rec, len, &body, why, sizeof(why)) == -EPROTO && strstr(why, "version"),
          "S0.8 another container version is refused (%s)", why);
    rec[len - UVGH_FOOTER_LEN + 4] = 1;
    check(uvg_r_check(rec, len - 1, &body, why, sizeof(why)) == -EPROTO, "S0.9 a truncated container is refused (%s)",
          why);
    uvg_r_check(rec, len, &body, why, sizeof(why));
    check(uvg_r_unique(rec, body, why, sizeof(why)) == 0, "S0.10 every tag id once: unique");
    off = 0;
    uvg_r_next(rec, body, &off, &t);
    uvg_f_init(&f, &t);
    (void)uvg_f_req_u64(&f);
    (void)uvg_f_req_str(&f, s, sizeof(s));
    check(uvg_f_ok(&f), "S0.11 the two v1 fields of tag 1 read as required: ok");
    (void)uvg_f_u64(&f, 5);
    check(uvg_f_ok(&f), "S0.12 an absent field read with a versioned default leaves the payload ok");
    (void)uvg_f_req_u64(&f);
    check(f.missing && !uvg_f_ok(&f), "S0.13 an absent REQUIRED field marks the payload incomplete");
    free(rec);
    /* a well-framed container whose tag 1 appears twice, and one whose required payload is short */
    uvg_w_init(&w);
    uvg_w_begin(&w, 1u | UVG_TAG_MUST_UNDERSTAND);
    uvg_p_u64(&w, 1);
    uvg_w_end(&w);
    uvg_w_begin(&w, 1u | UVG_TAG_MUST_UNDERSTAND);
    uvg_p_u64(&w, 2);
    uvg_w_end(&w);
    uvg_w_tag(&w, 2u | UVG_TAG_MUST_UNDERSTAND, "\x07\x00\x00", 3);   /* a u64 field cut to 3 bytes */
    uvg_w_finish(&w, &rec, &len);
    check(uvg_r_check(rec, len, &body, why, sizeof(why)) == 0, "S0.14 the container itself is valid (CRC, framing)");
    check(uvg_r_unique(rec, body, why, sizeof(why)) == -EPROTO && strstr(why, "more than once"),
          "S0.15 a repeated tag id is refused: %s", why);
    check(uvg_r_find(rec, body, 2, &t), "S0.16 tag 2 found");
    uvg_f_init(&f, &t);
    (void)uvg_f_req_u64(&f);
    check(f.bad && !uvg_f_ok(&f), "S0.17 a field cut short marks the payload bad");
    free(rec);
}

/* ================================================================================================ stub scenarios */
static void test_boot_route_dma_quiesce(void)
{
    Host h = { 0 };
    char args[600];
    int em = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    int mem1 = memfd_create("guest-ram-1", MFD_CLOEXEC), mem2 = memfd_create("guest-ram-2", MFD_CLOEXEC);
    uint8_t cfg[256];
    stub_slot *a, *b;
    Calls a_after;
    uint64_t maps0, unmaps0;
    char stats[2048];

    printf("== S1 boot through the shim (stub A), T-HA-ROUTE, T-HA-DMA, T-HA-QUIESCE\n");
    ftruncate(mem1, 8 << 20);
    ftruncate(mem2, 1 << 20);
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "route", args, NULL);
    check(host_alive(&h), "S1.1 qdev-host up with the shim and core=stub A");
    if (!host_alive(&h)) {
        return;
    }
    check(starts(ctl(&h, "abi"), "ok envelope=pvg-envelope-1 plugin=uniq-vgpu") && strstr(reply, "qdp_abi=5"),
          "S1.2 abi: the shim's envelope (the core's) and qdp ABI 5: %s", reply);
    check(starts(ctl(&h, "core ident"), "ok id=A"), "S1.3 control passthrough reaches stub A: %s", reply);
    check(starts(ctl(&h, "core abi"), "ok shim_abi=1.0") && strstr(reply, "core_abi=1.") &&
          strstr(reply, "envelope=pvg-envelope-1"), "S1.4 the shim answers 'abi' itself: %s", reply);

    client_connect(&h);
    rd_cfg(cfg);
    check(cfg[0] == 0x6b && cfg[1] == 0x10 && cfg[2] == 0xee && cfg[3] == 0xee && cfg[0x0b] == 0x03 &&
          cfg[0x0a] == 0x80 && vfu_mini_has_cap(cfg, 0x05) && cfg[0x3d] == 1,
          "S1.5 guest PCI shape through the shim: 106b:eeee class 03.80, MSI capability, INTA#");
    a = slot_of(bar0(0));
    check(a && !strcmp(a->id, "A"), "S1.6 BAR0 goes through the shim trampoline to stub A (0x%08x)", bar0(0));
    if (!a) {
        host_stop(&h);
        client_close();
        return;
    }
    check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, em) == 0, "S1.7 client enables MSI (SET_IRQS eventfd)");
    wr32(VFU_PCI_DEV_BAR0_REGION_IDX, 0x10, 1);
    check(take(em) == 1, "S1.8 a device raise of stub A reaches the client as one MSI");
    check(dma_map_fd(0x100000, 4 << 20, mem1, 0x100000) == 0 && dma_map_fd(0x40000000, 2 << 20, mem1, 0x600000) == 0 &&
          dma_map_fd(0x80000000, 1 << 20, mem2, 0) == 0 && dma_unmap(0x40000000, 2 << 20) == 0,
          "S1.9 client maps three guest RAM regions and unmaps the second");
    check(a->dma_reg == 3 && a->dma_unreg == 1, "S1.10 stub A saw 3 registers and 1 unregister (%llu/%llu)",
          (unsigned long long)a->dma_reg, (unsigned long long)a->dma_unreg);

    check(starts(ctl(&h, "core pend-irq-at-export"), "ok armed"), "S1.11 stub A will hold one IRQ latched at export");
    snprintf(stats, sizeof(stats), "%s", ctl(&h, "stats"));
    maps0 = strstr(stats, "dma_maps=") ? strtoull(strstr(stats, "dma_maps=") + 9, NULL, 10) : 0;
    unmaps0 = strstr(stats, "dma_unmaps=") ? strtoull(strstr(stats, "dma_unmaps=") + 11, NULL, 10) : 0;

    check(starts(ctl(&h, "reload core:%s --vm-paused", stub("B")), "ok reloaded core:"),
          "S1.12 reload core:stub B under the attached client (--vm-paused): %s", reply);
    b = slot_of(bar0(0));
    check(b && !strcmp(b->id, "B") && !strcmp(b->from, "A"), "S1.13 BAR0 now reaches stub B, created from A's record");
    if (!b) {
        host_stop(&h);
        client_close();
        return;
    }
    check(take(em) == 1, "S1.14 T-HA-QUIESCE: the IRQ latched by A is delivered exactly once, by B's resume");
    check(take(em) == 0, "S1.15 T-HA-QUIESCE: no second delivery");
    check(b->created_quiesced == 1, "S1.16 T-HA-QUIESCE: B was created quiesced (svc->quiesced())");
    snprintf(stats, sizeof(stats), "%s", ctl(&h, "stats"));
    check(strstr(stats, "dma_maps=") && strtoull(strstr(stats, "dma_maps=") + 9, NULL, 10) == maps0 &&
          strtoull(strstr(stats, "dma_unmaps=") + 11, NULL, 10) == unmaps0,
          "S1.17 T-HA-DMA: no client DMA_MAP/UNMAP during the reload (maps %llu unmaps %llu)",
          (unsigned long long)maps0, (unsigned long long)unmaps0);
    {
        struct stat s1, s2;
        char want[512];

        fstat(mem1, &s1);
        fstat(mem2, &s2);
        snprintf(want, sizeof(want), "100000:400000:%llx:%llx:100000:3;80000000:100000:%llx:%llx:0:3;",
                 (unsigned long long)s1.st_dev, (unsigned long long)s1.st_ino, (unsigned long long)s2.st_dev,
                 (unsigned long long)s2.st_ino);
        check(b->replayed == 2 && !strcmp(b->replay, want),
              "S1.18 T-HA-DMA: B got the host's 2 live regions (iova, len, fd dev:ino, fd_offset, prot), not the "
              "unregistered one: %s", b->replay);
    }
    check(a->export_calls == 1 && a->records_made == 1 && a->records_freed == 1 && a->foreign_free == 0 &&
          b->foreign_free == 0, "S1.19 T-HA-RB/allocator: A exported once, its record freed by A");
    check(a->unloaded == 1, "S1.20 the retired stub A was dlclosed (retire 0)");
    check(b->scan_ino == a->scan_ino && bar0(4) == (uint32_t)a->scan_ino,
          "S1.21 the scanout memfd crossed the reload (inode %llu)", (unsigned long long)a->scan_ino);

    /* T-HA-ROUTE: every op now reaches only B */
    a_after = calls_of(a);
    {
        Calls b0 = calls_of(b);
        int ei = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

        (void)bar0(0);
        wr32(VFU_PCI_DEV_BAR0_REGION_IDX, 0x20, 5);
        check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1) == 0 && TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, ei) == 0 && MASK() == 0 &&
              UNMASK() == 0, "S1.22 client switches to INTx and sends MASK/UNMASK");
        check(dma_map_fd(0x40000000, 2 << 20, mem1, 0x600000) == 0 && dma_unmap(0x40000000, 2 << 20) == 0,
              "S1.23 client maps and unmaps a region after the reload");
        check(xfer(VFIO_USER_DEVICE_RESET, NULL, 0, NULL, 0, NULL, 0) == 0, "S1.24 client device reset");
        check(starts(ctl(&h, "uiinfo 800 600"), "ok"), "S1.25 uiinfo: %s", reply);
        check(starts(ctl(&h, "core frame"), "ok frame"), "S1.26 core frame (frame_ready -> get_scanout)");
        check(starts(ctl(&h, "core cursor"), "ok cursor"), "S1.27 core cursor (cursor_changed -> get_cursor)");
        check(starts(ctl(&h, "swap A"), "ok swapped"), "S1.28 swap: %s", reply);
        check(starts(ctl(&h, "reload /x/libmlapi-next.so --vm-paused"), "ok reloaded /x/libmlapi-next.so"),
              "S1.29 a plain reload PATH is still the libmlapi reload of the active core: %s", reply);
        check(starts(ctl(&h, "backend"), "ok ") && strstr(reply, "path=stub-B") && strstr(reply, " core=") &&
              strstr(reply, " core_reloads=1"), "S1.30 backend: the core's report + core=/core_reloads=: %s", reply);
        usleep(200 * 1000);   /* the host fetches scanout/cursor on its main loop after the notifications */
        Calls b1 = calls_of(b);
        check(b1.bar0 > b0.bar0 && b1.intx >= b0.intx + 2 && b1.dma_reg == b0.dma_reg + 1 &&
              b1.dma_unreg == b0.dma_unreg + 1 && b1.reset == b0.reset + 1 && b1.quiesce > b0.quiesce &&
              b1.resume > b0.resume && b1.ui_info == b0.ui_info + 1 && b1.scanout > b0.scanout &&
              b1.cursor > b0.cursor && b1.swap == b0.swap + 1 && b1.reload_backend == b0.reload_backend + 1 &&
              b1.report > b0.report && b1.control > b0.control,
              "S1.31 T-HA-ROUTE: BAR0, INTx MASK/UNMASK, dma_*, reset, quiesce/resume, ui_info, get_scanout, "
              "get_cursor, swap, libmlapi reload, backend_report and control all reached B");
        Calls a_now = calls_of(a);
        check(!memcmp(&a_after, &a_now, sizeof(Calls)), "S1.32 T-HA-ROUTE: the retired core got 0 calls");
        close(ei);
    }
    client_close();
    usleep(300 * 1000);
    host_stop(&h);
    close(em);
    close(mem1);
    close(mem2);
}

/* copy SRC to DST and break one ELF header field (kind: phent = e_phentsize 0x20, phoff = e_phoff past the end with
 * wrap-around, dynsz = PT_DYNAMIC 8 bytes (no DT_NULL), soname = DT_SONAME past DT_STRSZ); 0 or -1 */
static int make_bad_elf(const char *src, const char *dst, const char *kind)
{
    int fd = open(src, O_RDONLY);
    struct stat st;
    unsigned char *b;
    Elf64_Ehdr *eh;
    Elf64_Phdr *ph;
    int rc = -1;

    if (fd < 0 || fstat(fd, &st) != 0) {
        return -1;
    }
    b = malloc((size_t)st.st_size);
    if (read(fd, b, (size_t)st.st_size) != st.st_size) {
        goto out;
    }
    eh = (Elf64_Ehdr *)b;
    ph = (Elf64_Phdr *)(b + eh->e_phoff);
    if (!strcmp(kind, "phent")) {
        eh->e_phentsize = 0x20;
    } else if (!strcmp(kind, "phoff")) {
        eh->e_phoff = UINT64_MAX - 0x10;
    } else {
        for (int i = 0; i < eh->e_phnum; i++) {
            if (ph[i].p_type != PT_DYNAMIC) {
                continue;
            }
            if (!strcmp(kind, "dynsz")) {
                ph[i].p_filesz = 8;
            } else {
                Elf64_Dyn *d = (Elf64_Dyn *)(b + ph[i].p_offset);
                uint64_t strsz = 0;

                for (size_t k = 0; d[k].d_tag != DT_NULL; k++) {
                    if (d[k].d_tag == DT_STRSZ) {
                        strsz = d[k].d_un.d_val;
                    }
                }
                for (size_t k = 0; d[k].d_tag != DT_NULL; k++) {
                    if (d[k].d_tag == DT_SONAME) {
                        d[k].d_un.d_val = strsz + 64;
                    }
                }
            }
        }
    }
    close(fd);
    fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, 0755);
    rc = fd >= 0 && write(fd, b, (size_t)st.st_size) == st.st_size ? 0 : -1;
out:
    free(b);
    if (fd >= 0) {
        close(fd);
    }
    return rc;
}

static int copy_file(const char *src, const char *dst)
{
    char cmd[1200];

    snprintf(cmd, sizeof(cmd), "cp '%s' '%s'", src, dst);
    return system(cmd);
}

static void test_abi_refusals(void)
{
    Host h = { 0 };
    char args[600];
    stub_slot *a;
    const char *bad[][2] = {
        { "badmajor", "major" }, { "small", "size" }, { "nosym", "uvg_core_v1" }, { "env", "envelope" },
        { "statictls", "static TLS" }, { "nodelete", "NODELETE" }, { "noop", "mandatory op retire" },
    };

    printf("== S2 T-HA-ABI: refused cores never touch the running one\n");
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "abi", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S2.0 qdev-host up");
        return;
    }
    client_connect(&h);
    a = slot_of(bar0(0));
    check(a != NULL, "S2.1 stub A serves");
    if (!a) {
        host_stop(&h);
        client_close();
        return;
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        ctl(&h, "reload core:%s --vm-paused", stub(bad[i][0]));
        check(starts(reply, "err reload") && strstr(reply, bad[i][1]), "S2.%zu %s core refused: %s", i + 2, bad[i][0],
              reply);
    }
    ctl(&h, "reload core:/nonexistent-uvg/uniq-vgpu-core.so --vm-paused");
    check(starts(reply, "err reload") && strstr(reply, "No such file"), "S2.7 a missing core file is refused: %s", reply);
    {
        /* hand-made malformed ELF headers of a real core file: refused by the loader's own checks, before loading */
        const char *kind[] = { "phent", "phoff", "dynsz", "soname" };

        for (size_t i = 0; i < sizeof(kind) / sizeof(kind[0]); i++) {
            char bad_core[256];

            snprintf(bad_core, sizeof(bad_core), "%s/bad-%s.so", rundir, kind[i]);
            if (make_bad_elf(stub("B"), bad_core, kind[i]) != 0) {
                check(false, "S2.7%c could not craft %s", (char)('a' + i), kind[i]);
                continue;
            }
            ctl(&h, "reload core:%s --vm-paused", bad_core);
            check(starts(reply, "err reload") && strstr(reply, "malformed ELF"),
                  "S2.7%c a core with a malformed ELF (%s) is refused by the loader: %.240s", (char)('a' + i), kind[i],
                  reply);
        }
    }
    check(a->export_calls == 0 && a->describe == 0, "S2.8 export was never called on the running core (describe %llu)",
          (unsigned long long)a->describe);
    check(slot_of(bar0(0)) == a, "S2.9 stub A still serves BAR0 after the refusals");
    check(starts(ctl(&h, "core status"), "ok core=") && strstr(reply, "last_core_error="),
          "S2.10 status names the last refusal: %.300s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* T-HA-ABI isolation: every core load writes a PRIVATE sibling file (no other process's or earlier file is ever
 * truncated, overwritten or unlinked), and two qdev-host processes reloading one donor path at once do not interfere. */
static void test_loader_isolation(void)
{
    Host x = { 0 }, y = { 0 };
    char args[600], iso[160], donor[256], s1[300], s2[300], line[1024];
    int okx = 0, oky = 0, cx, cy;
    const int n = 12;

    printf("== S2b T-HA-ABI: a private file per core load; two processes share one donor path\n");
    snprintf(iso, sizeof(iso), "%s/iso", rundir);
    mkdir(iso, 0700);
    snprintf(donor, sizeof(donor), "%s/core.so", iso);
    copy_file(stub("B"), donor);
    snprintf(s1, sizeof(s1), "%s.uvgc000001", donor);
    snprintf(s2, sizeof(s2), "%s.uvgc000002", donor);
    file_put(s1, "OTHER-PROCESS-1");
    file_put(s2, "OTHER-PROCESS-2");
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&x, "isox", args, NULL);
    host_start(&y, "isoy", args, NULL);
    if (!host_alive(&x) || !host_alive(&y)) {
        check(false, "S2b.0 two qdev-hosts up");
        host_stop(&x);
        host_stop(&y);
        return;
    }
    check(starts(ctl(&x, "reload core:%s", donor), "ok reloaded") &&
          starts(ctl(&x, "reload core:%s", donor), "ok reloaded"), "S2b.1 two reloads of the donor: %s", reply);
    check(file_is(s1, "OTHER-PROCESS-1") && file_is(s2, "OTHER-PROCESS-2"),
          "S2b.2 files beside the donor that another process may be writing are never truncated or unlinked");
    cx = ctl_open(&x);
    cy = ctl_open(&y);
    {
        char batch[8192] = "";

        for (int i = 0; i < n; i++) {
            snprintf(batch + strlen(batch), sizeof(batch) - strlen(batch), "reload core:%s\n", donor);
        }
        ctl_send(cx, batch);
        ctl_send(cy, batch);
    }
    for (int i = 0; i < n; i++) {
        okx += ctl_read_line(cx, line, sizeof(line), 30000) && starts(line, "ok reloaded");
        oky += ctl_read_line(cy, line, sizeof(line), 30000) && starts(line, "ok reloaded");
    }
    close(cx);
    close(cy);
    check(okx == n && oky == n, "S2b.3 two processes reload the same donor path %d times each at once: %d + %d ok", n,
          okx, oky);
    check(count_dir(iso) == 3 && file_is(s1, "OTHER-PROCESS-1") && file_is(s2, "OTHER-PROCESS-2"),
          "S2b.4 no copy is left and no foreign file touched (%d entries beside the donor, 3 expected)", count_dir(iso));
    check(host_alive(&x) && host_alive(&y), "S2b.5 both processes alive");
    host_stop(&x);
    host_stop(&y);
}

/* T-HA-ABI: the admission is bound to the bytes loaded.  The boot core too is loaded from a private image of one read
 * of the donor (never from the donor path); a donor replaced between loads is judged on the bytes then read. */
static void test_loader_snapshot(void)
{
    Host h = { 0 };
    char args[600], dir[160], donor[256], tmp[300];

    printf("== S2c T-HA-ABI: admission bound to the loaded bytes; the boot core from a private image\n");
    snprintf(dir, sizeof(dir), "%s/snap", rundir);
    mkdir(dir, 0700);
    snprintf(donor, sizeof(donor), "%s/core.so", dir);
    snprintf(tmp, sizeof(tmp), "%s/.next.so", dir);
    copy_file(stub("B"), donor);
    snprintf(args, sizeof(args), "core=%s", donor);
    host_start(&h, "snap", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S2c.0 qdev-host up");
        return;
    }
    check(!maps_path_exact(h.pid, donor) && maps_with(h.pid, "core.so.uvgc") >= 1,
          "S2c.1 the boot core is mapped from a private image of the donor, never from the donor path");
    check(count_dir(dir) == 1, "S2c.2 no image left beside the donor after boot (%d entries)", count_dir(dir));
    copy_file(stub("nodelete"), tmp);
    rename(tmp, donor);                         /* the donor replaced as a package publication would */
    ctl(&h, "reload core:%s", donor);
    check(starts(reply, "err reload") && strstr(reply, "NODELETE") && starts(ctl(&h, "core ident"), "ok id=B"),
          "S2c.3 a donor replaced by a NODELETE build is refused on the bytes read; B serves: %.160s", reply);
    copy_file(stub("A"), tmp);
    rename(tmp, donor);
    check(starts(ctl(&h, "reload core:%s", donor), "ok reloaded") && starts(ctl(&h, "core ident"), "ok id=A"),
          "S2c.4 the donor replaced by A: the loaded core is A: %.120s", reply);
    check(count_dir(dir) == 1 && host_alive(&h), "S2c.5 no image left, qdev-host alive");
    host_stop(&h);
}

static void test_schema_and_rollback(void)
{
    Host h = { 0 };
    char args[600];
    stub_slot *old, *nw, *b;

    printf("== S3 T-HA-SCHEMA and T-HA-RB\n");
    /* (a) the running core exports a must-understand tag the successor does not know: refused at probe */
    snprintf(args, sizeof(args), "core=%s", stub("extramu"));
    host_start(&h, "schema1", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.0 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --vm-paused", stub("B"));
    nw = last_slot();
    check(starts(reply, "err reload") && strstr(reply, "must-understand"),
          "S3.1 a must-understand tag the successor cannot adopt: refused: %s", reply);
    check(old && old->export_calls == 0 && slot_of(bar0(0)) == old, "S3.2 no export; the running core still serves");
    check(nw && !strcmp(nw->id, "B") && nw->probe == 1 && nw->create == 0 && nw->retire_calls == 1 && nw->unloaded,
          "S3.3 the refused successor was probed, never created, retired and dlclosed");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (b) an optional tag the successor does not know: accepted and logged */
    snprintf(args, sizeof(args), "core=%s", stub("extraopt"));
    host_start(&h, "schema2", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.4 qdev-host up");
        return;
    }
    client_connect(&h);
    check(starts(ctl(&h, "reload core:%s,qmu=/x/opt-lib.so --vm-paused", stub("B")), "ok reloaded"),
          "S3.4 an unknown optional tag does not block the reload: %s", reply);
    b = slot_of(bar0(0));
    check(b && !strcmp(b->id, "B") && !strcmp(b->skipped, "0x70") && log_has(&h, "optional, skipped"),
          "S3.5 B skipped the optional tag 0x70 and logged it");
    check(b && strstr(b->probe_hint, "qmu=/x/opt-lib.so|stub=extraopt") == b->probe_hint,
          "S3.6 probe got the operator options and the old core's describe hint: %s", b ? b->probe_hint : "?");

    /* (c) T-HA-RB: the successor refuses the record at create: the old core is re-created from the same record */
    {
        uint64_t b_create = b ? b->create : 0;

        ctl(&h, "reload core:%s --vm-paused", stub("failcreate"));
        nw = last_slot();
        check(starts(reply, "err reload") && strstr(reply, "STUB_FAIL_CREATE"),
              "S3.7 T-HA-RB: a failing create is reported: %s", reply);
        check(b && slot_of(bar0(0)) == b && b->create == b_create + 1 && b->export_calls == 1,
              "S3.8 T-HA-RB: B (the old core) was re-created from its own record and serves");
        check(b && b->records_made == 1 && b->records_freed == 1 && b->foreign_free == 0 && nw->foreign_free == 0,
              "S3.9 T-HA-RB: the record was freed once, by its allocator (B)");
        check(nw && nw->create_failed == 1 && nw->retire_calls == 1 && nw->unloaded,
              "S3.10 T-HA-RB: the failed successor retired and was dlclosed");
        check(log_has(&h, "ROLLBACK OK"), "S3.11 T-HA-RB: the host log says ROLLBACK OK");
        check(starts(ctl(&h, "core ident"), "ok id=B"), "S3.12 control reaches the re-created B: %s", reply);
    }
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (d) the running core refuses to suspend: nothing changes */
    snprintf(args, sizeof(args), "core=%s", stub("busy"));
    host_start(&h, "schema3", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.13 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --vm-paused", stub("A"));
    nw = last_slot();
    check(starts(reply, "err reload") && strstr(reply, "Device or resource busy"),
          "S3.13 export refusal (willSuspend) -> EBUSY: %s", reply);
    check(old && slot_of(bar0(0)) == old && old->export_calls == 1 && old->records_made == 0,
          "S3.14 the refusing core keeps serving, nothing exported");
    check(nw && nw->probe == 1 && nw->create == 0 && nw->unloaded, "S3.15 the probed successor was retired and dlclosed");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (e) export passes its point of no return and loses the state (UVG_EXPORT_LOST): never reported ok, never kept
     * active; the successor is created from the LOST record, the exporter's record is freed once by its allocator */
    snprintf(args, sizeof(args), "core=%s", stub("exportlost"));
    host_start(&h, "lost1", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.16 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --vm-paused", stub("B"));
    nw = slot_of(bar0(0));
    check(starts(reply, "err reload") && strstr(reply, "guest GPU state lost"),
          "S3.16 a LOST export is an error, never 'ok reloaded': %.240s", reply);
    check(nw && !strcmp(nw->id, "B") && !strcmp(nw->from, "exportlost") && nw->create == 1,
          "S3.17 the successor B serves, created from the LOST record");
    check(old && old->records_made == 1 && old->records_freed == 1 && old->foreign_free == 0 && old->retire_calls == 1 &&
          old->unloaded, "S3.18 the LOST core is not active: its record freed once by itself, retired, dlclosed");
    check(starts(ctl(&h, "core status"), "ok core=") && strstr(reply, "stub_B") && strstr(reply, "guest GPU state lost"),
          "S3.19 status: B active, the last error names the loss: %.300s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (f) LOST export and the successor refuses the record: the rollback re-creates the exporter from the LOST record,
     * which restores no state: an error, never 'ROLLBACK OK' */
    host_start(&h, "lost2", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.20 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --vm-paused", stub("failcreate"));
    check(starts(reply, "err reload") && strstr(reply, "guest GPU state lost") && !strstr(reply, "ROLLBACK OK"),
          "S3.20 LOST + a refusing successor: an error naming the loss: %.240s", reply);
    check(old && slot_of(bar0(0)) == old && old->create == 2 && !log_has(&h, "ROLLBACK OK"),
          "S3.21 the exporter was re-created from its LOST record and serves; the log never says ROLLBACK OK");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (h) a consented --reset whose successor refuses: the rollback re-creates the exporter from its reset record,
     * which carries no state: a fresh start, never 'ROLLBACK OK' */
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "resetrb", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.27 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --reset --allow-guest-gpu-loss --vm-paused", stub("failcreate"));
    check(starts(reply, "err reload") && !strstr(reply, "ROLLBACK OK") && strstr(reply, "fresh Session"),
          "S3.27 reset + a refusing successor: an error naming the fresh start, never ROLLBACK OK: %.260s", reply);
    check(old && slot_of(bar0(0)) == old && old->create == 2 && !log_has(&h, "ROLLBACK OK"),
          "S3.28 A was re-created from its reset record and serves; the log never says ROLLBACK OK");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (g) LOST without a record: nothing can be created; the device goes down explicitly, resources released once */
    snprintf(args, sizeof(args), "core=%s", stub("exportdown"));
    host_start(&h, "down", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S3.22 qdev-host up");
        return;
    }
    client_connect(&h);
    old = slot_of(bar0(0));
    ctl(&h, "reload core:%s --vm-paused", stub("B"));
    nw = last_slot();
    check(starts(reply, "err reload") && strstr(reply, "device is down"),
          "S3.22 a LOST export without a record: the device is down, explicitly: %.240s", reply);
    check(bar0(0) == 0xffffffffu, "S3.23 BAR0 reads all-ones with the device down");
    check(old && old->records_freed == 1 && old->foreign_free == 0 && old->retire_calls == 1 && nw && nw->create == 0 &&
          nw->retire_calls == 1, "S3.24 the exporter's resources freed once by itself; the successor never created");
    /* the host's guard answers first (no hand-over is reported with the device down); past it the shim refuses */
    check(starts(ctl(&h, "reload core:%s --vm-paused --allow-guest-gpu-loss", stub("A")), "err reload") &&
          strstr(reply, "device is down"), "S3.25 a later reload is refused: cold restart: %.200s", reply);
    check(host_alive(&h), "S3.26 qdev-host alive");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

static void test_residue(void)
{
    Host h = { 0 };
    char args[600];
    int t5 = 0, f5 = 0, m5 = 0, ok = 0;
    uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);

    printf("== S4 T-HA-RESIDUE: 50 stub-core reloads\n");
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "residue", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S4.0 qdev-host up");
        return;
    }
    client_connect(&h);
    for (int i = 1; i <= 50; i++) {
        ctl(&h, "reload core:%s --vm-paused", stub(i & 1 ? "B" : "A"));
        ok += starts(reply, "ok reloaded");
        if (i == 5) {
            usleep(200 * 1000);          /* r4 harness: a thread exiting with the retired copy is not residue */
            t5 = threads_of(h.pid);
            f5 = fds_of(h.pid);
            m5 = maps_with(h.pid, "stub_");
        }
    }
    check(ok == 50, "S4.1 50/50 core reloads ok");
    usleep(200 * 1000);
    check(threads_of(h.pid) == t5, "S4.2 threads flat: %d after reload 5, %d after 50", t5, threads_of(h.pid));
    check(fds_of(h.pid) == f5, "S4.3 fds flat: %d after reload 5, %d after 50", f5, fds_of(h.pid));
    check(maps_with(h.pid, "stub_") == m5 && m5 == 1, "S4.4 mapped core copies flat: %d after 5, %d after 50 (only the "
          "active one)", m5, maps_with(h.pid, "stub_"));
    {
        uint32_t n = shm->next, live = 0;

        for (uint32_t i = first; i < n; i++) {
            live += shm->slot[i].loaded && !shm->slot[i].unloaded;
        }
        check(live == 1 && n - first == 51, "S4.5 every retired copy was dlclosed (%u of %u copies of this host still "
              "loaded)", live, n - first);
    }
    check(slot_of(bar0(0)) == last_slot(), "S4.6 the last loaded copy serves BAR0");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

static void test_control(void)
{
    Host h = { 0 };
    char args[600], line[8192];
    int c1, c2;
    double t0;

    printf("== S5 T-HA-CTL: qdp v5 control passthrough and the qdev-host core verb\n");
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "ctl", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S5.0 qdev-host up");
        return;
    }
    check(!strcmp(ctl(&h, "core flags"), "ok flags=2"), "S5.1 no client attached: flags VM_STOPPED (%s)", reply);
    check(starts(ctl(&h, "core"), "err usage: core"), "S5.2 'core' without a line: usage (%s)", reply);
    client_connect(&h);
    check(!strcmp(ctl(&h, "core flags"), "ok flags=4"), "S5.3 client attached: flags ATTACHED (%s)", reply);
    check(!strcmp(ctl(&h, "core --vm-paused flags"), "ok flags=6"), "S5.4 --vm-paused: ATTACHED|VM_STOPPED (%s)", reply);
    check(!strcmp(ctl(&h, "core --quiesced --vm-paused flags"), "ok flags=7"),
          "S5.5 --quiesced: QUIESCED|VM_STOPPED|ATTACHED (%s)", reply);
    check(starts(ctl(&h, "core --vm-stopped flags"), "err") && strstr(reply, "--vm-qmp"),
          "S5.6 --vm-stopped under an attached guest without --vm-qmp is refused: %s", reply);
    check(!strcmp(ctl(&h, "core fail"), "err stub failure"), "S5.7 a failure reply: %s", reply);
    check(starts(ctl(&h, "core refuse"), "err ") && strstr(reply, "not supported"),
          "S5.8 a refused request (control returns -errno): %s", reply);
    ctl(&h, "core big 10000");
    check(strlen(reply) == 3 + QDP_CONTROL_REPLY_MAX - 1 && starts(reply, "ok xxx") && !strchr(reply, '\n'),
          "S5.9 a 10000-byte reply is cut to %u bytes on one line (got %zu)", QDP_CONTROL_REPLY_MAX - 1,
          strlen(reply) - 3);

    /* async reply on another thread; the main loop keeps serving others meanwhile */
    c1 = ctl_open(&h);
    c2 = ctl_open(&h);
    t0 = now_s();
    ctl_send(c1, "core async 1200\ncore ident\n");
    usleep(100 * 1000);
    ctl_send(c2, "stats\n");
    check(ctl_read_line(c2, line, sizeof(line), 5000) && starts(line, "ok seq=") && now_s() - t0 < 1.0,
          "S5.10 another client is served while an async reply is pending (%.0f ms)", (now_s() - t0) * 1e3);
    check(ctl_read_line(c1, line, sizeof(line), 10000) && !strcmp(line, "ok async after 1200 ms") &&
          now_s() - t0 >= 1.1, "S5.11 the async reply from the core's thread arrives (%.0f ms): %s", (now_s() - t0) * 1e3,
          line);
    check(ctl_read_line(c1, line, sizeof(line), 5000) && starts(line, "ok id=A"),
          "S5.12 one request in flight per client: the queued second line is answered after it: %s", line);
    close(c1);
    close(c2);

    check(starts(ctl(&h, "core reload core:%s", stub("B")), "err") && strstr(reply, "--quiesced"),
          "S5.13 the shim's control reload needs the quiesce bracket: %s", reply);
    check(starts(ctl(&h, "core --quiesced reload core:%s", stub("B")), "err") && strstr(reply, "vCPU"),
          "S5.14 ... and stopped vCPUs under an attached guest: %s", reply);
    check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s", stub("B")), "ok reloaded core:"),
          "S5.15 core --quiesced --vm-paused reload core:B through the passthrough: %s", reply);
    check(starts(ctl(&h, "core ident"), "ok id=B") && strstr(reply, "from=A"), "S5.16 B serves, created from A: %s", reply);
    check(starts(ctl(&h, "core status"), "ok core=") && strstr(reply, "core_reloads=1") && strstr(reply, "record_len="),
          "S5.17 status: %.400s", reply);
    {
        stub_slot *b = slot_of(bar0(0));
        uint64_t exports = b ? b->export_calls : 0;

        /* the qdp v5 route applies the v4 admission: an attached --reset loses the guest's GPU state */
        check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s --reset", stub("A")), "err") &&
              strstr(reply, "--allow-guest-gpu-loss"),
              "S5.18 an attached --reset through the passthrough needs --allow-guest-gpu-loss: %.200s", reply);
        check(b && slot_of(bar0(0)) == b && b->export_calls == exports && starts(ctl(&h, "core ident"), "ok id=B"),
              "S5.19 the refusal changed nothing: B serves, never exported");
        check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s --reset --allow-guest-gpu-loss", stub("A")),
                     "ok reloaded core:") && strstr(reply, "(reset)"),
              "S5.20 with --allow-guest-gpu-loss the attached reset proceeds: %s", reply);
        check(starts(ctl(&h, "core ident"), "ok id=A"), "S5.21 A serves after the consented reset: %s", reply);
    }
    {
        /* an accepted asynchronous request is answered by the outgoing core before its export returns */
        int ca = ctl_open(&h);

        ctl_send(ca, "core async 600\n");
        usleep(100 * 1000);
        check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s", stub("B")), "ok reloaded core:") &&
              ctl_read_line(ca, line, sizeof(line), 5000) && !strcmp(line, "ok async after 600 ms") && host_alive(&h),
              "S5.22 a reload while an async reply is pending: the outgoing core answers it first (%s)", line);
        close(ca);
    }
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* item 8: --quiesced is refused for a v5 plugin without a quiesce op, never reported as done; item 9: the shim's
 * allocation failures are refusals with the running core serving; item 3: a lost region-registry entry refuses reloads */
static void test_control_noquiesce_and_alloc(void)
{
    Host h = { 0 };
    char args[600], faults[160], nq[600];
    const char *saved_shim = shim;
    int mem;

    printf("== S5c T-HA-CTL: no fake quiesce; shim allocation and registry refusals\n");
    snprintf(nq, sizeof(nq), "%s/../../test-v2/test-v5-noquiesce.so", stubdir);
    shim = nq;
    host_start(&h, "noq", "", NULL);
    shim = saved_shim;
    if (!host_alive(&h)) {
        check(false, "S5c.0 qdev-host up with test-v5-noquiesce");
    } else {
        check(starts(ctl(&h, "core --quiesced flags"), "err") && strstr(reply, "no quiesce"),
              "S5c.1 --quiesced with a plugin without quiesce is refused: %s", reply);
        check(!strcmp(ctl(&h, "core flags"), "ok flags=2"), "S5c.2 a plain line passes (flags 2): %s", reply);
        host_stop(&h);
    }
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(nq, sizeof(nq), "%s/uniq-vgpu-shim-faults.so", stubdir);
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    shim = nq;
    host_env[0] = faults;
    host_start(&h, "shimfault", args, NULL);
    host_env[0] = NULL;
    shim = saved_shim;
    if (!host_alive(&h)) {
        check(false, "S5c.3 qdev-host up with the shim's test build");
        return;
    }
    client_connect(&h);
    arm_fault("shim_core_alloc");
    check(starts(ctl(&h, "reload core:%s --vm-paused", stub("B")), "err reload") && strstr(reply, "no memory") &&
          fault_consumed("shim_core_alloc") && starts(ctl(&h, "core ident"), "ok id=A"),
          "S5c.3 no memory for the successor's descriptor: refused before any hand-over, A serves: %.200s", reply);
    arm_fault("shim_control_args");
    check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s", stub("B")), "err") && strstr(reply, "no memory") &&
          fault_consumed("shim_control_args") && starts(ctl(&h, "core ident"), "ok id=A"),
          "S5c.4 no memory for the control reload's arguments: refused, A serves: %.200s", reply);
    arm_fault("shim_registry_grow");
    mem = memfd_create("s5c-ram", MFD_CLOEXEC);
    if (mem >= 0 && ftruncate(mem, 1 << 20) == 0 && dma_map_fd(0x40000000, 1 << 20, mem, 0) == 0) {
        check(fault_consumed("shim_registry_grow") &&
              starts(ctl(&h, "reload core:%s --vm-paused", stub("B")), "err reload") && strstr(reply, "registry") &&
              starts(ctl(&h, "core ident"), "ok id=A"),
              "S5c.5 a region the registry could not record: every core reload is refused (a successor would miss "
              "it): %.200s", reply);
    } else {
        check(false, "S5c.5 map a region");
    }
    if (mem >= 0) {
        close(mem);
    }
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* A synchronous qdp refusal fails the connected client's request. If that
 * client then disconnects while reset quiescence is still refused, teardown
 * must run once instead of repeatedly polling the lost connection. */
static void test_quiesce_refused_on_disconnect(void)
{
    char args[600];
    Host h = { 0 };
    stub_slot *s;
    int mem, st;

    printf("== S5d qdp quiesce refusal and lost connection\n");
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_start(&h, "quiesce-disconnect", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S5d.0 qdev-host up");
        return;
    }
    client_connect(&h);
    s = slot_of(bar0(0));
    if (!s) {
        check(false, "S5d.0 stub available");
        client_close();
        host_stop(&h);
        return;
    }
    __atomic_store_n(&s->refuse_quiesce, 1, __ATOMIC_SEQ_CST);
    mem = memfd_create("s5d-ram", MFD_CLOEXEC);
    check(mem >= 0 && ftruncate(mem, 1 << 20) == 0 && dma_map_fd(0x40000000, 1 << 20, mem, 0) < 0 &&
          host_alive(&h) && s->dma_reg == 0,
          "S5d.1 a connected client's DMA map is refused and the host remains up");
    if (mem >= 0) close(mem);
    client_close();
    st = host_wait_exit_or_quiesce_loop(&h);
    check(st != -1 && WIFEXITED(st) && s->teardown == 1 && log_count(&h, "plugin refused to quiesce:") <= 2,
          "S5d.2 client loss runs plugin teardown once without a quiesce retry loop");
    host_stop(&h);

    /* A peer can also close its write half while leaving the read half open.
     * The request stream is still at EOF, and must not be polled forever. */
    host_start(&h, "quiesce-half-close", args, NULL);
    if (!host_alive(&h)) {
        check(false, "S5d.3 qdev-host up");
        return;
    }
    client_connect(&h);
    s = slot_of(bar0(0));
    if (!s) {
        check(false, "S5d.3 stub available");
        client_close();
        host_stop(&h);
        return;
    }
    __atomic_store_n(&s->refuse_quiesce, 1, __ATOMIC_SEQ_CST);
    if (shutdown(sock, SHUT_WR) != 0) {
        check(false, "S5d.3 shut down the client's write half");
    } else {
        st = host_wait_exit_or_quiesce_loop(&h);
        check(st != -1 && WIFEXITED(st) && s->teardown == 1 && log_count(&h, "plugin refused to quiesce:") <= 2,
              "S5d.3 a half-closed client also exits without a quiesce retry loop");
    }
    client_close();
    host_stop(&h);
}

/* ------------------------------------------------------------------------------------------------ QMP double
 * A VM monitor double for qdev-host's --vm-qmp: greeting, qmp_capabilities, query-status (running), stop, cont.
 * drop (r4, item 2): QMP_DROP_STOP / QMP_DROP_CONT apply the next stop / cont and then close the connection without
 * its reply (the reply is lost; the command took effect), once each. */
#define QMP_DROP_STOP 1
#define QMP_DROP_CONT 2
#define QMP_STOP_IO_ERROR 4
#define QMP_STOP_IO_ERROR_REPLY 8
static struct {
    int lfd;
    pthread_t thread;
    _Atomic int stopped, stops, conts, drop, accepts;
    _Atomic bool pretty, io_error, invalid_status, suspended, suspend_on_cont;
    _Atomic bool drop_status, drop_status_on_cont, invalid_after_cont;
} qmp;

static void *qmp_thread(void *arg)
{
    for (;;) {
        int fd = accept(qmp.lfd, NULL, NULL);
        char line[1024];
        size_t n = 0;

        if (fd < 0) {
            return NULL;
        }
        qmp.accepts++;
        ctl_send(fd, "{\"QMP\": {\"version\": {}, \"capabilities\": []}}\n");
        for (;;) {
            char c;

            if (read(fd, &c, 1) != 1) {
                break;
            }
            if (c != '\n') {
                if (n + 1 < sizeof(line)) {
                    line[n++] = c;
                }
                continue;
            }
            line[n] = '\0';
            n = 0;
            if (strstr(line, "query-status")) {
                if (qmp.drop_status) {
                    qmp.drop_status = false;
                    break;
                }
                const char *running = qmp.invalid_status ? "\"true\"" : qmp.stopped ? "false" : "true";
                const char *status = qmp.suspended ? "suspended" : qmp.io_error ? "io-error" :
                                     qmp.stopped ? "paused" : "running";
                char reply[160];

                snprintf(reply, sizeof(reply), qmp.pretty ?
                         "{\n    \"return\": {\n        \"running\": %s,\n        \"status\": \"%s\"\n    }\n}\n" :
                         "{\"return\": {\"running\": %s, \"status\": \"%s\"}}\n", running, status);
                ctl_send(fd, reply);
                continue;
            }
            if (strstr(line, "\"stop\"")) {
                qmp.stopped = 1;
                qmp.stops++;
                if (qmp.drop & QMP_STOP_IO_ERROR) {
                    qmp.drop &= ~QMP_STOP_IO_ERROR;
                    qmp.io_error = true;
                    break;
                }
                if (qmp.drop & QMP_STOP_IO_ERROR_REPLY) {
                    qmp.drop &= ~QMP_STOP_IO_ERROR_REPLY;
                    qmp.io_error = true;
                }
                if (qmp.drop & QMP_DROP_STOP) {
                    qmp.drop &= ~QMP_DROP_STOP;
                    break;                     /* applied, reply lost */
                }
            } else if (strstr(line, "\"cont\"")) {
                qmp.conts++;
                if (qmp.suspend_on_cont) {
                    /* QEMU qmp_cont succeeds without vm_start when SUSPENDED. */
                    qmp.suspend_on_cont = false;
                    qmp.suspended = true;
                    qmp.stopped = 1;
                } else {
                    qmp.stopped = 0;
                    qmp.io_error = false;
                    qmp.suspended = false;
                }
                if (qmp.drop_status_on_cont) {
                    qmp.drop_status_on_cont = false;
                    qmp.drop_status = true;
                }
                if (qmp.invalid_after_cont) {
                    qmp.invalid_after_cont = false;
                    qmp.invalid_status = true;
                }
                if (qmp.drop & QMP_DROP_CONT) {
                    qmp.drop &= ~QMP_DROP_CONT;
                    break;
                }
            }
            ctl_send(fd, "{\"return\": {}}\n");
        }
        close(fd);
    }
}

static void qmp_start(const char *path)
{
    struct sockaddr_un a = { .sun_family = AF_UNIX };

    qmp.lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    snprintf(a.sun_path, sizeof(a.sun_path), "%s", path);
    unlink(path);
    if (bind(qmp.lfd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(qmp.lfd, 4) < 0) {
        perror("qmp double");
    }
    pthread_create(&qmp.thread, NULL, qmp_thread, NULL);
}

static void test_control_vm_stopped(void)
{
    Host h = { 0 };
    char args[600], qpath[96], line[1024];
    int c1;
    double t0;
    bool stopped_while_pending;

    printf("== S5b T-HA-CTL: core --vm-stopped over the VM's QMP monitor (the reload job's stop/cont)\n");
    snprintf(qpath, sizeof(qpath), "%s/qmp.sock", rundir);
    qmp_start(qpath);
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_extra[0] = "--vm-qmp";
    host_extra[1] = qpath;
    host_start(&h, "ctlqmp", args, NULL);
    host_extra[0] = host_extra[1] = NULL;
    if (!host_alive(&h)) {
        check(false, "S5b.0 qdev-host up with --vm-qmp");
        return;
    }
    client_connect(&h);
    ctl(&h, "core --vm-stopped flags");
    check(!strcmp(reply, "ok flags=6") && qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
          "S5b.1 --vm-stopped under an attached guest: stop over QMP, the plugin sees ATTACHED|VM_STOPPED, "
          "cont after the reply (%s; stops %d conts %d)", reply, qmp.stops, qmp.conts);
    c1 = ctl_open(&h);
    t0 = now_s();
    ctl_send(c1, "core --vm-stopped async 800\n");
    usleep(400 * 1000);
    stopped_while_pending = qmp.stopped == 1;
    check(ctl_read_line(c1, line, sizeof(line), 10000) && !strcmp(line, "ok async after 800 ms") &&
          stopped_while_pending && qmp.conts == 2 && !qmp.stopped,
          "S5b.2 the vCPUs stay stopped until the asynchronous reply arrived, then continue (%s, %.0f ms)", line,
          (now_s() - t0) * 1e3);
    close(c1);
    {
        /* reload ownership is exclusive while a QMP stop job is open: bracketed core lines are refused, plain ones pass */
        int c2;
        bool b1, b2, b3, b4;

        c1 = ctl_open(&h);
        c2 = ctl_open(&h);
        ctl_send(c1, "core --vm-stopped async 800\n");
        usleep(300 * 1000);
        b1 = starts(ctl(&h, "core --quiesced --vm-paused flags"), "err core busy");
        b2 = starts(ctl(&h, "core --vm-paused flags"), "err core busy");
        b3 = starts(ctl(&h, "core --quiesced --vm-paused reload core:%s", stub("A")), "err core busy");
        b4 = starts(ctl(&h, "core ident"), "ok id=A");
        check(b1 && b2 && b3 && b4, "S5b.2b while the stop job is open: bracketed core lines busy (%d %d %d), a plain "
              "one served (%d)", b1, b2, b3, b4);
        check(ctl_read_line(c1, line, sizeof(line), 10000) && !strcmp(line, "ok async after 800 ms") && !qmp.stopped,
              "S5b.2c the job's own reply and cont: %s", line);
        close(c1);
        close(c2);
    }
    check(log_has(&h, "core flags: guest vCPUs stopped over QMP") && log_has(&h, "core flags: guest vCPUs continued"),
          "S5b.3 the host log names the stop and the cont");
    check(starts(ctl(&h, "core --vm-stopped --quiesced reload core:%s", stub("B")), "ok reloaded core:") &&
          qmp.conts == 4 && !qmp.stopped, "S5b.4 core --vm-stopped --quiesced reload core:B (the passthrough reload "
          "inside the QMP stop): %s", reply);
    check(starts(ctl(&h, "core ident"), "ok id=B"), "S5b.5 B serves: %s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
    shutdown(qmp.lfd, SHUT_RDWR);
    close(qmp.lfd);
    pthread_join(qmp.thread, NULL);
}

/* D-G2-RELOAD-SCOPE: monitor and stub-core boundary doubles exercise the
 * production host and shim. A successful rollback continues a VM which this
 * host stopped; if both creates fail, it stays stopped for recovery. */
static void test_qmp_rollback_disposition(void)
{
    printf("== S5e QMP disposition after rollback\n");
    for (int control = 0; control != 2; ++control) {
        for (int both_fail = 0; both_fail != 2; ++both_fail) {
            Host h = { 0 };
            char qpath[96], args[600], name[64];
            stub_slot *old;
            uint32_t after;

            snprintf(qpath, sizeof(qpath), "%s/g2-%d-%d.qmp", rundir, control, both_fail);
            snprintf(name, sizeof(name), "g2-qmp-%d-%d", control, both_fail);
            snprintf(args, sizeof(args), "core=%s", stub(both_fail ? "failcreate" : "A"));
            qmp.stopped = qmp.stops = qmp.conts = 0;
            qmp_start(qpath);
            host_extra[0] = "--vm-qmp";
            host_extra[1] = qpath;
            host_start(&h, name, args, NULL);
            host_extra[0] = host_extra[1] = NULL;
            if (!host_alive(&h)) {
                check(false, "S5e host start control=%d both_fail=%d", control, both_fail);
            } else {
                client_connect(&h);
                old = slot_of(bar0(0));
                if (control)
                    ctl(&h, "core --vm-stopped --quiesced reload core:%s", stub("failcreate"));
                else
                    ctl(&h, "reload core:%s", stub("failcreate"));
                after = bar0(0);
                if (both_fail) {
                    check(old && old->create == 2 && old->create_failed == 1 &&
                          starts(reply, "err ") && after == 0xffffffffu &&
                          qmp.stops == 1 && qmp.conts == 0 && qmp.stopped,
                          "S5e.%d both creates fail: device down, stop=1 cont=0; observed stops=%d conts=%d paused=%d: %.220s",
                          control ? 4 : 2, (int)qmp.stops, (int)qmp.conts, (int)qmp.stopped, reply);
                } else {
                    check(old && old->create == 2 && old->create_failed == 0 &&
                          starts(reply, "err ") && slot_of(after) == old &&
                          qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
                          "S5e.%d successful rollback restores predecessor and continues; observed stops=%d conts=%d paused=%d: %.220s",
                          control ? 3 : 1, (int)qmp.stops, (int)qmp.conts, (int)qmp.stopped, reply);
                }
                client_close();
                host_stop(&h);
            }
            shutdown(qmp.lfd, SHUT_RDWR);
            close(qmp.lfd);
            pthread_join(qmp.thread, NULL);
        }
    }
}

/* Production core + libmlapi double: classify the QMP bracket when the
 * successor and, separately, rollback create/resume refuse. */
static void test_qmp_nested_rollback_disposition(void)
{
    char faults[160], lib[700];

    printf("== S5f QMP disposition after nested rollback\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
    for (int control = 0; control != 2; control++) {
        for (int failure = 0; failure != 3; failure++) {
            Host h = { 0 };
            char qpath[96], args[1200], name[64], saved_reply[1024];
            bool fault_seen, was_error;

            snprintf(qpath, sizeof(qpath), "%s/nested-%d-%d.qmp", rundir, control, failure);
            snprintf(name, sizeof(name), "nested-qmp-%d-%d", control, failure);
            snprintf(args, sizeof(args), "core=%s,log=host", real_core);
            qmp.stopped = qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
            qmp_start(qpath);
            host_extra[0] = "--vm-qmp"; host_extra[1] = qpath;
            host_env[0] = faults;
            host_start(&h, name, args, mlapi_dir);
            host_extra[0] = host_extra[1] = host_env[0] = NULL;
            if (!host_alive(&h)) {
                check(false, "S5f host start control=%d failure=%d", control, failure);
            } else {
                client_connect(&h);
                if (failure == 0) arm_fault("will_resume");
                else {
                    if (failure == 1) arm_fault("rollback_create_selector");
                    arm_fault(failure == 1 ? "will_resume_then_create_fail" : "will_resume_twice");
                }
                if (control)
                    ctl(&h, "core --vm-stopped --quiesced reload %s", lib);
                else
                    ctl(&h, "reload %s", lib);
                snprintf(saved_reply, sizeof(saved_reply), "%s", reply);
                was_error = starts(saved_reply, "err ");
                if (failure == 0) {
                    fault_seen = fault_consumed("will_resume") && log_wait(&h, "ROLLBACK OK", 2000);
                    check(was_error && fault_seen && qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
                          "S5f.%d successful nested rollback continues the stopped guest (stop=%d cont=%d): %.140s",
                          control ? 4 : 1, (int)qmp.stops, (int)qmp.conts, saved_reply);
                } else {
                    fault_seen = fault_consumed(failure == 1 ? "will_resume_then_create_fail" : "will_resume_twice") &&
                                 fault_consumed(failure == 1 ? "create_session" : "will_resume") &&
                                 log_wait(&h, "rollback failed", 2000);
                    check(was_error && fault_seen && qmp.stops == 1 && qmp.conts == 0 && qmp.stopped,
                          "S5f.%d nested rollback %s failure keeps guest stopped (stop=%d cont=%d): %.140s",
                          control ? 4 + failure : 1 + failure, failure == 1 ? "create" : "resume",
                          (int)qmp.stops, (int)qmp.conts, saved_reply);
                    ctl(&h, "backend");
                    check(strstr(reply, "device=down") != NULL,
                          "S5f.%d nested rollback %s failure reports a down device: %.160s",
                          control ? 7 + failure : 4 + failure, failure == 1 ? "create" : "resume", reply);
                }
                client_close();
                host_stop(&h);
            }
            shutdown(qmp.lfd, SHUT_RDWR);
            close(qmp.lfd);
            pthread_join(qmp.thread, NULL);
        }
    }
}

/* D-W6-LEGACY-NESTED: a production core compiled before outcome v1 must
 * continue serving, but neither control route may start a nested handover.
 * The old core and libmlapi are binaries captured before the fix. */
static void test_legacy_nested_refusal(void)
{
    char faults[160], lib[700], fault_path[256];

    printf("== S5g legacy nested reload refused before handover\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(fault_path, sizeof(fault_path), "%s/faults/will_resume", rundir);
    snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
    for (int control = 0; control != 2; control++) {
        Host h = { 0 };
        char qpath[96], args[1200], name[64], before[2048], saved[2048];
        bool unchanged, logged;

        snprintf(qpath, sizeof(qpath), "%s/legacy-%d.qmp", rundir, control);
        snprintf(name, sizeof(name), "legacy-%d", control);
        snprintf(args, sizeof(args), "core=%s,log=host", real_core);
        qmp.stopped = qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
        qmp_start(qpath);
        host_extra[0] = "--vm-qmp"; host_extra[1] = qpath;
        host_env[0] = faults;
        host_start(&h, name, args, mlapi_dir);
        host_extra[0] = host_extra[1] = host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S5g.%d legacy production core boots", control ? 4 : 1);
        } else {
            client_connect(&h);
            snprintf(before, sizeof(before), "%s", ctl(&h, "core info"));
            arm_fault("will_resume");
            if (control)
                ctl(&h, "core --vm-stopped --quiesced reload %s", lib);
            else
                ctl(&h, "reload %s", lib);
            snprintf(saved, sizeof(saved), "%s", reply);
            logged = log_wait(&h, "legacy core cannot report nested reload outcome", 2000);
            ctl(&h, "core info");
            unchanged = starts(before, "ok ") && starts(reply, "ok ") &&
                        kv_u64(before, "generation") != UINT64_MAX &&
                        kv_u64(before, "scan_ino") != UINT64_MAX &&
                        kv_u64(before, "handshake_gen") != UINT64_MAX &&
                        kv_u64(reply, "generation") == kv_u64(before, "generation") &&
                        kv_u64(reply, "scan_ino") == kv_u64(before, "scan_ino") &&
                        kv_u64(reply, "handshake_gen") == kv_u64(before, "handshake_gen") &&
                        bar0(0) == 0xD0B1E000u;
            check(starts(saved, "err ") && strstr(saved, "legacy core cannot report nested reload outcome") &&
                  !fault_consumed("will_resume") && log_count(&h, "double: willSuspend") == 0 && unchanged,
                  "S5g.%d legacy nested reload refused before handover with identity unchanged: %.180s",
                  control ? 4 : 1, saved);
            check(logged && log_count(&h, "legacy core cannot report nested reload outcome") == 1 &&
                  qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
                  "S5g.%d refusal logged once; host-owned stop continued (stop=%d cont=%d)",
                  control ? 5 : 2, (int)qmp.stops, (int)qmp.conts);
            unlink(fault_path);
            check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:") &&
                  bar0(0) == 0xD0B1E000u,
                  "S5g.%d old core supports normal non-nested core reload and run: %.180s",
                  control ? 6 : 3, reply);
            client_close();
            host_stop(&h);
        }
        unlink(fault_path);
        shutdown(qmp.lfd, SHUT_RDWR);
        close(qmp.lfd);
        pthread_join(qmp.thread, NULL);
    }
}

/* D-W6-RELOAD-OUTCOME: one capable production core, several requests per
 * process and both QDP routes. The id in each result must also identify its
 * own log record, and a pause which this job did not acquire is never undone. */
static void test_nested_outcome_requests(void)
{
    char faults[160], lib[700];

    printf("== S5h nested reload outcome request identity and stop ownership\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
    for (int control = 0; control != 2; control++) {
        Host h = { 0 };
        char qpath[96], args[1200], name[64], saved[2048], marker[160];
        uint64_t ids[5] = { 0 };

        snprintf(qpath, sizeof(qpath), "%s/outcome-%d.qmp", rundir, control);
        snprintf(name, sizeof(name), "outcome-%d", control);
        snprintf(args, sizeof(args), "core=%s,log=host", real_core);
        qmp.stopped = 1; qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
        qmp_start(qpath);
        host_extra[0] = "--vm-qmp"; host_extra[1] = qpath; host_env[0] = faults;
        host_start(&h, name, args, mlapi_dir);
        host_extra[0] = host_extra[1] = host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S5h.%d capable production core boots", control ? 6 : 1);
            goto next_host;
        }
        client_connect(&h);
        for (int phase = 0; phase != 5; phase++) {
            const char *want = phase < 3 ? "RELOADED" : phase == 3 ? "ROLLED_BACK" : "DOWN";
            bool unique, fault_ok = true, state_ok, outcome_ok, logged;

            if (phase == 2) qmp.stopped = 0; /* an external owner resumes it */
            if (phase == 3) arm_fault("will_resume");
            if (phase == 4) {
                arm_fault("rollback_create_selector");
                arm_fault("will_resume_then_create_fail");
            }
            if (control)
                ctl(&h, "core %s --quiesced reload %s", phase == 0 ? "--vm-paused" : "--vm-stopped", lib);
            else
                ctl(&h, "reload %s%s", lib, phase == 0 ? " --vm-paused" : "");
            snprintf(saved, sizeof(saved), "%.2047s", reply);
            ids[phase] = kv_u64(saved, "request_id");
            unique = ids[phase] != 0 && ids[phase] != UINT64_MAX;
            for (int j = 0; j < phase; j++) if (ids[j] == ids[phase]) unique = false;
            snprintf(marker, sizeof(marker), "request_id=%" PRIu64 " outcome=%s", ids[phase], want);
            logged = unique && log_wait(&h, marker, 2000);
            outcome_ok = strstr(saved, marker) && (phase < 3 ? starts(saved, "ok ") : starts(saved, "err "));
            if (phase == 3) fault_ok = fault_consumed("will_resume");
            if (phase == 4) fault_ok = fault_consumed("will_resume_then_create_fail") && fault_consumed("create_session");
            if (phase == 0 || phase == 1)
                state_ok = qmp.stops == 0 && qmp.conts == 0 && qmp.stopped;
            else if (phase == 2)
                state_ok = qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped;
            else if (phase == 3)
                state_ok = qmp.stops == 2 && qmp.conts == 2 && !qmp.stopped;
            else
                state_ok = qmp.stops == 3 && qmp.conts == 2 && qmp.stopped &&
                           strstr(saved, "kept stopped") && !strstr(saved, "cont FAILED") &&
                           !strstr(saved, "could not be continued");
            if (phase == 4) {
                ctl(&h, "backend");
                state_ok = state_ok && strstr(reply, "device=down") && bar0(0) == 0xffffffffu;
            }
            check(unique && logged && outcome_ok && fault_ok && state_ok,
                  "S5h.%d %s %s: request-associated outcome, log and owned stop (stop=%d cont=%d): %.180s",
                  control * 5 + phase + 1, control ? "v5" : "v4", want,
                  (int)qmp.stops, (int)qmp.conts, saved);
        }
        client_close();
        host_stop(&h);
next_host:
        shutdown(qmp.lfd, SHUT_RDWR);
        close(qmp.lfd);
        pthread_join(qmp.thread, NULL);
    }
}

/* D-W6-BAD-OUTCOME: a capable boundary double deliberately breaks the
 * result after entering its nested operation. Do not retry or retire the
 * unproven core; the paired quiesce owner still has to be resumed. */
static void test_bad_nested_outcomes(void)
{
    static const char *variants[] = { "missing", "malformed", "wrong-id" };

    printf("== S5i invalid nested outcomes retain the owner and stop\n");
    for (int control = 0; control != 2; control++) {
        for (int i = 0; i != 3; i++) {
            Host h = { 0 };
            stub_slot *old;
            char qpath[96], args[600], name[64], saved[2048], idstr[80];
            uint64_t resumed, id;
            bool contract, owner, down, logged;

            snprintf(qpath, sizeof(qpath), "%s/bad-%d-%d.qmp", rundir, control, i);
            snprintf(name, sizeof(name), "bad-%d-%d", control, i);
            snprintf(args, sizeof(args), "core=%s", stub("A"));
            qmp.stopped = qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
            qmp_start(qpath);
            host_extra[0] = "--vm-qmp"; host_extra[1] = qpath;
            host_start(&h, name, args, NULL);
            host_extra[0] = host_extra[1] = NULL;
            if (!host_alive(&h)) {
                check(false, "S5i.%d capable stub boots", control * 3 + i + 1);
                goto next_bad_host;
            }
            client_connect(&h);
            old = slot_of(bar0(0));
            resumed = old ? old->resume : 0;
            if (control)
                ctl(&h, "core --vm-stopped --quiesced reload badoutcome-%s", variants[i]);
            else
                ctl(&h, "reload badoutcome-%s", variants[i]);
            snprintf(saved, sizeof(saved), "%.2047s", reply);
            id = kv_u64(saved, "request_id");
            snprintf(idstr, sizeof(idstr), "request_id=%" PRIu64, id);
            contract = starts(saved, "err ") && id && id != UINT64_MAX &&
                       strstr(saved, "outcome=DOWN") && strstr(saved, "reason=protocol-error") &&
                       strstr(saved, "kept stopped") && !strstr(saved, "could not be continued") &&
                       qmp.stops == 1 && qmp.conts == 0 && qmp.stopped;
            logged = log_wait(&h, "outcome-v1 entered", 1000) &&
                     log_count_all(&h, "protocol-error", "stub-A", idstr) == 1;
            owner = old && old->reload_backend == 1 && old->create == 1 && old->export_calls == 0 &&
                    old->resume == resumed + 1 && old->retire_calls == 0 && !old->unloaded;
            ctl(&h, "backend");
            down = strstr(reply, "device=down") && bar0(0) == 0xffffffffu;
            check(contract && logged && owner && down,
                  "S5i.%d %s %s: protocol-error DOWN, one error, paired resume, no rollback and retained stop: %.200s",
                  control * 3 + i + 1, control ? "v5" : "v4", variants[i], saved);
            client_close();
            host_stop(&h);
next_bad_host:
            shutdown(qmp.lfd, SHUT_RDWR);
            close(qmp.lfd);
            pthread_join(qmp.thread, NULL);
        }
    }
}

/* A host with lifecycle hooks but without the per-request reply channel must
 * load/run the new shim and refuse nested work before the core is entered. */
static void test_old_host_nested_refusal(void)
{
    printf("== S5j old host: nested reload refused without outcome transport\n");
    for (int control = 0; control != 2; control++) {
        Host h = { 0 };
        stub_slot *old;
        char qpath[96], args[600], name[64], saved[2048];
        uint64_t resumed;
        bool unchanged, logged;

        snprintf(qpath, sizeof(qpath), "%s/oldhost-%d.qmp", rundir, control);
        snprintf(name, sizeof(name), "oldhost-%d", control);
        snprintf(args, sizeof(args), "core=%s", stub("A"));
        qmp.stopped = qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
        qmp_start(qpath);
        host_extra[0] = "--vm-qmp"; host_extra[1] = qpath;
        host_start(&h, name, args, NULL);
        host_extra[0] = host_extra[1] = NULL;
        if (!host_alive(&h)) {
            check(false, "S5j.%d old host loads new shim and core", control + 1);
            goto next_old_host;
        }
        client_connect(&h);
        old = slot_of(bar0(0));
        resumed = old ? old->resume : 0;
        if (control)
            ctl(&h, "core --vm-stopped --quiesced reload supported-test-backend");
        else
            ctl(&h, "reload supported-test-backend");
        snprintf(saved, sizeof(saved), "%.2047s", reply);
        logged = log_wait(&h, "host cannot report reload outcomes", 1000);
        unchanged = old && old->reload_backend == 0 && old->create == 1 && old->export_calls == 0 &&
                    old->resume == resumed + 1 && slot_of(bar0(0)) == old;
        check(starts(saved, "err ") && strstr(saved, "host cannot report reload outcomes") &&
              logged && log_count(&h, "host cannot report reload outcomes") == 1 && unchanged &&
              qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
              "S5j.%d %s old host refuses before nested mutation, retains core and continues its stop: %.200s",
              control + 1, control ? "v5" : "v4", saved);
        client_close();
        host_stop(&h);
next_old_host:
        shutdown(qmp.lfd, SHUT_RDWR);
        close(qmp.lfd);
        pthread_join(qmp.thread, NULL);
    }
}

/* The same bad-record policy at the shim-to-host boundary. The instrumented
 * shim corrupts only its result after the capable stub has been called. */
static void test_bad_plugin_outcomes(void)
{
    static const char *variants[] = { "missing", "malformed", "wrong_id" };
    const char *regular_shim = shim, *override = getenv("UVG_TEST_FAULT_SHIM");
    char fault_shim[700], faults[160];

    snprintf(fault_shim, sizeof(fault_shim), "%s/uniq-vgpu-shim-faults.so", stubdir);
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    printf("== S5k invalid plugin outcomes quarantine before host continuation\n");
    for (int control = 0; control != 2; control++) {
        for (int i = 0; i != 3; i++) {
            Host h = { 0 };
            stub_slot *old;
            char qpath[96], args[600], name[64], point[80], saved[2048], idstr[80];
            uint64_t resumed, id;
            bool contract, owner, down, logged;

            snprintf(qpath, sizeof(qpath), "%s/badplugin-%d-%d.qmp", rundir, control, i);
            snprintf(name, sizeof(name), "badplugin-%d-%d", control, i);
            snprintf(args, sizeof(args), "core=%s", stub("A"));
            snprintf(point, sizeof(point), "shim_result_%s", variants[i]);
            qmp.stopped = qmp.stops = qmp.conts = qmp.drop = qmp.accepts = 0;
            qmp_start(qpath);
            host_extra[0] = "--vm-qmp"; host_extra[1] = qpath; host_env[0] = faults;
            shim = override ? override : fault_shim;
            host_start(&h, name, args, NULL);
            shim = regular_shim;
            host_extra[0] = host_extra[1] = host_env[0] = NULL;
            if (!host_alive(&h)) {
                check(false, "S5k.%d fault shim boots", control * 3 + i + 1);
                goto next_bad_plugin;
            }
            client_connect(&h);
            old = slot_of(bar0(0));
            resumed = old ? old->resume : 0;
            arm_fault(point);
            if (control)
                ctl(&h, "core --vm-stopped --quiesced reload supported-test-backend");
            else
                ctl(&h, "reload supported-test-backend");
            snprintf(saved, sizeof(saved), "%.2047s", reply);
            id = kv_u64(saved, "request_id");
            snprintf(idstr, sizeof(idstr), "request_id=%" PRIu64, id);
            contract = starts(saved, "err ") && id && id != UINT64_MAX &&
                       strstr(saved, "outcome=DOWN") && strstr(saved, "reason=protocol-error") &&
                       strstr(saved, "kept stopped") && !strstr(saved, "could not be continued") &&
                       qmp.stops == 1 && qmp.conts == 0 && qmp.stopped;
            contract = contract && !starts(saved, "err reloaded") && strcasestr(saved, "protocol error");
            logged = fault_consumed(point) && log_wait(&h, "outcome-v1 entered", 1000) &&
                     log_count_all(&h, "protocol-error", "plugin", idstr) == 1;
            owner = old && old->reload_backend == 1 && old->create == 1 && old->export_calls == 0 &&
                    old->resume == resumed + 1 && old->retire_calls == 0 && !old->unloaded;
            ctl(&h, "backend");
            down = strstr(reply, "device=down") && bar0(0) == 0xffffffffu;
            check(contract && logged && owner && down,
                  "S5k.%d %s %s: protocol-error DOWN, quarantine, paired resume and no cont: %.200s",
                  control * 3 + i + 1, control ? "v5" : "v4", variants[i], saved);
            client_close();
            host_stop(&h);
next_bad_plugin:
            shutdown(qmp.lfd, SHUT_RDWR);
            close(qmp.lfd);
            pthread_join(qmp.thread, NULL);
        }
    }
}

/* r4 item 2 (ruling 20261203T131554Z): the QMP bracket's address, its uncertain stop/cont outcomes and the v4 job's
 * ownership when the same client's queued lines run. */
static void test_control_qmp_outcomes(void)
{
    Host h = { 0 };
    char args[600], qpath[200], longpath[256], line[1024];
    stub_slot *sl;
    uint64_t ctl0;
    int c1;

    printf("== S5b T-HA-CTL (r4): the QMP bracket's address, lost stop/cont replies, v4 job release\n");
    snprintf(args, sizeof(args), "core=%s", stub("A"));

    /* (1) an overlong monitor path: its 107-byte prefix is a live decoy monitor that must never be stopped */
    snprintf(qpath, sizeof(qpath), "%s/", rundir);
    while (strlen(qpath) < 107) {
        strcat(qpath, "d");
    }
    snprintf(longpath, sizeof(longpath), "%sZ", qpath);
    qmp.stops = qmp.conts = qmp.stopped = qmp.drop = qmp.accepts = 0;
    qmp_start(qpath);
    host_extra[0] = "--vm-qmp";
    host_extra[1] = longpath;
    host_start(&h, "qmplong", args, NULL);
    host_extra[0] = host_extra[1] = NULL;
    if (!host_alive(&h)) {
        check(false, "S5b.6 qdev-host up with an overlong --vm-qmp");
    } else {
        client_connect(&h);
        ctl(&h, "core --vm-stopped flags");
        check(starts(reply, "err ") && strstr(reply, "too long") && qmp.stops == 0 && qmp.accepts == 0,
              "S5b.6 an overlong monitor path is refused before connect (no truncated decoy reached: %d connects, %d "
              "stops): %s", qmp.accepts, qmp.stops, reply);
        client_close();
        usleep(200 * 1000);
        host_stop(&h);
    }
    shutdown(qmp.lfd, SHUT_RDWR);
    close(qmp.lfd);
    pthread_join(qmp.thread, NULL);
    unlink(qpath);

    /* (2)-(4) one monitor */
    snprintf(qpath, sizeof(qpath), "%s/qmp2.sock", rundir);
    qmp.stops = qmp.conts = qmp.stopped = qmp.drop = qmp.accepts = 0;
    qmp_start(qpath);
    host_extra[0] = "--vm-qmp";
    host_extra[1] = qpath;
    host_start(&h, "qmpout", args, NULL);
    host_extra[0] = host_extra[1] = NULL;
    if (!host_alive(&h)) {
        check(false, "S5b.7 qdev-host up with --vm-qmp");
    } else {
        client_connect(&h);
        sl = slot_of(bar0(0));
        ctl0 = sl ? sl->control : 0;
        qmp.drop = QMP_DROP_STOP;
        ctl(&h, "core --vm-stopped flags");
        check(sl && starts(reply, "err ") && strstr(reply, "stop reply was lost") && strstr(reply, "continued") &&
              qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped && sl->control == ctl0,
              "S5b.7 a stop applied with its reply lost: reconciled on the same monitor, the guest continued, nothing "
              "sent to the plugin (stops %d conts %d stopped %d, control %+d): %s", qmp.stops, qmp.conts, qmp.stopped,
              sl ? (int)(sl->control - ctl0) : -99, reply);
        qmp.stopped = 0;              /* independent of S5b.7's outcome: the guest runs again */
        qmp.stops = qmp.conts = 0;
        qmp.drop = QMP_DROP_CONT;
        ctl(&h, "core --vm-stopped flags");
        check(!strcmp(reply, "ok flags=6") && qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
              "S5b.8 a cont applied with its reply lost: reconciled (the guest runs), the command's result stands: %s",
              reply);
        /* (4) the v4 reload verb's job, then a bracketed core line queued behind it on the same client */
        qmp.stopped = 0;
        qmp.drop = 0;
        c1 = ctl_open(&h);
        {
            char two[1200];

            snprintf(two, sizeof(two), "reload core:%s --allow-guest-gpu-loss\ncore --quiesced --vm-paused flags\n",
                     stub("B"));
            ctl_send(c1, two);
        }
        {
            bool r1 = ctl_read_line(c1, line, sizeof(line), 10000) && starts(line, "ok reloaded core:");
            char l1[1024];

            snprintf(l1, sizeof(l1), "%s", line);
            check(r1 && ctl_read_line(c1, line, sizeof(line), 10000) && starts(line, "ok flags=") && !qmp.stopped,
                  "S5b.9 a bracketed core line queued behind a completed v4 reload job on the same client is served "
                  "(%s | %s)", l1, line);
        }
        close(c1);

        /* QEMU supports pretty JSON on its regular Unix QMP endpoint. */
        qmp.stops = qmp.conts = 0;
        qmp.pretty = true;
        ctl(&h, "core --vm-stopped flags");
        check(!strcmp(reply, "ok flags=6") && qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped,
              "S5b.10 multiline query-status still brackets the attached command (stops %d conts %d): %s",
              qmp.stops, qmp.conts, reply);
        qmp.pretty = false;

        /* A separate QEMU stop reason can take effect while the monitor connection is being lost. */
        sl = slot_of(bar0(0));
        ctl0 = sl ? sl->control : 0;
        qmp.stops = qmp.conts = 0;
        qmp.drop = QMP_STOP_IO_ERROR;
        ctl(&h, "core --vm-stopped flags");
        check(sl && starts(reply, "err ") && strstr(reply, "io-error") && qmp.stops == 1 &&
              qmp.conts == 0 && qmp.stopped && qmp.io_error && sl->control == ctl0,
              "S5b.11 a different stop reason survives a lost stop reply (stops %d conts %d): %s",
              qmp.stops, qmp.conts, reply);

        /* Drive the initial and acknowledged cases independently of the lost-reply result. */
        qmp.stopped = qmp.io_error = true;
        qmp.stops = qmp.conts = 0;
        ctl0 = sl ? sl->control : 0;
        ctl(&h, "core --vm-stopped flags");
        check(sl && starts(reply, "err ") && strstr(reply, "io-error") && qmp.stops == 0 &&
              qmp.conts == 0 && qmp.io_error && sl->control == ctl0,
              "S5b.12 an existing external stop refuses without dispatch: %s", reply);

        qmp.stopped = qmp.io_error = false;
        qmp.stops = qmp.conts = 0;
        qmp.drop = QMP_STOP_IO_ERROR_REPLY;
        ctl0 = sl ? sl->control : 0;
        ctl(&h, "core --vm-stopped flags");
        check(sl && starts(reply, "err ") && strstr(reply, "io-error") && qmp.stops == 1 &&
              qmp.conts == 0 && qmp.io_error && sl->control == ctl0,
              "S5b.13 a stop reply alone does not establish pause ownership: %s", reply);

        qmp.stopped = qmp.io_error = false;
        qmp.stops = qmp.conts = 0;
        qmp.invalid_status = true;
        ctl0 = sl ? sl->control : 0;
        ctl(&h, "core --vm-stopped flags");
        check(sl && starts(reply, "err ") && strstr(reply, "StatusInfo") && qmp.stops == 0 &&
              qmp.conts == 0 && sl->control == ctl0,
              "S5b.14 invalid typed query-status refuses without dispatch: %s", reply);
        qmp.invalid_status = false;

        /* QEMU accepts cont without starting a VM that became suspended. */
        qmp.stopped = 0;
        qmp.io_error = qmp.suspended = false;
        qmp.stops = qmp.conts = 0;
        qmp.suspend_on_cont = true;
        ctl(&h, "core --vm-stopped flags");
        check(starts(reply, "err ") && strstr(reply, "suspended") && qmp.stops == 1 && qmp.conts == 1 &&
              qmp.stopped && qmp.suspended,
              "S5b.15 successful cont with a suspended VM is not reported as continued: %s", reply);

        /* A lost post-cont status is reconciled on the same monitor. */
        qmp.stopped = 0;
        qmp.suspended = false;
        qmp.stops = qmp.conts = 0;
        qmp.drop_status_on_cont = true;
        ctl(&h, "core --vm-stopped flags");
        check(!strcmp(reply, "ok flags=6") && qmp.stops == 1 && qmp.conts == 1 && !qmp.stopped &&
              !qmp.drop_status && !qmp.drop_status_on_cont,
              "S5b.16 lost post-cont status is reconciled while the VM runs: %s", reply);

        /* A status that stays invalid after reconnect cannot confirm running. */
        qmp.stopped = 0;
        qmp.drop_status = qmp.drop_status_on_cont = false;
        qmp.stops = qmp.conts = 0;
        qmp.invalid_after_cont = true;
        ctl(&h, "core --vm-stopped flags");
        check(starts(reply, "err ") && strstr(reply, "unknown") && qmp.stops == 1 && qmp.conts == 1 &&
              !qmp.stopped && qmp.invalid_status,
              "S5b.17 invalid post-cont status does not establish continuation: %s", reply);
        qmp.invalid_status = false;
        client_close();
        usleep(200 * 1000);
        host_stop(&h);
    }
    shutdown(qmp.lfd, SHUT_RDWR);
    close(qmp.lfd);
    pthread_join(qmp.thread, NULL);
}

/* ================================================================================================ T-HA-OUT */
/* The record's tags from "core status", without the optional COUNTERS tag (10: monotonic counters) and, with
 * no_strings, without the optional STRINGS tag (11: per-instance identity: the banner its libmlapi copy printed, the
 * last reload error; a boot core never captures a banner, pvg_create_session sets the log callback after create). */
static void tags_except(const char *status, bool no_strings, char *out, size_t max)
{
    const char *p = strstr(status, "record_tags=");
    size_t n = 0;

    out[0] = '\0';
    if (!p) {
        return;
    }
    p += strlen("record_tags=");
    while (*p && *p != ' ' && n + 32 < max) {
        char tag[48];
        size_t l = strcspn(p, ", ");

        snprintf(tag, sizeof(tag), "%.*s", (int)l, p);
        if (strncmp(tag, "a:", 2) && (!no_strings || strncmp(tag, "b:", 2))) {
            n += (size_t)snprintf(out + n, max - n, "%s%s", n ? "," : "", tag);
        }
        p += l;
        if (*p == ',') {
            p++;
        }
    }
}

static void test_real_core_outgoing(void)
{
    Host h = { 0 };
    char args[1200], d1[2048], d2[2048], d3[2048], d1s[2048], d2s[2048], d3s[2048];
    uint8_t cfg[256];
    int agfx0;

    char faults[160], sentinel[700], info0[2048];
    uint64_t gen0, ino0, dma0;

    printf("== S6 T-HA-OUT: the production core's outgoing half over the libmlapi double\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    host_env[0] = "UVG_DISP_D1_DEST=1";      /* the scanout's DISP-D1 udmabuf is a record fd too */
    host_env[1] = faults;
    /* a file beside the libmlapi donor (as another process's copy in flight) must survive every nested copy */
    snprintf(sentinel, sizeof(sentinel), "%s/libmlapi.so.pvgns000001", mlapi_dir);
    file_put(sentinel, "OTHER-PROCESS-ML");
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_start(&h, "out", args, mlapi_dir);
    host_env[0] = host_env[1] = NULL;
    check(host_alive(&h), "S6.1 qdev-host up with the shim and the production core (libmlapi double)");
    if (!host_alive(&h)) {
        return;
    }
    client_connect(&h);
    rd_cfg(cfg);
    check(cfg[0] == 0x6b && cfg[1] == 0x10 && cfg[2] == 0xee && cfg[3] == 0xee && cfg[0x0b] == 0x03 &&
          cfg[0x0a] == 0x80 && vfu_mini_has_cap(cfg, 0x05),
          "S6.2 the production core's guest PCI shape through the shim: 106b:eeee class 03.80, MSI");
    {
        struct vfio_region_info ri = { .argsz = sizeof(ri), .index = VFU_PCI_DEV_BAR0_REGION_IDX };

        check(xfer(VFIO_USER_DEVICE_GET_REGION_INFO, &ri, sizeof(ri), NULL, 0, &ri, sizeof(ri)) == 0 &&
              ri.size == 16 * 1024, "S6.3 BAR0 is 16 KiB (%llu)", (unsigned long long)ri.size);
    }
    check(bar0(0) == 0xD0B1E000u, "S6.4 BAR0 reaches the core's QMetal MMIO (double): 0x%08x", bar0(0));
    agfx0 = threads_named(h.pid, "agfx-main");
    check(agfx0 == 1, "S6.5 one device loop thread (agfx-main) after boot (%d)", agfx0);
    /* nonzero display state for the round trip: a UI size request the core accepts */
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok queued"), "S6.5b ui_info 1280x800 300x190 mm: %s", reply);
    snprintf(info0, sizeof(info0), "%s", ctl(&h, "core info"));
    gen0 = kv_u64(info0, "generation");
    ino0 = kv_u64(info0, "scan_ino");
    dma0 = kv_u64(info0, "dmabuf_ino");
    check(starts(info0, "ok build=") && strstr(info0, " ui=1280x800 ui_mm=300x190 ui_accepted=1") && ino0 && ino0 != UINT64_MAX &&
          dma0 && dma0 != UINT64_MAX, "S6.5c the boot device: %.400s", info0);

    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:"),
          "S6.6 N -> N (a unique copy of the same core): %s", reply);
    check(log_has(&h, "double: willResume adopted") && log_has(&h, "double: didResume"),
          "S6.7 the Session state crossed: the successor's libmlapi adopted the suspend state");
    /* the boot Session's banner is not in the log (the boot path sets the log callback after create) */
    check(log_count(&h, "double: libmlapi built DOUBLE marker=mlapi-double session=1") == 1 && !log_has(&h, "marker=mlapi-double session=2"),
          "S6.7b the successor's Session runs on a fresh libmlapi copy (that copy's first Session), not the "
          "predecessor's instance");
    check(bar0(0) == 0xD0B1E000u, "S6.8 BAR0 served after the reload: 0x%08x", bar0(0));
    ctl(&h, "core info");
    check(kv_u64(reply, "generation") == gen0 + 1 && kv_u64(reply, "scan_ino") == ino0 &&
          kv_u64(reply, "dmabuf_ino") == dma0 && strstr(reply, " ui=1280x800 ui_mm=300x190 ui_accepted=1") &&
          kv_u64(reply, "handshake_gen") == kv_u64(info0, "handshake_gen"),
          "S6.8b the round trip: generation +1, the same scanout memfd and DISP-D1 udmabuf, the display client and the "
          "handshake generation crossed: %.400s", reply);
    ctl(&h, "core status");
    tags_except(reply, false, d1, sizeof(d1));
    tags_except(reply, true, d1s, sizeof(d1s));
    check(d1[0] != '\0', "S6.9 first export (the boot N): tags %s", d1);

    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:"), "S6.10 N -> N again: %s",
          reply);
    ctl(&h, "core status");
    tags_except(reply, false, d2, sizeof(d2));
    tags_except(reply, true, d2s, sizeof(d2s));
    check(!strcmp(d1s, d2s), "S6.11 T-HA-OUT: export N -> create N -> re-export gives equal bytes (counters and the "
          "per-instance strings excepted): %s", d2s);
    check(kv_u64(ctl(&h, "core info"), "generation") == gen0 + 2, "S6.11b generation +1 per reload: %.120s", reply);

    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core_extra), "ok reloaded core:"),
          "S6.12 N -> N' (a successor that writes one more optional tag): %s", reply);
    ctl(&h, "core status");
    tags_except(reply, false, d3, sizeof(d3));
    tags_except(reply, true, d3s, sizeof(d3s));
    check(!strcmp(d2, d3) && !strcmp(d1s, d3s), "S6.13 a reloaded N re-exports equal bytes (counters excepted), and "
          "its export to N' equals the one to N: %s", d3);
    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:"),
          "S6.14 N' -> N: the outgoing N' writes the extra optional tag, N adopts the rest: %s", reply);
    check(log_wait(&h, "optional record tag 0x7e", 2000), "S6.15 N logged the unknown optional tag it skipped");
    check(bar0(0) == 0xD0B1E000u, "S6.16 BAR0 served after N' -> N");
    /* the libmlapi reload, nested in the core, keeps working: libmlapi, then core, then libmlapi again */
    {
        char lib[600];

        snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
        check(starts(ctl(&h, "reload %s --vm-paused", lib), "ok reloaded ") && log_has(&h, "RELOAD #1 OK"),
              "S6.16b a plain libmlapi reload inside the reloaded core (hand-over): %s", reply);
        check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:") && bar0(0) == 0xD0B1E000u,
              "S6.16c a core reload after it: %s", reply);
        check(starts(ctl(&h, "backend"), "ok ") && strstr(reply, " reloads=1 "),
              "S6.16d the libmlapi reload count crossed the core reload (reloads=1): %.200s", reply);
        check(starts(ctl(&h, "reload %s --vm-paused", lib), "ok reloaded ") && log_has(&h, "RELOAD #2 OK") &&
              bar0(0) == 0xD0B1E000u, "S6.16e and a libmlapi reload in that core: %s", reply);
    }
    /* the qdp v5 route applies the same admission: an attached --reset without consent changes nothing */
    {
        char before[2048];

        snprintf(before, sizeof(before), "%s", ctl(&h, "core info"));
        check(starts(ctl(&h, "core --quiesced --vm-paused reload core:%s --reset", real_core), "err") &&
              strstr(reply, "--allow-guest-gpu-loss"), "S6.16e2 an attached --reset through core ... reload is refused "
              "without --allow-guest-gpu-loss: %.200s", reply);
        ctl(&h, "core info");
        check(kv_u64(reply, "generation") == kv_u64(before, "generation") &&
              kv_u64(reply, "handshake_gen") == kv_u64(before, "handshake_gen") && bar0(0) == 0xD0B1E000u,
              "S6.16e3 the refusal left the active core, its generation and the Session's handshake generation intact");
    }
    /* --reset: no hand-over; the successor starts the guest protocol fresh (handshake bump) */
    check(starts(ctl(&h, "reload core:%s --reset --vm-paused", real_core), "err reload refused"),
          "S6.16f a --reset core reload under an attached guest needs --allow-guest-gpu-loss: %.120s", reply);
    check(starts(ctl(&h, "reload core:%s --reset --allow-guest-gpu-loss --vm-paused", real_core),
                 "ok reloaded core:") && strstr(reply, "(reset)"), "S6.16g core reload --reset: %s", reply);
    check(starts(ctl(&h, "backend"), "ok ") && strstr(reply, " handshake_gen=1 ") && bar0(0) == 0xD0B1E000u &&
          log_has(&h, "export flags") == false && log_has(&h, "device exported: ") && log_has(&h, "not suspended (--reset)"),
          "S6.16h the reset successor re-created the Session (handshake_gen=1) and serves: %.160s", reply);
    check(starts(ctl(&h, "backend"), "ok ") && strstr(reply, "core_reloads=6") && strstr(reply, " state_handover=1 "),
          "S6.17 backend report: %.300s", reply);
    check(log_count(&h, "double: libmlapi built DOUBLE marker=mlapi-double session=1") == 8 && !log_has(&h, "marker=mlapi-double session=2"),
          "S6.17b every core and libmlapi reload ran its Session on a fresh libmlapi copy (8 copies, 1 Session each)");
    check(log_count(&h, "retired and unloaded") == 5 && log_count(&h, "retired with residue") == 1,
          "S6.17c the boot core (Session on the pinned boot libmlapi) stays mapped; the 5 reloaded cores were unloaded");
    check(threads_named(h.pid, "agfx-main") == 1 && threads_named(h.pid, "agfx-render") == 2 &&
          threads_named(h.pid, "agfx-present") == 1 && threads_named(h.pid, "agfx-log") == 1,
          "S6.18 one set of device threads after 6 core and 2 libmlapi reloads (old cores' threads joined)");
    check(log_count(&h, "[ERROR]") == 0, "S6.19 0 [ERROR] lines in the host log (%d)", log_count(&h, "[ERROR]"));
    client_close();
    usleep(300 * 1000);
    host_stop(&h);
    check(file_is(sentinel, "OTHER-PROCESS-ML"), "S6.20 the file beside the libmlapi donor was never truncated or "
          "unlinked by the nested copies");
    unlink(sentinel);
}

/* T-HA-RB / T-HA-OUT: the production core's terminal outcomes past willSuspend, over one-shot faults of the libmlapi
 * double (finishSuspend fails, the callback producers do not quiesce, willResume refuses) and of the -extra test core
 * (its record writer fails once). */
static void test_real_core_faults(void)
{
    Host h = { 0 };
    char args[1200], faults[160], info0[2048];
    uint64_t hs0;

    printf("== S6b T-HA-RB / T-HA-OUT: terminal outcomes of the production core's export\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    host_env[0] = "UVG_DISP_D1_DEST=1";
    host_env[1] = faults;
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_start(&h, "outfault", args, mlapi_dir);
    host_env[0] = host_env[1] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6b.0 qdev-host up");
        return;
    }
    client_connect(&h);
    snprintf(info0, sizeof(info0), "%s", ctl(&h, "core info"));
    hs0 = kv_u64(info0, "handshake_gen");

    /* (a) willResume of the successor refuses: rollback from the same record restores the state; the record-owned
     * scanout memfd, DISP-D1 udmabuf and VRAM stay the old core's */
    arm_fault("will_resume");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume") && starts(reply, "err reload") && strstr(reply, "ROLLBACK OK"),
          "S6b.1 the successor refused the state (willResume): rollback: %.240s", reply);
    ctl(&h, "core info");
    check(kv_u64(reply, "scan_ino") == kv_u64(info0, "scan_ino") &&
          kv_u64(reply, "dmabuf_ino") == kv_u64(info0, "dmabuf_ino") && kv_u64(reply, "vram") == kv_u64(info0, "vram"),
          "S6b.2 after the rollback the old core holds the same scanout memfd, DISP-D1 udmabuf and VRAM: %.300s", reply);
    check(kv_u64(reply, "handshake_gen") == hs0 && log_count(&h, "double: willResume adopted") >= 1 && bar0(0) == 0xD0B1E000u,
          "S6b.3 the rollback resumed the saved state (no handshake bump) and serves");

    /* (b) finishSuspend fails after willSuspend: LOST, an error; the successor starts the guest protocol fresh */
    arm_fault("finish_suspend");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("finish_suspend") && starts(reply, "err reload") && strstr(reply, "guest GPU state lost"),
          "S6b.4 finishSuspend failed: an error naming the loss, never 'ok reloaded': %.240s", reply);
    ctl(&h, "core info");
    check(kv_u64(reply, "handshake_gen") == hs0 + 1 && kv_u64(reply, "scan_ino") == kv_u64(info0, "scan_ino") &&
          bar0(0) == 0xD0B1E000u, "S6b.5 the successor serves a fresh Session (handshake +1) on the same scanout: %.200s",
          reply);

    /* (c) a consented --reset whose successor cannot open its Session: the rollback starts the exporter fresh from
     * its reset record (handshake +1): reported as a fresh start, never ROLLBACK OK */
    hs0 = kv_u64(ctl(&h, "core info"), "handshake_gen");
    arm_fault("create_session");
    ctl(&h, "reload core:%s --reset --allow-guest-gpu-loss --vm-paused", real_core);
    check(fault_consumed("create_session") && starts(reply, "err reload") && !strstr(reply, "ROLLBACK OK") &&
          strstr(reply, "fresh Session"), "S6b.6 reset + successor Session refused: a fresh start, not restored: %.260s",
          reply);
    check(kv_u64(ctl(&h, "core info"), "handshake_gen") == hs0 + 1 && bar0(0) == 0xD0B1E000u,
          "S6b.7 the exporter serves again with a fresh Session (handshake +1): %.160s", reply);
    /* (c2) the successor cannot re-install the accepted ui_info mode list: a refusal, not a silent success; the
     * rollback resumes the saved state and re-installs it */
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok "), "S6b.8 ui_info accepted: %s", reply);
    hs0 = kv_u64(ctl(&h, "core info"), "handshake_gen");
    arm_fault("mode_list");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("mode_list") && starts(reply, "err reload") && strstr(reply, "mode list") &&
          strstr(reply, "ROLLBACK OK"), "S6b.8b the successor's mode-list re-install failed: refused, rollback restored "
          "the state: %.260s", reply);
    check(kv_u64(ctl(&h, "core info"), "handshake_gen") == hs0 && strstr(reply, " ui=1280x800 ") && bar0(0) == 0xD0B1E000u,
          "S6b.8c the old core serves with its state and display (no handshake bump): %.200s", reply);

    /* (d) the outgoing core's record writer fails once (the -extra test core): LOST with a minimal record */
    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core_extra), "ok reloaded core:"), "S6b.9 N -> N': %s",
          reply);
    hs0 = kv_u64(ctl(&h, "core info"), "handshake_gen");
    arm_fault("record_write");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("record_write") && starts(reply, "err reload") && strstr(reply, "guest GPU state lost"),
          "S6b.10 the record writer failed: an error naming the loss: %.240s", reply);
    ctl(&h, "core info");
    check(kv_u64(reply, "handshake_gen") == hs0 + 1 && kv_u64(reply, "scan_ino") == kv_u64(info0, "scan_ino") &&
          bar0(0) == 0xD0B1E000u, "S6b.11 the successor serves a fresh Session on the same scanout: %.200s", reply);
    /* (e) item 9: the copy of the Session state cannot be allocated (the -extra core exporting): LOST, never fatal */
    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core_extra), "ok reloaded core:"), "S6b.13 N -> N': %s",
          reply);
    hs0 = kv_u64(ctl(&h, "core info"), "handshake_gen");
    arm_fault("blob_alloc");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("blob_alloc") && starts(reply, "err reload") && strstr(reply, "could not be copied"),
          "S6b.14 the Session state copy failed: a qualified LOST, not an allocator abort: %.240s", reply);
    check(kv_u64(ctl(&h, "core info"), "handshake_gen") == hs0 + 1 && bar0(0) == 0xD0B1E000u && host_alive(&h),
          "S6b.15 the successor serves a fresh Session");
    /* (f) item 2: the successor's second render thread does not start (stateful and reset creation): the started one
     * is joined before the failed core goes; the rollback serves with one set of threads */
    arm_fault("render_start2");
    ctl(&h, "reload core:%s --vm-paused", real_core_extra);
    check(fault_consumed("render_start2") && starts(reply, "err reload") && strstr(reply, "ROLLBACK OK") &&
          host_alive(&h) && threads_named(h.pid, "agfx-render") == 2,
          "S6b.16 a partial worker start in a stateful creation: joined, rollback, 2 render threads: %.200s", reply);
    arm_fault("render_start2");
    ctl(&h, "reload core:%s --reset --allow-guest-gpu-loss --vm-paused", real_core_extra);
    check(fault_consumed("render_start2") && starts(reply, "err reload") && strstr(reply, "fresh Session") &&
          host_alive(&h) && threads_named(h.pid, "agfx-render") == 2,
          "S6b.17 ... and in a reset creation: %.200s", reply);
    /* (g) item 3: a guest RAM region of the replay cannot be mapped by the successor: refused, rollback */
    {
        int mem = memfd_create("s6b-ram", MFD_CLOEXEC);

        if (mem >= 0 && ftruncate(mem, 1 << 20) == 0 && dma_map_fd(0x40000000, 1 << 20, mem, 0) == 0) {
            arm_fault("replay_region");
            ctl(&h, "reload core:%s --vm-paused", real_core_extra);
            check(fault_consumed("replay_region") && starts(reply, "err reload") && strstr(reply, "replay") &&
                  strstr(reply, "ROLLBACK OK") && bar0(0) == 0xD0B1E000u,
                  "S6b.18 an incomplete region replay is a refusal (no unmapped tuple published): %.240s", reply);
        } else {
            check(false, "S6b.18 a guest RAM region for the replay case");
        }
        if (mem >= 0) {
            close(mem);
        }
    }
    /* (h) item 6: the predecessor's libmlapi file is replaced before the rollback: the rollback loads the image the
     * predecessor ran on (kept), not the new file */
    {
        char ml2dir[160], ml2[200], donor[600], saved[620], cmd[1600];

        snprintf(ml2dir, sizeof(ml2dir), "%s/ml2", rundir);
        mkdir(ml2dir, 0700);
        snprintf(ml2, sizeof(ml2), "%s/libmlapi.so", ml2dir);
        snprintf(donor, sizeof(donor), "%s/libmlapi.so", mlapi_dir);
        snprintf(saved, sizeof(saved), "%s/libmlapi.so.s6b-saved", mlapi_dir);
        snprintf(cmd, sizeof(cmd), "cp '%s' '%s'", donor, ml2);
        if (system(cmd) == 0 && rename(donor, saved) == 0) {
            file_put(donor, "not a library: published over the predecessor's file");
            arm_fault("will_resume");
            ctl(&h, "reload core:%s,qmu=%s --vm-paused", real_core, ml2);
            check(fault_consumed("will_resume") && starts(reply, "err reload") && strstr(reply, "ROLLBACK OK") &&
                  bar0(0) == 0xD0B1E000u,
                  "S6b.19 rollback after the predecessor's libmlapi path was replaced: the kept image is loaded: %.240s",
                  reply);
            rename(saved, donor);
        } else {
            check(false, "S6b.19 set up the replaced predecessor library");
        }
    }
    /* (i) item 10: a retired core releases the descriptor a swap installed */
    if (access("plugins/uniq-vgpu/backing_A.so", R_OK) == 0) {
        ctl(&h, "reload core:%s --vm-paused", real_core);
        check(starts(ctl(&h, "swap plugins/uniq-vgpu/backing_A.so"), "ok") && maps_with(h.pid, "backing_A") >= 1,
              "S6b.20 a backing swap installed backing_A (%d mappings): %.120s", maps_with(h.pid, "backing_A"), reply);
        check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:") &&
              maps_with(h.pid, "backing_A") == 0, "S6b.21 the retired core released it (%d mappings left)",
              maps_with(h.pid, "backing_A"));
    } else {
        check(false, "S6b.20 backing_A.so fixture");
    }
    check(host_alive(&h), "S6b.12 qdev-host alive");
    client_close();
    usleep(300 * 1000);
    host_stop(&h);
}

/* T-HA-SCHEMA on the production reader: a valid container with an incomplete or ambiguous required payload is never
 * adopted (the -extra test core writes it; neither the successor nor the rollback takes it: the device goes down),
 * and a LOST export without any record takes the device down explicitly. */
static void test_record_qualification(void)
{
    const char *cases[][2] = {
        { "short_config", "CONFIG" }, { "dup_tag", "more than once" }, { "no_counters", "COUNTERS" },
        { "record_write_all", "device is down" }, { "bad_front", "scanout" }, { "bad_irq_index", "IRQ" },
        { "bad_ui", "ui_info" }, { "rel_lib", "QMU_INSTANCE" }, { "bad_held", "scanout" }, { "bad_map_len", "VRAM" },
        /* r4 item 5: framing and geometry outside the v1 domain, qualified in the wire domain before adoption */
        { "wide_stride", "stride" }, { "wide_offset", "offset" }, { "wide_ui", "ui_info" }, { "wide_fb", "display" },
        { "bad_bool", "IRQ" }, { "wide_cursor", "cursor" }, { "footer_flags", "flags" }, { "entry_pad", "padding" },
        { "single_scanout_slot", "scanout ring" }, { "undersized_scanout_ring", "scanout ring" },
    };

    printf("== S6c T-HA-SCHEMA: required tags and fields of the production record\n");
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Host h = { 0 };
        char args[1200], faults[160], name[32];

        snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
        host_env[0] = faults;
        snprintf(args, sizeof(args), "core=%s,log=host", real_core_extra);
        snprintf(name, sizeof(name), "qual%zu", i);
        host_start(&h, name, args, mlapi_dir);
        host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S6c.%zu qdev-host up", i + 1);
            continue;
        }
        client_connect(&h);
        arm_fault(cases[i][0]);
        ctl(&h, "reload core:%s --vm-paused", real_core);
        check(fault_consumed(cases[i][0]) && starts(reply, "err reload") && strstr(reply, cases[i][1]) &&
              strstr(reply, "device is down"),
              "S6c.%zua %s: refused by the successor and by the rollback, the device is down: %.300s", i + 1,
              cases[i][0], reply);
        check(bar0(0) == 0xffffffffu && host_alive(&h), "S6c.%zub BAR0 all-ones, qdev-host alive", i + 1);
        check(!log_has(&h, "creating the device from a"),
              "S6c.%zuc refused before any creation began (no device state, nothing of the record used)", i + 1);
        client_close();
        usleep(200 * 1000);
        host_stop(&h);
    }
}

/* T-HA-RB: a Session whose callback producers did not reach their terminal barrier is never destroyed and its backing
 * never transferred (QMetal ec9e59932: a non-OK quiesce never authorizes qmu_destroy; rethrow propagates the exact
 * stored exception). */
static void test_producer_ownership(void)
{
    char faults[160], args[1200];
    Host h = { 0 };
    int st, mem;
    bool mapped;

    printf("== S6d T-HA-RB: producer ownership before Session teardown\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);

    /* (a) export: QMU_ERROR without an exception */
    host_env[0] = faults;
    host_start(&h, "stuck1", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.0 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("quiesce_producers");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("quiesce_producers") && starts(reply, "err reload") && strstr(reply, "device is down"),
          "S6d.1 export with producers not quiesced: the device goes down explicitly: %.260s", reply);
    check(!log_after(&h, "FAULT quiesce_producers", "session destroyed") &&
          !log_after(&h, "FAULT quiesce_producers", "device exported"),
          "S6d.2 the Session was not destroyed and nothing was exported (backing kept by the producers' owner)");
    check(log_has(&h, "retired with residue") && bar0(0) == 0xffffffffu && host_alive(&h),
          "S6d.3 the core stays mapped with its state; BAR0 all-ones; qdev-host alive");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (b) export: QMU_ERROR with a stored exception: it propagates unchanged, nothing is torn down */
    host_env[0] = faults;
    host_start(&h, "stuck2", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.4 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("quiesce_throw");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("quiesce_throw") && starts(reply, "err reload") && strstr(reply, "device is down") &&
          host_alive(&h), "S6d.4 a stored producer exception: a controlled terminal (the Session kept, the device down, "
          "the reply sent): %.200s", reply);
    check(!log_after(&h, "FAULT quiesce_throw", "session destroyed") &&
          !log_after(&h, "FAULT quiesce_throw", "device exported"),
          "S6d.5 no teardown or export after the escaping quiesce");
    client_close();
    usleep(200 * 1000);
    kill(h.pid, SIGTERM);
    st = host_wait_exit(&h, 10000);
    check(st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT && log_has(&h, "instance of 'OriginalEscape'"),
          "S6d.5b at exit the exact stored exception is rethrown before the PCI parent goes (OriginalEscape; status "
          "0x%x)", st);
    host_stop(&h);

    /* (c) failed create: the successor's own producers do not quiesce after its resume was refused: no teardown, no
     * rollback onto backing those producers may still reach; the device goes down, the record's backing stays */
    host_env[0] = faults;
    host_start(&h, "stuck3", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.6 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("will_resume_stuck");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume_stuck") && starts(reply, "err reload") && strstr(reply, "device is down") &&
          !strstr(reply, "ROLLBACK"), "S6d.6 failed create with stuck producers: down, no rollback: %.260s", reply);
    check(!log_after(&h, "FAULT will_resume_stuck", "session destroyed") && bar0(0) == 0xffffffffu && host_alive(&h),
          "S6d.7 the failed creation's Session was not destroyed; BAR0 all-ones; qdev-host alive");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (d) failed create with a stored exception in the new Session's producers: kept, down, rethrown at exit */
    host_env[0] = faults;
    host_start(&h, "stuck4", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.8 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("will_resume_throw");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume_throw") && starts(reply, "err reload") && strstr(reply, "device is down") &&
          host_alive(&h) && !log_after(&h, "FAULT will_resume_throw", "session destroyed"),
          "S6d.8 failed create, stored exception: the new Session kept, no rollback, down: %.200s", reply);
    client_close();
    usleep(200 * 1000);
    kill(h.pid, SIGTERM);
    st = host_wait_exit(&h, 10000);
    check(st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT && log_has(&h, "instance of 'OriginalEscape'"),
          "S6d.9 ... and its exception rethrown at exit (status 0x%x)", st);
    host_stop(&h);

    /* r4 item 1 (e): a refused creation's Session keeps reading VRAM until its barrier returns: an admitted producer
     * reads it at the barrier (the record's map is still the creator's view); the barrier is OK: rollback */
    host_env[0] = faults;
    host_start(&h, "vread", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.10 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("will_resume_vread");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume_vread") && starts(reply, "err reload") && strstr(reply, "ROLLBACK OK") &&
          log_wait(&h, "producer read_vram at the barrier rc=0", 2000) && bar0(0) == 0xD0B1E000u,
          "S6d.10 an admitted producer reads VRAM during the refused creation's barrier (rc 0), then the rollback: "
          "%.200s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (f) a refused creation whose producers do not reach the barrier: the retained Session keeps its VRAM view and
     * its device loop; a retained producer reads VRAM and submits a device-loop job (cursor_show) that runs */
    host_env[0] = faults;
    host_start(&h, "stuckloop", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.11 qdev-host up");
        return;
    }
    client_connect(&h);
    arm_fault("will_resume_stuck_loop");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume_stuck_loop") && starts(reply, "err reload") && strstr(reply, "device is down") &&
          !strstr(reply, "ROLLBACK"), "S6d.11 failed create, producers retained: down, no rollback: %.200s", reply);
    check(log_wait(&h, "double: retained producer submitted cursor_show display 7", 3000) &&
          log_has(&h, "double: retained producer read_vram rc=0") &&
          log_wait(&h, "cursor_show: display=7 visible=1", 2000) && host_alive(&h),
          "S6d.12 the retained producer reads VRAM (rc 0) and its device-loop job runs (cursor_show display 7)");
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (g) the same at export: the exporter's retained Session keeps its device loop */
    host_env[0] = faults;
    host_start(&h, "stuckloop2", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6d.13 qdev-host up");
        return;
    }
    client_connect(&h);
    mem = memfd_create("s6d-export-ram", MFD_CLOEXEC);
    mapped = mem >= 0 && ftruncate(mem, 1 << 20) == 0 && dma_map_fd(0x40000000, 1 << 20, mem, 0) == 0;
    arm_fault("quiesce_producers_loop");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("quiesce_producers_loop") && starts(reply, "err reload") && strstr(reply, "device is down") &&
          log_wait(&h, "double: retained producer submitted cursor_show display 7", 3000) &&
          log_has(&h, "double: retained producer read_vram rc=0") &&
          log_wait(&h, "cursor_show: display=7 visible=1", 2000) && host_alive(&h),
          "S6d.13 export with producers retained: their VRAM view and device-loop job are served: %.160s", reply);
    check(mapped && dma_unmap(0x40000000, 1 << 20) < 0 && host_alive(&h),
          "S6d.24 export terminal refuses a guest-memory unmap while the client is connected");
    if (mem >= 0) close(mem);
    client_close();
    st = host_wait_exit_or_quiesce_loop(&h);
    check(st != -1 && WIFEXITED(st),
          "S6d.26 export terminal exits after client loss without retrying quiescence forever");
    host_stop(&h);

    /* Nested libmlapi reload: a non-OK producer barrier retains the Session,
     * its backing and its callback executors; the device must stop dispatch. */
    {
        char lib[600];

        snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
        host_env[0] = faults;
        host_start(&h, "nestedstuck", args, mlapi_dir);
        host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S6d.14 qdev-host up");
            return;
        }
        client_connect(&h);
        mem = memfd_create("s6d-nested-ram", MFD_CLOEXEC);
        mapped = mem >= 0 && ftruncate(mem, 1 << 20) == 0 && dma_map_fd(0x40000000, 1 << 20, mem, 0) == 0;
        arm_fault("quiesce_producers_loop");
        ctl(&h, "reload %s --vm-paused", lib);
        check(fault_consumed("quiesce_producers_loop") && starts(reply, "err reload") && host_alive(&h) &&
              bar0(0) == 0xffffffffu,
              "S6d.14 nested predecessor barrier failure gives an error and a down device: %.200s", reply);
        check(log_wait(&h, "double: retained producer submitted cursor_show display 7", 3000) &&
              log_has(&h, "double: retained producer read_vram rc=0") &&
              log_wait(&h, "cursor_show: display=7 visible=1", 2000) &&
              !log_after(&h, "FAULT quiesce_producers_loop", "session destroyed"),
              "S6d.15 nested predecessor retains its VRAM view and callback executor");
        {
            bool core_down = starts(ctl(&h, "core info"), "err ");
            bool swap_down = false, ui_down = false, reload_down = false;

            if (core_down) {
                swap_down = starts(ctl(&h, "swap A"), "err ");
                ui_down = starts(ctl(&h, "uiinfo 1280 800 300 190"), "err ");
                reload_down = starts(ctl(&h, "reload %s --allow-guest-gpu-loss --vm-paused", lib), "err ");
            }
            check(core_down && swap_down && ui_down && reload_down,
                  "S6d.22 terminal core, swap, UI and nested reload requests are refused");
            ctl(&h, "backend");
            check(strstr(reply, "device=down") && strstr(reply, "state_handover=0"),
                  "S6d.23 backend report exposes the terminal device state: %.180s", reply);
        }
        check(mapped && dma_unmap(0x40000000, 1 << 20) < 0 && host_alive(&h),
              "S6d.25 nested terminal refuses a guest-memory unmap while the client is connected");
        if (mem >= 0) close(mem);
        client_close();
        st = host_wait_exit_or_quiesce_loop(&h);
        check(st != -1 && WIFEXITED(st),
              "S6d.27 nested terminal exits after client loss without retrying quiescence forever");
        host_stop(&h);

        host_env[0] = faults;
        host_start(&h, "nestednewstuck", args, mlapi_dir);
        host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S6d.16 qdev-host up");
            return;
        }
        client_connect(&h);
        arm_fault("will_resume_stuck_loop");
        ctl(&h, "reload %s --vm-paused", lib);
        check(fault_consumed("will_resume_stuck_loop") && starts(reply, "err reload") && host_alive(&h) &&
              bar0(0) == 0xffffffffu && !strstr(reply, "ROLLBACK OK"),
              "S6d.16 nested successor barrier failure gives an error and a down device: %.200s", reply);
        check(log_wait(&h, "double: retained producer submitted cursor_show display 7", 3000) &&
              log_has(&h, "double: retained producer read_vram rc=0") &&
              log_wait(&h, "cursor_show: display=7 visible=1", 2000) &&
              !log_after(&h, "FAULT will_resume_stuck_loop", "session destroyed"),
              "S6d.17 nested successor retains its VRAM view and callback executor without rollback");
        client_close();
        usleep(200 * 1000);
        host_stop(&h);
    }

    /* A stored producer exception must follow the terminal reply and remain
     * the original exception at the process-exit teardown boundary. */
    {
        const char *points[] = { "quiesce_throw", "will_resume_throw" };
        char lib[600];

        snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
        for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
            bool replied, down;

            host_env[0] = faults;
            host_start(&h, i ? "nestednewthrow" : "nestedthrow", args, mlapi_dir);
            host_env[0] = NULL;
            if (!host_alive(&h)) {
                check(false, "S6d.%zu qdev-host up", 18 + i * 2);
                continue;
            }
            client_connect(&h);
            arm_fault(points[i]);
            ctl(&h, "reload %s --vm-paused", lib);
            replied = starts(reply, "err reload");
            down = replied && fault_consumed(points[i]) && bar0(0) == 0xffffffffu;
            check(down, "S6d.%zu %s returns a terminal reply before exit: %.160s", 18 + i * 2, points[i], reply);
            client_close();
            if (replied) kill(h.pid, SIGTERM);
            st = host_wait_exit(&h, 10000);
            check(replied && st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT &&
                  log_has(&h, "instance of 'OriginalEscape'"),
                  "S6d.%zu %s delivers the original exception at exit (status 0x%x)", 19 + i * 2, points[i], st);
            host_stop(&h);
        }
    }

    /* A lost client also follows teardown, where a retained producer's
     * original exception is delivered, without a separate termination signal. */
    {
        char lib[600];
        bool replied;

        snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
        host_env[0] = faults;
        host_start(&h, "nestedthrowlost", args, mlapi_dir);
        host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S6d.28 qdev-host up");
            return;
        }
        client_connect(&h);
        arm_fault("quiesce_throw");
        ctl(&h, "reload %s --vm-paused", lib);
        replied = starts(reply, "err reload") && fault_consumed("quiesce_throw");
        client_close();
        st = host_wait_exit_or_quiesce_loop(&h);
        check(replied && st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGABRT &&
              log_has(&h, "instance of 'OriginalEscape'"),
              "S6d.28 client loss delivers the original retained exception at teardown (status 0x%x)", st);
        host_stop(&h);
    }
}

/* W7K cross-component (QMetal UD2-W7K r3): with a libmlapi whose resume restores the client's display list, a
 * stateful core reload does not re-install the single accepted ui_info mode over it; a fresh Session still does. */
static void test_display_list_restore(void)
{
    Host h = { 0 };
    char args[1200], faults[160], w7k[600];

    printf("== S6e T-HA-OUT: the resumed display list is not overridden by the single ui_info mode\n");
    snprintf(w7k, sizeof(w7k), "%s/../test-mlapi-w7k", mlapi_dir);
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    host_env[0] = faults;
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_start(&h, "w7k", args, w7k);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6e.0 qdev-host up on the W7K-shaped libmlapi double");
        return;
    }
    client_connect(&h);
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok "), "S6e.1 ui_info accepted: %s", reply);
    arm_fault("mode_list");
    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:") && !fault_consumed("mode_list"),
          "S6e.2 a stateful reload on it re-installs no single mode (the resume restores the list): %.160s", reply);
    ctl(&h, "reload core:%s --reset --allow-guest-gpu-loss --vm-paused", real_core);
    check(fault_consumed("mode_list") && starts(reply, "err reload"),
          "S6e.3 a fresh Session (reset) still re-installs the accepted mode (its refusal shows it ran): %.200s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* r4 item 6: the display-list decision follows the record's actual continuation (a QMXT tag 7 in the Session state)
 * and the successor instance, never the successor's symbol alone; construction defaults are not client input. */
static void test_display_list_continuation(void)
{
    Host h = { 0 };
    char args[1200], faults[160], w7k[600], w7klib[700], mllib[700];

    printf("== S6e2 T-HA-OUT: the display-list continuation is qualified on the state and the instance\n");
    snprintf(w7k, sizeof(w7k), "%s/../test-mlapi-w7k", mlapi_dir);
    snprintf(w7klib, sizeof(w7klib), "%s/libmlapi.so", w7k);
    snprintf(mllib, sizeof(mllib), "%s/libmlapi.so", mlapi_dir);
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);

    /* (a) legacy -> W7K: the legacy state carries no tag 7, so the accepted mode is replayed before the resume */
    host_env[0] = faults;
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_start(&h, "leg2w7k", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6e.4 qdev-host up on the legacy libmlapi double");
        return;
    }
    client_connect(&h);
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok "), "S6e.4a ui_info accepted: %s", reply);
    check(starts(ctl(&h, "reload core:%s,qmu=%s --vm-paused", real_core, w7klib), "ok reloaded core:") &&
          log_seq(&h, "creating the device from a", NULL, "double: mode list 1 entry, first 1280x800",
                  "double: willResume: no saved display list"),
          "S6e.4 legacy -> W7K: the single accepted mode is replayed before a resume without tag 7: %.160s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (b) W7K -> W7K with display-ppi and a client list that differs from the configured one: the creator installs
     * neither the configured list nor the single mode before the resume, which restores the saved list */
    host_env[0] = faults;
    snprintf(args, sizeof(args), "core=%s,log=host,display-ppi=110", real_core);
    host_start(&h, "w7kppi", args, w7k);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6e.5 qdev-host up on the W7K double with display-ppi");
        return;
    }
    client_connect(&h);
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok "), "S6e.5a ui_info accepted: %s", reply);
    check(starts(ctl(&h, "reload core:%s --vm-paused", real_core), "ok reloaded core:") &&
          log_seq(&h, "creating the device from a", "double: mode list", "double: willResume restores the saved display list",
                  NULL),
          "S6e.5 W7K -> W7K (display-ppi): no list installed before the resume, the saved list restored: %.160s", reply);
    check(starts(ctl(&h, "reload %s --vm-paused", w7klib), "ok reloaded") &&
          log_seq(&h, "double: finishSuspend", "double: mode list", "double: willResume restores the saved display list",
                  NULL),
          "S6e.6 ... and on the nested libmlapi route: %.160s", reply);
    /* (c) rollback: the W7K successor refuses the state; the exporter re-created from the same record restores it */
    arm_fault("will_resume");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume") && strstr(reply, "ROLLBACK OK") &&
          log_seq(&h, "creating the device from a", "double: mode list", "double: willResume restores the saved display list",
                  NULL) && bar0(0) == 0xD0B1E000u,
          "S6e.7 the rollback creator also restores the saved list, nothing installed first: %.200s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* (d) the nested libmlapi route on an older library: a failed replay of the accepted mode refuses the reload and
     * rolls back to the predecessor with the same state (never proceeds with the resume) */
    host_env[0] = faults;
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_start(&h, "nestreplay", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6e.8 qdev-host up");
        return;
    }
    client_connect(&h);
    {
        uint64_t hs;

        check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok "), "S6e.8a ui_info accepted: %s", reply);
        hs = kv_u64(ctl(&h, "core info"), "handshake_gen");
        arm_fault("mode_list");
        ctl(&h, "reload %s --vm-paused", mllib);
        check(fault_consumed("mode_list") && starts(reply, "err reload") && log_has(&h, "ROLLBACK OK"),
              "S6e.8 nested reload: the failed mode replay refuses it, rollback with the same state: %.200s", reply);
        ctl(&h, "core info");
        check(kv_u64(reply, "handshake_gen") == hs && strstr(reply, " ui=1280x800 ") && strstr(reply, " ui_accepted=1") &&
              bar0(0) == 0xD0B1E000u, "S6e.9 the predecessor serves its state and display (ui_accepted=1): %.200s",
              strstr(reply, " ui=") ? strstr(reply, " ui=") : reply);
    }
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* r4 items 3 and 4: a relative library path is admitted as the absolute path its image was read from; the rollback
 * image is identified by the mapping (device and inode), never by a pathname spelling, and reserved before the cut */
static void test_admitted_paths(void)
{
    Host h = { 0 };
    char args[1200], faults[160], link[160], info[2048];
    const char *rel = "plugins/uniq-vgpu/test-mlapi/libmlapi.so";

    printf("== S6f T-HA-RB: admitted library paths and the rollback image\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(args, sizeof(args), "core=%s,log=host", real_core);
    host_env[0] = faults;
    host_start(&h, "relpath", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6f.0 qdev-host up");
        return;
    }
    client_connect(&h);
    check(starts(ctl(&h, "reload %s --vm-paused", rel), "ok reloaded"), "S6f.1 nested reload of the relative %s: %s",
          rel, reply);
    snprintf(info, sizeof(info), "%s", ctl(&h, "core info"));
    check(strstr(info, " qmu=/") && strstr(info, rel), "S6f.1b the admitted path is absolute: %.240s", info);
    arm_fault("will_resume");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume") && strstr(reply, "ROLLBACK OK") && bar0(0) == 0xD0B1E000u,
          "S6f.2 after it a stateful core reload with a refused successor rolls back: %.240s", reply);
    check(starts(ctl(&h, "reload core:%s,qmu=%s --vm-paused", real_core, rel), "ok reloaded core:"),
          "S6f.3 core reload with a relative qmu=: %.200s", reply);
    arm_fault("will_resume");
    ctl(&h, "reload core:%s --vm-paused", real_core);
    check(fault_consumed("will_resume") && strstr(reply, "ROLLBACK OK") && bar0(0) == 0xD0B1E000u,
          "S6f.4 ... and the next refused successor rolls back too: %.240s", reply);
    client_close();
    usleep(200 * 1000);
    host_stop(&h);

    /* the base libmlapi loaded through a symlinked directory: the mapped image is found by its identity */
    snprintf(link, sizeof(link), "%s/mlsym", rundir);
    unlink(link);
    if (symlink(mlapi_dir, link) != 0) {
        check(false, "S6f.5 symlink fixture");
    } else {
        host_env[0] = faults;
        host_start(&h, "symlink", args, link);
        host_env[0] = NULL;
        if (host_alive(&h)) {
            client_connect(&h);
            arm_fault("will_resume");
            ctl(&h, "reload core:%s --vm-paused", real_core);
            check(fault_consumed("will_resume") && strstr(reply, "ROLLBACK OK") && bar0(0) == 0xD0B1E000u,
                  "S6f.5 base libmlapi through a symlinked directory: the rollback loads its image: %.240s", reply);
            client_close();
            usleep(200 * 1000);
            host_stop(&h);
        } else {
            check(false, "S6f.5 qdev-host up on the symlinked libmlapi");
        }
    }

    /* no rollback image (none pinned at boot / its descriptor cannot be reserved): refused before the cut */
    {
        const char *pts[2] = { "image_pin", "image_dup" };

        for (int i = 0; i < 2; i++) {
            snprintf(args, sizeof(args), "core=%s,log=host", real_core_extra);
            if (i == 0) {
                arm_fault(pts[i]);
            }
            host_env[0] = faults;
            host_start(&h, i ? "imgdup" : "imgpin", args, mlapi_dir);
            host_env[0] = NULL;
            if (!host_alive(&h)) {
                check(false, "S6f.%d qdev-host up", 6 + i);
                continue;
            }
            client_connect(&h);
            if (i == 1) {
                arm_fault(pts[i]);
            }
            ctl(&h, "reload core:%s --vm-paused", real_core);
            check(fault_consumed(pts[i]) && starts(reply, "err reload") && strstr(reply, "rollback image") &&
                  log_count(&h, "double: willSuspend") == 0 && bar0(0) == 0xD0B1E000u &&
                  starts(ctl(&h, "core info"), "ok build="),
                  "S6f.%d %s: refused before willSuspend, the core serves unchanged: %.240s", 6 + i, pts[i], reply);
            client_close();
            usleep(200 * 1000);
            host_stop(&h);
        }
    }

    /* A long explicit qmu path must never be replaced by an existing prefix. */
    {
        char absdir[4096], target[4096], prefix[256], full[280], lib[1400];
        const char *name = "prefix-library.so";
        size_t used;

        snprintf(prefix, sizeof(prefix), "%s/%s", rundir, name);
        unlink(prefix);
        if (!realpath(mlapi_dir, absdir) ||
            snprintf(target, sizeof(target), "%s/libmlapi.so", absdir) >= (int)sizeof(target) ||
            symlink(target, prefix) != 0) {
            check(false, "S6f.8 long qmu prefix fixture");
        } else {
            used = (size_t)snprintf(lib, sizeof(lib), "%s/", rundir);
            while (used + strlen(name) < 1019) lib[used++] = '/';
            memcpy(lib + used, name, strlen(name));
            used += strlen(name);
            memcpy(lib + used, ".not-present", sizeof(".not-present"));
            snprintf(args, sizeof(args), "core=%s,log=host", real_core);
            host_env[0] = faults;
            host_start(&h, "longqmu", args, mlapi_dir);
            host_env[0] = NULL;
            if (!host_alive(&h)) {
                check(false, "S6f.8 qdev-host up");
            } else {
                client_connect(&h);
                ctl(&h, "reload core:%s,qmu=%s --vm-paused", real_core, lib);
                check(starts(reply, "err reload") && log_count(&h, "double: willSuspend") == 0 &&
                      bar0(0) == 0xD0B1E000u && host_alive(&h),
                      "S6f.8 nonexistent long qmu path is refused before handover, not replaced by its existing prefix: "
                      "%.240s", reply);
                snprintf(full, sizeof(full), "%s.not-present", prefix);
                unlink(full);
                if (symlink(target, full) != 0) {
                    check(false, "S6f.9 long qmu full-path fixture");
                } else {
                    bool loaded = starts(ctl(&h, "reload core:%s,qmu=%s --vm-paused", real_core, lib),
                                         "ok reloaded core:");

                    ctl(&h, "backend");
                    check(loaded && strstr(reply, lib) && bar0(0) == 0xD0B1E000u,
                          "S6f.9 existing long qmu path is the loaded image, including its suffix");
                    if (loaded) {
                        bool continued = starts(ctl(&h, "reload core:%s --vm-paused", real_core),
                                                "ok reloaded core:");

                        ctl(&h, "backend");
                        check(continued && strstr(reply, lib) && bar0(0) == 0xD0B1E000u,
                              "S6f.10 a core reload preserves the full long predecessor qmu hint");
                    } else {
                        check(false, "S6f.10 long predecessor qmu fixture unavailable");
                    }
                    unlink(full);
                }
                client_close();
                usleep(200 * 1000);
                host_stop(&h);
            }
            unlink(prefix);
        }
    }
}

/* r4 item 7: one explicit core path through snapshot and load; no fallback to another basename; a boot creation that
 * reports success without a device is refused */
static void test_boot_admission(void)
{
    Host h = { 0 };
    char args[600], bare[200], cmd[700], nq[600], faults[160];
    const char *saved_shim = shim;
    int st;

    printf("== S2e T-HA-ABI: boot admission of the core\n");
    snprintf(bare, sizeof(bare), "%s/stubbare.so", rundir);
    snprintf(cmd, sizeof(cmd), "cp '%s' '%s'", stub("A"), bare);
    if (system(cmd) != 0) {
        check(false, "S2e.1 bare-name fixture");
    } else {
        host_cwd = rundir;
        host_start(&h, "bare", "core=stubbare.so", NULL);
        host_cwd = NULL;
        check(host_alive(&h), "S2e.1 core=stubbare.so (a bare name in the working directory) loads");
        if (host_alive(&h)) {
            ctl(&h, "core status");
            check(starts(reply, "ok core=/") && strstr(reply, "/stubbare.so "),
                  "S2e.2 the admitted core path is the absolute file: %.200s", reply);
            host_stop(&h);
        }
    }
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(nq, sizeof(nq), "%s/uniq-vgpu-shim-faults.so", stubdir);
    arm_fault("shim_default_alloc");
    shim = nq;
    host_env[0] = faults;
    host_start(&h, "defalloc", "log=host", NULL);
    host_env[0] = NULL;
    shim = saved_shim;
    st = h.pid > 0 ? host_wait_exit(&h, 5000) : 0;
    check(fault_consumed("shim_default_alloc") && !host_alive(&h) && log_has(&h, "no memory for the core path") &&
          !log_has(&h, "cannot open uniq-vgpu-core.so"),
          "S2e.3 no memory for the default core's path: setup refused, no other basename tried (status 0x%x)", st);
    host_stop(&h);
    snprintf(args, sizeof(args), "core=%s", stub("nullpriv"));
    host_start(&h, "nullpriv", args, NULL);
    st = h.pid > 0 ? host_wait_exit(&h, 5000) : 0;
    check(!host_alive(&h) && log_has(&h, "without a device"),
          "S2e.4 a boot creation that returns success without a device is refused (status 0x%x)", st);
    host_stop(&h);
}

/* r4 item 8: resource exhaustion at the acquisitions past the hand-over is one qualified outcome (a refused creation
 * and the rollback onto the intact record, or LOST on the nested route), never a fatal allocator */
static void test_exhaustion_after_handover(void)
{
    struct { const char *point, *boot, *succ; bool region, cursor; } cs[] = {
        { "state_alloc", "R", "X", false, false },  { "path_alloc", "R", "X", false, false },
        { "cursor_alloc", "X", "X", false, true },  { "region_alloc", "R", "X", true, false },
        { "live_alloc", "R", "X", true, false },    { "table_alloc", "R", "X", true, false },
    };
    char faults[160], args[1200], info0[2048], name[32];

    printf("== S6g T-HA-RB: exhaustion past the hand-over\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    for (size_t i = 0; i < sizeof(cs) / sizeof(cs[0]); i++) {
        Host h = { 0 };
        int mem = -1;

        snprintf(args, sizeof(args), "core=%s,log=host", cs[i].boot[0] == 'X' ? real_core_extra : real_core);
        snprintf(name, sizeof(name), "oom%zu", i);
        host_env[0] = faults;
        host_start(&h, name, args, mlapi_dir);
        host_env[0] = NULL;
        if (!host_alive(&h)) {
            check(false, "S6g.%zu qdev-host up", i + 1);
            continue;
        }
        client_connect(&h);
        if (cs[i].region) {
            mem = memfd_create("s6g-ram", MFD_CLOEXEC);
            if (mem < 0 || ftruncate(mem, 1 << 20) != 0 || dma_map_fd(0x40000000, 1 << 20, mem, 0) != 0) {
                check(false, "S6g.%zu a guest RAM region for the replay", i + 1);
            }
        }
        snprintf(info0, sizeof(info0), "%s", ctl(&h, "core info"));
        if (cs[i].cursor) {
            arm_fault("with_cursor");
        }
        arm_fault(cs[i].point);
        ctl(&h, "reload core:%s --vm-paused", real_core_extra);
        check(fault_consumed(cs[i].point) && host_alive(&h) && starts(reply, "err reload") &&
              strstr(reply, "ROLLBACK OK") && bar0(0) == 0xD0B1E000u,
              "S6g.%zu %s: the creation is refused, rollback onto the intact record: %.220s", i + 1, cs[i].point, reply);
        if (host_alive(&h)) {
            ctl(&h, "core info");
            check(kv_u64(reply, "scan_ino") == kv_u64(info0, "scan_ino") &&
                  kv_u64(reply, "vram") == kv_u64(info0, "vram") &&
                  kv_u64(reply, "handshake_gen") == kv_u64(info0, "handshake_gen"),
                  "S6g.%zub the record's scanout memfd and VRAM stayed the exporter's, its state restored: %.200s", i + 1,
                  reply);
        }
        if (mem >= 0) {
            close(mem);
        }
        client_close();
        usleep(200 * 1000);
        host_stop(&h);
    }
    {
        Host h = { 0 };
        char ml[700];

        /* the probe's own state: refused before anything of the running core changed */
        snprintf(args, sizeof(args), "core=%s,log=host", real_core);
        host_env[0] = faults;
        host_start(&h, "oomprobe", args, mlapi_dir);
        host_env[0] = NULL;
        if (host_alive(&h)) {
            client_connect(&h);
            arm_fault("probe_state_alloc");
            ctl(&h, "reload core:%s --vm-paused", real_core_extra);
            check(fault_consumed("probe_state_alloc") && host_alive(&h) && starts(reply, "err reload") &&
                  log_count(&h, "double: willSuspend") == 0 && bar0(0) == 0xD0B1E000u,
                  "S6g.7 probe_state_alloc: refused before any hand-over, the core serves: %.200s", reply);
            client_close();
            usleep(200 * 1000);
            host_stop(&h);
        } else {
            check(false, "S6g.7 qdev-host up");
        }
        /* the nested route's copy of the Session state after willSuspend: LOST (a fresh Session), never an abort */
        snprintf(args, sizeof(args), "core=%s,log=host", real_core_extra);
        snprintf(ml, sizeof(ml), "%s/libmlapi.so", mlapi_dir);
        host_env[0] = faults;
        host_start(&h, "oomnest", args, mlapi_dir);
        host_env[0] = NULL;
        if (host_alive(&h)) {
            client_connect(&h);
            arm_fault("nested_blob_alloc");
            ctl(&h, "reload %s --vm-paused", ml);
            check(fault_consumed("nested_blob_alloc") && host_alive(&h) && log_has(&h, "guest GPU state lost") &&
                  bar0(0) == 0xD0B1E000u,
                  "S6g.8 nested_blob_alloc: a qualified loss (fresh Session), qdev-host alive: %.200s", reply);
            client_close();
            usleep(200 * 1000);
            host_stop(&h);
        } else {
            check(false, "S6g.8 qdev-host up");
        }
    }
}

/* A QMetal log format allocation failure is counted without losing its severity. */
static void test_log_allocations(void)
{
    static const char *points[] = { "qmu_log_body_alloc", "qmu_log_full_alloc" };
    Host h = { 0 };
    char args[1200], faults[160], lib[600];

    printf("== S6h QMetal log allocation outcomes\n");
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(args, sizeof(args), "core=%s,log=host", real_core_extra);
    snprintf(lib, sizeof(lib), "%s/libmlapi.so", mlapi_dir);
    host_env[0] = faults;
    host_start(&h, "logalloc", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "S6h.0 qdev-host up");
        return;
    }
    client_connect(&h);
    for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++) {
        uint64_t before = kv_u64(ctl(&h, "backend"), "qmu_errors");
        bool reloaded, consumed;
        int drops;

        arm_fault("emit_qmu_error");
        arm_fault(points[i]);
        reloaded = starts(ctl(&h, "reload %s --vm-paused", lib), "ok reloaded");
        consumed = fault_consumed("emit_qmu_error") && fault_consumed(points[i]);
        ctl(&h, "backend");
        check(reloaded && consumed && kv_u64(reply, "qmu_errors") == before + 1,
              "S6h.%zu %s keeps the known QMU error count", i * 2 + 1, points[i]);
        for (int j = 0; j < 40 && log_count(&h, "[logger] dropped 1 log lines") < (int)i + 1; j++) {
            usleep(50 * 1000);
        }
        drops = log_count(&h, "[logger] dropped 1 log lines");
        check(drops >= (int)i + 1, "S6h.%zu %s reports its dropped log line (reports %d)",
              i * 2 + 2, points[i], drops);
    }
    client_close();
    usleep(200 * 1000);
    host_stop(&h);
}

/* Production qdev-host shutdown with the v1 active and resident core stubs.
 * The callbacks record attempts independently of the host log forwarding. */
static void test_host_service_shutdown(void)
{
    Host h = { 0 };
    char args[1200];
    uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);
    int st, live_logs;

    printf("== S7 host-service lifetime at shutdown\n");
    snprintf(args, sizeof(args), "core=%s", stub("resident"));
    host_env[0] = "UVG_TEST_HOSTSERVICE_TEARDOWN=1";
    host_start(&h, "servicesexit", args, NULL);
    host_env[0] = NULL;
    if (!host_alive(&h)) { check(false, "S7.1 qdev-host starts"); return; }
    check(starts(ctl(&h, "core test-host-services"), "ok "), "S7.1 live old core can call all services");
    for (int i = 0; i < 40 &&
         !log_count_source(&h, "qdev-host: ", "test host-service-lifetime callback from resident"); i++)
        usleep(50 * 1000);
    live_logs = log_count_source(&h, "qdev-host: ", "test host-service-lifetime callback from");
    check(live_logs == 1 && starts(ctl(&h, "reload core:%s --vm-paused", stub("A")), "ok "),
          "S7.2 live log forwarded and successor loaded");
    kill(h.pid, SIGTERM);
    st = host_wait_exit(&h, 3000);
    check(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0 && shm->next >= first + 2 &&
          shm->slot[first].teardown == 1 && shm->slot[first + 1].teardown == 1 &&
          shm->slot[first].service_attempts == 15 && shm->slot[first + 1].service_attempts == 15,
          "S7.3 host teardown calls active and resident old-core callbacks");
    check(log_count_source(&h, "qdev-host: ", "test host-service-lifetime callback from") == live_logs &&
          log_count_source(&h, "[uniq-vgpu][shim] core #1 level=2 ",
                           "test host-service-lifetime callback from resident") == 1 &&
          log_count_source(&h, "[uniq-vgpu][shim] core #2 level=2 ",
                           "test host-service-lifetime callback from A") == 1 &&
          log_count_source(&h, "[uniq-vgpu][shim] core #1 level=2 ", "test teardown log from resident") == 1 &&
          log_count_source(&h, "[uniq-vgpu][shim] core #2 level=2 ", "test teardown log from A") == 1 &&
          shm->slot[first].service_irq_result == -EINVAL && shm->slot[first + 1].service_irq_result == -EINVAL,
          "S7.4 host closes admission before teardown; old and new core logs reach the shim sink");
    host_stop(&h);
}

/* A plugin boundary double returns a failed pre-teardown drain. The actual
 * host must report it and leave without invoking the plugin's teardown. */
static void test_host_prepare_failure(void)
{
    Host h = { 0 };
    const char *saved = shim;
    char *test_plugin = realpath("plugins/test-v2/test-v2-prepare-fail.so", NULL);
    int st;

    if (!test_plugin) { check(false, "S7.5 pre-teardown failure fixture exists"); return; }
    shim = test_plugin;
    host_start(&h, "servicesfail", "", NULL);
    shim = saved;
    if (!host_alive(&h)) { check(false, "S7.5 qdev-host accepts lifecycle fixture"); free(test_plugin); return; }
    kill(h.pid, SIGTERM);
    st = host_wait_exit(&h, 3000);
    check(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == EXIT_FAILURE &&
          log_has(&h, "TEST lifecycle ready") && log_has(&h, "TEST lifecycle drain failed") &&
          log_has(&h, "host-service drain failed") && !log_has(&h, "teardown: irqs"),
          "S7.5 failed pre-teardown drain reports failure and exits without plugin teardown");
    host_stop(&h);
    free(test_plugin);
}

/* An admitted service and stderr's stdio lock are held by a core thread.
 * Shutdown must still reach its short drain bound and fail-stop. */
static void test_host_blocked_shutdown(void)
{
    const char *saved_shim = shim, *saved_host = qdev_host;
    char args[1200], faults[160], fault_shim[700];
    char *test_host = realpath("./qdev-host-test", NULL);

    if (!test_host) { check(false, "S7.6 test host exists"); return; }
    snprintf(args, sizeof(args), "core=%s", stub("resident"));
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(fault_shim, sizeof(fault_shim), "%s/uniq-vgpu-shim-faults.so", stubdir);
    for (int keep = 0; keep < 2; keep++) {
        Host h = { 0 };
        uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);
        int st, cfd;
        bool started, held;

        shim = fault_shim;
        qdev_host = test_host;
        host_env[0] = faults;
        host_env[1] = "UVG_TEST_HOLD_STDERR=1";
        host_env[2] = "UVG_TEST_SIGNAL_WATCHDOG_SHORT=1";
        host_start(&h, keep ? "servicesopen" : "servicesblocked", args, NULL);
        host_env[0] = host_env[1] = host_env[2] = NULL;
        shim = saved_shim;
        qdev_host = saved_host;
        if (!host_alive(&h)) { check(false, "S7.%d blocked-service host starts", keep ? 8 : 6); continue; }
        arm_fault("shim_hold_frame");
        cfd = ctl_open(&h);
        started = false;
        if (cfd >= 0) {
            ctl_send(cfd, "core test-frame-async\n");
            started = ctl_read_line(cfd, reply, sizeof(reply), 2000) && starts(reply, "ok ");
        }
        check(started, "S7.%d blocked callback starts", keep ? 8 : 6);
        for (int i = 0; i < 200 && !fault_consumed("shim_hold_frame"); i++) usleep(1000);
        held = fault_consumed("shim_hold_frame") && shm->slot[first].stderr_locked;
        if (!keep && cfd >= 0) { close(cfd); cfd = -1; }
        arm_fault("shim_drain_short");
        kill(h.pid, SIGTERM);
        st = host_wait_exit(&h, 1500);
        check(held && st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == EXIT_FAILURE &&
              shm->slot[first].teardown == 0 &&
              (log_has(&h, "host-service drain failed") || log_has(&h, "termination watchdog expired")),
              "S7.%d blocked service and stderr fail-stop before teardown (%s control)",
              keep ? 9 : 7, keep ? "open" : "closed");
        if (st == -1) { kill(h.pid, SIGKILL); (void)host_wait_exit(&h, 1000); }
        if (cfd >= 0) close(cfd);
        host_stop(&h);
    }
    free(test_host);
}

typedef struct ServiceReloadTest {
    Host *host;
    const char *successor;
    int done;
    char answer[2048];
} ServiceReloadTest;

static void *test_service_reload_thread(void *arg)
{
    ServiceReloadTest *t = arg;
    snprintf(t->answer, sizeof(t->answer), "%s", ctl(t->host, "reload core:%s --vm-paused", t->successor));
    __atomic_store_n(&t->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

/* A test hook parks a core callback after it acquires the service lock. */
static void test_host_service_lock_deadline(void)
{
    const char *saved_shim = shim, *saved_host = qdev_host;
    char args[1200], faults[160], fault_shim[700];
    char *test_host = realpath("./qdev-host-test", NULL);
    if (!test_host) { check(false, "S7.10 test host exists"); return; }
    snprintf(args, sizeof(args), "core=%s", stub("resident"));
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(fault_shim, sizeof(fault_shim), "%s/uniq-vgpu-shim-faults.so", stubdir);
    for (int shutdown = 0; shutdown < 2; shutdown++) {
        Host h = { 0 };
        uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);
        int st;
        bool held;

        shim = fault_shim;
        qdev_host = test_host;
        host_env[0] = faults;
        host_env[1] = "UVG_TEST_SIGNAL_WATCHDOG_SHORT=1";
        host_start(&h, shutdown ? "serviceslockexit" : "serviceslockreload", args, NULL);
        host_env[0] = host_env[1] = NULL;
        shim = saved_shim;
        qdev_host = saved_host;
        if (!host_alive(&h)) { check(false, "S7.%d lock fixture host starts", shutdown ? 12 : 10); continue; }
        arm_fault("shim_hold_lock");
        check(starts(ctl(&h, "core test-frame-async"), "ok "), "S7.%d lock-holder callback starts", shutdown ? 12 : 10);
        for (int i = 0; i < 200 && !fault_consumed("shim_hold_lock"); i++) usleep(1000);
        held = fault_consumed("shim_hold_lock");
        arm_fault("shim_drain_short");
        if (shutdown) {
            kill(h.pid, SIGTERM);
            st = host_wait_exit(&h, 1500);
            check(held && st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == EXIT_FAILURE &&
                  shm->slot[first].teardown == 0,
                  "S7.13 a held admission lock cannot prevent shutdown fail-stop before teardown");
            if (st == -1) { kill(h.pid, SIGKILL); (void)host_wait_exit(&h, 1000); }
        } else {
            ServiceReloadTest t = { .host = &h, .successor = stub("A") };
            pthread_t thread;
            if (pthread_create(&thread, NULL, test_service_reload_thread, &t)) { host_stop(&h); continue; }
            for (int i = 0; i < 500 && !__atomic_load_n(&t.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
            bool refused = __atomic_load_n(&t.done, __ATOMIC_SEQ_CST) &&
                           starts(t.answer, "err reload") && shm->slot[first].export_calls == 0;
            check(held && refused, "S7.11 a held admission lock returns a bounded refusal before export");
            char release_path[160];
            arm_fault("shim_release_lock");
            pthread_join(thread, NULL);
            snprintf(release_path, sizeof(release_path), "%s/faults/shim_release_lock", rundir);
            unlink(release_path);
            host_stop(&h);
        }
        host_stop(&h);
    }
    free(test_host);
}

/* Optional immutable old-core binary, built before the lifecycle additions.
 * The current qdev-host and shim exercise it through the real control path. */
static void test_old_core_binary(void)
{
    const char *old = getenv("UVG_TEST_OLD_CORE");
    Host h = { 0 };
    char args[1200];
    uint64_t frames, cursors;

    if (!old || !*old) { printf("SKIP S7.14 old-core binary not supplied\n"); return; }
    snprintf(args, sizeof(args), "core=%s", old);
    host_env[0] = "UVG_STUB_SHM=/nonexistent-uvg-test-shm";
    host_start(&h, "oldcorebinary", args, NULL);
    host_env[0] = NULL;
    if (!host_alive(&h)) { check(false, "S7.14 old core starts on new host"); return; }
    ctl(&h, "stats");
    frames = kv_u64(reply, "frame_calls");
    cursors = kv_u64(reply, "cursor_calls");
    check(starts(ctl(&h, "core test-host-services"), "ok "), "S7.14 old binary invokes its old service table");
    ctl(&h, "stats");
    check(kv_u64(reply, "frame_calls") == frames + 1 && kv_u64(reply, "cursor_calls") == cursors + 1,
          "S7.15 new host receives the old binary's frame and cursor callbacks");
    check(starts(ctl(&h, "reload core:%s --vm-paused", stub("A")), "ok ") &&
          strstr(ctl(&h, "core ident"), "id=A"),
          "S7.16 old binary exports to the new core on the production host");
    host_stop(&h);
}

/* setup_control fails after a successful plugin setup. No finalizer may run
 * with the core's worker live; the actual host must take its lifecycle path. */
static void test_post_setup_fatal(void)
{
    Host h = { 0 };
    char args[1200], path[220];
    uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);

    memset(path, 'x', sizeof(path));
    path[0] = '/';
    path[sizeof(path) - 1] = 0;
    snprintf(args, sizeof(args), "core=%s", stub("A"));
    host_extra[0] = "--control";
    host_extra[1] = path;
    host_start(&h, "postsetupfatal", args, NULL);
    host_extra[0] = host_extra[1] = NULL;
    check(!host_alive(&h) && log_has(&h, "--control path too long") && shm->next > first &&
          shm->slot[first].loaded && shm->slot[first].teardown == 1 && !shm->slot[first].unloaded,
          "S7.17 fatal error after setup drains and tears down without finalizers");
    host_stop(&h);
}

/* A stuck raw notice must not prevent the independent termination guard from
 * exiting. The hook exists only in qdev-host-test, never the shipped host. */
static void test_stalled_watchdog_notice(void)
{
    Host h = { 0 };
    const char *saved_shim = shim, *saved_host = qdev_host;
    char args[1200], faults[160], fault_shim[700];
    char *test_host = realpath("./qdev-host-test", NULL);
    uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);
    int st;
    bool held;

    if (!test_host) { check(false, "S7.18 test host exists"); return; }
    snprintf(args, sizeof(args), "core=%s", stub("resident"));
    snprintf(faults, sizeof(faults), "UVG_TEST_FAULT_DIR=%s/faults", rundir);
    snprintf(fault_shim, sizeof(fault_shim), "%s/uniq-vgpu-shim-faults.so", stubdir);
    shim = fault_shim;
    qdev_host = test_host;
    host_env[0] = faults;
    host_env[1] = "UVG_TEST_HOLD_STDERR=1";
    host_env[2] = "UVG_TEST_SIGNAL_WATCHDOG_SHORT=1";
    host_env[3] = "UVG_TEST_STALL_WATCHDOG_NOTICE=1";
    host_start(&h, "stallnotice", args, NULL);
    host_env[0] = host_env[1] = host_env[2] = host_env[3] = NULL;
    shim = saved_shim;
    qdev_host = saved_host;
    if (!host_alive(&h)) { check(false, "S7.18 watchdog notice fixture starts"); free(test_host); return; }
    arm_fault("shim_hold_frame");
    check(starts(ctl(&h, "core test-frame-async"), "ok "), "S7.18 held callback starts");
    for (int i = 0; i < 200 && !fault_consumed("shim_hold_frame"); i++) usleep(1000);
    held = fault_consumed("shim_hold_frame") && shm->slot[first].stderr_locked;
    kill(h.pid, SIGTERM);
    st = host_wait_exit(&h, 1500);
    check(held && st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == EXIT_FAILURE &&
          shm->slot[first].teardown == 0,
          "S7.19 stalled raw watchdog notice cannot prevent fail-stop");
    if (st == -1) { kill(h.pid, SIGKILL); (void)host_wait_exit(&h, 1000); }
    host_stop(&h);
    free(test_host);
}

/* This old-v1 fixture starts a worker then returns a NULL device on boot.
 * Setup must refuse, but process finalizers must not race the live worker. */
static void test_failed_setup_finalizers(void)
{
    Host h = { 0 };
    char args[1200];
    uint32_t first = __atomic_load_n(&shm->next, __ATOMIC_SEQ_CST);

    snprintf(args, sizeof(args), "core=%s", stub("nullpriv"));
    host_start(&h, "setupfatal", args, NULL);
    check(!host_alive(&h) && log_has(&h, "plugin setup failed") && shm->next > first &&
          shm->slot[first].loaded && shm->slot[first].create == 1 && !shm->slot[first].unloaded &&
          shm->slot[first].teardown == 0,
          "S7.20 failed setup exits without plugin finalizers or teardown");
    host_stop(&h);
}

int main(int argc, char **argv)
{
    char shmpath[128];
    int fd;

    if (argc < 4) {
        fprintf(stderr, "usage: %s QDEV_HOST SHIM.so STUBDIR [REAL_CORE.so REAL_CORE_EXTRA.so MLAPI_DOUBLE_DIR]\n",
                argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    qdev_host = realpath(argv[1], NULL);   /* absolute: a host may start in another working directory */
    shim = realpath(argv[2], NULL);
    stubdir = argv[3];
    if (argc >= 7) {
        real_core = argv[4];
        real_core_extra = argv[5];
        mlapi_dir = realpath(argv[6], NULL);   /* the core records the absolute file its libmlapi came from */
    }
    snprintf(rundir, sizeof(rundir), "/tmp/uvgst-%d", (int)getpid());
    mkdir(rundir, 0700);
    {
        char fd_dir[96];

        snprintf(fd_dir, sizeof(fd_dir), "%s/faults", rundir);
        mkdir(fd_dir, 0700);
    }
    snprintf(shmpath, sizeof(shmpath), "%s/stub.shm", rundir);
    fd = open(shmpath, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(stub_shm)) < 0) {
        perror("shm");
        return 2;
    }
    shm = mmap(NULL, sizeof(stub_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);

    if (getenv("UVG_SHIM_TEST_PREPFAIL_ONLY")) {
        test_host_prepare_failure();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_SERVICES_ONLY")) {
        test_host_service_shutdown();
        test_host_prepare_failure();
        test_host_blocked_shutdown();
        test_host_service_lock_deadline();
        test_old_core_binary();
        test_post_setup_fatal();
        test_stalled_watchdog_notice();
        test_failed_setup_finalizers();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_ROLLBACK_QMP_ONLY")) {
        test_qmp_rollback_disposition();
        if (real_core) test_qmp_nested_rollback_disposition();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_LEGACY_NESTED_ONLY")) {
        if (real_core) test_legacy_nested_refusal();
        else check(false, "legacy nested gate requires a preserved production core");
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_OUTCOME_V1_ONLY")) {
        if (real_core) test_nested_outcome_requests();
        else check(false, "outcome gate requires a production core");
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_BAD_OUTCOME_ONLY")) {
        test_bad_nested_outcomes();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_OLD_HOST_ONLY")) {
        test_old_host_nested_refusal();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_BAD_PLUGIN_OUTCOME_ONLY")) {
        test_bad_plugin_outcomes();
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_DISCONNECT_ONLY")) {
        test_quiesce_refused_on_disconnect();
        goto report;
    }
    /* A focused native gate for the production path-admission fixtures. */
    if (getenv("UVG_SHIM_TEST_PATHS_ONLY")) {
        if (real_core) test_admitted_paths();
        else check(false, "path-admission gate requires a production core");
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_LOGS_ONLY")) {
        if (real_core) test_log_allocations();
        else check(false, "log-allocation gate requires a production core");
        goto report;
    }
    if (getenv("UVG_SHIM_TEST_PRODUCERS_ONLY")) {
        if (real_core) test_producer_ownership();
        else check(false, "producer gate requires a production core");
        goto report;
    }
    test_codec();
    test_boot_route_dma_quiesce();
    test_abi_refusals();
    test_loader_isolation();
    test_loader_snapshot();
    test_boot_admission();
    test_schema_and_rollback();
    test_residue();
    test_control();
    test_control_vm_stopped();
    test_control_qmp_outcomes();
    test_qmp_rollback_disposition();
    test_control_noquiesce_and_alloc();
    test_quiesce_refused_on_disconnect();
    test_host_service_shutdown();
    test_host_prepare_failure();
    test_host_blocked_shutdown();
    test_host_service_lock_deadline();
    test_old_core_binary();
    test_post_setup_fatal();
    test_stalled_watchdog_notice();
    test_failed_setup_finalizers();
    if (real_core) {
        test_qmp_nested_rollback_disposition();
        test_real_core_outgoing();
        test_real_core_faults();
        test_record_qualification();
        test_producer_ownership();
        test_display_list_restore();
        test_display_list_continuation();
        test_admitted_paths();
        test_exhaustion_after_handover();
        test_log_allocations();
    } else {
        printf("SKIP S6 T-HA-OUT (no production core given)\n");
    }
report:
    printf("RESULT %d checks, %d failures (logs in %s)\n", checks, failures, rundir);
    if (!failures && !getenv("UVG_TEST_KEEP")) {
        char cmd[160];

        snprintf(cmd, sizeof(cmd), "rm -rf %s", rundir);
        if (system(cmd) != 0) {
            fprintf(stderr, "cleanup of %s failed\n", rundir);
        }
    }
    return failures ? 1 : 0;
}
