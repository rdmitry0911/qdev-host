/* Native host-service lifetime contract. The production shim is run with a
 * real libvfio-user context, existing v1 core stubs, and a host boundary
 * double. This does not claim GPU, guest, or end-to-end coverage. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "qdp.h"
#include "stub_core_shm.h"

static unsigned before[4], after[4], setup_calls[4], core_log_lines, shim_log_lines;
static uint64_t last_host_frame_seq;
static unsigned last_host_frame_full;
static int phase, failures, checks;
static pthread_mutex_t frame_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frame_cond = PTHREAD_COND_INITIALIZER;
static bool frame_block, frame_entered, block_full_frame;
static pthread_mutex_t log_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t log_cond = PTHREAD_COND_INITIALIZER;
static bool host_log_block;
static unsigned host_log_entered, host_live_core_count, late_core_log_count;
static void hit(unsigned id)
{
    int p = __atomic_load_n(&phase, __ATOMIC_SEQ_CST);
    if (p == 1) __atomic_add_fetch(&before[id], 1, __ATOMIC_SEQ_CST);
    if (p == 2) __atomic_add_fetch(&after[id], 1, __ATOMIC_SEQ_CST);
    if (p == 3) __atomic_add_fetch(&setup_calls[id], 1, __ATOMIC_SEQ_CST);
}
static unsigned count(unsigned *n) { return __atomic_load_n(n, __ATOMIC_SEQ_CST); }
static int host_irq(void *host, uint32_t n) { hit(0); return n == 0 ? 0 : -EINVAL; }
static void host_frame(void *host, const qdp_frame_info *frame)
{
    hit(1);
    __atomic_store_n(&last_host_frame_seq, frame->seq, __ATOMIC_SEQ_CST);
    __atomic_store_n(&last_host_frame_full, frame->w == 0 || frame->h == 0, __ATOMIC_SEQ_CST);
    pthread_mutex_lock(&frame_lock);
    if (!(frame->x == 11 && frame->w == 1 && frame->h == 1) &&
        !(block_full_frame && frame->w == 0)) {
        pthread_mutex_unlock(&frame_lock);
        return;
    }
    frame_entered = true;
    pthread_cond_broadcast(&frame_cond);
    while (frame_block) pthread_cond_wait(&frame_cond, &frame_lock);
    pthread_mutex_unlock(&frame_lock);
}
static void host_cursor(void *host) { hit(2); }
static void host_log(void *host, int level, const char *fmt, ...)
{
    char line[2048];
    va_list ap;
    int call_phase = __atomic_load_n(&phase, __ATOMIC_SEQ_CST);
    hit(3);
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (strstr(line, "test nonblocking core log")) {
        pthread_mutex_lock(&log_lock);
        __atomic_add_fetch(&host_log_entered, 1, __ATOMIC_SEQ_CST);
        while (host_log_block) pthread_cond_wait(&log_cond, &log_lock);
        pthread_mutex_unlock(&log_lock);
    }
    if (level == 2 && strstr(line, "core #1") && strstr(line, "test live core log"))
        __atomic_add_fetch(&host_live_core_count, 1, __ATOMIC_SEQ_CST);
    if (call_phase == 2 &&
        (strstr(line, "test-burst-") || strstr(line, "test nonblocking core log")))
        __atomic_add_fetch(&late_core_log_count, 1, __ATOMIC_SEQ_CST);
    if (strstr(line, "test host-service-lifetime callback")) __atomic_add_fetch(&core_log_lines, 1, __ATOMIC_SEQ_CST);
    if (strstr(line, "TEST shim service log")) __atomic_add_fetch(&shim_log_lines, 1, __ATOMIC_SEQ_CST);
    fprintf(stderr, "test-host[%d] %s\n", level, line);
}
static int reply_status = 999;
static void reply_fn(void *host, int status, const char *text) { reply_status = status; }
static void reply_ignore(void *host, int status, const char *text) { (void)host; (void)status; (void)text; }
static void check(bool ok, const char *what)
{
    checks++;
    if (!ok) failures++;
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
}
static bool wait_u32(uint32_t *p, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (__atomic_load_n(p, __ATOMIC_SEQ_CST)) return true;
        usleep(1000);
    }
    return false;
}
static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    struct dirent *entry;
    int n = 0;
    if (!d) return -1;
    while ((entry = readdir(d)) != NULL)
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) n++;
    closedir(d);
    return n;
}
static int count_threads(void)
{
    DIR *d = opendir("/proc/self/task");
    struct dirent *entry;
    int n = 0;
    if (!d) return -1;
    while ((entry = readdir(d)) != NULL)
        if (strcmp(entry->d_name, ".") && strcmp(entry->d_name, "..")) n++;
    closedir(d);
    return n;
}
static bool wait_count(unsigned *p, unsigned n, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (count(p) >= n) return true;
        usleep(1000);
    }
    return false;
}
static bool wait_file(const char *path, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++) {
        if (access(path, F_OK) == 0) return true;
        usleep(1000);
    }
    return false;
}
static bool create_marker(const char *dir, const char *name)
{
    char path[256];
    int fd;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return false;
    close(fd);
    return true;
}
/* The process-owned logger writes to stderr, not the qdp host service. Count
 * only lines containing both the core identity and the message, so a shim
 * notice or another core's message cannot satisfy this check. */
static unsigned log_count(const char *path, const char *identity, const char *message)
{
    char line[4096];
    unsigned n = 0;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    while (fgets(line, sizeof(line), f))
        if (strstr(line, identity) && strstr(line, message)) n++;
    fclose(f);
    return n;
}
static bool wait_log_count(const char *path, const char *identity, const char *message, unsigned n)
{
    for (unsigned i = 0; i < 2000; i++) {
        if (log_count(path, identity, message) >= n) return true;
        usleep(1000);
    }
    return false;
}
typedef struct BurstStats {
    unsigned delivered[2], summaries[2];
    uint64_t dropped[2];
} BurstStats;
static bool wait_burst_stats(const char *path, unsigned core, BurstStats *out)
{
    char identity[32];
    snprintf(identity, sizeof(identity), "core #%u", core);
    for (unsigned i = 0; i < 300; i++) {
        char line[4096];
        BurstStats s = { 0 };
        FILE *f = fopen(path, "r");
        if (f) {
            while (fgets(line, sizeof(line), f)) {
                const char *p;
                int which;
                if (!strstr(line, identity)) continue;
                if (strstr(line, "test-burst-error")) s.delivered[0]++;
                if (strstr(line, "test-burst-info")) s.delivered[1]++;
                p = strstr(line, "level=");
                which = p && atoi(p + 6) == 0 ? 0 : p && atoi(p + 6) == 2 ? 1 : -1;
                p = strstr(line, "dropped=");
                if (which >= 0 && p) { s.dropped[which] += strtoull(p + 8, NULL, 10); s.summaries[which]++; }
            }
            fclose(f);
        }
        *out = s;
        if (s.delivered[0] + s.dropped[0] == STUB_LOG_BURST_COUNT &&
            s.delivered[1] + s.dropped[1] == STUB_LOG_BURST_COUNT &&
            s.dropped[0] && s.dropped[1] && s.summaries[0] == 1 && s.summaries[1] == 1) return true;
        usleep(10000);
    }
    return false;
}
struct Reload { const qdp_device_ops *ops; void *priv; char path[1024]; int rc, done; };
struct SetupCall { const qdp_device_ops *ops; vfu_ctx_t *ctx; const char *args; const qdp_host_env *env; void *priv; int rc, done; };
static void *setup_thread(void *arg)
{
    struct SetupCall *x = arg;
    x->rc = x->ops->setup(x->ctx, x->args, x->env, &x->priv);
    __atomic_store_n(&x->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
struct LogCall { const qdp_device_ops *ops; void *priv; qdp_control_reply *reply; int rc, done; };
static void *core_log_thread(void *arg)
{
    struct LogCall *x = arg;
    x->rc = x->ops->control(x->priv, "test-core-log", 0, x->reply);
    __atomic_store_n(&x->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *core_burst_thread(void *arg)
{
    struct LogCall *x = arg;
    x->rc = x->ops->control(x->priv, "test-log-burst", 0, x->reply);
    __atomic_store_n(&x->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
struct TeardownCall { const qdp_device_ops *ops; void *priv; int done; };
static void *teardown_thread(void *arg)
{
    struct TeardownCall *x = arg;
    x->ops->teardown(x->priv);
    __atomic_store_n(&x->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}
static void *reload_thread(void *arg)
{
    struct Reload *x = arg;
    int r = x->ops->quiesce(x->priv);
    if (!r) r = x->ops->reload(x->priv, x->path, 0);
    x->ops->resume(x->priv);
    x->rc = r;
    __atomic_store_n(&x->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

int main(int argc, char **argv)
{
    qdp_host_ops hosts = { .size = sizeof(hosts), .irq_trigger = host_irq, .frame_ready = host_frame,
                           .cursor_changed = host_cursor, .log = host_log };
    union { max_align_t align; unsigned char bytes[64]; } env_mem = { 0 };
    qdp_host_env *env = (qdp_host_env *)env_mem.bytes;
    size_t caps_offset = offsetof(qdp_host_env, host_ops) + sizeof(env->host_ops);
    uint32_t lifecycle_caps = 1u;
    qdp_control_reply reply = { .size = sizeof(reply), .fn = reply_fn };
    char dir[] = "/tmp/w6svc-XXXXXX", sock[160], shmfile[160], logfile[160], args[1024], fault[180];
    const qdp_device_ops *ops;
    qdp_plugin_v1_fn fn;
    int (*prepare)(void *);
    void (*ready)(void *);
    vfu_ctx_t *ctx;
    stub_shm *shm;
    void *lib, *priv = NULL;
    struct Reload x = { 0 };
    pthread_t thread;
    bool short_timeout = argc == 5 && !strcmp(argv[4], "timeout");
    bool no_cap = argc == 5 && !strcmp(argv[4], "no-cap");
    bool refuse = argc == 5 && !strcmp(argv[4], "refuse");
    bool notify_drain = argc == 5 && !strcmp(argv[4], "notify-drain");
    bool notify_order = argc == 5 && !strcmp(argv[4], "notify-order");
    bool notify_retire_idle = argc == 5 && !strcmp(argv[4], "notify-retire-idle");
    bool notify_retire = argc == 5 && (!strcmp(argv[4], "notify-retire") || notify_retire_idle);
    bool admission_race = argc == 5 && !strcmp(argv[4], "admission-race");
    bool admission_open = argc == 5 && !strcmp(argv[4], "admission-open");
    bool logger_burst = argc == 5 && !strcmp(argv[4], "logger-burst");
    bool logger_retire = argc == 5 && !strcmp(argv[4], "logger-retire");
    bool logger_sink_fail = argc == 5 && !strcmp(argv[4], "logger-sink-fail");
    bool logger_cut = argc == 5 && !strcmp(argv[4], "logger-admission-cut");
    bool logger_owner_alloc = argc == 5 && !strcmp(argv[4], "logger-owner-alloc");
    bool blocked_error = argc == 5 && !strcmp(argv[4], "notify-eventfd-blocked");
    bool no_eventfd = argc == 5 && (!strcmp(argv[4], "notify-eventfd") || blocked_error);
    bool no_thread = argc == 5 && !strcmp(argv[4], "notify-thread");
    bool no_notifier = no_eventfd || no_thread;
    int fd, r, fd_before = -1, threads_before = -1;
    unsigned global_sink_before, host_shim_before;

    if ((argc != 4 && !short_timeout && !no_cap && !refuse && !notify_drain && !notify_order && !notify_retire && !admission_race && !admission_open && !logger_burst && !logger_retire && !logger_sink_fail && !logger_cut && !logger_owner_alloc && !no_notifier) || !mkdtemp(dir)) return 2;
    snprintf(sock, sizeof(sock), "%s/device.sock", dir);
    snprintf(shmfile, sizeof(shmfile), "%s/stub.shm", dir);
    snprintf(logfile, sizeof(logfile), "%s/shim.log", dir);
    fd = open(logfile, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0 || dup2(fd, STDERR_FILENO) < 0) return 2;
    close(fd);
    fd = open(shmfile, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(*shm))) return 2;
    shm = mmap(NULL, sizeof(*shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) return 2;
    setenv("UVG_STUB_SHM", shmfile, 1);
    setenv("UVG_TEST_HOSTSERVICE_TEARDOWN", "1", 1);
    setenv("UVG_TEST_HOSTSERVICE_SETUP", "1", 1);
    setenv("UVG_TEST_SHIM_SERVICE_LOG", "1", 1);
    env->size = no_cap ? caps_offset : caps_offset + sizeof(lifecycle_caps);
    env->host_ops = &hosts;
    if (!no_cap) memcpy(env_mem.bytes + caps_offset, &lifecycle_caps, sizeof(lifecycle_caps));
    if (short_timeout) {
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(fault, sizeof(fault), "%s/shim_drain_short", dir);
        fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return 2;
        close(fd);
    }
    if (no_notifier) {
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(fault, sizeof(fault), "%s/%s", dir,
                 no_eventfd ? "shim_notify_eventfd" : "shim_notify_thread");
        fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return 2;
        close(fd);
    }
    if (logger_owner_alloc) {
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        if (!create_marker(dir, "shim_log_owner_alloc")) return 2;
    }
    ctx = vfu_create_ctx(VFU_TRANS_SOCK, sock, LIBVFIO_USER_FLAG_ATTACH_NB, NULL, VFU_DEV_TYPE_PCI);
    if (!ctx) { perror("vfu_create_ctx"); return 2; }
    lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) { fprintf(stderr, "dlopen: %s\n", dlerror()); return 2; }
    *(void **)(&fn) = dlsym(lib, QDP_PLUGIN_SYMBOL);
    *(void **)(&prepare) = dlsym(lib, "qdp_prepare_teardown_v1");
    *(void **)(&ready) = dlsym(lib, "qdp_setup_complete_v1");
    ops = fn ? fn() : NULL;
    if (!ops) return 2;
    snprintf(args, sizeof(args), "core=%s", argv[2]);
    __atomic_store_n(&phase, 3, __ATOMIC_SEQ_CST);
    if (no_notifier || logger_owner_alloc) {
        fd_before = count_fds();
        threads_before = count_threads();
    }
    if (blocked_error) {
        struct SetupCall sx = { .ops = ops, .ctx = ctx, .args = args, .env = env };
        int pfds[2], saved = dup(STDERR_FILENO), flags;
        char bytes[4096] = { 0 };
        bool returned;
        if (saved < 0 || pipe2(pfds, O_NONBLOCK | O_CLOEXEC)) return 2;
        while (write(pfds[1], bytes, sizeof(bytes)) > 0) {}
        if (errno != EAGAIN) return 2;
        flags = fcntl(pfds[1], F_GETFL);
        if (flags < 0 || fcntl(pfds[1], F_SETFL, flags & ~O_NONBLOCK) < 0 ||
            dup2(pfds[1], STDERR_FILENO) < 0) return 2;
        close(pfds[1]);
        setvbuf(stderr, NULL, _IONBF, 0);
        if (pthread_create(&thread, NULL, setup_thread, &sx)) return 2;
        for (unsigned i = 0; i < 500 && !__atomic_load_n(&sx.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        returned = __atomic_load_n(&sx.done, __ATOMIC_SEQ_CST);
        while (read(pfds[0], bytes, sizeof(bytes)) > 0) {}
        pthread_join(thread, NULL);
        if (dup2(saved, STDERR_FILENO) < 0) return 2;
        close(saved);
        close(pfds[0]);
        r = sx.rc;
        priv = sx.priv;
        check(returned, "notifier startup failure does not wait for a full stderr pipe");
    } else {
        r = ops->setup(ctx, args, env, &priv);
    }
    if (no_notifier) {
        check(r == (no_eventfd ? -EMFILE : -EAGAIN) && !priv && !shm->next,
              "notifier startup failure refuses setup before loading a core");
        check(fd_before >= 0 && count_fds() == fd_before,
              "notifier startup failure leaves no descriptor behind");
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (logger_owner_alloc) {
        check(r == -ENOMEM && !priv && shm->next == 1 && shm->slot[0].loaded &&
              shm->slot[0].unloaded && !shm->slot[0].create,
              "log owner allocation failure refuses setup and unloads the uncreated core");
        check(fd_before >= 0 && count_fds() == fd_before,
              "log owner allocation failure leaves no worker descriptor behind");
        check(threads_before >= 0 && count_threads() == threads_before,
              "log owner allocation failure leaves no worker thread behind");
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (no_cap) {
        check(r == -ENOTSUP && !priv && !shm->next,
              "old host without lifecycle capability is refused before core setup");
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (r || !priv) { fprintf(stderr, "setup: %d\n", r); return 2; }
    check(shm->slot[0].service_attempts == 15 && shm->slot[0].service_irq_result == -EINVAL &&
          !count(&setup_calls[0]) && !count(&setup_calls[1]) && !count(&setup_calls[2]) && !count(&setup_calls[3]),
          "old core's setup callbacks are not forwarded before setup returns");
    unsetenv("UVG_TEST_HOSTSERVICE_SETUP");
    if (ready) ready(priv);
    check(ready != NULL, "host can open service admission after setup returns");
    if (vfu_realize_ctx(ctx)) return 2;
    __atomic_store_n(&phase, 1, __ATOMIC_SEQ_CST);
    r = ops->control(priv, "test-host-services", 0, &reply);
    check(r == 0 && reply_status == 0 && count(&before[0]) == 1 && count(&before[1]) == 1 &&
          count(&before[2]) == 1 && wait_count(&before[3], 1, 2000), "live old-ABI predecessor forwards all four services");
    check(wait_log_count(logfile, "core #1", "test live core log", 1),
          "live core log reaches the shim logger with its core identity");
    check(wait_count(&host_live_core_count, 1, 2000), "live core log reaches the host callback with identity and severity");
    check(wait_count(&shim_log_lines, 1, 2000) &&
          wait_log_count(logfile, "[uniq-vgpu][shim] level=2", "TEST shim service log", 1),
          "shim-global setup and live log records reach their respective sinks");
    global_sink_before = log_count(logfile, "[uniq-vgpu][shim] level=2", "TEST shim service log");
    host_shim_before = count(&shim_log_lines);
    {
        struct LogCall x = { .ops = ops, .priv = priv, .reply = &reply };
        bool entered, returned;
        __atomic_store_n(&host_log_entered, 0, __ATOMIC_SEQ_CST);
        pthread_mutex_lock(&log_lock); host_log_block = true; pthread_mutex_unlock(&log_lock);
        if (pthread_create(&thread, NULL, core_log_thread, &x)) return 2;
        entered = wait_count(&host_log_entered, 1, 1000);
        for (unsigned i = 0; i < 500 && !__atomic_load_n(&x.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        returned = __atomic_load_n(&x.done, __ATOMIC_SEQ_CST);
        pthread_mutex_lock(&log_lock); host_log_block = false; pthread_cond_broadcast(&log_cond); pthread_mutex_unlock(&log_lock);
        pthread_join(thread, NULL);
        check(entered && returned && x.rc == 0, "core log does not wait for a blocked host logger");
        check(wait_log_count(logfile, "core #1", "test nonblocking core log", 1),
              "nonblocking core log reaches the shim logger with its identity");
    }
    if (logger_burst) {
        qdp_control_reply quiet_reply = { .size = sizeof(quiet_reply), .fn = reply_ignore };
        struct LogCall blocked = { .ops = ops, .priv = priv, .reply = &quiet_reply };
        struct LogCall burst = { .ops = ops, .priv = priv, .reply = &quiet_reply };
        struct Reload reload = { .ops = ops, .priv = priv };
        pthread_t blocked_thread, burst_thread, reloader;
        BurstStats stats = { 0 };
        bool entered, burst_done, reload_done, accounted, sink_line;
        unsigned prior;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        __atomic_store_n(&host_log_entered, 0, __ATOMIC_SEQ_CST);
        pthread_mutex_lock(&log_lock); host_log_block = true; pthread_mutex_unlock(&log_lock);
        if (pthread_create(&blocked_thread, NULL, core_log_thread, &blocked)) return 2;
        entered = wait_count(&host_log_entered, 1, 1000);
        if (pthread_create(&burst_thread, NULL, core_burst_thread, &burst)) return 2;
        for (unsigned i = 0; i < 3000 && !__atomic_load_n(&burst.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        burst_done = __atomic_load_n(&burst.done, __ATOMIC_SEQ_CST);
        check(entered && __atomic_load_n(&blocked.done, __ATOMIC_SEQ_CST) && burst_done && !burst.rc,
              "core producers complete while the host logger is blocked");
        if (!create_marker(dir, "shim_drain_short")) return 2;
        snprintf(reload.path, sizeof(reload.path), "core:%s", argv[3]);
        if (pthread_create(&reloader, NULL, reload_thread, &reload)) return 2;
        for (unsigned i = 0; i < 1500 && !__atomic_load_n(&reload.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        reload_done = __atomic_load_n(&reload.done, __ATOMIC_SEQ_CST);
        check(reload_done && reload.rc == -ETIMEDOUT && !shm->slot[0].export_calls,
              "a blocked host log callback refuses reload before export");
        __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
        pthread_mutex_lock(&log_lock); host_log_block = false; pthread_cond_broadcast(&log_cond); pthread_mutex_unlock(&log_lock);
        pthread_join(blocked_thread, NULL);
        pthread_join(burst_thread, NULL);
        pthread_join(reloader, NULL);
        accounted = wait_burst_stats(logfile, 1, &stats);
        printf("INFO burst error delivered=%u dropped=%llu summaries=%u; info delivered=%u dropped=%llu summaries=%u\n",
               stats.delivered[0], (unsigned long long)stats.dropped[0], stats.summaries[0],
               stats.delivered[1], (unsigned long long)stats.dropped[1], stats.summaries[1]);
        check(accounted, "saturation accounts and summarizes drops separately for core identity and severity");
        prior = log_count(logfile, "core #1", "test nonblocking core log");
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        sink_line = wait_log_count(logfile, "core #1", "test nonblocking core log", prior + 1);
        check(!r && sink_line && count(&late_core_log_count) == 0,
              "after admission closes later core logs use the shim sink and no host callback");
        r = prepare ? prepare(priv) : -ENOSYS;
        if (r == 0) ops->teardown(priv);
        check(r == 0, "logger saturation leaves the host-service drain complete after release");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (logger_retire) {
        qdp_control_reply quiet_reply = { .size = sizeof(quiet_reply), .fn = reply_ignore };
        struct LogCall burst = { .ops = ops, .priv = priv, .reply = &quiet_reply };
        struct LogCall burst2 = { .ops = ops, .priv = priv, .reply = &quiet_reply };
        struct TeardownCall teardown = { .ops = ops, .priv = priv };
        pthread_t burst_thread, burst2_thread, shutdown_thread;
        BurstStats first = { 0 }, second = { 0 };
        char held_path[180], release_path[180], shutdown_path[180], hold_path[180], reload_path[1024];
        bool held, burst_done, first_accounted, second_held, second_done, shutdown_seen, shutdown_done, second_accounted;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(held_path, sizeof(held_path), "%s/shim_logger_held", dir);
        snprintf(release_path, sizeof(release_path), "%s/shim_release_logger", dir);
        snprintf(shutdown_path, sizeof(shutdown_path), "%s/shim_logger_shutdown", dir);
        snprintf(hold_path, sizeof(hold_path), "%s/shim_hold_logger", dir);
        if (!create_marker(dir, "shim_hold_logger")) return 2;
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        held = !r && wait_file(held_path, 1000);
        if (pthread_create(&burst_thread, NULL, core_burst_thread, &burst)) return 2;
        for (unsigned i = 0; i < 3000 && !__atomic_load_n(&burst.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        burst_done = __atomic_load_n(&burst.done, __ATOMIC_SEQ_CST);
        r = ops->quiesce(priv);
        snprintf(reload_path, sizeof(reload_path), "core:%s", argv[3]);
        if (!r) r = ops->reload(priv, reload_path, 0);
        ops->resume(priv);
        __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
        check(held && burst_done && !burst.rc && !r && shm->slot[0].unloaded,
              "a queued core can retire while its logger consumer is held");
        if (!create_marker(dir, "shim_release_logger")) return 2;
        pthread_join(burst_thread, NULL);
        first_accounted = wait_burst_stats(logfile, 1, &first);
        check(first_accounted, "queued records and drop summaries retain the retired core identity and severity");
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        check(!r && wait_log_count(logfile, "core #2", "test nonblocking core log", 1) &&
              count(&late_core_log_count) == 0,
              "the successor uses its own identity without starting another host callback");

        unlink(held_path); unlink(release_path); unlink(hold_path);
        if (!create_marker(dir, "shim_hold_logger")) return 2;
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        second_held = !r && wait_file(held_path, 1000);
        if (pthread_create(&burst2_thread, NULL, core_burst_thread, &burst2)) return 2;
        for (unsigned i = 0; i < 3000 && !__atomic_load_n(&burst2.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        second_done = __atomic_load_n(&burst2.done, __ATOMIC_SEQ_CST);
        pthread_join(burst2_thread, NULL);
        r = prepare ? prepare(priv) : -ENOSYS;
        unsetenv("UVG_TEST_HOSTSERVICE_TEARDOWN");
        if (pthread_create(&shutdown_thread, NULL, teardown_thread, &teardown)) return 2;
        shutdown_seen = wait_file(shutdown_path, 1000);
        if (!create_marker(dir, "shim_release_logger")) return 2;
        for (unsigned i = 0; i < 3000 && !__atomic_load_n(&teardown.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        shutdown_done = __atomic_load_n(&teardown.done, __ATOMIC_SEQ_CST);
        if (shutdown_done) pthread_join(shutdown_thread, NULL);
        second_accounted = wait_burst_stats(logfile, 2, &second);
        check(second_held && second_done && !burst2.rc && !r && shutdown_seen && shutdown_done && second_accounted,
              "shutdown drains and summarizes the successor's own dropped logs by severity");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (logger_sink_fail) {
        struct TeardownCall teardown = { .ops = ops, .priv = priv };
        pthread_t shutdown_thread;
        char failed_path[180];
        int saved, full;
        bool failed_seen, shutdown_done, summary;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(failed_path, sizeof(failed_path), "%s/shim_logger_sink_failed", dir);
        if (!create_marker(dir, "shim_mark_sink_failure")) return 2;
        r = prepare ? prepare(priv) : -ENOSYS;
        __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
        saved = dup(STDERR_FILENO);
        full = open("/dev/full", O_WRONLY | O_CLOEXEC);
        if (saved < 0 || full < 0 || dup2(full, STDERR_FILENO) < 0) return 2;
        close(full);
        if (pthread_create(&shutdown_thread, NULL, teardown_thread, &teardown)) return 2;
        failed_seen = wait_file(failed_path, 2000);
        if (dup2(saved, STDERR_FILENO) < 0) return 2;
        close(saved);
        clearerr(stderr);
        for (unsigned i = 0; i < 3000 && !__atomic_load_n(&teardown.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        shutdown_done = __atomic_load_n(&teardown.done, __ATOMIC_SEQ_CST);
        if (shutdown_done) pthread_join(shutdown_thread, NULL);
        summary = wait_log_count(logfile, "core #1", "level=2 dropped=", 1);
        check(!r && failed_seen && shutdown_done && summary,
              "an observable shim-sink failure is counted and summarized after output resumes during shutdown");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (logger_cut) {
        qdp_control_reply quiet_reply = { .size = sizeof(quiet_reply), .fn = reply_ignore };
        struct Reload reload = { .ops = ops, .priv = priv };
        pthread_t reloader;
        char held_path[180];
        bool held, reload_done, first_done, second_done;
        unsigned prior, host_calls;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(held_path, sizeof(held_path), "%s/shim_log_admitted_held", dir);
        if (!create_marker(dir, "shim_pause_log_admitted")) return 2;
        prior = log_count(logfile, "core #1", "test nonblocking core log");
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        held = !r && wait_file(held_path, 1000);
        if (!create_marker(dir, "shim_drain_short")) return 2;
        snprintf(reload.path, sizeof(reload.path), "core:%s", argv[3]);
        if (pthread_create(&reloader, NULL, reload_thread, &reload)) return 2;
        for (unsigned i = 0; i < 1500 && !__atomic_load_n(&reload.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        reload_done = __atomic_load_n(&reload.done, __ATOMIC_SEQ_CST);
        check(held && reload_done && reload.rc == -ETIMEDOUT && !shm->slot[0].export_calls,
              "a pre-admitted paused log callback is drained or causes bounded refusal before export");
        if (!create_marker(dir, "shim_release_log_admitted")) return 2;
        pthread_join(reloader, NULL);
        first_done = wait_log_count(logfile, "core #1", "test nonblocking core log", prior + 1);
        host_calls = count(&host_log_entered);
        r = ops->control(priv, "test-core-log", 0, &quiet_reply);
        second_done = wait_log_count(logfile, "core #1", "test nonblocking core log", prior + 2);
        check(first_done && !r && second_done && count(&host_log_entered) == host_calls,
              "a post-close log uses the shim sink without a new host admission");
        r = prepare ? prepare(priv) : -ENOSYS;
        __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
        if (r == 0) ops->teardown(priv);
        check(r == 0 && count(&after[3]) == 0,
              "a successful drain and teardown do not start a later host log callback");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (admission_open) {
        char lock_held[180], busy_seen[180];
        unsigned irqs = count(&before[0]);
        bool held, busy, all_done;
        int ra, rb;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(lock_held, sizeof(lock_held), "%s/shim_lock_held", dir);
        snprintf(busy_seen, sizeof(busy_seen), "%s/shim_lock_busy_seen", dir);
        if (!create_marker(dir, "shim_hold_lock") || !create_marker(dir, "shim_mark_lock_busy")) return 2;
        ra = ops->control(priv, "test-start-irq-a", 0, &reply);
        held = !ra && wait_file(lock_held, 1000);
        rb = ops->control(priv, "test-start-irq-b", 0, &reply);
        busy = !rb && wait_file(busy_seen, 1000);
        check(held && busy && !__atomic_load_n(&shm->irq_b_done, __ATOMIC_SEQ_CST),
              "a live callback encounters the held admission lock without being refused");
        if (!create_marker(dir, "shim_release_lock")) return 2;
        all_done = wait_u32(&shm->irq_a_done, 1000) && wait_u32(&shm->irq_b_done, 1000);
        check(all_done && shm->irq_a_result == 0 && shm->irq_b_result == 0 && count(&before[0]) == irqs + 2,
              "both open-gate callbacks forward exactly once after contention ends");
        r = prepare ? prepare(priv) : -ENOSYS;
        if (all_done && r == 0) ops->teardown(priv);
        check(r == 0, "open-gate contention leaves the service drain complete");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (admission_race) {
        char held_a[180], held_b[180], lock_held[180];
        bool a, b, lock, returned, all_done;
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(held_a, sizeof(held_a), "%s/shim_precheck_a_held", dir);
        snprintf(held_b, sizeof(held_b), "%s/shim_precheck_b_held", dir);
        snprintf(lock_held, sizeof(lock_held), "%s/shim_lock_held", dir);
        if (!create_marker(dir, "shim_precheck_a") || !create_marker(dir, "shim_precheck_b") ||
            !create_marker(dir, "shim_hold_lock")) return 2;
        reply_status = 999;
        r = ops->control(priv, "test-start-irq-a", 0, &reply);
        a = !r && wait_file(held_a, 1000);
        reply_status = 999;
        r = ops->control(priv, "test-start-irq-b", 0, &reply);
        b = !r && wait_file(held_b, 1000);
        r = prepare ? prepare(priv) : -ENOSYS;
        __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
        check(a && b && r == 0, "two callbacks are paused after the open precheck when admission closes");
        if (!create_marker(dir, "shim_precheck_b_release")) return 2;
        lock = wait_file(lock_held, 1000);
        if (!create_marker(dir, "shim_precheck_a_release")) return 2;
        returned = wait_u32(&shm->irq_a_done, 500);
        printf("INFO closed admission: lock-held=%d callback-returned=%d\n", lock, returned);
        check(lock && returned && __atomic_load_n(&shm->irq_a_result, __ATOMIC_SEQ_CST) == -EINVAL,
              "a prechecked callback returns promptly after admission closes even if the lock is held");
        if (!create_marker(dir, "shim_release_lock")) return 2;
        all_done = wait_u32(&shm->irq_a_done, 1000) && wait_u32(&shm->irq_b_done, 1000);
        check(all_done && shm->irq_a_result == -EINVAL && shm->irq_b_result == -EINVAL && count(&after[0]) == 0,
              "both rejected callbacks finish without forwarding after closure");
        if (all_done && r == 0) ops->teardown(priv);
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (notify_order || notify_retire) {
        setenv("UVG_TEST_FAULT_DIR", dir, 1);
        snprintf(fault, sizeof(fault), "%s/shim_hold_notify", dir);
        fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return 2;
        close(fd);
        if (notify_retire_idle) {
            snprintf(fault, sizeof(fault), "%s/shim_hold_notify_ref", dir);
            fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd < 0) return 2;
            close(fd);
        }
    }
    if (refuse || notify_drain || notify_order) {
        char reload_path[1024];
        unsigned frames = count(&before[1]), cursors = count(&before[2]);
        uint64_t produced = __atomic_load_n(&shm->service_frame_sequence, __ATOMIC_SEQ_CST);
        if (notify_drain) {
            pthread_mutex_lock(&frame_lock);
            frame_block = block_full_frame = true;
            frame_entered = false;
            pthread_mutex_unlock(&frame_lock);
        }
        shm->slot[0].service_attempts = 0;
        setenv("UVG_TEST_HOSTSERVICE_EXPORT_REFUSE", "1", 1);
        r = ops->quiesce(priv);
        snprintf(reload_path, sizeof(reload_path), "core:%s", argv[3]);
        if (!r) r = ops->reload(priv, reload_path, 0);
        ops->resume(priv);
        check(r == -EBUSY && shm->slot[0].service_attempts == 15 &&
              shm->slot[0].service_irq_result == -EINVAL,
              "export refusal attempts all services while the old core is closed");
        check(__atomic_load_n(&shm->service_frame_sequence, __ATOMIC_SEQ_CST) == produced + 3,
              "three increasing frames were produced during the closed export");
        if (notify_order) {
            char held[180], release[180], done[180];
            bool saw_held = false, saw_done = false;
            uint64_t latest;
            snprintf(held, sizeof(held), "%s/shim_notify_held", dir);
            snprintf(release, sizeof(release), "%s/shim_notify_release", dir);
            snprintf(done, sizeof(done), "%s/shim_notify_done", dir);
            for (unsigned i = 0; i < 1000 && !(saw_held = access(held, F_OK) == 0); i++) usleep(1000);
            check(saw_held, "replay worker is held before selecting the active core");
            reply_status = 999;
            r = ops->control(priv, "test-host-services", 0, &reply);
            latest = __atomic_load_n(&shm->service_frame_sequence, __ATOMIC_SEQ_CST);
            check(r == 0 && reply_status == 0 &&
                  __atomic_load_n(&last_host_frame_seq, __ATOMIC_SEQ_CST) == latest,
                  "a newer live frame reaches the host while replay waits");
            fd = open(release, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) close(fd);
            for (unsigned i = 0; i < 1000 && !(saw_done = access(done, F_OK) == 0); i++) usleep(1000);
            check(fd >= 0 && saw_done && __atomic_load_n(&last_host_frame_seq, __ATOMIC_SEQ_CST) == latest &&
                  __atomic_load_n(&last_host_frame_full, __ATOMIC_SEQ_CST),
                  "the delayed replay uses full damage and does not regress the frame sequence");
            r = prepare ? prepare(priv) : -ENOSYS;
            if (r == 0) ops->teardown(priv);
            check(r == 0, "pre-teardown drains after the delayed replay");
            printf("RESULT %d checks, %d failures\n", checks, failures);
            fflush(NULL);
            _exit(failures ? 1 : 0);
        }
        if (notify_drain) {
            bool entered = false;
            for (unsigned i = 0; i < 1000 && !entered; i++) {
                pthread_mutex_lock(&frame_lock); entered = frame_entered; pthread_mutex_unlock(&frame_lock);
                if (!entered) usleep(1000);
            }
            check(entered, "replayed frame is admitted and blocked inside the host");
            setenv("UVG_TEST_FAULT_DIR", dir, 1);
            snprintf(fault, sizeof(fault), "%s/shim_drain_short", dir);
            fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) close(fd);
            r = prepare ? prepare(priv) : -ENOSYS;
            check(fd >= 0 && entered && r == -ETIMEDOUT && shm->slot[0].teardown == 0,
                  "pre-teardown refuses while an admitted replay is in flight");
            pthread_mutex_lock(&frame_lock);
            frame_block = block_full_frame = false;
            pthread_cond_broadcast(&frame_cond);
            pthread_mutex_unlock(&frame_lock);
            r = prepare ? prepare(priv) : -ENOSYS;
            check(r == 0, "pre-teardown drains after the replay returns");
            if (r == 0) ops->teardown(priv);
            printf("RESULT %d checks, %d failures\n", checks, failures);
            fflush(NULL);
            _exit(failures ? 1 : 0);
        }
        check(wait_count(&before[1], frames + 1, 2000) && wait_count(&before[2], cursors + 1, 2000),
              "after refused export the old frame and cursor updates reach the host");
        check(__atomic_load_n(&last_host_frame_seq, __ATOMIC_SEQ_CST) == produced + 3 &&
              __atomic_load_n(&last_host_frame_full, __ATOMIC_SEQ_CST),
              "coalesced refresh reports the latest sequence and full damage");
        check(wait_log_count(logfile, "core #1", "test closed export log", 1) &&
              wait_log_count(logfile, "[uniq-vgpu][shim] level=1", "STUB_EXPORT_BUSY", 1),
              "closed export log reaches the shim logger and the refusal reason is reported");
        frames = count(&before[1]);
        cursors = count(&before[2]);
        reply_status = 999;
        r = ops->control(priv, "test-host-services", 0, &reply);
        check(r == 0 && reply_status == 0 && count(&before[1]) == frames + 1 &&
              count(&before[2]) == cursors + 1,
              "unchanged predecessor forwards services after export refusal");
        r = prepare ? prepare(priv) : -ENOSYS;
        if (r == 0) ops->teardown(priv);
        check(r == 0, "refused export still permits the pre-teardown drain");
        printf("RESULT %d checks, %d failures\n", checks, failures);
        fflush(NULL);
        _exit(failures ? 1 : 0);
    }
    if (short_timeout) {
        /* Arm only after setup: setup deliberately exercises closed services. */
        snprintf(fault, sizeof(fault), "%s/shim_hold_rejected_frame", dir);
        fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return 2;
        close(fd);
    }
    pthread_mutex_lock(&frame_lock);
    frame_block = true;
    pthread_mutex_unlock(&frame_lock);
    r = ops->control(priv, "test-frame-async", 0, &reply);
    for (unsigned i = 0; i < 2000; i++) {
        bool entered;
        pthread_mutex_lock(&frame_lock); entered = frame_entered; pthread_mutex_unlock(&frame_lock);
        if (entered) break;
        usleep(1000);
    }
    pthread_mutex_lock(&frame_lock);
    bool entered = frame_entered;
    pthread_mutex_unlock(&frame_lock);
    check(!r && entered, "one admitted frame call is in flight at the host boundary");
    r = ops->control(priv, "test-watch-close", 0, &reply);
    if (r) return 2;
    x.ops = ops; x.priv = priv;
    snprintf(x.path, sizeof(x.path), "core:%s", argv[3]);
    if (pthread_create(&thread, NULL, reload_thread, &x)) return 2;
    if (short_timeout) {
        for (unsigned i = 0; i < 750 && !__atomic_load_n(&x.done, __ATOMIC_SEQ_CST); i++) usleep(1000);
        check(__atomic_load_n(&x.done, __ATOMIC_SEQ_CST) && x.rc == -ETIMEDOUT &&
              !__atomic_load_n(&shm->slot[0].export_calls, __ATOMIC_SEQ_CST),
              "bounded non-draining reload fails before export and teardown");
    } else {
        for (unsigned i = 0; i < 2000; i++) {
            if (__atomic_load_n(&shm->slot[0].watch_closed, __ATOMIC_SEQ_CST) ||
                __atomic_load_n(&shm->slot[0].export_calls, __ATOMIC_SEQ_CST)) break;
            usleep(1000);
        }
        bool closed = __atomic_load_n(&shm->slot[0].watch_closed, __ATOMIC_SEQ_CST);
        bool finished = closed && wait_u32(&shm->slot[0].watch_done, 1000);
        check(closed && !__atomic_load_n(&shm->slot[0].export_calls, __ATOMIC_SEQ_CST) &&
              !__atomic_load_n(&x.done, __ATOMIC_SEQ_CST), "admission closes and waits before export while a call is in flight");
        check(finished && shm->slot[0].service_attempts == 15 && shm->slot[0].service_irq_result == -EINVAL &&
              count(&before[1]) == 2 && count(&before[2]) == 1,
              "post-close IRQ fails and frame/cursor do not forward before the drain");
    }
    pthread_mutex_lock(&frame_lock); frame_block = false; pthread_cond_broadcast(&frame_cond); pthread_mutex_unlock(&frame_lock);
    pthread_join(thread, NULL);
    if (short_timeout) {
        char seen[180], release[180];
        unsigned frames = count(&before[1]);
        uint64_t prior_seq = __atomic_load_n(&last_host_frame_seq, __ATOMIC_SEQ_CST);
        bool reached = false;
        snprintf(seen, sizeof(seen), "%s/shim_rejected_frame_seen", dir);
        snprintf(release, sizeof(release), "%s/shim_release_rejected_frame", dir);
        for (unsigned i = 0; i < 1000 && !(reached = access(seen, F_OK) == 0); i++) usleep(1000);
        fd = open(release, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd >= 0) close(fd);
        bool done = wait_u32(&shm->slot[0].watch_done, 1000);
        check(reached && fd >= 0, "frame callback was held and released across reopening");
        check(done, "delayed frame callback returned after release");
        check(done && __atomic_load_n(&shm->service_frame_sequence, __ATOMIC_SEQ_CST) == prior_seq + 1,
              "the delayed frame follows the last delivered frame's sequence");
        check(done && wait_count(&before[1], frames + 1, 2000),
              "a frame delayed across reopening reaches the host after the drain timeout");
        check(done && __atomic_load_n(&last_host_frame_seq, __ATOMIC_SEQ_CST) ==
                      __atomic_load_n(&shm->service_frame_sequence, __ATOMIC_SEQ_CST),
              "the delivered refresh carries the latest frame sequence");
        wait_u32(&shm->slot[0].frame_done, 1000);
        reply_status = 999;
        r = ops->control(priv, "test-host-services", 0, &reply);
        check(r == 0 && reply_status == 0 && shm->slot[0].export_calls == 0 && count(&before[2]) >= 2,
              "after a drain timeout the unchanged predecessor can forward again");
    } else {
        check(x.rc == 0 && shm->slot[0].frame_done == 1 && shm->slot[0].export_calls == 1,
              "reload proceeds promptly after the admitted call returns");
        if (notify_retire) {
            char held[180], release[180], done[180];
            bool saw_held = false, saw_done = false;
            unsigned frames = count(&before[1]), cursors = count(&before[2]);
            snprintf(held, sizeof(held), "%s/shim_notify_held", dir);
            snprintf(release, sizeof(release), "%s/shim_notify_release", dir);
            snprintf(done, sizeof(done), "%s/shim_notify_done", dir);
            for (unsigned i = 0; i < 1000 && !(saw_held = access(held, F_OK) == 0); i++) usleep(1000);
            check(saw_held && shm->slot[0].unloaded == 1,
                  "notifier is held until the old core is retired and unloaded");
            fd = open(release, O_WRONLY | O_CREAT | O_EXCL, 0600);
            if (fd >= 0) close(fd);
            if (notify_retire_idle) {
                char ref_held[180], ref_release[180];
                bool saw_ref = false;
                snprintf(ref_held, sizeof(ref_held), "%s/shim_notify_ref_held", dir);
                snprintf(ref_release, sizeof(ref_release), "%s/shim_notify_ref_release", dir);
                for (unsigned i = 0; i < 1000; i++) {
                    saw_ref = access(ref_held, F_OK) == 0;
                    saw_done = access(done, F_OK) == 0;
                    if (saw_ref || saw_done) break;
                    usleep(1000);
                }
                snprintf(fault, sizeof(fault), "%s/shim_drain_short", dir);
                fd = open(fault, O_WRONLY | O_CREAT | O_EXCL, 0600);
                if (fd >= 0) close(fd);
                r = prepare ? prepare(priv) : -ENOSYS;
                printf("INFO idle wake: ref-held=%d processed=%d pre-teardown=%d\n", saw_ref, saw_done, r);
                check(fd >= 0 && (saw_ref || saw_done) && r == 0,
                      "a stale wake with no successor work does not delay pre-teardown");
                if (saw_ref) {
                    fd = open(ref_release, O_WRONLY | O_CREAT | O_EXCL, 0600);
                    if (fd >= 0) close(fd);
                }
                if (r != 0) r = prepare ? prepare(priv) : -ENOSYS;
                if (r == 0) ops->teardown(priv);
                check(r == 0, "successor tears down after the idle-wake check");
                printf("RESULT %d checks, %d failures\n", checks, failures);
                fflush(NULL);
                _exit(failures ? 1 : 0);
            }
            for (unsigned i = 0; i < 1000 && !(saw_done = access(done, F_OK) == 0); i++) usleep(1000);
            check(fd >= 0 && saw_done && count(&before[1]) == frames && count(&before[2]) == cursors,
                  "pending old-core notifications do not reach the successor's host");
            reply_status = 999;
            r = ops->control(priv, "test-host-services", 0, &reply);
            check(r == 0 && reply_status == 0 && count(&before[1]) == frames + 1 &&
                  count(&before[2]) == cursors + 1, "successor still forwards its own frame and cursor");
            r = prepare ? prepare(priv) : -ENOSYS;
            if (r == 0) ops->teardown(priv);
            check(r == 0 && shm->slot[1].teardown == 1, "successor drains and tears down after retirement");
            printf("RESULT %d checks, %d failures\n", checks, failures);
            fflush(NULL);
            _exit(failures ? 1 : 0);
        }
        reply_status = 999;
        r = ops->control(priv, "test-host-services", 0, &reply);
        check(r == 0 && reply_status == 0 && count(&before[2]) == 2,
              "live old-ABI successor forwards host services");
        check(shm->slot[0].shim_log_attempts >= 3 &&
              wait_log_count(logfile, "[uniq-vgpu][shim] level=2", "TEST shim service log", global_sink_before + 1) &&
              count(&shim_log_lines) == host_shim_before,
              "retained old core's shim-global log uses the sink after host-log admission closes");
    }
    for (unsigned i = 0; i < shm->next; i++) shm->slot[i].service_attempts = 0;
    r = prepare ? prepare(priv) : -ENOSYS;
    check(r == 0, "host can close and drain admission before teardown starts");
    __atomic_store_n(&phase, 2, __ATOMIC_SEQ_CST);
    ops->teardown(priv);
    check(shm->slot[0].teardown == 1 && shm->slot[0].service_attempts == 15 &&
          shm->slot[0].service_irq_result == -EINVAL, "predecessor teardown attempts services through closed wrappers");
    if (!short_timeout) {
        check(shm->slot[1].teardown == 1 && shm->slot[1].service_attempts == 15 &&
              shm->slot[1].service_irq_result == -EINVAL, "successor teardown attempts services through closed wrappers");
    }
    check(wait_log_count(logfile, "core #1", "test teardown log", 1),
          "retained core log reaches the shim logger after teardown begins");
    if (!short_timeout)
        check(wait_log_count(logfile, "core #2", "test teardown log", 1),
              "active core log reaches the shim logger after teardown begins");
    check(count(&after[0]) == 0, "no host IRQ service reached after teardown entry");
    check(count(&after[1]) == 0, "no host frame service reached after teardown entry");
    check(count(&after[2]) == 0, "no host cursor service reached after teardown entry");
    check(count(&after[3]) == 0 && shm->slot[0].shim_log_attempts >= 2,
          "no host log service reached after teardown entry, including shim-global log");
    printf("Observed post-boundary callbacks: IRQ=%u frame=%u cursor=%u log=%u\n",
           count(&after[0]), count(&after[1]), count(&after[2]), count(&after[3]));
    printf("RESULT %d checks, %d failures\n", checks, failures);
    fflush(NULL);
    _exit(failures ? 1 : 0);
}
