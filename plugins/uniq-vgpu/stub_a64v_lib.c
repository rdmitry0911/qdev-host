/* ARM64-G2 successor guard fixture (pvg_a64v_guard_test.c): a stand-in libmlapi that pvg_qmu_vt_bind binds (every
 * mandatory qmu_* export present) and that pvg_reload_preload can load (SONAME libmlapi.so, see the Makefile rule).
 * A boundary double, explicit in scope: no Session, no Vulkan, no guest; only the exports the reload guard reads
 * behave, every other export is an unused no-op.  This is not libmlapi and not E2E evidence.
 *
 * Build variants (-D):
 *   STUB_A64V_QUERY  0 no qmu_a64_verdict_query export (a predecessor older than ARM64-G2)
 *                    1 query reports the verdict page armed   (gpa 0x144914000, 256 slots: the VM 102 run-1 values)
 *                    2 query reports not armed
 *                    3 query fails (QMU_ERROR)
 *   STUB_A64V_ABI    absent: no qmu_a64_verdict_abi export (an unsupported successor, e.g. QMetal main 4856ee9c8)
 *                    N: qmu_a64_verdict_abi() returns N
 *   STUB_SUSPEND     1: qmu_session_will_suspend (counted in stub_will_suspend_calls, then refused with 1 so the reload
 *                    stops there with nothing torn down), qmu_session_finish_suspend and qmu_suspend_state_free exported.
 * The QMetal API the guard binds (QMetal ARM64-G2 r2, include/qmu/qmetal_unified.h):
 *   uint32_t   qmu_a64_verdict_abi(void);
 *   qmu_status qmu_a64_verdict_query(qmu_session *s, uint32_t *armed, uint64_t *gpa, uint32_t *slots);
 */
#include <stddef.h>
#include <stdint.h>

#define STUB_NOOP(name) void name(void) {}
STUB_NOOP(qmu_create_extended)
STUB_NOOP(qmu_destroy)
STUB_NOOP(qmu_set_debug_level)
STUB_NOOP(qmu_log_set_callback)
STUB_NOOP(qmu_log_category_name)
STUB_NOOP(qmu_log_level_name)
STUB_NOOP(qmu_mmio_read)
STUB_NOOP(qmu_mmio_write)
/* The first Session call of the reload's teardown (pvg_stop_phase_reversible): counted, then refused (QMU_ERROR) so
 * a reload that got this far stops there (-EIO) instead of running the rest of the teardown on a stand-in. */
unsigned stub_teardown_calls;
int qmu_session_quiesce_host_callback_producers_deferred(void *s)
{
    (void)s;
    stub_teardown_calls++;
    return 1;
}
STUB_NOOP(qmu_session_rethrow_quiesce)
STUB_NOOP(qmu_session_finish_retirement_for_exit)
STUB_NOOP(qmu_session_get_vulkan)
STUB_NOOP(qmu_session_acquire_host_work)
STUB_NOOP(qmu_session_current_host_work)
STUB_NOOP(qmu_session_invoke_host_work)
STUB_NOOP(qmu_session_release_host_work)
STUB_NOOP(qmu_session_retain_host_work)
STUB_NOOP(qmu_iosfc_present_tick)
STUB_NOOP(qmu_display_copy_selected_current_target)
STUB_NOOP(qmu_display_publish_mode_target)
STUB_NOOP(qmu_display_target_release)
STUB_NOOP(qmu_get_display_cursor_position)
STUB_NOOP(qmu_owned_display_frame_release)
STUB_NOOP(qmu_vk_consume_current_frame_signal)
STUB_NOOP(qmu_vk_encode_submit_owned_display_frame)
STUB_NOOP(qmu_vk_prepare_owned_display_frame)

/* How often the reload asked this instance's query (the guard's read is visible to the test). */
unsigned stub_a64v_query_calls;
unsigned stub_will_suspend_calls;

#if defined(STUB_A64V_QUERY) && STUB_A64V_QUERY != 0
int qmu_a64_verdict_query(void *s, uint32_t *armed, uint64_t *gpa, uint32_t *slots)
{
    stub_a64v_query_calls++;
    if (!s || !armed) {
        return 1; /* QMU_ERROR */
    }
#if STUB_A64V_QUERY == 3
    return 1; /* QMU_ERROR */
#else
    *armed = STUB_A64V_QUERY == 1 ? 1u : 0u;
    if (gpa) {
        *gpa = STUB_A64V_QUERY == 1 ? 0x144914000ull : 0;
    }
    if (slots) {
        *slots = STUB_A64V_QUERY == 1 ? 256u : 0u;
    }
    return 0; /* QMU_OK */
#endif
}
#endif

#ifdef STUB_A64V_ABI
uint32_t qmu_a64_verdict_abi(void)
{
    return STUB_A64V_ABI;
}
#endif

#if defined(STUB_SUSPEND) && STUB_SUSPEND
int qmu_session_will_suspend(void *s)
{
    (void)s;
    stub_will_suspend_calls++;
    return 1; /* refused before anything changes: the reload stops with the Session intact */
}
int qmu_session_finish_suspend(void *s, void **blob, size_t *length)
{
    (void)s;
    if (blob) {
        *blob = NULL;
    }
    if (length) {
        *length = 0;
    }
    return 1;
}
void qmu_suspend_state_free(void *blob)
{
    (void)blob;
}
#endif
