/* Test-only linker observation of the production host logger's lifecycle.
 * This does not replace a sink, change return values, or touch plugin reload. */
#include "../../qdp-host-async.h"
#include <stdlib.h>
#include <unistd.h>

static void mark(char event)
{
    const char *value = getenv("QDEV_HOST_TEST_TRACE_FD");
    if (value) (void)write(atoi(value), &event, 1);
}

int __real_qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *, void **);
int __wrap_qdp_host_async_bootstrap_v1(qdp_host_sink_status_v1 *status, void **logger)
{
    mark('B');
    return __real_qdp_host_async_bootstrap_v1(status, logger);
}

int __real_qdp_host_async_activate_v1(void *, int, qdp_host_async_sink_write_v1, void *);
int __wrap_qdp_host_async_activate_v1(void *logger, int fd,
                                      qdp_host_async_sink_write_v1 write_once, void *cookie)
{
    mark('A');
    return __real_qdp_host_async_activate_v1(logger, fd, write_once, cookie);
}

int __real_qdp_host_async_submit_v1(void *, const qdp_host_async_record_v1 *);
int __wrap_qdp_host_async_submit_v1(void *logger, const qdp_host_async_record_v1 *record)
{
    mark('L');
    return __real_qdp_host_async_submit_v1(logger, record);
}

int __real_qdp_host_async_drain_v1(void *, unsigned);
int __wrap_qdp_host_async_drain_v1(void *logger, unsigned timeout_ms)
{
    mark(timeout_ms <= 200 ? 'D' : '!');
    return __real_qdp_host_async_drain_v1(logger, timeout_ms);
}

int __real_qdp_host_async_preworker_flush_v1(void *, int);
int __wrap_qdp_host_async_preworker_flush_v1(void *logger, int fd)
{
    mark('F');
    return __real_qdp_host_async_preworker_flush_v1(logger, fd);
}
