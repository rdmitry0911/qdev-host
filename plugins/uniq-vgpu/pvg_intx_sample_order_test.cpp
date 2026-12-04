/* D-INTX-ACK-SOURCE-MERGE: deterministic source-order controls, not a VM.
 *
 * The existing QMetal Shadow (without a served page) publishes the word and
 * the existing pvg-intx state machine receives an untyped raise.  A test-owned
 * seq_cst load stands in for a prospective nonclearing peer; it is NOT that
 * peer, does not cover guest pages, and is never read by the state machine.
 * The IRQ mutex and the single BAR/UNMASK ingress order are modeled explicitly.
 *
 * Reference: macOS 26.2 -[PGDevice signalStamp:value:] at 7ffb14037b3f
 * publishes the bit before -[PGDevice interrupt].  The guest's earlier
 * EVENT_STAMPS read cleared that word before these interleavings start.
 */
extern "C" {
#include "pvg-intx.h"
}
#include "unified/qmu_isr_shadow.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <future>
#include <mutex>
#include <thread>

static int checks, failures;
static void check(bool result, const char *description)
{
    std::printf("%s: %s\n", result ? "PASS" : "FAIL", description);
    ++checks;
    failures += !result;
}

struct Fixture {
    std::atomic<uint32_t> stamps{0}, display{0}, faults{0};
    qmu::isr_shadow::Shadow shadow{stamps, display, faults};
    std::mutex irq_lock;
    PvgIntx line{};
};

/* A delivered stamp interrupt has been read and acknowledged, while the
 * client's original asserted INTx still awaits EOI. */
static void initial_interrupt(Fixture &f)
{
    pvg_intx_reset(&f.line);
    f.shadow.publish_stamps(1);
    check(pvg_intx_raise(&f.line), "initial stamp asserts and masks INTx");
    pvg_intx_ack(&f.line, PVG_INTX_ACK_GPU);  // production hook runs before take
    check(f.shadow.take_stamps() == 1, "earlier guest stamp read consumes bit 1");
    check(f.stamps.load(std::memory_order_seq_cst) == 0,
          "test-owned pre-lock status observation sees zero");
}

/* Producer publishes and completes its callback before the UNMASK takes the
 * IRQ lock.  No BAR ack can run in between on this modeled single ingress. */
static void callback_before_unmask()
{
    Fixture f;
    initial_interrupt(f);
    std::promise<void> callback_done;
    auto done = callback_done.get_future();
    bool immediate = true;
    std::thread producer([&] {
        f.shadow.publish_stamps(2);
        {
            std::lock_guard<std::mutex> lock(f.irq_lock);
            immediate = pvg_intx_raise(&f.line);
        }
        callback_done.set_value();
    });
    done.wait();
    bool signalled;
    {
        std::lock_guard<std::mutex> lock(f.irq_lock);
        signalled = pvg_intx_set_mask(&f.line, false);
    }
    producer.join();
    check(!immediate, "before: callback is held while original INTx is masked");
    check(signalled, "before: UNMASK reasserts the later unacknowledged raise");
    pvg_intx_ack(&f.line, PVG_INTX_ACK_GPU);
    check(f.shadow.take_stamps() == 2, "before: new stamp remains independently readable");
    check(!pvg_intx_set_mask(&f.line, false), "before: consumed stamp does not reassert again");
}

/* Producer publishes before UNMASK, but its callback runs only after UNMASK
 * has released the IRQ lock. */
static void callback_after_unmask()
{
    Fixture f;
    initial_interrupt(f);
    std::promise<void> published, release_callback;
    auto ready = published.get_future();
    auto release = release_callback.get_future();
    bool immediate = false;
    std::thread producer([&] {
        f.shadow.publish_stamps(2);
        published.set_value();
        release.wait();
        std::lock_guard<std::mutex> lock(f.irq_lock);
        immediate = pvg_intx_raise(&f.line);
    });
    ready.wait();
    bool signalled;
    {
        std::lock_guard<std::mutex> lock(f.irq_lock);
        signalled = pvg_intx_set_mask(&f.line, false);
    }
    release_callback.set_value();
    producer.join();
    check(!signalled, "after: UNMASK alone sees no new callback yet");
    check(immediate, "after: callback asserts the now-unmasked INTx");
    pvg_intx_ack(&f.line, PVG_INTX_ACK_GPU);
    check(f.shadow.take_stamps() == 2, "after: new stamp remains independently readable");
    check(!pvg_intx_set_mask(&f.line, false), "after: consumed stamp does not reassert again");
}

int main()
{
    callback_before_unmask();
    callback_after_unmask();
    std::printf("pvg_intx_sample_order_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
