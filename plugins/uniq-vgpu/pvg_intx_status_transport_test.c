/* Native reference-contract fixture for D-INTX-ACK-SOURCE-MERGE.
 *
 * Production code: qdev-host pvg-intx.c (including IRQ dispatch) and QMetal
 * qmu_isr_shadow.h from the pinned source. A real libvfio-user context and
 * eventfd carry each assertion. Test boundary doubles: the BAR callback uses
 * the production pre-read IRQ hook and QMetal status words; a mini client
 * models QEMU's post-successful-BAR-read EOI once its pending eventfd was
 * received. No guest, GIC/KVM, GPU or real-QEMU result is claimed.
 *
 * Oracle: stock arm64 25G342 ISR 0x1514c reads EVENT_STAMPS then DISPLAY_IRQ;
 * PGDevice signalStamp sets its event bit before interrupt, each corresponding
 * status read clears its own word; QEMU 8db57b2 hw/vfio/region.c:105-133
 * calls vfio_eoi after a successful BAR read. A level condition with unread
 * bits must assert after UNMASK; a consumed condition must not storm.
 */
#define _GNU_SOURCE
#include "pvg-intx.h"
#include <sys/uio.h>

static int contract_setup_region(vfu_ctx_t *, int, size_t, vfu_region_access_cb_t *,
                                 int, struct iovec *, uint32_t, int, uint64_t);
#define vfu_setup_region contract_setup_region
#define main pvg_intx_existing_test_main
#include "pvg_intx_test.c"
#undef main
#undef vfu_setup_region

extern void *intx_shadow_create(void);
extern void intx_shadow_destroy(void *);
extern void intx_shadow_publish_stamp(void *, uint32_t);
extern void intx_shadow_publish_display(void *, uint32_t);
extern uint32_t intx_shadow_take_stamp(void *);
extern uint32_t intx_shadow_take_display(void *);
static void *shadow;

/* Same ordering as production pvg_bar0_access for the exercised 4-byte
 * reads: acquire irq_lock, record the register read, release irq_lock, then
 * ask the QMetal status owner to take the word. */
static ssize_t status_bar0(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    uint32_t value = 0;
    (void)ctx;
    if (is_write || count != 4) return (ssize_t)count;
    pthread_mutex_lock(&cur->lock);
    pvg_irq_line_bar0_read(&cur->line, (uint32_t)off);
    pthread_mutex_unlock(&cur->lock);
    if (off == PVG_INTX_ACK_EVENT_STAMPS) value = intx_shadow_take_stamp(shadow);
    if (off == PVG_INTX_ACK_DISPLAY_IRQ) value = intx_shadow_take_display(shadow);
    memcpy(buf, &value, sizeof(value));
    return (ssize_t)count;
}

static int contract_setup_region(vfu_ctx_t *ctx, int region_idx, size_t size,
                                 vfu_region_access_cb_t *callback, int flags,
                                 struct iovec *areas, uint32_t nareas, int fd, uint64_t offset)
{
    return vfu_setup_region(ctx, region_idx, size,
                            region_idx == VFU_PCI_DEV_BAR0_REGION_IDX ? status_bar0 : callback,
                            flags, areas, nareas, fd, offset);
}

/* The producer publishes the word before invoking the same untyped vector-0
 * callback. The lock only makes this bounded fixture deterministic; no
 * concurrency conclusion follows. */
static void publish(Dev *d, bool stamp, uint32_t bit)
{
    bool is_intx;
    if (stamp) intx_shadow_publish_stamp(shadow, bit);
    else intx_shadow_publish_display(shadow, bit);
    pthread_mutex_lock(&d->lock);
    (void)pvg_irq_line_raise(&d->line, 0, &is_intx);
    pthread_mutex_unlock(&d->lock);
}

static Dev *contract_start(const char *dir, const char *name, int *efd)
{
    Dev *d;
    shadow = intx_shadow_create();
    d = start_dev(PVG_IRQ_MODE_INTX, dir, name);
    *efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    check(*efd >= 0 && TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, *efd) == 0,
          "%s attaches a real vfio-user INTx eventfd", name);
    return d;
}
static void contract_stop(Dev *d, int efd)
{
    close(efd);
    stop_dev(d);
    intx_shadow_destroy(shadow);
    shadow = NULL;
}

typedef struct QemuClient {
    int efd;
    bool pending;
} QemuClient;

/* A delivered eventfd makes the client pending. Scheduling this callback is
 * explicit in the test; no actual QEMU or guest-controller timing is implied. */
static uint64_t qemu_receive(QemuClient *client)
{
    uint64_t n = take(client->efd);
    if (n) client->pending = true;
    return n;
}

/* QEMU sends EOI after a successful BAR access only while pending. Model its
 * eventfd handler immediately after UNMASK when it has a new assertion. */
static uint64_t qemu_eoi(QemuClient *client)
{
    if (!client->pending) return 0;
    client->pending = false;
    if (UNMASK() != 0) { perror("client: EOI"); exit(2); }
    return qemu_receive(client);
}

static void first_bar_eoi(const char *dir)
{
    int fd;
    Dev *d = contract_start(dir, "first-bar-eoi.sock", &fd);
    QemuClient client = { .efd = fd };
    publish(d, true, 1);
    check(qemu_receive(&client) == 1, "E1 stamp publication asserts once");
    check(rd(0, PVG_INTX_ACK_DISPLAY_IRQ, 4) == 0, "E2 unrelated DISPLAY read clears no stamp");
    check(qemu_eoi(&client) == 1, "E3 first-BAR EOI reasserts the unread stamp level");
    check(rd(0, PVG_INTX_ACK_EVENT_STAMPS, 4) == 1, "E4 the original stamp remained pending");
    check(qemu_eoi(&client) == 0, "E5 after consuming that stamp, EOI has no further assertion");
    contract_stop(d, fd);
}

static void paired_source(const char *dir, bool second_is_stamp)
{
    int fd;
    const char *name = second_is_stamp ? "pair-stamp.sock" : "pair-display.sock";
    Dev *d = contract_start(dir, name, &fd);
    QemuClient client = { .efd = fd };
    publish(d, true, 1);
    check(qemu_receive(&client) == 1, "%s first generic raise asserts", name);
    check(rd(0, PVG_INTX_ACK_EVENT_STAMPS, 4) == 1, "%s first stamp read clears it", name);
    check(qemu_eoi(&client) == 0, "%s first consumed stamp has no pending level", name);
    publish(d, second_is_stamp, 2);
    check(qemu_receive(&client) == 1, "%s second generic raise asserts", name);
    check(rd(0, PVG_INTX_ACK_DISPLAY_IRQ, 4) == (second_is_stamp ? 0u : 2u),
          "%s display read observes only its own word", name);
    check(qemu_eoi(&client) == (second_is_stamp ? 1u : 0u),
          "%s post-read EOI reflects whether the second stamp is unread", name);
    check(rd(0, PVG_INTX_ACK_EVENT_STAMPS, 4) == (second_is_stamp ? 2u : 0u),
          "%s remaining stamp word has the reference value", name);
    check(qemu_eoi(&client) == 0, "%s after all causes are consumed no storm occurs", name);
    contract_stop(d, fd);
}

/* Both branches present the same callback sequence AND the same returned
 * DISPLAY word: an older display bit is already pending in both. The second
 * generic raise is either a new stamp or another display publication. */
static void same_read_value(const char *dir, bool second_is_stamp)
{
    int fd;
    const char *name = second_is_stamp ? "same-stamp.sock" : "same-display.sock";
    Dev *d = contract_start(dir, name, &fd);
    QemuClient client = { .efd = fd };
    publish(d, false, 1);
    check(qemu_receive(&client) == 1, "%s existing display asserts", name);
    publish(d, true, 1);
    check(qemu_receive(&client) == 0, "%s stamp coalesces while masked", name);
    check(rd(0, PVG_INTX_ACK_EVENT_STAMPS, 4) == 1, "%s first stamp read returns 1", name);
    check(qemu_eoi(&client) == 1, "%s EOI reasserts the old unread display", name);
    publish(d, second_is_stamp, second_is_stamp ? 2u : 1u);
    (void)qemu_receive(&client);
    check(client.pending, "%s QEMU has a pending interrupt before display read", name);
    check(rd(0, PVG_INTX_ACK_DISPLAY_IRQ, 4) == 1, "%s display read returns the same 1", name);
    check(qemu_eoi(&client) == (second_is_stamp ? 1u : 0u),
          "%s identical returned display value cannot hide an unread stamp", name);
    check(rd(0, PVG_INTX_ACK_EVENT_STAMPS, 4) == (second_is_stamp ? 2u : 0u),
          "%s final stamp word identifies the hidden difference", name);
    check(qemu_eoi(&client) == 0, "%s fully consumed sources do not storm", name);
    contract_stop(d, fd);
}

int main(void)
{
    char dir[] = "/tmp/pvg-intx-status.XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    first_bar_eoi(dir);
    paired_source(dir, false);
    paired_source(dir, true);
    same_read_value(dir, false);
    same_read_value(dir, true);
    rmdir(dir);
    printf("pvg_intx_status_transport_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
