/* The query fixture uses QMetal's Session and status types. Its separate
 * translation unit leaves the unused generic exports in stub_a64v_lib.c. */
#include "qmu/qmetal_unified.h"

#if defined(STUB_A64V_QUERY) && STUB_A64V_QUERY != 0
extern unsigned stub_a64v_query_calls;

qmu_status qmu_a64_verdict_query(qmu_session *s, uint32_t *armed, uint64_t *gpa, uint32_t *slots);

qmu_status qmu_a64_verdict_query(qmu_session *s, uint32_t *armed, uint64_t *gpa, uint32_t *slots)
{
    stub_a64v_query_calls++;
    if (!s || !armed) {
        return QMU_ERROR;
    }
#if STUB_A64V_QUERY == 3
    return QMU_ERROR;
#else
    *armed = STUB_A64V_QUERY == 1 ? 1u : 0u;
    if (gpa) {
        *gpa = STUB_A64V_QUERY == 1 ? 0x144914000ull : 0;
    }
    if (slots) {
        *slots = STUB_A64V_QUERY == 1 ? 256u : 0u;
    }
    return QMU_OK;
#endif
}
#endif
