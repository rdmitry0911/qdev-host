/* slot-test - a minimal qdp test plugin (ABI v5; v6 with its header: L152): one guest display slot (port 1) for the
 * cross-process slot test (tools/disp-xproc-test.c, L118 D-U6B-XPROC-TEST).  Test-only; not a product plugin.
 *
 * Port 1 is a 48x32 x8r8g8b8 scanout in one memfd of SLOT_BUFFERS (4) buffers SLOT_SPACING apart, with the RETAIN2 rule
 * of plugins/uniq-vgpu (pvg_slot_back / pvg_get_scanout_port): the plugin never writes the buffer of its latest frame
 * (front) nor the last two distinct buffers the host fetched (held, prev); a new frame goes into the lowest other
 * buffer.  Port 0 has no display (get_scanout: false).  The host's frame_ready_port() announces each frame.
 *
 * Driven over a FIFO (plugin-args fifo=PATH): one command per line, "produce" (the next frame, its pixels 0x00200000 |
 * seq), "disable" (the slot's scanout off until the next "produce"; its fetch logs "fetch off") or "quit" (the reader
 * thread ends).  Every fetch and write is a line of the log (log=PATH), flushed:
 *   fetch buf=B seq=S      get_scanout_port(1) returned buffer B (the frame of seq S)
 *   write buf=B seq=S      frame S written into buffer B (before frame_ready_port)
 * L152 DISP-SLOT-CURSOR-01 (qdp v6, built with a v6 header): port 1's cursor plane, "cursor PX PY" (a new 16x16 image,
 * hotspot 2,3, visible, the pointer at PX,PY) and "move PX PY" (the pointer only), each announced with the host's
 * cursor_changed_port(1); its get_cursor_port(1) calls are lines too:
 *   cursor_get serial=S x=X y=Y   get_cursor_port(1) returned the image of serial S, top-left X,Y (the pointer - hot)
 * Built with a v5 header, "cursor" and "move" log "cursor unsupported" and do nothing.
 * The BAR0 region exists only so that vfio-user realizes the device; nothing reads it.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "qdp.h"

#define SLOT_W 48
#define SLOT_H 32
#define SLOT_STRIDE (SLOT_W * 4)
#define SLOT_SPACING 65536u
#define SLOT_BUFFERS 4
#define X8R8G8B8 0x20020888u

typedef struct {
    pthread_mutex_t m;
    const qdp_host_ops *host;
    int memfd, fifo;
    uint8_t *mem;
    FILE *log;
    int front, held, prev;                 /* buffers; -1 none */
    bool off;                              /* "disable": the slot shows nothing until the next "produce" */
    uint64_t seq, buf_seq[SLOT_BUFFERS];
    pthread_t reader;
    int stop;
    /* L152: port 1's cursor plane (under m) */
    bool cur_visible;
    int32_t cur_px, cur_py;
    uint64_t cur_serial;
    uint32_t cur_img[16 * 16];
} st_t;
#define CUR_W 16
#define CUR_H 16
#define CUR_HX 2
#define CUR_HY 3

static void st_log(st_t *d, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void st_log(st_t *d, const char *fmt, ...)
{
    if (!d->log) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(d->log, fmt, ap);
    va_end(ap);
    fputc('\n', d->log);
    fflush(d->log);
}

static void fill(st_t *d, int b, uint64_t seq)
{
    uint32_t px = 0x00200000u | (uint32_t)(seq & 0xffff);
    uint32_t *p = (uint32_t *)(d->mem + (size_t)b * SLOT_SPACING);
    for (size_t i = 0; i < (size_t)SLOT_W * SLOT_H; i++) p[i] = px;
    d->buf_seq[b] = seq;
}

static void produce(st_t *d)
{
    pthread_mutex_lock(&d->m);
    int b = -1;
    for (int i = 0; i < SLOT_BUFFERS && b < 0; i++)
        if (i != d->front && i != d->held && i != d->prev) b = i;
    uint64_t seq = ++d->seq;
    fill(d, b, seq);
    d->front = b;
    d->off = false;
    st_log(d, "write buf=%d seq=%llu", b, (unsigned long long)seq);
    pthread_mutex_unlock(&d->m);
    qdp_frame_info f = { .seq = seq };     /* w 0: the whole scanout */
    d->host->frame_ready_port(d->host->host, 1, &f);
}

/* L118 D-U6B-DRAIN-ACCOUNTING R2: the guest turns the slot's scanout off (the host sends its listeners Disable) */
static void disable(st_t *d)
{
    pthread_mutex_lock(&d->m);
    d->off = true;
    uint64_t seq = ++d->seq;
    st_log(d, "disable seq=%llu", (unsigned long long)seq);
    pthread_mutex_unlock(&d->m);
    qdp_frame_info f = { .seq = seq };
    d->host->frame_ready_port(d->host->host, 1, &f);
}

/* L152: "cursor PX PY" (define: true) / "move PX PY" */
static void cursor_cmd(st_t *d, const char *args, bool define)
{
#if QDP_ABI_VERSION >= 6
    int px, py;
    if (sscanf(args, "%d %d", &px, &py) != 2) return;
    pthread_mutex_lock(&d->m);
    if (define) {
        d->cur_serial++;
        for (size_t i = 0; i < CUR_W * CUR_H; i++) d->cur_img[i] = 0xff000000u | (uint32_t)(d->cur_serial << 8) | (uint32_t)i;
        d->cur_visible = true;
    }
    d->cur_px = px; d->cur_py = py;
    pthread_mutex_unlock(&d->m);
    if (QDP_HOST_OPS_HAS_CURSOR_CHANGED_PORT(d->host)) d->host->cursor_changed_port(d->host->host, 1);
#else
    (void)args; (void)define;
    st_log(d, "cursor unsupported (qdp ABI %d)", QDP_ABI_VERSION);
#endif
}

static void *reader(void *a)
{
    st_t *d = a;
    char buf[256];
    size_t n = 0;
    while (!__atomic_load_n(&d->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd p = { .fd = d->fifo, .events = POLLIN };
        if (poll(&p, 1, 100) <= 0) continue;
        ssize_t r = read(d->fifo, buf + n, sizeof(buf) - 1 - n);
        if (r <= 0) continue;
        n += (size_t)r;
        buf[n] = 0;
        char *nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            if (!strcmp(buf, "produce")) produce(d);
            else if (!strcmp(buf, "disable")) disable(d);
            else if (!strncmp(buf, "cursor ", 7)) cursor_cmd(d, buf + 7, true);
            else if (!strncmp(buf, "move ", 5)) cursor_cmd(d, buf + 5, false);
            else if (!strcmp(buf, "quit")) __atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
            size_t used = (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, n - used + 1);
            n -= used;
        }
        if (n == sizeof(buf) - 1) n = 0;   /* a line too long: dropped */
    }
    return NULL;
}

static ssize_t bar0_cb(vfu_ctx_t *ctx, char *b, size_t count, loff_t off, bool is_write)
{
    (void)ctx; (void)off;
    if (!is_write) memset(b, 0, count);
    return (ssize_t)count;
}

static int arg_path(const char *args, const char *key, char *out, size_t n)
{
    const char *p = args ? strstr(args, key) : NULL;
    if (!p) return -1;
    p += strlen(key);
    size_t i = 0;
    while (p[i] && p[i] != ',' && i + 1 < n) { out[i] = p[i]; i++; }
    out[i] = 0;
    return 0;
}

static int st_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    char fifo[512], logp[512];
    if (arg_path(args, "fifo=", fifo, sizeof(fifo)) < 0 || arg_path(args, "log=", logp, sizeof(logp)) < 0) return -EINVAL;
    if (!env || env->size < sizeof(*env) || !QDP_HOST_OPS_HAS_FRAME_READY_PORT(env->host_ops)) return -ENOTSUP;
    st_t *d = calloc(1, sizeof(*d));
    if (!d) return -ENOMEM;
    pthread_mutex_init(&d->m, NULL);
    d->host = env->host_ops;
    d->front = 0; d->held = d->prev = -1;
    d->log = fopen(logp, "w");
    d->fifo = open(fifo, O_RDWR | O_CLOEXEC);     /* RDWR: no EOF when the test closes its end */
    d->memfd = memfd_create("slot-test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (!d->log || d->fifo < 0 || d->memfd < 0 || ftruncate(d->memfd, (off_t)SLOT_SPACING * SLOT_BUFFERS) < 0) return -errno;
    d->mem = mmap(NULL, (size_t)SLOT_SPACING * SLOT_BUFFERS, PROT_READ | PROT_WRITE, MAP_SHARED, d->memfd, 0);
    if (d->mem == MAP_FAILED) return -errno;
    fill(d, 0, 0);
    st_log(d, "write buf=0 seq=0");
    if (vfu_pci_init(ctx, VFU_PCI_TYPE_CONVENTIONAL, PCI_HEADER_TYPE_NORMAL, 0) < 0) return -errno;
    vfu_pci_set_id(ctx, 0x1234, 0x7e58, 0x1af4, 0x1100);
    vfu_pci_set_class(ctx, 0x03, 0x80, 0x00);
    if (vfu_setup_region(ctx, VFU_PCI_DEV_BAR0_REGION_IDX, 4096, bar0_cb, VFU_REGION_FLAG_RW | VFU_REGION_FLAG_MEM,
                         NULL, 0, -1, 0) < 0) return -errno;
    if (pthread_create(&d->reader, NULL, reader, d)) return -EAGAIN;
    *priv = d;
    return 0;
}

static void st_teardown(void *priv)
{
    st_t *d = priv;
    if (!d) return;
    __atomic_store_n(&d->stop, 1, __ATOMIC_RELEASE);
    pthread_join(d->reader, NULL);
    if (d->log) fclose(d->log);
}

static bool st_get_scanout(void *priv, qdp_scanout *out) { (void)priv; (void)out; return false; }

static bool st_get_scanout_port(void *priv, uint32_t port, qdp_scanout *out)
{
    st_t *d = priv;
    if (port != 1) return false;
    pthread_mutex_lock(&d->m);
    if (d->off) {                          /* nothing shown: no buffer fetched (not a "fetch buf=" line) */
        *out = (qdp_scanout){ .enabled = false, .fd = -1 };
        st_log(d, "fetch off");
        pthread_mutex_unlock(&d->m);
        return true;
    }
    if (d->front != d->held) { d->prev = d->held; d->held = d->front; }   /* RETAIN2: the last two fetched */
    *out = (qdp_scanout){ .enabled = true, .fd = d->memfd, .offset = (uint32_t)d->front * SLOT_SPACING,
                          .width = SLOT_W, .height = SLOT_H, .stride = SLOT_STRIDE, .pixman_format = X8R8G8B8 };
    st_log(d, "fetch buf=%d seq=%llu", d->front, (unsigned long long)d->buf_seq[d->front]);
    pthread_mutex_unlock(&d->m);
    return true;
}

#if QDP_ABI_VERSION >= 6
static bool st_get_cursor_port(void *priv, uint32_t port, qdp_cursor *out)
{
    st_t *d = priv;
    memset(out, 0, sizeof(*out));
    if (port != 1) return false;
    pthread_mutex_lock(&d->m);
    out->visible = d->cur_visible;
    out->serial = d->cur_serial;
    if (d->cur_serial) {
        out->width = CUR_W; out->height = CUR_H; out->hot_x = CUR_HX; out->hot_y = CUR_HY; out->pixels = d->cur_img;
    }
    out->x = d->cur_px - (int32_t)out->hot_x;
    out->y = d->cur_py - (int32_t)out->hot_y;
    st_log(d, "cursor_get serial=%llu x=%d y=%d", (unsigned long long)out->serial, out->x, out->y);
    pthread_mutex_unlock(&d->m);
    return true;
}
#endif

static const qdp_device_ops ops = {
    .abi_version = QDP_ABI_VERSION,
    .name = "slot-test",
    .version = "0.1",
    .setup = st_setup,
    .teardown = st_teardown,
    .get_scanout = st_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE | QDP_F_SCANOUT_RETAIN2,
    .get_scanout_port = st_get_scanout_port,
#if QDP_ABI_VERSION >= 6
    .get_cursor_port = st_get_cursor_port,                 /* L152 */
#endif
};

const qdp_device_ops *qdp_plugin_v1(void) { return &ops; }
