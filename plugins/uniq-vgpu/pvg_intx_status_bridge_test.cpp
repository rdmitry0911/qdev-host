/* Native reference-contract fixture: use QMetal's production ISR shadow value
 * semantics. A vfio-user client and the qdev-host IRQ state are exercised by
 * pvg_intx_status_transport_test.c; this is not GPU or guest evidence. */
#include "unified/qmu_isr_shadow.h"
#include <atomic>
#include <cstdint>

struct IntxShadowFixture {
    std::atomic<uint32_t> stamps{0}, display{0}, faulted{0};
    qmu::isr_shadow::Shadow shadow{stamps, display, faulted};
};

extern "C" void *intx_shadow_create(void) { return new IntxShadowFixture; }
extern "C" void intx_shadow_destroy(void *p) { delete static_cast<IntxShadowFixture *>(p); }
extern "C" void intx_shadow_publish_stamp(void *p, uint32_t bits)
{ static_cast<IntxShadowFixture *>(p)->shadow.publish_stamps(bits); }
extern "C" void intx_shadow_publish_display(void *p, uint32_t bits)
{ static_cast<IntxShadowFixture *>(p)->shadow.publish_display(bits); }
extern "C" uint32_t intx_shadow_take_stamp(void *p)
{ return static_cast<IntxShadowFixture *>(p)->shadow.take_stamps(); }
extern "C" uint32_t intx_shadow_take_display(void *p)
{ return static_cast<IntxShadowFixture *>(p)->shadow.take_display(); }
