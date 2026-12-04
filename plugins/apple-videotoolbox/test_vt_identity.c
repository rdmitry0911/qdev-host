/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * test_vt_identity: the apple-videotoolbox plugin's PCI identity and interrupt resources per plugin args, as the
 * vfio-user client sees them (the real plugin .so, set up on a real libvfio-user context; an in-process client reads
 * config space and sends SET_IRQS).  No VM; no decode backend (render_node points nowhere, backend=vaapi), so no GPU.
 *
 * Reference contract (arm64, analysis/20261128-ARM64-PORT-SCOPE.md §9.6 (c)): the stock arm64e
 * AppleVideoToolboxParavirtualization 15.0.0 (25G83) binds AppleVirtIOPCITransport on IOPCIDevice with
 * IOPCIPrimaryMatch 0x1a03106b (vendor 0x106b, device 0x1a03).  The x86 eee1 guest kext matches 0xEEE21B36, the
 * plugin's default.  INTx is the line the guest uses when it does not enable MSI-X; its assert/deassert behaviour is
 * the shared pvg-intx state, tested in plugins/uniq-vgpu/pvg_intx_test.c.
 *
 * Usage: test_vt_identity PLUGIN.so [SCRATCH_DIR]
 *   VT_TEST_EXPECT_LAVC=0: the plugin is the no-libavcodec build (VT_LAVC=0); backend=sw must then leave the device
 *   without codecs (default 1: the libavcodec build, backend=sw opens the software stream core).
 *   VT_TEST_EXPECT_V4L2=0: the plugin is the VT_V4L2=0 build; backend=v4l2 must then leave the device without codecs.
 */
#define _GNU_SOURCE
#include "qdp.h"
#include "../uniq-vgpu/vfu_mini_client.h"

#include <dlfcn.h>
#include <pthread.h>
#ifdef VT_IDENTITY_V4L2_DOUBLE
#include "test_v4l2_double.h"
#endif
#include <stdarg.h>
#include <sys/eventfd.h>

static int failures, checks;
static void check(bool ok, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void check(bool ok, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    printf("%s: ", ok ? "PASS" : "FAIL");
    vprintf(fmt, ap);
    putchar('\n');
    va_end(ap);
    checks++;
    failures += !ok;
}

static vfu_ctx_t *g_ctx;
static int host_trigger(void *host, uint32_t sub)
{
    (void)host;
    return vfu_irq_trigger(g_ctx, sub) < 0 ? -EINVAL : 0;
}
static void host_frame(void *host, const qdp_frame_info *f) { (void)host; (void)f; }
static void host_cursor(void *host) { (void)host; }
/* every log line of the current case (levels <= 2), for the backend-selection checks */
static char g_log[16384];
static size_t g_log_len;
static void host_log(void *host, int level, const char *fmt, ...)
{
    va_list ap;
    (void)host;
    if (level > 2) return;
    va_start(ap, fmt);
    if (g_log_len < sizeof g_log - 1) {
        int n = vsnprintf(g_log + g_log_len, sizeof g_log - g_log_len, fmt, ap);
        if (n > 0) g_log_len += (size_t)n < sizeof g_log - g_log_len ? (size_t)n : sizeof g_log - 1 - g_log_len;
        if (g_log_len < sizeof g_log - 1) g_log[g_log_len++] = '\n';
        g_log[g_log_len] = 0;
    }
    va_end(ap);
    if (getenv("VT_TEST_LOG")) {
        va_start(ap, fmt);
        vfprintf(stderr, fmt, ap);
        fputc('\n', stderr);
        va_end(ap);
    }
}
static const qdp_host_ops host_ops = { .size = sizeof(qdp_host_ops), .host = NULL, .irq_trigger = host_trigger,
                                       .frame_ready = host_frame, .cursor_changed = host_cursor, .log = host_log };

typedef struct { const qdp_device_ops *ops; const char *path; const char *args; void *priv; int ready, rc;
                 pthread_mutex_t m; pthread_cond_t c; pthread_t thread; } Srv;

static void *srv_main(void *arg)
{
    Srv *s = arg;
    qdp_host_env env = { .size = sizeof(env), .host_ops = &host_ops };
    int r;

    g_ctx = vfu_create_ctx(VFU_TRANS_SOCK, s->path, 0, NULL, VFU_DEV_TYPE_PCI);
    s->rc = g_ctx ? s->ops->setup(g_ctx, s->args, &env, &s->priv) : -errno;
    if (s->rc == 0 && vfu_realize_ctx(g_ctx) < 0) s->rc = -errno;
    pthread_mutex_lock(&s->m);
    s->ready = 1;
    pthread_cond_signal(&s->c);
    pthread_mutex_unlock(&s->m);
    if (s->rc < 0) return NULL;
    if (vfu_attach_ctx(g_ctx) < 0) return NULL;
    do {
        r = vfu_run_ctx(g_ctx);
    } while (r >= 0 || errno == EINTR || errno == EAGAIN || errno == EBUSY);
    if (s->ops->teardown) s->ops->teardown(s->priv);
    vfu_destroy_ctx(g_ctx);
    g_ctx = NULL;
    return NULL;
}

static int run_case(const qdp_device_ops *ops, const char *dir, const char *args, uint8_t cfg[256], Srv *s)
{
    static int n;
    static char path[108];

    snprintf(path, sizeof(path), "%s/vt-id-%d.sock", dir, n++);
    unlink(path);
    g_log_len = 0;
    g_log[0] = 0;
    *s = (Srv){ .ops = ops, .path = path, .args = args };
    pthread_mutex_init(&s->m, NULL);
    pthread_cond_init(&s->c, NULL);
    pthread_create(&s->thread, NULL, srv_main, s);
    pthread_mutex_lock(&s->m);
    while (!s->ready) pthread_cond_wait(&s->c, &s->m);
    pthread_mutex_unlock(&s->m);
    if (s->rc < 0) {
        pthread_join(s->thread, NULL);
        unlink(path);
        return s->rc;
    }
    vfu_mini_connect(path);
    rd_cfg(cfg);
    return 0;
}

static void end_case(Srv *s)
{
    close(sock);
    sock = -1;
    pthread_join(s->thread, NULL);   /* the server's run loop ends with the connection; teardown runs there */
    unlink(s->path);
}

int main(int argc, char **argv)
{
    const char *so = argc > 1 ? argv[1] : "build/apple-videotoolbox.so";
    const char *dir = argc > 2 ? argv[2] : "/tmp";
    void *h = dlopen(so, RTLD_NOW | RTLD_LOCAL);
    qdp_plugin_v1_fn entry;
    const qdp_device_ops *ops;
    uint8_t cfg[256];
    Srv s;
    int efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);

    if (!h || !(entry = (qdp_plugin_v1_fn)dlsym(h, "qdp_plugin_v1")) || !(ops = entry())) {
        fprintf(stderr, "dlopen %s: %s\n", so, dlerror());
        return 2;
    }
    const char *nogpu = "render_node=/nonexistent/renderD999,backend=vaapi,worker=0";
    char args[256];

    /* default: the x86 eee1 identity, MSI-X, INTx pin as before */
    snprintf(args, sizeof(args), "%s", nogpu);
    if (run_case(ops, dir, args, cfg, &s) < 0) { check(false, "setup with default args (rc %d)", s.rc); return 1; }
    check((cfg[0] | cfg[1] << 8) == 0x1b36 && (cfg[2] | cfg[3] << 8) == 0xeee2 && vfu_mini_has_cap(cfg, 0x11) &&
          cfg[0x3d] == 1, "default: 1b36:eee2 (x86 guest kext IOPCIPrimaryMatch 0xEEE21B36), MSI-X capability, INTA#");
    check(set_irqs(VFIO_PCI_MSIX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_TRIGGER, VFIO_IRQ_SET_DATA_EVENTFD, efd) == 0 &&
          vfu_irq_trigger_index(g_ctx) == VFU_DEV_MSIX_IRQ, "default: MSI-X eventfd accepted");
    check(rd(0, 0x1000, 1) == 0, "default: ISR status reads 0 (MSI-X in use)");
    end_case(&s);

    /* arm64: Apple's identity, irq=auto */
    snprintf(args, sizeof(args), "%s,vendor-id=0x106b,device-id=0x1a03,irq=auto", nogpu);
    if (run_case(ops, dir, args, cfg, &s) < 0) { check(false, "setup with vendor-id/device-id/irq=auto"); return 1; }
    check((cfg[0] | cfg[1] << 8) == 0x106b && (cfg[2] | cfg[3] << 8) == 0x1a03 &&
          (cfg[0x2c] | cfg[0x2d] << 8) == 0x106b && (cfg[0x2e] | cfg[0x2f] << 8) == 0x1a03,
          "vendor-id=0x106b,device-id=0x1a03: config 106b:1a03 (stock arm64e IOPCIPrimaryMatch 0x1a03106b), subsystem the same");
    check(vfu_mini_has_cap(cfg, 0x11) && cfg[0x3d] == 1, "irq=auto: MSI-X capability and INTA#");
    check(set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_TRIGGER, VFIO_IRQ_SET_DATA_EVENTFD, efd) == 0 &&
          vfu_irq_trigger_index(g_ctx) == VFU_DEV_INTX_IRQ, "irq=auto: INTx eventfd accepted (guest without MSI-X)");
    check(set_irqs(VFIO_PCI_INTX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_UNMASK, VFIO_IRQ_SET_DATA_NONE, -1) == 0,
          "irq=auto: INTx UNMASK (DATA_NONE) accepted; the plugin registered the IRQ-state callback");
    check(rd(0, 0x1000, 1) == 0, "irq=auto: ISR status 0 with nothing raised");
    end_case(&s);

    /* irq=intx: no MSI-X */
    snprintf(args, sizeof(args), "%s,vendor-id=0x106b,device-id=0x1a03,irq=intx", nogpu);
    if (run_case(ops, dir, args, cfg, &s) < 0) { check(false, "setup with irq=intx"); return 1; }
    check(!vfu_mini_has_cap(cfg, 0x11) && vfu_mini_has_cap(cfg, 0x09) && cfg[0x3d] == 1,
          "irq=intx: no MSI-X capability, the virtio vendor capabilities, INTA#");
    check(set_irqs(VFIO_PCI_MSIX_IRQ_INDEX, VFIO_IRQ_SET_ACTION_TRIGGER, VFIO_IRQ_SET_DATA_EVENTFD, efd) < 0,
          "irq=intx: the client cannot set MSI-X eventfds");
    end_case(&s);

    /* VT-SW-SELECT-01 (user decision 2026-12-02, apple-virgl analysis/20261202-PLAN-VIDEO-ARM64.md): backend=sw is the
     * libavcodec stream core on the host CPU, chosen only explicitly; a hardware backend that is unavailable never
     * falls back to it. threads= belongs to backend=sw only. No GPU is touched by any of these cases. */
    {
        const char *swbase = "render_node=/nonexistent/renderD999,worker=0,vendor-id=0x106b,device-id=0x1a03,irq=auto";
        const bool lavc = !getenv("VT_TEST_EXPECT_LAVC") || strcmp(getenv("VT_TEST_EXPECT_LAVC"), "0") != 0;
        snprintf(args, sizeof(args), "%s,backend=sw", swbase);
        if (run_case(ops, dir, args, cfg, &s) < 0) {
            check(false, "backend=sw: setup (rc %d)", s.rc);
        } else if (!lavc) {
            /* the no-libavcodec build: the defined refusal state - setup succeeds, the device advertises no codecs */
            check(strstr(g_log, "backend=sw needs libavcodec") != NULL && strstr(g_log, "no backend)") != NULL &&
                  !strstr(g_log, "software decode on the host CPU") && !strstr(g_log, "VA-API") && !strstr(g_log, "CUDA"),
                  "backend=sw without libavcodec (VT_LAVC=0): no codecs, no other backend tried");
            end_case(&s);
        } else {
            check(strstr(g_log, "stream decode (libavcodec, software)") != NULL &&
                  strstr(g_log, "software decode on the host CPU (backend=sw, slice threads 1)") != NULL &&
                  !strstr(g_log, "VA-API") && !strstr(g_log, "CUDA"),
                  "backend=sw: the software stream core, 1 slice thread by default, no hardware backend tried");
            check((cfg[0] | cfg[1] << 8) == 0x106b && (cfg[2] | cfg[3] << 8) == 0x1a03,
                  "backend=sw: the arm64 identity 106b:1a03 is unchanged");
            end_case(&s);
            snprintf(args, sizeof(args), "%s,backend=sw,threads=0", swbase);
            if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=sw,threads=0: setup (rc %d)", s.rc);
            else {
                check(strstr(g_log, "slice threads 0 = libavcodec's choice") != NULL, "backend=sw,threads=0: libavcodec's choice");
                end_case(&s);
            }
            snprintf(args, sizeof(args), "%s,backend=sw,threads=6", swbase);
            if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=sw,threads=6: setup (rc %d)", s.rc);
            else {
                check(strstr(g_log, "slice threads 6)") != NULL, "backend=sw,threads=6: 6 slice threads");
                end_case(&s);
            }
        }
        /* an unavailable hardware backend stays without codecs: never the software core */
        snprintf(args, sizeof(args), "%s", nogpu);
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=vaapi without a render node: setup (rc %d)", s.rc);
        else {
            check(!strstr(g_log, "software") && strstr(g_log, "no backend") != NULL,
                  "backend=vaapi without a render node: no backend, no software fallback");
            end_case(&s);
        }
        snprintf(args, sizeof(args), "%s,threads=2", nogpu);
        check(run_case(ops, dir, args, cfg, &s) < 0, "threads=2 with backend=vaapi: setup refused (sw only)");
        snprintf(args, sizeof(args), "%s,backend=sw,threads=65", swbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=sw,threads=65: setup refused (0..64)");
        snprintf(args, sizeof(args), "%s,backend=sw,threads=x", swbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=sw,threads=x: setup refused");
        /* QMAC ruling 20261202T121730Z (VT-SW-ARGS-01): keys match whole key=value tokens, and a value is validated whole.
         * (a) backend=sw inside another argument's value has no authority: the backend key says vaapi. */
        snprintf(args, sizeof(args), "render_node=/nonexistent/backend=sw,backend=vaapi,worker=0");
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=sw inside render_node's value: setup (rc %d)", s.rc);
        else {
            check(!strstr(g_log, "software") && strstr(g_log, "no backend)") != NULL,
                  "render_node=/nonexistent/backend=sw,backend=vaapi: VA-API selected, no backend, not the software core");
            end_case(&s);
        }
        /* (b) an over-long threads value is refused, not truncated into a valid one */
        snprintf(args, sizeof(args), "backend=sw,threads=0000000000000000junk,worker=0");
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=sw,threads=0000000000000000junk: setup refused");
        snprintf(args, sizeof(args), "%s,backend=sw,threads=+4", swbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=sw,threads=+4: setup refused (decimal digits only)");
        /* (c) an over-long backend value is refused, not truncated */
        snprintf(args, sizeof(args), "%s,backend=swswswswswswswswsw", swbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=swswswswswswswswsw (over-long): setup refused");
    }

    /* VT-V4L2-SELECT-01 (L22 B1, apple-virgl analysis/20261204-L22-LAPTOP-HW-VIDEO-PLAN.md): backend=v4l2 is the V4L2
     * stateful hardware decoder at v4l2_dev= (default /dev/video0), chosen only explicitly; an unusable node leaves the
     * device without codecs - never another backend, never software. v4l2_dev= belongs to backend=v4l2 only and is
     * validated whole (VT-SW-ARGS-01). No decoder is opened for streaming by any of these cases. */
    {
        const char *vbase = "render_node=/nonexistent/renderD999,worker=0,vendor-id=0x106b,device-id=0x1a03,irq=auto";
        const bool v4l2 = !getenv("VT_TEST_EXPECT_V4L2") || strcmp(getenv("VT_TEST_EXPECT_V4L2"), "0") != 0;
        snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=/dev/nonexistent-l22-video", vbase);
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2 (missing node): setup (rc %d)", s.rc);
        else {
            check((v4l2 ? strstr(g_log, "V4L2 decoder unavailable: open /dev/nonexistent-l22-video") != NULL
                        : strstr(g_log, "backend=v4l2 needs the V4L2 build") != NULL) &&
                  strstr(g_log, "no backend)") != NULL && !strstr(g_log, "software") && !strstr(g_log, "VA-API") &&
                  !strstr(g_log, "CUDA") && !strstr(g_log, "NVDEC") && !strstr(g_log, "legacy"),
                  v4l2 ? "backend=v4l2 with a missing node: no codecs, no other backend tried, no software fallback"
                       : "backend=v4l2 in the VT_V4L2=0 build: no codecs, no other backend tried");
            check((cfg[0] | cfg[1] << 8) == 0x106b && (cfg[2] | cfg[3] << 8) == 0x1a03,
                  "backend=v4l2: the arm64 identity 106b:1a03 is unchanged");
            end_case(&s);
        }
        if (v4l2) {
            /* a node that is not a decoder (/dev/null: QUERYCAP fails) is refused the same way */
            snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=/dev/null", vbase);
            if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2,v4l2_dev=/dev/null: setup (rc %d)", s.rc);
            else {
                check(strstr(g_log, "/dev/null: not a multiplanar mem2mem device") != NULL &&
                      strstr(g_log, "no backend)") != NULL && !strstr(g_log, "software") && !strstr(g_log, "VA-API"),
                      "backend=v4l2,v4l2_dev=/dev/null: not a decoder, no codecs, no fallback");
                end_case(&s);
            }
        }
        snprintf(args, sizeof(args), "%s,v4l2_dev=/dev/video0", nogpu);
        check(run_case(ops, dir, args, cfg, &s) < 0, "v4l2_dev= with backend=vaapi: setup refused (backend=v4l2 only)");
        snprintf(args, sizeof(args), "%s,backend=sw,v4l2_dev=/dev/video0", vbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "v4l2_dev= with backend=sw: setup refused");
        snprintf(args, sizeof(args), "%s,backend=v4l2,threads=2", vbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "threads=2 with backend=v4l2: setup refused (sw only)");
        snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=video0", vbase);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=v4l2,v4l2_dev=video0 (not a /dev/ path): setup refused");
        snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=/dev/%0100d", vbase, 0);
        check(run_case(ops, dir, args, cfg, &s) < 0, "backend=v4l2 with a 105-byte v4l2_dev (over-long): setup refused");
        snprintf(args, sizeof(args), "%s,backend=v4l2x", vbase);
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2x: setup (rc %d)", s.rc);
        else {
            check(!strstr(g_log, "V4L2"), "backend=v4l2x (not v4l2): the V4L2 backend is not selected");
            end_case(&s);
        }
        /* an empty v4l2_dev= is the default (the JSON field's promise), with any backend */
        snprintf(args, sizeof(args), "%s,v4l2_dev=", nogpu);
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "v4l2_dev= (empty) with backend=vaapi: setup (rc %d)", s.rc);
        else {
            check(!strstr(g_log, "V4L2"), "v4l2_dev= (empty) with backend=vaapi: accepted as unset, V4L2 not selected");
            end_case(&s);
        }
        /* force_h264=1 (the decoder-selection stub) is never advertised for an explicit backend=v4l2 */
        snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=/dev/nonexistent-l22-video,force_h264=1", vbase);
        if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2,force_h264=1: setup (rc %d)", s.rc);
        else {
            check(strstr(g_log, "no backend)") != NULL && !strstr(g_log, "advertising a fallback H.264 decoder") &&
                  (!v4l2 || strstr(g_log, "force_h264=1 ignored with backend=v4l2") != NULL),
                  "backend=v4l2 with force_h264=1 and no usable node: no codecs, the selection stub not advertised");
            end_case(&s);
        }
#ifdef VT_IDENTITY_V4L2_DOUBLE
        /* The plugin's own V4L2 backend on the V4L2 boundary double (test_v4l2_double.c, installed through the
         * plugin's vtpv_v4l2_set_sys): the plugin-level open of a usable decoder, its up-line, and the cleanup when a
         * later argument refuses the setup. No device is touched. */
        void (*set_sys)(const vtpv_v4l2_sys *) = (void (*)(const vtpv_v4l2_sys *))dlsym(h, "vtpv_v4l2_set_sys");
        int (*live)(void) = (int (*)(void))dlsym(h, "vtpv_v4l2_live");
        if (v4l2 && set_sys && live) {
            v4d_reset(NULL);
            set_sys(v4d_sys());
            snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=", vbase);
            if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2,v4l2_dev= (double): setup (rc %d)", s.rc);
            else {
                check(strstr(g_log, "V4L2 stateful decoder /dev/video0 (backend=v4l2)") != NULL &&
                      strstr(g_log, "coded frame sizes 96x96..4096x4096 (device max 8192x8192, step 1x1), drain yes") != NULL &&
                      strstr(g_log, "stream decode (V4L2 stateful hardware decoder)") != NULL && live() == 1,
                      "backend=v4l2 with an empty v4l2_dev= (double): /dev/video0, the decoder's enumerated domain and drain in "
                      "the up-line, one device handle");
                end_case(&s);
                check(live() == 0 && v4d_get_stats()->opens == v4d_get_stats()->closes,
                      "backend=v4l2 (double): teardown closes the backend (handles %d, fds %d/%d)", live(),
                      v4d_get_stats()->opens, v4d_get_stats()->closes);
            }
            snprintf(args, sizeof(args), "%s,backend=v4l2,threads=2", vbase);
            check(run_case(ops, dir, args, cfg, &s) < 0 && live() == 0 && v4d_get_stats()->opens == v4d_get_stats()->closes,
                  "backend=v4l2,threads=2 (double; the decoder probe succeeds first): setup refused and the backend owner "
                  "closed (handles %d)", live());
            /* V4L2-ADMIT-02 (B1b): a decoder with decode-order output says so in the up-line; without, the r2 text */
            {
                v4d_cfg oc;
                memset(&oc, 0, sizeof oc);
                oc.dec_order = 1; oc.driver = VTPV_V4L2_ORDER_DRIVER;
                v4d_reset(&oc);
                snprintf(args, sizeof(args), "%s,backend=v4l2", vbase);
                if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2 (double, decode order): setup (rc %d)", s.rc);
                else {
                    check(strstr(g_log, "reordering streams on decode-order output") != NULL &&
                          strstr(g_log, "drain yes, decode order yes") != NULL,
                          "backend=v4l2 (double with the display-delay controls): the up-line names decode-order output");
                    end_case(&s);
                }
                v4d_reset(NULL);
                if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2 (double, no decode order): setup (rc %d)", s.rc);
                else {
                    check(strstr(g_log, "non-reordering streams only (pic_order_cnt_type 2)") != NULL &&
                          strstr(g_log, "decode order no") != NULL,
                          "backend=v4l2 (double without the controls): non-reordering streams only");
                    end_case(&s);
                }
            }
            set_sys(NULL);
            /* VT_TEST_V4L2_LIVE=/dev/videoN: the same plugin-level open on a live decoder node (opened, probed, closed;
             * no decoder session, no stream) */
            const char *ln = getenv("VT_TEST_V4L2_LIVE");
            if (ln && *ln) {
                char want[200];
                snprintf(args, sizeof(args), "%s,backend=v4l2,v4l2_dev=%s", vbase, ln);
                snprintf(want, sizeof want, "V4L2 stateful decoder %s (backend=v4l2)", ln);
                if (run_case(ops, dir, args, cfg, &s) < 0) check(false, "backend=v4l2 live %s: setup (rc %d)", ln, s.rc);
                else {
                    const char *fs = strstr(g_log, "frame sizes ");
                    check(strstr(g_log, want) != NULL && fs && live() == 1, "backend=v4l2 live %s: the plugin opens the decoder: %.*s",
                          ln, fs ? (int)strcspn(fs, "\n") : 0, fs ? fs : "");
                    end_case(&s);
                    check(live() == 0, "backend=v4l2 live %s: teardown closes the backend", ln);
                }
            }
        } else if (v4l2) {
            check(false, "the plugin exports vtpv_v4l2_set_sys / vtpv_v4l2_live");
        }
#endif
    }

    /* bad args refuse setup */
    snprintf(args, sizeof(args), "%s,irq=msi-x", nogpu);
    check(run_case(ops, dir, args, cfg, &s) < 0, "irq=msi-x (unknown): setup refused");
    snprintf(args, sizeof(args), "%s,vendor-id=0xffff", nogpu);
    check(run_case(ops, dir, args, cfg, &s) < 0, "vendor-id=0xffff: setup refused");

    printf("test_vt_identity: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
