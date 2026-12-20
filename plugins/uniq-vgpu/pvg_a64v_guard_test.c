/* ARM64-G2 successor guard (D-W6-G2-SCOPE, coordinator 2026-12-04 00:11Z; DEC-2/DEC-3 2026-12-04): a backend reload
 * whose current Session has the arm64 accelerator's verdict page ARMED must be refused BEFORE any suspend or teardown
 * when the successor library does not serve that page (no qmu_a64_verdict_abi export, or a value below 1).  An
 * unarmed Session, or a predecessor without qmu_a64_verdict_query (pre-G2: nothing can be armed), reloads as before.
 *
 * Production path: the actual uniq-vgpu.c is compiled in and the plugin's own qdp v4 reload op (pvg_reload_op ->
 * pvg_backend_reload -> pvg_reload_preload -> pvg_qmu_vt_bind -> willSuspend) is driven.  Both libraries are real
 * shared objects bound by the production binder: the predecessor through pvg_qmu_vt_bind, the successor through
 * pvg_reload_preload's unique-SONAME copy + dlopen.  Boundary doubles, explicit in scope (stub_a64v_lib.c): the
 * qmu_* exports; only qmu_a64_verdict_query / qmu_a64_verdict_abi / qmu_session_will_suspend behave, and willSuspend
 * refuses (counted) so a reload the guard lets through stops at the first state-changing step with nothing torn down.
 * No Session, Vulkan, guest, vfio-user client or qdev-host process is used; this is not E2E evidence.
 *
 * Oracle (independent of this implementation):
 * - D-G2-HANDOVER-REFUSE (coordinator 2026-12-03 23:11Z): a live armed guest must never meet an unarmed successor;
 *   a successor that does not support G2 must refuse a hand-over whose carried state has an armed page; handover of
 *   an UNARMED state is unaffected.
 * - D-W6-G2-SCOPE (2026-12-04 00:11Z): the guard sits at the qdev-host reload boundary before predecessor teardown,
 *   using side-effect-free queries of the predecessor's armed-page state and the successor's G2 capability before
 *   Session creation; an armed predecessor with an unsupported successor is refused; the unarmed path is unchanged.
 * - DEC-3 (2026-12-04): the queries are qmu_a64_verdict_query (Session) and the exported qmu_a64_verdict_abi symbol.
 * - The neighbouring pre-teardown refusals' contract (qdev-host 778b7278b D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK, 116b5ca /
 *   6d12233 D-ARM64-DISPLAY-PHYSICAL-SIZE): -ENOSYS for a successor missing a needed export, the reason first in the
 *   512-byte last_reload_error, the served library and Session unchanged.
 * - Fail closed (D-G2 §5 "never report a verdict it did not compute"): a predecessor whose armed state cannot be
 *   read is not treated as unarmed in front of an unsupported successor.
 *
 * Usage: pvg_a64v_guard_test FIXTURE_DIR (holds the stub variants built by run_a64v_guard_test.sh).  Every case runs
 * in its own child process (a reload the guard does not stop may reach code the stub cannot serve).
 */
#define _GNU_SOURCE
#include "uniq-vgpu.c"

_Static_assert(__builtin_types_compatible_p(
                   __typeof__(((struct pvg_qmu_vt *)0)->a64_verdict_query),
                   qmu_status (*)(qmu_session *, uint32_t *, uint64_t *, uint32_t *)),
               "DEC-3 requires the exact qmu_a64_verdict_query function type");

#include <sys/wait.h>

static const char *fixture;
static unsigned checks, failures;
static void check(bool ok, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    printf("%s ", ok ? "PASS" : "FAIL");
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    checks++;
    failures += !ok;
}

typedef struct {
    PvgState *s;
    struct pvg_qmu_vt vt;
    void *h;
    unsigned *will_suspend_calls;
    unsigned *query_calls;
    unsigned *teardown_calls;
    qmu_session *dev;
} GuardFixture;

static char *fixture_path(const char *name)
{
    return g_strdup_printf("%s/%s", fixture, name);
}

/* The predecessor: a real .so bound by the production binder, as setup binds the base libmlapi. */
static bool load_predecessor(GuardFixture *f, const char *name)
{
    const char *miss = NULL;
    char *p = fixture_path(name);

    memset(f, 0, sizeof(*f));
    f->h = dlopen(p, RTLD_NOW | RTLD_LOCAL);
    if (!f->h || !pvg_qmu_vt_bind(&f->vt, f->h, LM_ID_BASE, &miss)) {
        printf("FAIL setup: predecessor %s: %s %s\n", p, f->h ? "missing" : dlerror(), miss ? miss : "");
        g_free(p);
        return false;
    }
    f->will_suspend_calls = dlsym(f->h, "stub_will_suspend_calls");
    f->query_calls = dlsym(f->h, "stub_a64v_query_calls");
    f->teardown_calls = dlsym(f->h, "stub_teardown_calls");
    f->s = calloc(1, sizeof(*f->s));
    pthread_mutex_init(&f->s->backing_lock, NULL);
    pthread_mutex_init(&f->s->present_lock, NULL);
    pthread_cond_init(&f->s->present_cond, NULL);
    f->dev = (qmu_session *)(uintptr_t)0x5e550000u;   /* opaque: the stub never dereferences it */
    f->s->qmu_dev = f->dev;
    f->s->qmu_path = p;
    pvg_qvt = &f->vt;
    return f->will_suspend_calls && f->query_calls && f->teardown_calls;
}

typedef struct {
    int rc;
    unsigned will_suspend;
    unsigned query;
    unsigned teardown;
    bool session_kept;
    char err[sizeof(((PvgState *)0)->last_reload_error)];
} ReloadOutcome;

static ReloadOutcome reload_to(GuardFixture *f, const char *successor_path, uint32_t flags)
{
    ReloadOutcome o = { 0 };
    const unsigned ws0 = *f->will_suspend_calls, q0 = *f->query_calls, t0 = *f->teardown_calls;

    o.rc = pvg_reload_op(f->s, successor_path, flags);
    o.will_suspend = *f->will_suspend_calls - ws0;
    o.query = *f->query_calls - q0;
    o.teardown = *f->teardown_calls - t0;
    o.session_kept = pvg_qvt == &f->vt && f->s->qmu_dev == f->dev && f->s->qmu_path &&
                     strstr(f->s->qmu_path, "/pred_");
    g_strlcpy(o.err, f->s->last_reload_error, sizeof(o.err));
    return o;
}

static void expect_refused(const char *id, const ReloadOutcome *o, const char *want1, const char *want2)
{
    check(o->rc == -ENOSYS, "%s refused before any teardown with -ENOSYS (rc=%d %s)", id, o->rc,
          strerror(o->rc < 0 ? -o->rc : 0));
    check(o->will_suspend == 0 && o->teardown == 0, "%s nothing suspended or torn down: willSuspend and the stop "
          "phase were not entered (%u / %u calls)", id, o->will_suspend, o->teardown);
    check(o->session_kept, "%s the current Session and library keep serving (vtable, Session and path unchanged)", id);
    check(strstr(o->err, want1) && (!want2 || strstr(o->err, want2)),
          "%s last_reload_error names the reason ('%s'%s%s): '%.300s'", id, want1, want2 ? ", '" : "",
          want2 ? want2 : "", o->err);
}

static void expect_proceeds(const char *id, const ReloadOutcome *o)
{
    /* The guard let it through: the reload reached willSuspend (the stub refuses there, -EBUSY, nothing torn down). */
    check(o->rc == -EBUSY && o->will_suspend == 1 && o->teardown == 0, "%s not refused by the guard: the reload "
          "reached willSuspend (rc=%d, willSuspend calls %u, stop phase %u)", id, o->rc, o->will_suspend, o->teardown);
    check(o->err[0] == '\0', "%s no pre-teardown refusal recorded (last_reload_error '%.200s')", id, o->err);
    check(o->session_kept, "%s the current Session keeps serving after willSuspend's refusal", id);
}

static void case_g1(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    check(o.query >= 1, "G-1 the guard read the predecessor's verdict page state (%u queries)", o.query);
    expect_refused("G-1 armed page + successor without qmu_a64_verdict_abi:", &o, "qmu_a64_verdict_abi", "armed");
    g_free(succ);
}

static void case_g2(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_abi0.so");
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("G-2 armed page + successor qmu_a64_verdict_abi() = 0:", &o, "qmu_a64_verdict_abi", "armed");
    g_free(succ);
}

static void case_g3(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_abi1.so");
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_proceeds("G-3 armed page + successor qmu_a64_verdict_abi() = 1:", &o);
    g_free(succ);
}

static void case_g4(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_unarmed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_proceeds("G-4 unarmed page + successor without qmu_a64_verdict_abi (unchanged):", &o);
    g_free(succ);
}

static void case_g5(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_noquery.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_proceeds("G-5 predecessor without qmu_a64_verdict_query (pre-G2) + old successor (unchanged):", &o);
    g_free(succ);
}

static void case_g6(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_error.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("G-6 unreadable page state + successor without qmu_a64_verdict_abi (fail closed):", &o,
                   "qmu_a64_verdict_query", "qmu_a64_verdict_abi");
    g_free(succ);
}

static void case_g7(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, QDP_RELOAD_RESET);
    expect_refused("G-7 armed page + unsupported successor, reload --reset:", &o, "qmu_a64_verdict_abi", "armed");
    g_free(succ);
}

/* G-8 (the 6d12233 shape): a successor path longer than the 512-byte last_reload_error keeps the reason. */
static void case_g8(void)
{
    GuardFixture f;
    char deep[700];
    size_t dl = (size_t)snprintf(deep, sizeof(deep), "%s", fixture);
    while (dl < 520) {
        size_t seg = 520 - dl;
        if (seg > 200) { seg = 200; }
        deep[dl++] = '/';
        memset(deep + dl, 'p', seg - 1);
        dl += seg - 1;
        deep[dl] = '\0';
        (void)mkdir(deep, 0700);
    }
    char *src = fixture_path("succ_noabi.so");
    char *succ = g_strdup_printf("%s/succ_noabi.so", deep);
    gchar *bytes = NULL;
    gsize len = 0;
    bool copied = g_file_get_contents(src, &bytes, &len, NULL) && g_file_set_contents(succ, bytes, (gssize)len, NULL);
    g_free(bytes);
    check(copied && strlen(succ) >= 511, "G-8 setup: unsupported successor at a %zu-byte path", strlen(succ));
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("G-8 long successor path:", &o, "qmu_a64_verdict_abi", "armed");
    check(strlen(o.err) <= 511, "G-8 the reason fits the field (%zu bytes)", strlen(o.err));
    g_free(src);
    g_free(succ);
}

/* L93 R3 (qdev-host lane/l93-intx-trigger-diag-20261206, audit HOLD 20261206T153423Z finding 2): the production
 * backend report (pvg_backend_report) after a production guard refusal whose last_reload_error holds an unescaped
 * apostrophe ("the guest's ..." / "the current Session's ...").  Report contract: the structured tokens, every
 * intx_* token among them, come before the first quoted free-text value (path=, banner='...', last_reload_error=
 * '...'), so a consumer that takes tokens only up to the first one holding a quote (qdev-host plugin_intx_tokens)
 * keeps all 13 intx_* tokens whatever the free text holds; the existing keys and value formats are unchanged and
 * " path=" is still the served library's key.  The INTx line is the plugin's own (pvg_irq_line_init as setup makes
 * it) with a failure history written into it as fixture state. */
static const char *const intx_keys[] = {
    "intx_fail_total=", "intx_fail_episode=", "intx_fail_open=", "intx_fail_in_episode=", "intx_fail_last_errno=",
    "intx_fail_last_path=", "intx_fail_last_seq=", "intx_fail_last_asserts=", "intx_asserted=", "intx_masked=",
    "intx_trigger_index=", "intx_line_gen=", "intx_fail_last_gen=", NULL,
};

/* the report's tokens (split on spaces, as every reader splits them): their count; tok[i] points into BUF */
static int report_tokens(char *buf, char **tok, int max)
{
    int n = 0;

    for (char *save = NULL, *t = strtok_r(buf, " ", &save); t && n < max; t = strtok_r(NULL, " ", &save)) {
        tok[n++] = t;
    }
    return n;
}

/* the index of the first token that begins with KEY (a "name=" prefix), or -1: how the readers find a token, by its
 * name (qdev-host plugin_report_field / plugin_intx_tokens, qdevctl _parse_backend_report, L153 tok) */
static int token_at(char *const *tok, int n, const char *key)
{
    for (int i = 0; i < n; i++) {
        if (!strncmp(tok[i], key, strlen(key))) {
            return i;
        }
    }
    return -1;
}

/* the token found by its name KEY ("name=", token_at) holds exactly VALUE: the whole value compared, not a prefix
 * (intx_fail_total=70 is not intx_fail_total=7; audit REWORK 20261220T073327Z finding 3) */
static bool token_is(char *const *tok, int n, const char *key, const char *value)
{
    const int i = token_at(tok, n, key);

    return i >= 0 && !strcmp(tok[i] + strlen(key), value);
}

/* The R3 report contract by token NAME, not adjacency: the readers locate every token by its name (see token_at), and
 * none reads a token by its neighbour, so B13-G4's gpu_* tokens between the intx_* tokens and path= (83adade) keep the
 * contract.  Order: handover_flush, the 13 intx_* tokens (in the producer's order, the line's values), the gpu_*
 * identity tokens, path= (its value WANT_PATH), the irq_* tokens, then the first token holding a quote. */
static void expect_report(const char *id, GuardFixture *f, const char *err_head, const char *want_path)
{
    char rep[4096] = "", tmp[4096], *tok[256];
    const char *q, *p, *r;
    int before = 0, after = 0, missing = 0, n, i_hf, i_path, i_irq, i_gpu, i_lost, i_q = -1, prev, order_bad = 0;
    bool quote_seen = false;

    r = pvg_backend_report(f->s, rep, sizeof(rep));
    check(r == rep, "%s the production backend report (%zu bytes)", id, strlen(rep));
    q = strchr(rep, '\'');
    g_strlcpy(tmp, rep, sizeof(tmp));
    n = report_tokens(tmp, tok, G_N_ELEMENTS(tok));
    for (int i = 0; i < n; i++) {
        if (!quote_seen && strchr(tok[i], '\'')) {
            i_q = i;
        }
        quote_seen |= strchr(tok[i], '\'') != NULL;
        if (!strncmp(tok[i], "intx_", 5)) {
            quote_seen ? after++ : before++;
        }
    }
    for (const char *const *k = intx_keys; *k; k++) {
        p = strstr(rep, *k);
        missing += !p || (q && p > q);
    }
    check(before == 13 && after == 0 && missing == 0 && q,
          "%s all 13 intx_* tokens come before the first quoted value (%d before, %d after, %d keys missing there)",
          id, before, after, missing);
    i_hf = token_at(tok, n, "handover_flush=");
    i_gpu = token_at(tok, n, "gpu_uuid=");
    i_lost = token_at(tok, n, "device_lost=");
    i_path = token_at(tok, n, "path=");
    i_irq = token_at(tok, n, "irq_msi_disabled_raises=");
    prev = i_hf;
    for (const char *const *k = intx_keys; *k; k++) {
        const int i = token_at(tok, n, *k);
        order_bad += i <= prev;
        prev = i;
    }
    {   /* the value predicate's negative control: a longer value or another flag value is no match */
        char neg0[] = "intx_fail_total=70", neg1[] = "handover_flush=2", neg2[] = "intx_line_gen=40";
        char *const negt[] = { neg0, neg1, neg2 };
        check(!token_is(negt, 3, "intx_fail_total=", "7") && !token_is(negt, 3, "handover_flush=", "0") &&
                  !token_is(negt, 3, "handover_flush=", "1") && !token_is(negt, 3, "intx_line_gen=", "4"),
              "%s the token value predicate is exact: intx_fail_total=70 is not 7, intx_line_gen=40 is not 4, "
              "handover_flush=2 is neither 0 nor 1", id);
    }
    check(i_hf >= 0 && order_bad == 0 && prev < i_gpu && i_gpu < i_lost && i_lost < i_path && i_path < i_irq &&
              i_irq < i_q && (token_is(tok, n, "handover_flush=", "0") || token_is(tok, n, "handover_flush=", "1")) &&
              token_is(tok, n, "intx_fail_total=", "7") && token_is(tok, n, "intx_trigger_index=", "intx") &&
              token_is(tok, n, "intx_line_gen=", "4") && token_is(tok, n, "intx_fail_last_gen=", "4"),
          "%s order by name: handover_flush 0|1 (%d: %s), the intx_* tokens with exactly the line's values (%d out of "
          "order, last %d), gpu_uuid (%d) .. device_lost (%d), path= (%d), irq_* (%d), the first quote (%d)", id, i_hf,
          i_hf >= 0 ? tok[i_hf] : "missing", order_bad, prev, i_gpu, i_lost, i_path, i_irq, i_q);
    check(i_path >= 0 && !strcmp(tok[i_path] + strlen("path="), want_path),
          "%s path= is one token, value '%s' (want '%s')", id, i_path >= 0 ? tok[i_path] + strlen("path=") : "missing",
          want_path);
    p = strstr(rep, " last_reload_error='");
    check(p && !strncmp(p + strlen(" last_reload_error='"), err_head, strlen(err_head)) &&
              rep[strlen(rep) - 1] == '\'' && strchr(p + strlen(" last_reload_error='"), '\'') < rep + strlen(rep) - 1,
          "%s the error text with its apostrophe is reported whole, last: '%.60s...'", id,
          p ? p + strlen(" last_reload_error='") : "missing");
}

static void report_line_state(GuardFixture *f)
{
    pthread_mutex_init(&f->s->irq_lock, NULL);
    pvg_irq_line_init(&f->s->irq_line, PVG_IRQ_MODE_INTX, NULL, NULL, NULL);
    f->s->irq_line.index = VFU_DEV_INTX_IRQ;
    f->s->irq_line.gen = 4;
    f->s->irq_line.intx.asserted = true;
    f->s->irq_line.intx.masked = true;
    f->s->irq_line.fail = (PvgIntxFail){ .total = 7, .episode = 2, .in_episode = 1, .last_seq = 1, .last_asserts = 1,
                                         .open = true, .last_err = EINVAL, .last_path = PVG_INTX_PATH_RAISE,
                                         .last_gen = 4 };
}

static void case_r3_guest(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    report_line_state(&f);
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("R3-1 armed page + unsupported successor:", &o, "the guest's arm64 verdict page is armed", NULL);
    expect_report("R3-1 report after the \"guest's\" refusal:", &f, "the guest's arm64 verdict page is armed",
                  f.s->qmu_path);
    g_free(succ);
}

static void case_r3_session(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_error.so")) { failures++; return; }
    report_line_state(&f);
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("R3-2 unreadable page state + unsupported successor:", &o,
                   "the current Session's arm64 verdict page state cannot be read", NULL);
    expect_report("R3-2 report after the \"Session's\" refusal:", &f,
                  "the current Session's arm64 verdict page state cannot be read", f.s->qmu_path);
    g_free(succ);
}

/* D-L165-PATH-QUOTE (option E; the oracle is the encoding rule as specified for the report contract, not this
 * implementation): path= is ONE token.  Its value is the served library's file with exactly these bytes written as
 * %XX (two upper-case hex digits): '%' (0x25), '\'' (0x27), every byte <= 0x20 and 0x7f; every other byte literal, so
 * a path without them is byte-identical to before.  No library: "?".  A value whose encoding does not fit the
 * report's bound (1023 bytes) is reported "?" (never cut: a cut value is a wrong rollback target), with one WARN line
 * for the device. */
static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* the decoding the contract defines: %XX (upper-case hex) is the byte; false for a '%' without two such digits */
static bool path_decode(const char *v, char *out, size_t len)
{
    size_t n = 0;

    for (const char *p = v; *p; p++) {
        int c = (unsigned char)*p;
        if (c == '%') {
            if (hexval(p[1]) < 0 || hexval(p[2]) < 0) {
                return false;
            }
            c = hexval(p[1]) * 16 + hexval(p[2]);
            p += 2;
        }
        if (n + 1 >= len) {
            return false;
        }
        out[n++] = (char)c;
    }
    out[n] = 0;
    return true;
}

/* the path= token's value of the production report (or "" without one), and the stderr lines holding NEEDLE that the
 * report call wrote (the fixture's device log goes to stderr: no host services, no log thread) */
static unsigned report_path(GuardFixture *f, char *val, size_t len, const char *needle)
{
    char rep[4096] = "", line[2048];
    unsigned lines = 0;
    FILE *tf = tmpfile();
    int saved;
    const char *p;

    fflush(stderr);
    saved = dup(2);
    if (tf) dup2(fileno(tf), 2);
    pvg_backend_report(f->s, rep, sizeof(rep));
    fflush(stderr);
    if (tf) {
        dup2(saved, 2);
        rewind(tf);
        while (fgets(line, sizeof(line), tf)) {
            lines += strstr(line, needle) != NULL;
        }
        fclose(tf);
    }
    close(saved);
    p = strstr(rep, " path=");
    val[0] = 0;
    if (p) {
        size_t n = strcspn(p + 6, " ");
        g_strlcpy(val, p + 6, MIN(n + 1, len));
    }
    return lines;
}

/* R3-3: a served library whose file name holds a space, an apostrophe, '%', a tab, a non-ASCII byte, 0x7f and a
 * newline: the R3 order by name holds (the irq_* tokens before the first quote), path= is one token with exactly the
 * specified bytes encoded, and it decodes to the file */
static void case_r3_path_bytes(void)
{
    static const char special[] = "/x/a b'c%d\t\xc3\xa9\x7f\n/libmlapi.so";
    static const char encoded[] = "/x/a%20b%27c%25d%09\xc3\xa9%7F%0A/libmlapi.so";
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so"), *keep, val[2048], dec[2048];
    if (!load_predecessor(&f, "pred_armed.so")) { failures++; return; }
    report_line_state(&f);
    ReloadOutcome o = reload_to(&f, succ, 0);
    expect_refused("R3-3 armed page + unsupported successor:", &o, "the guest's arm64 verdict page is armed", NULL);
    keep = f.s->qmu_path;
    f.s->qmu_path = g_strdup(special);
    expect_report("R3-3 report, the served file with special bytes:", &f, "the guest's arm64 verdict page is armed",
                  encoded);
    report_path(&f, val, sizeof(val), "\x01");
    check(path_decode(val, dec, sizeof(dec)) && !strcmp(dec, special),
          "R3-3 the path= value decodes to the served file (%s)", path_decode(val, dec, sizeof(dec)) ? "decoded" : "no");
    g_free(f.s->qmu_path);
    f.s->qmu_path = keep;
    g_free(succ);
}

/* R3-4: no library ("?"); every encoded byte class at the edges (0x01, 0x20, 0x7f, '%', '\'') next to literal
 * neighbours (0x21, 0x7e, 0x80, 0xff); the bound: an encoding of exactly 1023 bytes is reported whole, one byte more
 * gives "?" with one WARN line for the device however often the report is read */
static void case_r3_path_bound(void)
{
    GuardFixture f;
    char *keep, val[2048], big[1100];
    unsigned w1, w2;
    if (!load_predecessor(&f, "pred_unarmed.so")) { failures++; return; }
    keep = f.s->qmu_path;
    f.s->qmu_path = NULL;
    report_path(&f, val, sizeof(val), "\x01");
    check(!strcmp(val, "?"), "R3-4 no library: path=? (got '%s')", val);
    f.s->qmu_path = (char *)"/e/\x01\x20\x21\x7e\x7f\x80\xff%'.so";
    report_path(&f, val, sizeof(val), "\x01");
    {
        char *shown = g_strescape(val, NULL);   /* the log stays text */

        check(!strcmp(val, "/e/%01%20\x21\x7e%7F\x80\xff%25%27.so"), "R3-4 the byte classes at their edges: '%s'",
              shown);
        g_free(shown);
    }
    memset(big, 'a', sizeof(big));
    big[0] = '/';                        /* 993 literal bytes ... */
    memset(big + 993, ' ', 10);          /* ... and 10 encoded ones: 1023 bytes encoded */
    big[1003] = 0;
    f.s->qmu_path = big;
    w1 = report_path(&f, val, sizeof(val), "path=");
    check(strlen(val) == 1023 && !strncmp(val + 993, "%20%20%20", 9) && w1 == 0,
          "R3-4 an encoding of exactly 1023 bytes is reported whole (%zu bytes), no WARN (%u)", strlen(val), w1);
    big[1003] = 'z';                     /* 1024 bytes encoded */
    big[1004] = 0;
    w1 = report_path(&f, val, sizeof(val), "[WARN]");
    w2 = report_path(&f, val, sizeof(val), "[WARN]");
    check(!strcmp(val, "?") && w1 == 1 && w2 == 0,
          "R3-4 an encoding of 1024 bytes: path=? (got %zu bytes), one WARN line for the device (%u, then %u)",
          strlen(val), w1, w2);
    f.s->qmu_path = keep;
}

/* G-11 (D-L165-UNAVAILABLE-HOST-INGRESS, coordinator ruling 2026-12-19): an UNAVAILABLE device's Session (it refused a
 * reset, or a failed reload left it partly set up) is suspect, so the guard does not ask it: its page state counts as
 * unreadable (fail closed, as G-6), and an unsupported successor is refused before any change even though the stub's
 * page reads unarmed (an available device with this predecessor proceeds: G-4). */
static void case_g11(void)
{
    GuardFixture f;
    char *succ = fixture_path("succ_noabi.so");
    if (!load_predecessor(&f, "pred_unarmed.so")) { failures++; return; }
    f.s->device_unavailable = true;
    f.s->unavailable_reason = "reset_failed";
    ReloadOutcome o = reload_to(&f, succ, 0);
    check(o.query == 0, "G-11 the unavailable device's Session is not asked for its page state (%u queries)", o.query);
    expect_refused("G-11 unavailable device + successor without qmu_a64_verdict_abi (fail closed):", &o, "unavailable",
                   "qmu_a64_verdict_abi");
    check(f.s->device_unavailable, "G-11 the device stays unavailable");
    g_free(succ);
}

int main(int argc, char **argv)
{
    static void (*const cases[])(void) = { case_g1, case_g2, case_g3, case_g4, case_g5, case_g6, case_g7, case_g8,
                                           case_r3_guest, case_r3_session, case_g11, case_r3_path_bytes,
                                           case_r3_path_bound };
    unsigned bad_children = 0;

    if (argc < 2) {
        fprintf(stderr, "usage: %s FIXTURE_DIR\n", argv[0]);
        return 2;
    }
    fixture = argv[1];
    for (size_t i = 0; i < G_N_ELEMENTS(cases); i++) {
        fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) {
            alarm(20);
            cases[i]();
            printf("CASE G-%zu checks %u failures %u\n", i + 1, checks, failures);
            fflush(stdout);
            _exit(failures ? 1 : 0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
            bad_children++;
            if (!WIFEXITED(st)) {
                printf("FAIL G-%zu child ended abnormally (%s %d)\n", i + 1,
                       WIFSIGNALED(st) ? "signal" : "status", WIFSIGNALED(st) ? WTERMSIG(st) : st);
            }
        }
    }
    printf("%s: %u of %zu cases failed\n", bad_children ? "RED/FAIL" : "ALL PASS", bad_children, G_N_ELEMENTS(cases));
    return bad_children ? 1 : 0;
}
