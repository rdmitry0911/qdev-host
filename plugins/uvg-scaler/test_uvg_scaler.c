/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_uvg_scaler: the uvg-scaler plugin (the real .so, dlopen) on a real libvfio-user context, driven by an
 * in-process vfio-user client over the socket: config space, BAR0 register writes, DMA_MAP of a memfd guest RAM,
 * MSI-X / INTx eventfds, the split virtqueue in that RAM.
 *
 * The in-process host mirrors what qdev-host does around a v2 plugin (qdev-host.c setup_vfu / dma_register /
 * quiesce_cb / plugin_resume / vfu_io_cb): non-blocking attach, the DMA map forwarded to dma_register, quiesce
 * before every DMA_MAP / DMA_UNMAP / reset, resume after each vfu_run_ctx, the reset callback forwarded.
 *
 * Boundary double (explicit scope): the scaler EXECUTOR is a USC1 socket peer in a thread of this process with a
 * scripted answer (status, delay, close, silence).  It performs no transform and touches no GPU: nothing here is
 * GPU, pixel or E2E evidence.
 *
 * Contract rows (L156 catalog / design §6.1): T-SAFE (design §4.3), T-ID-1, T-VQ-1, T-VQ-2, T-VQ-3 / T-ERR-1
 * (SC-VIO-04/06, S5 FUN_1001c7998 / FUN_10025ae2c), T-WIRE-1..3, T-ERR-2 (S3 0xd060c), T-TX-1..3.
 *
 * Usage: test_uvg_scaler PLUGIN.so [SCRATCH_DIR]
 */
#define _GNU_SOURCE
#include "qdp.h"
#include "../uniq-vgpu/vfu_mini_client.h"
#include "usc_wire.h"
#include "usc_exec.h"

#include <dlfcn.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>

static int failures, checks;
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

static int finish(void)
{
    printf("test_uvg_scaler: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* ================================================================ the executor double (USC1 peer only) */
enum xmode { X_ANSWER, X_DELAY, X_CLOSE, X_SILENT };
typedef struct xdbl {
    char path[108];
    int lfd, up;
    pthread_t th;
    pthread_mutex_t m;
    enum xmode mode;
    int delay_ms;
    int32_t status;
    int nreq;
    usc_exec_req last;
    uint32_t hello_status;   /* its answer to a hello (0 READY; another status also closes the connection) */
    int nhello;
    int stop;
} xdbl;
static xdbl X;

static void *x_main(void *arg)
{
    xdbl *d = arg;
    while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd p = { d->lfd, POLLIN, 0 };
        if (poll(&p, 1, 50) <= 0) continue;
        int c = accept(d->lfd, NULL, NULL);
        if (c < 0) continue;
        while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
            usc_exec_req r;
            struct pollfd q = { c, POLLIN, 0 };
            if (poll(&q, 1, 50) <= 0) continue;
            ssize_t n = recv(c, &r, sizeof r, 0);
            if (n <= 0) break;
            if (n == (ssize_t)sizeof(usc_exec_hello)) {   /* the handshake (usc_exec.h) */
                pthread_mutex_lock(&d->m);
                d->nhello++;
                uint32_t hs = d->hello_status;
                pthread_mutex_unlock(&d->m);
                usc_exec_rsp a = { USC_EXEC_MAGIC, sizeof a, r.seq, (int32_t)hs };
                send(c, &a, sizeof a, MSG_NOSIGNAL);
                if (hs != USC_EXEC_READY) break;
                continue;
            }
            pthread_mutex_lock(&d->m);
            d->last = r;
            d->nreq++;
            enum xmode md = d->mode;
            int delay = d->delay_ms;
            int32_t st = d->status;
            pthread_mutex_unlock(&d->m);
            if (md == X_CLOSE) break;
            if (md == X_SILENT) continue;
            if (md == X_DELAY) usleep((useconds_t)delay * 1000);
            usc_exec_rsp a = { USC_EXEC_MAGIC, sizeof a, r.seq, st };
            send(c, &a, sizeof a, MSG_NOSIGNAL);
        }
        close(c);
    }
    return NULL;
}
static int x_start(const char *path)
{
    struct sockaddr_un sa = { .sun_family = AF_UNIX };
    snprintf(X.path, sizeof X.path, "%s", path);
    unlink(X.path);
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", X.path);
    X.stop = 0;
    X.lfd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (X.lfd < 0 || bind(X.lfd, (struct sockaddr *)&sa, sizeof sa) < 0 || listen(X.lfd, 4) < 0) return -1;
    X.up = 1;
    return pthread_create(&X.th, NULL, x_main, &X);
}
static void x_stop(void)
{
    if (!X.up) return;
    __atomic_store_n(&X.stop, 1, __ATOMIC_RELEASE);
    pthread_join(X.th, NULL);
    close(X.lfd);
    unlink(X.path);
    X.up = 0;
}
static void x_set(enum xmode m, int delay_ms, uint32_t status)
{
    pthread_mutex_lock(&X.m);
    X.mode = m; X.delay_ms = delay_ms; X.status = (int32_t)status;
    pthread_mutex_unlock(&X.m);
}
static int x_nreq(void) { pthread_mutex_lock(&X.m); int n = X.nreq; pthread_mutex_unlock(&X.m); return n; }

/* ================================================================ the in-process host (mirrors qdev-host) */
static vfu_ctx_t *g_ctx;
static const qdp_device_ops *g_ops;
static void *g_priv;
static int g_quiesced;
static char g_log[32768];
static size_t g_log_len;
static pthread_mutex_t g_log_m = PTHREAD_MUTEX_INITIALIZER;

static int host_trigger(void *host, uint32_t sub) { (void)host; return vfu_irq_trigger(g_ctx, sub) < 0 ? -EINVAL : 0; }
static void host_frame(void *host, const qdp_frame_info *f) { (void)host; (void)f; }
static void host_cursor(void *host) { (void)host; }
static void host_log(void *host, int level, const char *fmt, ...)
{
    va_list ap;
    (void)host; (void)level;
    pthread_mutex_lock(&g_log_m);
    va_start(ap, fmt);
    if (g_log_len < sizeof g_log - 2) {
        int n = vsnprintf(g_log + g_log_len, sizeof g_log - g_log_len - 1, fmt, ap);
        if (n > 0) g_log_len += (size_t)n < sizeof g_log - g_log_len - 1 ? (size_t)n : sizeof g_log - g_log_len - 2;
        g_log[g_log_len++] = '\n';
        g_log[g_log_len] = 0;
    }
    va_end(ap);
    pthread_mutex_unlock(&g_log_m);
    if (getenv("USC_TEST_LOG")) {
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
        va_end(ap);
    }
}
static void vfu_line(vfu_ctx_t *c, int level, const char *msg) { (void)c; host_log(NULL, level, "libvfio-user: %s", msg); }
static bool log_has(const char *s) { pthread_mutex_lock(&g_log_m); bool r = strstr(g_log, s) != NULL; pthread_mutex_unlock(&g_log_m); return r; }
static const qdp_host_ops host_ops = { .size = sizeof(qdp_host_ops), .host = NULL, .irq_trigger = host_trigger,
                                       .frame_ready = host_frame, .cursor_changed = host_cursor, .log = host_log };

static void dma_reg_cb(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    (void)c;
    if (!g_priv) return;
    qdp_dma_region r = { .iova = (uintptr_t)i->iova.iov_base, .len = i->iova.iov_len, .vaddr = i->vaddr, .fd = i->fd,
                         .fd_offset = i->fd_offset, .prot = i->prot };
    if (g_ops->dma_register) g_ops->dma_register(g_priv, &r);
}
static void dma_unreg_cb(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    (void)c;
    if (!g_priv) return;
    qdp_dma_region r = { .iova = (uintptr_t)i->iova.iov_base, .len = i->iova.iov_len, .vaddr = i->vaddr, .fd = i->fd,
                         .fd_offset = i->fd_offset, .prot = i->prot };
    if (g_ops->dma_unregister) g_ops->dma_unregister(g_priv, &r);
}
static int quiesce_cb(vfu_ctx_t *c)
{
    (void)c;
    if (g_quiesced || !g_priv) return 0;
    if (g_ops->quiesce && g_ops->quiesce(g_priv) < 0) { errno = EIO; return -1; }
    g_quiesced = 1;
    return 0;
}
static int reset_cb(vfu_ctx_t *c, vfu_reset_type_t t) { (void)c; return g_priv && g_ops->reset ? g_ops->reset(g_priv, t) : 0; }

typedef struct { const char *path; const char *args; int ready, rc; int64_t setup_ms; pthread_mutex_t m; pthread_cond_t c;
                 pthread_t thread; int64_t teardown_ms; } Srv;

static void *srv_main(void *arg)
{
    Srv *s = arg;
    qdp_host_env env = { .size = sizeof(env), .host_ops = &host_ops };
    int64_t t0 = now_ms();
    g_quiesced = 0;
    g_priv = NULL;
    g_ctx = vfu_create_ctx(VFU_TRANS_SOCK, s->path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (g_ctx) vfu_setup_log(g_ctx, vfu_line, LOG_ERR);
    s->rc = g_ctx ? g_ops->setup(g_ctx, s->args, &env, &g_priv) : -errno;
    s->setup_ms = now_ms() - t0;
    if (s->rc == 0) {
        if (vfu_setup_device_reset_cb(g_ctx, reset_cb) < 0 ||
            vfu_setup_device_dma(g_ctx, LIBVFIO_USER_MAX_DMA_REGIONS, dma_reg_cb, dma_unreg_cb) < 0)
            s->rc = -errno;
        else {
            vfu_setup_device_quiesce_cb(g_ctx, quiesce_cb);
            if (vfu_realize_ctx(g_ctx) < 0) s->rc = -errno;
        }
    }
    pthread_mutex_lock(&s->m);
    s->ready = 1;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
    if (s->rc < 0) {
        if (g_ctx) vfu_destroy_ctx(g_ctx);
        g_ctx = NULL;
        return NULL;
    }
    for (;;) {
        struct pollfd p = { vfu_get_poll_fd(g_ctx), POLLIN, 0 };
        poll(&p, 1, 1000);
        if (vfu_attach_ctx(g_ctx) == 0) break;
        if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) goto out;
    }
    for (;;) {
        struct pollfd p = { vfu_get_poll_fd(g_ctx), POLLIN, 0 };
        if (poll(&p, 1, 1000) <= 0) continue;
        int r = vfu_run_ctx(g_ctx), e = errno;
        if (g_quiesced) { g_quiesced = 0; if (g_ops->resume) g_ops->resume(g_priv); }
        if (r < 0 && e != EAGAIN && e != EWOULDBLOCK && e != EINTR && e != EBUSY) break;   /* ENOTCONN: client gone */
    }
out:
    {
        int64_t t1 = now_ms();
        if (g_ops->teardown) g_ops->teardown(g_priv);
        s->teardown_ms = now_ms() - t1;
    }
    /* teardown is the plugin's last call (qdp.h): vfu_destroy_ctx() below runs the reset / DMA callbacks again,
     * which must not reach the freed device (qdev-host _exit()s instead of destroying its context) */
    g_priv = NULL;
    vfu_destroy_ctx(g_ctx);
    g_ctx = NULL;
    return NULL;
}

static uint8_t cfg[256];
static int srv_start(Srv *s, const char *dir, const char *args)
{
    static int n;
    static char path[108];
    snprintf(path, sizeof path, "%s/usc-dev-%d-%d.sock", dir, (int)getpid(), n++);
    unlink(path);
    pthread_mutex_lock(&g_log_m); g_log_len = 0; g_log[0] = 0; pthread_mutex_unlock(&g_log_m);
    *s = (Srv){ .path = path, .args = args };
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    pthread_create(&s->thread, NULL, srv_main, s);
    pthread_mutex_lock(&s->m);
    while (!s->ready) pthread_cond_wait(&s->c, &s->m);
    pthread_mutex_unlock(&s->m);
    if (s->rc < 0) {
        pthread_join(s->thread, NULL);
        unlink(path);
        return s->rc;
    }
    vfu_mini_connect(path);
    rd_cfg(cfg);
    return 0;
}
static void srv_end(Srv *s)
{
    close(sock);
    sock = -1;
    pthread_join(s->thread, NULL);
    unlink(s->path);
}

/* ================================================================ client helpers beyond vfu_mini_client.h */
static int wr(int region, uint64_t off, uint32_t len, uint64_t val)
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 8], rep[sizeof(struct vfio_user_region_access) + 8];
    struct vfio_user_region_access *a = (void *)buf;
    a->offset = off;
    a->region = (uint32_t)region;
    a->count = len;
    memcpy(a->data, &val, len);
    return xfer(VFIO_USER_REGION_WRITE, buf, sizeof(*a) + len, NULL, 0, rep, sizeof rep);
}
static int dma_map(int fd, uint64_t iova, uint64_t size)
{
    struct vfio_user_dma_map m = { .argsz = sizeof m, .flags = VFIO_USER_F_DMA_REGION_READ | VFIO_USER_F_DMA_REGION_WRITE,
                                   .offset = 0, .addr = iova, .size = size };
    return xfer(VFIO_USER_DMA_MAP, &m, sizeof m, &fd, 1, NULL, 0);
}
static int dma_unmap(uint64_t iova, uint64_t size)
{
    struct vfio_user_dma_unmap u = { .argsz = sizeof u, .flags = 0, .addr = iova, .size = size };
    struct vfio_user_dma_unmap rep;
    return xfer(VFIO_USER_DMA_UNMAP, &u, sizeof u, NULL, 0, &rep, sizeof rep);
}
static int set_irqs_n(uint32_t index, uint32_t count, const int *fds)
{
    struct vfio_irq_set s = { .argsz = sizeof s, .flags = VFIO_IRQ_SET_ACTION_TRIGGER | VFIO_IRQ_SET_DATA_EVENTFD,
                              .index = index, .start = 0, .count = count };
    return xfer(VFIO_USER_DEVICE_SET_IRQS, &s, sizeof s, fds, (int)count, NULL, 0);
}
static uint64_t region_size(uint32_t index)
{
    struct vfio_region_info ri = { .argsz = sizeof ri, .index = index };
    struct vfio_region_info rep;
    memset(&rep, 0, sizeof rep);
    if (xfer(VFIO_USER_DEVICE_GET_REGION_INFO, &ri, sizeof ri, NULL, 0, &rep, sizeof rep) < 0) return 0;
    return rep.size;
}
static bool efd_wait(int efd, int ms)
{
    struct pollfd p = { efd, POLLIN, 0 };
    if (poll(&p, 1, ms) <= 0) return false;
    return take(efd) != 0;
}

#define BAR0 VFU_PCI_DEV_BAR0_REGION_IDX
#define R_STATUS 0x14

/* ================================================================ the guest side: RAM, ring, driver bring-up */
#define GBASE 0x40000000ull
#define GSIZE 0x200000ull
#define QSZ   256u
#define G_DESC  (GBASE + 0x0000)
#define G_AVAIL (GBASE + 0x1000)
#define G_USED  (GBASE + 0x2000)
#define G_ITAB  (GBASE + 0x3000)
#define G_REQ   (GBASE + 0x10000)
#define G_RSP   (GBASE + 0x20000)
#define G_CAPS  (GBASE + 0x30000)
static uint8_t *ram;
static uint16_t avail_idx, used_seen;
static uint8_t *G(uint64_t gpa) { return ram + (gpa - GBASE); }
static void desc_at(uint64_t table, unsigned i, uint64_t addr, uint32_t len, uint16_t flags, uint16_t next)
{
    uint8_t *d = G(table + 16ull * i);
    memcpy(d, &addr, 8); memcpy(d + 8, &len, 4); memcpy(d + 12, &flags, 2); memcpy(d + 14, &next, 2);
}
static void post(uint16_t head)
{
    memcpy(G(G_AVAIL + 4 + 2ull * (avail_idx % QSZ)), &head, 2);
    avail_idx++;
    __atomic_store_n((uint16_t *)(void *)G(G_AVAIL + 2), avail_idx, __ATOMIC_RELEASE);
    wr(BAR0, 0x4000, 2, 0);   /* notify queue 0 */
}
static uint16_t used_idx(void) { return __atomic_load_n((uint16_t *)(void *)G(G_USED + 2), __ATOMIC_ACQUIRE); }
static bool wait_used(uint16_t want, int ms)
{
    int64_t end = now_ms() + ms;
    while (now_ms() < end) { if (used_idx() == want) return true; usleep(1000); }
    return used_idx() == want;
}
static void used_elem(unsigned slot, uint32_t *id, uint32_t *len)
{
    memcpy(id, G(G_USED + 4 + 8ull * (slot % QSZ)), 4);
    memcpy(len, G(G_USED + 8 + 8ull * (slot % QSZ)), 4);
}
static uint8_t dev_status(void) { return (uint8_t)rd(BAR0, R_STATUS, 1); }

/* VIRTIO §3.1.1 driver initialization with the given features; returns the status read after FEATURES_OK */
static uint8_t negotiate_features(uint64_t feat)
{
    wr(BAR0, R_STATUS, 1, 0);
    wr(BAR0, R_STATUS, 1, 1);
    wr(BAR0, R_STATUS, 1, 3);
    wr(BAR0, 0x08, 4, 0); wr(BAR0, 0x0c, 4, (uint32_t)feat);
    wr(BAR0, 0x08, 4, 1); wr(BAR0, 0x0c, 4, (uint32_t)(feat >> 32));
    wr(BAR0, R_STATUS, 1, 0xb);
    return dev_status();
}
static bool bringup(void)
{
    memset(G(G_DESC), 0, 0x4000);
    avail_idx = used_seen = 0;
    if (!(negotiate_features((1ull << 32) | (1ull << 28)) & 8)) return false;
    wr(BAR0, 0x16, 2, 0);
    wr(BAR0, 0x20, 4, (uint32_t)G_DESC);  wr(BAR0, 0x24, 4, (uint32_t)(G_DESC >> 32));
    wr(BAR0, 0x28, 4, (uint32_t)G_AVAIL); wr(BAR0, 0x2c, 4, (uint32_t)(G_AVAIL >> 32));
    wr(BAR0, 0x30, 4, (uint32_t)G_USED);  wr(BAR0, 0x34, 4, (uint32_t)(G_USED >> 32));
    wr(BAR0, 0x1a, 2, 0);   /* queue 0 -> MSI-X vector 0 */
    wr(BAR0, 0x10, 2, 1);   /* config -> vector 1 */
    wr(BAR0, 0x1c, 2, 1);
    wr(BAR0, R_STATUS, 1, 0xf);
    return dev_status() == 0xf;
}

/* a [readable L][writable W] chain at descriptors 0/1; request at G_REQ, response at G_RSP */
static void post_simple(uint32_t L, uint32_t W)
{
    unsigned i = 0;
    if (L) { desc_at(G_DESC, i, G_REQ, L, 1 /* NEXT */, (uint16_t)(i + 1)); i++; }
    desc_at(G_DESC, i, G_RSP, W, 2 /* WRITE */, 0);
    post(0);
}

static void t1_at(uint64_t gpa, uint64_t caps_gpa, uint64_t size)
{
    uint8_t *r = G(gpa);
    memset(r, 0, USC_T1_LEN);
    usc_st32(r, 1);
    usc_st64(r + 8, caps_gpa);
    usc_st64(r + 0x10, 0x5555aaaa5555aaaaull);
    usc_st64(r + 0x18, size);
}
static void t2_at(uint64_t gpa, uint64_t src, uint64_t dst, uint8_t has_comm, uint64_t flags, bool async)
{
    uint8_t *r = G(gpa);
    for (unsigned i = 0; i < USC_T2_LEN; i++) r[i] = (uint8_t)(0x41 + i % 0x3d);
    usc_st32(r, 2);
    usc_st32(r + 4, 0);
    usc_st64(r + 8 + 0x20, flags);
    if (!async) memset(r + 8 + 8, 0, 8);
    usc_st64(r + 0x1b8, src);
    usc_st64(r + 0x1c0, dst);
    r[0x608] = has_comm;
}
static bool tsd_zeroed(unsigned off, bool async)   /* S4 0x1a08bce80 + DV-SC-2 (test_usc_wire's map) */
{
    if (off < 8) return true;
    if (off < 0x20) return async;
    return (off >= 0x78 && off < 0x7c) || (off >= 0x80 && off < 0x94) || (off >= 0x98 && off < 0xa8);
}

static int efd_q = -1, efd_c = -1;

/* one element answered: returns the response status at G_RSP+4; *used_len and *ms optional */
static bool one_answer(uint32_t L, uint32_t W, uint32_t *used_len, int64_t *ms, int timeout_ms)
{
    int64_t t0 = now_ms();
    uint16_t want = (uint16_t)(used_seen + 1);
    memset(G(G_RSP), 0xee, 0x1000);
    take(efd_q); take(efd_c);
    post_simple(L, W);
    bool ok = wait_used(want, timeout_ms);
    if (ms) *ms = now_ms() - t0;
    if (ok) {
        uint32_t id, len;
        used_elem(used_seen, &id, &len);
        if (used_len) *used_len = len;
        used_seen = want;
    }
    return ok;
}

/* a malformed element: needs-reset, config interrupt, no used entry */
static void expect_reset(const char *what, void (*arm)(void))
{
    uint16_t before;
    if (!bringup()) { check(false, "%s: bring-up", what); return; }
    before = used_idx();
    take(efd_q); take(efd_c);
    arm();
    bool cfg_irq = efd_wait(efd_c, 1000);
    usleep(20000);
    check(cfg_irq && (dev_status() & 0x40) && used_idx() == before && !take(efd_q),
          "T-ERR-1 %s: device_status 0x40, MSI-X config vector, no used entry, no queue interrupt", what);
}
static void arm_r0(void)    { desc_at(G_DESC, 0, G_RSP, 0x20, 2, 0); post(0); }
static void arm_r7(void)    { t1_at(G_REQ, G_CAPS, 0x288); post_simple(7, 7); }
static void arm_w1f(void)   { t1_at(G_REQ, G_CAPS, 0x288); post_simple(0x20, 0x1f); }
static void arm_t1_21(void) { t1_at(G_REQ, G_CAPS, 0x288); post_simple(0x21, 0x21); }
static void arm_t2_60f(void){ t2_at(G_REQ, 1, 2, 0, 0, true); post_simple(0x60f, 0x610); }
static void arm_t1_gpa(void){ t1_at(G_REQ, GBASE + GSIZE - 0x100, 0x288); post_simple(0x20, 0x20); }
static void arm_badnext(void){ desc_at(G_DESC, 0, G_REQ, 0x20, 1, 300); post(0); }

int main(int argc, char **argv)
{
    const char *so = argc > 1 ? argv[1] : "build/uvg-scaler.so";
    const char *dir = argc > 2 ? argv[2] : "/tmp";
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    qdp_plugin_v1_fn entry;
    char xpath[108], args[512];
    Srv s;

    if (!h || !(entry = (qdp_plugin_v1_fn)dlsym(h, "qdp_plugin_v1")) || !(g_ops = entry())) {
        fprintf(stderr, "dlopen %s: %s\n", so, dlerror());
        return 2;
    }
    check(g_ops->abi_version == QDP_ABI_VERSION && !strcmp(g_ops->name, "uvg-scaler") && g_ops->setup &&
          g_ops->teardown && g_ops->reset && g_ops->quiesce && g_ops->resume && g_ops->dma_register &&
          g_ops->dma_unregister && g_ops->backend_report,
          "plugin ABI %u (host %u), name uvg-scaler, v2 quiesce/DMA ops and v4 backend_report", g_ops->abi_version, QDP_ABI_VERSION);
    pthread_mutex_init(&X.m, NULL);
    snprintf(xpath, sizeof xpath, "%s/usc-x-%d.sock", dir, (int)getpid());

    /* ---------------- T-SAFE: the device is never offered without a reachable executor (design §4.3 (a)) */
    {
        const char *bad[] = { NULL, "", "irq=msix", "executor-sock=", "executor-sock=,irq=msix" };
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            int rc = srv_start(&s, dir, bad[i]);
            check(rc < 0 && log_has("refusing to offer the device"), "T-SAFE-1 no executor configured (args \"%s\"): setup refused (%d)",
                  bad[i] ? bad[i] : "(null)", rc);
            if (rc == 0) srv_end(&s);
        }
        snprintf(args, sizeof args, "executor-sock=%s/usc-none-%d.sock,connect-ms=200", dir, (int)getpid());
        int rc = srv_start(&s, dir, args);
        check(rc < 0 && s.setup_ms >= 190 && s.setup_ms < 1000 && log_has("not reachable within 200 ms"),
              "T-SAFE-2 executor configured but not listening: setup refused after the bounded wait (%lld ms, rc %d)",
              (long long)s.setup_ms, rc);
        if (rc == 0) srv_end(&s);
        if (x_start(xpath) != 0) { check(false, "executor double start"); return finish(); }
        /* T-SAFE-4: reachable, but the executor is not READY (the Session retired, the transform entry missing) */
        pthread_mutex_lock(&X.m);
        X.hello_status = USC_IORET_NOT_READY;
        X.nhello = 0;
        pthread_mutex_unlock(&X.m);
        snprintf(args, sizeof args, "executor-sock=%s,connect-ms=300", xpath);
        rc = srv_start(&s, dir, args);
        pthread_mutex_lock(&X.m);
        int nh = X.nhello;
        X.hello_status = USC_EXEC_READY;
        pthread_mutex_unlock(&X.m);
        check(rc < 0 && s.setup_ms >= 280 && s.setup_ms < 1000 && nh >= 2 &&
              log_has("refusing to offer the device: executor") && log_has("not ready within 300 ms"),
              "T-SAFE-4 executor reachable but NOT_READY: setup refused after the bounded wait (%lld ms, rc %d, %d hellos)",
              (long long)s.setup_ms, rc, nh);
        if (rc == 0) srv_end(&s);
        const char *badv[] = { "connect-ms=abc", "connect-ms=60001", "connect-ms=", "irq=foo" };
        for (size_t i = 0; i < sizeof badv / sizeof badv[0]; i++) {
            snprintf(args, sizeof args, "executor-sock=%s,%s", xpath, badv[i]);
            rc = srv_start(&s, dir, args);
            check(rc < 0 && log_has("refusing to offer the device: bad or missing plugin args"),
                  "T-SAFE-1 executor reachable but %s: setup refused with the args refusal (%d)", badv[i], rc);
            if (rc == 0) srv_end(&s);
        }
    }

    /* ---------------- the device with a reachable executor, MSI-X */
    snprintf(args, sizeof args, "executor-sock=%s,connect-ms=1000", xpath);
    if (srv_start(&s, dir, args) != 0) { check(false, "setup with a reachable executor (rc %d)", s.rc); return finish(); }
    check(log_has("1a0b up"), "T-SAFE-3 executor reachable: the device is set up (log: %s)", "106b:1a0b up");

    /* T-ID-1 */
    {
        bool vcap_common = false, vcap_isr = false, vcap_notify = false, vcap_dev = false, vcap_pci = false;
        unsigned msix_ts = 0;
        for (int p = (cfg[6] & 0x10) ? cfg[0x34] : 0, n = 0; p && n < 48; p = cfg[p + 1], n++) {
            if (cfg[p] == 0x11) msix_ts = ((unsigned)cfg[p + 2] | (unsigned)cfg[p + 3] << 8) & 0x7ffu;
            if (cfg[p] != 0x09) continue;
            uint32_t o, l, mult = 0;
            memcpy(&o, cfg + p + 8, 4); memcpy(&l, cfg + p + 12, 4);
            switch (cfg[p + 3]) {
            case 1: vcap_common = cfg[p + 4] == 0 && o == 0 && l >= 0x38; break;
            case 3: vcap_isr = cfg[p + 4] == 0 && o == 0x1000; break;
            case 2: memcpy(&mult, cfg + p + 16, 4); vcap_notify = cfg[p + 4] == 0 && o == 0x4000 && mult == 4; break;
            case 4: vcap_dev = cfg[p + 4] == 0 && o == 0x8000; break;
            case 5: vcap_pci = true; break;
            }
        }
        check((cfg[0] | cfg[1] << 8) == 0x106b && (cfg[2] | cfg[3] << 8) == 0x1a0b &&
              (cfg[0x2c] | cfg[0x2d] << 8) == 0x106b && (cfg[0x2e] | cfg[0x2f] << 8) == 0x1a0b,
              "T-ID-1 config 106b:1a0b, subsystem 106b:1a0b (S1 IOPCIPrimaryMatch 0x1a0b106b, probe 0x6da8)");
        check(cfg[0x0b] == 0x04 && cfg[0x0a] == 0x80 && cfg[0x3d] == 1, "T-ID-1 class 04/80 (the VT plugin's constants), INTA#");
        check(region_size(VFU_PCI_DEV_BAR0_REGION_IDX) == 0x10000 && region_size(VFU_PCI_DEV_BAR2_REGION_IDX) == 0x1000,
              "T-ID-1 BAR0 0x10000, BAR2 0x1000");
        check(msix_ts == 1, "T-ID-1 MSI-X with 2 vectors (table size field %u)", msix_ts);
        check(vcap_common && vcap_isr && vcap_notify && vcap_dev && vcap_pci,
              "T-ID-1 virtio caps: common@BAR0+0, ISR@0x1000, notify@0x4000 x4, device@0x8000, PCI cfg");
    }
    /* T-VQ-1 */
    {
        wr(BAR0, 0x00, 4, 0);
        uint32_t f0 = rd(BAR0, 0x04, 4);
        wr(BAR0, 0x00, 4, 1);
        uint32_t f1 = rd(BAR0, 0x04, 4);
        wr(BAR0, 0x00, 4, 2);
        uint32_t f2 = rd(BAR0, 0x04, 4);
        check(f0 == (1u << 28) && f1 == 1u && f2 == 0, "T-VQ-1 features offered: exactly VERSION_1 | INDIRECT_DESC (%#x %#x %#x)", f0, f1, f2);
        check(rd(BAR0, 0x12, 2) == 1, "T-VQ-1 num_queues 1 (SC-VIO-02)");
        wr(BAR0, 0x16, 2, 1);
        check(rd(BAR0, 0x18, 2) == 0 && rd(BAR0, 0x1c, 2) == 0, "T-VQ-1 queue_select 1: queue_size 0, not enabled");
        wr(BAR0, 0x16, 2, 0);
        check(rd(BAR0, 0x18, 2) == 256 && rd(BAR0, 0x1e, 2) == 0, "T-VQ-1 queue 0: queue_size 256, notify_off 0");
        check(!(negotiate_features((1ull << 32) | (1ull << 28) | (1ull << 29)) & 8), "T-VQ-1 FEATURES_OK refused with EVENT_IDX acked");
        check(!(negotiate_features(1ull << 28) & 8), "T-VQ-1 FEATURES_OK refused without VERSION_1");
        check(negotiate_features(1ull << 32) & 8, "T-VQ-1 FEATURES_OK with VERSION_1 alone (a subset)");
        check(negotiate_features((1ull << 32) | (1ull << 28)) & 8, "T-VQ-1 FEATURES_OK with VERSION_1 | INDIRECT_DESC");
        wr(BAR0, R_STATUS, 1, 0);
        check(dev_status() == 0, "T-VQ-1 status 0 resets the device");
    }

    /* interrupts and guest RAM */
    int mfd = memfd_create("usc-guest-ram", MFD_CLOEXEC);
    if (mfd < 0 || ftruncate(mfd, (off_t)GSIZE) < 0 ||
        (ram = mmap(NULL, GSIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0)) == MAP_FAILED) {
        check(false, "guest RAM memfd");
        return finish();
    }
    efd_q = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    efd_c = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    {
        int fds[2] = { efd_q, efd_c };
        check(set_irqs_n(VFIO_PCI_MSIX_IRQ_INDEX, 2, fds) == 0, "MSI-X eventfds for vectors 0 (queue) and 1 (config)");
    }
    check(dma_map(mfd, GBASE, GSIZE) == 0, "DMA_MAP of 2 MiB guest RAM (memfd) at %#llx", (unsigned long long)GBASE);
    check(bringup(), "VIRTIO bring-up 1 -> 3 -> 0xb -> 0xf, queue 0 enabled");

    /* T-WIRE-1: type 1 */
    {
        uint8_t blob[USC_CAPS_LEN];
        uint32_t ul = 0;
        usc_caps_encode(blob);
        memset(G(G_CAPS - 0x100), 0xcc, USC_CAPS_LEN + 0x200);
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        bool ok = one_answer(0x20, 0x20, &ul, NULL, 2000);
        check(ok && ul == 0x20, "T-WIRE-1 type 1 [R 0x20][W 0x20]: answered, used.len 0x20");
        check(ok && usc_ld32(G(G_RSP)) == 1 && usc_ld32(G(G_RSP) + 4) == 0 && usc_ld64(G(G_RSP) + 8) == G_CAPS &&
              usc_ld64(G(G_RSP) + 0x10) == 0 && usc_ld64(G(G_RSP) + 0x18) == USC_CAPS_LEN && G(G_RSP)[0x20] == 0xee,
              "T-WIRE-1 response = the request echoed, status 0 at +4, +0x10 written 0 (DV-SC-1), nothing past 0x20");
        bool around = true;
        for (int i = 0; i < 0x100; i++) around &= G(G_CAPS - 0x100)[i] == 0xcc && G(G_CAPS + USC_CAPS_LEN)[i] == 0xcc;
        check(ok && !memcmp(G(G_CAPS), blob, USC_CAPS_LEN) && around, "T-WIRE-1 exactly the 0x288 caps blob at the GPA, nothing outside");
        check(efd_wait(efd_q, 200) && !take(efd_c) && !(dev_status() & 0x40), "T-WIRE-1 queue interrupt (vector 0), no config interrupt, no reset");
    }
    /* T-VQ-2: split readable + split writable, and an indirect table */
    {
        uint32_t ul = 0;
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        uint16_t want = (uint16_t)(used_seen + 1);
        memset(G(G_RSP), 0xee, 0x100);
        desc_at(G_DESC, 0, G_REQ, 0x10, 1, 1);
        desc_at(G_DESC, 1, G_REQ + 0x10, 0x10, 1, 2);
        desc_at(G_DESC, 2, G_RSP, 0x08, 3, 3);
        desc_at(G_DESC, 3, G_RSP + 0x80, 0x40, 2, 0);
        post(0);
        bool ok = wait_used(want, 2000);
        uint32_t id = 99;
        if (ok) { used_elem(used_seen, &id, &ul); used_seen = want; }
        check(ok && id == 0 && ul == 0x20 && usc_ld32(G(G_RSP)) == 1 && usc_ld32(G(G_RSP) + 4) == 0 &&
              usc_ld64(G(G_RSP + 0x80)) == G_CAPS && G(G_RSP + 0x80)[0x10] == 0x88 && G(G_RSP + 0x80)[0x11] == 0x02,
              "T-VQ-2 split chain [R 0x10][R 0x10][W 0x8][W 0x40]: answered, used.len 0x20, the echo split 8 + 0x18");
        want = (uint16_t)(used_seen + 1);
        memset(G(G_RSP), 0xee, 0x100);
        desc_at(G_ITAB, 0, G_REQ, 0x20, 1, 1);
        desc_at(G_ITAB, 1, G_RSP, 0x20, 2, 0);
        desc_at(G_DESC, 5, G_ITAB, 32, 4, 0);
        post(5);
        ok = wait_used(want, 2000);
        if (ok) { used_elem(used_seen, &id, &ul); used_seen = want; }
        check(ok && id == 5 && ul == 0x20 && usc_ld32(G(G_RSP) + 4) == 0, "T-VQ-2 indirect table at head 5: answered, used {5, 0x20}");
    }
    /* T-WIRE-3: unknown type echoed */
    {
        uint32_t ul = 0;
        for (int i = 0; i < 0x40; i++) G(G_REQ)[i] = (uint8_t)(i * 5 + 1);
        usc_st32(G(G_REQ), 7);
        bool ok = one_answer(0x40, 0x40, &ul, NULL, 2000);
        check(ok && ul == 0x40 && !memcmp(G(G_RSP), G(G_REQ), 0x40) && !(dev_status() & 0x40) &&
              log_has("Invalid payload type: 7"),
              "T-WIRE-3 type 7 (L 0x40): echoed unchanged, used.len 0x40, logged \"Invalid payload type: 7\", no reset");
    }
    /* T-ERR-2: type 1 with size != 0x288 (S3 user_get_capabilities -> 0xe00002c2, echoed) */
    {
        uint32_t ul = 0;
        memset(G(G_CAPS), 0xcc, 0x400);
        t1_at(G_REQ, G_CAPS, 0x287);
        bool ok = one_answer(0x20, 0x20, &ul, NULL, 2000);
        bool untouched = true;
        for (int i = 0; i < 0x400; i++) untouched &= G(G_CAPS)[i] == 0xcc;
        check(ok && ul == 0x20 && usc_ld32(G(G_RSP) + 4) == USC_IORET_BAD_ARGUMENT && untouched && !(dev_status() & 0x40),
              "T-ERR-2 type 1 size 0x287: status 0xe00002c2 (S3 0xd060c), nothing written, no reset (corrects design T-ERR-2)");
    }
    /* T-TX-1: type 2 through the executor */
    {
        uint32_t ul = 0;
        int n0 = x_nreq();
        x_set(X_ANSWER, 0, 0);
        t2_at(G_REQ, 3, 4, 0, (1ull << 7) | (1ull << 12), true);
        static uint8_t req0[USC_T2_LEN];
        memcpy(req0, G(G_REQ), USC_T2_LEN);
        bool ok = one_answer(0x610, 0x610, &ul, NULL, 2000);
        pthread_mutex_lock(&X.m);
        usc_exec_req last = X.last;
        pthread_mutex_unlock(&X.m);
        bool tsd_ok = true, echo_ok = true;
        for (unsigned i = 0; i < USC_TSD_LEN; i++) {
            uint8_t want = tsd_zeroed(i, true) ? 0 : req0[8 + i];
            if (last.tsd[i] != want) { tsd_ok = false; printf("  tsd[0x%x] = %#x want %#x\n", i, last.tsd[i], want); }
        }
        for (unsigned i = 0; i < USC_T2_LEN; i++) {
            uint8_t want = (i >= 8 && i < 8 + USC_TSD_LEN && tsd_zeroed(i - 8, true)) ? 0 : (i >= 4 && i < 8) ? 0 : req0[i];
            if (G(G_RSP)[i] != want) { echo_ok = false; printf("  rsp[0x%x] = %#x want %#x\n", i, G(G_RSP)[i], want); break; }
        }
        check(ok && ul == 0x610 && usc_ld32(G(G_RSP) + 4) == 0, "T-TX-1 type 2 [R 0x610][W 0x610]: executor status 0 -> +4 = 0, used.len 0x610");
        check(x_nreq() == n0 + 1 && last.magic == USC_EXEC_MAGIC && last.len == 0x1c8 && last.src_id == 3 && last.dst_id == 4,
              "T-TX-1 one USC1 request: ids 3/4 from +0x1b8/+0x1c0");
        check(tsd_ok, "T-TX-1 the executor's TSD has the guest-local fields zeroed (S4 0x1a08bce80 map + DV-SC-2)");
        check(echo_ok, "T-TX-1 the response is the processed request (VZ echoes its processed buffer)");
        x_set(X_ANSWER, 0, 0xe00002c2u);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        ok = one_answer(0x610, 0x610, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0xe00002c2u, "T-TX-1 an executor status (0xe00002c2) reaches +4 unchanged");
        x_set(X_ANSWER, 0, 0xe00002cau);   /* QMetal L158 r2: submitted, then failed (kIOReturnIOError) */
        t2_at(G_REQ, 3, 4, 0, 0, false);
        ok = one_answer(0x610, 0x610, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0xe00002cau && !(dev_status() & 0x40),
              "T-TX-1 the executor's 0xe00002ca (submitted, then failed) reaches +4 unchanged, no reset");
        n0 = x_nreq();
        t2_at(G_REQ, 3, 4, 1, 0, false);
        ok = one_answer(0x610, 0x610, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == USC_IORET_UNSUPPORTED && x_nreq() == n0,
              "T-WIRE-2 hasCommParams 1: 0xe00002c7, the executor not asked");
        t2_at(G_REQ, 0, 4, 0, 0, false);
        ok = one_answer(0x610, 0x610, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == USC_IORET_BAD_ARGUMENT && x_nreq() == n0,
              "T-WIRE-2 mapping ID 0: 0xe00002c2 [H-VZ-NIL], the executor not asked");
    }
    /* T-TX-2: the answer bound */
    {
        uint32_t ul = 0;
        int64_t ms = 0;
        x_set(X_DELAY, 400, 0);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        bool ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == USC_IORET_TIMEOUT && ms >= USC_EXEC_ANSWER_MS - 10 && ms < USC_EXEC_ANSWER_MS + 150,
              "T-TX-2 a 400 ms executor: 0xe00002d6 after %lld ms (T_ans %d), element answered", (long long)ms, USC_EXEC_ANSWER_MS);
        x_set(X_ANSWER, 0, 0);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0 && !(dev_status() & 0x40),
              "T-TX-2 the next transform drains the late answer and is served (status 0, %lld ms), no reset", (long long)ms);
    }
    /* T-TX-3: executor loss */
    {
        uint32_t ul = 0;
        int64_t ms = 0;
        x_set(X_CLOSE, 0, 0);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        bool ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == USC_IORET_NOT_READY && ms < USC_EXEC_ANSWER_MS && !(dev_status() & 0x40),
              "T-TX-3 the executor closes: 0xe00002d8 (%lld ms), no device reset", (long long)ms);
        x_set(X_ANSWER, 0, 0);
        ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0, "T-TX-3 the next transform reconnects and is served");
        x_stop();
        ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == USC_IORET_NOT_READY && !(dev_status() & 0x40),
              "T-TX-3 the executor gone: 0xe00002d8, no reset");
        uint8_t blob[USC_CAPS_LEN];
        usc_caps_encode(blob);
        memset(G(G_CAPS), 0, USC_CAPS_LEN);
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        ok = one_answer(0x20, 0x20, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0 && !memcmp(G(G_CAPS), blob, USC_CAPS_LEN),
              "T-TX-3 type 1 while the executor is gone: answered, status 0, the same caps (SC-START-03, design §4.3 (2))");
        if (x_start(xpath) != 0) check(false, "executor double restart");
        x_set(X_ANSWER, 0, 0);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        ok = one_answer(0x610, 0x610, &ul, &ms, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0, "T-TX-3 the executor back: the next transform reconnects and is served");
    }
    /* backend report */
    {
        char rep[4096];
        const char *r = g_ops->backend_report(g_priv, rep, sizeof rep);
        check(r && strstr(r, "uvg-scaler=") && strstr(r, "executor=connected") && strstr(r, "exec_timeouts=1") &&
              strstr(r, "flagbit7=1") && strstr(r, "flagbit12=1") && strstr(r, "intx_"),
              "backend report: executor state, counters, per-flag-bit counts (H-QC-OPTS), intx tokens");
        if (r && getenv("USC_TEST_LOG")) fprintf(stderr, "%s\n", r);
    }
    /* T-VQ-3 / T-ERR-1 */
    expect_reset("readable 0", arm_r0);
    {
        /* needs-reset is sticky and idempotent: the queue stays stopped, no second config interrupt */
        uint16_t before = used_idx();
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        post_simple(0x20, 0x20);
        usleep(100000);
        check(used_idx() == before && !take(efd_c) && !take(efd_q) && (dev_status() & 0x40),
              "T-ERR-1 after needs-reset: a valid element is not served, no second config interrupt (S5 FUN_10025ae2c: once)");
        wr(BAR0, R_STATUS, 1, 0);
        check(dev_status() == 0, "T-ERR-1 status 0 clears needs-reset");
    }
    expect_reset("readable 7 (< header)", arm_r7);
    expect_reset("type 1, writable 0x1f < readable 0x20", arm_w1f);
    expect_reset("type 1, readable 0x21", arm_t1_21);
    expect_reset("type 2, readable 0x60f", arm_t2_60f);
    expect_reset("type 1, caps GPA crossing the end of guest RAM", arm_t1_gpa);
    expect_reset("descriptor next index 300 >= queue size [ours]", arm_badnext);
    {
        uint32_t ul = 0;
        check(log_has("needs reset for reason: Invalid buffer size") && log_has("needs reset for reason: Invalid header") &&
              log_has("needs reset for reason: Write buffer too small") && log_has("needs reset for reason: Invalid capabilities request") &&
              log_has("needs reset for reason: Invalid transform request") && log_has("Invalid capabilities address"),
              "T-ERR-1 the S5 reason strings are logged");
        bool ok = bringup();
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        ok = ok && one_answer(0x20, 0x20, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0, "after reset and bring-up: type 1 served again");
    }
    /* T-IRQ-1: QEMU's reset switches MSI-X off before it sends DEVICE_RESET; a transform that ends in between raises nothing,
     * and that is no error (D-PVG-MSI-DISABLED-RAISE) */
    {
        int fds[2] = { efd_q, efd_c };
        uint16_t want = (uint16_t)(used_seen + 1);
        uint32_t ul = 0;
        x_set(X_DELAY, 150, 0);
        t2_at(G_REQ, 3, 4, 0, 0, false);
        take(efd_q); take(efd_c);
        post_simple(0x610, 0x610);
        usleep(30000);
        bool ok = TRIGGER(VFIO_PCI_MSIX_IRQ_INDEX, -1) == 0 && used_idx() == used_seen;
        check(ok, "T-IRQ-1 MSI-X switched off while a transform runs");
        ok = wait_used(want, 2000);
        usleep(50000);             /* the raise follows the used index */
        check(ok && !take(efd_q) && !log_has("no fd for interrupt"), "T-IRQ-1 the transform ends: no interrupt, no error line");
        check(xfer(VFIO_USER_DEVICE_RESET, NULL, 0, NULL, 0, NULL, 0) == 0 &&
              log_has("device reset: 1 interrupt not raised, the client had switched them off"), "T-IRQ-1 the reset says so");
        x_set(X_ANSWER, 0, 0);
        ok = set_irqs_n(VFIO_PCI_MSIX_IRQ_INDEX, 2, fds) == 0 && bringup();
        t2_at(G_REQ, 3, 4, 0, 0, false);
        ok = ok && one_answer(0x610, 0x610, &ul, NULL, 2000);
        check(ok && efd_wait(efd_q, 500), "T-IRQ-1 the next driver has its interrupts again");
    }
    /* the client's device reset, and a DMA unmap/remap (quiesce path) */
    {
        uint32_t ul = 0;
        check(xfer(VFIO_USER_DEVICE_RESET, NULL, 0, NULL, 0, NULL, 0) == 0 && dev_status() == 0, "VFIO_USER_DEVICE_RESET: status 0");
        check(dma_unmap(GBASE, GSIZE) == 0 && dma_map(mfd, GBASE, GSIZE) == 0, "DMA_UNMAP + DMA_MAP (quiesced, resumed)");
        bool ok = bringup();
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        ok = ok && one_answer(0x20, 0x20, &ul, NULL, 2000);
        check(ok && usc_ld32(G(G_RSP) + 4) == 0, "after the client's reset and the re-map: type 1 served");
        /* guest RAM gone: a ring outside every region is a malformed element, never a crash */
        check(dma_unmap(GBASE, GSIZE) == 0, "DMA_UNMAP of all guest RAM");
        wr(BAR0, 0x4000, 2, 0);
        usleep(50000);
        check(efd_wait(efd_c, 500) && (dev_status() & 0x40), "a kick with the rings unmapped: needs-reset, config interrupt [ours]");
        check(dma_map(mfd, GBASE, GSIZE) == 0, "DMA_MAP again");
    }
    /* teardown with a transform in flight returns within the answer bound */
    {
        x_set(X_SILENT, 0, 0);
        bool ok = bringup();
        t2_at(G_REQ, 3, 4, 0, 0, false);
        post_simple(0x610, 0x610);
        usleep(50000);
        srv_end(&s);
        check(ok && s.teardown_ms < USC_EXEC_ANSWER_MS + 150,
              "teardown with an executor call in flight: %lld ms (the worker's call ends within T_ans)", (long long)s.teardown_ms);
    }

    /* ---------------- INTx */
    snprintf(args, sizeof args, "executor-sock=%s,irq=intx", xpath);
    x_set(X_ANSWER, 0, 0);
    if (srv_start(&s, dir, args) != 0) { check(false, "irq=intx setup (rc %d)", s.rc); return finish(); }
    {
        int efd_i = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
        uint32_t ul = 0;
        check(!vfu_mini_has_cap(cfg, 0x11) && vfu_mini_has_cap(cfg, 0x09) && cfg[0x3d] == 1, "irq=intx: no MSI-X capability, virtio caps, INTA#");
        check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd_i) == 0 && dma_map(mfd, GBASE, GSIZE) == 0, "irq=intx: INTx eventfd, guest RAM");
        bool ok = bringup();
        t1_at(G_REQ, G_CAPS, USC_CAPS_LEN);
        ok = ok && one_answer(0x20, 0x20, &ul, NULL, 2000);
        check(ok && efd_wait(efd_i, 500) && rd(BAR0, 0x1000, 1) == 1 && rd(BAR0, 0x1000, 1) == 0,
              "irq=intx type 1: INTx asserted, ISR 0x1 (queue), read-to-clear");
        check(UNMASK() == 0, "irq=intx: UNMASK (EOI)");
        desc_at(G_DESC, 0, G_RSP, 0x20, 2, 0);
        post(0);
        check(efd_wait(efd_i, 1000) && (dev_status() & 0x40) && rd(BAR0, 0x1000, 1) == 2,
              "irq=intx needs-reset: INTx asserted, ISR 0x2 (config), status 0x40 (S5 FUN_10025ae2c INTx arm)");
        srv_end(&s);
        close(efd_i);
    }
    x_stop();
    munmap(ram, GSIZE);
    close(mfd);
    return finish();
}
