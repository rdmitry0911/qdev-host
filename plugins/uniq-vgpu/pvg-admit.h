/* pvg-admit.h - a root host-work admission that never throws into C (rework of audit decision 20261219T135556Z
 * finding 1, lane L157; D-MIRROR-PANEL-FREEZE B2).
 *
 * QMetal's qmu_session_acquire_host_work is C++ behind a C declaration and can throw: it allocates its Work
 * (std::make_unique) and takes the accepted-Work std::mutex (QMetal main 2dc06d46f src/unified/qmu_session.cpp
 * 3040-3050).  The scaler listener thread (pvg-scaler.c) is C with no handler above it, so an exception there would
 * end qdev-host with no answer and no gate cleanup.  pvg_admit_root_work is the C-ABI boundary: it calls `acquire`
 * inside a catch-all and turns an exception into "nothing admitted".  QMetal admits nothing when its acquire throws
 * (the allocation or the lock come before the owner count is raised, qmu_admit_host_work_root_locked), so NULL is
 * the whole outcome: no Work to release.
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#ifndef PVG_ADMIT_H
#define PVG_ADMIT_H

#ifdef __cplusplus
#define PVG_ADMIT_NOEXCEPT noexcept
extern "C" {
#else
#define PVG_ADMIT_NOEXCEPT
#endif

typedef struct qmu_session qmu_session;
typedef struct qmu_session_work qmu_session_work;

/* acquire(s) (the bound instance's qmu_session_acquire_host_work); its result, or NULL when it threw (*escaped = 1)
 * or refused (*escaped = 0).  NULL acquire or s: NULL, *escaped = 0.  Never throws.  escaped may be NULL. */
qmu_session_work *pvg_admit_root_work(qmu_session_work *(*acquire)(qmu_session *), qmu_session *s,
                                      int *escaped) PVG_ADMIT_NOEXCEPT;

#ifdef __cplusplus
}
#endif

#endif /* PVG_ADMIT_H */
