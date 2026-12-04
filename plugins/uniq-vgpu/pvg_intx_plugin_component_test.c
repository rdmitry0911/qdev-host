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
extern int intx_shadow_serve_page(void *);
extern int intx_shadow_guest_take_stamp(void *, uint32_t *);
extern uint32_t intx_shadow_page_stamp(void *);
extern int intx_shadow_page_served(void *);
extern int intx_shadow_stop_live(void *, uint32_t *);
extern int intx_shadow_unmap_was_once_dirty_same_page(void *);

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

    /* The guest-served page is one authority for the same status words.
     * The guest helper uses the actual ABI atomic exchange; the map and
     * unmap callbacks and client eventfd scheduling remain test doubles. */
    check_contract(intx_shadow_serve_page(shadow) == 1 && intx_shadow_page_served(shadow),
                   "served-page case: Shadow serves the registered guest page");
    publish_stamp(&state, shadow, 32);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1 && pending && intx_shadow_page_stamp(shadow) == 32,
                   "served-page case: stamp is on the page before the delivered interrupt");
    check_contract(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0,
                   "served-page case: unrelated DISPLAY BAR read returns zero");
    bool delivered_first = pending;
    n = eoi_after_read(efd, &pending);
    check_contract(delivered_first && n == 1,
                   "served-page case: post-DISPLAY EOI reasserts unread page stamp");
    check_contract(intx_shadow_page_stamp(shadow) == 32,
                   "served-page case: pending stamp survives the DISPLAY read and EOI");
    uint32_t guest_stamp = 0;
    int guest_served = intx_shadow_guest_take_stamp(shadow, &guest_stamp);
    check_contract(guest_served == 1 && guest_stamp == 32 && intx_shadow_page_stamp(shadow) == 0,
                   "served-page case: guest ABI exchange consumes that exact stamp once");
    bool page_was_reasserted = pending;
    if (page_was_reasserted) {
        (void)rd(0, PVG_REG_DISPLAY_IRQ, 4); /* BAR access causes QEMU's EOI */
    }
    n = eoi_after_read(efd, &pending);
    check_contract(page_was_reasserted && n == 0,
                   "served-page case: an actually reasserted interrupt quiets after guest exchange");

    /* This control is non-vacuous: confirm the event was delivered, then
     * consume the page stamp before the pending client's DISPLAY/EOI. */
    publish_stamp(&state, shadow, 64);
    n = await_irq(efd); pending = n != 0;
    bool consumed_control_pending = pending && n == 1;
    guest_stamp = 0;
    guest_served = intx_shadow_guest_take_stamp(shadow, &guest_stamp);
    check_contract(consumed_control_pending && guest_served == 1 && guest_stamp == 64,
                   "served-page control: guest exchange consumes an asserted stamp");
    check_contract(rd(0, PVG_REG_DISPLAY_IRQ, 4) == 0,
                   "served-page control: subsequent DISPLAY read is independent");
    n = eoi_after_read(efd, &pending);
    check_contract(consumed_control_pending && n == 0,
                   "served-page control: EOI after the guest exchange does not reassert");
    r = UNMASK(); r |= UNMASK();
    check_contract(r == 0 && take(efd) == 0,
                   "served-page control: repeated UNMASKs after exchange do not storm");

    /* A test-owned atomic observation can become stale when the guest ABI
     * exchanges the page before qdev processes the already-pending EOI.
     * This observes today's actual qdev UNMASK; it does not install or invoke
     * a prospective status peer. The first-UNMASK count is recorded without
     * ruling whether an extra stale-positive assertion would be permissible. */
    publish_stamp(&state, shadow, 0x10000u);
    n = await_irq(efd); pending = n != 0;
    bool stale_case_pending = pending && n == 1;
    uint32_t sampled_stamp = intx_shadow_page_stamp(shadow);
    printf("OBS stale-sample: test-owned atomic stamp sample=0x%x\n", sampled_stamp);
    check_contract(stale_case_pending && sampled_stamp == 0x10000u,
                   "stale-sample case: positive atomic sample follows an asserted interrupt");
    guest_stamp = 0;
    guest_served = intx_shadow_guest_take_stamp(shadow, &guest_stamp);
    check_contract(guest_served == 1 && guest_stamp == sampled_stamp &&
                   intx_shadow_page_stamp(shadow) == 0,
                   "stale-sample case: guest ABI exchange consumes the sampled bit");
    uint32_t stale_display = rd(0, PVG_REG_DISPLAY_IRQ, 4);
    check_contract(stale_display == 0,
                   "stale-sample case: actual DISPLAY BAR read follows the exchange");
    n = eoi_after_read(efd, &pending);
    printf("OBS stale-sample: first actual UNMASK eventfd count=%llu\n",
           (unsigned long long)n);
    check_contract(stale_case_pending && n <= 1,
                   "stale-sample case: actual UNMASK ran after the sample and exchange");
    uint64_t later_signals = 0;
    if (pending) {
        (void)rd(0, PVG_REG_DISPLAY_IRQ, 4); /* a real modeled EOI for a first reassertion */
        later_signals += eoi_after_read(efd, &pending);
    }
    for (int i = 0; i < 4; i++) {
        if (UNMASK() < 0) die("stale-sample repeated UNMASK");
        later_signals += take(efd);
    }
    check_contract(stale_case_pending && sampled_stamp == 0x10000u &&
                   guest_served == 1 && guest_stamp == sampled_stamp &&
                   stale_display == 0 && later_signals == 0,
                   "stale-sample case: no repeated assertion without a new publication");

    /* In the real QMetal caller stop_live raises once after moving pending
     * bits. This fixture explicitly invokes that producer boundary. */
    publish_stamp(&state, shadow, 128);
    n = await_irq(efd); pending = n != 0;
    bool stop_pending = pending && n == 1 && intx_shadow_page_stamp(shadow) == 128;
    uint32_t moved = 0;
    int stop_raised = intx_shadow_stop_live(shadow, &moved);
    check_contract(stop_pending && stop_raised == 1 && moved == 128,
                   "live-stop case: served pending stamp is reported as moved");
    check_contract(!intx_shadow_page_served(shadow) && intx_shadow_page_stamp(shadow) == 0 &&
                   intx_shadow_unmap_was_once_dirty_same_page(shadow),
                   "live-stop case: page unserved, cleared and unmapped once dirty");
    guest_stamp = 0xfeedfaceu;
    guest_served = intx_shadow_guest_take_stamp(shadow, &guest_stamp);
    check_contract(guest_served == 0 && guest_stamp == 0xfeedfaceu,
                   "live-stop case: guest helper refuses the unserved page without changing output");
    if (stop_raised) pvg_raise_irq(&state, 0); /* QMetal stop-live caller's extra raise */
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == 128,
                   "live-stop case: moved stamp is delivered through actual EVENT_STAMPS BAR read");
    n = eoi_after_read(efd, &pending);
    check_contract(stop_pending && n == 0,
                   "live-stop case: moved and consumed stamp does not reassert");
    moved = 0xffffffffu;
    check_contract(intx_shadow_stop_live(shadow, &moved) == 0 && moved == 0,
                   "live-stop case: a second stop moves nothing");
    publish_stamp(&state, shadow, 256);
    n = await_irq(efd); pending = n != 0;
    check_contract(n == 1 && intx_shadow_page_stamp(shadow) == 0 &&
                   rd(0, PVG_REG_EVENT_STAMPS, 4) == 256,
                   "live-stop case: later stamp goes to MMIO, never to the old page");
    bool after_stop_pending = pending;
    check_contract(after_stop_pending && eoi_after_read(efd, &pending) == 0,
                   "live-stop case: later stamp is consumed without another assertion");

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

    /* Real plugin IRQ-gate transitions, with the same real vfio/eventfd.
     * Two held raises collapse into one deferred delivery on release. */
    pvg_irq_hold(&state);
    publish_stamp(&state, shadow, 512);
    publish_stamp(&state, shadow, 1024);
    pthread_mutex_lock(&state.irq_lock);
    bool latched = state.irq_gate == PVG_IRQ_HELD && state.irq_pending;
    pthread_mutex_unlock(&state.irq_lock);
    check_contract(latched && take(efd) == 0,
                   "IRQ hold: two publications are latched without an eventfd signal");
    pvg_irq_release(&state);
    n = await_irq(efd); pending = n != 0;
    bool released_pending = pending && n == 1;
    pthread_mutex_lock(&state.irq_lock);
    bool opened = state.irq_gate == PVG_IRQ_OPEN && !state.irq_pending;
    pthread_mutex_unlock(&state.irq_lock);
    check_contract(released_pending && opened && take(efd) == 0,
                   "IRQ release: one event is delivered and the held latch clears");
    check_contract(rd(0, PVG_REG_EVENT_STAMPS, 4) == (512u | 1024u),
                   "IRQ release: the one delivery retains both held stamp bits");
    check_contract(released_pending && eoi_after_read(efd, &pending) == 0,
                   "IRQ release: consuming held stamps leaves the line down");
    pvg_irq_release(&state);
    check_contract(take(efd) == 0, "IRQ release: a repeated release delivers nothing");

    /* An already delivered interrupt may be unmasked while the gate is
     * held; a new held publication still receives one release delivery. */
    publish_stamp(&state, shadow, 2048);
    n = await_irq(efd); pending = n != 0;
    bool before_hold_pending = pending && n == 1;
    check_contract(before_hold_pending && rd(0, PVG_REG_EVENT_STAMPS, 4) == 2048,
                   "IRQ held-EOI: first asserted stamp is consumed before hold");
    pvg_irq_hold(&state);
    publish_stamp(&state, shadow, 4096);
    check_contract(take(efd) == 0,
                   "IRQ held-EOI: second publication produces no event while held");
    check_contract(before_hold_pending && eoi_after_read(efd, &pending) == 0,
                   "IRQ held-EOI: actual UNMASK does not signal while held");
    pvg_irq_release(&state);
    n = await_irq(efd); pending = n != 0;
    bool held_eoi_pending = pending && n == 1;
    check_contract(held_eoi_pending && rd(0, PVG_REG_EVENT_STAMPS, 4) == 4096,
                   "IRQ held-EOI: release delivers the still-pending second stamp");
    check_contract(held_eoi_pending && eoi_after_read(efd, &pending) == 0,
                   "IRQ held-EOI: consumption after release remains down");

    /* Drop is terminal for this gate: it clears an existing held latch and
     * a subsequent dropped publication cannot be revived by release. This
     * tests notification policy, not whether status storage is cleared. */
    pvg_irq_hold(&state);
    publish_stamp(&state, shadow, 8192);
    pthread_mutex_lock(&state.irq_lock);
    bool pending_before_drop = state.irq_pending && state.irq_gate == PVG_IRQ_HELD;
    uint64_t dropped_before = state.irq_dropped;
    pthread_mutex_unlock(&state.irq_lock);
    check_contract(pending_before_drop && take(efd) == 0,
                   "IRQ drop: a real held publication exists before drop");
    pvg_irq_drop(&state);
    publish_stamp(&state, shadow, 16384);
    pvg_irq_release(&state);
    pthread_mutex_lock(&state.irq_lock);
    bool dropped = state.irq_gate == PVG_IRQ_DROP && !state.irq_pending &&
                   state.irq_dropped == dropped_before + 1;
    pthread_mutex_unlock(&state.irq_lock);
    check_contract(dropped && take(efd) == 0,
                   "IRQ drop: held latch clears and dropped publication is not resurrected");

    close(sock); sock = -1; pthread_join(thread, NULL);
    vfu_destroy_ctx(ctx); close(efd); unlink(path);
    intx_shadow_destroy(shadow); pthread_mutex_destroy(&state.irq_lock);
    printf("pvg_intx_plugin_component_test: %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
