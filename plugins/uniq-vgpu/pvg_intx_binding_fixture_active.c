/* Loader-only doubles. None of these fake QMetal functions is invoked. */
extern int qmac_intx_fixture_dependency(void);
int qmac_intx_force_dependency(void) { return qmac_intx_fixture_dependency(); }
#define STUB(name) void name(void) {}
STUB(qmu_create_extended)
STUB(qmu_destroy)
STUB(qmu_set_debug_level)
STUB(qmu_log_set_callback)
STUB(qmu_log_category_name)
STUB(qmu_log_level_name)
STUB(qmu_mmio_read)
STUB(qmu_mmio_write)
STUB(qmu_session_quiesce_host_callback_producers_deferred)
STUB(qmu_session_rethrow_quiesce)
STUB(qmu_session_finish_retirement_for_exit)
STUB(qmu_session_get_vulkan)
STUB(qmu_session_acquire_host_work)
STUB(qmu_session_current_host_work)
STUB(qmu_session_invoke_host_work)
STUB(qmu_session_release_host_work)
STUB(qmu_session_retain_host_work)
STUB(qmu_iosfc_present_tick)
STUB(qmu_display_copy_selected_current_target)
STUB(qmu_display_publish_mode_target)
STUB(qmu_display_target_release)
STUB(qmu_get_display_cursor_position)
STUB(qmu_owned_display_frame_release)
STUB(qmu_vk_consume_current_frame_signal)
STUB(qmu_vk_encode_submit_owned_display_frame)
STUB(qmu_vk_prepare_owned_display_frame)
#ifdef QMAC_FIXTURE_OWN_GETTER
/* The direct-provider control defines the same name as its dependency. */
void *qmu_get_private_guest_ram_region_v1(void) { return 0; }
#endif
