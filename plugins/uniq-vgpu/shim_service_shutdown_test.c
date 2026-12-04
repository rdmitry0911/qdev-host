/* Focused native process control for the shim's callback-to-sink transition. */
#define main uniq_vgpu_full_shim_test_main
#include "shim_core_test.c"
#undef main

int main(int argc, char **argv)
{
    char shmpath[128];
    int fd;

    if (argc != 4) return 2;
    signal(SIGPIPE, SIG_IGN);
    qdev_host = realpath(argv[1], NULL);
    shim = realpath(argv[2], NULL);
    stubdir = realpath(argv[3], NULL);
    if (!qdev_host || !shim || !stubdir) return 2;
    snprintf(rundir, sizeof(rundir), "/tmp/uvgs7-%d", (int)getpid());
    if (mkdir(rundir, 0700)) return 2;
    snprintf(shmpath, sizeof(shmpath), "%s/stub.shm", rundir);
    fd = open(shmpath, O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd < 0 || ftruncate(fd, sizeof(stub_shm))) return 2;
    shm = mmap(NULL, sizeof(stub_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) return 2;
    test_host_service_shutdown();
    printf("RESULT %d checks, %d failures (logs in %s)\n", checks, failures, rundir);
    return failures ? 1 : 0;
}
