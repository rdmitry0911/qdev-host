/* pvg-admit.cpp - see pvg-admit.h (rework of audit decision 20261219T135556Z finding 1, lane L157).
 * SPDX-License-Identifier: LicenseRef-osxpve-binary */
#include "pvg-admit.h"

extern "C" qmu_session_work *pvg_admit_root_work(qmu_session_work *(*acquire)(qmu_session *), qmu_session *s,
                                                 int *escaped) noexcept
{
    if (escaped) {
        *escaped = 0;
    }
    if (!acquire || !s) {
        return nullptr;
    }
    try {
        return acquire(s);
    } catch (...) {
        /* nothing admitted (pvg-admit.h); the caller answers its refusal */
        if (escaped) {
            *escaped = 1;
        }
        return nullptr;
    }
}
