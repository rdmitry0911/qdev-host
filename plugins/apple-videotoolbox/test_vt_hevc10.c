/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_vt_hevc10.c - which decoder start gets HEVC Main 10 (VT-SYNC-WAIT-REPORT; plugin `hevc10=0|1|auto`).
 *
 * The production path from the bytes of a dsta to the opened decoder: session engine, the plugin's rule (its source is
 * included here, its functions are static), stream core with a real Main 10 record. Double: the stream core is the
 * software one, set up with sw = 0 as a GPU's would be. No GPU, no guest. Exit 77 = no libx265 encoder here.
 *
 * HEVC10-01 auto, also when the args say nothing: Main 10 opens only for a dsta with the guest's report, asked anew each time
 * HEVC10-02 8-bit HEVC: opened as before, no question and no line in the log
 * HEVC10-03 hevc10=0 and hevc10=1 win over the report, and nothing is asked
 * HEVC10-04 backend=sw: as before auto (off unless hevc10=1), whatever the guest reports
 * HEVC10-05 only 0, 1 and auto as whole values of a whole token; anything else is off
 */
#include "apple-videotoolbox.c"
#include "test_lavc_util.h"

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_log[4096];
static void cap_log(void *host, int level, const char *fmt, ...)
{
    size_t n = strlen(g_log);
    va_list ap;
    (void)host;
    n += (size_t)snprintf(g_log + n, sizeof g_log - n, "<%d>", level);
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
}
static const qdp_host_ops g_ops = { .size = sizeof(qdp_host_ops), .log = cap_log };

static int g_dpba, g_err;   /* the host's answer to the dsta: Dpba seen, ,err */
static void cap_emit(void *ctx, const uint8_t *m, size_t n)
{
    aw_msg_view v;
    int32_t err;
    (void)ctx;
    if (aw_parse(m, n, &v) != AW_PARSE_OK) return;
    if (v.type == AW_MSG_DPBA) g_dpba++;
    if (v.type == AW_MSG_DSTA && aw_get_s32(&v, AW_KEY_ERR, &err) == AW_PARSE_OK) g_err = err;
}

static vt_dev g_d;
static void device(const char *args, int sw)
{
    aw_session_cfg cfg;
    if (g_d.engine) aw_engine_destroy(g_d.engine);
    if (g_d.lavc) vtpv_lavc_close(g_d.lavc);
    memset(&g_d, 0, sizeof g_d);
    g_d.host = &g_ops;
    if (vtpv_lavc_open(VTPV_LAVC_HW_NONE, NULL, &g_d.lavc, NULL, 0) != VTPV_OK) { printf("no stream core\n"); exit(1); }
    g_log[0] = 0;
    vt_hevc10_setup(&g_d, args, sw);
    memset(&cfg, 0, sizeof cfg);
    cfg.be = vtpv_lavc_backend(); cfg.be_ctx = g_d.lavc; cfg.emit = cap_emit;
    g_d.engine = aw_engine_create(&cfg);
}

static const uint8_t NONE[8] = { 0 }, YES[8] = { 'u', 'q', 'g', 'f', 0, 1, 0, 1 }, LATER[8] = { 'u', 'q', 'g', 'f', 0, 2, 0, 1 },
                     NOISE[8] = { 0x5a, 0x17, 0x99, 0x03, 0xe1, 0x42, 0x10, 0x7c };

/* A guest opens a session and starts it with this stream and header word: 1 opened, 0 refused as Apple's host refuses, -1 else.
 * g_log = the lines of the dsta. */
static int start(const stream *s, const uint8_t word[8])
{
    static uint8_t n_uuid;
    uint8_t uuid[16] = { 0xa0, ++n_uuid }, m[16384], fds[12288];
    aw_builder b;
    size_t fl = aw_imgdesc_build(fds, sizeof fds, AW_4CC('h','v','c','1'), 320, 240, AW_4CC('h','v','c','C'), s->extradata, s->extradata_len);
    if (!fl) return -1;
    aw_builder_init(&b, m, sizeof m);
    aw_build_header(&b, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, uuid, 100);
    if (aw_engine_deliver(g_d.engine, m, aw_build_finalize(&b)) != AW_NOERR) return -1;
    aw_builder_init(&b, m, sizeof m);
    aw_build_header(&b, AW_MSG_DSTA, AW_FLAG_GUEST_REQ, uuid, 101);
    aw_put_bytes(&b, AW_KEY_FDS, AW_VT_FDS, fds, fl);
    size_t n = aw_build_finalize(&b);
    memcpy(m + 0x28, word, 8);
    g_log[0] = 0; g_dpba = 0; g_err = 1;
    int32_t st = aw_engine_deliver(g_d.engine, m, n);
    int r = st != AW_NOERR ? -1 : g_dpba == 1 && g_err == 0 ? 1 : g_dpba == 0 && g_err == AW_ERR_UNSUPPORTED_FMT ? 0 : -1;
    aw_builder_init(&b, m, sizeof m);
    aw_build_header(&b, AW_MSG_MDEC, 0, uuid, 0);
    (void)aw_engine_deliver(g_d.engine, m, aw_build_finalize(&b));
    return r;
}

#define ADMITTED "<2>HEVC Main 10: admitted, the guest reports that its synchronous wait is repaired"
#define REFUSED  "<2>HEVC Main 10: refused, the guest decodes it in software (no report of a repaired synchronous wait)"

int main(void)
{
    stream m10, m8;
    int rc = make_stream("libx265", "bframes=0:keyint=4:log-level=error", AV_PIX_FMT_YUV420P10LE, 320, 240, 2, "r10", &m10);
    if (rc == 77) { printf("SKIP: no libx265\n"); return 77; }
    CHECK(rc == 0 && make_stream("libx265", "bframes=0:keyint=4:log-level=error", AV_PIX_FMT_YUV420P, 320, 240, 2, "r8", &m8) == 0, "streams");
    if (g_fail) return 1;

    static const char *const autos[] = { NULL, "", "backend=vaapi,render_node=/dev/dri/renderD128", "hevc10=auto", "gpu=0,hevc10=auto,irq=msix",
                                         "xhevc10=1", "render_node=/x/hevc10=1" };
    for (unsigned i = 0; i < sizeof autos / sizeof autos[0]; i++) {
        const char *a = autos[i] ? autos[i] : "(no args)";
        device(autos[i], 0);
        CHECK(!strcmp(g_log, "<2>stream core: HEVC Main 10 auto (for a guest that reports a repaired synchronous wait)"), "%s: %s", a, g_log);
        CHECK(start(&m10, NONE) == 0 && !strcmp(g_log, REFUSED), "HEVC10-01 %s: no report -> refused: %s", a, g_log);
        CHECK(start(&m10, YES) == 1 && !strcmp(g_log, ADMITTED), "HEVC10-01 %s: report -> opened: %s", a, g_log);
        CHECK(start(&m10, NONE) == 0 && !strcmp(g_log, REFUSED), "HEVC10-01 %s: the next one without a report -> refused: %s", a, g_log);
        CHECK(start(&m10, LATER) == 0 && start(&m10, NOISE) == 0, "HEVC10-01 %s: a later version, noise -> refused", a);
        CHECK(start(&m8, NONE) == 1 && !g_log[0] && start(&m8, YES) == 1 && !g_log[0], "HEVC10-02 %s: 8 bits: opened, no line: %s", a, g_log);
    }
    device("hevc10=1", 0);
    CHECK(!strcmp(g_log, "<2>stream core: HEVC Main 10 on ('x420'/'xf20' pools)"), "hevc10=1: %s", g_log);
    CHECK(start(&m10, NONE) == 1 && !g_log[0] && start(&m10, YES) == 1 && !g_log[0], "HEVC10-03 hevc10=1: always opened, nothing asked: %s", g_log);
    device("hevc10=0", 0);
    CHECK(!strcmp(g_log, "<2>stream core: HEVC Main 10 off (refused at dsta)"), "hevc10=0: %s", g_log);
    CHECK(start(&m10, YES) == 0 && !g_log[0] && start(&m8, YES) == 1, "HEVC10-03 hevc10=0: refused, nothing asked: %s", g_log);

    device("backend=sw", 1);
    CHECK(!strcmp(g_log, "<2>stream core: HEVC Main 10 off (refused at dsta)"), "backend=sw: %s", g_log);
    CHECK(start(&m10, YES) == 0 && !g_log[0] && start(&m8, NONE) == 1, "HEVC10-04 backend=sw: Main 10 refused, nothing asked: %s", g_log);
    device("backend=sw,hevc10=auto", 1);
    CHECK(start(&m10, YES) == 0 && !g_log[0], "HEVC10-04 backend=sw,hevc10=auto: the same: %s", g_log);
    device("backend=sw,hevc10=1", 1);
    CHECK(start(&m10, NONE) == 1 && !g_log[0], "HEVC10-04 backend=sw,hevc10=1: opened: %s", g_log);

    static const char *const bad[] = { "hevc10=automatic", "hevc10=auto-override", "hevc10=autox", "hevc10=auto ", "hevc10=AUTO", "hevc10=", "hevc10=2", "hevc10=10", "hevc10=01",
                                       "hevc10=1 worker=0", "hevc10=yes,hevc10=1" };
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        device(bad[i], 0);
        CHECK(!strcmp(g_log, "<1>hevc10= is 0, 1 or auto: anything else is taken as 0<2>stream core: HEVC Main 10 off (refused at dsta)"),
              "HEVC10-05 %s: %s", bad[i], g_log);
        CHECK(start(&m10, YES) == 0 && !g_log[0], "HEVC10-05 %s: off", bad[i]);
    }
    aw_engine_destroy(g_d.engine);
    vtpv_lavc_close(g_d.lavc);
    stream_free(&m10); stream_free(&m8);
    if (g_fail) { printf("FAILED: %d of %d checks\n", g_fail, g_checks); return 1; }
    printf("OK: %d checks of the Main 10 rule passed\n", g_checks);
    return 0;
}
