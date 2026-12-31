/*
 * Self-test of the uniq-vgpu plugin without a VM.
 *
 * Loads the shipped plugin (dlopen, as qdev-host does), runs its setup() on a
 * real libvfio-user context with a host-services double, and acts as the
 * vfio-user client and the guest at once:
 *   - reads PCI config space (IDs, class, MSI capability, BAR0 type);
 *   - registers DMA regions over one memfd (as QEMU's memory-backend-memfd:
 *     two IOVA ranges at different file offsets, plus a region without fd);
 *   - reads the init registers and writes the FIFO setup through the BAR0
 *     callback the plugin registered (captured by interposing
 *     vfu_setup_region);
 *   - places a root FIFO NOP with a completion stamp in guest memory and
 *     rings FIFO_WRITE: QMetal must read the command through the plugin's DMA
 *     table, write the stamp back to guest memory and raise the MSI;
 *   - provokes non-RAM accesses and checks they are refused and logged;
 *   - quiesces, changes the map, resumes; checks the scanout and cursor;
 *   - runs teardown (the quit stop phase).
 * The QMetal library is the real one; select its Vulkan driver with
 * VK_ICD_FILENAMES. The host services are a test double, not qdev-host.
 *
 * Usage: selftest PLUGIN.so [--personality DEVICE_ID | --fw-identity | --display-ppi N]
 * With --reload-ppi-noexport N (and --reload CYCLES GOLDEN), the full run boots
 * with display-ppi=N and step 10g reloads to a copy of GOLDEN without the
 * qmu_display_set_mode_list export: refused before any teardown; 10g-long repeats it with
 * a successor path of 520 bytes (the reason must survive the 512-byte last_reload_error).
 * With --display-ppi, the stock personality runs with display-ppi=N: refused
 * values first, then the configured list with the physical size at N
 * pixels per inch (installed at realize) and a UI request at that density
 * (D-ARM64-DISPLAY-PHYSICAL-SIZE); then it ends as --personality does.
 * With --personality, only the PCI identity is checked (and that a BAR0
 * access and a device reset leave it unchanged), then the client
 * connection is dropped (VFU_RESET_LOST_CONN): the plugin must run its quit
 * stop phase and return QDP_RESET_EXIT (exit-on-disconnect); the host exits 0.
 * With --fw-identity, the firmware-phase identity (fw-vendor-id/fw-device-id)
 * is checked the same way: 106b:eeee from setup and after every device/FLR
 * reset, 1b36:eee1 from the first BAR0 access on; then the LOST_CONN exit.
 * With --a64v-reload GOLDEN (ARM64-G2 successor guard, H-QMETAL-API), the stock personality boots with 16 KiB
 * guest pages (the arm64 stock route) on the real library GOLDEN (the one the plugin is built against, with
 * qmu_a64_verdict_query/abi), arms the verdict page through BAR0 and reloads to real-library successors with and
 * without the qmu_a64_verdict_abi export; then it ends with teardown.
 *
 * SPDX-License-Identifier: LicenseRef-osxpve-binary
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <elf.h>
#include <time.h>
#include <unistd.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/time.h>
#include "qdp.h"
#include "qmu/pvg_regs.h"
/* D-SELFTEST-MSI-TRIGGER-INDEX: the in-process vfio-user client of the native plugin tests (VERSION, SET_IRQS).  Its
 * region-read helper rd() is renamed here: the selftest's rd() reads BAR0 through the plugin's callback. */
#define rd vfu_mini_rd
#include "vfu_mini_client.h"
#undef rd
/* The A64V step needs QMetal's vendored apple-virgl shared ABI with the ARM64-G2 verdict window (QMetal >= e545ae666).
 * Against older QMetal headers (for example 17f8d719e, without avgl/avgl_a64_verdict.h) the generic selftest builds
 * and runs as before; only --a64v-reload is unavailable and fails explicitly. */
#if defined(__has_include)
#if __has_include("avgl/avgl_a64_verdict.h") && __has_include("avgl/avgl_host_profile.h")
#include "avgl/avgl_host_profile.h"   /* TRANSPORT_CAPS bit 6 */
#include "avgl/avgl_a64_verdict.h"    /* the verdict window: PAGE_LO/PAGE_HI/SLOTS/STATUS */
#endif
#endif
#if defined(AVGL_HP_TRANSPORT_A64_VERDICT) && defined(AVGL_HP_REG_A64V_STATUS) && defined(AVGL_A64V_RESULT_ARMED)
#define SELFTEST_HAVE_A64V 1
#else
#define SELFTEST_HAVE_A64V 0
#endif

static int failures, checks;

/* D-SELFTEST-NOP-STAMP: the root FIFO no-op this selftest's fixtures send, from the reference, not from QMetal's headers.
 * -[PGFIFO processFifo] (dyld_ParavirtualizedGraphics 25C56 @0x7ffb172a7c5d; reference pack
 * pvg_dyld_pgfifo_full_20260921/04_recovery/pgfifo_dispatch_exact_20260921/processfifo-map.log) dispatches selector
 * 0x1e (case @0x7ffb172a8ba7, receiver slot -0x340) to -[PGFIFO CmdNOP:stampValue:withPayload:payloadSize:]
 * @0x7ffb172a33a2, which ignores the payload and signals the stamp.  Selector 0x03 (case @0x7ffb172a88f2, slot -0x270,
 * shared with 0x1f/0x21/0x23-0x24/...) is CmdDeprecated @0x7ffb172a16f8: its stamp faults (guest GPU restart).  The
 * fixtures sent 0x03, which QMetal served as a no-op until b4f4c8ade (FIFO-LABEL-01) followed the reference table. */
#define ROOT_CMD_NOP 0x1eu

#define CHECK(cond, ...) do { \
    checks++; \
    if (cond) { printf("PASS "); } else { printf("FAIL "); failures++; } \
    printf(__VA_ARGS__); putchar('\n'); fflush(stdout); \
} while (0)
/* L124 D-UV-TEST-HOOKS-IN-PROD: the uniq_vgpu_test_* hooks exist only in the test-only plugin */
#define TEST_HOOKS_HINT " (none: a production plugin, built without UNIQ_VGPU_TEST_HOOKS; run --display-ports against " \
    "plugins/uniq-vgpu/uniq-vgpu-test.so, built by make plugins/uniq-vgpu/uniq-vgpu-test.so)"

/* ------------------------------------------- BAR0 callback interposition */
static vfu_region_access_cb_t *bar0_cb;
static size_t bar0_size;
static int bar0_flags, bar0_fd = -2;

int vfu_setup_region(vfu_ctx_t *ctx, int idx, size_t size, vfu_region_access_cb_t *cb,
                     int flags, struct iovec *areas, uint32_t nr, int fd, uint64_t offset)
{
    static int (*real)(vfu_ctx_t *, int, size_t, vfu_region_access_cb_t *, int,
                       struct iovec *, uint32_t, int, uint64_t);

    if (!real) {
        *(void **)&real = dlsym(RTLD_NEXT, "vfu_setup_region");
    }
    if (idx == VFU_PCI_DEV_BAR0_REGION_IDX) {
        bar0_cb = cb;
        bar0_size = size;
        bar0_flags = flags;
        bar0_fd = fd;
    }
    return real(ctx, idx, size, cb, flags, areas, nr, fd, offset);
}

/* ------------------------------------------------ host services double */
static int irq_calls, irq_delivered, frame_calls, cursor_calls;
static int in_quiesce, irq_in_quiesce;
static uint64_t last_seq;
static int refusals, plugin_errors, qmetal_errors, log_lines;
/* PGDevice-reset evidence, counted from the host log (no double on the call):
 *   qmu_reset_done   QMetal's own "QMU_DEVICE_RESET_LIFECYCLE phase=complete" line, i.e. the
 *                    real qmu_session_reset_for_device_reset ran to its end;
 *   plugin_reset_ok  the plugin's "DEVICE_RESET_LIFECYCLE ... qmu_reset_complete" line;
 *   ord_*            ordinal (log line number) of the last such line, to check the order. */
static int qmu_reset_done, plugin_reset_ok, plugin_reset_err, line_seq, ord_plugin_reset, ord_rearm;
/* teardownDisplays, host side: the plugin returned its display mode target before the PGDevice
 * reset and published the mode again after it ("phase=display_republished target=1 restart=0"). */
static int display_republish_ok;
/* DISP-D1 knob: the plugin's "[display] DISP-D1 dest=<0|1> dmabuf=<fd|-1>" line at scanout init (-2 = not seen) */
static int d1_dest_seen = -2, d1_dmabuf_seen = -2;
static char last_refusal[4096];
/* ui_info refusals: the plugin's "[display][WARN] ui_info ... refused: <reason>" lines */
static int ui_info_refusals;
static char last_ui_info_refusal[4096];
/* display-ppi: the plugin's "[display] display-ppi=" (configured list) and "... (display-ppi)" (UI) lines */
static int display_ppi_lines;
static char last_display_ppi[4096];
static pthread_mutex_t host_lock = PTHREAD_MUTEX_INITIALIZER;

/* ---------------------------------- the client's MSI enable (D-SELFTEST-MSI-TRIGGER-INDEX)
 * An irq=msi raise is signalled only while the client has MSI enabled, which the plugin reads as
 * vfu_irq_trigger_index() (D-PVG-MSI-DISABLED-RAISE, qdev-host 1737bb5; reference QEMU hw/display/apple-gfx-pci.m
 * apple_gfx_pci_raise_interrupt: msi_notify only if msi_enabled).  A VM's client enables MSI with
 * SET_IRQS(MSI, TRIGGER, eventfd) (QEMU vfio_msi_enable) and disables it with SET_IRQS(MSI, TRIGGER, DATA_NONE,
 * count 0) (vfio_msi_disable).  The selftest is that client: it connects to the context's socket and sends exactly
 * those requests (vfu_mini_client.h).  The server side of each request runs on a helper thread for that request
 * only, so the context is never served while the main thread drives BAR0 (qdev-host serves both from its one main
 * loop).  host_irq_trigger then signals through the real vfu_irq_trigger(), as qdev-host does. */
static vfu_ctx_t *irq_ctx;        /* atomic: the realized context host_irq_trigger signals through */
static int msi_efd = -1;          /* the client's MSI trigger eventfd */
static bool client_attached;

typedef struct { vfu_ctx_t *ctx; bool attach; int err; } SrvStep;

static void *srv_step(void *arg)  /* the server side of the attach (VERSION) or of one request; at most ~5 s */
{
    SrvStep *s = arg;

    s->err = ETIMEDOUT;
    for (int i = 0; i < 5000; i++) {
        struct pollfd p = { vfu_get_poll_fd(s->ctx), POLLIN, 0 };
        int r = s->attach ? vfu_attach_ctx(s->ctx) : vfu_run_ctx(s->ctx);

        if (s->attach ? r == 0 : r > 0) {
            s->err = 0;
            break;
        }
        if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
            s->err = errno;
            break;
        }
        (void)poll(&p, 1, 1);
    }
    return NULL;
}

/* vfu_mini_connect() with a 5 s receive bound, so a server that never answers ends the run (recv_all exits) */
static int client_attach(vfu_ctx_t *ctx, const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    struct timeval tv = { 5, 0 };
    SrvStep a = { ctx, true, 0 };
    pthread_t t;
    int pe;

    /* the server step must run before the client's exchange starts: a thread that cannot start is a setup failure,
     * reported with its own error, and no connection is made */
    if ((pe = pthread_create(&t, NULL, srv_step, &a)) != 0) {
        fprintf(stderr, "client: attach: pthread_create: %s\n", strerror(pe));
        return -pe;
    }
    sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", path);
    if (sock < 0 || setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) < 0 ||
        connect(sock, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        fprintf(stderr, "client: connect %s: %s\n", path, strerror(errno));
        exit(2);
    }
    msg_id = 0;
    negotiate();
    pthread_join(t, NULL);
    client_attached = a.err == 0;
    return a.err ? -a.err : 0;
}

/* The client enables (on) or disables MSI on ctx: 0, or -errno (a setup failure or the server's error first) */
static int client_msi(vfu_ctx_t *ctx, const char *path, bool on)
{
    SrvStep s = { ctx, false, 0 };
    pthread_t t;
    int r;

    if (!client_attached && (r = client_attach(ctx, path)) < 0) {
        return r;
    }
    /* an enable needs its eventfd before any request: with msi_efd == -1 TRIGGER would encode DATA_NONE, count 0 (a
     * disable), whose successful reply would read as a successful enable */
    if (on && msi_efd < 0 && (msi_efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)) < 0) {
        r = -errno;
        fprintf(stderr, "client: MSI enable: eventfd: %s\n", strerror(-r));
        return r;
    }
    if ((r = pthread_create(&t, NULL, srv_step, &s)) != 0) {
        fprintf(stderr, "client: MSI %s: pthread_create: %s\n", on ? "enable" : "disable", strerror(r));
        return -r;
    }
    r = TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, on ? msi_efd : -1) < 0 ? -errno : 0;
    pthread_join(t, NULL);
    return s.err ? -s.err : r;
}

/* A counter from the plugin's backend report ("key=N"), or -1 */
static long long report_count(const qdp_device_ops *ops, void *priv, const char *key)
{
    char rep[4096] = "";
    const char *p;

    if (!ops->backend_report || !ops->backend_report(priv, rep, sizeof(rep)) || !(p = strstr(rep, key))) {
        return -1;
    }
    return strtoll(p + strlen(key), NULL, 10);
}

static int host_irq_trigger(void *host, uint32_t subindex)
{
    vfu_ctx_t *c = __atomic_load_n(&irq_ctx, __ATOMIC_ACQUIRE);
    int rc = -EINVAL;

    /* as qdev-host's host_irq_trigger: the real vfu_irq_trigger() once the context is realized; ENOENT (the client
     * set no eventfd for the index) is -EINVAL; irq_delivered counts the signalled ones (qdev-host's irq_ok) */
    if (c) {
        rc = vfu_irq_trigger(c, subindex) < 0 ? (errno == ENOENT ? -EINVAL : -errno) : 0;
    }
    pthread_mutex_lock(&host_lock);
    irq_calls++;
    irq_in_quiesce += in_quiesce;
    if (!rc) {
        irq_delivered++;
    }
    pthread_mutex_unlock(&host_lock);
    return rc;
}

static void host_frame_ready(void *host, const qdp_frame_info *f)
{
    pthread_mutex_lock(&host_lock);
    frame_calls++;
    last_seq = f->seq;
    pthread_mutex_unlock(&host_lock);
}

/* L118 U6b-1: qdp v5 frame_ready_port, counted per port; the plugin's slot lines ("[uniq-vgpu-ml][display] slot ..."),
 * from the host log and, for setup-time lines, from stderr (banner_reader) */
static int port_frames[17];
static char slot_lines[65536];
static void host_frame_ready_port(void *host, uint32_t port, const qdp_frame_info *f)
{
    (void)host; (void)f;
    pthread_mutex_lock(&host_lock);
    port_frames[port < 16 ? port : 16]++;
    pthread_mutex_unlock(&host_lock);
}
static void slot_line_locked(const char *line, size_t n)
{
    size_t have = strlen(slot_lines);
    if (have + n + 2 < sizeof(slot_lines)) {
        memcpy(slot_lines + have, line, n);
        slot_lines[have + n] = '\n';
        slot_lines[have + n + 1] = 0;
    }
}

static void host_cursor_changed(void *host)
{
    pthread_mutex_lock(&host_lock);
    cursor_calls++;
    pthread_mutex_unlock(&host_lock);
}

static void host_log(void *host, int level, const char *fmt, ...)
{
    char line[4096];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&host_lock);
    log_lines++;
    line_seq++;
    if (strstr(line, "QMU_DEVICE_RESET_LIFECYCLE phase=complete status=0")) {
        qmu_reset_done++;
    }
    if (strstr(line, "[uniq-vgpu-ml] DEVICE_RESET_LIFECYCLE type=") &&
        strstr(line, "phase=qmu_reset_complete")) {
        plugin_reset_ok++;
        ord_plugin_reset = line_seq;
    }
    if (strstr(line, "[uniq-vgpu-ml][reset][ERROR]")) {
        plugin_reset_err++;
    }
    if (strstr(line, "DEVICE_RESET_LIFECYCLE") &&
        strstr(line, "phase=display_republished target=1 restart=0")) {
        display_republish_ok++;
    }
    if (strstr(line, "firmware PCI identity") && strstr(line, "armed (")) {
        ord_rearm = line_seq;
    }
    if (strstr(line, "[uniq-vgpu-ml][display] DISP-D1 dest=")) {
        (void)sscanf(strstr(line, "dest="), "dest=%d dmabuf=%d", &d1_dest_seen, &d1_dmabuf_seen);
    }
    if (strstr(line, "[uniq-vgpu-ml][display] display-ppi=") || strstr(line, "(display-ppi)")) {
        display_ppi_lines++;
        snprintf(last_display_ppi, sizeof(last_display_ppi), "%s", line);
    }
    if (strstr(line, "[uniq-vgpu-ml][display] slot") || strstr(line, "[uniq-vgpu-ml][display][WARN] display-ports=")) {
        slot_line_locked(line, strlen(line));
    }
    if (strstr(line, "[uniq-vgpu-ml][display][WARN] ui_info ") && strstr(line, " refused: ")) {
        ui_info_refusals++;
        snprintf(last_ui_info_refusal, sizeof(last_ui_info_refusal), "%s", line);
    }
    if (strstr(line, "[uniq-vgpu-ml][memory][ERROR]")) {
        refusals++;
        snprintf(last_refusal, sizeof(last_refusal), "%s", line);
    } else if (strstr(line, "[uniq-vgpu-ml][qmetal][ERROR]")) {
        qmetal_errors++;
    } else if (strstr(line, "[ERROR]")) {
        plugin_errors++;
    }
    pthread_mutex_unlock(&host_lock);
    fprintf(stderr, "host-log[%d] %s\n", level, line);
}

/* ------ live banner capture: libmlapi prints "[qmetal] libmlapi built ..."
 * straight to stderr (its default sink, bypassing the log callback), so to
 * prove the NEW build's banner is live after a reload we tee the process's own
 * stderr through a pipe and scan it for the banner line. */
static char live_banner[256];
static int banner_real_err = -1;
static void *banner_reader(void *arg)
{
    int rfd = (int)(intptr_t)arg;
    char buf[8192];
    ssize_t n;
    while ((n = read(rfd, buf, sizeof(buf) - 1)) > 0) {
        if (banner_real_err >= 0) { (void)!write(banner_real_err, buf, n); }
        buf[n] = 0;
        /* setup-time plugin lines go to stderr (the host log opens when setup returns) */
        char *d = strstr(buf, "[uniq-vgpu-ml][display] display-ppi=");
        if (d) {
            char *e = strchr(d, '\n');
            pthread_mutex_lock(&host_lock);
            display_ppi_lines++;
            snprintf(last_display_ppi, sizeof(last_display_ppi), "%.*s", e ? (int)(e - d) : 400, d);
            pthread_mutex_unlock(&host_lock);
        }
        for (char *l = strstr(buf, "[uniq-vgpu-ml][display] slot frames:"); l;
             l = strstr(l + 1, "[uniq-vgpu-ml][display] slot frames:")) {
            char *e = strchr(l, '\n');
            pthread_mutex_lock(&host_lock);
            slot_line_locked(l, e ? (size_t)(e - l) : strlen(l));
            pthread_mutex_unlock(&host_lock);
        }
        for (char *l = strstr(buf, "[uniq-vgpu-ml][display][WARN] display-ports="); l;
             l = strstr(l + 1, "[uniq-vgpu-ml][display][WARN] display-ports=")) {
            char *e = strchr(l, '\n');
            pthread_mutex_lock(&host_lock);
            slot_line_locked(l, e ? (size_t)(e - l) : strlen(l));
            pthread_mutex_unlock(&host_lock);
        }
        char *b = strstr(buf, "libmlapi built");
        if (b) {
            char *e = strchr(b, '\n');
            pthread_mutex_lock(&host_lock);
            snprintf(live_banner, sizeof(live_banner), "%.*s", e ? (int)(e - b) : 200, b);
            pthread_mutex_unlock(&host_lock);
        }
    }
    return NULL;
}
static void banner_capture_start(void)
{
    int pfd[2];
    pthread_t t;
    fflush(stderr);
    banner_real_err = dup(2);
    if (pipe(pfd) != 0) { return; }
    dup2(pfd[1], 2);
    close(pfd[1]);
    setvbuf(stderr, NULL, _IONBF, 0);
    pthread_create(&t, NULL, banner_reader, (void *)(intptr_t)pfd[0]);
    pthread_detach(t);
}
static void get_live_banner(char *out, size_t len)
{
    pthread_mutex_lock(&host_lock);
    snprintf(out, len, "%s", live_banner);
    pthread_mutex_unlock(&host_lock);
}

static int get_int(int *v)
{
    int r;

    pthread_mutex_lock(&host_lock);
    r = *v;
    pthread_mutex_unlock(&host_lock);
    return r;
}

/* L118 U6b-1: wait (at most ms) until a plugin slot line contains needle */
static bool wait_slot_line(const char *needle, int ms)
{
    for (int i = 0; i <= ms; i++) {
        pthread_mutex_lock(&host_lock);
        bool seen = strstr(slot_lines, needle) != NULL;
        pthread_mutex_unlock(&host_lock);
        if (seen) {
            return true;
        }
        usleep(1000);
    }
    return false;
}

/* The plugin logs from its own writer thread: wait (at most 2 s) until more
 * than n ui_info refusal lines were seen, and copy the last one. */
static bool wait_ui_info_refusal(int n, char *out, size_t len)
{
    for (int i = 0; i < 2000; i++) {
        bool seen;

        pthread_mutex_lock(&host_lock);
        seen = ui_info_refusals > n;
        if (seen) {
            snprintf(out, len, "%s", last_ui_info_refusal);
        }
        pthread_mutex_unlock(&host_lock);
        if (seen) {
            return true;
        }
        usleep(1000);
    }
    snprintf(out, len, "(no refusal line within 2 s)");
    return false;
}

/* ------------------------------------------------------------- helpers */
static uint32_t rd(uint32_t off)
{
    uint32_t v = 0xdeadbeef;

    bar0_cb(NULL, (char *)&v, 4, off, false);
    return v;
}

static void wr(uint32_t off, uint32_t v)
{
    bar0_cb(NULL, (char *)&v, 4, off, true);
}

/* device log lines arrive through the plugin's asynchronous log writer */
static int wait_refusals(int want)
{
    for (int i = 0; i < 500 && get_int(&refusals) < want; i++) {
        usleep(1000);
    }
    usleep(20000);   /* and nothing beyond it */
    return get_int(&refusals);
}

/* --------------------------------------------- reload residue (D-RELOAD-RESIDUE / R5)
 * Per-process resources a retired libmlapi instance may keep after its reload:
 * threads, resident memory (anonymous = heap/stacks; file = mapped code), the
 * mappings of retired unique-SONAME copies, and the GPU device fds that a live
 * VkInstance/VkDevice holds (RADV: /dev/dri/renderD*, NVIDIA: /dev/nvidia*). */
#define RESIDUE_WARM_CYCLES 3
#define RESIDUE_MIN_CYCLES 13
#define RESIDUE_RSS_KB_PER_CYCLE 1024
struct residue {
    long threads, rss_kb, anon_kb, file_kb;
    int copy_maps, gpu_fds;
};

static long status_kb(const char *text, const char *key)
{
    const char *p = strstr(text, key);
    return p ? strtol(p + strlen(key), NULL, 10) : -1;
}

static void sample_residue(struct residue *o)
{
    char buf[8192], line[1024], path[64], link[256];
    FILE *f;
    size_t n;

    memset(o, 0, sizeof(*o));
    f = fopen("/proc/self/status", "r");
    n = f ? fread(buf, 1, sizeof(buf) - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    o->threads = status_kb(buf, "\nThreads:");
    o->rss_kb = status_kb(buf, "\nVmRSS:");
    o->anon_kb = status_kb(buf, "\nRssAnon:");
    o->file_kb = status_kb(buf, "\nRssFile:");
    f = fopen("/proc/self/maps", "r");
    while (f && fgets(line, sizeof(line), f)) {
        if (strstr(line, ".pvgns")) o->copy_maps++;
    }
    if (f) fclose(f);
    for (int fd = 0; fd < 4096; fd++) {
        ssize_t l;
        snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
        l = readlink(path, link, sizeof(link) - 1);
        if (l <= 0) continue;
        link[l] = 0;
        if (!strncmp(link, "/dev/dri/", 9) || !strncmp(link, "/dev/nvidia", 11)) o->gpu_fds++;
    }
}

static void print_residue(const char *when, int cycle, const struct residue *r)
{
    printf("INFO reload-residue %s cycle=%d threads=%ld rss_kb=%ld anon_kb=%ld file_kb=%ld "
           "copy_maps=%d gpu_fds=%d\n", when, cycle, r->threads, r->rss_kb, r->anon_kb,
           r->file_kb, r->copy_maps, r->gpu_fds);
    fflush(stdout);
}

static double now_s(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static bool wait_reg(uint32_t off, uint32_t want, double timeout_s)
{
    double end = now_s() + timeout_s;

    while (now_s() < end) {
        if (rd(off) == want) {
            return true;
        }
        usleep(1000);
    }
    return rd(off) == want;
}

/* ------------------------------------------------- reload proof (L-WARMSWAP-INPROC-RELOAD)
 * Mint a BANNER-DISTINGUISHABLE, ABI-identical libmlapi copy for reload cycle
 * `cycle` from a golden build: copy it into a private per-instance directory
 * (so its $ORIGIN RUNPATH resolves its own fresh libair2spirv/libMetal), then
 * overwrite the compiled-in build MARKER (QMETAL_BUILD_MARKER, CMake default
 * "20260402_1308_FORCE_REBUILD_V3", fixed length) with a cycle-distinct value.
 * The golden is the SAME libmlapi the plugin is built and booted against (the
 * production session ABI), so the fixture no longer pins a historical build's
 * git hash (it required ae78d0ef's "2994552d"; main's builds carry a 9-char
 * short hash): the git field is left as built and only the marker, which the
 * per-cycle NEW-banner check matches, is rewritten.  Each load of the result
 * is an independent co-resident instance whose live banner differs from every
 * other.  Returns a malloc'd path to the minted libmlapi.so, or NULL. */
static int mint_replace(uint8_t *buf, size_t n, const char *from, const char *to)
{
    size_t fl = strlen(from), tl = strlen(to);
    if (fl != tl) { return -2; }           /* must be in-place (same length) */
    for (size_t i = 0; i + fl <= n; i++) {
        if (!memcmp(buf + i, from, fl)) { memcpy(buf + i, to, tl); return 0; }
    }
    return -1;                             /* not found */
}

static int rm_tree_entry(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
    (void)st; (void)flag; (void)ftw;
    (void)remove(path);
    return 0;
}

/* remove this run's own /tmp tree (tmpfs is RAM): depth-first, symlinks not followed */
static void rm_tree(const char *path)
{
    if (path && path[0]) {
        (void)nftw(path, rm_tree_entry, 16, FTW_DEPTH | FTW_PHYS);
    }
}

static char *mint_instance(const char *golden, const char *sibdir, int cycle,
                           const char *root, char *marker_out, size_t marker_len)
{
    char dir[512], out[640], link[640], tgt[640];
    const char *sibs[] = { "libair2spirv.so.1", "libair2spirv.so", "libMetal.so" };
    char marker[31];
    uint8_t *buf;
    long n;
    FILE *f;

    snprintf(dir, sizeof(dir), "%s/inst-%02d", root, cycle);
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) { return NULL; }
    for (size_t i = 0; i < sizeof(sibs) / sizeof(sibs[0]); i++) {
        snprintf(tgt, sizeof(tgt), "%s/%s", sibdir, sibs[i]);
        snprintf(link, sizeof(link), "%s/%s", dir, sibs[i]);
        if (access(tgt, F_OK) == 0) { unlink(link); (void)symlink(tgt, link); }
    }
    f = fopen(golden, "rb");
    if (!f) { return NULL; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n);
    if (!buf || fread(buf, 1, n, f) != (size_t)n) { free(buf); fclose(f); return NULL; }
    fclose(f);

    /* cycle-distinct, fixed-length marker; the golden must carry main's banner
     * format and the default build marker (else the mint is refused, loudly) */
    snprintf(marker, sizeof(marker), "RELOADCYCLE_%02d_INPROC_WARMSWAP", cycle); /* 30 chars */
    if (strlen(marker) != 30 ||
        !memmem(buf, n, "libmlapi built %s git=%s marker=%s", 34) ||
        mint_replace(buf, n, "20260402_1308_FORCE_REBUILD_V3", marker)) {
        fprintf(stderr, "mint: %s lacks the libmlapi banner format or the default build marker\n",
                golden);
        free(buf); return NULL;
    }
    snprintf(out, sizeof(out), "%s/libmlapi.so", dir);
    f = fopen(out, "wb");
    if (!f || fwrite(buf, 1, n, f) != (size_t)n) { if (f) fclose(f); free(buf); return NULL; }
    fclose(f);
    free(buf);
    if (marker_out) { snprintf(marker_out, marker_len, "%s", marker); }
    return strdup(out);
}

/* Step 10g fixture (D-ARM64-DISPLAY-PHYSICAL-SIZE): rename an export of a minted libmlapi copy in place,
 * inside its .dynstr only (same length, last character -> 'X'), so dlsym finds no export of that name
 * while every other export binds as before.  The caller picks an export the library never reaches
 * through a relocation, so the copy still loads with RTLD_NOW.  0, or -1 when the name is not exactly
 * once in .dynstr. */
static int hide_dynstr_export(const char *path, const char *name)
{
    const size_t nl = strlen(name);
    uint8_t *buf = NULL;
    long n;
    int found = 0, r = -1;
    FILE *f = fopen(path, "r+b");

    if (!f) { return -1; }
    fseek(f, 0, SEEK_END); n = ftell(f); fseek(f, 0, SEEK_SET);
    buf = malloc(n);
    if (!buf || fread(buf, 1, n, f) != (size_t)n || n < (long)sizeof(Elf64_Ehdr)) { goto out; }
    {
        const Elf64_Ehdr *eh = (const Elf64_Ehdr *)buf;
        if (memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS64 ||
            eh->e_shoff + (uint64_t)eh->e_shnum * sizeof(Elf64_Shdr) > (uint64_t)n) { goto out; }
        const Elf64_Shdr *sh = (const Elf64_Shdr *)(buf + eh->e_shoff);
        for (unsigned i = 0; i < eh->e_shnum; i++) {
            if (sh[i].sh_type != SHT_DYNSYM || sh[i].sh_link >= eh->e_shnum) { continue; }
            const Elf64_Shdr *ds = &sh[sh[i].sh_link];
            if (ds->sh_offset + ds->sh_size > (uint64_t)n) { goto out; }
            uint8_t *t = buf + ds->sh_offset, *hit = NULL;
            for (uint64_t o = 1; o + nl < ds->sh_size; o++) {
                if (t[o - 1] == 0 && t[o + nl] == 0 && !memcmp(t + o, name, nl)) { hit = t + o; found++; }
            }
            if (found == 1) {
                hit[nl - 1] = 'X';
                fseek(f, 0, SEEK_SET);
                r = fwrite(buf, 1, n, f) == (size_t)n ? 0 : -1;
            }
            break;
        }
    }
out:
    free(buf);
    fclose(f);
    return r;
}

#define MiB (1024ull * 1024)
#define GUEST_FILE_SIZE (64 * MiB)
/* Reset evidence snapshot: wait briefly for the log writer thread, then read the counters. */
static int reset_done_count(void)
{
    usleep(150 * 1000);
    pthread_mutex_lock(&host_lock);
    int n = qmu_reset_done;
    pthread_mutex_unlock(&host_lock);
    return n;
}

/* The kext's boot register sequence as QMetal sees it on a cold boot (oracle: cold-boot log
 * lines 63-1034 of evidence/runs/vm118-retire-old-bundle-20261118T102554Z/host-run/
 * qdev-host-vm118.log): IOSFC_ENABLE, IOSFC TASK_PFN (createTask -> IOSFC_READY),
 * PROTOCOL_VERSION (-> GFX_INIT), the root FIFO tuple, FIFO_ENABLE (-> GFX_READY).  Returns the
 * PROTOCOL_VERSION readback (6 = accepted, 0x80000006 = rejected feedback).  The IOSFC_MAP_ADDR
 * framebuffer map of the real boot is NOT driven here (coverage gap, see the commit message). */
static uint32_t fw_boot_sequence(uint64_t task_gpa, uint64_t shared_gpa, uint64_t fifo_gpa)
{
    uint32_t pv;

    wr(PVG_REG_IOSFC_ENABLE, 1);
    wr(PVG_REG_IOSFC_TASK_PFN, (uint32_t)(task_gpa >> 12));
    wr(PVG_REG_IOSFC_TASK_SIZE, 0x1000);
    wr(PVG_REG_PROTOCOL_VERSION, 6);
    pv = rd(PVG_REG_PROTOCOL_VERSION);
    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(shared_gpa >> 12));
    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
    wr(PVG_REG_FIFO_OFFSET, 0x1000);
    wr(PVG_REG_FIFO_SIZE, 0x10000);
    wr(PVG_REG_FIFO_ENABLE, 1);
    return pv;
}

/* As wait_ui_info_refusal, for the display-ppi lines. */
static bool wait_display_ppi_line(int n, char *out, size_t len)
{
    for (int i = 0; i < 2000; i++) {
        bool seen;

        pthread_mutex_lock(&host_lock);
        seen = display_ppi_lines > n;
        if (seen) {
            snprintf(out, len, "%s", last_display_ppi);
        }
        pthread_mutex_unlock(&host_lock);
        if (seen) {
            return true;
        }
        usleep(1000);
    }
    snprintf(out, len, "(no display-ppi line within 2 s)");
    return false;
}

static void reset_deadlock_watchdog(int sig)
{
    (void)sig;
    printf("FAIL reset under quiesce did not return within the watchdog (wait cycle)\n");
    fflush(stdout);
    _exit(2);
}

static const char *inflight_phase = "?";
static void reload_inflight_watchdog(int sig)
{
    (void)sig;
    printf("FAIL in-flight reload: %s did not return within the watchdog (wait cycle)\n", inflight_phase);
    fflush(stdout);
    _exit(2);
}

#define A_IOVA 0ull                   /* [0, 48 MiB) at file offset 0 */
#define A_LEN (48 * MiB)
#define B_IOVA 0x100000000ull         /* [4 GiB, +16 MiB) at file offset 48 MiB */
#define B_LEN (16 * MiB)
#define B_FILE_OFF (48 * MiB)
#define C_IOVA 0xc0000000ull          /* 1 MiB without fd (message DMA only) */
#define C_LEN (1 * MiB)
#define D_IOVA 0x200000000ull         /* registered after the quiesce test */

int main(int argc, char **argv)
{
    const char *plugin = argc > 1 ? argv[1] : "plugins/uniq-vgpu/uniq-vgpu.so";
    unsigned personality = 0;
    bool fw_identity = false;
    char sock[256], args[1024], cache[256];
    qdp_host_ops host_ops = {
        .size = sizeof(host_ops), .host = NULL, .irq_trigger = host_irq_trigger,
        .frame_ready = host_frame_ready, .cursor_changed = host_cursor_changed,
        .log = host_log, .frame_ready_port = host_frame_ready_port,
    };
    qdp_host_env env = { .size = sizeof(env), .host_ops = &host_ops };
    const qdp_device_ops *ops;
    qdp_plugin_v1_fn fn;
    vfu_ctx_t *ctx;
    void *priv = NULL, *h;
    uint8_t *cfg, *guest;
    int memfd, r;
    double t0;

    if (argc > 3 && !strcmp(argv[2], "--personality")) {
        personality = strtoul(argv[3], NULL, 0);
    }
    /* --display-ppi N: the stock personality (0xeeee) with display-ppi=N (D-ARM64-DISPLAY-PHYSICAL-SIZE) */
    unsigned display_ppi = 0;
    if (argc > 3 && !strcmp(argv[2], "--display-ppi")) {
        display_ppi = strtoul(argv[3], NULL, 0);
        personality = 0xeeee;
    }
    if (argc > 2 && !strcmp(argv[2], "--fw-identity")) {
        fw_identity = true;
        personality = 0xeee1;
    }
    /* --display-ports N GOLDEN (lane L118 U6a): the stock personality with display-ports=N (N >= 3); the guest sees
     * N display ports (0x122C); slots 1..N-1 start without a display; qdp v5 display_attach / display_detach connect
     * and disconnect them; after an in-process reload to a minted copy of GOLDEN (the libmlapi the plugin loads) each
     * slot is what it was before.  Oracle: qdp.h v5 (the operations and their results), qmetal_unified.h (MMIO 0x122C
     * is the configured display_port_count; every port of a new Session starts attached, so an empty slot after the
     * reload shows that the plugin re-applied its detach). */
    unsigned display_ports = 0;
    const char *display_ports_golden = NULL;
    /* --panel-modes (L130 PANEL-MODES-01): the stock personality; the host's description of the primary display's
     * monitor (qdp v5 display_attach on port 0: the --kms panel's guest list) becomes port 0's list on the real
     * Session, read back through the EFI mode registers (IOSFC_DATA serves port 0's list: qmetal_unified.h
     * qmu_display_set_mode_list); a UI size request is not followed while it is in force (reference QEMU apple-gfx.m
     * has no ui_info handler: the configured list stands); attaching it again (display-reconnect) is accepted. */
    const bool panel_modes = argc > 2 && !strcmp(argv[2], "--panel-modes");
    if (panel_modes) {
        personality = 0xeeee;
    }
    if (argc > 4 && !strcmp(argv[2], "--display-ports")) {
        display_ports = strtoul(argv[3], NULL, 0);
        display_ports_golden = argv[4];
        personality = 0xeeee;
    }
    /* L118 U6b-1 R4 (U6b-1 R3 ruling findings 1 and 2), after any mode: --old-host-ops: the host's qdp_host_ops is the
     * original v2 prefix (it ends after log; no frame_ready_port), as an older qdev-host passes it; --old-header: this
     * plugin was built with a QMetal header without the per-port display callback record.  Oracle: qdp.h (the v2
     * prefix is what setup requires; frame_ready_port is optional) and the plugin's documented fallback: port 0 serves
     * and the slots export no frames, logged once with the reason (the header reason wins, it is decided at build). */
    bool old_host_ops = false, old_header = false;
    for (int i = 2; i < argc; i++) {
        old_host_ops |= !strcmp(argv[i], "--old-host-ops");
        old_header |= !strcmp(argv[i], "--old-header");
    }
    if (old_host_ops) {
        host_ops.size = offsetof(qdp_host_ops, frame_ready_port);
        host_ops.frame_ready_port = NULL;
    }
    const char *slots_unexported = old_header ? "the QMetal header this plugin was built with has no per-port display "
                                                "callback record"
                                 : old_host_ops ? "the host has no qdp v5 frame_ready_port" : NULL;
    /* --reload N GOLDEN : after the boot sequence, run N in-process real-renderer
     * reload cycles against banner-distinct copies of GOLDEN (the base libmlapi). */
    int reload_n = 0; const char *reload_golden = NULL;
    for (int i = 2; i + 2 < argc + 1 && i < argc; i++) {
        if (!strcmp(argv[i], "--reload") && i + 2 < argc) {
            reload_n = atoi(argv[i + 1]);
            reload_golden = argv[i + 2];
        }
    }
    /* --reload-noapi LIB : a libmlapi WITHOUT the suspend/resume API (an older
     * build) for step 10e's rollback check. */
    const char *reload_noapi = NULL;
    for (int i = 2; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--reload-noapi")) reload_noapi = argv[i + 1];
    }
    /* --reload-unloadable LIB : a successor whose dlopen fails (undefined symbol,
     * plugins/uniq-vgpu/stub_unloadable.so) for step 10f (D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK). */
    const char *reload_unloadable = NULL;
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--reload-unloadable")) reload_unloadable = argv[i + 1];
    }
    /* --reload-gpu (with --reload CYCLES GOLDEN, GOLDEN exporting qmu_get_private_physical_gpu_v1): step 10h,
     * B13-G1/G4 - the reload target's ",gpu=SEL" suffix and the backend report's physical-GPU tokens. */
    bool reload_gpu = false, reload_gpu_absent = false;
    for (int i = 1; i < argc; i++) {
        reload_gpu |= !strcmp(argv[i], "--reload-gpu");
        reload_gpu_absent |= !strcmp(argv[i], "--reload-gpu-absent");   /* 10i: GOLDEN WITHOUT the table */
    }
    /* --reload-gpu-rollback TBL (with --reload CYCLES GOLDEN, GOLDEN WITHOUT the table, TBL a libmlapi WITH it): step
     * 10j - a ",gpu=" successor that is created and then refuses the state rolls back under the PREVIOUS selector. */
    const char *reload_gpu_rollback = NULL;
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--reload-gpu-rollback")) reload_gpu_rollback = argv[i + 1];
    }
    /* --reload-ppi-noexport N : boot with display-ppi=N and, in step 10g, reload to a bindable successor
     * (a copy of GOLDEN) without qmu_display_set_mode_list (D-ARM64-DISPLAY-PHYSICAL-SIZE). */
    unsigned reload_ppi_noexport = 0;
    for (int i = 1; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--reload-ppi-noexport")) reload_ppi_noexport = strtoul(argv[i + 1], NULL, 0);
    }
    /* --reload-mapper refuse|handover : step 10e-m (D-MAPPER-RELOAD) with a live iosfc_mapper
     * mapping.  "refuse": the loaded library refuses will_suspend with live mappings (QMetal
     * before the mapper hand-over): the reload must be refused (-EBUSY) and the old Session keep
     * serving.  "handover": the library hands the mapper over: the reload succeeds and the new
     * Session serves the mapping. */
    /* --arm64-route (F1-P1-B / L118): the arm64 stock route (0xeeee, 16 KiB pages) at its configured ceiling.  The
     * mapper section then expects QMetal's arm64 placement (window 0x3000, qmu_iosurface_mapper.h ARM64_WINDOW_BASE)
     * and GPU register 0x1234 (guestDisplayPortConnectionTypes; host 25G83 0x22c75b358: w & 3 before a version with
     * byte 0x3b is accepted; the descriptor value is 0) where the 0x1230 window was. */
    bool arm64_route = false;
    for (int i = 2; i < argc; i++) {
        arm64_route |= !strcmp(argv[i], "--arm64-route");
    }
    const char *reload_mapper = NULL;
    for (int i = 2; i + 1 < argc; i++) {
        if (!strcmp(argv[i], "--reload-mapper")) reload_mapper = argv[i + 1];
    }
    /* --a64v-reload GOLDEN : the ARM64-G2 successor guard on the real library (H-QMETAL-API, see step A64V) */
    const char *a64v_golden = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--a64v-reload")) {
            continue;
        }
        if (i + 1 == argc || !argv[i + 1][0] || !strncmp(argv[i + 1], "--", 2)) {
            fprintf(stderr, "selftest: --a64v-reload requires a GOLDEN library path\n");
            return 2;
        }
#if SELFTEST_HAVE_A64V
        a64v_golden = argv[++i];
#else
        fprintf(stderr, "selftest: --a64v-reload requires the QMetal ARM64-G2 verdict headers\n");
        return 1;
#endif
    }
    setvbuf(stdout, NULL, _IOLBF, 0);

    /* 1. plugin ABI */
    h = dlopen(plugin, RTLD_NOW | RTLD_LOCAL);
    CHECK(h != NULL, "dlopen %s%s%s", plugin, h ? "" : ": ", h ? "" : dlerror());
    if (!h) {
        return 1;
    }
    fn = (qdp_plugin_v1_fn)dlsym(h, QDP_PLUGIN_SYMBOL);
    ops = fn ? fn() : NULL;
    CHECK(ops && ops->abi_version >= 3 && !strcmp(ops->name, "uniq-vgpu"),
          "qdp_plugin_v1: abi %u name %s", ops ? ops->abi_version : 0, ops ? ops->name : "-");
    if (!ops) {
        return 1;
    }
    CHECK((ops->flags & QDP_F_PLUGIN_DAMAGE) && ops->quiesce && ops->resume &&
          ops->dma_register && ops->dma_unregister && ops->get_scanout && ops->get_cursor &&
          ops->reset && ops->teardown && ops->ui_info,
          "v2 ops and the v3 ui_info present, QDP_F_PLUGIN_DAMAGE set");

#if SELFTEST_HAVE_A64V
    if (a64v_golden) {
        const bool supported = ops && ops->abi_version >= 4 && ops->reload && ops->backend_report;
        CHECK(supported, "A64V: plugin exposes qdp v4 reload + backend_report (abi %u)", ops ? ops->abi_version : 0);
        if (!supported) {
            fprintf(stderr, "selftest: --a64v-reload requires plugin ABI 4 with reload and backend_report\n");
            return 1;
        }
    }
#endif

    /* 2. setup on a real vfu context */
    snprintf(sock, sizeof(sock), "/tmp/uniq-vgpu-selftest-%d.sock", getpid());
    snprintf(cache, sizeof(cache), "/tmp/uniq-vgpu-selftest-%d.cache", getpid());
    mkdir(cache, 0700);
    ctx = vfu_create_ctx(VFU_TRANS_SOCK, sock, LIBVFIO_USER_FLAG_ATTACH_NB, NULL,
                         VFU_DEV_TYPE_PCI);
    CHECK(ctx != NULL, "vfu_create_ctx %s", sock);
    if (!ctx) {
        return 1;
    }
    if (fw_identity) {
        /* one of the pair alone is refused before any device state exists */
        snprintf(args, sizeof(args), "log=host,vendor-id=0x1b36,device-id=0xeee1,fw-vendor-id=0x106b,"
                 "spirv_cache_dir=%s", cache);
        r = ops->setup(ctx, args, &env, &priv);
        CHECK(r == -EINVAL && !priv, "fw-vendor-id without fw-device-id refused (%d)", r);
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=0,log=host,"
                 "vendor-id=0x1b36,device-id=0xeee1,fw-vendor-id=0x106b,fw-device-id=0xeeee,"
                 "spirv_cache_dir=%s", cache);
    } else if (display_ppi) {
        banner_capture_start();   /* the realize-time display-ppi line goes to stderr */
        /* refused before any device state: not a whole number >= 1, or beyond the page's 65535 mm */
        static const char *bad[] = { "display-ppi=0", "display-ppi=abc", "display-ppi=1.5",
                                     "xres=2581,yres=1080,display-ppi=1" };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            snprintf(args, sizeof(args), "log=host,%s,spirv_cache_dir=%s", bad[i], cache);
            r = ops->setup(ctx, args, &env, &priv);
            CHECK(r == -EINVAL && !priv, "setup with %s refused (%d)", bad[i], r);
        }
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=0,"
                 "log=host,device-id=0x%x,display-ppi=%u,spirv_cache_dir=%s", personality, display_ppi, cache);
    } else if (display_ports) {
        banner_capture_start();   /* L118 U6b-1: the realize-time "slot frames:" line goes to stderr */
        /* refused before any device state: not a whole number in 1..16 (QMetal's kQmuDisplayPortCapacity) */
        static const char *bad[] = { "display-ports=0", "display-ports=17", "display-ports=abc", "display-ports=2x" };
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            snprintf(args, sizeof(args), "log=host,%s,spirv_cache_dir=%s", bad[i], cache);
            r = ops->setup(ctx, args, &env, &priv);
            CHECK(r == -EINVAL && !priv, "setup with %s refused (%d)", bad[i], r);
        }
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=0,log=host,device-id=0x%x,"
                 "display-ports=%u,exit-on-disconnect=off,spirv_cache_dir=%s", personality, display_ports, cache);
    } else if (a64v_golden || arm64_route) {
        /* the arm64 stock route: device id 0xeeee with 16 KiB guest pages (ARM64-PVG-CHANNEL-01) */
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=0,log=host,device-id=0xeeee,"
                 "guest-page-shift=14,exit-on-disconnect=off,spirv_cache_dir=%s", cache);
    } else if (personality) {
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=0,"
                 "log=host,device-id=0x%x,spirv_cache_dir=%s", personality, cache);
    } else {
        snprintf(args, sizeof(args), "xres=1920,yres=1080,vram_size_mb=256,debug=1,"
                 "log=host,exit-on-disconnect=off,spirv_cache_dir=%s", cache);
        if (reload_ppi_noexport) {
            size_t l = strlen(args);
            snprintf(args + l, sizeof(args) - l, ",display-ppi=%u", reload_ppi_noexport);
        }
    }
    printf("INFO setup args: %s\n", args);
    t0 = now_s();
    r = ops->setup(ctx, args, &env, &priv);
    CHECK(r == 0 && priv, "setup returned %d in %.2f s (QMetal session created)", r, now_s() - t0);
    if (r) {
        return 1;
    }
    CHECK(bar0_cb && bar0_size == 0x4000 && bar0_fd == -1 &&
          bar0_flags == (VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM),
          "BAR0: %zu bytes, flags 0x%x (RW|MEM: 32-bit, non-prefetchable), fd %d (trapped)",
          bar0_size, bar0_flags, bar0_fd);
    r = vfu_realize_ctx(ctx);
    CHECK(r == 0, "vfu_realize_ctx %d", r);
    if (r == 0) {
        __atomic_store_n(&irq_ctx, ctx, __ATOMIC_RELEASE);   /* qdev-host: vfu_realized */
    }

    /* 3. config space */
    cfg = (uint8_t *)vfu_pci_get_config_space(ctx);
    {
        uint16_t vid = cfg[0] | cfg[1] << 8, did = cfg[2] | cfg[3] << 8;
        uint16_t status = cfg[6] | cfg[7] << 8;
        uint16_t ssvid = cfg[0x2c] | cfg[0x2d] << 8, ssid = cfg[0x2e] | cfg[0x2f] << 8;
        uint32_t bar0 = cfg[0x10] | cfg[0x11] << 8 | cfg[0x12] << 16 | (uint32_t)cfg[0x13] << 24;
        uint8_t cap = cfg[0x34];
        unsigned expect_did = personality && !fw_identity ? personality : 0xeeee;

        CHECK(vid == 0x106b && did == expect_did, "IDs %04x:%04x (want 106b:%04x%s)", vid, did,
              expect_did, fw_identity ? ", the firmware identity" : "");
        CHECK(cfg[8] == 0 && cfg[9] == 0x00 && cfg[0xa] == 0x80 && cfg[0xb] == 0x03,
              "revision %u, class %02x%02x%02x (want 03 80 00)", cfg[8], cfg[0xb], cfg[0xa],
              cfg[9]);
        CHECK(ssvid == 0 && ssid == 0 && (cfg[0xe] & 0x7f) == 0, "subsystem %04x:%04x, header %u",
              ssvid, ssid, cfg[0xe]);
        CHECK(cfg[0x3d] == 0, "interrupt pin %u (no INTx)", cfg[0x3d]);
        CHECK((bar0 & 0xf) == 0, "BAR0 type bits 0x%x (memory, 32-bit, non-prefetchable)",
              bar0 & 0xf);
        CHECK((status & 0x10) && cap >= 0x40, "status 0x%04x capabilities list at 0x%02x",
              status, cap);
        if (cap >= 0x40 && cap < 0xfc) {
            uint16_t mc = cfg[cap + 2] | cfg[cap + 3] << 8;

            CHECK(cfg[cap] == 0x05 && cfg[cap + 1] == 0,
                  "only capability: id 0x%02x (MSI) next 0x%02x", cfg[cap], cfg[cap + 1]);
            CHECK((mc & 0x80) && !(mc & 0x100) && ((mc >> 1) & 7) == 0 && !(mc & 1),
                  "MSI control 0x%04x: 64-bit, no per-vector mask, 1 vector, disabled", mc);
        }
    }

#define IDS() ((uint32_t)(cfg[0] | cfg[1] << 8) << 16 | (uint32_t)(cfg[2] | cfg[3] << 8))
    if (fw_identity) {
        uint16_t v16 = 0;

        int n0 = reset_done_count();

        r = ops->reset(priv, VFU_RESET_DEVICE);
        CHECK(r == 0 && IDS() == 0x106beeee, "device reset before any BAR0 access: %08x (firmware identity)",
              IDS());
        /* Reference apple_gfx_pci_reset = [pgdev reset] on every device reset: the QMetal reset
         * boundary runs (here on a fresh Session: benign) and BEFORE the identity re-arms. */
        CHECK(reset_done_count() == n0 + 1 && plugin_reset_err == 0 && ord_plugin_reset &&
              ord_plugin_reset < ord_rearm,
              "device reset applied the PGDevice reset once (%d) before the identity re-arm "
              "(plugin line #%d < re-arm line #%d)", reset_done_count() - n0, ord_plugin_reset,
              ord_rearm);
        (void)rd(PVG_REG_DISPLAY_PORT_COUNT);
        CHECK(IDS() == 0x1b36eee1, "first BAR0 read switches config space: %08x (want 1b36eee1)", IDS());
        (void)rd(PVG_REG_DISPLAY_PORT_COUNT);
        wr(0x3ff0, 0);
        CHECK(IDS() == 0x1b36eee1, "later BAR0 accesses keep it: %08x", IDS());
        r = ops->reset(priv, VFU_RESET_DEVICE);
        CHECK(r == 0 && IDS() == 0x106beeee, "device reset (guest reboot) re-arms: %08x", IDS());
        CHECK(reset_done_count() == n0 + 2 && ord_plugin_reset < ord_rearm,
              "guest-reboot device reset applied the PGDevice reset again (total %d)",
              reset_done_count() - n0);
        /* a refused (2-byte) access counts too: it is still the guest touching BAR0 */
        bar0_cb(NULL, (char *)&v16, 2, PVG_REG_FIFO_SIZE, true);
        CHECK(IDS() == 0x1b36eee1, "first BAR0 write (refused size) switches: %08x", IDS());
        r = ops->reset(priv, VFU_RESET_PCI_FLR);
        CHECK(r == 0 && IDS() == 0x106beeee, "FLR re-arms: %08x", IDS());
        CHECK(reset_done_count() == n0 + 3 && ord_plugin_reset < ord_rearm && plugin_reset_err == 0,
              "FLR applied the PGDevice reset (total %d) before the re-arm", reset_done_count() - n0);
        CHECK(cfg[0xa] == 0x80 && cfg[0xb] == 0x03 && cfg[0x2c] == 0 && cfg[0x2e] == 0,
              "class and subsystem unchanged by the identity switch");
    } else if (personality) {
        /* without fw-* args nothing switches */
        (void)rd(PVG_REG_DISPLAY_PORT_COUNT);
        CHECK(IDS() == (0x106b0000u | personality), "BAR0 access leaves IDs %08x", IDS());
        int n0 = reset_done_count();

        r = ops->reset(priv, VFU_RESET_DEVICE);
        CHECK(r == 0 && IDS() == (0x106b0000u | personality), "device reset leaves IDs %08x", IDS());
        CHECK(reset_done_count() == n0 + 1 && plugin_reset_err == 0,
              "device reset applied the PGDevice reset once (%d)", reset_done_count() - n0);
    }
    if (display_ppi) {
        /* the configured list with the size at display-ppi went to the real Session at realize, and a UI
         * request without mm gets its size at the same density */
        char line[4096], want[256];
        uint32_t m[4];
        qdp_ui_info ui = { .size = sizeof(ui), .width = 2560, .height = 1440 };
        int n0, errors0 = get_int(&plugin_errors);

        /* oracle at 72 ppi: Virtualization's conversion (float)px / ((float)ppi / 25.46f), no rounding (H1,
         * apple-virgl evidence/runs/arm64-display-physical-size-h1-20261130/RECEIPT.txt): 1920x1080 is
         * 678.93329 x 381.89999 mm (receipt :72), 2560x1440 is 905.24445 x 509.19998 mm (the same float32
         * sequence); the plugin logs %.1f */
        CHECK(display_ppi == 72, "display-ppi=%u has an oracle here (72 only)", display_ppi);
        snprintf(want, sizeof(want), "display-ppi=72: configured list [1920x1080] (VZ's single timing), "
                 "678.9x381.9 mm");
        CHECK(wait_display_ppi_line(0, line, sizeof(line)) && strstr(line, want),
              "realize installed '%s' [%s]", want, line);
        for (uint32_t i = 0; i < 4; i++) {
            wr(PVG_REG_IOSFC_CMD, i);
            m[i] = rd(PVG_REG_IOSFC_DATA);
        }
        /* D-ARM64-DISPLAY-SINGLE-TIMING: VZ's one mode, then 0 */
        CHECK(m[0] == ((1080u << 16) | 1920u) && m[1] == 0 && m[2] == 0 && m[3] == 0,
              "mode list 0x%08x 0x%08x 0x%08x 0x%08x (1920x1080 alone)", m[0], m[1], m[2], m[3]);
        n0 = get_int(&display_ppi_lines);
        r = ops->ui_info(priv, &ui);
        snprintf(want, sizeof(want), "ui_info: mode list [2560x1440 @ 60000 mHz], 905.2x509.2 mm (display-ppi)");
        CHECK(r == 0 && wait_display_ppi_line(n0, line, sizeof(line)) && strstr(line, want),
              "ui_info 2560x1440 without mm: %d, '%s' [%s]", r, want, line);
        wr(PVG_REG_IOSFC_CMD, 0);
        m[0] = rd(PVG_REG_IOSFC_DATA);
        CHECK(m[0] == ((1440u << 16) | 2560u), "mode list [2560x1440] (0x%08x)", m[0]);
        CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line with display-ppi=%u", display_ppi);
    }
    if (panel_modes) {
        static const qdp_display_mode pm[] = {
            { 3840, 2160, 30.0 }, { 3840, 2160, 60.0 }, { 2560, 1440, 59.951 }, { 8192, 4320, 30.0 },
            { 1920, 1080, 60.0 }, { 1920, 1080, 59.94 }, { 1280, 720, 60.0 },
        };
        const qdp_display_attach pa = { .size = sizeof(pa), .nmodes = 7, .modes = pm, .width_mm = 600,
                                        .height_mm = 340, .has_serial = true, .serial = 16909060, .name = "DP2 PANEL" };
        const uint32_t want[5] = { (2160u << 16) | 3840u, (1440u << 16) | 2560u, (1080u << 16) | 1920u,
                                   (720u << 16) | 1280u, 0 };
        const qdp_ui_info viewer = { .size = sizeof(viewer), .width = 828, .height = 386 };
        uint32_t m[5];
        int errors0 = get_int(&plugin_errors);
        bool same;

        CHECK(ops->abi_version >= 5 && ops->display_attach != NULL, "plugin exposes qdp v5 display_attach (abi %u)",
              ops->abi_version);
        r = ops->display_attach ? ops->display_attach(priv, 0, &pa) : -999;
        same = true;
        for (uint32_t i = 0; i < 5; i++) {
            wr(PVG_REG_IOSFC_CMD, i);
            m[i] = rd(PVG_REG_IOSFC_DATA);
            same = same && m[i] == want[i];
        }
        CHECK(r == 0 && same, "panel on port 0: %d; mode list 3840x2160, 2560x1440, 1920x1080, 1280x720, then 0 "
              "(IOSFC_DATA 0x%08x 0x%08x 0x%08x 0x%08x 0x%08x)", r, m[0], m[1], m[2], m[3], m[4]);
        r = ops->ui_info(priv, &viewer);
        wr(PVG_REG_IOSFC_CMD, 0);
        m[0] = rd(PVG_REG_IOSFC_DATA);
        wr(PVG_REG_IOSFC_CMD, 4);
        m[4] = rd(PVG_REG_IOSFC_DATA);
        CHECK(r == -ENOTSUP && m[0] == want[0] && m[4] == 0, "a viewer's ui_info 828x386 under the panel list: %d "
              "(want -ENOTSUP); list unchanged (0x%08x, then 0x%08x)", r, m[0], m[4]);
        r = ops->display_attach ? ops->display_attach(priv, 0, &pa) : -999;
        same = true;
        for (uint32_t i = 0; i < 5; i++) {
            wr(PVG_REG_IOSFC_CMD, i);
            same = same && rd(PVG_REG_IOSFC_DATA) == want[i];
        }
        CHECK(r == 0 && same, "the panel attached again (display-reconnect): %d, the same list", r);
        r = ops->display_detach ? ops->display_detach(priv, 0) : -999;
        CHECK(r == -ENOENT, "port 0 is not a slot: detach %d (want -ENOENT)", r);
        CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line from the panel list");
        printf("SUMMARY panel-modes: %d checks, %d failures\n", checks, failures);
        fflush(stdout);
        ops->teardown(priv);
        rm_tree(cache);
        unlink(sock);
        return failures ? 1 : 0;
    }
    if (display_ports) {
        const qdp_display_mode mode = { 1920, 1080, 60.0 };
        qdp_display_attach a = { .size = sizeof(a), .nmodes = 1, .modes = &mode, .width_mm = 600, .height_mm = 340,
                                 .has_serial = true, .serial = 7, .name = "SELFTEST" };
        qdp_display_attach none = a;
        none.nmodes = 0;
        const uint32_t last = display_ports - 1;
        int errors0 = get_int(&plugin_errors);
        char root[256], sib[512], m[64];
        const char *slash = strrchr(display_ports_golden, '/');
        snprintf(root, sizeof(root), "/tmp/uniq-vgpu-slots-%d", getpid());
        mkdir(root, 0700);
        snprintf(sib, sizeof(sib), "%.*s", slash ? (int)(slash - display_ports_golden) : 1,
                 slash ? display_ports_golden : ".");

        if (display_ports == 1) {
            /* U6a R2 (QMAC 20261207T181846Z item 1) single-port control: the slot exports stay optional */
            char *nx = mint_instance(display_ports_golden, sib, 99, root, m, sizeof(m));
            int hd = nx ? hide_dynstr_export(nx, "qmu_display_attach") : -1;
            wr(PVG_REG_PROTOCOL_VERSION, 6);
            r = ops->quiesce(priv);
            int rn = (nx && hd == 0) ? ops->reload(priv, nx, 0) : -1;
            ops->resume(priv);
            CHECK(nx && hd == 0 && rn == 0, "display-ports=1: a successor without qmu_display_attach is accepted (%d)",
                  rn);
            printf("SUMMARY display-ports=%u: %d checks, %d failures\n", display_ports, checks, failures);
            fflush(stdout);
            ops->teardown(priv);
            rm_tree(root);
            rm_tree(cache);
            unlink(sock);
            return failures ? 1 : 0;
        }
        CHECK(display_ports >= 3, "display-ports=%u: this mode needs at least 3 (two slots)", display_ports);
        CHECK(rd(PVG_REG_DISPLAY_PORT_COUNT) == display_ports, "MMIO 0x122C = %u (want display-ports=%u)",
              rd(PVG_REG_DISPLAY_PORT_COUNT), display_ports);
        const bool v5 = ops->abi_version >= 5 && ops->display_attach && ops->display_detach;
        CHECK(v5, "plugin exposes qdp v5 display_attach + display_detach (abi %u)", ops->abi_version);
        if (v5) {
            int d1 = ops->display_detach(priv, 1), dl = ops->display_detach(priv, last);
            CHECK(d1 == -ENOTCONN && dl == -ENOTCONN, "slots 1 and %u start without a display: detach %d, %d (want "
                  "-ENOTCONN)", last, d1, dl);
            int a1 = ops->display_attach(priv, 1, &a), a1b = ops->display_attach(priv, 1, &a);
            CHECK(a1 == 0 && a1b == 0, "attach slot 1: %d; again (replaced): %d", a1, a1b);
            int an = ops->display_attach(priv, display_ports, &a);
            int dn = ops->display_detach(priv, display_ports), d0 = ops->display_detach(priv, 0);
            CHECK(an == -ENOENT && dn == -ENOENT && d0 == -ENOENT, "no slot %u or 0: attach %d; detach %d, %d (want "
                  "-ENOENT)", display_ports, an, dn, d0);
            /* L130 PANEL-MODES-01 (qdp.h v5): display_attach(0) is the primary display's monitor (port 0's list), not
             * a slot attach; that path is --panel-modes' (the primary's list is left alone here) */
            int ae = ops->display_attach(priv, last, &none);
            CHECK(ae == -EINVAL, "attach with no mode: %d (want -EINVAL)", ae);
            CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line from the slot operations");

            /* L118 U6b-1 DISP-SLOT-EXPORT-01: each slot's frames, exported per port (qdp v5 get_scanout_port /
             * frame_ready_port) through QMetal's per-port display callback record (qmu_display_port_callbacks given
             * to qmu_create_extended_display_ports), per-port mode targets and owned frames (DISP-PORT-FRAMES-01 R2,
             * U3 R2/U3b R2, this libmlapi).  No guest presents here: the slot's display events are delivered through the
             * plugin's test entry (uniq_vgpu_test_slot_event) the way QMetal delivers them, on the real Session; the
             * per-port routing with a guest's frames is covered by pvg_slot_export_test (QMetal doubles). */
            qdp_scanout so, s1o;
            CHECK(ops->get_scanout_port != NULL, "plugin exposes qdp v5 get_scanout_port");
            if (slots_unexported) {
                /* R4: the documented fallback; the slot-frame checks below are skipped (no slot_event) */
                char want[256];
                snprintf(want, sizeof(want), "the slots' frames are not exported: %s", slots_unexported);
                CHECK(wait_slot_line(want, 2000) &&
                      !wait_slot_line("slot frames: per-port display callbacks registered", 0),
                      "display-ports=%u: per-port callbacks not registered; logged: %s", display_ports,
                      slots_unexported);
                qdp_scanout p0;
                memset(&p0, 0, sizeof(p0));
                p0.fd = -1;
                ops->get_scanout(priv, &p0);
                bool g1 = ops->get_scanout_port && ops->get_scanout_port(priv, 1, &so);
                bool gl = ops->get_scanout_port && ops->get_scanout_port(priv, last, &so);
                int fp = 0;
                for (int k = 0; k < 17; k++) fp += get_int(&port_frames[k]);
                CHECK(p0.fd >= 0 && p0.width && p0.height && !g1 && !gl && fp == 0,
                      "port 0 keeps its scanout (%ux%u fd %d); the slots export nothing: get_scanout_port(1) %d, "
                      "(%u) %d; frame_ready_port calls %d", p0.width, p0.height, p0.fd, g1, last, gl, fp);
                CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line with the slots' frames unexported");
            } else {
                CHECK(wait_slot_line("slot frames: per-port display callbacks registered", 2000),
                      "the plugin registered QMetal's per-port display callbacks (%d slot(s))", display_ports - 1);
            }
            int (*slot_event)(unsigned, unsigned, uint32_t, uint32_t) = slots_unexported ? NULL :
                (int (*)(unsigned, unsigned, uint32_t, uint32_t))dlsym(h, "uniq_vgpu_test_slot_event");
            CHECK(slots_unexported || slot_event != NULL, "the plugin exports uniq_vgpu_test_slot_event%s",
                  slots_unexported || slot_event ? "" : TEST_HOOKS_HINT);
            if (ops->get_scanout_port && slot_event) {
                bool g0 = ops->get_scanout_port(priv, 0, &so), gn = ops->get_scanout_port(priv, display_ports, &so);
                bool g16 = ops->get_scanout_port(priv, 16, &so), gx = ops->get_scanout_port(priv, UINT32_MAX, &so);
                CHECK(!g0 && !gn && !g16 && !gx, "get_scanout_port refuses ports 0, %u, 16, UINT32_MAX", display_ports);
                bool g1 = ops->get_scanout_port(priv, 1, &so);
                CHECK(g1 && !so.enabled, "slot 1 attached, no mode yet: get_scanout_port true, nothing shown");
                qdp_scanout p0a, p0b;
                ops->get_scanout(priv, &p0a);
                int fr0 = get_int(&frame_calls), fp1 = get_int(&port_frames[1]);
                int e1 = slot_event(1, 0, 1280, 720);
                g1 = ops->get_scanout_port(priv, 1, &s1o);
                CHECK(e1 == 0 && g1 && s1o.enabled && s1o.width == 1280 && s1o.height == 720 && s1o.stride == 5120 &&
                      s1o.fd >= 0 && get_int(&port_frames[1]) > fp1, "slot 1 mode 1280x720 (%d): get_scanout_port "
                      "%ux%u stride %u fd %d, frame_ready_port(1) %d -> %d", e1, s1o.width, s1o.height, s1o.stride,
                      s1o.fd, fp1, get_int(&port_frames[1]));
                CHECK(wait_slot_line("slot 1 mode 1280x720: its own target (status 0)", 2000),
                      "slot 1 got its own QMetal mode target at 1280x720 (qmu_display_publish_mode_target_port, "
                      "status 0)");
                ops->get_scanout(priv, &p0b);
                CHECK(get_int(&frame_calls) == fr0 && p0b.fd == p0a.fd && p0b.width == p0a.width &&
                      p0b.offset == p0a.offset && s1o.fd != p0a.fd, "port 0 untouched by slot 1's mode (frame_ready "
                      "%d -> %d, its scanout %ux%u kept)", fr0, get_int(&frame_calls), p0b.width, p0b.height);
                /* the last slot: a display attached for this check only (detached again below) */
                int al = ops->display_attach(priv, last, &a), fpl = get_int(&port_frames[last]);
                int el = slot_event(last, 0, 800, 600);
                bool gl = ops->get_scanout_port(priv, last, &so);
                CHECK(al == 0 && el == 0 && gl && so.enabled && so.width == 800 && so.height == 600 && so.fd != s1o.fd &&
                      get_int(&port_frames[last]) > fpl, "slot %u mode 800x600: its own scanout (fd %d, slot 1's %d)",
                      last, so.fd, s1o.fd);
                /* a frame signal on slot 1: prepared on port 1's own target, completed for port 1 */
                int ef = slot_event(1, 1, 0, 0);
                CHECK(ef == 0 && wait_slot_line("slot 1 frame completed (done_port 1", 5000),
                      "slot 1's frame signal (%d): QMetal's owned frame prepared for port 1 completed for port 1", ef);
                int dl2 = ops->display_detach(priv, last);
                usleep(50 * 1000);
                gl = ops->get_scanout_port(priv, last, &so);
                CHECK(dl2 == 0 && gl && !so.enabled && get_int(&port_frames[last]) > fpl + 1,
                      "slot %u detached (%d): nothing shown, announced (frame_ready_port %d)", last, dl2,
                      get_int(&port_frames[last]));
                CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line from the slot frames");
            }

            /* reload: the new Session starts with every port attached; the plugin re-applies its slots */
            char *next = mint_instance(display_ports_golden, sib, 93, root, m, sizeof(m));
            CHECK(next != NULL, "successor minted from %s (%s)", display_ports_golden, next ? next : "failed");
            /* the guest's handshake first: a Session that never negotiated a protocol version has no binary version
             * its successor can resume (willResume code 3), as the A64V and 10a reload controls negotiate 6 */
            wr(PVG_REG_PROTOCOL_VERSION, 6);
            r = ops->quiesce(priv);
            int rn = next ? ops->reload(priv, next, 0) : -1;
            ops->resume(priv);
            CHECK(rn == 0, "reload to %s: %d", next ? next : "-", rn);
            CHECK(rd(PVG_REG_DISPLAY_PORT_COUNT) == display_ports, "after the reload MMIO 0x122C = %u",
                  rd(PVG_REG_DISPLAY_PORT_COUNT));
            int rl = ops->display_detach(priv, last), r1 = ops->display_detach(priv, 1);
            int r1b = ops->display_detach(priv, 1);
            CHECK(rl == -ENOTCONN, "after the reload slot %u is still without a display: detach %d (want -ENOTCONN)",
                  last, rl);
            CHECK(r1 == 0 && r1b == -ENOTCONN, "after the reload slot 1 still has its display: detach %d, then %d",
                  r1, r1b);
            CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line through the reload");

            /* U6a R2 (QMAC 20261207T181846Z) item 4: a direct request QMetal cannot take changes nothing */
            int ra = ops->display_attach(priv, 1, &a);
            qdp_display_mode bad = mode;
            qdp_display_attach ab = a;
            ab.modes = &bad;
            bad.refresh_hz = INFINITY;
            int e_inf = ops->display_attach(priv, 1, &ab);
            bad.refresh_hz = 32768.0;
            int e_big = ops->display_attach(priv, 1, &ab);
            int kept = ops->display_detach(priv, 1);
            int re = ops->display_attach(priv, 1, &a);
            bad.refresh_hz = 32767.99999;
            int e_max = ops->display_attach(priv, 1, &ab), e_ok = ops->display_attach(priv, 1, &a);
            CHECK(ra == 0 && e_inf == -EINVAL && e_big == -EINVAL && kept == 0 && re == 0,
                  "item 4: on an attached slot, refresh +inf %d and 32768 %d are -EINVAL and the slot keeps its display "
                  "(detach %d)", e_inf, e_big, kept);
            CHECK(e_max == 0 && e_ok == 0, "item 4: the largest 16.16 refresh (32767.99999) %d and a valid replacement "
                  "%d are accepted", e_max, e_ok);

            /* item 1: a successor without one of the slot exports is refused before any teardown */
            static const char *syms[3] = { "qmu_display_attach", "qmu_display_detach", "qmu_display_get_attached" };
            for (int i = 0; i < 3; i++) {
                char *nx = mint_instance(display_ports_golden, sib, 94 + i, root, m, sizeof(m));
                int hd = nx ? hide_dynstr_export(nx, syms[i]) : -1;
                r = ops->quiesce(priv);
                int rr = (nx && hd == 0) ? ops->reload(priv, nx, 0) : 0;
                ops->resume(priv);
                int alive = ops->display_attach(priv, 1, &a);
                CHECK(nx && hd == 0 && rr == -ENOSYS && alive == 0 && rd(PVG_REG_DISPLAY_PORT_COUNT) == display_ports,
                      "item 1: a successor without %s refused before teardown (%d, want -ENOSYS); the Session serves "
                      "(replace %d)", syms[i], rr, alive);
            }

            /* L118 U6b-1 R2: with the slots' frames registered (checked above), a successor without one of the
             * per-port frame exports (owned frame, Session creation with the callback record, mode target) is
             * refused the same way */
            static const char *frame_syms[3] = { "qmu_vk_prepare_owned_display_frame_port",
                                                 "qmu_create_extended_display_ports",
                                                 "qmu_display_publish_mode_target_port" };
            for (int i = 0; i < 3; i++) {
                char *nx = mint_instance(display_ports_golden, sib, 90 + i, root, m, sizeof(m));
                int hd = nx ? hide_dynstr_export(nx, frame_syms[i]) : -1;
                r = ops->quiesce(priv);
                int rr = (nx && hd == 0) ? ops->reload(priv, nx, 0) : 0;
                ops->resume(priv);
                int alive = ops->display_attach(priv, 1, &a);
                /* R4: without the slots' frames these exports are not needed, so such a successor is accepted */
                const int want_rr = slots_unexported ? 0 : -ENOSYS;
                CHECK(nx && hd == 0 && rr == want_rr && alive == 0 && rd(PVG_REG_DISPLAY_PORT_COUNT) == display_ports,
                      "slot frames%s: a successor without %s %s (%d, want %d); the Session serves (replace %d)",
                      slots_unexported ? " unexported" : "", frame_syms[i],
                      slots_unexported ? "accepted" : "refused before teardown", rr, want_rr, alive);
            }

            /* item 2: a successor whose slot replay fails: rolled back, the accepted slots kept */
            void (*fail_replays)(unsigned) = (void (*)(unsigned))dlsym(h, "uniq_vgpu_test_fail_slot_replays");
            CHECK(fail_replays != NULL, "the plugin exports uniq_vgpu_test_fail_slot_replays%s",
                  fail_replays ? "" : TEST_HOOKS_HINT);
            if (fail_replays) {
                /* the plugin reports the failed re-creation; recovery is the host's reload of the previous backend
                 * (qdp.h v4 reload: "the caller should reload the previous backend (auto-rollback)") */
                char *nx = mint_instance(display_ports_golden, sib, 97, root, m, sizeof(m));
                char *back = mint_instance(display_ports_golden, sib, 98, root, m, sizeof(m));
                char rep[2048] = "";
                fail_replays(1);
                r = ops->quiesce(priv);
                int rf = nx ? ops->reload(priv, nx, 0) : 0;
                ops->resume(priv);
                fail_replays(0);
                if (ops->backend_report) ops->backend_report(priv, rep, sizeof(rep));
                printf("INFO item 2: after the failed reload: %.300s\n", rep);
                r = ops->quiesce(priv);
                int rb = back ? ops->reload(priv, back, 0) : -1;
                ops->resume(priv);
                int k1 = ops->display_detach(priv, 1), kl = ops->display_detach(priv, last);
                CHECK(nx && back && rf != 0 && rb == 0, "item 2: a failed replay on the successor fails the reload (%d); "
                      "the host's recovery reload of the previous backend succeeds (%d)", rf, rb);
                CHECK(k1 == 0 && kl == -ENOTCONN, "item 2: after the recovery slot 1 still has its accepted display "
                      "(detach %d) and slot %u stays empty (%d)", k1, last, kl);
            }
        }
        printf("SUMMARY display-ports=%u: %d checks, %d failures\n", display_ports, checks, failures);
        fflush(stdout);
        ops->teardown(priv);
        /* L118 U6b-1 R2: this mode's /tmp (the minted successors, ~100 MB, its spirv cache and socket) */
        rm_tree(root);
        rm_tree(cache);
        unlink(sock);
        return failures ? 1 : 0;
    }
    if (personality) {
        /* The client goes away: with exit-on-disconnect (default on) the
         * plugin runs the quit stop phase and asks the host to exit
         * (QDP_RESET_EXIT); the host then calls teardown() and exits 0. */
        printf("SUMMARY personality 0x%x: %d checks, %d failures; now "
               "reset(VFU_RESET_LOST_CONN), expecting QDP_RESET_EXIT\n", personality,
               checks, failures);
        fflush(stdout);
        if (failures) {
            return 1;
        }
        int n_lost = reset_done_count();

        r = ops->reset(priv, VFU_RESET_LOST_CONN);
        if (reset_done_count() != n_lost) {
            printf("FAIL reset(VFU_RESET_LOST_CONN) applied the PGDevice reset (not a device reset)\n");
            return 1;
        }
        printf("PASS reset(VFU_RESET_LOST_CONN) did not apply the PGDevice reset\n");
        if (r != QDP_RESET_EXIT) {
            printf("FAIL reset(VFU_RESET_LOST_CONN) returned %d with exit-on-disconnect on\n", r);
            return 1;
        }
        ops->teardown(priv);
        printf("PASS reset(VFU_RESET_LOST_CONN) returned QDP_RESET_EXIT; teardown done\n");
        fflush(stdout);
        _exit(0);   /* as the host does after a v2 teardown */
    }

    /* 4. guest RAM: one memfd split over two IOVA ranges, as QEMU's
     * memory-backend-memfd below/above 4 GiB; sealed like seal=on. */
    memfd = memfd_create("selftest-guest-ram", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    r = ftruncate(memfd, GUEST_FILE_SIZE);
    fcntl(memfd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL);
    guest = mmap(NULL, GUEST_FILE_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    CHECK(memfd >= 0 && r == 0 && guest != MAP_FAILED, "guest memfd %llu MiB", GUEST_FILE_SIZE / MiB);
    {
        qdp_dma_region a = { A_IOVA, A_LEN, guest, memfd, 0, PROT_READ | PROT_WRITE };
        qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                             PROT_READ | PROT_WRITE };
        qdp_dma_region c = { C_IOVA, C_LEN, NULL, -1, 0, PROT_READ | PROT_WRITE };

        ops->dma_register(priv, &a);
        ops->dma_register(priv, &b);
        ops->dma_register(priv, &c);
    }

    /* 5. init registers; MSI is disabled: no client has set an MSI eventfd (vfu_irq_trigger_index -1) */
    printf("INFO PROTOCOL_VERSION initial 0x%x\n", rd(PVG_REG_PROTOCOL_VERSION));
    CHECK(rd(PVG_REG_DISPLAY_PORT_COUNT) == 1, "DISPLAY_PORT_COUNT %u", rd(PVG_REG_DISPLAY_PORT_COUNT));
    CHECK(rd(PVG_REG_IOSFC_CAPS) == 3, "IOSFC_CAPS 0x%x", rd(PVG_REG_IOSFC_CAPS));
    CHECK(rd(PVG_REG_FIFO_ENABLE) == 0 && rd(PVG_REG_FAULT_STATUS) == 0 &&
          rd(PVG_REG_EVENT_STAMPS) == 0 && rd(PVG_REG_DISPLAY_IRQ) == 0,
          "FIFO_ENABLE, FAULT_STATUS, EVENT_STAMPS, DISPLAY_IRQ read 0");
    printf("INFO 0x2000 sparse granularity 0x%x\n", rd(0x2000));
    {
        static const uint32_t modes[] = { (1080u << 16) | 1920u, (1080u << 16) | 1440u,
                                          (1024u << 16) | 1280u, 0 };
        bool ok = true;

        for (uint32_t i = 0; i < 4; i++) {
            wr(PVG_REG_IOSFC_CMD, i);
            ok = ok && rd(PVG_REG_IOSFC_DATA) == modes[i];
        }
        CHECK(ok, "IOSFC_DATA modes 1920x1080, 1440x1080, 1280x1024, then 0");
    }
    wr(PVG_REG_PROTOCOL_VERSION, 7);
    CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 0x80000007, "PROTOCOL_VERSION 7 rejected: 0x%x",
          rd(PVG_REG_PROTOCOL_VERSION));
    wr(PVG_REG_PROTOCOL_VERSION, 6);
    CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6, "PROTOCOL_VERSION 6 accepted: 0x%x",
          rd(PVG_REG_PROTOCOL_VERSION));
    {
        uint32_t v[2] = { 1, 1 };
        uint16_t v16 = 0xffff;

        wr(PVG_REG_FIFO_SIZE, 0x10000);
        bar0_cb(NULL, (char *)v, 8, PVG_REG_FIFO_ENABLE, false);
        CHECK(v[0] == 0 && v[1] == 0x10000, "8-byte read at FIFO_ENABLE: 0x%x 0x%x "
              "(low dword FIFO_ENABLE, high dword FIFO_SIZE)", v[0], v[1]);
        bar0_cb(NULL, (char *)&v16, 2, PVG_REG_FIFO_SIZE, false);
        bar0_cb(NULL, (char *)v, 4, PVG_REG_FIFO_SIZE + 1, false);
        CHECK(v16 == 0 && v[0] == 0, "2-byte and unaligned reads return 0");
    }
    {
        /* D-ARM64-MAPPER-64 (owner's SMOKE-2 run with gpu0 on pcie.0, 2026-11-29): the stock arm64e
         * IOSurfaceParavirtMapperDevice::start (AppleParavirtIOSurface 25G342, 0x6ca0-0x6cd0) reads FEATURES with
         * one 64-bit ldr at mapper+0x1028, writes DESC_ENABLE with one 64-bit str at mapper+0x1030, reads it back
         * with one 64-bit ldr and stops on a mismatch ("Enabled features register mismatch. Set 0000000000000001
         * but got back ffffffff00000001").  The bridge maps mapper+0x1000 to BAR0 0x1230 (QMetal's mapper window):
         * FEATURES 0x1258, DESC_ENABLE 0x1260, DESC_BASE 0x1240.  An 8-byte access there is one 64-bit register.
         * F1-P1-B: on the arm64 stock route (configured 0xf5) the window is 0x3000 and 0x1234 is a GPU register. */
        const uint32_t mw = (a64v_golden || arm64_route) ? 0x3000u : 0x1230u;
        uint64_t features = 0xdeadbeefdeadbeefull, one = 1, back = 0xdeadbeefdeadbeefull;
        uint64_t base = 0x0000001234567000ull, got = 0, zero = 0;

        bar0_cb(NULL, (char *)&features, 8, mw + 0x28, false);
        CHECK((features >> 32) == 0, "8-byte read of mapper FEATURES (0x%x): 0x%016" PRIx64
              " (a 64-bit register: no all-ones upper half)", mw + 0x28, features);
        bar0_cb(NULL, (char *)&one, 8, mw + 0x30, true);
        bar0_cb(NULL, (char *)&back, 8, mw + 0x30, false);
        CHECK(back == 1, "8-byte write of 1, then 8-byte read of mapper DESC_ENABLE (0x%x): 0x%016" PRIx64,
              mw + 0x30, back);
        bar0_cb(NULL, (char *)&base, 8, mw + 0x10, true);
        bar0_cb(NULL, (char *)&got, 8, mw + 0x10, false);
        CHECK(got == base, "8-byte mapper DESC_BASE (0x%x) above 4 GiB round-trips: 0x%016" PRIx64, mw + 0x10, got);
        if (mw != 0x1230u) {
            uint64_t legacy = 0xdeadbeefdeadbeefull;
            uint32_t types = 0xdeadbeefu;

            bar0_cb(NULL, (char *)&legacy, 8, 0x1260, false);
            CHECK(legacy == 0, "arm64 route: 0x1260 is no mapper register (8-byte read 0x%016" PRIx64 ")", legacy);
            bar0_cb(NULL, (char *)&types, 4, 0x1234, false);
            CHECK(types == 0, "arm64 route: GPU register 0x1234 (connection types, descriptor 0) reads 0x%x", types);
        }
        bar0_cb(NULL, (char *)&zero, 8, mw + 0x10, true);   /* restore the reset state for the later sections */
        bar0_cb(NULL, (char *)&zero, 8, mw + 0x30, true);
    }

    /* A64V. ARM64-G2 successor guard on the real library (H-QMETAL-API; apple-virgl
     * docs/ARM64_G2_SUCCESSOR_GUARD_20261204.md, rulings 193533Z/194146Z).  The Session runs the arm64 stock route
     * (0xeeee, 16 KiB pages); the guest arms its verdict page through BAR0 (PAGE_LO, SLOTS, PAGE_HI) and reads STATUS
     * (D-G2-REG-ACK: result 1 = armed, generation +1 per PAGE_HI).  Successors are minted from GOLDEN (the library the
     * plugin is built and booted against); the "no-abi" copies have the qmu_a64_verdict_abi export hidden in .dynstr
     * (as a pre-G2 library: dlsym finds no such export; everything else binds).
     *   a. unarmed: a transparent reload to a no-abi copy is accepted (an unarmed Session reloads as before);
     *   b. armed: a transparent reload to a no-abi copy is refused with -ENOSYS before any suspend or teardown: the
     *      served library, the reload count and STATUS stay, and the report names the armed page;
     *   c. armed: a transparent reload to an abi copy is accepted and the new Session serves the carried registration
     *      (STATUS unchanged, no generation bump: D-G2-RELOAD-CARRY pt 1); the next PAGE_HI is generation 2;
     *   d. a --reset reload to an abi copy is accepted and is guest-visible: the new Session starts unregistered
     *      (STATUS 0).  This path is outside the transparent-retention claim (ruling 193533Z). */
#if SELFTEST_HAVE_A64V
    if (a64v_golden) {
        char root[256], sib[512], rep[2048], path0[512] = "", path1[512] = "", m[64];
        const char *slash = strrchr(a64v_golden, '/');
        const uint64_t page = A_IOVA + 0x200000;   /* 16 KiB aligned, inside region A */
        const uint32_t slots = 4;
        long rl0 = -1, rl1 = -2;
        int rn;

        snprintf(root, sizeof(root), "/tmp/uniq-vgpu-a64v-%d", getpid());
        mkdir(root, 0700);
        snprintf(sib, sizeof(sib), "%.*s", slash ? (int)(slash - a64v_golden) : 1, slash ? a64v_golden : ".");
#define A64V_REPORT(path, reloads) do { \
            ops->backend_report(priv, rep, sizeof(rep)); \
            /* " path=": the report's intx_fail_last_path= comes before it (L93 R3) */ \
            { char *p_ = strstr(rep, " path="); if (p_) sscanf(p_ + 1, "%511s", (path)); } \
            { char *p_ = strstr(rep, "reloads="); if (p_) (reloads) = atol(p_ + 8); } \
        } while (0)
#define A64V_ARM() do { \
            wr(AVGL_HP_REG_A64V_PAGE_LO, (uint32_t)page); \
            wr(AVGL_HP_REG_A64V_SLOTS, slots); \
            wr(AVGL_HP_REG_A64V_PAGE_HI, (uint32_t)(page >> 32)); \
        } while (0)
        CHECK(rd(AVGL_HP_REG_TRANSPORT_CAPS) & AVGL_HP_TRANSPORT_A64_VERDICT,
              "A64V: TRANSPORT_CAPS 0x%x carries bit 6 (the arm64 stock route is active)",
              rd(AVGL_HP_REG_TRANSPORT_CAPS));
        CHECK(rd(AVGL_HP_REG_A64V_STATUS) == 0, "A64V: STATUS 0x%x before any registration",
              rd(AVGL_HP_REG_A64V_STATUS));

        /* a. unarmed -> no-abi successor: accepted */
        char *nx1 = mint_instance(a64v_golden, sib, 81, root, m, sizeof(m));
        int h1 = nx1 ? hide_dynstr_export(nx1, "qmu_a64_verdict_abi") : -1;
        CHECK(nx1 && h1 == 0, "A64V a: no-abi successor %s minted without the qmu_a64_verdict_abi export (%d)",
              nx1 ? nx1 : "(mint failed)", h1);
        A64V_REPORT(path0, rl0);
        r = ops->quiesce(priv);
        rn = (nx1 && h1 == 0) ? ops->reload(priv, nx1, 0) : -1;
        ops->resume(priv);
        A64V_REPORT(path1, rl1);
        CHECK(rn == 0 && rl1 == rl0 + 1 && strcmp(path0, path1),
              "A64V a: unarmed Session -> no-abi successor: accepted (rc=%d, reloads %ld -> %ld, %s)", rn, rl0, rl1,
              path1);
        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6, "A64V a: the new Session kept the handshake (protocol %u)",
              rd(PVG_REG_PROTOCOL_VERSION));

        /* back on an abi library (the guard reads the predecessor's query and the successor's abi; both are real) */
        char *ab0 = mint_instance(a64v_golden, sib, 82, root, m, sizeof(m));
        A64V_REPORT(path0, rl0);
        r = ops->quiesce(priv);
        rn = ab0 ? ops->reload(priv, ab0, 0) : -1;
        ops->resume(priv);
        A64V_REPORT(path1, rl1);
        CHECK(rn == 0 && rl1 == rl0 + 1, "A64V: unarmed reload back to an abi copy accepted (rc=%d, %s)", rn, path1);

        /* arm */
        A64V_ARM();
        const uint32_t st1 = rd(AVGL_HP_REG_A64V_STATUS);
        CHECK(AVGL_A64V_STATUS_RESULT(st1) == AVGL_A64V_RESULT_ARMED && AVGL_A64V_STATUS_GEN(st1) == 1,
              "A64V: PAGE_LO 0x%x, SLOTS %u, PAGE_HI 0x%x arms: STATUS 0x%x (result 1, generation 1)",
              (uint32_t)page, slots, (uint32_t)(page >> 32), st1);

        /* b. armed -> no-abi successor: refused before any suspend or teardown */
        char *nx2 = mint_instance(a64v_golden, sib, 83, root, m, sizeof(m));
        int h2 = nx2 ? hide_dynstr_export(nx2, "qmu_a64_verdict_abi") : -1;
        CHECK(nx2 && h2 == 0, "A64V b: no-abi successor %s minted (%d)", nx2 ? nx2 : "(mint failed)", h2);
        A64V_REPORT(path0, rl0);
        r = ops->quiesce(priv);
        rn = (nx2 && h2 == 0) ? ops->reload(priv, nx2, 0) : -1;
        ops->resume(priv);
        A64V_REPORT(path1, rl1);
        CHECK(rn == -ENOSYS, "A64V b: armed Session -> no-abi successor: refused (rc=%d %s)", rn,
              strerror(rn < 0 ? -rn : 0));
        CHECK(!strcmp(path0, path1) && rl1 == rl0,
              "A64V b: the served library and reload count are unchanged (%s, reloads %ld -> %ld)", path1, rl0, rl1);
        {
            const char *e = strstr(rep, "last_reload_error='");
            CHECK(e && strstr(e, "verdict page is armed") && strstr(e, "qmu_a64_verdict_abi"),
                  "A64V b: the backend report names the armed page and the missing export (%.240s)",
                  e ? e : "no last_reload_error");
        }
        CHECK(rd(AVGL_HP_REG_A64V_STATUS) == st1 && rd(PVG_REG_PROTOCOL_VERSION) == 6,
              "A64V b: the live Session keeps the registration (STATUS 0x%x, protocol %u)",
              rd(AVGL_HP_REG_A64V_STATUS), rd(PVG_REG_PROTOCOL_VERSION));

        /* c. armed -> abi successor: accepted, the registration is carried */
        char *ab1 = mint_instance(a64v_golden, sib, 84, root, m, sizeof(m));
        A64V_REPORT(path0, rl0);
        r = ops->quiesce(priv);
        rn = ab1 ? ops->reload(priv, ab1, 0) : -1;
        ops->resume(priv);
        A64V_REPORT(path1, rl1);
        CHECK(rn == 0 && rl1 == rl0 + 1 && strcmp(path0, path1),
              "A64V c: armed Session -> abi successor: accepted (rc=%d, reloads %ld -> %ld, %s)", rn, rl0, rl1, path1);
        CHECK(rd(AVGL_HP_REG_A64V_STATUS) == st1,
              "A64V c: the new Session serves the carried registration: STATUS 0x%x (was 0x%x, no generation bump)",
              rd(AVGL_HP_REG_A64V_STATUS), st1);
        A64V_ARM();
        {
            const uint32_t st2 = rd(AVGL_HP_REG_A64V_STATUS);
            CHECK(AVGL_A64V_STATUS_RESULT(st2) == AVGL_A64V_RESULT_ARMED && AVGL_A64V_STATUS_GEN(st2) == 2,
                  "A64V c: the next PAGE_HI on the new Session: STATUS 0x%x (result 1, generation 2)", st2);
        }

        /* d. --reset reload to an abi successor: guest-visible, the registration is not carried */
        char *ab2 = mint_instance(a64v_golden, sib, 85, root, m, sizeof(m));
        A64V_REPORT(path0, rl0);
        r = ops->quiesce(priv);
        rn = ab2 ? ops->reload(priv, ab2, QDP_RELOAD_RESET) : -1;
        ops->resume(priv);
        A64V_REPORT(path1, rl1);
        CHECK(rn == 0 && rl1 == rl0 + 1,
              "A64V d: --reset reload to an abi successor: accepted (rc=%d, reloads %ld -> %ld)", rn, rl0, rl1);
        CHECK(rd(AVGL_HP_REG_A64V_STATUS) == 0,
              "A64V d: the --reset Session starts unregistered: STATUS 0x%x (guest-visible; outside the transparent "
              "retention)", rd(AVGL_HP_REG_A64V_STATUS));
#undef A64V_ARM
#undef A64V_REPORT
        free(nx1); free(nx2); free(ab0); free(ab1); free(ab2);

        printf("SUMMARY a64v-reload: %d checks, %d failures; now teardown\n", checks, failures);
        fflush(stdout);
        ops->teardown(priv);
        printf("PASS teardown done\n");
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
#endif
    if (arm64_route) {
        /* --arm64-route covers the BAR0 window rules above; the FIFO sections below are the x86 4 KiB-page layout */
        printf("SUMMARY arm64-route: %d checks, %d failures; now teardown\n", checks, failures);
        fflush(stdout);
        ops->teardown(priv);
        printf("PASS teardown done\n");
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }

    /* 6. FIFO in region B (file offset != IOVA): stamps page, then ring */
    {
        const uint64_t fifo_gpa = B_IOVA + 0x100000, shared_gpa = A_IOVA + 0x100000;
        uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
        uint32_t nop[3] = { ROOT_CMD_NOP /* CmdNOP, no barriers */, 12, 0x1234 };
        int before = get_int(&refusals), irq0 = get_int(&irq_calls), msi_on;
        const long long mdr0 = report_count(ops, priv, "irq_msi_disabled_raises=");
        long long mdr = mdr0;
        uint32_t stamp, ev;

        wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(shared_gpa >> 12));
        wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
        wr(PVG_REG_FIFO_OFFSET, 0x1000);
        wr(PVG_REG_FIFO_SIZE, 0x10000);
        wr(PVG_REG_FIFO_ENABLE, 1);
        CHECK(rd(PVG_REG_FIFO_ENABLE) == 1 && rd(PVG_REG_FIFO_PFN) == (uint32_t)(fifo_gpa >> 12) &&
              rd(PVG_REG_FIFO_OFFSET) == 0x1000 && rd(PVG_REG_FIFO_SIZE) == 0x10000 &&
              rd(PVG_REG_FIFO_READ) == 0 &&
              rd(PVG_REG_SHARED_STATE_PFN) == (uint32_t)(shared_gpa >> 12),
              "FIFO setup registers read back (PFN 0x%x in region B, enabled)",
              rd(PVG_REG_FIFO_PFN));
        memcpy(fifo + 0x1000, nop, sizeof(nop));
        memset(fifo, 0, 4);
        wr(PVG_REG_FIFO_WRITE, 12);
        CHECK(wait_reg(PVG_REG_FIFO_READ, 12, 5.0), "root FIFO NOP consumed: FIFO_READ %u",
              rd(PVG_REG_FIFO_READ));
        /* the completion's raise, with MSI disabled: not signalled, counted in the backend report
         * (D-PVG-MSI-DISABLED-RAISE: no irq_trigger call, as apple-gfx-pci.m makes no msi_notify) */
        for (int i = 0; i < 5000 && mdr0 >= 0 && (mdr = report_count(ops, priv, "irq_msi_disabled_raises=")) == mdr0;
             i++) {
            usleep(1000);
        }
        memcpy(&stamp, fifo, 4);
        CHECK(stamp == 0x1234, "completion stamp 0x%x written to guest memory at "
              "file offset 0x%llx (GPA 0x%llx)", stamp,
              (unsigned long long)(B_FILE_OFF + 0x100000), (unsigned long long)fifo_gpa);
        /* the fixture's one NOP is one completion: exactly one disabled raise (re-read here, so a second one fails) */
        if (mdr0 >= 0) {
            mdr = report_count(ops, priv, "irq_msi_disabled_raises=");
        }
        CHECK(mdr0 >= 0 && mdr == mdr0 + 1 && get_int(&irq_calls) == irq0 && get_int(&irq_delivered) == 0 &&
              vfu_irq_trigger_index(ctx) == -1,
              "IRQ raised with MSI disabled and not signalled: irq_msi_disabled_raises +%lld (want +1), "
              "%d irq_trigger calls, trigger index %d", mdr - mdr0, get_int(&irq_calls) - irq0,
              vfu_irq_trigger_index(ctx));
        ev = rd(PVG_REG_EVENT_STAMPS);
        CHECK((ev & 1) && rd(PVG_REG_EVENT_STAMPS) == 0,
              "EVENT_STAMPS read-and-clear: 0x%x, then 0", ev);

        /* second NOP with MSI enabled by the client (QEMU vfio_msi_enable: SET_IRQS(MSI, TRIGGER, eventfd)) */
        msi_on = client_msi(ctx, sock, true);
        irq0 = get_int(&irq_calls);
        nop[2] = 0x1235;
        memcpy(fifo + 0x1000 + 12, nop, sizeof(nop));
        wr(PVG_REG_FIFO_WRITE, 24);
        CHECK(wait_reg(PVG_REG_FIFO_READ, 24, 5.0), "second NOP consumed: FIFO_READ %u",
              rd(PVG_REG_FIFO_READ));
        for (int i = 0; i < 5000 && get_int(&irq_delivered) == 0; i++) {
            usleep(1000);
        }
        memcpy(&stamp, fifo, 4);
        CHECK(msi_on == 0 && vfu_irq_trigger_index(ctx) == VFU_DEV_MSI_IRQ && stamp == 0x1235 &&
              get_int(&irq_delivered) >= 1,
              "stamp 0x%x, MSI delivered (%d delivered; client MSI enable %d, trigger index %d, eventfd count %llu)",
              stamp, get_int(&irq_delivered), msi_on, vfu_irq_trigger_index(ctx),
              (unsigned long long)take(msi_efd));
        (void)rd(PVG_REG_EVENT_STAMPS);
        CHECK(wait_refusals(before + 1) == before, "no guest memory refused during FIFO init "
              "and processing (%d refusals)", get_int(&refusals) - before);

        wr(PVG_REG_FIFO_ENABLE, 0);
        CHECK(rd(PVG_REG_FIFO_ENABLE) == 0, "FIFO_ENABLE 1->0 (FIFO teardown boundary)");
    }

    /* 7. non-RAM targets fail and are logged */
    {
        int before = get_int(&refusals);

        wr(PVG_REG_SHARED_STATE_PFN, 0x80000);           /* GPA 2 GiB: no region */
        CHECK(wait_refusals(before + 1) == before + 1 && strstr(last_refusal, "gpa=0x80000000") &&
              strstr(last_refusal, "not in a DMA region"),
              "unmapped GPA refused: %s", last_refusal);
        wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(C_IOVA >> 12));   /* region without fd */
        CHECK(wait_refusals(before + 2) == before + 2 && strstr(last_refusal, "has no fd"),
              "region without fd refused: %s", last_refusal);
        wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)((B_IOVA + 0x200000) >> 12));
        CHECK(wait_refusals(before + 3) == before + 2, "region B page mapped (no new refusal)");
    }

    /* 7b. a doorbell racing a map change: no irq_trigger while quiesced; the
     * command completes, with its stamp and MSI, after resume */
    {
        uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x1236 }, stamp = 0;
        int delivered0;

        wr(PVG_REG_SHARED_STATE_PFN, 0x100);
        memcpy(fifo + 0x1000, nop, sizeof(nop));
        /* FIFO_ENABLE 1->0 retired the tuple: program it again, as a guest does */
        wr(PVG_REG_FIFO_PFN, (uint32_t)((B_IOVA + 0x100000) >> 12));
        wr(PVG_REG_FIFO_OFFSET, 0x1000);
        wr(PVG_REG_FIFO_SIZE, 0x10000);
        wr(PVG_REG_FIFO_ENABLE, 1);                      /* new epoch: read = write = 0 */
        delivered0 = get_int(&irq_delivered);
        wr(PVG_REG_FIFO_WRITE, 12);                      /* posted inside QMetal */
        r = ops->quiesce(priv);
        pthread_mutex_lock(&host_lock);
        in_quiesce = 1;
        pthread_mutex_unlock(&host_lock);
        usleep(200 * 1000);
        pthread_mutex_lock(&host_lock);
        in_quiesce = 0;
        pthread_mutex_unlock(&host_lock);
        ops->resume(priv);
        for (int i = 0; i < 5000 && get_int(&irq_delivered) == delivered0; i++) {
            usleep(1000);
        }
        memcpy(&stamp, fifo, 4);
        CHECK(r == 0 && get_int(&irq_in_quiesce) == 0 && stamp == 0x1236 &&
              get_int(&irq_delivered) == delivered0 + 1 && rd(PVG_REG_FIFO_READ) == 12,
              "doorbell over quiesce: %d irq_trigger while quiesced, after resume stamp 0x%x "
              "and %d MSI", get_int(&irq_in_quiesce), stamp,
              get_int(&irq_delivered) - delivered0);
        (void)rd(PVG_REG_EVENT_STAMPS);
        wr(PVG_REG_FIFO_ENABLE, 0);
    }

    /* 8. map change: quiesce, unregister B (still pinned by QMetal), add D */
    {
        qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                             PROT_READ | PROT_WRITE };
        qdp_dma_region d = { D_IOVA, 4 * MiB, guest + 32 * MiB, memfd, 32 * MiB,
                             PROT_READ | PROT_WRITE };
        int before;

        r = ops->quiesce(priv);
        CHECK(r == 0, "quiesce returned %d", r);
        ops->dma_unregister(priv, &b);
        ops->dma_register(priv, &d);
        ops->resume(priv);
        before = get_int(&refusals);
        wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(D_IOVA >> 12));
        CHECK(wait_refusals(before + 1) == before, "after resume: new region D maps");
        wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)((B_IOVA + 0x300000) >> 12));
        CHECK(wait_refusals(before + 1) == before + 1 &&
              strstr(last_refusal, "gpa=0x100300000") && strstr(last_refusal, "not in a DMA region"),
              "after resume: unregistered region B is refused for new mappings");
        wr(PVG_REG_SHARED_STATE_PFN, 0x100);
    }

    /* 9. display and cursor */
    {
        qdp_scanout so;
        qdp_cursor cur;
        struct stat st;
        bool black = true;
        uint8_t *map;

        CHECK(ops->get_scanout(priv, &so) && so.enabled && so.width == 1920 &&
              so.height == 1080 && so.stride == 7680 && so.pixman_format == 0x20020888,
              "scanout %ux%u stride %u format 0x%x offset %u fd %d", so.width, so.height,
              so.stride, so.pixman_format, so.offset, so.fd);
        CHECK(fstat(so.fd, &st) == 0 && (uint64_t)st.st_size >= so.offset + (uint64_t)so.stride * so.height &&
              (fcntl(so.fd, F_GET_SEALS) & F_SEAL_SHRINK),
              "scanout memfd %lld bytes, F_SEAL_SHRINK", (long long)st.st_size);
        map = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, so.fd, 0);
        for (size_t i = 0; map != MAP_FAILED && i < (size_t)so.stride * so.height; i += 4096) {
            black = black && map[so.offset + i] == 0;
        }
        CHECK(map != MAP_FAILED && black, "initial frame is black (mode publication)");
        /* qdp v2: no host service before setup() returns; the setup-time
         * frame is fetched with get_scanout(), not announced */
        CHECK(get_int(&frame_calls) == 0, "no frame_ready for the setup-time frame (%d calls)",
              get_int(&frame_calls));
        CHECK(ops->get_cursor(priv, &cur) && !cur.visible && !cur.pixels,
              "cursor plane present, no glyph defined yet");
        /* DISP-D1 knob (UVG_DISP_D1_DEST, default off): off = the pre-DISP-D1 scanout (no udmabuf over the memfd, so no
         * import, forget or reservation can follow); on = the udmabuf exists whenever /dev/udmabuf can be opened. */
        {
            const char *k = getenv("UVG_DISP_D1_DEST");
            int want = (k && strcmp(k, "1") == 0) ? 1 : 0;
            int udev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);
            int dest, dmabuf;

            if (udev >= 0) {
                close(udev);
            }
            pthread_mutex_lock(&host_lock);
            dest = d1_dest_seen;
            dmabuf = d1_dmabuf_seen;
            pthread_mutex_unlock(&host_lock);
            CHECK(dest == want && (want ? (udev >= 0 ? dmabuf >= 0 : dmabuf == -1) : dmabuf == -1),
                  "DISP-D1 knob UVG_DISP_D1_DEST=%s: plugin dest=%d dmabuf=%d (want dest=%d, %s)", k ? k : "unset",
                  dest, dmabuf, want, want ? (udev >= 0 ? "udmabuf present" : "no /dev/udmabuf -> -1") : "no udmabuf");
        }
    }

    /* 9b. UI size requests (qdp v3 ui_info, display-modes=follow): the mode
     * list becomes the one requested size (served by the EFI mode registers
     * too), a repeat is reported unchanged, out-of-bounds requests change
     * nothing, and the scanout keeps its size until the guest presents.
     * Bounds are the reference's (uniq-vgpu.c pvg_ui_info_refusal): 1..16384
     * per side (Virtualization.framework -[VZMacGraphicsDisplayConfiguration
     * validateWithError:] @0x7ffb165b9eb0) and no other minimum (host
     * testUpdateModeList u16 page fields,
     * _PGDisplayMode init without a size check; guest edidInit u16 (w-1),(h-1),
     * validateDetailedTiming active < 0x10000), at most 16777216 pixels (64 MiB
     * IOFBMemorySize), the guest edidInit pixel clock ((h+10000)(w+10000)*
     * refresh16 + 0x270fffff) / 0x27100000 <= 0x1000000, flags 0, and 60..200 Hz
     * (DISPLAY-RATES-01). The clock cases: 16384x1024 (the largest clock within
     * the side and pixel bounds) is 1745144 units at 60 Hz, 16777197 at
     * 576.819 Hz (in bounds, then refused as above 200 Hz) and 16777227 at
     * 576.820 Hz (above the clock limit). */
    {
        qdp_ui_info ui = { .size = sizeof(ui), .width = 1600, .height = 900 };
        static const struct { uint32_t w, h, mhz, flags; const char *what, *reason; } bad[] = {
            { 0, 900, 0, 0, "0x900", "refused: a side outside 1..16384" },
            { 1600, 0, 0, 0, "1600x0", "refused: a side outside 1..16384" },
            { 0x10000, 1000, 0, 0, "65536x1000", "refused: a side outside 1..16384" },
            { 1000, 0x10000, 0, 0, "1000x65536", "refused: a side outside 1..16384" },
            { 16385, 1024, 0, 0, "16385x1024 (VZ maximum 16384)", "refused: a side outside 1..16384" },
            { 1024, 16385, 0, 0, "1024x16385 (VZ maximum 16384)", "refused: a side outside 1..16384" },
            { 65535, 256, 0, 0, "65535x256 (PG u16, above VZ 16384)", "refused: a side outside 1..16384" },
            { 4097, 4096, 0, 0, "4097x4096 (16781312 pixels)", "refused: more than 16777216 pixels" },
            { 8192, 4096, 0, 0, "8192x4096", "refused: more than 16777216 pixels" },
            { 16384, 1024, 576820, 0, "16384x1024 @ 576.820 Hz (clock 16777227 > 0x1000000)",
              "refused: pixel clock above the guest EDID limit" },
            { 16384, 1024, 576819, 0, "16384x1024 @ 576.819 Hz (clock 16777197, in bounds)",
              "refused: a refresh rate outside 60..200 Hz" },
            { 1600, 900, 59940, 0, "1600x900 @ 59.94 Hz", "refused: a refresh rate outside 60..200 Hz" },
            { 1600, 900, 200001, 0, "1600x900 @ 200.001 Hz", "refused: a refresh rate outside 60..200 Hz" },
            { 1600, 900, 0, 1, "1600x900 flag 1", "refused: unknown flags" },
        };
        /* accepted: the VM118 window sizes, the 1x1 minimum, the former 800x600
         * policy's edges, the pixel bound and the largest 60 Hz clock */
        /* fw x fh: the first X86-SCALED-MODES-01 size (0: none at least 640x480 below the request), computed apart
         * from the plugin (IEEE float32 height (uint32)(w / (W / (float)H)), the plist's widths) */
        static const struct { uint32_t w, h, fw, fh; } good[] = {
            { 1630, 572, 1600, 561 }, { 1324, 626, 1280, 605 }, { 1, 1, 0, 0 }, { 799, 600, 640, 480 },
            { 800, 599, 0, 0 }, { 4096, 4096, 3840, 3840 }, { 16384, 1024, 0, 0 }, { 1024, 16384, 800, 12800 },
        };
        int errors0 = get_int(&plugin_errors);
        uint32_t m0, m1;
        qdp_scanout so;

        r = ops->ui_info(priv, &ui);
        wr(PVG_REG_IOSFC_CMD, 0);
        m0 = rd(PVG_REG_IOSFC_DATA);
        wr(PVG_REG_IOSFC_CMD, 1);
        m1 = rd(PVG_REG_IOSFC_DATA);
        /* X86-SCALED-MODES-01 (L177): this x86 (4 KiB page) device's UI list is the request, then the guest OS's
         * scaled sizes (Tahoe 25C56 IOGraphicsProperties.plist scale-resolutions-4k widths below it); the first for
         * 1600x900 is 1440x810 */
        CHECK(r == 0 && m0 == ((900u << 16) | 1600u) && m1 == ((810u << 16) | 1440u),
              "ui_info 1600x900: %d; mode list [1600x900, 1440x810 ...] (IOSFC_DATA 0x%08x, then 0x%08x)", r, m0, m1);
        r = ops->ui_info(priv, &ui);
        CHECK(r == QDP_UI_INFO_UNCHANGED, "the same request again: %d (QDP_UI_INFO_UNCHANGED)", r);
        for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
            qdp_ui_info b = { .size = sizeof(b), .width = bad[i].w, .height = bad[i].h,
                              .refresh_mhz = bad[i].mhz, .flags = bad[i].flags };
            int n0 = get_int(&ui_info_refusals), rb;
            char line[4096];
            bool logged;

            rb = ops->ui_info(priv, &b);
            logged = wait_ui_info_refusal(n0, line, sizeof(line));
            wr(PVG_REG_IOSFC_CMD, 0);
            m0 = rd(PVG_REG_IOSFC_DATA);
            CHECK(rb == -EINVAL && logged && strstr(line, bad[i].reason) && m0 == ((900u << 16) | 1600u),
                  "ui_info %s: %d (-EINVAL), '%s'; list unchanged (0x%08x) [%s]", bad[i].what, rb,
                  bad[i].reason, m0, line);
        }
        for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
            qdp_ui_info g = { .size = sizeof(g), .width = good[i].w, .height = good[i].h };

            r = ops->ui_info(priv, &g);
            wr(PVG_REG_IOSFC_CMD, 0);
            m0 = rd(PVG_REG_IOSFC_DATA);
            wr(PVG_REG_IOSFC_CMD, 1);
            m1 = rd(PVG_REG_IOSFC_DATA);
            CHECK(r == 0 && m0 == ((good[i].h << 16) | good[i].w) && m1 == ((good[i].fh << 16) | good[i].fw),
                  "ui_info %ux%u accepted: %d; mode list [%ux%u, then %ux%u] (IOSFC_DATA 0x%08x, then 0x%08x)",
                  good[i].w, good[i].h, r, good[i].w, good[i].h, good[i].fw, good[i].fh, m0, m1);
        }
        ui.width = 2560;
        ui.height = 1440;
        ui.width_mm = 600;
        ui.height_mm = 340;
        r = ops->ui_info(priv, &ui);
        wr(PVG_REG_IOSFC_CMD, 0);
        m0 = rd(PVG_REG_IOSFC_DATA);
        CHECK(r == 0 && m0 == ((1440u << 16) | 2560u), "ui_info 2560x1440 600x340 mm: %d, mode 0x%08x",
              r, m0);
        CHECK(ops->get_scanout(priv, &so) && so.width == 1920 && so.height == 1080,
              "scanout stays %ux%u until the guest presents at the new size", so.width, so.height);
        CHECK(get_int(&plugin_errors) == errors0, "no plugin [ERROR] line from ui_info");
    }

    /* 10. GUEST REBOOT: device reset while the old root-FIFO epoch is live, with NO guest
     * FIFO_ENABLE 1->0 (a reboot never runs the kext's teardown).
     * Reference: QEMU apple_gfx_pci_reset() = [pgdev reset] on every device reset
     * (reference/New rerference logs and driver/apple-gfx-pci.m:121-124) =
     * setRootPage(0), setBinaryVersion(0), setEFIDisplay(0) (host decompile
     * ParavirtualizedGraphics-host-lc.c:50724-50743).  Before the reset reached QMetal, boot 2's
     * IOSFC_ENABLE/TASK_PFN/PROTOCOL_VERSION/FIFO_ENABLE sequence was ignored (state machine
     * only advances from IOSFC_READY/UNINITIALIZED, FIFO writes dropped unless GFX_READY) and the
     * first root FIFO write never dispatched (boot 2 of the VM118 run stalled at GET_DEVICE_INFO).
     * The real libmlapi is the unit under test; the only double is the host-services callbacks. */
    {
        const uint64_t task1 = A_IOVA + 0x300000, fifo1 = A_IOVA + 0x400000, shared1 = A_IOVA + 0x500000;
        const uint64_t task2 = A_IOVA + 0x380000, fifo2 = A_IOVA + 0x600000, shared2 = A_IOVA + 0x700000;
        uint32_t nop[3] = { ROOT_CMD_NOP /* CmdNOP, no barriers */, 12, 0x4201 };
        uint32_t pv;
        int n0, rr, irq0;

        /* boot 1: two root commands, so the old write/read pointer (24) is above boot 2's first write */
        pv = fw_boot_sequence(task1, shared1, fifo1);
        CHECK(pv == 6, "boot 1: PROTOCOL_VERSION accepted (0x%x)", pv);
        memcpy(guest + fifo1 + 0x1000, nop, sizeof(nop));
        nop[2] = 0x4202;
        memcpy(guest + fifo1 + 0x1000 + 12, nop, sizeof(nop));
        memset(guest + fifo1, 0, 4);
        wr(PVG_REG_FIFO_WRITE, 24);
        CHECK(wait_reg(PVG_REG_FIFO_READ, 24, 5.0), "boot 1: both root commands drained, FIFO_READ %u",
              rd(PVG_REG_FIFO_READ));

        /* the reset exactly as qdev-host drives it: quiesce -> reset -> resume */
        n0 = reset_done_count();
        const int d0 = get_int(&display_republish_ok);
        r = ops->quiesce(priv);
        rr = ops->reset(priv, VFU_RESET_DEVICE);
        ops->resume(priv);
        /* -[PGDevice teardownDisplays] (host decompile :47793) ends the old boot's displays: the
         * mode target held on the QMetal renderer is returned before the PGDevice reset (a reset
         * that rebuilds a lost VkDevice refuses a remaining owned output lease) and the mode is
         * published again on the Session's renderer; the scanout keeps its geometry. */
        {
            qdp_scanout so;

            for (int i = 0; i < 200 && get_int(&display_republish_ok) == d0; i++) {
                usleep(10 * 1000);   /* the host-log writer thread is asynchronous */
            }
            CHECK(get_int(&display_republish_ok) == d0 + 1,
                  "device reset returned the display target and published the mode again (+%d)",
                  get_int(&display_republish_ok) - d0);
            CHECK(ops->get_scanout(priv, &so) && so.enabled && so.width == 1920 && so.height == 1080,
                  "scanout after the device reset: %ux%u enabled %d", so.width, so.height, so.enabled);
        }
        CHECK(r == 0 && rr == 0 && reset_done_count() == n0 + 1 && plugin_reset_ok >= 1 &&
              plugin_reset_err == 0,
              "VFU_RESET_DEVICE (quiesced) applied the PGDevice reset once (QMetal lifecycle lines +%d)",
              reset_done_count() - n0);
        CHECK(rd(PVG_REG_FIFO_ENABLE) == 0 && rd(PVG_REG_FIFO_READ) == 0 &&
              rd(PVG_REG_PROTOCOL_VERSION) == 0,
              "old epoch retired by the reset alone: FIFO_ENABLE %u FIFO_READ %u PROTOCOL_VERSION 0x%x",
              rd(PVG_REG_FIFO_ENABLE), rd(PVG_REG_FIFO_READ), rd(PVG_REG_PROTOCOL_VERSION));

        /* boot 2: same register sequence, new tuple, FIRST write (12) below boot 1's last (24) */
        pv = fw_boot_sequence(task2, shared2, fifo2);
        CHECK(pv == 6, "boot 2: PROTOCOL_VERSION accepted again (0x%x; 0x80000006 = ignored)", pv);
        nop[2] = 0x4301;
        memcpy(guest + fifo2 + 0x1000, nop, sizeof(nop));
        memset(guest + fifo2, 0, 4);
        /* the client reissues the MSI enable on the same connection: SET_IRQS(MSI, TRIGGER, eventfd).  The test models
         * the plugin's device reset only; QEMU's reset-time interrupt disable and re-enable sequence is outside its
         * coverage. */
        const int msi2 = client_msi(ctx, sock, true);
        irq0 = get_int(&irq_delivered);
        wr(PVG_REG_FIFO_WRITE, 12);
        CHECK(wait_reg(PVG_REG_FIFO_READ, 12, 5.0),
              "boot 2: first root FIFO write dispatches (FIFO_READ %u, want 12)", rd(PVG_REG_FIFO_READ));
        for (int i = 0; i < 5000 && get_int(&irq_delivered) == irq0; i++) {
            usleep(1000);
        }
        /* the completion: its stamp in boot 2's stamps page and the MSI that signals it (the stamp was not asserted
         * while the fixtures sent the CmdDeprecated selector 0x03, whose stamp faults: D-SELFTEST-NOP-STAMP) */
        uint32_t stamp2 = 0;
        memcpy(&stamp2, guest + fifo2, 4);
        CHECK(msi2 == 0 && vfu_irq_trigger_index(ctx) == VFU_DEV_MSI_IRQ && get_int(&irq_delivered) > irq0 &&
              stamp2 == 0x4301,
              "boot 2: completion stamp 0x%x, MSI delivered (+%d; MSI enable reissued on the same connection %d, "
              "trigger index %d, want %d)", stamp2, get_int(&irq_delivered) - irq0, msi2,
              vfu_irq_trigger_index(ctx), VFU_DEV_MSI_IRQ);
        (void)rd(PVG_REG_EVENT_STAMPS);

        /* a doorbell already posted inside QMetal when the host quiesces for the reset: the
         * reset drains accepted work, which needs guest-memory lookups -- it must not wait on a
         * quiesce the same thread holds (watchdog = a wait cycle, not a slow reset).  Race-
         * dependent and NOT a proof of the plugin's quiesce lift in pvg_qmetal_device_reset: a NOP
         * makes no Vulkan submit, so the old epoch's final-submit wait is not exercised (the
         * lift-disabled experiment also passed; an in-flight render at reset is a live-gate item). */
        nop[2] = 0x4302;
        memcpy(guest + fifo2 + 0x1000 + 12, nop, sizeof(nop));
        signal(SIGALRM, reset_deadlock_watchdog);
        wr(PVG_REG_FIFO_WRITE, 24);
        r = ops->quiesce(priv);
        alarm(30);
        rr = ops->reset(priv, VFU_RESET_DEVICE);
        alarm(0);
        ops->resume(priv);
        CHECK(r == 0 && rr == 0 && plugin_reset_err == 0 && rd(PVG_REG_FIFO_ENABLE) == 0,
              "reset with a posted doorbell under quiesce returned (no wait cycle)");
        (void)rd(PVG_REG_EVENT_STAMPS);
    }

    /* 10a. reset of the device keeps the device (fork semantics) */
    r = ops->reset(priv, VFU_RESET_DEVICE);
    CHECK(r == 0 && rd(PVG_REG_DISPLAY_PORT_COUNT) == 1, "VFU_RESET_DEVICE: %d, registers live", r);

    CHECK(get_int(&plugin_errors) == 0, "no plugin [ERROR] lines (%d host-log lines seen)",
          get_int(&log_lines));
    printf("INFO QMetal [ERROR] log lines: %d\n", get_int(&qmetal_errors));

    /* 10b. IN-PROCESS REAL-RENDERER RELOAD (L-WARMSWAP-INPROC-RELOAD)
     * N real device-reload cycles in ONE process: each loads a banner-distinct
     * libmlapi build as an INDEPENDENT base-namespace instance (unique DT_SONAME
     * + RTLD_DEEPBIND; driver-agnostic -- no dlmopen secondary namespace),
     * qmu_destroy + re-create the Session on it, with the device RESET (handshake
     * generation bumped) each time.  Assert: the NEW banner is live (marker
     * differs per cycle), a distinct independent instance handle each cycle,
     * device state re-adopted (FIFO re-arms + consumes), handshake_gen == cycle,
     * 0 new QMU errors, 0 abort/leak/join-hang. */
    int resets_before_reload = reset_done_count(), plugin_resets_before_reload;

    pthread_mutex_lock(&host_lock);
    plugin_resets_before_reload = plugin_reset_ok;
    pthread_mutex_unlock(&host_lock);
    if (reload_n > 0 && reload_golden) {
        CHECK(ops->abi_version >= 4 && ops->reload && ops->backend_report,
              "plugin exposes qdp v4 reload + backend_report (abi %u)", ops->abi_version);
        if (ops->reload && ops->backend_report) {
            char root[256], sib[512], rep[2048];
            const char *slash = strrchr(reload_golden, '/');
            unsigned long prev_instance = 0;
            int ok_cycles = 0;
            int errs_before_all = get_int(&qmetal_errors);
            snprintf(root, sizeof(root), "/tmp/uniq-vgpu-reload-%d", getpid());
            mkdir(root, 0700);
            snprintf(sib, sizeof(sib), "%.*s", slash ? (int)(slash - reload_golden) : 1,
                     slash ? reload_golden : ".");

            printf("INFO reload: %d cycles, golden=%s sibdir=%s\n", reload_n, reload_golden, sib);
            banner_capture_start();   /* tee stderr to catch each build's live banner */
            struct residue res0, res_warm, res_last;
            sample_residue(&res0);
            print_residue("before", 0, &res0);
            res_warm = res0;
            res_last = res0;
            /* 10a. D-QDEV-RELOAD-ROLLBACK-EIO (apple-virgl analysis/20261127-FIX-CANDIDATE-D-QDEV-RELOAD-ROLLBACK-EIO.md):
             * the FIRST reload after boot is a transparent hand-over whose B refuses the state, so the
             * plugin must roll back to the BOOT instance (loaded by its SONAME at realize).  Live
             * (warm-4080, v66, 2026-11-27): "stamp unique SONAME on libmlapi.so: Input/output error",
             * rollback failed, the device died.  The backend's recorded path must be the base
             * instance's absolute file, the reload reports failure, and the boot instance serves on
             * from the same state (PROTOCOL_VERSION 6, FIFO_READ continues, new work consumed). */
            if (reload_noapi) {
                const uint64_t fifo_gpa = B_IOVA + 0x100000, root_gpa = B_IOVA + 0x0f0000;
                uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
                const uint32_t half = 12 * 100;
                qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                     PROT_READ | PROT_WRITE };
                char marker[64], before_path[512] = "", after_path[512] = "";
                char *noapi = mint_instance(reload_noapi, sib, 95, root, marker, sizeof(marker));
                ops->backend_report(priv, rep, sizeof(rep));
                { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", before_path); }
                CHECK(strstr(rep, "reloads=0 ") != NULL && !strncmp(before_path, "path=/", 6),
                      "boot rollback: before the first reload the boot instance's path is an absolute file (%s)",
                      before_path);
                r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                wr(PVG_REG_FIFO_ENABLE, 0);
                memset(guest + B_FILE_OFF + 0x0f0000, 0, 0x1000);
                wr(PVG_REG_PROTOCOL_VERSION, 6);
                wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(root_gpa >> 12));
                wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                wr(PVG_REG_FIFO_OFFSET, 0x1000);
                wr(PVG_REG_FIFO_SIZE, 0x10000);
                wr(PVG_REG_FIFO_ENABLE, 1);
                for (uint32_t i = 0; i < 101; i++) {
                    uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x5000 + i };
                    memcpy(fifo + 0x1000 + 12 * i, nop, sizeof(nop));
                }
                wr(PVG_REG_FIFO_WRITE, half);
                CHECK(wait_reg(PVG_REG_FIFO_READ, half, 5.0), "boot rollback: the boot instance consumed the ring (FIFO_READ %u)",
                      rd(PVG_REG_FIFO_READ));
                r = ops->quiesce(priv);
                int rr = noapi ? ops->reload(priv, noapi, 0) : 0;   /* transparent: suspend -> B refuses -> roll back */
                ops->resume(priv);
                CHECK(noapi && rr != 0, "boot rollback: B without the resume API refuses the boot instance's state (rc=%d)", rr);
                ops->backend_report(priv, rep, sizeof(rep));
                { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", after_path); }
                CHECK(!strcmp(before_path, after_path) && strstr(rep, "reloads=0 ") != NULL,
                      "boot rollback: the boot instance is live again (%s, %s)", after_path,
                      strstr(rep, "reloads=0 ") ? "reloads=0" : "reload count moved");
                CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == half,
                      "boot rollback: resumed from the same state (protocol %u, FIFO_READ %u)",
                      rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                wr(PVG_REG_FIFO_WRITE, half + 12);
                CHECK(wait_reg(PVG_REG_FIFO_READ, half + 12, 5.0), "boot rollback: the device serves new work (FIFO_READ %u)",
                      rd(PVG_REG_FIFO_READ));
                wr(PVG_REG_FIFO_ENABLE, 0);
                r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                free(noapi);
            }
            for (int cyc = 1; cyc <= reload_n; cyc++) {
                char marker[64]; char *inst;
                int errs_before = get_int(&qmetal_errors);
                double tc0 = now_s();

                inst = mint_instance(reload_golden, sib, cyc, root, marker, sizeof(marker));
                CHECK(inst != NULL, "cycle %d: mint banner-distinct instance (marker=%s)",
                      cyc, inst ? marker : "FAILED");
                if (!inst) { break; }

                /* quiesce -> in-process reload (destroy + dlmopen + re-create,
                 * device reset) -> resume : exactly the qdev-host control path */
                r = ops->quiesce(priv);
                int rr = ops->reload(priv, inst, QDP_RELOAD_RESET);
                ops->resume(priv);
                double reload_ms = (now_s() - tc0) * 1000.0;
                CHECK(r == 0 && rr == 0, "cycle %d: quiesce+reload+resume rc=%d/%d in %.0f ms",
                      cyc, r, rr, reload_ms);
                if (rr) { free(inst); break; }

                ops->backend_report(priv, rep, sizeof(rep));
                /* NEW banner live (marker for THIS cycle), handshake bumped, 0 new errors.
                 * The banner is captured from the library's own stderr output. */
                usleep(50 * 1000);   /* let the reader thread drain the pipe */
                char banner[256]; get_live_banner(banner, sizeof(banner));
                CHECK(strstr(banner, marker) != NULL,
                      "cycle %d: NEW banner live (git/marker differ): %s", cyc, banner);
                char want_hs[64]; snprintf(want_hs, sizeof(want_hs), "handshake_gen=%d", cyc);
                CHECK(strstr(rep, want_hs) != NULL, "cycle %d: HandshakeGeneration bumped (%s)",
                      cyc, want_hs);
                char want_rl[64]; snprintf(want_rl, sizeof(want_rl), "reloads=%d", cyc);
                CHECK(strstr(rep, want_rl) != NULL, "cycle %d: reload count == %d", cyc, cyc);
                CHECK(get_int(&qmetal_errors) == errs_before,
                      "cycle %d: 0 new QMU [ERROR] lines (%d)", cyc,
                      get_int(&qmetal_errors) - errs_before);

                /* Driver-agnostic co-residency: the fresh libmlapi loads as an
                 * INDEPENDENT instance in the BASE link-map namespace (lmid==0;
                 * NOT a dlmopen secondary namespace, which SIGSEGVs on ICDs that
                 * RTLD_GLOBAL-dlopen inside vkCreateDevice, e.g. NVIDIA).  Prove
                 * independence by a distinct, non-NULL instance handle each cycle
                 * -- in tandem with the NEW-banner-live check above, which is the
                 * semantic contamination detector (a preempted/aliased instance
                 * would still carry the OLD banner). */
                unsigned long inst_h = 0;
                { char *p = strstr(rep, "instance="); if (p) inst_h = strtoul(p + 9, NULL, 0); }
                CHECK(inst_h != 0 && inst_h != prev_instance,
                      "cycle %d: independent base-ns instance=0x%lx (was 0x%lx)",
                      cyc, inst_h, prev_instance);
                prev_instance = inst_h;

                /* device state re-adopted: re-arm the FIFO on the new session and
                 * confirm it consumes a NOP (FIFO_READ advances) */
                {
                    const uint64_t fifo_gpa = B_IOVA + 0x100000;
                    uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
                    uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x4200 + cyc };
                    /* B was unregistered in step 8; re-register for the probe */
                    qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                         PROT_READ | PROT_WRITE };
                    r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                    /* replay the minimal boot handshake the guest does on its
                     * post-reset re-handshake, so the re-created session reaches
                     * GFX_READY (not UNINITIALIZED): negotiate protocol v6 + the
                     * shared-state page, re-adopting the parked memory tables */
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)((B_IOVA + 0x100000) >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    memcpy(fifo + 0x1000, nop, sizeof(nop));
                    memset(fifo, 0, 4);
                    wr(PVG_REG_FIFO_WRITE, 12);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, 12, 5.0),
                          "cycle %d: re-adopted session consumes FIFO NOP (FIFO_READ %u)",
                          cyc, rd(PVG_REG_FIFO_READ));
                    wr(PVG_REG_FIFO_ENABLE, 0);
                    r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                }
                free(inst);
                ok_cycles++;
                sample_residue(&res_last);
                print_residue("after", cyc, &res_last);
                if (cyc == RESIDUE_WARM_CYCLES) res_warm = res_last;
            }
            printf("INFO reload: %d/%d cycles OK, 0 new QMU errors=%s\n", ok_cycles, reload_n,
                   get_int(&qmetal_errors) == errs_before_all ? "yes" : "NO");
            /* 10b'. A retired instance keeps nothing (D-RELOAD-RESIDUE): after the
             * warm-up cycles (first-use caches of the shared ICD/loader), further
             * reloads leave the thread count, the GPU device fds and the retired
             * copies' mappings flat and the resident memory within a fixed bound
             * per cycle.  Measured only on runs long enough to separate growth
             * from warm-up. */
            if (ok_cycles == reload_n && reload_n >= RESIDUE_MIN_CYCLES) {
                const int span = reload_n - RESIDUE_WARM_CYCLES;
                const long rss_per = (res_last.rss_kb - res_warm.rss_kb) / span;
                CHECK(res_last.threads <= res_warm.threads,
                      "reload residue: threads %ld after cycle %d -> %ld after cycle %d (no retired-instance thread)",
                      res_warm.threads, RESIDUE_WARM_CYCLES, res_last.threads, reload_n);
                CHECK(res_last.gpu_fds <= res_warm.gpu_fds,
                      "reload residue: GPU device fds %d -> %d (each retired VkInstance/VkDevice released)",
                      res_warm.gpu_fds, res_last.gpu_fds);
                CHECK(res_last.copy_maps <= res_warm.copy_maps,
                      "reload residue: retired unique-SONAME copy mappings %d -> %d (retired copies unmapped)",
                      res_warm.copy_maps, res_last.copy_maps);
                CHECK(rss_per <= RESIDUE_RSS_KB_PER_CYCLE,
                      "reload residue: RSS %ld -> %ld kB over %d cycles = %ld kB/cycle (bound %d; anon %ld -> %ld, file %ld -> %ld)",
                      res_warm.rss_kb, res_last.rss_kb, span, rss_per, RESIDUE_RSS_KB_PER_CYCLE,
                      res_warm.anon_kb, res_last.anon_kb, res_warm.file_kb, res_last.file_kb);
            }

            /* 10c. HEALTH-GATE ROLLBACK: inject a BAD reload (a valid .so that is
             * NOT a libmlapi -> the vtable bind fails after the old Session is
             * already destroyed, device down), then auto-rollback by reloading a
             * known-good instance.  Proves the vtable gate + rollback recovery. */
            {
                char marker[64]; char badrep[2048];
                char *good = mint_instance(reload_golden, sib, 99, root, marker, sizeof(marker));
                /* a non-libmlapi .so: the shipped backing_A.so has no qmu_* */
                const char *bad = "plugins/uniq-vgpu/backing_A.so";
                long reloads_before = 0;
                ops->backend_report(priv, rep, sizeof(rep));
                { char *p = strstr(rep, "reloads="); if (p) reloads_before = atol(p + 8); }

                r = ops->quiesce(priv);
                /* D-QDEV-RELOAD-ROLLBACK-EIO: a missing library reports its real cause (was EIO) */
                int rn = ops->reload(priv, "/nonexistent-uniq-vgpu-selftest/libmlapi.so", QDP_RELOAD_RESET);
                CHECK(rn == -ENOENT, "rollback: a missing library is reported as ENOENT, not EIO (rc=%d %s)", rn, strerror(-rn));
                int rr = ops->reload(priv, bad, QDP_RELOAD_RESET);
                CHECK(rr != 0, "rollback: BAD reload (non-libmlapi) rejected by the vtable gate (rc=%d)", rr);
                /* device is down (Session destroyed, new bind failed): roll back */
                int rb = good ? ops->reload(priv, good, QDP_RELOAD_RESET) : -1;
                ops->resume(priv);
                ops->backend_report(priv, badrep, sizeof(badrep));
                long reloads_after = 0;
                { char *p = strstr(badrep, "reloads="); if (p) reloads_after = atol(p + 8); }
                CHECK(rb == 0 && reloads_after == reloads_before + 1,
                      "rollback: auto-rollback to good instance restored the device (rc=%d, reloads %ld->%ld)",
                      rb, reloads_before, reloads_after);
                usleep(50 * 1000);
                char banner[256]; get_live_banner(banner, sizeof(banner));
                CHECK(strstr(banner, marker) != NULL, "rollback: good banner live after recovery: %s", banner);
                free(good);
            }

            /* 10d. RELOAD WITH ACCEPTED GUEST-MEMORY WORK IN FLIGHT -- the live hang shape
             * (apple-virgl evidence/runs/uiinfo-main-candidate-20261118T1813Z G7 and
             * reload-deadlock-20261118T2110Z): qdev-host serializes BAR0 MMIO and the control
             * socket on its main loop, so the guest's doorbell is ACCEPTED before the host
             * quiesces for `reload`, and QMetal's FIFO worker is still consuming the ring when
             * the quiesce takes the guest-memory table write side.  The reload drain
             * (qmu_session_quiesce_host_callback_producers: accepted-work barrier, FIFO/EXEC3/
             * display worker joins, qmu_vk_wait_all_retired) waits for that worker, whose next
             * lookup waits for the write side the SAME thread holds.  QMetal's contract for
             * that drain: "no main-AIO/BQL dependency locks may be held" (qmu_session.cpp).
             * The precondition is ASSERTED, not assumed: FIFO_READ < FIFO_WRITE after a 100 ms
             * hold under the quiesce (the worker is parked behind the write side).  Watchdog
             * = a wait cycle (SIGALRM -> FAIL + _exit). */
            {
                const uint64_t fifo_gpa = B_IOVA + 0x100000;
                uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
                const uint32_t nops = 5000, wptr = 12 * 5000;   /* 60000 of the 64 KiB ring */
                qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                     PROT_READ | PROT_WRITE };
                char marker[64];
                char *inst = mint_instance(reload_golden, sib, 98, root, marker, sizeof(marker));
                uint32_t fr = 0;
                int attempt, parked = 0;

                CHECK(inst != NULL, "in-flight reload: mint instance (marker=%s)", inst ? marker : "FAILED");
                r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                signal(SIGALRM, reload_inflight_watchdog);
                for (attempt = 1; inst && attempt <= 5 && !parked; attempt++) {
                    /* the guest's boot handshake on the current Session, then a full ring */
                    wr(PVG_REG_FIFO_ENABLE, 0);
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    for (uint32_t i = 0; i < nops; i++) {
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x5000 + i };
                        memcpy(fifo + 0x1000 + 12 * i, nop, sizeof(nop));
                    }
                    memset(fifo, 0, 4);
                    wr(PVG_REG_FIFO_WRITE, wptr);          /* doorbell accepted ... */
                    r = ops->quiesce(priv);                /* ... then the host quiesces */
                    usleep(100 * 1000);
                    inflight_phase = "precondition FIFO_READ readback under the quiesce";
                    alarm(30);
                    fr = rd(PVG_REG_FIFO_READ);
                    alarm(0);
                    parked = r == 0 && fr < wptr;
                    if (!parked) {
                        ops->resume(priv);                 /* the worker beat the quiesce: retry */
                    }
                }
                CHECK(parked, "in-flight reload precondition: accepted FIFO work parked behind the "
                      "quiesce (FIFO_READ %u < FIFO_WRITE %u, attempt %d)", fr, wptr, attempt - 1);
                if (parked) {
                    double tr0 = now_s();
                    int errs_before = get_int(&qmetal_errors);

                    inflight_phase = "reload under the quiesce with accepted FIFO work in flight";
                    alarm(30);
                    int rr = ops->reload(priv, inst, QDP_RELOAD_RESET);
                    alarm(0);
                    ops->resume(priv);
                    CHECK(rr == 0, "in-flight reload: quiesce+reload+resume with accepted FIFO work "
                          "in flight returned rc=%d in %.0f ms (no wait cycle)", rr, (now_s() - tr0) * 1000.0);
                    usleep(50 * 1000);
                    char banner[256]; get_live_banner(banner, sizeof(banner));
                    CHECK(strstr(banner, marker) != NULL, "in-flight reload: NEW banner live: %s", banner);
                    /* the re-created Session serves the guest's next re-handshake */
                    uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x4298 };
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    memcpy(fifo + 0x1000, nop, sizeof(nop));
                    wr(PVG_REG_FIFO_WRITE, 12);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, 12, 5.0),
                          "in-flight reload: re-created session consumes FIFO NOP (FIFO_READ %u)",
                          rd(PVG_REG_FIFO_READ));
                    CHECK(get_int(&qmetal_errors) == errs_before,
                          "in-flight reload: 0 new QMU [ERROR] lines (%d)", get_int(&qmetal_errors) - errs_before);
                    wr(PVG_REG_FIFO_ENABLE, 0);
                } else {
                    ops->resume(priv);
                }
                r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                free(inst);
            }
            /* 10e. TRANSPARENT RELOAD WITH STATE HAND-OVER (apple-virgl plan 20261118 H1): a
             * reload WITHOUT --reset under a booted guest suspends the old Session (reference
             * willSuspend/finishSuspend -> DSGP v2 blob) and resumes the new one from it
             * (willResumeWithSuspendState/didResume).  The guest does NOT re-handshake: the
             * new Session must already be past UNINITIALIZED (PROTOCOL_VERSION reads 6), its
             * FIFO_READ continues from the old Session's, the queued rest of the ring is
             * consumed exactly once, no handshake bump, 0 new QMU errors.  With
             * --reload-noapi, a B without the resume API refuses the state and the plugin
             * rolls back to A resumed from the same blob (the reload reports failure, the
             * guest keeps running). */
                    {
                const uint64_t fifo_gpa = B_IOVA + 0x100000;
                uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
                const uint32_t nops = 200, half = 12 * 100, full = 12 * 200;
                qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                     PROT_READ | PROT_WRITE };
                char marker[64];
                char *inst = mint_instance(reload_golden, sib, 97, root, marker, sizeof(marker));
                CHECK(inst != NULL, "hand-over reload: mint instance (marker=%s)", inst ? marker : "FAILED");
                r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                if (inst) {
                    /* The root node is its own page (as a guest allocates it): the root FIFO's
                     * stamp memory lives at the ring base page (createRootFifo), so sharing
                     * that page would make stamp values read as task-root words. */
                    const uint64_t root_gpa = B_IOVA + 0x0f0000;
                    wr(PVG_REG_FIFO_ENABLE, 0);
                    memset(guest + B_FILE_OFF + 0x0f0000, 0, 0x1000);   /* no children, tasks, displays */
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(root_gpa >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    for (uint32_t i = 0; i < nops; i++) {
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6000 + i };
                        memcpy(fifo + 0x1000 + 12 * i, nop, sizeof(nop));
                    }
                    wr(PVG_REG_FIFO_WRITE, half);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, half, 5.0), "hand-over reload: A consumed the first half (FIFO_READ %u)",
                          rd(PVG_REG_FIFO_READ));
                    ops->backend_report(priv, rep, sizeof(rep));
                    CHECK(strstr(rep, " state_handover=1 ") != NULL, "hand-over reload: backend reports state_handover=1");
                    char hs_before[64] = "";
                    { char *p = strstr(rep, "handshake_gen="); if (p) sscanf(p, "%63s", hs_before); }
                    int errs_before = get_int(&qmetal_errors);
                    double t0r = now_s();
                    r = ops->quiesce(priv);
                    int rr = ops->reload(priv, inst, 0);     /* transparent: no --reset */
                    ops->resume(priv);
                    CHECK(r == 0 && rr == 0, "hand-over reload: quiesce+reload(no reset)+resume rc=%d/%d in %.0f ms",
                          r, rr, (now_s() - t0r) * 1000.0);
                    usleep(50 * 1000);
                    char banner[256]; get_live_banner(banner, sizeof(banner));
                    CHECK(strstr(banner, marker) != NULL, "hand-over reload: NEW banner live: %s", banner);
                    CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6, "hand-over reload: B is past UNINITIALIZED "
                          "without a re-handshake (PROTOCOL_VERSION %u)", rd(PVG_REG_PROTOCOL_VERSION));
                    CHECK(rd(PVG_REG_FIFO_READ) == half, "hand-over reload: B continues A's FIFO_READ (%u)",
                          rd(PVG_REG_FIFO_READ));
                    wr(PVG_REG_FIFO_WRITE, full);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, full, 5.0), "hand-over reload: B consumes the queued rest "
                          "(FIFO_READ %u)", rd(PVG_REG_FIFO_READ));
                    {
                        /* D-RELOAD-MODELIST: the display client's list (step 9b accepted
                         * [2560x1440]) is client state (-[_PGDisplay setNub:] hands its
                         * modeList to every Nub, 7ffb1405b4ef); B serves it, not its
                         * configured three modes. */
                        uint32_t m0, m1;
                        wr(PVG_REG_IOSFC_CMD, 0);
                        m0 = rd(PVG_REG_IOSFC_DATA);
                        wr(PVG_REG_IOSFC_CMD, 1);
                        m1 = rd(PVG_REG_IOSFC_DATA);
                        CHECK(m0 == ((1440u << 16) | 2560u) && m1 == ((1296u << 16) | 2304u),
                              "hand-over reload: B serves the accepted ui_info mode list [2560x1440, 2304x1296 ...] "
                              "(X86-SCALED-MODES-01; IOSFC_DATA 0x%08x, then 0x%08x)", m0, m1);
                    }
                    ops->backend_report(priv, rep, sizeof(rep));
                    char hs_after[64] = "";
                    { char *p = strstr(rep, "handshake_gen="); if (p) sscanf(p, "%63s", hs_after); }
                    CHECK(!strcmp(hs_before, hs_after), "hand-over reload: no handshake bump (%s -> %s)", hs_before, hs_after);
                    CHECK(get_int(&qmetal_errors) == errs_before, "hand-over reload: 0 new QMU [ERROR] lines (%d)",
                          get_int(&qmetal_errors) - errs_before);

                    if (reload_noapi) {
                        char *noapi = mint_instance(reload_noapi, sib, 96, root, marker, sizeof(marker));
                        char before_path[512] = "";
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", before_path); }
                        int errs_rb = get_int(&qmetal_errors);
                        r = ops->quiesce(priv);
                        rr = noapi ? ops->reload(priv, noapi, 0) : 0;
                        ops->resume(priv);
                        CHECK(noapi && rr != 0, "hand-over rollback: B without the resume API refuses the state (rc=%d)", rr);
                        ops->backend_report(priv, rep, sizeof(rep));
                        char after_path[512] = "";
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", after_path); }
                        CHECK(!strcmp(before_path, after_path), "hand-over rollback: A is live again (%s)", after_path);
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == full,
                              "hand-over rollback: A resumed from the same state (protocol %u, FIFO_READ %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6fff };
                        memcpy(fifo + 0x1000 + full, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, full + 12);
                        CHECK(wait_reg(PVG_REG_FIFO_READ, full + 12, 5.0), "hand-over rollback: A consumes new work "
                              "(FIFO_READ %u)", rd(PVG_REG_FIFO_READ));
                        printf("INFO hand-over rollback: QMU [ERROR] lines during the refused reload: %d (expected: the refusal)\n",
                               get_int(&qmetal_errors) - errs_rb);
                        free(noapi);
                    }
                    if (reload_unloadable) {
                        /* 10f. D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK (apple-virgl evidence/runs/main-v79-20261128
                         * hpcaps): a transparent reload to a successor whose dlopen fails ("undefined
                         * symbol") must be refused BEFORE anything is torn down: the live Session keeps
                         * serving the guest, the refusal names the dlopen reason, and the next good
                         * transparent reload still finds a Session to hand over.  Before the fix the old
                         * Session was destroyed first, the dlopen failed, nothing rolled back (device
                         * dead, reply ENOENT) and a later reload re-created a Session without the
                         * guest's state (guest display dark). */
                        char before_path[512] = "", after_path[512] = "", m93[64];
                        long reloads_before = -1, reloads_after = -2;
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", before_path); }
                        { char *p = strstr(rep, "reloads="); if (p) reloads_before = atol(p + 8); }
                        const uint32_t pos = rd(PVG_REG_FIFO_READ);
                        r = ops->quiesce(priv);
                        int ru = ops->reload(priv, reload_unloadable, 0);   /* transparent */
                        ops->resume(priv);
                        CHECK(ru == -ELIBACC, "unloadable successor: the reload is refused as a library load "
                              "failure (rc=%d %s)", ru, strerror(-ru));
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", after_path); }
                        { char *p = strstr(rep, "reloads="); if (p) reloads_after = atol(p + 8); }
                        CHECK(!strcmp(before_path, after_path) && reloads_after == reloads_before,
                              "unloadable successor: the served library and reload count are unchanged (%s, reloads "
                              "%ld -> %ld)", after_path, reloads_before, reloads_after);
                        {
                            const char *e = strstr(rep, "last_reload_error='");
                            CHECK(e && strstr(e, "undefined symbol") && strstr(e, "uvg_selftest_unresolved_symbol"),
                                  "unloadable successor: the backend report names the dlopen reason (%.200s)",
                                  e ? e : "no last_reload_error");
                        }
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos,
                              "unloadable successor: the live Session is untouched (protocol %u, FIFO_READ %u, was %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ), pos);
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6ffe };
                        memcpy(fifo + 0x1000 + pos, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, pos + 12);
                        CHECK(wait_reg(PVG_REG_FIFO_READ, pos + 12, 5.0),
                              "unloadable successor: the live Session consumes new work (FIFO_READ %u)",
                              rd(PVG_REG_FIFO_READ));
                        char *good = mint_instance(reload_golden, sib, 93, root, m93, sizeof(m93));
                        r = ops->quiesce(priv);
                        int rg = good ? ops->reload(priv, good, 0) : -1;   /* transparent */
                        ops->resume(priv);
                        CHECK(rg == 0 && rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos + 12,
                              "unloadable successor: the next transparent reload hands the live state over (rc=%d, "
                              "protocol %u, FIFO_READ %u)", rg, rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                        free(good);
                    }
                    if (reload_gpu) {
                        /* 10h. B13-G1-GPU-SELECT-01 / B13-G4-PHYS-IDENTITY-01 (lane L130): a reload target may end in
                         * ",gpu=SEL"; the plugin passes SEL to the successor's qmu_get_private_physical_gpu_v1 as the
                         * creating thread's selector (never the environment).  On the test ICD (one GPU): a malformed
                         * suffix is refused before anything is loaded; a foreign deviceUUID is refused by the
                         * successor's probe_selector before any suspend or teardown (the live Session keeps serving);
                         * the ICD's own deviceUUID is accepted; the report names the Session's GPU throughout. */
                        char own[64] = "", path0[512] = "", path1[512] = "", tgt[700], uu[64] = "";
                        long rl0 = -1, rl1 = -2;
                        const char *gp;
                        ops->backend_report(priv, rep, sizeof(rep));
                        gp = strstr(rep, "gpu_uuid=");
                        if (gp) sscanf(gp + 9, "%63s", own);
                        CHECK(gp && strlen(own) == 36 && strstr(rep, " device_lost=0 "),
                              "10h: the report names the Session's GPU (gpu_uuid=%s) and device_lost=0 (%.160s)", own,
                              gp ? gp : rep);
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path0); }
                        { char *p = strstr(rep, "reloads="); if (p) rl0 = atol(p + 8); }
                        const uint32_t pos = rd(PVG_REG_FIFO_READ);
                        char m81[64], m82[64], m83[64], m84[64];
                        char *bad = mint_instance(reload_golden, sib, 81, root, m81, sizeof(m81));
                        snprintf(tgt, sizeof(tgt), "%s,gpu=gpu0", bad ? bad : "-");
                        r = ops->quiesce(priv);
                        int rm = bad ? ops->reload(priv, tgt, 0) : 0;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path1); }
                        { char *p = strstr(rep, "reloads="); if (p) rl1 = atol(p + 8); }
                        CHECK(bad && rm == -EINVAL && !strcmp(path0, path1) && rl1 == rl0,
                              "10h: a malformed ,gpu= suffix is refused before any load or teardown (rc=%d, %s, reloads "
                              "%ld -> %ld)", rm, path1, rl0, rl1);
                        char *foreign = mint_instance(reload_golden, sib, 82, root, m82, sizeof(m82));
                        snprintf(tgt, sizeof(tgt), "%s,gpu=ffffffff-ffff-ffff-ffff-fffffffffffe", foreign ? foreign : "-");
                        r = ops->quiesce(priv);
                        int rf = foreign ? ops->reload(priv, tgt, 0) : 0;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        path1[0] = '\0';
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path1); }
                        { char *p = strstr(rep, "reloads="); if (p) rl1 = atol(p + 8); }
                        gp = strstr(rep, "gpu_uuid=");
                        uu[0] = '\0';
                        if (gp) sscanf(gp + 9, "%63s", uu);
                        CHECK(foreign && rf == -ENODEV && !strcmp(path0, path1) && rl1 == rl0 && !strcmp(uu, own) &&
                              strstr(rep, "names no single GPU of the successor"),
                              "10h: a foreign deviceUUID is refused by the successor's own matcher before any suspend or "
                              "teardown; %s keeps serving on its GPU (rc=%d, served %s, reloads %ld -> %ld, gpu_uuid=%s)",
                              path0, rf, path1, rl0, rl1, uu);
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos,
                              "10h: after the refusal the state is the same (protocol %u, FIFO_READ %u, was %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ), pos);
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6ffd };
                        memcpy(fifo + 0x1000 + pos, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, pos + 12);
                        CHECK(wait_reg(PVG_REG_FIFO_READ, pos + 12, 5.0),
                              "10h: the live Session consumes new work (FIFO_READ %u)", rd(PVG_REG_FIFO_READ));
                        char *mine = mint_instance(reload_golden, sib, 83, root, m83, sizeof(m83));
                        snprintf(tgt, sizeof(tgt), "%s,gpu=%s", mine ? mine : "-", own);
                        r = ops->quiesce(priv);
                        int ro = mine ? ops->reload(priv, tgt, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        path1[0] = '\0';
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path1); }
                        gp = strstr(rep, "gpu_uuid=");
                        uu[0] = '\0';
                        if (gp) sscanf(gp + 9, "%63s", uu);
                        char want_path[600];
                        snprintf(want_path, sizeof(want_path), "path=%s", mine ? mine : "-");
                        CHECK(mine && ro == 0 && !strcmp(path1, want_path) && !strcmp(uu, own) &&
                              rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos + 12,
                              "10h: the own deviceUUID is accepted: served %s (the path without the suffix), gpu_uuid=%s, "
                              "state handed over (rc=%d, protocol %u, FIFO_READ %u)", path1, uu, ro,
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                        char *plain = mint_instance(reload_golden, sib, 84, root, m84, sizeof(m84));
                        r = ops->quiesce(priv);
                        int rp = plain ? ops->reload(priv, plain, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        gp = strstr(rep, "gpu_uuid=");
                        uu[0] = '\0';
                        if (gp) sscanf(gp + 9, "%63s", uu);
                        CHECK(plain && rp == 0 && !strcmp(uu, own) && strstr(rep, " device_lost=0 "),
                              "10h: a reload without a suffix keeps the live selector (rc=%d, gpu_uuid=%s)", rp, uu);
                        free(bad); free(foreign); free(mine); free(plain);
                    }
                    if (reload_gpu_absent) {
                        /* 10i. B13-G1/G4 degraded peer: GOLDEN does not export qmu_get_private_physical_gpu_v1 (a
                         * libmlapi before the G1/G4 unit).  The report says it does not know the GPU; a ",gpu=" reload
                         * is refused by the preload before any suspend or teardown (no fallback to the default GPU);
                         * a reload without a selector works as before. */
                        char path0[512] = "", path1[512] = "", tgt[700], m85[64], m86[64];
                        long rl0 = -1, rl1 = -2;
                        ops->backend_report(priv, rep, sizeof(rep));
                        CHECK(strstr(rep, " gpu_uuid=? gpu_pci=? device_lost=? path=") != NULL,
                              "10i: without the table the report says gpu_uuid=? gpu_pci=? device_lost=? before path= "
                              "(%.200s)", strstr(rep, "gpu_uuid") ? strstr(rep, "gpu_uuid") : rep);
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path0); }
                        { char *p = strstr(rep, "reloads="); if (p) rl0 = atol(p + 8); }
                        const uint32_t pos = rd(PVG_REG_FIFO_READ);
                        char *sel = mint_instance(reload_golden, sib, 85, root, m85, sizeof(m85));
                        snprintf(tgt, sizeof(tgt), "%s,gpu=0000:01:00.0", sel ? sel : "-");
                        r = ops->quiesce(priv);
                        int rs = sel ? ops->reload(priv, tgt, 0) : 0;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path1); }
                        { char *p = strstr(rep, "reloads="); if (p) rl1 = atol(p + 8); }
                        CHECK(sel && rs == -ENOSYS && !strcmp(path0, path1) && rl1 == rl0 &&
                              strstr(rep, "needs qmu_get_private_physical_gpu_v1"),
                              "10i: a ,gpu= reload to a successor without the table is refused before any suspend or "
                              "teardown (rc=%d, %s, reloads %ld -> %ld)", rs, path1, rl0, rl1);
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6ffc };
                        memcpy(fifo + 0x1000 + pos, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, pos + 12);
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && wait_reg(PVG_REG_FIFO_READ, pos + 12, 5.0),
                              "10i: the live Session is untouched and consumes new work (protocol %u, FIFO_READ %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                        char *plain = mint_instance(reload_golden, sib, 86, root, m86, sizeof(m86));
                        r = ops->quiesce(priv);
                        int rp = plain ? ops->reload(priv, plain, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        CHECK(plain && rp == 0 && strstr(rep, " gpu_uuid=? gpu_pci=? device_lost=? path=") &&
                              rd(PVG_REG_FIFO_READ) == pos + 12,
                              "10i: a reload without a selector works as before (rc=%d, FIFO_READ %u)", rp,
                              rd(PVG_REG_FIFO_READ));
                        free(sel); free(plain);
                    }
                    if (reload_gpu_rollback) {
                        /* 10j. B13-G1-GPU-SELECT-01 rollback (audit HOLD 20261218T013525Z): a ",gpu=SEL" successor
                         * whose Session is created on SEL and which then refuses the suspend state must roll back to
                         * the live library under the live selector, not SEL.  The live library here is a legacy
                         * libmlapi without qmu_get_private_physical_gpu_v1 (GOLDEN) on no selector, so a rollback
                         * that ran under SEL is refused (-ENOSYS) and the device dies; with one GPU the defect is
                         * visible without a second GPU.  The successor is a copy of TBL (with the table) whose
                         * qmu_session_will_resume export is hidden: it creates under SEL, then refuses the state.
                         * Expect: the reload returns the resume refusal, the legacy library serves again from the
                         * same state with the same reload count, and the next suffix-free reload to a legacy
                         * successor is accepted (the live selector is still none: under SEL it would be refused). */
                        char tdir[512], own[64] = "", path0[512] = "", path1[512] = "", tgt[700];
                        char m87[64], m88[64], m89[64], m80[64];
                        long rl0 = -1, rl1 = -2;
                        const char *ts = strrchr(reload_gpu_rollback, '/'), *gp;
                        snprintf(tdir, sizeof(tdir), "%.*s", ts ? (int)(ts - reload_gpu_rollback) : 1,
                                 ts ? reload_gpu_rollback : ".");
                        char *t1 = mint_instance(reload_gpu_rollback, tdir, 87, root, m87, sizeof(m87));
                        r = ops->quiesce(priv);
                        int r1 = t1 ? ops->reload(priv, t1, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        gp = strstr(rep, "gpu_uuid=");
                        if (gp) sscanf(gp + 9, "%63s", own);
                        CHECK(t1 && r1 == 0 && strlen(own) == 36,
                              "10j: a table-enabled instance names the test GPU (rc=%d, gpu_uuid=%s)", r1, own);
                        char *l1 = mint_instance(reload_golden, sib, 88, root, m88, sizeof(m88));
                        r = ops->quiesce(priv);
                        int r2 = l1 ? ops->reload(priv, l1, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path0); }
                        { char *p = strstr(rep, "reloads="); if (p) rl0 = atol(p + 8); }
                        CHECK(l1 && r2 == 0 && strstr(rep, " gpu_uuid=? gpu_pci=? device_lost=? path="),
                              "10j: the legacy library (no table, no selector) is live (rc=%d, %s)", r2, path0);
                        const uint32_t pos = rd(PVG_REG_FIFO_READ);
                        char *t2 = mint_instance(reload_gpu_rollback, tdir, 89, root, m89, sizeof(m89));
                        int hd = t2 ? hide_dynstr_export(t2, "qmu_session_will_resume") : -1;
                        CHECK(t2 && hd == 0, "10j: the successor copy hides qmu_session_will_resume (%d)", hd);
                        snprintf(tgt, sizeof(tgt), "%s,gpu=%s", t2 ? t2 : "-", own);
                        int errs_rb = get_int(&qmetal_errors);
                        r = ops->quiesce(priv);
                        int rr = (t2 && hd == 0) ? ops->reload(priv, tgt, 0) : 0;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", path1); }
                        { char *p = strstr(rep, "reloads="); if (p) rl1 = atol(p + 8); }
                        CHECK(rr == -ENOSYS, "10j: the ,gpu= successor without the resume API refuses the state; the "
                              "reload returns that refusal (rc=%d %s)", rr, strerror(rr < 0 ? -rr : 0));
                        CHECK(!strcmp(path0, path1) && rl1 == rl0 && strstr(rep, " gpu_uuid=? gpu_pci=? device_lost=? path="),
                              "10j: the rollback restored the legacy library on its own (no) selector (%s, reloads %ld -> "
                              "%ld)", path1, rl0, rl1);
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos,
                              "10j: resumed from the same state (protocol %u, FIFO_READ %u, was %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ), pos);
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6ffb };
                        memcpy(fifo + 0x1000 + pos, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, pos + 12);
                        CHECK(wait_reg(PVG_REG_FIFO_READ, pos + 12, 5.0),
                              "10j: the restored library consumes new work (FIFO_READ %u)", rd(PVG_REG_FIFO_READ));
                        printf("INFO 10j: QMU [ERROR] lines during the refused reload: %d (expected: the refusal)\n",
                               get_int(&qmetal_errors) - errs_rb);
                        char *l2 = mint_instance(reload_golden, sib, 80, root, m80, sizeof(m80));
                        r = ops->quiesce(priv);
                        int r3 = l2 ? ops->reload(priv, l2, 0) : -1;
                        ops->resume(priv);
                        ops->backend_report(priv, rep, sizeof(rep));
                        CHECK(l2 && r3 == 0 && rd(PVG_REG_FIFO_READ) == pos + 12,
                              "10j: the live selector is still none: a suffix-free reload to a legacy successor is "
                              "accepted (rc=%d, FIFO_READ %u, last_reload_error=%.120s)", r3, rd(PVG_REG_FIFO_READ),
                              strstr(rep, "last_reload_error=") ? strstr(rep, "last_reload_error=") : "?");
                        free(t1); free(l1); free(t2); free(l2);
                    }
                    if (reload_ppi_noexport) {
                        /* 10g. D-ARM64-DISPLAY-PHYSICAL-SIZE (ruling 20261130T130421Z): with display-ppi a
                         * new Session needs qmu_display_set_mode_list, and the export is optional to the
                         * binder.  A transparent reload to a bindable successor without it must be refused
                         * BEFORE any suspend or teardown (the D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK contract of
                         * qdev-host 778b7278b): the live Session keeps serving, the refusal names the
                         * missing export, the served library and reload count stay.  Before the fix the old
                         * Session was torn down and pvg_create_session refused the successor (-ENOTSUP),
                         * leaving the device without a Session. */
                        char before_path[512] = "", after_path[512] = "", m91[64];
                        long reloads_before = -1, reloads_after = -2;
                        char *nox = mint_instance(reload_golden, sib, 91, root, m91, sizeof(m91));
                        int hid = nox ? hide_dynstr_export(nox, "qmu_display_set_mode_list") : -1;
                        CHECK(nox && hid == 0, "no-export successor: %s minted without the qmu_display_set_mode_list "
                              "export (%d)", nox ? nox : "(mint failed)", hid);
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", before_path); }
                        { char *p = strstr(rep, "reloads="); if (p) reloads_before = atol(p + 8); }
                        const uint32_t pos = rd(PVG_REG_FIFO_READ);
                        r = ops->quiesce(priv);
                        int rn = (nox && hid == 0) ? ops->reload(priv, nox, 0) : -1;   /* transparent */
                        ops->resume(priv);
                        CHECK(rn == -ENOSYS, "no-export successor under display-ppi=%u: the reload is refused before "
                              "any teardown (rc=%d %s)", reload_ppi_noexport, rn, strerror(rn < 0 ? -rn : 0));
                        ops->backend_report(priv, rep, sizeof(rep));
                        { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", after_path); }
                        { char *p = strstr(rep, "reloads="); if (p) reloads_after = atol(p + 8); }
                        CHECK(!strcmp(before_path, after_path) && reloads_after == reloads_before,
                              "no-export successor: the served library and reload count are unchanged (%s, reloads "
                              "%ld -> %ld)", after_path, reloads_before, reloads_after);
                        {
                            const char *e = strstr(rep, "last_reload_error='");
                            CHECK(e && strstr(e, "qmu_display_set_mode_list") && strstr(e, "display-ppi"),
                                  "no-export successor: the backend report names the missing export (%.200s)",
                                  e ? e : "no last_reload_error");
                        }
                        CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos,
                              "no-export successor: the live Session is untouched (protocol %u, FIFO_READ %u, was %u)",
                              rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ), pos);
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x6ffd };
                        memcpy(fifo + 0x1000 + pos, nop, sizeof(nop));
                        wr(PVG_REG_FIFO_WRITE, pos + 12);
                        CHECK(wait_reg(PVG_REG_FIFO_READ, pos + 12, 5.0),
                              "no-export successor: the live Session consumes new work (FIFO_READ %u)",
                              rd(PVG_REG_FIFO_READ));
                        free(nox);
                        /* 10g-long (ruling 20261202T110258Z, finding 1): last_reload_error is a 512-byte field
                         * (pvg.h).  For a successor path of 511 bytes or more the report must still name the
                         * missing export and the display-ppi: the reason comes first, only the path is cut.
                         * The same no-export copy, minted under a 500-byte directory (path 520 bytes). */
                        {
                            char deep[600], ml[64], lrep[2048], lerr[600] = "";
                            size_t dl = (size_t)snprintf(deep, sizeof(deep), "%s", root);
                            while (dl < 500) {
                                size_t seg = 500 - dl - 1;
                                if (seg > 200) { seg = 200; }
                                if (seg < 1) { break; }
                                deep[dl++] = '/';
                                memset(deep + dl, 'p', seg);
                                dl += seg;
                                deep[dl] = '\0';
                                (void)mkdir(deep, 0700);
                            }
                            char *lp = mint_instance(reload_golden, sib, 92, deep, ml, sizeof(ml));
                            int lh = lp ? hide_dynstr_export(lp, "qmu_display_set_mode_list") : -1;
                            CHECK(lp && lh == 0 && strlen(lp) >= 511, "long-path no-export successor: minted without the "
                                  "export, path %zu bytes (>= 511, the field is 512)", lp ? strlen(lp) : 0);
                            const uint32_t pos2 = rd(PVG_REG_FIFO_READ);
                            r = ops->quiesce(priv);
                            int rl = (lp && lh == 0) ? ops->reload(priv, lp, 0) : -1;   /* transparent */
                            ops->resume(priv);
                            ops->backend_report(priv, lrep, sizeof(lrep));
                            {
                                const char *e = strstr(lrep, "last_reload_error='");
                                if (e) {
                                    e += strlen("last_reload_error='");
                                    const char *q = strrchr(e, '\'');
                                    if (q && q >= e) { snprintf(lerr, sizeof(lerr), "%.*s", (int)(q - e), e); }
                                }
                            }
                            char want_ppi[32];
                            snprintf(want_ppi, sizeof(want_ppi), "display-ppi=%u", reload_ppi_noexport);
                            CHECK(rl == -ENOSYS && strstr(lerr, "qmu_display_set_mode_list") && strstr(lerr, want_ppi) &&
                                  strlen(lerr) <= 511, "long-path no-export successor: refused (rc=%d) and the report keeps "
                                  "the missing export and %s (%zu bytes: %.120s...)", rl, want_ppi, strlen(lerr), lerr);
                            CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == pos2,
                                  "long-path no-export successor: the live Session is untouched (protocol %u, FIFO_READ %u)",
                                  rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                            uint32_t nop2[3] = { ROOT_CMD_NOP, 12, 0x6ffe };
                            /* a stopped device reads FIFO_READ as all-ones: never write the ring out of bounds */
                            const bool ring_ok = pos2 <= 0x10000u - 12u;
                            if (ring_ok) {
                                memcpy(fifo + 0x1000 + pos2, nop2, sizeof(nop2));
                                wr(PVG_REG_FIFO_WRITE, pos2 + 12);
                            }
                            CHECK(ring_ok && wait_reg(PVG_REG_FIFO_READ, pos2 + 12, 5.0),
                                  "long-path no-export successor: the live Session consumes new work (FIFO_READ %u)",
                                  rd(PVG_REG_FIFO_READ));
                            free(lp);
                        }
                    }
                    wr(PVG_REG_FIFO_ENABLE, 0);
                }
                r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                free(inst);
            }
            /* 10e-m. D-MAPPER-RELOAD (apple-virgl analysis/20261123-FIX-CANDIDATE-D-MAPPER-RELOAD.md): a
             * transparent reload while the guest's IOSurface-mapper ring holds a live mapping (AppleGVA
             * video; live warm-hzmain main v40/v41: "QMU_SUSPEND phase=will_suspend refused: 2 live
             * iosfc_mapper mappings (D-MAPPER)" then "reload: guest GPU state lost").  Guest side as the
             * UniqVGPU kext programs it (reference IOSurfaceParavirtMapperDevice::start order: FEATURES,
             * RING_BASE, DESC_BASE, RING_WR=0, RING_RD=0, RING_SIZE) and a two-page first-form NV12
             * descriptor for id 1 (below 4 GiB: BAR0 takes 4-byte accesses, an 8-byte access is the low
             * dword then the high dword, and the mapper's 64-bit registers keep the low dword). */
            if (reload_mapper) {
                const bool want_handover = !strcmp(reload_mapper, "handover");
                const uint64_t mring = A_IOVA + 0x2000000, mtable = mring + 0x1000, mdpage = mring + 0x2000,
                               mroot = mring + 0x3000, msurf = mring + 0x10000;
                const uint64_t mdesc1 = mdpage + 0x200;           /* id 1: descriptor 1 of page 0 (first form) */
                const uint64_t fifo_gpa = B_IOVA + 0x100000, root_gpa = B_IOVA + 0x0f0000;
                uint8_t *fifo = guest + B_FILE_OFF + 0x100000;
                qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                     PROT_READ | PROT_WRITE };
#define MPTE(gpa) ((uint32_t)(((gpa) >> 12) << 2) | 1u)
#define MPUT32(gpa, v) do { uint32_t v_ = (v); memcpy(guest + (gpa), &v_, 4); } while (0)
#define MGET32(gpa) ({ uint32_t v_; memcpy(&v_, guest + (gpa), 4); v_; })
                memset(guest + mring, 0, 0x20000);
                MPUT32(mtable, MPTE(mdpage));
                MPUT32(mdesc1 + 0x00, MPTE(mroot));
                MPUT32(mdesc1 + 0x04, 0x34323076u);               /* '420v' */
                MPUT32(mdesc1 + 0x10, 2 * 4096);
                MPUT32(mdesc1 + 0x14, (64u << 8) | 4);
                MPUT32(mdesc1 + 0x18, (64u << 8) | 5);
                MPUT32(mdesc1 + 0x1c, 64);
                guest[mdesc1 + 0x24] = 2;
                MPUT32(mdesc1 + 0x40 + 0x10, 64 * 64);
                MPUT32(mdesc1 + 0x40 + 0x1c, 64);
                MPUT32(mdesc1 + 0x80 + 0x08, 64 * 64);
                MPUT32(mdesc1 + 0x80 + 0x10, 64 * 32);
                MPUT32(mdesc1 + 0x80 + 0x1c, 64);
                MPUT32(mroot + 0, MPTE(msurf));
                MPUT32(mroot + 4, MPTE(msurf + 0x1000));
#define MCMD(slot, cmd, id) do { uint32_t c_[4] = { (cmd), (id), 0x5555u, 0 }; \
                    memcpy(guest + mring + 16u * (slot), c_, 16); wr(0x1248, (slot) + 1u); } while (0)
#define MSTATUS(slot) MGET32(mring + 16u * (slot) + 8u)
                char marker[64];
                char *inst = mint_instance(reload_golden, sib, 95, root, marker, sizeof(marker));
                CHECK(inst != NULL, "mapper reload: mint instance (marker=%s)", inst ? marker : "FAILED");
                r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                if (inst) {
                    wr(PVG_REG_FIFO_ENABLE, 0);
                    memset(guest + B_FILE_OFF + 0x0f0000, 0, 0x1000);
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(root_gpa >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    for (uint32_t i = 0; i < 2; i++) {
                        uint32_t nop[3] = { ROOT_CMD_NOP, 12, 0x7000 + i };
                        memcpy(fifo + 0x1000 + 12 * i, nop, sizeof(nop));
                    }
                    wr(PVG_REG_FIFO_WRITE, 12);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, 12, 5.0), "mapper reload: root FIFO live (FIFO_READ %u)",
                          rd(PVG_REG_FIFO_READ));
                    (void)rd(0x1258);                                  /* FEATURES */
                    wr(0x1230, (uint32_t)mring);                       /* RING_BASE */
                    wr(0x1240, (uint32_t)mtable);                      /* DESC_BASE */
                    wr(0x1248, 0);                                     /* RING_WR */
                    wr(0x1250, 0);                                     /* RING_RD */
                    wr(0x1238, 256);                                   /* RING_SIZE */
                    MCMD(0, 1u, 1u);                                   /* MAP id 1 */
                    CHECK(MSTATUS(0) == 0 && (MGET32(mdesc1) & 2u) != 0,
                          "mapper reload: id 1 mapped before the reload (status 0x%x, word0 0x%x)",
                          MSTATUS(0), MGET32(mdesc1));
                    char before_path[512] = "";
                    ops->backend_report(priv, rep, sizeof(rep));
                    { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", before_path); }
                    int errs_before = get_int(&qmetal_errors);
                    r = ops->quiesce(priv);
                    int rr = ops->reload(priv, inst, 0);
                    ops->resume(priv);
                    usleep(50 * 1000);
                    char after_path[512] = "";
                    ops->backend_report(priv, rep, sizeof(rep));
                    { char *p = strstr(rep, " path="); if (p) sscanf(p + 1, "%511s", after_path); }
                    if (want_handover) {
                        char banner[256]; get_live_banner(banner, sizeof(banner));
                        CHECK(r == 0 && rr == 0, "mapper reload (handover): reload with a live mapping succeeds (rc=%d/%d)",
                              r, rr);
                        CHECK(strstr(banner, marker) != NULL, "mapper reload (handover): NEW banner live: %s", banner);
                        CHECK(get_int(&qmetal_errors) == errs_before, "mapper reload (handover): 0 new QMU [ERROR] lines (%d)",
                              get_int(&qmetal_errors) - errs_before);
                    } else {
                        CHECK(rr == -EBUSY, "mapper reload (refuse): the refused suspend refuses the reload with -EBUSY "
                              "(rc=%d)", rr);
                        CHECK(!strcmp(before_path, after_path), "mapper reload (refuse): the old Session stays loaded (%s)",
                              after_path);
                    }
                    CHECK(rd(PVG_REG_PROTOCOL_VERSION) == 6 && rd(PVG_REG_FIFO_READ) == 12,
                          "mapper reload: device state kept (protocol %u, FIFO_READ %u)",
                          rd(PVG_REG_PROTOCOL_VERSION), rd(PVG_REG_FIFO_READ));
                    wr(PVG_REG_FIFO_WRITE, 24);
                    CHECK(wait_reg(PVG_REG_FIFO_READ, 24, 5.0), "mapper reload: the root FIFO consumes new work "
                          "(FIFO_READ %u)", rd(PVG_REG_FIFO_READ));
                    MCMD(1, 2u, 1u);                                   /* UNMAP id 1 */
                    CHECK(MSTATUS(1) == 0 && (MGET32(mdesc1) & 2u) == 0,
                          "mapper reload: the Session after the reload still serves live id 1 (UNMAP status 0x%x, "
                          "word0 0x%x)", MSTATUS(1), MGET32(mdesc1));
                    MCMD(2, 1u, 1u);                                   /* MAP id 1 again */
                    CHECK(MSTATUS(2) == 0 && (MGET32(mdesc1) & 2u) != 0,
                          "mapper reload: the mapper ring keeps serving (MAP status 0x%x)", MSTATUS(2));
                    MCMD(3, 2u, 1u);                                   /* leave nothing mapped */
                    wr(PVG_REG_FIFO_ENABLE, 0);
                }
#undef MCMD
#undef MSTATUS
#undef MPTE
#undef MPUT32
#undef MGET32
                r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                free(inst);
            }
            /* 10f. D-RELOAD-MODELIST: a transparent reload of a display that a ui_info
             * resized posts NO display transaction at resume.  Reference: the display
             * client keeps its modeList and hands it to every Nub (-[_PGDisplay setNub:]
             * 7ffb1405b4ef -> -[_PGDisplayNub setModeList:] 7ffb1403d0af), including the
             * restoring attach of -[_PGDevice didResume] (7ffb1403bad8); finishRestore's
             * state-machine pass (7ffb14040035, 7ffb1403d2cb) posts a transaction only when
             * testUpdateSettings: (7ffb1403f3e4) or testUpdateModeList: (7ffb1403f011)
             * finds a field of that client differing from the page.  The guest side here
             * is this test: the root node's display word (+0x900, as SET_SHARED_STATE
             * leaves it), the page's enable mask, and each ACK's page effect (+0xfa9 = 0,
             * +0xfc0 = 2, as the ch5 ACK pass leaves an acknowledged online) with the
             * pending flags consumed.  Red without the plugin's re-install: B2 compares
             * its configured three-mode list and default settings -> txn + 1, 0x0C. */
            {
                const uint64_t fifo_gpa = B_IOVA + 0x100000, root_gpa = B_IOVA + 0x0f0000,
                               page_gpa = B_IOVA + 0x0e0000;
                uint8_t *rootp = guest + B_FILE_OFF + 0x0f0000, *page = guest + B_FILE_OFF + 0x0e0000;
                qdp_dma_region b = { B_IOVA, B_LEN, guest + B_FILE_OFF, memfd, B_FILE_OFF,
                                     PROT_READ | PROT_WRITE };
                char m1[64], m2[64];
                char *b1 = mint_instance(reload_golden, sib, 95, root, m1, sizeof(m1));
                char *b2 = mint_instance(reload_golden, sib, 94, root, m2, sizeof(m2));
                CHECK(b1 && b2, "ui_info hand-over: mint instances (markers %s, %s)", b1 ? m1 : "FAILED",
                      b2 ? m2 : "FAILED");
                r = ops->quiesce(priv); ops->dma_register(priv, &b); ops->resume(priv);
                if (b1 && b2) {
                    const uint32_t page_pfn = (uint32_t)(page_gpa >> 12), enable = 0x0c, two = 2, zero = 0;
                    qdp_ui_info ui = { .size = sizeof(ui), .width = 1280, .height = 800 };
                    uint32_t txn0 = 0, txn1 = 0, txn2 = 0, st = 0, flags = 0, m0, mm1;
                    int rr, errs_before;
#define PAGE_ACK() do { page[0xfa9] = 0; memcpy(page + 0xfc0, &two, 4); memcpy(page + 0x100, &zero, 4); \
                        (void)rd(PVG_REG_DISPLAY_IRQ); } while (0)

                    wr(PVG_REG_FIFO_ENABLE, 0);
                    memset(rootp, 0, 0x1000);
                    memset(page, 0, 0x1000);
                    memcpy(rootp + 0x900, &page_pfn, 4);
                    memcpy(page + 0x104, &enable, 4);
                    wr(PVG_REG_PROTOCOL_VERSION, 6);
                    wr(PVG_REG_SHARED_STATE_PFN, (uint32_t)(root_gpa >> 12));
                    wr(PVG_REG_FIFO_PFN, (uint32_t)(fifo_gpa >> 12));
                    wr(PVG_REG_FIFO_OFFSET, 0x1000);
                    wr(PVG_REG_FIFO_SIZE, 0x10000);
                    wr(PVG_REG_FIFO_ENABLE, 1);
                    /* hand-over 1: B1's restoring attach brings the page's display online */
                    r = ops->quiesce(priv);
                    rr = ops->reload(priv, b1, 0);
                    ops->resume(priv);
                    memcpy(&txn0, page + 0x200, 4);
                    memcpy(&st, page + 0xfc0, 4);
                    CHECK(r == 0 && rr == 0 && st == 1 && page[0xfa9] == 1 && txn0 != 0,
                          "ui_info hand-over: B1 resumes the display page and posts its online "
                          "(rc=%d/%d, state %u, ack %u, txn %u)", r, rr, st, page[0xfa9], txn0);
                    PAGE_ACK();
                    r = ops->ui_info(priv, &ui);
                    memcpy(&txn1, page + 0x200, 4);
                    memcpy(&st, page + 0xfc0, 4);
                    memcpy(&flags, page + 0x100, 4);
                    CHECK(r == 0 && txn1 == txn0 + 1 && st == 1 && page[0xfa9] == 1 && (flags & 0x0c) == 0x0c,
                          "ui_info 1280x800 on the online display: %d, one transaction (txn %u -> %u, "
                          "state %u, flags 0x%x)", r, txn0, txn1, st, flags);
                    PAGE_ACK();
                    errs_before = get_int(&qmetal_errors);
                    /* D-R7-PRESENT, host side: the scanout keeps the guest's last frame across
                     * a hand-over (the display client survives didResume; finishRestore
                     * re-presents the page's surface, 7ffb14040035).  This page never presented
                     * (+0xf98 = 0), so no present follows here: the front buffer, its geometry
                     * and the frame count must stay as they were (red: the reload published a
                     * black buffer at the configured mode).  The test writes a marker into the
                     * front buffer as the stand-in for that last frame. */
                    qdp_scanout so0, so1;
                    int fc0;
                    bool marker_ok = false;
                    uint8_t *fmap = MAP_FAILED;
                    size_t fmap_len = 0;
                    CHECK(ops->get_scanout(priv, &so0) && so0.enabled, "ui_info hand-over: scanout %ux%u offset %u "
                          "before the reload", so0.width, so0.height, so0.offset);
                    {
                        struct stat fst;
                        if (fstat(so0.fd, &fst) == 0) {
                            fmap_len = (size_t)fst.st_size;
                            fmap = mmap(NULL, fmap_len, PROT_READ | PROT_WRITE, MAP_SHARED, so0.fd, 0);
                        }
                        if (fmap != MAP_FAILED) {
                            for (size_t i = 0; i < (size_t)so0.stride * so0.height; i += 4096) {
                                fmap[so0.offset + i] = 0x5a;
                            }
                        }
                    }
                    fc0 = get_int(&frame_calls);
                    /* hand-over 2: the client's list is unchanged across the reload */
                    r = ops->quiesce(priv);
                    rr = ops->reload(priv, b2, 0);
                    ops->resume(priv);
                    usleep(50 * 1000);
                    CHECK(ops->get_scanout(priv, &so1) && so1.enabled && so1.width == so0.width &&
                          so1.height == so0.height && so1.offset == so0.offset && get_int(&frame_calls) == fc0,
                          "ui_info hand-over: the scanout keeps its front buffer (%ux%u offset %u -> %ux%u offset %u, "
                          "frame_ready %d -> %d)", so0.width, so0.height, so0.offset, so1.width, so1.height,
                          so1.offset, fc0, get_int(&frame_calls));
                    if (fmap != MAP_FAILED) {
                        marker_ok = true;
                        for (size_t i = 0; i < (size_t)so1.stride * so1.height; i += 4096) {
                            marker_ok = marker_ok && fmap[so1.offset + i] == 0x5a;
                        }
                        CHECK(marker_ok, "ui_info hand-over: the front buffer keeps the last frame (marker intact)");
                        munmap(fmap, fmap_len);
                    } else {
                        printf("INFO ui_info hand-over: scanout memfd not writable here, marker check skipped\n");
                    }
                    {
                        char banner[256];
                        get_live_banner(banner, sizeof(banner));
                        CHECK(r == 0 && rr == 0 && strstr(banner, m2) != NULL,
                              "ui_info hand-over: reload to B2 rc=%d/%d, NEW banner live: %s", r, rr, banner);
                    }
                    memcpy(&txn2, page + 0x200, 4);
                    memcpy(&st, page + 0xfc0, 4);
                    memcpy(&flags, page + 0x100, 4);
                    CHECK(txn2 == txn1 && st == 2 && page[0xfa9] == 0 && (flags & 0x0c) == 0 &&
                          rd(PVG_REG_DISPLAY_IRQ) == 0,
                          "ui_info hand-over: NO display transaction at resume (txn %u -> %u, state %u, "
                          "ack %u, flags 0x%x)", txn1, txn2, st, page[0xfa9], flags);
                    wr(PVG_REG_IOSFC_CMD, 0);
                    m0 = rd(PVG_REG_IOSFC_DATA);
                    wr(PVG_REG_IOSFC_CMD, 1);
                    mm1 = rd(PVG_REG_IOSFC_DATA);
                    CHECK(m0 == ((800u << 16) | 1280u) && mm1 == ((640u << 16) | 1024u),
                          "ui_info hand-over: B2 serves [1280x800, 1024x640] (X86-SCALED-MODES-01; IOSFC_DATA 0x%08x, "
                          "then 0x%08x)", m0, mm1);
                    CHECK(get_int(&qmetal_errors) == errs_before, "ui_info hand-over: 0 new QMU [ERROR] lines (%d)",
                          get_int(&qmetal_errors) - errs_before);
#undef PAGE_ACK
                    wr(PVG_REG_FIFO_ENABLE, 0);
                }
                r = ops->quiesce(priv); ops->dma_unregister(priv, &b); ops->resume(priv);
                free(b1);
                free(b2);
            }
        }
    }

    /* Warm-swap / renderer-reload non-regression: neither flow is a guest-visible device reset, so
     * neither may apply the PGDevice reset (audit: pvg_backend_reload/pvg_swap never enter
     * pvg_reset).  Counted from the real QMetal lifecycle line and the plugin's reset line. */
    if (reload_n > 0 && reload_golden) {
        int plugin_now;

        pthread_mutex_lock(&host_lock);
        plugin_now = plugin_reset_ok;
        pthread_mutex_unlock(&host_lock);
        CHECK(reset_done_count() == resets_before_reload && plugin_now == plugin_resets_before_reload,
              "%d reload cycles + rollback applied no PGDevice reset (QMetal lifecycle lines +%d)",
              reload_n, reset_done_count() - resets_before_reload);
    }
    if (ops->swap && access("plugins/uniq-vgpu/backing_A.so", R_OK) == 0) {
        int n_swap = reset_done_count();

        r = ops->quiesce(priv);
        int rs = ops->swap(priv, "plugins/uniq-vgpu/backing_A.so");
        ops->resume(priv);
        CHECK(r == 0 && rs == 0 && reset_done_count() == n_swap,
              "warm swap of the VARIABLE backing (rc=%d) applied no PGDevice reset", rs);
    }

    /* 11. quit stop phase */
    t0 = now_s();
    ops->teardown(priv);
    printf("INFO teardown (quit stop phase) %.2f s\n", now_s() - t0);
    CHECK(rd(PVG_REG_DISPLAY_PORT_COUNT) == 0xffffffff, "MMIO after the stop phase reads all-ones");
    printf("SUMMARY %d checks, %d failures\n", checks, failures);
    unlink(sock);
    return failures ? 1 : 0;
}
