/* Native reference-contract fixture: use QMetal's production ISR shadow value
 * semantics. A vfio-user client and the qdev-host IRQ state are exercised by
 * pvg_intx_status_transport_test.c; this is not GPU or guest evidence. */
#include "unified/qmu_isr_shadow.h"
#include <atomic>
#include <cstdint>
#include <string>

struct IntxShadowFixture {
    std::atomic<uint32_t> stamps{0}, display{0}, faulted{0};
    qmu::isr_shadow::Shadow shadow{stamps, display, faulted};
    alignas(4096) avgl_isr_shadow_page page{};
    unsigned maps = 0, unmaps = 0;
    int last_unmap_dirty = -1;
    bool unmapped_same_page = false;

    static void *map(void *ctx, uint64_t gpa, size_t size, int writable)
    {
        auto *f = static_cast<IntxShadowFixture *>(ctx);
        if (gpa != 0x1234000u || size != AVGL_ISR_SHADOW_PAGE_BYTES || !writable) return nullptr;
        ++f->maps;
        return &f->page;
    }
    static void unmap(void *ctx, void *hva, size_t size, int dirty)
    {
        auto *f = static_cast<IntxShadowFixture *>(ctx);
        ++f->unmaps;
        f->last_unmap_dirty = dirty;
        f->unmapped_same_page = hva == &f->page && size == AVGL_ISR_SHADOW_PAGE_BYTES;
    }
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
extern "C" int intx_shadow_serve_page(void *p)
{
    auto *f = static_cast<IntxShadowFixture *>(p);
    f->page.magic = AVGL_ISR_SHADOW_MAGIC;
    f->shadow.set_offered(true);
    qmu::isr_shadow::Mapper mapper{&IntxShadowFixture::map, &IntxShadowFixture::unmap, f};
    std::string why;
    return f->shadow.register_page(0x1234u, mapper, &why) ? 1 : 0;
}
extern "C" int intx_shadow_guest_take_stamp(void *p, uint32_t *out)
{
    auto *f = static_cast<IntxShadowFixture *>(p);
    return avgl_isr_shadow_guest_read(&f->page, AVGL_ISR_REG_EVENT_STAMPS, out);
}
extern "C" uint32_t intx_shadow_page_stamp(void *p)
{ return __atomic_load_n(&static_cast<IntxShadowFixture *>(p)->page.event_stamps, __ATOMIC_SEQ_CST); }
extern "C" int intx_shadow_page_served(void *p)
{ return avgl_isr_shadow_is_served(&static_cast<IntxShadowFixture *>(p)->page); }
extern "C" int intx_shadow_stop_live(void *p, uint32_t *moved)
{ return static_cast<IntxShadowFixture *>(p)->shadow.stop(true, moved) ? 1 : 0; }
extern "C" int intx_shadow_unmap_was_once_dirty_same_page(void *p)
{
    auto *f = static_cast<IntxShadowFixture *>(p);
    return f->maps == 1 && f->unmaps == 1 && f->last_unmap_dirty == 1 && f->unmapped_same_page;
}
