/* Test-only linker observation of which thread asks the production host logger for the bounded admission wait
 * (D9 R3, audit HOLD 20261208T115947Z finding 1).  It does not change the record or the return value.  For every
 * submit it writes one byte to QDEV_HOST_TEST_ADMIT_FD: 'M' / 'm' a record from the main thread flagged
 * QDP_HOST_LOG_ADMIT_WAIT / not, 'P' / 'p' the same from any other thread (a plugin's, libvfio-user's callback on it). */
#define _GNU_SOURCE
#include "../../qdp-host-async.h"
#include <stdlib.h>
#include <unistd.h>

int __real_qdp_host_async_submit_v1(void *, const qdp_host_async_record_v1 *);
int __wrap_qdp_host_async_submit_v1(void *logger, const qdp_host_async_record_v1 *record)
{
    const char *value = getenv("QDEV_HOST_TEST_ADMIT_FD");
    if (value && record) {
        int main_thread = gettid() == getpid();
        char event = record->flags == QDP_HOST_LOG_ADMIT_WAIT ? (main_thread ? 'M' : 'P') : (main_thread ? 'm' : 'p');
        (void)write(atoi(value), &event, 1);
    }
    return __real_qdp_host_async_submit_v1(logger, record);
}
