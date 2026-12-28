/* pvg_scaler_test P-14 (rework of audit decision 20261219T135556Z finding 1, lane L157): a root host-work acquire that
 * throws, as QMetal's qmu_session_acquire_host_work can.  Origin of the behaviour: QMetal main 2dc06d46f
 * src/unified/qmu_session.cpp 3040-3050 (the acquire allocates its Work with std::make_unique and takes the
 * accepted-Work std::mutex; its QMU_TEST_ACCESS work_admission site throws std::bad_alloc before the allocation, as
 * the allocation would).  Boundary double, explicit in scope: it is put in the bound vtable's
 * session_acquire_host_work slot by the test; it is not libmlapi and admits nothing.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#include <new>

extern "C" {
typedef struct qmu_session qmu_session;
typedef struct qmu_session_work qmu_session_work;

unsigned stub_throw_acquire_calls;

qmu_session_work *stub_throw_acquire(qmu_session *s)
{
    (void)s;
    __atomic_add_fetch(&stub_throw_acquire_calls, 1, __ATOMIC_SEQ_CST);
    throw std::bad_alloc();
}
}
