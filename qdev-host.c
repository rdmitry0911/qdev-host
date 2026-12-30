/*
 * qdev-host: out-of-process PCI device host for stock QEMU (vfio-user-pci)
 *
 *   plugin (.so, qdp.h ABI) --> libvfio-user --> unix socket --> QEMU vfio-user-pci
 *   plugin scanout (memfd)  --> damage detection --> sinks:
 *        * org.qemu.Display1 (p2p server socket and/or message bus, bus name
 *          org.qemu): what QSM Direct / qemu-display-probe connect to, exactly
 *          like a QEMU started with -display dbus
 *        * PPM dump on SIGUSR1 and on request over the control socket (--control)
 *        * DRM/KMS: a real monitor as the output of the guest device
 *   ABI v2 plugins (GPUs) also get guest RAM regions with fd/offset, a quiesce
 *   before map changes, and host services callable from their own threads
 *   (IRQ trigger, frame-ready with damage, cursor, log).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <dlfcn.h>
#include <unistd.h>
#include <getopt.h>
#include <sys/mman.h>
#include <time.h>
#include <sys/resource.h>
#include <sys/socket.h>
#ifndef SO_PEERPIDFD
#define SO_PEERPIDFD 77                /* Linux 6.5 asm-generic/socket.h (L124 D-U6B-ORPHAN-TERMINAL) */
#endif
#include <sys/un.h>
#include <sys/eventfd.h>
#include <inttypes.h>
#include <stdarg.h>
#include <pthread.h>
#include <sched.h>
#include <glib.h>
#include <glib-unix.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include "qdp.h"
#include "scanout-flip.h" /* IDLE-PATH-1a */
#include "dbus/dbus-display1.h"
#include "kms-sink.h"
#include "panel-modes.h"
#include "panel-owner.h"
/* L118 U6a: the "display <k> attach|detach" verb's grammar and replies, in this translation unit (every harness that
 * includes qdev-host.c gets it without another object) */
#include "display-verb.c"
#include "ui-info-reply.h"
#include "ppm-format.h"
#include "qdp-host-async.h"
#include "qdp-log-format.h"
#include "qdp-stderr.h"
#include "cpu-affinity.h"

#define DISPLAY1_ROOT "/org/qemu/Display1"
#define DBUS_TIMEOUT  5000

/* ------------------------------------------------------------------ options */
static struct {
    const char *plugin, *socket, *plugin_args, *display_p2p, *display_bus,
               *display_name, *vm_name, *dump_dir, *kms, *on_connect, *on_disconnect,
               *qemu_display, *qemu_display_dest, *head_origin, *desktop, *control, *qemu_qmp, *vm_qmp, *panel_id,
               *display_slot_p2p;   /* L118 U6b-1: DIR of the guest display slots' Display1 servers (display<k>.sock) */
    int fps, idle_fps, idle_after, qemu_console, stats_interval;
    bool verbose, kms_copy, kms_standby;
} opt = { .display_name = "org.qemu", .vm_name = "qdev-host", .dump_dir = ".", .fps = 30,
          .idle_fps = 10, .idle_after = 2, .qemu_display_dest = "org.qemu" };
static bool poll_idle; static double last_damage_t;

static kms_t *kms;
/* L124 QDEVHOST-PANEL-BAR0-01: a panel transition in flight (kx_begin .. kx_done).  Its DRM ioctls - which wait for a
 * modeset lock as long as another DRM client holds it (stand, boot series 02-09: 3.6-32 s behind the fbdev client's DP
 * hotplug probe) - run on the transition's own thread while the sink is held (kms_hold): this main loop, which serves the
 * guest's BAR0 (vfu_run_ctx) and the control socket, calls nothing of the sink meanwhile and goes on.  The sink calls it
 * skips are owed (presented or recorded once the transition ended).  One transition at a time: another take, release
 * or lease meanwhile answers "err busy".  The loop does the rest of the transition before and after its thread: the
 * owner record and the replies (L118 residual part 1: the take's present - kms_scanout / kms_blank, the mode check -
 * runs on the take's thread too, kx_take_present).
 * L118 D-KMS-OWNER-FRAME-IOCTLS (stand, SMOKE-22 runs B/C 2026-12-08: the guest's wake mode set held this loop 0.48 s
 * twice, its scanout off 0.16 s): the guest's scanout change (mode, on, off: disp_notify_scanout) is a transition too,
 * KX_SCANOUT - the owner's kms_scanout on that thread, of the scanout (kx.sc) and (R2, audit HOLD 20261208T065545Z) a
 * copy of its pixels made on this loop (kx.snap: qdp.h has the plugin's pixels read on the host main loop only; the sink
 * holds the copy while it reads it, kx_done points it back at disp.pix); a thread that cannot be made is made again by
 * a timer (kx_retry), the KX_SCANOUT staying begun - never its mode set on this loop.  While it runs no
 * frame is fetched (disp_fetch_shut: the copy path reads disp.pix there, zero-copy scans disp.cur's slot), so a newer
 * guest scanout waits in the plugin and the batched frame_ready() calls (newest seq, union of the damage); kx_done
 * fetches it - a newer mode is the next KX_SCANOUT.  A panel take, release or lease meanwhile waits for it (kx.waiters,
 * queued as the client's own later lines) instead of "err busy".  Still on this loop: the zero-copy flips (a page flip
 * does not wait for the modeset lock), the copy path's damage, a refused flip's SETCRTC, and the release that
 * compensates a take whose owner record could not be written (panel_take_finish).
 * L124 D-U6B-ORPHAN-TERMINAL R4: KX_LEASE_OFF - the off of a leased CRTC whose record owes it (kms_lease_reconcile), for
 * an exited custody listener's terminal (listener_exit_terminal); panel requests wait for it as for a KX_SCANOUT.
 * L118 D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE: KX_REOFFER - the owner whose own take released the panel offers it
 * to the ring (panel_failover; no DRM, not held, as KX_HANDBACK); panel requests wait for it as for a KX_SCANOUT. */
/* L124 D-KMS-OPEN-BEFORE-VFU (laptop journal 2026-12-07/08: the --kms open's connector probe waited 16-27 s in the
 * kernel, and with it the vfio-user socket, the guest's device and the VM's start): the open and examination of the
 * card (kms_probe) is a transition too, KX_PROBE, begun by the start before the plugin loads (kms_attach), so the
 * device's sockets come first.  The sink is a standby sink until then (kms_new): what it is given is owed, a panel
 * take or release meanwhile waits for it (kx.waiters, as for KX_SCANOUT), and once it is open the start continues as
 * before (standby, or the take at start).  The plugin's setup gets the panel's EDID if the probe has ended within
 * KMS_PROBE_EDID_WAIT_MS, else none (logged). */
typedef enum { KX_NONE, KX_TAKE, KX_RELEASE, KX_LEASE, KX_START, KX_HANDBACK, KX_SCANOUT, KX_LEASE_OFF,
               KX_PROBE, KX_REOFFER } kx_kind_t;
#define KMS_PROBE_EDID_WAIT_MS 500
/* L118 D-KMS-OWNER-FRAME-IOCTLS-RESIDUAL (part 1: the take's present; every Ctrl+Alt+Win panel switch ran its mode set
 * on the target VM's BAR0 loop): a KX_TAKE / KX_START whose kms_take succeeded presents the current scanout on its own
 * thread (kx_take_present: the scanout of kx.snap, or black; the mode checked; a refused mode set released again
 * there); panel_take_finish, on this loop, takes these results instead of presenting (the record, the reply) */
typedef struct {
    bool done;                     /* presented on the thread */
    bool zc;                       /* kms_scanout: a zero-copy flip of the slot in flight (disp.zc_wait) */
    bool mode_ok;                  /* kms_mode: a mode is set (w, h, hz) */
    uint32_t w, h, hz;
    int rr;                        /* !mode_ok: kms_release's result */
} kx_present_t;
static struct {
    kx_kind_t kind;
    bool held;                     /* the sink is held (every kind but KX_HANDBACK / KX_REOFFER, which touch no DRM) */
    void *client;                  /* the ctl_t owed the reply; NULL: none (the start), or the client went away */
    pthread_t thread;
    bool threaded;
    double t0, t_thread;           /* begin; the thread's own duration (s) */
    bool zc;                       /* the sink was zero-copy when held */
    bool scanout_owed, cursor_owed;
    bool mode_owed;                /* of the owed scanout: a guest scanout change (not only a flip or damage) */
    int r;                         /* kms_take / kms_release result, or kms_lease's fd or -errno; KX_SCANOUT: kms_scanout's */
    qdp_scanout sc;                /* KX_SCANOUT: the scanout presented */
    /* R2 (audit HOLD 20261208T065545Z finding 1): KX_SCANOUT's pixels, a snapshot of disp.pix made on this loop
     * (qdp.h: the plugin's pixels are read on the host main loop); the thread hands it to the sink, which keeps its own
     * reference while it reads it (kms_scanout_snapshot); kx_done drops this one */
    GBytes *snap;
    /* R2 finding 2: no thread could be made for a KX_SCANOUT: it stays begun (held, no fetch, panel requests wait) and
     * the thread is made again by a timer, KX_RETRY_MS doubling up to KX_RETRY_MAX_MS; nothing of it runs on this loop */
    guint retry_src;
    unsigned retry_ms, retries;
    kx_present_t tp;               /* KX_TAKE / KX_START: the present on the thread (residual part 1) */
    GPtrArray *waiters;            /* ctl_t whose panel transition waits for a KX_SCANOUT (their line kept queued) */
    char lease_name[64];
    kms_lease_info_t li;
    double deadline;               /* KX_START: the start's absolute deadline (now_s() time) */
    int handback_ms;               /* KX_HANDBACK: its bound */
    char reoffer_msg[1024];        /* KX_REOFFER: the failover's outcome (panel_failover's message), for kx_done */
    /* KX_REOFFER R2 (audit HOLD 20261208T165520Z finding 1): the candidates passed so far in this re-offer (in/out; R3:
     * every one a call passed) and the take request whose answer this instance awaits (out: cont.fd, cont.stage - R3
     * finding 2: its first answer, or after "accepted" its terminal; reoffer_watch) */
    panel_failover_cont_t cont;
    guint ro_watch;                /* the awaited take's socket (cont.fd) on this loop; 0: none */
    bool ro_owed;                  /* that take ended proven free: the re-offer goes on once no transition runs */
    char ro_line[PANEL_REPLY_MAX]; /* its current answer line so far */
    size_t ro_n;
    char prev[PANEL_ID_MAX], prev_sock[4096];   /* KX_START/KX_HANDBACK: the owner that released the panel for the start */
    char start_why[640];           /* KX_START, take-present R8: why the start ended with no take (-EINPROGRESS) */
    bool notify;                   /* KX_TAKE: "panel take notify" (L124 PANEL-FAILOVER-01 R2): "err clean:" when proven */
    /* take-present R6 (audit HOLD 20261208T132555Z): a KX_TAKE begun by the owner - master held, no mode (a zero-copy
     * display-off, or a release whose DROP_MASTER was refused).  Taken by kx_begin on this loop before the thread
     * starts; while the take is held, "panel status" answers from it (owner), never from the sink the thread works on;
     * a thread that cannot start leaves the panel held (no free-panel refusal) */
    bool owner_origin;
    /* take-present R7 (audit HOLD 20261208T135224Z): the owner's held transition may be giving up master - the phase in
     * which no snapshot answers "owner" truthfully.  Published (atomic, by the transition's thread) before that happens:
     * an owner-origin take before its compensating kms_release (its mode set refused), a KX_RELEASE right before its
     * drmDropMaster (kms_set_before_drop).  Meanwhile "panel status" waits as a KX_SCANOUT's waiters do (kx.waiters;
     * this client's later lines too, the BAR0 loop and every other client served) and is answered once kx_done joined
     * the thread, from the completed state.  Cleared by kx_begin and by kx_done after the join */
    int owner_changing;
    /* R4 (audit HOLD 20261208T114832Z): this KX_SCANOUT is the copied mode set an update owes (kms_update_owes_mode:
     * a zero-copy exit turned the CRTC off), presented from its snapshot, copy only (kms_update_snapshot); resume_owed:
     * an update owed it while a hand-back (no sink held) ran: begun by kx_done */
    bool resume, resume_owed;
    /* residual (a): this KX_SCANOUT is the mode set the sink's refused zero-copy flips escalated to (kms-sink.h
     * kms_set_escalate), run from its snapshot (kms_escalate_snapshot); esc_src: the sink's ask, begun from this idle
     * (never from inside the sink's call); esc_owed: asked while another transition ran: begun by kx_done */
    bool escalate, esc_owed;
    guint esc_src;
    /* L124 D-KMS-OPEN-BEFORE-VFU R8 (OBV audit HOLD 20261208T172240Z finding 2): a KX_PROBE's worker exists and its
     * open may hold the master the first open of an unowned primary node gets (Linux drm_master_open) - from its
     * creation on this loop until kms_probe's drop or close (kms_set_probe_settled, on the worker).  Meanwhile "panel
     * status" is no proof of free: it waits (the interim PANEL_STATUS_WAITING line, then the outcome) */
    int probe_unsettled;
    /* R8 finding 1: the start chain - a non-standby --kms start whose probe ended until its KX_START ended (or could
     * not begin).  Panel commands queued meanwhile (kx.waiters) run after the start's take, against its outcome; a
     * transition sent in the gap before the KX_START begins is queued too (as during the probe) */
    bool start_chain;
} kx;
static struct { double cmp_sum, cmp_max; uint64_t ticks, damaged; } tstat;   /* damage detection cost */
static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
/* L124 D-KMS-OPEN-BEFORE-VFU: the probe's end, for setup_vfu's bounded wait for the EDID (the probe's thread signals it) */
static struct { pthread_mutex_t m; pthread_cond_t c; bool done; int r; } kprobe = {
    .m = PTHREAD_MUTEX_INITIALIZER };              /* c: kprobe_init (pthread_once), before any use */
static pthread_once_t kprobe_once = PTHREAD_ONCE_INIT;
static guint kprobe_retry_src;                     /* a KX_PROBE worker's pending retry (kx_probe_retry; host_exit) */
/* the wait's clock is CLOCK_MONOTONIC (L118 review F4: a wall-clock step does not stretch or cut the bound) */
static void kprobe_init(void)
{
    pthread_condattr_t a;
    pthread_condattr_init(&a);
    pthread_condattr_setclock(&a, CLOCK_MONOTONIC);
    pthread_cond_init(&kprobe.c, &a);
    pthread_condattr_destroy(&a);
}
static void kprobe_mark(int r)
{
    pthread_once(&kprobe_once, kprobe_init);
    pthread_mutex_lock(&kprobe.m);
    kprobe.done = true; kprobe.r = r;
    pthread_cond_broadcast(&kprobe.c);
    pthread_mutex_unlock(&kprobe.m);
}
/* whether the probe ended (opened) within ms */
static bool kprobe_wait_ok(int ms)
{
    pthread_once(&kprobe_once, kprobe_init);
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    t.tv_sec += ms / 1000; t.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (t.tv_nsec >= 1000000000L) { t.tv_sec++; t.tv_nsec -= 1000000000L; }
    pthread_mutex_lock(&kprobe.m);
    while (!kprobe.done && pthread_cond_timedwait(&kprobe.c, &kprobe.m, &t) == 0) {}
    bool ok = kprobe.done && kprobe.r == 0;
    pthread_mutex_unlock(&kprobe.m);
    return ok;
}

/* LOG has its own process-lifetime status; legacy plugin callbacks keep their
 * existing, separate void-callback route. Bootstrap queues before affinity
 * without creating a thread, and the worker is activated only afterward. */
static qdp_host_sink_status_v1 host_log_status = {
    .size = sizeof(host_log_status), .version = QDP_HOST_ASYNC_V1,
};
static qdp_host_sink_status_v1 host_log_marker_status = {
    .size = sizeof(host_log_marker_status), .version = QDP_HOST_ASYNC_V1,
};
static void *host_logger;
static int host_log_worker, host_log_finished;
/* D9 R3 (audit HOLD 20261208T115947Z finding 1): the main thread (the owner's main loop), marked by
 * host_log_bootstrap.  Only its records may wait for the queue lock: host services (host_irq_trigger, wake_main) and
 * libvfio-user's log callback run LOG synchronously on plugin (IRQ, RT) threads, where it stays a single try-lock. */
static __thread bool host_log_owner_thread;

static void host_log_bootstrap(void)
{
    host_log_owner_thread = true;
    (void)qdp_host_async_bootstrap_v1(&host_log_status, &host_logger);
}

static ssize_t host_log_sink(void *cookie, int fd, const void *bytes, size_t len)
{
    (void)cookie;
    if (fd != STDERR_FILENO) { errno = EBADF; return -1; }
    return qdp_stderr_write_once(bytes, len);
}

static void host_log_activate(void)
{
    if (host_logger && qdp_host_async_activate_v1(host_logger, STDERR_FILENO,
                                                   host_log_sink, NULL) == 0)
        host_log_worker = 1;
}

/* level (qdp.h: 0 error, 1 warning, 2 info, 3 debug): the record's level in its frame */
static void host_log_vrecord(int level, uint32_t flags, const char *fmt, va_list ap) __attribute__((format(printf, 3, 0)));
static void host_log_vrecord(int level, uint32_t flags, const char *fmt, va_list ap)
{
    static const char domain_marker[] = "qdev-host: [format outside bounded domain]";
    char body[QDP_FORMAT_INPUT_MAX + 1];
    qdp_format_result formatted;
    qdp_host_async_record_v2 record = {
        .base = { .size = sizeof(record), .version = QDP_HOST_ASYNC_RECORD_V2,
                  .status = &host_log_status, .level = level, .flags = flags },
    };
    int saved_errno = errno;
    qdp_format_v1(body, &formatted, fmt, ap);
    if (formatted.status == QDP_FORMAT_DOMAIN) {
        __atomic_fetch_add(&host_log_status.domain_dropped[level], 1, __ATOMIC_RELAXED);
        /* Marker delivery/accounting is independent of the dropped original. */
        record.base.status = &host_log_marker_status;
        record.base.body = domain_marker;
        record.base.body_len = sizeof(domain_marker) - 1;
        record.base.total_len = sizeof(domain_marker) - 1;
        record.provenance = QDP_HOST_LOG_COMPLETE;
    } else {
        record.base.body = body;
        record.base.body_len = formatted.kept_len;
        record.base.total_len = formatted.total_len;
        record.provenance = formatted.status == QDP_FORMAT_OVERSIZE_EXACT ? QDP_HOST_LOG_OVERSIZE_EXACT :
                            formatted.status == QDP_FORMAT_OVERSIZE_UNKNOWN ? QDP_HOST_LOG_OVERSIZE_UNKNOWN :
                            QDP_HOST_LOG_COMPLETE;
    }
    if (host_logger) (void)qdp_host_async_submit_v1(host_logger, &record.base);
    else __atomic_fetch_add(&record.base.status->admission_dropped[level], 1, __ATOMIC_RELAXED);
    errno = saved_errno;
}

/* D9: a main-thread record that meets the consumer's pop waits for the queue lock (<= 2 ms) instead of being
 * refused, e.g. print_stats' back-to-back lines at the exit; on any other thread it keeps the single try-lock. */
static void host_log_record(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void host_log_record(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    host_log_vrecord(2, host_log_owner_thread ? QDP_HOST_LOG_ADMIT_WAIT : 0, fmt, ap);
    va_end(ap);
}

/* L124 D-KMS-OPEN-BEFORE-VFU: an error record (level 0; its text "qdev-host: error: ...", as qdp.h's plugin lines);
 * the same owner-thread admission as host_log_record */
static void host_log_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void host_log_error(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    host_log_vrecord(0, host_log_owner_thread ? QDP_HOST_LOG_ADMIT_WAIT : 0, fmt, ap);
    va_end(ap);
}

/* A record of a host service the plugin calls (wake_main via frame_ready / cursor_changed, libvfio-user's log
 * callback via irq_trigger): never waits, on any thread - the plugin may call it from the main loop as well, holding
 * its own (IRQ) lock. */
static void host_log_service_record(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void host_log_service_record(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    host_log_vrecord(2, 0, fmt, ap);
    va_end(ap);
}

/* Every qdev-owned ordinary exit calls this once. A failed worker activation
 * leaves the bootstrap ring available for the pre-worker exit policy. */
static void host_log_finish(void)
{
    if (__atomic_exchange_n(&host_log_finished, 1, __ATOMIC_ACQ_REL) || !host_logger) return;
    /* A consumer that has not written the exit records within the drain (not scheduled, D9) hands them over. */
    if (host_log_worker) { if (qdp_host_async_drain_v1(host_logger, 200) != 0) (void)qdp_host_async_handover_v1(host_logger); }
    else (void)qdp_host_async_preworker_flush_v1(host_logger, STDERR_FILENO);
}

static _Noreturn void host_log_exit(int status)
{
    host_log_finish();
    exit(status);
}

#define LOG(...) host_log_record("qdev-host: " __VA_ARGS__)
#define LOG_SERVICE(...) host_log_service_record("qdev-host: " __VA_ARGS__)
#define LOG_ERROR(...) host_log_error("qdev-host: error: " __VA_ARGS__)
#define DBG(...) do { if (opt.verbose) LOG(__VA_ARGS__); } while (0)

/* ------------------------------------------------------- plugin + vfio-user */
#if !defined(VFU_DMA_INFO_HAS_FD) || !defined(VFU_IRQ_TRIGGER_THREAD_SAFE)
#error "qdev-host needs the patched libvfio-user of third_party/libvfio-user (make vfu)"
#endif
static vfu_ctx_t *vfu;
static const qdp_device_ops *ops;
static void *priv;
static bool attached;
static guint vfu_watch;
static int vfu_realized;          /* atomic: vfu_irq_trigger() is usable from plugin threads */

/* v2 fields of the plugin, copied at load time; all zero for a v1 plugin, whose
 * qdp_device_ops ends at get_scanout and must not be read beyond it */
static uint32_t abi;
static struct {
    uint32_t flags;
    int  (*quiesce)(void *);
    void (*resume)(void *);
    void (*dma_register)(void *, const qdp_dma_region *);
    void (*dma_unregister)(void *, const qdp_dma_region *);
    bool (*get_cursor)(void *, qdp_cursor *);
    /* v3: warm-swap of the VARIABLE backing (see qdp.h). */
    const char *(*abi_tag)(void *);
    int  (*swap)(void *, const char *);
    /* v4: in-process REAL-backend reload (see qdp.h). */
    int  (*reload)(void *, const char *, uint32_t);
    const char *(*backend_report)(void *, char *, size_t);
} v2;
#define PLUGIN_DAMAGE (v2.flags & QDP_F_PLUGIN_DAMAGE)
/* v3 fields, likewise zero for an older plugin */
static struct {
    int  (*ui_info)(void *, const qdp_ui_info *);
} v3;
/* v5 fields (L118 U6b-1), likewise zero for an older plugin */
static struct {
    bool (*get_scanout_port)(void *, uint32_t, qdp_scanout *);
} v5;
/* v6 fields (L152 DISP-SLOT-CURSOR-01), likewise zero for an older plugin */
static struct {
    bool (*get_cursor_port)(void *, uint32_t, qdp_cursor *);
} v6;
/* v7 fields (L178 OUTPUT-ON-DEMAND), likewise zero for an older plugin */
static struct {
    int (*output_wanted)(void *, uint32_t, bool, uint64_t *);
    int (*output_bring)(void *, uint32_t, uint64_t);
} v7;

/* counters shown by SIGUSR2/--stats-interval and the control socket "stats";
 * the irq ones are bumped from plugin threads (atomics) */
static struct { uint64_t irq_ok, irq_drop, frame_calls, frames, cursor_calls, cursor_sent, quiesce, dma_maps, dma_unmaps; } hstat;

static bool plugin_exit;           /* v2 reset(LOST_CONN) returned QDP_RESET_EXIT */
static void host_exit(int status);

static int reset_cb(vfu_ctx_t *c, vfu_reset_type_t t)
{
    DBG("device reset (type %d)", t);
    int r = ops->reset ? ops->reset(priv, t) : 0;
    if (abi >= 2 && r == QDP_RESET_EXIT) {
        if (t == VFU_RESET_LOST_CONN) plugin_exit = true;
        else LOG("plugin returned QDP_RESET_EXIT for reset type %d (only meaningful for a lost connection)", t);
        return 0;
    }
    return r;
}

/* Guest RAM regions (v2): libvfio-user calls these on the main loop for every
 * DMA_MAP/DMA_UNMAP and for each region still mapped when the client goes away.
 * The identical re-map of a region already mapped is not forwarded again, so the
 * plugin sees one register and one unregister per region. */
static GHashTable *dma_map;       /* &region->iova -> qdp_dma_region*, regions known to the plugin */
static uint64_t dma_bytes;
static void dma_register(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    if (abi < 2) return;
    uint64_t iova = (uintptr_t)i->iova.iov_base;
    if (g_hash_table_lookup(dma_map, &iova)) { DBG("dma: identical re-map of 0x%" PRIx64 " not forwarded", iova); return; }
    qdp_dma_region *r = g_new0(qdp_dma_region, 1);
    *r = (qdp_dma_region){ .iova = iova, .len = i->iova.iov_len, .vaddr = i->vaddr, .fd = i->fd,
                           .fd_offset = i->fd_offset, .prot = i->prot };
    g_hash_table_insert(dma_map, &r->iova, r);
    dma_bytes += r->len; hstat.dma_maps++;
    DBG("dma map iova 0x%" PRIx64 " len 0x%" PRIx64 " fd %d offset 0x%" PRIx64 " vaddr %p prot %x",
        r->iova, r->len, r->fd, r->fd_offset, r->vaddr, r->prot);
    if (v2.dma_register) v2.dma_register(priv, r);
}
static void dma_unregister(vfu_ctx_t *c, vfu_dma_info_t *i)
{
    if (abi < 2) return;
    uint64_t iova = (uintptr_t)i->iova.iov_base;
    qdp_dma_region *r = g_hash_table_lookup(dma_map, &iova);
    if (!r) return;
    DBG("dma unmap iova 0x%" PRIx64 " len 0x%" PRIx64, r->iova, r->len);
    if (v2.dma_unregister) v2.dma_unregister(priv, r);    /* fd and vaddr stay valid until this returns */
    dma_bytes -= r->len; hstat.dma_unmaps++;
    g_hash_table_remove(dma_map, &iova);
}

/* Quiesce (v2 plugins with a quiesce op). libvfio-user asks before every
 * DMA_MAP, DMA_UNMAP, device reset (also FLR) and before dropping a lost
 * client. The plugin's quiesce is synchronous; resume() follows once
 * vfu_run_ctx() has handled the request. A refusal fails the client request
 * (it must not be EBUSY, which would mean "asynchronous" to libvfio-user). */
static bool plugin_quiesced;
static int quiesce_cb(vfu_ctx_t *c)
{
    if (plugin_quiesced) return 0;           /* a reset after a failed reply, same request */
    int r = v2.quiesce(priv);
    if (r < 0) { LOG("plugin refused to quiesce: %s", strerror(-r)); errno = r == -EBUSY ? EAGAIN : -r; return -1; }
    plugin_quiesced = true; hstat.quiesce++;
    return 0;
}
static void plugin_resume(void)
{
    if (!plugin_quiesced) return;
    plugin_quiesced = false;
    if (v2.resume) v2.resume(priv);
}

/* ----------------------------------------------- host services (ABI v2)
 * Called from any plugin thread. irq_trigger goes straight to the eventfd
 * (vfu_irq_trigger is thread-safe in the vendored libvfio-user and never waits
 * for the main loop). frame_ready/cursor_changed record what changed under
 * hs_lock and wake the main loop through an eventfd, once per batch. */
static int wake_fd = -1;
static pthread_mutex_t hs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {                     /* under hs_lock */
    bool frame, cursor, full;
    uint64_t seq;
    uint32_t x0, y0, x1, y1;        /* union of the damage since the last batch */
} hs;

static void wake_main(void) { uint64_t one = 1; if (write(wake_fd, &one, sizeof(one)) < 0 && errno != EAGAIN) LOG_SERVICE("wake: %s", strerror(errno)); }

static int host_irq_trigger(void *h, uint32_t subindex)
{
    if (!__atomic_load_n(&vfu_realized, __ATOMIC_ACQUIRE)) return -EINVAL;
    if (vfu_irq_trigger(vfu, subindex) < 0) {
        int e = errno;
        __atomic_add_fetch(&hstat.irq_drop, 1, __ATOMIC_RELAXED);
        return e == ENOENT ? -EINVAL : -e;  /* ENOENT: the client set no eventfd, i.e. not enabled */
    }
    __atomic_add_fetch(&hstat.irq_ok, 1, __ATOMIC_RELAXED);
    return 0;
}

static void host_frame_ready(void *h, const qdp_frame_info *f)
{
    pthread_mutex_lock(&hs_lock);
    bool kick = !hs.frame && !hs.cursor;
    if (f->w == 0 || f->h == 0) hs.full = true;
    else if (!hs.frame) { hs.x0 = f->x; hs.y0 = f->y; hs.x1 = f->x + f->w; hs.y1 = f->y + f->h; }
    else { hs.x0 = MIN(hs.x0, f->x); hs.y0 = MIN(hs.y0, f->y); hs.x1 = MAX(hs.x1, f->x + f->w); hs.y1 = MAX(hs.y1, f->y + f->h); }
    hs.seq = f->seq; hs.frame = true; __atomic_add_fetch(&hstat.frame_calls, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

static void host_frame_ready_port(void *h, uint32_t port, const qdp_frame_info *f);
static void host_cursor_changed_port(void *h, uint32_t port);

static void host_cursor_changed(void *h)
{
    pthread_mutex_lock(&hs_lock);
    bool kick = !hs.cursor;          /* KMS-ZC-FLIP-01: a frame may be held back for a pending flip; the cursor is not */
    hs.cursor = true; __atomic_add_fetch(&hstat.cursor_calls, 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

static void host_log(void *h, int level, const char *fmt, ...)
{
    static const char *pfx[] = { "error: ", "warning: ", "", "debug: " };
    if (level >= 3 && !opt.verbose) return;
    char buf[1024]; va_list ap;
    va_start(ap, fmt); vsnprintf(buf, sizeof(buf), fmt, ap); va_end(ap);
    size_t n = strlen(buf); while (n && buf[n - 1] == '\n') buf[--n] = 0;
    fprintf(stderr, "qdev-host: %s: %s%s\n", ops->name, pfx[level < 0 ? 0 : level > 3 ? 3 : level], buf);   /* one call: one line */
}

static int host_token;
static const qdp_host_ops host_ops = {
    .size = sizeof(qdp_host_ops), .host = &host_token, .irq_trigger = host_irq_trigger,
    .frame_ready = host_frame_ready, .cursor_changed = host_cursor_changed, .log = host_log,
    .frame_ready_port = host_frame_ready_port,   /* v5, L118 U6b-1 */
    .cursor_changed_port = host_cursor_changed_port,   /* v6, L152 DISP-SLOT-CURSOR-01 */
};

/* D-VFU-INTX-RESAMPLEFD: the KVM client's INTx resamplefd (libvfio-user vfu_irq_intx_unmask_fd).  KVM signals it at
 * the guest's EOI; each wakeup is the UNMASK the userspace INTx path sends as a message (the plugin's IRQ state
 * callback with mask = false).  Only requests change the fd, so the watch is re-synced after every vfu_run_ctx(),
 * before the main loop polls again (a closed fd is never polled). */
static guint intx_unmask_watch;
static uint64_t intx_unmask_gen;

static gboolean intx_unmask_cb(gint fd, GIOCondition cond, gpointer data)
{
    (void)fd; (void)cond; (void)data;
    if (vfu_irq_intx_unmask_signalled(vfu) < 0) LOG("INTx resamplefd: %s", strerror(errno));
    return G_SOURCE_CONTINUE;
}

static void intx_unmask_sync(void)
{
    uint64_t gen;
    int fd = vfu_irq_intx_unmask_fd(vfu, &gen);

    if (gen == intx_unmask_gen && (fd >= 0) == (intx_unmask_watch != 0)) return;
    intx_unmask_gen = gen;
    if (intx_unmask_watch) { g_source_remove(intx_unmask_watch); intx_unmask_watch = 0; }
    if (fd >= 0) intx_unmask_watch = g_unix_fd_add(fd, G_IO_IN, intx_unmask_cb, NULL);
}

static gboolean vfu_io_cb(gint fd, GIOCondition cond, gpointer data)
{
    if (!attached) {
        if (vfu_attach_ctx(vfu) < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return G_SOURCE_CONTINUE;
            LOG("vfu_attach_ctx: %s", strerror(errno)); host_log_exit(1);
        }
        attached = true;
        LOG("client attached");
    } else {
        int r = vfu_run_ctx(vfu), e = errno;
        intx_unmask_sync();               /* D-VFU-INTX-RESAMPLEFD: set, replaced, cleared or closed by this request */
        if (plugin_exit) {                /* lost client, and the plugin cannot serve another one */
            LOG("client detached; the plugin cannot serve another client (QDP_RESET_EXIT): exiting");
            host_exit(0);
        }
        plugin_resume();                  /* the map change (or reset) of this request is done */
        errno = e;
        if (r < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return G_SOURCE_CONTINUE;
            /* a v1 plugin's own asynchronous quiesce is pending: it calls vfu_device_quiesced() */
            if (errno == EBUSY) return G_SOURCE_CONTINUE;
            if (errno != ENOTCONN) { LOG("vfu_run_ctx: %s", strerror(errno)); host_log_exit(1); }
            attached = false;
            LOG("client detached, device state kept, waiting for the next client");
        } else {
            return G_SOURCE_CONTINUE;
        }
    }
    /* the poll fd changes on attach/detach: re-arm on the new one */
    vfu_watch = g_unix_fd_add(vfu_get_poll_fd(vfu), G_IO_IN, vfu_io_cb, NULL);
    return G_SOURCE_REMOVE;
}

/* The fields of the plugin's ABI version, copied once: nothing past them is read (a v1 plugin's qdp_device_ops ends at
 * get_scanout).  L118 U6b-1: separated from load_plugin so that harnesses adopt a plugin double the same way. */
static void adopt_plugin_ops(const qdp_device_ops *o)
{
    ops = o;
    abi = ops->abi_version;
    if (abi >= 2) {
        v2.flags = ops->flags; v2.quiesce = ops->quiesce; v2.resume = ops->resume;
        v2.dma_register = ops->dma_register; v2.dma_unregister = ops->dma_unregister; v2.get_cursor = ops->get_cursor;
    }
    if (abi >= 3) v3.ui_info = ops->ui_info;
    if (abi >= 3) { v2.abi_tag = ops->abi_tag; v2.swap = ops->swap; }
    if (abi >= 4) { v2.reload = ops->reload; v2.backend_report = ops->backend_report; }
    if (abi >= 5) v5.get_scanout_port = ops->get_scanout_port;
    if (abi >= 6) v6.get_cursor_port = ops->get_cursor_port;
    if (abi >= 7) { v7.output_wanted = ops->output_wanted; v7.output_bring = ops->output_bring; }
}

static void load_plugin(void)
{
    void *h = dlopen(opt.plugin, RTLD_NOW | RTLD_LOCAL | RTLD_NODELETE);   /* never unloaded */
    if (!h) { LOG("dlopen %s: %s", opt.plugin, dlerror()); host_log_exit(1); }
    qdp_plugin_v1_fn fn = (qdp_plugin_v1_fn)dlsym(h, QDP_PLUGIN_SYMBOL);
    if (!fn) { LOG("%s: no %s symbol", opt.plugin, QDP_PLUGIN_SYMBOL); host_log_exit(1); }
    const qdp_device_ops *o = fn();
    if (!o || o->abi_version < QDP_ABI_VERSION_MIN || o->abi_version > QDP_ABI_VERSION) {
        LOG("%s: ABI %u, host supports %u..%u", opt.plugin, o ? o->abi_version : 0, QDP_ABI_VERSION_MIN, QDP_ABI_VERSION);
        host_log_exit(1);
    }
    adopt_plugin_ops(o);
    LOG("plugin %s %s (ABI %u%s)", ops->name, ops->version, abi, PLUGIN_DAMAGE ? ", plugin damage" : "");
}

/* KMS-ZC-FLIP-01: zero-copy KMS scans the plugin's memfd and flips to a new buffer at vblank, so the buffer on
 * screen is still read after the get_scanout() that returned the next one.  Only a plugin that keeps the last two
 * fetched buffers unwritten (QDP_F_SCANOUT_RETAIN2, a v2 flag) may be scanned out directly; any other plugin, or
 * --kms-copy, gets the copy path. */
static bool kms_zero_copy_permitted(void)
{
    return !opt.kms_copy && abi >= 2 && (v2.flags & QDP_F_SCANOUT_RETAIN2);
}

static void kms_escalate_ask(void *ctx);
static void kms_negotiate_zero_copy(void)
{
    if (!kms) return;
    bool zc = kms_zero_copy_permitted();
    kms_set_allow_zero_copy(kms, zc);
    kms_set_escalate(kms, kms_escalate_ask, NULL);   /* residual (a): a refused flip's mode set on a transition's thread */
    if (!zc && !opt.kms_copy)
        LOG("kms: plugin %s does not retain its last two scanout buffers (no QDP_F_SCANOUT_RETAIN2): copy path", ops->name);
}

/* L93 (apple-virgl analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c)): libvfio-user's own warnings and
 * errors reach our log; without a log callback it drops them (e.g. vfu_irq_trigger "no fd for interrupt").  Plugin
 * threads can hit that one at raise rate, so: the first 20 messages, then at most one per 60 s with the number
 * suppressed before it.  Diagnostic only. */
static uint64_t vfu_log_count, vfu_log_suppressed;
static int64_t vfu_log_next_us;

static void vfu_log_cb(vfu_ctx_t *c, int level, const char *msg)
{
    (void)c;
    if (__atomic_add_fetch(&vfu_log_count, 1, __ATOMIC_RELAXED) > 20) {
        int64_t now = g_get_monotonic_time(), next = __atomic_load_n(&vfu_log_next_us, __ATOMIC_RELAXED);
        if (now < next || !__atomic_compare_exchange_n(&vfu_log_next_us, &next, now + 60 * G_USEC_PER_SEC, false,
                                                       __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            __atomic_add_fetch(&vfu_log_suppressed, 1, __ATOMIC_RELAXED);
            return;
        }
    }
    uint64_t sup = __atomic_exchange_n(&vfu_log_suppressed, 0, __ATOMIC_RELAXED);
    if (sup) LOG_SERVICE("libvfio-user %s: %s (%" PRIu64 " earlier messages suppressed)", level <= LOG_ERR ? "error" : "warning", msg, sup);
    else LOG_SERVICE("libvfio-user %s: %s", level <= LOG_ERR ? "error" : "warning", msg);
}

/* L130 PANEL-MODES-01 (panel_modes_offer, below) */
static panel_list_t host_panel;                    /* the --kms panel's guest list, from its probe (main loop only) */
static bool host_panel_known;                      /* host_panel holds the probe's record (n may be 0) */
static bool plugin_set_up;                         /* the plugin's setup returned (setup_vfu): its ops may be called */
static void panel_modes_ready(const char *why);

/* QDP_F_PUBLISH_AFTER_SETUP (qdp.h; audit decision 20261219T135556Z finding 3): the private name the context listens
 * at until publication ("" when the socket is bound at --socket itself, or once published) */
static char vfu_pending[sizeof(((struct sockaddr_un *)0)->sun_path)];

/* a start-up failure after the context exists: the private name goes with the process */
static _Noreturn void setup_vfu_exit(void)
{
    if (vfu_pending[0]) unlink(vfu_pending);
    host_log_exit(1);
}

static void setup_vfu(void)
{
    const bool late = abi >= 2 && (v2.flags & QDP_F_PUBLISH_AFTER_SETUP);
    const char *bind_path = opt.socket;

    unlink(opt.socket);
    if (late) {
        const int n = snprintf(vfu_pending, sizeof vfu_pending, "%s.%d~", opt.socket, (int)getpid());
        if (n < 0 || (size_t)n >= sizeof vfu_pending) {
            vfu_pending[0] = 0;
            LOG("vfio-user socket %s: no room for its private name before publication (%zu bytes of sun_path)",
                opt.socket, sizeof vfu_pending);
            host_log_exit(1);
        }
        unlink(vfu_pending);
        bind_path = vfu_pending;
    }
    vfu = vfu_create_ctx(VFU_TRANS_SOCK, bind_path, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!vfu) { LOG("vfu_create_ctx %s: %s", bind_path, strerror(errno)); setup_vfu_exit(); }
    if (vfu_setup_log(vfu, vfu_log_cb, LOG_WARNING) < 0) LOG("vfu_setup_log: %s", strerror(errno));
    qdp_host_env env = { .size = sizeof(env) };
    if (kms && kprobe_wait_ok(KMS_PROBE_EDID_WAIT_MS))   /* L124 D-KMS-OPEN-BEFORE-VFU: the vfio-user socket exists */
        env.edid = kms_edid(kms, &env.edid_len);
    else if (kms)
        LOG("kms: %s: the panel's EDID is not known (the card not opened within %d ms): the plugin is set up without it",
            opt.kms, KMS_PROBE_EDID_WAIT_MS);
    if (abi >= 2) env.host_ops = &host_ops;
    int r = ops->setup(vfu, opt.plugin_args, &env, &priv);
    if (r < 0) { LOG("plugin setup failed: %s", strerror(-r)); setup_vfu_exit(); }
    if (vfu_setup_device_reset_cb(vfu, reset_cb) < 0) { LOG("reset cb: %s", strerror(errno)); setup_vfu_exit(); }
    if (vfu_setup_device_dma(vfu, LIBVFIO_USER_MAX_DMA_REGIONS, dma_register, dma_unregister) < 0) {
        LOG("dma setup: %s", strerror(errno)); setup_vfu_exit();
    }
    if (v2.quiesce) vfu_setup_device_quiesce_cb(vfu, quiesce_cb);
    /* D-VFU-INTX-RESAMPLEFD: offer the KVM client's INTx resamplefd only when every request, reset and quiesce
     * completes on this main loop: the host's own synchronous quiesce wrapper (it never returns EBUSY).  A plugin
     * without it (ABI 1, or no v2 quiesce) may quiesce asynchronously (vfu_device_quiesced() from its thread could
     * close the fd behind this loop's watch): its client keeps the userspace INTx path (UNMASK messages). */
    if (v2.quiesce && vfu_setup_irq_intx_unmask_fd(vfu) < 0) { LOG("INTx resamplefd: %s", strerror(errno)); setup_vfu_exit(); }
    if (vfu_realize_ctx(vfu) < 0) { LOG("vfu_realize_ctx: %s", strerror(errno)); setup_vfu_exit(); }
    /* QDP_F_PUBLISH_AFTER_SETUP: the setup succeeded and the device is realized; only now does --socket exist (an
     * atomic rename of the listening socket's name: a client finds the realized device or nothing) */
    if (late) {
        if (rename(vfu_pending, opt.socket) != 0) {
            LOG("vfio-user socket %s: publication (rename from %s) failed: %s", opt.socket, vfu_pending,
                strerror(errno));
            setup_vfu_exit();
        }
        vfu_pending[0] = 0;
    }
    __atomic_store_n(&vfu_realized, 1, __ATOMIC_RELEASE);
    vfu_watch = g_unix_fd_add(vfu_get_poll_fd(vfu), G_IO_IN, vfu_io_cb, NULL);
    LOG("vfio-user socket %s", opt.socket);
    plugin_set_up = true;
    panel_modes_ready("setup");                    /* L130 PANEL-MODES-01: when the probe ended first */
}

/* ---------------------------------------------------------- display core */
typedef struct sink sink_t;
struct sink {
    const char *name;
    void (*scanout)(sink_t *s);                                       /* mode changed or disabled */
    void (*update)(sink_t *s, int x, int y, int w, int h);            /* damage */
    void *priv;
    /* IDLE-PATH-1a: the plugin moved to another slot of the SAME mode (scanout-flip.h FLIP): only sinks that bind a specific
     * buffer (ScanoutMap listeners, zero-copy KMS) re-point; NULL = nothing to do (they copy from disp.pix on update) */
    void (*flip)(sink_t *s);
};

static GPtrArray *listeners;   /* listener_t*, Display1 listeners (defined below) */
static bool port0_listener_held(void);
static struct {
    qdp_scanout cur;        /* current scanout (enabled == false: blank) */
    qdp_scanout_maps maps;  /* IDLE-PATH-1a: the mapped slots of the current mode (scanout-flip.h), one map per slot */
    uint8_t *pix;           /* first pixel of the current slot */
    uint64_t flips;         /* slot flips taken without a mode change */
    uint8_t *shadow;        /* last pixels sent (width*4*height, packed); none with plugin damage */
    bool shadow_stale;
    GPtrArray *sinks;
    uint64_t seq;           /* last presented frame: the plugin's seq, or a count of damaged ticks */
    /* KMS-ZC-FLIP-01: a zero-copy page flip to the last fetched slot is in flight.  The panel scans the slot fetched
     * before it until the flip's vblank, and the plugin keeps only the last two fetched slots unwritten, so no new slot
     * is fetched until kms_set_fetch_ready()'s callback; frame_ready() batches and their damage wait in hs meanwhile. */
    bool zc_wait;
} disp;

/* L152 DISP-SLOT-CURSOR-01 (qdp v6): a slot's cursor plane, the last get_cursor_port() result (port 0's is `cur`):
 * CursorDefine when the image changes (serial), MouseSet when anything changes, kept for the slot's later listeners */
typedef struct slot_cursor {
    bool have, visible;
    int32_t x, y;               /* the image's top-left, slot scanout pixels */
    uint32_t hot_x, hot_y, w, h;
    uint64_t serial;
    GBytes *img;                /* w*h*4 bytes, ARGB8888 host order; NULL: no image (nothing shown) */
} slot_cursor_t;

/* L118 U6b-1 (DISP-SLOT-EXPORT-01): a guest display slot whose frames the plugin exports (qdp v5 get_scanout_port /
 * frame_ready_port), shown on its own Display1 p2p server (--display-slot-p2p DIR: DIR/display<k>.sock): one Console
 * (head 0) whose scanout is the slot's, no input, clipboard or audio.  L152 DISP-SLOT-CURSOR-01 (qdp v6): the slot's
 * cursor plane goes to the slot's listeners (get_cursor_port, after cursor_changed_port), independent of its frames.
 * The slot's display is the guest's, its monitor the client's (the VM's per-connector display process); the --kms
 * panel, screendumps, port 0's cursor plane and the control socket's frame/screendump stay port 0's.  Main loop only,
 * except the frame_ready_port() and cursor_changed_port() batches (hs_*), which are under hs_lock.  slot_disps[k] is
 * set once, before the main loop runs, and never freed. */
typedef struct slot_disp {
    uint32_t port;
    char *path;
    qdp_scanout cur;            /* the slot's current scanout (enabled false: nothing shown) */
    qdp_scanout_maps maps;      /* the mapped buffers of its current mode (scanout-flip.h) */
    uint8_t *pix;               /* first pixel of the current buffer */
    GPtrArray *listeners;       /* listener_t* registered on this slot's consoles */
    GPtrArray *exports;         /* export_t* of this slot's server connections */
    uint64_t seq, frames;
    bool hs_frame, hs_full;     /* under hs_lock: the frame_ready_port() batch, as hs for port 0 */
    uint64_t hs_seq;
    uint32_t hs_x0, hs_y0, hs_x1, hs_y1;
    unsigned custody_orphans;   /* L118 U6b-1 R4: custody listeners closed here while they held a scanout */
    slot_cursor_t cursor;       /* L152: the slot's cursor plane (main loop) */
    bool hs_cursor;             /* under hs_lock: the cursor_changed_port() batch */
    uint64_t cursor_calls;      /* under hs_lock: cursor_changed_port() calls */
    uint64_t cursor_sent;       /* main loop: cursor changes sent to the slot's listeners */
} slot_disp_t;
static slot_disp_t *slot_disps[QDP_DISPLAY_PORTS_MAX];   /* [k] for each exported slot k >= 1; [0] stays NULL */
static uint64_t slot_frame_drops;                         /* frame_ready_port() for a port without an export */
static uint64_t slot_cursor_drops;                        /* L152: cursor_changed_port() for a port without an export */
static void disp_presented(uint64_t seq);
static bool ctl_shots_pending(void);

/* L178 OUTPUT-ON-DEMAND (qdp v7): port 0's picture is copied to host memory only while somebody takes it: a Display1
 * listener, the --kms panel (held, or its transition under way), a screendump or SIGUSR1 dump that waits.  output_by()
 * is the one place that says who does; output_update() tells the plugin when "somebody" and "nobody" change.  It runs
 * before every wait of the main loop (output_source), so no path that ends a use has to remember it.
 * Whoever comes has a request of its own (output_req_t, output_open): the guest's current frame at that moment (need:
 * the plugin's count of the guest's frames), its own begin, its own end.  It is answered by a scanout fetched after it
 * began whose picture is that frame or a newer one (qdp_scanout.gen, output_settle), never by what was fetched before.
 * Until then a listener is sent nothing, a dump waits, the panel shows black in the guest's mode.  The plugin is asked
 * (output_bring) when the request begins and by a timer while one is open (output_poll): a copy that failed, or that a
 * new mode discarded, is made again.  Each look first takes what is there, then ends what waited too long
 * (OUTPUT_FRESH_MS, or a stopped device): a dump fails; a listener and the panel are shown the newest there is (late)
 * and their request stays open for the newer one.
 * Main loop only. */
enum { OUT_VIEWER = 1, OUT_PANEL = 2, OUT_DUMP = 4, OUT_ALWAYS = 8, OUT_START = 16 };
#define OUTPUT_POLL_MS 250
#define OUTPUT_FRESH_MS 3000
typedef struct {
    bool open;
    bool late;                     /* shown an older picture meanwhile: it waited too long */
    bool waited;                   /* counted in out.waits: its picture was not there yet */
    uint64_t need, fetches;        /* the picture's lowest generation; out.fetches when it began */
    double t0;
} output_req_t;
static struct {
    bool ready;                    /* the plugin is set up and has output_wanted and output_bring */
    bool always;                   /* QDEV_HOST_OUTPUT_ALWAYS=1 (tests): wanted throughout, as before this unit */
    bool forced;                   /* the plugin brings every frame whatever it is told (its diagnostics) */
    bool black;                    /* the panel was given a black picture for the one it waits for */
    double stopped;                /* when the last output_bring() said that the device makes no pictures; else 0 */
    unsigned by;                   /* who took it at the last update (OUT_*); OUT_START: the plugin's initial state */
    uint64_t fetches;              /* get_scanout() calls that gave port 0's scanout */
    bool fetch;                    /* a request's picture is in the plugin's scanout: fetched as soon as that is open */
    guint poll, soon;
    output_req_t usr1, panel;      /* the listeners' and the control clients' are their own */
    uint64_t waits;                /* requests whose picture was not there yet, and the longest such wait */
    double wait_max;
} out;
static bool output_waits(const output_req_t *r) { return r->open && !r->late; }
static bool output_open(output_req_t *r);
static void output_ask(void);
static void output_ask_soon(void);
static void output_update(void);
static void output_start(void);

static void *disp_mmap(void *ud, int fd, size_t aligned, size_t len)
{
    (void)ud;
    uint8_t *m = mmap(NULL, len, PROT_READ, MAP_SHARED, fd, aligned);
    if (m == MAP_FAILED) { LOG("mmap scanout: %s", strerror(errno)); return NULL; }
    return m;
}
static void disp_munmap(void *ud, void *base, size_t len) { (void)ud; munmap(base, len); }
static void disp_maps_init(void)
{
    if (!disp.maps.map) { disp.maps.map = disp_mmap; disp.maps.unmap = disp_munmap; disp.maps.page = sysconf(_SC_PAGESIZE); }
}

static void disp_unmap(void)
{
    disp_maps_init();
    qdp_scanout_maps_clear(&disp.maps);
    disp.pix = NULL;
    g_free(disp.shadow); disp.shadow = NULL;
}

static bool disp_map(const qdp_scanout *s)
{
    disp_maps_init();
    disp.pix = qdp_scanout_maps_get(&disp.maps, s);
    if (!disp.pix) return false;
    if (!PLUGIN_DAMAGE && !disp.shadow) disp.shadow = g_malloc0((size_t)s->width * 4 * s->height);
    return true;
}

/* Compare the live framebuffer with the shadow; return the damage rectangle. */
static bool disp_damage(int *rx, int *ry, int *rw, int *rh)
{
    const qdp_scanout *s = &disp.cur;
    int w = s->width, h = s->height;
    int y0 = -1, y1 = -1, x0 = w, x1 = -1;
    for (int y = 0; y < h; y++) {
        const uint32_t *live = (const uint32_t *)(disp.pix + (size_t)y * s->stride);
        uint32_t *sh = (uint32_t *)(disp.shadow + (size_t)y * w * 4);
        if (memcmp(live, sh, (size_t)w * 4) == 0) continue;
        int a = 0, b = w - 1;
        while (a < w && live[a] == sh[a]) a++;
        while (b > a && live[b] == sh[b]) b--;
        if (y0 < 0) y0 = y;
        y1 = y;
        if (a < x0) x0 = a;
        if (b > x1) x1 = b;
        memcpy(sh, live, (size_t)w * 4);
    }
    if (y0 < 0) return false;
    *rx = x0; *ry = y0; *rw = x1 - x0 + 1; *rh = y1 - y0 + 1;
    return true;
}

static void cursor_refresh_after_scanout(void);

static void disp_notify_scanout(void)
{
    for (guint i = 0; i < disp.sinks->len; i++) {
        sink_t *s = g_ptr_array_index(disp.sinks, i);
        if (s->scanout) s->scanout(s);
    }
}

/* Take a new scanout from the plugin; on a mode change tell the sinks. Returns true when the mode changed (the next
 * update must then cover everything).  IDLE-PATH-1a (scanout-flip.h; reference QEMU apple-gfx.m: the console surface is set
 * once per mode, frames update it): a FLIP to another slot of the same mode re-points disp.pix (each slot mapped once per
 * mode), keeps the shadow, logs nothing and only re-points the sinks that bind a buffer; it is not a mode change. */
static bool disp_set_mode(const qdp_scanout *now)
{
    const enum qdp_scanout_change ch = qdp_scanout_classify(&disp.cur, now);
    disp.cur.gen = now->gen;                       /* L178: the same buffer may hold a newer picture */
    if (ch == QDP_SC_SAME) return false;
    if (ch == QDP_SC_FLIP && disp_map(now)) {
        disp.cur = *now;
        disp.flips++;
        for (guint i = 0; i < disp.sinks->len; i++) {
            sink_t *s = g_ptr_array_index(disp.sinks, i);
            if (s->flip) s->flip(s);
        }
        return false;
    }
    disp_unmap();
    disp.cur = *now;
    if (now->enabled && !disp_map(now)) disp.cur.enabled = false;
    LOG("scanout %s %ux%u stride %u fmt 0x%x", disp.cur.enabled ? "on" : "off",
        now->width, now->height, now->stride, now->pixman_format);
    disp_notify_scanout();
    /* A plugin may express its cursor in the new scanout's coordinates.
     * Refresh after the mode reaches the sinks, including a deferred fetch. */
    cursor_refresh_after_scanout();
    return true;
}

static void disp_feed(int x, int y, int w, int h)
{
    for (guint i = 0; i < disp.sinks->len; i++) {
        sink_t *s = g_ptr_array_index(disp.sinks, i);
        if (s->update) s->update(s, x, y, w, h);
    }
}

/* no fetch now: KMS-ZC-FLIP-01 a zero-copy flip in flight; L118 a KX_SCANOUT presents the current scanout (kx_done
 * fetches what waited) */
/* residual part 1: a take presents the scanout of its snapshot on its thread: nothing is fetched until it ended (the
 * slot it scans stays the producer's held one; kx_done fetches the frames batched meanwhile) */
static bool disp_fetch_shut(void)
{
    return disp.zc_wait || kx.kind == KX_SCANOUT || kx.kind == KX_TAKE || kx.kind == KX_START;
}

/* polling path (v1, and v2 without QDP_F_PLUGIN_DAMAGE): damage by comparison */
static gboolean disp_tick(gpointer data)
{
    if (ops->tick && abi < 2) ops->tick(priv);    /* v1 hosts always ticked at the poll rate; v2 honours tick_ms */
    if (!ops->get_scanout) return G_SOURCE_CONTINUE;
    if (disp_fetch_shut()) return G_SOURCE_CONTINUE;   /* the next tick after the flip's vblank / kx_done fetches */
    if (port0_listener_held()) return G_SOURCE_CONTINUE;   /* D-PORT0-SYNC-SCANOUTMAP: a later tick after the reply */
    qdp_scanout now = { .gen = 0 };                /* L178: a plugin before v7 does not fill gen */
    if (!ops->get_scanout(priv, &now)) return G_SOURCE_CONTINUE;
    bool first = false;
    if (disp_set_mode(&now)) {
        if (!disp.cur.enabled) return G_SOURCE_CONTINUE;
        /* first frame: everything is damage */
        memset(disp.shadow, 0xff, (size_t)now.width * 4 * now.height);
        first = true;
    }
    if (!disp.cur.enabled) return G_SOURCE_CONTINUE;
    /* nobody needs damage rectangles: zero-copy KMS reads the memfd itself, no Display1 listener
     * is attached and no screendump waits for a frame */
    if (listeners->len == 0 && !ctl_shots_pending() && (!kms || (kx.held ? kx.zc : kms_zero_copy(kms)))) { disp.shadow_stale = true; return G_SOURCE_CONTINUE; }
    bool baseline = disp.shadow_stale;   /* the shadow is old: this compare only refreshes it, it is no new frame */
    if (disp.shadow_stale) { memset(disp.shadow, 0xff, (size_t)disp.cur.width * 4 * disp.cur.height); disp.shadow_stale = false; }
    int x, y, w, h;
    double t0 = now_s();
    bool dmg = disp_damage(&x, &y, &w, &h);
    /* L118 R3 (audit HOLD 20261208T082104Z): a shadow refilled with the 0xff sentinel - a mode's first frame, a stale
     * shadow (kx_done after a KX_SCANOUT, a zero-copy stretch) - cannot tell an all-0xffffffff pixel from no change:
     * the compare only refreshes it and the whole frame is the damage */
    if (first || baseline) { x = 0; y = 0; w = (int)disp.cur.width; h = (int)disp.cur.height; dmg = true; }
    double tc = now_s() - t0;
    tstat.ticks++; tstat.cmp_sum += tc; if (tc > tstat.cmp_max) tstat.cmp_max = tc;
    if (dmg) {
        tstat.damaged++; last_damage_t = t0;
        disp_feed(x, y, w, h);
        if (!baseline) disp_presented(disp.seq + 1);
    }
    /* adaptive polling: drop to --idle-fps after --idle-after seconds without damage */
    if (opt.idle_fps > 0 && opt.idle_fps < opt.fps) {
        bool want_idle = !dmg && (t0 - last_damage_t) > opt.idle_after;
        if (want_idle != poll_idle) {
            poll_idle = want_idle;
            DBG("poll rate -> %d Hz", poll_idle ? opt.idle_fps : opt.fps);
            g_timeout_add(1000 / (poll_idle ? opt.idle_fps : opt.fps), disp_tick, NULL);
            return G_SOURCE_REMOVE;
        }
    }
    return G_SOURCE_CONTINUE;
}

/* plugin damage path (QDP_F_PLUGIN_DAMAGE): one batch of frame_ready() calls */
static void disp_frame(uint64_t seq, bool full, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    qdp_scanout now = { .gen = 0 };
    hstat.frames++;
    if (!ops->get_scanout || !ops->get_scanout(priv, &now)) return;
    out.fetches++;
    if (disp_set_mode(&now)) full = true;
    if (!disp.cur.enabled) return;
    uint32_t W = disp.cur.width, H = disp.cur.height;
    if (full) { x0 = 0; y0 = 0; x1 = W; y1 = H; }
    x1 = MIN(x1, W); y1 = MIN(y1, H);
    if (x0 < x1 && y0 < y1) disp_feed(x0, y0, x1 - x0, y1 - y0);
    disp_presented(seq);
}

/* v2: the initial scanout, once right after setup() (a QDP_F_PLUGIN_DAMAGE
 * plugin is otherwise asked only after frame_ready()) */
static void disp_initial(void)
{
    qdp_scanout now = { .gen = 0 };
    output_start();
    if (abi < 2 || !ops->get_scanout || !ops->get_scanout(priv, &now)) return;
    if (!disp_set_mode(&now) || !disp.cur.enabled) return;
    if (disp.shadow) memset(disp.shadow, 0xff, (size_t)disp.cur.width * 4 * disp.cur.height);   /* polling: first tick sends all */
    else disp_feed(0, 0, disp.cur.width, disp.cur.height);
}

/* v2: plugin tick at its own tick_ms */
static gboolean plugin_tick(gpointer data) { ops->tick(priv); return G_SOURCE_CONTINUE; }

/* L93 (apple-virgl analysis/20261206-MAPPER-MAP-HANG.md, INTx stall candidate (c)): the plugin's intx_* (and, since
 * D-PVG-MSI-DISABLED-RAISE, irq_*) backend report tokens, space-joined into out; "" without a v4 report.  uniq-vgpu reports its INTx line and failed-trigger
 * episodes there.  This is the durable, queryable receipt: the plugin's "intx: ... trigger failed" log line is best
 * effort (pvg_enqueue_log_owned drops at its queue limit).
 * Report contract (R3, audit HOLD 20261206T153423Z finding 2): the plugin puts its structured key=value tokens
 * before the first quoted free-text value, whose text is not escaped (uniq-vgpu's last_reload_error can read
 * "the guest's ...").  So the scan runs from the start and STOPS at the first token holding a quote: no quote
 * pairing, no reading of free text; an intx_ word after it is never taken.
 * Every backend_report caller runs on this main loop, as do the plugin's other backing_lock holders (reload, swap).
 * uniq-vgpu's report also takes its irq_lock briefly for the INTx snapshot (see the R3 evidence on that wait). */
#define BACKEND_REPORT_MAX 4096
/* L177 SLOT-FRAME-STATS: one of uniq-vgpu's slot frame tokens, slot<k>_ingress|signals|merged|dropped|jobs|
 * jobs_timed|job_ms_sum|job_ms_max=<value> (k: decimal digits; uniq-vgpu pvg_backend_report).  slot<k>_kept and
 * every other slot<k>_ name are not: they are no stats */
static bool plugin_slot_frame_token(const char *t, size_t len)
{
    static const char *const keys[] = { "ingress=", "signals=", "merged=", "dropped=", "jobs=", "jobs_timed=",
                                        "job_ms_sum=", "job_ms_max=" };
    size_t i = 4;

    if (len <= 4 || strncmp(t, "slot", 4)) return false;
    while (i < len && t[i] >= '0' && t[i] <= '9') i++;
    if (i == 4 || i >= len || t[i] != '_') return false;
    i++;
    for (size_t k = 0; k < sizeof(keys) / sizeof(keys[0]); k++) {
        const size_t kl = strlen(keys[k]);
        if (len - i > kl && !strncmp(t + i, keys[k], kl)) return true;
    }
    return false;
}

static const char *plugin_intx_tokens(char *out, size_t outlen)
{
    char rep[BACKEND_REPORT_MAX];
    size_t n = 0;

    out[0] = 0;
    if (abi < 4 || !v2.backend_report || !v2.backend_report(priv, rep, sizeof(rep))) return out;
    for (const char *p = rep; *p;) {
        while (*p == ' ') p++;
        const char *t = p;
        while (*p && *p != ' ') p++;
        size_t len = (size_t)(p - t);
        if (memchr(t, '\'', len)) break;            /* the first quoted free-text value: the structured part ends */
        /* D-PVG-MSI-DISABLED-RAISE: irq_* tokens too (irq_msi_disabled_raises: raises while the client had MSI
         * disabled, not signalled and not counted in irqs dropped), so they appear wherever irqs dropped does */
        /* L177 SLOT-FRAME-STATS: and the slot frame tokens (plugin_slot_frame_token), for the D1 J8 discriminator */
        /* L178 OUTPUT-ON-DEMAND: and output_skipped=, the frames not copied while nobody took port 0's picture */
        if (((len > 5 && !strncmp(t, "intx_", 5)) || (len > 4 && !strncmp(t, "irq_", 4)) ||
             (len > 15 && !strncmp(t, "output_skipped=", 15)) ||
             plugin_slot_frame_token(t, len)) && n + len + 2 <= outlen) {
            n += (size_t)snprintf(out + n, outlen - n, "%s%.*s", n ? " " : "", (int)len, t);
        }
    }
    return out;
}

/* D-L165-RECOVERY-FLAG r2 (REWORK 20261220T004043Z): the reload admission's report fields (device_available,
 * state_handover, handover_flush) are read from the report's STRUCTURED PREFIX only: the tokens from the start up
 * to, not including, the first token that begins with path= or holds a quote.  path='s value is the recorded library
 * pathname, unquoted, and may hold spaces (uniq-vgpu's startup library), so no word after it is a field; the quoted
 * values are free text (R3).  Every gate field of every in-tree producer precedes path= (uniq-vgpu
 * pvg_backend_report, test-v2).  plugin_intx_tokens reads further, past path=, for uniq-vgpu's irq_* receipts: it
 * feeds diagnostics only, no gate.
 * The number of KEY=... tokens (exact key) in the prefix; *val / *vlen: the first one's value. */
static unsigned plugin_report_field(const char *rep, const char *key, const char **val, size_t *vlen)
{
    const size_t klen = strlen(key);
    unsigned n = 0;

    *val = NULL;
    *vlen = 0;
    for (const char *p = rep; *p;) {
        while (*p == ' ') p++;
        const char *t = p;
        while (*p && *p != ' ') p++;
        const size_t len = (size_t)(p - t);
        if (!len) break;
        if (memchr(t, '\'', len) || (len >= 5 && !strncmp(t, "path=", 5))) break;   /* the structured prefix ends */
        if (len > klen && t[klen] == '=' && !strncmp(t, key, klen) && n++ == 0) {
            *val = t + klen + 1;
            *vlen = len - klen - 1;
        }
    }
    return n;
}

/* true only when the structured prefix holds exactly one KEY field and its value is exactly WANT; no field, a
 * duplicate (conflicting or equal) or any other value: false, so the admission falls back to its refusal */
static bool plugin_report_field_is(const char *rep, const char *key, const char *want)
{
    const char *v;
    size_t vlen;

    return plugin_report_field(rep, key, &v, &vlen) == 1 && vlen == strlen(want) && !memcmp(v, want, vlen);
}

static void print_stats(bool reset)
{
    struct rusage ru; getrusage(RUSAGE_SELF, &ru);
    LOG("stats: ticks %llu (damaged %llu, poll %d Hz), compare avg %.3f ms max %.3f ms, process cpu %.2fs user %.2fs sys",
        (unsigned long long)tstat.ticks, (unsigned long long)tstat.damaged, poll_idle ? opt.idle_fps : opt.fps,
        tstat.ticks ? tstat.cmp_sum / tstat.ticks * 1e3 : 0.0, tstat.cmp_max * 1e3,
        ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6, ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6);
    if (abi >= 2)
        LOG("stats: v2: frames %" PRIu64 " (frame_ready %" PRIu64 "), seq %" PRIu64 ", irqs %" PRIu64 " (dropped %" PRIu64 "), dma %u regions %" PRIu64 " MiB, quiesce %" PRIu64 ", cursor %" PRIu64 "/%" PRIu64 ", flips %" PRIu64,
            hstat.frames, __atomic_load_n(&hstat.frame_calls, __ATOMIC_RELAXED), disp.seq,
            __atomic_load_n(&hstat.irq_ok, __ATOMIC_RELAXED), __atomic_load_n(&hstat.irq_drop, __ATOMIC_RELAXED),
            g_hash_table_size(dma_map), dma_bytes >> 20, hstat.quiesce, hstat.cursor_sent, __atomic_load_n(&hstat.cursor_calls, __ATOMIC_RELAXED), disp.flips);
    /* L152 DISP-SLOT-CURSOR-01: each exported slot's frames and cursor (sent / cursor_changed_port calls) */
    for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX; k++) {
        slot_disp_t *sd = slot_disps[k];
        if (!sd) continue;
        pthread_mutex_lock(&hs_lock);
        uint64_t calls = sd->cursor_calls;
        pthread_mutex_unlock(&hs_lock);
        LOG("stats: slot %u: frames %" PRIu64 ", seq %" PRIu64 ", cursor %" PRIu64 "/%" PRIu64, k, sd->frames, sd->seq,
            sd->cursor_sent, calls);
    }
    char intx[BACKEND_REPORT_MAX];   /* L177: room for the slot frame tokens too */
    if (*plugin_intx_tokens(intx, sizeof(intx))) LOG("stats: plugin %s", intx);
    uint64_t lw, lr, lmax;   /* D9: what the bounded admission wait of qdev-host's own records cost (process total) */
    if (host_logger && qdp_host_async_admit_stats_v1(host_logger, &lw, &lr, &lmax) == 0)
        LOG("stats: log admission: waits %" PRIu64 " refused %" PRIu64 " max %.3f ms", lw, lr, lmax / 1e6);
    if (kms && !kx.held) kms_stats(kms, stderr, reset);   /* L124: a held sink is the transition's */
    if (reset) memset(&tstat, 0, sizeof(tstat));
}
static gboolean on_sigusr2(gpointer data) { print_stats(true); return G_SOURCE_CONTINUE; }
static gboolean on_stats_timer(gpointer data) { print_stats(true); return G_SOURCE_CONTINUE; }

/* ---------------------------------------------------------------- KMS sink */
static void disp_take_frame(void);
/* KMS-ZC-FLIP-01: the slot handed to zero-copy KMS is on screen (or zero-copy ended): fetch the frames that waited */
static void disp_fetch_ready(void *ctx)
{
    (void)ctx;
    disp.zc_wait = false;
    disp_take_frame();
}
/* L178 OUTPUT-ON-DEMAND: what the panel shows while its picture is awaited: a black one of the guest's size (so in the
 * guest's mode: the picture that follows sets none).  A new reference; NULL: it is given the current scanout */
static GBytes *output_black(void)
{
    if (!output_waits(&out.panel) || !disp.cur.enabled || !disp.cur.width || !disp.cur.height) return NULL;
    const size_t n = (size_t)(disp.cur.height - 1) * disp.cur.stride + (size_t)disp.cur.width * 4;
    out.black = true;
    return g_bytes_new_take(g_malloc0(n), n);
}
/* L124 QDEVHOST-PANEL-BAR0-01: while a transition holds the sink, its scanout, damage and (zero-copy) flips are owed:
 * the whole current scanout goes to the sink once the transition ended (kx_done).  A deferred mode or flip keeps the
 * host from fetching a newer slot until the old scanout is replaced or stopped, so the producer retains it.
 * kms_sink_present: the current scanout to the sink on this loop (a flip, owed damage, the take's present). */
static void kms_sink_present(sink_t *s)
{
    if (kx.held) { kx.scanout_owed = true; if (kx.zc) disp.zc_wait = true; return; }
    if (kms_zero_copy(kms))
        kms_set_fetch_ready(kms, disp_fetch_ready, NULL);
    g_autoptr(GBytes) black = output_black();      /* L178 */
    if (black ? kms_scanout_snapshot(kms, black, disp.cur.width, disp.cur.height, disp.cur.stride, true, -1, 0)
              : kms_scanout(kms, disp.pix, disp.cur.width, disp.cur.height, disp.cur.stride, disp.cur.enabled,
                            disp.cur.fd, disp.cur.offset))
        disp.zc_wait = true;
}
static bool kx_begin(kx_kind_t kind, void *client);
static void kx_resume_waiters(void);
/* L118 D-KMS-OWNER-FRAME-IOCTLS: the guest's scanout change (disp_notify_scanout).  The owner's mode set or CRTC off
 * may wait in the kernel (modeset lock, the commit itself): a KX_SCANOUT.  A standby sink only records it (no ioctl). */
static void kms_sink_scanout(sink_t *s)
{
    if (kx.held) { kx.mode_owed = true; kms_sink_present(s); return; }
    /* (a hand-back in flight holds no sink: on this loop, as before) */
    if (kms_is_owner(kms) && kx.kind == KX_NONE && kx_begin(KX_SCANOUT, NULL)) return;
    kms_sink_present(s);       /* standby: recorded only (no ioctl); a hand-back in flight: on this loop, as before */
}
static void kms_sink_update(sink_t *s, int x, int y, int w, int h)
{
    /* a KX_SCANOUT presents this very frame whole (no other is fetched while it runs): no damage owed to it */
    if (kx.held) { if (kx.kind != KX_SCANOUT) kx.scanout_owed = true; return; }
    if (output_waits(&out.panel)) return;          /* L178: an older frame: the panel stays black (output_panel_show) */
    /* R4 (audit HOLD 20261208T114832Z): after a zero-copy exit turned the CRTC off, this update is the copied mode set
     * (kms_update's resume): a SETCRTC that may wait in the kernel.  A KX_SCANOUT presents it from a snapshot of this
     * frame (kx_begin, on this loop), copy only; no frame is fetched meanwhile, panel requests wait for it */
    if (kms_update_owes_mode(kms)) {
        if (kx.kind != KX_NONE) { kx.resume_owed = true; return; }   /* a hand-back: kx_done begins it */
        kx.resume = true;
        if (!kx_begin(KX_SCANOUT, NULL)) kx.resume = false;           /* (a KX_SCANOUT always begins: R2 retry) */
        return;
    }
    kms_update(kms, disp.pix, disp.cur.stride, x, y, w, h);
}
/* IDLE-PATH-1a: zero-copy KMS scans the slot itself (fd + offset); copy mode reads disp.pix.  KMS-ZC-FLIP-01: the slot
 * change is a page flip at vblank; no other slot is fetched until it completed (disp.zc_wait, disp_fetch_ready) */
static void kms_sink_flip(sink_t *s)
{
    if (kx.held) { if (kx.zc) { disp.zc_wait = true; kx.scanout_owed = true; } return; }
    if (!kms_zero_copy(kms)) return;
    disp.zc_wait = true;
    kms_sink_present(s);
}
/* physical connector hot-plug -> run the hooks (e.g. tbctl.py plug/unplug) */
static gboolean kms_hotplug_poll(gpointer data)
{
    static char last[32];
    if (!kms) return G_SOURCE_REMOVE;              /* L124 D-KMS-OPEN-BEFORE-VFU: a failed probe left no panel */
    if (kx.held) return G_SOURCE_CONTINUE;         /* L124: a held sink is the transition's; the next poll looks */
    const char *st = kms_connector_status(kms);
    if (last[0] && strcmp(last, st) != 0) {
        LOG("%s: %s -> %s", kms_connector_name(kms), last, st);
        const char *cmd = !strcmp(st, "connected") ? opt.on_connect : (!strcmp(st, "disconnected") ? opt.on_disconnect : NULL);
        if (cmd) { g_autoptr(GError) err = NULL; if (!g_spawn_command_line_async(cmd, &err)) LOG("hook: %s", err->message); }
    }
    g_strlcpy(last, st, sizeof(last));
    return G_SOURCE_CONTINUE;
}
/* Teardown is the last call into the plugin; the plugin is never dlclose()d.
 * After a v2 teardown the process leaves with _exit(): threads the plugin
 * could not join (GPU driver, QMetal) must not race library destructors. */
static int panel_publish(bool owner, int lock_ms);
static void panel_failover_on_exit(void);
static void host_exit(int status)
{
    /* L124 QDEVHOST-PANEL-BAR0-01: a transition in flight ends first (its thread may wait in the kernel for a modeset
     * lock); then the sink is this loop's again and closes as usual (master goes with the close, then display-owner).
     * Its client gets no reply: the instance is going away. */
    if (kx.kind && kx.threaded) {
        LOG("kms: exit: waiting for the panel transition in flight");
        pthread_join(kx.thread, NULL);
        kx.threaded = false;
    }
    if (kx.retry_src) { g_source_remove(kx.retry_src); kx.retry_src = 0; }   /* R2: a KX_SCANOUT still without a thread */
    if (kx.esc_src) { g_source_remove(kx.esc_src); kx.esc_src = 0; }       /* residual (a): not begun any more */
    if (kprobe_retry_src) { g_source_remove(kprobe_retry_src); kprobe_retry_src = 0; }   /* L124: no probe retry */
    if (kx.held) { kms_unhold(kms); kx.held = false; }
    kx.kind = KX_NONE;
    print_stats(false);    /* L93: irqs / irqs dropped of this instance reach the journal at every orderly exit */
    bool owned = kms && kms_is_owner(kms);        /* PANEL-HANDOVER-01: master goes with the close, then display-owner */
    if (kms) kms_close(kms);
    kms = NULL;
    if (owned) panel_publish(false, PANEL_OWNER_LOCK_MS);
    /* L124 PANEL-FAILOVER-01: the panel goes to another running guest of the seat ring, not to nobody (panel-owner.h).
     * After the close and the record's "none": the target's take finds the master free and nothing to release.  Bounded
     * (PANEL_FAILOVER_TOTAL_MS) inside the unit's stop timeout; the units' ExecStopPost "failover" finds the record no
     * longer naming this VM and does nothing. */
    if (owned) panel_failover_on_exit();
    screen_dump_finish();
    if (ops && ops->teardown) ops->teardown(priv);
    if (abi >= 2) { host_log_finish(); fflush(NULL); _exit(status); }
    host_log_exit(status);
}
static gboolean on_term(gpointer data) { LOG("terminating"); host_exit(0); return G_SOURCE_REMOVE; }

/* --------------------------------------------------------------- PPM sink */
static unsigned dump_count;
/* Take an owned copy of the current scanout before the loop can change maps.
 * Output, including atomic publication, is performed by the dump worker. */
static bool submit_scanout(const char *path, screen_dump_done_fn done, void *context)
{
    const qdp_scanout *s = &disp.cur;
    if (!s->enabled || !disp.pix) { errno = ENODATA; return false; }
    if (s->height && s->stride > SIZE_MAX / s->height) { errno = EOVERFLOW; return false; }
    int rs, gs, bs;
    if (!ppm_shifts(s->pixman_format, &rs, &gs, &bs)) return false;
    return screen_dump_submit(path, disp.pix, (size_t)s->stride * s->height,
                              s->width, s->height, s->stride, ppm_byte(rs), ppm_byte(gs), ppm_byte(bs),
                              done, context);
}

static void fb_dump_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)context;
    if (error) LOG("dump: %s: %s", path, strerror(error));
    else LOG("dump: %s (%ux%u)", path, width, height);
}

static void kms_dump_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)width; (void)height; (void)context;
    if (error) LOG("dump: %s: %s", path, strerror(error));
    else LOG("dump: %s (scanned-out buffer)", path);
}

static void dump_ppm(void)
{
    const qdp_scanout *s = &disp.cur;
    if (!s->enabled) { LOG("dump: scanout disabled"); return; }
    g_autofree char *name = g_strdup_printf("%s/qdev-fb-%u.ppm", opt.dump_dir, dump_count++);
    if (submit_scanout(name, fb_dump_done, NULL)) return;
    LOG("dump: %s: %s", name, strerror(errno));
}
static void output_usr1_dump(void)
{
    dump_ppm();
    if (kms && !kx.held) {                         /* L124: a held sink is the transition's */
        g_autofree char *name = g_strdup_printf("%s/qdev-kms-%u.ppm", opt.dump_dir, dump_count);
        if (!kms_dump_front(kms, name) && errno != ENODATA) LOG("dump: %s: %s", name, strerror(errno));
    }
}
static gboolean on_sigusr1(gpointer data)
{
    /* L178: with the guest's current frame (output_settle).  A signal while one waits asks anew: one dump, the newer */
    if (output_open(&out.usr1)) output_ask_soon();
    else output_usr1_dump();
    return G_SOURCE_CONTINUE;
}

/* --------------------------------------------- PANEL-HANDOVER-01: one --kms panel, several instances (panel-owner.h)
 * Owner interface (coordinator brief L84, v-aux #vaux-1796547242-3359829).  The instance holding DRM master on the --kms
 * card shows its scanout and records its id in display-owner; the others keep their sink standby (kms-sink.h).  The
 * control verbs "panel take" / "panel release" / "panel status" move it (qdev-panelctl).  At start, --kms takes the panel
 * after asking the recorded owner to release it: the last to take wins (the owner's rule, v-aux request item 3, "the
 * one that took it last owns it").  R3: the start takes once its main loop runs, so overlapping starts are ordered by
 * readiness, not by launch (no launch-order identity is kept).  --kms-standby starts without it.
 * DISP-SLEEP-HANDLER-01 composition: a release wins over the guest's display sleep (a standby sink only records), and
 * a take presents what the instance has, without waiting for a guest frame: its scanout, or with no surface (the
 * guest display asleep, or no frame yet) the mode lit black. */
static struct { char id[PANEL_ID_MAX]; bool have_id; } panel;

/* R2 (audit HOLD 20261206T094409Z finding 3): the record's outcome is part of the reply - 0 or -errno.  R3: the
 * record's lock is waited for at most lock_ms (panel-owner.h) */
static int panel_publish(bool owner, int lock_ms)
{
    if (!panel.have_id) return 0;
    const char *file = panel_owner_file();
    int r = owner ? panel_owner_write_within(file, panel.id, lock_ms) : panel_owner_clear_if_within(file, panel.id, lock_ms);
    if (r < 0) LOG("kms: display-owner %s: %s", file, strerror(-r));
    else if (owner || r == 0) LOG("kms: display-owner %s: %s", file, owner ? panel.id : "none");
    return r < 0 ? r : 0;
}

/* L124 PANEL-FAILOVER-01 (host_exit, after the close and the record's "none") */
static void panel_failover_on_exit(void)
{
    if (!panel.have_id) return;
    char msg[1024];
    int fr = panel_failover(panel_owner_file(), panel_sockets_template(), panel_ring_command(), panel.id, false,
                            PANEL_FAILOVER_TOTAL_MS, msg, sizeof(msg));
    LOG("kms: exit: panel failover from %s: %s (%d)", panel.id, msg, fr);
}

/* why a kms_release failed (R3, audit HOLD 20261206T102321Z finding 4): the step that was refused, as kms_release
 * reports it - never derived from the mode */
static void release_why(char *why, size_t n, int r)
{
    const char *step = kms_release_failed(kms);
    const char *state = !step ? "the panel is still held by this instance"
                      : !strcmp(step, "cursor-clear") ? "not released: the panel, its output and its cursor stay with "
                                                        "this instance"
                      : !strcmp(step, "crtc-off") ? "not released: the panel stays with this instance, its CRTC not "
                                                    "turned off"
                      : "the output is off; the panel is still held by this instance";
    snprintf(why, n, "%s: %s (%s)", step ? step : "release", strerror(-r), state);
}

/* R5 (audit HOLD 20261206T113914Z finding 1): the bound of a record-lock wait, taken right before that wait: what is
 * left of the start's absolute deadline (spent: one try, no wait), or with no deadline (0: the control verbs) the
 * verbs' own PANEL_OWNER_LOCK_MS */
static int left_ms(double deadline) { double l = (deadline - now_s()) * 1e3; return l > 0 ? (int)l : 0; }
static int lock_bound(double deadline) { return deadline > 0 ? left_ms(deadline) : PANEL_OWNER_LOCK_MS; }

/* R4 (audit HOLD 20261206T105349Z finding 2): a compensating release that was refused leaves this instance holding the
 * panel (DRM master; a refused release is not forced).  The record says so, written under its lock within lock_ms, so a
 * later "panel release" or switch finds the holder and recovers it; the reason says whether the record names it.
 * R5 (finding 2): with no panel id there is no record to write - the reason says unrecorded, not a name. */
static void panel_held(int lock_ms, char *why, size_t n)
{
    size_t l = strlen(why);
    if (!panel.have_id) {
        snprintf(why + l, n > l ? n - l : 0, "; held by this instance, unrecorded (no panel id); display-owner is not "
                 "written");
        return;
    }
    int pr = panel_publish(true, lock_ms);
    if (pr < 0) snprintf(why + l, n > l ? n - l : 0, "; held by this instance, display-owner %s: %s", panel_owner_file(),
                         strerror(-pr));
    else snprintf(why + l, n > l ? n - l : 0, "; held by this instance, display-owner names %s", panel.id);
}

/* drmSetMaster, then (present) the current scanout shown again, then the record.  A refused mode set, or a record that
 * cannot be written, releases the panel again; the reason says whether that release held.  R3: the start takes through
 * here too (present), as "panel take" does.  R4: if that release is refused, the panel stays held and recorded
 * (panel_held; after a failed record write, one more try that does not wait for the lock).
 * R5: deadline is the start's absolute deadline (now_s() time), or 0 for the control verbs; each record-lock wait takes
 * its bound right before it (lock_bound), so local work in between counts against the start's budget. */
/* L124 QDEVHOST-PANEL-BAR0-01: panel_take_finish is the main loop's part after kms_take returned r (on the transition's
 * thread, or here); was_owner: the sink held master before it */
static int panel_take_finish(int r, bool was_owner, bool present, double deadline, char *why, size_t n, uint32_t *w,
                             uint32_t *h, uint32_t *hz, const kx_present_t *tp)
{
    if (r == -EBUSY) { snprintf(why, n, "busy: another process holds the panel (DRM master)"); return r; }
    if (r < 0) { snprintf(why, n, "drmSetMaster: %s", strerror(-r)); return r; }
    if (present && !(was_owner && kms_mode(kms, w, h, hz))) {
        /* residual part 1: presented on the take's thread (kx_take_present), never on this loop: every take that
         * presents is a KX_TAKE / KX_START (the control verb's owner with a mode set presents nothing) */
        if (!tp || !tp->done) {
            snprintf(why, n, "internal: the take's present did not run");
            return -EIO;
        }
        if (tp->zc) disp.zc_wait = true;           /* as kms_sink_present: the slot not yet on screen */
        bool mode_ok = tp->mode_ok;
        int rr = tp->rr;
        if (mode_ok) { *w = tp->w; *h = tp->h; *hz = tp->hz; }
        if (!mode_ok) {
            char rw[200] = "";
            if (rr < 0) release_why(rw, sizeof(rw), rr);
            if (rr < 0) {
                snprintf(why, n, "mode set refused on %s (see the kms log); releasing it again failed: %s",
                         kms_connector_name(kms), rw);
                panel_held(lock_bound(deadline), why, n);
            } else snprintf(why, n, "mode set refused on %s (see the kms log); the panel is released",
                            kms_connector_name(kms));
            return -EIO;
        }
    }
    int pr = panel_publish(true, lock_bound(deadline));
    if (pr < 0) {
        int rr = kms_release(kms);
        char rw[200] = "";
        if (rr < 0) release_why(rw, sizeof(rw), rr);
        if (rr < 0) {
            snprintf(why, n, "display-owner %s: %s; releasing the panel again failed: %s", panel_owner_file(),
                     strerror(-pr), rw);
            panel_held(0, why, n);
        } else snprintf(why, n, "display-owner %s: %s; the panel is released again", panel_owner_file(), strerror(-pr));
        return pr;
    }
    return 0;
}
/* all on the main loop: for a sink that already holds master (kms_take returns at once) */
static int panel_take(bool present, double deadline, char *why, size_t n, uint32_t *w, uint32_t *h, uint32_t *hz)
{
    bool was_owner = kms_is_owner(kms);
    return panel_take_finish(kms_take(kms), was_owner, present, deadline, why, n, w, h, hz, NULL);
}

/* L124: the main loop's part after kms_release returned r */
static int panel_release_finish(int r, char *why, size_t n)
{
    if (r < 0) { release_why(why, n, r); return r; }
    int pr = panel_publish(false, PANEL_OWNER_LOCK_MS);
    if (pr < 0) {
        snprintf(why, n, "display-owner %s: %s (the panel is released; the record may still name %s)", panel_owner_file(),
                 strerror(-pr), panel.id);
        return pr;
    }
    return 0;
}
static int panel_release(char *why, size_t n) { return panel_release_finish(kms_release(kms), why, n); }

/* exit() paths other than host_exit (host_log_exit after a start-up failure): the kernel releases master with the file */
static void panel_atexit(void) { if (kms && kms_is_owner(kms)) panel_publish(false, PANEL_OWNER_LOCK_MS); }

/* R2 (audit finding 2): the start takes the panel from the main loop, so this instance's control socket is served
 * before it can hold the panel.  A recorded owner that does not answer yet but is alive (panel_owner_alive: the pid
 * the record's writer left) is waited for, and a take refused with EBUSY is tried again (release, then take); a record
 * whose process is gone is stale: taken directly.
 * R3 (audit HOLD 20261206T102321Z):
 *   - one bound for the whole start, PANEL_START_BUDGET_MS: every wait in it - each socket probe of a resolution, the
 *     release request, the backoff sleeps, the record's lock (polled, never blocking) and the hand-back request -
 *     takes its timeout from what is left; once it is spent no further wait starts.  Beyond it the start spends only
 *     local work (DRM ioctls, the record's write in /run);
 *   - the take is "panel take"'s (panel_take with present): the current scanout, or the mode lit black with no
 *     surface, kms_mode checked, the panel released again on a refused mode set or record; then, as a failed switch
 *     does, the panel is handed back ("panel take") to the owner that released it for this start.
 * R4 (audit HOLD 20261206T105349Z):
 *   - the hand-back target is the owner asked to release, whatever it answered (finding 1);
 *   - a take whose compensating release was refused leaves this instance holding the panel: panel_take records it,
 *     and the start logs "panel held (degraded: <step>)", not standby, with no hand-back (finding 2).
 * R5 (audit HOLD 20261206T113914Z): the take gets the start's absolute deadline, so its record-lock waits (the record's
 * write and the held record) take what is left right before each wait (finding 1); an instance with no panel id says
 * held and unrecorded, recovered by "panel release" on its own control socket (finding 2). */
#define PANEL_START_BUDGET_MS 5000
/* L124 QDEVHOST-PANEL-BAR0-01: the start runs as a transition (KX_START): this thread part - the recorded owner's
 * resolution, its release request, the waits for it and the take's DRM part (kms_take, an EBUSY tried again within the
 * budget) - on the transition's thread, which touches nothing of the main loop but the held sink and kx.prev /
 * kx.prev_sock; the rest (present, record, degraded or standby outcome, the hand-back) in panel_start_finish on the
 * loop.  The same order, bounds and log lines as when it all ran on the loop. */
static gboolean panel_start_cb(gpointer data)
{
    (void)data;
    /* L124 D-KMS-OPEN-BEFORE-VFU R8 (OBV audit HOLD 20261208T172240Z finding 1): the start chain (kx.start_chain) runs
     * the start's take before every panel command queued during the probe or sent since: those run against its outcome
     * (kx_done, after KX_START).  Another transition under way here can only be one no panel command began (a
     * KX_SCANOUT, a KX_LEASE_OFF): the start follows it */
    if (kx.kind) { g_timeout_add(50, panel_start_cb, NULL); return G_SOURCE_REMOVE; }
    kx.deadline = now_s() + PANEL_START_BUDGET_MS / 1e3;
    if (output_open(&out.panel)) output_ask();     /* L178: before the snapshot (kx_begin) */
    if (!kx_begin(KX_START, NULL)) {               /* R8: no start (logged: standby); the queued commands run now */
        kx.start_chain = false;
        kx_resume_waiters();
    }
    return G_SOURCE_REMOVE;
}
/* take-present R8 (R7 audit HOLD 20261208T145402Z finding 2; design rev 2 matrix row C7): each iteration probes the
 * recorded owner once (panel_probe, while at least PANEL_START_PROBE_FLOOR_MS is left) and panel_start_step decides:
 * a waiting / ambiguous / unprobed owner is waited for and, if never resolved by an answer or proof of absence within
 * the start, the start ends standby with no take (-EINPROGRESS, kx.start_why); a bad socket template or id ends it so
 * at once.  The sidecar only decides the silent rows (alive but does not answer yet). */
static int panel_start_take(void)
{
    char cur[PANEL_ID_MAX], rep[PANEL_REPLY_MAX], why[400] = "";   /* why: the last probe's reason */
    char *prev = kx.prev, *prev_sock = kx.prev_sock;   /* the owner that released the panel for this start */
    const size_t prev_n = sizeof(kx.prev), prev_sock_n = sizeof(kx.prev_sock);
    double deadline = kx.deadline;
    unsigned backoff_ms = 50;
    bool said_wait = false, said_hold = false, said_busy = false;
    panel_start_state_t st = { 0 };
    prev[0] = prev_sock[0] = kx.start_why[0] = 0;
    for (;;) {
        const char *file = panel_owner_file();
        if (panel_owner_read(file, cur, sizeof(cur)) == 0 && cur[0] && !(panel.have_id && !strcmp(cur, panel.id))) {
            int left = left_ms(deadline);
            panel_probe_t p = { .seen = PANEL_SEEN_GONE };   /* (read only when probed) */
            const bool probed = left >= PANEL_START_PROBE_FLOOR_MS;
            if (probed) p = panel_probe(panel_sockets_template(), cur, left < 1000 ? left : 1000);
            const bool live = panel_owner_alive(file, cur);
            left = left_ms(deadline);
            const panel_start_action_t a = panel_start_step(&st, probed ? &p : NULL, live, left);
            const char *seen = probed ? panel_probe_text(&p, why, sizeof(why)) : "no time left for a probe";
            switch (a) {
            case PANEL_START_RELEASE_TAKE:
                if (left > 0) {
                    int rr = panel_request(p.path, "panel release", rep, sizeof(rep), left);
                    LOG("kms: the panel's owner %s (%s): panel release: %s", cur, p.path, rr ? strerror(-rr) : rep);
                    /* R4 (audit HOLD 20261206T105349Z finding 1): any outcome but an exact "ok released" (an error, a
                     * timeout, a short reply) may follow a release that happened: the owner is the hand-back target
                     * either way, as panel_switch treats a refused or lost release */
                    snprintf(prev, prev_n, "%s", cur);
                    snprintf(prev_sock, prev_sock_n, "%s", p.path);
                } else {
                    LOG("kms: the panel's recorded owner %s answered, but the start's time is spent (%s): taking the "
                        "panel directly (the kernel refuses it busy if the owner holds it)", cur, seen);
                }
                break;
            case PANEL_START_TAKE:
                LOG("kms: the panel's recorded owner %s %s (%s): taking the panel directly", cur,
                    live ? "did not answer in time" : "has no live instance", seen);
                break;
            case PANEL_START_WAIT:
                if (probed && panel_decide(&p) != PANEL_SILENT && panel_decide(&p) != PANEL_GONE) {
                    if (!said_hold) LOG("kms: the panel's owner %s: %s: waiting for it (within the start's %d ms)", cur,
                                        seen, PANEL_START_BUDGET_MS);
                    said_hold = true;
                } else {
                    if (!said_wait) LOG("kms: the panel's owner %s is alive but does not answer yet: waiting for it "
                                        "(within the start's %d ms)", cur, PANEL_START_BUDGET_MS);
                    said_wait = true;
                }
                g_usleep((gulong)(left < (int)backoff_ms ? left : (int)backoff_ms) * 1000);
                continue;
            case PANEL_START_UNRESOLVED:
                snprintf(kx.start_why, sizeof(kx.start_why), "the recorded owner %s's panel transition is unresolved "
                         "within the start's %d ms (%s%s): no take, so as not to compete with it", cur,
                         PANEL_START_BUDGET_MS, st.probed ? "its last probe: " : "", st.probed ? why : "it could not be "
                         "probed");
                return -EINPROGRESS;
            case PANEL_START_CONFIG:
                snprintf(kx.start_why, sizeof(kx.start_why), "the recorded owner %s cannot be probed: %s (a "
                         "configuration error): no take", cur, seen);
                return -EINPROGRESS;
            }
        }
        int r = kms_take(kms);
        int left = left_ms(deadline);
        if (r == -EBUSY && left > 0) {
            if (!said_busy) LOG("kms: panel take at start: busy: another process holds the panel (DRM master); trying "
                                "again (release, then take; within the start's %d ms)", PANEL_START_BUDGET_MS);
            said_busy = true;
            g_usleep((gulong)(left < (int)backoff_ms ? left : (int)backoff_ms) * 1000);
            if (backoff_ms < 400) backoff_ms *= 2;
            continue;
        }
        return r;
    }
}
/* on the main loop, after panel_start_take returned r0 (the sink was standby before it: opened standby) */
static void panel_start_finish(int r0)
{
    char why[700];
    uint32_t w = 0, h = 0, hz = 0;
    {
        /* take-present R8: -EINPROGRESS - the start made no take (unresolved recorded owner, or a configuration
         * error): its reason; standby, and a hand-back if an earlier iteration had asked the owner to release */
        int r = r0 == -EINPROGRESS ? (snprintf(why, sizeof(why), "%s", kx.start_why), r0)
                                   : panel_take_finish(r0, false, true, kx.deadline, why, sizeof(why), &w, &h, &hz,
                                                       &kx.tp);   /* R5 */
        if (r == 0) {
            LOG("kms: panel taken at start (%ux%u@%u)", w, h, hz);
            return;
        }
        if (kms_is_owner(kms)) {                   /* R4 finding 2: the compensating release refused (panel_take) */
            const char *step = kms_release_failed(kms);
            if (panel.have_id)
                LOG("kms: panel take at start: panel held (degraded: %s): %s; \"panel release\" or qdev-panelctl switch "
                    "recovers it", step ? step : "release", why);
            else if (opt.control)                  /* R5 finding 2: no record names it, so no switch can find it */
                LOG("kms: panel take at start: panel held (degraded: %s): %s; recover with \"panel release\" on this "
                    "instance's control socket %s", step ? step : "release", why, opt.control);
            else
                LOG("kms: panel take at start: panel held (degraded: %s): %s; no control socket (--control): released "
                    "when this instance exits", step ? step : "release", why);
            return;
        }
        LOG("kms: panel take at start: %s; standby (\"panel take\" on the control socket takes it later)", why);
        if (kx.prev[0]) {                          /* as a failed switch: the panel back to the owner asked to release */
            int left = left_ms(kx.deadline);
            if (left) { kx.handback_ms = left; kx_begin(KX_HANDBACK, NULL); }   /* its socket wait off the loop too */
            else LOG("kms: the panel back to %s (%s): panel take: %s%s", kx.prev, kx.prev_sock, strerror(ETIMEDOUT),
                     " (the start's time is spent; qdev-panelctl switch restores it)");
        }
    }
}

static void panel_start(void)
{
    int r = panel_id_derive(opt.panel_id, opt.control, opt.vm_name, panel.id, sizeof(panel.id));
    if (r == -EINVAL) { LOG("--panel-id %s: 1-31 characters of [0-9A-Za-z_.-], not \"none\"", opt.panel_id); host_log_exit(2); }
    panel.have_id = r == 0;
    if (!panel.have_id)
        LOG("kms: no panel id (--panel-id, or --control .../<vmid>-<dev>/control.sock, or --vm-name VM<vmid>-...): "
            "display-owner is not written");
    atexit(panel_atexit);
}
static sink_t kms_sink = { "kms", kms_sink_scanout, kms_sink_update, NULL, kms_sink_flip };
/* L124 D-KMS-OPEN-BEFORE-VFU: why this instance has no panel after its --kms probe failed ("" when it did not) */
static char kms_probe_why[300];

/* ------------------------------------------------------- L130 PANEL-MODES-01: the panel's modes to the guest
 * The --kms panel is the primary display's monitor: its probe's guest list (panel-modes.h: the connector's modes, the
 * preferred one first; its size; the EDID's serial and name) goes to the plugin as qdp v5 display_attach on port 0
 * (qdp.h: the primary display's monitor), once both the probe and the plugin's setup are done, whichever ends last
 * (panel_modes_ready), and again on the control verb "display-reconnect" - re-installing the list at runtime, without
 * a guest reboot, the way the plugin installs any list (qmu_display_set_mode_list: a changed list re-arms the guest's
 * display; an identical one changes nothing).  The plugin decides what the guest is offered (uniq-vgpu: each size once
 * at 60 Hz, within the guest's limits; not with display-modes=fixed, display-ppi or panel-modes=off).  The list is the
 * probe's: a monitor exchanged on the connector while this instance runs is not re-read (debt D-PANEL-MODES-REPROBE). */

/* D-L165-PANEL-REOFFER (coordinator GO 2026-12-20): the last offer was refused because the device was stopped
 * (-ENODEV: qdp.h display_attach "the device is stopped", its one transient result; uniq-vgpu pvg_panel_attach: the
 * device unavailable after a refused reset or a failed reload, or between its Sessions - no list kept).  That device
 * serves again only at a successful reload (uniq-vgpu pvg_successor_available, the reload's RELOAD OK terminal; a
 * recovering reload is a fresh one), so the list is offered once more there (panel_reoffer_after_reload), never on a
 * timer.  Every other result settles it: an accepted list the plugin reinstalls in each re-created Session itself
 * (pvg_reinstall_ui_info_mode_list), a verdict a reload does not change (-ENOTSUP, -EINVAL, -EIO), no list, no
 * operation.  Main loop only. */
static bool panel_offer_owed;

/* One offer of host_panel to display_attach(0).  Returns the plugin's result (0 or -errno), -ENOENT without a list,
 * -ENOTSUP without the operation; out (when given) gets the control verb's reply line. */
static int panel_modes_offer(const char *why, char *out, size_t len)
{
    char tmp[320];
    if (!out) { out = tmp; len = sizeof(tmp); }
    if (!host_panel_known || !host_panel.n) {
        snprintf(out, len, "err no panel: %s", !opt.kms ? "no --kms" : kms_probe_why[0] ? kms_probe_why
                 : !host_panel_known ? "the --kms probe has not ended" : "the connector has no mode");
        panel_offer_owed = false;
        return -ENOENT;
    }
    int (*attach_op)(void *, uint32_t, const qdp_display_attach *) = abi >= 5 ? ops->display_attach : NULL;
    if (!attach_op) {
        snprintf(out, len, "err unsupported: plugin ABI %u has no display_attach", abi);
        LOG("kms: the panel's list (%s): %s", why, out);
        panel_offer_owed = false;
        return -ENOTSUP;
    }
    static qdp_display_mode m[QDP_DISPLAY_MODES_MAX];   /* 128 modes: off the main loop's stack */
    uint32_t n = host_panel.n < QDP_DISPLAY_MODES_MAX ? host_panel.n : QDP_DISPLAY_MODES_MAX;
    for (uint32_t i = 0; i < n; i++) m[i] = (qdp_display_mode){ host_panel.modes[i].w, host_panel.modes[i].h, host_panel.modes[i].hz };
    const bool mm = host_panel.mm_w && host_panel.mm_h && host_panel.mm_w <= 0xffff && host_panel.mm_h <= 0xffff;
    qdp_display_attach a = { .size = sizeof(a), .nmodes = n, .modes = m,
                             .width_mm = mm ? (uint16_t)host_panel.mm_w : 0, .height_mm = mm ? (uint16_t)host_panel.mm_h : 0,
                             .has_serial = host_panel.edid, .serial = host_panel.serial };
    _Static_assert(sizeof(a.name) == sizeof(host_panel.name), "QDP_DISPLAY_NAME_MAX is panel_list_t's name size");
    memcpy(a.name, host_panel.name, sizeof(a.name));
    a.name[sizeof(a.name) - 1] = 0;
    int r = attach_op(priv, 0, &a);
    panel_offer_owed = r == -ENODEV;
    if (r == 0)
        snprintf(out, len, "ok reconnected %u mode(s) to the primary display (first %ux%u@%.3f)", n, m[0].width,
                 m[0].height, m[0].refresh_hz);
    else if (r == -ENOTSUP)
        snprintf(out, len, "err unsupported: the plugin does not take the panel's list (display-modes=fixed, "
                 "display-ppi, panel-modes=off or no qmu_display_set_mode_list; see its log)");
    else if (r == -ENOENT)                         /* a plugin from before PANEL-MODES-01: port 0 is no slot */
        snprintf(out, len, "err unsupported: the plugin takes no list for the primary display (older plugin)");
    else if (r == -ENODEV) snprintf(out, len, "err stopped");
    else if (r == -EINVAL) snprintf(out, len, "err invalid: no mode of the panel the plugin can offer");
    else snprintf(out, len, "err %s", strerror(r < 0 ? -r : EINVAL));
    LOG("kms: the panel's list to the primary display (%s): %u mode(s), first %ux%u@%.3f, %ux%u mm, serial %s%u, "
        "name '%s': %s", why, n, m[0].width, m[0].height, m[0].refresh_hz, a.width_mm, a.height_mm,
        a.has_serial ? "" : "none ", a.serial, a.name, out);
    return r;
}

/* the offer once both are known (the probe's list, the plugin's setup); a no-op before */
static void panel_modes_ready(const char *why)
{
    if (!plugin_set_up || !host_panel_known) return;
    (void)panel_modes_offer(why, NULL, 0);
}
/* D-L165-PANEL-REOFFER: a reload's success (r == 0; the reload verb's direct path and its job path, whose vCPUs are
 * still stopped there): the panel's list once more if the last offer was refused because the device was stopped
 * (panel_offer_owed).  NOTE gets " (panel re-offered: REPLY)" for the reload's reply then, "" otherwise: the reply of
 * every other reload is unchanged. */
static void panel_reoffer_after_reload(int r, char *note, size_t len)
{
    char out[320];
    note[0] = 0;
    if (r != 0 || !panel_offer_owed) return;
    (void)panel_modes_offer("after a successful reload: refused while the device was stopped", out, sizeof(out));
    snprintf(note, len, " (panel re-offered: %s)", out);
}
/* L124 D-KMS-OPEN-BEFORE-VFU: the card is open (KX_PROBE ended, r: kms_probe's): the start goes on as it did after a
 * synchronous open - standby, or the take once the main loop serves the control socket.
 * A card that cannot be used (coordinator 2026-12-08, decision (b)): the guest keeps its device (the probe may end
 * after the plugin's setup and the guest's attach) - the instance goes on without a panel, as one started without
 * --kms: the sink leaves the display and closes, kms is NULL.  Loud: one error record naming the target and the
 * probe's refusal; "panel status" (every panel verb) answers "err no kms output: probe failed: REASON"; it never
 * held master and never writes display-owner. */
static void panel_probe_finish(int r)
{
    if (r < 0) {
        const char *why = kms_probe_failed(kms);
        if (!kms_probe_why[0])                     /* set already: no probe worker (kx_probe_create_failed) */
            snprintf(kms_probe_why, sizeof(kms_probe_why), "%s", why ? why : strerror(-r));
        LOG_ERROR("kms: --kms %s: probe failed: %s: no panel for this instance (the guest keeps its device; it takes "
                  "no panel and never writes display-owner)", opt.kms, kms_probe_why);
        g_ptr_array_remove(disp.sinks, &kms_sink);
        kms_close(kms);
        kms = NULL;
        return;
    }
    const struct panel_list *pl = kms_panel_list(kms);   /* L130 PANEL-MODES-01: the probe's record */
    if (pl) {
        host_panel = *pl;
        host_panel_known = true;
        char pref[64] = "";
        if (host_panel.n)
            snprintf(pref, sizeof(pref), ", preferred %ux%u@%.3f", host_panel.modes[0].w, host_panel.modes[0].h,
                     host_panel.modes[0].hz);
        LOG("kms: %s: %u guest mode(s)%s, %ux%u mm, EDID %s%s%s", kms_connector_name(kms), host_panel.n, pref,
            host_panel.mm_w, host_panel.mm_h, host_panel.edid ? "name '" : "none", host_panel.edid ? host_panel.name : "",
            host_panel.edid ? "'" : "");
        panel_modes_ready("probe");
    }
    if (opt.kms_standby) {
        LOG("kms: %s: standby (--kms-standby): the panel stays with its owner until \"panel take\"", kms_connector_name(kms));
        return;
    }
    kx.start_chain = true;                         /* R8: the commands queued meanwhile run after the start's take */
    g_idle_add_full(G_PRIORITY_DEFAULT, panel_start_cb, NULL, NULL);   /* once the main loop serves the control socket */
}

/* the sink (kms_new: standby, not yet open) joins the display; its card is opened on the transition thread (KX_PROBE,
 * now: while the plugin loads and the device's sockets are made); then (from the main loop) the panel is taken, unless
 * --kms-standby */
static void kms_attach(void)
{
    kms_set_dump_done(kms, kms_dump_done, NULL);
    kms_set_allow_zero_copy(kms, false);   /* until the plugin's capability is known (kms_negotiate_zero_copy) */
    g_ptr_array_add(disp.sinks, &kms_sink);
    g_timeout_add(1000, kms_hotplug_poll, NULL);
    panel_start();
    if (kms_opened(kms)) { kprobe_mark(0); panel_probe_finish(0); return; }   /* opened by the caller already */
    kx_begin(KX_PROBE, NULL);              /* never false: a worker that cannot be created is tried again */
}

/* ------------------------------------------------------- UI size requests
 * A UI asks for a display size (Display1 SetUIInfo, control "uiinfo"): handed
 * to a v3 plugin's ui_info(). Returns its result, or -ENOTSUP when the plugin
 * has none. The scanout follows only when the guest presents at a new size. */
static int host_ui_info(uint32_t w, uint32_t h, uint16_t wmm, uint16_t hmm, const char *from)
{
    if (!v3.ui_info) {
        DBG("ui_info %ux%u from %s ignored: plugin ABI %u has no ui_info", w, h, from, abi);
        return -ENOTSUP;
    }
    qdp_ui_info info = { .size = sizeof(info), .width = w, .height = h, .width_mm = wmm, .height_mm = hmm };
    int r = v3.ui_info(priv, &info);
    LOG("ui_info %ux%u %ux%umm from %s: %s", w, h, wmm, hmm, from,
        r == 0 ? "queued" : r == QDP_UI_INFO_UNCHANGED ? "unchanged" : strerror(r < 0 ? -r : EINVAL));
    return r;
}

/* ------------------------------------------------- control socket (--control)
 * Line protocol on a unix stream socket, one reply line per command, for test
 * harnesses (QMP screendump cannot see the display of an external device):
 *   screendump FILE  wait for the next presented frame (at most 1 s), write the
 *                    scanout as PPM P6 -> "ok <seq> <w>x<h>".  L178 (plugin ABI v7): instead the guest's current frame
 *                    of this moment or a newer one, as soon as it is there; without one within 3 s, or from a stopped
 *                    device that lacks it: "err no picture of the guest's current frame: ..."
 *   frame            -> "ok <seq> <w>x<h> stride <n> format 0x<pixman>" or "ok <seq> off"
 *   stats            -> "ok key=value ..."; L178 OUTPUT-ON-DEMAND: listeners=N (port 0's viewers), output=on|idle|
 *                    always|fixed (every frame copied to host memory | none, nobody takes them | all, by
 *                    QDEV_HOST_OUTPUT_ALWAYS=1 or the plugin's frame diagnostics | all, the plugin cannot do without),
 *                    output_by=viewer,panel,dump|none, output_waits=N output_wait_ms_max=X (the times somebody came and
 *                    the guest's current picture was not there yet), output_skipped=N (the plugin's count of the
 *                    guest's frames not copied).  A speed measurement names the first two: they change its result
 *   uiinfo W H [WMM HMM]  ask for a W x H display (pixels; optional physical
 *                    size in mm) -> "ok queued WxH", "ok unchanged WxH" (same as
 *                    the last accepted request) or "err <reason>"; "frame"
 *                    shows the size once the guest presents at it
 *   panel take|release|status  the --kms panel shared with other instances (PANEL-HANDOVER-01, above):
 *                    "ok taken WxH@Hz" | "ok released" | "owner" / "standby"
 *   panel lease CONNECTOR  (L118 U5) a DRM lease of another connector of the panel's card for this VM's display
 *                    process (kms_lease, kms-sink.h): "ok lease <lessee> connector <name> crtc <id>" with the lessee's
 *                    DRM fd attached (SCM_RIGHTS; panel_request_fd) | "err not-master" | "err no-connector" |
 *                    "err own-connector" | "err busy" | "err no-crtc" | "err lease: <reason>".  "panel release" ends
 *                    the leases first (leased CRTC off, revoke, off again)
 *   display K attach WxH@HZ[,...] [mm=WxH] [serial=N] [name=PCT] | display K detach  (L118 U6a) connect or disconnect
 *                    guest display slot K (the plugin's qdp v5 display_attach / display_detach; grammar and replies
 *                    in display-verb.h): "ok attached K N mode(s)" | "ok detached K" | "err no-slot" |
 *                    "err not-attached" | "err unsupported" | "err stopped" | "err invalid" | "err usage: ..."; an
 *                    attach the plugin kept while its device is stopped: "ok kept K N mode(s)"
 *   display K status  (D-L165-SLOT-REPLAY-REFUSED-HOST-STATE) the outcome of slot K's kept attach, read from the
 *                    plugin's report (slot<K>_kept=): "ok status K pending|attached|refused|none"; no operation, no log
 * Errors: "err <reason>". A client's commands are answered in order: while its
 * screendump waits, its later lines stay queued. */
/* busy: a reload with the guest's vCPUs stopped is answering later (reload_job_t); eof: the client
 * half-closed (as `echo CMD | socat - UNIX-CONNECT:SOCK` does) while a reply was still owed: it is
 * kept until that reply is sent. */
typedef struct ctl_shot_job ctl_shot_job_t;
typedef struct {
    int fd; guint watch; GString *in; char *shot; guint shot_timer; bool busy, eof; ctl_shot_job_t *shot_job;
    output_req_t req;              /* L178: the picture its screendump waits for */
} ctl_t;
struct ctl_shot_job { ctl_t *client; uint64_t seq; uint32_t width, height; int error; };
static GPtrArray *ctls;
static double last_present_t;

/* true: the whole line was sent (D-PANEL-REOFFER R2: a notified take's terminal; other callers ignore it) */
static bool ctl_reply(ctl_t *c, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static bool ctl_reply(ctl_t *c, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    g_autofree char *body = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *line = g_strconcat(body, "\n", NULL);
    const ssize_t w = send(c->fd, line, strlen(line), MSG_NOSIGNAL);
    if (w < 0) DBG("control: send: %s", strerror(errno));
    return w == (ssize_t)strlen(line);
}
/* L118 U5: a reply line with one file descriptor attached (SCM_RIGHTS on the line's first byte; panel_request_fd).
 * The descriptor is the caller's: it closes its copy after this. */
static void ctl_reply_fd(ctl_t *c, int fd, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void ctl_reply_fd(ctl_t *c, int fd, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    g_autofree char *body = g_strdup_vprintf(fmt, ap);
    va_end(ap);
    g_autofree char *line = g_strconcat(body, "\n", NULL);
    union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
    memset(&u, 0, sizeof(u));
    struct iovec iov = { .iov_base = line, .iov_len = strlen(line) };
    struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.buf, .msg_controllen = sizeof(u.buf) };
    struct cmsghdr *h = CMSG_FIRSTHDR(&m);
    h->cmsg_level = SOL_SOCKET; h->cmsg_type = SCM_RIGHTS; h->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(h), &fd, sizeof(int));
    ssize_t w = sendmsg(c->fd, &m, MSG_NOSIGNAL);
    if (w < 0) LOG("control: sending the reply with its descriptor: %s", strerror(errno));
    else if ((size_t)w < iov.iov_len &&           /* the rest of the line, without the descriptor (sent with byte 0) */
             send(c->fd, line + w, iov.iov_len - (size_t)w, MSG_NOSIGNAL) < 0)
        LOG("control: send: %s", strerror(errno));
}
static bool ctl_shots_pending(void)
{
    for (guint i = 0; ctls && i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (c->shot && !c->shot_job) return true;
    }
    return false;
}
static void ctl_process(ctl_t *c);
static void ctl_free(ctl_t *c);
static unsigned output_by(void);
/* after a deferred reply: run the queued lines; a half-closed client goes once nothing is owed */
static void ctl_resume(ctl_t *c)
{
    ctl_process(c);
    if (c->eof && !c->shot && !c->busy) ctl_free(c);
}

/* ------------------------------------------- L124 QDEVHOST-PANEL-BAR0-01: panel transitions off the main loop (kx) */
static const char *kx_name(kx_kind_t k)
{
    return k == KX_TAKE ? "take" : k == KX_RELEASE ? "release" : k == KX_LEASE ? "lease" : k == KX_START ?
           "take at start" : k == KX_HANDBACK ? "hand-back" : k == KX_SCANOUT ? "scanout" : k == KX_LEASE_OFF ?
           "lease off" : k == KX_PROBE ? "open" : k == KX_REOFFER ? "re-offer" : "none";
}
static int panel_start_take(void);
static void panel_start_finish(int r0);
static void kms_cursor_owed(void);
static gboolean kx_done(gpointer data);
/* residual part 1, on the take's thread after its kms_take succeeded (the sink held: this thread's): what
 * panel_take_finish did on the main loop - the current scanout presented (the snapshot kx_begin made; zero-copy: its
 * slot), black when the guest shows none, the mode checked, and a refused mode set released again; the results for
 * panel_take_finish (kx.tp) */
/* R7: the owner's master may go from here on (kx.owner_changing); any thread */
static void kx_owner_changing(void *ctx)
{
    (void)ctx;
    __atomic_store_n(&kx.owner_changing, 1, __ATOMIC_SEQ_CST);
}
static bool kx_status_waits(void)
{
    /* R8 finding 2: while the probe's open may hold the implicit master, "standby" would be read as proof of free */
    if (kx.kind == KX_PROBE && __atomic_load_n(&kx.probe_unsettled, __ATOMIC_SEQ_CST)) return true;
    return kx.held && (kx.kind == KX_RELEASE || (kx.kind == KX_TAKE && kx.owner_origin)) &&
           __atomic_load_n(&kx.owner_changing, __ATOMIC_SEQ_CST);
}
/* R8 finding 2: the probe's open holds no master any more (kms_set_probe_settled; the probe's worker): the status
 * requests waiting for it are answered (from the main loop) - the transitions among the waiters queue again behind the
 * probe, in their order */
static gboolean kx_probe_settled_idle(gpointer data)
{
    (void)data;
    if (kx.kind != KX_PROBE || !kx.waiters) return G_SOURCE_REMOVE;
    GPtrArray *w = kx.waiters;
    kx.waiters = NULL;
    for (guint i = 0; i < w->len; i++) {
        ctl_t *c = g_ptr_array_index(w, i);
        c->busy = false;
        ctl_resume(c);
    }
    g_ptr_array_free(w, TRUE);
    return G_SOURCE_REMOVE;
}
static void kx_probe_settled(void *ctx)
{
    (void)ctx;
    __atomic_store_n(&kx.probe_unsettled, 0, __ATOMIC_SEQ_CST);
    g_idle_add(kx_probe_settled_idle, NULL);
}
static void kx_take_present(void)
{
    kx.tp.zc = kms_scanout_snapshot(kms, kx.snap, kx.sc.width, kx.sc.height, kx.sc.stride, kx.sc.enabled, kx.sc.fd,
                                    kx.sc.offset);
    if (!kx.sc.enabled) kms_blank(kms);
    kx.tp.mode_ok = kms_mode(kms, &kx.tp.w, &kx.tp.h, &kx.tp.hz);
    if (!kx.tp.mode_ok) {
        /* R7 (audit HOLD 20261208T135224Z): an owner-origin take's compensating release may drop master: published
         * before it begins, so "panel status" no longer answers the origin snapshot (owner) but the outcome.  (A
         * standby-origin take answers standby throughout: it never claims the panel.)  kx.owner_origin is the main
         * loop's, written before this thread was made and cleared only after it is joined */
        if (kx.owner_origin) {
            kx_owner_changing(NULL);
            LOG("kms: panel take: the owner's mode set was refused: releasing the panel (\"panel status\" waits for "
                "the outcome)");
        }
        kx.tp.rr = kms_release(kms);
    }
    kx.tp.done = true;
}
/* the transition's thread: the DRM side only (the held sink), or the start's / hand-back's socket waits */
static void *kx_thread(void *data)
{
    (void)data;
    double t0 = now_s();
    switch (kx.kind) {
    case KX_TAKE: kx.r = kms_take(kms); if (kx.r == 0) kx_take_present(); break;
    case KX_RELEASE: kx.r = kms_release(kms); break;
    case KX_LEASE: kx.r = kms_lease(kms, kx.lease_name, &kx.li); break;
    case KX_START: kx.r = panel_start_take(); if (kx.r == 0) kx_take_present(); break;
    case KX_HANDBACK: {
        char rep[PANEL_REPLY_MAX];
        int hr = panel_request(kx.prev_sock, "panel take", rep, sizeof(rep), kx.handback_ms);
        LOG("kms: the panel back to %s (%s): panel take: %s", kx.prev, kx.prev_sock, hr ? strerror(-hr) : rep);
        break;
    }
    case KX_SCANOUT:               /* R2: the snapshot, never the plugin's mapping */
        if (kx.resume) { kms_update_snapshot(kms, kx.snap, kx.sc.stride); kx.r = 0; break; }   /* R4: copy only */
        if (kx.escalate) { kms_escalate_snapshot(kms, kx.snap, kx.sc.stride); kx.r = 0; break; }   /* residual (a) */
        kx.r = kms_scanout_snapshot(kms, kx.snap, kx.sc.width, kx.sc.height, kx.sc.stride, kx.sc.enabled, kx.sc.fd,
                                    kx.sc.offset);
        break;
    case KX_LEASE_OFF: kms_lease_reconcile(kms); kx.r = 0; break;   /* R4: each owed off; a refused one keeps its record */
    case KX_PROBE:                                 /* L124 D-KMS-OPEN-BEFORE-VFU */
        kx.r = kms_probe(kms);
        kprobe_mark(kx.r);
        break;
    case KX_REOFFER: {
        /* D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE: the record no longer names this instance (it holds no master),
         * then the exit's failover (L124 PANEL-FAILOVER-01): the previous owner if in the ring, else the ring after
         * this one; never this one; bounded by PANEL_FAILOVER_TOTAL_MS.  Only sockets and the record: no DRM.
         * R2 finding 2: the record is cleared only while it is this process's own (id and the pid sidecar, under the
         * record's lock): an instance of the same id (another socket) that took the panel meanwhile keeps its record,
         * and nobody is asked.  Finding 1: kx.cont carries the candidates proven free and returns an accepted,
         * unfinished take's socket (kx_done: reoffer_watch) */
        kx.cont.fd = -1;
        const char *file = panel_owner_file();
        int cr = panel_owner_clear_own_within(file, panel.id, (long)getpid(), PANEL_OWNER_LOCK_MS);
        if (cr == 1) {
            snprintf(kx.reoffer_msg, sizeof(kx.reoffer_msg), "skipped: display-owner does not name this process's "
                     "ownership of %s (a newer owner, or another instance's record): kept, nobody is asked", panel.id);
            kx.r = PANEL_FAILOVER_SKIPPED;
            break;
        }
        if (cr < 0) {
            snprintf(kx.reoffer_msg, sizeof(kx.reoffer_msg), "err display-owner %s: %s: the record kept, nobody is asked",
                     file, strerror(-cr));
            kx.r = PANEL_FAILOVER_FAILED;
            break;
        }
        kx.r = panel_failover_ex(file, panel_sockets_template(), panel_ring_command(), panel.id, false,
                                 PANEL_FAILOVER_TOTAL_MS, &kx.cont, kx.reoffer_msg, sizeof(kx.reoffer_msg));
        break;
    }
    case KX_NONE: break;
    }
    kx.t_thread = now_s() - t0;
    g_idle_add_full(G_PRIORITY_DEFAULT, kx_done, NULL, NULL);   /* the main loop's part: kx_done */
    return NULL;
}
/* R2 finding 2: a KX_SCANOUT whose thread could not be made: made again, backing off; the last scanout fetched is still
 * the current one (no fetch while it waits), so the newest is what the thread presents */
#define KX_RETRY_MS 50
#define KX_RETRY_MAX_MS 1000
static gboolean kx_retry(gpointer data)
{
    (void)data;
    kx.retry_src = 0;
    kx.retries++;
    int e = pthread_create(&kx.thread, NULL, kx_thread, NULL);
    kx.threaded = e == 0;
    if (kx.threaded) {
        LOG("kms: panel %s: thread started (retry %u)", kx_name(kx.kind), kx.retries);
        return G_SOURCE_REMOVE;
    }
    kx.retry_ms = MIN(kx.retry_ms * 2, KX_RETRY_MAX_MS);
    if (kx.retries <= 3 || (kx.retry_ms == KX_RETRY_MAX_MS && kx.retries % 60 == 0))   /* then once a minute */
        LOG("kms: panel %s: cannot start thread (%s, retry %u): again in %u ms", kx_name(kx.kind), strerror(e),
            kx.retries, kx.retry_ms);
    kx.retry_src = g_timeout_add(kx.retry_ms, kx_retry, NULL);
    return G_SOURCE_REMOVE;
}
/* L124 D-KMS-OPEN-BEFORE-VFU (the KX_SCANOUT HOLD 20261208T065545Z, finding 2: no slow DRM call on the device loop
 * when a worker cannot be created): the card is never opened on the main loop.  A KX_PROBE whose worker cannot be
 * created stays the transition - its sink held (the guest's scanout and cursor owed), panel take/release/lease
 * waiting, status "standby" - and the worker is tried again, KMS_PROBE_TRIES creations KMS_PROBE_RETRY_MS apart;
 * then the probe ends as one that failed (kx_done: panel_probe_finish, decision (b): no panel, the guest keeps its
 * device), its reason "no probe thread: ...". */
#define KMS_PROBE_TRIES 10
#define KMS_PROBE_RETRY_MS 100
static int kprobe_tries;
static gboolean kx_probe_retry(gpointer data);
static void kx_probe_create_failed(int e)
{
    if (kprobe_tries < KMS_PROBE_TRIES) {
        LOG("kms: panel open: cannot start thread (%s); tried again in %d ms (%d of %d tries; the card is not opened "
            "on the main loop)", strerror(e), KMS_PROBE_RETRY_MS, kprobe_tries, KMS_PROBE_TRIES);
        kprobe_retry_src = g_timeout_add(KMS_PROBE_RETRY_MS, kx_probe_retry, NULL);
        return;
    }
    LOG("kms: panel open: cannot start thread (%s); %d tries: the card not opened", strerror(e), kprobe_tries);
    snprintf(kms_probe_why, sizeof(kms_probe_why), "no probe thread: cannot start thread (%s) in %d tries",
             strerror(e), kprobe_tries);
    kx.r = -e;
    kprobe_mark(kx.r);
    g_idle_add_full(G_PRIORITY_DEFAULT, kx_done, NULL, NULL);   /* ends as the worker's would */
}
static gboolean kx_probe_retry(gpointer data)
{
    (void)data;
    kprobe_retry_src = 0;
    if (kx.kind != KX_PROBE || kx.threaded) return G_SOURCE_REMOVE;
    kprobe_tries++;
    __atomic_store_n(&kx.probe_unsettled, 1, __ATOMIC_SEQ_CST);   /* R8: as kx_begin */
    int e = pthread_create(&kx.thread, NULL, kx_thread, NULL);
    kx.threaded = e == 0;
    if (!kx.threaded) __atomic_store_n(&kx.probe_unsettled, 0, __ATOMIC_SEQ_CST);
    if (!kx.threaded) kx_probe_create_failed(e);
    return G_SOURCE_REMOVE;
}
/* on the main loop: hold the sink (but for the hand-back), defer the client's later lines, start the thread; false:
 * no thread (logged, the client answered), nothing started.  R2: a KX_SCANOUT without a thread is not refused: it
 * waits for kx_retry (true).  Residual part 1: a take (KX_TAKE, KX_START) without a thread is refused (PH-39a/c), its
 * present with it: nothing of it runs on this loop.  L124: nor is a KX_PROBE refused: its worker is tried again
 * (kx_probe_create_failed) */
static bool kx_begin(kx_kind_t kind, void *client)
{
    kx.kind = kind; kx.client = client; kx.t0 = now_s(); kx.r = 0;
    kx.t_thread = 0;
    kx.owner_origin = kind == KX_TAKE && kms_is_owner(kms);   /* R6: on this loop, before the thread exists */
    __atomic_store_n(&kx.owner_changing, 0, __ATOMIC_SEQ_CST);  /* R7 */
    /* R7: a release's DROP_MASTER is published right before it is issued (the steps before keep master) */
    kms_set_before_drop(kms, kind == KX_RELEASE ? kx_owner_changing : NULL, NULL);
    kx.scanout_owed = kx.cursor_owed = kx.mode_owed = false;
    memset(&kx.tp, 0, sizeof(kx.tp));
    /* residual part 1: a take presents it too, on its thread */
    if (kind == KX_SCANOUT || kind == KX_TAKE || kind == KX_START) {   /* kept while it runs: no fetch (disp_fetch_shut) */
        kx.sc = disp.cur;
        g_clear_pointer(&kx.snap, g_bytes_unref);
        /* R2 finding 1: the pixels copied here, on this loop; zero-copy reads none, but a refused zero-copy falls back
         * to copying them inside the very call */
        if ((kx.snap = output_black())) kx.sc.fd = -1;   /* L178: the panel's picture is awaited (copied: no memfd) */
        else if (kx.sc.enabled && disp.pix && disp.cur.width && disp.cur.height)
            kx.snap = g_bytes_new(disp.pix, (size_t)(disp.cur.height - 1) * disp.cur.stride + (size_t)disp.cur.width * 4);
    }
    kx.held = kind != KX_HANDBACK && kind != KX_REOFFER;
    if (kx.held) {
        kx.zc = kms_zero_copy(kms);
        /* A first modeset may already scan zero-copy before a normal flip has registered this callback.  The held
         * transition can defer that first flip; release must then be able to wake the host after the CRTC is off. */
        /* residual part 1: a take's present on its thread may be the first zero-copy flip (from standby, kx.zc false):
         * its completion wakes the fetch too (deferred to kms_unhold) */
        if (kx.zc || kind == KX_TAKE || kind == KX_START) kms_set_fetch_ready(kms, disp_fetch_ready, NULL);
        kms_hold(kms);
    }
    if (client) ((ctl_t *)client)->busy = true;  /* this client's later lines wait for the reply */
    if (kind == KX_PROBE) {                        /* R8: its worker's open may get master from here on */
        kms_set_probe_settled(kms, kx_probe_settled, NULL);
        __atomic_store_n(&kx.probe_unsettled, 1, __ATOMIC_SEQ_CST);
    }
    int e = pthread_create(&kx.thread, NULL, kx_thread, NULL);
    kx.threaded = e == 0;
    if (!kx.threaded && kind == KX_PROBE) __atomic_store_n(&kx.probe_unsettled, 0, __ATOMIC_SEQ_CST);   /* no open */
    if (!kx.threaded && kind == KX_SCANOUT) {
        /* R2 (audit HOLD 20261208T065545Z finding 2): never the guest's mode set on this loop.  The KX_SCANOUT stays
         * begun - the sink held, no frame fetched (its snapshot and the plugin's buffers kept), a newer scanout owed,
         * panel requests queued - and its thread is made again by a timer (kx_retry) */
        kx.retries = 0;
        kx.retry_ms = KX_RETRY_MS;
        LOG("kms: panel %s: cannot start thread (%s): retried in %u ms (the guest's scanout change waits, nothing of "
            "it on the main loop)", kx_name(kind), strerror(e), kx.retry_ms);
        kx.retry_src = g_timeout_add(kx.retry_ms, kx_retry, NULL);
        return true;
    }
    if (!kx.threaded && kind == KX_PROBE) { kprobe_tries = 1; kx_probe_create_failed(e); return true; }   /* L124 */
    if (!kx.threaded) {
        /* No callback can run on this loop between the hold and this failed create, so no sink work is owed yet.
         * Undo the hold and fail in place: the caller's control loop continues with any queued commands. */
        /* Residual part 1: a take (KX_TAKE, KX_START) is refused as before (PH-39a/c): no take and no present, neither
         * here nor later; its snapshot goes and the fetch opens again (disp_fetch_shut) */
        if (kx.held) { kms_unhold(kms); kx.held = false; }
        g_clear_pointer(&kx.snap, g_bytes_unref);
        kms_set_before_drop(kms, NULL, NULL);      /* R7: no thread ran: nothing published */
        const bool owner_origin = kx.owner_origin;
        kx.kind = KX_NONE; kx.client = NULL; kx.owner_origin = false;
        LOG("kms: panel %s: cannot start thread (%s); transition not started%s%s%s", kx_name(kind), strerror(e),
            kind == KX_START ? ": standby (\"panel take\" on the control socket takes it later)" :
            kind == KX_HANDBACK ? ": the panel not asked back to " :
            kind == KX_REOFFER ? ": the panel is not re-offered (no instance holds it; qdev-panelctl switch gives it "
                                 "to a guest)" :
            owner_origin ? ": the panel stays held by this instance (DRM master), without a mode" : "",
            kind == KX_HANDBACK ? kx.prev : "", kind == KX_HANDBACK ? " (qdev-panelctl switch restores it)" : "");
        if (client && owner_origin) {
            /* R6 (audit HOLD 20261208T132555Z finding 2): the owner's take began ("accepted" already sent for notify):
             * not a free-panel refusal - a terminal that names the panel held.  Neither "err clean:" (notify: pending)
             * nor a not-begun prefix (panel-owner.c legacy_not_begun: pending) */
            ctl_reply(client, "err panel take: held: the panel is still held by this instance (DRM master), without a "
                      "mode: its mode set could not start (no thread: %s)", strerror(e));
            ((ctl_t *)client)->busy = false;
        } else if (client) {
            ctl_reply(client, "err panel %s: cannot start thread: %s", kx_name(kind), strerror(e));
            ((ctl_t *)client)->busy = false;
        }
    }
    return kx.threaded;
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS residual (a): the mode set the sink's refused zero-copy flips escalated to (kms-sink.h
 * kms_set_escalate) is a KX_SCANOUT: kx_begin's snapshot, no fetch meanwhile (the sink's gate is shut anyway), panel
 * requests queued, R2's thread retry - never on this loop.  Another transition running: begun by its kx_done.
 * R2 (audit HOLD 20261208T151004Z): that one's worker owns the sink (kms_release's accepted CRTC off cancels the step):
 * the sink is not asked then, only once it is this loop's again (kx_done, after the join) */
static void kx_escalate_begin(void)
{
    if (kx.kind != KX_NONE) { kx.esc_owed = true; return; }
    if (!kms_escalation_owed(kms)) return;
    kx.escalate = true;
    if (!kx_begin(KX_SCANOUT, NULL)) kx.escalate = false;             /* (a KX_SCANOUT always begins: R2 retry) */
}
static gboolean kx_escalate_idle(gpointer data)
{
    (void)data;
    kx.esc_src = 0;
    kx_escalate_begin();
    return G_SOURCE_REMOVE;
}
/* the sink's ask, from inside its own code on this loop: only queued (the sink's call returns first) */
static void kms_escalate_ask(void *ctx)
{
    (void)ctx;
    if (!kx.esc_src) kx.esc_src = g_idle_add(kx_escalate_idle, NULL);
}
/* L118 D-KMS-OWNER-FRAME-IOCTLS: the panel transitions that waited for a KX_SCANOUT, resumed once none runs */
static void kx_resume_waiters(void)
{
    if (!kx.waiters || kx.kind == KX_SCANOUT || kx.kind == KX_LEASE_OFF || kx.kind == KX_PROBE ||
        kx.kind == KX_REOFFER) return;
    if (kx.start_chain) return;                    /* R8 finding 1: after the start's take (kx_done, KX_START) */
    GPtrArray *w = kx.waiters;
    kx.waiters = NULL;
    for (guint i = 0; i < w->len; i++) {
        ctl_t *c = g_ptr_array_index(w, i);
        c->busy = false;
        ctl_resume(c);                             /* its queued line: a transition now, or "err busy" behind another */
    }
    g_ptr_array_free(w, TRUE);
}
/* L124 D-U6B-ORPHAN-TERMINAL: the leases this instance's sink granted, by the requesting process (SO_PEERCRED of its
 * control connection; pid -1: not known, R4: counted as every listener's): a custody listener's exit is its terminal
 * only once every lease granted to its process is no longer held (kms-sink.h kms_lease_held 0: its record dropped,
 * its CRTC off acknowledged).  A grant the sink no longer records is dropped at the next grant. */
typedef struct { pid_t pid; uint32_t lessee; uint64_t gen; } lease_grant_t;   /* gen: R5, the sink record's own */
static GArray *lease_grants;
static void lease_grant_note(int cfd, uint32_t lessee, uint64_t gen)
{
    struct ucred cr = { .pid = 0 };
    socklen_t cl = sizeof(cr);
    const int gr = getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cr, &cl), ge = errno;
    if (gr < 0 || cr.pid <= 0) {
        /* R4 (QMAC 20261208T144226Z finding 2): the descriptor is out already; whose it is is unknown, so it may be any
         * custody listener's: every orphan's terminal waits for it (listener_leases_held).  R5: the read's own error,
         * or the pid it gave */
        char why[48];
        if (gr < 0) snprintf(why, sizeof(why), "%s", strerror(ge));
        else snprintf(why, sizeof(why), "SO_PEERCRED pid %d", (int)cr.pid);
        LOG("lease %u: the requesting process is not known (%s): every orphaned slot's terminal waits for this lease",
            lessee, why);
        cr.pid = -1;
    }
    if (!lease_grants) lease_grants = g_array_new(FALSE, FALSE, sizeof(lease_grant_t));
    for (guint i = 0; i < lease_grants->len;) {    /* R5: by the record (lessee, gen): ids are reused */
        const lease_grant_t *g = &g_array_index(lease_grants, lease_grant_t, i);
        if (!kms_lease_recorded(kms, g->lessee, g->gen)) g_array_remove_index_fast(lease_grants, i);
        else i++;
    }
    lease_grant_t g = { cr.pid, lessee, gen };
    g_array_append_val(lease_grants, g);
}
/* L118 U5: the reply to "panel lease NAME" (lfd: kms_lease's result; closed here) */
static void lease_reply(ctl_t *c, int lfd, const char *name, const kms_lease_info_t *li)
{
    if (!c) { if (lfd >= 0) close(lfd); return; }
    if (lfd >= 0) {
        ctl_reply_fd(c, lfd, "ok lease %u connector %s crtc %u", li->lessee_id, name, li->crtc_id);
        close(lfd);                                /* the lessee's file lives on in the receiver */
        lease_grant_note(c->fd, li->lessee_id, li->gen);   /* L124 D-U6B-ORPHAN-TERMINAL */
    } else if (lfd == -EPERM) ctl_reply(c, "err not-master");
    else if (lfd == -ENOENT) ctl_reply(c, "err no-connector");
    else if (lfd == -EINVAL) ctl_reply(c, "err own-connector");
    else if (lfd == -EBUSY) ctl_reply(c, "err busy");
    else if (lfd == -ENOSPC) ctl_reply(c, "err no-crtc");
    else ctl_reply(c, "err lease: %s", strerror(-lfd));
}
/* L124 PANEL-FAILOVER-01 R2 (audit HOLD 20261208T062222Z finding 3; coordinator 2026-12-08): a take that failed ended
 * clean - proven, not assumed: this instance holds no DRM master (kms_is_owner false: kms_take sets it only after
 * drmSetMaster succeeded, kms_release clears it only after drmDropMaster succeeded) and display-owner does not name it
 * (read now; an unreadable record proves nothing).  A failover caller asks another instance only after such an answer. */
static bool panel_take_clean(void)
{
    if (kms_is_owner(kms)) return false;
    char cur[PANEL_ID_MAX];
    if (panel_owner_read(panel_owner_file(), cur, sizeof(cur)) < 0) return false;
    return !panel.have_id || strcmp(cur, panel.id) != 0;
}
/* the reply of a failed "panel take" / "panel take notify" (only the latter marks a proven clean end: clean is
 * notify && panel_take_clean()).  R2: whether the whole line went to a requester still connected (false: no client,
 * or the send failed - a requester that closed its socket gets EPIPE) */
static bool panel_take_err_reply(ctl_t *c, bool clean, const char *why)
{
    return c && ctl_reply(c, "err %s%s", clean ? "clean: " : "", why);
}
/* R2 finding 1 (KX_SCANOUT; residual part 1: a take's present too): the sink is this loop's again: it reads the same
 * scanout's pixels from the plugin's mapping here, on the main loop (nothing was fetched meanwhile: disp.cur is still
 * kx.sc); the snapshot goes */
static void kx_snap_end(void)
{
    if (kx.sc.enabled && disp.cur.enabled && disp.pix && disp.cur.fd == kx.sc.fd &&
        disp.cur.offset == kx.sc.offset && disp.cur.width == kx.sc.width && disp.cur.height == kx.sc.height &&
        disp.cur.stride == kx.sc.stride)
        kms_set_source(kms, disp.pix, disp.cur.stride);
    g_clear_pointer(&kx.snap, g_bytes_unref);
    /* R3 (audit HOLD 20261208T082104Z): the polling tick that began this KX_SCANOUT compared the live mapping after the
     * snapshot was made and fed what it found to a held sink, which drops it (kms_sink_update): a write in between went
     * into the shadow, never onto the screen.  The shadow no longer matches what the sink shows: stale - the next tick
     * (fetch open again) feeds the whole frame from the live mapping, on this loop.  Residual part 1: a take presents
     * its snapshot too (the shadow is the last tick's, the screen the snapshot's): the same.
     * R4: a copied mode set still owed (refused) shows nothing: not stale, the next update tries it again whole (as
     * kms_update's resume), not every tick; once set, the next tick's refresh is an ordinary copy */
    if (disp.shadow && !(kx.resume && kms_update_owes_mode(kms))) disp.shadow_stale = true;
}
/* D-PANEL-REOFFER R2 (audit HOLD 20261208T165520Z finding 1): this instance's re-offer is the one durable owner of its
 * continuation.  When its bounded failover ended PENDING because the target accepted "panel take notify" and has not
 * finished, the request's socket stays open on this loop (reading a line, non-blocking: nothing here waits) for the
 * take's terminal: "ok taken" ends the re-offer; "err clean:" (the target proven free: no master, no record naming it)
 * lets it go on to the next candidate, the target not asked again; anything else, or a close before a terminal, ends
 * it with nobody else asked (L124 R2: the take may still hold the panel).  The target replies to this open request, so
 * it does not go on itself (kx_done KX_TAKE).  At most one re-offer of this instance runs or waits at a time.
 * R3 (audit HOLD 20261208T174321Z): finding 2 - also when the whole request went and its first answer did not come
 * within the bound (stage 0: "accepted" then the terminal are read here, coalesced or not); finding 1 - the resumed
 * failover skips every candidate the re-offer passed (kx.cont.skip, filled by panel_failover_ex), not only targets. */
static void reoffer_cont_end(const char *what, const char *detail)
{
    if (kx.ro_watch) { g_source_remove(kx.ro_watch); kx.ro_watch = 0; }
    if (kx.cont.fd >= 0) { close(kx.cont.fd); kx.cont.fd = -1; }
    if (what) LOG("kms: panel re-offer from %s: %s %s%s%s", panel.id, kx.cont.target, what, detail ? ": " : "",
                  detail ? detail : "");
    kx.ro_owed = false;
    kx.ro_n = 0;
    kx.cont.nskip = 0;
    kx.cont.legacy[0] = 0;                         /* R4: no legacy take owed past the continuation's end */
}
static bool reoffer_cont_active(void) { return kx.ro_watch || kx.ro_owed; }
/* the re-offer goes on (its candidates proven free skipped) - now, or once the transition under way ended (kx_done) */
static void reoffer_cont_resume(void)
{
    kx.ro_owed = false;
    if (kms && kms_is_owner(kms)) {               /* this instance took the panel again meanwhile */
        LOG("kms: panel re-offer from %s: this instance holds the panel again: the re-offer ends", panel.id);
        kx.cont.nskip = 0;
        kx.cont.legacy[0] = 0;
        return;
    }
    if (kx.kind != KX_NONE) { kx.ro_owed = true; return; }
    kx.reoffer_msg[0] = 0;
    if (!kx_begin(KX_REOFFER, NULL)) { kx.cont.nskip = 0; kx.cont.legacy[0] = 0; }   /* not begun: logged by kx_begin */
}
/* one whole line of the awaited request's answer (kx.ro_line, kx.ro_n; without its newline).  R3 (audit HOLD
 * 20261208T174321Z finding 2): stage 0, its first answer - "accepted" reads on to the terminal (true: the line after it,
 * possibly in the same bytes, is read next); otherwise classified as panel_take_notify does (panel_take_first: "ok
 * taken" ends the re-offer, an "err" that shows this request did not begin and names no take that may go on proves the
 * target free, anything else ends it with nobody else asked).  Stage 1, the terminal (panel_take_terminal).  false:
 * the continuation ended or went on (reoffer_cont_end / reoffer_cont_resume) */
static bool reoffer_cont_line(void)
{
    kx.ro_line[kx.ro_n < sizeof(kx.ro_line) ? kx.ro_n : sizeof(kx.ro_line) - 1] = 0;
    char line[PANEL_REPLY_MAX];
    snprintf(line, sizeof(line), "%s", kx.ro_line);
    const bool whole = kx.ro_n < sizeof(kx.ro_line);
    kx.ro_n = 0;
    kx.ro_line[0] = 0;
    if (kx.cont.stage == 0 && whole && !strcmp(line, "accepted")) {
        kx.cont.stage = 1;
        LOG("kms: panel re-offer from %s: %s accepted the take (its answer came after the bound): awaiting its outcome; "
            "nobody else is asked meanwhile", panel.id, kx.cont.target);
        return true;
    }
    /* R4 (audit HOLD 20261209T071307Z finding 1): the previous protocol's usage line, read late, is the mixed-version
     * case the bounded call handles for an early one: not a proof of free - the resumed re-offer (on its thread, not
     * here) asks the same server once with the legacy "panel take" before anyone else (panel_failover_cont_legacy) */
    if (kx.cont.stage == 0 && whole && !strncmp(line, "err usage:", 10)) {
        const int nskip = kx.cont.nskip;
        reoffer_cont_end(NULL, NULL);              /* this request is answered: its socket closed */
        kx.cont.nskip = nskip;
        if (!panel_failover_cont_legacy(&kx.cont)) {
            LOG("kms: panel re-offer from %s: %s answered '%s' after the bound; no legacy take can follow: the re-offer "
                "ends, nobody else is asked", panel.id, kx.cont.target, line);
            kx.cont.nskip = 0;
            return false;
        }
        LOG("kms: panel re-offer from %s: %s answered '%s' after the bound (an instance without \"take notify\"): one "
            "legacy take of it follows before anyone else is asked", panel.id, kx.cont.target, line);
        reoffer_cont_resume();
        return false;
    }
    const int q = !whole ? PANEL_TAKE_PENDING : kx.cont.stage == 0 ? panel_take_first(line) : panel_take_terminal(line);
    if (q == PANEL_TAKE_TAKEN) { reoffer_cont_end("took the panel", line); return false; }
    if (q != PANEL_TAKE_FAILED && q != PANEL_TAKE_REFUSED) {
        reoffer_cont_end("answered without proving the panel free (it may hold it): nobody else is asked", line);
        return false;
    }
    const bool room = kx.cont.nskip < PANEL_FAILOVER_SKIP_MAX;
    if (room) memcpy(kx.cont.skip[kx.cont.nskip++], kx.cont.target, PANEL_ID_MAX);
    LOG("kms: panel re-offer from %s: %s%s (%s): %s", panel.id, kx.cont.target,
        q == PANEL_TAKE_REFUSED ? " refused the take (it did not begin)" : "'s take ended proven free", line,
        room ? "the re-offer goes on" : "too many candidates tried: the re-offer ends");
    const int nskip = kx.cont.nskip;
    reoffer_cont_end(NULL, NULL);
    if (!room) return false;
    kx.cont.nskip = nskip;
    reoffer_cont_resume();
    return false;
}
static gboolean reoffer_watch(gint fd, GIOCondition cond, gpointer data)
{
    (void)cond; (void)data;
    char b[256];
    for (;;) {
        ssize_t r = recv(fd, b, sizeof(b), MSG_DONTWAIT);
        if (r > 0) {
            for (ssize_t i = 0; i < r; i++) {
                if (b[i] == '\n') {
                    /* R3: the bytes after this newline (a coalesced terminal after "accepted") are read on below */
                    const guint w = kx.ro_watch;
                    kx.ro_watch = 0;                   /* a line that ends the continuation does not remove this source */
                    if (!reoffer_cont_line()) return G_SOURCE_REMOVE;
                    kx.ro_watch = w;
                    continue;
                }
                if (kx.ro_n < sizeof(kx.ro_line)) kx.ro_line[kx.ro_n] = b[i];
                kx.ro_n++;
            }
            continue;
        }
        if (r < 0 && errno == EINTR) continue;
        if (r < 0 && errno == EAGAIN) return G_SOURCE_CONTINUE;
        kx.ro_watch = 0;
        reoffer_cont_end(kx.cont.stage == 0 ? "closed its request before its first answer (the take may have begun and "
                                              "hold the panel): nobody else is asked"
                                            : "closed its request before the take's outcome (it may hold the panel): "
                                              "nobody else is asked",
                         r < 0 ? strerror(errno) : NULL);
        return G_SOURCE_REMOVE;
    }
}
static void reoffer_cont_watch(void)
{
    snprintf(kx.ro_line, sizeof(kx.ro_line), "%s", kx.cont.part);
    kx.ro_n = strlen(kx.ro_line);
    kx.ro_watch = g_unix_fd_add(kx.cont.fd, G_IO_IN | G_IO_HUP | G_IO_ERR, reoffer_watch, NULL);
    if (kx.cont.stage == 0)
        LOG("kms: panel re-offer from %s: awaiting %s's answer (its take request was sent; no answer within the bound): "
            "this instance goes on once it proves %s free; nobody else is asked meanwhile", panel.id, kx.cont.target,
            kx.cont.target);
    else
        LOG("kms: panel re-offer from %s: awaiting %s's take (accepted, not finished): this instance goes on once it "
            "ends proven free; nobody else is asked meanwhile", panel.id, kx.cont.target);
}

/* on the main loop once the thread is done: the sink is this loop's again; the loop's part of the transition and its
 * reply; then the sink calls owed meanwhile (the current scanout and cursor), the client's queued lines */
static gboolean kx_done(gpointer data)
{
    (void)data;
    if (kx.threaded) pthread_join(kx.thread, NULL);
    kx.threaded = false;
    /* R7: the thread is joined: the sink's state is this loop's again and is what "panel status" answers from here
     * (the deferred ones are resumed below, kx_resume_waiters, after the transition's own part) */
    kms_set_before_drop(kms, NULL, NULL);
    __atomic_store_n(&kx.owner_changing, 0, __ATOMIC_SEQ_CST);
    if (kx.kind == KX_PROBE) {                     /* R8: the probe's worker is joined: its open holds nothing unsaid */
        kms_set_probe_settled(kms, NULL, NULL);
        __atomic_store_n(&kx.probe_unsettled, 0, __ATOMIC_SEQ_CST);
    }
    kx_kind_t kind = kx.kind;
    ctl_t *c = kx.client;
    bool was_held = kx.held, scanout_owed = kx.scanout_owed, cursor_owed = kx.cursor_owed, mode_owed = kx.mode_owed;
    kx.scanout_owed = kx.cursor_owed = kx.mode_owed = false;
    if (kx.held) { kms_unhold(kms); kx.held = false; }
    kx.kind = KX_NONE; kx.client = NULL;
    if (kx.t_thread > 0.1)
        LOG("kms: panel %s: %.0f ms on its own thread (the guest's BAR0 and the control socket served meanwhile)",
            kx_name(kind), kx.t_thread * 1e3);
    char why[400];
    uint32_t w = 0, h = 0, hz = 0;
    bool reoffer = false;
    switch (kind) {
    case KX_TAKE: {
        /* R6: was_owner false even for an owner-origin take: its thread set a mode, whose result (kx.tp, the zero-copy
         * wait included) panel_take_finish must consume; the owner bit served status and the failure reply only */
        const bool origin = kx.owner_origin, notify = kx.notify;
        kx.owner_origin = false;
        kx.notify = false;
        int r = panel_take_finish(kx.r, false, true, 0, why, sizeof(why), &w, &h, &hz, &kx.tp);   /* own bound */
        kx_snap_end();
        const bool freed = r < 0 && !kms_is_owner(kms) && panel.have_id;
        if (r >= 0) { if (c) ctl_reply(c, "ok taken %ux%u@%u", w, h, hz); }
        else if (origin && freed) {
            /* D-PANEL-REOFFER-AFTER-REFUSED-OWNER-TAKE (owner rule 2026-12-08: never none while a ring VM runs): the
             * owner's own take failed and released the panel (its present refused: kx_take_present's release dropped
             * master) - the owner failed, not a requested release: the panel is offered to the ring as at this
             * instance's exit.  R2 (audit HOLD 20261208T165520Z finding 1): also for "take notify" - its requester may
             * have returned PENDING already; this instance is the one party that goes on: its reply is never "clean"
             * (a requester that reads it does not go on as well, L124 R2) */
            reoffer = true;
            panel_take_err_reply(c, false, why);
        } else {
            /* R2 finding 1: a notified take that ended proven free whose terminal no requester received (it went after
             * "accepted", as a failover that returned PENDING: the send fails) - nobody would go on: this instance
             * re-offers.  A requester that receives "err clean:" goes on itself (L124 R2), so this one does not */
            const bool clean = notify && panel_take_clean();
            const bool sent = panel_take_err_reply(c, clean, why);
            reoffer = clean && !sent && freed;
            if (reoffer) LOG("kms: panel take notify: ended proven free; its requester went before the outcome");
        }
        break;
    }
    case KX_RELEASE: {
        int r = panel_release_finish(kx.r, why, sizeof(why));
        if (c && r < 0) ctl_reply(c, "err %s", why);
        else if (c) ctl_reply(c, "ok released");
        break;
    }
    case KX_LEASE: lease_reply(c, kx.r, kx.lease_name, &kx.li); break;
    case KX_START:
        panel_start_finish(kx.r); kx_snap_end();
        kx.start_chain = false;                    /* R8: the queued commands run below, against the start's outcome */
        break;
    case KX_SCANOUT:
        /* as kms_sink_present: a zero-copy slot not yet on screen keeps the host from fetching (KMS-ZC-FLIP-01) */
        if (kms_zero_copy(kms)) kms_set_fetch_ready(kms, disp_fetch_ready, NULL);
        if (kx.r) disp.zc_wait = true;
        kx_snap_end();
        kx.resume = false;
        kx.escalate = false;
        break;
    case KX_PROBE: panel_probe_finish(kx.r); break;
    case KX_REOFFER:
        LOG("kms: panel re-offer from %s: %s (%d)", panel.id, kx.reoffer_msg, kx.r);
        if (kx.r == PANEL_FAILOVER_PENDING && kx.cont.fd >= 0) reoffer_cont_watch();   /* R2: its continuation */
        else { kx.cont.fd = -1; reoffer_cont_end(NULL, NULL); }                  /* this re-offer ended */
        break;
    case KX_LEASE_OFF: case KX_HANDBACK: case KX_NONE: break;   /* R4: the orphans' next check reads the records */
    }
    /* owed: a take that presented showed the current scanout already; a sink in standby only records it; a scanout
     * change owed is the next KX_SCANOUT (then the owed cursor is that one's) */
    if (kms && was_held && scanout_owed && !((kind == KX_TAKE || kind == KX_START) && kms_is_owner(kms))) {   /* L124:
         * kms NULL: a failed probe left no panel */
        if (mode_owed) kms_sink_scanout(NULL);
        /* L124 D-U6B-ORPHAN-TERMINAL R5 (QMAC 20261208T151949Z finding 1): a copied mode set still owed (a zero-copy
         * exit turned the CRTC off: kms_update_owes_mode) takes precedence over the owed damage - kms_sink_present would
         * set the mode on this loop (zero-copy or copied) and drop the owed resume.  It is kms_sink_update's resume: a
         * KX_SCANOUT from the frame's snapshot, copy only, begun below once nothing else runs */
        else if (kms_update_owes_mode(kms)) kx.resume_owed = true;
        else kms_sink_present(NULL);
    }
    if (was_held && cursor_owed) {
        if (kx.held) kx.cursor_owed = true;
        else kms_cursor_owed();
    }
    /* the re-offer begins before the client's or anyone's queued lines run: a panel request meanwhile waits for it */
    if (kx.ro_owed && kx.kind == KX_NONE) reoffer_cont_resume();   /* R2: owed while a transition ran */
    if (reoffer && (reoffer_cont_active() || kx.kind == KX_REOFFER))   /* R2: one re-offer of this instance at a time */
        LOG("kms: panel take: the panel was released: this instance's re-offer is already under way (%s)",
            kx.ro_watch ? "awaiting its target's take" : "going on");
    else if (reoffer && kx.kind == KX_NONE) {
        LOG("kms: panel take: the take released the panel: re-offer to the seat ring (as at exit)");
        kx.reoffer_msg[0] = 0;
        kx.cont.nskip = 0;
        kx.cont.legacy[0] = 0;                     /* R4: a fresh re-offer owes nothing */
        kx_begin(KX_REOFFER, NULL);
    }
    if (c) { c->busy = false; ctl_resume(c); }
    /* R4: the copied mode set an update owed while a hand-back ran (the next update would owe it again; begun now so
     * the frame it was for is not lost meanwhile) */
    if (kx.resume_owed && kx.kind == KX_NONE) {
        kx.resume_owed = false;
        if (kms_update_owes_mode(kms)) { kx.resume = true; if (!kx_begin(KX_SCANOUT, NULL)) kx.resume = false; }
    }
    if (kx.esc_owed && kx.kind == KX_NONE) { kx.esc_owed = false; kx_escalate_begin(); }   /* residual (a) */
    kx_resume_waiters();
    disp_take_frame();             /* the frames batched while a KX_SCANOUT ran: the newest one (a newer mode: the next) */
    return G_SOURCE_REMOVE;
}
static void kx_forget_ctl(ctl_t *c)
{
    if (kx.client == c) kx.client = NULL;
    if (kx.waiters) g_ptr_array_remove(kx.waiters, c);
}
/* The worker only fills error and schedules completion; it never touches the
 * client. The loop may forget a disconnected client while the snapshot writes. */
static gboolean ctl_shot_complete(gpointer data)
{
    ctl_shot_job_t *job = data;
    ctl_t *c = job->client;
    if (c) {
        c->shot_job = NULL;
        if (job->error) ctl_reply(c, "err %s: %s", c->shot, strerror(job->error));
        else ctl_reply(c, "ok %" PRIu64 " %ux%u", job->seq, job->width, job->height);
        g_clear_pointer(&c->shot, g_free);
        ctl_resume(c);
    }
    g_free(job);
    return G_SOURCE_REMOVE;
}
static void ctl_shot_worker_done(const char *path, uint32_t width, uint32_t height, int error, void *context)
{
    (void)path; (void)width; (void)height;
    ctl_shot_job_t *job = context;
    job->error = error;
    g_idle_add_full(G_PRIORITY_DEFAULT, ctl_shot_complete, job, NULL);
}
static void ctl_shot_done(ctl_t *c)
{
    const qdp_scanout *s = &disp.cur;
    if (c->shot_timer) { g_source_remove(c->shot_timer); c->shot_timer = 0; }
    if (!s->enabled) ctl_reply(c, "err scanout off");
    else {
        ctl_shot_job_t *job = g_try_new0(ctl_shot_job_t, 1);
        if (job) {
            job->client = c; job->seq = disp.seq; job->width = s->width; job->height = s->height;
            c->shot_job = job;
            if (submit_scanout(c->shot, ctl_shot_worker_done, job)) return;
            int error = errno;
            c->shot_job = NULL;
            g_free(job);
            errno = error;
        } else errno = ENOMEM;
        ctl_reply(c, "err %s: %s", c->shot, strerror(errno));
    }
    g_clear_pointer(&c->shot, g_free);
    ctl_resume(c);
}
static gboolean ctl_shot_timeout(gpointer data)
{
    ctl_t *c = data;
    c->shot_timer = 0;               /* idle: take what is there */
    ctl_shot_done(c);
    return G_SOURCE_REMOVE;
}
/* a frame went to the sinks: complete the screendumps that waited for it */
static void disp_presented(uint64_t seq)
{
    disp.seq = seq; last_present_t = now_s();
    if (!ctls) return;
    g_autoptr(GPtrArray) done = g_ptr_array_new();
    for (guint i = 0; i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (c->shot && !c->shot_job && !c->req.open) g_ptr_array_add(done, c);   /* (L178: open: output_settle) */
    }
    for (guint i = 0; i < done->len; i++) ctl_shot_done(g_ptr_array_index(done, i));
}
/* ------------------------------------------- reload with the guest's vCPUs stopped (--vm-qmp)
 * The backend reload runs on this main loop, which also serves the guest's BAR0 (vfu_run_ctx), so
 * every MMIO the running guest issues during the reload waits for it.  Stock QEMU's vfio-user client
 * gives up on a reply after 5 s (x-msg-timeout) and hands the guest all-ones instead: a hand-over
 * that took 6 s under host load turned DISPLAY_IRQ into 0xffffffff and panicked the guest kext
 * (apple-virgl evidence/runs/reload-debts-20261119, debt D-GUEST-ISR-SIGNALDISPLAYS).
 * Reference: the PGDevice suspend/resume this hand-over ports (-[_PGDevice willSuspend]
 * 7ffb1403b340, finishSuspend 7ffb1403b41c, willResumeWithSuspendState:error: 7ffb1403b756,
 * didResume 7ffb1403bad8; ParavirtualizedGraphics 26.2) runs with the VM's vCPUs stopped
 * (Virtualization.framework saves and restores a paused VM), and its register file never waits
 * for it: -[_PGDevice mmioReadAtOffset:] 7ffb1403722a / mmioWriteAtOffset:value: 7ffb14038919 are
 * plain ivar accesses with no _runState gate.  So a reload under an attached guest runs only with
 * the guest's vCPUs stopped: with --vm-qmp this host stops them itself (query-status, stop), keeps
 * serving BAR0 until the stop is answered (a vCPU waiting for an MMIO reply must get it before it
 * can stop), reloads, and continues them (cont) only if they were running; or the caller states
 * that it stopped them (reload ... --vm-paused).  The QMP exchange runs in a worker thread on its
 * own short connection to the monitor (a QEMU QMP socket serves one client at a time, so it must
 * not be the --qemu-qmp input relay's monitor). */
typedef struct {
    ctl_t *c;
    char *path;
    uint32_t flags;
    int fd;
    bool was_running, stopped, cont_ok;
    bool recovery;                 /* D-L165-RECOVERY-FLAG: admitted as the recovery of an unavailable device */
    int r;
    char panel_note[384];          /* D-L165-PANEL-REOFFER: panel_reoffer_after_reload's note for the reply, or "" */
    char err[256];
    double t0, t_stopped, t_reloaded;
} reload_job_t;
static reload_job_t *reload_job;

static void reload_job_forget_ctl(ctl_t *c) { if (reload_job && reload_job->c == c) reload_job->c = NULL; }

/* one QMP command: send, then read lines until its "return" or "error" (greeting/events skipped) */
static bool vmqmp_cmd(reload_job_t *j, const char *cmd, char *reply, size_t max)
{
    if (cmd && send(j->fd, cmd, strlen(cmd), MSG_NOSIGNAL) != (ssize_t)strlen(cmd)) {
        snprintf(j->err, sizeof(j->err), "QMP send: %s", strerror(errno));
        return false;
    }
    size_t n = 0;
    for (;;) {
        char ch;
        ssize_t r = read(j->fd, &ch, 1);
        if (r <= 0) {
            snprintf(j->err, sizeof(j->err), "QMP %s: %s", cmd ? cmd : "greeting",
                     r < 0 ? strerror(errno) : "monitor closed the connection");
            return false;
        }
        if (ch != '\n') { if (n + 1 < max) reply[n++] = ch; continue; }
        reply[n] = 0; n = 0;
        if (!cmd) { if (strstr(reply, "\"QMP\"")) return true; continue; }
        if (strstr(reply, "\"event\"")) continue;
        if (strstr(reply, "\"error\"")) { snprintf(j->err, sizeof(j->err), "QMP %.40s: %.180s", cmd, reply); return false; }
        if (strstr(reply, "\"return\"")) return true;
    }
}

static gboolean reload_job_done(gpointer data);
static gboolean reload_job_stopped(gpointer data);

static void *reload_job_stop_thread(void *data)
{
    reload_job_t *j = data;
    char line[4096];
    const char *path = g_str_has_prefix(opt.vm_qmp, "unix:") ? opt.vm_qmp + 5 : opt.vm_qmp;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    struct timeval tv = { .tv_sec = 30 };          /* vCPUs leave KVM_RUN within ms; a stuck monitor fails the reload */

    g_strlcpy(a.sun_path, path, sizeof(a.sun_path));
    j->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (j->fd < 0 || connect(j->fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        snprintf(j->err, sizeof(j->err), "QMP %s: %s", path, strerror(errno));
    } else {
        setsockopt(j->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(j->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (vmqmp_cmd(j, NULL, line, sizeof(line)) &&
            vmqmp_cmd(j, "{\"execute\":\"qmp_capabilities\"}\n", line, sizeof(line)) &&
            vmqmp_cmd(j, "{\"execute\":\"query-status\"}\n", line, sizeof(line))) {
            j->was_running = strstr(line, "\"running\": true") || strstr(line, "\"running\":true");
            if (!j->was_running || vmqmp_cmd(j, "{\"execute\":\"stop\"}\n", line, sizeof(line))) {
                j->stopped = j->was_running;
                j->err[0] = 0;
            }
        }
    }
    g_idle_add(reload_job_stopped, j);
    return NULL;
}

static void *reload_job_cont_thread(void *data)
{
    reload_job_t *j = data;
    char line[4096];
    j->cont_ok = vmqmp_cmd(j, "{\"execute\":\"cont\"}\n", line, sizeof(line));
    g_idle_add(reload_job_done, j);
    return NULL;
}

/* quiesce -> plugin reload -> resume, on this loop; > 0: quiesce refused */
static int reload_run(const char *path, uint32_t flags)
{
    bool did_q = false;
    if (v2.quiesce) {
        if (quiesce_cb(vfu) != 0) return 1;
        did_q = true;
    }
    int r = v2.reload(priv, path, flags);
    if (did_q) plugin_resume();
    return r == 0 ? 0 : (r < 0 ? r : -r);
}

/* recovery (D-L165-RECOVERY-FLAG): the reload was admitted as the recovery of an unavailable device */
static void reload_reply(ctl_t *c, int r, const char *path, uint32_t flags, bool recovery, const char *note)
{
    if (!c) return;
    if (r == 1) ctl_reply(c, "err quiesce refused");
    else if (r == 0) ctl_reply(c, "ok reloaded %s%s%s%s", path, (flags & QDP_RELOAD_RESET) ? " (reset)" : "",
                               recovery ? " (recovery)" : "", note ? note : "");
    else {
        /* D-QDEV-RELOAD-DLOPEN-NO-ROLLBACK: the plugin's backend report names why a reload was
         * refused (e.g. the dlopen reason); the errno text alone ("No such file or directory")
         * hid it. */
        char rep[BACKEND_REPORT_MAX], why[640] = "";
        const char *e = (v2.backend_report && v2.backend_report(priv, rep, sizeof(rep)))
                        ? strstr(rep, "last_reload_error='") : NULL;
        if (e) {
            e += strlen("last_reload_error='");
            const char *q = strrchr(e, '\'');
            if (q && q > e) snprintf(why, sizeof(why), " (%.*s)", (int)(q - e), e);
        }
        ctl_reply(c, "err reload: %s%s", strerror(-r), why);
    }
}

static gboolean reload_job_stopped(gpointer data)
{
    reload_job_t *j = data;
    pthread_t t;
    j->t_stopped = now_s();
    if (j->err[0]) {
        LOG("reload %s refused: the guest's vCPUs could not be stopped (%s); nothing reloaded", j->path, j->err);
        if (j->c) ctl_reply(j->c, "err reload refused: the guest's vCPUs could not be stopped over QMP: %s", j->err);
        j->r = 2;
        if (j->stopped) goto cont;
        return reload_job_done(j);
    }
    LOG("reload %s: guest vCPUs %s (%.0f ms); reloading", j->path,
        j->was_running ? "stopped over QMP" : "already stopped", (j->t_stopped - j->t0) * 1e3);
    j->r = reload_run(j->path, j->flags);
    panel_reoffer_after_reload(j->r, j->panel_note, sizeof(j->panel_note));   /* the vCPUs still stopped */
    j->t_reloaded = now_s();
    if (!j->stopped) return reload_job_done(j);
cont:
    if (pthread_create(&t, NULL, reload_job_cont_thread, j) != 0) { j->cont_ok = false; return reload_job_done(j); }
    pthread_detach(t);
    return G_SOURCE_REMOVE;
}

static gboolean reload_job_done(gpointer data)
{
    reload_job_t *j = data;
    if (j->stopped && !j->cont_ok) {
        LOG("reload %s: QMP cont FAILED (%s): the guest stays paused", j->path, j->err[0] ? j->err : "?");
        if (j->c && j->r != 2) ctl_reply(j->c, "err reload: %s, but the guest's vCPUs could not be continued over QMP (%s): VM left paused",
                                         j->r == 0 ? "backend reloaded" : "backend reload failed", j->err);
    } else if (j->r != 2) {
        g_autofree char *note = g_strdup_printf(" (vCPUs %s %.0f ms)%s", j->was_running ? "stopped" : "already stopped",
                                                (now_s() - j->t_stopped) * 1e3, j->panel_note);
        if (j->stopped) LOG("reload %s: guest vCPUs continued after %.0f ms stopped", j->path, (now_s() - j->t_stopped) * 1e3);
        reload_reply(j->c, j->r, j->path, j->flags, j->recovery, note);
    }
    if (j->fd >= 0) close(j->fd);
    if (j->c) { j->c->busy = false; ctl_resume(j->c); }
    reload_job = NULL;
    g_free(j->path); g_free(j);
    return G_SOURCE_REMOVE;
}

static void reload_job_start(ctl_t *c, const char *path, uint32_t flags, bool recovery)
{
    reload_job_t *j = g_new0(reload_job_t, 1);
    pthread_t t;
    j->c = c; j->path = g_strdup(path); j->flags = flags; j->fd = -1; j->t0 = now_s(); j->recovery = recovery;
    reload_job = j;
    c->busy = true;                          /* this client's later lines wait for the reply */
    if (pthread_create(&t, NULL, reload_job_stop_thread, j) != 0) {
        snprintf(j->err, sizeof(j->err), "thread: %s", strerror(errno));
        reload_job_stopped(j);
        return;
    }
    pthread_detach(t);
}

/* L178: the state for "stats" */
static const char *output_state(void)
{
    return !out.ready ? "fixed" : out.always || out.forced ? "always" : out.by ? "on" : "idle";
}
static const char *output_by_names(char *s, size_t n)
{
    const unsigned by = output_by();
    snprintf(s, n, "%s%s%s", by & OUT_VIEWER ? ",viewer" : "", by & OUT_PANEL ? ",panel" : "",
             by & OUT_DUMP ? ",dump" : "");
    if (!s[0]) return "none";
    return s + 1;
}

static void ctl_command(ctl_t *c, char *line)
{
    const qdp_scanout *s = &disp.cur;
    if (!*line) return;
    if (!strncmp(line, "screendump", 10) && (line[10] == ' ' || line[10] == 0)) {
        char *path = g_strstrip(line + 10);
        if (!*path) { ctl_reply(c, "err usage: screendump FILE"); return; }
        c->shot = g_strdup(path);
        /* L178: with the guest's current frame, asked for from the loop (its answer may run this client's next lines) */
        if (output_open(&c->req)) output_ask_soon();
        else c->shot_timer = g_timeout_add(1000, ctl_shot_timeout, c);
    } else if (!strcmp(line, "frame")) {
        if (s->enabled) ctl_reply(c, "ok %" PRIu64 " %ux%u stride %u format 0x%08x", disp.seq, s->width, s->height, s->stride, s->pixman_format);
        else ctl_reply(c, "ok %" PRIu64 " off", disp.seq);
    } else if (!strcmp(line, "stats")) {
        struct rusage ru; getrusage(RUSAGE_SELF, &ru);
        char intx[BACKEND_REPORT_MAX];              /* L177: room for the slot frame tokens too */
        plugin_intx_tokens(intx, sizeof(intx));     /* L93: the plugin's intx_* report tokens, appended (L177: and the
                                                     * slot<k>_signals .. job_ms_max tokens) */
        /* L152 DISP-SLOT-CURSOR-01: each exported slot's frames and cursor, before the plugin's tokens */
        char slots[512], by[32];
        size_t sn = 0;
        slots[0] = 0;
        for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX && sn < sizeof(slots); k++) {
            slot_disp_t *sd = slot_disps[k];
            if (!sd) continue;
            pthread_mutex_lock(&hs_lock);
            uint64_t calls = sd->cursor_calls;
            pthread_mutex_unlock(&hs_lock);
            int w = snprintf(slots + sn, sizeof(slots) - sn, " slot%u_frames=%" PRIu64 " slot%u_cursor_calls=%" PRIu64
                             " slot%u_cursor_sent=%" PRIu64, k, sd->frames, k, calls, k, sd->cursor_sent);
            if (w < 0 || (size_t)w >= sizeof(slots) - sn) { slots[sn] = 0; break; }
            sn += (size_t)w;
        }
        ctl_reply(c, "ok seq=%" PRIu64 " mode=%ux%u frames=%" PRIu64 " frame_calls=%" PRIu64 " ticks=%" PRIu64 " damaged=%" PRIu64
                  " idle_s=%.1f irqs=%" PRIu64 " irqs_dropped=%" PRIu64 " dma_regions=%u dma_mib=%" PRIu64 " dma_maps=%" PRIu64
                  " dma_unmaps=%" PRIu64 " quiesce=%" PRIu64 " cursor_calls=%" PRIu64 " cursor_sent=%" PRIu64 " listeners=%u"
                  " output=%s output_by=%s output_waits=%" PRIu64 " output_wait_ms_max=%.1f"
                  " attached=%d cpu_s=%.2f%s%s%s",
                  disp.seq, s->enabled ? s->width : 0, s->enabled ? s->height : 0, hstat.frames,
                  __atomic_load_n(&hstat.frame_calls, __ATOMIC_RELAXED), tstat.ticks, tstat.damaged,
                  last_present_t ? now_s() - last_present_t : -1.0,
                  __atomic_load_n(&hstat.irq_ok, __ATOMIC_RELAXED), __atomic_load_n(&hstat.irq_drop, __ATOMIC_RELAXED),
                  dma_map ? g_hash_table_size(dma_map) : 0, dma_bytes >> 20, hstat.dma_maps, hstat.dma_unmaps, hstat.quiesce,
                  __atomic_load_n(&hstat.cursor_calls, __ATOMIC_RELAXED), hstat.cursor_sent, listeners->len,
                  output_state(), output_by_names(by, sizeof(by)), out.waits, out.wait_max * 1e3, attached,
                  ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6,
                  slots, *intx ? " " : "", intx);
    } else if (!strncmp(line, "uiinfo", 6) && (line[6] == ' ' || line[6] == 0)) {
        uint32_t v[4] = { 0, 0, 0, 0 };
        int n = 0;
        bool ok = true;
        char *save = NULL;
        for (char *t = strtok_r(line + 6, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
            char *end; unsigned long x;
            errno = 0; x = strtoul(t, &end, 10);
            if (n >= 4 || errno || end == t || *end || x > (n < 2 ? 0xffffffffUL : 0xffffUL)) { ok = false; break; }
            v[n++] = (uint32_t)x;
        }
        if (!ok || (n != 2 && n != 4)) { ctl_reply(c, "err usage: uiinfo W H [WMM HMM]"); return; }
        int r = host_ui_info(v[0], v[1], (uint16_t)v[2], (uint16_t)v[3], "control");
        if (r == 0) ctl_reply(c, "ok queued %ux%u", v[0], v[1]);
        else if (r == QDP_UI_INFO_UNCHANGED) ctl_reply(c, "ok unchanged %ux%u", v[0], v[1]);
        else if (r == -ENOTSUP && !v3.ui_info) ctl_reply(c, "err plugin has no ui_info (ABI %u)", abi);
        else ctl_reply(c, "err %ux%u refused: %s", v[0], v[1], strerror(r < 0 ? -r : EINVAL));
    } else if (!strcmp(line, "abi")) {
        /* Report the FROZEN envelope/transport version (qdp.h v3 abi_tag), NOT
         * the feature command set. An updater compares this across a bundle
         * swap to decide warm-swap vs reboot-required. */
        if (abi >= 3 && v2.abi_tag)
            ctl_reply(c, "ok envelope=%s plugin=%s version=%s qdp_abi=%u",
                      v2.abi_tag(priv), ops->name ? ops->name : "?",
                      ops->version ? ops->version : "?", abi);
        else
            ctl_reply(c, "ok envelope=(none) plugin=%s version=%s qdp_abi=%u",
                      ops->name ? ops->name : "?", ops->version ? ops->version : "?", abi);
    } else if (!strncmp(line, "swap", 4) && (line[4] == ' ' || line[4] == 0)) {
        /* Warm-swap the plugin's VARIABLE backing in process (quiesce -> swap
         * -> resume). The vfio-user connection and the device envelope stay
         * up; the guest sees the new backing after its next re-handshake,
         * which a device reset (FLR / virtio reset / hot-replug) triggers. */
        char *arg = g_strstrip(line + 4);
        if (!(abi >= 3 && v2.swap)) { ctl_reply(c, "err swap unsupported by plugin"); return; }
        if (reload_job) { ctl_reply(c, "err swap busy: a reload is in progress"); return; }
        bool did_q = false;
        if (v2.quiesce) {
            if (quiesce_cb(vfu) != 0) { ctl_reply(c, "err quiesce refused"); return; }
            did_q = true;
        }
        int r = v2.swap(priv, arg);
        if (did_q) plugin_resume();
        if (r == 0) ctl_reply(c, "ok swapped %s", *arg ? arg : "(default)");
        else ctl_reply(c, "err swap: %s", strerror(r < 0 ? -r : r));
    } else if (!strncmp(line, "reload", 6) && (line[6] == ' ' || line[6] == 0)) {
        /* In-process REAL-backend reload (v4): quiesce -> destroy the live
         * backend Session and re-create it on a freshly loaded, co-resident
         * backend build, re-adopting device state -> resume.  The vfio-user
         * connection and the device envelope stay up (stock QEMU, device
         * BOUND).  "reload PATH [--reset] [--allow-guest-gpu-loss]"; --reset arms the in-place device-
         * reset re-handshake.  On failure the device may be left down: the
         * caller (qdevctl) rolls back by reloading the previous backend (a backend that then reports
         * device_available=0 is admitted as a recovery, D-L165-RECOVERY-FLAG below). */
        uint32_t flags = 0;
        bool allow_gpu_loss = false, allow_unflushed = false, vm_paused = false, bad = false;
        char *arg = NULL, *save = NULL;
        for (char *t = strtok_r(line + 6, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
            if (!strcmp(t, "--reset")) flags |= QDP_RELOAD_RESET;
            else if (!strcmp(t, "--allow-guest-gpu-loss")) allow_gpu_loss = true;
            else if (!strcmp(t, "--allow-unflushed")) allow_unflushed = true;
            else if (!strcmp(t, "--vm-paused")) vm_paused = true;
            else if (t[0] == '-' || arg) bad = true;
            else arg = t;
        }
        if (!(abi >= 4 && v2.reload)) { ctl_reply(c, "err reload unsupported by plugin"); return; }
        if (bad || !arg) { ctl_reply(c, "err usage: reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused]"); return; }
        /* Guard (debt RELOAD-LIVE-REINIT): the re-created backend Session does not carry the
         * device state the guest programmed into the old one (protocol, FIFOs, tasks/channels),
         * so a reload under an attached guest leaves the guest GPU hung (IOAccel GPU-restart
         * loop, frozen scanout; apple-virgl evidence/runs/reload-deadlock-20261118T2110Z).
         * Refuse it while a vfio-user client is attached unless the operator accepts that loss
         * explicitly.  Checked before the quiesce: a refused reload touches nothing. */
        /* The backend reports state_handover=1 when its live Session can be suspended and
         * a resuming build re-adopts the guest-programmed device state (PGDevice
         * suspend/resume port, DSGP v2 blob; a refusing new build rolls back to the old
         * one with the same state), and handover_flush=1 once that suspend also writes
         * every GPU-written resource back to its guest backing (reference finishSuspend
         * flushResources).  Only the full hand-over makes a plain transparent reload
         * (no --reset) safe under an attached guest.  A hand-over without the flush may
         * lose GPU-private contents written since the guest's last synchronize: it needs
         * --allow-unflushed (or --allow-guest-gpu-loss, which accepts more). */
        /* D-L165-RECOVERY-FLAG (coordinator GO 2026-12-20, option A): a backend that reports device_available=0 in
         * its structured tokens (uniq-vgpu: a reset refused or a reload failed after its Session stopped serving;
         * guest MMIO refused, a guest reset -1 EIO) holds no guest-programmed state any more, and its next reload
         * creates the successor fresh, as by --reset (uniq-vgpu's recovery rule).  That reload is a recovery: it
         * loses nothing the guard below protects, so under an attached guest it needs no --allow-guest-gpu-loss
         * (qdevctl's automatic rollback after a failed reload reissues the failed reload's flags).  The vCPU-stop
         * requirement below is unchanged.  Fail closed: no report, no token, any value other than 0, a duplicate, or
         * the token anywhere outside the structured prefix (in the path or the quoted free text): not a recovery, the
         * admission as before.  The reply says "(recovery)".
         * r2: the hand-over fields are read the same way (exactly one state_handover=1 / handover_flush=1 in the
         * prefix); a strstr over the whole report took a word of the path or the quoted text, or one of two fields. */
        /* D-REPORT-DEVLOST-BLIND (lane L176 U1b; the 2026-12-22 VM103 incident): a backend whose live Session's
         * native device is lost (uniq-vgpu: device_lost=1, QMetal's loss latch from query_identity) cannot close
         * that Session unless its library reports lost_device_close=1 (the Session's close drains every pending job,
         * fence and stamp of a lost device): the old Session's stop waits for work the lost device never completes.
         * On 12-22 such a reload stopped the guest's vCPUs over QMP and deadlocked in that stop, the guest left
         * paused.  Every reload of such a device (plain, --reset, either --allow-*, --vm-paused, attached or not)
         * stops the old Session, so each is refused here, before the QMP stop, and never reaches the plugin.  The
         * structured prefix only (plugin_report_field); fail closed: a duplicate device_lost counts as lost, and
         * only exactly one lost_device_close=1 admits.  device_lost=0, =?, or no token (a backend without the
         * identity table) is admitted as before. */
        bool handover = false, handover_flush = false, recovery = false, native_lost = false;
        if (abi >= 4 && v2.backend_report) {
            char rep[BACKEND_REPORT_MAX];
            if (v2.backend_report(priv, rep, sizeof(rep))) {
                const char *lv;
                size_t llen;
                const unsigned nl = plugin_report_field(rep, "device_lost", &lv, &llen);
                native_lost = (nl > 1 || (nl == 1 && llen == 1 && *lv == '1')) &&
                              !plugin_report_field_is(rep, "lost_device_close", "1");
                recovery = plugin_report_field_is(rep, "device_available", "0");
                if (attached && !(flags & QDP_RELOAD_RESET)) {
                    handover = plugin_report_field_is(rep, "state_handover", "1");
                    handover_flush = handover && plugin_report_field_is(rep, "handover_flush", "1");
                }
            }
        }
        /* Mode B of the lane L176 device-loss stand plan (coordinator 2026-12-22): QDEV_RELOAD_ADMIT_LOST=1 (exactly)
         * in qdev-host's environment admits such a reload anyway, for the stop diagnostic whose subject is the old
         * Session's stop on a lost device (its QMU_STOP_STAGE / PVG_STOP_STAGE lines name where it waits).  The rest
         * of the admission is unchanged; a WARN line names the override.  Never set outside that run. */
        if (native_lost) {
            const char *admit = getenv("QDEV_RELOAD_ADMIT_LOST");
            if (admit && strcmp(admit, "1") == 0) {
                LOG("reload %s: WARN QDEV_RELOAD_ADMIT_LOST=1 admits the reload of a lost native device "
                    "(device_lost=1, no lost_device_close=1) for a stop diagnostic: the old Session's stop may hang%s",
                    arg, attached ? " with the guest's vCPUs stopped" : "");
                native_lost = false;
            }
        }
        if (native_lost) {
            LOG("reload %s refused: the backend's native device is lost (device_lost=1) and its library cannot close "
                "a Session after a device loss (no lost_device_close=1): the old Session's stop would hang%s; nothing "
                "stopped, nothing reloaded", arg, attached ? " with the guest's vCPUs stopped" : "");
            ctl_reply(c, "err reload refused: the backend's native device is lost (device_lost=1) and its library "
                      "cannot close a Session after a device loss (no lost_device_close=1): the reload would hang in "
                      "the old Session's stop%s; restart the device instead", attached ? " with the guest paused" : "");
            return;
        }
        if (attached && handover && !handover_flush && !allow_unflushed && !allow_gpu_loss) {
            LOG("reload %s refused: a vfio-user client (guest) is attached and the backend hands the "
                "device state over without flushing GPU-written resources (GPU-private contents written "
                "since the guest's last synchronize may be lost); --allow-unflushed overrides", arg);
            ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached; the backend state "
                      "hand-over does not flush GPU-written resources yet (GPU-private contents written "
                      "since the last guest synchronize may be lost); add --allow-unflushed to accept that");
            return;
        }
        if (attached && !allow_gpu_loss && !handover && !recovery) {
            LOG("reload %s refused: a vfio-user client (guest) is attached and an in-process reload "
                "leaves the guest GPU uninitialized (RELOAD-LIVE-REINIT); --allow-guest-gpu-loss overrides", arg);
            ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached; an in-process reload "
                      "leaves the guest GPU uninitialized (RELOAD-LIVE-REINIT); add --allow-guest-gpu-loss to override");
            return;
        }
        if (attached && handover)
            LOG("reload %s under an attached guest: backend state hand-over (suspend/resume)%s", arg,
                handover_flush ? "" : ", UNFLUSHED (--allow-unflushed/--allow-guest-gpu-loss given)");
        if (attached && recovery)
            LOG("reload %s under an attached guest: recovery of an unavailable device (the backend reports "
                "device_available=0: the guest GPU state was lost when it became unavailable; the backend creates its "
                "successor fresh, as by --reset)", arg);
        else if (attached && !handover) LOG("reload %s under an attached guest: --allow-guest-gpu-loss given", arg);
        if (reload_job) { ctl_reply(c, "err reload busy: another reload is in progress"); return; }
        /* The guest's MMIO must never wait for the reload (see reload_job_t): stop its vCPUs first. */
        if (attached && !vm_paused) {
            if (!opt.vm_qmp) {
                LOG("reload %s refused: a vfio-user client (guest) is attached and its vCPUs are running: its MMIO "
                    "would wait for the whole reload (stock vfio-user gives up after 5 s and the guest reads all-ones); "
                    "start qdev-host with --vm-qmp or stop the VM and add --vm-paused", arg);
                ctl_reply(c, "err reload refused: a vfio-user client (guest) is attached and its vCPUs are running "
                          "(its MMIO would wait for the whole reload); start qdev-host with --vm-qmp PATH, or stop the "
                          "VM and add --vm-paused");
                return;
            }
            reload_job_start(c, arg, flags, recovery);
            return;
        }
        if (recovery && !attached)
            LOG("reload %s: recovery of an unavailable device (the backend reports device_available=0)", arg);
        int r = reload_run(arg, flags);
        char panel_note[384];
        panel_reoffer_after_reload(r, panel_note, sizeof(panel_note));
        reload_reply(c, r, arg, flags, recovery, panel_note);
    } else if (!strcmp(line, "backend")) {
        /* Backend health/identity report for the reload health-gate (v4).  L93: the whole report (uniq-vgpu's
         * exceeds 512 bytes with a long path or reload error, and its intx_* tokens come last). */
        char buf[BACKEND_REPORT_MAX];
        if (abi >= 4 && v2.backend_report && v2.backend_report(priv, buf, sizeof(buf)))
            ctl_reply(c, "ok %s", buf);
        else
            ctl_reply(c, "err backend report unsupported by plugin");
    } else if (!strncmp(line, "panel", 5) && (line[5] == ' ' || line[5] == 0)) {
        /* PANEL-HANDOVER-01: "panel take" -> "ok taken WxH@Hz" | "err REASON" ("panel take notify": "accepted" first
         * once the take began, then that line; "err clean: REASON" when proven, R2); "panel release" -> "ok released";
         * "panel status" -> "owner" | "standby" (R7: while the owner's master may be going, first one interim
         * PANEL_STATUS_WAITING line at once, the final line after the transition; panel-owner.h) */
        char *arg = g_strstrip(line + 5), why[400];
        uint32_t w = 0, h = 0, hz = 0;
        if (!kms && kms_probe_why[0]) { ctl_reply(c, "err no kms output: probe failed: %s", kms_probe_why); return; }
        if (!kms) { ctl_reply(c, "err no kms output (no --kms)"); return; }
        /* L124 QDEVHOST-PANEL-BAR0-01: take, release and lease whose DRM side may wait in the kernel run as a
         * transition (kx_begin): the reply comes when it ended, this loop serves the guest meanwhile; status answers at
         * once (while a take is under way: standby; a release or lease: owner; R6: an owner's take: owner) - R7: but
         * waits for the outcome once the owner's master may be going (kx.owner_changing); a second transition
         * meanwhile: err busy.
         * A take by the owner and a release by a standby sink issue no DRM call: answered here as before. */
        bool transition = !strcmp(arg, "take") || !strcmp(arg, "take notify") || !strcmp(arg, "release") ||
                          (!strncmp(arg, "lease", 5) && (arg[5] == ' ' || arg[5] == 0));
        const bool status_waits = !strcmp(arg, "status") && kx_status_waits();
        const bool waits_kx = kx.kind == KX_SCANOUT || kx.kind == KX_LEASE_OFF || kx.kind == KX_REOFFER ||
                              kx.kind == KX_PROBE ||                         /* L124: the card's open too */
                              (kx.start_chain && kx.kind != KX_START);       /* R8: and the start chain's gap */
        if ((transition && waits_kx) || status_waits) {
            /* L118 D-KMS-OWNER-FRAME-IOCTLS: the guest's scanout change is being presented: this request waits for it
             * (its line queued again; kx_done resumes this client).  L124 R4: as for an orphan's owed lease off.
             * D-PANEL-REOFFER: and for a re-offer under way (the ring's take first; this one's after it).
             * Take-present R7 (audit HOLD 20261208T135224Z): "panel status" while the owner's transition may be
             * dropping master (kx.owner_changing) waits the same way, for the completed state - never the origin
             * snapshot, never the sink the thread works on */
            if (status_waits) {
                LOG("control: panel status waits for the %s under way: the panel's master may be going",
                    kx_name(kx.kind));
                /* L124 review F1 (coordinator 2026-12-08): the wait is signalled at once with the interim line
                 * (panel-owner.h PANEL_STATUS_WAITING): a status reader reads on to the final line, and panel_resolve
                 * tells this live instance from a deaf socket (skipped, PH-48) */
                ctl_reply(c, PANEL_STATUS_WAITING "a panel %s is under way: the panel's master may be going",
                          kx_name(kx.kind));
            }
            g_autofree char *again = g_strdup_printf("panel %s\n", arg);
            g_string_prepend(c->in, again);
            c->busy = true;
            if (!kx.waiters) kx.waiters = g_ptr_array_new();
            g_ptr_array_add(kx.waiters, c);
            return;
        }
        if (transition && kx.kind) { ctl_reply(c, "err busy: a panel %s is under way", kx_name(kx.kind)); return; }
        if (!strcmp(arg, "status"))
            /* R6 (audit HOLD 20261208T132555Z finding 1): a held take answers its origin, snapshot on this loop at
             * kx_begin (an owner-origin take: owner; from standby, and the start: standby); never the sink the thread
             * works on.  R7: only until the owner's master may go (kx_status_waits above: then it waits).  L124
             * D-KMS-OPEN-BEFORE-VFU: the card's open (KX_PROBE) is a standby sink's: standby */
            ctl_reply(c, "%s", kx.held ? ((kx.kind == KX_TAKE && !kx.owner_origin) || kx.kind == KX_START ||
                                          kx.kind == KX_PROBE ? "standby" : "owner")
                                       : kms_is_owner(kms) ? "owner" : "standby");
        else if (!strcmp(arg, "release")) {
            if (kms_is_owner(kms)) { kx_begin(KX_RELEASE, c); return; }
            if (panel_release(why, sizeof(why)) < 0) ctl_reply(c, "err %s", why);
            else ctl_reply(c, "ok released");
        } else if (!strcmp(arg, "take") || !strcmp(arg, "take notify")) {
            /* L124 PANEL-FAILOVER-01 R2: "take notify" answers "accepted" as soon as its take has begun (its thread
             * started, or the owner's own check below), then the take's terminal line ("err clean:" when proven,
             * panel_take_clean).  A first "err" means this request did not begin; busy can name an existing take or
             * hand-back that is still in progress. */
            bool notify = arg[4] != 0;
            /* L118 residual part 1: an owner with no mode set presents too (its mode set): on the take's thread */
            const bool was_owner = kms_is_owner(kms);
            if (!was_owner || !kms_mode(kms, &w, &h, &hz)) {
                if (output_open(&out.panel)) {     /* L178: the guest's current frame; what is there now is presented */
                    output_ask();
                    if (kx.kind) { ctl_reply(c, "err busy: a panel %s is under way", kx_name(kx.kind)); return; }
                }
                /* R6 (audit HOLD 20261208T132555Z finding 2): the owner's take is accepted before its attempt, as the
                 * owner's own check always was: its thread failing is then a terminal naming the panel held */
                if (notify && was_owner) ctl_reply(c, "accepted");
                kx_begin(KX_TAKE, c);
                if (kx.kind == KX_TAKE) {          /* its thread runs; kx_done replies later, on this loop */
                    kx.notify = notify;
                    if (notify && !was_owner) ctl_reply(c, "accepted");
                }
                return;
            }
            if (notify) ctl_reply(c, "accepted");
            if (panel_take(true, 0, why, sizeof(why), &w, &h, &hz) < 0)   /* own bound */
                panel_take_err_reply(c, notify && panel_take_clean(), why);
            else ctl_reply(c, "ok taken %ux%u@%u", w, h, hz);
        } else if (!strncmp(arg, "lease", 5) && (arg[5] == ' ' || arg[5] == 0)) {
            /* L118 U5 PANEL-LEASE-01: another connector of the panel's card for this VM's display process */
            const char *name = g_strstrip(arg + 5);
            if (!*name) ctl_reply(c, "err usage: panel lease CONNECTOR");
            else if (!kms_is_owner(kms)) lease_reply(c, -EPERM, name, NULL);
            else if (strlen(name) >= sizeof(kx.lease_name)) lease_reply(c, -ENOENT, name, NULL);   /* no such name */
            else {
                snprintf(kx.lease_name, sizeof(kx.lease_name), "%s", name);
                memset(&kx.li, 0, sizeof(kx.li));
                kx_begin(KX_LEASE, c);
            }
        } else ctl_reply(c, "err usage: panel take [notify] | panel release | panel status | panel lease CONNECTOR");
    } else if (!strncmp(line, "display-reconnect", 17) && (line[17] == ' ' || line[17] == 0)) {
        /* L130 PANEL-MODES-01: the --kms panel's list to the primary display again (panel_modes_offer) */
        if (*g_strstrip(line + 17)) { ctl_reply(c, "err usage: display-reconnect"); return; }
        if (reload_job) { ctl_reply(c, "err busy: a reload is in progress"); return; }   /* as swap: the plugin is quiesced */
        char out[320];
        (void)panel_modes_offer("display-reconnect", out, sizeof(out));
        ctl_reply(c, "%s", out);
    } else if (!strncmp(line, "display", 7) && (line[7] == ' ' || line[7] == 0)) {
        /* L118 U6a DISP-SLOTS-01: a guest display slot, from this VM's per-connector display process (U4) */
        static display_verb_t v;                   /* 128 modes: off the main loop's stack */
        const char *why = NULL;
        char out[128];
        if (display_verb_parse(line + 7, &v, &why) < 0) {
            ctl_reply(c, "err usage: " DISPLAY_VERB_USAGE " (%s)", why);
            return;
        }
        /* D-L165-SLOT-REPLAY-REFUSED-HOST-STATE: the kept-attach outcome the plugin's report names for this slot
         * (slot<k>_kept= in the structured prefix, plugin_report_field): its count, *val / *vlen the value */
        char rep[BACKEND_REPORT_MAX], key[24];
        const char *kv = NULL;
        size_t kvlen = 0;
        snprintf(key, sizeof(key), "slot%u_kept", v.slot);
        if (v.status) {
            /* read-only: no plugin operation and no log record (disp-follow asks at every pass while kept) */
            if (abi < 5 || !v2.backend_report || !v2.backend_report(priv, rep, sizeof(rep))) {
                ctl_reply(c, "err unsupported");
                return;
            }
            if (v.slot == 0) { ctl_reply(c, "err no-slot"); return; }
            const unsigned n = plugin_report_field(rep, key, &kv, &kvlen);
            const char *word = n == 0 ? "none" : n == 1 ? display_verb_status_word(kv, kvlen) : NULL;
            if (!word) ctl_reply(c, "err status: the plugin's report names %s %s", key, n > 1 ? "more than once" :
                                 "with an unknown value");
            else ctl_reply(c, "ok status %u %s", v.slot, word);
            return;
        }
        int (*attach_op)(void *, uint32_t, const qdp_display_attach *) = abi >= 5 ? ops->display_attach : NULL;
        int (*detach_op)(void *, uint32_t) = abi >= 5 ? ops->display_detach : NULL;
        int r = v.attach ? (attach_op ? attach_op(priv, v.slot, &v.a) : -ENOTSUP)
                         : (detach_op ? detach_op(priv, v.slot) : -ENOTSUP);
        display_verb_reply(&v, r, out, sizeof(out));
        /* an attach the plugin kept while its device is stopped (its report: slot<k>_kept=pending): "ok kept", so that
         * the display process follows the outcome ("display <k> status") instead of taking it as attached */
        if (v.attach && r == 0 && v.slot > 0 && v2.backend_report && v2.backend_report(priv, rep, sizeof(rep)) &&
            plugin_report_field(rep, key, &kv, &kvlen) == 1 && kvlen == 7 && !memcmp(kv, "pending", 7))
            display_verb_kept_reply(&v, out, sizeof(out));
        if (v.attach)
            LOG("display %u attach: %u mode(s), first %ux%u@%.3f, %ux%u mm, serial %s%u, name '%s': %s", v.slot,
                v.a.nmodes, v.modes[0].width, v.modes[0].height, v.modes[0].refresh_hz, v.a.width_mm, v.a.height_mm,
                v.a.has_serial ? "" : "none ", v.a.serial, v.a.name, out);
        else
            LOG("display %u detach: %s", v.slot, out);
        if (r == -ENOTSUP && abi < 5) ctl_reply(c, "%s (plugin ABI %u)", out, abi);
        else ctl_reply(c, "%s", out);
    } else {
        ctl_reply(c, "err unknown command (screendump FILE | frame | stats | uiinfo W H [WMM HMM] | "
                  "abi | swap ARG | reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused] | backend | "
                  "panel take|release|status|lease CONNECTOR | display K attach ...|detach|status | display-reconnect)");
    }
}
static void ctl_process(ctl_t *c)
{
    char *nl;
    while (!c->shot && !c->busy && (nl = memchr(c->in->str, '\n', c->in->len))) {
        size_t len = nl - c->in->str;
        g_autofree char *line = g_strndup(c->in->str, len);
        g_string_erase(c->in, 0, len + 1);
        ctl_command(c, g_strstrip(line));
    }
}
static void reload_job_forget_ctl(ctl_t *c);
static void ctl_free(ctl_t *c)
{
    reload_job_forget_ctl(c);
    kx_forget_ctl(c);
    if (c->shot_job) c->shot_job->client = NULL;
    if (c->watch) g_source_remove(c->watch);
    if (c->shot_timer) g_source_remove(c->shot_timer);
    close(c->fd); g_string_free(c->in, TRUE); g_free(c->shot);
    g_ptr_array_remove(ctls, c); g_free(c);
}
static gboolean ctl_read(gint fd, GIOCondition cond, gpointer data)
{
    ctl_t *c = data; char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return G_SOURCE_CONTINUE;
    if (n == 0 && (c->shot || c->busy)) { c->eof = true; c->watch = 0; return G_SOURCE_REMOVE; }   /* reply still owed */
    if (n <= 0 || c->in->len + n > 65536) { DBG("control client gone"); c->watch = 0; ctl_free(c); return G_SOURCE_REMOVE; }
    g_string_append_len(c->in, buf, n);
    ctl_process(c);
    return G_SOURCE_CONTINUE;
}
static gboolean ctl_accept(gint fd, GIOCondition cond, gpointer data)
{
    int cfd = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
    if (cfd < 0) { if (errno != EAGAIN && errno != EINTR) LOG("control accept: %s", strerror(errno)); return G_SOURCE_CONTINUE; }
    ctl_t *c = g_new0(ctl_t, 1);
    c->fd = cfd; c->in = g_string_new(NULL);
    c->watch = g_unix_fd_add(cfd, G_IO_IN | G_IO_HUP | G_IO_ERR, ctl_read, c);
    g_ptr_array_add(ctls, c);
    DBG("control client connected");
    return G_SOURCE_CONTINUE;
}
static void setup_control(void)
{
    if (!opt.control) return;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (strlen(opt.control) >= sizeof(a.sun_path)) { LOG("--control path too long"); host_log_exit(1); }
    strcpy(a.sun_path, opt.control);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(opt.control);
    if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 8) < 0) {
        LOG("control socket %s: %s", opt.control, strerror(errno)); host_log_exit(1);
    }
    ctls = g_ptr_array_new();
    g_unix_fd_add(fd, G_IO_IN, ctl_accept, NULL);
    LOG("control socket %s", opt.control);
}

/* ------------------------------------------------------ Display1 listener */
typedef struct {
    GDBusConnection *conn;
    QemuDBusDisplay1Listener *proxy;
    QemuDBusDisplay1ListenerUnixMap *map_proxy;
    bool can_map;     /* listener implements org.qemu.Display1.Listener.Unix.Map */
    bool mapped;      /* ScanoutMap of the current scanout succeeded */
    bool scanout_sent;
    output_req_t req;    /* L178: port 0's: the first picture it waits for */
    slot_disp_t *slot;   /* L118 U6b-1: the guest display slot it listens to; NULL: port 0 (disp) */
    char tag[16];        /* log prefix: "slot K " or "" (port 0) */
    /* L118 U6b-1 R4: nothing on this main loop (it serves the guest's BAR0) waits for a slot's listener: its
     * connection is set up asynchronously, its Scanout / ScanoutMap go out asynchronously, one in flight (busy); a newer
     * scanout meanwhile is owed and the newest is sent when that call completes, damage likewise as a union.  refs:
     * one for the slot's list (listed), one for each call or setup step in flight, one for the custody subscription;
     * gone: its connection closed, completions only drop their reference.  D-PORT0-SYNC-SCANOUTMAP (L118): port 0's
     * listeners the same (a PVE web console's QSM attaches there): nothing waits for them either; port 0 has no
     * SlotCustody1 receiver, its listeners are plain ones (map_held: disp_take_frame / disp_tick wait for the reply) */
    unsigned refs;
    bool listed, gone, busy, call_map, owe_scanout, owe_update;
    /* R5 (ruling 20261208T053729Z finding 1): a slot listener's Disable is in flight like a ScanoutMap (call_disable);
     * map_held: it may still read one of the slot's buffers (a ScanoutMap was sent, no inline Scanout or Disable
     * answered since): while it has a re-pointing call in flight that buffer is its own, the slot fetches nothing */
    bool call_disable, map_held;
    int ux0, uy0, ux1, uy1;
    uint32_t sent_w, sent_h;
    GCancellable *cancel;
    /* org.uniqvgpu.SlotCustody1 (a zero-copy receiver): it keeps each scanout it was sent, generation = the ScanoutMap
     * and Disable calls sent on this connection, until it sends FetchReady(generation) from its terminal (its flip
     * completed, its output off acknowledged); until then its slot fetches no new frame (the producer keeps only the
     * last two fetched buffers unwritten, QDP_F_SCANOUT_RETAIN2).  R5 (finding 2): its connection closing is no
     * terminal (descriptors and mappings it received outlive the socket): only an output acknowledged off is,
     * gen_off == gen_sent: FetchReady of a Disable's generation (gen_disable), or its Off(generation) signal (its own
     * output off acknowledged, e.g. before an orderly close).  Closed otherwise: an orphan, the slot's frames stay owed
     * (named debt D-U6B-ORPHAN-TERMINAL) */
    bool custody;
    guint custody_sub;
    uint32_t gen_sent, gen_released, gen_disable, gen_off;
    /* L118 D-U6B-ORDERLY-CUSTODY-RACE (ruling 20261208T121107Z lines 27-32): its Off came - final for this connection.
     * The receiver (disp-frames.c off_close) emits Off(g) only after its exports on that connection are gone, g = the
     * generations it handled; a call queued after that is answered with an error, never handled (GLib 2.84.4
     * gdbusconnection.c call_in_idle_cb, has_object_been_unregistered).  So nothing it was sent is shown any more: every
     * generation sent is terminated (gen_off = gen_released = gen_sent), nothing more is sent to it, and it holds no
     * slot buffer (its close follows) */
    bool retiring;
    /* L124 D-U6B-ORPHAN-TERMINAL: the listener's process (peer_pidfd, a pidfd of the listener socket's peer, -1: none
     * known) - its exit is a terminal its close is not.  Linux (v6.18): do_exit closes the process's files before
     * exit_notify (exit_files; the last thread's fput runs in its own exit_task_work), the DRM file's release removes
     * every fb of the file and disables the planes scanning one by a blocking commit (drm_file_free -> drm_fb_release
     * -> atomic_remove_fb), and a pidfd is readable only once the leader is a zombie with no thread left (pidfd_poll).
     * So once it has exited, nothing it was sent is scanned or read any more - provided its DRM file had no reference
     * but its fd table: so the terminal also waits until no lease this instance granted to that process (or to one
     * not known) is held (kms-sink.h kms_lease_held 0: R4, not merely unlisted - the fb removal may have failed - but
     * its CRTC off acknowledged and the record dropped, the off put on the KX thread; bounded, PEER_LEASE_BOUND_MS: a
     * refused, unobservable or timed-out off keeps the orphan).  orphan:
     * it closed while its output was not acknowledged off (counted in custody_orphans); peer_watch: its pidfd watched
     * since then; exit_ms / lease_timer: its exit seen, its leases checked again until the bound */
    int peer_pidfd;
    pid_t peer_pid;
    bool orphan;
    guint peer_watch, lease_timer;
    double exit_ms;
} listener_t;
static void slot_take_frame(slot_disp_t *sd);

/* what a listener shows: port 0's scanout (disp) or its slot's */
static const qdp_scanout *listener_cur(const listener_t *l) { return l->slot ? &l->slot->cur : &disp.cur; }
static const uint8_t *listener_pix(const listener_t *l) { return l->slot ? l->slot->pix : disp.pix; }
static GPtrArray *listener_list(const listener_t *l) { return l->slot ? l->slot->listeners : listeners; }

static void listener_free(listener_t *l)
{
    if (l->peer_pidfd >= 0) close(l->peer_pidfd);
    if (l->conn) g_signal_handlers_disconnect_by_data(l->conn, l);
    g_clear_object(&l->map_proxy);
    g_clear_object(&l->proxy);
    g_clear_object(&l->conn);
    g_clear_object(&l->cancel);
    g_free(l);
}
static void listener_unref(listener_t *l)
{
    if (--l->refs == 0) listener_free(l);
}
static void listener_unref_cb(gpointer data) { listener_unref(data); }

/* L118 U6b-1 R4: a custody listener of the slot has not released the scanout it was sent (or one closed while its output
 * was not acknowledged off: no terminal can come any more).  R5: or a listener that may still read one of the slot's
 * buffers has a re-pointing ScanoutMap, inline Scanout or Disable in flight (the buffer is its own until the reply) */
static bool slot_custody_held(const slot_disp_t *sd)
{
    if (sd->custody_orphans) return true;
    for (guint i = 0; i < sd->listeners->len; i++) {
        const listener_t *l = g_ptr_array_index(sd->listeners, i);
        if (l->retiring) continue;     /* its Off: it shows and reads nothing of the slot any more */
        if (l->custody && l->gen_released != l->gen_sent) return true;
        if (l->busy && l->map_held) return true;
    }
    return false;
}
/* D-PORT0-SYNC-SCANOUTMAP (L118): a port 0 listener that may still read one of port 0's buffers has a re-pointing
 * ScanoutMap, inline Scanout or Disable in flight: the buffer is its own until the reply (U6b-1 R5's plain-listener
 * rule), so port 0 fetches nothing meanwhile (disp_take_frame, disp_tick); its reply or close fetches */
static bool port0_listener_held(void)
{
    for (guint i = 0; listeners && i < listeners->len; i++) {
        const listener_t *l = g_ptr_array_index(listeners, i);
        if (l->busy && l->map_held) return true;
    }
    return false;
}
/* a release, a reply, or a listener gone: the frames that waited are fetched now */
static void slot_custody_changed(slot_disp_t *sd)
{
    if (!slot_custody_held(sd)) slot_take_frame(sd);
}

/* L124 D-U6B-ORPHAN-TERMINAL: an orphan's process has exited (its pidfd readable): its exit is the terminal its close
 * was not (listener_t peer_pidfd); the slot's frames are fetched again once nothing else holds them */
#define PEER_LEASE_RETRY_MS 16             /* an exited listener's leases still held: checked again this often */
#define PEER_LEASE_BOUND_MS 1000           /* ... until this long after its exit was seen */
#define PEER_LEASE_OFF_RETRY_MS 100        /* R4: an owed lease off begun (KX_LEASE_OFF) at most this often */
/* every lease this instance granted to the listener's process - or to a process not known (pid -1, R4 finding 2) - no
 * longer held (kms_lease_held 0: its record dropped once its CRTC off was acknowledged): 0; else, *lessee one not:
 * KMS_LEASE_OFF_OWED if any owes its off (R4 finding 1), else KMS_LEASE_LISTED, -EBUSY (R5: not observable now, the
 * sink held by a transition's thread; nothing queried) or -errno (the query refused).  R5 (QMAC 20261208T151949Z
 * finding 2): a grant is its record's (lessee, gen) - a later lease with a reused id is another record */
static int listener_leases_held(const listener_t *l, uint32_t *lessee)
{
    int held = 0;
    for (guint i = 0; lease_grants && i < lease_grants->len; i++) {
        const lease_grant_t *g = &g_array_index(lease_grants, lease_grant_t, i);
        if (g->pid > 0 && g->pid != l->peer_pid) continue;
        if (kx.held) { *lessee = g->lessee; return -EBUSY; }   /* asked again at the next check */
        int r = kms_lease_held(kms, g->lessee, g->gen);
        if (r && (!held || r == KMS_LEASE_OFF_OWED)) { held = r; *lessee = g->lessee; }
    }
    return held;
}
/* R4 (QMAC 20261208T144226Z finding 1): an owed off is put on the transition thread (a SETCRTC may wait in the
 * kernel), never on this loop: only while no transition runs and this instance holds master, at most every
 * PEER_LEASE_OFF_RETRY_MS; its result is read at the next check (a refused off keeps the record: still owed) */
static void lease_off_begin(void)
{
    static double last_ms = -1e9;
    const double now = g_get_monotonic_time() / 1000.0;
    if (kx.kind != KX_NONE || !kms_is_owner(kms) || now - last_ms < PEER_LEASE_OFF_RETRY_MS) return;
    last_ms = now;
    kx_begin(KX_LEASE_OFF, NULL);
}
static gboolean listener_lease_check(gpointer data);
/* the release, once its process exited and nothing of its leases is held: L124 D-U6B-ORPHAN-TERMINAL (listener_t).
 * R4: a lease whose CRTC off is owed is held until that off is acknowledged (KX_LEASE_OFF); a refused, unobservable
 * or still-owed off at the bound keeps the orphan */
static bool listener_exit_terminal(listener_t *l)
{
    uint32_t lessee = 0;
    const int r = listener_leases_held(l, &lessee);
    const double waited = g_get_monotonic_time() / 1000.0 - l->exit_ms;
    if (r == KMS_LEASE_OFF_OWED && waited < PEER_LEASE_BOUND_MS) lease_off_begin();
    if (r && waited < PEER_LEASE_BOUND_MS) return false;
    l->orphan = false;
    if (r) {                           /* bounded: the orphan stays counted, as before this terminal existed */
        if (r == KMS_LEASE_OFF_OWED)
            LOG("slot %u: the custody listener's process (pid %d) exited, the off of lease %u's CRTC not acknowledged "
                "after %.0f ms: the slot's frames stay owed", l->slot->port, (int)l->peer_pid, lessee, waited);
        else if (r > 0)
            LOG("slot %u: the custody listener's process (pid %d) exited, lease %u still held after %.0f ms: the slot's "
                "frames stay owed", l->slot->port, (int)l->peer_pid, lessee, waited);
        else
            LOG("slot %u: the custody listener's process (pid %d) exited, lease %u not observable (%s) after %.0f ms: the "
                "slot's frames stay owed", l->slot->port, (int)l->peer_pid, lessee, strerror(-r), waited);
        return true;
    }
    l->slot->custody_orphans--;
    LOG("slot %u: the custody listener's process (pid %d) exited: its terminal (scanout %u sent, %u released; no lease "
        "granted to it or to a process not known held or owing its off, after %.0f ms)", l->slot->port, (int)l->peer_pid, l->gen_sent, l->gen_released, waited);
    slot_custody_changed(l->slot);
    return true;
}
static gboolean listener_lease_check(gpointer data)
{
    listener_t *l = data;
    if (!listener_exit_terminal(l)) return G_SOURCE_CONTINUE;
    l->lease_timer = 0;
    listener_unref(l);
    return G_SOURCE_REMOVE;
}
static gboolean listener_peer_exit(gint fd, GIOCondition cond, gpointer data)
{
    (void)fd; (void)cond;
    listener_t *l = data;
    l->peer_watch = 0;
    if (l->orphan) {
        l->exit_ms = g_get_monotonic_time() / 1000.0;
        if (!listener_exit_terminal(l)) {
            l->refs++;                 /* the timer's */
            l->lease_timer = g_timeout_add(PEER_LEASE_RETRY_MS, listener_lease_check, l);
        }
    }
    listener_unref(l);
    return G_SOURCE_REMOVE;
}
/* L124 D-U6B-ORPHAN-TERMINAL: a pidfd of the process that made the listener socket fd (SO_PEERPIDFD: for a socketpair,
 * its creator, a thread-group pidfd), only if that is the process that registered it over conn (SO_PEERCRED of both);
 * -1 otherwise (logged): then no exit is its terminal, its orphan stays until restart, as before */
static int listener_peer_pidfd(int fd, GDBusConnection *conn, uint32_t port, pid_t *pid)
{
    struct ucred lc, rc;
    socklen_t ll = sizeof(lc), rl = sizeof(rc);
    GIOStream *st = conn ? g_dbus_connection_get_stream(conn) : NULL;
    GSocket *rs = st && G_IS_SOCKET_CONNECTION(st) ? g_socket_connection_get_socket(G_SOCKET_CONNECTION(st)) : NULL;
    const char *why = NULL;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &lc, &ll) < 0 || lc.pid <= 0) why = "no peer credentials";
    else if (!rs || getsockopt(g_socket_get_fd(rs), SOL_SOCKET, SO_PEERCRED, &rc, &rl) < 0) why = "no registrant";
    else if (rc.pid != lc.pid) why = "made by another process than the one registering it";
    int pfd = -1;
    socklen_t pl = sizeof(pfd);
    if (!why && (getsockopt(fd, SOL_SOCKET, SO_PEERPIDFD, &pfd, &pl) < 0 || pfd < 0)) { why = strerror(errno); pfd = -1; }
    if (why) {
        LOG("slot %u: the listener's process is not known (%s): a close not acknowledged off would be released only "
            "by a restart", port, why);
        return -1;
    }
    *pid = lc.pid;
    return pfd;
}

static void listener_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    listener_t *l = data;
    if (l->gone) return;
    l->gone = true;
    if (l->cancel) g_cancellable_cancel(l->cancel);
    if (l->custody_sub) { g_dbus_connection_signal_unsubscribe(l->conn, l->custody_sub); l->custody_sub = 0; }
    if (!l->listed) return;            /* still being set up: its setup step drops the last reference */
    if (l->slot) LOG("slot %u listener gone", l->slot->port);
    else LOG("listener gone");
    g_ptr_array_remove(listener_list(l), l);
    l->listed = false;
    if (l->slot && l->custody && l->gen_off != l->gen_sent) {
        /* R5: whichever end closed it, what it was sent may still be mapped and scanned (descriptors outlive the
         * socket): no release can come over it any more, the slot's frames stay owed - L124 D-U6B-ORPHAN-TERMINAL:
         * until its process has exited (listener_peer_exit) */
        l->slot->custody_orphans++;
        l->orphan = true;
        LOG("slot %u: a custody listener's connection closed %s while its output was not acknowledged off (scanout %u "
            "sent, %u released): the slot's frames stay owed%s", l->slot->port, remote ? "by it" : "here", l->gen_sent,
            l->gen_released, l->peer_pidfd >= 0 ? " until its process exits" : " (its process unknown: until restart)");
        if (l->peer_pidfd >= 0) {
            l->refs++;                 /* the watch's */
            l->peer_watch = g_unix_fd_add(l->peer_pidfd, G_IO_IN, listener_peer_exit, l);
        }
    }
    if (l->slot) slot_custody_changed(l->slot);
    else disp_take_frame();            /* D-PORT0-SYNC-SCANOUTMAP: port 0's frames may have waited for it */
    listener_unref(l);
}

static GVariant *packed_rect(const qdp_scanout *s, const uint8_t *pix, int x, int y, int w, int h)
{
    size_t len = (size_t)w * 4 * h;
    uint8_t *buf = g_malloc(len);
    for (int r = 0; r < h; r++)
        memcpy(buf + (size_t)r * w * 4, pix + (size_t)(y + r) * s->stride + (size_t)x * 4, (size_t)w * 4);
    return g_variant_new_from_data(G_VARIANT_TYPE("ay"), buf, len, TRUE, g_free, buf);
}

/* ---- L118 U6b-1 R4: a slot's listener, served without waiting (D-PORT0-SYNC-SCANOUTMAP: port 0's too) */
static void listener_send_update(listener_t *l, int x, int y, int w, int h);
static void listener_cursor_initial(listener_t *l);
static void slot_listener_send(listener_t *l);
static void slot_listener_done(GObject *src, GAsyncResult *res, gpointer data)
{
    listener_t *l = data;
    g_autoptr(GError) err = NULL;
    const bool map = l->call_map, dis = l->call_disable;
    const bool ok = dis
        ? qemu_dbus_display1_listener_call_disable_finish(QEMU_DBUS_DISPLAY1_LISTENER(src), res, &err)
        : map
        ? qemu_dbus_display1_listener_unix_map_call_scanout_map_finish(QEMU_DBUS_DISPLAY1_LISTENER_UNIX_MAP(src), NULL,
                                                                       res, &err)
        : qemu_dbus_display1_listener_call_scanout_finish(QEMU_DBUS_DISPLAY1_LISTENER(src), res, &err);
    l->busy = l->call_disable = false;
    if (l->gone) { listener_unref(l); return; }
    if (l->retiring) {
        /* its Off came while this was in flight: a refusal (the call unhandled after its Off) or a success alike shows
         * nothing; no fallback, nothing owed is sent */
        l->owe_scanout = l->owe_update = l->map_held = false;
        slot_custody_changed(l->slot);
        listener_unref(l);
        return;
    }
    if (ok) {
        l->scanout_sent = true;
        if (map) {
            l->mapped = true;
            DBG("%sScanoutMap sent (%ux%u)", l->tag, l->sent_w, l->sent_h);
            /* the shared mapping already holds the pixels; tell the listener they are valid */
            qemu_dbus_display1_listener_unix_map_call_update_map(l->map_proxy, 0, 0, l->sent_w, l->sent_h,
                G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
        } else {
            l->map_held = false;       /* R5: inline pixels or nothing shown, answered: it reads no slot buffer now */
        }
    } else if (map) {
        /* as port 0's: the inline Scanout instead.  Not a release: a custody listener releases only by FetchReady,
         * and the buffer it may have kept stays its own until that Scanout is answered (map_held) */
        LOG("%sScanoutMap failed (%s), falling back to inline Scanout", l->tag, err->message);
        l->can_map = false;
        l->owe_scanout = true;
    } else if (l->map_held) {
        /* R5: a re-pointing Scanout / Disable refused or unanswered: the buffer it may still read is its own as long
         * as it is there; its connection is closed here (a custody listener not acknowledged off stays an orphan) */
        LOG("%s%s failed (%s): the listener may still read a scanout buffer: its connection is closed",
            l->tag, dis ? "Disable" : "Scanout", err->message);
        l->owe_scanout = l->owe_update = false;
        l->busy = true;                /* nothing more is sent to it, and the slot still waits, until "closed" */
        g_dbus_connection_close(l->conn, NULL, NULL, NULL);
    } else {
        LOG("%s%s failed: %s", l->tag, dis ? "Disable" : "Scanout", err->message);
    }
    if (l->owe_scanout) {
        l->owe_scanout = l->owe_update = false;
        slot_listener_send(l);
    } else if (l->owe_update) {
        l->owe_update = false;
        listener_send_update(l, l->ux0, l->uy0, l->ux1 - l->ux0, l->uy1 - l->uy0);
    }
    /* R5: its reply may be what the slot's (D-PORT0-SYNC-SCANOUTMAP: port 0's) frames waited for */
    if (!l->gone) { if (l->slot) slot_custody_changed(l->slot); else disp_take_frame(); }
    listener_unref(l);
}
/* the current scanout (its slot's, or port 0's) to l: Disable, ScanoutMap of its buffer, or inline Scanout; owed while
 * one is in flight */
static void slot_listener_send(listener_t *l)
{
    const qdp_scanout *s = listener_cur(l);
    if (l->retiring) return;           /* D-U6B-ORDERLY-CUSTODY-RACE: nothing is sent after its Off */
    if (output_waits(&l->req)) return; /* L178: port 0's: its first picture is the guest's current one (output_settle) */
    if (l->busy) { l->owe_scanout = true; return; }
    l->mapped = false;
    l->call_disable = false;
    if (!s->enabled) {
        /* R5: in flight like a ScanoutMap: a buffer it maps is its own until this reply */
        l->busy = l->call_disable = true;
        l->call_map = false;
        l->refs++;
        l->gen_disable = ++l->gen_sent;
        qemu_dbus_display1_listener_call_disable(l->proxy, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, l->cancel,
                                                 slot_listener_done, l);
        return;
    }
    l->sent_w = s->width; l->sent_h = s->height;
    if (l->can_map) {
        g_autoptr(GError) err = NULL;
        g_autoptr(GUnixFDList) fds = g_unix_fd_list_new();
        if (g_unix_fd_list_append(fds, s->fd, &err) < 0) {
            LOG("%sfd list: %s", l->tag, err->message);
        } else {
            l->busy = l->call_map = l->map_held = true;
            l->refs++;
            l->gen_sent++;
            qemu_dbus_display1_listener_unix_map_call_scanout_map(l->map_proxy, g_variant_new_handle(0), s->offset,
                s->width, s->height, s->stride, s->pixman_format, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, fds, l->cancel,
                slot_listener_done, l);
            return;
        }
    }
    l->busy = true;
    l->call_map = false;
    l->refs++;
    qemu_dbus_display1_listener_call_scanout(l->proxy, s->width, s->height, s->width * 4, s->pixman_format,
        packed_rect(s, listener_pix(l), 0, 0, s->width, s->height), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, l->cancel,
        slot_listener_done, l);
}
/* A custody listener's terminal for its current generation: FetchReady(generation): the scanout it was last sent is
 * released (for a Disable's generation: its output off, acknowledged); R5 Off(generation): its output off,
 * acknowledged, nothing it was sent is scanned any more (its orderly close follows) */
static void slot_custody_signal(GDBusConnection *c, const gchar *sender, const gchar *path, const gchar *iface,
                                const gchar *sig, GVariant *p, gpointer data)
{
    listener_t *l = data;
    const bool off = !g_strcmp0(sig, "Off");
    if (l->gone || !l->listed || (!off && g_strcmp0(sig, "FetchReady")) ||
        !g_variant_is_of_type(p, G_VARIANT_TYPE("(u)"))) return;
    uint32_t g;
    g_variant_get(p, "(u)", &g);
    if (l->retiring) return;           /* after its Off nothing more is released or terminated */
    if (off && g <= l->gen_sent) {
        /* L118 D-U6B-ORDERLY-CUSTODY-RACE: final (listener_t.retiring): the generations after g were sent but are never
         * handled.  Nothing more is sent to it, so its close is no orphan; the slot's owed frame is fetched now */
        if (g != l->gen_sent)
            LOG("slot %u Off(%u) with scanout %u sent: final, the receiver handles nothing after it; %u generation(s) "
                "in flight never shown", l->slot->port, g, l->gen_sent, l->gen_sent - g);
        l->retiring = true;
        l->gen_released = l->gen_off = l->gen_sent;
        l->owe_scanout = l->owe_update = false;
        slot_custody_changed(l->slot);
        return;
    }
    if (g != l->gen_sent) {            /* stale (an earlier scanout's) or never sent: releases nothing */
        DBG("slot %u %s(%u) ignored (scanout %u sent)", l->slot->port, sig, g, l->gen_sent);
        return;
    }
    l->gen_released = g;
    if (off || g == l->gen_disable) l->gen_off = g;
    slot_custody_changed(l->slot);
}
static void slot_listener_proxy_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    listener_t *l = data;
    g_autoptr(GError) err = NULL;
    l->proxy = qemu_dbus_display1_listener_proxy_new_finish(res, &err);
    if (l->gone || !l->proxy) {
        if (!l->gone) LOG("%slistener proxy: %s", l->tag, err->message);
        listener_unref(l);
        return;
    }
    const gchar *const *ifaces = qemu_dbus_display1_listener_get_interfaces(l->proxy);
    if (ifaces && g_strv_contains(ifaces, "org.qemu.Display1.Listener.Unix.Map")) {
        /* no properties, no signals: made without a call to the listener */
        l->map_proxy = qemu_dbus_display1_listener_unix_map_proxy_new_sync(l->conn,
            G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START | G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
            G_DBUS_PROXY_FLAGS_DO_NOT_CONNECT_SIGNALS, NULL, DISPLAY1_ROOT "/Listener", NULL, &err);
        l->can_map = l->map_proxy != NULL;
        if (!l->map_proxy) { LOG("%smap proxy: %s", l->tag, err->message); g_clear_error(&err); }
    }
    /* port 0 has no SlotCustody1 receiver: its listeners are plain ones */
    l->custody = l->slot && l->can_map && ifaces && g_strv_contains(ifaces, "org.uniqvgpu.SlotCustody1");
    if (l->custody) {
        l->refs++;
        /* FetchReady and (R5) Off: every signal of the interface, told apart by name */
        l->custody_sub = g_dbus_connection_signal_subscribe(l->conn, NULL, "org.uniqvgpu.SlotCustody1", NULL,
            DISPLAY1_ROOT "/Listener", NULL, G_DBUS_SIGNAL_FLAGS_NONE, slot_custody_signal, l, listener_unref_cb);
    }
    l->listed = true;
    l->refs++;
    g_ptr_array_add(listener_list(l), l);
    if (l->slot)
        LOG("slot %u listener registered (Unix.Map: %s, SlotCustody1: %s)", l->slot->port, l->can_map ? "yes" : "no",
            l->custody ? "yes" : "no");
    else
        LOG("listener registered (Unix.Map: %s)", l->can_map ? "yes" : "no");
    if (!l->slot && output_open(&l->req)) output_ask();   /* L178: its first picture and cursor: output_settle */
    else {
        slot_listener_send(l);
        listener_cursor_initial(l);
    }
    listener_unref(l);                 /* the setup's */
}
static void slot_listener_conn_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    listener_t *l = data;
    g_autoptr(GError) err = NULL;
    l->conn = g_dbus_connection_new_finish(res, &err);
    if (!l->conn) {
        LOG("%slistener connection: %s", l->tag, err->message);
        listener_unref(l);
        return;
    }
    g_signal_connect(l->conn, "closed", G_CALLBACK(listener_closed), l);
    qemu_dbus_display1_listener_proxy_new(l->conn, G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START, NULL,
                                          DISPLAY1_ROOT "/Listener", l->cancel, slot_listener_proxy_ready, l);
}
/* RegisterListener on a slot's console (D-PORT0-SYNC-SCANOUTMAP: or port 0's, sd NULL): the listener's connection
 * authenticated and its proxy made off this loop */
static void slot_listener_connect(slot_disp_t *sd, GSocketConnection *sconn, int peer_pidfd, pid_t peer_pid)
{
    listener_t *l = g_new0(listener_t, 1);
    l->refs = 1;                       /* the setup's */
    l->slot = sd;
    l->peer_pidfd = peer_pidfd;        /* L124 D-U6B-ORPHAN-TERMINAL (port 0: -1, no custody) */
    l->peer_pid = peer_pid;
    if (sd) snprintf(l->tag, sizeof(l->tag), "slot %u ", sd->port);
    l->cancel = g_cancellable_new();
    g_autofree char *guid = g_dbus_generate_guid();
    g_dbus_connection_new(G_IO_STREAM(sconn), guid, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_SERVER, NULL, l->cancel,
                          slot_listener_conn_ready, l);
}

/* D-PORT0-SYNC-SCANOUTMAP (L118): port 0's listeners as the slots' (slot_listener_send): no call waits on this loop */
static void listener_send_scanout(listener_t *l) { slot_listener_send(l); }

static void listener_send_update(listener_t *l, int x, int y, int w, int h)
{
    if (l->retiring) return;           /* L118 D-U6B-ORDERLY-CUSTODY-RACE: a slot listener after its Off */
    if (output_waits(&l->req)) return; /* L178 */
    if (l->busy) {                     /* L118 U6b-1 R4: a slot's scanout in flight: the damage after it, as a union */
        if (!l->owe_update) { l->ux0 = x; l->uy0 = y; l->ux1 = x + w; l->uy1 = y + h; }
        else {
            l->ux0 = MIN(l->ux0, x); l->uy0 = MIN(l->uy0, y);
            l->ux1 = MAX(l->ux1, x + w); l->uy1 = MAX(l->uy1, y + h);
        }
        l->owe_update = true;
        return;
    }
    if (!l->scanout_sent) { listener_send_scanout(l); return; }
    const qdp_scanout *s = listener_cur(l);
    if (!s->enabled) return;
    if (l->mapped) {
        qemu_dbus_display1_listener_unix_map_call_update_map(l->map_proxy, x, y, w, h,
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    } else {
        qemu_dbus_display1_listener_call_update(l->proxy, x, y, w, h, w * 4, s->pixman_format,
            packed_rect(s, listener_pix(l), x, y, w, h), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    }
}

/* Cursor plane (v2 get_cursor): CursorDefine when the image changes (serial),
 * MouseSet with the pointer position, i.e. the image's top-left plus hotspot,
 * when anything changes. The last state is kept for listeners that come later. */
static struct {
    bool have, visible;
    int32_t x, y;
    uint32_t hot_x, hot_y, w, h;
    uint64_t serial;
    GBytes *img;            /* w*h*4 bytes, ARGB8888 host order */
} cur;

static void listener_send_cursor(listener_t *l, bool define)
{
    if (output_waits(&l->req)) return; /* L178: after its first picture (output_settle) */
    if (define && cur.img)
        qemu_dbus_display1_listener_call_cursor_define(l->proxy, cur.w, cur.h, cur.hot_x, cur.hot_y,
            g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, cur.img, TRUE),
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    qemu_dbus_display1_listener_call_mouse_set(l->proxy, cur.x + (int32_t)cur.hot_x, cur.y + (int32_t)cur.hot_y,
        cur.visible, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
}
static void slot_listener_send_cursor(listener_t *l, bool define);
/* a new listener: the cursor plane's current state (port 0's; L152: a slot listener its slot's) */
static void listener_cursor_initial(listener_t *l)
{
    if (cur.have && !l->slot) listener_send_cursor(l, true);
    else if (l->slot && l->slot->cursor.have) slot_listener_send_cursor(l, true);
}

static void cursor_update(void)
{
    qdp_cursor c;
    if (!v2.get_cursor || !v2.get_cursor(priv, &c)) return;
    bool define = !cur.have || c.serial != cur.serial;
    if (define) {
        g_clear_pointer(&cur.img, g_bytes_unref);
        if (c.pixels && c.width && c.height && c.width <= 1024 && c.height <= 1024)
            cur.img = g_bytes_new(c.pixels, (size_t)c.width * c.height * 4);
        cur.w = c.width; cur.h = c.height; cur.hot_x = c.hot_x; cur.hot_y = c.hot_y; cur.serial = c.serial;
    }
    bool changed = define || c.visible != cur.visible || c.x != cur.x || c.y != cur.y;
    cur.visible = c.visible; cur.x = c.x; cur.y = c.y; cur.have = true;
    if (!changed) return;
    /* the monitor (--kms): the CRTC's hardware cursor plane (L124: owed while a transition holds the sink) */
    if (kms && kx.held) kx.cursor_owed = true;
    else if (kms)
        kms_cursor(kms, define && cur.img ? g_bytes_get_data(cur.img, NULL) : NULL, cur.w, cur.h, cur.hot_x, cur.hot_y,
                   define, cur.visible, cur.x, cur.y);
    for (guint i = 0; i < listeners->len; i++) listener_send_cursor(g_ptr_array_index(listeners, i), define);
    hstat.cursor_sent++;
}

static void cursor_refresh_after_scanout(void)
{
    if (cur.have) cursor_update();
}
/* L124 QDEVHOST-PANEL-BAR0-01: the cursor a held sink missed - its current image (defined anew) and position */
static void kms_cursor_owed(void)
{
    if (!kms || !cur.have) return;
    kms_cursor(kms, cur.img ? g_bytes_get_data(cur.img, NULL) : NULL, cur.w, cur.h, cur.hot_x, cur.hot_y, true,
               cur.visible, cur.x, cur.y);
}

/* ---- L178 OUTPUT-ON-DEMAND (the state: out, above) */
/* the panel is this instance's, or on the way (a held sink is the transition's: not asked) */
static bool output_panel_used(void) { return kms && (kx.start_chain || kx.held || kms_is_owner(kms)); }
static unsigned output_by(void)
{
    unsigned by = out.always ? OUT_ALWAYS : 0;
    if (listeners && listeners->len) by |= OUT_VIEWER;
    if (out.usr1.open || ctl_shots_pending()) by |= OUT_DUMP;
    if (out.panel.open || output_panel_used()) by |= OUT_PANEL;
    return by;
}
/* the i-th request there can be, open or not; NULL: no more */
static output_req_t *output_req(guint i)
{
    const guint n = listeners ? listeners->len : 0;
    if (i < 2) return i ? &out.panel : &out.usr1;
    i -= 2;
    if (i < n) return &((listener_t *)g_ptr_array_index(listeners, i))->req;
    i -= n;
    return ctls && i < ctls->len ? &((ctl_t *)g_ptr_array_index(ctls, i))->req : NULL;
}
static bool output_any_open(void)
{
    const output_req_t *r;
    for (guint i = 0; (r = output_req(i)); i++) if (r->open) return true;
    return false;
}
static bool output_tell(bool wanted, uint64_t *frames)
{
    const int r = v7.output_wanted(priv, 0, wanted, frames);
    if (r < 0) {                                   /* not this device's port 0: every frame comes, as it did */
        LOG("output: the plugin copies every frame (%s)", strerror(-r));
        out.ready = false;
        return false;
    }
    out.forced = r > 0;
    return true;
}
static void output_update(void)
{
    uint64_t frames = 0;
    if (!out.ready) return;
    const unsigned by = output_by(), was = out.by;
    if (by == was) return;
    out.by = by;
    if (!by == !was || !output_tell(by != 0, &frames)) return;
    if ((by | was) & ~OUT_DUMP)
        LOG("output: %s", by ? "taken" : "nobody takes the picture: no copy to host memory");
}
static gboolean output_poll(gpointer data);
/* r begins (again): it needs the guest's current frame.  output_ask() or output_ask_soon() follows.  false: this plugin
 * brings every frame: no request, the scanout as it is */
static bool output_open(output_req_t *r)
{
    if (!out.ready) return false;
    *r = (output_req_t){ .open = true, .fetches = out.fetches, .t0 = now_s() };
    output_update();
    if (!out.ready || !output_tell(true, &r->need)) { r->open = false; return false; }
    if (!out.poll) out.poll = g_timeout_add(OUTPUT_POLL_MS, output_poll, NULL);
    return true;
}
/* The newest picture the open requests need: fetched if the plugin's scanout has it (or the device makes none any more:
 * what there is), else its frame_ready() brings the fetch */
static void output_ask(void)
{
    const double t = now_s();
    uint64_t need = 0;
    output_req_t *r;
    if (!out.ready || !output_any_open()) return;
    for (guint i = 0; (r = output_req(i)); i++) if (r->open) need = MAX(need, r->need);
    const int got = v7.output_bring(priv, 0, need);
    out.stopped = got < 0 ? t : 0;
    if (got) {
        out.fetch = true;
        disp_take_frame();
        return;
    }
    for (guint i = 0; (r = output_req(i)); i++) if (r->open && !r->waited) { r->waited = true; out.waits++; }
}
static gboolean output_soon(gpointer data) { (void)data; out.soon = 0; output_ask(); return G_SOURCE_REMOVE; }
static void output_ask_soon(void)
{
    if (!out.soon) out.soon = g_idle_add_full(G_PRIORITY_DEFAULT, output_soon, NULL, NULL);
}
/* the last fetch gave r its picture: r ends.  true: it was shown nothing yet (a late one was fed with everybody) */
static bool output_answered(output_req_t *r)
{
    if (!r->open || out.fetches == r->fetches || disp.cur.gen < r->need) return false;
    if (r->waited) out.wait_max = MAX(out.wait_max, now_s() - r->t0);
    r->open = false;
    return !r->late;
}
/* the panel, black for its picture so far (output_black), is given the current scanout.  Copied into the mode it has: at
 * the next vblank, before the scanout's own look at the connector, which can take hundreds of ms; then, where the panel
 * may scan the plugin's buffers itself, as any scanout.  (A held sink: owed, to the transition's end) */
static void output_panel_show(void)
{
    uint32_t w, h, hz;
    const bool zc = kms_zero_copy_permitted();
    if (!out.black) return;                        /* before its transition: that presents the scanout */
    out.black = false;
    if (!kms) return;
    if (!kx.held && kms_is_owner(kms) && disp.cur.enabled && kms_mode(kms, &w, &h, &hz) &&
        (!zc || (w == disp.cur.width && h == disp.cur.height))) {
        kms_update(kms, disp.pix, disp.cur.stride, 0, 0, (int)disp.cur.width, (int)disp.cur.height);
        if (!zc) return;
    }
    kms_sink_scanout(NULL);
}
/* after a fetch was fed to the sinks: whoever waited for its picture is given it (the feed left them out).  The control
 * clients one by one from the list: an answer runs its client's next lines, which may end or begin others */
static void output_settle(void)
{
    for (guint i = 0; i < listeners->len; i++) {
        listener_t *l = g_ptr_array_index(listeners, i);
        if (!output_answered(&l->req)) continue;
        slot_listener_send(l);
        listener_cursor_initial(l);
    }
    if (output_answered(&out.usr1)) output_usr1_dump();
    for (guint i = 0; ctls && i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (!c->shot || c->shot_job || !output_answered(&c->req)) continue;
        ctl_shot_done(c);
        i = (guint)-1;                             /* from the start */
    }
    if (output_answered(&out.panel)) output_panel_show();
}
/* r waited too long, or the device makes no pictures (known since r began).  Its picture being there and only the fetch
 * shut (a flip up to its vblank, a transition, a viewer's reply): as long again */
static bool output_gives_up(const output_req_t *r, double t)
{
    if (!output_waits(r)) return false;
    const double ms = (t - r->t0) * 1e3;
    return out.fetch ? ms >= 2 * OUTPUT_FRESH_MS : ms >= OUTPUT_FRESH_MS || (out.stopped && r->t0 <= out.stopped);
}
static void output_late(void)
{
    const double t = now_s();
    const char *why = out.stopped ? "the device is stopped" : "the device has not finished it in time";
    bool shown = false;
    for (guint i = 0; i < listeners->len; i++) {
        listener_t *l = g_ptr_array_index(listeners, i);
        if (!output_gives_up(&l->req, t)) continue;
        l->req.late = shown = true;
        slot_listener_send(l);
        listener_cursor_initial(l);
    }
    if (output_gives_up(&out.panel, t)) { out.panel.late = shown = true; output_panel_show(); }
    if (shown)
        LOG("output: no picture of the guest's current frame (%s): the newest there is is shown, a newer one still asked "
            "for", why);
    if (output_gives_up(&out.usr1, t)) {
        out.usr1.open = false;
        LOG("dump: no picture of the guest's current frame (%s): nothing written", why);
    }
    for (guint i = 0; ctls && i < ctls->len; i++) {
        ctl_t *c = g_ptr_array_index(ctls, i);
        if (!output_gives_up(&c->req, t)) continue;
        c->req.open = false;
        ctl_reply(c, "err no picture of the guest's current frame: %s", why);
        g_clear_pointer(&c->shot, g_free);
        ctl_resume(c);
        i = (guint)-1;
    }
}
/* only while a request is open.  What is there first, then what waited too long */
static gboolean output_poll(gpointer data)
{
    (void)data;
    output_ask();
    output_late();
    if (output_any_open()) return G_SOURCE_CONTINUE;
    out.poll = 0;
    return G_SOURCE_REMOVE;
}
/* runs output_update() before every wait of the main loop; never ready itself */
static gboolean output_prepare(GSource *src, gint *timeout)
{
    (void)src;
    *timeout = -1;
    if (out.panel.open && !output_panel_used()) out.panel.open = out.black = false;   /* released, or never taken */
    output_update();
    return FALSE;
}
static gboolean output_never(GSource *src, GSourceFunc fn, gpointer data)
{
    (void)src; (void)fn; (void)data;
    return G_SOURCE_CONTINUE;
}
static GSourceFuncs output_source_funcs = { .prepare = output_prepare, .dispatch = output_never };
/* the plugin is set up (disp_initial) */
static void output_start(void)
{
    const char *e = getenv("QDEV_HOST_OUTPUT_ALWAYS");
    out.ready = abi >= 7 && v7.output_wanted && v7.output_bring && PLUGIN_DAMAGE;
    out.always = e && !strcmp(e, "1");
    out.by = OUT_START;
    if (out.always)
        LOG("output: QDEV_HOST_OUTPUT_ALWAYS=1 (test setting): every frame is copied to host memory, taken or not");
    if (!out.ready) return;
    GSource *src = g_source_new(&output_source_funcs, sizeof(GSource));
    g_source_attach(src, NULL);
    g_source_unref(src);
}

/* the batched frame_ready() calls; KMS-ZC-FLIP-01: while a zero-copy flip is in flight they stay batched in hs (latest
 * seq, union of the damage) and disp_fetch_ready() takes them */
static void disp_take_frame(void)
{
    if (disp_fetch_shut() || port0_listener_held()) return;
    pthread_mutex_lock(&hs_lock);
    bool frame = hs.frame, full = hs.full;
    uint64_t seq = hs.seq; uint32_t x0 = hs.x0, y0 = hs.y0, x1 = hs.x1, y1 = hs.y1;
    hs.frame = hs.full = false;
    pthread_mutex_unlock(&hs_lock);
    if (out.ready && (frame || out.fetch)) {       /* L178: whole while somebody waits or was shown an older one */
        const bool asked = out.fetch;
        out.fetch = false;
        disp_frame(frame ? seq : disp.seq, full || asked || output_any_open(), x0, y0, x1, y1);
        output_settle();
        return;
    }
    if (frame) {
        if (PLUGIN_DAMAGE) disp_frame(seq, full, x0, y0, x1, y1);
        else DBG("frame_ready ignored: the plugin did not set QDP_F_PLUGIN_DAMAGE");
    }
}

static void slots_take_frames(void);
static void slots_take_cursors(void);

/* main loop side of frame_ready()/cursor_changed() (and L118 U6b-1 frame_ready_port(), L152 cursor_changed_port()) */
static gboolean wake_cb(gint fd, GIOCondition cond, gpointer data)
{
    uint64_t v;
    if (read(wake_fd, &v, sizeof(v)) < 0 && errno != EAGAIN) LOG("wake read: %s", strerror(errno));
    pthread_mutex_lock(&hs_lock);
    bool cursor = hs.cursor;
    hs.cursor = false;
    pthread_mutex_unlock(&hs_lock);
    disp_take_frame();
    slots_take_frames();
    if (cursor) cursor_update();
    slots_take_cursors();
    return G_SOURCE_CONTINUE;
}

static void display1_sink_scanout(sink_t *s)
{
    for (guint i = 0; i < listeners->len; i++) listener_send_scanout(g_ptr_array_index(listeners, i));
}
static void display1_sink_update(sink_t *s, int x, int y, int w, int h)
{
    for (guint i = 0; i < listeners->len; i++) listener_send_update(g_ptr_array_index(listeners, i), x, y, w, h);
}
/* IDLE-PATH-1a: a ScanoutMap listener maps the memfd at the slot's offset -> send it the new slot; inline listeners get the
 * pixels with the next update from disp.pix */
static void display1_sink_flip(sink_t *s)
{
    for (guint i = 0; i < listeners->len; i++) {
        listener_t *l = g_ptr_array_index(listeners, i);
        if (l->mapped || l->busy) listener_send_scanout(l);   /* D-PORT0-SYNC-SCANOUTMAP: busy: owed after the reply */
    }
}

/* ------------------------------------------------ Display1 server objects */
typedef struct {
    GDBusConnection *conn;
    GDBusObjectManagerServer *mgr;
    QemuDBusDisplay1Console *console;
    QemuDBusDisplay1Mouse *mouse;
    QemuDBusDisplay1VM *vm;      /* borrowed: lives as long as mgr exports it */
    slot_disp_t *slot;           /* L118 U6b-1: the slot this connection shows; NULL: port 0 */
} export_t;
static GPtrArray *exports;   /* export_t*, one per connection serving the objects */

static gboolean handle_register_listener(QemuDBusDisplay1Console *object, GDBusMethodInvocation *inv,
                                         GUnixFDList *fd_list, GVariant *arg_listener, gpointer data)
{
    g_autoptr(GError) err = NULL;
    int fd = g_unix_fd_list_get(fd_list, g_variant_get_handle(arg_listener), &err);
    if (err) {
        g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", err->message);
        return TRUE;
    }
    g_autoptr(GSocket) sock = g_socket_new_from_fd(fd, &err);
    if (!sock) {
        close(fd);
        g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", err->message);
        return TRUE;
    }
    g_autoptr(GSocketConnection) sconn = g_socket_connection_factory_create_connection(sock);
    /* L124 D-U6B-ORPHAN-TERMINAL: its process, whose exit is a terminal - R4 (QMAC 20261208T144226Z): read through the
     * invocation's connection before the completion consumes the invocation */
    pid_t pid = 0;
    const int pfd = data ? listener_peer_pidfd(g_socket_get_fd(sock), g_dbus_method_invocation_get_connection(inv),
                                               ((slot_disp_t *)data)->port, &pid) : -1;
    qemu_dbus_display1_console_complete_register_listener(object, inv, NULL);
    /* L118 U6b-1 R4: a slot's listener (data), D-PORT0-SYNC-SCANOUTMAP: port 0's too (NULL), set up without waiting;
     * L124 D-U6B-ORPHAN-TERMINAL: port 0's has no custody (pfd -1, pid 0) */
    slot_listener_connect(data, sconn, pfd, pid);
    return TRUE;
}

/* L118 U6b-1: a slot's console has no ui_info (the plugin's ui_info is port 0's display size request): QEMU's answer
 * for a console without one (ui/dbus-console.c, ui-info-reply.h) */
static gboolean handle_set_uiinfo_slot(QemuDBusDisplay1Console *o, GDBusMethodInvocation *inv, guint16 wmm,
                                       guint16 hmm, gint xoff, gint yoff, guint w, guint h, gpointer data)
{
    char msg[160];
    const char *err = ui_info_dbus_error(-ENOTSUP, w, h, msg, sizeof(msg));
    g_dbus_method_invocation_return_dbus_error(inv, err, msg);
    return TRUE;
}

static gboolean handle_set_uiinfo(QemuDBusDisplay1Console *o, GDBusMethodInvocation *inv, guint16 wmm, guint16 hmm,
                                  gint xoff, gint yoff, guint w, guint h, gpointer data)
{
    /* Forwarded to a v3 plugin (it may offer the guest this size). Its result
     * is the reply (ui-info-reply.h): accepted or unchanged complete the call;
     * no ui_info / not followed -> Display1.Error.Unsupported as QEMU's own
     * console answers, a refused size -> Display1.Error.Invalid, a stopped or
     * failed device -> Display1.Error.Failed. A zero side (no size) completes
     * without asking the plugin, as before. */
    if (!w || !h) {
        DBG("SetUIInfo %ux%u ignored (no size)", w, h);
        qemu_dbus_display1_console_complete_set_uiinfo(o, inv);
        return TRUE;
    }
    char msg[160];
    const char *err = ui_info_dbus_error(host_ui_info(w, h, wmm, hmm, "Display1"), w, h, msg, sizeof(msg));
    if (err) g_dbus_method_invocation_return_dbus_error(inv, err, msg);
    else qemu_dbus_display1_console_complete_set_uiinfo(o, inv);
    return TRUE;
}
/* Input forwarding: Keyboard/Mouse of the exported console are relayed to the
 * VM's own QEMU Display1 console (--qemu-display), where the real input
 * devices live. Absolute pointer positions are rescaled from this display's
 * size to that console's size. Without --qemu-display events are dropped. */
static struct {
    GDBusConnection *conn;
    QemuDBusDisplay1VM *vm;
    QemuDBusDisplay1Console *console;
    QemuDBusDisplay1Keyboard *kbd;
    QemuDBusDisplay1Mouse *mouse;
    QemuDBusDisplay1Audio *audio;             /* VM's Audio (NULL if absent) */
    QemuDBusDisplay1Clipboard *clip_to_qemu;  /* VM's Clipboard (NULL if absent) */
    QemuDBusDisplay1Clipboard *clip_from_qemu;/* our Clipboard object on the VM connection: QEMU calls us here */
    uint64_t forwarded;
} fwd;
/* the one Display1 client (QSM worker) that registered for clipboard events */
static struct { GDBusConnection *conn; char *name; QemuDBusDisplay1Clipboard *proxy; bool registered; } clip_client;

/* QEMU does not list Audio/Clipboard in VM.Interfaces; ask the object itself */
static bool vm_has(const char *iface)
{
    const char *dest = (opt.qemu_display_dest && *opt.qemu_display_dest) ? opt.qemu_display_dest : NULL;
    g_autofree char *path = g_strdup_printf(DISPLAY1_ROOT "/%s", strrchr(iface, '.') + 1);
    g_autoptr(GVariant) r = g_dbus_connection_call_sync(fwd.conn, dest, path, "org.freedesktop.DBus.Introspectable",
        "Introspect", NULL, G_VARIANT_TYPE("(s)"), G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL);
    if (!r) return false;
    const char *xml; g_variant_get(r, "(&s)", &xml);
    return strstr(xml, iface) != NULL;
}

/* All relays are asynchronous: QEMU answers a Register with a GetAll on our
 * object, and a Request may bounce back to us, so our main loop must never
 * block on a call to QEMU (or to the client). */
typedef struct { GDBusMethodInvocation *inv; gpointer obj; } relay_t;
static relay_t *relay_new(gpointer obj, GDBusMethodInvocation *inv) { relay_t *r = g_new0(relay_t, 1); r->obj = obj; r->inv = inv; return r; }

static void relay_done_void(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
    if (!v) { LOG("relay %s: %s", g_dbus_method_invocation_get_method_name(r->inv), err->message);
              g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else g_dbus_method_invocation_return_value(r->inv, NULL);
    g_free(r);
}
static void relay_done_request(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL; g_autofree char *mime = NULL; GVariant *d = NULL;
    if (!qemu_dbus_display1_clipboard_call_request_finish(QEMU_DBUS_DISPLAY1_CLIPBOARD(src), &mime, &d, res, &err)) {
        LOG("relay Request: %s", err->message);
        g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message);
    } else qemu_dbus_display1_clipboard_complete_request(r->obj, r->inv, mime, d);
    g_free(r);
}
#define RELAY_FAIL(inv, msg) do { g_dbus_method_invocation_return_dbus_error(inv, "org.qemu.Display1.Error.Failed", msg); return TRUE; } while (0)

/* ---- clipboard: QEMU -> client (callbacks QEMU makes on our object on the VM bus) */
static gboolean qclip_grab(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, guint serial, const gchar *const *mimes, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_grab(clip_client.proxy, sel, serial, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean qclip_release(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_release(clip_client.proxy, sel, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean qclip_request(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, const gchar *const *mimes, gpointer d)
{
    if (!clip_client.proxy) RELAY_FAIL(inv, "no clipboard client");
    qemu_dbus_display1_clipboard_call_request(clip_client.proxy, sel, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_request, relay_new(o, inv));
    return TRUE;
}
/* QEMU also calls Register/Unregister on its peer's object: acknowledge */
static gboolean qclip_noop(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{ g_dbus_method_invocation_return_value(inv, NULL); return TRUE; }

/* ---- clipboard: client -> QEMU (our exported Clipboard object) */
static void clip_client_set(GDBusMethodInvocation *inv)
{
    GDBusConnection *c = g_dbus_method_invocation_get_connection(inv);
    const char *sender = g_dbus_method_invocation_get_sender(inv);
    if (clip_client.conn == c && !g_strcmp0(clip_client.name, sender)) return;
    g_clear_object(&clip_client.proxy); g_clear_object(&clip_client.conn); g_clear_pointer(&clip_client.name, g_free);
    clip_client.conn = g_object_ref(c); clip_client.name = g_strdup(sender);
    clip_client.proxy = qemu_dbus_display1_clipboard_proxy_new_sync(c, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, sender, DISPLAY1_ROOT "/Clipboard", NULL, NULL);
}
static void relay_done_register(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_finish(G_DBUS_PROXY(src), res, &err);
    if (!v) { LOG("clipboard Register at the VM: %s", err->message); g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else { clip_client.registered = true; LOG("clipboard client registered, relayed to the VM"); g_dbus_method_invocation_return_value(r->inv, NULL); }
    g_free(r);
}
static gboolean cclip_register(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{
    clip_client_set(inv);
    if (clip_client.registered) { qemu_dbus_display1_clipboard_complete_register(o, inv); return TRUE; }
    qemu_dbus_display1_clipboard_call_register(fwd.clip_to_qemu, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_register, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_unregister(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, gpointer d)
{
    if (clip_client.registered) { qemu_dbus_display1_clipboard_call_unregister(fwd.clip_to_qemu, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); clip_client.registered = false; }
    g_clear_object(&clip_client.proxy); g_clear_object(&clip_client.conn); g_clear_pointer(&clip_client.name, g_free);
    qemu_dbus_display1_clipboard_complete_unregister(o, inv); return TRUE;
}
static gboolean cclip_grab(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, guint serial, const gchar *const *mimes, gpointer d)
{
    qemu_dbus_display1_clipboard_call_grab(fwd.clip_to_qemu, sel, serial, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_release(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, gpointer d)
{
    qemu_dbus_display1_clipboard_call_release(fwd.clip_to_qemu, sel, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_void, relay_new(o, inv));
    return TRUE;
}
static gboolean cclip_request(QemuDBusDisplay1Clipboard *o, GDBusMethodInvocation *inv, guint sel, const gchar *const *mimes, gpointer d)
{
    qemu_dbus_display1_clipboard_call_request(fwd.clip_to_qemu, sel, mimes, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, relay_done_request, relay_new(o, inv));
    return TRUE;
}

/* ---- audio: the listener fd is handed straight to the VM's QEMU, which then talks to the client directly */
static void relay_done_audio(GObject *src, GAsyncResult *res, gpointer data)
{
    relay_t *r = data; g_autoptr(GError) err = NULL;
    g_autoptr(GVariant) v = g_dbus_proxy_call_with_unix_fd_list_finish(G_DBUS_PROXY(src), NULL, res, &err);
    if (!v) { LOG("audio listener relay: %s", err->message); g_dbus_method_invocation_return_dbus_error(r->inv, "org.qemu.Display1.Error.Failed", err->message); }
    else { LOG("audio listener relayed to the VM"); g_dbus_method_invocation_return_value_with_unix_fd_list(r->inv, NULL, NULL); }
    g_free(r);
}
static gboolean audio_reg(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, bool out)
{
    if (out) qemu_dbus_display1_audio_call_register_out_listener(fwd.audio, h, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, fds, NULL, relay_done_audio, relay_new(o, inv));
    else qemu_dbus_display1_audio_call_register_in_listener(fwd.audio, h, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, fds, NULL, relay_done_audio, relay_new(o, inv));
    return TRUE;
}
static gboolean audio_reg_out(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, gpointer d) { return audio_reg(o, inv, fds, h, true); }
static gboolean audio_reg_in(QemuDBusDisplay1Audio *o, GDBusMethodInvocation *inv, GUnixFDList *fds, GVariant *h, gpointer d) { return audio_reg(o, inv, fds, h, false); }

static void setup_input_forwarding(void)
{
    if (!opt.qemu_display) return;
    g_autoptr(GError) err = NULL;
    const char *dest = (opt.qemu_display_dest && *opt.qemu_display_dest) ? opt.qemu_display_dest : NULL;
    GDBusConnectionFlags fl = G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | (dest ? G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION : 0);
    fwd.conn = g_dbus_connection_new_for_address_sync(opt.qemu_display, fl, NULL, NULL, &err);
    if (!fwd.conn) { LOG("qemu display %s: %s", opt.qemu_display, err->message); host_log_exit(1); }
    g_autofree char *path = g_strdup_printf(DISPLAY1_ROOT "/Console_%d", opt.qemu_console);
    fwd.console = qemu_dbus_display1_console_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.console) { LOG("qemu console proxy: %s", err->message); host_log_exit(1); }
    fwd.kbd = qemu_dbus_display1_keyboard_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.kbd) { LOG("qemu keyboard proxy: %s", err->message); host_log_exit(1); }
    fwd.mouse = qemu_dbus_display1_mouse_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, path, NULL, &err);
    if (!fwd.mouse) { LOG("qemu mouse proxy: %s", err->message); host_log_exit(1); }
    fwd.vm = qemu_dbus_display1_vm_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, DISPLAY1_ROOT "/VM", NULL, &err);
    if (!fwd.vm) { LOG("qemu VM proxy: %s", err->message); g_clear_error(&err); }
    if (vm_has("org.qemu.Display1.Audio")) {
        fwd.audio = qemu_dbus_display1_audio_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_NONE, dest, DISPLAY1_ROOT "/Audio", NULL, &err);
        if (!fwd.audio) { LOG("qemu audio proxy: %s", err->message); g_clear_error(&err); }
    }
    if (vm_has("org.qemu.Display1.Clipboard")) {
        fwd.clip_to_qemu = qemu_dbus_display1_clipboard_proxy_new_sync(fwd.conn, G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES, dest, DISPLAY1_ROOT "/Clipboard", NULL, &err);
        if (!fwd.clip_to_qemu) { LOG("qemu clipboard proxy: %s", err->message); g_clear_error(&err); }
        /* QEMU calls back the sender's /org/qemu/Display1/Clipboard: export ours on this connection */
        fwd.clip_from_qemu = qemu_dbus_display1_clipboard_skeleton_new();
        g_signal_connect(fwd.clip_from_qemu, "handle-grab", G_CALLBACK(qclip_grab), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-release", G_CALLBACK(qclip_release), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-request", G_CALLBACK(qclip_request), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-register", G_CALLBACK(qclip_noop), NULL);
        g_signal_connect(fwd.clip_from_qemu, "handle-unregister", G_CALLBACK(qclip_noop), NULL);
        if (!g_dbus_interface_skeleton_export(G_DBUS_INTERFACE_SKELETON(fwd.clip_from_qemu), fwd.conn, DISPLAY1_ROOT "/Clipboard", &err)) {
            LOG("export clipboard on the VM bus: %s", err->message); g_clear_error(&err);
        }
    }
    LOG("VM interfaces: audio %s, clipboard %s", fwd.audio ? "proxied" : "none", fwd.clip_to_qemu ? "proxied" : "none");
    LOG("input forwarded to %s %s%s (console %ux%u, %s pointer)", opt.qemu_display, dest ? dest : "p2p", path,
        qemu_dbus_display1_console_get_width(fwd.console), qemu_dbus_display1_console_get_height(fwd.console),
        qemu_dbus_display1_mouse_get_is_absolute(fwd.mouse) ? "absolute" : "relative");
}

/* Input relay through QMP (--qemu-qmp, used when there is no --qemu-display):
 * for VMs whose only display is this device, so QEMU has no graphic console to
 * relay to. Events go to QEMU's input layer with input-send-event (no console:
 * the default keyboard/pointer handlers). Display1 key codes are QEMU key
 * numbers, which is also what a QMP KeyValue of type "number" carries; buttons
 * map to InputButton names; absolute positions are scaled to 0..0x7fff over the
 * guest desktop (this display unless --head-origin/--desktop say otherwise).
 * Mouse.IsAbsolute is true when QEMU has any absolute mouse (query-mice).
 * The connection is asynchronous and retried every second: a cold-plugged
 * device needs qdev-host listening before QEMU starts, and QEMU answers QMP
 * only once its main loop runs, after the device has been realized. Events
 * before the handshake is done are dropped. Replies are read and dropped,
 * errors logged. */
enum { QMP_DOWN, QMP_CAPS, QMP_MICE, QMP_READY };
static struct { int fd, state; GString *in; bool abs, warned; uint64_t sent, errors; } qmp = { .fd = -1, .abs = true };
static void exports_set_absolute(bool abs);
static void qaudio_query(void);
static void qaudio_reply(const char *line);

static void qmp_send(const char *json)
{
    if (qmp.fd < 0) return;
    size_t len = strlen(json);
    if (send(qmp.fd, json, len, MSG_NOSIGNAL) != (ssize_t)len) { LOG("qmp send: %s", strerror(errno)); return; }
    qmp.sent++;
}
static void qmp_events(const char *events)
{
    if (qmp.state != QMP_READY) return;
    g_autofree char *j = g_strdup_printf("{\"execute\":\"input-send-event\",\"arguments\":{\"events\":[%s]}}\n", events);
    qmp_send(j);
}
static void qmp_key(guint k, bool down)
{
    g_autofree char *e = g_strdup_printf("{\"type\":\"key\",\"data\":{\"down\":%s,\"key\":{\"type\":\"number\",\"data\":%u}}}",
                                         down ? "true" : "false", k);
    qmp_events(e);
}
static void qmp_btn(guint b, bool down)
{
    static const char *names[] = { "left", "middle", "right", "wheel-up", "wheel-down", "side", "extra", "wheel-left", "wheel-right" };
    if (b >= G_N_ELEMENTS(names)) { DBG("qmp: button %u not mapped", b); return; }
    g_autofree char *e = g_strdup_printf("{\"type\":\"btn\",\"data\":{\"down\":%s,\"button\":\"%s\"}}", down ? "true" : "false", names[b]);
    qmp_events(e);
}
/* one JSON line from QEMU (greeting, reply or event) */
static void qmp_line(const char *line)
{
    bool ret = strstr(line, "\"return\"") != NULL, err = strstr(line, "\"error\"") != NULL;
    if (strstr(line, "\"id\": \"qdev-dbus-")) { qaudio_reply(line); return; }
    if (err) { qmp.errors++; if (qmp.errors <= 10 || opt.verbose) LOG("qmp: %s", line); }
    if (qmp.state == QMP_CAPS && (ret || err)) {
        qmp.state = QMP_MICE;
        qmp_send("{\"execute\":\"query-mice\"}\n");
    } else if (qmp.state == QMP_MICE && (ret || err)) {
        /* absolute if any mouse is (usb-tablet etc.): input-send-event hands abs events to the first
         * handler that takes them, whatever query-mice calls "current" (before the guest activates the
         * tablet that is the PS/2 mouse) */
        DBG("qmp: %s", line);
        if (ret && strstr(line, "\"name\"")) qmp.abs = strstr(line, "\"absolute\": true") != NULL;
        qmp.state = QMP_READY;
        exports_set_absolute(qmp.abs);
        LOG("input forwarded to QEMU QMP %s with input-send-event (%s pointer)", opt.qemu_qmp, qmp.abs ? "absolute" : "relative");
        qaudio_query();
    }
}
static gboolean qmp_read(gint fd, GIOCondition cond, gpointer data)
{
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0 && (errno == EINTR || errno == EAGAIN)) return G_SOURCE_CONTINUE;
    if (n <= 0) {
        LOG("qmp: QEMU closed the connection; input is dropped until it is back");
        close(qmp.fd); qmp.fd = -1; qmp.state = QMP_DOWN; qmp.warned = false;
        return G_SOURCE_REMOVE;
    }
    g_string_append_len(qmp.in, buf, n);
    char *nl;
    while ((nl = memchr(qmp.in->str, '\n', qmp.in->len))) {
        g_autofree char *line = g_strndup(qmp.in->str, nl - qmp.in->str);
        g_string_erase(qmp.in, 0, nl - qmp.in->str + 1);
        qmp_line(g_strstrip(line));
    }
    return G_SOURCE_CONTINUE;
}
static gboolean qmp_connect(gpointer data)
{
    if (qmp.fd >= 0) return G_SOURCE_CONTINUE;
    const char *path = g_str_has_prefix(opt.qemu_qmp, "unix:") ? opt.qemu_qmp + 5 : opt.qemu_qmp;
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    g_strlcpy(a.sun_path, path, sizeof(a.sun_path));
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0 || connect(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        if (!qmp.warned) { LOG("qemu qmp %s: %s (retrying every second)", path, strerror(errno)); qmp.warned = true; }
        if (fd >= 0) close(fd);
        return G_SOURCE_CONTINUE;
    }
    struct timeval tv = { .tv_sec = 1 };   /* a stuck QEMU must not hold the main loop for long */
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    qmp.fd = fd; qmp.state = QMP_CAPS;
    if (!qmp.in) qmp.in = g_string_new(NULL);
    g_string_truncate(qmp.in, 0);
    g_unix_fd_add(fd, G_IO_IN | G_IO_HUP | G_IO_ERR, qmp_read, NULL);
    qmp_send("{\"execute\":\"qmp_capabilities\"}\n");   /* queued until QEMU's monitor runs */
    DBG("qmp: connected to %s", path);
    return G_SOURCE_CONTINUE;
}
/* QEMU's Display1 Audio while the input goes through QMP. The dbus audiodev
 * exists only with QEMU's -display dbus; with p2p=yes that display has no
 * address of its own and takes its one client through QMP add_client
 * (protocol @dbus-display, an fd passed with getfd), as libvirt does. A VM
 * whose only display is this device runs QEMU with
 *   -audiodev dbus,id=ID ... -display dbus,p2p=yes,audiodev=ID
 * (no graphic console there: VM.ConsoleIDs is empty), and this process is
 * that client: it exports QEMU's Audio next to its own console. A client's
 * Register{Out,In}Listener fd is handed to QEMU (audio_reg), which then
 * streams to the client directly. Without a p2p dbus display nothing is
 * attached and no Audio is exported, as before. All steps are asynchronous:
 * QEMU may call into this process (vfio-user) while we wait. */
static struct { GDBusConnection *conn; bool pending; } qaudio;
static void export_audio(export_t *e);
static void export_vm_interfaces(QemuDBusDisplay1VM *vm);

static void qaudio_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    if (c != qaudio.conn) return;
    LOG("QEMU display1 (p2p) closed: Audio no longer exported");
    g_clear_object(&fwd.audio);
    for (guint i = 0; exports && i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        g_dbus_object_manager_server_unexport(e->mgr, DISPLAY1_ROOT "/Audio");
        if (e->vm) export_vm_interfaces(e->vm);
    }
    g_clear_object(&qaudio.conn);
}
static void qaudio_proxy_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) err = NULL;
    QemuDBusDisplay1Audio *au = qemu_dbus_display1_audio_proxy_new_finish(res, &err);
    qaudio.pending = false;
    if (!au) { LOG("QEMU display1 Audio proxy: %s", err->message); return; }
    g_auto(GStrv) props = g_dbus_proxy_get_cached_property_names(G_DBUS_PROXY(au));
    if (!props || !props[0]) {   /* GetAll failed: the display has no audiodev */
        LOG("QEMU display1 (p2p) has no Audio object (no audiodev= on -display dbus): nothing exported");
        g_object_unref(au);
        return;
    }
    g_clear_object(&fwd.audio);
    fwd.audio = au;
    for (guint i = 0; exports && i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        export_audio(e);
        if (e->vm) export_vm_interfaces(e->vm);
    }
    LOG("VM interfaces: audio proxied from QEMU's p2p display (nsamples %u)", qemu_dbus_display1_audio_get_nsamples(au));
}
static void qaudio_conn_ready(GObject *src, GAsyncResult *res, gpointer data)
{
    g_autoptr(GError) err = NULL;
    GDBusConnection *c = g_dbus_connection_new_finish(res, &err);
    if (!c) { qaudio.pending = false; LOG("QEMU display1 p2p connection: %s", err->message); return; }
    qaudio.conn = c;
    g_signal_connect(c, "closed", G_CALLBACK(qaudio_closed), NULL);
    qemu_dbus_display1_audio_proxy_new(c, G_DBUS_PROXY_FLAGS_NONE, NULL, DISPLAY1_ROOT "/Audio", NULL, qaudio_proxy_ready, NULL);
}
static void qaudio_attach(void)
{
    if (qaudio.conn || qaudio.pending || qmp.fd < 0) return;
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) < 0) { LOG("QEMU display1 socketpair: %s", strerror(errno)); return; }
    static const char getfd[] = "{\"execute\":\"getfd\",\"arguments\":{\"fdname\":\"qdev-host-display1\"},\"id\":\"qdev-dbus-getfd\"}\n";
    char cbuf[CMSG_SPACE(sizeof(int))] = { 0 };
    struct iovec iov = { .iov_base = (void *)getfd, .iov_len = sizeof(getfd) - 1 };
    struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = cbuf, .msg_controllen = sizeof(cbuf) };
    struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
    cm->cmsg_level = SOL_SOCKET; cm->cmsg_type = SCM_RIGHTS; cm->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cm), &sv[1], sizeof(int));
    if (sendmsg(qmp.fd, &mh, MSG_NOSIGNAL) != (ssize_t)iov.iov_len) {
        LOG("QEMU display1 getfd: %s", strerror(errno)); close(sv[0]); close(sv[1]); return;
    }
    close(sv[1]);
    qmp_send("{\"execute\":\"add_client\",\"arguments\":{\"protocol\":\"@dbus-display\",\"fdname\":\"qdev-host-display1\"},"
             "\"id\":\"qdev-dbus-add\"}\n");
    g_autoptr(GError) err = NULL;
    g_autoptr(GSocket) sock = g_socket_new_from_fd(sv[0], &err);
    if (!sock) { LOG("QEMU display1 socket: %s", err->message); close(sv[0]); return; }
    g_autoptr(GSocketConnection) sc = g_socket_connection_factory_create_connection(sock);
    qaudio.pending = true;
    g_dbus_connection_new(G_IO_STREAM(sc), NULL, G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT, NULL, NULL, qaudio_conn_ready, NULL);
}
static void qaudio_query(void)
{
    if (opt.qemu_display || qaudio.conn || qaudio.pending) return;
    qmp_send("{\"execute\":\"query-display-options\",\"id\":\"qdev-dbus-display\"}\n");
}
static void qaudio_reply(const char *line)
{
    if (strstr(line, "\"error\"")) { LOG("qmp (display1 audio): %s", line); return; }
    if (!strstr(line, "\"id\": \"qdev-dbus-display\"")) return;
    if (strstr(line, "\"type\": \"dbus\"") && strstr(line, "\"p2p\": true")) { qaudio_attach(); return; }
    DBG("qmp: QEMU has no p2p dbus display (%s): no Audio", line);
}

static void setup_qmp(void)
{
    if (!opt.qemu_qmp) return;
    if (opt.qemu_display) { LOG("--qemu-display given: input goes to its Display1 console, --qemu-qmp is not used"); return; }
    const char *path = g_str_has_prefix(opt.qemu_qmp, "unix:") ? opt.qemu_qmp + 5 : opt.qemu_qmp;
    if (strlen(path) >= sizeof(((struct sockaddr_un *)0)->sun_path)) { LOG("--qemu-qmp path too long"); host_log_exit(1); }
    qmp_connect(NULL);
    g_timeout_add_seconds(1, qmp_connect, NULL);
}

static gboolean kbd_press(QemuDBusDisplay1Keyboard *o, GDBusMethodInvocation *inv, guint k, gpointer d)
{
    if (fwd.kbd) { qemu_dbus_display1_keyboard_call_press(fwd.kbd, k, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_key(k, true); fwd.forwarded++; }
    qemu_dbus_display1_keyboard_complete_press(o, inv); return TRUE;
}
static gboolean kbd_release(QemuDBusDisplay1Keyboard *o, GDBusMethodInvocation *inv, guint k, gpointer d)
{
    if (fwd.kbd) { qemu_dbus_display1_keyboard_call_release(fwd.kbd, k, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_key(k, false); fwd.forwarded++; }
    qemu_dbus_display1_keyboard_complete_release(o, inv); return TRUE;
}
static gboolean mouse_press(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint b, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_press(fwd.mouse, b, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_btn(b, true); fwd.forwarded++; }
    qemu_dbus_display1_mouse_complete_press(o, inv); return TRUE;
}
static gboolean mouse_release(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint b, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_release(fwd.mouse, b, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) { qmp_btn(b, false); fwd.forwarded++; }
    qemu_dbus_display1_mouse_complete_release(o, inv); return TRUE;
}
/* Absolute pointer on a second head. The VM's tablet spans the whole guest
 * desktop, and QEMU scales Console_N coordinates by that console's size. So a
 * point (x, y) on this display maps to desktop (ox + x, oy + y), which is sent as
 * (ox + x) * vmW / desktopW. Layout from --head-origin/--desktop, default: this
 * display to the right of the VM console. */
static void head_layout(guint vw, guint vh, int *ox, int *oy, guint *dw, guint *dh)
{
    *ox = vw; *oy = 0; *dw = vw + disp.cur.width; *dh = MAX(vh, disp.cur.height);
    if (opt.head_origin && strcmp(opt.head_origin, "auto")) sscanf(opt.head_origin, "%d,%d", ox, oy);
    if (opt.desktop && strcmp(opt.desktop, "auto")) sscanf(opt.desktop, "%ux%u", dw, dh);
}
static gboolean mouse_abs(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, guint x, guint y, gpointer d)
{
    if (fwd.mouse) {
        guint vw = qemu_dbus_display1_console_get_width(fwd.console), vh = qemu_dbus_display1_console_get_height(fwd.console);
        if (disp.cur.enabled && disp.cur.width && disp.cur.height && vw && vh) {
            int ox, oy; guint dw, dh;
            head_layout(vw, vh, &ox, &oy, &dw, &dh);
            int64_t X = (int64_t)ox + x, Y = (int64_t)oy + y;
            X = X < 0 ? 0 : X; Y = Y < 0 ? 0 : Y;
            x = (guint)MIN((uint64_t)X * vw / (dw ? dw : 1), vw - 1); y = (guint)MIN((uint64_t)Y * vh / (dh ? dh : 1), vh - 1);
        }
        qemu_dbus_display1_mouse_call_set_abs_position(fwd.mouse, x, y, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
        fwd.forwarded++;
    } else if (qmp.state == QMP_READY && disp.cur.enabled && disp.cur.width && disp.cur.height) {
        /* no VM console: the desktop is this display, or what --head-origin/--desktop describe */
        int ox, oy; guint dw, dh;
        head_layout(0, 0, &ox, &oy, &dw, &dh);
        int64_t X = MAX((int64_t)ox + x, 0), Y = MAX((int64_t)oy + y, 0);
        uint64_t ax = MIN((uint64_t)X * 0x7fff / (dw ? dw : 1), 0x7fff), ay = MIN((uint64_t)Y * 0x7fff / (dh ? dh : 1), 0x7fff);
        g_autofree char *e = g_strdup_printf("{\"type\":\"abs\",\"data\":{\"axis\":\"x\",\"value\":%" PRIu64 "}},"
                                             "{\"type\":\"abs\",\"data\":{\"axis\":\"y\",\"value\":%" PRIu64 "}}", ax, ay);
        qmp_events(e);
        fwd.forwarded++;
    }
    qemu_dbus_display1_mouse_complete_set_abs_position(o, inv); return TRUE;
}
static gboolean mouse_rel(QemuDBusDisplay1Mouse *o, GDBusMethodInvocation *inv, gint dx, gint dy, gpointer d)
{
    if (fwd.mouse) { qemu_dbus_display1_mouse_call_rel_motion(fwd.mouse, dx, dy, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL); fwd.forwarded++; }
    else if (qmp.state == QMP_READY) {
        g_autofree char *e = g_strdup_printf("{\"type\":\"rel\",\"data\":{\"axis\":\"x\",\"value\":%d}},"
                                             "{\"type\":\"rel\",\"data\":{\"axis\":\"y\",\"value\":%d}}", dx, dy);
        qmp_events(e);
        fwd.forwarded++;
    }
    qemu_dbus_display1_mouse_complete_rel_motion(o, inv); return TRUE;
}

static void export_closed(GDBusConnection *c, gboolean remote, GError *err, gpointer data)
{
    export_t *e = data;
    DBG("display client connection closed");
    g_ptr_array_remove(e->slot ? e->slot->exports : exports, e);
    g_clear_object(&e->mgr);
    g_clear_object(&e->console);
    g_clear_object(&e->mouse);
    g_clear_object(&e->conn);
    g_free(e);
}

static void export_vm_interfaces(QemuDBusDisplay1VM *vm)
{
    const char *vm_ifaces[3] = { NULL }; int nvi = 0;
    if (fwd.clip_to_qemu) vm_ifaces[nvi++] = "org.qemu.Display1.Clipboard";
    if (fwd.audio) vm_ifaces[nvi++] = "org.qemu.Display1.Audio";
    qemu_dbus_display1_vm_set_interfaces(vm, vm_ifaces);
}

static void export_audio(export_t *e)
{
    QemuDBusDisplay1Audio *au = qemu_dbus_display1_audio_skeleton_new();
    static const char *none[] = { NULL };
    qemu_dbus_display1_audio_set_interfaces(au, none);
    qemu_dbus_display1_audio_set_nsamples(au, qemu_dbus_display1_audio_get_nsamples(fwd.audio));
    g_signal_connect(au, "handle-register-out-listener", G_CALLBACK(audio_reg_out), NULL);
    g_signal_connect(au, "handle-register-in-listener", G_CALLBACK(audio_reg_in), NULL);
    GDBusObjectSkeleton *auo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Audio");
    g_dbus_object_skeleton_add_interface(auo, G_DBUS_INTERFACE_SKELETON(au));
    g_dbus_object_manager_server_export(e->mgr, auo);
    g_object_unref(au); g_object_unref(auo);
}

/* The Display1 objects on one client connection: port 0's (sd NULL: the console with keyboard and mouse, and the
 * VM's clipboard and audio when forwarded) or guest display slot sd's (L118 U6b-1: one console, head 0, showing the
 * slot; no input interface - the slot's keyboard and mouse are out of this unit's scope -, no clipboard or audio,
 * SetUIInfo unsupported). */
static void export_display1_for(GDBusConnection *conn, slot_disp_t *sd)
{
    static const char *con_ifaces[] = { "org.qemu.Display1.Keyboard", "org.qemu.Display1.Mouse", NULL };
    static const char *no_ifaces[] = { NULL };
    const qdp_scanout *s = sd ? &sd->cur : &disp.cur;
    export_t *e = g_new0(export_t, 1);
    e->slot = sd;
    e->conn = g_object_ref(conn);
    e->mgr = g_dbus_object_manager_server_new(DISPLAY1_ROOT);

    QemuDBusDisplay1VM *vm = qemu_dbus_display1_vm_skeleton_new();
    guint32 ids[] = { 0 };
    g_autofree char *uuid = g_uuid_string_random();
    g_object_set(vm, "name", opt.vm_name, "uuid", uuid,
                 "console-ids", g_variant_new_fixed_array(G_VARIANT_TYPE("u"), ids, 1, sizeof(guint32)), NULL);
    if (sd) qemu_dbus_display1_vm_set_interfaces(vm, no_ifaces);
    else export_vm_interfaces(vm);
    e->vm = vm;
    GDBusObjectSkeleton *vmo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/VM");
    g_dbus_object_skeleton_add_interface(vmo, G_DBUS_INTERFACE_SKELETON(vm));
    g_dbus_object_manager_server_export(e->mgr, vmo);
    g_object_unref(vm); g_object_unref(vmo);

    g_autofree char *label = sd ? g_strdup_printf("%s display %u", ops->name, sd->port) : g_strdup(ops->name);
    e->console = qemu_dbus_display1_console_skeleton_new();
    g_object_set(e->console, "label", label, "type", "Graphic", "head", 0u,
                 "width", s->enabled ? s->width : 0u,
                 "height", s->enabled ? s->height : 0u,
                 "device-address", "", "interfaces", sd ? no_ifaces : con_ifaces, NULL);
    g_signal_connect(e->console, "handle-register-listener", G_CALLBACK(handle_register_listener), sd);
    g_signal_connect(e->console, "handle-set-uiinfo", G_CALLBACK(sd ? handle_set_uiinfo_slot : handle_set_uiinfo), NULL);
    if (sd) {
        GDBusObjectSkeleton *co = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Console_0");
        g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(e->console));
        g_dbus_object_manager_server_export(e->mgr, co);
        g_object_unref(co);
        g_dbus_object_manager_server_set_connection(e->mgr, conn);
        g_signal_connect(conn, "closed", G_CALLBACK(export_closed), e);
        g_ptr_array_add(sd->exports, e);
        return;
    }
    QemuDBusDisplay1Keyboard *kbd = qemu_dbus_display1_keyboard_skeleton_new();
    g_signal_connect(kbd, "handle-press", G_CALLBACK(kbd_press), NULL);
    g_signal_connect(kbd, "handle-release", G_CALLBACK(kbd_release), NULL);
    QemuDBusDisplay1Mouse *mouse = qemu_dbus_display1_mouse_skeleton_new();
    qemu_dbus_display1_mouse_set_is_absolute(mouse, fwd.mouse ? qemu_dbus_display1_mouse_get_is_absolute(fwd.mouse) :
                                                    opt.qemu_qmp ? qmp.abs : TRUE);
    g_signal_connect(mouse, "handle-press", G_CALLBACK(mouse_press), NULL);
    g_signal_connect(mouse, "handle-release", G_CALLBACK(mouse_release), NULL);
    g_signal_connect(mouse, "handle-set-abs-position", G_CALLBACK(mouse_abs), NULL);
    g_signal_connect(mouse, "handle-rel-motion", G_CALLBACK(mouse_rel), NULL);
    GDBusObjectSkeleton *co = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Console_0");
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(e->console));
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(kbd));
    g_dbus_object_skeleton_add_interface(co, G_DBUS_INTERFACE_SKELETON(mouse));
    g_dbus_object_manager_server_export(e->mgr, co);
    e->mouse = mouse;
    g_object_unref(kbd); g_object_unref(co);

    if (fwd.clip_to_qemu) {
        QemuDBusDisplay1Clipboard *cl = qemu_dbus_display1_clipboard_skeleton_new();
        static const char *none[] = { NULL };
        qemu_dbus_display1_clipboard_set_interfaces(cl, none);
        g_signal_connect(cl, "handle-register", G_CALLBACK(cclip_register), NULL);
        g_signal_connect(cl, "handle-unregister", G_CALLBACK(cclip_unregister), NULL);
        g_signal_connect(cl, "handle-grab", G_CALLBACK(cclip_grab), NULL);
        g_signal_connect(cl, "handle-release", G_CALLBACK(cclip_release), NULL);
        g_signal_connect(cl, "handle-request", G_CALLBACK(cclip_request), NULL);
        GDBusObjectSkeleton *clo = g_dbus_object_skeleton_new(DISPLAY1_ROOT "/Clipboard");
        g_dbus_object_skeleton_add_interface(clo, G_DBUS_INTERFACE_SKELETON(cl));
        g_dbus_object_manager_server_export(e->mgr, clo);
        g_object_unref(cl); g_object_unref(clo);
    }
    if (fwd.audio) export_audio(e);

    g_dbus_object_manager_server_set_connection(e->mgr, conn);
    g_signal_connect(conn, "closed", G_CALLBACK(export_closed), e);
    g_ptr_array_add(exports, e);
}

static void export_display1(GDBusConnection *conn)
{
    export_display1_for(conn, NULL);
}

/* keep Console.Width/Height in sync with the mode */
static void exports_sink_scanout(sink_t *s)
{
    for (guint i = 0; i < exports->len; i++) {
        export_t *e = g_ptr_array_index(exports, i);
        qemu_dbus_display1_console_set_width(e->console, disp.cur.enabled ? disp.cur.width : 0);
        qemu_dbus_display1_console_set_height(e->console, disp.cur.enabled ? disp.cur.height : 0);
    }
}

static void exports_set_absolute(bool abs)
{
    for (guint i = 0; exports && i < exports->len; i++)
        qemu_dbus_display1_mouse_set_is_absolute(((export_t *)g_ptr_array_index(exports, i))->mouse, abs);
}

/* ------------------------------------------------ guest display slots (L118 U6b-1, DISP-SLOT-EXPORT-01)
 * Each slot the plugin exports is shown like port 0 on the Display1 side (listener_send_scanout / _update, the same
 * ScanoutMap memfd + UpdateMap, Disable while it shows nothing), from its own scanout: qdp v5 get_scanout_port(k),
 * fetched after each frame_ready_port(k) batch.  A FLIP to another buffer of the same mode re-points the ScanoutMap
 * listeners (scanout-flip.h), a mode change re-sends the scanout and the consoles' Width / Height. */

/* Take slot sd's new scanout; true when the mode changed (the next update covers everything). */
static bool slot_set_mode(slot_disp_t *sd, const qdp_scanout *now)
{
    const enum qdp_scanout_change ch = qdp_scanout_classify(&sd->cur, now);
    if (ch == QDP_SC_SAME) return false;
    if (ch == QDP_SC_FLIP) {
        uint8_t *pix = qdp_scanout_maps_get(&sd->maps, now);
        if (pix) {
            sd->pix = pix;
            sd->cur = *now;
            for (guint i = 0; i < sd->listeners->len; i++) {
                listener_t *l = g_ptr_array_index(sd->listeners, i);
                /* R4: one in flight (its result not known yet): the new buffer is owed after it */
                if (l->mapped || l->busy) listener_send_scanout(l);
            }
            return false;
        }
    }
    qdp_scanout_maps_clear(&sd->maps);
    sd->pix = NULL;
    sd->cur = *now;
    if (now->enabled && !(sd->pix = qdp_scanout_maps_get(&sd->maps, now))) sd->cur.enabled = false;
    LOG("slot %u scanout %s %ux%u stride %u fmt 0x%x", sd->port, sd->cur.enabled ? "on" : "off", now->width,
        now->height, now->stride, now->pixman_format);
    for (guint i = 0; i < sd->listeners->len; i++) listener_send_scanout(g_ptr_array_index(sd->listeners, i));
    for (guint i = 0; i < sd->exports->len; i++) {
        export_t *e = g_ptr_array_index(sd->exports, i);
        qemu_dbus_display1_console_set_width(e->console, sd->cur.enabled ? sd->cur.width : 0);
        qemu_dbus_display1_console_set_height(e->console, sd->cur.enabled ? sd->cur.height : 0);
    }
    return true;
}

/* main loop: slot sd's frame_ready_port() batch -> get_scanout_port -> its listeners.  L118 U6b-1 R4: while a custody
 * listener holds the scanout it was sent, nothing is fetched; the batch (latest seq, union of the damage) waits in
 * hs_* and slot_custody_changed() takes it after the release, as disp_take_frame() under disp.zc_wait */
static void slot_take_frame(slot_disp_t *sd)
{
    if (slot_custody_held(sd)) return;
    pthread_mutex_lock(&hs_lock);
    bool frame = sd->hs_frame, full = sd->hs_full;
    uint64_t seq = sd->hs_seq;
    uint32_t x0 = sd->hs_x0, y0 = sd->hs_y0, x1 = sd->hs_x1, y1 = sd->hs_y1;
    sd->hs_frame = sd->hs_full = false;
    pthread_mutex_unlock(&hs_lock);
    if (!frame) return;
    qdp_scanout now;
    memset(&now, 0, sizeof(now));
    now.fd = -1;
    if (!v5.get_scanout_port || !v5.get_scanout_port(priv, sd->port, &now)) return;
    if (slot_set_mode(sd, &now)) full = true;
    sd->seq = seq;
    if (!sd->cur.enabled) return;
    uint32_t W = sd->cur.width, H = sd->cur.height;
    if (full) { x0 = 0; y0 = 0; x1 = W; y1 = H; }
    x1 = MIN(x1, W); y1 = MIN(y1, H);
    if (x0 < x1 && y0 < y1)
        for (guint i = 0; i < sd->listeners->len; i++)
            listener_send_update(g_ptr_array_index(sd->listeners, i), x0, y0, x1 - x0, y1 - y0);
    sd->frames++;
}

static void slots_take_frames(void)
{
    for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX; k++)
        if (slot_disps[k]) slot_take_frame(slot_disps[k]);
}

/* qdp v5 host service: any plugin thread; batched per port like frame_ready() (hs), the main loop fetches */
static void host_frame_ready_port(void *h, uint32_t port, const qdp_frame_info *f)
{
    slot_disp_t *sd = port < QDP_DISPLAY_PORTS_MAX ? __atomic_load_n(&slot_disps[port], __ATOMIC_ACQUIRE) : NULL;
    if (!sd || !f) {                   /* port 0 (frame_ready's), a port beyond the device's, or no export */
        __atomic_add_fetch(&slot_frame_drops, 1, __ATOMIC_RELAXED);
        return;
    }
    pthread_mutex_lock(&hs_lock);
    bool kick = !sd->hs_frame;
    if (f->w == 0 || f->h == 0) sd->hs_full = true;
    else if (!sd->hs_frame) { sd->hs_x0 = f->x; sd->hs_y0 = f->y; sd->hs_x1 = f->x + f->w; sd->hs_y1 = f->y + f->h; }
    else {
        sd->hs_x0 = MIN(sd->hs_x0, f->x); sd->hs_y0 = MIN(sd->hs_y0, f->y);
        sd->hs_x1 = MAX(sd->hs_x1, f->x + f->w); sd->hs_y1 = MAX(sd->hs_y1, f->y + f->h);
    }
    sd->hs_seq = f->seq; sd->hs_frame = true;
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

/* ------------------------------------------------ the slots' cursor planes (L152 DISP-SLOT-CURSOR-01, qdp v6)
 * Reference (apple-virgl analysis/20261219-L152-HDMI-TV-CURSOR-PRESENT-FIX-CANDIDATE.md section 2): a display port's
 * cursor glyph, visibility and position are that port's (APVCmdDisplayCursorGlyph display_index, the port's shared
 * state +0xe00, its 0x1220 doorbell), presented on that port's output and independent of its frames (QEMU apple-gfx.m:
 * a cursor-only change is no new frame).  Here, as port 0's cursor_update / listener_send_cursor: CursorDefine when the
 * image changes (serial), MouseSet(top-left + hotspot) when anything changes, to the slot's own listeners only; the
 * slot's frames, its custody and its fetches are not involved.  A slot cursor without an image (a new serial, pixels
 * NULL, or one larger than 1024x1024) presents nothing (qdp_cursor): its MouseSet says not visible until an image. */
static void slot_listener_send_cursor(listener_t *l, bool define)
{
    const slot_cursor_t *c = &l->slot->cursor;
    if (l->retiring || !l->proxy) return;   /* L118 D-U6B-ORDERLY-CUSTODY-RACE: nothing is sent after its Off */
    if (define && c->img)
        qemu_dbus_display1_listener_call_cursor_define(l->proxy, c->w, c->h, c->hot_x, c->hot_y,
            g_variant_new_from_bytes(G_VARIANT_TYPE_BYTESTRING, c->img, TRUE),
            G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
    qemu_dbus_display1_listener_call_mouse_set(l->proxy, c->x + (int32_t)c->hot_x, c->y + (int32_t)c->hot_y,
        c->visible && c->img, G_DBUS_CALL_FLAGS_NONE, DBUS_TIMEOUT, NULL, NULL, NULL);
}

/* main loop: slot sd's cursor_changed_port() batch -> get_cursor_port -> its listeners */
static void slot_cursor_update(slot_disp_t *sd)
{
    qdp_cursor c;
    memset(&c, 0, sizeof(c));
    if (!v6.get_cursor_port || !v6.get_cursor_port(priv, sd->port, &c)) return;
    slot_cursor_t *k = &sd->cursor;
    bool define = !k->have || c.serial != k->serial;
    if (define) {
        g_clear_pointer(&k->img, g_bytes_unref);
        if (c.pixels && c.width && c.height && c.width <= 1024 && c.height <= 1024)
            k->img = g_bytes_new(c.pixels, (size_t)c.width * c.height * 4);
        k->w = c.width; k->h = c.height; k->hot_x = c.hot_x; k->hot_y = c.hot_y; k->serial = c.serial;
    }
    bool changed = define || c.visible != k->visible || c.x != k->x || c.y != k->y;
    k->visible = c.visible; k->x = c.x; k->y = c.y; k->have = true;
    if (!changed) return;
    for (guint i = 0; i < sd->listeners->len; i++) slot_listener_send_cursor(g_ptr_array_index(sd->listeners, i), define);
    sd->cursor_sent++;
}

static void slots_take_cursors(void)
{
    for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX; k++) {
        slot_disp_t *sd = slot_disps[k];
        if (!sd) continue;
        pthread_mutex_lock(&hs_lock);
        bool cursor = sd->hs_cursor;
        sd->hs_cursor = false;
        pthread_mutex_unlock(&hs_lock);
        if (cursor) slot_cursor_update(sd);
    }
}

/* qdp v6 host service: any plugin thread; batched per port like cursor_changed() (hs), the main loop fetches */
static void host_cursor_changed_port(void *h, uint32_t port)
{
    slot_disp_t *sd = port < QDP_DISPLAY_PORTS_MAX ? __atomic_load_n(&slot_disps[port], __ATOMIC_ACQUIRE) : NULL;
    if (!sd) {                         /* port 0 (cursor_changed's), a port beyond the device's, or no export */
        __atomic_add_fetch(&slot_cursor_drops, 1, __ATOMIC_RELAXED);
        return;
    }
    pthread_mutex_lock(&hs_lock);
    bool kick = !sd->hs_cursor;        /* as port 0's: a frame the slot's custody holds back does not hold the cursor */
    sd->hs_cursor = true; sd->cursor_calls++;
    pthread_mutex_unlock(&hs_lock);
    if (kick) wake_main();
}

/* After setup() and the initial get_scanout(): ask the plugin for every port 1 .. QDP_DISPLAY_PORTS_MAX - 1 once
 * (qdp.h v5); each port it answers is a slot whose frames it exports, served on DIR/display<k>.sock by
 * setup_display1().  Only with --display-slot-p2p. */
static void slots_initial(void)
{
    if (!opt.display_slot_p2p) return;
    if (!v5.get_scanout_port) {
        LOG("--display-slot-p2p %s: plugin %s (ABI %u) has no get_scanout_port: no display slot is exported",
            opt.display_slot_p2p, ops->name, abi);
        return;
    }
    unsigned n = 0;
    for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX; k++) {
        qdp_scanout now;
        memset(&now, 0, sizeof(now));
        now.fd = -1;
        if (!v5.get_scanout_port(priv, k, &now)) continue;
        slot_disp_t *sd = g_new0(slot_disp_t, 1);
        sd->port = k;
        sd->path = g_strdup_printf("%s/display%u.sock", opt.display_slot_p2p, k);
        sd->listeners = g_ptr_array_new();
        sd->exports = g_ptr_array_new();
        sd->maps.map = disp_mmap; sd->maps.unmap = disp_munmap; sd->maps.page = sysconf(_SC_PAGESIZE);
        sd->cur.fd = -1;
        slot_set_mode(sd, &now);
        __atomic_store_n(&slot_disps[k], sd, __ATOMIC_RELEASE);
        n++;
    }
    if (!n) LOG("--display-slot-p2p %s: plugin %s exports no display slot", opt.display_slot_p2p, ops->name);
}

static gboolean on_new_connection(GDBusServer *srv, GDBusConnection *conn, gpointer data)
{
    slot_disp_t *sd = data;
    if (sd) LOG("display client connected (p2p, slot %u)", sd->port);
    else LOG("display client connected (p2p)");
    export_display1_for(conn, sd);
    return TRUE;
}

static void setup_display1(void)
{
    g_autoptr(GError) err = NULL;
    if (opt.display_p2p) {
        unlink(opt.display_p2p);
        g_autofree char *addr = g_strdup_printf("unix:path=%s", opt.display_p2p);
        g_autofree char *guid = g_dbus_generate_guid();
        GDBusServer *srv = g_dbus_server_new_sync(addr, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &err);
        if (!srv) { LOG("display p2p server: %s", err->message); host_log_exit(1); }
        g_signal_connect(srv, "new-connection", G_CALLBACK(on_new_connection), NULL);
        g_dbus_server_start(srv);
        LOG("Display1 p2p: %s", addr);
    }
    /* L118 U6b-1: one p2p server per exported slot (slots_initial) */
    for (uint32_t k = 1; k < QDP_DISPLAY_PORTS_MAX; k++) {
        slot_disp_t *sd = slot_disps[k];
        if (!sd) continue;
        g_autoptr(GError) serr = NULL;
        unlink(sd->path);
        g_autofree char *addr = g_strdup_printf("unix:path=%s", sd->path);
        g_autofree char *guid = g_dbus_generate_guid();
        GDBusServer *srv = g_dbus_server_new_sync(addr, G_DBUS_SERVER_FLAGS_NONE, guid, NULL, NULL, &serr);
        if (!srv) { LOG("display slot %u p2p server: %s", k, serr->message); host_log_exit(1); }
        g_signal_connect(srv, "new-connection", G_CALLBACK(on_new_connection), sd);
        g_dbus_server_start(srv);
        LOG("Display1 p2p slot %u: %s", k, addr);
    }
    if (opt.display_bus) {
        GDBusConnection *bus = g_dbus_connection_new_for_address_sync(opt.display_bus,
            G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION,
            NULL, NULL, &err);
        if (!bus) { LOG("display bus %s: %s", opt.display_bus, err->message); host_log_exit(1); }
        export_display1(bus);
        g_bus_own_name_on_connection(bus, opt.display_name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
        LOG("Display1 bus: %s as %s", opt.display_bus, opt.display_name);
    }
}

/* The display core's sinks and Display1 lists and the main loop's wake (frame_ready / cursor_changed), as main sets
 * them up before the plugin is loaded; harnesses that include this file call it too. */
static void display_init(void)
{
    listeners = g_ptr_array_new();
    exports = g_ptr_array_new();
    disp.sinks = g_ptr_array_new();
    static sink_t display1_sink = { "display1", display1_sink_scanout, display1_sink_update, NULL, display1_sink_flip };
    static sink_t console_props_sink = { "console-props", exports_sink_scanout, NULL };
    g_ptr_array_add(disp.sinks, &console_props_sink);
    g_ptr_array_add(disp.sinks, &display1_sink);
    wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wake_fd < 0) { LOG("eventfd: %s", strerror(errno)); host_log_exit(1); }
    g_unix_fd_add(wake_fd, G_IO_IN, wake_cb, NULL);
}

/* ------------------------------------------------------------------ main */
static void usage(void)
{
    fprintf(stderr,
        "usage: qdev-host --plugin FILE.so --socket PATH [options]\n"
        "  --plugin-args STR        plugin options (e.g. edid=file,vram=16)\n"
        "  --display-p2p PATH       org.qemu.Display1 peer-to-peer server socket\n"
        "  --display-slot-p2p DIR   one more such server per guest display slot k the plugin exports (qdp v5\n"
        "                           get_scanout_port): DIR/display<k>.sock, one Console (head 0) showing slot k,\n"
        "                           no keyboard/mouse/clipboard/audio (display-ports=N: k = 1..N-1)\n"
        "  --display-bus ADDR       join a message bus (unix:path=...) and own --display-name\n"
        "  --display-name NAME      bus name (default org.qemu, what QSM Direct expects)\n"
        "  --vm-name NAME           Display1.VM.Name\n"
        "  --dump-dir DIR           where SIGUSR1 writes qdev-fb-N.ppm (default .)\n"
        "  --fps N                  damage poll rate while the picture changes (default 30)\n"
        "  --idle-fps N             poll rate after --idle-after seconds without changes (default 10; 0 = off)\n"
        "  --idle-after S           seconds without changes before dropping to --idle-fps (default 2)\n"
        "  --kms /dev/dri/cardN[:CONNECTOR]  scan the device out on a real monitor (DRM master needed); several\n"
        "                           instances may name one connector: the start takes the panel from the owner in\n"
        "                           display-owner, qdev-panelctl moves it (control: panel take|release|status)\n"
        "  --kms-standby            open the --kms connector without taking the panel\n"
        "  --panel-id ID            this instance's id in display-owner (default: the VMID from the --control\n"
        "                           directory /run/qdev-host/<vmid>-<dev>/, else from --vm-name VM<vmid>-...)\n"
        "  --on-connect CMD / --on-disconnect CMD  run when the KMS connector's status changes\n"
        "  --qemu-display ADDR      the VM's own Display1 (unix:path=...) to forward keyboard/mouse to\n"
        "  --qemu-display-dest NAME bus name there (default org.qemu; empty for p2p)\n"
        "  --qemu-console N         console index there (default 0)\n"
        "  --head-origin X,Y|auto   where this display sits on the guest desktop (default: right of the VM console)\n"
        "  --desktop WxH|auto       guest desktop size for pointer mapping (default: VM console + this display)\n"
        "  --qemu-qmp PATH          the VM's QMP socket: forward keyboard/mouse with input-send-event\n"
        "  --vm-qmp PATH            a QMP socket of the VM (not the --qemu-qmp one): a control-socket reload\n"
        "                           under an attached guest stops its vCPUs (stop .. cont) around the reload\n"
        "                           (for VMs without a graphic console; --qemu-display wins if both are given)\n"
        "  --control PATH           control socket for automation: screendump FILE | frame | stats |\n"
        "                           uiinfo W H [WMM HMM] | abi | swap ARG | reload PATH [--reset] [--allow-guest-gpu-loss] [--allow-unflushed] [--vm-paused] | backend |\n"
        "                           panel take|release|status\n"
        "  --kms-copy               force the copy path (no udmabuf zero-copy)\n"
        "  --stats-interval S       print stats every S seconds (SIGUSR2 prints them once)\n"
        "  -v                       verbose\n"
        "env QDEV_CPU_AFFINITY=off|CPULIST|cluster: hybrid Intel CPUs default to the P-cores, asymmetric\n"
        "    cpu_capacity hosts to one cache group of the max-capacity CPUs (see README)\n"
        "env QDEV_PANEL_OWNER_FILE (default %s), QDEV_PANEL_SOCKETS (default\n"
        "    %s, %%v = a VMID): the --kms panel's owner record and the other instances' sockets\n",
        PANEL_OWNER_FILE_DEFAULT, PANEL_SOCKETS_DEFAULT);
    host_log_exit(2);
}

/* The device process takes over QEMU's role for the device: raise the soft
 * NOFILE limit to the hard one as QEMU does at startup (os-posix.c
 * os_setup_limits). A GPU plugin keeps an fd per guest-RAM alias and per
 * imported buffer; with a 1024 soft limit it runs out where the same device
 * inside QEMU did not. */
static void setup_limits(void)
{
    struct rlimit nofile;

    if (getrlimit(RLIMIT_NOFILE, &nofile) < 0) {
        LOG("unable to query NOFILE limit: %s", strerror(errno));
        return;
    }
    if (nofile.rlim_cur == nofile.rlim_max) {
        return;
    }
    nofile.rlim_cur = nofile.rlim_max;
    if (setrlimit(RLIMIT_NOFILE, &nofile) < 0) {
        LOG("unable to set NOFILE limit: %s", strerror(errno));
    }
}

/* On a hybrid Intel CPU, run the device process on the performance cores. A GPU
 * plugin's translator thread (uniq-vgpu's P0) is on the guest's per-frame
 * critical path, and under load the scheduler puts it and the plugin's other
 * threads on the E-cores for a large share of their time. On a host with
 * asymmetric cpu_capacity (arm64 big.LITTLE / DynamIQ: the X2 Elite) run it on
 * one cache group of the max-capacity CPUs (L165: one fast cluster beat both).
 * Called before any thread exists, so every host and plugin thread inherits the
 * set. A process that is already restricted (taskset, a launcher, a cgroup
 * cpuset) keeps its set; other CPUs are left alone. QDEV_CPU_AFFINITY=off
 * disables this, QDEV_CPU_AFFINITY=CPULIST sets that list on any host,
 * QDEV_CPU_AFFINITY=cluster the group rule on any host. The decision and its
 * log line are cpu-affinity.h's (cpu_affinity_plan, on the real /sys here). */
static void setup_cpu_affinity(void)
{
    cpu_affinity_plan_t p;
    char have[CPU_AFFINITY_TEXT];
    cpu_set_t cur;
    bool queried = sched_getaffinity(0, sizeof(cur), &cur) == 0;
    int query_errno = errno;

    cpu_affinity_plan("", getenv("QDEV_CPU_AFFINITY"), queried ? &cur : NULL, query_errno,
                      sysconf(_SC_NPROCESSORS_ONLN), &p);
    if (!p.set) {
        if (p.msg[0]) LOG("%s", p.msg);
        return;
    }
    if (sched_setaffinity(0, sizeof(p.want), &p.want) < 0 || sched_getaffinity(0, sizeof(cur), &cur) < 0) {
        LOG("cpu affinity %s (%s): %s", p.list, p.why, strerror(errno));
        return;
    }
    cpu_affinity_format_list(&cur, have, sizeof(have));
    LOG("cpu affinity %s (%s)", have, p.why);
}

/* In-process REAL-renderer reload (uniq-vgpu: `reload <libmlapi.so> --reset`)
 * dlmopen(LM_ID_NEWLM)s a new libmlapi into a fresh link-map namespace.  When a
 * drop-in malloc (mimalloc/jemalloc/tcmalloc) is LD_PRELOADed -- as the shipped
 * bundles do -- it interposes malloc ONLY in the base namespace.  The dlmopen
 * also grows the process TLS module count; glibc's pthread stack cache then holds
 * exited threads whose dtv was allocated by the preloaded malloc, and on the next
 * pthread_create (the new libmlapi's vkCreateDevice spawning RADV threads) glibc
 * reuses such a cached stack and frees that stale dtv through its own INTERNAL
 * free (__GI___libc_free, not routed through the preload) -> the preloaded
 * allocator's chunk reaches glibc's free() -> "free(): invalid pointer" SIGABRT.
 * (This is the live-only gate-(d) crash: reproduced off-VM only with the bundle's
 * mimalloc preload, never under plain glibc.)  Disabling the glibc thread-stack
 * cache (glibc.pthread.stack_cache_size=0) removes the reuse, so each exited
 * thread's stack+dtv is released by the allocator that made it and nothing
 * crosses the dlmopen boundary.  The tunable is parsed once at libc init, before
 * main(), so set it and re-exec BEFORE any thread or allocation that matters.
 * Scoped to a preloaded foreign allocator so an ordinary launch is untouched. */
static void ensure_reload_safe_allocator_env(char **argv)
{
    static const char KEY[] = "glibc.pthread.stack_cache_size";
    const char *preload = getenv("LD_PRELOAD");
    const char *tun = getenv("GLIBC_TUNABLES");
    char buf[4096];

    if (!preload || !(strstr(preload, "mimalloc") || strstr(preload, "jemalloc") ||
                      strstr(preload, "tcmalloc"))) {
        return;   /* no foreign allocator interposed: glibc stack cache is safe */
    }
    if (tun && strstr(tun, KEY)) {
        return;   /* already set (incl. our own re-exec): do not loop */
    }
    if (tun && *tun) {
        snprintf(buf, sizeof(buf), "%s:%s=0", tun, KEY);
    } else {
        snprintf(buf, sizeof(buf), "%s=0", KEY);
    }
    setenv("GLIBC_TUNABLES", buf, 1);
    execv("/proc/self/exe", argv);
    /* execv returns only on failure: run on without it (reload may then abort). */
    fprintf(stderr, "[qdev-host][WARN] re-exec to set %s=0 failed: %s; the "
            "in-process renderer reload can abort under the preloaded allocator\n",
            KEY, strerror(errno));
}

/* the start, after the options: the sinks, the --kms panel, the plugin, the guest's device (vfio-user socket), the
 * display services and the control socket; then main runs the loop.  (L124 D-KMS-OPEN-BEFORE-VFU: one function, so
 * tools/panel-handover-test.c starts an instance in this very order; not "host_start": tools/display1-slot-test.c and
 * tools/disp-xproc-test.c have helpers of that name, and display1-slot-test includes this file.) */
static void host_main_start(void)
{
    display_init();
    if (opt.kms) {
        kms = kms_new(opt.kms, opt.verbose);   /* L124 D-KMS-OPEN-BEFORE-VFU: opened by kms_attach's KX_PROBE */
        kms_attach();                          /* PANEL-HANDOVER-01: takes the panel unless --kms-standby */
    }
    dma_map = g_hash_table_new_full(g_int64_hash, g_int64_equal, NULL, g_free);
    load_plugin();
    kms_negotiate_zero_copy();
    /* L124 D-KMS-OPEN-BEFORE-VFU: the control socket, then the vfio-user socket (vfu_create_ctx binds it before the
     * plugin's setup waits, at most KMS_PROBE_EDID_WAIT_MS, for the card's EDID); clients are served from the main loop */
    setup_control();
    setup_vfu();
    disp_initial();
    slots_initial();                           /* L118 U6b-1: the slots whose frames the plugin exports */
    setup_input_forwarding();
    setup_qmp();
    setup_display1();
    if (!PLUGIN_DAMAGE) g_timeout_add(1000 / opt.fps, disp_tick, NULL);   /* else frame_ready() drives the sinks */
    if (abi >= 2 && ops->tick && ops->tick_ms) g_timeout_add(ops->tick_ms, plugin_tick, NULL);
    g_unix_signal_add(SIGUSR1, on_sigusr1, NULL);
    g_unix_signal_add(SIGUSR2, on_sigusr2, NULL);
    g_unix_signal_add(SIGTERM, on_term, NULL);
    g_unix_signal_add(SIGINT, on_term, NULL);
    if (opt.stats_interval > 0) g_timeout_add_seconds(opt.stats_interval, on_stats_timer, NULL);
}

int main(int argc, char **argv)
{
    ensure_reload_safe_allocator_env(argv);
    host_log_bootstrap();
    static const struct option lopts[] = {
        { "plugin", 1, 0, 'p' }, { "socket", 1, 0, 's' }, { "plugin-args", 1, 0, 'a' },
        { "display-p2p", 1, 0, 'P' }, { "display-bus", 1, 0, 'B' }, { "display-name", 1, 0, 'N' },
        { "vm-name", 1, 0, 'V' }, { "dump-dir", 1, 0, 'D' }, { "fps", 1, 0, 'f' }, { "verbose", 0, 0, 'v' },
        { "kms", 1, 0, 'K' }, { "on-connect", 1, 0, 1 }, { "on-disconnect", 1, 0, 2 },
        { "qemu-display", 1, 0, 'Q' }, { "qemu-display-dest", 1, 0, 3 }, { "qemu-console", 1, 0, 4 },
        { "stats-interval", 1, 0, 'S' }, { "idle-fps", 1, 0, 5 }, { "idle-after", 1, 0, 6 },
        { "head-origin", 1, 0, 7 }, { "desktop", 1, 0, 8 }, { "kms-copy", 0, 0, 9 }, { "control", 1, 0, 10 },
        { "qemu-qmp", 1, 0, 11 }, { "vm-qmp", 1, 0, 12 }, { "kms-standby", 0, 0, 13 }, { "panel-id", 1, 0, 14 },
        { "display-slot-p2p", 1, 0, 15 }, { "help", 0, 0, 'h' }, { 0 }
    };
    setup_limits();
    setup_cpu_affinity();
    host_log_activate();
    int c;
    while ((c = getopt_long(argc, argv, "p:s:a:P:B:N:V:D:f:K:Q:S:vh", lopts, NULL)) != -1) {
        switch (c) {
        case 'p': opt.plugin = optarg; break;      case 's': opt.socket = optarg; break;
        case 'a': opt.plugin_args = optarg; break; case 'P': opt.display_p2p = optarg; break;
        case 'B': opt.display_bus = optarg; break; case 'N': opt.display_name = optarg; break;
        case 'V': opt.vm_name = optarg; break;     case 'D': opt.dump_dir = optarg; break;
        case 'f': opt.fps = atoi(optarg); break;   case 'v': opt.verbose = true; break;
        case 'K': opt.kms = optarg; break;         case 1: opt.on_connect = optarg; break;
        case 2: opt.on_disconnect = optarg; break; case 'Q': opt.qemu_display = optarg; break;
        case 3: opt.qemu_display_dest = optarg; break; case 4: opt.qemu_console = atoi(optarg); break;
        case 'S': opt.stats_interval = atoi(optarg); break;
        case 5: opt.idle_fps = atoi(optarg); break; case 6: opt.idle_after = atoi(optarg); break;
        case 7: opt.head_origin = optarg; break;   case 8: opt.desktop = optarg; break;
        case 9: opt.kms_copy = true; break;
        case 10: opt.control = optarg; break;      case 11: opt.qemu_qmp = optarg; break;
        case 12: opt.vm_qmp = optarg; break;
        case 13: opt.kms_standby = true; break;    case 14: opt.panel_id = optarg; break;
        case 15: opt.display_slot_p2p = optarg; break;
        default: usage();
        }
    }
    if (!opt.plugin || !opt.socket || opt.fps < 1 || opt.fps > 240) usage();
    host_main_start();
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    host_log_finish();
    return 0;
}
