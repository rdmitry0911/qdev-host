/* Exercise qdev-host's real cold-start failure paths with scoped binding, loader and VFU doubles.
 * No DRM device, GPU or guest is used. SPDX-License-Identifier: GPL-2.0-or-later */
#define kmsb_new t_kmsb_new
#define kmsb_attach t_kmsb_attach
#define kmsb_free t_kmsb_free
#define kmsb_kms t_kmsb_kms
#define dlopen t_dlopen
#define dlsym t_dlsym
#define dlerror t_dlerror
#define vfu_create_ctx t_vfu_create_ctx
#define atexit t_atexit
#define main qdev_host_main_for_kms_startup_test
#include "../qdev-host.c"
#undef main
#undef atexit
#undef vfu_create_ctx
#undef dlerror
#undef dlsym
#undef dlopen
#undef kmsb_free
#undef kmsb_kms
#undef kmsb_attach
#undef kmsb_new
#include <sys/wait.h>

extern int atexit(void (*)(void));
static int event_fd, test_mode;
static void event(char c) { if (write(event_fd, &c, 1) != 1) _exit(80); }

kmsb_t *t_kmsb_new(const kmsb_feed *feed) { event('N'); return (kmsb_t *)(uintptr_t)1; }
int t_kmsb_attach(kmsb_t *b, const char *spec, const kmsb_attach_opts *o, char *msg, size_t n)
{
    event('A');
    if (n) msg[0] = 0;
    return 0;
}
void t_kmsb_free(kmsb_t *b) { event('F'); }
kms_t *t_kmsb_kms(kmsb_t *b) { return NULL; }
int t_atexit(void (*fn)(void)) { return test_mode == 3 ? -1 : atexit(fn); }

static int fake_setup(vfu_ctx_t *ctx, const char *args, const qdp_host_env *env, void **priv)
{
    event('S');
    return -EIO;
}
static const qdp_device_ops fake_ops = { .abi_version = 1, .name = "startup-test", .version = "1", .setup = fake_setup };
static const qdp_device_ops *fake_plugin(void) { return &fake_ops; }
void *t_dlopen(const char *file, int flags)
{
    event('L');
    if (test_mode == 4 || test_mode == 5) { abi = test_mode == 4 ? 1 : 2; host_exit(0); }
    return test_mode == 1 ? NULL : (void *)(uintptr_t)1;
}
void *t_dlsym(void *handle, const char *name) { return (void *)fake_plugin; }
char *t_dlerror(void) { return "test loader refusal"; }
vfu_ctx_t *t_vfu_create_ctx(vfu_trans_t trans, const char *path, int flags, void *pvt, vfu_dev_type_t type)
{
    event('V');
    if (test_mode == 6) return (vfu_ctx_t *)(uintptr_t)1;
    errno = EACCES;
    return NULL;
}

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (c) printf("PASS "); else { failures++; printf("FAIL "); } \
                           printf(__VA_ARGS__); printf("\n"); } while (0)
static void run_case(int mode, int expected_exit, const char *expected, const char *sock, const char *label)
{
    int p[2];
    if (pipe(p)) { perror("pipe"); exit(2); }
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) { perror("fork"); exit(2); }
    if (!pid) {
        close(p[0]);
        event_fd = p[1]; test_mode = mode;
        unsetenv("LD_PRELOAD");
        optind = 1;
        char *args[] = { "kms-startup-test", "--plugin", "fixture", "--socket", (char *)sock,
                         "--kms", "/dev/dri/card7:DP-1", NULL };
        qdev_host_main_for_kms_startup_test(7, args);
        _exit(81);
    }
    close(p[1]);
    int status = 0;
    if (waitpid(pid, &status, 0) != pid) { perror("waitpid"); exit(2); }
    char got[32] = {0};
    ssize_t n = read(p[0], got, sizeof(got) - 1);
    close(p[0]);
    CHECK(n >= 0 && WIFEXITED(status) && WEXITSTATUS(status) == expected_exit && !strcmp(got, expected),
          "%s: exit=%d events=%s (expected %s)", label,
          WIFEXITED(status) ? WEXITSTATUS(status) : -1, got, expected);
}

int main(void)
{
    char dir[] = "/tmp/kms-startup-test-XXXXXX";
    if (!mkdtemp(dir)) { perror("mkdtemp"); return 2; }
    char sock[256]; snprintf(sock, sizeof(sock), "%s/socket", dir);
    run_case(1, 1, "NALF", sock, "loader refusal after cold admission releases the binding once");
    run_case(2, 1, "NALVF", sock, "VFU creation refusal after cold admission releases the binding once");
    run_case(3, 1, "NF", sock, "exit-handler registration refusal releases before cold admission");
    run_case(4, 0, "NALF", sock, "normal host_exit then exit handler releases only once");
    run_case(5, 0, "NALF", sock, "ABI-v2 host_exit releases before _exit");
    run_case(6, 1, "NALVSF", sock, "plugin setup refusal after cold admission releases the binding once");
    rmdir(dir);
    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
