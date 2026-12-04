/* Native owner-contract test of the production shim logger with a blocked
 * host-callback boundary double. No guest, GPU, reload, or actual retained
 * module is involved. */
#define _GNU_SOURCE
static void test_log_gap(void);
static void test_sink_pause(void);
#define QDP_STDERR_LOG_TEST_HOOK() test_log_gap()
#define QDP_STDERR_WRITE_TEST_HOOK() test_sink_pause()
#include "qdp-stderr.h"
#ifdef QDP_TEST_SHARED_FILE_LOCK
/* Test-only candidate: demonstrate the dependency introduced by holding the
 * FILE lock around the production stderr sink's write. Never shipped. */
static bool test_locked_write(const char *text)
{
    bool ok;
    flockfile(stderr);
    ok = qdp_stderr_write(text);
    funlockfile(stderr);
    return ok;
}
#define qdp_stderr_write test_locked_write
#endif
#include "uvg-shim.c"

static pthread_mutex_t test_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t test_cond = PTHREAD_COND_INITIALIZER;
static bool test_block;
static int test_entered, host_calls, checks, failures;
static bool gap_enabled, gap_released;
static int gap_entered;
static bool sink_enabled, sink_released;
static int sink_entered;

static void test_sink_pause(void)
{
    if (!__atomic_load_n(&sink_enabled, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&test_lock);
    __atomic_store_n(&sink_entered, 1, __ATOMIC_RELEASE);
    while (!sink_released) pthread_cond_wait(&test_cond, &test_lock);
    pthread_mutex_unlock(&test_lock);
}

static void test_log_gap(void)
{
    if (!__atomic_load_n(&gap_enabled, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&test_lock);
    __atomic_store_n(&gap_entered, 1, __ATOMIC_RELEASE);
    while (!gap_released) pthread_cond_wait(&test_cond, &test_lock);
    pthread_mutex_unlock(&test_lock);
}

static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

static void test_host_log(void *opaque, int level, const char *fmt, ...)
{
    char line[2048];
    va_list ap;
    (void)opaque;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    __atomic_add_fetch(&host_calls, 1, __ATOMIC_RELAXED);
    if (strstr(line, "test-block")) {
        pthread_mutex_lock(&test_lock);
        __atomic_store_n(&test_entered, 1, __ATOMIC_RELEASE);
        while (test_block) pthread_cond_wait(&test_cond, &test_lock);
        pthread_mutex_unlock(&test_lock);
    }
    fprintf(stderr, "HOST level=%d %s\n", level, line);
}

static bool wait_flag(int *p, int value, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (__atomic_load_n(p, __ATOMIC_ACQUIRE) == value) return true;
        usleep(1000);
    }
    return false;
}

struct Stats { unsigned delivered, summaries, host_summaries, selected_stderr, retained; uint64_t dropped; };
static struct Stats stats(const char *path)
{
    struct Stats s = { 0 };
    char line[4096];
    FILE *f = fopen(path, "r");
    if (!f) return s;
    while (fgets(line, sizeof(line), f)) {
        const char *p;
        if (!strstr(line, "core #7")) continue;
        if (strstr(line, "test-mixed")) s.delivered++;
        /* Verify core identity, message and closing marker on the same line.
         * Count occurrences so the final check also rejects duplicates. */
        if (!strncmp(line, "[W6 core #7 level=2 ", strlen("[W6 core #7 level=2 "))) {
            if (strstr(line, " selected-stderr [W6-END]\n")) s.selected_stderr++;
            if (strstr(line, " retained-after-close [W6-END]\n")) s.retained++;
        }
        p = strstr(line, "dropped=");
        if (p && strstr(line, "level=0")) {
            s.dropped += strtoull(p + 8, NULL, 10);
            s.summaries++;
            if (!strncmp(line, "HOST ", 5)) s.host_summaries++;
        }
    }
    fclose(f);
    return s;
}

static bool line_begins(const char *path, const char *prefix, const char *needle)
{
    char line[4096];
    FILE *f = fopen(path, "r");
    bool found = false;
    if (!f) return false;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, prefix, strlen(prefix)) && strstr(line, needle)) { found = true; break; }
    }
    fclose(f);
    return found;
}

static void *ordinary_host_line(void *unused)
{
    int *done = unused;
    qdp_stderr_log_line("qdev-host: concurrent-host-line");
    if (done) __atomic_store_n(done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void check_host_progress(ShimLogOwner *owner)
{
    pthread_t writer;
    int done = 0;
    bool entered, completed;
    __atomic_store_n(&sink_enabled, true, __ATOMIC_RELEASE);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 2, "stalled-sink");
    entered = wait_flag(&sink_entered, 1, 2000);
    if (pthread_create(&writer, NULL, ordinary_host_line, &done)) return;
    completed = wait_flag(&done, 1, 500);
    check(entered && completed, "host LOG completes while the shim's regular-file sink is stalled");
    pthread_mutex_lock(&test_lock); sink_released = true; pthread_cond_broadcast(&test_cond); pthread_mutex_unlock(&test_lock);
    pthread_join(writer, NULL);
    __atomic_store_n(&sink_enabled, false, __ATOMIC_RELEASE);
}

static void check_host_long(const char *path)
{
    char text[8193], observed[8256];
    const char prefix[] = "qdev-host: ";
    ssize_t n;
    int fd;
    memset(text, 'z', sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    qdp_stderr_log_line("%s%s", prefix, text);
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) { check(false, "long host log opens"); return; }
    n = read(fd, observed, sizeof(observed));
    close(fd);
    check(n == (ssize_t)(sizeof(prefix) - 1 + sizeof(text)) &&
          !memcmp(observed, prefix, sizeof(prefix) - 1) &&
          !memcmp(observed + sizeof(prefix) - 1, text, sizeof(text) - 1) &&
          observed[n - 1] == '\n', "ordinary host LOG keeps the complete 8192-byte message and newline");
}

/* D-W6-LOG-FRAME/MAXIN: 8192 payload bytes are within the input cap. The
 * marker spelling below is a proposed fixture encoding of the owner's record
 * marker; a valid line carries both the opening and closing marker. */
static void check_core_long(ShimLogOwner *owner, const char *path)
{
    char payload[8193], *line = NULL;
    size_t cap = 0, count = 0, lines = 0;
    ssize_t n;
    bool bounded = true, identified = true, dropped = false;
    FILE *f;

    memset(payload, 'Z', sizeof(payload) - 1);
    payload[sizeof(payload) - 1] = '\0';
    usleep(10000); /* let the logger worker reach its idle poll */
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, payload);
    shim_logger_flush_shutdown();
    /* Shutdown posting is nonwaiting. This observer waits for its own
     * snapshot before reading the capture; production callers do not. */
    uint64_t target = __atomic_load_n(&shim_logger.flush_requested, __ATOMIC_ACQUIRE);
    for (unsigned i = 0; i < 2000 &&
         __atomic_load_n(&shim_logger.flush_completed, __ATOMIC_ACQUIRE) < target; i++) usleep(1000);
    f = fopen(path, "r");
    if (!f) { check(false, "long core output is readable"); return; }
    while ((n = getline(&line, &cap, f)) >= 0) {
        if (n == 1 && line[0] == '\n') continue;
        lines++;
        bounded &= n > 0 && n + 1 <= 4096 && line[n - 1] == '\n';
        identified &= strstr(line, "[W6 ") && strstr(line, "core #7") &&
                      strstr(line, "level=0") && strstr(line, "[W6-END]");
        dropped |= strstr(line, "dropped=") != NULL;
        for (ssize_t i = 0; i < n; i++) count += line[i] == 'Z';
    }
    free(line);
    fclose(f);
    check(!dropped, "long core record was admitted without a queue drop");
    check(count == sizeof(payload) - 1, "long core message content survives queue and sink");
    check(lines >= 2 && bounded && identified, "long core message uses bounded marked lines with its identity and severity");
}

static void check_line_integrity(ShimLogOwner *owner, const char *path)
{
    pthread_t writer;
    struct Stats s = { 0 };
    struct timespec begin, end;
    bool entered;
    __atomic_store_n(&gap_enabled, true, __ATOMIC_RELEASE);
    if (pthread_create(&writer, NULL, ordinary_host_line, NULL)) return;
    entered = wait_flag(&gap_entered, 1, 2000);
    pthread_mutex_lock(&shim_logger.lock);
    clock_gettime(CLOCK_MONOTONIC, &begin);
    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "force-drop");
    clock_gettime(CLOCK_MONOTONIC, &end);
    pthread_mutex_unlock(&shim_logger.lock);
    check(entered && (end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec - begin.tv_nsec < 2000000000LL,
          "a producer does not wait while an ordinary host line is unfinished");
    for (unsigned i = 0; i < 250 && !(s = stats(path)).summaries; i++) usleep(1000);
    pthread_mutex_lock(&test_lock); gap_released = true; pthread_cond_broadcast(&test_cond); pthread_mutex_unlock(&test_lock);
    pthread_join(writer, NULL);
    __atomic_store_n(&gap_enabled, false, __ATOMIC_RELEASE);
    for (unsigned i = 0; i < 2000 && !(s = stats(path)).summaries; i++) usleep(1000);
    check(s.summaries == 1, "the dropped record produces one summary");
    check(line_begins(path, "qdev-host: concurrent-host-line", "concurrent-host-line\n") &&
          line_begins(path, "[uniq-vgpu][shim] core #7 ", "dropped=1"),
          "the host notice and drop summary are separately terminated lines");
}

struct CloseCall { int done, rc; };
static void *close_thread(void *arg)
{
    struct CloseCall *call = arg;
    call->rc = qdp_prepare_teardown_v1(&sh);
    __atomic_store_n(&call->done, 1, __ATOMIC_RELEASE);
    return NULL;
}

static bool block_host(ShimLogOwner *owner, const char *text)
{
    __atomic_store_n(&test_entered, 0, __ATOMIC_RELEASE);
    pthread_mutex_lock(&test_lock); test_block = true; pthread_mutex_unlock(&test_lock);
    for (unsigned i = 0; i < 200; i++) {
        shim_core_log_enqueue(owner, UVG_LOG_HOST, 2, text);
        if (wait_flag(&test_entered, 1, 10)) return true;
    }
    return false;
}

int main(void)
{
    enum { N = 2048 };
    char path[] = "/tmp/uvg-log-queue-XXXXXX";
    qdp_host_ops host = { .size = sizeof(host), .log = test_host_log };
    ShimCore core = { .serial = 7, .services_open = true };
    ShimLogOwner *owner;
    struct timespec begin, end;
    struct CloseCall close_call = { 0 };
    struct Stats s = { 0 };
    pthread_t closer;
    int fd = mkstemp(path), before;
    bool accounted = false, closed = false;

    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return 2;
    close(fd);
    setvbuf(stderr, NULL, _IONBF, 0);
    sh.host_ops = &host;
    sh.set_up = true;
    sh.services_open = true;
    sh.active = &core;
    if (shim_logger_start()) return 2;
    owner = shim_logger_new_owner(&core);
    if (!owner) return 2;
    core.log_owner = owner;

    if (getenv("UVG_W6_LONG_CORE_ONLY")) {
        check_core_long(owner, path);
        shim_logger_abort_start();
        printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
        return failures ? 1 : 0;
    }
    if (getenv("UVG_W6_HOST_LONG_ONLY")) {
        check_host_long(path);
        shim_logger_abort_start();
        printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
        return failures ? 1 : 0;
    }
    if (getenv("UVG_W6_HOST_PROGRESS_ONLY")) {
        check_host_progress(owner);
        shim_logger_flush_shutdown();
        shim_logger_abort_start();
        printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
        return failures ? 1 : 0;
    }
    if (getenv("UVG_W6_LINE_INTEGRITY_ONLY")) {
        check_line_integrity(owner, path);
        shim_logger_flush_shutdown();
        shim_logger_abort_start();
        printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
        return failures ? 1 : 0;
    }

    shim_core_log_enqueue(owner, UVG_LOG_STDERR, 2, "selected-stderr");
    for (unsigned i = 0; i < 2000 && !(s = stats(path)).selected_stderr; i++) usleep(1000);
    check(s.selected_stderr == 1 && !__atomic_load_n(&host_calls, __ATOMIC_ACQUIRE),
          "stderr-selected record stays on stderr while host admission is open");
    if (!block_host(owner, "test-block")) { check(false, "host callback enters"); return 1; }
    clock_gettime(CLOCK_MONOTONIC, &begin);
    for (unsigned i = 0; i < N; i++) {
        shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "test-mixed");
        shim_core_log_enqueue(owner, UVG_LOG_HOST, 0, "test-mixed");
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    check((end.tv_sec - begin.tv_sec) * 1000000000LL + end.tv_nsec - begin.tv_nsec < 2000000000LL,
          "producers finish bounded enqueues while the selected host sink is blocked");
    pthread_mutex_lock(&test_lock); test_block = false; pthread_cond_broadcast(&test_cond); pthread_mutex_unlock(&test_lock);
    for (unsigned i = 0; i < 5000; i++) {
        s = stats(path);
        if ((uint64_t)s.delivered + s.dropped == 2 * N && s.dropped) { accounted = true; break; }
        usleep(1000);
    }
    check(accounted, "after output resumes delivery plus drops accounts for both sink selections");
    check(s.summaries == 1 && s.host_summaries == 1,
          "one core/severity summary aggregates mixed-sink drops at the current selected sink");

    /* A later parsed sink option must update the summary destination even if
     * no subsequent message is emitted in that sink. */
    {
        struct Stats prior = s;
        bool accounted_again = false;
        if (!block_host(owner, "test-block-selection")) return 2;
        for (unsigned i = 0; i < N; i++) {
            shim_core_log_enqueue(owner, UVG_LOG_STDERR, 0, "test-mixed");
            shim_core_log_enqueue(owner, UVG_LOG_HOST, 0, "test-mixed");
        }
        shim_core_log_select(owner, UVG_LOG_STDERR);
        pthread_mutex_lock(&test_lock); test_block = false; pthread_cond_broadcast(&test_cond); pthread_mutex_unlock(&test_lock);
        for (unsigned i = 0; i < 5000; i++) {
            s = stats(path);
            if ((uint64_t)(s.delivered - prior.delivered) + s.dropped - prior.dropped == 2 * N &&
                s.dropped > prior.dropped) { accounted_again = true; break; }
            usleep(1000);
        }
        check(accounted_again && s.summaries == prior.summaries + 1 &&
              s.host_summaries == prior.host_summaries,
              "selection without a later message directs one combined summary to stderr");
    }

    if (!block_host(owner, "test-block-close") || pthread_create(&closer, NULL, close_thread, &close_call)) return 2;
    for (unsigned i = 0; i < 2000; i++) {
        if (!__atomic_load_n(&sh.services_open, __ATOMIC_ACQUIRE)) { closed = true; break; }
        usleep(1000);
    }
    check(closed && !__atomic_load_n(&close_call.done, __ATOMIC_ACQUIRE),
          "service closure waits for an already admitted host callback");
    before = __atomic_load_n(&host_calls, __ATOMIC_ACQUIRE);
    shim_core_log_enqueue(owner, UVG_LOG_HOST, 2, "retained-after-close");
    pthread_mutex_lock(&test_lock); test_block = false; pthread_cond_broadcast(&test_cond); pthread_mutex_unlock(&test_lock);
    pthread_join(closer, NULL);
    for (unsigned i = 0; i < 2000 && !(s = stats(path)).retained; i++) usleep(1000);
    check(!close_call.rc && s.retained == 1 && __atomic_load_n(&host_calls, __ATOMIC_ACQUIRE) == before,
          "a producer holding the endpoint after close uses stderr without another host callback");
    shim_logger_flush_shutdown();
    shim_logger_abort_start();
    s = stats(path);
    check(s.selected_stderr == 1 && s.retained == 1,
          "both complete framed core messages appear exactly once");
    printf("RESULT %d checks, %d failures (stderr in %s)\n", checks, failures, path);
    return failures ? 1 : 0;
}
