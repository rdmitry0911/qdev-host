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
 *  SE-01 display-ports 3, per-port API, a host with frame_ready_port: a qmu_display_port_callbacks record (its ABI
 *        prefix) with mode_change, new_frame_signal and render_frame_complete; the present_frame, frame_completed and
 *        live-takeover members unset (they stay legacy-only); the cursor members: SE-01 (amended, L152) below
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
 *
 * L152 DISP-SLOT-CURSOR-01 (each slot's cursor plane).  Oracle (independent of this implementation):
 * - reference (apple-virgl analysis/20261219-L152-HDMI-TV-CURSOR-PRESENT-FIX-CANDIDATE.md section 2: the arm64 25G342
 *   AppleParavirtGPUIOGPUFamily glyph and doorbell paths, -[_PGDisplayNub doorbell], QEMU hw/display/apple-gfx.m): the
 *   cursor glyph (APVCmdDisplayCursorGlyph display_index), its visibility and the pointer position (the port's shared
 *   state +0xe00, (y << 16) | x in that display's pixels, the port's 0x1220 doorbell) are per display port and handled
 *   by that port's own display client; apple-gfx.m set_cursor_glyph converts each 32-bit glyph pixel p[0..3] (rows at
 *   the glyph's bytesPerRow) to (p[3] << 24) | (p[0] << 16) | (p[1] << 8) | p[2], update_cursor reports the pointer at
 *   cursorPosition with cursor_show; a cursor-only change is no frame (cursorMoveHandler / cursorShowHandler run
 *   update_cursor alone);
 * - QMetal qmetal_unified.h DISP-PORT-FRAMES-01 (7cecb5d3f): a cursor_glyph / cursor_move / cursor_show member set in
 *   qmu_display_port_callbacks receives every port's event, port 0's included, and the legacy member none; the legacy
 *   cursor_move / cursor_show display_id is the port on every physical display FIFO; qmu_get_display_cursor_position
 *   (display_id = the port) reads that port's +0xe00 mirror;
 * - qdp.h v6: get_cursor_port(port) is false for port 0, a port at or past the port count, or when the plugin exports
 *   no slot cursor; qdp_cursor x, y = the pointer minus the hotspot in the slot's scanout pixels; a new serial with no
 *   pixels means no image; cursor_changed_port(port) announces a slot's change, cursor_changed() stays port 0's; the
 *   plugin uses cursor_changed_port only when the host's qdp_host_ops covers it.
 *  SE-01 (amended by L152; its earlier "cursor unset" clause was the U6b-1 unit's scope, not a reference) with a host
 *        that has cursor_changed_port: cursor_glyph, cursor_move and cursor_show set in the record too
 *  SC-01 a host without cursor_changed_port (a v5 host): the frame members registered, no cursor member (port 0's
 *        legacy cursor as before), logged
 *  SC-02 cursor_glyph(1, 56x80 with row padding, hot 10,10), cursor_show(1, 1), cursor_move(1) with port 1's packed
 *        position (1742 << 16) | 606: get_cursor_port(1) gives that image (apple-gfx.m's conversion), visible, x 596,
 *        y 1732, a new serial; cursor_changed_port(1) announced, cursor_changed (port 0) not; port 1's position read;
 *        no frame of the slot (no frame_ready_port, no prepare); get_cursor (port 0) unchanged
 *  SC-03 port 0 through the per-port members: port 0's legacy state (get_cursor) and cursor_changed; slot 1 untouched
 *  SC-04 cursor_show(1, 0): slot 1 hidden, port 0 still visible; then slot 1 shown and port 0 hidden: each its own
 *  SC-05 display_detach(1) and a device reset (slot 2): get_cursor_port gives not visible, no pixels, a new serial,
 *        announced with cursor_changed_port
 *  SC-06 get_cursor_port false for ports 0, 3 (the port count), 16, UINT32_MAX, and for every port when the slot
 *        cursors are not exported (display-ports 1; a host without cursor_changed_port)
 *
 * L177 SLOT-FRAME-STATS (D1 J8 discriminator: the guest's port-k frame signal rate vs the host's slot frame jobs and
 * their latency).  A behaviour-neutral diagnostic, so its oracle is the lane brief's counter definitions (apple-virgl
 * lane L177, 2026-12-23), checked against the slot frame path above (SE-06/SE-08: one frame in flight per slot,
 * signals meanwhile merge into one more): per exported slot port k >= 1 the plugin's backend report (qdp v4
 * backend_report) carries slot<k>_signals (every new-frame signal that reached the slot's handler or was refused at
 * its dispatch), slot<k>_merged (a signal that came while a frame was in flight, whether or not it armed the one more
 * frame), slot<k>_dropped (a signal with no target to serve it), slot<k>_jobs (frame jobs started: one per frame put
 * in flight, the merged one more included), slot<k>_job_ms_sum and slot<k>_job_ms_max (a started job's monotonic
 * wall time from its kick to its completion on the device loop, in ms with three decimals; a job in flight is not
 * yet counted there).  So signals = jobs started by a signal + merged + dropped.  The report contract (R3,
 * D-L165-PATH-QUOTE) stays: structured tokens before path=, path= followed by the fixed irq_msi_disabled_raises=<n>
 * banner=' suffix (qdevctl _report_path_field), and never a cut token: a buffer too small for the slot tokens gets
 * the report without them.
 *  SFS-01 display-ports 3, slot 1 at 64x32, slot 2 without a mode: one signal on slot 2 is a signal and a drop
 *  SFS-02 slot 1: a signal starts a job (held in flight), two more signals merge; read while it is in flight:
 *         signals 3, merged 2, dropped 0, jobs 1, the job not yet timed (sum 0.000, max 0.000)
 *  SFS-03 the held job completes after >= 60 ms, the merged signals chain one more job: signals 3, merged 2,
 *         dropped 0, jobs 2, job_ms_max >= 60, max <= sum <= the scenario's wall time; signals = (jobs - 1 chained)
 *         + merged + dropped
 *  SFS-04 slot 2: signals 1, merged 0, dropped 1, jobs 0, sum and max 0.000; no slot0_ / slot3_ token
 *  SFS-05 each token once, in the structured part before path=; path= still followed by irq_msi_disabled_raises=<n>
 *         banner='; the frame flow unchanged (2 prepares on port 1, as SE-08)
 *  SFS-06 a buffer one byte short of the full report: the report without the slot frame tokens, whole (it ends with
 *         last_reload_error='...'), never a cut token
 * R2 (QMAC REWORK 20261223T182649Z finding 1, the measurement boundaries): slot<k>_ingress counts the port's
 * new_frame_signal callback arrivals in the callback itself, before the enqueue to the device loop (host ingress: a
 * callback QMetal delivered, not a guest event); a job's time runs from its kick through the completion's apply /
 * publish decision (pvg_slot_apply_frame: the terminal read into the slot buffer and frame_ready_port), the failure
 * terminals timed too; slot<k>_jobs_timed counts the timed completions (a mean over any window: delta sum / delta
 * jobs_timed).
 *  SFS-07 a job's completion held inside its apply (QMetal's terminal read, d_copy) on the device loop; a signal that
 *         arrives meanwhile: slot1_ingress 2 at once while slot1_signals (the device-loop dispatch) stays 1; jobs 1,
 *         jobs_timed 0 (the held job is not timed before its apply ends)
 *  SFS-08 after >= 60 ms the apply is released: the waiting signal starts the next job: ingress 2, signals 2,
 *         merged 0, dropped 0, jobs 2, jobs_timed 2, job_ms_max >= 60 (the time covers the held apply),
 *         max <= sum <= the scenario's wall time; the frame flow unchanged (2 prepares, 2 frames announced)
 *  SFS-09 slot1_ingress and slot1_jobs_timed (and slot2's, 0) once each, before path=
 *  SFS-06 (R2) covers all eight slot frame token names per slot
 * R3 (QMAC REWORK 20261223T184238Z finding 1, the timing snapshot): (jobs_timed, job_ms_sum, job_ms_max) is one
 * per-slot tuple: a report that overlaps a completion's update gives the whole tuple before it or the whole tuple
 * after it, never a count with the other's time.  Test seam: PVG_TEST_SLOT_JOB_STATS_PAUSE(o), defined here before
 * uniq-vgpu.c is included (a no-op in the plugin build), is the point inside the writer's tuple update after the
 * completion count; the case pauses the device loop there, starts a report on another thread, then releases it.
 *  SFS-10 after one completed job (the pre tuple), job B's completion pauses inside its tuple update (the writer
 *         reached the seam); a report started meanwhile has not returned while the writer is paused; released, it
 *         gives exactly the pre tuple or exactly the post tuple (the final report's), never a mix
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <sys/ioctl.h>
#include <linux/dma-buf.h>
/* SE-14: the plugin's dma-buf CPU-access brackets (KMS-ZC-CACHE-01 R2, qdev-host 67e0b339) are observed at its ioctl
 * calls, as pvg_scanout_cache_contract_test.c observes them */
static int slot_test_ioctl(int fd, unsigned long req, ...);
#define ioctl slot_test_ioctl
/* R3 SFS-10: the writer's pause point inside the slot job timing tuple update (uniq-vgpu.c) */
struct PvgSlotOut;
static void slot_job_stats_pause(const struct PvgSlotOut *o);
#define PVG_TEST_SLOT_JOB_STATS_PAUSE(o) slot_job_stats_pause(o)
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
/* L152: the cursor announcements, per port (17: any other) */
static unsigned cursor0, cursor_port[17];
static void h_cursor_changed(void *host) { (void)host; pthread_mutex_lock(&hlock); cursor0++; pthread_mutex_unlock(&hlock); }
#if QDP_ABI_VERSION >= 6
static void h_cursor_changed_port(void *host, uint32_t port)
{
    (void)host;
    pthread_mutex_lock(&hlock); cursor_port[port < 16 ? port : 16]++; pthread_mutex_unlock(&hlock);
}
#endif
static unsigned cc0(void) { pthread_mutex_lock(&hlock); unsigned n = cursor0; pthread_mutex_unlock(&hlock); return n; }
static unsigned ccp(uint32_t port) { pthread_mutex_lock(&hlock); unsigned n = cursor_port[port]; pthread_mutex_unlock(&hlock); return n; }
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
/* L152: the complete host of this header (qdp v6: cursor_changed_port too; a v5 header's host ends at frame_ready_port) */
static qdp_host_ops hops = { .size = sizeof(qdp_host_ops), .frame_ready = h_frame_ready, .log = h_log,
                             .frame_ready_port = h_frame_ready_port, .cursor_changed = h_cursor_changed,
#if QDP_ABI_VERSION >= 6
                             .cursor_changed_port = h_cursor_changed_port,
#endif
                           };
/* L152 SC-01: a v5 host (frame_ready_port, no cursor_changed_port: its qdp_host_ops ends there) */
static qdp_host_ops hops_v5 = {
#if QDP_ABI_VERSION >= 6
                                .size = offsetof(qdp_host_ops, cursor_changed_port),
#else
                                .size = sizeof(qdp_host_ops),
#endif
                                .frame_ready = h_frame_ready, .log = h_log, .frame_ready_port = h_frame_ready_port,
                                .cursor_changed = h_cursor_changed };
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
static bool copy_hold, copy_in;    /* SFS-07: d_copy (the apply's terminal read, device loop) waits while copy_hold */
static pthread_cond_t copy_cond = PTHREAD_COND_INITIALIZER;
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
    while (copy_hold) {                          /* SFS-07: held inside the apply until the case releases it */
        copy_in = true;
        pthread_cond_broadcast(&copy_cond);
        pthread_cond_wait(&copy_cond, &qlock);
    }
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
/* L152: qmu_get_display_cursor_position(session, display_id, &packed): port display_id's +0xe00 mirror (QMU_INVALID_ARGUMENT at
 * or past the port count); the ports asked are counted */
static uint32_t cpos[17];
static unsigned cpos_asked[17];
static qmu_status d_cursor_pos(qmu_session *s, uint32_t port, uint32_t *packed)
{
    (void)s;
    pthread_mutex_lock(&qlock); cpos_asked[port < 16 ? port : 16]++; pthread_mutex_unlock(&qlock);
    if (port >= 3) return QMU_INVALID_ARGUMENT;
    *packed = cpos[port];
    return QMU_OK;
}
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
    vt.get_display_cursor_position = d_cursor_pos;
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
    check(!pcb.present_frame && !pcb.frame_completed && !pcb.display_live_takeover,
          "SE-01 present_frame, frame_completed and live takeover unset in the record: legacy-only (port 0); the cursor "
          "members: SE-01 (amended) in cursor-registration");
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

/* ------------------------------------------------------------------ L152 DISP-SLOT-CURSOR-01 */
/* the plugin's qdp v6 get_cursor_port (its ops table); a v5 build has none: false */
static bool gcp(PvgState *s, uint32_t port, qdp_cursor *c)
{
    memset(c, 0x5a, sizeof(*c));
#if QDP_ABI_VERSION >= 6
    return ops.get_cursor_port && ops.get_cursor_port(s, port, c);
#else
    (void)s; (void)port;
    memset(c, 0, sizeof(*c));
    return false;
#endif
}
static bool gc0(PvgState *s, qdp_cursor *c) { memset(c, 0x5a, sizeof(*c)); return pvg_get_cursor(s, c); }
/* a 32-bit glyph of w x h pixels, rows `stride` bytes apart (padding 0xee), pixel bytes {0x11 + x, 0x22, 0x33 + y, 0x44} */
static uint8_t *glyph(uint32_t w, uint32_t h, uint32_t stride)
{
    uint8_t *g = g_malloc((size_t)stride * h);
    memset(g, 0xee, (size_t)stride * h);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint8_t *p = g + (size_t)y * stride + (size_t)x * 4;
            p[0] = (uint8_t)(0x11 + x); p[1] = 0x22; p[2] = (uint8_t)(0x33 + y); p[3] = 0x44;
        }
    return g;
}
/* apple-gfx.m set_cursor_glyph's QEMUCursor pixel of that glyph */
static uint32_t glyph_px(uint32_t x, uint32_t y) { return 0x44000000u | ((0x11u + x) & 0xff) << 16 | 0x2200u | ((0x33u + y) & 0xff); }
static bool cursor_image_is(const qdp_cursor *c, uint32_t w, uint32_t h)
{
    if (!c->pixels || c->width != w || c->height != h) return false;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++)
            if (c->pixels[(size_t)y * w + x] != glyph_px(x, y)) return false;
    return true;
}
/* QMetal delivers the per-port cursor events from its display queue (a thread of its own); the device loop runs the
 * plugin's jobs in order: drain() after them */
static void qglyph(PvgState *s, uint32_t port, uint32_t w, uint32_t h, uint32_t hx, uint32_t hy)
{
    const uint32_t stride = w * 4 + 8;
    uint8_t *g = glyph(w, h, stride);
    if (pcb.cursor_glyph) pcb.cursor_glyph(s, port, g, (uint64_t)stride * (h - 1) + (uint64_t)w * 4, stride, w, h, hx, hy, 0x1234);
    g_free(g);
}
static void qshow(PvgState *s, uint32_t port, int v) { if (pcb.cursor_show) pcb.cursor_show(s, port, v); }
static void qmove(PvgState *s, uint32_t port, uint32_t x, uint32_t y)
{
    pthread_mutex_lock(&qlock); cpos[port] = (y << 16) | x; pthread_mutex_unlock(&qlock);
    if (pcb.cursor_move) pcb.cursor_move(s, port);
}
static bool pcb_cursor_set(void) { return pcb.cursor_glyph && pcb.cursor_move && pcb.cursor_show; }
static bool pcb_cursor_unset(void) { return !pcb.cursor_glyph && !pcb.cursor_move && !pcb.cursor_show; }

static void case_cursor_registration(void)
{
    g_string_truncate(hlog, 0);
    PvgState *s = create_state(3, 1, &hops);
    check(s->slot_frames && pcb_cursor_set() && !pcb.present_frame && !pcb.frame_completed && !pcb.display_live_takeover,
          "SE-01 (amended, L152) a host with cursor_changed_port: cursor_glyph, cursor_move and cursor_show set in the "
          "record (%d %d %d); present_frame, frame_completed and live takeover unset", pcb.cursor_glyph != NULL,
          pcb.cursor_move != NULL, pcb.cursor_show != NULL);
#if QDP_ABI_VERSION >= 6
    check(pcb.cursor_glyph == pvg_cursor_glyph_port && pcb.cursor_move == pvg_cursor_move_port &&
          pcb.cursor_show == pvg_cursor_show_port, "SE-01 (amended) the record's cursor members are the per-port handlers");
#endif
    destroy_state(s);

    g_string_truncate(hlog, 0);
    s = create_state(3, 1, &hops_v5);
    qdp_cursor c;
    check(s->slot_frames && pcb.new_frame_signal && pcb_cursor_unset() && log_has("cursor_changed_port"),
          "SC-01 a host without cursor_changed_port: frame members registered (%d), no cursor member (%d), logged (%d)",
          s->slot_frames, pcb_cursor_unset(), log_has("cursor_changed_port"));
    check(!gcp(s, 1, &c) && !gcp(s, 2, &c), "SC-06 slot cursors not exported (a host without cursor_changed_port): "
          "get_cursor_port(1), (2) false");
    destroy_state(s);

    s = create_state(1, 1, &hops);
    check(!gcp(s, 1, &c) && pcb_cursor_unset(), "SC-06 display-ports 1: get_cursor_port(1) false, no cursor member");
    destroy_state(s);
}

static void case_cursor(void)
{
    PvgState *s = create_state(3, 1, &hops);
    qdp_cursor c, c0, c1;

    /* SC-06 */
    bool refused = !gcp(s, 0, &c) && !gcp(s, 3, &c) && !gcp(s, 16, &c) && !gcp(s, UINT32_MAX, &c);
    check(refused, "SC-06 get_cursor_port false for ports 0, 3, 16, UINT32_MAX");
    bool b1 = gcp(s, 1, &c1);
    check(b1 && !c1.visible && !c1.pixels, "SC-06 slot 1 before any cursor event: true, not visible, no image (%d)", b1);

    /* SC-02 */
    const unsigned a1 = ccp(1), z0 = cc0(), f1 = rp(1), pp1 = q(&port_prepares[1]), ask1 = q(&cpos_asked[1]);
    const uint64_t serial0 = c1.serial;
    qglyph(s, 1, 56, 80, 10, 10);
    qshow(s, 1, 1);
    qmove(s, 1, 606, 1742);
    drain(s);
    b1 = gcp(s, 1, &c1);
    check(b1 && cursor_image_is(&c1, 56, 80) && c1.hot_x == 10 && c1.hot_y == 10 && c1.serial != serial0,
          "SC-02 get_cursor_port(1): the 56x80 glyph (apple-gfx.m's conversion, its row padding skipped), hot 10,10, a new "
          "serial (%" PRIu64 " -> %" PRIu64 ")", serial0, c1.serial);
    check(b1 && c1.visible && c1.x == 606 - 10 && c1.y == 1742 - 10, "SC-02 visible (%d), top-left = port 1's pointer "
          "(606, 1742) - the hotspot: %d,%d", c1.visible, c1.x, c1.y);
    check(ccp(1) > a1 && cc0() == z0 && q(&cpos_asked[1]) > ask1, "SC-02 cursor_changed_port(1) announced (%u), "
          "cursor_changed (port 0) not (%u); port 1's position read (%u)", ccp(1) - a1, cc0() - z0, q(&cpos_asked[1]) - ask1);
    check(rp(1) == f1 && q(&port_prepares[1]) == pp1, "SC-02 the cursor is no frame: no frame_ready_port(1) (%u), no "
          "prepare (%u)", rp(1) - f1, q(&port_prepares[1]) - pp1);
    bool g0 = gc0(s, &c0);
    check(g0 && !c0.pixels && !c0.visible && c0.serial == 0, "SC-02 get_cursor (port 0) unchanged: no image, not visible");

    /* SC-03 */
    const unsigned a1b = ccp(1);
    const qdp_cursor before1 = c1;
    qglyph(s, 0, 16, 16, 1, 1);
    qshow(s, 0, 1);
    qmove(s, 0, 30, 20);
    drain(s);
    g0 = gc0(s, &c0);
    check(g0 && cursor_image_is(&c0, 16, 16) && c0.visible && c0.x == 29 && c0.y == 19 && cc0() >= z0 + 3 &&
          s->cursor_display_id == 0, "SC-03 port 0 through the per-port members: port 0's legacy state (16x16, visible, "
          "%d,%d, display 0) and cursor_changed (%u)", c0.x, c0.y, cc0() - z0);
    b1 = gcp(s, 1, &c1);
    check(b1 && ccp(1) == a1b && c1.serial == before1.serial && c1.x == before1.x && c1.y == before1.y && c1.visible &&
          c1.width == 56, "SC-03 slot 1 untouched (no cursor_changed_port, its serial, position and image kept)");

    /* SC-04 */
    unsigned a = ccp(1);
    qshow(s, 1, 0);
    drain(s);
    b1 = gcp(s, 1, &c1);
    g0 = gc0(s, &c0);
    check(b1 && !c1.visible && g0 && c0.visible && ccp(1) == a + 1, "SC-04 cursor_show(1, 0): slot 1 hidden (%d), port 0 "
          "still visible (%d), announced (%u)", !c1.visible, c0.visible, ccp(1) - a);
    qshow(s, 1, 1);
    qshow(s, 0, 0);
    drain(s);
    b1 = gcp(s, 1, &c1);
    g0 = gc0(s, &c0);
    check(b1 && c1.visible && g0 && !c0.visible, "SC-04 then slot 1 shown and port 0 hidden: slot 1 visible (%d), port 0 "
          "hidden (%d): each port its own visibility", c1.visible, !c0.visible);

    /* SC-05 */
    slot_attached[1] = true;
    s->slots[1].attached = true;
    uint64_t sr = c1.serial;
    a = ccp(1);
    int r = pvg_display_detach(s, 1);
    drain(s);
    b1 = gcp(s, 1, &c1);
    check(r == 0 && b1 && !c1.visible && !c1.pixels && c1.serial != sr && ccp(1) == a + 1, "SC-05 display_detach(1) %d: "
          "slot 1's cursor not visible, no image, a new serial, announced (%u)", r, ccp(1) - a);
    qglyph(s, 2, 8, 8, 0, 0);
    qshow(s, 2, 1);
    drain(s);
    qdp_cursor c2;
    bool b2 = gcp(s, 2, &c2);
    sr = c2.serial;
    const unsigned a2 = ccp(2);
    pvg_loop_run_sync(s, pvg_display_release_call, s);
    bool b2b = gcp(s, 2, &c2);
    check(b2 && b2b && !c2.visible && !c2.pixels && c2.serial != sr && ccp(2) == a2 + 1, "SC-05 a device reset's display "
          "release: slot 2's cursor not visible, no image, a new serial, announced (%u)", ccp(2) - a2);
    destroy_state(s);
}

/* ------------------------------------------------------------------ L177 SLOT-FRAME-STATS */
/* the production backend report (the qdp v4 backend_report op) into a LEN-byte buffer */
static const char *frame_report(PvgState *s, char *buf, size_t len)
{
    memset(buf, 0x5a, len);
    return pvg_backend_report(s, buf, len);
}
/* how many tokens of REP are exactly "KEY=..." (split on spaces, as every reader splits them); *val: the first one's
 * value (up to the next space) */
static unsigned rep_count(const char *rep, const char *key, char *val, size_t vlen)
{
    const size_t klen = strlen(key);
    unsigned n = 0;

    if (val && vlen) val[0] = 0;
    for (const char *p = rep; p && *p;) {
        while (*p == ' ') p++;
        const char *t = p;
        while (*p && *p != ' ') p++;
        const size_t len = (size_t)(p - t);
        if (len > klen && t[klen] == '=' && !strncmp(t, key, klen) && n++ == 0 && val && vlen) {
            g_strlcpy(val, t + klen + 1, MIN(vlen, len - klen));
        }
    }
    return n;
}
/* the token KEY of REP holds exactly WANT, once */
static bool rep_is(const char *rep, const char *key, const char *want)
{
    char v[64];
    return rep_count(rep, key, v, sizeof v) == 1 && !strcmp(v, want);
}
/* the token KEY of REP as ms: a decimal with exactly three decimals (the job_ms_* form), once; -1 otherwise */
static double rep_ms(const char *rep, const char *key)
{
    char v[64], *end = NULL;
    const char *dot;
    if (rep_count(rep, key, v, sizeof v) != 1 || !(dot = strchr(v, '.')) || strlen(dot + 1) != 3) return -1;
    const double d = strtod(v, &end);
    return end && !*end ? d : -1;
}
/* the offset of the first token beginning with PREFIX in REP, or -1 */
static long rep_at(const char *rep, const char *prefix)
{
    for (const char *p = rep; *p;) {
        while (*p == ' ') p++;
        const char *t = p;
        while (*p && *p != ' ') p++;
        if (p > t && !strncmp(t, prefix, strlen(prefix))) return (long)(t - rep);
    }
    return -1;
}

static void case_slot_frame_stats(void)
{
    PvgState *s = create_state(3, 1, &hops);
    char rep[4096], small[4096];
    WaitArg w;

    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->backing_lock, NULL);
    qmode(s, 1, 64, 32);
    const int64_t t0 = g_get_monotonic_time();

    /* SFS-01: slot 2 has no mode (no target): a signal there is counted and dropped */
    qsignal(s, 2);
    drain(s);

    /* SFS-02 */
    unsigned pp1 = q(&port_prepares[1]), f1 = rp(1), e0 = q(&encodes);
    pthread_mutex_lock(&qlock); hold = true; pthread_mutex_unlock(&qlock);
    qsignal(s, 1);
    drain(s);
    for (int i = 0; i < 200 && q(&encodes) == e0; i++) g_usleep(5000);
    qsignal(s, 1); qsignal(s, 1);
    drain(s);
    frame_report(s, rep, sizeof rep);
    check(rep_is(rep, "slot1_signals", "3") && rep_is(rep, "slot1_merged", "2") && rep_is(rep, "slot1_dropped", "0") &&
          rep_is(rep, "slot1_jobs", "1") && rep_is(rep, "slot1_job_ms_sum", "0.000") &&
          rep_is(rep, "slot1_job_ms_max", "0.000"),
          "SFS-02 one job in flight, two signals merged: slot1 signals 3, merged 2, dropped 0, jobs 1, not yet timed "
          "(report: '%.400s')", rep);

    /* SFS-03 */
    g_usleep(60000);
    complete_held();                               /* the held job completes; the merged signals chain one more */
    w = (WaitArg){ 1, f1 + 2 };
    bool got = wait_for(ready_reached, &w);
    drain(s);
    g_usleep(20000);
    drain(s);
    const double wall_ms = (double)(g_get_monotonic_time() - t0) / 1000.0;
    frame_report(s, rep, sizeof rep);
    const double sum = rep_ms(rep, "slot1_job_ms_sum"), max = rep_ms(rep, "slot1_job_ms_max");
    check(got && rep_is(rep, "slot1_signals", "3") && rep_is(rep, "slot1_merged", "2") &&
          rep_is(rep, "slot1_dropped", "0") && rep_is(rep, "slot1_jobs", "2"),
          "SFS-03 after the held job and the chained one: slot1 signals 3, merged 2, dropped 0, jobs 2 (frames shown "
          "%d)", got);
    check(max >= 60.0 && sum >= max && sum <= wall_ms,
          "SFS-03 job_ms_max %.3f >= 60 (the held job), max <= job_ms_sum %.3f <= the scenario's %.3f ms", max, sum,
          wall_ms);
    {
        char v[4][32];
        rep_count(rep, "slot1_signals", v[0], 32); rep_count(rep, "slot1_jobs", v[1], 32);
        rep_count(rep, "slot1_merged", v[2], 32); rep_count(rep, "slot1_dropped", v[3], 32);
        const long sig = v[0][0] ? atol(v[0]) : -1, jobs = v[1][0] ? atol(v[1]) : -1;
        const long mer = v[2][0] ? atol(v[2]) : -1, dro = v[3][0] ? atol(v[3]) : -1;
        check(sig >= 0 && jobs >= 1 && mer >= 0 && dro >= 0 && sig == (jobs - 1) + mer + dro,
              "SFS-03 signals %ld = jobs started by a signal (%ld - 1 chained) + merged %ld + dropped %ld", sig, jobs,
              mer, dro);
    }

    /* SFS-04 */
    check(rep_is(rep, "slot2_signals", "1") && rep_is(rep, "slot2_merged", "0") && rep_is(rep, "slot2_dropped", "1") &&
          rep_is(rep, "slot2_jobs", "0") && rep_is(rep, "slot2_job_ms_sum", "0.000") &&
          rep_is(rep, "slot2_job_ms_max", "0.000"),
          "SFS-04 slot 2 without a mode: signals 1, merged 0, dropped 1, jobs 0, sum and max 0.000");
    check(rep_at(rep, "slot0_") < 0 && rep_at(rep, "slot3_") < 0, "SFS-04 no slot0_ or slot3_ token (display-ports 3)");

    /* SFS-05 */
    {
        static const char *const keys[] = { "signals", "merged", "dropped", "jobs", "job_ms_sum", "job_ms_max" };
        const long at_path = rep_at(rep, "path="), at_q = (long)(strchr(rep, '\'') ? strchr(rep, '\'') - rep : -1);
        int bad = 0;
        for (uint32_t k = 1; k <= 2; k++) {
            for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
                char key[32];
                g_snprintf(key, sizeof key, "slot%u_%s", k, keys[i]);
                const long at = rep_at(rep, key);
                bad += rep_count(rep, key, NULL, 0) != 1 || at < 0 || at > at_path;
            }
        }
        check(at_path > 0 && at_q > at_path && bad == 0,
              "SFS-05 each of the 12 slot frame tokens once, before path= (%d out of place)", bad);
        check(strstr(rep, " path=? irq_msi_disabled_raises=0 banner='") != NULL,
              "SFS-05 path= still followed by the fixed ' irq_msi_disabled_raises=<n> banner='' suffix");
        check(q(&port_prepares[1]) - pp1 == 2, "SFS-05 the frame flow unchanged: %u prepares on port 1 (want 2, as SE-08)",
              q(&port_prepares[1]) - pp1);
    }

    /* SFS-06 (R2: every slot frame token, ingress and jobs_timed included) */
    {
        static const char *const keys[] = { "ingress", "signals", "merged", "dropped", "jobs", "jobs_timed",
                                            "job_ms_sum", "job_ms_max" };
        char want[4096];
        unsigned removed = 0;
        const size_t full = strlen(rep);
        /* the full report less each " slot<k>_<key>=<value>" token: what a report without them reads */
        g_strlcpy(want, rep, sizeof want);
        for (uint32_t k = 1; k <= 2; k++) {
            for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
                char key[40], *at;
                g_snprintf(key, sizeof key, " slot%u_%s=", k, keys[i]);
                if ((at = strstr(want, key))) {
                    char *end = strchr(at + 1, ' ');
                    memmove(at, end ? end : at + strlen(at), strlen(end ? end : at + strlen(at)) + 1);
                    removed++;
                }
            }
        }
        frame_report(s, small, full);              /* one byte short of the full report and its NUL */
        check(removed == 2 * G_N_ELEMENTS(keys) && strnlen(small, full) < full && !strcmp(small, want),
              "SFS-06 a %zu-byte buffer (the full report needs %zu): exactly the report without the %u slot frame "
              "tokens, whole, never a cut token ('...%.60s')", full, full + 1, removed,
              strlen(small) > 60 ? small + strlen(small) - 60 : small);
    }
    destroy_state(s);
}

/* ------------------------------------------------------------------ R3 SFS-10: one timing tuple */
static pthread_mutex_t jp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jp_cond = PTHREAD_COND_INITIALIZER;
static bool jp_armed, jp_paused, jp_release, rd_started, rd_done;
static void slot_job_stats_pause(const struct PvgSlotOut *o)
{
    (void)o;
    pthread_mutex_lock(&jp_lock);
    if (jp_armed) {
        jp_armed = false;
        jp_paused = true;
        pthread_cond_broadcast(&jp_cond);
        while (!jp_release) pthread_cond_wait(&jp_cond, &jp_lock);
    }
    pthread_mutex_unlock(&jp_lock);
}
/* wait (bounded: 2 s, a safety ceiling, not a timing condition) until *flag under jp_lock */
static bool jp_wait(bool *flag)
{
    struct timespec dl;
    bool v;
    clock_gettime(CLOCK_REALTIME, &dl);
    dl.tv_sec += 2;
    pthread_mutex_lock(&jp_lock);
    while (!*flag && pthread_cond_timedwait(&jp_cond, &jp_lock, &dl) == 0) {
    }
    v = *flag;
    pthread_mutex_unlock(&jp_lock);
    return v;
}
typedef struct { PvgState *s; char rep[4096]; } ReportArg;
static void *report_thread(void *opaque)
{
    ReportArg *a = opaque;
    pthread_mutex_lock(&jp_lock); rd_started = true; pthread_cond_broadcast(&jp_cond); pthread_mutex_unlock(&jp_lock);
    frame_report(a->s, a->rep, sizeof a->rep);
    pthread_mutex_lock(&jp_lock); rd_done = true; pthread_cond_broadcast(&jp_cond); pthread_mutex_unlock(&jp_lock);
    return NULL;
}
/* slot 1's timing tuple of REP as "jobs_timed/sum/max" (empty when a token is missing) */
static void timing_tuple(const char *rep, char *out, size_t len)
{
    char a[32], b[32], c[32];
    if (rep_count(rep, "slot1_jobs_timed", a, sizeof a) != 1 || rep_count(rep, "slot1_job_ms_sum", b, sizeof b) != 1 ||
        rep_count(rep, "slot1_job_ms_max", c, sizeof c) != 1) {
        out[0] = 0;
        return;
    }
    g_snprintf(out, len, "%s/%s/%s", a, b, c);
}

static void case_slot_frame_stats_snapshot(void)
{
    PvgState *s = create_state(3, 1, &hops);
    static ReportArg ra;
    char r0[4096], r2[4096], pre[128], mid[128], post[128];
    pthread_t rt;

    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->backing_lock, NULL);
    qmode(s, 1, 64, 32);
    unsigned f1 = rp(1);
    qsignal(s, 1);                                 /* job A completes: the pre tuple is 1 timed completion */
    WaitArg w = { 1, f1 + 1 };
    bool got = wait_for(ready_reached, &w);
    drain(s);
    frame_report(s, r0, sizeof r0);
    timing_tuple(r0, pre, sizeof pre);

    pthread_mutex_lock(&jp_lock); jp_armed = true; jp_paused = jp_release = rd_started = rd_done = false;
    pthread_mutex_unlock(&jp_lock);
    qsignal(s, 1);                                 /* job B: its completion pauses inside its tuple update */
    const bool paused = jp_wait(&jp_paused);
    ra.s = s;
    if (pthread_create(&rt, NULL, report_thread, &ra)) { perror("pthread_create"); exit(2); }
    const bool started = jp_wait(&rd_started);
    pthread_mutex_lock(&jp_lock);
    const bool overlapped = rd_started && !rd_done;   /* the report began and has not returned: the writer is paused */
    jp_armed = false; jp_release = true; pthread_cond_broadcast(&jp_cond);
    pthread_mutex_unlock(&jp_lock);
    pthread_join(rt, NULL);
    timing_tuple(ra.rep, mid, sizeof mid);
    w = (WaitArg){ 1, f1 + 2 };
    got = wait_for(ready_reached, &w) && got;
    drain(s);
    frame_report(s, r2, sizeof r2);
    timing_tuple(r2, post, sizeof post);
    check(got && paused && started && overlapped && !strncmp(pre, "1/", 2) && !strncmp(post, "2/", 2),
          "SFS-10 job B's completion paused inside its timing tuple update (%d), a report started meanwhile (%d) had "
          "not returned (%d); pre %s, post %s", paused, started, overlapped, pre, post);
    check(mid[0] && (!strcmp(mid, pre) || !strcmp(mid, post)),
          "SFS-10 the overlapping report's tuple jobs_timed/sum/max '%s' is the whole pre tuple '%s' or the whole post "
          "tuple '%s'", mid, pre, post);
    destroy_state(s);
}

/* R2: SFS-07..09, a held apply (fresh fixture: job_ms_max is cumulative for the plugin instance) */
static void case_slot_frame_stats_apply_hold(void)
{
    PvgState *s = create_state(3, 1, &hops);
    char r1[4096], r2[4096];

    pthread_mutex_init(&s->irq_lock, NULL);
    pthread_mutex_init(&s->backing_lock, NULL);
    qmode(s, 1, 64, 32);
    const unsigned pp1 = q(&port_prepares[1]), f1 = rp(1);
    const int64_t t0 = g_get_monotonic_time();

    /* SFS-07 */
    pthread_mutex_lock(&qlock); copy_hold = true; copy_in = false; pthread_mutex_unlock(&qlock);
    qsignal(s, 1);                                 /* job A: encoded and done at once; its apply's read is held */
    bool entered;
    {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 2;
        pthread_mutex_lock(&qlock);
        while (!copy_in && pthread_cond_timedwait(&copy_cond, &qlock, &dl) == 0) {
        }
        entered = copy_in;
        pthread_mutex_unlock(&qlock);
    }
    qsignal(s, 1);                                 /* arrives while the device loop is held in A's apply */
    frame_report(s, r1, sizeof r1);
    check(entered && rep_is(r1, "slot1_ingress", "2") && rep_is(r1, "slot1_signals", "1") &&
          rep_is(r1, "slot1_jobs", "1") && rep_is(r1, "slot1_jobs_timed", "0"),
          "SFS-07 a signal during the held apply (held %d): slot1_ingress 2 at once, slot1_signals 1 (not yet "
          "dispatched), jobs 1, jobs_timed 0 (report: '%.420s')", entered, r1);

    /* SFS-08 */
    g_usleep(60000);
    pthread_mutex_lock(&qlock); copy_hold = false; pthread_cond_broadcast(&copy_cond); pthread_mutex_unlock(&qlock);
    WaitArg w = { 1, f1 + 2 };
    bool got = wait_for(ready_reached, &w);
    drain(s);
    g_usleep(20000);
    drain(s);
    const double wall_ms = (double)(g_get_monotonic_time() - t0) / 1000.0;
    frame_report(s, r2, sizeof r2);
    const double sum = rep_ms(r2, "slot1_job_ms_sum"), max = rep_ms(r2, "slot1_job_ms_max");
    check(got && rep_is(r2, "slot1_ingress", "2") && rep_is(r2, "slot1_signals", "2") &&
          rep_is(r2, "slot1_merged", "0") && rep_is(r2, "slot1_dropped", "0") && rep_is(r2, "slot1_jobs", "2") &&
          rep_is(r2, "slot1_jobs_timed", "2"),
          "SFS-08 the apply released: ingress 2, signals 2, merged 0, dropped 0, jobs 2, jobs_timed 2 (frames %d)", got);
    check(max >= 60.0 && sum >= max && sum <= wall_ms,
          "SFS-08 job_ms_max %.3f >= 60 (covers the held apply), max <= job_ms_sum %.3f <= the scenario's %.3f ms", max,
          sum, wall_ms);
    check(q(&port_prepares[1]) - pp1 == 2 && rp(1) - f1 == 2, "SFS-08 the frame flow unchanged: %u prepares, %u frames "
          "announced on port 1 (want 2, 2)", q(&port_prepares[1]) - pp1, rp(1) - f1);

    /* SFS-09 */
    {
        const long at_path = rep_at(r2, "path=");
        int bad = 0;
        static const char *const keys[] = { "slot1_ingress", "slot1_jobs_timed", "slot2_ingress", "slot2_jobs_timed" };
        for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) {
            const long at = rep_at(r2, keys[i]);
            bad += rep_count(r2, keys[i], NULL, 0) != 1 || at < 0 || at > at_path;
        }
        check(at_path > 0 && bad == 0 && rep_is(r2, "slot2_ingress", "0") && rep_is(r2, "slot2_jobs_timed", "0"),
              "SFS-09 slot<k>_ingress and slot<k>_jobs_timed once each before path= (%d out of place), slot 2's 0", bad);
    }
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
    r |= run("cursor-registration", case_cursor_registration);
    r |= run("cursor", case_cursor);
    r |= run("slot-frame-stats", case_slot_frame_stats);
    r |= run("slot-frame-stats-apply-hold", case_slot_frame_stats_apply_hold);
    r |= run("slot-frame-stats-snapshot", case_slot_frame_stats_snapshot);
    printf("RESULT %s\n", r ? "FAIL" : "PASS");
    return r;
}
