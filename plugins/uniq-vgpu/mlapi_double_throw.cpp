/*
 * mlapi_double_throw.cpp - TEST ONLY: the C++ half of the libmlapi double (mlapi_double.c).  QMetal's
 * qmu_session_rethrow_quiesce rethrows the exact C++ exception a callback producer escaped with
 * (include/qmu/qmetal_unified.h at ec9e59932); this double throws one stored by the quiesce_throw fault, so a test can
 * see that a core lets that exact exception propagate instead of continuing into teardown.  Boundary double only.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <cstdint>

struct qmu_session;
struct OriginalEscape {
    int value;
};

static bool escape_pending;

extern "C" __attribute__((visibility("default"))) void qmu_double_arm_escape(void)
{
    escape_pending = true;
}

extern "C" __attribute__((visibility("default"))) void qmu_session_rethrow_quiesce(qmu_session *)
{
    if (escape_pending) {
        escape_pending = false;
        throw OriginalEscape{0x51420};
    }
}
