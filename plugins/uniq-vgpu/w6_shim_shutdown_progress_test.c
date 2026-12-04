/* Owner shutdown-progress contract on the real shim logger. Only the regular
 * file sink is paused; no reload, guest, GPU, or replacement queue is used. */
#define main w6_shim_loss_fixture_main
#include "w6_shim_loss_units_test.c"
#undef main

static int shutdown_done;
static void *request_shutdown(void *unused)
{
    (void)unused;
    shim_logger_flush_shutdown();
    __atomic_store_n(&shutdown_done, 1, __ATOMIC_RELEASE);
    return NULL;
}
static bool inspect_output(const char *path, unsigned *summaries)
{
    char line[8192];
    FILE *f = fopen(path, "r");
    bool retained = false;
    *summaries = 0;
    if (!f) return false;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "core #7") && strstr(line, "retained-after-hint")) retained = true;
        if (strstr(line, "core #7") && strstr(line, "level=0") && strstr(line, "records_lost=")) ++*summaries;
    }
    fclose(f);
    return retained;
}
int main(void)
{
    char path[] = "/tmp/uvg-shutdown-progress-XXXXXX";
    qdp_host_ops host = { .size = sizeof(host) };
    ShimCore core = { .serial = 7, .services_open = true };
    ShimLogOwner *owner;
    pthread_t caller;
    int fd = mkstemp(path);
    unsigned summaries = 0;
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return 2;
    close(fd);
    sh.host_ops = &host;
    sh.set_up = true;
    sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 2, "hold-sink");
    bool entered = wait_flag(&sink_entered, 2000);
    check(entered, "the shim consumer reaches a blocked regular-file sink");
    if (!entered || pthread_create(&caller, NULL, request_shutdown, NULL)) return 2;
    bool promptly = wait_flag(&shutdown_done, 500);
    check(promptly, "shutdown summary request returns without waiting for sink recovery");
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "retained-after-hint");
    pthread_mutex_lock(&shim_logger.lock);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "force-one-drop");
    pthread_mutex_unlock(&shim_logger.lock);
    pthread_mutex_lock(&gate); release_sink = 1; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&gate);
    pthread_join(caller, NULL);
    bool after = false;
    for (unsigned i = 0; i < 3000; i++) {
        after = inspect_output(path, &summaries);
        if (after && summaries >= 1) break;
        usleep(1000);
    }
    check(after, "a retained producer can enqueue safely after the shutdown hint");
    check(summaries == 1, "one per-core/severity drop summary is emitted after recovery");
    shim_logger_abort_start();
    printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
    return failures ? 1 : 0;
}
