/* D-MIRROR-PANEL-FREEZE B2 scaler fixture (pvg_scaler_test.c): linked into a stand-in libmlapi beside stub_a64v_lib.c
 * (every mandatory qmu_* export present, so the production pvg_qmu_vt_bind binds it), it adds the optional
 * qmu_scaler_execute_v1 export of QMetal include/qmu/qmu_scaler.h (lane L158 B2) as a recorder: each call is counted
 * and its arguments (the TSD's bytes included) are kept; it answers stub_scaler_status.  A boundary double, explicit in
 * scope: no Session, no Vulkan, no guest, no transform.  This is not libmlapi and not E2E evidence.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct qmu_session qmu_session;

unsigned stub_scaler_calls;
const qmu_session *stub_scaler_session;
uint32_t stub_scaler_src, stub_scaler_dst;
uint8_t stub_scaler_tsd[0x1b0];
size_t stub_scaler_tsd_size;
int32_t stub_scaler_status;

int32_t qmu_scaler_execute_v1(qmu_session *s, uint32_t src_mapping_id, uint32_t dst_mapping_id, const void *tsd,
                              size_t tsd_size)
{
    stub_scaler_calls++;
    stub_scaler_session = s;
    stub_scaler_src = src_mapping_id;
    stub_scaler_dst = dst_mapping_id;
    stub_scaler_tsd_size = tsd_size;
    memset(stub_scaler_tsd, 0, sizeof stub_scaler_tsd);
    if (tsd) {
        memcpy(stub_scaler_tsd, tsd, tsd_size < sizeof stub_scaler_tsd ? tsd_size : sizeof stub_scaler_tsd);
    }
    return stub_scaler_status;
}
