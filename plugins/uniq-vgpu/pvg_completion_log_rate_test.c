/* D-VM103-COMPLETION-LOG-RATE (L167, 2026-12-24): the per-frame "schedule_display_completion" line of the uniq-vgpu
 * device log follows the plugin's existing hot-path rate rule, and the completion queue itself is unchanged.
 *
 * Runtime evidence: VM103 on .17 (package qdev e308077) wrote one "schedule_display_completion: enqueue" line for
 * every guest display completion, ~46 lines/s while the guest's login-window caret animated, about 230-340 MB/day
 * into vm103-pvg0.log (L167 vm103-idle r3/r4).  The neighbouring hot-path lines (raise_irq, new_frame_signal,
 * frame_completed_bh, render_worker) are already rate limited by AGFX_LOG_INITIAL_COUNT / AGFX_LOG_INTERVAL.
 *
 * Contract (ours, plugin logging; not reference-derived - the reference QEMU apple-gfx logs no such line):
 *   CL1 single producer, 200 completions: every completion job runs exactly once, in FIFO order; the line is written
 *       for completions 1..AGFX_LOG_INITIAL_COUNT and every AGFX_LOG_INTERVAL-th after (1..10, 60, 120, 180: 13 lines),
 *       each naming its completion count ("count=N"), the "schedule_display_completion: enqueue" prefix kept;
 *   CL2 four concurrent producers, 150 completions each: all 600 jobs run exactly once, each producer's jobs in its
 *       own order; exactly 20 lines whose counts are 1..10 and 60..600 step 60, each once (the count is atomic).
 *
 * Production path: the actual uniq-vgpu.c is compiled in (as pvg_log_admission_test.c does); its writer thread
 * (pvg_log_init / pvg_log_thread / pvg_log_stop), pvg_log, pvg_schedule_display_completion and the device loop
 * (pvg_loop_thread) run unchanged.  Boundary double, explicit in scope: the host's log service (qdp_host_ops.log, a
 * capture).  No Session (qmu_dev NULL: the jobs carry no host work), GPU, guest, vfio-user client or qdev-host process.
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

static pthread_mutex_t cap_lock = PTHREAD_MUTEX_INITIALIZER;
static GPtrArray *lines;
static void host_log_double(void *h, int level, const char *fmt, ...)
{
    va_list ap;
    char *text;
    (void)h;
    (void)level;
    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    pthread_mutex_lock(&cap_lock);
    g_ptr_array_add(lines, text);
    pthread_mutex_unlock(&cap_lock);
}
static int host_token;
static const qdp_host_ops host_ops_double = { .size = sizeof(qdp_host_ops), .host = &host_token,
                                              .log = host_log_double };

#define MAX_JOBS 1024
static pthread_mutex_t run_lock = PTHREAD_MUTEX_INITIALIZER;
static int run_count[MAX_JOBS];      /* per job id: times its function ran */
static int run_order[MAX_JOBS];      /* the order the device loop ran the job ids */
static int runs;

typedef struct { int id; } Job;
static void completion_fn(void *opaque)
{
    Job *j = opaque;
    pthread_mutex_lock(&run_lock);
    run_count[j->id]++;
    if (runs < MAX_JOBS) run_order[runs] = j->id;
    runs++;
    pthread_mutex_unlock(&run_lock);
    g_free(j);
}

static pthread_t loop;
static PvgState *create_state(void)
{
    PvgState *s = g_new0(PvgState, 1);
    lines = g_ptr_array_new_with_free_func(g_free);
    s->log_to_host = true;
    s->host_ops = &host_ops_double;
    s->host_open = 1;
    pvg_log_init(s);
    if (!s->log_started) return NULL;
    pthread_mutex_init(&s->loop_lock, NULL);
    pthread_cond_init(&s->loop_cond, NULL);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) return NULL;
    return s;
}
static void stop_state(PvgState *s)
{
    pthread_mutex_lock(&s->loop_lock);
    s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond);
    pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);          /* the loop drains its queue before it stops */
    pvg_log_stop(s);                   /* drains the log queue, then joins the writer */
}
static void schedule(PvgState *s, int id)
{
    Job *j = g_new0(Job, 1);
    j->id = id;
    pvg_schedule_display_completion(s, completion_fn, j);
}

/* the completion lines, and the counts they name (-1 when a line names none) */
static int completion_lines(int *counts, int max)
{
    int n = 0;
    for (guint i = 0; i < lines->len; i++) {
        const char *l = g_ptr_array_index(lines, i);
        const char *c;
        if (!strstr(l, "[uniq-vgpu-ml] schedule_display_completion: enqueue")) continue;
        c = strstr(l, "count=");
        if (n < max) counts[n] = c ? atoi(c + 6) : -1;
        n++;
    }
    return n;
}
static bool expected_count(int c)
{
    return (c >= 1 && c <= AGFX_LOG_INITIAL_COUNT) || (c > 0 && c % AGFX_LOG_INTERVAL == 0);
}

static int single_producer(void)              /* CL1 */
{
    PvgState *s = create_state();
    int counts[MAX_JOBS], n, ordered = 1, once = 1, want = 0, ok_counts = 1;
    if (!s) return 2;
    for (int i = 0; i < 200; i++) schedule(s, i);
    stop_state(s);
    for (int i = 0; i < 200; i++) {
        once &= run_count[i] == 1;
        ordered &= run_order[i] == i;
    }
    n = completion_lines(counts, MAX_JOBS);
    for (int c = 1; c <= 200; c++) want += expected_count(c);
    for (int i = 0; i < n && i < MAX_JOBS; i++) ok_counts &= expected_count(counts[i]) && (i == 0 || counts[i] > counts[i - 1]);
    printf("CL1: runs %d, completion lines %d (want %d), first counts %d %d, last %d\n", runs, n, want,
           n > 0 ? counts[0] : 0, n > 1 ? counts[1] : 0, n > 0 ? counts[n - 1] : 0);
    check(runs == 200 && once && ordered, "CL1 200 completion jobs each run exactly once, in FIFO order");
    check(n == want && want == 13 && ok_counts && counts[n - 1] == 180,
          "CL1 13 completion lines: counts 1..10, 60, 120, 180, prefix kept, each naming its count");
    return failures ? 1 : 0;
}

typedef struct { PvgState *s; int base; } Producer;
static void *producer(void *opaque)
{
    Producer *p = opaque;
    for (int i = 0; i < 150; i++) schedule(p->s, p->base + i);
    return NULL;
}
static int concurrent_producers(void)         /* CL2 */
{
    PvgState *s = create_state();
    pthread_t t[4];
    Producer p[4];
    int counts[MAX_JOBS], n, once = 1, ordered = 1, seen[601] = { 0 }, ok_counts = 1, last[4] = { -1, -1, -1, -1 };
    if (!s) return 2;
    for (int k = 0; k < 4; k++) {
        p[k] = (Producer){ s, k * 150 };
        if (pthread_create(&t[k], NULL, producer, &p[k])) return 2;
    }
    for (int k = 0; k < 4; k++) pthread_join(t[k], NULL);
    stop_state(s);
    for (int i = 0; i < 600; i++) once &= run_count[i] == 1;
    for (int r = 0; r < runs && r < MAX_JOBS; r++) {
        int id = run_order[r], k = id / 150;
        ordered &= id > last[k];
        last[k] = id;
    }
    n = completion_lines(counts, MAX_JOBS);
    for (int i = 0; i < n && i < MAX_JOBS; i++) {
        int c = counts[i];
        if (c < 1 || c > 600 || !expected_count(c) || seen[c]++) ok_counts = 0;
    }
    printf("CL2: runs %d, completion lines %d (want 20)\n", runs, n);
    check(runs == 600 && once && ordered,
          "CL2 600 completion jobs from 4 producers each run exactly once, each producer's in its order");
    check(n == 20 && ok_counts, "CL2 20 completion lines, counts 1..10 and 60..600 step 60, each once");
    return failures ? 1 : 0;
}

static int run_child(int (*fn)(void))
{
    pid_t pid;
    int status;
    fflush(stdout);                    /* the child must not repeat the parent's buffered lines */
    pid = fork();
    if (pid == 0) _exit(fn());
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return 2;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 3;
}

int main(void)
{
    int rc = 0, r;
    r = run_child(single_producer);
    rc |= r;
    printf("case CL1 exit %d\n", r);
    r = run_child(concurrent_producers);
    rc |= r;
    printf("case CL2 exit %d\n", r);
    printf("%s completion-log-rate (%s)\n", rc ? "FAIL" : "PASS", rc ? "see FAIL lines" : "2 cases");
    return rc ? 1 : 0;
}
