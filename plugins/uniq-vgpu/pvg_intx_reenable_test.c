/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Focused native INTx index disable/re-enable test.  This includes the existing
 * pvg_intx_test.c fixture to exercise production pvg-intx.c over the real
 * vendored libvfio-user and real eventfds, without a guest or GPU.
 *
 * Qualified reference: Linux VFIO UAPI (linux/vfio.h, SET_IRQS) disables an
 * interrupt index with DATA_NONE|TRIGGER,count=0 and enables it by attaching
 * an eventfd.  Linux 72116efd6307077546c93e0432a197876cedff70,
 * drivers/vfio/pci/vfio_pci_intrs.c, vfio_intx_enable/vfio_intx_disable,
 * allocates a fresh context and initializes its mask from virq_disabled, not
 * from the previous context's automask.  These cases assume guest virtual
 * INTx enabled, no explicit client MASK, and no outstanding source after the
 * dummy BAR ack.  The reference expectation is therefore a new assertion for
 * a later raise after full disable and enable.  QEMU's actual route/EOI and
 * physical source state are NOT exercised, so native guest reachability and
 * runtime causation remain open.
 *
 * The dummy BAR provides only an acknowledgement boundary: it returns zero
 * and does not model actual QMetal register bits or physical level state.
 */
#define main pvg_intx_existing_fixture_main
#include "pvg_intx_test.c"
#undef main

static uint64_t take_checked(int efd)
{
    uint64_t value;
    ssize_t n = read(efd, &value, sizeof(value));

    if (n == (ssize_t)sizeof(value)) {
        return value;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    fprintf(stderr, "eventfd read: %s (result %zd)\n", n < 0 ? strerror(errno) : "short read", n);
    exit(2);
}

static void run_reenable_case(const char *dir, const char *name,
                              bool observe_msi, bool send_unmask)
{
    Dev *d = start_dev(PVG_IRQ_MODE_AUTO, dir, name);
    int oldfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    int newfd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    int msifd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    bool intx = false;
    uint64_t count;

    if (oldfd < 0 || newfd < 0 || msifd < 0) {
        perror("eventfd");
        exit(2);
    }
    printf("== %s\n", name);
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, oldfd) == 0 &&
          vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "%s: enable initial INTx eventfd", name);
    dev_raise(d, &intx);
    check(intx && take_checked(oldfd) == 1, "%s: initial raise signals once", name);
    (void)rd(0, 0x1018, 4); /* fixture-only: prior source acknowledged before disable */
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, -1) == 0 &&
          vfu_irq_trigger_index(d->ctx) == -1,
          "%s: disable the entire INTx index", name);

    if (observe_msi) {
        check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, msifd) == 0,
              "%s: enable MSI", name);
        dev_raise(d, &intx); /* the observation that the B21/B22 fixture makes */
        check(!intx && take_checked(msifd) == 1,
              "%s: production line observes MSI before switch back", name);
        check(TRIGGER(VFIO_PCI_MSI_IRQ_INDEX, -1) == 0,
              "%s: disable MSI", name);
    }

    /* No plugin callback/read/raise observes the intervening -1 index here. */
    check(TRIGGER(VFIO_PCI_INTX_IRQ_INDEX, newfd) == 0 &&
          vfu_irq_trigger_index(d->ctx) == VFU_DEV_INTX_IRQ,
          "%s: re-enable INTx using a fresh eventfd", name);
    check(take_checked(newfd) == 0, "%s: fresh eventfd drained before next raise", name);
    if (send_unmask) {
        check(UNMASK() == 0 && take_checked(newfd) == 0,
              "%s: client UNMASK, no additional pending source", name);
    }
    dev_raise(d, &intx);
    count = take_checked(newfd);
    check(intx && count == 1,
          "%s: later new raise signals fresh eventfd (observed %llu)",
          name, (unsigned long long)count);
    close(oldfd);
    close(newfd);
    close(msifd);
    stop_dev(d);
}

int main(void)
{
    char dir[] = "/tmp/pvg-intx-reenable.XXXXXX";

    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 2;
    }
    run_reenable_case(dir, "msi-observed.sock", true, false);
    run_reenable_case(dir, "same-unmask.sock", false, true);
    run_reenable_case(dir, "same-no-unmask.sock", false, false);
    if (rmdir(dir) != 0) {
        perror("rmdir");
        return 2;
    }
    printf("pvg_intx_reenable_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
