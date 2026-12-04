/* SPDX-License-Identifier: GPL-2.0-or-later
 * D-INTX-ACK-SOURCE-MERGE, native component discriminator.
 *
 * Compiles the unmodified production uniq-vgpu.c in this test translation
 * unit to invoke its real pvg_pci_setup, pvg_bar0_access, pvg_raise_irq and
 * pvg_intx_state_cb. The IRQ state is production pvg-intx.c; actual vendored
 * libvfio-user delivers the real SET_IRQS/REGION_READ and eventfd. QMetal's
 * production Shadow owns the actual status value semantics, but the Session,
 * SessionWork and qmu_mmio_read callbacks below are explicit test doubles.
 * The test also owns the producer trigger and mini-client scheduling. It is not
 * a real QMetal Session, QEMU, guest, GIC, GPU, stand or E2E measurement.
 *
 * Oracle: PGDevice signalStamp:value: 26.2 0x7ffb14037b3f publishes before
 * interrupt; mmioReadAtOffset: 0x7ffb1403722a clears the words separately.
 * QEMU 8db57b2 hw/vfio/region.c:105-133 calls EOI after the BAR read, and
 * hw/vfio/pci.c sends UNMASK only while its INTx is pending. A pending stamp
 * must reassert; after consumption and no new raise, no storm is expected.
 */
#define _GNU_SOURCE
#include <poll.h>
#include <sys/eventfd.h>
#include "uniq-vgpu.c"
#include "vfu_mini_client.h"

extern void *intx_shadow_create(void);
extern void intx_shadow_destroy(void *);
extern void intx_shadow_publish_stamp(void *, uint32_t);
extern void intx_shadow_publish_display(void *, uint32_t);
extern uint32_t intx_shadow_take_stamp(void *);
extern uint32_t intx_shadow_take_display(void *);

/* Capture what the unmodified production PCI setup registers, while
 * forwarding registration to the real libvfio-user. */
static vfu_region_access_cb_t *captured_bar0;
static vfu_dev_irq_state_cb_t *captured_intx;
int vfu_setup_region(vfu_ctx_t *ctx, int idx, size_t size, vfu_region_access_cb_t *cb,
                     int flags, struct iovec *areas, uint32_t nr, int fd, uint64_t offset)
{
    static int (*real_fn)(vfu_ctx_t *, int, size_t, vfu_region_access_cb_t *,
                          int, struct iovec *, uint32_t, int, uint64_t);
    if (!real_fn) *(void **)&real_fn = dlsym(RTLD_NEXT, "vfu_setup_region");
    if (!real_fn) return -1;
    if (idx == VFU_PCI_DEV_BAR0_REGION_IDX) captured_bar0 = cb;
    return real_fn(ctx, idx, size, cb, flags, areas, nr, fd, offset);
}
int vfu_setup_irq_state_callback(vfu_ctx_t *ctx, enum vfu_dev_irq_type type,
                                 vfu_dev_irq_state_cb_t *cb)
{
    static int (*real_fn)(vfu_ctx_t *, enum vfu_dev_irq_type, vfu_dev_irq_state_cb_t *);
    if (!real_fn) *(void **)&real_fn = dlsym(RTLD_NEXT, "vfu_setup_irq_state_callback");
    if (!real_fn) return -1;
    if (type == VFU_DEV_INTX_IRQ) captured_intx = cb;
    return real_fn(ctx, type, cb);
}

static unsigned checks, failures;
static void check_contract(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what); fflush(stdout);
    checks++; if (!ok) failures++;
}
static void die(const char *what)
{
    fprintf(stderr, "FATAL %s: %s\n", what, strerror(errno)); exit(2);
}
static int fixture_irq(void *host, uint32_t vector)
{
    if (vfu_irq_trigger(host, vector) < 0) return -errno;
    return 0;
}
static void fixture_log(void *host, int level, const char *fmt, ...)
{
    va_list ap; (void)host; fprintf(stderr, "HOST[%d] ", level);
    va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
static qmu_session_work *fixture_acquire(qmu_session *s) { return (qmu_session_work *)s; }
static void fixture_release(qmu_session_work *w) { (void)w; }
static void fixture_invoke(qmu_session_work *w, void (*fn)(void *), void *arg)
{ (void)w; fn(arg); }
static uint64_t fixture_mmio_read(qmu_session *s, uint32_t offset, unsigned size)
{
    (void)size;
    if (offset == PVG_REG_EVENT_STAMPS) return intx_shadow_take_stamp(s);
    if (offset == PVG_REG_DISPLAY_IRQ) return intx_shadow_take_display(s);
    return 0;
}
static void fixture_mmio_write(qmu_session *s, uint32_t offset, uint64_t value, unsigned size)
{ (void)s; (void)offset; (void)value; (void)size; }
static void *serve_ctx(void *opaque)
{
    vfu_ctx_t *ctx = opaque;
    if (vfu_attach_ctx(ctx) < 0) die("vfu_attach_ctx");
    int r;
    do { r = vfu_run_ctx(ctx); }
    while (r >= 0 || errno == EINTR || errno == EAGAIN || errno == EBUSY);
    return NULL;
}
static uint64_t await_irq(int efd)
{
    struct pollfd p = { .fd = efd, .events = POLLIN };
    int r; do { r = poll(&p, 1, 2000); } while (r < 0 && errno == EINTR);
    if (r <= 0) { fprintf(stderr, "FATAL expected eventfd notification not received\n"); exit(2); }
    return take(efd);
}
static uint64_t eoi_after_read(int efd, bool *pending)
{
    if (!*pending) return 0;
    *pending = false;
    if (UNMASK() < 0) die("SET_IRQS UNMASK");
    uint64_t n = take(efd);
    if (n) *pending = true; /* schedule the modeled client event handler now */
    return n;
}
static void publish_stamp(PvgState *s, void *shadow, uint32_t bits)
{
    intx_shadow_publish_stamp(shadow, bits);
    pvg_raise_irq(s, 0); /* actual host callback, source class remains untyped */
}
static void publish_display(PvgState *s, void *shadow, uint32_t bits)
{
    intx_shadow_publish_display(shadow, bits);
    pvg_raise_irq(s, 0);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    char path[108]; snprintf(path, sizeof(path), "/tmp/pvg-intx-component-%ld.sock", (long)getpid());
    vfu_ctx_t *ctx = vfu_create_ctx(VFU_TRANS_SOCK, path, 0, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) die("vfu_create_ctx");
    void *shadow = intx_shadow_create();
    if (!shadow) die("shadow allocation");
    qdp_host_ops hops = { .size = sizeof(hops), .host = ctx, .irq_trigger = fixture_irq, .log = fixture_log };
    struct pvg_qmu_vt vt = { .mmio_read = fixture_mmio_read, .mmio_write = fixture_mmio_write,
                             .session_acquire_host_work = fixture_acquire,
                             .session_invoke_host_work = fixture_invoke,
                             .session_release_host_work = fixture_release };
    PvgState state = {0};
    state.host_ops = &hops; state.vfu = ctx; state.qmu_dev = (qmu_session *)shadow;
    state.irq_mode = PVG_IRQ_MODE_INTX; state.irq_gate = PVG_IRQ_OPEN;
    state.pci_vendor_id = 0x106b; state.pci_device_id = 0xeeee;
    if (pthread_mutex_init(&state.irq_lock, NULL)) die("irq_lock init");
    g = &state; pvg_qvt = &vt;
    if (pvg_pci_setup(&state, ctx) || vfu_realize_ctx(ctx) < 0) die("production pci setup");
    check_contract(captured_bar0 == pvg_bar0_access && captured_intx == pvg_intx_state_cb,
                   "actual plugin pci setup installed its own BAR0 and INTx callbacks");
    pthread_t thread; if (pthread_create(&thread, NULL, serve_ctx, ctx)) die("server thread");
    vfu_mini_connect(path);
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (efd < 0 || TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, efd)) die("enable INTx eventfd");
    check_contract(vfu_irq_trigger_index(ctx) == VFU_DEV_INTX_IRQ, "real vfio-user INTx eventfd enabled");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 0 && rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0,
                   "actual plugin BAR0 reads initially clear Shadow words");

    publish_stamp(&state, shadow, 1);
    uint64_t n = await_irq(efd); bool pending = n != 0;
    check_contract(n == 1, "publish stamp then actual plugin raise asserts once");
    check_contract(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0, "actual DISPLAY BAR read does not consume stamp");
    n = eoi_after_read(efd, &pending);
    check_contract(n == 1, "actual UNMASK callback reasserts the unread stamp after DISPLAY read");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 1, "actual EVENT_STAMPS BAR read sees the pending bit");
    check_contract(eoi_after_read(efd, &pending) == 0, "fully consumed stamp produces no subsequent assertion");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 0, "actual EVENT_STAMPS BAR read clears its own word");

    publish_stamp(&state, shadow, 2);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1, "second stamp asserts once");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 2, "second stamp consumed by its own BAR read");
    check_contract(eoi_after_read(efd, &pending) == 0, "actual UNMASK remains down after consumption");
    int r = UNMASK(); r |= UNMASK(); r |= UNMASK();
    check_contract(r == 0 && take(efd) == 0, "three UNMASKs without a new raise do not storm");

    /* Stock read order: a new stamp is published after STAMPS returned and
     * before its EOI; QEMU receives the reassertion, then reads DISPLAY. */
    publish_stamp(&state, shadow, 4);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1 && rd(0, PVG_REG_EVENT_STAMPS, 4) == 4,
                   "stock-order case: first stamp asserts and is read");
    publish_stamp(&state, shadow, 8);
    check_contract(eoi_after_read(efd, &pending) == 1,
                   "stamp published before first EOI is asserted");
    check_contract(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0,
                   "stock-order case: DISPLAY does not consume second stamp");
    check_contract(eoi_after_read(efd, &pending) == 1,
                   "stock-order case: post-DISPLAY EOI reasserts second unread stamp");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 8,
                   "stock-order case: second stamp remained unread");
    check_contract(eoi_after_read(efd, &pending) == 0,
                   "stock-order case: consumed stamp leaves line down");

    /* Same sequence, but the second producer is display; its own read now
     * consumes that condition and the following EOI must remain down. */
    publish_stamp(&state, shadow, 4);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1 && rd(0, PVG_REG_EVENT_STAMPS, 4) == 4,
                   "paired case: first stamp asserts and is read");
    publish_display(&state, shadow, 8);
    check_contract(eoi_after_read(efd, &pending) == 1,
                   "paired case: display published before first EOI is asserted");
    check_contract(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 8,
                   "paired case: DISPLAY read consumes second condition");
    check_contract(eoi_after_read(efd, &pending) == 0,
                   "paired case: consumed display leaves line down");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 0,
                   "paired case: no stamp was left unread");

    /* A stale mapper acknowledgment must not provoke a recurring storm on
     * later GPU-only service; this is the unchanged baseline's control. */
    (void)rd(0, PVG_INTX_ACK_RING_RD, 4);
    publish_stamp(&state, shadow, 16);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1 && rd(0, PVG_REG_EVENT_STAMPS, 4) == 16,
                   "mapper-control case: consume GPU stamp after prior mapper read");
    check_contract(eoi_after_read(efd, &pending) == 0,
                   "mapper-control case: no reassert after the GPU status read");
    r = UNMASK(); r |= UNMASK(); r |= UNMASK(); r |= UNMASK();
    check_contract(r == 0 && take(efd) == 0,
                   "mapper-control case: four cycles without raises do not storm");

    close(sock); sock = -1; pthread_join(thread, NULL);
    vfu_destroy_ctx(ctx); close(efd); unlink(path);
    intx_shadow_destroy(shadow); pthread_mutex_destroy(&state.irq_lock);
    printf("pvg_intx_plugin_component_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
