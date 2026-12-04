/*
 * uvg-shim.c - uniq-vgpu.so, the FROZEN shim of the uniq-vgpu plugin (UD-1 H-A, W6a; apple-virgl
 * analysis/20261203-FIX-CANDIDATE-UD1-HOST-SHIM.md section 2).
 *
 * qdev-host copies a plugin's qdp ops once, loads it RTLD_NODELETE and never unloads it, and libvfio-user keeps the
 * BAR0 and INTx callbacks the device registered for the life of the context.  So this file holds only what those
 * pointers reach: the qdp ops table (every op a forwarder), the two libvfio-user trampolines, the guest RAM region
 * registry, the core loader, the core-reload orchestrator with its rollback and the control dispatch.  All device
 * logic is in a CORE (uniq-vgpu-core.so, uvg-core.h) that a reload replaces under a live guest.
 *
 * Plugin args: core=PATH names the core to load at setup (default: uniq-vgpu-core.so next to this file); every other
 * arg goes to the core unchanged.
 *
 * Reload: "reload core:PATH[,OPTS] [--reset]" on the qdev-host control socket (qdp v4 reload; the host's attached-guest
 * guard, vCPU stop and quiesce bracket apply as for a libmlapi reload), or "core --quiesced --vm-stopped reload
 * core:PATH" (qdp v5 control).  A reload PATH without "core:" is the active core's libmlapi reload, unchanged.
 *
 * Threads: qdev-host calls every op and libvfio-user every trampoline on its one main loop, so the active core can be
 * switched between two of those calls with plain stores.  Core and QMetal threads never call the shim.
 *
 * Frozen: a later core gets no new shim service without a cold restart (uvg-core.h).  The loader refuses a core it
 * could never unload (DF_STATIC_TLS, DF_1_NODELETE: D-RELOAD-VKCTX) before it is mapped.  Cores are loaded RTLD_LOCAL
 * without RTLD_DEEPBIND: their internal symbols are hidden (bound at link time, so co-resident copies cannot cross-
 * bind), and DEEPBIND would bind a core's malloc/free and libvfio-user calls into its own dependency scope ahead of
 * the process's (the DEEPBIND allocator lesson, uniq-vgpu.c pvg_vt_can_suspend).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "uvg-core.h"
#include "uvg-record.h"
#include "uvg-elf.h"
#include "qdp-stderr.h"
#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <link.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>

#ifdef UVG_SHIM_TEST_FAULTS
/* TEST ONLY (the shim's test build, never shipped): one-shot allocation faults under UVG_TEST_FAULT_DIR, as the cores'
 * (shim_core_alloc, shim_registry_grow, shim_control_args, shim_default_alloc: the default core's path). */
static bool shim_test_fault(const char *point)
{
    const char *dir = getenv("UVG_TEST_FAULT_DIR");
    char path[512];

    if (!dir) {
        return false;
    }
    snprintf(path, sizeof(path), "%s/%s", dir, point);
    return unlink(path) == 0;
}
#define SHIM_TEST_FAULT(point) shim_test_fault(point)
#include "shim_outcome_faults.h"
static void shim_test_hold_frame(void)
{
    char path[512];
    const char *dir;
    if (!shim_test_fault("shim_hold_frame")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_release_frame", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
#define SHIM_TEST_HOLD_FRAME() shim_test_hold_frame()
static void shim_test_hold_lock(void)
{
    char path[512];
    const char *dir;
    int fd;
    if (!shim_test_fault("shim_hold_lock")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_lock_held", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/shim_release_lock", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
#define SHIM_TEST_HOLD_LOCK() shim_test_hold_lock()
static void shim_test_mark_lock_busy(void)
{
    char path[512];
    const char *dir;
    int fd;
    if (!shim_test_fault("shim_mark_lock_busy")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_lock_busy_seen", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
}
#define SHIM_TEST_MARK_LOCK_BUSY() shim_test_mark_lock_busy()
static void shim_test_hold_precheck(void)
{
    char path[512];
    const char *dir, *which;
    int fd;
    if (shim_test_fault("shim_precheck_a")) which = "a";
    else if (shim_test_fault("shim_precheck_b")) which = "b";
    else return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_precheck_%s_held", dir, which);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/shim_precheck_%s_release", dir, which);
    while (access(path, F_OK) != 0) usleep(1000);
}
#define SHIM_TEST_HOLD_PRECHECK() shim_test_hold_precheck()
static void shim_test_hold_rejected_frame(void)
{
    char path[512];
    const char *dir;
    int fd;
    if (!shim_test_fault("shim_hold_rejected_frame")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_rejected_frame_seen", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/shim_release_rejected_frame", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
#define SHIM_TEST_HOLD_REJECTED_FRAME() shim_test_hold_rejected_frame()
static bool shim_test_hold_notifier(void)
{
    char path[512];
    const char *dir;
    int fd;
    if (!shim_test_fault("shim_hold_notify")) return false;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_notify_held", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/shim_notify_release", dir);
    while (access(path, F_OK) != 0) usleep(1000);
    return true;
}
static void shim_test_notifier_done(void)
{
    char path[512];
    const char *dir = getenv("UVG_TEST_FAULT_DIR");
    int fd;
    snprintf(path, sizeof(path), "%s/shim_notify_done", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
}
static void shim_test_hold_notifier_reference(void)
{
    char path[512];
    const char *dir;
    int fd;
    if (!shim_test_fault("shim_hold_notify_ref")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    snprintf(path, sizeof(path), "%s/shim_notify_ref_held", dir);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    snprintf(path, sizeof(path), "%s/shim_notify_ref_release", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
#define SHIM_TEST_HOLD_NOTIFIER() shim_test_hold_notifier()
#define SHIM_TEST_NOTIFIER_DONE() shim_test_notifier_done()
#define SHIM_TEST_HOLD_NOTIFY_REF() shim_test_hold_notifier_reference()
static void shim_test_marker(const char *name)
{
    const char *dir = getenv("UVG_TEST_FAULT_DIR");
    char path[512];
    int fd;
    if (!dir) return;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    fd = open(path, O_WRONLY | O_CREAT | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
}
static void shim_test_pause_logger(void)
{
    char path[512];
    const char *dir;
    if (!shim_test_fault("shim_hold_logger")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    shim_test_marker("shim_logger_held");
    snprintf(path, sizeof(path), "%s/shim_release_logger", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
static void shim_test_pause_log_admitted(void)
{
    char path[512];
    const char *dir;
    if (!shim_test_fault("shim_pause_log_admitted")) return;
    dir = getenv("UVG_TEST_FAULT_DIR");
    shim_test_marker("shim_log_admitted_held");
    snprintf(path, sizeof(path), "%s/shim_release_log_admitted", dir);
    while (access(path, F_OK) != 0) usleep(1000);
}
static void shim_test_log_sink_failure(uint64_t serial, int level)
{
    if (serial == 1 && level == 2 && shim_test_fault("shim_mark_sink_failure"))
        shim_test_marker("shim_logger_sink_failed");
}
#define SHIM_TEST_PAUSE_LOGGER() shim_test_pause_logger()
#define SHIM_TEST_PAUSE_LOG_ADMITTED() shim_test_pause_log_admitted()
#define SHIM_TEST_LOG_SINK_FAILURE(serial, level) shim_test_log_sink_failure(serial, level)
#define SHIM_TEST_LOG_SHUTDOWN() shim_test_marker("shim_logger_shutdown")
#else
#define SHIM_TEST_FAULT(point) false
#define SHIM_TEST_CORRUPT_RESULT(result) ((void)0)
#define SHIM_TEST_HOLD_FRAME() ((void)0)
#define SHIM_TEST_HOLD_LOCK() ((void)0)
#define SHIM_TEST_MARK_LOCK_BUSY() ((void)0)
#define SHIM_TEST_HOLD_PRECHECK() ((void)0)
#define SHIM_TEST_HOLD_REJECTED_FRAME() ((void)0)
#define SHIM_TEST_HOLD_NOTIFIER() false
#define SHIM_TEST_NOTIFIER_DONE() ((void)0)
#define SHIM_TEST_HOLD_NOTIFY_REF() ((void)0)
#define SHIM_TEST_PAUSE_LOGGER() ((void)0)
#define SHIM_TEST_PAUSE_LOG_ADMITTED() ((void)0)
#define SHIM_TEST_LOG_SINK_FAILURE(serial, level) ((void)0)
#define SHIM_TEST_LOG_SHUTDOWN() ((void)0)
#endif

#define SHIM_NAME        "uniq-vgpu"
#define SHIM_VERSION     "0.4-shim"
#define SHIM_CORE_FILE   "uniq-vgpu-core.so"
#define SHIM_MAX_TAGS    64

struct ShimCore;
typedef struct ShimLogOwner {
    struct ShimLogOwner *next;
    struct ShimCore *core;
    uint64_t serial;
    uint64_t dropped[4];
} ShimLogOwner;

typedef struct ShimCore {
    struct ShimCore    *next_resident;  /* retired cores kept mapped (teardown(NULL) at process exit) */
    void               *handle;
    const uvg_core_ops *ops;
    uvg_core_reload_outcome_v1_fn nested_outcome;
    char               *path;          /* as given */
    uint64_t            serial;        /* load order (1 = the boot core) */
    ShimLogOwner       *log_owner;     /* process-lifetime identity and loss counts */
    bool                services_open, service_notice, pending_retire;
    size_t              service_inflight;
    uint32_t            pending_display;
    uint64_t            latest_frame_seq;
    pthread_mutex_t     frame_lock;
    void               *pending_priv;
    qdp_host_ops        wrapped_host;
    uvg_shim_services   svc;
} ShimCore;

static struct {
    bool                set_up;
    bool                services_open;  /* atomic; closure serialized with admission */
    size_t              service_inflight;
    vfu_ctx_t          *vfu;
    const qdp_host_ops *host_ops;
    uint8_t            *edid;
    uint32_t            edid_len;
    char               *args;            /* the plugin args without core= */
    ShimCore           *active;          /* NULL: the device is down (a core reload and its rollback both failed) */
    ShimCore           *residents;       /* retired cores whose retire() kept them mapped */
    void               *priv;            /* the active core's device */
    bool                quarantined;     /* active/priv retained; no further device operations */
    ShimCore           *quiesce_owner;   /* original owner paired after a malformed nested result */
    void               *quiesce_priv;
    char                envelope[64];    /* frozen at setup */
    bool                quiesced;        /* between the host's quiesce() and resume() */
    qdp_dma_region     *regions;         /* COPIES of the host's registered regions, in order: qdp.h promises the fd
                                          * and vaddr until the region's dma_unregister, not the struct the host
                                          * passed (a host may pass a temporary) */
    size_t              nregions, cap;
    uint64_t            loads, reloads, resident;
    bool                registry_lost;   /* a region could not be recorded: no later core would see it */
    char                last_core_error[768];
    bool                core_error_pending; /* the last reload op was a failed core reload */
    size_t              rec_len;
    uint32_t            rec_crc;
    char                rec_tags[1024];
} sh;

/* The 20 s ceiling is the existing AGFX_QUIT_STOP_LIMIT_MS quit-stop
 * watchdog budget, not a timeout previously supplied by the producer barrier. */
#define SHIM_SERVICE_DRAIN_LIMIT_MS 20000
static pthread_mutex_t service_lock = PTHREAD_MUTEX_INITIALIZER;

#define SHIM_LOG_QUEUE_LIMIT 512
#define SHIM_LOG_TEXT_MAX 1024
typedef struct ShimLogRecord {
    ShimLogOwner *owner;
    int level;
    char text[SHIM_LOG_TEXT_MAX];
} ShimLogRecord;

static struct {
    pthread_mutex_t lock;
    ShimLogRecord queue[SHIM_LOG_QUEUE_LIMIT];
    size_t head, count;
    int fd;
    pthread_t thread;
    bool started, stop, host_enabled;
    uint64_t host_inflight, flush_requested, flush_completed;
    ShimLogOwner global_owner;
    ShimLogOwner *owners;
} shim_logger = { .lock = PTHREAD_MUTEX_INITIALIZER, .fd = -1 };

static void shim_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));

static void shim_logger_wake(void)
{
    uint64_t one = 1;
    ssize_t r;
    if (shim_logger.fd < 0) return;
    do { r = write(shim_logger.fd, &one, sizeof(one)); } while (r < 0 && errno == EINTR);
}

static void shim_logger_drop(ShimLogOwner *owner, int level)
{
    __atomic_add_fetch(&owner->dropped[level], 1, __ATOMIC_RELAXED);
    shim_logger_wake();
}

/* Producers never wait for the queue or its output. Queue contention and a
 * full queue both account the affected core/severity as a dropped line. */
static void shim_logger_vqueue(ShimLogOwner *owner, int level, const char *fmt, va_list ap)
{
    char text[SHIM_LOG_TEXT_MAX];
    ShimLogRecord *record;
    int n;
    size_t len;
    if (!owner) owner = &shim_logger.global_owner;
    level = level < 0 ? 0 : level > 3 ? 3 : level;
    if (!__atomic_load_n(&shim_logger.started, __ATOMIC_ACQUIRE)) return;
    n = vsnprintf(text, sizeof(text), fmt, ap);
    if (n < 0) { shim_logger_drop(owner, level); return; }
    len = strnlen(text, sizeof(text) - 1) + 1;
    if (pthread_mutex_trylock(&shim_logger.lock) != 0) { shim_logger_drop(owner, level); return; }
    if (shim_logger.count == SHIM_LOG_QUEUE_LIMIT) {
        pthread_mutex_unlock(&shim_logger.lock);
        shim_logger_drop(owner, level);
        return;
    }
    record = &shim_logger.queue[(shim_logger.head + shim_logger.count) % SHIM_LOG_QUEUE_LIMIT];
    record->owner = owner;
    record->level = level;
    memcpy(record->text, text, len);
    shim_logger.count++;
    pthread_mutex_unlock(&shim_logger.lock);
    shim_logger_wake();
}

static int shim_notify_fd = -1;
static ShimCore *shim_notify_active;
static pthread_t shim_notify_worker;
static bool shim_notify_stop;

#define SHIM_PENDING_FRAME  1u
#define SHIM_PENDING_CURSOR 2u

/* Only the lifecycle thread changes sh.active. Publish a separate pointer for
 * the notifier; retirement closes the old core under service_lock and waits
 * for any notifier reference before it can unload that core. */
static void shim_set_active(ShimCore *m)
{
    sh.active = m;
    __atomic_store_n(&shim_notify_active, m, __ATOMIC_SEQ_CST);
}

static void shim_notify_wake(void)
{
    uint64_t one = 1;
    ssize_t r;
    if (shim_notify_fd < 0) return;
    do { r = write(shim_notify_fd, &one, sizeof(one)); } while (r < 0 && errno == EINTR);
    /* EAGAIN means the nonblocking eventfd is already readable. */
}

static void shim_note_frame_seq(ShimCore *m, uint64_t seq)
{
    uint64_t old = __atomic_load_n(&m->latest_frame_seq, __ATOMIC_RELAXED);
    while (old < seq && !__atomic_compare_exchange_n(&m->latest_frame_seq, &old, seq, false,
                                                      __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {}
}

/* Serialize live and replayed notifications, so a replay cannot publish an
 * older sequence after a newer frame. A stale rectangle becomes full damage. */
static void shim_forward_frame(ShimCore *m, const qdp_frame_info *frame, bool full)
{
    qdp_frame_info f = *frame;
    uint64_t latest;
    pthread_mutex_lock(&m->frame_lock);
    latest = __atomic_load_n(&m->latest_frame_seq, __ATOMIC_ACQUIRE);
    if (f.seq < latest) { f.seq = latest; full = true; }
    if (full) f.x = f.y = f.w = f.h = 0;
    sh.host_ops->frame_ready(sh.host_ops->host, &f);
    pthread_mutex_unlock(&m->frame_lock);
}

/* m == NULL is the shim-wide logging channel, whose ABI has no core cookie.
 * Closed callbacks do not wait for service_lock. */
static bool shim_service_enter(ShimCore *m)
{
    bool admitted;
    int lock_result;
    if (!__atomic_load_n(&sh.services_open, __ATOMIC_ACQUIRE) ||
        (m && !__atomic_load_n(&m->services_open, __ATOMIC_ACQUIRE))) return false;
    SHIM_TEST_HOLD_PRECHECK();
    /* A callback that saw an open gate must not sleep on the mutex after a
     * concurrent close. The final check and reference remain serialized. */
    while ((lock_result = pthread_mutex_trylock(&service_lock)) == EBUSY) {
        SHIM_TEST_MARK_LOCK_BUSY();
        if (!__atomic_load_n(&sh.services_open, __ATOMIC_ACQUIRE) ||
            (m && !__atomic_load_n(&m->services_open, __ATOMIC_ACQUIRE))) return false;
        sched_yield();
    }
    if (lock_result != 0) return false;
    SHIM_TEST_HOLD_LOCK();
    admitted = __atomic_load_n(&sh.services_open, __ATOMIC_RELAXED) &&
               (!m || __atomic_load_n(&m->services_open, __ATOMIC_RELAXED));
    if (admitted) {
        __atomic_add_fetch(&sh.service_inflight, 1, __ATOMIC_RELAXED);
        if (m) __atomic_add_fetch(&m->service_inflight, 1, __ATOMIC_RELAXED);
    }
    pthread_mutex_unlock(&service_lock);
    return admitted;
}

static void shim_service_leave(ShimCore *m)
{
    if (m) __atomic_sub_fetch(&m->service_inflight, 1, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&sh.service_inflight, 1, __ATOMIC_RELEASE);
}

/* Owner records are retained for the process lifetime: queued lines and drop
 * counts can outlive the core module whose serial they identify. */
static ShimLogOwner *shim_logger_new_owner(ShimCore *m)
{
    ShimLogOwner *owner = SHIM_TEST_FAULT("shim_log_owner_alloc") ? NULL : calloc(1, sizeof(*owner));
    ShimLogOwner *head;
    if (!owner) return NULL;
    owner->core = m;
    owner->serial = m->serial;
    do {
        head = __atomic_load_n(&shim_logger.owners, __ATOMIC_ACQUIRE);
        owner->next = head;
    } while (!__atomic_compare_exchange_n(&shim_logger.owners, &head, owner, false,
                                           __ATOMIC_RELEASE, __ATOMIC_RELAXED));
    return owner;
}

/* The callback admission and the one-way sink switch share service_lock.
 * No queue or service lock remains held while the host callback runs. */
static bool shim_logger_deliver(ShimLogOwner *owner, int level, const char *text)
{
    ShimCore *m = NULL;
    bool host = false, ok;
    char line[SHIM_LOG_TEXT_MAX + 128];
    pthread_mutex_lock(&service_lock);
    if (shim_logger.host_enabled && __atomic_load_n(&sh.services_open, __ATOMIC_RELAXED)) {
        if (owner != &shim_logger.global_owner) m = __atomic_load_n(&owner->core, __ATOMIC_ACQUIRE);
        if (owner == &shim_logger.global_owner ||
            (m && __atomic_load_n(&m->services_open, __ATOMIC_RELAXED))) {
            __atomic_add_fetch(&sh.service_inflight, 1, __ATOMIC_RELAXED);
            if (m) __atomic_add_fetch(&m->service_inflight, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&shim_logger.host_inflight, 1, __ATOMIC_RELAXED);
            host = true;
        }
    }
    pthread_mutex_unlock(&service_lock);
    if (host) {
        SHIM_TEST_PAUSE_LOG_ADMITTED();
        if (owner == &shim_logger.global_owner)
            sh.host_ops->log(sh.host_ops->host, level, "[shim] %s", text);
        else
            sh.host_ops->log(sh.host_ops->host, level, "core #%" PRIu64 " %s", owner->serial, text);
        shim_service_leave(m);
        __atomic_sub_fetch(&shim_logger.host_inflight, 1, __ATOMIC_RELEASE);
        return true; /* qdp's void callback exposes invocation, not sink success */
    }
    if (owner == &shim_logger.global_owner)
        snprintf(line, sizeof(line), "[uniq-vgpu][shim] level=%d %s\n", level, text);
    else
        snprintf(line, sizeof(line), "[uniq-vgpu][shim] core #%" PRIu64 " level=%d %s\n",
                 owner->serial, level, text);
    ok = qdp_stderr_write(line);
    if (!ok) SHIM_TEST_LOG_SINK_FAILURE(owner->serial, level);
    return ok;
}

static bool shim_logger_summarize_owner(ShimLogOwner *owner)
{
    bool ok = true;
    for (int level = 0; level < 4; level++) {
        uint64_t dropped = __atomic_exchange_n(&owner->dropped[level], 0, __ATOMIC_ACQ_REL);
        char text[96];
        if (!dropped) continue;
        snprintf(text, sizeof(text), "level=%d dropped=%" PRIu64, level, dropped);
        if (!shim_logger_deliver(owner, level, text)) {
            __atomic_add_fetch(&owner->dropped[level], dropped, __ATOMIC_RELAXED);
            ok = false;
        }
    }
    return ok;
}

static bool shim_logger_summarize(void)
{
    bool ok = shim_logger_summarize_owner(&shim_logger.global_owner);
    for (ShimLogOwner *owner = __atomic_load_n(&shim_logger.owners, __ATOMIC_ACQUIRE); owner; owner = owner->next)
        if (!shim_logger_summarize_owner(owner)) ok = false;
    return ok;
}

static bool shim_logger_has_drops(void)
{
    for (int i = 0; i < 4; i++)
        if (__atomic_load_n(&shim_logger.global_owner.dropped[i], __ATOMIC_ACQUIRE)) return true;
    for (ShimLogOwner *owner = __atomic_load_n(&shim_logger.owners, __ATOMIC_ACQUIRE); owner; owner = owner->next)
        for (int i = 0; i < 4; i++)
            if (__atomic_load_n(&owner->dropped[i], __ATOMIC_ACQUIRE)) return true;
    return false;
}

static void *shim_logger_thread(void *unused)
{
    struct pollfd pfd = { .fd = shim_logger.fd, .events = POLLIN };
    bool retry = false;
    for (;;) {
        uint64_t value;
        int r;
        do { r = poll(&pfd, 1, retry ? 50 : -1); } while (r < 0 && errno == EINTR);
        if (r > 0) {
            do { r = (int)read(shim_logger.fd, &value, sizeof(value)); } while (r < 0 && errno == EINTR);
        }
        SHIM_TEST_PAUSE_LOGGER();
        for (unsigned batch = 0; batch < 64; batch++) {
            ShimLogRecord record;
            bool have;
            pthread_mutex_lock(&shim_logger.lock);
            have = shim_logger.count != 0;
            if (have) {
                record = shim_logger.queue[shim_logger.head];
                shim_logger.head = (shim_logger.head + 1) % SHIM_LOG_QUEUE_LIMIT;
                shim_logger.count--;
            }
            pthread_mutex_unlock(&shim_logger.lock);
            if (!have) break;
            if (!shim_logger_deliver(record.owner, record.level, record.text))
                shim_logger_drop(record.owner, record.level);
        }
        retry = !shim_logger_summarize() || shim_logger_has_drops();
        pthread_mutex_lock(&shim_logger.lock);
        if (!shim_logger.count && !retry) {
            __atomic_store_n(&shim_logger.flush_completed,
                             __atomic_load_n(&shim_logger.flush_requested, __ATOMIC_ACQUIRE), __ATOMIC_RELEASE);
            if (__atomic_load_n(&shim_logger.stop, __ATOMIC_ACQUIRE)) {
                pthread_mutex_unlock(&shim_logger.lock);
                break;
            }
        } else if (shim_logger.count) {
            /* Keep draining even when the wake counter was coalesced. */
            shim_logger_wake();
        }
        pthread_mutex_unlock(&shim_logger.lock);
    }
    return NULL;
}

static int shim_logger_start(void)
{
    int r;
    if (__atomic_load_n(&shim_logger.started, __ATOMIC_ACQUIRE)) return 0;
    shim_logger.fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (shim_logger.fd < 0) return -errno;
    shim_logger.host_enabled = true;
    __atomic_store_n(&shim_logger.stop, false, __ATOMIC_RELEASE);
    __atomic_store_n(&shim_logger.started, true, __ATOMIC_RELEASE);
    r = pthread_create(&shim_logger.thread, NULL, shim_logger_thread, NULL);
    if (r) {
        __atomic_store_n(&shim_logger.started, false, __ATOMIC_RELEASE);
        close(shim_logger.fd);
        shim_logger.fd = -1;
        return -r;
    }
    return 0;
}

static void shim_logger_abort_start(void)
{
    if (!__atomic_load_n(&shim_logger.started, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&shim_logger.stop, true, __ATOMIC_RELEASE);
    shim_logger_wake();
    pthread_join(shim_logger.thread, NULL);
    close(shim_logger.fd);
    shim_logger.fd = -1;
    __atomic_store_n(&shim_logger.started, false, __ATOMIC_RELEASE);
}

/* A closed callback only marks pending work and signals this process-owned
 * thread. It never waits for the host. The thread takes the same admission
 * reference as a live callback, and considers only the current active core. */
static void *shim_notify_thread(void *unused)
{
    struct pollfd pfd = { .fd = shim_notify_fd, .events = POLLIN };
    for (;;) {
        uint64_t value;
        ShimCore *m;
        uint32_t pending;
        bool held;
        int r;
        do { r = poll(&pfd, 1, -1); } while (r < 0 && errno == EINTR);
        if (r <= 0) continue;
        do { r = (int)read(shim_notify_fd, &value, sizeof(value)); } while (r < 0 && errno == EINTR);
        if (__atomic_load_n(&shim_notify_stop, __ATOMIC_ACQUIRE)) break;
        held = SHIM_TEST_HOLD_NOTIFIER();
        pthread_mutex_lock(&service_lock);
        m = __atomic_load_n(&shim_notify_active, __ATOMIC_SEQ_CST);
        if (m && __atomic_load_n(&sh.services_open, __ATOMIC_RELAXED) &&
            __atomic_load_n(&m->services_open, __ATOMIC_RELAXED) &&
            __atomic_load_n(&m->pending_display, __ATOMIC_ACQUIRE)) {
            __atomic_add_fetch(&sh.service_inflight, 1, __ATOMIC_RELAXED);
            __atomic_add_fetch(&m->service_inflight, 1, __ATOMIC_RELAXED);
        } else {
            m = NULL;
        }
        pthread_mutex_unlock(&service_lock);
        if (!m) {
            if (held) SHIM_TEST_NOTIFIER_DONE();
            continue;
        }
        SHIM_TEST_HOLD_NOTIFY_REF();
        pending = __atomic_exchange_n(&m->pending_display, 0, __ATOMIC_ACQ_REL);
        if ((pending & SHIM_PENDING_FRAME) && sh.host_ops->frame_ready) {
            qdp_frame_info f = { .seq = __atomic_load_n(&m->latest_frame_seq, __ATOMIC_ACQUIRE) };
            shim_forward_frame(m, &f, true);
        }
        if ((pending & SHIM_PENDING_CURSOR) && sh.host_ops->cursor_changed)
            sh.host_ops->cursor_changed(sh.host_ops->host);
        shim_service_leave(m);
        if (held) SHIM_TEST_NOTIFIER_DONE();
    }
    return NULL;
}

static int shim_notify_start(void)
{
    int r;
    if (shim_notify_fd >= 0) return 0;
    if (SHIM_TEST_FAULT("shim_notify_eventfd")) {
        errno = EMFILE;
        shim_notify_fd = -1;
    } else {
        shim_notify_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    }
    if (shim_notify_fd < 0) return -errno;
    __atomic_store_n(&shim_notify_stop, false, __ATOMIC_RELEASE);
    r = SHIM_TEST_FAULT("shim_notify_thread") ? EAGAIN : pthread_create(&shim_notify_worker, NULL, shim_notify_thread, NULL);
    if (r) {
        close(shim_notify_fd);
        shim_notify_fd = -1;
        return -r;
    }
    return 0;
}

/* Only used before a setup attempt has handed services to a core. */
static void shim_notify_abort_start(void)
{
    if (shim_notify_fd < 0) return;
    __atomic_store_n(&shim_notify_stop, true, __ATOMIC_RELEASE);
    shim_notify_wake();
    pthread_join(shim_notify_worker, NULL);
    close(shim_notify_fd);
    shim_notify_fd = -1;
}

static void shim_setup_abort_workers(bool had_logger, bool had_notifier)
{
    if (!had_notifier) shim_notify_abort_start();
    if (!had_logger) shim_logger_abort_start();
}

static int shim_service_deadline(struct timespec *deadline)
{
    int ms = SHIM_SERVICE_DRAIN_LIMIT_MS;
#ifdef UVG_SHIM_TEST_FAULTS
    if (SHIM_TEST_FAULT("shim_drain_short")) ms = 50;
#endif
    if (clock_gettime(CLOCK_MONOTONIC, deadline) != 0) return -errno;
    deadline->tv_sec += ms / 1000;
    deadline->tv_nsec += (long)(ms % 1000) * 1000000L;
    if (deadline->tv_nsec >= 1000000000L) { deadline->tv_nsec -= 1000000000L; deadline->tv_sec++; }
    return 0;
}

/* Sleep at most 1 ms, always using the same absolute deadline for lock and
 * in-flight drain. A waiter never has to reacquire the admission lock. */
static int shim_service_pause(const struct timespec *deadline)
{
    struct timespec now, until;
    int r;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -errno;
    if (now.tv_sec > deadline->tv_sec ||
        (now.tv_sec == deadline->tv_sec && now.tv_nsec >= deadline->tv_nsec)) return -ETIMEDOUT;
    until = now;
    until.tv_nsec += 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_nsec -= 1000000000L; until.tv_sec++; }
    if (until.tv_sec > deadline->tv_sec ||
        (until.tv_sec == deadline->tv_sec && until.tv_nsec > deadline->tv_nsec)) until = *deadline;
    do { r = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL); } while (r == EINTR);
    return r ? -r : 0;
}

/* Flush the shutdown snapshot, but keep the process-owned logger alive for
 * retained producers that may still log until the host exits. */
static void shim_logger_flush_shutdown(void)
{
    struct timespec deadline;
    uint64_t target;
    if (!__atomic_load_n(&shim_logger.started, __ATOMIC_ACQUIRE)) return;
    SHIM_TEST_LOG_SHUTDOWN();
    target = __atomic_add_fetch(&shim_logger.flush_requested, 1, __ATOMIC_ACQ_REL);
    shim_logger_wake();
    if (shim_service_deadline(&deadline) != 0) return;
    while (__atomic_load_n(&shim_logger.flush_completed, __ATOMIC_ACQUIRE) < target)
        if (shim_service_pause(&deadline) != 0) break;
}

static int shim_service_lock_until(const struct timespec *deadline)
{
    int r;
    while ((r = pthread_mutex_trylock(&service_lock)) == EBUSY) {
        r = shim_service_pause(deadline);
        if (r) return r;
    }
    return r ? -r : 0;
}

static int shim_service_wait(ShimCore *m, const struct timespec *deadline)
{
    int r;
    while ((m ? __atomic_load_n(&m->service_inflight, __ATOMIC_ACQUIRE) :
                __atomic_load_n(&sh.service_inflight, __ATOMIC_ACQUIRE)) ||
           (m && __atomic_load_n(&shim_logger.host_inflight, __ATOMIC_ACQUIRE))) {
        r = shim_service_pause(deadline);
        if (r) return r;
    }
    return 0;
}

/* Log once on the lifecycle thread, never from a rejected callback. */
static void shim_service_notice(ShimCore *m)
{
    if (!m->service_notice) {
        m->service_notice = true;
        shim_log(2, "host services closed for core #%" PRIu64, m->serial);
    }
}

static void shim_service_reopen_core(ShimCore *m);

static int shim_service_close_core(ShimCore *m, bool reopen_on_failure)
{
    struct timespec deadline;
    int r = shim_service_deadline(&deadline);
    if (r) return r;
    r = shim_service_lock_until(&deadline);
    if (r) return r; /* no gate changed */
    shim_logger.host_enabled = false;
    __atomic_store_n(&m->services_open, false, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&service_lock);
    r = shim_service_wait(m, &deadline);
    if (r && reopen_on_failure) shim_service_reopen_core(m);
    shim_service_notice(m);
    return r;
}

static void shim_service_reopen_core(ShimCore *m)
{
    __atomic_store_n(&m->services_open, true, __ATOMIC_RELEASE);
    shim_notify_wake();
}

static int shim_host_irq(void *host, uint32_t subindex)
{
    ShimCore *m = host;
    int r;
    if (!shim_service_enter(m)) return -EINVAL;
    r = sh.host_ops->irq_trigger(sh.host_ops->host, subindex);
    shim_service_leave(m);
    return r;
}
static void shim_host_frame(void *host, const qdp_frame_info *frame)
{
    ShimCore *m = host;
    shim_note_frame_seq(m, frame->seq);
    if (!shim_service_enter(m)) {
        SHIM_TEST_HOLD_REJECTED_FRAME();
        if (__atomic_load_n(&sh.services_open, __ATOMIC_ACQUIRE)) {
            __atomic_or_fetch(&m->pending_display, SHIM_PENDING_FRAME, __ATOMIC_RELEASE);
            shim_notify_wake();
        }
        return;
    }
    SHIM_TEST_HOLD_FRAME();
    shim_forward_frame(m, frame, false);
    shim_service_leave(m);
}
static void shim_host_cursor(void *host)
{
    ShimCore *m = host;
    if (!shim_service_enter(m)) {
        if (__atomic_load_n(&sh.services_open, __ATOMIC_ACQUIRE)) {
            __atomic_or_fetch(&m->pending_display, SHIM_PENDING_CURSOR, __ATOMIC_RELEASE);
            shim_notify_wake();
        }
        return;
    }
    sh.host_ops->cursor_changed(sh.host_ops->host);
    shim_service_leave(m);
}
static void shim_host_log(void *host, int level, const char *fmt, ...)
{
    ShimCore *m = host;
    va_list ap;
    va_start(ap, fmt);
    shim_logger_vqueue(m->log_owner, level, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------------------------------ log */
static void shim_vlog(int level, const char *fmt, va_list ap)
{
    shim_logger_vqueue(NULL, level, fmt, ap);
}

static void shim_log(int level, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    shim_vlog(level, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------------------------------ services */
static bool svc_quiesced(void)
{
    return sh.quiesced;
}

static void svc_region_foreach(void (*fn)(void *opaque, const qdp_dma_region *region), void *opaque)
{
    for (size_t i = 0; i < sh.nregions; i++) {
        fn(opaque, &sh.regions[i]);
    }
}

static void svc_log(int level, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    shim_vlog(level, fmt, ap);
    va_end(ap);
}

/* libvfio-user callbacks: registered once by the boot core, they reach whichever core is active */
static ssize_t tramp_bar0(vfu_ctx_t *ctx, char *buf, size_t count, loff_t off, bool is_write)
{
    static bool reported;

    (void)ctx;
    if (!sh.active || sh.quarantined) {
        if (!is_write) {
            memset(buf, 0xff, count);    /* no device behind the BAR: all-ones, as a master abort */
        }
        if (!reported) {
            reported = true;
            shim_log(0, "[ERROR] BAR0 access with the device down (core reload and rollback failed): reads all-ones");
        }
        return (ssize_t)count;
    }
    return sh.active->ops->bar0_access(sh.priv, buf, count, off, is_write);
}

static void tramp_intx(vfu_ctx_t *ctx, uint32_t start, uint32_t count, bool mask)
{
    (void)ctx;
    if (sh.active && !sh.quarantined) {
        sh.active->ops->intx_state(sh.priv, start, count, mask);
    }
}

/* ------------------------------------------------------------------------------------------------ loader */
/* One read of a core file (uvg-elf.c): its headers, tables and strings checked inside the file, DF_STATIC_TLS and
 * DF_1_NODELETE refused (a core that could never be unloaded), and exactly those bytes written to a PRIVATE image
 * beside it (O_EXCL, "<src>.uvgc-XXXXXX": no other qdev-host process's or earlier load's file is ever touched; $ORIGIN
 * still resolves).  The boot core keeps its DT_SONAME; a reload's copy gets one unique in this process (glibc aliases
 * objects by SONAME, so a copy of a loaded core would otherwise return the loaded one).  0 with the image's path in out
 * and its descriptor in *fd, or -errno with the reason in why. */
static int shim_elf_prepare(const char *src, bool unique, char *out, size_t outsz, int *fd, char *why, size_t whylen)
{
    static uint64_t ctr;   /* the shim is never reloaded: unique for the life of the process */
    char soname[32];
    uvg_elf_info info;

    if (unique) {
        uint64_t id = __atomic_add_fetch(&ctr, 1, __ATOMIC_RELAXED);

        if (id > 0xffffff) {
            /* the name has six hex digits: never a wrapped (and so reused) unique SONAME (r4 sweep, numeric bounds) */
            snprintf(why, whylen, "core %.600s: the process has used every unique core SONAME (cold restart)", src);
            return -EEXIST;
        }
        snprintf(soname, sizeof(soname), "uvgc%06" PRIx64 ".so", id);
    }
    return uvg_elf_private_copy(src, "uvgc", unique ? soname : NULL, true, out, outsz, fd, &info, why, whylen);
}

/* Item 7 (ruling 20261203T131554Z): the one explicit path a load uses from snapshot to dlopen.  An absolute path as
 * given; a relative one (a bare name included) resolved against the working directory here, once: the snapshot is read
 * from it, the private image is written beside it and dlopen() gets the image's absolute path (a name without a slash
 * would be searched in the library path instead). */
static int shim_admit_path(const char *in, char *out, size_t outsz, char *why, size_t whylen)
{
    char cwd[PATH_MAX];
    int n;

    if (!in || !in[0]) {
        snprintf(why, whylen, "no core file named");
        return -EINVAL;
    }
    if (in[0] == '/') {
        n = snprintf(out, outsz, "%s", in);
    } else if (!getcwd(cwd, sizeof(cwd))) {
        int e = errno;

        snprintf(why, whylen, "core %.300s: the working directory cannot be resolved (%s)", in, strerror(e));
        return -e;
    } else {
        n = snprintf(out, outsz, "%s/%s", strcmp(cwd, "/") ? cwd : "", in);
    }
    if (n < 0 || (size_t)n >= outsz) {
        snprintf(why, whylen, "core path %.300s is too long", in);
        return -ENAMETOOLONG;
    }
    return 0;
}

/* Load a core and check its ops; nothing of the running core is touched.  copy: a unique co-resident copy (every
 * reload); the boot core keeps its DT_SONAME.  given: the path as the operator spelled it. */
static int shim_load_core(const char *given, bool copy, ShimCore **out, char *why, size_t whylen)
{
    char uniq[PATH_MAX], path[PATH_MAX];
    int ifd = -1;
    bool same;
    uvg_core_v1_fn fn;
    uvg_core_reload_outcome_v1_fn nested = NULL;
    const uvg_core_ops *ops;
    ShimCore *m;
    void *h;
    int r;
    struct { const char *name; const void *fn; } need[16];
    size_t nneed = 0;

    r = shim_admit_path(given, path, sizeof(path), why, whylen);
    if (r) {
        return r;
    }
    r = shim_elf_prepare(path, copy, uniq, sizeof(uniq), &ifd, why, whylen);
    if (r) {
        return r;
    }
    /* the checked image, never the donor path (boot included): a donor replaced meanwhile changes nothing */
    h = dlopen(uniq, RTLD_NOW | RTLD_LOCAL);
    same = h && uvg_elf_handle_is_file(h, ifd);   /* the handle's own mapping is the checked image (item 4) */
    unlink(uniq);                 /* the mapping survives; loads do not accumulate files */
    close(ifd);
    if (!h) {
        const char *e = dlerror();

        snprintf(why, whylen, "dlopen core %.600s: %s", path, e ? e : "(no dlerror)");
        return -ELIBACC;
    }
    if (!same) {
        snprintf(why, whylen, "core %.300s: the private image %.300s was replaced before it was loaded", path, uniq);
        r = -EIO;
        goto refuse;
    }
    fn = (uvg_core_v1_fn)dlsym(h, UVG_CORE_SYMBOL);
    ops = fn ? fn() : NULL;
    if (!ops) {
        snprintf(why, whylen, "%.600s exports no %s (not a uniq-vgpu core)", path, UVG_CORE_SYMBOL);
        r = -ENOEXEC;
        goto refuse;
    }
    {
        /* dlsym(handle) also searches dependencies; the capability is valid
         * only when its code is in the admitted core's own link-map. */
        void *sym = dlsym(h, UVG_CORE_RELOAD_OUTCOME_SYMBOL);
        struct link_map *image = NULL, *owner = NULL;
        Dl_info info;

        if (sym && dlinfo(h, RTLD_DI_LINKMAP, &image) == 0 && image &&
            dladdr1(sym, &info, (void **)&owner, RTLD_DL_LINKMAP) && owner == image)
            nested = (uvg_core_reload_outcome_v1_fn)sym;
    }
    if (ops->abi_major != UVG_CORE_ABI_MAJOR) {
        snprintf(why, whylen, "core %.600s speaks core ABI major %u, this shim major %u", path, ops->abi_major,
                 UVG_CORE_ABI_MAJOR);
        r = -EPROTO;
        goto refuse;
    }
    if (ops->size < sizeof(uvg_core_ops)) {
        snprintf(why, whylen, "core %.600s ops size %u below the v1 size %zu", path, ops->size, sizeof(uvg_core_ops));
        r = -EPROTO;
        goto refuse;
    }
#define NEED(f) do { need[nneed].name = #f; need[nneed].fn = (const void *)ops->f; nneed++; } while (0)
    NEED(describe); NEED(probe); NEED(create); NEED(export_state); NEED(free_record); NEED(retire);
    NEED(teardown); NEED(bar0_access); NEED(intx_state); NEED(reset); NEED(quiesce); NEED(resume);
    NEED(dma_register); NEED(dma_unregister); NEED(get_scanout); NEED(get_cursor);
#undef NEED
    for (size_t i = 0; i < nneed; i++) {
        if (!need[i].fn) {
            snprintf(why, whylen, "core %.600s lacks the mandatory op %s", path, need[i].name);
            r = -EPROTO;
            goto refuse;
        }
    }
    if (!ops->envelope || (sh.envelope[0] && strcmp(ops->envelope, sh.envelope))) {
        snprintf(why, whylen, "core %.500s serves envelope %.60s, the device has %s (a guest-visible change: cold restart)",
                 path, ops->envelope ? ops->envelope : "(none)", sh.envelope);
        r = -EPROTO;
        goto refuse;
    }
    m = SHIM_TEST_FAULT("shim_core_alloc") ? NULL : calloc(1, sizeof(*m));
    if (m) {
        m->path = strdup(path);
    }
    if (!m || !m->path) {
        free(m);
        snprintf(why, whylen, "no memory for the core %.300s (refused before any hand-over)", path);
        r = -ENOMEM;
        goto refuse;
    }
    r = pthread_mutex_init(&m->frame_lock, NULL);
    if (r) {
        free(m->path);
        free(m);
        snprintf(why, whylen, "cannot initialize the core frame lock: %s", strerror(r));
        r = -r;
        goto refuse;
    }
    m->handle = h;
    m->ops = ops;
    m->nested_outcome = nested;
    m->serial = ++sh.loads;
    m->log_owner = shim_logger_new_owner(m);
    if (!m->log_owner) {
        pthread_mutex_destroy(&m->frame_lock);
        free(m->path);
        free(m);
        snprintf(why, whylen, "no memory for the core log identity (refused before hand-over)");
        r = -ENOMEM;
        goto refuse;
    }
    m->services_open = true;
    m->wrapped_host = (qdp_host_ops){
        .size = sizeof(qdp_host_ops), .host = m,
        .irq_trigger = sh.host_ops->irq_trigger ? shim_host_irq : NULL,
        .frame_ready = sh.host_ops->frame_ready ? shim_host_frame : NULL,
        .cursor_changed = sh.host_ops->cursor_changed ? shim_host_cursor : NULL,
        .log = shim_host_log,
    };
    m->svc = (uvg_shim_services){
        .size = sizeof(uvg_shim_services), .abi_major = UVG_SHIM_ABI_MAJOR, .abi_minor = UVG_SHIM_ABI_MINOR,
        .vfu = sh.vfu, .host_ops = &m->wrapped_host, .edid = sh.edid, .edid_len = sh.edid_len, .args = sh.args,
        .core_path = m->path, .bar0_access = tramp_bar0, .intx_state = tramp_intx, .quiesced = svc_quiesced,
        .region_foreach = svc_region_foreach, .log = svc_log,
    };
    *out = m;
    return 0;
refuse:
    dlclose(h);
    return r;
}

static void shim_unload(ShimCore *m)
{
    __atomic_store_n(&m->log_owner->core, NULL, __ATOMIC_RELEASE);
    if (m->handle && dlclose(m->handle) != 0) {
        const char *e = dlerror();

        shim_log(0, "[ERROR] dlclose of core %s: %s", m->path, e ? e : "?");
    }
    pthread_mutex_destroy(&m->frame_lock);
    free(m->path);
    free(m);
}

/* a core that is not active any more: unloaded when its retire says nothing references its code */
static void shim_park_unretired(ShimCore *m, void *priv)
{
    /* A callback may still own the wrapper or the admission lock. Do not
     * retire/unload this module before the process-wide drain succeeds. */
    __atomic_store_n(&m->services_open, false, __ATOMIC_RELEASE);
    m->pending_retire = true;
    m->pending_priv = priv;
    sh.resident++;
    m->next_resident = sh.residents;
    sh.residents = m;
    shim_service_notice(m);
}

static int shim_release(ShimCore *m, void *priv, const char *what)
{
    int r = shim_service_close_core(m, false);
    int rr;

    if (r) {
        shim_park_unretired(m, priv);
        shim_log(0, "[ERROR] core %s service drain failed (%d); it stays resident", m->path, r);
        return r;
    }
    rr = m->ops->retire(priv);
    if (rr == 0) {
        shim_log(2, "core %s (#%" PRIu64 ", %s) retired and unloaded", m->path, m->serial, what);
        shim_unload(m);
    } else {
        sh.resident++;
        m->next_resident = sh.residents;
        sh.residents = m;
        shim_log(1, "core %s (#%" PRIu64 ", %s) retired with residue (%d): it stays mapped (%" PRIu64 " resident)",
                 m->path, m->serial, what, rr, sh.resident);
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------------ core reload */
static void shim_core_fail(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void shim_core_fail(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(sh.last_core_error, sizeof(sh.last_core_error), fmt, ap);
    va_end(ap);
    sh.core_error_pending = true;
    shim_log(1, "core reload refused: %s", sh.last_core_error);
}

/* an error outcome that is not a refusal (the guest GPU state was lost, or the device went down) */
static void shim_core_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void shim_core_error(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(sh.last_core_error, sizeof(sh.last_core_error), fmt, ap);
    va_end(ap);
    sh.core_error_pending = true;
    shim_log(0, "[ERROR] core reload: %s", sh.last_core_error);
}

static void shim_note_record(const uvg_record *rec)
{
    size_t body;
    char why[256];

    sh.rec_len = rec->len;
    sh.rec_crc = rec->bytes ? uvg_crc32(rec->bytes, rec->len) : 0;
    sh.rec_tags[0] = '\0';
    if (rec->bytes && uvg_r_check(rec->bytes, rec->len, &body, why, sizeof(why)) == 0) {
        uvg_r_digest(rec->bytes, body, sh.rec_tags, sizeof(sh.rec_tags));
    } else {
        snprintf(sh.rec_tags, sizeof(sh.rec_tags), "(bad:%s)", why);
    }
}

/* The orchestrator (FIX_CANDIDATE 2.5).  Runs inside the host's quiesce, with the guest's vCPUs stopped. */
static int shim_core_reload(const char *spec, uint32_t flags, qdp_reload_outcome_v1 *result)
{
    /* A qmu= hint holds the full admitted PATH_MAX path and its prefix. */
    char path[PATH_MAX], why[768] = "", why2[768] = "", hint[PATH_MAX + sizeof("qmu=")] = "";
    const char *comma = strchr(spec, ',');
    /* probe() is synchronous: the caller's spec remains live throughout it. */
    const char *opts = comma ? comma + 1 : "";
    ShimCore *old = sh.active, *nw = NULL;
    void *old_priv = sh.priv, *np = NULL;
    uint32_t tags[SHIM_MAX_TAGS];
    uvg_record rec;
    size_t ntags;
    double t0;
    bool lost = false;
    char lost_why[768] = "";
    int r;

    snprintf(path, sizeof(path), "%.*s", comma ? (int)(comma - spec) : (int)strlen(spec), spec);
    sh.last_core_error[0] = '\0';
    if (!path[0]) {
        shim_core_fail("reload core: names no core file");
        return -EINVAL;
    }
    if (!sh.quiesced) {
        shim_core_fail("a core reload runs inside the host's quiesce bracket");
        return -EBUSY;
    }
    if (!old || sh.quarantined) {
        shim_core_fail("the device is down (an earlier core reload and its rollback failed): cold restart");
        return -ENODEV;
    }
    if (sh.registry_lost) {
        shim_core_fail("the guest RAM region registry is incomplete (an earlier allocation failed): a successor would "
                       "miss a region: cold restart");
        return -ENOMEM;
    }
    {
        struct timespec ts;

        clock_gettime(CLOCK_MONOTONIC, &ts);
        t0 = ts.tv_sec + ts.tv_nsec / 1e9;
    }
    /* 1. load and check the successor: refused here, nothing of the running core changed */
    r = shim_load_core(path, true, &nw, why, sizeof(why));
    if (r) {
        shim_core_fail("%s", why);
        return r;
    }
    /* 2. schema: can it adopt what the running core will export?  It preloads its libmlapi here */
    ntags = old->ops->describe(old_priv, tags, SHIM_MAX_TAGS, hint, sizeof(hint));
    if (ntags > SHIM_MAX_TAGS) {
        snprintf(why, sizeof(why), "the running core describes %zu record tags, the shim takes %d", ntags,
                 SHIM_MAX_TAGS);
        r = -EPROTO;
    } else {
        r = nw->ops->probe(&nw->svc, opts, hint, tags, ntags, why, sizeof(why));
    }
    if (r) {
        shim_core_fail("core %s refused the running core's record (probe): %s", path, why);
        shim_release(nw, NULL, "probe refused");
        return r;
    }
    /* Close the old core's host-service admission before its export can tear
     * anything down. On timeout it is still unchanged and may serve again. */
    r = shim_service_close_core(old, true);
    if (r) {
        shim_core_fail("the running core's host-service calls did not drain (%d); export was not started", r);
        /* The shared lock may still be held, so keep the uncreated successor
         * resident rather than start another unbounded release operation. */
        shim_park_unretired(nw, NULL);
        return r;
    }
    /* 3. the running core suspends and serializes (uvg-core.h: REFUSED < 0 changed nothing; EXPORTED 0; LOST: the
     *    state is gone, the core is exported all the same and never stays active) */
    memset(&rec, 0, sizeof(rec));
    rec.size = sizeof(rec);
    r = old->ops->export_state(old_priv, (flags & QDP_RELOAD_RESET) ? UVG_EXPORT_RESET : 0, &rec, why, sizeof(why));
    if (r < 0) {
        shim_service_reopen_core(old);
        shim_core_fail("the running core %s refused to export its state: %s", old->path, why[0] ? why : strerror(-r));
        shim_release(nw, NULL, "export refused");
        return r;
    }
    lost = r != 0;               /* UVG_EXPORT_LOST, or any other positive result: never trusted as a hand-over */
    if (result) {
        result->attempted = 1;
        if (lost) result->details |= QDP_RELOAD_DETAIL_LOST;
    }
    if (lost) {
        snprintf(lost_why, sizeof(lost_why), "%s", why[0] ? why : "no reason given");
    }
    if (lost && !rec.bytes) {
        if (result) result->outcome = QDP_RELOAD_DOWN;
        /* nothing can be created from it: the device goes down, the exporter's resources are released once */
        old->ops->free_record(&rec);
        shim_set_active(NULL);
        sh.priv = NULL;
        shim_release(nw, NULL, "no record to create from");
        shim_core_error("the running core %s lost the guest GPU state at export (%s) and wrote no record: the device "
                        "is down: cold restart", old->path, lost_why);
        shim_release(old, old_priv, "export lost, no record");
        return -ENOTRECOVERABLE;
    }
    shim_note_record(&rec);
    shim_log(2, "core %s exported a %zu-byte record (crc %08x, tags %s, %u fds, %u maps)", old->path, rec.len,
             sh.rec_crc, sh.rec_tags, rec.nfds, rec.nmaps);
    /* 4. the successor builds the device from it, quiesced */
    r = nw->ops->create(&nw->svc, &rec, &np, why, sizeof(why));
    if (r == 0 && !np) {
        /* a core that claims success without a device: not trusted (uvg-core.h: 0 and a non-NULL *priv) */
        snprintf(why, sizeof(why), "core %.600s returned success from create without a device", path);
        r = -EPROTO;
    }
    if (r == -ENOTRECOVERABLE) {
        if (result) result->outcome = QDP_RELOAD_DOWN;
        /* the failed creation pinned the record's backing (its Session's producers did not cease): never roll back onto
         * it, never release it; the device goes down */
        rec.adopted = true;
        old->ops->free_record(&rec);
        shim_set_active(NULL);
        sh.priv = NULL;
        shim_core_error("core %s refused the record at create and pinned its backing (%s): no rollback, guest GPU state "
                        "lost, the device is down: cold restart", path, why);
        shim_release(nw, NULL, "create failed, backing pinned");
        shim_release(old, old_priv, "exported, successor pinned its backing");
        return -ENOTRECOVERABLE;
    }
    if (r == 0) {
        struct timespec ts;

        /* 5. switch, then the old core frees its record and retires */
        rec.adopted = true;
        if (result) result->outcome = QDP_RELOAD_RELOADED;
        shim_set_active(nw);
        sh.priv = np;
        old->ops->free_record(&rec);
        sh.reloads++;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        if (lost) {
            shim_core_error("the running core %s lost the guest GPU state at export (%s): %s serves with a fresh "
                            "Session, the guest GPU protocol restarts (guest GPU state lost)", old->path, lost_why,
                            nw->path);
            shim_release(old, old_priv, "replaced after a lost export");
            return -ENOTRECOVERABLE;
        }
        shim_log(2, "CORE RELOAD #%" PRIu64 " OK: %s (#%" PRIu64 ", %s) -> %s (#%" PRIu64 ", %s) in %.0f ms",
                 sh.reloads, old->path, old->serial, old->ops->build_id ? old->ops->build_id : "?", nw->path,
                 nw->serial, nw->ops->build_id ? nw->ops->build_id : "?", (ts.tv_sec + ts.tv_nsec / 1e9 - t0) * 1e3);
        shim_release(old, old_priv, "replaced");
        return 0;
    }
    /* 6. rollback: the successor retires, the old core is re-created from the same record */
    shim_log(0, "[ERROR] core %s refused the record at create: %s; rolling back to %s", path, why, old->path);
    if (shim_release(nw, NULL, "create refused") != 0) {
        if (result) result->outcome = QDP_RELOAD_DOWN;
        rec.adopted = true; /* the undrained successor may still reach it */
        old->ops->free_record(&rec);
        shim_set_active(NULL);
        sh.priv = NULL;
        shim_core_error("core %s refused creation and its host-service call did not drain: device down", path);
        shim_release(old, old_priv, "successor service drain failed");
        return -ENOTRECOVERABLE;
    }
    {
        void *again = NULL;
        /* A nonempty export record guarantees the old producers ceased. */
        shim_service_reopen_core(old);
        int r2 = old->ops->create(&old->svc, &rec, &again, why2, sizeof(why2));

        if (r2 == 0 && !again) {
            snprintf(why2, sizeof(why2), "core %s returned success from create without a device", old->path);
            r2 = -EPROTO;
        }
        if (r2 == -ENOTRECOVERABLE) {
            rec.adopted = true;       /* pinned by the failed rollback's Session: never released */
        }

        if (r2 == 0) {
            if (result) result->outcome = QDP_RELOAD_ROLLED_BACK;
            rec.adopted = true;
            sh.priv = again;
            old->ops->free_record(&rec);
            (void)old->ops->retire(old_priv);     /* frees the exported device; the module serves on */
            if (lost) {
                /* the record holds no state to restore: never reported as ROLLBACK OK */
                shim_core_error("core %s refused the record at create (%s); the rollback re-created %s from its LOST "
                                "record with a fresh Session (export: %s): guest GPU state lost", path, why, old->path,
                                lost_why);
                return -ENOTRECOVERABLE;
            }
            if (flags & QDP_RELOAD_RESET) {
                /* a reset record holds no state either: the exporter started fresh, as the operator consented */
                shim_core_fail("core %s refused the record at create (%s); the rollback re-created %s from its reset "
                               "record with a fresh Session (the guest GPU protocol restarts, as --reset consented): "
                               "nothing was restored", path, why, old->path);
                return r;
            }
            shim_core_fail("core %s refused the record at create (%s); ROLLBACK OK: %s re-created from its own record",
                           path, why, old->path);
            shim_log(2, "ROLLBACK OK: core %s re-created from its own record, reload of %s refused", old->path, path);
            return r;
        }
        old->ops->free_record(&rec);
        if (result) result->outcome = QDP_RELOAD_DOWN;
        shim_set_active(NULL);
        sh.priv = NULL;
        shim_core_error("core %s refused the record at create (%s) and the rollback to %s failed (%s): guest GPU state "
                        "lost, the device is down: cold restart", path, why, old->path, why2);
        shim_release(old, old_priv, "rollback failed");
        return r2 < 0 ? r2 : -EIO;
    }
}

/* ------------------------------------------------------------------------------------------------ qdp ops */
/* Item 7: the default core is the one sibling of this shim's own file, uniq-vgpu-core.so beside it: NULL when that
 * file's directory is unknown or no memory holds its path (setup then refuses; never another basename). */
static char *shim_default_core(void)
{
    Dl_info di;
    char *path = NULL;

    if (dladdr((const void *)shim_default_core, &di) && di.dli_fname) {
        const char *slash = strrchr(di.dli_fname, '/');

        if (slash && (SHIM_TEST_FAULT("shim_default_alloc") ||
                      asprintf(&path, "%.*s/%s", (int)(slash - di.dli_fname), di.dli_fname, SHIM_CORE_FILE) < 0)) {
            path = NULL;
        }
    }
    return path;
}

static int shim_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    char why[768] = "", *core = NULL;
    bool core_given = false;
    bool had_logger, had_notifier;
    size_t alen = args ? strlen(args) : 0;
    ShimCore *m;
    void *cpriv = NULL;
    int r;

    if (sh.set_up || sh.active) {
        fprintf(stderr, "[uniq-vgpu][shim] [ERROR] one device per process\n");
        return -EBUSY;
    }
    if (!env || env->size < offsetof(qdp_host_env, host_lifecycle_caps) + sizeof(env->host_lifecycle_caps) ||
        !(env->host_lifecycle_caps & QDP_HOST_LIFECYCLE_HOOKS) || !env->host_ops ||
        env->host_ops->size < sizeof(qdp_host_ops) || !env->host_ops->log) {
        fprintf(stderr, "[uniq-vgpu][shim] [ERROR] host lacks qdp services or lifecycle hooks\n");
        return -ENOTSUP;
    }
    sh.vfu = ctx;
    sh.host_ops = env->host_ops;
    had_logger = __atomic_load_n(&shim_logger.started, __ATOMIC_ACQUIRE);
    had_notifier = shim_notify_fd >= 0;
    r = shim_logger_start();
    if (r) return r;
    r = shim_notify_start();
    if (r) {
        if (!had_logger) shim_logger_abort_start();
        return r; /* host reports setup failure under its own watchdog */
    }
    if (env->edid && env->edid_len) {
        sh.edid = malloc(env->edid_len);
        if (!sh.edid) {
            fprintf(stderr, "[uniq-vgpu][shim] [ERROR] no memory for the EDID copy\n");
            shim_setup_abort_workers(had_logger, had_notifier);
            return -ENOMEM;
        }
        memcpy(sh.edid, env->edid, env->edid_len);
        sh.edid_len = env->edid_len;
    }
    /* core=PATH is the shim's; the rest goes to the core as it is */
    sh.args = calloc(1, alen + 1);
    if (!sh.args) {
        fprintf(stderr, "[uniq-vgpu][shim] [ERROR] no memory for the plugin args\n");
        free(sh.edid);
        sh.edid = NULL;
        sh.edid_len = 0;
        shim_setup_abort_workers(had_logger, had_notifier);
        return -ENOMEM;
    }
    for (const char *p = args; p && *p;) {
        const char *e = strchr(p, ',');
        size_t n = e ? (size_t)(e - p) : strlen(p);

        if (n > 5 && !strncmp(p, "core=", 5)) {
            free(core);
            core = strndup(p + 5, n - 5);
            core_given = true;
        } else if (n) {
            size_t l = strlen(sh.args);

            snprintf(sh.args + l, alen + 1 - l, "%s%.*s", l ? "," : "", (int)n, p);
        }
        p = e ? e + 1 : p + n;
    }
    if (!core && !core_given) {
        core = shim_default_core();
    }
    if (!core) {
        /* never another core than the one asked for (or the default sibling): no memory for its path, or no known
         * directory of this shim, is a refusal */
        fprintf(stderr, "[uniq-vgpu][shim] [ERROR] no memory for the core path (or no directory of the shim to find "
                "%s in): setup refused\n", SHIM_CORE_FILE);
        free(sh.args);
        free(sh.edid);
        sh.args = NULL;
        sh.edid = NULL;
        sh.edid_len = 0;
        shim_setup_abort_workers(had_logger, had_notifier);
        return -ENOMEM;
    }
    r = shim_load_core(core, false, &m, why, sizeof(why));
    if (r) {
        char line[1024];
        free(core);
        free(sh.args);
        free(sh.edid);
        sh.args = NULL;
        sh.edid = NULL;
        sh.edid_len = 0;
        shim_setup_abort_workers(had_logger, had_notifier);
        snprintf(line, sizeof(line), "[uniq-vgpu][shim] [ERROR] cannot load the core: %s\n", why);
        qdp_stderr_try_write(line);
        return r;
    }
    free(core);
    snprintf(sh.envelope, sizeof(sh.envelope), "%s", m->ops->envelope);
    r = m->ops->create(&m->svc, NULL, &cpriv, why, sizeof(why));
    if (r == 0 && !cpriv) {
        /* uvg-core.h create: success is 0 AND a non-NULL *priv; the boot is held to it as a reload is */
        snprintf(why, sizeof(why), "core %.600s returned success from create without a device", m->path);
        r = -EPROTO;
    }
    if (r) {
        /* qdev-host exits on a failed setup.  The core stays mapped (a failed creation may leave threads, as the
         * former plugin did); the shim forgets its state, so a host may call setup() again. */
        shim_log(0, "[ERROR] core %s: device creation failed: %s", m->path, why[0] ? why : strerror(-r));
        free(sh.args);
        free(sh.edid);
        sh.args = NULL;
        sh.edid = NULL;
        sh.edid_len = 0;
        sh.envelope[0] = '\0';
        return r;
    }
    shim_set_active(m);
    sh.priv = cpriv;
    shim_log(2, "core %s loaded (%s, core ABI %u.%u, envelope %s)", m->path, m->ops->build_id ? m->ops->build_id : "?",
             m->ops->abi_major, m->ops->abi_minor, sh.envelope);
    sh.set_up = true;
    *priv = &sh;
    return 0;
}

/* The host calls ready only after setup returned, and prepare before any
 * resource destruction and before entering qdp teardown. */
__attribute__((visibility("default")))
void qdp_setup_complete_v1(void *priv)
{
    if (priv != &sh || !sh.set_up) return;
    __atomic_store_n(&sh.services_open, true, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
int qdp_prepare_teardown_v1(void *priv)
{
    struct timespec deadline;
    int r;
    if (priv != &sh || !sh.set_up) return -EINVAL;
    r = shim_service_deadline(&deadline);
    if (r) return r;
    r = shim_service_lock_until(&deadline);
    if (r) return r;
    shim_logger.host_enabled = false;
    __atomic_store_n(&sh.services_open, false, __ATOMIC_RELEASE);
    if (sh.active) __atomic_store_n(&sh.active->services_open, false, __ATOMIC_RELEASE);
    for (ShimCore *m = sh.residents; m; m = m->next_resident)
        __atomic_store_n(&m->services_open, false, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&service_lock);
    r = shim_service_wait(NULL, &deadline);
    if (sh.active) shim_service_notice(sh.active);
    for (ShimCore *m = sh.residents; m; m = m->next_resident) shim_service_notice(m);
    return r;
}

static void shim_teardown(void *priv)
{
    if (sh.active) {
        sh.active->ops->teardown(sh.priv);
    }
    /* uvg-core.h: a retired core kept mapped gets teardown(NULL) at process exit (a Session it kept because its
     * producers never reached their barrier delivers the stored exception here, before the PCI parent goes) */
    for (ShimCore *m = sh.residents; m; m = m->next_resident) {
        if (m->pending_retire && m->ops->retire(m->pending_priv) == 0) continue;
        m->ops->teardown(NULL);
    }
    shim_logger_flush_shutdown();
}

static int shim_reset(void *priv, vfu_reset_type_t type)
{
    if (!sh.active || sh.quarantined) {
        return type == VFU_RESET_LOST_CONN ? QDP_RESET_EXIT : 0;
    }
    return sh.active->ops->reset(sh.priv, type);
}

static bool shim_get_scanout(void *priv, qdp_scanout *out)
{
    if (!sh.active || sh.quarantined) {
        memset(out, 0, sizeof(*out));
        out->fd = -1;
        return false;
    }
    return sh.active->ops->get_scanout(sh.priv, out);
}

static int shim_quiesce(void *priv)
{
    /* A resident core may still own producers. With no active core there is
     * no operation that can establish the qdp guest-memory quiesce promise. */
    int r;

    if (sh.quarantined) return -EBUSY;
    r = sh.active ? sh.active->ops->quiesce(sh.priv) : (sh.residents ? -EBUSY : 0);

    if (r == 0) {
        sh.quiesced = true;
        sh.quiesce_owner = sh.active;
        sh.quiesce_priv = sh.priv;
    }
    return r;
}

static void shim_resume(void *priv)
{
    ShimCore *owner = sh.quarantined ? sh.quiesce_owner : sh.active;
    void *owner_priv = sh.quarantined ? sh.quiesce_priv : sh.priv;

    sh.quiesced = false;
    if (owner) owner->ops->resume(owner_priv);
    sh.quiesce_owner = NULL;
    sh.quiesce_priv = NULL;
}

static void shim_dma_register(void *priv, const qdp_dma_region *region)
{
    if (sh.quarantined) return; /* a successful quiesce is required before host map changes */
    if (sh.nregions == sh.cap) {
        size_t cap = sh.cap ? sh.cap * 2 : 16;
        qdp_dma_region *n = SHIM_TEST_FAULT("shim_registry_grow") ? NULL : realloc(sh.regions, cap * sizeof(*n));

        if (!n) {
            sh.registry_lost = true;     /* core reloads are refused from now on: a successor would miss it */
            shim_log(0, "[ERROR] region registry: no memory; a later core would not see iova 0x%" PRIx64
                     ": core reloads refused (cold restart)", region->iova);
        } else {
            sh.regions = n;
            sh.cap = cap;
        }
    }
    if (sh.nregions < sh.cap) {
        sh.regions[sh.nregions++] = *region;
    }
    if (sh.active) {
        sh.active->ops->dma_register(sh.priv, region);
    }
}

/* the registry entry of this region: the same guest range and backing (a host may pass another struct) */
static bool shim_region_same(const qdp_dma_region *a, const qdp_dma_region *b)
{
    return a->iova == b->iova && a->len == b->len && a->fd == b->fd && a->fd_offset == b->fd_offset &&
           a->vaddr == b->vaddr;
}

static void shim_dma_unregister(void *priv, const qdp_dma_region *region)
{
    if (sh.quarantined) return;
    if (sh.active) {
        sh.active->ops->dma_unregister(sh.priv, region);
    }
    for (size_t i = 0; i < sh.nregions; i++) {
        if (shim_region_same(&sh.regions[i], region)) {
            memmove(&sh.regions[i], &sh.regions[i + 1], (sh.nregions - i - 1) * sizeof(sh.regions[0]));
            sh.nregions--;
            break;
        }
    }
}

static bool shim_get_cursor(void *priv, qdp_cursor *out)
{
    if (!sh.active || sh.quarantined) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return sh.active->ops->get_cursor(sh.priv, out);
}

static int shim_ui_info(void *priv, const qdp_ui_info *info)
{
    if (!sh.active || sh.quarantined) {
        return -ENODEV;
    }
    return sh.active->ops->ui_info ? sh.active->ops->ui_info(sh.priv, info) : -ENOTSUP;
}

static const char *shim_abi_tag(void *priv)
{
    return sh.envelope;
}

static int shim_swap(void *priv, const char *arg)
{
    if (!sh.active || sh.quarantined) {
        return -ENODEV;
    }
    return sh.active->ops->swap ? sh.active->ops->swap(sh.priv, arg) : -ENOTSUP;
}

/* A quarantine keeps the current owner mapped. If the operation changed
 * cores, this is the current quiesce owner, not the retired predecessor. */
static int shim_quarantine_current(void)
{
    ShimCore *m = sh.active;

    if (sh.quarantined) return 0;
    if (sh.quiesced) {
        sh.quiesce_owner = m;
        sh.quiesce_priv = sh.priv;
    }
    sh.quarantined = true;
    return m ? shim_service_close_core(m, false) : 0;
}

__attribute__((visibility("default")))
int qdp_reload_quarantine_v1(void *priv, uint64_t request_id)
{
    if (priv != &sh || !request_id) return -EINVAL;
    return shim_quarantine_current();
}

static int shim_reload_outcome(void *priv, const char *path, uint32_t flags, uint64_t request_id,
                               qdp_reload_outcome_v1 *result)
{
    qdp_reload_outcome_v1 nested = { .size = sizeof(nested) };
    ShimCore *m;
    int r;

    if (!result || result->size < sizeof(*result) || !request_id) return -EINVAL;
    *result = (qdp_reload_outcome_v1){
        .size = sizeof(*result), .version = QDP_RELOAD_OUTCOME_VERSION, .request_id = request_id,
        .details = (flags & QDP_RELOAD_RESET) ? QDP_RELOAD_DETAIL_RESET : 0,
    };
    sh.core_error_pending = false;
    if (path && !strncmp(path, "core:", 5)) {
        return shim_core_reload(path + 5, flags, result);
    }
    if (!sh.active || sh.quarantined) {
        shim_core_fail("device is down; restart is required");
        return -ENODEV;
    }
    m = sh.active;
    if (!m->nested_outcome) {
        shim_core_fail("legacy core cannot report nested reload outcome");
        return -ENOTSUP;
    }
    if (!sh.quiesced) {
        shim_core_fail("nested reload needs the host's quiesce bracket");
        return -EBUSY;
    }
    r = m->nested_outcome(sh.priv, path, flags, request_id, &nested);
    if (r > 0) r = -r;
    if (!qdp_reload_outcome_v1_valid(&nested, request_id) ||
        (!r && (!nested.attempted || nested.outcome != QDP_RELOAD_RELOADED))) {
        int drain;

        /* No outcome bytes authorize a rollback, release or retirement. Keep
         * this exact core and priv for the paired resume and process exit. */
        drain = shim_quarantine_current();
        *result = (qdp_reload_outcome_v1){
            .size = sizeof(*result), .version = QDP_RELOAD_OUTCOME_VERSION, .request_id = request_id,
            .attempted = 1, .outcome = QDP_RELOAD_DOWN,
            .details = QDP_RELOAD_DETAIL_PROTOCOL_ERROR | ((flags & QDP_RELOAD_RESET) ? QDP_RELOAD_DETAIL_RESET : 0),
        };
        shim_core_error("core %s version=%s request_id=%" PRIu64 " outcome=DOWN reason=protocol-error%s",
                        m->path, m->ops->build_id ? m->ops->build_id : "?", request_id,
                        drain ? "; service drain incomplete, core retained" : "");
        return -EPROTO;
    }
    *result = nested;
    return r;
}

/* A host with the old v4 callback supplies no request id/outcome channel.
 * Its nested operation must be refused before calling even a capable core. */
static int shim_reload(void *priv, const char *path, uint32_t flags)
{
    sh.core_error_pending = false;
    if (path && !strncmp(path, "core:", 5))
        return shim_core_reload(path + 5, flags, NULL); /* old-host outer policy remains separately qualified */
    if (!sh.active || sh.quarantined) return -ENODEV;
    if (!sh.active->nested_outcome)
        shim_core_fail("legacy core cannot report nested reload outcome");
    else
        shim_core_fail("host cannot report reload outcomes");
    return -ENOTSUP;
}

__attribute__((visibility("default")))
int qdp_reload_request_v1(void *priv, const char *path, uint32_t flags, uint64_t request_id,
                          qdp_reload_outcome_v1 *result)
{
    int r = shim_reload_outcome(priv, path, flags, request_id, result);
    if (result) SHIM_TEST_CORRUPT_RESULT(result);
    return r;
}
}

/* The core's report, then the shim's fields.  qdev-host reads the reason of a refused reload from the report's
 * trailing last_reload_error='...' (it takes everything up to the LAST quote), so after a failed core reload that
 * field carries the shim's reason, and the shim's own fields carry no quote. */
static const char *shim_backend_report(void *priv, char *buf, size_t len)
{
    char core[4096] = "";
    const char *cr = NULL;

    if (!buf || !len) {
        return NULL;
    }
    if (sh.active && !sh.quarantined && sh.active->ops->backend_report) {
        cr = sh.active->ops->backend_report(sh.priv, core, sizeof(core));
    }
    if (!cr) {
        snprintf(core, sizeof(core), "envelope=%s state_handover=0 device=%s last_reload_error=''", sh.envelope,
                 sh.active && !sh.quarantined ? "up" : "down");
    }
    if (sh.core_error_pending) {
        char *e = strstr(core, "last_reload_error='");
        size_t l;

        if (e) {
            *e = '\0';
        }
        l = strlen(core);
        snprintf(core + l, sizeof(core) - l, "%slast_reload_error='", (l && core[l - 1] != ' ') ? " " : "");
        l = strlen(core);
        for (const char *p = sh.last_core_error; *p && l + 2 < sizeof(core); p++) {
            core[l++] = *p == '\'' ? '"' : *p;
        }
        core[l] = '\0';
        snprintf(core + l, sizeof(core) - l, "'");
    }
    snprintf(buf, len, "%s core=%s core_build=%s core_abi=%u.%u core_reloads=%" PRIu64 " core_resident=%" PRIu64, core,
             sh.active ? sh.active->path : "(down)",
             sh.active && sh.active->ops->build_id ? sh.active->ops->build_id : "?",
             sh.active ? sh.active->ops->abi_major : 0, sh.active ? sh.active->ops->abi_minor : 0, sh.reloads,
             sh.resident);
    return buf;
}

/* "reload SPEC [--reset] [--allow-unflushed] [--allow-guest-gpu-loss]" through the control passthrough: the same
 * gates qdev-host's reload verb applies, from the bracket the host reports in flags. */
static void shim_control_reload(char *args, uint32_t flags, const qdp_control_reply *reply)
{
    bool reset = false, allow_unflushed = false, allow_loss = false, bad = false;
    const qdp_control_reply_outcome_v1 *extended = NULL;
    qdp_reload_outcome_v1 outcome = { .size = sizeof(outcome) };
    char *spec = NULL, *save = NULL, text[1024];
    int r;

    for (char *t = strtok_r(args, " \t", &save); t; t = strtok_r(NULL, " \t", &save)) {
        if (!strcmp(t, "--reset")) {
            reset = true;
        } else if (!strcmp(t, "--allow-unflushed")) {
            allow_unflushed = true;
        } else if (!strcmp(t, "--allow-guest-gpu-loss")) {
            allow_loss = true;
        } else if (t[0] == '-' || spec) {
            bad = true;
        } else {
            spec = t;
        }
    }
    if (bad || !spec) {
        reply->fn(reply->host, -EINVAL, "usage: reload core:PATH[,OPTS]|LIBMLAPI [--reset] [--allow-unflushed] "
                  "[--allow-guest-gpu-loss]");
        return;
    }
    if (!(flags & QDP_CONTROL_QUIESCED)) {
        reply->fn(reply->host, -EBUSY, "reload needs the host's quiesce bracket: core --quiesced --vm-stopped reload ...");
        return;
    }
    if ((flags & QDP_CONTROL_ATTACHED) && !(flags & QDP_CONTROL_VM_STOPPED)) {
        reply->fn(reply->host, -EBUSY, "reload under an attached guest needs its vCPUs stopped: core --vm-stopped "
                  "(or --vm-paused) --quiesced reload ...");
        return;
    }
    /* the admission of qdev-host's reload verb (qdev-host.c ctl_command "reload"), applied on this route too: an
     * attached --reset starts the guest protocol fresh and loses the guest's GPU state, so it needs the operator's
     * --allow-guest-gpu-loss exactly as there; checked before anything is loaded */
    if ((flags & QDP_CONTROL_ATTACHED) && reset && !allow_loss) {
        reply->fn(reply->host, -EPERM, "reload refused: the guest is attached and --reset starts its GPU protocol "
                  "fresh (guest GPU state lost, RELOAD-LIVE-REINIT); add --allow-guest-gpu-loss to override");
        return;
    }
    if ((flags & QDP_CONTROL_ATTACHED) && !reset) {
        char rep[4096];
        bool handover, flush;

        shim_backend_report(NULL, rep, sizeof(rep));
        handover = strstr(rep, " state_handover=1 ") != NULL;
        flush = handover && strstr(rep, " handover_flush=1 ") != NULL;
        if (!handover && !allow_loss) {
            reply->fn(reply->host, -EPERM, "reload refused: the guest is attached and the backend cannot hand its state "
                      "over (RELOAD-LIVE-REINIT); add --allow-guest-gpu-loss to override");
            return;
        }
        if (handover && !flush && !allow_unflushed && !allow_loss) {
            reply->fn(reply->host, -EPERM, "reload refused: the backend hand-over does not flush GPU-written resources; "
                      "add --allow-unflushed to accept that");
            return;
        }
    }
    if (reply->size >= sizeof(*extended)) {
        const qdp_control_reply_outcome_v1 *candidate = (const void *)reply;
        if (candidate->version == QDP_RELOAD_OUTCOME_VERSION && candidate->request_id && candidate->fn_outcome)
            extended = candidate;
    }
    r = extended ? shim_reload_outcome(NULL, spec, reset ? QDP_RELOAD_RESET : 0, extended->request_id, &outcome) :
                   shim_reload(NULL, spec, reset ? QDP_RELOAD_RESET : 0);
    if (r == 0) {
        snprintf(text, sizeof(text), "reloaded %s%s", spec, reset ? " (reset)" : "");
    } else {
        snprintf(text, sizeof(text), "reload: %s (%s)", strerror(-r),
                 sh.core_error_pending ? sh.last_core_error : "see the backend report");
    }
    if (extended) {
        SHIM_TEST_CORRUPT_RESULT(&outcome);
        extended->fn_outcome(reply->host, r, text, &outcome);
    }
    else reply->fn(reply->host, r, text);
}

static int shim_control(void *priv, const char *line, uint32_t flags, const qdp_control_reply *reply)
{
    char text[3072];

    if (!line || !reply || !reply->fn) {
        return -EINVAL;
    }
    if (!strcmp(line, "status")) {
        snprintf(text, sizeof(text),
                 "core=%s core_build=%s core_abi=%u.%u core_reloads=%" PRIu64 " core_loads=%" PRIu64
                 " core_resident=%" PRIu64 " envelope=%s regions=%zu quiesced=%d record_len=%zu record_crc=%08x"
                 " record_tags=%s last_core_error='%s'",
                 sh.active ? sh.active->path : "(down)",
                 sh.active && sh.active->ops->build_id ? sh.active->ops->build_id : "?",
                 sh.active ? sh.active->ops->abi_major : 0, sh.active ? sh.active->ops->abi_minor : 0, sh.reloads,
                 sh.loads, sh.resident, sh.envelope, sh.nregions, sh.quiesced, sh.rec_len, sh.rec_crc,
                 sh.rec_tags[0] ? sh.rec_tags : "-", sh.last_core_error);
        reply->fn(reply->host, 0, text);
        return 0;
    }
    if (!strcmp(line, "abi")) {
        snprintf(text, sizeof(text), "shim_abi=%u.%u shim=%s core_abi=%u.%u envelope=%s qdp_abi=%u", UVG_SHIM_ABI_MAJOR,
                 UVG_SHIM_ABI_MINOR, SHIM_VERSION, sh.active ? sh.active->ops->abi_major : 0,
                 sh.active ? sh.active->ops->abi_minor : 0, sh.envelope, QDP_ABI_VERSION);
        reply->fn(reply->host, 0, text);
        return 0;
    }
    if (!strncmp(line, "reload", 6) && (line[6] == ' ' || line[6] == '\t' || line[6] == '\0')) {
        char *args = SHIM_TEST_FAULT("shim_control_args") ? NULL : strdup(line + 6);

        if (!args) {
            reply->fn(reply->host, -ENOMEM, "reload refused: no memory for its arguments (nothing changed)");
            return 0;
        }
        shim_control_reload(args, flags, reply);
        free(args);
        return 0;
    }
    if (sh.active && !sh.quarantined && sh.active->ops->control) {
        return sh.active->ops->control(sh.priv, line, flags, reply);
    }
    snprintf(text, sizeof(text), "no core command '%.200s' (%s)", line, sh.active ? "the core has no control" :
             "the device is down");
    reply->fn(reply->host, -ENOTSUP, text);
    return 0;
}

static const qdp_device_ops shim_ops = {
    .abi_version = QDP_ABI_VERSION,
    .name = SHIM_NAME,
    .version = SHIM_VERSION,
    .setup = shim_setup,
    .teardown = shim_teardown,
    .reset = shim_reset,
    .get_scanout = shim_get_scanout,
    .flags = QDP_F_PLUGIN_DAMAGE,
    .quiesce = shim_quiesce,
    .resume = shim_resume,
    .dma_register = shim_dma_register,
    .dma_unregister = shim_dma_unregister,
    .get_cursor = shim_get_cursor,
    .ui_info = shim_ui_info,
    .abi_tag = shim_abi_tag,
    .swap = shim_swap,
    .reload = shim_reload,
    .backend_report = shim_backend_report,
    .control = shim_control,
};

__attribute__((visibility("default")))
const qdp_device_ops *qdp_plugin_v1(void)
{
    return &shim_ops;
}
