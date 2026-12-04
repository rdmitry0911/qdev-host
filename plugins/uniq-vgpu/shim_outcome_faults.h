/* Native test-only result corruption, never built into the release shim. */
#ifndef UVG_SHIM_OUTCOME_FAULTS_H
#define UVG_SHIM_OUTCOME_FAULTS_H
static void shim_test_corrupt_outcome(qdp_reload_outcome_v1 *result)
{
    if (shim_test_fault("shim_result_missing")) memset(result, 0, sizeof(*result));
    else if (shim_test_fault("shim_result_malformed")) result->outcome = UINT32_MAX;
    else if (shim_test_fault("shim_result_wrong_id")) result->request_id++;
}
#define SHIM_TEST_CORRUPT_RESULT(result) shim_test_corrupt_outcome(result)
#endif
