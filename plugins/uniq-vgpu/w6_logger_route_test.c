/* D-W6-LOG-LEGACY: real core + real shim, with the established libmlapi
 * boundary double.  This fixture checks selected-sink and core provenance;
 * it is not GPU, guest, or end-to-end evidence. */
#define main w6_full_shim_test_main
#include "shim_core_test.c"
#undef main

/* qdev-host and the shim share stderr. A qdev-host stdio write can be split
 * around an otherwise complete shim write, so identity need not begin a line.
 * This establishes identity and occurrence, not independent-line integrity. */
static int count_embedded_source(Host *h, const char *source, const char *message)
{
    FILE *f = fopen(h->log, "r");
    char line[8192];
    size_t n = strlen(source);
    int count = 0;

    if (!f) return 0;
    while (fgets(line, sizeof(line), f)) {
        const char *p = line;
        while ((p = strstr(p, source))) {
            const char *next = strstr(p + n, source);
            const char *msg = strstr(p + n, message);
            if (msg && (!next || msg < next)) count++;
            p += n;
        }
    }
    fclose(f);
    return count;
}

static void check_route(const char *core, const char *label, const char *argument,
                        bool legacy, bool host_sink)
{
    Host h = { 0 };
    char args[1200], name[64];
    const char *message = "[uniq-vgpu-ml][display] ui_info: mode list";
    const char *source = legacy && !host_sink ? "[uniq-vgpu-ml][display]" :
                         host_sink ? "qdev-host: uniq-vgpu: core #1 " :
                                     "[uniq-vgpu][shim] core #1 ";
    snprintf(name, sizeof(name), "%s-%s", legacy ? "legacy" : "new", label);
    snprintf(args, sizeof(args), "core=%s%s", core, argument);
    host_start(&h, name, args, mlapi_dir);
    check(host_alive(&h), "%s starts the production core", name);
    if (!host_alive(&h)) { host_stop(&h); return; }
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok queued"),
          "%s accepts a live display request", name);
    check(log_wait(&h, message, 3000), "%s emits the original core message", name);
    check(count_embedded_source(&h, source, "ui_info: mode list") == 1,
          "%s delivers that message once through the selected sink and identity", name);
    if (legacy)
        check(log_count(&h, "legacy-log") == 1, "%s identifies the legacy logging exception once", name);
    else
        check(log_count(&h, "legacy-log") == 0, "%s is not identified as a legacy logger", name);
    check(host_stop(&h) != -1, "%s stops its owned host", name);
}

/* Parsing precedes normal core startup.  Its error is still a core message,
 * and must have the same shim-owned route for a shim-aware core. */
static void check_bad_arg_route(const char *core, const char *label,
                                const char *argument, bool legacy)
{
    Host h = { 0 };
    char args[1200], name[64];
    const char *source = legacy ? "[uniq-vgpu-ml] [ERROR]" : "[uniq-vgpu][shim] core #1 ";
    const char *message = "unknown arg 'w6-route-invalid'";
    bool alive;

    snprintf(name, sizeof(name), "%s-arg-%s", legacy ? "legacy" : "new", label);
    snprintf(args, sizeof(args), "core=%s%s,w6-route-invalid=1", core, argument);
    host_start(&h, name, args, mlapi_dir);
    check(log_wait(&h, message, 3000), "%s reports the refused argument", name);
    alive = host_alive(&h);
    check(!alive, "%s does not start the device", name);
    check(count_embedded_source(&h, source, message) == 1,
          "%s routes the early error once with the expected provenance", name);
    if (alive) host_stop(&h);
}

/* D-W6-NEWCORE-OLDSHIM: absence of the optional queue is not a load error.
 * The core counts attempted legacy messages; delivery is a separate concern.
 * The backend report exposes that counter to this boundary fixture. */
static void check_old_shim(const char *core, const char *label,
                           const char *argument, bool host_sink)
{
    Host h = { 0 };
    char args[1200], name[64];
    const char *source = host_sink ? "qdev-host: uniq-vgpu: " :
                                     "[uniq-vgpu-ml][display]";
    uint64_t before, after;

    snprintf(name, sizeof(name), "oldshim-%s", label);
    snprintf(args, sizeof(args), "core=%s%s", core, argument);
    host_start(&h, name, args, mlapi_dir);
    if (!host_alive(&h)) {
        check(false, "%s starts the new core without a shim queue", name);
        return;
    }
    check(true, "%s starts the new core without a shim queue", name);
    check(log_wait(&h, "legacy-log: shim lacks log queue", 3000) &&
          log_count(&h, "legacy-log: shim lacks log queue") == 1,
          "%s announces the fallback exactly once", name);
    before = kv_u64(ctl(&h, "backend"), "legacy_log_messages");
    check(starts(ctl(&h, "uiinfo 1280 800 300 190"), "ok queued"),
          "%s accepts a live display request", name);
    check(log_wait(&h, "[uniq-vgpu-ml][display] ui_info: mode list", 3000),
          "%s emits the original core message", name);
    check(count_embedded_source(&h, source, "ui_info: mode list") == 1,
          "%s delivers that message once through the selected legacy sink", name);
    after = kv_u64(ctl(&h, "backend"), "legacy_log_messages");
    check(before != UINT64_MAX && after != UINT64_MAX && after > before,
          "%s counts its attempted messages", name);
    check(host_stop(&h) != -1, "%s stops its owned host", name);
}

/* Preserve the preexisting health meaning independently of message truncation
 * and queue delivery: the double places the health tokens after 4096 bytes. */
static void check_health_long(const char *core)
{
    Host h = { 0 };
    char args[1200];
    const char *report;

    snprintf(args, sizeof(args), "core=%s,log=host", core);
    host_env[0] = "UVG_W6_HEALTH_LONG=1";
    host_start(&h, "health-long", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "health-long starts the production core");
        return;
    }
    check(true, "health-long starts the production core");
    report = ctl(&h, "backend");
    check(kv_u64(report, "qmu_errors") == 1,
          "health-long preserves error severity accounting");
    check(kv_u64(report, "gpu_restarts") == 2,
          "health-long sees both restart markers beyond the queue record");
    check(strstr(report, "banner='libmlapi built HEALTH-LONG'") != NULL,
          "health-long retains a banner beyond the queue record");
    check(host_stop(&h) != -1, "health-long stops its owned host");
}

/* MAXIN limits the QMU body, not the severity or the part within the cap.
 * log_oversize_messages is a proposed test-observable backend field; its
 * spelling is not prescribed by the owner decision. */
static void check_health_limit(const char *core)
{
    Host h = { 0 };
    char args[1200];
    const char *report;

    snprintf(args, sizeof(args), "core=%s,log=stderr", core);
    host_env[0] = "UVG_W6_HEALTH_LIMIT=1";
    host_start(&h, "health-limit", args, mlapi_dir);
    host_env[0] = NULL;
    if (!host_alive(&h)) {
        check(false, "health-limit starts the production core");
        return;
    }
    check(true, "health-limit starts the production core");
    report = ctl(&h, "backend");
    check(kv_u64(report, "qmu_errors") == 1, "health-limit preserves error severity accounting");
    check(kv_u64(report, "gpu_restarts") == 1,
          "health-limit finds the kept restart marker and excludes the marker beyond the cap");
    check(kv_u64(report, "log_oversize_messages") == 2,
          "health-limit counts both oversize QMU bodies");
    check(log_wait(&h, "[oversize total>=16385]", 3000) &&
          log_count(&h, "[oversize total>=16385]") == 2,
          "health-limit reports the owner-approved lower bound for untrusted formatted bodies");
    check(host_stop(&h) != -1, "health-limit stops its owned host");
}

int main(int argc, char **argv)
{
    char shmpath[128], faults[96];
    int fd;
    if (argc != 7) return 2;
    signal(SIGPIPE, SIG_IGN);
    qdev_host = realpath(argv[1], NULL);
    shim = realpath(argv[2], NULL);
    stubdir = argv[3];
    real_core = realpath(argv[4], NULL);
    real_core_extra = realpath(argv[5], NULL); /* preserved legacy binary */
    mlapi_dir = realpath(argv[6], NULL);
    if (!qdev_host || !shim || !real_core || !real_core_extra || !mlapi_dir) return 2;
    snprintf(rundir, sizeof(rundir), "/tmp/uvglogroute-%d", (int)getpid());
    if (mkdir(rundir, 0700)) return 2;
    snprintf(faults, sizeof(faults), "%s/faults", rundir);
    if (mkdir(faults, 0700)) return 2;
    snprintf(shmpath, sizeof(shmpath), "%s/stub.shm", rundir);
    fd = open(shmpath, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(stub_shm))) return 2;
    shm = mmap(NULL, sizeof(stub_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) return 2;

    if (getenv("UVG_W6_INTERLEAVED_CAPTURE")) {
        Host captured = { 0 };
        const char *path = getenv("UVG_W6_INTERLEAVED_CAPTURE");
        const char *source = "[uniq-vgpu][shim] core #1 ";
        const char *message = "ui_info: mode list";
        if (snprintf(captured.log, sizeof(captured.log), "%s", path) >= (int)sizeof(captured.log)) return 2;
        check(count_embedded_source(&captured, source, message) == 1,
              "captured interleaving contains exactly one matching shim identity and message");
        check(log_count_source(&captured, source, message) == 0,
              "captured interleaving separately records the missing line boundary");
    }
    if (getenv("UVG_W6_HEALTH_LIMIT_ONLY")) {
        check_health_limit(real_core);
    } else if (getenv("UVG_W6_HEALTH_ONLY")) {
        check_health_long(real_core);
    } else if (getenv("UVG_W6_OLD_SHIM_ONLY")) {
        check_old_shim(real_core, "default", "", false);
        check_old_shim(real_core, "stderr", ",log=stderr", false);
        check_old_shim(real_core, "host", ",log=host", true);
    } else if (!getenv("UVG_W6_LOGGER_EARLY_ONLY")) {
        check_route(real_core, "default", "", false, false);
        check_route(real_core, "stderr", ",log=stderr", false, false);
        check_route(real_core, "host", ",log=host", false, true);
        check_route(real_core_extra, "default", "", true, false);
        check_route(real_core_extra, "stderr", ",log=stderr", true, false);
        check_route(real_core_extra, "host", ",log=host", true, true);
    }
    if (!getenv("UVG_W6_HEALTH_LIMIT_ONLY") && !getenv("UVG_W6_HEALTH_ONLY") && !getenv("UVG_W6_OLD_SHIM_ONLY") &&
        !getenv("UVG_W6_LOGGER_LIVE_ONLY") && !getenv("UVG_W6_LOGGER_EARLY_HOST_ONLY")) {
        check_bad_arg_route(real_core, "default", "", false);
        check_bad_arg_route(real_core, "stderr", ",log=stderr", false);
        check_bad_arg_route(real_core_extra, "default", "", true);
        check_bad_arg_route(real_core_extra, "stderr", ",log=stderr", true);
    }
    /* During setup failure the shim's host service window is not yet open,
     * so even a host-selected message uses the shim's stderr consumer. */
    if (!getenv("UVG_W6_HEALTH_LIMIT_ONLY") && !getenv("UVG_W6_HEALTH_ONLY") && !getenv("UVG_W6_OLD_SHIM_ONLY") &&
        !getenv("UVG_W6_LOGGER_LIVE_ONLY")) {
        check_bad_arg_route(real_core, "host", ",log=host", false);
        check_bad_arg_route(real_core_extra, "host", ",log=host", true);
    }
    printf("RESULT %d checks, %d failures (logs in %s)\n", checks, failures, rundir);
    return failures ? 1 : 0;
}
