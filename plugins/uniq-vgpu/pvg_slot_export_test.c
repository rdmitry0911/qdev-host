/* L118 U6b-1 DISP-SLOT-EXPORT-01: the uniq-vgpu plugin as the client of each display port's frames (QMetal
 * DISP-PORT-FRAMES-01 U3/U3b) and as the producer of each guest display slot's scanout for the host (qdp v5
 * get_scanout_port / frame_ready_port).
 *
 * The production uniq-vgpu.c is compiled in (as pvg_display_sleep_contract_test.c does).  Its device loop
 * (pvg_loop_thread) and render workers (pvg_render_thread) run; the production callbacks are delivered the way QMetal
 * delivers them: mode_change_port as a client-queue job on the device loop, new_frame_signal_port and
 * render_frame_complete_port from a QMetal thread inside the Session's host work, done_port from the encoding worker.
 * Boundary doubles, explicit in scope: the qmu_* calls the display path makes (mode targets, owned frame
 * prepare / encode / terminal read / release, the frame-signal acknowledgement, host work, the slot attach exports) and
 * the host's services (frame_ready, frame_ready_port, log).  No GPU, guest, Session, host process or monitor: this is
 * not E2E evidence and not a QMetal test.
 *
 * Oracle (independent of this implementation):
 * - QMetal DISP-PORT-FRAMES-01 R2 / DISP-PORT-CURRENT-01 R2 (lane L124 U3 R2, U3b R2, U3c R2:
 *   origin/lane/l124-u3c-disp-port-wake-20261207 @ d85ead9f8, include/qmu/qmetal_unified.h, qmu_owned_display_frame.h):
 *   the per-port callbacks are a separate record, qmu_display_port_callbacks (abi_magic
 *   QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC, abi_version QMU_DISPLAY_PORT_CALLBACKS_ABI_VERSION, struct_size), given to
 *   qmu_create_extended_display_ports(); qmu_extended_callbacks is unchanged.  A member set in the record receives
 *   every port's events, port 0's included, and the legacy member none (the frame family {present_frame,
 *   frame_completed, render_frame_complete} as a whole); unset, the legacy member gets port 0 only.  Per port k:
 *   new_frame_signal(k) -> qmu_vk_prepare_owned_display_frame_port(vk, k, target_k, done_port, ...) on port k's own
 *   target, published with qmu_display_publish_mode_target_port(vk, k, w, h) (each port its own physical target; the
 *   legacy qmu_display_publish_mode_target is port 0's, and a slot must not re-version it); done_port(ctx, k, terminal,
 *   completion) names k; the terminal read selects port k's frame.  The legacy prepare serves port 0 only.  The frame
 *   signal is acknowledged (qmu_vk_consume_current_frame_signal) inside the callback.
 * - qdp.h v5 (this unit): get_scanout_port(port) is false for port 0, a port at or past the port count, or when the
 *   plugin exports no slot frames; true with enabled false while the slot shows nothing; frame_ready_port(port)
 *   announces each new frame (and each change to "nothing") of a slot; QDP_F_SCANOUT_RETAIN2 per port.
 * - unit brief U6b-1: per-port variants are registered only with display-ports > 1 and only when the backend has the
 *   per-port API and the host frame_ready_port (else refused, logged); port 0 and every port that stays attached
 *   behave as before; a detached slot exports nothing.
 *
 *  SE-01 display-ports 3, per-port API, a v5 host: a qmu_display_port_callbacks record (its ABI prefix) with
 *        mode_change, new_frame_signal and render_frame_complete; the cursor, present_frame, frame_completed and
 *        live-takeover members unset (they stay legacy-only)
 *  SE-02 no record with display-ports 1, without qmu_vk_prepare_owned_display_frame_port, without
 *        qmu_create_extended_display_ports or qmu_display_publish_mode_target_port, or with a host without
 *        frame_ready_port; the last three are logged
 *  SE-03 get_scanout_port: false for 0, 3, 16, UINT32_MAX; true and disabled for slots 1 and 2 before any mode; false
 *        for every port when slot frames are not exported
 *  SE-04 mode_change_port(1, 64x32): one target at 64x32 published for port 1 (qmu_display_publish_mode_target_port,
 *        never port 0's legacy publish), a black 64x32 surface in a memfd of its own (not port 0's),
 *        frame_ready_port(1); port 0 untouched
 *  SE-05 mode_change_port(2, 32x16): a second target and memfd, distinct from port 1's
 *  SE-06 new_frame_signal_port(1): acknowledged inside the callback; prepare_port(port 1, port 1's target); never the
 *        legacy prepare; done_port's frame read on port 1's target into slot 1's buffer and published with
 *        frame_ready_port(1); terminal and prepared frames released; port 0 untouched
 *  SE-07 port 0 through the per-port members: new_frame_signal_port(0) uses the legacy prepare on port 0's target and
 *        publishes with frame_ready; mode_change_port(0, ...) is port 0's mode path; render_frame_complete_port(0)
 *        reaches port 0's compatibility path, render_frame_complete_port(1) is dropped
 *  SE-08 signals while a slot frame is in flight merge: one more frame after it, not one per signal
 *  SE-09 mode_change_port(1, 0x0) puts slot 1 to sleep (disabled, frame_ready_port); the mode again wakes it on its
 *        target (no new target for the same size)
 *  SE-10 a frame whose port changed mode before it completed is not shown
 *  SE-11 display_detach(1): port 1's target released, slot 1 disabled with frame_ready_port(1), later signals prepare
 *        nothing
 *  SE-12 a device reset's display release: slot 2's target released, slot 2 disabled with frame_ready_port(2)
 *  SE-13 a larger mode on a slot keeps the buffers the host holds (RETAIN2) until it fetched the new ones
 *  SE-14 every CPU write into a slot buffer (a mode's black fill, QMetal's read of a frame) lies inside a dma-buf
 *        DMA_BUF_IOCTL_SYNC START|WRITE .. END|WRITE that ends before that slot's frame_ready_port (the writer-side
 *        bracket of qdev-host 67e0b339 KMS-ZC-CACHE-01 R2, applied to the slots' buffers; Linux uapi dma-buf.h,
 *        Documentation/driver-api/dma-buf.rst "CPU Access to DMA Buffer Objects"); needs /dev/udmabuf
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
/* SE-14: the plugin's dma-buf CPU-access brackets (KMS-ZC-CACHE-01 R2, qdev-host 67e0b339) are observed at its ioctl
 * calls, as pvg_scanout_cache_contract_test.c observes them */
static int slot_test_ioctl(int fd, unsigned long req, ...);
#define ioctl slot_test_ioctl
/* Stop setup immediately after host-service admission; no real PCI device is touched. */
#define vfu_pci_init slot_test_vfu_pci_init
#include "uniq-vgpu.c"
#undef vfu_pci_init
#undef ioctl
#include <sys/wait.h>

static unsigned slot_test_pci_calls;
int slot_test_vfu_pci_init(vfu_ctx_t *ctx, vfu_pci_type_t type, int header, int revision)
{
    (void)ctx; (void)type; (void)header; (void)revision;
    slot_test_pci_calls++;
    errno = EIO;
    return -1;
}

static pthread_mutex_t block = PTHREAD_MUTEX_INITIALIZER;
static int brackets_open;              /* START | WRITE issued, END not yet */
static unsigned brackets_done;         /* END | WRITE after a START since the last frame_ready_port */
static unsigned bracket_ends_unpaired;
static int slot_test_ioctl(int fd, unsigned long req, ...)
{
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (req == DMA_BUF_IOCTL_SYNC) {
        const struct dma_buf_sync *sy = arg;
        pthread_mutex_lock(&block);
        if (sy->flags & DMA_BUF_SYNC_END) {
            if (brackets_open > 0) { brackets_open--; brackets_done++; } else { bracket_ends_unpaired++; }
        } else if (sy->flags & DMA_BUF_SYNC_WRITE) {
            brackets_open++;
        }
        pthread_mutex_unlock(&block);
    }
    return ioctl(fd, req, arg);
}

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

/* ------------------------------------------------------------------ the host double */
static pthread_mutex_t hlock = PTHREAD_MUTEX_INITIALIZER;
static unsigned ready0, ready_port[17];
static uint64_t seq_port[17];
static GString *hlog;
/* SE-14: at each announcement, the brackets completed since the previous one and those still open */
static unsigned ann_done[17], ann_open[17];
static void announce_brackets(uint32_t slot)
{
    pthread_mutex_lock(&block);
    ann_done[slot] = brackets_done; ann_open[slot] = (unsigned)brackets_open;
    brackets_done = 0;
    pthread_mutex_unlock(&block);
}
static void h_frame_ready(void *host, const qdp_frame_info *f)
{
    (void)host; (void)f;
    announce_brackets(0);
    pthread_mutex_lock(&hlock); ready0++; pthread_mutex_unlock(&hlock);
}
static void h_frame_ready_port(void *host, uint32_t port, const qdp_frame_info *f)
{
    (void)host;
    announce_brackets(port < 16 ? port : 16);
    pthread_mutex_lock(&hlock);
    ready_port[port < 16 ? port : 16]++;
    seq_port[port < 16 ? port : 16] = f->seq;
    pthread_mutex_unlock(&hlock);
}
static int h_irq_trigger(void *host, uint32_t index) { (void)host; (void)index; return 0; }
static void h_cursor_changed(void *host) { (void)host; }
static void ann(uint32_t port, unsigned *done, unsigned *open)
{
    pthread_mutex_lock(&block); *done = ann_done[port]; *open = ann_open[port]; pthread_mutex_unlock(&block);
}
static void h_log(void *host, int level, const char *fmt, ...)
{
    va_list ap;
    (void)host; (void)level;
    pthread_mutex_lock(&hlock);
    va_start(ap, fmt);
    g_string_append_vprintf(hlog, fmt, ap);
    va_end(ap);
    pthread_mutex_unlock(&hlock);
}
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = h_frame_ready, .log = h_log,
                             .frame_ready_port = h_frame_ready_port };
/* a host before U6b-1: its qdp_host_ops ends at log */
static qdp_host_ops hops_old = { .size = offsetof(qdp_host_ops, frame_ready_port), .frame_ready = h_frame_ready,
                                 .log = h_log };
static unsigned rp(uint32_t port) { pthread_mutex_lock(&hlock); unsigned n = ready_port[port]; pthread_mutex_unlock(&hlock); return n; }
static unsigned r0(void) { pthread_mutex_lock(&hlock); unsigned n = ready0; pthread_mutex_unlock(&hlock); return n; }
static bool log_has(const char *needle)
{
    pthread_mutex_lock(&hlock);
    bool r = strstr(hlog->str, needle) != NULL;
    pthread_mutex_unlock(&hlock);
    return r;
}

/* ------------------------------------------------------------------ the QMetal doubles */
typedef struct ttarget { uint32_t id, w, h, port; bool by_port, released; } ttarget;
typedef struct tframe {
    int kind;                      /* 1 prepared, 2 terminal */
    bool legacy;
    uint32_t port;
    void *ctx;
    qmu_owned_display_done done;
    void (*done_port)(void *, uint32_t, qmu_owned_display_frame *, const qmu_render_frame_completion *);
    ttarget *target;
} tframe;
static pthread_mutex_t qlock = PTHREAD_MUTEX_INITIALIZER;
static ttarget *targets[64];
static unsigned ntargets, consumes, legacy_prepares, port_prepares[17], copies, releases, encodes;
static ttarget *last_prepare_target[17];
static ttarget *last_copy_target;
static uint32_t last_copy_w, last_copy_h, last_copy_stride, copy_value = 0x11223344;
static bool hold;                  /* completions wait for complete_held() */
static tframe *held_frames[16];
static unsigned nheld;
static int done_port_override = -1;
static bool slot_attached[16];

static struct qmu_vulkan_ctx *d_get_vulkan(qmu_session *session) { (void)session; return (struct qmu_vulkan_ctx *)0x1000; }
static qmu_session_work *d_current_work(qmu_session *s) { (void)s; return (qmu_session_work *)0x2000; }
static qmu_session_work *d_acquire_work(qmu_session *s) { (void)s; return (qmu_session_work *)0x2000; }
static qmu_session_work *d_retain_work(qmu_session_work *w) { return w; }
static void d_release_work(qmu_session_work *w) { (void)w; }
static void d_invoke_work(qmu_session_work *w, void (*fn)(void *), void *ctx) { (void)w; fn(ctx); }
static void d_consume(struct qmu_vulkan_ctx *vk) { (void)vk; pthread_mutex_lock(&qlock); consumes++; pthread_mutex_unlock(&qlock); }
static qmu_status d_publish(qmu_vulkan_ctx *vk, uint32_t w, uint32_t h, qmu_display_target **next)
{
    (void)vk;
    ttarget *t = g_new0(ttarget, 1);
    pthread_mutex_lock(&qlock);
    t->id = ++ntargets; t->w = w; t->h = h;
    targets[t->id % 64] = t;
    pthread_mutex_unlock(&qlock);
    *next = (qmu_display_target *)t;
    return QMU_OK;
}
/* qmu_display_publish_mode_target_port: port `port`'s own target (QMU_INVALID_ARGUMENT at or past the port count) */
static unsigned port_publishes[17];
static qmu_status d_publish_port(struct qmu_vulkan_ctx *vk, uint32_t port, uint32_t w, uint32_t h,
                                 struct qmu_display_target **next)
{
    qmu_display_target *t = NULL;
    *next = NULL;
    if (port >= 3) return QMU_INVALID_ARGUMENT;
    (void)d_publish(vk, w, h, &t);
    pthread_mutex_lock(&qlock);
    ((ttarget *)t)->port = port; ((ttarget *)t)->by_port = true; port_publishes[port]++;
    pthread_mutex_unlock(&qlock);
    *next = (struct qmu_display_target *)t;
    return QMU_OK;
}
/* qmu_create_extended_display_ports: never reached here (no Session is created); present or absent per case */
static qmu_session *d_create_ports(const qmu_extended_config *cfg, const qmu_extended_callbacks *c,
                                   const struct qmu_display_port_callbacks *p)
{
    (void)cfg; (void)c; (void)p; return NULL;
}
static void d_target_release(qmu_display_target *t) { if (t) ((ttarget *)t)->released = true; }
static int d_prepare(qmu_vulkan_ctx *vk, qmu_display_target *t, qmu_owned_display_done done, void *ctx,
                     qmu_owned_display_frame **out)
{
    (void)vk;
    tframe *f = g_new0(tframe, 1);
    f->kind = 1; f->legacy = true; f->port = 0; f->ctx = ctx; f->done = done; f->target = (ttarget *)t;
    pthread_mutex_lock(&qlock); legacy_prepares++; last_prepare_target[0] = f->target; pthread_mutex_unlock(&qlock);
    *out = (qmu_owned_display_frame *)f;
    return 1;
}
static int d_prepare_port(struct qmu_vulkan_ctx *vk, uint32_t port, struct qmu_display_target *t,
                          void (*done_port)(void *, uint32_t, qmu_owned_display_frame *,
                                            const qmu_render_frame_completion *),
                          void *ctx, qmu_owned_display_frame **out)
{
    (void)vk;
    *out = NULL;
    if (port >= 3 || !done_port) return -1;
    tframe *f = g_new0(tframe, 1);
    f->kind = 1; f->port = port; f->ctx = ctx; f->done_port = done_port; f->target = (ttarget *)t;
    pthread_mutex_lock(&qlock); port_prepares[port]++; last_prepare_target[port] = f->target; pthread_mutex_unlock(&qlock);
    *out = (qmu_owned_display_frame *)f;
    return 1;
}
static void complete(tframe *p)
{
    tframe *t = g_new0(tframe, 1);
    qmu_render_frame_completion c = { .frame_expected = 1 };

    t->kind = 2; t->port = p->port; t->target = p->target;
    if (p->legacy) {
        p->done(p->ctx, (qmu_owned_display_frame *)t, &c);
    } else {
        p->done_port(p->ctx, done_port_override >= 0 ? (uint32_t)done_port_override : p->port,
                     (qmu_owned_display_frame *)t, &c);
    }
}
static int d_encode(qmu_owned_display_frame *f)
{
    tframe *p = (tframe *)f, *keep = g_memdup2(p, sizeof(*p));   /* the prepared reference is released after return */
    bool h;

    pthread_mutex_lock(&qlock);
    encodes++;
    h = hold && nheld < G_N_ELEMENTS(held_frames);
    if (h) held_frames[nheld++] = keep;
    pthread_mutex_unlock(&qlock);
    if (!h) { complete(keep); g_free(keep); }
    return 1;
}
static void complete_held(void)
{
    tframe *list[16];
    unsigned n;

    pthread_mutex_lock(&qlock);
    n = nheld; memcpy(list, held_frames, sizeof(list)); nheld = 0; hold = false;
    pthread_mutex_unlock(&qlock);
    for (unsigned i = 0; i < n; i++) { complete(list[i]); g_free(list[i]); }
}
static qmu_status d_copy(qmu_owned_display_frame *f, qmu_display_target *t, void *pixels, uint32_t w, uint32_t h,
                         uint32_t stride, qmu_render_frame_completion *out)
{
    (void)f;
    pthread_mutex_lock(&qlock);
    copies++; last_copy_target = (ttarget *)t; last_copy_w = w; last_copy_h = h; last_copy_stride = stride;
    uint32_t v = copy_value;
    pthread_mutex_unlock(&qlock);
    memset(out, 0, sizeof(*out));
    if (!t) return QMU_OK;                       /* a nil receiver: no pixels */
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) ((uint32_t *)((uint8_t *)pixels + (size_t)y * stride))[x] = v;
    out->pixels = pixels; out->width = w; out->height = h; out->stride = stride; out->frame_expected = 1;
    return QMU_OK;
}
static void d_frame_release(qmu_owned_display_frame *f)
{
    if (!f) return;
    pthread_mutex_lock(&qlock); releases++; pthread_mutex_unlock(&qlock);
    g_free(f);
}
static qmu_status d_get_attached(qmu_session *s, uint32_t port, bool *attached)
{
    (void)s; *attached = port < 16 && slot_attached[port]; return QMU_OK;
}
static qmu_status d_detach(qmu_session *s, uint32_t port) { (void)s; if (port < 16) slot_attached[port] = false; return QMU_OK; }
static qmu_status d_attach(qmu_session *s, uint32_t port, const qmu_display_mode *m, uint32_t n,
                           const qmu_display_descriptor *d)
{
    (void)s; (void)m; (void)n; (void)d; if (port < 16) slot_attached[port] = true; return QMU_OK;
}
static unsigned q(unsigned *v) { pthread_mutex_lock(&qlock); unsigned n = *v; pthread_mutex_unlock(&qlock); return n; }

/* ------------------------------------------------------------------ the fixture */
static struct pvg_qmu_vt vt;
static pthread_t loop, render[PVG_RENDER_THREADS];
static qmu_display_port_callbacks pcb;   /* the per-port record pvg_create_session gives the Session */

/* port_api: 1 the full per-port API; 0 no qmu_vk_prepare_owned_display_frame_port; 2 no
 * qmu_create_extended_display_ports; 3 no qmu_display_publish_mode_target_port */
static PvgState *create_state(uint32_t ports, int port_api, const qdp_host_ops *host)
{
    PvgState *s = calloc(1, sizeof(*s));
    ttarget *t0;

    if (!s || pvg_scanout_init(s, 64 * 64 * 4)) { perror("pvg_scanout_init"); exit(2); }
    s->display_ports = ports;
    s->display_published = true; s->fb_width = 32; s->fb_height = 32; s->fb_stride = 128;
    s->display_width = 32; s->display_height = 32;
    s->rendering_frame_width = 32; s->rendering_frame_height = 32;
    s->qmu_dev = (qmu_session *)(uintptr_t)1;   /* reaches QMetal only through the doubles in vt */
    s->host_ops = host; s->log_to_host = true; pvg_atomic_set(&s->host_open, 1);
    memset(&vt, 0, sizeof(vt));
    vt.session_get_vulkan = d_get_vulkan;
    vt.session_current_host_work = d_current_work;
    vt.session_acquire_host_work = d_acquire_work;
    vt.session_retain_host_work = d_retain_work;
    vt.session_release_host_work = d_release_work;
    vt.session_invoke_host_work = d_invoke_work;
    vt.vk_consume_current_frame_signal = d_consume;
    vt.display_publish_mode_target = d_publish;
    vt.display_target_release = d_target_release;
    vt.vk_prepare_owned_display_frame = d_prepare;
    vt.vk_prepare_owned_display_frame_port = port_api ? d_prepare_port : NULL;
    vt.create_extended_display_ports = port_api && port_api != 2 ? d_create_ports : NULL;
    vt.display_publish_mode_target_port = port_api && port_api != 3 ? d_publish_port : NULL;
    vt.vk_encode_submit_owned_display_frame = d_encode;
    vt.display_copy_selected_current_target = d_copy;
    vt.owned_display_frame_release = d_frame_release;
    vt.display_get_attached = d_get_attached;
    vt.display_attach = d_attach;
    vt.display_detach = d_detach;
    pvg_qvt = &vt;
    (void)d_publish(NULL, 32, 32, (qmu_display_target **)&t0);   /* port 0's mode target */
    s->display_target = (struct qmu_display_target *)t0;
    pthread_mutex_init(&s->loop_lock, NULL); pthread_cond_init(&s->loop_cond, NULL);
    pthread_mutex_init(&s->render_lock, NULL); pthread_cond_init(&s->render_cond, NULL);
    pvg_slots_output_init(s);
    if (pthread_create(&loop, NULL, pvg_loop_thread, s)) { perror("pthread_create"); exit(2); }
    for (int i = 0; i < PVG_RENDER_THREADS; i++)
        if (pthread_create(&render[i], NULL, pvg_render_thread, s)) { perror("pthread_create"); exit(2); }
    /* the per-port record as pvg_create_session fills it (garbage first: the plugin must set every member) */
    memset(&pcb, 0x5a, sizeof(pcb));
    pvg_display_callbacks(s, &pcb);
    return s;
}

/* the record names none of its members (what pvg_create_session gives qmu_create_extended instead) */
static bool pcb_empty(void)
{
    return !pcb.mode_change && !pcb.new_frame_signal && !pcb.render_frame_complete && !pcb.present_frame &&
           !pcb.frame_completed && !pcb.cursor_glyph && !pcb.cursor_move && !pcb.cursor_show &&
           !pcb.display_live_takeover;
}

static void noop_call(void *opaque) { (void)opaque; }
static void drain(PvgState *s) { pvg_loop_run_sync(s, noop_call, NULL); }
/* QMetal's client queue delivers the per-port mode_change as a device-loop job */
typedef struct { PvgState *s; uint32_t port, w, h; } ModeArg;
static void mode_call(void *opaque)
{
    ModeArg *a = opaque;
    if (pcb.mode_change) pcb.mode_change(a->s, a->port, a->w, a->h, 0, 0);
}
static void qmode(PvgState *s, uint32_t port, uint32_t w, uint32_t h) { ModeArg a = { s, port, w, h }; pvg_loop_run_sync(s, mode_call, &a); }
/* a QMetal thread signals the port's current frame */
static void qsignal(PvgState *s, uint32_t port) { if (pcb.new_frame_signal) pcb.new_frame_signal(s, port); }
static bool wait_for(bool (*cond)(void *), void *arg)
{
    for (int i = 0; i < 400; i++) {
        if (cond(arg)) return true;
        g_usleep(5000);
    }
    return cond(arg);
}
typedef struct { uint32_t port; unsigned n; } WaitArg;
static bool ready_reached(void *opaque) { WaitArg *w = opaque; return w->port ? rp(w->port) >= w->n : r0() >= w->n; }
static bool scan(PvgState *s, uint32_t port, qdp_scanout *o) { memset(o, 0x5a, sizeof(*o)); return pvg_get_scanout_port(s, port, o); }
static uint32_t px(const qdp_scanout *o)
{
    uint32_t v = 0;
    if (pread(o->fd, &v, 4, o->offset) != 4) return 0xdeadbeef;
    return v;
}

static void destroy_state(PvgState *s)
{
    pthread_mutex_lock(&s->render_lock); s->render_stop = true;
    pthread_cond_broadcast(&s->render_cond); pthread_mutex_unlock(&s->render_lock);
    for (int i = 0; i < PVG_RENDER_THREADS; i++) pthread_join(render[i], NULL);
    pthread_mutex_lock(&s->loop_lock); s->loop_stop = true;
    pthread_cond_signal(&s->loop_cond); pthread_mutex_unlock(&s->loop_lock);
    pthread_join(loop, NULL);
    pvg_qvt = NULL;
    /* the memfds and maps are left to process exit (every case runs in its own child) */
}

/* ------------------------------------------------------------------ cases */
/* A host with the complete original v2 service prefix must reach normal setup even though it has no optional
 * frame_ready_port.  A PCI-init double then fails deliberately, so this observes the real setup boundary without a
 * GPU, Session or real PCI device.  A prefix truncated inside a required member must still be rejected. */
static void case_old_host_setup(void)
{
    qdp_host_ops old = hops_old;
    qdp_host_env env = { .size = sizeof(env), .host_ops = &old };
    void *priv = NULL;
    int rc;

    old.irq_trigger = h_irq_trigger;
    old.cursor_changed = h_cursor_changed;
    old.size = offsetof(qdp_host_ops, log) + sizeof(old.log) - 1;
    rc = pvg_setup(NULL, "display-ports=1", &env, &priv);
    check(rc == -ENOTSUP && !priv && slot_test_pci_calls == 0,
          "SE-15 truncated required host-service prefix refused before PCI setup");

    old.size = offsetof(qdp_host_ops, frame_ready_port);
    rc = pvg_setup(NULL, "display-ports=1", &env, &priv);
    check(rc == -EIO && !priv && slot_test_pci_calls == 1,
          "SE-15 original host-service prefix admitted to PCI setup (injected EIO, no optional slot callback)");
}

static void case_registration(void)
{
    PvgState *s = create_state(3, 1, &hops);
    check(s->slot_frames && pcb.abi_magic == QMU_DISPLAY_PORT_CALLBACKS_ABI_MAGIC &&
          pcb.abi_version == QMU_DISPLAY_PORT_CALLBACKS_ABI_VERSION && pcb.struct_size == sizeof(pcb),
          "SE-01 display-ports 3: a qmu_display_port_callbacks record with its ABI prefix");
    check(pcb.mode_change == pvg_mode_change_port && pcb.new_frame_signal == pvg_new_frame_signal_port &&
          pcb.render_frame_complete == pvg_render_frame_complete_port,
          "SE-01 the record's mode_change, new_frame_signal and render_frame_complete are the per-port handlers");
    check(!pcb.cursor_glyph && !pcb.cursor_move && !pcb.cursor_show && !pcb.present_frame && !pcb.frame_completed &&
          !pcb.display_live_takeover,
          "SE-01 cursor, present_frame, frame_completed and live takeover unset in the record: legacy-only (port 0)");
    destroy_state(s);
}

static void case_not_registered(void)
{
    PvgState *s = create_state(1, 1, &hops);
    qdp_scanout o;
    check(!s->slot_frames && pcb_empty(), "SE-02 display-ports 1: no per-port member (port 0 exactly as before)");
    check(!scan(s, 1, &o), "SE-03 display-ports 1: get_scanout_port(1) false");
    destroy_state(s);

    g_string_truncate(hlog, 0);
    s = create_state(3, 0, &hops);
    check(!s->slot_frames && pcb_empty() && log_has("qmu_vk_prepare_owned_display_frame_port"),
          "SE-02 without qmu_vk_prepare_owned_display_frame_port: not registered, logged");
    check(!scan(s, 1, &o) && !scan(s, 2, &o), "SE-03 slot frames not exported: get_scanout_port(1), (2) false");
    destroy_state(s);

    g_string_truncate(hlog, 0);
    s = create_state(3, 2, &hops);
    check(!s->slot_frames && pcb_empty() && log_has("qmu_create_extended_display_ports"),
          "SE-02 without qmu_create_extended_display_ports: not registered, logged");
    destroy_state(s);

    g_string_truncate(hlog, 0);
    s = create_state(3, 3, &hops);
    check(!s->slot_frames && pcb_empty() && log_has("qmu_display_publish_mode_target_port"),
          "SE-02 without qmu_display_publish_mode_target_port: not registered, logged");
    destroy_state(s);

    g_string_truncate(hlog, 0);
    s = create_state(3, 1, &hops_old);
    check(!s->slot_frames && pcb_empty() && log_has("frame_ready_port"),
          "SE-02 a host without frame_ready_port: not registered, logged");
    destroy_state(s);
}

static void case_slot_frames(void)
{
    PvgState *s = create_state(3, 1, &hops);
    qdp_scanout o, o0, o1, o2;
    WaitArg w;

    /* SE-03 */
    bool refused = !scan(s, 0, &o) && !scan(s, 3, &o) && !scan(s, 16, &o) && !scan(s, UINT32_MAX, &o);
    check(refused, "SE-03 get_scanout_port false for ports 0, 3, 16, UINT32_MAX");
    bool b1 = scan(s, 1, &o1), b2 = scan(s, 2, &o2);
    check(b1 && b2 && !o1.enabled && !o2.enabled, "SE-03 slots 1 and 2 before any mode: true, disabled");

    /* SE-04 */
    unsigned t0 = q(&ntargets), f1 = rp(1), z0 = r0(), pub1 = q(&port_publishes[1]);
    struct qmu_display_target *port0_target = s->display_target;
    qdp_scanout before0;
    (void)pvg_get_scanout(s, &before0);
    qmode(s, 1, 64, 32);
    ttarget *tg1 = targets[(t0 + 1) % 64];
    check(q(&ntargets) == t0 + 1 && tg1 && tg1->w == 64 && tg1->h == 32 && (void *)tg1 != (void *)port0_target,
          "SE-04 mode_change_port(1, 64x32): one target at 64x32, not port 0's");
    check(tg1 && tg1->by_port && tg1->port == 1 && q(&port_publishes[1]) == pub1 + 1,
          "SE-04 the target is published for port 1 (qmu_display_publish_mode_target_port), not by port 0's legacy "
          "publish");
    b1 = scan(s, 1, &o1);
    check(b1 && o1.enabled && o1.width == 64 && o1.height == 32 && o1.stride == 256 && o1.pixman_format == PIXMAN_x8r8g8b8 &&
          o1.fd >= 0 && o1.fd != s->scan.fd && px(&o1) == 0, "SE-04 slot 1: a black 64x32 surface (stride 256) in its "
          "own memfd (fd %d, port 0's %d)", o1.fd, s->scan.fd);
    check(rp(1) == f1 + 1 && r0() == z0 && s->display_target == port0_target && s->fb_width == 32,
          "SE-04 frame_ready_port(1) once; port 0 untouched (frame_ready %u, its target and mode kept)", r0() - z0);
    {
        unsigned done, open;
        ann(1, &done, &open);
        check(done >= 1 && open == 0, "SE-14 the black fill of slot 1 is inside a DMA_BUF_SYNC START..END that ended "
              "before frame_ready_port(1) (%u bracket(s), %u open)", done, open);
    }
    (void)pvg_get_scanout(s, &o0);
    check(o0.fd == before0.fd && o0.width == before0.width && o0.offset == before0.offset, "SE-04 port 0's scanout "
          "unchanged");

    /* SE-05 */
    qmode(s, 2, 32, 16);
    ttarget *tg2 = targets[(t0 + 2) % 64];
    b2 = scan(s, 2, &o2);
    check(tg1 && tg2 && tg2 != tg1 && tg2->w == 32 && tg2->h == 16 && !tg1->released && b2 && o2.enabled &&
          o2.width == 32 && o2.height == 16 && o2.fd != o1.fd && o2.fd != s->scan.fd,
          "SE-05 mode_change_port(2, 32x16): its own target and memfd, port 1's kept");

    /* SE-06 */
    unsigned c0 = q(&consumes), lp = q(&legacy_prepares), pp1 = q(&port_prepares[1]), rel = q(&releases);
    copy_value = 0x11223344;
    f1 = rp(1); z0 = r0();
    uint64_t seq_before = seq_port[1];
    qsignal(s, 1);
    unsigned c_in = q(&consumes);
    w = (WaitArg){ 1, f1 + 1 };
    bool got = wait_for(ready_reached, &w);
    drain(s);
    check(c_in == c0 + 1, "SE-06 new_frame_signal_port(1) acknowledged inside the callback");
    check(q(&port_prepares[1]) == pp1 + 1 && last_prepare_target[1] == tg1 && q(&legacy_prepares) == lp,
          "SE-06 prepare_port(1) on port 1's own target; the legacy prepare not called");
    b1 = scan(s, 1, &o);
    check(got && last_copy_target == tg1 && last_copy_w == 64 && last_copy_h == 32 && last_copy_stride == 256 && b1 &&
          o.enabled && o.fd == o1.fd && o.offset != o1.offset && px(&o) == 0x11223344 && seq_port[1] > seq_before,
          "SE-06 the frame read on port 1's target into slot 1's buffer and announced (frame_ready_port, seq %" PRIu64
          " -> %" PRIu64 ")", seq_before, seq_port[1]);
    check(q(&releases) == rel + 2 && r0() == z0, "SE-06 prepared and terminal frames released (%u); port 0 untouched",
          q(&releases) - rel);
    {
        unsigned done, open;
        ann(1, &done, &open);
        check(done >= 1 && open == 0 && bracket_ends_unpaired == 0, "SE-14 QMetal's read into slot 1's buffer is "
              "inside a DMA_BUF_SYNC START..END that ended before frame_ready_port(1) (%u bracket(s), %u open)", done,
              open);
    }

    /* SE-07 */
    unsigned pp0 = q(&port_prepares[0]);
    lp = q(&legacy_prepares); z0 = r0();
    copy_value = 0x0a0b0c0d;
    qsignal(s, 0);
    w = (WaitArg){ 0, z0 + 1 };
    got = wait_for(ready_reached, &w);
    drain(s);
    (void)pvg_get_scanout(s, &o0);
    check(got && q(&legacy_prepares) == lp + 1 && last_prepare_target[0] == (ttarget *)port0_target &&
          q(&port_prepares[0]) == pp0 && o0.enabled && px(&o0) == 0x0a0b0c0d,
          "SE-07 new_frame_signal_port(0): the legacy prepare on port 0's target, published with frame_ready");
    qmode(s, 0, 48, 40);
    check(s->fb_width == 48 && s->fb_height == 40 && s->display_target != port0_target,
          "SE-07 mode_change_port(0, 48x40): port 0's mode path (its mode and target)");
    {
        uint8_t pix[48 * 40 * 4];
        memset(pix, 0x7e, sizeof(pix));
        qmu_render_frame_completion c = { .pixels = pix, .width = 48, .height = 40, .stride = 192, .frame_expected = 1 };
        z0 = r0(); f1 = rp(1);
        s->rendering_frame_width = 48; s->rendering_frame_height = 40;
        if (pcb.render_frame_complete) pcb.render_frame_complete(s, 1, &c);
        drain(s);
        check(r0() == z0 && rp(1) == f1, "SE-07 render_frame_complete_port(1): dropped (no port 0 or slot frame)");
        if (pcb.render_frame_complete) pcb.render_frame_complete(s, 0, &c);
        drain(s);
        (void)pvg_get_scanout(s, &o0);
        check(r0() == z0 + 1 && px(&o0) == 0x7e7e7e7e, "SE-07 render_frame_complete_port(0): port 0's compatibility "
              "frame");
    }

    /* SE-08 */
    pp1 = q(&port_prepares[1]); f1 = rp(1);
    unsigned e0 = q(&encodes);
    pthread_mutex_lock(&qlock); hold = true; pthread_mutex_unlock(&qlock);
    qsignal(s, 1);
    drain(s);
    for (int i = 0; i < 200 && q(&encodes) == e0; i++) g_usleep(5000);
    qsignal(s, 1); qsignal(s, 1);
    drain(s);
    g_usleep(20000);
    unsigned in_flight = q(&port_prepares[1]) - pp1;
    complete_held();                               /* the first completes; the merged signals chain one more */
    w = (WaitArg){ 1, f1 + 2 };
    got = wait_for(ready_reached, &w);
    drain(s);
    g_usleep(20000);
    drain(s);
    check(in_flight == 1 && got && q(&port_prepares[1]) - pp1 == 2, "SE-08 three signals, one in flight: %u prepare "
          "while in flight, %u in all (want 1, 2)", in_flight, q(&port_prepares[1]) - pp1);

    /* SE-09 */
    unsigned nt = q(&ntargets);
    f1 = rp(1);
    qmode(s, 1, 0, 0);
    b1 = scan(s, 1, &o);
    check(b1 && !o.enabled && rp(1) == f1 + 1, "SE-09 mode_change_port(1, 0x0): slot 1 asleep (disabled), announced");
    qmode(s, 1, 64, 32);
    b1 = scan(s, 1, &o);
    check(b1 && o.enabled && o.width == 64 && rp(1) == f1 + 2 && q(&ntargets) == nt && tg1 && !tg1->released,
          "SE-09 the mode again wakes it on the same target (no new target)");

    /* SE-10 */
    pp1 = q(&port_prepares[1]);
    unsigned cp = q(&copies);
    e0 = q(&encodes);
    pthread_mutex_lock(&qlock); hold = true; pthread_mutex_unlock(&qlock);
    copy_value = 0x55555555;
    qsignal(s, 1);
    drain(s);
    for (int i = 0; i < 200 && q(&encodes) == e0; i++) g_usleep(5000);
    qmode(s, 1, 80, 40);
    ttarget *tg1b = targets[(nt + 1) % 64];
    complete_held();
    g_usleep(30000);
    drain(s);
    b1 = scan(s, 1, &o);
    check(tg1 && tg1->released && tg1b && tg1b->w == 80 && q(&copies) == cp && b1 && o.enabled && o.width == 80 &&
          o.height == 40 && px(&o) == 0, "SE-10 a frame of the old mode is not shown after mode_change_port(1, 80x40) "
          "(the old target released, the 80x40 surface black)");

    /* SE-13 (before the detach): a larger mode keeps the buffers the host holds */
    {
        qdp_scanout h1, h2;
        bool a = scan(s, 1, &h1);
        int fd_old = h1.fd;
        qmode(s, 1, 512, 256);                       /* more than the buffers hold: a new memfd generation */
        bool still = fcntl(fd_old, F_GETFD) >= 0;
        bool b = scan(s, 1, &h2);
        check(a && b && h2.enabled && h2.width == 512 && h2.fd != fd_old && still,
              "SE-13 512x256 on slot 1: a new memfd (%d -> %d); the held one stays open until the host fetched the new",
              fd_old, h2.fd);
    }

    /* SE-11 */
    slot_attached[1] = true;
    s->slots[1].attached = true;
    ttarget *cur1 = targets[q(&ntargets) % 64];
    f1 = rp(1);
    pp1 = q(&port_prepares[1]);
    int r = pvg_display_detach(s, 1);
    drain(s);
    b1 = scan(s, 1, &o);
    check(r == 0 && cur1 && cur1->released && b1 && !o.enabled && rp(1) == f1 + 1,
          "SE-11 display_detach(1) %d: port 1's target released, slot 1 disabled and announced", r);
    qsignal(s, 1);
    drain(s);
    g_usleep(20000);
    check(q(&port_prepares[1]) == pp1, "SE-11 a later signal on the detached slot prepares nothing");

    /* SE-12 */
    unsigned f2 = rp(2);
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    b2 = scan(s, 2, &o);
    check(tg2 && tg2->released && b2 && !o.enabled && rp(2) == f2 + 1, "SE-12 a device reset's display release: slot 2's "
          "target released, slot 2 disabled and announced");

    destroy_state(s);
}

static int run(const char *name, void (*fn)(void))
{
    pid_t p;
    int st = 0;

    fflush(stdout);
    p = fork();
    if (p == 0) {
        fn();
        printf("SUMMARY %s: %u checks, %u failures\n", name, checks, failures);
        fflush(stdout);
        _exit(failures ? 1 : 0);
    }
    waitpid(p, &st, 0);
    if (!WIFEXITED(st)) printf("FAIL case %s ended by signal %d\n", name, WIFSIGNALED(st) ? WTERMSIG(st) : -1);
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

int main(void)
{
    int r = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    hlog = g_string_new(NULL);
    r |= run("old-host-setup", case_old_host_setup);
    r |= run("registration", case_registration);
    r |= run("not-registered", case_not_registered);
    r |= run("slot-frames", case_slot_frames);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
