/* Native owner-contract test for distinct shim loss units. The only double
 * pauses the consumer's regular-file sink, then forces one short write. */
#define _GNU_SOURCE
static void test_sink_pause(void);
#define QDP_STDERR_WRITE_TEST_HOOK() test_sink_pause()
#include "qdp-stderr.h"
static ssize_t injected_write_once(const void *bytes, size_t len);
#define qdp_stderr_write_once injected_write_once
#include "uvg-shim.c"
#undef qdp_stderr_write_once

static pthread_mutex_t gate = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static int sink_entered, release_sink, force_short, checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}
static void test_sink_pause(void)
{
    pthread_mutex_lock(&gate);
    __atomic_store_n(&sink_entered, 1, __ATOMIC_RELEASE);
    while (!release_sink) pthread_cond_wait(&cv, &gate);
    pthread_mutex_unlock(&gate);
}
static ssize_t injected_write_once(const void *bytes, size_t len)
{
    if (__atomic_exchange_n(&force_short, 0, __ATOMIC_ACQ_REL)) {
        size_t short_len = len > 20 ? 20 : len - 1;
        return write(STDERR_FILENO, bytes, short_len);
    }
    return qdp_stderr_write_once(bytes, len);
}
static bool wait_flag(int *p, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (__atomic_load_n(p, __ATOMIC_ACQUIRE)) return true;
        usleep(1000);
    }
    return false;
}
/* Field names here are a proposed observer encoding; the owner specifies the
 * distinct counts, not these textual names. */
static bool read_losses(const char *path, uint64_t *records, uint64_t *sink_records,
                        uint64_t *fragments, uint64_t *oversize, uint64_t *dropped)
{
    char line[8192];
    FILE *f = fopen(path, "r");
    bool found = false;
    if (!f) return false;
    while (fgets(line, sizeof(line), f)) {
        const char *a, *b, *c, *d, *e;
        if (!strstr(line, "core #7") || !strstr(line, "level=0")) continue;
        a = strstr(line, "records_lost="); b = strstr(line, "fragments_lost="); c = strstr(line, "oversize=");
        d = strstr(line, "dropped="); e = strstr(line, "sink_records_lost=");
        if (a && b && c && d) {
            *records = strtoull(a + 13, NULL, 10);
            *fragments = strtoull(b + 15, NULL, 10);
            *oversize = strtoull(c + 9, NULL, 10);
            *dropped = strtoull(d + 8, NULL, 10);
            *sink_records = e ? strtoull(e + 18, NULL, 10) : UINT64_MAX;
            found = true;
        }
    }
    fclose(f);
    return found;
}
int main(void)
{
    char path[] = "/tmp/uvg-loss-units-XXXXXX", large[16386];
    qdp_host_ops host = { .size = sizeof(host) };
    ShimCore core = { .serial = 7, .services_open = true };
    ShimLogOwner *owner;
    uint64_t records = 0, sink_records = 0, fragments = 0, oversize = 0, dropped = 0;
    bool entered, found = false;
    int fd = mkstemp(path);
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return 2;
    close(fd);
    memset(large, 'x', sizeof(large) - 1);
    large[sizeof(large) - 1] = '\0';
    sh.host_ops = &host;
    sh.set_up = true;
    sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;
    usleep(10000);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 2, "hold-sink");
    entered = wait_flag(&sink_entered, 2000);
    check(entered, "the production consumer reaches the held sink");
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, large); /* one kept-but-oversize record */
    pthread_mutex_lock(&shim_logger.lock);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "force-admission-drop");
    pthread_mutex_unlock(&shim_logger.lock);
    __atomic_store_n(&force_short, 1, __ATOMIC_RELEASE);
    pthread_mutex_lock(&gate); release_sink = 1; pthread_cond_broadcast(&cv); pthread_mutex_unlock(&gate);
    for (unsigned i = 0; i < 3000; i++) {
        if (read_losses(path, &records, &sink_records, &fragments, &oversize, &dropped)) { found = true; break; }
        usleep(1000);
    }
    check(found && records == 1, "summary separately counts one rejected queue record");
    check(found && oversize == 1, "summary separately counts the kept oversize record once");
    check(found && fragments >= 1, "summary separately counts failed/unwritten continuation chunks");
    check(found && sink_records == 1 && dropped == 2,
          "dropped records count one rejection and one failed sink record, not fragments or oversize events");
    shim_logger_flush_shutdown();
    shim_logger_abort_start();
    printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
    return failures ? 1 : 0;
}
