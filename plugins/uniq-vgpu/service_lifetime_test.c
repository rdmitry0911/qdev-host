/* Native host-service lifetime contract. The production shim is run with a
 * real libvfio-user context, existing v1 core stubs, and a host boundary
 * double. This does not claim GPU, guest, or end-to-end coverage. */
#define _GNU_SOURCE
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

static unsigned before[4], after[4], setup_calls[4], core_log_lines, refusal_reason_lines, shim_log_lines;
static int phase, failures, checks;
static pthread_mutex_t frame_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t frame_cond = PTHREAD_COND_INITIALIZER;
static bool frame_block, frame_entered;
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
    if (frame->seq != 99) return;
    pthread_mutex_lock(&frame_lock);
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
    hit(3);
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (strstr(line, "test host-service-lifetime callback")) __atomic_add_fetch(&core_log_lines, 1, __ATOMIC_SEQ_CST);
    if (strstr(line, "TEST shim service log")) __atomic_add_fetch(&shim_log_lines, 1, __ATOMIC_SEQ_CST);
    if (strstr(line, "refused to export its state") && strstr(line, "STUB_EXPORT_BUSY"))
        __atomic_add_fetch(&refusal_reason_lines, 1, __ATOMIC_SEQ_CST);
}
static int reply_status = 999;
static void reply_fn(void *host, int status, const char *text) { reply_status = status; }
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
struct Reload { const qdp_device_ops *ops; void *priv; char path[1024]; int rc, done; };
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
    char dir[] = "/tmp/w6svc-XXXXXX", sock[160], shmfile[160], args[1024], fault[180];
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
    bool admission_race = argc == 5 && !strcmp(argv[4], "admission-race");
    int fd, r;

    if ((argc != 4 && !short_timeout && !no_cap && !refuse && !admission_race) || !mkdtemp(dir)) return 2;
    snprintf(sock, sizeof(sock), "%s/device.sock", dir);
    snprintf(shmfile, sizeof(shmfile), "%s/stub.shm", dir);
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
    r = ops->setup(ctx, args, env, &priv);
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
          count(&before[2]) == 1 && count(&before[3]) >= 1, "live old-ABI predecessor forwards all four services");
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
    if (refuse) {
        char reload_path[1024];
        unsigned frames = count(&before[1]), cursors = count(&before[2]);
        shm->slot[0].service_attempts = 0;
        setenv("UVG_TEST_HOSTSERVICE_EXPORT_REFUSE", "1", 1);
        r = ops->quiesce(priv);
        snprintf(reload_path, sizeof(reload_path), "core:%s", argv[3]);
        if (!r) r = ops->reload(priv, reload_path, 0);
        ops->resume(priv);
        check(r == -EBUSY && shm->slot[0].service_attempts == 15 &&
              shm->slot[0].service_irq_result == -EINVAL,
              "export refusal attempts all services while the old core is closed");
        check(count(&before[1]) == frames + 1 && count(&before[2]) == cursors + 1,
              "after refused export the old frame and cursor updates reach the host");
        check(count(&core_log_lines) == 1 && count(&refusal_reason_lines) >= 1,
              "closed export log is suppressed and the host-owned refusal reason is reported");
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
        wait_u32(&shm->slot[0].frame_done, 1000);
        reply_status = 999;
        r = ops->control(priv, "test-host-services", 0, &reply);
        check(r == 0 && reply_status == 0 && shm->slot[0].export_calls == 0 && count(&before[2]) >= 2,
              "after a drain timeout the unchanged predecessor can forward again");
    } else {
        check(x.rc == 0 && shm->slot[0].frame_done == 1 && shm->slot[0].export_calls == 1,
              "reload proceeds promptly after the admitted call returns");
        reply_status = 999;
        r = ops->control(priv, "test-host-services", 0, &reply);
        check(r == 0 && reply_status == 0 && count(&before[2]) == 2,
              "live old-ABI successor forwards host services");
        check(shm->slot[0].shim_log_attempts >= 3 && count(&shim_log_lines) >= 2,
              "retained old core uses the shim-global logger while the host remains open");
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
