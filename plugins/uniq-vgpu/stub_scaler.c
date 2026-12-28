/* D-MIRROR-PANEL-FREEZE B2 scaler fixture (pvg_scaler_test.c): linked into a stand-in libmlapi beside stub_a64v_lib.c
 * (every mandatory qmu_* export present, so the production pvg_qmu_vt_bind binds it), it adds the optional
 * qmu_scaler_execute_v1 export of QMetal include/qmu/qmu_scaler.h (lane L158 B2) as a recorder: each call is counted
 * and its arguments (the TSD's bytes included) are kept; it answers stub_scaler_status.  The slow executor (rework of
 * 20261219T110736Z finding 1): with stub_scaler_block_ms > 0 a call stays in execution (stub_scaler_in_call 1) until
 * stub_scaler_release is set or block_ms elapsed, as QMetal's wait for queue order and the fence does.  A boundary
 * double, explicit in scope: no Session, no Vulkan, no guest, no transform.  This is not libmlapi and not E2E evidence.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

typedef struct qmu_session qmu_session;

unsigned stub_scaler_calls;
const qmu_session *stub_scaler_session;
uint32_t stub_scaler_src, stub_scaler_dst;
uint8_t stub_scaler_tsd[0x1b0];
size_t stub_scaler_tsd_size;
int32_t stub_scaler_status;
int stub_scaler_block_ms;    /* > 0: each call stays in execution until released or this long */
int stub_scaler_release;     /* set by the test: the blocked call returns */
int stub_scaler_in_call;     /* 1 while a call is in execution */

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
    __atomic_store_n(&stub_scaler_in_call, 1, __ATOMIC_SEQ_CST);
    const int block = __atomic_load_n(&stub_scaler_block_ms, __ATOMIC_SEQ_CST);
    for (int waited = 0; block > 0 && waited < block && !__atomic_load_n(&stub_scaler_release, __ATOMIC_SEQ_CST);
         waited++) {
        const struct timespec ms = { 0, 1000000L };
        nanosleep(&ms, NULL);
    }
    const int32_t status = stub_scaler_status;
    __atomic_store_n(&stub_scaler_in_call, 0, __ATOMIC_SEQ_CST);
    return status;
}
