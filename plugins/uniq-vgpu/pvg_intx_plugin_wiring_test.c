/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * D-INTX-ACK-SOURCE-MERGE: test the actual uniq-vgpu plugin's BAR0 and
 * IRQ-state callbacks, production QMetal FIFO/stamp path, libvfio-user and
 * eventfd. A mini client models QEMU's post-BAR-read EOI and its explicitly
 * scheduled eventfd delivery. The host-services callbacks, the DMA map and
 * QEMU/client scheduler are test boundaries; this is not a guest, GIC, real
 * QEMU or GPU experiment.
 *
 * Reference: macOS 26.2 -[PGDevice signalStamp:value:] at 0x7ffb14037b3f
 * publishes a stamp bit before interrupt; -[PGDevice mmioReadAtOffset:] at
 * 0x7ffb1403722a reads and clears the stamp/display words separately.
 * QEMU 8db57b2 hw/vfio/region.c:105-133 calls EOI after the BAR read;
 * vfio_pci_intx_eoi sends UNMASK only when pending. A pending stamp level must
 * reassert after EOI; once the stamp is consumed, repeated UNMASKs without a
 * new raise must not storm.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "qdp.h"
#include "qmu/pvg_regs.h"
#include "pvg/pvg_fifo.h"
#include "vfu_mini_client.h"

static unsigned checks, failures;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    if (!ok) failures++;
}
static void fatal(const char *what)
{
    fprintf(stderr, "FATAL %s: %s\n", what, strerror(errno));
    exit(2);
}

/* Interpose only to capture/identify the installed production callbacks;
 * registration and invocation still go through the real libvfio-user. */
static vfu_region_access_cb_t *registered_bar0;
static vfu_dev_irq_state_cb_t *registered_intx;
int vfu_setup_region(vfu_ctx_t *ctx, int idx, size_t size, vfu_region_access_cb_t *cb,
                     int flags, struct iovec *areas, uint32_t nr, int fd, uint64_t offset)
{
    static int (*real_fn)(vfu_ctx_t *, int, size_t, vfu_region_access_cb_t *,
                          int, struct iovec *, uint32_t, int, uint64_t);
    if (!real_fn) *(void **)(&real_fn) = dlsym(RTLD_NEXT, "vfu_setup_region");
    if (!real_fn) fatal("resolve vfu_setup_region");
    if (idx == VFU_PCI_DEV_BAR0_REGION_IDX) registered_bar0 = cb;
    return real_fn(ctx, idx, size, cb, flags, areas, nr, fd, offset);
}
int vfu_setup_irq_state_callback(vfu_ctx_t *ctx, enum vfu_dev_irq_type type,
                                 vfu_dev_irq_state_cb_t *cb)
{
    static int (*real_fn)(vfu_ctx_t *, enum vfu_dev_irq_type, vfu_dev_irq_state_cb_t *);
    if (!real_fn) *(void **)(&real_fn) = dlsym(RTLD_NEXT, "vfu_setup_irq_state_callback");
    if (!real_fn) fatal("resolve vfu_setup_irq_state_callback");
    if (type == VFU_DEV_INTX_IRQ) registered_intx = cb;
    return real_fn(ctx, type, cb);
}
static void describe_callback(const char *name, void *fn)
{
    Dl_info info = {0};
    if (dladdr(fn, &info) && info.dli_fbase)
        printf("CALLBACK %s file=%s offset=0x%lx\n", name, info.dli_fname,
               (unsigned long)((uintptr_t)fn - (uintptr_t)info.dli_fbase));
    else
        printf("CALLBACK %s unresolved\n", name);
}

static int host_irq(void *host, uint32_t vector)
{
    if (vfu_irq_trigger(host, vector) < 0) return -errno;
    return 0;
}
static void host_frame(void *host, const qdp_frame_info *frame) { (void)host; (void)frame; }
static void host_cursor(void *host) { (void)host; }
static void host_log(void *host, int level, const char *fmt, ...)
{
    va_list ap;
    (void)host;
    fprintf(stderr, "HOST[%d] ", level);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
static void *serve(void *opaque)
{
    vfu_ctx_t *ctx = opaque;
    if (vfu_attach_ctx(ctx) < 0) fatal("vfu_attach_ctx");
    int r;
    do { r = vfu_run_ctx(ctx); }
    while (r >= 0 || errno == EINTR || errno == EAGAIN || errno == EBUSY);
    return NULL;
}
static void wr32(uint64_t off, uint32_t value)
{
    uint8_t bytes[sizeof(struct vfio_user_region_access) + 4] = {0};
    struct vfio_user_region_access *a = (void *)bytes;
    a->offset = off; a->region = VFU_PCI_DEV_BAR0_REGION_IDX; a->count = 4;
    memcpy(a->data, &value, sizeof(value));
    if (xfer(VFIO_USER_REGION_WRITE, bytes, sizeof(bytes), NULL, 0, NULL, 0) < 0)
        fatal("BAR write");
}
static uint64_t await_irq(int efd)
{
    struct pollfd p = { .fd = efd, .events = POLLIN };
    int r;
    do { r = poll(&p, 1, 5000); } while (r < 0 && errno == EINTR);
    if (r <= 0) { fprintf(stderr, "FATAL expected interrupt not delivered within 5 seconds\n"); exit(2); }
    return take(efd);
}
static uint64_t eoi_after_read(int efd, int *pending)
{
    if (!*pending) return 0;
    *pending = 0;
    if (UNMASK() < 0) fatal("SET_IRQS UNMASK");
    uint64_t n = take(efd);
    if (n) *pending = 1;    /* deliberately schedule the modeled client handler now */
    return n;
}

int main(int argc, char **argv)
{
    if (argc != 2) { fprintf(stderr, "usage: %s /path/to/uniq-vgpu.so\n", argv[0]); return 2; }
    setvbuf(stdout, NULL, _IOLBF, 0);
    char path[108], cache[108], args[512];
    snprintf(path, sizeof(path), "/tmp/pvg-intx-plugin-%ld.sock", (long)getpid());
    snprintf(cache, sizeof(cache), "/tmp/pvg-intx-plugin-%ld.cache", (long)getpid());
    if (mkdir(cache, 0700) && errno != EEXIST) fatal("mkdir cache");
    vfu_ctx_t *ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, 0, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) fatal("vfu_create_ctx");
    qdp_host_ops hops = { .size = sizeof(hops), .host = ctx, .irq_trigger = host_irq,
                          .frame_ready = host_frame, .cursor_changed = host_cursor, .log = host_log };
    qdp_host_env env = { .size = sizeof(env), .host_ops = &hops };
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "FATAL dlopen: %s\n", dlerror()); return 2; }
    qdp_plugin_v1_fn fn = (qdp_plugin_v1_fn)dlsym(h, QDP_PLUGIN_SYMBOL);
    const qdp_device_ops *ops = fn ? fn() : NULL;
    if (!ops || !ops->setup || !ops->dma_register || !ops->teardown) fatal("plugin ops");
    void *priv = NULL;
    snprintf(args, sizeof(args), "irq=intx,xres=1920,yres=1080,vram_size_mb=256,debug=0,"
             "log=host,exit-on-disconnect=off,spirv_cache_dir=%s", cache);
    int r = ops->setup(ctx, args, &env, &priv);
    if (r || !priv) { fprintf(stderr, "FATAL plugin setup: %d\n", r); return 2; }
    check(registered_bar0 != NULL && registered_intx != NULL,
          "production plugin registered BAR0 and INTx-state callbacks");
    describe_callback("bar0", (void *)registered_bar0);
    describe_callback("intx", (void *)registered_intx);
    if (vfu_realize_ctx(ctx) < 0) fatal("vfu_realize_ctx");

    /* The guest RAM mapping and DMA-register notification are host doubles. */
    const size_t ram_size = 8u << 20;
    int memfd = memfd_create("pvg-intx-plugin-guest", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (memfd < 0 || ftruncate(memfd, ram_size)) fatal("guest memfd");
    uint8_t *guest = mmap(NULL, ram_size, PROT_READ | PROT_WRITE, MAP_SHARED, memfd, 0);
    if (guest == MAP_FAILED) fatal("guest mmap");
    qdp_dma_region region = { 0, ram_size, guest, memfd, 0, PROT_READ | PROT_WRITE };
    ops->dma_register(priv, &region);

    pthread_t thread;
    if (pthread_create(&thread, NULL, serve, ctx)) fatal("server thread");
    vfu_mini_connect(path);
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd < 0 || TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd)) fatal("enable INTx eventfd");
    check(vfu_irq_trigger_index(ctx) == VFU_DEV_INTX_IRQ, "real vfio-user INTx eventfd enabled");

    /* Same firmware boot sequence as selftest.c. Unlike its historical 0x03,
     * PVG_ROOT_CMD_NOP is 0x1e, the actual non-faulting root NOP. */
    const uint32_t task = 0x100000, fifo = 0x200000, shared = 0x300000;
    wr32(PVG_REG_IOSFC_ENABLE, 1);
    wr32(PVG_REG_IOSFC_TASK_PFN, task >> 12);
    wr32(PVG_REG_IOSFC_TASK_SIZE, 0x1000);
    wr32(PVG_REG_PROTOCOL_VERSION, 6);
    check(rd(0, PVG_REG_PROTOCOL_VERSION, 4) == 6, "firmware protocol 6 accepted");
    wr32(PVG_REG_SHARED_STATE_PFN, shared >> 12);
    wr32(PVG_REG_FIFO_PFN, fifo >> 12);
    wr32(PVG_REG_FIFO_OFFSET, 0x1000);
    wr32(PVG_REG_FIFO_SIZE, 0x10000);
    wr32(PVG_REG_FIFO_ENABLE, 1);
    check(rd(0, PVG_REG_EVENT_STAMPS, 4) == 0 && rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0,
          "status words start clear");
    check(take(efd) == 0, "boot has no pending eventfd notification");

    PVGRootCmdHeader one = { .opcode = PVG_ROOT_CMD_NOP, .total_size = sizeof(one), .stamp_value = 0x1234 };
    PVGRootCmdHeader two = { .opcode = PVG_ROOT_CMD_NOP, .total_size = sizeof(two), .stamp_value = 0x1235 };
    memcpy(guest + fifo + 0x1000, &one, sizeof(one));
    memcpy(guest + fifo + 0x1000 + sizeof(one), &two, sizeof(two));
    wr32(PVG_REG_FIFO_WRITE, sizeof(one));
    int pending = 0;
    uint64_t n = await_irq(efd); pending = n != 0;
    check(n == 1, "QMetal root NOP publishes its first INTx assertion");
    check(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0, "unrelated DISPLAY read clears no stamp");
    n = eoi_after_read(efd, &pending);
    check(n == 1, "post-DISPLAY EOI reasserts the still-unread stamp");
    uint32_t stamp = rd(0, PVG_REG_EVENT_STAMPS, 4);
    check((stamp & 1u) != 0, "actual QMetal EVENT_STAMPS contains the unread bit");
    check(eoi_after_read(efd, &pending) == 0, "consuming stamp leaves no further assertion");
    check(rd(0, PVG_REG_EVENT_STAMPS, 4) == 0, "EVENT_STAMPS is independently read-and-clear");

    wr32(PVG_REG_FIFO_WRITE, sizeof(one) + sizeof(two));
    n = await_irq(efd); pending = n != 0;
    check(n == 1, "second QMetal root NOP publishes a fresh assertion");
    stamp = rd(0, PVG_REG_EVENT_STAMPS, 4);
    check((stamp & 1u) != 0, "second stamp was consumed by its own status read");
    check(eoi_after_read(efd, &pending) == 0, "post-stamp EOI remains deasserted");
    r = UNMASK(); r |= UNMASK(); r |= UNMASK();
    check(r == 0 && take(efd) == 0, "three explicit UNMASKs without a new raise do not storm");

    close(sock); sock = -1;
    pthread_join(thread, NULL);
    ops->teardown(priv);
    vfu_destroy_ctx(ctx);
    close(efd); munmap(guest, ram_size); close(memfd);
    unlink(path); rmdir(cache);
    printf("pvg_intx_plugin_wiring_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
