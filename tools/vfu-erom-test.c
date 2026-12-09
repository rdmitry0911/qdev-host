/* vfu-erom-test: D-VFU-EROM-WRITE.  The real qdev-host binary + test-v2 plugin serve config-space writes to the
 * Expansion ROM Base Address register (offset 0x30) the way the PCI rule requires.
 *
 * Reference contract (PCI Local Bus Specification 3.0 section 6.2.5.2 and the general configuration-space rule that a
 * write to read-only bits has no effect and does not fail; implemented the same way by QEMU's PCI core,
 * hw/pci/pci.c pci_register_bar: ROM wmask = ~(size - 1) | PCI_ROM_ADDRESS_ENABLE, and pci_default_write_config:
 * new = (old & ~wmask) | (val & wmask)):
 *   E1 no expansion ROM (qdev-host production: the ROM comes from QEMU's romfile=, the device registers no ROM
 *      region): every write succeeds, the register reads 0.
 *   E2 a ROM of SIZE bytes: every write succeeds; bits 31..log2(SIZE) and bit 0 (enable) take the written value,
 *      every other bit reads 0 (the size-mask read-back after writing 0xfffff800 is the standard sizing probe).
 *   E3 no write is answered with an error and qdev-host logs no "bad write to EROM" / "failed to write to PCI header".
 * Inputs: the three values every SMOKE-29 / stock-eeee boot writes (0x80000001 firmware, 0xffff8000 and 0x000a0000
 * OS phase) and the edge values 0xfffff800, 0xfffffffe, 0xffffffff, 0x80000c01, 0.  Each write is a full dword, as
 * QEMU's vfio_pci_write_config forwards the guest's 4-byte access.
 * No VM, KVM or GPU.  QMAC_TEST_HOST / QMAC_TEST_PLUGIN select another build (RED on main).
 * SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include "vfu_mini_client.h"

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <time.h>

static int checks, failures;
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

static int64_t millis(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* one 4-byte config-space write; 0, or -1 with errno = the server's error */
static int wr_cfg32(uint64_t off, uint32_t v)
{
    uint8_t buf[sizeof(struct vfio_user_region_access) + 4], rep[sizeof(struct vfio_user_region_access) + 4];
    struct vfio_user_region_access *a = (void *)buf;

    a->offset = off;
    a->region = VFU_PCI_DEV_CFG_REGION_IDX;
    a->count = 4;
    memcpy(a->data, &v, 4);
    return xfer(VFIO_USER_REGION_WRITE, buf, sizeof(buf), NULL, 0, rep, sizeof(rep));
}

static const uint32_t values[] = { 0x80000001u, 0xffff8000u, 0x000a0000u, 0xfffff800u,
                                   0xfffffffeu, 0xffffffffu, 0x80000c01u, 0x00000000u };

/* the reference read-back after a full-dword write of v (the register's previous value is fully overwritten) */
static uint32_t expected(unsigned long rom_size, uint32_t v)
{
    uint32_t wmask;

    if (rom_size == 0) {
        return 0;
    }
    wmask = ((uint32_t)~(rom_size - 1) & PCI_ROM_ADDRESS_MASK) | PCI_ROM_ADDRESS_ENABLE;
    return v & wmask;
}

/* one qdev-host + test-v2 with plugin args `args` (ROM size rom_size) */
static void run_case(const char *name, const char *host_abs, const char *plugin_abs, const char *dir,
                     const char *args, unsigned long rom_size)
{
    char dev[108], log[108], line[1024];
    int status = 0, bad_erom = 0, bad_hdr = 0;
    int64_t end;
    pid_t pid;
    FILE *f;

    snprintf(dev, sizeof(dev), "%s/dev-%s.sock", dir, name);
    snprintf(log, sizeof(log), "%s/host-%s.log", dir, name);
    pid = fork();
    if (pid == 0) {
        int fd = open(log, O_CREAT | O_WRONLY | O_TRUNC, 0600);

        if (fd >= 0) {
            dup2(fd, STDOUT_FILENO);
            dup2(fd, STDERR_FILENO);
            close(fd);
        }
        execl(host_abs, host_abs, "--plugin", plugin_abs, "--plugin-args", args, "--socket", dev, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        perror("fork");
        exit(2);
    }
    end = millis() + 5000;
    while (access(dev, F_OK) != 0 && millis() < end) {
        usleep(10000);
    }
    vfu_mini_connect(dev);
    for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++) {
        uint32_t v = values[i], want = expected(rom_size, v), got;
        int r = wr_cfg32(PCI_ROM_ADDRESS, v);
        int err = r < 0 ? errno : 0;

        check(r == 0, "%s: write 0x%08x to the ROM BAR is accepted (reply %s)", name, v, r == 0 ? "ok" : strerror(err));
        got = rd(VFU_PCI_DEV_CFG_REGION_IDX, PCI_ROM_ADDRESS, 4);
        check(got == want, "%s: after 0x%08x the ROM BAR reads 0x%08x (want 0x%08x)", name, v, got, want);
    }
    close(sock);
    sock = -1;
    kill(pid, SIGTERM);
    end = millis() + 5000;
    while (waitpid(pid, &status, WNOHANG) != pid) {
        if (millis() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        usleep(20000);
    }
    f = fopen(log, "r");
    while (f && fgets(line, sizeof(line), f)) {
        bad_erom += strstr(line, "bad write to EROM") != NULL;
        bad_hdr += strstr(line, "failed to write to PCI header") != NULL;
    }
    if (f) {
        fclose(f);
    }
    check(f != NULL && bad_erom == 0 && bad_hdr == 0,
          "%s: qdev-host log has no \"bad write to EROM\" (%d) / \"failed to write to PCI header\" (%d) line",
          name, bad_erom, bad_hdr);
    unlink(log);
    unlink(dev);
}

int main(void)
{
    const char *host = getenv("QMAC_TEST_HOST") ? getenv("QMAC_TEST_HOST") : "./qdev-host";
    const char *plugin = getenv("QMAC_TEST_PLUGIN") ? getenv("QMAC_TEST_PLUGIN") : "plugins/test-v2/test-v2.so";
    char host_abs[PATH_MAX], plugin_abs[PATH_MAX], dir[] = "/tmp/qmac-erom.XXXXXX";

    if (!realpath(host, host_abs) || !realpath(plugin, plugin_abs) || !mkdtemp(dir)) {
        perror("test inputs");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    run_case("E1-no-rom", host_abs, plugin_abs, dir, "fps=0", 0);
    run_case("E2-rom-32k", host_abs, plugin_abs, dir, "fps=0,rom=0x8000", 0x8000);
    rmdir(dir);
    printf("vfu-erom-test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
