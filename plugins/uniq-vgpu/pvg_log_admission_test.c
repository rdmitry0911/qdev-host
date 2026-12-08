/* D-PLUGIN-LOG-WARN-ADMIT (L124, coordinator 2026-12-08): the uniq-vgpu device log queue (pvg_enqueue_log_owned, the
 * fork's agfx-log writer) must not lose a WARN or ERROR record to a burst of verbose ones.
 *
 * Oracle (independent of this implementation): QMetal's ML logger admission rule, src/ml_c_api_logging.cpp
 * ml_async_logger_enqueue (QMetal main 64683014c): "The limit bounds the verbose levels. A zero-error gate reads ERROR
 * and WARN, so they are admitted past it, in order: losing one would make that gate false."  Records below WARN are
 * dropped at the limit and counted; WARN and ERROR are appended past it, in order.  The coordinator adds a hard bound
 * (memory never grows without limit): past it a WARN or ERROR is dropped too, and that loss is counted and reported as
 * an ERROR line - never silent.  Until QMetal 042fbed7f (L117, single sink) every QMetal WARN/ERROR also reached the
 * host through the ML logger's own stderr copy, which masked this queue's drop; after it this queue is the only path.
 *
 * Production path: the actual uniq-vgpu.c is compiled in (as pvg_a64v_guard_test.c does); its writer thread
 * (pvg_log_init / pvg_log_thread / pvg_log_stop), pvg_enqueue_log_owned, pvg_log and the QMetal log callback
 * pvg_qmu_log_callback run unchanged.  Boundary doubles, explicit in scope: the host's log service (qdp_host_ops.log,
 * a capture that blocks the writer at a gate: a writer that is not keeping up), and two QMetal name helpers the
 * callback reads through the vtable.  No GPU, guest, Session, vfio-user client or qdev-host process.
 *   LA1 the queue is flooded to its limit with INFO records while the writer is held; then one QMetal WARN (the
 *       callback) and one plugin ERROR (pvg_log): both are delivered, once, after the verbose records, in order;
 *   LA2 an INFO record past the limit is dropped and counted (the existing "dropped N log lines" summary);
 *   LA3 WARN/ERROR past the limit are admitted up to a hard bound: past it one more WARN is dropped, counted and
 *       reported by an [ERROR] line naming the WARN/ERROR drop; no record admitted is lost.
 * Each case runs in its own child process. */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

#include <sys/wait.h>

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

/* the host's log service: blocks while the gate is closed (the writer does not keep up), records every line */
static pthread_mutex_t cap_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cap_cond = PTHREAD_COND_INITIALIZER;
static bool gate_open, entered;
static GPtrArray *lines;              /* "L<level> <text>" */
static void host_log_double(void *h, int level, const char *fmt, ...)
{
    va_list ap;
    char *text;
    (void)h;
    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&cap_lock);
    entered = true;
    pthread_cond_broadcast(&cap_cond);
    while (!gate_open) pthread_cond_wait(&cap_cond, &cap_lock);
    g_ptr_array_add(lines, g_strdup_printf("L%d %s", level, text));
    pthread_mutex_unlock(&cap_lock);
    g_free(text);
}
static int host_token;
static const qdp_host_ops host_ops_double = { .size = sizeof(qdp_host_ops), .host = &host_token,
                                              .log = host_log_double };

static const char *level_name(qmu_log_level l)
{
    return l == QMU_LOG_ERROR ? "ERROR" : l == QMU_LOG_WARN ? "WARN" : l == QMU_LOG_INFO ? "INFO" : "DEBUG";
}
static const char *category_name(qmu_log_category c) { (void)c; return "RENDER"; }
static struct pvg_qmu_vt vt_double;

static PvgState *start(void)
{
    PvgState *s = g_new0(PvgState, 1);
    vt_double.log_level_name = level_name;
    vt_double.log_category_name = category_name;
    pvg_qvt = &vt_double;
    lines = g_ptr_array_new_with_free_func(g_free);
    s->log_to_host = true;
    s->host_ops = &host_ops_double;
    s->host_open = 1;
    pvg_log_init(s);
    if (!s->log_started) return NULL;
    pvg_log(s, "[uniq-vgpu-ml][test] writer-held\n");   /* the writer takes it and blocks at the gate */
    pthread_mutex_lock(&cap_lock);
    while (!entered) pthread_cond_wait(&cap_cond, &cap_lock);
    pthread_mutex_unlock(&cap_lock);
    return s;
}
static void qmetal_log(PvgState *s, qmu_log_level level, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    pvg_qmu_log_callback(s, level, QMU_LOG_CAT_RENDER, "/src/unified/qmu_vulkan.cpp", 42, "probe", fmt, ap);
    va_end(ap);
}
static void finish(PvgState *s)
{
    pthread_mutex_lock(&cap_lock);
    gate_open = true;
    pthread_cond_broadcast(&cap_cond);
    pthread_mutex_unlock(&cap_lock);
    pvg_log_stop(s);                                 /* drains the queue, then joins the writer */
}
static int count(const char *needle, int *first_index)
{
    int n = 0;
    if (first_index) *first_index = -1;
    for (guint i = 0; i < lines->len; i++) {
        if (strstr(g_ptr_array_index(lines, i), needle)) {
            if (!n && first_index) *first_index = (int)i;
            n++;
        }
    }
    return n;
}

static int warn_error_past_limit(void)           /* LA1, LA2 */
{
    PvgState *s = start();
    int last_info, warn_at, error_at;
    if (!s) return 2;
    for (int i = 0; i < AGFX_LOG_QUEUE_LIMIT; i++) pvg_log(s, "[uniq-vgpu-ml][test] info %d\n", i);
    qmetal_log(s, QMU_LOG_WARN, "probe-warn after the flood");
    pvg_log(s, "[uniq-vgpu-ml][memory][ERROR] probe-error after the flood\n");
    pvg_log(s, "[uniq-vgpu-ml][test] info-over-limit\n");
    finish(s);
    char last[32];                                   /* the host sink gets each line without its trailing newline */
    snprintf(last, sizeof(last), "] info %d", AGFX_LOG_QUEUE_LIMIT - 1);
    (void)count(last, &last_info);
    int warns = count("probe-warn after the flood", &warn_at), errors = count("probe-error after the flood", &error_at);
    printf("delivered %u lines; WARN x%d at %d (L%c), ERROR x%d at %d (L%c), last info at %d\n", lines->len, warns,
           warn_at, warn_at >= 0 ? ((char *)g_ptr_array_index(lines, warn_at))[1] : '-', errors, error_at,
           error_at >= 0 ? ((char *)g_ptr_array_index(lines, error_at))[1] : '-', last_info);
    check(warns == 1 && errors == 1 && last_info >= 0 && warn_at > last_info && error_at > warn_at &&
              ((char *)g_ptr_array_index(lines, warn_at))[1] == '1' &&
              ((char *)g_ptr_array_index(lines, error_at))[1] == '0',
          "LA1 past the queue limit a QMetal WARN and a plugin ERROR are delivered once each, after the verbose "
          "records, in order, at their levels");
    check(count("info-over-limit", NULL) == 0 && count("[uniq-vgpu-ml][logger] dropped 1 log lines", NULL) == 1,
          "LA2 an INFO record past the limit is dropped and counted (\"dropped 1 log lines\")");
    return failures ? 1 : 0;
}

static int hard_bound(void)                      /* LA3 */
{
    PvgState *s = start();
    if (!s) return 2;
    for (int i = 0; i < AGFX_LOG_QUEUE_LIMIT; i++) pvg_log(s, "[uniq-vgpu-ml][test] info %d\n", i);
    /* WARNs until one is refused (or far beyond any bound a fix may choose: then none is) */
    int admitted_attempts = 0;
    for (; admitted_attempts < 4 * AGFX_LOG_QUEUE_LIMIT; admitted_attempts++) {
        uint32_t depth, before;                    /* the writer is held: an admitted record deepens the queue */
        pthread_mutex_lock(&s->log_lock);
        before = s->log_depth;
        pthread_mutex_unlock(&s->log_lock);
        qmetal_log(s, QMU_LOG_WARN, "burst-warn %d", admitted_attempts);
        pthread_mutex_lock(&s->log_lock);
        depth = s->log_depth;
        bool refused = depth == before;
        pthread_mutex_unlock(&s->log_lock);
        if (refused) { printf("the WARN #%d was refused at depth %u\n", admitted_attempts, depth); break; }
    }
    finish(s);
    int warns = count("burst-warn ", NULL);
    int reported = count("[uniq-vgpu-ml][logger][ERROR] dropped 1 WARN/ERROR", NULL);
    printf("WARN attempts %d, delivered %d, [ERROR] WARN/ERROR drop reports %d\n", admitted_attempts + 1, warns,
           reported);
    check(admitted_attempts >= 1 && admitted_attempts < 4 * AGFX_LOG_QUEUE_LIMIT && warns == admitted_attempts &&
              reported == 1,
          "LA3 WARN past the limit is admitted up to a hard bound; past it one WARN is dropped, counted and reported "
          "by an [ERROR] line; every admitted WARN is delivered");
    return failures ? 1 : 0;
}

static bool run_child(const char *name, int (*fn)(void))
{
    pid_t pid = fork();
    int status = 0;
    if (pid == 0) _exit(fn());
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
    bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    checks++;
    failures += !ok;
    return ok;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    run_child("WARN and ERROR past the queue limit (LA1, LA2)", warn_error_past_limit);
    run_child("the hard bound for WARN and ERROR (LA3)", hard_bound);
    printf("RESULT %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
