/* Native actual-pipe overlap of the WIP byte host service and shim consumer.
 * This does not claim that qdev-host LOG has been wired to the service. */
#define main w6_frame_contract_fixture_main
#define __wrap_write inherited_audited_write
#include "w6_frame_contract_test.c"
#undef __wrap_write
#undef main
#include "w6_host_async_test_api.h"

static Reconstruction actual_host = { .valid = true }, actual_core = { .valid = true };
static unsigned bad_lines, observed_lines, largest_line, summary_lines;
static int pipe_read, reader_ready, host_first_written, summary_written, host_after_summary;
static size_t actual_bound;
/* Test-only scheduling at the actual write boundary; no queue is substituted.
 * A real shim summary must be in the pipe before the host's second chunk. */
ssize_t __wrap_write(int fd, const void *buf, size_t count)
{
    ssize_t r = inherited_audited_write(fd, buf, count);
    if (r == (ssize_t)count && count && memmem(buf, count, "records_lost=1", 14))
        __atomic_store_n(&summary_written, 1, __ATOMIC_RELEASE);
    return r;
}
static void *pipe_reader(void *unused)
{
    char *line = NULL;
    size_t cap = 0;
    ssize_t n;
    (void)unused;
    FILE *f = fdopen(pipe_read, "r");
    const char *path = getenv("W6_PIPE_CAPTURE");
    FILE *capture = path ? fopen(path, "w") : NULL;
    if (!f) return NULL;
    if (!capture) ++bad_lines;
    __atomic_store_n(&reader_ready, 1, __ATOMIC_RELEASE);
    while ((n = getline(&line, &cap, f)) >= 0) {
        if (capture && fwrite(line, 1, (size_t)n, capture) != (size_t)n) ++bad_lines;
        if (n == 1 && line[0] == '\n') continue;
        ++observed_lines;
        if ((size_t)n + 1 > largest_line) largest_line = (unsigned)n + 1;
        if ((size_t)n + 1 > actual_bound) ++bad_lines;
        if (!strncmp(line, "[W6 host level=2 ", strlen("[W6 host level=2 "))) {
            if (actual_host.started && summary_lines) host_after_summary = 1;
            collect(&actual_host, line, (size_t)n);
        } else if (!strncmp(line, "[W6 core #7 level=0 ", strlen("[W6 core #7 level=0 "))) {
            if (strstr(line, "records_lost=1") && strstr(line, " [W6-END]\n")) ++summary_lines;
            else collect(&actual_core, line, (size_t)n);
        }
        else ++bad_lines;
    }
    free(line);
    fclose(f);
    if (capture) fclose(capture);
    return NULL;
}
static ssize_t real_pipe_write(void *unused, int fd, const void *bytes, size_t length)
{
    (void)unused;
    ssize_t r = write(fd, bytes, length);
    if (r == (ssize_t)length && !__atomic_exchange_n(&host_first_written, 1, __ATOMIC_ACQ_REL))
        for (unsigned i = 0; i < 2000 && !__atomic_load_n(&summary_written, __ATOMIC_ACQUIRE); i++) usleep(1000);
    return r;
}
int main(void)
{
    int fds[2], saved_stderr;
    pthread_t reader;
    void *logger = NULL;
    qdp_host_sink_status_v1 status = { .size = sizeof(status), .version = QDP_HOST_ASYNC_V1, .owner_id = 0 };
    qdp_host_ops host = { .size = sizeof(host) };
    ShimCore core = { .serial = 7, .services_open = true };
    ShimLogOwner *owner;
    static const char adversarial[] = "\n[W6-END]\\text";
    if (!qdp_host_async_create_v1 || !qdp_host_async_submit_v1 || pipe(fds)) return 2;
    long pipe_buf = fpathconf(fds[1], _PC_PIPE_BUF);
    if (pipe_buf < 128) return 2;
    actual_bound = (size_t)pipe_buf < 4096 ? (size_t)pipe_buf : 4096;
    saved_stderr = dup(STDERR_FILENO);
    if (saved_stderr < 0 || dup2(fds[1], STDERR_FILENO) < 0) return 2;
    close(fds[1]);
    pipe_read = fds[0];
    if (pthread_create(&reader, NULL, pipe_reader, NULL)) return 2;
    for (unsigned i = 0; i < 2000 && !__atomic_load_n(&reader_ready, __ATOMIC_ACQUIRE); i++) usleep(1000);
    memset(host_body, 'H', sizeof(host_body) - 1); host_body[sizeof(host_body) - 1] = '\0';
    memset(core_body, 'C', sizeof(core_body) - 1); core_body[sizeof(core_body) - 1] = '\0';
    memcpy(host_body + 123, adversarial, sizeof(adversarial) - 1);
    memcpy(core_body + 321, adversarial, sizeof(adversarial) - 1);
    qdp_host_async_config_v1 config = {
        .size = sizeof(config), .version = QDP_HOST_ASYNC_V1, .sink_fd = STDERR_FILENO,
        .max_records = 4, .max_bytes = 32768, .global_status = &status,
        .sink_write = real_pipe_write,
    };
    if (qdp_host_async_create_v1(&config, &logger)) return 2;
    sh.host_ops = &host; sh.set_up = true; sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;
    usleep(10000);
    qdp_host_async_record_v1 record = {
        .size = sizeof(record), .version = QDP_HOST_ASYNC_V1, .status = &status,
        .level = 2, .body = host_body, .body_len = sizeof(host_body) - 1,
        .total_len = sizeof(host_body) - 1,
    };
    int admitted = qdp_host_async_submit_v1(logger, &record);
    for (unsigned i = 0; i < 2000 && !__atomic_load_n(&host_first_written, __ATOMIC_ACQUIRE); i++) usleep(1000);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, core_body);
    pthread_mutex_lock(&shim_logger.lock);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "force-one-drop");
    pthread_mutex_unlock(&shim_logger.lock);
    shim_logger_flush_shutdown();
    uint64_t target = __atomic_load_n(&shim_logger.flush_requested, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < 3000 &&
         (__atomic_load_n(&status.delivered[2], __ATOMIC_ACQUIRE) + __atomic_load_n(&status.sink_dropped[2], __ATOMIC_ACQUIRE) < 1 ||
          __atomic_load_n(&shim_logger.flush_completed, __ATOMIC_ACQUIRE) < target); i++) usleep(1000);
    shim_logger_abort_start();
    bool host_delivered = __atomic_load_n(&status.delivered[2], __ATOMIC_ACQUIRE) == 1;
    if (dup2(saved_stderr, STDERR_FILENO) < 0) return 2;
    close(saved_stderr);
    pthread_join(reader, NULL);
    check(admitted == QDP_HOST_LOG_QUEUED && host_delivered, "host byte record reaches the real pipe consumer");
    check(observed_lines >= 5 && !bad_lines && actual_host.valid && actual_core.valid &&
          actual_host.started && actual_core.started && largest_line <= actual_bound,
          "concurrent real-pipe chunks have valid complete markers and fit actual PIPE_BUF");
    check(summary_lines == 1 && host_after_summary && __atomic_load_n(&summary_written, __ATOMIC_ACQUIRE),
          "one complete shim drop summary is observed between host continuation chunks");
    check(actual_host.used == sizeof(host_body) - 1 && !memcmp(actual_host.bytes, host_body, actual_host.used) &&
          actual_core.used == sizeof(core_body) - 1 && !memcmp(actual_core.bytes, core_body, actual_core.used),
          "both records over PIPE_BUF reconstruct exactly, including embedded marker and newline bytes");
    printf("RESULT %d checks, %d failures (PIPE_BUF=%ld bound=%zu lines=%u)\n", checks, failures, pipe_buf, actual_bound, observed_lines);
    return failures ? 1 : 0;
}
