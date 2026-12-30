/* SPDX-License-Identifier: LicenseRef-osxpve-binary */
/*
 * test_vt_reset.c - the device ends a dead driver's video sessions (VIDEO-SESSION-LEAK-16).
 *
 * The plugin's own source is included (its functions are static); vt_setup runs on a real libvfio-user context, the driver's
 * register writes go through vt_bar0, QEMU's reset through the ops table in the host's order (quiesce, reset, resume).
 * Double: force_h264=1 stands for a decoder. No GPU, no guest, no client.
 *
 * VTR-01 status 0 written by the driver closes every session, says how many in one line and drops the undelivered messages
 * VTR-02 QEMU's reset does the same
 * VTR-03 neither says anything when no session is open; a status other than 0 closes nothing
 * VTR-04 an open that is refused reaches the host's log
 * (No ring is set up here: the replies stay in the device, and it logs a ring error for each. The checks name their own lines.)
 */
#include "apple-videotoolbox.c"

static int g_fail, g_checks;
#define CHECK(c, ...) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char g_log[8192];
static void cap_log(void *host, int level, const char *fmt, ...)
{
    size_t n = strlen(g_log);
    va_list ap;
    (void)host;
    if (level > 1) return;
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
}
static int no_irq(void *host, uint32_t sub) { (void)host; (void)sub; return 0; }
static const qdp_host_ops g_host = { .size = sizeof(qdp_host_ops), .irq_trigger = no_irq, .log = cap_log };

static void status(uint8_t v) { char b = (char)v; g_log[0] = 0; (void)vt_bar0(NULL, &b, 1, VT_CFG_COMMON + 0x14, true); }
static void open_sessions(vt_dev *d, unsigned n)
{
    pthread_mutex_lock(&d->m);
    for (unsigned i = 0; i < n; i++) {
        uint8_t m[256], u[16] = { 0xe0, (uint8_t)i, (uint8_t)(i >> 8), 1 };
        aw_builder b;
        aw_builder_init(&b, m, sizeof m);
        aw_build_header(&b, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u, 100 + i);
        CHECK(aw_engine_deliver(d->engine, m, aw_build_finalize(&b)) == AW_NOERR, "open %u", i);
    }
    pthread_mutex_unlock(&d->m);
}

static void run(const char *args, const char *sock)
{
    const qdp_device_ops *ops = qdp_plugin_v1();
    qdp_host_env env = { .size = sizeof env, .host_ops = &g_host };
    void *priv = NULL;
    vfu_ctx_t *ctx = vfu_create_ctx(VFU_TRANS_SOCK, sock, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx || ops->setup(ctx, args, &env, &priv) != 0) { CHECK(0, "%s: setup", args); return; }
    vt_dev *d = priv;

    status(0);
    CHECK(!g_log[0], "VTR-03 %s: status 0, nothing open: no line: %s", args, g_log);
    status(7);
    open_sessions(d, 3);
    CHECK(aw_engine_open_sessions(d->engine) == 3 && d->pend_count == 3, "%s: 3 open, 3 replies wait (%u)", args, d->pend_count);
    status(15);
    CHECK(aw_engine_open_sessions(d->engine) == 3 && !g_log[0], "VTR-03 %s: status 15 closes nothing", args);
    status(0);
    CHECK(aw_engine_open_sessions(d->engine) == 0 && d->pend_count == 0, "VTR-01 %s: %u open, %u messages", args, aw_engine_open_sessions(d->engine), d->pend_count);
    CHECK(!strcmp(g_log, "device status 0: closed 3 video sessions the guest had left open"), "VTR-01 %s: %s", args, g_log);

    open_sessions(d, 1);
    g_log[0] = 0;
    CHECK(ops->quiesce(priv) == 0 && ops->reset(priv, VFU_RESET_DEVICE) == 0, "VTR-02 %s: reset", args);
    ops->resume(priv);
    CHECK(aw_engine_open_sessions(d->engine) == 0 && d->pend_count == 0 &&
          !strcmp(g_log, "device reset: closed 1 video session the guest had left open"), "VTR-02 %s: %s", args, g_log);
    g_log[0] = 0;
    CHECK(ops->quiesce(priv) == 0 && ops->reset(priv, VFU_RESET_DEVICE) == 0 && !g_log[0], "VTR-03 %s: reset, nothing open: %s", args, g_log);
    ops->resume(priv);

    open_sessions(d, 16);
    CHECK(!strstr(g_log, "no place"), "VTR-04 %s: no such line while there are places: %s", args, g_log);
    {
        uint8_t m[256], u[16] = { 0xef };
        aw_builder b;
        aw_builder_init(&b, m, sizeof m);
        aw_build_header(&b, AW_MSG_PDEC, AW_FLAG_GUEST_REQ, u, 1);
        pthread_mutex_lock(&d->m);
        (void)aw_engine_deliver(d->engine, m, aw_build_finalize(&b));
        pthread_mutex_unlock(&d->m);
    }
    CHECK(strstr(g_log, "no place for another decoder") != NULL, "VTR-04 %s: %s", args, g_log);
    ops->teardown(priv);
    vfu_destroy_ctx(ctx);
}

int main(void)
{
    char dir[] = "/tmp/vt-reset-XXXXXX", sock[64];
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 1; }
    snprintf(sock, sizeof sock, "%s/s", dir);
    run("force_h264=1,render_node=/nonexistent,worker=1", sock);
    run("force_h264=1,render_node=/nonexistent,worker=0", sock);
    unlink(sock); rmdir(dir);
    if (g_fail) { printf("FAILED: %d of %d checks\n", g_fail, g_checks); return 1; }
    printf("OK: %d checks of the reset passed\n", g_checks);
    return 0;
}
