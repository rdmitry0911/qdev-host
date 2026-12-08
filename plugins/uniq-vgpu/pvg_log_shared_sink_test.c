/* D-QMU-LOG-DUAL-SINK-MACROS, plugin side (L117, coordinator 2026-12-08): the uniq-vgpu plugin declares QMetal's
 * shared log destination (qmu_log_declare_shared_sink(QMU_LOG_SHARED_WITH_ML_FALLBACK), an optional export) only
 * when the lines its bridge callback takes really reach the stream the ML logger's no-callback fallback writes.
 *
 * Oracle (independent of this implementation):
 *   - QMetal 6335c8bed include/qmu/qmu_log_bridge.h: the flag means "the bridge callback writes to the same stream as
 *     ML's no-callback stderr fallback"; QMetal never infers it; it is per instance.
 *   - QMetal src/ml_c_api_logging.cpp ml_async_write_entry: with no ML callback the ML logger writes
 *     fprintf(stderr, ...), i.e. the process's fd 2 (in any link-map namespace).
 *   - qdp.h qdp_host_ops.log: a host's log service; the plugin does not own where it writes (selftest.c's host keeps
 *     the lines in memory).
 *   So the destinations are the same stream exactly when a bridge line ends on fd 2: the declaration must be made
 *   then, and not made when it ends anywhere else.  An instance without the export gets no call (as before).
 *
 * Production path: the actual uniq-vgpu.c is compiled in (as pvg_log_admission_test.c does); pvg_qmu_log_attach (the
 * one call both the setup, pvg_create_session, and the reload's new namespace make), pvg_log_shares_ml_fallback,
 * pvg_qmu_log_callback, pvg_enqueue_log_owned and pvg_log_sink run unchanged.  Boundary doubles, explicit in scope:
 * the QMetal instance's vtable entries (qmu_log_set_callback, qmu_log_declare_shared_sink and two name helpers,
 * recorders here, not libmlapi) and the host's log service (an in-memory capture, as selftest.c's).  The record goes
 * through the synchronous sink (no writer thread started): the same pvg_log_sink the writer thread calls.  No GPU,
 * guest, Session, libmlapi or qdev-host process.
 *   SD1 log=stderr, fd 2 open, export present: the callback is installed, then the destination declared once with
 *       QMU_LOG_SHARED_WITH_ML_FALLBACK; a bridge line lands on fd 2, where the ML fallback's line lands;
 *   SD2 log=host: not declared (callback installed); a bridge line lands in the host's capture, not on fd 2;
 *   SD3 export absent: no declaration call, the callback installed as before;
 *   SD4 log=stderr but the plugin's stderr FILE is not fd 2: not declared; a bridge line misses fd 2;
 *   SD5 log=stderr but fd 2 closed: not declared;
 *   SD6 a second instance (a reload's namespace) bound after the first: it is declared too, the first is not
 *       declared again.
 * Each case runs in its own forked child (no exec). */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

#include <sys/mman.h>
#include <sys/wait.h>

static unsigned checks, failures;
static void check(bool ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    checks++;
    failures += !ok;
}

/* ---- the QMetal instance's entries: recorders (one sequence across instances) */
struct inst_rec {
    unsigned set_calls, declare_calls, set_seq, declare_seq;
    qmu_log_callback_fn set_fn;
    void *set_ctx;
    unsigned declare_flags;
};
static struct inst_rec rec_a, rec_b, *rec_active;
static unsigned seq;
static void rec_set_callback(qmu_log_callback_fn fn, void *ctx)
{
    rec_active->set_calls++;
    rec_active->set_seq = ++seq;
    rec_active->set_fn = fn;
    rec_active->set_ctx = ctx;
}
static void rec_declare(unsigned int flags)
{
    rec_active->declare_calls++;
    rec_active->declare_seq = ++seq;
    rec_active->declare_flags = flags;
}
static const char *level_name(qmu_log_level l)
{
    return l == QMU_LOG_ERROR ? "ERROR" : l == QMU_LOG_WARN ? "WARN" : l == QMU_LOG_INFO ? "INFO" : "DEBUG";
}
static const char *category_name(qmu_log_category c) { (void)c; return "RENDER"; }
static struct pvg_qmu_vt vt_a, vt_b;
static void bind_instance(struct pvg_qmu_vt *vt, struct inst_rec *rec, bool exports_declare)
{
    memset(vt, 0, sizeof(*vt));
    vt->log_set_callback = rec_set_callback;
    vt->log_level_name = level_name;
    vt->log_category_name = category_name;
    vt->log_declare_shared_sink = exports_declare ? rec_declare : NULL;
    rec_active = rec;
    pvg_qvt = vt;
}

/* ---- the host's log service: an in-memory capture (selftest.c's kind of host) */
static GString *host_lines;
static void host_log_capture(void *h, int level, const char *fmt, ...)
{
    va_list ap;
    (void)h;
    va_start(ap, fmt);
    g_string_append_printf(host_lines, "L%d ", level);
    g_string_append_vprintf(host_lines, fmt, ap);
    g_string_append_c(host_lines, '\n');
    va_end(ap);
}
static int host_token;
static const qdp_host_ops host_ops_capture = { .size = sizeof(qdp_host_ops), .host = &host_token,
                                               .log = host_log_capture };

static PvgState *device(bool log_to_host)
{
    PvgState *s = g_new0(PvgState, 1);
    s->log_to_host = log_to_host;
    s->host_ops = &host_ops_capture;
    s->host_open = 1;
    host_lines = g_string_new(NULL);
    return s;                                   /* no writer thread: pvg_enqueue_log_owned -> pvg_log_sink */
}

/* fd 2 onto a fresh in-memory file; returns that file's fd for reading back */
static int capture_fd2(void)
{
    int fd = memfd_create("fd2", 0);
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return -1;
    return fd;
}
static bool file_has(int fd, const char *needle)
{
    char buf[8192];
    ssize_t n = pread(fd, buf, sizeof(buf) - 1, 0);
    if (n < 0) return false;
    buf[n] = 0;
    return strstr(buf, needle) != NULL;
}
/* one QMetal diagnostic through the bridge callback the plugin installed (as qmu_log_bridge_vmessage calls it) */
static void bridge_vline(qmu_log_callback_fn fn, void *ctx, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
static void bridge_vline(qmu_log_callback_fn fn, void *ctx, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fn(ctx, QMU_LOG_ERROR, QMU_LOG_CAT_RENDER, "/src/unified/qmu_session.cpp", 7, "probe", fmt, ap);
    va_end(ap);
}
#define bridge_line(fn, ctx, text) bridge_vline((fn), (ctx), "%s", (text))

static int sd1_stderr_declared(void)
{
    int cap = capture_fd2();
    PvgState *s = device(false);
    if (cap < 0) return 2;
    bind_instance(&vt_a, &rec_a, true);
    pvg_qmu_log_attach(s);
    check(rec_a.set_calls == 1 && rec_a.set_fn == pvg_qmu_log_callback && rec_a.set_ctx == s,
          "SD1 the bridge callback is installed on the instance");
    check(rec_a.declare_calls == 1 && rec_a.declare_flags == PVG_QMU_LOG_SHARED_WITH_ML_FALLBACK &&
              rec_a.declare_seq > rec_a.set_seq,
          "SD1 log=stderr on fd 2: the shared destination is declared once, QMU_LOG_SHARED_WITH_ML_FALLBACK, after "
          "the callback");
    bridge_line(rec_a.set_fn, rec_a.set_ctx, "sd1-bridge-line");
    fprintf(stderr, "[ML][ERROR][RENDER] sd1-ml-fallback-line\n");   /* the ML fallback's write (oracle above) */
    fflush(stderr);
    check(file_has(cap, "[uniq-vgpu-ml][qmetal][ERROR][RENDER] qmu_session.cpp:7 probe: sd1-bridge-line") &&
              file_has(cap, "sd1-ml-fallback-line") && !strstr(host_lines->str, "sd1-bridge-line"),
          "SD1 the bridge line lands on fd 2, the stream the ML fallback writes");
    return failures ? 1 : 0;
}

static int sd2_host_not_declared(void)
{
    int cap = capture_fd2();
    PvgState *s = device(true);
    if (cap < 0) return 2;
    bind_instance(&vt_a, &rec_a, true);
    pvg_qmu_log_attach(s);
    check(rec_a.set_calls == 1 && rec_a.set_fn == pvg_qmu_log_callback && rec_a.declare_calls == 0,
          "SD2 log=host: the callback is installed, nothing is declared");
    bridge_line(rec_a.set_fn, rec_a.set_ctx, "sd2-bridge-line");
    fflush(stderr);
    check(strstr(host_lines->str, "L0 [uniq-vgpu-ml][qmetal][ERROR][RENDER]") &&
              strstr(host_lines->str, "sd2-bridge-line") && !file_has(cap, "sd2-bridge-line"),
          "SD2 the bridge line lands in the host's capture, not on fd 2: another stream");
    return failures ? 1 : 0;
}

static int sd3_no_export(void)
{
    PvgState *s = device(false);
    bind_instance(&vt_a, &rec_a, false);
    pvg_qmu_log_attach(s);
    check(rec_a.set_calls == 1 && rec_a.set_fn == pvg_qmu_log_callback && rec_a.set_ctx == s &&
              rec_a.declare_calls == 0,
          "SD3 an instance without the export: the callback is installed as before, no declaration call");
    return failures ? 1 : 0;
}

static int sd4_stderr_not_fd2(void)
{
    int cap = capture_fd2();
    int other = memfd_create("other", 0);
    FILE *f = other >= 0 ? fdopen(other, "w") : NULL;
    PvgState *s = device(false);
    if (cap < 0 || !f) return 2;
    setvbuf(f, NULL, _IONBF, 0);
    stderr = f;                                 /* the plugin's stderr FILE writes another file than fd 2 */
    bind_instance(&vt_a, &rec_a, true);
    pvg_qmu_log_attach(s);
    check(rec_a.set_calls == 1 && rec_a.declare_calls == 0,
          "SD4 log=stderr but the plugin's stderr is not fd 2: nothing is declared");
    bridge_line(rec_a.set_fn, rec_a.set_ctx, "sd4-bridge-line");
    check(file_has(other, "sd4-bridge-line") && !file_has(cap, "sd4-bridge-line"),
          "SD4 the bridge line misses fd 2: another stream");
    return failures ? 1 : 0;
}

static int sd5_fd2_closed(void)
{
    PvgState *s = device(false);
    close(STDERR_FILENO);
    bind_instance(&vt_a, &rec_a, true);
    pvg_qmu_log_attach(s);
    check(rec_a.set_calls == 1 && rec_a.declare_calls == 0, "SD5 log=stderr but fd 2 closed: nothing is declared");
    return failures ? 1 : 0;
}

static int sd6_second_instance(void)
{
    PvgState *s = device(false);
    bind_instance(&vt_a, &rec_a, true);
    pvg_qmu_log_attach(s);
    bind_instance(&vt_b, &rec_b, true);          /* the reload's new namespace: pvg_qvt re-bound */
    pvg_qmu_log_attach(s);
    check(rec_a.declare_calls == 1 && rec_b.set_calls == 1 && rec_b.declare_calls == 1 &&
              rec_b.declare_flags == PVG_QMU_LOG_SHARED_WITH_ML_FALLBACK && rec_b.declare_seq > rec_b.set_seq,
          "SD6 a second instance is declared on its own; the first is not declared again");
    return failures ? 1 : 0;
}

static bool run_child(const char *name, int (*fn)(void))
{
    fflush(NULL);
    pid_t pid = fork();
    int status = 0;
    if (pid == 0) {
        failures = 0;                            /* the case's own checks decide its exit */
        _exit(fn());
    }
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
    run_child("SD1 log=stderr: declared, the same stream", sd1_stderr_declared);
    run_child("SD2 log=host: not declared, another stream", sd2_host_not_declared);
    run_child("SD3 no export: no call", sd3_no_export);
    run_child("SD4 stderr FILE not on fd 2: not declared", sd4_stderr_not_fd2);
    run_child("SD5 fd 2 closed: not declared", sd5_fd2_closed);
    run_child("SD6 a reload's second instance: declared on its own", sd6_second_instance);
    printf("RESULT %u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
